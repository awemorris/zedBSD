/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Queue execution engine: dependency checks, pre-send verification, R1..R12
 * outcome state machine, S5 save-pending retries and U11 join-on-block
 * (queue.h).
 */

#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/words.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Retry backoff tables in seconds matching R8 and R10. */
#define RUN_R8_DELAYS_COUNT	4U
#define RUN_R10_DELAYS_COUNT	2U
#define RUN_MAX_CONFLICT_AGAIN	5U
#define RUN_MAX_R8_ATTEMPTS	5U
#define RUN_MAX_R10_ATTEMPTS	3U
#define RUN_MAX_WAITS_BAD	5U
#define RUN_WAITS_GONE_RETRY	3U
#define RUN_AUTO_RETRY_SEC	1800LL
#define RUN_KEYED_PROBE_AGE_SEC	3600LL

/*
 * What session_blocked holds while no change of the queue is sent: a wait
 * that ends at session_wait_until, or one that only ol_queue_wake ends
 * because the user has to act.
 */
#define RUN_BLOCK_UNTIL		1
#define RUN_BLOCK_FOR_WAKE	2

/*
 * The pause after a busy, failing or unreachable service named no time.  The
 * session, which does name one, grows its own waits, so this one stays as
 * it is.
 */
#define RUN_SESSION_PAUSE_MS	60000LL

/*
 * Per-ol_queue_run memory of waits dependencies that have not changed.
 */
struct run_wait_skip {
	uint64_t waiter_seq;
	uint64_t target_seq;
	uint64_t target_touched;
	unsigned target_state;
	char target_error[17];
};

/*
 * Per-invocation state shared across passes inside one ol_queue_run call.
 */
struct run_state {
	struct run_wait_skip *skips;
	size_t skip_count;
	size_t skip_cap;
};

static void run_state_clear(struct run_state *rs);
static int run_state_add_skip(struct run_state *rs, uint64_t waiter_seq, const struct ol_change *target);
static int run_state_should_skip_waits_locked(struct ol_queue *queue, const struct run_state *rs, uint64_t waiter_seq);
static void run_update_next_time(int64_t *next_time, int64_t candidate_mono);
static int run_session_blocked_locked(struct ol_queue *queue, int64_t mono_now, int64_t *next_time);
static void run_block_session_locked(struct ol_queue *queue, unsigned kind, int64_t retry_at);
static struct ol_seq_mem *run_get_seq_mem_locked(struct ol_queue *queue, uint64_t seq, int create);
static void run_drop_seq_mem_locked(struct ol_queue *queue, uint64_t seq);
static int run_add_in_flight_locked(struct ol_queue *queue, uint64_t seq, const char *resolved_obj);
static void run_remove_in_flight_locked(struct ol_queue *queue, uint64_t seq);
static void run_settle_clear(struct ol_settle *settle);
static struct ol_settle *run_dup_settle(const struct ol_settle *src);
static int run_add_save_pending_locked(struct ol_queue *queue, const struct ol_change *ch, const char *resolved_obj, const struct ol_settle *settle, int has_settle, int is_done, int write_item, uint64_t serial_before, const char *old_payload);
static int run_flush_save_pending(struct ol_queue *queue, int64_t mono_now, int64_t *next_time, int *again);
static int run_read_stream_gen(struct ol_db *db, const char *item_key, uint64_t *gen_out);
static int run_apply_settle_to_batch(struct ol_db *db, struct ol_queue *queue, struct ol_batch *batch, const struct ol_settle *settle, uint64_t serial_before, const char *resolved_obj, int *again);
static int run_check_after_state(struct ol_db *db, const struct ol_change *ch, int *waiting_out, int *broken_out);
static int run_is_op_apart_blocked_locked(struct ol_queue *queue, unsigned op, int64_t mono_now, int64_t *until_out);
static void run_set_apart_locked(struct ol_queue *queue, unsigned op, int64_t mono_now, int64_t retry_at, const char *word);
static void run_clear_apart_locked(struct ol_queue *queue, unsigned op);
static int run_pick_candidate(struct ol_queue *queue, struct run_state *rs, int64_t wall_now, int64_t mono_now, int64_t *next_time, struct ol_change *cand_out, char **resolved_out, int *again);
static int run_commit_or_save_pending(struct ol_queue *queue, const struct ol_change *ch, const char *resolved_obj, const struct ol_settle *settle, int has_settle, int is_done, int write_item, uint64_t serial_before, const char *old_payload, int64_t mono_now, int64_t *next_time, int *again);
static int run_try_u11_join(struct ol_queue *queue, struct ol_change *ch, const char *resolved_obj, const char *prospective_word, int64_t wall_now, int *joined_out);
static int run_handle_r1_done(struct ol_queue *queue, struct ol_change *ch, const char *resolved_obj, const struct ol_settle *settle, uint64_t serial_before, const char *old_payload, int64_t mono_now, int64_t *next_time, int *again);
static int run_handle_r9_refused(struct ol_queue *queue, struct ol_change *ch, const char *resolved_obj, const struct ol_outcome *outcome, const char *fallback_word, int64_t wall_now, int64_t mono_now, int64_t *next_time, int *again);
static int run_handle_outcome(struct ol_queue *queue, struct ol_change *ch, const char *resolved_obj, struct ol_settle *settle, struct ol_outcome *outcome, uint64_t serial_before, const char *old_payload, int64_t mono_now, int64_t *next_time, int *again, int *stop_run);
static int run_process_one(struct ol_queue *queue, struct ol_change *ch, const char *resolved_obj, struct ol_cancel *cancel, int64_t mono_now, int64_t *next_time, int *again, int *stop_run);

/*
 * Executes ready queued changes until none remain, a session-wide wait stops
 * the run, or cancellation/I/O error interrupts processing.  Several threads
 * may call ol_queue_run concurrently on the same queue.
 */
int
ol_queue_run(
	struct ol_queue *queue,
	struct ol_cancel *cancel,
	int64_t *next_time,
	int *again)
{
	struct run_state rs;
	int64_t local_next;
	int local_again;
	int error;

	/* Clears output parameters before validating arguments. */
	if (next_time != NULL)
		*next_time = 0;
	if (again != NULL)
		*again = 0;
	if (queue == NULL)
		return EINVAL;
	if (queue->has_ops == 0)
		return EROFS;

	memset(&rs, 0, sizeof(rs));
	local_next = 0;
	local_again = 0;

	/* Loops until no eligible candidate remains or a session stop fires. */
	for (;;) {
		int64_t mono_now;
		int64_t wall_now;
		struct ol_change cand;
		char *resolved_obj;
		int stop_run;
		int found;

		if (cancel != NULL && ol_cancel_is_set(cancel) != 0)
			break;

		mono_now = ol_queue_mono_now();
		error = run_flush_save_pending(queue, mono_now, &local_next, &local_again);
		if (error != 0) {
			run_state_clear(&rs);
			if (next_time != NULL)
				*next_time = local_next;
			if (again != NULL)
				*again = local_again;
			return error;
		}

		/* Stops immediately if the session is globally paused until wake/deadline. */
		ol_queue_lock(queue);
		if (run_session_blocked_locked(queue, mono_now, &local_next) != 0) {
			ol_queue_unlock(queue);
			break;
		}
		ol_queue_unlock(queue);

		wall_now = ol_queue_wall_now();
		mono_now = ol_queue_mono_now();
		memset(&cand, 0, sizeof(cand));
		resolved_obj = NULL;
		found = run_pick_candidate(queue, &rs, wall_now, mono_now, &local_next, &cand, &resolved_obj, &local_again);
		if (found < 0) {
			error = -found;
			run_state_clear(&rs);
			if (next_time != NULL)
				*next_time = local_next;
			if (again != NULL)
				*again = local_again;
			return error;
		}
		if (found == 0)
			break;

		stop_run = 0;
		error = run_process_one(queue, &cand, resolved_obj, cancel, mono_now, &local_next, &local_again, &stop_run);
		ol_change_clear(&cand);
		free(resolved_obj);
		if (error != 0) {
			run_state_clear(&rs);
			if (next_time != NULL)
				*next_time = local_next;
			if (again != NULL)
				*again = local_again;
			return error;
		}
		if (stop_run != 0)
			break;
	}

	run_state_clear(&rs);
	if (next_time != NULL)
		*next_time = local_next;
	if (again != NULL)
		*again = local_again;

	/* Succeeded: all runnable changes have been processed. */
	return 0;
}

static void
run_state_clear(
	struct run_state *rs)
{
	free(rs->skips);
	memset(rs, 0, sizeof(*rs));
}

static int
run_state_add_skip(
	struct run_state *rs,
	uint64_t waiter_seq,
	const struct ol_change *target)
{
	size_t i;

	for (i = 0U; i < rs->skip_count; i++) {
		if (rs->skips[i].waiter_seq == waiter_seq) {
			rs->skips[i].target_seq = target->seq;
			rs->skips[i].target_touched = target->touched;
			rs->skips[i].target_state = target->state;
			(void)snprintf(rs->skips[i].target_error, sizeof(rs->skips[i].target_error), "%s", target->error);
			return 0;
		}
	}

	if (rs->skip_count == rs->skip_cap) {
		size_t new_cap;
		struct run_wait_skip *grown;

		new_cap = (rs->skip_cap == 0U) ? 16U : rs->skip_cap * 2U;
		grown = realloc(rs->skips, new_cap * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		rs->skips = grown;
		rs->skip_cap = new_cap;
	}

	rs->skips[rs->skip_count].waiter_seq = waiter_seq;
	rs->skips[rs->skip_count].target_seq = target->seq;
	rs->skips[rs->skip_count].target_touched = target->touched;
	rs->skips[rs->skip_count].target_state = target->state;
	(void)snprintf(rs->skips[rs->skip_count].target_error, sizeof(rs->skips[rs->skip_count].target_error), "%s", target->error);
	rs->skip_count++;
	return 0;
}

static int
run_state_should_skip_waits_locked(
	struct ol_queue *queue,
	const struct run_state *rs,
	uint64_t waiter_seq)
{
	size_t i;
	char tkey[OL_DB_KEY_MAX + 1U];
	struct ol_change tch;
	int unreadable;
	int skip;

	for (i = 0U; i < rs->skip_count; i++) {
		if (rs->skips[i].waiter_seq != waiter_seq)
			continue;

		(void)snprintf(tkey, sizeof(tkey), "q/%020llu", (unsigned long long)rs->skips[i].target_seq);
		memset(&tch, 0, sizeof(tch));
		unreadable = 0;
		if (ol_queue_db_read_change(queue->db, tkey, &tch, &unreadable) != 0)
			return 0;
		if (unreadable != 0) {
			ol_change_clear(&tch);
			return 0;
		}
		skip = (tch.touched == rs->skips[i].target_touched &&
			tch.state == rs->skips[i].target_state &&
			strcmp(tch.error, rs->skips[i].target_error) == 0);
		ol_change_clear(&tch);
		return skip;
	}
	return 0;
}

static void
run_update_next_time(
	int64_t *next_time,
	int64_t candidate_mono)
{
	if (next_time == NULL || candidate_mono <= 0)
		return;
	if (*next_time == 0 || candidate_mono < *next_time)
		*next_time = candidate_mono;
}

/*
 * Reports whether the whole session still waits, ending a wait whose time has
 * come.  A wait that goes on puts its end, if it has one, into next_time.
 */
static int
run_session_blocked_locked(
	struct ol_queue *queue,
	int64_t mono_now,
	int64_t *next_time)
{
	if (queue->session_blocked == 0)
		return 0;

	/* A time that has come is forgotten, so it is never reported again. */
	if (queue->session_blocked == RUN_BLOCK_UNTIL && queue->session_wait_until <= mono_now) {
		queue->session_blocked = 0;
		queue->session_wait_until = 0;
		return 0;
	}

	run_update_next_time(next_time, queue->session_wait_until);
	return 1;
}

/*
 * Holds back the whole queue after a failure that every change would meet.
 */
static void
run_block_session_locked(
	struct ol_queue *queue,
	unsigned kind,
	int64_t retry_at)
{
	int64_t until;

	/* Signing in and allowing are the user's: no time ends such a wait. */
	if (kind == OL_SIGN_IN || kind == OL_DENIED) {
		queue->session_blocked = RUN_BLOCK_FOR_WAKE;
		queue->session_wait_until = 0;
		return;
	}

	/* Another thread may have found that the user is needed already. */
	if (queue->session_blocked == RUN_BLOCK_FOR_WAKE)
		return;

	until = retry_at;
	if (until <= 0)
		until = ol_queue_mono_now() + RUN_SESSION_PAUSE_MS;
	queue->session_blocked = RUN_BLOCK_UNTIL;
	if (until > queue->session_wait_until)
		queue->session_wait_until = until;
}

static struct ol_seq_mem *
run_get_seq_mem_locked(
	struct ol_queue *queue,
	uint64_t seq,
	int create)
{
	size_t i;
	struct ol_seq_mem *grown;
	size_t new_cap;

	for (i = 0U; i < queue->seq_mem_count; i++) {
		if (queue->seq_mem[i].seq == seq)
			return &queue->seq_mem[i];
	}
	if (create == 0)
		return NULL;

	if (queue->seq_mem_count == queue->seq_mem_cap) {
		new_cap = (queue->seq_mem_cap == 0U) ? 16U : queue->seq_mem_cap * 2U;
		grown = realloc(queue->seq_mem, new_cap * sizeof(*grown));
		if (grown == NULL)
			return NULL;
		queue->seq_mem = grown;
		queue->seq_mem_cap = new_cap;
	}
	memset(&queue->seq_mem[queue->seq_mem_count], 0, sizeof(queue->seq_mem[0]));
	queue->seq_mem[queue->seq_mem_count].seq = seq;
	return &queue->seq_mem[queue->seq_mem_count++];
}

static void
run_drop_seq_mem_locked(
	struct ol_queue *queue,
	uint64_t seq)
{
	size_t i;

	for (i = 0U; i < queue->seq_mem_count; i++) {
		if (queue->seq_mem[i].seq == seq) {
			queue->seq_mem[i] = queue->seq_mem[queue->seq_mem_count - 1U];
			queue->seq_mem_count--;
			return;
		}
	}
}

static int
run_add_in_flight_locked(
	struct ol_queue *queue,
	uint64_t seq,
	const char *resolved_obj)
{
	char *copy;

	copy = strdup(resolved_obj != NULL ? resolved_obj : "");
	if (copy == NULL)
		return ENOMEM;
	if (queue->in_flight_count == queue->in_flight_cap) {
		size_t new_cap;
		struct ol_in_flight_entry *grown;

		new_cap = (queue->in_flight_cap == 0U) ? 16U : queue->in_flight_cap * 2U;
		grown = realloc(queue->in_flight, new_cap * sizeof(*grown));
		if (grown == NULL) {
			free(copy);
			return ENOMEM;
		}
		queue->in_flight = grown;
		queue->in_flight_cap = new_cap;
	}
	queue->in_flight[queue->in_flight_count].seq = seq;
	queue->in_flight[queue->in_flight_count].resolved_object = copy;
	queue->in_flight_count++;
	return 0;
}

static void
run_remove_in_flight_locked(
	struct ol_queue *queue,
	uint64_t seq)
{
	size_t i;

	for (i = 0U; i < queue->in_flight_count; i++) {
		if (queue->in_flight[i].seq == seq) {
			free(queue->in_flight[i].resolved_object);
			queue->in_flight[i] = queue->in_flight[queue->in_flight_count - 1U];
			queue->in_flight_count--;
			break;
		}
	}
	if (queue->in_flight_count == 0U) {
		for (i = 0U; i < queue->page_touched_count; i++)
			free(queue->page_touched[i].key);
		queue->page_touched_count = 0U;
	}
}

static void
run_settle_clear(
	struct ol_settle *settle)
{
	if (settle == NULL)
		return;
	free(settle->key);
	free(settle->value);
	memset(settle, 0, sizeof(*settle));
}

static struct ol_settle *
run_dup_settle(
	const struct ol_settle *src)
{
	struct ol_settle *dst;

	if (src == NULL)
		return NULL;
	dst = calloc(1U, sizeof(*dst));
	if (dst == NULL)
		return NULL;
	dst->gone = src->gone;
	dst->length = src->length;
	if (src->key != NULL) {
		dst->key = strdup(src->key);
		if (dst->key == NULL) {
			free(dst);
			return NULL;
		}
	}
	if (src->length > 0U && src->value != NULL) {
		dst->value = malloc(src->length);
		if (dst->value == NULL) {
			free(dst->key);
			free(dst);
			return NULL;
		}
		memcpy(dst->value, src->value, src->length);
	}
	return dst;
}

static int
run_add_save_pending_locked(
	struct ol_queue *queue,
	const struct ol_change *ch,
	const char *resolved_obj,
	const struct ol_settle *settle,
	int has_settle,
	int is_done,
	int write_item,
	uint64_t serial_before,
	const char *old_payload)
{
	struct ol_save_pending_entry ent;
	size_t i;

	memset(&ent, 0, sizeof(ent));
	ent.seq = ch->seq;
	ent.resolved_object = strdup(resolved_obj != NULL ? resolved_obj : "");
	ent.change = ol_queue_dup_change(ch);
	if (has_settle != 0 && settle != NULL)
		ent.settle = run_dup_settle(settle);
	ent.has_settle = has_settle;
	ent.is_done = is_done;
	ent.write_item = write_item;
	ent.serial_before = serial_before;
	if (old_payload != NULL && old_payload[0] != '\0')
		ent.old_payload_unlink = strdup(old_payload);
	ent.retry_mono_ms = ol_queue_mono_now() + OL_SAVE_PENDING_RETRY_MS;

	if (ent.resolved_object == NULL || ent.change == NULL ||
	    (has_settle != 0 && settle != NULL && ent.settle == NULL) ||
	    (old_payload != NULL && old_payload[0] != '\0' && ent.old_payload_unlink == NULL)) {
		free(ent.resolved_object);
		ol_change_clear(ent.change);
		free(ent.change);
		if (ent.settle != NULL) {
			run_settle_clear(ent.settle);
			free(ent.settle);
		}
		free(ent.old_payload_unlink);
		return ENOMEM;
	}

	/* Replaces any existing save_pending slot for the same seq. */
	for (i = 0U; i < queue->save_pending_count; i++) {
		if (queue->save_pending[i].seq == ch->seq) {
			free(queue->save_pending[i].resolved_object);
			ol_change_clear(queue->save_pending[i].change);
			free(queue->save_pending[i].change);
			if (queue->save_pending[i].settle != NULL) {
				run_settle_clear(queue->save_pending[i].settle);
				free(queue->save_pending[i].settle);
			}
			free(queue->save_pending[i].old_payload_unlink);
			queue->save_pending[i] = ent;
			return 0;
		}
	}

	if (queue->save_pending_count == queue->save_pending_cap) {
		size_t new_cap;
		struct ol_save_pending_entry *grown;

		new_cap = (queue->save_pending_cap == 0U) ? 8U : queue->save_pending_cap * 2U;
		grown = realloc(queue->save_pending, new_cap * sizeof(*grown));
		if (grown == NULL) {
			free(ent.resolved_object);
			ol_change_clear(ent.change);
			free(ent.change);
			if (ent.settle != NULL) {
				run_settle_clear(ent.settle);
				free(ent.settle);
			}
			free(ent.old_payload_unlink);
			return ENOMEM;
		}
		queue->save_pending = grown;
		queue->save_pending_cap = new_cap;
	}

	queue->save_pending[queue->save_pending_count++] = ent;
	return 0;
}

static int
run_read_stream_gen(
	struct ol_db *db,
	const char *item_key,
	uint64_t *gen_out)
{
	const char *p;
	const char *slash;
	size_t slen;
	char mark_key[OL_DB_KEY_MAX + 1U];
	void *raw;
	size_t raw_len;
	struct mj_value *root;
	int64_t num;
	int err;

	*gen_out = 1U;
	if (item_key == NULL || strncmp(item_key, "i/", 2) != 0)
		return 0;
	p = item_key + 2;
	slash = strchr(p, '/');
	if (slash == NULL || slash == p)
		return 0;
	slen = (size_t)(slash - p);
	if (2U + slen >= sizeof(mark_key))
		return 0;
	memcpy(mark_key, "m/", 2U);
	memcpy(mark_key + 2U, p, slen);
	mark_key[2U + slen] = '\0';

	raw = NULL;
	raw_len = 0U;
	err = ol_db_get(db, mark_key, &raw, &raw_len);
	if (err == 0) {
		root = NULL;
		if (ol_json_parse(raw, raw_len, &root) == 0) {
			if (root->type == MJ_OBJECT && ol_json_integer(root, "generation", &num) == 0 && num > 0)
				*gen_out = (uint64_t)num;
			mj_free(root);
		}
		free(raw);
		return 0;
	}

	raw = NULL;
	raw_len = 0U;
	if (ol_db_get(db, item_key, &raw, &raw_len) == 0) {
		char tag;
		uint64_t igen;

		if (ol_sync_parse_item_head((const unsigned char *)raw, raw_len, &tag, &igen) == 0 && igen > 0U)
			*gen_out = igen;
		free(raw);
	}
	return 0;
}

static int
run_apply_settle_to_batch(
	struct ol_db *db,
	struct ol_queue *queue,
	struct ol_batch *batch,
	const struct ol_settle *settle,
	uint64_t serial_before,
	const char *resolved_obj,
	int *again)
{
	int touched;
	uint64_t gen;
	int error;

	if (settle == NULL || settle->key == NULL || settle->key[0] == '\0')
		return 0;

	/* S9: skips writing the item if a sync page touched it after serial_before. */
	touched = ol_queue_was_page_touched_after_locked(queue, settle->key, serial_before);
	if (touched == 0 && resolved_obj != NULL && strcmp(resolved_obj, settle->key) != 0)
		touched = ol_queue_was_page_touched_after_locked(queue, resolved_obj, serial_before);
	if (touched != 0) {
		if (again != NULL)
			*again = 1;
		return 0;
	}

	if (settle->gone != 0) {
		error = ol_batch_delete(batch, settle->key);
		return error;
	}

	gen = 1U;
	(void)run_read_stream_gen(db, settle->key, &gen);
	{
		unsigned char *val_buf;
		size_t val_len;

		val_buf = NULL;
		val_len = 0U;
		error = ol_sync_format_item('L', gen, settle->value, settle->length, &val_buf, &val_len);
		if (error == 0) {
			error = ol_batch_put(batch, settle->key, val_buf, val_len);
			free(val_buf);
		}
		return error;
	}
}

static int
run_commit_entry_locked(
	struct ol_queue *queue,
	const struct ol_change *ch,
	const char *resolved_obj,
	const struct ol_settle *settle,
	int has_settle,
	int is_done,
	int write_item,
	uint64_t serial_before,
	const char *old_payload,
	int *again)
{
	struct ol_batch *batch;
	int64_t wall_now;
	size_t name_length;
	int is_new;
	int error;

	error = ol_batch_new(&batch);
	if (error != 0)
		return error;

	wall_now = ol_queue_wall_now();

	if (is_done != 0) {
		char qkey[OL_DB_KEY_MAX + 1U];
		char kkey[OL_DB_KEY_MAX + 1U];

		if (write_item != 0 && has_settle != 0 && settle != NULL && settle->key != NULL && settle->key[0] != '\0') {
			error = run_apply_settle_to_batch(queue->db, queue, batch, settle, serial_before, resolved_obj, again);
		} else if ((settle == NULL || settle->key == NULL || settle->key[0] == '\0') &&
		    resolved_obj != NULL && resolved_obj[0] != '\0') {
			/* Removes an 'X' placeholder when the last pending change finishes with key NULL. */
			char cursor[OL_DB_KEY_MAX + 1U];
			int has_cursor;
			int other_uses;

			other_uses = 0;
			has_cursor = 0;
			for (;;) {
				char oqk[OL_DB_KEY_MAX + 1U];
				struct ol_change och;
				int unreadable;
				char *ores;

				if (ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, oqk, sizeof(oqk)) != 0)
					break;
				(void)snprintf(cursor, sizeof(cursor), "%s", oqk);
				has_cursor = 1;
				memset(&och, 0, sizeof(och));
				unreadable = 0;
				if (ol_queue_db_read_change(queue->db, oqk, &och, &unreadable) == 0 && unreadable == 0) {
					if (och.seq != ch->seq && och.object != NULL && och.object[0] != '\0') {
						ores = ol_queue_resolve_object(queue->db, och.object);
						if (ores != NULL) {
							if (strcmp(ores, resolved_obj) == 0)
								other_uses = 1;
							free(ores);
						}
					}
				}
				ol_change_clear(&och);
				if (other_uses != 0)
					break;
			}
			if (other_uses == 0) {
				void *ival;
				size_t ilen;
				int igone;

				ival = NULL;
				ilen = 0U;
				igone = 0;
				if (ol_item_get(queue->db, resolved_obj, &ival, &ilen, &igone) == 0) {
					if (igone != 0)
						error = ol_batch_delete(batch, resolved_obj);
					free(ival);
				}
			}
		}

		if (error == 0) {
			(void)snprintf(qkey, sizeof(qkey), "q/%020llu", (unsigned long long)ch->seq);
			error = ol_batch_delete(batch, qkey);
		}
		if (error == 0) {
			(void)snprintf(kkey, sizeof(kkey), "k/send/%s", ch->uuid);
			error = ol_batch_delete(batch, kkey);
		}
		if (error == 0)
			error = ol_queue_db_put_u_record(batch, ch->uuid, "done", NULL, wall_now);
		/* Remembers what a temporary name became, for the changes that follow. */
		is_new = ol_object_is_new(ch->object);
		if (error == 0 && is_new != 0 && settle != NULL && settle->key != NULL && settle->key[0] != '\0') {
			char akey[OL_DB_KEY_MAX + 1U];

			/* A name too long for a key is not remembered, as it is not looked up. */
			name_length = strlen(ch->object);
			if (name_length + 3U <= OL_DB_KEY_MAX) {
				(void)snprintf(akey, sizeof(akey), "a/%s", ch->object);
				error = ol_batch_put(batch, akey, settle->key, strlen(settle->key));
			}
		}
	} else {
		error = ol_queue_db_put_change(batch, ch);
		if (error == 0 && write_item != 0 && has_settle != 0 && settle != NULL &&
		    settle->key != NULL && settle->key[0] != '\0') {
			error = run_apply_settle_to_batch(queue->db, queue, batch, settle, serial_before, resolved_obj, again);
		}
	}

	if (error == 0) {
		OL_STOP("run_before_result_commit");
		error = ol_db_commit(queue->db, batch);
		OL_STOP("run_after_result_commit");
	}
	ol_batch_free(batch);

	if (error != 0)
		return error;

	if (is_done != 0) {
		uint64_t commit_serial;

		commit_serial = ol_db_serial(queue->db);
		if (settle != NULL && settle->key != NULL && settle->key[0] != '\0')
			ol_queue_record_settled_locked(queue, settle->key, commit_serial);
		else if (resolved_obj != NULL && resolved_obj[0] != '\0')
			ol_queue_record_settled_locked(queue, resolved_obj, commit_serial);

		if (ch->payload != NULL && ch->payload[0] != '\0')
			ol_queue_unlink_unused_payload(queue->db, queue->dir, ch->payload);
		run_drop_seq_mem_locked(queue, ch->seq);
	}
	if (old_payload != NULL && old_payload[0] != '\0')
		ol_queue_unlink_unused_payload(queue->db, queue->dir, old_payload);

	queue->state_epoch++;
	ol_queue_note_db_commit_locked(queue);
	return 0;
}

static int
run_flush_save_pending(
	struct ol_queue *queue,
	int64_t mono_now,
	int64_t *next_time,
	int *again)
{
	int error;

	ol_queue_lock(queue);
	error = 0;

	for (;;) {
		size_t i;
		int did_work;
		int force_all;

		force_all = queue->save_pending_dirty;
		queue->save_pending_dirty = 0;
		did_work = 0;

		for (i = 0U; i < queue->save_pending_count; i++) {
			struct ol_save_pending_entry *sp;
			int err;

			sp = &queue->save_pending[i];
			if (force_all == 0 && mono_now < sp->retry_mono_ms) {
				run_update_next_time(next_time, sp->retry_mono_ms);
				continue;
			}

			err = run_commit_entry_locked(queue,
						      sp->change,
						      sp->resolved_object,
						      sp->settle,
						      sp->has_settle,
						      sp->is_done,
						      sp->write_item,
						      sp->serial_before,
						      sp->old_payload_unlink,
						      again);
			if (err == 0) {
				uint64_t sp_seq;

				sp_seq = sp->seq;
				free(sp->resolved_object);
				ol_change_clear(sp->change);
				free(sp->change);
				if (sp->settle != NULL) {
					run_settle_clear(sp->settle);
					free(sp->settle);
				}
				free(sp->old_payload_unlink);
				queue->save_pending[i] = queue->save_pending[queue->save_pending_count - 1U];
				queue->save_pending_count--;
				run_remove_in_flight_locked(queue, sp_seq);
				did_work = 1;
				break;
			}
			if (err == EIO) {
				error = EIO;
				break;
			}
			sp->retry_mono_ms = mono_now + OL_SAVE_PENDING_RETRY_MS;
			run_update_next_time(next_time, sp->retry_mono_ms);
		}

		if (error != 0)
			break;
		if (did_work == 0 && queue->save_pending_dirty == 0)
			break;
	}

	ol_queue_unlock(queue);
	return error;
}

static int
run_commit_or_save_pending(
	struct ol_queue *queue,
	const struct ol_change *ch,
	const char *resolved_obj,
	const struct ol_settle *settle,
	int has_settle,
	int is_done,
	int write_item,
	uint64_t serial_before,
	const char *old_payload,
	int64_t mono_now,
	int64_t *next_time,
	int *again)
{
	int error;

	ol_queue_lock(queue);
	error = run_commit_entry_locked(queue, ch, resolved_obj, settle, has_settle, is_done, write_item, serial_before, old_payload, again);
	if (error == 0) {
		run_remove_in_flight_locked(queue, ch->seq);
		ol_queue_unlock(queue);
		return 0;
	}
	if (error == EIO) {
		run_remove_in_flight_locked(queue, ch->seq);
		ol_queue_unlock(queue);
		return EIO;
	}

	/* S5: keeps result in memory as save-pending and leaves disk unchanged. */
	error = run_add_save_pending_locked(queue, ch, resolved_obj, settle, has_settle, is_done, write_item, serial_before, old_payload);
	if (error == 0) {
		run_update_next_time(next_time, mono_now + OL_SAVE_PENDING_RETRY_MS);
	} else {
		run_remove_in_flight_locked(queue, ch->seq);
	}
	ol_queue_unlock(queue);
	return error;
}

static int
run_check_after_state(
	struct ol_db *db,
	const struct ol_change *ch,
	int *waiting_out,
	int *broken_out)
{
	size_t a;

	*waiting_out = 0;
	*broken_out = 0;

	for (a = 0U; a < 4U; a++) {
		char cur[37];
		unsigned hops;
		int settled;

		if (ch->after[a][0] == '\0')
			continue;

		(void)snprintf(cur, sizeof(cur), "%s", ch->after[a]);
		settled = 0;
		for (hops = 0U; hops <= 8U; hops++) {
			char ukey[OL_DB_KEY_MAX + 1U];
			void *raw;
			size_t raw_len;
			struct mj_value *root;
			const char *st;
			const char *to;
			int err;

			(void)snprintf(ukey, sizeof(ukey), "u/%s", cur);
			raw = NULL;
			raw_len = 0U;
			err = ol_db_get(db, ukey, &raw, &raw_len);
			if (err == ENOENT) {
				*broken_out = 1;
				return 0;
			}
			if (err != 0)
				return err;

			root = NULL;
			err = ol_json_parse(raw, raw_len, &root);
			free(raw);
			if (err != 0 || root->type != MJ_OBJECT) {
				mj_free(root);
				*broken_out = 1;
				return 0;
			}

			st = ol_json_text(root, "state");
			to = ol_json_text(root, "to");
			if (st != NULL && strcmp(st, "done") == 0) {
				mj_free(root);
				settled = 1;
				break;
			}
			if (st != NULL && strcmp(st, "queued") == 0) {
				mj_free(root);
				*waiting_out = 1;
				return 0;
			}
			if (st != NULL && strcmp(st, "joined") == 0 && to != NULL && to[0] != '\0') {
				(void)snprintf(cur, sizeof(cur), "%s", to);
				mj_free(root);
				continue;
			}
			mj_free(root);
			*broken_out = 1;
			return 0;
		}
		if (settled == 0) {
			*broken_out = 1;
			return 0;
		}
	}
	return 0;
}

static int
run_is_op_apart_blocked_locked(
	struct ol_queue *queue,
	unsigned op,
	int64_t mono_now,
	int64_t *until_out)
{
	size_t i;

	for (i = 0U; i < queue->apart_count; i++) {
		if (queue->apart_waits[i].op == op) {
			if (mono_now < queue->apart_waits[i].until_mono) {
				*until_out = queue->apart_waits[i].until_mono;
				return 1;
			}
			queue->apart_waits[i] = queue->apart_waits[queue->apart_count - 1U];
			queue->apart_count--;
			return 0;
		}
	}
	return 0;
}

static void
run_set_apart_locked(
	struct ol_queue *queue,
	unsigned op,
	int64_t mono_now,
	int64_t retry_at,
	const char *word)
{
	int64_t until;
	size_t i;
	struct ol_apart_entry *grown;
	size_t new_cap;

	if (retry_at <= mono_now)
		until = mono_now + OL_APART_MIN_MS;
	else if (retry_at - mono_now > OL_APART_MAX_MS)
		until = mono_now + OL_APART_MAX_MS;
	else
		until = retry_at;

	for (i = 0U; i < queue->apart_count; i++) {
		if (queue->apart_waits[i].op == op) {
			if (until > queue->apart_waits[i].until_mono)
				queue->apart_waits[i].until_mono = until;
			if (word != NULL && word[0] != '\0')
				(void)snprintf(queue->apart_waits[i].word, sizeof(queue->apart_waits[i].word), "%s", word);
			return;
		}
	}

	if (queue->apart_count == queue->apart_cap) {
		new_cap = (queue->apart_cap == 0U) ? 8U : queue->apart_cap * 2U;
		grown = realloc(queue->apart_waits, new_cap * sizeof(*grown));
		if (grown == NULL)
			return;
		queue->apart_waits = grown;
		queue->apart_cap = new_cap;
	}
	queue->apart_waits[queue->apart_count].op = op;
	queue->apart_waits[queue->apart_count].until_mono = until;
	(void)snprintf(queue->apart_waits[queue->apart_count].word,
		       sizeof(queue->apart_waits[queue->apart_count].word),
		       "%s",
		       (word != NULL && word[0] != '\0') ? word : "service");
	queue->apart_count++;
}

static void
run_clear_apart_locked(
	struct ol_queue *queue,
	unsigned op)
{
	size_t i;

	for (i = 0U; i < queue->apart_count; i++) {
		if (queue->apart_waits[i].op == op) {
			queue->apart_waits[i] = queue->apart_waits[queue->apart_count - 1U];
			queue->apart_count--;
			return;
		}
	}
}

static int
run_pick_candidate(
	struct ol_queue *queue,
	struct run_state *rs,
	int64_t wall_now,
	int64_t mono_now,
	int64_t *next_time,
	struct ol_change *cand_out,
	char **resolved_out,
	int *again)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	char **seen_objs;
	size_t seen_count;
	size_t seen_cap;
	int found;
	int error;

	*resolved_out = NULL;
	seen_objs = NULL;
	seen_count = 0U;
	seen_cap = 0U;
	found = 0;
	has_cursor = 0;
	error = 0;

	ol_queue_lock(queue);

	for (;;) {
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change ch;
		int unreadable;
		char *resolved;
		int obj_seen;
		size_t i;
		int auto_ready;
		int after_wait;
		int after_broken;
		struct ol_seq_mem *sm;
		int64_t apart_until;

		if (run_session_blocked_locked(queue, mono_now, next_time) != 0)
			break;

		error = ol_db_next(queue->db, "q/", has_cursor != 0 ? cursor : NULL, qkey, sizeof(qkey));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(cursor, sizeof(cursor), "%s", qkey);
		has_cursor = 1;

		memset(&ch, 0, sizeof(ch));
		unreadable = 0;
		error = ol_queue_db_read_change(queue->db, qkey, &ch, &unreadable);
		if (error != 0)
			break;
		if (unreadable != 0 || ch.object == NULL || ch.object[0] == '\0') {
			ol_change_clear(&ch);
			continue;
		}

		resolved = ol_queue_resolve_object(queue->db, ch.object);
		if (resolved == NULL) {
			ol_change_clear(&ch);
			error = ENOMEM;
			break;
		}

		/* Enforces strict per-object ordering across all states and threads. */
		obj_seen = 0;
		for (i = 0U; i < seen_count; i++) {
			if (strcmp(seen_objs[i], resolved) == 0) {
				obj_seen = 1;
				break;
			}
		}
		if (obj_seen == 0) {
			if (seen_count == seen_cap) {
				size_t new_cap;
				char **grown;

				new_cap = (seen_cap == 0U) ? 16U : seen_cap * 2U;
				grown = realloc(seen_objs, new_cap * sizeof(*grown));
				if (grown == NULL) {
					free(resolved);
					ol_change_clear(&ch);
					error = ENOMEM;
					break;
				}
				seen_objs = grown;
				seen_cap = new_cap;
			}
			seen_objs[seen_count++] = strdup(resolved);
			if (seen_objs[seen_count - 1U] == NULL) {
				seen_count--;
				free(resolved);
				ol_change_clear(&ch);
				error = ENOMEM;
				break;
			}
		}

		if (obj_seen != 0 || ol_queue_is_in_flight_locked(queue, ch.seq) != 0) {
			free(resolved);
			ol_change_clear(&ch);
			continue;
		}

		auto_ready = 0;
		if (ch.state == OL_CHANGE_SENDING) {
			free(resolved);
			ol_change_clear(&ch);
			continue;
		} else if (ch.state == OL_CHANGE_BLOCKED) {
			const struct ol_word *w;

			w = ol_word_find(ch.error);
			if ((w->flags & OL_WORD_AUTO) != 0U) {
				int64_t ready_wall;

				ready_wall = ol_time_read_ahead(ch.next_time, wall_now, OL_WALL_NEXT_AHEAD_MAX);
				if (wall_now >= ready_wall) {
					auto_ready = 1;
				} else {
					run_update_next_time(next_time, mono_now + (ready_wall - wall_now) * 1000LL);
				}
			}
			if (auto_ready == 0) {
				free(resolved);
				ol_change_clear(&ch);
				continue;
			}
		}

		/* Checks persisted next_time (clamped against future clock jumps). */
		if (ch.state == OL_CHANGE_WAITING && ch.next_time > 0) {
			int64_t ready_wall;

			ready_wall = ol_time_read_ahead(ch.next_time, wall_now, OL_WALL_NEXT_AHEAD_MAX);
			if (wall_now < ready_wall) {
				run_update_next_time(next_time, mono_now + (ready_wall - wall_now) * 1000LL);
				free(resolved);
				ol_change_clear(&ch);
				continue;
			}
		}

		/* Checks volatile probe-later and waits-error retry timers. */
		sm = run_get_seq_mem_locked(queue, ch.seq, 0);
		if (sm != NULL) {
			if (sm->probe_next_mono > 0 && mono_now < sm->probe_next_mono) {
				run_update_next_time(next_time, sm->probe_next_mono);
				free(resolved);
				ol_change_clear(&ch);
				continue;
			}
			if (sm->waits_next_mono > 0 && mono_now < sm->waits_next_mono) {
				run_update_next_time(next_time, sm->waits_next_mono);
				free(resolved);
				ol_change_clear(&ch);
				continue;
			}
		}

		/* Checks R7 FULL pause for payload-bearing changes. */
		if (ch.payload != NULL && ch.payload[0] != '\0' && queue->full_until_mono > mono_now) {
			run_update_next_time(next_time, queue->full_until_mono);
			free(resolved);
			ol_change_clear(&ch);
			continue;
		}

		/* Checks R6a per-op pause. */
		apart_until = 0;
		if (run_is_op_apart_blocked_locked(queue, ch.op, mono_now, &apart_until) != 0) {
			run_update_next_time(next_time, apart_until);
			free(resolved);
			ol_change_clear(&ch);
			continue;
		}

		/* Checks A1..A4 dependencies. */
		after_wait = 0;
		after_broken = 0;
		error = run_check_after_state(queue->db, &ch, &after_wait, &after_broken);
		if (error != 0) {
			free(resolved);
			ol_change_clear(&ch);
			break;
		}
		if (after_broken != 0) {
			struct ol_batch *nbatch;

			ch.state = OL_CHANGE_BLOCKED;
			ch.twice = 0;
			ch.next_time = 0;
			(void)snprintf(ch.error, sizeof(ch.error), "needs");
			error = ol_batch_new(&nbatch);
			if (error == 0) {
				error = ol_queue_db_put_change(nbatch, &ch);
				if (error == 0)
					error = ol_db_commit(queue->db, nbatch);
				ol_batch_free(nbatch);
			}
			if (error == 0) {
				queue->state_epoch++;
				ol_queue_note_db_commit_locked(queue);
			}
			free(resolved);
			ol_change_clear(&ch);
			if (error != 0)
				break;
			continue;
		}
		if (after_wait != 0) {
			free(resolved);
			ol_change_clear(&ch);
			continue;
		}

		/* Checks cached per-run waits skip before unlocking to call ops->waits. */
		if (queue->ops.waits != NULL && run_state_should_skip_waits_locked(queue, rs, ch.seq) != 0) {
			free(resolved);
			ol_change_clear(&ch);
			continue;
		}

		/* Consults ops->waits outside queue->lock when provided. */
		if (queue->ops.waits != NULL) {
			unsigned tries;
			uint64_t wait_target;
			int waits_done;

			ol_queue_unlock(queue);

			wait_target = 0U;
			waits_done = 0;
			for (tries = 0U; tries < RUN_WAITS_GONE_RETRY; tries++) {
				wait_target = queue->ops.waits(queue->context, &ch);
				if (wait_target == 0U) {
					waits_done = 1;
					break;
				}
				if (wait_target >= ch.seq || wait_target == UINT64_MAX)
					break;

				ol_queue_lock(queue);
				{
					char tkey[OL_DB_KEY_MAX + 1U];
					struct ol_change tch;
					int tunread;
					int terr;

					(void)snprintf(tkey, sizeof(tkey), "q/%020llu", (unsigned long long)wait_target);
					memset(&tch, 0, sizeof(tch));
					tunread = 0;
					terr = ol_queue_db_read_change(queue->db, tkey, &tch, &tunread);
					if (terr == 0 && tunread == 0) {
						struct ol_seq_mem *csm;

						csm = run_get_seq_mem_locked(queue, ch.seq, 0);
						if (csm != NULL)
							csm->waits_bad_count = 0U;
						(void)run_state_add_skip(rs, ch.seq, &tch);
						ol_change_clear(&tch);
						waits_done = 2;
						break;
					}
					ol_change_clear(&tch);
					if (terr != ENOENT && terr != 0) {
						error = terr;
						break;
					}
				}
				ol_queue_unlock(queue);
			}

			if (error != 0) {
				free(resolved);
				ol_change_clear(&ch);
				break;
			}

			if (waits_done == 2) {
				/* Target exists in q/: skip this candidate for now (lock already held). */
				free(resolved);
				ol_change_clear(&ch);
				continue;
			}

			if (waits_done == 0) {
				struct ol_seq_mem *csm;
				unsigned bad_cnt;

				ol_queue_lock(queue);
				csm = run_get_seq_mem_locked(queue, ch.seq, 1);
				if (csm == NULL) {
					error = ENOMEM;
					free(resolved);
					ol_change_clear(&ch);
					break;
				}
				csm->waits_bad_count++;
				bad_cnt = csm->waits_bad_count;
				if (bad_cnt < RUN_MAX_WAITS_BAD) {
					csm->waits_next_mono = mono_now + OL_WAITS_RETRY_MS;
					run_update_next_time(next_time, csm->waits_next_mono);
					free(resolved);
					ol_change_clear(&ch);
					continue;
				}

				/* W5: 5 consecutive invalid waits answers -> blocked("failing"). */
				csm->waits_bad_count = 0U;
				csm->waits_next_mono = 0;
				ol_queue_unlock(queue);
				{
					struct ol_outcome fout;

					memset(&fout, 0, sizeof(fout));
					fout.kind = OL_REFUSED;
					(void)snprintf(fout.word, sizeof(fout.word), "failing");
					error = run_handle_r9_refused(queue, &ch, resolved, &fout, "failing", wall_now, mono_now, next_time, again);
				}
				free(resolved);
				ol_change_clear(&ch);
				if (error != 0)
					return -error;
				ol_queue_lock(queue);
				continue;
			}

			/* Re-acquires lock and re-reads q/<seq> after waits returned 0. */
			ol_queue_lock(queue);
			{
				struct ol_change fresh;
				int funread;
				struct ol_seq_mem *csm;

				csm = run_get_seq_mem_locked(queue, ch.seq, 0);
				if (csm != NULL) {
					csm->waits_bad_count = 0U;
					csm->waits_next_mono = 0;
				}

				memset(&fresh, 0, sizeof(fresh));
				funread = 0;
				error = ol_queue_db_read_change(queue->db, qkey, &fresh, &funread);
				if (error == ENOENT || funread != 0) {
					error = (error == ENOENT) ? 0 : error;
					ol_change_clear(&fresh);
					free(resolved);
					ol_change_clear(&ch);
					if (error != 0)
						break;
					continue;
				}
				if (error != 0) {
					free(resolved);
					ol_change_clear(&ch);
					break;
				}
				if (fresh.touched != ch.touched || fresh.state != ch.state ||
				    ol_queue_is_in_flight_locked(queue, fresh.seq) != 0) {
					ol_change_clear(&fresh);
					free(resolved);
					ol_change_clear(&ch);
					continue;
				}
				ol_change_clear(&ch);
				ch = fresh;
			}
		}

		/* Transitions AUTO-blocked change to WAITING while preserving error word. */
		if (auto_ready != 0) {
			struct ol_batch *abatch;

			ch.state = OL_CHANGE_WAITING;
			ch.restart = 1;
			ch.attempts = 0U;
			ch.next_time = 0;
			error = ol_batch_new(&abatch);
			if (error == 0) {
				error = ol_queue_db_put_change(abatch, &ch);
				if (error == 0)
					error = ol_db_commit(queue->db, abatch);
				ol_batch_free(abatch);
			}
			if (error != 0) {
				free(resolved);
				ol_change_clear(&ch);
				break;
			}
			queue->state_epoch++;
			ol_queue_note_db_commit_locked(queue);
		}

		error = run_add_in_flight_locked(queue, ch.seq, resolved);
		if (error != 0) {
			free(resolved);
			ol_change_clear(&ch);
			break;
		}
		*cand_out = ch;
		*resolved_out = resolved;
		found = 1;
		break;
	}

	ol_queue_unlock(queue);

	while (seen_count > 0U) {
		seen_count--;
		free(seen_objs[seen_count]);
	}
	free(seen_objs);

	if (error != 0)
		return -error;
	return found;
}

static int
run_try_u11_join(
	struct ol_queue *queue,
	struct ol_change *ch,
	const char *resolved_obj,
	const char *prospective_word,
	int64_t wall_now,
	int *joined_out)
{
	struct ol_change probe_ch;
	int any_joined;
	int error;

	*joined_out = 0;
	if (queue->ops.join == NULL || ch->object == NULL || ch->object[0] == '\0' || ch->after[0][0] != '\0')
		return 0;

	probe_ch = *ch;
	(void)snprintf(probe_ch.error, sizeof(probe_ch.error), "%s", prospective_word);

	ol_queue_lock(queue);
	if (ol_queue_can_join_blocked_locked(queue, &probe_ch) == 0) {
		ol_queue_unlock(queue);
		return 0;
	}

	any_joined = 0;
	error = 0;
	for (;;) {
		char cursor[OL_DB_KEY_MAX + 1U];
		char qkey[OL_DB_KEY_MAX + 1U];
		struct ol_change cur_earlier;
		struct ol_change next_ch;
		int unread;
		int found_next;

		/* Re-reads current earlier change in case an earlier iteration updated it. */
		(void)snprintf(qkey, sizeof(qkey), "q/%020llu", (unsigned long long)ch->seq);
		memset(&cur_earlier, 0, sizeof(cur_earlier));
		unread = 0;
		error = ol_queue_db_read_change(queue->db, qkey, &cur_earlier, &unread);
		if (error != 0 || unread != 0) {
			ol_change_clear(&cur_earlier);
			break;
		}
		if (any_joined == 0)
			(void)snprintf(cur_earlier.error, sizeof(cur_earlier.error), "%s", prospective_word);

		(void)snprintf(cursor, sizeof(cursor), "q/%020llu", (unsigned long long)ch->seq);
		found_next = 0;
		memset(&next_ch, 0, sizeof(next_ch));
		for (;;) {
			char nkey[OL_DB_KEY_MAX + 1U];
			char *nres;

			error = ol_db_next(queue->db, "q/", cursor, nkey, sizeof(nkey));
			if (error == ENOENT) {
				error = 0;
				break;
			}
			if (error != 0)
				break;
			(void)snprintf(cursor, sizeof(cursor), "%s", nkey);

			unread = 0;
			error = ol_queue_db_read_change(queue->db, nkey, &next_ch, &unread);
			if (error != 0)
				break;
			if (unread != 0 || next_ch.object == NULL || next_ch.object[0] == '\0') {
				ol_change_clear(&next_ch);
				continue;
			}
			nres = ol_queue_resolve_object(queue->db, next_ch.object);
			if (nres == NULL) {
				ol_change_clear(&next_ch);
				error = ENOMEM;
				break;
			}
			if (strcmp(nres, resolved_obj) == 0) {
				free(nres);
				found_next = 1;
				break;
			}
			free(nres);
			ol_change_clear(&next_ch);
		}

		if (error != 0 || found_next == 0) {
			ol_change_clear(&cur_earlier);
			break;
		}

		if (next_ch.state != OL_CHANGE_WAITING || next_ch.tried != 0 ||
		    ol_queue_is_in_flight_locked(queue, next_ch.seq) != 0 ||
		    next_ch.after[0][0] != '\0') {
			ol_change_clear(&next_ch);
			ol_change_clear(&cur_earlier);
			break;
		}

		{
			int jrc;

			jrc = ol_queue_commit_join_changes(queue, &cur_earlier, &next_ch, 0U, 1, wall_now, 1, next_ch.uuid);
			ol_change_clear(&next_ch);
			ol_change_clear(&cur_earlier);
			if (jrc == 0) {
				any_joined = 1;
				continue;
			}
			if (jrc != 1)
				error = jrc;
			break;
		}
	}

	if (any_joined != 0 && error == 0)
		run_remove_in_flight_locked(queue, ch->seq);
	ol_queue_unlock(queue);

	if (error != 0)
		return error;
	*joined_out = any_joined;
	return 0;
}

static int
run_handle_r1_done(
	struct ol_queue *queue,
	struct ol_change *ch,
	const char *resolved_obj,
	const struct ol_settle *settle,
	uint64_t serial_before,
	const char *old_payload,
	int64_t mono_now,
	int64_t *next_time,
	int *again)
{
	return run_commit_or_save_pending(queue, ch, resolved_obj, settle, 1, 1, 1, serial_before, old_payload, mono_now, next_time, again);
}

static int
run_handle_r9_refused(
	struct ol_queue *queue,
	struct ol_change *ch,
	const char *resolved_obj,
	const struct ol_outcome *outcome,
	const char *fallback_word,
	int64_t wall_now,
	int64_t mono_now,
	int64_t *next_time,
	int *again)
{
	const struct ol_word *w;
	char word_buf[17];
	int joined;
	char *det_json;
	int error;

	w = ol_word_find(outcome != NULL && outcome->word[0] != '\0' ? outcome->word : fallback_word);
	if ((w->flags & OL_WORD_ACCOUNT) != 0U && strcmp(w->word, "full") != 0)
		w = ol_word_find(fallback_word);
	(void)snprintf(word_buf, sizeof(word_buf), "%s", w->word);

	joined = 0;
	error = run_try_u11_join(queue, ch, resolved_obj, word_buf, wall_now, &joined);
	if (error != 0)
		return error;
	if (joined != 0) {
		if (again != NULL)
			*again = 1;
		return 0;
	}

	det_json = NULL;
	error = ol_queue_build_detail_json(outcome, ch->attempts, wall_now, &det_json);
	if (error != 0)
		return error;

	ch->state = OL_CHANGE_BLOCKED;
	ch->twice = 0;
	ch->status = (outcome != NULL) ? outcome->status : 0;
	(void)snprintf(ch->error, sizeof(ch->error), "%s", word_buf);
	free(ch->detail);
	ch->detail = det_json;

	if ((w->flags & OL_WORD_AUTO) != 0U) {
		ch->next_time = wall_now + RUN_AUTO_RETRY_SEC;
		run_update_next_time(next_time, mono_now + RUN_AUTO_RETRY_SEC * 1000LL);
	} else {
		ch->next_time = 0;
	}

	return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, 0U, NULL, mono_now, next_time, again);
}

static int
run_handle_outcome(
	struct ol_queue *queue,
	struct ol_change *ch,
	const char *resolved_obj,
	struct ol_settle *settle,
	struct ol_outcome *outcome,
	uint64_t serial_before,
	const char *old_payload,
	int64_t mono_now,
	int64_t *next_time,
	int *again,
	int *stop_run)
{
	static const int64_t r8_delays[RUN_R8_DELAYS_COUNT] = { 5, 30, 120, 480 };
	static const int64_t r10_delays[RUN_R10_DELAYS_COUNT] = { 60, 300 };
	int64_t wall_now;
	unsigned eff_kind;
	unsigned raw_how;
	unsigned how_mode;
	int error;

	wall_now = ol_queue_wall_now();
	eff_kind = outcome->kind;
	if (eff_kind == OL_BROKEN && outcome->status >= 200 && outcome->status < 300)
		eff_kind = OL_UNKNOWN;

	raw_how = queue->ops.how(queue->context, ch);
	how_mode = raw_how & 3U;

	/* R1: DONE. */
	if (eff_kind == OL_DONE) {
		ol_queue_lock(queue);
		run_clear_apart_locked(queue, ch->op);
		ol_queue_unlock(queue);
		return run_handle_r1_done(queue, ch, resolved_obj, settle, serial_before, old_payload, mono_now, next_time, again);
	}

	/* R11: CANCELLED before any byte left (S11) vs after sending started (S12). */
	if (eff_kind == OL_CANCELLED) {
		*stop_run = 1;
		if (outcome->reply.sent == 0) {
			ch->state = OL_CHANGE_WAITING;
			return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, serial_before, old_payload, mono_now, next_time, again);
		}
		eff_kind = OL_UNKNOWN;
	}

	/* R6 / R6a: WAIT, SERVER, OFFLINE, SIGN_IN, DENIED. */
	if (eff_kind == OL_WAIT || eff_kind == OL_SERVER || eff_kind == OL_OFFLINE ||
	    eff_kind == OL_SIGN_IN || eff_kind == OL_DENIED) {
		ch->state = OL_CHANGE_WAITING;
		ch->next_time = 0;

		if (outcome->apart != 0) {
			const char *apart_word;
			const struct ol_word *found_w;

			apart_word = NULL;
			if (outcome->word[0] != '\0') {
				found_w = ol_word_find(outcome->word);
				if (strcmp(found_w->word, outcome->word) == 0)
					apart_word = found_w->word;
			}
			if (apart_word == NULL) {
				if (eff_kind == OL_SIGN_IN)
					apart_word = "sign_in";
				else if (eff_kind == OL_OFFLINE)
					apart_word = "offline";
				else if (eff_kind == OL_DENIED)
					apart_word = "denied";
				else
					apart_word = "service";
			}
			ol_queue_lock(queue);
			run_set_apart_locked(queue, ch->op, mono_now, outcome->retry_at, apart_word);
			run_update_next_time(next_time, mono_now + OL_APART_MIN_MS);
			ol_queue_unlock(queue);
			return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, serial_before, old_payload, mono_now, next_time, again);
		}

		ol_queue_lock(queue);
		run_block_session_locked(queue, eff_kind, outcome->retry_at);
		run_update_next_time(next_time, queue->session_wait_until);
		ol_queue_unlock(queue);
		*stop_run = 1;
		return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, serial_before, old_payload, mono_now, next_time, again);
	}

	/* R7: FULL (only pauses payload-bearing changes in memory for 30 minutes). */
	if (eff_kind == OL_FULL) {
		char *det_json;

		det_json = NULL;
		error = ol_queue_build_detail_json(outcome, ch->attempts, wall_now, &det_json);
		if (error != 0) {
			ol_queue_lock(queue);
			run_remove_in_flight_locked(queue, ch->seq);
			ol_queue_unlock(queue);
			return error;
		}
		ch->state = OL_CHANGE_WAITING;
		(void)snprintf(ch->error, sizeof(ch->error), "full");
		free(ch->detail);
		ch->detail = det_json;
		ch->next_time = 0;

		ol_queue_lock(queue);
		queue->full_until_mono = mono_now + OL_FULL_PAUSE_MS;
		run_update_next_time(next_time, queue->full_until_mono);
		ol_queue_unlock(queue);

		return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, serial_before, old_payload, mono_now, next_time, again);
	}

	/* R8: UNKNOWN (or 2xx BROKEN). */
	if (eff_kind == OL_UNKNOWN) {
		ch->attempts++;
		ch->unsure = 1;
		if (ch->attempts >= RUN_MAX_R8_ATTEMPTS)
			return run_handle_r9_refused(queue, ch, resolved_obj, outcome, "failing", wall_now, mono_now, next_time, again);

		ch->state = OL_CHANGE_WAITING;
		if (how_mode == OL_HOW_PROBE) {
			ch->next_time = 0;
			if (again != NULL)
				*again = 1;
		} else {
			int64_t delay_s;

			delay_s = r8_delays[ch->attempts - 1U];
			ch->next_time = wall_now + delay_s;
			run_update_next_time(next_time, mono_now + delay_s * 1000LL);
		}
		return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, serial_before, old_payload, mono_now, next_time, again);
	}

	/* R9: REFUSED. */
	if (eff_kind == OL_REFUSED)
		return run_handle_r9_refused(queue, ch, resolved_obj, outcome, "refused", wall_now, mono_now, next_time, again);

	/* R2..R5: CONFLICT or non-delete MISSING. */
	if (eff_kind == OL_CONFLICT || eff_kind == OL_MISSING) {
		struct ol_settle now_settle;
		struct ol_outcome now_out;
		unsigned conf_res;
		struct ol_outcome conf_out;

		if (queue->ops.now == NULL || queue->ops.same == NULL || queue->ops.conflict == NULL)
			return run_handle_r9_refused(queue, ch, resolved_obj, outcome, "conflict", wall_now, mono_now, next_time, again);

		memset(&now_settle, 0, sizeof(now_settle));
		memset(&now_out, 0, sizeof(now_out));
		now_out.reply.content_start = -1;
		now_out.reply.content_total = -1;
		queue->ops.now(queue->context, ch, &now_settle, &now_out);

		if (now_out.kind != OL_DONE) {
			run_settle_clear(&now_settle);
			error = run_handle_outcome(queue, ch, resolved_obj, NULL, &now_out, serial_before, old_payload, mono_now, next_time, again, stop_run);
			ol_outcome_clear(&now_out);
			return error;
		}
		ol_outcome_clear(&now_out);

		if (queue->ops.same(queue->context, ch, &now_settle) != 0) {
			error = run_handle_r1_done(queue, ch, resolved_obj, &now_settle, serial_before, old_payload, mono_now, next_time, again);
			run_settle_clear(&now_settle);
			return error;
		}

		memset(&conf_out, 0, sizeof(conf_out));
		conf_out.kind = OL_DONE;
		conf_out.reply.content_start = -1;
		conf_out.reply.content_total = -1;
		conf_res = queue->ops.conflict(queue->context, ch, &now_settle, &conf_out);
		if (conf_out.kind != OL_DONE) {
			run_settle_clear(&now_settle);
			error = run_handle_outcome(queue, ch, resolved_obj, NULL, &conf_out, serial_before, old_payload, mono_now, next_time, again, stop_run);
			ol_outcome_clear(&conf_out);
			return error;
		}
		ol_outcome_clear(&conf_out);

		/* R5: conflict resolved as DONE. */
		if (conf_res == OL_CONFLICT_DONE) {
			error = run_handle_r1_done(queue, ch, resolved_obj, &now_settle, serial_before, old_payload, mono_now, next_time, again);
			run_settle_clear(&now_settle);
			return error;
		}

		/* R3: conflict resolved as AGAIN (5 times -> BLOCK / U11 when OL_HOW_JOINS). */
		if (conf_res == OL_CONFLICT_AGAIN) {
			ch->attempts++;
			if (ch->attempts < RUN_MAX_CONFLICT_AGAIN) {
				run_settle_clear(&now_settle);
				ch->state = OL_CHANGE_WAITING;
				ch->next_time = 0;
				ch->error[0] = '\0';
				if (again != NULL)
					*again = 1;
				return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, serial_before, old_payload, mono_now, next_time, again);
			}
			if (how_mode == OL_HOW_REPEAT && (raw_how & OL_HOW_JOINS) != 0U) {
				int joined;

				joined = 0;
				error = run_try_u11_join(queue, ch, resolved_obj, "conflict", wall_now, &joined);
				if (error != 0) {
					run_settle_clear(&now_settle);
					return error;
				}
				if (joined != 0) {
					run_settle_clear(&now_settle);
					if (again != NULL)
						*again = 1;
					return 0;
				}
			}
		}

		/* R4: conflict resolved as BLOCK (commit settle item alongside blocked state). */
		{
			char *det_json;

			det_json = NULL;
			error = ol_queue_build_detail_json(outcome, ch->attempts, wall_now, &det_json);
			if (error != 0) {
				run_settle_clear(&now_settle);
				ol_queue_lock(queue);
				run_remove_in_flight_locked(queue, ch->seq);
				ol_queue_unlock(queue);
				return error;
			}
			ch->state = OL_CHANGE_BLOCKED;
			ch->twice = 0;
			ch->next_time = 0;
			(void)snprintf(ch->error, sizeof(ch->error), "conflict");
			ch->status = outcome->status;
			free(ch->detail);
			ch->detail = det_json;
			error = run_commit_or_save_pending(queue, ch, resolved_obj, &now_settle, 1, 0, 1, serial_before, old_payload, mono_now, next_time, again);
			run_settle_clear(&now_settle);
			return error;
		}
	}

	/* R10: non-2xx BROKEN, FAILED, MARK_GONE. */
	ch->attempts++;
	if (ch->attempts >= RUN_MAX_R10_ATTEMPTS)
		return run_handle_r9_refused(queue, ch, resolved_obj, outcome, "failing", wall_now, mono_now, next_time, again);

	ch->state = OL_CHANGE_WAITING;
	{
		int64_t delay_s;

		delay_s = r10_delays[ch->attempts - 1U];
		ch->next_time = wall_now + delay_s;
		run_update_next_time(next_time, mono_now + delay_s * 1000LL);
	}
	return run_commit_or_save_pending(queue, ch, resolved_obj, NULL, 0, 0, 0, serial_before, old_payload, mono_now, next_time, again);
}

static int
run_process_one(
	struct ol_queue *queue,
	struct ol_change *ch,
	const char *resolved_obj,
	struct ol_cancel *cancel,
	int64_t mono_now,
	int64_t *next_time,
	int *again,
	int *stop_run)
{
	uint64_t serial_before;
	char *old_payload;
	unsigned raw_how;
	unsigned how_mode;
	int64_t wall_now;
	int need_probe;
	int error;

	ol_queue_lock(queue);
	serial_before = ol_db_serial(queue->db);
	ol_queue_unlock(queue);

	old_payload = (ch->payload != NULL && ch->payload[0] != '\0') ? strdup(ch->payload) : NULL;
	raw_how = queue->ops.how(queue->context, ch);
	how_mode = raw_how & 3U;
	wall_now = ol_queue_wall_now();

	/* Pre-send step 1: probe unsure changes when required by how and first_sent age. */
	if (ch->unsure != 0 && ch->twice == 0) {
		need_probe = 0;
		if (how_mode == OL_HOW_PROBE) {
			need_probe = 1;
		} else if (how_mode == OL_HOW_KEYED) {
			if (ch->restart != 0 || ch->first_sent <= 0 || ch->first_sent > wall_now ||
			    (wall_now - ch->first_sent) > RUN_KEYED_PROBE_AGE_SEC) {
				need_probe = 1;
			}
		}

		if (need_probe != 0 && queue->ops.probe != NULL) {
			struct ol_settle psettle;
			struct ol_outcome pout;
			unsigned pres;

			memset(&psettle, 0, sizeof(psettle));
			memset(&pout, 0, sizeof(pout));
			pout.reply.content_start = -1;
			pout.reply.content_total = -1;
			pres = queue->ops.probe(queue->context, ch, &psettle, &pout);

			if (pout.kind != OL_DONE) {
				/* Clears 5-minute PROBE_LATER window when service cannot be asked. */
				ol_queue_lock(queue);
				{
					struct ol_seq_mem *sm;

					sm = run_get_seq_mem_locked(queue, ch->seq, 0);
					if (sm != NULL) {
						sm->probe_start_mono = 0;
						sm->probe_next_mono = 0;
					}
				}
				ol_queue_unlock(queue);

				run_settle_clear(&psettle);
				if (pout.kind == OL_CANCELLED)
					pout.reply.sent = 0;
				error = run_handle_outcome(queue, ch, resolved_obj, NULL, &pout, serial_before, old_payload, mono_now, next_time, again, stop_run);
				ol_outcome_clear(&pout);
				free(old_payload);
				return error;
			}
			ol_outcome_clear(&pout);

			if (pres == OL_PROBE_DONE) {
				error = run_handle_r1_done(queue, ch, resolved_obj, &psettle, serial_before, old_payload, mono_now, next_time, again);
				run_settle_clear(&psettle);
				free(old_payload);
				return error;
			}
			run_settle_clear(&psettle);

			if (pres == OL_PROBE_NOT_DONE) {
				struct ol_batch *nbatch;

				ch->unsure = 0;
				ch->first_sent = 0;
				ol_queue_lock(queue);
				{
					struct ol_seq_mem *sm;

					sm = run_get_seq_mem_locked(queue, ch->seq, 0);
					if (sm != NULL) {
						sm->probe_start_mono = 0;
						sm->probe_next_mono = 0;
					}
				}
				error = ol_batch_new(&nbatch);
				if (error == 0) {
					error = ol_queue_db_put_change(nbatch, ch);
					if (error == 0)
						error = ol_db_commit(queue->db, nbatch);
					ol_batch_free(nbatch);
				}
				if (error != 0) {
					if (error != EIO) {
						struct ol_seq_mem *sm;

						sm = run_get_seq_mem_locked(queue, ch->seq, 1);
						if (sm != NULL)
							sm->waits_next_mono = mono_now + OL_SAVE_PENDING_RETRY_MS;
					}
					run_remove_in_flight_locked(queue, ch->seq);
					ol_queue_unlock(queue);
					free(old_payload);
					if (error == EIO)
						return EIO;
					run_update_next_time(next_time, mono_now + OL_SAVE_PENDING_RETRY_MS);
					return 0;
				}
				queue->state_epoch++;
				ol_queue_note_db_commit_locked(queue);
				ol_queue_unlock(queue);
			} else if (pres == OL_PROBE_LATER) {
				int64_t elapsed;
				int expired;

				expired = 0;
				ol_queue_lock(queue);
				{
					struct ol_seq_mem *sm;

					sm = run_get_seq_mem_locked(queue, ch->seq, 1);
					if (sm == NULL) {
						run_remove_in_flight_locked(queue, ch->seq);
						ol_queue_unlock(queue);
						free(old_payload);
						return ENOMEM;
					}
					if (sm->probe_start_mono == 0)
						sm->probe_start_mono = mono_now;
					elapsed = mono_now - sm->probe_start_mono;
					if (elapsed >= OL_PROBE_LATER_MAX_MS) {
						sm->probe_start_mono = 0;
						sm->probe_next_mono = 0;
						expired = 1;
					} else {
						sm->probe_next_mono = mono_now + OL_PROBE_LATER_POLL_MS;
						run_update_next_time(next_time, sm->probe_next_mono);
						run_remove_in_flight_locked(queue, ch->seq);
					}
				}
				ol_queue_unlock(queue);

				if (expired == 0) {
					free(old_payload);
					return 0;
				}

				{
					struct ol_outcome uout;

					memset(&uout, 0, sizeof(uout));
					uout.kind = OL_REFUSED;
					(void)snprintf(uout.word, sizeof(uout.word), "unknown");
					error = run_handle_r9_refused(queue, ch, resolved_obj, &uout, "unknown", wall_now, mono_now, next_time, again);
					free(old_payload);
					return error;
				}
			} else {
				/* OL_PROBE_CANNOT_TELL -> immediately blocked("unknown"). */
				struct ol_outcome uout;

				memset(&uout, 0, sizeof(uout));
				uout.kind = OL_REFUSED;
				(void)snprintf(uout.word, sizeof(uout.word), "unknown");
				error = run_handle_r9_refused(queue, ch, resolved_obj, &uout, "unknown", wall_now, mono_now, next_time, again);
				free(old_payload);
				return error;
			}
		}
	}

	/* Pre-send step 2: when restart == 1, inspect service state via now -> same first. */
	if (ch->restart != 0 && queue->ops.now != NULL && queue->ops.same != NULL) {
		struct ol_settle nsettle;
		struct ol_outcome nout;

		memset(&nsettle, 0, sizeof(nsettle));
		memset(&nout, 0, sizeof(nout));
		nout.reply.content_start = -1;
		nout.reply.content_total = -1;
		queue->ops.now(queue->context, ch, &nsettle, &nout);

		if (nout.kind != OL_DONE) {
			run_settle_clear(&nsettle);
			if (nout.kind == OL_CANCELLED)
				nout.reply.sent = 0;
			error = run_handle_outcome(queue, ch, resolved_obj, NULL, &nout, serial_before, old_payload, mono_now, next_time, again, stop_run);
			ol_outcome_clear(&nout);
			free(old_payload);
			return error;
		}
		ol_outcome_clear(&nout);

		if (queue->ops.same(queue->context, ch, &nsettle) != 0) {
			error = run_handle_r1_done(queue, ch, resolved_obj, &nsettle, serial_before, old_payload, mono_now, next_time, again);
			run_settle_clear(&nsettle);
			free(old_payload);
			return error;
		}
		run_settle_clear(&nsettle);
		OL_STOP("run_after_now_same0");
	}

	/* Checks cancellation before committing SENDING (U5a/S11). */
	if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
		ol_queue_lock(queue);
		run_remove_in_flight_locked(queue, ch->seq);
		ol_queue_unlock(queue);
		free(old_payload);
		*stop_run = 1;
		return 0;
	}

	/* Pre-send step 3: durably commits SENDING (clearing restart/twice on disk, keeping in memory). */
	{
		struct ol_change disk_ch;
		struct ol_batch *sbatch;
		int saved_restart;
		int saved_twice;

		saved_restart = ch->restart;
		saved_twice = ch->twice;

		wall_now = ol_queue_wall_now();
		ch->state = OL_CHANGE_SENDING;
		if (ch->unsure == 0)
			ch->first_sent = wall_now;
		ch->tried = 1;

		disk_ch = *ch;
		disk_ch.restart = 0;
		disk_ch.twice = 0;

		ol_queue_lock(queue);
		error = ol_batch_new(&sbatch);
		if (error == 0) {
			error = ol_queue_db_put_change(sbatch, &disk_ch);
			if (error == 0) {
				OL_STOP("run_before_sending_commit");
				error = ol_db_commit(queue->db, sbatch);
			}
			ol_batch_free(sbatch);
		}
		if (error != 0) {
			/* S1: never call send if SENDING could not be committed; pause in memory 5 min. */
			if (error != EIO) {
				struct ol_seq_mem *sm;

				sm = run_get_seq_mem_locked(queue, ch->seq, 1);
				if (sm != NULL)
					sm->waits_next_mono = mono_now + OL_SAVE_PENDING_RETRY_MS;
			}
			run_remove_in_flight_locked(queue, ch->seq);
			ol_queue_unlock(queue);
			free(old_payload);
			if (error == EIO)
				return EIO;
			run_update_next_time(next_time, mono_now + OL_SAVE_PENDING_RETRY_MS);
			return 0;
		}
		queue->state_epoch++;
		ol_queue_note_db_commit_locked(queue);
		ol_queue_unlock(queue);

		OL_STOP("run_after_sending_commit");
		ch->restart = saved_restart;
		ch->twice = saved_twice;
	}

	/* Reads the current local item payload (without header) and calls ops->send. */
	{
		void *item_buf;
		size_t item_len;
		int item_gone;
		int item_err;
		struct ol_settle ssettle;
		struct ol_outcome sout;

		item_buf = NULL;
		item_len = 0U;
		item_gone = 0;
		if (resolved_obj != NULL && resolved_obj[0] != '\0') {
			item_err = ol_item_get(queue->db, resolved_obj, &item_buf, &item_len, &item_gone);
			if (item_err != 0 && item_err != ENOENT) {
				ol_queue_lock(queue);
				run_remove_in_flight_locked(queue, ch->seq);
				ol_queue_unlock(queue);
				free(old_payload);
				return item_err;
			}
		}

		memset(&ssettle, 0, sizeof(ssettle));
		memset(&sout, 0, sizeof(sout));
		sout.reply.content_start = -1;
		sout.reply.content_total = -1;
		queue->ops.send(queue->context, ch, item_buf, item_len, &ssettle, &sout);
		free(item_buf);
		OL_STOP("run_after_send");

		/* Clears in-memory restart/twice before saving non-DONE outcome transitions. */
		ch->restart = 0;
		ch->twice = 0;

		error = run_handle_outcome(queue, ch, resolved_obj, &ssettle, &sout, serial_before, old_payload, mono_now, next_time, again, stop_run);
		run_settle_clear(&ssettle);
		ol_outcome_clear(&sout);
		free(old_payload);
		return error;
	}
}
