/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys, signatures and encryption of an SMB 2.1 or 3.x session
 * (MS-SMB2 3.1.4).  See smb-crypto.h.
 */

#include <errno.h>

#include "userland/base/libsmbclient/smb-crypto.h"

/*
 * Takes one more message into the negotiation hash.
 */
void
smb_preauth_add(
	uint8_t *value,
	const uint8_t *message,
	size_t size)
{
	/* Not written yet. */
	(void)value;
	(void)message;
	(void)size;
}

/*
 * Makes the keys of a session.
 */
int
smb_keys_make(
	uint16_t dialect,
	uint16_t cipher,
	const uint8_t *session_key,
	const uint8_t *preauth,
	struct smb_keys *keys)
{
	/* Not written yet. */
	(void)dialect;
	(void)cipher;
	(void)session_key;
	(void)preauth;
	(void)keys;
	return EINVAL;
}

/*
 * Wipes the keys of a session.
 */
void
smb_keys_clear(
	struct smb_keys *keys)
{
	/* Not written yet. */
	(void)keys;
}

/*
 * Makes a signer.
 */
int
smb_signer_init(
	struct smb_signer *signer,
	uint16_t algorithm,
	const uint8_t *key)
{
	/* Not written yet. */
	(void)signer;
	(void)algorithm;
	(void)key;
	return EINVAL;
}

/*
 * Signs one message.
 */
void
smb_sign(
	struct smb_signer *signer,
	uint8_t *message,
	size_t size)
{
	/* Not written yet. */
	(void)signer;
	(void)message;
	(void)size;
}

/*
 * Checks the signature of one message.
 */
int
smb_sign_check(
	struct smb_signer *signer,
	uint8_t *message,
	size_t size)
{
	/* Not written yet. */
	(void)signer;
	(void)message;
	(void)size;
	return EINVAL;
}

/*
 * Wipes a signer.
 */
void
smb_signer_clear(
	struct smb_signer *signer)
{
	/* Not written yet. */
	(void)signer;
}

/*
 * Makes a sealer.
 */
int
smb_sealer_init(
	struct smb_sealer *sealer,
	uint16_t cipher,
	const uint8_t *key)
{
	/* Not written yet. */
	(void)sealer;
	(void)cipher;
	(void)key;
	return EINVAL;
}

/*
 * Encrypts the messages of a frame.
 */
int
smb_seal(
	struct smb_sealer *sealer,
	uint64_t session,
	uint8_t *frame,
	size_t size)
{
	/* Not written yet. */
	(void)sealer;
	(void)session;
	(void)frame;
	(void)size;
	return EINVAL;
}

/*
 * Decrypts a frame.
 */
int
smb_unseal(
	struct smb_sealer *sealer,
	uint64_t session,
	uint8_t *frame,
	size_t size)
{
	/* Not written yet. */
	(void)sealer;
	(void)session;
	(void)frame;
	(void)size;
	return EINVAL;
}

/*
 * Wipes a sealer.
 */
void
smb_sealer_clear(
	struct smb_sealer *sealer)
{
	/* Not written yet. */
	(void)sealer;
}
