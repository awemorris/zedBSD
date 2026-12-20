/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The streams' part of an HTTP/2 session (net/h2.h): submitting a
 * request, the field blocks, DATA, the streams' flow control, RST_STREAM
 * and the end of a stream.  The connection's part is h2.c.
 */

#include "net/h2.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * Opens a new stream for a request and queues its HEADERS.
 */
int
h2_session_submit(
	struct h2_session *session,
	const struct h2_submit *submit,
	void *stream,
	uint32_t *id)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(submit);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(id);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Cancels a stream the client no longer wants.
 */
void
h2_session_cancel(
	struct h2_session *session,
	uint32_t id)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(id);
}

/*
 * Returns receive credit for content the caller has taken.
 */
void
h2_session_consume(
	struct h2_session *session,
	uint32_t id,
	size_t bytes)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(id);
	UNUSED_PARAMETER(bytes);
}

/*
 * Reports the octets a stream has moved so far.
 */
uint64_t
h2_session_progress(
	const struct h2_session *session,
	uint32_t id)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(id);

	/* Not implemented yet: nothing moved. */
	return 0;
}
