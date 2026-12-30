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
 * The session and its hashes are not implemented yet.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/*
 * The longest message KDFa hashes here: the counter, the label with its 00,
 * two contexts and the number of bits.  Contexts are nonces, of 32 bytes
 * here and of 64 at most with any hash the chip may have.
 */
#define TPM2_KDFA_MESSAGE_MAX	256U

static void tpm2_session_put_u32(uint8_t *bytes, uint32_t value);

/*
 * Derives a key by the counter mode with HMAC-SHA-256.
 *
 * EINVAL, with nothing written, for a label and contexts longer than any
 * session's or an output whose number of bits does not fit 32 bits.  When the
 * HMAC fails, out is wiped.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, section
 * 11.4.10.2; NIST SP 800-108, the counter mode.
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
	uint8_t message[TPM2_KDFA_MESSAGE_MAX];
	uint8_t block[PK_SHA256_SIZE];
	size_t label_size;
	size_t size;
	size_t done;
	size_t taken;
	uint32_t counter;
	int error;

	/* The label with the 00 byte behind it, which is its NUL. */
	label_size = strlen(label) + 1U;

	/* Each part alone first, so that their sum cannot wrap. */
	if (label_size > sizeof(message) ||
	    u_size > sizeof(message) ||
	    v_size > sizeof(message))
		return EINVAL;

	/* The parts together, with the counter and the number of bits. */
	size = 4U + label_size + u_size + v_size + 4U;
	if (size > sizeof(message))
		return EINVAL;

	/* The number of bits is hashed in 4 bytes. */
	if (out_size > UINT32_MAX / 8U)
		return EINVAL;

	/* The message's parts behind the counter; only the counter changes from block to block. */
	size = 4U;
	memcpy(message + size, label, label_size);

	/* The first context; one of no bytes may have no memory. */
	size += label_size;
	if (u_size != 0U)
		memcpy(message + size, context_u, u_size);

	/* The second context behind it, likewise. */
	size += u_size;
	if (v_size != 0U)
		memcpy(message + size, context_v, v_size);

	/* The number of bits ends the message. */
	size += v_size;
	tpm2_session_put_u32(message + size, (uint32_t)out_size * 8U);
	size += 4U;

	/* One HMAC for each 32 bytes of the output, counted from 1. */
	counter = 1U;
	error = 0;
	for (done = 0U; done < out_size; done += taken) {
		tpm2_session_put_u32(message, counter);
		error = pk_crypto_hmac_sha256(key, key_size, message, size, block);
		if (error != 0)
			break;

		/* The last block is cut to what is left. */
		taken = out_size - done;
		if (taken > sizeof(block))
			taken = sizeof(block);
		memcpy(out + done, block, taken);
		counter++;
	}

	/* The last block holds key material. */
	pk_crypto_wipe(block, sizeof(block));

	/* A key half derived is not given out. */
	if (error != 0) {
		pk_crypto_wipe(out, out_size);
		return error;
	}

	/* Succeeded: the derived key. */
	return 0;
}

/*
 * Derives 32 bytes from an elliptic curve's shared point.
 *
 * shared, party_u and party_v are 32 bytes each, out takes 32 bytes.  When
 * the hash fails, out is wiped.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, section
 * 11.4.10.3; NIST SP 800-56A, the one-step derivation.
 */
int
tpm2_kdfe(
	const uint8_t *shared,
	const char *label,
	const uint8_t *party_u,
	const uint8_t *party_v,
	uint8_t *out)
{
	struct pk_crypto_part parts[5];
	uint8_t counter[4];
	int error;

	/* The counter of the only block. */
	tpm2_session_put_u32(counter, 1U);

	/* The counter, the shared x, the label with its NUL and the two parties' x. */
	parts[0].data = counter;
	parts[0].size = sizeof(counter);
	parts[1].data = shared;
	parts[1].size = PK_P256_SIZE;
	parts[2].data = (const uint8_t *)label;
	parts[2].size = strlen(label) + 1U;
	parts[3].data = party_u;
	parts[3].size = PK_P256_SIZE;
	parts[4].data = party_v;
	parts[4].size = PK_P256_SIZE;

	/* The hash is the derived key. */
	error = pk_crypto_sha256(parts, 5U, out);
	if (error != 0) {
		pk_crypto_wipe(out, PK_SHA256_SIZE);
		return error;
	}

	/* Succeeded: the derived key. */
	return 0;
}

/*
 * Encrypts or decrypts in place with AES-256-CFB.
 *
 * key is 32 bytes, iv 16 bytes and left as it is; data may be NULL when size
 * is 0.  When the cipher fails, data is wiped: it is partly in one form and
 * partly in the other.
 *
 * Procedure referenced: NIST SP 800-38A, section 6.3, with segments of 128
 * bits.
 */
int
tpm2_cfb(
	int encrypt,
	const uint8_t *key,
	const uint8_t *iv,
	uint8_t *data,
	size_t size)
{
	uint8_t feedback[PK_AES_BLOCK_SIZE];
	uint8_t zero[PK_AES_BLOCK_SIZE];
	uint8_t stream[PK_AES_BLOCK_SIZE];
	uint8_t input;
	size_t done;
	size_t taken;
	size_t index;
	int error;

	/* The first block is fed by the initial vector. */
	memcpy(feedback, iv, sizeof(feedback));
	memset(zero, 0, sizeof(zero));

	/* One block of key stream for each 16 bytes, the last ones for what is left. */
	error = 0;
	for (done = 0U; done < size; done += taken) {
		/* CBC over one zero block is the block cipher applied to the feedback, in both directions. */
		error = pk_crypto_aes256_cbc(1, key, feedback, zero, sizeof(zero), stream);
		if (error != 0)
			break;

		/* The last block is cut to what is left. */
		taken = size - done;
		if (taken > sizeof(stream))
			taken = sizeof(stream);

		/* Each byte through the stream; the ciphertext's byte feeds the next block. */
		for (index = 0U; index < taken; index++) {
			input = data[done + index];
			data[done + index] = (uint8_t)(input ^ stream[index]);

			/* Encrypting, the ciphertext is what came out; decrypting, what went in. */
			if (encrypt) {
				feedback[index] = data[done + index];
			} else {
				feedback[index] = input;
			}
		}
	}

	/* The key stream turns the message back. */
	pk_crypto_wipe(stream, sizeof(stream));

	/* A message half turned is of no use and may hold the secret. */
	if (error != 0) {
		pk_crypto_wipe(data, size);
		return error;
	}

	/* Succeeded: the message in its other form. */
	return 0;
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

/* Writes a number in 4 bytes, the highest first. */
static void
tpm2_session_put_u32(
	uint8_t *bytes,
	uint32_t value)
{
	/* The order in which the chip reads numbers. */
	bytes[0] = (uint8_t)(value >> 24);
	bytes[1] = (uint8_t)(value >> 16);
	bytes[2] = (uint8_t)(value >> 8);
	bytes[3] = (uint8_t)value;
}
