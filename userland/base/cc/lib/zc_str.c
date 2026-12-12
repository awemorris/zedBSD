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

ZC_STUB_STATIC static void buf_reserve(struct zc_buf *buf, size_t extra);

/*
 * Initializes an empty buffer.
 */
void
zc_buf_init(
	struct zc_buf *buf)
{
	ZC_UNUSED_PARAMETER(buf);

	ZC_STUB();
}

/*
 * Frees the buffer's bytes and makes it empty again.
 */
void
zc_buf_free(
	struct zc_buf *buf)
{
	ZC_UNUSED_PARAMETER(buf);

	ZC_STUB();
}

/*
 * Empties the buffer and keeps its capacity.
 */
void
zc_buf_reset(
	struct zc_buf *buf)
{
	ZC_UNUSED_PARAMETER(buf);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(data);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/*
 * Appends the low eight bits of byte.
 */
void
zc_buf_putc(
	struct zc_buf *buf,
	int byte)
{
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(byte);

	ZC_STUB();
}

/*
 * Appends the NUL-terminated text without its NUL.
 */
void
zc_buf_puts(
	struct zc_buf *buf,
	const char *text)
{
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(text);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(format);

	ZC_STUB();
}

/*
 * Appends size zero bytes.
 */
void
zc_buf_zero(
	struct zc_buf *buf,
	size_t size)
{
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(fill);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/*
 * Reads a little-endian value of size bytes (1, 2, 4 or 8) from bytes.
 */
uint64_t
zc_get_le(
	const unsigned char *bytes,
	unsigned size)
{
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(data);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
	return 0;
}

/*
 * Initializes an empty intern table.
 */
void
zc_intern_init(
	struct zc_intern *intern)
{
	ZC_UNUSED_PARAMETER(intern);

	ZC_STUB();
}

/*
 * Frees the table; every pointer it returned becomes invalid.
 */
void
zc_intern_free(
	struct zc_intern *intern)
{
	ZC_UNUSED_PARAMETER(intern);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(intern);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return NULL;
}

/* Grows capacity to hold length + extra. */
ZC_STUB_STATIC static void
buf_reserve(
	struct zc_buf *buf,
	size_t extra)
{
	ZC_UNUSED_PARAMETER(buf);
	ZC_UNUSED_PARAMETER(extra);

	ZC_STUB();
}
