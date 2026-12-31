/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The remotefiles command (command.h).  It talks to the parent through the
 * client (client.h) and waits for what it asked for.
 *
 * An SMB URL that names no share is tried first; the shared folders the server
 * tells are listed and the user picks one of them, which is then saved and
 * connected.
 *
 * It answers the questions of the one server it connects when it has a
 * terminal to ask on, or a password to give (--password-fd).  A password is
 * read from the terminal with the echo off, or from the descriptor named; it
 * is kept in one buffer and wiped once it was handed over.  Nothing of it is
 * printed.
 *
 * The messages of the command are not translated, as those of the other
 * commands.
 */

#include "userland/desktop/remotefiles/command.h"

#include "userland/desktop/remotefiles/client.h"
#include "userland/desktop/remotefiles/target.h"
#include "userland/desktop/remotefiles/words.h"

#include "src/libc/columns.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

/* The name the parent's clients are told. */
#define COMMAND_NAME		"remotefiles"

/* The longest sleep, so that the time based choices are made. */
#define COMMAND_SLEEP_MS	200LL

/* A state as before the request is believed after this, one that never changed to anything after this. */
#define COMMAND_SHOWN_MS	5000LL
#define COMMAND_OFF_MS		15000LL

/* How long a disconnection gets to be seen. */
#define COMMAND_LEAVE_MS	20000LL

/* The longest password, and line of the terminal, with the NUL. */
#define COMMAND_SECRET_SIZE	1025U

/* The widest the names of shared folders are padded to, in columns. */
#define COMMAND_NAME_WIDTH	32U

/* The signals a question waits for with the terminal changed. */
#define COMMAND_SIGNALS		4U

/* What the command was asked for. */
struct command_options {
	const char *argument;		/* the URL or the name */
	const char *name;		/* --name */
	const char *key;		/* --key */
	int no_login;
	int no_remember;
	int no_connect;
	int force;
	int discard;
	int password_fd;		/* -1: none */
};

/* One run of the command; it lives in rf_command_main. */
struct command {
	struct rf_client *client;
	int wake[2];			/* the client's news */
	int64_t wake_ms;		/* when the next step is wanted */
	int listed;			/* the list was read from the parent that is there */
	int tty;			/* there is a terminal to ask on */
	char password[COMMAND_SECRET_SIZE];
	int have_password;		/* --password-fd's, not used yet */
	int used_password;
	int gave_up;			/* the user said no: what is asked after it is turned down too */
	const char *testing;		/* the host while the questions of its test are answered, else NULL */
	int kept_password;		/* password holds what a test was answered, for the connection */
};

/* The signal that arrived while a question waited, and the pipe it wakes the wait by. */
static volatile sig_atomic_t command_signal_number;
static volatile sig_atomic_t command_signal_fd = -1;

static int command_usage(void);
static int command_parse(int argc, char **argv, struct command_options *options);
static int command_run(const char *verb, struct command *command, const struct command_options *options);
static int command_read_password(int descriptor, char *out, size_t size);
static int command_add(struct command *command, const struct command_options *options);
static int command_add_entry(const struct command_options *options, struct rf_registration *entry);
static int command_choose(struct command *command, struct rf_registration *entry);
static int command_shares(struct command *command, struct rf_registration *entry, const struct rf_client_result *result);
static void command_unlisted(const struct rf_registration *entry, const struct rf_client_result *result);
static void command_example(const struct rf_registration *entry, char *url, size_t size);
static size_t command_number(const char *line, size_t most);
static size_t command_width(const char *text);
static int command_listed(const struct columns_range *table, size_t count, uint32_t value);
static int command_list(struct command *command);
static int command_connect(struct command *command, const struct command_options *options);
static int command_disconnect(struct command *command, const struct command_options *options);
static int command_remove(struct command *command, const struct command_options *options);
static int command_leave(struct command *command, const struct rf_client_server *server, const struct command_options *options);
static int command_lookup(struct command *command, const char *name, struct rf_client_server *server);
static int command_open(struct command *command);
static void command_notify(void *context);
static void command_step(struct command *command);
static void command_wait(struct command *command);
static int command_ready(struct command *command);
static int command_result(struct command *command, uint32_t ticket, struct rf_client_result *result);
static const struct rf_client_server *command_server(const struct command *command, const char *id);
static int command_reach(struct command *command, const char *id, const char *name);
static int command_answer_one(struct command *command, const char *id, const char *name);
static void command_unasked(const struct command *command, const char *name);
static int command_question(struct command *command, const struct rf_client_question *question, const char *name);
static int command_answer_secret(struct command *command, const struct rf_client_question *question, const char *name, const char *prompt);
static int command_answer_yes(struct command *command, const struct rf_client_question *question, const char *name, const char *prompt);
static void command_needs(const char *name);
static void command_failed(const struct rf_client_server *server);
static void command_refused(const struct rf_client_result *result, const char *name);
static void command_busy(uint32_t busy);
static void command_changes(uint32_t pending, const char *name, const char *tail);
static int command_ask(const char *prompt, int echo, char *out, size_t size);
static int command_ask_read(int terminal, int wake, char *out, size_t size);
static void command_on_signal(int number);
static void command_printable(char *out, size_t size, const char *text);
static int64_t command_now_ms(void);

/*
 * Runs the command.
 */
int
rf_command_main(
	int argc,
	char **argv)
{
	struct command command;
	struct command_options options;
	const char *verb;
	int status;
	int error;

	(void)signal(SIGPIPE, SIG_IGN);

	/* Without a verb there is nothing to do: main opens the window then, and this is reached only without a desktop. */
	if (argc < 2)
		return command_usage();
	verb = argv[1];
	status = command_parse(argc, argv, &options);
	if (status != 0)
		return status;

	/* A password given by a descriptor is read at once, so its writer may end. */
	memset(&command, 0, sizeof(command));
	command.wake[0] = -1;
	command.wake[1] = -1;
	command.tty = isatty(STDIN_FILENO);
	if (options.password_fd >= 0) {
		error = command_read_password(options.password_fd, command.password, sizeof(command.password));
		if (error != 0) {
			fprintf(stderr, "remotefiles: the password cannot be read: %s\n", strerror(error));
			explicit_bzero(command.password, sizeof(command.password));
			return 1;
		}
		command.have_password = 1;
	}

	status = command_run(verb, &command, &options);

	/* Lets go; a password not used is wiped too. */
	rf_client_close(command.client);
	if (command.wake[0] >= 0)
		(void)close(command.wake[0]);
	if (command.wake[1] >= 0)
		(void)close(command.wake[1]);
	explicit_bzero(command.password, sizeof(command.password));
	(void)fflush(stdout);
	return status;
}

/* Says how the command is called; the exit status 2. */
static int
command_usage(
	void)
{
	fprintf(stderr,
		"usage: remotefiles add URL [--name NAME] [--key FILE] [--no-login] [--no-remember] [--no-connect] [--password-fd N]\n"
		"       remotefiles list\n"
		"       remotefiles connect NAME [--password-fd N]\n"
		"       remotefiles disconnect NAME [--force]\n"
		"       remotefiles remove NAME [--force] [--discard]\n"
		"URL: sftp://[user@]host[:port][/path] or smb://[user@]host[:port][/share[/folder]]\n");
	return 2;
}

/* Reads the options of a verb; 0, or the exit status 2 after the usage. */
static int
command_parse(
	int argc,
	char **argv,
	struct command_options *options)
{
	const char *verb;
	const char *word;
	char *end;
	long number;
	int index;
	int add;
	int connect;
	int leaving;
	int removing;
	int list;
	int same;
	int taken;

	memset(options, 0, sizeof(*options));
	options->password_fd = -1;
	verb = argv[1];
	add = strcmp(verb, "add") == 0;
	connect = strcmp(verb, "connect") == 0;
	leaving = strcmp(verb, "disconnect") == 0;
	removing = strcmp(verb, "remove") == 0;
	list = strcmp(verb, "list") == 0;
	if (add == 0 && connect == 0 && leaving == 0 && removing == 0 && list == 0)
		return command_usage();

	for (index = 2; index < argc; index++) {
		word = argv[index];

		/* What is not an option is the URL or the name, once. */
		if (word[0] != '-' || word[1] == '\0') {
			if (options->argument != NULL || list != 0)
				return command_usage();
			options->argument = word;
			continue;
		}

		/* The flags each verb takes. */
		taken = 0;
		same = strcmp(word, "--force");
		if (same == 0 && (leaving != 0 || removing != 0)) {
			options->force = 1;
			taken = 1;
		}
		same = strcmp(word, "--discard");
		if (same == 0 && removing != 0) {
			options->discard = 1;
			taken = 1;
		}
		same = strcmp(word, "--no-login");
		if (same == 0 && add != 0) {
			options->no_login = 1;
			taken = 1;
		}
		same = strcmp(word, "--no-remember");
		if (same == 0 && add != 0) {
			options->no_remember = 1;
			taken = 1;
		}
		same = strcmp(word, "--no-connect");
		if (same == 0 && add != 0) {
			options->no_connect = 1;
			taken = 1;
		}
		if (taken != 0)
			continue;

		/* The options with a value. */
		if (index + 1 >= argc)
			return command_usage();
		index++;
		same = strcmp(word, "--name");
		if (same == 0 && add != 0) {
			options->name = argv[index];
			continue;
		}
		same = strcmp(word, "--key");
		if (same == 0 && add != 0) {
			options->key = argv[index];
			continue;
		}
		same = strcmp(word, "--password-fd");
		if (same == 0 && (add != 0 || connect != 0)) {
			end = NULL;
			number = strtol(argv[index], &end, 10);
			if (end == argv[index] || *end != '\0' || number < 0 || number > 1023)
				return command_usage();
			options->password_fd = (int)number;
			continue;
		}

		return command_usage();
	}

	/* Every verb but list names one thing. */
	if (list == 0 && options->argument == NULL)
		return command_usage();

	/* Succeeded. */
	return 0;
}

/* Does one verb. */
static int
command_run(
	const char *verb,
	struct command *command,
	const struct command_options *options)
{
	int same;

	same = strcmp(verb, "add");
	if (same == 0)
		return command_add(command, options);
	same = strcmp(verb, "list");
	if (same == 0)
		return command_list(command);
	same = strcmp(verb, "connect");
	if (same == 0)
		return command_connect(command, options);
	same = strcmp(verb, "disconnect");
	if (same == 0)
		return command_disconnect(command, options);
	return command_remove(command, options);
}

/* Reads one line of a descriptor, without its end; 0 or an errno. */
static int
command_read_password(
	int descriptor,
	char *out,
	size_t size)
{
	size_t used;
	ssize_t count;
	char byte;

	/* Byte by byte, so that nothing after the line is taken. */
	used = 0U;
	for (;;) {
		count = read(descriptor, &byte, 1U);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0)
			return errno;
		if (count == 0 || byte == '\n')
			break;
		if (used + 1U >= size)
			return EMSGSIZE;
		out[used++] = byte;
	}
	if (used > 0U && out[used - 1U] == '\r')
		used--;
	out[used] = '\0';
	byte = '\0';

	/* Succeeded. */
	return 0;
}

/* add: saves a registration, then connects it unless told not to. */
static int
command_add(
	struct command *command,
	const struct command_options *options)
{
	struct rf_registration entry;
	struct rf_client_result result;
	char url[2048];
	uint32_t ticket;
	int choosing;
	int same;
	int status;
	int error;

	status = command_add_entry(options, &entry);
	if (status != 0)
		return status;

	/* An SMB URL without a share asks the server what it has, and that needs a connection. */
	same = strcmp(entry.place.scheme, "smb");
	choosing = same == 0 && entry.place.place[0] == '\0';
	if (choosing != 0 && options->no_connect != 0) {
		command_example(&entry, url, sizeof(url));
		fprintf(stderr, "remotefiles: --no-connect needs the name of the shared folder (%s).\n", url);
		return 2;
	}

	/* The parent saves it, which gives it its id and name. */
	status = command_open(command);
	if (status != 0)
		return status;
	if (choosing != 0) {
		status = command_choose(command, &entry);
		if (status != 0)
			return status;
	}
	error = rf_client_save(command->client, &entry, &ticket);
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}
	status = command_result(command, ticket, &result);
	if (status != 0)
		return status;
	if (result.error != 0) {
		command_refused(&result, entry.name[0] != '\0' ? entry.name : entry.place.host);
		return 1;
	}

	/* Kept; connected unless told not to. */
	if (options->no_connect != 0) {
		printf("Saved \"%s\".\n", result.name);
		return 0;
	}
	status = command_reach(command, result.id, result.name);
	if (status != 0)
		printf("Saved \"%s\", but it is not connected.\n", result.name);
	return status;
}

/* Makes the registration add describes; 0, or the exit status. */
static int
command_add_entry(
	const struct command_options *options,
	struct rf_registration *entry)
{
	char directory[PATH_MAX];
	const char *found;
	size_t length;
	int written;
	int error;

	/* The URL gives the place; one with a password is refused. */
	memset(entry, 0, sizeof(*entry));
	error = rf_place_read(options->argument, &entry->place);
	if (error == ENAMETOOLONG) {
		fprintf(stderr, "remotefiles: the URL is too long.\n");
		return 2;
	}
	if (error != 0) {
		fprintf(stderr, "remotefiles: that is not the URL of a server (sftp://[user@]host[:port][/path] or "
			"smb://[user@]host[:port][/share[/folder]], without a password).\n");
		return 2;
	}

	if (options->name != NULL) {
		length = strlen(options->name);
		if (length >= sizeof(entry->name)) {
			fprintf(stderr, "remotefiles: the name is too long.\n");
			return 1;
		}
		memcpy(entry->name, options->name, length + 1U);
	}

	/* The parent takes a key file by its full path. */
	if (options->key != NULL) {
		if (options->key[0] == '/') {
			written = snprintf(entry->key_file, sizeof(entry->key_file), "%s", options->key);
		} else {
			found = getcwd(directory, sizeof(directory));
			if (found == NULL) {
				fprintf(stderr, "remotefiles: the working directory cannot be told: %s\n", strerror(errno));
				return 1;
			}
			written = snprintf(entry->key_file, sizeof(entry->key_file), "%s/%s", directory, options->key);
		}
		if (written < 0 || (size_t)written >= sizeof(entry->key_file)) {
			fprintf(stderr, "remotefiles: the key file's path is too long.\n");
			return 1;
		}
	}

	entry->automatic = options->no_login == 0;
	entry->remember = options->no_remember == 0;

	/* Succeeded. */
	return 0;
}

/*
 * Signs in to a server whose URL names no share, lists its shared folders and
 * puts the one the user picks into entry.  A password given for it goes to the
 * connection that follows, else it is wiped.  0 or the exit status.
 */
static int
command_choose(
	struct command *command,
	struct rf_registration *entry)
{
	struct rf_client_result result;
	uint32_t ticket;
	int status;
	int error;

	error = rf_client_test(command->client, entry, &ticket);
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}

	/* The questions of the test are answered while its result is waited for. */
	command->testing = entry->place.host;
	status = command_result(command, ticket, &result);
	command->testing = NULL;
	if (status == 0)
		status = command_shares(command, entry, &result);

	if (status != 0) {
		explicit_bzero(command->password, sizeof(command->password));
		command->have_password = 0;
		command->kept_password = 0;
		return status;
	}

	/* The connection's first question is answered with what the test was answered. */
	if (command->kept_password != 0) {
		command->have_password = 1;
		command->used_password = 0;
		command->kept_password = 0;
	}

	/* Succeeded. */
	return 0;
}

/* Shows the shared folders of a test and takes the picked one into entry; 0, or the exit status. */
static int
command_shares(
	struct command *command,
	struct rf_registration *entry,
	const struct rf_client_result *result)
{
	const struct rf_client_share *shares;
	char name[256];
	char note[128];
	char host[256];
	char line[64];
	char prompt[64];
	char url[2048];
	size_t count;
	size_t index;
	size_t number;
	size_t widest;
	size_t width;
	int digits;
	int more;
	int error;

	if (result->error != 0) {
		command_refused(result, entry->place.host);
		return 1;
	}
	if (result->word[0] != '\0') {
		command_unlisted(entry, result);
		return 1;
	}

	command_printable(host, sizeof(host), entry->place.host);
	command_example(entry, url, sizeof(url));
	shares = rf_client_shares(command->client, &count, &more);
	if (shares == NULL || count == 0U) {
		fprintf(stderr, "remotefiles: \"%s\" has no shared folders to show. Give its name: %s\n", host, url);
		return 1;
	}

	/* Without a terminal the list is the answer. */
	if (command->tty == 0) {
		for (index = 0U; index < count; index++) {
			command_printable(name, sizeof(name), shares[index].name);
			command_printable(note, sizeof(note), shares[index].note);
			printf("%s\t%s\n", name, note);
		}
		(void)fflush(stdout);
		if (more != 0)
			fprintf(stderr, "remotefiles: Not all shared folders are shown.\n");
		fprintf(stderr, "remotefiles: Give its name: %s\n", url);
		return 1;
	}

	/* The notes start in one column, after the widest name that is not too wide. */
	widest = 0U;
	for (index = 0U; index < count; index++) {
		command_printable(name, sizeof(name), shares[index].name);
		width = command_width(name);
		if (width > widest)
			widest = width;
	}
	if (widest > COMMAND_NAME_WIDTH)
		widest = COMMAND_NAME_WIDTH;
	digits = snprintf(NULL, 0U, "%zu", count);

	fprintf(stderr, "Shared folders on %s:\n", host);
	for (index = 0U; index < count; index++) {
		command_printable(name, sizeof(name), shares[index].name);
		command_printable(note, sizeof(note), shares[index].note);
		fprintf(stderr, "  %*zu  %s", digits, index + 1U, name);
		if (note[0] != '\0') {
			width = command_width(name);
			fprintf(stderr, "%*s   %s", width < widest ? (int)(widest - width) : 0, "", note);
		}
		fputc('\n', stderr);
	}
	if (more != 0)
		fprintf(stderr, "Not all shared folders are shown.\n");

	/* Asked until a number of the list is typed. */
	(void)snprintf(prompt, sizeof(prompt), "Folder to open (1-%zu): ", count);
	for (;;) {
		error = command_ask(prompt, 1, line, sizeof(line));
		if (error == ECANCELED) {
			fprintf(stderr, "remotefiles: The connection was canceled.\n");
			return 1;
		}
		if (error != 0 && error != EMSGSIZE) {
			fprintf(stderr, "remotefiles: %s\n", strerror(error));
			return 1;
		}
		number = error == 0 ? command_number(line, count) : 0U;
		if (number != 0U)
			break;
		(void)snprintf(prompt, sizeof(prompt), "Type a number from 1 to %zu: ", count);
	}

	(void)snprintf(entry->place.place, sizeof(entry->place.place), "%s", shares[number - 1U].name);

	/* Succeeded. */
	return 0;
}

/* Says why the shared folders were not listed, and how to name one when that may help. */
static void
command_unlisted(
	const struct rf_registration *entry,
	const struct rf_client_result *result)
{
	static const char *const unconnected[] = {
		"password", "method", "key-changed", "name", "refused", "route", "version", "guest"
	};
	char text[1024];
	char detail[256];
	char url[2048];
	size_t index;
	int same;

	same = strcmp(result->word, "canceled");
	if (same == 0) {
		fprintf(stderr, "remotefiles: The connection was canceled.\n");
		return;
	}
	rf_word_say(result->word, entry, text, sizeof(text));
	fprintf(stderr, "remotefiles: %s\n", text);

	/* A sign-in or a connection that did not work is not helped by the folder's name. */
	for (index = 0U; index < sizeof(unconnected) / sizeof(unconnected[0]); index++) {
		same = strcmp(result->word, unconnected[index]);
		if (same == 0) {
			command_printable(detail, sizeof(detail), result->detail);
			if (detail[0] != '\0')
				fprintf(stderr, "remotefiles: (%s)\n", detail);
			return;
		}
	}
	command_example(entry, url, sizeof(url));
	fprintf(stderr, "remotefiles: Give its name: %s\n", url);
}

/* Writes the URL of entry's server with NAME in the place of a shared folder. */
static void
command_example(
	const struct rf_registration *entry,
	char *url,
	size_t size)
{
	struct rf_place place;
	int error;

	place = entry->place;
	(void)snprintf(place.place, sizeof(place.place), "NAME");
	place.folder[0] = '\0';
	error = rf_place_write(&place, url, size);
	if (error != 0)
		(void)snprintf(url, size, "smb://HOST/NAME");
}

/* The number typed in line, 1 to most; 0 when it is not one of them. */
static size_t
command_number(
	const char *line,
	size_t most)
{
	size_t number;
	size_t index;

	number = 0U;
	for (index = 0U; line[index] != '\0'; index++) {
		if (line[index] < '0' || line[index] > '9')
			return 0U;
		number = number * 10U + (size_t)(line[index] - '0');
		if (number > most)
			return 0U;
	}

	return number;
}

/* The columns UTF-8 text takes on a terminal: none for a mark, two for an East Asian wide character (columns.h). */
static size_t
command_width(
	const char *text)
{
	const unsigned char *at;
	uint32_t value;
	size_t width;
	int listed;

	width = 0U;
	at = (const unsigned char *)text;
	while (*at != '\0') {
		if (*at >= 0xf0U) {
			value = *at & 0x07U;
		} else if (*at >= 0xe0U) {
			value = *at & 0x0fU;
		} else if (*at >= 0xc0U) {
			value = *at & 0x1fU;
		} else {
			value = *at;
		}

		/* The bytes that go on with the character. */
		for (at++; (*at & 0xc0U) == 0x80U; at++)
			value = (value << 6) | (*at & 0x3fU);

		listed = command_listed(columns_zero, COLUMNS_ZERO_RANGES, value);
		if (listed != 0)
			continue;
		listed = command_listed(columns_wide, COLUMNS_WIDE_RANGES, value);
		width += listed != 0 ? 2U : 1U;
	}

	return width;
}

/* Tells whether one of the sorted ranges of a table of columns.h holds a value. */
static int
command_listed(
	const struct columns_range *table,
	size_t count,
	uint32_t value)
{
	size_t low;
	size_t high;
	size_t middle;

	low = 0U;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (value < table[middle].first)
			high = middle;
		else if (value > table[middle].last)
			low = middle + 1U;
		else
			return 1;
	}

	return 0;
}

/* list: one line for each server, its fields between tabs. */
static int
command_list(
	struct command *command)
{
	const struct rf_client_server *servers;
	enum rf_client_state state;
	char url[2048];
	size_t count;
	size_t index;
	int status;
	int broken;
	int error;

	status = command_open(command);
	if (status != 0)
		return status;

	/* Without a registration the parent is not started. */
	state = rf_client_state(command->client);
	if (state != RF_CLIENT_OFF) {
		status = command_ready(command);
		if (status != 0)
			return status;
	}
	broken = rf_client_broken(command->client);
	if (broken != 0) {
		fprintf(stderr, "remotefiles: the list of servers cannot be read.\n");
		return 1;
	}

	servers = rf_client_servers(command->client, &count);
	for (index = 0U; index < count; index++) {
		error = rf_place_write(&servers[index].entry.place, url, sizeof(url));
		if (error != 0)
			url[0] = '\0';
		printf("%s\t%s\t%s\t%s\n", servers[index].entry.name, servers[index].now.phase, url, servers[index].now.path);
	}

	/* Succeeded. */
	return 0;
}

/* connect: connects a server, unless it is connected already. */
static int
command_connect(
	struct command *command,
	const struct command_options *options)
{
	struct rf_client_server server;
	int status;
	int same;

	status = command_lookup(command, options->argument, &server);
	if (status != 0)
		return status;

	same = strcmp(server.now.phase, "connected");
	if (same == 0 && server.now.path[0] != '\0') {
		printf("Connected: %s\n", server.now.path);
		return 0;
	}

	return command_reach(command, server.entry.id, server.entry.name);
}

/* disconnect: ends a connection, asking first whether files are open unless forced. */
static int
command_disconnect(
	struct command *command,
	const struct command_options *options)
{
	struct rf_client_server server;
	struct rf_client_result result;
	uint32_t ticket;
	int status;
	int error;

	status = command_lookup(command, options->argument, &server);
	if (status != 0)
		return status;
	error = rf_client_disconnect(command->client, server.entry.id, options->force != 0 ? "now" : "ask", &ticket);
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}
	status = command_result(command, ticket, &result);
	if (status != 0)
		return status;
	if (result.error != 0) {
		command_refused(&result, server.entry.name);
		return 1;
	}
	if (options->force != 0)
		return 0;

	/* An "ask" that left something is not made. */
	if (result.busy != 0U) {
		command_busy(result.busy);
		return 1;
	}
	if (result.pending != 0U) {
		command_changes(result.pending, server.entry.name, "yet. Use --force to disconnect anyway.");
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* remove: disconnects if it must, then takes the registration out. */
static int
command_remove(
	struct command *command,
	const struct command_options *options)
{
	struct rf_client_server server;
	struct rf_client_result result;
	uint32_t ticket;
	int status;
	int same;
	int error;

	status = command_lookup(command, options->argument, &server);
	if (status != 0)
		return status;

	/* A mounted one is disconnected first. */
	same = strcmp(server.now.phase, "connected");
	if (same == 0 || server.now.path[0] != '\0') {
		status = command_leave(command, &server, options);
		if (status != 0)
			return status;
	}

	error = rf_client_remove(command->client, server.entry.id, options->discard, &ticket);
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}
	status = command_result(command, ticket, &result);
	if (status != 0)
		return status;
	if (result.error == ENOTEMPTY) {
		command_changes(result.pending, server.entry.name, "and would be lost. Use --discard to remove it anyway.");
		return 1;
	}
	if (result.error == EBUSY) {
		fprintf(stderr, "remotefiles: \"%s\" is still connected.\n", server.entry.name);
		return 1;
	}
	if (result.error != 0) {
		command_refused(&result, server.entry.name);
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Disconnects a server that is to be removed and waits until it is gone. */
static int
command_leave(
	struct command *command,
	const struct rf_client_server *server,
	const struct command_options *options)
{
	const struct rf_client_server *now;
	struct rf_client_result result;
	const char *how;
	enum rf_client_state state;
	uint32_t ticket;
	int64_t start_ms;
	int64_t now_ms;
	int status;
	int same;
	int error;

	/* "ask" unless forced; changes to discard ask a second time, with "now". */
	how = options->force != 0 ? "now" : "ask";
	for (;;) {
		error = rf_client_disconnect(command->client, server->entry.id, how, &ticket);
		if (error != 0) {
			fprintf(stderr, "remotefiles: %s\n", strerror(error));
			return 1;
		}
		status = command_result(command, ticket, &result);
		if (status != 0)
			return status;
		if (result.error != 0) {
			command_refused(&result, server->entry.name);
			return 1;
		}
		same = strcmp(how, "now");
		if (same == 0)
			break;
		if (result.busy != 0U) {
			command_busy(result.busy);
			return 1;
		}
		if (result.pending == 0U)
			break;
		if (options->discard == 0) {
			command_changes(result.pending, server->entry.name, "and would be lost. Use --discard to remove it anyway.");
			return 1;
		}
		how = "now";
	}

	/* The child ends after its answer; the parent refuses a removal before. */
	start_ms = command_now_ms();
	for (;;) {
		command_step(command);
		state = rf_client_state(command->client);
		now = command_server(command, server->entry.id);
		if (now == NULL)
			return 0;
		same = strcmp(now->now.phase, "connected");
		if (same != 0 && now->now.path[0] == '\0')
			return 0;
		if (state == RF_CLIENT_ABSENT) {
			fprintf(stderr, "remotefiles: Remote Files did not start.\n");
			return 1;
		}
		now_ms = command_now_ms();
		if (now_ms - start_ms >= COMMAND_LEAVE_MS) {
			fprintf(stderr, "remotefiles: \"%s\" did not disconnect.\n", server->entry.name);
			return 1;
		}
		command_wait(command);
	}
}

/* Opens the client and finds a server by its name; 0, or the exit status. */
static int
command_lookup(
	struct command *command,
	const char *name,
	struct rf_client_server *server)
{
	const struct rf_client_server *servers;
	const struct rf_client_server *found;
	enum rf_client_state state;
	size_t count;
	size_t index;
	int status;
	int broken;
	int same;

	status = command_open(command);
	if (status != 0)
		return status;

	/* With nothing registered there is nothing to start the parent for. */
	state = rf_client_state(command->client);
	if (state != RF_CLIENT_OFF) {
		status = command_ready(command);
		if (status != 0)
			return status;
	}
	broken = rf_client_broken(command->client);
	if (broken != 0) {
		fprintf(stderr, "remotefiles: the list of servers cannot be read.\n");
		return 1;
	}

	/* The name as written, else without the case of its ASCII letters, as the list keeps them apart. */
	servers = rf_client_servers(command->client, &count);
	found = NULL;
	for (index = 0U; index < count && found == NULL; index++) {
		same = strcmp(servers[index].entry.name, name);
		if (same == 0)
			found = &servers[index];
	}
	for (index = 0U; index < count && found == NULL; index++) {
		same = strcasecmp(servers[index].entry.name, name);
		if (same == 0)
			found = &servers[index];
	}
	if (found == NULL) {
		fprintf(stderr, "remotefiles: no server is named \"%s\".\n", name);
		return 1;
	}
	*server = *found;

	/* Succeeded. */
	return 0;
}

/* Opens the client, which answers nobody's questions yet. */
static int
command_open(
	struct command *command)
{
	int status;
	int index;
	int error;

	status = pipe(command->wake);
	if (status != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(errno));
		command->wake[0] = -1;
		command->wake[1] = -1;
		return 1;
	}
	for (index = 0; index < 2; index++) {
		(void)fcntl(command->wake[index], F_SETFD, FD_CLOEXEC);
		(void)fcntl(command->wake[index], F_SETFL, O_NONBLOCK);
	}
	error = rf_client_open(COMMAND_NAME, NULL, command_notify, command, &command->client);
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}

	/* Succeeded. */
	return 0;
}

/* Wakes the command's wait, on the client's thread. */
static void
command_notify(
	void *context)
{
	struct command *command;
	ssize_t written;
	char byte;

	command = context;
	byte = 'n';
	written = write(command->wake[1], &byte, 1U);
	(void)written;
}

/* Moves the client on once. */
static void
command_step(
	struct command *command)
{
	enum rf_client_state state;
	unsigned changes;
	int64_t now_ms;

	now_ms = command_now_ms();
	command->wake_ms = now_ms + COMMAND_SLEEP_MS;
	changes = rf_client_step(command->client, now_ms, &command->wake_ms);

	/* A list read before the parent went does not count. */
	state = rf_client_state(command->client);
	if (state != RF_CLIENT_READY)
		command->listed = 0;
	else if ((changes & RF_CLIENT_CHANGED_SERVERS) != 0U)
		command->listed = 1;
}

/* Sleeps until the client has news or wants the next step. */
static void
command_wait(
	struct command *command)
{
	struct pollfd descriptor;
	char bytes[64];
	int64_t now_ms;
	ssize_t count;
	int timeout;

	now_ms = command_now_ms();
	timeout = 0;
	if (command->wake_ms > now_ms)
		timeout = (int)(command->wake_ms - now_ms);
	descriptor.fd = command->wake[0];
	descriptor.events = POLLIN;
	descriptor.revents = 0;
	(void)poll(&descriptor, 1U, timeout);
	for (;;) {
		count = read(command->wake[0], bytes, sizeof(bytes));
		if (count <= 0)
			break;
	}
}

/* Has the parent started and waits for its list; 0, or the exit status. */
static int
command_ready(
	struct command *command)
{
	enum rf_client_state state;
	int error;

	error = rf_client_need(command->client);
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}
	for (;;) {
		command_step(command);
		state = rf_client_state(command->client);
		if (state == RF_CLIENT_ABSENT) {
			fprintf(stderr, "remotefiles: Remote Files did not start.\n");
			return 1;
		}
		if (state == RF_CLIENT_READY && command->listed != 0)
			return 0;
		command_wait(command);
	}
}

/* Waits for the result of a request; 0, or the exit status. */
static int
command_result(
	struct command *command,
	uint32_t ticket,
	struct rf_client_result *result)
{
	enum rf_client_state state;
	int status;
	int taken;

	for (;;) {
		command_step(command);
		state = rf_client_state(command->client);
		for (;;) {
			taken = rf_client_take(command->client, result);
			if (taken == 0)
				break;
			if (result->ticket != ticket)
				continue;

			/* One that was never sent, as the parent did not start. */
			if (result->error == ETIMEDOUT && state == RF_CLIENT_ABSENT) {
				fprintf(stderr, "remotefiles: Remote Files did not start.\n");
				return 1;
			}
			return 0;
		}
		if (state == RF_CLIENT_ABSENT) {
			fprintf(stderr, "remotefiles: Remote Files did not start.\n");
			return 1;
		}

		/* A test's questions, whose id is "", and no other. */
		if (command->testing != NULL) {
			status = command_answer_one(command, "", command->testing);
			if (status != 0)
				return status;
		}
		command_wait(command);
	}
}

/* The server of an id as last read, or NULL. */
static const struct rf_client_server *
command_server(
	const struct command *command,
	const char *id)
{
	const struct rf_client_server *servers;
	size_t count;
	size_t index;
	int same;

	servers = rf_client_servers(command->client, &count);
	for (index = 0U; index < count; index++) {
		same = strcmp(servers[index].entry.id, id);
		if (same == 0)
			return &servers[index];
	}
	return NULL;
}

/*
 * Connects a server and waits until it is connected or cannot be, answering
 * its questions when there is somebody to answer them.  0 or the exit status.
 */
static int
command_reach(
	struct command *command,
	const char *id,
	const char *name)
{
	const struct rf_client_server *server;
	struct rf_client_result result;
	enum rf_client_state state;
	char first_phase[12];
	char first_error[33];
	uint32_t ticket;
	int64_t asked_ms;
	int64_t passed_ms;
	int answering;
	int moved;
	int ran;
	int stale;
	int same;
	int terminal;
	int status;
	int error;

	/* What it was before, so that what it was is not taken for the outcome. */
	memcpy(first_phase, "off", 4U);
	first_error[0] = '\0';
	server = command_server(command, id);
	if (server != NULL) {
		(void)snprintf(first_phase, sizeof(first_phase), "%s", server->now.phase);
		(void)snprintf(first_error, sizeof(first_error), "%s", server->now.error);
	}

	/* The command answers when it can ask, or has a password to give. */
	answering = command->tty != 0 || command->have_password != 0;
	error = rf_client_answers(command->client, answering != 0 ? id : NULL);
	if (error == 0)
		error = rf_client_connect(command->client, id, 0, &ticket);
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}
	terminal = isatty(STDERR_FILENO);
	if (terminal != 0)
		fprintf(stderr, "Connecting to %s...\n", name);
	status = command_result(command, ticket, &result);
	if (status != 0)
		return status;
	if (result.error != 0) {
		command_refused(&result, name);
		return 1;
	}

	asked_ms = command_now_ms();
	moved = 0;
	ran = 0;
	for (;;) {
		command_step(command);
		state = rf_client_state(command->client);
		if (state == RF_CLIENT_ABSENT) {
			fprintf(stderr, "remotefiles: Remote Files did not start.\n");
			return 1;
		}
		passed_ms = command_now_ms() - asked_ms;
		server = command_server(command, id);
		if (server == NULL) {
			if (passed_ms >= COMMAND_OFF_MS) {
				fprintf(stderr, "remotefiles: \"%s\" is not registered any more.\n", name);
				return 1;
			}
			command_wait(command);
			continue;
		}

		/* What it became. */
		same = strcmp(server->now.phase, first_phase);
		if (same != 0)
			moved = 1;
		same = strcmp(server->now.error, first_error);
		if (same != 0)
			moved = 1;
		stale = moved == 0 && passed_ms < COMMAND_SHOWN_MS;
		same = strcmp(server->now.phase, "connected");
		if (same == 0 && server->now.path[0] != '\0') {
			printf("Connected: %s\n", server->now.path);
			return 0;
		}
		same = strcmp(server->now.phase, "failed");
		if (same == 0 && stale == 0) {
			command_failed(server);
			return 1;
		}
		same = strcmp(server->now.phase, "offline");
		if (same == 0 && stale == 0) {
			command_failed(server);
			return 1;
		}
		same = strcmp(server->now.phase, "question");
		if (same == 0 && answering == 0 && stale == 0) {
			command_needs(name);
			return 1;
		}

		/* A child that ended, or never started. */
		same = strcmp(server->now.phase, "off");
		if (same != 0) {
			ran = 1;
		} else if (ran != 0 || passed_ms >= COMMAND_OFF_MS) {
			command_failed(server);
			return 1;
		}

		/* A question of its connection. */
		if (answering != 0) {
			status = command_answer_one(command, id, name);
			if (status != 0)
				return status;
		}
		command_wait(command);
	}
}

/* Answers the first question of a server that waits; 0, or the exit status. */
static int
command_answer_one(
	struct command *command,
	const char *id,
	const char *name)
{
	const struct rf_client_question *questions;
	struct rf_client_question question;
	size_t count;
	size_t index;
	int same;

	/* A copy, as answering it takes it out of the list. */
	questions = rf_client_questions(command->client, &count);
	for (index = 0U; index < count; index++) {
		same = strcmp(questions[index].id, id);
		if (same != 0)
			continue;
		question = questions[index];
		return command_question(command, &question, name);
	}

	return 0;
}

/* Asks or answers one question; 0, or the exit status. */
static int
command_question(
	struct command *command,
	const struct rf_client_question *question,
	const char *name)
{
	char prompt[1024];
	char subject[512];
	char detail[256];
	const char *again;
	int error;

	/* A try that was queued before the user said no asks again; it is turned down. */
	if (command->gave_up != 0) {
		(void)rf_client_cancel(command->client, question->number);
		return 0;
	}

	command_printable(subject, sizeof(subject), question->subject);
	command_printable(detail, sizeof(detail), question->detail);
	again = question->again != 0 ? "That was not right.\n" : "";

	switch (question->kind) {
	case RF_ASK_PASSWORD:
		/* The descriptor's password answers the first question. */
		if (command->have_password != 0) {
			error = rf_client_answer(command->client, question->number, NULL, command->password, question->remember);
			command->have_password = 0;
			command->used_password = 1;

			/* A test's answer goes to the connection after it too. */
			if (command->testing != NULL)
				command->kept_password = 1;
			else
				explicit_bzero(command->password, sizeof(command->password));
			if (error == EILSEQ) {
				fprintf(stderr, "remotefiles: the password is not valid text.\n");
				return 1;
			}
			return 0;
		}
		if (command->tty == 0 && command->used_password != 0) {
			fprintf(stderr, "remotefiles: The user name or the password is not right.\n");
			return 1;
		}
		(void)snprintf(prompt, sizeof(prompt), "%sPassword for %s: ", again, subject);
		return command_answer_secret(command, question, name, prompt);
	case RF_ASK_PASSPHRASE:
		(void)snprintf(prompt, sizeof(prompt), "%sPassphrase for %s: ", again, subject);
		return command_answer_secret(command, question, name, prompt);
	case RF_ASK_NEW_KEY:
		(void)snprintf(prompt, sizeof(prompt), "The server \"%s\" is new. Its key is %s.\nConnect? (yes/no): ", subject, detail);
		return command_answer_yes(command, question, name, prompt);
	case RF_ASK_CERTIFICATE:
		(void)snprintf(prompt, sizeof(prompt), "The certificate of \"%s\" is not trusted: %s.\nConnect anyway? (yes/no): ", subject, detail);
		return command_answer_yes(command, question, name, prompt);
	}

	command_needs(name);
	return 1;
}

/* Reads a secret on the terminal and answers with it; 0, or the exit status. */
static int
command_answer_secret(
	struct command *command,
	const struct rf_client_question *question,
	const char *name,
	const char *prompt)
{
	char secret[COMMAND_SECRET_SIZE];
	int error;

	if (command->tty == 0) {
		command_unasked(command, name);
		return 1;
	}
	error = command_ask(prompt, 0, secret, sizeof(secret));
	if (error == ECANCELED) {
		command->gave_up = 1;
		(void)rf_client_cancel(command->client, question->number);
		return 0;
	}
	if (error != 0) {
		fprintf(stderr, "remotefiles: %s\n", strerror(error));
		return 1;
	}
	error = rf_client_answer(command->client, question->number, NULL, secret, question->remember);

	/* A password typed for a test is typed once: the connection after it gets it too. */
	if (command->testing != NULL && question->kind == RF_ASK_PASSWORD) {
		(void)snprintf(command->password, sizeof(command->password), "%s", secret);
		command->kept_password = 1;
	}
	explicit_bzero(secret, sizeof(secret));
	if (error == EILSEQ) {
		fprintf(stderr, "remotefiles: the password is not valid text.\n");
		return 1;
	}

	/* A question gone meanwhile is asked again if it must be. */
	return 0;
}

/* Asks yes or no on the terminal; 0, or the exit status. */
static int
command_answer_yes(
	struct command *command,
	const struct rf_client_question *question,
	const char *name,
	const char *prompt)
{
	char line[COMMAND_SECRET_SIZE];
	int yes;
	int no;
	int error;

	if (command->tty == 0) {
		command_unasked(command, name);
		return 1;
	}
	for (;;) {
		error = command_ask(prompt, 1, line, sizeof(line));
		if (error == ECANCELED) {
			command->gave_up = 1;
			(void)rf_client_cancel(command->client, question->number);
			return 0;
		}
		if (error != 0) {
			fprintf(stderr, "remotefiles: %s\n", strerror(error));
			return 1;
		}
		yes = strcmp(line, "yes");
		no = strcmp(line, "no");
		if (yes == 0 || no == 0)
			break;
		prompt = "Type yes or no: ";
	}
	if (yes == 0) {
		(void)rf_client_answer(command->client, question->number, NULL, NULL, 0);
		return 0;
	}
	command->gave_up = 1;
	(void)rf_client_cancel(command->client, question->number);
	return 0;
}

/* Says that a question cannot be answered without a terminal. */
static void
command_unasked(
	const struct command *command,
	const char *name)
{
	/* A server that is being tried has no registration to connect later. */
	if (command->testing != NULL)
		fprintf(stderr, "remotefiles: signing in to \"%s\" needs your answer. Run this command in a terminal.\n", command->testing);
	else
		command_needs(name);
}

/* Says that a question waits and nobody can be asked. */
static void
command_needs(
	const char *name)
{
	fprintf(stderr, "remotefiles: \"%s\" needs your answer. Run \"remotefiles connect %s\" in a terminal.\n", name, name);
}

/* Says why a server is not connected. */
static void
command_failed(
	const struct rf_client_server *server)
{
	char text[1024];
	char detail[256];
	int canceled;
	int offline;

	canceled = strcmp(server->now.error, "canceled");
	if (canceled == 0)
		(void)snprintf(text, sizeof(text), "The connection was canceled.");
	else
		rf_word_say(server->now.error, &server->entry, text, sizeof(text));
	fprintf(stderr, "remotefiles: %s\n", text);

	/* The server's own words. */
	command_printable(detail, sizeof(detail), server->now.detail);
	if (detail[0] != '\0')
		fprintf(stderr, "remotefiles: (%s)\n", detail);
	offline = strcmp(server->now.phase, "offline");
	if (offline == 0)
		fprintf(stderr, "remotefiles: Remote Files keeps trying in the background and may connect later.\n");
}

/* Says why the parent refused a request about the server name. */
static void
command_refused(
	const struct rf_client_result *result,
	const char *name)
{
	int host;

	if (result->error == EINVAL && result->word[0] != '\0') {
		host = strcmp(result->word, "host");
		if (host == 0)
			fprintf(stderr, "remotefiles: the server's name is not right.\n");
		else
			fprintf(stderr, "remotefiles: the %s is not right.\n", result->word);
		return;
	}
	switch (result->error) {
	case EEXIST:
		fprintf(stderr, "remotefiles: a server named \"%s\" is already there.\n", name);
		break;
	case ENOSPC:
		fprintf(stderr, "remotefiles: %u servers are registered already; remove one first.\n", RF_SERVERS_MOST);
		break;
	case EIO:
		fprintf(stderr, "remotefiles: the list of servers cannot be written.\n");
		break;
	case ENOENT:
		fprintf(stderr, "remotefiles: \"%s\" is not registered any more.\n", name);
		break;
	case ENOTCONN:
		fprintf(stderr, "remotefiles: Remote Files stopped.\n");
		break;
	default:
		fprintf(stderr, "remotefiles: %s\n", strerror(result->error));
		break;
	}
}

/* Says that changes were not sent; tail ends the sentence. */
static void
command_changes(
	uint32_t pending,
	const char *name,
	const char *tail)
{
	if (pending == 1U)
		fprintf(stderr, "remotefiles: 1 change made to \"%s\" was not sent %s\n", name, tail);
	else
		fprintf(stderr, "remotefiles: %lu changes made to \"%s\" were not sent %s\n", (unsigned long)pending, name, tail);
}

/* Says that files are open. */
static void
command_busy(
	uint32_t busy)
{
	if (busy == 1U)
		fprintf(stderr, "remotefiles: 1 file is open. Use --force to disconnect anyway.\n");
	else
		fprintf(stderr, "remotefiles: %lu files are open. Use --force to disconnect anyway.\n", (unsigned long)busy);
}

/*
 * Asks on the controlling terminal, with the echo off unless echo is set.  A
 * signal that comes while waiting puts the terminal back before it acts.
 * 0, ECANCELED (end of input) or an errno.
 */
static int
command_ask(
	const char *prompt,
	int echo,
	char *out,
	size_t size)
{
	static const int numbers[COMMAND_SIGNALS] = { SIGINT, SIGTERM, SIGHUP, SIGQUIT };
	struct sigaction saved[COMMAND_SIGNALS];
	struct sigaction action;
	struct termios before;
	struct termios quiet;
	int taken[COMMAND_SIGNALS];
	int wake[2];
	int terminal;
	int quieted;
	int status;
	int arrived;
	int error;
	size_t index;
	ssize_t written;

	terminal = open("/dev/tty", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (terminal < 0)
		return ENXIO;
	status = pipe(wake);
	if (status != 0) {
		error = errno;
		(void)close(terminal);
		return error;
	}
	(void)fcntl(wake[0], F_SETFD, FD_CLOEXEC);
	(void)fcntl(wake[1], F_SETFD, FD_CLOEXEC);
	(void)fcntl(wake[1], F_SETFL, O_NONBLOCK);

	/* The signals that would leave the terminal changed only note themselves. */
	command_signal_number = 0;
	command_signal_fd = wake[1];
	memset(&action, 0, sizeof(action));
	action.sa_handler = command_on_signal;
	(void)sigemptyset(&action.sa_mask);
	for (index = 0U; index < COMMAND_SIGNALS; index++) {
		taken[index] = 0;
		status = sigaction(numbers[index], NULL, &saved[index]);
		if (status != 0 || saved[index].sa_handler == SIG_IGN)
			continue;
		status = sigaction(numbers[index], &action, NULL);
		if (status == 0)
			taken[index] = 1;
	}

	/* The echo goes before the prompt, so that nothing typed after it shows. */
	error = 0;
	quieted = 0;
	if (echo == 0) {
		status = tcgetattr(terminal, &before);
		if (status == 0) {
			quiet = before;
			quiet.c_lflag &= ~(tcflag_t)ECHO;
			status = tcsetattr(terminal, TCSAFLUSH, &quiet);
		}
		if (status != 0)
			error = errno;
		else
			quieted = 1;
	}
	if (error == 0) {
		written = write(terminal, prompt, strlen(prompt));
		if (written < 0)
			error = errno;
	}
	if (error == 0)
		error = command_ask_read(terminal, wake[0], out, size);

	/* The terminal as it was, and the line the user could not see ended. */
	if (quieted != 0) {
		(void)tcsetattr(terminal, TCSAFLUSH, &before);
		written = write(terminal, "\n", 1U);
		(void)written;
	}
	for (index = 0U; index < COMMAND_SIGNALS; index++) {
		if (taken[index] != 0)
			(void)sigaction(numbers[index], &saved[index], NULL);
	}
	command_signal_fd = -1;
	(void)close(wake[0]);
	(void)close(wake[1]);
	(void)close(terminal);

	/* A signal that came now acts. */
	arrived = (int)command_signal_number;
	if (arrived != 0) {
		explicit_bzero(out, size);
		(void)raise(arrived);
		return EINTR;
	}

	return error;
}

/* Reads one line of the terminal, or until a signal; 0, EINTR, ECANCELED, EMSGSIZE or an errno. */
static int
command_ask_read(
	int terminal,
	int wake,
	char *out,
	size_t size)
{
	struct pollfd fds[2];
	size_t used;
	ssize_t count;
	char byte;
	int ready;
	int long_line;

	used = 0U;
	long_line = 0;
	for (;;) {
		fds[0].fd = terminal;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		fds[1].fd = wake;
		fds[1].events = POLLIN;
		fds[1].revents = 0;
		ready = poll(fds, 2U, -1);
		if (command_signal_number != 0) {
			explicit_bzero(out, size);
			return EINTR;
		}
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready < 0)
			return errno;
		if (fds[0].revents == 0)
			continue;

		count = read(terminal, &byte, 1U);
		if (count < 0 && errno == EINTR)
			continue;
		if (count < 0)
			return errno;
		if (count == 0) {
			explicit_bzero(out, size);
			return ECANCELED;
		}
		if (byte == '\n')
			break;
		if (used + 1U >= size)
			long_line = 1;
		else
			out[used++] = byte;
	}
	byte = '\0';
	if (long_line != 0) {
		explicit_bzero(out, size);
		return EMSGSIZE;
	}
	out[used] = '\0';

	/* Succeeded. */
	return 0;
}

/* Notes the signal and wakes the wait. */
static void
command_on_signal(
	int number)
{
	ssize_t written;
	int saved;
	char byte;

	saved = errno;
	command_signal_number = number;
	byte = 's';
	if (command_signal_fd >= 0) {
		written = write((int)command_signal_fd, &byte, 1U);
		(void)written;
	}
	errno = saved;
}

/* Copies text from a server with its control characters replaced, so that it cannot drive the terminal. */
static void
command_printable(
	char *out,
	size_t size,
	const char *text)
{
	const unsigned char *at;
	size_t used;

	used = 0U;
	for (at = (const unsigned char *)text; *at != '\0' && used + 1U < size; at++) {
		if (at[0] == 0xc2U && at[1] >= 0x80U && at[1] < 0xa0U) {
			/* A control above ASCII, U+0080 to U+009F, is two bytes. */
			out[used++] = '?';
			at++;
		} else if (*at < 0x20U || *at == 0x7fU) {
			out[used++] = '?';
		} else {
			out[used++] = (char)*at;
		}
	}
	out[used] = '\0';
}

/* The time on the clock that never jumps, in milliseconds. */
static int64_t
command_now_ms(
	void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}
