/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-GCM, the authenticated encryption of TLS's AES-GCM cipher suites
 * (RFC 5288 for TLS 1.2, RFC 8446 5.2 for TLS 1.3).
 *
 * Constant time.  The key, the hash subkey H, the plaintext and the GHASH
 * state are secret.  The GHASH multiplication (6.3, Algorithm 1) is done
 * without a table indexed by H or by the data and without a branch on
 * them: on a machine whose integer multiplication takes the same time for
 * every operand (x86-64, arm64, riscv64) a block is read as a big-endian
 * 128-bit integer, whose carry-less product with H read the same way holds
 * the coefficients of the product in reverse order; the low 126 bits of H
 * are cut into six 21-bit pieces and the data into pieces of 43, 43 and 42
 * bits, each split into the three classes of its bit positions modulo 3;
 * the integer product of two classes keeps every column count below 8, so
 * its parity bits are the carry-less product, and the 18 piece products,
 * with the two top bits of H as masks, are combined with exclusive ors and
 * reduced by the polynomial of 6.3.  On any other machine it is the
 * bit-by-bit loop of Algorithm 1, with each "if x_i = 1" and
 * "if LSB1(V) = 1" turned into a mask.  Both give the product of
 * Algorithm 1.
 * A key whose AES is in the form of the AES instructions (cryc-aes.h) also
 * does GHASH with the carry-less multiplication instruction (PCLMULQDQ),
 * which takes the same time for every operand.  Tags are compared with
 * cryc_ct_equal.
 *
 * Only 16-byte tags are produced and checked (TLS uses no shorter tag).
 */

#ifndef LIBCRYPTO_CRYC_GCM_H
#define LIBCRYPTO_CRYC_GCM_H

#include "cryc-aes.h"

/*
 * The section and algorithm numbers in the comments of this file are
 * those of NIST SP 800-38D (November 2007).
 */

/* The tag size in bytes (5.2.1.2, t = 128). */
#define CRYC_GCM_TAG		16U

/* The IV size TLS uses (8.2.1's recommended 96 bits). */
#define CRYC_GCM_IV		12U

/*
 * The largest plaintext of one call in bytes: 2^32 - 2 blocks (5.2.1.1,
 * len(P) <= 2^39 - 256 bits), kept within size_t on 32-bit machines by
 * also limiting it to SIZE_MAX - CRYC_GCM_TAG where that is smaller.
 */
#define CRYC_GCM_TEXT_MAX_BLOCKS	0xfffffffeU

/*
 * An AES-GCM key: the expanded block cipher key and H = CIPH_K(0^128)
 * (7.1 step 1).
 *
 * Secret; owns no memory; wiped by cryc_gcm_clear.  Not changed by seal
 * or open, so one key serves several threads.
 */
struct cryc_gcm {
	struct cryc_aes aes;
	uint8_t h[16];
};

/*
 * Multiplies the 16-byte block x by the 16-byte block y in GF(2^128)
 * (6.3, Algorithm 1) and writes the product to out.
 *
 * out may be x or y.  Bit order as in 6.3 (the leftmost bit of x[0] is
 * x_0).  Constant time in x and y.  Exposed for the unit tests of the
 * multiplication alone.
 */
void cryc_gcm_multiply(uint8_t *out, const uint8_t *x, const uint8_t *y);

/*
 * Absorbs size bytes into the GHASH state y with hash subkey h (6.4,
 * Algorithm 2): for each 16-byte block X_i, y = (y xor X_i) * h.  A last
 * partial block is padded with zeros on the right, as GCM's 0^v and 0^u
 * padding requires (7.1 step 5).
 *
 * data may be NULL only when size is 0.  Constant time.
 */
void cryc_gcm_ghash(uint8_t *y, const uint8_t *h, const uint8_t *data, size_t size);

/*
 * The same as cryc_gcm_ghash, in the form impl (one of the CRYC_AES_IMPL_
 * values of cryc-aes.h; the instructions are the PCLMULQDQ form).  Returns
 * 0, ENOTSUP for a form this CPU or build does not have, or EINVAL for a
 * value that is not a form (y is then not changed).  For the tests of each
 * form; cryc_gcm_seal and cryc_gcm_open take the form from their key.
 */
int cryc_gcm_ghash_impl(uint8_t *y, const uint8_t *h, const uint8_t *data, size_t size, unsigned impl);

/*
 * Expands key (16, 24 or 32 bytes) and computes H, with the AES of the
 * best form this CPU has (cryc_aes_init).  The GHASH of seal and open is
 * in the form of the key's AES, and is decided here, not on each call.
 *
 * Returns 0 or EINVAL for another key size (*gcm is then wiped).
 */
int cryc_gcm_init(struct cryc_gcm *gcm, const uint8_t *key, size_t key_size);

/*
 * The same as cryc_gcm_init, in the form impl.  Returns 0, EINVAL, or
 * ENOTSUP for a form this CPU or build does not have (*gcm is then wiped).
 */
int cryc_gcm_init_impl(struct cryc_gcm *gcm, const uint8_t *key, size_t key_size, unsigned impl);

/*
 * Encrypts and authenticates (GCM-AE, 7.1, Algorithm 4).
 *
 * iv: iv_size bytes, 1 or more (12 is the fast case of 7.1 step 2; other
 * sizes use GHASH to form J0).  aad: aad_size bytes, may be NULL only
 * when aad_size is 0.  in: size bytes of plaintext, may be NULL only when
 * size is 0; size is at most CRYC_GCM_TEXT_MAX_BLOCKS * 16 bytes.  out:
 * room for size bytes of ciphertext; out may be in.  tag: 16 bytes
 * written.
 *
 * Returns 0, or EINVAL (nothing is written) for an empty IV, an IV or
 * additional data of 2^61 bytes or more (its length in bits must fit the
 * 64-bit field of the last GHASH block, 7.1), a plaintext over the limit,
 * or one whose size plus the tag does not fit size_t.
 */
int cryc_gcm_seal(const struct cryc_gcm *gcm, const uint8_t *iv, size_t iv_size, const uint8_t *aad, size_t aad_size, const uint8_t *in, size_t size, uint8_t *out, uint8_t *tag);

/*
 * Checks and decrypts (GCM-AD, 7.2, Algorithm 5).
 *
 * Arguments as for cryc_gcm_seal, with in the ciphertext and tag the 16
 * received bytes.  The tag is computed and compared in constant time
 * before the plaintext is released: on a mismatch out is filled with zeros
 * (no plaintext of a forged message is ever visible to the caller) and
 * EBADMSG is returned.  out may be in.
 *
 * Returns 0, EBADMSG, or EINVAL for the sizes cryc_gcm_seal refuses (out
 * is then not written).
 */
int cryc_gcm_open(const struct cryc_gcm *gcm, const uint8_t *iv, size_t iv_size, const uint8_t *aad, size_t aad_size, const uint8_t *in, size_t size, uint8_t *out, const uint8_t *tag);

/* Wipes the key and H. */
void cryc_gcm_clear(struct cryc_gcm *gcm);

#endif
