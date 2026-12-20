/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES and GHASH with the instructions of the x86-64 (AES-NI, PCLMULQDQ,
 * SSSE3), for cryc-aes.c and cryc-gcm.c.  Nothing here is for any other
 * file: the public face is cryc-aes.h and cryc-gcm.h.
 *
 * On a build that cannot use the instructions (another CPU, or a compiler
 * that does not take the GNU spellings of userland/desktop/portable.h) the
 * file still defines every function: cryc_aesni_available answers 0, and
 * the others, which nothing calls then, do nothing.
 */

#ifndef LIBCRYPTO_CRYC_AES_X86_H
#define LIBCRYPTO_CRYC_AES_X86_H

#include "cryc-aes.h"

/*
 * The bytes of one round key, and the bytes of the round keys of the
 * schedule in this form: round key r is at byte 16 * r of the schedule for
 * the cipher, and the round keys of the inverse cipher (the equivalent
 * inverse cipher of FIPS 197 5.3.5) are at byte CRYC_AESNI_INVERSE_OFFSET
 * on, 16 bytes each, in the order the inverse cipher uses them.
 */
#define CRYC_AESNI_INVERSE_OFFSET	240U

/*
 * Returns 1 when this CPU has AES-NI, PCLMULQDQ and SSSE3 and this build
 * can use them, 0 otherwise.  Executes CPUID: a caller that wants the
 * answer many times keeps it.
 */
int cryc_aesni_available(void);

/*
 * Puts the round keys of the cipher in the schedule of *aes, round_keys
 * being its aes->rounds + 1 round keys of 16 bytes (FIPS 197 5.2; the
 * caller has set aes->rounds), and makes the round keys of the inverse
 * cipher after them.  Constant time in the keys.
 */
void cryc_aesni_expand(struct cryc_aes *aes, const uint8_t *round_keys);

/*
 * The same as cryc_aes_encrypt_blocks and cryc_aes_decrypt_blocks and
 * cryc_aes_ctr32_xor, for a schedule made by cryc_aesni_expand.
 */
void cryc_aesni_encrypt_blocks(const struct cryc_aes *aes, const uint8_t *in, uint8_t *out, size_t count);
void cryc_aesni_decrypt_blocks(const struct cryc_aes *aes, const uint8_t *in, uint8_t *out, size_t count);
void cryc_aesni_ctr32_xor(const struct cryc_aes *aes, uint8_t *counter, const uint8_t *in, uint8_t *out, size_t size);

/*
 * The same as cryc_gcm_ghash.  h is the hash subkey; no schedule is
 * needed.
 */
void cryc_aesni_ghash(uint8_t *y, const uint8_t *h, const uint8_t *data, size_t size);

#endif
