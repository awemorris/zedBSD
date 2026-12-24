/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security keys on Windows (<keiland/keiland_security_key.h>): the
 * system carries an operation out in its own dialog (webauthn.dll), which
 * security-key-call.c calls from a worker thread.
 *
 * The request is checked whole on the application's thread, then handed to
 * a job; the operation ends in kl_app_dispatch, where notify is called, and
 * never inside kl_security_key_start.  After the dialog ended without
 * success the next operation is refused until the user has used a window
 * again, which the window procedure records (keiui_win32_keys_input).
 * Windows does not say whether its dialog showed, so a job that was inside
 * the library counts as having shown it.  An operation of a window that is
 * not in front is refused too, so that no dialog comes up over another
 * program.  These are rules for an honest
 * program's pages, not a protection against a program that calls
 * webauthn.dll itself.
 *
 * Everything here runs on the application's thread.
 */

#include "apps/libkeiland/win32/security-key-win32.h"

#include "userland/desktop/wayland/key-client-data.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The schemes an origin of a request starts with. */
#define KEY_ORIGIN_HTTPS		"https://"
#define KEY_ORIGIN_HTTP			"http://"

/* The longest an application's end waits for the system's dialog to go. */
#define KEY_CLOSE_WAIT_MS		1000U

/* The bit of a key message's lParam that says the key was down already (a repeat). */
#define KEY_REPEAT_BIT			0x40000000L

/* One operation, from its start to its destroy. */
struct kl_security_key {
	struct kl_security_key *next;

	/* The application, NULL once it closed; the window, NULL once it closed. */
	struct kl_app *app;
	struct kl_window *window;

	/* Which operation was asked for. */
	unsigned operation;

	/* The job the worker carries out (NULL: none), and the error of an end decided without one (0: none). */
	struct keiui_win32_key_job *job;
	unsigned waiting_error;

	/* Whether it ended, and how (KL_SECURITY_KEY_OK or _ERROR_*). */
	int ended;
	unsigned error;

	/* Who to tell when it ends. */
	void (*notify)(void *context);
	void *context;

	/* The answer as the application reads it, pointing into the job's copies. */
	struct kl_security_key_result result;
};

/*
 * When the last operation whose dialog may have shown ended without success,
 * on GetTickCount64's clock (0: never).  Only the application's thread reads
 * and writes it.  An operation started while the window's last input is not
 * later is refused.
 */
static uint64_t key_refused_ms;

static int key_begin(struct kl_security_key *operation, const struct kl_security_key_request *request);
static int key_in_front(const struct kl_window *window);
static int key_agrees(const struct kl_security_key_request *request);
static void key_stop(struct kl_security_key *operation);
static void key_end(struct kl_security_key *operation, unsigned error);
static void key_take_answer(struct kl_security_key *operation);

/* Tells what this system serves: the system's own dialog, with its own authenticator and phones. */
unsigned
kl_security_key_capabilities(
	struct kl_app *app)
{
	unsigned version;

	/* An application that asks. */
	if (app == NULL)
		return 0U;

	/* A system without the library gets nothing. */
	version = keiui_win32_key_version();
	if (version == 0U)
		return 0U;

	/* Succeeded: the calls work. */
	return KL_SECURITY_KEY_AVAILABLE | KL_SECURITY_KEY_PLATFORM;
}

/* Starts an operation; an end it decides itself comes, like the system's, at the next dispatch. */
int
kl_security_key_start(
	const struct kl_security_key_request *request,
	struct kl_security_key **operation)
{
	struct kl_security_key_request taken;
	struct kl_security_key *made;
	struct kl_window *window;
	struct kl_app *app;
	unsigned version;
	int agrees;
	int front;
	int error;

	/* The request as far as the application filled it. */
	if (request == NULL || operation == NULL)
		return EINVAL;

	/* Takes the fields the application filled. */
	*operation = NULL;
	error = keiui_key_request_take(request, &taken);
	if (error != 0)
		return error;

	/* Refuses a request that does not make sense. */
	error = keiui_key_request_valid(&taken);
	if (error != 0)
		return error;

	/* A window of an application, whose dispatch brings the end. */
	window = taken.window;
	if (window->app == NULL || window->frame == NULL)
		return EINVAL;
	app = window->app;

	/* The system's library, and a free place. */
	version = keiui_win32_key_version();
	if (version == 0U)
		return ENOTSUP;
	if (app->security_key_count >= KL_SECURITY_KEY_OPERATIONS_MAX)
		return EBUSY;

	/* The record of the operation. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->app = app;
	made->window = window;
	made->operation = taken.operation;
	made->notify = taken.notify;
	made->context = taken.context;

	/* Refused while the user has not used the window since a dialog ended without success. */
	if (key_refused_ms != 0U && window->input_ms <= key_refused_ms)
		made->waiting_error = KL_SECURITY_KEY_ERROR_NOT_ALLOWED;

	/* Refused as well while the window is not in front. */
	front = key_in_front(window);
	if (!front)
		made->waiting_error = KL_SECURITY_KEY_ERROR_NOT_ALLOWED;

	/* A request whose relying party, client data and appid disagree is invalid. */
	agrees = key_agrees(&taken);
	if (!agrees)
		made->waiting_error = KL_SECURITY_KEY_ERROR_INVALID;

	/* The job, unless the end is decided already. */
	if (made->waiting_error == 0U) {
		error = key_begin(made, &taken);
		if (error != 0) {
			free(made);
			return error;
		}
	}

	/* An end decided already comes at the next dispatch, which this wakes. */
	if (made->waiting_error != 0U)
		keiui_wake_ring(&app->post_wake);

	/* The operation is the application's from now. */
	made->next = app->security_keys;
	app->security_keys = made;
	app->security_key_count++;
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

	/* The error, when asked for. */
	if (error != NULL)
		*error = operation->error;

	/* Succeeded: it ended. */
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

	/* Gives the job up and ends the operation now. */
	key_stop(operation);
	key_end(operation, KL_SECURITY_KEY_ERROR_NOT_ALLOWED);
}

/* Ends an operation and frees it; it does not wait and no notify follows. */
void
kl_security_key_destroy(
	struct kl_security_key *operation)
{
	struct kl_security_key **link;
	struct kl_app *app;

	/* Nothing to end. */
	if (operation == NULL)
		return;

	/* One that still runs is given up. */
	operation->notify = NULL;
	if (!operation->ended)
		key_stop(operation);

	/* Out of the application's list, unless the application closed. */
	app = operation->app;
	if (app != NULL) {
		for (link = &app->security_keys; *link != NULL; link = &(*link)->next) {
			if (*link == operation) {
				*link = operation->next;
				app->security_key_count--;
				break;
			}
		}
	}

	/* The job's reference of the operation (its answer goes with the last), and the record. */
	if (operation->job != NULL)
		keiui_win32_key_job_drop(operation->job);
	free(operation);
}

/*
 * Records the time of an input of the user's, which lets a refused
 * application ask again.  The window procedure calls it for every message.
 */
void
keiui_win32_keys_input(
	struct kl_window *window,
	UINT message,
	LPARAM lparam)
{
	LONG age;

	/* The messages of a key or a button pressed, or of a finger or a pen put down. */
	switch (message) {
	case WM_KEYDOWN:
	case WM_SYSKEYDOWN:
		/* A key held down sends itself again, which the user did not press. */
		if ((lparam & KEY_REPEAT_BIT) != 0)
			return;
		break;
	case WM_LBUTTONDOWN:
	case WM_LBUTTONDBLCLK:
	case WM_RBUTTONDOWN:
	case WM_RBUTTONDBLCLK:
	case WM_MBUTTONDOWN:
	case WM_MBUTTONDBLCLK:
	case WM_XBUTTONDOWN:
	case WM_XBUTTONDBLCLK:
	case WM_NCLBUTTONDOWN:
	case WM_NCLBUTTONDBLCLK:
	case WM_NCRBUTTONDOWN:
	case WM_NCRBUTTONDBLCLK:
	case WM_NCMBUTTONDOWN:
	case WM_NCMBUTTONDBLCLK:
	case WM_NCXBUTTONDOWN:
	case WM_NCXBUTTONDBLCLK:
	case WM_POINTERDOWN:
	case WM_NCPOINTERDOWN:
		break;
	default:
		return;
	}

	/*
	 * The time the input happened, not the time it is handled, so that an
	 * input queued before a refusal does not count after it.  The difference
	 * of the two counters of 32 bits survives their wrapping; a message
	 * stamped a moment ahead of now has no age.
	 */
	age = (LONG)(GetTickCount() - (DWORD)GetMessageTime());
	if (age < 0)
		age = 0;
	window->input_ms = GetTickCount64() - (ULONGLONG)age;
}

/* Ends the operations whose end has come: the ones decided at the start and the jobs that are done. */
void
keiui_win32_keys_step(
	struct kl_app *app)
{
	struct kl_security_key *operation;
	struct kl_security_key *next;
	unsigned error;
	int called;
	int done;

	/* Each operation not ended yet; the next is taken first, for notify comes last. */
	for (operation = app->security_keys; operation != NULL; operation = next) {
		next = operation->next;
		if (operation->ended)
			continue;

		/* One whose end was decided without a job. */
		if (operation->waiting_error != 0U) {
			key_end(operation, operation->waiting_error);
			continue;
		}

		/* One whose job still runs. */
		done = keiui_win32_key_job_done(operation->job, &called);
		if (!done)
			continue;

		/* The job's answer, or a refusal that waits for the user's next input. */
		error = operation->job->error;
		if (error == KL_SECURITY_KEY_OK)
			key_take_answer(operation);
		else if (called)
			key_refused_ms = GetTickCount64();

		/* Told last. */
		key_end(operation, error);
	}
}

/* Ends the operations of a window that closes, and lets the window go from all of its operations. */
void
keiui_win32_keys_window_close(
	struct kl_window *window)
{
	struct kl_security_key *operation;
	struct kl_security_key *next;

	/* Each operation of the window. */
	for (operation = window->app->security_keys; operation != NULL; operation = next) {
		next = operation->next;
		if (operation->window != window)
			continue;

		/* The window is gone; a running one ends as cancelled. */
		operation->window = NULL;
		if (!operation->ended) {
			key_stop(operation);
			key_end(operation, KL_SECURITY_KEY_ERROR_NOT_ALLOWED);
		}
	}
}

/*
 * Lets the application's operations go as it closes (they stay the
 * application's to destroy), and waits a moment for the system's dialog to
 * go, so that none is left over the screen when the program ends.
 */
void
keiui_win32_keys_close(
	struct kl_app *app)
{
	struct kl_security_key *operation;
	struct kl_security_key *next;

	/* The list leaves the application. */
	operation = app->security_keys;
	app->security_keys = NULL;
	app->security_key_count = 0U;

	/* Each operation left, apart from the application from now. */
	for (; operation != NULL; operation = next) {
		next = operation->next;
		operation->next = NULL;
		operation->app = NULL;
		if (!operation->ended) {
			key_stop(operation);
			key_end(operation, KL_SECURITY_KEY_ERROR_NOT_ALLOWED);
		}
	}

	/* A moment for the cancels to take effect. */
	keiui_win32_key_wait_idle(KEY_CLOSE_WAIT_MS);
}

/*
 * Makes the job of an operation and starts it.  A job another operation
 * holds makes this one end BUSY.  Returns 0, ENOMEM or EAGAIN.
 */
static int
key_begin(
	struct kl_security_key *operation,
	const struct kl_security_key_request *request)
{
	struct keiui_win32_key_job *job;
	int error;

	/* The job with its copies of the request. */
	error = keiui_win32_key_job_make(request, operation->window->frame, &job);
	if (error != 0)
		return error;

	/* The worker. */
	error = keiui_win32_key_job_run(job, operation->app);
	if (error != 0) {
		keiui_win32_key_job_drop(job);

		/* Another operation is under way. */
		if (error == EBUSY) {
			operation->waiting_error = KL_SECURITY_KEY_ERROR_BUSY;
			return 0;
		}

		/* No thread to be had. */
		return error;
	}

	/* Succeeded: the operation holds the job. */
	operation->job = job;
	return 0;
}

/* Tells whether a window, or a dialog that belongs to it, is the one the user works in. */
static int
key_in_front(
	const struct kl_window *window)
{
	HWND front;

	/* The window in front, by the one that owns it (a window without an owner is its own); none while it changes. */
	front = GetAncestor(GetForegroundWindow(), GA_ROOTOWNER);
	if (front != window->frame)
		return 0;

	/* Succeeded: it is in front. */
	return 1;
}

/*
 * Tells whether the client data, the relying party and the appid agree: the
 * client data is the operation's and has an origin of http or https; the
 * relying party is the origin's host or a domain it is under (the public
 * suffixes are not looked at: the page's request was checked by the
 * engine); an appid comes with a sign-in only and starts with https.  1 when
 * they agree.
 */
static int
key_agrees(
	const struct kl_security_key_request *request)
{
	struct kwl_key_client_data client_data;
	const char *host;
	const char *end;
	size_t host_length;
	size_t party_length;
	unsigned operation;
	int differs;
	int error;

	/* The client data of this operation. */
	operation = KWL_KEY_GET;
	if (request->operation == KL_SECURITY_KEY_CREATE)
		operation = KWL_KEY_CREATE;
	error = kwl_key_client_data_parse(request->client_data, request->client_data_length, operation, &client_data);
	if (error != 0)
		return 0;

	/* The host of an origin of http or https. */
	host = NULL;
	differs = strncmp(client_data.origin, KEY_ORIGIN_HTTPS, sizeof(KEY_ORIGIN_HTTPS) - 1U);
	if (differs == 0) {
		host = client_data.origin + sizeof(KEY_ORIGIN_HTTPS) - 1U;
	} else {
		differs = strncmp(client_data.origin, KEY_ORIGIN_HTTP, sizeof(KEY_ORIGIN_HTTP) - 1U);
		if (differs == 0)
			host = client_data.origin + sizeof(KEY_ORIGIN_HTTP) - 1U;
	}

	/* Refuses another scheme. */
	if (host == NULL)
		return 0;

	/* The host ends at its port, or with the origin. */
	end = strchr(host, ':');
	if (end != NULL)
		host_length = (size_t)(end - host);
	else
		host_length = strlen(host);
	if (host_length == 0U)
		return 0;

	/* The relying party is the host or the end of it after a dot. */
	party_length = strlen(request->rp_id);
	if (party_length > host_length)
		return 0;
	differs = memcmp(host + host_length - party_length, request->rp_id, party_length);
	if (differs != 0)
		return 0;
	if (party_length != host_length && host[host_length - party_length - 1U] != '.')
		return 0;

	/* An appid is a sign-in's, and of https. */
	if (request->appid != NULL) {
		if (operation != KWL_KEY_GET)
			return 0;

		/* Refuses an appid of another scheme. */
		differs = strncmp(request->appid, KEY_ORIGIN_HTTPS, sizeof(KEY_ORIGIN_HTTPS) - 1U);
		if (differs != 0)
			return 0;
	}

	/* Succeeded: they agree. */
	return 1;
}

/* Gives an operation's job up; a dialog that may have shown refuses the next one until the user's input. */
static void
key_stop(
	struct kl_security_key *operation)
{
	int called;

	/* Nothing to give up without a job. */
	if (operation->job == NULL)
		return;

	/* The job; its reference stays with the operation until it is destroyed. */
	keiui_win32_key_job_cancel(operation->job, &called);
	if (called)
		key_refused_ms = GetTickCount64();
}

/* Records an operation's end and tells the application. */
static void
key_end(
	struct kl_security_key *operation,
	unsigned error)
{
	/* Remembers how it ended. */
	operation->ended = 1;
	operation->error = error;

	/* The application is told last, and the record is not touched after. */
	if (operation->notify != NULL)
		operation->notify(operation->context);
}

/* Points an operation's answer at the job's copies, which stay until the operation is destroyed. */
static void
key_take_answer(
	struct kl_security_key *operation)
{
	const struct keiui_win32_key_job *job;
	struct kl_security_key_result *result;

	/* The answer the worker copied. */
	job = operation->job;
	result = &operation->result;

	/* The parts of both operations; those that are not this one's are empty. */
	result->credential_id = job->credential_id.data;
	result->credential_id_length = job->credential_id.size;
	result->authenticator_data = job->authenticator_data.data;
	result->authenticator_data_length = job->authenticator_data.size;
	result->signature = job->signature.data;
	result->signature_length = job->signature.size;
	result->user_handle = job->user_handle.data;
	result->user_handle_length = job->user_handle.size;
	result->attestation_format = job->format;
	result->attestation_statement = job->statement.data;
	result->attestation_statement_length = job->statement.size;
	result->attestation_object = job->object.data;
	result->attestation_object_length = job->object.size;

	/* How the authenticator answered. */
	result->transports = job->transports;
	result->attachment = job->attachment_used;
	result->appid_used = job->appid_used;
	result->resident_key = job->resident;
}
