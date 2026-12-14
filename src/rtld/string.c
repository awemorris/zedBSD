/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD userland string component.
 */

#include "src/rtld/rtld.h"

/*
 * Implements the rtld strlen operation.
 */
size_t
rtld_strlen(
	const char *s)
{
	size_t n;

	n = 0;

	/* Handles the s availability. */
	if (s != NULL) {
		/* Continue while the operation condition remains true. */
		while (s[n] != '\0')
			n++;
	}

	/* Returns the computed result. */
	return n;
}

/*
 * Tells whether a character separates the entries of a preload list.
 * LD_PRELOAD separates its entries with spaces, tabs and colons.  The
 * characters are compared one by one, with no string literal, so that
 * the function works before the bootstrap relocation of any platform.
 */
static int
list_separator(
	char c)
{
	/* A space separates the entries. */
	if (c == ' ')
		return 1;

	/* A tab separates the entries. */
	if (c == '\t')
		return 1;

	/* A colon separates the entries. */
	if (c == ':')
		return 1;

	/* Any other character belongs to an entry. */
	return 0;
}

/*
 * Implements the rtld list next operation.
 *
 * Takes the next entry of a list separated by spaces, tabs and colons.
 * Leading, trailing and repeated separators produce no empty entry.
 * Returns the start of the entry and stores its length, and moves the
 * cursor past the entry.  Returns NULL when no entry remains.
 */
const char *
rtld_list_next(
	const char **cursor,
	size_t *length)
{
	const char *position;
	const char *start;

	/* Handles the arguments availability. */
	if (cursor == NULL || length == NULL)
		return NULL;

	/* Handles the list availability. */
	if (*cursor == NULL) {
		*length = 0;
		return NULL;
	}
	position = *cursor;

	/* Skips the separators before the entry. */
	while (list_separator(position[0]))
		position++;

	/* Reports that the list has no more entries. */
	if (position[0] == '\0') {
		*cursor = position;
		*length = 0;
		return NULL;
	}
	start = position;

	/* Finds the end of the entry. */
	while (position[0] != '\0' && !list_separator(position[0]))
		position++;

	/* Returns the entry and leaves the cursor after it. */
	*cursor = position;
	*length = (size_t)(position - start);
	return start;
}

/*
 * Implements the rtld strcmp operation.
 */
int
rtld_strcmp(
	const char *a,
	const char *b)
{
	/* Continue while the operation condition remains true. */
	while (*a != '\0' && *a == *b) {
		a++;
		b++;
	}

	/* Returns the computed result. */
	return (unsigned char)*a - (unsigned char)*b;
}

/*
 * Implements the rtld memcpy operation.
 */
void *
rtld_memcpy(
	void *destination,
	const void *source,
	size_t size)
{
	unsigned char *d;
	const unsigned char *s;

	/* Process each remaining element. */
	d = destination;
	s = source;
	while (size-- != 0)
		*d++ = *s++;
	/* Returns the computed result. */
	return destination;
}

/*
 * Implements the rtld memset operation.
 */
void *
rtld_memset(
	void *destination,
	int value,
	size_t size)
{
	unsigned char *d;

	/* Process each remaining element. */
	d = destination;
	while (size-- != 0)
		*d++ = (unsigned char)value;
	/* Returns the computed result. */
	return destination;
}

/*
 * GCC may lower aggregate copies and clears to the conventional libc entry points even when the runtime linker itself only calls the rtld_* helpers. The interpreter is self-contained, so provide those compiler libcalls here rather than leaving a bootstrap dependency on libc.so.
 */
void *
memcpy(
	void *destination,
	const void *source,
	size_t size)
{
	void *function_result;

	/* Obtains the rtld memcpy result. */
	function_result = rtld_memcpy(destination, source, size);

	/* Returns the computed result. */
	return function_result;
}

/*
 * Implements the memset operation.
 */
void *
memset(
	void *destination,
	int value,
	size_t size)
{
	void *function_result;

	/* Obtains the rtld memset result. */
	function_result = rtld_memset(destination, value, size);

	/* Returns the computed result. */
	return function_result;
}
