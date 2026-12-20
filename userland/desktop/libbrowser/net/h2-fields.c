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
 * Starts the check of one field section of a response.
 */
void
h2_fields_start(
	struct h2_fields *fields,
	int kind)
{
	UNUSED_PARAMETER(kind);

	/* Not implemented yet: a cleared state. */
	memset(fields, 0, sizeof(*fields));
}

/*
 * Checks one field of a response's section.
 */
int
h2_fields_take(
	struct h2_fields *fields,
	const struct hpack_field *field)
{
	UNUSED_PARAMETER(fields);
	UNUSED_PARAMETER(field);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Checks the end of a response's section.
 */
int
h2_fields_finish(
	const struct h2_fields *fields)
{
	UNUSED_PARAMETER(fields);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Checks the fields of a request before it is sent.
 */
int
h2_fields_check_request(
	const struct hpack_field *fields,
	size_t count)
{
	UNUSED_PARAMETER(fields);
	UNUSED_PARAMETER(count);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(value);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
}
