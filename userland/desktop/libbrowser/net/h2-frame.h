/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The frames of HTTP/2 (RFC 9113 4.1, 6): the constants of the protocol,
 * the reading of a frame's header and of its padded content, and the
 * writers that append whole frames to a byte buffer.
 *
 * The codec knows the layout of the frames only.  Which frame may come
 * when, and which violation is an error of the stream or of the
 * connection, is the session's (h2.h).  Nothing here keeps state, so every
 * function may be called from any thread on its own data.
 *
 * Integers on the wire are big-endian (network order, RFC 9113 4.1).
 * Stream identifiers are 31 bits; a reader clears the reserved bit above
 * them and a writer sends it as 0.
 */

#ifndef KEILAND_BROWSER_NET_H2_FRAME_H
#define KEILAND_BROWSER_NET_H2_FRAME_H

#include "base/base.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The octets of a frame's header (RFC 9113 4.1).
 * Value referenced: RFC 9113 section 4.1 (the frame layout).
 */
#define H2_FRAME_HEADER		9U

/*
 * The client connection preface (RFC 9113 3.4), 24 octets, sent before
 * the client's first SETTINGS.
 * Values referenced: RFC 9113 section 3.4 (the connection preface).
 */
#define H2_PREFACE		"PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
#define H2_PREFACE_LENGTH	24U

/*
 * Frame types (RFC 9113 6).
 * Values referenced: RFC 9113 sections 6.1 to 6.10 and 11.2 (the frame
 * types).
 */
#define H2_DATA			0x0U
#define H2_HEADERS		0x1U
#define H2_PRIORITY		0x2U
#define H2_RST_STREAM		0x3U
#define H2_SETTINGS		0x4U
#define H2_PUSH_PROMISE		0x5U
#define H2_PING			0x6U
#define H2_GOAWAY		0x7U
#define H2_WINDOW_UPDATE	0x8U
#define H2_CONTINUATION		0x9U

/*
 * The PRIORITY_UPDATE frame of RFC 9218, which only a client sends: the
 * client sends it on stream 0 to change an open stream's priority, and
 * receiving one is a connection error (h2.h).
 * Value referenced: RFC 9218 section 7.1 (the frame type).
 */
#define H2_PRIORITY_UPDATE	0x10U

/* The longest priority field value the client writes ("u=N, i"), with room to spare. */
#define H2_PRIORITY_VALUE_MAX	16U

/*
 * Flags (RFC 9113 6); a flag's meaning is the frame type's, and the bits
 * not defined for a type are ignored.
 * Values referenced: RFC 9113 sections 6.1 to 6.10 (the flags of each
 * frame).
 */
#define H2_FLAG_END_STREAM	0x01U	/* DATA, HEADERS */
#define H2_FLAG_ACK		0x01U	/* SETTINGS, PING */
#define H2_FLAG_END_HEADERS	0x04U	/* HEADERS, PUSH_PROMISE, CONTINUATION */
#define H2_FLAG_PADDED		0x08U	/* DATA, HEADERS, PUSH_PROMISE */
#define H2_FLAG_PRIORITY	0x20U	/* HEADERS */

/*
 * Error codes (RFC 9113 7); a code not listed here is taken as
 * H2_INTERNAL_ERROR.
 * Values referenced: RFC 9113 section 7 (the error codes).
 */
#define H2_NO_ERROR		0x0U
#define H2_PROTOCOL_ERROR	0x1U
#define H2_INTERNAL_ERROR	0x2U
#define H2_FLOW_CONTROL_ERROR	0x3U
#define H2_SETTINGS_TIMEOUT	0x4U
#define H2_STREAM_CLOSED	0x5U
#define H2_FRAME_SIZE_ERROR	0x6U
#define H2_REFUSED_STREAM	0x7U
#define H2_CANCEL		0x8U
#define H2_COMPRESSION_ERROR	0x9U
#define H2_CONNECT_ERROR	0xaU
#define H2_ENHANCE_YOUR_CALM	0xbU
#define H2_INADEQUATE_SECURITY	0xcU
#define H2_HTTP_1_1_REQUIRED	0xdU

/*
 * Setting identifiers (RFC 9113 6.5.2; RFC 9218 2.1 for 0x9); an unknown
 * identifier is ignored.
 * Values referenced: RFC 9113 section 6.5.2 (the defined settings) and RFC
 * 9218 section 2.1 (SETTINGS_NO_RFC7540_PRIORITIES).
 */
#define H2_SETTINGS_HEADER_TABLE_SIZE		0x1U
#define H2_SETTINGS_ENABLE_PUSH			0x2U
#define H2_SETTINGS_MAX_CONCURRENT_STREAMS	0x3U
#define H2_SETTINGS_INITIAL_WINDOW_SIZE		0x4U
#define H2_SETTINGS_MAX_FRAME_SIZE		0x5U
#define H2_SETTINGS_MAX_HEADER_LIST_SIZE	0x6U
#define H2_SETTINGS_NO_RFC7540_PRIORITIES	0x9U

/*
 * The octets of one setting in a SETTINGS frame: a 16-bit identifier and
 * a 32-bit value (RFC 9113 6.5.1).
 * Value referenced: RFC 9113 section 6.5.1 (the SETTINGS format).
 */
#define H2_SETTING_SIZE		6U

/*
 * The initial flow-control window of a stream and of the connection, in
 * octets (RFC 9113 6.9.2).
 * Value referenced: RFC 9113 sections 6.5.2 and 6.9.2 (the initial window
 * size).
 */
#define H2_DEFAULT_WINDOW	65535U

/*
 * The largest flow-control window, and the largest WINDOW_UPDATE
 * increment (RFC 9113 6.9, 6.9.1).
 * Value referenced: RFC 9113 sections 6.9 and 6.9.1 (2^31 - 1).
 */
#define H2_WINDOW_MAX		0x7fffffffU

/*
 * The default and least SETTINGS_MAX_FRAME_SIZE, and the payload every
 * endpoint accepts (RFC 9113 4.2, 6.5.2).
 * Value referenced: RFC 9113 sections 4.2 and 6.5.2 (2^14).
 */
#define H2_FRAME_SIZE_MIN	16384U

/*
 * The largest SETTINGS_MAX_FRAME_SIZE (2^24 - 1, RFC 9113 4.2, 6.5.2).
 * Value referenced: RFC 9113 sections 4.2 and 6.5.2.
 */
#define H2_FRAME_SIZE_MAX	16777215U

/*
 * The largest stream identifier (2^31 - 1, RFC 9113 5.1.1).
 * Value referenced: RFC 9113 sections 4.1 and 5.1.1 (31-bit identifiers).
 */
#define H2_STREAM_MAX		0x7fffffffU

/*
 * The octets of the priority fields of HEADERS with the PRIORITY flag:
 * the exclusive bit, the dependency, the weight (RFC 9113 6.2).
 * Value referenced: RFC 9113 section 6.2 (the HEADERS frame format).
 */
#define H2_PRIORITY_SIZE	5U

/*
 * The octets of a PING frame's payload (RFC 9113 6.7).
 * Value referenced: RFC 9113 section 6.7.
 */
#define H2_PING_SIZE		8U

/*
 * The header of one frame, as read from its first 9 octets.
 *
 * length is the payload's length in octets (24 bits, 0 to 16777215);
 * type and flags are as on the wire (any value: an unknown type is the
 * session's to discard); stream is the stream identifier with the
 * reserved bit cleared (0 to H2_STREAM_MAX).  A plain value, filled by
 * h2_frame_read_header and read by the session.
 */
struct h2_frame_header {
	uint32_t length;
	uint8_t type;
	uint8_t flags;
	uint32_t stream;
};

/*
 * The priority fields of a HEADERS frame (RFC 9113 6.2, deprecated by
 * 5.3.2; the client sends them only to resemble other browsers).
 * exclusive is 0 or 1; dependency a stream identifier (0 to
 * H2_STREAM_MAX, 0 for the root); wire_weight the weight less one, as the
 * frame carries it (0 to 255 for weights 1 to 256).  A plain value of the
 * caller's.
 */
struct h2_priority_fields {
	int exclusive;
	uint32_t dependency;
	uint8_t wire_weight;
};

/*
 * Reads a frame's header from its first H2_FRAME_HEADER octets (RFC 9113
 * 4.1) into header, clearing the reserved bit of the stream identifier.
 * bytes and header: not NULL.  Any octets are a valid header (the checks
 * of the length and the stream are the session's); cannot fail.
 */
void h2_frame_read_header(const uint8_t bytes[H2_FRAME_HEADER], struct h2_frame_header *header);

/*
 * Writes a frame's header into the first H2_FRAME_HEADER octets of bytes
 * (RFC 9113 4.1), the reserved bit 0.  header: length at most
 * H2_FRAME_SIZE_MAX and stream at most H2_STREAM_MAX (larger values are
 * cut to 24 and 31 bits).  bytes and header: not NULL.  Cannot fail.  The
 * session uses it to make a DATA frame in place.
 */
void h2_frame_put_header(uint8_t bytes[H2_FRAME_HEADER], const struct h2_frame_header *header);

/* Reads a 32-bit big-endian value (an error code, a setting's value). bytes: 4 octets, not NULL. */
uint32_t h2_frame_read_u32(const uint8_t bytes[4]);

/* Reads a 31-bit big-endian value with the reserved bit above it cleared (a stream identifier, a window increment). bytes: 4 octets, not NULL. */
uint32_t h2_frame_read_u31(const uint8_t bytes[4]);

/*
 * Finds the content of a DATA or HEADERS frame's payload: what is left
 * after the fields before it (the Pad Length octet when the PADDED flag is
 * set, then for HEADERS with the PRIORITY flag the H2_PRIORITY_SIZE
 * priority octets, which are skipped and not read) and before the padding
 * (RFC 9113 6.1, 6.2).  For any other type, and for the flags a type does
 * not define, the content is the whole payload.
 *
 * header: the frame's header (header->length octets of payload).
 * payload: those octets (NULL when the length is 0); untrusted.  content
 * and size: not NULL; set to the content (a view into payload) and its
 * length on success, to NULL and 0 on an error.
 *
 * Returns 0; H2_FRAME_SIZE_ERROR when the payload is shorter than the
 * fields before the content (RFC 9113 4.2: "too small to contain
 * mandatory frame data"); H2_PROTOCOL_ERROR when the padding is longer
 * than what is left after those fields.  For DATA and for HEADERS without
 * the PRIORITY flag the second is exactly RFC 9113 6.1 and 6.2's "the
 * padding is the length of the frame payload or greater" (a Pad Length of
 * length - 1 leaves an empty content and is valid); for HEADERS with the
 * PRIORITY flag the padding may not reach into the priority octets either.
 * HTTP/2 makes both errors connection errors for HEADERS (RFC 9113 4.2);
 * the session also makes them connection errors for DATA (RFC 9113 5.4.1
 * allows it).  Never reads past header->length octets of payload.
 */
uint32_t h2_frame_content(const struct h2_frame_header *header, const uint8_t *payload, const uint8_t **content, size_t *size);

/*
 * The writers.  Each appends one whole frame (or, for h2_frame_write_headers,
 * one HEADERS and its CONTINUATIONs) to out, the caller's buffer.  Each
 * returns 0; ENOMEM with out cut back to its length at the call (no part
 * of a frame is left); EINVAL with out unchanged when an argument is
 * outside the range its comment gives.  out: not NULL.  None sets the
 * PADDED flag: the client sends no padding.
 */

/*
 * A SETTINGS frame without the ACK flag on stream 0 (RFC 9113 6.5): count
 * settings, each ids[i] (16 bits) and values[i] (32 bits) in order (RFC
 * 9113 6.5.3: the receiver applies them in order).  ids and values: count
 * entries each (NULL when count is 0: an empty SETTINGS).  count: at most
 * H2_FRAME_SIZE_MIN / H2_SETTING_SIZE (2730), so the frame fits every
 * peer.
 */
int h2_frame_write_settings(struct wb_buffer *out, const uint16_t *ids, const uint32_t *values, size_t count);

/* A SETTINGS frame with the ACK flag and no payload on stream 0 (RFC 9113 6.5, 6.5.3). */
int h2_frame_write_settings_ack(struct wb_buffer *out);

/* A PING frame on stream 0 (RFC 9113 6.7): ack 1 sets the ACK flag (an answer), 0 not; opaque: H2_PING_SIZE octets, not NULL. */
int h2_frame_write_ping(struct wb_buffer *out, int ack, const uint8_t opaque[H2_PING_SIZE]);

/*
 * A GOAWAY frame on stream 0 without debug data (RFC 9113 6.8): the last
 * peer-initiated stream (0 to H2_STREAM_MAX; a client has none, so 0) and
 * the error code (any 32-bit value).
 */
int h2_frame_write_goaway(struct wb_buffer *out, uint32_t last_stream, uint32_t code);

/* A RST_STREAM frame (RFC 9113 6.4): stream 1 to H2_STREAM_MAX, code any 32-bit value. */
int h2_frame_write_rst_stream(struct wb_buffer *out, uint32_t stream, uint32_t code);

/*
 * A PRIORITY_UPDATE frame (RFC 9218 7.1) on stream 0: the 31-bit
 * Prioritized Stream ID, then the priority field's value as it would be
 * written in the priority header field (RFC 9218 4, 5).  prioritized: 1
 * to H2_STREAM_MAX.  value: length octets, 1 to H2_PRIORITY_VALUE_MAX,
 * visible ASCII and spaces only (not checked further).
 */
int h2_frame_write_priority_update(struct wb_buffer *out, uint32_t prioritized, const uint8_t *value, size_t length);

/*
 * A WINDOW_UPDATE frame (RFC 9113 6.9): stream 0 (the connection) to
 * H2_STREAM_MAX, increment 1 to H2_WINDOW_MAX.
 */
int h2_frame_write_window_update(struct wb_buffer *out, uint32_t stream, uint32_t increment);

/*
 * One field block as a HEADERS frame and as many CONTINUATION frames as
 * it needs (RFC 9113 4.3, 6.2, 6.10), back to back: each frame's payload
 * at most max_frame octets, the HEADERS one holding the priority fields
 * first when priority is not NULL (the PRIORITY flag), END_HEADERS on the
 * last frame of the sequence and END_STREAM (when end_stream is 1) on the
 * HEADERS frame (RFC 9113 6.2: CONTINUATIONs belong to it).  The block is
 * split where a frame's payload reaches max_frame octets, never anywhere
 * else: with priority fields the HEADERS frame's fragment is at most
 * max_frame - H2_PRIORITY_SIZE octets, each CONTINUATION's at most
 * max_frame.  A block that fits is one HEADERS frame; an empty block is
 * one HEADERS frame with END_HEADERS.
 *
 * stream: 1 to H2_STREAM_MAX.  end_stream: 0 or 1.  priority: NULL for
 * none, else exclusive 0 or 1 and dependency at most H2_STREAM_MAX.
 * block: size octets (NULL when size is 0), already encoded (hpack.h).
 * max_frame: H2_FRAME_SIZE_MIN to H2_FRAME_SIZE_MAX (the peer's
 * SETTINGS_MAX_FRAME_SIZE, or less).
 */
int h2_frame_write_headers(struct wb_buffer *out, uint32_t stream, int end_stream, const struct h2_priority_fields *priority,
    const uint8_t *block, size_t size, size_t max_frame);

/*
 * A DATA frame (RFC 9113 6.1): stream 1 to H2_STREAM_MAX, END_STREAM when
 * end_stream is 1, size octets of bytes (NULL when size is 0; an empty
 * DATA with END_STREAM ends a body).  size: at most H2_FRAME_SIZE_MAX; the
 * caller keeps it within the peer's SETTINGS_MAX_FRAME_SIZE and the
 * flow-control windows (RFC 9113 6.9.1).
 */
int h2_frame_write_data(struct wb_buffer *out, uint32_t stream, int end_stream, const uint8_t *bytes, size_t size);

#endif
