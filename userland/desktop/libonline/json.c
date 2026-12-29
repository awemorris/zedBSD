/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Bounded JSON parsing, writing and typed accessors (json.h).
 *
 * Builds on userland/desktop/mediastorage/json.[ch] via fmemopen and
 * open_memstream.  Before parsing, a non-recursive single pass verifies that
 * the input is valid UTF-8 with no NUL bytes, stays within the depth and
 * value-count limits, and has no trailing tokens, replacing escaped lone
 * surrogates and \u0000 with \ufffd in a private copy when needed.  Writing
 * runs the same pre-check on the serialized output so 0 guarantees parseable
 * JSON.
 */

#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* States for the non-recursive pre-scan state machine. */
enum json_scan_expect {
	JSON_EXPECT_VALUE = 0,
	JSON_EXPECT_OBJ_FIRST,
	JSON_EXPECT_OBJ_KEY,
	JSON_EXPECT_OBJ_COLON,
	JSON_EXPECT_ARR_FIRST,
	JSON_EXPECT_AFTER_VALUE
};

static int json_is_space(unsigned char byte);
static int json_hex_value(unsigned char byte);
static int json_parse_u16_hex(const unsigned char *bytes, uint32_t *code_out);
static int json_utf8_step(const unsigned char *data, size_t length, size_t *step_out);
static int json_is_valid_utf8(const char *text);
static int json_scan_string(const unsigned char *data, size_t length, size_t *pos_ptr, unsigned char *rewrite, int *needs_rewrite);
static int json_scan_number(const unsigned char *data, size_t length, size_t *pos_ptr);
static int json_prescan(const unsigned char *data, size_t length, unsigned char *rewrite, int *needs_rewrite);
static int json_parse_int64(const char *text, int64_t *number);
static int json_parse_digits(const char *text, size_t count, int *out);
static int json_days_in_month(int year, int month);

/*
 * Parses a bounded UTF-8 JSON document from memory into an mj_value tree.
 *
 * Skips one leading UTF-8 BOM, validates UTF-8, NUL absence, nesting depth
 * (at most 32), total value count (at most 200,000) and trailing bytes in a
 * single pass before calling mj_read through fmemopen.  Escaped lone UTF-16
 * surrogates and \u0000 in keys or string values are replaced with \ufffd in a
 * private copy so the caller's bytes are never modified.
 */
int
ol_json_parse(
	const void *bytes,
	size_t length,
	struct mj_value **value)
{
	const unsigned char *data;
	unsigned char *copy;
	const void *parse_buf;
	FILE *stream;
	int needs_rewrite;
	int error;

	/* Validates arguments and clears output before reading. */
	if (value == NULL)
		return EINVAL;
	*value = NULL;
	if (bytes == NULL || length == 0U)
		return EINVAL;
	if (length > OL_JSON_BYTES_MAX)
		return EMSGSIZE;

	/* Skips a single leading UTF-8 BOM if present. */
	data = bytes;
	if (length >= 3U && data[0] == 0xefU && data[1] == 0xbbU && data[2] == 0xbfU) {
		data += 3U;
		length -= 3U;
	}
	if (length == 0U)
		return EINVAL;

	/* Validates UTF-8, NUL absence, depth, value count and syntax in one pass. */
	needs_rewrite = 0;
	error = json_prescan(data, length, NULL, &needs_rewrite);
	if (error != 0)
		return error;

	/* Allocates a private copy only when lone surrogates or \u0000 need replacement. */
	copy = NULL;
	parse_buf = data;
	if (needs_rewrite != 0) {
		copy = malloc(length);
		if (copy == NULL)
			return ENOMEM;
		memcpy(copy, data, length);
		error = json_prescan(copy, length, copy, NULL);
		if (error != 0) {
			free(copy);
			return error;
		}
		parse_buf = copy;
	}

	/* Opens a read-only memory stream over the validated buffer. */
	stream = fmemopen((void *)parse_buf, length, "rb");
	if (stream == NULL) {
		error = errno;
		free(copy);
		if (error == ENOMEM)
			return ENOMEM;
		return EINVAL;
	}

	/* Parses the document into an owned mj_value tree. */
	error = mj_read(stream, value);
	(void)fclose(stream);
	free(copy);
	if (error == EFBIG)
		return EMSGSIZE;
	if (error != 0)
		return error;

	/* Succeeded: caller owns *value and releases it with mj_free. */
	return 0;
}

/*
 * Serializes an mj_value tree into a freshly allocated NUL-terminated buffer.
 *
 * Runs the same bounded pre-check as ol_json_parse on the serialized text, so
 * returning 0 guarantees the output can be parsed back cleanly.
 */
int
ol_json_write(
	const struct mj_value *value,
	char **text,
	size_t *length)
{
	FILE *stream;
	char *buf;
	size_t len;
	int write_error;
	int close_result;
	int close_error;
	int check_error;

	/* Validates arguments and clears outputs before allocating. */
	if (text != NULL)
		*text = NULL;
	if (length != NULL)
		*length = 0U;
	if (value == NULL || text == NULL)
		return EINVAL;

	/* Opens a growing memory stream backed by malloc. */
	buf = NULL;
	len = 0U;
	stream = open_memstream(&buf, &len);
	if (stream == NULL) {
		if (errno != 0)
			return errno;
		return ENOMEM;
	}

	/* Emits the JSON text and closes the stream to flush and NUL-terminate buf. */
	write_error = mj_write(stream, value);
	close_result = fclose(stream);
	close_error = 0;
	if (close_result != 0) {
		close_error = errno;
		if (close_error == 0)
			close_error = EIO;
	}

	/* Discards the buffer if writing or flushing failed. */
	if (write_error != 0) {
		free(buf);
		return write_error;
	}
	if (close_error != 0) {
		free(buf);
		return close_error;
	}
	if (buf == NULL)
		return ENOMEM;

	/* Verifies the serialized text passes ol_json_parse's size and pre-scan rules. */
	if (len == 0U) {
		free(buf);
		return EINVAL;
	}
	if (len > OL_JSON_BYTES_MAX) {
		free(buf);
		return EMSGSIZE;
	}
	check_error = json_prescan((const unsigned char *)buf, len, NULL, NULL);
	if (check_error != 0) {
		free(buf);
		return check_error;
	}

	/* Publishes the owned serialized buffer and its byte length. */
	*text = buf;
	if (length != NULL)
		*length = len;

	/* Succeeded: caller owns *text and frees it with free. */
	return 0;
}

/*
 * Returns the string value of an object member, or NULL if absent or not a string.
 */
const char *
ol_json_text(
	struct mj_value *object,
	const char *key)
{
	struct mj_value *child;

	/* Rejects NULL arguments before searching. */
	if (object == NULL || key == NULL)
		return NULL;

	/* Looks up the member and requires it to be a JSON string. */
	child = mj_get(object, key);
	if (child == NULL || child->type != MJ_STRING)
		return NULL;

	/* Succeeded: returns borrowed pointer to the string text. */
	return child->text;
}

/*
 * Returns the object value of an object member, or NULL if absent or not an object.
 */
struct mj_value *
ol_json_object(
	struct mj_value *object,
	const char *key)
{
	struct mj_value *child;

	/* Rejects NULL arguments before searching. */
	if (object == NULL || key == NULL)
		return NULL;

	/* Looks up the member and requires it to be a JSON object. */
	child = mj_get(object, key);
	if (child == NULL || child->type != MJ_OBJECT)
		return NULL;

	/* Succeeded: returns borrowed pointer to the nested object. */
	return child;
}

/*
 * Returns the array value of an object member, or NULL if absent or not an array.
 */
struct mj_value *
ol_json_array(
	struct mj_value *object,
	const char *key)
{
	struct mj_value *child;

	/* Rejects NULL arguments before searching. */
	if (object == NULL || key == NULL)
		return NULL;

	/* Looks up the member and requires it to be a JSON array. */
	child = mj_get(object, key);
	if (child == NULL || child->type != MJ_ARRAY)
		return NULL;

	/* Succeeded: returns borrowed pointer to the nested array. */
	return child;
}

/*
 * Reads a signed 64-bit integer from an object member encoded as a JSON number
 * or a string of decimal digits.
 *
 * Returns ENOENT when absent, EINVAL when not an integer (including decimals
 * with '.' or exponents with 'e'/'E'), or ERANGE when outside int64_t.
 */
int
ol_json_integer(
	struct mj_value *object,
	const char *key,
	int64_t *number)
{
	struct mj_value *child;
	int error;

	/* Validates arguments and requires an object container. */
	if (object == NULL || key == NULL || number == NULL)
		return EINVAL;
	if (object->type != MJ_OBJECT)
		return EINVAL;

	/* Locates the named member. */
	child = mj_get(object, key);
	if (child == NULL)
		return ENOENT;

	/* Accepts only JSON numbers or JSON strings holding decimal digits. */
	if ((child->type != MJ_NUMBER && child->type != MJ_STRING) || child->text == NULL)
		return EINVAL;

	/* Parses the exact base-10 integer representation without floating-point loss. */
	error = json_parse_int64(child->text, number);
	if (error != 0)
		return error;

	/* Succeeded: *number holds the exact 64-bit signed integer. */
	return 0;
}

/*
 * Reads a boolean member from a JSON object into *value (1 for true, 0 for false).
 *
 * Returns ENOENT when absent or EINVAL when not a JSON boolean literal.
 */
int
ol_json_boolean(
	struct mj_value *object,
	const char *key,
	int *value)
{
	struct mj_value *child;
	int cmp;

	/* Validates arguments and requires an object container. */
	if (object == NULL || key == NULL || value == NULL)
		return EINVAL;
	if (object->type != MJ_OBJECT)
		return EINVAL;

	/* Locates the named member. */
	child = mj_get(object, key);
	if (child == NULL)
		return ENOENT;

	/* Accepts only the true and false literals, rejecting null and other types. */
	if (child->type != MJ_LITERAL || child->text == NULL)
		return EINVAL;
	cmp = strcmp(child->text, "true");
	if (cmp == 0) {
		*value = 1;
		return 0;
	}
	cmp = strcmp(child->text, "false");
	if (cmp == 0) {
		*value = 0;
		return 0;
	}

	/* Reports a non-boolean literal such as null. */
	return EINVAL;
}

/*
 * Parses an RFC 3339 timestamp with Z or a numeric offset into UTC Unix seconds
 * and optional nanoseconds.
 *
 * Truncates fractional seconds beyond 9 digits, clamps leap second :60 to 59,
 * and rejects timestamps without an explicit timezone offset.
 */
int
ol_json_time(
	const char *text,
	int64_t *seconds,
	int *nanoseconds)
{
	const char *cursor;
	int year;
	int month;
	int day;
	int hour;
	int minute;
	int second;
	int off_hour;
	int off_minute;
	int off_sign;
	int max_day;
	int ns;
	int scale;
	int64_t y;
	int64_t era;
	int64_t yoe;
	int64_t doy;
	int64_t doe;
	int64_t days;
	int64_t offset_sec;
	int64_t total_sec;
	int error;

	/* Validates output pointers and input presence. */
	if (text == NULL || seconds == NULL)
		return EINVAL;

	/* Parses YYYY-MM-DD. */
	cursor = text;
	error = json_parse_digits(cursor, 4U, &year);
	if (error != 0)
		return EINVAL;
	cursor += 4U;
	if (*cursor != '-')
		return EINVAL;
	cursor++;
	error = json_parse_digits(cursor, 2U, &month);
	if (error != 0 || month < 1 || month > 12)
		return EINVAL;
	cursor += 2U;
	if (*cursor != '-')
		return EINVAL;
	cursor++;
	error = json_parse_digits(cursor, 2U, &day);
	max_day = json_days_in_month(year, month);
	if (error != 0 || day < 1 || day > max_day)
		return EINVAL;
	cursor += 2U;

	/* Requires the RFC 3339 date-time separator T or t. */
	if (*cursor != 'T' && *cursor != 't')
		return EINVAL;
	cursor++;

	/* Parses HH:MM:SS, clamping leap second 60 to 59. */
	error = json_parse_digits(cursor, 2U, &hour);
	if (error != 0 || hour < 0 || hour > 23)
		return EINVAL;
	cursor += 2U;
	if (*cursor != ':')
		return EINVAL;
	cursor++;
	error = json_parse_digits(cursor, 2U, &minute);
	if (error != 0 || minute < 0 || minute > 59)
		return EINVAL;
	cursor += 2U;
	if (*cursor != ':')
		return EINVAL;
	cursor++;
	error = json_parse_digits(cursor, 2U, &second);
	if (error != 0 || second < 0 || second > 60)
		return EINVAL;
	if (second == 60)
		second = 59;
	cursor += 2U;

	/* Parses optional fractional seconds, keeping up to 9 digits and truncating the rest. */
	ns = 0;
	if (*cursor == '.') {
		cursor++;
		if (*cursor < '0' || *cursor > '9')
			return EINVAL;
		scale = 100000000;
		while (*cursor >= '0' && *cursor <= '9') {
			if (scale > 0) {
				ns += (*cursor - '0') * scale;
				scale /= 10;
			}
			cursor++;
		}
	}

	/* Requires either Z/z or a numeric +/-HH:MM offset. */
	if (*cursor == 'Z' || *cursor == 'z') {
		offset_sec = 0;
		cursor++;
	} else if (*cursor == '+' || *cursor == '-') {
		off_sign = 1;
		if (*cursor == '-')
			off_sign = -1;
		cursor++;
		error = json_parse_digits(cursor, 2U, &off_hour);
		if (error != 0 || off_hour < 0 || off_hour > 23)
			return EINVAL;
		cursor += 2U;
		if (*cursor != ':')
			return EINVAL;
		cursor++;
		error = json_parse_digits(cursor, 2U, &off_minute);
		if (error != 0 || off_minute < 0 || off_minute > 59)
			return EINVAL;
		cursor += 2U;
		offset_sec = (int64_t)off_sign * ((int64_t)off_hour * 3600LL + (int64_t)off_minute * 60LL);
	} else {
		return EINVAL;
	}

	/* Rejects any trailing bytes after the offset. */
	if (*cursor != '\0')
		return EINVAL;

	/* Converts the proleptic Gregorian date to days since 1970-01-01 using 64-bit integers. */
	y = (int64_t)year;
	if (month <= 2)
		y--;
	if (y >= 0)
		era = y / 400LL;
	else
		era = (y - 399LL) / 400LL;
	yoe = y - era * 400LL;
	if (month > 2)
		doy = (153LL * ((int64_t)month - 3LL) + 2LL) / 5LL + (int64_t)day - 1LL;
	else
		doy = (153LL * ((int64_t)month + 9LL) + 2LL) / 5LL + (int64_t)day - 1LL;
	doe = yoe * 365LL + yoe / 4LL - yoe / 100LL + doy;
	days = era * 146097LL + doe - 719468LL;

	/* Computes UTC seconds since the Unix epoch by subtracting the local offset. */
	total_sec = days * 86400LL +
		    (int64_t)hour * 3600LL +
		    (int64_t)minute * 60LL +
		    (int64_t)second -
		    offset_sec;
	*seconds = total_sec;
	if (nanoseconds != NULL)
		*nanoseconds = ns;

	/* Succeeded: timestamp converted to UTC seconds and nanoseconds. */
	return 0;
}

/*
 * Sets a string field on a JSON object, replacing any previous value for key.
 *
 * Refuses invalid UTF-8 in key or text with EINVAL without modifying object.
 */
int
ol_json_set_text(
	struct mj_value *object,
	const char *key,
	const char *text)
{
	int valid;
	int error;

	/* Validates arguments and requires an object container. */
	if (object == NULL || object->type != MJ_OBJECT || key == NULL || text == NULL)
		return EINVAL;

	/* Rejects non-UTF-8 keys or values before mutating object. */
	valid = json_is_valid_utf8(key);
	if (valid == 0)
		return EINVAL;
	valid = json_is_valid_utf8(text);
	if (valid == 0)
		return EINVAL;

	/* Delegates string storage to mj_set. */
	error = mj_set(object, key, MJ_STRING, text);
	if (error != 0)
		return error;

	/* Succeeded: object now holds the string under key. */
	return 0;
}

/*
 * Sets an integer number field on a JSON object.
 */
int
ol_json_set_integer(
	struct mj_value *object,
	const char *key,
	int64_t number)
{
	int error;

	/* Validates arguments and requires an object container. */
	if (object == NULL || object->type != MJ_OBJECT || key == NULL)
		return EINVAL;

	/* Delegates integer formatting and storage to mj_number. */
	error = mj_number(object, key, number);
	if (error != 0)
		return error;

	/* Succeeded: object now holds the formatted integer under key. */
	return 0;
}

/*
 * Sets a boolean literal field on a JSON object (nonzero as true, zero as false).
 */
int
ol_json_set_boolean(
	struct mj_value *object,
	const char *key,
	int value)
{
	const char *literal;
	int error;

	/* Validates arguments and requires an object container. */
	if (object == NULL || object->type != MJ_OBJECT || key == NULL)
		return EINVAL;

	/* Selects the JSON boolean literal spelling. */
	literal = "false";
	if (value != 0)
		literal = "true";

	/* Delegates literal storage to mj_set. */
	error = mj_set(object, key, MJ_LITERAL, literal);
	if (error != 0)
		return error;

	/* Succeeded: object now holds the boolean literal under key. */
	return 0;
}

/* Tells whether byte is one of the four RFC 8259 JSON whitespace characters. */
static int
json_is_space(
	unsigned char byte)
{
	/* Matches space, horizontal tab, line feed and carriage return only. */
	if (byte == ' ' || byte == '\t' || byte == '\n' || byte == '\r')
		return 1;

	/* Not JSON whitespace. */
	return 0;
}

/* Decodes one ASCII hexadecimal digit to 0..15, or returns -1 if invalid. */
static int
json_hex_value(
	unsigned char byte)
{
	/* Accepts decimal digits and upper- or lower-case A through F. */
	if (byte >= '0' && byte <= '9')
		return (int)(byte - '0');
	if (byte >= 'a' && byte <= 'f')
		return (int)(byte - 'a') + 10;
	if (byte >= 'A' && byte <= 'F')
		return (int)(byte - 'A') + 10;

	/* Not a hex digit. */
	return -1;
}

/* Parses four ASCII hex digits into a 16-bit code unit, returning 1 on success. */
static int
json_parse_u16_hex(
	const unsigned char *bytes,
	uint32_t *code_out)
{
	uint32_t code;
	size_t k;
	int digit;

	/* Accumulates four hex nibbles. */
	code = 0U;
	for (k = 0U; k < 4U; k++) {
		digit = json_hex_value(bytes[k]);
		if (digit < 0)
			return 0;
		code = (code << 4U) | (uint32_t)digit;
	}
	*code_out = code;

	/* Succeeded: *code_out holds the 16-bit value. */
	return 1;
}

/* Validates one UTF-8 scalar sequence at data[0], writing its byte length to *step_out. */
static int
json_utf8_step(
	const unsigned char *data,
	size_t length,
	size_t *step_out)
{
	size_t need;
	size_t k;
	uint32_t code;
	uint32_t smallest;
	unsigned char byte;

	/* Accepts single-byte ASCII directly. */
	if (length == 0U)
		return 0;
	byte = data[0];
	if (byte < 0x80U) {
		*step_out = 1U;
		return 1;
	}

	/* Determines expected continuation length and minimum scalar from the lead byte. */
	if (byte >= 0xc2U && byte <= 0xdfU) {
		need = 1U;
		code = (uint32_t)(byte & 0x1fU);
		smallest = 0x80U;
	} else if (byte >= 0xe0U && byte <= 0xefU) {
		need = 2U;
		code = (uint32_t)(byte & 0x0fU);
		smallest = 0x800U;
	} else if (byte >= 0xf0U && byte <= 0xf4U) {
		need = 3U;
		code = (uint32_t)(byte & 0x07U);
		smallest = 0x10000U;
	} else {
		return 0;
	}

	/* Requires all continuation bytes to be present and well-formed. */
	if (need > length - 1U)
		return 0;
	for (k = 1U; k <= need; k++) {
		byte = data[k];
		if ((byte & 0xc0U) != 0x80U)
			return 0;
		code = (code << 6U) | (uint32_t)(byte & 0x3fU);
	}

	/* Rejects overlong forms, UTF-16 surrogates and values past U+10FFFF. */
	if (code < smallest || code > 0x10ffffU)
		return 0;
	if (code >= 0xd800U && code <= 0xdfffU)
		return 0;

	*step_out = need + 1U;

	/* Succeeded: data[0..*step_out-1] is one valid UTF-8 scalar. */
	return 1;
}

/* Tells whether a NUL-terminated C string consists solely of valid UTF-8 scalars. */
static int
json_is_valid_utf8(
	const char *text)
{
	const unsigned char *bytes;
	size_t length;
	size_t pos;
	size_t step;
	int ok;

	/* Walks every UTF-8 sequence in text using the shared validator. */
	bytes = (const unsigned char *)text;
	length = strlen(text);
	pos = 0U;
	while (pos < length) {
		ok = json_utf8_step(bytes + pos, length - pos, &step);
		if (ok == 0)
			return 0;
		pos += step;
	}

	/* Succeeded: every byte sequence is valid UTF-8. */
	return 1;
}

/*
 * Scans one JSON string literal, verifying UTF-8 validity, NUL absence and
 * escapes, and noting or replacing escaped lone surrogates and \u0000.
 */
static int
json_scan_string(
	const unsigned char *data,
	size_t length,
	size_t *pos_ptr,
	unsigned char *rewrite,
	int *needs_rewrite)
{
	size_t pos;
	size_t esc_pos;
	size_t step;
	uint32_t code1;
	uint32_t code2;
	unsigned char byte;
	int paired;
	int ok;

	/* Requires an opening double quote. */
	pos = *pos_ptr;
	if (pos >= length || data[pos] != '"')
		return EINVAL;
	pos++;

	/* Validates every byte until the matching unescaped closing quote. */
	while (pos < length) {
		byte = data[pos];
		if (byte == '"') {
			*pos_ptr = pos + 1U;
			return 0;
		}

		/* Rejects unescaped control characters including NUL. */
		if (byte < 0x20U)
			return EINVAL;

		/* Validates backslash escape sequences and handles \u escapes. */
		if (byte == '\\') {
			esc_pos = pos;
			pos++;
			if (pos >= length)
				return EINVAL;
			byte = data[pos];
			if (byte == '"' || byte == '\\' || byte == '/' ||
			    byte == 'b' || byte == 'f' || byte == 'n' ||
			    byte == 'r' || byte == 't') {
				pos++;
				continue;
			}
			if (byte == 'u') {
				pos++;
				if (length - pos < 4U)
					return EINVAL;
				ok = json_parse_u16_hex(data + pos, &code1);
				if (ok == 0)
					return EINVAL;
				pos += 4U;

				/* Replaces \u0000 with \ufffd so strings never embed NUL. */
				if (code1 == 0U) {
					if (needs_rewrite != NULL)
						*needs_rewrite = 1;
					if (rewrite != NULL)
						memcpy(rewrite + esc_pos, "\\ufffd", 6U);
					continue;
				}

				/* Keeps valid surrogate pairs; replaces unpaired high surrogates. */
				if (code1 >= 0xd800U && code1 <= 0xdbffU) {
					paired = 0;
					if (length - pos >= 6U &&
					    data[pos] == '\\' &&
					    data[pos + 1U] == 'u') {
						ok = json_parse_u16_hex(data + pos + 2U, &code2);
						if (ok != 0 && code2 >= 0xdc00U && code2 <= 0xdfffU)
							paired = 1;
					}
					if (paired != 0) {
						pos += 6U;
					} else {
						if (needs_rewrite != NULL)
							*needs_rewrite = 1;
						if (rewrite != NULL)
							memcpy(rewrite + esc_pos, "\\ufffd", 6U);
					}
					continue;
				}

				/* Replaces any lone low surrogate with \ufffd. */
				if (code1 >= 0xdc00U && code1 <= 0xdfffU) {
					if (needs_rewrite != NULL)
						*needs_rewrite = 1;
					if (rewrite != NULL)
						memcpy(rewrite + esc_pos, "\\ufffd", 6U);
					continue;
				}
				continue;
			}
			return EINVAL;
		}

		/* Accepts printable ASCII characters directly. */
		if (byte < 0x80U) {
			pos++;
			continue;
		}

		/* Validates multi-byte UTF-8 sequences via the shared helper. */
		ok = json_utf8_step(data + pos, length - pos, &step);
		if (ok == 0)
			return EINVAL;
		pos += step;
	}

	/* Reached end of buffer before the closing quote. */
	return EINVAL;
}

/* Scans one RFC 8259 JSON number token. */
static int
json_scan_number(
	const unsigned char *data,
	size_t length,
	size_t *pos_ptr)
{
	size_t pos;

	/* Consumes optional leading minus sign. */
	pos = *pos_ptr;
	if (pos < length && data[pos] == '-')
		pos++;
	if (pos >= length)
		return EINVAL;

	/* Consumes integer part: either single 0 or [1-9][0-9]*. */
	if (data[pos] == '0') {
		pos++;
	} else if (data[pos] >= '1' && data[pos] <= '9') {
		pos++;
		while (pos < length && data[pos] >= '0' && data[pos] <= '9')
			pos++;
	} else {
		return EINVAL;
	}

	/* Consumes optional fraction part requiring at least one digit. */
	if (pos < length && data[pos] == '.') {
		pos++;
		if (pos >= length || data[pos] < '0' || data[pos] > '9')
			return EINVAL;
		while (pos < length && data[pos] >= '0' && data[pos] <= '9')
			pos++;
	}

	/* Consumes optional exponent part requiring at least one digit. */
	if (pos < length && (data[pos] == 'e' || data[pos] == 'E')) {
		pos++;
		if (pos < length && (data[pos] == '+' || data[pos] == '-'))
			pos++;
		if (pos >= length || data[pos] < '0' || data[pos] > '9')
			return EINVAL;
		while (pos < length && data[pos] >= '0' && data[pos] <= '9')
			pos++;
	}

	*pos_ptr = pos;

	/* Succeeded: pos points just past the number token. */
	return 0;
}

/*
 * Performs a single non-recursive pass over the input to verify UTF-8, NUL
 * absence, maximum nesting depth (32), maximum value count (200,000), and
 * absence of trailing tokens.
 */
static int
json_prescan(
	const unsigned char *data,
	size_t length,
	unsigned char *rewrite,
	int *needs_rewrite)
{
	unsigned char stack[OL_JSON_DEPTH_MAX];
	enum json_scan_expect expect;
	size_t pos;
	size_t values;
	unsigned depth;
	unsigned char byte;
	int is_space;
	int cmp;
	int error;

	/* Walks the entire input buffer once without recursion. */
	if (needs_rewrite != NULL)
		*needs_rewrite = 0;
	pos = 0U;
	depth = 0U;
	values = 0U;
	expect = JSON_EXPECT_VALUE;
	for (;;) {
		/* Advances over JSON whitespace between tokens. */
		while (pos < length) {
			is_space = json_is_space(data[pos]);
			if (is_space == 0)
				break;
			pos++;
		}
		if (pos >= length)
			break;

		byte = data[pos];

		/* Dispatches according to the syntactic position in the container stack. */
		if (expect == JSON_EXPECT_OBJ_FIRST) {
			if (byte == '}') {
				pos++;
				depth--;
				expect = JSON_EXPECT_AFTER_VALUE;
				continue;
			}
			if (byte != '"')
				return EINVAL;
			error = json_scan_string(data, length, &pos, rewrite, needs_rewrite);
			if (error != 0)
				return error;
			expect = JSON_EXPECT_OBJ_COLON;
			continue;
		}
		if (expect == JSON_EXPECT_OBJ_KEY) {
			if (byte != '"')
				return EINVAL;
			error = json_scan_string(data, length, &pos, rewrite, needs_rewrite);
			if (error != 0)
				return error;
			expect = JSON_EXPECT_OBJ_COLON;
			continue;
		}
		if (expect == JSON_EXPECT_OBJ_COLON) {
			if (byte != ':')
				return EINVAL;
			pos++;
			expect = JSON_EXPECT_VALUE;
			continue;
		}
		if (expect == JSON_EXPECT_ARR_FIRST) {
			if (byte == ']') {
				pos++;
				depth--;
				expect = JSON_EXPECT_AFTER_VALUE;
				continue;
			}
			expect = JSON_EXPECT_VALUE;
		}
		if (expect == JSON_EXPECT_AFTER_VALUE) {
			if (depth == 0U)
				return EINVAL;
			if (byte == ',') {
				pos++;
				if (stack[depth - 1U] == '{')
					expect = JSON_EXPECT_OBJ_KEY;
				else
					expect = JSON_EXPECT_VALUE;
				continue;
			}
			if (byte == '}' && stack[depth - 1U] == '{') {
				pos++;
				depth--;
				expect = JSON_EXPECT_AFTER_VALUE;
				continue;
			}
			if (byte == ']' && stack[depth - 1U] == '[') {
				pos++;
				depth--;
				expect = JSON_EXPECT_AFTER_VALUE;
				continue;
			}
			return EINVAL;
		}

		/* Expecting a JSON value: enforces the total value-count ceiling. */
		values++;
		if (values > OL_JSON_VALUES_MAX)
			return EMSGSIZE;

		/* Enters a nested container or scans a scalar value. */
		if (byte == '{') {
			if (depth >= OL_JSON_DEPTH_MAX)
				return EMSGSIZE;
			stack[depth] = '{';
			depth++;
			pos++;
			expect = JSON_EXPECT_OBJ_FIRST;
		} else if (byte == '[') {
			if (depth >= OL_JSON_DEPTH_MAX)
				return EMSGSIZE;
			stack[depth] = '[';
			depth++;
			pos++;
			expect = JSON_EXPECT_ARR_FIRST;
		} else if (byte == '"') {
			error = json_scan_string(data, length, &pos, rewrite, needs_rewrite);
			if (error != 0)
				return error;
			expect = JSON_EXPECT_AFTER_VALUE;
		} else if (byte == '-' || (byte >= '0' && byte <= '9')) {
			error = json_scan_number(data, length, &pos);
			if (error != 0)
				return error;
			expect = JSON_EXPECT_AFTER_VALUE;
		} else if (byte == 't' && length - pos >= 4U) {
			cmp = memcmp(data + pos, "true", 4U);
			if (cmp != 0)
				return EINVAL;
			pos += 4U;
			expect = JSON_EXPECT_AFTER_VALUE;
		} else if (byte == 'f' && length - pos >= 5U) {
			cmp = memcmp(data + pos, "false", 5U);
			if (cmp != 0)
				return EINVAL;
			pos += 5U;
			expect = JSON_EXPECT_AFTER_VALUE;
		} else if (byte == 'n' && length - pos >= 4U) {
			cmp = memcmp(data + pos, "null", 4U);
			if (cmp != 0)
				return EINVAL;
			pos += 4U;
			expect = JSON_EXPECT_AFTER_VALUE;
		} else {
			return EINVAL;
		}
	}

	/* Requires a complete single top-level value with all containers closed. */
	if (depth != 0U || expect != JSON_EXPECT_AFTER_VALUE)
		return EINVAL;

	/* Succeeded: input passed UTF-8, depth, count and syntax checks. */
	return 0;
}

/* Parses an exact base-10 signed 64-bit integer with no decimal point or exponent. */
static int
json_parse_int64(
	const char *text,
	int64_t *number)
{
	const char *cursor;
	uint64_t acc;
	uint64_t limit;
	uint64_t digit;
	int neg;
	int overflow;

	/* Handles an optional leading minus sign and requires at least one digit. */
	cursor = text;
	neg = 0;
	if (*cursor == '-') {
		neg = 1;
		cursor++;
	}
	if (*cursor < '0' || *cursor > '9')
		return EINVAL;

	/* Validates every character is an ASCII digit while checking int64_t bounds. */
	limit = (uint64_t)INT64_MAX;
	if (neg != 0)
		limit = (uint64_t)INT64_MAX + 1ULL;
	acc = 0ULL;
	overflow = 0;
	while (*cursor != '\0') {
		if (*cursor < '0' || *cursor > '9')
			return EINVAL;
		digit = (uint64_t)(*cursor - '0');
		if (overflow == 0) {
			if (acc > (limit - digit) / 10ULL)
				overflow = 1;
			else
				acc = acc * 10ULL + digit;
		}
		cursor++;
	}

	/* Reports out-of-range integers only after confirming pure digit syntax. */
	if (overflow != 0)
		return ERANGE;

	/* Converts the magnitude back to signed int64_t without signed overflow. */
	if (neg != 0) {
		if (acc == (uint64_t)INT64_MAX + 1ULL)
			*number = INT64_MIN;
		else
			*number = -(int64_t)acc;
	} else {
		*number = (int64_t)acc;
	}

	/* Succeeded: *number holds the parsed 64-bit integer. */
	return 0;
}

/* Parses exactly count ASCII decimal digits into *out. */
static int
json_parse_digits(
	const char *text,
	size_t count,
	int *out)
{
	size_t i;
	int value;

	/* Accumulates count consecutive decimal digits. */
	value = 0;
	for (i = 0U; i < count; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;
		value = value * 10 + (text[i] - '0');
	}
	*out = value;

	/* Succeeded: *out holds the parsed fixed-width integer. */
	return 0;
}

/* Returns the number of calendar days in the given Gregorian year and month. */
static int
json_days_in_month(
	int year,
	int month)
{
	int is_leap;

	/* Computes February's length using the Gregorian leap-year rule. */
	if (month == 2) {
		is_leap = 0;
		if ((year % 4 == 0 && year % 100 != 0) || year % 400 == 0)
			is_leap = 1;
		if (is_leap != 0)
			return 29;
		return 28;
	}

	/* Returns 30 for April, June, September and November. */
	if (month == 4 || month == 6 || month == 9 || month == 11)
		return 30;

	/* All remaining months have 31 days. */
	return 31;
}
