/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pager (userland/base/common/pager.c) for
 * tests/libc-wcwidth-host-test.c: its measure of a character, and a row it
 * draws (put_line, which is static), where a combining mark after the
 * character in the last column has to be written too.  It is built by
 * tests/libc-wcwidth-host-test.sh with the host's headers.
 */

#include <stdio.h>
#include <string.h>

/* The pager writes to the test. */
#define command_write_all test_pager_write
#include "userland/base/common/pager.c"
#undef command_write_all

/* One line, the columns it is drawn in, and the bytes written for it. */
struct test_row {
	const char *name;
	const char *line;
	unsigned columns;
	const char *row;
};

unsigned test_pager_rows(void);

static const struct test_row rows[] = {
	{ "a mark on the last column", "ab\xe3\x81\x8b\xe3\x82\x99x\n", 4U,
	  "ab\xe3\x81\x8b\xe3\x82\x99\033[K\n" },
	{ "a mark on a character that does not fit", "ab\xe3\x81\x8b\xe3\x82\x99x\n", 3U,
	  "ab\033[K\n" }
};

/* What the pager has written. */
static unsigned char written[128];
static size_t written_length;

/*
 * Keeps what the pager writes.
 */
int
test_pager_write(
	int descriptor,
	const void *data,
	size_t length)
{
	(void)descriptor;
	if (length > sizeof(written) - written_length)
		return -1;
	memcpy(written + written_length, data, length);
	written_length += length;

	/* Succeeded: all of it. */
	return 0;
}

/*
 * Draws each line and tells how many were written wrong.
 */
unsigned
test_pager_rows(
	void)
{
	const struct test_row *test;
	struct document document;
	off_t start;
	size_t index;
	unsigned failures;
	int status;

	failures = 0;
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		test = &rows[index];

		/* A document of one line kept in memory. */
		memset(&document, 0, sizeof(document));
		start = 0;
		document.line = &start;
		document.lines = 1;
		document.memory = (unsigned char *)test->line;
		document.size = (off_t)strlen(test->line);

		/* Draws it. */
		written_length = 0;
		status = put_line(&document, 0, test->columns, 0, 0);
		if (status != 0 || written_length != strlen(test->row) ||
		    memcmp(written, test->row, written_length) != 0) {
			printf("FAIL: pager row, %s\n", test->name);
			failures++;
		}
	}

	/* Succeeded: the rows that were wrong. */
	return failures;
}
