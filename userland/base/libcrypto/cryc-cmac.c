/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * AES-CMAC (NIST SP 800-38B, RFC 4493).
 */

#include <string.h>

#include "cryc-cmac.h"

int
cryc_cmac_init(
	struct cryc_cmac *cmac,
	const uint8_t *key,
	size_t key_size)
{
	UNUSED_PARAMETER(cmac);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(key_size);
	return EINVAL;
}

int
cryc_cmac_init_impl(
	struct cryc_cmac *cmac,
	const uint8_t *key,
	size_t key_size,
	unsigned impl)
{
	UNUSED_PARAMETER(cmac);
	UNUSED_PARAMETER(key);
	UNUSED_PARAMETER(key_size);
	UNUSED_PARAMETER(impl);
	return EINVAL;
}

void
cryc_cmac_update(
	struct cryc_cmac *cmac,
	const uint8_t *data,
	size_t size)
{
	UNUSED_PARAMETER(cmac);
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(size);
}

void
cryc_cmac_final(
	struct cryc_cmac *cmac,
	uint8_t *mac)
{
	UNUSED_PARAMETER(cmac);
	memset(mac, 0, CRYC_CMAC_SIZE);
}

void
cryc_cmac_clear(
	struct cryc_cmac *cmac)
{
	UNUSED_PARAMETER(cmac);
}
