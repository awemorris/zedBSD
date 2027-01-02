/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Account state synchronization between ol_db, cl_store, cl_order, and
 * cl_tree (account.h).
 */

#include "userland/desktop/cloudsync/account.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/words.h"

#define ACCOUNT_DEBOUNCE_MS	2000LL
#define ACCOUNT_DEBOUNCE_MAX_MS	10000LL

/*
 * Scratch list of unique object identifiers touched during one watch batch.
 */
struct account_touched_list {
	char **items;
	size_t count;
	size_t cap;
};

static int64_t account_default_wall_now(void);
static int64_t account_default_mono_now(void);
static int account_hex_val(char ch);
static int account_read_root_db(struct ol_db *db, char root_out[1025]);
static int account_parse_u64_suffix(const char *text, uint64_t *out);
static int account_read_change_from_db(struct ol_db *db, const char *qkey, struct ol_change *ch_out, int *unreadable_out);
static int account_parse_edit_from_change(const struct ol_change *ch, struct cl_edit *edit_out);
static unsigned account_change_held(const struct ol_change *ch);
static int account_resolve_a_target(struct ol_db *db, const char *from, char *to_out, size_t room);
static int account_seq_map_set(struct cl_account *account, uint64_t seq, const char *object);
static int account_seq_map_pop(struct cl_account *account, uint64_t seq, char *obj_out, size_t room);
static void account_seq_map_became(struct cl_account *account, const char *from, const char *to);
static int account_kw_map_set(struct cl_account *account, uint64_t file, const char *object);
static int account_kw_map_pop(struct cl_account *account, uint64_t file, char *obj_out, size_t room);
static void account_kw_map_became(struct cl_account *account, const char *from, const char *to);
static int account_touched_add(struct account_touched_list *list, const char *object);
static void account_touched_clear(struct account_touched_list *list);
static int account_tree_has_name_locked(const struct cl_account *account, const char *parent, const char *name);
static void account_fork_uuid(const char *from, uint64_t file, char out[64]);
static int account_became_locked(struct cl_account *account, const char *from, const char *to);
static int account_write_of_locked(struct cl_account *account, const char *object, struct cl_write *write, int *there);
static int account_refresh_object_locked(struct cl_account *account, const char *object, int check_renumber, int check_forget);
static int account_apply_q_key_locked(struct cl_account *account, const char *qkey, struct account_touched_list *touched, int *wake_out);
static int account_apply_kw_key_locked(struct cl_account *account, const char *kwkey, struct account_touched_list *touched);
static int account_apply_watch_locked(struct cl_account *account, int *wake_out);
static int account_rebuild_locked(struct cl_account *account);

/*
 * Allocates and opens an account state container with a database watcher.
 */
int
cl_account_open(
	const struct cl_account_options *options,
	struct cl_account **account_out)
{
	struct cl_account *account;
	pthread_condattr_t cond_attr;
	int attr_ready;
	int error;

	/* Validates arguments and clears the output pointer. */
	if (account_out == NULL)
		return EINVAL;
	*account_out = NULL;
	if (options == NULL || options->db == NULL || options->remote == NULL)
		return EINVAL;

	/* Allocates and populates the account container. */
	account = calloc(1U, sizeof(*account));
	if (account == NULL)
		return ENOMEM;

	account->db = options->db;
	account->remote = options->remote;
	account->remote_ctx = options->remote_ctx;
	account->hooks = options->hooks;
	account->now_wall = options->now_wall != NULL ? options->now_wall : account_default_wall_now;
	account->words = options->words;
	account->now_mono = options->now_mono != NULL ? options->now_mono : account_default_mono_now;

	if (options->directory != NULL) {
		account->directory = strdup(options->directory);
		if (account->directory == NULL) {
			cl_account_close(account);
			return ENOMEM;
		}
	}

	/* Initializes the account mutex and monotonic sender wakeup condition. */
	error = pthread_mutex_init(&account->lock, NULL);
	if (error != 0) {
		cl_account_close(account);
		return error;
	}
	account->lock_ready = 1;

	error = pthread_mutex_init(&account->send_lock, NULL);
	if (error != 0) {
		cl_account_close(account);
		return error;
	}
	attr_ready = 0;
	error = pthread_condattr_init(&cond_attr);
	if (error == 0) {
		attr_ready = 1;
		error = pthread_condattr_setclock(&cond_attr, CLOCK_MONOTONIC);
	}
	if (error == 0)
		error = pthread_cond_init(&account->send_cond, &cond_attr);
	if (attr_ready != 0)
		(void)pthread_condattr_destroy(&cond_attr);
	if (error != 0) {
		(void)pthread_mutex_destroy(&account->send_lock);
		cl_account_close(account);
		return error;
	}
	account->send_sync_ready = 1;

	/* Resolves the initial root identifier from k/root or options. */
	if (account_read_root_db(account->db, account->root_id) != 0) {
		if (options->root_id != NULL && options->root_id[0] != '\0')
			(void)snprintf(account->root_id, sizeof(account->root_id), "%s", options->root_id);
		else
			(void)snprintf(account->root_id, sizeof(account->root_id), "root");
	}

	/* Opens the database commit watcher so incremental updates are never missed. */
	error = ol_db_watch_open(account->db, &account->watch);
	if (error != 0) {
		cl_account_close(account);
		return error;
	}

	*account_out = account;

	/* Succeeded: caller attaches queue and store with cl_account_attach. */
	return 0;
}

/*
 * Attaches the queue and store handles, constructs tree and order, and loads
 * the full initial state from the database.
 */
int
cl_account_attach(
	struct cl_account *account,
	struct ol_queue *queue,
	struct cl_store *store)
{
	struct cl_order_view view;
	struct ol_db_changes changes;
	uint64_t start_epoch;
	int taken;
	int error;

	/* Validates required handles. */
	if (account == NULL || queue == NULL || store == NULL)
		return EINVAL;

	account->queue = queue;
	account->store = store;
	start_epoch = (uint64_t)cl_store_start(store);
	if (start_epoch == 0ULL)
		start_epoch = 1ULL;

	/* Constructs the initial tree and order index from the current root. */
	error = cl_tree_new(account->root_id, start_epoch, &account->tree);
	if (error != 0)
		return error;

	memset(&view, 0, sizeof(view));
	view.at = cl_tree_service_at;
	view.holder = cl_tree_service_holder;
	view.inside = cl_tree_service_inside;
	view.context = account->tree;
	error = cl_order_new(&view, &account->order);
	if (error != 0) {
		cl_tree_free(account->tree);
		account->tree = NULL;
		return error;
	}

	/*
	 * Drops the news of the commits up to here, which the first population
	 * reads in any case: a new watcher says that everything changed, and the
	 * next lock would read the whole table again.  A commit made from here
	 * on is told anew, and one the population has read already is applied
	 * once more, which changes nothing.
	 */
	(void)pthread_mutex_lock(&account->lock);
	for (;;) {
		taken = ol_db_watch_take(account->watch, &changes);
		if (taken == 0)
			break;

		/* Lets go of the keys. */
		ol_db_changes_clear(&changes);
	}

	/* Marks rebuild needed and runs the first full population under the lock. */
	account->rebuild_needed = 1;
	error = account_rebuild_locked(account);
	(void)pthread_mutex_unlock(&account->lock);

	/* Reports any fatal initial rebuild error. */
	if (error != 0)
		return error;

	/* Succeeded: tree and order match the database state. */
	return 0;
}

/*
 * Signals the watch thread and all sender threads to stop waiting and exit.
 */
void
cl_account_stop(
	struct cl_account *account)
{
	/* Accepts NULL safely. */
	if (account == NULL)
		return;

	/* Stops the database commit watcher first so cl_account_watch wakes. */
	if (account->watch != NULL)
		ol_db_watch_stop(account->watch);

	/* Marks stop and broadcasts to all waiting sender threads. */
	if (account->send_sync_ready != 0) {
		(void)pthread_mutex_lock(&account->send_lock);
		account->stop = 1;
		(void)pthread_cond_broadcast(&account->send_cond);
		(void)pthread_mutex_unlock(&account->send_lock);
	} else {
		account->stop = 1;
	}
}

/*
 * Releases all resources owned by account after worker threads have exited.
 */
void
cl_account_close(
	struct cl_account *account)
{
	size_t i;

	/* Accepts NULL safely. */
	if (account == NULL)
		return;

	/* Releases optional engine state attached to this account. */
	if (account->engine_free != NULL && account->engine_state != NULL) {
		account->engine_free(account->engine_state);
		account->engine_state = NULL;
	}

	/* Closes the watcher before releasing database-backed structures. */
	if (account->watch != NULL) {
		ol_db_watch_close(account->watch);
		account->watch = NULL;
	}

	cl_order_free(account->order);
	account->order = NULL;
	cl_tree_free(account->tree);
	account->tree = NULL;

	for (i = 0U; i < account->seq_map_count; i++)
		free(account->seq_map[i].object);
	free(account->seq_map);
	for (i = 0U; i < account->kw_map_count; i++)
		free(account->kw_map[i].object);
	free(account->kw_map);

	if (account->send_sync_ready != 0) {
		(void)pthread_cond_destroy(&account->send_cond);
		(void)pthread_mutex_destroy(&account->send_lock);
	}
	if (account->lock_ready != 0)
		(void)pthread_mutex_destroy(&account->lock);
	free(account->directory);
	free(account);
}

/*
 * Acquires the account lock and ingests every database commit made since the
 * previous lock so tree and order always reflect the committed table.
 */
void
cl_account_lock(
	struct cl_account *account)
{
	if (account == NULL)
		return;

	(void)pthread_mutex_lock(&account->lock);
	(void)cl_account_sync_locked(account);
}

/*
 * Drains pending database commits into order and tree while account->lock is
 * already held, rebuilding on overflow or error and waking senders if needed.
 */
int
cl_account_sync_locked(
	struct cl_account *account)
{
	int wake;
	int error;

	/* Guards against a missing account handle. */
	if (account == NULL)
		return EINVAL;

	/* Ingests pending watch changes and rebuilds if flagged. */
	wake = 0;
	error = 0;
	if (account->watch != NULL && account->tree != NULL && account->order != NULL) {
		error = account_apply_watch_locked(account, &wake);
		if (error != 0)
			account->rebuild_needed = 1;
		if (account->rebuild_needed != 0) {
			error = account_rebuild_locked(account);
			if (error != 0)
				account->rebuild_needed = 1;
		}
	}

	/* Wakes sender threads after queue updates become visible. */
	if (wake != 0)
		cl_account_wake_senders(account);

	/* Reports whether the in-memory index matches the committed database. */
	return error;
}

/*
 * Releases the account lock acquired by cl_account_lock.
 */
void
cl_account_unlock(
	struct cl_account *account)
{
	if (account == NULL)
		return;
	(void)pthread_mutex_unlock(&account->lock);
}

/*
 * Runs the dedicated database watch loop, ingesting commits into tree/order
 * and waking sender threads until cl_account_stop is called.
 */
int
cl_account_watch(
	struct cl_account *account)
{
	int error;

	/* Rejects missing handle or uninitialized watcher. */
	if (account == NULL || account->watch == NULL)
		return EINVAL;

	/* Waits for database commits, ingests them under lock, and wakes senders. */
	for (;;) {
		error = ol_db_watch_wait(account->watch, -1);
		if (error == ECANCELED)
			return 0;
		if (error != 0)
			return error;

		cl_account_lock(account);
		cl_account_unlock(account);
		cl_account_wake_senders(account);
	}
}

/*
 * Wakes all waiting sender threads immediately.
 */
void
cl_account_wake_senders(
	struct cl_account *account)
{
	if (account == NULL || account->send_sync_ready == 0)
		return;

	(void)pthread_mutex_lock(&account->send_lock);
	account->wake_gen++;
	(void)pthread_cond_broadcast(&account->send_cond);
	(void)pthread_mutex_unlock(&account->send_lock);
}

/*
 * Records a queue addition timestamp for the 2s/10s coalescing delay and wakes
 * sender threads to schedule their check.
 */
void
cl_account_note_add(
	struct cl_account *account)
{
	int64_t now;

	if (account == NULL || account->send_sync_ready == 0)
		return;

	now = cl_account_mono_now(account);
	(void)pthread_mutex_lock(&account->send_lock);
	if (account->first_add_mono == 0)
		account->first_add_mono = now;
	account->last_add_mono = now;
	account->debounce_active = 1;
	account->wake_gen++;
	(void)pthread_cond_broadcast(&account->send_cond);
	(void)pthread_mutex_unlock(&account->send_lock);
}

/*
 * Samples the current sender wakeup generation before checking queue work.
 */
uint64_t
cl_account_send_gen(
	struct cl_account *account)
{
	uint64_t gen;

	if (account == NULL || account->send_sync_ready == 0)
		return 0ULL;

	(void)pthread_mutex_lock(&account->send_lock);
	gen = account->wake_gen;
	(void)pthread_mutex_unlock(&account->send_lock);
	return gen;
}

/*
 * Waits for either the 2s/10s add-coalescing window or a sender wakeup signal
 * newer than since_gen, returning 0 to continue sending or ECANCELED on stop.
 */
int
cl_account_wait_sender(
	struct cl_account *account,
	uint64_t since_gen,
	int64_t max_wait_ms)
{
	int64_t now;
	int64_t target;
	int64_t cap;
	int64_t remain;
	int use_short_poll;

	if (account == NULL || account->send_sync_ready == 0)
		return EINVAL;

	use_short_poll = (account->now_mono != account_default_mono_now) ? 1 : 0;

	(void)pthread_mutex_lock(&account->send_lock);

	/* Waits out the 2-second idle / 10-second total debounce window after adds. */
	while (account->stop == 0 && account->debounce_active != 0) {
		struct timespec ts;
		int64_t step_ms;

		now = cl_account_mono_now(account);
		target = account->last_add_mono + ACCOUNT_DEBOUNCE_MS;
		cap = account->first_add_mono + ACCOUNT_DEBOUNCE_MAX_MS;
		if (target > cap)
			target = cap;
		if (now >= target) {
			account->debounce_active = 0;
			account->first_add_mono = 0;
			break;
		}
		remain = target - now;
		step_ms = (use_short_poll != 0 && remain > 10LL) ? 10LL : remain;

		(void)clock_gettime(CLOCK_MONOTONIC, &ts);
		ts.tv_sec += (time_t)(step_ms / 1000LL);
		ts.tv_nsec += (long)((step_ms % 1000LL) * 1000000LL);
		if (ts.tv_nsec >= 1000000000L) {
			ts.tv_sec += 1;
			ts.tv_nsec -= 1000000000L;
		}
		(void)pthread_cond_timedwait(&account->send_cond, &account->send_lock, &ts);
	}

	/* If requested, waits until woken past since_gen or max_wait_ms elapses. */
	if (account->stop == 0 && max_wait_ms != 0 && account->wake_gen == since_gen) {
		if (max_wait_ms < 0) {
			while (account->stop == 0 &&
			       account->wake_gen == since_gen &&
			       account->debounce_active == 0) {
				(void)pthread_cond_wait(&account->send_cond, &account->send_lock);
			}
		} else {
			struct timespec ts;
			int64_t step_ms;

			step_ms = (use_short_poll != 0 && max_wait_ms > 20LL) ? 20LL : max_wait_ms;
			(void)clock_gettime(CLOCK_MONOTONIC, &ts);
			ts.tv_sec += (time_t)(step_ms / 1000LL);
			ts.tv_nsec += (long)((step_ms % 1000LL) * 1000000LL);
			if (ts.tv_nsec >= 1000000000L) {
				ts.tv_sec += 1;
				ts.tv_nsec -= 1000000000L;
			}
			(void)pthread_cond_timedwait(&account->send_cond, &account->send_lock, &ts);
		}
	}

	if (account->stop != 0) {
		(void)pthread_mutex_unlock(&account->send_lock);
		return ECANCELED;
	}

	(void)pthread_mutex_unlock(&account->send_lock);
	return 0;
}

/*
 * Returns wall-clock seconds using the account's configured clock.
 */
int64_t
cl_account_wall_now(
	const struct cl_account *account)
{
	if (account != NULL && account->now_wall != NULL)
		return account->now_wall();
	return account_default_wall_now();
}

/*
 * Returns monotonic clock milliseconds using the account's configured clock.
 */
int64_t
cl_account_mono_now(
	const struct cl_account *account)
{
	if (account != NULL && account->now_mono != NULL)
		return account->now_mono();
	return account_default_mono_now();
}

/*
 * Records a completed transfer in the bounded 50-entry recent list under lock.
 */
void
cl_account_record_recent(
	struct cl_account *account,
	const char *object,
	const char *name,
	const char *kind,
	int64_t when)
{
	size_t move_cnt;

	if (account == NULL || object == NULL)
		return;

	/* Shifts older entries down so slot 0 always holds the most recent event. */
	if (account->recent_count >= CL_ACCOUNT_RECENT_MAX)
		move_cnt = CL_ACCOUNT_RECENT_MAX - 1U;
	else
		move_cnt = account->recent_count;
	if (move_cnt > 0U)
		memmove(&account->recent[1], &account->recent[0], move_cnt * sizeof(account->recent[0]));
	if (account->recent_count < CL_ACCOUNT_RECENT_MAX)
		account->recent_count++;

	memset(&account->recent[0], 0, sizeof(account->recent[0]));
	(void)snprintf(account->recent[0].object, sizeof(account->recent[0].object), "%s", object);
	(void)snprintf(account->recent[0].name, sizeof(account->recent[0].name), "%s", name != NULL ? name : "");
	(void)snprintf(account->recent[0].kind, sizeof(account->recent[0].kind), "%s", kind != NULL ? kind : "");
	account->recent[0].time = when;
}

/*
 * Increments the consecutive fetch failure count for node up to 32 tracked
 * entries.
 */
void
cl_account_record_fetch_fail(
	struct cl_account *account,
	uint64_t node,
	const char *word)
{
	size_t i;

	if (account == NULL || node == 0ULL)
		return;

	for (i = 0U; i < account->fetch_fail_count; i++) {
		if (account->fetch_fails[i].node == node) {
			if (account->fetch_fails[i].count < 1000U)
				account->fetch_fails[i].count++;
			(void)snprintf(account->fetch_fails[i].word,
				       sizeof(account->fetch_fails[i].word),
				       "%s",
				       (word != NULL && word[0] != '\0') ? word : "refused");
			return;
		}
	}

	if (account->fetch_fail_count >= CL_ACCOUNT_FETCH_FAIL_MAX) {
		memmove(&account->fetch_fails[0],
			&account->fetch_fails[1],
			(CL_ACCOUNT_FETCH_FAIL_MAX - 1U) * sizeof(account->fetch_fails[0]));
		account->fetch_fail_count = CL_ACCOUNT_FETCH_FAIL_MAX - 1U;
	}

	i = account->fetch_fail_count++;
	account->fetch_fails[i].node = node;
	account->fetch_fails[i].count = 1U;
	(void)snprintf(account->fetch_fails[i].word,
		       sizeof(account->fetch_fails[i].word),
		       "%s",
		       (word != NULL && word[0] != '\0') ? word : "refused");
}

/*
 * Clears any tracked fetch failure entry for node after a successful read.
 */
void
cl_account_clear_fetch_fail(
	struct cl_account *account,
	uint64_t node)
{
	size_t i;

	if (account == NULL || node == 0ULL)
		return;

	for (i = 0U; i < account->fetch_fail_count; i++) {
		if (account->fetch_fails[i].node == node) {
			account->fetch_fails[i] = account->fetch_fails[account->fetch_fail_count - 1U];
			account->fetch_fail_count--;
			return;
		}
	}
}

/*
 * Gives a word the names of copies are made with, in the screen's language.
 */
void
cl_account_word(
	const struct cl_account *account,
	enum cl_word which,
	char *out,
	size_t room)
{
	const char *english;

	if (account != NULL && account->words.text != NULL) {
		account->words.text(account->words.context, which, out, room);
		return;
	}

	english = "Conflict";
	if (which == CL_WORD_RESTORED)
		english = "Restored";
	(void)snprintf(out, room, "%s", english);
}

/*
 * Says whether a word is the conflict's: in English, in the Japanese that
 * names were made with before the words followed the language, or in any
 * language the words are known in.
 */
int
cl_account_is_conflict_word(
	const struct cl_account *account,
	const char *word,
	size_t length)
{
	static const char *const fixed[] = { "Conflict", "\xe7\xab\xb6\xe5\x90\x88" };
	size_t i;

	for (i = 0U; i < sizeof(fixed) / sizeof(fixed[0]); i++) {
		if (strlen(fixed[i]) == length && memcmp(fixed[i], word, length) == 0)
			return 1;
	}

	if (account == NULL || account->words.is_conflict == NULL)
		return 0;
	return account->words.is_conflict(account->words.context, word, length);
}

/*
 * Encodes a raw object identifier into its queue key form: "new-..." stays
 * unchanged while persistent ids become "i/drive/<encoded_id>".
 */
int
cl_account_encode_object(
	const char *object,
	char *out,
	size_t room)
{
	if (object == NULL || object[0] == '\0' || out == NULL || room == 0U)
		return EINVAL;
	if (strncmp(object, "new-", 4U) == 0 || strncmp(object, "i/drive/", 8U) == 0) {
		if (strlen(object) + 1U > room)
			return EMSGSIZE;
		(void)snprintf(out, room, "%s", object);
		return 0;
	}
	return ol_key(out, room, "drive", object);
}

/*
 * Decodes an "i/drive/<encoded_id>" database key back into a raw object id.
 */
int
cl_account_decode_item_key(
	const char *key,
	char *out,
	size_t room)
{
	const char *src;
	size_t pos;

	if (key == NULL || out == NULL || room == 0U)
		return EINVAL;
	if (strncmp(key, "i/drive/", 8U) != 0) {
		if (strlen(key) + 1U > room)
			return EMSGSIZE;
		(void)snprintf(out, room, "%s", key);
		return 0;
	}

	src = key + 8;
	pos = 0U;
	while (*src != '\0') {
		int hi;
		int lo;

		if (pos + 1U >= room)
			return EMSGSIZE;
		if (src[0] == '%' &&
		    (hi = account_hex_val(src[1])) >= 0 &&
		    (lo = account_hex_val(src[2])) >= 0) {
			out[pos++] = (char)((hi << 4) | lo);
			src += 3;
		} else {
			out[pos++] = *src++;
		}
	}
	out[pos] = '\0';
	return 0;
}

/* Default wall-clock provider returning Unix epoch seconds. */
static int64_t
account_default_wall_now(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
		return (int64_t)time(NULL);
	return (int64_t)ts.tv_sec;
}

/* Default monotonic clock provider returning milliseconds. */
static int64_t
account_default_mono_now(void)
{
	struct timespec ts;

	if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
		return 0;
	return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
}

/* Converts one ASCII hex digit to 0..15, or -1 if invalid. */
static int
account_hex_val(
	char ch)
{
	if (ch >= '0' && ch <= '9')
		return ch - '0';
	if (ch >= 'a' && ch <= 'f')
		return 10 + (ch - 'a');
	if (ch >= 'A' && ch <= 'F')
		return 10 + (ch - 'A');
	return -1;
}

/* Reads k/root from db if present. */
static int
account_read_root_db(
	struct ol_db *db,
	char root_out[1025])
{
	void *val;
	size_t len;
	int error;

	val = NULL;
	len = 0U;
	error = ol_db_get(db, "k/root", &val, &len);
	if (error != 0)
		return error;
	if (len == 0U || len >= 1025U) {
		free(val);
		return EINVAL;
	}
	memcpy(root_out, val, len);
	root_out[len] = '\0';
	free(val);
	return 0;
}

/* Parses an unsigned decimal integer suffix from a q/ or k/w/ key. */
static int
account_parse_u64_suffix(
	const char *text,
	uint64_t *out)
{
	uint64_t val;
	size_t i;

	if (text == NULL || text[0] == '\0' || out == NULL)
		return EINVAL;
	val = 0ULL;
	for (i = 0U; text[i] != '\0'; i++) {
		if (text[i] < '0' || text[i] > '9')
			return EINVAL;
		if (val > (UINT64_MAX - (uint64_t)(text[i] - '0')) / 10ULL)
			return EOVERFLOW;
		val = val * 10ULL + (uint64_t)(text[i] - '0');
	}
	*out = val;
	return 0;
}

/* Reads and decodes one q/<seq> JSON record from db. */
static int
account_read_change_from_db(
	struct ol_db *db,
	const char *qkey,
	struct ol_change *ch_out,
	int *unreadable_out)
{
	void *raw;
	size_t raw_len;
	struct mj_value *root;
	const char *s;
	int64_t num;
	int bval;
	int error;

	*unreadable_out = 0;
	memset(ch_out, 0, sizeof(*ch_out));

	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, qkey, &raw, &raw_len);
	if (error != 0)
		return error;

	root = NULL;
	error = ol_json_parse(raw, raw_len, &root);
	free(raw);
	if (error != 0) {
		if (error == EINVAL) {
			*unreadable_out = 1;
			return 0;
		}
		return error;
	}
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		*unreadable_out = 1;
		return 0;
	}

	if (ol_json_integer(root, "seq", &num) != 0 || num <= 0) {
		mj_free(root);
		*unreadable_out = 1;
		return 0;
	}
	ch_out->seq = (uint64_t)num;
	if (ol_json_integer(root, "touched", &num) == 0 && num > 0)
		ch_out->touched = (uint64_t)num;
	else
		ch_out->touched = ch_out->seq;

	s = ol_json_text(root, "object");
	if (s == NULL) {
		mj_free(root);
		*unreadable_out = 1;
		return 0;
	}
	ch_out->object = strdup(s);
	if (ch_out->object == NULL) {
		mj_free(root);
		return ENOMEM;
	}

	if (ol_json_integer(root, "op", &num) == 0 && num >= 0)
		ch_out->op = (unsigned)num;
	if (ol_json_integer(root, "state", &num) == 0 && num >= 0)
		ch_out->state = (unsigned)num;
	s = ol_json_text(root, "error");
	if (s != NULL)
		(void)snprintf(ch_out->error, sizeof(ch_out->error), "%s", s);
	if (ol_json_integer(root, "payload_size", &num) == 0 && num >= 0)
		ch_out->payload_size = (uint64_t)num;
	if (ol_json_boolean(root, "unsure", &bval) == 0)
		ch_out->unsure = bval;

	{
		struct mj_value *patch;

		patch = mj_get(root, "patch");
		if (patch != NULL) {
			char *ptxt;
			size_t plen;

			ptxt = NULL;
			plen = 0U;
			error = ol_json_write(patch, &ptxt, &plen);
			if (error == 0) {
				error = ol_json_parse(ptxt, plen, &ch_out->patch);
				free(ptxt);
			}
			if (error != 0) {
				mj_free(root);
				ol_change_clear(ch_out);
				return error;
			}
		}
	}

	mj_free(root);
	return 0;
}

/* Parses a cl_edit patch from an ol_change record. */
static int
account_parse_edit_from_change(
	const struct ol_change *ch,
	struct cl_edit *edit_out)
{
	char *text;
	size_t len;
	int error;

	memset(edit_out, 0, sizeof(*edit_out));
	edit_out->modified = -1;
	if (ch->patch == NULL)
		return EINVAL;

	text = NULL;
	len = 0U;
	error = ol_json_write(ch->patch, &text, &len);
	if (error != 0)
		return error;
	error = cl_edit_read(text, len, edit_out);
	free(text);
	return error;
}

/* Computes tree/order held classification (0, 1 auto, 2 user) from ch. */
static unsigned
account_change_held(
	const struct ol_change *ch)
{
	const struct ol_word *w;

	if (ch->state != OL_CHANGE_BLOCKED)
		return 0U;
	w = ol_word_find(ch->error);
	if ((w->flags & OL_WORD_AUTO) != 0U)
		return 1U;
	return 2U;
}

/* Reads a/<from> and decodes it to a raw service object identifier. */
static int
account_resolve_a_target(
	struct ol_db *db,
	const char *from,
	char *to_out,
	size_t room)
{
	char akey[OL_DB_KEY_MAX + 1U];
	void *val;
	size_t len;
	char buf[OL_DB_KEY_MAX + 1U];
	int error;

	if (from == NULL || from[0] == '\0' || room == 0U)
		return EINVAL;
	(void)snprintf(akey, sizeof(akey), "a/%s", from);
	val = NULL;
	len = 0U;
	error = ol_db_get(db, akey, &val, &len);
	if (error != 0)
		return error;
	if (len == 0U || len >= sizeof(buf)) {
		free(val);
		return EINVAL;
	}
	memcpy(buf, val, len);
	buf[len] = '\0';
	free(val);
	return cl_account_decode_item_key(buf, to_out, room);
}

/* Records or updates (seq -> object) in account->seq_map. */
static int
account_seq_map_set(
	struct cl_account *account,
	uint64_t seq,
	const char *object)
{
	size_t i;
	char *dup;

	for (i = 0U; i < account->seq_map_count; i++) {
		if (account->seq_map[i].seq == seq) {
			if (strcmp(account->seq_map[i].object, object) == 0)
				return 0;
			dup = strdup(object);
			if (dup == NULL)
				return ENOMEM;
			free(account->seq_map[i].object);
			account->seq_map[i].object = dup;
			return 0;
		}
	}

	if (account->seq_map_count == account->seq_map_cap) {
		size_t new_cap;
		struct cl_account_seq_map *grown;

		new_cap = (account->seq_map_cap == 0U) ? 16U : account->seq_map_cap * 2U;
		grown = realloc(account->seq_map, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		account->seq_map = grown;
		account->seq_map_cap = new_cap;
	}

	dup = strdup(object);
	if (dup == NULL)
		return ENOMEM;
	account->seq_map[account->seq_map_count].seq = seq;
	account->seq_map[account->seq_map_count].object = dup;
	account->seq_map_count++;
	return 0;
}

/* Removes (seq -> object) from account->seq_map and returns object if found. */
static int
account_seq_map_pop(
	struct cl_account *account,
	uint64_t seq,
	char *obj_out,
	size_t room)
{
	size_t i;

	for (i = 0U; i < account->seq_map_count; i++) {
		if (account->seq_map[i].seq == seq) {
			if (obj_out != NULL && room > 0U)
				(void)snprintf(obj_out, room, "%s", account->seq_map[i].object);
			free(account->seq_map[i].object);
			account->seq_map[i] = account->seq_map[account->seq_map_count - 1U];
			account->seq_map_count--;
			return 0;
		}
	}
	return ENOENT;
}

/* Rewrites from -> to in account->seq_map. */
static void
account_seq_map_became(
	struct cl_account *account,
	const char *from,
	const char *to)
{
	size_t i;

	for (i = 0U; i < account->seq_map_count; i++) {
		if (strcmp(account->seq_map[i].object, from) == 0) {
			char *dup;

			dup = strdup(to);
			if (dup != NULL) {
				free(account->seq_map[i].object);
				account->seq_map[i].object = dup;
			}
		}
	}
}

/* Records or updates (file -> object) in account->kw_map. */
static int
account_kw_map_set(
	struct cl_account *account,
	uint64_t file,
	const char *object)
{
	size_t i;
	char *dup;

	for (i = 0U; i < account->kw_map_count; i++) {
		if (account->kw_map[i].file == file) {
			if (strcmp(account->kw_map[i].object, object) == 0)
				return 0;
			dup = strdup(object);
			if (dup == NULL)
				return ENOMEM;
			free(account->kw_map[i].object);
			account->kw_map[i].object = dup;
			return 0;
		}
	}

	if (account->kw_map_count == account->kw_map_cap) {
		size_t new_cap;
		struct cl_account_kw_map *grown;

		new_cap = (account->kw_map_cap == 0U) ? 16U : account->kw_map_cap * 2U;
		grown = realloc(account->kw_map, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		account->kw_map = grown;
		account->kw_map_cap = new_cap;
	}

	dup = strdup(object);
	if (dup == NULL)
		return ENOMEM;
	account->kw_map[account->kw_map_count].file = file;
	account->kw_map[account->kw_map_count].object = dup;
	account->kw_map_count++;
	return 0;
}

/* Removes (file -> object) from account->kw_map and returns object if found. */
static int
account_kw_map_pop(
	struct cl_account *account,
	uint64_t file,
	char *obj_out,
	size_t room)
{
	size_t i;

	for (i = 0U; i < account->kw_map_count; i++) {
		if (account->kw_map[i].file == file) {
			if (obj_out != NULL && room > 0U)
				(void)snprintf(obj_out, room, "%s", account->kw_map[i].object);
			free(account->kw_map[i].object);
			account->kw_map[i] = account->kw_map[account->kw_map_count - 1U];
			account->kw_map_count--;
			return 0;
		}
	}
	return ENOENT;
}

/* Rewrites from -> to in account->kw_map. */
static void
account_kw_map_became(
	struct cl_account *account,
	const char *from,
	const char *to)
{
	size_t i;

	for (i = 0U; i < account->kw_map_count; i++) {
		if (strcmp(account->kw_map[i].object, from) == 0) {
			char *dup;

			dup = strdup(to);
			if (dup != NULL) {
				free(account->kw_map[i].object);
				account->kw_map[i].object = dup;
			}
		}
	}
}

/* Appends object to list if not already present. */
static int
account_touched_add(
	struct account_touched_list *list,
	const char *object)
{
	size_t i;
	char *dup;

	if (object == NULL || object[0] == '\0')
		return 0;
	for (i = 0U; i < list->count; i++) {
		if (strcmp(list->items[i], object) == 0)
			return 0;
	}
	if (list->count == list->cap) {
		size_t new_cap;
		char **grown;

		new_cap = (list->cap == 0U) ? 16U : list->cap * 2U;
		grown = realloc(list->items, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		list->items = grown;
		list->cap = new_cap;
	}
	dup = strdup(object);
	if (dup == NULL)
		return ENOMEM;
	list->items[list->count++] = dup;
	return 0;
}

/* Frees all strings in a touched-object list. */
static void
account_touched_clear(
	struct account_touched_list *list)
{
	size_t i;

	for (i = 0U; i < list->count; i++)
		free(list->items[i]);
	free(list->items);
	memset(list, 0, sizeof(*list));
}

/* Checks whether parent already shows name in account->tree. */
static int
account_tree_has_name_locked(
	const struct cl_account *account,
	const char *parent,
	const char *name)
{
	struct cl_seen seen;
	size_t at;
	int found;

	/* Checks exact name match first. */
	memset(&seen, 0, sizeof(seen));
	found = cl_tree_find(account->tree, parent, name, &seen);
	if (found == 0)
		return 1;

	/* Scans children with ASCII case-folding when the service is case-insensitive. */
	if (account->remote != NULL && account->remote->same_folded != 0) {
		at = 0U;
		while (cl_tree_each(account->tree, parent, &at, &seen) == 0) {
			if (cl_name_same_folded(seen.name, name) != 0)
				return 1;
		}
	}

	/* Reports that name is unused under parent in the visible tree. */
	return 0;
}

/* Generates a deterministic new-... identifier for a split active write. */
static void
account_fork_uuid(
	const char *from,
	uint64_t file,
	char out[64])
{
	uint64_t h1;
	uint64_t h2;
	size_t i;
	uint8_t bytes[16];

	/* Computes two independent FNV-1a 64-bit hashes over from and file. */
	h1 = 14695981039346656037ULL;
	for (i = 0U; from[i] != '\0'; i++) {
		h1 ^= (uint8_t)from[i];
		h1 *= 1099511628211ULL;
	}
	for (i = 0U; i < 8U; i++) {
		h1 ^= (uint8_t)((file >> (i * 8U)) & 0xffU);
		h1 *= 1099511628211ULL;
	}

	h2 = 14695981039346656037ULL ^ 0x5aU;
	for (i = 0U; i < 8U; i++) {
		h2 ^= (uint8_t)((file >> (i * 8U)) & 0xffU);
		h2 *= 1099511628211ULL;
	}
	for (i = 0U; from[i] != '\0'; i++) {
		h2 ^= (uint8_t)from[i];
		h2 *= 1099511628211ULL;
	}
	for (i = 0U; i < 8U; i++) {
		h2 ^= (uint8_t)((h1 >> (i * 8U)) & 0xffU);
		h2 *= 1099511628211ULL;
	}

	/* Formats the 128-bit result as a standard new-<uuid> identifier. */
	for (i = 0U; i < 8U; i++) {
		bytes[i] = (uint8_t)((h1 >> (i * 8U)) & 0xffU);
		bytes[8U + i] = (uint8_t)((h2 >> (i * 8U)) & 0xffU);
	}
	bytes[6] = (uint8_t)((bytes[6] & 0x0fU) | 0x40U);
	bytes[8] = (uint8_t)((bytes[8] & 0x3fU) | 0x80U);
	(void)snprintf(out,
		       64U,
		       "new-%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		       bytes[0], bytes[1], bytes[2], bytes[3],
		       bytes[4], bytes[5], bytes[6], bytes[7],
		       bytes[8], bytes[9], bytes[10], bytes[11],
		       bytes[12], bytes[13], bytes[14], bytes[15]);
}

/*
 * Migrates store, tree, order, maps, and open mount hooks when temporary
 * identifier from becomes persistent service identifier to under account lock.
 */
static int
account_became_locked(
	struct cl_account *account,
	const char *from,
	const char *to)
{
	size_t at;
	const struct cl_change *ord_ch;
	char version_buf[CL_VERSION_MAX + 1U];
	char ikey[OL_DB_KEY_MAX + 1U];
	struct cl_write wr_from;
	struct cl_write wr_to;
	int has_wr_from;
	int has_wr_to;
	char fresh[64];
	const char *fork_parent;
	const char *orig_name;
	char cname[256];
	unsigned idx;
	int tree_err;
	int error;

	if (from == NULL || from[0] == '\0' || to == NULL || to[0] == '\0')
		return 0;
	if (strcmp(from, to) == 0)
		return 0;

	/* Splits from's active write first when both from and to already have k/w. */
	memset(&wr_from, 0, sizeof(wr_from));
	memset(&wr_to, 0, sizeof(wr_to));
	error = account_write_of_locked(account, from, &wr_from, &has_wr_from);
	if (error != 0)
		return error;
	error = account_write_of_locked(account, to, &wr_to, &has_wr_to);
	if (error != 0) {
		cl_write_clear(&wr_from);
		return error;
	}
	if (has_wr_from != 0 && has_wr_to != 0) {
		account_fork_uuid(from, wr_from.file, fresh);
		fork_parent = (wr_from.parent != NULL && wr_from.parent[0] != '\0') ? wr_from.parent : account->root_id;
		orig_name = (wr_from.name != NULL && wr_from.name[0] != '\0') ? wr_from.name : "file";
		cname[0] = '\0';
		for (idx = 1U; idx <= 99U; idx++) {
			cl_engine_conflict_name(account, orig_name, 0, idx, cname);
			if (account_tree_has_name_locked(account, fork_parent, cname) == 0)
				break;
		}

		error = cl_store_forked(account->store, from, fresh, fork_parent, cname);
		if (error != 0) {
			cl_write_clear(&wr_from);
			cl_write_clear(&wr_to);
			return error;
		}

		tree_err = cl_tree_forked(account->tree, from, fresh);
		if (tree_err != 0 && tree_err != ENOENT) {
			cl_write_clear(&wr_from);
			cl_write_clear(&wr_to);
			return tree_err;
		}

		(void)account_kw_map_set(account, wr_from.file, fresh);
		if (account->hooks.moved != NULL)
			account->hooks.moved(account->hooks.context, from, fresh);
		if (tree_err == 0)
			(void)account_refresh_object_locked(account, fresh, 0, 0);
	}
	cl_write_clear(&wr_from);
	cl_write_clear(&wr_to);

	/* Uses the MAKE version still in order before checking to's item record. */
	version_buf[0] = '\0';
	at = 0U;
	ord_ch = NULL;
	while (cl_order_of(account->order, from, &at, &ord_ch) == 0) {
		if (ord_ch->edit != NULL && ord_ch->edit->op == CL_MAKE &&
		    ord_ch->edit->version != NULL && ord_ch->edit->version[0] != '\0') {
			(void)snprintf(version_buf, sizeof(version_buf), "%s", ord_ch->edit->version);
			break;
		}
	}
	if (version_buf[0] == '\0' && ol_key(ikey, sizeof(ikey), "drive", to) == 0) {
		void *raw;
		size_t raw_len;
		int gone;
		struct cl_item ci;

		raw = NULL;
		raw_len = 0U;
		gone = 0;
		if (ol_item_get(account->db, ikey, &raw, &raw_len, &gone) == 0) {
			memset(&ci, 0, sizeof(ci));
			if (gone == 0 && cl_item_read(raw, raw_len, &ci) == 0) {
				if (ci.ours != NULL && ci.ours[0] != '\0')
					(void)snprintf(version_buf, sizeof(version_buf), "%s", ci.ours);
				else if (ci.version != NULL && ci.version[0] != '\0')
					(void)snprintf(version_buf, sizeof(version_buf), "%s", ci.version);
			}
			cl_item_clear(&ci);
			free(raw);
		}
	}

	/* Migrates store, tree, order, maps, and open handles in strict order. */
	error = cl_store_became(account->store, from, to, version_buf);
	if (error != 0)
		return error;
	error = cl_tree_became(account->tree, from, to);
	if (error != 0)
		return error;
	error = cl_order_became(account->order, from, to);
	if (error != 0)
		return error;
	account_seq_map_became(account, from, to);
	account_kw_map_became(account, from, to);
	if (account->hooks.moved != NULL)
		account->hooks.moved(account->hooks.context, from, to);

	return 0;
}

/*
 * Reads the active write of object and tells whether there is one.  A record
 * that cannot be read is none; any other failure is returned, so that what
 * the user is writing is not taken to be gone.
 */
static int
account_write_of_locked(
	struct cl_account *account,
	const char *object,
	struct cl_write *write,
	int *there)
{
	int error;

	/* Nothing is there until it has been read. */
	memset(write, 0, sizeof(*write));
	*there = 0;

	/* None, or one that is damaged. */
	error = cl_store_write_of(account->store, object, write);
	if (error == ENOENT || error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the caller clears the write. */
	*there = 1;
	return 0;
}

/*
 * Pushes the latest item, order changes, and active write for object into tree,
 * renumbering open changed files and forgetting stale unreferenced copies.
 */
static int
account_refresh_object_locked(
	struct cl_account *account,
	const char *object,
	int check_renumber,
	int check_forget)
{
	char ikey[OL_DB_KEY_MAX + 1U];
	void *raw;
	size_t raw_len;
	int gone;
	struct cl_item ci;
	int has_item;
	struct cl_seen old_seen;
	int had_old_seen;
	char *old_seen_ver;
	unsigned old_seen_kind;
	struct cl_change *changes;
	size_t ch_count;
	size_t ch_cap;
	size_t at;
	const struct cl_change *ord_ch;
	struct cl_write wr;
	int has_write;
	int is_open;
	struct cl_copy copy;
	int error;

	if (object == NULL || object[0] == '\0')
		return 0;
	if (strcmp(object, account->root_id) == 0)
		return 0;

	/* Samples the previous visible snapshot to detect remote content changes. */
	had_old_seen = 0;
	old_seen_ver = NULL;
	old_seen_kind = 0U;
	if (check_renumber != 0) {
		memset(&old_seen, 0, sizeof(old_seen));
		if (cl_tree_get(account->tree, object, &old_seen) == 0) {
			had_old_seen = 1;
			old_seen_kind = old_seen.kind;
			if (old_seen.version != NULL)
				old_seen_ver = strdup(old_seen.version);
		}
	}

	/* Reads the current i/drive/<object> snapshot from db. */
	has_item = 0;
	memset(&ci, 0, sizeof(ci));
	if (ol_key(ikey, sizeof(ikey), "drive", object) == 0) {
		raw = NULL;
		raw_len = 0U;
		gone = 0;
		error = ol_item_get(account->db, ikey, &raw, &raw_len, &gone);
		if (error == 0) {
			if (gone == 0)
				error = cl_item_read(raw, raw_len, &ci);
			free(raw);

			/* A record that cannot be read is no item; one not read for another reason is not known to be none. */
			if (error == 0 && gone == 0)
				has_item = 1;
			if (error != 0 && error != EINVAL) {
				free(old_seen_ver);
				return error;
			}
		} else if (error != ENOENT) {
			free(old_seen_ver);
			return error;
		}
	}

	/* Collects all unsettled order changes for object. */
	changes = NULL;
	ch_count = 0U;
	ch_cap = 0U;
	at = 0U;
	ord_ch = NULL;
	while (cl_order_of(account->order, object, &at, &ord_ch) == 0) {
		if (ch_count == ch_cap) {
			size_t new_cap;
			struct cl_change *grown;

			new_cap = (ch_cap == 0U) ? 8U : ch_cap * 2U;
			grown = realloc(changes, new_cap * sizeof(*grown));
			if (grown == NULL) {
				free(changes);
				cl_item_clear(&ci);
				free(old_seen_ver);
				return ENOMEM;
			}
			changes = grown;
			ch_cap = new_cap;
		}
		changes[ch_count++] = *ord_ch;
	}

	/* Reads any active k/w record for object. */
	error = account_write_of_locked(account, object, &wr, &has_write);
	if (error != 0) {
		free(changes);
		cl_item_clear(&ci);
		free(old_seen_ver);
		return error;
	}

	/* Updates the visible tree, treating the 500k cap as crowded state. */
	error = cl_tree_put(account->tree,
			    object,
			    has_item != 0 ? &ci : NULL,
			    changes,
			    ch_count,
			    has_write != 0 ? &wr : NULL);
	if (error == ENOSPC) {
		account->crowded = 1;
		error = 0;
	}

	/*
	 * Puts the waiting changes where the service has the object now.  They
	 * are in the order before the first list fills the tree, and the service
	 * may move the object while they wait.
	 */
	if (error == 0 && ch_count > 0U)
		error = cl_order_look(account->order, object);

	is_open = (account->hooks.open != NULL && account->hooks.open(account->hooks.context, object) != 0) ? 1 : 0;

	/* Renumbers open files changed remotely when no active k/w exists. */
	if (error == 0 && check_renumber != 0 && had_old_seen != 0 &&
	    old_seen_kind == (unsigned)CL_FILE && has_item != 0 &&
	    ci.kind == (unsigned)CL_FILE && has_write == 0 && ch_count == 0U && is_open != 0 &&
	    old_seen_ver != NULL && ci.version != NULL &&
	    cl_item_same(&ci, old_seen_ver) == 0) {
		(void)cl_tree_renumber(account->tree, object);
	}

	/* Forgets stale or vanished k/c copies when closed, unqueued, and unwritten. */
	if (error == 0 && check_forget != 0 && is_open == 0 && ch_count == 0U && has_write == 0) {
		memset(&copy, 0, sizeof(copy));
		if (cl_store_copy(account->store, object, &copy) == 0) {
			if (has_item == 0 ||
			    (copy.version != NULL && cl_item_same(&ci, copy.version) == 0)) {
				(void)cl_store_forget(account->store, object, copy.file);
			}
			cl_copy_clear(&copy);
		}
	}

	free(changes);
	cl_write_clear(&wr);
	cl_item_clear(&ci);
	free(old_seen_ver);
	return error;
}

/*
 * Applies a single q/<seq> key update or deletion to order and touched list.
 */
static int
account_apply_q_key_locked(
	struct cl_account *account,
	const char *qkey,
	struct account_touched_list *touched,
	int *wake_out)
{
	uint64_t seq;
	struct ol_change ch;
	int unreadable;
	struct cl_edit edit;
	struct cl_change ord_ch;
	char raw_obj[1025];
	int error;

	if (account_parse_u64_suffix(qkey + 2, &seq) != 0)
		return 0;

	memset(&ch, 0, sizeof(ch));
	unreadable = 0;
	error = account_read_change_from_db(account->db, qkey, &ch, &unreadable);
	if (error == ENOENT) {
		/* Change settled or discarded: drop from order and refresh its object. */
		cl_order_drop(account->order, seq);
		if (account_seq_map_pop(account, seq, raw_obj, sizeof(raw_obj)) == 0)
			error = account_touched_add(touched, raw_obj);
		else
			error = 0;
		*wake_out = 1;
		return error;
	}
	if (error != 0)
		return error;

	/* Ignores unreadable or objectless damaged entries in order and tree. */
	if (unreadable != 0 || ch.object == NULL || ch.object[0] == '\0') {
		ol_change_clear(&ch);
		cl_order_drop(account->order, seq);
		if (account_seq_map_pop(account, seq, raw_obj, sizeof(raw_obj)) == 0)
			return account_touched_add(touched, raw_obj);
		return 0;
	}

	error = cl_account_decode_item_key(ch.object, raw_obj, sizeof(raw_obj));
	if (error == 0)
		error = account_parse_edit_from_change(&ch, &edit);
	if (error != 0) {
		ol_change_clear(&ch);
		return error;
	}

	memset(&ord_ch, 0, sizeof(ord_ch));
	ord_ch.seq = ch.seq;
	ord_ch.object = raw_obj;
	ord_ch.edit = &edit;
	ord_ch.size = ch.payload_size;
	ord_ch.sending = (ch.state == OL_CHANGE_SENDING) ? 1 : 0;
	ord_ch.held = account_change_held(&ch);

	error = cl_order_put(account->order, &ord_ch);
	if (error == 0)
		error = account_seq_map_set(account, ch.seq, raw_obj);
	if (error == 0)
		error = account_touched_add(touched, raw_obj);
	if (ch.state == OL_CHANGE_WAITING)
		*wake_out = 1;

	cl_edit_clear(&edit);
	ol_change_clear(&ch);
	return error;
}

/*
 * Applies a single k/w/<file> update or deletion to kw_map and touched list.
 */
static int
account_apply_kw_key_locked(
	struct cl_account *account,
	const char *kwkey,
	struct account_touched_list *touched)
{
	uint64_t file_num;
	struct cl_write wr;
	char old_obj[1025];
	int error;

	if (account_parse_u64_suffix(kwkey + 4, &file_num) != 0)
		return 0;

	memset(&wr, 0, sizeof(wr));
	error = cl_store_write(account->store, file_num, &wr);
	if (error == ENOENT) {
		if (account_kw_map_pop(account, file_num, old_obj, sizeof(old_obj)) == 0)
			return account_touched_add(touched, old_obj);
		return 0;
	}
	if (error != 0)
		return error;

	error = account_kw_map_set(account, file_num, wr.object);
	if (error == 0)
		error = account_touched_add(touched, wr.object);
	cl_write_clear(&wr);
	return error;
}

/*
 * Drains ol_db_watch_take until empty in strict a/ -> q/ -> objects order.
 */
static int
account_apply_watch_locked(
	struct cl_account *account,
	int *wake_out)
{
	struct ol_db_changes changes;
	struct account_touched_list touched;
	size_t i;
	int error;

	error = 0;
	while (ol_db_watch_take(account->watch, &changes) != 0) {
		if (changes.all != 0) {
			account->rebuild_needed = 1;
			ol_db_changes_clear(&changes);
			continue;
		}
		if (account->rebuild_needed != 0) {
			ol_db_changes_clear(&changes);
			continue;
		}

		memset(&touched, 0, sizeof(touched));

		/* Checks k/root changes first in case root_id was discovered. */
		for (i = 0U; i < changes.count; i++) {
			if (strcmp(changes.keys[i], "k/root") == 0) {
				char new_root[1025];

				if (account_read_root_db(account->db, new_root) == 0 &&
				    strcmp(new_root, account->root_id) != 0) {
					(void)snprintf(account->root_id, sizeof(account->root_id), "%s", new_root);
					account->rebuild_needed = 1;
				}
			}
		}
		if (account->rebuild_needed != 0) {
			ol_db_changes_clear(&changes);
			account_touched_clear(&touched);
			continue;
		}

		/* Step 1: applies all newly resolved a/new-... mappings first. */
		for (i = 0U; error == 0 && i < changes.count; i++) {
			if (strncmp(changes.keys[i], "a/", 2U) == 0) {
				const char *from;
				char to_id[1025];
				int aerr;

				from = changes.keys[i] + 2;
				aerr = account_resolve_a_target(account->db, from, to_id, sizeof(to_id));
				if (aerr == 0) {
					error = account_became_locked(account, from, to_id);
					if (error == 0)
						error = account_touched_add(&touched, to_id);
					*wake_out = 1;
				} else if (aerr != ENOENT) {
					error = aerr;
				}
			}
		}

		/* Step 2: updates or drops all touched q/ changes in cl_order. */
		for (i = 0U; error == 0 && i < changes.count; i++) {
			if (strncmp(changes.keys[i], "q/", 2U) == 0)
				error = account_apply_q_key_locked(account, changes.keys[i], &touched, wake_out);
		}

		/* Collects touched objects from i/drive/ and k/w/. */
		for (i = 0U; error == 0 && i < changes.count; i++) {
			if (strncmp(changes.keys[i], "i/drive/", 8U) == 0) {
				char obj_id[1025];

				if (cl_account_decode_item_key(changes.keys[i], obj_id, sizeof(obj_id)) == 0)
					error = account_touched_add(&touched, obj_id);
			} else if (strncmp(changes.keys[i], "k/w/", 4U) == 0) {
				error = account_apply_kw_key_locked(account, changes.keys[i], &touched);
			}
		}

		/* Step 3: pushes refreshed state into tree for every touched object. */
		for (i = 0U; error == 0 && i < touched.count; i++)
			error = account_refresh_object_locked(account, touched.items[i], 1, 1);

		account_touched_clear(&touched);
		ol_db_changes_clear(&changes);
		if (error != 0)
			return error;
	}

	return 0;
}

/*
 * Rebuilds order and tree from scratch in strict a/ -> q/ -> rest order.
 */
static int
account_rebuild_locked(
	struct cl_account *account)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	char key[OL_DB_KEY_MAX + 1U];
	struct account_touched_list pending_objs;
	char new_root[1025];
	size_t i;
	int error;

	if (account_read_root_db(account->db, new_root) == 0 &&
	    strcmp(new_root, account->root_id) != 0) {
		struct cl_tree *new_tree;
		struct cl_order *new_order;
		struct cl_order_view view;

		new_tree = NULL;
		new_order = NULL;
		error = cl_tree_new(new_root, (uint64_t)cl_store_start(account->store), &new_tree);
		if (error != 0)
			return error;
		memset(&view, 0, sizeof(view));
		view.at = cl_tree_service_at;
		view.holder = cl_tree_service_holder;
		view.inside = cl_tree_service_inside;
		view.context = new_tree;
		error = cl_order_new(&view, &new_order);
		if (error != 0) {
			cl_tree_free(new_tree);
			return error;
		}
		cl_order_free(account->order);
		cl_tree_free(account->tree);
		account->order = new_order;
		account->tree = new_tree;
		(void)snprintf(account->root_id, sizeof(account->root_id), "%s", new_root);
	} else {
		cl_tree_again(account->tree);
		cl_order_clear(account->order);
	}

	for (i = 0U; i < account->seq_map_count; i++)
		free(account->seq_map[i].object);
	account->seq_map_count = 0U;
	for (i = 0U; i < account->kw_map_count; i++)
		free(account->kw_map[i].object);
	account->kw_map_count = 0U;

	memset(&pending_objs, 0, sizeof(pending_objs));
	error = 0;

	/* First: loads all a/ became mappings into tree, order, and store. */
	has_cursor = 0;
	for (;;) {
		char to_id[1025];

		error = ol_db_next(account->db, "a/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;

		/* A target that is gone or cannot be read is passed over; one not read for another reason is not. */
		error = account_resolve_a_target(account->db, key + 2, to_id, sizeof(to_id));
		if (error == ENOENT || error == EINVAL || error == EMSGSIZE) {
			error = 0;
			continue;
		}
		if (error == 0)
			error = account_became_locked(account, key + 2, to_id);
		if (error != 0)
			break;
	}

	/* Second: loads all q/ changes into cl_order. */
	has_cursor = 0;
	while (error == 0) {
		int dummy_wake;

		error = ol_db_next(account->db, "q/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;

		dummy_wake = 0;
		error = account_apply_q_key_locked(account, key, &pending_objs, &dummy_wake);
	}

	/* Third: collects all active k/w/ objects. */
	has_cursor = 0;
	while (error == 0) {
		error = ol_db_next(account->db, "k/w/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;

		error = account_apply_kw_key_locked(account, key, &pending_objs);
	}

	/* Fourth: pushes every live i/drive/ item into tree. */
	has_cursor = 0;
	while (error == 0) {
		char obj_id[1025];

		error = ol_db_next(account->db, "i/drive/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;

		if (cl_account_decode_item_key(key, obj_id, sizeof(obj_id)) == 0)
			error = account_refresh_object_locked(account, obj_id, 0, 1);
	}

	/* Fifth: pushes any local-only objects from q/ and k/w/. */
	for (i = 0U; error == 0 && i < pending_objs.count; i++)
		error = account_refresh_object_locked(account, pending_objs.items[i], 0, 1);

	account_touched_clear(&pending_objs);

	if (error == 0) {
		error = cl_tree_again_end(account->tree);
		if (error == 0)
			account->rebuild_needed = 0;
	}
	return error;
}
