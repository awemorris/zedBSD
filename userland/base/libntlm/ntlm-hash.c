/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>

#include "ntlm.h"
void
ntlm_md4(
	const uint8_t *data,
	size_t size,
	uint8_t *digest)
{
	(void)data;
	(void)size;
	(void)digest;
}

void
ntlm_md5(
	const struct ntlm_part *parts,
	size_t count,
	uint8_t *digest)
{
	(void)parts;
	(void)count;
	(void)digest;
}

void
ntlm_hmac_md5(
	const uint8_t *key,
	size_t key_size,
	const struct ntlm_part *parts,
	size_t count,
	uint8_t *mac)
{
	(void)key;
	(void)key_size;
	(void)parts;
	(void)count;
	(void)mac;
}

void
ntlm_rc4_init(
	struct ntlm_rc4 *rc4,
	const uint8_t *key,
	size_t key_size)
{
	(void)rc4;
	(void)key;
	(void)key_size;
}

void
ntlm_rc4_xor(
	struct ntlm_rc4 *rc4,
	const uint8_t *in,
	uint8_t *out,
	size_t size)
{
	(void)rc4;
	(void)in;
	(void)out;
	(void)size;
}

