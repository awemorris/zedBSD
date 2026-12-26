/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Implements the zedBSD userland buffer component.
 */

#include "userland/base/ed/editor.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static char *copy_bytes(const char *text, size_t length);
static int buffer_reserve(struct ed_buffer *buffer, size_t needed);

/*
 * Implements the ed buffer init operation.
 */
void
ed_buffer_init(
	struct ed_buffer *buffer)
{
	memset(buffer, 0, sizeof(*buffer));
	buffer->current = SIZE_MAX;
}

/*
 * Implements the ed buffer free operation.
 */
void
ed_buffer_free(
	struct ed_buffer *buffer)
{
	size_t index;

	/* Frees every line's text buffer before releasing the line array. */
	for (index = 0; index < buffer->count; index++)
		free(buffer->line[index].text);
	free(buffer->line);
	ed_buffer_init(buffer);
}

/*
 * Inserts a line of the given byte length at position.
 */
int
ed_buffer_insert(
	struct ed_buffer *buffer,
	size_t position,
	const char *text,
	size_t length)
{
	char *copy;
	int reserved;

	/* Refuses an insertion past the end of the buffer. */
	if (position > buffer->count) {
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

	/* Shifts trailing lines down and installs the new entry. */
	memmove(buffer->line + position + 1,
		buffer->line + position,
		(buffer->count - position) * sizeof(*buffer->line));
	buffer->line[position].text = copy;
	buffer->line[position].length = length;
	buffer->count++;
	buffer->current = position;

	/* Succeeded: the line is stored at position. */
	return 0;
}

/*
 * Deletes the inclusive line range [first, last] from the buffer.
 */
int
ed_buffer_delete(
	struct ed_buffer *buffer,
	size_t first,
	size_t last)
{
	size_t index;
	size_t removed;

	/* Refuses an empty or out-of-range deletion. */
	if (first > last || last >= buffer->count) {
		errno = EINVAL;
		return -1;
	}

	/* Releases the deleted lines' text buffers. */
	for (index = first; index <= last; index++)
		free(buffer->line[index].text);

	/* Closes the gap left by the deleted lines. */
	removed = last - first + 1;
	memmove(buffer->line + first,
		buffer->line + last + 1,
		(buffer->count - last - 1) * sizeof(*buffer->line));
	buffer->count -= removed;

	/* Sets the current line to the survivor nearest the deletion. */
	if (buffer->count == 0)
		buffer->current = SIZE_MAX;
	else if (first < buffer->count)
		buffer->current = first;
	else
		buffer->current = buffer->count - 1;

	/* Succeeded: the range was removed. */
	return 0;
}

/*
 * Replaces the line at index with a copy of length bytes from text.
 */
int
ed_buffer_replace(
	struct ed_buffer *buffer,
	size_t index,
	const char *text,
	size_t length)
{
	char *copy;

	/* Refuses an index outside the buffer. */
	if (index >= buffer->count) {
		errno = EINVAL;
		return -1;
	}

	/* Copies the replacement bytes before releasing the old line. */
	copy = copy_bytes(text, length);
	if (copy == NULL)
		return -1;

	free(buffer->line[index].text);
	buffer->line[index].text = copy;
	buffer->line[index].length = length;
	buffer->current = index;

	/* Succeeded: the line was replaced. */
	return 0;
}

/*
 * Replaces destination with a deep copy of source.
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

	/* Duplicates every line's bytes and length. */
	for (index = 0; index < source->count; index++) {
		result.line[index].text = copy_bytes(source->line[index].text,
						     source->line[index].length);
		if (result.line[index].text == NULL) {
			result.count = index;
			ed_buffer_free(&result);
			return -1;
		}
		result.line[index].length = source->line[index].length;
	}

	/* Publishes the completed copy into destination. */
	result.count = source->count;
	result.current = source->current;
	ed_buffer_move(destination, &result);

	/* Succeeded: destination now holds an independent copy of source. */
	return 0;
}

/*
 * Implements the ed buffer move operation.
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

/* Grows buffer->line so it can hold at least needed entries. */
static int
buffer_reserve(
	struct ed_buffer *buffer,
	size_t needed)
{
	size_t capacity;
	struct ed_line *line;

	/* Keeps the current allocation when it already fits. */
	if (needed <= buffer->capacity)
		return 0;

	/* Refuses an array size that would overflow size_t. */
	if (needed > SIZE_MAX / sizeof(*line)) {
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
	line = realloc(buffer->line, capacity * sizeof(*line));
	if (line == NULL)
		return -1;
	buffer->line = line;
	buffer->capacity = capacity;

	/* Succeeded: buffer->line has room for needed entries. */
	return 0;
}
