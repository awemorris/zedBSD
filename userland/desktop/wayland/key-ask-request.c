/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The objects of kl_security_key_v1: the manager, and each request a client
 * describes with its setters before it starts it, and the events that answer
 * it.  Every byte of a request comes from a client and is not trusted: the
 * lengths are checked against the message before anything is copied, and
 * against the protocol's limits.
 */

#include "key-ask.h"

#include "userland/desktop/libkeiland/security-key/kl-security-key-protocol.h"
#include "userland/desktop/wayland/key-ask-rules.h"

#include <crypto/evp.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The requests of an attestation the engine keeps to the dialog's choices: enterprise is taken as indirect. */
#define KEY_ASK_ATTESTATION_KEPT	KL_SECURITY_KEY_WIRE_ATTESTATION_INDIRECT

/* The transport and the attachment of every credential a key on USB gives. */
#define KEY_ASK_TRANSPORTS		KL_SECURITY_KEY_WIRE_TRANSPORT_USB
#define KEY_ASK_ATTACHMENT		KL_SECURITY_KEY_WIRE_ATTACHMENT_CROSS_PLATFORM

static int key_ask_manager_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int key_ask_create_request(struct kwl_object *manager, const unsigned char *bytes, size_t size);
static int key_ask_request_request(struct kwl_object *object, uint32_t opcode, const unsigned char *bytes, size_t size);
static int key_ask_set_relying_party(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_set_client_data(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_set_appid(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_set_user(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_set_options(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_set_timeout(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_add_algorithm(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_add_credential(struct key_ask_request *request, const unsigned char *bytes, size_t size);
static int key_ask_too_large(struct key_ask_request *request);
static uint32_t key_ask_word(const unsigned char *bytes, size_t offset);
static int key_ask_block(const unsigned char *bytes, size_t size, size_t *offset, const unsigned char **data, uint32_t *length);
static int key_ask_string(const unsigned char *bytes, size_t size, size_t *offset, const char **text, size_t *text_length);
static void key_ask_replace(struct key_ask_request *request, char **kept, const char *text);
static int key_ask_send(struct key_ask_request *request, uint32_t opcode, const void *payload, size_t size);
static int key_ask_send_blocks(struct key_ask_request *request, uint32_t opcode, const void *first, size_t first_size, const void *second, size_t second_size);
static int key_ask_send_credential(struct key_ask_request *request, const struct kl_backend_security_key_result *result);
static size_t key_ask_block_size(size_t length);
static void key_ask_put_word(unsigned char *payload, size_t *offset, uint32_t word);
static void key_ask_put_block(unsigned char *payload, size_t *offset, const void *data, size_t length);

/*
 * Tells a newly bound manager what the security keys can do here.  Returns
 * 0 or the event's errno.
 */
int
kwl_key_ask_bind(
	struct kwl_object *object)
{
	const char *program;
	char name[KWL_KEY_ASK_NAME_SIZE];
	uint32_t flags;
	int available;
	int error;

	/* Home's list is read now, so that a dialog can name the program from it (home.c). */
	program = object->client->program;
	if (program == NULL)
		program = "";

	/* The name of the program, when it has one. */
	(void)kwl_home_app_named(object->client->server, program, name, sizeof(name));

	/* USB keys where a dialog can show; none otherwise. */
	available = kwl_key_ask_available(object->client->server);
	flags = 0U;
	if (available)
		flags = KL_SECURITY_KEY_WIRE_CAPABILITY_USB;

	/* The capabilities event. */
	error = kwl_emit(object->client, object->id, KL_SECURITY_KEY_WIRE_MANAGER_EVENT_CAPABILITIES, &flags, sizeof(flags));
	if (error != 0)
		return error;

	/* Succeeded: the manager knows what it may ask. */
	return 0;
}

/*
 * Carries out a request of a security key manager or request object.
 * Returns 0, or EPROTO for a malformed or refused request (the client
 * ends).
 */
int
kwl_key_ask_object_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	int error;

	/* The manager's requests. */
	if (object->kind == KWL_SECURITY_KEY_MANAGER) {
		error = key_ask_manager_request(object, opcode, bytes, size);
		if (error != 0)
			return error;

		/* Succeeded: the manager is made. */
		return 0;
	}

	/* A request's. */
	error = key_ask_request_request(object, opcode, bytes, size);
	if (error != 0)
		return error;

	/* Succeeded: the request is carried out. */
	return 0;
}

/* Sends failed with a reason; the request ends. */
void
kwl_key_ask_emit_failed(
	struct key_ask_request *request,
	uint32_t reason)
{
	/* The reason; an event that cannot be queued ends the client. */
	(void)key_ask_send(request, KL_SECURITY_KEY_WIRE_EVENT_FAILED, &reason, sizeof(reason));
	request->stage = KEY_ASK_ENDED;
}

/* Sends asking: the dialog shows. */
void
kwl_key_ask_emit_asking(
	struct key_ask_request *request)
{
	/* The event carries nothing; it says nothing of any key. */
	(void)key_ask_send(request, KL_SECURITY_KEY_WIRE_EVENT_ASKING, NULL, 0U);
}

/*
 * Sends the keys' answer: the credential, the authenticator data, the
 * assertion of a sign-in or the attestation of a registration, and done;
 * the request ends.  After an event that cannot be queued, the rest are
 * not sent.
 */
void
kwl_key_ask_emit_result(
	struct key_ask_request *request,
	const struct kl_backend_security_key_result *result)
{
	size_t format_length;
	int error;

	/* Nothing more is answered, whatever becomes of the events. */
	request->stage = KEY_ASK_ENDED;

	/* The credential the key used or made. */
	error = key_ask_send_credential(request, result);
	if (error != 0)
		return;

	/* The authenticator data the key signed over. */
	error = key_ask_send_blocks(request, KL_SECURITY_KEY_WIRE_EVENT_AUTHENTICATOR_DATA, result->authenticator_data, result->authenticator_data_size, NULL, 0U);
	if (error != 0)
		return;

	/* The signature of a sign-in, or the attestation statement of a registration. */
	if (request->operation == KL_SECURITY_KEY_WIRE_OPERATION_GET) {
		error = key_ask_send_blocks(request, KL_SECURITY_KEY_WIRE_EVENT_ASSERTION, result->signature, result->signature_size, result->user_handle, result->user_handle_size);
	} else {
		format_length = strlen(result->format) + 1U;
		error = key_ask_send_blocks(request, KL_SECURITY_KEY_WIRE_EVENT_ATTESTATION, result->format, format_length, result->statement, result->statement_size);
	}

	/* Nothing more to do once the object could not be made. */
	if (error != 0)
		return;

	/* The answer is whole. */
	(void)key_ask_send(request, KL_SECURITY_KEY_WIRE_EVENT_DONE, NULL, 0U);
}

/* Frees a request's record and every copy it holds. */
void
kwl_key_ask_free(
	struct key_ask_request *request)
{
	size_t index;
	void *id;

	/* The strings. */
	free(request->rp_id);
	free(request->appid);
	free(request->user_name);
	free(request->user_display_name);

	/* The credentials' ids, one by one, and the list. */
	for (index = 0U;
	     index < request->credential_count;
	     index++) {
		id = (void *)request->credentials[index].id;
		free(id);
	}

	/* Frees the list and the data. */
	free(request->credentials);

	/* The record. */
	free(request);
}

/* The manager's requests: destroy and create_request. */
static int
key_ask_manager_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	int error;

	/* destroy: the manager goes; its requests live on. */
	if (opcode == KL_SECURITY_KEY_WIRE_MANAGER_DESTROY) {
		if (size != 0U)
			return EPROTO;

		/* Destroys the object. */
		kwl_object_destroy(object);
		return 0;
	}

	/* Nothing else but create_request. */
	if (opcode != KL_SECURITY_KEY_WIRE_MANAGER_CREATE_REQUEST)
		return EPROTO;

	/* Fails a request the manager could not take. */
	error = key_ask_create_request(object, bytes, size);
	if (error != 0)
		return error;

	/* Succeeded: the request object is made. */
	return 0;
}

/* create_request: a request object for a window and an operation, with its record. */
static int
key_ask_create_request(
	struct kwl_object *manager,
	const unsigned char *bytes,
	size_t size)
{
	struct key_ask_request *request;
	struct kwl_object *surface;
	struct kwl_object *created;
	uint32_t id;
	uint32_t surface_id;
	uint32_t operation;
	unsigned count;
	int error;

	/* The new ID, the surface and the operation. */
	if (size != 12U)
		return EPROTO;

	/* Reads the new request's id, surface and operation. */
	id = key_ask_word(bytes, 0U);
	surface_id = key_ask_word(bytes, 4U);
	operation = key_ask_word(bytes, 8U);

	/* The surface is a live surface of the client's. */
	surface = kwl_find(manager->client, surface_id);
	if (surface == NULL || surface->kind != KWL_SURFACE || surface->dead)
		return EPROTO;

	/* A sign-in or a registration. */
	if (operation != KL_SECURITY_KEY_WIRE_OPERATION_GET && operation != KL_SECURITY_KEY_WIRE_OPERATION_CREATE) {
		error = kwl_error_code(manager->client, manager->id, KL_SECURITY_KEY_WIRE_MANAGER_ERROR_OPERATION, "kl_security_key_manager_v1: no such operation");
		return error;
	}

	/* At most four requests of a client, ended ones included until they are destroyed. */
	count = kwl_key_ask_count(manager->client);
	if (count >= KL_SECURITY_KEY_WIRE_REQUESTS_MAX) {
		error = kwl_error_code(manager->client, manager->id, KL_SECURITY_KEY_WIRE_MANAGER_ERROR_TOO_MANY, "kl_security_key_manager_v1: too many requests");
		return error;
	}

	/* The record, then the object under the ID the client chose. */
	request = calloc(1U, sizeof(*request));
	if (request == NULL)
		return EPROTO;

	/* Creates the request's object. */
	created = kwl_create(manager->client, id, KWL_SECURITY_KEY_REQUEST, manager->version);
	if (created == NULL) {
		free(request);
		return EPROTO;
	}

	/* The request as described so far: its window, its operation, and the options' defaults. */
	request->server = manager->client->server;
	request->object = created;
	request->surface = surface;
	request->operation = operation;
	request->stage = KEY_ASK_DESCRIBED;
	request->user_verification = KL_SECURITY_KEY_WIRE_PREFERRED;
	request->timeout_ms = KL_SECURITY_KEY_WIRE_TIMEOUT_DEFAULT_MS;
	kwl_key_ask_add(request);

	/* Succeeded: the client may describe it. */
	return 0;
}

/* A request object's requests: destroy, the setters and start. */
static int
key_ask_request_request(
	struct kwl_object *object,
	uint32_t opcode,
	const unsigned char *bytes,
	size_t size)
{
	struct key_ask_request *request;
	int error;

	/* destroy: the object goes, and with it the operation that runs (kwl_key_ask_gone). */
	if (opcode == KL_SECURITY_KEY_WIRE_DESTROY) {
		if (size != 0U)
			return EPROTO;

		/* Destroys the object. */
		kwl_object_destroy(object);
		return 0;
	}

	/* The object's record, and a request the interface has. */
	request = kwl_key_ask_find(object);
	if (request == NULL || opcode > KL_SECURITY_KEY_WIRE_START)
		return EPROTO;

	/* After the start only destroy is valid. */
	if (request->stage != KEY_ASK_DESCRIBED) {
		error = kwl_error_code(object->client, object->id, KL_SECURITY_KEY_WIRE_ERROR_STARTED, "kl_security_key_request_v1: started already");
		return error;
	}

	/* The setter or the start. */
	switch (opcode) {
	case KL_SECURITY_KEY_WIRE_SET_RELYING_PARTY:
		error = key_ask_set_relying_party(request, bytes, size);
		break;
	case KL_SECURITY_KEY_WIRE_SET_CLIENT_DATA:
		error = key_ask_set_client_data(request, bytes, size);
		break;
	case KL_SECURITY_KEY_WIRE_SET_APPID:
		error = key_ask_set_appid(request, bytes, size);
		break;
	case KL_SECURITY_KEY_WIRE_SET_USER:
		error = key_ask_set_user(request, bytes, size);
		break;
	case KL_SECURITY_KEY_WIRE_SET_OPTIONS:
		error = key_ask_set_options(request, bytes, size);
		break;
	case KL_SECURITY_KEY_WIRE_SET_TIMEOUT:
		error = key_ask_set_timeout(request, bytes, size);
		break;
	case KL_SECURITY_KEY_WIRE_ADD_ALGORITHM:
		error = key_ask_add_algorithm(request, bytes, size);
		break;
	case KL_SECURITY_KEY_WIRE_ADD_CREDENTIAL:
		error = key_ask_add_credential(request, bytes, size);
		break;
	default:
		/* start carries nothing. */
		if (size != 0U)
			return EPROTO;

		/* Starts the dialog. */
		kwl_key_ask_start(request);
		error = 0;
		break;
	}

	/* Passes the error on. */
	if (error != 0)
		return error;

	/* Succeeded: the request is carried out. */
	return 0;
}

/* set_relying_party(string id, string name or null); the name is checked and not kept. */
static int
key_ask_set_relying_party(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	const char *id;
	const char *name;
	size_t id_length;
	size_t name_length;
	size_t offset;
	int error;

	/* The two strings, the second of which may be null, and nothing after them. */
	offset = 0U;
	error = key_ask_string(bytes, size, &offset, &id, &id_length);
	if (error != 0 || id == NULL)
		return EPROTO;

	/* Reads the name. */
	error = key_ask_string(bytes, size, &offset, &name, &name_length);
	if (error != 0 || offset != size)
		return EPROTO;

	/* Within the limits. */
	if (id_length > KL_SECURITY_KEY_WIRE_RP_ID_MAX || name_length > KL_SECURITY_KEY_WIRE_RP_NAME_MAX) {
		error = key_ask_too_large(request);
		return error;
	}

	/* The relying party's ID; its name is never trusted and never shown. */
	key_ask_replace(request, &request->rp_id, id);

	/* Succeeded: the relying party is told. */
	return 0;
}

/* set_client_data(array json): read and hashed now; only what was read and the hash are kept. */
static int
key_ask_set_client_data(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	const unsigned char *data;
	uint32_t length;
	size_t offset;
	int error;
	int done;

	/* The bytes, and nothing after them. */
	offset = 0U;
	error = key_ask_block(bytes, size, &offset, &data, &length);
	if (error != 0 || offset != size)
		return EPROTO;

	/* Within the limit. */
	if (length > KL_SECURITY_KEY_WIRE_CLIENT_DATA_MAX) {
		error = key_ask_too_large(request);
		return error;
	}

	/* What the client data says; bytes that are not client data make the start invalid. */
	request->client_data_given = 1U;
	request->client_data_bad = 0U;
	error = kwl_key_client_data_parse(data, length, request->operation, &request->client_data);
	if (error != 0)
		request->client_data_bad = 1U;

	/* The hash the key signs. */
	done = EVP_Digest(data, length, request->client_data_hash, NULL, EVP_sha256(), NULL);
	if (done != 1)
		request->no_memory = 1U;

	/* Succeeded: the client data is told. */
	return 0;
}

/* set_appid(string appid). */
static int
key_ask_set_appid(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	const char *appid;
	size_t appid_length;
	size_t offset;
	int error;

	/* The string, and nothing after it. */
	offset = 0U;
	error = key_ask_string(bytes, size, &offset, &appid, &appid_length);
	if (error != 0 || appid == NULL || offset != size)
		return EPROTO;

	/* Within the limit. */
	if (appid_length > KL_SECURITY_KEY_WIRE_APPID_MAX) {
		error = key_ask_too_large(request);
		return error;
	}

	/* The appid. */
	key_ask_replace(request, &request->appid, appid);

	/* Succeeded: the appid is told. */
	return 0;
}

/* set_user(array id, string name, string display_name). */
static int
key_ask_set_user(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	const unsigned char *id;
	const char *name;
	const char *display_name;
	uint32_t id_length;
	size_t name_length;
	size_t display_length;
	size_t offset;
	int error;

	/* The id and the two names, and nothing after them. */
	offset = 0U;
	error = key_ask_block(bytes, size, &offset, &id, &id_length);
	if (error != 0)
		return EPROTO;

	/* Reads the account's name. */
	error = key_ask_string(bytes, size, &offset, &name, &name_length);
	if (error != 0 || name == NULL)
		return EPROTO;

	/* Reads the account's display name. */
	error = key_ask_string(bytes, size, &offset, &display_name, &display_length);
	if (error != 0 || display_name == NULL || offset != size)
		return EPROTO;

	/* Within the limits. */
	if (id_length == 0U ||
	    id_length > KL_SECURITY_KEY_WIRE_USER_ID_MAX ||
	    name_length > KL_SECURITY_KEY_WIRE_USER_NAME_MAX ||
	    display_length > KL_SECURITY_KEY_WIRE_USER_NAME_MAX) {
		error = key_ask_too_large(request);
		return error;
	}

	/* The account. */
	memcpy(request->user_id, id, id_length);
	request->user_id_size = id_length;
	key_ask_replace(request, &request->user_name, name);
	key_ask_replace(request, &request->user_display_name, display_name);

	/* Succeeded: the account is told. */
	return 0;
}

/* set_options(uint user_verification, uint resident_key, uint attachment, uint attestation). */
static int
key_ask_set_options(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t user_verification;
	uint32_t resident_key;
	uint32_t attachment;
	uint32_t attestation;
	int error;

	/* The four values. */
	if (size != 16U)
		return EPROTO;

	/* Reads the settings. */
	user_verification = key_ask_word(bytes, 0U);
	resident_key = key_ask_word(bytes, 4U);
	attachment = key_ask_word(bytes, 8U);
	attestation = key_ask_word(bytes, 12U);

	/* Each in its enum. */
	if (user_verification > KL_SECURITY_KEY_WIRE_REQUIRED ||
	    resident_key > KL_SECURITY_KEY_WIRE_REQUIRED ||
	    attachment > KL_SECURITY_KEY_WIRE_ATTACHMENT_CROSS_PLATFORM ||
	    attestation > KL_SECURITY_KEY_WIRE_ATTESTATION_ENTERPRISE) {
		error = kwl_error_code(request->object->client, request->object->id, KL_SECURITY_KEY_WIRE_ERROR_INVALID_VALUE, "kl_security_key_request_v1: value out of range");
		return error;
	}

	/* Without a way to permit it, an enterprise attestation is asked for as indirect. */
	if (attestation == KL_SECURITY_KEY_WIRE_ATTESTATION_ENTERPRISE)
		attestation = KEY_ASK_ATTESTATION_KEPT;

	/* The options. */
	request->user_verification = user_verification;
	request->resident_key = resident_key;
	request->attachment = attachment;
	request->attestation = attestation;

	/* Succeeded: the options are told. */
	return 0;
}

/* set_timeout(uint milliseconds). */
static int
key_ask_set_timeout(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	uint32_t milliseconds;

	/* The one value. */
	if (size != 4U)
		return EPROTO;

	/* Reads the time. */
	milliseconds = key_ask_word(bytes, 0U);

	/* Within the limits. */
	request->timeout_ms = kwl_key_ask_timeout(milliseconds);

	/* Succeeded: the time is told. */
	return 0;
}

/* add_algorithm(int algorithm). */
static int
key_ask_add_algorithm(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	int32_t algorithm;
	int error;

	/* The one value. */
	if (size != 4U)
		return EPROTO;

	/* Reads the algorithm. */
	memcpy(&algorithm, bytes, sizeof(algorithm));

	/* At most the limit. */
	if (request->algorithm_count >= KL_SECURITY_KEY_WIRE_ALGORITHMS_MAX) {
		error = key_ask_too_large(request);
		return error;
	}

	/* The algorithm, in the order of preference. */
	request->algorithms[request->algorithm_count] = algorithm;
	request->algorithm_count++;

	/* Succeeded: the algorithm is added. */
	return 0;
}

/* add_credential(array id, uint transports); the transports are not kept, keys on USB being all there is. */
static int
key_ask_add_credential(
	struct key_ask_request *request,
	const unsigned char *bytes,
	size_t size)
{
	struct kl_backend_security_key_credential *credentials;
	const unsigned char *id;
	uint8_t *copy;
	uint32_t length;
	size_t offset;
	int error;

	/* The id and the transports, and nothing after them. */
	offset = 0U;
	error = key_ask_block(bytes, size, &offset, &id, &length);
	if (error != 0 || size - offset != 4U)
		return EPROTO;

	/* Within the limits. */
	if (length == 0U ||
	    length > KL_SECURITY_KEY_WIRE_CREDENTIAL_ID_MAX ||
	    request->credential_count >= KL_SECURITY_KEY_WIRE_CREDENTIALS_MAX) {
		error = key_ask_too_large(request);
		return error;
	}

	/* A copy of the id; without memory the start fails. */
	copy = malloc(length);
	if (copy == NULL) {
		request->no_memory = 1U;
		return 0;
	}

	/* Copies the id. */
	memcpy(copy, id, length);

	/* The list with room for one more. */
	credentials = realloc(request->credentials, (request->credential_count + 1U) * sizeof(*credentials));
	if (credentials == NULL) {
		free(copy);
		request->no_memory = 1U;
		return 0;
	}

	/* The credential. */
	request->credentials = credentials;
	credentials[request->credential_count].id = copy;
	credentials[request->credential_count].size = length;
	request->credential_count++;

	/* Succeeded: the credential is added. */
	return 0;
}

/* Refuses a request past a limit of the protocol; returns EPROTO. */
static int
key_ask_too_large(
	struct key_ask_request *request)
{
	int error;

	/* The request's error, which ends the client. */
	error = kwl_error_code(request->object->client, request->object->id, KL_SECURITY_KEY_WIRE_ERROR_TOO_LARGE, "kl_security_key_request_v1: too large");
	return error;
}

/* Reads a 32-bit word of a request in the wire's native byte order. */
static uint32_t
key_ask_word(
	const unsigned char *bytes,
	size_t offset)
{
	uint32_t word;

	/* The word. */
	memcpy(&word, bytes + offset, sizeof(word));
	return word;
}

/*
 * Reads a length, that many bytes and the padding to a word at *offset, and
 * moves *offset past them.  Returns 0 with *data pointing into bytes, or
 * EPROTO for a block that does not fit the message.
 */
static int
key_ask_block(
	const unsigned char *bytes,
	size_t size,
	size_t *offset,
	const unsigned char **data,
	uint32_t *length)
{
	uint32_t count;
	size_t padded;

	/* The length within the message. */
	if (size - *offset < 4U)
		return EPROTO;

	/* Reads the count. */
	count = key_ask_word(bytes, *offset);
	*offset += 4U;

	/* The bytes and their padding within it (the length first, so the sum cannot wrap). */
	if (count > size - *offset)
		return EPROTO;

	/* The bytes are padded to a word. */
	padded = ((size_t)count + 3U) & ~(size_t)3U;
	if (padded > size - *offset)
		return EPROTO;

	/* Succeeded: the block, and the next argument's place. */
	*data = bytes + *offset;
	*length = count;
	*offset += padded;
	return 0;
}

/*
 * Reads a string at *offset: *text is NULL for a null string, else the text
 * in bytes, with *text_length its length without the NUL.  Returns 0, or
 * EPROTO for a string that does not fit or is not ended by its one NUL.
 */
static int
key_ask_string(
	const unsigned char *bytes,
	size_t size,
	size_t *offset,
	const char **text,
	size_t *text_length)
{
	const unsigned char *data;
	const void *inner;
	uint32_t length;
	int error;

	/* The block of the string. */
	*text = NULL;
	*text_length = 0U;
	error = key_ask_block(bytes, size, offset, &data, &length);
	if (error != 0)
		return error;

	/* A null string. */
	if (length == 0U)
		return 0;

	/* The text ends with its NUL and has no other. */
	if (data[length - 1U] != '\0')
		return EPROTO;

	/* Refuses a name with a zero inside it. */
	inner = memchr(data, '\0', length - 1U);
	if (inner != NULL)
		return EPROTO;

	/* Succeeded: the text. */
	*text = (const char *)data;
	*text_length = length - 1U;
	return 0;
}

/* Keeps a copy of a string in place of the one kept; without memory the start fails. */
static void
key_ask_replace(
	struct key_ask_request *request,
	char **kept,
	const char *text)
{
	/* The one kept before goes. */
	free(*kept);

	/* The copy. */
	*kept = strdup(text);
	if (*kept == NULL)
		request->no_memory = 1U;
}

/* Queues one of the request's events; an event that cannot be queued ends the client.  Returns 0 or its errno. */
static int
key_ask_send(
	struct key_ask_request *request,
	uint32_t opcode,
	const void *payload,
	size_t size)
{
	struct kwl_client *client;
	int error;

	/* The event to the request's object. */
	client = request->object->client;
	error = kwl_emit(client, request->object->id, opcode, payload, size);
	if (error != 0) {
		kwl_client_fail(client);
		return error;
	}

	/* Succeeded: the event waits for the client. */
	return 0;
}

/* Queues an event of one block, or two (second not NULL or second_size not 0). */
static int
key_ask_send_blocks(
	struct key_ask_request *request,
	uint32_t opcode,
	const void *first,
	size_t first_size,
	const void *second,
	size_t second_size)
{
	unsigned char *payload;
	size_t size;
	size_t offset;
	int two;
	int error;

	/* The authenticator data is alone; the other events carry two blocks, the second of which may be empty. */
	two = 0;
	if (opcode != KL_SECURITY_KEY_WIRE_EVENT_AUTHENTICATOR_DATA)
		two = 1;

	/* The payload's size; one past the wire's is refused by the emit, so it is refused here before it is made. */
	size = key_ask_block_size(first_size);
	if (two)
		size += key_ask_block_size(second_size);

	/* A message too long ends the client. */
	if (size > KWL_WIRE_MAX) {
		kwl_client_fail(request->object->client);
		return EPROTO;
	}

	/* The payload. */
	payload = calloc(1U, size);
	if (payload == NULL) {
		kwl_client_fail(request->object->client);
		return ENOMEM;
	}

	/* Writes the blocks. */
	offset = 0U;
	key_ask_put_block(payload, &offset, first, first_size);
	if (two)
		key_ask_put_block(payload, &offset, second, second_size);

	/* The event. */
	error = key_ask_send(request, opcode, payload, size);
	free(payload);
	if (error != 0)
		return error;

	/* Succeeded: the event waits for the client. */
	return 0;
}

/* Queues the credential event: the id, its transports and attachment, and what the key said of it. */
static int
key_ask_send_credential(
	struct key_ask_request *request,
	const struct kl_backend_security_key_result *result)
{
	unsigned char *payload;
	size_t size;
	size_t offset;
	int error;

	/* The payload's size. */
	size = key_ask_block_size(result->credential_id_size) + 16U;
	if (size > KWL_WIRE_MAX) {
		kwl_client_fail(request->object->client);
		return EPROTO;
	}

	/* The payload. */
	payload = calloc(1U, size);
	if (payload == NULL) {
		kwl_client_fail(request->object->client);
		return ENOMEM;
	}

	/* Writes the credential and its transports. */
	offset = 0U;
	key_ask_put_block(payload, &offset, result->credential_id, result->credential_id_size);
	key_ask_put_word(payload, &offset, KEY_ASK_TRANSPORTS);
	key_ask_put_word(payload, &offset, KEY_ASK_ATTACHMENT);
	key_ask_put_word(payload, &offset, (uint32_t)result->resident_key);
	key_ask_put_word(payload, &offset, (uint32_t)result->appid_used);

	/* The event. */
	error = key_ask_send(request, KL_SECURITY_KEY_WIRE_EVENT_CREDENTIAL, payload, size);
	free(payload);
	if (error != 0)
		return error;

	/* Succeeded: the event waits for the client. */
	return 0;
}

/* The bytes a block of length takes on the wire: its length word, the bytes and the padding. */
static size_t
key_ask_block_size(
	size_t length)
{
	/* The word and the padded bytes. */
	return 4U + ((length + 3U) & ~(size_t)3U);
}

/* Writes a word at *offset and moves past it. */
static void
key_ask_put_word(
	unsigned char *payload,
	size_t *offset,
	uint32_t word)
{
	/* The word in the wire's native byte order. */
	memcpy(payload + *offset, &word, sizeof(word));
	*offset += sizeof(word);
}

/* Writes a block at *offset (the padding is zero already) and moves past it. */
static void
key_ask_put_block(
	unsigned char *payload,
	size_t *offset,
	const void *data,
	size_t length)
{
	/* The length, then the bytes. */
	key_ask_put_word(payload, offset, (uint32_t)length);
	if (length != 0U)
		memcpy(payload + *offset, data, length);

	/* Steps over the bytes and their padding. */
	*offset += (length + 3U) & ~(size_t)3U;
}
