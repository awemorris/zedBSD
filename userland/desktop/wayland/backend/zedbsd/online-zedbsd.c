/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Online synchronization status and cloud file operations on zedBSD: wraps
 * ol_watch for the cloud sync daemon's control socket, parses STATUS, FILES
 * and action replies on ol_watch's background thread into bounded structs
 * (at most 24 file rows), formats error details via ol_detail_lines, and
 * wakes the compositor's event loop through its wake pipe without ever
 * parsing JSON or blocking on the compositor's thread.
 */

#include "userland/desktop/wayland/backend/keiland-backend.h"
#include "userland/desktop/wayland/backend/backend-private.h"

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Cloud daemon protocol opcodes for FILES queries. */
#define ONLINE_OP_FILES		(OL_OP_KIND_BASE + 0U)

/* Bounded capacities for pending requests and completed action replies. */
#define ONLINE_SECTIONS_COUNT	3U
#define ONLINE_ACTION_QUEUE_MAX	16U
#define ONLINE_MOVING_CAP	3U
#define ONLINE_RECENT_CAP	3U
#define ONLINE_ACCOUNTS_MAX	32U

/*
 * The compositor's threads lent to the backend (backend.c).
 *
 * Weak because a host test of online status links this file without
 * backend.c: kl_backend_threads is then NULL and notifications write no
 * wake pipe.
 */
extern void kl_backend_threads(struct kl_backend_threads *threads) __attribute__((weak));

/* One pending FILES section query matched by request number on reply. */
struct online_pending_file {
	unsigned active;
	uint32_t request;
	unsigned section;
};

/* One pending file action matched by request number on reply. */
struct online_pending_action {
	unsigned active;
	uint32_t request;
	unsigned op;
	char account[33];
	char key[65];
};

/* Parsed result of one section's FILES reply kept on the watcher. */
struct online_section_cache {
	unsigned valid;
	unsigned total;
	unsigned count;
	struct kl_backend_online_file items[KL_BACKEND_ONLINE_FILES_MAX];
};

/*
 * Watcher state holding the ol_watch handle, the compositor wake descriptor,
 * thread-published snapshots protected by lock, and event-loop views.
 *
 * online_notify runs on ol_watch's background thread, parses incoming JSON
 * outside watch->lock, and publishes bounded structures under state->lock.
 * Event-loop functions read only the copied view fields updated by
 * kl_backend_online_status_update.
 */
struct kl_backend_online_status_watch {
	struct ol_watch *watch;
	int wake_fd;
	pthread_mutex_t lock;
	unsigned lock_ready;
	struct online_pending_file pending_files[ONLINE_SECTIONS_COUNT];
	struct online_pending_action pending_actions[ONLINE_ACTION_QUEUE_MAX];
	struct online_section_cache sections[ONLINE_SECTIONS_COUNT];
	struct kl_backend_online_status pub_cloud;
	struct kl_backend_online_account_info pub_accounts[ONLINE_ACCOUNTS_MAX];
	size_t pub_account_count;
	struct kl_backend_online_files pub_files;
	uint32_t pause_request;
	unsigned pause_waiting;
	int pub_pause_error;
	unsigned pub_pause_answered;
	struct kl_backend_online_action_result pub_actions[ONLINE_ACTION_QUEUE_MAX];
	size_t pub_action_count;
	unsigned pub_changed;
	struct kl_backend_online_status cloud;
	struct kl_backend_online_account_info accounts[ONLINE_ACCOUNTS_MAX];
	size_t account_count;
	struct kl_backend_online_files files;
	int pause_error;
	unsigned pause_answered;
	struct kl_backend_online_action_result actions[ONLINE_ACTION_QUEUE_MAX];
	size_t action_count;
};

static void online_notify(void *context);
static void online_handle_answer(struct kl_backend_online_status_watch *state, uint32_t req_id, char *json);
static void online_summarize(const struct ol_status *raw, struct kl_backend_online_status *out, struct kl_backend_online_account_info *infos, size_t *info_count);
static void online_copy_work(const struct ol_work *work, struct kl_backend_online_work *out);
static void online_count_work(const struct ol_status_account *account, struct kl_backend_online_status *out);
static int online_parse_error(const char *json, size_t length);
static int online_parse_files_section(unsigned section, const char *json, size_t length, struct online_section_cache *out);
static void online_parse_file_entry(unsigned section, struct mj_value *obj, struct kl_backend_online_file *dst);
static void online_parse_file_detail(struct mj_value *obj, char *out, size_t room);
static void online_parse_action_reply(unsigned op, const char *account, const char *key, const char *json, size_t length, struct kl_backend_online_action_result *out);
static void online_rebuild_files(const struct online_section_cache *sections, struct kl_backend_online_files *out);
static void online_copy_utf8(char *dst, size_t room, const char *src);
static int online_take_pending(struct kl_backend_online_status_watch *state, uint32_t req_id, int *is_files, unsigned *section, unsigned *op, char account[33], char key[65]);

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

	/* Initializes the publication mutex shared with ol_watch's thread. */
	error = pthread_mutex_init(&state->lock, NULL);
	if (error != 0) {
		free(state);
		return NULL;
	}
	state->lock_ready = 1U;

	/* Takes the compositor's wake pipe when a backend is open. */
	memset(&threads, 0, sizeof(threads));
	threads.wake_descriptor = -1;
	if (kl_backend_threads != NULL)
		kl_backend_threads(&threads);
	state->wake_fd = threads.wake_descriptor;

	/* Starts watching the cloud daemon control socket. */
	error = ol_watch_open(kinds, 1U, "wayland", online_notify, state, &state->watch);
	if (error != 0) {
		(void)pthread_mutex_destroy(&state->lock);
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

	/* Joins ol_watch's thread before destroying state. */
	ol_watch_close(watch->watch);
	if (watch->lock_ready != 0U)
		(void)pthread_mutex_destroy(&watch->lock);
	free(watch);
}

/*
 * Collects arrived status snapshots, file lists, pause replies and action
 * replies prepared on the backend thread without blocking or parsing JSON.
 *
 * Returns 0 on success or EINVAL if arguments are NULL.
 */
int
kl_backend_online_status_update(
	struct kl_backend_online_status_watch *watch,
	unsigned *changed)
{
	unsigned flags;
	size_t room;
	size_t take;

	/* Validates arguments before taking the publication lock. */
	if (watch == NULL || changed == NULL)
		return EINVAL;

	/* Copies all published updates from the backend thread under lock. */
	(void)pthread_mutex_lock(&watch->lock);

	flags = watch->pub_changed;
	watch->pub_changed = 0U;

	if ((flags & KL_BACKEND_ONLINE_CHANGED_STATUS) != 0U) {
		watch->cloud = watch->pub_cloud;
		watch->account_count = watch->pub_account_count;
		if (watch->account_count > 0U) {
			memcpy(watch->accounts,
			       watch->pub_accounts,
			       watch->account_count * sizeof(watch->accounts[0]));
		}
	}

	if ((flags & KL_BACKEND_ONLINE_CHANGED_PAUSE) != 0U &&
	    watch->pub_pause_answered != 0U) {
		watch->pause_error = watch->pub_pause_error;
		watch->pause_answered = 1U;
		watch->pub_pause_answered = 0U;
	}

	if ((flags & KL_BACKEND_ONLINE_CHANGED_FILES) != 0U)
		watch->files = watch->pub_files;

	if (watch->pub_action_count > 0U) {
		room = ONLINE_ACTION_QUEUE_MAX - watch->action_count;
		take = watch->pub_action_count;
		if (take > room)
			take = room;
		if (take > 0U) {
			memcpy(&watch->actions[watch->action_count],
			       watch->pub_actions,
			       take * sizeof(watch->actions[0]));
			watch->action_count += take;
		}
		if (take < watch->pub_action_count) {
			memmove(&watch->pub_actions[0],
				&watch->pub_actions[take],
				(watch->pub_action_count - take) * sizeof(watch->pub_actions[0]));
		}
		watch->pub_action_count -= take;
		flags |= KL_BACKEND_ONLINE_CHANGED_ACTION;
	}

	(void)pthread_mutex_unlock(&watch->lock);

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
 * Copies up to capacity per-account status summaries into accounts and returns
 * the number copied.
 */
size_t
kl_backend_online_status_accounts(
	const struct kl_backend_online_status_watch *watch,
	struct kl_backend_online_account_info *accounts,
	size_t capacity)
{
	size_t count;

	if (watch == NULL || accounts == NULL || capacity == 0U)
		return 0U;

	count = watch->account_count;
	if (count > capacity)
		count = capacity;
	if (count > 0U)
		memcpy(accounts, watch->accounts, count * sizeof(accounts[0]));

	/* Succeeded: copied account status entries. */
	return count;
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

	/* The id is kept under the lock, so the reply is known as this request's and no other's. */
	(void)pthread_mutex_lock(&watch->lock);
	error = ol_watch_send(watch->watch, 0U, op, "{}", &request);
	if (error == 0) {
		watch->pause_request = request;
		watch->pause_waiting = 1U;
	}
	(void)pthread_mutex_unlock(&watch->lock);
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

/*
 * Queues FILES requests for the failed, moving and recent sections on the
 * backend thread.
 *
 * Returns 0 on success or an errno value.
 */
int
kl_backend_online_files_request(
	struct kl_backend_online_status_watch *watch)
{
	static const char *const payloads[ONLINE_SECTIONS_COUNT] = {
		"{\"section\":\"failed\"}",
		"{\"section\":\"moving\"}",
		"{\"section\":\"recent\"}"
	};
	uint32_t req_id;
	size_t i;
	int error;

	if (watch == NULL || watch->watch == NULL)
		return EINVAL;

	/* Sends all three section queries while holding state->lock so replies match request IDs cleanly. */
	(void)pthread_mutex_lock(&watch->lock);

	for (i = 0U; i < ONLINE_SECTIONS_COUNT; i++) {
		req_id = 0U;
		error = ol_watch_send(watch->watch, 0U, ONLINE_OP_FILES, payloads[i], &req_id);
		if (error != 0) {
			(void)pthread_mutex_unlock(&watch->lock);
			return error;
		}
		watch->pending_files[i].active = 1U;
		watch->pending_files[i].request = req_id;
		watch->pending_files[i].section = (unsigned)i;
	}

	(void)pthread_mutex_unlock(&watch->lock);

	/* Succeeded: section queries queued. */
	return 0;
}

/*
 * Copies the latest parsed file list snapshot into files.
 *
 * Returns 0 on success or EINVAL for invalid arguments.
 */
int
kl_backend_online_files_get(
	const struct kl_backend_online_status_watch *watch,
	struct kl_backend_online_files *files)
{
	if (watch == NULL || files == NULL)
		return EINVAL;

	*files = watch->files;

	/* Succeeded: copied parsed file snapshot. */
	return 0;
}

/*
 * Queues one cloud file operation (AGAIN, RENAME, MOVE_LOCAL or DROP) on
 * the backend thread, always targeting by account and key.
 *
 * Returns 0 on success or an errno value.
 */
int
kl_backend_online_cloud_action(
	struct kl_backend_online_status_watch *watch,
	unsigned op,
	const char *account,
	const char *key,
	const char *name)
{
	struct mj_value *root;
	char *payload;
	uint32_t req_id;
	size_t i;
	size_t slot;
	int error;

	if (watch == NULL || watch->watch == NULL || account == NULL || account[0] == '\0')
		return EINVAL;
	if (op != KL_BACKEND_ONLINE_OP_AGAIN &&
	    op != KL_BACKEND_ONLINE_OP_RENAME &&
	    op != KL_BACKEND_ONLINE_OP_MOVE_LOCAL &&
	    op != KL_BACKEND_ONLINE_OP_DROP)
		return EINVAL;
	if (op != KL_BACKEND_ONLINE_OP_AGAIN && (key == NULL || key[0] == '\0'))
		return EINVAL;
	if (op == KL_BACKEND_ONLINE_OP_RENAME && (name == NULL || name[0] == '\0'))
		return EINVAL;

	/* Builds the validated JSON payload before taking the watcher lock. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	error = ol_json_set_text(root, "account", account);
	if (error == 0 && key != NULL && key[0] != '\0')
		error = ol_json_set_text(root, "key", key);
	if (error == 0 && op == KL_BACKEND_ONLINE_OP_RENAME)
		error = ol_json_set_text(root, "name", name);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	payload = NULL;
	error = ol_json_write(root, &payload, NULL);
	mj_free(root);
	if (error != 0)
		return error;

	/* Reserves a pending slot and transmits the action frame. */
	(void)pthread_mutex_lock(&watch->lock);

	slot = ONLINE_ACTION_QUEUE_MAX;
	for (i = 0U; i < ONLINE_ACTION_QUEUE_MAX; i++) {
		if (watch->pending_actions[i].active == 0U) {
			slot = i;
			break;
		}
	}
	if (slot >= ONLINE_ACTION_QUEUE_MAX) {
		(void)pthread_mutex_unlock(&watch->lock);
		free(payload);
		return EBUSY;
	}

	req_id = 0U;
	error = ol_watch_send(watch->watch, 0U, op, payload, &req_id);
	if (error != 0) {
		(void)pthread_mutex_unlock(&watch->lock);
		free(payload);
		return error;
	}

	watch->pending_actions[slot].active = 1U;
	watch->pending_actions[slot].request = req_id;
	watch->pending_actions[slot].op = op;
	online_copy_utf8(watch->pending_actions[slot].account,
			 sizeof(watch->pending_actions[slot].account),
			 account);
	online_copy_utf8(watch->pending_actions[slot].key,
			 sizeof(watch->pending_actions[slot].key),
			 key != NULL ? key : "");

	(void)pthread_mutex_unlock(&watch->lock);
	free(payload);

	/* Succeeded: action queued for transmission. */
	return 0;
}

/*
 * Pops the oldest completed cloud file action result into *result.
 *
 * Returns 1 with *result populated, or 0 when no reply is waiting.
 */
int
kl_backend_online_action_take(
	struct kl_backend_online_status_watch *watch,
	struct kl_backend_online_action_result *result)
{
	if (watch == NULL || result == NULL || watch->action_count == 0U)
		return 0;

	*result = watch->actions[0];
	if (watch->action_count > 1U) {
		memmove(&watch->actions[0],
			&watch->actions[1],
			(watch->action_count - 1U) * sizeof(watch->actions[0]));
	}
	watch->action_count--;

	/* Succeeded: action reply popped. */
	return 1;
}

/* Drains arrived watch snapshots and replies on ol_watch's thread, parses JSON, and wakes the compositor. */
static void
online_notify(
	void *context)
{
	static const unsigned char byte = 1U;
	struct kl_backend_online_status_watch *state;
	struct ol_status raw;
	struct kl_backend_online_status summary;
	struct kl_backend_online_account_info infos[ONLINE_ACCOUNTS_MAX];
	char store_acct[33];
	size_t info_count;
	size_t kind;
	uint32_t req_id;
	char *json;
	int got_status;
	int got_store;
	int wake;

	state = context;
	if (state == NULL)
		return;
	wake = 0;

	/* Summarizes any new STATUS snapshot arrived on ol_watch. */
	got_status = ol_watch_get(state->watch, 0U, &raw);
	if (got_status != 0) {
		info_count = 0U;
		online_summarize(&raw, &summary, infos, &info_count);

		(void)pthread_mutex_lock(&state->lock);

		state->pub_cloud = summary;
		state->pub_account_count = info_count;
		if (info_count > 0U)
			memcpy(state->pub_accounts, infos, info_count * sizeof(infos[0]));
		state->pub_changed |= KL_BACKEND_ONLINE_CHANGED_STATUS;

		(void)pthread_mutex_unlock(&state->lock);
		wake = 1;
	}

	/* Records any STORE_CHANGED push notifications as a files refresh hint. */
	got_store = 0;
	while (ol_watch_store_changed(state->watch, 0U, store_acct) != 0)
		got_store = 1;
	if (got_store != 0) {
		(void)pthread_mutex_lock(&state->lock);

		state->pub_changed |= KL_BACKEND_ONLINE_CHANGED_STORE;

		(void)pthread_mutex_unlock(&state->lock);
		wake = 1;
	}

	/* Parses all arrived reply payloads on this background thread. */
	for (;;) {
		json = NULL;
		req_id = 0U;
		if (ol_watch_answer(state->watch, &kind, &req_id, &json) == 0)
			break;
		online_handle_answer(state, req_id, json);
		free(json);
		wake = 1;
	}

	/* Wakes the compositor event loop pipe when new updates are published. */
	if (wake != 0 && state->wake_fd >= 0)
		(void)write(state->wake_fd, &byte, 1U);
}

/* Routes and parses one completed control reply on the background thread. */
static void
online_handle_answer(
	struct kl_backend_online_status_watch *state,
	uint32_t req_id,
	char *json)
{
	struct online_section_cache parsed_sec;
	struct kl_backend_online_action_result action_res;
	size_t json_len;
	unsigned section;
	unsigned op;
	char account[33];
	char key[65];
	int is_files;
	int found;
	int pause_err;

	json_len = json != NULL ? strlen(json) : 0U;
	is_files = 0;
	section = 0U;
	op = 0U;
	account[0] = '\0';
	key[0] = '\0';

	found = online_take_pending(state, req_id, &is_files, &section, &op, account, key);
	if (found == 0) {
		pause_err = online_parse_error(json, json_len);

		/* Only the latest PAUSE or RESUME is answered; a list asked again leaves replies nobody waits for. */
		(void)pthread_mutex_lock(&state->lock);

		if (state->pause_waiting != 0U && state->pause_request == req_id) {
			state->pause_waiting = 0U;
			state->pub_pause_error = pause_err;
			state->pub_pause_answered = 1U;
			state->pub_changed |= KL_BACKEND_ONLINE_CHANGED_PAUSE;
		}

		(void)pthread_mutex_unlock(&state->lock);
		return;
	}

	if (is_files != 0 && section < ONLINE_SECTIONS_COUNT) {
		(void)online_parse_files_section(section, json, json_len, &parsed_sec);

		(void)pthread_mutex_lock(&state->lock);

		state->sections[section] = parsed_sec;
		online_rebuild_files(state->sections, &state->pub_files);
		state->pub_changed |= KL_BACKEND_ONLINE_CHANGED_FILES;

		(void)pthread_mutex_unlock(&state->lock);
		return;
	}

	online_parse_action_reply(op, account, key, json, json_len, &action_res);

	(void)pthread_mutex_lock(&state->lock);

	if (state->pub_action_count < ONLINE_ACTION_QUEUE_MAX) {
		state->pub_actions[state->pub_action_count++] = action_res;
		state->pub_changed |= KL_BACKEND_ONLINE_CHANGED_ACTION;
	}

	(void)pthread_mutex_unlock(&state->lock);
}

/* Matches and removes one pending request entry under state->lock. */
static int
online_take_pending(
	struct kl_backend_online_status_watch *state,
	uint32_t req_id,
	int *is_files,
	unsigned *section,
	unsigned *op,
	char account[33],
	char key[65])
{
	size_t i;
	int found;

	found = 0;
	(void)pthread_mutex_lock(&state->lock);

	for (i = 0U; i < ONLINE_SECTIONS_COUNT; i++) {
		if (state->pending_files[i].active != 0U &&
		    state->pending_files[i].request == req_id) {
			state->pending_files[i].active = 0U;
			*is_files = 1;
			*section = state->pending_files[i].section;
			found = 1;
			break;
		}
	}

	if (found == 0) {
		for (i = 0U; i < ONLINE_ACTION_QUEUE_MAX; i++) {
			if (state->pending_actions[i].active != 0U &&
			    state->pending_actions[i].request == req_id) {
				state->pending_actions[i].active = 0U;
				*is_files = 0;
				*op = state->pending_actions[i].op;
				memcpy(account, state->pending_actions[i].account, 33U);
				memcpy(key, state->pending_actions[i].key, 65U);
				found = 1;
				break;
			}
		}
	}

	(void)pthread_mutex_unlock(&state->lock);
	return found;
}

/* Summarizes an ol_status snapshot into compositor counts and per-account rows. */
static void
online_summarize(
	const struct ol_status *raw,
	struct kl_backend_online_status *out,
	struct kl_backend_online_account_info *infos,
	size_t *info_count)
{
	const struct ol_status_account *account;
	unsigned paused_count;
	size_t i;
	size_t copied;

	/* Starts with nothing counted; a whole and a percent that no account gives are unknown. */
	memset(out, 0, sizeof(*out));
	out->work.list_total = -1;
	out->work.list_percent = -1;
	out->work.up_percent = -1;
	out->work.down_percent = -1;
	out->work.percent = -1;
	copied = 0U;

	/* Records whether the daemon is running and total reported accounts. */
	out->running = raw->running != 0 ? 1U : 0U;
	out->accounts = (unsigned)(raw->count + raw->more);
	paused_count = 0U;

	/* Accumulates per-account phase, item and error counts. */
	for (i = 0U; i < raw->count; i++) {
		account = &raw->accounts[i];
		out->pending += (unsigned)account->pending;
		out->blocked += (unsigned)account->blocked;

		if (copied < ONLINE_ACCOUNTS_MAX) {
			memset(&infos[copied], 0, sizeof(infos[copied]));
			online_copy_utf8(infos[copied].id, sizeof(infos[copied].id), account->id);
			online_copy_utf8(infos[copied].phase, sizeof(infos[copied].phase), account->phase);
			online_copy_utf8(infos[copied].error, sizeof(infos[copied].error), account->error);
			infos[copied].last = account->last;
			infos[copied].pending = account->pending;
			infos[copied].blocked = account->blocked;
			infos[copied].total = account->total;
			infos[copied].done = account->done;
			infos[copied].paused = account->paused;
			online_copy_work(&account->work, &infos[copied].work);
			copied++;
		}

		if (account->paused != 0 || strcmp(account->phase, "paused") == 0)
			paused_count++;

		/* Counts what the account is doing. */
		online_count_work(account, out);

		if (strcmp(account->phase, "sign_in") == 0) {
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
	*info_count = copied;
}

/* Copies one account's work, with the percent of its list that the screens share. */
static void
online_copy_work(
	const struct ol_work *work,
	struct kl_backend_online_work *out)
{
	/* The list of the service. */
	out->listing = work->listing != 0 ? 1U : 0U;
	out->first = work->first != 0 ? 1U : 0U;
	out->list_done = work->list_done;
	out->list_total = work->list_total;
	out->list_percent = ol_work_list_percent(work);

	/* The changes sent and the files fetched. */
	out->up_files = work->up_files;
	out->up_all = work->up_all;
	out->up_percent = work->up_percent;
	out->down_files = work->down_files;
	out->down_all = work->down_all;
	out->down_percent = work->down_percent;
	out->percent = work->percent;
}

/*
 * Adds what one account is doing to the summary.  The counts of the working
 * accounts are summed; a percent stands only while a single account works.
 */
static void
online_count_work(
	const struct ol_status_account *account,
	struct kl_backend_online_status *out)
{
	struct kl_backend_online_work work;
	unsigned stopped;
	unsigned syncing;
	unsigned waiting;
	unsigned idle;
	unsigned moves;
	unsigned lists;
	unsigned unanswered;
	int compared;

	/* An account the user stopped does nothing, whatever it still holds. */
	stopped = 0U;
	compared = strcmp(account->phase, "paused");
	if (account->paused != 0)
		stopped = 1U;
	else if (compared == 0)
		stopped = 1U;
	if (stopped != 0U)
		return;

	/* Names the phase the account is in, as far as the work depends on it. */
	syncing = 0U;
	compared = strcmp(account->phase, "syncing");
	if (compared == 0)
		syncing = 1U;
	waiting = 0U;
	compared = strcmp(account->phase, "waiting");
	if (compared == 0)
		waiting = 1U;
	idle = 0U;
	compared = strcmp(account->phase, "idle");
	if (compared == 0)
		idle = 1U;

	/* The account's work in the compositor's own terms. */
	online_copy_work(&account->work, &work);

	/* Tells whether the account waits for an answer of the service that did not come. */
	unanswered = 0U;
	compared = strcmp(account->error, "service");
	if (waiting != 0U && compared == 0)
		unanswered = 1U;

	/* Files move while the account is idle, syncing or waiting, but not while it waits for that answer; a list only while it is syncing. */
	moves = 0U;
	if ((idle != 0U || syncing != 0U || waiting != 0U) &&
	    unanswered == 0U &&
	    (work.up_all > 0 || work.down_all > 0))
		moves = 1U;
	lists = 0U;
	if (syncing != 0U && work.listing != 0U)
		lists = 1U;

	/* A check of the service that moves nothing is busy all the same. */
	if (moves != 0U || lists != 0U || syncing != 0U)
		out->busy++;

	/* The service gave no answer. */
	if (unanswered != 0U)
		out->retrying++;

	/* No round has ever finished, and nothing is wrong. */
	if (account->last == 0 &&
	    (syncing != 0U || (waiting != 0U && account->error[0] == '\0')))
		out->preparing++;

	/* The rest is the sum of the accounts at work. */
	if (moves == 0U && lists == 0U)
		return;
	out->working++;

	/* Adds the items listed; one unknown whole leaves the sum of the wholes unknown. */
	if (lists != 0U) {
		if (out->work.listing == 0U)
			out->work.list_total = work.list_total;
		else if (out->work.list_total >= 0 && work.list_total >= 0)
			out->work.list_total += work.list_total;
		else
			out->work.list_total = -1;

		out->work.listing = 1U;
		out->work.list_done += work.list_done;
		if (work.first != 0U)
			out->work.first = 1U;
	}

	/* Adds the files sent and fetched. */
	if (moves != 0U) {
		out->work.up_files += work.up_files;
		out->work.up_all += work.up_all;
		out->work.down_files += work.down_files;
		out->work.down_all += work.down_all;
	}

	/* A second account at work takes the percents away. */
	if (out->working > 1U) {
		out->work.list_percent = -1;
		out->work.up_percent = -1;
		out->work.down_percent = -1;
		out->work.percent = -1;
		return;
	}

	/* The only account at work so far gives its percents. */
	if (lists != 0U)
		out->work.list_percent = work.list_percent;
	if (moves != 0U) {
		out->work.up_percent = work.up_percent;
		out->work.down_percent = work.down_percent;
		out->work.percent = work.percent;
	}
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

/* Parses one section's FILES reply JSON into a bounded section cache. */
static int
online_parse_files_section(
	unsigned section,
	const char *json,
	size_t length,
	struct online_section_cache *out)
{
	struct mj_value *root;
	struct mj_value *arr;
	struct mj_value *entry;
	int64_t total_val;
	unsigned arr_count;
	size_t cap;
	int error;

	memset(out, 0, sizeof(*out));
	if (json == NULL || length == 0U)
		return EIO;

	root = NULL;
	error = ol_json_parse(json, length, &root);
	if (error != 0)
		return error;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return EINVAL;
	}

	/* Ignores failed replies while keeping the cache valid=0 on error. */
	if (ol_json_integer(root, "error", &total_val) == 0 && total_val != 0) {
		mj_free(root);
		return (total_val > 0 && total_val <= INT_MAX) ? (int)total_val : EIO;
	}

	arr = ol_json_array(root, "files");
	cap = KL_BACKEND_ONLINE_FILES_MAX;
	if (section == KL_BACKEND_ONLINE_SECTION_MOVING)
		cap = ONLINE_MOVING_CAP;
	else if (section == KL_BACKEND_ONLINE_SECTION_RECENT)
		cap = ONLINE_RECENT_CAP;

	arr_count = 0U;
	if (arr != NULL) {
		for (entry = arr->child; entry != NULL; entry = entry->next) {
			arr_count++;
			if (entry->type != MJ_OBJECT || out->count >= cap)
				continue;
			online_parse_file_entry(section, entry, &out->items[out->count]);
			out->count++;
		}
		out->total = arr_count;
	}

	if (ol_json_integer(root, "total", &total_val) == 0 && total_val >= 0) {
		if (total_val > (int64_t)UINT_MAX)
			out->total = UINT_MAX;
		else
			out->total = (unsigned)total_val;
	}

	mj_free(root);
	out->valid = 1U;
	return 0;
}

/* Extracts bounded fields for one file row from a JSON object. */
static void
online_parse_file_entry(
	unsigned section,
	struct mj_value *obj,
	struct kl_backend_online_file *dst)
{
	struct mj_value *can_arr;
	struct mj_value *can_item;
	const char *txt;
	int64_t num;
	int bval;

	memset(dst, 0, sizeof(*dst));
	dst->section = section;

	online_copy_utf8(dst->account, sizeof(dst->account), ol_json_text(obj, "account"));
	online_copy_utf8(dst->key, sizeof(dst->key), ol_json_text(obj, "key"));
	online_copy_utf8(dst->name, sizeof(dst->name), ol_json_text(obj, "name"));
	online_copy_utf8(dst->place, sizeof(dst->place), ol_json_text(obj, "place"));
	online_copy_utf8(dst->word, sizeof(dst->word), ol_json_text(obj, "word"));
	online_copy_utf8(dst->behind, sizeof(dst->behind), ol_json_text(obj, "behind"));
	online_copy_utf8(dst->kind, sizeof(dst->kind), ol_json_text(obj, "kind"));

	if (ol_json_integer(obj, "size", &num) == 0 && num >= 0)
		dst->size = num;
	if (ol_json_integer(obj, "done", &num) == 0 && num >= 0)
		dst->done = num;
	if (ol_json_integer(obj, "total", &num) == 0 && num >= 0)
		dst->total = num;
	if (ol_json_integer(obj, "old", &num) == 0 && num >= 0)
		dst->old = num;
	if (ol_json_integer(obj, "time", &num) == 0 && num >= 0)
		dst->time = num;
	if (ol_json_integer(obj, "count", &num) == 0 && num > 0)
		dst->count = num > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)num;

	if (ol_json_boolean(obj, "trying", &bval) == 0)
		dst->trying = bval != 0 ? 1U : 0U;
	else if (ol_json_integer(obj, "trying", &num) == 0)
		dst->trying = num != 0 ? 1U : 0U;

	if (ol_json_boolean(obj, "dir", &bval) == 0)
		dst->dir = bval != 0 ? 1U : 0U;
	else if (ol_json_integer(obj, "dir", &num) == 0)
		dst->dir = num != 0 ? 1U : 0U;

	if (ol_json_boolean(obj, "up", &bval) == 0)
		dst->up = bval != 0 ? 1U : 0U;
	else if (ol_json_integer(obj, "up", &num) == 0)
		dst->up = num != 0 ? 1U : 0U;

	if (ol_json_boolean(obj, "holding", &bval) == 0)
		dst->holding = bval != 0 ? 1U : 0U;
	else if (ol_json_integer(obj, "holding", &num) == 0)
		dst->holding = num != 0 ? 1U : 0U;

	can_arr = ol_json_array(obj, "can");
	if (can_arr != NULL) {
		for (can_item = can_arr->child; can_item != NULL; can_item = can_item->next) {
			if (can_item->type != MJ_STRING || can_item->text == NULL)
				continue;
			txt = can_item->text;
			if (strcmp(txt, "retry") == 0)
				dst->can |= KL_BACKEND_ONLINE_CAN_RETRY;
			else if (strcmp(txt, "rename") == 0)
				dst->can |= KL_BACKEND_ONLINE_CAN_RENAME;
			else if (strcmp(txt, "move") == 0)
				dst->can |= KL_BACKEND_ONLINE_CAN_MOVE;
			else if (strcmp(txt, "discard") == 0)
				dst->can |= KL_BACKEND_ONLINE_CAN_DISCARD;
		}
	}

	online_parse_file_detail(obj, dst->detail_lines, sizeof(dst->detail_lines));
}

/* Parses a file item's detail string or object and formats it with ol_detail_lines. */
static void
online_parse_file_detail(
	struct mj_value *obj,
	char *out,
	size_t room)
{
	struct ol_detail detail;
	struct mj_value *det_obj;
	const char *det_str;
	const char *txt;
	int64_t num;

	if (out == NULL || room == 0U)
		return;
	out[0] = '\0';
	memset(&detail, 0, sizeof(detail));

	det_str = ol_json_text(obj, "detail");
	if (det_str != NULL && det_str[0] != '\0') {
		if (ol_detail_read(det_str, &detail) == 0)
			(void)ol_detail_lines(&detail, out, room);
		return;
	}

	det_obj = ol_json_object(obj, "detail");
	if (det_obj == NULL)
		return;

	if (ol_json_integer(det_obj, "time", &num) == 0 && num > 0)
		detail.time = num;
	if (ol_json_integer(det_obj, "status", &num) == 0 && num > 0 && num <= INT_MAX)
		detail.status = (int)num;
	if (ol_json_integer(det_obj, "done", &num) == 0 && num >= 0)
		detail.done = (uint64_t)num;
	if (ol_json_integer(det_obj, "total", &num) == 0 && num >= 0)
		detail.total = (uint64_t)num;
	if (ol_json_integer(det_obj, "attempts", &num) == 0 && num > 0)
		detail.attempts = num > (int64_t)UINT_MAX ? UINT_MAX : (unsigned)num;

	txt = ol_json_text(det_obj, "code");
	if (txt != NULL)
		ol_detail_code(txt, detail.code, sizeof(detail.code));
	txt = ol_json_text(det_obj, "text");
	if (txt != NULL)
		ol_detail_clean(txt, NULL, 0U, detail.text, sizeof(detail.text));
	txt = ol_json_text(det_obj, "request");
	if (txt != NULL)
		ol_detail_code(txt, detail.request, sizeof(detail.request));

	(void)ol_detail_lines(&detail, out, room);
}

/* Parses an action reply (AGAIN, RENAME, MOVE_LOCAL, DROP) into result. */
static void
online_parse_action_reply(
	unsigned op,
	const char *account,
	const char *key,
	const char *json,
	size_t length,
	struct kl_backend_online_action_result *out)
{
	struct mj_value *root;
	int64_t num;
	int error;

	memset(out, 0, sizeof(*out));
	out->op = op;
	online_copy_utf8(out->account, sizeof(out->account), account);
	online_copy_utf8(out->key, sizeof(out->key), key);

	if (json == NULL || length == 0U) {
		out->error = EIO;
		return;
	}

	root = NULL;
	error = ol_json_parse(json, length, &root);
	if (error != 0) {
		out->error = EIO;
		return;
	}

	if (ol_json_integer(root, "error", &num) == 0) {
		if (num < 0 || num > INT_MAX)
			out->error = EIO;
		else
			out->error = (int)num;
	}

	online_copy_utf8(out->word, sizeof(out->word), ol_json_text(root, "word"));
	online_copy_utf8(out->path, sizeof(out->path), ol_json_text(root, "path"));
	if (ol_json_integer(root, "count", &num) == 0 && num > 0)
		out->count = num > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)num;

	mj_free(root);
}

/* Combines cached section results into at most KL_BACKEND_ONLINE_FILES_MAX items. */
static void
online_rebuild_files(
	const struct online_section_cache *sections,
	struct kl_backend_online_files *out)
{
	unsigned moving_keep;
	unsigned recent_keep;
	unsigned failed_keep;
	unsigned i;

	memset(out, 0, sizeof(*out));
	if (sections[KL_BACKEND_ONLINE_SECTION_FAILED].valid != 0U ||
	    sections[KL_BACKEND_ONLINE_SECTION_MOVING].valid != 0U ||
	    sections[KL_BACKEND_ONLINE_SECTION_RECENT].valid != 0U)
		out->ready = 1U;

	out->failed_total = sections[KL_BACKEND_ONLINE_SECTION_FAILED].total;
	out->moving_total = sections[KL_BACKEND_ONLINE_SECTION_MOVING].total;
	out->recent_total = sections[KL_BACKEND_ONLINE_SECTION_RECENT].total;

	moving_keep = sections[KL_BACKEND_ONLINE_SECTION_MOVING].count;
	if (moving_keep > ONLINE_MOVING_CAP)
		moving_keep = ONLINE_MOVING_CAP;
	recent_keep = sections[KL_BACKEND_ONLINE_SECTION_RECENT].count;
	if (recent_keep > ONLINE_RECENT_CAP)
		recent_keep = ONLINE_RECENT_CAP;

	failed_keep = KL_BACKEND_ONLINE_FILES_MAX - moving_keep - recent_keep;
	if (failed_keep > sections[KL_BACKEND_ONLINE_SECTION_FAILED].count)
		failed_keep = sections[KL_BACKEND_ONLINE_SECTION_FAILED].count;

	for (i = 0U; i < failed_keep; i++)
		out->items[out->count++] = sections[KL_BACKEND_ONLINE_SECTION_FAILED].items[i];
	for (i = 0U; i < moving_keep; i++)
		out->items[out->count++] = sections[KL_BACKEND_ONLINE_SECTION_MOVING].items[i];
	for (i = 0U; i < recent_keep; i++)
		out->items[out->count++] = sections[KL_BACKEND_ONLINE_SECTION_RECENT].items[i];
}

/* Copies UTF-8 text into dst without splitting a multi-byte character. */
static void
online_copy_utf8(
	char *dst,
	size_t room,
	const char *src)
{
	size_t len;
	size_t cut;

	if (dst == NULL || room == 0U)
		return;
	dst[0] = '\0';
	if (src == NULL || src[0] == '\0')
		return;

	len = strlen(src);
	if (len < room) {
		memcpy(dst, src, len + 1U);
		return;
	}

	/* Backs up past any UTF-8 continuation bytes at the truncation boundary. */
	cut = room - 1U;
	while (cut > 0U && ((unsigned char)src[cut] & 0xc0U) == 0x80U)
		cut--;
	memcpy(dst, src, cut);
	dst[cut] = '\0';
}
