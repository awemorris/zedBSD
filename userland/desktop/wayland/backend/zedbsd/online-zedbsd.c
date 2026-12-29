/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Online synchronization status on zedBSD: wraps ol_watch for the cloud
 * sync daemon's control socket, summarizes account phases and counts for
 * the compositor without carrying addresses or identifiers, forwards
 * PAUSE/RESUME requests, and wakes the compositor's event loop through its
 * wake pipe.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/wayland/backend/backend-private.h"

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/*
 * The compositor's threads lent to the backend (backend.c).
 *
 * Weak because a host test of online status links this file without
 * backend.c: kl_backend_threads is then NULL and notifications write no
 * wake pipe.
 */
extern void kl_backend_threads(struct kl_backend_threads *threads) __attribute__((weak));

/*
 * Watcher state holding the ol_watch handle, the compositor wake descriptor,
 * the summarized cloud status snapshot, and the latest pause/resume reply.
 *
 * Only the event loop thread calls the public functions, while online_notify
 * writes to wake_fd from ol_watch's background thread.
 */
struct kl_backend_online_status_watch {
	struct ol_watch *watch;
	int wake_fd;
	struct kl_backend_online_status cloud;
	int pause_error;
	unsigned pause_answered;
};

static void online_notify(void *context);
static void online_summarize(const struct ol_status *raw, struct kl_backend_online_status *out);
static int online_parse_error(const char *json, size_t length);

/*
 * Opens the cloud sync status watcher on its own background thread.
 *
 * Returns the watcher handle, or NULL on allocation or thread failure.
 */
struct kl_backend_online_status_watch *
kl_backend_online_status_open(
	void)
{
	static const char *const kinds[1] = { "cloud" };
	struct kl_backend_online_status_watch *state;
	struct kl_backend_threads threads;
	int error;

	/* Allocates the watcher record. */
	state = calloc(1U, sizeof(*state));
	if (state == NULL)
		return NULL;
	state->wake_fd = -1;

	/* Takes the compositor's wake pipe when a backend is open. */
	memset(&threads, 0, sizeof(threads));
	threads.wake_descriptor = -1;
	if (kl_backend_threads != NULL)
		kl_backend_threads(&threads);
	state->wake_fd = threads.wake_descriptor;

	/* Starts watching the cloud daemon control socket. */
	error = ol_watch_open(kinds, 1U, "wayland", online_notify, state, &state->watch);
	if (error != 0) {
		free(state);
		return NULL;
	}

	/* Succeeded: watcher is running. */
	return state;
}

/*
 * Stops watching the cloud sync daemon and frees the watcher record.
 */
void
kl_backend_online_status_close(
	struct kl_backend_online_status_watch *watch)
{
	/* Ignores a NULL watcher safely. */
	if (watch == NULL)
		return;

	/* Joins ol_watch's thread before freeing state. */
	ol_watch_close(watch->watch);
	free(watch);
}

/*
 * Collects arrived status snapshots and pause/resume answers without
 * blocking.
 *
 * Returns 0 on success or EINVAL if arguments are NULL.
 */
int
kl_backend_online_status_update(
	struct kl_backend_online_status_watch *watch,
	unsigned *changed)
{
	struct ol_status raw;
	unsigned flags;
	size_t kind;
	uint32_t request;
	char *json;
	int got;

	/* Validates arguments before reading watcher state. */
	if (watch == NULL || changed == NULL)
		return EINVAL;
	flags = 0U;

	/* Takes any updated cloud daemon snapshot and summarizes it. */
	got = ol_watch_get(watch->watch, 0U, &raw);
	if (got != 0) {
		online_summarize(&raw, &watch->cloud);
		flags |= KL_BACKEND_ONLINE_CHANGED_STATUS;
	}

	/* Drains completed PAUSE/RESUME replies and retains the latest result. */
	for (;;) {
		json = NULL;
		got = ol_watch_answer(watch->watch, &kind, &request, &json);
		if (got == 0)
			break;
		watch->pause_error = online_parse_error(json, json != NULL ? strlen(json) : 0U);
		watch->pause_answered = 1U;
		free(json);
		flags |= KL_BACKEND_ONLINE_CHANGED_PAUSE;
	}

	*changed = flags;

	/* Succeeded: *changed reflects arrived updates. */
	return 0;
}

/*
 * Copies the last summarized status for kind into status.
 *
 * Returns 0 on success or EINVAL for invalid arguments.
 */
int
kl_backend_online_status_get(
	const struct kl_backend_online_status_watch *watch,
	unsigned kind,
	struct kl_backend_online_status *status)
{
	/* Validates arguments and supported kind. */
	if (watch == NULL || status == NULL || kind != KL_BACKEND_ONLINE_CLOUD)
		return EINVAL;

	*status = watch->cloud;

	/* Succeeded: status holds the latest summary. */
	return 0;
}

/*
 * Sends PAUSE (paused != 0) or RESUME (paused == 0) to all accounts of the
 * watched kind.
 *
 * Returns 0 on success or an errno value.
 */
int
kl_backend_online_status_pause(
	struct kl_backend_online_status_watch *watch,
	unsigned paused)
{
	unsigned op;
	uint32_t request;
	int error;

	/* Validates watcher handle. */
	if (watch == NULL)
		return EINVAL;

	/* Selects the protocol opcode and queues the request asynchronously. */
	op = OL_OP_RESUME;
	if (paused != 0U)
		op = OL_OP_PAUSE;
	error = ol_watch_send(watch->watch, 0U, op, "{}", &request);
	if (error != 0)
		return error;

	/* Succeeded: request queued for the daemon. */
	return 0;
}

/*
 * Pops the latest PAUSE/RESUME reply errno when one has arrived.
 *
 * Returns 1 with *error populated, or 0 when no reply is waiting.
 */
int
kl_backend_online_status_take_pause(
	struct kl_backend_online_status_watch *watch,
	int *error)
{
	/* Checks arguments and whether an answer has arrived. */
	if (watch == NULL || error == NULL)
		return 0;
	if (watch->pause_answered == 0U)
		return 0;

	*error = watch->pause_error;
	watch->pause_answered = 0U;

	/* Succeeded: reply consumed. */
	return 1;
}

/* Wakes the compositor event loop pipe when ol_watch receives updates. */
static void
online_notify(
	void *context)
{
	static const unsigned char byte = 1U;
	struct kl_backend_online_status_watch *state;

	state = context;
	if (state == NULL || state->wake_fd < 0)
		return;

	/* A full pipe already wakes the event loop, so failed writes need nothing more. */
	(void)write(state->wake_fd, &byte, 1U);
}

/* Summarizes an ol_status snapshot into compositor counts without identifiers. */
static void
online_summarize(
	const struct ol_status *raw,
	struct kl_backend_online_status *out)
{
	const struct ol_status_account *account;
	unsigned paused_count;
	size_t i;
	uint64_t left;

	memset(out, 0, sizeof(*out));

	/* Records whether the daemon is running and total reported accounts. */
	out->running = raw->running != 0 ? 1U : 0U;
	out->accounts = (unsigned)(raw->count + raw->more);
	paused_count = 0U;

	/* Accumulates per-account phase, item and error counts. */
	for (i = 0U; i < raw->count; i++) {
		account = &raw->accounts[i];
		out->pending += (unsigned)account->pending;
		out->blocked += (unsigned)account->blocked;

		if (account->paused != 0 || strcmp(account->phase, "paused") == 0)
			paused_count++;

		if (strcmp(account->phase, "syncing") == 0) {
			out->busy++;
			if (account->total > 0 && account->done >= 0 && account->total > account->done) {
				left = (uint64_t)(account->total - account->done);
				if (left > UINT_MAX - out->items)
					out->items = UINT_MAX;
				else
					out->items += (unsigned)left;
			}
		} else if (strcmp(account->phase, "sign_in") == 0) {
			out->sign_in++;
			out->attention++;
		} else if (strcmp(account->phase, "full") == 0) {
			out->full++;
			out->attention++;
		} else if (strcmp(account->phase, "denied") == 0 || strcmp(account->phase, "broken") == 0) {
			out->attention++;
		} else if (strcmp(account->phase, "offline") == 0) {
			out->offline++;
		}
	}

	/* Kind is paused only when at least one account is reported and all are paused. */
	if (raw->count > 0U && paused_count == raw->count)
		out->paused = 1U;
}

/* Extracts the integer error field from a control reply JSON payload. */
static int
online_parse_error(
	const char *json,
	size_t length)
{
	struct mj_value *root;
	int64_t val;
	int error;

	/* Missing payload indicates a failed reply. */
	if (json == NULL)
		return EIO;

	/* Parses the JSON object and reads its error field. */
	root = NULL;
	error = ol_json_parse(json, length, &root);
	if (error != 0)
		return EIO;
	if (ol_json_integer(root, "error", &val) != 0) {
		mj_free(root);
		return EIO;
	}
	mj_free(root);

	/* Clamps out-of-range values to EIO. */
	if (val < 0 || val > INT_MAX)
		return EIO;

	/* Succeeded: decoded error number. */
	return (int)val;
}
