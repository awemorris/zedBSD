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
 * Not implemented yet.
 */

#include "userland/base/libsecurity/tpm2.h"

#include <errno.h>
#include <stddef.h>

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
 */
int
tpm2_parent_open(
	struct tpm2_parent *parent,
	struct tpm2_device *device,
	int *result)
{
	(void)parent;
	(void)device;
	(void)result;

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Unloads the parent key.
 */
void
tpm2_parent_close(
	struct tpm2_parent *parent,
	struct tpm2_device *device)
{
	(void)parent;
	(void)device;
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
 * Unloads a key.
 */
void
tpm2_handle_close(
	struct tpm2_device *device,
	uint32_t handle)
{
	(void)device;
	(void)handle;
}
