/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's requests for a security key (WebAuthn): the engine's
 * authenticate callback starts an operation of libkeiland's
 * kl_security_key_* for each request, and the operation's events and end
 * are taken in the main loop, where the answer goes back to the view
 * (browser_view_authenticator_answer is called on the thread that runs the
 * view).
 *
 * The prompts are only logged for now: a key to plug in, a key to touch,
 * a PIN the key wants (which is refused: the page gets NotAllowedError).
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void shell_keys_wake(void *context);
static void shell_keys_event(struct shell_keys *keys, struct shell_key_request *request, const struct kl_security_key_event *event);
static void shell_keys_answer(struct shell_key_request *request, unsigned error);
static void shell_keys_release(struct shell_key_request *request);
static struct shell_key_request *shell_keys_find(struct shell_keys *keys, struct browser_view *view, uint64_t id);
static void shell_keys_refuse(struct browser_view *view, uint64_t id, enum browser_authenticator_status status);

/*
 * Tells which application the operations' wakes are posted to.
 */
void
shell_keys_open(
	struct shell_keys *keys,
	struct kl_app *app)
{
	/* The application, once the window is up. */
	keys->app = app;
}

/*
 * Starts the operation a page asked for, or ends one the page gave up.
 */
void
shell_keys_start(
	struct shell_keys *keys,
	struct browser_view *view,
	const struct browser_authenticator_request *request)
{
	struct kl_security_key_credential *credentials;
	struct kl_security_key_request start;
	struct shell_key_request *slot;
	size_t index;
	int error;

	/* The page ended a request: its operation stops, and the page wants no answer. */
	if (request->operation == BROWSER_AUTHENTICATOR_CANCEL) {
		slot = shell_keys_find(keys, view, request->id);
		if (slot != NULL)
			shell_keys_release(slot);
		return;
	}

	/* A free place for the operation. */
	slot = NULL;
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		if (!keys->requests[index].used) {
			slot = &keys->requests[index];
			break;
		}
	}
	if (slot == NULL || keys->app == NULL) {
		fprintf(stderr, "browser: security key: too many requests\n");
		shell_keys_refuse(view, request->id, BROWSER_AUTHENTICATOR_NOT_ALLOWED);
		return;
	}

	/* The request as libkeiland takes it. */
	memset(&start, 0, sizeof(start));
	start.operation = KL_SECURITY_KEY_GET;
	if (request->operation == BROWSER_AUTHENTICATOR_CREATE)
		start.operation = KL_SECURITY_KEY_CREATE;
	start.rp_id = request->rp_id;
	start.appid = request->appid;
	memcpy(start.client_data_hash, request->client_data_hash, sizeof(start.client_data_hash));
	start.user_verification = (unsigned)request->user_verification;
	start.resident_key = (unsigned)request->resident_key;
	start.user_verification_option = request->user_verification_option;
	start.resident_key_option = request->resident_key_option;
	start.attachment = (unsigned)request->attachment;
	start.algorithms = request->algorithms;
	start.algorithm_count = request->algorithm_count;
	start.user_id = request->user_id;
	start.user_id_length = request->user_id_length;
	start.user_name = request->user_name;
	start.user_display_name = request->user_display_name;
	start.timeout_ms = request->timeout_ms;
	start.notify = shell_keys_wake;
	start.context = keys;

	/* The credentials the page names. */
	credentials = NULL;
	if (request->credential_count != 0U) {
		credentials = calloc(request->credential_count, sizeof(*credentials));
		if (credentials == NULL) {
			shell_keys_refuse(view, request->id, BROWSER_AUTHENTICATOR_UNKNOWN);
			return;
		}
		for (index = 0U;
		     index < request->credential_count;
		     index++) {
			credentials[index].id = request->credentials[index].id;
			credentials[index].id_length = request->credentials[index].id_length;
			credentials[index].transports = request->credentials[index].transports;
		}
		start.credentials = credentials;
		start.credential_count = request->credential_count;
	}

	/* The operation, which copies the request. */
	memset(slot, 0, sizeof(*slot));
	error = kl_security_key_start(&start, &slot->operation);
	free(credentials);
	if (error != 0) {
		fprintf(stderr, "browser: security key: cannot start: %d\n", error);
		shell_keys_refuse(view, request->id, BROWSER_AUTHENTICATOR_NOT_ALLOWED);
		return;
	}
	slot->used = 1;
	slot->id = request->id;
	slot->view = view;
	fprintf(stderr, "browser: security key: %s for %s\n", request->operation == BROWSER_AUTHENTICATOR_CREATE ? "register" : "sign in", request->rp_id);
}

/*
 * Takes what the operations have to tell and answers the views whose operation ended.
 */
void
shell_keys_round(
	struct shell_keys *keys)
{
	struct kl_security_key_event event;
	struct shell_key_request *request;
	size_t index;
	int taken;

	/* Each operation that runs. */
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		request = &keys->requests[index];

		/* Its events, until it has none or it ended (the place is free then). */
		while (request->used) {
			taken = kl_security_key_take(request->operation, &event);
			if (!taken)
				break;
			shell_keys_event(keys, request, &event);
		}
	}
}

/*
 * Stops every operation that is left, with no answer: the window is closing.
 */
void
shell_keys_close(
	struct shell_keys *keys)
{
	size_t index;

	/* Each operation that runs. */
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		if (keys->requests[index].used)
			shell_keys_release(&keys->requests[index]);
	}
	keys->app = NULL;
}

/*
 * Tells how an operation's end is told to the page: the status of the
 * answer (the DOMException the page gets) for an error of libkeiland's.
 */
enum browser_authenticator_status
shell_keys_status(
	unsigned error)
{
	/* What the end says. */
	switch (error) {
	case KL_SECURITY_KEY_OK:
		return BROWSER_AUTHENTICATOR_OK;

	case KL_SECURITY_KEY_ERROR_EXCLUDED:
		/* A credential of the excluded list is on a key. */
		return BROWSER_AUTHENTICATOR_INVALID_STATE;

	case KL_SECURITY_KEY_ERROR_ALGORITHM:
	case KL_SECURITY_KEY_ERROR_NO_VERIFICATION:
		/* No key does what was asked. */
		return BROWSER_AUTHENTICATOR_NOT_SUPPORTED;

	case KL_SECURITY_KEY_ERROR_RESIDENT_KEY:
		/* A requirement no key meets. */
		return BROWSER_AUTHENTICATOR_CONSTRAINT;

	case KL_SECURITY_KEY_ERROR_CANCELLED:
	case KL_SECURITY_KEY_ERROR_TIMEOUT:
	case KL_SECURITY_KEY_ERROR_DENIED:
	case KL_SECURITY_KEY_ERROR_NO_AUTHENTICATOR:
	case KL_SECURITY_KEY_ERROR_PIN_BLOCKED:
	case KL_SECURITY_KEY_ERROR_IO:
		/* The user declined or the time ran out, or no key could be used. */
		return BROWSER_AUTHENTICATOR_NOT_ALLOWED;

	default:
		/* Anything else. */
		return BROWSER_AUTHENTICATOR_UNKNOWN;
	}
}

/* The operation's wake, on a thread of the library: has the main loop take its events. */
static void
shell_keys_wake(
	void *context)
{
	struct shell_keys *keys;

	/* The post only wakes the loop; the events are taken there. */
	keys = context;
	if (keys->app != NULL)
		(void)kl_app_post(keys->app, SHELL_POST_KEY, NULL);
}

/* Handles one event of an operation: the prompts are logged, a PIN is refused, an end is answered. */
static void
shell_keys_event(
	struct shell_keys *keys,
	struct shell_key_request *request,
	const struct kl_security_key_event *event)
{
	UNUSED_PARAMETER(keys);

	/* What the event says. */
	switch (event->kind) {
	case KL_SECURITY_KEY_EVENT_NEED_KEY:
		fprintf(stderr, "browser: security key: plug in a security key\n");
		break;

	case KL_SECURITY_KEY_EVENT_KEY_INSERTED:
		fprintf(stderr, "browser: security key: a key was plugged in (%u now)\n", event->keys);
		break;

	case KL_SECURITY_KEY_EVENT_KEY_REMOVED:
		fprintf(stderr, "browser: security key: a key was unplugged (%u now)\n", event->keys);
		break;

	case KL_SECURITY_KEY_EVENT_TOUCH:
		fprintf(stderr, "browser: security key: touch the key\n");
		break;

	case KL_SECURITY_KEY_EVENT_PIN:
		/* There is no place to type the PIN yet: the request is refused. */
		fprintf(stderr, "browser: security key: the key needs its PIN (%u tries left%s); not supported yet, the request is refused\n", event->pin_retries, event->pin_wrong ? ", the last was wrong" : "");
		(void)kl_security_key_pin(request->operation, NULL);
		break;

	case KL_SECURITY_KEY_EVENT_NO_CREDENTIAL:
		/* The key is not registered for the site: the page is told it is not allowed. */
		fprintf(stderr, "browser: security key: the key holds no credential for the site\n");
		kl_security_key_cancel(request->operation);
		break;

	case KL_SECURITY_KEY_EVENT_DONE:
		if (event->error != 0U)
			fprintf(stderr, "browser: security key: failed (%u)\n", event->error);
		else
			fprintf(stderr, "browser: security key: done\n");
		shell_keys_answer(request, event->error);
		break;

	default:
		break;
	}
}

/* Answers the view with the end of an operation, and lets the operation go. */
static void
shell_keys_answer(
	struct shell_key_request *request,
	unsigned error)
{
	struct browser_authenticator_result answer;
	const struct kl_security_key_result *result;
	enum browser_authenticator_status status;

	/* The status the page gets. */
	memset(&answer, 0, sizeof(answer));
	status = shell_keys_status(error);
	result = NULL;
	if (status == BROWSER_AUTHENTICATOR_OK) {
		result = kl_security_key_result(request->operation);
		if (result == NULL)
			status = BROWSER_AUTHENTICATOR_UNKNOWN;
	}
	answer.status = status;

	/* The answer's data, as the key gave it. */
	if (result != NULL) {
		answer.form = BROWSER_AUTHENTICATOR_FORM_CTAP2;
		if (result->form == KL_SECURITY_KEY_FORM_U2F)
			answer.form = BROWSER_AUTHENTICATOR_FORM_U2F;
		answer.credential_id = result->credential_id;
		answer.credential_id_length = result->credential_id_length;
		answer.authenticator_data = result->authenticator_data;
		answer.authenticator_data_length = result->authenticator_data_length;
		answer.signature = result->signature;
		answer.signature_length = result->signature_length;
		answer.user_handle = result->user_handle;
		answer.user_handle_length = result->user_handle_length;
		answer.attestation_format = result->attestation_format;
		answer.attestation_statement = result->attestation_statement;
		answer.attestation_statement_length = result->attestation_statement_length;
		answer.transports = result->transports;
		answer.attachment = BROWSER_AUTHENTICATOR_ATTACHMENT_CROSS_PLATFORM;
		answer.appid_used = result->appid_used;
		answer.resident_key = result->resident_key;
		answer.u2f_presence = result->u2f_presence;
		answer.u2f_counter = result->u2f_counter;
		answer.u2f_signature = result->u2f_signature;
		answer.u2f_signature_length = result->u2f_signature_length;
		answer.u2f_public_key = result->u2f_public_key;
		answer.u2f_certificate = result->u2f_certificate;
		answer.u2f_certificate_length = result->u2f_certificate_length;
	}

	/* The view takes a copy; a page that no longer waits drops it. */
	(void)browser_view_authenticator_answer(request->view, request->id, &answer);
	shell_keys_release(request);
}

/* Ends an operation and frees its place. */
static void
shell_keys_release(
	struct shell_key_request *request)
{
	/* The operation stops (if it runs) and goes; no wake follows. */
	kl_security_key_destroy(request->operation);
	memset(request, 0, sizeof(*request));
}

/* Finds the operation a view's request number names. */
static struct shell_key_request *
shell_keys_find(
	struct shell_keys *keys,
	struct browser_view *view,
	uint64_t id)
{
	size_t index;

	/* Each place that is used. */
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		if (!keys->requests[index].used)
			continue;
		if (keys->requests[index].view != view || keys->requests[index].id != id)
			continue;
		return &keys->requests[index];
	}

	/* Succeeded: none. */
	return NULL;
}

/* Answers a request that could not be started. */
static void
shell_keys_refuse(
	struct browser_view *view,
	uint64_t id,
	enum browser_authenticator_status status)
{
	struct browser_authenticator_result answer;

	/* Only the status counts. */
	memset(&answer, 0, sizeof(answer));
	answer.status = status;
	(void)browser_view_authenticator_answer(view, id, &answer);
}
