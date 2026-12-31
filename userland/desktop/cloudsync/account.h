/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Per-account synchronization state coordinating tree, order, store, queue,
 * database watcher updates, and sender wakeups under a single account lock.
 */

#ifndef CLOUDSYNC_ACCOUNT_H
#define CLOUDSYNC_ACCOUNT_H

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#include "userland/desktop/cloudsync/remote.h"

#define CL_ACCOUNT_MOVING_MAX		32U
#define CL_ACCOUNT_RECENT_MAX		50U
#define CL_ACCOUNT_FETCH_FAIL_MAX	32U
#define CL_ACCOUNT_FETCH_FAIL_THRESHOLD	3U

struct cl_order;
struct cl_store;
struct cl_tree;
struct ol_db;
struct ol_db_watch;
struct ol_queue;

/*
 * Optional mount callbacks invoked under the account lock when files are open
 * or temporary object identifiers become persistent service identifiers.
 */
struct cl_account_hooks {
	int (*open)(void *context, const char *object);
	void (*moved)(void *context, const char *from, const char *to);
	void *context;
};

/* A word the names of copies are made with. */
enum cl_word {
	CL_WORD_CONFLICT,	/* a copy beside a thing changed on both sides */
	CL_WORD_RESTORED	/* a write the machine stopped in */
};

/*
 * Gives those words in the screen's language; with none set they are
 * English.  text fills out with the word; is_conflict says whether a word
 * is the conflict's in any language.  Both are called with the account or
 * the store locked, so they ask neither for anything.
 */
struct cl_words {
	void (*text)(void *context, enum cl_word which, char *out, size_t room);
	int (*is_conflict)(void *context, const char *word, size_t length);
	void *context;
};

/*
 * Configuration passed to cl_account_open.
 */
struct cl_account_options {
	struct ol_db *db;
	const char *directory;
	const struct cl_remote *remote;
	void *remote_ctx;
	const char *root_id;
	int64_t (*now_wall)(void);
	int64_t (*now_mono)(void);
	struct cl_account_hooks hooks;
	struct cl_words words;
};

/*
 * One recent completed activity entry retained in memory for UI queries.
 */
struct cl_account_recent {
	char object[1025];
	char name[256];
	char kind[16];
	int64_t time;
};

/*
 * One persistent download failure entry tracked by tree node number.
 */
struct cl_account_fetch_fail {
	uint64_t node;
	char word[32];
	unsigned count;
};

/*
 * Internal sequence-to-object mapping entry so deleted q/ keys still refresh
 * the affected object in the visible tree.
 */
struct cl_account_seq_map {
	uint64_t seq;
	char *object;
};

/*
 * Internal k/w file-to-object mapping entry so deleted k/w/ keys still refresh
 * the affected object in the visible tree.
 */
struct cl_account_kw_map {
	uint64_t file;
	char *object;
};

/*
 * Shared synchronization account state.
 *
 * Lock ordering is always: account->lock -> store->lock -> queue->lock ->
 * db->lock -> watch->lock.  Never hold account->lock across network or large
 * disk I/O.
 */
struct cl_account {
	pthread_mutex_t lock;
	pthread_mutex_t send_lock;
	pthread_cond_t send_cond;
	int lock_ready;
	int send_sync_ready;

	struct ol_db *db;
	struct ol_db_watch *watch;
	struct ol_queue *queue;
	struct cl_store *store;
	struct cl_tree *tree;
	struct cl_order *order;
	const struct cl_remote *remote;
	void *remote_ctx;
	char *directory;
	char root_id[1025];

	int64_t (*now_wall)(void);
	int64_t (*now_mono)(void);
	struct cl_account_hooks hooks;
	struct cl_words words;

	int rebuild_needed;
	int stop;
	int crowded;
	int need_round;

	int debounce_active;
	int64_t first_add_mono;
	int64_t last_add_mono;
	uint64_t wake_gen;

	struct cl_account_seq_map *seq_map;
	size_t seq_map_count;
	size_t seq_map_cap;

	struct cl_account_kw_map *kw_map;
	size_t kw_map_count;
	size_t kw_map_cap;

	struct cl_account_recent recent[CL_ACCOUNT_RECENT_MAX];
	size_t recent_count;

	struct cl_account_fetch_fail fetch_fails[CL_ACCOUNT_FETCH_FAIL_MAX];
	size_t fetch_fail_count;

	void *engine_state;
	void (*engine_free)(void *state);
};

int cl_account_open(const struct cl_account_options *options, struct cl_account **account);
int cl_account_attach(struct cl_account *account, struct ol_queue *queue, struct cl_store *store);
void cl_account_stop(struct cl_account *account);
void cl_account_close(struct cl_account *account);

void cl_account_lock(struct cl_account *account);
int cl_account_sync_locked(struct cl_account *account);
void cl_account_unlock(struct cl_account *account);
int cl_account_watch(struct cl_account *account);

void cl_account_wake_senders(struct cl_account *account);
void cl_account_note_add(struct cl_account *account);
uint64_t cl_account_send_gen(struct cl_account *account);
int cl_account_wait_sender(struct cl_account *account, uint64_t since_gen, int64_t max_wait_ms);
int64_t cl_account_wall_now(const struct cl_account *account);
int64_t cl_account_mono_now(const struct cl_account *account);

void cl_account_record_recent(struct cl_account *account, const char *object, const char *name, const char *kind, int64_t when);
void cl_account_record_fetch_fail(struct cl_account *account, uint64_t node, const char *word);
void cl_account_clear_fetch_fail(struct cl_account *account, uint64_t node);

void cl_account_word(const struct cl_account *account, enum cl_word which, char *out, size_t room);	/* a word of a copy's name in the screen's language; takes no lock of ours */
int cl_account_is_conflict_word(const struct cl_account *account, const char *word, size_t length);	/* whether a name's qualifier begins with the conflict's word in any language */

int cl_account_encode_object(const char *object, char *out, size_t room);
int cl_account_decode_item_key(const char *key, char *out, size_t room);

#endif
