/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of what ps does with terminals and the width of a line
 * (userland/base/ps/main.c): -t turns terminal names into device numbers
 * and selects the processes on them, the terminal column writes the name of
 * the node that has a process's terminal number, and a line is cut at a
 * limit that COLUMNS and -w move.  The expected values are worked out from
 * the rules -- the device numbers of the fake /dev below, the limit
 * max(LINE_MAX, columns) with COLUMNS and -w, a cut that never splits a
 * UTF-8 character -- not taken from the code.
 *
 * main.c is included, not linked, so that the check can put a fake /dev in
 * place of stat, opendir, readdir and closedir.
 *
 * cc -std=c99 -D_GNU_SOURCE -O1 -Wall -Wextra -Werror -Iinclude \
 *    -fsanitize=address,undefined -fno-sanitize-recover=all \
 *    tests/ps-terminal-host-test.c userland/base/ps/snapshot.c \
 *    userland/base/ps/state.c -o <out> && <out>
 *
 * The last line is "ps-terminal-host-test: PASS".
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

/* The fake /dev: what the calls ps makes on it give. */
static int fake_stat(const char *path, struct stat *status);
static DIR *fake_opendir(const char *path);
static struct dirent *fake_readdir(DIR *directory);
static int fake_closedir(DIR *directory);

#define stat(path, status) fake_stat(path, status)
#define opendir(path) fake_opendir(path)
#define readdir(directory) fake_readdir(directory)
#define closedir(directory) fake_closedir(directory)
#define main ps_main
#ifndef PS_MAIN_SOURCE
#define PS_MAIN_SOURCE "../userland/base/ps/main.c"
#endif
#include PS_MAIN_SOURCE
#undef main
#undef stat
#undef opendir
#undef readdir
#undef closedir

/* The device numbers the kernel gives its terminals. */
#define DEVICE_CONSOLE	0x00010000U
#define DEVICE_TTYV0	0x00010010U
#define DEVICE_TTYV1	0x00010011U
#define DEVICE_TTY	0x00010020U
#define DEVICE_PTS3	0x00020003U
#define DEVICE_PTS4	0x00020004U
#define DEVICE_TTYU0	0x001c0000U
#define DEVICE_TTYU1	0x001c0001U
#define DEVICE_NULL	0x00030001U

/* One node of the fake /dev: its path, whether it is a character device, and its number. */
struct fake_node {
	const char *path;
	int character;
	uint32_t device;
};

static const struct fake_node fake_nodes[] = {
	{ "/dev/console", 1, DEVICE_CONSOLE },
	{ "/dev/ttyv0", 1, DEVICE_TTYV0 },
	{ "/dev/ttyv1", 1, DEVICE_TTYV1 },
	{ "/dev/tty", 1, DEVICE_TTY },
	{ "/dev/ttyU0", 1, DEVICE_TTYU0 },
	{ "/dev/ttyU1", 1, DEVICE_TTYU1 },
	{ "/dev/null", 1, DEVICE_NULL },
	{ "/dev/data", 0, 0U },
	{ "/dev/pts", 0, 0U },
	{ "/dev/pts/3", 1, DEVICE_PTS3 },
	{ "/dev/pts/4", 1, DEVICE_PTS4 }
};

/* The names /dev and /dev/pts list, ended by NULL. */
static const char *const fake_dev_names[] = {
	".", "..", "console", "ttyv0", "ttyv1", "ttyU0", "ttyU1", "tty", "null", "data", "pts", NULL
};
static const char *const fake_pts_names[] = {
	".", "..", "3", "4", NULL
};

/* The directory being read and how far. */
static const char *const *fake_names;
static size_t fake_next;
static int fake_open;

/* The number of checks that failed, and made. */
static unsigned failures;
static unsigned checks;

static void check_number(const char *what, uint64_t actual, uint64_t expected);
static void check_text(const char *what, const char *actual, const char *expected);
static void reset(struct ps_request *request);
static int parse(struct ps_request *request, const char *first, const char *second);
static int selects(const struct ps_request *request, uint32_t device);
static char *capture_put(const char *text, size_t length, size_t limit, size_t *written);
static void check_put(const char *what, const char *text, size_t length, size_t limit, size_t expected);
static void check_cell(const char *what, int numeric, int last, const char *text, const char *expected);
static void check_tty(const char *what, uint32_t device, const char *expected);
static int stderr_begin(void);
static void stderr_end(int saved, char *buffer, size_t size);

/*
 * Runs the checks and reports PASS or FAIL.
 */
int
main(
	void)
{
	struct ps_request request;
	char message[256];
	char line[4200];
	int saved;
	size_t i;

	/* 1: -t ttyv0 selects the processes on ttyv0 only. */
	reset(&request);
	check_number("-t ttyv0: parsed", (uint64_t)parse(&request, "-t", "ttyv0"), 0U);
	check_number("-t ttyv0: ttyv0", (uint64_t)selects(&request, DEVICE_TTYV0), 1U);
	check_number("-t ttyv0: ttyv1", (uint64_t)selects(&request, DEVICE_TTYV1), 0U);
	check_number("-t ttyv0: pts/3", (uint64_t)selects(&request, DEVICE_PTS3), 0U);
	check_number("-t ttyv0: no terminal", (uint64_t)selects(&request, 0U), 0U);
	check_number("-t ttyv0: failed", (uint64_t)request.terms.failed, 0U);

	/* A serial port is named by its node, with or without the "tty" and the /dev. */
	reset(&request);
	check_number("-t ttyU0: parsed", (uint64_t)parse(&request, "-t", "ttyU0"), 0U);
	check_number("-t ttyU0: ttyU0", (uint64_t)selects(&request, DEVICE_TTYU0), 1U);
	check_number("-t ttyU0: ttyU1", (uint64_t)selects(&request, DEVICE_TTYU1), 0U);
	check_number("-t ttyU0: ttyv0", (uint64_t)selects(&request, DEVICE_TTYV0), 0U);
	check_number("-t ttyU0: failed", (uint64_t)request.terms.failed, 0U);
	reset(&request);
	check_number("-t U1: parsed", (uint64_t)parse(&request, "-t", "U1"), 0U);
	check_number("-t U1: ttyU1", (uint64_t)selects(&request, DEVICE_TTYU1), 1U);
	check_number("-t U1: ttyU0", (uint64_t)selects(&request, DEVICE_TTYU0), 0U);
	reset(&request);
	check_number("-t /dev/ttyU1,ttyv1: parsed", (uint64_t)parse(&request, "-t", "/dev/ttyU1,ttyv1"), 0U);
	check_number("-t /dev/ttyU1,ttyv1: ttyU1", (uint64_t)selects(&request, DEVICE_TTYU1), 1U);
	check_number("-t /dev/ttyU1,ttyv1: ttyv1", (uint64_t)selects(&request, DEVICE_TTYV1), 1U);
	check_number("-t /dev/ttyU1,ttyv1: ttyU0", (uint64_t)selects(&request, DEVICE_TTYU0), 0U);

	/* 2: -t v0 is the same, the "tty" being left off. */
	reset(&request);
	check_number("-t v0: parsed", (uint64_t)parse(&request, "-t", "v0"), 0U);
	check_number("-t v0: ttyv0", (uint64_t)selects(&request, DEVICE_TTYV0), 1U);
	check_number("-t v0: ttyv1", (uint64_t)selects(&request, DEVICE_TTYV1), 0U);
	check_number("-t v0: failed", (uint64_t)request.terms.failed, 0U);

	/* 3: a comma separates names. */
	reset(&request);
	check_number("-t pts/3,pts/4: parsed", (uint64_t)parse(&request, "-t", "pts/3,pts/4"), 0U);
	check_number("-t pts/3,pts/4: pts/3", (uint64_t)selects(&request, DEVICE_PTS3), 1U);
	check_number("-t pts/3,pts/4: pts/4", (uint64_t)selects(&request, DEVICE_PTS4), 1U);
	check_number("-t pts/3,pts/4: ttyv0", (uint64_t)selects(&request, DEVICE_TTYV0), 0U);

	/* 4: a blank separates names too. */
	reset(&request);
	check_number("-t 'pts/3 v1': parsed", (uint64_t)parse(&request, "-t", "pts/3 v1"), 0U);
	check_number("-t 'pts/3 v1': pts/3", (uint64_t)selects(&request, DEVICE_PTS3), 1U);
	check_number("-t 'pts/3 v1': ttyv1", (uint64_t)selects(&request, DEVICE_TTYV1), 1U);
	check_number("-t 'pts/3 v1': pts/4", (uint64_t)selects(&request, DEVICE_PTS4), 0U);

	/* 5: the console is the first virtual terminal, by either spelling, not the console's own node. */
	reset(&request);
	check_number("-t console: parsed", (uint64_t)parse(&request, "-t", "console"), 0U);
	check_number("-t console: ttyv0", (uint64_t)selects(&request, DEVICE_TTYV0), 1U);
	check_number("-t console: ttyv1", (uint64_t)selects(&request, DEVICE_TTYV1), 0U);
	check_number("-t console: failed", (uint64_t)request.terms.failed, 0U);
	reset(&request);
	check_number("-t /dev/console: parsed", (uint64_t)parse(&request, "-t", "/dev/console"), 0U);
	check_number("-t /dev/console: ttyv0", (uint64_t)selects(&request, DEVICE_TTYV0), 1U);

	/* A path under /dev is taken as it stands. */
	reset(&request);
	check_number("-t /dev/pts/4: parsed", (uint64_t)parse(&request, "-t", "/dev/pts/4"), 0U);
	check_number("-t /dev/pts/4: pts/4", (uint64_t)selects(&request, DEVICE_PTS4), 1U);

	/* 6: a name that is no terminal is told of once, selects nothing and fails the run. */
	reset(&request);
	saved = stderr_begin();
	check_number("-t nosuch: parsed", (uint64_t)parse(&request, "-t", "nosuch"), 0U);
	stderr_end(saved, message, sizeof(message));
	check_text("-t nosuch: message", message, "ps: nosuch: unknown terminal\n");
	check_number("-t nosuch: given", (uint64_t)request.terms.given, 1U);
	check_number("-t nosuch: count", request.terms.count, 0U);
	check_number("-t nosuch: failed", (uint64_t)request.terms.failed, 1U);
	check_number("-t nosuch: ttyv0", (uint64_t)selects(&request, DEVICE_TTYV0), 0U);
	check_number("-t nosuch: no terminal", (uint64_t)selects(&request, 0U), 0U);

	/* A name that is a node but not a character device is no terminal either, and a good name beside it still counts. */
	reset(&request);
	saved = stderr_begin();
	check_number("-t data,v1: parsed", (uint64_t)parse(&request, "-t", "data,v1"), 0U);
	stderr_end(saved, message, sizeof(message));
	check_text("-t data,v1: message", message, "ps: data: unknown terminal\n");
	check_number("-t data,v1: failed", (uint64_t)request.terms.failed, 1U);
	check_number("-t data,v1: ttyv1", (uint64_t)selects(&request, DEVICE_TTYV1), 1U);

	/* An empty -t list is a usage error. */
	reset(&request);
	saved = stderr_begin();
	check_number("-t '': refused", (uint64_t)(parse(&request, "-t", "") != 0), 1U);
	stderr_end(saved, message, sizeof(message));

	/* A first word without a hyphen: a and x together are every process, and an option may follow. */
	reset(&request);
	check_number("ax: parsed", (uint64_t)parse(&request, "ax", NULL), 0U);
	check_number("ax: every process", (uint64_t)request.every, 1U);
	check_number("ax: no terminal", (uint64_t)selects(&request, 0U), 1U);
	check_number("ax: columns", request.column_count, 5U);
	reset(&request);
	check_number("auxww: parsed", (uint64_t)parse(&request, "auxww", NULL), 0U);
	check_number("auxww: columns", request.column_count, 8U);
	check_number("auxww: wide", (uint64_t)request.wide, 2U);
	reset(&request);
	check_number("ax -l: parsed", (uint64_t)parse(&request, "ax", "-l"), 0U);
	check_number("ax -l: columns", request.column_count, 10U);
	reset(&request);
	check_number("x: parsed", (uint64_t)parse(&request, "x", NULL), 0U);
	check_number("x: not every process", (uint64_t)request.every, 0U);
	check_number("x: one user", request.effective_users.count, 1U);
	reset(&request);
	check_number("aq: refused", (uint64_t)(parse(&request, "aq", NULL) != 0), 1U);

	/* -w counts. */
	reset(&request);
	check_number("-w: parsed", (uint64_t)parse(&request, "-w", NULL), 0U);
	check_number("-w: count", (uint64_t)request.wide, 1U);
	reset(&request);
	{
		char *argv[] = { "ps", "-w", "-w", NULL };

		optind = 0;
		check_number("-w -w: parsed", (uint64_t)ps_parse_options(3, argv, &request), 0U);
		check_number("-w -w: count", (uint64_t)request.wide, 2U);
	}

	/* The terminal column: no terminal, a number with a node, a number with none, and a bare "has one". */
	check_tty("tty column: none", 0U, "?");
	check_tty("tty column: ttyv0", DEVICE_TTYV0, "ttyv0");
	check_tty("tty column: pts/3", DEVICE_PTS3, "pts/3");
	check_tty("tty column: pts/4", DEVICE_PTS4, "pts/4");
	check_tty("tty column: ttyU0", DEVICE_TTYU0, "ttyU0");
	check_tty("tty column: ttyU1", DEVICE_TTYU1, "ttyU1");
	check_tty("tty column: unknown serial number", 0x001c0007U, "?");
	check_tty("tty column: unknown number", 0x00020009U, "?");
	check_tty("tty column: the console's own number", DEVICE_CONSOLE, "?");
	check_tty("tty column: /dev/tty", DEVICE_TTY, "?");
	check_tty("tty column: a terminal without a node", 1U, "tty");

	/* The limit of a line: LINE_MAX at least, the width of COLUMNS when larger, none for -w -w. */
	check_number("limit: none", ps_line_limit(NULL, 0), 2048U);
	check_number("limit: COLUMNS=80", ps_line_limit("80", 0), 2048U);
	check_number("limit: COLUMNS=4000", ps_line_limit("4000", 0), 4000U);
	check_number("limit: COLUMNS=abc", ps_line_limit("abc", 0), 2048U);
	check_number("limit: COLUMNS=0", ps_line_limit("0", 0), 2048U);
	check_number("limit: COLUMNS=-5", ps_line_limit("-5", 0), 2048U);
	check_number("limit: -w", ps_line_limit("80", 1), 2048U);
	check_number("limit: -w COLUMNS=4000", ps_line_limit("4000", 1), 4000U);
	check_number("limit: -w -w", ps_line_limit("80", 2), 0U);
	check_number("limit: -w -w -w", ps_line_limit("4000", 3), 0U);

	/* 9: a line of 3000 bytes is cut to 2048 with COLUMNS=80 and no -w. */
	memset(line, 'a', 3000);
	line[3000] = '\0';
	check_put("cut at LINE_MAX", line, 3000, ps_line_limit("80", 0), 2048U);

	/* 10: COLUMNS=4000 raises the limit to 4000. */
	memset(line, 'a', 4100);
	line[4100] = '\0';
	check_put("cut at COLUMNS", line, 4100, ps_line_limit("4000", 0), 4000U);
	check_put("under COLUMNS", line, 3500, ps_line_limit("4000", 0), 3500U);

	/* 11: -w -w cuts nothing. */
	memset(line, 'a', 3000);
	line[3000] = '\0';
	check_put("-w -w", line, 3000, ps_line_limit("80", 2), 3000U);

	/* 12: a 3-byte character that crosses the limit is left out whole. */
	for (i = 0; i < 2046U; i++)
		line[i] = 'a';
	line[2046] = (char)0xE3;
	line[2047] = (char)0x81;
	line[2048] = (char)0x82;
	line[2049] = 'b';
	line[2050] = '\0';
	check_put("utf-8 across the limit", line, 2050, 2048U, 2046U);

	/* A character that ends exactly at the limit stays. */
	for (i = 0; i < 2045U; i++)
		line[i] = 'a';
	line[2045] = (char)0xE3;
	line[2046] = (char)0x81;
	line[2047] = (char)0x82;
	line[2048] = 'b';
	line[2049] = '\0';
	check_put("utf-8 at the limit", line, 2049, 2048U, 2048U);

	/* The newline is written after the cut line. */
	{
		size_t written;
		char *out;

		out = capture_put("abcdef", 6, 4, &written);
		check_number("cut: written", written, 5U);
		if (out != NULL)
			check_text("cut: text", out, "abcd\n");
		free(out);
	}

	/* A header and a row are made of padded cells. */
	check_cell("cell: number right", 1, 0, "12", "   12");
	check_cell("cell: text left", 0, 0, "ab", "ab   ");
	check_cell("cell: last unpadded", 0, 1, "ab", "ab");
	check_cell("cell: wider than the column", 0, 0, "abcdefg", "abcdefg");

	/* Reports the result. */
	if (failures != 0U) {
		printf("ps-terminal-host-test: FAIL (%u of %u checks failed)\n", failures, checks);
		return 1;
	}

	printf("ps-terminal-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* Finds the node of a path in the fake /dev. */
static const struct fake_node *
fake_find(
	const char *path)
{
	size_t index;

	for (index = 0; index < sizeof(fake_nodes) / sizeof(fake_nodes[0]); index++) {
		if (strcmp(fake_nodes[index].path, path) == 0)
			return &fake_nodes[index];
	}

	return NULL;
}

/* Stands in for stat: a node of the fake /dev is a character device with its number, or a plain file or directory. */
static int
fake_stat(
	const char *path,
	struct stat *status)
{
	const struct fake_node *node;

	node = fake_find(path);
	if (node == NULL) {
		errno = ENOENT;
		return -1;
	}

	memset(status, 0, sizeof(*status));
	if (node->character) {
		status->st_mode = S_IFCHR | 0600;
		status->st_rdev = (dev_t)node->device;
	} else if (strcmp(path, "/dev/pts") == 0) {
		status->st_mode = S_IFDIR | 0755;
	} else {
		status->st_mode = S_IFREG | 0644;
	}

	return 0;
}

/* Stands in for opendir: /dev and /dev/pts only, one at a time. */
static DIR *
fake_opendir(
	const char *path)
{
	if (fake_open != 0) {
		errno = EMFILE;
		return NULL;
	}

	if (strcmp(path, "/dev") == 0) {
		fake_names = fake_dev_names;
	} else if (strcmp(path, "/dev/pts") == 0) {
		fake_names = fake_pts_names;
	} else {
		errno = ENOENT;
		return NULL;
	}

	fake_next = 0;
	fake_open = 1;
	return (DIR *)&fake_open;
}

/* Stands in for readdir: the next name of the directory opened. */
static struct dirent *
fake_readdir(
	DIR *directory)
{
	static struct dirent entry;

	(void)directory;
	if (fake_names[fake_next] == NULL)
		return NULL;

	memset(&entry, 0, sizeof(entry));
	snprintf(entry.d_name, sizeof(entry.d_name), "%s", fake_names[fake_next]);
	fake_next++;
	return &entry;
}

/* Stands in for closedir. */
static int
fake_closedir(
	DIR *directory)
{
	(void)directory;
	fake_open = 0;
	return 0;
}

/* Counts a check that a number equals the expected one. */
static void
check_number(
	const char *what,
	uint64_t actual,
	uint64_t expected)
{
	checks++;
	if (actual != expected) {
		printf("FAIL %s: got %llu, want %llu\n", what, (unsigned long long)actual, (unsigned long long)expected);
		failures++;
	}
}

/* Counts a check that a text equals the expected one. */
static void
check_text(
	const char *what,
	const char *actual,
	const char *expected)
{
	checks++;
	if (strcmp(actual, expected) != 0) {
		printf("FAIL %s: got \"%s\", want \"%s\"\n", what, actual, expected);
		failures++;
	}
}

/* Makes a request empty. */
static void
reset(
	struct ps_request *request)
{
	memset(request, 0, sizeof(*request));
}

/* Reads the options "ps first second" (second may be NULL) into a request.  Returns what ps_parse_options does. */
static int
parse(
	struct ps_request *request,
	const char *first,
	const char *second)
{
	char *argv[4];
	int argc;

	argv[0] = "ps";
	argv[1] = (char *)first;
	argc = 2;
	if (second != NULL) {
		argv[2] = (char *)second;
		argc = 3;
	}

	argv[argc] = NULL;
	optind = 0;
	return ps_parse_options(argc, argv, request);
}

/* Tells whether a request selects a process on a terminal of a device number. */
static int
selects(
	const struct ps_request *request,
	uint32_t device)
{
	static struct ps_process process;

	memset(&process, 0, sizeof(process));
	process.info.pid = 100;
	process.info.session = 50;
	process.info.uid = 1000U;
	process.info.has_controlling_terminal = device;

	/* The caller's session is not the process's, so only a selection can pick it. */
	return ps_selected(request, &process, 7);
}

/* Writes a line through ps_line_put into memory.  Returns what it wrote (to be freed), and its size. */
static char *
capture_put(
	const char *text,
	size_t length,
	size_t limit,
	size_t *written)
{
	char *buffer;
	size_t size;
	FILE *out;

	buffer = NULL;
	size = 0;
	out = open_memstream(&buffer, &size);
	if (out == NULL) {
		*written = 0;
		return NULL;
	}

	ps_line_put(out, text, length, limit);
	fclose(out);
	*written = size;
	return buffer;
}

/* Checks that a line comes out cut to expected bytes and a newline. */
static void
check_put(
	const char *what,
	const char *text,
	size_t length,
	size_t limit,
	size_t expected)
{
	size_t written;
	char *out;

	out = capture_put(text, length, limit, &written);
	check_number(what, written, expected + 1U);
	if (out != NULL && written != 0U) {
		check_number(what, (unsigned char)out[written - 1U], '\n');
		check_number(what, (uint64_t)(memcmp(out, text, expected) == 0), 1U);
	}

	free(out);
}

/* Checks the text of a cell: one column of width 5. */
static void
check_cell(
	const char *what,
	int numeric,
	int last,
	const char *text,
	const char *expected)
{
	struct ps_line line;
	struct ps_column column;
	int error;

	memset(&line, 0, sizeof(line));
	memset(&column, 0, sizeof(column));
	column.numeric = numeric;
	column.width = 5;
	error = ps_print_cell(&line, &column, text, last);
	check_number(what, (uint64_t)error, 0U);
	if (line.length == strlen(expected))
		check_number(what, (uint64_t)(memcmp(line.data, expected, line.length) == 0), 1U);
	else
		check_number(what, line.length, strlen(expected));

	free(line.data);
}

/* Checks what the terminal column writes for a device number. */
static void
check_tty(
	const char *what,
	uint32_t device,
	const char *expected)
{
	struct ps_column column;
	struct ps_process process;
	char buffer[64];

	memset(&column, 0, sizeof(column));
	memset(&process, 0, sizeof(process));
	column.kind = PS_FIELD_TTY;
	process.info.has_controlling_terminal = device;
	ps_value(&column, &process, buffer, sizeof(buffer));
	check_text(what, buffer, expected);
}

/* The read end of the pipe stderr is sent to, while it is. */
static int stderr_pipe[2];

/* Sends stderr into a pipe.  Returns the descriptor to restore. */
static int
stderr_begin(void)
{
	int saved;

	fflush(stderr);
	if (pipe(stderr_pipe) != 0)
		return -1;
	saved = dup(STDERR_FILENO);
	dup2(stderr_pipe[1], STDERR_FILENO);
	close(stderr_pipe[1]);
	return saved;
}

/* Puts stderr back and reads what was written to it. */
static void
stderr_end(
	int saved,
	char *buffer,
	size_t size)
{
	ssize_t count;

	fflush(stderr);
	dup2(saved, STDERR_FILENO);
	close(saved);

	/* Reads without waiting: the write end is closed, so the end of the data is the end of the file. */
	count = read(stderr_pipe[0], buffer, size - 1U);
	if (count < 0)
		count = 0;
	buffer[count] = '\0';
	close(stderr_pipe[0]);
}
