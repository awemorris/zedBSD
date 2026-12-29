/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lsfd command: lists open file descriptors, working and root
 * directories, and file-backed memory mappings held by processes.
 */

#include <sys/ioctl.h>

#include "userland/base/common/command.h"
#include "userland/base/common/lstable.h"
#include "userland/base/common/procfile.h"

#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <limits.h>
#include <locale.h>
#include <pwd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysmacros.h>
#include <sys/types.h>
#include <unistd.h>

/* Initial capacity for dynamic PID lists and UID cache entries. */
#define LSFD_FIRST_CAPACITY	16U

/* Initial stack capacity for pipe endpoint peer indices. */
#define LSFD_PEER_STACK_MAX	64U

/* Buffer sizes for formatted text cells. */
#define LSFD_USER_TEXT_MAX	64U
#define LSFD_COMMAND_TEXT_MAX	264U
#define LSFD_ASSOC_TEXT_MAX	32U
#define LSFD_DEV_TEXT_MAX	32U
#define LSFD_FLAGS_TEXT_MAX	96U
#define LSFD_NAME_TEXT_MAX	1088U
#define LSFD_INET_ADDR_MAX	64U

/* Target open_flags bits matching include/uapi/fcntl.h for host tests. */
#define LSFD_O_ASYNC		0x0040U
#define LSFD_O_APPEND		0x0800U
#define LSFD_O_NONBLOCK		0x2000U
#define LSFD_O_DSYNC		0x10000U
#define LSFD_O_SYNC		0x20000U
#define LSFD_O_DIRECT		0x100000U

#ifdef __ZEDBSD__
_Static_assert(O_ASYNC == LSFD_O_ASYNC, "O_ASYNC must match");
_Static_assert(O_APPEND == LSFD_O_APPEND, "O_APPEND must match");
_Static_assert(O_NONBLOCK == LSFD_O_NONBLOCK, "O_NONBLOCK must match");
_Static_assert(O_DSYNC == LSFD_O_DSYNC, "O_DSYNC must match");
_Static_assert(O_SYNC == LSFD_O_SYNC, "O_SYNC must match");
_Static_assert(O_DIRECT == LSFD_O_DIRECT, "O_DIRECT must match");
#endif

/* How command-line parsing finished. */
enum lsfd_parse_result {
	LSFD_PARSE_OK = 0,
	LSFD_PARSE_HELP,
	LSFD_PARSE_LIST_COLUMNS,
	LSFD_PARSE_ERROR
};

/*
 * Columns supported by lsfd.  The first ten match the default output
 * (MNTID does not exist on zedBSD and is replaced by DEV).
 */
enum lsfd_column {
	LSFD_COLUMN_COMMAND = 0,
	LSFD_COLUMN_PID,
	LSFD_COLUMN_USER,
	LSFD_COLUMN_ASSOC,
	LSFD_COLUMN_MODE,
	LSFD_COLUMN_TYPE,
	LSFD_COLUMN_SOURCE,
	LSFD_COLUMN_DEV,
	LSFD_COLUMN_INODE,
	LSFD_COLUMN_NAME,
	LSFD_COLUMN_FD,
	LSFD_COLUMN_FLAGS,
	LSFD_COLUMN_POS,
	LSFD_COLUMN_SIZE,
	LSFD_COLUMN_RDEV,
	LSFD_COLUMN_DELETED,
	LSFD_COLUMN_ENDPOINTS,
	LSFD_COLUMN_MAPLEN,
	LSFD_COLUMN_COUNT
};

/*
 * Parsed options for one lsfd invocation.
 */
struct lsfd_options {
	int32_t *pids;
	size_t pid_count;
	size_t pid_capacity;
	unsigned int format;
	unsigned int flags;
	int format_chosen;
};

/*
 * Cached numeric UID to user name mapping to avoid repeated passwd queries.
 */
struct lsfd_uid_cache_entry {
	uint32_t uid;
	char name[LSFD_USER_TEXT_MAX];
};

/*
 * Column metadata registered with lstable for formatting and -l output.
 */
static const struct lstable_column lsfd_columns[LSFD_COLUMN_COUNT] = {
	{ "COMMAND", "command of the process opening the file", LSTABLE_COLUMN_DEFAULT },
	{ "PID", "ID of the process opening the file", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "USER", "user of the process", LSTABLE_COLUMN_DEFAULT },
	{ "ASSOC", "association between file and process", LSTABLE_COLUMN_DEFAULT },
	{ "MODE", "access mode (rwx)", LSTABLE_COLUMN_DEFAULT },
	{ "TYPE", "file type", LSTABLE_COLUMN_DEFAULT },
	{ "SOURCE", "file system or kernel source", LSTABLE_COLUMN_DEFAULT },
	{ "DEV", "device major:minor", LSTABLE_COLUMN_DEFAULT },
	{ "INODE", "inode number", LSTABLE_COLUMN_DEFAULT | LSTABLE_COLUMN_RIGHT },
	{ "NAME", "name of the file", LSTABLE_COLUMN_DEFAULT },
	{ "FD", "file descriptor number", LSTABLE_COLUMN_RIGHT },
	{ "FLAGS", "open file flags", 0 },
	{ "POS", "file position", LSTABLE_COLUMN_RIGHT },
	{ "SIZE", "file size in bytes", LSTABLE_COLUMN_RIGHT },
	{ "RDEV", "device special major:minor", 0 },
	{ "DELETED", "reachability from file system", 0 },
	{ "ENDPOINTS", "IPC endpoints information", 0 },
	{ "MAPLEN", "length of file mapping in bytes", LSTABLE_COLUMN_RIGHT }
};

/*
 * Long options accepted by getopt_long.
 */
static const struct option lsfd_long_options[] = {
	{ "json", no_argument, NULL, 'J' },
	{ "list-columns", no_argument, NULL, 'l' },
	{ "noheadings", no_argument, NULL, 'n' },
	{ "output", required_argument, NULL, 'o' },
	{ "output-all", no_argument, NULL, 'O' },
	{ "pairs", no_argument, NULL, 'P' },
	{ "pid", required_argument, NULL, 'p' },
	{ "raw", no_argument, NULL, 'r' },
	{ "help", no_argument, NULL, 'h' },
	{ NULL, 0, NULL, 0 }
};

static int lsfd_run(int argc, char **argv, const struct procfile_source *source, FILE *out, FILE *err);
static void lsfd_usage(FILE *out);
static void lsfd_options_free(struct lsfd_options *options);
static enum lsfd_parse_result lsfd_parse_args(int argc, char **argv, struct lstable *table, struct lsfd_options *options, FILE *err);
static int lsfd_choose_format(struct lsfd_options *options, unsigned int format, FILE *err);
static int lsfd_add_pid_list(struct lsfd_options *options, const char *list, FILE *err);
static int lsfd_populate_table(struct lstable *table, const struct procfile_file_list *list, const struct lsfd_options *options);
static int lsfd_fill_row(struct lstable_row *row, const struct procfile_file_list *list, size_t entry_index, const struct lsfd_options *options, struct lsfd_uid_cache_entry **cache, size_t *cache_count, size_t *cache_capacity);
static void lsfd_lookup_user(uint32_t uid, struct lsfd_uid_cache_entry **cache, size_t *cache_count, size_t *cache_capacity, char *out, size_t size);
static void lsfd_escape_aligned(const char *text, char *out, size_t size);
static void lsfd_format_text(const char *text, unsigned int format, char *out, size_t size);
static void lsfd_format_assoc(const struct system_process_file *file, char *out, size_t size);
static void lsfd_format_mode(const struct system_process_file *file, char *out, size_t size);
static const char *lsfd_type_name(const struct system_process_file *file);
static int lsfd_format_source(const struct system_process_file *file, char *out, size_t size);
static int lsfd_format_flags(const struct system_process_file *file, char *out, size_t size);
static void lsfd_append_flag(char *out, size_t size, size_t *pos, const char *name);
static int lsfd_format_endpoints(const struct procfile_file_list *list, size_t entry_index, unsigned int format, char **out_text);
static char lsfd_access_letter(uint32_t open_flags);
static void lsfd_format_name(const struct system_process_file *file, unsigned int format, char *out, size_t size);
static void lsfd_format_ipv4(const uint8_t addr[4], char *out, size_t size);
static void lsfd_format_ipv6(const uint8_t addr[16], char *out, size_t size);
static const char *lsfd_tcp_state_name(uint32_t state);

/*
 * Lists file descriptors, directories, and mappings matching command-line options.
 */
int
main(
	int argc,
	char **argv)
{
	int status;

	/* Uses the environment locale for passwd and UTF-8 handling. */
	setlocale(LC_ALL, "");

	/* Executes lsfd against the real /dev/system device. */
	status = lsfd_run(argc, argv, NULL, stdout, stderr);

	/* Reports exit status to the caller. */
	return status;
}

/* Runs lsfd with an optional test source and explicit output/error streams. */
static int
lsfd_run(
	int argc,
	char **argv,
	const struct procfile_source *source,
	FILE *out,
	FILE *err)
{
	struct lstable *table;
	struct lsfd_options options;
	struct procfile_source system_source;
	const struct procfile_source *active_source;
	struct procfile_filter filter;
	struct procfile_file_list list;
	enum lsfd_parse_result parsed;
	int system_fd;
	int error;
	int flushed;
	int failed;
	int exit_status;

	memset(&options, 0, sizeof(options));
	memset(&filter, 0, sizeof(filter));
	memset(&list, 0, sizeof(list));
	system_fd = -1;
	exit_status = 1;

	/* Creates the output table with the lsfd JSON root name. */
	table = lstable_create(lsfd_columns, LSFD_COLUMN_COUNT, "lsfd");
	if (table == NULL) {
		fprintf(err, "lsfd: out of memory\n");
		return 1;
	}

	/* Parses command-line options and column selections. */
	parsed = lsfd_parse_args(argc, argv, table, &options, err);
	if (parsed == LSFD_PARSE_ERROR)
		goto cleanup;

	/* Prints column descriptions for -l and exits cleanly. */
	if (parsed == LSFD_PARSE_LIST_COLUMNS) {
		error = lstable_list_columns(table, out);
		if (error != 0) {
			fprintf(err, "lsfd: write error\n");
			goto cleanup;
		}
		flushed = fflush(out);
		failed = ferror(out);
		if (flushed != 0 || failed != 0) {
			fprintf(err, "lsfd: write error\n");
			goto cleanup;
		}
		exit_status = 0;
		goto cleanup;
	}

	/* Prints usage and supported columns for -h and exits cleanly. */
	if (parsed == LSFD_PARSE_HELP) {
		lsfd_usage(out);
		fprintf(out, "\nColumns:\n");
		error = lstable_list_columns(table, out);
		if (error != 0) {
			fprintf(err, "lsfd: write error\n");
			goto cleanup;
		}
		flushed = fflush(out);
		failed = ferror(out);
		if (flushed != 0 || failed != 0) {
			fprintf(err, "lsfd: write error\n");
			goto cleanup;
		}
		exit_status = 0;
		goto cleanup;
	}

	/* Configures the chosen table output format and flags. */
	error = lstable_set_format(table, options.format, options.flags);
	if (error != 0) {
		fprintf(err, "lsfd: cannot set output format\n");
		goto cleanup;
	}

	/* Opens /dev/system unless the caller supplied a test source. */
	if (source != NULL) {
		active_source = source;
	} else {
		error = procfile_open_system_source(&system_source, &system_fd);
		if (error != 0) {
			fprintf(err, "lsfd: /dev/system: %s\n", strerror(error));
			goto cleanup;
		}
		active_source = &system_source;
	}

	/* Collects open files, directories, and mappings for selected PIDs. */
	filter.pids = options.pids;
	filter.pid_count = options.pid_count;
	error = procfile_collect_files(active_source, &filter, &list);
	if (error != 0) {
		if (list.limit_exceeded == PROCFILE_LIMIT_PROCESS_FDS) {
			fprintf(err, "lsfd: process descriptor limit exceeded\n");
		} else if (list.limit_exceeded == PROCFILE_LIMIT_TOTAL_RECORDS) {
			fprintf(err, "lsfd: total record limit exceeded\n");
		} else {
			fprintf(err, "lsfd: %s\n", strerror(error));
		}
		goto cleanup;
	}

	/* Fills one table row per collected file record. */
	error = lsfd_populate_table(table, &list, &options);
	if (error != 0) {
		fprintf(err, "lsfd: %s\n", strerror(error));
		goto cleanup;
	}

	/* Prints the table and verifies stream completion. */
	error = lstable_print(table, out);
	if (error != 0) {
		fprintf(err, "lsfd: write error\n");
		goto cleanup;
	}

	flushed = fflush(out);
	failed = ferror(out);
	if (flushed != 0 || failed != 0) {
		fprintf(err, "lsfd: write error\n");
		goto cleanup;
	}

	exit_status = 0;

cleanup:
	/* Releases table, collected records, PID array, and /dev/system handle. */
	procfile_file_list_free(&list);
	procfile_close_system_source(&system_fd);
	lsfd_options_free(&options);
	lstable_destroy(table);

	/* Reports completion status. */
	return exit_status;
}

/* Writes usage synopsis to out. */
static void
lsfd_usage(
	FILE *out)
{
	fprintf(out,
		"usage: lsfd [-J | -P | -r] [-l] [-n] [-o LIST] [-O] [-p PID] [-h]\n");
}

/* Frees arrays owned by options. */
static void
lsfd_options_free(
	struct lsfd_options *options)
{
	free(options->pids);
	memset(options, 0, sizeof(*options));
}

/* Parses options and updates table column selection. */
static enum lsfd_parse_result
lsfd_parse_args(
	int argc,
	char **argv,
	struct lstable *table,
	struct lsfd_options *options,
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
		option = getopt_long(argc, argv, "JlnOo:Pp:rh", lsfd_long_options, NULL);
		if (option == -1)
			break;

		/* Applies each recognized option. */
		switch (option) {
		case 'J':
			error = lsfd_choose_format(options, LSTABLE_FORMAT_JSON, err);
			if (error != 0)
				return LSFD_PARSE_ERROR;
			break;
		case 'l':
			return LSFD_PARSE_LIST_COLUMNS;
		case 'n':
			options->flags |= LSTABLE_NO_HEADINGS;
			break;
		case 'O':
			error = lstable_select_all(table);
			if (error != 0) {
				fprintf(err, "lsfd: cannot select all columns\n");
				return LSFD_PARSE_ERROR;
			}
			break;
		case 'o':
			error = lstable_select(table, optarg, unknown, sizeof(unknown));
			if (error != 0) {
				if (unknown[0] != '\0')
					fprintf(err, "lsfd: unknown column: %s\n", unknown);
				else
					fprintf(err, "lsfd: invalid column list: %s\n", optarg);
				return LSFD_PARSE_ERROR;
			}
			break;
		case 'P':
			error = lsfd_choose_format(options, LSTABLE_FORMAT_PAIRS, err);
			if (error != 0)
				return LSFD_PARSE_ERROR;
			break;
		case 'p':
			error = lsfd_add_pid_list(options, optarg, err);
			if (error != 0)
				return LSFD_PARSE_ERROR;
			break;
		case 'r':
			error = lsfd_choose_format(options, LSTABLE_FORMAT_RAW, err);
			if (error != 0)
				return LSFD_PARSE_ERROR;
			break;
		case 'h':
			return LSFD_PARSE_HELP;
		default:
			fprintf(err, "lsfd: invalid option\n");
			return LSFD_PARSE_ERROR;
		}
	}

	/* Rejects unexpected positional arguments. */
	if (optind < argc) {
		fprintf(err, "lsfd: unexpected argument: %s\n", argv[optind]);
		return LSFD_PARSE_ERROR;
	}

	/* Succeeded. */
	return LSFD_PARSE_OK;
}

/* Rejects mutually exclusive output formats (-J, -P, -r). */
static int
lsfd_choose_format(
	struct lsfd_options *options,
	unsigned int format,
	FILE *err)
{
	/* Allows repeating the same format option without failing. */
	if (options->format_chosen != 0 && options->format != format) {
		fprintf(err, "lsfd: -J, -P, and -r are mutually exclusive\n");
		return EINVAL;
	}

	options->format = format;
	options->format_chosen = 1;

	/* Succeeded. */
	return 0;
}

/* Parses a comma-separated list of PIDs into options->pids. */
static int
lsfd_add_pid_list(
	struct lsfd_options *options,
	const char *list,
	FILE *err)
{
	const char *cursor;
	char *end;
	long parsed;
	int32_t *grown;
	size_t capacity;

	if (list == NULL || list[0] == '\0') {
		fprintf(err, "lsfd: empty PID list\n");
		return EINVAL;
	}

	cursor = list;

	/* Parses each comma-delimited positive PID. */
	while (*cursor != '\0') {
		if (*cursor == ',') {
			fprintf(err, "lsfd: invalid PID list: %s\n", list);
			return EINVAL;
		}

		errno = 0;
		parsed = strtol(cursor, &end, 10);
		if (errno != 0 || end == cursor || parsed <= 0 || parsed > INT32_MAX) {
			fprintf(err, "lsfd: invalid PID in list: %s\n", list);
			return EINVAL;
		}
		if (*end != '\0' && *end != ',') {
			fprintf(err, "lsfd: invalid PID in list: %s\n", list);
			return EINVAL;
		}

		if (options->pid_count == options->pid_capacity) {
			capacity = options->pid_capacity == 0U ?
				   LSFD_FIRST_CAPACITY : options->pid_capacity * 2U;
			grown = realloc(options->pids, capacity * sizeof(*grown));
			if (grown == NULL) {
				fprintf(err, "lsfd: out of memory\n");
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
			fprintf(err, "lsfd: invalid PID list: %s\n", list);
			return EINVAL;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Adds all collected entries to table. */
static int
lsfd_populate_table(
	struct lstable *table,
	const struct procfile_file_list *list,
	const struct lsfd_options *options)
{
	struct lsfd_uid_cache_entry *uid_cache;
	struct lstable_row *row;
	size_t uid_cache_count;
	size_t uid_cache_capacity;
	size_t index;
	int error;

	uid_cache = NULL;
	uid_cache_count = 0U;
	uid_cache_capacity = 0U;

	/* Appends one table row for every collected entry. */
	for (index = 0U; index < list->count; index++) {
		row = lstable_add_row(table, NULL);
		if (row == NULL) {
			free(uid_cache);
			return ENOMEM;
		}

		error = lsfd_fill_row(row,
				      list,
				      index,
				      options,
				      &uid_cache,
				      &uid_cache_count,
				      &uid_cache_capacity);
		if (error != 0) {
			free(uid_cache);
			return error;
		}
	}

	free(uid_cache);

	/* Succeeded. */
	return 0;
}

/* Populates all lsfd columns for one collected entry. */
static int
lsfd_fill_row(
	struct lstable_row *row,
	const struct procfile_file_list *list,
	size_t entry_index,
	const struct lsfd_options *options,
	struct lsfd_uid_cache_entry **cache,
	size_t *cache_count,
	size_t *cache_capacity)
{
	const struct procfile_file_entry *entry;
	const struct system_process_file *file;
	char command_buf[LSFD_COMMAND_TEXT_MAX];
	char user_buf[LSFD_USER_TEXT_MAX];
	char assoc_buf[LSFD_ASSOC_TEXT_MAX];
	char mode_buf[8];
	char source_buf[LSFD_DEV_TEXT_MAX];
	char dev_buf[LSFD_DEV_TEXT_MAX];
	char rdev_buf[LSFD_DEV_TEXT_MAX];
	char flags_buf[LSFD_FLAGS_TEXT_MAX];
	char name_buf[LSFD_NAME_TEXT_MAX];
	char *endpoints;
	int error;
	int has_source;
	int has_flags;

	entry = &list->entries[entry_index];
	file = &entry->file;

	/* Sets COMMAND, PID, and USER. */
	lsfd_format_text(entry->process.command,
			 options->format,
			 command_buf,
			 sizeof(command_buf));
	error = lstable_set_text(row, LSFD_COLUMN_COMMAND, command_buf);
	if (error != 0)
		return error;

	error = lstable_set_number(row, LSFD_COLUMN_PID, (uint64_t)(uint32_t)entry->process.pid);
	if (error != 0)
		return error;

	lsfd_lookup_user(entry->process.uid,
			 cache,
			 cache_count,
			 cache_capacity,
			 user_buf,
			 sizeof(user_buf));
	error = lstable_set_text(row, LSFD_COLUMN_USER, user_buf);
	if (error != 0)
		return error;

	/* Sets ASSOC, MODE, and TYPE. */
	lsfd_format_assoc(file, assoc_buf, sizeof(assoc_buf));
	error = lstable_set_text(row, LSFD_COLUMN_ASSOC, assoc_buf);
	if (error != 0)
		return error;

	lsfd_format_mode(file, mode_buf, sizeof(mode_buf));
	error = lstable_set_text(row, LSFD_COLUMN_MODE, mode_buf);
	if (error != 0)
		return error;

	error = lstable_set_text(row, LSFD_COLUMN_TYPE, lsfd_type_name(file));
	if (error != 0)
		return error;

	/* Sets SOURCE, DEV, and INODE. */
	has_source = lsfd_format_source(file, source_buf, sizeof(source_buf));
	if (has_source != 0) {
		error = lstable_set_text(row, LSFD_COLUMN_SOURCE, source_buf);
		if (error != 0)
			return error;
	}

	if (file->device != 0ULL) {
		snprintf(dev_buf,
			 sizeof(dev_buf),
			 "%u:%u",
			 (unsigned int)major((dev_t)file->device),
			 (unsigned int)minor((dev_t)file->device));
		error = lstable_set_text(row, LSFD_COLUMN_DEV, dev_buf);
		if (error != 0)
			return error;
	}

	if (file->inode != 0ULL) {
		error = lstable_set_number(row, LSFD_COLUMN_INODE, file->inode);
		if (error != 0)
			return error;
	}

	/* Sets NAME. */
	lsfd_format_name(file, options->format, name_buf, sizeof(name_buf));
	error = lstable_set_text(row, LSFD_COLUMN_NAME, name_buf);
	if (error != 0)
		return error;

	/* Sets descriptor-specific columns FD, FLAGS, and POS. */
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
		error = lstable_set_number(row, LSFD_COLUMN_FD, (uint64_t)(uint32_t)file->index);
		if (error != 0)
			return error;

		has_flags = lsfd_format_flags(file, flags_buf, sizeof(flags_buf));
		if (has_flags != 0) {
			error = lstable_set_text(row, LSFD_COLUMN_FLAGS, flags_buf);
			if (error != 0)
				return error;
		}

		if (file->offset >= 0) {
			error = lstable_set_number(row, LSFD_COLUMN_POS, (uint64_t)file->offset);
			if (error != 0)
				return error;
		}
	}

	/* Sets SIZE when the object carries a meaningful byte size. */
	if (file->kind == KERN_SYSTEM_FILE_KIND_REGULAR ||
	    file->kind == KERN_SYSTEM_FILE_KIND_DIRECTORY ||
	    file->kind == KERN_SYSTEM_FILE_KIND_FIFO ||
	    file->kind == KERN_SYSTEM_FILE_KIND_SYMLINK ||
	    file->slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		error = lstable_set_number(row, LSFD_COLUMN_SIZE, file->size);
		if (error != 0)
			return error;
	}

	/* Sets RDEV for character and block special files. */
	if (file->kind == KERN_SYSTEM_FILE_KIND_CHARACTER ||
	    file->kind == KERN_SYSTEM_FILE_KIND_BLOCK) {
		snprintf(rdev_buf,
			 sizeof(rdev_buf),
			 "%u:%u",
			 (unsigned int)major((dev_t)file->rdev),
			 (unsigned int)minor((dev_t)file->rdev));
		error = lstable_set_text(row, LSFD_COLUMN_RDEV, rdev_buf);
		if (error != 0)
			return error;
	}

	/* Sets DELETED status. */
	error = lstable_set_bool(row,
				 LSFD_COLUMN_DELETED,
				 (file->flags & KERN_SYSTEM_PROCESS_FILE_DELETED) != 0U);
	if (error != 0)
		return error;

	/* Sets MAPLEN for memory-mapped entries. */
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		error = lstable_set_number(row, LSFD_COLUMN_MAPLEN, entry->map_length);
		if (error != 0)
			return error;
	}

	/* Resolves pipe peer endpoints when requested or easy to compute. */
	if (file->kind == KERN_SYSTEM_FILE_KIND_PIPE) {
		endpoints = NULL;
		error = lsfd_format_endpoints(list, entry_index, options->format, &endpoints);
		if (error != 0)
			return error;
		if (endpoints != NULL) {
			error = lstable_set_text(row, LSFD_COLUMN_ENDPOINTS, endpoints);
			free(endpoints);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded. */
	return 0;
}

/* Resolves uid to a user name, caching each lookup by UID. */
static void
lsfd_lookup_user(
	uint32_t uid,
	struct lsfd_uid_cache_entry **cache,
	size_t *cache_count,
	size_t *cache_capacity,
	char *out,
	size_t size)
{
	size_t index;
	struct passwd *pw;
	struct lsfd_uid_cache_entry *grown;
	size_t capacity;
	char resolved[LSFD_USER_TEXT_MAX];

	/* Reuses a cached resolution when this UID was seen before. */
	for (index = 0U; index < *cache_count; index++) {
		if ((*cache)[index].uid == uid) {
			snprintf(out, size, "%s", (*cache)[index].name);
			return;
		}
	}

	pw = getpwuid((uid_t)uid);
	if (pw != NULL && pw->pw_name != NULL && pw->pw_name[0] != '\0')
		snprintf(resolved, sizeof(resolved), "%s", pw->pw_name);
	else
		snprintf(resolved, sizeof(resolved), "%lu", (unsigned long)uid);

	/* Stores the resolved name in the cache if allocation succeeds. */
	if (*cache_count == *cache_capacity) {
		capacity = *cache_capacity == 0U ? LSFD_FIRST_CAPACITY : *cache_capacity * 2U;
		grown = realloc(*cache, capacity * sizeof(*grown));
		if (grown != NULL) {
			*cache = grown;
			*cache_capacity = capacity;
		}
	}
	if (*cache_count < *cache_capacity) {
		(*cache)[*cache_count].uid = uid;
		snprintf((*cache)[*cache_count].name,
			 sizeof((*cache)[*cache_count].name),
			 "%s",
			 resolved);
		(*cache_count)++;
	}

	snprintf(out, size, "%s", resolved);
}

/* Escapes control bytes in text as \ooo octal sequences for aligned terminal output. */
static void
lsfd_escape_aligned(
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

/* Copies text directly for structured formats, or escapes control bytes for aligned output. */
static void
lsfd_format_text(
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

	lsfd_escape_aligned(text, out, size);
}

/* Formats the ASSOC column (cwd, rtd, exe, mem, or fd number). */
static void
lsfd_format_assoc(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_CWD) {
		snprintf(out, size, "cwd");
		return;
	}
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_ROOT) {
		snprintf(out, size, "rtd");
		return;
	}
	if (file->slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		if ((file->map_prot & PROCFILE_PROT_EXEC) != 0U)
			snprintf(out, size, "exe");
		else
			snprintf(out, size, "mem");
		return;
	}

	snprintf(out, size, "%d", (int)file->index);
}

/* Formats the MODE column as rwx-style access or protection letters. */
static void
lsfd_format_mode(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	unsigned int accmode;

	if (size < 4U)
		return;

	if (file->slot == KERN_SYSTEM_PROCESS_FILE_MAPPED) {
		out[0] = (file->map_prot & PROCFILE_PROT_READ) != 0U ? 'r' : '-';
		out[1] = (file->map_prot & PROCFILE_PROT_WRITE) != 0U ? 'w' : '-';
		out[2] = (file->map_prot & PROCFILE_PROT_EXEC) != 0U ? 'x' : '-';
		out[3] = '\0';
		return;
	}

	if (file->slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
		accmode = file->open_flags & PROCFILE_O_ACCMODE;
		if (accmode == PROCFILE_O_WRONLY)
			snprintf(out, size, "-w-");
		else if (accmode == PROCFILE_O_RDWR)
			snprintf(out, size, "rw-");
		else
			snprintf(out, size, "r--");
		return;
	}

	snprintf(out, size, "---");
}

/* Maps kernel file kind to the lsfd TYPE column string. */
static const char *
lsfd_type_name(
	const struct system_process_file *file)
{
	/* Selects the short file type label. */
	switch (file->kind) {
	case KERN_SYSTEM_FILE_KIND_REGULAR:
		return "REG";
	case KERN_SYSTEM_FILE_KIND_DIRECTORY:
		return "DIR";
	case KERN_SYSTEM_FILE_KIND_CHARACTER:
		return "CHR";
	case KERN_SYSTEM_FILE_KIND_BLOCK:
		return "BLK";
	case KERN_SYSTEM_FILE_KIND_FIFO:
		return "FIFO";
	case KERN_SYSTEM_FILE_KIND_SYMLINK:
		return "LNK";
	case KERN_SYSTEM_FILE_KIND_SOCKET:
		return "SOCK";
	case KERN_SYSTEM_FILE_KIND_PIPE:
		return "PIPE";
	case KERN_SYSTEM_FILE_KIND_HANDLE:
		return "HANDLE";
	default:
		return "UNKN";
	}
}

/* Formats the SOURCE column (pipefs, sockfs, handle, or major:minor). */
static int
lsfd_format_source(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	if (file->kind == KERN_SYSTEM_FILE_KIND_PIPE) {
		snprintf(out, size, "pipefs");
		return 1;
	}
	if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET) {
		snprintf(out, size, "sockfs");
		return 1;
	}
	if (file->kind == KERN_SYSTEM_FILE_KIND_HANDLE) {
		snprintf(out, size, "handle");
		return 1;
	}
	if (file->device != 0ULL) {
		snprintf(out,
			 size,
			 "%u:%u",
			 (unsigned int)major((dev_t)file->device),
			 (unsigned int)minor((dev_t)file->device));
		return 1;
	}

	out[0] = '\0';

	/* Reports that no source applies. */
	return 0;
}

/* Formats active open file and descriptor flags into comma-separated names. */
static int
lsfd_format_flags(
	const struct system_process_file *file,
	char *out,
	size_t size)
{
	size_t pos;

	out[0] = '\0';
	pos = 0U;

	if ((file->flags & KERN_SYSTEM_PROCESS_FILE_CLOEXEC) != 0U)
		lsfd_append_flag(out, size, &pos, "cloexec");
	if ((file->open_flags & LSFD_O_NONBLOCK) != 0U)
		lsfd_append_flag(out, size, &pos, "nonblock");
	if ((file->open_flags & LSFD_O_APPEND) != 0U)
		lsfd_append_flag(out, size, &pos, "append");
	if ((file->open_flags & LSFD_O_DSYNC) != 0U)
		lsfd_append_flag(out, size, &pos, "dsync");
	if ((file->open_flags & LSFD_O_SYNC) != 0U)
		lsfd_append_flag(out, size, &pos, "sync");
	if ((file->open_flags & LSFD_O_ASYNC) != 0U)
		lsfd_append_flag(out, size, &pos, "async");
	if ((file->open_flags & LSFD_O_DIRECT) != 0U)
		lsfd_append_flag(out, size, &pos, "direct");

	/* Reports whether any flag was formatted. */
	return pos != 0U ? 1 : 0;
}

/* Appends one flag name to a comma-separated buffer. */
static void
lsfd_append_flag(
	char *out,
	size_t size,
	size_t *pos,
	const char *name)
{
	int written;

	if (*pos + 1U >= size)
		return;

	if (*pos != 0U)
		written = snprintf(out + *pos, size - *pos, ",%s", name);
	else
		written = snprintf(out + *pos, size - *pos, "%s", name);

	if (written < 0 || (size_t)written >= size - *pos)
		*pos = size - 1U;
	else
		*pos += (size_t)written;
}

/* Builds the space-separated ENDPOINTS string for a pipe record. */
static int
lsfd_format_endpoints(
	const struct procfile_file_list *list,
	size_t entry_index,
	unsigned int format,
	char **out_text)
{
	size_t stack_peers[LSFD_PEER_STACK_MAX];
	size_t *peers;
	size_t peer_count;
	size_t idx;
	size_t capacity;
	size_t length;
	size_t needed;
	char *buffer;
	char *grown;
	char cmd_buf[LSFD_COMMAND_TEXT_MAX];
	char one[LSFD_COMMAND_TEXT_MAX + 64U];
	const struct procfile_file_entry *peer;

	*out_text = NULL;
	peers = stack_peers;
	peer_count = procfile_find_pipe_peers(list, entry_index, peers, LSFD_PEER_STACK_MAX);
	if (peer_count == 0U)
		return 0;

	/* Allocates a larger peer array if more than LSFD_PEER_STACK_MAX peers exist. */
	if (peer_count > LSFD_PEER_STACK_MAX) {
		peers = malloc(peer_count * sizeof(*peers));
		if (peers == NULL)
			return ENOMEM;
		peer_count = procfile_find_pipe_peers(list, entry_index, peers, peer_count);
	}

	capacity = 128U;
	length = 0U;
	buffer = malloc(capacity);
	if (buffer == NULL) {
		if (peers != stack_peers)
			free(peers);
		return ENOMEM;
	}
	buffer[0] = '\0';

	/* Formats each peer as PID,COMMAND,FDMODE separated by single spaces. */
	for (idx = 0U; idx < peer_count; idx++) {
		peer = &list->entries[peers[idx]];
		lsfd_format_text(peer->process.command,
				 format,
				 cmd_buf,
				 sizeof(cmd_buf));

		if (peer->file.slot == KERN_SYSTEM_PROCESS_FILE_DESCRIPTOR) {
			snprintf(one,
				 sizeof(one),
				 "%ld,%s,%d%c",
				 (long)peer->process.pid,
				 cmd_buf,
				 (int)peer->file.index,
				 lsfd_access_letter(peer->file.open_flags));
		} else {
			snprintf(one,
				 sizeof(one),
				 "%ld,%s,mem",
				 (long)peer->process.pid,
				 cmd_buf);
		}

		needed = strlen(one) + (length > 0U ? 1U : 0U) + 1U;
		if (length + needed > capacity) {
			while (length + needed > capacity)
				capacity *= 2U;
			grown = realloc(buffer, capacity);
			if (grown == NULL) {
				free(buffer);
				if (peers != stack_peers)
					free(peers);
				return ENOMEM;
			}
			buffer = grown;
		}

		if (length > 0U)
			buffer[length++] = ' ';
		memcpy(buffer + length, one, strlen(one) + 1U);
		length += strlen(one);
	}

	if (peers != stack_peers)
		free(peers);

	*out_text = buffer;

	/* Succeeded. */
	return 0;
}

/* Maps open_flags access mode bits to r, w, or u. */
static char
lsfd_access_letter(
	uint32_t open_flags)
{
	unsigned int accmode;

	accmode = open_flags & PROCFILE_O_ACCMODE;
	if (accmode == PROCFILE_O_WRONLY)
		return 'w';
	if (accmode == PROCFILE_O_RDWR)
		return 'u';

	/* Defaults to read access. */
	return 'r';
}

/* Formats the NAME column for paths, sockets, pipes, and kernel handles. */
static void
lsfd_format_name(
	const struct system_process_file *file,
	unsigned int format,
	char *out,
	size_t size)
{
	static const uint8_t zero_addr[16] = { 0 };
	char local_addr[LSFD_INET_ADDR_MAX + 4U];
	char remote_addr[LSFD_INET_ADDR_MAX + 4U];
	char raw_v6[LSFD_INET_ADDR_MAX];
	char text_buf[LSFD_NAME_TEXT_MAX - 16U];
	size_t addr_len;
	int is_tcp;
	int connected;

	/* Formats IPv4 and IPv6 sockets with local/remote addresses and TCP state. */
	if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET &&
	    (file->socket_family == PROCFILE_AF_INET ||
	     file->socket_family == PROCFILE_AF_INET6)) {
		addr_len = file->socket_family == PROCFILE_AF_INET ? 4U : 16U;
		connected = file->remote_port != 0U ||
			    memcmp(file->remote_address, zero_addr, addr_len) != 0;

		if (file->socket_family == PROCFILE_AF_INET) {
			lsfd_format_ipv4(file->local_address, local_addr, sizeof(local_addr));
			if (connected)
				lsfd_format_ipv4(file->remote_address, remote_addr, sizeof(remote_addr));
		} else {
			lsfd_format_ipv6(file->local_address, raw_v6, sizeof(raw_v6));
			snprintf(local_addr, sizeof(local_addr), "[%s]", raw_v6);
			if (connected) {
				lsfd_format_ipv6(file->remote_address, raw_v6, sizeof(raw_v6));
				snprintf(remote_addr, sizeof(remote_addr), "[%s]", raw_v6);
			}
		}

		is_tcp = file->socket_type == PROCFILE_SOCK_STREAM &&
			 (file->socket_protocol == 0U ||
			  file->socket_protocol == PROCFILE_IPPROTO_TCP);

		if (connected && is_tcp) {
			snprintf(out,
				 size,
				 "%s:%u->%s:%u (%s)",
				 local_addr,
				 (unsigned int)file->local_port,
				 remote_addr,
				 (unsigned int)file->remote_port,
				 lsfd_tcp_state_name(file->socket_state));
		} else if (connected) {
			snprintf(out,
				 size,
				 "%s:%u->%s:%u",
				 local_addr,
				 (unsigned int)file->local_port,
				 remote_addr,
				 (unsigned int)file->remote_port);
		} else if (is_tcp) {
			snprintf(out,
				 size,
				 "%s:%u (%s)",
				 local_addr,
				 (unsigned int)file->local_port,
				 lsfd_tcp_state_name(file->socket_state));
		} else {
			snprintf(out,
				 size,
				 "%s:%u",
				 local_addr,
				 (unsigned int)file->local_port);
		}
		return;
	}

	lsfd_format_text(file->path, format, text_buf, sizeof(text_buf));

	/* Provides descriptive names when no path is attached. */
	if (text_buf[0] == '\0') {
		if (file->kind == KERN_SYSTEM_FILE_KIND_PIPE) {
			if (file->inode != 0ULL)
				snprintf(out, size, "pipe:[%llu]", (unsigned long long)file->inode);
			else
				snprintf(out, size, "pipe");
			return;
		}
		if (file->kind == KERN_SYSTEM_FILE_KIND_HANDLE) {
			snprintf(out, size, "handle");
			return;
		}
		if (file->kind == KERN_SYSTEM_FILE_KIND_SOCKET) {
			if (file->inode != 0ULL)
				snprintf(out, size, "socket:[%llu]", (unsigned long long)file->inode);
			else
				snprintf(out, size, "socket");
			return;
		}
		if ((file->flags & KERN_SYSTEM_PROCESS_FILE_DELETED) != 0U) {
			snprintf(out, size, "(deleted)");
			return;
		}
		out[0] = '\0';
		return;
	}

	if ((file->flags & KERN_SYSTEM_PROCESS_FILE_DELETED) != 0U)
		snprintf(out, size, "%s (deleted)", text_buf);
	else
		snprintf(out, size, "%s", text_buf);
}

/* Formats 4 network-order bytes as dotted-decimal IPv4. */
static void
lsfd_format_ipv4(
	const uint8_t addr[4],
	char *out,
	size_t size)
{
	snprintf(out,
		 size,
		 "%u.%u.%u.%u",
		 (unsigned int)addr[0],
		 (unsigned int)addr[1],
		 (unsigned int)addr[2],
		 (unsigned int)addr[3]);
}

/* Formats 16 network-order bytes as canonical compressed IPv6 text. */
static void
lsfd_format_ipv6(
	const uint8_t addr[16],
	char *out,
	size_t size)
{
	static const uint8_t v4_mapped_prefix[12] = {
		0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff
	};
	uint16_t words[8];
	size_t best_start;
	size_t best_len;
	size_t run_start;
	size_t run_len;
	size_t index;
	size_t pos;
	int written;

	/* Formats IPv4-mapped IPv6 addresses using dotted-decimal suffix. */
	if (memcmp(addr, v4_mapped_prefix, sizeof(v4_mapped_prefix)) == 0) {
		snprintf(out,
			 size,
			 "::ffff:%u.%u.%u.%u",
			 (unsigned int)addr[12],
			 (unsigned int)addr[13],
			 (unsigned int)addr[14],
			 (unsigned int)addr[15]);
		return;
	}

	for (index = 0U; index < 8U; index++)
		words[index] = ((uint16_t)addr[index * 2U] << 8) | addr[index * 2U + 1U];

	/* Finds the longest run of two or more zero 16-bit groups. */
	best_start = 8U;
	best_len = 0U;
	run_start = 0U;
	run_len = 0U;
	for (index = 0U; index < 8U; index++) {
		if (words[index] == 0U) {
			if (run_len == 0U)
				run_start = index;
			run_len++;
			if (run_len > best_len) {
				best_start = run_start;
				best_len = run_len;
			}
		} else {
			run_len = 0U;
		}
	}
	if (best_len < 2U) {
		best_start = 8U;
		best_len = 0U;
	}

	pos = 0U;
	index = 0U;

	/* Emits groups while collapsing the chosen zero run to "::". */
	while (index < 8U && pos + 1U < size) {
		if (index == best_start) {
			if (pos + 2U < size) {
				out[pos++] = ':';
				out[pos++] = ':';
			}
			index += best_len;
			continue;
		}
		if (index > 0U && !(best_len != 0U && index == best_start + best_len)) {
			out[pos++] = ':';
			if (pos + 1U >= size)
				break;
		}
		written = snprintf(out + pos, size - pos, "%x", (unsigned int)words[index]);
		if (written < 0 || (size_t)written >= size - pos) {
			pos = size - 1U;
			break;
		}
		pos += (size_t)written;
		index++;
	}
	out[pos] = '\0';
}

/* Maps kernel TCP state numbers to their display names. */
static const char *
lsfd_tcp_state_name(
	uint32_t state)
{
	/* Translates tcp_state values to standard state labels. */
	switch (state) {
	case PROCFILE_TCP_CLOSED:
		return "CLOSED";
	case PROCFILE_TCP_LISTEN:
		return "LISTEN";
	case PROCFILE_TCP_SYN_SENT:
		return "SYN_SENT";
	case PROCFILE_TCP_SYN_RECEIVED:
		return "SYN_RECV";
	case PROCFILE_TCP_ESTABLISHED:
		return "ESTABLISHED";
	case PROCFILE_TCP_FIN_WAIT_1:
		return "FIN_WAIT1";
	case PROCFILE_TCP_FIN_WAIT_2:
		return "FIN_WAIT2";
	case PROCFILE_TCP_CLOSE_WAIT:
		return "CLOSE_WAIT";
	case PROCFILE_TCP_LAST_ACK:
		return "LAST_ACK";
	case PROCFILE_TCP_TIME_WAIT:
		return "TIME_WAIT";
	case PROCFILE_TCP_CLOSING:
		return "CLOSING";
	default:
		return "UNKNOWN";
	}
}
