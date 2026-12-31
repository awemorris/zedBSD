/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SPNEGO tokens of the NTLM exchange (RFC 4178 4.2, MS-SPNG 2.2).
 *
 * The tokens are DER: a tag byte, a length in one byte or in one to four bytes
 * after a count byte, and the contents.  Untrusted input: a reader never
 * looks past the range it was given, and a length that runs outside, is
 * indefinite or takes more than four bytes is EPROTO.
 */

#include <errno.h>
#include <string.h>

#include "userland/base/libntlm/spnego.h"

/* The tags used. */
#define DER_OCTETS		0x04U
#define DER_OID			0x06U
#define DER_ENUMERATED		0x0aU
#define DER_SEQUENCE		0x30U
#define DER_APPLICATION_0	0x60U
#define DER_CONTEXT_0		0xa0U
#define DER_CONTEXT_1		0xa1U
#define DER_CONTEXT_2		0xa2U
#define DER_CONTEXT_3		0xa3U

/* The most contents the writers take: well past any NTLM message, and far from overflowing a size. */
#define DER_CONTENT_MAX		0x00ffffffU

/* The bytes of the state field: a0 03 0a 01 state. */
#define STATE_FIELD_SIZE	5U

/* A range of DER and how far it has been read. */
struct der_reader {
	const uint8_t *bytes;
	size_t size;
	size_t at;
};

/* The OID of SPNEGO, 1.3.6.1.5.5.2, with its tag and length. */
static const uint8_t spnego_oid[8] = { 0x06U, 0x06U, 0x2bU, 0x06U, 0x01U, 0x05U, 0x05U, 0x02U };

/* The contents of the OID of NTLM, 1.3.6.1.4.1.311.2.2.10. */
static const uint8_t ntlm_oid[10] = { 0x2bU, 0x06U, 0x01U, 0x04U, 0x01U, 0x82U, 0x37U, 0x02U, 0x02U, 0x0aU };

/* The list of mechanisms: a sequence of the one OID of NTLM. */
const uint8_t spnego_mechanisms[14] = {
	0x30U, 0x0cU, 0x06U, 0x0aU, 0x2bU, 0x06U, 0x01U, 0x04U, 0x01U, 0x82U, 0x37U, 0x02U, 0x02U, 0x0aU
};

/* Returns how many bytes the length of contents of size bytes takes. */
static size_t length_bytes(size_t size);

/* Returns the size of a value of size bytes of contents, tag and length included. */
static size_t value_size(size_t size);

/* Writes the tag and length of a value and returns where its contents go. */
static uint8_t *put_header(uint8_t *out, unsigned tag, size_t size);

/* Writes a tag holding an octet string. */
static uint8_t *put_octets(uint8_t *out, unsigned tag, const uint8_t *bytes, size_t size);

/* Reads the next value of a range: its tag and the range of its contents. */
static int der_read(struct der_reader *reader, unsigned *tag, struct der_reader *body);

/* Reads the next value of a range, which must have the tag expected. */
static int der_expect(struct der_reader *reader, unsigned expected, struct der_reader *body);

/* Reports whether the contents of an OID are NTLM's. */
static int is_ntlm(const struct der_reader *oid);

/*
 * Wraps the first token in the GSS-API header and a NegTokenInit whose only
 * mechanism is NTLM.
 */
int
spnego_write_init(
	const uint8_t *token,
	size_t token_size,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	size_t sequence;
	size_t choice;
	size_t gss;
	size_t total;
	uint8_t *at;

	/* A token the sizes cannot hold does not fit. */
	if (token_size > DER_CONTENT_MAX)
		return EMSGSIZE;

	/* The sizes, from the inside out. */
	sequence = value_size(sizeof(spnego_mechanisms)) + value_size(value_size(token_size));
	choice = value_size(sequence);
	gss = sizeof(spnego_oid) + value_size(choice);
	total = value_size(gss);
	if (total > room)
		return EMSGSIZE;

	/* 60 { OID, a0 { 30 { a0 { list }, a2 { 04 token } } } } */
	at = put_header(out, DER_APPLICATION_0, gss);
	memcpy(at, spnego_oid, sizeof(spnego_oid));
	at = put_header(at + sizeof(spnego_oid), DER_CONTEXT_0, choice);
	at = put_header(at, DER_SEQUENCE, sequence);
	at = put_header(at, DER_CONTEXT_0, sizeof(spnego_mechanisms));
	memcpy(at, spnego_mechanisms, sizeof(spnego_mechanisms));
	put_octets(at + sizeof(spnego_mechanisms), DER_CONTEXT_2, token, token_size);

	/* Succeeded: the token is written. */
	*size = total;
	return 0;
}

/*
 * Wraps a later token in a NegTokenResp.
 */
int
spnego_write_response(
	int state,
	const uint8_t *token,
	size_t token_size,
	const uint8_t *mic,
	size_t mic_size,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	size_t sequence;
	size_t outer;
	size_t total;
	uint8_t *at;

	/* A token or a mic the sizes cannot hold does not fit. */
	if (token_size > DER_CONTENT_MAX || mic_size > DER_CONTENT_MAX)
		return EMSGSIZE;

	/* The sizes of the fields that are written. */
	sequence = value_size(value_size(token_size));
	if (state != SPNEGO_NO_STATE)
		sequence += STATE_FIELD_SIZE;
	if (mic != NULL)
		sequence += value_size(value_size(mic_size));
	outer = value_size(sequence);
	total = value_size(outer);
	if (total > room)
		return EMSGSIZE;

	/* a1 { 30 { a0 { 0a 01 state }, a2 { 04 token }, a3 { 04 mic } } } */
	at = put_header(out, DER_CONTEXT_1, outer);
	at = put_header(at, DER_SEQUENCE, sequence);
	if (state != SPNEGO_NO_STATE) {
		at = put_header(at, DER_CONTEXT_0, 3U);
		at = put_header(at, DER_ENUMERATED, 1U);
		*at = (uint8_t)state;
		at++;
	}
	at = put_octets(at, DER_CONTEXT_2, token, token_size);
	if (mic != NULL)
		put_octets(at, DER_CONTEXT_3, mic, mic_size);

	/* Succeeded: the token is written. */
	*size = total;
	return 0;
}

/*
 * Reads the NegTokenInit (or NegTokenInit2) a server sends first and says
 * whether NTLM is among its mechanisms.
 */
int
spnego_read_init(
	const uint8_t *bytes,
	size_t size,
	int *has_ntlm)
{
	struct der_reader outer;
	struct der_reader body;
	struct der_reader inner;
	struct der_reader sequence;
	struct der_reader field;
	struct der_reader list;
	struct der_reader oid;
	unsigned tag;
	int found;
	int ntlm;
	int differs;
	int error;

	/* The whole input is one value: the GSS-API wrapping, or the choice alone. */
	outer.bytes = bytes;
	outer.size = size;
	outer.at = 0U;
	error = der_read(&outer, &tag, &body);
	if (error != 0 || outer.at != outer.size)
		return EPROTO;

	if (tag == DER_APPLICATION_0) {
		/* The GSS-API header names SPNEGO before the token. */
		error = der_expect(&body, DER_OID, &oid);
		if (error != 0 || oid.size != sizeof(spnego_oid) - 2U)
			return EPROTO;
		differs = memcmp(oid.bytes, spnego_oid + 2, oid.size);
		if (differs != 0)
			return EPROTO;
		error = der_expect(&body, DER_CONTEXT_0, &inner);
		if (error != 0 || body.at != body.size)
			return EPROTO;
	} else if (tag == DER_CONTEXT_0) {
		inner = body;
	} else {
		return EPROTO;
	}

	/* The list of mechanisms is the first field of the sequence. */
	error = der_expect(&inner, DER_SEQUENCE, &sequence);
	if (error != 0 || inner.at != inner.size)
		return EPROTO;
	error = der_expect(&sequence, DER_CONTEXT_0, &field);
	if (error != 0)
		return EPROTO;
	error = der_expect(&field, DER_SEQUENCE, &list);
	if (error != 0 || field.at != field.size)
		return EPROTO;

	/* Looks for NTLM among the mechanisms. */
	found = 0;
	while (list.at < list.size) {
		error = der_expect(&list, DER_OID, &oid);
		if (error != 0)
			return EPROTO;
		ntlm = is_ntlm(&oid);
		if (ntlm)
			found = 1;
	}

	/* The other fields (flags, token, hints, mic) are only walked over. */
	while (sequence.at < sequence.size) {
		error = der_read(&sequence, &tag, &field);
		if (error != 0)
			return EPROTO;
	}

	/* Succeeded: says whether NTLM is offered. */
	*has_ntlm = found;
	return 0;
}

/*
 * Reads a NegTokenResp a server sends.  Its fields come in the order of their
 * numbers, each at most once.
 */
int
spnego_read_response(
	const uint8_t *bytes,
	size_t size,
	struct spnego_response *response)
{
	struct der_reader outer;
	struct der_reader wrapper;
	struct der_reader sequence;
	struct der_reader field;
	struct der_reader value;
	unsigned tag;
	unsigned last;
	int ntlm;
	int error;

	memset(response, 0, sizeof(*response));
	response->state = SPNEGO_NO_STATE;

	/* a1 { 30 { ... } } with nothing around it. */
	outer.bytes = bytes;
	outer.size = size;
	outer.at = 0U;
	error = der_expect(&outer, DER_CONTEXT_1, &wrapper);
	if (error != 0 || outer.at != outer.size)
		return EPROTO;
	error = der_expect(&wrapper, DER_SEQUENCE, &sequence);
	if (error != 0 || wrapper.at != wrapper.size)
		return EPROTO;

	/* Each field, which holds one value. */
	last = DER_CONTEXT_0 - 1U;
	while (sequence.at < sequence.size) {
		error = der_read(&sequence, &tag, &field);
		if (error != 0)
			return EPROTO;
		if (tag <= last || tag > DER_CONTEXT_3)
			return EPROTO;
		last = tag;

		/* The state, the mechanism, the token or the mic. */
		switch (tag) {
		case DER_CONTEXT_0:
			error = der_expect(&field, DER_ENUMERATED, &value);
			if (error != 0 || value.size != 1U || value.bytes[0] > SPNEGO_REQUEST_MIC)
				return EPROTO;
			response->state = value.bytes[0];
			break;
		case DER_CONTEXT_1:
			error = der_expect(&field, DER_OID, &value);
			if (error != 0)
				return EPROTO;
			ntlm = is_ntlm(&value);
			response->other_mechanism = !ntlm;
			break;
		case DER_CONTEXT_2:
			error = der_expect(&field, DER_OCTETS, &value);
			if (error != 0)
				return EPROTO;
			response->token = value.bytes;
			response->token_size = value.size;
			break;
		default:
			error = der_expect(&field, DER_OCTETS, &value);
			if (error != 0)
				return EPROTO;
			response->mic = value.bytes;
			response->mic_size = value.size;
			break;
		}
		if (field.at != field.size)
			return EPROTO;
	}

	/* Succeeded: the token is decoded. */
	return 0;
}

/* Returns how many bytes the length of contents of size bytes takes (the shortest form). */
static size_t
length_bytes(
	size_t size)
{
	/* One byte up to 127, then a count byte and the length. */
	if (size < 0x80U)
		return 1U;
	if (size <= 0xffU)
		return 2U;
	if (size <= 0xffffU)
		return 3U;
	if (size <= 0xffffffU)
		return 4U;

	/* Succeeded: four length bytes and their count. */
	return 5U;
}

/* Returns the size of a whole value: the tag, the length and the contents. */
static size_t
value_size(
	size_t size)
{
	size_t length;

	length = length_bytes(size);

	/* Succeeded: reports the size. */
	return 1U + length + size;
}

/* Writes a tag and a length in the shortest form and returns where the contents go. */
static uint8_t *
put_header(
	uint8_t *out,
	unsigned tag,
	size_t size)
{
	size_t length;
	size_t index;

	length = length_bytes(size);
	*out = (uint8_t)tag;
	out++;

	/* A short length is the byte itself. */
	if (length == 1U) {
		*out = (uint8_t)size;
		return out + 1;
	}

	/* A long one is the count of its bytes and then the bytes, the highest first. */
	*out = (uint8_t)(0x80U | (length - 1U));
	out++;
	for (index = length - 1U; index != 0U; index--) {
		*out = (uint8_t)(size >> (8U * (index - 1U)));
		out++;
	}

	/* Succeeded: reports where the contents go. */
	return out;
}

/* Writes a context tag holding an octet string of bytes and returns the place after it. */
static uint8_t *
put_octets(
	uint8_t *out,
	unsigned tag,
	const uint8_t *bytes,
	size_t size)
{
	uint8_t *at;

	at = put_header(out, tag, value_size(size));
	at = put_header(at, DER_OCTETS, size);
	if (size != 0U)
		memcpy(at, bytes, size);

	/* Succeeded: reports the place after the string. */
	return at + size;
}

/* Reads the next value: the tag, the length and the range of the contents; moves past it. */
static int
der_read(
	struct der_reader *reader,
	unsigned *tag,
	struct der_reader *body)
{
	const uint8_t *at;
	size_t left;
	size_t header;
	size_t length;
	size_t count;
	size_t index;

	/* A tag and at least one byte of length. */
	left = reader->size - reader->at;
	if (left < 2U)
		return EPROTO;
	at = reader->bytes + reader->at;

	/* The short form, or one to four bytes after their count. */
	header = 2U;
	length = at[1];
	if (length >= 0x80U) {
		count = length & 0x7fU;
		if (count == 0U || count > 4U)
			return EPROTO;
		if (left - 2U < count)
			return EPROTO;
		length = 0U;
		for (index = 0U; index < count; index++)
			length = (length << 8) | at[2U + index];
		header += count;
	}

	/* The contents lie in the range. */
	if (length > left - header)
		return EPROTO;

	*tag = at[0];
	body->bytes = at + header;
	body->size = length;
	body->at = 0U;
	reader->at += header + length;

	/* Succeeded: body covers the contents. */
	return 0;
}

/* Reads the next value and checks its tag. */
static int
der_expect(
	struct der_reader *reader,
	unsigned expected,
	struct der_reader *body)
{
	unsigned tag;
	int error;

	error = der_read(reader, &tag, body);
	if (error != 0)
		return error;
	if (tag != expected)
		return EPROTO;

	/* Succeeded: the value has the tag. */
	return 0;
}

/* Reports whether the contents of an OID are NTLM's. */
static int
is_ntlm(
	const struct der_reader *oid)
{
	int differs;

	/* The same length and the same bytes. */
	if (oid->size != sizeof(ntlm_oid))
		return 0;
	differs = memcmp(oid->bytes, ntlm_oid, sizeof(ntlm_oid));
	if (differs != 0)
		return 0;

	/* Succeeded: it is NTLM. */
	return 1;
}
