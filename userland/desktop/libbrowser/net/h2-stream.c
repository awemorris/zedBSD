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
#include "net/h2-fields.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * The most interim (1xx) responses a stream takes.  Each costs the client
 * the decoding of a field block and the server next to nothing, and any
 * number of them may come (RFC 9113 8.1), so a stream that gets more is
 * reset.
 */
#define STREAM_INTERIM_MAX	8U

/*
 * The field block buffer is kept for the next block while it is no larger
 * than this; a larger one is freed once its block is decoded.
 */
#define STREAM_BLOCK_KEEP	(2U * H2_FRAME_SIZE_MIN)

/*
 * Why the sink of a field block stopped the decoding of its fields (the
 * block's own record, struct block_sink).  The sink returns ECANCELED each
 * time, which hpack.h hands back as the block's result; this tells which
 * of the three it was.  The sink never returns EPROTO or EOVERFLOW, which
 * hpack.h gives to the decoder's own errors.
 */
#define SINK_NONE	0
#define SINK_MALFORMED	1	/* a field or the section broke the rules of RFC 9113 8: a stream error PROTOCOL_ERROR */
#define SINK_TOO_MANY	2	/* more interim responses than STREAM_INTERIM_MAX: a stream error ENHANCE_YOUR_CALM */
#define SINK_CALL	3	/* a call of the session's caller returned nonzero: the stream is reset, silently */

/*
 * The record of the decoding of one field block, given to the sink of
 * hpack_decode_block as its context.  stream is the stream the block is
 * for, NULL when that stream is closed and the block is only decoded for
 * the table.  fields checks the section as its fields come; section is
 * H2_SECTION_TRAILERS when the stream's final response came already, 0
 * until the :status of a response's section says which section it is;
 * end_stream is the END_STREAM flag of the block's HEADERS; reason is one
 * of SINK_*; failed is what resetting the stream for a call's nonzero
 * answer returned (nonzero: the connection ended meanwhile).  A stream
 * the caller's call reset is forgotten at once, while the rest of its
 * block is decoded, so that nothing, not even a connection error found
 * further on, names it again.
 */
struct block_sink {
	struct h2_session *session;
	struct h2_stream *stream;
	struct h2_fields fields;
	int section;
	int end_stream;
	int reason;
	int failed;
};

static void stream_unlink(struct h2_session *session, struct h2_stream *stream);
static int stream_finish(struct h2_session *session, struct h2_stream *stream, const struct h2_end *end, int answer);
static int stream_complete(struct h2_session *session, struct h2_stream *stream);
static int stream_reset(struct h2_session *session, struct h2_stream *stream);
static int stream_queue_reset(struct h2_session *session, uint32_t id, uint32_t code, int answer);
static int stream_credit(struct h2_session *session, struct h2_stream *stream, size_t bytes, int answer);
static int stream_refuse(struct h2_session *session, struct h2_stream *stream, size_t content_size, uint32_t code);
static int stream_can_send(const struct h2_session *session, const struct h2_stream *stream);
static int stream_waiting(const struct h2_stream *stream);
static int stream_call_data(struct h2_session *session, struct h2_stream *stream, const uint8_t *bytes, size_t size, int end_stream);
static int stream_call_section_end(struct h2_session *session, struct h2_stream *stream, int section, int end_stream);
static void stream_call_closed(struct h2_session *session, void *context, const struct h2_end *end);
static int block_append(struct h2_session *session, const uint8_t *fragment, size_t fragment_size);
static int block_finish(struct h2_session *session, uint32_t id);
static int block_sink(void *context, const struct hpack_field *field);
static int block_section(struct h2_session *session, struct h2_stream *stream, const struct block_sink *sink);
static void block_release(struct h2_session *session);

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
	struct h2_stream *record;
	struct wb_buffer block;
	uint32_t identifier;
	int end_stream;
	int error;

	/* Refuses missing arguments, and a body that is not there. */
	if (session == NULL || submit == NULL || id == NULL)
		return EINVAL;
	if (submit->fields == NULL)
		return EINVAL;
	if (submit->has_body && submit->body == NULL && submit->body_size != 0U)
		return EINVAL;

	assert(session->in_callback == 0);

	/* Refuses a request that is not a well formed one (RFC 9113 8.2, 8.3.1). */
	error = h2_fields_check_request(submit->fields, submit->count);
	if (error != 0)
		return EINVAL;

	/* A session that is draining or failed, or has spent its identifiers, takes no new stream: the caller uses another connection. */
	if (session->state != H2_SESSION_OPEN)
		return EPIPE;
	if (session->next_id > H2_STREAM_MAX)
		return EPIPE;

	/* A full set of streams waits for one to end. */
	error = h2_session_can_submit(session);
	if (error == 0)
		return EAGAIN;

	/* Allocates the stream's record, all zero. */
	record = (struct h2_stream *)calloc(1U, sizeof(*record));
	if (record == NULL)
		return ENOMEM;

	/*
	 * Encodes the fields now: the encoder's table changes with the block,
	 * and the server's decoder replays the blocks in the order they are
	 * sent, which is the order they are encoded in.  The encoding stays
	 * pending until the frames are queued.
	 */
	wb_buffer_init(&block);
	error = hpack_encode_block(&session->encoder, submit->fields, submit->count, &block);
	if (error != 0) {
		wb_buffer_release(&block);
		free(record);
		return error;
	}

	/* Makes the HEADERS frame and the CONTINUATIONs the block needs, END_STREAM on the HEADERS when there is no body. */
	identifier = session->next_id;
	end_stream = 1;
	if (submit->has_body)
		end_stream = 0;
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_headers(&session->frame_scratch, identifier, end_stream, submit->priority, block.data, block.length,
	    H2_FRAME_SIZE_MIN);
	wb_buffer_release(&block);
	if (error != 0) {
		hpack_encoder_rollback(&session->encoder);
		free(record);
		return error;
	}

	/* Queues the frames, all or none; a block never queued leaves the encoder's table as it was. */
	error = h2_queue_frames(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0) {
		hpack_encoder_rollback(&session->encoder);
		free(record);
		return error;
	}

	/* The block is sure to be sent: the encoder's table keeps its changes. */
	hpack_encoder_commit(&session->encoder);

	/* Records the stream: its windows start from the settings in force. */
	record->id = identifier;
	record->context = stream;
	record->has_body = submit->has_body != 0;
	record->request_done = !record->has_body;
	record->head = submit->head != 0;
	record->send_window = (int64_t)session->peer_initial_window;
	record->recv_window = (int64_t)session->limits.stream_window;
	if (record->has_body && submit->body_size > 0U) {
		record->body = submit->body;
		record->body_size = submit->body_size;
	}

	/* Publishes the stream, newest first, and takes the identifier. */
	record->next = session->streams;
	session->streams = record;
	session->stream_count++;
	session->next_id += 2U;
	*id = identifier;

	/* Succeeded: the request is queued. */
	return 0;
}

/*
 * Cancels a stream the client no longer wants.
 */
void
h2_session_cancel(
	struct h2_session *session,
	uint32_t id)
{
	struct h2_stream *stream;
	int kind;

	/* A missing session has nothing to cancel. */
	if (session == NULL)
		return;

	assert(session->in_callback == 0);

	/* An identifier that is not an open stream is nothing to cancel. */
	if (id == 0U)
		return;
	kind = h2_session_classify(session, id, &stream);
	if (kind != H2_ID_OPEN)
		return;

	/*
	 * Queues the reset after the stream's HEADERS, which may still wait in
	 * the queue.  Without memory the stream is forgotten all the same and no
	 * reset is sent: what the server sends for it is discarded as for any
	 * closed stream.
	 */
	(void)stream_queue_reset(session, id, H2_CANCEL, 0);

	/* Forgets the stream, and returns the credit of the content it still owed; no call is made, and no failure can come of it. */
	(void)stream_finish(session, stream, NULL, 0);
}

/*
 * Changes an open stream's priority.
 */
int
h2_session_priority_update(
	struct h2_session *session,
	uint32_t id,
	const uint8_t *value,
	size_t length)
{
	struct h2_stream *stream;
	int kind;
	int error;

	assert(session->in_callback == 0);

	/* Only an open stream has a priority to change. */
	if (id == 0U)
		return 0;
	kind = h2_session_classify(session, id, &stream);
	if (kind != H2_ID_OPEN)
		return 0;

	/* Writes the frame. */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_priority_update(&session->frame_scratch, id, value, length);
	if (error != 0)
		return error;

	/* Queues it as the client's own, after the stream's HEADERS. */
	error = h2_queue_frames(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0)
		return error;

	/* Succeeded: the server learns the new priority. */
	return 0;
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
	struct h2_stream *stream;
	int kind;

	/* A missing session has nothing to credit. */
	if (session == NULL)
		return;

	assert(session->in_callback == 0);

	/* A stream that ended has had its credit returned by the session. */
	if (id == 0U)
		return;
	kind = h2_session_classify(session, id, &stream);
	if (kind != H2_ID_OPEN)
		return;

	/* Credit beyond the octets the stream owes is ignored. */
	if (bytes > stream->owed)
		bytes = stream->owed;
	if (bytes == 0U)
		return;
	stream->owed -= bytes;

	/*
	 * Gives the credit to the stream's window and the connection's; without
	 * memory for a WINDOW_UPDATE it stays owed and goes out with the next
	 * call that can queue it.
	 */
	(void)stream_credit(session, stream, bytes, 0);
	(void)h2_connection_credit(session, bytes, 0);
}

/*
 * Reports the octets a stream has moved so far.
 */
uint64_t
h2_session_progress(
	const struct h2_session *session,
	uint32_t id)
{
	struct h2_stream *stream;
	int kind;

	assert(session->in_callback == 0);

	/* An identifier that is not an open stream has moved nothing that counts. */
	if (id == 0U)
		return 0U;
	kind = h2_session_classify(session, id, &stream);
	if (kind != H2_ID_OPEN)
		return 0U;

	/* Reports the octets the stream moved. */
	return stream->progress;
}

/*
 * Reports the octets of a stream's request body that DATA frames were made of.
 */
size_t
h2_session_body_sent(
	const struct h2_session *session,
	uint32_t id)
{
	struct h2_stream *stream;
	int kind;

	assert(session->in_callback == 0);

	/* An identifier that is not an open stream has sent nothing that counts. */
	if (id == 0U)
		return 0U;
	kind = h2_session_classify(session, id, &stream);
	if (kind != H2_ID_OPEN)
		return 0U;

	/* The octets of the body the frames took. */
	return stream->body_sent;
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
	size_t padding;
	int end_stream;
	int result;
	int error;

	end_stream = (header->flags & H2_FLAG_END_STREAM) != 0U;

	/* The whole payload counts against the stream's window; beyond it the stream is in error (RFC 9113 6.9.1). */
	if ((int64_t)header->length > stream->recv_window) {
		error = stream_refuse(session, stream, content_size, H2_FLOW_CONTROL_ERROR);
		return error;
	}
	stream->recv_window -= (int64_t)header->length;
	stream->progress += (uint64_t)header->length;

	/* Content before the final response's header section has no response to belong to (RFC 9113 8.1). */
	if (!stream->final_seen) {
		error = stream_refuse(session, stream, content_size, H2_PROTOCOL_ERROR);
		return error;
	}

	/* A response to a HEAD, a 204 or a 304 has no content whatever it says (RFC 9110 6.4.1). */
	if (stream->no_content && content_size > 0U) {
		error = stream_refuse(session, stream, content_size, H2_PROTOCOL_ERROR);
		return error;
	}

	/*
	 * The content may not pass the content-length, and the whole must equal
	 * it when the response ends (RFC 9113 8.1.1).  received never exceeds
	 * length, so the subtraction cannot wrap.
	 */
	if (stream->length_seen && !stream->no_content) {
		if ((uint64_t)content_size > stream->length - stream->received) {
			error = stream_refuse(session, stream, content_size, H2_PROTOCOL_ERROR);
			return error;
		}
		if (end_stream && stream->received + (uint64_t)content_size != stream->length) {
			error = stream_refuse(session, stream, content_size, H2_PROTOCOL_ERROR);
			return error;
		}
	}

	/*
	 * Takes the content: its connection credit is owed until the caller
	 * consumes it or the stream ends.  An empty DATA with END_STREAM moves
	 * something too, it completes the response.
	 */
	stream->received += (uint64_t)content_size;
	stream->owed += content_size;
	if (content_size > 0U || end_stream)
		h2_session_moved(session);

	/* Gives the content to the caller; nonzero resets the stream (the octets given count as owed). */
	if (content_size > 0U || end_stream) {
		result = stream_call_data(session, stream, content, content_size, end_stream);
		if (result != 0) {
			error = stream_reset(session, stream);
			return error;
		}
	}

	/* The response ends with this frame. */
	if (end_stream) {
		error = stream_complete(session, stream);
		return error;
	}

	/* The padding is no content: the stream's window gets it back at once, as the connection's did. */
	padding = (size_t)header->length - content_size;
	if (padding > 0U) {
		error = stream_credit(session, stream, padding, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the frame is taken. */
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
	int error;

	UNUSED_PARAMETER(stream);

	/* A new block starts; it belongs to the session, so that it outlives its stream. */
	wb_buffer_clear(&session->block);
	session->block_end_stream = (header->flags & H2_FLAG_END_STREAM) != 0U;

	/* Adds the fragment. */
	error = block_append(session, fragment, fragment_size);
	if (error != 0)
		return error;

	/* A block that is whole is decoded now. */
	if ((header->flags & H2_FLAG_END_HEADERS) != 0U) {
		error = block_finish(session, header->stream);
		if (error != 0)
			return error;
	}

	/* Succeeded: the fragment is taken. */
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
	int error;

	UNUSED_PARAMETER(stream);

	/* Adds the fragment. */
	error = block_append(session, fragment, fragment_size);
	if (error != 0)
		return error;

	/* A block that is whole is decoded now. */
	if ((header->flags & H2_FLAG_END_HEADERS) != 0U) {
		error = block_finish(session, header->stream);
		if (error != 0)
			return error;
	}

	/* Succeeded: the fragment is taken. */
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
	struct h2_end end;
	int error;

	/* Says how the stream ended: no reset goes back, the server ended it (RFC 9113 5.4.2). */
	end.error = ECONNRESET;
	end.code = code;
	end.retry = 0;
	end.refused = 0;
	end.by_peer = 1;

	/* A stream the server refused was not processed, and may go again; one it wants over HTTP/1.1 says so. */
	if (code == H2_REFUSED_STREAM) {
		end.retry = 1;
		end.refused = 1;
	} else if (code == H2_HTTP_1_1_REQUIRED) {
		end.error = EPROTONOSUPPORT;
	}

	/* Ends the stream. */
	error = stream_finish(session, stream, &end, 1);
	if (error != 0)
		return error;

	/* Succeeded: the stream ended. */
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
	int error;

	/* A window above 2^31 - 1 is a stream error (RFC 9113 6.9.1). */
	if (stream->send_window + (int64_t)increment > (int64_t)H2_WINDOW_MAX) {
		error = h2_stream_error(session, stream, H2_FLOW_CONTROL_ERROR);
		return error;
	}
	stream->send_window += (int64_t)increment;

	/* More room moves something when the stream has content waiting. */
	if (stream_waiting(stream))
		h2_session_moved(session);

	/* Succeeded: the window grew. */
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
	struct h2_end end;
	int error;

	/* Tells the server with a RST_STREAM, as an answer to what it sent. */
	error = stream_queue_reset(session, stream->id, code, 1);
	if (error != 0)
		return error;

	/* Ends the stream: the client reset it. */
	end.error = EPROTO;
	end.code = code;
	end.retry = 0;
	end.refused = 0;
	end.by_peer = 0;
	error = stream_finish(session, stream, &end, 1);
	if (error != 0)
		return error;

	/* Succeeded: the stream ended. */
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
	struct h2_stream *stream;
	struct h2_stream *next;
	struct h2_end end;
	int error;

	/*
	 * Ends each stream above the last one: the server did not and will not
	 * process it.  The walk keeps the next stream before it ends one; a
	 * connection that failed meanwhile has freed them all, so it stops.
	 */
	end.error = ECONNRESET;
	end.code = code;
	end.retry = 1;
	end.refused = 0;
	end.by_peer = 1;
	stream = session->streams;
	while (stream != NULL) {
		next = stream->next;
		if (stream->id > last_stream) {
			error = stream_finish(session, stream, &end, 1);
			if (error != 0)
				return error;
		}
		stream = next;
	}

	/* Succeeded: the streams above the last one ended. */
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
	struct h2_stream *stream;
	struct h2_stream *next;
	struct h2_end end;
	void *context;

	/* Says how the streams ended: the connection failed, nothing is known of what the server did. */
	end.error = error;
	end.code = code;
	end.retry = 0;
	end.refused = 0;
	end.by_peer = 1;

	/* Takes the whole list at once, so that no call finds a stream half ended. */
	stream = session->streams;
	session->streams = NULL;
	session->stream_count = 0U;

	/* Ends each stream: its body is dropped with its record before the call. */
	while (stream != NULL) {
		next = stream->next;
		context = stream->context;
		free(stream);
		stream_call_closed(session, context, &end);
		stream = next;
	}
}

/*
 * Changes the send window of every open stream by the server's new initial window size.
 */
int
h2_stream_settings_window(
	struct h2_session *session,
	int64_t delta)
{
	struct h2_stream *stream;
	int error;

	/* Moves each stream's window, below 0 too; one taken above 2^31 - 1 ends the connection (RFC 9113 6.9.2). */
	for (stream = session->streams;
	     stream != NULL;
	     stream = stream->next) {
		stream->send_window += delta;
		if (stream->send_window > (int64_t)H2_WINDOW_MAX) {
			error = h2_connection_error(session, H2_FLOW_CONTROL_ERROR);
			return error;
		}
	}

	/* Succeeded: the windows moved. */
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
	struct h2_stream *stream;
	struct h2_stream *chosen;
	struct h2_stream *first;
	struct h2_frame_header header;
	size_t count;
	int last;

	/*
	 * Picks the stream after the one served last, in the order of the
	 * identifiers, going round to the lowest when none is higher: every
	 * stream with content to send gets a frame in turn.
	 */
	chosen = NULL;
	first = NULL;
	for (stream = session->streams;
	     stream != NULL;
	     stream = stream->next) {
		if (!stream_can_send(session, stream))
			continue;
		if (first == NULL || stream->id < first->id)
			first = stream;
		if (stream->id > session->data_last && (chosen == NULL || stream->id < chosen->id))
			chosen = stream;
	}
	if (chosen == NULL)
		chosen = first;

	/* No stream can send now. */
	if (chosen == NULL)
		return 0U;

	/* How much goes in the frame: at most what is left, the frame size and both windows (an empty frame needs no window). */
	count = chosen->body_size - chosen->body_sent;
	if (count > H2_FRAME_SIZE_MIN)
		count = H2_FRAME_SIZE_MIN;
	if (count > 0U && (int64_t)count > chosen->send_window)
		count = (size_t)chosen->send_window;
	if (count > 0U && (int64_t)count > session->send_window)
		count = (size_t)session->send_window;
	last = chosen->body_sent + count == chosen->body_size;

	/* Writes the frame in place: its header, then the content. */
	header.length = (uint32_t)count;
	header.type = (uint8_t)H2_DATA;
	header.flags = 0U;
	if (last)
		header.flags = (uint8_t)H2_FLAG_END_STREAM;
	header.stream = chosen->id;
	h2_frame_put_header(frame, &header);
	if (count > 0U)
		memcpy(frame + H2_FRAME_HEADER, chosen->body + chosen->body_sent, count);

	/* Takes the octets from both windows, and counts them as moved. */
	chosen->body_sent += count;
	chosen->send_window -= (int64_t)count;
	session->send_window -= (int64_t)count;
	chosen->progress += (uint64_t)count;
	session->data_last = chosen->id;

	/* The request is whole with its last frame: the body is no longer read. */
	if (last) {
		chosen->request_done = 1;
		chosen->body = NULL;
	}

	/* Reports the frame's size. */
	return H2_FRAME_HEADER + count;
}

/*
 * Tells whether a DATA frame could be made now.
 */
int
h2_stream_data_ready(
	const struct h2_session *session)
{
	const struct h2_stream *stream;

	/* Looks for a stream that can send. */
	for (stream = session->streams;
	     stream != NULL;
	     stream = stream->next) {
		if (stream_can_send(session, stream))
			return 1;
	}

	/* None can. */
	return 0;
}

/*
 * Tells whether any open stream has content left to send.
 */
int
h2_stream_sending(
	const struct h2_session *session)
{
	const struct h2_stream *stream;

	/* Looks for a stream that waits for window. */
	for (stream = session->streams;
	     stream != NULL;
	     stream = stream->next) {
		if (stream_waiting(stream))
			return 1;
	}

	/* None does. */
	return 0;
}

/*
 * Frees the records of the open streams.
 */
void
h2_stream_free_all(
	struct h2_session *session)
{
	struct h2_stream *stream;
	struct h2_stream *next;

	/* Frees each record, without a call. */
	stream = session->streams;
	while (stream != NULL) {
		next = stream->next;
		free(stream);
		stream = next;
	}
	session->streams = NULL;
	session->stream_count = 0U;

	/* Frees the field block being assembled. */
	wb_buffer_release(&session->block);
}

/*
 * Counts the memory the streams hold.
 */
size_t
h2_stream_memory(
	const struct h2_session *session)
{
	size_t total;

	/* The records of the open streams and the field block being assembled. */
	total = session->stream_count * sizeof(struct h2_stream);
	total += session->block.capacity;

	/* Reports the total. */
	return total;
}

/*
 * Takes a stream out of the session's list.
 */
static void
stream_unlink(
	struct h2_session *session,
	struct h2_stream *stream)
{
	struct h2_stream **link;

	/* Finds the link that points to the stream, and bypasses it. */
	link = &session->streams;
	while (*link != NULL) {
		if (*link == stream) {
			*link = stream->next;
			session->stream_count--;
			return;
		}
		link = &(*link)->next;
	}
}

/*
 * Ends a stream: its connection credit is returned, then the closed call is made unless end is NULL.
 */
static int
stream_finish(
	struct h2_session *session,
	struct h2_stream *stream,
	const struct h2_end *end,
	int answer)
{
	struct h2_end copy;
	void *context;
	size_t owed;
	int error;

	/* What the stream still owes the connection is returned now: nothing of it comes back later. */
	owed = stream->owed;
	stream->owed = 0U;

	/*
	 * A stream that ends without a call is forgotten first, so that a
	 * connection failing on the credit does not call it.
	 */
	if (end == NULL) {
		stream_unlink(session, stream);
		free(stream);
		if (owed > 0U) {
			error = h2_connection_credit(session, owed, answer);
			if (answer && error != 0)
				return error;
		}
		return 0;
	}

	/*
	 * The credit goes while the stream is still in the list: a connection
	 * that fails on it closes the stream with its own error, once.
	 */
	if (owed > 0U) {
		error = h2_connection_credit(session, owed, answer);
		if (answer && error != 0)
			return error;
	}

	/* Forgets the stream and drops its body before the caller hears of it. */
	copy = *end;
	context = stream->context;
	stream_unlink(session, stream);
	free(stream);
	stream_call_closed(session, context, &copy);

	/* Succeeded: the stream ended. */
	return 0;
}

/*
 * Ends a stream whose response is complete.
 */
static int
stream_complete(
	struct h2_session *session,
	struct h2_stream *stream)
{
	struct h2_end end;
	int error;

	/*
	 * The server may end its response before the request is all sent (RFC
	 * 9113 8.1): the rest is dropped and the server is told it may stop
	 * reading.
	 */
	if (stream->has_body && !stream->request_done) {
		error = stream_queue_reset(session, stream->id, H2_CANCEL, 0);

		/* Without memory the reset is given up: the response is complete, and the server stops sending the request's end on its own. */
		(void)error;
	}

	/* The response is complete whatever became of the request. */
	end.error = 0;
	end.code = H2_NO_ERROR;
	end.retry = 0;
	end.refused = 0;
	end.by_peer = 0;
	error = stream_finish(session, stream, &end, 1);
	if (error != 0)
		return error;

	/* Succeeded: the stream ended. */
	return 0;
}

/*
 * Resets a stream because a call of the caller returned nonzero: no call is made for it again.
 */
static int
stream_reset(
	struct h2_session *session,
	struct h2_stream *stream)
{
	uint32_t id;
	int error;

	/*
	 * Forgets the stream first, so that nothing that goes wrong after
	 * names it again; the octets it owed are credited to the connection.
	 */
	id = stream->id;
	error = stream_finish(session, stream, NULL, 1);
	if (error != 0)
		return error;

	/*
	 * Tells the server to stop sending, as the client's own frame like the
	 * RST_STREAM of a cancel: it is not counted as an answer, and without
	 * memory it is given up (what the server sends for the stream is
	 * discarded as on any closed stream).
	 */
	error = stream_queue_reset(session, id, H2_CANCEL, 0);
	(void)error;

	/* Succeeded: the stream is reset. */
	return 0;
}

/*
 * Queues a RST_STREAM, as an answer (counted, a failure ends the connection) or as the client's own.
 */
static int
stream_queue_reset(
	struct h2_session *session,
	uint32_t id,
	uint32_t code,
	int answer)
{
	int error;

	/* Writes the frame. */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_rst_stream(&session->frame_scratch, id, code);
	if (error != 0) {
		if (answer) {
			error = h2_connection_oom(session);
			return error;
		}
		return error;
	}

	/* Queues it. */
	if (answer)
		error = h2_queue_answer(session, session->frame_scratch.data, session->frame_scratch.length);
	else
		error = h2_queue_frames(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0)
		return error;

	/* Succeeded: the reset is queued. */
	return 0;
}

/*
 * Returns credit of a stream's receive window, announcing it once enough is owed.
 */
static int
stream_credit(
	struct h2_session *session,
	struct h2_stream *stream,
	size_t bytes,
	int answer)
{
	size_t threshold;
	int error;

	/* The credit is owed from now on. */
	stream->recv_owed += bytes;

	/* Little is owed: the announcement waits until more is (RFC 9113 6.9.1). */
	threshold = (size_t)session->limits.stream_window / 2U;
	if (stream->recv_owed <= threshold)
		return 0;

	/* Writes the WINDOW_UPDATE of the stream for all that is owed. */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_window_update(&session->frame_scratch, stream->id, (uint32_t)stream->recv_owed);
	if (error != 0) {
		if (answer) {
			error = h2_connection_oom(session);
			return error;
		}
		return error;
	}

	/* Queues it, as an answer or as the client's own. */
	if (answer)
		error = h2_queue_answer(session, session->frame_scratch.data, session->frame_scratch.length);
	else
		error = h2_queue_frames(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0)
		return error;

	/* The server may send what was announced. */
	stream->recv_window += (int64_t)stream->recv_owed;
	stream->recv_owed = 0U;

	/* Succeeded: the credit is announced. */
	return 0;
}

/*
 * Resets a stream for a DATA frame it cannot take: the content's connection credit comes back at once.
 */
static int
stream_refuse(
	struct h2_session *session,
	struct h2_stream *stream,
	size_t content_size,
	uint32_t code)
{
	int error;

	/* The frame's content is given to no call, so nothing will consume it. */
	if (content_size > 0U) {
		error = h2_connection_credit(session, content_size, 1);
		if (error != 0)
			return error;
	}

	/* Resets the stream. */
	error = h2_stream_error(session, stream, code);
	if (error != 0)
		return error;

	/* Succeeded: the stream is reset. */
	return 0;
}

/*
 * Tells whether a stream has DATA it can make now.
 */
static int
stream_can_send(
	const struct h2_session *session,
	const struct h2_stream *stream)
{
	/* A request without content, or whose last frame is made, has none. */
	if (!stream->has_body || stream->request_done)
		return 0;

	/* An empty frame that ends the request needs no window. */
	if (stream->body_size == stream->body_sent)
		return 1;

	/* Content needs room in both windows. */
	if (stream->send_window <= 0)
		return 0;
	if (session->send_window <= 0)
		return 0;

	/* Succeeded in finding room. */
	return 1;
}

/*
 * Tells whether a stream has content left to send, whatever the windows are.
 */
static int
stream_waiting(
	const struct h2_stream *stream)
{
	/* A request without content, or whose last frame is made, has none. */
	if (!stream->has_body || stream->request_done)
		return 0;

	/* Only content waits for a window. */
	if (stream->body_size == stream->body_sent)
		return 0;

	/* Content is left. */
	return 1;
}

/*
 * Gives content to the data call.
 */
static int
stream_call_data(
	struct h2_session *session,
	struct h2_stream *stream,
	const uint8_t *bytes,
	size_t size,
	int end_stream)
{
	int result;

	/* The call may not use the session. */
	h2_calls_enter(session);
	result = session->calls.data(session->context, stream->context, bytes, size, end_stream);
	h2_calls_leave(session);

	/* Reports what the call answered. */
	return result;
}

/*
 * Tells the caller a section is complete.
 */
static int
stream_call_section_end(
	struct h2_session *session,
	struct h2_stream *stream,
	int section,
	int end_stream)
{
	int result;

	/* The call may not use the session. */
	h2_calls_enter(session);
	result = session->calls.section_end(session->context, stream->context, section, end_stream);
	h2_calls_leave(session);

	/* Reports what the call answered. */
	return result;
}

/*
 * Tells the caller a stream ended.
 */
static void
stream_call_closed(
	struct h2_session *session,
	void *context,
	const struct h2_end *end)
{
	/* The call may not use the session. */
	h2_calls_enter(session);
	session->calls.closed(session->context, context, end);
	h2_calls_leave(session);
}

/*
 * Adds a fragment to the field block being assembled.
 */
static int
block_append(
	struct h2_session *session,
	const uint8_t *fragment,
	size_t fragment_size)
{
	size_t limit;
	int error;

	/* A block that grows past its limit is a flood of CONTINUATIONs or a block that cannot be meant (RFC 9113 10.5.1). */
	limit = session->limits.header_block;
	if (session->block.length > limit || fragment_size > limit - session->block.length) {
		block_release(session);
		error = h2_connection_error(session, H2_ENHANCE_YOUR_CALM);
		return error;
	}

	/* Appends the fragment. */
	if (fragment_size > 0U) {
		error = wb_buffer_append(&session->block, fragment, fragment_size);
		if (error != 0) {
			block_release(session);
			error = h2_connection_oom(session);
			return error;
		}
	}

	/* Succeeded: the fragment is part of the block. */
	return 0;
}

/*
 * Frees the field block buffer, or empties it when it is small enough to keep.
 */
static void
block_release(
	struct h2_session *session)
{
	/* A large buffer is freed, a small one kept for the next block. */
	if (session->block.capacity > STREAM_BLOCK_KEEP)
		wb_buffer_release(&session->block);
	else
		wb_buffer_clear(&session->block);
}

/*
 * Decodes the field block that is whole and acts on its section.
 */
static int
block_finish(
	struct h2_session *session,
	uint32_t id)
{
	struct block_sink sink;
	struct h2_stream *stream;
	struct wb_buffer scratch;
	struct h2_end end;
	int kind;
	int error;

	/* Finds the stream: a closed one (also one cancelled since the HEADERS) has its block decoded and thrown away. */
	kind = h2_session_classify(session, id, &stream);
	if (kind != H2_ID_OPEN)
		stream = NULL;

	/* Prepares the sink: a stream that has its final response takes only trailers. */
	sink.session = session;
	sink.stream = stream;
	sink.section = 0;
	sink.end_stream = session->block_end_stream;
	sink.reason = SINK_NONE;
	sink.failed = 0;
	h2_fields_start(&sink.fields, H2_FIELDS_RESPONSE);
	if (stream != NULL && stream->final_seen) {
		sink.section = H2_SECTION_TRAILERS;
		h2_fields_start(&sink.fields, H2_FIELDS_TRAILERS);
	}
	if (stream != NULL)
		stream->progress += (uint64_t)session->block.length;

	/* Decodes the block: the table is kept in step with the server's whatever becomes of the stream. */
	wb_buffer_init(&scratch);
	error = hpack_decode_block(&session->decoder, session->block.data, session->block.length, session->limits.header_list,
	    &scratch, block_sink, &sink);
	wb_buffer_release(&scratch);
	block_release(session);

	/* A call reset the stream meanwhile, and the connection ended doing it. */
	if (sink.failed != 0)
		return sink.failed;

	/*
	 * The decoder's errors end the connection, each with its code (RFC
	 * 9113 4.3, 10.5); what the sink stopped for, and a list that is too
	 * large, end the stream.
	 */
	if (error == EPROTO) {
		error = h2_connection_error(session, H2_COMPRESSION_ERROR);
		return error;
	}
	if (error == EOVERFLOW) {
		error = h2_connection_error(session, H2_ENHANCE_YOUR_CALM);
		return error;
	}
	if (error == ENOMEM) {
		error = h2_connection_oom(session);
		return error;
	}
	if (error != 0 && error != E2BIG && error != ECANCELED) {
		error = h2_connection_error(session, H2_INTERNAL_ERROR);
		return error;
	}

	/* A block for a closed stream is decoded and nothing more; so is one whose stream a call reset (it is gone already). */
	if (stream == NULL || sink.reason == SINK_CALL)
		return 0;

	/* A list above header_list: the stream is reset and its caller hears it was too large. */
	if (error == E2BIG) {
		error = stream_queue_reset(session, id, H2_CANCEL, 1);
		if (error != 0)
			return error;

		end.error = EMSGSIZE;
		end.code = H2_CANCEL;
		end.retry = 0;
		end.refused = 0;
		end.by_peer = 0;
		error = stream_finish(session, stream, &end, 1);
		if (error != 0)
			return error;
		return 0;
	}

	/* The sink stopped: a malformed section, too many interim responses, or a call that wants the stream reset. */
	if (error == ECANCELED) {
		if (sink.reason == SINK_TOO_MANY) {
			error = h2_stream_error(session, stream, H2_ENHANCE_YOUR_CALM);
			return error;
		}
		error = h2_stream_error(session, stream, H2_PROTOCOL_ERROR);
		return error;
	}

	/* The whole section is checked: a header section without its :status is malformed (RFC 9113 8.3.2). */
	error = h2_fields_finish(&sink.fields);
	if (error != 0) {
		error = h2_stream_error(session, stream, H2_PROTOCOL_ERROR);
		return error;
	}

	/* Trailers end the stream, even when they hold no field (RFC 9113 8.1). */
	if (sink.section == H2_SECTION_TRAILERS && !sink.end_stream) {
		error = h2_stream_error(session, stream, H2_PROTOCOL_ERROR);
		return error;
	}

	/* The section is whole and good: the block moved something. */
	h2_session_moved(session);
	error = block_section(session, stream, &sink);
	if (error != 0)
		return error;

	/* Succeeded: the block is taken. */
	return 0;
}

/*
 * Receives one decoded field of a block.
 */
static int
block_sink(
	void *context,
	const struct hpack_field *field)
{
	struct block_sink *sink;
	struct h2_session *session;
	struct h2_stream *stream;
	int status;
	int result;
	int error;

	sink = (struct block_sink *)context;
	session = sink->session;
	stream = sink->stream;

	/* The block of a closed stream is only decoded. */
	if (stream == NULL)
		return 0;

	/* Trailers end the stream or they are malformed (RFC 9113 8.1). */
	if (sink->section == H2_SECTION_TRAILERS && !sink->end_stream) {
		sink->reason = SINK_MALFORMED;
		return ECANCELED;
	}

	/* Checks the field against the rules of the section (RFC 9113 8.1.1, 8.2, 8.3). */
	error = h2_fields_take(&sink->fields, field);
	if (error != 0) {
		sink->reason = SINK_MALFORMED;
		return ECANCELED;
	}

	/* The first field of a response section is its :status, which says which section it is. */
	if (sink->section == 0) {
		if (field->name_length != 7U || memcmp(field->name, ":status", 7U) != 0) {
			sink->reason = SINK_MALFORMED;
			return ECANCELED;
		}

		/* 101 and the codes above 599 are not responses a client takes (RFC 9113 8.6, RFC 9110 15). */
		status = sink->fields.status;
		if (status == 101 || status > 599) {
			sink->reason = SINK_MALFORMED;
			return ECANCELED;
		}

		if (status < 200) {
			/* An interim response ends nothing, and costs a decoding each: not too many. */
			if (sink->end_stream) {
				sink->reason = SINK_MALFORMED;
				return ECANCELED;
			}
			if (stream->interim_count >= STREAM_INTERIM_MAX) {
				sink->reason = SINK_TOO_MANY;
				return ECANCELED;
			}
			stream->interim_count++;
			sink->section = H2_SECTION_INFORMATIONAL;
		} else {
			sink->section = H2_SECTION_FINAL;
		}
	}

	/* Gives the field to the caller; nonzero resets the stream. */
	h2_calls_enter(session);
	result = session->calls.field(session->context, stream->context, sink->section, field);
	h2_calls_leave(session);
	if (result != 0) {
		sink->reason = SINK_CALL;
		sink->stream = NULL;
		sink->failed = stream_reset(session, stream);
		return ECANCELED;
	}

	/* Succeeded: the field is given. */
	return 0;
}

/*
 * Acts on a header section that is whole and well formed: the response's state moves and the caller hears of it.
 */
static int
block_section(
	struct h2_session *session,
	struct h2_stream *stream,
	const struct block_sink *sink)
{
	int end_stream;
	int result;
	int error;

	end_stream = sink->end_stream;

	/* An interim response: the caller hears of it, and nothing else changes. */
	if (sink->section == H2_SECTION_INFORMATIONAL) {
		result = stream_call_section_end(session, stream, H2_SECTION_INFORMATIONAL, 0);
		if (result != 0) {
			error = stream_reset(session, stream);
			return error;
		}
		return 0;
	}

	if (sink->section == H2_SECTION_FINAL) {
		/* The final response: records what the content must be, and checks a response that ends with its HEADERS (RFC 9113 8.1.1). */
		stream->final_seen = 1;
		stream->no_content = stream->head || sink->fields.status == 204 || sink->fields.status == 304;
		if (sink->fields.content_length_seen) {
			stream->length_seen = 1;
			stream->length = sink->fields.content_length;
		}
		if (end_stream && stream->length_seen && !stream->no_content && stream->length != 0U) {
			error = h2_stream_error(session, stream, H2_PROTOCOL_ERROR);
			return error;
		}
	} else if (stream->length_seen && !stream->no_content && stream->received != stream->length) {
		/* Trailers: the content received must equal the content-length (RFC 9113 8.1.1). */
		error = h2_stream_error(session, stream, H2_PROTOCOL_ERROR);
		return error;
	}

	/* The caller hears the section is complete, and whether the response is. */
	result = stream_call_section_end(session, stream, sink->section, end_stream);
	if (result != 0) {
		error = stream_reset(session, stream);
		return error;
	}

	/* The response ends with its HEADERS. */
	if (end_stream) {
		error = stream_complete(session, stream);
		return error;
	}

	/* Succeeded: the section is taken. */
	return 0;
}
