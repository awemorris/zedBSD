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
#include <string.h>

#include "userland/base/libcrypto/cryc-hash.h"
#include "userland/base/libcrypto/cryc.h"
#include "userland/base/libsmbclient/smb-client.h"
#include "userland/base/libsmbclient/smb-crypto.h"
#include "userland/base/libsmbclient/smb-wire.h"

/* The size of a session key, of a signing key and of a signature. */
#define SESSION_KEY_SIZE	16U
#define SIGNING_KEY_SIZE	16U
#define SIGNATURE_SIZE		16U

/* Where the fields of a header are that the signature needs (MS-SMB2 2.2.1). */
#define HEADER_COMMAND		12U
#define HEADER_FLAGS		16U
#define HEADER_MESSAGE_ID	24U
#define HEADER_SIGNATURE	48U

/* Where the fields of the transform header are (2.2.41); the data that is authenticated runs from the nonce. */
#define TRANSFORM_TAG		4U
#define TRANSFORM_NONCE		20U
#define TRANSFORM_LENGTH	36U
#define TRANSFORM_RESERVED	40U
#define TRANSFORM_FLAGS		42U
#define TRANSFORM_SESSION	44U
#define TRANSFORM_AAD_SIZE	(SMB_TRANSFORM_SIZE - TRANSFORM_NONCE)

/* The flags of an encrypted frame and the nonce size of AES-CCM. */
#define TRANSFORM_ENCRYPTED	1U
#define CCM_NONCE_SIZE		11U

/* The tag of both ciphers. */
#define TAG_SIZE		16U

/* The bits of the last four bytes of a GMAC nonce (3.1.4.1): sent by the server, and a CANCEL. */
#define GMAC_FROM_SERVER	1U
#define GMAC_CANCEL		2U

/* The marks of an encrypted frame and of a message. */
static const uint8_t transform_mark[4] = { 0xfdU, 'S', 'M', 'B' };
static const uint8_t message_mark[4] = { 0xfeU, 'S', 'M', 'B' };

static uint32_t key_bits(uint16_t cipher);
static int derive_key(const uint8_t *session_key, const char *label, size_t label_size,
    const uint8_t *context, size_t context_size, uint32_t bits, uint8_t *out, size_t out_size);
static void compute_signature(struct smb_signer *signer, const uint8_t *message, size_t size, uint8_t *signature);

/*
 * Takes one more message into the negotiation hash: value = SHA-512(value
 * || message), with value starting as SMB_PREAUTH_SIZE zeros.
 */
void
smb_preauth_add(
	uint8_t *value,
	const uint8_t *message,
	size_t size)
{
	struct cryc_hash hash;

	/* Starts SHA-512, which is always there. */
	(void)cryc_hash_init(&hash, CRYC_HASH_SHA512);

	/* Hashes what was there and the message over it. */
	cryc_hash_update(&hash, value, SMB_PREAUTH_SIZE);
	cryc_hash_update(&hash, message, size);
	cryc_hash_final(&hash, value);
}

/*
 * Makes the keys of a session from its session key (MS-SMB2 3.1.4.2,
 * 3.2.5.3.1).
 */
int
smb_keys_make(
	uint16_t dialect,
	uint16_t cipher,
	const uint8_t *session_key,
	const uint8_t *preauth,
	struct smb_keys *keys)
{
	uint32_t bits;
	size_t cipher_size;
	int error;

	/* Starts with no keys. */
	memset(keys, 0, sizeof(*keys));

	/* Refuses a cipher that is not one. */
	if (cipher > SMB_CIPHER_AES256_GCM)
		return EINVAL;

	/* Refuses a dialect that is not one. */
	if (dialect != SMB_DIALECT_210 && dialect != SMB_DIALECT_300 &&
	    dialect != SMB_DIALECT_302 && dialect != SMB_DIALECT_311)
		return EINVAL;

	/* With 2.1 the session key signs and nothing is encrypted. */
	if (dialect == SMB_DIALECT_210) {
		memcpy(keys->signing, session_key, SIGNING_KEY_SIZE);
		return 0;
	}

	/* Takes the length of the cipher keys and of their derivation. */
	bits = key_bits(cipher);
	cipher_size = 0U;
	if (cipher != 0U)
		cipher_size = bits / 8U;

	/* 3.1.1 binds the keys to the hash over the negotiation. */
	if (dialect == SMB_DIALECT_311) {
		error = derive_key(session_key, "SMBSigningKey", sizeof("SMBSigningKey"),
		    preauth, SMB_PREAUTH_SIZE, SIGNING_KEY_SIZE * 8U, keys->signing, sizeof(keys->signing));
		if (error == 0 && cipher_size != 0U)
			error = derive_key(session_key, "SMBC2SCipherKey", sizeof("SMBC2SCipherKey"),
			    preauth, SMB_PREAUTH_SIZE, bits, keys->sending, cipher_size);
		if (error == 0 && cipher_size != 0U)
			error = derive_key(session_key, "SMBS2CCipherKey", sizeof("SMBS2CCipherKey"),
			    preauth, SMB_PREAUTH_SIZE, bits, keys->receiving, cipher_size);
	} else {
		/* 3.0 and 3.0.2 use fixed contexts, their NUL included. */
		error = derive_key(session_key, "SMB2AESCMAC", sizeof("SMB2AESCMAC"),
		    (const uint8_t *)"SmbSign", sizeof("SmbSign"), SIGNING_KEY_SIZE * 8U,
		    keys->signing, sizeof(keys->signing));
		if (error == 0 && cipher_size != 0U)
			error = derive_key(session_key, "SMB2AESCCM", sizeof("SMB2AESCCM"),
			    (const uint8_t *)"ServerIn ", sizeof("ServerIn "), bits, keys->sending, cipher_size);
		if (error == 0 && cipher_size != 0U)
			error = derive_key(session_key, "SMB2AESCCM", sizeof("SMB2AESCCM"),
			    (const uint8_t *)"ServerOut", sizeof("ServerOut"), bits, keys->receiving, cipher_size);
	}

	/* Leaves no keys behind a failure. */
	if (error != 0) {
		smb_keys_clear(keys);
		return error;
	}

	/* Succeeded: says how long the cipher keys are. */
	keys->cipher_size = cipher_size;
	return 0;
}

/*
 * Wipes the keys of a session.
 */
void
smb_keys_clear(
	struct smb_keys *keys)
{
	/* Overwrites all of them. */
	cryc_wipe(keys, sizeof(*keys));
}

/*
 * Makes a signer with one of SMB_SIGNING_* and the signing key of a session.
 */
int
smb_signer_init(
	struct smb_signer *signer,
	uint16_t algorithm,
	const uint8_t *key)
{
	int error;

	/* Starts empty, with the key kept for HMAC. */
	memset(signer, 0, sizeof(*signer));
	signer->algorithm = algorithm;
	memcpy(signer->key, key, SIGNING_KEY_SIZE);

	/* Expands the key in the form the algorithm takes. */
	switch (algorithm) {
	case SMB_SIGNING_HMAC_SHA256:
		error = 0;
		break;
	case SMB_SIGNING_AES_CMAC:
		error = cryc_cmac_init(&signer->cmac, key, SIGNING_KEY_SIZE);
		break;
	case SMB_SIGNING_AES_GMAC:
		error = cryc_gcm_init(&signer->gcm, key, SIGNING_KEY_SIZE);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Leaves nothing of the key behind a refusal. */
	if (error != 0) {
		smb_signer_clear(signer);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Signs one message in place: sets SMB_HEADER_SIGNED and writes the
 * signature (MS-SMB2 3.1.4.1).  A message shorter than a header is left
 * as it is.
 */
void
smb_sign(
	struct smb_signer *signer,
	uint8_t *message,
	size_t size)
{
	uint8_t signature[SIGNATURE_SIZE];
	uint32_t flags;

	/* Leaves what has no header. */
	if (size < SMB_HEADER_SIZE)
		return;

	/* Says the message is signed, which the signature covers. */
	flags = smb_get32(message + HEADER_FLAGS);
	smb_put32(message + HEADER_FLAGS, flags | SMB_HEADER_SIGNED);

	/* Computes over a signature of zeros and writes it. */
	memset(message + HEADER_SIGNATURE, 0, SIGNATURE_SIZE);
	compute_signature(signer, message, size, signature);
	memcpy(message + HEADER_SIGNATURE, signature, SIGNATURE_SIZE);
	cryc_wipe(signature, sizeof(signature));
}

/*
 * Checks the signature of one message, which is as before when this
 * returns.
 */
int
smb_sign_check(
	struct smb_signer *signer,
	uint8_t *message,
	size_t size)
{
	uint8_t received[SIGNATURE_SIZE];
	uint8_t expected[SIGNATURE_SIZE];
	uint32_t flags;
	int equal;

	/* Refuses what has no header. */
	if (size < SMB_HEADER_SIZE)
		return EBADMSG;

	/* Refuses an unsigned message. */
	flags = smb_get32(message + HEADER_FLAGS);
	if ((flags & SMB_HEADER_SIGNED) == 0U)
		return EBADMSG;

	/* Computes over a signature of zeros, then puts the received one back. */
	memcpy(received, message + HEADER_SIGNATURE, SIGNATURE_SIZE);
	memset(message + HEADER_SIGNATURE, 0, SIGNATURE_SIZE);
	compute_signature(signer, message, size, expected);
	memcpy(message + HEADER_SIGNATURE, received, SIGNATURE_SIZE);

	/* Compares in constant time. */
	equal = cryc_ct_equal(expected, received, SIGNATURE_SIZE);
	cryc_wipe(expected, sizeof(expected));
	if (!equal)
		return EBADMSG;

	/* Succeeded: the signature is right. */
	return 0;
}

/*
 * Wipes a signer.
 */
void
smb_signer_clear(
	struct smb_signer *signer)
{
	/* Overwrites the key and everything expanded from it. */
	cryc_wipe(signer, sizeof(*signer));
}

/*
 * Makes a sealer for one direction with one of SMB_CIPHER_* and its key.
 */
int
smb_sealer_init(
	struct smb_sealer *sealer,
	uint16_t cipher,
	const uint8_t *key)
{
	int error;

	/* Starts empty, with a count of 0. */
	memset(sealer, 0, sizeof(*sealer));
	sealer->cipher = cipher;

	/* Expands the key of the cipher. */
	switch (cipher) {
	case SMB_CIPHER_AES128_CCM:
		error = cryc_ccm_init(&sealer->ccm, key, 16U);
		break;
	case SMB_CIPHER_AES128_GCM:
		error = cryc_gcm_init(&sealer->gcm, key, 16U);
		break;
	case SMB_CIPHER_AES256_CCM:
		error = cryc_ccm_init(&sealer->ccm, key, 32U);
		break;
	case SMB_CIPHER_AES256_GCM:
		error = cryc_gcm_init(&sealer->gcm, key, 32U);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* Leaves nothing of the key behind a refusal. */
	if (error != 0) {
		smb_sealer_clear(sealer);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Encrypts the messages of a frame in place and writes the transform header
 * in front of them (MS-SMB2 3.1.4.3).  Each call takes the next nonce.
 */
int
smb_seal(
	struct smb_sealer *sealer,
	uint64_t session,
	uint8_t *frame,
	size_t size)
{
	uint8_t *data;
	uint8_t *nonce;
	int error;

	/* Writes nothing when the nonces are used up or the length has no field. */
	if (sealer->count == UINT64_MAX || (uint64_t)size > UINT32_MAX)
		return EOVERFLOW;

	/* Writes the header: the mark, the nonce from the count, the length and the session. */
	nonce = frame + TRANSFORM_NONCE;
	data = frame + SMB_TRANSFORM_SIZE;
	memset(frame, 0, SMB_TRANSFORM_SIZE);
	memcpy(frame, transform_mark, sizeof(transform_mark));
	smb_put64(nonce, sealer->count);
	smb_put32(frame + TRANSFORM_LENGTH, (uint32_t)size);
	smb_put16(frame + TRANSFORM_FLAGS, TRANSFORM_ENCRYPTED);
	smb_put64(frame + TRANSFORM_SESSION, session);

	/* Spends the nonce before it is used. */
	sealer->count++;

	/* Encrypts in place, authenticating the header from the nonce on. */
	if (sealer->cipher == SMB_CIPHER_AES128_CCM || sealer->cipher == SMB_CIPHER_AES256_CCM)
		error = cryc_ccm_seal(&sealer->ccm, nonce, CCM_NONCE_SIZE, nonce, TRANSFORM_AAD_SIZE,
		    data, size, data, frame + TRANSFORM_TAG, TAG_SIZE);
	else
		error = cryc_gcm_seal(&sealer->gcm, nonce, CRYC_GCM_IV, nonce, TRANSFORM_AAD_SIZE,
		    data, size, data, frame + TRANSFORM_TAG);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Checks the transform header of a frame and decrypts its messages in place
 * (MS-SMB2 3.2.5.1.1); they are then at SMB_TRANSFORM_SIZE.
 */
int
smb_unseal(
	struct smb_sealer *sealer,
	uint64_t session,
	uint8_t *frame,
	size_t size)
{
	uint8_t *data;
	const uint8_t *nonce;
	size_t length;
	uint32_t told;
	uint16_t reserved;
	uint16_t flags;
	uint64_t told_session;
	int differs;
	int error;

	/* There must be room for a header and a message. */
	if (size < SMB_TRANSFORM_SIZE + SMB_HEADER_SIZE)
		return EPROTO;

	/* Refuses what is not an encrypted frame. */
	differs = memcmp(frame, transform_mark, sizeof(transform_mark));
	if (differs != 0)
		return EPROTO;

	/* The length told must be that of the rest of the frame. */
	length = size - SMB_TRANSFORM_SIZE;
	told = smb_get32(frame + TRANSFORM_LENGTH);
	if ((uint64_t)told != (uint64_t)length)
		return EPROTO;

	/* The reserved field and the flags have one value each. */
	reserved = smb_get16(frame + TRANSFORM_RESERVED);
	flags = smb_get16(frame + TRANSFORM_FLAGS);
	if (reserved != 0U || flags != TRANSFORM_ENCRYPTED)
		return EPROTO;

	/* The frame must be of this session. */
	told_session = smb_get64(frame + TRANSFORM_SESSION);
	if (told_session != session)
		return EPROTO;

	/* Decrypts in place, checking the tag. */
	nonce = frame + TRANSFORM_NONCE;
	data = frame + SMB_TRANSFORM_SIZE;
	if (sealer->cipher == SMB_CIPHER_AES128_CCM || sealer->cipher == SMB_CIPHER_AES256_CCM)
		error = cryc_ccm_open(&sealer->ccm, nonce, CCM_NONCE_SIZE, nonce, TRANSFORM_AAD_SIZE,
		    data, length, data, frame + TRANSFORM_TAG, TAG_SIZE);
	else
		error = cryc_gcm_open(&sealer->gcm, nonce, CRYC_GCM_IV, nonce, TRANSFORM_AAD_SIZE,
		    data, length, data, frame + TRANSFORM_TAG);

	/* Gives no byte of a frame that does not check. */
	if (error != 0) {
		memset(data, 0, length);
		return EBADMSG;
	}

	/* What was inside must be messages, not another transform or compression. */
	differs = memcmp(data, message_mark, sizeof(message_mark));
	if (differs != 0)
		return EPROTO;

	/* Succeeded. */
	return 0;
}

/*
 * Wipes a sealer.
 */
void
smb_sealer_clear(
	struct smb_sealer *sealer)
{
	/* Overwrites the key and the count. */
	cryc_wipe(sealer, sizeof(*sealer));
}

/*
 * The length in bits of the derivation of the cipher keys, the "L" of
 * 3.1.4.2: 256 for the ciphers of 256 bits, 128 for the others and without
 * a cipher.  The signing key is always derived with 128.
 */
static uint32_t
key_bits(
	uint16_t cipher)
{
	/* The two ciphers of 256 bits. */
	if (cipher == SMB_CIPHER_AES256_CCM || cipher == SMB_CIPHER_AES256_GCM)
		return 256U;

	/* All the others. */
	return 128U;
}

/*
 * SP 800-108 in counter mode with HMAC-SHA256, one block: the first
 * out_size bytes of HMAC(session_key, 00000001 || label || 00 || context ||
 * bits).  label_size and context_size include the NUL of the words.
 */
static int
derive_key(
	const uint8_t *session_key,
	const char *label,
	size_t label_size,
	const uint8_t *context,
	size_t context_size,
	uint32_t bits,
	uint8_t *out,
	size_t out_size)
{
	static const uint8_t separator[1] = { 0U };
	uint8_t counter[4];
	uint8_t length[4];
	uint8_t digest[32];
	struct cryc_hmac hmac;
	int error;

	/* Keys the MAC with the session key. */
	error = cryc_hmac_init(&hmac, CRYC_HASH_SHA256, session_key, SESSION_KEY_SIZE);
	if (error != 0)
		return error;

	/* Takes the counter 1, the label, the separator, the context and the length. */
	cryc_store_be32(counter, 1U);
	cryc_store_be32(length, bits);
	cryc_hmac_update(&hmac, counter, sizeof(counter));
	cryc_hmac_update(&hmac, (const uint8_t *)label, label_size);
	cryc_hmac_update(&hmac, separator, sizeof(separator));
	cryc_hmac_update(&hmac, context, context_size);
	cryc_hmac_update(&hmac, length, sizeof(length));
	cryc_hmac_final(&hmac, digest);

	/* Gives the first bytes of the one block. */
	memcpy(out, digest, out_size);
	cryc_wipe(digest, sizeof(digest));

	/* Succeeded. */
	return 0;
}

/*
 * The signature of a message whose signature field is zeros, in the
 * algorithm of the signer.
 */
static void
compute_signature(
	struct smb_signer *signer,
	const uint8_t *message,
	size_t size,
	uint8_t *signature)
{
	uint8_t digest[32];
	uint8_t nonce[CRYC_GCM_IV];
	uint32_t flags;
	uint32_t role;
	uint16_t command;

	/* HMAC-SHA256 takes the first 16 bytes of the digest. */
	if (signer->algorithm == SMB_SIGNING_HMAC_SHA256) {
		memset(digest, 0, sizeof(digest));
		(void)cryc_hmac(CRYC_HASH_SHA256, signer->key, sizeof(signer->key), message, size, digest);
		memcpy(signature, digest, SIGNATURE_SIZE);
		cryc_wipe(digest, sizeof(digest));
		return;
	}

	/* AES-CMAC takes the message alone. */
	if (signer->algorithm == SMB_SIGNING_AES_CMAC) {
		cryc_cmac_update(&signer->cmac, message, size);
		cryc_cmac_final(&signer->cmac, signature);
		return;
	}

	/* AES-GMAC: the nonce is the MessageId and the direction and CANCEL bits. */
	flags = smb_get32(message + HEADER_FLAGS);
	command = smb_get16(message + HEADER_COMMAND);
	role = 0U;
	if ((flags & SMB_HEADER_RESPONSE) != 0U)
		role |= GMAC_FROM_SERVER;
	if (command == SMB_COMMAND_CANCEL)
		role |= GMAC_CANCEL;
	memcpy(nonce, message + HEADER_MESSAGE_ID, 8U);
	smb_put32(nonce + 8, role);

	/* GCM of no plaintext, with the message as the additional data. */
	memset(signature, 0, SIGNATURE_SIZE);
	(void)cryc_gcm_seal(&signer->gcm, nonce, sizeof(nonce), message, size, NULL, 0U, NULL, signature);
}
