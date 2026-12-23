/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of a request of the security keys and of its answer
 * (security-key-client.h): what an application may ask, how a long name is
 * cut, and the attestation object made of a registration's parts.  Pure
 * functions, so the host tests run them alone.  The limits are those of the
 * public header and the wire's (kl-security-key-protocol.h), which the
 * compositor enforces by ending the client: nothing past them is ever sent.
 */

#include "security-key-client.h"

#include "kl-security-key-protocol.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* CBOR's major types of a byte string and of a text string, and the heads' additional values. */
#define KEY_CBOR_BYTES		2U
#define KEY_CBOR_TEXT		3U
#define KEY_CBOR_ONE		24U
#define KEY_CBOR_TWO		25U
#define KEY_CBOR_FOUR		26U

static int key_rules_names_valid(const struct kl_security_key_request *request);
static int key_rules_credentials_valid(const struct kl_security_key_request *request);
static int key_rules_account_valid(const struct kl_security_key_request *request);
static size_t key_cbor_head_size(size_t length);
static void key_cbor_head(unsigned char *out, size_t *offset, unsigned major, size_t length);
static void key_cbor_copy(unsigned char *out, size_t *offset, const void *bytes, size_t length);

/*
 * Takes a request as long as the application says it is: the members past
 * its size are 0, and the members past what this library knows must be 0.
 * Returns 0 or EINVAL.
 */
int
keiui_key_request_take(
	const struct kl_security_key_request *given,
	struct kl_security_key_request *request)
{
	const unsigned char *bytes;
	size_t size;
	size_t known;
	size_t index;

	/* The size first: nothing past it is read. */
	size = given->size;
	if (size == 0U)
		return EINVAL;

	/* What both sides know. */
	memset(request, 0, sizeof(*request));
	known = size;
	if (known > sizeof(*request))
		known = sizeof(*request);

	/* Copies only what this library knows. */
	memcpy(request, given, known);

	/* What this library does not know asks for something it cannot give. */
	bytes = (const unsigned char *)given;
	for (index = sizeof(*request); index < size; index++) {
		if (bytes[index] != 0U)
			return EINVAL;
	}

	/* Succeeded: the request as far as the library knows it. */
	return 0;
}

/*
 * Tells whether a request makes sense and stays within the limits.  A create
 * with an appid is not refused here: the system ends it as invalid.  Returns
 * 0 or EINVAL.
 */
int
keiui_key_request_valid(
	const struct kl_security_key_request *request)
{
	int error;

	/* A window, and a sign-in or a registration. */
	if (request->window == NULL)
		return EINVAL;

	/* Refuses an operation that is neither. */
	if (request->operation != KL_SECURITY_KEY_GET && request->operation != KL_SECURITY_KEY_CREATE)
		return EINVAL;

	/* The relying party, the client data and the appid. */
	error = key_rules_names_valid(request);
	if (error != 0)
		return error;

	/* The credentials named. */
	error = key_rules_credentials_valid(request);
	if (error != 0)
		return error;

	/* What is asked of the key. */
	if (request->user_verification > KL_SECURITY_KEY_REQUIRED ||
	    request->resident_key > KL_SECURITY_KEY_REQUIRED ||
	    request->attachment > KL_SECURITY_KEY_ATTACHMENT_CROSS ||
	    request->attestation > KL_SECURITY_KEY_ATTESTATION_ENTERPRISE)
		return EINVAL;

	/* A registration's account and algorithms; a sign-in's are not looked at. */
	if (request->operation == KL_SECURITY_KEY_CREATE) {
		error = key_rules_account_valid(request);
		if (error != 0)
			return error;
	}

	/* Succeeded: it may be sent. */
	return 0;
}

/* Gives how many bytes of a name are sent: all of at most 256, else 256 cut back to a character's start. */
size_t
keiui_key_name_length(
	const char *name)
{
	size_t length;
	unsigned back;

	/* A name within the wire's limit goes whole. */
	length = strnlen(name, KL_SECURITY_KEY_WIRE_USER_NAME_MAX + 1U);
	if (length <= KL_SECURITY_KEY_WIRE_USER_NAME_MAX)
		return length;

	/* A longer one is cut where no character is split: a character has at most 3 bytes after its first. */
	length = KL_SECURITY_KEY_WIRE_USER_NAME_MAX;
	for (back = 0U; back < 3U; back++) {
		if (((unsigned char)name[length] & 0xC0U) != 0x80U)
			break;

		/* Backs up to the start of the character. */
		length--;
	}

	/* Succeeded: the bytes of the whole characters. */
	return length;
}

/*
 * Makes the attestation object of a registration: the CBOR map of "fmt",
 * "attStmt" (the statement's CBOR as it is, an empty map when it has no
 * bytes) and "authData".  Returns 0 with *object allocated, or ENOMEM.
 */
int
keiui_key_attestation_object(
	const char *format,
	const struct keiui_key_bytes *statement,
	const struct keiui_key_bytes *data,
	struct keiui_key_bytes *object)
{
	static const unsigned char empty_map[1] = { 0xA0U };
	const unsigned char *statement_bytes;
	size_t statement_size;
	size_t format_length;
	size_t size;
	size_t offset;
	unsigned char *out;

	/* The statement, or the empty map in its place. */
	statement_bytes = statement->data;
	statement_size = statement->size;
	if (statement_size == 0U) {
		statement_bytes = empty_map;
		statement_size = sizeof(empty_map);
	}

	/* The map's head, then each name (a byte of head) and its value. */
	format_length = strlen(format);
	size = 1U;
	size += 4U + key_cbor_head_size(format_length) + format_length;
	size += 8U + statement_size;
	size += 9U + key_cbor_head_size(data->size) + data->size;
	out = malloc(size);
	if (out == NULL)
		return ENOMEM;

	/* The map of three, in the order authenticators write it. */
	offset = 0U;
	out[offset++] = 0xA3U;
	key_cbor_head(out, &offset, KEY_CBOR_TEXT, 3U);
	key_cbor_copy(out, &offset, "fmt", 3U);
	key_cbor_head(out, &offset, KEY_CBOR_TEXT, format_length);
	key_cbor_copy(out, &offset, format, format_length);
	key_cbor_head(out, &offset, KEY_CBOR_TEXT, 7U);
	key_cbor_copy(out, &offset, "attStmt", 7U);
	key_cbor_copy(out, &offset, statement_bytes, statement_size);
	key_cbor_head(out, &offset, KEY_CBOR_TEXT, 8U);
	key_cbor_copy(out, &offset, "authData", 8U);
	key_cbor_head(out, &offset, KEY_CBOR_BYTES, data->size);
	key_cbor_copy(out, &offset, data->data, data->size);

	/* Succeeded: the object. */
	object->data = out;
	object->size = offset;
	return 0;
}

/* Tells whether the relying party's ID, the appid and the client data are there and within their limits. */
static int
key_rules_names_valid(
	const struct kl_security_key_request *request)
{
	size_t length;

	/* An ID of at least one byte, within DNS's limit. */
	if (request->rp_id == NULL)
		return EINVAL;

	/* Refuses a relying party of no length or too long. */
	length = strnlen(request->rp_id, KL_SECURITY_KEY_WIRE_RP_ID_MAX + 1U);
	if (length == 0U || length > KL_SECURITY_KEY_WIRE_RP_ID_MAX)
		return EINVAL;

	/* An appid within its limit, when there is one. */
	if (request->appid != NULL) {
		length = strnlen(request->appid, KL_SECURITY_KEY_WIRE_APPID_MAX + 1U);
		if (length > KL_SECURITY_KEY_WIRE_APPID_MAX)
			return EINVAL;
	}

	/* The client data. */
	if (request->client_data == NULL ||
	    request->client_data_length == 0U ||
	    request->client_data_length > KL_SECURITY_KEY_CLIENT_DATA_MAX)
		return EINVAL;

	/* Succeeded: they may be sent. */
	return 0;
}

/* Tells whether the credentials named are whole and within their limits. */
static int
key_rules_credentials_valid(
	const struct kl_security_key_request *request)
{
	const struct kl_security_key_credential *credential;
	size_t index;

	/* At most the limit, with a list when there are any. */
	if (request->credential_count > KL_SECURITY_KEY_CREDENTIALS_MAX)
		return EINVAL;

	/* Refuses a count with no list. */
	if (request->credential_count != 0U && request->credentials == NULL)
		return EINVAL;

	/* Each with an id of its own limit. */
	for (index = 0U; index < request->credential_count; index++) {
		credential = &request->credentials[index];
		if (credential->id == NULL ||
		    credential->id_length == 0U ||
		    credential->id_length > KL_SECURITY_KEY_CREDENTIAL_ID_MAX)
			return EINVAL;
	}

	/* Succeeded: they may be sent. */
	return 0;
}

/* Tells whether a registration's account id and algorithms are there and within their limits. */
static int
key_rules_account_valid(
	const struct kl_security_key_request *request)
{
	/* The account's id, 1 to 64 bytes. */
	if (request->user_id == NULL ||
	    request->user_id_length == 0U ||
	    request->user_id_length > KL_SECURITY_KEY_WIRE_USER_ID_MAX)
		return EINVAL;

	/* The algorithms asked for, at least one. */
	if (request->algorithms == NULL ||
	    request->algorithm_count == 0U ||
	    request->algorithm_count > KL_SECURITY_KEY_ALGORITHMS_MAX)
		return EINVAL;

	/* Succeeded: they may be sent. */
	return 0;
}

/* Gives the size of the head of a CBOR string of a length. */
static size_t
key_cbor_head_size(
	size_t length)
{
	if (length < KEY_CBOR_ONE)
		return 1U;

	/* One byte after the head. */
	if (length <= 0xFFU)
		return 2U;

	/* Two bytes after the head. */
	if (length <= 0xFFFFU)
		return 3U;

	/* Otherwise four bytes. */
	return 5U;
}

/* Writes the head of a CBOR item of a major type and a length. */
static void
key_cbor_head(
	unsigned char *out,
	size_t *offset,
	unsigned major,
	size_t length)
{
	/* A short length is in the head's byte. */
	if (length < KEY_CBOR_ONE) {
		out[(*offset)++] = (unsigned char)((major << 5) | length);
		return;
	}

	/* Else the bytes of the length follow, most significant first. */
	if (length <= 0xFFU) {
		out[(*offset)++] = (unsigned char)((major << 5) | KEY_CBOR_ONE);
	} else if (length <= 0xFFFFU) {
		out[(*offset)++] = (unsigned char)((major << 5) | KEY_CBOR_TWO);
		out[(*offset)++] = (unsigned char)(length >> 8);
	} else {
		out[(*offset)++] = (unsigned char)((major << 5) | KEY_CBOR_FOUR);
		out[(*offset)++] = (unsigned char)(length >> 24);
		out[(*offset)++] = (unsigned char)(length >> 16);
		out[(*offset)++] = (unsigned char)(length >> 8);
	}

	/* Writes the last byte of the length. */
	out[(*offset)++] = (unsigned char)length;
}

/* Writes a run of bytes. */
static void
key_cbor_copy(
	unsigned char *out,
	size_t *offset,
	const void *bytes,
	size_t length)
{
	if (length == 0U)
		return;

	/* Steps past what was written. */
	memcpy(out + *offset, bytes, length);
	*offset += length;
}
