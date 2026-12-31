/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sftp program: an interactive and batch client of the SFTP protocol,
 * with the arguments and the commands of sftp(1) of OpenSSH (their meaning
 * is in sftp.1).
 *
 * The destination is "[user@]host[:path]" or
 * "sftp://[user@]host[:port][/path]".  A path that names a directory is
 * where the session starts; any other is fetched and the program ends.
 * Commands come from the terminal (with line editing and history), from
 * standard input, or from the file of -b, where a failing command ends the
 * run unless it starts with "-".
 *
 * The exit status is 0, 1 when a batch command or a fetch failed, and 255
 * when a connection did not come up or was lost.
 */

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <readline/history.h>
#include <readline/readline.h>

#include "sftp-command.h"

/* The name in messages, the scheme of a URI and the prompt. */
#define SFTP_NAME		"sftp"
#define SFTP_PROMPT		"sftp> "

/* The option letters getopt reads; a ":" first tells a missing argument apart. */
#define SFTP_OPTIONS		":46AaB:b:Cc:D:fF:i:J:l:No:P:pqrR:S:s:vX:"

/* The client program unless -S names another, and the subsystem unless -s does. */
#define SFTP_SSH		"ssh"
#define SFTP_SUBSYSTEM		"sftp"

/* The most -l takes (Kbit/s), and the bytes a second in one Kbit/s. */
#define SFTP_LIMIT_MAX		100000000UL
#define SFTP_LIMIT_BYTES	125U

/* The most -P, -B and -R take. */
#define SFTP_PORT_MAX		65535UL
#define SFTP_CHUNK_MAX		65536UL
#define SFTP_REQUESTS_MAX	64UL

/* The longest command line read from a file or a pipe, its NUL counted. */
#define SFTP_LINE_MAX		16384

/* Initial room in ssh_arguments when the first option is added. */
#define SFTP_SSH_ARGUMENTS_INITIAL	16U

/* The exit statuses. */
#define SFTP_EXIT_SUCCESS	0
#define SFTP_EXIT_FAILURE	1
#define SFTP_EXIT_CONNECTION	255

/*
 * What the command line asked for.  ssh_arguments holds the options that
 * go to ssh, in the order written; its strings point into argv.  batch is
 * the file of -b.  port, limit_bytes, requests and chunk are 0 when not
 * given.
 */
struct sftp_options {
	const char *ssh;
	const char *server;
	const char *subsystem;
	const char *batch;
	const char **ssh_arguments;
	unsigned ssh_argument_count;
	unsigned ssh_argument_capacity;
	unsigned port;
	unsigned requests;
	unsigned chunk;
	uint64_t limit_bytes;
	int append;
	int preserve;
	int recurse;
	int quiet;
	int shown;
	int verbose;
	int compress;
};

static int main_parse_options(int argc, char *const *argv, struct sftp_options *options);
static int main_add_ssh(struct sftp_options *options, const char *argument);
static int main_parse_number(const char *text, unsigned long maximum, unsigned long *value);
static void main_usage(void);
static int main_place(const char *text, struct xfer_place *place);
static int main_run(struct sftp_options *options, struct xfer_place *place, char *local, FILE *batch);
static int main_start(struct sftp_session *session, const struct xfer_place *place, char *local, int *finished);
static int main_commands(struct sftp_session *session, FILE *input, int batch, int interactive);
static char *main_prompt(void);
static int main_read_line(FILE *input, char *line, size_t capacity);

/*
 * Runs sftp.
 */
int
main(
	int argc,
	char **argv)
{
	struct sftp_options options;
	struct xfer_place place;
	FILE *batch;
	char *local;
	int operands;
	int status;
	int same;
	int error;

	/* The names a server sends are printed as the user's locale reads them. */
	(void)setlocale(LC_CTYPE, "");

	/* Defaults; ssh_arguments grows as options are read. */
	memset(&options, 0, sizeof(options));
	options.ssh = SFTP_SSH;
	options.subsystem = SFTP_SUBSYSTEM;

	/* The options, then the destination (which -D does without) and a local name. */
	status = main_parse_options(argc, argv, &options);
	operands = argc - optind;
	if (status == SFTP_EXIT_SUCCESS &&
	    (operands > 2 ||
	     (operands == 0 && options.server == NULL))) {
		main_usage();
		status = SFTP_EXIT_FAILURE;
	}

	/* Leaves when the command line was refused. */
	if (status != SFTP_EXIT_SUCCESS) {
		free(options.ssh_arguments);
		return status;
	}

	/* Says that -C does nothing. */
	if (options.compress && options.verbose)
		fprintf(stderr, "%s: -C: compression is not supported\n", SFTP_NAME);

	/* The batch file is opened before anything is connected. */
	batch = NULL;
	if (options.batch != NULL) {
		same = strcmp(options.batch, "-");
		if (same == 0)
			batch = stdin;
		else
			batch = fopen(options.batch, "r");

		/* A batch file that cannot be opened ends the run here. */
		if (batch == NULL) {
			fprintf(stderr, "%s (%s).\n", strerror(errno), options.batch);
			free(options.ssh_arguments);
			return SFTP_EXIT_CONNECTION;
		}
	}

	/* The destination and the local name it may be fetched to. */
	memset(&place, 0, sizeof(place));
	place.remote = 1;
	local = NULL;
	error = 0;
	if (operands > 0)
		error = main_place(argv[optind], &place);

	/* The local name the path may be fetched to. */
	if (operands > 1)
		local = argv[optind + 1];

	/* A destination that cannot be read ends here; a good one is run. */
	if (error != 0) {
		xfer_print_error(SFTP_NAME, argv[optind], "not a valid user, host or URI", NULL, 0);
		status = SFTP_EXIT_FAILURE;
	} else {
		if (place.port == 0)
			place.port = options.port;

		/* Runs the session. */
		status = main_run(&options, &place, local, batch);
	}

	/* Releases what was taken. */
	xfer_place_free(&place);
	if (batch != NULL && batch != stdin)
		(void)fclose(batch);

	/* The options' strings are those of argv; only their array is freed. */
	free(options.ssh_arguments);

	/* A run that did not succeed says how. */
	if (status != SFTP_EXIT_SUCCESS)
		return status;

	/* Succeeded. */
	return SFTP_EXIT_SUCCESS;
}

/* Reads the options; returns SFTP_EXIT_SUCCESS, or the status to leave with after saying why. */
static int
main_parse_options(
	int argc,
	char *const *argv,
	struct sftp_options *options)
{
	unsigned long value;
	int letter;
	int error;

	/* The messages about wrong options are printed here. */
	opterr = 0;
	for (;;) {
		letter = getopt(argc, argv, SFTP_OPTIONS);
		if (letter == -1)
			break;

		/* Takes the option as sftp(1) does. */
		error = 0;
		switch (letter) {
		case 'a':
			options->append = 1;
			break;
		case 'b':
			options->batch = optarg;
			error = main_add_ssh(options, "-oBatchMode=yes");
			break;
		case 'B':
			error = main_parse_number(optarg, SFTP_CHUNK_MAX, &value);
			if (error == 0)
				options->chunk = (unsigned)value;

			break;
		case 'C':
			options->compress = 1;
			break;
		case 'D':
			options->server = optarg;
			break;
		case 'F':
			error = main_add_ssh(options, "-F");
			if (error == 0)
				error = main_add_ssh(options, optarg);

			break;
		case 'i':
			error = main_add_ssh(options, "-i");
			if (error == 0)
				error = main_add_ssh(options, optarg);

			break;
		case 'o':
			error = main_add_ssh(options, "-o");
			if (error == 0)
				error = main_add_ssh(options, optarg);

			break;
		case 'l':
			error = main_parse_number(optarg, SFTP_LIMIT_MAX, &value);
			if (error == 0)
				options->limit_bytes = (uint64_t)value * SFTP_LIMIT_BYTES;

			break;
		case 'N':
			options->shown = 1;
			break;
		case 'P':
			error = main_parse_number(optarg, SFTP_PORT_MAX, &value);
			if (error != 0) {
				fprintf(stderr, "%s: bad port \"%s\"\n", SFTP_NAME, optarg);
				return SFTP_EXIT_FAILURE;
			}

			/* The port, unless the destination names one. */
			options->port = (unsigned)value;
			break;
		case 'p':
			options->preserve = 1;
			break;
		case 'q':
			options->quiet = 1;
			error = main_add_ssh(options, "-q");
			break;
		case 'r':
			options->recurse = 1;
			break;
		case 'R':
			error = main_parse_number(optarg, SFTP_REQUESTS_MAX, &value);
			if (error == 0)
				options->requests = (unsigned)value;

			break;
		case 'S':
			options->ssh = optarg;
			break;
		case 's':
			options->subsystem = optarg;
			break;
		case 'v':
			options->verbose = 1;
			error = main_add_ssh(options, "-v");
			break;
		case ':':
			fprintf(stderr, "%s: option requires an argument -- %c\n", SFTP_NAME, optopt);
			main_usage();
			return SFTP_EXIT_FAILURE;
		case '4':
		case '6':
		case 'A':
		case 'c':
		case 'f':
		case 'J':
		case 'X':
			fprintf(stderr, "%s: -%c is not supported\n", SFTP_NAME, letter);
			return SFTP_EXIT_FAILURE;
		default:
			fprintf(stderr, "%s: unknown option -- %c\n", SFTP_NAME, optopt);
			main_usage();
			return SFTP_EXIT_FAILURE;
		}

		/* Growing ssh_arguments failed. */
		if (error == ENOMEM) {
			fprintf(stderr, "%s: %s\n", SFTP_NAME, strerror(error));
			return SFTP_EXIT_FAILURE;
		}

		/* A number out of range. */
		if (error != 0) {
			main_usage();
			return SFTP_EXIT_FAILURE;
		}
	}

	/* Succeeded: the options are read. */
	return SFTP_EXIT_SUCCESS;
}

/* Appends one argument of ssh, growing the array as needed; returns 0 or ENOMEM. */
static int
main_add_ssh(
	struct sftp_options *options,
	const char *argument)
{
	const char **grown;
	size_t capacity;
	size_t limit;

	/* Makes room when the array is full. */
	if (options->ssh_argument_count >= options->ssh_argument_capacity) {
		limit = (size_t)-1 / sizeof(*options->ssh_arguments);
		if (limit > (size_t)UINT_MAX)
			limit = (size_t)UINT_MAX;

		/* Doubles the room, up to what the count can hold. */
		if (options->ssh_argument_capacity == 0U) {
			capacity = SFTP_SSH_ARGUMENTS_INITIAL;
		} else if ((size_t)options->ssh_argument_capacity > limit / 2U) {
			if ((size_t)options->ssh_argument_capacity >= limit)
				return ENOMEM;

			/* Or as many as the count can hold. */
			capacity = limit;
		} else {
			capacity = (size_t)options->ssh_argument_capacity * 2U;
		}

		/* Moves the options into the larger room. */
		grown = realloc(options->ssh_arguments, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* The larger array is the options' one now. */
		options->ssh_arguments = grown;
		options->ssh_argument_capacity = (unsigned)capacity;
	}

	/* The order written is the order ssh reads. */
	options->ssh_arguments[options->ssh_argument_count] = argument;
	options->ssh_argument_count++;

	/* Succeeded: the argument is kept. */
	return 0;
}

/* Reads a decimal number from 1 to maximum; returns 0 or EINVAL. */
static int
main_parse_number(
	const char *text,
	unsigned long maximum,
	unsigned long *value)
{
	char *end;

	/* Digits only: no sign and no space before them. */
	if (text[0] < '0' || text[0] > '9')
		return EINVAL;

	/* The whole text is one number in range. */
	errno = 0;
	*value = strtoul(text, &end, 10);
	if (errno != 0 ||
	    *end != '\0' ||
	    *value == 0 ||
	    *value > maximum)
		return EINVAL;

	/* Succeeded: *value is the number. */
	return 0;
}

/* Prints how sftp is run. */
static void
main_usage(void)
{
	/* The words of sftp(1), so what a user knows holds here. */
	fprintf(stderr,
	    "usage: sftp [-46AaCfNpqrv] [-B buffer_size] [-b batchfile] [-c cipher]\n"
	    "          [-D sftp_server_command] [-F ssh_config] [-i identity_file]\n"
	    "          [-J destination] [-l limit] [-o ssh_option] [-P port]\n"
	    "          [-R num_requests] [-S program] [-s subsystem | sftp_server]\n"
	    "          [-X sftp_option] destination\n");
}

/* Reads the destination; one without ":" is a host.  Returns 0, EINVAL or ENOMEM. */
static int
main_place(
	const char *text,
	struct xfer_place *place)
{
	char *with_colon;
	size_t length;
	int error;

	/* A URI or "host:path". */
	error = xfer_place_parse(text, SFTP_NAME, place);
	if (error != 0)
		return error;

	/* Succeeded: it names a place of a server. */
	if (place->remote)
		return 0;

	/* A host alone is read as "host:". */
	xfer_place_free(place);
	length = strlen(text);
	with_colon = malloc(length + 2U);
	if (with_colon == NULL)
		return ENOMEM;

	/* Adds the ":" the parser looks for. */
	memcpy(with_colon, text, length);
	with_colon[length] = ':';
	with_colon[length + 1U] = '\0';
	error = xfer_place_parse(with_colon, SFTP_NAME, place);
	free(with_colon);
	if (error != 0)
		return error;

	/* A name that is still local is not a host. */
	if (!place->remote)
		return EINVAL;

	/* Succeeded: the text was a host. */
	return 0;
}

/* Connects, starts the session and runs it; returns the exit status. */
static int
main_run(
	struct sftp_options *options,
	struct xfer_place *place,
	char *local,
	FILE *batch)
{
	struct sftp_session *session;
	struct xfer_link_options link_options;
	struct xfer_link *link;
	FILE *input;
	const char *named;
	int interactive;
	int batched;
	int finished;
	int terminal;
	int status;
	int error;

	/* How the connection is made. */
	memset(&link_options, 0, sizeof(link_options));
	link_options.ssh = options->ssh;
	link_options.server = options->server;
	link_options.ssh_arguments = options->ssh_arguments;
	link_options.ssh_argument_count = options->ssh_argument_count;
	link_options.subsystem = options->subsystem;
	session = calloc(1, sizeof(*session));
	if (session == NULL) {
		fprintf(stderr, "%s: %s\n", SFTP_NAME, strerror(ENOMEM));
		return SFTP_EXIT_FAILURE;
	}

	/* How the session copies. */
	session->copy.follow_links = 0;
	session->copy.pass_special = 1;
	session->copy.limit_bytes = options->limit_bytes;

	/* One request less than the client holds: a command after a copy given up still gets its turn. */
	session->copy.requests = options->requests;
	if (options->requests == 0 || options->requests >= SFTP_CLIENT_REQUESTS)
		session->copy.requests = SFTP_CLIENT_REQUESTS - 1U;

	/* What the commands are run with. */
	session->copy.chunk = options->chunk;
	session->copy.program = SFTP_NAME;
	session->append = options->append;
	session->preserve = options->preserve;
	session->recurse = options->recurse;
	session->quiet = options->quiet;

	/* -q silences the messages. */
	session->silent = 0;
	if (options->quiet)
		session->silent = 1;

	/* A batch file's run shows no messages unless -N asks for them. */
	if (batch != NULL && !options->shown)
		session->silent = 1;

	/* Progress is a message as well. */
	session->progress = 0;
	if (!session->silent)
		session->progress = 1;

	/* Connects. */
	error = xfer_link_open(&link_options, place, &link);
	if (error != 0) {
		if (error == EPIPE || error == EINTR)
			fprintf(stderr, "Connection closed\n");
		else
			fprintf(stderr, "%s: %s\n", SFTP_NAME, strerror(error));

		/* Nothing was started; the session's room goes. */
		free(session);
		return SFTP_EXIT_CONNECTION;
	}

	/* The connection is the session's from here. */
	session->link = link;
	if (!session->silent) {
		named = options->server;
		if (named != NULL)
			fprintf(stderr, "Attached to %s.\n", named);
		else
			fprintf(stderr, "Connected to %s.\n", place->host);
	}

	/* The first directory, or the fetch the destination names. */
	finished = 0;
	status = main_start(session, place, local, &finished);
	if (status == SFTP_EXIT_SUCCESS && !finished) {
		input = stdin;
		batched = 0;
		if (batch != NULL) {
			input = batch;
			batched = 1;
		}

		/* The editor is for a terminal only, and never for a batch file. */
		terminal = isatty(STDIN_FILENO);
		interactive = 0;
		if (!batched && terminal)
			interactive = 1;

		/* Reads and runs the commands. */
		status = main_commands(session, input, batched, interactive);
	}

	/* Closes the connection. */
	(void)xfer_link_close(link);
	free(session);

	/* The commands or the fetch did not succeed. */
	if (status != SFTP_EXIT_SUCCESS)
		return status;

	/* Succeeded: the session ran to its end. */
	return SFTP_EXIT_SUCCESS;
}

/* Finds the starting directory, then goes into or fetches the destination's path. */
static int
main_start(
	struct sftp_session *session,
	const struct xfer_place *place,
	char *local,
	int *finished)
{
	struct ssh_sftp_attrs attrs;
	char pattern[SFTP_PATTERN_MAX];
	char absolute[XFER_PATH_MAX + 1U];
	char resolved[XFER_PATH_MAX + 1U];
	const char *relative;
	size_t length;
	int outcome;
	int error;
	int same;

	/* Where the server starts. */
	error = xfer_remote_realpath(session->link, ".", session->home, sizeof(session->home));
	if (error != 0) {
		outcome = sftp_remote_failure(session, error, "remote realpath", ".");
		if (outcome == SFTP_LOST)
			return SFTP_EXIT_CONNECTION;

		/* Anything else only fails the run. */
		return SFTP_EXIT_FAILURE;
	}

	/* The session starts there unless the destination names a path. */
	(void)snprintf(session->pwd, sizeof(session->pwd), "%s", session->home);
	if (place->path == NULL || place->path[0] == '\0')
		return SFTP_EXIT_SUCCESS;

	/* The destination's path, "~" being the starting directory. */
	error = xfer_path_from_home(place->path, &relative);
	if (error != 0) {
		xfer_print_error(SFTP_NAME, place->path, "\"~user\" is not supported", NULL, 0);
		return SFTP_EXIT_FAILURE;
	}

	/* The starting directory itself needs nothing more. */
	same = strcmp(relative, ".");
	if (same == 0)
		return SFTP_EXIT_SUCCESS;

	/* The path as the server and the patterns read it. */
	error = sftp_path_absolute(session, relative, absolute, sizeof(absolute));
	if (error == 0)
		error = sftp_path_pattern(session, relative, pattern, sizeof(pattern));

	/* A path that cannot be made ends the run. */
	if (error != 0) {
		fprintf(stderr, "%s: %s\n", SFTP_NAME, strerror(error));
		return SFTP_EXIT_FAILURE;
	}

	/* A directory is where the session starts, unless a local name asks for it to be fetched. */
	error = xfer_remote_stat(session->link, absolute, 1, &attrs);
	if (error == 0 &&
	    local == NULL &&
	    (attrs.flags & SSH_FILEXFER_ATTR_PERMISSIONS) != 0 &&
	    S_ISDIR((mode_t)attrs.permissions)) {
		error = xfer_remote_realpath(session->link, absolute, resolved, sizeof(resolved));
		if (error != 0) {
			(void)sftp_remote_failure(session, error, "stat remote", absolute);
			return SFTP_EXIT_FAILURE;
		}

		/* That directory is the current one. */
		(void)snprintf(session->pwd, sizeof(session->pwd), "%s", resolved);
		if (!session->silent) {
			fprintf(stderr, "Changing to: ");
			length = strlen(resolved);
			xfer_print_name(stderr, (const uint8_t *)resolved, length);
			fputc('\n', stderr);
		}

		/* Succeeded: the session starts there. */
		return SFTP_EXIT_SUCCESS;
	}

	/* A lost connection ends the run. */
	if (error == EPIPE) {
		(void)sftp_remote_failure(session, error, "stat remote", absolute);
		return SFTP_EXIT_CONNECTION;
	}

	/* Anything else is fetched, and that is all. */
	*finished = 1;
	outcome = sftp_fetch(session, pattern, local);
	(void)fflush(stdout);
	if (outcome == SFTP_LOST)
		return SFTP_EXIT_CONNECTION;

	/* Or the fetch failed. */
	if (outcome != SFTP_DONE)
		return SFTP_EXIT_FAILURE;

	/* Succeeded: fetched. */
	return SFTP_EXIT_SUCCESS;
}

/* Reads and runs commands until the input or the session ends; returns the exit status. */
static int
main_commands(
	struct sftp_session *session,
	FILE *input,
	int batch,
	int interactive)
{
	static char buffer[SFTP_LINE_MAX];
	const char *line;
	const char *command;
	char *typed;
	unsigned stops;
	unsigned now;
	int ignore;
	int quiet;
	int result;
	int signal_number;
	int error;

	/* A terminal has history. */
	if (interactive)
		using_history();

	/* Runs one command after another. */
	for (;;) {
		/* The next line, from the editor or the input. */
		typed = NULL;
		if (interactive) {
			typed = main_prompt();
			if (typed == NULL) {
				fputc('\n', stdout);
				break;
			}

			/* An empty line is not kept. */
			if (typed[0] != '\0')
				add_history(typed);

			/* The command is the line typed. */
			line = typed;
		} else {
			stops = xfer_link_stop_requests();
			error = main_read_line(input, buffer, sizeof(buffer));
			if (error == ENODATA)
				break;

			/* A signal that arrived while the line was read ends sftp. */
			now = xfer_link_stop_requests();
			if (now != stops)
				return SFTP_EXIT_FAILURE;

			/* A line that could not be read ends the run. */
			if (error != 0) {
				fprintf(stderr, "%s: %s\n", SFTP_NAME, strerror(error));
				return SFTP_EXIT_FAILURE;
			}

			/* The command is the line read. */
			line = buffer;
		}

		/* The "-" and "@" before a command. */
		command = line;
		while (*command == ' ' || *command == '\t')
			command++;

		/* The marks say whether a failure passes and whether the command is shown. */
		ignore = 0;
		quiet = 0;
		while (*command == '-' || *command == '@') {
			if (*command == '-')
				ignore = 1;
			else
				quiet = 1;

			/* The next mark, or the command, follows. */
			command++;
		}

		/* A command not typed is shown. */
		if (!interactive && !quiet)
			printf("%s%s\n", SFTP_PROMPT, line);

		/* Written out before anything the command says on standard error. */
		(void)fflush(stdout);

		/* Runs it. */
		stops = xfer_link_stop_requests();
		result = sftp_command_run(session, command);
		(void)fflush(stdout);
		free(typed);
		if (result == SFTP_QUIT)
			break;

		/* A lost connection ends sftp with its own status. */
		if (result == SFTP_LOST)
			return SFTP_EXIT_CONNECTION;

		/* ^C ends the command; outside a terminal, or another signal, ends sftp. */
		now = xfer_link_stop_requests();
		signal_number = xfer_link_stop_signal();
		if (now != stops &&
		    (!interactive || signal_number != SIGINT))
			return SFTP_EXIT_FAILURE;

		/* A batch file stops at a failure not marked to be passed. */
		if (result == SFTP_FAILED &&
		    batch &&
		    !ignore)
			return SFTP_EXIT_FAILURE;
	}

	/* Succeeded: the input ended or the user left. */
	return SFTP_EXIT_SUCCESS;
}

/* Reads a line with editing; a signal to end the program ends it while the line is typed. */
static char *
main_prompt(void)
{
	static const int numbers[] = { SIGTERM, SIGHUP };
	struct sigaction kept[2];
	struct sigaction action;
	char *typed;
	unsigned index;
	int failed[2];

	/* The handlers that only count would leave the editor waiting. */
	memset(&action, 0, sizeof(action));
	action.sa_handler = SIG_DFL;
	sigemptyset(&action.sa_mask);
	for (index = 0; index < 2U; index++) {
		failed[index] = sigaction(numbers[index], NULL, &kept[index]);
		if (failed[index] == 0 && kept[index].sa_handler != SIG_IGN)
			(void)sigaction(numbers[index], &action, NULL);
	}

	/* Reads the line, then counts them again. */
	typed = readline(SFTP_PROMPT);
	for (index = 0; index < 2U; index++) {
		if (failed[index] == 0)
			(void)sigaction(numbers[index], &kept[index], NULL);
	}

	/* NULL at the end of the input. */
	return typed;
}

/* Reads one line without its newline.  Returns 0, ENODATA (the end), E2BIG (too long) or another errno value. */
static int
main_read_line(
	FILE *input,
	char *line,
	size_t capacity)
{
	char *got;
	size_t length;
	int failed;
	int next;

	/* The line, or the end. */
	errno = 0;
	got = fgets(line, (int)capacity, input);
	if (got == NULL) {
		failed = ferror(input);
		if (!failed)
			return ENODATA;

		/* The read failed. */
		if (errno != 0)
			return errno;

		/* A failure that left no errno value. */
		return EIO;
	}

	/* Its newline goes; one too long is read to its end and refused. */
	length = strlen(line);
	if (length > 0 && line[length - 1U] == '\n') {
		line[length - 1U] = '\0';
	} else if (length + 1U >= capacity) {
		/* Skips the rest of the line, then refuses it. */
		for (;;) {
			next = fgetc(input);
			if (next == EOF || next == '\n')
				break;
		}

		/* The command is not run cut short. */
		return E2BIG;
	}

	/* Succeeded: the line, which at the end of the input may have had no newline. */
	return 0;
}
