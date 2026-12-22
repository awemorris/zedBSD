/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The translation between the HTTP/1.1 form the rest of the loader keeps
 * and the fields of HTTP/2 (RFC 9113 8).
 *
 * A request is written once, as HTTP/1.1 text, by the one function that
 * knows its rules (net_http_request_text_send: cookies, the user agent,
 * the client hints, Accept, a script's headers); h2_request_from_text
 * turns that text into the fields of an HTTP/2 request.  A response is
 * turned back into the HTTP/1.1 octets the parser, the recording and the
 * replay read (net_http_parse_response), field by field as the session
 * gives them.
 *
 * Nothing here keeps state outside the caller's structs.  The request
 * text is the engine's own; the response fields come from the server but
 * have passed the checks of h2-fields.h before they get here.
 */

#ifndef KEILAND_BROWSER_NET_H2_MESSAGE_H
#define KEILAND_BROWSER_NET_H2_MESSAGE_H

#include "base/base.h"
#include "net/hpack.h"
#include "net/h2-frame.h"

#include <stddef.h>
#include <stdint.h>

/* The most fields one request may have: more is taken as a malformed text (EINVAL). */
#define H2_REQUEST_FIELDS_MAX	256U

/*
 * The largest urgency of RFC 9218 (4.1): 0 is the most urgent, 7 the
 * least.
 * Value referenced: RFC 9218 section 4.1 (the urgency parameter).
 */
#define H2_URGENCY_MAX		7U

/*
 * The fields of one request, made from its HTTP/1.1 text.
 *
 * fields is an array of capacity fields (malloc'd), count of them used,
 * in the order to send: the four pseudo-header fields, then the header
 * fields.  Their names and values point into storage (the request's own
 * copy of every name, lower-cased, and value), and stay valid until the
 * next function that changes the request (each such function points them
 * again after storage grows).  body and body_size are the octets after
 * the text's empty line, a view into the text (not copied); has_body is
 * set when the text has a Content-Length line; head when the method is
 * HEAD.  All of it is the caller's struct; h2_request_release frees
 * fields and storage and leaves it all zero, which is also the state a
 * request must be in before h2_request_from_text.
 */
struct h2_request {
	struct hpack_field *fields;
	size_t count;
	size_t capacity;
	struct wb_buffer storage;
	const uint8_t *body;
	size_t body_size;
	int has_body;
	int head;
};

/*
 * Makes the fields of a request from the text net_http_request_text_send
 * wrote: the request line "METHOD target HTTP/1.1" CR LF, header lines
 * "Name: value" CR LF, an empty line CR LF, then the body.
 *
 * The fields, in order (the order other browsers send):
 *  - :method, the method (HPACK_INDEX);
 *  - :authority, the Host line's value (HPACK_INDEX; RFC 9113 8.3.1: it
 *    replaces Host);
 *  - :scheme, scheme (HPACK_INDEX);
 *  - :path, the target (HPACK_NO_INDEX);
 *  - each header line in its order, the name lower-cased (RFC 9113 8.2)
 *    and the value without the white space around it, except Host,
 *    Connection, Keep-Alive, Proxy-Connection, Transfer-Encoding, Upgrade
 *    and a TE whose value is not "trailers" (RFC 9113 8.2.2).  A Cookie
 *    line stays one field (RFC 9113 8.2.3 allows splitting it; the client
 *    does not).
 * The indexing of each header field (RFC 7541 6.2, 7.1):
 *  - HPACK_INDEX for user-agent, accept, accept-language,
 *    accept-encoding, sec-ch-ua, sec-ch-ua-mobile, sec-ch-ua-platform and
 *    priority: values close to fixed, which a page cannot choose;
 *  - cookie: HPACK_INDEX when its value is 20 octets or longer (a long
 *    value repeats and gains from the table), HPACK_NEVER_INDEX when
 *    shorter (a short value is easy to guess, RFC 7541 7.1.3);
 *  - HPACK_NEVER_INDEX for authorization and proxy-authorization (RFC 7541
 *    7.1.3);
 *  - HPACK_NO_INDEX for every other field (a field whose value a page's
 *    script can choose is kept out of the table that holds the secrets,
 *    RFC 7541 7.1).
 * Names are compared without regard to case.
 *
 * text: the request's text (not NULL; NUL-terminated or not, length
 * octets are read).  It must outlive the request's use: body points into
 * it.  scheme: "https" (or "http"), not NULL, a valid scheme.  request:
 * all zero or released; filled on success, all zero on an error.
 *
 * Returns 0; EINVAL (a malformed text: no request line or no "HTTP/1.1"
 * at its end, an empty method or target, a header line without a colon,
 * a name that is not a token, a line ending in a bare CR or LF instead of
 * CR LF, a value holding a NUL or a CR, a line starting with white space
 * (a folded line), no Host line or two of them, no empty line, more than
 * H2_REQUEST_FIELDS_MAX fields; a Content-Length line whose value is not
 * one or more ASCII digits, two Content-Length lines, a Content-Length
 * that differs from the number of octets after the empty line, or octets
 * after the empty line without a Content-Length line: what would go out
 * is a malformed request, RFC 9113 8.1.1); ENOMEM.
 */
int h2_request_from_text(const struct wb_buffer *text, const char *scheme, struct h2_request *request);

/*
 * Adds the request's priority: the priority field of RFC 9218 (4, 5) at
 * the end of the fields, "u=N" with ", i" when incremental (the
 * parameters that equal the defaults, u=3 and no i, are still written for
 * u: "u=3"), HPACK_INDEX; and the priority fields of the HEADERS frame
 * that other browsers send, which flags receives: exclusive 1, dependency
 * 0, and the weight from the urgency (0: 256, 1: 220, 2: 183, 3: 147, 4
 * and above: 110), as wire_weight (the weight less one).
 *
 * request: made by h2_request_from_text, without a priority field yet.
 * urgency: 0 to H2_URGENCY_MAX.  incremental: 0 or 1.  flags: not NULL,
 * written on success only.
 * Returns 0; EINVAL (an urgency above H2_URGENCY_MAX, a NULL argument, a
 * request that already has H2_REQUEST_FIELDS_MAX fields); ENOMEM (the
 * request as it was).
 */
int h2_request_priority(struct h2_request *request, unsigned urgency, int incremental, struct h2_priority_fields *flags);

/*
 * Writes the priority field's value of RFC 9218 (4, 5) that
 * h2_request_priority adds: "u=N", with ", i" when incremental.
 * urgency: 0 to H2_URGENCY_MAX.  incremental: 0 or 1.  value: room for
 * H2_PRIORITY_VALUE_MAX octets.  Returns the octets written (3 or 6).
 */
size_t h2_priority_value(unsigned urgency, int incremental, uint8_t *value);

/*
 * Frees what a request holds (fields and storage) and leaves it all zero;
 * body is a view and is not freed.  request: not NULL; one released or
 * all zero is fine (calling it twice is harmless).
 */
void h2_request_release(struct h2_request *request);

/*
 * The response's HTTP/1.1 form, built in raw (the octets
 * net_http_parse_response, the recording and the replay read) as the
 * session gives the final response: the status line, a line for each
 * field of the final section, the empty line, then the content as it
 * comes (appended by the caller).  The interim responses and the trailers
 * are not written.  The fields have passed h2-fields.h (no CR, LF or NUL
 * in a name or a value, no transfer-encoding), so the lines cannot be
 * confused with one another or with the framing; a response without
 * content-length gets none (the parser then takes the rest as the body).
 * raw: the caller's buffer, not NULL.  Each function returns 0, or ENOMEM
 * with raw cut back to its length at the call.
 */

/*
 * Appends the status line "HTTP/1.1 NNN" CR LF: the three digits of
 * status, with no reason phrase and no space after them (the parser reads
 * the 12 octets "HTTP/1.x NNN").  status: 100 to 999 (EINVAL else).
 */
int h2_response_status(struct wb_buffer *raw, int status);

/*
 * Appends the line "name: value" CR LF of one field.  A pseudo-header
 * field (a name starting with a colon) is not written (returns 0).
 * field: not NULL, checked by h2-fields.h (EINVAL for a NULL field).
 */
int h2_response_field(struct wb_buffer *raw, const struct hpack_field *field);

/* Appends the empty line CR LF that ends the header lines. */
int h2_response_end_headers(struct wb_buffer *raw);

#endif
