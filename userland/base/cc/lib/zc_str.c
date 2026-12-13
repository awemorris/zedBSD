/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Growable byte buffers, little-endian field access and interning.
 *
 * A buffer doubles its capacity as it grows; little-endian values are put
 * and read byte by byte, so object images do not depend on the host's byte
 * order.  Interning keeps one NUL-terminated copy of each spelling in an
 * arena and looks it up through a hash table keyed by the copy itself.
 */

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"

static void buf_reserve(struct zc_buf *buf, size_t extra);
static void check_le_size(unsigned size);

/*
 * Initializes an empty buffer.
 */
void
zc_buf_init(
	struct zc_buf *buf)
{
	/* Starts with no storage; the first append allocates it. */
	buf->data = NULL;
	buf->length = 0;
	buf->capacity = 0;
}

/*
 * Frees the buffer's bytes and makes it empty again.
 */
void
zc_buf_free(
	struct zc_buf *buf)
{
	/* Releases the storage and returns to the freshly initialized state. */
	free(buf->data);
	buf->data = NULL;
	buf->length = 0;
	buf->capacity = 0;
}

/*
 * Empties the buffer and keeps its capacity.
 */
void
zc_buf_reset(
	struct zc_buf *buf)
{
	/* Forgets the contents; the storage stays for the next use. */
	buf->length = 0;
}

/*
 * Appends size bytes from data.
 */
void
zc_buf_append(
	struct zc_buf *buf,
	const void *data,
	size_t size)
{
	/* An empty append has nothing to copy; data may be NULL then. */
	if (size == 0)
		return;

	/* Makes room, then copies the bytes behind the current contents. */
	buf_reserve(buf, size);
	memcpy(buf->data + buf->length, data, size);
	buf->length += size;
}

/*
 * Appends the low eight bits of byte.
 */
void
zc_buf_putc(
	struct zc_buf *buf,
	int byte)
{
	/* Makes room for one byte, then stores the low eight bits of byte. */
	buf_reserve(buf, 1);
	buf->data[buf->length] = (unsigned char)(byte & 0xff);
	buf->length++;
}

/*
 * Appends the NUL-terminated text without its NUL.
 */
void
zc_buf_puts(
	struct zc_buf *buf,
	const char *text)
{
	size_t length;

	/* Measures the text, then appends it without its terminator. */
	length = strlen(text);
	zc_buf_append(buf, text, length);
}

/*
 * Appends printf-formatted text.
 */
void
zc_buf_printf(
	struct zc_buf *buf,
	const char *format,
	...)
{
	va_list arguments;
	int needed;

	/* Measures the formatted text first, without writing it anywhere. */
	va_start(arguments, format);
	needed = vsnprintf(NULL, 0, format, arguments);
	va_end(arguments);
	if (needed < 0)
		zc_internal_error(__FILE__, __LINE__, "vsnprintf failed");

	/* Makes room for the text and the NUL vsnprintf always writes. */
	buf_reserve(buf, (size_t)needed + 1);

	/* Formats again, now into the buffer; the arguments are read a second time. */
	va_start(arguments, format);
	needed = vsnprintf((char *)buf->data + buf->length, (size_t)needed + 1, format, arguments);
	va_end(arguments);
	if (needed < 0)
		zc_internal_error(__FILE__, __LINE__, "vsnprintf failed");

	/* Counts the text but not the NUL after it. */
	buf->length += (size_t)needed;
}

/*
 * Appends size zero bytes.
 */
void
zc_buf_zero(
	struct zc_buf *buf,
	size_t size)
{
	/* An empty append has nothing to write. */
	if (size == 0)
		return;

	/* Makes room, then writes the zero bytes behind the current contents. */
	buf_reserve(buf, size);
	memset(buf->data + buf->length, 0, size);
	buf->length += size;
}

/*
 * Appends fill bytes until length is a multiple of align (a power of two).
 */
void
zc_buf_align(
	struct zc_buf *buf,
	size_t align,
	int fill)
{
	/* The test below only works for a power of two. */
	if (align == 0 || (align & (align - 1)) != 0)
		zc_internal_error(__FILE__, __LINE__, "buffer alignment is not a power of two");

	/* Pads with the fill byte up to the next multiple of align. */
	while ((buf->length & (align - 1)) != 0)
		zc_buf_putc(buf, fill);
}

/*
 * Appends the low size bytes of value, least significant first.
 */
void
zc_buf_put_le(
	struct zc_buf *buf,
	uint64_t value,
	unsigned size)
{
	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Makes room, then stores the bytes in little-endian order. */
	buf_reserve(buf, size);
	zc_put_le(buf->data + buf->length, value, size);
	buf->length += size;
}

/*
 * Overwrites size bytes at offset with value, least significant first.
 */
void
zc_buf_patch_le(
	struct zc_buf *buf,
	size_t offset,
	uint64_t value,
	unsigned size)
{
	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Refuses a patch that reaches past the bytes written so far. */
	if (offset > buf->length || size > buf->length - offset)
		zc_internal_error(__FILE__, __LINE__, "patch is outside the buffer");

	/* Rewrites the existing bytes in little-endian order. */
	zc_put_le(buf->data + offset, value, size);
}

/*
 * Reads a little-endian value of size bytes (1, 2, 4 or 8) from bytes.
 */
uint64_t
zc_get_le(
	const unsigned char *bytes,
	unsigned size)
{
	uint64_t value;
	unsigned index;

	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Assembles the value from the most significant byte down. */
	value = 0;
	for (index = size; index > 0; index--) {
		value = value << 8;
		value = value | bytes[index - 1];
	}

	/* Succeeded: the value, whatever the host's byte order. */
	return value;
}

/*
 * Writes value as size little-endian bytes (1, 2, 4 or 8) at bytes.
 */
void
zc_put_le(
	unsigned char *bytes,
	uint64_t value,
	unsigned size)
{
	unsigned index;

	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Stores the least significant byte first. */
	for (index = 0; index < size; index++) {
		bytes[index] = (unsigned char)(value & 0xff);
		value = value >> 8;
	}
}

/*
 * Reads a value of size bytes (1, 2, 4 or 8) in the given byte order from bytes.
 */
uint64_t
zc_get_endian(
	const unsigned char *bytes,
	unsigned size,
	int big_endian)
{
	uint64_t value;
	unsigned index;

	/* Little endian is the existing reader. */
	if (!big_endian)
		return zc_get_le(bytes, size);

	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Assembles the value from the first byte, the most significant. */
	value = 0;
	for (index = 0; index < size; index++) {
		value = value << 8;
		value = value | bytes[index];
	}

	/* Succeeded: the value, whatever the host's byte order. */
	return value;
}

/*
 * Writes value as size bytes (1, 2, 4 or 8) in the given byte order at bytes.
 */
void
zc_put_endian(
	unsigned char *bytes,
	uint64_t value,
	unsigned size,
	int big_endian)
{
	unsigned index;

	/* Little endian is the existing writer. */
	if (!big_endian) {
		zc_put_le(bytes, value, size);
		return;
	}

	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Stores the least significant byte last. */
	for (index = size; index > 0; index--) {
		bytes[index - 1] = (unsigned char)(value & 0xff);
		value = value >> 8;
	}
}

/*
 * Appends the low size bytes of value (1, 2, 4 or 8) in the given byte order.
 */
void
zc_buf_put_endian(
	struct zc_buf *buf,
	uint64_t value,
	unsigned size,
	int big_endian)
{
	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Makes room, then stores the bytes in the given order. */
	buf_reserve(buf, size);
	zc_put_endian(buf->data + buf->length, value, size, big_endian);
	buf->length += size;
}

/*
 * Overwrites size bytes (1, 2, 4 or 8) at offset with value in the given byte order.
 */
void
zc_buf_patch_endian(
	struct zc_buf *buf,
	size_t offset,
	uint64_t value,
	unsigned size,
	int big_endian)
{
	/* Refuses a width the object formats do not use. */
	check_le_size(size);

	/* Refuses a patch that reaches past the bytes written so far. */
	if (offset > buf->length || size > buf->length - offset)
		zc_internal_error(__FILE__, __LINE__, "patch is outside the buffer");

	/* Rewrites the existing bytes in the given order. */
	zc_put_endian(buf->data + offset, value, size, big_endian);
}

/*
 * Reverses the order of size bytes in place.
 */
void
zc_bytes_reverse(
	unsigned char *bytes,
	size_t size)
{
	size_t low;
	size_t high;
	unsigned char saved;

	/* Swaps the outer pair, then the next pair in, until the ends meet. */
	if (size < 2)
		return;
	low = 0;
	high = size - 1;
	while (low < high) {
		saved = bytes[low];
		bytes[low] = bytes[high];
		bytes[high] = saved;
		low++;
		high--;
	}
}

/*
 * Tells whether the buffer holds exactly the size bytes at data: 1 or 0.
 */
int
zc_buf_equal(
	const struct zc_buf *buf,
	const void *data,
	size_t size)
{
	int difference;

	/* Buffers of different lengths cannot hold the same bytes. */
	if (buf->length != size)
		return 0;

	/* Two empty runs are equal, and data may be NULL then. */
	if (size == 0)
		return 1;

	/* Compares the bytes themselves. */
	difference = memcmp(buf->data, data, size);
	if (difference != 0)
		return 0;

	/* Succeeded: same length and same bytes. */
	return 1;
}

/*
 * Initializes an empty intern table.
 */
void
zc_intern_init(
	struct zc_intern *intern)
{
	/* The table maps each spelling to its one stored copy. */
	zc_hash_init(&intern->table);

	/* The copies themselves live in the arena, freed all at once. */
	zc_arena_init(&intern->arena, 65536);
}

/*
 * Frees the table; every pointer it returned becomes invalid.
 */
void
zc_intern_free(
	struct zc_intern *intern)
{
	/* Releases the table and the copies it points at. */
	zc_hash_free(&intern->table);
	zc_arena_free(&intern->arena);
}

/*
 * Returns the unique NUL-terminated copy of the length bytes at text.
 */
const char *
zc_intern_text(
	struct zc_intern *intern,
	const char *text,
	size_t length)
{
	void *found;
	char *copy;

	/* Returns the copy made earlier when this spelling was seen before. */
	found = zc_hash_get(&intern->table, text, length);
	if (found != NULL)
		return (const char *)found;

	/* Makes the one stored copy of a new spelling. */
	copy = zc_arena_strndup(&intern->arena, text, length);

	/* Remembers it; the copy is its own key, so the key stays alive. */
	zc_hash_put(&intern->table, copy, length, copy);

	/* Succeeded: the unique copy of this spelling. */
	return copy;
}

/* Grows capacity to hold length + extra. */
static void
buf_reserve(
	struct zc_buf *buf,
	size_t extra)
{
	size_t needed;
	size_t capacity;

	/* A length beyond what the size type can count is exhaustion. */
	if (extra > SIZE_MAX - buf->length) {
		fprintf(stderr, "%s: out of memory\n", zc_diag_program());
		fflush(stderr);
		exit(2);
	}

	/* Does nothing while the contents still fit. */
	needed = buf->length + extra;
	if (needed <= buf->capacity)
		return;

	/* Doubles the capacity, starting from 16, and never less than needed. */
	capacity = 16;
	if (buf->capacity > SIZE_MAX / 2)
		capacity = needed;
	else if (buf->capacity * 2 > capacity)
		capacity = buf->capacity * 2;
	if (capacity < needed)
		capacity = needed;

	/* Moves the contents to the larger storage. */
	buf->data = zc_xrealloc(buf->data, capacity, 1);
	buf->capacity = capacity;
}

/* Refuses a little-endian width other than 1, 2, 4 or 8. */
static void
check_le_size(
	unsigned size)
{
	/* Only the widths of the object formats are allowed. */
	if (size == 1 || size == 2 || size == 4 || size == 8)
		return;
	zc_internal_error(__FILE__, __LINE__, "bad little-endian size");
}
