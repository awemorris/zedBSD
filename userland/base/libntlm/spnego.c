/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#include <errno.h>

#include "spnego.h"
int
spnego_write_init(
	const uint8_t *token,
	size_t token_size,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	(void)token;
	(void)token_size;
	(void)out;
	(void)room;
	(void)size;
	return EINVAL;
}

int
spnego_write_response(
	int state,
	const uint8_t *token,
	size_t token_size,
	const uint8_t *mic,
	size_t mic_size,
	uint8_t *out,
	size_t room,
	size_t *size)
{
	(void)state;
	(void)token;
	(void)token_size;
	(void)mic;
	(void)mic_size;
	(void)out;
	(void)room;
	(void)size;
	return EINVAL;
}

int
spnego_read_init(
	const uint8_t *bytes,
	size_t size,
	int *has_ntlm)
{
	(void)bytes;
	(void)size;
	(void)has_ntlm;
	return EINVAL;
}

int
spnego_read_response(
	const uint8_t *bytes,
	size_t size,
	struct spnego_response *response)
{
	(void)bytes;
	(void)size;
	(void)response;
	return EINVAL;
}

const uint8_t spnego_mechanisms[14] = { 0 };
