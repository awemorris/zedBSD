/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The varints of storage/indexed-bytes.h.
 */

#include "storage/indexed-bytes.h"

#include <errno.h>

/*
 * Writes a number as a varint.
 */
size_t
wb_idb_varint_write(
	unsigned char *out,
	uint64_t value)
{
	size_t size;

	/* Writes seven bits a byte, lowest first, marking that more follow. */
	size = 0;
	while (value >= 0x80U) {
		out[size] = (unsigned char)((value & 0x7fU) | 0x80U);
		value >>= 7;
		size++;
	}

	/* The last byte has no mark. */
	out[size] = (unsigned char)value;
	size++;

	/* Succeeded: the number of bytes. */
	return size;
}

/*
 * Appends a number as a varint.
 */
int
wb_idb_varint_append(
	struct wb_buffer *out,
	uint64_t value)
{
	unsigned char bytes[WB_IDB_VARINT_MAX];
	size_t size;
	int error;

	/* Encodes the number and appends its bytes. */
	size = wb_idb_varint_write(bytes, value);
	error = wb_buffer_append(out, bytes, size);
	if (error != 0)
		return error;

	/* Succeeded: the varint is at the end. */
	return 0;
}

/*
 * Reads a varint in its shortest form.
 */
int
wb_idb_varint_read(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	uint64_t *value)
{
	uint64_t result;
	unsigned shift;
	unsigned char byte;

	/* Gathers seven bits from each byte while the top bit is set. */
	result = 0;
	shift = 0;
	for (;;) {
		/* A number cut off by the end of the bytes is damage. */
		if (*at >= length)
			return EINVAL;

		/* Takes the next byte. */
		byte = bytes[*at];
		(*at)++;

		/* The tenth byte has room for the last bit only and nothing after it. */
		if (shift == 63U && byte > 1U)
			return EINVAL;

		/* Puts its seven bits in place; the last byte has no top bit. */
		result |= (uint64_t)(byte & 0x7fU) << shift;
		if ((byte & 0x80U) == 0)
			break;

		/* The next byte holds the seven bits above. */
		shift += 7U;
	}

	/* A last byte of zero after others is a longer form than needed. */
	if (byte == 0 && shift != 0)
		return EINVAL;

	/* Succeeded: the number read. */
	*value = result;
	return 0;
}
