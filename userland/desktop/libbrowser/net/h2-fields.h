/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The checks HTTP/2 puts on the fields of a message (RFC 9113 8.1.1,
 * 8.2, 8.3): what makes a response's field section malformed, as the
 * fields come one by one from the decoder, and what a request the client
 * sends must hold.
 *
 * A malformed response is a stream error of type PROTOCOL_ERROR (RFC 9113
 * 8.1.1); deciding that is the session's, which asks these functions.  The
 * checks also make the fields safe to write back as HTTP/1.1 header lines
 * (h2-message.h): no name or value holds a CR, an LF or a NUL, and no
 * field carries the framing of HTTP/1.1 (transfer-encoding).
 *
 * The functions keep no state outside the caller's struct h2_fields, and
 * read the fields' octets only within their lengths; the octets are
 * untrusted.
 */

#ifndef KEILAND_BROWSER_NET_H2_FIELDS_H
#define KEILAND_BROWSER_NET_H2_FIELDS_H

#include "net/hpack.h"

#include <stddef.h>
#include <stdint.h>

/* Which field section a struct h2_fields checks (h2_fields_start). */
#define H2_FIELDS_RESPONSE	1	/* a response's header section, interim (1xx) or final: :status, then regular fields */
#define H2_FIELDS_TRAILERS	2	/* a trailer section: regular fields only (RFC 9113 8.1) */

/*
 * The largest content-length a response may give (2^62 - 1 octets), a
 * limit of this implementation: RFC 9110 8.6 takes every non-negative
 * value as valid and asks a recipient to guard against overflow, so a
 * larger value, or more digits than it has, is taken as malformed rather
 * than computed, the overflow it would cause being refused.
 */
#define H2_CONTENT_LENGTH_MAX	((uint64_t)0x3fffffffffffffffU)

/*
 * The state of the check of one field section while its fields come in.
 *
 * kind is H2_FIELDS_RESPONSE or H2_FIELDS_TRAILERS.  regular_seen is set
 * by the first regular field (a pseudo-header field may no longer come,
 * RFC 9113 8.3).  status is the value of :status (100 to 999 as three
 * digits), or 0 before it came.  content_length_seen is set by the first
 * content-length field, and content_length is its value; another
 * content-length must give the same value.  The caller's; written only by
 * h2_fields_start and h2_fields_take, read by the caller after
 * h2_fields_finish.
 */
struct h2_fields {
	int kind;
	int regular_seen;
	int status;
	int content_length_seen;
	uint64_t content_length;
};

/*
 * Starts the check of one field section of a response: kind is
 * H2_FIELDS_RESPONSE or H2_FIELDS_TRAILERS (another value is taken as
 * H2_FIELDS_RESPONSE).  fields: not NULL.  Cannot fail.
 */
void h2_fields_start(struct h2_fields *fields, int kind);

/*
 * Checks one field of the section being checked and records what the
 * section needs (:status, content-length).  A field is malformed (RFC
 * 9113 8.1.1) when:
 *  - its name is empty, or holds an octet 0x00 to 0x20, 'A' to 'Z', or
 *    0x7f to 0xff, or a colon anywhere but as the first octet (8.2.1);
 *  - its value holds a NUL, a CR or an LF, or starts or ends with a SP or
 *    an HTAB (8.2.1);
 *  - it is a pseudo-header field (a name starting with a colon) that is
 *    not :status, or comes in a trailer section, or after a regular
 *    field, or is :status a second time (8.1, 8.3, 8.3.2);
 *  - it is :status whose value is not exactly three ASCII digits, the first
 *    of them 1 to 9 (RFC 9110 15: 100 to 599 are the valid codes; which
 *    of the three-digit values the session accepts is its own check);
 *  - it is a connection-specific field: connection, proxy-connection,
 *    keep-alive, transfer-encoding or upgrade, or te with a value other
 *    than exactly "trailers" (8.2.2 allows te in a request only, with that
 *    value; a response's "te: trailers" is let through as harmless, and
 *    any other te is malformed);
 *  - in a header section, it is content-length whose value is not one to
 *    19 ASCII digits, or is above H2_CONTENT_LENGTH_MAX, or differs from
 *    an earlier content-length of the section (8.1.1; RFC 9110 8.6).
 *    RFC 9110 8.6 lets a recipient either refuse or accept both a repeated
 *    field and a list of equal values; this check accepts the repeated
 *    field with the same value (what an intermediary that joins responses
 *    makes) and refuses a list such as "42, 42" in one value
 *    (h2_fields_content_length), which HTTP/2 has no reason to carry.
 *    A content-length in a trailer section is checked as any field and
 *    not recorded.
 * Names are compared as octets (they are lower case once valid).
 *
 * fields: started.  field: not NULL; its views as hpack.h describes
 * (untrusted octets).
 * Returns 0 (the field is valid and recorded); EPROTO (malformed: the
 * state is then meaningless and the stream is reset); EINVAL for a NULL
 * argument.
 */
int h2_fields_take(struct h2_fields *fields, const struct hpack_field *field);

/*
 * Checks the end of a section: a header section without :status is
 * malformed (RFC 9113 8.3.2).  fields: started, every field taken.
 * Returns 0 or EPROTO.  Cannot fail otherwise.
 */
int h2_fields_finish(const struct h2_fields *fields);

/*
 * Checks the fields of a request the client is about to send (the
 * session's submit), so that what it sends is well formed (RFC 9113 8.2,
 * 8.3.1).  Valid when:
 *  - the first four fields are the pseudo-header fields :method,
 *    :authority, :scheme and :path, each once, in any order among the
 *    four (the client sends them in that order), each value non-empty;
 *    no other field is a pseudo-header field;
 *  - every other name is a token of RFC 9110 5.1 (5.6.2: tchar) with no
 *    upper-case letter;
 *  - every value holds no NUL, CR or LF, and does not start or end with a
 *    SP or an HTAB (RFC 9113 8.2.1);
 *  - no field is connection, proxy-connection, keep-alive,
 *    transfer-encoding, upgrade or host (8.2.2; :authority replaces host,
 *    8.3.1), and a te field is exactly "trailers" (8.2.2).
 * fields: count fields (count at least 4).
 * Returns 0 (valid) or EINVAL (not valid, a NULL fields, a count below 4).
 */
int h2_fields_check_request(const struct hpack_field *fields, size_t count);

/*
 * Reads a content-length value (RFC 9110 8.6): one to 19 ASCII digits, at
 * most H2_CONTENT_LENGTH_MAX.  value: length octets (untrusted; NULL when
 * length is 0).  out: not NULL, written only on success.  Returns 0 or
 * EPROTO (empty, a non-digit, a list such as "42, 42", too large).
 */
int h2_fields_content_length(const uint8_t *value, size_t length, uint64_t *out);

#endif
