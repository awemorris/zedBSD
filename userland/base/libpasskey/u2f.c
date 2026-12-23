/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libpasskey's U2F (u2f.h; FIDO U2F raw message formats): registration and
 * authentication APDUs over CTAPHID_MSG.  Every APDU is an extended length
 * one: CLA 0, INS, P1, P2, 0 and a two-byte Lc, the data, and a two-byte Le
 * of 0; the answer is its data and the two status bytes.  The answers are
 * made into CTAP2's as CTAP 2.1 sections 10.2 and 10.3 say.
 */

#include "u2f.h"

#include "cbor.h"
#include "verify.h"

#include <errno.h>
#include <string.h>
#include <time.h>

/* The header of an extended APDU (CLA, INS, P1, P2, 0, Lc high, Lc low) and its trailer (Le high, Le low). */
#define U2F_HEADER		7U
#define U2F_TRAILER		2U

/* The longest APDU: registration's two parameters, or authentication's two, a length and the key handle. */
#define U2F_APDU_MAX		(U2F_HEADER + 2U * PK_U2F_PARAMETER_SIZE + 1U + PK_U2F_KEY_HANDLE_MAX + U2F_TRAILER)

/* The wait of a touch when the caller gives none. */
#define U2F_WAIT_DEFAULT_MS	30000U

/* A registration answer's first byte (the reserved byte). */
#define U2F_REGISTER_RESERVED	0x05U

/* The shortest answer of a registration (reserved, public key, key handle's length), and of an authentication. */
#define U2F_REGISTER_MIN	(1U + PK_U2F_PUBLIC_KEY_SIZE + 1U)
#define U2F_AUTHENTICATE_MIN	(1U + 4U)

/* The messages a CTAPHID_MSG answer can hold: an APDU answer's data and its status. */
#define U2F_REPLY_MAX		(PK_U2F_CERTIFICATE_MAX + PK_U2F_PUBLIC_KEY_SIZE + PK_U2F_KEY_HANDLE_MAX + PK_SIGNATURE_MAX + 16U)

/* The size of an AAGUID (a U2F key has none: zeros), and an ES256 COSE key's on P-256. */
#define U2F_AAGUID_SIZE		16U
#define U2F_COSE_KEY_SIZE	77U

/* The bits of the user presence byte an authenticator data keeps: the presence, and the bit after it. */
#define U2F_PRESENCE_FLAGS	0x03U

/* The attestation format of a U2F registration. */
#define U2F_FORMAT		"fido-u2f"

static int u2f_exchange(struct pk_hid *hid, uint8_t instruction, uint8_t control, const uint8_t *data, size_t size,
    const struct pk_u2f_wait *wait, uint64_t deadline, uint8_t *reply, size_t *reply_size, uint16_t *status);
static int u2f_ask(struct pk_hid *hid, uint8_t instruction, uint8_t control, const uint8_t *data, size_t size,
    const struct pk_u2f_wait *wait, int poll, uint8_t *reply, size_t *reply_size, uint16_t *status);
static int u2f_cancelled(const struct pk_u2f_wait *wait);
static uint64_t u2f_now_ms(void);
static void u2f_sleep_ms(unsigned milliseconds);
static int u2f_der_item_size(const uint8_t *data, size_t size, size_t *length);
static int u2f_der_whole(const uint8_t *data, size_t size, size_t capacity);
static void u2f_put_party(const uint8_t *application, uint8_t flags, uint32_t counter, uint8_t *data);

/* Registers a new key handle for an application (U2F_REGISTER). */
int
pk_u2f_register(
	struct pk_hid *hid,
	const uint8_t *challenge,
	const uint8_t *application,
	const struct pk_u2f_wait *wait,
	struct pk_u2f_registration *registration)
{
	uint8_t data[2U * PK_U2F_PARAMETER_SIZE];
	uint8_t reply[U2F_REPLY_MAX];
	size_t reply_size;
	size_t offset;
	size_t length;
	size_t handle_size;
	uint8_t x[PK_P256_SIZE];
	uint8_t y[PK_P256_SIZE];
	uint16_t status;
	int valid;
	int error;

	/* The parameters: the challenge, then the application. */
	memset(registration, 0, sizeof(*registration));
	if (hid == NULL || challenge == NULL || application == NULL)
		return EINVAL;
	memcpy(data, challenge, PK_U2F_PARAMETER_SIZE);
	memcpy(data + PK_U2F_PARAMETER_SIZE, application, PK_U2F_PARAMETER_SIZE);

	/* The command, asked again while the key waits for a touch. */
	reply_size = 0U;
	status = 0U;
	error = u2f_ask(hid, PK_U2F_REGISTER, 0U, data, sizeof(data), wait, 1, reply, &reply_size, &status);
	registration->status = status;
	if (error != 0)
		return error;

	/* The reserved byte, the public key (an uncompressed point on the curve), and the key handle. */
	if (reply_size < U2F_REGISTER_MIN || reply[0] != U2F_REGISTER_RESERVED || reply[1] != 0x04U)
		return EBADMSG;
	memcpy(registration->public_key, reply + 1U, PK_U2F_PUBLIC_KEY_SIZE);
	memcpy(x, reply + 2U, PK_P256_SIZE);
	memcpy(y, reply + 2U + PK_P256_SIZE, PK_P256_SIZE);
	valid = pk_crypto_p256_valid(x, y);
	if (!valid)
		return EBADMSG;
	handle_size = reply[1U + PK_U2F_PUBLIC_KEY_SIZE];
	offset = U2F_REGISTER_MIN;
	if (handle_size == 0U || handle_size > reply_size - offset)
		return EBADMSG;
	memcpy(registration->key_handle, reply + offset, handle_size);
	registration->key_handle_size = handle_size;
	offset += handle_size;

	/* The attestation certificate: one DER sequence, whose own length says where it ends. */
	error = u2f_der_item_size(reply + offset, reply_size - offset, &length);
	if (error != 0 || length > sizeof(registration->certificate))
		return EBADMSG;
	memcpy(registration->certificate, reply + offset, length);
	registration->certificate_size = length;
	offset += length;

	/* The signature, the rest. */
	length = reply_size - offset;
	if (length == 0U || length > sizeof(registration->signature))
		return EBADMSG;
	memcpy(registration->signature, reply + offset, length);
	registration->signature_size = length;

	/* Succeeded: the registration. */
	return 0;
}

/*
 * Authenticates with a key handle (U2F_AUTHENTICATE).  control is
 * PK_U2F_ENFORCE (sign once the user touches the key), PK_U2F_CHECK_ONLY
 * (no touch, no signature: 0 with status 0x6985 when the key handle is the
 * key's, EPROTO with status 0x6a80 when it is not) or PK_U2F_DONT_ENFORCE
 * (sign without a touch, for the keys that allow it).
 */
int
pk_u2f_authenticate(
	struct pk_hid *hid,
	unsigned control,
	const uint8_t *challenge,
	const uint8_t *application,
	const uint8_t *key_handle,
	size_t key_handle_size,
	const struct pk_u2f_wait *wait,
	struct pk_u2f_authentication *authentication)
{
	uint8_t data[2U * PK_U2F_PARAMETER_SIZE + 1U + PK_U2F_KEY_HANDLE_MAX];
	uint8_t reply[U2F_REPLY_MAX];
	size_t reply_size;
	size_t size;
	size_t length;
	uint16_t status;
	int poll;
	int error;

	/* The control byte, the parameters and the key handle. */
	memset(authentication, 0, sizeof(*authentication));
	if (hid == NULL || challenge == NULL || application == NULL || key_handle == NULL)
		return EINVAL;
	if (control != PK_U2F_ENFORCE && control != PK_U2F_CHECK_ONLY && control != PK_U2F_DONT_ENFORCE)
		return EINVAL;
	if (key_handle_size == 0U || key_handle_size > PK_U2F_KEY_HANDLE_MAX)
		return EINVAL;

	/* The data: the challenge, the application, the key handle's length and the key handle. */
	memcpy(data, challenge, PK_U2F_PARAMETER_SIZE);
	memcpy(data + PK_U2F_PARAMETER_SIZE, application, PK_U2F_PARAMETER_SIZE);
	data[2U * PK_U2F_PARAMETER_SIZE] = (uint8_t)key_handle_size;
	memcpy(data + 2U * PK_U2F_PARAMETER_SIZE + 1U, key_handle, key_handle_size);
	size = 2U * PK_U2F_PARAMETER_SIZE + 1U + key_handle_size;

	/* The command: only the one that signs on a touch is asked again while the key waits. */
	poll = control == PK_U2F_ENFORCE;
	reply_size = 0U;
	status = 0U;
	error = u2f_ask(hid, PK_U2F_AUTHENTICATE, (uint8_t)control, data, size, wait, poll, reply, &reply_size, &status);
	authentication->status = status;
	if (control == PK_U2F_CHECK_ONLY && error == EPROTO && status == PK_U2F_SW_CONDITIONS_NOT_SATISFIED)
		return 0;
	if (error != 0)
		return error;

	/* The presence byte, the counter, and the signature, the rest. */
	if (reply_size < U2F_AUTHENTICATE_MIN)
		return EBADMSG;
	authentication->presence = reply[0];
	authentication->counter = ((uint32_t)reply[1] << 24U) | ((uint32_t)reply[2] << 16U) |
	    ((uint32_t)reply[3] << 8U) | (uint32_t)reply[4];
	length = reply_size - U2F_AUTHENTICATE_MIN;
	if (length == 0U || length > sizeof(authentication->signature))
		return EBADMSG;
	memcpy(authentication->signature, reply + U2F_AUTHENTICATE_MIN, length);
	authentication->signature_size = length;

	/* Succeeded: the assertion. */
	return 0;
}

/*
 * Makes of a registration the credential a CTAP2 key would have answered
 * (CTAP 2.1 section 10.2): the authenticator data of the application's
 * hash, the flags UP and AT, a count of 0, an AAGUID of zeros, the key
 * handle as the credential's ID and the public key in COSE form; the format
 * "fido-u2f", and its statement of the signature and the certificate.
 * Returns 0, EINVAL, EBADMSG for a registration that is not well formed,
 * or EIO.
 */
int
pk_u2f_credential(
	const uint8_t *application,
	const struct pk_u2f_registration *registration,
	struct pk_made_credential *credential)
{
	struct pk_cbor_writer writer;
	const uint8_t *x;
	const uint8_t *y;
	size_t offset;
	int valid;
	int error;

	/* The parts of the registration: a point on the curve, a key handle, a certificate and a signature. */
	if (application == NULL || registration == NULL || credential == NULL)
		return EINVAL;
	memset(credential, 0, sizeof(*credential));
	if (registration->key_handle_size == 0U || registration->key_handle_size > sizeof(registration->key_handle))
		return EBADMSG;
	error = u2f_der_whole(registration->certificate, registration->certificate_size, sizeof(registration->certificate));
	if (error != 0)
		return error;
	error = u2f_der_whole(registration->signature, registration->signature_size, sizeof(registration->signature));
	if (error != 0)
		return error;
	if (registration->public_key[0] != 0x04U)
		return EBADMSG;
	x = registration->public_key + 1U;
	y = registration->public_key + 1U + PK_P256_SIZE;
	valid = pk_crypto_p256_valid(x, y);
	if (!valid)
		return EBADMSG;

	/* The public key: {1: EC2, 3: ES256, -1: P-256, -2: x, -3: y}. */
	pk_cbor_writer_init(&writer, credential->cose_key, sizeof(credential->cose_key));
	pk_cbor_put_map(&writer, 5U);
	pk_cbor_put_integer(&writer, 1);
	pk_cbor_put_integer(&writer, 2);
	pk_cbor_put_integer(&writer, 3);
	pk_cbor_put_integer(&writer, PK_COSE_ES256);
	pk_cbor_put_integer(&writer, -1);
	pk_cbor_put_integer(&writer, 1);
	pk_cbor_put_integer(&writer, -2);
	pk_cbor_put_bytes(&writer, x, PK_P256_SIZE);
	pk_cbor_put_integer(&writer, -3);
	pk_cbor_put_bytes(&writer, y, PK_P256_SIZE);
	if (writer.error != 0 || writer.length != U2F_COSE_KEY_SIZE)
		return EIO;
	credential->cose_key_size = writer.length;

	/* The credential: its ID, its flags, and a count the key has not given. */
	memcpy(credential->id, registration->key_handle, registration->key_handle_size);
	credential->id_size = registration->key_handle_size;
	credential->flags = PK_FLAG_UP | PK_FLAG_AT;
	credential->sign_count = 0U;

	/* The authenticator data: the fixed part, the AAGUID (zeros already), the ID's length, the ID and the key. */
	u2f_put_party(application, credential->flags, credential->sign_count, credential->auth_data);
	offset = PK_AUTH_DATA_MIN + U2F_AAGUID_SIZE;
	credential->auth_data[offset] = (uint8_t)(credential->id_size >> 8U);
	credential->auth_data[offset + 1U] = (uint8_t)credential->id_size;
	offset += 2U;
	memcpy(credential->auth_data + offset, credential->id, credential->id_size);
	offset += credential->id_size;
	memcpy(credential->auth_data + offset, credential->cose_key, credential->cose_key_size);
	offset += credential->cose_key_size;
	credential->auth_data_size = offset;

	/* The attestation: {"sig": the signature, "x5c": [the certificate]}. */
	memcpy(credential->fmt, U2F_FORMAT, sizeof(U2F_FORMAT));
	pk_cbor_writer_init(&writer, credential->att_stmt, sizeof(credential->att_stmt));
	pk_cbor_put_map(&writer, 2U);
	pk_cbor_put_text(&writer, "sig", 3U);
	pk_cbor_put_bytes(&writer, registration->signature, registration->signature_size);
	pk_cbor_put_text(&writer, "x5c", 3U);
	pk_cbor_put_array(&writer, 1U);
	pk_cbor_put_bytes(&writer, registration->certificate, registration->certificate_size);
	if (writer.error != 0)
		return EIO;
	credential->att_stmt_size = writer.length;

	/* Succeeded: the credential. */
	return 0;
}

/*
 * Makes of an authentication the assertion a CTAP2 key would have answered
 * (CTAP 2.1 section 10.3): the key handle as the credential, the
 * authenticator data of the application's hash, the presence and the
 * counter, and the signature.  The application is the one the key signed
 * for (the relying party's, or the application ID's).  Returns 0, EINVAL,
 * or EBADMSG for an authentication that is not well formed (one that only
 * checked the key handle has no signature).
 */
int
pk_u2f_assertion(
	const uint8_t *application,
	const uint8_t *key_handle,
	size_t key_handle_size,
	const struct pk_u2f_authentication *authentication,
	struct pk_assertion_reply *reply)
{
	uint8_t flags;
	int error;

	/* The key handle that signed, and the signature. */
	if (application == NULL || key_handle == NULL || authentication == NULL || reply == NULL)
		return EINVAL;
	memset(reply, 0, sizeof(*reply));
	if (key_handle_size == 0U || key_handle_size > PK_U2F_KEY_HANDLE_MAX)
		return EINVAL;
	error = u2f_der_whole(authentication->signature, authentication->signature_size, sizeof(authentication->signature));
	if (error != 0)
		return error;

	/* The credential and the signature. */
	memcpy(reply->credential_id, key_handle, key_handle_size);
	reply->credential_id_size = key_handle_size;
	memcpy(reply->signature, authentication->signature, authentication->signature_size);
	reply->signature_size = authentication->signature_size;

	/* The authenticator data: the fixed part alone. */
	flags = (uint8_t)(authentication->presence & U2F_PRESENCE_FLAGS);
	u2f_put_party(application, flags, authentication->counter, reply->auth_data);
	reply->auth_data_size = PK_AUTH_DATA_MIN;

	/* Succeeded: the assertion. */
	return 0;
}

/*
 * Sends one command and waits for its answer: 0 with the answer's data
 * (status 0x9000), EPROTO with the status, ETIMEDOUT or ECANCELED.  With
 * poll, the status "test of user presence required" is asked again after
 * PK_U2F_POLL_MS, with the wait's keepalive told each time.
 */
static int
u2f_ask(
	struct pk_hid *hid,
	uint8_t instruction,
	uint8_t control,
	const uint8_t *data,
	size_t size,
	const struct pk_u2f_wait *wait,
	int poll,
	uint8_t *reply,
	size_t *reply_size,
	uint16_t *status)
{
	uint64_t deadline;
	unsigned timeout;
	int error;

	/* The time to wait for the touch. */
	timeout = U2F_WAIT_DEFAULT_MS;
	if (wait != NULL && wait->timeout_ms != 0U)
		timeout = wait->timeout_ms;
	deadline = u2f_now_ms() + timeout;

	/* Ask, and ask again while the key says that it waits for a touch. */
	for (;;) {
		if (u2f_cancelled(wait))
			return ECANCELED;
		if (poll && wait != NULL && wait->keepalive != NULL)
			wait->keepalive(wait->keepalive_context, PK_HID_KEEPALIVE_UP_NEEDED);
		error = u2f_exchange(hid, instruction, control, data, size, wait, deadline, reply, reply_size, status);
		if (error != 0)
			return error;
		if (*status == PK_U2F_SW_OK)
			return 0;
		if (!poll || *status != PK_U2F_SW_CONDITIONS_NOT_SATISFIED)
			return EPROTO;

		/* Waits for the touch, until the deadline. */
		if (u2f_now_ms() + PK_U2F_POLL_MS >= deadline)
			return ETIMEDOUT;
		u2f_sleep_ms(PK_U2F_POLL_MS);
	}
}

/* One APDU and its answer's data and status. */
static int
u2f_exchange(
	struct pk_hid *hid,
	uint8_t instruction,
	uint8_t control,
	const uint8_t *data,
	size_t size,
	const struct pk_u2f_wait *wait,
	uint64_t deadline,
	uint8_t *reply,
	size_t *reply_size,
	uint16_t *status)
{
	uint8_t apdu[U2F_APDU_MAX];
	uint8_t answer[U2F_REPLY_MAX + 2U];
	uint8_t answer_command;
	size_t answer_size;
	uint64_t now;
	unsigned left;
	int error;

	/* A key without U2F has no message command. */
	if ((hid->capabilities & PK_HID_CAPABILITY_NMSG) != 0U)
		return ENOTSUP;

	/* The extended APDU: CLA 0, INS, P1 (the control), P2 0, then 0 and Lc, the data, and Le 0. */
	if (size + U2F_HEADER + U2F_TRAILER > sizeof(apdu))
		return EINVAL;
	apdu[0] = 0x00U;
	apdu[1] = instruction;
	apdu[2] = control;
	apdu[3] = 0x00U;
	apdu[4] = 0x00U;
	apdu[5] = (uint8_t)(size >> 8U);
	apdu[6] = (uint8_t)size;
	memcpy(apdu + U2F_HEADER, data, size);
	apdu[U2F_HEADER + size] = 0x00U;
	apdu[U2F_HEADER + size + 1U] = 0x00U;

	/* The time left of the wait. */
	now = u2f_now_ms();
	if (now >= deadline)
		return ETIMEDOUT;
	left = (unsigned)(deadline - now);

	/* The transaction: the key answers at once, with a touch or not. */
	answer_size = 0U;
	error = pk_hid_transact(hid, PK_HID_MSG, apdu, size + U2F_HEADER + U2F_TRAILER, &answer_command, answer,
	    sizeof(answer), &answer_size, left, wait != NULL ? wait->keepalive : NULL,
	    wait != NULL ? wait->keepalive_context : NULL);
	if (error != 0)
		return error;

	/* An ERROR answer: a busy channel, or another failure of the transport. */
	if (answer_command == PK_HID_ERROR) {
		if (answer_size >= 1U && answer[0] == PK_HID_ERR_CHANNEL_BUSY)
			return EBUSY;
		return EIO;
	}
	if (answer_command != PK_HID_MSG || answer_size < 2U)
		return EBADMSG;

	/* The status is the last two bytes, the data what is before. */
	*status = (uint16_t)(((unsigned)answer[answer_size - 2U] << 8U) | answer[answer_size - 1U]);
	*reply_size = answer_size - 2U;
	memcpy(reply, answer, *reply_size);

	/* Succeeded: the answer. */
	return 0;
}

/* Tells whether the caller has asked to stop the wait. */
static int
u2f_cancelled(
	const struct pk_u2f_wait *wait)
{
	int stopped;

	/* No wait, no function: not asked. */
	if (wait == NULL || wait->cancelled == NULL)
		return 0;

	/* The caller's answer. */
	stopped = wait->cancelled(wait->cancelled_context);
	return stopped != 0;
}

/* Gives the monotonic clock in milliseconds. */
static uint64_t
u2f_now_ms(
	void)
{
	struct timespec now;

	/* The clock, which a change of the time of day does not move. */
	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000U + (uint64_t)now.tv_nsec / 1000000U;
}

/* Sleeps for some milliseconds. */
static void
u2f_sleep_ms(
	unsigned milliseconds)
{
	struct timespec time;

	/* The time; a signal that cuts it short only asks again sooner. */
	time.tv_sec = (time_t)(milliseconds / 1000U);
	time.tv_nsec = (long)(milliseconds % 1000U) * 1000000L;
	(void)nanosleep(&time, NULL);
}

/*
 * Gives the size of the DER item (a sequence: tag 0x30) that starts the data,
 * its header and its content.  Returns 0 or EBADMSG.
 */
static int
u2f_der_item_size(
	const uint8_t *data,
	size_t size,
	size_t *length)
{
	size_t content;
	size_t header;
	size_t count;
	size_t index;

	/* A sequence's tag and the first byte of its length. */
	if (size < 2U || data[0] != 0x30U)
		return EBADMSG;

	/* A short length is its own byte; a long one says in 1 to 2 bytes how many bytes follow. */
	if (data[1] < 0x80U) {
		header = 2U;
		content = data[1];
	} else {
		count = (size_t)(data[1] & 0x7fU);
		if (count == 0U || count > 2U || size < 2U + count)
			return EBADMSG;
		content = 0U;
		for (index = 0U; index < count; index++)
			content = (content << 8U) | data[2U + index];
		header = 2U + count;
	}

	/* The whole item is there. */
	if (content > size - header)
		return EBADMSG;

	/* Succeeded: the header and the content. */
	*length = header + content;
	return 0;
}

/* Checks that a piece of an answer, size bytes of the capacity it has, is one DER sequence and nothing more. */
static int
u2f_der_whole(
	const uint8_t *data,
	size_t size,
	size_t capacity)
{
	size_t length;
	int error;

	/* Its size is one it can have. */
	if (size > capacity)
		return EBADMSG;

	/* The sequence is all of it. */
	error = u2f_der_item_size(data, size, &length);
	if (error != 0)
		return error;
	if (length != size)
		return EBADMSG;

	/* Succeeded: one whole sequence. */
	return 0;
}

/* Writes the fixed part of an authenticator data (PK_AUTH_DATA_MIN bytes): the hash, the flags, the count. */
static void
u2f_put_party(
	const uint8_t *application,
	uint8_t flags,
	uint32_t counter,
	uint8_t *data)
{
	/* The count is big-endian. */
	memcpy(data, application, PK_SHA256_SIZE);
	data[PK_SHA256_SIZE] = flags;
	data[PK_SHA256_SIZE + 1U] = (uint8_t)(counter >> 24U);
	data[PK_SHA256_SIZE + 2U] = (uint8_t)(counter >> 16U);
	data[PK_SHA256_SIZE + 3U] = (uint8_t)(counter >> 8U);
	data[PK_SHA256_SIZE + 4U] = (uint8_t)counter;
}
