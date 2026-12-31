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
 * Whoever sits on the chip's wires reads and changes what passes.  The
 * session's key comes from a salt that only the parent's private part opens,
 * a secret parameter is encrypted before the command leaves, and nothing of
 * a response is given to the caller before its HMAC held.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <limits.h>
#include <stddef.h>
#include <string.h>
#include <time.h>

/*
 * The longest message KDFa hashes here: the counter, the label with its 00,
 * two contexts and the number of bits.  Contexts are nonces, of 32 bytes
 * here and of 64 at most with any hash the chip may have.
 */
#define TPM2_KDFA_MESSAGE_MAX	256U

/*
 * What TPM2_StartAuthSession is asked for: an HMAC session with AES-256-CFB
 * for the parameters and SHA-256 for the HMACs.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.3 and
 * 6.11.
 */
#define TPM2_SE_HMAC		0x00U
#define TPM2_ALG_AES		0x0006U
#define TPM2_ALG_SHA256		0x000bU
#define TPM2_ALG_CFB		0x0043U
#define TPM2_SESSION_AES_BITS	256U

/* The encrypted salt is our point: two sized coordinates. */
#define TPM2_SALT_POINT_SIZE	(2U * (2U + PK_P256_SIZE))

/* TPM2_StartAuthSession with its two handles and that point fits in this. */
#define TPM2_START_COMMAND_MAX	160U

/* The key of the HMACs and of the encryption: the session's and an authValue. */
#define TPM2_SESSION_KEY_MAX	(PK_SHA256_SIZE + TPM2_AUTH_MAX)

/* What one encryption takes from KDFa: an AES-256 key and an initial vector. */
#define TPM2_CIPHER_SIZE	(PK_AES256_KEY_SIZE + PK_AES_BLOCK_SIZE)

/* A command's authorization area: the handle, the nonce, the attributes and the HMAC. */
#define TPM2_AUTHORIZATION_SIZE	(4U + 2U + TPM2_NONCE_SIZE + 1U + 2U + PK_SHA256_SIZE)

static void tpm2_session_put_u32(uint8_t *bytes, uint32_t value);
static int tpm2_session_now(uint64_t *now_ms);
static void tpm2_session_wait(void);
static int tpm2_session_salt(const struct tpm2_public *parent, uint8_t *own_x, uint8_t *own_y, uint8_t *salt);
static int tpm2_session_start(struct tpm2_session *session, struct tpm2_device *device, const struct tpm2_parent *parent, const uint8_t *salt, const uint8_t *own_x, const uint8_t *own_y, uint32_t *code);
static int tpm2_session_first(const uint8_t *parameters, size_t size, size_t *first_size);
static int tpm2_session_cipher(int encrypt, const uint8_t *key, size_t key_size, const uint8_t *newer, const uint8_t *older, uint8_t *data, size_t size);
static int tpm2_session_hmac(const uint8_t *key, size_t key_size, const uint8_t *hash, const uint8_t *newer, const uint8_t *older, uint8_t attributes, uint8_t *mac);
static int tpm2_session_command(struct tpm2_session *session, struct tpm2_call *call, const uint8_t *key, size_t key_size, size_t first_size, uint8_t *data, size_t capacity, size_t *size);
static int tpm2_session_answer(struct tpm2_session *session, struct tpm2_call *call, const uint8_t *key, size_t key_size, const uint8_t *response, size_t size);
static int tpm2_session_exchange(struct tpm2_session *session, struct tpm2_device *device, struct tpm2_call *call, const uint8_t *key, size_t key_size, size_t first_size);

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
 *
 * The command's code, the name of the object behind its handle, and the
 * parameters as they are sent; hash takes 32 bytes.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, section 18.7.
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
	struct pk_crypto_part parts[3];
	uint8_t code[4];
	int error;

	/* Writes the code in the order the chip reads it. */
	tpm2_session_put_u32(code, command);

	/* The code, the name and the parameters. */
	parts[0].data = code;
	parts[0].size = sizeof(code);
	parts[1].data = name;
	parts[1].size = name_size;
	parts[2].data = parameters;
	parts[2].size = parameters_size;
	error = pk_crypto_sha256(parts, 3U, hash);
	if (error != 0)
		return error;

	/* Succeeded: the command's hash. */
	return 0;
}

/*
 * Computes the hash of a response that an authorization covers.
 *
 * The response's code, the command's code and the parameters as they arrived,
 * without any handle; hash takes 32 bytes.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, section 18.8.
 */
int
tpm2_response_hash(
	uint32_t code,
	uint32_t command,
	const uint8_t *parameters,
	size_t parameters_size,
	uint8_t *hash)
{
	struct pk_crypto_part parts[3];
	uint8_t codes[8];
	int error;

	/* Writes the two codes, the response's first. */
	tpm2_session_put_u32(codes, code);
	tpm2_session_put_u32(codes + 4U, command);

	/* The codes and the parameters. */
	parts[0].data = codes;
	parts[0].size = sizeof(codes);
	parts[1].data = parameters;
	parts[1].size = parameters_size;
	error = pk_crypto_sha256(parts, 2U, hash);
	if (error != 0)
		return error;

	/* Succeeded: the response's hash. */
	return 0;
}

/*
 * Sends a finished command and takes its response.
 *
 * Each try gets what is left of the device's deadline; ETIMEDOUT when nothing
 * is left before the first one.  A response the chip asks to be repeated for
 * is returned as it is when the time does not allow another try, and so is
 * one that has no whole header: the caller refuses it.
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
	struct tpm2_reader reader;
	uint64_t now_ms;
	uint64_t left_ms;
	uint32_t command_code;
	uint32_t code;
	uint16_t tag;
	unsigned timeout_ms;
	int result;
	int error;

	/* A command has at least its header, which names what it is. */
	if (size < TPM2_HEADER_SIZE)
		return EINVAL;

	/* Reads the command's code, the last 4 bytes of the header. */
	reader.data = command;
	reader.size = size;
	reader.offset = TPM2_HEADER_SIZE - 4U;
	reader.error = 0;
	command_code = tpm2_read_u32(&reader);

	/* The same bytes again for as long as the chip asks and there is time. */
	for (;;) {
		/* Sends nothing once the deadline passed. */
		error = tpm2_session_now(&now_ms);
		if (error != 0)
			return error;
		if (now_ms >= device->deadline_ms)
			return ETIMEDOUT;

		/* Cuts what is left to what the function takes. */
		left_ms = device->deadline_ms - now_ms;
		timeout_ms = UINT_MAX;
		if (left_ms < UINT_MAX)
			timeout_ms = (unsigned)left_ms;

		/* Sends the command and takes the answer. */
		error = device->transmit(device->context, command, size, response, capacity, response_size, timeout_ms);
		if (error != 0)
			return error;

		/* An answer without a whole header is the caller's to refuse. */
		error = tpm2_response_open(&reader, response, *response_size, &tag, &code);
		if (error != 0)
			return 0;

		/* Any code but "later" is the answer. */
		result = tpm2_code_result(command_code, code);
		if (result != TPM2_RESULT_AGAIN)
			return 0;

		/* No time for a wait and another try: "later" is the answer. */
		error = tpm2_session_now(&now_ms);
		if (error != 0)
			return error;
		if (now_ms + TPM2_RETRY_MS >= device->deadline_ms)
			return 0;

		/* Leaves the chip the time it asks for. */
		tpm2_session_wait();
	}
}

/*
 * Opens a session salted to the parent key.
 *
 * Returns 0 with *code filled, EBADMSG when the form of a successful response
 * is wrong, or another errno value.  The session is open only when the call
 * returns 0 and *code is 0.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, sections
 * 19.6.8, 19.6.13 and C.6.1.
 */
int
tpm2_session_open(
	struct tpm2_session *session,
	struct tpm2_device *device,
	const struct tpm2_parent *parent,
	uint32_t *code)
{
	uint8_t own_x[PK_P256_SIZE];
	uint8_t own_y[PK_P256_SIZE];
	uint8_t salt[PK_SHA256_SIZE];
	int error;

	/* Nothing open and no code until the chip answered. */
	memset(session, 0, sizeof(*session));
	*code = 0U;

	/* The salt, which only the parent's private part opens from our point. */
	error = tpm2_session_salt(&parent->public_part, own_x, own_y, salt);
	if (error != 0)
		return error;

	/* Asks the chip for the session and derives its key. */
	error = tpm2_session_start(session, device, parent, salt, own_x, own_y, code);

	/* Wipes the salt, the session key's source. */
	pk_crypto_wipe(salt, sizeof(salt));
	if (error != 0)
		return error;

	/* Succeeded: *code says whether the session opened. */
	return 0;
}

/*
 * Carries out one command under a session.
 *
 * EINVAL, with nothing sent, for a closed session, an authValue or a name too
 * long, parameters too long, or a first parameter that is not a sized buffer
 * inside them when it is to be encrypted.  EMSGSIZE when the command does not
 * fit or the reply does not fit call->reply; the chip carried the command out
 * in the second case.
 *
 * Procedure referenced: TPM 2.0 Library Part 1, revision 1.59, sections
 * 19.6.5, 21.1 and 21.3.
 */
int
tpm2_session_call(
	struct tpm2_session *session,
	struct tpm2_device *device,
	struct tpm2_call *call)
{
	uint8_t key[TPM2_SESSION_KEY_MAX];
	size_t auth_size;
	size_t key_size;
	size_t first_size;
	int error;

	/* Nothing of an answer yet. */
	call->code = 0U;
	call->reply_handle = 0U;
	call->reply_size = 0U;

	/* What cannot be sent is refused before anything changes. */
	if (!session->open)
		return EINVAL;
	if (call->auth_size > TPM2_AUTH_MAX ||
	    call->name_size > TPM2_NAME_SIZE ||
	    call->parameters_size > TPM2_MESSAGE_MAX)
		return EINVAL;

	/* The first parameter must be a sized buffer to be encrypted. */
	first_size = 0U;
	if ((call->attributes & TPM2_SESSION_DECRYPT) != 0U) {
		error = tpm2_session_first(call->parameters, call->parameters_size, &first_size);
		if (error != 0)
			return EINVAL;
	}

	/* Makes a new nonce, as for every command. */
	error = pk_crypto_random(session->nonce_caller, sizeof(session->nonce_caller));
	if (error != 0)
		return error;

	/* The authValue counts without its trailing zeros. */
	auth_size = call->auth_size;
	while (auth_size != 0U) {
		if (call->auth[auth_size - 1U] != 0U)
			break;
		auth_size--;
	}

	/* Puts the authValue behind the session key: the key of this command. */
	memcpy(key, session->session_key, PK_SHA256_SIZE);
	if (auth_size != 0U)
		memcpy(key + PK_SHA256_SIZE, call->auth, auth_size);
	key_size = PK_SHA256_SIZE + auth_size;

	/* Sends the command and checks its answer. */
	error = tpm2_session_exchange(session, device, call, key, key_size, first_size);

	/* Wipes the key, which holds the authValue. */
	pk_crypto_wipe(key, sizeof(key));
	if (error != 0)
		return error;

	/* Succeeded: call->code and, when it is 0, the reply. */
	return 0;
}

/*
 * Unloads a session that is still open and wipes it.
 *
 * What the chip answers does not matter: the end of the claim unloads
 * everything.
 */
void
tpm2_session_close(
	struct tpm2_session *session,
	struct tpm2_device *device)
{
	/* Unloads a session the chip still holds. */
	if (session->open)
		tpm2_handle_close(device, session->handle);

	/* Wipes the key and the nonces; the session is closed. */
	pk_crypto_wipe(session, sizeof(*session));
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

/* The monotonic clock in milliseconds. */
static int
tpm2_session_now(
	uint64_t *now_ms)
{
	struct timespec now;
	int status;

	/* Reads the clock the device's deadline is measured by. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return errno;

	/* Succeeded: the time. */
	*now_ms = (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
	return 0;
}

/* Waits TPM2_RETRY_MS, through any signal. */
static void
tpm2_session_wait(void)
{
	struct timespec left;
	int status;

	/* Sets the time of one wait. */
	left.tv_sec = 0;
	left.tv_nsec = (long)TPM2_RETRY_MS * 1000000L;

	/* A signal leaves what remains of the wait. */
	do {
		status = nanosleep(&left, &left);
	} while (status != 0 && errno == EINTR);
}

/*
 * Makes a key of our own for this once, and the salt from the point it shares
 * with the parent's: KDFe with "SECRET", our x and the parent's x.  own_x and
 * own_y go to the chip.
 */
static int
tpm2_session_salt(
	const struct tpm2_public *parent,
	uint8_t *own_x,
	uint8_t *own_y,
	uint8_t *salt)
{
	uint8_t shared[PK_P256_SIZE];
	int error;

	/* Makes our key and the point it shares with the parent's, then the salt. */
	error = pk_crypto_p256_ecdh(parent->x, parent->y, own_x, own_y, shared);
	if (error == 0)
		error = tpm2_kdfe(shared, "SECRET", own_x, parent->x, salt);

	/* Wipes the shared point, which gives the salt. */
	pk_crypto_wipe(shared, sizeof(shared));
	if (error != 0)
		return error;

	/* Succeeded: our point and the salt. */
	return 0;
}

/* Asks the chip for the session and derives its key: KDFa(salt, "ATH", nonceTPM, nonceCaller). */
static int
tpm2_session_start(
	struct tpm2_session *session,
	struct tpm2_device *device,
	const struct tpm2_parent *parent,
	const uint8_t *salt,
	const uint8_t *own_x,
	const uint8_t *own_y,
	uint32_t *code)
{
	struct tpm2_writer writer;
	struct tpm2_reader reader;
	uint8_t command[TPM2_START_COMMAND_MAX];
	uint8_t response[TPM2_MESSAGE_MAX];
	const uint8_t *nonce;
	size_t response_size;
	size_t nonce_size;
	uint32_t handle;
	uint32_t found_code;
	uint16_t tag;
	int error;

	/* The caller's first nonce, which the session key is derived with. */
	error = pk_crypto_random(session->nonce_caller, sizeof(session->nonce_caller));
	if (error != 0)
		return error;

	/* Salted to the parent, bound to nothing. */
	tpm2_command_begin(&writer, command, sizeof(command), TPM2_ST_NO_SESSIONS, TPM2_CC_START_AUTH_SESSION);
	tpm2_write_u32(&writer, parent->handle);
	tpm2_write_u32(&writer, TPM2_RH_NULL);
	tpm2_write_sized(&writer, session->nonce_caller, sizeof(session->nonce_caller));
	tpm2_write_u16(&writer, TPM2_SALT_POINT_SIZE);
	tpm2_write_sized(&writer, own_x, PK_P256_SIZE);
	tpm2_write_sized(&writer, own_y, PK_P256_SIZE);

	/* An HMAC session, AES-256-CFB and SHA-256. */
	tpm2_write_u8(&writer, TPM2_SE_HMAC);
	tpm2_write_u16(&writer, TPM2_ALG_AES);
	tpm2_write_u16(&writer, TPM2_SESSION_AES_BITS);
	tpm2_write_u16(&writer, TPM2_ALG_CFB);
	tpm2_write_u16(&writer, TPM2_ALG_SHA256);
	error = tpm2_command_end(&writer);
	if (error != 0)
		return error;

	/* Sends it. */
	error = tpm2_transmit(device, command, writer.size, response, sizeof(response), &response_size);
	if (error != 0)
		return error;

	/* A refusal is the code alone. */
	error = tpm2_response_open(&reader, response, response_size, &tag, &found_code);
	if (error != 0)
		return error;
	*code = found_code;
	if (found_code != 0U)
		return 0;

	/* The session's handle and the chip's nonce, and nothing behind them. */
	handle = tpm2_read_u32(&reader);
	nonce = tpm2_read_sized(&reader, TPM2_NONCE_SIZE, &nonce_size);
	if (tag != TPM2_ST_NO_SESSIONS || reader.error != 0 ||
	    reader.offset != reader.size || nonce_size != TPM2_NONCE_SIZE)
		return EBADMSG;

	/* The chip holds the session now, so it can be unloaded. */
	session->handle = handle;
	session->open = 1;
	memcpy(session->nonce_chip, nonce, TPM2_NONCE_SIZE);

	/* The key both sides derive; a session without it is of no use. */
	error = tpm2_kdfa(salt, PK_SHA256_SIZE, "ATH", session->nonce_chip, TPM2_NONCE_SIZE, session->nonce_caller, TPM2_NONCE_SIZE, session->session_key, PK_SHA256_SIZE);
	if (error != 0) {
		tpm2_session_close(session, device);
		return error;
	}

	/* Succeeded: an open session. */
	return 0;
}

/* Gives the size of the first parameter; EINVAL unless it is a sized buffer inside the parameters. */
static int
tpm2_session_first(
	const uint8_t *parameters,
	size_t size,
	size_t *first_size)
{
	struct tpm2_reader reader;
	size_t found;

	/* Reads the parameters' first sized buffer. */
	reader.data = parameters;
	reader.size = size;
	reader.offset = 0U;
	reader.error = 0;
	(void)tpm2_read_sized(&reader, size, &found);
	if (reader.error != 0)
		return EINVAL;

	/* Succeeded: its size, without the 2 bytes of the size. */
	*first_size = found;
	return 0;
}

/*
 * Encrypts or decrypts a parameter in place with the key and the initial
 * vector KDFa(key, "CFB", nonceNewer, nonceOlder) gives.
 */
static int
tpm2_session_cipher(
	int encrypt,
	const uint8_t *key,
	size_t key_size,
	const uint8_t *newer,
	const uint8_t *older,
	uint8_t *data,
	size_t size)
{
	uint8_t material[TPM2_CIPHER_SIZE];
	int error;

	/* Derives the key and the vector, and turns the parameter with them. */
	error = tpm2_kdfa(key, key_size, "CFB", newer, TPM2_NONCE_SIZE, older, TPM2_NONCE_SIZE, material, sizeof(material));
	if (error == 0)
		error = tpm2_cfb(encrypt, material, material + PK_AES256_KEY_SIZE, data, size);

	/* Wipes them; they turn the parameter back. */
	pk_crypto_wipe(material, sizeof(material));
	if (error != 0)
		return error;

	/* Succeeded: the parameter in its other form. */
	return 0;
}

/* An authorization's HMAC: the hash, the two nonces, newer first, and the attributes. */
static int
tpm2_session_hmac(
	const uint8_t *key,
	size_t key_size,
	const uint8_t *hash,
	const uint8_t *newer,
	const uint8_t *older,
	uint8_t attributes,
	uint8_t *mac)
{
	uint8_t message[PK_SHA256_SIZE + 2U * TPM2_NONCE_SIZE + 1U];
	int error;

	/* Puts the message together. */
	memcpy(message, hash, PK_SHA256_SIZE);
	memcpy(message + PK_SHA256_SIZE, newer, TPM2_NONCE_SIZE);
	memcpy(message + PK_SHA256_SIZE + TPM2_NONCE_SIZE, older, TPM2_NONCE_SIZE);
	message[sizeof(message) - 1U] = attributes;

	/* Computes the HMAC under the command's key. */
	error = pk_crypto_hmac_sha256(key, key_size, message, sizeof(message), mac);
	if (error != 0)
		return error;

	/* Succeeded: the HMAC. */
	return 0;
}

/* Builds the command under the session: the encryption, the hash, the HMAC, then the bytes. */
static int
tpm2_session_command(
	struct tpm2_session *session,
	struct tpm2_call *call,
	const uint8_t *key,
	size_t key_size,
	size_t first_size,
	uint8_t *data,
	size_t capacity,
	size_t *size)
{
	struct tpm2_writer writer;
	uint8_t hash[PK_SHA256_SIZE];
	uint8_t mac[PK_SHA256_SIZE];
	int error;

	/* The first parameter is hidden before the hash, which covers what is sent. */
	if ((call->attributes & TPM2_SESSION_DECRYPT) != 0U) {
		error = tpm2_session_cipher(1, key, key_size, session->nonce_caller, session->nonce_chip, call->parameters + 2U, first_size);
		if (error != 0)
			return error;
	}

	/* Hashes the command as it is sent. */
	error = tpm2_command_hash(call->command, call->name, call->name_size, call->parameters, call->parameters_size, hash);
	if (error != 0)
		return error;

	/* Authorizes it. */
	error = tpm2_session_hmac(key, key_size, hash, session->nonce_caller, session->nonce_chip, call->attributes, mac);
	if (error != 0)
		return error;

	/* Writes the handle, the session's part and the parameters. */
	tpm2_command_begin(&writer, data, capacity, TPM2_ST_SESSIONS, call->command);
	tpm2_write_u32(&writer, call->handle);
	tpm2_write_u32(&writer, TPM2_AUTHORIZATION_SIZE);
	tpm2_write_u32(&writer, session->handle);
	tpm2_write_sized(&writer, session->nonce_caller, sizeof(session->nonce_caller));
	tpm2_write_u8(&writer, call->attributes);
	tpm2_write_sized(&writer, mac, sizeof(mac));
	tpm2_write_bytes(&writer, call->parameters, call->parameters_size);
	error = tpm2_command_end(&writer);
	if (error != 0)
		return error;

	/* Succeeded: the command and its size. */
	*size = writer.size;
	return 0;
}

/*
 * Takes a response under the session apart.  Only the header, the handle, the
 * parameters' size and the session's part are read before the HMAC held; then
 * the chip's nonce is kept and the parameters are copied out and decrypted.
 */
static int
tpm2_session_answer(
	struct tpm2_session *session,
	struct tpm2_call *call,
	const uint8_t *key,
	size_t key_size,
	const uint8_t *response,
	size_t size)
{
	struct tpm2_reader reader;
	uint8_t hash[PK_SHA256_SIZE];
	uint8_t expected[PK_SHA256_SIZE];
	const uint8_t *parameters;
	const uint8_t *nonce;
	const uint8_t *mac;
	size_t parameters_size;
	size_t first_size;
	size_t nonce_size;
	size_t mac_size;
	uint32_t handle;
	uint32_t code;
	uint16_t tag;
	uint8_t attributes;
	int same;
	int error;

	/* Reads the header. */
	error = tpm2_response_open(&reader, response, size, &tag, &code);
	if (error != 0)
		return error;

	/* An error answer has no session's part: the code alone, unprotected. */
	call->code = code;
	if (code != 0U)
		return 0;
	if (tag != TPM2_ST_SESSIONS)
		return EBADMSG;

	/* TPM2_Load gives the loaded key's handle in front of the parameters. */
	handle = 0U;
	if (call->command == TPM2_CC_LOAD)
		handle = tpm2_read_u32(&reader);

	/* Where the parameters are, inside the bytes received. */
	parameters_size = tpm2_read_u32(&reader);
	if (reader.error != 0 || parameters_size > reader.size - reader.offset)
		return EBADMSG;
	parameters = response + reader.offset;
	reader.offset += parameters_size;

	/* Reads the session's part, which ends the response. */
	nonce = tpm2_read_sized(&reader, TPM2_NONCE_SIZE, &nonce_size);
	attributes = tpm2_read_u8(&reader);
	mac = tpm2_read_sized(&reader, PK_SHA256_SIZE, &mac_size);
	if (reader.error != 0 || reader.offset != reader.size ||
	    nonce_size != TPM2_NONCE_SIZE || mac_size != PK_SHA256_SIZE)
		return EBADMSG;

	/* Hashes the response for the HMAC over the chip's new nonce and ours. */
	error = tpm2_response_hash(code, call->command, parameters, parameters_size, hash);
	if (error != 0)
		return error;
	/* Makes the HMAC the chip must have sent. */
	error = tpm2_session_hmac(key, key_size, hash, nonce, session->nonce_caller, attributes, expected);
	if (error != 0)
		return error;

	/* Compares the two in constant time. */
	same = pk_crypto_equal(expected, mac, PK_SHA256_SIZE);
	if (!same)
		return EBADMSG;

	/* The chip's nonce counts from here. */
	memcpy(session->nonce_chip, nonce, TPM2_NONCE_SIZE);

	/* A session that was not to go on ended with the command. */
	if ((call->attributes & TPM2_SESSION_CONTINUE) == 0U) {
		session->open = 0;
		pk_crypto_wipe(session->session_key, sizeof(session->session_key));
	}

	/* The command was carried out, but its reply has no room. */
	if (parameters_size > call->reply_capacity)
		return EMSGSIZE;

	/* The first parameter's size, when it is to be decrypted. */
	first_size = 0U;
	if ((call->attributes & TPM2_SESSION_ENCRYPT) != 0U) {
		error = tpm2_session_first(parameters, parameters_size, &first_size);
		if (error != 0)
			return EBADMSG;
	}

	/* The parameters as they came, then in the caller's place into their form. */
	if (parameters_size != 0U)
		memcpy(call->reply, parameters, parameters_size);
	if ((call->attributes & TPM2_SESSION_ENCRYPT) != 0U) {
		error = tpm2_session_cipher(0, key, key_size, session->nonce_chip, session->nonce_caller, call->reply + 2U, first_size);
		if (error != 0) {
			pk_crypto_wipe(call->reply, parameters_size);
			return error;
		}
	}

	/* Succeeded: what the command gave. */
	call->reply_size = parameters_size;
	call->reply_handle = handle;
	return 0;
}

/* Builds the command, sends it and takes its response apart. */
static int
tpm2_session_exchange(
	struct tpm2_session *session,
	struct tpm2_device *device,
	struct tpm2_call *call,
	const uint8_t *key,
	size_t key_size,
	size_t first_size)
{
	uint8_t command[TPM2_MESSAGE_MAX];
	uint8_t response[TPM2_MESSAGE_MAX];
	size_t command_size;
	size_t response_size;
	int error;

	/* Builds the command under the session. */
	error = tpm2_session_command(session, call, key, key_size, first_size, command, sizeof(command), &command_size);
	if (error != 0)
		return error;

	/* Sends it. */
	error = tpm2_transmit(device, command, command_size, response, sizeof(response), &response_size);
	if (error != 0)
		return error;

	/* Checks the answer and gives out what it holds. */
	error = tpm2_session_answer(session, call, key, key_size, response, response_size);
	if (error != 0)
		return error;

	/* Succeeded: the answer is in call. */
	return 0;
}
