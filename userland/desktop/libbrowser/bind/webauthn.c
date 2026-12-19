/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of WebAuthn: what the prelude's navigator.credentials asks of the engine and the host.
 *
 * - webauthnAvailable(): whether the program can ask an authenticator (its callback, or the software one of the
 *   tests).
 * - webauthnBegin(kind, request, callback): checks a request (0 get, 1 create; request is a record of items,
 *   webauthn-core.h) as the specification asks of the client, makes its client data, and hands it to the host.  It
 *   returns a record: an error (items 10, 11: a DOMException's name and message), or the request's number (1), the
 *   client data's bytes (2) and, when the host answered at once, the answer (3, a record of the same kind the callback
 *   gets).  A request that is not answered yet calls callback(record) later, with an error or the answer's items.
 * - webauthnCancel(id): the page ended the request (abort, timeout, a newer request); the host is told.
 *
 * The record's items, from the prelude (kind, tag, content):
 *   1 relying party ID (text), 2 challenge, 3 timeout in milliseconds (4 bytes), 4 user verification (1 byte:
 *   0 discouraged, 1 preferred, 2 required), 5 a credential (a record of 1 ID, 2 transports' bits), 6 resident key
 *   (as 4), 7 attachment (1 byte: 0 any, 1 platform, 2 cross-platform), 8 an algorithm (4 bytes, signed), 9 user ID,
 *   10 user name, 11 user display name, 12 attestation (1 byte), 13 appid (text), 14 credProps asked (1 byte),
 *   15 relying party name (text).
 * The answer's items: 20 credential ID, 21 authenticator data, 22 signature, 23 user handle, 24 attestation object,
 *   25 transports (1 byte), 26 attachment (1 byte), 27 appid used (1 byte), 28 credProps' rk (1 byte: 1 false,
 *   2 true; absent: not known).
 */

#include "bind/internal.h"
#include "bind/webauthn-core.h"
#include "bind/webauthn-virtual.h"
#include "base/media-type.h"
#include "js/builtin.h"
#include "net/net.h"

#include <browser/browser.h>
#include <compat/crypto/evp.h>

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most credentials and algorithms a request lists, and the timeouts the engine allows (milliseconds). */
#define WEBAUTHN_CREDENTIALS_MAX	256U
#define WEBAUTHN_ALGORITHMS_MAX		32U
#define WEBAUTHN_TIMEOUT_DEFAULT	300000U
#define WEBAUTHN_TIMEOUT_MIN		10000U
#define WEBAUTHN_TIMEOUT_MAX		600000U

/* The items of a request. */
enum {
	WA_RP_ID = 1, WA_CHALLENGE, WA_TIMEOUT, WA_USER_VERIFICATION, WA_CREDENTIAL, WA_RESIDENT_KEY, WA_ATTACHMENT, WA_ALGORITHM,
	WA_USER_ID, WA_USER_NAME, WA_USER_DISPLAY_NAME, WA_ATTESTATION, WA_APPID, WA_CRED_PROPS, WA_RP_NAME
};

/* The items of a record the natives return, and of an answer. */
enum {
	WA_OUT_ID = 1, WA_OUT_CLIENT_DATA, WA_OUT_IMMEDIATE, WA_OUT_ERROR_NAME = 10, WA_OUT_ERROR_MESSAGE,
	WA_OUT_CREDENTIAL_ID = 20, WA_OUT_AUTH_DATA, WA_OUT_SIGNATURE, WA_OUT_USER_HANDLE, WA_OUT_ATTESTATION, WA_OUT_TRANSPORTS,
	WA_OUT_ATTACHMENT, WA_OUT_APPID_USED, WA_OUT_RK
};

/* The COSE algorithms the engine passes on: ES256, EdDSA, RS256. */
#define WEBAUTHN_ALG_ES256	(-7)
#define WEBAUTHN_ALG_EDDSA	(-8)
#define WEBAUTHN_ALG_RS256	(-257)

/*
 * A request under way: its number, the window, the script's callback (a heap root), the request's facts the answer
 * is checked and completed with (the SHA-256 of the relying party's ID and of the appid, the attestation asked for,
 * the credential asked for when only one was, whether credProps was asked and whether the engine's own software
 * authenticator answers), and, for an answer that came while the host was starting it, the answer's record.
 */
struct bind_webauthn_pending {
	struct bind_webauthn_pending *next;
	struct bind_window *window;
	uint64_t id;
	struct vm_cell *callback;
	int create;
	int starting;
	int done;
	int software;
	int attestation;
	int credential_properties;
	int has_appid;
	unsigned char rp_hash[32];
	unsigned char appid_hash[32];
	unsigned char single_id[255];
	size_t single_id_length;
	struct webauthn_bytes answer;
};

/* A request, parsed from its record: the texts are copies, the rest points into the record. */
struct webauthn_options {
	char *rp_id;
	char *rp_name;
	char *user_name;
	char *user_display_name;
	char *appid;
	const unsigned char *challenge;
	size_t challenge_length;
	const unsigned char *user_id;
	size_t user_id_length;
	uint32_t timeout;
	int has_timeout;
	int user_verification;
	int resident_key;
	int attachment;
	int attestation;
	int credential_properties;
	struct browser_authenticator_credential *credentials;
	size_t credential_count;
	int32_t algorithms[WEBAUTHN_ALGORITHMS_MAX];
	size_t algorithm_count;
};

static int webauthn_native_available(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webauthn_native_begin(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webauthn_native_cancel(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webauthn_available(struct bind_window *window);
static int webauthn_parse(const unsigned char *bytes, size_t length, struct webauthn_options *options);
static void webauthn_options_release(struct webauthn_options *options);
static char *webauthn_text(const unsigned char *bytes, size_t length);
static int webauthn_location(struct bind_window *window, int part, struct wb_buffer *out);
static int webauthn_failure(struct webauthn_bytes *out, const char *name, const char *message);
static int webauthn_permission(struct bind_window *window, const char *feature, int *cross_origin, struct wb_buffer *top_origin, const char **refusal);
static void webauthn_sha256(const void *data, size_t length, unsigned char *out);
static void webauthn_pending_free(struct bind_window *window, struct bind_webauthn_pending *pending);
static struct bind_webauthn_pending *webauthn_find(struct bind_window *window, uint64_t id);
static int webauthn_answer_record(const struct bind_webauthn_pending *pending, const struct browser_authenticator_result *result, struct webauthn_bytes *out);
static const char *webauthn_status_name(int status, const char **message);
static int webauthn_record_value(struct vm_realm *realm, const struct webauthn_bytes *record, vm_value *value);

/* The natives of the table. */
struct webauthn_native {
	const char *name;
	unsigned length;
	int (*function)(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
};

static const struct webauthn_native webauthn_natives[] = {
	{ "webauthnAvailable", 0, webauthn_native_available },
	{ "webauthnBegin", 3, webauthn_native_begin },
	{ "webauthnCancel", 1, webauthn_native_cancel }
};

/* Adds the natives of WebAuthn to the prelude's natives. */
int
bind_webauthn_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	size_t index;
	int status;

	status = 0;
	for (index = 0; status == 0 && index < sizeof(webauthn_natives) / sizeof(webauthn_natives[0]); index++) {
		status = js_builtin_function(realm, webauthn_natives[index].name, webauthn_natives[index].length, webauthn_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, natives, webauthn_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}
	return status;
}

/* Hashes with SHA-256 (the library's: the answer is 32 bytes). */
static void
webauthn_sha256(
	const void *data,
	size_t length,
	unsigned char *out)
{
	unsigned int size;

	size = 32;
	if (EVP_Digest(data, length, out, &size, EVP_sha256(), NULL) != 1)
		memset(out, 0, 32);
}

/* Whether the program (or the tests' software authenticator) can answer. */
static int
webauthn_available(
	struct bind_window *window)
{
	if (window->detached)
		return 0;
	if (webauthn_virtual_enabled())
		return 1;
	return window->host.authenticator != NULL && window->host.authenticator->available != NULL &&
	    window->host.authenticator->available(window->host.context);
}

/* webauthnAvailable(): a boolean. */
static int
webauthn_native_available(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);
	*result = vm_value_boolean(webauthn_available(bind_window_of(realm)));
	return 0;
}

/* Copies bytes as a text. */
static char *
webauthn_text(
	const unsigned char *bytes,
	size_t length)
{
	char *text;

	text = malloc(length + 1U);
	if (text == NULL)
		return NULL;
	memcpy(text, bytes, length);
	text[length] = '\0';
	return text;
}

/* Frees what a parsed request owns. */
static void
webauthn_options_release(
	struct webauthn_options *options)
{
	free(options->rp_id);
	free(options->rp_name);
	free(options->user_name);
	free(options->user_display_name);
	free(options->appid);
	free(options->credentials);
	memset(options, 0, sizeof(*options));
}

/* Parses a request's record: 0, EINVAL (a record that is wrong) or ENOMEM. */
static int
webauthn_parse(
	const unsigned char *bytes,
	size_t length,
	struct webauthn_options *options)
{
	struct webauthn_reader reader;
	struct webauthn_reader inner;
	const unsigned char *content;
	const unsigned char *part;
	size_t size;
	size_t part_size;
	unsigned tag;
	unsigned inner_tag;
	int step;
	int inner_step;
	uint32_t value;

	memset(options, 0, sizeof(*options));
	options->timeout = WEBAUTHN_TIMEOUT_DEFAULT;
	options->user_verification = BROWSER_AUTHENTICATOR_PREFERRED;
	webauthn_reader_init(&reader, bytes, length);
	while ((step = webauthn_reader_next(&reader, &tag, &content, &size)) == 1) {
		value = size == 4U ? ((uint32_t)content[0] << 24) | ((uint32_t)content[1] << 16) | ((uint32_t)content[2] << 8) | content[3] : 0;
		switch (tag) {
		case WA_RP_ID:
			free(options->rp_id);
			options->rp_id = webauthn_text(content, size);
			if (options->rp_id == NULL)
				return ENOMEM;
			break;
		case WA_RP_NAME:
			free(options->rp_name);
			options->rp_name = webauthn_text(content, size);
			if (options->rp_name == NULL)
				return ENOMEM;
			break;
		case WA_USER_NAME:
			free(options->user_name);
			options->user_name = webauthn_text(content, size);
			if (options->user_name == NULL)
				return ENOMEM;
			break;
		case WA_USER_DISPLAY_NAME:
			free(options->user_display_name);
			options->user_display_name = webauthn_text(content, size);
			if (options->user_display_name == NULL)
				return ENOMEM;
			break;
		case WA_APPID:
			free(options->appid);
			options->appid = webauthn_text(content, size);
			if (options->appid == NULL)
				return ENOMEM;
			break;
		case WA_CHALLENGE:
			options->challenge = content;
			options->challenge_length = size;
			break;
		case WA_USER_ID:
			options->user_id = content;
			options->user_id_length = size;
			break;
		case WA_TIMEOUT:
			if (size != 4U)
				return EINVAL;
			options->timeout = value;
			options->has_timeout = 1;
			break;
		case WA_USER_VERIFICATION:
		case WA_RESIDENT_KEY:
		case WA_ATTACHMENT:
		case WA_ATTESTATION:
		case WA_CRED_PROPS:
			if (size != 1U || content[0] > 3U)
				return EINVAL;
			if (tag == WA_USER_VERIFICATION)
				options->user_verification = content[0];
			else if (tag == WA_RESIDENT_KEY)
				options->resident_key = content[0];
			else if (tag == WA_ATTACHMENT)
				options->attachment = content[0];
			else if (tag == WA_ATTESTATION)
				options->attestation = content[0];
			else
				options->credential_properties = content[0] != 0;
			break;
		case WA_ALGORITHM:
			if (size != 4U)
				return EINVAL;
			if (options->algorithm_count < WEBAUTHN_ALGORITHMS_MAX)
				options->algorithms[options->algorithm_count++] = (int32_t)value;
			break;
		case WA_CREDENTIAL:
			if (options->credential_count >= WEBAUTHN_CREDENTIALS_MAX)
				return EINVAL;
			if (options->credentials == NULL) {
				options->credentials = calloc(WEBAUTHN_CREDENTIALS_MAX, sizeof(*options->credentials));
				if (options->credentials == NULL)
					return ENOMEM;
			}
			webauthn_reader_init(&inner, content, size);
			while ((inner_step = webauthn_reader_next(&inner, &inner_tag, &part, &part_size)) == 1) {
				if (inner_tag == 1U) {
					options->credentials[options->credential_count].id = part;
					options->credentials[options->credential_count].id_length = part_size;
				} else if (inner_tag == 2U && part_size == 1U) {
					options->credentials[options->credential_count].transports = part[0];
				}
			}
			if (inner_step < 0 || options->credentials[options->credential_count].id == NULL)
				return EINVAL;
			options->credential_count++;
			break;
		default:
			break;
		}
	}
	if (step < 0 || options->challenge == NULL)
		return EINVAL;
	return 0;
}

/* Writes one part of a window's location (as the location object reads it). */
static int
webauthn_location(
	struct bind_window *window,
	int part,
	struct wb_buffer *out)
{
	if (window->owned)
		return bind_frame_location(window, part, out);
	if (window->host.location != NULL)
		return window->host.location(window->host.context, part, out);
	return ENOENT;
}

/* Writes an error as a record. */
static int
webauthn_failure(
	struct webauthn_bytes *out,
	const char *name,
	const char *message)
{
	webauthn_item(out, WA_OUT_ERROR_NAME, name, strlen(name));
	return webauthn_item(out, WA_OUT_ERROR_MESSAGE, message, strlen(message));
}

/*
 * Checks the permissions of the frames the window is in: each frame whose document is of another origin than its
 * parent's needs the allow attribute to give it the feature.  *cross_origin says whether the window is in such a
 * frame, and top_origin then has the top window's origin.  Returns 0 (with *refusal set when a frame lacks the
 * permission), or an error.
 */
static int
webauthn_permission(
	struct bind_window *window,
	const char *feature,
	int *cross_origin,
	struct wb_buffer *top_origin,
	const char **refusal)
{
	struct bind_window *parent;
	struct bind_window *child;
	struct wb_buffer child_origin;
	struct wb_buffer parent_origin;
	struct wb_buffer allow;
	struct vm_string *attribute;
	int error;
	int permitted;

	*cross_origin = 0;
	*refusal = NULL;
	error = 0;
	child = window;
	while (error == 0 && child->frame != NULL) {
		parent = child->frame->node.document->view;
		if (parent == NULL || parent->detached)
			break;
		wb_buffer_init(&child_origin);
		wb_buffer_init(&parent_origin);
		error = webauthn_location(child, BIND_LOCATION_ORIGIN, &child_origin);
		if (error == 0)
			error = webauthn_location(parent, BIND_LOCATION_ORIGIN, &parent_origin);
		if (error == 0 && (child_origin.length != parent_origin.length || memcmp(child_origin.data, parent_origin.data, child_origin.length) != 0 ||
		    strcmp(wb_buffer_string(&child_origin), "null") == 0)) {
			/* A frame of another origin: its allow attribute must give the feature. */
			*cross_origin = 1;
			wb_buffer_init(&allow);
			attribute = dom_attribute_ascii(child->frame, "allow");
			if (attribute != NULL)
				error = vm_string_to_utf8(attribute, &allow);
			permitted = error == 0 && attribute != NULL &&
			    webauthn_allow_permits(wb_buffer_string(&allow), feature, wb_buffer_string(&child_origin), wb_buffer_string(&parent_origin));
			wb_buffer_release(&allow);
			if (error == 0 && !permitted && *refusal == NULL)
				*refusal = "The feature is not enabled in this document: the permissions policy of a frame of another origin does not allow it.";
		}
		wb_buffer_release(&child_origin);
		wb_buffer_release(&parent_origin);
		child = parent;
	}

	/* The top window's origin, for the client data of a frame of another origin. */
	if (error == 0 && *cross_origin)
		error = webauthn_location(child, BIND_LOCATION_ORIGIN, top_origin);
	return error;
}

/* Finds a window's request by number. */
static struct bind_webauthn_pending *
webauthn_find(
	struct bind_window *window,
	uint64_t id)
{
	struct bind_webauthn_pending *pending;

	for (pending = window->webauthn; pending != NULL; pending = pending->next) {
		if (pending->id == id)
			return pending;
	}
	return NULL;
}

/* Takes a request out of its window's list and frees it (its root dropped). */
static void
webauthn_pending_free(
	struct bind_window *window,
	struct bind_webauthn_pending *pending)
{
	struct bind_webauthn_pending **link;

	link = &window->webauthn;
	while (*link != NULL && *link != pending)
		link = &(*link)->next;
	if (*link == pending)
		*link = pending->next;
	vm_heap_remove_root(window->realm->heap, &pending->callback);
	webauthn_bytes_release(&pending->answer);
	free(pending);
}

/* Ends a window's requests: the program is told they are over when asked, and the records go. */
void
bind_webauthn_end(
	struct bind_window *window,
	int cancel)
{
	struct bind_webauthn_pending *pending;

	while ((pending = window->webauthn) != NULL) {
		if (cancel && !pending->software && !pending->starting && window->host.authenticator != NULL &&
		    window->host.authenticator->cancel != NULL)
			window->host.authenticator->cancel(window->host.context, window, pending->id);
		webauthn_pending_free(window, pending);
	}
}

/* The name of the DOMException of a status, with its message. */
static const char *
webauthn_status_name(
	int status,
	const char **message)
{
	switch (status) {
	case BROWSER_AUTHENTICATOR_INVALID_STATE:
		*message = "The user attempted to register an authenticator that contains one of the credentials already registered with the relying party.";
		return "InvalidStateError";
	case BROWSER_AUTHENTICATOR_NOT_SUPPORTED:
		*message = "The authenticator does not support what the request asks for.";
		return "NotSupportedError";
	case BROWSER_AUTHENTICATOR_CONSTRAINT:
		*message = "No authenticator meets what the request requires.";
		return "ConstraintError";
	case BROWSER_AUTHENTICATOR_UNKNOWN:
		*message = "An unknown error occurred while talking to the authenticator.";
		return "UnknownError";
	default:
		*message = "The operation either timed out or was not allowed.";
		return "NotAllowedError";
	}
}

/*
 * Makes the record of an answer from the host's: the error, or the credential's ID, the authenticator data, the
 * signature and the rest, assembled as the specification asks (a U2F answer into the data of CTAP2, the attestation
 * "none" made of any other).  Returns 0, or ENOMEM; an answer that is wrong becomes an error in the record.
 */
static int
webauthn_answer_record(
	const struct bind_webauthn_pending *pending,
	const struct browser_authenticator_result *result,
	struct webauthn_bytes *out)
{
	struct webauthn_bytes data;
	struct webauthn_bytes object;
	struct webauthn_bytes signature;
	const unsigned char *id;
	const unsigned char *expected;
	const unsigned char *auth_data;
	size_t id_length;
	size_t auth_length;
	const char *message;
	const char *name;
	unsigned char flag;
	int error;
	int u2f;

	if (result->status != BROWSER_AUTHENTICATOR_OK) {
		name = webauthn_status_name((int)result->status, &message);
		return webauthn_failure(out, name, message);
	}
	u2f = result->form == BROWSER_AUTHENTICATOR_FORM_U2F;
	webauthn_bytes_init(&data);
	webauthn_bytes_init(&object);
	webauthn_bytes_init(&signature);
	id = result->credential_id;
	id_length = result->credential_id_length;
	auth_data = NULL;
	auth_length = 0;
	error = 0;
	expected = pending->rp_hash;

	if (!pending->create) {
		/* The credential: the one the host says, else the only one the page allowed. */
		if (id == NULL && pending->single_id_length != 0) {
			id = pending->single_id;
			id_length = pending->single_id_length;
		}
		if (u2f) {
			/* The data a U2F answer stands for: the application parameter, the flags, the counter. */
			if (result->u2f_signature == NULL || result->u2f_signature_length == 0 || id == NULL) {
				webauthn_bytes_release(&data);
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			webauthn_bytes_append(&data, "", 0);
			data.data = malloc(WEBAUTHN_AUTH_DATA_BASE);
			if (data.data == NULL)
				return ENOMEM;
			data.capacity = WEBAUTHN_AUTH_DATA_BASE;
			data.length = WEBAUTHN_AUTH_DATA_BASE;
			webauthn_u2f_auth_data(result->appid_used && pending->has_appid ? pending->appid_hash : pending->rp_hash, result->u2f_presence,
			    result->u2f_counter, data.data);
			auth_data = data.data;
			auth_length = data.length;
			webauthn_bytes_append(&signature, result->u2f_signature, result->u2f_signature_length);
		} else {
			auth_data = result->authenticator_data;
			auth_length = result->authenticator_data_length;
			if (auth_data == NULL || auth_length < WEBAUTHN_AUTH_DATA_BASE || result->signature == NULL || id == NULL) {
				webauthn_bytes_release(&data);
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			webauthn_bytes_append(&signature, result->signature, result->signature_length);
			if (result->appid_used && pending->has_appid)
				expected = pending->appid_hash;
			if (memcmp(auth_data, expected, 32) != 0) {
				webauthn_bytes_release(&data);
				webauthn_bytes_release(&signature);
				return webauthn_failure(out, "NotAllowedError", "The authenticator's answer is for another relying party.");
			}
		}
		webauthn_item(out, WA_OUT_CREDENTIAL_ID, id, id_length);
		webauthn_item(out, WA_OUT_AUTH_DATA, auth_data, auth_length);
		webauthn_item(out, WA_OUT_SIGNATURE, signature.data, signature.length);
		if (result->user_handle != NULL && result->user_handle_length != 0)
			webauthn_item(out, WA_OUT_USER_HANDLE, result->user_handle, result->user_handle_length);
		if (result->appid_used && pending->has_appid) {
			flag = 1;
			webauthn_item(out, WA_OUT_APPID_USED, &flag, 1);
		}
	} else {
		/* A registration: the data and the attestation object. */
		if (u2f) {
			if (result->credential_id == NULL || result->u2f_public_key == NULL || result->u2f_certificate == NULL ||
			    result->u2f_signature == NULL) {
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			error = webauthn_u2f_attestation(pending->rp_hash, result->u2f_public_key, result->credential_id, result->credential_id_length,
			    result->u2f_certificate, result->u2f_certificate_length, result->u2f_signature, result->u2f_signature_length, &object, &data);
			if (error == EINVAL)
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not valid.");
			if (error != 0)
				return error;
			auth_data = data.data;
			auth_length = data.length;
			if (pending->attestation == BROWSER_AUTHENTICATOR_ATTESTATION_NONE) {
				webauthn_bytes_release(&object);
				webauthn_attestation_object("none", NULL, 0, auth_data, auth_length, &object);
			}
		} else {
			if (result->authenticator_data == NULL || result->authenticator_data_length < WEBAUTHN_AUTH_DATA_BASE) {
				return webauthn_failure(out, "UnknownError", "The authenticator's answer is not complete.");
			}
			webauthn_bytes_append(&data, result->authenticator_data, result->authenticator_data_length);
			if (data.error != 0)
				return data.error;
			auth_data = data.data;
			auth_length = data.length;
			if (memcmp(auth_data, pending->rp_hash, 32) != 0) {
				webauthn_bytes_release(&data);
				return webauthn_failure(out, "NotAllowedError", "The authenticator's answer is for another relying party.");
			}
			if (pending->attestation == BROWSER_AUTHENTICATOR_ATTESTATION_NONE || result->attestation_format == NULL) {
				webauthn_auth_data_anonymous(data.data, data.length);
				webauthn_attestation_object("none", NULL, 0, data.data, data.length, &object);
			} else {
				webauthn_attestation_object(result->attestation_format, result->attestation_statement,
				    result->attestation_statement_length, data.data, data.length, &object);
			}
		}
		if (id == NULL && webauthn_auth_data_credential_id(auth_data, auth_length, &id, &id_length) != 0) {
			webauthn_bytes_release(&data);
			webauthn_bytes_release(&object);
			return webauthn_failure(out, "UnknownError", "The authenticator's answer is not valid.");
		}
		webauthn_item(out, WA_OUT_CREDENTIAL_ID, id, id_length);
		webauthn_item(out, WA_OUT_AUTH_DATA, auth_data, auth_length);
		webauthn_item(out, WA_OUT_ATTESTATION, object.data, object.length);
		flag = (unsigned char)(result->transports & 0xffU);
		webauthn_item(out, WA_OUT_TRANSPORTS, &flag, 1);
		if (pending->credential_properties && result->resident_key != BROWSER_AUTHENTICATOR_OPTION_UNSET) {
			flag = result->resident_key == BROWSER_AUTHENTICATOR_OPTION_TRUE ? 2U : 1U;
			webauthn_item(out, WA_OUT_RK, &flag, 1);
		}
	}
	flag = (unsigned char)result->attachment;
	webauthn_item(out, WA_OUT_ATTACHMENT, &flag, 1);
	error = out->error;
	webauthn_bytes_release(&data);
	webauthn_bytes_release(&object);
	webauthn_bytes_release(&signature);
	return error;
}

/* Makes the script's ArrayBuffer of a record. */
static int
webauthn_record_value(
	struct vm_realm *realm,
	const struct webauthn_bytes *record,
	vm_value *value)
{
	return js_typed_buffer_from(realm, record->data, record->length, value);
}

/*
 * The host's answer to a request: when the host is still starting it the answer is kept for webauthnBegin to return;
 * else the script's callback is called with the record, and the request is over.
 */
int
bind_webauthn_complete(
	struct bind_window *window,
	uint64_t id,
	const struct browser_authenticator_result *result)
{
	struct bind_webauthn_pending *pending;
	struct webauthn_bytes record;
	struct vm_realm *realm;
	vm_value argument;
	vm_value returned;
	vm_value callback;
	int status;
	int error;

	/* A host that answers while it starts the request does not know its number to the engine yet: it is the one starting. */
	pending = webauthn_find(window, id);
	if (pending == NULL) {
		for (pending = window->webauthn; pending != NULL && !pending->starting; pending = pending->next)
			;
		if (pending != NULL)
			pending->id = id;
	}
	if (pending == NULL || pending->done || window->detached)
		return ENOENT;

	/* The record of the answer. */
	webauthn_bytes_init(&record);
	error = webauthn_answer_record(pending, result, &record);
	if (error != 0) {
		webauthn_bytes_release(&record);
		return error;
	}

	/* While the host starts it, the request is not the script's yet. */
	if (pending->starting) {
		webauthn_bytes_release(&pending->answer);
		pending->answer = record;
		pending->done = 1;
		return 0;
	}

	/* Else the script's callback, then the microtasks it queued. */
	realm = window->realm;
	callback = vm_value_cell(pending->callback);
	status = webauthn_record_value(realm, &record, &argument);
	webauthn_bytes_release(&record);
	if (status == 0) {
		status = vm_call(realm, callback, VM_VALUE_UNDEFINED, &argument, 1, &returned);
		if (status == VM_THROWN) {
			bind_report_exception(window, realm->exception);
			realm->exception = VM_VALUE_UNDEFINED;
			status = 0;
		}
	} else if (status == VM_THROWN) {
		realm->exception = VM_VALUE_UNDEFINED;
		status = ENOMEM;
	}
	webauthn_pending_free(window, pending);
	if (status == 0)
		status = bind_checkpoint(window);
	return status;
}

/* webauthnCancel(id). */
static int
webauthn_native_cancel(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_webauthn_pending *pending;
	struct bind_window *window;
	vm_value argument;
	double number;
	int status;

	UNUSED_PARAMETER(this_value);
	*result = VM_VALUE_UNDEFINED;
	window = bind_window_of(realm);
	argument = js_argument(args, count, 0);
	status = vm_to_number(realm, argument, &number);
	if (status != 0)
		return status;
	pending = webauthn_find(window, (uint64_t)number);
	if (pending == NULL)
		return 0;
	if (!pending->software && !pending->starting && window->host.authenticator != NULL && window->host.authenticator->cancel != NULL)
		window->host.authenticator->cancel(window->host.context, window, pending->id);
	webauthn_pending_free(window, pending);
	return 0;
}

/*
 * webauthnBegin(kind, request, callback): see the top of the file.
 */
static int
webauthn_native_begin(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct browser_authenticator_request request;
	struct webauthn_virtual_answer answer;
	struct webauthn_options options;
	struct bind_webauthn_pending *pending;
	struct bind_window *window;
	struct webauthn_bytes out;
	struct webauthn_bytes client_data;
	struct wb_buffer origin;
	struct wb_buffer hostname;
	struct wb_buffer protocol;
	struct wb_buffer top_origin;
	unsigned char *bytes;
	size_t length;
	const char *refusal;
	const char *rp_id;
	const char *feature;
	const char *scheme;
	char *text;
	uint32_t id32;
	size_t index;
	size_t json_length;
	vm_value callback;
	int create;
	int cross_origin;
	int software;
	int supported;
	int status;
	int error;

	UNUSED_PARAMETER(this_value);
	window = bind_window_of(realm);
	callback = js_argument(args, count, 2);
	if (!vm_value_is_callable(callback))
		return vm_throw_type_error(realm, "A WebAuthn request needs a callback.");
	create = (int)vm_value_as_int32(js_argument(args, count, 0)) == 1;
	bytes = NULL;
	length = 0;
	if (!js_typed_bytes(js_argument(args, count, 1), &bytes, &length))
		return vm_throw_type_error(realm, "A WebAuthn request is bytes.");

	/* The request's record. */
	webauthn_bytes_init(&out);
	wb_buffer_init(&origin);
	wb_buffer_init(&hostname);
	wb_buffer_init(&protocol);
	wb_buffer_init(&top_origin);
	webauthn_bytes_init(&client_data);
	pending = NULL;
	status = 0;
	error = webauthn_parse(bytes, length, &options);
	if (error == ENOMEM)
		status = ENOMEM;
	if (error == EINVAL) {
		webauthn_failure(&out, "TypeError", "The request is not valid.");
		goto done;
	}
	if (status != 0)
		goto done;
	if (!webauthn_available(window)) {
		webauthn_failure(&out, "NotSupportedError", "No authenticator is available.");
		goto done;
	}

	/* The frames' permissions: the specification asks them before the origin. */
	feature = create ? "publickey-credentials-create" : "publickey-credentials-get";
	error = webauthn_permission(window, feature, &cross_origin, &top_origin, &refusal);
	if (error == ENOMEM) {
		status = ENOMEM;
		goto done;
	}
	if (error != 0) {
		webauthn_failure(&out, "NotAllowedError", "The origin of the document is not valid for WebAuthn.");
		goto done;
	}
	if (refusal != NULL) {
		webauthn_failure(&out, "NotAllowedError", refusal);
		goto done;
	}

	/* The origin of the document: a web origin, in a secure context. */
	error = webauthn_location(window, BIND_LOCATION_ORIGIN, &origin);
	if (error == 0)
		error = webauthn_location(window, BIND_LOCATION_HOSTNAME, &hostname);
	if (error == 0)
		error = webauthn_location(window, BIND_LOCATION_PROTOCOL, &protocol);
	if (error == ENOMEM) {
		status = ENOMEM;
		goto done;
	}
	scheme = wb_buffer_string(&protocol);
	if (error != 0 || window->opaque || strcmp(wb_buffer_string(&origin), "null") == 0 || origin.length == 0 ||
	    (strcmp(scheme, "https:") != 0 && strcmp(scheme, "http:") != 0)) {
		webauthn_failure(&out, "NotAllowedError", "The origin of the document is not valid for WebAuthn.");
		goto done;
	}
	if (!webauthn_secure_context(strcmp(scheme, "https:") == 0 ? "https" : "http", wb_buffer_string(&hostname))) {
		webauthn_failure(&out, "SecurityError", "WebAuthn needs a secure context.");
		goto done;
	}

	/* The relying party's ID: the page's host, or a registrable domain suffix of it. */
	rp_id = options.rp_id != NULL ? options.rp_id : wb_buffer_string(&hostname);
	if (!webauthn_host_is_domain(wb_buffer_string(&hostname))) {
		webauthn_failure(&out, "SecurityError", "This is an invalid domain.");
		goto done;
	}
	if (!webauthn_rp_id_valid(rp_id, wb_buffer_string(&hostname))) {
		webauthn_failure(&out, "SecurityError", "The relying party ID is not a registrable domain suffix of, nor equal to the current domain.");
		goto done;
	}

	/* The appid extension (a get). */
	if (!create && options.appid != NULL) {
		if (strcmp(scheme, "https:") != 0 || !webauthn_appid_allowed(options.appid, wb_buffer_string(&hostname), rp_id)) {
			webauthn_failure(&out, "SecurityError", "The appid is not allowed for this origin.");
			goto done;
		}
	}

	/* The algorithms of a registration: the page's, or the two it gets by default; those the engine passes on. */
	if (create) {
		if (options.algorithm_count == 0) {
			options.algorithms[0] = WEBAUTHN_ALG_ES256;
			options.algorithms[1] = WEBAUTHN_ALG_RS256;
			options.algorithm_count = 2;
		}
		supported = 0;
		for (index = 0; index < options.algorithm_count; index++) {
			if (options.algorithms[index] == WEBAUTHN_ALG_ES256 || options.algorithms[index] == WEBAUTHN_ALG_EDDSA ||
			    options.algorithms[index] == WEBAUTHN_ALG_RS256)
				supported = 1;
		}
		if (!supported) {
			webauthn_failure(&out, "NotSupportedError", "None of the algorithms asked for is supported.");
			goto done;
		}
	}

	/* The client data and its hash. */
	json_length = webauthn_client_data_json(NULL, 0, create ? "webauthn.create" : "webauthn.get", options.challenge, options.challenge_length,
	    wb_buffer_string(&origin), cross_origin, cross_origin ? wb_buffer_string(&top_origin) : NULL);
	text = malloc(json_length + 1U);
	if (json_length == 0 || text == NULL) {
		free(text);
		status = ENOMEM;
		goto done;
	}
	webauthn_client_data_json(text, json_length, create ? "webauthn.create" : "webauthn.get", options.challenge, options.challenge_length,
	    wb_buffer_string(&origin), cross_origin, cross_origin ? wb_buffer_string(&top_origin) : NULL);
	webauthn_bytes_append(&client_data, text, json_length);
	free(text);

	/* The request for the host. */
	memset(&request, 0, sizeof(request));
	request.operation = create ? BROWSER_AUTHENTICATOR_CREATE : BROWSER_AUTHENTICATOR_GET;
	request.rp_id = rp_id;
	request.rp_name = options.rp_name;
	request.origin = wb_buffer_string(&origin);
	request.top_origin = cross_origin ? wb_buffer_string(&top_origin) : NULL;
	request.cross_origin = cross_origin;
	request.client_data_json = client_data.data;
	request.client_data_json_length = client_data.length;
	webauthn_sha256(client_data.data, client_data.length, request.client_data_hash);
	request.credentials = options.credentials;
	request.credential_count = options.credential_count;
	request.user_verification = (enum browser_authenticator_requirement)options.user_verification;
	request.resident_key = (enum browser_authenticator_requirement)options.resident_key;
	request.user_verification_option = BROWSER_AUTHENTICATOR_OPTION_UNSET;
	if (options.user_verification == BROWSER_AUTHENTICATOR_REQUIRED)
		request.user_verification_option = BROWSER_AUTHENTICATOR_OPTION_TRUE;
	else if (options.user_verification == BROWSER_AUTHENTICATOR_DISCOURAGED)
		request.user_verification_option = BROWSER_AUTHENTICATOR_OPTION_FALSE;
	request.resident_key_option = BROWSER_AUTHENTICATOR_OPTION_UNSET;
	if (create && options.resident_key == BROWSER_AUTHENTICATOR_REQUIRED)
		request.resident_key_option = BROWSER_AUTHENTICATOR_OPTION_TRUE;
	else if (create && options.resident_key == BROWSER_AUTHENTICATOR_DISCOURAGED)
		request.resident_key_option = BROWSER_AUTHENTICATOR_OPTION_FALSE;
	request.attachment = (enum browser_authenticator_attachment)options.attachment;
	request.attestation = (enum browser_authenticator_attestation)options.attestation;
	request.algorithms = options.algorithms;
	request.algorithm_count = create ? options.algorithm_count : 0;
	request.user_id = options.user_id;
	request.user_id_length = options.user_id_length;
	request.user_name = options.user_name;
	request.user_display_name = options.user_display_name;
	request.appid = create ? NULL : options.appid;
	request.timeout_ms = options.has_timeout ? options.timeout : WEBAUTHN_TIMEOUT_DEFAULT;
	if (request.timeout_ms < WEBAUTHN_TIMEOUT_MIN)
		request.timeout_ms = WEBAUTHN_TIMEOUT_MIN;
	if (request.timeout_ms > WEBAUTHN_TIMEOUT_MAX)
		request.timeout_ms = WEBAUTHN_TIMEOUT_MAX;
	request.credential_properties = create && options.credential_properties;

	/* The record of the request under way, its callback a root. */
	pending = calloc(1, sizeof(*pending));
	if (pending == NULL) {
		status = ENOMEM;
		goto done;
	}
	pending->window = window;
	pending->callback = vm_value_as_cell(callback);
	status = vm_heap_add_root(realm->heap, &pending->callback);
	if (status != 0) {
		free(pending);
		pending = NULL;
		goto done;
	}
	pending->next = window->webauthn;
	window->webauthn = pending;
	pending->create = create;
	pending->attestation = options.attestation;
	pending->credential_properties = request.credential_properties;
	webauthn_sha256(rp_id, strlen(rp_id), pending->rp_hash);
	if (!create && options.appid != NULL) {
		pending->has_appid = 1;
		webauthn_sha256(options.appid, strlen(options.appid), pending->appid_hash);
	}
	if (!create && options.credential_count == 1U && options.credentials[0].id_length <= sizeof(pending->single_id)) {
		memcpy(pending->single_id, options.credentials[0].id, options.credentials[0].id_length);
		pending->single_id_length = options.credentials[0].id_length;
	}

	/* The host, or the tests' software authenticator, takes it. */
	software = webauthn_virtual_enabled();
	pending->software = software;
	pending->starting = 1;
	if (software) {
		request.id = ++window->next_webauthn;
		pending->id = request.id;
		error = webauthn_virtual_handle(&request, &answer);
		if (error == 0) {
			error = webauthn_answer_record(pending, &answer.result, &pending->answer);
			pending->done = error == 0;
			webauthn_virtual_release(&answer);
		} else if (error == 1) {
			error = 0;
		}
	} else {
		error = window->host.authenticator->start(window->host.context, window, &request);
		pending->id = request.id;
	}
	pending->starting = 0;
	if (error == ENOMEM) {
		status = ENOMEM;
		goto done;
	}
	if (error != 0) {
		webauthn_failure(&out, "NotAllowedError", "The operation either timed out or was not allowed.");
		goto done;
	}

	/* The record the script gets: the request's number and client data, and an answer that came at once. */
	id32 = (uint32_t)pending->id;
	{
		unsigned char number[4] = { (unsigned char)(id32 >> 24), (unsigned char)(id32 >> 16), (unsigned char)(id32 >> 8), (unsigned char)id32 };

		webauthn_item(&out, WA_OUT_ID, number, 4);
	}
	webauthn_item(&out, WA_OUT_CLIENT_DATA, client_data.data, client_data.length);
	if (pending->done) {
		webauthn_item(&out, WA_OUT_IMMEDIATE, pending->answer.data, pending->answer.length);
		webauthn_pending_free(window, pending);
		pending = NULL;
	}

done:
	/* A request that failed before it was the host's goes; the host's own is the script's from here. */
	if (pending != NULL && (status != 0 || (out.length != 0 && out.data[0] == WA_OUT_ERROR_NAME)))
		webauthn_pending_free(window, pending);
	webauthn_options_release(&options);
	wb_buffer_release(&origin);
	wb_buffer_release(&hostname);
	wb_buffer_release(&protocol);
	wb_buffer_release(&top_origin);
	webauthn_bytes_release(&client_data);
	if (status == 0 && out.error != 0)
		status = out.error;
	if (status == 0)
		status = webauthn_record_value(realm, &out, result);
	webauthn_bytes_release(&out);
	return status;
}
