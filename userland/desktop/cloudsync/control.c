/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The control's answers (control.h).
 *
 * A row is one change the queue holds, one write not finished or bytes left
 * without a record, or one file that could not be downloaded.  Rows are
 * gathered for each mounted account under its lock, copied, and written as
 * JSON after the lock is let go.  A folder the service would not make stands
 * for everything waiting inside it.
 *
 * Nothing here waits for the network: what takes long goes to the account's
 * sending thread (cl_run_job), to the fetch threads, or, for moving files
 * into the home (local.c), to the daemon's thread for commands, which runs
 * beside the account's thread.
 */

#include "userland/desktop/cloudsync/control.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/fetch.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/local.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/run.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/words.h"
#include "userland/desktop/mediastorage/json.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* One answer's rows, and the most bytes of them before the page is cut short. */
#define CONTROL_PAGE		32U
#define CONTROL_ANSWER_MAX	(60U * 1024U)

/* A change waits this long behind another before the row says so; a write open this long is a row. */
#define CONTROL_BEHIND_SECONDS	30
#define CONTROL_OPEN_SECONDS	600

#define CONTROL_MARKS_MAX	512U
#define CONTROL_TRASH_MAX	64U
#define CONTROL_FETCH_TRIES	3U
#define CONTROL_DEPTH_MAX	256U
#define CONTROL_FREE_BATCH	64U	/* files a freeing of a folder lets go under the locks at a time */
#define CONTROL_FREE_REST_NS	10000000L	/* the rest between two batches */

/* The tests run the daemon's clock faster (see libonline's daemon.c). */
#ifndef OL_DAEMON_TIME_DIV
#define OL_DAEMON_TIME_DIV	1LL
#endif
#define CONTROL_REST_MS		(30000LL / OL_DAEMON_TIME_DIV)	/* the files asked for wait this long without a network */

#ifdef CL_STORE_TEST_HOOKS
extern void cl_store_test_stop_hook(const char *tag);
#define CONTROL_STOP(tag)	cl_store_test_stop_hook(tag)
#else
#define CONTROL_STOP(tag)	((void)0)
#endif

/* The order of the rows: the changes, the writes, the downloads that failed, the downloads on their way. */
enum control_section {
	CONTROL_Q = 0,
	CONTROL_W,
	CONTROL_F,
	CONTROL_D
};

/* A change of the queue, copied under the account's lock. */
struct control_change {
	uint64_t seq;
	uint64_t waits;			/* the seq it waits for; 0: none or not known */
	char *object;
	unsigned op;
	int folder;
	unsigned state;
	int full;			/* waiting because the service is full */
	int64_t added;
	size_t head;			/* 1 + the index of the folder it is inside; 0: a row of its own */
	uint64_t fold;			/* for a folder the service would not make: how many are inside */
};

/* A write not finished, or bytes left in edit/ without a record. */
struct control_write {
	uint64_t file;
	char *object;			/* NULL for bytes without a record */
	int64_t since;
	int open;
	int error;			/* of the last try to finish it */
	size_t head;			/* as control_change's */
};

/* What one account holds, gathered under its lock. */
struct control_state {
	struct control_change *changes;
	size_t change_count;
	size_t change_room;
	struct control_write *writes;
	size_t write_count;
	size_t write_room;
};

/* A row of the section asked for, before its words are gathered. */
struct control_entry {
	unsigned section;
	uint64_t number;
	size_t index;			/* into the state's changes or writes, the account's fetch failures, or the rows being fetched */
};

/* A row as answered. */
struct control_row {
	unsigned section;
	uint64_t number;
	int64_t time;			/* recent rows only */
	uint64_t hash;			/* recent rows only */
	char account[33];
	char key[48];
	char *name;
	char *place;
	char *folder;			/* NULL: none told */
	char *word;
	char *detail;			/* the change's, JSON */
	char *behind;
	int64_t size;
	int64_t old;
	int64_t done;			/* of an upload, the bytes the service has; total: all of them */
	int64_t total;
	uint64_t count;
	uint64_t holding;
	int retry;
	int rename;			/* another name may be given to it */
	int move;			/* its content may be moved into the home */
	int discard;			/* it may be given up */
	int trying;
	int dir;
	int up;
	const char *kind;		/* recent rows only */
};

/* Where a page goes on. */
struct control_after {
	int set;
	unsigned section;
	uint64_t number;
	int64_t time;
	uint64_t hash;
};

/* A FILES request as it goes through the accounts. */
struct control_files {
	int moving;
	int recent;
	struct control_after after;
	struct control_row *rows;
	size_t count;
	size_t room;
	size_t total;
	size_t later;			/* the rows after the position, in all accounts */
	int error;
};

/* A set of objects. */
struct control_set {
	char **items;
	size_t count;
	size_t room;
};

/* A file a DOWNLOAD asks for, as the tree told of it. */
struct control_want {
	uint64_t node;
	uint64_t size;
	char *object;
	char *version;
};

/* The files of a DOWNLOAD. */
struct control_wants {
	struct control_want *items;
	size_t count;
	size_t room;
};

/* The numbers of the files of a folder being freed. */
struct control_nodes {
	uint64_t *items;
	size_t count;
	size_t room;
};

/* A request about one path. */
struct control_path {
	const char *path;
	int error;
	int found;
	struct mj_value *moving;	/* MARKS */
	struct mj_value *failed;	/* MARKS */
	struct control_wants wants;	/* DOWNLOAD */
	uint64_t count;			/* FREE: the files let go */
	uint64_t busy;			/* FREE: the files of a folder kept */
};

/* A request to try again, for one account. */
struct control_again {
	const char *account;
	const char *key;		/* NULL: every row that can */
	int error;
	int found;
};

/* A request of one row (RENAME, DROP, MOVE_LOCAL), for one account. */
struct control_row_request {
	const char *account;
	const char *key;
	const char *name;		/* RENAME's */
	const char *word;		/* RENAME: why the name is not taken */
	char path[PATH_MAX];		/* MOVE_LOCAL: the folder moved to */
	unsigned count;			/* MOVE_LOCAL: the files moved */
	int error;
	int found;
};

/* A download asked for, until it has come or given up. */
struct control_fetch {
	char account[33];
	char *object;
	unsigned tries;
	int queued;			/* another try waits for the sending thread */
	int asked;			/* from the queue: put back there without a network */
};

static int control_files(struct mj_value *json, struct mj_value **answer);
static int control_files_each(void *context, struct cl_run_view *view);
static int control_recent(struct control_files *files, struct cl_run_view *view);
static int control_add_row(struct control_files *files, struct control_row *row);
static int control_after_read(const char *key, struct control_after *after);
static int control_is_after(const struct control_after *after, unsigned section, uint64_t number);
static int control_entry_compare(const void *left, const void *right);
static int control_row_compare(const void *left, const void *right);
static int control_recent_compare(const void *left, const void *right);
static int control_files_answer(struct control_files *files, struct mj_value **answer);
static struct mj_value *control_row_json(const struct control_row *row);
static void control_row_clear(struct control_row *row);
static int control_gather(struct cl_run_view *view, struct control_state *state);
static int control_gather_changes(struct cl_run_view *view, struct control_state *state);
static int control_gather_writes(struct cl_run_view *view, struct control_state *state);
static struct control_write *control_write_new(struct control_state *state);
static int control_fold(struct cl_run_view *view, struct control_state *state);
static size_t control_head_of(struct cl_run_view *view, const struct control_state *state, const size_t *heads, size_t count, const char *object);
static int control_fold_compare(const void *left, const void *right);
static void control_state_free(struct control_state *state);
static int control_change_failed(const struct control_change *change);
static int control_full(unsigned state, const char *word);
static int control_write_failed(const struct control_write *write);
static int control_fill(struct cl_run_view *view, const struct control_state *state, const struct cl_fetch_row *fetches, const struct control_entry *entry, struct control_row *row);
static int control_fill_change(struct cl_run_view *view, const struct control_state *state, const struct control_change *copied, struct control_row *row);
static int control_fill_behind(struct cl_run_view *view, const struct control_state *state, const struct control_change *copied, struct control_row *row);
static int control_fill_write(struct cl_run_view *view, const struct control_write *write, struct control_row *row);
static int control_name_word(const char *word);
static int control_write_open(struct cl_run_view *view, const char *object, int *open);
static int control_request_read(struct mj_value *json, struct control_row_request *request);
static int control_rename(struct mj_value *json, struct mj_value **answer);
static int control_rename_each(void *context, struct cl_run_view *view);
static int control_rename_one(struct cl_run_view *view, const char *key, const char *name);
static int control_row_object(struct cl_run_view *view, const char *key, char *object, size_t room);
static int control_retry_blocked(struct cl_run_view *view, const char *object);
static int control_drop(struct mj_value *json);
static int control_drop_each(void *context, struct cl_run_view *view);
static int control_move(struct mj_value *json, struct mj_value **answer);
static int control_move_each(void *context, struct cl_run_view *view);
static int control_fill_fetch(struct cl_run_view *view, size_t index, struct control_row *row);
static int control_fill_down(struct cl_run_view *view, const struct cl_fetch_row *fetch, struct control_row *row);
static int control_fill_place(struct cl_run_view *view, const char *parent, const char *name, struct control_row *row);
static int control_service(struct cl_account *account, const char *object, int64_t *modified, char **parent, char **name);
static int control_marks(struct mj_value *json, struct mj_value **answer);
static int control_marks_each(void *context, struct cl_run_view *view);
static int control_marks_sets(struct cl_run_view *view, struct control_set *moving, struct control_set *failed);
static int control_mark(struct cl_account *account, struct control_set *set, const char *object);
static int control_set_add(struct control_set *set, const char *object);
static int control_set_has(const struct control_set *set, const char *object);
static int control_string_compare(const void *left, const void *right);
static void control_set_free(struct control_set *set);
static int control_array_add(struct mj_value *array, const char *text);
static int control_under(const char *mount, const char *path);
static int control_trash(struct mj_value *json, struct mj_value **answer);
static int control_trash_each(void *context, struct cl_run_view *view);
static int control_trash_one(struct cl_run_view *view, const char *path);
static int control_removable(struct cl_run_view *view, unsigned kind, const char *object, unsigned depth);
static int control_local(struct cl_run_view *view, unsigned kind, const char *object);
static int control_refused(struct mj_value *array, const char *path, int refusal);
static int control_download(struct mj_value *json, struct mj_value **answer);
static int control_download_each(void *context, struct cl_run_view *view);
static int control_download_begin(struct cl_run_view *view, struct control_wants *wants, int folder);
static int control_want_present(struct cl_run_view *view, const struct control_want *want);
static int control_want_add(struct control_wants *wants, const struct cl_seen *seen);
static void control_wants_free(struct control_wants *wants);
static int control_files_below(struct cl_account *account, const char *object, struct control_wants *wants, unsigned depth);
static int control_fetch_start(struct cl_fetch *fetcher, const char *account, const char *object, int asked);
static int control_begin(void *context, struct cl_fetch *fetch, const char *object);
static int control_no_room_each(void *context, struct cl_run_view *view);
static int control_requeue_each(void *context, struct cl_run_view *view);
static void control_fetched(void *context, int error);
static int control_fetched_each(void *context, struct cl_run_view *view);
static void control_refetch(void *context, struct cl_run_view *view, struct cl_line *line);
static void control_fetch_free(struct control_fetch *fetch);
static int control_free(struct mj_value *json, struct mj_value **answer);
static int control_free_each(void *context, struct cl_run_view *view);
static int control_nodes_below(struct cl_account *account, const char *object, struct control_nodes *nodes, unsigned depth);
static int control_node_add(struct control_nodes *nodes, uint64_t node);
static int control_free_stop(struct cl_run_view *view, const struct control_nodes *nodes);
static int control_free_nodes(struct cl_run_view *view, const struct control_nodes *nodes, struct control_path *request);
static int control_free_batch(struct cl_run_view *view, const struct control_nodes *nodes, size_t first, size_t last, struct control_path *request);
static int control_free_file(struct cl_run_view *view, uint64_t node, unsigned waiting, const char *object);
static int control_again(struct mj_value *json);
static int control_again_each(void *context, struct cl_run_view *view);
static int control_again_all(struct cl_run_view *view);
static int control_again_one(struct cl_run_view *view, unsigned section, uint64_t number);
static int control_again_change(struct cl_run_view *view, uint64_t seq);
static int control_again_fetch(struct cl_run_view *view, uint64_t node);
static int control_again_write(struct cl_run_view *view, uint64_t file);
static void control_settle_job(void *context, struct cl_run_view *view, struct cl_line *line);
static void control_rescue_job(void *context, struct cl_run_view *view, struct cl_line *line);
static const char *control_json_path(struct mj_value *json);

/*
 * Answers one of the control's operations on the main thread.
 */
int
cl_control(
	struct ol_worker *worker,
	unsigned op,
	struct mj_value *json,
	struct mj_value **answer)
{
	struct mj_value *made;
	int error;

	/* Every account is reached through cl_run_each. */
	(void)worker;
	if (answer == NULL)
		return EINVAL;
	*answer = NULL;
	switch (op) {
	case CL_OP_FILES:
		error = control_files(json, answer);
		return error;
	case CL_OP_MARKS:
		error = control_marks(json, answer);
		return error;
	case CL_OP_TRASH:
		error = control_trash(json, answer);
		return error;
	case CL_OP_RENAME:
		error = control_rename(json, answer);
		if (error != 0 || *answer != NULL)
			return error;
		break;
	case CL_OP_DROP:
		error = control_drop(json);
		if (error != 0)
			return error;
		break;
	case CL_OP_AGAIN:
		error = control_again(json);
		if (error != 0)
			return error;
		break;
	default:
		return ENOTSUP;
	}

	/* {"error":0} for what only does. */
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = ol_json_set_integer(made, "error", 0);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: done. */
	return 0;
}

/*
 * Answers DOWNLOAD, FREE and MOVE_LOCAL on the daemon's thread for commands,
 * one at a time in the order they came.  MOVE_LOCAL: {"account","key"} ->
 * {"error":0,"path":the folder moved to,"count":the files moved}.
 */
int
cl_control_command(
	unsigned op,
	struct mj_value *json,
	struct mj_value **answer)
{
	int error;

	if (answer == NULL)
		return EINVAL;
	*answer = NULL;
	if (op == CL_OP_DOWNLOAD)
		error = control_download(json, answer);
	else if (op == CL_OP_FREE)
		error = control_free(json, answer);
	else if (op == CL_OP_MOVE_LOCAL)
		error = control_move(json, answer);
	else
		error = ENOTSUP;
	return error;
}

/*
 * Finds the object a path under an account's mount names, byte for byte, from
 * the top; the mount itself is the top folder.  EINVAL for a path that is not
 * under this mount.  The account is locked.
 */
int
cl_control_resolve(
	struct cl_run_view *view,
	const char *path,
	struct cl_seen *seen,
	char *object,
	size_t room)
{
	const char *rest;
	const char *end;
	char name[NAME_MAX + 1U];
	size_t length;
	int under;
	int error;

	under = control_under(view->path, path);
	if (under == 0)
		return EINVAL;
	memset(seen, 0, sizeof(*seen));
	seen->kind = CL_FOLDER;
	(void)snprintf(object, room, "%s", view->account->root_id);
	rest = path + strlen(view->path);
	for (;;) {
		while (*rest == '/')
			rest++;
		if (*rest == '\0')
			break;
		end = strchr(rest, '/');
		length = end != NULL ? (size_t)(end - rest) : strlen(rest);
		if (length > NAME_MAX)
			return ENAMETOOLONG;
		memcpy(name, rest, length);
		name[length] = '\0';
		error = cl_tree_find(view->account->tree, object, name, seen);
		if (error != 0)
			return error;
		(void)snprintf(object, room, "%s", seen->object);
		rest += length;
	}

	/* Succeeded: the object. */
	return 0;
}

/*
 * Reports 1 when the store holds the whole of a version of an object, of the
 * size given, so that it is read on this computer.
 */
int
cl_control_present(
	struct cl_run_view *view,
	const char *object,
	const char *version,
	uint64_t size)
{
	struct cl_copy copy;
	const char *held;
	int differs;
	int present;
	int error;

	memset(&copy, 0, sizeof(copy));
	error = cl_store_copy(view->store, object, &copy);
	if (error != 0)
		return 0;
	held = copy.version != NULL ? copy.version : "";
	differs = strcmp(held, version);
	present = copy.ranges.whole != 0U && copy.size == size && differs == 0;
	cl_copy_clear(&copy);
	return present;
}

/* FILES: {"section":"failed"|"moving"|"recent","after":key}. */
static int
control_files(
	struct mj_value *json,
	struct mj_value **answer)
{
	struct control_files files;
	const char *section;
	const char *after;
	size_t at;
	int differs;
	int error;

	/* The section and where the page goes on. */
	memset(&files, 0, sizeof(files));
	section = ol_json_text(json, "section");
	if (section == NULL)
		return EINVAL;
	files.moving = strcmp(section, "moving") == 0;
	files.recent = strcmp(section, "recent") == 0;
	differs = strcmp(section, "failed");
	if (files.moving == 0 && files.recent == 0 && differs != 0)
		return EINVAL;
	after = ol_json_text(json, "after");
	if (after != NULL && after[0] != '\0') {
		error = control_after_read(after, &files.after);
		if (error != 0)
			return error;
	}

	/* Each account's rows, merged in one order. */
	(void)cl_run_each(control_files_each, &files);
	error = files.error;
	if (error == 0 && files.count > 1U) {
		if (files.recent != 0)
			qsort(files.rows, files.count, sizeof(files.rows[0]), control_recent_compare);
		else
			qsort(files.rows, files.count, sizeof(files.rows[0]), control_row_compare);
	}
	if (error == 0)
		error = control_files_answer(&files, answer);
	for (at = 0; at < files.count; at++)
		control_row_clear(&files.rows[at]);
	free(files.rows);
	return error;
}

/* One account's rows of the section: at most a page and one more after the position. */
static int
control_files_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_files *files;
	struct control_state state;
	struct control_entry *entries;
	struct control_row row;
	struct cl_fetch_row *fetches;
	struct cl_account *account;
	size_t fetch_count;
	size_t count;
	size_t room;
	size_t at;
	size_t taken;
	size_t i;
	int failed;
	int is_after;
	int error;

	files = context;
	account = view->account;
	if (files->recent != 0) {
		error = control_recent(files, view);
		files->error = error;
		return error;
	}

	/* The files being fetched, before the account is locked: the fetcher has its own lock. */
	fetches = NULL;
	fetch_count = 0U;
	if (files->moving != 0) {
		error = cl_fetch_rows(view->fetch, &fetches, &fetch_count);
		if (error != 0) {
			files->error = error;
			return error;
		}
	}

	/* What the account holds. */
	cl_account_lock(account);
	error = control_gather(view, &state);
	entries = NULL;
	count = 0U;
	if (error == 0) {
		room = state.change_count + state.write_count + CL_ACCOUNT_FETCH_FAIL_MAX + fetch_count;
		entries = calloc(room, sizeof(entries[0]));
		if (entries == NULL)
			error = ENOMEM;
	}

	/* The rows of the section among it. */
	for (i = 0; error == 0 && i < state.change_count; i++) {
		failed = control_change_failed(&state.changes[i]);
		if (state.changes[i].head != 0U || failed == files->moving)
			continue;
		entries[count].section = CONTROL_Q;
		entries[count].number = state.changes[i].seq;
		entries[count].index = i;
		count++;
	}
	for (i = 0; error == 0 && i < state.write_count; i++) {
		failed = control_write_failed(&state.writes[i]);
		if (state.writes[i].head != 0U || failed == files->moving)
			continue;
		entries[count].section = CONTROL_W;
		entries[count].number = state.writes[i].file;
		entries[count].index = i;
		count++;
	}
	for (i = 0; error == 0 && files->moving == 0 && i < account->fetch_fail_count; i++) {
		if (account->fetch_fails[i].count < CL_ACCOUNT_FETCH_FAIL_THRESHOLD)
			continue;
		entries[count].section = CONTROL_F;
		entries[count].number = account->fetch_fails[i].node;
		entries[count].index = i;
		count++;
	}
	for (i = 0; error == 0 && i < fetch_count; i++) {
		entries[count].section = CONTROL_D;
		entries[count].number = fetches[i].number;
		entries[count].index = i;
		count++;
	}
	if (error == 0 && count > 1U)
		qsort(entries, count, sizeof(entries[0]), control_entry_compare);

	/* Those after the position, a page and one of them copied. */
	if (error == 0)
		files->total += count;
	taken = 0U;
	for (at = 0; error == 0 && at < count; at++) {
		is_after = control_is_after(&files->after, entries[at].section, entries[at].number);
		if (is_after == 0)
			continue;
		files->later++;
		if (taken > CONTROL_PAGE)
			continue;
		memset(&row, 0, sizeof(row));
		error = control_fill(view, &state, fetches, &entries[at], &row);
		if (error == 0)
			error = control_add_row(files, &row);
		control_row_clear(&row);
		if (error == ENOENT)
			error = 0;
		else
			taken++;
	}
	cl_account_unlock(account);
	free(entries);
	free(fetches);
	control_state_free(&state);
	files->error = error;
	return error;
}

/* The recent transfers of one account. */
static int
control_recent(
	struct control_files *files,
	struct cl_run_view *view)
{
	const struct cl_account_recent *recent;
	struct cl_account *account;
	struct control_row row;
	struct cl_seen seen;
	const unsigned char *byte;
	uint64_t hash;
	size_t i;
	int later;
	int differs;
	int error;

	account = view->account;
	cl_account_lock(account);
	error = 0;
	for (i = 0; error == 0 && i < account->recent_count; i++) {
		recent = &account->recent[i];

		/* A key for the position: the time, and which of that second's it is. */
		hash = 1469598103934665603ULL;
		for (byte = (const unsigned char *)recent->object; *byte != 0U; byte++)
			hash = (hash ^ *byte) * 1099511628211ULL;
		for (byte = (const unsigned char *)recent->kind; *byte != 0U; byte++)
			hash = (hash ^ *byte) * 1099511628211ULL;
		files->total++;
		later = 1;
		if (files->after.set != 0) {
			later = recent->time < files->after.time;
			if (recent->time == files->after.time)
				later = hash > files->after.hash;
		}
		if (later == 0)
			continue;
		files->later++;

		memset(&row, 0, sizeof(row));
		row.time = recent->time;
		row.hash = hash;
		row.kind = "up";
		differs = strcmp(recent->kind, "down");
		if (differs == 0)
			row.kind = "down";
		differs = strcmp(recent->kind, "removed");
		if (differs == 0)
			row.kind = "removed";
		differs = strcmp(recent->kind, "restored");
		if (differs == 0)
			row.kind = "restored";
		row.up = strcmp(row.kind, "down") != 0;
		(void)snprintf(row.account, sizeof(row.account), "%s", view->id);
		(void)snprintf(row.key, sizeof(row.key), "r:%lld:%llx", (long long)recent->time, (unsigned long long)hash);

		/* Where it is now, when it is still to be seen. */
		memset(&seen, 0, sizeof(seen));
		error = cl_tree_get(account->tree, recent->object, &seen);
		if (error == 0) {
			row.dir = seen.kind == CL_FOLDER;
			row.size = (int64_t)seen.size;
			error = control_fill_place(view, seen.parent, seen.name, &row);
		} else if (error == ENOENT) {
			error = control_fill_place(view, NULL, recent->name, &row);
		}
		if (error == 0)
			error = control_add_row(files, &row);
		control_row_clear(&row);
	}
	cl_account_unlock(account);
	return error;
}

/* Keeps a row for the answer; the row's texts are then the list's. */
static int
control_add_row(
	struct control_files *files,
	struct control_row *row)
{
	struct control_row *grown;
	size_t room;

	if (files->count == files->room) {
		room = files->room == 0U ? 64U : files->room * 2U;
		grown = realloc(files->rows, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		files->rows = grown;
		files->room = room;
	}
	files->rows[files->count] = *row;
	files->count++;
	memset(row, 0, sizeof(*row));

	/* Succeeded: kept. */
	return 0;
}

/* Reads "q:N", "w:N", "f:N", "d:N" or "r:time:hash". */
static int
control_after_read(
	const char *key,
	struct control_after *after)
{
	unsigned long long number;
	unsigned long long hash;
	long long when;
	int matched;

	after->set = 1;
	if (key[0] == 'r') {
		matched = sscanf(key, "r:%lld:%llx", &when, &hash);
		if (matched != 2)
			return EINVAL;
		after->time = when;
		after->hash = hash;
		return 0;
	}
	if (key[0] == 'q')
		after->section = CONTROL_Q;
	else if (key[0] == 'w')
		after->section = CONTROL_W;
	else if (key[0] == 'f')
		after->section = CONTROL_F;
	else if (key[0] == 'd')
		after->section = CONTROL_D;
	else
		return EINVAL;
	matched = sscanf(key + 1, ":%llu", &number);
	if (matched != 1)
		return EINVAL;
	after->number = number;

	/* Succeeded: the position. */
	return 0;
}

/* 1 when a row comes after the position: changes newest first, the others by number. */
static int
control_is_after(
	const struct control_after *after,
	unsigned section,
	uint64_t number)
{
	if (after->set == 0)
		return 1;
	if (section != after->section)
		return section > after->section;
	if (section == CONTROL_Q)
		return number < after->number;
	return number > after->number;
}

/* The order of the rows of one account. */
static int
control_entry_compare(
	const void *left,
	const void *right)
{
	const struct control_entry *a;
	const struct control_entry *b;

	a = left;
	b = right;
	if (a->section != b->section)
		return a->section < b->section ? -1 : 1;
	if (a->number == b->number)
		return 0;
	if (a->section == CONTROL_Q)
		return a->number > b->number ? -1 : 1;
	return a->number < b->number ? -1 : 1;
}

/* The order of the rows of all accounts. */
static int
control_row_compare(
	const void *left,
	const void *right)
{
	const struct control_row *a;
	const struct control_row *b;

	a = left;
	b = right;
	if (a->section != b->section)
		return a->section < b->section ? -1 : 1;
	if (a->number != b->number) {
		if (a->section == CONTROL_Q)
			return a->number > b->number ? -1 : 1;
		return a->number < b->number ? -1 : 1;
	}
	return strcmp(a->account, b->account);
}

/* The order of the recent rows: newest first, then by their keys. */
static int
control_recent_compare(
	const void *left,
	const void *right)
{
	const struct control_row *a;
	const struct control_row *b;

	a = left;
	b = right;
	if (a->time != b->time)
		return a->time > b->time ? -1 : 1;
	if (a->hash != b->hash)
		return a->hash < b->hash ? -1 : 1;
	return strcmp(a->account, b->account);
}

/*
 * {"error":0,"files":[...],"total":n,"more":0|1}: a page no larger than an
 * answer, never splitting the rows of one key between two pages.
 */
static int
control_files_answer(
	struct control_files *files,
	struct mj_value **answer)
{
	struct mj_value *entries[CONTROL_PAGE];
	struct mj_value *made;
	struct mj_value *array;
	char *text;
	size_t length;
	size_t bytes;
	size_t take;
	size_t built;
	size_t at;
	int differs;
	int error;

	/* The rows as JSON, as many as a page and an answer hold. */
	error = 0;
	bytes = 0U;
	built = 0U;
	while (error == 0 && built < files->count && built < CONTROL_PAGE) {
		entries[built] = control_row_json(&files->rows[built]);
		if (entries[built] == NULL) {
			error = ENOMEM;
			break;
		}
		text = NULL;
		length = 0U;
		error = ol_json_write(entries[built], &text, &length);
		free(text);
		if (error != 0 || (built > 0U && bytes + length > CONTROL_ANSWER_MAX)) {
			mj_free(entries[built]);
			break;
		}
		bytes += length + 1U;
		built++;
	}

	/* The page ends before a key that goes on past it. */
	take = built;
	while (take > 1U && take < files->count) {
		differs = strcmp(files->rows[take].key, files->rows[take - 1U].key);
		if (differs != 0)
			break;
		take--;
	}

	made = NULL;
	array = NULL;
	if (error == 0) {
		made = mj_new(MJ_OBJECT);
		array = mj_new(MJ_ARRAY);
		if (made == NULL || array == NULL || mj_attach(made, "files", array) != 0) {
			mj_free(array);
			error = ENOMEM;
		}
	}
	for (at = 0; at < built; at++) {
		if (error == 0 && at < take)
			mj_append(array, entries[at]);
		else
			mj_free(entries[at]);
	}
	if (error == 0)
		error = ol_json_set_integer(made, "error", 0);
	if (error == 0)
		error = ol_json_set_integer(made, "total", (int64_t)files->total);
	if (error == 0)
		error = ol_json_set_integer(made, "more", files->later > take ? 1 : 0);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: the page. */
	return 0;
}

/* One row as JSON; NULL without memory. */
static struct mj_value *
control_row_json(
	const struct control_row *row)
{
	static const char *const names[] = { "account", "key", "name", "place", "word", "behind", "folder", "kind" };
	static const char *const numbers[] = { "size", "old", "count", "holding", "trying", "dir", "up", "done", "total" };
	const char *texts[8];
	int64_t values[9];
	struct mj_value *entry;
	struct mj_value *can;
	struct mj_value *detail;
	size_t at;
	int error;

	entry = mj_new(MJ_OBJECT);
	can = mj_new(MJ_ARRAY);
	if (entry == NULL || can == NULL || mj_attach(entry, "can", can) != 0) {
		mj_free(entry);
		mj_free(can);
		return NULL;
	}

	/* The texts that are there; a name that is not UTF-8 goes empty. */
	texts[0] = row->account;
	texts[1] = row->key;
	texts[2] = row->name != NULL ? row->name : "";
	texts[3] = row->place != NULL ? row->place : "";
	texts[4] = row->word;
	texts[5] = row->behind;
	texts[6] = row->folder;
	texts[7] = row->kind;
	for (at = 0; at < 8U; at++) {
		if (texts[at] == NULL)
			continue;
		error = ol_json_set_text(entry, names[at], texts[at]);
		if (error == EINVAL)
			error = ol_json_set_text(entry, names[at], "");
		if (error != 0) {
			mj_free(entry);
			return NULL;
		}
	}

	/* The numbers. */
	values[0] = row->size;
	values[1] = row->old;
	values[2] = (int64_t)row->count;
	values[3] = (int64_t)row->holding;
	values[4] = row->trying;
	values[5] = row->dir;
	values[6] = row->up;
	values[7] = row->done;
	values[8] = row->total;
	for (at = 0; at < 9U; at++) {
		error = ol_json_set_integer(entry, numbers[at], values[at]);
		if (error != 0) {
			mj_free(entry);
			return NULL;
		}
	}
	error = 0;
	if (row->kind != NULL)
		error = ol_json_set_integer(entry, "time", row->time);

	/* What may be done, and the detail as the change keeps it. */
	if (error == 0 && row->retry != 0)
		error = control_array_add(can, "retry");
	if (error == 0 && row->rename != 0)
		error = control_array_add(can, "rename");
	if (error == 0 && row->move != 0)
		error = control_array_add(can, "move");
	if (error == 0 && row->discard != 0)
		error = control_array_add(can, "discard");
	if (error == 0 && row->detail != NULL) {
		detail = NULL;
		(void)ol_json_parse(row->detail, strlen(row->detail), &detail);
		if (detail != NULL && mj_attach(entry, "detail", detail) != 0) {
			mj_free(detail);
			error = ENOMEM;
		}
	}
	if (error != 0) {
		mj_free(entry);
		return NULL;
	}
	return entry;
}

/* Frees a row's texts. */
static void
control_row_clear(
	struct control_row *row)
{
	free(row->name);
	free(row->place);
	free(row->folder);
	free(row->word);
	free(row->detail);
	free(row->behind);
	memset(row, 0, sizeof(*row));
}

/*
 * Copies what an account holds: its changes, its writes not finished and its
 * bytes without a record, with what is inside a folder not made folded under
 * it.  The account is locked.
 */
static int
control_gather(
	struct cl_run_view *view,
	struct control_state *state)
{
	int error;

	memset(state, 0, sizeof(*state));
	error = cl_account_sync_locked(view->account);
	if (error == 0)
		error = control_gather_changes(view, state);
	if (error == 0)
		error = control_gather_writes(view, state);
	if (error == 0)
		error = control_fold(view, state);
	return error;
}

/* The queue's changes, oldest first, with what each waits for. */
static int
control_gather_changes(
	struct cl_run_view *view,
	struct control_state *state)
{
	struct ol_change change;
	struct cl_edit edit;
	struct control_change *grown;
	struct control_change *made;
	char object[CL_ID_MAX + 1U];
	char *text;
	size_t length;
	size_t room;
	uint64_t after;
	int error;

	after = 0U;
	for (;;) {
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(view->queue, NULL, after, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		after = change.seq;

		/* Room for one more. */
		if (state->change_count == state->change_room) {
			room = state->change_room == 0U ? 64U : state->change_room * 2U;
			grown = realloc(state->changes, room * sizeof(*grown));
			if (grown == NULL) {
				ol_change_clear(&change);
				return ENOMEM;
			}
			state->changes = grown;
			state->change_room = room;
		}
		made = &state->changes[state->change_count];
		memset(made, 0, sizeof(*made));
		made->seq = change.seq;
		made->state = change.state;
		made->full = control_full(change.state, change.error);
		made->added = change.added;
		made->waits = cl_order_waits(view->account->order, change.seq);
		if (made->waits == UINT64_MAX)
			made->waits = 0U;

		/* The queue names a thing of the service by its item's key: the tree's and the store's id is kept. */
		error = cl_account_decode_item_key(change.object != NULL ? change.object : "", object, sizeof(object));
		if (error == 0) {
			made->object = strdup(object);
			if (made->object == NULL)
				error = ENOMEM;
		}
		if (error != 0) {
			ol_change_clear(&change);
			return error;
		}
		state->change_count++;

		/* What it does: a folder made is told apart. */
		memset(&edit, 0, sizeof(edit));
		text = NULL;
		length = 0U;
		if (change.patch != NULL) {
			error = ol_json_write(change.patch, &text, &length);
			if (error == 0)
				error = cl_edit_read(text, length, &edit);
			free(text);
			if (error == ENOMEM) {
				ol_change_clear(&change);
				return ENOMEM;
			}
			if (error == 0) {
				made->op = edit.op;
				made->folder = edit.folder;
				cl_edit_clear(&edit);
			}
		}
		ol_change_clear(&change);
	}

	/* Succeeded: every change. */
	return 0;
}

/* The writes in the table, and the bytes left without a record. */
static int
control_gather_writes(
	struct cl_run_view *view,
	struct control_state *state)
{
	struct control_write *made;
	struct cl_write write;
	char key[OL_DB_KEY_MAX + 1U];
	char cursor[OL_DB_KEY_MAX + 1U];
	unsigned long long number;
	uint64_t file;
	uint64_t size;
	size_t at;
	int has_cursor;
	int matched;
	int error;

	has_cursor = 0;
	for (;;) {
		error = ol_db_next(view->account->db, "k/w/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		has_cursor = 1;
		matched = sscanf(key, "k/w/%llu", &number);
		if (matched != 1 || number == 0ULL)
			continue;
		memset(&write, 0, sizeof(write));
		error = cl_store_write(view->store, number, &write);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;
		made = control_write_new(state);
		if (made == NULL) {
			cl_write_clear(&write);
			return ENOMEM;
		}
		made->file = number;
		made->since = write.since;
		made->object = strdup(write.object);
		cl_write_clear(&write);
		if (made->object == NULL)
			return ENOMEM;
		cl_mount_write_state(view->mount, number, &made->open, &made->error);
	}

	/* The bytes without a record. */
	at = 0U;
	for (;;) {
		error = cl_store_strays(view->store, &at, &file, &size);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		made = control_write_new(state);
		if (made == NULL)
			return ENOMEM;
		made->file = file;
	}

	/* Succeeded: every write. */
	return 0;
}

/* A new, empty write of the state; NULL without memory. */
static struct control_write *
control_write_new(
	struct control_state *state)
{
	struct control_write *grown;
	struct control_write *made;
	size_t room;

	if (state->write_count == state->write_room) {
		room = state->write_room == 0U ? 16U : state->write_room * 2U;
		grown = realloc(state->writes, room * sizeof(*grown));
		if (grown == NULL)
			return NULL;
		state->writes = grown;
		state->write_room = room;
	}
	made = &state->writes[state->write_count];
	memset(made, 0, sizeof(*made));
	state->write_count++;
	return made;
}

/* One thing counted inside a folder: which folder, and which object. */
struct control_inside {
	size_t head;
	const char *object;
};

/* Folds what is inside a folder the service would not make under its row, and counts the things. */
static int
control_fold(
	struct cl_run_view *view,
	struct control_state *state)
{
	const struct control_change *change;
	struct control_inside *inside;
	size_t *heads;
	size_t head_count;
	size_t count;
	size_t at;
	int differs;

	/* The folders that could not be made. */
	heads = calloc(state->change_count + 1U, sizeof(heads[0]));
	inside = calloc(state->change_count + state->write_count + 1U, sizeof(inside[0]));
	if (heads == NULL || inside == NULL) {
		free(heads);
		free(inside);
		return ENOMEM;
	}
	head_count = 0U;
	for (at = 0; at < state->change_count; at++) {
		change = &state->changes[at];
		if (change->op == CL_MAKE && change->folder != 0 && change->state == OL_CHANGE_BLOCKED && change->object[0] != '\0') {
			heads[head_count] = at;
			head_count++;
		}
	}

	/* What is inside one of them. */
	count = 0U;
	for (at = 0; at < state->change_count; at++) {
		state->changes[at].head = control_head_of(view, state, heads, head_count, state->changes[at].object);
		if (state->changes[at].head == 0U)
			continue;
		inside[count].head = state->changes[at].head;
		inside[count].object = state->changes[at].object;
		count++;
	}
	for (at = 0; at < state->write_count; at++) {
		if (state->writes[at].object == NULL)
			continue;
		state->writes[at].head = control_head_of(view, state, heads, head_count, state->writes[at].object);
		if (state->writes[at].head == 0U)
			continue;
		inside[count].head = state->writes[at].head;
		inside[count].object = state->writes[at].object;
		count++;
	}

	/* Each object counted once, however many changes it has. */
	if (count > 1U)
		qsort(inside, count, sizeof(inside[0]), control_fold_compare);
	for (at = 0; at < count; at++) {
		differs = 1;
		if (at > 0U && inside[at].head == inside[at - 1U].head)
			differs = strcmp(inside[at].object, inside[at - 1U].object);
		if (differs != 0)
			state->changes[inside[at].head - 1U].fold++;
	}
	free(heads);
	free(inside);

	/* Succeeded: folded. */
	return 0;
}

/*
 * 1 + the index of the outermost of the folders not made that an object is
 * inside, or 0.
 */
static size_t
control_head_of(
	struct cl_run_view *view,
	const struct control_state *state,
	const size_t *heads,
	size_t count,
	const char *object)
{
	const struct control_change *change;
	size_t found;
	size_t at;
	int differs;
	int below;

	found = 0U;
	for (at = 0; at < count; at++) {
		change = &state->changes[heads[at]];
		differs = strcmp(change->object, object);
		if (differs == 0 || object[0] == '\0')
			continue;
		below = cl_tree_below(view->account->tree, object, change->object);
		if (below != 1)
			continue;

		/* An outer one takes an inner one's place. */
		if (found != 0U) {
			below = cl_tree_below(view->account->tree, state->changes[found - 1U].object, change->object);
			if (below != 1)
				continue;
		}
		found = heads[at] + 1U;
	}
	return found;
}

/* The order that brings one folder's objects together. */
static int
control_fold_compare(
	const void *left,
	const void *right)
{
	const struct control_inside *a;
	const struct control_inside *b;

	a = left;
	b = right;
	if (a->head != b->head)
		return a->head < b->head ? -1 : 1;
	return strcmp(a->object, b->object);
}

/* Frees what was gathered. */
static void
control_state_free(
	struct control_state *state)
{
	size_t at;

	for (at = 0; at < state->change_count; at++)
		free(state->changes[at].object);
	for (at = 0; at < state->write_count; at++)
		free(state->writes[at].object);
	free(state->changes);
	free(state->writes);
	memset(state, 0, sizeof(*state));
}

/* 1 for a change that waits for the user, for the object to change or for room at the service. */
static int
control_change_failed(
	const struct control_change *change)
{
	return change->state == OL_CHANGE_BLOCKED || change->full != 0;
}

/*
 * 1 for a change kept waiting because the service is full: it is not blocked,
 * but it goes nowhere until there is room.
 */
static int
control_full(
	unsigned state,
	const char *word)
{
	int differs;

	if (state != OL_CHANGE_WAITING)
		return 0;
	differs = strcmp(word, "full");
	return differs == 0;
}

/* 1 for a write whose finishing failed, one held open too long, or bytes without a record. */
static int
control_write_failed(
	const struct control_write *write)
{
	int64_t now;

	if (write->object == NULL)
		return 1;
	if (write->open != 0) {
		now = (int64_t)time(NULL);
		return now - write->since > CONTROL_OPEN_SECONDS;
	}
	return write->error != 0;
}

/* The words of one row; ENOENT when it went meanwhile.  The account is locked. */
static int
control_fill(
	struct cl_run_view *view,
	const struct control_state *state,
	const struct cl_fetch_row *fetches,
	const struct control_entry *entry,
	struct control_row *row)
{
	int error;

	row->section = entry->section;
	row->number = entry->number;
	(void)snprintf(row->account, sizeof(row->account), "%s", view->id);
	if (entry->section == CONTROL_Q) {
		(void)snprintf(row->key, sizeof(row->key), "q:%llu", (unsigned long long)entry->number);
		error = control_fill_change(view, state, &state->changes[entry->index], row);
		return error;
	}
	if (entry->section == CONTROL_W) {
		(void)snprintf(row->key, sizeof(row->key), "w:%llu", (unsigned long long)entry->number);
		error = control_fill_write(view, &state->writes[entry->index], row);
		return error;
	}
	if (entry->section == CONTROL_D) {
		(void)snprintf(row->key, sizeof(row->key), "d:%llu", (unsigned long long)entry->number);
		error = control_fill_down(view, &fetches[entry->index], row);
		return error;
	}
	(void)snprintf(row->key, sizeof(row->key), "f:%llu", (unsigned long long)entry->number);
	error = control_fill_fetch(view, entry->index, row);
	return error;
}

/* A change's row. */
static int
control_fill_change(
	struct cl_run_view *view,
	const struct control_state *state,
	const struct control_change *copied,
	struct control_row *row)
{
	const struct ol_word *word;
	struct ol_change change;
	struct cl_edit edit;
	struct cl_seen seen;
	const char *parent;
	const char *name;
	char *service_parent;
	char *service_name;
	char *text;
	size_t length;
	size_t at;
	int lost;
	int full;
	int open;
	int seen_there;
	int error;

	/* The change as it is. */
	memset(&change, 0, sizeof(change));
	error = ol_queue_next(view->queue, NULL, copied->seq - 1U, &change);
	if (error != 0)
		return error;
	if (change.seq != copied->seq) {
		ol_change_clear(&change);
		return ENOENT;
	}
	row->up = 1;
	row->count = copied->fold;
	row->size = (int64_t)change.payload_size;
	row->total = row->size;
	row->done = (int64_t)cl_engine_confirmed(view->account, copied->seq);
	if (row->done > row->total)
		row->done = row->total;
	for (at = 0; at < state->change_count; at++) {
		if (state->changes[at].waits == copied->seq && state->changes[at].head == 0U)
			row->holding++;
	}

	/* A record lost: no name, and nothing to do. */
	lost = change.object == NULL || change.object[0] == '\0';
	if (lost != 0) {
		row->word = strdup(change.error[0] != '\0' ? change.error : "damaged");
		row->name = strdup("");
		row->place = strdup("");
		row->move = change.payload != NULL && change.payload[0] != '\0';
		row->discard = 1;
		ol_change_clear(&change);
		if (row->word == NULL || row->name == NULL || row->place == NULL)
			return ENOMEM;
		return 0;
	}

	/* Its content may be moved, and all of it given up unless it is being written. */
	row->move = copied->op == CL_MAKE || copied->op == CL_CONTENT;
	error = control_write_open(view, copied->object, &open);
	if (error != 0) {
		ol_change_clear(&change);
		return error;
	}
	row->discard = open == 0;

	/* Why it waits, when it does. */
	full = control_full(change.state, change.error);
	if (change.state == OL_CHANGE_BLOCKED || full != 0) {
		row->word = strdup(change.error[0] != '\0' ? change.error : "refused");
		if (change.detail != NULL && change.detail[0] != '\0')
			row->detail = strdup(change.detail);
		word = ol_word_find(change.error);
		row->trying = full != 0 || (word->flags & OL_WORD_AUTO) != 0U;
		row->retry = 1;
		row->rename = control_name_word(change.error);
	}

	/* The name shown, else what the change says, else the service's. */
	memset(&edit, 0, sizeof(edit));
	text = NULL;
	length = 0U;
	if (change.patch != NULL) {
		error = ol_json_write(change.patch, &text, &length);
		if (error == 0)
			error = cl_edit_read(text, length, &edit);
		free(text);

		/* A damaged record is still listed; a lack of memory is not. */
		if (error == ENOMEM) {
			ol_change_clear(&change);
			return ENOMEM;
		}
	}
	service_parent = NULL;
	service_name = NULL;
	error = control_service(view->account, copied->object, &row->old, &service_parent, &service_name);
	memset(&seen, 0, sizeof(seen));
	if (error == 0)
		error = cl_tree_get(view->account->tree, copied->object, &seen);
	if (error != 0 && error != ENOENT) {
		free(service_parent);
		free(service_name);
		cl_edit_clear(&edit);
		ol_change_clear(&change);
		return error;
	}
	seen_there = error == 0;
	if (seen_there != 0) {
		parent = seen.parent;
		name = seen.name;
		row->size = (int64_t)seen.size;
		row->dir = seen.kind == CL_FOLDER;
	} else {
		parent = edit.parent != NULL ? edit.parent : service_parent;
		name = edit.name != NULL ? edit.name : service_name;
		row->dir = edit.folder;
	}
	error = control_fill_place(view, parent, name, row);
	free(service_parent);
	free(service_name);
	cl_edit_clear(&edit);
	ol_change_clear(&change);
	if (error == 0 && row->retry == 0)
		error = control_fill_behind(view, state, copied, row);
	return error;
}

/* Waiting long behind another: the first of the chain is named. */
static int
control_fill_behind(
	struct cl_run_view *view,
	const struct control_state *state,
	const struct control_change *copied,
	struct control_row *row)
{
	const struct control_change *first;
	const struct control_change *next;
	struct cl_seen seen;
	int64_t now;
	size_t at;
	unsigned steps;
	int error;

	now = (int64_t)time(NULL);
	if (copied->waits == 0U || now - copied->added <= CONTROL_BEHIND_SECONDS)
		return 0;

	/* Back along what each waits for. */
	first = copied;
	for (steps = 0U; steps < CONTROL_DEPTH_MAX && first->waits != 0U; steps++) {
		next = NULL;
		for (at = 0; at < state->change_count; at++) {
			if (state->changes[at].seq == first->waits)
				next = &state->changes[at];
		}
		if (next == NULL)
			break;
		first = next;
	}
	if (first == copied)
		return 0;
	memset(&seen, 0, sizeof(seen));
	error = cl_tree_get(view->account->tree, first->object, &seen);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	row->behind = strdup(seen.name);
	if (row->behind == NULL)
		return ENOMEM;

	/* Succeeded: named. */
	return 0;
}

/* A write's row, or bytes without a record. */
static int
control_fill_write(
	struct cl_run_view *view,
	const struct control_write *write,
	struct control_row *row)
{
	struct cl_write record;
	struct cl_seen seen;
	const char *word;
	char *service_parent;
	char *service_name;
	int64_t now;
	int failed;
	int error;

	row->up = 1;

	/* Bytes without a record: they cannot be finished, only rescued. */
	if (write->object == NULL) {
		row->word = strdup("source");
		row->name = strdup("");
		row->place = strdup("");
		row->retry = 1;
		row->move = 1;
		row->discard = 1;
		if (row->word == NULL || row->name == NULL || row->place == NULL)
			return ENOMEM;
		return 0;
	}

	/* A write no program writes any more may be moved or given up. */
	row->move = write->open == 0;
	row->discard = write->open == 0;

	/* Why it is not finished, when it is not. */
	failed = control_write_failed(write);
	now = (int64_t)time(NULL);
	word = NULL;
	if (write->open != 0 && now - write->since > CONTROL_OPEN_SECONDS) {
		word = "busy";
	} else if (failed != 0) {
		word = "source";
		if (write->error == ENOSPC || write->error == EDQUOT)
			word = "disk";
		row->retry = 1;
	}
	if (word != NULL) {
		row->word = strdup(word);
		if (row->word == NULL)
			return ENOMEM;
	}

	/* Where it is, or was to be. */
	memset(&record, 0, sizeof(record));
	error = cl_store_write(view->store, write->file, &record);
	if (error != 0)
		return error;
	service_parent = NULL;
	service_name = NULL;
	error = control_service(view->account, write->object, &row->old, &service_parent, &service_name);
	memset(&seen, 0, sizeof(seen));
	if (error == 0)
		error = cl_tree_get(view->account->tree, write->object, &seen);
	if (error == 0) {
		row->size = (int64_t)seen.size;
		error = control_fill_place(view, seen.parent, seen.name, row);
	} else if (error == ENOENT) {
		error = control_fill_place(view, record.parent, record.name, row);
	}
	cl_write_clear(&record);
	free(service_parent);
	free(service_name);
	return error;
}

/* 1 for a word a new name may answer. */
static int
control_name_word(
	const char *word)
{
	int differs;

	differs = strcmp(word, "name");
	if (differs == 0)
		return 1;
	differs = strcmp(word, "long");
	if (differs == 0)
		return 1;
	differs = strcmp(word, "conflict");
	return differs == 0;
}

/* Whether a program writes an object now.  The account is locked. */
static int
control_write_open(
	struct cl_run_view *view,
	const char *object,
	int *open)
{
	struct cl_write write;
	int failure;
	int error;

	*open = 0;
	memset(&write, 0, sizeof(write));
	error = cl_store_write_of(view->store, object, &write);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	cl_mount_write_state(view->mount, write.file, open, &failure);
	cl_write_clear(&write);

	/* Succeeded: known. */
	return 0;
}

/* A file that could not be downloaded. */
static int
control_fill_fetch(
	struct cl_run_view *view,
	size_t index,
	struct control_row *row)
{
	const struct cl_account_fetch_fail *fail;
	struct cl_seen seen;
	char *service_parent;
	char *service_name;
	int error;

	fail = &view->account->fetch_fails[index];
	memset(&seen, 0, sizeof(seen));
	error = cl_tree_node(view->account->tree, fail->node, &seen);
	if (error != 0)
		return error;
	row->word = strdup(fail->word);
	if (row->word == NULL)
		return ENOMEM;
	row->retry = 1;
	row->size = (int64_t)seen.size;
	service_parent = NULL;
	service_name = NULL;
	error = control_service(view->account, seen.object, &row->old, &service_parent, &service_name);
	free(service_parent);
	free(service_name);
	if (error == 0)
		error = control_fill_place(view, seen.parent, seen.name, row);
	return error;
}

/* A file on its way down: nothing may be done with it.  ENOENT when the tree lost it. */
static int
control_fill_down(
	struct cl_run_view *view,
	const struct cl_fetch_row *fetch,
	struct control_row *row)
{
	struct cl_seen seen;
	int error;

	/* Where the file is now. */
	memset(&seen, 0, sizeof(seen));
	error = cl_tree_node(view->account->tree, fetch->node, &seen);
	if (error != 0)
		return error;
	row->size = (int64_t)fetch->size;
	row->total = (int64_t)fetch->size;
	row->done = (int64_t)fetch->done;
	error = control_fill_place(view, seen.parent, seen.name, row);
	return error;
}

/*
 * The name, the folder from the top ("" for the top) and the folder's path on
 * the disk, when the folder is shown.
 */
static int
control_fill_place(
	struct cl_run_view *view,
	const char *parent,
	const char *name,
	struct control_row *row)
{
	char path[PATH_MAX];
	char folder[PATH_MAX];
	const char *place;
	int written;
	int differs;
	int error;

	row->name = strdup(name != NULL ? name : "");
	if (row->name == NULL)
		return ENOMEM;
	error = ENOENT;
	if (parent != NULL && parent[0] != '\0')
		error = cl_tree_path(view->account->tree, parent, path, sizeof(path));
	if (error != 0 && error != ENOENT && error != ERANGE)
		return error;
	if (error != 0) {
		row->place = strdup("");
		if (row->place == NULL)
			return ENOMEM;
		return 0;
	}
	differs = strcmp(path, "/");
	if (differs == 0)
		path[0] = '\0';
	place = path;
	if (place[0] == '/')
		place++;
	row->place = strdup(place);
	if (row->place == NULL)
		return ENOMEM;
	written = snprintf(folder, sizeof(folder), "%s%s%s", view->path, place[0] != '\0' ? "/" : "", place);
	if (written > 0 && (size_t)written < sizeof(folder)) {
		row->folder = strdup(folder);
		if (row->folder == NULL)
			return ENOMEM;
	}

	/* Succeeded: the place. */
	return 0;
}

/*
 * The service's version of an object: its time (0: none), and where the
 * service has it, both malloc'd or NULL.  An object the service has not is
 * no failure.
 */
static int
control_service(
	struct cl_account *account,
	const char *object,
	int64_t *modified,
	char **parent,
	char **name)
{
	struct cl_item item;
	char key[OL_DB_KEY_MAX + 1U];
	void *raw;
	size_t length;
	int gone;
	int error;

	*modified = 0;
	*parent = NULL;
	*name = NULL;
	error = ol_key(key, sizeof(key), "drive", object);
	if (error != 0)
		return 0;
	raw = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(account->db, key, &raw, &length, &gone);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	memset(&item, 0, sizeof(item));
	if (gone == 0) {
		error = cl_item_read(raw, length, &item);
		if (error == ENOMEM) {
			free(raw);
			return ENOMEM;
		}
		if (error == 0) {
			if (item.modified > 0)
				*modified = item.modified;
			if (item.parent != NULL)
				*parent = strdup(item.parent);
			if (item.name != NULL)
				*name = strdup(item.name);
			if ((item.parent != NULL && *parent == NULL) || (item.name != NULL && *name == NULL)) {
				cl_item_clear(&item);
				free(raw);
				return ENOMEM;
			}
			cl_item_clear(&item);
		}
	}
	free(raw);

	/* Succeeded: what the service has. */
	return 0;
}

/* MARKS: {"path":folder} -> {"moving":[names],"failed":[names]}. */
static int
control_marks(
	struct mj_value *json,
	struct mj_value **answer)
{
	struct control_path request;
	struct mj_value *made;
	int error;

	memset(&request, 0, sizeof(request));
	request.path = control_json_path(json);
	if (request.path == NULL)
		return EINVAL;
	made = mj_new(MJ_OBJECT);
	request.moving = mj_new(MJ_ARRAY);
	request.failed = mj_new(MJ_ARRAY);
	if (made == NULL || request.moving == NULL || request.failed == NULL ||
	    mj_attach(made, "moving", request.moving) != 0) {
		mj_free(made);
		mj_free(request.moving);
		mj_free(request.failed);
		return ENOMEM;
	}
	error = mj_attach(made, "failed", request.failed);
	if (error != 0) {
		mj_free(made);
		mj_free(request.failed);
		return ENOMEM;
	}
	(void)cl_run_each(control_marks_each, &request);
	error = request.error;
	if (request.found == 0)
		error = ENOENT;
	if (error == 0)
		error = ol_json_set_integer(made, "error", 0);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: the folder's marks. */
	return 0;
}

/* The marks of the folder, when it is this account's. */
static int
control_marks_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_path *request;
	struct control_set moving;
	struct control_set failed;
	struct cl_seen folder;
	struct cl_seen child;
	char object[1025];
	size_t moving_count;
	size_t failed_count;
	size_t at;
	int under;
	int found;
	int has_failed;
	int has_moving;
	int error;

	request = context;
	under = control_under(view->path, request->path);
	if (under == 0)
		return 0;
	request->found = 1;
	memset(&moving, 0, sizeof(moving));
	memset(&failed, 0, sizeof(failed));
	cl_account_lock(view->account);
	error = cl_control_resolve(view, request->path, &folder, object, sizeof(object));
	if (error == 0)
		error = control_marks_sets(view, &moving, &failed);

	/* Each child: failed comes before moving. */
	at = 0U;
	moving_count = 0U;
	failed_count = 0U;
	while (error == 0) {
		memset(&child, 0, sizeof(child));
		found = cl_tree_each(view->account->tree, object, &at, &child);
		if (found == ENOENT)
			break;
		if (found != 0) {
			error = found;
			break;
		}
		has_failed = control_set_has(&failed, child.object);
		has_moving = control_set_has(&moving, child.object);
		if (has_failed != 0) {
			if (failed_count < CONTROL_MARKS_MAX) {
				error = control_array_add(request->failed, child.name);
				failed_count++;
			}
		} else if ((child.waiting != 0U || has_moving != 0) && moving_count < CONTROL_MARKS_MAX) {
			error = control_array_add(request->moving, child.name);
			moving_count++;
		}
	}
	cl_account_unlock(view->account);
	control_set_free(&moving);
	control_set_free(&failed);
	request->error = error;
	return 1;
}

/* The objects with a failed or a moving row, and every folder above them, sorted. */
static int
control_marks_sets(
	struct cl_run_view *view,
	struct control_set *moving,
	struct control_set *failed)
{
	struct control_state state;
	struct control_set *set;
	struct cl_account *account;
	struct cl_seen seen;
	size_t at;
	int is_failed;
	int error;

	account = view->account;
	error = control_gather(view, &state);
	for (at = 0; error == 0 && at < state.change_count; at++) {
		if (state.changes[at].object[0] == '\0')
			continue;
		is_failed = control_change_failed(&state.changes[at]);
		set = is_failed != 0 ? failed : moving;
		error = control_mark(account, set, state.changes[at].object);
	}
	for (at = 0; error == 0 && at < state.write_count; at++) {
		if (state.writes[at].object == NULL)
			continue;
		is_failed = control_write_failed(&state.writes[at]);
		set = is_failed != 0 ? failed : moving;
		error = control_mark(account, set, state.writes[at].object);
	}
	for (at = 0; error == 0 && at < account->fetch_fail_count; at++) {
		if (account->fetch_fails[at].count < CL_ACCOUNT_FETCH_FAIL_THRESHOLD)
			continue;
		memset(&seen, 0, sizeof(seen));
		error = cl_tree_node(account->tree, account->fetch_fails[at].node, &seen);
		if (error == 0)
			error = control_mark(account, failed, seen.object);
		else if (error == ENOENT)
			error = 0;
	}
	control_state_free(&state);
	if (error != 0)
		return error;
	if (moving->count > 1U)
		qsort(moving->items, moving->count, sizeof(moving->items[0]), control_string_compare);
	if (failed->count > 1U)
		qsort(failed->items, failed->count, sizeof(failed->items[0]), control_string_compare);

	/* Succeeded: the two sets. */
	return 0;
}

/* Adds an object and the folders above it. */
static int
control_mark(
	struct cl_account *account,
	struct control_set *set,
	const char *object)
{
	struct cl_seen seen;
	const char *next;
	unsigned depth;
	int differs;
	int error;

	next = object;
	for (depth = 0U; depth < CONTROL_DEPTH_MAX; depth++) {
		error = control_set_add(set, next);
		if (error != 0)
			return error;
		memset(&seen, 0, sizeof(seen));
		error = cl_tree_get(account->tree, next, &seen);
		if (error != 0 && error != ENOENT)
			return error;
		if (error != 0 || seen.parent == NULL)
			break;
		differs = strcmp(seen.parent, account->root_id);
		if (differs == 0)
			break;
		next = seen.parent;
	}

	/* Succeeded: marked. */
	return 0;
}

/* Adds a copy of an object. */
static int
control_set_add(
	struct control_set *set,
	const char *object)
{
	char **grown;
	size_t room;

	if (set->count == set->room) {
		room = set->room == 0U ? 64U : set->room * 2U;
		grown = realloc(set->items, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		set->items = grown;
		set->room = room;
	}
	set->items[set->count] = strdup(object);
	if (set->items[set->count] == NULL)
		return ENOMEM;
	set->count++;

	/* Succeeded: added. */
	return 0;
}

/* 1 when a sorted set holds an object. */
static int
control_set_has(
	const struct control_set *set,
	const char *object)
{
	void *found;

	if (set->count == 0U)
		return 0;
	found = bsearch(&object, set->items, set->count, sizeof(set->items[0]), control_string_compare);
	return found != NULL;
}

/* Compares two strings of a set. */
static int
control_string_compare(
	const void *left,
	const void *right)
{
	const char *const *a;
	const char *const *b;

	a = left;
	b = right;
	return strcmp(*a, *b);
}

/* Frees a set. */
static void
control_set_free(
	struct control_set *set)
{
	size_t at;

	for (at = 0; at < set->count; at++)
		free(set->items[at]);
	free(set->items);
	memset(set, 0, sizeof(*set));
}

/* Appends a string to an array. */
static int
control_array_add(
	struct mj_value *array,
	const char *text)
{
	struct mj_value *value;

	value = mj_new(MJ_STRING);
	if (value == NULL)
		return ENOMEM;
	value->text = strdup(text);
	if (value->text == NULL) {
		mj_free(value);
		return ENOMEM;
	}
	mj_append(array, value);

	/* Succeeded: added. */
	return 0;
}

/* 1 when path is the mount or inside it. */
static int
control_under(
	const char *mount,
	const char *path)
{
	size_t length;
	int differs;

	length = strlen(mount);
	if (length == 0U)
		return 0;
	differs = strncmp(path, mount, length);
	if (differs != 0)
		return 0;
	return path[length] == '\0' || path[length] == '/';
}

/* TRASH: {"paths":[...]} -> {"done":[...],"refused":[{"path","error"}]}. */
static int
control_trash(
	struct mj_value *json,
	struct mj_value **answer)
{
	struct control_path request;
	struct mj_value *paths;
	struct mj_value *item;
	struct mj_value *made;
	struct mj_value *done;
	struct mj_value *refused;
	size_t count;
	int error;

	/* At most CONTROL_TRASH_MAX paths, all strings. */
	paths = ol_json_array(json, "paths");
	if (paths == NULL)
		return EINVAL;
	count = 0U;
	for (item = paths->child; item != NULL; item = item->next) {
		if (item->type != MJ_STRING || item->text == NULL)
			return EINVAL;
		count++;
	}
	if (count == 0U || count > CONTROL_TRASH_MAX)
		return EINVAL;

	/* The two lists of the answer. */
	made = mj_new(MJ_OBJECT);
	done = mj_new(MJ_ARRAY);
	refused = mj_new(MJ_ARRAY);
	if (made == NULL || done == NULL || refused == NULL || mj_attach(made, "done", done) != 0) {
		mj_free(made);
		mj_free(done);
		mj_free(refused);
		return ENOMEM;
	}
	error = mj_attach(made, "refused", refused);
	if (error != 0) {
		mj_free(made);
		mj_free(refused);
		return ENOMEM;
	}

	/* Each path by itself. */
	error = 0;
	for (item = paths->child; error == 0 && item != NULL; item = item->next) {
		memset(&request, 0, sizeof(request));
		request.path = item->text;
		(void)cl_run_each(control_trash_each, &request);
		if (request.found == 0)
			request.error = EINVAL;
		if (request.error == 0)
			error = control_array_add(done, item->text);
		else
			error = control_refused(refused, item->text, request.error);
	}
	if (error == 0)
		error = ol_json_set_integer(made, "error", 0);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: what went and what did not. */
	return 0;
}

/* The path's removal, when it is this account's. */
static int
control_trash_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_path *request;
	int under;

	request = context;
	under = control_under(view->path, request->path);
	if (under == 0)
		return 0;
	request->found = 1;
	request->error = control_trash_one(view, request->path);
	return 1;
}

/*
 * Moves one thing to the service's trash, unless that would lose bytes only
 * this computer has: ENOTEMPTY for those, EBUSY while a program writes.
 */
static int
control_trash_one(
	struct cl_run_view *view,
	const char *path)
{
	struct cl_seen seen;
	char object[1025];
	uint64_t node;
	unsigned kind;
	int differs;
	int error;

	differs = strcmp(view->path, path);
	if (differs == 0)
		return EINVAL;
	if (view->mount->held != 0)
		return EROFS;
	cl_account_lock(view->account);
	error = cl_account_sync_locked(view->account);
	if (error == 0)
		error = cl_control_resolve(view, path, &seen, object, sizeof(object));
	node = 0U;
	kind = CL_FILE;
	if (error == 0 && (seen.read_only != 0 || seen.kind == CL_DOCUMENT || seen.kind == CL_SHORTCUT))
		error = EPERM;
	if (error == 0) {
		node = seen.node;
		kind = seen.kind;
		error = control_removable(view, kind, object, 0U);
	}
	cl_account_unlock(view->account);
	if (error != 0)
		return error;

	/* A download of it under way is stopped, outside the lock. */
	if (kind != CL_FOLDER)
		cl_mount_job_stop(view->mount, node);

	/* Looked up and checked again: it may have changed meanwhile. */
	cl_account_lock(view->account);
	error = cl_account_sync_locked(view->account);
	if (error == 0)
		error = cl_control_resolve(view, path, &seen, object, sizeof(object));
	if (error == 0) {
		kind = seen.kind;
		error = control_removable(view, kind, object, 0U);
	}
	if (error == 0)
		error = cl_mount_remove(view->mount, object, kind == CL_FOLDER);
	cl_account_unlock(view->account);
	return error;
}

/* Whether nothing in a thing is only on this computer.  The account is locked. */
static int
control_removable(
	struct cl_run_view *view,
	unsigned kind,
	const char *object,
	unsigned depth)
{
	struct cl_seen child;
	char inside[1025];
	size_t at;
	int found;
	int error;

	if (depth > CONTROL_DEPTH_MAX)
		return ELOOP;
	error = control_local(view, kind, object);
	if (error != 0)
		return error;
	if (kind != CL_FOLDER)
		return 0;
	at = 0U;
	for (;;) {
		memset(&child, 0, sizeof(child));
		found = cl_tree_each(view->account->tree, object, &at, &child);
		if (found == ENOENT)
			break;
		if (found != 0)
			return found;
		(void)snprintf(inside, sizeof(inside), "%s", child.object);
		error = control_removable(view, child.kind, inside, depth + 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: nothing only here. */
	return 0;
}

/*
 * 0 when the service has all of an object's bytes (or is only to be told of a
 * name); EBUSY while a program writes it, ENOTEMPTY when the bytes are only
 * here.
 */
static int
control_local(
	struct cl_run_view *view,
	unsigned kind,
	const char *object)
{
	const struct cl_change *change;
	struct cl_write write;
	size_t at;
	int open;
	int failure;
	int differs;
	int error;

	memset(&write, 0, sizeof(write));
	error = cl_store_write_of(view->store, object, &write);
	if (error == 0) {
		cl_mount_write_state(view->mount, write.file, &open, &failure);
		cl_write_clear(&write);
		if (open != 0)
			return EBUSY;
		return ENOTEMPTY;
	}
	if (error != ENOENT)
		return error;

	/* A new file the service has not had yet. */
	differs = strncmp(object, "new-", 4U);
	if (differs == 0 && kind != CL_FOLDER)
		return ENOTEMPTY;

	/* New bytes waiting to be sent. */
	at = 0U;
	for (;;) {
		change = NULL;
		error = cl_order_of(view->account->order, object, &at, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		if (change->edit == NULL)
			continue;
		if (change->edit->op == CL_CONTENT || (change->edit->op == CL_MAKE && kind != CL_FOLDER))
			return ENOTEMPTY;
	}

	/* Succeeded: nothing of it is only here. */
	return 0;
}

/* Adds {"path","error"} to the refused. */
static int
control_refused(
	struct mj_value *array,
	const char *path,
	int refusal)
{
	struct mj_value *entry;
	int error;

	entry = mj_new(MJ_OBJECT);
	if (entry == NULL)
		return ENOMEM;
	error = ol_json_set_text(entry, "path", path);
	if (error == 0)
		error = ol_json_set_integer(entry, "error", refusal);
	if (error != 0) {
		mj_free(entry);
		return error;
	}
	mj_append(array, entry);

	/* Succeeded: added. */
	return 0;
}

/* DOWNLOAD: {"path"}: 0 once the fetching has begun or waits its turn. */
static int
control_download(
	struct mj_value *json,
	struct mj_value **answer)
{
	struct control_path request;
	struct mj_value *made;
	int error;

	memset(&request, 0, sizeof(request));
	request.path = control_json_path(json);
	if (request.path == NULL)
		return EINVAL;
	(void)cl_run_each(control_download_each, &request);
	control_wants_free(&request.wants);
	if (request.found == 0)
		return EINVAL;
	if (request.error != 0)
		return request.error;
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = ol_json_set_integer(made, "error", 0);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: under way. */
	return 0;
}

/* The files under the path are asked for, when it is this account's. */
static int
control_download_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_path *request;
	struct cl_seen seen;
	char object[1025];
	int under;
	int differs;
	int folder;
	int error;

	request = context;
	under = control_under(view->path, request->path);
	if (under == 0)
		return 0;
	request->found = 1;

	/* The file, or every file in the folder. */
	folder = 0;
	cl_account_lock(view->account);
	error = cl_control_resolve(view, request->path, &seen, object, sizeof(object));
	differs = strcmp(view->path, request->path);
	if (error == 0 && differs == 0)
		error = EINVAL;
	if (error == 0 && (seen.kind == CL_DOCUMENT || seen.kind == CL_SHORTCUT))
		error = EPERM;
	if (error == 0 && seen.kind == CL_FOLDER) {
		folder = 1;
		error = control_files_below(view->account, object, &request->wants, 0U);
	} else if (error == 0) {
		error = control_want_add(&request->wants, &seen);
	}
	cl_account_unlock(view->account);

	/* Asked for outside the lock. */
	if (error == 0)
		error = control_download_begin(view, &request->wants, folder);
	request->error = error;
	return 1;
}

/*
 * Starts the fetching of the files not here whole yet, or queues them: nothing
 * when they cannot all fit.  One file asked alone, with few being fetched,
 * starts at once, so that an error to start it is told.
 */
static int
control_download_begin(
	struct cl_run_view *view,
	struct control_wants *wants,
	int folder)
{
	struct control_want moved;
	struct cl_fetch_ask *asks;
	uint64_t total;
	uint64_t room;
	size_t count;
	size_t jobs;
	size_t at;
	int leaving;
	int present;
	int error;

	/* Those to fetch move to the front; an account being taken away ends the look. */
	count = 0U;
	total = 0ULL;
	for (at = 0U; at < wants->count; at++) {
		if (at % 64U == 0U) {
			leaving = cl_run_leaving(view);
			if (leaving != 0)
				return EBUSY;
		}
		present = control_want_present(view, &wants->items[at]);
		if (present != 0)
			continue;
		moved = wants->items[count];
		wants->items[count] = wants->items[at];
		wants->items[at] = moved;
		total = wants->items[count].size > UINT64_MAX - total ? UINT64_MAX : total + wants->items[count].size;
		count++;
	}

	/* Nothing begins when they cannot all fit. */
	error = cl_store_room(view->store, &room);
	if (error != 0)
		return error;
	if (total > room)
		return ENOSPC;
	cl_run_no_room(view, 0);
	if (count == 0U)
		return 0;

	/* A paused account keeps them waiting from now on, not from the keeper's next look. */
	if (view->paused != 0)
		cl_fetch_hold(view->fetch, 1);
	(void)pthread_mutex_lock(&view->mount->lock);

	jobs = cl_fetch_jobs_locked(view->mount);

	(void)pthread_mutex_unlock(&view->mount->lock);
	if (folder == 0 && view->paused == 0 && jobs < CL_FETCH_ASKED_JOBS) {
		error = control_fetch_start(view->fetch, view->id, wants->items[0].object, 0);
		return error;
	}

	/* The others wait their turn. */
	asks = malloc(count * sizeof(*asks));
	if (asks == NULL)
		return ENOMEM;
	for (at = 0U; at < count; at++) {
		asks[at].node = wants->items[at].node;
		asks[at].size = wants->items[at].size;
	}
	error = cl_fetch_ask(view->fetch, asks, count, control_begin, view->id);
	free(asks);
	return error;
}

/* 1 when the store holds the whole of the version the tree told of. */
static int
control_want_present(
	struct cl_run_view *view,
	const struct control_want *want)
{
	int present;

	present = cl_control_present(view, want->object, want->version, want->size);
	return present;
}

/* Adds a file of a DOWNLOAD, copying what the tree told; the account is locked. */
static int
control_want_add(
	struct control_wants *wants,
	const struct cl_seen *seen)
{
	struct control_want *grown;
	struct control_want *want;
	size_t room;

	/* Room for one more. */
	if (wants->count == wants->room) {
		room = wants->room == 0U ? 64U : wants->room * 2U;
		grown = realloc(wants->items, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		wants->items = grown;
		wants->room = room;
	}

	/* Counted before the copies are checked, so that a failed one is freed too. */
	want = &wants->items[wants->count];
	want->node = seen->node;
	want->size = seen->size;
	want->object = strdup(seen->object);
	want->version = strdup(seen->version != NULL ? seen->version : "");
	wants->count++;
	if (want->object == NULL || want->version == NULL)
		return ENOMEM;

	/* Succeeded: added. */
	return 0;
}

/* Frees the files of a DOWNLOAD. */
static void
control_wants_free(
	struct control_wants *wants)
{
	size_t at;

	for (at = 0U; at < wants->count; at++) {
		free(wants->items[at].object);
		free(wants->items[at].version);
	}
	free(wants->items);
	memset(wants, 0, sizeof(*wants));
}

/* Collects the files inside a folder.  The account is locked. */
static int
control_files_below(
	struct cl_account *account,
	const char *object,
	struct control_wants *wants,
	unsigned depth)
{
	struct cl_seen child;
	char inside[1025];
	size_t at;
	int found;
	int error;

	if (depth > CONTROL_DEPTH_MAX)
		return ELOOP;
	at = 0U;
	for (;;) {
		memset(&child, 0, sizeof(child));
		found = cl_tree_each(account->tree, object, &at, &child);
		if (found == ENOENT)
			break;
		if (found != 0)
			return found;
		(void)snprintf(inside, sizeof(inside), "%s", child.object);
		error = 0;
		if (child.kind == CL_FOLDER)
			error = control_files_below(account, inside, wants, depth + 1U);
		else if (child.kind == CL_FILE)
			error = control_want_add(wants, &child);
		if (error != 0)
			return error;
	}

	/* Succeeded: collected. */
	return 0;
}

/* Asks the fetch threads for a whole file, to be tried CONTROL_FETCH_TRIES times. */
static int
control_fetch_start(
	struct cl_fetch *fetcher,
	const char *account,
	const char *object,
	int asked)
{
	struct control_fetch *fetch;
	int error;

	fetch = calloc(1U, sizeof(*fetch));
	if (fetch == NULL)
		return ENOMEM;
	(void)snprintf(fetch->account, sizeof(fetch->account), "%s", account);
	fetch->object = strdup(object);
	fetch->tries = 1U;
	fetch->asked = asked;
	if (fetch->object == NULL) {
		control_fetch_free(fetch);
		return ENOMEM;
	}
	error = cl_fetch_whole(fetcher, object, control_fetched, fetch);
	if (error != 0) {
		control_fetch_free(fetch);
		return error;
	}

	/* Succeeded: control_fetched is called once. */
	return 0;
}

/* The next file of the queue (cl_fetch_ask) begins; context is the account id. */
static int
control_begin(
	void *context,
	struct cl_fetch *fetch,
	const char *object)
{
	int error;

	CONTROL_STOP("fetch_begin");
	error = control_fetch_start(fetch, context, object, 1);
	return error;
}

/*
 * A download ended, on a thread of fetch.  One that failed is tried again, so
 * that a file that cannot be had shows among the failed rows; without room
 * nothing more is tried, and one from the queue waits there for the network.
 */
static void
control_fetched(
	void *context,
	int error)
{
	struct control_fetch *fetch;

	fetch = context;
	if (error == ENOSPC)
		(void)cl_run_each(control_no_room_each, fetch);
	if (error == ENETUNREACH && fetch->asked != 0)
		(void)cl_run_each(control_requeue_each, fetch);
	if (error == 0 || error == ENOSPC || error == ECANCELED || error == ENETUNREACH || fetch->tries >= CONTROL_FETCH_TRIES) {
		control_fetch_free(fetch);
		return;
	}
	fetch->queued = 0;
	(void)cl_run_each(control_fetched_each, fetch);
	if (fetch->queued == 0)
		control_fetch_free(fetch);
}

/* The account of a download that found no room: the files waiting are let go. */
static int
control_no_room_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_fetch *fetch;
	struct cl_seen seen;
	unsigned at;
	int differs;
	int error;

	fetch = context;
	differs = strcmp(fetch->account, view->id);
	if (differs != 0)
		return 0;
	cl_fetch_unask(view->fetch, NULL, 0U);
	cl_run_no_room(view, 1);

	/* It is not tried again, so it is counted as one that shows among the failed rows. */
	cl_account_lock(view->account);
	error = cl_tree_get(view->account->tree, fetch->object, &seen);
	for (at = 1U; error == 0 && at < CL_ACCOUNT_FETCH_FAIL_THRESHOLD; at++)
		cl_account_record_fetch_fail(view->account, seen.node, "disk");
	cl_account_unlock(view->account);
	return 1;
}

/* The account of a download that found no network: the file waits in the queue again. */
static int
control_requeue_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_fetch *fetch;
	struct cl_fetch_ask ask;
	struct cl_seen seen;
	int differs;
	int error;

	fetch = context;
	differs = strcmp(fetch->account, view->id);
	if (differs != 0)
		return 0;
	cl_account_lock(view->account);
	error = cl_tree_get(view->account->tree, fetch->object, &seen);
	if (error == 0) {
		ask.node = seen.node;
		ask.size = seen.size;
	}
	cl_account_unlock(view->account);
	if (error != 0)
		return 1;
	cl_fetch_rest(view->fetch, CONTROL_REST_MS);
	(void)cl_fetch_ask(view->fetch, &ask, 1U, control_begin, view->id);
	return 1;
}

/* The account of the download: another try queued on its sending thread. */
static int
control_fetched_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_fetch *fetch;
	int differs;
	int error;

	fetch = context;
	differs = strcmp(fetch->account, view->id);
	if (differs != 0)
		return 0;

	/* Said before the sender may take it and free it. */
	fetch->queued = 1;
	error = cl_run_job(view, control_refetch, fetch);
	if (error != 0)
		fetch->queued = 0;
	return 1;
}

/* Tries a download again, on the sending thread; a dropped one is only freed. */
static void
control_refetch(
	void *context,
	struct cl_run_view *view,
	struct cl_line *line)
{
	struct control_fetch *fetch;
	int error;

	(void)line;
	fetch = context;
	if (view == NULL) {
		control_fetch_free(fetch);
		return;
	}
	fetch->tries++;
	error = cl_fetch_whole(view->fetch, fetch->object, control_fetched, fetch);
	if (error != 0)
		control_fetch_free(fetch);
}

/* Frees a download's record. */
static void
control_fetch_free(
	struct control_fetch *fetch)
{
	free(fetch->object);
	free(fetch);
}

/*
 * FREE: {"path"} -> {"count","busy"}: the local copies of what the service has
 * go; busy counts the files of a folder kept as they are open or not sent.
 */
static int
control_free(
	struct mj_value *json,
	struct mj_value **answer)
{
	struct control_path request;
	struct mj_value *made;
	int error;

	memset(&request, 0, sizeof(request));
	request.path = control_json_path(json);
	if (request.path == NULL)
		return EINVAL;
	(void)cl_run_each(control_free_each, &request);
	if (request.found == 0)
		return EINVAL;
	if (request.error != 0)
		return request.error;
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = ol_json_set_integer(made, "error", 0);
	if (error == 0)
		error = ol_json_set_integer(made, "count", (int64_t)request.count);
	if (error == 0)
		error = ol_json_set_integer(made, "busy", (int64_t)request.busy);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: freed. */
	return 0;
}

/*
 * Frees under the path, when it is this account's.  A file goes at once; the
 * files of a folder are collected, what comes for them is stopped, and then
 * they go a batch at a time, so that other files open meanwhile.
 */
static int
control_free_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_path *request;
	struct control_nodes nodes;
	struct cl_seen seen;
	char object[1025];
	int under;
	int differs;
	int folder;
	int error;

	request = context;
	under = control_under(view->path, request->path);
	if (under == 0)
		return 0;
	request->found = 1;

	/* No OPEN chooses a file while one goes, or while a folder's are collected. */
	memset(&nodes, 0, sizeof(nodes));
	folder = 0;
	(void)pthread_mutex_lock(&view->mount->choosing);
	cl_account_lock(view->account);
	error = cl_account_sync_locked(view->account);
	if (error == 0)
		error = cl_control_resolve(view, request->path, &seen, object, sizeof(object));
	differs = strcmp(view->path, request->path);
	if (error == 0 && differs == 0)
		error = EINVAL;
	if (error == 0 && seen.kind == CL_FOLDER) {
		folder = 1;
		error = control_nodes_below(view->account, object, &nodes, 0U);
	} else if (error == 0) {
		error = control_free_file(view, seen.node, seen.waiting, object);
		if (error == 0)
			request->count = 1U;
		if (error == ENOENT)
			error = 0;
	}
	cl_account_unlock(view->account);
	(void)pthread_mutex_unlock(&view->mount->choosing);

	/* The folder: nothing more comes for its files, and then they go. */
	if (folder != 0 && error == 0)
		error = control_free_stop(view, &nodes);
	if (folder != 0 && error == 0)
		error = control_free_nodes(view, &nodes, request);
	free(nodes.items);

	/* Something went, so STATUS says no more that there is no room. */
	if (request->count > 0U)
		cl_run_no_room(view, 0);
	request->error = error;
	return 1;
}

/* Collects the numbers of the files inside a folder.  The account is locked. */
static int
control_nodes_below(
	struct cl_account *account,
	const char *object,
	struct control_nodes *nodes,
	unsigned depth)
{
	struct cl_seen child;
	char inside[1025];
	size_t at;
	int found;
	int error;

	/* Refuses a tree that is deeper than any real one. */
	if (depth > CONTROL_DEPTH_MAX)
		return ELOOP;

	/* The folder's things in turn. */
	at = 0U;
	for (;;) {
		memset(&child, 0, sizeof(child));
		found = cl_tree_each(account->tree, object, &at, &child);
		if (found == ENOENT)
			break;
		if (found != 0)
			return found;

		/* A folder is walked and a file noted; anything else is passed over. */
		(void)snprintf(inside, sizeof(inside), "%s", child.object);
		error = 0;
		if (child.kind == CL_FOLDER)
			error = control_nodes_below(account, inside, nodes, depth + 1U);
		else if (child.kind == CL_FILE)
			error = control_node_add(nodes, child.node);
		if (error != 0)
			return error;
	}

	/* Succeeded: collected. */
	return 0;
}

/* Adds one number to the files of a freeing. */
static int
control_node_add(
	struct control_nodes *nodes,
	uint64_t node)
{
	uint64_t *grown;
	size_t room;

	/* Room for one more. */
	if (nodes->count == nodes->room) {
		room = nodes->room == 0U ? CONTROL_FREE_BATCH : nodes->room * 2U;
		grown = realloc(nodes->items, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		nodes->items = grown;
		nodes->room = room;
	}
	nodes->items[nodes->count] = node;
	nodes->count++;

	/* Succeeded: added. */
	return 0;
}

/*
 * Stops what comes for these files: they leave the queue, the one being begun
 * is waited for, and their jobs end.  Nothing is held.  A file a program holds
 * open is no job and goes on.  EBUSY once the account is being taken away.
 */
static int
control_free_stop(
	struct cl_run_view *view,
	const struct control_nodes *nodes)
{
	size_t at;
	int leaving;

	/* Without files nothing comes; and no nodes at all would take every file off the queue. */
	if (nodes->count == 0U || view->fetch == NULL)
		return 0;
	cl_fetch_unask(view->fetch, nodes->items, nodes->count);
	cl_fetch_settle(view->fetch);

	/* The jobs under way end; what they brought goes with the copies. */
	for (at = 0U; at < nodes->count; at++) {
		if (at % CONTROL_FREE_BATCH == 0U) {
			leaving = cl_run_leaving(view);
			if (leaving != 0)
				return EBUSY;
		}
		cl_mount_job_stop(view->mount, nodes->items[at]);
	}

	/* Succeeded: nothing comes for them. */
	return 0;
}

/*
 * Lets the copies of the files go a batch at a time, looking at each one afresh
 * under the locks: what was opened or written meanwhile stays.  EBUSY once the
 * account is being taken away.
 */
static int
control_free_nodes(
	struct cl_run_view *view,
	const struct control_nodes *nodes,
	struct control_path *request)
{
	struct timespec rest;
	size_t first;
	size_t last;
	int leaving;
	int error;

	rest.tv_sec = 0;
	rest.tv_nsec = CONTROL_FREE_REST_NS;
	for (first = 0U; first < nodes->count; first = last) {
		/*
		 * Between two batches nothing is held, for long enough that an
		 * OPEN or the removal of the account waiting for a lock gets it
		 * before the next batch takes it again.
		 */
		if (first != 0U) {
			CONTROL_STOP("free_between");
			(void)nanosleep(&rest, NULL);
		}
		leaving = cl_run_leaving(view);
		if (leaving != 0)
			return EBUSY;

		last = nodes->count;
		if (last - first > CONTROL_FREE_BATCH)
			last = first + CONTROL_FREE_BATCH;
		error = control_free_batch(view, nodes, first, last, request);
		if (error != 0)
			return error;
	}

	/* Succeeded: what could go went. */
	return 0;
}

/*
 * One batch of a folder's freeing, with no OPEN choosing a file meanwhile.
 * Counts the files let go and the ones kept.
 */
static int
control_free_batch(
	struct cl_run_view *view,
	const struct control_nodes *nodes,
	size_t first,
	size_t last,
	struct control_path *request)
{
	struct cl_seen seen;
	char object[1025];
	size_t at;
	int error;

	(void)pthread_mutex_lock(&view->mount->choosing);
	cl_account_lock(view->account);

	error = cl_account_sync_locked(view->account);
	for (at = first; at < last && error == 0; at++) {
		/* What the file is now; one gone from the tree, or a file no more, is passed over. */
		error = cl_tree_node(view->account->tree, nodes->items[at], &seen);
		if (error == ENOENT) {
			error = 0;
			continue;
		}
		if (error != 0 || seen.kind != CL_FILE)
			continue;

		/* A file open, written or waiting is kept and counted. */
		(void)snprintf(object, sizeof(object), "%s", seen.object);
		error = control_free_file(view, seen.node, seen.waiting, object);
		if (error == 0)
			request->count++;
		else if (error == EBUSY)
			request->busy++;
		if (error == EBUSY || error == ENOENT)
			error = 0;
	}

	cl_account_unlock(view->account);
	(void)pthread_mutex_unlock(&view->mount->choosing);

	return error;
}

/*
 * Lets one file's copy go: ENOENT when there is none, EBUSY while it is open,
 * written or waiting.  choosing and the account are held.
 */
static int
control_free_file(
	struct cl_run_view *view,
	uint64_t node,
	unsigned waiting,
	const char *object)
{
	const struct cl_open *content;
	struct cl_write write;
	struct cl_copy copy;
	int error;

	if (waiting != 0U)
		return EBUSY;
	memset(&write, 0, sizeof(write));
	error = cl_store_write_of(view->store, object, &write);
	if (error == 0) {
		cl_write_clear(&write);
		return EBUSY;
	}
	if (error != ENOENT)
		return error;
	(void)pthread_mutex_lock(&view->mount->lock);
	content = cl_mount_content_of_node_locked(view->mount, node);
	(void)pthread_mutex_unlock(&view->mount->lock);
	if (content != NULL)
		return EBUSY;
	memset(&copy, 0, sizeof(copy));
	error = cl_store_copy(view->store, object, &copy);
	if (error != 0)
		return error;
	error = cl_store_forget(view->store, object, copy.file);
	cl_copy_clear(&copy);
	return error;
}

/* AGAIN: {"account","key"}; without a key, every row that can. */
static int
control_again(
	struct mj_value *json)
{
	struct control_again request;

	memset(&request, 0, sizeof(request));
	request.account = ol_json_text(json, "account");
	if (request.account == NULL)
		return EINVAL;
	request.key = ol_json_text(json, "key");
	if (request.key != NULL && request.key[0] == '\0')
		request.key = NULL;
	(void)cl_run_each(control_again_each, &request);
	if (request.found == 0)
		return ENOENT;
	return request.error;
}

/* The account asked for. */
static int
control_again_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_again *request;
	struct control_after after;
	int differs;
	int error;

	request = context;
	differs = strcmp(request->account, view->id);
	if (differs != 0)
		return 0;
	request->found = 1;
	if (request->key == NULL) {
		request->error = control_again_all(view);
		return 1;
	}
	memset(&after, 0, sizeof(after));
	error = control_after_read(request->key, &after);
	if (error == 0 && request->key[0] == 'r')
		error = EINVAL;
	if (error == 0)
		error = control_again_one(view, after.section, after.number);
	request->error = error;
	return 1;
}

/* Tries every row that says it can. */
static int
control_again_all(
	struct cl_run_view *view)
{
	struct control_state state;
	struct control_entry *entries;
	size_t count;
	size_t room;
	size_t at;
	int failed;
	int first;
	int error;

	/* The rows that can, copied under the lock. */
	cl_account_lock(view->account);
	error = control_gather(view, &state);
	entries = NULL;
	count = 0U;
	if (error == 0) {
		room = state.change_count + state.write_count + CL_ACCOUNT_FETCH_FAIL_MAX;
		entries = calloc(room, sizeof(entries[0]));
		if (entries == NULL)
			error = ENOMEM;
	}
	for (at = 0; error == 0 && at < state.change_count; at++) {
		failed = control_change_failed(&state.changes[at]);
		if (failed == 0 || state.changes[at].object[0] == '\0')
			continue;
		entries[count].section = CONTROL_Q;
		entries[count].number = state.changes[at].seq;
		count++;
	}
	for (at = 0; error == 0 && at < state.write_count; at++) {
		failed = control_write_failed(&state.writes[at]);
		if (failed == 0 || state.writes[at].open != 0)
			continue;
		entries[count].section = CONTROL_W;
		entries[count].number = state.writes[at].file;
		count++;
	}
	for (at = 0; error == 0 && at < view->account->fetch_fail_count; at++) {
		if (view->account->fetch_fails[at].count < CL_ACCOUNT_FETCH_FAIL_THRESHOLD)
			continue;
		entries[count].section = CONTROL_F;
		entries[count].number = view->account->fetch_fails[at].node;
		count++;
	}
	cl_account_unlock(view->account);
	control_state_free(&state);

	/* One that cannot does not stop the others. */
	first = error;
	for (at = 0; error == 0 && at < count; at++) {
		failed = control_again_one(view, entries[at].section, entries[at].number);
		if (failed != 0 && failed != ENOENT && first == 0)
			first = failed;
	}
	free(entries);
	return first;
}

/* Tries one row again: ENOENT when there is none. */
static int
control_again_one(
	struct cl_run_view *view,
	unsigned section,
	uint64_t number)
{
	int error;

	/* A file on its way needs no second try. */
	if (section == CONTROL_D)
		return EINVAL;
	if (section == CONTROL_Q)
		error = control_again_change(view, number);
	else if (section == CONTROL_F)
		error = control_again_fetch(view, number);
	else
		error = control_again_write(view, number);
	return error;
}

/* A blocked change waits again; EINVAL for a record lost. */
static int
control_again_change(
	struct cl_run_view *view,
	uint64_t seq)
{
	struct ol_change change;
	int error;

	if (seq == 0U)
		return ENOENT;
	cl_account_lock(view->account);
	memset(&change, 0, sizeof(change));
	error = ol_queue_next(view->queue, NULL, seq - 1U, &change);
	if (error == 0 && change.seq != seq)
		error = ENOENT;
	if (error == 0 && (change.object == NULL || change.object[0] == '\0'))
		error = EINVAL;
	if (error == 0 && change.state != OL_CHANGE_BLOCKED && control_full(change.state, change.error) == 0)
		error = ENOENT;
	ol_change_clear(&change);
	if (error == 0)
		error = ol_queue_retry(view->queue, seq, 0);
	if (error == 0)
		error = cl_account_sync_locked(view->account);
	cl_account_unlock(view->account);
	if (error == 0)
		cl_account_wake_senders(view->account);
	return error;
}

/* A file that could not be downloaded is asked for again. */
static int
control_again_fetch(
	struct cl_run_view *view,
	uint64_t node)
{
	struct cl_seen seen;
	char object[1025];
	size_t at;
	int found;
	int error;

	cl_account_lock(view->account);
	found = 0;
	for (at = 0; at < view->account->fetch_fail_count; at++) {
		if (view->account->fetch_fails[at].node == node &&
		    view->account->fetch_fails[at].count >= CL_ACCOUNT_FETCH_FAIL_THRESHOLD)
			found = 1;
	}
	error = ENOENT;
	memset(&seen, 0, sizeof(seen));
	if (found != 0)
		error = cl_tree_node(view->account->tree, node, &seen);
	if (error == 0)
		(void)snprintf(object, sizeof(object), "%s", seen.object);
	cl_account_unlock(view->account);
	if (error == 0)
		error = control_fetch_start(view->fetch, view->id, object, 0);
	return error;
}

/*
 * A write is finished, or bytes without a record are rescued, on the sending
 * thread; EBUSY while a program writes it.
 */
static int
control_again_write(
	struct cl_run_view *view,
	uint64_t file)
{
	struct cl_write write;
	uint64_t *wanted;
	uint64_t stray;
	uint64_t size;
	size_t at;
	int open;
	int failure;
	int error;

	cl_account_lock(view->account);
	memset(&write, 0, sizeof(write));
	error = cl_store_write(view->store, file, &write);
	open = 0;
	stray = 0U;
	if (error == 0) {
		cl_write_clear(&write);
		cl_mount_write_state(view->mount, file, &open, &failure);
	} else if (error == ENOENT) {
		at = 0U;
		for (;;) {
			error = cl_store_strays(view->store, &at, &stray, &size);
			if (error != 0 || stray == file)
				break;
		}
	}
	cl_account_unlock(view->account);
	if (error != 0)
		return error;
	if (stray != 0U) {
		error = cl_run_job(view, control_rescue_job, NULL);
		return error;
	}
	if (open != 0)
		return EBUSY;
	wanted = malloc(sizeof(*wanted));
	if (wanted == NULL)
		return ENOMEM;
	*wanted = file;
	error = cl_run_job(view, control_settle_job, wanted);
	if (error != 0)
		free(wanted);
	return error;
}

/* Finishes a write on the sending thread. */
static void
control_settle_job(
	void *context,
	struct cl_run_view *view,
	struct cl_line *line)
{
	uint64_t *file;

	(void)line;
	file = context;
	if (view != NULL)
		(void)cl_mount_settle(view->mount, *file);
	free(file);
}

/* Rescues the bytes without a record on the sending thread. */
static void
control_rescue_job(
	void *context,
	struct cl_run_view *view,
	struct cl_line *line)
{
	(void)context;
	(void)line;
	if (view != NULL)
		cl_run_rescue(view);
}

/* The account and key of a request of one row, both needed. */
static int
control_request_read(
	struct mj_value *json,
	struct control_row_request *request)
{
	memset(request, 0, sizeof(*request));
	request->account = ol_json_text(json, "account");
	request->key = ol_json_text(json, "key");
	if (request->account == NULL || request->key == NULL)
		return EINVAL;

	/* Succeeded: asked for. */
	return 0;
}

/*
 * RENAME: {"account","key","name"}.  *answer is set only to refuse a name the
 * service does not take, with its word.
 */
static int
control_rename(
	struct mj_value *json,
	struct mj_value **answer)
{
	struct control_row_request request;
	struct mj_value *made;
	int error;

	error = control_request_read(json, &request);
	if (error != 0)
		return error;
	request.name = ol_json_text(json, "name");
	if (request.name == NULL)
		return EINVAL;
	(void)cl_run_each(control_rename_each, &request);
	if (request.found == 0)
		return ENOENT;
	if (request.word == NULL)
		return request.error;

	/* {"error","word"}: the name is not taken. */
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = ol_json_set_integer(made, "error", EINVAL);
	if (error == 0)
		error = ol_json_set_text(made, "word", request.word);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: refused. */
	return 0;
}

/* The rename, when it is this account's. */
static int
control_rename_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_row_request *request;
	int differs;

	request = context;
	differs = strcmp(request->account, view->id);
	if (differs != 0)
		return 0;
	request->found = 1;
	request->word = cl_name_refused(view->account->remote->names, request->name);
	if (request->word == NULL)
		request->error = control_rename_one(view, request->key, request->name);
	return 1;
}

/*
 * Gives a row's object another name where it is, as a rename in the folder
 * does, and sends what was stuck again from the start.  EEXIST when the name is
 * in use.
 */
static int
control_rename_one(
	struct cl_run_view *view,
	const char *key,
	const char *name)
{
	struct cl_seen seen;
	char object[CL_ID_MAX + 1U];
	char parent[CL_ID_MAX + 1U];
	uint64_t replaced;
	int error;

	cl_account_lock(view->account);
	error = cl_account_sync_locked(view->account);
	if (error == 0)
		error = control_row_object(view, key, object, sizeof(object));
	memset(&seen, 0, sizeof(seen));
	if (error == 0)
		error = cl_tree_get(view->account->tree, object, &seen);
	if (error == 0) {
		(void)snprintf(parent, sizeof(parent), "%s", seen.parent);
		error = cl_mount_rename(view->mount, object, parent, name, 1, &replaced);
	}
	if (error == 0)
		error = control_retry_blocked(view, object);
	if (error == 0)
		error = cl_account_sync_locked(view->account);
	cl_account_unlock(view->account);
	if (error == 0)
		cl_account_wake_senders(view->account);
	return error;
}

/* The object of a "q:" or "w:" key; EINVAL for a record lost or a download.  The account is locked. */
static int
control_row_object(
	struct cl_run_view *view,
	const char *key,
	char *object,
	size_t room)
{
	struct control_after row;
	struct ol_change change;
	struct cl_write write;
	int error;

	memset(&row, 0, sizeof(row));
	error = control_after_read(key, &row);
	if (error != 0)
		return error;
	if (key[0] != 'q' && key[0] != 'w')
		return EINVAL;
	if (row.number == 0U)
		return ENOENT;
	if (row.section == CONTROL_W) {
		memset(&write, 0, sizeof(write));
		error = cl_store_write(view->store, row.number, &write);
		if (error != 0)
			return error;
		(void)snprintf(object, room, "%s", write.object);
		cl_write_clear(&write);
		return 0;
	}
	memset(&change, 0, sizeof(change));
	error = ol_queue_next(view->queue, NULL, row.number - 1U, &change);
	if (error == 0 && change.seq != row.number)
		error = ENOENT;
	if (error == 0 && (change.object == NULL || change.object[0] == '\0'))
		error = EINVAL;
	if (error == 0)
		error = cl_account_decode_item_key(change.object, object, room);
	ol_change_clear(&change);
	return error;
}

/* Every blocked change of an object waits again, from the start.  The account is locked. */
static int
control_retry_blocked(
	struct cl_run_view *view,
	const char *object)
{
	struct ol_change change;
	char queued[OL_DB_KEY_MAX + 1U];
	uint64_t after;
	unsigned state;
	int error;

	error = cl_account_encode_object(object, queued, sizeof(queued));
	if (error != 0)
		return error;
	after = 0U;
	for (;;) {
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(view->queue, queued, after, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		after = change.seq;
		state = change.state;
		ol_change_clear(&change);
		if (state != OL_CHANGE_BLOCKED)
			continue;
		error = ol_queue_retry(view->queue, after, 0);
		if (error != 0)
			return error;
	}

	/* Succeeded: all waiting. */
	return 0;
}

/* DROP: {"account","key"}. */
static int
control_drop(
	struct mj_value *json)
{
	struct control_row_request request;
	int error;

	error = control_request_read(json, &request);
	if (error != 0)
		return error;
	(void)cl_run_each(control_drop_each, &request);
	if (request.found == 0)
		return ENOENT;
	return request.error;
}

/* The drop, when it is this account's. */
static int
control_drop_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_row_request *request;
	int differs;

	request = context;
	differs = strcmp(request->account, view->id);
	if (differs != 0)
		return 0;
	request->found = 1;
	request->error = cl_local_drop(view, request->key);
	return 1;
}

/* MOVE_LOCAL: {"account","key"} -> {"error":0,"path","count"}. */
static int
control_move(
	struct mj_value *json,
	struct mj_value **answer)
{
	struct control_row_request request;
	struct mj_value *made;
	int error;

	error = control_request_read(json, &request);
	if (error != 0)
		return error;
	(void)cl_run_each(control_move_each, &request);
	if (request.found == 0)
		return ENOENT;
	if (request.error != 0)
		return request.error;
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	error = ol_json_set_integer(made, "error", 0);
	if (error == 0)
		error = ol_json_set_text(made, "path", request.path);
	if (error == 0)
		error = ol_json_set_integer(made, "count", (int64_t)request.count);
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*answer = made;

	/* Succeeded: moved. */
	return 0;
}

/* The move, when it is this account's. */
static int
control_move_each(
	void *context,
	struct cl_run_view *view)
{
	struct control_row_request *request;
	int differs;

	request = context;
	differs = strcmp(request->account, view->id);
	if (differs != 0)
		return 0;
	request->found = 1;
	request->error = cl_local_move(view, request->key, request->path, sizeof(request->path), &request->count);
	return 1;
}

/* The request's "path" when it is a whole one, else NULL. */
static const char *
control_json_path(
	struct mj_value *json)
{
	const char *path;

	path = ol_json_text(json, "path");
	if (path == NULL || path[0] != '/')
		return NULL;
	return path;
}
