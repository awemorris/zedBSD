/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The translation between the HTTP/1.1 form of a message and the fields
 * of HTTP/2 (net/h2-message.h).
 */

#include "net/h2-message.h"

#include "net/h2-fields.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The room the priority field of h2_request_priority needs in storage: "priority" and "u=N, i". */
#define MESSAGE_PRIORITY_ROOM	32U

/* The octets of the four pseudo-header fields' names: :method, :authority, :scheme and :path. */
#define MESSAGE_PSEUDO_NAMES	29U

/*
 * The shortest value of a cookie worth keeping in the table: RFC 7541
 * 7.1.3 warns that short values can be guessed, but gives no number.
 *
 * Value referenced: nghttp2, lib/nghttp2_hd.c (the length test of a cookie
 * in the deflater).
 */
#define MESSAGE_COOKIE_INDEX	20U

/* The parts of a request's text that the fields are made from. */
struct message_text {
	const uint8_t *data;
	size_t length;
	size_t lines_end;	/* the end of the last header line's CR LF: the empty line starts here */
	size_t body_start;	/* the first octet after the empty line */
};

static int message_locate(const struct wb_buffer *text, struct message_text *parts);
static int message_request_line(const struct message_text *parts, size_t *next, const uint8_t **method, size_t *method_length, const uint8_t **target, size_t *target_length);
static int message_header_line(const uint8_t *line, size_t length, struct h2_request *request, int *host_seen, const uint8_t **host, size_t *host_length, int *length_seen, uint64_t *content_length);
static int message_add_field(struct h2_request *request, const uint8_t *name, size_t name_length, const uint8_t *value, size_t value_length, unsigned indexing);
static unsigned message_indexing(const uint8_t *name, size_t name_length, size_t value_length);
static int message_name_is(const uint8_t *name, size_t length, const char *text);
static int message_is_token_octet(uint8_t octet);
static int message_scheme_valid(const char *scheme);
static uint8_t message_lower(uint8_t octet);

/*
 * Makes the fields of a request from its HTTP/1.1 text.
 */
int
h2_request_from_text(
	const struct wb_buffer *text,
	const char *scheme,
	struct h2_request *request)
{
	struct message_text parts;
	const uint8_t *method;
	const uint8_t *target;
	const uint8_t *host;
	const uint8_t *line_end;
	size_t method_length;
	size_t target_length;
	size_t host_length;
	size_t position;
	size_t line_length;
	size_t line_count;
	size_t scheme_length;
	size_t index;
	size_t header_count;
	uint64_t content_length;
	int host_seen;
	int length_seen;
	int error;

	/* Refuses a missing argument. */
	if (text == NULL || scheme == NULL || request == NULL)
		return EINVAL;
	memset(request, 0, sizeof(*request));
	wb_buffer_init(&request->storage);
	if (!message_scheme_valid(scheme))
		return EINVAL;

	/* Finds where the header lines end and the body starts; the text must be a whole request head. */
	error = message_locate(text, &parts);
	if (error != 0)
		return error;

	/* Counts the lines, to size the fields and the storage once (the views into storage must not move). */
	line_count = 0;
	for (index = 0; index < parts.lines_end; index++) {
		if (parts.data[index] == '\n')
			line_count++;
	}
	if (line_count + 2U > H2_REQUEST_FIELDS_MAX)
		return EINVAL;
	scheme_length = strlen(scheme);
	request->capacity = line_count + 3U;
	request->fields = calloc(request->capacity, sizeof(*request->fields));
	if (request->fields == NULL) {
		memset(request, 0, sizeof(*request));
		return ENOMEM;
	}

	/* Every octet copied comes from the head (once), plus the four pseudo names, the scheme, and the priority's room. */
	error = wb_buffer_reserve(&request->storage, parts.lines_end + MESSAGE_PSEUDO_NAMES + scheme_length + MESSAGE_PRIORITY_ROOM);
	if (error != 0) {
		h2_request_release(request);
		return error;
	}

	/* The request line: method, target, and the version HTTP/1.1. */
	method = NULL;
	method_length = 0;
	target = NULL;
	target_length = 0;
	error = message_request_line(&parts, &position, &method, &method_length, &target, &target_length);
	if (error != 0) {
		h2_request_release(request);
		return error;
	}

	/* The header lines, each ending in CR LF; the pseudo-header fields take the first four places afterwards. */
	request->count = 4U;
	host_seen = 0;
	host = NULL;
	host_length = 0;
	length_seen = 0;
	content_length = 0;
	while (position < parts.lines_end) {
		line_end = (const uint8_t *)wb_memmem(parts.data + position, parts.lines_end - position, "\r\n", 2U);
		line_length = (size_t)(line_end - (parts.data + position));
		error = message_header_line(parts.data + position, line_length, request, &host_seen, &host, &host_length, &length_seen, &content_length);
		if (error != 0) {
			h2_request_release(request);
			return error;
		}
		position += line_length + 2U;
	}

	/* A request names its host once (RFC 9113 8.3.1 turns it into :authority). */
	if (!host_seen || host_length == 0U) {
		h2_request_release(request);
		return EINVAL;
	}

	/* The body: exactly Content-Length octets, and octets only when the length is said. */
	request->body_size = parts.length - parts.body_start;
	if (length_seen) {
		if (content_length != (uint64_t)request->body_size) {
			h2_request_release(request);
			return EINVAL;
		}
		request->has_body = 1;
	} else if (request->body_size != 0U) {
		h2_request_release(request);
		return EINVAL;
	}
	if (request->body_size != 0U)
		request->body = parts.data + parts.body_start;

	/* The pseudo-header fields take the first four places, in the order the other browsers send. */
	header_count = request->count;
	request->count = 0;
	error = message_add_field(request, (const uint8_t *)":method", 7U, method, method_length, HPACK_INDEX);
	if (error == 0)
		error = message_add_field(request, (const uint8_t *)":authority", 10U, host, host_length, HPACK_INDEX);
	if (error == 0)
		error = message_add_field(request, (const uint8_t *)":scheme", 7U, (const uint8_t *)scheme, scheme_length, HPACK_INDEX);
	if (error == 0)
		error = message_add_field(request, (const uint8_t *)":path", 5U, target, target_length, HPACK_NO_INDEX);
	if (error != 0) {
		h2_request_release(request);
		return error;
	}
	request->count = header_count;

	/* Whether the method is HEAD (its response has no content whatever its length says). */
	request->head = (method_length == 4U && memcmp(method, "HEAD", 4U) == 0);

	/* Succeeded: the fields are made. */
	return 0;
}

/*
 * Adds a request's priority field and HEADERS priority.
 */
int
h2_request_priority(
	struct h2_request *request,
	unsigned urgency,
	int incremental,
	struct h2_priority_fields *flags)
{
	uint8_t value[H2_PRIORITY_VALUE_MAX];
	size_t length;
	unsigned weight;
	int error;

	/* Refuses a missing argument, an urgency out of range, and a request with no room for one more field. */
	if (request == NULL || flags == NULL || request->fields == NULL)
		return EINVAL;
	if (urgency > H2_URGENCY_MAX || (incremental != 0 && incremental != 1))
		return EINVAL;
	if (request->count >= H2_REQUEST_FIELDS_MAX || request->count >= request->capacity)
		return EINVAL;

	/* The value "u=N", with ", i" when incremental (RFC 9218 4.1, 4.2). */
	length = h2_priority_value(urgency, incremental, value);
	error = message_add_field(request, (const uint8_t *)"priority", 8U, value, length, HPACK_INDEX);
	if (error != 0)
		return error;

	/* The HEADERS frame's priority: exclusive, depending on stream 0, weight by urgency (Chrome's). */
	if (urgency == 0U)
		weight = 256U;
	else if (urgency == 1U)
		weight = 220U;
	else if (urgency == 2U)
		weight = 183U;
	else if (urgency == 3U)
		weight = 147U;
	else
		weight = 110U;
	flags->exclusive = 1;
	flags->dependency = 0;
	flags->wire_weight = (uint8_t)(weight - 1U);

	/* Succeeded: the request carries its priority. */
	return 0;
}

/*
 * Writes the value of a priority field.
 */
size_t
h2_priority_value(
	unsigned urgency,
	int incremental,
	uint8_t *value)
{
	/* "u=N" (RFC 9218 4.1). */
	value[0] = 'u';
	value[1] = '=';
	value[2] = (uint8_t)('0' + urgency);
	if (!incremental)
		return 3U;

	/* With ", i" (RFC 9218 4.2). */
	value[3] = ',';
	value[4] = ' ';
	value[5] = 'i';
	return 6U;
}

/*
 * Frees what a request holds.
 */
void
h2_request_release(
	struct h2_request *request)
{
	if (request == NULL)
		return;

	/* The array and the storage; the body is a view of the caller's text. */
	free(request->fields);
	wb_buffer_release(&request->storage);
	memset(request, 0, sizeof(*request));
}

/*
 * Appends a response's status line.
 */
int
h2_response_status(
	struct wb_buffer *raw,
	int status)
{
	static const char prefix[] = "HTTP/1.1 ";
	char line[16];
	int error;

	/* Refuses a missing buffer and a status that is not three digits. */
	if (raw == NULL || status < 100 || status > 999)
		return EINVAL;

	/* "HTTP/1.1 NNN" CR LF: no reason phrase, no space after the digits. */
	memcpy(line, prefix, 9U);
	line[9] = (char)('0' + status / 100);
	line[10] = (char)('0' + (status / 10) % 10);
	line[11] = (char)('0' + status % 10);
	line[12] = '\r';
	line[13] = '\n';
	error = wb_buffer_reserve(raw, 14U);
	if (error != 0)
		return error;
	return wb_buffer_append(raw, line, 14U);
}

/*
 * Appends the header line of one response field.
 */
int
h2_response_field(
	struct wb_buffer *raw,
	const struct hpack_field *field)
{
	int error;

	/* Refuses a missing argument, and views that are not there. */
	if (raw == NULL || field == NULL)
		return EINVAL;
	if ((field->name == NULL && field->name_length > 0U) || (field->value == NULL && field->value_length > 0U))
		return EINVAL;

	/* A pseudo-header field is the framing's, not a line (the status line is written apart). */
	if (field->name_length > 0U && field->name[0] == ':')
		return 0;

	/* Room for the whole line first, so that a failure leaves raw as it was. */
	if (field->name_length > (size_t)-1 / 4U || field->value_length > (size_t)-1 / 4U)
		return ENOMEM;
	error = wb_buffer_reserve(raw, field->name_length + field->value_length + 4U);
	if (error != 0)
		return error;

	/* "name: value" CR LF. */
	if (field->name_length > 0U)
		error = wb_buffer_append(raw, field->name, field->name_length);
	if (error == 0)
		error = wb_buffer_append(raw, ": ", 2U);
	if (error == 0 && field->value_length > 0U)
		error = wb_buffer_append(raw, field->value, field->value_length);
	if (error == 0)
		error = wb_buffer_append(raw, "\r\n", 2U);
	return error;
}

/*
 * Appends the empty line that ends a response's header lines.
 */
int
h2_response_end_headers(
	struct wb_buffer *raw)
{
	/* The empty line after the last header line. */
	if (raw == NULL)
		return EINVAL;
	return wb_buffer_append(raw, "\r\n", 2U);
}

/*
 * Finds where a request's header lines end and checks their octets: no NUL,
 * and every CR is followed by an LF and every LF is preceded by a CR (a bare
 * one would be read as the end of a line by one reader and not by another).
 */
static int
message_locate(
	const struct wb_buffer *text,
	struct message_text *parts)
{
	const uint8_t *end;
	size_t index;

	/* Refuses a text that is not there. */
	if (text->data == NULL || text->length == 0U)
		return EINVAL;
	parts->data = text->data;
	parts->length = text->length;

	/* The empty line that ends the head: the first CR LF CR LF. */
	end = (const uint8_t *)wb_memmem(text->data, text->length, "\r\n\r\n", 4U);
	if (end == NULL)
		return EINVAL;
	parts->lines_end = (size_t)(end - text->data) + 2U;
	parts->body_start = parts->lines_end + 2U;

	/* Each octet of the lines. */
	for (index = 0; index < parts->lines_end; index++) {
		if (text->data[index] == 0U)
			return EINVAL;
		if (text->data[index] == '\r' && text->data[index + 1U] != '\n')
			return EINVAL;
		if (text->data[index] == '\n' && (index == 0U || text->data[index - 1U] != '\r'))
			return EINVAL;
	}

	/* Succeeded: the head is whole. */
	return 0;
}

/*
 * Reads the request line: "METHOD target HTTP/1.1".  next receives where the
 * header lines start.
 */
static int
message_request_line(
	const struct message_text *parts,
	size_t *next,
	const uint8_t **method,
	size_t *method_length,
	const uint8_t **target,
	size_t *target_length)
{
	const uint8_t *line;
	const uint8_t *end;
	size_t length;
	size_t first;
	size_t last;
	size_t space;
	size_t index;

	/* The line: up to the first CR LF. */
	line = parts->data;
	end = (const uint8_t *)wb_memmem(line, parts->lines_end, "\r\n", 2U);
	length = (size_t)(end - line);
	*next = length + 2U;

	/* The spaces that split it: after the method, and before the version (which starts at last). */
	first = 0;
	while (first < length && line[first] != ' ')
		first++;
	last = length;
	while (last > 0U && line[last - 1U] != ' ')
		last--;
	if (first == 0U || first >= length || last == 0U)
		return EINVAL;

	/* The target lies between the two spaces and is not empty. */
	space = last - 1U;
	if (space < first + 2U)
		return EINVAL;

	/* The version is HTTP/1.1, the one text net_http_request_text_send writes. */
	if (length - last != 8U || memcmp(line + last, "HTTP/1.1", 8U) != 0)
		return EINVAL;

	/* The method is a token. */
	for (index = 0; index < first; index++) {
		if (!message_is_token_octet(line[index]))
			return EINVAL;
	}

	/* The target holds no space or control octet. */
	for (index = first + 1U; index < space; index++) {
		if (line[index] <= 0x20U || line[index] == 0x7fU)
			return EINVAL;
	}

	/* Succeeded: the method and the target, views into the text. */
	*method = line;
	*method_length = first;
	*target = line + first + 1U;
	*target_length = space - (first + 1U);
	return 0;
}

/*
 * Reads one header line (without its CR LF): checks it, and adds its field
 * unless HTTP/2 does not carry it.  Host goes to the :authority, and
 * Content-Length is read for the check against the body.
 */
static int
message_header_line(
	const uint8_t *line,
	size_t length,
	struct h2_request *request,
	int *host_seen,
	const uint8_t **host,
	size_t *host_length,
	int *length_seen,
	uint64_t *content_length)
{
	const uint8_t *name;
	const uint8_t *value;
	size_t name_length;
	size_t value_length;
	size_t index;
	int error;

	/* A line that starts with white space continues the one before (obsolete folding). */
	if (length == 0U || line[0] == ' ' || line[0] == '\t')
		return EINVAL;

	/* The name, up to the colon: a token (it is written lower case; message_name_is ignores the case). */
	name = line;
	name_length = 0;
	while (name_length < length && line[name_length] != ':')
		name_length++;
	if (name_length == 0U || name_length >= length)
		return EINVAL;
	for (index = 0; index < name_length; index++) {
		if (!message_is_token_octet(line[index]))
			return EINVAL;
	}

	/* The value, without the white space around it. */
	value = line + name_length + 1U;
	value_length = length - (name_length + 1U);
	while (value_length > 0U && (value[0] == ' ' || value[0] == '\t')) {
		value++;
		value_length--;
	}
	while (value_length > 0U && (value[value_length - 1U] == ' ' || value[value_length - 1U] == '\t'))
		value_length--;

	/* Host becomes :authority; it must be there once. */
	if (message_name_is(name, name_length, "host")) {
		if (*host_seen)
			return EINVAL;
		*host_seen = 1;
		*host = value;
		*host_length = value_length;
		return 0;
	}

	/* The fields of the connection are not carried (RFC 9113 8.2.2). */
	if (message_name_is(name, name_length, "connection") || message_name_is(name, name_length, "keep-alive")
	    || message_name_is(name, name_length, "proxy-connection") || message_name_is(name, name_length, "transfer-encoding")
	    || message_name_is(name, name_length, "upgrade"))
		return 0;

	/* TE is carried only as "trailers", in lower case. */
	if (message_name_is(name, name_length, "te")) {
		if (value_length != 8U)
			return 0;
		for (index = 0; index < 8U; index++) {
			if (message_lower(value[index]) != (uint8_t)"trailers"[index])
				return 0;
		}
		return message_add_field(request, name, name_length, (const uint8_t *)"trailers", 8U, HPACK_NO_INDEX);
	}

	/* Content-Length: one line, digits only; the caller checks it against the body. */
	if (message_name_is(name, name_length, "content-length")) {
		if (*length_seen)
			return EINVAL;
		error = h2_fields_content_length(value, value_length, content_length);
		if (error != 0)
			return EINVAL;
		*length_seen = 1;
	}

	/* The field, as its name and value. */
	return message_add_field(request, name, name_length, value, value_length, message_indexing(name, name_length, value_length));
}

/*
 * Copies a field's name and value into the request's storage and adds the
 * field after the others.  The storage was sized for every octet that can
 * be added, so the views already made stay where they are.
 */
static int
message_add_field(
	struct h2_request *request,
	const uint8_t *name,
	size_t name_length,
	const uint8_t *value,
	size_t value_length,
	unsigned indexing)
{
	struct hpack_field *field;
	size_t name_at;
	size_t value_at;
	size_t index;

	/* Room for the field. */
	if (request->count >= request->capacity || request->count >= H2_REQUEST_FIELDS_MAX)
		return EINVAL;

	/* The copies must fit in what was reserved, or the views already made would move. */
	if (name_length > request->storage.capacity || value_length > request->storage.capacity
	    || name_length + value_length > request->storage.capacity - request->storage.length - 1U)
		return ENOMEM;

	/* The name in lower case (RFC 9113 8.2), then the value. */
	name_at = request->storage.length;
	for (index = 0; index < name_length; index++)
		wb_buffer_append_byte(&request->storage, message_lower(name[index]));
	value_at = request->storage.length;
	if (value_length > 0U)
		wb_buffer_append(&request->storage, value, value_length);

	/* The field points at the copies. */
	field = &request->fields[request->count];
	field->name = request->storage.data + name_at;
	field->name_length = name_length;
	field->value = request->storage.data + value_at;
	field->value_length = value_length;
	field->indexing = indexing;
	request->count++;

	/* Succeeded: one more field. */
	return 0;
}

/*
 * The indexing of a header field (RFC 7541 6.2, 7.1): fixed values go into
 * the table, a short cookie and credentials are never indexed, and the rest
 * (a page's script can choose them) stay out of it.
 */
static unsigned
message_indexing(
	const uint8_t *name,
	size_t name_length,
	size_t value_length)
{
	static const char *const fixed[] = {
		"user-agent", "accept", "accept-language", "accept-encoding", "sec-ch-ua", "sec-ch-ua-mobile", "sec-ch-ua-platform", "priority"
	};
	size_t index;

	/* Values a page cannot choose, which repeat on every request. */
	for (index = 0; index < sizeof(fixed) / sizeof(fixed[0]); index++) {
		if (message_name_is(name, name_length, fixed[index]))
			return HPACK_INDEX;
	}

	/* A cookie: a short value is easy to guess, so it stays out of the table (RFC 7541 7.1.3). */
	if (message_name_is(name, name_length, "cookie")) {
		if (value_length >= MESSAGE_COOKIE_INDEX)
			return HPACK_INDEX;
		return HPACK_NEVER_INDEX;
	}

	/* Credentials are never indexed, not even by an intermediary. */
	if (message_name_is(name, name_length, "authorization") || message_name_is(name, name_length, "proxy-authorization"))
		return HPACK_NEVER_INDEX;

	/* The rest may carry what a page's script chose: kept out of the table. */
	return HPACK_NO_INDEX;
}

/*
 * Tells whether a name is, without regard to case, the given lower-case text.
 */
static int
message_name_is(
	const uint8_t *name,
	size_t length,
	const char *text)
{
	size_t index;

	/* The same length and the same octets. */
	if (strlen(text) != length)
		return 0;
	for (index = 0; index < length; index++) {
		if (message_lower(name[index]) != (uint8_t)text[index])
			return 0;
	}
	return 1;
}

/*
 * Tells whether an octet is a tchar, upper case included.
 * Values referenced: RFC 9110 section 5.6.2 (tokens).
 */
static int
message_is_token_octet(
	uint8_t octet)
{
	/* Letters and digits. */
	if ((octet >= 'a' && octet <= 'z') || (octet >= 'A' && octet <= 'Z') || (octet >= '0' && octet <= '9'))
		return 1;

	/* The punctuation tokens allow. */
	return octet != 0U && strchr("!#$%&'*+-.^_`|~", octet) != NULL;
}

/*
 * Tells whether a string is a scheme (RFC 3986 3.1): a letter, then
 * letters, digits, plus, minus and dot.
 */
static int
message_scheme_valid(
	const char *scheme)
{
	size_t index;
	uint8_t octet;

	/* Not empty, and starting with a letter. */
	octet = (uint8_t)scheme[0];
	if (!((octet >= 'a' && octet <= 'z') || (octet >= 'A' && octet <= 'Z')))
		return 0;

	/* The other octets. */
	for (index = 1; scheme[index] != '\0'; index++) {
		octet = (uint8_t)scheme[index];
		if ((octet >= 'a' && octet <= 'z') || (octet >= 'A' && octet <= 'Z') || (octet >= '0' && octet <= '9'))
			continue;
		if (octet == '+' || octet == '-' || octet == '.')
			continue;
		return 0;
	}
	return 1;
}

/*
 * The lower-case form of an ASCII octet.
 */
static uint8_t
message_lower(
	uint8_t octet)
{
	/* Only A to Z change. */
	if (octet >= 'A' && octet <= 'Z')
		return (uint8_t)(octet + ('a' - 'A'));
	return octet;
}
