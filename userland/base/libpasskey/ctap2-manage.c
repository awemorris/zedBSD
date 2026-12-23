/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * libpasskey's credential management (ctap2-manage.h; FIDO CTAP 2.1 section
 * 6.8): the authenticatorCredentialManagement command and its six
 * subcommands.
 *
 * The request is {1: subCommand[, 2: subCommandParams][, 3: pinUvAuthProtocol,
 * 4: pinUvAuthParam]}.  The parameters are encoded once and the same bytes
 * are both sent and authenticated: the MAC is over the subcommand's byte
 * followed by them.  Answers are read field by field like the other commands'
 * (ctap2.c): unknown keys are skipped, known ones must have their type.
 */

#include "ctap2-manage.h"

#include "cbor.h"
#include "ctap2-private.h"
#include "pin.h"

#include <errno.h>
#include <string.h>

/* The subcommands. */
#define MANAGE_GET_METADATA		0x01U
#define MANAGE_PARTIES_BEGIN		0x02U
#define MANAGE_PARTIES_NEXT		0x03U
#define MANAGE_CREDENTIALS_BEGIN	0x04U
#define MANAGE_CREDENTIALS_NEXT		0x05U
#define MANAGE_DELETE			0x06U

/* The room of the parameters (the longest is a credential descriptor), of the MAC's message and of a request. */
#define MANAGE_PARAMETERS_MAX		(PK_CREDENTIAL_ID_MAX + 64U)
#define MANAGE_MESSAGE_MAX		(MANAGE_PARAMETERS_MAX + 1U)
#define MANAGE_REQUEST_MAX		(PK_CREDENTIAL_ID_MAX + 128U)

static int manage_request(struct pk_device *device, unsigned subcommand, const struct pk_manage_token *token, const uint8_t *parameters, size_t parameters_size, uint8_t *reply, size_t capacity, struct pk_cbor_reader *answer);
static int manage_read_party(struct pk_cbor_reader *answer, struct pk_manage_party *party, uint32_t *total, int *total_given);
static int manage_read_party_id(struct pk_cbor_reader *answer, struct pk_manage_party *party);
static int manage_read_credential(struct pk_cbor_reader *answer, struct pk_manage_credential *credential, uint32_t *total, int *total_given);
static int manage_read_count(struct pk_cbor_reader *answer, uint32_t *count);

/*
 * Asks how many credentials the key holds and how many more it may have room
 * for (getCredsMetadata).
 */
int
pk_ctap2_manage_counts(
	struct pk_device *device,
	const struct pk_manage_token *token,
	struct pk_manage_counts *counts)
{
	struct pk_cbor_reader answer;
	uint8_t reply[PK_MESSAGE_MAX];
	uint64_t count;
	uint64_t key;
	uint64_t index;
	int stored_given;
	int room_given;
	int error;

	/* The command. */
	memset(counts, 0, sizeof(*counts));
	error = manage_request(device, MANAGE_GET_METADATA, token, NULL, 0U, reply, sizeof(reply), &answer);
	if (error != 0)
		return error;
	error = pk_ctap2_read_map(&answer, &count);
	if (error != 0)
		return error;

	/* {1: the credentials held, 2: the room left}. */
	stored_given = 0;
	room_given = 0;
	for (index = 0U; index < count; index++) {
		error = pk_ctap2_read_key(&answer, &key);
		if (error != 0)
			return error;
		if (key == 0x01U) {
			error = manage_read_count(&answer, &counts->stored);
			if (error != 0)
				return error;
			stored_given = 1;
		} else if (key == 0x02U) {
			error = manage_read_count(&answer, &counts->room);
			if (error != 0)
				return error;
			room_given = 1;
		} else {
			error = pk_cbor_skip(&answer);
			if (error != 0)
				return EBADMSG;
		}
	}

	/* Both must have come. */
	if (!stored_given || !room_given)
		return EBADMSG;

	/* Succeeded: the counts. */
	return 0;
}

/*
 * Starts the enumeration of the relying parties (enumerateRPsBegin): the
 * first one and how many there are (*total).
 */
int
pk_ctap2_manage_first_party(
	struct pk_device *device,
	const struct pk_manage_token *token,
	struct pk_manage_party *party,
	uint32_t *total)
{
	struct pk_cbor_reader answer;
	uint8_t reply[PK_MESSAGE_MAX];
	int total_given;
	int error;

	/* The command; a key with no credential may say so with a status. */
	memset(party, 0, sizeof(*party));
	*total = 0U;
	error = manage_request(device, MANAGE_PARTIES_BEGIN, token, NULL, 0U, reply, sizeof(reply), &answer);
	if (error == EPROTO && device->last_status == PK_CTAP2_NO_CREDENTIALS)
		return 0;
	if (error != 0)
		return error;

	/* The party, and the total, which must have come. */
	total_given = 0;
	error = manage_read_party(&answer, party, total, &total_given);
	if (error != 0)
		return error;
	if (!total_given)
		return EBADMSG;

	/* With none, what else the answer said of a party is not one. */
	if (*total == 0U)
		memset(party, 0, sizeof(*party));

	/* Succeeded: the first party, or none. */
	return 0;
}

/*
 * Reads the next relying party of the enumeration (enumerateRPsGetNextRP).
 */
int
pk_ctap2_manage_next_party(
	struct pk_device *device,
	struct pk_manage_party *party)
{
	struct pk_cbor_reader answer;
	uint8_t reply[PK_MESSAGE_MAX];
	int error;

	/* The command, which carries no token. */
	memset(party, 0, sizeof(*party));
	error = manage_request(device, MANAGE_PARTIES_NEXT, NULL, NULL, 0U, reply, sizeof(reply), &answer);
	if (error != 0)
		return error;
	error = manage_read_party(&answer, party, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the next party. */
	return 0;
}

/*
 * Starts the enumeration of one relying party's credentials
 * (enumerateCredentialsBegin), by the hash the key itself gave: the first one
 * and how many there are (*total).
 */
int
pk_ctap2_manage_first_credential(
	struct pk_device *device,
	const struct pk_manage_token *token,
	const uint8_t *party_hash,
	struct pk_manage_credential *credential,
	uint32_t *total)
{
	struct pk_cbor_writer parameters;
	struct pk_cbor_reader answer;
	uint8_t encoded[MANAGE_PARAMETERS_MAX];
	uint8_t reply[PK_MESSAGE_MAX];
	int total_given;
	int error;

	/* {1: rpIDHash}. */
	memset(credential, 0, sizeof(*credential));
	*total = 0U;
	pk_cbor_writer_init(&parameters, encoded, sizeof(encoded));
	pk_cbor_put_map(&parameters, 1U);
	pk_cbor_put_unsigned(&parameters, 0x01U);
	pk_cbor_put_bytes(&parameters, party_hash, PK_SHA256_SIZE);
	if (parameters.error != 0)
		return parameters.error;

	/* The command; a party with no credential may be said with a status. */
	error = manage_request(device, MANAGE_CREDENTIALS_BEGIN, token, encoded, parameters.length, reply, sizeof(reply), &answer);
	if (error == EPROTO && device->last_status == PK_CTAP2_NO_CREDENTIALS)
		return 0;
	if (error != 0)
		return error;

	/* The credential, and the total, which must have come. */
	total_given = 0;
	error = manage_read_credential(&answer, credential, total, &total_given);
	if (error != 0)
		return error;
	if (!total_given)
		return EBADMSG;

	/* With none, what else the answer said of a credential is not one. */
	if (*total == 0U)
		memset(credential, 0, sizeof(*credential));

	/* Succeeded: the first credential, or none. */
	return 0;
}

/*
 * Reads the next credential of the enumeration
 * (enumerateCredentialsGetNextCredential).
 */
int
pk_ctap2_manage_next_credential(
	struct pk_device *device,
	struct pk_manage_credential *credential)
{
	struct pk_cbor_reader answer;
	uint8_t reply[PK_MESSAGE_MAX];
	int error;

	/* The command, which carries no token. */
	memset(credential, 0, sizeof(*credential));
	error = manage_request(device, MANAGE_CREDENTIALS_NEXT, NULL, NULL, 0U, reply, sizeof(reply), &answer);
	if (error != 0)
		return error;
	error = manage_read_credential(&answer, credential, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the next credential. */
	return 0;
}

/*
 * Deletes a credential of the key (deleteCredential).  The command is sent
 * once: a failure that says nothing of the key's answer leaves it unknown
 * whether the credential is gone.
 */
int
pk_ctap2_manage_delete(
	struct pk_device *device,
	const struct pk_manage_token *token,
	const uint8_t *id,
	size_t id_size)
{
	struct pk_cbor_writer parameters;
	struct pk_cbor_reader answer;
	uint8_t encoded[MANAGE_PARAMETERS_MAX];
	uint8_t reply[PK_MESSAGE_MAX];
	int error;

	/* A credential ID of a length the library keeps. */
	if (id_size == 0U || id_size > PK_CREDENTIAL_ID_MAX)
		return EINVAL;

	/* {2: credentialID}. */
	pk_cbor_writer_init(&parameters, encoded, sizeof(encoded));
	pk_cbor_put_map(&parameters, 1U);
	pk_cbor_put_unsigned(&parameters, 0x02U);
	pk_ctap2_put_descriptor(&parameters, id, id_size);
	if (parameters.error != 0)
		return parameters.error;

	/* The command, whose answer is its status alone. */
	error = manage_request(device, MANAGE_DELETE, token, encoded, parameters.length, reply, sizeof(reply), &answer);
	if (error != 0)
		return error;

	/* Succeeded: the credential is gone. */
	return 0;
}

/*
 * Makes a subcommand's request, authenticated by the token when one is given
 * (the MAC is over the subcommand's byte and the parameters' bytes), and sends
 * it.
 */
static int
manage_request(
	struct pk_device *device,
	unsigned subcommand,
	const struct pk_manage_token *token,
	const uint8_t *parameters,
	size_t parameters_size,
	uint8_t *reply,
	size_t capacity,
	struct pk_cbor_reader *answer)
{
	struct pk_cbor_writer request;
	uint8_t message[MANAGE_MESSAGE_MAX];
	uint8_t buffer[MANAGE_REQUEST_MAX];
	uint8_t mac[PK_SHA256_SIZE];
	size_t mac_size;
	size_t pairs;
	int error;

	/* The MAC under the token, whose protocol the MAC itself would not check. */
	mac_size = 0U;
	if (token != NULL) {
		if (token->protocol != 1U && token->protocol != 2U)
			return EINVAL;
		message[0] = (uint8_t)subcommand;
		if (parameters_size != 0U)
			memcpy(message + 1U, parameters, parameters_size);
		error = pk_pin_authenticate(token->protocol, token->bytes, token->size, message, parameters_size + 1U, mac, &mac_size);
		if (error != 0)
			return error;
	}

	/* {1: subCommand[, 2: subCommandParams][, 3: pinUvAuthProtocol, 4: pinUvAuthParam]}. */
	pairs = 1U;
	if (parameters != NULL)
		pairs++;
	if (token != NULL)
		pairs += 2U;
	pk_cbor_writer_init(&request, buffer, sizeof(buffer));
	pk_cbor_put_map(&request, pairs);
	pk_cbor_put_unsigned(&request, 0x01U);
	pk_cbor_put_unsigned(&request, subcommand);
	if (parameters != NULL) {
		pk_cbor_put_unsigned(&request, 0x02U);
		pk_cbor_put_encoded(&request, parameters, parameters_size);
	}
	if (token != NULL) {
		pk_cbor_put_unsigned(&request, 0x03U);
		pk_cbor_put_unsigned(&request, token->protocol);
		pk_cbor_put_unsigned(&request, 0x04U);
		pk_cbor_put_bytes(&request, mac, mac_size);
	}

	/* Sent, and its status read. */
	error = pk_ctap2_call(device, PK_CTAP2_CREDENTIAL_MANAGEMENT, &request, reply, capacity, answer);
	if (error != 0)
		return error;

	/* Succeeded: the answer. */
	return 0;
}

/*
 * Reads a relying party's answer: {3: rp, 4: rpIDHash, 5: totalRPs}.  The
 * total is read only when the caller gives total (the first answer), else it
 * is skipped.  The hash must be there, except in a first answer that says
 * there is no party.
 */
static int
manage_read_party(
	struct pk_cbor_reader *answer,
	struct pk_manage_party *party,
	uint32_t *total,
	int *total_given)
{
	struct pk_cbor_item item;
	uint64_t count;
	uint64_t key;
	uint64_t index;
	int hash_given;
	int error;

	/* A map of fields. */
	error = pk_ctap2_read_map(answer, &count);
	if (error != 0)
		return error;
	hash_given = 0;
	for (index = 0U; index < count; index++) {
		error = pk_ctap2_read_key(answer, &key);
		if (error != 0)
			return error;
		if (key == 0x03U) {
			/* The relying party. */
			error = manage_read_party_id(answer, party);
			if (error != 0)
				return error;
		} else if (key == 0x04U) {
			/* Its ID's hash. */
			error = pk_cbor_read(answer, &item);
			if (error != 0 || item.kind != PK_CBOR_BYTES || item.value != PK_SHA256_SIZE)
				return EBADMSG;
			memcpy(party->hash, item.bytes, PK_SHA256_SIZE);
			hash_given = 1;
		} else if (key == 0x05U && total != NULL) {
			/* How many parties there are. */
			error = manage_read_count(answer, total);
			if (error != 0)
				return error;
			if (*total > PK_MANAGE_MAX)
				return EBADMSG;
			*total_given = 1;
		} else {
			error = pk_cbor_skip(answer);
			if (error != 0)
				return EBADMSG;
		}
	}

	/* A party without its hash is one only in a first answer that has none. */
	if (!hash_given &&
	    (total_given == NULL ||
	     !*total_given ||
	     *total != 0U))
		return EBADMSG;

	/* Succeeded: what the answer said. */
	return 0;
}

/*
 * Reads a relying party's map: its "id" (cut to what the party keeps), the
 * rest skipped.
 */
static int
manage_read_party_id(
	struct pk_cbor_reader *answer,
	struct pk_manage_party *party)
{
	struct pk_cbor_item item;
	uint64_t count;
	int is_id;
	int error;

	/* A map of texts to the party's fields. */
	error = pk_ctap2_read_map(answer, &count);
	if (error != 0)
		return error;
	for (; count > 0U; count--) {
		error = pk_cbor_read(answer, &item);
		if (error != 0 || item.kind != PK_CBOR_TEXT)
			return EBADMSG;

		/* A field the library does not use. */
		is_id = pk_ctap2_text_is(&item, "id");
		if (!is_id) {
			error = pk_cbor_skip(answer);
			if (error != 0)
				return EBADMSG;
			continue;
		}

		/* The ID, as much of it as is kept. */
		error = pk_cbor_read(answer, &item);
		if (error != 0 || item.kind != PK_CBOR_TEXT)
			return EBADMSG;
		pk_ctap2_copy_text(&item, party->id, sizeof(party->id));
	}

	/* Succeeded: the party. */
	return 0;
}

/*
 * Reads a credential's answer: {6: user, 7: credentialID, 8: publicKey,
 * 9: totalCredentials, 10: credProtect, 11: largeBlobKey}.  The total is read
 * only when the caller gives total (the first answer), else it is skipped.
 * The ID must be there, except in a first answer that says there is no
 * credential; the user's handle and what is not used are dropped.
 */
static int
manage_read_credential(
	struct pk_cbor_reader *answer,
	struct pk_manage_credential *credential,
	uint32_t *total,
	int *total_given)
{
	uint8_t handle[PK_USER_HANDLE_MAX];
	uint64_t count;
	uint64_t key;
	uint64_t index;
	size_t handle_size;
	int error;

	/* A map of fields. */
	error = pk_ctap2_read_map(answer, &count);
	if (error != 0)
		return error;
	for (index = 0U; index < count; index++) {
		error = pk_ctap2_read_key(answer, &key);
		if (error != 0)
			return error;
		if (key == 0x06U) {
			/* The user: the names. */
			error = pk_ctap2_read_user(answer, credential->user_name, credential->user_display_name, handle, &handle_size);
			if (error != 0)
				return error;
		} else if (key == 0x07U) {
			/* The credential ID. */
			error = pk_ctap2_read_descriptor(answer, credential->id, sizeof(credential->id), &credential->id_size);
			if (error != 0)
				return error;
		} else if (key == 0x09U && total != NULL) {
			/* How many credentials the party has. */
			error = manage_read_count(answer, total);
			if (error != 0)
				return error;
			if (*total > PK_MANAGE_MAX)
				return EBADMSG;
			*total_given = 1;
		} else {
			/* The public key, the protection level, the large blob key and the rest. */
			error = pk_cbor_skip(answer);
			if (error != 0)
				return EBADMSG;
		}
	}

	/* A credential without its ID is one only in a first answer that has none. */
	if (credential->id_size == 0U &&
	    (total_given == NULL ||
	     !*total_given ||
	     *total != 0U))
		return EBADMSG;

	/* Succeeded: what the answer said. */
	return 0;
}

/*
 * Reads a count: an unsigned integer that fits 32 bits.
 */
static int
manage_read_count(
	struct pk_cbor_reader *answer,
	uint32_t *count)
{
	struct pk_cbor_item item;
	int error;

	/* An unsigned integer. */
	error = pk_cbor_read(answer, &item);
	if (error != 0 || item.kind != PK_CBOR_UNSIGNED || item.value > UINT32_MAX)
		return EBADMSG;

	/* Succeeded: the count. */
	*count = (uint32_t)item.value;
	return 0;
}
