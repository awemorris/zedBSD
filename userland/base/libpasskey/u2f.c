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
 * of 0; the answer is its data and the two status bytes.
 */

#include "u2f.h"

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

static int u2f_exchange(struct pk_hid *hid, uint8_t instruction, uint8_t control, const uint8_t *data, size_t size,
    const struct pk_u2f_wait *wait, uint64_t deadline, uint8_t *reply, size_t *reply_size, uint16_t *status);
static int u2f_ask(struct pk_hid *hid, uint8_t instruction, uint8_t control, const uint8_t *data, size_t size,
    const struct pk_u2f_wait *wait, int poll, uint8_t *reply, size_t *reply_size, uint16_t *status);
static int u2f_cancelled(const struct pk_u2f_wait *wait);
static uint64_t u2f_now_ms(void);
static void u2f_sleep_ms(unsigned milliseconds);
static int u2f_der_item_size(const uint8_t *data, size_t size, size_t *length);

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
