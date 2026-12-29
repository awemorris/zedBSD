/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The cryptography of SubtleCrypto that needs neither the script engine nor
 * the host (subtle-core.c): digests, HMAC, HKDF, PBKDF2, P-256 key pairs and
 * ECDH, AES-GCM, AES-CTR and base64url.  Each is a function of its arguments
 * over libcrypto's inner calls, tested with the published vectors.
 *
 * Every function returns 0 or an error number: EINVAL for an argument the
 * operation refuses, EBADMSG for an authentication tag that does not match,
 * ENOMEM, ENOTSUP for a hash it does not have, or EIO when random bytes
 * could not be had.  Nothing here keeps state, so any thread may call it.
 */

#ifndef KEILAND_BROWSER_BIND_SUBTLE_CORE_H
#define KEILAND_BROWSER_BIND_SUBTLE_CORE_H

#include <stddef.h>
#include <stdint.h>

/* The hashes: the numbers libcrypto's enum cryc_hash_id has. */
#define SUBTLE_HASH_SHA256	1
#define SUBTLE_HASH_SHA384	2
#define SUBTLE_HASH_SHA512	3
#define SUBTLE_HASH_SHA1	4

/* The sizes of a P-256 private key (d) and of an uncompressed public point (0x04, x, y). */
#define SUBTLE_EC_PRIVATE	32U
#define SUBTLE_EC_PUBLIC	65U

/* The size of an AES block, and the longest an authentication tag is. */
#define SUBTLE_BLOCK		16U
#define SUBTLE_TAG_MAX		16U

/* The longest digest (SHA-512's), which an output of digest, hmac may be. */
#define SUBTLE_DIGEST_MAX	64U

/* Hashes in to out (room for SUBTLE_DIGEST_MAX); *out_size is the digest's size. */
int subtle_core_digest(int hash, const uint8_t *in, size_t size, uint8_t *out, size_t *out_size);

/* HMAC (RFC 2104) of data under key, into out (room for SUBTLE_DIGEST_MAX); *out_size is the MAC's size. */
int subtle_core_hmac(int hash, const uint8_t *key, size_t key_size, const uint8_t *data, size_t size, uint8_t *out, size_t *out_size);

/* HKDF (RFC 5869): out_size bytes from the input keying material, salt and info; out_size above 255 times the hash's size is EINVAL. */
int subtle_core_hkdf(int hash, const uint8_t *ikm, size_t ikm_size, const uint8_t *salt, size_t salt_size, const uint8_t *info, size_t info_size,
    uint8_t *out, size_t out_size);

/*
 * PBKDF2 (RFC 8018 5.2) with HMAC of the hash: out_size bytes; zero iterations is EINVAL.  stopped (may be NULL) is asked
 * now and then, and a true answer ends the work with ECANCELED.
 */
int subtle_core_pbkdf2(int hash, const uint8_t *password, size_t password_size, const uint8_t *salt, size_t salt_size, uint32_t iterations,
    uint8_t *out, size_t out_size, int (*stopped)(void *context), void *context);

/* Makes a P-256 key pair: the private key d and the uncompressed public point. */
int subtle_core_ec_generate(uint8_t d[SUBTLE_EC_PRIVATE], uint8_t pub[SUBTLE_EC_PUBLIC]);

/* Computes the public point of d; EINVAL when d is 0 or not below the group's order. */
int subtle_core_ec_public(const uint8_t d[SUBTLE_EC_PRIVATE], uint8_t pub[SUBTLE_EC_PUBLIC]);

/* Checks that size bytes at pub are an uncompressed point of P-256 (on the curve); 0 when they are, else an error number. */
int subtle_core_ec_check(const uint8_t *pub, size_t size);

/* The ECDH shared secret (the x coordinate of d times the peer's point): 32 bytes; EINVAL for a peer that is no point or a d out of range. */
int subtle_core_ecdh(const uint8_t d[SUBTLE_EC_PRIVATE], const uint8_t *peer, size_t peer_size, uint8_t shared[32]);

/*
 * AES-GCM.  key is 16, 24 or 32 bytes, iv is 1 byte or more, tag_size is 4, 8, 12, 13, 14, 15 or 16 bytes (any
 * other is EINVAL).  seal writes size plus tag_size bytes
 * (ciphertext, then the tag); open takes size bytes with the tag at the end (size at least tag_size), writes
 * size minus tag_size bytes, and returns EBADMSG, with nothing of the plaintext left in out, when the tag does not match.
 */
int subtle_core_gcm_seal(const uint8_t *key, size_t key_size, const uint8_t *iv, size_t iv_size, const uint8_t *aad, size_t aad_size,
    const uint8_t *in, size_t size, size_t tag_size, uint8_t *out);
int subtle_core_gcm_open(const uint8_t *key, size_t key_size, const uint8_t *iv, size_t iv_size, const uint8_t *aad, size_t aad_size,
    const uint8_t *in, size_t size, size_t tag_size, uint8_t *out);

/*
 * AES-CTR (NIST SP 800-38A F.5): counter is the first counter block, of which the rightmost length_bits bits
 * count (modulo 2 to the length_bits) and the rest stay.  length_bits is 1 to 128; with fewer than 64, more blocks
 * than 2 to the length_bits is EINVAL.  out has size bytes and may be in.
 */
int subtle_core_aes_ctr(const uint8_t *key, size_t key_size, const uint8_t counter[SUBTLE_BLOCK], unsigned length_bits, const uint8_t *in,
    size_t size, uint8_t *out);

/* Compares two byte strings of the same size in constant time; 1 when equal. */
int subtle_core_equal(const uint8_t *a, const uint8_t *b, size_t size);

/* base64url (RFC 4648 section 5) without padding: the length of the text for size bytes, and the text itself (no NUL). */
size_t subtle_core_base64url_length(size_t size);
void subtle_core_base64url_encode(const uint8_t *in, size_t size, char *out);

/* Decodes base64url text, with or without padding; out has room for 3 bytes per 4 characters; *size is the bytes written.  EINVAL for another character or a length that cannot be. */
int subtle_core_base64url_decode(const char *text, size_t length, uint8_t *out, size_t *size);

#endif
