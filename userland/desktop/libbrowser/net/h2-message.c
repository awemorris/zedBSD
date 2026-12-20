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

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * Makes the fields of a request from its HTTP/1.1 text.
 */
int
h2_request_from_text(
	const struct wb_buffer *text,
	const char *scheme,
	struct h2_request *request)
{
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(scheme);
	UNUSED_PARAMETER(request);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(request);
	UNUSED_PARAMETER(urgency);
	UNUSED_PARAMETER(incremental);
	UNUSED_PARAMETER(flags);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Frees what a request holds.
 */
void
h2_request_release(
	struct h2_request *request)
{
	UNUSED_PARAMETER(request);
}

/*
 * Appends a response's status line.
 */
int
h2_response_status(
	struct wb_buffer *raw,
	int status)
{
	UNUSED_PARAMETER(raw);
	UNUSED_PARAMETER(status);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Appends the header line of one response field.
 */
int
h2_response_field(
	struct wb_buffer *raw,
	const struct hpack_field *field)
{
	UNUSED_PARAMETER(raw);
	UNUSED_PARAMETER(field);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Appends the empty line that ends a response's header lines.
 */
int
h2_response_end_headers(
	struct wb_buffer *raw)
{
	UNUSED_PARAMETER(raw);

	/* Not implemented yet. */
	return ENOSYS;
}
