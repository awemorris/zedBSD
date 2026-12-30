/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files a drop names (drop-path.h): the lines of a "text/uri-list" are
 * read one by one; comments, empty lines, other schemes and the files of
 * other machines are passed over.
 */

#include "drop-path.h"

#include <errno.h>
#include <string.h>

static int dp_next_line(const char *list, size_t length, size_t *cursor, const char **line, size_t *used);
static int dp_line(const char *line, size_t length, char *path, size_t size);
static int dp_digit(char character);

/*
 * Reads the path of the first file of a list, and counts the files.
 */
int
dp_first_path(
	const char *list,
	size_t length,
	char *path,
	size_t size,
	unsigned *files)
{
	const char *line;
	size_t cursor;
	size_t used;
	int more;
	int error;
	int first;

	/* Nothing read yet, whatever comes next. */
	if (path != NULL && size != 0U)
		path[0] = '\0';
	if (files != NULL)
		*files = 0U;
	if (list == NULL || path == NULL || files == NULL)
		return EINVAL;

	/* Each line of the list; the first file's path is kept, and every file is counted. */
	first = ENOENT;
	cursor = 0U;
	for (;;) {
		more = dp_next_line(list, length, &cursor, &line, &used);
		if (!more)
			break;

		/* The first file is decoded; the later ones are only counted. */
		if (*files == 0U)
			error = dp_line(line, used, path, size);
		else
			error = dp_line(line, used, NULL, 0U);
		if (error == ENOENT)
			continue;

		/* One more file of this machine; the first one's outcome is the answer. */
		if (*files == 0U)
			first = error;
		*files += 1U;
	}

	/* A list without a file, or a first path that cannot be given, gives no path. */
	if (first != 0) {
		if (size != 0U)
			path[0] = '\0';
		return first;
	}

	/* Succeeded: the path of the first file. */
	return 0;
}

/*
 * Reads the next file of a list, from *cursor on.
 */
int
dp_next_path(
	const char *list,
	size_t length,
	size_t *cursor,
	char *path,
	size_t size,
	unsigned *skipped)
{
	const char *line;
	size_t used;
	int more;
	int error;

	/* Nothing read yet, whatever comes next. */
	if (path != NULL && size != 0U)
		path[0] = '\0';
	if (list == NULL || cursor == NULL || path == NULL || skipped == NULL)
		return EINVAL;

	/* The lines from the cursor on, until one names a file whose path can be given. */
	for (;;) {
		more = dp_next_line(list, length, cursor, &line, &used);
		if (!more)
			break;

		/* Its path, or the line passed over. */
		error = dp_line(line, used, path, size);
		if (error == 0)
			return 0;
		*skipped += 1U;
	}

	/* The end of the list: no path. */
	if (size != 0U)
		path[0] = '\0';
	return ENOENT;
}

/*
 * Gives the next line of a list that may name something, from *cursor on,
 * without its line end, and moves the cursor past it: empty lines and
 * comments are passed over.  Returns 1, or 0 at the end of the list.
 */
static int
dp_next_line(
	const char *list,
	size_t length,
	size_t *cursor,
	const char **line,
	size_t *used)
{
	size_t start;
	size_t end;
	size_t bytes;

	/* Line by line. */
	while (*cursor < length) {
		/* The line's end, without the carriage return before it. */
		start = *cursor;
		end = start;
		while (end < length && list[end] != '\n')
			end++;
		bytes = end - start;
		while (bytes > 0U && list[start + bytes - 1U] == '\r')
			bytes--;

		/* The cursor past it. */
		*cursor = end;
		if (end < length)
			*cursor = end + 1U;

		/* An empty line or a comment names nothing. */
		if (bytes == 0U || list[start] == '#')
			continue;

		/* Succeeded: a line. */
		*line = list + start;
		*used = bytes;
		return 1;
	}

	/* The end of the list. */
	return 0;
}

/*
 * Reads one line: ENOENT when it does not name a file of this machine; with
 * a path to fill, the file's path decoded into it, or EINVAL for a NUL in it,
 * or ENAMETOOLONG; without one, only whether it names a file (0).
 */
static int
dp_line(
	const char *line,
	size_t length,
	char *path,
	size_t size)
{
	size_t index;
	size_t used;
	int differs;
	int high;
	int low;
	char byte;

	/* A file URI only. */
	if (length < 8U)
		return ENOENT;
	differs = strncmp(line, "file://", 7U);
	if (differs != 0)
		return ENOENT;

	/* Its host is none, or this machine's name for itself. */
	index = 7U;
	if (length - index >= 9U) {
		differs = strncmp(line + index, "localhost", 9U);
		if (differs == 0)
			index += 9U;
	}

	/* The path starts with its slash; anything else is another machine's. */
	if (index >= length || line[index] != '/')
		return ENOENT;
	if (path == NULL)
		return 0;

	/* The path's bytes, %XX turned back into the byte it stands for. */
	used = 0;
	while (index < length) {
		byte = line[index];
		high = -1;
		low = -1;
		if (byte == '%' && index + 2U < length) {
			high = dp_digit(line[index + 1U]);
			low = dp_digit(line[index + 2U]);
		}

		/* An escape, or the byte as it is. */
		if (high >= 0 && low >= 0) {
			byte = (char)(high * 16 + low);
			index += 3U;
		} else {
			index++;
		}

		/* A NUL would cut the path short. */
		if (byte == '\0')
			return EINVAL;

		/* Room for this byte and the NUL at the end. */
		if (used + 1U >= size)
			return ENAMETOOLONG;
		path[used] = byte;
		used++;
	}

	/* Succeeded: the path, ended. */
	path[used] = '\0';
	return 0;
}

/* Gives a hexadecimal digit's value, or -1. */
static int
dp_digit(
	char character)
{
	/* A decimal digit. */
	if (character >= '0' && character <= '9')
		return character - '0';

	/* A letter, in either case. */
	if (character >= 'a' && character <= 'f')
		return character - 'a' + 10;
	if (character >= 'A' && character <= 'F')
		return character - 'A' + 10;

	/* Not a digit. */
	return -1;
}
