/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connections of scp and sftp (xfer-link.h): the child process, the
 * two pipes, the signals and the end of the child.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "xfer-link.h"

/* The bytes read from the child at once and kept until the client takes them. */
#define LINK_READ_SIZE		32768U

/* The longest the waits sleep before they look at the signals again. */
#define LINK_POLL_MS		250

/* The longest status text kept for a message. */
#define LINK_STATUS_MAX		256U

/* The most arguments the options of the user add to ssh's command line. */
#define LINK_ARGUMENTS_MAX	256U

/* The arguments every ssh is given, before the user's: they keep the config from doing anything else. */
#define LINK_FIXED_ARGUMENTS	6U

/* How long the child has to end by itself, and after SIGTERM, in microseconds. */
#define LINK_END_WAIT_US	2000000

/* The most links xfer_link_poll serves together. */
#define LINK_POLL_MAX		2U

/*
 * One connection: the client, the child and the two ends of its pipes
 * (-1 once closed), the bytes read that the client has not yet taken,
 * and the last status text for a message.
 */
struct xfer_link {
	struct sftp_client *client;
	pid_t child;
	int to_child;
	int from_child;
	size_t pending_offset;
	size_t pending_size;
	uint32_t status_code;
	size_t status_size;
	uint8_t status_text[LINK_STATUS_MAX];
	uint8_t pending[LINK_READ_SIZE];
};

/*
 * How many times a stop signal has arrived.  Only the handler writes it;
 * it only grows, so a wait notices a new signal by the change.
 */
static volatile sig_atomic_t link_stop_count;

/* The last stop signal, or 0; written by the handler with the count. */
static volatile sig_atomic_t link_stop_number;

/* Set once the handlers are installed, which lasts as long as the program. */
static int link_signals_installed;

static void link_install_signals(void);
static void link_note_signal(int number);
static int link_spawn(const struct xfer_link_options *options, const struct xfer_place *place, struct xfer_link *link);
static int link_make_arguments(const struct xfer_link_options *options, const struct xfer_place *place, char *port, size_t port_size, const char **arguments);
static void link_run_child(const char *const *arguments, const int *to_child, const int *from_child);
static int link_make_pipe(int *ends);
static int link_set_flags(int descriptor, int non_blocking);
static int link_feed(struct xfer_link *link);
static void link_read(struct xfer_link *link);
static void link_write(struct xfer_link *link);
static int link_wait_child(struct xfer_link *link, int *status, int64_t until_us);
static void link_free(struct xfer_link *link);

/*
 * Starts a connection and waits for the server's VERSION.
 */
int
xfer_link_open(
	const struct xfer_link_options *options,
	const struct xfer_place *place,
	struct xfer_link **link)
{
	struct xfer_link *made;
	struct sftp_client_reply reply;
	unsigned before;
	unsigned now;
	int error;

	/* Refuses a host that ssh would take for an option before anything starts. */
	*link = NULL;
	if (options->server == NULL) {
		if (place->host == NULL ||
		    place->host[0] == '\0' ||
		    place->host[0] == '-')
			return EINVAL;
	}

	/* The signals are counted from here on. */
	link_install_signals();
	before = xfer_link_stop_requests();

	/* Makes the state and the client, which queues INIT. */
	made = malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Nothing is open yet. */
	memset(made, 0, sizeof(*made));
	made->child = -1;
	made->to_child = -1;
	made->from_child = -1;
	error = sftp_client_open(&made->client);
	if (error != 0) {
		link_free(made);
		return error;
	}

	/* Starts the child; one that did start is waited for. */
	error = link_spawn(options, place, made);
	if (error != 0) {
		if (made->child > 0)
			(void)xfer_link_close(made);
		else
			link_free(made);

		/* Reports why the child could not be used. */
		return error;
	}

	/* Waits for VERSION; a signal here ends the child at once. */
	error = xfer_link_step(made, &reply);
	now = xfer_link_stop_requests();
	if (error == 0 && now != before)
		error = EINTR;

	/* A child still running after a signal is told to end at once. */
	if (error == EINTR && made->child > 0)
		(void)kill(made->child, SIGTERM);

	/* A connection that did not come up is ended. */
	if (error != 0) {
		(void)xfer_link_close(made);
		return error;
	}

	/* Succeeded: the caller owns the connection. */
	*link = made;
	return 0;
}

/*
 * Returns the SFTP client of a connection.
 */
struct sftp_client *
xfer_link_client(
	struct xfer_link *link)
{
	/* The client lives as long as the connection. */
	return link->client;
}

/*
 * Takes a reply already received.
 */
int
xfer_link_next(
	struct xfer_link *link,
	struct sftp_client_reply *reply)
{
	int error;

	/* Gives the client what was read before. */
	error = link_feed(link);
	if (error != 0)
		return EPIPE;

	/* Takes a whole reply when there is one. */
	error = sftp_client_next(link->client, reply);
	if (error != 0) {
		/* A broken stream ends the connection. */
		if (error != EAGAIN)
			return EPIPE;

		/* Nothing more can come once the child has closed its output. */
		if (link->from_child < 0 && link->pending_size == 0)
			return EPIPE;

		/* No reply yet. */
		return EAGAIN;
	}

	/* Succeeded: reply holds the next reply. */
	return 0;
}

/*
 * Waits for one reply.
 */
int
xfer_link_step(
	struct xfer_link *link,
	struct sftp_client_reply *reply)
{
	struct xfer_link *links[1];
	unsigned before;
	unsigned now;
	int error;

	/* Waits until a reply is whole; a signal that arrives during this call ends it. */
	before = xfer_link_stop_requests();
	links[0] = link;
	for (;;) {
		error = xfer_link_next(link, reply);
		if (error != EAGAIN)
			return error;

		/* A signal that arrived ends the wait. */
		now = xfer_link_stop_requests();
		if (now != before)
			return EINTR;

		/* Moves bytes until a reply may be whole. */
		error = xfer_link_poll(links, 1U, LINK_POLL_MS);
		if (error != 0)
			return EPIPE;
	}
}

/*
 * Moves the bytes of one or two connections.
 */
int
xfer_link_poll(
	struct xfer_link *const *links,
	unsigned count,
	int timeout_ms)
{
	struct pollfd descriptors[LINK_POLL_MAX * 2U];
	struct xfer_link *owners[LINK_POLL_MAX * 2U];
	struct xfer_link *link;
	const uint8_t *output;
	size_t size;
	unsigned used;
	unsigned index;
	int ready;

	/* Watches each open pipe that has something to do. */
	used = 0;
	for (index = 0; index < count && index < LINK_POLL_MAX; index++) {
		link = links[index];
		if (link->from_child >= 0 && link->pending_size == 0) {
			descriptors[used].fd = link->from_child;
			descriptors[used].events = POLLIN;
			owners[used] = link;
			used++;
		}

		/* The output is watched only while requests wait to be written. */
		output = sftp_client_output(link->client, &size);
		if (link->to_child >= 0 && output != NULL) {
			descriptors[used].fd = link->to_child;
			descriptors[used].events = POLLOUT;
			owners[used] = link;
			used++;
		}
	}

	/* Waits no longer than the signals allow. */
	if (timeout_ms < 0 || timeout_ms > LINK_POLL_MS)
		timeout_ms = LINK_POLL_MS;

	/* Waits for the pipes. */
	ready = poll(descriptors, used, timeout_ms);
	if (ready < 0 && errno != EINTR)
		return errno;

	/* Nothing is ready, or the wait was interrupted. */
	if (ready <= 0)
		return 0;

	/* Moves what is ready. */
	for (index = 0; index < used; index++) {
		if (descriptors[index].revents == 0)
			continue;

		/* Reads from a child or writes to it. */
		if (descriptors[index].events == POLLIN)
			link_read(owners[index]);
		else
			link_write(owners[index]);
	}

	/* Succeeded: the pipes were served. */
	return 0;
}

/*
 * Ends a connection and its child.
 */
int
xfer_link_close(
	struct xfer_link *link)
{
	pid_t waited;
	int64_t now;
	int status;
	int ended;

	/* The end of its input tells the child to finish. */
	status = 0;
	if (link->to_child >= 0) {
		(void)close(link->to_child);
		link->to_child = -1;
	}

	/* Waits for it, then presses harder. */
	ended = 0;
	if (link->child > 0) {
		now = xfer_clock_us();
		ended = link_wait_child(link, &status, now + LINK_END_WAIT_US);
		if (!ended) {
			(void)kill(link->child, SIGTERM);
			now = xfer_clock_us();
			ended = link_wait_child(link, &status, now + LINK_END_WAIT_US);
		}

		/* A child that ignores SIGTERM is killed, which cannot be refused. */
		if (!ended) {
			(void)kill(link->child, SIGKILL);
			do {
				waited = waitpid(link->child, &status, 0);
			} while (waited < 0 && errno == EINTR);
		}
	}

	/* Frees the connection. */
	link_free(link);

	/* Reports 255 for a child ended by a signal, its status otherwise. */
	if (!WIFEXITED(status))
		return 255;

	/* Succeeded: the child's own exit status. */
	return WEXITSTATUS(status);
}

/*
 * Keeps the status of a reply.
 */
void
xfer_link_keep_status(
	struct xfer_link *link,
	uint32_t code,
	const uint8_t *text,
	size_t size)
{
	/* A long text is cut; the message only shows its start. */
	link->status_code = code;
	if (size > LINK_STATUS_MAX)
		size = LINK_STATUS_MAX;

	/* An empty text copies nothing. */
	if (size > 0)
		memcpy(link->status_text, text, size);

	/* Keeps how much was copied. */
	link->status_size = size;
}

/*
 * Returns the text of the status kept.
 */
const uint8_t *
xfer_link_status_text(
	const struct xfer_link *link,
	size_t *size)
{
	/* The text is not a string: it has its size. */
	*size = link->status_size;

	/* Succeeded: the bytes kept. */
	return link->status_text;
}

/*
 * Returns the number of stop requests.
 */
unsigned
xfer_link_stop_requests(void)
{
	/* The handler only ever adds. */
	return (unsigned)link_stop_count;
}

/*
 * Returns the last stop signal.
 */
int
xfer_link_stop_signal(void)
{
	/* 0 until a signal arrives. */
	return (int)link_stop_number;
}

/*
 * Counts the signals that end the program, leaving ignored ones ignored,
 * and ignores SIGPIPE, which a write to a dead child would raise.
 */
static void
link_install_signals(void)
{
	static const int numbers[] = { SIGINT, SIGTERM, SIGHUP };
	struct sigaction action;
	struct sigaction before;
	unsigned index;
	int failed;

	/* Once is enough. */
	if (link_signals_installed)
		return;

	/* Marks them installed. */
	link_signals_installed = 1;

	/* The handler only notes the signal; no SA_RESTART, so a wait returns. */
	for (index = 0; index < sizeof(numbers) / sizeof(numbers[0]); index++) {
		failed = sigaction(numbers[index], NULL, &before);
		if (failed != 0 || before.sa_handler == SIG_IGN)
			continue;

		/* Takes a signal the program was not started to ignore. */
		memset(&action, 0, sizeof(action));
		action.sa_handler = link_note_signal;
		sigemptyset(&action.sa_mask);
		(void)sigaction(numbers[index], &action, NULL);
	}

	/* A write to a closed pipe fails with EPIPE instead. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_IGN;
	sigemptyset(&action.sa_mask);
	(void)sigaction(SIGPIPE, &action, NULL);

	/* The child is waited for, so its end must not be thrown away. */
	action.sa_handler = SIG_DFL;
	(void)sigaction(SIGCHLD, &action, NULL);
}

/* Notes a stop signal. */
static void
link_note_signal(
	int number)
{
	/* Only these two variables change in a handler. */
	link_stop_number = number;
	link_stop_count++;
}

/* Makes the pipes and starts the child with them. */
static int
link_spawn(
	const struct xfer_link_options *options,
	const struct xfer_place *place,
	struct xfer_link *link)
{
	const char *arguments[LINK_FIXED_ARGUMENTS + LINK_ARGUMENTS_MAX + 12U];
	char port[16];
	int to_child[2];
	int from_child[2];
	pid_t child;
	int error;

	/* Builds the command line. */
	error = link_make_arguments(options, place, port, sizeof(port), arguments);
	if (error != 0)
		return error;

	/* Makes the two pipes, none of them inherited by a later child. */
	error = link_make_pipe(to_child);
	if (error != 0)
		return error;

	/* And the pipe for the replies. */
	error = link_make_pipe(from_child);
	if (error != 0) {
		(void)close(to_child[0]);
		(void)close(to_child[1]);
		return error;
	}

	/* Starts the child. */
	child = fork();
	if (child < 0) {
		error = errno;
		(void)close(to_child[0]);
		(void)close(to_child[1]);
		(void)close(from_child[0]);
		(void)close(from_child[1]);
		return error;
	}

	/* In the child, the pipes become its standard streams. */
	if (child == 0)
		link_run_child(arguments, to_child, from_child);

	/* This side keeps one end of each and does not block on them. */
	(void)close(to_child[0]);
	(void)close(from_child[1]);
	link->child = child;
	link->to_child = to_child[1];
	link->from_child = from_child[0];
	error = link_set_flags(link->to_child, 1);
	if (error != 0)
		return error;

	/* The read end does not block either. */
	error = link_set_flags(link->from_child, 1);
	if (error != 0)
		return error;

	/* Succeeded: the child runs. */
	return 0;
}

/*
 * Writes the command line of the child into arguments, ended by NULL.
 * port is the room for the port's digits.
 */
static int
link_make_arguments(
	const struct xfer_link_options *options,
	const struct xfer_place *place,
	char *port,
	size_t port_size,
	const char **arguments)
{
	static const char *const fixed[LINK_FIXED_ARGUMENTS] = {
		"-oPermitLocalCommand=no", "-oClearAllForwardings=yes", "-oRemoteCommand=none",
		"-oRequestTTY=no", "-oControlMaster=no", "-oForwardAgent=no"
	};
	unsigned count;
	unsigned index;
	const char *slash;

	/* A server program run here takes no arguments. */
	if (options->server != NULL) {
		arguments[0] = options->server;
		arguments[1] = NULL;
		return 0;
	}

	/* ssh, then the settings that come first and so win over the config. */
	if (options->ssh_argument_count > LINK_ARGUMENTS_MAX)
		return E2BIG;

	/* The command starts with the program. */
	count = 0;
	arguments[count] = options->ssh;
	count++;
	for (index = 0; index < LINK_FIXED_ARGUMENTS; index++) {
		arguments[count] = fixed[index];
		count++;
	}

	/* The user's options, in the order written. */
	for (index = 0; index < options->ssh_argument_count; index++) {
		arguments[count] = options->ssh_arguments[index];
		count++;
	}

	/* The port of the place, when one was given. */
	if (place->port != 0) {
		(void)snprintf(port, port_size, "%u", place->port);
		arguments[count] = "-p";
		count++;
		arguments[count] = port;
		count++;
	}

	/* The user goes through -l, never joined to the host. */
	if (place->user != NULL) {
		arguments[count] = "-l";
		count++;
		arguments[count] = place->user;
		count++;
	}

	/* The subsystem is what the host runs; a path is a command run there instead. */
	slash = strchr(options->subsystem, '/');
	if (slash == NULL) {
		arguments[count] = "-s";
		count++;
	}

	/* The host goes after "--", then what runs there. */
	arguments[count] = "--";
	count++;
	arguments[count] = place->host;
	count++;
	arguments[count] = options->subsystem;
	count++;
	arguments[count] = NULL;

	/* Succeeded: the command line is complete. */
	return 0;
}

/* Runs the program of the child; does not return. */
static void
link_run_child(
	const char *const *arguments,
	const int *to_child,
	const int *from_child)
{
	struct sigaction action;
	int moved;

	/* ^C reaches the parent only, which ends the child when it must. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_IGN;
	sigemptyset(&action.sa_mask);
	(void)sigaction(SIGINT, &action, NULL);
	action.sa_handler = SIG_DFL;
	(void)sigaction(SIGPIPE, &action, NULL);

	/* The read end of one pipe becomes the input. */
	moved = dup2(to_child[0], STDIN_FILENO);
	if (moved < 0)
		_exit(255);

	/* The write end of the other becomes the output. */
	moved = dup2(from_child[1], STDOUT_FILENO);
	if (moved < 0)
		_exit(255);

	/* A pipe end that already had the number keeps it through exec. */
	(void)fcntl(STDIN_FILENO, F_SETFD, 0);
	(void)fcntl(STDOUT_FILENO, F_SETFD, 0);

	/* The argument vector is not changed by exec. */
	(void)execvp(arguments[0], (char *const *)arguments);
	(void)fprintf(stderr, "exec: %s: %s\n", arguments[0], strerror(errno));
	_exit(255);
}

/* Makes a pipe whose ends are closed in a program run later. */
static int
link_make_pipe(
	int *ends)
{
	int failed;
	int error;

	/* Makes the pipe. */
	failed = pipe(ends);
	if (failed != 0)
		return errno;

	/* Marks both ends. */
	error = link_set_flags(ends[0], 0);
	if (error == 0)
		error = link_set_flags(ends[1], 0);

	/* A pipe that cannot be set up is closed. */
	if (error != 0) {
		(void)close(ends[0]);
		(void)close(ends[1]);
		return error;
	}

	/* Succeeded: the two ends are ready. */
	return 0;
}

/* Sets FD_CLOEXEC, and O_NONBLOCK when asked. */
static int
link_set_flags(
	int descriptor,
	int non_blocking)
{
	int flags;
	int failed;

	/* The descriptor's flag. */
	failed = fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	if (failed < 0)
		return errno;

	/* A descriptor left blocking needs no more. */
	if (!non_blocking)
		return 0;

	/* The file's flag. */
	flags = fcntl(descriptor, F_GETFL);
	if (flags < 0)
		return errno;

	/* Adds O_NONBLOCK to the flags there. */
	failed = fcntl(descriptor, F_SETFL, flags | O_NONBLOCK);
	if (failed < 0)
		return errno;

	/* Succeeded: reads and writes return at once. */
	return 0;
}

/* Gives the client as much of the bytes read as it takes. */
static int
link_feed(
	struct xfer_link *link)
{
	size_t taken;
	int error;

	/* Nothing to give. */
	if (link->pending_size == 0)
		return 0;

	/* The client takes less when its buffer is full. */
	error = sftp_client_input(link->client, link->pending + link->pending_offset, link->pending_size, &taken);
	if (error != 0)
		return error;

	/* Moves past what the client took. */
	link->pending_offset += taken;
	link->pending_size -= taken;

	/* Succeeded: what is left waits for the next call. */
	return 0;
}

/* Reads from the child, closing the pipe at its end or on a failure. */
static void
link_read(
	struct xfer_link *link)
{
	ssize_t got;

	/* Reads into the empty buffer. */
	got = read(link->from_child, link->pending, sizeof(link->pending));
	if (got > 0) {
		link->pending_offset = 0;
		link->pending_size = (size_t)got;
		return;
	}

	/* A read that would block or was interrupted is tried again later. */
	if (got < 0 &&
	    (errno == EAGAIN ||
	     errno == EINTR))
		return;

	/* The child has nothing more to say. */
	(void)close(link->from_child);
	link->from_child = -1;
}

/* Writes queued requests to the child. */
static void
link_write(
	struct xfer_link *link)
{
	const uint8_t *output;
	size_t size;
	ssize_t sent;

	/* Takes the queued bytes. */
	output = sftp_client_output(link->client, &size);
	if (output == NULL)
		return;

	/* Writes what the pipe takes. */
	sent = write(link->to_child, output, size);
	if (sent > 0) {
		sftp_client_written(link->client, (size_t)sent);
		return;
	}

	/* A write that would block or was interrupted is tried again later. */
	if (sent < 0 &&
	    (errno == EAGAIN ||
	     errno == EINTR))
		return;

	/* The child reads no more; its last replies are still read. */
	(void)close(link->to_child);
	link->to_child = -1;
}

/*
 * Waits until until_us for the child to end, reading away what it still
 * writes so it cannot block.  Returns 1 with its status once it ended.
 */
static int
link_wait_child(
	struct xfer_link *link,
	int *status,
	int64_t until_us)
{
	struct pollfd descriptor;
	char discard[4096];
	int64_t now;
	pid_t waited;
	ssize_t got;
	int ready;

	/* Looks for the end of the child while its output drains. */
	for (;;) {
		waited = waitpid(link->child, status, WNOHANG);
		if (waited == link->child)
			return 1;

		/* A child that cannot be waited for is gone. */
		if (waited < 0 && errno != EINTR) {
			*status = 0x7f;
			return 1;
		}

		/* Gives up for this round when the time is over. */
		now = xfer_clock_us();
		if (now >= until_us)
			return 0;

		/* Sleeps a little, or until there is output to drop. */
		descriptor.fd = link->from_child;
		descriptor.events = POLLIN;
		descriptor.revents = 0;
		ready = poll(&descriptor, 1U, 10);
		if (ready > 0 && link->from_child >= 0) {
			got = read(link->from_child, discard, sizeof(discard));
			if (got == 0) {
				(void)close(link->from_child);
				link->from_child = -1;
			}
		}
	}
}

/* Releases the pipes, the client and the state. */
static void
link_free(
	struct xfer_link *link)
{
	/* Closes what is still open. */
	if (link->to_child >= 0)
		(void)close(link->to_child);

	/* And the read end. */
	if (link->from_child >= 0)
		(void)close(link->from_child);

	/* Releases the client and the state. */
	sftp_client_close(link->client);
	free(link);
}
