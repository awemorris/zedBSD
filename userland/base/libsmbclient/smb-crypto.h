/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The keys, signatures and encryption of an SMB 2.1 or 3.x session
 * (MS-SMB2 3.1.4): the hash over the negotiation of dialect 3.1.1, the key
 * derivation, the three ways to sign a message and the transform header of
 * an encrypted frame.  No I/O and no memory of its own; libcrypto does the
 * primitives.  Every structure here holds secrets and is wiped by its
 * _clear function, which may be called more than once.
 */

#ifndef LIBSMBCLIENT_SMB_CRYPTO_H
#define LIBSMBCLIENT_SMB_CRYPTO_H

#include <stddef.h>
#include <stdint.h>

#include "userland/base/libcrypto/cryc-ccm.h"
#include "userland/base/libcrypto/cryc-cmac.h"
#include "userland/base/libcrypto/cryc-gcm.h"

/* The ciphers (MS-SMB2 2.2.3.1.2); 0 is none. */
#define SMB_CIPHER_AES128_CCM	1U
#define SMB_CIPHER_AES128_GCM	2U
#define SMB_CIPHER_AES256_CCM	3U
#define SMB_CIPHER_AES256_GCM	4U

/* The ways to sign (MS-SMB2 2.2.3.1.7). */
#define SMB_SIGNING_HMAC_SHA256	0U
#define SMB_SIGNING_AES_CMAC	1U
#define SMB_SIGNING_AES_GMAC	2U

#define SMB_PREAUTH_SIZE	64U

/* The keys of a session.  Secret; wiped with smb_keys_clear.  cipher_size is 16, 32, or 0 without a cipher. */
struct smb_keys {
	uint8_t signing[16];
	uint8_t sending[32];
	uint8_t receiving[32];
	size_t cipher_size;
};

/* What signs the requests and checks the answers of one session.  Secret. */
struct smb_signer {
	uint16_t algorithm;
	uint8_t key[16];
	struct cryc_cmac cmac;		/* with AES_CMAC */
	struct cryc_gcm gcm;		/* with AES_GMAC */
};

/* One direction of the encryption of one session.  Secret.  count makes the nonces: it only grows and never leaves its key. */
struct smb_sealer {
	uint16_t cipher;
	struct cryc_ccm ccm;
	struct cryc_gcm gcm;
	uint64_t count;
};

/* Takes one more message into the hash over the negotiation (3.1.1): value = SHA-512(value || message). */
void smb_preauth_add(uint8_t *value, const uint8_t *message, size_t size);

/*
 * Makes the keys from the session key of the login (16 bytes).  preauth is
 * read with dialect 3.1.1 only.  With 2.1 the session key signs and there is
 * no cipher.  Returns 0, or EINVAL for a dialect or a cipher that is not one.
 */
int smb_keys_make(uint16_t dialect, uint16_t cipher, const uint8_t *session_key, const uint8_t *preauth, struct smb_keys *keys);
void smb_keys_clear(struct smb_keys *keys);

int smb_signer_init(struct smb_signer *signer, uint16_t algorithm, const uint8_t *key);	/* 0 or EINVAL */
/* Sets SMB_HEADER_SIGNED in the header and writes the signature.  message is one whole message, with the padding before the next one. */
void smb_sign(struct smb_signer *signer, uint8_t *message, size_t size);
/* Checks the signature; the message is as before when it returns.  Returns 0, or EBADMSG also when SMB_HEADER_SIGNED is not set. */
int smb_sign_check(struct smb_signer *signer, uint8_t *message, size_t size);
void smb_signer_clear(struct smb_signer *signer);

int smb_sealer_init(struct smb_sealer *sealer, uint16_t cipher, const uint8_t *key);	/* 0 or EINVAL */
/* Encrypts in place: frame has SMB_TRANSFORM_SIZE bytes of room and then size bytes of messages.  Returns 0, or EOVERFLOW when the count is used up. */
int smb_seal(struct smb_sealer *sealer, uint64_t session, uint8_t *frame, size_t size);
/* Decrypts in place a frame of size bytes in all; the messages are then at SMB_TRANSFORM_SIZE.  Returns 0, EPROTO (its form) or EBADMSG (the messages are then zeros). */
int smb_unseal(struct smb_sealer *sealer, uint64_t session, uint8_t *frame, size_t size);
void smb_sealer_clear(struct smb_sealer *sealer);

#endif
