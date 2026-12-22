/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * SHA-1 (FIPS 180-4 6.1), for the protocols that still name it (Web Crypto's
 * digest, HMAC, HKDF and PBKDF2).  It is not used to verify a signature here.
 * Like the SHA-2 functions, the state is wiped by _final and the compression
 * function is constant time; messages are limited to 2^61 - 1 bytes.
 */

#ifndef LIBCRYPTO_CRYC_SHA1_H
#define LIBCRYPTO_CRYC_SHA1_H

#include "cryc.h"

/* The digest and block sizes in bytes. */
#define CRYC_SHA1_SIZE	20U
#define CRYC_SHA1_BLOCK	64U

/*
 * A SHA-1 computation in progress: state is H(i) (6.1.2); block holds used
 * bytes not yet compressed (0 to 63); total counts every byte absorbed.
 * Owns no memory; copyable by assignment.
 */
struct cryc_sha1 {
	uint32_t state[5];
	uint8_t block[CRYC_SHA1_BLOCK];
	size_t used;
	uint64_t total;
};

/* Starts a SHA-1 computation (the initial hash value of 5.3.1). */
void cryc_sha1_init(struct cryc_sha1 *hash);

/* Absorbs size bytes; data may be NULL only when size is 0. */
void cryc_sha1_update(struct cryc_sha1 *hash, const uint8_t *data, size_t size);

/* Pads (5.1.1), writes the 20-byte digest to out and wipes *hash. */
void cryc_sha1_final(struct cryc_sha1 *hash, uint8_t *out);

#endif
