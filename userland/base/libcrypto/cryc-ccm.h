/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-CCM, the authenticated encryption of NIST SP 800-38C (RFC 3610), which
 * SMB 3.0 encrypts its messages with.
 *
 * Constant time.  The key, the plaintext, the CBC-MAC state and the key
 * stream are secret.  No branch and no memory address depends on them; only
 * the sizes, which are public, decide the loops.  The tag is compared with
 * cryc_ct_equal.
 *
 * The CBC-MAC needs the result of each block for the next one, so it runs a
 * block at a time and does not use the several-block form of the AES code.
 */

#ifndef LIBCRYPTO_CRYC_CCM_H
#define LIBCRYPTO_CRYC_CCM_H

#include "cryc-aes.h"

/* The nonce sizes of CCM in bytes (SP 800-38C A.1). */
#define CRYC_CCM_NONCE_MIN	7U
#define CRYC_CCM_NONCE_MAX	13U

/* The tag sizes of CCM in bytes, which must also be even. */
#define CRYC_CCM_TAG_MIN	4U
#define CRYC_CCM_TAG_MAX	16U

/* The most additional data of one call: the lengths that are encoded in two bytes (SP 800-38C A.2.2). */
#define CRYC_CCM_AAD_MAX	0xfeffU

/* An AES-CCM key.  Secret; owns no memory; not changed by seal or open, so one key serves several threads. */
struct cryc_ccm {
	struct cryc_aes aes;
};

/* Expands key (16, 24 or 32 bytes).  Returns 0 or EINVAL (*ccm is then wiped). */
int cryc_ccm_init(struct cryc_ccm *ccm, const uint8_t *key, size_t key_size);

/* The same in the form impl (CRYC_AES_IMPL_*); ENOTSUP for a form this CPU or build does not have. */
int cryc_ccm_init_impl(struct cryc_ccm *ccm, const uint8_t *key, size_t key_size, unsigned impl);

/*
 * Encrypts and authenticates size bytes of in to out, and writes tag_size
 * bytes of tag.  out may be in.  aad and in may be NULL only when their size
 * is 0.  Returns 0, or EINVAL for a size out of the limits (nothing is
 * written); a nonce of n bytes limits size to less than 2^(8 * (15 - n)).
 */
int cryc_ccm_seal(const struct cryc_ccm *ccm, const uint8_t *nonce, size_t nonce_size, const uint8_t *aad, size_t aad_size, const uint8_t *in, size_t size, uint8_t *out, uint8_t *tag, size_t tag_size);

/*
 * Decrypts and checks.  CCM authenticates the plaintext, so out is written
 * before the tag is known: on a mismatch it is filled with zeros and EBADMSG
 * is returned, and nobody may read out before the call returns.  Returns 0,
 * EBADMSG or EINVAL (out is then not written).
 */
int cryc_ccm_open(const struct cryc_ccm *ccm, const uint8_t *nonce, size_t nonce_size, const uint8_t *aad, size_t aad_size, const uint8_t *in, size_t size, uint8_t *out, const uint8_t *tag, size_t tag_size);

/* Wipes the key. */
void cryc_ccm_clear(struct cryc_ccm *ccm);

#endif
