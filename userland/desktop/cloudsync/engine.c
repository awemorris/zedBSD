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
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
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
#define ENGINE_CONFLICT_MAX	99U
#define ENGINE_HOST_MAX		64U
#define ENGINE_FNV_OFFSET	14695981039346656037ULL
#define ENGINE_FNV_PRIME	1099511628211ULL
#define ENGINE_LIST_KEY		"k/list"	/* the table's record of how far a whole list is */

#ifdef CL_ENGINE_TEST_HOOKS
extern void cl_engine_test_stop_hook(const char *tag);
extern int cl_engine_test_fail_hook(const char *tag);
#define CL_ENG_STOP(tag) cl_engine_test_stop_hook(tag)
#define CL_ENG_FAIL(tag) cl_engine_test_fail_hook(tag)
#else
#define CL_ENG_STOP(tag) ((void)0)
#define CL_ENG_FAIL(tag) 0
#endif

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
	struct cl_list_state list;	/* how far a whole list is; under lock */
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
	struct engine_state *state;	/* taken before the pages, which must not lock the account; NULL: none */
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
static int engine_add_locked(struct cl_account *account, struct ol_change *change, struct cl_edit *edit, uint64_t *seq);
static int engine_resolve_id(struct ol_db *db, const char *id, char *out, size_t room, int *resolved_new);
static int engine_parent_exists_in_queue(struct cl_account *account, const char *parent_id);
static int engine_resolve_parent(struct cl_account *account, const char *parent, char *out, size_t room, struct ol_outcome *outcome);
static void engine_page_clear(struct ol_page *page);
static int engine_list_read(struct ol_db *db, struct cl_list_state *list);
static void engine_list_count(struct engine_fetch_ctx *ctx, const char *mark, struct ol_page *page);
static void engine_copy_outcome(struct ol_outcome *dst, struct ol_outcome *src);
static int engine_remove_replaced(struct cl_account *account, const char *object);
static int engine_remove_target(struct cl_account *account, const struct cl_edit *from);
static void engine_uuid(const char *uuid, uint64_t touched, char out[37]);
static size_t engine_utf8_prefix_len(const char *text, size_t max_bytes);
static size_t engine_conflict_tail(const struct cl_account *account, const char *stem, size_t length);
static int engine_tree_has_name_locked(const struct cl_account *account, const char *parent, const char *name);
static int engine_choose_conflict_name(struct cl_account *account, struct cl_line *line, const char *logical_parent, const char *eff_parent, int parent_is_real, const char *orig_name, int folder, char out[256], struct ol_outcome *outcome);
static int engine_update_change_patch(struct ol_change *change, const struct cl_edit *ed);
static int engine_link_payload(struct cl_account *account, const char *src_name, const char *dst_name, uint64_t expected_size, int *linked_out);
static int engine_new_uuid(char uuid[37]);
static void engine_forget_binned(struct cl_account *account, const char *id);
static int engine_next_follower(struct cl_account *account, const char *object, uint64_t *after, struct ol_change *follower);
static void engine_follower_uuid(const struct ol_change *follower, const char *copy, char out[37]);
static int engine_fork_spoiled(struct cl_account *account, const struct ol_change *change, const char *object, const char *version, const char *copy, int *spoiled, int *left);
static int engine_fork(struct cl_account *account, const struct ol_change *change, const char *orig_resolved_id, const struct cl_edit *orig_ed, const char *fork_parent, const char *fork_name, struct ol_outcome *outcome);
static void engine_unwanted(struct cl_account *account, struct cl_line *line, int *discarded_out);
static unsigned engine_conflict_make(struct cl_account *account, struct cl_line *line, struct ol_change *change, struct cl_edit *ed, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned engine_conflict_content(struct cl_account *account, struct cl_line *line, struct ol_change *change, const char *resolved_id, int res_ok, struct cl_edit *ed, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned engine_conflict_move_or_ours(struct cl_account *account, struct cl_line *line, struct ol_change *change, const char *resolved_id, int res_ok, struct cl_edit *ed, const struct cl_item *cur_item, struct ol_outcome *outcome);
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
	const struct cl_change *waiting;
	uint64_t added_seq;
	size_t at;
	int error;

	/* Validates arguments and initializes optional sequence output. */
	if (seq != NULL)
		*seq = 0ULL;
	if (account == NULL || change == NULL || edit == NULL ||
	    change->object == NULL || change->object[0] == '\0')
		return EINVAL;

	/* Things that the object, or what it replaces now, replaced before go by a removal of their own. */
	error = 0;
	if (edit->op != CL_CONTENT)
		error = engine_remove_replaced(account, change->object);
	if (error == 0 && edit->replaces != NULL)
		error = engine_remove_replaced(account, edit->replaces);
	if (error != 0)
		return error;

	/* Enqueues the change under the held account lock. */
	added_seq = 0ULL;
	error = engine_add_locked(account, change, edit, &added_seq);
	if (error != 0)
		return error;

	/*
	 * A replaced thing whose changes still wait is removed after them, or they
	 * would make it anew.  The change itself is in: a failure here costs at
	 * worst a second copy.
	 */
	at = 0U;
	if (edit->replaces != NULL && cl_order_of(account->order, edit->replaces, &at, &waiting) == 0)
		(void)engine_remove_target(account, edit);

	/* Synchronizes committed database updates immediately into order and tree. */
	error = cl_account_sync_locked(account);
	if (error != 0)
		return error;

	if (seq != NULL)
		*seq = added_seq;

	/* Succeeded: change is durable and reflected in order and tree. */
	return 0;
}

/*
 * A further name for a payload the store gave: payload/<uuid>, of a new uuid,
 * is the same file as payload/<payload>, and the directory is on the disk.
 * A change that sends the same bytes again takes it, and removing either name
 * leaves the other.
 */
int
cl_engine_link(
	struct cl_account *account,
	const char *payload,
	uint64_t size,
	char uuid[37])
{
	char path[4096];
	int linked;
	int error;

	/* Refuses missing arguments. */
	if (account == NULL || payload == NULL || uuid == NULL)
		return EINVAL;
	uuid[0] = '\0';

	/* A name nobody else has. */
	error = engine_new_uuid(uuid);
	if (error != 0)
		return error;

	/* The second name; one that did not reach the disk goes again. */
	linked = 0;
	error = engine_link_payload(account, payload, uuid, size, &linked);
	if (error != 0 && linked != 0) {
		(void)snprintf(path, sizeof(path), "%s/payload/%s", account->directory, uuid);
		(void)unlink(path);
	}
	if (error != 0)
		return error;

	/* Succeeded: both names are the file's. */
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
	ctx.state = engine_get_state(account);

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

	/* The list counts go back to the table's: a page counted may not have been committed. */
	(void)cl_engine_list_load(account);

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
	int cancelled;
	int unwanted_discarded;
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
	cancelled = (cancel != NULL && ol_cancel_is_set(cancel) != 0) ? 1 : 0;

	/* Cleans up any obsolete blocked MAKE before scanning runnable changes. */
	if (cancelled == 0) {
		unwanted_discarded = 0;
		engine_unwanted(account, line, &unwanted_discarded);
	}

	error = ol_queue_run(account->queue, cancel, next_time, again);

	/* Cleans up obsolete blocked MAKEs created or exposed during this run. */
	if (error == 0) {
		cancelled = (cancel != NULL && ol_cancel_is_set(cancel) != 0) ? 1 : 0;
		if (cancelled == 0) {
			unwanted_discarded = 0;
			engine_unwanted(account, line, &unwanted_discarded);
			if (unwanted_discarded != 0 && again != NULL)
				*again = 1;
		}
	}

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

/*
 * The bytes of a change's upload that the service has, as the sender last
 * told; 0 for a change that sends none or has not begun.  The account is
 * locked, which keeps the engine's state.
 */
uint64_t
cl_engine_confirmed(
	const struct cl_account *account,
	uint64_t seq)
{
	struct engine_state *st;
	uint64_t confirmed;
	size_t i;

	if (account == NULL || account->engine_state == NULL)
		return 0U;
	st = (struct engine_state *)account->engine_state;

	/* The stall record of the change keeps where its upload stands. */
	confirmed = 0U;
	(void)pthread_mutex_lock(&st->lock);
	for (i = 0U; i < st->stall_count; i++) {
		if (st->stalls[i].seq == seq)
			confirmed = st->stalls[i].stall.now_at;
	}
	(void)pthread_mutex_unlock(&st->lock);

	/* Succeeded: what the service has of it. */
	return confirmed;
}

/*
 * Reads the table's record of a whole list into the engine's state, once the
 * account is open and after each round; an account without one has no list
 * under way.  Returns 0 or an errno value.
 */
int
cl_engine_list_load(
	struct cl_account *account)
{
	struct engine_state *st;
	struct cl_list_state list;
	int error;

	/* An account without its table has nothing to read. */
	if (account == NULL || account->db == NULL)
		return EINVAL;
	st = engine_get_state(account);
	if (st == NULL)
		return ENOMEM;

	/* No record means that no whole list was begun. */
	memset(&list, 0, sizeof(list));
	error = engine_list_read(account->db, &list);
	if (error == ENOENT) {
		list.open = 0;
		list.done = 0;
		list.total = -1;
	} else if (error != 0) {
		return error;
	}

	/* The screens read it through cl_engine_list. */
	(void)pthread_mutex_lock(&st->lock);
	st->list = list;
	(void)pthread_mutex_unlock(&st->lock);

	/* Succeeded: the state says what the table says. */
	return 0;
}

/*
 * Reports how far a whole list of the service is, as the pages last counted it
 * or the table last said.  The account is locked, which keeps the engine's
 * state.
 */
void
cl_engine_list(
	const struct cl_account *account,
	struct cl_list_state *list)
{
	struct engine_state *st;

	/* Before anything was counted there is no list. */
	memset(list, 0, sizeof(*list));
	list->total = -1;
	if (account == NULL || account->engine_state == NULL)
		return;
	st = (struct engine_state *)account->engine_state;

	(void)pthread_mutex_lock(&st->lock);
	*list = st->list;
	(void)pthread_mutex_unlock(&st->lock);
}

/*
 * Formats a sibling conflict filename replacing any trailing existing conflict
 * qualifier and appending index (2..99) when index > 1.
 */
void
cl_engine_conflict_name(
	const struct cl_account *account,
	const char *base_name,
	int folder,
	unsigned index,
	char out[256])
{
	const char *raw;
	size_t raw_len;
	size_t stem_len;
	size_t ext_off;
	size_t ext_len;
	size_t i;
	size_t found_pos;
	char stripped[CL_NAME_MAX + 1U];
	char host[256];
	char *dot;
	char clean_host[256];
	size_t host_cap;
	int64_t wall_sec;
	time_t wall_time;
	struct tm tm_val;
	char stamp[64];
	char word[64];
	char tag[512];
	char cand[256];
	unsigned rules;

	/* Guards against a missing output buffer. */
	if (out == NULL)
		return;

	raw = (base_name != NULL && base_name[0] != '\0') ? base_name : "file";
	raw_len = strlen(raw);
	rules = (account != NULL && account->remote != NULL) ? account->remote->names : CL_NAMES_ONEDRIVE;

	/* Splits any extension matching cl_name_beside so trailing tags are found on stem. */
	stem_len = raw_len;
	ext_off = raw_len;
	ext_len = 0U;
	if (folder == 0 && raw_len > 0U) {
		for (i = raw_len; i > 1U; i--) {
			if (raw[i - 1U] == '.') {
				if (raw_len - (i - 1U) < 17U) {
					stem_len = i - 1U;
					ext_off = i - 1U;
					ext_len = raw_len - (i - 1U);
				}
				break;
			}
		}
	}

	/* Strips any trailing " (conflict ...)" qualifier instead of nesting it. */
	found_pos = engine_conflict_tail(account, raw, stem_len);
	if (found_pos != 0U && found_pos + ext_len < sizeof(stripped)) {
		memcpy(stripped, raw, found_pos);
		if (ext_len > 0U)
			memcpy(stripped + found_pos, raw + ext_off, ext_len);
		stripped[found_pos + ext_len] = '\0';
	} else {
		(void)snprintf(stripped, sizeof(stripped), "%s", raw);
	}

	/* Resolves short hostname up to the first '.' and sanitizes for the service. */
	memset(host, 0, sizeof(host));
	if (gethostname(host, sizeof(host)) != 0)
		(void)snprintf(host, sizeof(host), "host");
	host[sizeof(host) - 1U] = '\0';
	dot = strchr(host, '.');
	if (dot != NULL)
		*dot = '\0';
	if (host[0] == '\0')
		(void)snprintf(host, sizeof(host), "host");
	cl_name_suggest(rules, host, clean_host);
	host_cap = engine_utf8_prefix_len(clean_host, ENGINE_HOST_MAX);
	clean_host[host_cap] = '\0';
	if (clean_host[0] == '\0')
		(void)snprintf(clean_host, sizeof(clean_host), "host");

	/* Formats wall-clock timestamp as YYYY-MM-DD HH.MM. */
	wall_sec = cl_account_wall_now(account);
	wall_time = (time_t)wall_sec;
	memset(&tm_val, 0, sizeof(tm_val));
	if (localtime_r(&wall_time, &tm_val) == NULL)
		(void)gmtime_r(&wall_time, &tm_val);
	(void)snprintf(stamp,
		       sizeof(stamp),
		       "%04d-%02d-%02d %02d.%02d",
		       tm_val.tm_year + 1900,
		       tm_val.tm_mon + 1,
		       tm_val.tm_mday,
		       tm_val.tm_hour,
		       tm_val.tm_min);

	/* Builds the sibling name and normalizes it for the service rules. */
	cl_account_word(account, CL_WORD_CONFLICT, word, sizeof(word));
	if (index <= 1U) {
		(void)snprintf(tag,
			       sizeof(tag),
			       "%s %s %s",
			       word,
			       clean_host,
			       stamp);
	} else {
		(void)snprintf(tag,
			       sizeof(tag),
			       "%s %s %s %u",
			       word,
			       clean_host,
			       stamp,
			       index);
	}
	cl_name_beside(stripped, folder, tag, cand);
	cl_name_suggest(rules, cand, out);
}

/*
 * Where the " (conflict ...)" qualifier that ends a name's stem begins, or 0
 * when the stem has none: only the last parentheses, and only when their
 * first word is the conflict's in some language.
 */
static size_t
engine_conflict_tail(
	const struct cl_account *account,
	const char *stem,
	size_t length)
{
	size_t at;
	size_t end;

	if (length < 4U || stem[length - 1U] != ')')
		return 0U;

	/* The last " (" before the closing one, with no other ")" between. */
	for (at = length - 2U; at > 0U; at--) {
		if (stem[at] == ')')
			return 0U;
		if (stem[at] == ' ' && stem[at + 1U] == '(')
			break;
	}
	if (at == 0U)
		return 0U;

	/* Its first word, which a space follows. */
	end = at + 2U;
	while (end < length - 1U && stem[end] != ' ')
		end++;
	if (end == length - 1U)
		return 0U;
	if (cl_account_is_conflict_word(account, stem + at + 2U, end - at - 2U) == 0)
		return 0U;

	/* Succeeded: the qualifier starts here. */
	return at;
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
				st->list.total = -1;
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

/* Reads the record of a whole list; ENOENT without one, or with one that does not read, as the counts are only shown. */
static int
engine_list_read(
	struct ol_db *db,
	struct cl_list_state *list)
{
	struct mj_value *root;
	void *value;
	size_t length;
	int64_t open;
	int64_t done;
	int64_t total;
	int open_error;
	int done_error;
	int total_error;
	int error;

	/* Reads the record from the table. */
	value = NULL;
	length = 0U;
	error = ol_db_get(db, ENGINE_LIST_KEY, &value, &length);
	if (error != 0)
		return error;

	/* A record that does not parse counts as none. */
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error != 0)
		return ENOENT;

	/* The three members, all of which every record has. */
	open_error = ol_json_integer(root, "open", &open);
	done_error = ol_json_integer(root, "done", &done);
	total_error = ol_json_integer(root, "total", &total);
	mj_free(root);
	if (open_error != 0 || done_error != 0 || total_error != 0 || done < 0)
		return ENOENT;

	list->open = open != 0 ? 1 : 0;
	list->done = done;
	list->total = total < 0 ? -1 : total;

	/* Succeeded: the list as committed. */
	return 0;
}

/*
 * Counts a page of a whole list into the record that ol_sync_run commits with
 * the page.  The count starts from the table, so a page fetched again is not
 * counted twice.  A failure leaves the page as it is.
 */
static void
engine_list_count(
	struct engine_fetch_ctx *ctx,
	const char *mark,
	struct ol_page *page)
{
	struct cl_list_state old;
	struct cl_list_state list;
	char record[128];
	int64_t live;
	size_t at;
	int found;
	int made;
	int error;

	/* What the pages before said. */
	memset(&old, 0, sizeof(old));
	error = engine_list_read(ctx->account->db, &old);
	found = 0;
	if (error == 0)
		found = 1;

	/* The items of this page that are at the service. */
	live = 0;
	for (at = 0U; at < page->count; at++) {
		if (page->items[at].gone == 0)
			live++;
	}

	/* A list from the beginning, or the next page of one. */
	memset(&list, 0, sizeof(list));
	if (mark == NULL) {
		if (found == 0) {
			/* A first list: the items held are the only guess of the whole. */
			list.total = ctx->base_db_count > 0U ? (int64_t)ctx->base_db_count : -1;
		} else if (old.open == 0) {
			/* Everything again: the whole is what the last list had. */
			list.total = old.done;
		} else {
			/* Begun again before it was through: the whole stays. */
			list.total = old.total;
		}
		list.done = live;
	} else if (found != 0 && old.open != 0) {
		list.total = old.total;
		list.done = old.done + live;
	} else {
		/* A list under way that has no record: counted from the items held. */
		list.total = -1;
		list.done = (int64_t)ctx->base_db_count + live;
	}
	if (page->next != NULL && page->next[0] != '\0')
		list.open = 1;

	/* The record goes in the same commit as the page. */
	made = 0;
	if (page->extra == NULL) {
		error = ol_batch_new(&page->extra);
		if (error != 0)
			return;
		made = 1;
	}
	(void)snprintf(record, sizeof(record), "{\"open\":%d,\"done\":%lld,\"total\":%lld}", list.open, (long long)list.done, (long long)list.total);
	error = ol_batch_put(page->extra, ENGINE_LIST_KEY, record, strlen(record));
	if (error != 0) {
		if (made != 0) {
			ol_batch_free(page->extra);
			page->extra = NULL;
		}
		return;
	}

	/* The screens see it while the page is committed. */
	if (ctx->state == NULL)
		return;

	(void)pthread_mutex_lock(&ctx->state->lock);
	ctx->state->list = list;
	(void)pthread_mutex_unlock(&ctx->state->lock);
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

	/* A whole list is counted; a check for changes is not. */
	if (whole != 0)
		engine_list_count(ctx, mark, page);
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
				engine_forget_binned(account, x_id);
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

/* Queue callback: resolves conflicts automatically without blocking the user. */
static unsigned
engine_ops_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct cl_account *account;
	struct cl_line fallback_line;
	struct cl_line *line;
	struct cl_edit ed;
	struct cl_item cur_item;
	char resolved_id[1025];
	int res_ok;
	unsigned result;

	/* Validates arguments and resolves thread transport and change patch. */
	account = (struct cl_account *)context;
	if (account == NULL || change == NULL || settle == NULL || outcome == NULL)
		return OL_CONFLICT_BLOCK;
	line = engine_current_line(&fallback_line);
	if (engine_parse_edit(change, &ed) != 0) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}

	res_ok = 1;
	if (engine_resolve_id(account->db, change->object, resolved_id, sizeof(resolved_id), &res_ok) != 0) {
		cl_edit_clear(&ed);
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}

	/* Dispatches conflict resolution by operation kind against current state. */
	result = OL_CONFLICT_BLOCK;
	if (ed.op == CL_MAKE) {
		result = engine_conflict_make(account, line, change, &ed, settle, outcome);
	} else if (ed.op == CL_CONTENT) {
		result = engine_conflict_content(account, line, change, resolved_id, res_ok, &ed, settle, outcome);
	} else if (ed.op == CL_MOVE) {
		if (settle->gone != 0) {
			if (res_ok != 0)
				(void)engine_set_settle(resolved_id, NULL, 1, settle);
			result = OL_CONFLICT_DONE;
		} else {
			memset(&cur_item, 0, sizeof(cur_item));
			if (settle->value == NULL || settle->length == 0U ||
			    cl_item_read(settle->value, settle->length, &cur_item) != 0) {
				outcome->kind = OL_FAILED;
				result = OL_CONFLICT_BLOCK;
			} else {
				result = engine_conflict_move_or_ours(account,
								      line,
								      change,
								      resolved_id,
								      res_ok,
								      &ed,
								      &cur_item,
								      outcome);
			}
			cl_item_clear(&cur_item);
		}
	} else if (ed.op == CL_REMOVE) {
		if (settle->gone != 0 && res_ok != 0)
			(void)engine_set_settle(resolved_id, NULL, 1, settle);
		result = OL_CONFLICT_DONE;
	}

	cl_edit_clear(&ed);

	/* Reports the resolved action (DONE, AGAIN, or BLOCK/error outcome). */
	return result;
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

/* Adds a change under the already-held account->lock without dropping it. */
static int
engine_add_locked(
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

	if (seq != NULL)
		*seq = 0ULL;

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

	/* Enqueues the change and tracks debounce timing on new additions. */
	added_seq = 0ULL;
	error = ol_queue_add(account->queue, &qch, &added_seq);
	mj_free(patch_val);
	if (error != 0)
		return error;

	if (added_seq != 0ULL)
		cl_account_note_add(account);

	if (seq != NULL)
		*seq = added_seq;
	return 0;
}

/* Adds the removal of everything that object's waiting changes replace. */
static int
engine_remove_replaced(
	struct cl_account *account,
	const char *object)
{
	const struct cl_change *entry;
	size_t at;
	int error;

	at = 0U;
	error = 0;
	while (error == 0 && cl_order_of(account->order, object, &at, &entry) == 0) {
		if (entry->edit->replaces != NULL)
			error = engine_remove_target(account, entry->edit);
	}
	return error;
}

/* Adds the removal of what from replaces, whichever of the versions from accepts is there. */
static int
engine_remove_target(
	struct cl_account *account,
	const struct cl_edit *from)
{
	struct ol_change change;
	struct cl_edit edit;

	memset(&edit, 0, sizeof(edit));
	edit.op = CL_REMOVE;
	edit.modified = -1;
	memcpy(edit.sent, from->sent, sizeof(edit.sent));
	edit.sent_count = from->sent_count;
	memset(&change, 0, sizeof(change));
	change.object = from->replaces;
	change.base = from->replaces_version;
	return engine_add_locked(account, &change, &edit, NULL);
}

/* Computes a deterministic UUID from uuid and touched using two FNV-1a passes. */
static void
engine_uuid(
	const char *uuid,
	uint64_t touched,
	char out[37])
{
	uint64_t h1;
	uint64_t h2;
	size_t i;
	uint8_t bytes[16];

	/* Computes the first 64-bit FNV-1a digest over uuid followed by touched. */
	h1 = ENGINE_FNV_OFFSET;
	if (uuid != NULL) {
		for (i = 0U; uuid[i] != '\0'; i++) {
			h1 ^= (uint8_t)uuid[i];
			h1 *= ENGINE_FNV_PRIME;
		}
	}
	for (i = 0U; i < 8U; i++) {
		h1 ^= (uint8_t)((touched >> (i * 8U)) & 0xffU);
		h1 *= ENGINE_FNV_PRIME;
	}

	/* Computes the second 64-bit FNV-1a digest with reversed domain mixing. */
	h2 = ENGINE_FNV_OFFSET ^ 0xa5U;
	for (i = 0U; i < 8U; i++) {
		h2 ^= (uint8_t)((touched >> (i * 8U)) & 0xffU);
		h2 *= ENGINE_FNV_PRIME;
	}
	if (uuid != NULL) {
		for (i = 0U; uuid[i] != '\0'; i++) {
			h2 ^= (uint8_t)uuid[i];
			h2 *= ENGINE_FNV_PRIME;
		}
	}
	for (i = 0U; i < 8U; i++) {
		h2 ^= (uint8_t)((h1 >> (i * 8U)) & 0xffU);
		h2 *= ENGINE_FNV_PRIME;
	}

	/* Formats the 128-bit digest as a canonical lowercase UUID string. */
	for (i = 0U; i < 8U; i++) {
		bytes[i] = (uint8_t)((h1 >> (i * 8U)) & 0xffU);
		bytes[8U + i] = (uint8_t)((h2 >> (i * 8U)) & 0xffU);
	}
	bytes[6] = (uint8_t)((bytes[6] & 0x0fU) | 0x40U);
	bytes[8] = (uint8_t)((bytes[8] & 0x3fU) | 0x80U);
	(void)snprintf(out,
		       37U,
		       "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		       bytes[0], bytes[1], bytes[2], bytes[3],
		       bytes[4], bytes[5], bytes[6], bytes[7],
		       bytes[8], bytes[9], bytes[10], bytes[11],
		       bytes[12], bytes[13], bytes[14], bytes[15]);
}

/* Returns the longest valid UTF-8 prefix length not exceeding max_bytes. */
static size_t
engine_utf8_prefix_len(
	const char *text,
	size_t max_bytes)
{
	size_t len;
	size_t pos;

	if (text == NULL)
		return 0U;
	len = strlen(text);
	if (len <= max_bytes)
		return len;

	pos = max_bytes;
	while (pos > 0U && (((unsigned char)text[pos]) & 0xc0U) == 0x80U)
		pos--;
	return pos;
}

/* Reports 1 when parent shows name in account->tree (caller holds account->lock). */
static int
engine_tree_has_name_locked(
	const struct cl_account *account,
	const char *parent,
	const char *name)
{
	struct cl_seen seen;
	size_t at;
	int found;

	if (account == NULL || account->tree == NULL || parent == NULL || name == NULL)
		return 0;

	memset(&seen, 0, sizeof(seen));
	found = cl_tree_find(account->tree, parent, name, &seen);
	if (found == 0)
		return 1;

	if (account->remote != NULL && account->remote->same_folded != 0) {
		at = 0U;
		while (cl_tree_each(account->tree, parent, &at, &seen) == 0) {
			if (cl_name_same_folded(seen.name, name) != 0)
				return 1;
		}
	}
	return 0;
}

/*
 * Selects an unused conflict sibling name checking both the local tree and
 * (when parent_is_real != 0) the remote service up to suffix 99.
 */
static int
engine_choose_conflict_name(
	struct cl_account *account,
	struct cl_line *line,
	const char *logical_parent,
	const char *eff_parent,
	int parent_is_real,
	const char *orig_name,
	int folder,
	char out[256],
	struct ol_outcome *outcome)
{
	unsigned idx;
	char cand[256];
	int in_tree;
	char found_id[1025];
	struct cl_item found_item;
	struct ol_outcome cout;

	out[0] = '\0';
	for (idx = 1U; idx <= ENGINE_CONFLICT_MAX; idx++) {
		cl_engine_conflict_name(account, orig_name, folder, idx, cand);

		cl_account_lock(account);
		in_tree = engine_tree_has_name_locked(account, logical_parent, cand);
		cl_account_unlock(account);
		if (in_tree != 0)
			continue;

		if (parent_is_real == 0) {
			(void)snprintf(out, 256U, "%s", cand);
			return 0;
		}

		memset(found_id, 0, sizeof(found_id));
		memset(&found_item, 0, sizeof(found_item));
		memset(&cout, 0, sizeof(cout));
		cout.reply.content_start = -1;
		cout.reply.content_total = -1;
		account->remote->child(account->remote_ctx,
				       line,
				       eff_parent,
				       cand,
				       found_id,
				       &found_item,
				       &cout);
		cl_item_clear(&found_item);

		if (cout.kind == OL_MISSING) {
			ol_outcome_clear(&cout);
			(void)snprintf(out, 256U, "%s", cand);
			return 0;
		}
		if (cout.kind == OL_DONE) {
			ol_outcome_clear(&cout);
			continue;
		}

		engine_copy_outcome(outcome, &cout);
		return -1;
	}

	/* Exhausted all 99 sibling suffixes within one minute: blocks conflict. */
	return -1;
}

/* Re-serializes ed into change->patch in place. */
static int
engine_update_change_patch(
	struct ol_change *change,
	const struct cl_edit *ed)
{
	char *txt;
	size_t len;
	struct mj_value *patch;
	int error;

	txt = NULL;
	len = 0U;
	error = cl_edit_store(ed, &txt, &len);
	if (error != 0)
		return error;

	patch = NULL;
	error = ol_json_parse(txt, len, &patch);
	free(txt);
	if (error != 0)
		return error;

	mj_free(change->patch);
	change->patch = patch;
	return 0;
}

/* Hard-links payload/<src_name> to payload/<dst_name> and fsyncs payload/. */
static int
engine_link_payload(
	struct cl_account *account,
	const char *src_name,
	const char *dst_name,
	uint64_t expected_size,
	int *linked_out)
{
	char dir_pay[4096];
	char src_path[4096];
	char dst_path[4096];
	struct stat st;
	int dfd;
	int error;

	*linked_out = 0;
	if (account->directory == NULL || src_name == NULL || src_name[0] == '\0' ||
	    dst_name == NULL || dst_name[0] == '\0')
		return EINVAL;

	(void)snprintf(dir_pay, sizeof(dir_pay), "%s/payload", account->directory);
	(void)snprintf(src_path, sizeof(src_path), "%s/payload/%s", account->directory, src_name);
	(void)snprintf(dst_path, sizeof(dst_path), "%s/payload/%s", account->directory, dst_name);

	/* Links payload or accepts an identical existing link from a prior attempt. */
	if (link(src_path, dst_path) != 0) {
		error = errno;
		if (error != EEXIST)
			return error;
		if (stat(dst_path, &st) != 0)
			return errno;
		if ((uint64_t)st.st_size != expected_size)
			return EEXIST;
	} else {
		*linked_out = 1;
	}

	/* Flushes the payload directory entry durably to disk. */
	dfd = open(dir_pay, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dfd < 0)
		return errno;
	error = 0;
	if (fsync(dfd) != 0)
		error = errno;
	(void)close(dfd);
	return error;
}

/* A random uuid, as the ones the store names payloads with. */
static int
engine_new_uuid(
	char uuid[37])
{
	unsigned char rnd[16];
	size_t done;
	ssize_t got;

	/* Sixteen bytes from the system. */
	done = 0U;
	while (done < sizeof(rnd)) {
		got = getrandom(rnd + done, sizeof(rnd) - done, 0U);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		done += (size_t)got;
	}

	/* The version and variant of a random uuid. */
	rnd[6] = (unsigned char)((rnd[6] & 0x0fU) | 0x40U);
	rnd[8] = (unsigned char)((rnd[8] & 0x3fU) | 0x80U);
	(void)snprintf(uuid, 37U,
		       "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		       rnd[0], rnd[1], rnd[2], rnd[3], rnd[4], rnd[5], rnd[6], rnd[7],
		       rnd[8], rnd[9], rnd[10], rnd[11], rnd[12], rnd[13], rnd[14], rnd[15]);

	/* Succeeded: uuid holds the name. */
	return 0;
}

/*
 * A thing this device put in the service's bin because it was replaced leaves
 * the list of the service's things at once, so it does not show again if the
 * next round of changes does not come.  One whose own changes still wait is
 * left for that round.
 */
static void
engine_forget_binned(
	struct cl_account *account,
	const char *id)
{
	const struct cl_change *waiting;
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_batch *batch;
	size_t at;
	int error;

	/* Its row in the list. */
	error = ol_key(key, sizeof(key), "drive", id);
	if (error != 0)
		return;

	cl_account_lock(account);

	/* Removed while no change of it waits; a failure leaves it to the round. */
	at = 0U;
	error = cl_order_of(account->order, id, &at, &waiting);
	if (error == ENOENT) {
		batch = NULL;
		error = ol_batch_new(&batch);
		if (error == 0) {
			error = ol_batch_delete(batch, key);
			if (error == 0)
				(void)ol_db_commit(account->db, batch);
			ol_batch_free(batch);
		}
	}

	cl_account_unlock(account);
}

/* Gives the next waiting change after *after that is on object, as object is known now. */
static int
engine_next_follower(
	struct cl_account *account,
	const char *object,
	uint64_t *after,
	struct ol_change *follower)
{
	char resolved[1025];
	int different;
	int error;

	for (;;) {
		memset(follower, 0, sizeof(*follower));
		error = ol_queue_next(account->queue, NULL, *after, follower);
		if (error != 0)
			return error;
		*after = follower->seq;

		/* A change on no object, or on a name that cannot be resolved, is not this one's. */
		if (follower->object != NULL && follower->object[0] != '\0') {
			error = engine_resolve_id(account->db, follower->object, resolved, sizeof(resolved), NULL);
			if (error == 0) {
				different = strcmp(resolved, object);
				if (different == 0)
					return 0;
			}
		}
		ol_change_clear(follower);
	}
}

/* Derives the uuid a follower takes on the copy; on another copy it takes another one. */
static void
engine_follower_uuid(
	const struct ol_change *follower,
	const char *copy,
	char out[37])
{
	uint64_t touched;
	uint64_t which;

	touched = follower->touched;
	if (touched == 0ULL)
		touched = follower->seq;
	which = strtoull(copy, NULL, 16);
	engine_uuid(follower->uuid, touched ^ which, out);
}

/*
 * Looks at the copy an earlier try of the fork made: spoiled when the user has
 * worked on it since, left when something on the object has not reached it.
 */
static int
engine_fork_spoiled(
	struct cl_account *account,
	const struct ol_change *change,
	const char *object,
	const char *version,
	const char *copy,
	int *spoiled,
	int *left)
{
	char target[64];
	char resolved[1025];
	char fuuid[37];
	const struct cl_change *waiting;
	const char *held;
	struct cl_write write;
	struct ol_change follower;
	struct cl_edit edit;
	uint64_t after;
	size_t at;
	int real;
	int ours;
	int known;
	int error;

	*spoiled = 0;
	*left = 0;
	(void)snprintf(target, sizeof(target), "new-%s", copy);
	real = 1;
	error = engine_resolve_id(account->db, target, resolved, sizeof(resolved), &real);
	if (error != 0)
		return error;

	/* The last version the copy's waiting changes hold; it points into the order index. */
	(void)cl_account_sync_locked(account);
	held = NULL;
	at = 0U;
	for (;;) {
		error = cl_order_of(account->order, target, &at, &waiting);
		if (error != 0)
			break;
		if (waiting->edit != NULL && waiting->edit->version != NULL && waiting->edit->version[0] != '\0')
			held = waiting->edit->version;
	}

	/* A copy not at the service with nothing waiting was given up by the user. */
	if (real == 0 && at == 0U)
		*spoiled = 1;

	/* An open write of the copy is the user's work; one of the object is still to be moved. */
	if (account->store != NULL) {
		error = cl_store_write_of(account->store, resolved, &write);
		if (error == 0) {
			cl_write_clear(&write);
			*spoiled = 1;
		} else if (error != ENOENT) {
			return error;
		}
		error = cl_store_write_of(account->store, object, &write);
		if (error == 0) {
			cl_write_clear(&write);
			*left = 1;
		} else if (error != ENOENT) {
			return error;
		}
	}

	/* The fork put there the change's version or one of its followers'. */
	ours = 0;
	if (held != NULL && version != NULL && strcmp(held, version) == 0)
		ours = 1;
	after = change->seq;
	for (;;) {
		error = engine_next_follower(account, object, &after, &follower);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		error = engine_parse_edit(&follower, &edit);
		if (error != 0) {
			ol_change_clear(&follower);
			return error;
		}
		if (held != NULL && follower.base != NULL && strcmp(held, follower.base) == 0)
			ours = 1;
		if (held != NULL && edit.version != NULL && strcmp(held, edit.version) == 0)
			ours = 1;

		/* A follower the queue does not know under this copy has not reached it. */
		engine_follower_uuid(&follower, copy, fuuid);
		known = ol_queue_knows(account->queue, fuuid);
		if (known == 0)
			*left = 1;
		cl_edit_clear(&edit);
		ol_change_clear(&follower);
	}
	if (held != NULL && ours == 0)
		*spoiled = 1;

	/* Succeeded: spoiled and left tell what the retry may do. */
	return 0;
}

/*
 * Splits local bytes and following queued/open edits onto a new forked object
 * under account->lock so both local and remote contents survive a conflict.
 */
static int
engine_fork(
	struct cl_account *account,
	const struct ol_change *change,
	const char *orig_resolved_id,
	const struct cl_edit *orig_ed,
	const char *fork_parent,
	const char *fork_name,
	struct ol_outcome *outcome)
{
	char uuid2[37];
	char next[37];
	char object2[64];
	char target_obj[1025];
	int obj2_resolved;
	uint64_t touched_val;
	int linked_main;
	char main_dst_path[4096];
	struct ol_change mk_ch;
	struct cl_edit mk_ed;
	uint64_t mk_seq;
	uint64_t after_seq;
	struct ol_change fch;
	struct cl_edit fed;
	char fuuid[37];
	int f_linked;
	char f_dst_path[4096];
	struct ol_change mv_ch;
	uint64_t mv_seq;
	int known;
	int spoiled;
	int left;
	int fail_err;
	int error;

	cl_account_lock(account);

	/* Step 1: derives deterministic uuid2 from uuid and touched, going on with the newest copy an earlier try made. */
	touched_val = (change->touched != 0ULL) ? change->touched : change->seq;
	engine_uuid(change->uuid, touched_val, uuid2);
	engine_uuid(uuid2, touched_val, next);
	for (;;) {
		known = ol_queue_knows(account->queue, next);
		if (known == 0)
			break;
		memcpy(uuid2, next, sizeof(uuid2));
		engine_uuid(uuid2, touched_val, next);
	}

	/* A copy the user has worked on stays as it is; what is still on the object goes to another. */
	spoiled = 0;
	known = ol_queue_knows(account->queue, uuid2);
	if (known != 0) {
		error = engine_fork_spoiled(account, change, orig_resolved_id, orig_ed->version, uuid2, &spoiled, &left);
		if (error != 0) {
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
		if (spoiled != 0 && left != 0) {
			memcpy(uuid2, next, sizeof(uuid2));
			spoiled = 0;
		}
	}
	(void)snprintf(object2, sizeof(object2), "new-%s", uuid2);
	CL_ENG_STOP("fork_after_step1");

	/* Step 2: hard-links payload/<src> -> payload/<uuid2> and fsyncs payload/. */
	linked_main = 0;
	main_dst_path[0] = '\0';
	if (change->payload != NULL && change->payload[0] != '\0') {
		fail_err = CL_ENG_FAIL("fork_step2_fail");
		if (fail_err != 0) {
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
		(void)snprintf(main_dst_path, sizeof(main_dst_path), "%s/payload/%s", account->directory, uuid2);
		error = engine_link_payload(account, change->payload, uuid2, change->payload_size, &linked_main);
		if (error != 0) {
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
	}
	CL_ENG_STOP("fork_after_step2");

	/* Step 3: adds CL_MAKE for object2 with uuid2 (no-op if already queued/done). */
	fail_err = CL_ENG_FAIL("fork_step3_fail");
	if (fail_err != 0) {
		if (linked_main != 0)
			(void)unlink(main_dst_path);
		cl_account_unlock(account);
		outcome->kind = OL_FAILED;
		return -1;
	}

	memset(&mk_ch, 0, sizeof(mk_ch));
	memcpy(mk_ch.uuid, uuid2, 37U);
	mk_ch.object = object2;
	mk_ch.base = "";
	if (change->payload != NULL && change->payload[0] != '\0') {
		mk_ch.payload = uuid2;
		mk_ch.payload_size = change->payload_size;
		memcpy(mk_ch.payload_hash, change->payload_hash, 65U);
	}

	memset(&mk_ed, 0, sizeof(mk_ed));
	mk_ed.op = CL_MAKE;
	mk_ed.folder = 0;
	mk_ed.parent = (char *)fork_parent;
	mk_ed.name = (char *)fork_name;
	mk_ed.version = orig_ed->version;
	mk_ed.modified = orig_ed->modified;

	mk_seq = 0ULL;
	error = engine_add_locked(account, &mk_ch, &mk_ed, &mk_seq);
	if (error != 0) {
		if (linked_main != 0)
			(void)unlink(main_dst_path);
		cl_account_unlock(account);
		outcome->kind = OL_FAILED;
		return -1;
	}
	(void)cl_account_sync_locked(account);
	CL_ENG_STOP("fork_after_step3");

	/* Resolves target_obj in case object2 already became a persistent id. */
	obj2_resolved = 1;
	error = engine_resolve_id(account->db, object2, target_obj, sizeof(target_obj), &obj2_resolved);
	if (error != 0) {
		cl_account_unlock(account);
		outcome->kind = OL_FAILED;
		return -1;
	}

	/* Step 4: copies later queued changes on orig_resolved_id to the copy in seq order. */
	after_seq = change->seq;
	for (;;) {
		error = engine_next_follower(account, orig_resolved_id, &after_seq, &fch);
		if (error == ENOENT)
			break;
		if (error != 0) {
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}

		fail_err = CL_ENG_FAIL("fork_step4_add_fail");
		if (fail_err != 0) {
			ol_change_clear(&fch);
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}

		if (engine_parse_edit(&fch, &fed) != 0) {
			ol_change_clear(&fch);
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
		if (fed.op == CL_REMOVE) {
			fed.folder = 0;
			fed.tree = 0;
		}

		engine_follower_uuid(&fch, uuid2, fuuid);

		f_linked = 0;
		f_dst_path[0] = '\0';
		if (fch.payload != NULL && fch.payload[0] != '\0') {
			(void)snprintf(f_dst_path, sizeof(f_dst_path), "%s/payload/%s", account->directory, fuuid);
			error = engine_link_payload(account, fch.payload, fuuid, fch.payload_size, &f_linked);
			if (error != 0) {
				cl_edit_clear(&fed);
				ol_change_clear(&fch);
				cl_account_unlock(account);
				outcome->kind = OL_FAILED;
				return -1;
			}
		}

		memset(&mv_ch, 0, sizeof(mv_ch));
		memcpy(mv_ch.uuid, fuuid, 37U);
		mv_ch.object = target_obj;
		mv_ch.base = fch.base;
		mv_ch.added = fch.added;
		if (fch.payload != NULL && fch.payload[0] != '\0') {
			mv_ch.payload = fuuid;
			mv_ch.payload_size = fch.payload_size;
			memcpy(mv_ch.payload_hash, fch.payload_hash, 65U);
		}

		mv_seq = 0ULL;
		error = engine_add_locked(account, &mv_ch, &fed, &mv_seq);
		cl_edit_clear(&fed);
		if (error != 0) {
			if (f_linked != 0)
				(void)unlink(f_dst_path);
			ol_change_clear(&fch);
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
		CL_ENG_STOP("fork_after_step4_add");
		ol_change_clear(&fch);
	}
	(void)cl_account_sync_locked(account);

	/* Step 5: moves cached copy, active write, tree node, and open handles. */
	fail_err = CL_ENG_FAIL("fork_step5_fail");
	if (fail_err != 0) {
		cl_account_unlock(account);
		outcome->kind = OL_FAILED;
		return -1;
	}

	/* A copy of the user's own, with nothing left to move onto it, keeps its cache. */
	if (account->store != NULL && spoiled == 0) {
		if (obj2_resolved != 0) {
			error = cl_store_forked(account->store, orig_resolved_id, object2, fork_parent, fork_name);
			if (error == 0)
				error = cl_store_became(account->store, object2, target_obj, orig_ed->version);
		} else {
			error = cl_store_forked(account->store, orig_resolved_id, object2, fork_parent, fork_name);
		}
		if (error != 0) {
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
	}
	CL_ENG_STOP("fork_after_step5_store");

	/* Step 6: discards the originals only now that the copy holds them all. */
	after_seq = change->seq;
	for (;;) {
		error = engine_next_follower(account, orig_resolved_id, &after_seq, &fch);
		if (error == ENOENT)
			break;
		if (error == 0) {
			ol_change_clear(&fch);
			error = CL_ENG_FAIL("fork_step6_fail");
		}
		if (error == 0)
			error = ol_queue_discard(account->queue, after_seq);
		if (error != 0) {
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
		(void)cl_account_sync_locked(account);
		CL_ENG_STOP("fork_after_step6_discard");
	}

	/* Step 7: the file number goes with the user's bytes, and the holders are told. */
	if (account->tree != NULL) {
		error = cl_tree_forked(account->tree, orig_resolved_id, target_obj);
		if (error != 0 && error != ENOENT) {
			cl_account_unlock(account);
			outcome->kind = OL_FAILED;
			return -1;
		}
	}
	CL_ENG_STOP("fork_after_step5_tree");

	(void)cl_account_sync_locked(account);
	if (account->hooks.moved != NULL)
		account->hooks.moved(account->hooks.context, orig_resolved_id, target_obj);
	CL_ENG_STOP("fork_before_done");

	cl_account_unlock(account);
	cl_account_wake_senders(account);
	return 0;
}

/* Cleans up blocked MAKEs rendered obsolete by a trailing REMOVE or replaces. */
static void
engine_unwanted(
	struct cl_account *account,
	struct cl_line *line,
	int *discarded_out)
{
	uint64_t after;
	struct ol_change ch;
	int unwanted;
	size_t at;
	const struct cl_change *ord_ch;
	struct cl_edit ed;
	const char *cand_parents[1U + CL_SENT_MAX];
	const char *cand_names[1U + CL_SENT_MAX];
	size_t cand_count;
	size_t idx;
	unsigned sidx;
	int can_discard;
	int binned;
	char eff_parent[1025];
	int pres_ok;
	char found_id[1025];
	struct cl_item found_item;
	int other;
	struct ol_outcome cout;
	struct ol_outcome eout;
	struct ol_outcome bout;
	int is_empty;
	int derr;

	*discarded_out = 0;
	after = 0ULL;
	for (;;) {
		memset(&ch, 0, sizeof(ch));
		if (ol_queue_next(account->queue, NULL, after, &ch) != 0)
			break;
		after = ch.seq;

		if (ch.state != OL_CHANGE_BLOCKED || strcmp(ch.error, "returned") == 0 ||
		    ch.op != CL_MAKE || ch.object == NULL || strncmp(ch.object, "new-", 4U) != 0) {
			ol_change_clear(&ch);
			continue;
		}

		/* Checks under account->lock whether ch has a later REMOVE or replaces target. */
		unwanted = 0;
		cl_account_lock(account);
		if (cl_order_replaced(account->order, ch.object) != 0ULL) {
			unwanted = 1;
		} else {
			at = 0U;
			ord_ch = NULL;
			while (cl_order_of(account->order, ch.object, &at, &ord_ch) == 0) {
				if (ord_ch->seq > ch.seq && ord_ch->edit != NULL &&
				    ord_ch->edit->op == CL_REMOVE) {
					unwanted = 1;
					break;
				}
			}
		}
		cl_account_unlock(account);

		if (unwanted == 0) {
			ol_change_clear(&ch);
			continue;
		}

		/* Discards directly when no prior upload attempt could have landed. */
		if (ch.unsure == 0) {
			derr = ol_queue_discard(account->queue, ch.seq);
			ol_change_clear(&ch);
			if (derr == 0) {
				cl_account_lock(account);
				cl_account_unlock(account);
				*discarded_out = 1;
			}
			continue;
		}

		/* When unsure == 1, verifies and bins any remote item we created first. */
		if (engine_parse_edit(&ch, &ed) != 0) {
			ol_change_clear(&ch);
			continue;
		}

		cand_count = 0U;
		if (ed.parent != NULL && ed.parent[0] != '\0' &&
		    ed.name != NULL && ed.name[0] != '\0') {
			cand_parents[cand_count] = ed.parent;
			cand_names[cand_count] = ed.name;
			cand_count++;
		}
		for (sidx = ed.sent_count; sidx > 0U; sidx--) {
			const struct cl_sent *st;
			size_t dup;
			int is_dup;

			st = &ed.sent[sidx - 1U];
			if (st->parent == NULL || st->parent[0] == '\0' ||
			    st->name == NULL || st->name[0] == '\0') {
				continue;
			}
			is_dup = 0;
			for (dup = 0U; dup < cand_count; dup++) {
				if (strcmp(cand_parents[dup], st->parent) == 0 &&
				    strcmp(cand_names[dup], st->name) == 0) {
					is_dup = 1;
					break;
				}
			}
			if (is_dup == 0 && cand_count < 1U + CL_SENT_MAX) {
				cand_parents[cand_count] = st->parent;
				cand_names[cand_count] = st->name;
				cand_count++;
			}
		}

		can_discard = 1;
		binned = 0;
		for (idx = 0U; idx < cand_count; idx++) {
			pres_ok = 1;
			if (engine_resolve_id(account->db,
					      cand_parents[idx],
					      eff_parent,
					      sizeof(eff_parent),
					      &pres_ok) != 0 || pres_ok == 0) {
				continue;
			}

			memset(found_id, 0, sizeof(found_id));
			memset(&found_item, 0, sizeof(found_item));
			memset(&cout, 0, sizeof(cout));
			cout.reply.content_start = -1;
			cout.reply.content_total = -1;
			other = 0;
			engine_child(account,
				     line,
				     eff_parent,
				     cand_names[idx],
				     ch.object,
				     found_id,
				     &found_item,
				     &other,
				     &cout);
			if (cout.kind == OL_MISSING) {
				ol_outcome_clear(&cout);
				cl_item_clear(&found_item);
				continue;
			}
			if (cout.kind != OL_DONE) {
				ol_outcome_clear(&cout);
				cl_item_clear(&found_item);
				can_discard = 0;
				break;
			}
			ol_outcome_clear(&cout);

			if (other == 0) {
				if (ed.folder != 0 && found_item.kind == (unsigned)CL_FOLDER) {
					is_empty = 0;
					memset(&eout, 0, sizeof(eout));
					eout.reply.content_start = -1;
					eout.reply.content_total = -1;
					account->remote->empty(account->remote_ctx,
							       line,
							       found_id,
							       &is_empty,
							       &eout);
					if (eout.kind != OL_DONE && eout.kind != OL_MISSING) {
						ol_outcome_clear(&eout);
						cl_item_clear(&found_item);
						can_discard = 0;
						break;
					}
					if (eout.kind == OL_DONE && is_empty != 0) {
						memset(&bout, 0, sizeof(bout));
						bout.reply.content_start = -1;
						bout.reply.content_total = -1;
						account->remote->bin(account->remote_ctx,
								     line,
								     found_id,
								     &found_item,
								     &bout);
						if (bout.kind != OL_DONE && bout.kind != OL_MISSING) {
							ol_outcome_clear(&bout);
							ol_outcome_clear(&eout);
							cl_item_clear(&found_item);
							can_discard = 0;
							break;
						}
						ol_outcome_clear(&bout);
						binned = 1;
					}
					ol_outcome_clear(&eout);
				} else if (ed.folder == 0 && found_item.kind == (unsigned)CL_FILE &&
					   engine_is_ours(&found_item, ed.version, &ed) != 0) {
					memset(&bout, 0, sizeof(bout));
					bout.reply.content_start = -1;
					bout.reply.content_total = -1;
					account->remote->bin(account->remote_ctx,
							     line,
							     found_id,
							     &found_item,
							     &bout);
					if (bout.kind != OL_DONE && bout.kind != OL_MISSING) {
						ol_outcome_clear(&bout);
						cl_item_clear(&found_item);
						can_discard = 0;
						break;
					}
					ol_outcome_clear(&bout);
					binned = 1;
				}
			}
			cl_item_clear(&found_item);
			if (binned != 0)
				break;
		}

		cl_edit_clear(&ed);
		if (can_discard != 0) {
			derr = ol_queue_discard(account->queue, ch.seq);
			if (derr == 0) {
				cl_account_lock(account);
				cl_account_unlock(account);
				*discarded_out = 1;
			}
		}
		ol_change_clear(&ch);
	}
}

/* Resolves CL_MAKE conflict against settle (adopting match or renaming). */
static unsigned
engine_conflict_make(
	struct cl_account *account,
	struct cl_line *line,
	struct ol_change *change,
	struct cl_edit *ed,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	char eff_parent[1025];
	int parent_is_real;
	struct cl_item found_item;
	char found_id[1025];
	int taken;
	char cname[256];
	char *dup_name;

	/* Resolves parent id (reporting gone if a new- parent vanished). */
	parent_is_real = 1;
	if (engine_resolve_id(account->db, ed->parent, eff_parent, sizeof(eff_parent), &parent_is_real) != 0) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}
	if (parent_is_real == 0 && engine_parent_exists_in_queue(account, eff_parent) == 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "gone");
		return OL_CONFLICT_BLOCK;
	}

	/* Nothing occupies the target name anymore: retries MAKE as-is. */
	if (settle->gone != 0)
		return OL_CONFLICT_AGAIN;

	/* Decodes the remote item occupying the target slot and checks ownership. */
	memset(&found_item, 0, sizeof(found_item));
	if (settle->value == NULL || settle->length == 0U ||
	    cl_item_read(settle->value, settle->length, &found_item) != 0) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}

	found_id[0] = '\0';
	if (settle->key != NULL)
		(void)cl_account_decode_item_key(settle->key, found_id, sizeof(found_id));
	taken = 1;
	if (found_id[0] != '\0') {
		cl_account_lock(account);
		taken = engine_is_taken_locked(account, found_id, change->object);
		cl_account_unlock(account);
	}

	/* Adopts an unclaimed matching folder or already-delivered file. */
	if (taken == 0) {
		if (ed->folder != 0 && found_item.kind == (unsigned)CL_FOLDER) {
			cl_item_clear(&found_item);
			return OL_CONFLICT_DONE;
		}
		if (ed->folder == 0 && found_item.kind == (unsigned)CL_FILE &&
		    engine_already_there(account->remote,
					 &found_item,
					 ed->version,
					 change->payload_size,
					 ed->modified,
					 change->unsure) != 0) {
			cl_item_clear(&found_item);
			return OL_CONFLICT_DONE;
		}
	}
	cl_item_clear(&found_item);

	/* Renames the local creation to an unused conflict sibling name. */
	if (engine_choose_conflict_name(account,
					line,
					ed->parent,
					eff_parent,
					parent_is_real,
					ed->name,
					ed->folder,
					cname,
					outcome) != 0) {
		return OL_CONFLICT_BLOCK;
	}

	dup_name = strdup(cname);
	if (dup_name == NULL) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}
	free(ed->name);
	ed->name = dup_name;
	if (engine_update_change_patch(change, ed) != 0) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}

	return OL_CONFLICT_AGAIN;
}

/* Resolves CL_CONTENT conflict (forking when gone/not-ours, else move rules). */
static unsigned
engine_conflict_content(
	struct cl_account *account,
	struct cl_line *line,
	struct ol_change *change,
	const char *resolved_id,
	int res_ok,
	struct cl_edit *ed,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	char ikey[OL_DB_KEY_MAX + 1U];
	void *raw;
	size_t raw_len;
	int igone;
	struct cl_item last_item;
	const char *fork_parent;
	const char *orig_name;
	struct cl_item cur_item;
	char eff_parent[1025];
	int parent_is_real;
	char cname[256];
	unsigned res;

	/* Remote file is gone: forks with original parent and name. */
	if (settle->gone != 0) {
		memset(&last_item, 0, sizeof(last_item));
		if (res_ok != 0 && ol_key(ikey, sizeof(ikey), "drive", resolved_id) == 0) {
			raw = NULL;
			raw_len = 0U;
			igone = 0;
			if (ol_item_get(account->db, ikey, &raw, &raw_len, &igone) == 0) {
				(void)cl_item_read(raw, raw_len, &last_item);
				free(raw);
			}
		}

		fork_parent = (ed->parent != NULL && ed->parent[0] != '\0') ? ed->parent :
			      ((last_item.parent != NULL && last_item.parent[0] != '\0') ? last_item.parent : account->root_id);
		orig_name = (ed->name != NULL && ed->name[0] != '\0') ? ed->name :
			    ((last_item.name != NULL && last_item.name[0] != '\0') ? last_item.name : "file");

		if (engine_fork(account, change, resolved_id, ed, fork_parent, orig_name, outcome) != 0) {
			cl_item_clear(&last_item);
			return OL_CONFLICT_BLOCK;
		}
		cl_item_clear(&last_item);
		if (res_ok != 0)
			(void)engine_set_settle(resolved_id, NULL, 1, settle);
		return OL_CONFLICT_DONE;
	}

	/* Decodes the live remote item and checks whether it is ours. */
	memset(&cur_item, 0, sizeof(cur_item));
	if (settle->value == NULL || settle->length == 0U ||
	    cl_item_read(settle->value, settle->length, &cur_item) != 0) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}

	if (engine_is_ours(&cur_item, change->base, ed) != 0) {
		res = engine_conflict_move_or_ours(account,
						   line,
						   change,
						   resolved_id,
						   res_ok,
						   ed,
						   &cur_item,
						   outcome);
		cl_item_clear(&cur_item);
		return res;
	}

	/* Remote file was changed by someone else: forks to a conflict sibling name. */
	fork_parent = (ed->parent != NULL && ed->parent[0] != '\0') ? ed->parent :
		      ((cur_item.parent != NULL && cur_item.parent[0] != '\0') ? cur_item.parent : account->root_id);
	orig_name = (ed->name != NULL && ed->name[0] != '\0') ? ed->name :
		    ((cur_item.name != NULL && cur_item.name[0] != '\0') ? cur_item.name : "file");

	parent_is_real = 1;
	if (engine_resolve_id(account->db, fork_parent, eff_parent, sizeof(eff_parent), &parent_is_real) != 0) {
		cl_item_clear(&cur_item);
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}
	if (parent_is_real == 0 && engine_parent_exists_in_queue(account, eff_parent) == 0) {
		cl_item_clear(&cur_item);
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "gone");
		return OL_CONFLICT_BLOCK;
	}

	if (engine_choose_conflict_name(account,
					line,
					fork_parent,
					eff_parent,
					parent_is_real,
					orig_name,
					0,
					cname,
					outcome) != 0) {
		cl_item_clear(&cur_item);
		return OL_CONFLICT_BLOCK;
	}

	if (engine_fork(account, change, resolved_id, ed, fork_parent, cname, outcome) != 0) {
		cl_item_clear(&cur_item);
		return OL_CONFLICT_BLOCK;
	}

	cl_item_clear(&cur_item);
	return OL_CONFLICT_DONE;
}

/* Resolves CL_MOVE or ours-version CL_CONTENT conflict (checking x and slot). */
static unsigned
engine_conflict_move_or_ours(
	struct cl_account *account,
	struct cl_line *line,
	struct ol_change *change,
	const char *resolved_id,
	int res_ok,
	struct cl_edit *ed,
	const struct cl_item *cur_item,
	struct ol_outcome *outcome)
{
	const char *base_parent;
	const char *orig_name;
	char eff_parent[1025];
	int parent_is_real;
	int is_folder;
	char x_id[1025];
	int x_resolved;
	struct cl_item x_item;
	struct ol_outcome x_out;
	int x_ours;
	char child_id[1025];
	struct cl_item child_item;
	struct ol_outcome c_out;
	int other;
	int slot_taken;
	char cname[256];
	char *dup_name;

	(void)res_ok;
	is_folder = (cur_item->kind == (unsigned)CL_FOLDER) ? 1 : 0;
	base_parent = (ed->parent != NULL && ed->parent[0] != '\0') ? ed->parent :
		      ((cur_item->parent != NULL && cur_item->parent[0] != '\0') ? cur_item->parent : account->root_id);
	orig_name = (ed->name != NULL && ed->name[0] != '\0') ? ed->name :
		    ((cur_item->name != NULL && cur_item->name[0] != '\0') ? cur_item->name : "file");

	parent_is_real = 1;
	if (engine_resolve_id(account->db, base_parent, eff_parent, sizeof(eff_parent), &parent_is_real) != 0) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_BLOCK;
	}
	if (parent_is_real == 0 && engine_parent_exists_in_queue(account, eff_parent) == 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "gone");
		return OL_CONFLICT_BLOCK;
	}

	/* Checks whether replacement target x changed remotely since seen. */
	if (ed->replaces != NULL && ed->replaces[0] != '\0') {
		x_resolved = 1;
		if (engine_resolve_id(account->db, ed->replaces, x_id, sizeof(x_id), &x_resolved) != 0) {
			outcome->kind = OL_FAILED;
			return OL_CONFLICT_BLOCK;
		}
		if (x_resolved != 0) {
			memset(&x_item, 0, sizeof(x_item));
			memset(&x_out, 0, sizeof(x_out));
			x_out.reply.content_start = -1;
			x_out.reply.content_total = -1;
			account->remote->item(account->remote_ctx, line, x_id, &x_item, &x_out);
			if (x_out.kind != OL_DONE && x_out.kind != OL_MISSING) {
				cl_item_clear(&x_item);
				engine_copy_outcome(outcome, &x_out);
				return OL_CONFLICT_BLOCK;
			}
			if (x_out.kind == OL_DONE) {
				(void)engine_took(account, x_id, &x_item, 0, NULL);
				x_ours = engine_is_ours(&x_item, ed->replaces_version, ed);
				cl_item_clear(&x_item);
				ol_outcome_clear(&x_out);
				if (x_ours == 0) {
					free(ed->replaces);
					ed->replaces = NULL;
					free(ed->replaces_version);
					ed->replaces_version = NULL;

					if (engine_choose_conflict_name(account,
									line,
									base_parent,
									eff_parent,
									parent_is_real,
									orig_name,
									is_folder,
									cname,
									outcome) != 0) {
						return OL_CONFLICT_BLOCK;
					}
					dup_name = strdup(cname);
					if (dup_name == NULL) {
						outcome->kind = OL_FAILED;
						return OL_CONFLICT_BLOCK;
					}
					free(ed->name);
					ed->name = dup_name;
					if (engine_update_change_patch(change, ed) != 0) {
						outcome->kind = OL_FAILED;
						return OL_CONFLICT_BLOCK;
					}
					return OL_CONFLICT_AGAIN;
				}
			} else {
				cl_item_clear(&x_item);
				ol_outcome_clear(&x_out);
			}
		}
	}

	/* Checks whether another object occupies the destination name. */
	if (parent_is_real != 0 && orig_name != NULL && orig_name[0] != '\0') {
		memset(child_id, 0, sizeof(child_id));
		memset(&child_item, 0, sizeof(child_item));
		memset(&c_out, 0, sizeof(c_out));
		c_out.reply.content_start = -1;
		c_out.reply.content_total = -1;
		other = 0;
		engine_child(account, line, eff_parent, orig_name, resolved_id, child_id, &child_item, &other, &c_out);
		if (c_out.kind != OL_DONE && c_out.kind != OL_MISSING) {
			cl_item_clear(&child_item);
			engine_copy_outcome(outcome, &c_out);
			return OL_CONFLICT_BLOCK;
		}
		if (c_out.kind == OL_DONE) {
			slot_taken = (strcmp(child_id, resolved_id) != 0 &&
				      (account->remote->names == CL_NAMES_ONEDRIVE || other != 0)) ? 1 : 0;
			cl_item_clear(&child_item);
			ol_outcome_clear(&c_out);
			if (slot_taken != 0) {
				if (engine_choose_conflict_name(account,
								line,
								base_parent,
								eff_parent,
								parent_is_real,
								orig_name,
								is_folder,
								cname,
								outcome) != 0) {
					return OL_CONFLICT_BLOCK;
				}
				dup_name = strdup(cname);
				if (dup_name == NULL) {
					outcome->kind = OL_FAILED;
					return OL_CONFLICT_BLOCK;
				}
				free(ed->name);
				ed->name = dup_name;
				if (engine_update_change_patch(change, ed) != 0) {
					outcome->kind = OL_FAILED;
					return OL_CONFLICT_BLOCK;
				}
				return OL_CONFLICT_AGAIN;
			}
		} else {
			cl_item_clear(&child_item);
			ol_outcome_clear(&c_out);
		}
	}

	/* Neither x nor destination slot is conflicted: retries with updated ETag. */
	return OL_CONFLICT_AGAIN;
}
