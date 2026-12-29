/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsmem command: shows the memory the system runs on, as ranges when
 * they are known and as totals.
 *
 * The kernel tells an ordinary user only the totals (sysctl
 * hw.memory.stats), so while no source of physical ranges exists the table
 * has one row that stands for all the memory.  A source of ranges is added
 * to lsmem_read_ranges and nothing else changes.
 */

#include "userland/base/common/command.h"
#include "userland/base/common/fdt-read.h"
#include "userland/base/common/lstable.h"

#include <errno.h>
#include <getopt.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>

#include <uapi/sysctl.h>

/* The long options that have no short letter. */
#define LSMEM_OPTION_OUTPUT_ALL	1000
#define LSMEM_OPTION_SUMMARY	1001

/* The most characters a RANGE cell takes: two 18-character numbers, '-', NUL. */
#define LSMEM_RANGE_TEXT_MAX	40U

/* The characters the heading of a summary line is padded to, and its value. */
#define LSMEM_SUMMARY_HEADING_WIDTH	22
#define LSMEM_SUMMARY_VALUE_WIDTH	8

/* The columns of the table, in the order they are declared in the array. */
enum lsmem_column {
	LSMEM_COLUMN_RANGE,
	LSMEM_COLUMN_SIZE,
	LSMEM_COLUMN_STATE,
	LSMEM_COLUMN_REMOVABLE,
	LSMEM_COLUMN_BLOCK,
	LSMEM_COLUMN_COUNT
};

/* When the summary under the table is shown (--summary). */
enum lsmem_summary_mode {
	LSMEM_SUMMARY_NEVER,
	LSMEM_SUMMARY_ALWAYS,
	LSMEM_SUMMARY_ONLY
};

/* How the option parsing ended. */
enum lsmem_options_result {
	LSMEM_OPTIONS_OK,
	LSMEM_OPTIONS_ERROR,
	LSMEM_OPTIONS_HELP
};

/*
 * One range of physical memory the system runs on (the end is inclusive).
 *
 * A source of ranges fills an array of these; the rows of the table are made
 * from it.
 */
struct lsmem_range {
	uint64_t start;
	uint64_t end;
};

/*
 * What the options chose that is not a column: the form of the output, its
 * flags and when the summary is shown.  Lives in main for one run.
 */
struct lsmem_config {
	unsigned int format;
	unsigned int flags;
	enum lsmem_summary_mode summary;
};

/*
 * The columns lsmem knows.
 *
 * NODE and ZONES of util-linux are left out because the system has no NUMA
 * nodes and no memory zones to name.  Constant, shared by every table.
 */
static const struct lstable_column lsmem_columns[LSMEM_COLUMN_COUNT] = {
	{ "RANGE", "start and end address of the memory range", LSTABLE_COLUMN_DEFAULT },
	{ "SIZE", "size of the memory range", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "STATE", "online status of the memory range", LSTABLE_COLUMN_DEFAULT },
	{ "REMOVABLE", "memory is removable", LSTABLE_COLUMN_DEFAULT },
	{ "BLOCK", "memory block number or blocks range", LSTABLE_COLUMN_DEFAULT }
};

/*
 * The long options, in the order of the usage text.  Constant.
 */
static const struct option lsmem_long_options[] = {
	{ "bytes", no_argument, NULL, 'b' },
	{ "json", no_argument, NULL, 'J' },
	{ "pairs", no_argument, NULL, 'P' },
	{ "raw", no_argument, NULL, 'r' },
	{ "noheadings", no_argument, NULL, 'n' },
	{ "output", required_argument, NULL, 'o' },
	{ "output-all", no_argument, NULL, LSMEM_OPTION_OUTPUT_ALL },
	{ "summary", optional_argument, NULL, LSMEM_OPTION_SUMMARY },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 }
};

static void lsmem_usage(FILE *out, const struct lstable *table);
static int lsmem_parse_summary(const char *when, enum lsmem_summary_mode *summary);
static enum lsmem_options_result lsmem_parse_options(int argc, char **argv, struct lstable *table, struct lsmem_config *config);
static int lsmem_read_total(uint64_t *total);
static int lsmem_is_memory_node(const struct fdt_read *fdt, uint32_t node);
static int lsmem_node_enabled(const struct fdt_read *fdt, uint32_t node);
static void lsmem_sort_ranges(struct lsmem_range *ranges, size_t count);
static int lsmem_read_ranges(struct lsmem_range **ranges, size_t *count);
static int lsmem_add_row(struct lstable *table, const char *range, uint64_t size);
static int lsmem_fill_table(struct lstable *table, const struct lsmem_range *ranges, size_t count, uint64_t total, uint64_t *online);
static int lsmem_print_summary_line(FILE *out, const char *heading, uint64_t bytes, unsigned int flags);
static int lsmem_print_summary(FILE *out, uint64_t online, unsigned int flags);

/*
 * Shows the memory as the options ask.
 */
int
main(
	int argc,
	char **argv)
{
	struct lstable *table;
	struct lsmem_config config;
	struct lsmem_range *ranges;
	enum lsmem_options_result parsed;
	size_t count;
	uint64_t total;
	uint64_t online;
	int error;
	int status;
	int print_table;
	int print_summary;

	/* Starts from the default form: a table, then the summary. */
	config.format = LSTABLE_FORMAT_ALIGNED;
	config.flags = 0U;
	config.summary = LSMEM_SUMMARY_ALWAYS;
	ranges = NULL;
	count = 0U;
	total = 0U;
	online = 0U;

	/* Creates the table the columns and rows go into. */
	table = lstable_create(lsmem_columns, LSMEM_COLUMN_COUNT, "memory");
	if (table == NULL) {
		fprintf(stderr, "lsmem: out of memory\n");
		return EXIT_FAILURE;
	}

	/* Reads the options, which choose the columns and the form. */
	parsed = lsmem_parse_options(argc, argv, table, &config);
	if (parsed == LSMEM_OPTIONS_ERROR) {
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Shows the usage on request and stops. */
	if (parsed == LSMEM_OPTIONS_HELP) {
		lsmem_usage(stdout, table);
		lstable_destroy(table);

		/* Writes out standard output, reporting a write failure. */
		status = command_finish_output(EXIT_SUCCESS);
		if (status != EXIT_SUCCESS)
			return EXIT_FAILURE;

		/* Succeeded: the help text was written. */
		return EXIT_SUCCESS;
	}

	/* Applies the form the options chose. */
	error = lstable_set_format(table, config.format, config.flags);
	if (error != 0) {
		fprintf(stderr, "lsmem: cannot set the output form\n");
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Asks the source of ranges which ranges the system runs on. */
	error = lsmem_read_ranges(&ranges, &count);
	if (error != 0) {
		fprintf(stderr, "lsmem: cannot read the memory ranges: %s\n", strerror(error));
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/* Reads the total the single row shows when there is no range. */
	if (count == 0U) {
		error = lsmem_read_total(&total);
		if (error != 0) {
			free(ranges);
			lstable_destroy(table);
			return EXIT_FAILURE;
		}
	}

	/* Puts the ranges, or the total, into the rows. */
	error = lsmem_fill_table(table, ranges, count, total, &online);
	free(ranges);
	if (error != 0) {
		fprintf(stderr, "lsmem: cannot build the table: %s\n", strerror(error));
		lstable_destroy(table);
		return EXIT_FAILURE;
	}

	/*
	 * Decides what is written.  The table is left out when only the
	 * summary was asked for.  The summary is a plain-text addition to the
	 * aligned table, so the other forms do not carry it unless it was
	 * asked for alone.
	 */
	print_table = 1;
	print_summary = 0;
	if (config.summary == LSMEM_SUMMARY_ONLY) {
		print_table = 0;
		print_summary = 1;
	} else if (config.summary == LSMEM_SUMMARY_ALWAYS && config.format == LSTABLE_FORMAT_ALIGNED) {
		print_summary = 1;
	}

	/* Writes the table. */
	if (print_table) {
		error = lstable_print(table, stdout);
		if (error != 0) {
			fprintf(stderr, "lsmem: cannot write the table: %s\n", strerror(error));
			lstable_destroy(table);
			return EXIT_FAILURE;
		}
	}

	/* Writes the summary, set apart from the table by an empty line. */
	if (print_summary) {
		if (print_table)
			fputc('\n', stdout);

		error = lsmem_print_summary(stdout, online, config.flags);
		if (error != 0) {
			fprintf(stderr, "lsmem: cannot write the summary: %s\n", strerror(error));
			lstable_destroy(table);
			return EXIT_FAILURE;
		}
	}

	/* Releases the table. */
	lstable_destroy(table);

	/* Writes out standard output, reporting a write failure. */
	status = command_finish_output(EXIT_SUCCESS);
	if (status != EXIT_SUCCESS)
		return EXIT_FAILURE;

	/* Succeeded: everything asked for was written. */
	return EXIT_SUCCESS;
}

/*
 * Writes the usage and the list of columns to a stream.
 */
static void
lsmem_usage(
	FILE *out,
	const struct lstable *table)
{
	/* The synopsis and the options. */
	fprintf(out, "Usage: lsmem [options]\n");
	fprintf(out, "\n");
	fprintf(out, "Options:\n");
	fprintf(out, " -b, --bytes            print SIZE in bytes rather than in a human-readable format\n");
	fprintf(out, " -J, --json             use JSON output format\n");
	fprintf(out, " -P, --pairs            use key=\"value\" output format\n");
	fprintf(out, " -r, --raw              use raw output format\n");
	fprintf(out, " -n, --noheadings       don't print headings\n");
	fprintf(out, " -o, --output <list>    output columns (\"+list\" adds to the default)\n");
	fprintf(out, "     --output-all       output all columns\n");
	fprintf(out, "     --summary[=<when>] never, always or only (default is always)\n");
	fprintf(out, " -h, --help             display this help\n");
	fprintf(out, "\n");

	/* The columns the user may name after -o. */
	fprintf(out, "Available output columns:\n");
	lstable_list_columns(table, out);
}

/*
 * Reads the argument of --summary.
 *
 * Returns 0 and the mode, or EINVAL when it is not never, always or only.
 */
static int
lsmem_parse_summary(
	const char *when,
	enum lsmem_summary_mode *summary)
{
	/* An option without an argument means the default. */
	if (when == NULL) {
		*summary = LSMEM_SUMMARY_ALWAYS;
		return 0;
	}

	/* Takes one of the three words. */
	if (strcmp(when, "never") == 0) {
		*summary = LSMEM_SUMMARY_NEVER;
		return 0;
	}
	if (strcmp(when, "always") == 0) {
		*summary = LSMEM_SUMMARY_ALWAYS;
		return 0;
	}
	if (strcmp(when, "only") == 0) {
		*summary = LSMEM_SUMMARY_ONLY;
		return 0;
	}

	/* Refuses any other word. */
	return EINVAL;
}

/*
 * Reads the options: the columns go to the table, the rest to the config.
 *
 * Writes the reason to stderr when it returns ERROR.  The operands are not
 * accepted.
 */
static enum lsmem_options_result
lsmem_parse_options(
	int argc,
	char **argv,
	struct lstable *table,
	struct lsmem_config *config)
{
	char unknown[LSTABLE_NAME_MAX];
	int option;
	int error;

	/* Reads each option in turn; for those that repeat the last one counts. */
	option = getopt_long(argc, argv, "bJPrno:h", lsmem_long_options, NULL);
	while (option != -1) {
		switch (option) {
		case 'b':
			config->flags |= LSTABLE_BYTES;
			break;
		case 'J':
			config->format = LSTABLE_FORMAT_JSON;
			break;
		case 'P':
			config->format = LSTABLE_FORMAT_PAIRS;
			break;
		case 'r':
			config->format = LSTABLE_FORMAT_RAW;
			break;
		case 'n':
			config->flags |= LSTABLE_NO_HEADINGS;
			break;
		case 'o':
			/* Chooses the columns, and names the first unknown one. */
			error = lstable_select(table, optarg, unknown, sizeof(unknown));
			if (error != 0) {
				if (error == EINVAL)
					fprintf(stderr, "lsmem: unknown column: %s\n", unknown);
				else
					fprintf(stderr, "lsmem: cannot choose the columns: %s\n", strerror(error));

				return LSMEM_OPTIONS_ERROR;
			}

			break;
		case LSMEM_OPTION_OUTPUT_ALL:
			/* Chooses every column. */
			error = lstable_select_all(table);
			if (error != 0) {
				fprintf(stderr, "lsmem: cannot choose the columns: %s\n", strerror(error));
				return LSMEM_OPTIONS_ERROR;
			}

			break;
		case LSMEM_OPTION_SUMMARY:
			/* Reads when the summary is shown. */
			error = lsmem_parse_summary(optarg, &config->summary);
			if (error != 0) {
				fprintf(stderr, "lsmem: unsupported --summary argument\n");
				return LSMEM_OPTIONS_ERROR;
			}

			break;
		case 'h':
			return LSMEM_OPTIONS_HELP;
		default:
			/* getopt has already named the bad option. */
			lsmem_usage(stderr, table);
			return LSMEM_OPTIONS_ERROR;
		}

		option = getopt_long(argc, argv, "bJPrno:h", lsmem_long_options, NULL);
	}

	/* Refuses an operand: lsmem takes none. */
	if (optind < argc) {
		fprintf(stderr, "lsmem: unexpected argument: %s\n", argv[optind]);
		lsmem_usage(stderr, table);
		return LSMEM_OPTIONS_ERROR;
	}

	/* Succeeded: the options are read. */
	return LSMEM_OPTIONS_OK;
}

/*
 * Reads the amount of memory that is online, in bytes, from the kernel.
 *
 * The amount is what the firmware said can be used when the kernel saw a
 * firmware table, and the amount the allocator manages when it did not.
 * Writes the reason to stderr when it fails.
 *
 * Returns 0, or the errno value of the failure (EINVAL when the kernel's
 * answer is not the layout this command knows).
 */
static int
lsmem_read_total(
	uint64_t *total)
{
	static const int name[2] = { CTL_HW, HW_MEMORY_STATS };
	struct memory_stats stats;
	size_t length;
	int status;
	int error;

	/* Asks the kernel for the memory statistics, which anyone may read. */
	length = sizeof(stats);
	memset(&stats, 0, sizeof(stats));
	status = sysctl(name, 2, &stats, &length, NULL, 0);
	if (status != 0) {
		error = errno;
		fprintf(stderr, "lsmem: hw.memory.stats: %s\n", strerror(error));
		return error;
	}

	/* Refuses an answer of another length or another version. */
	if (length != sizeof(stats) || stats.version != MEMORY_STATS_VERSION) {
		fprintf(stderr, "lsmem: hw.memory.stats: unexpected layout\n");
		return EINVAL;
	}

	/*
	 * Takes what the firmware said can be used when the kernel kept its
	 * table, and what the allocator manages when there was no table.
	 */
	if (stats.boot_ranges_valid != 0U)
		*total = stats.boot_usable_bytes;
	else
		*total = stats.physical_managed_bytes;

	/* Succeeded: the total is in place. */
	return 0;
}

/*
 * Reports 1 if a root child node describes physical memory.
 */
static int
lsmem_is_memory_node(
	const struct fdt_read *fdt,
	uint32_t node)
{
	const uint8_t *value;
	const char *name;
	uint32_t length;
	int error;

	/* Accepts explicit device_type = "memory". */
	error = fdt_read_property(fdt, node, "device_type", &value, &length);
	if (error == 0 && length == 7U && memcmp(value, "memory", 7U) == 0)
		return 1;

	/* Falls back to node name "memory" or "memory@...". */
	error = fdt_read_node_name(fdt, node, &name);
	if (error != 0)
		return 0;
	if (strcmp(name, "memory") == 0 || strncmp(name, "memory@", 7U) == 0)
		return 1;

	/* Not a memory node. */
	return 0;
}

/*
 * Reports 1 if a device tree node is enabled (status absent, "okay", or "ok").
 */
static int
lsmem_node_enabled(
	const struct fdt_read *fdt,
	uint32_t node)
{
	const uint8_t *value;
	uint32_t length;
	int error;

	/* A node without a status property is enabled. */
	error = fdt_read_property(fdt, node, "status", &value, &length);
	if (error == ENOENT)
		return 1;
	if (error != 0)
		return 0;
	if (length == 5U && memcmp(value, "okay", 5U) == 0)
		return 1;
	if (length == 3U && memcmp(value, "ok", 3U) == 0)
		return 1;

	/* Disabled or unrecognized status. */
	return 0;
}

/*
 * Sorts memory ranges in ascending order of start address.
 */
static void
lsmem_sort_ranges(
	struct lsmem_range *ranges,
	size_t count)
{
	struct lsmem_range key;
	size_t i;
	size_t j;

	/* Insertion sort keeps small memory-bank arrays ordered. */
	for (i = 1U; i < count; i++) {
		key = ranges[i];
		j = i;
		while (j > 0U && ranges[j - 1U].start > key.start) {
			ranges[j] = ranges[j - 1U];
			j--;
		}
		ranges[j] = key;
	}
}

/*
 * Finds the ranges of physical memory the system runs on from hw.fdt.
 *
 * Returns 0 with count == 0 when the platform provides no device tree or
 * no usable /memory ranges, so the caller falls back to the total row.
 */
static int
lsmem_read_ranges(
	struct lsmem_range **ranges,
	size_t *count)
{
	static const int name[2] = { CTL_HW, HW_FDT };
	struct fdt_read fdt;
	struct lsmem_range *array;
	struct lsmem_range *grown;
	void *blob;
	const uint8_t *reg;
	size_t blob_length;
	size_t used;
	size_t capacity;
	size_t next_capacity;
	uint32_t root;
	uint32_t child;
	uint32_t address_cells;
	uint32_t size_cells;
	uint32_t reg_length;
	uint32_t entry_bytes;
	uint32_t offset;
	uint64_t base;
	uint64_t span;
	int status;
	int error;

	/* Starts empty for every fallback path. */
	*ranges = NULL;
	*count = 0U;

	/* Reads the size of hw.fdt; absence (ENOENT) uses the single total row. */
	blob_length = 0U;
	status = sysctl(name, 2U, NULL, &blob_length, NULL, 0U);
	if (status != 0 || blob_length == 0U)
		return 0;

	/* Allocates and reads the sanitized device tree blob. */
	blob = malloc(blob_length);
	if (blob == NULL)
		return ENOMEM;

	status = sysctl(name, 2U, blob, &blob_length, NULL, 0U);
	if (status != 0 || blob_length == 0U) {
		free(blob);
		return 0;
	}

	/* Opens the blob and reads the root node's cell widths. */
	error = fdt_read_open(&fdt, blob, blob_length);
	if (error != 0) {
		free(blob);
		return 0;
	}

	error = fdt_read_node_by_path(&fdt, "/", &root);
	if (error != 0) {
		free(blob);
		return 0;
	}

	address_cells = 2U;
	size_cells = 1U;
	error = fdt_read_cells(&fdt, root, &address_cells, &size_cells);
	if (error != 0 ||
	    address_cells == 0U || address_cells > 2U ||
	    size_cells == 0U || size_cells > 2U) {
		free(blob);
		return 0;
	}
	entry_bytes = (address_cells + size_cells) * 4U;

	/* Walks every direct child of the root looking for enabled /memory nodes. */
	array = NULL;
	used = 0U;
	capacity = 0U;
	child = FDT_READ_NO_NODE;
	for (;;) {
		error = fdt_read_child(&fdt, root, child, &child);
		if (error != 0)
			break;

		if (lsmem_is_memory_node(&fdt, child) == 0)
			continue;
		if (lsmem_node_enabled(&fdt, child) == 0)
			continue;

		error = fdt_read_property(&fdt, child, "reg", &reg, &reg_length);
		if (error != 0 || reg_length < entry_bytes)
			continue;

		for (offset = 0U; offset + entry_bytes <= reg_length; offset += entry_bytes) {
			if (fdt_read_cells_value(reg + offset, address_cells, &base) != 0)
				continue;
			if (fdt_read_cells_value(reg + offset + address_cells * 4U, size_cells, &span) != 0)
				continue;
			if (span == 0U)
				continue;

			if (used == capacity) {
				next_capacity = (capacity == 0U) ? 4U : capacity * 2U;
				grown = realloc(array, next_capacity * sizeof(*array));
				if (grown == NULL) {
					free(array);
					free(blob);
					return ENOMEM;
				}
				array = grown;
				capacity = next_capacity;
			}

			array[used].start = base;
			if (base > UINT64_MAX - (span - 1U))
				array[used].end = UINT64_MAX;
			else
				array[used].end = base + span - 1U;
			used++;
		}
	}

	free(blob);
	if (used == 0U) {
		free(array);
		return 0;
	}

	lsmem_sort_ranges(array, used);
	*ranges = array;
	*count = used;

	/* Succeeded: physical memory ranges collected. */
	return 0;
}

/*
 * Adds one row, whose STATE, REMOVABLE and BLOCK are what every row shows.
 *
 * The memory cannot be taken offline or removed (there is no hotplug), and
 * there are no memory blocks to number.
 *
 * Returns 0, or the errno value of the failure.
 */
static int
lsmem_add_row(
	struct lstable *table,
	const char *range,
	uint64_t size)
{
	struct lstable_row *row;
	int error;

	/* Adds the row at the end. */
	row = lstable_add_row(table, NULL);
	if (row == NULL)
		return errno;

	/* Sets the address range. */
	error = lstable_set_text(row, LSMEM_COLUMN_RANGE, range);
	if (error != 0)
		return error;

	/* Sets the size of the range. */
	error = lstable_set_size(row, LSMEM_COLUMN_SIZE, size);
	if (error != 0)
		return error;

	/* Sets the state: all the memory in use is online. */
	error = lstable_set_text(row, LSMEM_COLUMN_STATE, "online");
	if (error != 0)
		return error;

	/* Sets removable: memory cannot be removed while the system runs. */
	error = lstable_set_text(row, LSMEM_COLUMN_REMOVABLE, "no");
	if (error != 0)
		return error;

	/* Sets the block: the system has no memory blocks. */
	error = lstable_set_text(row, LSMEM_COLUMN_BLOCK, "-");
	if (error != 0)
		return error;

	/* Succeeded: the row is complete. */
	return 0;
}

/*
 * Fills the table: a row for each range, or one row for the total when
 * there is no range.  Also reports the sum of the sizes shown.
 *
 * Returns 0, or the errno value of the failure (EINVAL for a range whose end
 * is before its start).
 */
static int
lsmem_fill_table(
	struct lstable *table,
	const struct lsmem_range *ranges,
	size_t count,
	uint64_t total,
	uint64_t *online)
{
	char range_text[LSMEM_RANGE_TEXT_MAX];
	uint64_t size;
	size_t index;
	int error;

	/* Without a range, one row stands for all the memory. */
	if (count == 0U) {
		error = lsmem_add_row(table, "-", total);
		if (error != 0)
			return error;

		*online = total;

		/* Succeeded: the single row of the total is in. */
		return 0;
	}

	/* Adds a row for each range and sums their sizes. */
	*online = 0U;
	for (index = 0U; index < count; index++) {
		/* Refuses a range that ends before it starts. */
		if (ranges[index].end < ranges[index].start)
			return EINVAL;

		size = ranges[index].end - ranges[index].start + 1U;
		snprintf(range_text,
			 sizeof(range_text),
			 "0x%016llx-0x%016llx",
			 (unsigned long long)ranges[index].start,
			 (unsigned long long)ranges[index].end);

		error = lsmem_add_row(table, range_text, size);
		if (error != 0)
			return error;

		*online += size;
	}

	/* Succeeded: every range has its row. */
	return 0;
}

/*
 * Writes one line of the summary: the heading, then the size right-aligned.
 *
 * Returns 0, or the errno value of the failure.
 */
static int
lsmem_print_summary_line(
	FILE *out,
	const char *heading,
	uint64_t bytes,
	unsigned int flags)
{
	char text[LSTABLE_SIZE_TEXT_MAX];
	int error;
	int written;

	/* Writes the size as a count of bytes, or in the short form. */
	if ((flags & LSTABLE_BYTES) != 0U) {
		snprintf(text, sizeof(text), "%llu", (unsigned long long)bytes);
	} else {
		error = lstable_format_size(bytes, text, sizeof(text));
		if (error != 0)
			return error;
	}

	/* Writes the line. */
	written = fprintf(out,
			  "%-*s%*s\n",
			  LSMEM_SUMMARY_HEADING_WIDTH,
			  heading,
			  LSMEM_SUMMARY_VALUE_WIDTH,
			  text);
	if (written < 0)
		return EIO;

	/* Succeeded: the line is written. */
	return 0;
}

/*
 * Writes the summary: the memory that is online and the memory that is
 * offline.  Nothing is ever offline because there is no hotplug.
 *
 * Returns 0, or the errno value of the failure (EIO when the stream
 * reports an error).
 */
static int
lsmem_print_summary(
	FILE *out,
	uint64_t online,
	unsigned int flags)
{
	int error;
	int status;

	/* Writes the memory in use. */
	error = lsmem_print_summary_line(out, "Total online memory:", online, flags);
	if (error != 0)
		return error;

	/* Writes the memory taken offline, which is none. */
	error = lsmem_print_summary_line(out, "Total offline memory:", 0U, flags);
	if (error != 0)
		return error;

	/* Pushes the text out so that a failed write is seen here. */
	status = fflush(out);
	if (status != 0)
		return EIO;

	/* Succeeded: the summary is written. */
	return 0;
}
