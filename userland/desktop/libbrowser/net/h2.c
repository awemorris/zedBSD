/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The connection's part of an HTTP/2 session (net/h2.h): the limits, the
 * preface and SETTINGS, PING and GOAWAY, the connection's flow control,
 * the dispatch of the frames received and the output queue.  The
 * streams' part is h2-stream.c.
 */

#include "net/h2.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * Fills a session's limits with the defaults.
 */
void
h2_limits_default(
	struct h2_limits *limits)
{
	/* Not implemented yet: cleared limits. */
	memset(limits, 0, sizeof(*limits));
}

/*
 * Makes a session and queues the client's connection preface.
 */
int
h2_session_create(
	const struct h2_limits *limits,
	const struct h2_calls *calls,
	void *context,
	struct h2_session **session)
{
	UNUSED_PARAMETER(limits);
	UNUSED_PARAMETER(calls);
	UNUSED_PARAMETER(context);

	/* Not implemented yet: no session. */
	if (session != NULL)
		*session = NULL;
	return ENOSYS;
}

/*
 * Frees a session and all it holds.
 */
void
h2_session_destroy(
	struct h2_session *session)
{
	UNUSED_PARAMETER(session);
}

/*
 * Takes in octets from the server and processes the frames they complete.
 */
int
h2_session_receive(
	struct h2_session *session,
	const uint8_t *bytes,
	size_t size)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Copies octets to send out of the session.
 */
size_t
h2_session_take(
	struct h2_session *session,
	uint8_t *out,
	size_t room)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(room);

	/* Not implemented yet: nothing to send. */
	return 0;
}

/*
 * Queues a PING to learn whether the connection is alive.
 */
int
h2_session_ping(
	struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Starts the graceful end of the connection.
 */
void
h2_session_shutdown(
	struct h2_session *session,
	uint32_t code)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(code);
}

/*
 * Reports the session's state.
 */
int
h2_session_state(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: never usable. */
	return H2_SESSION_FAILED;
}

/*
 * Tells whether a new stream may be submitted now.
 */
int
h2_session_can_submit(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: never. */
	return 0;
}

/*
 * Tells whether the session has octets to send.
 */
int
h2_session_has_output(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: never. */
	return 0;
}

/*
 * Tells whether the server's connection preface has come.
 */
int
h2_session_heard_settings(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: never. */
	return 0;
}

/*
 * Tells whether the answer to the last PING has come.
 */
int
h2_session_ping_answered(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: never. */
	return 0;
}

/*
 * Reports the error code of the connection's failure or end.
 */
uint32_t
h2_session_error(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: no error known. */
	return H2_NO_ERROR;
}

/*
 * Counts the open streams.
 */
size_t
h2_session_streams(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: none. */
	return 0;
}

/*
 * Counts the memory the session holds.
 */
size_t
h2_session_memory(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: none. */
	return 0;
}
