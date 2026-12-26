/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libpasskey's U2F (FIDO CTAP1, the "U2F raw message formats"): register and
 * authenticate with a key that has no CTAP2, or with a credential that was
 * made for an application ID (the appid extension), over CTAPHID_MSG with
 * ISO 7816 extended length APDUs.
 *
 * The caller gives the 32-byte challenge parameter (the SHA-256 of the
 * client data) and application parameter (the SHA-256 of the application
 * ID); the answers are the key's, as it gave them: the signature is DER,
 * and pk_u2f_credential() and pk_u2f_assertion() make of the answers what a
 * CTAP2 key would have given (CTAP 2.1 sections 10.2 and 10.3), without
 * touching a device.
 *
 * A key that answers "test of user presence required" (0x6985) is asked
 * again, every PK_U2F_POLL_MS, until the user touches it, the wait's time
 * is over, or the wait's cancelled function says to stop.
 *
 * The functions answer 0, or an errno value: EPROTO when the key answered
 * with a status other than success (the status is in the answer's
 * status), ENOTSUP for a channel whose key has no U2F, ETIMEDOUT, ECANCELED
 * for a wait cancelled, EBADMSG for an answer that is not well formed,
 * EINVAL for an argument that cannot be sent, or the transport's error.
 *
 * The security keys' programs and this library: docs/architecture/passkey.md.
 */

#ifndef LIBPASSKEY_U2F_H
#define LIBPASSKEY_U2F_H

#include <stddef.h>
#include <stdint.h>

#include "crypto.h"
#include "ctap2.h"
#include "hid.h"

/* The commands (the instruction byte). */
#define PK_U2F_REGISTER			0x01U
#define PK_U2F_AUTHENTICATE		0x02U

/*
 * The control byte of an authentication: sign with a touch, only check that
 * the key handle is the key's, or sign without a touch (for the keys that
 * allow it).
 */
#define PK_U2F_ENFORCE			0x03U
#define PK_U2F_CHECK_ONLY		0x07U
#define PK_U2F_DONT_ENFORCE		0x08U

/* The statuses (ISO 7816's two bytes). */
#define PK_U2F_SW_OK			0x9000U
#define PK_U2F_SW_CONDITIONS_NOT_SATISFIED	0x6985U		/* test of user presence required */
#define PK_U2F_SW_WRONG_DATA		0x6a80U		/* the key handle is not this key's */
#define PK_U2F_SW_WRONG_LENGTH		0x6700U
#define PK_U2F_SW_CLA_NOT_SUPPORTED	0x6e00U
#define PK_U2F_SW_INS_NOT_SUPPORTED	0x6d00U

/* The challenge and application parameters, the uncompressed public key, the longest key handle and certificate. */
#define PK_U2F_PARAMETER_SIZE		PK_SHA256_SIZE
#define PK_U2F_PUBLIC_KEY_SIZE		65U
#define PK_U2F_KEY_HANDLE_MAX		255U
#define PK_U2F_CERTIFICATE_MAX		2048U

/* The time between two asks of a key that waits for a touch. */
#define PK_U2F_POLL_MS			100U

/*
 * How long to wait for the touch, in milliseconds (0: 30 seconds), who is
 * told while the key waits (keepalive, with PK_HID_KEEPALIVE_UP_NEEDED,
 * before each ask), and who may stop the wait (cancelled answers non-zero
 * to stop; it may be NULL).
 */
struct pk_u2f_wait {
	unsigned timeout_ms;
	pk_hid_keepalive_t keepalive;
	void *keepalive_context;
	int (*cancelled)(void *context);
	void *cancelled_context;
};

/*
 * A registration: the new key's public point (0x04, x, y), its key handle,
 * the attestation certificate (X.509, DER) and the signature (DER) over
 * 0x00, the application and challenge parameters, the key handle and the
 * public key.  status is the key's last status.
 */
struct pk_u2f_registration {
	uint8_t public_key[PK_U2F_PUBLIC_KEY_SIZE];
	uint8_t key_handle[PK_U2F_KEY_HANDLE_MAX];
	size_t key_handle_size;
	uint8_t certificate[PK_U2F_CERTIFICATE_MAX];
	size_t certificate_size;
	uint8_t signature[PK_SIGNATURE_MAX];
	size_t signature_size;
	uint16_t status;
};

/*
 * An authentication: the user presence byte (bit 0: the user touched the
 * key), the counter and the signature (DER) over the application
 * parameter, the presence byte, the counter and the challenge parameter.
 * status is the key's last status; with the check-only control a key that
 * knows the key handle answers 0 here with status 0x6985 and no
 * signature.
 */
struct pk_u2f_authentication {
	uint8_t presence;
	uint32_t counter;
	uint8_t signature[PK_SIGNATURE_MAX];
	size_t signature_size;
	uint16_t status;
};

int pk_u2f_register(struct pk_hid *hid, const uint8_t *challenge, const uint8_t *application,
    const struct pk_u2f_wait *wait, struct pk_u2f_registration *registration);
int pk_u2f_authenticate(struct pk_hid *hid, unsigned control, const uint8_t *challenge, const uint8_t *application,
    const uint8_t *key_handle, size_t key_handle_size, const struct pk_u2f_wait *wait,
    struct pk_u2f_authentication *authentication);
int pk_u2f_credential(const uint8_t *application, const struct pk_u2f_registration *registration,
    struct pk_made_credential *credential);
int pk_u2f_assertion(const uint8_t *application, const uint8_t *key_handle, size_t key_handle_size,
    const struct pk_u2f_authentication *authentication, struct pk_assertion_reply *reply);

#endif
