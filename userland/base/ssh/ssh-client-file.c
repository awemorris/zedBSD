/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The small services of the ssh program: the home directory and "~/"
 * paths, reading a whole file, messages to the user, questions on the
 * terminal, and the clock.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#include "ssh-client-common.h"

/* The terminal of the process, where questions are asked. */
#define CLIENT_TERMINAL		"/dev/tty"

/* How many signals are caught while a question waits for its answer. */
#define CLIENT_ASK_SIGNALS	7U

/* The place of SIGTTOU in that list. */
#define CLIENT_ASK_TTOU		6U

/* The stack buffer used to format a log line before falling back to malloc. */
#define CLIENT_LOG_BUFFER_SIZE	1024U

/*
 * The signals caught while a question waits for its answer, so that the
 * terminal gets its echo back before they act: the ones that end the
 * program and the job control stops.
 */
static const int client_ask_signals[CLIENT_ASK_SIGNALS] = {
	SIGINT, SIGTERM, SIGHUP, SIGQUIT, SIGTSTP, SIGTTIN, SIGTTOU
};

/*
 * Which of client_ask_signals arrived while a question waited, by its
 * place in that list.  ssh_client_ask clears it before each try, and only
 * client_ask_handler sets it.
 */
static volatile sig_atomic_t client_ask_arrived[CLIENT_ASK_SIGNALS];

static int client_copy(char *out, size_t capacity, const char *first, const char *second);
static int client_ask_once(int descriptor, const char *prompt, int echo, char *out, size_t capacity, struct termios *original, int *quieted);
static void client_ask_catch(struct sigaction *saved, int *caught);
static void client_ask_release(const struct sigaction *saved, const int *caught);
static void client_ask_handler(int number);
static int client_ask_signalled(void);
static int client_read_line(int descriptor, char *out, size_t capacity);

/*
 * Writes the home directory into out.
 */
int
ssh_client_home(
	char *out,
	size_t capacity)
{
	const char *home;
	struct passwd *account;
	int error;

	/* Takes the home directory from the environment first. */
	home = getenv("HOME");
	if (home == NULL || home[0] == '\0') {
		/* Falls back to the account database. */
		account = getpwuid(getuid());
		if (account == NULL)
			return ENOENT;
		home = account->pw_dir;
		if (home == NULL || home[0] == '\0')
			return ENOENT;
	}

	/* Copies it out. */
	error = client_copy(out, capacity, home, "");
	if (error != 0)
		return error;

	/* Succeeded: out holds the home directory. */
	return 0;
}

/*
 * Expands a leading "~/" to the home directory.
 */
int
ssh_client_expand_path(
	const char *path,
	char *out,
	size_t capacity)
{
	char home[SSH_CLIENT_PATH_MAX];
	int error;

	/* Copies a path that does not start with the home directory as it is. */
	if (path[0] != '~' || (path[1] != '/' && path[1] != '\0')) {
		error = client_copy(out, capacity, path, "");
		if (error != 0)
			return error;
		return 0;
	}

	/* Finds the home directory. */
	error = ssh_client_home(home, sizeof(home));
	if (error != 0)
		return error;

	/* Puts the home directory in place of the '~'. */
	error = client_copy(out, capacity, home, path + 1);
	if (error != 0)
		return error;

	/* Succeeded: out holds the expanded path. */
	return 0;
}

/*
 * Reads the whole file at path into out.
 */
int
ssh_client_read_file(
	const char *path,
	struct ssh_buf *out,
	size_t limit)
{
	uint8_t chunk[4096];
	ssize_t count;
	int descriptor;
	int error;

	/* Opens the file for reading, without making it the controlling terminal. */
	descriptor = open(path, O_RDONLY | O_NOCTTY);
	if (descriptor < 0)
		return errno;

	/* Reads until the end of the file or until a failure. */
	error = 0;
	for (;;) {
		count = read(descriptor, chunk, sizeof(chunk));

		/* Retries a read that a signal cut short, and stops on any other failure. */
		if (count < 0) {
			if (errno == EINTR)
				continue;
			error = errno;
			break;
		}

		/* Stops at the end of the file. */
		if (count == 0)
			break;

		/* Refuses a file longer than the limit. */
		if ((size_t)count > limit - out->size) {
			error = EMSGSIZE;
			break;
		}

		/* Appends what was read. */
		ssh_buf_put_bytes(out, chunk, (size_t)count);
		error = ssh_buf_error(out);
		if (error != 0)
			break;
	}

	/* Closes the file and wipes the copy on the stack (the file may hold a key). */
	close(descriptor);
	ssh_wipe(chunk, sizeof(chunk));

	/* Reports how the read ended. */
	if (error != 0)
		return error;

	/* Succeeded: out holds the whole file. */
	return 0;
}

/*
 * Prints a message to the standard error stream.
 */
void
ssh_client_log(
	const struct ssh_client *client,
	int level,
	const char *format,
	...)
{
	char fixed[CLIENT_LOG_BUFFER_SIZE];
	char *dynamic;
	char *target;
	const char *ending;
	va_list arguments;
	size_t ending_size;
	size_t message_size;
	int log_level;
	int raw;
	int needed;

	/* Takes the level and the terminal mode of the connection, or the defaults without one. */
	log_level = SSH_CLIENT_LOG_INFO;
	raw = 0;
	if (client != NULL) {
		log_level = client->log_level;
		raw = client->raw;
	}

	/* Leaves out a message more detailed than the level asks for. */
	if (level > log_level)
		return;

	/* Chooses the line ending, with a carriage return while the terminal does not add one. */
	ending = "\n";
	ending_size = 1U;
	if (raw) {
		ending = "\r\n";
		ending_size = 2U;
	}

	/* Formats the message into the stack buffer, leaving room for the line ending and NUL. */
	va_start(arguments, format);
	needed = vsnprintf(fixed, sizeof(fixed) - ending_size, format, arguments);
	va_end(arguments);
	if (needed < 0)
		return;

	/* Uses the stack buffer when the message fits, or allocates exact room for a longer one. */
	dynamic = NULL;
	target = fixed;
	message_size = (size_t)needed;
	if (message_size >= sizeof(fixed) - ending_size) {
		dynamic = malloc(message_size + ending_size + 1U);
		if (dynamic != NULL) {
			va_start(arguments, format);
			(void)vsnprintf(dynamic, message_size + 1U, format, arguments);
			va_end(arguments);
			target = dynamic;
		} else {
			message_size = sizeof(fixed) - ending_size - 1U;
		}
	}

	/* Appends the line ending and writes the whole line even if stderr does not block. */
	memcpy(target + message_size, ending, ending_size);
	ssh_client_write_stderr(target, message_size + ending_size);

	/* Frees the heap buffer if one was allocated for a long line. */
	if (dynamic != NULL)
		free(dynamic);
}

/*
 * Writes size bytes directly to the standard error descriptor.
 *
 * Retries on EINTR and waits with poll when a non-blocking descriptor has
 * no room yet, so messages and banners are not cut short when standard
 * error is a pipe or socket set to non-blocking.
 */
void
ssh_client_write_stderr(
	const void *bytes,
	size_t size)
{
	const uint8_t *data;
	struct pollfd poller;
	ssize_t written;
	size_t offset;
	int status;

	/* Writes until every byte is out or the descriptor fails. */
	data = bytes;
	offset = 0;
	while (offset < size) {
		written = write(STDERR_FILENO, data + offset, size - offset);

		/* Advances past the bytes that went out. */
		if (written > 0) {
			offset += (size_t)written;
			continue;
		}

		/* Retries a write a signal cut short. */
		if (written < 0 && errno == EINTR)
			continue;

		/* Waits for room when the descriptor does not block. */
		if (written < 0 &&
		    (errno == EAGAIN ||
		     errno == EWOULDBLOCK)) {
			poller.fd = STDERR_FILENO;
			poller.events = POLLOUT;
			poller.revents = 0;
			status = poll(&poller, 1, -1);
			if (status < 0 && errno == EINTR)
				continue;

			/* Stops if poll itself failed. */
			if (status <= 0)
				break;

			/* Stops when the peer closed or the descriptor is invalid. */
			if ((poller.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 &&
			    (poller.revents & POLLOUT) == 0)
				break;

			/* Tries writing again now that space is reported. */
			continue;
		}

		/* Stops on any other error or a zero write. */
		break;
	}
}

/*
 * Asks the user on the controlling terminal.
 *
 * A signal that comes while the answer is waited for does not act until
 * the terminal is as it was: the handlers found are put back, what was
 * typed so far is wiped and the signal is raised again.  A program that
 * was only stopped asks again once it goes on.  The settings the terminal
 * had before the echo was first turned off are kept until they are back,
 * so a try made while it still has the echo off does not take those as the
 * ones to restore.
 */
int
ssh_client_ask(
	const char *prompt,
	int echo,
	char *out,
	size_t capacity)
{
	struct sigaction saved[CLIENT_ASK_SIGNALS];
	int caught[CLIENT_ASK_SIGNALS];
	struct termios original;
	unsigned index;
	int descriptor;
	int quieted;
	int signalled;
	int ended;
	int error;

	/* Opens the terminal of the process; without one nobody can be asked. */
	descriptor = open(CLIENT_TERMINAL, O_RDWR | O_NOCTTY);
	if (descriptor < 0)
		return ENXIO;

	/* Asks, and asks again after a stop. */
	quieted = 0;
	for (;;) {
		/* Asks once with the signals caught. */
		for (index = 0; index < CLIENT_ASK_SIGNALS; index++)
			client_ask_arrived[index] = 0;

		/* Catches the signals for this round. */
		client_ask_catch(saved, caught);
		error = client_ask_once(descriptor, prompt, echo, out, capacity, &original, &quieted);
		client_ask_release(saved, caught);

		/* Is done when no signal came. */
		signalled = client_ask_signalled();
		if (!signalled)
			break;

		/* Wipes what was typed, then lets each signal act as it would have. */
		ssh_wipe(out, capacity);
		ended = 0;
		for (index = 0; index < CLIENT_ASK_SIGNALS; index++) {
			if (!client_ask_arrived[index])
				continue;

			/* Any signal but a stop gives up the question when the program goes on after it. */
			if (client_ask_signals[index] != SIGTSTP &&
			    client_ask_signals[index] != SIGTTIN &&
			    client_ask_signals[index] != SIGTTOU)
				ended = 1;
			(void)raise(client_ask_signals[index]);
		}

		/* Reports a question a signal ended. */
		if (ended) {
			error = EINTR;
			break;
		}
	}

	/* Gives the terminal back its settings if a try could not (it was in the background). */
	if (quieted)
		(void)tcsetattr(descriptor, TCSAFLUSH, &original);

	/* Closes the terminal. */
	close(descriptor);

	/* Reports an answer that could not be read. */
	if (error != 0)
		return error;

	/* Succeeded: out holds the answer. */
	return 0;
}

/*
 * Returns the time of a monotonic clock in milliseconds.
 */
uint64_t
ssh_client_now_ms(void)
{
	struct timespec now;
	uint64_t milliseconds;
	int status;

	/* Reads the clock; a clock that cannot be read counts as time 0. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return 0;

	/* Converts seconds and nanoseconds to milliseconds. */
	milliseconds = (uint64_t)now.tv_sec * 1000U;
	milliseconds += (uint64_t)now.tv_nsec / 1000000U;

	/* Reports the time. */
	return milliseconds;
}

/*
 * Joins two strings into out, refusing a result that does not fit.
 */
static int
client_copy(
	char *out,
	size_t capacity,
	const char *first,
	const char *second)
{
	size_t first_size;
	size_t second_size;

	/* Measures both parts. */
	first_size = strlen(first);
	second_size = strlen(second);

	/* Refuses a result that would not fit with its NUL. */
	if (first_size >= capacity)
		return ENAMETOOLONG;
	if (second_size >= capacity - first_size)
		return ENAMETOOLONG;

	/* Copies the two parts one after the other. */
	memcpy(out, first, first_size);
	memcpy(out + first_size, second, second_size);
	out[first_size + second_size] = '\0';

	/* Succeeded: out holds the joined string. */
	return 0;
}

/*
 * Shows prompt on the terminal and reads the answer into out, with the
 * echo off when echo is 0.  *quieted says the terminal still has the echo
 * off from an earlier try, whose settings before that are in original; it
 * is 0 again once they are back, which a program in the background may
 * not manage.  Returns 0, EINTR (a caught signal came), EMSGSIZE or the
 * error of the system.
 */
static int
client_ask_once(
	int descriptor,
	const char *prompt,
	int echo,
	char *out,
	size_t capacity,
	struct termios *original,
	int *quieted)
{
	struct termios quiet;
	ssize_t written;
	size_t length;
	int status;
	int error;

	/* Shows the question. */
	error = 0;
	length = strlen(prompt);
	written = write(descriptor, prompt, length);
	if (written < 0)
		error = errno;

	/* Turns the echo off for a secret answer, keeping the settings to put back. */
	if (error == 0 && !echo) {
		status = 0;
		if (!*quieted)
			status = tcgetattr(descriptor, original);

		/* Quiets a copy of them. */
		if (status == 0) {
			quiet = *original;
			quiet.c_lflag &= ~(tcflag_t)ECHO;
			status = tcsetattr(descriptor, TCSAFLUSH, &quiet);
		}

		/* A terminal that keeps echoing is not asked for a secret. */
		if (status != 0)
			error = errno;
		else
			*quieted = 1;
	}

	/* Reads the answer. */
	if (error == 0)
		error = client_read_line(descriptor, out, capacity);

	/* Puts the echo back and ends the line the user could not see. */
	if (*quieted) {
		for (;;) {
			status = tcsetattr(descriptor, TCSAFLUSH, original);
			if (status == 0 || errno != EINTR)
				break;

			/* A program in the background cannot set the terminal until it is continued. */
			if (client_ask_arrived[CLIENT_ASK_TTOU])
				break;
		}

		/* The settings are back unless the program is in the background. */
		if (status == 0)
			*quieted = 0;

		/* Ends the line. */
		written = write(descriptor, "\n", 1);
		(void)written;
	}

	/* Reports a question that was not answered. */
	if (error != 0)
		return error;

	/* Succeeded: out holds the answer. */
	return 0;
}

/*
 * Installs client_ask_handler for each of client_ask_signals that is not
 * ignored, noting in saved what was there and in caught which were taken.
 * The handler does not restart the read it interrupts.
 */
static void
client_ask_catch(
	struct sigaction *saved,
	int *caught)
{
	struct sigaction action;
	unsigned index;
	int status;

	/* The handler only notes the signal. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = client_ask_handler;
	sigemptyset(&action.sa_mask);
	action.sa_flags = 0;

	/* Takes each signal the program was not started to ignore. */
	for (index = 0; index < CLIENT_ASK_SIGNALS; index++) {
		caught[index] = 0;
		status = sigaction(client_ask_signals[index], NULL, &saved[index]);
		if (status != 0 || saved[index].sa_handler == SIG_IGN)
			continue;

		/* Takes it. */
		status = sigaction(client_ask_signals[index], &action, NULL);
		if (status == 0)
			caught[index] = 1;
	}
}

/*
 * Puts back what client_ask_catch replaced.
 */
static void
client_ask_release(
	const struct sigaction *saved,
	const int *caught)
{
	unsigned index;

	/* Restores each signal that was taken. */
	for (index = 0; index < CLIENT_ASK_SIGNALS; index++) {
		if (caught[index])
			(void)sigaction(client_ask_signals[index], &saved[index], NULL);
	}
}

/*
 * Notes that a signal of client_ask_signals arrived.
 */
static void
client_ask_handler(
	int number)
{
	unsigned index;

	/* Marks the signal's place in the list. */
	for (index = 0; index < CLIENT_ASK_SIGNALS; index++) {
		if (client_ask_signals[index] == number)
			client_ask_arrived[index] = 1;
	}
}

/*
 * Reports whether a caught signal arrived.
 */
static int
client_ask_signalled(void)
{
	unsigned index;

	/* Looks for any mark. */
	for (index = 0; index < CLIENT_ASK_SIGNALS; index++) {
		if (client_ask_arrived[index])
			return 1;
	}

	/* None came. */
	return 0;
}

/*
 * Reads one line from the terminal into out, without its LF; a line that
 * does not fit is read to its end and refused.  A caught signal stops the
 * reading (EINTR).
 */
static int
client_read_line(
	int descriptor,
	char *out,
	size_t capacity)
{
	char byte;
	ssize_t count;
	size_t length;
	int signalled;
	int too_long;

	/* Reads byte by byte up to the end of the line. */
	length = 0;
	too_long = 0;
	for (;;) {
		/* Stops for a signal that is waiting to act. */
		signalled = client_ask_signalled();
		if (signalled) {
			ssh_wipe(out, capacity);
			return EINTR;
		}

		/* Takes the next byte. */
		count = read(descriptor, &byte, 1);

		/* Takes a read a signal cut short again, from the check above; the end of input ends the line. */
		if (count < 0 && errno == EINTR)
			continue;
		if (count <= 0)
			break;

		/* Stops at the end of the line. */
		if (byte == '\n')
			break;

		/* Keeps the byte while there is room; a carriage return is not part of the answer. */
		if (byte == '\r')
			continue;
		if (length + 1 >= capacity) {
			too_long = 1;
			continue;
		}

		/* Stores the byte and counts it. */
		out[length] = byte;
		length++;
	}

	/* Ends the answer, and wipes a line that did not fit. */
	out[length] = '\0';
	byte = 0;
	if (too_long) {
		ssh_wipe(out, capacity);
		return EMSGSIZE;
	}

	/* Succeeded: out holds the line. */
	return 0;
}
