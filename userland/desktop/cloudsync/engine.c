/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Cloud synchronization engine implementing sync round execution, item
 * ingestion filtering, change queueing, dependency checks, patch coalescing,
 * conflict-free uploads, and stall monitoring (engine.h).
 */

#include "userland/desktop/cloudsync/engine.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/stall.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/words.h"

#define ENGINE_TREE_ITEM_LIMIT	500000U
#define ENGINE_IDLE_WAIT_MS	60000LL

/*
 * Per-sequence stall watchdog entry stored in memory on cl_account.
 */
struct engine_stall_entry {
	uint64_t seq;
	struct ol_stall stall;
};

/*
 * Engine-owned per-account runtime state attached via account->engine_state.
 */
struct engine_state {
	pthread_mutex_t lock;
	struct engine_stall_entry *stalls;
	size_t stall_count;
	size_t stall_cap;
};

/*
 * Context passed through cl_send callbacks during one file upload.
 */
struct engine_send_ctx {
	struct cl_account *account;
	struct cl_line *line;
	uint64_t seq;
	const char *uuid;
	const char *remote_id;
	const struct cl_item *seen;
	char stall_word[32];
	int last_has_outcome;
	struct ol_outcome last_outcome;
};

/*
 * Context passed to ol_sync_run's page callback during cl_engine_round.
 */
struct engine_fetch_ctx {
	struct cl_account *account;
	struct cl_line *line;
	size_t base_db_count;
	size_t added_live;
	struct ol_page last_page;
	int has_last_page;
};

static pthread_once_t engine_line_once = PTHREAD_ONCE_INIT;
static pthread_key_t engine_line_key;

static void engine_line_key_init(void);
static struct cl_line *engine_current_line(struct cl_line *fallback);
static void engine_state_free(void *ptr);
static struct engine_state *engine_get_state(struct cl_account *account);
static void engine_stall_begin(struct cl_account *account, const struct ol_change *ch);
static int engine_stall_progress(struct cl_account *account, uint64_t seq, uint64_t confirmed, char word_out[32]);
static void engine_stall_finish(struct cl_account *account, uint64_t seq, struct ol_outcome *outcome);
static void engine_stall_drop(struct cl_account *account, uint64_t seq);

static int engine_parse_edit(const struct ol_change *ch, struct cl_edit *edit_out);
static int engine_resolve_id(struct ol_db *db, const char *id, char *out, size_t room, int *resolved_new);
static int engine_parent_exists_in_queue(struct cl_account *account, const char *parent_id);
static int engine_resolve_parent(struct cl_account *account, const char *parent, char *out, size_t room, struct ol_outcome *outcome);
static void engine_page_clear(struct ol_page *page);
static void engine_copy_outcome(struct ol_outcome *dst, struct ol_outcome *src);
static int engine_took(struct cl_account *account, const char *id, struct cl_item *item, int is_page, int *ours_copied);
static void engine_fetch_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static int engine_is_taken_locked(struct cl_account *account, const char *id, const char *self_id);
static void engine_child(struct cl_account *account, struct cl_line *line, const char *parent, const char *name, const char *self_id, char id_out[1025], struct cl_item *item_out, int *other_out, struct ol_outcome *outcome);
static int engine_already_there(const struct cl_remote *remote, const struct cl_item *item, const char *version, uint64_t size, int64_t modified, int unsure);
static int engine_is_ours(const struct cl_item *item, const char *base, const struct cl_edit *ed);
static int engine_set_settle(const char *id, const struct cl_item *item, int gone, struct ol_settle *settle);
static int engine_maybe_set_ours(const struct cl_edit *ed, struct cl_item *item);
static int engine_send_saved(void *context, char **state);
static int engine_send_save(void *context, const char *state);
static int engine_send_progress(void *context, uint64_t confirmed);
static int engine_send_last(void *context);
static int engine_open_payload(struct cl_account *account, const char *payload_name, int *fd_out);
static void engine_upload_content(struct cl_account *account, struct cl_line *line, const struct ol_change *ch, const char *id, struct cl_item *seen_item, const struct cl_edit *ed, struct cl_item *out_item, struct ol_outcome *outcome);
static void engine_do_move_step(struct cl_account *account, struct cl_line *line, const char *id, const struct cl_edit *ed, struct cl_item *cur_item, struct ol_outcome *outcome, int *binned_x);
static void engine_send_make(struct cl_account *account, struct cl_line *line, const struct ol_change *ch, const char *self_id, const struct cl_edit *ed, struct ol_settle *settle, struct ol_outcome *outcome, int *binned_x);
static void engine_send_content(struct cl_account *account, struct cl_line *line, const struct ol_change *ch, const char *id, const struct cl_edit *ed, struct ol_settle *settle, struct ol_outcome *outcome, int *binned_x);
static void engine_send_move(struct cl_account *account, struct cl_line *line, const struct ol_change *ch, const char *id, const struct cl_edit *ed, struct ol_settle *settle, struct ol_outcome *outcome, int *binned_x);
static void engine_send_remove(struct cl_account *account, struct cl_line *line, const struct ol_change *ch, const char *id, const struct cl_edit *ed, struct ol_settle *settle, struct ol_outcome *outcome);

static unsigned engine_ops_how(void *context, const struct ol_change *change);
static void engine_ops_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned engine_ops_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void engine_ops_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int engine_ops_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned engine_ops_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int engine_ops_join(void *context, struct ol_change *earlier, const struct ol_change *later);
static uint64_t engine_ops_waits(void *context, const struct ol_change *change);

/*
 * Queue operations table wired into ol_queue_open for cloudsync accounts.
 */
static const struct ol_queue_ops engine_queue_ops_table = {
	engine_ops_how,
	engine_ops_send,
	engine_ops_probe,
	engine_ops_now,
	engine_ops_same,
	engine_ops_conflict,
	engine_ops_join,
	engine_ops_waits
};

/*
 * Returns the ol_queue_ops table for cloudsync accounts.
 */
const struct ol_queue_ops *
cl_engine_queue_ops(void)
{
	return &engine_queue_ops_table;
}

/*
 * Binds line as the calling thread's remote transport descriptor.
 */
void
cl_engine_set_line(
	struct cl_line *line)
{
	(void)pthread_once(&engine_line_once, engine_line_key_init);
	(void)pthread_setspecific(engine_line_key, line);
}

/*
 * Adds a change under the account lock, setting edit->early, encoding the
 * object key, queuing into ol_queue, and refreshing tree and order.
 */
int
cl_engine_add(
	struct cl_account *account,
	struct ol_change *change,
	struct cl_edit *edit,
	uint64_t *seq)
{
	char qobj[OL_DB_KEY_MAX + 1U];
	char *patch_txt;
	size_t patch_len;
	struct mj_value *patch_val;
	struct ol_change qch;
	uint64_t added_seq;
	int error;

	/* Validates arguments and initializes optional sequence output. */
	if (seq != NULL)
		*seq = 0ULL;
	if (account == NULL || change == NULL || edit == NULL ||
	    change->object == NULL || change->object[0] == '\0')
		return EINVAL;

	/* Encodes persistent object ids to i/drive/... while keeping new-... intact. */
	error = cl_account_encode_object(change->object, qobj, sizeof(qobj));
	if (error != 0)
		return error;

	/* Computes edit->early against the account's live order index. */
	edit->early = cl_order_early(account->order, change->object, edit);

	/* Serializes edit into the queue change's JSON patch. */
	patch_txt = NULL;
	patch_len = 0U;
	error = cl_edit_store(edit, &patch_txt, &patch_len);
	if (error != 0)
		return error;
	patch_val = NULL;
	error = ol_json_parse(patch_txt, patch_len, &patch_val);
	free(patch_txt);
	if (error != 0)
		return error;

	qch = *change;
	qch.object = qobj;
	qch.op = edit->op;
	qch.patch = patch_val;

	/* Enqueues the change and tracks debounce timing on new queue additions. */
	added_seq = 0ULL;
	error = ol_queue_add(account->queue, &qch, &added_seq);
	mj_free(patch_val);
	if (error != 0)
		return error;

	if (added_seq != 0ULL)
		cl_account_note_add(account);

	/* Pulls committed database updates immediately into order and tree. */
	cl_account_unlock(account);
	cl_account_lock(account);

	if (seq != NULL)
		*seq = added_seq;
	return 0;
}

/*
 * Executes one incremental or full sync round for stream "drive", keeping
 * tree untouched inside page fetches and enforcing the 500,000-item ceiling.
 */
int
cl_engine_round(
	struct cl_account *account,
	struct cl_line *line,
	int *again,
	struct ol_outcome *outcome)
{
	struct engine_fetch_ctx ctx;
	struct cl_line local_line;
	struct ol_cancel *cancel;
	void *root_val;
	size_t root_len;
	int need_root;
	int error;

	/* Clears output indicators and validates inputs. */
	if (again != NULL)
		*again = 0;
	if (outcome == NULL)
		return EINVAL;
	ol_outcome_clear(outcome);
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;

	if (account == NULL || account->db == NULL || account->remote == NULL) {
		outcome->kind = OL_FAILED;
		return EINVAL;
	}

	if (line != NULL) {
		local_line = *line;
	} else {
		memset(&local_line, 0, sizeof(local_line));
	}
	cancel = local_line.cancel;

	/* Discovers and persists k/root on first sync before fetching delta pages. */
	root_val = NULL;
	root_len = 0U;
	need_root = 0;
	error = ol_db_get(account->db, "k/root", &root_val, &root_len);
	if (error == ENOENT) {
		need_root = 1;
	} else if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	} else {
		free(root_val);
	}

	if (need_root != 0) {
		char root_id[1025];
		struct ol_batch *batch;

		memset(root_id, 0, sizeof(root_id));
		account->remote->root(account->remote_ctx, &local_line, root_id, outcome);
		if (outcome->kind != OL_DONE)
			return 0;
		if (root_id[0] == '\0') {
			outcome->kind = OL_BROKEN;
			return 0;
		}
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_put(batch, "k/root", root_id, strlen(root_id));
			if (error == 0)
				error = ol_db_commit(account->db, batch);
			ol_batch_free(batch);
		}
		if (error != 0) {
			outcome->kind = OL_FAILED;
			return error;
		}
		cl_account_lock(account);
		cl_account_unlock(account);
	}

	/* Runs ol_sync_run over stream "drive" using engine_fetch_page. */
	memset(&ctx, 0, sizeof(ctx));
	ctx.account = account;
	ctx.line = &local_line;
	ctx.base_db_count = ol_db_count(account->db, "i/drive/");

	error = ol_sync_run(account->db,
			    account->queue,
			    "drive",
			    account->root_id,
			    engine_fetch_page,
			    &ctx,
			    cancel,
			    again,
			    outcome);

	if (ctx.has_last_page != 0) {
		engine_page_clear(&ctx.last_page);
		ctx.has_last_page = 0;
	}

	/* Syncs committed page changes into account tree and order on completion. */
	cl_account_lock(account);
	if (error == 0 && outcome->kind == OL_DONE)
		account->need_round = 0;
	cl_account_unlock(account);

	if (error == 0 && outcome->kind == OL_DONE)
		cl_account_wake_senders(account);

	return error;
}

/*
 * Waits out any active add-coalescing delay and runs one pass of ol_queue_run
 * on the calling sender thread.
 */
int
cl_engine_sender_step(
	struct cl_account *account,
	struct cl_line *line,
	int64_t *next_time,
	int *again)
{
	struct cl_line *prev_line;
	struct ol_cancel *cancel;
	int error;

	if (next_time != NULL)
		*next_time = 0;
	if (again != NULL)
		*again = 0;
	if (account == NULL || account->queue == NULL)
		return EINVAL;

	/* Honors the 2s idle / 10s cap coalescing window before sending. */
	error = cl_account_wait_sender(account, 0LL, 0LL);
	if (error != 0)
		return error;

	(void)pthread_once(&engine_line_once, engine_line_key_init);
	prev_line = (struct cl_line *)pthread_getspecific(engine_line_key);
	(void)pthread_setspecific(engine_line_key, line);

	cancel = (line != NULL) ? line->cancel : NULL;
	error = ol_queue_run(account->queue, cancel, next_time, again);

	(void)pthread_setspecific(engine_line_key, prev_line);

	/* Triggers an immediate sync round when a finished change binned x. */
	if (error == 0) {
		int do_round;

		cl_account_lock(account);
		do_round = account->need_round;
		account->need_round = 0;
		cl_account_unlock(account);
		if (do_round != 0) {
			struct ol_outcome round_out;
			int round_again;

			memset(&round_out, 0, sizeof(round_out));
			round_again = 0;
			(void)cl_engine_round(account, line, &round_again, &round_out);
			ol_outcome_clear(&round_out);
		}
	}
	return error;
}

/*
 * Runs the continuous sender worker loop for one upload/worker thread until
 * cl_account_stop is signaled.
 */
int
cl_engine_sender_loop(
	struct cl_account *account,
	struct cl_line *line)
{
	int error;

	if (account == NULL || account->queue == NULL)
		return EINVAL;

	for (;;) {
		uint64_t gen;
		int64_t next_time;
		int again;
		int64_t wait_ms;
		int64_t now;

		if (account->stop != 0)
			return 0;

		gen = cl_account_send_gen(account);
		next_time = 0;
		again = 0;
		error = cl_engine_sender_step(account, line, &next_time, &again);
		if (error == ECANCELED)
			return 0;
		if (error != 0)
			return error;

		if (again != 0)
			continue;

		wait_ms = ENGINE_IDLE_WAIT_MS;
		if (next_time > 0) {
			now = cl_account_mono_now(account);
			if (next_time <= now)
				wait_ms = 0;
			else if (next_time - now < wait_ms)
				wait_ms = next_time - now;
		}
		if (wait_ms > 0) {
			error = cl_account_wait_sender(account, gen, wait_ms);
			if (error == ECANCELED)
				return 0;
			if (error != 0)
				return error;
		}
	}
}

/* Initializes the thread-local cl_line key once. */
static void
engine_line_key_init(void)
{
	(void)pthread_key_create(&engine_line_key, NULL);
}

/* Returns the calling thread's cl_line or fallback. */
static struct cl_line *
engine_current_line(
	struct cl_line *fallback)
{
	struct cl_line *line;

	(void)pthread_once(&engine_line_once, engine_line_key_init);
	line = (struct cl_line *)pthread_getspecific(engine_line_key);
	if (line != NULL)
		return line;
	memset(fallback, 0, sizeof(*fallback));
	return fallback;
}

/* Releases engine_state attached to account. */
static void
engine_state_free(
	void *ptr)
{
	struct engine_state *st;

	st = (struct engine_state *)ptr;
	if (st == NULL)
		return;
	free(st->stalls);
	(void)pthread_mutex_destroy(&st->lock);
	free(st);
}

/* Returns or lazily allocates account's engine_state. */
static struct engine_state *
engine_get_state(
	struct cl_account *account)
{
	struct engine_state *st;

	if (account == NULL)
		return NULL;

	(void)pthread_mutex_lock(&account->lock);
	st = (struct engine_state *)account->engine_state;
	if (st == NULL) {
		st = calloc(1U, sizeof(*st));
		if (st != NULL) {
			if (pthread_mutex_init(&st->lock, NULL) != 0) {
				free(st);
				st = NULL;
			} else {
				account->engine_state = st;
				account->engine_free = engine_state_free;
			}
		}
	}
	(void)pthread_mutex_unlock(&account->lock);
	return st;
}

/* Initializes or resets stall tracking when a send attempt begins. */
static void
engine_stall_begin(
	struct cl_account *account,
	const struct ol_change *ch)
{
	struct engine_state *st;
	struct engine_stall_entry *ent;
	size_t i;
	int64_t now;
	const struct ol_word *w;

	st = engine_get_state(account);
	if (st == NULL)
		return;

	now = cl_account_mono_now(account);
	(void)pthread_mutex_lock(&st->lock);

	ent = NULL;
	for (i = 0U; i < st->stall_count; i++) {
		if (st->stalls[i].seq == ch->seq) {
			ent = &st->stalls[i];
			break;
		}
	}
	if (ent == NULL) {
		if (st->stall_count == st->stall_cap) {
			size_t new_cap;
			struct engine_stall_entry *grown;

			new_cap = (st->stall_cap == 0U) ? 16U : st->stall_cap * 2U;
			grown = realloc(st->stalls, new_cap * sizeof(*grown));
			if (grown == NULL) {
				(void)pthread_mutex_unlock(&st->lock);
				return;
			}
			st->stalls = grown;
			st->stall_cap = new_cap;
		}
		ent = &st->stalls[st->stall_count++];
		ent->seq = ch->seq;
		ol_stall_new(&ent->stall);
	} else {
		w = ol_word_find(ch->error);
		if ((w->flags & OL_WORD_AUTO) != 0U ||
		    (ch->restart != 0 && ch->attempts == 0U)) {
			ol_stall_retry(&ent->stall);
		}
	}

	ol_stall_begin(&ent->stall, now, 0ULL);
	(void)pthread_mutex_unlock(&st->lock);
}

/* Records confirmed upload progress and reports non-zero when stalled/failing. */
static int
engine_stall_progress(
	struct cl_account *account,
	uint64_t seq,
	uint64_t confirmed,
	char word_out[32])
{
	struct engine_state *st;
	size_t i;
	int64_t now;
	const char *state_word;

	word_out[0] = '\0';
	st = engine_get_state(account);
	if (st == NULL)
		return 0;

	now = cl_account_mono_now(account);
	(void)pthread_mutex_lock(&st->lock);

	for (i = 0U; i < st->stall_count; i++) {
		if (st->stalls[i].seq == seq) {
			ol_stall_at(&st->stalls[i].stall, now, confirmed);
			state_word = ol_stall_state(&st->stalls[i].stall, now);
			if (state_word != NULL) {
				(void)snprintf(word_out, 32U, "%s", state_word);
				(void)pthread_mutex_unlock(&st->lock);
				return 1;
			}
			break;
		}
	}

	(void)pthread_mutex_unlock(&st->lock);
	return 0;
}

/* Updates stall state after an upload returns and converts stalls to REFUSED. */
static void
engine_stall_finish(
	struct cl_account *account,
	uint64_t seq,
	struct ol_outcome *outcome)
{
	struct engine_state *st;
	size_t i;
	int64_t now;
	const char *state_word;

	if (outcome->kind == OL_DONE) {
		engine_stall_drop(account, seq);
		return;
	}

	st = engine_get_state(account);
	if (st == NULL)
		return;

	now = cl_account_mono_now(account);
	(void)pthread_mutex_lock(&st->lock);

	for (i = 0U; i < st->stall_count; i++) {
		if (st->stalls[i].seq != seq)
			continue;

		if (outcome->kind == OL_WAIT || outcome->kind == OL_SERVER ||
		    outcome->kind == OL_OFFLINE || outcome->kind == OL_SIGN_IN ||
		    outcome->kind == OL_DENIED || outcome->kind == OL_FULL ||
		    outcome->kind == OL_CANCELLED) {
			/* Pauses and waits never count toward the 5-minute stall limit. */
			ol_stall_run(&st->stalls[i].stall, now, 0);
		} else if (outcome->kind == OL_UNKNOWN ||
			   outcome->kind == OL_BROKEN ||
			   outcome->kind == OL_FAILED) {
			ol_stall_failed(&st->stalls[i].stall, now);
			state_word = ol_stall_state(&st->stalls[i].stall, now);
			if (state_word != NULL) {
				outcome->kind = OL_REFUSED;
				(void)snprintf(outcome->word, sizeof(outcome->word), "%s", state_word);
			}
		}
		break;
	}

	(void)pthread_mutex_unlock(&st->lock);
}

/* Removes any in-memory stall entry for seq after completion. */
static void
engine_stall_drop(
	struct cl_account *account,
	uint64_t seq)
{
	struct engine_state *st;
	size_t i;

	st = engine_get_state(account);
	if (st == NULL)
		return;

	(void)pthread_mutex_lock(&st->lock);
	for (i = 0U; i < st->stall_count; i++) {
		if (st->stalls[i].seq == seq) {
			st->stalls[i] = st->stalls[st->stall_count - 1U];
			st->stall_count--;
			break;
		}
	}
	(void)pthread_mutex_unlock(&st->lock);
}

/* Parses struct cl_edit from ch->patch. */
static int
engine_parse_edit(
	const struct ol_change *ch,
	struct cl_edit *edit_out)
{
	char *txt;
	size_t len;
	int error;

	memset(edit_out, 0, sizeof(*edit_out));
	edit_out->modified = -1;
	if (ch == NULL || ch->patch == NULL)
		return EINVAL;

	txt = NULL;
	len = 0U;
	error = ol_json_write(ch->patch, &txt, &len);
	if (error != 0)
		return error;
	error = cl_edit_read(txt, len, edit_out);
	free(txt);
	return error;
}

/* Resolves i/drive/... or new-... (through a/) into a raw service id. */
static int
engine_resolve_id(
	struct ol_db *db,
	const char *id,
	char *out,
	size_t room,
	int *resolved_new)
{
	char raw_buf[1025];
	char akey[OL_DB_KEY_MAX + 1U];
	void *val;
	size_t len;
	int error;

	if (resolved_new != NULL)
		*resolved_new = 1;
	if (room == 0U)
		return EINVAL;
	out[0] = '\0';
	if (id == NULL || id[0] == '\0')
		return 0;

	error = cl_account_decode_item_key(id, raw_buf, sizeof(raw_buf));
	if (error != 0)
		return error;

	if (strncmp(raw_buf, "new-", 4U) == 0) {
		size_t rlen;

		rlen = strlen(raw_buf);
		if (2U + rlen >= sizeof(akey))
			return EMSGSIZE;
		memcpy(akey, "a/", 2U);
		memcpy(akey + 2U, raw_buf, rlen + 1U);
		val = NULL;
		len = 0U;
		error = ol_db_get(db, akey, &val, &len);
		if (error == 0) {
			char tmp[OL_DB_KEY_MAX + 1U];

			if (len > 0U && len < sizeof(tmp)) {
				memcpy(tmp, val, len);
				tmp[len] = '\0';
				free(val);
				return cl_account_decode_item_key(tmp, out, room);
			}
			free(val);
		} else if (error != ENOENT) {
			return error;
		}
		if (resolved_new != NULL)
			*resolved_new = 0;
	}

	if (strlen(raw_buf) + 1U > room)
		return EMSGSIZE;
	(void)snprintf(out, room, "%s", raw_buf);
	return 0;
}

/* Reports 1 when a queued change creating new-... parent_id still exists. */
static int
engine_parent_exists_in_queue(
	struct cl_account *account,
	const char *parent_id)
{
	size_t at;
	const struct cl_change *ch;
	int exists;

	cl_account_lock(account);
	at = 0U;
	ch = NULL;
	exists = (cl_order_of(account->order, parent_id, &at, &ch) == 0) ? 1 : 0;
	cl_account_unlock(account);
	return exists;
}

/* Resolves edit->parent and reports OL_REFUSED("gone") when a new- parent vanished. */
static int
engine_resolve_parent(
	struct cl_account *account,
	const char *parent,
	char *out,
	size_t room,
	struct ol_outcome *outcome)
{
	int resolved_new;
	int error;

	resolved_new = 1;
	error = engine_resolve_id(account->db, parent, out, room, &resolved_new);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	}
	if (resolved_new == 0 && engine_parent_exists_in_queue(account, out) == 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "gone");
		return ENOENT;
	}
	return 0;
}

/* Frees all heap buffers attached to an ol_page populated by remote->page. */
static void
engine_page_clear(
	struct ol_page *page)
{
	size_t i;

	if (page == NULL)
		return;
	for (i = 0U; i < page->count; i++) {
		free(page->items[i].id);
		free(page->items[i].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	if (page->extra != NULL)
		ol_batch_free(page->extra);
	memset(page, 0, sizeof(*page));
}

/* Moves src outcome into dst safely. */
static void
engine_copy_outcome(
	struct ol_outcome *dst,
	struct ol_outcome *src)
{
	ol_outcome_clear(dst);
	*dst = *src;
	memset(src, 0, sizeof(*src));
	src->reply.content_start = -1;
	src->reply.content_total = -1;
}

/*
 * Single entry point for every service item received via page, send, now, or
 * conflict: preserves local ours when version matches, and on page items
 * forgets stale unused copies when size or mtime changed under the same version.
 */
static int
engine_took(
	struct cl_account *account,
	const char *id,
	struct cl_item *item,
	int is_page,
	int *ours_copied)
{
	char ikey[OL_DB_KEY_MAX + 1U];
	void *raw;
	size_t raw_len;
	int gone;
	struct cl_item old_item;
	int has_old;
	int same_ver;
	int changed_meta;
	struct cl_copy copy;
	int has_copy;
	int error;

	if (ours_copied != NULL)
		*ours_copied = 0;
	if (account == NULL || id == NULL || id[0] == '\0' || item == NULL)
		return 0;

	if (ol_key(ikey, sizeof(ikey), "drive", id) != 0)
		return 0;

	has_old = 0;
	memset(&old_item, 0, sizeof(old_item));
	raw = NULL;
	raw_len = 0U;
	gone = 0;
	error = ol_item_get(account->db, ikey, &raw, &raw_len, &gone);
	if (error == 0) {
		if (gone == 0 && cl_item_read(raw, raw_len, &old_item) == 0)
			has_old = 1;
		free(raw);
	}

	/* Preserves ours across updates that leave the service version unchanged. */
	same_ver = 0;
	if (has_old != 0 && old_item.version != NULL && old_item.version[0] != '\0' &&
	    item->version != NULL && strcmp(old_item.version, item->version) == 0) {
		same_ver = 1;
		if (old_item.ours != NULL && old_item.ours[0] != '\0' &&
		    (item->ours == NULL || item->ours[0] == '\0')) {
			free(item->ours);
			item->ours = strdup(old_item.ours);
			if (item->ours == NULL) {
				cl_item_clear(&old_item);
				return ENOMEM;
			}
			if (ours_copied != NULL)
				*ours_copied = 1;
		}
	}

	/* On page ingestion, drops cached copies if size/mtime changed under same version. */
	if (is_page != 0 && account->store != NULL) {
		memset(&copy, 0, sizeof(copy));
		has_copy = (cl_store_copy(account->store, id, &copy) == 0) ? 1 : 0;
		changed_meta = 0;
		if (same_ver != 0 && (old_item.size != item->size || old_item.modified != item->modified))
			changed_meta = 1;
		if (has_copy != 0 && copy.version != NULL && item->version != NULL &&
		    strcmp(copy.version, item->version) == 0 && copy.size != item->size) {
			changed_meta = 1;
		}

		if (has_copy != 0 && changed_meta != 0) {
			struct cl_write wr;
			int busy;

			busy = 0;
			if (account->hooks.open != NULL &&
			    account->hooks.open(account->hooks.context, id) != 0) {
				busy = 1;
			}
			if (busy == 0 && cl_store_write_of(account->store, id, &wr) == 0) {
				cl_write_clear(&wr);
				busy = 1;
			}
			if (busy == 0 && account->queue != NULL) {
				uint64_t after;
				struct ol_change qch;

				after = 0ULL;
				for (;;) {
					char rkey[OL_DB_KEY_MAX + 1U];
					char robj[1025];

					memset(&qch, 0, sizeof(qch));
					if (ol_queue_next(account->queue, NULL, after, &qch) != 0)
						break;
					after = qch.seq;
					if (qch.object != NULL && qch.object[0] != '\0' &&
					    engine_resolve_id(account->db, qch.object, robj, sizeof(robj), NULL) == 0 &&
					    strcmp(robj, id) == 0) {
						busy = 1;
					}
					(void)rkey;
					ol_change_clear(&qch);
					if (busy != 0)
						break;
				}
			}
			if (busy == 0)
				(void)cl_store_forget(account->store, id, copy.file);
		}
		if (has_copy != 0)
			cl_copy_clear(&copy);
	}

	cl_item_clear(&old_item);
	return 0;
}

/*
 * ol_sync_run fetch callback: calls remote->page without touching tree,
 * enforces the 500k item limit, and runs engine_took on every live item.
 */
static void
engine_fetch_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct engine_fetch_ctx *ctx;
	size_t i;

	ctx = (struct engine_fetch_ctx *)context;
	if (ctx->has_last_page != 0) {
		engine_page_clear(&ctx->last_page);
		ctx->has_last_page = 0;
	}

	ctx->account->remote->page(ctx->account->remote_ctx, ctx->line, mark, whole, page, outcome);
	if (outcome->kind != OL_DONE)
		return;

	ctx->last_page = *page;
	ctx->has_last_page = 1;

	/* Enforces the 500,000 service-item ceiling without touching tree. */
	for (i = 0U; i < page->count; i++) {
		char ikey[OL_DB_KEY_MAX + 1U];
		void *val;
		size_t vlen;

		if (page->items[i].gone != 0 || page->items[i].id == NULL)
			continue;
		if (ol_key(ikey, sizeof(ikey), "drive", page->items[i].id) == 0) {
			val = NULL;
			vlen = 0U;
			if (ol_db_get(ctx->account->db, ikey, &val, &vlen) == ENOENT) {
				ctx->added_live++;
			} else {
				free(val);
			}
		}
		if (ctx->base_db_count + ctx->added_live > ENGINE_TREE_ITEM_LIMIT) {
			ctx->account->crowded = 1;
			ol_outcome_clear(outcome);
			outcome->kind = OL_FAILED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "crowded");
			engine_page_clear(&ctx->last_page);
			ctx->has_last_page = 0;
			memset(page, 0, sizeof(*page));
			return;
		}
	}

	/* Filters every live page item through engine_took before DB commit. */
	for (i = 0U; i < page->count; i++) {
		struct cl_item ci;
		int ours_copied;

		if (page->items[i].gone != 0 || page->items[i].id == NULL)
			continue;
		memset(&ci, 0, sizeof(ci));
		if (cl_item_read(page->items[i].value, page->items[i].length, &ci) != 0)
			continue;
		ours_copied = 0;
		if (engine_took(ctx->account, page->items[i].id, &ci, 1, &ours_copied) == 0 &&
		    ours_copied != 0) {
			char *new_json;
			size_t new_len;

			new_json = NULL;
			new_len = 0U;
			if (cl_item_store(&ci, &new_json, &new_len) == 0) {
				free(page->items[i].value);
				page->items[i].value = new_json;
				page->items[i].length = new_len;
			}
		}
		cl_item_clear(&ci);
	}
	ctx->last_page = *page;
}

/* Reports 1 under account->lock if id belongs to another local object/write. */
static int
engine_is_taken_locked(
	struct cl_account *account,
	const char *id,
	const char *self_id)
{
	char res_self[1025];
	struct cl_write wr;

	if (cl_order_taken(account->order, id, self_id) != 0)
		return 1;

	res_self[0] = '\0';
	if (self_id != NULL && self_id[0] != '\0')
		(void)engine_resolve_id(account->db, self_id, res_self, sizeof(res_self), NULL);

	if (account->store != NULL && cl_store_write_of(account->store, id, &wr) == 0) {
		cl_write_clear(&wr);
		if (res_self[0] == '\0' || strcmp(id, res_self) != 0)
			return 1;
	}
	return 0;
}

/*
 * Looks up (parent, name) on the remote service, filters through engine_took,
 * and marks *other_out = 1 if the found id belongs to another local change or write.
 */
static void
engine_child(
	struct cl_account *account,
	struct cl_line *line,
	const char *parent,
	const char *name,
	const char *self_id,
	char id_out[1025],
	struct cl_item *item_out,
	int *other_out,
	struct ol_outcome *outcome)
{
	id_out[0] = '\0';
	memset(item_out, 0, sizeof(*item_out));
	*other_out = 0;

	account->remote->child(account->remote_ctx, line, parent, name, id_out, item_out, outcome);
	if (outcome->kind != OL_DONE)
		return;

	(void)engine_took(account, id_out, item_out, 0, NULL);

	cl_account_lock(account);
	*other_out = engine_is_taken_locked(account, id_out, self_id);
	cl_account_unlock(account);
}

/*
 * Single predicate for "already at the service": matching version/ours, same
 * byte size, and (SHA-256 service OR unsure OR matching mtime in seconds).
 */
static int
engine_already_there(
	const struct cl_remote *remote,
	const struct cl_item *item,
	const char *version,
	uint64_t size,
	int64_t modified,
	int unsure)
{
	if (item == NULL || version == NULL || version[0] == '\0')
		return 0;
	if (cl_item_same(item, version) == 0)
		return 0;
	if (item->size != size)
		return 0;
	if (remote->hash == 's' || unsure != 0)
		return 1;
	if (item->modified == modified)
		return 1;
	return 0;
}

/* Reports 1 when item's version/ours matches base or any prior sent snapshot. */
static int
engine_is_ours(
	const struct cl_item *item,
	const char *base,
	const struct cl_edit *ed)
{
	unsigned i;

	if (base != NULL && base[0] != '\0' && cl_item_same(item, base) != 0)
		return 1;
	if (ed != NULL) {
		for (i = 0U; i < ed->sent_count; i++) {
			if (ed->sent[i].version != NULL && ed->sent[i].version[0] != '\0' &&
			    cl_item_same(item, ed->sent[i].version) != 0) {
				return 1;
			}
		}
	}
	return 0;
}

/* Populates settle with encoded i/drive/<id> key and serialized item. */
static int
engine_set_settle(
	const char *id,
	const struct cl_item *item,
	int gone,
	struct ol_settle *settle)
{
	char ikey[OL_DB_KEY_MAX + 1U];
	char *json;
	size_t len;
	int error;

	error = ol_key(ikey, sizeof(ikey), "drive", id);
	if (error != 0)
		return error;

	free(settle->key);
	free(settle->value);
	settle->key = strdup(ikey);
	settle->value = NULL;
	settle->length = 0U;
	settle->gone = gone;
	if (settle->key == NULL)
		return ENOMEM;

	if (gone != 0 || item == NULL)
		return 0;

	json = NULL;
	len = 0U;
	error = cl_item_store(item, &json, &len);
	if (error != 0)
		return error;
	settle->value = json;
	settle->length = len;
	return 0;
}

/* Stamps item->ours = ed->version if a file upload returned a rewritten version. */
static int
engine_maybe_set_ours(
	const struct cl_edit *ed,
	struct cl_item *item)
{
	if (ed == NULL || ed->folder != 0 || item == NULL)
		return 0;
	if (ed->version == NULL || ed->version[0] == '\0')
		return 0;
	if (item->version != NULL && strcmp(item->version, ed->version) == 0)
		return 0;
	free(item->ours);
	item->ours = strdup(ed->version);
	if (item->ours == NULL)
		return ENOMEM;
	return 0;
}

/* Reads k/send/<uuid> checkpoint string from db for resumable uploads. */
static int
engine_send_saved(
	void *context,
	char **state)
{
	struct engine_send_ctx *sctx;
	char key[OL_DB_KEY_MAX + 1U];
	void *val;
	size_t len;
	int error;

	sctx = (struct engine_send_ctx *)context;
	if (state == NULL)
		return EINVAL;
	*state = NULL;

	(void)snprintf(key, sizeof(key), "k/send/%s", sctx->uuid);
	val = NULL;
	len = 0U;
	error = ol_db_get(sctx->account->db, key, &val, &len);
	if (error != 0)
		return error;
	*state = (char *)val;
	return 0;
}

/* Persists k/send/<uuid> checkpoint string to db during an upload. */
static int
engine_send_save(
	void *context,
	const char *state)
{
	struct engine_send_ctx *sctx;
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	int error;

	sctx = (struct engine_send_ctx *)context;
	(void)snprintf(key, sizeof(key), "k/send/%s", sctx->uuid);

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	if (state != NULL)
		error = ol_batch_put(batch, key, state, strlen(state));
	else
		error = ol_batch_delete(batch, key);
	if (error == 0)
		error = ol_db_commit(sctx->account->db, batch);
	ol_batch_free(batch);
	return error;
}

/* Feeds upload progress into ol_stall and signals stop on stall/failure. */
static int
engine_send_progress(
	void *context,
	uint64_t confirmed)
{
	struct engine_send_ctx *sctx;

	sctx = (struct engine_send_ctx *)context;
	if (engine_stall_progress(sctx->account, sctx->seq, confirmed, sctx->stall_word) != 0)
		return EAGAIN;
	return 0;
}

/* Re-checks remote version before uploading the final chunk of an existing file. */
static int
engine_send_last(
	void *context)
{
	struct engine_send_ctx *sctx;
	struct cl_item cur;
	struct ol_outcome out;

	sctx = (struct engine_send_ctx *)context;
	if (sctx->remote_id == NULL || sctx->seen == NULL)
		return 0;

	memset(&cur, 0, sizeof(cur));
	memset(&out, 0, sizeof(out));
	out.reply.content_start = -1;
	out.reply.content_total = -1;
	sctx->account->remote->item(sctx->account->remote_ctx,
				    sctx->line,
				    sctx->remote_id,
				    &cur,
				    &out);
	if (out.kind == OL_MISSING) {
		cl_item_clear(&cur);
		ol_outcome_clear(&out);
		ol_outcome_clear(&sctx->last_outcome);
		sctx->last_outcome.kind = OL_CONFLICT;
		sctx->last_has_outcome = 1;
		return ESTALE;
	}
	if (out.kind != OL_DONE) {
		cl_item_clear(&cur);
		engine_copy_outcome(&sctx->last_outcome, &out);
		sctx->last_has_outcome = 1;
		return EIO;
	}
	ol_outcome_clear(&out);

	(void)engine_took(sctx->account, sctx->remote_id, &cur, 0, NULL);
	if (sctx->seen->version != NULL && sctx->seen->version[0] != '\0' &&
	    cl_item_same(&cur, sctx->seen->version) == 0) {
		cl_item_clear(&cur);
		ol_outcome_clear(&sctx->last_outcome);
		sctx->last_outcome.kind = OL_CONFLICT;
		sctx->last_has_outcome = 1;
		return ESTALE;
	}
	cl_item_clear(&cur);
	return 0;
}

/* Opens payload/<payload_name> read-only for upload streaming. */
static int
engine_open_payload(
	struct cl_account *account,
	const char *payload_name,
	int *fd_out)
{
	char path[4096];
	int fd;

	*fd_out = -1;
	if (account->directory == NULL || payload_name == NULL || payload_name[0] == '\0')
		return ENOENT;
	(void)snprintf(path, sizeof(path), "%s/payload/%s", account->directory, payload_name);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return errno;
	*fd_out = fd;
	return 0;
}

/* Uploads file bytes to an existing remote id using cl_send and stall tracking. */
static void
engine_upload_content(
	struct cl_account *account,
	struct cl_line *line,
	const struct ol_change *ch,
	const char *id,
	struct cl_item *seen_item,
	const struct cl_edit *ed,
	struct cl_item *out_item,
	struct ol_outcome *outcome)
{
	struct engine_send_ctx sctx;
	struct cl_send send_arg;
	int fd;
	int error;

	fd = -1;
	error = engine_open_payload(account, ch->payload, &fd);
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "source");
		return;
	}

	memset(&sctx, 0, sizeof(sctx));
	sctx.account = account;
	sctx.line = line;
	sctx.seq = ch->seq;
	sctx.uuid = ch->uuid;
	sctx.remote_id = id;
	sctx.seen = seen_item;
	sctx.last_outcome.reply.content_start = -1;
	sctx.last_outcome.reply.content_total = -1;

	memset(&send_arg, 0, sizeof(send_arg));
	send_arg.uuid = ch->uuid;
	send_arg.source = fd;
	send_arg.size = ch->payload_size;
	send_arg.version = ed->version;
	send_arg.modified = ed->modified;
	send_arg.restart = ch->restart;
	send_arg.saved = engine_send_saved;
	send_arg.save = engine_send_save;
	send_arg.progress = engine_send_progress;
	send_arg.last = engine_send_last;
	send_arg.context = &sctx;

	engine_stall_begin(account, ch);
	account->remote->content(account->remote_ctx,
				 line,
				 id,
				 seen_item,
				 &send_arg,
				 out_item,
				 outcome);
	(void)close(fd);

	if (sctx.last_has_outcome != 0 &&
	    (outcome->kind == OL_CONFLICT || outcome->kind == OL_BROKEN || outcome->kind == OL_FAILED)) {
		engine_copy_outcome(outcome, &sctx.last_outcome);
	}
	ol_outcome_clear(&sctx.last_outcome);

	if (sctx.stall_word[0] != '\0') {
		ol_outcome_clear(outcome);
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", sctx.stall_word);
	} else {
		engine_stall_finish(account, ch->seq, outcome);
	}

	if (outcome->kind == OL_DONE) {
		(void)engine_took(account, id, out_item, 0, NULL);
		(void)engine_maybe_set_ours(ed, out_item);
	}
}

/*
 * Executes the MOVE part of a MOVE or CONTENT change: bins verified replaces
 * target x if present, then calls remote->change when parent/name/mtime differ.
 */
static void
engine_do_move_step(
	struct cl_account *account,
	struct cl_line *line,
	const char *id,
	const struct cl_edit *ed,
	struct cl_item *cur_item,
	struct ol_outcome *outcome,
	int *binned_x)
{
	char eff_parent[1025];
	const char *eff_name;
	struct cl_edit move_ed;
	struct cl_item next_item;
	int need_change;

	*binned_x = 0;
	eff_parent[0] = '\0';
	if (ed->parent != NULL && ed->parent[0] != '\0') {
		if (engine_resolve_parent(account, ed->parent, eff_parent, sizeof(eff_parent), outcome) != 0)
			return;
	}
	eff_name = (ed->name != NULL && ed->name[0] != '\0') ? ed->name : NULL;
	if (eff_name != NULL) {
		const char *refused;

		refused = cl_name_refused(account->remote->names, eff_name);
		if (refused != NULL) {
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "%s", refused);
			return;
		}
	}

	/* Bins replacement target x after verifying it still matches replaces_version/sent. */
	if (ed->replaces != NULL && ed->replaces[0] != '\0') {
		char x_id[1025];
		int x_resolved;

		x_resolved = 1;
		if (engine_resolve_id(account->db, ed->replaces, x_id, sizeof(x_id), &x_resolved) != 0) {
			outcome->kind = OL_FAILED;
			return;
		}
		if (x_resolved != 0) {
			struct cl_item x_item;
			struct ol_outcome x_out;

			memset(&x_item, 0, sizeof(x_item));
			memset(&x_out, 0, sizeof(x_out));
			x_out.reply.content_start = -1;
			x_out.reply.content_total = -1;
			account->remote->item(account->remote_ctx, line, x_id, &x_item, &x_out);
			if (x_out.kind == OL_DONE) {
				int matches_x;

				(void)engine_took(account, x_id, &x_item, 0, NULL);
				matches_x = engine_is_ours(&x_item, ed->replaces_version, ed);
				if (matches_x == 0) {
					cl_item_clear(&x_item);
					ol_outcome_clear(&x_out);
					outcome->kind = OL_CONFLICT;
					return;
				}
				ol_outcome_clear(&x_out);
				account->remote->bin(account->remote_ctx, line, x_id, &x_item, &x_out);
				cl_item_clear(&x_item);
				if (x_out.kind == OL_MISSING)
					x_out.kind = OL_DONE;
				if (x_out.kind != OL_DONE) {
					engine_copy_outcome(outcome, &x_out);
					return;
				}
				*binned_x = 1;
			} else if (x_out.kind != OL_MISSING) {
				engine_copy_outcome(outcome, &x_out);
				return;
			}
			ol_outcome_clear(&x_out);
		}
	}

	/* Calls remote->change only when parent, name, or mtime actually differs. */
	need_change = 0;
	if (eff_parent[0] != '\0' &&
	    (cur_item->parent == NULL || strcmp(eff_parent, cur_item->parent) != 0)) {
		need_change = 1;
	}
	if (eff_name != NULL &&
	    (cur_item->name == NULL || strcmp(eff_name, cur_item->name) != 0)) {
		need_change = 1;
	}
	if (ed->modified >= 0 && cur_item->modified != ed->modified)
		need_change = 1;

	if (need_change == 0) {
		outcome->kind = OL_DONE;
		return;
	}

	memset(&move_ed, 0, sizeof(move_ed));
	move_ed.op = CL_MOVE;
	move_ed.folder = ed->folder;
	move_ed.parent = eff_parent[0] != '\0' ? eff_parent : NULL;
	move_ed.name = (char *)eff_name;
	move_ed.modified = ed->modified;

	memset(&next_item, 0, sizeof(next_item));
	account->remote->change(account->remote_ctx,
				line,
				id,
				cur_item,
				&move_ed,
				&next_item,
				outcome);
	if (outcome->kind == OL_DONE) {
		(void)engine_took(account, id, &next_item, 0, NULL);
		cl_item_clear(cur_item);
		*cur_item = next_item;
	} else {
		cl_item_clear(&next_item);
	}
}

/* Executes send for CL_MAKE. */
static void
engine_send_make(
	struct cl_account *account,
	struct cl_line *line,
	const struct ol_change *ch,
	const char *self_id,
	const struct cl_edit *ed,
	struct ol_settle *settle,
	struct ol_outcome *outcome,
	int *binned_x)
{
	char eff_parent[1025];
	const char *refused;
	unsigned idx;
	struct cl_edit make_ed;
	char created_id[1025];
	struct cl_item created_item;
	struct engine_send_ctx sctx;
	struct cl_send send_arg;
	int fd;

	*binned_x = 0;
	refused = cl_name_refused(account->remote->names, ed->name);
	if (refused != NULL) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", refused);
		return;
	}

	if (engine_resolve_parent(account, ed->parent, eff_parent, sizeof(eff_parent), outcome) != 0)
		return;

	/* Checks sent history newest-first for an object created by a prior attempt. */
	for (idx = ed->sent_count; idx > 0U; idx--) {
		const struct cl_sent *st;
		char sent_parent[1025];
		int res_ok;
		char found_id[1025];
		struct cl_item found_item;
		int other;
		int match;

		st = &ed->sent[idx - 1U];
		if (st->name == NULL || st->name[0] == '\0' ||
		    st->parent == NULL || st->parent[0] == '\0') {
			continue;
		}
		res_ok = 1;
		if (engine_resolve_id(account->db, st->parent, sent_parent, sizeof(sent_parent), &res_ok) != 0 ||
		    res_ok == 0) {
			continue;
		}

		engine_child(account, line, sent_parent, st->name, self_id, found_id, &found_item, &other, outcome);
		if (outcome->kind == OL_MISSING) {
			ol_outcome_clear(outcome);
			outcome->reply.content_start = -1;
			outcome->reply.content_total = -1;
			continue;
		}
		if (outcome->kind != OL_DONE) {
			cl_item_clear(&found_item);
			return;
		}

		match = 0;
		if (other == 0) {
			if (ed->folder != 0 && found_item.kind == (unsigned)CL_FOLDER) {
				int is_empty;

				is_empty = 0;
				ol_outcome_clear(outcome);
				outcome->reply.content_start = -1;
				outcome->reply.content_total = -1;
				account->remote->empty(account->remote_ctx, line, found_id, &is_empty, outcome);
				if (outcome->kind != OL_DONE) {
					cl_item_clear(&found_item);
					return;
				}
				if (is_empty != 0)
					match = 1;
			} else if (ed->folder == 0 && found_item.kind == (unsigned)CL_FILE &&
				   st->version != NULL && cl_item_same(&found_item, st->version) != 0) {
				match = 1;
			}
		}

		if (match != 0) {
			struct cl_item out_item;

			/* Brings the found prior-attempt object up to the current edit. */
			ol_outcome_clear(outcome);
			outcome->reply.content_start = -1;
			outcome->reply.content_total = -1;
			engine_do_move_step(account, line, found_id, ed, &found_item, outcome, binned_x);
			if (outcome->kind != OL_DONE) {
				cl_item_clear(&found_item);
				return;
			}
			if (ed->folder == 0 &&
			    engine_already_there(account->remote,
						 &found_item,
						 ed->version,
						 ch->payload_size,
						 ed->modified,
						 ch->unsure) == 0) {
				memset(&out_item, 0, sizeof(out_item));
				ol_outcome_clear(outcome);
				outcome->reply.content_start = -1;
				outcome->reply.content_total = -1;
				engine_upload_content(account, line, ch, found_id, &found_item, ed, &out_item, outcome);
				if (outcome->kind == OL_DONE) {
					cl_item_clear(&found_item);
					found_item = out_item;
				} else {
					cl_item_clear(&out_item);
					cl_item_clear(&found_item);
					return;
				}
			}
			(void)engine_set_settle(found_id, &found_item, 0, settle);
			cl_item_clear(&found_item);
			return;
		}
		cl_item_clear(&found_item);
	}

	/* Creates the new folder or file via remote->make. */
	fd = -1;
	if (ed->folder == 0) {
		int open_err;

		open_err = engine_open_payload(account, ch->payload, &fd);
		if (open_err != 0) {
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "source");
			return;
		}
	}

	memset(&make_ed, 0, sizeof(make_ed));
	make_ed = *ed;
	make_ed.parent = eff_parent;

	memset(&sctx, 0, sizeof(sctx));
	sctx.account = account;
	sctx.line = line;
	sctx.seq = ch->seq;
	sctx.uuid = ch->uuid;
	sctx.last_outcome.reply.content_start = -1;
	sctx.last_outcome.reply.content_total = -1;

	memset(&send_arg, 0, sizeof(send_arg));
	send_arg.uuid = ch->uuid;
	send_arg.source = fd;
	send_arg.size = ch->payload_size;
	send_arg.version = ed->version;
	send_arg.modified = ed->modified;
	send_arg.restart = ch->restart;
	send_arg.saved = engine_send_saved;
	send_arg.save = engine_send_save;
	send_arg.progress = engine_send_progress;
	send_arg.last = NULL;
	send_arg.context = &sctx;

	memset(created_id, 0, sizeof(created_id));
	memset(&created_item, 0, sizeof(created_item));
	if (ed->folder == 0)
		engine_stall_begin(account, ch);
	account->remote->make(account->remote_ctx,
			      line,
			      &make_ed,
			      &send_arg,
			      created_id,
			      &created_item,
			      outcome);
	if (fd >= 0)
		(void)close(fd);

	if (sctx.stall_word[0] != '\0') {
		ol_outcome_clear(outcome);
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", sctx.stall_word);
	} else if (ed->folder == 0) {
		engine_stall_finish(account, ch->seq, outcome);
	}
	ol_outcome_clear(&sctx.last_outcome);

	if (outcome->kind == OL_DONE) {
		(void)engine_took(account, created_id, &created_item, 0, NULL);
		(void)engine_maybe_set_ours(ed, &created_item);
		(void)engine_set_settle(created_id, &created_item, 0, settle);
	}
	cl_item_clear(&created_item);
}

/* Executes send for CL_CONTENT in mandatory 1..5 order. */
static void
engine_send_content(
	struct cl_account *account,
	struct cl_line *line,
	const struct ol_change *ch,
	const char *id,
	const struct cl_edit *ed,
	struct ol_settle *settle,
	struct ol_outcome *outcome,
	int *binned_x)
{
	struct cl_item cur_item;
	struct cl_item out_item;
	int has_move;

	*binned_x = 0;

	/* Step 1: fetches the current remote item snapshot. */
	memset(&cur_item, 0, sizeof(cur_item));
	account->remote->item(account->remote_ctx, line, id, &cur_item, outcome);
	if (outcome->kind == OL_MISSING) {
		cl_item_clear(&cur_item);
		outcome->kind = OL_CONFLICT;
		return;
	}
	if (outcome->kind != OL_DONE) {
		cl_item_clear(&cur_item);
		return;
	}
	(void)engine_took(account, id, &cur_item, 0, NULL);

	/* Step 2: rejects non-ours versions BEFORE touching x or location. */
	if (engine_is_ours(&cur_item, ch->base, ed) == 0) {
		cl_item_clear(&cur_item);
		outcome->kind = OL_CONFLICT;
		return;
	}

	/* Step 3: applies any accompanying parent, name, or replacement move. */
	has_move = ((ed->parent != NULL && ed->parent[0] != '\0') ||
		    (ed->name != NULL && ed->name[0] != '\0') ||
		    (ed->replaces != NULL && ed->replaces[0] != '\0')) ? 1 : 0;
	if (has_move != 0) {
		ol_outcome_clear(outcome);
		outcome->reply.content_start = -1;
		outcome->reply.content_total = -1;
		engine_do_move_step(account, line, id, ed, &cur_item, outcome, binned_x);
		if (outcome->kind != OL_DONE) {
			cl_item_clear(&cur_item);
			return;
		}
	}

	/* Step 4: skips upload only when v != base and already_there holds. */
	if (ed->version != NULL && ch->base != NULL &&
	    strcmp(ed->version, ch->base) != 0 &&
	    engine_already_there(account->remote,
				 &cur_item,
				 ed->version,
				 ch->payload_size,
				 ed->modified,
				 ch->unsure) != 0) {
		(void)engine_set_settle(id, &cur_item, 0, settle);
		cl_item_clear(&cur_item);
		engine_stall_drop(account, ch->seq);
		outcome->kind = OL_DONE;
		return;
	}

	/* Step 5: uploads the payload bytes against cur_item. */
	memset(&out_item, 0, sizeof(out_item));
	ol_outcome_clear(outcome);
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;
	engine_upload_content(account, line, ch, id, &cur_item, ed, &out_item, outcome);
	if (outcome->kind == OL_DONE)
		(void)engine_set_settle(id, &out_item, 0, settle);

	cl_item_clear(&out_item);
	cl_item_clear(&cur_item);
}

/* Executes send for CL_MOVE. */
static void
engine_send_move(
	struct cl_account *account,
	struct cl_line *line,
	const struct ol_change *ch,
	const char *id,
	const struct cl_edit *ed,
	struct ol_settle *settle,
	struct ol_outcome *outcome,
	int *binned_x)
{
	struct cl_item cur_item;

	(void)ch;
	*binned_x = 0;

	if (ed->name != NULL && ed->name[0] != '\0') {
		const char *refused;

		refused = cl_name_refused(account->remote->names, ed->name);
		if (refused != NULL) {
			outcome->kind = OL_REFUSED;
			(void)snprintf(outcome->word, sizeof(outcome->word), "%s", refused);
			return;
		}
	}

	memset(&cur_item, 0, sizeof(cur_item));
	account->remote->item(account->remote_ctx, line, id, &cur_item, outcome);
	if (outcome->kind != OL_DONE) {
		cl_item_clear(&cur_item);
		return;
	}
	(void)engine_took(account, id, &cur_item, 0, NULL);

	ol_outcome_clear(outcome);
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;
	engine_do_move_step(account, line, id, ed, &cur_item, outcome, binned_x);
	if (outcome->kind == OL_DONE)
		(void)engine_set_settle(id, &cur_item, 0, settle);

	cl_item_clear(&cur_item);
}

/* Executes send for CL_REMOVE. */
static void
engine_send_remove(
	struct cl_account *account,
	struct cl_line *line,
	const struct ol_change *ch,
	const char *id,
	const struct cl_edit *ed,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct cl_item cur_item;
	int is_empty;

	memset(&cur_item, 0, sizeof(cur_item));
	account->remote->item(account->remote_ctx, line, id, &cur_item, outcome);
	if (outcome->kind == OL_MISSING) {
		cl_item_clear(&cur_item);
		(void)engine_set_settle(id, NULL, 1, settle);
		outcome->kind = OL_DONE;
		return;
	}
	if (outcome->kind != OL_DONE) {
		cl_item_clear(&cur_item);
		return;
	}
	(void)engine_took(account, id, &cur_item, 0, NULL);

	if (cur_item.kind != (unsigned)CL_FOLDER) {
		if (engine_is_ours(&cur_item, ch->base, ed) == 0) {
			cl_item_clear(&cur_item);
			outcome->kind = OL_CONFLICT;
			return;
		}
	} else if (ed->tree == 0) {
		is_empty = 0;
		ol_outcome_clear(outcome);
		outcome->reply.content_start = -1;
		outcome->reply.content_total = -1;
		account->remote->empty(account->remote_ctx, line, id, &is_empty, outcome);
		if (outcome->kind != OL_DONE) {
			cl_item_clear(&cur_item);
			return;
		}
		if (is_empty == 0) {
			cl_item_clear(&cur_item);
			outcome->kind = OL_CONFLICT;
			return;
		}
	}

	ol_outcome_clear(outcome);
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;
	account->remote->bin(account->remote_ctx, line, id, &cur_item, outcome);
	cl_item_clear(&cur_item);

	if (outcome->kind == OL_MISSING)
		outcome->kind = OL_DONE;
	if (outcome->kind == OL_DONE)
		(void)engine_set_settle(id, NULL, 1, settle);
}

/* Queue callback: always OL_HOW_REPEAT | OL_HOW_JOINS (inspects nothing external). */
static unsigned
engine_ops_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_REPEAT | OL_HOW_JOINS;
}

/* Queue callback: dispatches MAKE, CONTENT, MOVE, or REMOVE to the remote. */
static void
engine_ops_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct cl_account *account;
	struct cl_line fallback_line;
	struct cl_line *line;
	struct cl_edit ed;
	char resolved_id[1025];
	int res_ok;
	int binned_x;

	(void)item;
	(void)length;
	account = (struct cl_account *)context;
	line = engine_current_line(&fallback_line);

	if (engine_parse_edit(change, &ed) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	res_ok = 1;
	if (engine_resolve_id(account->db, change->object, resolved_id, sizeof(resolved_id), &res_ok) != 0) {
		cl_edit_clear(&ed);
		outcome->kind = OL_FAILED;
		return;
	}

	binned_x = 0;
	if (ed.op == CL_MAKE) {
		engine_send_make(account, line, change, resolved_id, &ed, settle, outcome, &binned_x);
	} else if (res_ok == 0) {
		/* Non-MAKE referencing an unresolved new-... object cannot exist there. */
		if (ed.op == CL_REMOVE)
			outcome->kind = OL_DONE;
		else
			outcome->kind = OL_MISSING;
	} else if (ed.op == CL_CONTENT) {
		engine_send_content(account, line, change, resolved_id, &ed, settle, outcome, &binned_x);
	} else if (ed.op == CL_MOVE) {
		engine_send_move(account, line, change, resolved_id, &ed, settle, outcome, &binned_x);
	} else if (ed.op == CL_REMOVE) {
		engine_send_remove(account, line, change, resolved_id, &ed, settle, outcome);
	} else {
		outcome->kind = OL_FAILED;
	}

	if (outcome->kind == OL_DONE) {
		char recent_id[1025];

		(void)snprintf(recent_id, sizeof(recent_id), "%s", resolved_id);
		if (settle != NULL && settle->key != NULL)
			(void)cl_account_decode_item_key(settle->key, recent_id, sizeof(recent_id));
		cl_account_lock(account);
		if (binned_x != 0)
			account->need_round = 1;
		cl_account_record_recent(account,
					 recent_id,
					 ed.name != NULL ? ed.name : "",
					 ed.op == CL_REMOVE ? "removed" : "up",
					 cl_account_wall_now(account));
		cl_account_unlock(account);
	}

	cl_edit_clear(&ed);
}

/* Queue callback: never expected under OL_HOW_REPEAT; safely reports cannot tell. */
static unsigned
engine_ops_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_DONE;
	return OL_PROBE_CANNOT_TELL;
}

/* Queue callback: queries the current remote item state for conflict resolution. */
static void
engine_ops_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct cl_account *account;
	struct cl_line fallback_line;
	struct cl_line *line;
	struct cl_edit ed;
	char resolved_id[1025];
	int res_ok;

	account = (struct cl_account *)context;
	line = engine_current_line(&fallback_line);

	if (engine_parse_edit(change, &ed) != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	res_ok = 1;
	if (engine_resolve_id(account->db, change->object, resolved_id, sizeof(resolved_id), &res_ok) != 0) {
		cl_edit_clear(&ed);
		outcome->kind = OL_FAILED;
		return;
	}

	if (ed.op == CL_MAKE) {
		char eff_parent[1025];
		char found_id[1025];
		struct cl_item found_item;
		int other;

		if (engine_resolve_parent(account, ed.parent, eff_parent, sizeof(eff_parent), outcome) != 0) {
			cl_edit_clear(&ed);
			return;
		}
		other = 0;
		engine_child(account, line, eff_parent, ed.name, resolved_id, found_id, &found_item, &other, outcome);
		if (outcome->kind == OL_MISSING) {
			cl_item_clear(&found_item);
			settle->gone = 1;
			outcome->kind = OL_DONE;
		} else if (outcome->kind == OL_DONE) {
			(void)engine_set_settle(found_id, &found_item, 0, settle);
			cl_item_clear(&found_item);
		} else {
			cl_item_clear(&found_item);
		}
	} else if (res_ok == 0) {
		settle->gone = 1;
		outcome->kind = OL_DONE;
	} else {
		struct cl_item cur_item;

		memset(&cur_item, 0, sizeof(cur_item));
		account->remote->item(account->remote_ctx, line, resolved_id, &cur_item, outcome);
		if (outcome->kind == OL_MISSING) {
			settle->gone = 1;
			outcome->kind = OL_DONE;
		} else if (outcome->kind == OL_DONE) {
			(void)engine_took(account, resolved_id, &cur_item, 0, NULL);
			(void)engine_set_settle(resolved_id, &cur_item, 0, settle);
		}
		cl_item_clear(&cur_item);
	}

	cl_edit_clear(&ed);
}

/* Queue callback: checks whether settle already reflects change. */
static int
engine_ops_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct cl_account *account;
	struct cl_edit ed;
	struct cl_item item;
	int result;

	account = (struct cl_account *)context;
	if (settle == NULL || settle->gone != 0 || settle->value == NULL || settle->length == 0U)
		return 0;
	if (engine_parse_edit(change, &ed) != 0)
		return 0;
	if (ed.op == CL_REMOVE) {
		cl_edit_clear(&ed);
		return 0;
	}

	memset(&item, 0, sizeof(item));
	if (cl_item_read(settle->value, settle->length, &item) != 0) {
		cl_edit_clear(&ed);
		return 0;
	}

	result = 0;
	if (ed.op == CL_MAKE) {
		char found_id[1025];
		int taken;

		found_id[0] = '\0';
		if (settle->key != NULL)
			(void)cl_account_decode_item_key(settle->key, found_id, sizeof(found_id));
		taken = 1;
		if (found_id[0] != '\0') {
			cl_account_lock(account);
			taken = engine_is_taken_locked(account, found_id, change->object);
			cl_account_unlock(account);
		}
		if (taken == 0) {
			if (ed.folder != 0)
				result = (item.kind == (unsigned)CL_FOLDER) ? 1 : 0;
			else if (item.kind == (unsigned)CL_FILE)
				result = engine_already_there(account->remote,
							      &item,
							      ed.version,
							      change->payload_size,
							      ed.modified,
							      change->unsure);
		}
	} else if (ed.op == CL_CONTENT) {
		int loc_ok;

		loc_ok = (ed.replaces == NULL || ed.replaces[0] == '\0') ? 1 : 0;
		if (loc_ok != 0 && ed.parent != NULL && ed.parent[0] != '\0') {
			char eff_parent[1025];

			if (engine_resolve_id(account->db, ed.parent, eff_parent, sizeof(eff_parent), NULL) != 0 ||
			    item.parent == NULL || strcmp(item.parent, eff_parent) != 0) {
				loc_ok = 0;
			}
		}
		if (loc_ok != 0 && ed.name != NULL && ed.name[0] != '\0') {
			if (item.name == NULL) {
				loc_ok = 0;
			} else if (account->remote->same_folded != 0) {
				if (cl_name_same_folded(item.name, ed.name) == 0)
					loc_ok = 0;
			} else if (strcmp(item.name, ed.name) != 0) {
				loc_ok = 0;
			}
		}
		if (loc_ok != 0 && item.kind == (unsigned)CL_FILE &&
		    ed.version != NULL &&
		    (change->base == NULL || strcmp(ed.version, change->base) != 0)) {
			result = engine_already_there(account->remote,
						      &item,
						      ed.version,
						      change->payload_size,
						      ed.modified,
						      change->unsure);
		}
	} else if (ed.op == CL_MOVE) {
		int match;

		match = (ed.replaces == NULL || ed.replaces[0] == '\0') ? 1 : 0;
		if (match != 0 && ed.parent != NULL && ed.parent[0] != '\0') {
			char eff_parent[1025];

			if (engine_resolve_id(account->db, ed.parent, eff_parent, sizeof(eff_parent), NULL) != 0 ||
			    item.parent == NULL || strcmp(item.parent, eff_parent) != 0) {
				match = 0;
			}
		}
		if (match != 0 && ed.name != NULL && ed.name[0] != '\0') {
			if (item.name == NULL) {
				match = 0;
			} else if (account->remote->same_folded != 0) {
				if (cl_name_same_folded(item.name, ed.name) == 0)
					match = 0;
			} else if (strcmp(item.name, ed.name) != 0) {
				match = 0;
			}
		}
		if (match != 0 && ed.modified >= 0 && item.modified != ed.modified)
			match = 0;
		result = match;
	}

	cl_item_clear(&item);
	cl_edit_clear(&ed);
	return result;
}

/* Queue callback: blocks conflicting changes until conflict resolution lands. */
static unsigned
engine_ops_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	(void)outcome;
	return OL_CONFLICT_BLOCK;
}

/* Queue callback: delegates patch coalescing to cl_order_join without locking. */
static int
engine_ops_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	struct cl_edit ed_early;
	struct cl_edit ed_late;
	unsigned how;
	unsigned keep;
	char *merged;
	size_t merged_len;
	struct mj_value *patch;

	(void)context;
	if (earlier == NULL || later == NULL)
		return 0;
	if (engine_parse_edit(earlier, &ed_early) != 0)
		return 0;
	if (engine_parse_edit(later, &ed_late) != 0) {
		cl_edit_clear(&ed_early);
		return 0;
	}

	how = 0U;
	if (earlier->state == OL_CHANGE_BLOCKED || earlier->tried != 0)
		how |= CL_JOIN_STUCK;
	if (earlier->unsure != 0)
		how |= CL_JOIN_SENT;

	keep = 0U;
	if (cl_order_join(&ed_early, how, &ed_late, &keep) == 0) {
		cl_edit_clear(&ed_early);
		cl_edit_clear(&ed_late);
		return 0;
	}

	merged = NULL;
	merged_len = 0U;
	if (cl_edit_store(&ed_early, &merged, &merged_len) != 0) {
		cl_edit_clear(&ed_early);
		cl_edit_clear(&ed_late);
		return 0;
	}
	patch = NULL;
	if (ol_json_parse(merged, merged_len, &patch) != 0) {
		free(merged);
		cl_edit_clear(&ed_early);
		cl_edit_clear(&ed_late);
		return 0;
	}
	free(merged);

	earlier->op = ed_early.op;
	mj_free(earlier->patch);
	earlier->patch = patch;

	if ((keep & CL_KEEP_BASE) == 0U) {
		char *new_base;

		new_base = (later->base != NULL) ? strdup(later->base) : NULL;
		if (later->base != NULL && new_base == NULL) {
			cl_edit_clear(&ed_early);
			cl_edit_clear(&ed_late);
			return 0;
		}
		free(earlier->base);
		earlier->base = new_base;
	}

	if ((keep & CL_KEEP_BYTES) == 0U) {
		char *new_pay;

		new_pay = (later->payload != NULL) ? strdup(later->payload) : NULL;
		if (later->payload != NULL && new_pay == NULL) {
			cl_edit_clear(&ed_early);
			cl_edit_clear(&ed_late);
			return 0;
		}
		free(earlier->payload);
		earlier->payload = new_pay;
		earlier->payload_size = later->payload_size;
		memcpy(earlier->payload_hash, later->payload_hash, 65U);
	}

	cl_edit_clear(&ed_early);
	cl_edit_clear(&ed_late);
	return 1;
}

/* Queue callback: queries cl_order_waits under the account lock. */
static uint64_t
engine_ops_waits(
	void *context,
	const struct ol_change *change)
{
	struct cl_account *account;
	uint64_t wait_seq;

	account = (struct cl_account *)context;
	if (account == NULL || change == NULL)
		return UINT64_MAX;

	cl_account_lock(account);
	if (account->rebuild_needed != 0)
		wait_seq = UINT64_MAX;
	else
		wait_seq = cl_order_waits(account->order, change->seq);
	cl_account_unlock(account);
	return wait_seq;
}
