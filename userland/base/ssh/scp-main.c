/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scp program: copies files and trees between this machine and
 * servers over SFTP, with the arguments and the options of scp(1) of
 * OpenSSH (the meaning of each option is in scp.1).
 *
 * A path on a server is written "[user@]host:[path]" or
 * "scp://[user@]host[:port][/path]".  A copy between two paths of this
 * machine is left to cp, and a copy between two servers goes through this
 * machine.  With several sources the destination is a directory.  A
 * source that fails does not stop the others; a connection that cannot be
 * made or ends does.
 *
 * The exit status is 0 when everything was copied, 1 for a wrong command
 * line or a copy that failed, and 255 for a connection that did not come
 * up or was lost.
 */

#include <errno.h>
#include <limits.h>
#include <locale.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "xfer-copy.h"

/* The name in messages, and the scheme of a URI. */
#define SCP_NAME		"scp"

/* The option letters getopt reads; a ":" first tells a missing argument apart. */
#define SCP_OPTIONS		":346ABCOpqRrsTvc:D:F:i:J:l:o:P:S:X:"

/* The client program unless -S names another, and the copy within this machine. */
#define SCP_SSH			"ssh"
#define SCP_CP			"/bin/cp"

/* The most -l takes (Kbit/s), and the bytes a second in one Kbit/s. */
#define SCP_LIMIT_MAX		100000000UL
#define SCP_LIMIT_BYTES		125U

/* The highest port -P takes. */
#define SCP_PORT_MAX		65535UL

/* The most arguments of the cp that copies within this machine, the NULL counted. */
#define SCP_CP_ARGUMENTS	7U

/* Initial room in ssh_arguments when the first option is added. */
#define SCP_SSH_ARGUMENTS_INITIAL	16U

/* The exit statuses. */
#define SCP_EXIT_SUCCESS	0
#define SCP_EXIT_FAILURE	1
#define SCP_EXIT_CONNECTION	255

/* The environment handed to cp. */
extern char **environ;

/*
 * What the command line asked for.  ssh_arguments holds the options that
 * go to ssh, in the order written; its strings point into argv.  port is
 * 0 and limit_bytes is 0 when -P and -l were not given.
 */
struct scp_options {
	const char *ssh;
	const char *server;
	const char **ssh_arguments;
	unsigned ssh_argument_count;
	unsigned ssh_argument_capacity;
	unsigned port;
	uint64_t limit_bytes;
	int recurse;
	int preserve;
	int quiet;
	int verbose;
	int compress;
};

/*
 * One run: how to copy and to connect, and the open connections.  source
 * is the connection of the last remote source, made for source_place; it
 * is kept while the next source names the same server.  target is the one
 * of a remote destination.
 */
struct scp_run {
	struct xfer_copy_options copy;
	struct xfer_link_options link;
	struct xfer_link *source;
	const struct xfer_place *source_place;
	struct xfer_link *target;
};

static int scp_parse_options(int argc, char *const *argv, struct scp_options *options);
static int scp_add_ssh(struct scp_options *options, const char *argument);
static int scp_parse_number(const char *text, unsigned long maximum, unsigned long *value);
static void scp_usage(void);
static int scp_copy_all(struct scp_run *run, const struct scp_options *options, const struct xfer_place *places, unsigned count);
static int scp_check_target(struct scp_run *run, const struct xfer_place *places, unsigned sources);
static int scp_make_remote_directory(struct scp_run *run, const struct xfer_place *first, const struct xfer_place *target);
static int scp_copy_one(struct scp_run *run, const struct scp_options *options, const struct xfer_place *source, const struct xfer_place *target);
static int scp_connect(struct scp_run *run, const struct xfer_place *place, struct xfer_link **link);
static int scp_same_server(const struct xfer_place *first, const struct xfer_place *second);
static int scp_copy_local(const struct scp_options *options, const char *from, const char *to);

/*
 * Runs one scp command line.
 */
int
main(
	int argc,
	char **argv)
{
	struct scp_options options;
	struct scp_run run;
	struct xfer_place *places;
	const char *reason;
	unsigned count;
	unsigned index;
	int status;
	int error;

	/* The names a server sends are printed as the user's locale reads them. */
	(void)setlocale(LC_CTYPE, "");

	/* Defaults; ssh_arguments grows as options are read. */
	memset(&options, 0, sizeof(options));
	options.ssh = SCP_SSH;

	/* The options, then at least one source and the destination. */
	status = scp_parse_options(argc, argv, &options);
	if (status == SCP_EXIT_SUCCESS && argc - optind < 2) {
		scp_usage();
		status = SCP_EXIT_FAILURE;
	}

	/* Leaves for a wrong option or too few arguments. */
	if (status != SCP_EXIT_SUCCESS) {
		free(options.ssh_arguments);
		return status;
	}

	/* A line about the one option that does nothing. */
	if (options.compress && options.verbose)
		fprintf(stderr, "%s: -C: compression is not supported\n", SCP_NAME);

	/* Reads every argument before anything is copied. */
	count = (unsigned)(argc - optind);
	places = calloc(count, sizeof(*places));
	if (places == NULL) {
		fprintf(stderr, "%s: %s\n", SCP_NAME, strerror(ENOMEM));
		free(options.ssh_arguments);
		return SCP_EXIT_FAILURE;
	}

	/* Parses each argument, stopping at the first bad one. */
	for (index = 0; index < count; index++) {
		error = xfer_place_parse(argv[optind + (int)index], SCP_NAME, &places[index]);
		if (error != 0) {
			reason = strerror(error);

			/* A refused user, host or URI gets words of its own. */
			if (error == EINVAL)
				reason = "not a valid user, host or URI";

			/* Says which argument was refused, and why. */
			xfer_print_error(SCP_NAME, argv[optind + (int)index], reason, NULL, 0);
			status = SCP_EXIT_FAILURE;
			break;
		}

		/* The port of a URI wins over -P. */
		if (places[index].remote && places[index].port == 0)
			places[index].port = options.port;
	}

	/* How the copies are made and the connections opened. */
	memset(&run, 0, sizeof(run));
	run.copy.recurse = options.recurse;
	run.copy.preserve = options.preserve;
	run.copy.follow_links = 1;
	run.copy.quiet = options.quiet;
	run.copy.limit_bytes = options.limit_bytes;
	run.copy.program = SCP_NAME;
	run.link.ssh = options.ssh;
	run.link.server = options.server;
	run.link.ssh_arguments = options.ssh_arguments;
	run.link.ssh_argument_count = options.ssh_argument_count;
	run.link.subsystem = "sftp";

	/* Copies, then closes what was opened. */
	if (status == SCP_EXIT_SUCCESS)
		status = scp_copy_all(&run, &options, places, count);

	/* Closes the connection of the last remote source. */
	if (run.source != NULL)
		(void)xfer_link_close(run.source);

	/* Closes the connection of the remote destination. */
	if (run.target != NULL)
		(void)xfer_link_close(run.target);

	/* Releases the arguments. */
	for (index = 0; index < count; index++)
		xfer_place_free(&places[index]);

	/* Releases the places and ssh's options. */
	free(places);
	free(options.ssh_arguments);

	/* The status says how the copy failed. */
	if (status != SCP_EXIT_SUCCESS)
		return status;

	/* Succeeded: everything was copied. */
	return SCP_EXIT_SUCCESS;
}

/* Reads the options; returns SCP_EXIT_SUCCESS, or the status to leave with after saying why. */
static int
scp_parse_options(
	int argc,
	char *const *argv,
	struct scp_options *options)
{
	unsigned long value;
	int letter;
	int error;

	/* Reads each option; the messages about wrong options are printed here. */
	opterr = 0;
	for (;;) {
		letter = getopt(argc, argv, SCP_OPTIONS);
		if (letter == -1)
			break;

		/* Takes one option; only adding an argument of ssh can fail. */
		error = 0;
		switch (letter) {
		case 'r':
			options->recurse = 1;
			break;
		case 'p':
			options->preserve = 1;
			break;
		case 'q':
			options->quiet = 1;
			error = scp_add_ssh(options, "-q");
			break;
		case 'v':
			options->verbose = 1;
			error = scp_add_ssh(options, "-v");
			break;
		case 'B':
			error = scp_add_ssh(options, "-oBatchMode=yes");
			break;
		case 'C':
			options->compress = 1;
			break;
		case '3':
		case 's':
		case 'T':
			/* Copies between servers go through here, over SFTP, and no name is taken that was not asked for. */
			break;
		case 'i':
			error = scp_add_ssh(options, "-i");
			if (error == 0)
				error = scp_add_ssh(options, optarg);

			break;
		case 'o':
			error = scp_add_ssh(options, "-o");
			if (error == 0)
				error = scp_add_ssh(options, optarg);

			break;
		case 'F':
			error = scp_add_ssh(options, "-F");
			if (error == 0)
				error = scp_add_ssh(options, optarg);

			break;
		case 'S':
			options->ssh = optarg;
			break;
		case 'D':
			options->server = optarg;
			break;
		case 'P':
			error = scp_parse_number(optarg, SCP_PORT_MAX, &value);
			if (error != 0) {
				fprintf(stderr, "%s: bad port \"%s\"\n", SCP_NAME, optarg);
				return SCP_EXIT_FAILURE;
			}

			/* The port of every server named without one. */
			options->port = (unsigned)value;
			break;
		case 'l':
			error = scp_parse_number(optarg, SCP_LIMIT_MAX, &value);
			if (error != 0) {
				scp_usage();
				return SCP_EXIT_FAILURE;
			}

			/* Kbit/s as bytes a second. */
			options->limit_bytes = (uint64_t)value * SCP_LIMIT_BYTES;
			break;
		case ':':
			fprintf(stderr, "%s: option requires an argument -- %c\n", SCP_NAME, optopt);
			scp_usage();
			return SCP_EXIT_FAILURE;
		case '4':
		case '6':
		case 'A':
		case 'c':
		case 'J':
		case 'O':
		case 'R':
		case 'X':
			fprintf(stderr, "%s: -%c is not supported\n", SCP_NAME, letter);
			return SCP_EXIT_FAILURE;
		default:
			fprintf(stderr, "%s: unknown option -- %c\n", SCP_NAME, optopt);
			scp_usage();
			return SCP_EXIT_FAILURE;
		}

		/* Growing ssh_arguments failed. */
		if (error != 0) {
			fprintf(stderr, "%s: %s\n", SCP_NAME, strerror(error));
			return SCP_EXIT_FAILURE;
		}
	}

	/* Succeeded: the options are read. */
	return SCP_EXIT_SUCCESS;
}

/* Appends one argument of ssh, growing the array as needed; returns 0 or ENOMEM. */
static int
scp_add_ssh(
	struct scp_options *options,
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

		/* Doubles the room, never past what the count or the size can say. */
		if (options->ssh_argument_capacity == 0U) {
			capacity = SCP_SSH_ARGUMENTS_INITIAL;
		} else if ((size_t)options->ssh_argument_capacity > limit / 2U) {
			if ((size_t)options->ssh_argument_capacity >= limit)
				return ENOMEM;

			/* The last growth stops at the limit. */
			capacity = limit;
		} else {
			capacity = (size_t)options->ssh_argument_capacity * 2U;
		}

		/* Grows the array. */
		grown = realloc(options->ssh_arguments, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* Takes the grown array. */
		options->ssh_arguments = grown;
		options->ssh_argument_capacity = (unsigned)capacity;
	}

	/* The order written is the order ssh reads. */
	options->ssh_arguments[options->ssh_argument_count] = argument;
	options->ssh_argument_count++;

	/* Succeeded: the argument is appended. */
	return 0;
}

/* Reads a decimal number from 1 to maximum; returns 0 or EINVAL. */
static int
scp_parse_number(
	const char *text,
	unsigned long maximum,
	unsigned long *value)
{
	char *end;

	/* Digits only: no sign and no space before them. */
	if (text[0] < '0' || text[0] > '9')
		return EINVAL;

	/* Converts the digits, catching a number that overflows. */
	errno = 0;
	*value = strtoul(text, &end, 10);
	if (errno != 0 || *end != '\0')
		return EINVAL;

	/* Zero and a number past the maximum are refused. */
	if (*value == 0 || *value > maximum)
		return EINVAL;

	/* Succeeded: *value is the number. */
	return 0;
}

/* Prints how scp is run. */
static void
scp_usage(void)
{
	/* The words of scp(1), so what a user knows holds here. */
	fprintf(stderr,
	    "usage: scp [-346ABCOpqRrsTv] [-c cipher] [-D sftp_server_path] [-F ssh_config]\n"
	    "           [-i identity_file] [-J destination] [-l limit] [-o ssh_option]\n"
	    "           [-P port] [-S program] [-X sftp_option] source ... target\n");
}

/* Copies every source to the last place; returns the exit status. */
static int
scp_copy_all(
	struct scp_run *run,
	const struct scp_options *options,
	const struct xfer_place *places,
	unsigned count)
{
	const struct xfer_place *target;
	unsigned sources;
	unsigned index;
	unsigned stops;
	int status;
	int error;

	/* The destination is the last argument. */
	sources = count - 1U;
	target = &places[sources];

	/* A remote destination is connected once, before any source. */
	if (target->remote) {
		error = scp_connect(run, target, &run->target);
		if (error == EINTR)
			return SCP_EXIT_FAILURE;

		/* The destination's connection did not come up. */
		if (error != 0)
			return SCP_EXIT_CONNECTION;
	}

	/* Several sources need a directory to go into. */
	if (sources > 1U) {
		status = scp_check_target(run, places, sources);
		if (status != SCP_EXIT_SUCCESS)
			return status;
	}

	/* Each source in turn, until a signal or a lost connection. */
	status = SCP_EXIT_SUCCESS;
	for (index = 0; index < sources; index++) {
		stops = xfer_link_stop_requests();
		if (stops != 0)
			return SCP_EXIT_FAILURE;

		/* Copies this source. */
		error = scp_copy_one(run, options, &places[index], target);
		if (error == EPIPE)
			return SCP_EXIT_CONNECTION;

		/* A signal ends the copies. */
		if (error == EINTR)
			return SCP_EXIT_FAILURE;

		/* A failed source leaves the others to be copied. */
		if (error != 0)
			status = SCP_EXIT_FAILURE;
	}

	/* A source that failed makes the run fail. */
	if (status != SCP_EXIT_SUCCESS)
		return status;

	/* Succeeded: every source was copied. */
	return SCP_EXIT_SUCCESS;
}

/* Sees that the destination of several sources is a directory; returns the exit status. */
static int
scp_check_target(
	struct scp_run *run,
	const struct xfer_place *places,
	unsigned sources)
{
	const struct xfer_place *target;
	struct ssh_sftp_attrs attrs;
	struct stat status;
	const uint8_t *detail;
	const char *path;
	size_t detail_size;
	int result;
	int error;

	/* A directory of this machine must be there already. */
	target = &places[sources];
	if (!target->remote) {
		result = stat(target->path, &status);
		if (result != 0) {
			xfer_print_error(SCP_NAME, target->path, strerror(errno), NULL, 0);
			return SCP_EXIT_FAILURE;
		}

		/* It is there; it must be a directory. */
		if (!S_ISDIR(status.st_mode)) {
			xfer_print_error(SCP_NAME, target->path, strerror(ENOTDIR), NULL, 0);
			return SCP_EXIT_FAILURE;
		}

		/* Succeeded: the sources go into it. */
		return SCP_EXIT_SUCCESS;
	}

	/* What the server has at the destination, a link followed. */
	error = xfer_path_from_home(target->path, &path);
	if (error != 0) {
		xfer_print_error(SCP_NAME, target->path, "\"~user\" is not supported", NULL, 0);
		return SCP_EXIT_FAILURE;
	}

	/* Asks the server what is at the destination. */
	memset(&attrs, 0, sizeof(attrs));
	error = xfer_remote_stat(run->target, path, 1, &attrs);

	/* A missing destination of files sent from here is made. */
	if (error == ENOENT && !places[0].remote) {
		result = scp_make_remote_directory(run, &places[0], target);
		return result;
	}

	/* The stat failed otherwise. */
	if (error == EPIPE) {
		xfer_print_error(SCP_NAME, target->path, "connection closed", NULL, 0);
		return SCP_EXIT_CONNECTION;
	}

	/* Any other failure of the stat ends the copy. */
	if (error != 0 && error != ENOENT) {
		detail = xfer_remote_detail(run->target, error, &detail_size);
		xfer_print_error(SCP_NAME, target->path, strerror(error), detail, detail_size);
		return SCP_EXIT_FAILURE;
	}

	/* The destination must be a directory. */
	if (error == ENOENT || (attrs.flags & SSH_FILEXFER_ATTR_PERMISSIONS) == 0 || !S_ISDIR((mode_t)attrs.permissions)) {
		xfer_print_error(SCP_NAME, target->path, "destination is not a directory", NULL, 0);
		return SCP_EXIT_FAILURE;
	}

	/* Succeeded: the sources go into it. */
	return SCP_EXIT_SUCCESS;
}

/* Makes the missing remote directory several local sources go into, with the mode of the first; returns the exit status. */
static int
scp_make_remote_directory(
	struct scp_run *run,
	const struct xfer_place *first,
	const struct xfer_place *target)
{
	struct stat status;
	const uint8_t *detail;
	const char *path;
	size_t detail_size;
	uint32_t mode;
	int result;
	int error;

	/* The first source's mode, with the owner's full access so it can be filled. */
	mode = 0777U;
	result = stat(first->path, &status);
	if (result == 0)
		mode = ((uint32_t)status.st_mode & 0777U) | 0700U;

	/* The path was taken from home before, so it is taken again. */
	error = xfer_path_from_home(target->path, &path);
	if (error == 0)
		error = xfer_remote_mkdir(run->target, path, mode);

	/* A lost connection ends the run. */
	if (error == EPIPE) {
		xfer_print_error(SCP_NAME, target->path, "connection closed", NULL, 0);
		return SCP_EXIT_CONNECTION;
	}

	/* Any other failure to make the directory. */
	if (error != 0) {
		detail = xfer_remote_detail(run->target, error, &detail_size);
		xfer_print_error(SCP_NAME, target->path, strerror(error), detail, detail_size);
		return SCP_EXIT_FAILURE;
	}

	/* Succeeded: the directory is there. */
	return SCP_EXIT_SUCCESS;
}

/* Copies one source to the destination; returns 0, EIO, EINTR or EPIPE. */
static int
scp_copy_one(
	struct scp_run *run,
	const struct scp_options *options,
	const struct xfer_place *source,
	const struct xfer_place *target)
{
	int same;
	int error;

	/* Both on this machine: cp does it. */
	if (!source->remote && !target->remote) {
		error = scp_copy_local(options, source->path, target->path);
		return error;
	}

	/* From this machine to the destination's server. */
	if (!source->remote) {
		error = xfer_put(run->target, source->path, target->path, &run->copy);
		return error;
	}

	/* The source's server: the connection is kept while it stays the same. */
	same = 0;
	if (run->source != NULL)
		same = scp_same_server(run->source_place, source);

	/* A connection to another server is closed. */
	if (run->source != NULL && !same) {
		(void)xfer_link_close(run->source);
		run->source = NULL;
	}

	/* Connects to the source's server when there is no connection to it. */
	if (run->source == NULL) {
		error = scp_connect(run, source, &run->source);
		if (error == EINTR)
			return EINTR;

		/* The connection did not come up. */
		if (error != 0)
			return EPIPE;

		/* Remembers which server the connection is to. */
		run->source_place = source;
	}

	/* From that server to this machine. */
	if (!target->remote) {
		error = xfer_get(run->source, source->path, target->path, &run->copy);
		return error;
	}

	/* From one server to another through this machine. */
	error = xfer_relay(run->source, source->path, run->target, target->path, &run->copy);
	if (error != 0)
		return error;

	/* Succeeded: the source was relayed. */
	return 0;
}

/* Opens a connection to the server of place, saying why when it does not come up. */
static int
scp_connect(
	struct scp_run *run,
	const struct xfer_place *place,
	struct xfer_link **link)
{
	int error;

	/* Starts ssh, or the server of -D. */
	error = xfer_link_open(&run->link, place, link);
	if (error != 0) {
		/* A signal stopped the wait; nothing needs saying. */
		if (error == EINTR)
			return error;

		/* A connection that did not come up was explained by ssh already. */
		if (error == EPIPE) {
			fprintf(stderr, "%s: Connection closed\n", SCP_NAME);
			return error;
		}

		/* Any other failure happened here. */
		xfer_print_error(SCP_NAME, place->host, strerror(error), NULL, 0);
		return error;
	}

	/* Succeeded: the connection is up. */
	return 0;
}

/* Returns whether two remote places are on the same server, with the same user and port. */
static int
scp_same_server(
	const struct xfer_place *first,
	const struct xfer_place *second)
{
	int same;

	/* The host as it is written, and the port. */
	same = strcmp(first->host, second->host);
	if (same != 0 || first->port != second->port)
		return 0;

	/* With a user absent, they match only when both are absent. */
	if (first->user == NULL || second->user == NULL) {
		if (first->user == NULL && second->user == NULL)
			return 1;

		/* One names a user and the other does not. */
		return 0;
	}

	/* Both name a user; the names decide. */
	same = strcmp(first->user, second->user);
	if (same != 0)
		return 0;

	/* Succeeded: the same server, user and port. */
	return 1;
}

/* Copies within this machine with cp; returns 0 or EIO. */
static int
scp_copy_local(
	const struct scp_options *options,
	const char *from,
	const char *to)
{
	const char *arguments[SCP_CP_ARGUMENTS];
	unsigned count;
	pid_t child;
	pid_t waited;
	int status;
	int error;

	/* cp with -r as given. */
	count = 0;
	arguments[count] = "cp";
	count++;
	if (options->recurse) {
		arguments[count] = "-r";
		count++;
	}

	/* -p is passed on as given. */
	if (options->preserve) {
		arguments[count] = "-p";
		count++;
	}

	/* The paths come after "--", so none is taken for an option. */
	arguments[count] = "--";
	count++;
	arguments[count] = from;
	count++;
	arguments[count] = to;
	count++;
	arguments[count] = NULL;

	/* posix_spawn takes the arguments as strings it does not change. */
	error = posix_spawn(&child, SCP_CP, NULL, NULL, (char *const *)arguments, environ);
	if (error != 0) {
		xfer_print_error(SCP_NAME, SCP_CP, strerror(error), NULL, 0);
		return EIO;
	}

	/* Waits for it, past signals. */
	for (;;) {
		waited = waitpid(child, &status, 0);
		if (waited == child)
			break;

		/* Only an interrupted wait is tried again. */
		if (errno != EINTR) {
			xfer_print_error(SCP_NAME, SCP_CP, strerror(errno), NULL, 0);
			return EIO;
		}
	}

	/* cp said what failed. */
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return EIO;

	/* Succeeded: cp copied it. */
	return 0;
}
