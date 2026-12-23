/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The answer's shape, in CTAP2's form whatever the key speaks: the key's
 * answer checked against the request (presence, the relying party's hash,
 * the credential), and a registration's attestation removed when it is not
 * to be kept.  Nothing here talks to a key or the clock.
 */

#include "userland/desktop/wayland/backend/security-key/security-key-private.h"

#include <errno.h>
#include <string.h>

/*
 * The authenticator data: the relying party's hash, the flags, the count,
 * then (with AT) the AAGUID; the flags read here, and the shortest data
 * that holds an AAGUID and a credential's length.
 */
#define SK_AUTH_FLAGS		PK_SHA256_SIZE
#define SK_AUTH_AAGUID		37U
#define SK_AUTH_AAGUID_SIZE	16U
#define SK_AUTH_ATTESTED_MIN	55U
#define SK_FLAG_UP		0x01U
#define SK_FLAG_UV		0x04U
#define SK_FLAG_AT		0x40U

/* The CBOR of an empty map. */
#define SK_CBOR_EMPTY_MAP	0xa0U

static int sk_auth_data_valid(const uint8_t *data, size_t size, const uint8_t *application, int require_uv);
static int sk_listed(const uint8_t *id, size_t size, const struct kl_backend_security_key_credential *credentials, size_t credential_count);
static void sk_result_none(struct sk_result *result);
static void sk_result_view(struct sk_result *result);

/*
 * Shapes a sign-in's answer: 0, or EBADMSG for an answer that does not match
 * the request.  application is the hash of the rp_id, or of the appid when
 * it was used; require_uv refuses an answer without user verification; the
 * caller sets appid_used.
 */
int
sk_result_from_get(
	struct sk_result *result,
	const struct pk_assertion_reply *reply,
	const struct kl_backend_security_key_credential *credentials,
	size_t credential_count,
	const uint8_t *application,
	int require_uv)
{
	const uint8_t *id;
	size_t id_size;
	int listed;
	int error;

	/* The data the signature is over. */
	memset(result, 0, sizeof(*result));
	error = sk_auth_data_valid(reply->auth_data, reply->auth_data_size, application, require_uv);
	if (error != 0)
		return error;
	if (reply->auth_data_size > sizeof(result->auth_data) || reply->signature_size == 0U ||
	    reply->signature_size > sizeof(result->signature) || reply->user_handle_size > sizeof(result->user_handle))
		return EBADMSG;

	/* The credential that signed: named by the key, or the only one listed. */
	id = reply->credential_id;
	id_size = reply->credential_id_size;
	if (id_size == 0U) {
		if (credential_count != 1U)
			return EBADMSG;
		id = credentials[0].id;
		id_size = credentials[0].size;
	}
	if (id_size > sizeof(result->credential_id))
		return EBADMSG;
	if (credential_count != 0U) {
		listed = sk_listed(id, id_size, credentials, credential_count);
		if (!listed)
			return EBADMSG;
	}

	/* The parts. */
	memcpy(result->credential_id, id, id_size);
	result->view.credential_id_size = id_size;
	memcpy(result->auth_data, reply->auth_data, reply->auth_data_size);
	result->view.authenticator_data_size = reply->auth_data_size;
	memcpy(result->signature, reply->signature, reply->signature_size);
	result->view.signature_size = reply->signature_size;
	memcpy(result->user_handle, reply->user_handle, reply->user_handle_size);
	result->view.user_handle_size = reply->user_handle_size;

	/* A sign-in has no attestation. */
	sk_result_none(result);
	sk_result_view(result);

	/* Succeeded: the answer. */
	return 0;
}

/*
 * Shapes a registration's answer: 0, or EBADMSG.  Without keep_attestation
 * the format is none, the statement empty, and the AAGUID zeros.
 * resident_key is what is known of the key's keeping it (-1, 0 or 1), and
 * require_uv refuses a credential made without user verification.
 */
int
sk_result_from_create(
	struct sk_result *result,
	const struct pk_made_credential *made,
	const uint8_t *application,
	int keep_attestation,
	int resident_key,
	int require_uv)
{
	int error;

	/* The data the key made. */
	memset(result, 0, sizeof(*result));
	error = sk_auth_data_valid(made->auth_data, made->auth_data_size, application, require_uv);
	if (error != 0)
		return error;
	if (made->auth_data_size > sizeof(result->auth_data))
		return EBADMSG;
	if (made->id_size == 0U || made->id_size > sizeof(result->credential_id))
		return EBADMSG;

	/* The credential and the data. */
	memcpy(result->credential_id, made->id, made->id_size);
	result->view.credential_id_size = made->id_size;
	memcpy(result->auth_data, made->auth_data, made->auth_data_size);
	result->view.authenticator_data_size = made->auth_data_size;
	result->view.resident_key = resident_key;

	/* The attestation as the key gave it. */
	if (keep_attestation) {
		if (made->att_stmt_size > sizeof(result->statement))
			return EBADMSG;
		if (made->fmt[0] != '\0')
			memcpy(result->format, made->fmt, sizeof(result->format) - 1U);
		else
			memcpy(result->format, "none", sizeof("none"));
		if (made->att_stmt_size != 0U) {
			memcpy(result->statement, made->att_stmt, made->att_stmt_size);
			result->view.statement_size = made->att_stmt_size;
		} else {
			result->statement[0] = SK_CBOR_EMPTY_MAP;
			result->view.statement_size = 1U;
		}
		sk_result_view(result);
		return 0;
	}

	/* Removed: no format, no statement, and no model of the key. */
	if ((made->auth_data[SK_AUTH_FLAGS] & SK_FLAG_AT) == 0U || made->auth_data_size < SK_AUTH_ATTESTED_MIN)
		return EBADMSG;
	memset(result->auth_data + SK_AUTH_AAGUID, 0, SK_AUTH_AAGUID_SIZE);
	sk_result_none(result);
	sk_result_view(result);

	/* Succeeded: the answer. */
	return 0;
}

/*
 * Tells whether a U2F answer's presence byte is the user's presence and nothing else.
 */
int
sk_u2f_presence_valid(
	uint8_t presence)
{
	/* Bit 0 set, and no other: any other bit would not match the signed bytes. */
	if (presence != SK_FLAG_UP)
		return 0;

	/* Succeeded: present. */
	return 1;
}

/* Checks the authenticator data: its length, the relying party's hash, the user's presence, and UV when required. */
static int
sk_auth_data_valid(
	const uint8_t *data,
	size_t size,
	const uint8_t *application,
	int require_uv)
{
	int compared;

	/* The hash, the flags and the count at least. */
	if (size < SK_AUTH_AAGUID)
		return EBADMSG;
	compared = memcmp(data, application, PK_SHA256_SIZE);
	if (compared != 0)
		return EBADMSG;

	/* A sign-in or a registration without the user's presence is refused. */
	if ((data[SK_AUTH_FLAGS] & SK_FLAG_UP) == 0U)
		return EBADMSG;

	/* One without the user's verification, when the page requires it, is refused too. */
	if (require_uv && (data[SK_AUTH_FLAGS] & SK_FLAG_UV) == 0U)
		return EBADMSG;

	/* Succeeded: the data is the relying party's. */
	return 0;
}

/* Tells whether a credential ID is one the request named. */
static int
sk_listed(
	const uint8_t *id,
	size_t size,
	const struct kl_backend_security_key_credential *credentials,
	size_t credential_count)
{
	size_t index;
	int compared;

	/* Each listed ID. */
	for (index = 0U;
	     index < credential_count;
	     index++) {
		if (credentials[index].size != size)
			continue;
		compared = memcmp(credentials[index].id, id, size);
		if (compared == 0)
			return 1;
	}

	/* Succeeded: not listed. */
	return 0;
}

/* Gives the result the empty attestation: format none, an empty statement. */
static void
sk_result_none(
	struct sk_result *result)
{
	/* "none" and {}. */
	memcpy(result->format, "none", sizeof("none"));
	result->statement[0] = SK_CBOR_EMPTY_MAP;
	result->view.statement_size = 1U;
}

/* Points the view at the result's own bytes. */
static void
sk_result_view(
	struct sk_result *result)
{
	/* Each part the view has a size for, or none. */
	result->view.credential_id = result->credential_id;
	result->view.authenticator_data = result->auth_data;
	if (result->view.signature_size != 0U)
		result->view.signature = result->signature;
	if (result->view.user_handle_size != 0U)
		result->view.user_handle = result->user_handle;
	result->view.format = result->format;
	result->view.statement = result->statement;
}
