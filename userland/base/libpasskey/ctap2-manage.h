/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libpasskey's credential management (FIDO CTAP 2.1 section 6.8,
 * authenticatorCredentialManagement): the credentials a key keeps of its own
 * (discoverable credentials) counted, listed by relying party, and deleted.
 *
 * Each command that names a subject is authorized by a PIN token with the
 * credential management permission, which names no relying party
 * (pk_ctap2_pin_token() with a NULL rp_id).  The key keeps the state of an
 * enumeration: the next_* calls answer what the last first_* call of the same
 * kind announced, and no other command may come between.
 *
 * All memory is the caller's; no pointer is kept, and the caller wipes the
 * token.  A function answers 0, EPROTO when the key refused with a status (in
 * the device's last_status), EBADMSG for an answer that is not well formed,
 * EINVAL for the caller's own mistake, or the transport's error.  What a
 * function that failed put in its outputs is not to be used.
 *
 * The security keys' programs and this library: docs/architecture/passkey.md.
 */

#ifndef LIBPASSKEY_CTAP2_MANAGE_H
#define LIBPASSKEY_CTAP2_MANAGE_H

#include <stddef.h>
#include <stdint.h>

#include "ctap2.h"

/* The longest relying party's ID kept (without the NUL), and the most parties or credentials an enumeration may announce. */
#define PK_MANAGE_PARTY_MAX	255U
#define PK_MANAGE_MAX		1024U

/* The token the commands are authorized with: its PIN protocol, and the caller's bytes. */
struct pk_manage_token {
	unsigned protocol;
	const uint8_t *bytes;
	size_t size;
};

/* How many credentials the key holds, and how many more it may have room for. */
struct pk_manage_counts {
	uint32_t stored;
	uint32_t room;
};

/* A relying party the key holds credentials of: its ID as the key gave it (empty: none; it may have been cut), and its hash. */
struct pk_manage_party {
	char id[PK_MANAGE_PARTY_MAX + 1U];
	uint8_t hash[PK_SHA256_SIZE];
};

/* A credential the key holds: its ID, and its user's names as the key gave them (empty: none). */
struct pk_manage_credential {
	uint8_t id[PK_CREDENTIAL_ID_MAX];
	size_t id_size;
	char user_name[PK_USER_NAME_MAX + 1U];
	char user_display_name[PK_USER_NAME_MAX + 1U];
};

/* A first_* call that finds none answers 0 with *total 0 and the output all zero. */
int pk_ctap2_manage_counts(struct pk_device *device, const struct pk_manage_token *token, struct pk_manage_counts *counts);
int pk_ctap2_manage_first_party(struct pk_device *device, const struct pk_manage_token *token, struct pk_manage_party *party, uint32_t *total);
int pk_ctap2_manage_next_party(struct pk_device *device, struct pk_manage_party *party);
int pk_ctap2_manage_first_credential(struct pk_device *device, const struct pk_manage_token *token, const uint8_t *party_hash,
    struct pk_manage_credential *credential, uint32_t *total);
int pk_ctap2_manage_next_credential(struct pk_device *device, struct pk_manage_credential *credential);
int pk_ctap2_manage_delete(struct pk_device *device, const struct pk_manage_token *token, const uint8_t *id, size_t id_size);

#endif
