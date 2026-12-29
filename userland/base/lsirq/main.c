/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsirq command: lists kernel interrupt lines, message-signaled
 * interrupts, host-owned messages, and per-CPU local interrupts.
 */

#include <sys/ioctl.h>

#include "userland/base/common/command.h"
#include "userland/base/common/lstable.h"
#include "userland/base/lsirq/group.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <unistd.h>
#include <uapi/system.h>

/* Path to the system information device. */
#define LSIRQ_SYSTEM_DEVICE	"/dev/system"

/* Most -o column selection arguments accepted on one command line. */
#define LSIRQ_SELECT_LIST_MAX	16U

/* Long-option identifier for --list-columns. */
#define LSIRQ_OPTION_LIST_COLUMNS	1000

/* Outcome of command-line option parsing. */
enum lsirq_parse_status {
	LSIRQ_PARSE_OK = 0,
	LSIRQ_PARSE_HELP,
	LSIRQ_PARSE_LIST_COLUMNS,
	LSIRQ_PARSE_ERROR
};

/*
 * Options chosen on the command line for one lsirq run.
 */
struct lsirq_options {
	unsigned int format;
	unsigned int flags;
	int format_chosen;
	int sort_column;
	int flat;
	uint64_t threshold;
	const char *select_lists[LSIRQ_SELECT_LIST_MAX];
	size_t select_count;
	int select_all;
};

/*
 * The long options accepted by lsirq, in the order of the usage message.
 */
static const struct option lsirq_long_options[] = {
	{ "json", no_argument, NULL, 'J' },
	{ "pairs", no_argument, NULL, 'P' },
	{ "raw", no_argument, NULL, 'r' },
	{ "noheadings", no_argument, NULL, 'n' },
	{ "output", required_argument, NULL, 'o' },
	{ "output-all", no_argument, NULL, 'O' },
	{ "list-columns", no_argument, NULL, LSIRQ_OPTION_LIST_COLUMNS },
	{ "sort", required_argument, NULL, 's' },
	{ "threshold", required_argument, NULL, 't' },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 }
};

static void lsirq_usage(FILE *out, const struct lstable *table);
static int lsirq_choose_format(struct lsirq_options *options, unsigned int format);
static int lsirq_parse_threshold(const char *text, uint64_t *threshold);
static enum lsirq_parse_status lsirq_parse_options(int argc, char **argv, struct lstable *probe, struct lsirq_options *options);
static int lsirq_read_kernel_row(void *context, uint32_t index, struct system_interrupt_info *info);

/*
 * Lists kernel interrupts according to the command-line options.
 */
int
main(
	int argc,
	char **argv)
{
	struct lstable *probe;
	struct lsirq_options options;
	struct lsirq_table_data collected;
	struct lsirq_table_data prepared;
	struct utsname names;
	enum lsirq_parse_status parsed;
	const char *machine;
	int fd;
	int error;
	int status;

	/* Creates a probe table used for option validation and column listing. */
	probe = lstable_create(lsirq_columns(), LSIRQ_COLUMN_COUNT, "interrupts");
	if (probe == NULL) {
		fprintf(stderr, "lsirq: out of memory\n");
		return EXIT_FAILURE;
	}

	/* Parses command-line options. */
	parsed = lsirq_parse_options(argc, argv, probe, &options);
	if (parsed == LSIRQ_PARSE_ERROR) {
		lstable_destroy(probe);
		return EXIT_FAILURE;
	}

	/* Handles --help and --list-columns before opening /dev/system. */
	if (parsed == LSIRQ_PARSE_HELP) {
		lsirq_usage(stdout, probe);
		lstable_destroy(probe);
		status = command_finish_output(EXIT_SUCCESS);
		if (status != EXIT_SUCCESS)
			return EXIT_FAILURE;
		return EXIT_SUCCESS;
	}

	if (parsed == LSIRQ_PARSE_LIST_COLUMNS) {
		error = lstable_list_columns(probe, stdout);
		lstable_destroy(probe);
		if (error != 0) {
			fprintf(stderr, "lsirq: write error\n");
			return EXIT_FAILURE;
		}
		status = command_finish_output(EXIT_SUCCESS);
		if (status != EXIT_SUCCESS)
			return EXIT_FAILURE;
		return EXIT_SUCCESS;
	}

	lstable_destroy(probe);

	/* Opens /dev/system without requiring elevated privileges. */
	fd = open(LSIRQ_SYSTEM_DEVICE, O_RDONLY);
	if (fd < 0) {
		fprintf(stderr, "lsirq: %s: %s\n", LSIRQ_SYSTEM_DEVICE, strerror(errno));
		return EXIT_FAILURE;
	}

	/* Collects the interrupt table, restarting if generation changes. */
	error = lsirq_collect(lsirq_read_kernel_row, &fd, &collected);
	close(fd);
	if (error != 0) {
		if (error == ENOTTY)
			fprintf(stderr, "lsirq: this kernel does not report interrupts\n");
		else
			fprintf(stderr, "lsirq: KERN_SYSTEM_GET_INTERRUPT: %s\n", strerror(error));
		return EXIT_FAILURE;
	}

	/* Filters by threshold and sorts into the requested order. */
	error = lsirq_prepare(&collected, options.threshold, options.sort_column, &prepared);
	lsirq_data_free(&collected);
	if (error != 0) {
		fprintf(stderr, "lsirq: %s\n", strerror(error));
		return EXIT_FAILURE;
	}

	/* Determines the machine architecture for the LINE section title. */
	if (uname(&names) == 0)
		machine = names.machine;
	else
		machine = "unknown";

	/* Renders the formatted output. */
	error = lsirq_render(&prepared,
			     machine,
			     options.format,
			     options.flags,
			     options.select_lists,
			     options.select_count,
			     options.select_all,
			     options.flat,
			     stdout);
	lsirq_data_free(&prepared);
	if (error != 0) {
		fprintf(stderr, "lsirq: write error\n");
		return EXIT_FAILURE;
	}

	/* Flushes standard output and reports any delayed write failure. */
	status = command_finish_output(EXIT_SUCCESS);
	if (status != EXIT_SUCCESS)
		return EXIT_FAILURE;

	/* Succeeded: all requested interrupt rows were written. */
	return EXIT_SUCCESS;
}

/* Writes the usage synopsis, options, and columns to out. */
static void
lsirq_usage(
	FILE *out,
	const struct lstable *table)
{
	/* Prints the command synopsis and options. */
	fprintf(out, "Usage: lsirq [options]\n");
	fprintf(out, "\n");
	fprintf(out, "Options:\n");
	fprintf(out, " -J, --json             use JSON output format\n");
	fprintf(out, " -P, --pairs            use key=\"value\" output format\n");
	fprintf(out, " -r, --raw              use raw output format\n");
	fprintf(out, " -n, --noheadings       don't print headings\n");
	fprintf(out, " -o, --output <list>    output columns (\"+list\" adds to the default)\n");
	fprintf(out, " -O, --output-all       output all columns\n");
	fprintf(out, "     --list-columns     list the available columns\n");
	fprintf(out, " -s, --sort <column>    sort by the named column\n");
	fprintf(out, " -t, --threshold <num>  omit interrupts with fewer than num deliveries\n");
	fprintf(out, " -h, --help             display this help\n");
	fprintf(out, "\n");

	/* Prints the columns accepted by -o and -s. */
	fprintf(out, "Available output columns:\n");
	lstable_list_columns(table, out);
}

/* Selects an exclusive output format (-J, -P, or -r). */
static int
lsirq_choose_format(
	struct lsirq_options *options,
	unsigned int format)
{
	/* Refuses conflicting format options. */
	if (options->format_chosen != 0) {
		fprintf(stderr, "lsirq: options -J, -P and -r exclude each other\n");
		return EINVAL;
	}

	/* Records the chosen format. */
	options->format_chosen = 1;
	options->format = format;

	/* Succeeded: format selected. */
	return 0;
}

/* Parses a non-negative 64-bit threshold count from text. */
static int
lsirq_parse_threshold(
	const char *text,
	uint64_t *threshold)
{
	char *end;
	unsigned long long parsed;

	/* Rejects empty strings and explicit signs. */
	if (text == NULL || text[0] == '\0' || text[0] == '-' || text[0] == '+')
		return EINVAL;

	/* Parses the base-10 unsigned value and checks for overflow or trailing bytes. */
	errno = 0;
	parsed = strtoull(text, &end, 10);
	if (errno != 0 || *end != '\0' || parsed > UINT64_MAX)
		return EINVAL;

	*threshold = (uint64_t)parsed;

	/* Succeeded: threshold parsed. */
	return 0;
}

/* Parses command-line options into options, validating -o against probe. */
static enum lsirq_parse_status
lsirq_parse_options(
	int argc,
	char **argv,
	struct lstable *probe,
	struct lsirq_options *options)
{
	char unknown[LSTABLE_NAME_MAX];
	int option;
	int col;
	int error;

	/* Initializes default option values. */
	memset(options, 0, sizeof(*options));
	options->format = LSTABLE_FORMAT_ALIGNED;
	options->sort_column = LSIRQ_DEFAULT_SORT;

	/* Scans every option in command-line order. */
	option = getopt_long(argc, argv, "JPrno:Os:t:h", lsirq_long_options, NULL);
	while (option != -1) {
		switch (option) {
		case 'J':
			error = lsirq_choose_format(options, LSTABLE_FORMAT_JSON);
			if (error != 0)
				return LSIRQ_PARSE_ERROR;
			break;
		case 'P':
			error = lsirq_choose_format(options, LSTABLE_FORMAT_PAIRS);
			if (error != 0)
				return LSIRQ_PARSE_ERROR;
			break;
		case 'r':
			error = lsirq_choose_format(options, LSTABLE_FORMAT_RAW);
			if (error != 0)
				return LSIRQ_PARSE_ERROR;
			break;
		case 'n':
			options->flags |= LSTABLE_NO_HEADINGS;
			break;
		case 'o':
			error = lstable_select(probe, optarg, unknown, sizeof(unknown));
			if (error != 0) {
				if (error == EINVAL)
					fprintf(stderr, "lsirq: unknown column: %s\n", unknown);
				else
					fprintf(stderr, "lsirq: cannot select columns: %s\n", strerror(error));
				return LSIRQ_PARSE_ERROR;
			}
			if (options->select_count >= LSIRQ_SELECT_LIST_MAX) {
				fprintf(stderr, "lsirq: too many -o options\n");
				return LSIRQ_PARSE_ERROR;
			}
			options->select_lists[options->select_count] = optarg;
			options->select_count++;
			break;
		case 'O':
			options->select_all = 1;
			break;
		case LSIRQ_OPTION_LIST_COLUMNS:
			return LSIRQ_PARSE_LIST_COLUMNS;
		case 's':
			col = lsirq_find_column(optarg);
			if (col < 0) {
				fprintf(stderr, "lsirq: unknown sort column: %s\n", optarg);
				return LSIRQ_PARSE_ERROR;
			}
			options->sort_column = col;
			options->flat = 1;
			break;
		case 't':
			error = lsirq_parse_threshold(optarg, &options->threshold);
			if (error != 0) {
				fprintf(stderr, "lsirq: invalid threshold: %s\n", optarg);
				return LSIRQ_PARSE_ERROR;
			}
			break;
		case 'h':
			return LSIRQ_PARSE_HELP;
		default:
			lsirq_usage(stderr, probe);
			return LSIRQ_PARSE_ERROR;
		}

		option = getopt_long(argc, argv, "JPrno:Os:t:h", lsirq_long_options, NULL);
	}

	/* Refuses unexpected positional arguments. */
	if (optind < argc) {
		fprintf(stderr, "lsirq: unexpected argument: %s\n", argv[optind]);
		lsirq_usage(stderr, probe);
		return LSIRQ_PARSE_ERROR;
	}

	/* Succeeded: options validated. */
	return LSIRQ_PARSE_OK;
}

/* Reads one interrupt row from the /dev/system descriptor. */
static int
lsirq_read_kernel_row(
	void *context,
	uint32_t index,
	struct system_interrupt_info *info)
{
	int fd;
	int status;

	/* Issues KERN_SYSTEM_GET_INTERRUPT for the requested index. */
	(void)index;
	fd = *(const int *)context;
	status = ioctl(fd, KERN_SYSTEM_GET_INTERRUPT, info);
	if (status != 0)
		return errno;

	/* Succeeded: info holds the kernel row. */
	return 0;
}
