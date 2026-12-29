/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lslocks command: lists active advisory record and flock locks held
 * by processes, coalescing shared open file descriptions across forks.
 */

#include <sys/ioctl.h>

#include "userland/base/common/command.h"
#include "userland/base/common/lstable.h"
#include "userland/base/common/procfile.h"

#include <errno.h>
#include <getopt.h>
#include <limits.h>
#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

/* Initial capacity for dynamic PID, group, and holder arrays. */
#define LSLOCKS_FIRST_CAPACITY	16U

/* Buffer sizes for formatted text cells. */
#define LSLOCKS_COMMAND_TEXT_MAX	264U
#define LSLOCKS_PATH_TEXT_MAX		1024U
#define LSLOCKS_DEV_TEXT_MAX		32U
#define LSLOCKS_MODE_TEXT_MAX		16U

/* How command-line parsing finished. */
enum lslocks_parse_result {
	LSLOCKS_PARSE_OK = 0,
	LSLOCKS_PARSE_HELP,
	LSLOCKS_PARSE_LIST_COLUMNS,
	LSLOCKS_PARSE_ERROR
};

/*
 * Columns supported by lslocks.
 */
enum lslocks_column {
	LSLOCKS_COLUMN_COMMAND = 0,
	LSLOCKS_COLUMN_PID,
	LSLOCKS_COLUMN_TYPE,
	LSLOCKS_COLUMN_SIZE,
	LSLOCKS_COLUMN_MODE,
	LSLOCKS_COLUMN_M,
	LSLOCKS_COLUMN_START,
	LSLOCKS_COLUMN_END,
	LSLOCKS_COLUMN_PATH,
	LSLOCKS_COLUMN_HOLDERS,
	LSLOCKS_COLUMN_INODE,
	LSLOCKS_COLUMN_DEV,
	LSLOCKS_COLUMN_COUNT
};

/*
 * Parsed options for one lslocks invocation.
 */
struct lslocks_options {
	int32_t *pids;
	size_t pid_count;
	size_t pid_capacity;
	unsigned int format;
	unsigned int flags;
	int format_chosen;
};

/*
 * One coalesced lock row.  Locks with nonzero description that share the
 * same description, kind, type, range, and file are merged into one group
 * with the lowest holder PID as the primary PID and all PIDs in holders.
 */
struct lslocks_group {
	struct process_info primary_process;
	struct system_process_lock lock;
	int32_t *holders;
	size_t holder_count;
	size_t holder_capacity;
};

/*
 * Growable list of coalesced lock groups.
 */
struct lslocks_group_list {
	struct lslocks_group *items;
	size_t count;
	size_t capacity;
};

/*
 * Column metadata registered with lstable for formatting and -l output.
 */
static const struct lstable_column lslocks_columns[LSLOCKS_COLUMN_COUNT] = {
	{ "COMMAND", "command of the lowest-PID holder", LSTABLE_COLUMN_DEFAULT },
	{ "PID", "lowest process ID holding the lock", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "TYPE", "type of lock (POSIX, OFDLCK, FLOCK)", LSTABLE_COLUMN_DEFAULT },
	{ "SIZE", "size of the locked file", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "MODE", "lock mode (READ, WRITE, * for waiters)", LSTABLE_COLUMN_DEFAULT },
	{ "M", "mandatory lock indicator (always 0)", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "START", "start offset of the lock", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "END", "end offset of the lock (0 for EOF)", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "PATH", "path of the locked file", LSTABLE_COLUMN_DEFAULT },
	{ "HOLDERS", "comma-separated PIDs holding the lock", 0 },
	{ "INODE", "inode number", LSTABLE_COLUMN_RIGHT },
	{ "DEV", "device major:minor", 0 }
};

/*
 * Long options accepted by getopt_long.
 */
static const struct option lslocks_long_options[] = {
	{ "bytes", no_argument, NULL, 'b' },
	{ "json", no_argument, NULL, 'J' },
	{ "list-columns", no_argument, NULL, 'l' },
	{ "noheadings", no_argument, NULL, 'n' },
	{ "output", required_argument, NULL, 'o' },
	{ "output-all", no_argument, NULL, 'O' },
	{ "pairs", no_argument, NULL, 'P' },
	{ "pid", required_argument, NULL, 'p' },
	{ "raw", no_argument, NULL, 'r' },
	{ "notruncate", no_argument, NULL, 'u' },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 }
};

static int lslocks_run(int argc, char **argv, const struct procfile_source *source, FILE *out, FILE *err);
static void lslocks_usage(FILE *out);
static void lslocks_options_free(struct lslocks_options *options);
static void lslocks_group_list_free(struct lslocks_group_list *groups);
static enum lslocks_parse_result lslocks_parse_args(int argc, char **argv, struct lstable *table, struct lslocks_options *options, FILE *err);
static int lslocks_choose_format(struct lslocks_options *options, unsigned int format, FILE *err);
static int lslocks_add_pid_list(struct lslocks_options *options, const char *list, FILE *err);
static int lslocks_coalesce_locks(const struct procfile_lock_list *list, struct lslocks_group_list *groups);
static size_t lslocks_find_shared_group(const struct lslocks_group_list *groups, const struct system_process_lock *lock);
static int lslocks_group_add_holder(struct lslocks_group *group, int32_t pid);
static int lslocks_populate_table(struct lstable *table, const struct lslocks_group_list *groups, const struct lslocks_options *options);
static int lslocks_fill_row(struct lstable_row *row, const struct lslocks_group *group, const struct lslocks_options *options);
static int lslocks_format_holders(const struct lslocks_group *group, char **out_text);
static const char *lslocks_type_name(uint32_t kind);
static void lslocks_format_mode(uint32_t type, uint32_t flags, char *out, size_t size);
static void lslocks_format_text(const char *text, unsigned int format, char *out, size_t size);
static void lslocks_escape_aligned(const char *text, char *out, size_t size);

/*
 * Lists active locks matching command-line options.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Uses the environment locale for UTF-8 and error text handling. */
	setlocale(LC_ALL, "");

	/* Executes lslocks against the real /dev/system device. */
	status = lslocks_run(argc, argv, NULL, stdout, stderr);

	/* Reports exit status to the caller. */
	return status;
}

/* Runs lslocks with an optional test source and explicit output/error streams. */
static int
lslocks_run(
	int argc,
	char **argv,
	const struct procfile_source *source,
	FILE *out,
	FILE *err)
{
	struct lstable *table;
	struct lslocks_options options;
	struct procfile_source system_source;
	const struct procfile_source *active_source;
	struct procfile_filter filter;
	struct procfile_lock_list lock_list;
	struct lslocks_group_list groups;
	enum lslocks_parse_result parsed;
	int system_fd;
	int error;
	int flushed;
	int failed;
	int exit_status;

	memset(&options, 0, sizeof(options));
	memset(&filter, 0, sizeof(filter));
	memset(&lock_list, 0, sizeof(lock_list));
	memset(&groups, 0, sizeof(groups));
	system_fd = -1;
	exit_status = 1;

	/* Creates the output table with the locks JSON root name. */
	table = lstable_create(lslocks_columns, LSLOCKS_COLUMN_COUNT, "locks");
	if (table == NULL) {
		fprintf(err, "lslocks: out of memory\n");
		return 1;
	}

	/* Parses command-line options and column selections. */
	parsed = lslocks_parse_args(argc, argv, table, &options, err);
	if (parsed == LSLOCKS_PARSE_ERROR)
		goto cleanup;

	/* Prints column descriptions for -l and exits cleanly. */
	if (parsed == LSLOCKS_PARSE_LIST_COLUMNS) {
		error = lstable_list_columns(table, out);
		if (error != 0) {
			fprintf(err, "lslocks: write error\n");
			goto cleanup;
		}
		flushed = fflush(out);
		failed = ferror(out);
		if (flushed != 0 || failed != 0) {
			fprintf(err, "lslocks: write error\n");
			goto cleanup;
		}
		exit_status = 0;
		goto cleanup;
	}

	/* Prints usage and supported columns for -h and exits cleanly. */
	if (parsed == LSLOCKS_PARSE_HELP) {
		lslocks_usage(out);
		fprintf(out, "\nColumns:\n");
		error = lstable_list_columns(table, out);
		if (error != 0) {
			fprintf(err, "lslocks: write error\n");
			goto cleanup;
		}
		flushed = fflush(out);
		failed = ferror(out);
		if (flushed != 0 || failed != 0) {
			fprintf(err, "lslocks: write error\n");
			goto cleanup;
		}
		exit_status = 0;
		goto cleanup;
	}

	/* Configures the chosen table output format and flags. */
	error = lstable_set_format(table, options.format, options.flags);
	if (error != 0) {
		fprintf(err, "lslocks: cannot set output format\n");
		goto cleanup;
	}

	/* Opens /dev/system unless the caller supplied a test source. */
	if (source != NULL) {
		active_source = source;
	} else {
		error = procfile_open_system_source(&system_source, &system_fd);
		if (error != 0) {
			fprintf(err, "lslocks: /dev/system: %s\n", strerror(error));
			goto cleanup;
		}
		active_source = &system_source;
	}

	/* Collects held locks for selected PIDs. */
	filter.pids = options.pids;
	filter.pid_count = options.pid_count;
	error = procfile_collect_locks(active_source, &filter, &lock_list);
	if (error != 0) {
		if (lock_list.limit_exceeded == PROCFILE_LIMIT_PROCESS_FDS) {
			fprintf(err, "lslocks: process lock limit exceeded\n");
		} else if (lock_list.limit_exceeded == PROCFILE_LIMIT_TOTAL_RECORDS) {
			fprintf(err, "lslocks: total record limit exceeded\n");
		} else {
			fprintf(err, "lslocks: %s\n", strerror(error));
		}
		goto cleanup;
	}

	/* Coalesces locks shared across forks by open file description ID. */
	error = lslocks_coalesce_locks(&lock_list, &groups);
	if (error != 0) {
		fprintf(err, "lslocks: %s\n", strerror(error));
		goto cleanup;
	}

	/* Populates the output table from the coalesced lock groups. */
	error = lslocks_populate_table(table, &groups, &options);
	if (error != 0) {
		fprintf(err, "lslocks: %s\n", strerror(error));
		goto cleanup;
	}

	/* Prints the table and verifies stream completion. */
	error = lstable_print(table, out);
	if (error != 0) {
		fprintf(err, "lslocks: write error\n");
		goto cleanup;
	}

	flushed = fflush(out);
	failed = ferror(out);
	if (flushed != 0 || failed != 0) {
		fprintf(err, "lslocks: write error\n");
		goto cleanup;
	}

	exit_status = 0;

cleanup:
	/* Releases groups, lock list, PID filter, /dev/system fd, and table. */
	lslocks_group_list_free(&groups);
	procfile_lock_list_free(&lock_list);
	procfile_close_system_source(&system_fd);
	lslocks_options_free(&options);
	lstable_destroy(table);

	/* Reports completion status. */
	return exit_status;
}

/* Writes usage synopsis to out. */
static void
lslocks_usage(
	FILE *out)
{
	fprintf(out,
		"usage: lslocks [-b] [-J | -P | -r] [-l] [-n] [-o LIST] [-O] [-p PID] [-u] [-h]\n");
}

/* Frees arrays owned by options. */
static void
lslocks_options_free(
	struct lslocks_options *options)
{
	free(options->pids);
	memset(options, 0, sizeof(*options));
}

/* Frees all coalesced lock groups and their holder arrays. */
static void
lslocks_group_list_free(
	struct lslocks_group_list *groups)
{
	size_t index;

	/* Releases each group's holder PID list. */
	for (index = 0U; index < groups->count; index++)
		free(groups->items[index].holders);

	free(groups->items);
	memset(groups, 0, sizeof(*groups));
}

/* Parses options and updates table column selection. */
static enum lslocks_parse_result
lslocks_parse_args(
	int argc,
	char **argv,
	struct lstable *table,
	struct lslocks_options *options,
	FILE *err)
{
	char unknown[LSTABLE_NAME_MAX];
	int option;
	int error;

	options->format = LSTABLE_FORMAT_ALIGNED;
	options->flags = 0U;
	options->format_chosen = 0;

	/* Resets getopt state so repeated invocations in tests start cleanly. */
	optind = 1;
	opterr = 0;

	/* Scans every command-line option. */
	for (;;) {
		option = getopt_long(argc, argv, "bJlno:OPp:ruh", lslocks_long_options, NULL);
		if (option == -1)
			break;

		/* Applies each recognized option. */
		switch (option) {
		case 'b':
			options->flags |= LSTABLE_BYTES;
			break;
		case 'J':
			error = lslocks_choose_format(options, LSTABLE_FORMAT_JSON, err);
			if (error != 0)
				return LSLOCKS_PARSE_ERROR;
			break;
		case 'l':
			return LSLOCKS_PARSE_LIST_COLUMNS;
		case 'n':
			options->flags |= LSTABLE_NO_HEADINGS;
			break;
		case 'O':
			error = lstable_select_all(table);
			if (error != 0) {
				fprintf(err, "lslocks: cannot select all columns\n");
				return LSLOCKS_PARSE_ERROR;
			}
			break;
		case 'o':
			error = lstable_select(table, optarg, unknown, sizeof(unknown));
			if (error != 0) {
				if (unknown[0] != '\0')
					fprintf(err, "lslocks: unknown column: %s\n", unknown);
				else
					fprintf(err, "lslocks: invalid column list: %s\n", optarg);
				return LSLOCKS_PARSE_ERROR;
			}
			break;
		case 'P':
			error = lslocks_choose_format(options, LSTABLE_FORMAT_PAIRS, err);
			if (error != 0)
				return LSLOCKS_PARSE_ERROR;
			break;
		case 'p':
			error = lslocks_add_pid_list(options, optarg, err);
			if (error != 0)
				return LSLOCKS_PARSE_ERROR;
			break;
		case 'r':
			error = lslocks_choose_format(options, LSTABLE_FORMAT_RAW, err);
			if (error != 0)
				return LSLOCKS_PARSE_ERROR;
			break;
		case 'u':
			/* Columns are never truncated by default. */
			break;
		case 'h':
			return LSLOCKS_PARSE_HELP;
		default:
			fprintf(err, "lslocks: invalid option\n");
			return LSLOCKS_PARSE_ERROR;
		}
	}

	/* Rejects unexpected positional arguments. */
	if (optind < argc) {
		fprintf(err, "lslocks: unexpected argument: %s\n", argv[optind]);
		return LSLOCKS_PARSE_ERROR;
	}

	/* Succeeded. */
	return LSLOCKS_PARSE_OK;
}

/* Rejects mutually exclusive output formats (-J, -P, -r). */
static int
lslocks_choose_format(
	struct lslocks_options *options,
	unsigned int format,
	FILE *err)
{
	if (options->format_chosen != 0 && options->format != format) {
		fprintf(err, "lslocks: -J, -P, and -r are mutually exclusive\n");
		return EINVAL;
	}

	options->format = format;
	options->format_chosen = 1;

	/* Succeeded. */
	return 0;
}

/* Parses a comma-separated list of PIDs into options->pids. */
static int
lslocks_add_pid_list(
	struct lslocks_options *options,
	const char *list,
	FILE *err)
{
	const char *cursor;
	char *end;
	long parsed;
	int32_t *grown;
	size_t capacity;

	if (list == NULL || list[0] == '\0') {
		fprintf(err, "lslocks: empty PID list\n");
		return EINVAL;
	}

	cursor = list;

	/* Parses each comma-delimited positive PID. */
	while (*cursor != '\0') {
		if (*cursor == ',') {
			fprintf(err, "lslocks: invalid PID list: %s\n", list);
			return EINVAL;
		}

		errno = 0;
		parsed = strtol(cursor, &end, 10);
		if (errno != 0 || end == cursor || parsed <= 0 || parsed > INT32_MAX) {
			fprintf(err, "lslocks: invalid PID in list: %s\n", list);
			return EINVAL;
		}
		if (*end != '\0' && *end != ',') {
			fprintf(err, "lslocks: invalid PID in list: %s\n", list);
			return EINVAL;
		}

		if (options->pid_count == options->pid_capacity) {
			capacity = options->pid_capacity == 0U ?
				   LSLOCKS_FIRST_CAPACITY : options->pid_capacity * 2U;
			grown = realloc(options->pids, capacity * sizeof(*grown));
			if (grown == NULL) {
				fprintf(err, "lslocks: out of memory\n");
				return ENOMEM;
			}
			options->pids = grown;
			options->pid_capacity = capacity;
		}

		options->pids[options->pid_count] = (int32_t)parsed;
		options->pid_count++;

		if (*end == '\0')
			break;

		cursor = end + 1;
		if (*cursor == '\0') {
			fprintf(err, "lslocks: invalid PID list: %s\n", list);
			return EINVAL;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Groups locks sharing an open file description across processes into single rows. */
static int
lslocks_coalesce_locks(
	const struct procfile_lock_list *list,
	struct lslocks_group_list *groups)
{
	size_t index;
	size_t match;
	size_t capacity;
	struct lslocks_group *grown;
	struct lslocks_group *group;
	const struct procfile_lock_entry *entry;
	int error;

	/* Inspects every collected lock record in order. */
	for (index = 0U; index < list->count; index++) {
		entry = &list->entries[index];

		/* Looks for an existing group sharing the same open file description. */
		match = SIZE_MAX;
		if (entry->lock.description != 0ULL)
			match = lslocks_find_shared_group(groups, &entry->lock);

		if (match != SIZE_MAX) {
			group = &groups->items[match];
			group->lock.flags |= entry->lock.flags;
			if (group->lock.path[0] == '\0' && entry->lock.path[0] != '\0') {
				memcpy(group->lock.path,
				       entry->lock.path,
				       sizeof(group->lock.path));
			}

			/* Keeps the lowest holder PID and its command as the row identity. */
			if (entry->process.pid < group->primary_process.pid)
				group->primary_process = entry->process;

			error = lslocks_group_add_holder(group, entry->process.pid);
			if (error != 0)
				return error;
			continue;
		}

		/* Appends a new group for an unseen lock or POSIX lock. */
		if (groups->count == groups->capacity) {
			capacity = groups->capacity == 0U ?
				   LSLOCKS_FIRST_CAPACITY : groups->capacity * 2U;
			grown = realloc(groups->items, capacity * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			groups->items = grown;
			groups->capacity = capacity;
		}

		group = &groups->items[groups->count];
		memset(group, 0, sizeof(*group));
		group->primary_process = entry->process;
		group->lock = entry->lock;
		groups->count++;

		error = lslocks_group_add_holder(group, entry->process.pid);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Finds an existing group representing the same description-owned lock. */
static size_t
lslocks_find_shared_group(
	const struct lslocks_group_list *groups,
	const struct system_process_lock *lock)
{
	size_t index;
	const struct system_process_lock *existing;

	/* Matches locks with identical description ID, kind, mode, range, and file. */
	for (index = 0U; index < groups->count; index++) {
		existing = &groups->items[index].lock;
		if (existing->description == lock->description &&
		    existing->kind == lock->kind &&
		    existing->type == lock->type &&
		    existing->start == lock->start &&
		    existing->end == lock->end &&
		    existing->device == lock->device &&
		    existing->inode == lock->inode)
			return index;
	}

	/* Reports no matching group. */
	return SIZE_MAX;
}

/* Inserts pid into group->holders in ascending order without duplicates. */
static int
lslocks_group_add_holder(
	struct lslocks_group *group,
	int32_t pid)
{
	size_t pos;
	size_t capacity;
	int32_t *grown;

	/* Finds insertion position and exits early if pid is already recorded. */
	pos = 0U;
	while (pos < group->holder_count && group->holders[pos] < pid)
		pos++;

	if (pos < group->holder_count && group->holders[pos] == pid)
		return 0;

	if (group->holder_count == group->holder_capacity) {
		capacity = group->holder_capacity == 0U ?
			   LSLOCKS_FIRST_CAPACITY : group->holder_capacity * 2U;
		grown = realloc(group->holders, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		group->holders = grown;
		group->holder_capacity = capacity;
	}

	if (pos < group->holder_count) {
		memmove(&group->holders[pos + 1U],
			&group->holders[pos],
			(group->holder_count - pos) * sizeof(*group->holders));
	}
	group->holders[pos] = pid;
	group->holder_count++;

	/* Succeeded. */
	return 0;
}

/* Populates table rows from coalesced lock groups. */
static int
lslocks_populate_table(
	struct lstable *table,
	const struct lslocks_group_list *groups,
	const struct lslocks_options *options)
{
	struct lstable_row *row;
	size_t index;
	int error;

	/* Adds one row per coalesced lock group. */
	for (index = 0U; index < groups->count; index++) {
		row = lstable_add_row(table, NULL);
		if (row == NULL)
			return ENOMEM;

		error = lslocks_fill_row(row, &groups->items[index], options);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Fills all lslocks columns for one coalesced lock group. */
static int
lslocks_fill_row(
	struct lstable_row *row,
	const struct lslocks_group *group,
	const struct lslocks_options *options)
{
	char command_buf[LSLOCKS_COMMAND_TEXT_MAX];
	char mode_buf[LSLOCKS_MODE_TEXT_MAX];
	char path_buf[LSLOCKS_PATH_TEXT_MAX];
	char dev_buf[LSLOCKS_DEV_TEXT_MAX];
	char *holders_text;
	int64_t end_offset;
	int error;

	/* Sets COMMAND, PID, TYPE, and SIZE. */
	lslocks_format_text(group->primary_process.command,
			    options->format,
			    command_buf,
			    sizeof(command_buf));
	error = lstable_set_text(row, LSLOCKS_COLUMN_COMMAND, command_buf);
	if (error != 0)
		return error;

	error = lstable_set_number(row,
				   LSLOCKS_COLUMN_PID,
				   (uint64_t)(uint32_t)group->primary_process.pid);
	if (error != 0)
		return error;

	error = lstable_set_text(row,
				 LSLOCKS_COLUMN_TYPE,
				 lslocks_type_name(group->lock.kind));
	if (error != 0)
		return error;

	error = lstable_set_size(row, LSLOCKS_COLUMN_SIZE, group->lock.size);
	if (error != 0)
		return error;

	/* Sets MODE, M (always 0), START, END (0 when INT64_MAX), and PATH. */
	lslocks_format_mode(group->lock.type,
			    group->lock.flags,
			    mode_buf,
			    sizeof(mode_buf));
	error = lstable_set_text(row, LSLOCKS_COLUMN_MODE, mode_buf);
	if (error != 0)
		return error;

	error = lstable_set_number(row, LSLOCKS_COLUMN_M, 0ULL);
	if (error != 0)
		return error;

	error = lstable_set_signed(row, LSLOCKS_COLUMN_START, group->lock.start);
	if (error != 0)
		return error;

	end_offset = group->lock.end == INT64_MAX ? 0 : group->lock.end;
	error = lstable_set_signed(row, LSLOCKS_COLUMN_END, end_offset);
	if (error != 0)
		return error;

	lslocks_format_text(group->lock.path,
			    options->format,
			    path_buf,
			    sizeof(path_buf));
	error = lstable_set_text(row, LSLOCKS_COLUMN_PATH, path_buf);
	if (error != 0)
		return error;

	/* Sets HOLDERS, INODE, and DEV. */
	holders_text = NULL;
	error = lslocks_format_holders(group, &holders_text);
	if (error != 0)
		return error;
	if (holders_text != NULL) {
		error = lstable_set_text(row, LSLOCKS_COLUMN_HOLDERS, holders_text);
		free(holders_text);
		if (error != 0)
			return error;
	}

	if (group->lock.inode != 0ULL) {
		error = lstable_set_number(row, LSLOCKS_COLUMN_INODE, group->lock.inode);
		if (error != 0)
			return error;
	}

	if (group->lock.device != 0ULL) {
		snprintf(dev_buf,
			 sizeof(dev_buf),
			 "%u:%u",
			 (unsigned int)major((dev_t)group->lock.device),
			 (unsigned int)minor((dev_t)group->lock.device));
		error = lstable_set_text(row, LSLOCKS_COLUMN_DEV, dev_buf);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Formats all holder PIDs of a group as a comma-separated string. */
static int
lslocks_format_holders(
	const struct lslocks_group *group,
	char **out_text)
{
	size_t index;
	size_t capacity;
	size_t length;
	size_t needed;
	char *buffer;
	char *grown;
	char item[32];

	*out_text = NULL;
	if (group->holder_count == 0U)
		return 0;

	capacity = 64U;
	length = 0U;
	buffer = malloc(capacity);
	if (buffer == NULL)
		return ENOMEM;
	buffer[0] = '\0';

	/* Joins sorted holder PIDs with commas. */
	for (index = 0U; index < group->holder_count; index++) {
		if (index > 0U)
			snprintf(item, sizeof(item), ",%ld", (long)group->holders[index]);
		else
			snprintf(item, sizeof(item), "%ld", (long)group->holders[index]);

		needed = strlen(item) + 1U;
		if (length + needed > capacity) {
			while (length + needed > capacity)
				capacity *= 2U;
			grown = realloc(buffer, capacity);
			if (grown == NULL) {
				free(buffer);
				return ENOMEM;
			}
			buffer = grown;
		}

		memcpy(buffer + length, item, needed);
		length += needed - 1U;
	}

	*out_text = buffer;

	/* Succeeded. */
	return 0;
}

/* Maps kernel lock kind to POSIX, OFDLCK, or FLOCK. */
static const char *
lslocks_type_name(
	uint32_t kind)
{
	/* Translates lock kind constants to display labels. */
	switch (kind) {
	case KERN_SYSTEM_LOCK_POSIX:
		return "POSIX";
	case KERN_SYSTEM_LOCK_OFD:
		return "OFDLCK";
	case KERN_SYSTEM_LOCK_FLOCK:
		return "FLOCK";
	default:
		return "UNKNOWN";
	}
}

/* Formats READ or WRITE lock mode with a trailing '*' when waiters exist. */
static void
lslocks_format_mode(
	uint32_t type,
	uint32_t flags,
	char *out,
	size_t size)
{
	const char *base;
	const char *star;

	if (type == KERN_SYSTEM_LOCK_WRITE)
		base = "WRITE";
	else if (type == KERN_SYSTEM_LOCK_READ)
		base = "READ";
	else
		base = "UNKNOWN";

	star = (flags & KERN_SYSTEM_LOCK_WAITERS) != 0U ? "*" : "";
	snprintf(out, size, "%s%s", base, star);
}

/* Copies text directly for structured formats, or escapes control bytes for aligned output. */
static void
lslocks_format_text(
	const char *text,
	unsigned int format,
	char *out,
	size_t size)
{
	if (size == 0U)
		return;

	/* Lets lstable escape JSON, PAIRS, and RAW values without double-escaping. */
	if (format != LSTABLE_FORMAT_ALIGNED) {
		snprintf(out, size, "%s", text != NULL ? text : "");
		return;
	}

	lslocks_escape_aligned(text, out, size);
}

/* Escapes control bytes in text as \ooo octal sequences for aligned terminal output. */
static void
lslocks_escape_aligned(
	const char *text,
	char *out,
	size_t size)
{
	size_t pos;
	unsigned char ch;

	if (size == 0U)
		return;

	pos = 0U;

	/* Expands control characters so raw terminal escapes cannot reach aligned output. */
	while (text != NULL && *text != '\0' && pos + 1U < size) {
		ch = (unsigned char)*text;
		text++;

		if (ch < 0x20U || ch == 0x7fU) {
			if (pos + 4U >= size)
				break;
			out[pos++] = '\\';
			out[pos++] = (char)('0' + ((ch >> 6) & 0x7U));
			out[pos++] = (char)('0' + ((ch >> 3) & 0x7U));
			out[pos++] = (char)('0' + (ch & 0x7U));
		} else {
			out[pos++] = (char)ch;
		}
	}
	out[pos] = '\0';
}
