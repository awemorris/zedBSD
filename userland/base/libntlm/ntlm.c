/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>

#include "ntlm.h"
int
ntlm_password_hash(
	const char *password,
	uint8_t *nt_hash)
{
	(void)password;
	(void)nt_hash;
	return EINVAL;
}

int
ntlm_response_key(
	const uint8_t *nt_hash,
	const char *user,
	const char *domain,
	uint8_t *key)
{
	(void)nt_hash;
	(void)user;
	(void)domain;
	(void)key;
	return EINVAL;
}

void
ntlm_proof(
	const uint8_t *response_key,
	const uint8_t *server_challenge,
	const uint8_t *blob,
	size_t size,
	uint8_t *proof,
	uint8_t *session_key)
{
	(void)response_key;
	(void)server_challenge;
	(void)blob;
	(void)size;
	(void)proof;
	(void)session_key;
}

void
ntlm_negotiate(
	uint32_t flags,
	uint8_t *out)
{
	(void)flags;
	(void)out;
}

int
ntlm_challenge_read(
	const uint8_t *message,
	size_t size,
	struct ntlm_challenge *challenge)
{
	(void)message;
	(void)size;
	(void)challenge;
	return EINVAL;
}

int
ntlm_authenticate(
	const struct ntlm_identity *identity,
	const struct ntlm_exchange *exchange,
	uint8_t *out,
	size_t room,
	size_t *size,
	uint8_t *session_key)
{
	(void)identity;
	(void)exchange;
	(void)out;
	(void)room;
	(void)size;
	(void)session_key;
	return EINVAL;
}

void
ntlm_signer_init(
	struct ntlm_signer *signer,
	const uint8_t *session_key,
	enum ntlm_direction direction,
	uint32_t flags)
{
	(void)signer;
	(void)session_key;
	(void)direction;
	(void)flags;
}

void
ntlm_sign(
	struct ntlm_signer *signer,
	const uint8_t *data,
	size_t size,
	uint8_t *signature)
{
	(void)signer;
	(void)data;
	(void)size;
	(void)signature;
}

int
ntlm_verify(
	struct ntlm_signer *signer,
	const uint8_t *data,
	size_t size,
	const uint8_t *signature)
{
	(void)signer;
	(void)data;
	(void)size;
	(void)signature;
	return EINVAL;
}

void
ntlm_signer_clear(
	struct ntlm_signer *signer)
{
	(void)signer;
}

