/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's protection of the way to the chip (tpm2.h): the key
 * derivations, the encryption of a parameter, and the session that
 * authorizes, hides and checks.
 *
 * Not implemented yet.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>

/*
 * Derives a key by the counter mode with HMAC-SHA-256.
 */
int
tpm2_kdfa(
	const uint8_t *key,
	size_t key_size,
	const char *label,
	const uint8_t *context_u,
	size_t u_size,
	const uint8_t *context_v,
	size_t v_size,
	uint8_t *out,
	size_t out_size)
{
	(void)key;
	(void)key_size;
	(void)label;
	(void)context_u;
	(void)u_size;
	(void)context_v;
	(void)v_size;
	(void)out;
	(void)out_size;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Derives 32 bytes from an elliptic curve's shared point.
 */
int
tpm2_kdfe(
	const uint8_t *shared,
	const char *label,
	const uint8_t *party_u,
	const uint8_t *party_v,
	uint8_t *out)
{
	(void)shared;
	(void)label;
	(void)party_u;
	(void)party_v;
	(void)out;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Encrypts or decrypts in place with AES-256-CFB.
 */
int
tpm2_cfb(
	int encrypt,
	const uint8_t *key,
	const uint8_t *iv,
	uint8_t *data,
	size_t size)
{
	(void)encrypt;
	(void)key;
	(void)iv;
	(void)data;
	(void)size;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Computes the hash of a command that an authorization covers.
 */
int
tpm2_command_hash(
	uint32_t command,
	const uint8_t *name,
	size_t name_size,
	const uint8_t *parameters,
	size_t parameters_size,
	uint8_t *hash)
{
	(void)command;
	(void)name;
	(void)name_size;
	(void)parameters;
	(void)parameters_size;
	(void)hash;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Computes the hash of a response that an authorization covers.
 */
int
tpm2_response_hash(
	uint32_t code,
	uint32_t command,
	const uint8_t *parameters,
	size_t parameters_size,
	uint8_t *hash)
{
	(void)code;
	(void)command;
	(void)parameters;
	(void)parameters_size;
	(void)hash;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Sends a finished command and takes its response.
 */
int
tpm2_transmit(
	struct tpm2_device *device,
	const uint8_t *command,
	size_t size,
	uint8_t *response,
	size_t capacity,
	size_t *response_size)
{
	(void)device;
	(void)command;
	(void)size;
	(void)response;
	(void)capacity;
	(void)response_size;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Opens a session salted to the parent key.
 */
int
tpm2_session_open(
	struct tpm2_session *session,
	struct tpm2_device *device,
	const struct tpm2_parent *parent,
	uint32_t *code)
{
	(void)session;
	(void)device;
	(void)parent;
	(void)code;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Carries out one command under a session.
 */
int
tpm2_session_call(
	struct tpm2_session *session,
	struct tpm2_device *device,
	struct tpm2_call *call)
{
	(void)session;
	(void)device;
	(void)call;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Unloads and wipes a session.
 */
void
tpm2_session_close(
	struct tpm2_session *session,
	struct tpm2_device *device)
{
	(void)session;
	(void)device;
}
