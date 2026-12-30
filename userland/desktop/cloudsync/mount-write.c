/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing side of the mount (mount.h).
 *
 * A program's bytes go to a file of the store's edit/ (MODIFY, CREATE, an
 * OPEN that truncates), and the record k/w says what they are.  Nothing is
 * answered before the store has committed what the answer means, so a daemon
 * that dies at any point leaves every byte a program was told it wrote.
 *
 * After the last close, or ten seconds after a file no program opened was
 * made, the write is settled: cl_store_finish makes its bytes a change of the
 * queue.  Settling runs on the mount's own thread, one file at a time, and
 * never while a content holds the file.  One that fails keeps the write and is
 * tried again after five minutes, or when another one succeeds.  An OPEN that
 * finds its file being settled cancels it and takes the file back.
 */

#include "userland/desktop/cloudsync/mount.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/libuserfs/userfs.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/tls.h"

/* How long a file made and not opened waits before it is settled. */
#define MOUNT_CREATE_SETTLE_MS	10000

/* How long a settle that failed waits before it is tried again. */
#define MOUNT_SETTLE_RETRY_MS	300000

/* How long an OPEN that truncates waits for the write before it to be settled. */
#define MOUNT_TRUNCATE_WAIT_MS	25000

/* How often the settling thread looks for what has become due. */
#define MOUNT_SETTLE_TICK_MS	200

/* The last index of a name for bytes that could not go on under their own. */
#define MOUNT_CONFLICT_MAX	99U

/*
 * One file whose write is to be settled, or failed to be.
 */
struct cl_settle {
	uint64_t file;
	int unused;			/* emptied by an OPEN no program used: the old bytes stay */
	int queued;			/* to be settled once due */
	int urgent;			/* an OPEN waits for it */
	int running;			/* a thread settles it now */
	struct ol_cancel *cancel;	/* while running */
	int64_t due;			/* on cl_account_mono_now's clock */
	int error;			/* of the last try that failed; 0: none */
	const char *word;		/* that failure: "disk" or "source" */
	struct cl_settle *next;
};

/*
 * What MODIFY takes of a content while the table is locked, the strings being
 * renamed by the account at any time.
 */
struct mount_writing {
	uint64_t node;
	uint64_t file;
	char *object;
	char *version;
	char *parent;
	char *name;
	char sha256[65];
};

static int mount_write_begin(struct cl_mount *mount, struct cl_open *open_content);
static int mount_write_modify(struct cl_mount *mount, const struct mount_writing *writing, char *fresh, size_t room);
static int mount_write_fork(struct cl_mount *mount, const struct mount_writing *writing, const struct cl_write *as, char *fresh, size_t room);
static int mount_writing_copy(const struct cl_open *open_content, struct mount_writing *writing);
static void mount_writing_clear(struct mount_writing *writing);
static void mount_write_unpin(struct cl_mount *mount, struct cl_open *open_content);
static int mount_name_free(struct cl_account *account, const char *parent, const char *name);
static int mount_set_time(struct cl_mount *mount, const struct cl_seen *seen, int64_t modified);
static int mount_add_move(struct cl_account *account, const char *object, int folder, int64_t modified);
static int mount_file_time(struct cl_mount *mount, uint64_t file, int64_t modified);
static int mount_new_uuid(char uuid[37]);
static int mount_truncate_settle(struct cl_mount *mount, const char *object);
static int mount_settle_claim(struct cl_mount *mount, uint64_t file, int *unused, struct ol_cancel **cancel);
static int mount_settle_run(struct cl_mount *mount, uint64_t file, int unused, struct ol_cancel *cancel);
static void *mount_settle_thread(void *argument);
static struct cl_settle *mount_settle_find_locked(struct cl_mount *mount, uint64_t file);
static struct cl_settle *mount_settle_get_locked(struct cl_mount *mount, uint64_t file);
static void mount_settle_remove_locked(struct cl_mount *mount, struct cl_settle *entry);
static void mount_settle_retry_locked(struct cl_mount *mount);
static int mount_holds_locked(const struct cl_mount *mount, uint64_t file);
static void mount_until(struct timespec *until, int milliseconds);

/*
 * Starts the thread that settles writes.
 */
int
cl_mount_write_start(
	struct cl_mount *mount)
{
	pthread_condattr_t clock;
	int error;

	/* Its condition waits on the monotonic clock. */
	error = pthread_condattr_init(&clock);
	if (error != 0)
		return error;
	error = pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
	if (error == 0)
		error = pthread_cond_init(&mount->settle_work, &clock);
	(void)pthread_condattr_destroy(&clock);
	if (error != 0)
		return error;

	/* The thread itself. */
	error = pthread_create(&mount->settler, NULL, mount_settle_thread, mount);
	if (error != 0) {
		(void)pthread_cond_destroy(&mount->settle_work);
		return error;
	}

	/* Succeeded: it waits for writes. */
	return 0;
}

/*
 * Ends the settling thread; a settle at work is cancelled, and every write
 * stays in the store for the next start.
 */
void
cl_mount_write_stop(
	struct cl_mount *mount)
{
	struct cl_settle *entry;

	/* Tells the thread and cancels what it works on. */
	(void)pthread_mutex_lock(&mount->lock);

	mount->closing = 1;
	for (entry = mount->settles; entry != NULL; entry = entry->next) {
		if (entry->running != 0 && entry->cancel != NULL)
			ol_cancel_set(entry->cancel);
	}
	(void)pthread_cond_broadcast(&mount->settle_work);

	(void)pthread_mutex_unlock(&mount->lock);

	(void)pthread_join(mount->settler, NULL);
	(void)pthread_cond_destroy(&mount->settle_work);

	/* What was to be done is left to the next start. */
	while (mount->settles != NULL) {
		entry = mount->settles;
		mount->settles = entry->next;
		free(entry);
	}
}

/*
 * SETATTR: only the modification time is kept.  It goes where a rename goes,
 * to the queue for a thing the service has or is to have, and to the write
 * not settled yet.  Modes and owners are answered as done and change nothing.
 */
int
cl_mount_setattr(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	struct cl_mount *mount;
	struct cl_account *account;
	struct userfs_attr answer;
	struct cl_seen seen;
	int error;

	mount = (struct cl_mount *)context;
	account = mount->account;
	if (mount->held != 0)
		return EROFS;

	/* A time on anything but the top. */
	error = 0;
	cl_account_lock(account);
	if ((flags & USERFS_SET_MTIME) != 0U && node != USERFS_ROOT_NODE) {
		error = cl_tree_node(account->tree, node, &seen);
		if (error == 0 && (seen.read_only != 0 || seen.kind == CL_DOCUMENT || seen.kind == CL_SHORTCUT))
			error = EACCES;
		if (error == 0)
			error = mount_set_time(mount, &seen, attr->mtime);
		/* A number no longer shown keeps its own time. */
		if (error == ENOENT)
			error = 0;
	}
	cl_account_unlock(account);
	if (error != 0)
		return cl_mount_errno(error);

	/* Answers with the node as it is now. */
	error = cl_mount_node_answer(mount, node, &answer);
	if (error != 0)
		return cl_mount_errno(error);
	(void)userfs_answer_attr(call, &answer);

	/* Answered. */
	return 0;
}

/*
 * MODIFY: the first change of a content.  The store takes its file as a write
 * before the answer; a content whose name went to another version or another
 * thing meanwhile goes on as a new thing beside it.
 */
int
cl_mount_modify(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	int gone;
	int error;

	(void)node;
	mount = (struct cl_mount *)context;
	if (mount->held != 0)
		return EROFS;

	/* The content, held until this request is over. */
	(void)pthread_mutex_lock(&mount->lock);

	open_content = cl_mount_find_locked(mount, content);
	error = 0;
	gone = 0;
	if (open_content == NULL)
		error = ESTALE;
	else if (open_content->read_only != 0 || open_content->file == 0ULL)
		error = EACCES;
	else if (open_content->unsound != 0 || open_content->ranges.whole == 0U)
		error = EIO;
	if (error == 0) {
		open_content->users++;
		gone = open_content->gone;
		/* From here the write may be recorded, whatever this answers. */
		if (gone == 0)
			open_content->written = 1;
	}

	(void)pthread_mutex_unlock(&mount->lock);

	if (error != 0)
		return cl_mount_errno(error);

	/* A file whose name is gone is only no copy of the service's any more. */
	if (gone != 0)
		error = cl_store_let_go(mount->account->store, open_content->file);
	else
		error = mount_write_begin(mount, open_content);
	mount_write_unpin(mount, open_content);
	if (error != 0)
		return cl_mount_errno(error);
	(void)userfs_answer_done(call);

	/* Answered. */
	return 0;
}

/*
 * CREATE: a new file, recorded as a write of nothing before the answer.
 */
int
cl_mount_create(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name,
	uint32_t mode)
{
	struct cl_mount *mount;
	struct cl_account *account;
	struct userfs_attr attr;
	struct cl_write write;
	struct cl_seen seen;
	char object[64];
	char uuid[37];
	char *parent;
	uint64_t node;
	int descriptor;
	int error;

	(void)mode;
	mount = (struct cl_mount *)context;
	account = mount->account;
	if (mount->held != 0)
		return EROFS;
	error = mount_new_uuid(uuid);
	if (error != 0)
		return cl_mount_errno(error);
	(void)snprintf(object, sizeof(object), "new-%s", uuid);

	/* The folder and a free name, and the write, under one lock. */
	parent = NULL;
	node = 0U;
	descriptor = -1;
	memset(&write, 0, sizeof(write));
	cl_account_lock(account);
	error = cl_tree_node(account->tree, directory, &seen);
	if (error == ENOENT)
		error = ESTALE;
	if (error == 0 && seen.kind != CL_FOLDER)
		error = ENOTDIR;
	if (error == 0 && seen.read_only != 0)
		error = EACCES;
	if (error == 0) {
		parent = strdup(seen.object);
		if (parent == NULL)
			error = ENOMEM;
	}
	if (error == 0)
		error = mount_name_free(account, parent, name);
	if (error == 0)
		error = cl_store_create(account->store, object, parent, name, &descriptor, &write);
	if (error == 0)
		error = cl_account_sync_locked(account);
	if (error == 0)
		error = cl_tree_get(account->tree, object, &seen);
	if (error == 0)
		node = seen.node;
	cl_account_unlock(account);
	free(parent);

	/* The file is opened by the OPEN that follows. */
	if (descriptor >= 0)
		(void)close(descriptor);
	if (write.file != 0ULL)
		cl_mount_settle_queue(mount, write.file, 0, MOUNT_CREATE_SETTLE_MS);
	cl_write_clear(&write);
	if (error == 0)
		error = cl_mount_node_answer(mount, node, &attr);
	if (error != 0)
		return cl_mount_errno(error);
	(void)userfs_answer_attr(call, &attr);

	/* Answered. */
	return 0;
}

/*
 * What an OPEN that truncates needs first: the node may be written, no fetch
 * works for it, and a write not settled yet is settled.  Called without a
 * lock, after the content before it is gone.
 */
int
cl_mount_truncate_ready(
	struct cl_mount *mount,
	uint64_t node)
{
	struct cl_account *account;
	struct cl_seen seen;
	char *object;
	int error;

	account = mount->account;
	if (mount->held != 0)
		return EROFS;

	/* A file that may be written. */
	object = NULL;
	cl_account_lock(account);
	error = cl_tree_node(account->tree, node, &seen);
	if (error == ENOENT)
		error = ESTALE;
	if (error == 0 && seen.kind == CL_FOLDER)
		error = EISDIR;
	if (error == 0 && (seen.kind == CL_DOCUMENT || seen.kind == CL_SHORTCUT))
		error = EPERM;
	if (error == 0 && seen.read_only != 0)
		error = EACCES;
	if (error == 0) {
		object = strdup(seen.object);
		if (object == NULL)
			error = ENOMEM;
	}
	cl_account_unlock(account);
	if (error != 0)
		return error;

	/* The bytes being fetched are about to be replaced. */
	cl_mount_job_stop(mount, node);
	error = mount_truncate_settle(mount, object);
	free(object);
	if (error != 0)
		return error;

	/* Succeeded: the file may be truncated. */
	return 0;
}

/*
 * Gives a content of an OPEN that truncates an empty file of edit/, recorded
 * as a write before anything is handed over.  The copy of the old bytes stays,
 * so that an OPEN no program used leaves them.  Called with choosing held.
 */
int
cl_mount_truncate(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	struct cl_account *account;
	struct cl_write as;
	struct cl_write write;
	struct cl_copy copy;
	struct cl_seen seen;
	struct stat info;
	int descriptor;
	int copied;
	int error;

	account = mount->account;
	memset(&as, 0, sizeof(as));
	memset(&write, 0, sizeof(write));
	descriptor = -1;

	/* The write starts from the version the tree shows. */
	cl_account_lock(account);
	error = cl_tree_node(account->tree, open_content->node, &seen);
	if (error == ENOENT)
		error = ESTALE;
	if (error == 0) {
		as.object = strdup(seen.object);
		as.base = strdup(seen.version != NULL ? seen.version : "");
		as.parent = strdup(seen.parent != NULL ? seen.parent : "");
		as.name = strdup(seen.name);
		as.modified = -1;
		if (as.object == NULL || as.base == NULL || as.parent == NULL || as.name == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		/* The SHA-256 of the old bytes, when the copy holds them. */
		copied = cl_store_copy(account->store, as.object, &copy);
		if (copied == 0) {
			if (copy.version != NULL && strcmp(copy.version, as.base) == 0)
				(void)snprintf(as.base_sha256, sizeof(as.base_sha256), "%s", copy.sha256);
			cl_copy_clear(&copy);
		}
		error = cl_store_truncate(account->store, &as, &descriptor, &write);
		if (error == EEXIST)
			error = EBUSY;
	}
	if (error == 0)
		error = cl_account_sync_locked(account);
	cl_account_unlock(account);
	cl_write_clear(&as);

	/* The content holds the new file. */
	if (error == 0 && fstat(descriptor, &info) != 0)
		error = errno;
	if (error != 0) {
		if (descriptor >= 0)
			(void)close(descriptor);
		if (write.file != 0ULL)
			cl_mount_settle_queue(mount, write.file, 1, 0);
		cl_write_clear(&write);
		return error;
	}
	open_content->file = write.file;
	cl_store_hold(account->store, open_content->file, 1);
	open_content->descriptor = descriptor;
	open_content->size = 0ULL;
	open_content->modified = (int64_t)info.st_mtime;
	open_content->written = 1;
	open_content->unused = 1;
	open_content->ranges.whole = 1U;
	cl_write_clear(&write);

	/* Succeeded: the program writes a file of its own. */
	return 0;
}

/*
 * The kernel's last modification time of a closed write goes into its record.
 */
void
cl_mount_write_closed(
	struct cl_mount *mount,
	uint64_t file,
	int64_t modified)
{
	struct cl_account *account;
	struct cl_write write;
	int error;

	account = mount->account;

	/* The record is rewritten as it is, but for the time. */
	cl_account_lock(account);
	error = cl_store_write(account->store, file, &write);
	if (error == 0) {
		write.modified = modified;
		(void)cl_store_write_changed(account->store, &write);
		cl_write_clear(&write);
		(void)cl_account_sync_locked(account);
	}
	cl_account_unlock(account);
}

/*
 * Settles the write of a file now: the one way a write becomes a change of the
 * queue.  EBUSY while a content holds the file; 0 once nothing is left of it.
 */
int
cl_mount_settle(
	struct cl_mount *mount,
	uint64_t file)
{
	struct cl_settle *entry;
	struct ol_cancel *cancel;
	int unused;
	int error;

	/* Refuses missing arguments. */
	if (mount == NULL || file == 0ULL)
		return EINVAL;

	/* Claims the file while no OPEN chooses one. */
	cancel = NULL;
	unused = 0;
	(void)pthread_mutex_lock(&mount->choosing);
	error = mount_settle_claim(mount, file, &unused, &cancel);
	(void)pthread_mutex_unlock(&mount->choosing);
	if (error == EBUSY)
		return error;
	if (error != 0) {
		/* Not even begun: tried again later. */
		(void)pthread_mutex_lock(&mount->lock);
		entry = mount_settle_find_locked(mount, file);
		if (entry != NULL && entry->running == 0) {
			entry->queued = 1;
			entry->urgent = 0;
			entry->due = cl_account_mono_now(mount->account) + MOUNT_SETTLE_RETRY_MS;
		}
		(void)pthread_mutex_unlock(&mount->lock);
		return error;
	}
	error = mount_settle_run(mount, file, unused, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the write is a change, or there was nothing to do. */
	return 0;
}

/*
 * Settles on the mount's thread every write a start found unfinished, and
 * every one that failed before.
 */
void
cl_mount_settle_all(
	struct cl_mount *mount)
{
	struct cl_settle *entry;
	uint64_t file;
	int error;

	if (mount == NULL)
		return;

	/* What the store's recovery left to be finished. */
	for (;;) {
		file = 0ULL;
		error = cl_store_unfinished(mount->account->store, &file);
		if (error != 0)
			break;
		(void)pthread_mutex_lock(&mount->lock);
		entry = mount_settle_get_locked(mount, file);
		if (entry != NULL && entry->running == 0) {
			entry->queued = 1;
			entry->due = cl_account_mono_now(mount->account);
		}
		(void)pthread_mutex_unlock(&mount->lock);
	}

	/* And what failed. */
	(void)pthread_mutex_lock(&mount->lock);
	mount_settle_retry_locked(mount);
	(void)pthread_cond_broadcast(&mount->settle_work);
	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * Has the mount's thread settle a file after delay milliseconds; unused: an
 * OPEN that truncated it was used by no program.
 */
void
cl_mount_settle_queue(
	struct cl_mount *mount,
	uint64_t file,
	int unused,
	int64_t delay)
{
	struct cl_settle *entry;

	/* Without memory the write stays for the next start. */
	(void)pthread_mutex_lock(&mount->lock);

	entry = mount_settle_get_locked(mount, file);
	if (entry != NULL) {
		entry->unused = unused;
		entry->queued = 1;
		entry->due = cl_account_mono_now(mount->account) + delay;
		(void)pthread_cond_broadcast(&mount->settle_work);
	}

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * For an OPEN that is about to take a write's file: a settle at work on it is
 * cancelled and waited for, and one that must keep the old bytes is done
 * first; *again says that the tree is to be looked at anew.  Called with
 * choosing held.
 */
int
cl_mount_settle_open(
	struct cl_mount *mount,
	uint64_t file,
	int *again)
{
	struct cl_settle *entry;
	struct ol_cancel *cancel;
	int unused;
	int error;

	(void)pthread_mutex_lock(&mount->lock);

	entry = mount_settle_find_locked(mount, file);
	if (entry != NULL && entry->unused != 0 && (entry->queued != 0 || entry->running != 0)) {
		/* An emptied file no program used is never shown. */
		(void)pthread_mutex_unlock(&mount->lock);
		cancel = NULL;
		unused = 0;
		error = mount_settle_claim(mount, file, &unused, &cancel);
		if (error == 0)
			error = mount_settle_run(mount, file, unused, cancel);
		if (error != 0)
			return error;
		*again = 1;
		return 0;
	}
	if (entry != NULL && entry->running != 0) {
		ol_cancel_set(entry->cancel);
		while (entry != NULL && entry->running != 0) {
			(void)pthread_cond_wait(&mount->left, &mount->lock);
			entry = mount_settle_find_locked(mount, file);
		}
		*again = 1;
	}

	(void)pthread_mutex_unlock(&mount->lock);

	/* Succeeded: the file is the OPEN's while choosing is held. */
	return 0;
}

/*
 * Settles a file for an OPEN that must not be given it as it is.  Called with
 * choosing held.
 */
int
cl_mount_settle_held(
	struct cl_mount *mount,
	uint64_t file)
{
	struct ol_cancel *cancel;
	int unused;
	int error;

	cancel = NULL;
	unused = 0;
	error = mount_settle_claim(mount, file, &unused, &cancel);
	if (error != 0)
		return error;
	error = mount_settle_run(mount, file, unused, cancel);
	if (error != 0)
		return error;

	/* Succeeded: the write is a change of the queue now. */
	return 0;
}

/*
 * Reports 1 when a file's write waits to be settled as unused: it says
 * nothing of the file the program sees.
 */
int
cl_mount_settle_unused(
	struct cl_mount *mount,
	uint64_t file)
{
	struct cl_settle *entry;
	int unused;

	(void)pthread_mutex_lock(&mount->lock);
	entry = mount_settle_find_locked(mount, file);
	unused = entry != NULL && entry->unused != 0;
	(void)pthread_mutex_unlock(&mount->lock);
	return unused;
}

/*
 * Makes the write of a content that changes for the first time, if it has
 * none; a content that goes on as another thing takes that thing's id.
 */
static int
mount_write_begin(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	struct mount_writing writing;
	char fresh[64];
	char *renamed;
	int error;

	/* What the content was opened as. */
	memset(&writing, 0, sizeof(writing));
	(void)pthread_mutex_lock(&mount->lock);
	error = mount_writing_copy(open_content, &writing);
	(void)pthread_mutex_unlock(&mount->lock);
	if (error != 0)
		return error;

	fresh[0] = '\0';
	error = mount_write_modify(mount, &writing, fresh, sizeof(fresh));
	mount_writing_clear(&writing);
	if (error != 0 || fresh[0] == '\0')
		return error;

	/* The content is the new thing from here on. */
	renamed = strdup(fresh);
	if (renamed == NULL)
		return ENOMEM;
	(void)pthread_mutex_lock(&mount->lock);
	free(open_content->object);
	open_content->object = renamed;
	(void)pthread_mutex_unlock(&mount->lock);

	/* Succeeded: the write is recorded. */
	return 0;
}

/*
 * Records the write under the account's lock; fresh gets the id of the new
 * thing it went to, or stays empty.
 */
static int
mount_write_modify(
	struct cl_mount *mount,
	const struct mount_writing *writing,
	char *fresh,
	size_t room)
{
	struct cl_account *account;
	struct cl_write as;
	struct cl_write write;
	struct cl_seen seen;
	const char *object;
	const char *parent;
	const char *name;
	int found;
	int different;
	int error;

	account = mount->account;
	memset(&as, 0, sizeof(as));
	memset(&write, 0, sizeof(write));
	cl_account_lock(account);

	/* A file that is being written already (made, or written before) stays so. */
	error = cl_store_write(account->store, writing->file, &write);
	if (error == 0) {
		cl_write_clear(&write);
		cl_account_unlock(account);
		return 0;
	}
	if (error != ENOENT) {
		cl_account_unlock(account);
		return error;
	}

	/* Where the thing is now; a name given a newer number goes on apart. */
	found = cl_tree_get(account->tree, writing->object, &seen) == 0;
	different = found && seen.node != writing->node;
	parent = writing->parent;
	name = writing->name;
	if (found) {
		parent = seen.parent != NULL ? seen.parent : writing->parent;
		name = seen.name;
	}
	as.file = writing->file;
	as.object = strdup(writing->object);
	as.base = strdup(writing->version);
	as.parent = strdup(parent);
	as.name = strdup(name);
	as.modified = -1;
	(void)snprintf(as.base_sha256, sizeof(as.base_sha256), "%s", writing->sha256);
	error = 0;
	if (as.object == NULL || as.base == NULL || as.parent == NULL || as.name == NULL)
		error = ENOMEM;
	if (error == 0 && different == 0) {
		error = cl_store_modify(account->store, &as, &write);
		if (error == EEXIST) {
			/* Another file writes the same thing. */
			different = 1;
			error = 0;
		}
	}
	if (error == 0 && different != 0)
		error = mount_write_fork(mount, writing, &as, fresh, room);
	cl_write_clear(&write);

	/* The number the program has goes with the bytes it writes. */
	object = fresh[0] != '\0' ? fresh : writing->object;
	if (error == 0)
		error = cl_account_sync_locked(account);
	if (error == 0 && cl_tree_get(account->tree, object, &seen) == 0 && seen.node != writing->node)
		(void)cl_tree_take(account->tree, object, writing->node);
	cl_account_unlock(account);
	cl_write_clear(&as);
	return error;
}

/*
 * Writes a content as a new thing beside the one of its name, so that both
 * keep their bytes.  Called with the account locked.
 */
static int
mount_write_fork(
	struct cl_mount *mount,
	const struct mount_writing *writing,
	const struct cl_write *as,
	char *fresh,
	size_t room)
{
	struct cl_account *account;
	struct cl_write forked;
	struct cl_write write;
	struct cl_seen seen;
	char name[256];
	char object[64];
	char empty[1];
	char uuid[37];
	unsigned index;
	int error;

	account = mount->account;
	empty[0] = '\0';

	/* The first free name of the conflict's kind. */
	for (index = 1U; index <= MOUNT_CONFLICT_MAX; index++) {
		cl_engine_conflict_name(account, as->name, 0, index, name);
		error = cl_tree_find(account->tree, as->parent, name, &seen);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
	}
	if (index > MOUNT_CONFLICT_MAX)
		return EIO;
	error = mount_new_uuid(uuid);
	if (error != 0)
		return error;
	(void)snprintf(object, sizeof(object), "new-%s", uuid);

	/* A new thing at the service, from the bytes it began with. */
	forked = *as;
	forked.object = object;
	forked.base = empty;
	forked.name = name;
	forked.file = writing->file;
	memset(&write, 0, sizeof(write));
	error = cl_store_modify(account->store, &forked, &write);
	cl_write_clear(&write);
	if (error != 0)
		return error;
	(void)snprintf(fresh, room, "%s", object);

	/* Succeeded: the content writes a thing of its own. */
	return 0;
}

/* Copies what MODIFY needs of a content; called with mount->lock held. */
static int
mount_writing_copy(
	const struct cl_open *open_content,
	struct mount_writing *writing)
{
	writing->node = open_content->node;
	writing->file = open_content->file;
	writing->object = strdup(open_content->object);
	writing->version = strdup(open_content->version);
	writing->parent = strdup(open_content->parent);
	writing->name = strdup(open_content->name);
	memcpy(writing->sha256, open_content->sha256, sizeof(writing->sha256));
	if (writing->object == NULL || writing->version == NULL ||
	    writing->parent == NULL || writing->name == NULL) {
		mount_writing_clear(writing);
		return ENOMEM;
	}
	return 0;
}

/* Frees the strings of a copy. */
static void
mount_writing_clear(
	struct mount_writing *writing)
{
	free(writing->object);
	free(writing->version);
	free(writing->parent);
	free(writing->name);
	memset(writing, 0, sizeof(*writing));
}

/* Lets go of a content a request held; one released meanwhile is finished. */
static void
mount_write_unpin(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	int finished;

	(void)pthread_mutex_lock(&mount->lock);
	open_content->users--;
	finished = open_content->released != 0 && open_content->users == 0U;
	(void)pthread_cond_broadcast(&mount->left);
	(void)pthread_mutex_unlock(&mount->lock);
	if (finished != 0)
		cl_mount_content_finish(mount, open_content);
}

/*
 * EEXIST when the folder has the name, or, at a service that folds case, one
 * that differs from it only by case.  Called with the account locked.
 */
static int
mount_name_free(
	struct cl_account *account,
	const char *parent,
	const char *name)
{
	struct cl_seen seen;
	size_t at;
	int error;

	error = cl_tree_find(account->tree, parent, name, &seen);
	if (error == 0)
		return EEXIST;
	if (error != ENOENT)
		return error;
	if (account->remote->same_folded == 0)
		return 0;
	at = 0U;
	for (;;) {
		error = cl_tree_each(account->tree, parent, &at, &seen);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		if (cl_name_same_folded(seen.name, name) != 0)
			return EEXIST;
	}

	/* Succeeded: the name is free. */
	return 0;
}

/*
 * Gives a thing the modification time a program set.  Called with the account
 * locked.
 */
static int
mount_set_time(
	struct cl_mount *mount,
	const struct cl_seen *seen,
	int64_t modified)
{
	struct cl_account *account;
	const struct cl_change *entry;
	struct cl_write write;
	const char *parent;
	const char *shown;
	char *object;
	size_t at;
	int waiting;
	int service;
	int writing;
	int folder;
	int error;

	account = mount->account;
	object = strdup(seen->object);
	if (object == NULL)
		return ENOMEM;
	folder = seen->kind == CL_FOLDER;

	/* A change for the thing the service has or is to have. */
	at = 0U;
	waiting = cl_order_of(account->order, object, &at, &entry) == 0;
	service = cl_tree_service_at(account->tree, object, &parent, &shown) == 0;
	error = 0;
	if (waiting || service)
		error = mount_add_move(account, object, folder, modified);

	/* And for the write not settled yet, and its file. */
	writing = 0;
	if (error == 0) {
		error = cl_store_write_of(account->store, object, &write);
		if (error == 0)
			writing = 1;
		if (error == ENOENT)
			error = 0;
	}
	if (error == 0 && writing != 0) {
		write.modified = modified;
		error = cl_store_write_changed(account->store, &write);
		if (error == 0)
			error = mount_file_time(mount, write.file, modified);
	}
	if (writing != 0)
		cl_write_clear(&write);
	if (error == 0)
		error = cl_account_sync_locked(account);
	free(object);
	return error;
}

/* Adds a change of only the modification time. */
static int
mount_add_move(
	struct cl_account *account,
	const char *object,
	int folder,
	int64_t modified)
{
	struct ol_change change;
	struct cl_edit edit;
	uint64_t sequence;
	char empty[1];
	int error;

	memset(&change, 0, sizeof(change));
	error = mount_new_uuid(change.uuid);
	if (error != 0)
		return error;
	empty[0] = '\0';
	change.object = (char *)object;
	change.base = empty;
	memset(&edit, 0, sizeof(edit));
	edit.op = CL_MOVE;
	edit.folder = folder;
	edit.modified = modified;
	sequence = 0ULL;
	error = cl_engine_add(account, &change, &edit, &sequence);
	if (error != 0)
		return error;

	/* Succeeded: the time waits to be sent. */
	return 0;
}

/* Sets the modification time of a write's file, which an OPEN hands out. */
static int
mount_file_time(
	struct cl_mount *mount,
	uint64_t file,
	int64_t modified)
{
	struct timespec times[2];
	int descriptor;
	int shared;
	int error;

	descriptor = -1;
	shared = 0;
	error = cl_store_open_write(mount->account->store, file, &descriptor, &shared);
	if (error != 0)
		return error;
	memset(times, 0, sizeof(times));
	times[0].tv_nsec = UTIME_OMIT;
	times[1].tv_sec = (time_t)modified;
	error = 0;
	if (futimens(descriptor, times) != 0)
		error = errno;
	(void)close(descriptor);
	return error;
}

/* A random uuid, for a new thing's id and a change. */
static int
mount_new_uuid(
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
 * Settles, on the mount's thread and ahead of others, a write an OPEN that
 * truncates waits for.  ENOSPC when the disk has no room for it, EBUSY when it
 * could not be settled in time.
 */
static int
mount_truncate_settle(
	struct cl_mount *mount,
	const char *object)
{
	struct cl_settle *entry;
	struct cl_settle *other;
	struct cl_write write;
	struct timespec until;
	uint64_t file;
	int failed;
	int waited;
	int error;

	/* Nothing to do without a write of the thing. */
	error = cl_store_write_of(mount->account->store, object, &write);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	file = write.file;
	cl_write_clear(&write);
	mount_until(&until, MOUNT_TRUNCATE_WAIT_MS);

	/* Puts it first, setting aside what the thread works on. */
	(void)pthread_mutex_lock(&mount->lock);

	entry = mount_settle_get_locked(mount, file);
	if (entry == NULL) {
		(void)pthread_mutex_unlock(&mount->lock);
		return ENOMEM;
	}
	entry->queued = 1;
	entry->urgent = 1;
	entry->error = 0;
	entry->due = cl_account_mono_now(mount->account);
	if (mount->settling != 0ULL && mount->settling != file) {
		other = mount_settle_find_locked(mount, mount->settling);
		if (other != NULL && other->running != 0 && other->cancel != NULL)
			ol_cancel_set(other->cancel);
	}
	(void)pthread_cond_broadcast(&mount->settle_work);

	/* Waits until it is done, has failed, or too long. */
	waited = 0;
	while (waited != ETIMEDOUT && mount->closing == 0) {
		entry = mount_settle_find_locked(mount, file);
		if (entry == NULL || (entry->queued == 0 && entry->running == 0))
			break;
		if (entry->running == 0 && entry->error != 0)
			break;
		waited = pthread_cond_timedwait(&mount->left, &mount->lock, &until);
	}
	entry = mount_settle_find_locked(mount, file);
	failed = entry != NULL ? entry->error : 0;

	(void)pthread_mutex_unlock(&mount->lock);

	/* The write is gone, or why it is not. */
	error = cl_store_write_of(mount->account->store, object, &write);
	if (error == ENOENT)
		return 0;
	if (error == 0)
		cl_write_clear(&write);
	if (failed == ENOSPC || failed == EDQUOT)
		return ENOSPC;
	return EBUSY;
}

/*
 * Marks a file as being settled, after any settle of it at work, unless a
 * content holds it.  Called with choosing held.
 */
static int
mount_settle_claim(
	struct cl_mount *mount,
	uint64_t file,
	int *unused,
	struct ol_cancel **cancel)
{
	struct cl_settle *entry;
	struct ol_cancel *made;
	int held;
	int error;

	made = NULL;
	error = ol_cancel_new(&made);
	if (error != 0)
		return error;

	(void)pthread_mutex_lock(&mount->lock);

	entry = mount_settle_find_locked(mount, file);
	while (entry != NULL && entry->running != 0) {
		(void)pthread_cond_wait(&mount->left, &mount->lock);
		entry = mount_settle_find_locked(mount, file);
	}
	error = 0;
	held = mount_holds_locked(mount, file);
	if (held != 0) {
		/* Its RELEASE queues it again. */
		if (entry != NULL) {
			entry->queued = 0;
			entry->urgent = 0;
		}
		error = EBUSY;
	}
	if (error == 0)
		entry = mount_settle_get_locked(mount, file);
	if (error == 0 && entry == NULL)
		error = ENOMEM;
	if (error == 0) {
		entry->running = 1;
		entry->queued = 0;
		entry->urgent = 0;
		entry->cancel = made;
		*unused = entry->unused;
		*cancel = made;
		made = NULL;
	}
	(void)pthread_cond_broadcast(&mount->left);

	(void)pthread_mutex_unlock(&mount->lock);

	if (made != NULL)
		ol_cancel_free(made);
	return error;
}

/*
 * Settles a claimed file and records how it went: done ones leave the list,
 * cancelled ones are due at once, and failed ones after five minutes.
 */
static int
mount_settle_run(
	struct cl_mount *mount,
	uint64_t file,
	int unused,
	struct ol_cancel *cancel)
{
	struct cl_store_result result;
	struct cl_settle *entry;
	int error;

	memset(&result, 0, sizeof(result));
	error = cl_store_finish(mount->account->store, file, unused, cancel, &result);
	if (error == ENOENT)
		error = 0;

	(void)pthread_mutex_lock(&mount->lock);

	entry = mount_settle_find_locked(mount, file);
	if (entry != NULL) {
		entry->running = 0;
		entry->cancel = NULL;
		if (error == 0 && entry->queued == 0) {
			mount_settle_remove_locked(mount, entry);
		} else if (error == 0) {
			entry->error = 0;
		} else if (error == ECANCELED) {
			entry->queued = 1;
			entry->due = cl_account_mono_now(mount->account);
		} else {
			entry->error = error;
			entry->word = error == ENOSPC || error == EDQUOT ? "disk" : "source";
			entry->queued = 1;
			entry->urgent = 0;
			entry->due = cl_account_mono_now(mount->account) + MOUNT_SETTLE_RETRY_MS;
		}
	}
	/* A write that went may have made room for the failed ones. */
	if (error == 0)
		mount_settle_retry_locked(mount);
	(void)pthread_cond_broadcast(&mount->left);
	(void)pthread_cond_broadcast(&mount->settle_work);

	(void)pthread_mutex_unlock(&mount->lock);

	ol_cancel_free(cancel);
	return error;
}

/* Settles what is due, one file at a time, until the mount closes. */
static void *
mount_settle_thread(
	void *argument)
{
	struct cl_mount *mount;
	struct cl_settle *entry;
	struct cl_settle *pick;
	struct timespec until;
	uint64_t file;
	int64_t now;

	mount = (struct cl_mount *)argument;
	(void)pthread_mutex_lock(&mount->lock);

	while (mount->closing == 0) {
		/* The one an OPEN waits for first, else any that is due. */
		now = cl_account_mono_now(mount->account);
		pick = NULL;
		for (entry = mount->settles; entry != NULL; entry = entry->next) {
			if (entry->queued == 0 || entry->running != 0)
				continue;
			if (entry->urgent == 0 && entry->due > now)
				continue;
			if (pick == NULL || (entry->urgent != 0 && pick->urgent == 0))
				pick = entry;
		}
		if (pick == NULL) {
			mount_until(&until, MOUNT_SETTLE_TICK_MS);
			(void)pthread_cond_timedwait(&mount->settle_work, &mount->lock, &until);
			continue;
		}
		file = pick->file;
		mount->settling = file;
		(void)pthread_mutex_unlock(&mount->lock);

		(void)cl_mount_settle(mount, file);

		(void)pthread_mutex_lock(&mount->lock);
		mount->settling = 0ULL;
		(void)pthread_cond_broadcast(&mount->left);
	}

	(void)pthread_mutex_unlock(&mount->lock);
	return NULL;
}

/* The entry of a file, or NULL; with mount->lock held. */
static struct cl_settle *
mount_settle_find_locked(
	struct cl_mount *mount,
	uint64_t file)
{
	struct cl_settle *entry;

	for (entry = mount->settles; entry != NULL; entry = entry->next) {
		if (entry->file == file)
			return entry;
	}
	return NULL;
}

/* The entry of a file, made if there is none; NULL without memory. */
static struct cl_settle *
mount_settle_get_locked(
	struct cl_mount *mount,
	uint64_t file)
{
	struct cl_settle *entry;
	struct cl_settle **link;

	entry = mount_settle_find_locked(mount, file);
	if (entry != NULL)
		return entry;
	entry = calloc(1U, sizeof(*entry));
	if (entry == NULL)
		return NULL;
	entry->file = file;

	/* At the end, so that files are settled in the order they came. */
	for (link = &mount->settles; *link != NULL; link = &(*link)->next)
		;
	*link = entry;
	return entry;
}

/* Takes an entry out of the list and frees it; with mount->lock held. */
static void
mount_settle_remove_locked(
	struct cl_mount *mount,
	struct cl_settle *entry)
{
	struct cl_settle **link;

	for (link = &mount->settles; *link != NULL && *link != entry; link = &(*link)->next)
		;
	if (*link != NULL)
		*link = entry->next;
	free(entry);
}

/* Makes every failed settle due now; with mount->lock held. */
static void
mount_settle_retry_locked(
	struct cl_mount *mount)
{
	struct cl_settle *entry;

	for (entry = mount->settles; entry != NULL; entry = entry->next) {
		if (entry->error != 0 && entry->running == 0) {
			entry->queued = 1;
			entry->due = cl_account_mono_now(mount->account);
		}
	}
}

/* Reports 1 when a content of the table holds the file; with mount->lock held. */
static int
mount_holds_locked(
	const struct cl_mount *mount,
	uint64_t file)
{
	const struct cl_open *open_content;

	for (open_content = mount->opens; open_content != NULL; open_content = open_content->next) {
		if (open_content->file == file)
			return 1;
	}
	for (open_content = mount->jobs; open_content != NULL; open_content = open_content->next) {
		if (open_content->file == file)
			return 1;
	}
	return 0;
}

/* The monotonic time that many milliseconds from now. */
static void
mount_until(
	struct timespec *until,
	int milliseconds)
{
	(void)clock_gettime(CLOCK_MONOTONIC, until);
	until->tv_sec += milliseconds / 1000;
	until->tv_nsec += (long)(milliseconds % 1000) * 1000000L;
	if (until->tv_nsec >= 1000000000L) {
		until->tv_sec++;
		until->tv_nsec -= 1000000000L;
	}
}
