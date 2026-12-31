/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The files not synced, moved into the home or dropped (local.h).
 *
 * A row's key names one object, or one file that lost its record.  A folder
 * the service has not stands for everything waiting inside it.  What is moved
 * is the newest content of each: the write not finished, else the payload of
 * the last change that has one.
 *
 * The order keeps the content in at least one place at every moment: under the
 * account's lock the content is found and marked; without the lock it is put
 * in the home and read back; under the lock again, only when the marks have
 * not changed, the changes are discarded from the last to the first and the
 * write dropped.  When the disk has no room for a copy, the store's file is
 * given a second name in the home, and the store's names are all taken away.
 */

#include "userland/desktop/cloudsync/local.h"

#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/digest.h"
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/mount.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/run.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/tls.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* How often a move starts over when the content changes under it, and how many names a file in the home may take. */
#define LOCAL_TRIES		3
#define LOCAL_NAMES		99
#define LOCAL_BLOCK		65536U

/* How long a drop, which the daemon's main thread does, waits for an OPEN at work. */
#define LOCAL_OPEN_WAIT_MS	500

#ifdef CL_STORE_TEST_HOOKS
extern void cl_store_test_stop_hook(const char *tag);
extern ssize_t cl_store_test_write(int fd, const void *buf, size_t count);
#define LOCAL_STOP(tag)		cl_store_test_stop_hook(tag)
#define local_sys_write		cl_store_test_write
#else
#define LOCAL_STOP(tag)		((void)0)
#define local_sys_write		write
#endif

/* What the content of one thing was when it was found. */
struct local_marks {
	uint64_t changes;		/* how many the queue holds of it */
	uint64_t last;			/* the last one's number */
	uint64_t touched;
	uint64_t write;			/* the write's file; 0: none */
	uint64_t inode;			/* of the bytes' file */
	uint64_t size;
	int64_t seconds;
	int64_t nanoseconds;
};

/* One thing to move or drop. */
struct local_item {
	char *object;			/* NULL for a file that lost its record */
	uint64_t lost;			/* the change that lost its object; 0: none */
	uint64_t stray;			/* bytes without a record; 0: none */
	char *folder;			/* where it goes, the root and its folders */
	char *name;
	char *source;			/* the store's file of its content; NULL: none */
	char *sha256;			/* of a payload; NULL: not known */
	char *placed;			/* where it is in the home; NULL: not put there */
	int64_t modified;		/* -1: the source's */
	struct local_marks marks;
	int directory;			/* a folder the service has not: made in the home */
	int made;			/* this move gave that name */
	int linked;			/* that name is a second one of the store's file */
	int discarded;			/* the change or the write that held its content is gone */
	uint64_t placed_inode;		/* what was put there: only that is ever taken back */
	int64_t placed_seconds;
	int64_t placed_nanoseconds;
	uint64_t placed_size;
};

/* Everything one request is about. */
struct local_set {
	struct local_item *items;
	size_t count;
	size_t room;
};

/* What the queue holds of one object. */
struct local_changes {
	uint64_t *seqs;
	size_t count;
	size_t room;
	uint64_t touched;		/* the last one's */
	char *payload;			/* the last payload's name, or NULL */
	char *sha256;			/* its hash, or NULL */
	char *parent;			/* the last parent and name a change gives, or NULL */
	char *name;
	int64_t modified;		/* of the last payload; -1: none */
	int directory;			/* a folder to be made */
};

static int local_move(struct cl_run_view *run, const char *key, char *path, size_t room, unsigned *count);
static int local_key(const char *key, char *section, uint64_t *number);
static int local_gather(struct cl_run_view *run, char section, uint64_t number, const char *root, const char *unnamed, struct local_set *set);
static int local_gather_lost(struct cl_run_view *run, const struct ol_change *change, const char *root, const char *unnamed, struct local_set *set);
static int local_gather_stray(struct cl_run_view *run, uint64_t number, const char *root, const char *unnamed, struct local_set *set);
static int local_gather_object(struct cl_run_view *run, const char *object, const char *root, struct local_set *set);
static int local_gather_below(struct cl_run_view *run, const char *head, const char *root, struct local_set *set);
static int local_below(struct cl_run_view *run, const char *object, const char *head, const char *root, struct local_set *set);
static int local_add(struct cl_run_view *run, const char *object, const char *root, struct local_set *set);
static int local_changes(struct cl_run_view *run, const char *object, struct local_changes *changes);
static int local_change_one(const struct ol_change *change, struct local_changes *changes);
static void local_changes_clear(struct local_changes *changes);
static int local_source_write(struct cl_run_view *run, const struct cl_write *write, struct local_item *item);
static int local_source_payload(struct cl_run_view *run, const char *payload, const char *sha256, struct local_item *item);
static int local_place(struct cl_run_view *run, const char *parent, const char *name, const char *root, struct local_item *item);
static int local_item_new(struct local_set *set, struct local_item **item);
static int local_has(const struct local_set *set, const char *object);
static int local_marks(struct local_item *item);
static int local_same(const struct local_set *before, const struct local_set *after);
static int local_copy(struct local_set *set, unsigned *count);
static int local_copy_item(struct local_item *item);
static int local_put(const char *folder, const char *name, int source, uint64_t size, const char *sha256, int64_t modified, struct ol_cancel *cancel, char *path, size_t room, int *made, struct stat *there);
static int local_link(const char *source, const char *folder, const char *name, int descriptor, uint64_t size, char *path, size_t room, int *made);
static int local_name_path(const char *folder, const char *name, unsigned number, char *path, size_t room);
static int local_same_file(const char *path, uint64_t size, const char *sha256);
static int local_digest(int source, uint64_t size, struct ol_cancel *cancel, int copy, char sha256[65]);
static int local_folders(const char *path);
static int local_sync_folder(const char *path);
static void local_unput(struct local_set *set, int every);
static int local_discard(struct cl_run_view *run, struct local_set *set);
static int local_discard_item(struct cl_run_view *run, struct local_item *item);
static void local_forget(struct cl_run_view *run, const struct local_item *item);
static int local_depth_compare(const void *left, const void *right);
static void local_set_free(struct local_set *set);

/*
 * Puts the bytes of source under folder, made with its parents, by a name that
 * is free: whole, on the disk and read back the same, or not at all.  A file
 * there already with the same bytes is taken as this one.  path gets its name.
 */
int
cl_local_put(
	const char *folder,
	const char *name,
	int source,
	uint64_t size,
	const char *sha256,
	int64_t modified,
	struct ol_cancel *cancel,
	char *path,
	size_t room)
{
	struct stat there;
	int made;
	int error;

	if (folder == NULL || name == NULL || source < 0 || path == NULL || room == 0U)
		return EINVAL;
	error = local_put(folder, name, source, size, sha256, modified, cancel, path, room, &made, &there);
	return error;
}

/*
 * Moves a row's content into "<service> moved files" in the home, in the shape
 * of its folders from the top, and then gives up its changes.  path gets that
 * folder, count the files moved.  EBUSY while a program writes one, when the
 * content keeps changing, or while the account is being taken away.  Takes the
 * account's lock; not on the main thread.
 */
int
cl_local_move(
	struct cl_run_view *run,
	const char *key,
	char *path,
	size_t room,
	unsigned *count)
{
	int error;

	if (run == NULL || key == NULL || path == NULL || count == NULL)
		return EINVAL;
	*count = 0U;

	/* The account is not taken away under the move, nor moved from while it is. */
	error = cl_run_move_begin(run);
	if (error != 0)
		return error;
	error = local_move(run, key, path, room, count);
	cl_run_move_end(run);
	if (error != 0)
		return error;

	/* Succeeded: moved. */
	return 0;
}

/*
 * The newest content of one object, as a move would take it: the write not
 * finished, else the last payload, and where it goes from the top.  EBUSY
 * while a program writes it.  Called with the account locked.
 */
int
cl_local_content(
	struct cl_run_view *run,
	const char *object,
	struct cl_local_content *content)
{
	struct local_set set;
	const struct local_item *item;
	int error;

	if (run == NULL || object == NULL || content == NULL)
		return EINVAL;
	memset(content, 0, sizeof(*content));
	memset(&set, 0, sizeof(set));
	error = local_add(run, object, "", &set);
	if (error != 0) {
		local_set_free(&set);
		return error;
	}

	/* The one item found, its strings copied out. */
	item = &set.items[0];
	if (item->source != NULL)
		(void)snprintf(content->source, sizeof(content->source), "%s", item->source);
	if (item->sha256 != NULL)
		(void)snprintf(content->sha256, sizeof(content->sha256), "%s", item->sha256);
	(void)snprintf(content->folder, sizeof(content->folder), "%s", item->folder);
	(void)snprintf(content->name, sizeof(content->name), "%s", item->name);
	content->modified = item->modified;
	content->directory = item->directory;
	local_set_free(&set);

	/* Succeeded: found. */
	return 0;
}

/* The move itself (cl_local_move). */
static int
local_move(
	struct cl_run_view *run,
	const char *key,
	char *path,
	size_t room,
	unsigned *count)
{
	struct local_set set;
	struct local_set again;
	char unnamed[NAME_MAX + 1U];
	char section;
	uint64_t number;
	unsigned moved;
	size_t at;
	int content;
	int stale;
	int tries;
	int same;
	int error;

	error = local_key(key, &section, &number);
	if (error != 0)
		return error;
	error = cl_run_local_names(run, number, path, room, unnamed, sizeof(unnamed));
	if (error != 0)
		return error;

	/* Found, copied without the lock, found again the same, then given up. */
	error = EAGAIN;
	moved = 0U;
	for (tries = 0; tries < LOCAL_TRIES && error == EAGAIN; tries++) {
		memset(&set, 0, sizeof(set));
		memset(&again, 0, sizeof(again));
		cl_account_lock(run->account);
		error = cl_account_sync_locked(run->account);
		if (error == 0)
			error = local_gather(run, section, number, path, unnamed, &set);
		cl_account_unlock(run->account);
		content = 0;
		for (at = 0; error == 0 && at < set.count; at++) {
			if (set.items[at].source != NULL || set.items[at].directory != 0)
				content = 1;
		}
		if (error == 0 && content == 0)
			error = EINVAL;
		moved = 0U;
		if (error == 0)
			error = local_copy(&set, &moved);

		/* Changed meanwhile: what was put there goes, and it starts over.  No write is opened until it is given up. */
		(void)cl_mount_choose(run->mount, -1);
		cl_account_lock(run->account);
		if (error == 0)
			error = cl_account_sync_locked(run->account);
		if (error == 0) {
			error = local_gather(run, section, number, path, unnamed, &again);
			if (error == ENOENT)
				error = EAGAIN;
		}
		if (error == 0) {
			same = local_same(&set, &again);
			if (same == 0)
				error = EAGAIN;
		}
		stale = error == EAGAIN || error == EBUSY;
		if (error == 0)
			error = local_discard(run, &set);
		if (error != 0)
			local_unput(&set, stale);
		(void)cl_account_sync_locked(run->account);
		cl_account_unlock(run->account);
		cl_mount_chosen(run->mount);
		local_set_free(&set);
		local_set_free(&again);
	}
	if (error == EAGAIN)
		error = EBUSY;
	cl_account_wake_senders(run->account);
	if (error != 0)
		return error;
	*count = moved;

	/* Succeeded: moved. */
	return 0;
}

/*
 * Gives up a row's waiting changes and writes; the service's version, when it
 * has one, shows again.  EBUSY while a program writes one or a change is being
 * sent.  Takes the account's lock.
 */
int
cl_local_drop(
	struct cl_run_view *run,
	const char *key)
{
	struct local_set set;
	char section;
	uint64_t number;
	int error;

	if (run == NULL || key == NULL)
		return EINVAL;
	error = local_key(key, &section, &number);
	if (error != 0)
		return error;
	error = cl_mount_choose(run->mount, LOCAL_OPEN_WAIT_MS);
	if (error != 0)
		return error;
	memset(&set, 0, sizeof(set));
	cl_account_lock(run->account);
	error = cl_account_sync_locked(run->account);
	if (error == 0)
		error = local_gather(run, section, number, "", "", &set);
	if (error == 0)
		error = local_discard(run, &set);
	(void)cl_account_sync_locked(run->account);
	cl_account_unlock(run->account);
	cl_mount_chosen(run->mount);
	local_set_free(&set);
	cl_account_wake_senders(run->account);
	return error;
}

/* "q:N" or "w:N"; EINVAL for a download ("f:N") or anything else. */
static int
local_key(
	const char *key,
	char *section,
	uint64_t *number)
{
	unsigned long long value;
	int matched;
	char letter;

	letter = key[0];
	if (letter != 'q' && letter != 'w')
		return EINVAL;
	matched = sscanf(key + 1, ":%llu", &value);
	if (matched != 1 || value == 0ULL)
		return EINVAL;
	*section = letter;
	*number = value;

	/* Succeeded: the row. */
	return 0;
}

/* What the key names, with the content of each; ENOENT when it is gone.  The account is locked. */
static int
local_gather(
	struct cl_run_view *run,
	char section,
	uint64_t number,
	const char *root,
	const char *unnamed,
	struct local_set *set)
{
	struct ol_change change;
	struct cl_write write;
	int lost;
	int error;

	if (section == 'q') {
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(run->queue, NULL, number - 1U, &change);
		if (error != 0)
			return error;
		if (change.seq != number) {
			ol_change_clear(&change);
			return ENOENT;
		}
		lost = change.object == NULL || change.object[0] == '\0';
		if (lost != 0)
			error = local_gather_lost(run, &change, root, unnamed, set);
		else
			error = local_gather_object(run, change.object, root, set);
		ol_change_clear(&change);
		return error;
	}

	/* A write, or bytes without a record. */
	memset(&write, 0, sizeof(write));
	error = cl_store_write(run->store, number, &write);
	if (error == ENOENT) {
		error = local_gather_stray(run, number, root, unnamed, set);
		return error;
	}
	if (error != 0)
		return error;
	error = local_gather_object(run, write.object, root, set);
	cl_write_clear(&write);
	return error;
}

/* A change whose object was lost: its payload alone, under a name that says so. */
static int
local_gather_lost(
	struct cl_run_view *run,
	const struct ol_change *change,
	const char *root,
	const char *unnamed,
	struct local_set *set)
{
	struct local_item *item;
	int error;

	error = local_item_new(set, &item);
	if (error != 0)
		return error;
	item->lost = change->seq;
	item->marks.changes = 1U;
	item->marks.last = change->seq;
	item->marks.touched = change->touched;
	item->folder = strdup(root);
	item->name = strdup(unnamed);
	if (item->folder == NULL || item->name == NULL)
		return ENOMEM;
	if (change->payload == NULL || change->payload[0] == '\0')
		return 0;
	error = local_source_payload(run, change->payload, change->payload_hash, item);
	if (error == 0)
		error = local_marks(item);
	return error;
}

/* Bytes in edit/ without a record; ENOENT when there are none of the number. */
static int
local_gather_stray(
	struct cl_run_view *run,
	uint64_t number,
	const char *root,
	const char *unnamed,
	struct local_set *set)
{
	struct local_item *item;
	char path[PATH_MAX];
	uint64_t file;
	uint64_t size;
	size_t at;
	int written;
	int error;

	at = 0U;
	for (;;) {
		error = cl_store_strays(run->store, &at, &file, &size);
		if (error != 0)
			return error;
		if (file == number)
			break;
	}
	error = local_item_new(set, &item);
	if (error != 0)
		return error;
	item->stray = number;
	written = snprintf(path, sizeof(path), "%s/edit/%016llx", run->account->directory, (unsigned long long)number);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	item->source = strdup(path);
	item->folder = strdup(root);
	item->name = strdup(unnamed);
	if (item->source == NULL || item->folder == NULL || item->name == NULL)
		return ENOMEM;
	error = local_marks(item);
	return error;
}

/*
 * One object, and, for a folder the service has not, everything waiting inside
 * it.  The queue names a thing of the service by its item's key, the tree and
 * the store by its id: an item here has the id.
 */
static int
local_gather_object(
	struct cl_run_view *run,
	const char *object,
	const char *root,
	struct local_set *set)
{
	char id[CL_ID_MAX + 1U];
	int error;

	error = cl_account_decode_item_key(object, id, sizeof(id));
	if (error != 0)
		return error;
	error = local_add(run, id, root, set);
	if (error != 0 || set->items[0].directory == 0)
		return error;
	error = local_gather_below(run, set->items[0].object, root, set);
	return error;
}

/* Every object of a change or a write inside the head folder. */
static int
local_gather_below(
	struct cl_run_view *run,
	const char *head,
	const char *root,
	struct local_set *set)
{
	struct ol_change change;
	struct cl_write write;
	char key[OL_DB_KEY_MAX + 1U];
	char cursor[OL_DB_KEY_MAX + 1U];
	unsigned long long number;
	uint64_t after;
	int has_cursor;
	int matched;
	int error;

	/* The changes' objects. */
	after = 0U;
	for (;;) {
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(run->queue, NULL, after, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		after = change.seq;
		error = 0;
		if (change.object != NULL)
			error = local_below(run, change.object, head, root, set);
		ol_change_clear(&change);
		if (error != 0)
			return error;
	}

	/* The writes' objects. */
	has_cursor = 0;
	for (;;) {
		error = ol_db_next(run->account->db, "k/w/", has_cursor != 0 ? cursor : NULL, key, sizeof(key));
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
		error = cl_store_write(run->store, number, &write);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;
		error = local_below(run, write.object, head, root, set);
		cl_write_clear(&write);
		if (error != 0)
			return error;
	}

	/* Succeeded: all of it. */
	return 0;
}

/* Adds an object when it is inside the head folder and not there yet. */
static int
local_below(
	struct cl_run_view *run,
	const char *object,
	const char *head,
	const char *root,
	struct local_set *set)
{
	char id[CL_ID_MAX + 1U];
	int there;
	int below;
	int differs;
	int error;

	error = cl_account_decode_item_key(object, id, sizeof(id));
	if (error != 0)
		return error;
	differs = strcmp(id, head);
	if (id[0] == '\0' || differs == 0)
		return 0;
	there = local_has(set, id);
	if (there != 0)
		return 0;
	below = cl_tree_below(run->account->tree, id, head);
	if (below != 1)
		return 0;
	error = local_add(run, id, root, set);
	return error;
}

/*
 * One object: its changes, its write and where its content and its place are.
 * EBUSY while a program writes it.
 */
static int
local_add(
	struct cl_run_view *run,
	const char *object,
	const char *root,
	struct local_set *set)
{
	struct local_changes changes;
	struct local_item *item;
	struct cl_write write;
	struct cl_seen seen;
	const char *parent;
	const char *name;
	int writing;
	int open;
	int unused;
	int failure;
	int error;

	error = local_item_new(set, &item);
	if (error != 0)
		return error;
	item->object = strdup(object);
	if (item->object == NULL)
		return ENOMEM;
	error = local_changes(run, item->object, &changes);
	if (error != 0)
		return error;
	item->marks.changes = changes.count;
	item->marks.touched = changes.touched;
	if (changes.count != 0U)
		item->marks.last = changes.seqs[changes.count - 1U];
	item->directory = changes.directory;

	/* The write is newer than every change. */
	writing = 0;
	memset(&write, 0, sizeof(write));
	error = cl_store_write_of(run->store, item->object, &write);
	if (error == 0) {
		writing = 1;
		cl_mount_write_state(run->mount, write.file, &open, &failure);

		/* A file emptied by an OPEN no program had says nothing: it is settled first. */
		unused = cl_mount_settle_unused(run->mount, write.file);
		if (open != 0 || unused != 0)
			error = EBUSY;
		else
			error = local_source_write(run, &write, item);
	} else if (error == ENOENT) {
		error = 0;
		if (changes.payload != NULL)
			error = local_source_payload(run, changes.payload, changes.sha256, item);
		if (error == 0 && changes.payload != NULL)
			item->modified = changes.modified;
	}

	/* Where it goes: as the folder shows it, else as the write or the change says. */
	memset(&seen, 0, sizeof(seen));
	if (error == 0) {
		error = cl_tree_get(run->account->tree, item->object, &seen);
		if (error == 0) {
			error = local_place(run, seen.parent, seen.name, root, item);
		} else if (error == ENOENT) {
			parent = changes.parent;
			name = changes.name;
			if (writing != 0) {
				parent = write.parent;
				name = write.name;
			}
			error = local_place(run, parent, name, root, item);
		}
	}
	if (error == 0 && item->source != NULL)
		error = local_marks(item);
	if (writing != 0)
		cl_write_clear(&write);
	local_changes_clear(&changes);
	return error;
}

/* The changes of an object, oldest first, and what the latest ones say. */
static int
local_changes(
	struct cl_run_view *run,
	const char *object,
	struct local_changes *changes)
{
	struct ol_change change;
	char queued[OL_DB_KEY_MAX + 1U];
	uint64_t after;
	int error;

	memset(changes, 0, sizeof(*changes));
	changes->modified = -1;
	error = cl_account_encode_object(object, queued, sizeof(queued));
	if (error != 0)
		return error;
	after = 0U;
	for (;;) {
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(run->queue, queued, after, &change);
		if (error == ENOENT)
			break;
		if (error == 0) {
			after = change.seq;
			error = local_change_one(&change, changes);
			ol_change_clear(&change);
		}
		if (error != 0) {
			local_changes_clear(changes);
			return error;
		}
	}

	/* Succeeded: what the queue holds. */
	return 0;
}

/* Takes one change into the account of them. */
static int
local_change_one(
	const struct ol_change *change,
	struct local_changes *changes)
{
	struct cl_edit edit;
	uint64_t *grown;
	char *text;
	size_t length;
	size_t room;
	int error;

	if (changes->count == changes->room) {
		room = changes->room == 0U ? 8U : changes->room * 2U;
		grown = realloc(changes->seqs, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		changes->seqs = grown;
		changes->room = room;
	}
	changes->seqs[changes->count] = change->seq;
	changes->count++;
	changes->touched = change->touched;

	/* What it does; a patch that cannot be read says nothing. */
	memset(&edit, 0, sizeof(edit));
	text = NULL;
	length = 0U;
	error = EINVAL;
	if (change->patch != NULL) {
		error = ol_json_write(change->patch, &text, &length);
		if (error == 0)
			error = cl_edit_read(text, length, &edit);
		free(text);
		if (error == ENOMEM)
			return ENOMEM;
	}
	if (error == 0 && edit.op == CL_MAKE && edit.folder != 0)
		changes->directory = 1;
	if (error == 0 && edit.parent != NULL) {
		free(changes->parent);
		changes->parent = edit.parent;
		edit.parent = NULL;
	}
	if (error == 0 && edit.name != NULL) {
		free(changes->name);
		changes->name = edit.name;
		edit.name = NULL;
	}

	/* The newest bytes are those of the last change that has any. */
	if (change->payload != NULL && change->payload[0] != '\0') {
		free(changes->payload);
		free(changes->sha256);
		changes->sha256 = NULL;
		changes->payload = strdup(change->payload);
		if (changes->payload == NULL) {
			cl_edit_clear(&edit);
			return ENOMEM;
		}
		if (change->payload_hash[0] != '\0') {
			changes->sha256 = strdup(change->payload_hash);
			if (changes->sha256 == NULL) {
				cl_edit_clear(&edit);
				return ENOMEM;
			}
		}
		changes->modified = error == 0 ? edit.modified : -1;
	}
	cl_edit_clear(&edit);

	/* Succeeded: counted. */
	return 0;
}

/* Frees what was taken from the queue. */
static void
local_changes_clear(
	struct local_changes *changes)
{
	free(changes->seqs);
	free(changes->payload);
	free(changes->sha256);
	free(changes->parent);
	free(changes->name);
	memset(changes, 0, sizeof(*changes));
}

/* The content of a write not finished: its file in edit/. */
static int
local_source_write(
	struct cl_run_view *run,
	const struct cl_write *write,
	struct local_item *item)
{
	char path[PATH_MAX];
	int descriptor;
	int shared;
	int written;
	int error;

	/* The store finishes a move of the file there, cut short before, first. */
	descriptor = -1;
	error = cl_store_open_write(run->store, write->file, &descriptor, &shared);
	if (error != 0)
		return error;
	(void)close(descriptor);
	written = snprintf(path, sizeof(path), "%s/edit/%016llx", run->account->directory, (unsigned long long)write->file);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	item->source = strdup(path);
	if (item->source == NULL)
		return ENOMEM;
	item->marks.write = write->file;
	item->modified = write->modified;

	/* Succeeded: found. */
	return 0;
}

/* The content of a change: its file in payload/. */
static int
local_source_payload(
	struct cl_run_view *run,
	const char *payload,
	const char *sha256,
	struct local_item *item)
{
	char path[PATH_MAX];
	const char *slash;
	size_t length;
	int written;

	slash = strchr(payload, '/');
	if (slash != NULL)
		return EINVAL;
	written = snprintf(path, sizeof(path), "%s/payload/%s", run->account->directory, payload);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	item->source = strdup(path);
	if (item->source == NULL)
		return ENOMEM;
	length = sha256 != NULL ? strlen(sha256) : 0U;
	if (length != 64U)
		return 0;
	item->sha256 = strdup(sha256);
	if (item->sha256 == NULL)
		return ENOMEM;

	/* Succeeded: found. */
	return 0;
}

/* The folder and name in the home: the root, the folders from the top and the shown name. */
static int
local_place(
	struct cl_run_view *run,
	const char *parent,
	const char *name,
	const char *root,
	struct local_item *item)
{
	char folders[PATH_MAX];
	char path[PATH_MAX];
	char shown[256];
	const char *under;
	int written;
	int differs;
	int error;

	error = ENOENT;
	if (parent != NULL && parent[0] != '\0')
		error = cl_tree_path(run->account->tree, parent, folders, sizeof(folders));
	if (error != 0 && error != ENOENT && error != ERANGE)
		return error;
	under = "";
	if (error == 0) {
		differs = strcmp(folders, "/");
		if (differs != 0)
			under = folders;
	}
	written = snprintf(path, sizeof(path), "%s%s%s", root, under[0] != '\0' && under[0] != '/' ? "/" : "", under);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;
	cl_name_shown(name != NULL ? name : "", item->object, shown);
	item->folder = strdup(path);
	item->name = strdup(shown);
	if (item->folder == NULL || item->name == NULL)
		return ENOMEM;

	/* Succeeded: placed. */
	return 0;
}

/* A new, empty item at the end of the set. */
static int
local_item_new(
	struct local_set *set,
	struct local_item **item)
{
	struct local_item *grown;
	size_t room;

	if (set->count == set->room) {
		room = set->room == 0U ? 4U : set->room * 2U;
		grown = realloc(set->items, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		set->items = grown;
		set->room = room;
	}
	*item = &set->items[set->count];
	memset(*item, 0, sizeof(**item));
	(*item)->modified = -1;
	set->count++;

	/* Succeeded: room for one. */
	return 0;
}

/* 1 when an object is in the set. */
static int
local_has(
	const struct local_set *set,
	const char *object)
{
	size_t at;
	int differs;

	for (at = 0; at < set->count; at++) {
		if (set->items[at].object == NULL)
			continue;
		differs = strcmp(set->items[at].object, object);
		if (differs == 0)
			return 1;
	}
	return 0;
}

/* Marks the source's file; ENOENT becomes EAGAIN, for it went meanwhile. */
static int
local_marks(
	struct local_item *item)
{
	struct stat status;
	int result;

	result = lstat(item->source, &status);
	if (result != 0) {
		if (errno == ENOENT)
			return EAGAIN;
		return errno;
	}
	item->marks.inode = (uint64_t)status.st_ino;
	item->marks.size = (uint64_t)status.st_size;
	item->marks.seconds = (int64_t)status.st_mtim.tv_sec;
	item->marks.nanoseconds = (int64_t)status.st_mtim.tv_nsec;

	/* Succeeded: marked. */
	return 0;
}

/* 1 when the two findings are of the same things with the same content. */
static int
local_same(
	const struct local_set *before,
	const struct local_set *after)
{
	const struct local_item *a;
	const struct local_item *b;
	size_t at;
	int differs;

	if (before->count != after->count)
		return 0;
	for (at = 0; at < before->count; at++) {
		a = &before->items[at];
		b = &after->items[at];
		if (a->lost != b->lost || a->stray != b->stray || a->directory != b->directory)
			return 0;
		if ((a->object == NULL) != (b->object == NULL))
			return 0;
		differs = 0;
		if (a->object != NULL)
			differs = strcmp(a->object, b->object);
		if (differs != 0)
			return 0;
		differs = memcmp(&a->marks, &b->marks, sizeof(a->marks));
		if (differs != 0)
			return 0;
	}
	return 1;
}

/* Puts every item's content in the home, and makes the folders the service has not. */
static int
local_copy(
	struct local_set *set,
	unsigned *count)
{
	struct local_item *item;
	char path[PATH_MAX];
	size_t at;
	int written;
	int error;

	for (at = 0; at < set->count; at++) {
		item = &set->items[at];
		if (item->directory != 0) {
			written = snprintf(path, sizeof(path), "%s/%s", item->folder, item->name);
			if (written < 0 || (size_t)written >= sizeof(path))
				return ENAMETOOLONG;
			error = local_folders(path);
			if (error != 0)
				return error;
			continue;
		}
		if (item->source == NULL)
			continue;
		error = local_copy_item(item);
		if (error != 0)
			return error;
		(*count)++;
	}

	/* Succeeded: all of it is in the home. */
	return 0;
}

/*
 * One file: a copy, or a second name of the store's file when the disk has no
 * room for a copy.  EAGAIN when the source went meanwhile.
 */
static int
local_copy_item(
	struct local_item *item)
{
	struct stat status;
	struct stat put;
	struct stat there;
	char path[PATH_MAX];
	int64_t modified;
	int descriptor;
	int result;
	int made;
	int error;

	descriptor = open(item->source, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0) {
		if (errno == ENOENT)
			return EAGAIN;
		return errno;
	}
	result = fstat(descriptor, &status);
	if (result != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	modified = item->modified;
	if (modified < 0)
		modified = (int64_t)status.st_mtim.tv_sec;
	made = 0;
	error = local_put(item->folder, item->name, descriptor, (uint64_t)status.st_size, item->sha256, modified, NULL, path, sizeof(path), &made, &put);
	if (error == ENOSPC || error == EDQUOT) {
		put = status;
		error = local_link(item->source, item->folder, item->name, descriptor, (uint64_t)status.st_size, path, sizeof(path), &made);
	}
	(void)close(descriptor);
	if (error != 0)
		return error;

	/* A second name of the store's file is told apart: the store's names must go. */
	result = lstat(path, &there);
	if (result == 0 && there.st_ino == status.st_ino && there.st_dev == status.st_dev)
		item->linked = 1;
	if (made != 0) {
		item->placed_inode = (uint64_t)put.st_ino;
		item->placed_seconds = (int64_t)put.st_mtim.tv_sec;
		item->placed_nanoseconds = (int64_t)put.st_mtim.tv_nsec;
		item->placed_size = (uint64_t)put.st_size;
	}
	item->made = made;
	item->placed = strdup(path);
	if (item->placed == NULL)
		return ENOMEM;
	LOCAL_STOP("local_placed");

	/* Succeeded: in the home. */
	return 0;
}

/* cl_local_put, told whether it gave the name or found the bytes there already, and what the file it named was then. */
static int
local_put(
	const char *folder,
	const char *name,
	int source,
	uint64_t size,
	const char *sha256,
	int64_t modified,
	struct ol_cancel *cancel,
	char *path,
	size_t room,
	int *made,
	struct stat *there)
{
	struct timespec times[2];
	struct stat status;
	char temporary[PATH_MAX];
	char copied[65];
	char read_back[65];
	unsigned number;
	int descriptor;
	int written;
	int differs;
	int result;
	int error;

	*made = 0;
	error = local_folders(folder);
	if (error != 0)
		return error;
	written = snprintf(temporary, sizeof(temporary), "%s/.kl-move-XXXXXX", folder);
	if (written < 0 || (size_t)written >= sizeof(temporary))
		return ENAMETOOLONG;
	descriptor = mkstemp(temporary);
	if (descriptor < 0)
		return errno;

	/* The bytes on the disk, then read back from the new file. */
	error = local_digest(source, size, cancel, descriptor, copied);
	if (error == 0) {
		result = fsync(descriptor);
		if (result != 0)
			error = errno;
	}
	if (error == 0) {
		LOCAL_STOP("local_copied");
		error = local_digest(descriptor, size, cancel, -1, read_back);
	}
	if (error == 0) {
		result = fstat(descriptor, &status);
		differs = strcmp(copied, read_back);
		if (result != 0 || (uint64_t)status.st_size != size || differs != 0)
			error = EIO;
	}
	if (error == 0 && sha256 != NULL && sha256[0] != '\0') {
		differs = strcmp(sha256, read_back);
		if (differs != 0)
			error = EIO;
	}
	if (error == 0) {
		LOCAL_STOP("local_verified");
		if (modified > 0) {
			times[0].tv_sec = 0;
			times[0].tv_nsec = UTIME_OMIT;
			times[1].tv_sec = (time_t)modified;
			times[1].tv_nsec = 0;
			(void)futimens(descriptor, times);
		}
		result = fstat(descriptor, there);
		if (result != 0)
			error = errno;
	}
	result = close(descriptor);
	if (result != 0 && error == 0)
		error = errno;

	/* A free name for it: never over a file there. */
	if (error == 0)
		error = EEXIST;
	for (number = 1U; error == EEXIST && number <= LOCAL_NAMES; number++) {
		error = local_name_path(folder, name, number, path, room);
		if (error != 0)
			break;
		result = link(temporary, path);
		if (result == 0) {
			*made = 1;
		} else {
			error = errno;
			if (error == EEXIST) {
				result = local_same_file(path, size, read_back);
				if (result != 0)
					error = 0;
			}
		}
	}
	if (error == 0)
		error = local_sync_folder(folder);
	(void)unlink(temporary);
	return error;
}

/* Gives the store's file a second name in the home; EXDEV and the like when it cannot. */
static int
local_link(
	const char *source,
	const char *folder,
	const char *name,
	int descriptor,
	uint64_t size,
	char *path,
	size_t room,
	int *made)
{
	char sha256[65];
	unsigned number;
	int result;
	int same;
	int error;

	*made = 0;
	error = local_folders(folder);
	if (error == 0)
		error = local_digest(descriptor, size, NULL, -1, sha256);
	if (error != 0)
		return error;

	/* A write not finished may have bytes that are not on the disk yet. */
	result = fsync(descriptor);
	if (result != 0)
		return errno;
	error = EEXIST;
	for (number = 1U; error == EEXIST && number <= LOCAL_NAMES; number++) {
		error = local_name_path(folder, name, number, path, room);
		if (error != 0)
			break;
		result = link(source, path);
		if (result == 0) {
			*made = 1;
		} else {
			error = errno;
			if (error == EEXIST) {
				same = local_same_file(path, size, sha256);
				if (same != 0)
					error = 0;
			}
		}
	}
	if (error == 0)
		error = local_sync_folder(folder);
	return error;
}

/* The path of a name's first try, or of "name (2)" and on. */
static int
local_name_path(
	const char *folder,
	const char *name,
	unsigned number,
	char *path,
	size_t room)
{
	char beside[256];
	char text[16];
	const char *chosen;
	int written;

	chosen = name;
	if (number > 1U) {
		(void)snprintf(text, sizeof(text), "%u", number);
		cl_name_beside(name, 0, text, beside);
		chosen = beside;
	}
	written = snprintf(path, room, "%s/%s", folder, chosen);
	if (written < 0 || (size_t)written >= room)
		return ENAMETOOLONG;

	/* Succeeded: the path. */
	return 0;
}

/* 1 when a regular file holds exactly these bytes, and has them on the disk. */
static int
local_same_file(
	const char *path,
	uint64_t size,
	const char *sha256)
{
	struct stat status;
	char found[65];
	int descriptor;
	int regular;
	int result;
	int differs;
	int error;

	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (descriptor < 0)
		return 0;
	result = fstat(descriptor, &status);
	regular = result == 0 && S_ISREG(status.st_mode);
	if (regular == 0 || (uint64_t)status.st_size != size) {
		(void)close(descriptor);
		return 0;
	}
	error = local_digest(descriptor, size, NULL, -1, found);
	result = fsync(descriptor);
	(void)close(descriptor);
	if (error != 0 || result != 0)
		return 0;
	differs = strcmp(found, sha256);
	return differs == 0;
}

/* The SHA-256 of the first size bytes of source, each written to copy when it is not -1. */
static int
local_digest(
	int source,
	uint64_t size,
	struct ol_cancel *cancel,
	int copy,
	char sha256[65])
{
	struct cl_digest *digest;
	unsigned char *block;
	char version[513];
	uint64_t done;
	size_t wanted;
	ssize_t got;
	ssize_t put;
	ssize_t written;
	int cancelled;
	int error;

	block = malloc(LOCAL_BLOCK);
	if (block == NULL)
		return ENOMEM;
	digest = NULL;
	error = cl_digest_new('s', &digest);
	done = 0U;
	while (error == 0 && done < size) {
		cancelled = 0;
		if (cancel != NULL)
			cancelled = ol_cancel_is_set(cancel);
		if (cancelled != 0) {
			error = ECANCELED;
			break;
		}
		wanted = LOCAL_BLOCK;
		if (size - done < wanted)
			wanted = (size_t)(size - done);
		got = pread(source, block, wanted, (off_t)done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0) {
			error = got < 0 ? errno : EIO;
			break;
		}
		for (put = 0; error == 0 && copy >= 0 && put < got; put += written) {
			written = local_sys_write(copy, block + put, (size_t)(got - put));
			if (written < 0 && errno == EINTR)
				written = 0;
			else if (written < 0)
				error = errno;
		}
		if (error == 0)
			error = cl_digest_add(digest, block, (size_t)got);
		done += (uint64_t)got;
	}
	free(block);
	if (error != 0) {
		cl_digest_free(digest);
		return error;
	}
	error = cl_digest_end(digest, version, sha256);
	return error;
}

/* Makes a directory and those above it that are not there, each on the disk in the one above it. */
static int
local_folders(
	const char *path)
{
	char made[PATH_MAX];
	char *slash;
	char *last;
	size_t length;
	int status;
	int error;

	length = strlen(path);
	if (path[0] != '/' || length >= sizeof(made))
		return EINVAL;
	memcpy(made, path, length + 1U);
	for (slash = strchr(made + 1, '/');; slash = strchr(slash + 1, '/')) {
		if (slash != NULL)
			*slash = '\0';
		status = mkdir(made, 0700);
		if (status != 0 && errno != EEXIST)
			return errno;
		if (status == 0) {
			last = strrchr(made, '/');
			*last = '\0';
			error = local_sync_folder(last == made ? "/" : made);
			*last = '/';
			if (error != 0)
				return error;
		}
		if (slash == NULL)
			break;
		*slash = '/';
	}

	/* Succeeded: the directory is there. */
	return 0;
}

/* The directory's new name on the disk. */
static int
local_sync_folder(
	const char *path)
{
	int descriptor;
	int status;
	int error;

	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_DIRECTORY);
	if (descriptor < 0)
		return errno;
	error = 0;
	status = fsync(descriptor);
	if (status != 0)
		error = errno;
	(void)close(descriptor);
	return error;
}

/*
 * Takes back names this move gave: every one when nothing was given up (the
 * content changed or is being written); else only second names whose store
 * file still has its own and its record, so that the bytes stay somewhere.  A
 * file the user changed or replaced there meanwhile is left.
 */
static void
local_unput(
	struct local_set *set,
	int every)
{
	struct local_item *item;
	struct stat source;
	struct stat placed;
	size_t at;
	int result;

	for (at = 0; at < set->count; at++) {
		item = &set->items[at];
		if (item->made == 0 || item->placed == NULL || item->discarded != 0)
			continue;
		result = lstat(item->placed, &placed);
		if (result != 0)
			continue;

		/* A second name of the store's file, which still has the bytes. */
		if (item->linked != 0) {
			result = lstat(item->source, &source);
			if (result == 0 && source.st_ino == placed.st_ino && source.st_dev == placed.st_dev) {
				(void)unlink(item->placed);
				continue;
			}
		}
		if (every == 0)
			continue;

		/* What this move put there, as it was put. */
		if ((uint64_t)placed.st_ino != item->placed_inode || (uint64_t)placed.st_size != item->placed_size)
			continue;
		if ((int64_t)placed.st_mtim.tv_sec != item->placed_seconds || (int64_t)placed.st_mtim.tv_nsec != item->placed_nanoseconds)
			continue;
		(void)unlink(item->placed);
	}
}

/* Gives up every item's changes and writes: what is deepest first, the head folder last. */
static int
local_discard(
	struct cl_run_view *run,
	struct local_set *set)
{
	struct local_item **order;
	size_t at;
	int error;

	order = calloc(set->count, sizeof(order[0]));
	if (order == NULL)
		return ENOMEM;
	for (at = 0; at < set->count; at++)
		order[at] = &set->items[at];
	if (set->count > 1U)
		qsort(order, set->count, sizeof(order[0]), local_depth_compare);
	LOCAL_STOP("local_discard");
	error = 0;
	for (at = 0; error == 0 && at < set->count; at++)
		error = local_discard_item(run, order[at]);
	free(order);
	return error;
}

/* One item's: its changes from the last to the first, then its write. */
static int
local_discard_item(
	struct cl_run_view *run,
	struct local_item *item)
{
	struct local_changes changes;
	size_t at;
	int error;

	if (item->stray != 0U) {
		error = cl_store_drop(run->store, item->stray, CL_WHY_DISCARDED);
		if (error == 0)
			item->discarded = 1;
		return error == ENOENT ? 0 : error;
	}
	if (item->lost != 0U) {
		error = ol_queue_discard(run->queue, item->lost);
		if (error == 0)
			item->discarded = 1;
		return error == ENOENT ? 0 : error;
	}

	/* Each change; one gone with an earlier one (a thing not made yet) is done. */
	error = local_changes(run, item->object, &changes);
	if (error != 0)
		return error;
	for (at = changes.count; error == 0 && at > 0U; at--) {
		error = ol_queue_discard(run->queue, changes.seqs[at - 1U]);
		if (error == 0 && item->marks.write == 0U)
			item->discarded = 1;
		if (error == ENOENT)
			error = 0;
	}
	local_changes_clear(&changes);
	if (error != 0)
		return error;
	LOCAL_STOP("local_discarded");

	/* The write last: the newest bytes stay until the changes are gone. */
	if (item->marks.write != 0U) {
		error = cl_store_drop(run->store, item->marks.write, CL_WHY_DISCARDED);
		if (error != 0 && error != ENOENT)
			return error;
		item->discarded = 1;
	}
	if (item->linked != 0)
		local_forget(run, item);

	/* Succeeded: nothing of it waits. */
	return 0;
}

/* A kept copy that shares the file now in the home is forgotten. */
static void
local_forget(
	struct cl_run_view *run,
	const struct local_item *item)
{
	struct cl_copy copy;
	struct stat cached;
	struct stat placed;
	char path[PATH_MAX];
	int written;
	int result;
	int error;

	if (item->object == NULL || item->placed == NULL)
		return;
	memset(&copy, 0, sizeof(copy));
	error = cl_store_copy(run->store, item->object, &copy);
	if (error != 0)
		return;
	written = snprintf(path, sizeof(path), "%s/cache/%016llx", run->account->directory, (unsigned long long)copy.file);
	result = -1;
	if (written > 0 && (size_t)written < sizeof(path))
		result = lstat(path, &cached);
	if (result == 0)
		result = lstat(item->placed, &placed);

	/* The name goes first: the store keeps a file that has a second name, and takes one that is gone as not kept. */
	if (result == 0 && cached.st_ino == placed.st_ino && cached.st_dev == placed.st_dev) {
		(void)unlink(path);
		(void)cl_store_forget(run->store, item->object, copy.file);
	}
	cl_copy_clear(&copy);
}

/* Deeper places first. */
static int
local_depth_compare(
	const void *left,
	const void *right)
{
	const struct local_item *a;
	const struct local_item *b;
	const char *byte;
	size_t deep_a;
	size_t deep_b;

	a = *(const struct local_item *const *)left;
	b = *(const struct local_item *const *)right;
	deep_a = 0U;
	deep_b = 0U;
	for (byte = a->folder; byte != NULL && *byte != '\0'; byte++)
		deep_a += *byte == '/';
	for (byte = b->folder; byte != NULL && *byte != '\0'; byte++)
		deep_b += *byte == '/';
	if (deep_a != deep_b)
		return deep_a > deep_b ? -1 : 1;
	if (a == b)
		return 0;
	return a > b ? -1 : 1;
}

/* Frees what was gathered. */
static void
local_set_free(
	struct local_set *set)
{
	struct local_item *item;
	size_t at;

	for (at = 0; at < set->count; at++) {
		item = &set->items[at];
		free(item->object);
		free(item->folder);
		free(item->name);
		free(item->source);
		free(item->sha256);
		free(item->placed);
	}
	free(set->items);
	memset(set, 0, sizeof(*set));
}
