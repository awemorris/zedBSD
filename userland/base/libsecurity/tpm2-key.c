/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's use of the chip (tpm2.h): the chip's count of wrong tries,
 * the parent key made for each use, and the signing key under it.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>
#include <string.h>

/*
 * TPM2_CreatePrimary with an empty password, the parent's template and no
 * sensitive data of its own fits in this; so does TPM2_FlushContext.
 */
#define TPM2_PARENT_COMMAND_MAX	192U
#define TPM2_FLUSH_COMMAND_MAX	64U

/*
 * The authorization of an empty password: the handle, no nonce, no
 * attributes, no password.
 */
#define TPM2_PASSWORD_SIZE	9U

/*
 * The chip's properties TPM2_GetCapability is asked for: the permanent and
 * the startup-clear attributes (2 from the first of them), and the count of
 * wrong tries, the count at which it refuses and the seconds to forget one (3
 * from the count).  The bits read of the attributes follow.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.12,
 * 6.13, 8.6 and 8.7.
 */
#define TPM2_CAP_TPM_PROPERTIES		0x00000006U
#define TPM2_PT_PERMANENT		0x00000200U
#define TPM2_PT_LOCKOUT_COUNTER		0x0000020eU
#define TPM2_PERMANENT_OWNER_AUTH	0x00000001U
#define TPM2_PERMANENT_LOCKOUT_AUTH	0x00000004U
#define TPM2_STARTUP_SH_ENABLE		0x00000002U

/* The TPM2_GetCapability command: the header and three numbers. */
#define TPM2_PROPERTIES_COMMAND_MAX	32U

/*
 * The limits of a chip that makes a short number a defence (tpm2.h): the
 * longest time to forget one wrong try, the numbers of 4 digits, the time it
 * must take to try them all, and the tries left to the other systems of the
 * machine.
 */
#define TPM2_INTERVAL_MAX		86400U
#define TPM2_NUMBERS			10000U
#define TPM2_GUESS_SECONDS		604800U
#define TPM2_RESERVE_MAX		8U
#define TPM2_TRIES_MIN			5U

/*
 * The algorithm of the signature and the empty ticket TPM2_Sign takes for a
 * key that is not restricted.
 *
 * Values referenced: TPM 2.0 Library Part 2, revision 1.59, sections 6.3,
 * 6.9 and 10.7.
 */
#define TPM2_ALG_ECDSA			0x0018U
#define TPM2_ALG_SHA256			0x000bU
#define TPM2_ST_HASHCHECK		0x8024U

/* The parameters of TPM2_Create and of TPM2_Sign fit in these. */
#define TPM2_CREATE_PARAMETERS_MAX	192U
#define TPM2_SIGN_PARAMETERS_MAX	64U

static int tpm2_properties_read(struct tpm2_device *device, uint32_t first, uint32_t *values, uint32_t count);
static uint32_t tpm2_lockout_reserve(uint32_t max);
static int tpm2_parent_read(struct tpm2_parent *parent, struct tpm2_device *device, struct tpm2_reader *reader);
static int tpm2_parent_call(struct tpm2_session *session, struct tpm2_device *device, const struct tpm2_parent *parent, struct tpm2_call *call);
static int tpm2_create_read(const uint8_t *reply, size_t size, struct tpm2_public *public_part, struct tpm2_private *private_part);
static int tpm2_load_check(const uint8_t *reply, size_t size, const struct tpm2_public *public_part);

/*
 * Reads the chip's count of wrong tries and its settings.
 *
 * TPM2_GetCapability needs no authorization and counts nothing.  EIO when the
 * chip refuses, EBADMSG for an answer of another form; lockout is written only
 * on success.
 */
int
tpm2_lockout_read(
	struct tpm2_device *device,
	struct tpm2_lockout *lockout)
{
	uint32_t attributes[2];
	uint32_t counts[3];
	int error;

	/* The permanent and the startup-clear attributes. */
	error = tpm2_properties_read(device, TPM2_PT_PERMANENT, attributes, 2U);
	if (error != 0)
		return error;

	/* The count of wrong tries, its limit and the seconds to forget one. */
	error = tpm2_properties_read(device, TPM2_PT_LOCKOUT_COUNTER, counts, 3U);
	if (error != 0)
		return error;

	/* The numbers, and the attributes for showing. */
	memset(lockout, 0, sizeof(*lockout));
	lockout->tries = counts[0];
	lockout->max = counts[1];
	lockout->interval = counts[2];

	/* Whether another system set the owner's authorization. */
	if ((attributes[0] & TPM2_PERMANENT_OWNER_AUTH) != 0U)
		lockout->owner_auth = 1;

	/* Whether the lockout's authorization was set. */
	if ((attributes[0] & TPM2_PERMANENT_LOCKOUT_AUTH) != 0U)
		lockout->lockout_auth = 1;

	/* Whether the owner's keys are enabled. */
	if ((attributes[1] & TPM2_STARTUP_SH_ENABLE) != 0U)
		lockout->owner_enabled = 1;

	/* Succeeded: the chip's count and settings. */
	return 0;
}

/*
 * Tells whether the chip's settings make a short number a defence.
 */
int
tpm2_lockout_fit(
	const struct tpm2_lockout *lockout)
{
	uint64_t seconds;
	uint32_t reserve;

	/* A chip that never forgets, or never counts. */
	if (lockout->interval == 0U)
		return 0;

	/* A chip that forgets less than one wrong try a day. */
	if (lockout->interval > TPM2_INTERVAL_MAX)
		return 0;

	/* A chip that lets every number be tried before it counts enough. */
	if (lockout->max >= TPM2_NUMBERS)
		return 0;

	/* All numbers of 4 digits tried within a week. */
	seconds = (uint64_t)(TPM2_NUMBERS - lockout->max) * lockout->interval;
	if (seconds < TPM2_GUESS_SECONDS)
		return 0;

	/* The chip stops before an account's own count does. */
	reserve = tpm2_lockout_reserve(lockout->max);
	if (lockout->max - reserve < TPM2_TRIES_MIN)
		return 0;

	/* The chip's count is a defence. */
	return 1;
}

/*
 * Tells how many wrong tries are left before zedBSD stops by itself.
 */
uint32_t
tpm2_lockout_left(
	const struct tpm2_lockout *lockout)
{
	uint32_t reserve;
	uint32_t open;

	/* A count at the limit, or past it, leaves nothing. */
	if (lockout->tries >= lockout->max)
		return 0U;

	/* The tries the chip still takes, of which the reserve is not ours. */
	open = lockout->max - lockout->tries;
	reserve = tpm2_lockout_reserve(lockout->max);
	if (open <= reserve)
		return 0U;

	/* What zedBSD may still try. */
	return open - reserve;
}

/*
 * Makes the parent key.
 *
 * TPM2_CreatePrimary under the owner, whose password is empty, with the
 * parent's template.  The response has no HMAC: what is used of it is the
 * handle and the public part, which must be the template's and whose name is
 * computed here.  The caller compares that name before a secret goes out.
 */
int
tpm2_parent_open(
	struct tpm2_parent *parent,
	struct tpm2_device *device,
	int *result)
{
	struct tpm2_writer writer;
	struct tpm2_reader reader;
	uint8_t command[TPM2_PARENT_COMMAND_MAX];
	uint8_t response[TPM2_MESSAGE_MAX];
	size_t response_size;
	uint32_t code;
	uint16_t tag;
	int error;

	/* Nothing loaded until the chip's public part passed. */
	memset(parent, 0, sizeof(*parent));

	/* Under the owner, with the empty password. */
	tpm2_command_begin(&writer, command, sizeof(command), TPM2_ST_SESSIONS, TPM2_CC_CREATE_PRIMARY);
	tpm2_write_u32(&writer, TPM2_RH_OWNER);
	tpm2_write_u32(&writer, TPM2_PASSWORD_SIZE);
	tpm2_write_u32(&writer, TPM2_RS_PW);
	tpm2_write_u16(&writer, 0U);
	tpm2_write_u8(&writer, 0U);
	tpm2_write_u16(&writer, 0U);

	/* No authValue and no data of its own, the template, no outside information, no PCR. */
	tpm2_write_u16(&writer, 4U);
	tpm2_write_u16(&writer, 0U);
	tpm2_write_u16(&writer, 0U);
	tpm2_template_write(&writer, TPM2_TEMPLATE_PARENT);
	tpm2_write_u16(&writer, 0U);
	tpm2_write_u32(&writer, 0U);
	error = tpm2_command_end(&writer);
	if (error != 0)
		return error;

	/* Sends it. */
	error = tpm2_transmit(device, command, writer.size, response, sizeof(response), &response_size);
	if (error != 0)
		return error;

	/* Reads the header. */
	error = tpm2_response_open(&reader, response, response_size, &tag, &code);
	if (error != 0)
		return error;

	/* What the chip says of the owner. */
	if (code != 0U) {
		*result = tpm2_code_result(TPM2_CC_CREATE_PRIMARY, code);
		return 0;
	}
	if (tag != TPM2_ST_SESSIONS)
		return EBADMSG;

	/* Takes the handle and the public part. */
	error = tpm2_parent_read(parent, device, &reader);
	if (error != 0)
		return error;

	/* Succeeded: the parent is loaded. */
	*result = TPM2_RESULT_OK;
	return 0;
}

/*
 * Unloads the parent key.
 */
void
tpm2_parent_close(
	struct tpm2_parent *parent,
	struct tpm2_device *device)
{
	/* A parent that is not loaded has no handle. */
	if (parent->handle == 0U)
		return;

	/* Unloads it, once. */
	tpm2_handle_close(device, parent->handle);
	parent->handle = 0U;
}

/*
 * Makes a signing key.
 *
 * TPM2_Create under the parent, with auth as the key's secret, the key's
 * template and nothing else of its own; the session hides auth on the way and
 * the private part on the way back.  EINVAL, with nothing sent, for an auth
 * longer than TPM2_AUTH_MAX.  When the answer does not hold, the session is
 * closed.  public_part, private_part and *result are written only when the
 * answer held.
 */
int
tpm2_key_create(
	struct tpm2_session *session,
	struct tpm2_device *device,
	const struct tpm2_parent *parent,
	const uint8_t *auth,
	size_t auth_size,
	struct tpm2_public *public_part,
	struct tpm2_private *private_part,
	int *result)
{
	struct tpm2_writer writer;
	struct tpm2_call call;
	uint8_t parameters[TPM2_CREATE_PARAMETERS_MAX];
	uint8_t reply[TPM2_MESSAGE_MAX];
	int error;

	/* The chip takes no secret longer than its hash. */
	if (auth_size > TPM2_AUTH_MAX)
		return EINVAL;

	/* The secret and no data of its own, a sized buffer the session encrypts. */
	writer.data = parameters;
	writer.capacity = sizeof(parameters);
	writer.size = 0U;
	writer.error = 0;
	tpm2_write_u16(&writer, (uint16_t)(2U + auth_size + 2U));
	tpm2_write_sized(&writer, auth, auth_size);
	tpm2_write_u16(&writer, 0U);

	/* The key's template, no outside information, no PCR. */
	tpm2_template_write(&writer, TPM2_TEMPLATE_KEY);
	tpm2_write_u16(&writer, 0U);
	tpm2_write_u32(&writer, 0U);
	if (writer.error != 0) {
		pk_crypto_wipe(parameters, sizeof(parameters));
		return writer.error;
	}

	/* Has the key made. */
	memset(&call, 0, sizeof(call));
	call.command = TPM2_CC_CREATE;
	call.parameters = parameters;
	call.parameters_size = writer.size;
	call.reply = reply;
	call.reply_capacity = sizeof(reply);
	error = tpm2_parent_call(session, device, parent, &call);

	/* The secret is in the parameters when the command was not built. */
	pk_crypto_wipe(parameters, sizeof(parameters));
	if (error != 0)
		return error;

	/* A refusal is the code alone. */
	if (call.code != 0U) {
		*result = tpm2_code_result(TPM2_CC_CREATE, call.code);
		return 0;
	}

	/* The two parts, the public one checked against the template. */
	error = tpm2_create_read(reply, call.reply_size, public_part, private_part);
	if (error != 0) {
		tpm2_session_close(session, device);
		return error;
	}

	/* Succeeded: a key, of which nothing stays in the chip. */
	*result = TPM2_RESULT_OK;
	return 0;
}

/*
 * Loads a signing key.
 *
 * TPM2_Load under the parent.  EINVAL, with nothing sent, for parts of a size
 * that no key has.  The chip must answer the name computed from public_part;
 * else the key is unloaded, the session closed and EBADMSG given.  *handle is
 * 0 unless the key is loaded.
 */
int
tpm2_key_load(
	struct tpm2_session *session,
	struct tpm2_device *device,
	const struct tpm2_parent *parent,
	const struct tpm2_public *public_part,
	const struct tpm2_private *private_part,
	uint32_t *handle,
	int *result)
{
	struct tpm2_writer writer;
	struct tpm2_call call;
	uint8_t parameters[TPM2_PRIVATE_MAX + TPM2_PUBLIC_MAX];
	uint8_t reply[TPM2_MESSAGE_MAX];
	size_t inner;
	int error;

	/* Nothing loaded yet. */
	*handle = 0U;

	/* Sizes that no part has. */
	if (private_part->size < 2U ||
	    private_part->size > TPM2_PRIVATE_MAX ||
	    public_part->size > TPM2_PUBLIC_MAX)
		return EINVAL;

	/* The private part's own length is the one the session encrypts. */
	inner = ((size_t)private_part->bytes[0] << 8) | (size_t)private_part->bytes[1];
	if (inner + 2U != private_part->size)
		return EINVAL;

	/* The two parts as they were given out, the private one first. */
	writer.data = parameters;
	writer.capacity = sizeof(parameters);
	writer.size = 0U;
	writer.error = 0;
	tpm2_write_bytes(&writer, private_part->bytes, private_part->size);
	tpm2_write_bytes(&writer, public_part->bytes, public_part->size);
	if (writer.error != 0)
		return writer.error;

	/* Has the key loaded. */
	memset(&call, 0, sizeof(call));
	call.command = TPM2_CC_LOAD;
	call.parameters = parameters;
	call.parameters_size = writer.size;
	call.reply = reply;
	call.reply_capacity = sizeof(reply);
	error = tpm2_parent_call(session, device, parent, &call);
	if (error != 0)
		return error;

	/* A refusal is the code alone. */
	if (call.code != 0U) {
		*result = tpm2_code_result(TPM2_CC_LOAD, call.code);
		return 0;
	}

	/* The loaded key must be the one asked for. */
	error = tpm2_load_check(reply, call.reply_size, public_part);
	if (error != 0) {
		tpm2_handle_close(device, call.reply_handle);
		tpm2_session_close(session, device);
		return error;
	}

	/* Succeeded: the loaded key. */
	*handle = call.reply_handle;
	*result = TPM2_RESULT_OK;
	return 0;
}

/*
 * Signs a hash with a loaded key.
 *
 * TPM2_Sign with ECDSA and SHA-256, the session authorizing with auth, hiding
 * the hash and ending with the command; it is closed on every way out.
 * EINVAL, with nothing sent, for a closed session or an auth too long.  From
 * the moment the command leaves, anything but a signature that holds the
 * answer's HMAC, or the chip's refusal of the secret, is UNSURE: an error
 * answer has no HMAC, and whoever sits between could have made it up.
 */
int
tpm2_key_sign(
	struct tpm2_session *session,
	struct tpm2_device *device,
	const struct tpm2_public *public_part,
	uint32_t handle,
	const uint8_t *auth,
	size_t auth_size,
	const uint8_t *hash,
	struct tpm2_signature *signature,
	int *result)
{
	struct tpm2_writer writer;
	struct tpm2_reader reader;
	struct tpm2_signature found;
	struct tpm2_call call;
	uint8_t parameters[TPM2_SIGN_PARAMETERS_MAX];
	uint8_t reply[TPM2_MESSAGE_MAX];
	int answer;
	int error;

	/* What cannot be sent is refused, and the session ends even so. */
	if (!session->open || auth_size > TPM2_AUTH_MAX) {
		tpm2_session_close(session, device);
		return EINVAL;
	}

	/* The hash, the scheme of the key and a ticket of nothing. */
	writer.data = parameters;
	writer.capacity = sizeof(parameters);
	writer.size = 0U;
	writer.error = 0;
	tpm2_write_sized(&writer, hash, PK_SHA256_SIZE);
	tpm2_write_u16(&writer, TPM2_ALG_ECDSA);
	tpm2_write_u16(&writer, TPM2_ALG_SHA256);
	tpm2_write_u16(&writer, TPM2_ST_HASHCHECK);
	tpm2_write_u32(&writer, TPM2_RH_NULL);
	tpm2_write_u16(&writer, 0U);
	if (writer.error != 0) {
		tpm2_session_close(session, device);
		return writer.error;
	}

	/* The key's secret authorizes it; only the hash is hidden. */
	memset(&call, 0, sizeof(call));
	call.command = TPM2_CC_SIGN;
	call.handle = handle;
	call.name = public_part->name;
	call.name_size = sizeof(public_part->name);
	call.auth = auth;
	call.auth_size = auth_size;
	call.attributes = TPM2_SESSION_DECRYPT;
	call.parameters = parameters;
	call.parameters_size = writer.size;
	call.reply = reply;
	call.reply_capacity = sizeof(reply);
	error = tpm2_session_call(session, device, &call);

	/* The session is over whatever the chip answered. */
	tpm2_session_close(session, device);

	/* The chip may have judged the secret from here on. */
	*result = TPM2_RESULT_UNSURE;
	if (error != 0)
		return 0;

	/* Of a refusal only the wrong secret is taken at its word. */
	if (call.code != 0U) {
		answer = tpm2_code_result(TPM2_CC_SIGN, call.code);
		if (answer == TPM2_RESULT_WRONG)
			*result = TPM2_RESULT_WRONG;
		return 0;
	}

	/* The signature, alone in the parameters. */
	reader.data = reply;
	reader.size = call.reply_size;
	reader.offset = 0U;
	reader.error = 0;
	error = tpm2_signature_read(&reader, &found);
	if (error != 0 || reader.offset != reader.size)
		return 0;

	/* Succeeded: the signature, which the caller checks. */
	*signature = found;
	*result = TPM2_RESULT_OK;
	return 0;
}

/*
 * Unloads a key or a session.
 */
void
tpm2_handle_close(
	struct tpm2_device *device,
	uint32_t handle)
{
	struct tpm2_writer writer;
	uint8_t command[TPM2_FLUSH_COMMAND_MAX];
	uint8_t response[TPM2_FLUSH_COMMAND_MAX];
	size_t response_size;
	int error;

	/* TPM2_FlushContext takes the handle as its parameter. */
	tpm2_command_begin(&writer, command, sizeof(command), TPM2_ST_NO_SESSIONS, TPM2_CC_FLUSH_CONTEXT);
	tpm2_write_u32(&writer, handle);
	error = tpm2_command_end(&writer);
	if (error != 0)
		return;

	/* A failure changes nothing: the end of the claim unloads everything. */
	(void)tpm2_transmit(device, command, writer.size, response, sizeof(response), &response_size);
}

/*
 * Asks TPM2_GetCapability for count of the chip's properties from first, and
 * takes their values.  EIO when the chip refuses, EBADMSG unless exactly those
 * properties are answered, in their order.
 */
static int
tpm2_properties_read(
	struct tpm2_device *device,
	uint32_t first,
	uint32_t *values,
	uint32_t count)
{
	struct tpm2_writer writer;
	struct tpm2_reader reader;
	uint8_t command[TPM2_PROPERTIES_COMMAND_MAX];
	uint8_t response[TPM2_MESSAGE_MAX];
	size_t response_size;
	uint32_t capability;
	uint32_t property;
	uint32_t found;
	uint32_t code;
	uint32_t index;
	uint16_t tag;
	int error;

	/* The capability, the first property and how many. */
	tpm2_command_begin(&writer, command, sizeof(command), TPM2_ST_NO_SESSIONS, TPM2_CC_GET_CAPABILITY);
	tpm2_write_u32(&writer, TPM2_CAP_TPM_PROPERTIES);
	tpm2_write_u32(&writer, first);
	tpm2_write_u32(&writer, count);
	error = tpm2_command_end(&writer);
	if (error != 0)
		return error;

	/* Sends it. */
	error = tpm2_transmit(device, command, writer.size, response, sizeof(response), &response_size);
	if (error != 0)
		return error;

	/* Reads the header. */
	error = tpm2_response_open(&reader, response, response_size, &tag, &code);
	if (error != 0)
		return error;

	/* A chip that does not answer this works not as it should. */
	if (code != 0U)
		return EIO;

	/* Whether more follow, the capability and the number of properties. */
	(void)tpm2_read_u8(&reader);
	capability = tpm2_read_u32(&reader);
	found = tpm2_read_u32(&reader);
	if (tag != TPM2_ST_NO_SESSIONS || reader.error != 0 ||
	    capability != TPM2_CAP_TPM_PROPERTIES || found != count)
		return EBADMSG;

	/* Each property's number, which must be the next one, and its value. */
	for (index = 0U; index < count; index++) {
		property = tpm2_read_u32(&reader);
		values[index] = tpm2_read_u32(&reader);
		if (property != first + index)
			return EBADMSG;
	}

	/* The whole answer, and nothing behind it. */
	if (reader.error != 0 || reader.offset != reader.size)
		return EBADMSG;

	/* Succeeded: the values. */
	return 0;
}

/* The tries zedBSD leaves to others: the smaller of 8 and a third of the limit. */
static uint32_t
tpm2_lockout_reserve(
	uint32_t max)
{
	uint32_t third;

	/* A small limit keeps a third of it, so that some tries are ours. */
	third = max / 3U;
	if (third < TPM2_RESERVE_MAX)
		return third;

	/* A larger one keeps 8. */
	return TPM2_RESERVE_MAX;
}

/*
 * Reads the handle and the public part of TPM2_CreatePrimary's response and
 * fills the parent.  EBADMSG for another form or another template, the loaded
 * key unloaded again.
 */
static int
tpm2_parent_read(
	struct tpm2_parent *parent,
	struct tpm2_device *device,
	struct tpm2_reader *reader)
{
	const uint8_t *area;
	size_t parameters_size;
	size_t start;
	size_t area_size;
	uint32_t handle;
	int error;

	/* The handle, without which there is nothing to unload. */
	handle = tpm2_read_u32(reader);
	if (reader->error != 0)
		return EBADMSG;

	/* The public part is the first parameter, and lies inside the parameters. */
	parameters_size = tpm2_read_u32(reader);
	error = EBADMSG;
	if (reader->error == 0 && parameters_size <= reader->size - reader->offset) {
		start = reader->offset;
		area = tpm2_read_sized(reader, TPM2_PUBLIC_MAX - 2U, &area_size);
		if (reader->error == 0 && reader->offset - start <= parameters_size)
			error = tpm2_public_read(area - 2U, area_size + 2U, TPM2_TEMPLATE_PARENT, &parent->public_part);
	}

	/* A parent that does not pass is not kept in the chip either. */
	if (error != 0) {
		tpm2_handle_close(device, handle);
		return error;
	}

	/* Succeeded: the loaded parent. */
	parent->handle = handle;
	return 0;
}

/*
 * Carries out TPM2_Create or TPM2_Load under the parent: its authValue is
 * empty, the session goes on and encrypts both ways.  A failed call closes the
 * session, as nobody knows the chip's nonce any more.
 */
static int
tpm2_parent_call(
	struct tpm2_session *session,
	struct tpm2_device *device,
	const struct tpm2_parent *parent,
	struct tpm2_call *call)
{
	int error;

	/* The parent's handle and the name computed of it. */
	call->handle = parent->handle;
	call->name = parent->public_part.name;
	call->name_size = sizeof(parent->public_part.name);
	call->attributes = TPM2_SESSION_CONTINUE | TPM2_SESSION_DECRYPT | TPM2_SESSION_ENCRYPT;

	/* Sends it under the session. */
	error = tpm2_session_call(session, device, call);
	if (error != 0) {
		tpm2_session_close(session, device);
		return error;
	}

	/* Succeeded: the answer is in call. */
	return 0;
}

/*
 * Takes the two parts out of TPM2_Create's parameters: outPrivate and
 * outPublic, the rest about the creation unused.  EBADMSG for another form or
 * another template; nothing is written then.
 */
static int
tpm2_create_read(
	const uint8_t *reply,
	size_t size,
	struct tpm2_public *public_part,
	struct tpm2_private *private_part)
{
	struct tpm2_reader reader;
	const uint8_t *private_area;
	const uint8_t *public_area;
	size_t private_size;
	size_t public_size;
	int error;

	/* The private part, then the public one, each as a sized buffer. */
	reader.data = reply;
	reader.size = size;
	reader.offset = 0U;
	reader.error = 0;
	private_area = tpm2_read_sized(&reader, TPM2_PRIVATE_MAX - 2U, &private_size);
	public_area = tpm2_read_sized(&reader, TPM2_PUBLIC_MAX - 2U, &public_size);
	if (reader.error != 0)
		return EBADMSG;

	/* The public part with its size field, checked and named. */
	error = tpm2_public_read(public_area - 2U, public_size + 2U, TPM2_TEMPLATE_KEY, public_part);
	if (error != 0)
		return error;

	/* The private part with its size field, as TPM2_Load takes it. */
	memcpy(private_part->bytes, private_area - 2U, private_size + 2U);
	private_part->size = private_size + 2U;

	/* Succeeded: both parts. */
	return 0;
}

/* Compares TPM2_Load's name with the one computed from the public part; EBADMSG when they differ. */
static int
tpm2_load_check(
	const uint8_t *reply,
	size_t size,
	const struct tpm2_public *public_part)
{
	struct tpm2_reader reader;
	const uint8_t *name;
	size_t name_size;
	int different;

	/* The name, the only parameter. */
	reader.data = reply;
	reader.size = size;
	reader.offset = 0U;
	reader.error = 0;
	name = tpm2_read_sized(&reader, TPM2_NAME_SIZE, &name_size);
	if (reader.error != 0 || reader.offset != reader.size || name_size != TPM2_NAME_SIZE)
		return EBADMSG;

	/* Another object than the one whose public part is known. */
	different = memcmp(name, public_part->name, TPM2_NAME_SIZE);
	if (different != 0)
		return EBADMSG;

	/* Succeeded: the key asked for. */
	return 0;
}
