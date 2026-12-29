/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Internal coordination structures and helpers shared between sync.c,
 * sync-core.c, queue.c and queue-run.c.
 */

#ifndef LIBONLINE_QUEUE_INTERNAL_H
#define LIBONLINE_QUEUE_INTERNAL_H

#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>

#ifdef OL_QUEUE_TEST_HOOKS
extern void ol_test_stop_hook(const char *tag);
#define OL_STOP(tag) ol_test_stop_hook(tag)
#else
#define OL_STOP(tag) ((void)0)
#endif

/* Maximum settled key-serial pairs retained in memory for S9 overlap detection. */
#define OL_SETTLED_RING_MAX		4096U

/* Maximum forward wall-clock skew allowed for next_time and MARK_GONE waits. */
#define OL_WALL_NEXT_AHEAD_MAX		1800LL
#define OL_WALL_MARK_AHEAD_MAX		21600LL

/* Monotonic durations in milliseconds used across queue scheduling. */
#define OL_PROBE_LATER_POLL_MS		30000LL
#define OL_PROBE_LATER_MAX_MS		300000LL
#define OL_WAITS_RETRY_MS		30000LL
#define OL_SAVE_PENDING_RETRY_MS	300000LL
#define OL_FULL_PAUSE_MS		1800000LL
#define OL_APART_MIN_MS			300000LL
#define OL_APART_MAX_MS			3600000LL

/*
 * One settled key and database commit serial remembered in the ring buffer.
 */
struct ol_settled_entry {
	char *key;
	uint64_t serial;
};

/*
 * One item key touched or deleted by a sync page while changes were in flight.
 */
struct ol_page_touch_entry {
	char *key;
	uint64_t serial;
};

/*
 * One change currently being processed by an ol_queue_run thread.
 */
struct ol_in_flight_entry {
	uint64_t seq;
	char *resolved_object;
};

/*
 * Uncommitted result waiting in memory after an ENOSPC commit failure (S5).
 */
struct ol_save_pending_entry {
	uint64_t seq;
	char *resolved_object;
	struct ol_change *change;
	struct ol_settle *settle;
	int has_settle;
	int is_done;
	int write_item;
	uint64_t serial_before;
	char *old_payload_unlink;
	int64_t retry_mono_ms;
};

/*
 * Per-op temporary pause state set by R6a outcomes with outcome->apart != 0.
 */
struct ol_apart_entry {
	unsigned op;
	int64_t until_mono;
	char word[33];
};

/*
 * Per-sequence volatile retry tracking for waits errors and PROBE_LATER.
 */
struct ol_seq_mem {
	uint64_t seq;
	unsigned waits_bad_count;
	int64_t waits_next_mono;
	int64_t probe_start_mono;
	int64_t probe_next_mono;
};

/*
 * Queue handle shared across daemon threads and readers.
 *
 * Lock ordering is always: kind -> queue->lock -> db->lock -> watch->lock.
 */
struct ol_queue {
	pthread_mutex_t lock;
	struct ol_db *db;
	char *dir;
	struct ol_queue_ops ops;
	void *context;
	int has_ops;

	uint64_t state_epoch;
	int save_pending_dirty;

	struct ol_in_flight_entry *in_flight;
	size_t in_flight_count;
	size_t in_flight_cap;

	struct ol_save_pending_entry *save_pending;
	size_t save_pending_count;
	size_t save_pending_cap;

	struct ol_settled_entry settled_ring[OL_SETTLED_RING_MAX];
	size_t settled_head;
	size_t settled_count;
	uint64_t settled_overflow_serial;

	struct ol_page_touch_entry *page_touched;
	size_t page_touched_count;
	size_t page_touched_cap;

	int session_blocked;
	int64_t session_wait_until;
	int64_t full_until_mono;

	struct ol_apart_entry *apart_waits;
	size_t apart_count;
	size_t apart_cap;

	struct ol_seq_mem *seq_mem;
	size_t seq_mem_count;
	size_t seq_mem_cap;
};

/* Internal sync-core helpers used by sync.c and queue.c. */
int ol_sync_collect_pending_keys(struct ol_db *db, char ***keys_out, size_t *count_out);
int ol_sync_has_pending_key(char *const *keys, size_t count, const char *key);
void ol_sync_free_key_list(char **keys, size_t count);
int ol_sync_format_item(char tag, uint64_t generation, const void *body, size_t body_len, unsigned char **out_buf, size_t *out_len);
int ol_sync_parse_item_head(const unsigned char *raw, size_t raw_len, char *tag_out, uint64_t *gen_out);
int ol_sync_encode_component(const char *src, char *dst, size_t room);

/* Internal queue locking and S9/S5 tracking helpers shared with sync.c and queue-run.c. */
void ol_queue_lock(struct ol_queue *queue);
void ol_queue_unlock(struct ol_queue *queue);
int ol_queue_has_in_flight_locked(struct ol_queue *queue);
int ol_queue_reserve_page_keys_locked(struct ol_queue *queue, size_t count);
void ol_queue_commit_page_keys_locked(struct ol_queue *queue, const char *const *keys, size_t count, uint64_t serial);
int ol_queue_was_page_touched_after_locked(struct ol_queue *queue, const char *key, uint64_t serial_before);
void ol_queue_note_db_commit_locked(struct ol_queue *queue);
void ol_queue_record_settled_locked(struct ol_queue *queue, const char *key, uint64_t serial);
int ol_queue_is_in_flight_locked(const struct ol_queue *queue, uint64_t seq);
int ol_queue_is_save_pending_locked(const struct ol_queue *queue, uint64_t seq);
char *ol_queue_resolve_object(struct ol_db *db, const char *object);
int ol_queue_db_read_change(struct ol_db *db, const char *key, struct ol_change *change, int *unreadable_out);
int ol_queue_db_put_change(struct ol_batch *batch, const struct ol_change *change);
int ol_queue_db_put_u_record(struct ol_batch *batch, const char *uuid, const char *state_str, const char *to_uuid, int64_t wall_now);
int ol_queue_build_detail_json(const struct ol_outcome *outcome, unsigned attempts, int64_t wall_now, char **json_out);
void ol_queue_unlink_unused_payload(struct ol_db *db, const char *dir, const char *payload_name);
int ol_queue_commit_join_changes(struct ol_queue *queue, struct ol_change *earlier, const struct ol_change *later, uint64_t new_seq, int is_u8_or_u11, int64_t wall_now, int delete_later_q, const char *later_u_uuid);
int ol_queue_can_join_blocked_locked(struct ol_queue *queue, const struct ol_change *earlier);
struct ol_change *ol_queue_dup_change(const struct ol_change *src);
int64_t ol_queue_wall_now(void);
int64_t ol_queue_mono_now(void);

#endif
