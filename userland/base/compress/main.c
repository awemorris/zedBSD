/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD compress and uncompress userland commands.
 *
 * compress writes .Z files with the adaptive Lempel-Ziv-Welch method of
 * <userland/base/common/lzw.h>, or .gz files by running gzip.  With -d, and
 * as uncompress, it expands either kind; which one a file is comes from its
 * first two bytes, never from its name.
 */

#include "userland/base/common/lzw.h"

#include <errno.h>
#include <fcntl.h>
#include <langinfo.h>
#include <limits.h>
#include <locale.h>
#include <regex.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

/*
 * The gzip program that makes and reads .gz data.  A test build points it
 * at the gzip of the host.
 */
#ifndef COMPRESS_GZIP_PATH
#define COMPRESS_GZIP_PATH "/bin/gzip"
#endif

/* The widest and narrowest code of the Lempel-Ziv-Welch method, in bits. */
#define COMPRESS_LZW_BITS_MIN 9
#define COMPRESS_LZW_BITS_MAX 16

/* The levels gzip takes, and the one it uses when none is asked for. */
#define COMPRESS_LEVEL_MIN 1
#define COMPRESS_LEVEL_MAX 9
#define COMPRESS_LEVEL_DEFAULT 6

/* How many leading bytes tell the two kinds of compressed file apart. */
#define COMPRESS_MAGIC_LENGTH 2

/* The size of the buffer the copy between two descriptors goes through. */
#define COMPRESS_COPY_SIZE 8192

/*
 * What a stream transform reports when expansion was asked for and the data
 * is not in a compressed format.  Every other failure is -1 with errno set.
 */
#define COMPRESS_NOT_COMPRESSED (-2)

/* The methods compress -m names. */
enum compress_algorithm {
	COMPRESS_ALGORITHM_LZW,
	COMPRESS_ALGORITHM_DEFLATE,
	COMPRESS_ALGORITHM_GZIP
};

/* The kinds of compressed data an expansion can find. */
enum compress_format {
	COMPRESS_FORMAT_UNKNOWN,
	COMPRESS_FORMAT_LZW,
	COMPRESS_FORMAT_GZIP
};

/*
 * What the command line asked for.
 *
 * bits_value and bits_given hold -b as typed; bits is what it means once the
 * method is known, so that -b may come before or after -m.
 */
struct options {
	int algorithm;
	unsigned long bits_value;
	int bits_given;
	unsigned bits;
	int standard_output;
	int force;
	int verbose;
	int decompress;
};

/* The name this program was run as, for its messages. */
static const char *program;

/* The environment handed to the gzip child. */
extern char **environ;

static const char *base_name(const char *path);
static int is_uncompress(void);
static void usage(void);
static void error_path(const char *path);
static void report_not_compressed(const char *path);
static int parse_algorithm(const char *name, int *algorithm);
static int resolve_bits(struct options *options);
static int write_all(int output, const unsigned char *data, size_t length);
static int copy_stream(int input, int output);
static int feed_stream(int output, const unsigned char *prefix, size_t prefix_length, int input);
static int read_prefix(int input, unsigned char *prefix, size_t *length);
static int format_of(const unsigned char *prefix, size_t length);
static int wait_for_child(pid_t child, int *wait_status);
static int child_succeeded(int wait_status, int pipe_is_good);
static int gzip_actions(posix_spawn_file_actions_t *actions, const int *pipe_fds, int input, int output);
static int gzip_start(int input, int output, const struct options *options, const int *pipe_fds, pid_t *child);
static int filter_gzip(int input, int output, const struct options *options, const unsigned char *prefix, size_t prefix_length);
static int filter_lzw_decompress(int input, int output, const unsigned char *prefix, size_t prefix_length);
static int filter_run(int input, int output, const struct options *options, const unsigned char *prefix, size_t prefix_length);
static int transform_stream(int input, int output, const struct options *options);
static void report_stream_failure(int result, const char *name);
static int has_suffix(const char *name, const char *suffix);
static char *join_suffix(const char *name, const char *suffix);
static char *duplicate_name(const char *name);
static int check_component(const char *path);
static int compression_names(const char *operand, const struct options *options, char **input_path, char **output_path);
static char *find_compressed_input(const char *operand);
static int expansion_names(const char *operand, char **input_path, char **output_path);
static int resolve_names(const char *operand, const struct options *options, char **input_path, char **output_path);
static int confirm_overwrite(const char *name);
static int finish_output(int output, const struct stat *input_stat);
static void report_replaced(const char *input_path, const char *output_path, const struct stat *input_stat, const struct stat *output_stat, const struct options *options);
static int fill_output(int input, int output, const struct stat *input_stat, const char *input_path, const struct options *options, struct stat *output_stat);
static int remove_input(const char *input_path, const char *output_path, const struct options *options);
static void discard_temporary(char *temporary);
static int replace_file(int input, const struct stat *input_stat, const char *input_path, const char *output_path, const struct options *options);
static int open_regular(const char *path, struct stat *input_stat);
static int handle_input(int input, const struct stat *input_stat, const char *input_path, const char *output_path, const struct options *options);
static int transform_file(const char *operand, const struct options *options);

/*
 * Runs the compress command.
 *
 * Returns 0 when every file was handled, 1 or more than 2 when one could not
 * be, and 2 when no file failed but some would have grown and were left alone.
 */
int
main(
	int argc,
	char **argv)
{
	struct options options;
	const char *optstring;
	char *end;
	unsigned long value;
	int ch;
	int index;
	int status;
	int result;
	int error;
	int same;
	int uncompress_name;

	/* The affirmative answer is that of the locale of the environment. */
	(void)setlocale(LC_ALL, "");

	/* Names the program in its messages. */
	program = base_name(argv[0]);

	/* Starts from the defaults of the method the old compress had. */
	memset(&options, 0, sizeof(options));
	options.algorithm = COMPRESS_ALGORITHM_LZW;

	/* The uncompress name always expands and takes only -c, -f and -v. */
	optstring = "b:cdfgm:v";
	uncompress_name = is_uncompress();
	if (uncompress_name) {
		options.decompress = 1;
		optstring = "cfv";
	}

	/* Reads each option of the command line. */
	for (;;) {
		ch = getopt(argc, argv, optstring);
		if (ch == -1) {
			break;
		}

		/* Applies the option. */
		switch (ch) {
		case 'b':
			/* Reads the bits or level, which must be all digits. */
			end = NULL;
			value = strtoul(optarg, &end, 10);
			if (*optarg == '\0' || *end != '\0') {
				usage();
				return 2;
			}

			/* Keeps it until the method is known. */
			options.bits_value = value;
			options.bits_given = 1;
			break;
		case 'c':
			options.standard_output = 1;
			break;
		case 'd':
			options.decompress = 1;
			break;
		case 'f':
			options.force = 1;
			break;
		case 'g':
			/* -g is -m gzip, and the last of -g and -m wins. */
			options.algorithm = COMPRESS_ALGORITHM_GZIP;
			break;
		case 'm':
			/* Names the method; one that is not known ends the run. */
			error = parse_algorithm(optarg, &options.algorithm);
			if (error != 0) {
				fprintf(stderr, "%s: %s: unknown algorithm\n", program, optarg);
				return 3;
			}

			/* A known method is taken. */
			break;
		case 'v':
			options.verbose = 1;
			break;
		default:
			usage();
			return 2;
		}
	}

	/* Settles what -b means now that the method is known. */
	error = resolve_bits(&options);
	if (error != 0) {
		usage();
		return 2;
	}

	/* With no file operand the data goes from standard input to standard output. */
	if (optind == argc) {
		result = transform_stream(STDIN_FILENO, STDOUT_FILENO, &options);
		if (result != 0) {
			report_stream_failure(result, "standard input");
			return 1;
		}

		/* Succeeded: standard input is transformed. */
		return 0;
	}

	/*
	 * Handles each operand, an operand of - being standard input.  A failure
	 * of one file does not stop the rest; an error outranks the "would have
	 * grown" report.
	 */
	status = 0;
	for (index = optind; index < argc; index++) {
		same = strcmp(argv[index], "-");
		if (same == 0) {
			result = transform_stream(STDIN_FILENO, STDOUT_FILENO, &options);
			if (result != 0) {
				report_stream_failure(result, "standard input");
				result = 1;
			}
		} else {
			result = transform_file(argv[index], &options);
		}

		/* Keeps the worst outcome so far. */
		if (result == 1) {
			status = 1;
		} else if (result == 2 && status == 0) {
			status = 2;
		}
	}

	/* Reports how the files fared. */
	return status;
}

/* Returns the last component of a path. */
static const char *
base_name(
	const char *path)
{
	const char *slash;

	/* Finds the last slash. */
	slash = strrchr(path, '/');
	if (slash == NULL) {
		return path;
	}

	/* The part after the last slash. */
	return slash + 1;
}

/* Tells whether this program was run under the name uncompress. */
static int
is_uncompress(
	void)
{
	int same;

	/* Compares the name the program was run as. */
	same = strcmp(program, "uncompress");
	if (same == 0) {
		return 1;
	}

	/* Any other name is compress. */
	return 0;
}

/* Writes the synopsis of this program to standard error. */
static void
usage(
	void)
{
	int uncompress_name;

	/* uncompress has one form; compress has the three of the standard. */
	uncompress_name = is_uncompress();
	if (uncompress_name) {
		fprintf(stderr, "usage: %s [-cfv] [file ...]\n", program);
		return;
	}

	/* Writes the three forms of compress. */
	fprintf(stderr, "usage: %s [-fv] [-b bits] [-g | -m algo] [file ...]\n", program);
	fprintf(stderr, "       %s -c [-v] [-b bits] [-g | -m algo] [file ...]\n", program);
	fprintf(stderr, "       %s -d [-cfv] [file ...]\n", program);
}

/* Writes the message for a failure that left an errno behind. */
static void
error_path(
	const char *path)
{
	/* Names the program, the file and the reason. */
	fprintf(stderr, "%s: %s: %s\n", program, path, strerror(errno));
}

/* Writes the message for data that is neither .Z nor .gz. */
static void
report_not_compressed(
	const char *path)
{
	/* Names the program and the file. */
	fprintf(stderr, "%s: %s: not in compressed format\n", program, path);
}

/*
 * Turns the name given to -m into a method.
 *
 * Returns 0 and the method, or -1 when the name is none of lzw, deflate and
 * gzip.
 */
static int
parse_algorithm(
	const char *name,
	int *algorithm)
{
	int same;

	/* Names the Lempel-Ziv-Welch method. */
	same = strcmp(name, "lzw");
	if (same == 0) {
		*algorithm = COMPRESS_ALGORITHM_LZW;
		return 0;
	}

	/* Names the plain deflate method, which gzip writes. */
	same = strcmp(name, "deflate");
	if (same == 0) {
		*algorithm = COMPRESS_ALGORITHM_DEFLATE;
		return 0;
	}

	/* Names the gzip method. */
	same = strcmp(name, "gzip");
	if (same == 0) {
		*algorithm = COMPRESS_ALGORITHM_GZIP;
		return 0;
	}

	/* The name is not one of the methods. */
	return -1;
}

/*
 * Settles the width of the codes or the level gzip works at.
 *
 * -b is a number of bits (9 to 16) for lzw and a level (1 to 9) for the gzip
 * methods.  An expansion has no use for it and does not check it.  Returns 0,
 * or -1 for a value out of range.
 */
static int
resolve_bits(
	struct options *options)
{
	unsigned long minimum;
	unsigned long maximum;

	/* An expansion ignores -b. */
	if (options->decompress) {
		return 0;
	}

	/* The range and the default depend on the method. */
	if (options->algorithm == COMPRESS_ALGORITHM_LZW) {
		minimum = COMPRESS_LZW_BITS_MIN;
		maximum = COMPRESS_LZW_BITS_MAX;
		options->bits = COMPRESS_LZW_BITS_MAX;
	} else {
		minimum = COMPRESS_LEVEL_MIN;
		maximum = COMPRESS_LEVEL_MAX;
		options->bits = COMPRESS_LEVEL_DEFAULT;
	}

	/* Takes -b when it was given and is in range. */
	if (options->bits_given) {
		if (options->bits_value < minimum || options->bits_value > maximum) {
			return -1;
		}

		/* Keeps the value, which is in range. */
		options->bits = (unsigned)options->bits_value;
	}

	/* Succeeded: bits holds the width or the level. */
	return 0;
}

/*
 * Writes all of a buffer to a descriptor.
 *
 * Returns 0, or -1 with errno set.
 */
static int
write_all(
	int output,
	const unsigned char *data,
	size_t length)
{
	size_t done;
	ssize_t count;

	/* Writes until everything is out, resuming after a short write. */
	done = 0;
	while (done < length) {
		count = write(output, data + done, length - done);
		if (count < 0 && errno == EINTR) {
			continue;
		} else if (count < 0) {
			return -1;
		}

		/* Counts what went out. */
		done += (size_t)count;
	}

	/* Succeeded: all the data is written. */
	return 0;
}

/*
 * Copies a descriptor to the end of its data into another.
 *
 * Returns 0, or -1 with errno set.
 */
static int
copy_stream(
	int input,
	int output)
{
	unsigned char buffer[COMPRESS_COPY_SIZE];
	ssize_t count;
	int error;

	/* Moves one buffer at a time until the input ends. */
	count = 1;
	while (count != 0) {
		count = read(input, buffer, sizeof(buffer));
		if (count < 0 && errno == EINTR) {
			count = 1;
			continue;
		} else if (count < 0) {
			return -1;
		}

		/* Passes the data on. */
		error = write_all(output, buffer, (size_t)count);
		if (error != 0) {
			return -1;
		}
	}

	/* Succeeded: the input was copied to its end. */
	return 0;
}

/*
 * Writes the prefix and then the rest of the input to a descriptor.
 *
 * Returns 0, or -1 with errno set.
 */
static int
feed_stream(
	int output,
	const unsigned char *prefix,
	size_t prefix_length,
	int input)
{
	int error;

	/* Writes the bytes already taken from the input. */
	error = write_all(output, prefix, prefix_length);
	if (error != 0) {
		return -1;
	}

	/* Copies the rest of the input. */
	error = copy_stream(input, output);
	if (error != 0) {
		return -1;
	}

	/* Succeeded: the whole input was passed on. */
	return 0;
}

/*
 * Reads the first bytes of the input, which name its format.
 *
 * Stores up to COMPRESS_MAGIC_LENGTH bytes and how many came.  Returns 0, or
 * -1 with errno set.
 */
static int
read_prefix(
	int input,
	unsigned char *prefix,
	size_t *length)
{
	size_t count;
	ssize_t got;

	/* Reads until the prefix is full or the input ends. */
	count = 0;
	got = 1;
	while (count < COMPRESS_MAGIC_LENGTH && got != 0) {
		got = read(input, prefix + count, COMPRESS_MAGIC_LENGTH - count);
		if (got < 0 && errno == EINTR) {
			got = 1;
			continue;
		} else if (got < 0) {
			return -1;
		}

		/* Counts what came. */
		count += (size_t)got;
	}

	/* Reports how many bytes were there. */
	*length = count;

	/* Succeeded: the prefix is read. */
	return 0;
}

/* Tells which kind of compressed data starts with these bytes. */
static int
format_of(
	const unsigned char *prefix,
	size_t length)
{
	/* A shorter start is neither format. */
	if (length < COMPRESS_MAGIC_LENGTH) {
		return COMPRESS_FORMAT_UNKNOWN;
	}

	/* The first byte is common to both. */
	if (prefix[0] != 0x1f) {
		return COMPRESS_FORMAT_UNKNOWN;
	}

	/* 1f 9d starts the Lempel-Ziv-Welch format. */
	if (prefix[1] == 0x9d) {
		return COMPRESS_FORMAT_LZW;
	}

	/* 1f 8b starts the gzip format. */
	if (prefix[1] == 0x8b) {
		return COMPRESS_FORMAT_GZIP;
	}

	/* Any other second byte is not a compressed format. */
	return COMPRESS_FORMAT_UNKNOWN;
}

/*
 * Waits for a child process, resuming after a signal.
 *
 * Returns 0 and its wait status, or -1 with errno set.
 */
static int
wait_for_child(
	pid_t child,
	int *wait_status)
{
	pid_t waited;

	/* Waits until the child changes state. */
	waited = -1;
	while (waited < 0) {
		waited = waitpid(child, wait_status, 0);
		if (waited < 0 && errno != EINTR) {
			return -1;
		}
	}

	/* Succeeded: the child's status is known. */
	return 0;
}

/*
 * Tells whether a child process ended well.
 *
 * With pipe_is_good a child killed by SIGPIPE counts as ending well: it only
 * stopped because its reader had finished.
 */
static int
child_succeeded(
	int wait_status,
	int pipe_is_good)
{
	int exited;
	int signaled;
	int code;
	int signal_number;

	/* Reads how the child ended. */
	exited = WIFEXITED(wait_status);
	signaled = WIFSIGNALED(wait_status);
	code = WEXITSTATUS(wait_status);
	signal_number = WTERMSIG(wait_status);

	/* A normal exit is good when its status is zero. */
	if (exited) {
		if (code == 0) {
			return 1;
		}

		/* A nonzero status is a failure. */
		return 0;
	}

	/* A signal is bad unless it is the broken pipe and that is allowed. */
	if (signaled) {
		if (signal_number == SIGPIPE && pipe_is_good) {
			return 1;
		}

		/* Any other signal is a failure. */
		return 0;
	}

	/* Anything else is not a good end. */
	return 0;
}

/*
 * Prepares the descriptors gzip starts with.
 *
 * The pipe's read end becomes its input and the output its output; every
 * other descriptor this program has open is closed in the child.  Returns 0,
 * or an errno value.
 */
static int
gzip_actions(
	posix_spawn_file_actions_t *actions,
	const int *pipe_fds,
	int input,
	int output)
{
	int error;

	/* Makes the pipe's read end gzip's standard input. */
	error = posix_spawn_file_actions_adddup2(actions, pipe_fds[0], STDIN_FILENO);
	if (error != 0) {
		return error;
	}

	/* Makes the output gzip's standard output. */
	error = posix_spawn_file_actions_adddup2(actions, output, STDOUT_FILENO);
	if (error != 0) {
		return error;
	}

	/* Closes the pipe's write end, so that gzip sees the end of its input. */
	error = posix_spawn_file_actions_addclose(actions, pipe_fds[1]);
	if (error != 0) {
		return error;
	}

	/* Closes the spare copy of the pipe's read end. */
	if (pipe_fds[0] > STDERR_FILENO) {
		error = posix_spawn_file_actions_addclose(actions, pipe_fds[0]);
		if (error != 0) {
			return error;
		}
	}

	/* Closes the spare copy of the output. */
	if (output > STDERR_FILENO) {
		error = posix_spawn_file_actions_addclose(actions, output);
		if (error != 0) {
			return error;
		}
	}

	/* Closes the input, which gzip does not read directly. */
	if (input > STDERR_FILENO) {
		error = posix_spawn_file_actions_addclose(actions, input);
		if (error != 0) {
			return error;
		}
	}

	/* Succeeded: the descriptors are arranged. */
	return 0;
}

/*
 * Starts gzip reading the pipe and writing the output.
 *
 * gzip makes data at the level in options->bits, or expands it.  Returns 0
 * and the child's pid, or -1 with errno set.
 */
static int
gzip_start(
	int input,
	int output,
	const struct options *options,
	const int *pipe_fds,
	pid_t *child)
{
	posix_spawn_file_actions_t actions;
	char *arguments[5];
	char level[4];
	int error;

	/* Names the arguments gzip is run with. */
	arguments[0] = "gzip";
	if (options->decompress) {
		arguments[1] = "-d";
		arguments[2] = "-c";
		arguments[3] = NULL;
	} else {
		snprintf(level, sizeof(level), "-%u", options->bits);
		arguments[1] = "-c";
		arguments[2] = "-n";
		arguments[3] = level;
		arguments[4] = NULL;
	}

	/* Starts the list of what gzip does with its descriptors. */
	error = posix_spawn_file_actions_init(&actions);
	if (error != 0) {
		errno = error;
		return -1;
	}

	/* Fills the list. */
	error = gzip_actions(&actions, pipe_fds, input, output);
	if (error != 0) {
		posix_spawn_file_actions_destroy(&actions);
		errno = error;
		return -1;
	}

	/* Starts gzip. */
	error = posix_spawn(child, COMPRESS_GZIP_PATH, &actions, NULL, arguments, environ);
	posix_spawn_file_actions_destroy(&actions);
	if (error != 0) {
		errno = error;
		return -1;
	}

	/* Succeeded: gzip is running. */
	return 0;
}

/*
 * Runs the gzip program over the input, writing its result to the output.
 *
 * The prefix, bytes already taken from the input, goes to gzip before the rest.
 * Returns 0, or -1 with errno set (EIO when gzip itself failed).
 */
static int
filter_gzip(
	int input,
	int output,
	const struct options *options,
	const unsigned char *prefix,
	size_t prefix_length)
{
	struct sigaction ignore;
	struct sigaction previous;
	int pipe_fds[2];
	pid_t child;
	int wait_status;
	int error;
	int feed_error;
	int feed_errno;
	int good;

	/* Makes the pipe that carries the data to gzip. */
	error = pipe(pipe_fds);
	if (error != 0) {
		return -1;
	}

	/* Starts gzip reading the pipe. */
	error = gzip_start(input, output, options, pipe_fds, &child);
	close(pipe_fds[0]);
	if (error != 0) {
		close(pipe_fds[1]);
		return -1;
	}

	/* A gzip that ends early must not kill this program with SIGPIPE. */
	memset(&ignore, 0, sizeof(ignore));
	ignore.sa_handler = SIG_IGN;
	sigemptyset(&ignore.sa_mask);
	sigaction(SIGPIPE, &ignore, &previous);

	/* Feeds gzip the prefix and then the rest of the input. */
	feed_error = feed_stream(pipe_fds[1], prefix, prefix_length, input);
	feed_errno = errno;

	/* Ends gzip's input so that it can finish. */
	close(pipe_fds[1]);
	sigaction(SIGPIPE, &previous, NULL);

	/* Waits for gzip. */
	error = wait_for_child(child, &wait_status);
	if (error != 0) {
		errno = EIO;
		return -1;
	}

	/* A gzip that did not end with status 0 failed. */
	good = child_succeeded(wait_status, 0);
	if (!good) {
		errno = EIO;
		return -1;
	}

	/* A broken pipe with gzip ending well means it stopped reading on purpose. */
	if (feed_error != 0 && feed_errno != EPIPE) {
		errno = feed_errno;
		return -1;
	}

	/* Succeeded: gzip wrote its result. */
	return 0;
}

/*
 * Expands Lempel-Ziv-Welch data whose first bytes were already read.
 *
 * lzw_decompress reads a descriptor from its start, so a seekable input is
 * rewound over the prefix.  Any other input is passed through a pipe that a
 * child fills with the prefix and the rest.  Returns 0, or -1 with errno set.
 */
static int
filter_lzw_decompress(
	int input,
	int output,
	const unsigned char *prefix,
	size_t prefix_length)
{
	int pipe_fds[2];
	pid_t child;
	int wait_status;
	int result;
	int error;
	int saved_errno;
	int good;
	off_t position;

	/* Rewinds an input that can seek, which needs no helper. */
	position = lseek(input, -(off_t)prefix_length, SEEK_CUR);
	if (position != (off_t)-1) {
		result = lzw_decompress(input, output);
		return result;
	}

	/* Makes the pipe the expander reads from. */
	error = pipe(pipe_fds);
	if (error != 0) {
		return -1;
	}

	/* Starts the child that feeds the pipe. */
	child = fork();
	if (child < 0) {
		close(pipe_fds[0]);
		close(pipe_fds[1]);
		return -1;
	}

	/* The child passes the prefix and the rest of the input on, then ends. */
	if (child == 0) {
		close(pipe_fds[0]);
		error = feed_stream(pipe_fds[1], prefix, prefix_length, input);
		close(pipe_fds[1]);
		if (error != 0) {
			_exit(1);
		}

		/* The whole input was passed on. */
		_exit(0);
	}

	/* The parent expands what comes through the pipe. */
	close(pipe_fds[1]);
	result = lzw_decompress(pipe_fds[0], output);
	saved_errno = errno;
	close(pipe_fds[0]);

	/* Waits for the child. */
	error = wait_for_child(child, &wait_status);

	/* An expansion that failed reports its own error. */
	if (result != 0) {
		errno = saved_errno;
		return -1;
	}

	/* A feeder that failed to read the input leaves the data short. */
	good = 0;
	if (error == 0) {
		good = child_succeeded(wait_status, 1);
	}

	/* Reports a feeder that did not end well. */
	if (!good) {
		errno = EIO;
		return -1;
	}

	/* Succeeded: the data was expanded. */
	return 0;
}

/*
 * Runs the filter the options and the prefix call for.
 *
 * Compression takes no prefix.  Expansion takes the first two bytes of the
 * input, already read, and picks the filter from them.  Returns 0, or -1 with
 * errno set.
 */
static int
filter_run(
	int input,
	int output,
	const struct options *options,
	const unsigned char *prefix,
	size_t prefix_length)
{
	int format;
	int result;

	/* Compresses with the method asked for. */
	if (!options->decompress) {
		if (options->algorithm == COMPRESS_ALGORITHM_LZW) {
			result = lzw_compress(input, output, options->bits, 1);
			return result;
		}

		/* The other methods are gzip's. */
		result = filter_gzip(input, output, options, NULL, 0);
		return result;
	}

	/* Expands with the filter the data's own format names. */
	format = format_of(prefix, prefix_length);
	if (format == COMPRESS_FORMAT_LZW) {
		result = filter_lzw_decompress(input, output, prefix, prefix_length);
		return result;
	}

	/* gzip data is expanded by gzip. */
	if (format == COMPRESS_FORMAT_GZIP) {
		result = filter_gzip(input, output, options, prefix, prefix_length);
		return result;
	}

	/* The caller checks the format first, so this is only a safeguard. */
	errno = EINVAL;
	return -1;
}

/*
 * Transforms one descriptor into another.
 *
 * Returns 0, COMPRESS_NOT_COMPRESSED when an expansion found data in no
 * compressed format, or -1 with errno set.
 */
static int
transform_stream(
	int input,
	int output,
	const struct options *options)
{
	unsigned char prefix[COMPRESS_MAGIC_LENGTH];
	size_t prefix_length;
	int result;
	int format;

	/* Compression needs no look at the data. */
	if (!options->decompress) {
		result = filter_run(input, output, options, NULL, 0);
		return result;
	}

	/* Reads the first bytes, which tell what the data is. */
	prefix_length = 0;
	result = read_prefix(input, prefix, &prefix_length);
	if (result != 0) {
		return -1;
	}

	/* Refuses data that is in neither compressed format. */
	format = format_of(prefix, prefix_length);
	if (format == COMPRESS_FORMAT_UNKNOWN) {
		return COMPRESS_NOT_COMPRESSED;
	}

	/* Expands it. */
	result = filter_run(input, output, options, prefix, prefix_length);

	/* Reports how the expansion ended. */
	return result;
}

/* Writes the message for a failed stream transform. */
static void
report_stream_failure(
	int result,
	const char *name)
{
	/* Data that is not compressed is not an errno. */
	if (result == COMPRESS_NOT_COMPRESSED) {
		report_not_compressed(name);
		return;
	}

	/* Anything else left its reason in errno. */
	error_path(name);
}

/* Tells whether a name ends in a suffix. */
static int
has_suffix(
	const char *name,
	const char *suffix)
{
	size_t name_length;
	size_t suffix_length;
	int different;

	/* A name shorter than the suffix cannot end in it. */
	name_length = strlen(name);
	suffix_length = strlen(suffix);
	if (name_length < suffix_length) {
		return 0;
	}

	/* Compares the tail of the name with the suffix. */
	different = strcmp(name + name_length - suffix_length, suffix);
	if (different != 0) {
		return 0;
	}

	/* The name ends in the suffix. */
	return 1;
}

/* Returns a new string of a name followed by a suffix, or NULL with errno set. */
static char *
join_suffix(
	const char *name,
	const char *suffix)
{
	size_t name_length;
	size_t suffix_length;
	char *joined;

	/* Refuses a length that cannot be allocated. */
	name_length = strlen(name);
	suffix_length = strlen(suffix);
	if (name_length > SIZE_MAX - suffix_length - 1) {
		errno = ENAMETOOLONG;
		return NULL;
	}

	/* Allocates the result. */
	joined = malloc(name_length + suffix_length + 1);
	if (joined == NULL) {
		return NULL;
	}

	/* Joins the two parts. */
	memcpy(joined, name, name_length);
	memcpy(joined + name_length, suffix, suffix_length + 1);

	/* The joined name. */
	return joined;
}

/* Returns a new copy of a name, or NULL with errno set. */
static char *
duplicate_name(
	const char *name)
{
	char *copy;

	/* Joins nothing to the name, which copies it. */
	copy = join_suffix(name, "");

	/* The copy. */
	return copy;
}

/*
 * Checks that the last component of a path fits a file name.
 *
 * Returns 0, or -1 with errno set to ENAMETOOLONG.
 */
static int
check_component(
	const char *path)
{
	const char *component;
	size_t length;

	/* Measures the part after the last slash. */
	component = base_name(path);
	length = strlen(component);
	if (length > NAME_MAX) {
		errno = ENAMETOOLONG;
		return -1;
	}

	/* Succeeded: the name fits. */
	return 0;
}

/*
 * Makes the names for a compression: the operand is read, and the operand
 * with .Z (lzw) or .gz (the gzip methods) added is written.
 *
 * Returns 0 and two allocated names, or -1 with errno set.
 */
static int
compression_names(
	const char *operand,
	const struct options *options,
	char **input_path,
	char **output_path)
{
	const char *suffix;
	char *input_name;
	char *output_name;
	int error;

	/* Picks the suffix of the method. */
	suffix = ".gz";
	if (options->algorithm == COMPRESS_ALGORITHM_LZW) {
		suffix = ".Z";
	}

	/* Copies the operand as the input name. */
	input_name = duplicate_name(operand);
	if (input_name == NULL) {
		return -1;
	}

	/* Adds the suffix for the output name. */
	output_name = join_suffix(operand, suffix);
	if (output_name == NULL) {
		free(input_name);
		return -1;
	}

	/* The name made must still fit a file name. */
	error = check_component(output_name);
	if (error != 0) {
		free(input_name);
		free(output_name);
		return -1;
	}

	/* Hands the names over. */
	*input_path = input_name;
	*output_path = output_name;

	/* Succeeded: both names are made. */
	return 0;
}

/*
 * Finds the file an operand without a suffix stands for.
 *
 * It is the operand with .Z added, or else with .gz added; when neither
 * exists the .Z name is returned, so that the error names the file the
 * standard speaks of.  Returns a new string, or NULL with errno set.
 */
static char *
find_compressed_input(
	const char *operand)
{
	char *lzw_name;
	char *gzip_name;
	int found;

	/* Tries the .Z name first. */
	lzw_name = join_suffix(operand, ".Z");
	if (lzw_name == NULL) {
		return NULL;
	}

	/* Looks for the .Z file. */
	found = access(lzw_name, F_OK);
	if (found == 0) {
		return lzw_name;
	}

	/* Tries the .gz name next. */
	gzip_name = join_suffix(operand, ".gz");
	if (gzip_name == NULL) {
		free(lzw_name);
		return NULL;
	}

	/* Looks for the .gz file. */
	found = access(gzip_name, F_OK);
	if (found == 0) {
		free(lzw_name);
		return gzip_name;
	}

	/* Neither exists. */
	free(gzip_name);

	/* The .Z name is the one the error should name. */
	return lzw_name;
}

/*
 * Makes the names for an expansion.
 *
 * An operand with .Z or .gz is the input and the output lacks the suffix.
 * An operand with neither names the output, and the input is found by
 * find_compressed_input.  Returns 0 and two allocated names, or -1 with errno
 * set.
 */
static int
expansion_names(
	const char *operand,
	char **input_path,
	char **output_path)
{
	const char *suffix;
	char *input_name;
	char *output_name;
	size_t length;
	int ends_in_z;
	int ends_in_gz;

	/* Looks for a suffix the operand ends in. */
	suffix = NULL;
	ends_in_z = has_suffix(operand, ".Z");
	ends_in_gz = has_suffix(operand, ".gz");
	if (ends_in_z) {
		suffix = ".Z";
	} else if (ends_in_gz) {
		suffix = ".gz";
	}

	/* An operand with no suffix names the output. */
	if (suffix == NULL) {
		output_name = duplicate_name(operand);
		if (output_name == NULL) {
			return -1;
		}

		/* Finds the compressed file the operand stands for. */
		input_name = find_compressed_input(operand);
		if (input_name == NULL) {
			free(output_name);
			return -1;
		}

		/* Hands the names over. */
		*input_path = input_name;
		*output_path = output_name;
		return 0;
	}

	/* Nothing is left to name the output after the suffix is gone. */
	length = strlen(operand) - strlen(suffix);
	if (length == 0 || operand[length - 1] == '/') {
		errno = EINVAL;
		return -1;
	}

	/* Copies the operand as the input name. */
	input_name = duplicate_name(operand);
	if (input_name == NULL) {
		return -1;
	}

	/* Makes the output name by cutting the suffix off. */
	output_name = malloc(length + 1);
	if (output_name == NULL) {
		free(input_name);
		return -1;
	}

	/* Copies the operand without its suffix. */
	memcpy(output_name, operand, length);
	output_name[length] = '\0';

	/* Hands the names over. */
	*input_path = input_name;
	*output_path = output_name;

	/* Succeeded: both names are made. */
	return 0;
}

/*
 * Works out which file is read and which is written for an operand.
 *
 * With -c nothing is written to a file, so no output name is made and the
 * operand is read as it is.  Returns 0 and the allocated names (output_path
 * NULL for -c), or -1 with errno set.
 */
static int
resolve_names(
	const char *operand,
	const struct options *options,
	char **input_path,
	char **output_path)
{
	int result;

	/* Starts with no names. */
	*input_path = NULL;
	*output_path = NULL;

	/* Writing to standard output reads the operand as it is. */
	if (options->standard_output) {
		*input_path = duplicate_name(operand);
		if (*input_path == NULL) {
			return -1;
		}

		/* Succeeded: only an input name is needed. */
		return 0;
	}

	/* Compression adds the suffix of its method. */
	if (!options->decompress) {
		result = compression_names(operand, options, input_path, output_path);
		return result;
	}

	/* Expansion takes the suffix off, or finds the file that lacks one in the operand. */
	result = expansion_names(operand, input_path, output_path);

	/* Reports how the names came out. */
	return result;
}

/*
 * Asks the user whether an existing file may be overwritten.
 *
 * Only a terminal on standard input is asked; the question goes to standard
 * error and the answer is matched against the locale's affirmative
 * expression.  Returns 1 for yes, 0 for no, and -1 (errno EEXIST) when nobody
 * can be asked.
 */
static int
confirm_overwrite(
	const char *name)
{
	regex_t pattern;
	char answer[128];
	char *line;
	char *expression;
	int terminal;
	int error;

	/* Nobody can answer when standard input is not a terminal. */
	terminal = isatty(STDIN_FILENO);
	if (!terminal) {
		errno = EEXIST;
		return -1;
	}

	/* Puts the question. */
	fprintf(stderr, "%s already exists; overwrite? ", name);
	fflush(stderr);

	/* Reads the answer; an end of input is a no. */
	line = fgets(answer, sizeof(answer), stdin);
	if (line == NULL) {
		return 0;
	}

	/* Compiles the locale's expression for an affirmative answer. */
	expression = nl_langinfo(YESEXPR);
	error = regcomp(&pattern, expression, REG_EXTENDED | REG_NOSUB);
	if (error != 0) {
		return 0;
	}

	/* Matches the answer against it. */
	error = regexec(&pattern, answer, 0, NULL, 0);
	regfree(&pattern);
	if (error != 0) {
		return 0;
	}

	/* The answer was affirmative. */
	return 1;
}

/*
 * Gives the finished output the input's owner, mode and times.
 *
 * Changing the owner needs privilege; without it the owner stays the user
 * running the command, and that is no failure.  Returns 0, or -1 with errno
 * set.
 */
static int
finish_output(
	int output,
	const struct stat *input_stat)
{
	struct timespec times[2];
	int error;
	int owner_error;

	/* Hands the output to the input's owner when this user may. */
	owner_error = fchown(output, input_stat->st_uid, input_stat->st_gid);
	if (owner_error != 0) {
		/* The refusal is expected without privilege and is not reported. */
		errno = 0;
	}

	/* Gives it the input's permissions, after the owner so that they survive. */
	error = fchmod(output, input_stat->st_mode & 07777);
	if (error != 0) {
		return -1;
	}

	/* Gives it the input's access and modification times. */
	times[0] = input_stat->st_atim;
	times[1] = input_stat->st_mtim;
	error = futimens(output, times);
	if (error != 0) {
		return -1;
	}

	/* Succeeded: the output looks like the input. */
	return 0;
}

/* Writes the verbose line for a file that was replaced. */
static void
report_replaced(
	const char *input_path,
	const char *output_path,
	const struct stat *input_stat,
	const struct stat *output_stat,
	const struct options *options)
{
	uint64_t input_size;
	uint64_t output_size;
	uint64_t difference;
	unsigned long hundredths;
	const char *sign;

	/* An expansion has no ratio to report. */
	if (options->decompress) {
		fprintf(stderr, "%s: -- replaced with %s\n", input_path, output_path);
		return;
	}

	/* Measures how much smaller, or larger, the output is, to hundredths of a percent. */
	input_size = (uint64_t)input_stat->st_size;
	output_size = (uint64_t)output_stat->st_size;
	sign = "";
	hundredths = 0;
	if (input_size > 0) {
		if (output_size <= input_size) {
			difference = input_size - output_size;
		} else {
			difference = output_size - input_size;
			sign = "-";
		}

		/* Scales the difference to hundredths of the input's size. */
		hundredths = (unsigned long)(difference * 10000 / input_size);
	}

	/* Reports the replacement and the saving. */
	fprintf(stderr, "%s: -- replaced with %s Compression: %s%lu.%02lu%%\n",
		input_path, output_path, sign, hundredths / 100, hundredths % 100);
}

/*
 * Writes the transformed data into the temporary output and finishes it.
 *
 * Transforms the input, makes sure the data reached the file, and gives the
 * output the input's owner, mode and times.  Errors are reported here.
 * Returns 0, 1 for an error, or 2 when compression would not have made the
 * file smaller and the file is to be left alone.
 */
static int
fill_output(
	int input,
	int output,
	const struct stat *input_stat,
	const char *input_path,
	const struct options *options,
	struct stat *output_stat)
{
	int result;
	int error;

	/* Transforms the input into the output. */
	result = transform_stream(input, output, options);
	if (result == COMPRESS_NOT_COMPRESSED) {
		report_not_compressed(input_path);
		return 1;
	}

	/* Reports any other failure of the transform. */
	if (result != 0) {
		error_path(input_path);
		return 1;
	}

	/* Makes sure the data reached the file before the input goes. */
	error = fsync(output);
	if (error != 0) {
		error_path(input_path);
		return 1;
	}

	/* Measures the output. */
	error = fstat(output, output_stat);
	if (error != 0) {
		error_path(input_path);
		return 1;
	}

	/* A compression that does not make the file smaller is not kept, unless forced. */
	if (!options->decompress && !options->force &&
	    output_stat->st_size >= input_stat->st_size) {
		if (options->verbose) {
			fprintf(stderr, "%s: %s unchanged; no space saved\n",
				program, input_path);
		}

		/* Leaves the file alone and tells the caller. */
		return 2;
	}

	/* Gives the output the owner, mode and times of the input. */
	error = finish_output(output, input_stat);
	if (error != 0) {
		error_path(input_path);
		return 1;
	}

	/* Succeeded: the output is complete. */
	return 0;
}

/*
 * Removes the input once its replacement is in place.
 *
 * If the input cannot be removed the output goes too, so that the pair is
 * not left half done, unless -f asks to keep it; then only a warning is
 * given.  Returns 0, or 1 when the input stayed and the output went.
 */
static int
remove_input(
	const char *input_path,
	const char *output_path,
	const struct options *options)
{
	int removed;
	int saved_errno;

	/* Removes the input. */
	removed = unlink(input_path);
	if (removed == 0) {
		return 0;
	}

	/* Keeps the reason, which the cleanup below may overwrite. */
	saved_errno = errno;

	/* Forced, the output stays and only a warning is given. */
	if (options->force) {
		fprintf(stderr, "%s: %s: %s\n", program, input_path, strerror(saved_errno));
		return 0;
	}

	/* Otherwise the output goes. */
	unlink(output_path);

	/* Reports why the input stayed. */
	errno = saved_errno;
	error_path(input_path);
	return 1;
}

/* Removes a temporary output file that is not going to be used, and frees its name. */
static void
discard_temporary(
	char *temporary)
{
	/* Removes the file. */
	unlink(temporary);

	/* Frees its name. */
	free(temporary);
}

/*
 * Makes the output file from the input and removes the input.
 *
 * The result is written to a temporary file next to the output and renamed
 * into place, so a failure leaves no partial output.  Returns 0, 1 for an
 * error, or 2 when compression would not have made the file smaller and the
 * file was left alone.
 */
static int
replace_file(
	int input,
	const struct stat *input_stat,
	const char *input_path,
	const char *output_path,
	const struct options *options)
{
	struct stat output_stat;
	char *temporary;
	size_t length;
	int output;
	int status;
	int error;

	/* Names a temporary file in the directory of the output. */
	length = strlen(output_path);
	if (length > SIZE_MAX - 16) {
		errno = ENAMETOOLONG;
		error_path(input_path);
		return 1;
	}

	/* Allocates the name. */
	temporary = malloc(length + 16);
	if (temporary == NULL) {
		error_path(input_path);
		return 1;
	}

	/* Writes the name; mkstemp fills in the X's. */
	snprintf(temporary, length + 16, "%s.tmp.XXXXXX", output_path);

	/* Creates the temporary file. */
	output = mkstemp(temporary);
	if (output < 0) {
		error_path(input_path);
		free(temporary);
		return 1;
	}

	/* Fills it, which also checks that the result is worth keeping. */
	status = fill_output(input, output, input_stat, input_path, options, &output_stat);
	if (status != 0) {
		close(output);
		discard_temporary(temporary);
		return status;
	}

	/* Closes the output, which can report a failed write. */
	error = close(output);
	if (error != 0) {
		error_path(input_path);
		discard_temporary(temporary);
		return 1;
	}

	/* Moves the output into place. */
	error = rename(temporary, output_path);
	if (error != 0) {
		error_path(input_path);
		discard_temporary(temporary);
		return 1;
	}

	/* The temporary name now belongs to the output, which stays. */
	free(temporary);

	/* Removes the input now that its replacement exists. */
	status = remove_input(input_path, output_path, options);
	if (status != 0) {
		return status;
	}

	/* Reports the replacement when asked. */
	if (options->verbose) {
		report_replaced(input_path, output_path, input_stat, &output_stat, options);
	}

	/* Succeeded: the output replaces the input. */
	return 0;
}

/*
 * Opens a file for reading and checks that it is a regular file.
 *
 * Returns the descriptor and its status, or -1 after reporting the error.
 */
static int
open_regular(
	const char *path,
	struct stat *input_stat)
{
	int input;
	int error;
	int regular;

	/* Opens the file. */
	input = open(path, O_RDONLY);
	if (input < 0) {
		error_path(path);
		return -1;
	}

	/* Reads its status. */
	error = fstat(input, input_stat);
	if (error != 0) {
		error_path(path);
		close(input);
		return -1;
	}

	/* Only a regular file is compressed or expanded. */
	regular = S_ISREG(input_stat->st_mode);
	if (!regular) {
		errno = EINVAL;
		error_path(path);
		close(input);
		return -1;
	}

	/* Succeeded: the file is open. */
	return input;
}

/*
 * Handles one opened input: to standard output, or into its output file.
 *
 * Returns 0, 1 for an error, or 2 when compression was not worth keeping.
 */
static int
handle_input(
	int input,
	const struct stat *input_stat,
	const char *input_path,
	const char *output_path,
	const struct options *options)
{
	int status;
	int result;
	int answer;
	int exists;

	/* Writing to standard output keeps the file and asks nothing. */
	if (options->standard_output) {
		result = transform_stream(input, STDOUT_FILENO, options);
		if (result != 0) {
			report_stream_failure(result, input_path);
			return 1;
		}

		/* Succeeded: the data went to standard output. */
		return 0;
	}

	/* An existing output is replaced only when forced or when the user agrees. */
	exists = access(output_path, F_OK);
	if (exists == 0 && !options->force) {
		answer = confirm_overwrite(output_path);
		if (answer < 0) {
			error_path(output_path);
			return 1;
		}

		/* A no skips this file without calling it an error. */
		if (answer == 0) {
			return 0;
		}
	}

	/* Replaces the input with the output. */
	status = replace_file(input, input_stat, input_path, output_path, options);

	/* Reports how the file fared. */
	return status;
}

/*
 * Handles one file operand.
 *
 * Returns 0, 1 for an error, or 2 when compression was not worth keeping.
 */
static int
transform_file(
	const char *operand,
	const struct options *options)
{
	struct stat input_stat;
	char *input_path;
	char *output_path;
	int input;
	int status;
	int result;

	/* Works out the input and output names from the operand. */
	result = resolve_names(operand, options, &input_path, &output_path);
	if (result != 0) {
		error_path(operand);
		return 1;
	}

	/* Opens the input and does what the options ask with it. */
	status = 1;
	input = open_regular(input_path, &input_stat);
	if (input >= 0) {
		status = handle_input(input, &input_stat, input_path, output_path, options);
		close(input);
	}

	/* Frees the names. */
	free(input_path);
	free(output_path);

	/* Reports how the file fared. */
	return status;
}
