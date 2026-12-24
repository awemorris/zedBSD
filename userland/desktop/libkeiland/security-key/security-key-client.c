/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The application's side of the security keys
 * (<keiland/keiland_security_key.h>): the system carries an operation out.
 *
 * The first call that asks binds the compositor's kl_security_key_manager_v1
 * on the application's connection and learns what it serves.  An operation
 * is one kl_security_key_request_v1 object: the request is checked whole
 * before anything is sent (so that no input of an application can end its
 * connection), described and started, and the compositor shows its own
 * dialog over the window, takes the key, the touch, the PIN and the account,
 * and answers with the result's parts and done, or with failed.  The answer
 * is copied, and the attestation object of a registration made of it here.
 * Everything runs on the application's thread; the events come in
 * kl_app_dispatch, and notify is called from there.
 */

#include "security-key-client.h"

#include "security-key-protocol.h"

#include "kl-security-key-protocol.h"

#include "../ui/window.h"

#include <wayland-client.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The fewest bytes of authenticator data: the relying party's hash, the flags and the counter. */
#define KEY_AUTHENTICATOR_DATA_MIN	37U

/* Marks a parameter a function takes for its type's sake and does not use. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The wire's reasons of failed are the public errors. */
_Static_assert(KL_SECURITY_KEY_WIRE_NOT_ALLOWED == KL_SECURITY_KEY_ERROR_NOT_ALLOWED, "the wire's not_allowed is not the header's");
_Static_assert(KL_SECURITY_KEY_WIRE_EXCLUDED == KL_SECURITY_KEY_ERROR_EXCLUDED, "the wire's excluded is not the header's");
_Static_assert(KL_SECURITY_KEY_WIRE_BUSY == KL_SECURITY_KEY_ERROR_BUSY, "the wire's busy is not the header's");
_Static_assert(KL_SECURITY_KEY_WIRE_INVALID == KL_SECURITY_KEY_ERROR_INVALID, "the wire's invalid is not the header's");
_Static_assert(KL_SECURITY_KEY_WIRE_FAILED == KL_SECURITY_KEY_ERROR_FAILED, "the wire's failed is not the header's");

/* The events of kl_security_key_manager_v1, in order. */
struct key_manager_listener {
	void (*capabilities)(void *data, struct wl_proxy *proxy, uint32_t capabilities);
};

/* The events of kl_security_key_request_v1, in order. */
struct key_request_listener {
	void (*asking)(void *data, struct wl_proxy *proxy);
	void (*credential)(void *data, struct wl_proxy *proxy, struct wl_array *id, uint32_t transports, uint32_t attachment,
	    int32_t resident_key, uint32_t appid_used);
	void (*authenticator_data)(void *data, struct wl_proxy *proxy, struct wl_array *bytes);
	void (*assertion)(void *data, struct wl_proxy *proxy, struct wl_array *signature, struct wl_array *user_handle);
	void (*attestation)(void *data, struct wl_proxy *proxy, const char *format, struct wl_array *statement);
	void (*done)(void *data, struct wl_proxy *proxy);
	void (*failed)(void *data, struct wl_proxy *proxy, uint32_t reason);
};

static int key_client_open(struct kl_app *app);
static int key_client_send(struct kl_security_key *operation, const struct kl_security_key_request *request, struct wl_surface *surface, const char *rp_name, const char *user_name, const char *display_name);
static void key_client_end(struct kl_security_key *operation, unsigned error);
static void key_client_destroy_proxy(struct kl_security_key *operation);
static void key_client_keep(struct kl_security_key *operation, struct keiui_key_bytes *kept, const void *bytes, size_t size);
static void key_client_free(struct kl_security_key *operation);
static char *key_client_cut(const char *name);
static void key_capabilities(void *data, struct wl_proxy *proxy, uint32_t capabilities);
static void key_asking(void *data, struct wl_proxy *proxy);
static void key_credential(void *data, struct wl_proxy *proxy, struct wl_array *id, uint32_t transports, uint32_t attachment, int32_t resident_key, uint32_t appid_used);
static void key_authenticator_data(void *data, struct wl_proxy *proxy, struct wl_array *bytes);
static void key_assertion(void *data, struct wl_proxy *proxy, struct wl_array *signature, struct wl_array *user_handle);
static void key_attestation(void *data, struct wl_proxy *proxy, const char *format, struct wl_array *statement);
static void key_done(void *data, struct wl_proxy *proxy);
static void key_failed(void *data, struct wl_proxy *proxy, uint32_t reason);

static const struct key_manager_listener key_manager_events = {
	key_capabilities
};

static const struct key_request_listener key_request_events = {
	key_asking,
	key_credential,
	key_authenticator_data,
	key_assertion,
	key_attestation,
	key_done,
	key_failed
};

/* Tells what this system serves. */
unsigned
kl_security_key_capabilities(
	struct kl_app *app)
{
	const struct keiui_security_keys *keys;
	int error;

	/* The manager, asked once. */
	if (app == NULL)
		return 0U;

	/* An application whose compositor cannot serve keys gets nothing. */
	error = key_client_open(app);
	if (error != 0)
		return 0U;

	/* Keys on USB are what a compositor serves today. */
	keys = app->security_keys;
	if ((keys->capabilities & KL_SECURITY_KEY_WIRE_CAPABILITY_USB) == 0U)
		return 0U;

	/* Succeeded: the calls work. */
	return KL_SECURITY_KEY_AVAILABLE;
}

/*
 * Starts an operation.  Everything that could be refused is checked, and all
 * the memory the call needs taken, before anything is sent.
 */
int
kl_security_key_start(
	const struct kl_security_key_request *request,
	struct kl_security_key **operation)
{
	struct kl_security_key_request taken;
	struct keiui_security_keys *keys;
	struct kl_security_key *made;
	struct kl_window *window;
	struct kl_app *app;
	const char *given_name;
	const char *display_name;
	char *rp_name;
	char *user_name;
	char *user_display_name;
	int error;

	/* The request as far as the application filled it. */
	if (request == NULL || operation == NULL)
		return EINVAL;

	/* Takes the fields the application filled. */
	*operation = NULL;
	error = keiui_key_request_take(request, &taken);
	if (error != 0)
		return error;

	/* Refuses a request the wire cannot carry. */
	error = keiui_key_request_valid(&taken);
	if (error != 0)
		return error;

	/* A window of an application, whose dispatch brings the end. */
	window = taken.window;
	if (window->app == NULL || window->surface == NULL)
		return EINVAL;

	/* The window's application. */
	app = window->app;

	/* The system's manager, with keys on USB, and a free place. */
	error = key_client_open(app);
	if (error != 0)
		return error;

	/* Refuses when the system has no USB key support. */
	keys = app->security_keys;
	if ((keys->capabilities & KL_SECURITY_KEY_WIRE_CAPABILITY_USB) == 0U)
		return ENOTSUP;

	/* Refuses more operations than the limit. */
	if (keys->count >= KL_SECURITY_KEY_OPERATIONS_MAX)
		return EBUSY;

	/* All the memory first: the record, and the names cut to the wire's limit. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Fills the record. */
	made->app = app;
	made->operation = taken.operation;
	made->notify = taken.notify;
	made->context = taken.context;
	rp_name = NULL;
	user_name = NULL;
	user_display_name = NULL;
	error = 0;
	if (taken.rp_name != NULL) {
		rp_name = key_client_cut(taken.rp_name);
		if (rp_name == NULL)
			error = ENOMEM;
	}

	/* A registration also carries the account. */
	if (error == 0 && taken.operation == KL_SECURITY_KEY_CREATE) {
		/* A missing name goes as the empty string, a missing display name as the name. */
		given_name = taken.user_name;
		if (given_name == NULL)
			given_name = "";

		/* The display name falls back on the name. */
		display_name = taken.user_display_name;
		if (display_name == NULL)
			display_name = given_name;

		/* Both cut to the wire's limit. */
		user_name = key_client_cut(given_name);
		user_display_name = key_client_cut(display_name);
		if (user_name == NULL || user_display_name == NULL)
			error = ENOMEM;
	}

	/* The request object, described and started. */
	if (error == 0)
		error = key_client_send(made, &taken, window->surface, rp_name, user_name, user_display_name);

	/* Frees the cut names. */
	free(rp_name);
	free(user_name);
	free(user_display_name);
	if (error != 0) {
		key_client_free(made);
		return error;
	}

	/* The operation is the application's from now; what waits is sent. */
	made->next = keys->operations;
	keys->operations = made;
	keys->count++;
	(void)wl_display_flush(app->display);
	*operation = made;

	/* Succeeded: the operation runs. */
	return 0;
}

/* Tells whether an operation ended. */
int
kl_security_key_finished(
	struct kl_security_key *operation,
	unsigned *error)
{
	/* One that runs has not. */
	if (operation == NULL || !operation->ended)
		return 0;

	/* Succeeded: it ended, with its error. */
	if (error != NULL)
		*error = operation->error;

	/* Takes the answer. */
	return 1;
}

/* Gives an operation's answer. */
const struct kl_security_key_result *
kl_security_key_result(
	const struct kl_security_key *operation)
{
	/* Only an operation that succeeded has one. */
	if (operation == NULL || !operation->ended || operation->error != KL_SECURITY_KEY_OK)
		return NULL;

	/* Succeeded: the answer. */
	return &operation->result;
}

/* Asks an operation to end. */
void
kl_security_key_cancel(
	struct kl_security_key *operation)
{
	if (operation == NULL || operation->ended)
		return;

	/* The object's destroy cancels; no event follows it. */
	key_client_end(operation, KL_SECURITY_KEY_ERROR_NOT_ALLOWED);
	if (operation->app != NULL)
		(void)wl_display_flush(operation->app->display);
}

/* Ends an operation and frees it; no notify follows. */
void
kl_security_key_destroy(
	struct kl_security_key *operation)
{
	struct keiui_security_keys *keys;
	struct kl_security_key **link;

	/* Nothing to close. */
	if (operation == NULL)
		return;

	/* The request object, when it is still there. */
	operation->notify = NULL;
	if (operation->proxy != NULL) {
		key_client_destroy_proxy(operation);
		if (operation->app != NULL)
			(void)wl_display_flush(operation->app->display);
	}

	/* Out of the application's list, unless the application closed. */
	if (operation->app != NULL) {
		keys = operation->app->security_keys;
		for (link = &keys->operations; *link != NULL; link = &(*link)->next) {
			if (*link == operation) {
				*link = operation->next;
				keys->count--;
				break;
			}
		}
	}

	/* The record and its copies. */
	key_client_free(operation);
}

/*
 * Lets the application's use of the security keys go as it closes: the
 * request objects and the manager; the operations stay the application's to
 * destroy.
 */
void
keiui_security_keys_close(
	struct kl_app *app)
{
	struct keiui_security_keys *keys;
	struct kl_security_key *operation;

	/* Nothing to close without a manager. */
	keys = app->security_keys;
	if (keys == NULL)
		return;

	/* Each operation left, apart from the connection from now. */
	for (operation = keys->operations; operation != NULL; operation = operation->next) {
		if (operation->proxy != NULL)
			key_client_destroy_proxy(operation);

		/* Forgets the application's operations. */
		operation->app = NULL;
	}

	/* The manager and the record. */
	if (keys->manager != NULL) {
		(void)wl_proxy_marshal_flags(keys->manager, KL_SECURITY_KEY_WIRE_MANAGER_DESTROY, NULL,
		    KL_SECURITY_KEY_MANAGER_VERSION, WL_MARSHAL_FLAG_DESTROY);
	}

	/* Releases the record. */
	free(keys);
	app->security_keys = NULL;
}

/*
 * Binds the compositor's manager and learns what it serves, once for an
 * application; a compositor without one is remembered.  The roundtrip waits
 * on a queue of the manager's own, so that no event of the application is
 * dispatched meanwhile.  Returns 0 or ENOMEM.
 */
static int
key_client_open(
	struct kl_app *app)
{
	struct keiui_security_keys *keys;
	struct wl_registry *registry;
	struct wl_registry *wrapper;
	struct wl_event_queue *queue;
	uint32_t name;
	uint32_t version;
	int status;

	/* Once. */
	if (app->security_keys != NULL)
		return 0;

	/* Makes the application's record of the keys. */
	keys = calloc(1U, sizeof(*keys));
	if (keys == NULL)
		return ENOMEM;

	/* Keeps the record. */
	app->security_keys = keys;

	/* The compositor's manager, if it has one. */
	registry = keiui_app_global(app->display, KL_SECURITY_KEY_MANAGER_NAME, &name, &version);
	if (registry == NULL || name == 0U)
		return 0;

	/* A queue of the manager's own, and the registry as seen from it, so that what is bound lives there. */
	queue = wl_display_create_queue(app->display);
	wrapper = NULL;
	if (queue != NULL)
		wrapper = wl_proxy_create_wrapper(registry);

	/* Without them nothing is kept: the next call tries again. */
	if (wrapper == NULL) {
		if (queue != NULL)
			wl_event_queue_destroy(queue);

		/* Forgets the state, which holds nothing yet. */
		free(keys);
		app->security_keys = NULL;
		return ENOMEM;
	}

	/* A compositor without the manager serves no keys. */
	wl_proxy_set_queue((struct wl_proxy *)wrapper, queue);
	keys->manager = wl_registry_bind(wrapper, name, &kl_security_key_manager_v1_interface, KL_SECURITY_KEY_MANAGER_VERSION);
	wl_proxy_wrapper_destroy(wrapper);
	if (keys->manager == NULL) {
		wl_event_queue_destroy(queue);
		return 0;
	}

	/* What it serves. */
	status = wl_proxy_add_listener(keys->manager, (void (**)(void))&key_manager_events, keys);
	if (status != 0) {
		(void)wl_proxy_marshal_flags(keys->manager, KL_SECURITY_KEY_WIRE_MANAGER_DESTROY, NULL,
		    KL_SECURITY_KEY_MANAGER_VERSION, WL_MARSHAL_FLAG_DESTROY);
		keys->manager = NULL;
		wl_event_queue_destroy(queue);
		return 0;
	}

	/* Waits for the capabilities, then moves the manager to the application's default queue. */
	(void)wl_display_roundtrip_queue(app->display, queue);
	wl_proxy_set_queue(keys->manager, NULL);
	wl_event_queue_destroy(queue);

	/* Succeeded: asked. */
	return 0;
}

/* Makes the request object, describes the request and starts it.  Returns 0 or ENOMEM. */
static int
key_client_send(
	struct kl_security_key *operation,
	const struct kl_security_key_request *request,
	struct wl_surface *surface,
	const char *rp_name,
	const char *user_name,
	const char *display_name)
{
	const struct keiui_security_keys *keys;
	struct wl_proxy *proxy;
	struct wl_array array;
	size_t index;
	int status;

	/* The request object for the window and the operation. */
	keys = operation->app->security_keys;
	proxy = wl_proxy_marshal_flags(keys->manager, KL_SECURITY_KEY_WIRE_MANAGER_CREATE_REQUEST,
	    &kl_security_key_request_v1_interface, KL_SECURITY_KEY_MANAGER_VERSION, 0U, NULL, surface, request->operation);
	if (proxy == NULL)
		return ENOMEM;

	/* Listens for the answers. */
	operation->proxy = proxy;
	status = wl_proxy_add_listener(proxy, (void (**)(void))&key_request_events, operation);
	if (status != 0) {
		key_client_destroy_proxy(operation);
		return ENOMEM;
	}

	/* The relying party, the client data and the appid; the bytes are copied into the message as it is made. */
	(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_SET_RELYING_PARTY, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U,
	    request->rp_id, rp_name);
	array.size = request->client_data_length;
	array.alloc = request->client_data_length;
	array.data = (void *)(uintptr_t)request->client_data;
	(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_SET_CLIENT_DATA, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U, &array);
	if (request->appid != NULL) {
		(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_SET_APPID, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U,
		    request->appid);
	}

	/* A registration's account and algorithms. */
	if (request->operation == KL_SECURITY_KEY_CREATE) {
		array.size = request->user_id_length;
		array.alloc = request->user_id_length;
		array.data = (void *)(uintptr_t)request->user_id;
		(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_SET_USER, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U,
		    &array, user_name, display_name);
		for (index = 0U; index < request->algorithm_count; index++) {
			(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_ADD_ALGORITHM, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U,
			    request->algorithms[index]);
		}
	}

	/* The options, the time and the credentials named. */
	(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_SET_OPTIONS, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U,
	    request->user_verification, request->resident_key, request->attachment, request->attestation);
	(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_SET_TIMEOUT, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U,
	    request->timeout_ms);
	for (index = 0U; index < request->credential_count; index++) {
		array.size = request->credentials[index].id_length;
		array.alloc = request->credentials[index].id_length;
		array.data = (void *)(uintptr_t)request->credentials[index].id;
		(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_ADD_CREDENTIAL, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U,
		    &array, (uint32_t)request->credentials[index].transports);
	}

	/* The start. */
	(void)wl_proxy_marshal_flags(proxy, KL_SECURITY_KEY_WIRE_START, NULL, KL_SECURITY_KEY_MANAGER_VERSION, 0U);

	/* Succeeded: the compositor has the request. */
	return 0;
}

/* Ends an operation once: its request object goes, and the application is woken. */
static void
key_client_end(
	struct kl_security_key *operation,
	unsigned error)
{
	if (operation->ended)
		return;

	/* Remembers how the operation ended. */
	operation->ended = 1;
	operation->error = error;
	if (operation->proxy != NULL)
		key_client_destroy_proxy(operation);

	/* The application is told last: it may destroy the operation at once, so the record is not touched after. */
	if (operation->notify != NULL)
		operation->notify(operation->context);
}

/* Destroys the request object. */
static void
key_client_destroy_proxy(
	struct kl_security_key *operation)
{
	(void)wl_proxy_marshal_flags(operation->proxy, KL_SECURITY_KEY_WIRE_DESTROY, NULL, KL_SECURITY_KEY_MANAGER_VERSION,
	    WL_MARSHAL_FLAG_DESTROY);
	operation->proxy = NULL;
}

/* Keeps a copy of a part of the answer, in place of one that came before; without memory the answer is not whole. */
static void
key_client_keep(
	struct kl_security_key *operation,
	struct keiui_key_bytes *kept,
	const void *bytes,
	size_t size)
{
	free(kept->data);
	kept->data = NULL;
	kept->size = 0U;
	if (size == 0U)
		return;

	/* A copy that cannot be made fails the operation. */
	kept->data = malloc(size);
	if (kept->data == NULL) {
		operation->no_memory = 1;
		return;
	}

	/* Copies the bytes. */
	memcpy(kept->data, bytes, size);
	kept->size = size;
}

/* Frees an operation's record and its copies. */
static void
key_client_free(
	struct kl_security_key *operation)
{
	free(operation->credential_id.data);
	free(operation->authenticator_data.data);
	free(operation->signature.data);
	free(operation->user_handle.data);
	free(operation->statement.data);
	free(operation->object.data);
	free(operation->format);
	free(operation);
}

/* Copies a name, cut to the wire's limit at a character; NULL without memory. */
static char *
key_client_cut(
	const char *name)
{
	size_t length;
	char *copy;

	/* A name cut at a character boundary. */
	length = keiui_key_name_length(name);
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;

	/* Ends the copy with a zero. */
	memcpy(copy, name, length);
	copy[length] = '\0';
	return copy;
}

/* The manager says what it serves. */
static void
key_capabilities(
	void *data,
	struct wl_proxy *proxy,
	uint32_t capabilities)
{
	struct keiui_security_keys *keys;

	UNUSED_PARAMETER(proxy);
	keys = data;
	keys->capabilities = capabilities;
}

/* The compositor's dialog shows: the program shows nothing itself. */
static void
key_asking(
	void *data,
	struct wl_proxy *proxy)
{
	UNUSED_PARAMETER(data);
	UNUSED_PARAMETER(proxy);
}

/* The credential the key used or made, and what the key said of it. */
static void
key_credential(
	void *data,
	struct wl_proxy *proxy,
	struct wl_array *id,
	uint32_t transports,
	uint32_t attachment,
	int32_t resident_key,
	uint32_t appid_used)
{
	struct kl_security_key *operation;

	UNUSED_PARAMETER(proxy);
	operation = data;
	if (operation->ended)
		return;

	/* Keeps the other facts of the credential. */
	key_client_keep(operation, &operation->credential_id, id->data, id->size);
	operation->result.transports = transports;
	operation->result.attachment = attachment;
	operation->result.resident_key = resident_key;
	operation->result.appid_used = appid_used != 0U;
}

/* The authenticator data. */
static void
key_authenticator_data(
	void *data,
	struct wl_proxy *proxy,
	struct wl_array *bytes)
{
	struct kl_security_key *operation;

	UNUSED_PARAMETER(proxy);
	operation = data;
	if (operation->ended)
		return;

	/* Keeps the authenticator data. */
	key_client_keep(operation, &operation->authenticator_data, bytes->data, bytes->size);
}

/* A sign-in's signature and the user handle. */
static void
key_assertion(
	void *data,
	struct wl_proxy *proxy,
	struct wl_array *signature,
	struct wl_array *user_handle)
{
	struct kl_security_key *operation;

	UNUSED_PARAMETER(proxy);
	operation = data;
	if (operation->ended)
		return;

	/* Keeps the signature and the user handle. */
	key_client_keep(operation, &operation->signature, signature->data, signature->size);
	key_client_keep(operation, &operation->user_handle, user_handle->data, user_handle->size);
}

/* A registration's attestation format and statement. */
static void
key_attestation(
	void *data,
	struct wl_proxy *proxy,
	const char *format,
	struct wl_array *statement)
{
	struct kl_security_key *operation;

	UNUSED_PARAMETER(proxy);
	operation = data;
	if (operation->ended)
		return;

	/* Keeps the attestation format. */
	free(operation->format);
	operation->format = NULL;
	if (format != NULL) {
		operation->format = strdup(format);
		if (operation->format == NULL)
			operation->no_memory = 1;
	}

	/* Keeps the statement. */
	key_client_keep(operation, &operation->statement, statement->data, statement->size);
}

/* The answer is whole: it is checked, the attestation object made, and the operation ends. */
static void
key_done(
	void *data,
	struct wl_proxy *proxy)
{
	struct kl_security_key *operation;
	struct kl_security_key_result *result;
	int whole;
	int error;

	UNUSED_PARAMETER(proxy);
	operation = data;
	if (operation->ended)
		return;

	/* Every part a page needs must have come. */
	whole = !operation->no_memory &&
	    operation->credential_id.size != 0U &&
	    operation->authenticator_data.size >= KEY_AUTHENTICATOR_DATA_MIN;
	if (operation->operation == KL_SECURITY_KEY_GET && operation->signature.size == 0U)
		whole = 0;

	/* A registration needs its format. */
	if (operation->operation == KL_SECURITY_KEY_CREATE && operation->format == NULL)
		whole = 0;

	/* A registration makes its attestation object. */
	if (whole && operation->operation == KL_SECURITY_KEY_CREATE) {
		error = keiui_key_attestation_object(operation->format, &operation->statement, &operation->authenticator_data,
		    &operation->object);
		if (error != 0)
			whole = 0;
	}

	/* An answer with a part missing is a failure. */
	if (!whole) {
		key_client_end(operation, KL_SECURITY_KEY_ERROR_FAILED);
		return;
	}

	/* The answer as the application reads it. */
	result = &operation->result;
	result->credential_id = operation->credential_id.data;
	result->credential_id_length = operation->credential_id.size;
	result->authenticator_data = operation->authenticator_data.data;
	result->authenticator_data_length = operation->authenticator_data.size;
	result->signature = operation->signature.data;
	result->signature_length = operation->signature.size;
	result->user_handle = operation->user_handle.data;
	result->user_handle_length = operation->user_handle.size;
	result->attestation_format = operation->format;
	result->attestation_statement = operation->statement.data;
	result->attestation_statement_length = operation->statement.size;
	result->attestation_object = operation->object.data;
	result->attestation_object_length = operation->object.size;
	key_client_end(operation, KL_SECURITY_KEY_OK);
}

/* The compositor ended the request without an answer. */
static void
key_failed(
	void *data,
	struct wl_proxy *proxy,
	uint32_t reason)
{
	struct kl_security_key *operation;

	UNUSED_PARAMETER(proxy);
	operation = data;
	if (reason < KL_SECURITY_KEY_ERROR_NOT_ALLOWED || reason > KL_SECURITY_KEY_ERROR_FAILED)
		reason = KL_SECURITY_KEY_ERROR_FAILED;

	/* Ends the operation with the reason. */
	key_client_end(operation, reason);
}
