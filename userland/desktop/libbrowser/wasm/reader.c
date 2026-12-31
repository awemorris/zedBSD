/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a module's bytes in order.
 *
 * Every read is bounded by the reader's end, and the numbers are the LEB128
 * encodings of the module format: at most as many bytes as their width
 * needs, with the bits past the width zero (unsigned) or copies of the sign
 * bit (signed).
 */

#include "wasm/reader.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>

static int reader_integer(struct wasm_reader *reader, unsigned bits, int is_signed, uint64_t *value, const char *what);
static int reader_utf8(const uint8_t *bytes, uint32_t length);

/*
 * Records the first thing that goes wrong with a module, and where.
 *
 * Later failures of the same reader are not recorded, so the message names
 * the cause and not what followed from it.
 */
int
wasm_reader_fail(
	struct wasm_reader *reader,
	uint32_t offset,
	const char *format,
	...)
{
	va_list arguments;

	/* Keeps the first failure only. */
	if (reader->failed != 0)
		return EINVAL;

	/* Writes the place and the text of the failure. */
	reader->failed = 1;
	reader->error->offset = offset;
	va_start(arguments, format);
	vsnprintf(reader->error->text, sizeof(reader->error->text), format, arguments);
	va_end(arguments);

	/* Reports the module as invalid. */
	return EINVAL;
}

/*
 * Reads one byte.
 */
int
wasm_read_byte(
	struct wasm_reader *reader,
	uint8_t *value)
{
	int status;

	/* A reader that has failed reads nothing more. */
	if (reader->failed != 0)
		return EINVAL;

	/* Refuses to read past the range. */
	if (reader->at >= reader->end) {
		status = wasm_reader_fail(reader, reader->at, "unexpected end of section or function");
		return status;
	}

	*value = reader->bytes[reader->at];
	reader->at++;

	/* Succeeded: the byte is read. */
	return 0;
}

/*
 * Reads an unsigned 32-bit LEB128 number; what names it in a message.
 */
int
wasm_read_u32(
	struct wasm_reader *reader,
	uint32_t *value,
	const char *what)
{
	uint64_t bits;
	int status;

	/* Reads the number's bits. */
	status = reader_integer(reader, 32U, 0, &bits, what);
	if (status != 0)
		return status;

	*value = (uint32_t)bits;

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * Reads a signed 32-bit LEB128 number.
 */
int
wasm_read_s32(
	struct wasm_reader *reader,
	int32_t *value)
{
	uint64_t bits;
	int status;

	/* Reads the number's bits. */
	status = reader_integer(reader, 32U, 1, &bits, "i32 number");
	if (status != 0)
		return status;

	*value = (int32_t)(uint32_t)bits;

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * Reads a signed 33-bit LEB128 number (the form of a block's type).
 */
int
wasm_read_s33(
	struct wasm_reader *reader,
	int64_t *value)
{
	uint64_t bits;
	int status;

	/* Reads the number's bits. */
	status = reader_integer(reader, 33U, 1, &bits, "block type");
	if (status != 0)
		return status;

	*value = (int64_t)bits;

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * Reads a signed 64-bit LEB128 number.
 */
int
wasm_read_s64(
	struct wasm_reader *reader,
	int64_t *value)
{
	uint64_t bits;
	int status;

	/* Reads the number's bits. */
	status = reader_integer(reader, 64U, 1, &bits, "i64 number");
	if (status != 0)
		return status;

	*value = (int64_t)bits;

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * Reads a run of length bytes and names its place.
 */
int
wasm_read_span(
	struct wasm_reader *reader,
	uint32_t length,
	struct wasm_span *span)
{
	int status;

	/* A reader that has failed reads nothing more. */
	if (reader->failed != 0)
		return EINVAL;

	/* The remaining bytes are compared, so that no sum can wrap. */
	if (length > reader->end - reader->at) {
		status = wasm_reader_fail(reader, reader->at, "%u bytes run past the end of section or function", (unsigned)length);
		return status;
	}

	span->offset = reader->at;
	span->length = length;
	reader->at += length;

	/* Succeeded: the run is named and passed. */
	return 0;
}

/*
 * Reads a name: a length and that many bytes of UTF-8.
 */
int
wasm_read_name(
	struct wasm_reader *reader,
	struct wasm_span *name)
{
	uint32_t length;
	uint32_t start;
	int status;
	int valid;

	/* Reads the length. */
	start = reader->at;
	status = wasm_read_u32(reader, &length, "name length");
	if (status != 0)
		return status;

	/* Takes the bytes of the name. */
	status = wasm_read_span(reader, length, name);
	if (status != 0)
		return status;

	/* Refuses a name that is not UTF-8. */
	valid = reader_utf8(reader->bytes + name->offset, name->length);
	if (valid == 0) {
		status = wasm_reader_fail(reader, start, "invalid UTF-8 encoding in a name");
		return status;
	}

	/* Succeeded: the name is read. */
	return 0;
}

/*
 * Reads a value type.
 */
int
wasm_read_type(
	struct wasm_reader *reader,
	uint8_t *type)
{
	uint8_t byte;
	uint32_t start;
	int status;

	/* Reads the type's byte. */
	start = reader->at;
	status = wasm_read_byte(reader, &byte);
	if (status != 0)
		return status;

	/* Takes the value types this implementation has. */
	switch (byte) {
	case WASM_TYPE_I32:
	case WASM_TYPE_I64:
	case WASM_TYPE_F32:
	case WASM_TYPE_F64:
	case WASM_TYPE_FUNCREF:
	case WASM_TYPE_EXTERNREF:
	case WASM_TYPE_EXNREF:
		break;
	default:
		status = wasm_reader_fail(reader, start, "unknown value type 0x%02x", (unsigned)byte);
		return status;
	}

	*type = byte;

	/* Succeeded: the type is read. */
	return 0;
}

/*
 * Tells whether a type is one of references: funcref, externref or exnref.
 */
int
wasm_type_is_reference(
	uint8_t type)
{
	/* A function's reference, any value's or an exception's. */
	if (type == WASM_TYPE_FUNCREF)
		return 1;
	if (type == WASM_TYPE_EXTERNREF)
		return 1;
	if (type == WASM_TYPE_EXNREF)
		return 1;

	/* It is a number's type. */
	return 0;
}

/* Reads a LEB128 number of bits wide into value, sign-extended to 64 bits when it is signed. */
static int
reader_integer(
	struct wasm_reader *reader,
	unsigned bits,
	int is_signed,
	uint64_t *value,
	const char *what)
{
	uint64_t result;
	uint32_t start;
	unsigned shift;
	unsigned used;
	unsigned high;
	unsigned expected;
	unsigned sign;
	uint8_t byte;
	int status;

	/* Takes seven bits from each byte until one says it is the last. */
	start = reader->at;
	result = 0U;
	shift = 0U;
	for (;;) {
		status = wasm_read_byte(reader, &byte);
		if (status != 0)
			return status;

		result |= (uint64_t)(byte & 0x7fU) << shift;

		/* The last byte the width allows: it must end here, and hold no more bits than the width. */
		if (shift + 7U >= bits) {
			if ((byte & 0x80U) != 0U) {
				status = wasm_reader_fail(reader, start, "%s: integer representation too long", what);
				return status;
			}

			used = bits - shift;
			high = (unsigned)byte >> used;
			sign = ((unsigned)byte >> (used - 1U)) & 1U;
			expected = 0U;
			if (is_signed != 0 && sign != 0U)
				expected = 0x7fU >> used;
			if (high != expected) {
				status = wasm_reader_fail(reader, start, "%s: integer too large", what);
				return status;
			}
		}

		if ((byte & 0x80U) == 0U)
			break;

		shift += 7U;
	}

	/* Copies the sign bit of a signed number into the bits above what was read. */
	if (is_signed != 0 && (byte & 0x40U) != 0U && shift + 7U < 64U)
		result |= ~(uint64_t)0 << (shift + 7U);

	*value = result;

	/* Succeeded: the number is read. */
	return 0;
}

/* Says whether length bytes are well-formed UTF-8 (no overlong forms, surrogates or values past U+10FFFF). */
static int
reader_utf8(
	const uint8_t *bytes,
	uint32_t length)
{
	uint32_t index;
	uint32_t follow;
	uint32_t count;
	uint8_t first;
	uint8_t low;
	uint8_t high;
	uint8_t byte;

	/* Checks one sequence at a time, by the range its first byte allows for the second. */
	index = 0U;
	while (index < length) {
		first = bytes[index];
		low = 0x80U;
		high = 0xbfU;
		if (first < 0x80U) {
			index++;
			continue;
		} else if (first >= 0xc2U && first <= 0xdfU) {
			count = 1U;
		} else if (first >= 0xe0U && first <= 0xefU) {
			count = 2U;
			if (first == 0xe0U)
				low = 0xa0U;
			if (first == 0xedU)
				high = 0x9fU;
		} else if (first >= 0xf0U && first <= 0xf4U) {
			count = 3U;
			if (first == 0xf0U)
				low = 0x90U;
			if (first == 0xf4U)
				high = 0x8fU;
		} else {
			return 0;
		}

		/* The sequence must be whole. */
		if (count > length - index - 1U)
			return 0;

		/* Checks the continuation bytes, the second within its narrower range. */
		for (follow = 1U; follow <= count; follow++) {
			byte = bytes[index + follow];
			if (byte < low || byte > high)
				return 0;

			low = 0x80U;
			high = 0xbfU;
		}

		index += count + 1U;
	}

	/* Succeeded: the bytes are UTF-8. */
	return 1;
}
