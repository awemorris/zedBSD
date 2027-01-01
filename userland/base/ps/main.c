/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ps program (XCU ps, ws001-p044).
 *
 * It takes a snapshot of the processes from /dev/system
 * (KERN_SYSTEM_GET_PROCESS, and each one's command line with
 * KERN_SYSTEM_GET_PROCESS_ARGUMENTS), selects the ones the options ask for
 * and writes one line for each in the columns of the format: the -o lists,
 * or the default, -f or -l format.  A column is as wide as its header and
 * its widest value; numbers are aligned to the right, text to the left,
 * and the last column is not padded.
 *
 * What the kernel does not give is written as "-": the share of the CPU
 * (pcpu) and the elapsed time (etime), for no start time is kept.  The
 * real user and group (ruser, rgroup, -U, -G) are the effective ones.
 *
 * The kernel gives the device number of a process's controlling terminal
 * (zero when there is none), so -t names the terminals to select by their
 * nodes under /dev and the terminal column shows the name of the node.  A
 * line is cut at a limit (-w widens it) so that a long command line does
 * not run on without end.
 */

#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uapi/process.h>
#include <uapi/system.h>

#include "snapshot.h"
#include "state.h"

/* The most columns of a format, and the most values of one selection list. */
#define PS_MAX_COLUMNS		32
#define PS_MAX_SELECTIONS	64

/* The longest line when nothing else is said (also the least of the limit's two sources). */
#ifndef LINE_MAX
#define LINE_MAX		2048
#endif

/* The longest name a terminal's node has under /dev, with its directory ("pts/3"). */
#define PS_TTY_NAME_MAX		64

/* The width -w gives a line at least, as a terminal's columns. */
#define PS_WIDE_COLUMNS		132

/* The longest header kept (a header runs to the end of its -o argument). */
#define PS_HEADER_MAX		256

/* The selection lists that take names: none, user names, group names. */
#define PS_NAMES_NONE		0
#define PS_NAMES_USER		1
#define PS_NAMES_GROUP		2

/*
 * What a column shows.  The XCU names come first, then the ones this ps
 * keeps from before (uid, gid, sid, state, pri).
 */
enum ps_field_kind {
	PS_FIELD_RUSER,
	PS_FIELD_USER,
	PS_FIELD_RGROUP,
	PS_FIELD_GROUP,
	PS_FIELD_PID,
	PS_FIELD_PPID,
	PS_FIELD_PGID,
	PS_FIELD_PCPU,
	PS_FIELD_VSZ,
	PS_FIELD_RSS,
	PS_FIELD_PSS,
	PS_FIELD_USS,
	PS_FIELD_GPU,
	PS_FIELD_GPU_LOCAL,
	PS_FIELD_GPU_IMPORTED,
	PS_FIELD_NICE,
	PS_FIELD_ETIME,
	PS_FIELD_TIME,
	PS_FIELD_TTY,
	PS_FIELD_COMM,
	PS_FIELD_ARGS,
	PS_FIELD_UID,
	PS_FIELD_GID,
	PS_FIELD_SID,
	PS_FIELD_STATE,
	PS_FIELD_PRIORITY,
	PS_FIELD_WCHAN
};

/*
 * One name -o takes: the column it makes, its default header, and whether
 * its values are numbers (aligned to the right).
 */
struct ps_field_definition {
	const char *name;
	enum ps_field_kind kind;
	const char *header;
	int numeric;
};

/*
 * One column of a built-in format: the -o name and the header the format
 * gives it.
 */
struct ps_default_column {
	const char *name;
	const char *header;
};

/*
 * One column of the output: what it shows, its header (empty when the
 * format gave "name="), how its values align, and its width, measured over
 * the header and every value written in it.
 */
struct ps_column {
	enum ps_field_kind kind;
	char header[PS_HEADER_MAX];
	int numeric;
	size_t width;
};

/*
 * The numbers one selection option lists (process IDs, process groups,
 * user or group IDs, names already turned into IDs), and whether the
 * option was given at all.
 */
struct ps_list {
	long values[PS_MAX_SELECTIONS];
	size_t count;
	int given;
};

/*
 * The device numbers of the terminals -t names, and whether the option was
 * given at all; failed is set when a name stood for no terminal.
 */
struct ps_terms {
	uint32_t devices[PS_MAX_SELECTIONS];
	size_t count;
	int given;
	int failed;
};

/*
 * One terminal of the table of names: the name of its node under /dev
 * ("ttyv0", "pts/3") and its device number.
 */
struct ps_tty_name {
	char name[PS_TTY_NAME_MAX];
	uint32_t device;
};

/* The names of the terminals, read from /dev once when the first is wanted. */
struct ps_tty_names {
	struct ps_tty_name *items;
	size_t count;
	size_t capacity;
	int loaded;
};

/*
 * One line of output being made: the bytes so far, so that it can be cut
 * at the limit before it is written.
 */
struct ps_line {
	char *data;
	size_t length;
	size_t capacity;
};

/*
 * What the options ask for: the processes to select (each selection
 * option adds the processes it names; none at all selects the caller's
 * own on its terminal) and the columns.
 */
struct ps_request {
	int every;
	int terminals;
	int non_leaders;
	int full;
	int long_form;
	int word;			/* the first operand is a word of letters without a hyphen */
	int user_form;			/* the letter u was in it */
	struct ps_list pids;
	struct ps_list groups;
	struct ps_list effective_users;
	struct ps_list real_users;
	struct ps_list real_groups;
	struct ps_terms terms;
	int wide;
	struct ps_column columns[PS_MAX_COLUMNS];
	size_t column_count;
};

/*
 * The names -o takes, with their XCU headers.
 *
 * The table is constant: it only maps a name to a column.
 */
static const struct ps_field_definition ps_fields[] = {
	{ "ruser", PS_FIELD_RUSER, "RUSER", 0 },
	{ "user", PS_FIELD_USER, "USER", 0 },
	{ "rgroup", PS_FIELD_RGROUP, "RGROUP", 0 },
	{ "group", PS_FIELD_GROUP, "GROUP", 0 },
	{ "pid", PS_FIELD_PID, "PID", 1 },
	{ "ppid", PS_FIELD_PPID, "PPID", 1 },
	{ "pgid", PS_FIELD_PGID, "PGID", 1 },
	{ "pcpu", PS_FIELD_PCPU, "%CPU", 1 },
	{ "vsz", PS_FIELD_VSZ, "VSZ", 1 },
	{ "rss", PS_FIELD_RSS, "RSS", 1 },
	{ "pss", PS_FIELD_PSS, "PSS", 1 },
	{ "uss", PS_FIELD_USS, "USS", 1 },
	{ "gpu", PS_FIELD_GPU, "GPU", 1 },
	{ "gpulocal", PS_FIELD_GPU_LOCAL, "GPULOCAL", 1 },
	{ "gpuimp", PS_FIELD_GPU_IMPORTED, "GPUIMP", 1 },
	{ "nice", PS_FIELD_NICE, "NI", 1 },
	{ "etime", PS_FIELD_ETIME, "ELAPSED", 1 },
	{ "time", PS_FIELD_TIME, "TIME", 1 },
	{ "tty", PS_FIELD_TTY, "TT", 0 },
	{ "comm", PS_FIELD_COMM, "COMMAND", 0 },
	{ "args", PS_FIELD_ARGS, "COMMAND", 0 },
	{ "uid", PS_FIELD_UID, "UID", 1 },
	{ "gid", PS_FIELD_GID, "GID", 1 },
	{ "sid", PS_FIELD_SID, "SID", 1 },
	{ "state", PS_FIELD_STATE, "S", 0 },
	{ "stat", PS_FIELD_STATE, "S", 0 },
	{ "wchan", PS_FIELD_WCHAN, "WCHAN", 0 },
	{ "pri", PS_FIELD_PRIORITY, "PRI", 1 },
	{ "ni", PS_FIELD_NICE, "NI", 1 },
	{ "command", PS_FIELD_ARGS, "COMMAND", 0 }
};

/*
 * The built-in formats: the default one (PID TTY TIME CMD), -f's, -l's and
 * both's.  -f writes the command line, the others the command.  The XSI
 * columns the kernel has nothing for (F, C, STIME, ADDR, WCHAN) are left
 * out.  The last two are those of a first word without a hyphen, which writes
 * the command line, and of the letter u in it.  Each list ends with a NULL
 * name.
 */
static const struct ps_default_column ps_format_default[] = {
	{ "pid", "PID" }, { "tty", "TTY" }, { "time", "TIME" }, { "comm", "CMD" }, { NULL, NULL }
};
static const struct ps_default_column ps_format_full[] = {
	{ "user", "UID" }, { "pid", "PID" }, { "ppid", "PPID" }, { "tty", "TTY" }, { "time", "TIME" }, { "args", "CMD" },
	{ NULL, NULL }
};
static const struct ps_default_column ps_format_long[] = {
	{ "state", "S" }, { "uid", "UID" }, { "pid", "PID" }, { "ppid", "PPID" }, { "pri", "PRI" }, { "nice", "NI" },
	{ "vsz", "SZ" }, { "tty", "TTY" }, { "time", "TIME" }, { "comm", "CMD" }, { NULL, NULL }
};
static const struct ps_default_column ps_format_long_full[] = {
	{ "state", "S" }, { "user", "UID" }, { "pid", "PID" }, { "ppid", "PPID" }, { "pri", "PRI" }, { "nice", "NI" },
	{ "vsz", "SZ" }, { "tty", "TTY" }, { "time", "TIME" }, { "args", "CMD" }, { NULL, NULL }
};

static const struct ps_default_column ps_format_word[] = {
	{ "pid", "PID" }, { "tty", "TTY" }, { "state", "STAT" }, { "time", "TIME" }, { "args", "COMMAND" }, { NULL, NULL }
};
static const struct ps_default_column ps_format_word_user[] = {
	{ "user", "USER" }, { "pid", "PID" }, { "pcpu", "%CPU" }, { "vsz", "VSZ" }, { "rss", "RSS" }, { "tty", "TTY" },
	{ "state", "STAT" }, { "time", "TIME" }, { "args", "COMMAND" }, { NULL, NULL }
};

static int ps_parse_options(int argc, char **argv, struct ps_request *request);
static int ps_parse_word(const char *word, struct ps_request *request);
static int ps_parse_format(const char *argument, struct ps_request *request);
static int ps_add_column(struct ps_request *request, const char *name, size_t name_length, const char *header);
static int ps_parse_list(const char *argument, struct ps_list *list, int names);
static int ps_parse_terms(const char *argument, struct ps_terms *terms);
static int ps_term_resolve(const char *name, uint32_t *device);
static int ps_term_stat(const char *path, uint32_t *device);
static void ps_tty_names_load(void);
static void ps_tty_names_scan(const char *directory, const char *prefix);
static int ps_tty_names_add(const char *name, uint32_t device);
static void ps_tty_name(uint32_t device, char *buffer, size_t size);
static int ps_terms_has(const struct ps_terms *terms, uint32_t device);
static size_t ps_line_limit(const char *columns, int wide);
static int ps_line_make(struct ps_line *line, const struct ps_request *request, const struct ps_process *process, char *buffer, size_t size);
static int ps_line_append(struct ps_line *line, const char *text, size_t length);
static int ps_line_pad(struct ps_line *line, size_t count);
static void ps_line_put(FILE *out, const char *text, size_t length, size_t limit);
static int ps_list_value(const char *item, int names, long *value);
static int ps_list_has(const struct ps_list *list, long value);
static int ps_snapshot(struct ps_snapshot *snapshot);
static int ps_snapshot_next(void *context, int32_t after, struct ps_process *out);
static void ps_snapshot_arguments(int descriptor, struct ps_process *process);
static void ps_memory_load(const struct ps_request *request, struct ps_snapshot *snapshot, long caller_session);
static void ps_memory_ask(int descriptor, struct ps_process *process, uint32_t flags);
static void ps_memory_text(const struct ps_process *process, uint32_t has, uint64_t bytes, char *buffer, size_t size);
static int ps_selected(const struct ps_request *request, const struct ps_process *process, long caller_session);
static void ps_value(const struct ps_column *column, const struct ps_process *process, char *buffer, size_t size);
static void ps_time(unsigned long long seconds, char *buffer, size_t size);
static int ps_print_cell(struct ps_line *line, const struct ps_column *column, const char *text, int last);
static void ps_usage(void);

/*
 * Runs the ps command.
 */
int
main(
	int argc,
	char **argv)
{
	static struct ps_request request;
	struct ps_process *process;
	struct ps_snapshot snapshot;
	struct ps_line line;
	char buffer[KERN_SYSTEM_PROCESS_ARGUMENTS_MAX];
	size_t limit;
	size_t index;
	size_t column;
	size_t length;
	long caller_session;
	int selected;
	int headers;
	int error;

	/* Reads the options and the format. */
	error = ps_parse_options(argc, argv, &request);
	if (error != 0) {
		ps_usage();
		return 1;
	}

	/* Takes the snapshot of the processes. */
	error = ps_snapshot(&snapshot);
	if (error != 0) {
		fprintf(stderr, "ps: process snapshot: %s\n", strerror(error));
		return 1;
	}

	/* The caller's session stands for its terminal when no selection is given. */
	caller_session = (long)getsid(0);

	/* The memory of the processes to be written, when a column shows it. */
	ps_memory_load(&request, &snapshot, caller_session);

	/* The longest a line may be. */
	limit = ps_line_limit(getenv("COLUMNS"), request.wide);
	memset(&line, 0, sizeof(line));

	/* Starts each column as wide as its header; the headers are written unless every one is empty. */
	headers = 0;
	for (column = 0; column < request.column_count; column++) {
		request.columns[column].width = strlen(request.columns[column].header);
		if (request.columns[column].width != 0)
			headers = 1;
	}

	/* Widens each column to the widest value of the selected processes. */
	for (index = 0; index < snapshot.count; index++) {
		process = &snapshot.items[index];
		selected = ps_selected(&request, process, caller_session);
		if (!selected)
			continue;
		for (column = 0; column < request.column_count; column++) {
			ps_value(&request.columns[column], process, buffer, sizeof(buffer));
			length = strlen(buffer);
			if (length > request.columns[column].width)
				request.columns[column].width = length;
		}
	}

	/* Writes the headers. */
	error = 0;
	if (headers) {
		error = ps_line_make(&line, &request, NULL, buffer, sizeof(buffer));
		if (error == 0)
			ps_line_put(stdout, line.data, line.length, limit);
	}

	/* Writes one line for each selected process. */
	for (index = 0; index < snapshot.count && error == 0; index++) {
		process = &snapshot.items[index];
		selected = ps_selected(&request, process, caller_session);
		if (!selected) {
			continue;
		}

		/* Makes its line and writes it. */
		error = ps_line_make(&line, &request, process, buffer, sizeof(buffer));
		if (error == 0) {
			ps_line_put(stdout, line.data, line.length, limit);
		}
	}

	/* Gives back the snapshot and the line. */
	ps_snapshot_free(&snapshot);
	free(line.data);

	/* Reports a line that could not be made. */
	if (error != 0) {
		fprintf(stderr, "ps: out of memory\n");
		return 1;
	}

	/* Reports a failed write of the output. */
	error = ferror(stdout);
	if (error != 0) {
		fprintf(stderr, "ps: write error\n");
		return 1;
	}

	/* A terminal name that stood for no terminal is an error, though the rest is written. */
	if (request.terms.failed)
		return 1;

	/* Succeeded: every selected process is written. */
	return 0;
}

/*
 * Reads the options into a request: the selections and the format (the
 * -o lists in order, or the default, -f or -l one).  Returns 0, or -1 for
 * an option, operand, list or field ps does not take.
 */
static int
ps_parse_options(
	int argc,
	char **argv,
	struct ps_request *request)
{
	const struct ps_default_column *format;
	int option;
	int error;

	/* Reads a first word of letters without a hyphen, as in "ps aux"; the options follow it. */
	if (argc > 1 && argv[1][0] != '-' && argv[1][0] != '\0') {
		error = ps_parse_word(argv[1], request);
		if (error != 0)
			return -1;
		optind = 2;
	}

	/* Reads each option; the first one that cannot be taken stops the command. */
	for (;;) {
		option = getopt(argc, argv, "aAdefg:G:ln:o:p:t:u:U:w");
		if (option == -1)
			break;

		/* Applies the option. */
		error = 0;
		switch (option) {
		case 'A':
		case 'e':
			request->every = 1;
			break;
		case 'a':
			request->terminals = 1;
			break;
		case 'd':
			request->non_leaders = 1;
			break;
		case 'f':
			request->full = 1;
			break;
		case 'l':
			request->long_form = 1;
			break;
		case 'n':
			/* The name list is the system's own; there is no other one to read. */
			break;
		case 'o':
			error = ps_parse_format(optarg, request);
			break;
		case 'p':
			error = ps_parse_list(optarg, &request->pids, PS_NAMES_NONE);
			break;
		case 'g':
			error = ps_parse_list(optarg, &request->groups, PS_NAMES_NONE);
			break;
		case 't':
			error = ps_parse_terms(optarg, &request->terms);
			break;
		case 'w':
			request->wide++;
			break;
		case 'u':
			error = ps_parse_list(optarg, &request->effective_users, PS_NAMES_USER);
			break;
		case 'U':
			error = ps_parse_list(optarg, &request->real_users, PS_NAMES_USER);
			break;
		case 'G':
			error = ps_parse_list(optarg, &request->real_groups, PS_NAMES_GROUP);
			break;
		default:
			error = -1;
			break;
		}

		/* Stops at an option that could not be taken. */
		if (error != 0)
			return -1;
	}

	/* Refuses an operand: ps takes none. */
	if (optind != argc)
		return -1;

	/* A format given by -o is complete. */
	if (request->column_count != 0)
		return 0;

	/* Chooses the built-in format of -f, -l, both or neither. */
	format = ps_format_default;
	if (request->long_form && request->full) {
		format = ps_format_long_full;
	} else if (request->long_form) {
		format = ps_format_long;
	} else if (request->full) {
		format = ps_format_full;
	} else if (request->user_form) {
		format = ps_format_word_user;
	} else if (request->word) {
		format = ps_format_word;
	}

	/* Makes its columns. */
	for (; format->name != NULL; format++) {
		error = ps_add_column(request, format->name, strlen(format->name), format->header);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the request is complete. */
	return 0;
}

/*
 * Reads a first word of letters without a hyphen, the way BSD systems take the
 * options: a and x together select every process, a alone those with a
 * terminal, x alone the caller's own on any terminal or none.  Returns 0, or -1
 * for a letter it does not take.
 */
static int
ps_parse_word(
	const char *word,
	struct ps_request *request)
{
	const char *letter;
	int others;
	int detached;

	/* Reads each letter. */
	others = 0;
	detached = 0;
	for (letter = word; *letter != '\0'; letter++) {
		switch (*letter) {
		case 'a':
			others = 1;
			break;
		case 'x':
			detached = 1;
			break;
		case 'u':
			request->user_form = 1;
			break;
		case 'l':
			request->long_form = 1;
			break;
		case 'w':
			request->wide++;
			break;
		default:
			return -1;
		}
	}

	/* What a and x select together, and each alone. */
	if (others && detached) {
		request->every = 1;
	} else if (others) {
		request->terminals = 1;
	} else if (detached) {
		request->effective_users.values[0] = (long)geteuid();
		request->effective_users.count = 1;
		request->effective_users.given = 1;
	}

	/* Succeeded: the word is read. */
	request->word = 1;
	return 0;
}

/*
 * Reads one -o argument: names separated by commas or blanks, each giving
 * a column with its own header; "name=header" gives the column that header,
 * which runs to the end of the argument (commas and blanks included), so it
 * is the argument's last column.  Returns 0, or -1 for an unknown name or
 * too many columns.
 */
static int
ps_parse_format(
	const char *argument,
	struct ps_request *request)
{
	const char *cursor;
	const char *start;
	size_t length;
	int error;

	/* Takes each name in turn. */
	cursor = argument;
	while (*cursor != '\0') {
		/* Skips the separators before it. */
		if (*cursor == ',' || *cursor == ' ' || *cursor == '\t') {
			cursor++;
			continue;
		}

		/* Measures the name up to a separator or its '='. */
		start = cursor;
		while (*cursor != '\0' && *cursor != ',' && *cursor != ' ' && *cursor != '\t' && *cursor != '=')
			cursor++;
		length = (size_t)(cursor - start);

		/* A name with '=': its header is the rest of the argument, and the argument ends. */
		if (*cursor == '=') {
			error = ps_add_column(request, start, length, cursor + 1);
			if (error != 0)
				return -1;
			break;
		}

		/* A name alone takes its default header. */
		error = ps_add_column(request, start, length, NULL);
		if (error != 0)
			return -1;
	}

	/* Succeeded: the argument's columns are added. */
	return 0;
}

/*
 * Adds the column a name (of name_length bytes) gives, with a header, or
 * with its default header when header is NULL.  Returns 0, or -1 for an
 * unknown name, a header too long to keep or too many columns.
 */
static int
ps_add_column(
	struct ps_request *request,
	const char *name,
	size_t name_length,
	const char *header)
{
	const struct ps_field_definition *definition;
	struct ps_column *column;
	size_t index;
	size_t count;
	size_t length;
	int differs;

	/* Refuses a column past the most a format holds. */
	if (request->column_count == PS_MAX_COLUMNS) {
		fprintf(stderr, "ps: too many columns\n");
		return -1;
	}

	/* Finds the name among the fields. */
	definition = NULL;
	count = sizeof(ps_fields) / sizeof(ps_fields[0]);
	for (index = 0; index < count; index++) {
		length = strlen(ps_fields[index].name);
		if (length != name_length)
			continue;
		differs = strncmp(ps_fields[index].name, name, name_length);
		if (differs == 0) {
			definition = &ps_fields[index];
			break;
		}
	}

	/* Refuses a name ps does not know. */
	if (definition == NULL) {
		fprintf(stderr, "ps: unknown format field '%.*s'\n", (int)name_length, name);
		return -1;
	}

	/* Takes the header given, or the field's own. */
	if (header == NULL)
		header = definition->header;

	/* Refuses a header too long to keep. */
	length = strlen(header);
	if (length >= PS_HEADER_MAX) {
		fprintf(stderr, "ps: header too long\n");
		return -1;
	}

	/* Adds the column. */
	column = &request->columns[request->column_count];
	column->kind = definition->kind;
	column->numeric = definition->numeric;
	column->width = 0;
	strcpy(column->header, header);
	request->column_count++;

	/* Succeeded: the column is the format's last. */
	return 0;
}

/*
 * Reads one selection list (numbers separated by commas or blanks, or for
 * a user or group list names too) into a list, after what an earlier
 * option of the same letter gave.  Returns 0, or -1 for an empty list, an
 * item that is not a number nor a known name, or too many items.
 */
static int
ps_parse_list(
	const char *argument,
	struct ps_list *list,
	int names)
{
	char item[64];
	const char *cursor;
	const char *start;
	size_t length;
	long value;
	int taken;
	int error;

	/* Takes each item in turn. */
	taken = 0;
	cursor = argument;
	while (*cursor != '\0') {
		/* Skips the separators before it. */
		if (*cursor == ',' || *cursor == ' ' || *cursor == '\t') {
			cursor++;
			continue;
		}

		/* Measures the item up to a separator. */
		start = cursor;
		while (*cursor != '\0' && *cursor != ',' && *cursor != ' ' && *cursor != '\t')
			cursor++;
		length = (size_t)(cursor - start);

		/* Refuses an item too long to be an ID or a name, or one past the most a list holds. */
		if (length >= sizeof(item) || list->count == PS_MAX_SELECTIONS) {
			fprintf(stderr, "ps: list item too long, or too many items\n");
			return -1;
		}

		/* Reads the item as a number or a name. */
		memcpy(item, start, length);
		item[length] = '\0';
		error = ps_list_value(item, names, &value);
		if (error != 0) {
			fprintf(stderr, "ps: invalid list item '%s'\n", item);
			return -1;
		}

		/* Keeps it. */
		list->values[list->count] = value;
		list->count++;
		taken++;
	}

	/* Refuses a list with no item. */
	if (taken == 0) {
		fprintf(stderr, "ps: empty list\n");
		return -1;
	}

	/* Succeeded: the option selects the listed processes. */
	list->given = 1;
	return 0;
}

/*
 * Reads the -t argument: terminal names separated by commas or blanks, each
 * made a device number.  A name that stands for no terminal is told of and
 * marks the run as failed, and the rest are still taken.  Returns 0, or -1
 * for an empty list or one with too many names.
 */
static int
ps_parse_terms(
	const char *argument,
	struct ps_terms *terms)
{
	char item[PS_TTY_NAME_MAX];
	const char *cursor;
	const char *start;
	size_t length;
	uint32_t device;
	int taken;
	int error;

	/* Takes each name in turn. */
	taken = 0;
	cursor = argument;
	while (*cursor != '\0') {
		/* Skips the separators before it. */
		if (*cursor == ',' || *cursor == ' ' || *cursor == '\t') {
			cursor++;
			continue;
		}

		/* Measures the name up to a separator. */
		start = cursor;
		while (*cursor != '\0' && *cursor != ',' && *cursor != ' ' && *cursor != '\t')
			cursor++;
		length = (size_t)(cursor - start);
		taken++;

		/* A name too long to be a terminal's is no terminal. */
		if (length >= sizeof(item)) {
			fprintf(stderr, "ps: %.*s: unknown terminal\n", (int)length, start);
			terms->failed = 1;
			continue;
		}

		/* Makes it a device number. */
		memcpy(item, start, length);
		item[length] = '\0';
		error = ps_term_resolve(item, &device);
		if (error != 0) {
			fprintf(stderr, "ps: %s: unknown terminal\n", item);
			terms->failed = 1;
			continue;
		}

		/* Keeps it, but for one past the most a list holds. */
		if (terms->count == PS_MAX_SELECTIONS) {
			fprintf(stderr, "ps: list item too long, or too many items\n");
			return -1;
		}

		/* Adds it to the list. */
		terms->devices[terms->count] = device;
		terms->count++;
	}

	/* Refuses a list with no name. */
	if (taken == 0) {
		fprintf(stderr, "ps: empty list\n");
		return -1;
	}

	/* Succeeded: the option selects the processes on the listed terminals. */
	terms->given = 1;
	return 0;
}

/*
 * Makes a terminal name a device number.  The name is the node's path
 * under /dev ("pts/3", also "/dev/pts/3"), or the name of a node of /dev
 * without its "tty" ("v0" for ttyv0, "04" for tty04).  "console" stands for
 * the first virtual terminal: the console is that terminal under a second
 * name (both are the same terminal in the kernel), and the kernel reports a
 * process's terminal by the virtual terminal's number.  Returns 0 with the
 * number, or -1 when the name is no character device.
 */
static int
ps_term_resolve(
	const char *name,
	uint32_t *device)
{
	char path[PS_TTY_NAME_MAX + 16];
	int console;
	int under_dev;
	int directory;
	int length;
	int error;

	/* The console is the first virtual terminal. */
	console = strcmp(name, "console") == 0 || strcmp(name, "/dev/console") == 0;
	if (console) {
		return ps_term_stat("/dev/ttyv0", device);
	}

	/* A path already under /dev stands as given. */
	under_dev = strncmp(name, "/dev/", 5) == 0;
	if (under_dev) {
		return ps_term_stat(name, device);
	}

	/* A name with a directory is a node's path under /dev. */
	directory = strchr(name, '/') != NULL;
	if (directory) {
		length = snprintf(path, sizeof(path), "/dev/%s", name);
		if (length < 0 || (size_t)length >= sizeof(path)) {
			return -1;
		}

		/* Reads that node. */
		return ps_term_stat(path, device);
	}

	/* A name of /dev. */
	length = snprintf(path, sizeof(path), "/dev/%s", name);
	if (length >= 0 && (size_t)length < sizeof(path)) {
		error = ps_term_stat(path, device);
		if (error == 0) {
			return 0;
		}
	}

	/* Or one with "tty" left off. */
	length = snprintf(path, sizeof(path), "/dev/tty%s", name);
	if (length < 0 || (size_t)length >= sizeof(path)) {
		return -1;
	}

	/* Reads that node. */
	return ps_term_stat(path, device);
}

/* Reads a character device's number from its node.  Returns 0, or -1 when the path is no character device. */
static int
ps_term_stat(
	const char *path,
	uint32_t *device)
{
	struct stat status;
	int character;
	int error;

	/* The node must exist. */
	error = stat(path, &status);
	if (error != 0) {
		return -1;
	}

	/* And be a character device. */
	character = S_ISCHR(status.st_mode);
	if (!character) {
		return -1;
	}

	/* Takes its number. */
	*device = (uint32_t)status.st_rdev;
	return 0;
}

/* The table of the terminals' names. */
static struct ps_tty_names ps_tty_table;

/*
 * Reads the names of the character devices of /dev/pts and /dev into the
 * table, once.  "console" and "tty" are left out: the first is the first
 * virtual terminal under another name and the second stands for whichever
 * terminal the caller has.  A directory that cannot be read adds nothing.
 */
static void
ps_tty_names_load(void)
{
	/* Reads them once. */
	if (ps_tty_table.loaded) {
		return;
	}

	/* Marks them read, whether or not the reading finds any. */
	ps_tty_table.loaded = 1;

	/* The pseudo terminals, then the rest of /dev. */
	ps_tty_names_scan("/dev/pts", "pts/");
	ps_tty_names_scan("/dev", "");
}

/* Adds the character devices of a directory to the table, each named as the prefix and its name. */
static void
ps_tty_names_scan(
	const char *directory,
	const char *prefix)
{
	char path[PS_TTY_NAME_MAX + 16];
	char name[PS_TTY_NAME_MAX];
	struct dirent *entry;
	DIR *handle;
	uint32_t device;
	int skip;
	int length;
	int error;

	/* Opens the directory. */
	handle = opendir(directory);
	if (handle == NULL) {
		return;
	}

	/* Takes each entry that is a character device. */
	for (entry = readdir(handle); entry != NULL; entry = readdir(handle)) {
		/* Leaves out the two directory entries, and in /dev the names that are not a terminal's own. */
		skip = strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0;
		if (prefix[0] == '\0') {
			skip = skip || strcmp(entry->d_name, "console") == 0 || strcmp(entry->d_name, "tty") == 0;
		}

		/* Skips them. */
		if (skip) {
			continue;
		}

		/* Makes the node's path. */
		length = snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(path)) {
			continue;
		}

		/* Takes its number, if it is a character device. */
		error = ps_term_stat(path, &device);
		if (error != 0) {
			continue;
		}

		/* Keeps the name with its directory. */
		length = snprintf(name, sizeof(name), "%s%s", prefix, entry->d_name);
		if (length < 0 || (size_t)length >= sizeof(name)) {
			continue;
		}

		/* Adds it; with no memory the table stays as it is. */
		error = ps_tty_names_add(name, device);
		if (error != 0) {
			break;
		}
	}

	/* Closes the directory. */
	(void)closedir(handle);
}

/* Adds one name to the table.  Returns 0, or -1 when there is no memory. */
static int
ps_tty_names_add(
	const char *name,
	uint32_t device)
{
	struct ps_tty_name *items;
	size_t capacity;

	/* Grows the table when it is full. */
	if (ps_tty_table.count == ps_tty_table.capacity) {
		capacity = 32;
		if (ps_tty_table.capacity != 0) {
			capacity = ps_tty_table.capacity * 2;
		}

		/* Gets the larger space. */
		items = realloc(ps_tty_table.items, capacity * sizeof(*items));
		if (items == NULL) {
			return -1;
		}

		/* Takes the larger space. */
		ps_tty_table.items = items;
		ps_tty_table.capacity = capacity;
	}

	/* Keeps the name. */
	snprintf(ps_tty_table.items[ps_tty_table.count].name, PS_TTY_NAME_MAX, "%s", name);
	ps_tty_table.items[ps_tty_table.count].device = device;
	ps_tty_table.count++;
	return 0;
}

/*
 * Writes the name of a process's terminal.  The kernel gives zero for no
 * terminal (and for one a process of another user has), which is "?"; one
 * for a terminal that has no device node of its own, which is "tty"; else
 * the device number, which is the name of the node that has it, or "?" when
 * none has.
 */
static void
ps_tty_name(
	uint32_t device,
	char *buffer,
	size_t size)
{
	size_t index;

	/* No terminal, or one hidden. */
	if (device == 0U) {
		(void)snprintf(buffer, size, "?");
		return;
	}

	/* A terminal the kernel has no number for. */
	if (device == 1U) {
		(void)snprintf(buffer, size, "tty");
		return;
	}

	/* The node that has the number. */
	ps_tty_names_load();
	for (index = 0; index < ps_tty_table.count; index++) {
		if (ps_tty_table.items[index].device == device) {
			(void)snprintf(buffer, size, "%s", ps_tty_table.items[index].name);
			return;
		}
	}

	/* No node has it. */
	(void)snprintf(buffer, size, "?");
}

/* Reports whether -t named a terminal of this device number. */
static int
ps_terms_has(
	const struct ps_terms *terms,
	uint32_t device)
{
	size_t index;

	/* Looks at each device number of the list. */
	for (index = 0; index < terms->count; index++) {
		if (terms->devices[index] == device) {
			return 1;
		}
	}

	/* Succeeded: the number is not listed. */
	return 0;
}

/*
 * Works out the longest a line may be, in bytes, or zero for no limit.
 * COLUMNS, when it is a positive decimal number, is the terminal's width;
 * -w makes it at least PS_WIDE_COLUMNS, and given twice lifts the limit.
 * Otherwise a line is cut at the larger of {LINE_MAX} and the width.
 */
static size_t
ps_line_limit(
	const char *columns,
	int wide)
{
	unsigned long width;
	unsigned long digit;
	const char *cursor;

	/* A positive decimal number, nothing else, small enough to keep. */
	width = 0;
	if (columns != NULL && columns[0] != '\0') {
		for (cursor = columns; *cursor != '\0'; cursor++) {
			if (*cursor < '0' || *cursor > '9') {
				width = 0;
				break;
			}

			/* Adds the digit, unless the number would not fit. */
			digit = (unsigned long)(*cursor - '0');
			if (width > (ULONG_MAX - digit) / 10UL) {
				width = 0;
				break;
			}

			/* Takes it as the next place. */
			width = width * 10UL + digit;
		}
	}

	/* -w widens the terminal to at least PS_WIDE_COLUMNS; twice, there is no limit. */
	if (wide > 0 && width < PS_WIDE_COLUMNS) {
		width = PS_WIDE_COLUMNS;
	}

	/* With -w twice there is no limit. */
	if (wide > 1) {
		return 0;
	}

	/* The larger of {LINE_MAX} and the width. */
	if (width > LINE_MAX) {
		return (size_t)width;
	}

	/* Succeeded: the width is not larger. */
	return LINE_MAX;
}

/*
 * Makes the line of a process (the header line when process is NULL):
 * each column's cell, a blank between them.  buffer, of size bytes, is the
 * room a value is made in.  Returns 0, or -1 when there is no memory.
 */
static int
ps_line_make(
	struct ps_line *line,
	const struct ps_request *request,
	const struct ps_process *process,
	char *buffer,
	size_t size)
{
	const struct ps_column *column;
	const char *text;
	size_t index;
	int last;
	int error;

	/* Starts the line afresh. */
	line->length = 0;
	for (index = 0; index < request->column_count; index++) {
		column = &request->columns[index];
		last = index + 1 == request->column_count;

		/* A blank before every column but the first. */
		if (index != 0) {
			error = ps_line_append(line, " ", 1);
			if (error != 0) {
				return -1;
			}
		}

		/* The column's header, or its value for the process. */
		text = column->header;
		if (process != NULL) {
			ps_value(column, process, buffer, size);
			text = buffer;
		}

		/* The cell, padded to its column. */
		error = ps_print_cell(line, column, text, last);
		if (error != 0) {
			return -1;
		}
	}

	/* Succeeded: the line is made. */
	return 0;
}

/* Adds bytes to the end of a line.  Returns 0, or -1 when there is no memory. */
static int
ps_line_append(
	struct ps_line *line,
	const char *text,
	size_t length)
{
	char *data;
	size_t capacity;

	/* Refuses a length the line could not hold. */
	if (length > (size_t)-1 - line->length) {
		return -1;
	}

	/* Grows the line to hold the bytes. */
	if (line->length + length > line->capacity) {
		capacity = 256;
		if (line->capacity != 0) {
			capacity = line->capacity;
		}

		/* Doubles until it holds them. */
		while (capacity < line->length + length) {
			if (capacity > (size_t)-1 / 2) {
				return -1;
			}

			/* Takes the next size. */
			capacity *= 2;
		}

		/* Gets the larger space. */
		data = realloc(line->data, capacity);
		if (data == NULL) {
			return -1;
		}

		/* Takes it. */
		line->data = data;
		line->capacity = capacity;
	}

	/* Keeps them. */
	memcpy(line->data + line->length, text, length);
	line->length += length;
	return 0;
}

/* Adds spaces to the end of a line.  Returns 0, or -1 when there is no memory. */
static int
ps_line_pad(
	struct ps_line *line,
	size_t count)
{
	int error;

	/* One at a time: the padding is as long as a column. */
	error = 0;
	while (count != 0 && error == 0) {
		error = ps_line_append(line, " ", 1);
		count--;
	}

	/* Reports whether it all fitted. */
	return error;
}

/*
 * Writes a line and its newline, cut to at most limit bytes (no limit for
 * zero).  The cut never lands inside a UTF-8 character: a cut before a
 * continuation byte (10xxxxxx) goes back to the character's first byte.
 */
static void
ps_line_put(
	FILE *out,
	const char *text,
	size_t length,
	size_t limit)
{
	/* Cuts the line at the limit. */
	if (limit != 0 && length > limit) {
		length = limit;
		while (length > 0 && ((unsigned char)text[length] & 0xC0U) == 0x80U) {
			length--;
		}
	}

	/* Writes what is left, and the newline. */
	(void)fwrite(text, 1, length, out);
	(void)fputc('\n', out);
}

/*
 * Reads one list item: a decimal number, or for a user or group list the
 * name of a user or group.  Returns 0 with its value, or -1.
 */
static int
ps_list_value(
	const char *item,
	int names,
	long *value)
{
	struct passwd *user;
	struct group *group;
	char *end;
	long number;

	/* A decimal number. */
	errno = 0;
	number = strtol(item, &end, 10);
	if (errno == 0 && end != item && *end == '\0') {
		*value = number;
		return 0;
	}

	/* A user's name, for a user list. */
	if (names == PS_NAMES_USER) {
		user = getpwnam(item);
		if (user == NULL)
			return -1;
		*value = (long)user->pw_uid;
		return 0;
	}

	/* A group's name, for a group list. */
	if (names == PS_NAMES_GROUP) {
		group = getgrnam(item);
		if (group == NULL)
			return -1;
		*value = (long)group->gr_gid;
		return 0;
	}

	/* Refuses anything else. */
	return -1;
}

/* Reports whether a given list has a value. */
static int
ps_list_has(
	const struct ps_list *list,
	long value)
{
	size_t index;

	/* Looks at each value of the list. */
	for (index = 0; index < list->count; index++) {
		if (list->values[index] == value)
			return 1;
	}

	/* Succeeded: the value is not listed. */
	return 0;
}

/*
 * Takes the snapshot of the processes: each process in the order of its
 * ID, with its command line, however many there are.  Returns 0, or the
 * error that kept the snapshot from being taken.
 */
static int
ps_snapshot(
	struct ps_snapshot *snapshot)
{
	int descriptor;
	int error;

	/* Opens the system's device. */
	descriptor = open("/dev/system", O_RDONLY);
	if (descriptor < 0) {
		error = errno;
		memset(snapshot, 0, sizeof(*snapshot));
		return error;
	}

	/* Takes each process. */
	error = ps_snapshot_take(snapshot, ps_snapshot_next, &descriptor);

	/* Closes the device. */
	(void)close(descriptor);

	/* Reports whether the snapshot was taken. */
	return error;
}

/*
 * Gives the process after a process ID: what the kernel says of it and its
 * command line.  Returns 0, ENOENT at the end, or the error of the kernel.
 */
static int
ps_snapshot_next(
	void *context,
	int32_t after,
	struct ps_process *out)
{
	int descriptor;
	int status;

	/* Asks the kernel for the process after the one given. */
	descriptor = *(int *)context;
	out->info.pid = after;
	status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS, &out->info);
	if (status != 0)
		return errno;

	/* Refuses an answer of another version or size. */
	if (out->info.version != KERN_SYSTEM_PROCESS_INFO_VERSION ||
	    out->info.struct_size != sizeof(out->info))
		return EINVAL;

	/* Keeps the process with its command line. */
	out->info.command[sizeof(out->info.command) - 1] = '\0';
	ps_snapshot_arguments(descriptor, out);

	/* Succeeded. */
	return 0;
}

/*
 * Takes a process's command line (BUG-274): the kernel's line, or nothing
 * when it gives none (a kernel without it, or a process gone or of another
 * identity), when the command stands for it.
 */
static void
ps_snapshot_arguments(
	int descriptor,
	struct ps_process *process)
{
	struct system_process_arguments line;
	int status;

	/* Asks the kernel for the line. */
	memset(&line, 0, sizeof(line));
	line.pid = process->info.pid;
	status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS_ARGUMENTS, &line);
	if (status != 0)
		return;

	/* Takes only an answer of this version and size. */
	if (line.version != KERN_SYSTEM_PROCESS_ARGUMENTS_VERSION ||
	    line.struct_size != sizeof(line))
		return;

	/* Keeps the line, ended within its field. */
	line.arguments[sizeof(line.arguments) - 1] = '\0';
	memcpy(process->arguments, line.arguments, sizeof(process->arguments));
}

/*
 * Asks the kernel for the memory of the processes that are to be written,
 * when a column shows it.  The proportional and the unique size take the
 * kernel a walk of each process's pages, so they are asked for only for
 * their own columns.
 */
static void
ps_memory_load(
	const struct ps_request *request,
	struct ps_snapshot *snapshot,
	long caller_session)
{
	uint32_t flags;
	size_t index;
	int descriptor;
	int selected;
	int wanted;

	/* Finds what the columns need. */
	flags = 0;
	wanted = 0;
	for (index = 0; index < request->column_count; index++) {
		switch (request->columns[index].kind) {
		case PS_FIELD_RSS:
		case PS_FIELD_GPU:
		case PS_FIELD_GPU_LOCAL:
		case PS_FIELD_GPU_IMPORTED:
			wanted = 1;
			break;
		case PS_FIELD_PSS:
		case PS_FIELD_USS:
			flags = KERN_SYSTEM_PROCESS_MEMORY_DETAIL;
			wanted = 1;
			break;
		default:
			break;
		}
	}
	if (!wanted)
		return;

	/* Opens the system's device; without it the memory is not known. */
	descriptor = open("/dev/system", O_RDONLY);
	if (descriptor < 0)
		return;

	/* Asks for each process that is to be written. */
	for (index = 0; index < snapshot->count; index++) {
		selected = ps_selected(request, &snapshot->items[index], caller_session);
		if (selected)
			ps_memory_ask(descriptor, &snapshot->items[index], flags);
	}
	(void)close(descriptor);
}

/*
 * Asks the kernel for one process's memory.  A process that is gone and a
 * kernel without the request leave it not known.
 */
static void
ps_memory_ask(
	int descriptor,
	struct ps_process *process,
	uint32_t flags)
{
	struct system_process_memory memory;
	int status;

	/* Asks for the process by its ID. */
	memset(&memory, 0, sizeof(memory));
	memory.pid = process->info.pid;
	memory.version = KERN_SYSTEM_PROCESS_MEMORY_VERSION;
	memory.struct_size = sizeof(memory);
	memory.flags = flags;
	status = ioctl(descriptor, KERN_SYSTEM_GET_PROCESS_MEMORY, &memory);
	if (status != 0)
		return;

	/* Takes only an answer of this version and size. */
	if (memory.version != KERN_SYSTEM_PROCESS_MEMORY_VERSION ||
	    memory.struct_size != sizeof(memory))
		return;

	/* Keeps what the kernel gave. */
	process->memory = memory;
}

/*
 * Writes a size of a process's memory in KiB, or "-" when the kernel did
 * not fill in the fields it belongs to.
 */
static void
ps_memory_text(
	const struct ps_process *process,
	uint32_t has,
	uint64_t bytes,
	char *buffer,
	size_t size)
{
	/* A size that is not known is not zero. */
	if ((process->memory.valid & has) == 0) {
		(void)snprintf(buffer, size, "-");
		return;
	}

	/* The size in whole KiB, as the virtual size is. */
	(void)snprintf(buffer, size, "%llu", (unsigned long long)(bytes / 1024U));
}

/*
 * Reports whether a process is to be written.  The selection options add
 * up: a process is written when any of them selects it.  With none, the
 * caller's own processes on its terminal are written: those of its
 * effective user in its session (a terminal's processes share its
 * session).
 */
static int
ps_selected(
	const struct ps_request *request,
	const struct ps_process *process,
	long caller_session)
{
	const struct process_info *info;
	uid_t caller;
	int leader;
	int listed;

	/* The process, and whether it leads its session. */
	info = &process->info;
	leader = info->pid == info->session;

	/* Every process (-A, -e). */
	if (request->every)
		return 1;

	/* Every process with a terminal but the session leaders (-a). */
	if (request->terminals && info->has_controlling_terminal && !leader)
		return 1;

	/* Every process but the session leaders (-d). */
	if (request->non_leaders && !leader)
		return 1;

	/* The processes the lists name (-p, -g, -u, -U, -G). */
	listed = ps_list_has(&request->pids, info->pid);
	if (listed)
		return 1;
	listed = ps_list_has(&request->groups, info->process_group);
	if (listed)
		return 1;
	listed = ps_list_has(&request->effective_users, (long)info->uid);
	if (listed)
		return 1;
	listed = ps_list_has(&request->real_users, (long)info->uid);
	if (listed)
		return 1;
	listed = ps_list_has(&request->real_groups, (long)info->gid);
	if (listed)
		return 1;

	/* The processes on the terminals -t names. */
	if (request->terms.given && info->has_controlling_terminal != 0U) {
		listed = ps_terms_has(&request->terms, info->has_controlling_terminal);
		if (listed)
			return 1;
	}

	/* With a selection given, nothing else is written. */
	if (request->terminals ||
	    request->non_leaders ||
	    request->pids.given ||
	    request->terms.given ||
	    request->groups.given ||
	    request->effective_users.given ||
	    request->real_users.given ||
	    request->real_groups.given)
		return 0;

	/* Without one: the caller's own processes in its session. */
	caller = geteuid();
	if ((uid_t)info->uid != caller)
		return 0;
	if (info->session != caller_session)
		return 0;

	/* Succeeded: the process is the caller's on its terminal. */
	return 1;
}

/* Writes a process's value of a column into a buffer. */
static void
ps_value(
	const struct ps_column *column,
	const struct ps_process *process,
	char *buffer,
	size_t size)
{
	const struct process_info *info;
	struct passwd *user;
	struct group *group;

	/* Writes the column's value. */
	info = &process->info;
	switch (column->kind) {
	case PS_FIELD_RUSER:
	case PS_FIELD_USER:
		/* The user's name, or the number of a user without one. */
		user = getpwuid((uid_t)info->uid);
		if (user != NULL) {
			(void)snprintf(buffer, size, "%s", user->pw_name);
		} else {
			(void)snprintf(buffer, size, "%u", (unsigned)info->uid);
		}

		break;
	case PS_FIELD_RGROUP:
	case PS_FIELD_GROUP:
		/* The group's name, or the number of a group without one. */
		group = getgrgid((gid_t)info->gid);
		if (group != NULL) {
			(void)snprintf(buffer, size, "%s", group->gr_name);
		} else {
			(void)snprintf(buffer, size, "%u", (unsigned)info->gid);
		}

		break;
	case PS_FIELD_PID:
		(void)snprintf(buffer, size, "%d", (int)info->pid);
		break;
	case PS_FIELD_PPID:
		(void)snprintf(buffer, size, "%d", (int)info->ppid);
		break;
	case PS_FIELD_PGID:
		(void)snprintf(buffer, size, "%d", (int)info->process_group);
		break;
	case PS_FIELD_SID:
		(void)snprintf(buffer, size, "%d", (int)info->session);
		break;
	case PS_FIELD_UID:
		(void)snprintf(buffer, size, "%u", (unsigned)info->uid);
		break;
	case PS_FIELD_GID:
		(void)snprintf(buffer, size, "%u", (unsigned)info->gid);
		break;
	case PS_FIELD_PCPU:
	case PS_FIELD_ETIME:
		/* The kernel keeps no start time to measure them against. */
		(void)snprintf(buffer, size, "-");
		break;
	case PS_FIELD_VSZ:
		(void)snprintf(buffer, size, "%llu", (unsigned long long)(info->virtual_bytes / 1024U));
		break;
	case PS_FIELD_RSS:
		ps_memory_text(process, KERN_SYSTEM_PROCESS_MEMORY_HAS_RESIDENT, process->memory.resident, buffer, size);
		break;
	case PS_FIELD_PSS:
		ps_memory_text(process, KERN_SYSTEM_PROCESS_MEMORY_HAS_DETAIL, process->memory.proportional, buffer, size);
		break;
	case PS_FIELD_USS:
		ps_memory_text(process, KERN_SYSTEM_PROCESS_MEMORY_HAS_DETAIL, process->memory.unique, buffer, size);
		break;
	case PS_FIELD_GPU:
		ps_memory_text(process, KERN_SYSTEM_PROCESS_MEMORY_HAS_GPU, process->memory.gpu_system, buffer, size);
		break;
	case PS_FIELD_GPU_LOCAL:
		ps_memory_text(process, KERN_SYSTEM_PROCESS_MEMORY_HAS_GPU, process->memory.gpu_local, buffer, size);
		break;
	case PS_FIELD_GPU_IMPORTED:
		ps_memory_text(process, KERN_SYSTEM_PROCESS_MEMORY_HAS_GPU, process->memory.gpu_imported, buffer, size);
		break;
	case PS_FIELD_NICE:
		(void)snprintf(buffer, size, "%d", (int)info->nice_value);
		break;
	case PS_FIELD_PRIORITY:
		(void)snprintf(buffer, size, "%d", 20 + (int)info->nice_value);
		break;
	case PS_FIELD_TIME:
		ps_time(info->cpu_ticks / KERN_PROCESS_TIMES_HZ, buffer, size);
		break;
	case PS_FIELD_TTY:
		/* The name of the terminal's node, or "?" for none or one not known. */
		ps_tty_name(info->has_controlling_terminal, buffer, size);
		break;
	case PS_FIELD_STATE:
		(void)snprintf(buffer, size, "%c",
		    ps_state_letter(info->state, info->threads,
		        info->sleeping_threads, info->uninterruptible_threads,
		        info->command[0] == '\0'));
		break;
	case PS_FIELD_WCHAN:
		/* Where the process waits: an address for root, "-" for others. */
		ps_wchan_text(buffer, size, info->wait_pc);
		break;
	case PS_FIELD_COMM:
		/* The command, argv[0] (the kernel's own processes have none). */
		if (info->command[0] != '\0') {
			(void)snprintf(buffer, size, "%s", info->command);
		} else {
			(void)snprintf(buffer, size, "kernel");
		}

		break;
	case PS_FIELD_ARGS:
		/* The command line, or the command when there is none. */
		if (process->arguments[0] != '\0') {
			(void)snprintf(buffer, size, "%s", process->arguments);
		} else if (info->command[0] != '\0') {
			(void)snprintf(buffer, size, "%s", info->command);
		} else {
			(void)snprintf(buffer, size, "kernel");
		}

		break;
	}
}

/* Writes a time in seconds as XCU's [dd-]hh:mm:ss. */
static void
ps_time(
	unsigned long long seconds,
	char *buffer,
	size_t size)
{
	unsigned long long days;

	/* Days only when there is at least one. */
	days = seconds / 86400U;
	if (days != 0) {
		(void)snprintf(buffer, size, "%llu-%02llu:%02llu:%02llu", days, seconds / 3600U % 24U, seconds / 60U % 60U, seconds % 60U);
	} else {
		(void)snprintf(buffer, size, "%02llu:%02llu:%02llu", seconds / 3600U, seconds / 60U % 60U, seconds % 60U);
	}
}

/*
 * Writes one cell in its column's width: a number to the right, text to
 * the left; the last column's text is not padded.
 */
static int
ps_print_cell(
	struct ps_line *line,
	const struct ps_column *column,
	const char *text,
	int last)
{
	size_t length;
	size_t padding;
	int error;

	/* What is left of the column's width after the text. */
	length = strlen(text);
	padding = 0;
	if (column->width > length) {
		padding = column->width - length;
	}

	/* Aligns a number to the right. */
	if (column->numeric) {
		error = ps_line_pad(line, padding);
		if (error != 0) {
			return error;
		}

		/* Then the number. */
		return ps_line_append(line, text, length);
	}

	/* Pads text to the left but in the last column. */
	error = ps_line_append(line, text, length);
	if (error != 0 || last) {
		return error;
	}

	/* Then the padding. */
	return ps_line_pad(line, padding);
}

/* Writes the usage. */
static void
ps_usage(
	void)
{
	/* The options ps takes. */
	fprintf(stderr, "usage: ps [aluwx] [-aAdeflw] [-g grouplist] [-G grouplist] [-n namelist] [-o format]... "
			"[-p proclist] [-t termlist] [-u userlist] [-U userlist]\n");
}
