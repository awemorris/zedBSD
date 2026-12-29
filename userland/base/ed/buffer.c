/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the 1-based line buffer for ed.
 */

#include "userland/base/ed/editor.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static char *copy_bytes(const char *text, size_t length);
static int buffer_reserve(struct ed_buffer *buffer, size_t needed);

/*
 * Initializes an empty buffer with current line 0.
 */
void
ed_buffer_init(
	struct ed_buffer *buffer)
{
	memset(buffer, 0, sizeof(*buffer));
}

/*
 * Frees every line's text buffer and resets the buffer to empty.
 */
void
ed_buffer_free(
	struct ed_buffer *buffer)
{
	size_t index;

	/* Frees every line's text buffer before releasing the line array. */
	for (index = 0; index < buffer->count; index++)
		free(buffer->lines[index].text);
	free(buffer->lines);
	ed_buffer_init(buffer);
}

/*
 * Inserts a line of the given byte length after 1-based line after_line.
 *
 * Passing after_line == 0 inserts before line 1.
 */
int
ed_buffer_insert(
	struct ed_buffer *buffer,
	size_t after_line,
	const char *text,
	size_t length)
{
	char *copy;
	int reserved;
	unsigned long id;

	/* Refuses an insertion past the end of the buffer. */
	if (after_line > buffer->count) {
		errno = EINVAL;
		return -1;
	}

	/* Copies the line bytes before growing the array. */
	copy = copy_bytes(text, length);
	if (copy == NULL)
		return -1;

	/* Ensures room for the new slot in the line array. */
	reserved = buffer_reserve(buffer, buffer->count + 1);
	if (reserved != 0) {
		free(copy);
		return -1;
	}

	/* Shifts trailing lines down and installs the new entry with a fresh id. */
	memmove(buffer->lines + after_line + 1,
		buffer->lines + after_line,
		(buffer->count - after_line) * sizeof(*buffer->lines));
	id = ++buffer->next_id;
	buffer->lines[after_line].text = copy;
	buffer->lines[after_line].length = length;
	buffer->lines[after_line].id = id;
	buffer->lines[after_line].selected = 0;
	buffer->count++;
	buffer->current = after_line + 1;

	/* Succeeded: the inserted line is now the current line. */
	return 0;
}

/*
 * Deletes the inclusive 1-based line range [first, last] from the buffer.
 */
int
ed_buffer_delete(
	struct ed_buffer *buffer,
	size_t first,
	size_t last)
{
	size_t index;
	size_t removed;

	/* Refuses an empty or out-of-range 1-based deletion. */
	if (first == 0 || first > last || last > buffer->count) {
		errno = EINVAL;
		return -1;
	}

	/* Releases the deleted lines' text buffers. */
	for (index = first - 1; index < last; index++)
		free(buffer->lines[index].text);

	/* Closes the gap left by the deleted lines. */
	removed = last - first + 1;
	memmove(buffer->lines + (first - 1),
		buffer->lines + last,
		(buffer->count - last) * sizeof(*buffer->lines));
	buffer->count -= removed;

	/* Sets the current line to the survivor nearest the deletion, or 0 if empty. */
	if (buffer->count == 0)
		buffer->current = 0;
	else if (first <= buffer->count)
		buffer->current = first;
	else
		buffer->current = buffer->count;

	/* Succeeded: the range was removed. */
	return 0;
}

/*
 * Replaces 1-based line_no with length bytes from text, preserving id and selected.
 */
int
ed_buffer_replace(
	struct ed_buffer *buffer,
	size_t line_no,
	const char *text,
	size_t length)
{
	char *copy;

	/* Refuses a 1-based line number outside the buffer. */
	if (line_no == 0 || line_no > buffer->count) {
		errno = EINVAL;
		return -1;
	}

	/* Copies the replacement bytes before releasing the old line. */
	copy = copy_bytes(text, length);
	if (copy == NULL)
		return -1;

	free(buffer->lines[line_no - 1].text);
	buffer->lines[line_no - 1].text = copy;
	buffer->lines[line_no - 1].length = length;
	buffer->current = line_no;

	/* Succeeded: the line was replaced. */
	return 0;
}

/*
 * Replaces destination with a deep copy of source, preserving ids and clearing selected.
 */
int
ed_buffer_copy(
	struct ed_buffer *destination,
	const struct ed_buffer *source)
{
	struct ed_buffer result;
	size_t index;
	int reserved;

	/* Prepares a temporary buffer so destination is untouched on failure. */
	ed_buffer_init(&result);
	reserved = buffer_reserve(&result, source->count);
	if (reserved != 0)
		return -1;

	/* Duplicates every line's bytes, length, and id; undo never inherits selected. */
	for (index = 0; index < source->count; index++) {
		result.lines[index].text = copy_bytes(source->lines[index].text,
						      source->lines[index].length);
		if (result.lines[index].text == NULL) {
			result.count = index;
			ed_buffer_free(&result);
			return -1;
		}
		result.lines[index].length = source->lines[index].length;
		result.lines[index].id = source->lines[index].id;
		result.lines[index].selected = 0;
	}

	/* Publishes the completed copy into destination. */
	result.count = source->count;
	result.current = source->current;
	result.next_id = source->next_id;
	ed_buffer_move(destination, &result);

	/* Succeeded: destination now holds an independent copy of source. */
	return 0;
}

/*
 * Moves ownership of source into destination, freeing destination's old contents.
 */
void
ed_buffer_move(
	struct ed_buffer *destination,
	struct ed_buffer *source)
{
	ed_buffer_free(destination);
	*destination = *source;
	ed_buffer_init(source);
}

/*
 * Moves the inclusive 1-based range [first, last] after 1-based line dest,
 * preserving each line's bytes, length, id, and selected flag.
 */
int
ed_buffer_move_lines(
	struct ed_buffer *buffer,
	size_t first,
	size_t last,
	size_t dest)
{
	struct ed_line *saved;
	size_t count;

	/* Validates the source range and destination line. */
	if (first == 0 || first > last || last > buffer->count ||
	    dest > buffer->count) {
		errno = EINVAL;
		return -1;
	}

	/* Destination strictly inside the moved range is an error. */
	if (dest >= first && dest < last) {
		errno = EINVAL;
		return -1;
	}

	/* Moving after last or immediately before first leaves the order unchanged. */
	if (dest == last || dest == first - 1) {
		buffer->current = last;
		return 0;
	}

	/* Guards the temporary array allocation against size_t overflow. */
	count = last - first + 1;
	if (count > SIZE_MAX / sizeof(*saved)) {
		errno = EOVERFLOW;
		return -1;
	}
	saved = malloc(count * sizeof(*saved));
	if (saved == NULL)
		return -1;

	/* Relocates the moved descriptors to their new position. */
	memcpy(saved, buffer->lines + (first - 1), count * sizeof(*saved));
	if (dest < first - 1) {
		memmove(buffer->lines + dest + count,
			buffer->lines + dest,
			(first - 1 - dest) * sizeof(*saved));
		memcpy(buffer->lines + dest, saved, count * sizeof(*saved));
		buffer->current = dest + count;
	} else {
		memmove(buffer->lines + (first - 1),
			buffer->lines + last,
			(dest - last) * sizeof(*saved));
		memcpy(buffer->lines + (dest - count), saved, count * sizeof(*saved));
		buffer->current = dest;
	}

	free(saved);

	/* Succeeded: the moved lines keep their lengths, ids, and flags. */
	return 0;
}

/*
 * Copies the inclusive 1-based range [first, last] after 1-based line dest,
 * preserving embedded NULs and assigning fresh ids with selected cleared.
 */
int
ed_buffer_copy_lines(
	struct ed_buffer *buffer,
	size_t first,
	size_t last,
	size_t dest)
{
	struct ed_line *copies;
	size_t count;
	size_t i;

	/* Validates the source range and destination line. */
	if (first == 0 || first > last || last > buffer->count ||
	    dest > buffer->count) {
		errno = EINVAL;
		return -1;
	}

	/* Guards against line count overflow and reserves room before mutating. */
	count = last - first + 1;
	if (count > SIZE_MAX - buffer->count) {
		errno = EOVERFLOW;
		return -1;
	}
	if (buffer_reserve(buffer, buffer->count + count) != 0)
		return -1;

	/* Duplicates all payload bytes up front so OOM leaves buffer untouched. */
	copies = calloc(count, sizeof(*copies));
	if (copies == NULL)
		return -1;

	for (i = 0; i < count; i++) {
		copies[i].text = copy_bytes(buffer->lines[first - 1 + i].text,
					    buffer->lines[first - 1 + i].length);
		if (copies[i].text == NULL) {
			while (i > 0)
				free(copies[--i].text);
			free(copies);
			return -1;
		}
		copies[i].length = buffer->lines[first - 1 + i].length;
	}

	/* Opens the gap at dest and installs the copied lines with fresh ids. */
	memmove(buffer->lines + dest + count,
		buffer->lines + dest,
		(buffer->count - dest) * sizeof(*buffer->lines));

	for (i = 0; i < count; i++) {
		buffer->lines[dest + i].text = copies[i].text;
		buffer->lines[dest + i].length = copies[i].length;
		buffer->lines[dest + i].id = ++buffer->next_id;
		buffer->lines[dest + i].selected = 0;
	}

	buffer->count += count;
	buffer->current = dest + count;
	free(copies);

	/* Succeeded: copied lines are stored after dest. */
	return 0;
}

/*
 * Finds the 1-based line number carrying id, or 0 if no line carries it.
 */
size_t
ed_buffer_find_id(
	const struct ed_buffer *buffer,
	unsigned long id)
{
	size_t index;

	/* Zero is never assigned as a line id. */
	if (id == 0)
		return 0;

	/* Scans the buffer for a line with the requested id. */
	for (index = 0; index < buffer->count; index++) {
		if (buffer->lines[index].id == id)
			return index + 1;
	}

	/* Reports that the line id is not in the buffer. */
	return 0;
}

/* Allocates a NUL-terminated copy of length bytes from text. */
static char *
copy_bytes(
	const char *text,
	size_t length)
{
	char *copy;

	/* Guards against size overflow when adding the trailing NUL byte. */
	if (length == SIZE_MAX) {
		errno = EOVERFLOW;
		return NULL;
	}

	/* Allocates storage for the bytes and trailing NUL. */
	copy = malloc(length + 1);
	if (copy == NULL)
		return NULL;

	/* Copies the payload bytes, preserving embedded NULs. */
	if (length != 0)
		memcpy(copy, text, length);
	copy[length] = '\0';

	/* Succeeded: returns the owned byte copy. */
	return copy;
}

/* Grows buffer->lines so it can hold at least needed entries. */
static int
buffer_reserve(
	struct ed_buffer *buffer,
	size_t needed)
{
	size_t capacity;
	struct ed_line *lines;

	/* Keeps the current allocation when it already fits. */
	if (needed <= buffer->capacity)
		return 0;

	/* Refuses an array size that would overflow size_t. */
	if (needed > SIZE_MAX / sizeof(*lines)) {
		errno = EOVERFLOW;
		return -1;
	}

	/* Doubles capacity until it covers needed entries. */
	capacity = buffer->capacity == 0 ? 16 : buffer->capacity;
	while (capacity < needed) {
		if (capacity > SIZE_MAX / 2) {
			capacity = needed;
			break;
		}
		capacity *= 2;
	}

	/* Reallocates the line array to the new capacity. */
	lines = realloc(buffer->lines, capacity * sizeof(*lines));
	if (lines == NULL)
		return -1;
	buffer->lines = lines;
	buffer->capacity = capacity;

	/* Succeeded: buffer->lines has room for needed entries. */
	return 0;
}
