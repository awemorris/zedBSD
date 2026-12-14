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
 * Joins a directory and a path into one path.
 *
 * The two parts are separated by one slash, and the slash is not doubled
 * when the directory already ends in one (the root).  Any "./" at the start
 * of the path is dropped, so that a path found in the current directory
 * ("./libfoo.so") becomes "/dir/libfoo.so" once the directory is the
 * current one.  The result is written with its terminating NUL to out.
 * Returns the length of the result, or 0 when an argument is missing or
 * empty or the result and its NUL do not fit in size bytes.
 */
size_t
rtld_path_join(
	char *out,
	size_t size,
	const char *directory,
	const char *path)
{
	size_t directory_length;
	size_t path_length;
	size_t separator;
	size_t i;

	/* Refuses a missing part. */
	if (out == NULL || size == 0 || directory == NULL || path == NULL)
		return 0;

	/* Drops the "./" the path starts with, as many as there are. */
	while (path[0] == '.' && path[1] == '/') {
		path += 2;

		/* Skips the slashes that follow one, so that none is doubled. */
		while (path[0] == '/')
			path++;
	}
	directory_length = rtld_strlen(directory);
	path_length = rtld_strlen(path);

	/* Refuses an empty part: there is nothing to join. */
	if (directory_length == 0 || path_length == 0)
		return 0;

	/* A directory that ends in a slash needs no other. */
	separator = 1;
	if (directory[directory_length - 1U] == '/')
		separator = 0;

	/* Refuses a result that does not fit with its NUL. */
	if (directory_length >= size ||
	    separator + path_length >= size - directory_length)
		return 0;

	/* Writes the directory, the separator and the path. */
	for (i = 0; i < directory_length; i++)
		out[i] = directory[i];

	/* The separator, when the directory did not end in one. */
	if (separator != 0)
		out[directory_length] = '/';
	for (i = 0; i < path_length; i++)
		out[directory_length + separator + i] = path[i];
	out[directory_length + separator + path_length] = '\0';

	/* The length of the joined path. */
	return directory_length + separator + path_length;
}

/*
 * Tells how long a dynamic string token is at a place of a search entry.
 *
 * The token is a dollar sign and a name, written bare ("$ORIGIN", which
 * must be followed by a slash or the end of the entry, so that "$ORIGINX"
 * is another name) or in braces ("${ORIGIN}", which may be followed by
 * anything).  Returns the length of the token including the dollar sign,
 * or 0 when the name is not there.
 */
static size_t
token_length(
	const char *entry,
	size_t length,
	size_t at,
	const char *name)
{
	size_t name_length;
	size_t i;

	name_length = rtld_strlen(name);

	/* The braced form: a dollar sign, a brace, the name and a brace. */
	if (at + 2U < length && entry[at + 1U] == '{') {
		for (i = 0; i < name_length; i++) {
			/* A different name, or the entry ends in it. */
			if (at + 2U + i >= length ||
			    entry[at + 2U + i] != name[i])
				break;
		}
		if (i == name_length && at + 2U + name_length < length &&
		    entry[at + 2U + name_length] == '}')
			return name_length + 3U;

		/* Another name, or the brace is not closed. */
		return 0;
	}

	/* The bare form: a dollar sign and the name. */
	for (i = 0; i < name_length; i++) {
		/* A different name, or the entry ends in it. */
		if (at + 1U + i >= length || entry[at + 1U + i] != name[i])
			return 0;
	}

	/* The name ends at a slash or at the end of the entry. */
	if (at + 1U + name_length < length &&
	    entry[at + 1U + name_length] != '/')
		return 0;
	return name_length + 1U;
}

/*
 * Appends text to the entry being expanded, with room kept for the NUL.
 * Returns 0, or -1 when the text does not fit.
 */
static int
expand_append(
	char *out,
	size_t size,
	size_t *used,
	const char *text,
	size_t text_length)
{
	size_t i;

	/* Refuses text that leaves no room for the NUL. */
	if (text_length >= size || *used >= size - text_length)
		return -1;

	/* Copies the text. */
	for (i = 0; i < text_length; i++)
		out[*used + i] = text[i];
	*used += text_length;
	return 0;
}

/*
 * Expands one entry of a library search list.
 *
 * $ORIGIN and ${ORIGIN} stand for the directory of the object that owns the
 * list, $LIB and ${LIB} for "lib", $PLATFORM and ${PLATFORM} for the
 * machine name, wherever they appear in the entry.  Any other "$" is kept.
 * The entry is left out (-1) when it is empty, when it names $ORIGIN and
 * there is no origin or the program is secure, when $PLATFORM has no value,
 * when the result is relative and the program is secure, and when the
 * result does not fit in size bytes with its NUL.  A $ORIGIN that cannot be
 * expanded is never kept as it is: that would name a directory of the
 * current directory that a caller could create.  The entry is not
 * terminated; its length is given.  Returns the length of the result
 * written to out, or -1.
 */
int
rtld_expand_search_entry(
	char *out,
	size_t size,
	const char *entry,
	size_t length,
	const char *origin,
	size_t origin_length,
	const char *platform,
	int secure)
{
	size_t at;
	size_t used;
	size_t token;
	int error;

	/* Refuses missing arguments and an empty entry. */
	if (out == NULL || size == 0 || entry == NULL || length == 0)
		return -1;
	used = 0;

	/* Walks the entry, expanding the tokens. */
	at = 0;
	while (at < length) {
		/* An ordinary character is kept. */
		if (entry[at] != '$') {
			error = expand_append(out, size, &used, entry + at, 1U);

			/* The result would not fit. */
			if (error != 0)
				return -1;
			at++;
			continue;
		}

		/* The directory of the owner. */
		token = token_length(entry, length, at, "ORIGIN");
		if (token != 0) {
			/* No origin to give, or a program that must not trust it. */
			if (secure != 0 || origin == NULL || origin_length == 0)
				return -1;
			error = expand_append(out, size, &used, origin,
					      origin_length);

			/* The result would not fit. */
			if (error != 0)
				return -1;
			at += token;
			continue;
		}

		/* The name of the library directory. */
		token = token_length(entry, length, at, "LIB");
		if (token != 0) {
			error = expand_append(out, size, &used, "lib", 3U);

			/* The result would not fit. */
			if (error != 0)
				return -1;
			at += token;
			continue;
		}

		/* The name of the machine. */
		token = token_length(entry, length, at, "PLATFORM");
		if (token != 0) {
			/* No name to give. */
			if (platform == NULL || platform[0] == '\0')
				return -1;
			error = expand_append(out, size, &used, platform,
					      rtld_strlen(platform));

			/* The result would not fit. */
			if (error != 0)
				return -1;
			at += token;
			continue;
		}

		/* Any other dollar sign is an ordinary character. */
		error = expand_append(out, size, &used, entry + at, 1U);

		/* The result would not fit. */
		if (error != 0)
			return -1;
		at++;
	}

	/* Refuses an expansion with nothing in it. */
	if (used == 0)
		return -1;

	/* A secure program takes no directory relative to where it was started. */
	if (secure != 0 && out[0] != '/')
		return -1;
	out[used] = '\0';
	return (int)used;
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
