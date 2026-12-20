/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks of an HTTP/2 message's fields (net/h2-fields.h).
 */

#include "net/h2-fields.h"

#include <errno.h>
#include <string.h>

/*
 * The digits of a :status value (RFC 9113 8.3.2: a three-digit code).
 * Value referenced: RFC 9113 section 8.3.2 (the :status pseudo-header
 * field) and RFC 9110 section 15 (the status codes).
 */
#define FIELDS_STATUS_DIGITS	3U

/*
 * The most digits of a content-length value that cannot overflow 64 bits
 * (the largest 19-digit number is below 2^64).
 * Value referenced: RFC 9110 section 8.6 (Content-Length).
 */
#define FIELDS_LENGTH_DIGITS	19U

/*
 * The bits of the pseudo-header fields of a request, one each, to see that
 * each of the four comes once.
 * Value referenced: RFC 9113 section 8.3.1 (the request pseudo-header
 * fields).
 */
#define FIELDS_PSEUDO_METHOD	0x1U
#define FIELDS_PSEUDO_AUTHORITY	0x2U
#define FIELDS_PSEUDO_SCHEME	0x4U
#define FIELDS_PSEUDO_PATH	0x8U
#define FIELDS_PSEUDO_ALL	0xfU

/*
 * The fields that belong to one HTTP/1.1 connection and so have no place
 * in HTTP/2 (RFC 9113 8.2.2); the table ends with a NULL.
 * Value referenced: RFC 9113 section 8.2.2 (connection-specific header
 * fields).
 */
static const char *const fields_connection_specific[] = {
	"connection",
	"proxy-connection",
	"keep-alive",
	"transfer-encoding",
	"upgrade",
	NULL
};

static int fields_name_is(const struct hpack_field *field, const char *text);
static int fields_name_valid(const struct hpack_field *field);
static int fields_value_valid(const uint8_t *value, size_t length);
static int fields_is_token_octet(uint8_t octet);
static int fields_is_connection_specific(const struct hpack_field *field);
static int fields_te_valid(const struct hpack_field *field);
static int fields_take_status(struct h2_fields *fields, const struct hpack_field *field);
static int fields_take_content_length(struct h2_fields *fields, const struct hpack_field *field);

/*
 * Starts the check of one field section of a response.
 */
void
h2_fields_start(
	struct h2_fields *fields,
	int kind)
{
	/* A cleared state: nothing seen. */
	memset(fields, 0, sizeof(*fields));

	/* The kind of section; an unknown kind is a header section. */
	fields->kind = kind == H2_FIELDS_TRAILERS ? H2_FIELDS_TRAILERS : H2_FIELDS_RESPONSE;
}

/*
 * Checks one field of a response's section.
 */
int
h2_fields_take(
	struct h2_fields *fields,
	const struct hpack_field *field)
{
	int error;

	/* Refuses missing arguments and views that are not there. */
	if (fields == NULL || field == NULL)
		return EINVAL;
	if ((field->name == NULL && field->name_length > 0U) || (field->value == NULL && field->value_length > 0U))
		return EINVAL;

	/* The name and the value must be well formed whatever the field is. */
	if (!fields_name_valid(field))
		return EPROTO;
	if (!fields_value_valid(field->value, field->value_length))
		return EPROTO;

	/* A pseudo-header field: only :status, once, first, in a header section. */
	if (field->name[0] == ':')
		return fields_take_status(fields, field);

	/* From here on no pseudo-header field may come. */
	fields->regular_seen = 1;

	/* A field of the HTTP/1.1 connection has no place here. */
	if (fields_is_connection_specific(field))
		return EPROTO;

	/* A te field is only allowed with the value trailers. */
	if (fields_name_is(field, "te") && !fields_te_valid(field))
		return EPROTO;

	/* The content-length of a header section is read and kept; in a trailer section it is only checked as any field. */
	if (fields->kind == H2_FIELDS_RESPONSE && fields_name_is(field, "content-length")) {
		error = fields_take_content_length(fields, field);
		if (error != 0)
			return error;
	}

	/* Succeeded: the field is valid. */
	return 0;
}

/*
 * Checks the end of a response's section.
 */
int
h2_fields_finish(
	const struct h2_fields *fields)
{
	/* A missing state is no valid section. */
	if (fields == NULL)
		return EPROTO;

	/* A header section needs its :status. */
	if (fields->kind == H2_FIELDS_RESPONSE && fields->status == 0)
		return EPROTO;

	/* Succeeded: the section is complete. */
	return 0;
}

/*
 * Checks the fields of a request before it is sent.
 */
int
h2_fields_check_request(
	const struct hpack_field *fields,
	size_t count)
{
	size_t index;
	size_t octet;
	unsigned seen;
	unsigned bit;

	/* Refuses a missing list, and one too short to hold the four pseudo-header fields. */
	if (fields == NULL || count < 4U)
		return EINVAL;

	/* Every view must be there, whatever the field. */
	for (index = 0; index < count; index++) {
		if ((fields[index].name == NULL && fields[index].name_length > 0U) || (fields[index].value == NULL && fields[index].value_length > 0U))
			return EINVAL;
	}

	/* The first four are the four pseudo-header fields, each once, each with a value. */
	seen = 0;
	for (index = 0; index < 4U; index++) {
		if (fields_name_is(&fields[index], ":method"))
			bit = FIELDS_PSEUDO_METHOD;
		else if (fields_name_is(&fields[index], ":authority"))
			bit = FIELDS_PSEUDO_AUTHORITY;
		else if (fields_name_is(&fields[index], ":scheme"))
			bit = FIELDS_PSEUDO_SCHEME;
		else if (fields_name_is(&fields[index], ":path"))
			bit = FIELDS_PSEUDO_PATH;
		else
			return EINVAL;
		if ((seen & bit) != 0U)
			return EINVAL;
		if (fields[index].value_length == 0U)
			return EINVAL;
		seen |= bit;
	}
	if (seen != FIELDS_PSEUDO_ALL)
		return EINVAL;

	/* Every value of the four is well formed. */
	for (index = 0; index < 4U; index++) {
		if (!fields_value_valid(fields[index].value, fields[index].value_length))
			return EINVAL;
	}

	/* The other fields: a token without upper case, a well formed value, and none of the fields HTTP/2 does not carry. */
	for (index = 4U; index < count; index++) {
		/* The name: a token, so no colon (no pseudo-header field after the four), no upper case. */
		if (fields[index].name_length == 0U)
			return EINVAL;
		for (octet = 0; octet < fields[index].name_length; octet++) {
			if (!fields_is_token_octet(fields[index].name[octet]))
				return EINVAL;
		}

		/* The value. */
		if (!fields_value_valid(fields[index].value, fields[index].value_length))
			return EINVAL;

		/* The connection-specific fields, and host (:authority replaces it). */
		if (fields_is_connection_specific(&fields[index]) || fields_name_is(&fields[index], "host"))
			return EINVAL;

		/* A te field is only allowed with the value trailers. */
		if (fields_name_is(&fields[index], "te") && !fields_te_valid(&fields[index]))
			return EINVAL;
	}

	/* Succeeded: the request is well formed. */
	return 0;
}

/*
 * Reads a content-length value.
 */
int
h2_fields_content_length(
	const uint8_t *value,
	size_t length,
	uint64_t *out)
{
	uint64_t number;
	size_t index;

	/* One to 19 digits; an empty value, a list and a sign are no number. */
	if (out == NULL || value == NULL || length == 0U || length > FIELDS_LENGTH_DIGITS)
		return EPROTO;

	/* The digits, most significant first; 19 of them cannot overflow. */
	number = 0;
	for (index = 0; index < length; index++) {
		if (value[index] < '0' || value[index] > '9')
			return EPROTO;
		number = number * 10U + (uint64_t)(value[index] - '0');
	}

	/* A value above this implementation's limit is refused rather than used. */
	if (number > H2_CONTENT_LENGTH_MAX)
		return EPROTO;

	/* Succeeded: the length. */
	*out = number;
	return 0;
}

/*
 * Tells whether a field's name is exactly the given lower-case text.
 */
static int
fields_name_is(
	const struct hpack_field *field,
	const char *text)
{
	size_t length;

	/* The same length and the same octets. */
	length = strlen(text);
	if (field->name_length != length)
		return 0;
	if (length == 0U)
		return 1;
	return memcmp(field->name, text, length) == 0;
}

/*
 * Tells whether a field's name is well formed: not empty, no octet 0x00 to
 * 0x20, 0x7f to 0xff or upper case, and a colon only as the first octet.
 */
static int
fields_name_valid(
	const struct hpack_field *field)
{
	size_t index;
	uint8_t octet;

	/* An empty name is malformed. */
	if (field->name_length == 0U)
		return 0;

	/* Each octet. */
	for (index = 0; index < field->name_length; index++) {
		octet = field->name[index];
		if (octet <= 0x20U || octet >= 0x7fU)
			return 0;
		if (octet >= 'A' && octet <= 'Z')
			return 0;
		if (octet == ':' && index != 0U)
			return 0;
	}
	return 1;
}

/*
 * Tells whether a value is well formed: no NUL, CR or LF, and no SP or HTAB
 * at either end.
 */
static int
fields_value_valid(
	const uint8_t *value,
	size_t length)
{
	size_t index;

	/* An empty value is valid. */
	if (length == 0U)
		return 1;

	/* No NUL, CR or LF anywhere. */
	for (index = 0; index < length; index++) {
		if (value[index] == 0U || value[index] == '\r' || value[index] == '\n')
			return 0;
	}

	/* No SP or HTAB at the start or at the end. */
	if (value[0] == ' ' || value[0] == '\t')
		return 0;
	if (value[length - 1U] == ' ' || value[length - 1U] == '\t')
		return 0;
	return 1;
}

/*
 * Tells whether an octet is a lower-case token character (RFC 9110 5.6.2:
 * a tchar other than an upper-case letter).
 * Values referenced: RFC 9110 section 5.6.2 (tokens).
 */
static int
fields_is_token_octet(
	uint8_t octet)
{
	/* Digits and lower-case letters. */
	if (octet >= '0' && octet <= '9')
		return 1;
	if (octet >= 'a' && octet <= 'z')
		return 1;

	/* The punctuation a token holds. */
	switch (octet) {
	case '!':
	case '#':
	case '$':
	case '%':
	case '&':
	case '\'':
	case '*':
	case '+':
	case '-':
	case '.':
	case '^':
	case '_':
	case '`':
	case '|':
	case '~':
		return 1;
	default:
		return 0;
	}
}

/*
 * Tells whether a field is one that HTTP/2 does not carry because it
 * belongs to one HTTP/1.1 connection.
 */
static int
fields_is_connection_specific(
	const struct hpack_field *field)
{
	size_t index;

	/* Looks the name up in the table. */
	for (index = 0; fields_connection_specific[index] != NULL; index++) {
		if (fields_name_is(field, fields_connection_specific[index]))
			return 1;
	}
	return 0;
}

/*
 * Tells whether a te field's value is exactly "trailers".
 */
static int
fields_te_valid(
	const struct hpack_field *field)
{
	/* The only value HTTP/2 allows (RFC 9113 8.2.2). */
	if (field->value_length != 8U)
		return 0;
	return memcmp(field->value, "trailers", 8U) == 0;
}

/*
 * Checks a pseudo-header field of a response and records its :status.
 */
static int
fields_take_status(
	struct h2_fields *fields,
	const struct hpack_field *field)
{
	size_t index;
	int status;

	/* A trailer section has no pseudo-header field, and none comes after a regular field. */
	if (fields->kind == H2_FIELDS_TRAILERS || fields->regular_seen)
		return EPROTO;

	/* The only pseudo-header field of a response is :status, once. */
	if (!fields_name_is(field, ":status") || fields->status != 0)
		return EPROTO;

	/* Exactly three digits, the first of them 1 to 9. */
	if (field->value_length != FIELDS_STATUS_DIGITS)
		return EPROTO;
	status = 0;
	for (index = 0; index < FIELDS_STATUS_DIGITS; index++) {
		if (field->value[index] < '0' || field->value[index] > '9')
			return EPROTO;
		status = status * 10 + (int)(field->value[index] - '0');
	}
	if (status < 100)
		return EPROTO;

	/* Succeeded: the status is recorded. */
	fields->status = status;
	return 0;
}

/*
 * Reads a content-length field of a header section and checks it against
 * an earlier one.
 */
static int
fields_take_content_length(
	struct h2_fields *fields,
	const struct hpack_field *field)
{
	uint64_t length;
	int error;

	/* The value is one number. */
	error = h2_fields_content_length(field->value, field->value_length, &length);
	if (error != 0)
		return error;

	/* A repeated field must give the same number. */
	if (fields->content_length_seen && fields->content_length != length)
		return EPROTO;

	/* Succeeded: the length is recorded. */
	fields->content_length_seen = 1;
	fields->content_length = length;
	return 0;
}
