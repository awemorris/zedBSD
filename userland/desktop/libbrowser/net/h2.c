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
 * streams' part is h2-stream.c; the record both share is h2-private.h.
 */

#include "net/h2-private.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * The most streams a limit of struct h2_limits may name (max_streams,
 * initial_streams): enough for any server's SETTINGS_MAX_CONCURRENT_STREAMS
 * a browser meets, and few enough that the records of the streams stay
 * small.
 */
#define SESSION_STREAMS_LIMIT	1000U

/*
 * The largest value a limit that goes on the wire or into a counter may
 * have: 2^31 - 1 for the window sizes, the output limit and the count of idle
 * frames, and 2^32 - 1 for the header list size, which SETTINGS carries as a
 * 32-bit value.
 * Values referenced: RFC 9113 sections 6.5.2 and 6.9.1 (the window sizes and
 * the setting values).
 */
#define SESSION_WINDOW_LIMIT	H2_WINDOW_MAX
#define SESSION_LIST_LIMIT	((uint64_t)0xffffffffU)

/*
 * The least output_limit: room for a few thousand acknowledgements, so that
 * an ordinary server's answers never reach it.
 */
#define SESSION_OUTPUT_LIMIT_MIN	65536U

/*
 * The number of settings of the client's SETTINGS frame: the table size,
 * ENABLE_PUSH, the initial window size and the header list size.
 */
#define SESSION_SETTINGS_COUNT	4U

static int session_limits_valid(const struct h2_limits *limits);
static void session_free(struct h2_session *session);
static int session_queue_preface(struct h2_session *session);
static int session_queue_push(struct h2_session *session, const uint8_t *bytes, size_t size, int counted, int by_frames);
static void session_queue_free(struct h2_chunk *chunk);
static void session_queue_cut_back(struct h2_session *session);
static int session_fail(struct h2_session *session, int error, uint32_t code);
static void session_store_u32(uint8_t *bytes, uint32_t value);
static int session_check_header(struct h2_session *session, const struct h2_frame_header *header);
static int session_dispatch(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_receive_data(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_receive_headers(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_receive_priority(struct h2_session *session, const struct h2_frame_header *header);
static int session_receive_rst_stream(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_receive_settings(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_apply_setting(struct h2_session *session, uint32_t id, uint32_t value);
static int session_receive_ping(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_receive_goaway(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_receive_window_update(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static int session_receive_continuation(struct h2_session *session, const struct h2_frame_header *header, const uint8_t *payload);
static size_t session_table_memory(const struct hpack_table *table);

/*
 * Fills a session's limits with the defaults.
 */
void
h2_limits_default(
	struct h2_limits *limits)
{
	/*
	 * The values are the ones the HTTP/2 clients of the widely used
	 * browsers send, so that this client does not stand out among them: a
	 * stream window of 6 MiB, a connection window of 15 MiB, a header table
	 * of 64 KiB and a header list of 256 KiB.  100 streams are the least RFC
	 * 9113 6.5.2 recommends a server to allow.  The window sizes reserve no
	 * memory.
	 * Values referenced: RFC 9113 section 6.5.2 (the recommendation of 100
	 * concurrent streams) and the SETTINGS other browsers' clients send.
	 */
	limits->max_streams = 100U;
	limits->initial_streams = 100U;
	limits->stream_window = 6291456U;
	limits->connection_window = 15728640U;
	limits->header_table = 65536U;
	limits->header_list = 262144U;
	limits->header_block = 262144U;
	limits->encoder_table = 4096U;
	limits->output_limit = 1048576U;
	limits->idle_frames = 1000U;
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
	struct h2_limits chosen;
	struct h2_session *created;
	int valid;
	int error;

	/* Refuses a missing result: nothing could hand the session back. */
	if (session == NULL)
		return EINVAL;

	/* The result is NULL until a session is made. */
	*session = NULL;

	/* Refuses calls that are missing, or a member the session would call through NULL. */
	if (calls == NULL)
		return EINVAL;
	if (calls->field == NULL || calls->section_end == NULL)
		return EINVAL;
	if (calls->data == NULL || calls->closed == NULL)
		return EINVAL;

	/* Takes the limits given, or the defaults. */
	if (limits == NULL)
		h2_limits_default(&chosen);
	else
		chosen = *limits;

	/* Refuses a limit outside its range. */
	valid = session_limits_valid(&chosen);
	if (!valid)
		return EINVAL;

	/* Allocates the session's record, all zero. */
	created = (struct h2_session *)calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;

	/* Records the limits, the calls and the starting state of the connection. */
	created->limits = chosen;
	created->calls = *calls;
	created->context = context;
	created->state = H2_SESSION_OPEN;
	created->recv_window = (int64_t)chosen.connection_window;
	created->send_window = (int64_t)H2_DEFAULT_WINDOW;
	created->peer_max_streams = (size_t)-1;
	created->peer_initial_window = H2_DEFAULT_WINDOW;
	created->peer_max_frame = H2_FRAME_SIZE_MIN;
	created->peer_header_list = 0U;
	created->settings_waiting = 1;
	created->next_id = 1U;
	created->ping_counter = 1U;
	wb_buffer_init(&created->frame_scratch);

	/* Allocates the buffer of the frame being read. */
	created->input = (uint8_t *)malloc(H2_FRAME_HEADER + H2_FRAME_SIZE_MIN);
	if (created->input == NULL) {
		session_free(created);
		return ENOMEM;
	}

	/* Allocates the buffer of the DATA frame being made, so that making one never fails for memory. */
	created->data_frame = (uint8_t *)malloc(H2_FRAME_HEADER + H2_FRAME_SIZE_MIN);
	if (created->data_frame == NULL) {
		session_free(created);
		return ENOMEM;
	}

	/* Starts the decoder of the server's field blocks, whose table the client's SETTINGS sizes. */
	error = hpack_decoder_init(&created->decoder, chosen.header_table);
	if (error != 0) {
		session_free(created);
		return error;
	}

	/* Starts the encoder of the client's field blocks. */
	error = hpack_encoder_init(&created->encoder, chosen.encoder_table);
	if (error != 0) {
		session_free(created);
		return error;
	}

	/* Queues the preface, the client's SETTINGS and the connection's WINDOW_UPDATE. */
	error = session_queue_preface(created);
	if (error != 0) {
		session_free(created);
		return error;
	}

	/* Succeeded: the caller owns the session. */
	*session = created;
	return 0;
}

/*
 * Frees a session and all it holds.
 */
void
h2_session_destroy(
	struct h2_session *session)
{
	/* A missing session is nothing to free. */
	if (session == NULL)
		return;

	assert(session->in_callback == 0);

	/* Frees what the session holds and the record. */
	session_free(session);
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
	struct h2_frame_header header;
	size_t offset;
	size_t room;
	size_t count;
	int error;

	/* Refuses a missing session, and octets that are not there. */
	if (session == NULL)
		return EINVAL;
	if (bytes == NULL && size != 0U)
		return EINVAL;

	assert(session->in_callback == 0);

	/* A failed connection takes nothing more. */
	if (session->state == H2_SESSION_FAILED)
		return EPROTO;

	/*
	 * Announces credit that an earlier lack of memory left owed, now that
	 * memory may be there; when it is still short the credit stays owed and
	 * the connection goes on.
	 */
	(void)h2_connection_credit(session, 0U, 0);

	/* Reads the octets frame by frame, in place when a frame lies whole in them. */
	offset = 0U;
	while (offset < size) {
		if (session->input_used == 0U && size - offset >= H2_FRAME_HEADER) {
			h2_frame_read_header(bytes + offset, &header);
			if (size - offset - H2_FRAME_HEADER >= (size_t)header.length) {
				/* A whole frame: checks its header, then handles it where it lies. */
				error = session_check_header(session, &header);
				if (error != 0)
					return error;

				error = session_dispatch(session, &header, bytes + offset + H2_FRAME_HEADER);
				if (error != 0)
					return error;

				/* A handler that ended the connection without saying so ends the call all the same. */
				if (session->state == H2_SESSION_FAILED)
					return EPROTO;

				offset += H2_FRAME_HEADER + (size_t)header.length;
				continue;
			}
		}

		/* Completes the header of a frame that is cut, and checks it before the payload is waited for. */
		if (session->input_used < H2_FRAME_HEADER) {
			room = H2_FRAME_HEADER - session->input_used;
			count = size - offset;
			if (count > room)
				count = room;

			memcpy(session->input + session->input_used, bytes + offset, count);
			session->input_used += count;
			offset += count;

			/* The header is not whole yet: waits for the next call. */
			if (session->input_used < H2_FRAME_HEADER)
				break;

			h2_frame_read_header(session->input, &session->input_header);
			error = session_check_header(session, &session->input_header);
			if (error != 0)
				return error;
		}

		/* Completes the payload of the frame that is cut. */
		room = H2_FRAME_HEADER + (size_t)session->input_header.length - session->input_used;
		count = size - offset;
		if (count > room)
			count = room;

		if (count > 0U) {
			memcpy(session->input + session->input_used, bytes + offset, count);
			session->input_used += count;
			offset += count;
		}

		/* Handles the frame once it is whole. */
		if (session->input_used == H2_FRAME_HEADER + (size_t)session->input_header.length) {
			session->input_used = 0U;
			error = session_dispatch(session, &session->input_header, session->input + H2_FRAME_HEADER);
			if (error != 0)
				return error;

			/* A handler that ended the connection without saying so ends the call all the same. */
			if (session->state == H2_SESSION_FAILED)
				return EPROTO;
		}
	}

	/* Succeeded: every octet is taken in. */
	return 0;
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
	struct h2_chunk *chunk;
	size_t given;
	size_t count;
	size_t made;

	/* Nothing is given to a missing session or into no room. */
	if (session == NULL)
		return 0U;
	if (room == 0U)
		return 0U;

	assert(session->in_callback == 0);

	/*
	 * Gives out one frame at a time, in the order of the queue: the DATA
	 * frame begun first, then the queue, then (for a failed session) the
	 * GOAWAY, and a new DATA frame only when the queue is empty.
	 */
	given = 0U;
	while (given < room) {
		if (session->data_taken < session->data_size) {
			/* Goes on with the DATA frame that was begun. */
			count = session->data_size - session->data_taken;
			if (count > room - given)
				count = room - given;

			memcpy(out + given, session->data_frame + session->data_taken, count);
			session->data_taken += count;
			given += count;
			continue;
		}

		chunk = session->queue_head;
		if (chunk != NULL) {
			/* Gives out the octets of the first queued frame. */
			count = chunk->size - chunk->taken;
			if (count > room - given)
				count = room - given;

			memcpy(out + given, chunk->bytes + chunk->taken, count);
			chunk->taken += count;
			given += count;

			/* A counted chunk leaves the count of answers as its octets leave the queue. */
			if (chunk->counted)
				session->answers -= count;

			/* A frame given out whole leaves the queue. */
			if (chunk->taken == chunk->size) {
				session->queue_head = chunk->next;
				if (session->queue_head == NULL)
					session->queue_tail = NULL;
				chunk->next = NULL;
				session_queue_free(chunk);
			}
			continue;
		}

		if (session->state == H2_SESSION_FAILED) {
			/* A failed session gives its GOAWAY once, and then nothing. */
			if (!session->goaway_pending)
				break;

			count = H2_GOAWAY_FRAME_SIZE - session->goaway_taken;
			if (count > room - given)
				count = room - given;

			memcpy(out + given, session->goaway_frame + session->goaway_taken, count);
			session->goaway_taken += count;
			given += count;
			if (session->goaway_taken == H2_GOAWAY_FRAME_SIZE)
				session->goaway_pending = 0;
			continue;
		}

		/* The queue is empty: makes the next DATA frame, if a stream can send one. */
		made = h2_stream_make_data(session, session->data_frame);
		if (made == 0U)
			break;

		session->data_size = made;
		session->data_taken = 0U;
	}

	/* Reports the octets given out. */
	return given;
}

/*
 * Queues a PING to learn whether the connection is alive.
 */
int
h2_session_ping(
	struct h2_session *session)
{
	uint8_t value[H2_PING_SIZE];
	uint64_t counter;
	size_t index;
	int error;

	/* Refuses a missing session. */
	if (session == NULL)
		return EINVAL;

	assert(session->in_callback == 0);

	/* A failed session sends nothing. */
	if (session->state == H2_SESSION_FAILED)
		return EPIPE;

	/* A PING still waiting for its answer is the one that tells; no second one. */
	if (session->ping_state == 1)
		return 0;

	/* Chooses the 8 octets: the count of the PINGs sent, most significant octet first. */
	counter = session->ping_counter;
	for (index = 0U;
	     index < H2_PING_SIZE;
	     index++)
		value[H2_PING_SIZE - 1U - index] = (uint8_t)((counter >> (8U * index)) & 0xffU);

	/* Writes the frame. */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_ping(&session->frame_scratch, 0, value);
	if (error != 0)
		return error;

	/* Queues the frame as the client's own. */
	error = h2_queue_frames(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0)
		return error;

	/* Remembers the octets the answer must carry, and that it is waited for. */
	memcpy(session->ping_value, value, H2_PING_SIZE);
	session->ping_counter++;
	session->ping_state = 1;

	/* Succeeded: the PING is queued. */
	return 0;
}

/*
 * Starts the graceful end of the connection.
 */
void
h2_session_shutdown(
	struct h2_session *session,
	uint32_t code)
{
	int error;

	/* A missing session has nothing to end. */
	if (session == NULL)
		return;

	assert(session->in_callback == 0);

	/* A failed session has said its GOAWAY already. */
	if (session->state == H2_SESSION_FAILED)
		return;

	/* No new stream is opened from now on; the open ones go on. */
	session->state = H2_SESSION_DRAINING;

	/* One GOAWAY of the client is enough. */
	if (session->goaway_sent)
		return;

	/* Writes the frame: the client has no stream of the server's to name, so the last stream is 0. */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_goaway(&session->frame_scratch, 0U, code);
	if (error != 0)
		return;

	/* Queues the frame as the client's own; without memory the session is draining all the same. */
	error = h2_queue_frames(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0)
		return;

	/* The GOAWAY is queued. */
	session->goaway_sent = 1;
}

/*
 * Reports the session's state.
 */
int
h2_session_state(
	const struct h2_session *session)
{
	assert(session->in_callback == 0);

	/* Reports the state. */
	return session->state;
}

/*
 * Tells whether a new stream may be submitted now.
 */
int
h2_session_can_submit(
	const struct h2_session *session)
{
	size_t limit;

	assert(session->in_callback == 0);

	/* Only an open connection takes a new stream. */
	if (session->state != H2_SESSION_OPEN)
		return 0;

	/* No identifier is left once they are spent. */
	if (session->next_id > H2_STREAM_MAX)
		return 0;

	/*
	 * The limit of open streams: the client's own, the server's once it said
	 * one, and before the server's first SETTINGS the number a server is
	 * recommended to allow.
	 */
	limit = session->limits.max_streams;
	if (session->peer_max_streams < limit)
		limit = session->peer_max_streams;
	if (!session->heard_settings && session->limits.initial_streams < limit)
		limit = session->limits.initial_streams;

	/* A full set of streams waits for one to end. */
	if (session->stream_count >= limit)
		return 0;

	/* Succeeded: a stream may be opened. */
	return 1;
}

/*
 * Tells whether the session has octets to send.
 */
int
h2_session_has_output(
	const struct h2_session *session)
{
	int ready;

	assert(session->in_callback == 0);

	/* A DATA frame begun, or a frame queued, is output. */
	if (session->data_taken < session->data_size)
		return 1;
	if (session->queue_head != NULL)
		return 1;

	/* A failed session has its GOAWAY, and then nothing. */
	if (session->state == H2_SESSION_FAILED) {
		if (session->goaway_pending)
			return 1;
		return 0;
	}

	/* Content a stream can send now would be made into a DATA frame. */
	ready = h2_stream_data_ready(session);
	if (ready)
		return 1;

	/* Nothing to send. */
	return 0;
}

/*
 * Tells whether the server's connection preface has come.
 */
int
h2_session_heard_settings(
	const struct h2_session *session)
{
	assert(session->in_callback == 0);

	/* Reports whether the server's first SETTINGS came. */
	return session->heard_settings;
}

/*
 * Tells whether the answer to the last PING has come.
 */
int
h2_session_ping_answered(
	const struct h2_session *session)
{
	assert(session->in_callback == 0);

	/* 2 is the state of a PING whose answer came. */
	if (session->ping_state == 2)
		return 1;

	/* No answer yet, or no PING. */
	return 0;
}

/*
 * Reports the error code of the connection's failure or end.
 */
uint32_t
h2_session_error(
	const struct h2_session *session)
{
	assert(session->in_callback == 0);

	/* The GOAWAY the client sent for a connection error comes first. */
	if (session->state == H2_SESSION_FAILED)
		return session->error_code;

	/* Else the GOAWAY the server sent. */
	if (session->goaway_received)
		return session->goaway_code;

	/* Else the connection has no error. */
	return H2_NO_ERROR;
}

/*
 * Counts the open streams.
 */
size_t
h2_session_streams(
	const struct h2_session *session)
{
	assert(session->in_callback == 0);

	/* The streams submitted and not yet ended. */
	return session->stream_count;
}

/*
 * Counts the memory the session holds.
 */
size_t
h2_session_memory(
	const struct h2_session *session)
{
	const struct h2_chunk *chunk;
	size_t total;

	assert(session->in_callback == 0);

	/* The record and the two frame buffers. */
	total = sizeof(*session);
	total += H2_FRAME_HEADER + H2_FRAME_SIZE_MIN;
	total += H2_FRAME_HEADER + H2_FRAME_SIZE_MIN;
	total += session->frame_scratch.capacity;

	/* The queued frames. */
	for (chunk = session->queue_head;
	     chunk != NULL;
	     chunk = chunk->next)
		total += sizeof(*chunk) + chunk->size;

	/* The tables of the decoder and the encoder (the encoder keeps room for the entries a block evicts too). */
	total += session_table_memory(&session->decoder.table);
	total += session_table_memory(&session->encoder.table);
	total += session->encoder.table.capacity * H2_RING_SLOT_ESTIMATE;

	/* The streams. */
	total += h2_stream_memory(session);

	/* Reports the total. */
	return total;
}

/*
 * Ends the connection with a connection error.
 */
int
h2_connection_error(
	struct h2_session *session,
	uint32_t code)
{
	int error;

	/* Ends the connection and closes the streams. */
	error = session_fail(session, EPROTO, code);

	/* Reports the connection error, for the caller to pass up. */
	return error;
}

/*
 * Ends the connection because memory ran out.
 */
int
h2_connection_oom(
	struct h2_session *session)
{
	int error;

	/* Ends the connection and closes the streams. */
	error = session_fail(session, ENOMEM, H2_INTERNAL_ERROR);

	/* Reports the lack of memory, for the caller to pass up. */
	return error;
}

/*
 * Queues frames the client sends on its own account.
 */
int
h2_queue_frames(
	struct h2_session *session,
	const uint8_t *frames,
	size_t size)
{
	int error;

	/* A failed session sends its GOAWAY and nothing queued after the failure. */
	if (session->state == H2_SESSION_FAILED)
		return 0;

	/* Queues the frames in chunks, one per frame, all or none. */
	error = session_queue_push(session, frames, size, 0, 1);
	if (error != 0)
		return error;

	/* Succeeded: the frames are queued. */
	return 0;
}

/*
 * Queues frames that answer the server, counted against the output limit.
 */
int
h2_queue_answer(
	struct h2_session *session,
	const uint8_t *frames,
	size_t size)
{
	size_t limit;
	int error;

	/* A failed connection has no answer to give. */
	if (session->state == H2_SESSION_FAILED)
		return EPROTO;

	/* Ends the connection when the answers waiting and these would pass the limit: the server is not reading. */
	limit = session->limits.output_limit;
	if (size > limit || session->answers > limit - size) {
		error = h2_connection_error(session, H2_ENHANCE_YOUR_CALM);
		return error;
	}

	/* Queues the frames in chunks, one per frame, all or none. */
	error = session_queue_push(session, frames, size, 1, 1);
	if (error != 0) {
		/* No memory for an answer ends the connection. */
		error = h2_connection_oom(session);
		return error;
	}

	/* Succeeded: the answers are queued. */
	return 0;
}

/*
 * Returns credit of the connection's receive window, announcing it once
 * enough is owed.
 */
int
h2_connection_credit(
	struct h2_session *session,
	size_t bytes,
	int answer)
{
	size_t threshold;
	int error;

	/* The credit is owed from now on. */
	session->recv_owed += bytes;
	assert(session->recv_owed <= (size_t)H2_WINDOW_MAX);

	/* Little is owed: the announcement waits until more is (RFC 9113 6.9.1 asks for no tiny increments). */
	threshold = (size_t)session->limits.connection_window / 2U;
	if (session->recv_owed <= threshold)
		return 0;

	/* Nothing is announced on a failed connection. */
	if (session->state == H2_SESSION_FAILED)
		return 0;

	/* Writes the WINDOW_UPDATE of stream 0 for all that is owed. */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_window_update(&session->frame_scratch, 0U, (uint32_t)session->recv_owed);
	if (error != 0) {
		/* Without memory for the frame an answer ends the connection and a consume leaves the credit owed. */
		if (answer) {
			error = h2_connection_oom(session);
			return error;
		}
		return ENOMEM;
	}

	/* Queues it, as an answer or as the client's own. */
	if (answer)
		error = h2_queue_answer(session, session->frame_scratch.data, session->frame_scratch.length);
	else
		error = h2_queue_frames(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0)
		return error;

	/* The server may send what was announced. */
	session->recv_window += (int64_t)session->recv_owed;
	session->recv_owed = 0U;

	/* Succeeded: the credit is announced. */
	return 0;
}

/*
 * Notes that the frame being handled moved something.
 */
void
h2_session_moved(
	struct h2_session *session)
{
	/* The frames in a row that move nothing are counted from here again. */
	session->moved = 1;
}

/*
 * Tells whether an identifier is idle, open or closed.
 */
int
h2_session_classify(
	const struct h2_session *session,
	uint32_t id,
	struct h2_stream **stream)
{
	struct h2_stream *found;
	uint32_t highest;

	*stream = NULL;

	/* An even identifier is the server's, and the server opens none: idle for good. */
	if ((id & 1U) == 0U)
		return H2_ID_IDLE;

	/* The highest identifier the client opened is the one before the next it will use. */
	highest = 0U;
	if (session->next_id >= 3U)
		highest = session->next_id - 2U;

	/* An odd identifier above it is not opened yet. */
	if (id > highest)
		return H2_ID_IDLE;

	/* Looks for the identifier among the open streams. */
	for (found = session->streams;
	     found != NULL;
	     found = found->next) {
		if (found->id == id) {
			*stream = found;
			return H2_ID_OPEN;
		}
	}

	/* Opened and no longer there: closed. */
	return H2_ID_CLOSED;
}

/*
 * Notes the start of a call of struct h2_calls.
 */
void
h2_calls_enter(
	struct h2_session *session)
{
	/* A public function asserts that none is under way. */
	session->in_callback++;
}

/*
 * Notes the end of a call of struct h2_calls.
 */
void
h2_calls_leave(
	struct h2_session *session)
{
	assert(session->in_callback > 0);

	/* The call is over. */
	session->in_callback--;
}

/*
 * Tells whether every limit is inside its range.
 */
static int
session_limits_valid(
	const struct h2_limits *limits)
{
	int valid;

	/*
	 * Each limit has the range h2.h gives; the first one outside refuses
	 * the whole set.
	 */
	valid = 1;
	if (limits->max_streams < 1U || limits->max_streams > SESSION_STREAMS_LIMIT) {
		valid = 0;
	} else if (limits->initial_streams < 1U || limits->initial_streams > SESSION_STREAMS_LIMIT) {
		valid = 0;
	} else if (limits->stream_window < H2_DEFAULT_WINDOW || limits->stream_window > SESSION_WINDOW_LIMIT) {
		valid = 0;
	} else if (limits->connection_window < H2_DEFAULT_WINDOW || limits->connection_window > SESSION_WINDOW_LIMIT) {
		valid = 0;
	} else if (limits->header_table > HPACK_DECODER_LIMIT_MAX) {
		valid = 0;
	} else if (limits->header_list < 1U || (uint64_t)limits->header_list > SESSION_LIST_LIMIT) {
		valid = 0;
	} else if (limits->header_block < 1U || (uint64_t)limits->header_block > (uint64_t)HPACK_INTEGER_LIMIT) {
		valid = 0;
	} else if (limits->encoder_table > HPACK_ENCODER_SIZE_MAX) {
		valid = 0;
	} else if (limits->output_limit < SESSION_OUTPUT_LIMIT_MIN || (uint64_t)limits->output_limit > (uint64_t)SESSION_WINDOW_LIMIT) {
		valid = 0;
	} else if (limits->idle_frames < 1U || limits->idle_frames > SESSION_WINDOW_LIMIT) {
		valid = 0;
	}

	/* Reports whether the limits are usable. */
	return valid;
}

/*
 * Frees a session, even one only partly made.
 */
static void
session_free(
	struct h2_session *session)
{
	/* Frees the open streams' records. */
	h2_stream_free_all(session);

	/* Frees the queued frames. */
	session_queue_free(session->queue_head);
	session->queue_head = NULL;
	session->queue_tail = NULL;

	/* Frees the HPACK contexts, the buffers and the record. */
	hpack_decoder_release(&session->decoder);
	hpack_encoder_release(&session->encoder);
	wb_buffer_release(&session->frame_scratch);
	free(session->input);
	free(session->data_frame);
	free(session);
}

/*
 * Queues the preface, the client's SETTINGS and the connection's WINDOW_UPDATE.
 */
static int
session_queue_preface(
	struct h2_session *session)
{
	uint16_t ids[SESSION_SETTINGS_COUNT];
	uint32_t values[SESSION_SETTINGS_COUNT];
	int error;

	/* Queues the 24 octets of the preface as one chunk: they are not a frame. */
	error = session_queue_push(session, (const uint8_t *)H2_PREFACE, H2_PREFACE_LENGTH, 0, 0);
	if (error != 0)
		return error;

	/*
	 * The settings, in this order: the decoder's table size, push off, the
	 * streams' initial window and the header list size.
	 */
	ids[0] = (uint16_t)H2_SETTINGS_HEADER_TABLE_SIZE;
	values[0] = (uint32_t)session->limits.header_table;
	ids[1] = (uint16_t)H2_SETTINGS_ENABLE_PUSH;
	values[1] = 0U;
	ids[2] = (uint16_t)H2_SETTINGS_INITIAL_WINDOW_SIZE;
	values[2] = session->limits.stream_window;
	ids[3] = (uint16_t)H2_SETTINGS_MAX_HEADER_LIST_SIZE;
	values[3] = (uint32_t)session->limits.header_list;

	/* Writes the SETTINGS frame. */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_settings(&session->frame_scratch, ids, values, SESSION_SETTINGS_COUNT);
	if (error != 0)
		return error;

	/* Raises the connection's window from the protocol's 65535 to the limit, when it is larger. */
	if (session->limits.connection_window > H2_DEFAULT_WINDOW) {
		error = h2_frame_write_window_update(&session->frame_scratch, 0U, session->limits.connection_window - H2_DEFAULT_WINDOW);
		if (error != 0)
			return error;
	}

	/* Queues the frames. */
	error = session_queue_push(session, session->frame_scratch.data, session->frame_scratch.length, 0, 1);
	if (error != 0)
		return error;

	/* Succeeded: the output starts with the whole preface. */
	return 0;
}

/*
 * Appends octets to the output queue, all or nothing.
 */
static int
session_queue_push(
	struct h2_session *session,
	const uint8_t *bytes,
	size_t size,
	int counted,
	int by_frames)
{
	struct h2_frame_header header;
	struct h2_chunk *first;
	struct h2_chunk *last;
	struct h2_chunk *chunk;
	size_t offset;
	size_t length;

	/* Nothing to queue. */
	if (size == 0U)
		return 0;

	/*
	 * Cuts the octets into chunks and makes them all before any is queued,
	 * so that a lack of memory in the middle of a field block leaves no part
	 * of it in the queue.
	 */
	first = NULL;
	last = NULL;
	offset = 0U;
	while (offset < size) {
		/* A chunk is one frame, or all the octets when they are not frames. */
		length = size - offset;
		if (by_frames && length >= H2_FRAME_HEADER) {
			h2_frame_read_header(bytes + offset, &header);
			if ((size_t)header.length < length - H2_FRAME_HEADER)
				length = H2_FRAME_HEADER + (size_t)header.length;
		}

		/* Allocates the chunk's record. */
		chunk = (struct h2_chunk *)calloc(1U, sizeof(*chunk));
		if (chunk == NULL) {
			session_queue_free(first);
			return ENOMEM;
		}

		/* Appends it to the chunks made so far, so that a failure frees it too. */
		if (last == NULL)
			first = chunk;
		else
			last->next = chunk;
		last = chunk;

		/* Allocates the chunk's octets and copies them. */
		chunk->bytes = (uint8_t *)malloc(length);
		if (chunk->bytes == NULL) {
			session_queue_free(first);
			return ENOMEM;
		}

		memcpy(chunk->bytes, bytes + offset, length);
		chunk->size = length;
		chunk->counted = counted;
		offset += length;
	}

	/* Appends the chunks to the queue. */
	if (session->queue_tail == NULL)
		session->queue_head = first;
	else
		session->queue_tail->next = first;
	session->queue_tail = last;

	/* A counted chunk is an answer waiting to be taken. */
	if (counted)
		session->answers += size;

	/* Succeeded: the octets are queued. */
	return 0;
}

/*
 * Frees a chain of chunks.
 */
static void
session_queue_free(
	struct h2_chunk *chunk)
{
	struct h2_chunk *next;

	/* Frees each chunk and its octets. */
	while (chunk != NULL) {
		next = chunk->next;
		free(chunk->bytes);
		free(chunk);
		chunk = next;
	}
}

/*
 * Drops what the queue holds, but for the frame the server is half way through reading.
 */
static void
session_queue_cut_back(
	struct h2_session *session)
{
	struct h2_chunk *head;

	/* The first chunk stays when some of its octets were given out: a frame goes out whole. */
	head = session->queue_head;
	if (head != NULL && head->taken > 0U) {
		session_queue_free(head->next);
		head->next = NULL;
		session->queue_tail = head;
		session->answers = 0U;
		if (head->counted)
			session->answers = head->size - head->taken;
	} else {
		session_queue_free(head);
		session->queue_head = NULL;
		session->queue_tail = NULL;
		session->answers = 0U;
	}

	/* A DATA frame not yet begun is not made. */
	if (session->data_taken >= session->data_size) {
		session->data_size = 0U;
		session->data_taken = 0U;
	}
}

/*
 * Ends the connection: the session is FAILED and its GOAWAY is ready.
 */
static int
session_fail(
	struct h2_session *session,
	int error,
	uint32_t code)
{
	struct h2_frame_header header;

	/* A connection that has failed has failed for its first reason. */
	if (session->state == H2_SESSION_FAILED)
		return EPROTO;

	/* The failed session gives no more than the frame it is in the middle of and its GOAWAY. */
	session->state = H2_SESSION_FAILED;
	session->error_code = code;
	session_queue_cut_back(session);

	/* Makes the GOAWAY frame in its own buffer: the client has no stream of the server's to name, so the last stream is 0. */
	header.length = 8U;
	header.type = (uint8_t)H2_GOAWAY;
	header.flags = 0U;
	header.stream = 0U;
	h2_frame_put_header(session->goaway_frame, &header);
	session_store_u32(session->goaway_frame + H2_FRAME_HEADER, 0U);
	session_store_u32(session->goaway_frame + H2_FRAME_HEADER + 4U, code);
	session->goaway_pending = 1;
	session->goaway_taken = 0U;
	session->goaway_sent = 1;

	/* Closes every open stream with the error. */
	h2_stream_fail_all(session, error, code);

	/* Reports the error, for the caller to pass up. */
	return error;
}

/*
 * Stores a 32-bit value, most significant octet first.
 */
static void
session_store_u32(
	uint8_t *bytes,
	uint32_t value)
{
	/* Four octets, most significant first (RFC 9113 4.1). */
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}

/*
 * Checks what the header of a frame alone shows, before its payload is read.
 */
static int
session_check_header(
	struct h2_session *session,
	const struct h2_frame_header *header)
{
	int error;

	/*
	 * A payload above the size every endpoint accepts ends the connection
	 * whatever the type, so that the payload need not be read and counted
	 * (RFC 9113 4.2; 5.4.1 allows a stream error to end the connection).
	 */
	if (header->length > H2_FRAME_SIZE_MIN) {
		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}

	/* The server's connection preface is a SETTINGS frame, without ACK, first (RFC 9113 3.4). */
	if (!session->preface_seen) {
		if (header->type != H2_SETTINGS || (header->flags & H2_FLAG_ACK) != 0U) {
			error = h2_connection_error(session, H2_PROTOCOL_ERROR);
			return error;
		}
		session->preface_seen = 1;
	}

	/* While a field block is open nothing but its CONTINUATION may come (RFC 9113 4.3, 6.2, 6.10). */
	if (session->block_stream != 0U) {
		if (header->type != H2_CONTINUATION || header->stream != session->block_stream) {
			error = h2_connection_error(session, H2_PROTOCOL_ERROR);
			return error;
		}
	}

	/* Succeeded: the header is acceptable. */
	return 0;
}

/*
 * Handles one whole frame and counts it among those that move something or not.
 */
static int
session_dispatch(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	int error;

	/* A frame moves nothing until the streams' part or a rule below says it did. */
	session->moved = 0;

	/* Handles the frame by its type. */
	switch (header->type) {
	case H2_DATA:
		error = session_receive_data(session, header, payload);
		break;
	case H2_HEADERS:
		error = session_receive_headers(session, header, payload);
		break;
	case H2_PRIORITY:
		error = session_receive_priority(session, header);
		break;
	case H2_RST_STREAM:
		error = session_receive_rst_stream(session, header, payload);
		break;
	case H2_SETTINGS:
		error = session_receive_settings(session, header, payload);
		break;
	case H2_PUSH_PROMISE:
		/* Push is disabled in the client's SETTINGS, so a PUSH_PROMISE is the server's mistake (RFC 9113 6.5.2, 6.6). */
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		break;
	case H2_PING:
		error = session_receive_ping(session, header, payload);
		break;
	case H2_GOAWAY:
		error = session_receive_goaway(session, header, payload);
		break;
	case H2_WINDOW_UPDATE:
		error = session_receive_window_update(session, header, payload);
		break;
	case H2_CONTINUATION:
		error = session_receive_continuation(session, header, payload);
		break;
	case H2_PRIORITY_UPDATE:
		/* A server must not send it, and a client that receives one ends the connection (RFC 9218 7.1). */
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		break;
	default:
		/* A frame of an unknown type is discarded (RFC 9113 4.1, 5.5). */
		error = 0;
		break;
	}
	if (error != 0)
		return error;

	/* Counts the frames in a row that move nothing. */
	if (session->moved)
		session->idle_run = 0U;
	else
		session->idle_run++;

	/* A server that sends only frames that move nothing is wasting the client's time (RFC 9113 10.5). */
	if (session->idle_run > session->limits.idle_frames) {
		error = h2_connection_error(session, H2_ENHANCE_YOUR_CALM);
		return error;
	}

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Handles a DATA frame (RFC 9113 6.1).
 */
static int
session_receive_data(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	struct h2_stream *stream;
	const uint8_t *content;
	size_t content_size;
	size_t padding;
	uint32_t problem;
	int kind;
	int error;

	/* DATA on the connection itself has no meaning. */
	if (header->stream == 0U) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* Finds the content: a payload too short for its Pad Length octet, or padding that fills it, ends the connection. */
	problem = h2_frame_content(header, payload, &content, &content_size);
	if (problem != 0U) {
		error = h2_connection_error(session, problem);
		return error;
	}

	/* The whole payload, padding included, counts against the connection's window (RFC 9113 6.1, 6.9.1). */
	if ((int64_t)header->length > session->recv_window) {
		error = h2_connection_error(session, H2_FLOW_CONTROL_ERROR);
		return error;
	}
	session->recv_window -= (int64_t)header->length;

	/* DATA on a stream the client never opened. */
	kind = h2_session_classify(session, header->stream, &stream);
	if (kind == H2_ID_IDLE) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* The Pad Length octet and the padding are no content: their credit goes back at once. */
	padding = (size_t)header->length - content_size;
	if (padding > 0U) {
		error = h2_connection_credit(session, padding, 1);
		if (error != 0)
			return error;
	}

	/* A closed stream's DATA was sent before the server learnt of the end: discarded, its credit returned at once. */
	if (kind == H2_ID_CLOSED) {
		if (content_size > 0U) {
			error = h2_connection_credit(session, content_size, 1);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* An open stream takes the content. */
	error = h2_stream_data(session, stream, header, content, content_size);
	if (error != 0)
		return error;

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Handles a HEADERS frame (RFC 9113 6.2).
 */
static int
session_receive_headers(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	struct h2_stream *stream;
	const uint8_t *fragment;
	size_t fragment_size;
	uint32_t problem;
	int kind;
	int error;

	/* HEADERS on the connection, or on a stream of the server's (push is off), has no meaning. */
	if (header->stream == 0U || (header->stream & 1U) == 0U) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* A stream the client never opened cannot answer. */
	kind = h2_session_classify(session, header->stream, &stream);
	if (kind == H2_ID_IDLE) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* Finds the fragment: a payload too short for its padding and priority octets, or padding that reaches into them, ends the connection. */
	problem = h2_frame_content(header, payload, &fragment, &fragment_size);
	if (problem != 0U) {
		error = h2_connection_error(session, problem);
		return error;
	}

	/* The streams' part assembles and decodes the block; a closed stream's block is decoded for the table and thrown away. */
	error = h2_stream_headers(session, stream, header, fragment, fragment_size);
	if (error != 0)
		return error;

	/* A block without END_HEADERS stays open: only its CONTINUATIONs may come. */
	if ((header->flags & H2_FLAG_END_HEADERS) != 0U)
		session->block_stream = 0U;
	else
		session->block_stream = header->stream;

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Handles a PRIORITY frame (RFC 9113 6.3).
 */
static int
session_receive_priority(
	struct h2_session *session,
	const struct h2_frame_header *header)
{
	struct h2_stream *stream;
	int kind;
	int error;

	/* PRIORITY on the connection has no meaning. */
	if (header->stream == 0U) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* A priority is five octets; the rest of its use is deprecated and ignored (RFC 9113 5.3.2). */
	if (header->length != H2_PRIORITY_SIZE) {
		/* A wrong length is an error of the stream when the stream is open; an idle or closed stream cannot be reset (RFC 9113 6.4). */
		kind = h2_session_classify(session, header->stream, &stream);
		if (kind == H2_ID_OPEN) {
			error = h2_stream_error(session, stream, H2_FRAME_SIZE_ERROR);
			return error;
		}

		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}

	/* Succeeded: a well formed PRIORITY on any stream is ignored. */
	return 0;
}

/*
 * Handles a RST_STREAM frame (RFC 9113 6.4).
 */
static int
session_receive_rst_stream(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	struct h2_stream *stream;
	int kind;
	int error;

	/* A RST_STREAM carries one 32-bit error code. */
	if (header->length != 4U) {
		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}

	/* A reset of the connection, or of a stream the client never opened, has no meaning. */
	if (header->stream == 0U) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}
	kind = h2_session_classify(session, header->stream, &stream);
	if (kind == H2_ID_IDLE) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* A closed stream's reset was sent before the server learnt of the end: discarded. */
	if (kind == H2_ID_CLOSED)
		return 0;

	/* An open stream ends. */
	error = h2_stream_rst(session, stream, h2_frame_read_u32(payload));
	if (error != 0)
		return error;

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Handles a SETTINGS frame (RFC 9113 6.5).
 */
static int
session_receive_settings(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	uint32_t id;
	uint32_t value;
	size_t count;
	size_t index;
	int error;

	/* SETTINGS belong to the connection. */
	if (header->stream != 0U) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* The payload is a list of 6 octet settings; an acknowledgement has none. */
	if (header->length % H2_SETTING_SIZE != 0U) {
		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}
	if ((header->flags & H2_FLAG_ACK) != 0U && header->length != 0U) {
		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}

	/* An acknowledgement says the client's SETTINGS are in effect; it moves something when the client waited for it. */
	if ((header->flags & H2_FLAG_ACK) != 0U) {
		if (session->settings_waiting) {
			session->settings_waiting = 0;
			h2_session_moved(session);
		}
		return 0;
	}

	/* Applies the settings in the order they came (RFC 9113 6.5.3). */
	count = (size_t)header->length / H2_SETTING_SIZE;
	for (index = 0U;
	     index < count;
	     index++) {
		id = ((uint32_t)payload[index * H2_SETTING_SIZE] << 8) | (uint32_t)payload[index * H2_SETTING_SIZE + 1U];
		value = h2_frame_read_u32(payload + index * H2_SETTING_SIZE + 2U);
		error = session_apply_setting(session, id, value);
		if (error != 0)
			return error;
	}

	/* The server's preface has come. */
	session->heard_settings = 1;

	/* Acknowledges the settings; every block the client encodes from now on follows the acknowledgement on the wire (RFC 7541 4.2). */
	wb_buffer_clear(&session->frame_scratch);
	error = h2_frame_write_settings_ack(&session->frame_scratch);
	if (error != 0) {
		error = h2_connection_oom(session);
		return error;
	}
	error = h2_queue_answer(session, session->frame_scratch.data, session->frame_scratch.length);
	if (error != 0)
		return error;

	/* Succeeded: the settings are in effect and acknowledged. */
	return 0;
}

/*
 * Applies one setting of the server's (RFC 9113 6.5.2).
 */
static int
session_apply_setting(
	struct h2_session *session,
	uint32_t id,
	uint32_t value)
{
	int64_t delta;
	int error;

	/* Handles the setting by its identifier; an unknown one is ignored (RFC 9113 6.5.2). */
	switch (id) {
	case H2_SETTINGS_HEADER_TABLE_SIZE:
		/* The size the client's encoder may use for its table. */
		hpack_encoder_set_peer_limit(&session->encoder, (size_t)value);
		break;
	case H2_SETTINGS_ENABLE_PUSH:
		/* A client that receives 1, or a value that is not 0 or 1, ends the connection: the server may not push to it. */
		if (value != 0U) {
			error = h2_connection_error(session, H2_PROTOCOL_ERROR);
			return error;
		}
		break;
	case H2_SETTINGS_MAX_CONCURRENT_STREAMS:
		/* The streams open above a lowered limit go on (RFC 9113 5.1.2); no new one is opened until they are fewer. */
		session->peer_max_streams = (size_t)value;
		break;
	case H2_SETTINGS_INITIAL_WINDOW_SIZE:
		/* A window above 2^31 - 1 ends the connection (RFC 9113 6.5.2). */
		if (value > H2_WINDOW_MAX) {
			error = h2_connection_error(session, H2_FLOW_CONTROL_ERROR);
			return error;
		}

		/* Every open stream's send window changes by the difference, below 0 too (RFC 9113 6.9.2). */
		delta = (int64_t)value - (int64_t)session->peer_initial_window;
		if (delta != 0) {
			error = h2_stream_settings_window(session, delta);
			if (error != 0)
				return error;
		}
		session->peer_initial_window = value;
		break;
	case H2_SETTINGS_MAX_FRAME_SIZE:
		/* A size outside 2^14 to 2^24 - 1 ends the connection; one inside is noted, and the client's frames stay within 2^14 all the same. */
		if (value < H2_FRAME_SIZE_MIN || value > H2_FRAME_SIZE_MAX) {
			error = h2_connection_error(session, H2_PROTOCOL_ERROR);
			return error;
		}
		session->peer_max_frame = value;
		break;
	case H2_SETTINGS_MAX_HEADER_LIST_SIZE:
		/* Advisory (RFC 9113 10.5.1): noted, and the client sends its request whatever its size. */
		session->peer_header_list = value;
		break;
	case H2_SETTINGS_NO_RFC7540_PRIORITIES:
		/* Any value but 0 and 1 ends the connection (RFC 9218 2.1); the client's priority signals do not depend on it. */
		if (value > 1U) {
			error = h2_connection_error(session, H2_PROTOCOL_ERROR);
			return error;
		}
		break;
	default:
		/* An unknown setting is ignored. */
		break;
	}

	/* Succeeded: the setting is applied. */
	return 0;
}

/*
 * Handles a PING frame (RFC 9113 6.7).
 */
static int
session_receive_ping(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	int same;
	int error;

	/* A PING carries 8 octets. */
	if (header->length != H2_PING_SIZE) {
		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}

	/* A PING belongs to the connection. */
	if (header->stream != 0U) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* A PING without ACK is answered with the same octets. */
	if ((header->flags & H2_FLAG_ACK) == 0U) {
		wb_buffer_clear(&session->frame_scratch);
		error = h2_frame_write_ping(&session->frame_scratch, 1, payload);
		if (error != 0) {
			error = h2_connection_oom(session);
			return error;
		}

		error = h2_queue_answer(session, session->frame_scratch.data, session->frame_scratch.length);
		if (error != 0)
			return error;
		return 0;
	}

	/* An acknowledgement of the PING the client waits for, with the octets it sent, answers it. */
	same = 0;
	if (session->ping_state == 1) {
		if (memcmp(payload, session->ping_value, H2_PING_SIZE) == 0)
			same = 1;
	}
	if (same) {
		session->ping_state = 2;
		h2_session_moved(session);
	}

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Handles a GOAWAY frame (RFC 9113 6.8).
 */
static int
session_receive_goaway(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	uint32_t last_stream;
	int error;

	/* A GOAWAY belongs to the connection. */
	if (header->stream != 0U) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* A GOAWAY carries a last stream and an error code, then debug data that is discarded. */
	if (header->length < 8U) {
		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}

	/* Keeps the lowest last stream of the GOAWAYs: a sender may not raise it (RFC 9113 6.8), and the client does not make a raise an error. */
	last_stream = h2_frame_read_u31(payload);
	if (!session->goaway_received || last_stream < session->goaway_last)
		session->goaway_last = last_stream;
	session->goaway_received = 1;
	session->goaway_code = h2_frame_read_u32(payload + 4U);

	/* No new stream is opened on the connection from now on. */
	if (session->state == H2_SESSION_OPEN)
		session->state = H2_SESSION_DRAINING;

	/* The streams above the last one were not and will not be processed; a connection that ended in doing so ends the frame too. */
	error = h2_stream_goaway(session, session->goaway_last, session->goaway_code);
	if (error != 0)
		return error;

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Handles a WINDOW_UPDATE frame (RFC 9113 6.9).
 */
static int
session_receive_window_update(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	struct h2_stream *stream;
	uint32_t increment;
	int kind;
	int sending;
	int error;

	/* A WINDOW_UPDATE carries one 31-bit increment. */
	if (header->length != 4U) {
		error = h2_connection_error(session, H2_FRAME_SIZE_ERROR);
		return error;
	}
	increment = h2_frame_read_u31(payload);

	/* The connection's own window. */
	if (header->stream == 0U) {
		/* An increment of 0 ends the connection (RFC 9113 6.9). */
		if (increment == 0U) {
			error = h2_connection_error(session, H2_PROTOCOL_ERROR);
			return error;
		}

		/* A window above 2^31 - 1 ends the connection (RFC 9113 6.9.1). */
		if (session->send_window + (int64_t)increment > (int64_t)H2_WINDOW_MAX) {
			error = h2_connection_error(session, H2_FLOW_CONTROL_ERROR);
			return error;
		}
		session->send_window += (int64_t)increment;

		/* More room on the connection moves something when a stream has content waiting. */
		sending = h2_stream_sending(session);
		if (sending)
			h2_session_moved(session);
		return 0;
	}

	/* A window of a stream the client never opened has no meaning. */
	kind = h2_session_classify(session, header->stream, &stream);
	if (kind == H2_ID_IDLE) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* A closed stream's WINDOW_UPDATE may follow the end, and is never an error (RFC 9113 6.9). */
	if (kind == H2_ID_CLOSED)
		return 0;

	/* An increment of 0 on an open stream is a stream error (RFC 9113 6.9). */
	if (increment == 0U) {
		error = h2_stream_error(session, stream, H2_PROTOCOL_ERROR);
		return error;
	}

	/* An open stream's window grows. */
	error = h2_stream_window_update(session, stream, increment);
	if (error != 0)
		return error;

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Handles a CONTINUATION frame (RFC 9113 6.10).
 */
static int
session_receive_continuation(
	struct h2_session *session,
	const struct h2_frame_header *header,
	const uint8_t *payload)
{
	struct h2_stream *stream;
	int error;

	/* A CONTINUATION continues the field block that is open, and only that one. */
	if (session->block_stream == 0U || header->stream != session->block_stream) {
		error = h2_connection_error(session, H2_PROTOCOL_ERROR);
		return error;
	}

	/* The block's stream may be closed since the HEADERS (cancelled); the block is decoded for the table all the same. */
	h2_session_classify(session, header->stream, &stream);
	error = h2_stream_continuation(session, stream, header, payload, (size_t)header->length);
	if (error != 0)
		return error;

	/* END_HEADERS closes the block. */
	if ((header->flags & H2_FLAG_END_HEADERS) != 0U)
		session->block_stream = 0U;

	/* Succeeded: the frame is handled. */
	return 0;
}

/*
 * Estimates the memory a dynamic table holds.
 */
static size_t
session_table_memory(
	const struct hpack_table *table)
{
	size_t total;

	/* The ring of slots and the octets of the entries in it. */
	total = table->capacity * H2_RING_SLOT_ESTIMATE;
	total += table->size;

	/* Reports the estimate. */
	return total;
}
