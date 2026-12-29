/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Incremental sync page loop, overlap resolution and sweep (sync.h).
 */

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue-internal.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Safety bounds matching services.md §3.3 and §3.4. */
#define SYNC_PAGES_MAX		10000U
#define SYNC_OVERLAP_RETRIES	3U
#define SYNC_SWEEP_BATCH_MAX	1000U
#define SYNC_NEXT_MAX_AGE_SEC	86400LL
#define SYNC_MARK_GONE_WINDOW	86400LL
#define SYNC_MARK_GONE_MAX	3U
#define SYNC_MARK_GONE_WAIT_SEC	21600LL

/*
 * In-memory state of one stream's m/<stream> mark record.
 */
struct sync_mark {
	char *scope;
	uint64_t generation;
	char phase[16];
	char *next;
	char *done;
	int first;
	int64_t time;
	uint64_t skipped;
	int64_t reset_win_start;
	uint64_t reset_count;
	int64_t retry_at;
};

static void sync_mark_clear(struct sync_mark *mark);
static int sync_mark_load(struct ol_db *db, const char *mark_key, struct sync_mark *mark, int *found_out);
static int sync_mark_put(struct ol_batch *batch, const char *mark_key, const struct sync_mark *mark);
static int sync_max_item_gen_scan(struct ol_db *db, const char *item_prefix, uint64_t *max_gen_out);
static int sync_next_generation(struct ol_db *db, const char *item_prefix, uint64_t mark_gen, uint64_t *gen_out);
static int sync_check_page_overlap(struct ol_db *db, struct ol_queue *queue, const struct ol_page *page, const char *const *keys, uint64_t serial_before, int *overlap_out);
static int sync_commit_mark_only(struct ol_db *db, const char *mark_key, const struct sync_mark *mark);
static int sync_run_sweep(struct ol_db *db, struct ol_queue *queue, const char *mark_key, const char *item_prefix, struct sync_mark *mark, struct ol_cancel *cancel, struct ol_outcome *outcome);

/*
 * Executes one incremental or full sync pass for a stream until a page has
 * no continuation mark (completing any full-sync sweep), a non-DONE outcome
 * occurs, or cancellation/error stops the pass.
 */
int
ol_sync_run(
	struct ol_db *db,
	struct ol_queue *queue,
	const char *stream,
	const char *scope,
	ol_page_fn *fetch,
	void *context,
	struct ol_cancel *cancel,
	int *again,
	struct ol_outcome *outcome)
{
	char enc_stream[OL_DB_KEY_MAX + 1U];
	char mark_key[OL_DB_KEY_MAX + 1U];
	char item_prefix[OL_DB_KEY_MAX + 1U];
	size_t slen;
	struct sync_mark mark;
	const char *eff_scope;
	int found_mark;
	int need_full;
	int64_t wall_now;
	unsigned overlap_retries;
	unsigned page_count;
	int mark_gone_retried;
	char *prev_next;
	int error;

	/* Clears output indicators before checking inputs. */
	if (again != NULL)
		*again = 0;
	if (outcome == NULL)
		return EINVAL;
	ol_outcome_clear(outcome);
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;

	/* Rejects invalid handles or callbacks. */
	if (db == NULL || stream == NULL || stream[0] == '\0' || fetch == NULL) {
		outcome->kind = OL_FAILED;
		return EINVAL;
	}

	/* Encodes m/<stream> and i/<stream>/ keys within the table limit. */
	error = ol_sync_encode_component(stream, enc_stream, sizeof(enc_stream));
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	}
	slen = strlen(enc_stream);
	if (slen + 3U > OL_DB_KEY_MAX) {
		outcome->kind = OL_FAILED;
		return EMSGSIZE;
	}
	memcpy(mark_key, "m/", 2U);
	memcpy(mark_key + 2U, enc_stream, slen + 1U);
	memcpy(item_prefix, "i/", 2U);
	memcpy(item_prefix + 2U, enc_stream, slen);
	item_prefix[2U + slen] = '/';
	item_prefix[3U + slen] = '\0';

	/* Loads the existing stream mark and checks whether a 6-hour wait is active. */
	memset(&mark, 0, sizeof(mark));
	found_mark = 0;
	error = sync_mark_load(db, mark_key, &mark, &found_mark);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	}

	wall_now = ol_queue_wall_now();
	if (mark.retry_at > 0) {
		int64_t wait_until;

		wait_until = ol_time_read_ahead(mark.retry_at, wall_now, SYNC_MARK_GONE_WAIT_SEC);
		if (wall_now < wait_until) {
			outcome->kind = OL_MARK_GONE;
			outcome->retry_at = ol_clock_ms() + (wait_until - wall_now) * 1000LL;
			sync_mark_clear(&mark);
			return 0;
		}
		mark.retry_at = 0;
	}

	/* Checks whether missing mark, scope change, or expired next requires FULL. */
	eff_scope = (scope != NULL) ? scope : "";
	need_full = 0;
	if (found_mark == 0 || mark.generation == 0U) {
		need_full = 1;
	} else if (mark.scope == NULL || strcmp(mark.scope, eff_scope) != 0) {
		need_full = 1;
	} else if (mark.next != NULL && mark.next[0] != '\0') {
		int64_t saved_t;

		saved_t = ol_time_read(mark.time, wall_now);
		if (wall_now - saved_t > SYNC_NEXT_MAX_AGE_SEC) {
			free(mark.next);
			mark.next = NULL;
			if (mark.done == NULL || mark.done[0] == '\0') {
				need_full = 1;
			} else if (strcmp(mark.phase, "SWEEP") != 0) {
				(void)snprintf(mark.phase, sizeof(mark.phase), "LIVE");
			}
		}
	}

	if (need_full != 0) {
		uint64_t next_gen;

		error = sync_next_generation(db, item_prefix, mark.generation, &next_gen);
		if (error != 0) {
			sync_mark_clear(&mark);
			outcome->kind = OL_FAILED;
			return error;
		}
		free(mark.scope);
		mark.scope = strdup(eff_scope);
		if (mark.scope == NULL) {
			sync_mark_clear(&mark);
			outcome->kind = OL_FAILED;
			return ENOMEM;
		}
		mark.generation = next_gen;
		(void)snprintf(mark.phase, sizeof(mark.phase), "FULL");
		free(mark.next);
		mark.next = NULL;
		free(mark.done);
		mark.done = NULL;
		mark.skipped = 0U;
	}

	/* Resumes an unfinished SWEEP directly without re-fetching pages. */
	if (strcmp(mark.phase, "SWEEP") == 0) {
		error = sync_run_sweep(db, queue, mark_key, item_prefix, &mark, cancel, outcome);
		sync_mark_clear(&mark);
		return error;
	}

	/* Fetches and commits pages until a done mark completes the sync round. */
	overlap_retries = 0U;
	page_count = 0U;
	mark_gone_retried = 0;
	prev_next = NULL;

	for (;;) {
		struct ol_page page;
		const char *fetch_mark;
		int is_whole;
		uint64_t serial_before;
		int has_next;
		int has_done;
		char **item_keys;
		char **pending_keys;
		size_t pending_count;
		int need_pending_scan;
		int overlap;
		struct ol_batch *batch;
		int track_in_flight;
		size_t i;

		/* Stops cleanly before fetching when cancellation has been signaled. */
		if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
			outcome->kind = OL_CANCELLED;
			free(prev_next);
			sync_mark_clear(&mark);
			return 0;
		}

		/* Selects the opaque mark passed to the kind's page fetcher. */
		if (mark.next != NULL && mark.next[0] != '\0')
			fetch_mark = mark.next;
		else if (mark.done != NULL && mark.done[0] != '\0')
			fetch_mark = mark.done;
		else
			fetch_mark = NULL;
		is_whole = (strcmp(mark.phase, "FULL") == 0) ? 1 : 0;

		/* Samples database serial before calling fetch so overlaps are caught. */
		serial_before = ol_db_serial(db);
		ol_outcome_clear(outcome);
		outcome->reply.content_start = -1;
		outcome->reply.content_total = -1;
		memset(&page, 0, sizeof(page));

		fetch(context, fetch_mark, is_whole, &page, outcome);

		/* Handles expired sync mark (410 / syncStateNotFound / valid-sync-token). */
		if (outcome->kind == OL_MARK_GONE) {
			uint64_t next_gen;
			int64_t win_start;

			wall_now = ol_queue_wall_now();
			win_start = ol_time_read(mark.reset_win_start, wall_now);
			if (mark.reset_win_start == 0 || wall_now - win_start >= SYNC_MARK_GONE_WINDOW) {
				mark.reset_win_start = wall_now;
				mark.reset_count = 1U;
			} else {
				mark.reset_count++;
			}

			error = sync_next_generation(db, item_prefix, mark.generation, &next_gen);
			if (error != 0) {
				free(prev_next);
				sync_mark_clear(&mark);
				outcome->kind = OL_FAILED;
				return error;
			}
			mark.generation = next_gen;
			(void)snprintf(mark.phase, sizeof(mark.phase), "FULL");
			free(mark.next);
			mark.next = NULL;
			free(mark.done);
			mark.done = NULL;
			mark.skipped = 0U;

			if (mark.reset_count > SYNC_MARK_GONE_MAX) {
				mark.retry_at = wall_now + SYNC_MARK_GONE_WAIT_SEC;
				error = sync_commit_mark_only(db, mark_key, &mark);
				if (error != 0) {
					free(prev_next);
					sync_mark_clear(&mark);
					outcome->kind = OL_FAILED;
					return error;
				}
				outcome->retry_at = ol_clock_ms() + SYNC_MARK_GONE_WAIT_SEC * 1000LL;
				free(prev_next);
				sync_mark_clear(&mark);
				return 0;
			}

			mark.retry_at = 0;
			error = sync_commit_mark_only(db, mark_key, &mark);
			if (error != 0) {
				free(prev_next);
				sync_mark_clear(&mark);
				outcome->kind = OL_FAILED;
				return error;
			}

			/* Retries once from the beginning inside this ol_sync_run call. */
			if (mark_gone_retried == 0) {
				mark_gone_retried = 1;
				overlap_retries = 0U;
				page_count = 0U;
				free(prev_next);
				prev_next = NULL;
				continue;
			}

			free(prev_next);
			sync_mark_clear(&mark);
			return 0;
		}

		/* Returns non-DONE outcomes immediately without changing the saved mark. */
		if (outcome->kind != OL_DONE) {
			free(prev_next);
			sync_mark_clear(&mark);
			return 0;
		}

		/* Checks continuation/completion mark validity and page loop bounds. */
		has_next = (page.next != NULL && page.next[0] != '\0');
		has_done = (page.done != NULL && page.done[0] != '\0');
		if (has_next == 0 && has_done == 0) {
			ol_outcome_clear(outcome);
			outcome->kind = OL_BROKEN;
			free(prev_next);
			sync_mark_clear(&mark);
			return 0;
		}
		if (has_next != 0 && prev_next != NULL && strcmp(page.next, prev_next) == 0) {
			ol_outcome_clear(outcome);
			outcome->kind = OL_BROKEN;
			free(prev_next);
			sync_mark_clear(&mark);
			return 0;
		}
		if (has_next != 0 && page_count + 1U >= SYNC_PAGES_MAX) {
			ol_outcome_clear(outcome);
			outcome->kind = OL_BROKEN;
			free(prev_next);
			sync_mark_clear(&mark);
			return 0;
		}

		/* Precomputes encoded database keys for all items in the page. */
		item_keys = NULL;
		if (page.count > 0U) {
			item_keys = calloc(page.count, sizeof(*item_keys));
			if (item_keys == NULL) {
				free(prev_next);
				sync_mark_clear(&mark);
				outcome->kind = OL_FAILED;
				return ENOMEM;
			}
			for (i = 0U; i < page.count; i++) {
				char kbuf[OL_DB_KEY_MAX + 1U];

				error = ol_key(kbuf, sizeof(kbuf), stream, page.items[i].id);
				if (error == 0) {
					item_keys[i] = strdup(kbuf);
					if (item_keys[i] == NULL)
						error = ENOMEM;
				}
				if (error != 0) {
					ol_sync_free_key_list(item_keys, page.count);
					free(prev_next);
					sync_mark_clear(&mark);
					outcome->kind = OL_FAILED;
					return error;
				}
			}
		}

		/* Serializes page inspection and commit under the queue lock. */
		if (queue != NULL)
			ol_queue_lock(queue);

		/* Detects items settled after serial_before whose content differs. */
		overlap = 0;
		if (queue != NULL && page.count > 0U) {
			error = sync_check_page_overlap(db, queue, &page, (const char *const *)item_keys, serial_before, &overlap);
			if (error != 0) {
				ol_queue_unlock(queue);
				ol_sync_free_key_list(item_keys, page.count);
				free(prev_next);
				sync_mark_clear(&mark);
				outcome->kind = OL_FAILED;
				return error;
			}
		}

		if (overlap != 0) {
			if (overlap_retries < SYNC_OVERLAP_RETRIES) {
				if (queue != NULL)
					ol_queue_unlock(queue);
				ol_sync_free_key_list(item_keys, page.count);
				overlap_retries++;
				continue;
			}
			if (again != NULL)
				*again = 1;
		}

		/* Checks whether any gone item requires scanning pending queue targets. */
		need_pending_scan = 0;
		for (i = 0U; i < page.count; i++) {
			if (page.items[i].gone != 0) {
				need_pending_scan = 1;
				break;
			}
		}
		pending_keys = NULL;
		pending_count = 0U;
		if (need_pending_scan != 0) {
			error = ol_sync_collect_pending_keys(db, &pending_keys, &pending_count);
			if (error != 0) {
				if (queue != NULL)
					ol_queue_unlock(queue);
				ol_sync_free_key_list(item_keys, page.count);
				free(prev_next);
				sync_mark_clear(&mark);
				outcome->kind = OL_FAILED;
				return error;
			}
		}

		/* Builds or extends the batch carrying items, mark and extra keys. */
		batch = page.extra;
		if (batch == NULL) {
			error = ol_batch_new(&batch);
			if (error != 0) {
				if (queue != NULL)
					ol_queue_unlock(queue);
				ol_sync_free_key_list(pending_keys, pending_count);
				ol_sync_free_key_list(item_keys, page.count);
				free(prev_next);
				sync_mark_clear(&mark);
				outcome->kind = OL_FAILED;
				return error;
			}
		}

		for (i = 0U; i < page.count; i++) {
			if (page.items[i].gone == 0) {
				unsigned char *val_buf;
				size_t val_len;

				val_buf = NULL;
				val_len = 0U;
				error = ol_sync_format_item('L', mark.generation, page.items[i].value, page.items[i].length, &val_buf, &val_len);
				if (error == 0) {
					error = ol_batch_put(batch, item_keys[i], val_buf, val_len);
					free(val_buf);
				}
			} else if (ol_sync_has_pending_key(pending_keys, pending_count, item_keys[i]) != 0) {
				void *cur_val;
				size_t cur_len;
				int cur_gone;

				cur_val = NULL;
				cur_len = 0U;
				cur_gone = 0;
				error = ol_item_get(db, item_keys[i], &cur_val, &cur_len, &cur_gone);
				if (error == 0) {
					unsigned char *xbuf;
					size_t xlen;

					xbuf = NULL;
					xlen = 0U;
					error = ol_sync_format_item('X', mark.generation, cur_val, cur_len, &xbuf, &xlen);
					free(cur_val);
					if (error == 0) {
						error = ol_batch_put(batch, item_keys[i], xbuf, xlen);
						free(xbuf);
					}
				} else if (error == ENOENT) {
					error = 0;
				}
			} else {
				error = ol_batch_delete(batch, item_keys[i]);
			}

			if (error != 0) {
				if (page.extra == NULL)
					ol_batch_free(batch);
				if (queue != NULL)
					ol_queue_unlock(queue);
				ol_sync_free_key_list(pending_keys, pending_count);
				ol_sync_free_key_list(item_keys, page.count);
				free(prev_next);
				sync_mark_clear(&mark);
				outcome->kind = OL_FAILED;
				return error;
			}
		}

		ol_sync_free_key_list(pending_keys, pending_count);

		/* Updates the in-memory mark and adds it to the same commit batch. */
		wall_now = ol_queue_wall_now();
		mark.time = wall_now;
		mark.skipped += (uint64_t)page.skipped;
		if (has_next != 0) {
			char *new_next;

			new_next = strdup(page.next);
			if (new_next == NULL) {
				error = ENOMEM;
			} else {
				free(mark.next);
				mark.next = new_next;
				free(prev_next);
				prev_next = strdup(page.next);
				if (prev_next == NULL)
					error = ENOMEM;
			}
		} else {
			char *new_done;

			new_done = strdup(page.done);
			if (new_done == NULL) {
				error = ENOMEM;
			} else {
				free(mark.next);
				mark.next = NULL;
				free(mark.done);
				mark.done = new_done;
				if (strcmp(mark.phase, "FULL") == 0) {
					(void)snprintf(mark.phase, sizeof(mark.phase), "SWEEP");
				} else {
					(void)snprintf(mark.phase, sizeof(mark.phase), "LIVE");
					mark.first = 1;
				}
			}
		}

		if (error == 0)
			error = sync_mark_put(batch, mark_key, &mark);

		/* Reserves memory for page-touched key tracking before committing. */
		track_in_flight = 0;
		if (error == 0 && queue != NULL && page.count > 0U && ol_queue_has_in_flight_locked(queue) != 0) {
			error = ol_queue_reserve_page_keys_locked(queue, page.count);
			if (error == 0)
				track_in_flight = 1;
		}

		/* Commits the page atomically. */
		if (error == 0) {
			OL_STOP("sync_before_page_commit");
			error = ol_db_commit(db, batch);
			if (error == 0) {
				if (track_in_flight != 0)
					ol_queue_commit_page_keys_locked(queue, (const char *const *)item_keys, page.count, ol_db_serial(db));
				if (queue != NULL)
					ol_queue_note_db_commit_locked(queue);
			}
		}

		if (page.extra == NULL)
			ol_batch_free(batch);
		if (queue != NULL)
			ol_queue_unlock(queue);
		ol_sync_free_key_list(item_keys, page.count);

		if (error != 0) {
			free(prev_next);
			sync_mark_clear(&mark);
			outcome->kind = OL_FAILED;
			return error;
		}

		OL_STOP("sync_after_page_commit");
		overlap_retries = 0U;
		page_count++;

		if (has_next == 0)
			break;
	}

	free(prev_next);

	/* Sweeps stale generations if the page loop finished a FULL sync. */
	if (strcmp(mark.phase, "SWEEP") == 0) {
		error = sync_run_sweep(db, queue, mark_key, item_prefix, &mark, cancel, outcome);
		sync_mark_clear(&mark);
		return error;
	}

	sync_mark_clear(&mark);

	/* Succeeded: stream mark and items are up to date. */
	return 0;
}

/* Releases heap buffers owned by a sync_mark struct. */
static void
sync_mark_clear(
	struct sync_mark *mark)
{
	if (mark == NULL)
		return;
	free(mark->scope);
	free(mark->next);
	free(mark->done);
	memset(mark, 0, sizeof(*mark));
}

/* Loads and parses m/<stream> into mark. */
static int
sync_mark_load(
	struct ol_db *db,
	const char *mark_key,
	struct sync_mark *mark,
	int *found_out)
{
	void *raw;
	size_t raw_len;
	struct mj_value *root;
	const char *text;
	int64_t num;
	int bval;
	int error;

	*found_out = 0;
	memset(mark, 0, sizeof(*mark));

	raw = NULL;
	raw_len = 0U;
	error = ol_db_get(db, mark_key, &raw, &raw_len);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	root = NULL;
	error = ol_json_parse(raw, raw_len, &root);
	free(raw);
	if (error != 0)
		return 0;
	if (root->type != MJ_OBJECT) {
		mj_free(root);
		return 0;
	}

	*found_out = 1;
	text = ol_json_text(root, "scope");
	if (text != NULL)
		mark->scope = strdup(text);
	if (ol_json_integer(root, "generation", &num) == 0 && num > 0)
		mark->generation = (uint64_t)num;
	text = ol_json_text(root, "phase");
	if (text != NULL)
		(void)snprintf(mark->phase, sizeof(mark->phase), "%s", text);
	else
		(void)snprintf(mark->phase, sizeof(mark->phase), "FULL");
	text = ol_json_text(root, "next");
	if (text != NULL && text[0] != '\0')
		mark->next = strdup(text);
	text = ol_json_text(root, "done");
	if (text != NULL && text[0] != '\0')
		mark->done = strdup(text);
	if (ol_json_boolean(root, "first", &bval) == 0)
		mark->first = bval;
	if (ol_json_integer(root, "time", &num) == 0)
		mark->time = num;
	if (ol_json_integer(root, "skipped", &num) == 0 && num >= 0)
		mark->skipped = (uint64_t)num;
	if (ol_json_integer(root, "reset_win_start", &num) == 0)
		mark->reset_win_start = num;
	if (ol_json_integer(root, "reset_count", &num) == 0 && num >= 0)
		mark->reset_count = (uint64_t)num;
	if (ol_json_integer(root, "retry_at", &num) == 0)
		mark->retry_at = num;

	mj_free(root);
	return 0;
}

/* Serializes mark and adds it to batch under mark_key. */
static int
sync_mark_put(
	struct ol_batch *batch,
	const char *mark_key,
	const struct sync_mark *mark)
{
	struct mj_value *root;
	char *text;
	size_t text_len;
	int error;

	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	error = ol_json_set_text(root, "scope", mark->scope != NULL ? mark->scope : "");
	if (error == 0)
		error = ol_json_set_integer(root, "generation", (int64_t)mark->generation);
	if (error == 0)
		error = ol_json_set_text(root, "phase", mark->phase);
	if (error == 0 && mark->next != NULL && mark->next[0] != '\0')
		error = ol_json_set_text(root, "next", mark->next);
	if (error == 0 && mark->done != NULL && mark->done[0] != '\0')
		error = ol_json_set_text(root, "done", mark->done);
	if (error == 0)
		error = ol_json_set_boolean(root, "first", mark->first);
	if (error == 0)
		error = ol_json_set_integer(root, "time", mark->time);
	if (error == 0)
		error = ol_json_set_integer(root, "skipped", (int64_t)mark->skipped);
	if (error == 0 && mark->reset_win_start != 0)
		error = ol_json_set_integer(root, "reset_win_start", mark->reset_win_start);
	if (error == 0 && mark->reset_count != 0U)
		error = ol_json_set_integer(root, "reset_count", (int64_t)mark->reset_count);
	if (error == 0 && mark->retry_at != 0)
		error = ol_json_set_integer(root, "retry_at", mark->retry_at);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	text = NULL;
	text_len = 0U;
	error = ol_json_write(root, &text, &text_len);
	mj_free(root);
	if (error != 0)
		return error;

	error = ol_batch_put(batch, mark_key, text, text_len);
	free(text);
	return error;
}

/* Scans i/<stream>/ items to determine the maximum existing generation. */
static int
sync_max_item_gen_scan(
	struct ol_db *db,
	const char *item_prefix,
	uint64_t *max_gen_out)
{
	char key_buf[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	int has_after;
	uint64_t max_gen;
	int error;

	max_gen = 0U;
	has_after = 0;
	for (;;) {
		void *raw;
		size_t raw_len;
		char tag;
		uint64_t gen;

		error = ol_db_next(db, item_prefix, has_after != 0 ? after : NULL, key_buf, sizeof(key_buf));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(after, sizeof(after), "%s", key_buf);
		has_after = 1;

		raw = NULL;
		raw_len = 0U;
		error = ol_db_get(db, key_buf, &raw, &raw_len);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;
		if (ol_sync_parse_item_head((const unsigned char *)raw, raw_len, &tag, &gen) == 0) {
			if (gen > max_gen)
				max_gen = gen;
		}
		free(raw);
	}

	*max_gen_out = max_gen;
	return 0;
}

/* Computes max(mark_gen, max_item_gen) + 1. */
static int
sync_next_generation(
	struct ol_db *db,
	const char *item_prefix,
	uint64_t mark_gen,
	uint64_t *gen_out)
{
	uint64_t item_gen;
	int error;

	item_gen = 0U;
	error = sync_max_item_gen_scan(db, item_prefix, &item_gen);
	if (error != 0)
		return error;

	*gen_out = (mark_gen > item_gen ? mark_gen : item_gen) + 1ULL;
	return 0;
}

/* Checks whether any page item was settled after serial_before with differing data. */
static int
sync_check_page_overlap(
	struct ol_db *db,
	struct ol_queue *queue,
	const struct ol_page *page,
	const char *const *keys,
	uint64_t serial_before,
	int *overlap_out)
{
	size_t i;

	*overlap_out = 0;

	for (i = 0U; i < page->count; i++) {
		void *cur_val;
		size_t cur_len;
		int cur_gone;
		int err;
		int differs;

		if (ol_queue_settled_after(queue, keys[i], serial_before) == 0)
			continue;

		cur_val = NULL;
		cur_len = 0U;
		cur_gone = 0;
		err = ol_item_get(db, keys[i], &cur_val, &cur_len, &cur_gone);
		if (err != 0 && err != ENOENT)
			return err;

		differs = 0;
		if (page->items[i].gone != 0) {
			if (err == 0 && cur_gone == 0)
				differs = 1;
		} else {
			if (err == ENOENT || cur_gone != 0 || cur_len != page->items[i].length) {
				differs = 1;
			} else if (cur_len > 0U && memcmp(cur_val, page->items[i].value, cur_len) != 0) {
				differs = 1;
			}
		}

		free(cur_val);
		if (differs != 0) {
			*overlap_out = 1;
			return 0;
		}
	}

	return 0;
}

/* Commits an updated stream mark alone. */
static int
sync_commit_mark_only(
	struct ol_db *db,
	const char *mark_key,
	const struct sync_mark *mark)
{
	struct ol_batch *batch;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = sync_mark_put(batch, mark_key, mark);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	return error;
}

/* Removes stale-generation items in batches of 1,000 while honoring queue X rules. */
static int
sync_run_sweep(
	struct ol_db *db,
	struct ol_queue *queue,
	const char *mark_key,
	const char *item_prefix,
	struct sync_mark *mark,
	struct ol_cancel *cancel,
	struct ol_outcome *outcome)
{
	char cursor[OL_DB_KEY_MAX + 1U];
	int has_cursor;
	int finished;
	int error;

	has_cursor = 0;
	finished = 0;

	while (finished == 0) {
		struct ol_batch *batch;
		char **pending_keys;
		size_t pending_count;
		char **touched_keys;
		size_t touched_count;
		size_t ops_count;
		int track_in_flight;

		if (cancel != NULL && ol_cancel_is_set(cancel) != 0) {
			outcome->kind = OL_CANCELLED;
			return 0;
		}

		if (queue != NULL)
			ol_queue_lock(queue);

		pending_keys = NULL;
		pending_count = 0U;
		error = ol_sync_collect_pending_keys(db, &pending_keys, &pending_count);
		if (error != 0) {
			if (queue != NULL)
				ol_queue_unlock(queue);
			outcome->kind = OL_FAILED;
			return error;
		}

		batch = NULL;
		error = ol_batch_new(&batch);
		if (error != 0) {
			if (queue != NULL)
				ol_queue_unlock(queue);
			ol_sync_free_key_list(pending_keys, pending_count);
			outcome->kind = OL_FAILED;
			return error;
		}

		touched_keys = calloc(SYNC_SWEEP_BATCH_MAX, sizeof(*touched_keys));
		if (touched_keys == NULL) {
			ol_batch_free(batch);
			if (queue != NULL)
				ol_queue_unlock(queue);
			ol_sync_free_key_list(pending_keys, pending_count);
			outcome->kind = OL_FAILED;
			return ENOMEM;
		}
		touched_count = 0U;
		ops_count = 0U;

		while (ops_count < SYNC_SWEEP_BATCH_MAX) {
			char key_buf[OL_DB_KEY_MAX + 1U];
			void *raw;
			size_t raw_len;
			char tag;
			uint64_t gen;
			int head_ok;

			error = ol_db_next(db, item_prefix, has_cursor != 0 ? cursor : NULL, key_buf, sizeof(key_buf));
			if (error == ENOENT) {
				finished = 1;
				break;
			}
			if (error != 0) {
				ol_sync_free_key_list(touched_keys, touched_count);
				ol_batch_free(batch);
				if (queue != NULL)
					ol_queue_unlock(queue);
				ol_sync_free_key_list(pending_keys, pending_count);
				outcome->kind = OL_FAILED;
				return error;
			}
			(void)snprintf(cursor, sizeof(cursor), "%s", key_buf);
			has_cursor = 1;

			raw = NULL;
			raw_len = 0U;
			error = ol_db_get(db, key_buf, &raw, &raw_len);
			if (error == ENOENT)
				continue;
			if (error != 0) {
				ol_sync_free_key_list(touched_keys, touched_count);
				ol_batch_free(batch);
				if (queue != NULL)
					ol_queue_unlock(queue);
				ol_sync_free_key_list(pending_keys, pending_count);
				outcome->kind = OL_FAILED;
				return error;
			}

			tag = 'L';
			gen = 0U;
			head_ok = (ol_sync_parse_item_head((const unsigned char *)raw, raw_len, &tag, &gen) == 0);
			if (head_ok != 0 && gen == mark->generation) {
				free(raw);
				continue;
			}

			/* Preserves pending items as 'X' stamped with the current generation. */
			if (head_ok != 0 && ol_sync_has_pending_key(pending_keys, pending_count, key_buf) != 0) {
				unsigned char *xbuf;
				size_t xlen;

				xbuf = NULL;
				xlen = 0U;
				error = ol_sync_format_item('X', mark->generation, (const unsigned char *)raw + 12U, raw_len - 12U, &xbuf, &xlen);
				free(raw);
				if (error == 0) {
					error = ol_batch_put(batch, key_buf, xbuf, xlen);
					free(xbuf);
				}
			} else {
				free(raw);
				error = ol_batch_delete(batch, key_buf);
			}

			if (error == 0) {
				touched_keys[touched_count] = strdup(key_buf);
				if (touched_keys[touched_count] == NULL)
					error = ENOMEM;
				else
					touched_count++;
			}

			if (error != 0) {
				ol_sync_free_key_list(touched_keys, touched_count);
				ol_batch_free(batch);
				if (queue != NULL)
					ol_queue_unlock(queue);
				ol_sync_free_key_list(pending_keys, pending_count);
				outcome->kind = OL_FAILED;
				return error;
			}
			ops_count++;
		}

		ol_sync_free_key_list(pending_keys, pending_count);

		if (finished != 0) {
			(void)snprintf(mark->phase, sizeof(mark->phase), "LIVE");
			mark->first = 1;
			mark->time = ol_queue_wall_now();
			error = sync_mark_put(batch, mark_key, mark);
			if (error != 0) {
				ol_sync_free_key_list(touched_keys, touched_count);
				ol_batch_free(batch);
				if (queue != NULL)
					ol_queue_unlock(queue);
				outcome->kind = OL_FAILED;
				return error;
			}
		}

		track_in_flight = 0;
		if (queue != NULL && touched_count > 0U && ol_queue_has_in_flight_locked(queue) != 0) {
			error = ol_queue_reserve_page_keys_locked(queue, touched_count);
			if (error != 0) {
				ol_sync_free_key_list(touched_keys, touched_count);
				ol_batch_free(batch);
				ol_queue_unlock(queue);
				outcome->kind = OL_FAILED;
				return error;
			}
			track_in_flight = 1;
		}

		OL_STOP("sync_before_sweep_commit");
		error = ol_db_commit(db, batch);
		if (error == 0) {
			if (track_in_flight != 0)
				ol_queue_commit_page_keys_locked(queue, (const char *const *)touched_keys, touched_count, ol_db_serial(db));
			if (queue != NULL)
				ol_queue_note_db_commit_locked(queue);
		}

		ol_batch_free(batch);
		if (queue != NULL)
			ol_queue_unlock(queue);
		ol_sync_free_key_list(touched_keys, touched_count);

		if (error != 0) {
			outcome->kind = OL_FAILED;
			return error;
		}
		OL_STOP("sync_after_sweep_commit");
	}

	return 0;
}
