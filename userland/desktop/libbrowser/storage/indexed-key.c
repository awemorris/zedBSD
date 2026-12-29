/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Order-preserving IndexedDB key encoder, streaming decoder, validator,
 * comparator, and shortest prefix separator.
 */

#include "storage/indexed-key.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* IEEE 754 binary64 bit masks used without C99 math macros. */
#define KEY_DBL_SIGN_MASK	UINT64_C(0x8000000000000000)
#define KEY_DBL_EXP_MASK	UINT64_C(0x7ff0000000000000)
#define KEY_DBL_MANT_MASK	UINT64_C(0x000fffffffffffff)

/* Encoded thresholds for UTF-16 code units and binary bytes. */
#define KEY_UNIT_1B_MAX		0x007eU
#define KEY_UNIT_2B_MAX		0x407eU
#define KEY_UNIT_2B_PREFIX	0x80U
#define KEY_UNIT_3B_PREFIX	0xc0U
#define KEY_BINARY_2B_MAX_TAIL	0x80U

/* Encoded length of a number or date key (1-byte tag plus 8-byte payload). */
#define KEY_DOUBLE_BYTES	9U

static int key_double_is_nan(uint64_t bits);
static void key_encode_double_bits(uint64_t bits, unsigned char *out);
static int key_decode_double_bytes(const unsigned char *in, int allow_minus_zero, double *out);
static int key_writer_can_value(const struct wb_idb_key_writer *writer);
static void key_writer_fail_oom(struct wb_idb_key_writer *writer);
static int key_writer_reserve_both(struct wb_idb_key_writer *writer, size_t extra);
static int key_writer_enable_original(struct wb_idb_key_writer *writer);
static size_t key_unit_encoded_size(uint16_t unit);
static size_t key_encode_unit(uint16_t unit, unsigned char *out);
static int key_scan_string(const unsigned char *bytes, size_t length, size_t start, size_t *end, size_t *unit_count);
static int key_scan_binary(const unsigned char *bytes, size_t length, size_t start, size_t *end, size_t *byte_count);
static void key_decode_string_unchecked(const unsigned char *bytes, size_t start, size_t end, uint16_t *out);
static void key_decode_binary_unchecked(const unsigned char *bytes, size_t start, size_t end, unsigned char *out);

/*
 * Initializes a key writer for encoding a new key.
 */
void
wb_idb_key_writer_begin(
	struct wb_idb_key_writer *writer)
{
	/* Starts with empty buffers and no emitted value. */
	wb_buffer_init(&writer->key);
	wb_buffer_init(&writer->original);
	writer->minus_zero = 0;
	writer->depth = 0;
	writer->has_root = 0;
	writer->ended = 0;
	writer->failed = 0;
}

/*
 * Appends a numeric key or array element.
 *
 * NaN is rejected with EINVAL.  Negative zero is encoded as +0 in key and
 * preserved distinctly in original.
 */
int
wb_idb_key_writer_number(
	struct wb_idb_key_writer *writer,
	double value)
{
	unsigned char cmp_encoded[KEY_DOUBLE_BYTES];
	unsigned char orig_encoded[KEY_DOUBLE_BYTES];
	uint64_t bits;
	uint64_t cmp_bits;
	int allowed;
	int is_nan;
	int is_minus_zero;
	int error;

	/* Refuses a missing, finished, failed, or already-populated writer. */
	allowed = key_writer_can_value(writer);
	if (!allowed)
		return EINVAL;

	/* Reads the raw IEEE 754 bits and rejects NaN. */
	memcpy(&bits, &value, sizeof(bits));
	is_nan = key_double_is_nan(bits);
	if (is_nan) {
		writer->failed = 1;
		return EINVAL;
	}

	/* Checks the 1 MiB encoded size limit including pending array closers. */
	if (KEY_DOUBLE_BYTES > WB_IDB_KEY_MAX - writer->key.length ||
	    writer->depth > WB_IDB_KEY_MAX - writer->key.length - KEY_DOUBLE_BYTES) {
		writer->failed = 1;
		return E2BIG;
	}

	/* Starts the original-bytes shadow buffer on the first -0 encountered. */
	is_minus_zero = 0;
	if (bits == KEY_DBL_SIGN_MASK)
		is_minus_zero = 1;
	if (is_minus_zero && !writer->minus_zero) {
		error = key_writer_enable_original(writer);
		if (error != 0)
			return error;
	}

	/* Reserves space in both buffers before writing any byte. */
	error = key_writer_reserve_both(writer, KEY_DOUBLE_BYTES);
	if (error != 0)
		return error;

	/* Encodes the comparison representation with -0 normalized to +0. */
	cmp_bits = bits;
	if (is_minus_zero)
		cmp_bits = 0U;
	cmp_encoded[0] = WB_IDB_KEY_TAG_NUMBER;
	key_encode_double_bits(cmp_bits, cmp_encoded + 1);
	error = wb_buffer_append(&writer->key, cmp_encoded, KEY_DOUBLE_BYTES);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	/* Writes the original representation when the key tracks -0. */
	if (writer->minus_zero) {
		orig_encoded[0] = WB_IDB_KEY_TAG_NUMBER;
		key_encode_double_bits(bits, orig_encoded + 1);
		error = wb_buffer_append(&writer->original, orig_encoded, KEY_DOUBLE_BYTES);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	/* Marks a top-level value complete once written outside any array. */
	if (writer->depth == 0)
		writer->has_root = 1;

	/* Succeeded: the number has been appended. */
	return 0;
}

/*
 * Appends a date key or array element.
 *
 * NaN is rejected with EINVAL.  Negative zero is normalized to +0 because
 * JavaScript Date values cannot hold -0.
 */
int
wb_idb_key_writer_date(
	struct wb_idb_key_writer *writer,
	double value)
{
	unsigned char encoded[KEY_DOUBLE_BYTES];
	uint64_t bits;
	int allowed;
	int is_nan;
	int error;

	/* Refuses a missing, finished, failed, or already-populated writer. */
	allowed = key_writer_can_value(writer);
	if (!allowed)
		return EINVAL;

	/* Reads the raw IEEE 754 bits and rejects NaN. */
	memcpy(&bits, &value, sizeof(bits));
	is_nan = key_double_is_nan(bits);
	if (is_nan) {
		writer->failed = 1;
		return EINVAL;
	}

	/* Normalizes -0 to +0 for Date keys. */
	if (bits == KEY_DBL_SIGN_MASK)
		bits = 0U;

	/* Checks the 1 MiB encoded size limit including pending array closers. */
	if (KEY_DOUBLE_BYTES > WB_IDB_KEY_MAX - writer->key.length ||
	    writer->depth > WB_IDB_KEY_MAX - writer->key.length - KEY_DOUBLE_BYTES) {
		writer->failed = 1;
		return E2BIG;
	}

	/* Reserves space in both active buffers before appending. */
	error = key_writer_reserve_both(writer, KEY_DOUBLE_BYTES);
	if (error != 0)
		return error;

	/* Appends the date tag and encoded timestamp. */
	encoded[0] = WB_IDB_KEY_TAG_DATE;
	key_encode_double_bits(bits, encoded + 1);
	error = wb_buffer_append(&writer->key, encoded, KEY_DOUBLE_BYTES);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	/* Mirrors the date bytes into original when tracking -0. */
	if (writer->minus_zero) {
		error = wb_buffer_append(&writer->original, encoded, KEY_DOUBLE_BYTES);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	/* Marks a top-level value complete once written outside any array. */
	if (writer->depth == 0)
		writer->has_root = 1;

	/* Succeeded: the date has been appended. */
	return 0;
}

/*
 * Appends a UTF-16 string key or array element.
 *
 * Unpaired surrogates are preserved as raw 16-bit code units.
 */
int
wb_idb_key_writer_string(
	struct wb_idb_key_writer *writer,
	const uint16_t *units,
	size_t length)
{
	unsigned char encoded_unit[3];
	size_t total;
	size_t limit;
	size_t start;
	size_t index;
	size_t step;
	int allowed;
	int error;

	/* Refuses a missing or unusable writer, or a NULL non-empty slice. */
	allowed = key_writer_can_value(writer);
	if (!allowed)
		return EINVAL;
	if (units == NULL && length != 0) {
		writer->failed = 1;
		return EINVAL;
	}

	/* Computes the exact encoded byte length and checks the 1 MiB limit first. */
	limit = WB_IDB_KEY_MAX - writer->key.length - writer->depth;
	if (limit < 2U) {
		writer->failed = 1;
		return E2BIG;
	}

	total = 2U;
	for (index = 0; index < length; index++) {
		step = key_unit_encoded_size(units[index]);
		if (step > limit - total) {
			writer->failed = 1;
			return E2BIG;
		}

		total += step;
	}

	/* Reserves exact room in all active buffers before writing. */
	error = key_writer_reserve_both(writer, total);
	if (error != 0)
		return error;

	/* Writes the string tag, encoded UTF-16 units, and trailing zero terminator. */
	start = writer->key.length;
	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_STRING);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	for (index = 0; index < length; index++) {
		step = key_encode_unit(units[index], encoded_unit);
		error = wb_buffer_append(&writer->key, encoded_unit, step);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_END);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	/* Mirrors the newly encoded bytes into original when tracking -0. */
	if (writer->minus_zero) {
		error = wb_buffer_append(&writer->original, writer->key.data + start, total);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	/* Marks a top-level value complete once written outside any array. */
	if (writer->depth == 0)
		writer->has_root = 1;

	/* Succeeded: the string has been appended. */
	return 0;
}

/*
 * Appends a string key directly from 1-byte Latin-1 or 2-byte little-endian
 * UTF-16 storage without copying to an intermediate buffer.
 */
int
wb_idb_key_writer_string_raw(
	struct wb_idb_key_writer *writer,
	const unsigned char *data,
	size_t length,
	unsigned width)
{
	unsigned char encoded_unit[3];
	uint16_t unit;
	size_t total;
	size_t limit;
	size_t start;
	size_t index;
	size_t step;
	int allowed;
	int error;

	/* Refuses an unusable writer, an unknown width, or a NULL non-empty slice. */
	allowed = key_writer_can_value(writer);
	if (!allowed)
		return EINVAL;
	if (width != 1U && width != 2U) {
		writer->failed = 1;
		return EINVAL;
	}

	if (data == NULL && length != 0) {
		writer->failed = 1;
		return EINVAL;
	}

	/* Computes the exact encoded byte length and checks the 1 MiB limit first. */
	limit = WB_IDB_KEY_MAX - writer->key.length - writer->depth;
	if (limit < 2U) {
		writer->failed = 1;
		return E2BIG;
	}

	total = 2U;
	for (index = 0; index < length; index++) {
		if (width == 1U) {
			unit = (uint16_t)data[index];
		} else {
			unit = (uint16_t)((uint16_t)data[index * 2U] |
					  ((uint16_t)data[index * 2U + 1U] << 8));
		}

		step = key_unit_encoded_size(unit);
		if (step > limit - total) {
			writer->failed = 1;
			return E2BIG;
		}

		total += step;
	}

	/* Reserves exact room in all active buffers before writing. */
	error = key_writer_reserve_both(writer, total);
	if (error != 0)
		return error;

	/* Writes the string tag, encoded units, and trailing zero terminator. */
	start = writer->key.length;
	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_STRING);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	for (index = 0; index < length; index++) {
		if (width == 1U) {
			unit = (uint16_t)data[index];
		} else {
			unit = (uint16_t)((uint16_t)data[index * 2U] |
					  ((uint16_t)data[index * 2U + 1U] << 8));
		}

		step = key_encode_unit(unit, encoded_unit);
		error = wb_buffer_append(&writer->key, encoded_unit, step);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_END);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	/* Mirrors the newly encoded bytes into original when tracking -0. */
	if (writer->minus_zero) {
		error = wb_buffer_append(&writer->original, writer->key.data + start, total);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	/* Marks a top-level value complete once written outside any array. */
	if (writer->depth == 0)
		writer->has_root = 1;

	/* Succeeded: the string has been appended. */
	return 0;
}

/*
 * Appends a binary key or array element.
 */
int
wb_idb_key_writer_binary(
	struct wb_idb_key_writer *writer,
	const unsigned char *bytes,
	size_t length)
{
	unsigned char encoded_unit[3];
	size_t total;
	size_t limit;
	size_t start;
	size_t index;
	size_t step;
	int allowed;
	int error;

	/* Refuses a missing or unusable writer, or a NULL non-empty slice. */
	allowed = key_writer_can_value(writer);
	if (!allowed)
		return EINVAL;
	if (bytes == NULL && length != 0) {
		writer->failed = 1;
		return EINVAL;
	}

	/* Computes the exact encoded byte length and checks the 1 MiB limit first. */
	limit = WB_IDB_KEY_MAX - writer->key.length - writer->depth;
	if (limit < 2U) {
		writer->failed = 1;
		return E2BIG;
	}

	total = 2U;
	for (index = 0; index < length; index++) {
		step = key_unit_encoded_size((uint16_t)bytes[index]);
		if (step > limit - total) {
			writer->failed = 1;
			return E2BIG;
		}

		total += step;
	}

	/* Reserves exact room in all active buffers before writing. */
	error = key_writer_reserve_both(writer, total);
	if (error != 0)
		return error;

	/* Writes the binary tag, encoded bytes, and trailing zero terminator. */
	start = writer->key.length;
	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_BINARY);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	for (index = 0; index < length; index++) {
		step = key_encode_unit((uint16_t)bytes[index], encoded_unit);
		error = wb_buffer_append(&writer->key, encoded_unit, step);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_END);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	/* Mirrors the newly encoded bytes into original when tracking -0. */
	if (writer->minus_zero) {
		error = wb_buffer_append(&writer->original, writer->key.data + start, total);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	/* Marks a top-level value complete once written outside any array. */
	if (writer->depth == 0)
		writer->has_root = 1;

	/* Succeeded: the binary key has been appended. */
	return 0;
}

/*
 * Opens a new array key or nested array element.
 *
 * Returns E2BIG when nesting would exceed WB_IDB_KEY_DEPTH_MAX or the
 * encoded key (including closing terminators) would exceed WB_IDB_KEY_MAX.
 */
int
wb_idb_key_writer_array_open(
	struct wb_idb_key_writer *writer)
{
	int allowed;
	int error;

	/* Refuses a missing, finished, failed, or already-populated writer. */
	allowed = key_writer_can_value(writer);
	if (!allowed)
		return EINVAL;

	/* Enforces the 64-level array nesting limit. */
	if (writer->depth >= WB_IDB_KEY_DEPTH_MAX) {
		writer->failed = 1;
		return E2BIG;
	}

	/* Checks room for this tag plus closing terminators for all open arrays. */
	if (writer->depth + 2U > WB_IDB_KEY_MAX - writer->key.length) {
		writer->failed = 1;
		return E2BIG;
	}

	/* Reserves one byte in all active buffers before writing. */
	error = key_writer_reserve_both(writer, 1U);
	if (error != 0)
		return error;

	/* Appends the array tag and raises the nesting depth. */
	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_ARRAY);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	if (writer->minus_zero) {
		error = wb_buffer_append_byte(&writer->original, WB_IDB_KEY_TAG_ARRAY);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	writer->depth++;

	/* Succeeded: a new array scope is open. */
	return 0;
}

/*
 * Closes the innermost open array key.
 */
int
wb_idb_key_writer_array_close(
	struct wb_idb_key_writer *writer)
{
	int error;

	/* Refuses an invalid state or closing when no array is open. */
	if (writer == NULL || writer->failed || writer->ended || writer->depth == 0) {
		if (writer != NULL)
			writer->failed = 1;
		return EINVAL;
	}

	/* Reserves one byte in all active buffers before writing. */
	error = key_writer_reserve_both(writer, 1U);
	if (error != 0)
		return error;

	/* Appends the array terminator and lowers the nesting depth. */
	error = wb_buffer_append_byte(&writer->key, WB_IDB_KEY_TAG_END);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	if (writer->minus_zero) {
		error = wb_buffer_append_byte(&writer->original, WB_IDB_KEY_TAG_END);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	writer->depth--;

	/* Marks the root key complete when the outermost array closes. */
	if (writer->depth == 0)
		writer->has_root = 1;

	/* Succeeded: the array scope is closed. */
	return 0;
}

/*
 * Finalizes the key writer after checking that exactly one complete key was
 * written and all arrays are closed.
 */
int
wb_idb_key_writer_end(
	struct wb_idb_key_writer *writer)
{
	/* Refuses an incomplete, empty, failed, or already-ended writer. */
	if (writer == NULL || writer->failed || writer->ended)
		return EINVAL;
	if (!writer->has_root || writer->depth != 0) {
		writer->failed = 1;
		return EINVAL;
	}

	/* Locks the writer against further writes. */
	writer->ended = 1;

	/* Succeeded: the encoded key is complete. */
	return 0;
}

/*
 * Releases all memory owned by a key writer.
 */
void
wb_idb_key_writer_release(
	struct wb_idb_key_writer *writer)
{
	/* Ignores a NULL writer. */
	if (writer == NULL)
		return;

	/* Frees both buffers and resets the state. */
	wb_buffer_release(&writer->key);
	wb_buffer_release(&writer->original);
	writer->minus_zero = 0;
	writer->depth = 0;
	writer->has_root = 0;
	writer->ended = 0;
	writer->failed = 0;
}

/*
 * Initializes a streaming key reader over an encoded key slice.
 *
 * When original is nonzero, the distinct -0 encoding is accepted for number
 * keys and decoded as -0.0; otherwise it is rejected with EINVAL.
 */
void
wb_idb_key_reader_init(
	struct wb_idb_key_reader *reader,
	const unsigned char *bytes,
	size_t length,
	int original)
{
	/* Binds the input slice and clears scratch buffers. */
	reader->bytes = bytes;
	reader->length = length;
	reader->at = 0;
	reader->depth = 0;
	reader->original = original;
	reader->finished = 0;
	wb_units_init(&reader->units);
	wb_buffer_init(&reader->scratch);
}

/*
 * Reads the next token from an encoded key.
 *
 * Emits WB_IDB_KEY_DONE once the root key has ended with no trailing bytes.
 */
int
wb_idb_key_reader_next(
	struct wb_idb_key_reader *reader,
	struct wb_idb_key_token *token)
{
	unsigned char tag;
	size_t end;
	size_t count;
	int allow_minus_zero;
	int error;

	/* Refuses missing outputs or a malformed input slice. */
	if (reader == NULL || token == NULL)
		return EINVAL;
	memset(token, 0, sizeof(*token));
	if (reader->bytes == NULL && reader->length != 0)
		return EINVAL;

	/* Reports DONE after the single root key, rejecting any trailing bytes. */
	if (reader->finished) {
		if (reader->at != reader->length)
			return EINVAL;
		token->kind = WB_IDB_KEY_DONE;
		return 0;
	}

	/* Rejects an unexpected end of input or a key crossing the 1 MiB limit. */
	if (reader->at >= reader->length)
		return EINVAL;
	if (reader->at >= WB_IDB_KEY_MAX)
		return E2BIG;

	/* Dispatches on the next leading tag byte. */
	tag = reader->bytes[reader->at];
	switch (tag) {
	case WB_IDB_KEY_TAG_END:
		if (reader->depth == 0)
			return EINVAL;
		reader->at++;
		reader->depth--;
		if (reader->depth == 0)
			reader->finished = 1;
		token->kind = WB_IDB_KEY_ARRAY_CLOSE;
		return 0;

	case WB_IDB_KEY_TAG_NUMBER:
	case WB_IDB_KEY_TAG_DATE:
		if (reader->length - reader->at < KEY_DOUBLE_BYTES)
			return EINVAL;
		if (reader->at + KEY_DOUBLE_BYTES > WB_IDB_KEY_MAX)
			return E2BIG;
		allow_minus_zero = 0;
		if (tag == WB_IDB_KEY_TAG_NUMBER && reader->original != 0)
			allow_minus_zero = 1;
		error = key_decode_double_bytes(reader->bytes + reader->at + 1U, allow_minus_zero, &token->number);
		if (error != 0)
			return error;
		reader->at += KEY_DOUBLE_BYTES;
		if (reader->depth == 0)
			reader->finished = 1;
		if (tag == WB_IDB_KEY_TAG_NUMBER)
			token->kind = WB_IDB_KEY_NUMBER;
		else
			token->kind = WB_IDB_KEY_DATE;
		return 0;

	case WB_IDB_KEY_TAG_STRING:
		error = key_scan_string(reader->bytes, reader->length, reader->at + 1U, &end, &count);
		if (error != 0)
			return error;
		wb_units_clear(&reader->units);
		if (count != 0) {
			error = wb_units_reserve(&reader->units, count);
			if (error != 0) {
				wb_idb_key_reader_release(reader);
				return error;
			}

			key_decode_string_unchecked(reader->bytes, reader->at + 1U, end - 1U, reader->units.data);
			reader->units.length = count;
		}

		reader->at = end;
		if (reader->depth == 0)
			reader->finished = 1;
		token->kind = WB_IDB_KEY_STRING;
		token->units = reader->units.data;
		token->length = reader->units.length;
		return 0;

	case WB_IDB_KEY_TAG_BINARY:
		error = key_scan_binary(reader->bytes, reader->length, reader->at + 1U, &end, &count);
		if (error != 0)
			return error;
		wb_buffer_clear(&reader->scratch);
		if (count != 0) {
			error = wb_buffer_reserve(&reader->scratch, count);
			if (error != 0) {
				wb_idb_key_reader_release(reader);
				return error;
			}

			key_decode_binary_unchecked(reader->bytes, reader->at + 1U, end - 1U, reader->scratch.data);
			reader->scratch.length = count;
			reader->scratch.data[count] = '\0';
		}

		reader->at = end;
		if (reader->depth == 0)
			reader->finished = 1;
		token->kind = WB_IDB_KEY_BINARY;
		token->bytes = reader->scratch.data;
		token->length = reader->scratch.length;
		return 0;

	case WB_IDB_KEY_TAG_ARRAY:
		if (reader->depth >= WB_IDB_KEY_DEPTH_MAX)
			return E2BIG;
		reader->at++;
		reader->depth++;
		token->kind = WB_IDB_KEY_ARRAY_OPEN;
		return 0;

	default:
		return EINVAL;
	}
}

/*
 * Releases scratch buffers owned by a key reader.
 */
void
wb_idb_key_reader_release(
	struct wb_idb_key_reader *reader)
{
	/* Ignores a NULL reader. */
	if (reader == NULL)
		return;

	/* Frees the string and binary scratch buffers. */
	wb_units_release(&reader->units);
	wb_buffer_release(&reader->scratch);
}

/*
 * Validates and measures one canonical encoded key at the start of bytes.
 *
 * Trailing bytes after the first complete key are permitted so composite
 * keys (such as index key followed by primary key) can be split cleanly.
 */
int
wb_idb_key_measure(
	const unsigned char *bytes,
	size_t length,
	int original,
	size_t *used)
{
	double ignored_number;
	unsigned char tag;
	size_t at;
	size_t end;
	size_t count;
	unsigned depth;
	int allow_minus_zero;
	int error;

	/* Refuses missing output or an empty input slice. */
	if (used == NULL)
		return EINVAL;
	*used = 0;
	if (bytes == NULL || length == 0)
		return EINVAL;

	/* Walks one complete key iteratively without heap allocation. */
	at = 0;
	depth = 0;
	for (;;) {
		if (at >= length)
			return EINVAL;
		if (at >= WB_IDB_KEY_MAX)
			return E2BIG;

		/* Validates one tag and advances past its payload. */
		tag = bytes[at];
		switch (tag) {
		case WB_IDB_KEY_TAG_END:
			if (depth == 0)
				return EINVAL;
			at++;
			depth--;
			if (depth == 0) {
				*used = at;
				return 0;
			}

			break;

		case WB_IDB_KEY_TAG_NUMBER:
		case WB_IDB_KEY_TAG_DATE:
			if (length - at < KEY_DOUBLE_BYTES)
				return EINVAL;
			if (at + KEY_DOUBLE_BYTES > WB_IDB_KEY_MAX)
				return E2BIG;
			allow_minus_zero = 0;
			if (tag == WB_IDB_KEY_TAG_NUMBER && original != 0)
				allow_minus_zero = 1;
			error = key_decode_double_bytes(bytes + at + 1U, allow_minus_zero, &ignored_number);
			if (error != 0)
				return error;
			at += KEY_DOUBLE_BYTES;
			if (depth == 0) {
				*used = at;
				return 0;
			}

			break;

		case WB_IDB_KEY_TAG_STRING:
			error = key_scan_string(bytes, length, at + 1U, &end, &count);
			if (error != 0)
				return error;
			at = end;
			if (depth == 0) {
				*used = at;
				return 0;
			}

			break;

		case WB_IDB_KEY_TAG_BINARY:
			error = key_scan_binary(bytes, length, at + 1U, &end, &count);
			if (error != 0)
				return error;
			at = end;
			if (depth == 0) {
				*used = at;
				return 0;
			}

			break;

		case WB_IDB_KEY_TAG_ARRAY:
			if (depth >= WB_IDB_KEY_DEPTH_MAX)
				return E2BIG;
			at++;
			depth++;
			break;

		default:
			return EINVAL;
		}
	}
}

/*
 * Compares two encoded key byte slices lexicographically.
 *
 * Returns -1 when a precedes b, 1 when a follows b, and 0 when equal.
 */
int
wb_idb_key_compare(
	const unsigned char *a,
	size_t a_length,
	const unsigned char *b,
	size_t b_length)
{
	size_t shared;
	int order;

	/* Compares the shared prefix byte by byte. */
	shared = a_length;
	if (b_length < shared)
		shared = b_length;
	if (shared != 0) {
		order = memcmp(a, b, shared);
		if (order < 0)
			return -1;
		if (order > 0)
			return 1;
	}

	/* Shorter prefix precedes a longer slice with the same prefix. */
	if (a_length < b_length)
		return -1;
	if (a_length > b_length)
		return 1;

	/* Succeeded: both byte slices are identical. */
	return 0;
}

/*
 * Computes the shortest prefix of at that lies strictly after before and at or
 * before at (or empty when before is absent).
 */
int
wb_idb_key_separator(
	const unsigned char *before,
	size_t before_length,
	const unsigned char *at,
	size_t at_length,
	struct wb_buffer *out)
{
	size_t shared;
	size_t prefix_length;
	int error;

	/* Validates output buffer and slice pointers. */
	if (out == NULL)
		return EINVAL;
	if (before == NULL && before_length != 0)
		return EINVAL;
	if (at == NULL && at_length != 0)
		return EINVAL;

	/* Emits an empty separator when there is no preceding key. */
	wb_buffer_clear(out);
	if (before_length == 0)
		return 0;

	/* Finds the first byte position where before and at differ. */
	shared = 0;
	while (shared < before_length &&
	       shared < at_length &&
	       before[shared] == at[shared]) {
		shared++;
	}

	/* Refuses inputs that do not satisfy before < at. */
	if (shared == at_length)
		return EINVAL;
	if (shared < before_length && before[shared] > at[shared])
		return EINVAL;

	/* Keeps one byte past the common prefix, which is strictly greater than before. */
	prefix_length = shared + 1U;
	error = wb_buffer_append(out, at, prefix_length);
	if (error != 0) {
		wb_buffer_clear(out);
		return error;
	}

	/* Succeeded: out holds the shortest valid prefix of at. */
	return 0;
}

/* Reports whether IEEE 754 binary64 bits represent a NaN. */
static int
key_double_is_nan(
	uint64_t bits)
{
	/* Exponent all ones with a nonzero significand is NaN. */
	if ((bits & KEY_DBL_EXP_MASK) == KEY_DBL_EXP_MASK &&
	    (bits & KEY_DBL_MANT_MASK) != 0U)
		return 1;

	/* Succeeded: the value is finite or infinite, not NaN. */
	return 0;
}

/* Encodes IEEE 754 binary64 bits into an 8-byte order-preserving big-endian run. */
static void
key_encode_double_bits(
	uint64_t bits,
	unsigned char *out)
{
	uint64_t ordered;
	unsigned index;

	/* Flips all bits for negative numbers, or only the sign bit for non-negative ones. */
	if ((bits & KEY_DBL_SIGN_MASK) != 0U)
		ordered = ~bits;
	else
		ordered = bits ^ KEY_DBL_SIGN_MASK;

	/* Emits the transformed 64-bit integer in big-endian order. */
	for (index = 0; index < 8U; index++)
		out[index] = (unsigned char)((ordered >> (56U - index * 8U)) & 0xffU);
}

/* Decodes an 8-byte order-preserving IEEE 754 double, rejecting NaN and disallowed -0. */
static int
key_decode_double_bytes(
	const unsigned char *in,
	int allow_minus_zero,
	double *out)
{
	uint64_t ordered;
	uint64_t bits;
	unsigned index;
	int is_nan;

	/* Reassembles the big-endian 64-bit integer. */
	ordered = 0U;
	for (index = 0; index < 8U; index++)
		ordered = (ordered << 8) | (uint64_t)in[index];

	/* Reverses the sign-dependent bit flip. */
	if ((ordered & KEY_DBL_SIGN_MASK) != 0U)
		bits = ordered ^ KEY_DBL_SIGN_MASK;
	else
		bits = ~ordered;

	/* Rejects NaN and rejects -0 unless original-form decoding was requested. */
	is_nan = key_double_is_nan(bits);
	if (is_nan)
		return EINVAL;
	if (bits == KEY_DBL_SIGN_MASK && !allow_minus_zero)
		return EINVAL;

	/* Publishes the decoded double. */
	memcpy(out, &bits, sizeof(bits));

	/* Succeeded: the double is valid. */
	return 0;
}

/* Reports whether a key writer can accept another value or array start. */
static int
key_writer_can_value(
	const struct wb_idb_key_writer *writer)
{
	/* Rejects NULL, failed, ended, or already-complete top-level writers. */
	if (writer == NULL)
		return 0;
	if (writer->failed || writer->ended)
		return 0;
	if (writer->depth == 0 && writer->has_root != 0)
		return 0;

	/* Succeeded: another value fits at the current position. */
	return 1;
}

/* Releases partial writer buffers on out-of-memory and marks the writer failed. */
static void
key_writer_fail_oom(
	struct wb_idb_key_writer *writer)
{
	/* Frees any partial allocations immediately so callers never see leaks. */
	wb_buffer_release(&writer->key);
	wb_buffer_release(&writer->original);
	writer->failed = 1;
}

/* Reserves extra bytes in key and, when active, in original. */
static int
key_writer_reserve_both(
	struct wb_idb_key_writer *writer,
	size_t extra)
{
	int error;

	/* Reserves space in the comparison buffer. */
	error = wb_buffer_reserve(&writer->key, extra);
	if (error != 0) {
		key_writer_fail_oom(writer);
		return error;
	}

	/* Reserves matching space in the original-key buffer when active. */
	if (writer->minus_zero) {
		error = wb_buffer_reserve(&writer->original, extra);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	/* Succeeded: all active buffers have room. */
	return 0;
}

/* Initializes the original-key shadow buffer with all bytes written so far. */
static int
key_writer_enable_original(
	struct wb_idb_key_writer *writer)
{
	int error;

	/* Copies the prefix already emitted into key. */
	if (writer->key.length != 0) {
		error = wb_buffer_append(&writer->original, writer->key.data, writer->key.length);
		if (error != 0) {
			key_writer_fail_oom(writer);
			return error;
		}
	}

	writer->minus_zero = 1;

	/* Succeeded: original mirrors key up to the current byte. */
	return 0;
}

/* Returns the encoded byte width (1, 2, or 3) of one UTF-16 code unit. */
static size_t
key_unit_encoded_size(
	uint16_t unit)
{
	/* Low ASCII-range units fit in one byte, mid range in two, the rest in three. */
	if (unit <= KEY_UNIT_1B_MAX)
		return 1U;
	if (unit <= KEY_UNIT_2B_MAX)
		return 2U;

	/* Succeeded: upper code units take three bytes. */
	return 3U;
}

/* Encodes one UTF-16 code unit into out and reports the number of bytes written. */
static size_t
key_encode_unit(
	uint16_t unit,
	unsigned char *out)
{
	uint16_t shifted;

	/* Units up to 0x7e encode as unit + 1 so 0x00 remains the terminator. */
	if (unit <= KEY_UNIT_1B_MAX) {
		out[0] = (unsigned char)(unit + 1U);
		return 1U;
	}

	/* Units from 0x7f to 0x407e encode in two bytes starting with 0x80..0xbf. */
	if (unit <= KEY_UNIT_2B_MAX) {
		shifted = (uint16_t)(unit - (KEY_UNIT_1B_MAX + 1U));
		out[0] = (unsigned char)(KEY_UNIT_2B_PREFIX | (shifted >> 8));
		out[1] = (unsigned char)(shifted & 0xffU);
		return 2U;
	}

	/* Higher units encode as 0xc0 followed by the big-endian 16-bit unit. */
	out[0] = KEY_UNIT_3B_PREFIX;
	out[1] = (unsigned char)(unit >> 8);
	out[2] = (unsigned char)(unit & 0xffU);

	/* Succeeded: three bytes written. */
	return 3U;
}

/* Validates and counts one encoded string payload starting after its 0x30 tag. */
static int
key_scan_string(
	const unsigned char *bytes,
	size_t length,
	size_t start,
	size_t *end,
	size_t *unit_count)
{
	size_t at;
	size_t count;
	unsigned char lead;
	uint16_t unit;

	/* Walks canonical encoded code units until the zero terminator. */
	at = start;
	count = 0;
	for (;;) {
		if (at >= length)
			return EINVAL;
		if (at >= WB_IDB_KEY_MAX)
			return E2BIG;

		/* Decodes one code unit's width and checks its canonical range. */
		lead = bytes[at];
		if (lead == WB_IDB_KEY_TAG_END) {
			at++;
			*end = at;
			*unit_count = count;
			return 0;
		}

		if (lead <= 0x7fU) {
			at++;
		} else if (lead < KEY_UNIT_3B_PREFIX) {
			if (length - at < 2U)
				return EINVAL;
			if (at + 2U > WB_IDB_KEY_MAX)
				return E2BIG;
			at += 2U;
		} else if (lead == KEY_UNIT_3B_PREFIX) {
			if (length - at < 3U)
				return EINVAL;
			if (at + 3U > WB_IDB_KEY_MAX)
				return E2BIG;
			unit = (uint16_t)(((uint16_t)bytes[at + 1U] << 8) | (uint16_t)bytes[at + 2U]);
			if (unit <= KEY_UNIT_2B_MAX)
				return EINVAL;
			at += 3U;
		} else {
			return EINVAL;
		}

		count++;
	}
}

/* Validates and counts one encoded binary payload starting after its 0x40 tag. */
static int
key_scan_binary(
	const unsigned char *bytes,
	size_t length,
	size_t start,
	size_t *end,
	size_t *byte_count)
{
	size_t at;
	size_t count;
	unsigned char lead;

	/* Walks canonical encoded bytes (0x00..0xff) until the zero terminator. */
	at = start;
	count = 0;
	for (;;) {
		if (at >= length)
			return EINVAL;
		if (at >= WB_IDB_KEY_MAX)
			return E2BIG;

		/* Accepts 1-byte encodings for 0..0x7e and 0x80 + 0..0x80 for 0x7f..0xff. */
		lead = bytes[at];
		if (lead == WB_IDB_KEY_TAG_END) {
			at++;
			*end = at;
			*byte_count = count;
			return 0;
		}

		if (lead <= 0x7fU) {
			at++;
		} else if (lead == KEY_UNIT_2B_PREFIX) {
			if (length - at < 2U)
				return EINVAL;
			if (at + 2U > WB_IDB_KEY_MAX)
				return E2BIG;
			if (bytes[at + 1U] > KEY_BINARY_2B_MAX_TAIL)
				return EINVAL;
			at += 2U;
		} else {
			return EINVAL;
		}

		count++;
	}
}

/* Decodes a previously validated string payload into out. */
static void
key_decode_string_unchecked(
	const unsigned char *bytes,
	size_t start,
	size_t end,
	uint16_t *out)
{
	size_t at;
	size_t index;
	unsigned char lead;
	uint16_t shifted;

	/* Unpacks each canonical 1-, 2-, or 3-byte code unit in order. */
	at = start;
	index = 0;
	while (at < end) {
		lead = bytes[at];
		if (lead <= 0x7fU) {
			out[index] = (uint16_t)(lead - 1U);
			at++;
		} else if (lead < KEY_UNIT_3B_PREFIX) {
			shifted = (uint16_t)(((uint16_t)(lead & 0x3fU) << 8) | (uint16_t)bytes[at + 1U]);
			out[index] = (uint16_t)(shifted + KEY_UNIT_1B_MAX + 1U);
			at += 2U;
		} else {
			out[index] = (uint16_t)(((uint16_t)bytes[at + 1U] << 8) | (uint16_t)bytes[at + 2U]);
			at += 3U;
		}

		index++;
	}
}

/* Decodes a previously validated binary payload into out. */
static void
key_decode_binary_unchecked(
	const unsigned char *bytes,
	size_t start,
	size_t end,
	unsigned char *out)
{
	size_t at;
	size_t index;
	unsigned char lead;

	/* Unpacks each canonical 1- or 2-byte value in order. */
	at = start;
	index = 0;
	while (at < end) {
		lead = bytes[at];
		if (lead <= 0x7fU) {
			out[index] = (unsigned char)(lead - 1U);
			at++;
		} else {
			out[index] = (unsigned char)(bytes[at + 1U] + KEY_UNIT_1B_MAX + 1U);
			at += 2U;
		}

		index++;
	}
}
