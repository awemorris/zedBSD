/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line editor (userland/base/libedit/readline.c) on the escape sequences
 * a terminal's keys send.
 *
 * Each case gives the editor some bytes, Enter included, and names the line
 * it must return.  A key the editor does not know must leave no trace; the
 * keys it knows must still edit.  Run by tests/libedit-escape-host-test.sh.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

/* The editor reads the bytes of the case, and what it draws goes nowhere. */
static ssize_t test_read(int descriptor, void *data, size_t length);
static ssize_t test_write(int descriptor, const void *data, size_t length);

#define read test_read
#define write test_write
#include "userland/base/libedit/readline.c"
#undef read
#undef write

/* One case: the editing mode, the bytes typed and the line they make. */
struct key_case {
	int emacs;
	const char *typed;
	const char *line;
};

static const struct key_case cases[] = {
	/* Keys emacs mode does not know: F5, Insert, Page Up, Page Down, F1, F4. */
	{1, "ab\033[15~c\n", "abc"},
	{1, "ab\033[2~c\n", "abc"},
	{1, "ab\033[5~c\n", "abc"},
	{1, "ab\033[6~c\n", "abc"},
	{1, "ab\033OPc\n", "abc"},
	{1, "ab\033OSc\n", "abc"},

	/* F5 of the Linux console, Ctrl+Right, a paste's marks, a longer Delete. */
	{1, "ab\033[[Ec\n", "abc"},
	{1, "ab\033[1;5Cc\n", "abc"},
	{1, "\033[200~ab\033[201~c\n", "abc"},
	{1, "ab\033[D\033[33~c\n", "acb"},

	/* Alt with an arrow, as an escape before the arrow's own. */
	{1, "ab\033\033[Dc\n", "acb"},

	/* The keys it knows. */
	{1, "ab\033[Dc\n", "acb"},
	{1, "ab\033[Hc\033[Fd\n", "cabd"},
	{1, "ab\033[D\033[D\033[3~c\n", "cb"},
	{1, "ab cd\033\177e\n", "ab e"},

	/* A control character ends a sequence that was cut short, and the line goes on. */
	{1, "ab\033[15\nc\n", "abc"},

	/* The same keys in vi mode, which the escape puts in command mode. */
	{0, "ab\033[15~ic\n", "acb"},
	{0, "ab\033[3~ic\n", "acb"},
	{0, "ab\033OPic\n", "acb"},
	{0, "ab\033OSic\n", "acb"},
	{0, "ab\033[[Eic\n", "acb"},
	{0, "ab\033[1;5Dic\n", "acb"},
	{0, "abc\033[Dix\n", "axbc"},
	{0, "ab\033\033[Dic\n", "cab"},

	/* An escape of its own, then a count and a command. */
	{0, "abcd\0332hrx\n", "axcd"}
};

/* The bytes of the case that are still to be read. */
static const char *input;

/* Gives the editor the next byte of the case, and the end of input after the last. */
static ssize_t
test_read(
	int descriptor,
	void *data,
	size_t length)
{
	(void)descriptor;
	if (length == 0U || *input == '\0')
		return 0;

	memcpy(data, input, 1U);
	input++;
	return 1;
}

/* Takes what the editor draws. */
static ssize_t
test_write(
	int descriptor,
	const void *data,
	size_t length)
{
	(void)descriptor;
	(void)data;
	return (ssize_t)length;
}

int
main(
	void)
{
	size_t index;
	size_t count;
	unsigned failures;
	int differs;
	char *line;

	/* Types each case and compares the line that comes back. */
	failures = 0U;
	count = sizeof(cases) / sizeof(cases[0]);
	for (index = 0U; index < count; index++) {
		rl_editing_mode = cases[index].emacs;
		input = cases[index].typed;
		line = readline("");
		differs = 1;
		if (line != NULL)
			differs = strcmp(line, cases[index].line);
		if (differs != 0) {
			failures++;
			printf("case %zu: \"%s\", expected \"%s\"\n", index,
			    line != NULL ? line : "(end)", cases[index].line);
		}

		free(line);
	}

	/* Reports the outcome. */
	printf("libedit-escape: %zu cases, %u failures\n", count, failures);
	if (failures != 0U)
		return 1;
	return 0;
}
