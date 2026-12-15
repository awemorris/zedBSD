/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The gzip, gunzip and zcat programs.
 *
 * gzip compresses files into the gzip format (RFC 1952): a header, a raw
 * deflate stream (RFC 1951) and a trailer that holds the CRC-32 and the
 * length of the data.  gunzip, which is gzip -d, expands such files again
 * member after member and checks each member's trailer; zcat is gunzip -c.
 * The deflate streams are made and read by libz-compat.  Data made by
 * compress (the .Z format) is expanded as well, with compress's own LZW
 * decoder.
 *
 * Expansion and compression are both streaming: the input is read through
 * one buffer of fixed size and the result is written as it comes out, so
 * the memory used does not depend on the size of the file.
 */

#include "userland/base/common/lzw.h"

#include <compat/zlib/zlib.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The exit statuses: success, an error, and a warning with no error. */
#define GZIP_SUCCESS	0
#define GZIP_FAILURE	1
#define GZIP_WARNING	2

/* The two bytes every gzip member starts with, and the one compression method, deflate. */
#define GZIP_MAGIC0	0x1fU
#define GZIP_MAGIC1	0x8bU
#define GZIP_DEFLATE	8U

/* The second byte of the compress (.Z) format, after the same first byte. */
#define GZIP_LZW_MAGIC1	0x9dU

/* The fixed part of a member's header, and the trailer's length. */
#define GZIP_HEADER_LENGTH	10U
#define GZIP_TRAILER_LENGTH	8U

/* The header's flags: a header CRC, extra fields, the file name, a comment. */
#define GZIP_FLAG_HEADER_CRC	0x02U
#define GZIP_FLAG_EXTRA		0x04U
#define GZIP_FLAG_NAME		0x08U
#define GZIP_FLAG_COMMENT	0x10U
#define GZIP_FLAG_RESERVED	0xe0U

/* The extra flags a compressor writes for its slowest and its fastest level. */
#define GZIP_XFL_SLOWEST	2U
#define GZIP_XFL_FASTEST	4U

/* The operating system field: Unix. */
#define GZIP_OS_UNIX	3U

/* How much is read or written at a time. */
#define GZIP_CHUNK	65536U

/* What reader_byte reports at the end of the input and when reading failed (a byte is 0 to 255). */
#define GZIP_READ_END	(-1)
#define GZIP_READ_ERROR	(-2)

/* What one run is asked to do: compress, expand, or only test. */
enum gzip_mode {
	GZIP_MODE_COMPRESS,
	GZIP_MODE_DECOMPRESS,
	GZIP_MODE_TEST
};

/*
 * The options of one run.
 *
 * They are set from the command line once, before the first operand, and
 * read by every operand after it.
 */
struct gzip_options {
	enum gzip_mode mode;
	int level;
	int standard_output;
	int keep;
	int force;
	int quiet;
	int verbose;
	int store_name;
	const char *suffix;
};

/*
 * One file named on the command line, or standard input.
 *
 * It holds the descriptor the data is read from, the name shown in
 * messages, and the input's own status, which the output inherits.
 */
struct gzip_input {
	int descriptor;
	const char *name;
	int regular;
	struct stat status;
};

/*
 * One output file under construction.
 *
 * The data goes to a temporary file in the directory of the output, which
 * is renamed to the output's name only once all of it was written, so a
 * failure never leaves a partial file under the real name.
 */
struct gzip_output {
	int descriptor;
	char *name;
	char *temporary;
};

/*
 * The input of an expansion, read through one buffer of fixed size.
 *
 * Whatever the size of the input, only this buffer is held: the
 * decompressor is given what the buffer holds, the header and the trailer
 * of a member are read from it, and what is left in it after a member is
 * the start of the next one.  It lives for one input.
 */
struct gzip_reader {
	int descriptor;
	unsigned char *buffer;
	size_t position;
	size_t length;
	int end;
	uint64_t total;
};

/*
 * A long option the program accepts, and the short option it stands for.
 */
struct gzip_long_option {
	const char *long_name;
	const char *short_name;
};

/*
 * The long options of GNU gzip that scripts use most, each turned into
 * its short form before the command line is read.
 */
static const struct gzip_long_option gzip_long_options[] = {
	{ "--stdout", "-c" },
	{ "--to-stdout", "-c" },
	{ "--decompress", "-d" },
	{ "--uncompress", "-d" },
	{ "--force", "-f" },
	{ "--help", "-h" },
	{ "--keep", "-k" },
	{ "--no-name", "-n" },
	{ "--name", "-N" },
	{ "--quiet", "-q" },
	{ "--test", "-t" },
	{ "--verbose", "-v" },
	{ "--fast", "-1" },
	{ "--best", "-9" },
	{ NULL, NULL }
};

/*
 * The name the program was run by, for its messages.
 *
 * It is set once at the start of main and never changes.
 */
static const char *program;

/*
 * The exit status so far: success, a warning, or a failure.
 *
 * It only ever gets worse; a warning never replaces a failure.
 */
static int exit_status;

static char **translate_long_options(int argc, char **argv);
static void usage(void);
static void note_status(int status);
static void report_error(const char *name, const char *message);
static void report_system_error(const char *name);
static void report_warning(const struct gzip_options *options, const char *name, const char *message);
static int process_operand(const struct gzip_options *options, const char *operand);
static int process_standard_input(const struct gzip_options *options);
static int process_file(const struct gzip_options *options, const char *path);
static int compress_input(const struct gzip_options *options, struct gzip_input *input, int output_descriptor, const char *stored_name, uint64_t *compressed_size, uint64_t *original_size);
static int decompress_input(const struct gzip_options *options, struct gzip_input *input, int output_descriptor, uint64_t *expanded_size, uint64_t *compressed_size);
static int reader_open(struct gzip_reader *reader, int descriptor);
static void reader_close(struct gzip_reader *reader);
static ssize_t reader_fill(struct gzip_reader *reader);
static int reader_byte(struct gzip_reader *reader);
static ssize_t reader_ensure(struct gzip_reader *reader, size_t count);
static int header_byte(const char *name, struct gzip_reader *reader, uLong *checksum, unsigned *value);
static int read_member_header(const char *name, struct gzip_reader *reader);
static int inflate_member(const char *name, struct gzip_reader *reader, int output_descriptor, uint32_t *checksum, uint64_t *expanded_size);
static int check_member_trailer(const char *name, struct gzip_reader *reader, uint32_t checksum, uint64_t expanded_size);
static int copy_through(const char *name, struct gzip_reader *reader, int output_descriptor);
static int check_remainder(struct gzip_reader *reader, int *zeros);
static int expand_lzw(const char *name, struct gzip_reader *reader, int output_descriptor);
static int only_zero_bytes(const unsigned char *data, size_t length);
static int write_whole(int descriptor, const unsigned char *data, size_t length);
static void put_little_endian32(unsigned char *buffer, uint32_t value);
static uint32_t get_little_endian32(const unsigned char *buffer);
static const char *base_name(const char *path);
static char *compressed_name(const struct gzip_options *options, const char *path);
static char *expanded_name(const struct gzip_options *options, const char *path);
static int suffix_matches(const char *path, size_t length, const char *suffix);
static int open_output(const struct gzip_options *options, const char *name, struct gzip_output *output);
static int finish_output(struct gzip_output *output, const struct gzip_input *input);
static void abandon_output(struct gzip_output *output);
static void report_ratio(const char *name, uint64_t compressed_size, uint64_t original_size, const char *action, const char *result_name);

/*
 * Runs the gzip, gunzip or zcat command.
 */
int
main(
	int argc,
	char **argv)
{
	struct gzip_options options;
	char **arguments;
	int is_gunzip;
	int is_zcat;
	int option;
	int index;

	/* Names the program in its messages, and starts with nothing wrong. */
	program = base_name(argv[0]);
	exit_status = GZIP_SUCCESS;

	/* Starts from gzip's defaults: compress at level 6, files replaced. */
	memset(&options, 0, sizeof(options));
	options.mode = GZIP_MODE_COMPRESS;
	options.level = 6;
	options.store_name = 1;
	options.suffix = ".gz";

	/* gunzip expands, and zcat expands to standard output. */
	is_gunzip = strcmp(program, "gunzip") == 0;
	is_zcat = strcmp(program, "zcat") == 0;
	if (is_gunzip) {
		options.mode = GZIP_MODE_DECOMPRESS;
	} else if (is_zcat) {
		options.mode = GZIP_MODE_DECOMPRESS;
		options.standard_output = 1;
	}

	/* Turns the long options into the short ones getopt reads. */
	arguments = translate_long_options(argc, argv);
	if (arguments == NULL)
		return GZIP_FAILURE;

	/* Reads each option of the command line. */
	for (;;) {
		option = getopt(argc, arguments, "123456789cdfhknNqS:tvV");
		if (option == -1)
			break;

		/* Applies the option. */
		switch (option) {
		case '1':
		case '2':
		case '3':
		case '4':
		case '5':
		case '6':
		case '7':
		case '8':
		case '9':
			options.level = option - '0';
			break;
		case 'c':
			options.standard_output = 1;
			break;
		case 'd':
			options.mode = GZIP_MODE_DECOMPRESS;
			break;
		case 'f':
			options.force = 1;
			break;
		case 'k':
			options.keep = 1;
			break;
		case 'n':
			options.store_name = 0;
			break;
		case 'N':
			options.store_name = 1;
			break;
		case 'q':
			options.quiet = 1;
			options.verbose = 0;
			break;
		case 'S':
			options.suffix = optarg;
			break;
		case 't':
			options.mode = GZIP_MODE_TEST;
			break;
		case 'v':
			options.verbose = 1;
			options.quiet = 0;
			break;
		case 'h':
			usage();
			return GZIP_SUCCESS;
		case 'V':
			printf("%s (zedBSD)\n", program);
			return GZIP_SUCCESS;
		default:
			usage();
			return GZIP_FAILURE;
		}
	}

	/* Refuses an empty suffix, which would name the output the input. */
	if (options.suffix[0] == '\0') {
		fprintf(stderr, "%s: the suffix must not be empty\n", program);
		return GZIP_FAILURE;
	}

	/* With no operand, standard input is the one operand. */
	if (optind == argc) {
		note_status(process_standard_input(&options));
		return exit_status;
	}

	/* Compresses, expands or tests each operand in turn. */
	for (index = optind; index < argc; index++)
		note_status(process_operand(&options, arguments[index]));

	/* Reports the worst of what happened to the operands. */
	return exit_status;
}

/*
 * Makes a copy of the command line with each long option replaced by its
 * short form; --suffix=S becomes -S with S attached.  Returns NULL, after
 * a message, for a long option the program does not know.
 */
static char **
translate_long_options(
	int argc,
	char **argv)
{
	char **arguments;
	const struct gzip_long_option *entry;
	const char *value;
	char *joined;
	size_t length;
	int end_of_options;
	int long_option;
	int suffix_option;
	int known;
	int index;

	/* Allocates the copy, with room for the closing null pointer. */
	arguments = calloc((size_t)argc + 1U, sizeof(*arguments));
	if (arguments == NULL) {
		report_system_error("arguments");
		return NULL;
	}

	/* Copies each argument, replacing the long options before a lone --. */
	arguments[0] = argv[0];
	for (index = 1; index < argc; index++) {
		arguments[index] = argv[index];

		/* Copies the rest of the line as it is from a lone -- on. */
		end_of_options = strcmp(argv[index], "--") == 0;
		if (end_of_options) {
			for (index++; index < argc; index++)
				arguments[index] = argv[index];
			break;
		}

		/* Leaves alone what is not a long option. */
		long_option = strncmp(argv[index], "--", 2U) == 0;
		if (!long_option)
			continue;

		/* Joins the value of --suffix to -S, the way getopt takes an attached value. */
		suffix_option = strncmp(argv[index], "--suffix=", 9U) == 0;
		if (suffix_option) {
			value = argv[index] + 9;
			length = strlen(value);
			joined = malloc(length + 3U);
			if (joined == NULL) {
				report_system_error("arguments");
				free(arguments);
				return NULL;
			}

			/* Writes -S and the value after it. */
			joined[0] = '-';
			joined[1] = 'S';
			memcpy(joined + 2, value, length + 1U);
			arguments[index] = joined;
			continue;
		}

		/* Looks the option up in the table of the long options. */
		for (entry = gzip_long_options; entry->long_name != NULL; entry++) {
			known = strcmp(entry->long_name, argv[index]) == 0;
			if (known)
				break;
		}

		/* Refuses an option that is not in the table. */
		if (entry->long_name == NULL) {
			fprintf(stderr, "%s: unknown option %s\n", program, argv[index]);
			usage();
			free(arguments);
			return NULL;
		}

		/* The short form takes the long one's place. */
		arguments[index] = (char *)entry->short_name;
	}

	/* Succeeded: the line getopt reads. */
	return arguments;
}

/* Writes how the command is used. */
static void
usage(
	void)
{
	fprintf(stderr, "usage: %s [-123456789cdfhknNqtvV] [-S suffix] [file ...]\n", program);
}

/* Records the outcome of one operand in the exit status, a failure over a warning. */
static void
note_status(
	int status)
{
	/* A failure is the worst outcome and is kept. */
	if (status == GZIP_FAILURE) {
		exit_status = GZIP_FAILURE;
		return;
	}

	/* A warning counts only while nothing has failed. */
	if (status == GZIP_WARNING && exit_status == GZIP_SUCCESS)
		exit_status = GZIP_WARNING;
}

/* Writes an error about a file. */
static void
report_error(
	const char *name,
	const char *message)
{
	fprintf(stderr, "%s: %s: %s\n", program, name, message);
}

/* Writes an error about a file from errno. */
static void
report_system_error(
	const char *name)
{
	report_error(name, strerror(errno));
}

/* Writes a warning about a file, unless -q asked for silence. */
static void
report_warning(
	const struct gzip_options *options,
	const char *name,
	const char *message)
{
	/* -q keeps warnings quiet. */
	if (options->quiet)
		return;

	/* The warning. */
	fprintf(stderr, "%s: %s: %s\n", program, name, message);
}

/* Processes one operand: - is standard input, anything else a file. */
static int
process_operand(
	const struct gzip_options *options,
	const char *operand)
{
	int standard_input;
	int status;

	/* A lone - names standard input. */
	standard_input = strcmp(operand, "-") == 0;
	if (standard_input) {
		status = process_standard_input(options);
		return status;
	}

	/* Any other operand names a file. */
	status = process_file(options, operand);
	return status;
}

/* Compresses, expands or tests standard input onto standard output. */
static int
process_standard_input(
	const struct gzip_options *options)
{
	struct gzip_input input;
	uint64_t first_size;
	uint64_t second_size;
	int input_terminal;
	int output_terminal;
	int status;
	int error;

	/* Describes standard input; its time is stored only when it is a file. */
	memset(&input, 0, sizeof(input));
	input.descriptor = STDIN_FILENO;
	input.name = "stdin";
	error = fstat(STDIN_FILENO, &input.status);
	if (error == 0 && S_ISREG(input.status.st_mode))
		input.regular = 1;

	/* Finds out whether a person is at either end. */
	input_terminal = isatty(STDIN_FILENO);
	output_terminal = isatty(STDOUT_FILENO);

	/* Refuses to read compressed data from a terminal, which a person types into. */
	if (options->mode != GZIP_MODE_COMPRESS && !options->force && input_terminal) {
		fprintf(stderr, "%s: compressed data not read from a terminal; use -f to force\n", program);
		return GZIP_FAILURE;
	}

	/* Refuses to write compressed data to a terminal, which cannot show it. */
	if (options->mode == GZIP_MODE_COMPRESS && !options->force && output_terminal) {
		fprintf(stderr, "%s: compressed data not written to a terminal; use -f to force\n", program);
		return GZIP_FAILURE;
	}

	/* Compresses standard input, with no name to store. */
	if (options->mode == GZIP_MODE_COMPRESS) {
		status = compress_input(options, &input, STDOUT_FILENO, NULL, &first_size, &second_size);
		if (status == GZIP_SUCCESS && options->verbose)
			report_ratio(input.name, first_size, second_size, NULL, NULL);
		return status;
	}

	/* Tests standard input, writing nothing. */
	if (options->mode == GZIP_MODE_TEST) {
		status = decompress_input(options, &input, -1, &first_size, &second_size);
		if (status == GZIP_SUCCESS && options->verbose)
			fprintf(stderr, "%s:\t OK\n", input.name);
		return status;
	}

	/* Expands standard input onto standard output. */
	status = decompress_input(options, &input, STDOUT_FILENO, &first_size, &second_size);
	if (status == GZIP_SUCCESS && options->verbose)
		report_ratio(input.name, second_size, first_size, NULL, NULL);
	return status;
}

/*
 * Compresses, expands or tests one file.  Without -c the result goes to a
 * file named after the input, which is removed (unless -k) once the
 * result is whole.
 */
static int
process_file(
	const struct gzip_options *options,
	const char *path)
{
	struct gzip_input input;
	struct gzip_output output;
	char *output_name;
	const char *stored_name;
	uint64_t first_size;
	uint64_t second_size;
	int output_descriptor;
	int compressed_already;
	int output_terminal;
	int status;
	int error;

	/* Describes the file; a symbolic link is not followed. */
	memset(&input, 0, sizeof(input));
	memset(&output, 0, sizeof(output));
	output.descriptor = -1;
	input.name = path;
	error = lstat(path, &input.status);
	if (error != 0) {
		report_system_error(path);
		return GZIP_FAILURE;
	}

	/* Leaves a directory alone: the program does not descend into one. */
	if (S_ISDIR(input.status.st_mode)) {
		report_warning(options, path, "is a directory -- ignored");
		return GZIP_WARNING;
	}

	/* Leaves a link or a device alone unless -f, or -c, which needs no file of the result. */
	if (!S_ISREG(input.status.st_mode) && !options->force && !options->standard_output && options->mode != GZIP_MODE_TEST) {
		report_warning(options, path, "is not a regular file -- ignored");
		return GZIP_WARNING;
	}

	/* Refuses to compress a file a second time, unless -f. */
	compressed_already = suffix_matches(path, strlen(path), options->suffix);
	if (options->mode == GZIP_MODE_COMPRESS && !options->standard_output && !options->force && compressed_already) {
		fprintf(stderr, "%s: %s already has %s suffix -- unchanged\n", program, path, options->suffix);
		return GZIP_WARNING;
	}

	/* Refuses to write compressed data to a terminal. */
	output_terminal = isatty(STDOUT_FILENO);
	if (options->mode == GZIP_MODE_COMPRESS && options->standard_output && !options->force && output_terminal) {
		fprintf(stderr, "%s: compressed data not written to a terminal; use -f to force\n", program);
		return GZIP_FAILURE;
	}

	/* Opens the file; with -f a link is followed. */
	input.descriptor = open(path, O_RDONLY);
	if (input.descriptor < 0) {
		report_system_error(path);
		return GZIP_FAILURE;
	}

	/* Takes the status of what was opened, which with -f is what a link names. */
	error = fstat(input.descriptor, &input.status);
	if (error != 0) {
		report_system_error(path);
		close(input.descriptor);
		return GZIP_FAILURE;
	}
	if (S_ISREG(input.status.st_mode))
		input.regular = 1;

	/* Chooses where the result goes: standard output, nowhere for -t, or a file of its own. */
	output_name = NULL;
	output_descriptor = -1;
	if (options->standard_output && options->mode != GZIP_MODE_TEST) {
		output_descriptor = STDOUT_FILENO;
	} else if (options->mode != GZIP_MODE_TEST) {
		/* Names the result after the input. */
		if (options->mode == GZIP_MODE_COMPRESS) {
			output_name = compressed_name(options, path);
		} else {
			output_name = expanded_name(options, path);
		}

		/* An input with no name for its result has been reported. */
		if (output_name == NULL) {
			close(input.descriptor);
			return GZIP_WARNING;
		}

		/* Creates the result's temporary file. */
		status = open_output(options, output_name, &output);
		free(output_name);
		if (status != GZIP_SUCCESS) {
			close(input.descriptor);
			return status;
		}
		output_descriptor = output.descriptor;
	}

	/* Does the work: the name stored is the input's own, without its directory. */
	stored_name = NULL;
	if (options->store_name)
		stored_name = base_name(path);
	if (options->mode == GZIP_MODE_COMPRESS) {
		status = compress_input(options, &input, output_descriptor, stored_name, &first_size, &second_size);
	} else {
		status = decompress_input(options, &input, output_descriptor, &first_size, &second_size);
	}
	close(input.descriptor);

	/* A failure leaves no result behind. */
	if (status == GZIP_FAILURE) {
		abandon_output(&output);
		return status;
	}

	/* Publishes the result under its own name. */
	if (output.descriptor >= 0) {
		error = finish_output(&output, &input);
		if (error != GZIP_SUCCESS) {
			abandon_output(&output);
			return GZIP_FAILURE;
		}
	}

	/* Removes the input once its result is whole, unless -k or -c. */
	if (output.name != NULL && !options->keep) {
		error = unlink(path);
		if (error != 0) {
			report_system_error(path);
			status = GZIP_FAILURE;
		}
	}

	/* Tells what was done, for -v: the share saved and the file the result went to. */
	if (options->verbose && options->mode == GZIP_MODE_TEST) {
		fprintf(stderr, "%s:\t OK\n", path);
	} else if (options->verbose && options->mode == GZIP_MODE_COMPRESS) {
		report_ratio(path, first_size, second_size, options->keep ? "created" : "replaced with", output.name);
	} else if (options->verbose) {
		report_ratio(path, second_size, first_size, options->keep ? "created" : "replaced with", output.name);
	}

	/* The result's name is no longer needed. */
	free(output.name);
	output.name = NULL;

	/* Reports the outcome: success, or the warning of trailing data. */
	return status;
}

/*
 * Compresses one input into one gzip member on a descriptor.  The input is
 * read and compressed piece by piece and the member is written as it comes
 * out, so the memory used does not depend on the size of the input.  Reports
 * the sizes of the member and of the data it holds.
 */
static int
compress_input(
	const struct gzip_options *options,
	struct gzip_input *input,
	int output_descriptor,
	const char *stored_name,
	uint64_t *compressed_size,
	uint64_t *original_size)
{
	unsigned char header[GZIP_HEADER_LENGTH];
	unsigned char trailer[GZIP_TRAILER_LENGTH];
	unsigned char *chunk;
	unsigned char *packed;
	z_stream stream;
	uLong checksum;
	uint64_t size;
	uint64_t written;
	uint32_t stamp;
	ssize_t count;
	size_t produced;
	int result;
	int error;

	/* Allocates the buffer the data passes through, and the one the compressed data comes out in. */
	chunk = malloc(GZIP_CHUNK);
	if (chunk == NULL) {
		report_system_error(input->name);
		return GZIP_FAILURE;
	}
	packed = malloc(GZIP_CHUNK);
	if (packed == NULL) {
		report_system_error(input->name);
		free(chunk);
		return GZIP_FAILURE;
	}

	/* Starts a raw deflate stream at the level asked for. */
	memset(&stream, 0, sizeof(stream));
	error = deflateInit2(&stream, options->level, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY);
	if (error != Z_OK) {
		report_error(input->name, "cannot start the compression");
		free(packed);
		free(chunk);
		return GZIP_FAILURE;
	}

	/*
	 * Writes the header: the magic, deflate, the flags, the time of the
	 * input when it is a file, the extra flags of the level, and Unix.
	 */
	header[0] = GZIP_MAGIC0;
	header[1] = GZIP_MAGIC1;
	header[2] = GZIP_DEFLATE;
	header[3] = 0;
	if (stored_name != NULL)
		header[3] = GZIP_FLAG_NAME;
	stamp = 0;
	if (options->store_name && input->regular && input->status.st_mtime > 0)
		stamp = (uint32_t)input->status.st_mtime;
	put_little_endian32(header + 4, stamp);
	header[8] = 0;
	if (options->level == 9) {
		header[8] = GZIP_XFL_SLOWEST;
	} else if (options->level == 1) {
		header[8] = GZIP_XFL_FASTEST;
	}
	header[9] = GZIP_OS_UNIX;
	written = 0;
	if (output_descriptor >= 0) {
		error = write_whole(output_descriptor, header, sizeof(header));
		if (error != 0) {
			report_system_error(input->name);
			(void)deflateEnd(&stream);
			free(packed);
			free(chunk);
			return GZIP_FAILURE;
		}
	}
	written += sizeof(header);

	/* Writes the stored name with its terminating null byte. */
	if (stored_name != NULL) {
		error = write_whole(output_descriptor, (const unsigned char *)stored_name, strlen(stored_name) + 1U);
		if (error != 0) {
			report_system_error(input->name);
			(void)deflateEnd(&stream);
			free(packed);
			free(chunk);
			return GZIP_FAILURE;
		}
		written += strlen(stored_name) + 1U;
	}

	/*
	 * Gives the compressor every byte of the input piece by piece, writes
	 * what it puts out as it does, and keeps the CRC-32 and the length of
	 * the data for the trailer.
	 */
	checksum = crc32(0UL, NULL, 0U);
	size = 0;
	for (;;) {
		count = read(input->descriptor, chunk, GZIP_CHUNK);
		if (count < 0) {
			/* A read interrupted by a signal is tried again. */
			if (errno == EINTR)
				continue;
			report_system_error(input->name);
			(void)deflateEnd(&stream);
			free(packed);
			free(chunk);
			return GZIP_FAILURE;
		}

		/* The input ends. */
		if (count == 0)
			break;

		/* Counts the piece in the trailer's sums. */
		checksum = crc32(checksum, chunk, (uInt)count);
		size += (uint64_t)count;

		/* Hands the piece to the compressor, until it has taken all of it and has no more output waiting. */
		stream.next_in = chunk;
		stream.avail_in = (uInt)count;
		do {
			stream.next_out = packed;
			stream.avail_out = GZIP_CHUNK;
			result = deflate(&stream, Z_NO_FLUSH);
			if (result != Z_OK) {
				report_error(input->name, "compression failed");
				(void)deflateEnd(&stream);
				free(packed);
				free(chunk);
				return GZIP_FAILURE;
			}

			/* Writes what came out. */
			produced = GZIP_CHUNK - stream.avail_out;
			error = write_whole(output_descriptor, packed, produced);
			if (error != 0) {
				report_system_error(input->name);
				(void)deflateEnd(&stream);
				free(packed);
				free(chunk);
				return GZIP_FAILURE;
			}
			written += produced;
		} while (stream.avail_out == 0U);
	}

	/* Ends the stream, writing the rest as it comes out. */
	do {
		stream.next_out = packed;
		stream.avail_out = GZIP_CHUNK;
		result = deflate(&stream, Z_FINISH);
		if (result != Z_OK && result != Z_STREAM_END) {
			report_error(input->name, "compression failed");
			(void)deflateEnd(&stream);
			free(packed);
			free(chunk);
			return GZIP_FAILURE;
		}

		/* Writes what came out. */
		produced = GZIP_CHUNK - stream.avail_out;
		error = write_whole(output_descriptor, packed, produced);
		if (error != 0) {
			report_system_error(input->name);
			(void)deflateEnd(&stream);
			free(packed);
			free(chunk);
			return GZIP_FAILURE;
		}
		written += produced;
	} while (result != Z_STREAM_END);

	/* The compressor and the buffers are no longer needed. */
	(void)deflateEnd(&stream);
	free(packed);
	free(chunk);

	/* Writes the trailer: the CRC-32 of the data and its length modulo 2^32. */
	put_little_endian32(trailer, (uint32_t)checksum);
	put_little_endian32(trailer + 4, (uint32_t)(size & 0xffffffffU));
	error = write_whole(output_descriptor, trailer, sizeof(trailer));
	if (error != 0) {
		report_system_error(input->name);
		return GZIP_FAILURE;
	}
	written += sizeof(trailer);

	/* Succeeded: reports the member's size and the data's. */
	*compressed_size = written;
	*original_size = size;
	return GZIP_SUCCESS;
}

/*
 * Expands, or with no output descriptor tests, one input.  The input is
 * read through a buffer of fixed size, so the memory used does not depend
 * on the size of the input or of the data.  Reports the size of the data
 * expanded and of the input.
 */
static int
decompress_input(
	const struct gzip_options *options,
	struct gzip_input *input,
	int output_descriptor,
	uint64_t *expanded_size,
	uint64_t *compressed_size)
{
	struct gzip_reader reader;
	uint64_t member_size;
	uint32_t checksum;
	ssize_t available;
	int members;
	int zeros;
	int status;
	int error;

	/* The buffer the input is read through. */
	error = reader_open(&reader, input->descriptor);
	if (error != 0) {
		report_system_error(input->name);
		return GZIP_FAILURE;
	}

	/* Expands each member, from the start of the input to its end. */
	members = 0;
	*expanded_size = 0;
	for (;;) {
		/* The two bytes of the next member's magic, looked at and not used up. */
		available = reader_ensure(&reader, 2U);
		if (available < 0) {
			report_system_error(input->name);
			reader_close(&reader);
			return GZIP_FAILURE;
		}

		/* Data that starts with neither magic ends the members (and so does the end of the input). */
		if (available < 2 || reader.buffer[reader.position] != GZIP_MAGIC0)
			break;

		/* A .Z stream is expanded by compress's decoder, to the end of the input. */
		if (reader.buffer[reader.position + 1U] == GZIP_LZW_MAGIC1) {
			status = expand_lzw(input->name, &reader, output_descriptor);

			/* The size of the input, as far as it is known to this process. */
			*compressed_size = reader.total;
			if (input->regular && (uint64_t)input->status.st_size > *compressed_size)
				*compressed_size = (uint64_t)input->status.st_size;
			reader_close(&reader);
			return status;
		}

		/* Anything else that is not gzip ends the members. */
		if (reader.buffer[reader.position + 1U] != GZIP_MAGIC1)
			break;

		/* Reads the member's header. */
		status = read_member_header(input->name, &reader);
		if (status != GZIP_SUCCESS) {
			reader_close(&reader);
			return status;
		}

		/* Expands the member's deflate stream. */
		status = inflate_member(input->name, &reader, output_descriptor, &checksum, &member_size);
		if (status != GZIP_SUCCESS) {
			reader_close(&reader);
			return status;
		}

		/* Checks the member's trailer against the data expanded. */
		status = check_member_trailer(input->name, &reader, checksum, member_size);
		if (status != GZIP_SUCCESS) {
			reader_close(&reader);
			return status;
		}
		*expanded_size += member_size;
		members++;
	}

	/* An input that is not compressed at all is copied as it is with -c and -f. */
	if (members == 0 && options->force && options->standard_output) {
		error = copy_through(input->name, &reader, output_descriptor);
		if (error != GZIP_SUCCESS) {
			reader_close(&reader);
			return GZIP_FAILURE;
		}
		*expanded_size = reader.total;
		*compressed_size = reader.total;
		reader_close(&reader);
		return GZIP_SUCCESS;
	}

	/* Refuses an input that is not compressed. */
	if (members == 0) {
		report_error(input->name, "not in gzip format");
		reader_close(&reader);
		return GZIP_FAILURE;
	}

	/* Reads what follows the last member to the end of the input. */
	error = check_remainder(&reader, &zeros);
	if (error != 0) {
		report_system_error(input->name);
		reader_close(&reader);
		return GZIP_FAILURE;
	}
	*compressed_size = reader.total;
	reader_close(&reader);

	/* Bytes of zero after the last member are the padding of a block device or tar, and are ignored. */
	if (zeros)
		return GZIP_SUCCESS;

	/* Other bytes after the last member are ignored with a warning. */
	report_warning(options, input->name, "decompression OK, trailing garbage ignored");
	return GZIP_WARNING;
}

/*
 * Opens a reader over a descriptor: a buffer of GZIP_CHUNK bytes that
 * starts out empty.  Returns 0, or -1 with errno set.
 */
static int
reader_open(
	struct gzip_reader *reader,
	int descriptor)
{
	/* The reader starts with nothing read. */
	memset(reader, 0, sizeof(*reader));
	reader->descriptor = descriptor;

	/* The buffer. */
	reader->buffer = malloc(GZIP_CHUNK);
	if (reader->buffer == NULL)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Frees a reader's buffer; the descriptor stays open. */
static void
reader_close(
	struct gzip_reader *reader)
{
	/* The buffer is no longer needed. */
	free(reader->buffer);
	reader->buffer = NULL;
}

/*
 * Reads into an empty buffer, once.  Returns the number of bytes read, 0
 * at the end of the input, or -1 with errno set.
 */
static ssize_t
reader_fill(
	struct gzip_reader *reader)
{
	ssize_t count;

	/* Nothing more is read once the end was seen. */
	reader->position = 0;
	reader->length = 0;
	if (reader->end)
		return 0;

	/* Reads what the descriptor has, up to the buffer's size. */
	for (;;) {
		count = read(reader->descriptor, reader->buffer, GZIP_CHUNK);
		if (count >= 0)
			break;

		/* A read interrupted by a signal is tried again. */
		if (errno == EINTR)
			continue;
		return -1;
	}

	/* The end of the input. */
	if (count == 0) {
		reader->end = 1;
		return 0;
	}

	/* The bytes read are now in the buffer. */
	reader->length = (size_t)count;
	reader->total += (uint64_t)count;

	/* Succeeded: reports how many bytes were read. */
	return count;
}

/*
 * Returns the next byte of the input, GZIP_READ_END at the end of the
 * input or GZIP_READ_ERROR (errno set) when reading failed.
 */
static int
reader_byte(
	struct gzip_reader *reader)
{
	ssize_t count;
	int byte;

	/* An empty buffer is filled first. */
	if (reader->position == reader->length) {
		count = reader_fill(reader);
		if (count < 0)
			return GZIP_READ_ERROR;
		if (count == 0)
			return GZIP_READ_END;
	}

	/* The byte. */
	byte = reader->buffer[reader->position];
	reader->position++;

	/* Succeeded: reports the byte. */
	return byte;
}

/*
 * Makes sure the buffer holds at least a number of unread bytes (at most
 * GZIP_CHUNK) without using any of them up, reading more if need be.
 * Returns how many unread bytes the buffer holds, which is fewer than
 * asked for only at the end of the input, or -1 with errno set.
 */
static ssize_t
reader_ensure(
	struct gzip_reader *reader,
	size_t count)
{
	ssize_t got;
	size_t available;

	/* Enough is there already, or there is no more to come. */
	available = reader->length - reader->position;
	if (available >= count || reader->end)
		return (ssize_t)available;

	/* The unread bytes move to the start of the buffer. */
	memmove(reader->buffer, reader->buffer + reader->position, available);
	reader->position = 0;
	reader->length = available;

	/* Reads until there are enough or the input ends. */
	while (reader->length < count) {
		got = read(reader->descriptor, reader->buffer + reader->length, GZIP_CHUNK - reader->length);
		if (got < 0) {
			/* A read interrupted by a signal is tried again. */
			if (errno == EINTR)
				continue;
			return -1;
		}

		/* The end of the input. */
		if (got == 0) {
			reader->end = 1;
			break;
		}
		reader->length += (size_t)got;
		reader->total += (uint64_t)got;
	}

	/* Succeeded: reports how many unread bytes there are. */
	return (ssize_t)reader->length;
}

/*
 * Reads one byte of a member's header and counts it in the header's
 * CRC-32.  A short input and a failed read are reported.
 */
static int
header_byte(
	const char *name,
	struct gzip_reader *reader,
	uLong *checksum,
	unsigned *value)
{
	unsigned char byte;
	int next;

	/* The byte. */
	next = reader_byte(reader);
	if (next == GZIP_READ_ERROR) {
		report_system_error(name);
		return GZIP_FAILURE;
	}
	if (next == GZIP_READ_END) {
		report_error(name, "unexpected end of file");
		return GZIP_FAILURE;
	}

	/* Counts it in the header's CRC-32. */
	byte = (unsigned char)next;
	*checksum = crc32(*checksum, &byte, 1U);
	*value = byte;

	/* Succeeded. */
	return GZIP_SUCCESS;
}

/*
 * Reads the header of a member and checks it (RFC 1952 2.3).  The header
 * is used up, whatever optional fields it has.
 */
static int
read_member_header(
	const char *name,
	struct gzip_reader *reader)
{
	unsigned char fixed[GZIP_HEADER_LENGTH];
	size_t extra_length;
	size_t index;
	unsigned flags;
	unsigned value;
	unsigned stored_checksum;
	uLong checksum;
	uLong header_checksum;
	int status;

	/* Every byte of the header goes into its CRC-32, which the optional header CRC is checked against. */
	checksum = crc32(0UL, NULL, 0U);

	/* The fixed part must be there whole. */
	for (index = 0; index < GZIP_HEADER_LENGTH; index++) {
		status = header_byte(name, reader, &checksum, &value);
		if (status != GZIP_SUCCESS)
			return status;
		fixed[index] = (unsigned char)value;
	}

	/* Refuses a method other than deflate, the only one defined. */
	if (fixed[2] != GZIP_DEFLATE) {
		report_error(name, "unknown method -- not supported");
		return GZIP_FAILURE;
	}

	/* Refuses the flags RFC 1952 reserves, which mean a format the program does not know. */
	flags = fixed[3];
	if ((flags & GZIP_FLAG_RESERVED) != 0U) {
		report_error(name, "has flags 0xe0 set -- not supported");
		return GZIP_FAILURE;
	}

	/* Skips the extra fields: a length of two bytes, then that many bytes. */
	if ((flags & GZIP_FLAG_EXTRA) != 0U) {
		status = header_byte(name, reader, &checksum, &value);
		if (status != GZIP_SUCCESS)
			return status;
		extra_length = value;
		status = header_byte(name, reader, &checksum, &value);
		if (status != GZIP_SUCCESS)
			return status;
		extra_length |= (size_t)value << 8;

		/* The extra bytes themselves. */
		for (index = 0; index < extra_length; index++) {
			status = header_byte(name, reader, &checksum, &value);
			if (status != GZIP_SUCCESS)
				return status;
		}
	}

	/* Skips the stored file name, up to its null byte. */
	if ((flags & GZIP_FLAG_NAME) != 0U) {
		do {
			status = header_byte(name, reader, &checksum, &value);
			if (status != GZIP_SUCCESS)
				return status;
		} while (value != 0U);
	}

	/* Skips the comment, up to its null byte. */
	if ((flags & GZIP_FLAG_COMMENT) != 0U) {
		do {
			status = header_byte(name, reader, &checksum, &value);
			if (status != GZIP_SUCCESS)
				return status;
		} while (value != 0U);
	}

	/* Checks the header's own CRC: the low 16 bits of the CRC-32 of the header before it. */
	if ((flags & GZIP_FLAG_HEADER_CRC) != 0U) {
		header_checksum = checksum;
		status = header_byte(name, reader, &checksum, &value);
		if (status != GZIP_SUCCESS)
			return status;
		stored_checksum = value;
		status = header_byte(name, reader, &checksum, &value);
		if (status != GZIP_SUCCESS)
			return status;
		stored_checksum |= value << 8;
		if ((header_checksum & 0xffffUL) != stored_checksum) {
			report_error(name, "invalid compressed data--header crc error");
			return GZIP_FAILURE;
		}
	}

	/* Succeeded: the deflate stream starts. */
	return GZIP_SUCCESS;
}

/*
 * Expands one member's raw deflate stream onto a descriptor (none for
 * -t), taking its input from the reader as the decompressor asks for it.
 * The input after the stream stays in the reader.  Reports the CRC-32 of
 * the data and its length.
 */
static int
inflate_member(
	const char *name,
	struct gzip_reader *reader,
	int output_descriptor,
	uint32_t *checksum,
	uint64_t *expanded_size)
{
	unsigned char *chunk;
	z_stream stream;
	uLong sum;
	uint64_t size;
	ssize_t filled;
	size_t produced;
	int result;
	int error;

	/* Allocates the buffer the output passes through. */
	chunk = malloc(GZIP_CHUNK);
	if (chunk == NULL) {
		report_system_error(name);
		return GZIP_FAILURE;
	}

	/* Starts a raw inflate stream. */
	memset(&stream, 0, sizeof(stream));
	error = inflateInit2(&stream, -MAX_WBITS);
	if (error != Z_OK) {
		report_error(name, "cannot start the decompression");
		free(chunk);
		return GZIP_FAILURE;
	}

	/*
	 * Gives the decompressor what the reader holds, refilling the reader
	 * when it is empty, and writes the output as it comes, until the
	 * stream ends.
	 */
	sum = crc32(0UL, NULL, 0U);
	size = 0;
	result = Z_OK;
	while (result != Z_STREAM_END) {
		/* Reads more input once all of it has been taken. */
		if (reader->position == reader->length) {
			filled = reader_fill(reader);
			if (filled < 0) {
				report_system_error(name);
				(void)inflateEnd(&stream);
				free(chunk);
				return GZIP_FAILURE;
			}
		}

		/* What the reader holds is the decompressor's input; what it leaves is left in the reader. */
		stream.next_in = reader->buffer + reader->position;
		stream.avail_in = (uInt)(reader->length - reader->position);
		stream.next_out = chunk;
		stream.avail_out = GZIP_CHUNK;
		result = inflate(&stream, Z_NO_FLUSH);
		reader->position = reader->length - stream.avail_in;

		/* A stream that breaks the format. */
		if (result == Z_DATA_ERROR) {
			report_error(name, "invalid compressed data--format violated");
			(void)inflateEnd(&stream);
			free(chunk);
			return GZIP_FAILURE;
		}

		/* The input ended before the stream did: a short file.  Input that is left cannot be refused. */
		if (result == Z_BUF_ERROR) {
			if (reader->position == reader->length && reader->end)
				report_error(name, "unexpected end of file");
			else
				report_error(name, "invalid compressed data--format violated");
			(void)inflateEnd(&stream);
			free(chunk);
			return GZIP_FAILURE;
		}

		/* Memory ran out, or the stream is broken some other way. */
		if (result != Z_OK && result != Z_STREAM_END) {
			report_error(name, "out of memory");
			(void)inflateEnd(&stream);
			free(chunk);
			return GZIP_FAILURE;
		}

		/* Counts what came out in the trailer's sums and writes it. */
		produced = GZIP_CHUNK - stream.avail_out;
		sum = crc32(sum, chunk, (uInt)produced);
		size += produced;
		if (output_descriptor >= 0) {
			error = write_whole(output_descriptor, chunk, produced);
			if (error != 0) {
				report_system_error(name);
				(void)inflateEnd(&stream);
				free(chunk);
				return GZIP_FAILURE;
			}
		}
	}

	/* The stream's CRC-32 and size. */
	*checksum = (uint32_t)sum;
	*expanded_size = size;

	/* The decompressor and the buffer are no longer needed. */
	(void)inflateEnd(&stream);
	free(chunk);

	/* Succeeded: the member's stream is expanded. */
	return GZIP_SUCCESS;
}

/*
 * Reads the trailer of a member (RFC 1952 2.3.1) and checks the CRC-32
 * and the length it holds against the data that was expanded.
 */
static int
check_member_trailer(
	const char *name,
	struct gzip_reader *reader,
	uint32_t checksum,
	uint64_t expanded_size)
{
	unsigned char trailer[GZIP_TRAILER_LENGTH];
	uint32_t stored_checksum;
	uint32_t stored_size;
	size_t index;
	int next;

	/* The trailer's eight bytes must be there whole. */
	for (index = 0; index < GZIP_TRAILER_LENGTH; index++) {
		next = reader_byte(reader);
		if (next == GZIP_READ_ERROR) {
			report_system_error(name);
			return GZIP_FAILURE;
		}
		if (next == GZIP_READ_END) {
			report_error(name, "unexpected end of file");
			return GZIP_FAILURE;
		}
		trailer[index] = (unsigned char)next;
	}

	/* The CRC-32 of the data expanded must be the one stored. */
	stored_checksum = get_little_endian32(trailer);
	if (stored_checksum != checksum) {
		report_error(name, "invalid compressed data--crc error");
		return GZIP_FAILURE;
	}

	/* The length of the data expanded, modulo 2^32, must be the one stored. */
	stored_size = get_little_endian32(trailer + 4);
	if (stored_size != (uint32_t)(expanded_size & 0xffffffffU)) {
		report_error(name, "invalid compressed data--length error");
		return GZIP_FAILURE;
	}

	/* Succeeded: the member is whole and its data is the one it claims. */
	return GZIP_SUCCESS;
}

/*
 * Copies the rest of an input to a descriptor as it is: what the reader
 * holds, then what the descriptor still has.
 */
static int
copy_through(
	const char *name,
	struct gzip_reader *reader,
	int output_descriptor)
{
	ssize_t filled;
	int error;

	/* What the reader holds, then each buffer the descriptor gives. */
	for (;;) {
		error = write_whole(output_descriptor, reader->buffer + reader->position, reader->length - reader->position);
		if (error != 0) {
			report_system_error(name);
			return GZIP_FAILURE;
		}
		reader->position = reader->length;

		/* The next buffer. */
		filled = reader_fill(reader);
		if (filled < 0) {
			report_system_error(name);
			return GZIP_FAILURE;
		}
		if (filled == 0)
			break;
	}

	/* Succeeded: all of the input was copied. */
	return GZIP_SUCCESS;
}

/*
 * Reads what follows the last member to the end of the input.  Says
 * whether all of it is zero bytes.  Returns 0, or -1 with errno set.
 */
static int
check_remainder(
	struct gzip_reader *reader,
	int *zeros)
{
	ssize_t filled;
	int all_zero;

	/* What the reader holds, then each buffer the descriptor gives. */
	*zeros = 1;
	for (;;) {
		all_zero = only_zero_bytes(reader->buffer + reader->position, reader->length - reader->position);
		if (!all_zero)
			*zeros = 0;
		reader->position = reader->length;

		/* The next buffer. */
		filled = reader_fill(reader);
		if (filled < 0)
			return -1;
		if (filled == 0)
			break;
	}

	/* Succeeded: the input has ended. */
	return 0;
}

/*
 * Expands a .Z stream with compress's LZW decoder.  The decoder reads a
 * descriptor, so a child process writes the data into a pipe for it: what
 * the reader holds, then what the descriptor still has.
 */
static int
expand_lzw(
	const char *name,
	struct gzip_reader *reader,
	int output_descriptor)
{
	int pipe_descriptors[2];
	int sink;
	pid_t writer;
	pid_t waited;
	int writer_status;
	int decoded;
	int error;

	/* With -t the expanded data goes nowhere. */
	sink = output_descriptor;
	if (sink < 0) {
		sink = open("/dev/null", O_WRONLY);
		if (sink < 0) {
			report_system_error("/dev/null");
			return GZIP_FAILURE;
		}
	}

	/* Makes the pipe the decoder reads from. */
	error = pipe(pipe_descriptors);
	if (error != 0) {
		report_system_error(name);
		if (sink != output_descriptor)
			close(sink);
		return GZIP_FAILURE;
	}

	/* Starts the child that writes the data into the pipe. */
	writer = fork();
	if (writer < 0) {
		report_system_error(name);
		close(pipe_descriptors[0]);
		close(pipe_descriptors[1]);
		if (sink != output_descriptor)
			close(sink);
		return GZIP_FAILURE;
	}

	/* The child writes the data and ends; a decoder that stopped early ends it with SIGPIPE. */
	if (writer == 0) {
		close(pipe_descriptors[0]);
		error = copy_through(name, reader, pipe_descriptors[1]);
		if (error != GZIP_SUCCESS)
			_exit(1);
		_exit(0);
	}

	/* Decodes what the child writes. */
	close(pipe_descriptors[1]);
	decoded = lzw_decompress(pipe_descriptors[0], sink);
	close(pipe_descriptors[0]);
	if (sink != output_descriptor)
		close(sink);

	/* Waits for the child, which may have been stopped by SIGPIPE. */
	do {
		waited = waitpid(writer, &writer_status, 0);
	} while (waited < 0 && errno == EINTR);

	/* Reports a stream the decoder refused. */
	if (decoded != 0) {
		report_error(name, "invalid compressed data");
		return GZIP_FAILURE;
	}

	/* Succeeded: the .Z stream is expanded. */
	return GZIP_SUCCESS;
}

/* Tells whether every byte of a range is zero. */
static int
only_zero_bytes(
	const unsigned char *data,
	size_t length)
{
	size_t index;

	/* Looks for a byte that is not zero. */
	for (index = 0; index < length; index++) {
		if (data[index] != 0U)
			return 0;
	}

	/* Every byte is zero. */
	return 1;
}

/* Writes a whole buffer, however many writes it takes.  Returns 0, or -1 with errno set. */
static int
write_whole(
	int descriptor,
	const unsigned char *data,
	size_t length)
{
	ssize_t count;

	/* Writes until nothing is left. */
	while (length > 0U) {
		count = write(descriptor, data, length);
		if (count < 0) {
			/* A write interrupted by a signal is tried again. */
			if (errno == EINTR)
				continue;
			return -1;
		}
		data += count;
		length -= (size_t)count;
	}

	/* Succeeded: all of it is written. */
	return 0;
}

/* Stores a 32-bit value least significant byte first, the order of gzip's fields. */
static void
put_little_endian32(
	unsigned char *buffer,
	uint32_t value)
{
	buffer[0] = (unsigned char)(value & 0xffU);
	buffer[1] = (unsigned char)((value >> 8) & 0xffU);
	buffer[2] = (unsigned char)((value >> 16) & 0xffU);
	buffer[3] = (unsigned char)((value >> 24) & 0xffU);
}

/* Reads a 32-bit value stored least significant byte first. */
static uint32_t
get_little_endian32(
	const unsigned char *buffer)
{
	uint32_t value;

	/* Puts the four bytes together, the first one lowest. */
	value = (uint32_t)buffer[0];
	value |= (uint32_t)buffer[1] << 8;
	value |= (uint32_t)buffer[2] << 16;
	value |= (uint32_t)buffer[3] << 24;

	/* The value. */
	return value;
}

/* Reports the last component of a path. */
static const char *
base_name(
	const char *path)
{
	const char *slash;

	/* Finds the last slash. */
	slash = strrchr(path, '/');

	/* A path with no slash is its own last component. */
	if (slash == NULL)
		return path;

	/* The part after the last slash. */
	return slash + 1;
}

/* Names the compressed file of a path: the path and the suffix. */
static char *
compressed_name(
	const struct gzip_options *options,
	const char *path)
{
	char *name;
	size_t path_length;
	size_t suffix_length;

	/* Allocates the name. */
	path_length = strlen(path);
	suffix_length = strlen(options->suffix);
	name = malloc(path_length + suffix_length + 1U);
	if (name == NULL) {
		report_system_error(path);
		return NULL;
	}

	/* Writes the path, then the suffix. */
	memcpy(name, path, path_length);
	memcpy(name + path_length, options->suffix, suffix_length + 1U);

	/* Succeeded: the name of the result. */
	return name;
}

/*
 * Names the expanded file of a compressed path: the path without its
 * suffix, and .tgz and .taz become .tar.  Returns NULL, after a warning,
 * for a path with no known suffix.
 */
static char *
expanded_name(
	const struct gzip_options *options,
	const char *path)
{
	static const char *const plain_suffixes[] = { ".gz", "-gz", ".z", "-z", "_z", ".Z", NULL };
	static const char *const tar_suffixes[] = { ".tgz", ".taz", NULL };
	const char *const *suffix;
	size_t path_length;
	size_t keep_length;
	const char *tail;
	char *name;
	int matched;

	/* Finds the suffix: the one asked for first, then the usual ones. */
	path_length = strlen(path);
	keep_length = 0;
	tail = "";
	matched = suffix_matches(path, path_length, options->suffix);
	if (matched)
		keep_length = path_length - strlen(options->suffix);

	/* A plain suffix is dropped. */
	for (suffix = plain_suffixes; keep_length == 0U && *suffix != NULL; suffix++) {
		matched = suffix_matches(path, path_length, *suffix);
		if (matched)
			keep_length = path_length - strlen(*suffix);
	}

	/* A suffix that stands for .tar.gz becomes .tar. */
	for (suffix = tar_suffixes; keep_length == 0U && *suffix != NULL; suffix++) {
		matched = suffix_matches(path, path_length, *suffix);
		if (matched) {
			keep_length = path_length - strlen(*suffix);
			tail = ".tar";
		}
	}

	/* A path with no known suffix, or only a suffix, gives no name. */
	if (keep_length == 0U) {
		fprintf(stderr, "%s: %s: unknown suffix -- ignored\n", program, path);
		return NULL;
	}

	/* Allocates the name. */
	name = malloc(keep_length + strlen(tail) + 1U);
	if (name == NULL) {
		report_system_error(path);
		return NULL;
	}

	/* Writes the kept part of the path, then .tar where a .tgz was. */
	memcpy(name, path, keep_length);
	memcpy(name + keep_length, tail, strlen(tail) + 1U);

	/* Succeeded: the name of the result. */
	return name;
}

/* Tells whether a path ends with a suffix, with something before it in its last component. */
static int
suffix_matches(
	const char *path,
	size_t length,
	const char *suffix)
{
	size_t suffix_length;
	int different;

	/* The path must be longer than the suffix. */
	suffix_length = strlen(suffix);
	if (length <= suffix_length)
		return 0;

	/* A suffix that is the whole last component is a name, not a suffix. */
	if (path[length - suffix_length - 1U] == '/')
		return 0;

	/* The end of the path must be the suffix. */
	different = strcmp(path + length - suffix_length, suffix);
	if (different != 0)
		return 0;

	/* The path ends with the suffix. */
	return 1;
}

/*
 * Creates the temporary file a result is written to, beside the result's
 * name.  An existing file of that name is replaced only with -f.
 */
static int
open_output(
	const struct gzip_options *options,
	const char *name,
	struct gzip_output *output)
{
	struct stat status;
	size_t length;
	int error;

	/* Refuses to replace an existing file without -f. */
	error = lstat(name, &status);
	if (error == 0 && !options->force) {
		fprintf(stderr, "%s: %s already exists; use -f to replace it\n", program, name);
		return GZIP_FAILURE;
	}

	/* Keeps the result's name. */
	length = strlen(name);
	output->name = malloc(length + 1U);
	if (output->name == NULL) {
		report_system_error(name);
		return GZIP_FAILURE;
	}
	memcpy(output->name, name, length + 1U);

	/* Names the temporary file after the result. */
	output->temporary = malloc(length + 8U);
	if (output->temporary == NULL) {
		report_system_error(name);
		free(output->name);
		output->name = NULL;
		return GZIP_FAILURE;
	}
	memcpy(output->temporary, name, length);
	memcpy(output->temporary + length, ".XXXXXX", 8U);

	/* Creates the temporary file. */
	output->descriptor = mkstemp(output->temporary);
	if (output->descriptor < 0) {
		report_system_error(name);
		free(output->temporary);
		free(output->name);
		output->temporary = NULL;
		output->name = NULL;
		return GZIP_FAILURE;
	}

	/* Succeeded: the result can be written. */
	return GZIP_SUCCESS;
}

/*
 * Gives a finished result the input's mode, owner and times, and renames
 * it to its own name.
 */
static int
finish_output(
	struct gzip_output *output,
	const struct gzip_input *input)
{
	struct timespec times[2];
	int error;

	/* Gives the result the input's owner, where the user may; a failure is not an error. */
	(void)fchown(output->descriptor, input->status.st_uid, input->status.st_gid);

	/* Gives the result the input's permissions. */
	error = fchmod(output->descriptor, input->status.st_mode & 07777);
	if (error != 0) {
		report_system_error(output->name);
		return GZIP_FAILURE;
	}

	/* Gives the result the input's access and modification times. */
	times[0] = input->status.st_atim;
	times[1] = input->status.st_mtim;
	error = futimens(output->descriptor, times);
	if (error != 0) {
		report_system_error(output->name);
		return GZIP_FAILURE;
	}

	/* Closes the result, which reports a write the system could not finish. */
	error = close(output->descriptor);
	output->descriptor = -1;
	if (error != 0) {
		report_system_error(output->name);
		return GZIP_FAILURE;
	}

	/* Puts the result under its own name. */
	error = rename(output->temporary, output->name);
	if (error != 0) {
		report_system_error(output->name);
		return GZIP_FAILURE;
	}

	/* The temporary name is gone with the rename. */
	free(output->temporary);
	output->temporary = NULL;

	/* Succeeded: the result is published. */
	return GZIP_SUCCESS;
}

/* Removes a result that is not to be kept, and forgets it. */
static void
abandon_output(
	struct gzip_output *output)
{
	/* Closes the temporary file if it is still open. */
	if (output->descriptor >= 0)
		close(output->descriptor);
	output->descriptor = -1;

	/* Removes the temporary file. */
	if (output->temporary != NULL)
		(void)unlink(output->temporary);

	/* Forgets both names. */
	free(output->temporary);
	free(output->name);
	output->temporary = NULL;
	output->name = NULL;
}

/*
 * Writes how much smaller the compressed form is, for -v, and the file
 * the result went to when there is one.
 */
static void
report_ratio(
	const char *name,
	uint64_t compressed_size,
	uint64_t original_size,
	const char *action,
	const char *result_name)
{
	double saved;

	/* The share saved; nothing is saved of nothing. */
	saved = 0.0;
	if (original_size > 0U)
		saved = 100.0 * (1.0 - (double)compressed_size / (double)original_size);

	/* The share alone when the result went to standard output. */
	if (result_name == NULL) {
		fprintf(stderr, "%s:\t%5.1f%%\n", name, saved);
		return;
	}

	/* The share and the file of the result. */
	fprintf(stderr, "%s:\t%5.1f%% -- %s %s\n", name, saved, action, result_name);
}
