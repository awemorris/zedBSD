/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AES block cipher (AES-128, AES-192, AES-256) in both directions,
 * and the counter mode GCM uses.  GCM only encrypts blocks; the inverse
 * cipher (5.3) serves the CBC mode of the public EVP interface.
 *
 * Constant time.  The key, the round keys and every state byte are
 * secret.  The implementation has no table indexed by a secret: SubBytes
 * and InvSubBytes are computed, not looked up.  The form is bitsliced:
 * several blocks are held as eight 64-bit words (bit i of every state byte
 * of every block in word i), and SubBytes is evaluated as a boolean
 * circuit on the eight words.  The circuit computes the S-box of 5.1.1: the
 * multiplicative inverse in GF(2^8) modulo m(x) of equation (4.3) (4.4,
 * with 0 mapped to 0), followed by the affine transformation of equation
 * (5.3); the .c file names the circuit.  The unit tests check every one of
 * the 256 inputs against the S-box of Table 4.  ShiftRows and MixColumns
 * are permutations and XORs of the slices.  The key expansion (5.2,
 * Algorithm 2) uses the same SubBytes circuit for SubWord.  The inverse
 * cipher (5.3, Algorithm 3) uses the same round keys in reverse order;
 * InvSubBytes is the inverse affine transformation of equation (5.16),
 * the same circuit, and the inverse affine transformation again (the S-box
 * is the inverse followed by the affine transformation), and InvShiftRows
 * and InvMixColumns are permutations and XORs of the slices again.
 *
 * Inputs and outputs are byte strings in the order of 3.4 (input byte n
 * is s[n mod 4, n / 4]).
 *
 * Two forms.  On an x86-64 CPU that has the AES instructions (AES-NI) the
 * key is expanded for them, and the cipher, the inverse cipher and the
 * counter mode use them (cryc-aes-x86.c); they take the same time for every
 * operand and have no table.  Elsewhere the bitsliced form above is used.
 * The form is chosen once, when the key is expanded, and is kept in the key.
 * Both give the same bytes.
 */

#ifndef LIBCRYPTO_CRYC_AES_H
#define LIBCRYPTO_CRYC_AES_H

#include "cryc.h"

/*
 * The section numbers in the comments of this file are those of FIPS 197
 * (May 2023 update, "FIPS 197-upd1").
 */

/* The block size in bytes (5, Figure 1). */
#define CRYC_AES_BLOCK		16U

/* The key sizes in bytes (Table 3). */
#define CRYC_AES128_KEY		16U
#define CRYC_AES192_KEY		24U
#define CRYC_AES256_KEY		32U

/*
 * The words of an expanded key: 15 round keys (Nr + 1 for AES-256,
 * Table 3) of eight 64-bit slices each.
 */
#define CRYC_AES_SCHEDULE_WORDS	120U

/*
 * The forms an expanded key and its operations come in (the value of the
 * impl member of struct cryc_aes, and the argument of cryc_aes_init_impl):
 *
 *   CRYC_AES_IMPL_AUTO      as an argument only: the best one this CPU has.
 *   CRYC_AES_IMPL_BITSLICE  the portable form, bitsliced in 64-bit words,
 *                           any CPU.
 *   CRYC_AES_IMPL_X86       the AES-NI instructions of the x86-64 (with
 *                           PCLMULQDQ for GHASH, in cryc-gcm.h), only on a
 *                           CPU that has them.
 */
#define CRYC_AES_IMPL_AUTO	0U
#define CRYC_AES_IMPL_BITSLICE	1U
#define CRYC_AES_IMPL_X86	2U

/*
 * An expanded AES key.
 *
 * schedule holds the round keys of 5.2 in the form the implementation's
 * rounds consume (the layout is the .c file's, documented there; with
 * four blocks bitsliced in uint64_t words, eight words per round key, or
 * the 16-byte round keys of the AES-NI form, those of the cipher and then
 * those of the inverse cipher).  rounds is Nr (10, 12 or 14).  impl is the
 * form the key was expanded in, chosen once by cryc_aes_init and used by
 * every operation (and by cryc-gcm.c); it is a public value.  The
 * structure is secret, owns no memory, and is wiped by cryc_aes_clear.  It
 * is not changed by the encryption functions, so one key may be used from
 * several threads at once.
 */
struct cryc_aes {
	uint64_t schedule[CRYC_AES_SCHEDULE_WORDS];
	unsigned rounds;
	unsigned impl;
};

/*
 * Returns 1 when this CPU and this build have AES in hardware (the form
 * CRYC_AES_IMPL_X86), 0 otherwise.  The answer is the form cryc_aes_init
 * would choose.
 */
int cryc_aes_hardware(void);

/*
 * Expands key (KeyExpansion, 5.2) into *aes.
 *
 * key_size is 16, 24 or 32; any other size returns EINVAL and leaves *aes
 * wiped.  key is not kept.  The form is the best one this CPU has (found
 * here, once, for this key).  Constant time in the key.  Returns 0 or
 * EINVAL.
 */
int cryc_aes_init(struct cryc_aes *aes, const uint8_t *key, size_t key_size);

/*
 * The same as cryc_aes_init, in the form impl: one of the CRYC_AES_IMPL_
 * values.  A form this CPU or this build does not have (CRYC_AES_IMPL_X86
 * without AES-NI) returns ENOTSUP, and an impl that is none of the values
 * EINVAL, both with *aes wiped.  For the tests of each form.
 */
int cryc_aes_init_impl(struct cryc_aes *aes, const uint8_t *key, size_t key_size, unsigned impl);

/*
 * Encrypts count blocks of 16 bytes (Cipher, 5.1, Algorithm 1) from in to
 * out, each block independently (the caller builds a mode on top).
 *
 * in and out may be the same buffer, or must not overlap otherwise.
 * count may be 0.  Constant time.
 */
void cryc_aes_encrypt_blocks(const struct cryc_aes *aes, const uint8_t *in, uint8_t *out, size_t count);

/*
 * Decrypts count blocks of 16 bytes (InvCipher, 5.3, Algorithm 3) from in
 * to out, each block independently (the caller builds a mode on top).
 *
 * in and out may be the same buffer, or must not overlap otherwise.
 * count may be 0.  Constant time.
 */
void cryc_aes_decrypt_blocks(const struct cryc_aes *aes, const uint8_t *in, uint8_t *out, size_t count);

/*
 * XORs size bytes of in with the keystream E(CB), E(inc32(CB)),
 * E(inc32(inc32(CB))), ... into out, where CB is counter[0..15] and
 * inc32 adds 1 modulo 2^32 to the last four bytes taken as a big-endian
 * integer (NIST SP 800-38D 6.2 and 6.5, GCTR).  On return counter holds
 * the next counter block not used (after a partial last block, the one
 * after it: the unused keystream is discarded).
 *
 * in and out may be the same buffer.  size may be 0 (counter unchanged).
 * The caller keeps the 32-bit counter from wrapping (GCM's limit on the
 * plaintext length does).  Constant time.
 */
void cryc_aes_ctr32_xor(const struct cryc_aes *aes, uint8_t *counter, const uint8_t *in, uint8_t *out, size_t size);

/* Wipes the expanded key. */
void cryc_aes_clear(struct cryc_aes *aes);

#endif
