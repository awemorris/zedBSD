/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The client data of a security key request, as the compositor reads it
 * (key-client-data.c): the JSON object, serialized as WebAuthn does, whose
 * SHA-256 the key signs.  Its bytes come from a client and are not trusted.
 */

#ifndef KWL_KEY_CLIENT_DATA_H
#define KWL_KEY_CLIENT_DATA_H

#include <stddef.h>

/* What a request is for, as kl_security_key_v1's operation. */
#define KWL_KEY_GET			1U
#define KWL_KEY_CREATE			2U

/* The most bytes of client data. */
#define KWL_KEY_CLIENT_DATA_MAX		32768U

/* The room of an origin, its NUL included: more than "https://", a host of 253 bytes and a port need. */
#define KWL_KEY_ORIGIN_SIZE		512U

/* How deep objects and arrays may nest, the client data's own object counted. */
#define KWL_KEY_JSON_DEPTH		16U

/*
 * What a request's client data says that the dialog uses: the origin the
 * answer is signed for and, for a frame of another origin, the embedding
 * page's origin (top_origin, "" without one).  Both are the text of the
 * member as it was written, its escapes undone; whether the origin is one,
 * and what may be shown of the top origin, are told apart (key-rules.h).
 */
struct kwl_key_client_data {
	char origin[KWL_KEY_ORIGIN_SIZE];
	char top_origin[KWL_KEY_ORIGIN_SIZE];
	unsigned has_top_origin;
	unsigned cross_origin;
};

/*
 * Reads the client data of an operation (KWL_KEY_GET or KWL_KEY_CREATE):
 * length bytes of UTF-8 JSON, an object with the members type ("webauthn.get"
 * or "webauthn.create", as the operation is), challenge and origin (strings),
 * and, when they apply, crossOrigin (a boolean) and topOrigin (a string).
 * Other members are allowed.  Returns 0 with *client_data set, or EINVAL
 * with it cleared: too long, not UTF-8, not JSON, nested too deep, a member
 * missing, given twice or of another type, or an origin that does not fit.
 * No memory is taken and no state is kept.
 */
int kwl_key_client_data_parse(const unsigned char *data, size_t length, unsigned operation, struct kwl_key_client_data *client_data);

#endif
