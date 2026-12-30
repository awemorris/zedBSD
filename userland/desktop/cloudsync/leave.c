/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Takes an account away (the daemon kind's unsent, hold, keep and forget).
 *
 * What is only on this computer is: the queue's changes, the writes not
 * finished, the files without a record in edit/ and the payloads no change
 * names.  It is counted by the thing it belongs to, so that several changes of
 * one file count once.  Holding the account stops every writing first, so that
 * what is counted afterwards stays as it is.  Keeping copies each content into
 * a folder of ~/Documents, in the shape of its folders from the top.
 *
 * Forgetting is refused while there is anything outside the queue that was not
 * counted (the table keeps a mark of what the last count saw), and while a copy
 * was begun and not finished.  A new count takes that back, so that the user
 * may then give the files up.
 */

#include "userland/desktop/cloudsync/run.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/local.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/keep.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/tls.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* The table's key of the mark of what the last count saw outside the queue. */
#define LEAVE_COUNTED_KEY	"k/counted"
/* The table's key that says a copy was begun and not finished. */
#define LEAVE_KEEPING_KEY	"k/keeping"

/* How long a stop waits for every write to be settled, and for a file just closed to be let go. */
#define LEAVE_SETTLE_MS		60000LL
#define LEAVE_OPEN_WAIT_MS	1000LL
#define LEAVE_OPEN_STEP_NS	50000000L

/* The start of the 64-bit FNV-1a hash and its factor. */
#define LEAVE_HASH_START	0xcbf29ce484222325ULL
#define LEAVE_HASH_FACTOR	0x100000001b3ULL

#ifdef CL_STORE_TEST_HOOKS
extern void cl_store_test_stop_hook(const char *tag);
#define LEAVE_STOP(tag)		cl_store_test_stop_hook(tag)
#else
#define LEAVE_STOP(tag)		((void)0)
#endif

/* What happened to a thing, as the question tells it. */
enum leave_word {
	LEAVE_NEW,
	LEAVE_CHANGED,
	LEAVE_RENAMED,
	LEAVE_MOVED,
	LEAVE_REMOVED
};

/* One thing only on this computer. */
struct leave_item {
	char *object;		/* the id; NULL for bytes that belong to none */
	uint64_t stray;		/* bytes in edit/ without a record; 0: none */
	char *payload;		/* a payload's name, its last or one no change names; NULL: none */
	uint64_t write;		/* the write's file; 0: none */
	uint64_t number;	/* of a file whose name is lost */
	char *parent;		/* the last parent and name a change gives; NULL: none */
	char *name;
	int made;		/* a thing the service has not */
	int folder;
	int edited;		/* its content was changed */
	int removed;
	enum leave_word word;
	int copied;		/* whether keeping copies it */
};

/* Everything only on this computer, as one walk found it. */
struct leave_list {
	struct leave_item *items;
	size_t count;
	size_t room;
	char **named;		/* the payloads the changes name */
	size_t named_count;
	size_t named_room;
	uint64_t bytes;		/* of what keeping copies */
	uint64_t mark;		/* of what is outside the queue; 0: nothing */
};

static int leave_walk(struct cl_run_view *view, struct leave_list *list);
static int leave_walk_queue(struct cl_run_view *view, struct leave_list *list);
static int leave_change(struct leave_list *list, const struct ol_change *change);
static int leave_change_patch(struct leave_item *item, const struct ol_change *change);
static int leave_walk_writes(struct cl_run_view *view, struct leave_list *list);
static int leave_walk_strays(struct cl_run_view *view, struct leave_list *list);
static int leave_walk_payloads(struct cl_run_view *view, struct leave_list *list);
static void leave_classify(struct cl_run_view *view, struct leave_list *list);
static void leave_classify_one(struct cl_run_view *view, struct leave_item *item);
static int leave_object(struct leave_list *list, const char *object, struct leave_item **item);
static int leave_add(struct leave_list *list, struct leave_item **item);
static int leave_name(struct leave_list *list, const char *payload);
static int leave_named(const struct leave_list *list, const char *payload);
static void leave_source(const struct cl_run_view *view, const struct leave_item *item, char *path, size_t room);
static void leave_mark(struct leave_list *list, char kind, const char *name, const char *path);
static uint64_t leave_hash(uint64_t hash, const void *bytes, size_t size);
static void leave_fill(const struct leave_list *list, struct ol_unsent *unsent);
static const char *leave_word_text(enum leave_word word);
static void leave_list_free(struct leave_list *list);
static int leave_counted(struct ol_db *db, uint64_t mark);
static int leave_marker_clear(struct ol_db *db);
static int leave_settle(struct cl_run_view *view);
static int leave_settle_one(struct cl_run_view *view, uint64_t file, int64_t until);
static int leave_copy(struct ol_worker *worker, struct cl_run_view *view, const struct leave_list *list, char *parent, size_t parent_room, char *name, size_t name_room);
static int leave_copy_item(struct cl_run_view *view, const struct leave_item *item, struct ol_keep *keep);
static int leave_copy_file(struct ol_keep *keep, const char *path, int source, const char *sha256, int64_t modified);
static void leave_progress(void *context, uint64_t done, uint64_t total);
static int leave_forget_check(struct ol_db *db, struct cl_run_view *view);

/*
 * Counts what is only on this computer, without the network, and keeps the
 * mark of what is outside the queue for the forgetting to compare.
 */
int
cl_leave_unsent(
	struct ol_worker *worker,
	struct ol_unsent *unsent)
{
	struct leave_list list;
	struct cl_run_view view;
	int mounted;
	int error;

	error = cl_run_leave_open(worker, &view, &mounted);
	if (error != 0)
		return error;

	/* Found under the account's lock, so that no settle moves it meanwhile. */
	memset(&list, 0, sizeof(list));
	cl_account_lock(view.account);
	error = cl_account_sync_locked(view.account);
	if (error == 0)
		error = leave_walk(&view, &list);
	cl_account_unlock(view.account);
	if (error == 0)
		error = leave_counted(ol_worker_db(worker), list.mark);
	cl_run_leave_close(&view, mounted);
	if (error == 0)
		leave_fill(&list, unsent);
	leave_list_free(&list);
	if (error != 0)
		return error;

	/* Succeeded: counted. */
	return 0;
}

/*
 * Stops the account before it is taken away, or lets it go on (on 0).  EBUSY
 * while a program writes a file or files are being moved into the home, ENOSPC
 * when a closed write cannot be finished for want of room; the account then
 * goes on as before.
 */
int
cl_leave_hold(
	struct ol_worker *worker,
	int on)
{
	struct cl_run_view view;
	int error;

	if (on == 0) {
		cl_run_hold_end(worker);
		return 0;
	}

	/* No new write, then every closed one finished, then nothing sent or fetched. */
	error = cl_run_hold_begin(worker, &view);
	if (error != 0)
		return error;
	if (view.mount == NULL)
		return 0;
	error = leave_settle(&view);
	if (error != 0) {
		cl_run_hold_end(worker);
		return error;
	}
	cl_run_hold_quiet(worker);

	/* Succeeded: what is only here stays as it is. */
	return 0;
}

/*
 * Copies what has content into "<service> Not Synced <date>" in ~/Documents,
 * whole or not at all.  parent and name get the folder, both "" when there is
 * nothing to copy.  Until it succeeds the account is not forgotten.
 */
int
cl_leave_keep(
	struct ol_worker *worker,
	char *parent,
	size_t parent_room,
	char *name,
	size_t name_room)
{
	struct leave_list list;
	struct cl_run_view view;
	struct ol_db *db;
	int mounted;
	int error;

	if (parent == NULL || parent_room == 0U || name == NULL || name_room == 0U)
		return EINVAL;
	parent[0] = '\0';
	name[0] = '\0';
	error = cl_run_leave_open(worker, &view, &mounted);
	if (error != 0)
		return error;

	/* A copy cut short, by a kill too, keeps the account from being forgotten. */
	db = ol_worker_db(worker);
	error = cl_run_commit_text(db, LEAVE_KEEPING_KEY, "1");
	memset(&list, 0, sizeof(list));
	if (error == 0) {
		LEAVE_STOP("leave_keep_marked");
		cl_account_lock(view.account);
		error = cl_account_sync_locked(view.account);
		if (error == 0)
			error = leave_walk(&view, &list);
		cl_account_unlock(view.account);
	}
	if (error == 0)
		error = leave_copy(worker, &view, &list, parent, parent_room, name, name_room);
	if (error == 0) {
		LEAVE_STOP("leave_keep_finished");
		error = leave_marker_clear(db);
	}
	cl_run_leave_close(&view, mounted);
	leave_list_free(&list);
	if (error != 0) {
		parent[0] = '\0';
		name[0] = '\0';
		return error;
	}

	/* Succeeded: the content is in the home. */
	return 0;
}

/*
 * Says whether the account may be removed: EAGAIN while a copy was left
 * unfinished or something outside the queue was not counted, EBUSY while a
 * program still uses a mount left behind.  The empty directory of a mount no
 * longer there goes with it.
 */
int
cl_leave_forget(
	struct ol_worker *worker)
{
	struct cl_run_view view;
	struct ol_db *db;
	int mounted;
	int error;

	error = cl_run_leave_open(worker, &view, &mounted);
	if (error != 0)
		return error;
	db = ol_worker_db(worker);
	error = leave_forget_check(db, &view);
	cl_run_leave_close(&view, mounted);
	if (error != 0)
		return error;
	if (mounted == 0)
		cl_run_leave_remove_place(worker);
	cl_run_leave_remove_numbers(worker);
	LEAVE_STOP("leave_forget_checked");

	/* Succeeded: nothing would be lost that was not counted. */
	return 0;
}

/* Finds everything only on this computer, each thing classified.  The account is locked and in step. */
static int
leave_walk(
	struct cl_run_view *view,
	struct leave_list *list)
{
	int error;

	error = leave_walk_queue(view, list);
	if (error == 0)
		error = leave_walk_writes(view, list);
	if (error == 0)
		error = leave_walk_strays(view, list);
	if (error == 0)
		error = leave_walk_payloads(view, list);
	if (error != 0)
		return error;

	/* What each thing is, and the size of what is copied. */
	leave_classify(view, list);

	/* Succeeded: all of it. */
	return 0;
}

/* Every change of the queue. */
static int
leave_walk_queue(
	struct cl_run_view *view,
	struct leave_list *list)
{
	struct ol_change change;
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
		error = leave_change(list, &change);
		ol_change_clear(&change);
		if (error != 0)
			return error;
	}

	/* Succeeded: all taken. */
	return 0;
}

/* One change, taken into the thing it is of; one whose thing is lost stands alone. */
static int
leave_change(
	struct leave_list *list,
	const struct ol_change *change)
{
	struct leave_item *item;
	char id[CL_ID_MAX + 1U];
	int payload;
	int error;

	payload = change->payload != NULL && change->payload[0] != '\0';
	if (payload != 0) {
		error = leave_name(list, change->payload);
		if (error != 0)
			return error;
	}
	if (change->object == NULL || change->object[0] == '\0') {
		error = leave_add(list, &item);
		if (error != 0)
			return error;
		item->number = change->seq;
		if (payload != 0) {
			item->payload = strdup(change->payload);
			if (item->payload == NULL)
				return ENOMEM;
		} else {
			item->edited = 1;
		}
		return 0;
	}
	error = cl_account_decode_item_key(change->object, id, sizeof(id));
	if (error != 0)
		return error;
	error = leave_object(list, id, &item);
	if (error != 0)
		return error;
	if (payload != 0) {
		free(item->payload);
		item->payload = strdup(change->payload);
		if (item->payload == NULL)
			return ENOMEM;
	}
	error = leave_change_patch(item, change);
	if (error != 0)
		return error;

	/* Succeeded: taken. */
	return 0;
}

/* What a change does to its thing; a patch that cannot be read counts as a change of it. */
static int
leave_change_patch(
	struct leave_item *item,
	const struct ol_change *change)
{
	struct cl_edit edit;
	char *text;
	size_t length;
	int error;

	memset(&edit, 0, sizeof(edit));
	text = NULL;
	length = 0U;
	error = EINVAL;
	if (change->patch != NULL) {
		error = ol_json_write(change->patch, &text, &length);
		if (error == 0)
			error = cl_edit_read(text, length, &edit);
		free(text);
	}
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		item->edited = 1;
		return 0;
	}

	/* The kinds of change, and where it is to be in the end. */
	if (edit.op == CL_MAKE) {
		item->made = 1;
		if (edit.folder != 0)
			item->folder = 1;
	}
	if (edit.op == CL_CONTENT)
		item->edited = 1;
	if (edit.op == CL_REMOVE)
		item->removed = 1;
	if (edit.parent != NULL) {
		free(item->parent);
		item->parent = edit.parent;
		edit.parent = NULL;
	}
	if (edit.name != NULL) {
		free(item->name);
		item->name = edit.name;
		edit.name = NULL;
	}
	cl_edit_clear(&edit);

	/* Succeeded: noted. */
	return 0;
}

/* Every write not finished. */
static int
leave_walk_writes(
	struct cl_run_view *view,
	struct leave_list *list)
{
	struct leave_item *item;
	struct cl_write write;
	char key[OL_DB_KEY_MAX + 1U];
	char cursor[OL_DB_KEY_MAX + 1U];
	char path[PATH_MAX];
	char digits[24];
	const char *after;
	unsigned long long number;
	int matched;
	int made;
	int error;

	after = NULL;
	for (;;) {
		error = ol_db_next(view->account->db, "k/w/", after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		after = cursor;
		matched = sscanf(key, "k/w/%llu", &number);
		if (matched != 1 || number == 0ULL)
			continue;
		memset(&write, 0, sizeof(write));
		error = cl_store_write(view->store, number, &write);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;

		/* A write of a new thing has no version it began from. */
		made = write.base == NULL || write.base[0] == '\0';
		error = leave_object(list, write.object, &item);
		cl_write_clear(&write);
		if (error != 0)
			return error;
		item->write = number;
		if (made != 0)
			item->made = 1;
		(void)snprintf(digits, sizeof(digits), "%llu", number);
		(void)snprintf(path, sizeof(path), "%s/edit/%016llx", view->account->directory, number);
		leave_mark(list, 'w', digits, path);
	}

	/* Succeeded: all taken. */
	return 0;
}

/* Every file in edit/ without a record. */
static int
leave_walk_strays(
	struct cl_run_view *view,
	struct leave_list *list)
{
	struct leave_item *item;
	char path[PATH_MAX];
	char digits[24];
	uint64_t file;
	uint64_t size;
	size_t at;
	int error;

	at = 0U;
	for (;;) {
		error = cl_store_strays(view->store, &at, &file, &size);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		error = leave_add(list, &item);
		if (error != 0)
			return error;
		item->stray = file;
		item->number = file;
		(void)snprintf(digits, sizeof(digits), "%llu", (unsigned long long)file);
		leave_source(view, item, path, sizeof(path));
		leave_mark(list, 's', digits, path);
	}

	/* Succeeded: all taken. */
	return 0;
}

/* Every payload no change names: bytes a table lost, or one damaged, forgot. */
static int
leave_walk_payloads(
	struct cl_run_view *view,
	struct leave_list *list)
{
	struct leave_item *item;
	struct dirent *entry;
	struct stat status;
	char folder[PATH_MAX];
	char path[PATH_MAX];
	DIR *directory;
	uint64_t found;
	int written;
	int differs;
	int named;
	int result;
	int error;

	written = snprintf(folder, sizeof(folder), "%s/payload", view->account->directory);
	if (written < 0 || (size_t)written >= sizeof(folder))
		return ENAMETOOLONG;
	directory = opendir(folder);
	if (directory == NULL) {
		if (errno == ENOENT)
			return 0;
		return errno;
	}

	/* Each regular file a change does not name. */
	error = 0;
	found = 0U;
	while (error == 0) {
		errno = 0;
		entry = readdir(directory);
		if (entry == NULL) {
			error = errno;
			break;
		}
		differs = strcmp(entry->d_name, ".");
		if (differs == 0)
			continue;
		differs = strcmp(entry->d_name, "..");
		if (differs == 0)
			continue;
		named = leave_named(list, entry->d_name);
		if (named != 0)
			continue;
		written = snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
		if (written < 0 || (size_t)written >= sizeof(path)) {
			error = ENAMETOOLONG;
			break;
		}
		/* A sender may take away the payload of a change just sent meanwhile. */
		result = lstat(path, &status);
		if (result != 0 && errno == ENOENT)
			continue;
		if (result != 0) {
			error = errno;
			break;
		}
		if (!S_ISREG(status.st_mode))
			continue;
		error = leave_add(list, &item);
		if (error != 0)
			break;
		found++;
		item->number = found;
		item->payload = strdup(entry->d_name);
		if (item->payload == NULL) {
			error = ENOMEM;
			break;
		}
		leave_mark(list, 'p', entry->d_name, path);
	}
	(void)closedir(directory);
	if (error != 0)
		return error;

	/* Succeeded: all taken. */
	return 0;
}

/* What each thing is, and the sizes of what is copied added up. */
static void
leave_classify(
	struct cl_run_view *view,
	struct leave_list *list)
{
	struct leave_item *item;
	struct stat status;
	char path[PATH_MAX];
	size_t at;
	int result;

	for (at = 0U; at < list->count; at++) {
		item = &list->items[at];
		leave_classify_one(view, item);
		if (item->copied == 0 || item->folder != 0)
			continue;
		leave_source(view, item, path, sizeof(path));
		if (path[0] == '\0')
			continue;
		result = stat(path, &status);
		if (result == 0)
			list->bytes += (uint64_t)status.st_size;
	}
}

/* The word of one thing, and whether keeping copies it. */
static void
leave_classify_one(
	struct cl_run_view *view,
	struct leave_item *item)
{
	const char *parent;
	const char *name;
	int lost;
	int differs;
	int error;

	/* Removed, with no newer bytes: nothing to copy. */
	item->word = LEAVE_CHANGED;
	item->copied = 0;
	if (item->removed != 0 && item->write == 0U) {
		item->word = LEAVE_REMOVED;
		return;
	}

	/* A thing the service has not, or bytes that belong to none. */
	lost = item->object == NULL && (item->stray != 0U || item->payload != NULL);
	if (item->made != 0 || lost != 0) {
		item->word = LEAVE_NEW;
		item->copied = 1;
		return;
	}
	if (item->payload != NULL || item->write != 0U) {
		item->copied = 1;
		return;
	}
	if (item->edited != 0 || item->object == NULL)
		return;

	/* Only its place or its name: told apart by where the service has it. */
	if (item->parent == NULL && item->name == NULL)
		return;
	parent = NULL;
	name = NULL;
	error = cl_tree_service_at(view->account->tree, item->object, &parent, &name);
	differs = 1;
	if (error == 0 && parent != NULL && item->parent != NULL)
		differs = strcmp(parent, item->parent);
	if (item->parent == NULL)
		differs = 0;
	item->word = LEAVE_RENAMED;
	if (differs != 0)
		item->word = LEAVE_MOVED;
}

/* The item of an object, added the first time. */
static int
leave_object(
	struct leave_list *list,
	const char *object,
	struct leave_item **item)
{
	size_t at;
	int differs;
	int error;

	for (at = 0U; at < list->count; at++) {
		if (list->items[at].object == NULL)
			continue;
		differs = strcmp(list->items[at].object, object);
		if (differs == 0) {
			*item = &list->items[at];
			return 0;
		}
	}
	error = leave_add(list, item);
	if (error != 0)
		return error;
	(*item)->object = strdup(object);
	if ((*item)->object == NULL)
		return ENOMEM;

	/* Succeeded: added. */
	return 0;
}

/* A new, empty item at the end of the list. */
static int
leave_add(
	struct leave_list *list,
	struct leave_item **item)
{
	struct leave_item *grown;
	size_t room;

	if (list->count == list->room) {
		room = list->room == 0U ? 16U : list->room * 2U;
		grown = realloc(list->items, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		list->items = grown;
		list->room = room;
	}
	*item = &list->items[list->count];
	memset(*item, 0, sizeof(**item));
	list->count++;

	/* Succeeded: room for one. */
	return 0;
}

/* Notes a payload a change names. */
static int
leave_name(
	struct leave_list *list,
	const char *payload)
{
	char **grown;
	char *copy;
	size_t room;

	if (list->named_count == list->named_room) {
		room = list->named_room == 0U ? 16U : list->named_room * 2U;
		grown = realloc(list->named, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		list->named = grown;
		list->named_room = room;
	}
	copy = strdup(payload);
	if (copy == NULL)
		return ENOMEM;
	list->named[list->named_count] = copy;
	list->named_count++;

	/* Succeeded: noted. */
	return 0;
}

/* Whether a change names a payload. */
static int
leave_named(
	const struct leave_list *list,
	const char *payload)
{
	size_t at;
	int differs;

	for (at = 0U; at < list->named_count; at++) {
		differs = strcmp(list->named[at], payload);
		if (differs == 0)
			return 1;
	}
	return 0;
}

/* The store's file of a thing's newest bytes, or "". */
static void
leave_source(
	const struct cl_run_view *view,
	const struct leave_item *item,
	char *path,
	size_t room)
{
	uint64_t file;

	path[0] = '\0';
	file = item->write;
	if (item->stray != 0U)
		file = item->stray;
	if (file != 0U)
		(void)snprintf(path, room, "%s/edit/%016llx", view->account->directory, (unsigned long long)file);
	else if (item->payload != NULL)
		(void)snprintf(path, room, "%s/payload/%s", view->account->directory, item->payload);
}

/*
 * Adds one file outside the queue to the mark: its kind, name, size and time.
 * The mark does not depend on the order, and is 0 only when nothing was added.
 */
static void
leave_mark(
	struct leave_list *list,
	char kind,
	const char *name,
	const char *path)
{
	struct stat status;
	uint64_t values[3];
	uint64_t hash;
	int result;

	memset(values, 0, sizeof(values));
	result = lstat(path, &status);
	if (result == 0) {
		values[0] = (uint64_t)status.st_size;
		values[1] = (uint64_t)status.st_mtim.tv_sec;
		values[2] = (uint64_t)status.st_mtim.tv_nsec;
	}
	hash = leave_hash(LEAVE_HASH_START, &kind, sizeof(kind));
	hash = leave_hash(hash, name, strlen(name) + 1U);
	hash = leave_hash(hash, values, sizeof(values));
	list->mark += hash;
	if (list->mark == 0U)
		list->mark = 1U;
}

/* FNV-1a over size bytes. */
static uint64_t
leave_hash(
	uint64_t hash,
	const void *bytes,
	size_t size)
{
	const unsigned char *at;
	size_t i;

	at = bytes;
	for (i = 0U; i < size; i++) {
		hash ^= at[i];
		hash *= LEAVE_HASH_FACTOR;
	}
	return hash;
}

/* The counts by word, as the daemon's answer wants them. */
static void
leave_fill(
	const struct leave_list *list,
	struct ol_unsent *unsent)
{
	const struct leave_item *item;
	const char *word;
	size_t room;
	size_t at;
	size_t row;
	int differs;

	room = sizeof(unsent->items) / sizeof(unsent->items[0]);
	for (at = 0U; at < list->count; at++) {
		item = &list->items[at];
		word = leave_word_text(item->word);
		for (row = 0U; row < unsent->count; row++) {
			differs = strcmp(unsent->items[row].word, word);
			if (differs == 0 && unsent->items[row].copy == item->copied)
				break;
		}
		if (row == unsent->count) {
			if (row == room)
				continue;
			(void)snprintf(unsent->items[row].word, sizeof(unsent->items[row].word), "%s", word);
			unsent->items[row].copy = item->copied;
			unsent->items[row].count = 0U;
			unsent->count++;
		}
		unsent->items[row].count++;
	}
	unsent->bytes = list->bytes;
	unsent->mark = list->mark;
}

/* The word of the answer. */
static const char *
leave_word_text(
	enum leave_word word)
{
	static const char *const words[] = { "new", "changed", "renamed", "moved", "removed" };

	return words[word];
}

/* Frees what a walk found. */
static void
leave_list_free(
	struct leave_list *list)
{
	struct leave_item *item;
	size_t at;

	for (at = 0U; at < list->count; at++) {
		item = &list->items[at];
		free(item->object);
		free(item->payload);
		free(item->parent);
		free(item->name);
	}
	free(list->items);
	for (at = 0U; at < list->named_count; at++)
		free(list->named[at]);
	free(list->named);
	memset(list, 0, sizeof(*list));
}

/* Keeps the mark of a count, and takes back the note of an unfinished copy: the user has seen the question anew. */
static int
leave_counted(
	struct ol_db *db,
	uint64_t mark)
{
	struct ol_batch *batch;
	char text[24];
	int error;

	(void)snprintf(text, sizeof(text), "%016llx", (unsigned long long)mark);
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_put(batch, LEAVE_COUNTED_KEY, text, strlen(text));
	if (error == 0)
		error = ol_batch_delete(batch, LEAVE_KEEPING_KEY);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: kept. */
	return 0;
}

/* Takes back the note of a copy under way, once it is finished. */
static int
leave_marker_clear(
	struct ol_db *db)
{
	struct ol_batch *batch;
	int error;

	batch = NULL;
	error = ol_batch_new(&batch);
	if (error != 0)
		return error;
	error = ol_batch_delete(batch, LEAVE_KEEPING_KEY);
	if (error == 0)
		error = ol_db_commit(db, batch);
	ol_batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: finished. */
	return 0;
}

/*
 * Finishes every write a program closed.  EBUSY when one is still open, or
 * when it all takes too long; ENOSPC when there is no room.  A write that
 * cannot be finished for another reason stays, and is counted as it is.
 */
static int
leave_settle(
	struct cl_run_view *view)
{
	char key[OL_DB_KEY_MAX + 1U];
	char cursor[OL_DB_KEY_MAX + 1U];
	const char *after;
	unsigned long long number;
	int64_t until;
	int matched;
	int error;

	until = ol_clock_ms() + LEAVE_SETTLE_MS;
	after = NULL;
	for (;;) {
		error = ol_db_next(view->account->db, "k/w/", after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(cursor, sizeof(cursor), "%s", key);
		after = cursor;
		matched = sscanf(key, "k/w/%llu", &number);
		if (matched != 1 || number == 0ULL)
			continue;
		error = leave_settle_one(view, number, until);
		if (error != 0)
			return error;
	}

	/* Succeeded: every closed write is a change, or stays as counted. */
	return 0;
}

/* Finishes one write, waiting a moment for a file just closed to be let go. */
static int
leave_settle_one(
	struct cl_run_view *view,
	uint64_t file,
	int64_t until)
{
	struct timespec step;
	int64_t open_until;
	int64_t now;
	int error;

	step.tv_sec = 0;
	step.tv_nsec = LEAVE_OPEN_STEP_NS;
	open_until = ol_clock_ms() + LEAVE_OPEN_WAIT_MS;
	for (;;) {
		error = cl_mount_settle(view->mount, file);
		if (error != EBUSY)
			break;
		now = ol_clock_ms();
		if (now >= open_until)
			return EBUSY;
		(void)nanosleep(&step, NULL);
	}
	if (error == ENOSPC || error == EDQUOT)
		return ENOSPC;
	now = ol_clock_ms();
	if (now >= until)
		return EBUSY;

	/* Succeeded: finished, or left as it is. */
	return 0;
}

/* Copies every thing with content into one folder of ~/Documents. */
static int
leave_copy(
	struct ol_worker *worker,
	struct cl_run_view *view,
	const struct leave_list *list,
	char *parent,
	size_t parent_room,
	char *name,
	size_t name_room)
{
	struct ol_keep *keep;
	struct tm local;
	char folder[NAME_MAX + 1U];
	char date[16];
	const char *home;
	struct tm *broken;
	time_t now;
	size_t copies;
	size_t length;
	size_t at;
	int written;
	int status;
	int error;

	/* Nothing to copy makes no folder. */
	copies = 0U;
	for (at = 0U; at < list->count; at++) {
		if (list->items[at].copied != 0)
			copies++;
	}
	if (copies == 0U)
		return 0;

	/* ~/Documents, and the folder's name with today's date. */
	home = getenv("HOME");
	if (home == NULL || home[0] != '/')
		return EINVAL;
	written = snprintf(parent, parent_room, "%s/Documents", home);
	if (written < 0 || (size_t)written >= parent_room)
		return ENAMETOOLONG;
	status = mkdir(parent, 0700);
	if (status != 0 && errno != EEXIST)
		return errno;
	ol_keep_sweep(parent);
	now = time(NULL);
	broken = localtime_r(&now, &local);
	if (broken == NULL)
		return EINVAL;
	length = strftime(date, sizeof(date), "%Y-%m-%d", &local);
	if (length == 0U)
		return EINVAL;
	cl_run_kept_name(view, date, folder, sizeof(folder));

	/* Every one into a hidden tree, which gets the name only when whole. */
	keep = NULL;
	error = ol_keep_open(parent, folder, list->bytes, ol_worker_cancel(worker), &keep);
	if (error != 0)
		return error;
	ol_keep_set_progress(keep, leave_progress, worker);
	for (at = 0U; at < list->count && error == 0; at++) {
		if (list->items[at].copied == 0)
			continue;
		error = leave_copy_item(view, &list->items[at], keep);
		if (error == 0)
			LEAVE_STOP("leave_keep_file");
	}
	if (error == 0)
		error = ol_keep_finish(keep, name, name_room);
	if (error != 0) {
		ol_keep_abort(keep);
		return error;
	}

	/* Succeeded: the folder is there. */
	return 0;
}

/*
 * One thing into the copy: the newest bytes of an object where its folder shows
 * it, or bytes that belong to none under the name of a lost file.
 */
static int
leave_copy_item(
	struct cl_run_view *view,
	const struct leave_item *item,
	struct ol_keep *keep)
{
	struct cl_local_content content;
	char path[PATH_MAX];
	const char *relative;
	const char *hash;
	int has_bytes;
	int descriptor;
	int written;
	int error;

	/* Where its bytes are and where it goes; opened under the lock, so that they stay. */
	memset(&content, 0, sizeof(content));
	content.modified = -1;
	descriptor = -1;
	error = 0;
	cl_account_lock(view->account);
	if (item->object != NULL) {
		error = cl_local_content(view, item->object, &content);
	} else {
		leave_source(view, item, content.source, sizeof(content.source));
		cl_run_unnamed_name(item->number, content.name, sizeof(content.name));
	}
	has_bytes = item->write != 0U || item->payload != NULL || item->stray != 0U;
	if (error == 0 && content.directory == 0 && content.source[0] == '\0' && has_bytes != 0)
		error = EAGAIN;
	if (error == 0 && content.directory == 0 && content.source[0] != '\0') {
		descriptor = open(content.source, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
		if (descriptor < 0)
			error = errno;
	}
	cl_account_unlock(view->account);
	if (error != 0)
		return error;

	/* Its path below the kept folder. */
	written = snprintf(path, sizeof(path), "%s/%s", content.folder, content.name);
	if (written < 0 || (size_t)written >= sizeof(path)) {
		if (descriptor >= 0)
			(void)close(descriptor);
		return ENAMETOOLONG;
	}
	relative = path;
	while (relative[0] == '/')
		relative++;

	/* A folder, a file's bytes, or a new file with none yet. */
	if (content.directory != 0) {
		error = ol_keep_directory(keep, relative);
	} else if (descriptor < 0) {
		error = ol_keep_bytes(keep, relative, "", 0U);
	} else {
		hash = NULL;
		if (content.sha256[0] != '\0')
			hash = content.sha256;
		error = leave_copy_file(keep, relative, descriptor, hash, content.modified);
		(void)close(descriptor);
	}
	if (error != 0)
		return error;

	/* Succeeded: staged. */
	return 0;
}

/* The bytes of an open file into the copy, with the time they were changed. */
static int
leave_copy_file(
	struct ol_keep *keep,
	const char *path,
	int source,
	const char *sha256,
	int64_t modified)
{
	struct stat status;
	int result;
	int error;

	result = fstat(source, &status);
	if (result != 0)
		return errno;
	if (modified < 0)
		modified = (int64_t)status.st_mtim.tv_sec;
	error = ol_keep_file(keep, path, source, (uint64_t)status.st_size, sha256, modified);
	if (error != 0)
		return error;

	/* Succeeded: copied. */
	return 0;
}

/* The copy's progress is the daemon's. */
static void
leave_progress(
	void *context,
	uint64_t done,
	uint64_t total)
{
	ol_worker_progress(context, (int64_t)done, (int64_t)total);
}

/* EAGAIN while a copy is unfinished, or what is outside the queue differs from the last count. */
static int
leave_forget_check(
	struct ol_db *db,
	struct cl_run_view *view)
{
	struct leave_list list;
	char text[24];
	void *value;
	size_t length;
	int differs;
	int error;

	value = NULL;
	length = 0U;
	error = ol_db_get(db, LEAVE_KEEPING_KEY, &value, &length);
	free(value);
	if (error == 0)
		return EAGAIN;
	if (error != ENOENT)
		return error;

	/* What is outside the queue now. */
	memset(&list, 0, sizeof(list));
	cl_account_lock(view->account);
	error = cl_account_sync_locked(view->account);
	if (error == 0)
		error = leave_walk(view, &list);
	cl_account_unlock(view->account);
	(void)snprintf(text, sizeof(text), "%016llx", (unsigned long long)list.mark);
	differs = list.mark != 0U;
	leave_list_free(&list);
	if (error != 0)
		return error;
	if (differs == 0)
		return 0;

	/* Anything there was to be counted as it is now. */
	value = NULL;
	length = 0U;
	error = ol_db_get(db, LEAVE_COUNTED_KEY, &value, &length);
	if (error == ENOENT)
		return EAGAIN;
	if (error != 0)
		return error;
	differs = strcmp(value, text);
	free(value);
	if (differs != 0)
		return EAGAIN;

	/* Succeeded: counted as it is. */
	return 0;
}
