/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The fixed numbers, varints, runs and texts of storage/indexed-bytes.h.
 */

#include "storage/indexed-bytes.h"

#include <errno.h>

/*
 * Stores a 32-bit number, little-endian.
 */
void
wb_idb_put_u32(
	unsigned char *out,
	uint32_t value)
{
	unsigned index;

	/* Stores the bytes from the lowest. */
	for (index = 0;
	     index < 4;
	     index++)
		out[index] = (unsigned char)(value >> (8U * index));
}

/*
 * Stores a 64-bit number, little-endian.
 */
void
wb_idb_put_u64(
	unsigned char *out,
	uint64_t value)
{
	unsigned index;

	/* Stores the bytes from the lowest. */
	for (index = 0;
	     index < 8;
	     index++)
		out[index] = (unsigned char)(value >> (8U * index));
}

/*
 * Reads a little-endian 32-bit number byte by byte.
 */
uint32_t
wb_idb_get_u32(
	const unsigned char *in)
{
	uint32_t value;
	unsigned index;

	/* Builds the number from its bytes, whatever the address. */
	value = 0;
	for (index = 0;
	     index < 4;
	     index++)
		value |= (uint32_t)in[index] << (8U * index);

	/* Succeeded: the number. */
	return value;
}

/*
 * Reads a little-endian 64-bit number byte by byte.
 */
uint64_t
wb_idb_get_u64(
	const unsigned char *in)
{
	uint64_t value;
	unsigned index;

	/* Builds the number from its bytes, whatever the address. */
	value = 0;
	for (index = 0;
	     index < 8;
	     index++)
		value |= (uint64_t)in[index] << (8U * index);

	/* Succeeded: the number. */
	return value;
}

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
 * Appends a run of bytes, its length first.
 */
int
wb_idb_run_append(
	struct wb_buffer *out,
	const unsigned char *bytes,
	size_t length)
{
	size_t before;
	int error;

	/* Refuses a missing buffer, or a run that says bytes and has none. */
	if (out == NULL || (bytes == NULL && length != 0))
		return EINVAL;

	/* Appends the length, keeping where the buffer ended. */
	before = out->length;
	error = wb_idb_varint_append(out, (uint64_t)length);
	if (error != 0)
		return error;

	/* Appends the bytes, taking the length back out when there is no room. */
	error = wb_buffer_append(out, bytes, length);
	if (error != 0) {
		out->length = before;
		out->data[before] = '\0';
		return error;
	}

	/* Succeeded: the run is at the end. */
	return 0;
}

/*
 * Appends a text: the number of units, then each unit, low byte first.
 */
int
wb_idb_text_append(
	struct wb_buffer *out,
	const struct wb_units *text)
{
	unsigned char bytes[2];
	size_t before;
	size_t index;
	int error;

	/* Refuses a missing buffer or text, or a text that says units and has none. */
	if (out == NULL || text == NULL)
		return EINVAL;
	if (text->data == NULL && text->length != 0)
		return EINVAL;

	/* Appends the number of units, keeping where the buffer ended. */
	before = out->length;
	error = wb_idb_varint_append(out, (uint64_t)text->length);
	if (error != 0)
		return error;

	/* Appends each unit, low byte first. */
	for (index = 0;
	     index < text->length;
	     index++) {
		bytes[0] = (unsigned char)(text->data[index] & 0xffU);
		bytes[1] = (unsigned char)(text->data[index] >> 8);

		/* A unit there is no room for takes the whole text back out. */
		error = wb_buffer_append(out, bytes, sizeof(bytes));
		if (error != 0) {
			out->length = before;
			out->data[before] = '\0';
			return error;
		}
	}

	/* Succeeded: the text is at the end. */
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

/*
 * Reads a varint length and the run of that many bytes after it.
 */
int
wb_idb_run_read(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	const unsigned char **run,
	size_t *run_length)
{
	uint64_t said;
	int error;

	/* Reads the length, which must fit in the bytes that remain. */
	error = wb_idb_varint_read(bytes, length, at, &said);
	if (error != 0)
		return error;
	if (said > (uint64_t)(length - *at))
		return EINVAL;

	/* Succeeded: the run lies here. */
	*run = bytes + *at;
	*run_length = (size_t)said;
	*at += (size_t)said;
	return 0;
}

/*
 * Reads a text: the number of units, then each unit, low byte first.
 */
int
wb_idb_text_read(
	const unsigned char *bytes,
	size_t length,
	size_t *at,
	struct wb_units *text)
{
	uint64_t said;
	size_t count;
	size_t index;
	int error;

	/* Reads the number of units, which must fit in the bytes that remain. */
	error = wb_idb_varint_read(bytes, length, at, &said);
	if (error != 0)
		return error;
	if (said > (uint64_t)((length - *at) / 2U))
		return EINVAL;
	count = (size_t)said;

	/* Makes room for all of them at once. */
	error = wb_units_reserve(text, count);
	if (error != 0)
		return error;

	/* Takes each unit, low byte first. */
	for (index = 0;
	     index < count;
	     index++)
		text->data[text->length + index] = (uint16_t)(bytes[*at + 2U * index] | (bytes[*at + 2U * index + 1U] << 8));
	text->length += count;
	*at += 2U * count;

	/* Succeeded: the units are appended. */
	return 0;
}
