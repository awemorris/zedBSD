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

#include "net/h2-private.h"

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

/*
 * Takes the content of a DATA frame on an open stream.
 */
int
h2_stream_data(
	struct h2_session *session,
	struct h2_stream *stream,
	const struct h2_frame_header *header,
	const uint8_t *content,
	size_t content_size)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(header);
	UNUSED_PARAMETER(content);
	UNUSED_PARAMETER(content_size);

	/* Not implemented yet. */
	return 0;
}

/*
 * Takes the first fragment of a field block.
 */
int
h2_stream_headers(
	struct h2_session *session,
	struct h2_stream *stream,
	const struct h2_frame_header *header,
	const uint8_t *fragment,
	size_t fragment_size)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(header);
	UNUSED_PARAMETER(fragment);
	UNUSED_PARAMETER(fragment_size);

	/* Not implemented yet. */
	return 0;
}

/*
 * Takes a later fragment of the field block that is open.
 */
int
h2_stream_continuation(
	struct h2_session *session,
	struct h2_stream *stream,
	const struct h2_frame_header *header,
	const uint8_t *fragment,
	size_t fragment_size)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(header);
	UNUSED_PARAMETER(fragment);
	UNUSED_PARAMETER(fragment_size);

	/* Not implemented yet. */
	return 0;
}

/*
 * Ends an open stream the server reset.
 */
int
h2_stream_rst(
	struct h2_session *session,
	struct h2_stream *stream,
	uint32_t code)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(code);

	/* Not implemented yet. */
	return 0;
}

/*
 * Grows the send window of an open stream.
 */
int
h2_stream_window_update(
	struct h2_session *session,
	struct h2_stream *stream,
	uint32_t increment)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(increment);

	/* Not implemented yet. */
	return 0;
}

/*
 * Resets an open stream for an error the client found in it.
 */
int
h2_stream_error(
	struct h2_session *session,
	struct h2_stream *stream,
	uint32_t code)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(stream);
	UNUSED_PARAMETER(code);

	/* Not implemented yet. */
	return 0;
}

/*
 * Ends the open streams a GOAWAY left out.
 */
int
h2_stream_goaway(
	struct h2_session *session,
	uint32_t last_stream,
	uint32_t code)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(last_stream);
	UNUSED_PARAMETER(code);

	/* Not implemented yet. */
	return 0;
}

/*
 * Ends every open stream because the connection ended.
 */
void
h2_stream_fail_all(
	struct h2_session *session,
	int error,
	uint32_t code)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(error);
	UNUSED_PARAMETER(code);
}

/*
 * Changes the send window of every open stream by the server's new initial window size.
 */
int
h2_stream_settings_window(
	struct h2_session *session,
	int64_t delta)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(delta);

	/* Not implemented yet: no stream has a window to change. */
	return 0;
}

/*
 * Makes the next DATA frame.
 */
size_t
h2_stream_make_data(
	struct h2_session *session,
	uint8_t *frame)
{
	UNUSED_PARAMETER(session);
	UNUSED_PARAMETER(frame);

	/* Not implemented yet: no stream has content to send. */
	return 0U;
}

/*
 * Tells whether a DATA frame could be made now.
 */
int
h2_stream_data_ready(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: never. */
	return 0;
}

/*
 * Tells whether any open stream has content left to send.
 */
int
h2_stream_sending(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: none has. */
	return 0;
}

/*
 * Frees the records of the open streams.
 */
void
h2_stream_free_all(
	struct h2_session *session)
{
	UNUSED_PARAMETER(session);
}

/*
 * Counts the memory the streams hold.
 */
size_t
h2_stream_memory(
	const struct h2_session *session)
{
	UNUSED_PARAMETER(session);

	/* Not implemented yet: none. */
	return 0U;
}
