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
 * A name made, removed or moved is a change of the queue at once, under one
 * lock of the account.  A thing the service never had is only forgotten: its
 * MAKE is discarded, or followed by a removal when an earlier try may have
 * arrived.  A content whose name is removed goes on as a file of its own.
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
#include "userland/desktop/cloudsync/item.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/names.h"
#include "userland/desktop/cloudsync/numbers.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/remote.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/tls.h"

/* How long a file made and not opened waits before it is settled. */
#define MOUNT_CREATE_SETTLE_MS	10000

/* How long a settle that failed waits before it is tried again. */
#define MOUNT_SETTLE_RETRY_MS	300000

/* How long an OPEN that truncates waits for the write before it to be settled. */
#define MOUNT_TRUNCATE_WAIT_MS	25000

/* The last index of a name for bytes that could not go on under their own. */
#define MOUNT_CONFLICT_MAX	99U

/* Where a test kills the daemon inside a rename, or holds it up inside an OPEN. */
#ifdef CL_MOUNT_TEST_HOOKS
extern void cl_mount_test_stop_hook(const char *tag);
#define CL_MOUNT_STOP(tag)	cl_mount_test_stop_hook(tag)
#else
#define CL_MOUNT_STOP(tag)	((void)0)
#endif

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
 * The versions a removal or a replacement accepts besides its base: what the
 * changes still waiting on the thing may have left at the service.
 */
struct mount_sent {
	char *versions[CL_SENT_MAX];	/* oldest first */
	unsigned count;
};

/*
 * A rename onto another file: what is moved, what it lands on (D) and the
 * thing whose name it takes over (T, D itself but when D is only a write).
 */
struct mount_taking {
	const char *object;		/* what is renamed */
	const char *parent;		/* the folder it goes into */
	const char *name;		/* the name it gets */
	const char *landed;		/* D */
	const char *target;		/* T */
	char version[513];		/* T's version when the change is made */
	struct cl_write write;		/* the write of what is renamed */
	int writing;
	struct cl_write landed_write;	/* D's write */
	int landed_writing;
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
static int mount_write_modify(struct cl_mount *mount, const struct cl_open *open_content, const struct mount_writing *writing, char *fresh, size_t room);
static int mount_write_fork(struct cl_mount *mount, const struct mount_writing *writing, const struct cl_write *as, char *fresh, size_t room);
static int mount_writing_copy(const struct cl_open *open_content, struct mount_writing *writing);
static void mount_writing_clear(struct mount_writing *writing);
static void mount_write_unpin(struct cl_mount *mount, struct cl_open *open_content);
static int mount_name_free(struct cl_account *account, const char *parent, const char *name, const char *except);
static int mount_add_folder(struct cl_account *account, const char *object, const char *parent, const char *name);
static int mount_find_removable(struct cl_mount *mount, uint64_t directory, const char *name, int folder, char **object, uint64_t *node);
static int mount_rename_find(struct cl_account *account, uint64_t from, const char *name, uint64_t to, const char *new_name, char **object, char **parent, uint64_t *node, uint64_t *target);
static int mount_remove_name(struct cl_mount *mount, struct userfs_call *call, uint64_t directory, const char *name, int folder);
static int mount_folder_empty(struct cl_account *account, const char *object);
static int mount_move(struct cl_mount *mount, const char *object, int folder, const char *parent, const char *name);
static int mount_add_move_to(struct cl_account *account, const char *object, int folder, const char *parent, const char *name);
static int mount_unmake(struct cl_account *account, const char *object, int folder);
static int mount_add_remove(struct cl_account *account, const char *object, const char *base, const struct mount_sent *sent, int folder, int tree);
static int mount_add_removal_of(struct cl_account *account, const char *object, int folder, int tree);
static int mount_service_version(struct cl_account *account, const char *object, char out[513]);
static int mount_pending_versions(struct cl_account *account, const char *object, struct mount_sent *sent, int *making, int *pending);
static int mount_sent_add(struct mount_sent *sent, const char *version);
static void mount_sent_clear(struct mount_sent *sent);
static void mount_gone(struct cl_mount *mount, uint64_t node);
static int mount_replace_folder(struct cl_mount *mount, const char *object, const char *landed, const char *parent, const char *name);
static int mount_take_over(struct cl_mount *mount, const char *object, const char *landed, const char *parent, const char *name);
static int mount_take_over_write(struct cl_mount *mount, struct mount_taking *taking);
static int mount_take_over_making(struct cl_mount *mount, struct mount_taking *taking);
static int mount_take_over_service(struct cl_mount *mount, struct mount_taking *taking);
static int mount_drop_landed(struct cl_mount *mount, struct mount_taking *taking);
static int mount_current_version(struct cl_account *account, const char *object, char out[513]);
static int mount_content_change(struct cl_account *account, const struct mount_taking *taking, char version[513]);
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
static void mount_settle_due_locked(struct cl_mount *mount, struct cl_settle *entry, int64_t delay);
static void mount_settle_wait_locked(struct cl_mount *mount, int64_t now);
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
 * Stops the account's writing, or lets it go on.  While stopped, every writing
 * request answers EROFS and the settling thread settles nothing of its own, so
 * that what is only on this computer stays as it is.  Reading goes on.
 */
void
cl_mount_hold(
	struct cl_mount *mount,
	int on)
{
	if (mount == NULL)
		return;

	/* The settling thread is woken to go on, or to sleep. */
	(void)pthread_mutex_lock(&mount->lock);

	mount->held = on;
	(void)pthread_cond_broadcast(&mount->settle_work);

	(void)pthread_mutex_unlock(&mount->lock);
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
		error = mount_name_free(account, parent, name, NULL);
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
 * MKDIR: a new folder, a change of the queue before the answer.
 */
int
cl_mount_mkdir(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name,
	uint32_t mode)
{
	struct cl_mount *mount;
	struct cl_account *account;
	struct userfs_attr attr;
	struct cl_seen seen;
	char object[64];
	char uuid[37];
	char *parent;
	uint64_t node;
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

	/* The folder and a free name, and the change, under one lock. */
	parent = NULL;
	node = 0U;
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
		error = mount_name_free(account, parent, name, NULL);
	if (error == 0)
		error = mount_add_folder(account, object, parent, name);
	if (error == 0)
		error = cl_tree_get(account->tree, object, &seen);
	if (error == 0)
		node = seen.node;
	cl_account_unlock(account);
	free(parent);

	if (error == 0)
		error = cl_mount_node_answer(mount, node, &attr);
	if (error != 0)
		return cl_mount_errno(error);
	cl_numbers_note(mount->numbers, node, object);
	(void)userfs_answer_attr(call, &attr);

	/* Answered. */
	return 0;
}

/*
 * UNLINK: a file's name goes.  A content a program has open goes on.
 */
int
cl_mount_unlink(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name)
{
	int error;

	error = mount_remove_name((struct cl_mount *)context, call, directory, name, 0);
	if (error != 0)
		return cl_mount_errno(error);

	/* Answered. */
	return 0;
}

/*
 * RMDIR: an empty folder's name goes.
 */
int
cl_mount_rmdir(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name)
{
	int error;

	error = mount_remove_name((struct cl_mount *)context, call, directory, name, 1);
	if (error != 0)
		return cl_mount_errno(error);

	/* Answered. */
	return 0;
}

/*
 * RENAME.
 */
int
cl_mount_rename_call(
	void *context,
	struct userfs_call *call,
	uint64_t from,
	const char *name,
	uint64_t to,
	const char *new_name,
	uint32_t flags)
{
	struct cl_mount *mount;
	struct cl_account *account;
	struct userfs_attr attr;
	char *object;
	char *parent;
	uint64_t node;
	uint64_t target;
	uint64_t stopped;
	uint64_t replaced;
	int noreplace;
	int error;

	mount = (struct cl_mount *)context;
	account = mount->account;
	if (mount->held != 0)
		return EROFS;
	noreplace = (flags & USERFS_RENAME_NOREPLACE) != 0U;

	/*
	 * What is renamed, where to, and what has the name there.  A write that
	 * is settled meanwhile gives its name to another object, so all of it
	 * is looked up again under the same lock the rename is made with.
	 */
	stopped = 0U;
	replaced = 0U;
	for (;;) {
		object = NULL;
		parent = NULL;
		cl_account_lock(account);
		error = mount_rename_find(account, from, name, to, new_name, &object, &parent, &node, &target);
		if (error != 0 || target == 0U || target == stopped)
			break;

		/* The bytes being fetched for a replaced file are not wanted. */
		cl_account_unlock(account);
		free(object);
		free(parent);
		cl_mount_job_stop(mount, target);
		stopped = target;
	}
	if (error == 0)
		error = cl_mount_rename(mount, object, parent, new_name, noreplace, &replaced);
	cl_account_unlock(account);
	free(object);
	free(parent);
	if (error == 0)
		error = cl_mount_node_answer(mount, node, &attr);
	if (error != 0)
		return cl_mount_errno(error);
	(void)userfs_answer_rename(call, &attr, replaced, 0U);

	/* Answered. */
	return 0;
}

/*
 * Takes the name of a thing away: a removal for one the service has or is to
 * have, or only forgetting one it never had.  A write of it is dropped, after
 * the changes are in.  Called with the account locked.
 */
int
cl_mount_remove(
	struct cl_mount *mount,
	const char *object,
	int tree)
{
	struct cl_account *account;
	struct cl_write write;
	struct cl_seen seen;
	const char *service_parent;
	const char *service_name;
	uint64_t node;
	int writing;
	int folder;
	int making;
	int pending;
	int service;
	int error;

	account = mount->account;
	if (mount->held != 0)
		return EROFS;
	error = cl_tree_get(account->tree, object, &seen);
	if (error != 0)
		return error;
	node = seen.node;
	folder = seen.kind == CL_FOLDER;

	/* The write of it, if any. */
	writing = 0;
	memset(&write, 0, sizeof(write));
	error = cl_store_write_of(account->store, object, &write);
	if (error == 0)
		writing = 1;
	else if (error != ENOENT)
		return error;

	/* What the write was to replace goes first, or it would show again. */
	error = 0;
	if (writing != 0 && write.replaces != NULL && write.replaces[0] != '\0')
		error = mount_add_remove(account, write.replaces, write.replaces_version, NULL, 0, 0);

	/* Then the thing: where the service has it or is to have it. */
	making = 0;
	pending = 0;
	if (error == 0)
		error = mount_pending_versions(account, object, NULL, &making, &pending);
	service = cl_tree_service_at(account->tree, object, &service_parent, &service_name) == 0;
	if (error == 0 && making != 0 && service == 0)
		error = mount_unmake(account, object, folder);
	else if (error == 0 && (service != 0 || pending != 0))
		error = mount_add_removal_of(account, object, folder, tree);
	if (error == 0)
		error = cl_account_sync_locked(account);

	/* The write goes once the changes are in. */
	if (error == 0 && writing != 0)
		error = cl_store_drop(account->store, write.file, CL_WHY_REMOVED);
	if (writing != 0)
		cl_write_clear(&write);
	if (error == 0)
		error = cl_account_sync_locked(account);
	if (error == 0)
		mount_gone(mount, node);
	return error;
}

/*
 * Gives a thing another name, in another folder or the same.  Called with the
 * account locked.
 */
int
cl_mount_rename(
	struct cl_mount *mount,
	const char *object,
	const char *parent,
	const char *name,
	int noreplace,
	uint64_t *replaced)
{
	struct cl_account *account;
	struct cl_seen seen;
	struct cl_seen into;
	struct cl_seen target;
	char *moved;
	char *landed;
	char *folder_object;
	uint64_t node;
	int folder;
	int same;
	int below;
	int error;

	account = mount->account;
	if (replaced != NULL)
		*replaced = 0U;
	if (mount->held != 0)
		return EROFS;

	/* What is moved and where to. */
	error = cl_tree_get(account->tree, object, &seen);
	if (error != 0)
		return error;
	folder = seen.kind == CL_FOLDER;
	error = cl_tree_get(account->tree, parent, &into);
	if (error != 0)
		return error;
	if (into.kind != CL_FOLDER)
		return ENOTDIR;
	if (seen.read_only != 0 || into.read_only != 0)
		return EACCES;
	if (folder != 0) {
		below = cl_tree_below(account->tree, into.object, seen.object);
		if (below != 0)
			return EINVAL;
	}

	/* Who has the name there. */
	error = cl_tree_find(account->tree, into.object, name, &target);
	if (error == ENOENT) {
		/* A name a folding service would take for another's is taken. */
		error = mount_name_free(account, into.object, name, seen.object);
		if (error != 0)
			return error;
		return mount_move(mount, seen.object, folder, into.object, name);
	}
	if (error != 0)
		return error;
	same = strcmp(target.object, object);
	if (same == 0)
		return 0;
	if (noreplace != 0)
		return EEXIST;
	if (folder != 0 && target.kind != CL_FOLDER)
		return ENOTDIR;
	if (folder == 0 && target.kind == CL_FOLDER)
		return EISDIR;
	if (target.kind == CL_DOCUMENT || target.kind == CL_SHORTCUT)
		return EPERM;
	if (target.read_only != 0)
		return EACCES;
	if (target.kind == CL_FOLDER && mount_folder_empty(account, target.object) == 0)
		return ENOTEMPTY;

	/* The strings are the tree's, which the changes below alter. */
	node = target.node;
	moved = strdup(seen.object);
	landed = strdup(target.object);
	folder_object = strdup(into.object);
	error = 0;
	if (moved == NULL || landed == NULL || folder_object == NULL)
		error = ENOMEM;
	if (error == 0 && folder != 0)
		error = mount_replace_folder(mount, moved, landed, folder_object, name);
	else if (error == 0)
		error = mount_take_over(mount, moved, landed, folder_object, name);
	free(moved);
	free(landed);
	free(folder_object);
	if (error != 0)
		return error;

	/* Succeeded: the content of what had the name goes on apart. */
	mount_gone(mount, node);
	if (replaced != NULL)
		*replaced = node;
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
	CL_MOUNT_STOP("open_emptied");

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
 * Tells whether the kernel holds the file of a write open, and the errno value
 * of the last try to finish it that failed.  Both are 0 for a file it does not
 * know.  Only the lock is taken.
 */
void
cl_mount_write_state(
	struct cl_mount *mount,
	uint64_t file,
	int *open,
	int *error)
{
	const struct cl_settle *entry;

	*error = 0;
	(void)pthread_mutex_lock(&mount->lock);

	/* A content not released yet, or released with its last bytes still to come. */
	*open = mount_holds_locked(mount, file);

	/* The failure its settling keeps until a try succeeds. */
	entry = mount_settle_find_locked(mount, file);
	if (entry != NULL)
		*error = entry->error;

	(void)pthread_mutex_unlock(&mount->lock);
}

/*
 * Keeps every OPEN from taking a file until cl_mount_chosen, so that a write
 * found closed stays closed while it is given up.  Taken before the account's
 * lock.  EBUSY when an OPEN is still at work after that many milliseconds; -1
 * waits for it.
 */
int
cl_mount_choose(
	struct cl_mount *mount,
	int milliseconds)
{
	struct timespec until;
	int error;

	if (milliseconds < 0) {
		(void)pthread_mutex_lock(&mount->choosing);
		return 0;
	}
	(void)clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += milliseconds / 1000;
	until.tv_nsec += (long)(milliseconds % 1000) * 1000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}
	error = pthread_mutex_timedlock(&mount->choosing, &until);
	if (error == ETIMEDOUT)
		return EBUSY;
	return error;
}

/* Lets OPENs take files again. */
void
cl_mount_chosen(
	struct cl_mount *mount)
{
	(void)pthread_mutex_unlock(&mount->choosing);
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
			entry->urgent = 0;
			mount_settle_due_locked(mount, entry, MOUNT_SETTLE_RETRY_MS);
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
		if (entry != NULL && entry->running == 0)
			mount_settle_due_locked(mount, entry, 0);
		(void)pthread_mutex_unlock(&mount->lock);
	}

	/* And what failed. */
	(void)pthread_mutex_lock(&mount->lock);
	mount_settle_retry_locked(mount);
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
		mount_settle_due_locked(mount, entry, delay);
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
 * A settle asks the queue about a write that stands for another thing: the
 * write's number is kept, to pass to that thing once the write is gone, so the
 * file under the name keeps the number a program knows.  Called with the
 * account locked, which the store holds until its unlock.
 */
void
cl_mount_standing_note(
	struct cl_account *account,
	const struct cl_write *write)
{
	struct cl_mount *mount;
	struct cl_seen seen;

	mount = account->hooks.context;
	if (mount == NULL || write->replaces == NULL || write->replaces[0] == '\0' ||
	    strcmp(write->object, write->replaces) == 0)
		return;
	if (cl_tree_get(account->tree, write->object, &seen) != 0)
		return;
	mount->standing_object = strdup(write->object);
	mount->standing_target = strdup(write->replaces);
	if (mount->standing_object != NULL && mount->standing_target != NULL)
		mount->standing_node = seen.node;
}

/*
 * The store gives the account lock back: a noted write that is gone passes its
 * number to the thing it stood for.  Called with the account locked.
 */
void
cl_mount_standing_unlock(
	struct cl_account *account)
{
	struct cl_mount *mount;
	struct cl_seen seen;

	mount = account->hooks.context;
	if (mount == NULL)
		return;
	if (mount->standing_node != 0ULL && cl_account_sync_locked(account) == 0 &&
	    cl_tree_get(account->tree, mount->standing_object, &seen) == ENOENT)
		(void)cl_tree_take(account->tree, mount->standing_target, mount->standing_node);

	/* One note for each lock of the store. */
	free(mount->standing_object);
	free(mount->standing_target);
	mount->standing_object = NULL;
	mount->standing_target = NULL;
	mount->standing_node = 0ULL;
}

/*
 * Names the new thing that a write goes on as when the machine went down
 * with it unfinished: "name (restored date).ext" beside where it was, so the
 * thing it was writing keeps the bytes it had.  cl_store_recover calls this
 * with its own lock held, so this asks neither the store nor the account for
 * anything that locks.
 */
int
cl_mount_restored(
	void *context,
	const struct cl_write *write,
	char fresh[64],
	char name[256])
{
	struct cl_mount *mount;
	struct tm local;
	char uuid[37];
	char word[32];
	char what[128];
	time_t when;
	int error;

	mount = context;
	if (mount == NULL || write == NULL || write->name == NULL)
		return EINVAL;
	error = mount_new_uuid(uuid);
	if (error != 0)
		return error;

	/* The time it was restored, in the machine's own zone. */
	when = (time_t)cl_account_wall_now(mount->account);
	memset(&local, 0, sizeof(local));
	if (localtime_r(&when, &local) == NULL)
		(void)gmtime_r(&when, &local);
	cl_account_word(mount->account, CL_WORD_RESTORED, word, sizeof(word));
	(void)snprintf(what, sizeof(what), "%s %04d-%02d-%02d %02d.%02d", word,
	    local.tm_year + 1900, local.tm_mon + 1, local.tm_mday, local.tm_hour, local.tm_min);

	(void)snprintf(fresh, 64U, "new-%s", uuid);
	cl_name_beside(write->name, 0, what, name);

	/* Succeeded: the store writes it under this name from now on. */
	return 0;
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
	error = mount_write_modify(mount, open_content, &writing, fresh, sizeof(fresh));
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
	const struct cl_open *open_content,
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
	int gone;
	int error;

	account = mount->account;
	memset(&as, 0, sizeof(as));
	memset(&write, 0, sizeof(write));
	cl_account_lock(account);

	/* The name may have been removed since the request began. */
	(void)pthread_mutex_lock(&mount->lock);
	gone = open_content->gone;
	(void)pthread_mutex_unlock(&mount->lock);
	if (gone != 0) {
		error = cl_store_let_go(account->store, writing->file);
		cl_account_unlock(account);
		return error;
	}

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
 * that differs from it only by case; except (may be NULL) is a thing whose
 * name does not count.  Called with the account locked.
 */
static int
mount_name_free(
	struct cl_account *account,
	const char *parent,
	const char *name,
	const char *except)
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
		if (except != NULL && strcmp(seen.object, except) == 0)
			continue;
		if (cl_name_same_folded(seen.name, name) != 0)
			return EEXIST;
	}

	/* Succeeded: the name is free. */
	return 0;
}

/* Adds the MAKE of a folder. */
static int
mount_add_folder(
	struct cl_account *account,
	const char *object,
	const char *parent,
	const char *name)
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
	edit.op = CL_MAKE;
	edit.folder = 1;
	edit.parent = (char *)parent;
	edit.name = (char *)name;
	edit.modified = cl_account_wall_now(account);
	sequence = 0ULL;
	error = cl_engine_add(account, &change, &edit, &sequence);
	if (error != 0)
		return error;

	/* Succeeded: the folder waits to be made. */
	return 0;
}

/*
 * The thing of a name that UNLINK (folder 0) or RMDIR (folder 1) may remove.
 * object is the caller's to free.  Called with the account locked.
 */
static int
mount_find_removable(
	struct cl_mount *mount,
	uint64_t directory,
	const char *name,
	int folder,
	char **object,
	uint64_t *node)
{
	struct cl_account *account;
	struct cl_seen dir;
	struct cl_seen seen;
	int error;

	account = mount->account;
	*object = NULL;
	error = cl_tree_node(account->tree, directory, &dir);
	if (error == ENOENT)
		error = ESTALE;
	if (error == 0 && dir.kind != CL_FOLDER)
		error = ENOTDIR;
	if (error == 0 && dir.read_only != 0)
		error = EACCES;
	if (error == 0)
		error = cl_tree_find(account->tree, dir.object, name, &seen);
	if (error == 0 && folder == 0 && seen.kind == CL_FOLDER)
		error = EISDIR;
	if (error == 0 && folder != 0 && seen.kind != CL_FOLDER)
		error = ENOTDIR;
	if (error == 0 && (seen.kind == CL_DOCUMENT || seen.kind == CL_SHORTCUT))
		error = EPERM;
	if (error == 0 && seen.read_only != 0)
		error = EACCES;
	if (error == 0 && folder != 0 && mount_folder_empty(account, seen.object) == 0)
		error = ENOTEMPTY;
	if (error == 0) {
		*node = seen.node;
		*object = strdup(seen.object);
		if (*object == NULL)
			error = ENOMEM;
	}
	return error;
}

/*
 * What a RENAME names, the folder it goes to and what has the new name (0:
 * nothing).  Called with the account locked; object and parent are the
 * caller's to free.
 */
static int
mount_rename_find(
	struct cl_account *account,
	uint64_t from,
	const char *name,
	uint64_t to,
	const char *new_name,
	char **object,
	char **parent,
	uint64_t *node,
	uint64_t *target)
{
	struct cl_seen seen;
	int error;

	*object = NULL;
	*parent = NULL;
	*node = 0U;
	*target = 0U;
	error = cl_tree_node(account->tree, from, &seen);
	if (error == ENOENT)
		error = ESTALE;
	if (error == 0 && seen.read_only != 0)
		error = EACCES;
	if (error == 0)
		error = cl_tree_find(account->tree, seen.object, name, &seen);
	if (error == 0) {
		*node = seen.node;
		*object = strdup(seen.object);
		if (*object == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		error = cl_tree_node(account->tree, to, &seen);
		if (error == ENOENT)
			error = ESTALE;
	}
	if (error == 0) {
		*parent = strdup(seen.object);
		if (*parent == NULL)
			error = ENOMEM;
	}
	if (error == 0 && cl_tree_find(account->tree, *parent, new_name, &seen) == 0 && seen.node != *node)
		*target = seen.node;
	return error;
}

/* UNLINK and RMDIR: checks, takes the name away and answers. */
static int
mount_remove_name(
	struct cl_mount *mount,
	struct userfs_call *call,
	uint64_t directory,
	const char *name,
	int folder)
{
	struct userfs_attr attr;
	char *object;
	uint64_t node;
	uint64_t now;
	int error;

	if (mount->held != 0)
		return EROFS;
	cl_account_lock(mount->account);
	error = mount_find_removable(mount, directory, name, folder, &object, &node);
	cl_account_unlock(mount->account);
	if (error != 0)
		return error;
	free(object);

	/* The attributes of what goes, and no fetch for it. */
	error = cl_mount_node_answer(mount, node, &attr);
	if (error != 0)
		return error;
	if (folder == 0)
		cl_mount_job_stop(mount, node);

	/*
	 * Again, the tree having been free meanwhile, and removed under the same
	 * lock: a write settled between would give the name to another object.
	 */
	cl_account_lock(mount->account);
	error = mount_find_removable(mount, directory, name, folder, &object, &now);
	if (error == 0)
		error = cl_mount_remove(mount, object, 0);
	cl_account_unlock(mount->account);
	free(object);
	if (error != 0)
		return error;

	/* Succeeded: the answer names the node whose name is gone. */
	attr.node = now;
	attr.nlink = 0U;
	(void)userfs_answer_attr(call, &attr);
	return 0;
}

/* Reports 1 for a folder that shows nothing.  Called with the account locked. */
static int
mount_folder_empty(
	struct cl_account *account,
	const char *object)
{
	struct cl_seen seen;
	size_t at;
	int error;

	at = 0U;
	error = cl_tree_each(account->tree, object, &at, &seen);
	return error == ENOENT;
}

/*
 * A rename onto a free name.  A thing the service has or is to have gets a
 * MOVE; a write not settled yet is told its new name first, so that the
 * settle does not take it back.  Called with the account locked.
 */
static int
mount_move(
	struct cl_mount *mount,
	const char *object,
	int folder,
	const char *parent,
	const char *name)
{
	struct cl_account *account;
	struct cl_write write;
	const char *service_parent;
	const char *service_name;
	char *kept;
	char *moved_parent;
	char *moved_name;
	char *stands_for;
	int writing;
	int making;
	int pending;
	int service;
	int error;

	account = mount->account;
	kept = strdup(object);
	moved_parent = strdup(parent);
	moved_name = strdup(name);
	error = 0;
	if (kept == NULL || moved_parent == NULL || moved_name == NULL)
		error = ENOMEM;

	/* Whether anything but the write says where it is. */
	making = 0;
	pending = 0;
	service = 0;
	if (error == 0)
		error = mount_pending_versions(account, kept, NULL, &making, &pending);
	if (error == 0)
		service = cl_tree_service_at(account->tree, kept, &service_parent, &service_name) == 0;

	/* The write's record. */
	stands_for = NULL;
	writing = 0;
	memset(&write, 0, sizeof(write));
	if (error == 0) {
		error = cl_store_write_of(account->store, kept, &write);
		if (error == 0)
			writing = 1;
		else if (error == ENOENT)
			error = 0;
	}
	if (error == 0 && writing != 0 && write.replaces != NULL && write.replaces[0] != '\0') {
		stands_for = strdup(write.replaces);
		if (stands_for == NULL)
			error = ENOMEM;
	}
	if (error == 0 && writing != 0) {
		free(write.parent);
		free(write.name);
		free(write.replaces);
		free(write.replaces_version);
		write.parent = moved_parent;
		write.name = moved_name;
		write.replaces = NULL;
		write.replaces_version = NULL;
		error = cl_store_write_changed(account->store, &write);
		write.parent = NULL;
		write.name = NULL;
	}
	if (writing != 0)
		cl_write_clear(&write);
	CL_MOUNT_STOP("rename_after_name");

	/* The MOVE. */
	if (error == 0 && (service != 0 || pending != 0)) {
		error = mount_add_move_to(account, kept, folder, moved_parent, moved_name);
	} else if (error == 0 && writing == 0) {
		error = ENOENT;
	} else if (error == 0 && stands_for != NULL) {
		/*
		 * Only a write so far, of the place of a thing: that thing moves
		 * now, or a new file under the old name would be sent while the
		 * name is still taken.
		 */
		making = 0;
		pending = 0;
		error = mount_pending_versions(account, stands_for, NULL, &making, &pending);
		if (error == 0 && (pending != 0 || cl_tree_service_at(account->tree, stands_for, &service_parent, &service_name) == 0))
			error = mount_add_move_to(account, stands_for, 0, moved_parent, moved_name);
	}
	if (error == 0)
		error = cl_account_sync_locked(account);
	free(kept);
	free(moved_parent);
	free(moved_name);
	free(stands_for);
	return error;
}

/*
 * Queues one MOVE of a thing to a parent and name.  Called with the account
 * locked.
 */
static int
mount_add_move_to(
	struct cl_account *account,
	const char *object,
	int folder,
	const char *parent,
	const char *name)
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
	edit.parent = (char *)parent;
	edit.name = (char *)name;
	edit.modified = -1;
	sequence = 0ULL;
	return cl_engine_add(account, &change, &edit, &sequence);
}

/*
 * A folder renamed onto an empty one: the empty one is removed (or its making
 * stopped), then the folder moves.  The order of the queue keeps the removal
 * first.  Called with the account locked.
 */
static int
mount_replace_folder(
	struct cl_mount *mount,
	const char *object,
	const char *landed,
	const char *parent,
	const char *name)
{
	struct cl_account *account;
	const char *service_parent;
	const char *service_name;
	int making;
	int pending;
	int service;
	int error;

	account = mount->account;
	error = mount_pending_versions(account, landed, NULL, &making, &pending);
	if (error != 0)
		return error;
	service = cl_tree_service_at(account->tree, landed, &service_parent, &service_name) == 0;
	if (making != 0 && service == 0)
		error = mount_unmake(account, landed, 1);
	else
		error = mount_add_removal_of(account, landed, 1, 0);
	if (error == 0)
		error = cl_account_sync_locked(account);
	if (error != 0)
		return error;
	return mount_move(mount, object, 1, parent, name);
}

/*
 * A file renamed onto another: it takes over the name, and what had it goes.
 * How depends on where the renamed one is: only a write, a thing being made,
 * or a thing at the service.  Every step leaves the name with the old bytes or
 * the new.  Called with the account locked.
 */
static int
mount_take_over(
	struct cl_mount *mount,
	const char *object,
	const char *landed,
	const char *parent,
	const char *name)
{
	struct cl_account *account;
	struct mount_taking taking;
	const char *service_parent;
	const char *service_name;
	int making;
	int pending;
	int service;
	int landed_making;
	int landed_pending;
	int landed_service;
	int error;

	account = mount->account;
	memset(&taking, 0, sizeof(taking));
	taking.object = object;
	taking.parent = parent;
	taking.name = name;
	taking.landed = landed;
	taking.target = landed;

	/* The writes of both. */
	error = cl_store_write_of(account->store, object, &taking.write);
	if (error == 0)
		taking.writing = 1;
	else if (error != ENOENT)
		return error;
	error = cl_store_write_of(account->store, landed, &taking.landed_write);
	if (error == 0)
		taking.landed_writing = 1;
	else if (error == ENOENT)
		error = 0;

	/* What D is: only a write, it may stand for the thing it replaces. */
	landed_making = 0;
	landed_pending = 0;
	landed_service = 0;
	if (error == 0)
		error = mount_pending_versions(account, landed, NULL, &landed_making, &landed_pending);
	if (error == 0)
		landed_service = cl_tree_service_at(account->tree, landed, &service_parent, &service_name) == 0;
	if (error == 0 && landed_service == 0 && landed_pending == 0 && taking.landed_writing != 0) {
		if (taking.landed_write.replaces != NULL && taking.landed_write.replaces[0] != '\0') {
			taking.target = taking.landed_write.replaces;
			(void)snprintf(taking.version, sizeof(taking.version), "%s",
			    taking.landed_write.replaces_version != NULL ? taking.landed_write.replaces_version : "");
		} else {
			/* Nothing is replaced: D's write goes, and this is a rename. */
			error = mount_drop_landed(mount, &taking);
			if (error == 0)
				error = mount_move(mount, object, 0, parent, name);
			goto done;
		}
	}

	/* What is renamed. */
	making = 0;
	pending = 0;
	service = 0;
	if (error == 0)
		error = mount_pending_versions(account, object, NULL, &making, &pending);
	if (error == 0)
		service = cl_tree_service_at(account->tree, object, &service_parent, &service_name) == 0;
	if (error == 0) {
		if (service == 0 && making == 0)
			error = mount_take_over_write(mount, &taking);
		else if (service == 0)
			error = mount_take_over_making(mount, &taking);
		else
			error = mount_take_over_service(mount, &taking);
	}
	if (error == 0)
		error = cl_account_sync_locked(account);
done:
	if (taking.writing != 0)
		cl_write_clear(&taking.write);
	if (taking.landed_writing != 0)
		cl_write_clear(&taking.landed_write);
	return error;
}

/*
 * The renamed one is only a write: it records that it takes T's place, and
 * becomes T's content when it is settled.
 */
static int
mount_take_over_write(
	struct cl_mount *mount,
	struct mount_taking *taking)
{
	struct cl_account *account;
	struct cl_write write;
	int error;

	account = mount->account;
	if (taking->writing == 0)
		return ENOENT;

	/* One thing at a time is replaced: the one it was to replace goes first. */
	error = 0;
	if (taking->write.replaces != NULL && taking->write.replaces[0] != '\0' &&
	    strcmp(taking->write.replaces, taking->target) != 0)
		error = mount_add_remove(account, taking->write.replaces, taking->write.replaces_version, NULL, 0, 0);
	if (error == 0 && taking->target == taking->landed)
		error = mount_current_version(account, taking->target, taking->version);
	if (error != 0)
		return error;
	write = taking->write;
	write.parent = (char *)taking->parent;
	write.name = (char *)taking->name;
	write.replaces = (char *)taking->target;
	write.replaces_version = taking->version;
	error = cl_store_write_changed(account->store, &write);
	if (error == 0)
		error = mount_drop_landed(mount, taking);
	return error;
}

/*
 * The renamed one is being made and is not at the service: its bytes become
 * T's content, what the store keeps of it becomes T's, and its making stops.
 * A write of it goes on as T's, from the version the bytes just queued have.
 */
static int
mount_take_over_making(
	struct cl_mount *mount,
	struct mount_taking *taking)
{
	struct cl_account *account;
	struct cl_write write;
	char version[513];
	char *object;
	char *target;
	int error;

	account = mount->account;
	object = strdup(taking->object);
	target = strdup(taking->target);
	version[0] = '\0';
	error = 0;
	if (object == NULL || target == NULL)
		error = ENOMEM;
	if (error == 0 && taking->target == taking->landed)
		error = mount_current_version(account, taking->target, taking->version);

	/* First T gets the bytes. */
	if (error == 0)
		error = mount_content_change(account, taking, version);
	CL_MOUNT_STOP("rename_after_content");
	if (error == 0)
		error = mount_drop_landed(mount, taking);
	CL_MOUNT_STOP("rename_after_drop");
	if (error == 0)
		error = cl_account_sync_locked(account);

	/* Then what is kept of it, and the number the program has, become T's. */
	if (error == 0 && taking->writing != 0) {
		write = taking->write;
		write.parent = (char *)taking->parent;
		write.name = (char *)taking->name;
		write.replaces = NULL;
		write.replaces_version = NULL;
		error = cl_store_write_changed(account->store, &write);
		if (error == 0)
			error = cl_store_became(account->store, object, target, version);
	} else if (error == 0)
		error = cl_store_forked(account->store, object, target, taking->parent, taking->name);
	CL_MOUNT_STOP("rename_after_became");
	if (error == 0) {
		error = cl_tree_forked(account->tree, object, target);
		if (error == ENOENT)
			error = 0;
	}
	if (error == 0 && account->hooks.moved != NULL)
		account->hooks.moved(account->hooks.context, object, target);
	if (error == 0)
		error = cl_account_sync_locked(account);

	/* Last its making stops. */
	CL_MOUNT_STOP("rename_after_moved");
	if (error == 0)
		error = mount_unmake(account, object, 0);
	CL_MOUNT_STOP("rename_after_unmake");
	free(object);
	free(target);
	return error;
}

/*
 * The renamed one is at the service: one MOVE that replaces T.  A T that only
 * waits to be made is discarded after a plain MOVE instead, when it can be.
 */
static int
mount_take_over_service(
	struct cl_mount *mount,
	struct mount_taking *taking)
{
	struct cl_account *account;
	struct mount_sent sent;
	struct ol_change change;
	struct ol_change made;
	struct cl_edit edit;
	struct cl_write write;
	const struct cl_change *entry;
	const char *service_parent;
	const char *service_name;
	char version[513];
	char made_version[513];
	char empty[1];
	uint64_t sequence;
	uint64_t made_seq;
	size_t at;
	unsigned entries;
	unsigned index;
	int target_service;
	int discard;
	int making;
	int pending;
	int new_thing;
	int error;

	account = mount->account;

	/* A MOVE that replaces is only made for a thing that has its id. */
	new_thing = strncmp(taking->object, "new-", 4U) == 0;
	if (new_thing != 0)
		return EIO;

	/* A write of it follows it, and replaces nothing of its own any more. */
	error = 0;
	empty[0] = '\0';
	if (taking->writing != 0) {
		if (taking->write.replaces != NULL && taking->write.replaces[0] != '\0' &&
		    strcmp(taking->write.replaces, taking->target) != 0)
			error = mount_add_remove(account, taking->write.replaces, taking->write.replaces_version, NULL, 0, 0);
		write = taking->write;
		write.parent = (char *)taking->parent;
		write.name = (char *)taking->name;
		write.replaces = empty;
		write.replaces_version = empty;
		if (error == 0)
			error = cl_store_write_changed(account->store, &write);
	}

	/* Whether T only waits to be made, and can be forgotten. */
	made_seq = 0ULL;
	made_version[0] = '\0';
	entries = 0U;
	at = 0U;
	while (error == 0 && cl_order_of(account->order, taking->target, &at, &entry) == 0) {
		entries++;
		if (entry->edit->op == CL_MAKE) {
			made_seq = entry->seq;
			(void)snprintf(made_version, sizeof(made_version), "%s",
			    entry->edit->version != NULL ? entry->edit->version : "");
		}
	}
	target_service = 0;
	if (error == 0)
		target_service = cl_tree_service_at(account->tree, taking->target, &service_parent, &service_name) == 0;
	discard = 0;
	if (error == 0 && target_service == 0 && entries == 1U && made_seq != 0ULL) {
		memset(&made, 0, sizeof(made));
		error = ol_queue_next(account->queue, NULL, made_seq - 1ULL, &made);
		if (error == 0 && made.seq == made_seq)
			discard = made.tried == 0 || made.unsure == 0;
		if (error == 0)
			ol_change_clear(&made);
	}

	/* The version of T the MOVE replaces, and what may be left there. */
	memset(&sent, 0, sizeof(sent));
	version[0] = '\0';
	if (error == 0 && discard == 0) {
		error = mount_pending_versions(account, taking->target, &sent, &making, &pending);
		if (error == 0 && taking->target != taking->landed)
			(void)snprintf(version, sizeof(version), "%s", taking->version);
		else if (error == 0 && target_service != 0)
			error = mount_service_version(account, taking->target, version);
		else if (error == 0)
			(void)snprintf(version, sizeof(version), "%s", made_version);
	}

	/* The MOVE. */
	memset(&change, 0, sizeof(change));
	if (error == 0)
		error = mount_new_uuid(change.uuid);
	if (error == 0) {
		change.object = (char *)taking->object;
		change.base = empty;
		memset(&edit, 0, sizeof(edit));
		edit.op = CL_MOVE;
		edit.parent = (char *)taking->parent;
		edit.name = (char *)taking->name;
		edit.modified = -1;
		if (discard == 0) {
			edit.replaces = (char *)taking->target;
			edit.replaces_version = version;
			for (index = 0U; index < sent.count; index++)
				edit.sent[index].version = sent.versions[index];
			edit.sent_count = sent.count;
		}
		sequence = 0ULL;
		error = cl_engine_add(account, &change, &edit, &sequence);
	}
	mount_sent_clear(&sent);

	/* T's making goes; one already being sent is removed after it arrives. */
	if (error == 0 && discard != 0) {
		error = ol_queue_discard(account->queue, made_seq);
		if (error == EBUSY)
			error = mount_add_removal_of(account, taking->target, 0, 0);
	}
	if (error == 0)
		error = mount_drop_landed(mount, taking);
	return error;
}

/*
 * Drops the write of what had the name, the changes being in.  What that write
 * was to replace besides T is removed first, or it would show again.
 */
static int
mount_drop_landed(
	struct cl_mount *mount,
	struct mount_taking *taking)
{
	struct cl_account *account;
	const char *replaces;
	int error;

	account = mount->account;
	if (taking->landed_writing == 0)
		return 0;
	replaces = taking->landed_write.replaces;
	error = 0;
	if (taking->target == taking->landed && replaces != NULL && replaces[0] != '\0')
		error = mount_add_remove(account, replaces, taking->landed_write.replaces_version, NULL, 0, 0);
	if (error == 0)
		error = cl_store_drop(account->store, taking->landed_write.file, CL_WHY_REMOVED);
	return error;
}

/* The version of a thing as it will be: what waits to be sent, else the service's. */
static int
mount_current_version(
	struct cl_account *account,
	const char *object,
	char out[513])
{
	const struct cl_change *entry;
	size_t at;

	out[0] = '\0';
	at = 0U;
	while (cl_order_of(account->order, object, &at, &entry) == 0) {
		if ((entry->edit->op == CL_CONTENT || entry->edit->op == CL_MAKE) &&
		    entry->edit->version != NULL && entry->edit->version[0] != '\0')
			(void)snprintf(out, 513U, "%s", entry->edit->version);
	}
	if (out[0] != '\0')
		return 0;
	return mount_service_version(account, object, out);
}

/*
 * Adds T's content, the last bytes queued for the renamed one, under a further
 * name of their payload; version gets their version.  Called with the account
 * locked.
 */
static int
mount_content_change(
	struct cl_account *account,
	const struct mount_taking *taking,
	char version[513])
{
	const struct cl_change *entry;
	struct ol_change queued;
	struct ol_change change;
	struct cl_edit edit;
	char base[513];
	char uuid[37];
	uint64_t sequence;
	uint64_t last;
	int64_t modified;
	size_t at;
	int error;

	/* The newest change of the renamed one that carries bytes. */
	last = 0ULL;
	modified = -1;
	version[0] = '\0';
	at = 0U;
	while (cl_order_of(account->order, taking->object, &at, &entry) == 0) {
		if (entry->edit->op != CL_CONTENT && entry->edit->op != CL_MAKE)
			continue;
		last = entry->seq;
		modified = entry->edit->modified;
		(void)snprintf(version, 513U, "%s", entry->edit->version != NULL ? entry->edit->version : "");
	}
	if (last == 0ULL)
		return EIO;
	memset(&queued, 0, sizeof(queued));
	error = ol_queue_next(account->queue, NULL, last - 1ULL, &queued);
	if (error != 0)
		return error;
	if (queued.seq != last || queued.payload == NULL || queued.payload[0] == '\0')
		error = EIO;
	uuid[0] = '\0';
	if (error == 0)
		error = cl_engine_link(account, queued.payload, queued.payload_size, uuid);

	/* The change of T that carries them. */
	memset(&change, 0, sizeof(change));
	if (error == 0)
		error = mount_new_uuid(change.uuid);
	if (error == 0) {
		(void)snprintf(base, sizeof(base), "%s", taking->version);
		change.object = (char *)taking->target;
		change.base = base;
		change.payload = uuid;
		change.payload_size = queued.payload_size;
		(void)snprintf(change.payload_hash, sizeof(change.payload_hash), "%s", queued.payload_hash);
		memset(&edit, 0, sizeof(edit));
		edit.op = CL_CONTENT;
		edit.version = version;
		edit.modified = modified;
		if (taking->target != taking->landed) {
			edit.parent = (char *)taking->parent;
			edit.name = (char *)taking->name;
		}
		sequence = 0ULL;
		error = cl_engine_add(account, &change, &edit, &sequence);
	}
	ol_change_clear(&queued);
	return error;
}

/*
 * Stops the making of a thing the service does not have: its MAKE is discarded
 * with what follows it, or, when an earlier try may have arrived, a removal
 * follows it.  Called with the account locked.
 */
static int
mount_unmake(
	struct cl_account *account,
	const char *object,
	int folder)
{
	const struct cl_change *entry;
	struct ol_change change;
	char *targets[CL_SENT_MAX];
	char *bases[CL_SENT_MAX];
	unsigned count;
	unsigned index;
	uint64_t made;
	size_t at;
	int discard;
	int error;

	/* The MAKE, and what the discarded changes replace. */
	made = 0ULL;
	count = 0U;
	error = 0;
	at = 0U;
	while (error == 0 && cl_order_of(account->order, object, &at, &entry) == 0) {
		if (entry->edit->op == CL_MAKE && made == 0ULL)
			made = entry->seq;
		if (entry->edit->replaces == NULL || entry->edit->replaces[0] == '\0' || count == CL_SENT_MAX)
			continue;
		targets[count] = strdup(entry->edit->replaces);
		bases[count] = strdup(entry->edit->replaces_version != NULL ? entry->edit->replaces_version : "");
		if (targets[count] == NULL || bases[count] == NULL) {
			free(targets[count]);
			free(bases[count]);
			error = ENOMEM;
		} else {
			count++;
		}
	}

	/* Whether it can still be discarded. */
	discard = 0;
	if (error == 0 && made != 0ULL) {
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(account->queue, NULL, made - 1ULL, &change);
		if (error == 0 && change.seq == made)
			discard = change.tried == 0 || change.unsure == 0;
		if (error == 0)
			ol_change_clear(&change);
	}
	if (error == 0 && discard != 0) {
		for (index = 0U; error == 0 && index < count; index++)
			error = mount_add_remove(account, targets[index], bases[index], NULL, 0, 0);
		if (error == 0)
			error = ol_queue_discard(account->queue, made);
		if (error == EBUSY) {
			discard = 0;
			error = 0;
		}
	}
	if (error == 0 && discard == 0)
		error = mount_add_removal_of(account, object, folder, 0);
	for (index = 0U; index < count; index++) {
		free(targets[index]);
		free(bases[index]);
	}
	if (error == 0)
		error = cl_account_sync_locked(account);
	return error;
}

/*
 * Adds a removal of the thing as it is: the version the service last showed,
 * and what the changes still waiting on it may leave there.  Called with the
 * account locked.
 */
static int
mount_add_removal_of(
	struct cl_account *account,
	const char *object,
	int folder,
	int tree)
{
	struct mount_sent sent;
	char version[513];
	const char *base;
	int making;
	int pending;
	int error;

	memset(&sent, 0, sizeof(sent));
	error = mount_pending_versions(account, object, &sent, &making, &pending);
	if (error == 0)
		error = mount_service_version(account, object, version);
	if (error == 0) {
		base = version;
		if (base[0] == '\0' && sent.count != 0U)
			base = sent.versions[sent.count - 1U];
		error = mount_add_remove(account, object, base, &sent, folder, tree);
	}
	mount_sent_clear(&sent);
	return error;
}

/* Adds a REMOVE; sent may be NULL.  Called with the account locked. */
static int
mount_add_remove(
	struct cl_account *account,
	const char *object,
	const char *base,
	const struct mount_sent *sent,
	int folder,
	int tree)
{
	struct ol_change change;
	struct cl_edit edit;
	uint64_t sequence;
	char *target;
	char *version;
	unsigned index;
	int error;

	/* The strings may belong to what the change makes the account forget. */
	target = strdup(object);
	version = strdup(base != NULL ? base : "");
	if (target == NULL || version == NULL) {
		free(target);
		free(version);
		return ENOMEM;
	}
	memset(&change, 0, sizeof(change));
	error = mount_new_uuid(change.uuid);
	if (error == 0) {
		change.object = target;
		change.base = version;
		memset(&edit, 0, sizeof(edit));
		edit.op = CL_REMOVE;
		edit.folder = folder;
		edit.tree = tree;
		edit.modified = -1;
		if (sent != NULL) {
			for (index = 0U; index < sent->count; index++)
				edit.sent[index].version = sent->versions[index];
			edit.sent_count = sent->count;
		}
		sequence = 0ULL;
		error = cl_engine_add(account, &change, &edit, &sequence);
	}
	free(target);
	free(version);
	return error;
}

/* The version of the service's item of a thing, or "" when it has none. */
static int
mount_service_version(
	struct cl_account *account,
	const char *object,
	char out[513])
{
	struct cl_item item;
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	int gone;
	int error;

	out[0] = '\0';
	error = ol_key(key, sizeof(key), "drive", object);
	if (error != 0)
		return 0;
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(account->db, key, &value, &length, &gone);
	if (error == ENOENT || (error == 0 && gone != 0)) {
		free(value);
		return 0;
	}
	if (error != 0)
		return error;
	memset(&item, 0, sizeof(item));
	error = cl_item_read(value, length, &item);
	free(value);
	if (error != 0)
		return error;
	if (item.version != NULL)
		(void)snprintf(out, 513U, "%s", item.version);
	cl_item_clear(&item);

	/* Succeeded: out holds the version. */
	return 0;
}

/*
 * What waits on a thing: whether it is being made, whether anything waits, and
 * (sent not NULL) the versions that may be left at the service, the newest
 * kept.  Called with the account locked.
 */
static int
mount_pending_versions(
	struct cl_account *account,
	const char *object,
	struct mount_sent *sent,
	int *making,
	int *pending)
{
	const struct cl_change *entry;
	unsigned index;
	size_t at;
	int error;

	*making = 0;
	*pending = 0;
	error = 0;
	at = 0U;
	while (error == 0 && cl_order_of(account->order, object, &at, &entry) == 0) {
		*pending = 1;
		if (entry->edit->op == CL_MAKE)
			*making = 1;
		if (sent == NULL)
			continue;
		for (index = 0U; error == 0 && index < entry->edit->sent_count; index++)
			error = mount_sent_add(sent, entry->edit->sent[index].version);
		if (error == 0)
			error = mount_sent_add(sent, entry->edit->version);
	}
	return error;
}

/* Keeps one version, once; the oldest goes when there is no room. */
static int
mount_sent_add(
	struct mount_sent *sent,
	const char *version)
{
	char *copy;
	unsigned index;

	if (version == NULL || version[0] == '\0')
		return 0;
	for (index = 0U; index < sent->count; index++) {
		if (strcmp(sent->versions[index], version) == 0)
			return 0;
	}
	copy = strdup(version);
	if (copy == NULL)
		return ENOMEM;
	if (sent->count == CL_SENT_MAX) {
		free(sent->versions[0]);
		memmove(sent->versions, sent->versions + 1, (CL_SENT_MAX - 1U) * sizeof(sent->versions[0]));
		sent->count--;
	}
	sent->versions[sent->count++] = copy;
	return 0;
}

/* Frees the versions. */
static void
mount_sent_clear(
	struct mount_sent *sent)
{
	unsigned index;

	for (index = 0U; index < sent->count; index++)
		free(sent->versions[index]);
	memset(sent, 0, sizeof(*sent));
}

/*
 * The contents of a number whose name was removed: they keep their files and
 * nothing of theirs is recorded from here on.  Called with the account locked.
 */
static void
mount_gone(
	struct cl_mount *mount,
	uint64_t node)
{
	struct cl_open *open_content;

	(void)pthread_mutex_lock(&mount->lock);
	for (open_content = mount->opens; open_content != NULL; open_content = open_content->next) {
		if (open_content->node == node) {
			open_content->gone = 1;
			open_content->written = 0;
		}
	}
	for (open_content = mount->jobs; open_content != NULL; open_content = open_content->next) {
		if (open_content->node == node) {
			open_content->gone = 1;
			open_content->written = 0;
		}
	}
	(void)pthread_mutex_unlock(&mount->lock);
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
	entry->urgent = 1;
	entry->error = 0;
	mount_settle_due_locked(mount, entry, 0);
	if (mount->settling != 0ULL && mount->settling != file) {
		other = mount_settle_find_locked(mount, mount->settling);
		if (other != NULL && other->running != 0 && other->cancel != NULL)
			ol_cancel_set(other->cancel);
	}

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
			mount_settle_due_locked(mount, entry, 0);
		} else {
			entry->error = error;
			entry->word = error == ENOSPC || error == EDQUOT ? "disk" : "source";
			entry->urgent = 0;
			mount_settle_due_locked(mount, entry, MOUNT_SETTLE_RETRY_MS);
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
	uint64_t file;
	int64_t now;

	mount = (struct cl_mount *)argument;
	(void)pthread_mutex_lock(&mount->lock);

	while (mount->closing == 0) {
		/* Nothing is settled while the account's writing is stopped. */
		if (mount->held != 0) {
			(void)pthread_cond_wait(&mount->settle_work, &mount->lock);
			continue;
		}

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
			mount_settle_wait_locked(mount, now);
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

/*
 * Makes an entry due after delay milliseconds and wakes the settling thread,
 * which else sleeps until what it saw is due; with mount->lock held.
 */
static void
mount_settle_due_locked(
	struct cl_mount *mount,
	struct cl_settle *entry,
	int64_t delay)
{
	entry->queued = 1;
	entry->due = cl_account_mono_now(mount->account) + delay;
	(void)pthread_cond_broadcast(&mount->settle_work);
}

/*
 * Sleeps until a signal, or until the first queued entry is due; with
 * mount->lock held and nothing due now.
 */
static void
mount_settle_wait_locked(
	struct cl_mount *mount,
	int64_t now)
{
	struct cl_settle *entry;
	struct timespec until;
	int64_t first;
	int waiting;

	/* The earliest of what waits; one at work signals when it ends. */
	first = 0;
	waiting = 0;
	for (entry = mount->settles; entry != NULL; entry = entry->next) {
		if (entry->queued == 0 || entry->running != 0)
			continue;
		if (waiting == 0 || entry->due < first)
			first = entry->due;
		waiting = 1;
	}

	/* Nothing waits: only a signal brings work. */
	CL_MOUNT_STOP("settle-wait");
	if (waiting == 0) {
		(void)pthread_cond_wait(&mount->settle_work, &mount->lock);
		return;
	}

	mount_until(&until, (int)(first - now));
	(void)pthread_cond_timedwait(&mount->settle_work, &mount->lock, &until);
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
		if (entry->error != 0 && entry->running == 0)
			mount_settle_due_locked(mount, entry, 0);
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
