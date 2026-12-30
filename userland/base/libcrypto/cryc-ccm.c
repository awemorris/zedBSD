/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-CCM (NIST SP 800-38C, RFC 3610).
 */

#include "cryc-ccm.h"

int
cryc_ccm_init(
	struct cryc_ccm *ccm,
	const uint8_t *key,
	size_t key_size)
{
	UNUSED_PARAMETER(ccm);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(key_size);
	return EINVAL;
}

int
cryc_ccm_init_impl(
	struct cryc_ccm *ccm,
	const uint8_t *key,
	size_t key_size,
	unsigned impl)
{
	UNUSED_PARAMETER(ccm);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(key_size);
	UNUSED_PARAMETER(impl);
	return EINVAL;
}

int
cryc_ccm_seal(
	const struct cryc_ccm *ccm,
	const uint8_t *nonce,
	size_t nonce_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	uint8_t *tag,
	size_t tag_size)
{
	UNUSED_PARAMETER(ccm);
	UNUSED_PARAMETER(nonce);
	UNUSED_PARAMETER(nonce_size);
	UNUSED_PARAMETER(aad);
	UNUSED_PARAMETER(aad_size);
	UNUSED_PARAMETER(in);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(tag);
	UNUSED_PARAMETER(tag_size);
	return EINVAL;
}

int
cryc_ccm_open(
	const struct cryc_ccm *ccm,
	const uint8_t *nonce,
	size_t nonce_size,
	const uint8_t *aad,
	size_t aad_size,
	const uint8_t *in,
	size_t size,
	uint8_t *out,
	const uint8_t *tag,
	size_t tag_size)
{
	UNUSED_PARAMETER(ccm);
	UNUSED_PARAMETER(nonce);
	UNUSED_PARAMETER(nonce_size);
	UNUSED_PARAMETER(aad);
	UNUSED_PARAMETER(aad_size);
	UNUSED_PARAMETER(in);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(out);
	UNUSED_PARAMETER(tag);
	UNUSED_PARAMETER(tag_size);
	return EINVAL;
}

void
cryc_ccm_clear(
	struct cryc_ccm *ccm)
{
	UNUSED_PARAMETER(ccm);
}
