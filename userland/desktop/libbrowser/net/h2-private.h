/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What h2.c (the connection's part of a session) and h2-stream.c (the
 * streams' part) share: the session's record, the list of its streams, and
 * the functions each calls in the other.  Nothing outside the two files
 * includes this header; the unit tests of the session do, to look at a
 * counter the public functions do not give.
 *
 * The division of the work.  h2.c reads the frames, checks everything that
 * does not need a stream's state, tells an idle stream from an open one from
 * a closed one, keeps the connection's flow control, the settings, the output
 * queue and the failure of the connection.  h2-stream.c is called for a
 * frame that belongs to an open stream (and for a field block of a closed
 * one, which still has to be decoded) once the connection's checks have
 * passed, and for the events that touch every stream (a GOAWAY, a failure,
 * a change of the initial window).
 *
 * The rules of the functions h2.c offers to h2-stream.c:
 *  - h2_connection_error and h2_connection_oom end the connection at
 *    once (the failure of h2.h, h2_stream_fail_all included) and return the
 *    errno value to pass up (EPROTO or ENOMEM).  After one of them the
 *    caller returns without touching the session's streams again: they have
 *    been closed and may have been freed.
 *  - the functions that queue frames take whole frames (h2_frame_*
 *    writers' output); a block of one HEADERS and its CONTINUATIONs is queued
 *    by one call, all or nothing.
 *  - every public function of h2.h is called outside the calls of
 *    struct h2_calls; the code that makes a call brackets it with
 *    h2_calls_enter and h2_calls_leave, and a public function asserts it is
 *    not inside one.
 */

#ifndef KEILAND_BROWSER_NET_H2_PRIVATE_H
#define KEILAND_BROWSER_NET_H2_PRIVATE_H

#include "net/h2.h"
#include "net/h2-frame.h"
#include "net/hpack.h"

#include <stddef.h>
#include <stdint.h>

/*
 * What an identifier names (h2_session_classify): idle (not yet opened by
 * the client: every even one, and the odd ones above the highest it opened),
 * open (opened, not ended, not cancelled), or closed (an odd one at most the
 * highest opened that is not open).  RFC 9113 5.1.
 */
#define H2_ID_IDLE	0
#define H2_ID_OPEN	1
#define H2_ID_CLOSED	2

/*
 * The octets of a GOAWAY frame without debug data: the frame header, the last
 * stream identifier and the error code (RFC 9113 6.8).
 * Value referenced: RFC 9113 section 6.8 (the GOAWAY payload).
 */
#define H2_GOAWAY_FRAME_SIZE	(H2_FRAME_HEADER + 8U)

/*
 * The octets one slot of a hpack table's ring is estimated to take, for
 * h2_session_memory (struct hpack_entry is private to hpack.c: a pointer and
 * two lengths).
 */
#define H2_RING_SLOT_ESTIMATE	16U

/*
 * One frame (or the connection preface) of the output queue, waiting to be
 * taken by h2_session_take.
 *
 * A chunk is never a part of a frame: a field block of several frames is
 * several chunks, queued together.  taken is how many octets of it were
 * given out; a chunk with octets taken is the frame the server is in the
 * middle of reading.  counted says the chunk is an answer to the server
 * (struct h2_limits, output_limit) and its octets are in the session's
 * count of answers until they are taken.
 */
struct h2_chunk {
	struct h2_chunk *next;
	uint8_t *bytes;
	size_t size;
	size_t taken;
	int counted;
};

/*
 * One open stream.  Streams are kept in the session's list, newest first,
 * for as long as they are open; a stream that ended or was cancelled is
 * removed from the list and freed.  The session knows only what the list
 * says: an odd identifier at most the highest opened that is not in the
 * list is closed.
 *
 * id is the stream's identifier (odd) and context the caller's value given
 * to every call for it.
 *
 * The request: body (body_size octets, body_sent of them sent) is the
 * caller's, borrowed until the stream ends and NULL once dropped;
 * has_body says the request has content, sent as DATA (the last frame, an
 * empty one when body_size is 0, with END_STREAM); request_done that the
 * last DATA frame has been made, or that the request ended with its
 * HEADERS; head that the request is a HEAD.
 *
 * The flow control: send_window is how many octets of DATA the server lets
 * the stream send (negative after a smaller INITIAL_WINDOW_SIZE);
 * recv_window how many it may still send to the client; recv_owed the
 * octets of the stream's receive window the client has taken back and not
 * yet announced; owed the octets of content given to the data call that
 * the caller has not yet consumed (the connection's credit of them is
 * owed to the connection until it does, or the stream ends).
 *
 * The response: final_seen says the final response's header section
 * came; no_content that the response has no content whatever its
 * content-length (a HEAD, 204 or 304); interim_count the interim
 * responses so far; length_seen and length the content-length of the final
 * response; received the content octets so far; progress the octets the
 * stream moved (h2_session_progress).
 */
struct h2_stream {
	struct h2_stream *next;
	uint32_t id;
	void *context;

	const uint8_t *body;
	size_t body_size;
	size_t body_sent;
	int has_body;
	int request_done;
	int head;

	int64_t send_window;
	int64_t recv_window;
	size_t recv_owed;
	size_t owed;

	int final_seen;
	int no_content;
	unsigned interim_count;
	int length_seen;
	uint64_t length;
	uint64_t received;
	uint64_t progress;
};

/*
 * The record of one session.  Every field is the connection's part's
 * unless a comment says it is the streams' part's.
 *
 * state is H2_SESSION_OPEN, H2_SESSION_DRAINING or H2_SESSION_FAILED.
 * in_callback counts the calls of struct h2_calls being made; a public
 * function asserts it is 0.
 *
 * The receive side: input holds the frame being read when it was cut
 * between two calls of h2_session_receive (input_used octets of it:
 * H2_FRAME_HEADER octets of header, then the payload), input_header the
 * header once read.  preface_seen is set once the first frame, which must be
 * the server's SETTINGS, has come.  block_stream is the stream whose field
 * block is open (a HEADERS without END_HEADERS and its CONTINUATIONs so
 * far), 0 when none is; it names the stream even when it is closed.
 *
 * The flow control: recv_window is how many octets of DATA the server may
 * still send on the connection as far as the client has told it (the
 * client's last WINDOW_UPDATE counted); recv_owed the octets the client has
 * taken back but not yet announced, which go out as a WINDOW_UPDATE once
 * they pass half the connection's window; send_window how many octets of DATA
 * the client may still send on the connection.
 *
 * The server's settings: peer_max_streams (SIZE_MAX until it says),
 * peer_initial_window (65535 until it says; each new stream's send window
 * starts with it), peer_max_frame and peer_header_list (noted),
 * heard_settings (its first SETTINGS came), settings_waiting (the client's
 * own SETTINGS are not yet acknowledged).
 *
 * The goaway fields: goaway_received (a GOAWAY came), goaway_last (the
 * lowest last stream identifier of those received) and goaway_code (the
 * code of the last one); error_code the code of the GOAWAY the client sent
 * for a connection error; goaway_sent that the client has queued a GOAWAY.
 *
 * The ping fields: ping_state (0 none sent, 1 waiting for the answer,
 * 2 answered), ping_counter (the next value to send) and ping_value (the 8
 * octets of the PING waited for).
 *
 * The streams: streams, the open ones (the streams' part owns the
 * records), stream_count, next_id (the identifier the next stream gets: odd,
 * above H2_STREAM_MAX when they are spent).
 *
 * The abuse counters: moved (the frame being dispatched moved something,
 * set by h2_session_moved) and idle_run (the frames in a row that moved
 * nothing).
 *
 * The output: queue_head and queue_tail (the chunks, oldest first), answers
 * (the octets of counted chunks still in the queue); data_frame the buffer
 * of the DATA frame being made (data_size octets, data_taken given out;
 * allocated with the session); goaway_frame the GOAWAY of the failure
 * (goaway_pending until given out, goaway_taken octets given); frame_scratch
 * where frames are written before they are queued.
 *
 * decoder and encoder are the connection's HPACK contexts (hpack.h); the
 * streams' part uses them for the field blocks.
 *
 * The streams' part adds its own fields here; nothing in the connection's
 * part reads them.  block holds the field block being assembled (the
 * fragments of a HEADERS and its CONTINUATIONs so far) and block_end_stream
 * says the HEADERS had END_STREAM: they belong to the session, not to a
 * stream, since the block goes on being assembled and decoded for the table
 * when its stream is cancelled between two frames.  data_last is the
 * identifier of the stream the last DATA frame was made for, where the
 * round robin goes on from.
 */
struct h2_session {
	struct h2_limits limits;
	struct h2_calls calls;
	void *context;

	int state;
	int in_callback;

	uint8_t *input;
	size_t input_used;
	struct h2_frame_header input_header;
	int preface_seen;
	uint32_t block_stream;

	int64_t recv_window;
	size_t recv_owed;
	int64_t send_window;

	size_t peer_max_streams;
	uint32_t peer_initial_window;
	uint32_t peer_max_frame;
	uint32_t peer_header_list;
	int heard_settings;
	int settings_waiting;

	int goaway_received;
	uint32_t goaway_last;
	uint32_t goaway_code;
	uint32_t error_code;
	int goaway_sent;

	int ping_state;
	uint64_t ping_counter;
	uint8_t ping_value[H2_PING_SIZE];

	struct h2_stream *streams;
	size_t stream_count;
	uint32_t next_id;

	int moved;
	unsigned idle_run;

	struct h2_chunk *queue_head;
	struct h2_chunk *queue_tail;
	size_t answers;
	uint8_t *data_frame;
	size_t data_size;
	size_t data_taken;
	uint8_t goaway_frame[H2_GOAWAY_FRAME_SIZE];
	int goaway_pending;
	size_t goaway_taken;
	struct wb_buffer frame_scratch;

	struct hpack_decoder decoder;
	struct hpack_encoder encoder;

	struct wb_buffer block;
	int block_end_stream;
	uint32_t data_last;
};

/*
 * What h2.c offers (h2.c).
 */

/*
 * Ends the connection with a connection error of the given code (RFC 9113
 * 5.4.1): the session becomes FAILED, the output queue is cut back to the
 * frame being given out (see h2_session_take) and the GOAWAY of the code
 * is made ready, and h2_stream_fail_all closes every stream with error
 * EPROTO.  A session already FAILED is left as it is.  Returns EPROTO, for
 * the caller to return up to h2_session_receive.
 */
int h2_connection_error(struct h2_session *session, uint32_t code);

/*
 * The same for memory that ran out: the code is H2_INTERNAL_ERROR and
 * the streams close with error ENOMEM.  Returns ENOMEM.
 */
int h2_connection_oom(struct h2_session *session);

/*
 * Queues frames the client sends on its own account (a field block, a
 * RST_STREAM of a cancel, a WINDOW_UPDATE of h2_session_consume, a PING, a
 * GOAWAY): they are not counted against output_limit.  frames: size octets
 * holding whole frames, back to back (size 0 queues nothing).  Cut into
 * chunks at the frame boundaries, all queued or none.  Returns 0 or
 * ENOMEM, the session untouched on ENOMEM.
 */
int h2_queue_frames(struct h2_session *session, const uint8_t *frames, size_t size);

/*
 * Queues frames that answer the server (a SETTINGS or PING acknowledgement,
 * a RST_STREAM for a stream error, a WINDOW_UPDATE for credit the session
 * returns itself), counted against output_limit: when the answers waiting
 * and these would pass it the connection ends with ENHANCE_YOUR_CALM.
 * Returns 0; EPROTO (the connection ended for that) or ENOMEM (it ended
 * with INTERNAL_ERROR): the caller returns that value up.
 */
int h2_queue_answer(struct h2_session *session, const uint8_t *frames, size_t size);

/*
 * Notes that the octets of the connection's receive window, bytes of them,
 * are the client's again: the owed credit grows, and once it passes half the
 * connection's window a WINDOW_UPDATE of stream 0 is queued for all of it.
 * answer is 1 when the credit is returned in answer to a frame (the
 * WINDOW_UPDATE counts against output_limit and a failure ends the
 * connection) and 0 when the caller returned it by h2_session_consume (not
 * counted; without memory the credit stays owed and goes out with the next
 * call that can).  Returns 0, or for answer 1 what h2_queue_answer returns,
 * for answer 0 ENOMEM when the WINDOW_UPDATE could not be queued.
 */
int h2_connection_credit(struct h2_session *session, size_t bytes, int answer);

/*
 * Notes that the frame being dispatched moved something (a DATA frame with
 * content on an open stream, the end of an open stream's field block, a
 * WINDOW_UPDATE that opened the send window of content waiting to be sent):
 * it does not count among the frames in a row that move nothing.  Called by
 * the streams' part from the functions below.
 */
void h2_session_moved(struct h2_session *session);

/*
 * Says whether an identifier is idle, open or closed (H2_ID_*) and, when
 * open, sets *stream to its record (NULL otherwise).  id: not 0.
 */
int h2_session_classify(const struct h2_session *session, uint32_t id, struct h2_stream **stream);

/*
 * Brackets a call of struct h2_calls: while one is made, a public function
 * of h2.h asserts.  The streams' part calls them around every call.
 */
void h2_calls_enter(struct h2_session *session);
void h2_calls_leave(struct h2_session *session);

/*
 * What h2-stream.c offers (h2-stream.c).  The connection's checks have
 * passed for each; a return other than 0 says the connection has ended
 * (h2_connection_error or h2_connection_oom ran), and h2.c returns it up.
 */

/*
 * A DATA frame on an open stream.  header is the frame's header; content
 * the payload without its Pad Length octet and padding (content_size octets,
 * NULL when 0).  The connection's receive window has been reduced by
 * header->length octets and the credit of the Pad Length octet and the
 * padding returned; the streams' part reduces the stream's window, passes the
 * content to the data call, notes h2_session_moved for content or for an
 * END_STREAM (an empty DATA that ends the stream moves), and returns
 * the connection credit of the content itself (h2_connection_credit,
 * answer 1) when it discards the frame or ends the stream with an error.
 * A stream error is raised by h2_stream_error.
 */
int h2_stream_data(struct h2_session *session, struct h2_stream *stream, const struct h2_frame_header *header,
    const uint8_t *content, size_t content_size);

/*
 * The first fragment of a field block: the content of a HEADERS frame
 * (without padding and priority octets; fragment_size octets, NULL when 0).
 * stream is the record of an open stream, or NULL when the stream is
 * closed: the block is then decoded for the table and thrown away.  The
 * fragments, the END_HEADERS flag (header->flags) and the decoding are the
 * streams' part's; the frame's END_STREAM flag is in header->flags too.
 */
int h2_stream_headers(struct h2_session *session, struct h2_stream *stream, const struct h2_frame_header *header,
    const uint8_t *fragment, size_t fragment_size);

/*
 * A later fragment of the field block that is open (a CONTINUATION).  The
 * stream is the one the block belongs to, which may have been cancelled
 * since the HEADERS: NULL then, and the block goes on being decoded for the
 * table.  header->stream equals the session's block_stream.
 */
int h2_stream_continuation(struct h2_session *session, struct h2_stream *stream, const struct h2_frame_header *header,
    const uint8_t *fragment, size_t fragment_size);

/* A RST_STREAM with the given code on an open stream: the stream ends (h2.h, struct h2_end). */
int h2_stream_rst(struct h2_session *session, struct h2_stream *stream, uint32_t code);

/*
 * A WINDOW_UPDATE of increment octets (1 to H2_WINDOW_MAX) on an open
 * stream: the stream's send window grows by it (a window past H2_WINDOW_MAX is
 * a stream error FLOW_CONTROL_ERROR), and h2_session_moved is noted when the
 * stream has content waiting.
 */
int h2_stream_window_update(struct h2_session *session, struct h2_stream *stream, uint32_t increment);

/*
 * A stream error (RFC 9113 5.4.2) on an open stream: queues RST_STREAM
 * with the code as an answer (h2_queue_answer), and ends the stream with
 * error EPROTO (by_peer 0).  Returns what h2_queue_answer returns.
 */
int h2_stream_error(struct h2_session *session, struct h2_stream *stream, uint32_t code);

/*
 * A GOAWAY came: every open stream whose identifier is above last_stream
 * ends with error ECONNRESET, retry 1, refused 0, by_peer 1, code the
 * GOAWAY's, with no RST_STREAM sent (h2.h).  Returns 0; non-zero when the
 * connection ended while the streams were ended (the credit returned for a
 * stream's content could not be queued): the session is FAILED, the walk
 * over the streams stops at once, and the caller passes the value up.
 */
int h2_stream_goaway(struct h2_session *session, uint32_t last_stream, uint32_t code);

/*
 * The connection ended (the session is FAILED): every open stream ends with
 * the given error (EPROTO or ENOMEM), retry 0, by_peer 1, code the GOAWAY's,
 * its body dropped, and the records are freed.
 */
void h2_stream_fail_all(struct h2_session *session, int error, uint32_t code);

/*
 * The server's SETTINGS_INITIAL_WINDOW_SIZE changed by delta octets (positive
 * or negative): every open stream's send window changes by it.  A window
 * taken above H2_WINDOW_MAX is a connection error FLOW_CONTROL_ERROR
 * (RFC 9113 6.9.2), made by h2_connection_error.  Returns 0 or EPROTO.
 */
int h2_stream_settings_window(struct h2_session *session, int64_t delta);

/*
 * Makes the next DATA frame into frame (H2_FRAME_HEADER + H2_FRAME_SIZE_MIN
 * octets, the header written): for the next open stream with content to
 * send, in turn, at most the stream's and the connection's send windows
 * and H2_FRAME_SIZE_MIN octets; the connection's send_window is reduced by
 * what is sent.  Returns the frame's size in octets, or 0 when no stream
 * can send now.  Never fails.
 */
size_t h2_stream_make_data(struct h2_session *session, uint8_t *frame);

/* Says whether h2_stream_make_data would make a frame now (1) or not (0). */
int h2_stream_data_ready(const struct h2_session *session);

/* Says whether any open stream has content left to send, whatever the windows are (1) or not (0). */
int h2_stream_sending(const struct h2_session *session);

/* Frees every stream record and what it holds, without a call (the session is destroyed). */
void h2_stream_free_all(struct h2_session *session);

/* The octets the streams' records and the field block being assembled hold, for h2_session_memory. */
size_t h2_stream_memory(const struct h2_session *session);

#endif
