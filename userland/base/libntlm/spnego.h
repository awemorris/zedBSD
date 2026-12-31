/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SPNEGO wrapping (RFC 4178, MS-SPNG) of the NTLM messages: the tokens a
 * client writes and the ones it reads.  Only NTLM is offered.  The messages
 * read are untrusted; the decoded fields point into them.
 */

#ifndef LIBNTLM_SPNEGO_H
#define LIBNTLM_SPNEGO_H

#include <stddef.h>
#include <stdint.h>

/* The states of a NegTokenResp (RFC 4178 4.2.2). */
#define SPNEGO_COMPLETED	0
#define SPNEGO_INCOMPLETE	1
#define SPNEGO_REJECTED		2
#define SPNEGO_REQUEST_MIC	3
#define SPNEGO_NO_STATE		(-1)

/* The DER of the list of mechanisms this client sends: the input of mechListMIC. */
extern const uint8_t spnego_mechanisms[14];

/* A decoded NegTokenResp; the pointers point into the message, NULL when the field is not there. */
struct spnego_response {
	int state;
	int other_mechanism;	/* supportedMech is there and is not NTLM */
	const uint8_t *token;
	size_t token_size;
	const uint8_t *mic;
	size_t mic_size;
};

/* Wraps the first token.  Returns 0 or EMSGSIZE. */
int spnego_write_init(const uint8_t *token, size_t token_size, uint8_t *out, size_t room, size_t *size);

/* Wraps a later token; state is written unless it is SPNEGO_NO_STATE, mic (may be NULL) after the token.  Returns 0 or EMSGSIZE. */
int spnego_write_response(int state, const uint8_t *token, size_t token_size, const uint8_t *mic, size_t mic_size, uint8_t *out, size_t room, size_t *size);

/* Reads the list of mechanisms of the token a server sends first.  Returns 0 or EPROTO. */
int spnego_read_init(const uint8_t *bytes, size_t size, int *has_ntlm);

/* Reads a later token of the server.  Returns 0 or EPROTO. */
int spnego_read_response(const uint8_t *bytes, size_t size, struct spnego_response *response);

#endif
