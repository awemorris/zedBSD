/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line editor's width of a character (char_width of
 * userland/base/libedit/readline.c, which is static) for
 * tests/libc-wcwidth-host-test.c.  It is built by
 * tests/libc-wcwidth-host-test.sh with the host's headers.
 */

#include "userland/base/libedit/readline.c"

size_t test_readline_width(const unsigned char *bytes, size_t size, size_t *used);

/*
 * Tells the columns and the bytes the line editor gives the character at
 * bytes.
 */
size_t
test_readline_width(
	const unsigned char *bytes,
	size_t size,
	size_t *used)
{
	size_t columns;

	/* The editor's own measure. */
	columns = char_width(bytes, size, used);

	/* Succeeded: the columns. */
	return columns;
}
