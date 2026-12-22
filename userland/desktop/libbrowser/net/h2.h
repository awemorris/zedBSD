/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The client side of one HTTP/2 connection (RFC 9113) as a state machine
 * without I/O: a session.  h2.c holds the connection's part (the preface,
 * SETTINGS, PING, GOAWAY, the connection's flow control, the dispatch of
 * frames, the output queue), h2-stream.c the streams' part (submitting a
 * request, the field blocks, DATA, the streams' flow control, RST_STREAM,
 * the end of a stream).
 *
 * What goes in is the octets TLS decrypted from the server
 * (h2_session_receive); what comes out is the octets to encrypt and send
 * (h2_session_take).  A session has no socket, clock, thread or lock: the
 * caller (the loader's network thread) owns it and calls it from one
 * thread at a time; the calls (struct h2_calls) run inside
 * h2_session_receive, on that thread.
 *
 * The rule of the calls: a call must not use the session it came from --
 * none of the h2_session_* functions, not even the ones that only read.
 * The only way a call acts on the session is its return value (nonzero
 * resets its stream).  A caller records what it learns in a call and acts
 * on it (finishing a request, submitting another, cancelling) after
 * h2_session_receive returns.  The session relies on this: the set of
 * streams does not change while it walks them.  A build with assertions
 * catches a call that breaks the rule.
 *
 * What the client does, by choice: it opens streams with
 * odd identifiers from 1 upward (RFC 9113 5.1.1); it disables server push
 * (SETTINGS_ENABLE_PUSH 0), so every even identifier stays idle for good;
 * it accepts frames of at most H2_FRAME_SIZE_MIN octets (its
 * SETTINGS_MAX_FRAME_SIZE stays the default, RFC 9113 4.2); it ignores
 * the deprecated priority signals of RFC 7540 it receives (RFC 9113
 * 5.3.2).
 *
 * Errors: a function returns 0 or one errno value, listed in its comment.
 * The octets from the server are untrusted: whatever they hold, the
 * session reads and writes only within the given octets and its own
 * memory, holds at most the limits of struct h2_limits, and each call ends
 * after a number of steps bounded by its input.
 */

#ifndef KEILAND_BROWSER_NET_H2_H
#define KEILAND_BROWSER_NET_H2_H

#include "net/hpack.h"
#include "net/h2-frame.h"

#include <stddef.h>
#include <stdint.h>

/* The state of a session (h2_session_state). */
#define H2_SESSION_OPEN		1	/* new streams may be submitted (up to the limit) */
#define H2_SESSION_DRAINING	2	/* a GOAWAY was received or sent: the open streams go on, no new one */
#define H2_SESSION_FAILED	3	/* a connection error: every stream is closed, the rest of h2_session_take is its GOAWAY */

/* Which field section a field belongs to (struct h2_calls). */
#define H2_SECTION_INFORMATIONAL	1	/* an interim (1xx) response, at most 8 of them for a stream (RFC 9113 8.1) */
#define H2_SECTION_FINAL		2	/* the final response's header section */
#define H2_SECTION_TRAILERS		3	/* the trailer section, after the content (RFC 9113 8.1) */

/*
 * The limits of a session: what it tells the server and how much it
 * holds.  h2_limits_default fills the values below; a caller may change
 * them before h2_session_create within the ranges given (EINVAL else).
 * The values that go into SETTINGS and the first WINDOW_UPDATE are
 * those of other browsers (so the client does not stand out); the
 * window sizes reserve no memory (the receiver keeps what it is given and
 * returns the credit once the loader has it).
 *
 * max_streams: the most streams the client has open at once, and the
 *   bound on what the server's SETTINGS_MAX_CONCURRENT_STREAMS can allow
 *   (100; 1 to 1000).
 * initial_streams: the most streams open before the server's first
 *   SETTINGS arrives, when no limit is known (100, the least value RFC
 *   9113 6.5.2 recommends a server allows; 1 to 1000; the smaller of it
 *   and max_streams counts).
 * stream_window: SETTINGS_INITIAL_WINDOW_SIZE the client sends, each
 *   stream's receive window (6291456; 65535 to 2^31 - 1).
 * connection_window: the connection's receive window, reached by one
 *   WINDOW_UPDATE of connection_window - 65535 after the preface
 *   (15728640; 65535 to 2^31 - 1; at 65535 no WINDOW_UPDATE is sent).
 * header_table: SETTINGS_HEADER_TABLE_SIZE the client sends, the
 *   decoder's table (65536; 0 to HPACK_DECODER_LIMIT_MAX).
 * header_list: SETTINGS_MAX_HEADER_LIST_SIZE the client sends, and the
 *   most octets of one decoded field section, each field counted as name
 *   + value + 32 (262144; 1 to 2^32 - 1).
 * header_block: the most octets of one field block's fragments, HEADERS
 *   and CONTINUATION together, before decoding (262144; 1 to
 *   HPACK_INTEGER_LIMIT, the most the decoder takes as one block).
 * encoder_table: the encoder's own table (4096; 0 to
 *   HPACK_ENCODER_SIZE_MAX).
 * output_limit: the most octets of answers to the server that may wait
 *   in the output queue: the frames h2_session_receive queues in reply to
 *   what the server sent (SETTINGS and PING acknowledgements, RST_STREAMs
 *   for stream errors, WINDOW_UPDATEs for credit the session returns
 *   itself).  They are counted by a counter of their own, which grows when
 *   one is queued and shrinks as its octets are taken; the rest of the
 *   queue (the preface, the client's HEADERS, CONTINUATIONs and GOAWAY,
 *   the RST_STREAMs of cancels, the WINDOW_UPDATEs of h2_session_consume)
 *   is not counted, so a large request never makes a valid answer look
 *   abusive (1048576; 65536 to 2^31 - 1).
 * idle_frames: the most frames in a row that move nothing (see
 *   h2_session_receive) before the server is taken as abusive (1000; 1
 *   to 2^31 - 1).
 */
struct h2_limits {
	size_t max_streams;
	size_t initial_streams;
	uint32_t stream_window;
	uint32_t connection_window;
	size_t header_table;
	size_t header_list;
	size_t header_block;
	size_t encoder_table;
	size_t output_limit;
	unsigned idle_frames;
};

/*
 * How a stream ended, given to the closed call.  A plain value; the
 * session fills it and the caller copies what it needs during the call.
 *
 * error: 0 when the response is complete; else
 *   ECONNRESET       the server reset the stream (RST_STREAM with a code
 *                    other than HTTP_1_1_REQUIRED, before the response
 *                    was complete), or the server's GOAWAY left it out
 *                    (retry is then 1)
 *   EPROTO           a stream error the client found (a malformed
 *                    response, a flow-control violation, ...; the client
 *                    sent RST_STREAM with code), or a connection error
 *                    (the session failed; code is the GOAWAY's)
 *   EMSGSIZE         the response's field section was larger than
 *                    header_list (the client sent RST_STREAM CANCEL)
 *   EPROTONOSUPPORT  the server reset the stream with HTTP_1_1_REQUIRED:
 *                    the request is to go again over HTTP/1.1
 *   ENOMEM           memory ran out (the session failed)
 * code: the HTTP/2 error code that ended the stream, sent or received
 *   (the GOAWAY's for a connection error), H2_NO_ERROR when complete.
 * retry: 1 when the server is known not to have processed the request, so
 *   it may go again unchanged on another connection (RFC 9113 8.7):
 *   RST_STREAM REFUSED_STREAM, or a stream above the last stream of the
 *   server's GOAWAY; else 0.
 * refused: 1 when retry comes from REFUSED_STREAM (the loader counts
 *   these retries), 0 otherwise.
 * by_peer: 1 when the server ended the stream (its RST_STREAM or
 *   GOAWAY) or the connection failed; 0 when the client reset it (a stream
 *   error it found, a field section too large).
 */
struct h2_end {
	int error;
	uint32_t code;
	int retry;
	int refused;
	int by_peer;
};

/*
 * What the session tells its caller about the streams, during
 * h2_session_receive.  context is the one given to h2_session_create;
 * stream is the value given to h2_session_submit for the stream.  None of
 * the calls may use the session (see the top of this file).
 *
 * field: one field of a section of the response, in order, after the
 *   checks of RFC 9113 8 (h2-fields.h) have passed for it, pseudo-header
 *   fields included (:status comes first in a header section).  A later
 *   field of the same section may still make the response malformed; the
 *   stream then ends with EPROTO instead of section_end.  The field's
 *   views are valid only during the call.
 * section_end: the section is complete (every field given and the whole
 *   section checked); end_stream is 1 when it also ends the response (a
 *   final response without content, or the trailers; the content-length
 *   check of h2_session_receive's HEADERS rules has passed).
 * data: content octets, in order (size may be 0 when only end_stream is
 *   given); end_stream is 1 with the last of them.  The octets are valid
 *   only during the call.  The session counts, per stream, the octets it
 *   gave to data calls and that h2_session_consume has not yet returned
 *   (the octets owed); while the stream is open the credit comes back when
 *   the caller calls h2_session_consume for them, and when the stream ends
 *   the session returns the connection's credit of the octets still owed
 *   itself (see closed and h2_session_consume).
 * closed: the stream ended, complete or not (end says how).  Comes exactly
 *   once for every submitted stream, unless the stream was cancelled
 *   (h2_session_cancel) or a call for it returned nonzero; after it no
 *   call names the stream again.  Before it comes the session has dropped
 *   the stream's body (the caller may free it in the call or after) and
 *   returned the connection's credit of the octets still owed for it.  A
 *   response is complete with the frame bearing END_STREAM (RFC 9113
 *   8.1): if the request's body is not all sent by then, the session
 *   drops the rest and queues RST_STREAM CANCEL, and the stream still
 *   ends complete (error 0); a RST_STREAM NO_ERROR from the server after
 *   that falls on a closed stream and changes nothing.
 *
 * field, section_end and data return 0 to go on, or nonzero to reset the
 * stream (RST_STREAM CANCEL): no call for the stream comes after that, not
 * even closed, as with h2_session_cancel.  The octets a data call that
 * returns nonzero was given count as owed, so their connection credit is
 * returned with the rest of the stream's when it ends.
 *
 * The connection's receive credit never leaks: every octet of every DATA
 * payload the session counted against the connection's window comes back
 * exactly once, by one of these ways: the Pad Length octet and the
 * padding when the frame is received; the whole payload of DATA that is
 * discarded (a closed stream) or that raised a stream error (it is not
 * given to the data call) when the frame is received; content given to a
 * data call by h2_session_consume while the stream is open, or by the
 * session when the stream ends (closed, h2_session_cancel, a nonzero
 * return, a stream error, the client's RST_STREAM CANCEL for a section too
 * large).  The stream's own window goes with the stream.  The returned
 * credit goes out as WINDOW_UPDATE of stream 0 as h2_session_consume
 * describes.
 */
struct h2_calls {
	int (*field)(void *context, void *stream, int section, const struct hpack_field *field);
	int (*section_end)(void *context, void *stream, int section, int end_stream);
	int (*data)(void *context, void *stream, const uint8_t *bytes, size_t size, int end_stream);
	void (*closed)(void *context, void *stream, const struct h2_end *end);
};

/*
 * A request to submit (h2_session_submit).  A plain value of the
 * caller's, read during the call.
 *
 * fields: count fields, the request's control data and header section in
 *   the order to send: the four pseudo-header fields first (:method,
 *   :authority, :scheme, :path), then the header fields with lower-case
 *   names; each field's indexing is the encoder's (hpack.h).  Encoded
 *   during the call, so the caller may free them after it.
 * body, body_size: the request's content.  Borrowed: the session reads it
 *   as it sends DATA, until the stream ends (closed) or is cancelled, and
 *   the caller neither changes nor frees it until then.  body may be NULL
 *   when body_size is 0.
 * has_body: 0 sends END_STREAM on the HEADERS frame (no content); 1 sends
 *   the content in DATA frames, the last with END_STREAM (an empty DATA
 *   when body_size is 0).
 * head: 1 for a HEAD request, whose response has no content whatever its
 *   content-length says (RFC 9110 6.4.1); 0 otherwise.
 * priority: the HEADERS frame's priority fields, or NULL for none.
 */
struct h2_submit {
	const struct hpack_field *fields;
	size_t count;
	const uint8_t *body;
	size_t body_size;
	int has_body;
	int head;
	const struct h2_priority_fields *priority;
};

/* A session; h2.c and h2-stream.c define it (h2-private.h). */
struct h2_session;

/* Fills limits with the defaults given at struct h2_limits.  limits: not NULL. */
void h2_limits_default(struct h2_limits *limits);

/*
 * Makes a session and queues the client's connection preface (RFC 9113
 * 3.4): the 24 preface octets, then one SETTINGS frame with, in this
 * order, HEADER_TABLE_SIZE (header_table), ENABLE_PUSH 0,
 * INITIAL_WINDOW_SIZE (stream_window) and MAX_HEADER_LIST_SIZE
 * (header_list), then a WINDOW_UPDATE of stream 0 by connection_window -
 * 65535 (none when that is 0).  The client may then submit at once,
 * without waiting for the server's preface (RFC 9113 3.4).  The buffers a
 * session needs whatever memory is left later are allocated here: the
 * DATA buffer and the GOAWAY buffer of the failure (h2_session_take), the
 * decoder's and the encoder's tables (hpack.h).
 *
 * limits: the limits (copied), or NULL for the defaults.  calls: not NULL,
 * every member not NULL (copied).  context: given to every call.
 * session: not NULL; set to the session, or to NULL on an error.
 * Returns 0; EINVAL (a NULL calls, member or session; a limit outside its
 * range); ENOMEM.  Nothing is left to free on an error.
 */
int h2_session_create(const struct h2_limits *limits, const struct h2_calls *calls, void *context, struct h2_session **session);

/*
 * Frees a session and all it holds (its streams, tables, buffers and
 * queue).  No call is made, closed included: the caller ends its own
 * requests first.  Output not yet taken is lost (the caller takes a
 * GOAWAY first if it wants one sent).  NULL does nothing.
 */
void h2_session_destroy(struct h2_session *session);

/*
 * Takes in octets from the server: a frame may be cut anywhere, and the
 * rest comes in a later call.  Each complete frame is checked and
 * processed in order, the calls are made, and answers are queued (a
 * SETTINGS or PING acknowledgement, WINDOW_UPDATEs for discarded DATA and
 * padding, RST_STREAM for a stream error).
 *
 * The rules, from RFC 9113 (section numbers below are its).  "Connection
 * error X" queues GOAWAY with code X (last stream 0: the server opens no
 * stream) as h2_session_take describes, calls closed for every open
 * stream (error EPROTO, code X, retry 0, by_peer 1) and leaves the
 * session FAILED (5.4.1).  "Stream
 * error X" queues RST_STREAM with code X for the stream, calls closed for
 * it (error EPROTO, code X, by_peer 0) and the connection goes on
 * (5.4.2).  A frame may break several rules; the first in this list that
 * applies decides.
 *
 * Streams.  The client opens odd streams only and push is disabled, so a
 * stream identifier is: 0, the connection; idle when even, or odd and
 * above the highest stream the client opened; open when the client
 * submitted it and it has not ended or been cancelled; closed when odd,
 * at most the highest opened, and not open (5.1, 5.1.1).  The client
 * keeps no record of closed streams.  A frame on a closed stream is the
 * peer's frame sent before it learnt of the end (5.1, 5.4.2, 6.4): it is
 * discarded, except that a field block is still decoded (4.3), DATA still
 * counts against the connection's window and its credit is returned at
 * once (6.9), and the frame counts as one that moves nothing (a field
 * block on a closed stream too, though it is decoded).  (5.1 also
 * allows a connection error STREAM_CLOSED for a stream closed by
 * END_STREAM, and 6.1 a stream error STREAM_CLOSED; discarding is chosen
 * as the simpler of what 5.1 permits for every closed stream.)
 *
 * Every frame:
 *  - a length above H2_FRAME_SIZE_MIN: connection error FRAME_SIZE_ERROR
 *    whatever the type (4.2; 5.4.1 lets a stream error be raised to the
 *    connection, and the payload need not be skipped and counted);
 *  - the first frame from the server not a SETTINGS without ACK:
 *    connection error PROTOCOL_ERROR (3.4);
 *  - while a field block is open (a HEADERS without END_HEADERS and its
 *    CONTINUATIONs so far), any frame but a CONTINUATION of the same
 *    stream: connection error PROTOCOL_ERROR (4.3, 5.5, 6.2, 6.10).
 * DATA (6.1):
 *  - stream 0: connection error PROTOCOL_ERROR; the payload shorter than
 *    its Pad Length octet: connection error FRAME_SIZE_ERROR (4.2); the
 *    padding not shorter than the rest of the payload: connection error
 *    PROTOCOL_ERROR (h2_frame_content);
 *  - the whole payload, Pad Length and padding included, is taken from the
 *    connection's receive window and, on an open stream, the stream's;
 *    beyond the connection's: connection error FLOW_CONTROL_ERROR; beyond
 *    the stream's: stream error FLOW_CONTROL_ERROR (6.9, 6.9.1); the Pad
 *    Length octet and the padding are credited back at once;
 *  - an idle stream: connection error PROTOCOL_ERROR (5.1); a closed one:
 *    discarded as above;
 *  - before the final response's HEADERS, or after the trailers' HEADERS:
 *    stream error PROTOCOL_ERROR (8.1, 8.1.1);
 *  - at least one octet of content in the response to a HEAD request or
 *    in a 204 or 304 response, which have no content (RFC 9110 6.4.1, 9.3.2,
 *    15.3.5, 15.4.5): stream error PROTOCOL_ERROR (8.1.1: a malformed
 *    response); an empty DATA, with END_STREAM or not, is valid;
 *  - more content than the content-length of the final response, or, at
 *    END_STREAM, less: stream error PROTOCOL_ERROR (8.1.1), except for
 *    the response to a HEAD request and a 204 or 304 response, whose
 *    content-length is not compared (8.1.1; RFC 9110 6.4.1);
 *  - a DATA that raises a stream error gives nothing to the data call,
 *    and its whole payload's connection credit is returned at once, as is
 *    the connection credit still owed for the stream;
 *  - else the content goes to the data call; END_STREAM completes the
 *    response.
 * HEADERS (6.2):
 *  - stream 0, an even stream, an idle stream: connection error
 *    PROTOCOL_ERROR (5.1, 5.1.1, 6.2); the payload shorter than the Pad
 *    Length octet and the priority octets its flags announce: connection
 *    error FRAME_SIZE_ERROR (4.2); padding reaching into what precedes the
 *    fragment: connection error PROTOCOL_ERROR (6.2);
 *  - the priority octets are skipped and not read (5.3.2; RFC 9113 drops
 *    RFC 7540's check of a stream depending on itself);
 *  - the fragments of the block, HEADERS and CONTINUATIONs together, above
 *    header_block octets: connection error ENHANCE_YOUR_CALM (10.5);
 *  - at END_HEADERS the block is decoded (hpack_decode_block, list limit
 *    header_list), on a closed stream too; a decoding error: connection
 *    error COMPRESSION_ERROR (4.3); a block that makes the decoder copy
 *    past its limit (EOVERFLOW): connection error ENHANCE_YOUR_CALM
 *    (10.5); a decoded list above header_list: the
 *    stream (if open) ends with RST_STREAM CANCEL and closed with error
 *    EMSGSIZE, by_peer 0 (when that RST_STREAM, an answer, cannot be
 *    queued, the connection ends instead, and closed's error is EPROTO
 *    for output_limit, ENOMEM for memory);
 *  - the section: the first HEADERS of a stream, and every HEADERS while
 *    only interim responses came, is a response section; its :status
 *    100 or 102 to 199 makes it interim (at most 8 may come: the 9th is a
 *    stream error ENHANCE_YOUR_CALM, 10.5), 200 to 599 final, 101 or any
 *    other value a stream error PROTOCOL_ERROR (8.1, 8.6; RFC 9110 15); a
 *    HEADERS after the final one is the trailers;
 *  - the fields are checked as h2_fields_take and h2_fields_finish say
 *    (8.1.1, 8.2, 8.3); a malformed one, an interim HEADERS with
 *    END_STREAM, trailers without END_STREAM, a HEADERS after the
 *    trailers: stream error PROTOCOL_ERROR (8.1);
 *  - a HEADERS with END_STREAM that ends the response (a final response
 *    without content, or the trailers) when the final response gave a
 *    content-length other than the content received (0 for a final
 *    response with END_STREAM): stream error PROTOCOL_ERROR (8.1.1),
 *    except for the response to a HEAD request and a 204 or 304
 *    response, as for DATA.
 * PRIORITY (6.3):
 *  - stream 0: connection error PROTOCOL_ERROR; a length other than 5:
 *    stream error FRAME_SIZE_ERROR on an open stream, connection error
 *    FRAME_SIZE_ERROR on any other (an idle or closed stream cannot be
 *    reset, 6.4, 5.4.2); else ignored on any stream, idle included (5.3.2).
 * RST_STREAM (6.4):
 *  - a length other than 4: connection error FRAME_SIZE_ERROR; stream 0
 *    or an idle stream: connection error PROTOCOL_ERROR; a closed stream:
 *    discarded;
 *  - an open stream ends without a reset sent back (5.4.2): REFUSED_STREAM
 *    with error ECONNRESET, retry 1, refused 1 (8.7); HTTP_1_1_REQUIRED
 *    with error EPROTONOSUPPORT; any other code with error ECONNRESET;
 *    by_peer 1, code the frame's.
 * SETTINGS (6.5):
 *  - a stream other than 0: connection error PROTOCOL_ERROR; a length
 *    that is not a multiple of 6, or an ACK with a payload: connection
 *    error FRAME_SIZE_ERROR;
 *  - an ACK: the client's SETTINGS are in effect;
 *  - else the settings apply in their order (6.5.3): HEADER_TABLE_SIZE to
 *    the encoder (hpack_encoder_set_peer_limit); ENABLE_PUSH other than 0:
 *    connection error PROTOCOL_ERROR (6.5.2: a client receiving 1, or any
 *    value but 0 and 1); MAX_CONCURRENT_STREAMS becomes the limit of open
 *    streams (those open above it go on, 5.1.2); INITIAL_WINDOW_SIZE above
 *    2^31 - 1: connection error FLOW_CONTROL_ERROR (6.5.2), else every
 *    open stream's send window changes by the difference, which may make
 *    it negative (the stream waits) but taking one above 2^31 - 1 is a
 *    connection error FLOW_CONTROL_ERROR (6.9.2); MAX_FRAME_SIZE outside
 *    16384 to 16777215: connection error PROTOCOL_ERROR (6.5.2), else
 *    noted (the client still sends frames of at most H2_FRAME_SIZE_MIN);
 *    MAX_HEADER_LIST_SIZE noted (advisory, 10.5.1: a request is sent
 *    whatever its size); NO_RFC7540_PRIORITIES other than 0 or 1:
 *    connection error PROTOCOL_ERROR (RFC 9218 2.1), else ignored (the
 *    client's priority signals do not depend on it; a change of the value
 *    is not made an error, which RFC 9218 2.1 allows but does not ask);
 *    an unknown identifier is ignored (6.5.2); then the acknowledgement is
 *    queued (6.5.3).
 * PUSH_PROMISE (6.6): connection error PROTOCOL_ERROR, its field block
 *   not decoded (the connection ends): the client disabled push in its
 *   first SETTINGS, which reaches the server before any request a push
 *   could be tied to (6.5.2, 6.6).
 * PING (6.7):
 *  - a length other than 8: connection error FRAME_SIZE_ERROR; a stream
 *    other than 0: connection error PROTOCOL_ERROR;
 *  - without ACK: an ACK with the same 8 octets is queued; with ACK: the
 *    client's PING is answered when the octets are those it sent.
 * GOAWAY (6.8):
 *  - a stream other than 0: connection error PROTOCOL_ERROR; a length
 *    below 8: connection error FRAME_SIZE_ERROR; the debug data is
 *    discarded;
 *  - the session becomes DRAINING; every open stream above the last
 *    stream ends with error ECONNRESET, retry 1, refused 0, by_peer 1,
 *    code the GOAWAY's (the server did not and will not process it), and
 *    no RST_STREAM is sent for it; a later GOAWAY with a higher last
 *    stream keeps the lower one (6.8 forbids the sender to raise it; the
 *    client does not make it an error).
 * WINDOW_UPDATE (6.9):
 *  - a length other than 4: connection error FRAME_SIZE_ERROR; an idle
 *    stream: connection error PROTOCOL_ERROR; a closed stream: discarded
 *    (6.9: never an error);
 *  - an increment of 0: connection error PROTOCOL_ERROR on stream 0,
 *    stream error PROTOCOL_ERROR on an open stream (6.9);
 *  - a send window taken above 2^31 - 1: connection error
 *    FLOW_CONTROL_ERROR on stream 0, stream error FLOW_CONTROL_ERROR on an
 *    open stream (6.9.1).
 * CONTINUATION (6.10): no field block open, or one of another stream:
 *   connection error PROTOCOL_ERROR; else its fragment joins the block.
 * PRIORITY_UPDATE (RFC 9218 7.1): connection error PROTOCOL_ERROR on any
 *   stream (a server must not send it, and a client that receives one
 *   must answer so).
 * An unknown type: discarded (4.1, 5.5).
 *
 * Abuse (10.5).  More than idle_frames frames in a row that move nothing
 * are a connection error ENHANCE_YOUR_CALM.  A frame moves something when
 * it is DATA with at least one octet of content on an open stream, or with
 * END_STREAM on an open stream (an empty one completes the response),
 * completes a field block of an open stream, is the acknowledgement of a
 * SETTINGS or a PING the client waits for, or is a WINDOW_UPDATE that
 * opens the send window of a stream with content left to send, or the
 * connection's while one has; anything else does not (an empty DATA without END_STREAM,
 * PRIORITY, an unknown type, a WINDOW_UPDATE with nothing to send, the
 * server's own PING or SETTINGS, a frame on a closed stream, a field block
 * of a closed stream, which costs the decoding).  Queuing an answer that
 * would take the octets of answers waiting past output_limit (struct
 * h2_limits) is a connection error ENHANCE_YOUR_CALM.
 *
 * session: not FAILED for the octets to count.  bytes: size octets
 * (untrusted; NULL when size is 0).
 * Returns 0; EPROTO (a connection error: the session is FAILED, as above;
 * a later call returns EPROTO and does nothing); ENOMEM (the session is
 * FAILED as for EPROTO, with INTERNAL_ERROR and closed's error ENOMEM);
 * EINVAL for a NULL session, or NULL bytes with a size.
 */
int h2_session_receive(struct h2_session *session, const uint8_t *bytes, size_t size);

/*
 * Copies octets to send to out, at most room, and returns how many (0
 * when there is nothing to send, or room is 0).
 *
 * The output is one FIFO queue of octets -- the preface, SETTINGS, the
 * acknowledgements, WINDOW_UPDATE, the HEADERS and CONTINUATION of each
 * submitted request, RST_STREAM, GOAWAY, in the order they were queued --
 * and the DATA frames, which are made only when the queue is empty: then
 * one DATA frame (at most H2_FRAME_SIZE_MIN octets of content, within
 * the stream's and the connection's send windows, RFC 9113 6.9.1) is made
 * for the next stream with content to send, round robin, in a buffer of
 * H2_FRAME_HEADER + H2_FRAME_SIZE_MIN octets the session allocated when it
 * was made, and given out from there before anything queued later.  So
 * nothing comes between the frames of a field block (RFC 9113 4.3), a
 * RST_STREAM queued after a HEADERS follows it (the server never sees a
 * reset of an idle stream, 5.1), and a SETTINGS acknowledgement precedes
 * every field block encoded after the SETTINGS it acknowledges (RFC 7541
 * 4.2).  A frame may be cut by room; the next call goes on from the same
 * octet.  Octets taken are never given again; none are lost.  A field
 * block queued is never dropped from the queue while the session is not
 * FAILED -- not by h2_session_cancel, a GOAWAY received or sent, or
 * DRAINING -- since the server's decoder must see every block the
 * encoder's table counted (RFC 7541 2.2, RFC 9113 4.3).
 *
 * When the session fails, the frame being given out (one partly taken,
 * from the queue or the DATA buffer) is kept and given out to its end,
 * so that the server reads frames whole; everything queued after it, and
 * every DATA not yet made, is dropped; then comes the GOAWAY of the
 * failure.  That GOAWAY's H2_FRAME_HEADER + 8 octets are a buffer of their
 * own, allocated when the session was made, so the GOAWAY is given even
 * when the failure is ENOMEM.  After it a FAILED session gives nothing.
 *
 * session: not NULL (a FAILED session still gives its GOAWAY).  out:
 * room octets of the caller's (NULL when room is 0).  Cannot fail.
 */
size_t h2_session_take(struct h2_session *session, uint8_t *out, size_t room);

/*
 * Opens a new stream for a request: picks the next odd identifier,
 * encodes the fields at once (hpack_encode_block; the order of the
 * encoder's table is the order of the output, so blocks are queued in
 * the order they are encoded) and queues the HEADERS and CONTINUATION
 * frames, END_STREAM on the HEADERS when the request has no body.  The
 * body is sent later as DATA (h2_session_take).  The encoding is
 * committed (hpack_encoder_commit) only once the frames are queued and
 * the stream recorded; any failure before that rolls it back
 * (hpack_encoder_rollback), so a block never queued never changes the
 * table.
 *
 * session: not NULL.  submit: not NULL, as struct h2_submit describes.
 * stream: the caller's value for the stream, given back in every call
 * for it (any value).  id: not NULL; set to the stream's identifier on
 * success, untouched on an error.
 * Returns 0; EAGAIN (as many streams are open as the limit allows, see
 * h2_session_can_submit: the caller waits for one to close); EPIPE (the
 * session is DRAINING or FAILED, or the identifiers are spent: the caller
 * uses another connection); EINVAL (a NULL argument, or fields that
 * h2_fields_check_request refuses); ENOMEM.  On every error nothing is
 * queued and the encoder's table is as it was.
 * RFC 9113 5.1.1, 6.2, 8.1, 8.3.1.
 */
int h2_session_submit(struct h2_session *session, const struct h2_submit *submit, void *stream, uint32_t *id);

/*
 * Cancels a stream the client no longer wants: queues RST_STREAM CANCEL
 * (after the stream's HEADERS, which may not be sent yet; the HEADERS and
 * CONTINUATIONs stay queued, see h2_session_take), drops the stream's
 * body and its DATA not yet made at once, returns the connection's credit
 * of the octets still owed for the stream (struct h2_calls), and forgets
 * the stream: no call names it again, closed included.  Frames the server
 * sent before it saw the reset are handled as on any closed stream (field
 * blocks decoded, DATA counted and its credit returned, the rest
 * discarded).  An identifier the session does not know, or of a stream
 * already ended, does nothing.  At most one RST_STREAM is sent per stream
 * (RFC 9113 5.4.2).
 * session: not NULL, not inside a call.  id: any value.  Cannot fail:
 * without memory for the RST_STREAM the stream is forgotten all the same
 * and no reset is sent (what the server sends for it is discarded as on
 * any closed stream).
 */
void h2_session_cancel(struct h2_session *session, uint32_t id);

/*
 * Changes an open stream's priority: queues a PRIORITY_UPDATE (RFC 9218
 * 7.1) for it with the priority field's value (after the stream's
 * HEADERS, which may not be sent yet).  The value replaces the one the
 * request's priority field gave (RFC 9218 7: the parameters it leaves out
 * take their defaults), so it holds them all.  An identifier the session
 * does not know, or of a stream already ended, does nothing (RFC 9218 7.1
 * lets the server discard one for a closed stream).
 * session: not NULL, not inside a call.  id: any value.  value: length
 * octets, as h2_frame_write_priority_update takes them.
 * Returns 0 (queued, or nothing to do); EINVAL (a value
 * h2_frame_write_priority_update refuses); ENOMEM (nothing queued; the
 * stream keeps the priority it had).
 */
int h2_session_priority_update(struct h2_session *session, uint32_t id, const uint8_t *value, size_t length);

/*
 * Returns receive credit: the caller has taken bytes octets of a stream's
 * content (given by the data call).  The stream's and the connection's
 * receive windows grow by them, and a WINDOW_UPDATE is queued for a
 * window once the credit owed to it passes half of its size (RFC 9113
 * 6.9; 6.9.1 asks the receiver not to send tiny increments).  The padding
 * and the Pad Length octet of DATA, DATA discarded on a closed stream or
 * raising a stream error, and the octets still owed for a stream when it
 * ends, the session returns itself (struct h2_calls); the caller counts
 * only content of a stream still open.  For an identifier the session
 * does not know (a stream that ended, whose credit the session has
 * returned) nothing is done.  Credit beyond the octets owed for the stream
 * is ignored.
 * session: not NULL, not inside a call.  Cannot fail: a WINDOW_UPDATE is
 * queued even past output_limit (the credit is owed), and without memory
 * for it the credit stays owed and goes out with the next
 * h2_session_consume or h2_session_receive that can queue it.
 */
void h2_session_consume(struct h2_session *session, uint32_t id, size_t bytes);

/*
 * Queues a PING with 8 octets of the session's choice (RFC 9113 6.7) to
 * learn whether the connection is alive, unless one is already waiting
 * for its answer (then nothing is queued).  h2_session_ping_answered tells
 * when the answer came.
 * session: not NULL.
 * Returns 0; EPIPE (the session is FAILED); ENOMEM; EINVAL (NULL).
 */
int h2_session_ping(struct h2_session *session);

/*
 * Starts the graceful end of the connection: queues GOAWAY (last stream
 * 0, code) unless the client already sent one, and makes the session
 * DRAINING (no new stream; the open ones go on).  The caller sends
 * GOAWAY before closing a connection it no longer needs, also after the
 * server's GOAWAY (RFC 9113 6.8, 9.1).  A FAILED session is left as it is.
 * session: not NULL.  code: an error code (H2_NO_ERROR for a plain end).
 * Cannot fail (without memory for the frame the session is still
 * DRAINING; nothing is queued).
 */
void h2_session_shutdown(struct h2_session *session, uint32_t code);

/* The session's state: H2_SESSION_OPEN, H2_SESSION_DRAINING or H2_SESSION_FAILED.  session: not NULL. */
int h2_session_state(const struct h2_session *session);

/*
 * Tells whether h2_session_submit would open a stream now: 1 when the
 * session is OPEN, fewer streams are open than the limit (before the
 * server's first SETTINGS the smaller of max_streams and initial_streams,
 * after it the smaller of max_streams and the server's
 * SETTINGS_MAX_CONCURRENT_STREAMS, RFC 9113 5.1.2), and an identifier is
 * left; 0 otherwise.  It can turn from 0 to 1 in h2_session_receive
 * (a stream ends, the server raises its limit), so the caller asks again
 * after each receive.  session: not NULL.
 */
int h2_session_can_submit(const struct h2_session *session);

/* Tells whether h2_session_take would give octets now (1) or not (0).  session: not NULL. */
int h2_session_has_output(const struct h2_session *session);

/* Tells whether the server's connection preface (its first SETTINGS) has come (1) or not (0).  session: not NULL. */
int h2_session_heard_settings(const struct h2_session *session);

/*
 * The octets a stream has moved so far: DATA content sent, and HEADERS
 * fragments and DATA payload received.  It only grows; the loader's
 * timeout of a request watches it move.  0 for an identifier the session
 * does not know.  session: not NULL.
 */
uint64_t h2_session_progress(const struct h2_session *session, uint32_t id);

/*
 * The octets of a stream's request body that DATA frames made so far (the
 * frames are made as the connection takes them).  It only grows.  0 for an
 * identifier that is not an open stream.  session: not NULL.
 */
size_t h2_session_body_sent(const struct h2_session *session, uint32_t id);

/* Tells whether the answer to the last PING has come (1), or a PING still waits or none was sent (0).  session: not NULL. */
int h2_session_ping_answered(const struct h2_session *session);

/*
 * The HTTP/2 error code of the connection's failure or end: that of the
 * GOAWAY the client sent for a connection error, else that of the last
 * GOAWAY received, else H2_NO_ERROR.  session: not NULL.
 */
uint32_t h2_session_error(const struct h2_session *session);

/* The number of open streams (submitted, not yet closed or cancelled).  session: not NULL. */
size_t h2_session_streams(const struct h2_session *session);

/*
 * The octets of memory the session holds now (its struct, streams,
 * tables, buffers, queue), for the tests and the fuzzer to check against
 * the limits.  session: not NULL.
 */
size_t h2_session_memory(const struct h2_session *session);

#endif
