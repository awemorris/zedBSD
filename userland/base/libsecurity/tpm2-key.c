/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libsecurity's use of the chip (tpm2.h): the chip's count of wrong tries,
 * the parent key made for each use, and the signing key under it.
 *
 * The count, the signing key and its use are not implemented yet.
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

static int tpm2_parent_read(struct tpm2_parent *parent, struct tpm2_device *device, struct tpm2_reader *reader);

/*
 * Reads the chip's count of wrong tries and its settings.
 */
int
tpm2_lockout_read(
	struct tpm2_device *device,
	struct tpm2_lockout *lockout)
{
	(void)device;
	(void)lockout;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells whether the chip's settings make a short number a defence.
 */
int
tpm2_lockout_fit(
	const struct tpm2_lockout *lockout)
{
	(void)lockout;

	/* Not implemented yet. */
	return 0;
}

/*
 * Tells how many wrong tries are left before zedBSD stops by itself.
 */
uint32_t
tpm2_lockout_left(
	const struct tpm2_lockout *lockout)
{
	(void)lockout;

	/* Not implemented yet. */
	return 0U;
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
	(void)session;
	(void)device;
	(void)parent;
	(void)auth;
	(void)auth_size;
	(void)public_part;
	(void)private_part;
	(void)result;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Loads a signing key.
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
	(void)session;
	(void)device;
	(void)parent;
	(void)public_part;
	(void)private_part;
	(void)handle;
	(void)result;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Signs a hash with a loaded key.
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
	(void)session;
	(void)device;
	(void)public_part;
	(void)handle;
	(void)auth;
	(void)auth_size;
	(void)hash;
	(void)signature;
	(void)result;

	/* Not implemented yet. */
	return ENOSYS;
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
