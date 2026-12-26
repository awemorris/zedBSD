/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's requests for a security key (WebAuthn): the engine's
 * authenticate callback starts an operation of libkeiland's
 * kl_security_key_* for each request, and the operation's end is taken in
 * the main loop, where the answer goes back to the view
 * (browser_view_authenticator_answer is called on the thread that runs the
 * view).
 *
 * The system shows every prompt over the browser's window and takes the key,
 * the touch, the PIN and the account itself: the PIN never comes to this
 * program, which shows nothing and only passes the page's request and the
 * answer.
 */

#include "shell/internal.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void shell_keys_wake(void *context);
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
 * Starts the operation a page asked for, over the window the page is in, or
 * ends one the page gave up.
 */
void
shell_keys_start(
	struct shell_keys *keys,
	struct kl_window *window,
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

	/* A free place for the operation, and a window for the system to ask over. */
	slot = NULL;
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		if (!keys->requests[index].used) {
			slot = &keys->requests[index];
			break;
		}
	}

	/* A request with no place, application or window is refused. */
	if (slot == NULL || keys->app == NULL || window == NULL) {
		shell_keys_refuse(view, request->id, BROWSER_AUTHENTICATOR_NOT_ALLOWED);
		return;
	}

	/* The request as libkeiland takes it; the system reads the client data, hashes it and shows its origin. */
	memset(&start, 0, sizeof(start));
	start.size = sizeof(start);
	start.window = window;
	start.operation = KL_SECURITY_KEY_GET;
	if (request->operation == BROWSER_AUTHENTICATOR_CREATE)
		start.operation = KL_SECURITY_KEY_CREATE;
	start.rp_id = request->rp_id;
	start.rp_name = request->rp_name;
	start.appid = request->appid;
	start.client_data = request->client_data_json;
	start.client_data_length = request->client_data_json_length;
	start.user_verification = (unsigned)request->user_verification;
	start.resident_key = (unsigned)request->resident_key;
	start.attachment = (unsigned)request->attachment;
	start.attestation = (unsigned)request->attestation;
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
		/* Too many at once is the page's refusal; anything else is not said more closely. */
		fprintf(stderr, "browser: security key: cannot start: %d\n", error);
		if (error == EBUSY) {
			shell_keys_refuse(view, request->id, BROWSER_AUTHENTICATOR_NOT_ALLOWED);
		} else {
			shell_keys_refuse(view, request->id, BROWSER_AUTHENTICATOR_UNKNOWN);
		}

		/* Remembers the request until it ends. */
		return;
	}
	slot->used = 1;
	slot->id = request->id;
	slot->view = view;
	fprintf(stderr, "browser: security key: started\n");
}

/*
 * Answers the views whose operation ended.
 */
void
shell_keys_round(
	struct shell_keys *keys)
{
	struct shell_key_request *request;
	unsigned error;
	size_t index;
	int ended;

	/* Each operation that runs. */
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		request = &keys->requests[index];
		if (!request->used)
			continue;

		/* One that ended answers its page and leaves its place. */
		ended = kl_security_key_finished(request->operation, &error);
		if (!ended)
			continue;

		/* Answers the page and frees the place. */
		fprintf(stderr, "browser: security key: ended (%u)\n", error);
		shell_keys_answer(request, error);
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
 * Answers each operation that runs for a view (NULL: every view) as not
 * allowed: its window is about to go, or its page is no longer shown.
 */
void
shell_keys_abort(
	struct shell_keys *keys,
	const struct browser_view *view)
{
	size_t index;

	/* Each operation that runs for it. */
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		if (!keys->requests[index].used)
			continue;

		/* Another view's stays. */
		if (view != NULL && keys->requests[index].view != view)
			continue;

		/* Its page is told it was not allowed. */
		shell_keys_answer(&keys->requests[index], KL_SECURITY_KEY_ERROR_NOT_ALLOWED);
	}
}

/*
 * Stops the operations of one view, with no answer: the view is going away
 * and the window stays.
 */
void
shell_keys_drop(
	struct shell_keys *keys,
	const struct browser_view *view)
{
	size_t index;

	/* Each operation of that view that runs. */
	for (index = 0U;
	     index < SHELL_KEYS_MAX;
	     index++) {
		if (keys->requests[index].used && keys->requests[index].view == view)
			shell_keys_release(&keys->requests[index]);
	}
}

/*
 * Tells how an operation's end is told to the page: the status of the
 * answer (the DOMException the page gets) for an error of libkeiland's.
 *
 * ConstraintError and NotSupportedError, which WebAuthn's table has for a
 * key that cannot do what was asked, are never answered: they would tell a
 * page what a key can do and what state it is in, which the system does not
 * let a page know.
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

	case KL_SECURITY_KEY_ERROR_NOT_ALLOWED:
	case KL_SECURITY_KEY_ERROR_BUSY:
	case KL_SECURITY_KEY_ERROR_INVALID:
		/* Declined, timed out, no key to use, another under way, or a request that does not agree. */
		return BROWSER_AUTHENTICATOR_NOT_ALLOWED;

	default:
		/* The system could not begin it, or anything else. */
		return BROWSER_AUTHENTICATOR_UNKNOWN;
	}
}

/* The operation's wake, which may come on any thread: has the main loop look at its operations. */
static void
shell_keys_wake(
	void *context)
{
	struct shell_keys *keys;

	/* The post only wakes the loop; the end is taken there. */
	keys = context;
	if (keys->app != NULL)
		(void)kl_app_post(keys->app, SHELL_POST_KEY, NULL);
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

	/* The answer's data, in CTAP2's form whatever the key speaks. */
	if (result != NULL) {
		answer.form = BROWSER_AUTHENTICATOR_FORM_CTAP2;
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
		answer.attachment = (enum browser_authenticator_attachment)result->attachment;
		answer.appid_used = result->appid_used;
		answer.resident_key = result->resident_key;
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
