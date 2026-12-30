/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading side of the mount (mount.h), and the table of the kernel's
 * contents.  The writing requests are answered by mount-write.c.
 *
 * LOOKUP, GETATTR and OPENDIR answer from the account's visible tree; OPEN
 * hands the kernel a local file (the write in edit/, the copy in cache/, or a
 * new file with holes) without waiting for the network.  Every content the
 * kernel has is in the mount's table from before the answer to OPEN until its
 * RELEASE.
 *
 * What is shown is always one version's bytes: a copy is used only when it is
 * of the version the tree shows, and bytes not sent yet are read from a
 * descriptor kept on the payload file, never from the service.
 *
 * The store asks two things of the queue while the account is locked: whether
 * the same bytes already wait to be sent to the same place, and to add a
 * change.  Both are answered here.  Asked whether the bytes wait, a doubt is
 * always answered "no": that costs one more sending, while a wrong "yes" would
 * lose the bytes.
 */

#include "userland/desktop/cloudsync/mount.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "userland/base/libuserfs/userfs.h"
#include "userland/desktop/cloudsync/account.h"
#include "userland/desktop/cloudsync/digest.h"
#include "userland/desktop/cloudsync/engine.h"
#include "userland/desktop/cloudsync/fetch.h"
#include "userland/desktop/cloudsync/mount-internal.h"
#include "userland/desktop/cloudsync/numbers.h"
#include "userland/desktop/cloudsync/order.h"
#include "userland/desktop/cloudsync/store.h"
#include "userland/desktop/cloudsync/tree.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"

/* How long an OPEN waits for the RELEASE of the content before it, which is on its way. */
#define MOUNT_OPEN_WAIT_SECONDS	25

/*
 * One entry of the tree, copied out of it so that it can be used after the
 * account's lock is given back.
 */
struct mount_node {
	uint64_t node;
	unsigned kind;
	uint64_t size;
	int64_t modified;
	int read_only;
	char *object;
	char *version;		/* "" when the service names none */
	char *url;		/* "" when there is none */
	char *parent;		/* "" for the top */
	char *name;
};

static int mount_lookup(void *context, struct userfs_call *call, uint64_t directory, const char *name);
static int mount_getattr(void *context, struct userfs_call *call, uint64_t node);
static int mount_opendir(void *context, struct userfs_call *call, uint64_t node);
static int mount_open(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint32_t flags);
static int mount_fetch(void *context, struct userfs_call *call, uint64_t node, uint64_t content, uint64_t offset, uint64_t length);
static void mount_fetched(void *context, int error);
static int mount_sync(void *context, struct userfs_call *call, uint64_t node, uint64_t content);
static void mount_release(void *context, uint64_t node, uint64_t content, uint32_t flags, const struct userfs_attr *attr);
static void mount_content_forget(struct cl_mount *mount, struct cl_open *open_content);
static int mount_complete(struct cl_mount *mount, struct cl_open *open_content);
static void mount_content_moved_locked(struct cl_open *open_content, const char *from, const char *to);
static void mount_keep_number(struct cl_mount *mount, const char *object, uint64_t node);
static struct cl_open *mount_adopt(struct cl_mount *mount, uint64_t node);
static void mount_content_give_up(struct cl_mount *mount, struct cl_open *open_content);
static int mount_hook_open(void *context, const char *object);
static void mount_hook_moved(void *context, const char *from, const char *to);
static int mount_node_copy(const struct cl_seen *seen, struct mount_node *node);
static void mount_node_clear(struct mount_node *node);
static int mount_node_read(struct cl_mount *mount, uint64_t number, struct mount_node *node);
static int mount_node_attr(struct cl_mount *mount, const struct mount_node *node, struct userfs_attr *attr);
static int mount_written_attr(struct cl_mount *mount, const struct mount_node *node, struct userfs_attr *attr, int *written);
static int mount_is_link(unsigned kind);
static void mount_attr_base(struct userfs_attr *attr, uint64_t node, int folder, int read_only, int64_t modified);
static uint64_t mount_blocks(uint64_t bytes);
static uint64_t mount_present(const struct cl_ranges *ranges, uint64_t size);
static struct cl_open *mount_find_node_locked(struct cl_mount *mount, uint64_t node);
static int mount_wait_node(struct cl_mount *mount, uint64_t node);
static int mount_prepare(struct cl_mount *mount, uint64_t number, int truncate, struct cl_open **result);
static int mount_open_node(struct cl_mount *mount, const struct mount_node *node, int truncate, int last, struct cl_open **result, int *again);
static int mount_open_link(struct cl_mount *mount, const struct mount_node *node, struct cl_open *open_content);
static int mount_open_written(struct cl_mount *mount, const struct cl_write *write, int last, struct cl_open *open_content, int *again);
static int mount_open_cached(struct cl_mount *mount, const struct mount_node *node, struct cl_open *open_content);
static int mount_open_new(struct cl_mount *mount, const struct mount_node *node, struct cl_open *open_content);
static int mount_copy_current(struct cl_mount *mount, const struct mount_node *node, const struct cl_copy *copy);
static int mount_link_text(struct cl_mount *mount, const char *url, char **text, size_t *length);
static int mount_url_safe(const char *url);
static void mount_content_drop(struct cl_mount *mount, struct cl_open *open_content);
static void mount_content_free(struct cl_open *open_content);
static void mount_content_remove_locked(struct cl_mount *mount, struct cl_open *open_content);
static void mount_store_lock(void *context);
static void mount_store_unlock(void *context);
static int mount_store_last(void *context, const char *object, const struct cl_write *write, const char *sha256, int *waiting, int *there);
static int mount_store_add(void *context, const char *object, const struct cl_edit *edit, const char *base, const char *uuid, uint64_t size, const char *sha256);
static int mount_same_place(struct cl_account *account, const struct cl_edit *edit, const struct cl_write *write);
static int mount_same_object(struct cl_account *account, const char *one, const char *other);
static int mount_same_bytes(struct cl_account *account, const char *object, size_t count, const char *sha256);

/*
 * What the kernel's requests are answered with, in the order of struct
 * userfs_operations.  It never changes.
 */
static const struct userfs_operations mount_operations = {
	mount_lookup,
	mount_getattr,
	cl_mount_setattr,
	mount_opendir,
	mount_open,
	mount_fetch,
	cl_mount_modify,
	mount_sync,
	cl_mount_create,
	cl_mount_mkdir,
	cl_mount_unlink,
	cl_mount_rmdir,
	cl_mount_rename_call,
	mount_release
};

/*
 * Makes the mount of an account and sets the account's hooks to it.  Call it
 * after cl_account_open and before cl_account_attach.
 */
int
cl_mount_new(
	struct cl_account *account,
	struct cl_mount **mount)
{
	struct cl_mount *made;
	pthread_condattr_t clock;
	int error;

	/* Refuses missing arguments. */
	if (mount == NULL)
		return EINVAL;
	*mount = NULL;
	if (account == NULL)
		return EINVAL;

	/* Allocates the mount. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->account = account;

	/* The table's lock, and the one held while a file is chosen. */
	error = pthread_mutex_init(&made->lock, NULL);
	if (error != 0) {
		free(made);
		return error;
	}
	error = pthread_mutex_init(&made->choosing, NULL);
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The condition waits on the monotonic clock, so that a set clock changes no wait. */
	error = pthread_condattr_init(&clock);
	if (error == 0) {
		error = pthread_condattr_setclock(&clock, CLOCK_MONOTONIC);
		if (error == 0)
			error = pthread_cond_init(&made->left, &clock);
		(void)pthread_condattr_destroy(&clock);
	}
	if (error != 0) {
		(void)pthread_mutex_destroy(&made->choosing);
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The thread that settles writes; nothing is settled before one is queued. */
	error = cl_mount_write_start(made);
	if (error != 0) {
		(void)pthread_cond_destroy(&made->left);
		(void)pthread_mutex_destroy(&made->choosing);
		(void)pthread_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The account asks the mount which objects programs have open. */
	account->hooks.open = mount_hook_open;
	account->hooks.moved = mount_hook_moved;
	account->hooks.context = made;
	*mount = made;

	/* Succeeded: the mount waits to be served. */
	return 0;
}

/*
 * Frees a mount after every serving thread and fetch thread has returned.
 */
void
cl_mount_free(
	struct cl_mount *mount)
{
	struct cl_open *open_content;

	/* Nothing to free. */
	if (mount == NULL)
		return;

	/* The settling thread uses the account and the table. */
	cl_mount_write_stop(mount);

	/* The account must not ask a freed mount. */
	if (mount->account->hooks.context == mount) {
		mount->account->hooks.open = NULL;
		mount->account->hooks.moved = NULL;
		mount->account->hooks.context = NULL;
	}

	/* Jobs are finished by cl_fetch_close; any left only hold memory. */
	while (mount->jobs != NULL) {
		open_content = mount->jobs;
		mount->jobs = open_content->next;
		mount_content_free(open_content);
	}

	/* Contents without a RELEASE: only memory and descriptors are given up. */
	while (mount->opens != NULL) {
		open_content = mount->opens;
		mount->opens = open_content->next;
		mount_content_free(open_content);
	}

	(void)pthread_cond_destroy(&mount->left);
	(void)pthread_mutex_destroy(&mount->choosing);
	(void)pthread_mutex_destroy(&mount->lock);
	free(mount);
}

/*
 * Gives the operations the session answers requests with; their context is
 * the struct cl_mount.
 */
const struct userfs_operations *
cl_mount_operations(void)
{
	/* The one table of every mount. */
	return &mount_operations;
}

/*
 * Tells the mount its session and its fetcher, before the first request is
 * served.
 */
void
cl_mount_serving(
	struct cl_mount *mount,
	struct userfs_session *session,
	struct cl_fetch *fetch)
{
	/* Refuses a missing mount. */
	if (mount == NULL)
		return;

	/* Both are used by the serving threads from now on. */
	mount->session = session;
	mount->fetch = fetch;
}

/* Has the folders' numbers noted in a table, before the first request is served. */
void
cl_mount_numbers(
	struct cl_mount *mount,
	struct cl_numbers *numbers)
{
	/* Refuses a missing mount. */
	if (mount == NULL)
		return;

	mount->numbers = numbers;
}

/*
 * Turns an errno into one a userfs answer may carry; others become EIO.
 */
int
cl_mount_errno(
	int error)
{
	/* The list the kernel accepts from a daemon. */
	switch (error) {
	case 0:
	case EPERM:
	case ENOENT:
	case EIO:
	case EACCES:
	case EEXIST:
	case ENOTDIR:
	case EISDIR:
	case EINVAL:
	case EFBIG:
	case ENOSPC:
	case EROFS:
	case ENAMETOOLONG:
	case ENOTEMPTY:
	case EDQUOT:
	case ESTALE:
	case ENOSYS:
	case EOPNOTSUPP:
	case EBUSY:
	case ENETUNREACH:
	case EHOSTUNREACH:
	case ETIMEDOUT:
	case ECANCELED:
		return error;
	default:
		break;
	}

	/* Anything else, out of memory and out of descriptors too. */
	return EIO;
}

/*
 * Finds the content the kernel names, with mount->lock held; NULL when there
 * is none.
 */
struct cl_open *
cl_mount_find_locked(
	struct cl_mount *mount,
	uint64_t content)
{
	struct cl_open *open_content;

	/* Walks the table. */
	for (open_content = mount->opens; open_content != NULL; open_content = open_content->next) {
		if (open_content->content == content)
			return open_content;
	}

	/* No such content. */
	return NULL;
}

/*
 * Sets the hash and the queue callbacks of an account's store options.
 */
void
cl_mount_store_options(
	struct cl_account *account,
	struct cl_store_options *options)
{
	/* Refuses missing arguments. */
	if (account == NULL || account->remote == NULL || options == NULL)
		return;

	/* The version of a finished write is named as the service names bytes. */
	options->hash = cl_digest_file_q;
	if (account->remote->hash == 's')
		options->hash = cl_digest_file_s;

	/* The store reaches the queue only under the account's lock. */
	options->lock = mount_store_lock;
	options->unlock = mount_store_unlock;
	options->last = mount_store_last;
	options->add = mount_store_add;
	options->context = account;
}

/* Answers LOOKUP: the node of a name in a folder, ".." for the folder above. */
static int
mount_lookup(
	void *context,
	struct userfs_call *call,
	uint64_t directory,
	const char *name)
{
	struct cl_mount *mount;
	struct cl_account *account;
	struct mount_node node;
	struct userfs_attr attr;
	struct cl_seen seen;
	struct cl_seen found;
	int compared;
	int error;

	mount = (struct cl_mount *)context;
	account = mount->account;
	memset(&node, 0, sizeof(node));

	/* Finds the folder and the name in the tree. */
	cl_account_lock(account);
	error = cl_tree_node(account->tree, directory, &seen);
	if (error == ENOENT)
		error = ESTALE;
	if (error == 0 && seen.kind != CL_FOLDER)
		error = ENOTDIR;
	if (error == 0) {
		compared = strcmp(name, "..");
		if (compared == 0) {
			/* The top is its own parent. */
			found = seen;
			if (seen.node != USERFS_ROOT_NODE && seen.parent != NULL)
				error = cl_tree_get(account->tree, seen.parent, &found);
			if (error == ENOENT)
				error = ESTALE;
		} else {
			error = cl_tree_find(account->tree, seen.object, name, &found);
		}
	}
	if (error == 0)
		error = mount_node_copy(&found, &node);
	cl_account_unlock(account);
	if (error != 0)
		return cl_mount_errno(error);

	/* Answers with the node's attributes; a folder's number is noted before it is told. */
	error = mount_node_attr(mount, &node, &attr);
	if (error == 0 && node.kind == CL_FOLDER && node.node != USERFS_ROOT_NODE)
		cl_numbers_note(mount->numbers, node.node, node.object);
	mount_node_clear(&node);
	if (error != 0)
		return cl_mount_errno(error);
	(void)userfs_answer_attr(call, &attr);

	/* Answered. */
	return 0;
}

/*
 * Answers GETATTR.  A number the tree no longer shows may still be a content
 * a program has open; then the content answers for it.
 */
static int
mount_getattr(
	void *context,
	struct userfs_call *call,
	uint64_t node_number)
{
	struct userfs_attr attr;
	int error;

	error = cl_mount_node_answer((struct cl_mount *)context, node_number, &attr);
	if (error != 0)
		return cl_mount_errno(error);
	(void)userfs_answer_attr(call, &attr);

	/* Answered. */
	return 0;
}

/*
 * The attributes of a number: the tree's node, or, for a number given before,
 * the content a program has open.
 */
int
cl_mount_node_answer(
	struct cl_mount *mount,
	uint64_t node_number,
	struct userfs_attr *attr)
{
	struct mount_node node;
	struct cl_open *open_content;
	struct stat info;
	int error;

	memset(&node, 0, sizeof(node));

	/* The tree's node, when it still has this number. */
	error = mount_node_read(mount, node_number, &node);
	if (error == 0) {
		error = mount_node_attr(mount, &node, attr);
		mount_node_clear(&node);
		return error;
	}
	if (error != ENOENT)
		return error;

	/* The number was given before: the content that is open answers. */
	error = ESTALE;
	(void)pthread_mutex_lock(&mount->lock);

	open_content = mount_find_node_locked(mount, node_number);
	if (open_content != NULL) {
		mount_attr_base(attr, node_number, 0, open_content->read_only != 0 || open_content->file == 0ULL, open_content->modified);
		if (open_content->gone != 0)
			attr->nlink = 0U;
		attr->size = open_content->size;
		attr->blocks = mount_blocks(mount_present(&open_content->ranges, open_content->size));
		error = 0;
		if ((open_content->written != 0 || open_content->gone != 0) && fstat(open_content->descriptor, &info) == 0) {
			attr->size = (uint64_t)info.st_size;
			attr->blocks = mount_blocks(attr->size);
			attr->mtime = (int64_t)info.st_mtime;
			attr->atime = attr->mtime;
			attr->ctime = attr->mtime;
		}
	}

	(void)pthread_mutex_unlock(&mount->lock);

	if (error != 0)
		return error;

	/* Succeeded: the content's figures. */
	return 0;
}

/* Answers OPENDIR with a list file of the folder's children, "." and ".." not among them. */
static int
mount_opendir(
	void *context,
	struct userfs_call *call,
	uint64_t node_number)
{
	struct cl_mount *mount;
	struct cl_account *account;
	struct userfs_list *list;
	struct cl_seen seen;
	struct cl_seen child;
	uint32_t type;
	size_t at;
	int error;

	mount = (struct cl_mount *)context;
	account = mount->account;
	list = NULL;

	/* Writes the list from the tree as it is now. */
	cl_account_lock(account);
	error = cl_tree_node(account->tree, node_number, &seen);
	if (error == ENOENT)
		error = ESTALE;
	if (error == 0 && seen.kind != CL_FOLDER)
		error = ENOTDIR;
	if (error == 0)
		error = userfs_list_begin(account->directory, &list);
	at = 0U;
	while (error == 0) {
		error = cl_tree_each(account->tree, seen.object, &at, &child);
		if (error != 0)
			break;
		type = S_IFREG;
		if (child.kind == CL_FOLDER)
			type = S_IFDIR;
		error = userfs_list_add(list, child.node, type, child.name);
	}
	/* The end of the children is not a failure. */
	if (error == ENOENT && list != NULL)
		error = 0;
	cl_account_unlock(account);
	if (error != 0) {
		if (list != NULL)
			userfs_list_end(list);
		return cl_mount_errno(error);
	}

	/* The answer ends the list too. */
	(void)userfs_answer_list(call, list);

	/* Answered. */
	return 0;
}

/* Answers OPEN with a local file, without waiting for the network. */
static int
mount_open(
	void *context,
	struct userfs_call *call,
	uint64_t node_number,
	uint64_t content,
	uint32_t flags)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	struct userfs_attr attr;
	struct stat info;
	uint32_t reply;
	int truncate;
	int adopted;
	int error;

	mount = (struct cl_mount *)context;
	truncate = (flags & USERFS_OPEN_TRUNCATE) != 0U;

	/* The RELEASE of the content before may still be on its way to another thread. */
	error = mount_wait_node(mount, node_number);
	if (error != 0)
		return cl_mount_errno(error);

	/* A file to be emptied is writable, and no earlier write of it is left. */
	if (truncate != 0) {
		error = cl_mount_truncate_ready(mount, node_number);
		if (error != 0)
			return cl_mount_errno(error);
	}

	/* A file fetched for the user is taken over; else one is chosen and held. */
	(void)pthread_mutex_lock(&mount->choosing);

	open_content = NULL;
	if (truncate == 0)
		open_content = mount_adopt(mount, node_number);
	adopted = open_content != NULL ? 1 : 0;
	if (adopted == 0) {
		error = mount_prepare(mount, node_number, truncate, &open_content);
		if (error != 0) {
			(void)pthread_mutex_unlock(&mount->choosing);
			return cl_mount_errno(error);
		}
	}

	/* The attributes must say the size of the file handed over. */
	error = fstat(open_content->descriptor, &info);
	if (error != 0) {
		mount_content_give_up(mount, open_content);
		(void)pthread_mutex_unlock(&mount->choosing);
		return EIO;
	}
	mount_attr_base(&attr, node_number, 0, open_content->read_only != 0 || open_content->file == 0ULL, open_content->modified);
	attr.size = (uint64_t)info.st_size;
	attr.blocks = mount_blocks(mount_present(&open_content->ranges, attr.size));
	if (open_content->written != 0) {
		attr.mtime = (int64_t)info.st_mtime;
		attr.atime = attr.mtime;
		attr.ctime = attr.mtime;
	}
	reply = 0U;
	if (open_content->ranges.whole != 0U)
		reply = USERFS_REPLY_PRESENT;

	/* The table has the content before the answer: a FETCH may come at once. */
	(void)pthread_mutex_lock(&mount->lock);

	open_content->content = content;
	open_content->next = mount->opens;
	mount->opens = open_content;
	if (adopted != 0)
		cl_fetch_adopted_locked(mount->fetch, open_content);

	(void)pthread_mutex_unlock(&mount->lock);
	(void)pthread_mutex_unlock(&mount->choosing);

	/* A refused answer brings no RELEASE. */
	error = userfs_answer_open(call, open_content->descriptor, reply, &attr);
	if (error != 0)
		mount_content_give_up(mount, open_content);

	/* Answered. */
	return 0;
}

/* Keeps FETCH until the transfers have brought the bytes. */
static int
mount_fetch(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content,
	uint64_t offset,
	uint64_t length)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	int error;

	(void)node;
	mount = (struct cl_mount *)context;

	/* The content cannot leave while its want is queued. */
	(void)pthread_mutex_lock(&mount->lock);

	open_content = cl_mount_find_locked(mount, content);
	if (open_content == NULL)
		error = ESTALE;
	else if (mount->fetch == NULL)
		error = EIO;
	else
		error = cl_fetch_want_locked(mount->fetch, open_content, offset, length, mount_fetched, call);

	(void)pthread_mutex_unlock(&mount->lock);

	/* Refused: the call is answered at once. */
	if (error != 0)
		return cl_mount_errno(error);

	/* Succeeded: mount_fetched answers it. */
	return 0;
}

/* Answers a FETCH that waited. */
static void
mount_fetched(
	void *context,
	int error)
{
	struct userfs_call *call;

	call = (struct userfs_call *)context;
	if (error != 0) {
		(void)userfs_answer_error(call, cl_mount_errno(error));
		return;
	}
	(void)userfs_answer_done(call);
}

/* Every commit of this side is durable before it returns. */
static int
mount_sync(
	void *context,
	struct userfs_call *call,
	uint64_t node,
	uint64_t content)
{
	(void)context;
	(void)node;
	(void)content;
	(void)userfs_answer_done(call);

	/* Answered. */
	return 0;
}

/*
 * The kernel is done with a content.  Two kinds stay in the table until they
 * are finished, so that the next OPEN waits for that: one whose bytes still
 * come from a payload (the next OPEN must not find a part of bytes that only
 * this machine has), and one whose bytes are not its version's (its copy must
 * be gone first).
 */
static void
mount_release(
	void *context,
	uint64_t node,
	uint64_t content,
	uint32_t flags,
	const struct userfs_attr *attr)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	struct cl_fetch_want *wants;
	uint64_t file;
	unsigned users;
	int written;
	int job;

	(void)node;
	mount = (struct cl_mount *)context;

	/* The time of the last change goes into the write's record first. */
	if ((flags & USERFS_RELEASE_MODIFIED) != 0U) {
		written = 0;
		file = 0ULL;
		(void)pthread_mutex_lock(&mount->lock);
		open_content = cl_mount_find_locked(mount, content);
		if (open_content != NULL && open_content->written != 0 && open_content->gone == 0) {
			written = 1;
			file = open_content->file;
		}
		(void)pthread_mutex_unlock(&mount->lock);
		if (written != 0 && attr != NULL)
			cl_mount_write_closed(mount, file, attr->mtime);
	}

	/* Takes the content's wants from it and lets it leave the table. */
	(void)pthread_mutex_lock(&mount->lock);

	open_content = cl_mount_find_locked(mount, content);
	users = 0U;
	wants = NULL;
	job = 0;
	/* An emptied file the program had is its write, whatever it holds. */
	if (open_content != NULL && (flags & USERFS_RELEASE_UNUSED) == 0U)
		open_content->unused = 0;
	if (open_content != NULL) {
		wants = cl_fetch_release_locked(mount->fetch, open_content, &job);
		if (job != 0) {
			mount_content_remove_locked(mount, open_content);
			open_content->content = 0ULL;
			open_content->next = mount->jobs;
			mount->jobs = open_content;
		} else {
			open_content->released = 1;
			if (open_content->unsound == 0 && (open_content->source < 0 || open_content->ranges.whole != 0U))
				mount_content_remove_locked(mount, open_content);
			users = open_content->users;
		}
	}

	(void)pthread_mutex_unlock(&mount->lock);

	cl_fetch_fail(wants, ECANCELED);

	/* A fetch thread still at work finishes it when it is done. */
	if (open_content != NULL && job == 0 && users == 0U)
		cl_mount_content_finish(mount, open_content);
}

/*
 * Records the parts of a content that are there; called by the only thread
 * that changes its ranges, without mount->lock.
 */
void
cl_mount_content_record(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	char *object;
	const char *sha256;

	/* A link's bytes are no copy of the store. */
	if (open_content->file == 0ULL)
		return;

	/* The object may be renamed by the account meanwhile. */
	(void)pthread_mutex_lock(&mount->lock);

	object = strdup(open_content->object);

	(void)pthread_mutex_unlock(&mount->lock);

	if (object == NULL)
		return;

	/* The hash of the whole is kept only once every byte is there. */
	sha256 = "";
	if (open_content->ranges.whole != 0U)
		sha256 = open_content->sha256;

	/* A copy the store has replaced meanwhile is not its concern any more. */
	(void)cl_store_filled(mount->account->store, object, open_content->file, &open_content->ranges, sha256);
	free(object);
}

/*
 * Frees a released content that no fetch thread uses: gives up a copy whose
 * bytes are not its version's, or completes a file whose bytes come from a
 * payload and records its parts; then gives up its hold.
 */
void
cl_mount_content_finish(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	uint64_t file;
	int advanced;
	int completed;
	int written;
	int unused;

	/* The kernel writes it no more, so the rest of the payload goes in. */
	completed = 0;
	if (open_content->source >= 0 && open_content->ranges.whole == 0U && open_content->unsound == 0)
		completed = mount_complete(mount, open_content);

	/* Records what came, unless the copy is not to be kept. */
	(void)pthread_mutex_lock(&mount->lock);

	advanced = cl_fetch_advanced_locked(open_content);

	(void)pthread_mutex_unlock(&mount->lock);

	if (open_content->unsound != 0)
		mount_content_forget(mount, open_content);
	else if (advanced != 0 || completed != 0)
		cl_mount_content_record(mount, open_content);

	/* Out of the table, waking an OPEN that waits, and gone. */
	(void)pthread_mutex_lock(&mount->lock);

	mount_content_remove_locked(mount, open_content);
	written = open_content->written != 0 && open_content->gone == 0;
	file = open_content->file;
	unused = open_content->unused;

	(void)pthread_mutex_unlock(&mount->lock);

	mount_content_drop(mount, open_content);

	/* A closed write is settled. */
	if (written != 0)
		cl_mount_settle_queue(mount, file, unused, 0);
}

/* Gives up the store's copy of a content, which its own hold would keep. */
static void
mount_content_forget(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	char *object;

	if (open_content->file == 0ULL)
		return;

	(void)pthread_mutex_lock(&mount->lock);

	object = strdup(open_content->object);

	(void)pthread_mutex_unlock(&mount->lock);

	if (object == NULL)
		return;

	/* The kernel has let the file go; a copy replaced meanwhile is left alone. */
	cl_store_hold(mount->account->store, open_content->file, 0);
	(void)cl_store_forget(mount->account->store, object, open_content->file);
	cl_store_hold(mount->account->store, open_content->file, 1);
	free(object);
}

/* Copies the units a file lacks from its payload; 1 when it is whole now. */
static int
mount_complete(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	unsigned char *buffer;
	uint64_t units;
	uint64_t first;
	uint64_t last;
	uint64_t offset;
	uint64_t end;
	ssize_t got;
	ssize_t written;
	size_t want;
	int error;

	buffer = malloc(USERFS_UNIT);
	if (buffer == NULL)
		return 0;
	units = open_content->size / (uint64_t)USERFS_UNIT;
	if (open_content->size % (uint64_t)USERFS_UNIT != 0ULL)
		units++;

	/* Each hole, a unit at a time; what cannot be copied stays a hole. */
	for (;;) {
		error = cl_ranges_missing(&open_content->ranges, 0ULL, units, &first, &last);
		if (error != 0)
			break;
		offset = first * (uint64_t)USERFS_UNIT;
		end = offset + (uint64_t)USERFS_UNIT;
		if (end > open_content->size)
			end = open_content->size;
		want = (size_t)(end - offset);
		got = pread(open_content->source, buffer, want, (off_t)offset);
		if (got != (ssize_t)want)
			break;
		written = pwrite(open_content->descriptor, buffer, want, (off_t)offset);
		if (written != (ssize_t)want)
			break;
		(void)pthread_mutex_lock(&mount->lock);
		error = cl_ranges_add(&open_content->ranges, first, first + 1ULL);
		(void)pthread_mutex_unlock(&mount->lock);
		if (error != 0)
			break;
	}
	free(buffer);

	/* A file with every unit is whole. */
	error = cl_ranges_missing(&open_content->ranges, 0ULL, units, &first, &last);
	if (error != ENOENT)
		return 0;
	(void)pthread_mutex_lock(&mount->lock);
	open_content->ranges.whole = 1U;
	(void)pthread_mutex_unlock(&mount->lock);
	return 1;
}

/* Reports 1 when a program has object open; called with the account locked. */
static int
mount_hook_open(
	void *context,
	const char *object)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	int held;
	int compared;

	mount = (struct cl_mount *)context;
	held = 0;

	/* Looks for a content of the object. */
	(void)pthread_mutex_lock(&mount->lock);

	for (open_content = mount->opens; open_content != NULL; open_content = open_content->next) {
		compared = strcmp(open_content->object, object);
		if (compared == 0) {
			held = 1;
			break;
		}
	}

	(void)pthread_mutex_unlock(&mount->lock);

	/* Whether it is open. */
	return held;
}

/* An object goes by another id now; called with the account locked. */
static void
mount_hook_moved(
	void *context,
	const char *from,
	const char *to)
{
	struct cl_mount *mount;
	struct cl_open *open_content;
	uint64_t held;
	int compared;

	mount = (struct cl_mount *)context;

	/* Renames the object of every content that had the old id. */
	held = 0U;
	(void)pthread_mutex_lock(&mount->lock);

	for (open_content = mount->opens; open_content != NULL; open_content = open_content->next) {
		compared = strcmp(open_content->object, from);
		if (compared == 0 && open_content->gone == 0)
			held = open_content->node;
		mount_content_moved_locked(open_content, from, to);
	}
	for (open_content = mount->jobs; open_content != NULL; open_content = open_content->next)
		mount_content_moved_locked(open_content, from, to);

	(void)pthread_mutex_unlock(&mount->lock);

	/* A program that has it open keeps its number. */
	if (held != 0U)
		mount_keep_number(mount, to, held);
}

/*
 * A thing listed under its real id before it was known to be ours has a
 * number of its own.  The number a content is on stays the thing's, so that
 * no second content is opened on the same file.  Called with the account
 * locked.
 */
static void
mount_keep_number(
	struct cl_mount *mount,
	const char *object,
	uint64_t node)
{
	struct cl_seen seen;
	struct cl_open *other;
	int error;

	error = cl_tree_get(mount->account->tree, object, &seen);
	if (error != 0 || seen.node == node)
		return;

	/* A content on the number shown now keeps that one. */
	(void)pthread_mutex_lock(&mount->lock);
	other = cl_mount_content_of_node_locked(mount, seen.node);
	(void)pthread_mutex_unlock(&mount->lock);
	if (other != NULL)
		return;

	/* The number stays as it is when the tree cannot take it. */
	(void)cl_tree_take(mount->account->tree, object, node);
}

/* Gives a content of from the name to. */
static void
mount_content_moved_locked(
	struct cl_open *open_content,
	const char *from,
	const char *to)
{
	char *renamed;
	int compared;

	compared = strcmp(open_content->object, from);
	if (compared != 0)
		return;

	/* Without memory the content must not go on under the old name. */
	renamed = strdup(to);
	if (renamed == NULL) {
		open_content->unsound = 1;
		return;
	}
	free(open_content->object);
	open_content->object = renamed;
}

/* Copies an entry of the tree; called with the account locked. */
static int
mount_node_copy(
	const struct cl_seen *seen,
	struct mount_node *node)
{
	const char *version;
	const char *url;
	const char *parent;

	/* The plain fields. */
	memset(node, 0, sizeof(*node));
	node->node = seen->node;
	node->kind = seen->kind;
	node->size = seen->size;
	node->modified = seen->modified;
	node->read_only = seen->read_only;

	/* The strings, "" where the tree has none. */
	version = seen->version;
	if (version == NULL)
		version = "";
	url = seen->url;
	if (url == NULL)
		url = "";
	parent = seen->parent;
	if (parent == NULL)
		parent = "";
	node->object = strdup(seen->object);
	node->version = strdup(version);
	node->url = strdup(url);
	node->parent = strdup(parent);
	node->name = strdup(seen->name);
	if (node->object == NULL || node->version == NULL || node->url == NULL ||
	    node->parent == NULL || node->name == NULL) {
		mount_node_clear(node);
		return ENOMEM;
	}

	/* Succeeded: the caller frees the copy with mount_node_clear. */
	return 0;
}

/* Frees the strings of a copied entry. */
static void
mount_node_clear(
	struct mount_node *node)
{
	free(node->object);
	free(node->version);
	free(node->url);
	free(node->parent);
	free(node->name);
	memset(node, 0, sizeof(*node));
}

/* Copies the tree's entry of a number; ENOENT when the tree has none. */
static int
mount_node_read(
	struct cl_mount *mount,
	uint64_t number,
	struct mount_node *node)
{
	struct cl_seen seen;
	int error;

	/* Copies under the account's lock: the tree's strings are not ours. */
	cl_account_lock(mount->account);
	error = cl_tree_node(mount->account->tree, number, &seen);
	if (error == 0)
		error = mount_node_copy(&seen, node);
	cl_account_unlock(mount->account);
	if (error != 0)
		return error;

	/* Succeeded: node is the caller's copy. */
	return 0;
}

/*
 * The attributes of a tree entry.  A file that is being written is told by its
 * file; blocks count only the bytes that are here, so a file whose bytes are
 * all still at the service has none.
 */
static int
mount_node_attr(
	struct cl_mount *mount,
	const struct mount_node *node,
	struct userfs_attr *attr)
{
	struct cl_open *open_content;
	struct cl_copy copy;
	struct stat info;
	char *text;
	size_t length;
	uint64_t present;
	int link;
	int current;
	int answered;
	int written;
	int error;

	link = mount_is_link(node->kind);
	mount_attr_base(attr, node->node, node->kind == CL_FOLDER, node->read_only != 0 || link != 0, node->modified);

	/* A folder has no bytes. */
	if (node->kind == CL_FOLDER)
		return 0;

	/* A document or shortcut is a small file holding its URL. */
	if (link != 0) {
		text = NULL;
		length = 0U;
		error = mount_link_text(mount, node->url, &text, &length);
		if (error != 0)
			return error;
		free(text);
		attr->size = (uint64_t)length;
		attr->blocks = mount_blocks(attr->size);
		return 0;
	}

	/* A write not settled yet says what the file is, open or not. */
	written = 0;
	error = mount_written_attr(mount, node, attr, &written);
	if (error != 0)
		return error;

	/* A content that is open knows which bytes are here. */
	answered = 0;
	(void)pthread_mutex_lock(&mount->lock);

	open_content = mount_find_node_locked(mount, node->node);
	if (open_content != NULL) {
		answered = 1;
		if (written == 0)
			attr->blocks = mount_blocks(mount_present(&open_content->ranges, open_content->size));
		if (open_content->written != 0 && fstat(open_content->descriptor, &info) == 0) {
			attr->size = (uint64_t)info.st_size;
			attr->blocks = mount_blocks(attr->size);
			attr->mtime = (int64_t)info.st_mtime;
			attr->atime = attr->mtime;
			attr->ctime = attr->mtime;
		}
	}

	(void)pthread_mutex_unlock(&mount->lock);

	if (answered != 0 || written != 0)
		return 0;

	/* Otherwise the parts of a copy of this version, if there is one. */
	error = cl_store_copy(mount->account->store, node->object, &copy);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	present = 0ULL;
	current = mount_copy_current(mount, node, &copy);
	if (current != 0)
		present = mount_present(&copy.ranges, copy.size);
	cl_copy_clear(&copy);
	attr->blocks = mount_blocks(present);

	/* Succeeded: the attributes are complete. */
	return 0;
}

/*
 * The size and times of a node: the tree's, or, while a write of it waits to
 * be settled, the figures of its file in edit/, the one an OPEN hands out.
 * Both are read under one lock of the account, so that the moment a write is
 * settled never shows the old size.
 */
static int
mount_written_attr(
	struct cl_mount *mount,
	const struct mount_node *node,
	struct userfs_attr *attr,
	int *written)
{
	struct cl_account *account;
	struct cl_write write;
	struct cl_seen seen;
	struct stat info;
	const char *object;
	int descriptor;
	int shared;
	int unused;
	int error;

	account = mount->account;
	cl_account_lock(account);

	/* The tree as it is now. */
	object = node->object;
	attr->size = node->size;
	error = cl_tree_node(account->tree, node->node, &seen);
	if (error == 0) {
		object = seen.object;
		attr->size = seen.size;
		attr->mtime = seen.modified;
		attr->atime = seen.modified;
		attr->ctime = seen.modified;
	}

	/* A write of it, unless it only empties a file no program used. */
	error = cl_store_write_of(account->store, object, &write);
	unused = 0;
	if (error == 0)
		unused = cl_mount_settle_unused(mount, write.file);
	if (error == 0 && unused == 0) {
		descriptor = -1;
		shared = 0;
		error = cl_store_open_write(account->store, write.file, &descriptor, &shared);
		if (error == 0 && fstat(descriptor, &info) != 0)
			error = errno;
		if (error == 0) {
			attr->size = (uint64_t)info.st_size;
			attr->blocks = mount_blocks(attr->size);
			attr->mtime = write.modified >= 0 ? write.modified : (int64_t)info.st_mtime;
			attr->atime = attr->mtime;
			attr->ctime = attr->mtime;
			*written = 1;
		}
		if (descriptor >= 0)
			(void)close(descriptor);
	}
	cl_write_clear(&write);
	cl_account_unlock(account);
	if (error == ENOENT)
		error = 0;
	return error;
}

/* Reports 1 for a document or a shortcut, of which only the URL can be had. */
static int
mount_is_link(
	unsigned kind)
{
	if (kind == CL_DOCUMENT)
		return 1;
	if (kind == CL_SHORTCUT)
		return 1;
	return 0;
}

/* Fills the attributes every answer shares; size and blocks are the caller's. */
static void
mount_attr_base(
	struct userfs_attr *attr,
	uint64_t node,
	int folder,
	int read_only,
	int64_t modified)
{
	memset(attr, 0, sizeof(*attr));
	attr->node = node;

	/* The user's own, without the write bit where nothing can be written. */
	if (folder != 0) {
		attr->mode = S_IFDIR | 0700U;
		attr->nlink = 2U;
	} else {
		attr->mode = S_IFREG | 0600U;
		attr->nlink = 1U;
	}
	if (read_only != 0)
		attr->mode &= ~0222U;

	/* The service tells one time. */
	attr->mtime = modified;
	attr->atime = modified;
	attr->ctime = modified;
}

/* The 512-byte blocks of that many bytes, rounded up. */
static uint64_t
mount_blocks(
	uint64_t bytes)
{
	return bytes / 512ULL + (bytes % 512ULL != 0ULL ? 1ULL : 0ULL);
}

/* How many of the first size bytes the ranges have. */
static uint64_t
mount_present(
	const struct cl_ranges *ranges,
	uint64_t size)
{
	uint64_t total;
	uint64_t start;
	uint64_t end;
	uint32_t index;

	/* A whole file is all of it. */
	if (ranges->whole != 0U)
		return size;

	/* Adds each run of units, the last one cut at the end of the file. */
	total = 0ULL;
	for (index = 0U; index < ranges->count; index++) {
		start = ranges->list[index].first * (uint64_t)USERFS_UNIT;
		end = ranges->list[index].last * (uint64_t)USERFS_UNIT;
		if (end > size)
			end = size;
		if (end > start)
			total += end - start;
	}

	/* The bytes that are here. */
	return total;
}

/* Finds a content of a node, with mount->lock held; NULL when there is none. */
static struct cl_open *
mount_find_node_locked(
	struct cl_mount *mount,
	uint64_t node)
{
	struct cl_open *open_content;

	for (open_content = mount->opens; open_content != NULL; open_content = open_content->next) {
		if (open_content->node == node)
			return open_content;
	}
	return NULL;
}

/* Waits until no content of the node is in the table; EBUSY after a while. */
static int
mount_wait_node(
	struct cl_mount *mount,
	uint64_t node)
{
	struct timespec until;
	struct cl_open *open_content;
	int waited;
	int error;

	/* The end of the wait. */
	error = clock_gettime(CLOCK_MONOTONIC, &until);
	if (error != 0)
		return errno;
	until.tv_sec += MOUNT_OPEN_WAIT_SECONDS;

	/* Sleeps while the content of the node is there. */
	waited = 0;
	(void)pthread_mutex_lock(&mount->lock);

	for (;;) {
		open_content = mount_find_node_locked(mount, node);
		if (open_content == NULL)
			break;
		if (waited == ETIMEDOUT)
			break;
		waited = pthread_cond_timedwait(&mount->left, &mount->lock, &until);
	}

	(void)pthread_mutex_unlock(&mount->lock);

	/* The RELEASE never came. */
	if (open_content != NULL)
		return EBUSY;

	/* Succeeded: the node may be opened. */
	return 0;
}

/*
 * Makes the content of a node: the file and what it holds.  A file that had to
 * be settled first is looked at again from the tree.
 */
static int
mount_prepare(
	struct cl_mount *mount,
	uint64_t number,
	int truncate,
	struct cl_open **result)
{
	struct mount_node node;
	int attempt;
	int again;
	int error;

	*result = NULL;

	/* Again when a write was settled, or its settle cancelled, meanwhile. */
	error = EIO;
	for (attempt = 0; attempt < 4; attempt++) {
		memset(&node, 0, sizeof(node));
		error = mount_node_read(mount, number, &node);
		if (error == ENOENT)
			return ESTALE;
		if (error != 0)
			return error;
		again = 0;
		error = mount_open_node(mount, &node, truncate, attempt == 3, result, &again);
		mount_node_clear(&node);
		if (error != 0 || again == 0)
			break;
	}
	if (error != 0)
		return error;

	/* Succeeded unless it still asks to be looked at again. */
	if (*result == NULL)
		return EIO;
	return 0;
}

/*
 * Chooses the file of one tree entry: the URL file of a document, an empty
 * file for an OPEN that truncates, the file of an unsettled write, a copy of
 * this version, or a new file with holes.
 */
static int
mount_open_node(
	struct cl_mount *mount,
	const struct mount_node *node,
	int truncate,
	int last,
	struct cl_open **result,
	int *again)
{
	struct cl_open *open_content;
	struct cl_write write;
	int link;
	int error;

	/* Folders are not opened this way. */
	if (node->kind == CL_FOLDER)
		return EISDIR;

	/* What the content was opened as. */
	open_content = calloc(1U, sizeof(*open_content));
	if (open_content == NULL)
		return ENOMEM;
	open_content->node = node->node;
	open_content->source = -1;
	open_content->descriptor = -1;
	open_content->size = node->size;
	open_content->modified = node->modified;
	open_content->read_only = node->read_only;
	open_content->object = strdup(node->object);
	open_content->version = strdup(node->version);
	open_content->parent = strdup(node->parent);
	open_content->name = strdup(node->name);
	if (open_content->object == NULL || open_content->version == NULL ||
	    open_content->parent == NULL || open_content->name == NULL) {
		mount_content_free(open_content);
		return ENOMEM;
	}

	/* A document or shortcut is its URL; an unsettled write is what opens. */
	link = mount_is_link(node->kind);
	if (link != 0) {
		error = mount_open_link(mount, node, open_content);
	} else if (truncate != 0) {
		error = cl_mount_truncate(mount, open_content);
	} else {
		error = cl_store_write_of(mount->account->store, node->object, &write);
		if (error == 0) {
			error = cl_mount_settle_open(mount, write.file, again);
			if (error == 0 && *again == 0)
				error = mount_open_written(mount, &write, last, open_content, again);
			cl_write_clear(&write);
		} else if (error == ENOENT) {
			error = mount_open_cached(mount, node, open_content);
		}
	}

	/* A failure, or a write that is to be looked at again, gives no content. */
	if (error != 0 || *again != 0) {
		mount_content_drop(mount, open_content);
		if (error != 0)
			return error;
		return 0;
	}
	*result = open_content;

	/* Succeeded: the content holds its file. */
	return 0;
}

/* A document or shortcut: a file without a name holding the URL file, whole. */
static int
mount_open_link(
	struct cl_mount *mount,
	const struct mount_node *node,
	struct cl_open *open_content)
{
	char path[PATH_MAX];
	char *text;
	size_t length;
	size_t done;
	ssize_t written;
	int descriptor;
	int needed;
	int error;

	/* The text the file holds. */
	text = NULL;
	length = 0U;
	error = mount_link_text(mount, node->url, &text, &length);
	if (error != 0)
		return error;

	/* A file in the account's directory, its name removed at once. */
	needed = snprintf(path, sizeof(path), "%s/link.XXXXXX", mount->account->directory);
	if (needed < 0 || (size_t)needed >= sizeof(path)) {
		free(text);
		return ENAMETOOLONG;
	}
	descriptor = mkstemp(path);
	if (descriptor < 0) {
		error = errno;
		free(text);
		return error;
	}
	(void)fcntl(descriptor, F_SETFD, FD_CLOEXEC);
	(void)unlink(path);

	/* Writes it all. */
	done = 0U;
	while (done < length) {
		written = write(descriptor, text + done, length - done);
		if (written < 0) {
			error = errno;
			if (error == EINTR)
				continue;
			(void)close(descriptor);
			free(text);
			return error;
		}
		done += (size_t)written;
	}
	free(text);
	open_content->descriptor = descriptor;
	open_content->size = (uint64_t)length;
	open_content->ranges.whole = 1U;

	/* Succeeded: the whole file is here. */
	return 0;
}

/*
 * An unsettled write: its file in edit/ is what opens.  A file shared with a
 * queued payload is settled first, then looked at again.
 */
static int
mount_open_written(
	struct cl_mount *mount,
	const struct cl_write *write,
	int last,
	struct cl_open *open_content,
	int *again)
{
	struct stat info;
	int descriptor;
	int shared;
	int error;

	/* Opens the file of the write. */
	descriptor = -1;
	shared = 0;
	error = cl_store_open_write(mount->account->store, write->file, &descriptor, &shared);
	if (error != 0)
		return error;

	/* A file that a queued change also has must not be handed to a program. */
	if (shared != 0) {
		(void)close(descriptor);
		if (last != 0)
			return EIO;
		error = cl_mount_settle_held(mount, write->file);
		if (error != 0)
			return EIO;
		*again = 1;
		return 0;
	}

	open_content->file = write->file;
	cl_store_hold(mount->account->store, open_content->file, 1);
	open_content->descriptor = descriptor;
	error = fstat(descriptor, &info);
	if (error != 0)
		return errno;
	open_content->size = (uint64_t)info.st_size;
	open_content->modified = (int64_t)info.st_mtime;
	open_content->written = 1;
	open_content->ranges.whole = 1U;

	/* Succeeded: the write's bytes are what the program sees. */
	return 0;
}

/*
 * A copy of this version opens as it is.  A copy a queued change also has is
 * kept as the source of a new file, so that the program never gets the
 * payload's own file.  Without such a copy a new file is made.
 */
static int
mount_open_cached(
	struct cl_mount *mount,
	const struct mount_node *node,
	struct cl_open *open_content)
{
	struct cl_copy copy;
	struct stat info;
	int descriptor;
	int shared;
	int current;
	int error;

	/* The copy of the object, if there is one of this version. */
	error = cl_store_copy(mount->account->store, node->object, &copy);
	if (error == ENOENT)
		return mount_open_new(mount, node, open_content);
	if (error != 0)
		return error;
	current = mount_copy_current(mount, node, &copy);

	/* Opens it; a copy whose file is gone or of another size counts as none. */
	descriptor = -1;
	shared = 0;
	if (current != 0) {
		error = cl_store_open_copy(mount->account->store, node->object, &copy, &descriptor, &shared);
		if (error != 0)
			current = 0;
	}
	if (current != 0) {
		error = fstat(descriptor, &info);
		if (error != 0 || (uint64_t)info.st_size != copy.size) {
			(void)close(descriptor);
			current = 0;
		}
	}
	if (current == 0) {
		cl_copy_clear(&copy);
		return mount_open_new(mount, node, open_content);
	}
	memcpy(open_content->sha256, copy.sha256, sizeof(open_content->sha256));

	/* A copy of its own: the program gets it. */
	if (shared == 0) {
		open_content->file = copy.file;
		cl_store_hold(mount->account->store, open_content->file, 1);
		open_content->descriptor = descriptor;
		open_content->ranges = copy.ranges;
		memset(&copy.ranges, 0, sizeof(copy.ranges));
		if (open_content->size == 0ULL)
			open_content->ranges.whole = 1U;
		cl_copy_clear(&copy);
		return 0;
	}

	/* Bytes not sent yet: the new file is filled from them, not from the service. */
	cl_copy_clear(&copy);
	open_content->source = descriptor;
	return mount_open_new(mount, node, open_content);
}

/* Makes a new file of the full size with no bytes in it yet. */
static int
mount_open_new(
	struct cl_mount *mount,
	const struct mount_node *node,
	struct cl_open *open_content)
{
	struct cl_copy copy;
	int descriptor;
	int compared;
	int error;

	/* A thing not at the service yet has its bytes here or nowhere. */
	if (open_content->source < 0) {
		compared = strncmp(node->object, "new-", 4U);
		if (compared == 0)
			return EIO;
	}

	/* The store makes it and records it as the object's copy. */
	descriptor = -1;
	memset(&copy, 0, sizeof(copy));
	error = cl_store_new_copy(mount->account->store, node->object, node->version, node->size, &descriptor, &copy);
	if (error != 0)
		return error;
	open_content->file = copy.file;
	cl_store_hold(mount->account->store, open_content->file, 1);
	open_content->descriptor = descriptor;
	cl_copy_clear(&copy);

	/* Nothing to fetch in an empty file. */
	if (node->size == 0ULL)
		open_content->ranges.whole = 1U;

	/* Succeeded: the file waits for its bytes. */
	return 0;
}

/*
 * Reports 1 when a copy holds the bytes of the version the tree shows.  A
 * copy may carry the name this account gave the bytes (ours) while the tree
 * shows the service's name for them; both then name the item the tree shows.
 */
static int
mount_copy_current(
	struct cl_mount *mount,
	const struct mount_node *node,
	const struct cl_copy *copy)
{
	struct cl_item item;
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	int compared;
	int same;
	int gone;
	int error;

	/* Bytes of another length are not the version's, and no version names nothing. */
	if (copy->size != node->size || copy->version == NULL || node->version[0] == '\0')
		return 0;

	/* The same name is the same bytes. */
	compared = strcmp(copy->version, node->version);
	if (compared == 0)
		return 1;

	/* Reads the service's item of the object. */
	error = ol_key(key, sizeof(key), "drive", node->object);
	if (error != 0)
		return 0;
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(mount->account->db, key, &value, &length, &gone);
	if (error != 0 || gone != 0) {
		free(value);
		return 0;
	}
	memset(&item, 0, sizeof(item));
	error = cl_item_read(value, length, &item);
	free(value);
	if (error != 0)
		return 0;

	/* Both the shown version and the copy's must be names of this item. */
	same = cl_item_same(&item, node->version);
	if (same != 0)
		same = cl_item_same(&item, copy->version);
	cl_item_clear(&item);
	if (same != 0)
		return 1;

	/* Another version. */
	return 0;
}

/*
 * The text of a document's or shortcut's file.  A URL that is not https, or
 * has a byte that could begin another line, gives the service's page instead.
 */
static int
mount_link_text(
	struct cl_mount *mount,
	const char *url,
	char **text,
	size_t *length)
{
	const char *target;
	char *made;
	size_t room;
	int safe;
	int compared;
	int needed;

	*text = NULL;
	*length = 0U;

	/* The page a URL that cannot be used is replaced with. */
	target = url;
	safe = mount_url_safe(url);
	if (safe == 0) {
		target = "https://onedrive.live.com/";
		compared = strcmp(mount->account->remote->name, "Google Drive");
		if (compared == 0)
			target = "https://drive.google.com/";
	}

	/* The shortcut file's two lines. */
	room = strlen(target) + sizeof("[InternetShortcut]\r\nURL=\r\n");
	made = malloc(room);
	if (made == NULL)
		return ENOMEM;
	needed = snprintf(made, room, "[InternetShortcut]\r\nURL=%s\r\n", target);
	if (needed < 0 || (size_t)needed >= room) {
		free(made);
		return EIO;
	}
	*text = made;
	*length = (size_t)needed;

	/* Succeeded: the caller frees the text. */
	return 0;
}

/* Reports 1 for an https URL with no byte that is a space, a control or DEL. */
static int
mount_url_safe(
	const char *url)
{
	const unsigned char *at;
	int compared;

	if (url == NULL)
		return 0;
	compared = strncmp(url, "https://", 8U);
	if (compared != 0)
		return 0;

	/* A line break would let the service write more lines into the file. */
	for (at = (const unsigned char *)url; *at != '\0'; at++) {
		if (*at <= 0x20U || *at == 0x7fU)
			return 0;
	}
	return 1;
}

/* Lets go of a content's file in the store and frees it. */
static void
mount_content_drop(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	uint64_t file;

	file = open_content->file;
	mount_content_free(open_content);
	if (file != 0ULL)
		cl_store_hold(mount->account->store, file, 0);
}

/* Closes a content's descriptors and frees it; the store is not told. */
static void
mount_content_free(
	struct cl_open *open_content)
{
	if (open_content->source >= 0)
		(void)close(open_content->source);
	if (open_content->descriptor >= 0)
		(void)close(open_content->descriptor);
	cl_fetch_state_free(open_content);
	cl_ranges_clear(&open_content->ranges);
	free(open_content->object);
	free(open_content->version);
	free(open_content->parent);
	free(open_content->name);
	free(open_content);
}

/* Takes a content out of the table and wakes whoever waits for it to leave. */
static void
mount_content_remove_locked(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	struct cl_open **link;

	for (link = &mount->opens; *link != NULL && *link != open_content; link = &(*link)->next)
		;
	if (*link == NULL) {
		for (link = &mount->jobs; *link != NULL && *link != open_content; link = &(*link)->next)
			;
	}
	if (*link != NULL)
		*link = open_content->next;
	open_content->next = NULL;
	(void)pthread_cond_broadcast(&mount->left);
}

/* A content of a node: one the kernel has, else a job; NULL when there is none. */
struct cl_open *
cl_mount_content_of_node_locked(
	struct cl_mount *mount,
	uint64_t node)
{
	struct cl_open *open_content;

	open_content = mount_find_node_locked(mount, node);
	if (open_content != NULL)
		return open_content;
	for (open_content = mount->jobs; open_content != NULL; open_content = open_content->next) {
		if (open_content->node == node)
			break;
	}
	return open_content;
}

/* mount_prepare for the fetcher's jobs. */
int
cl_mount_content_prepare(
	struct cl_mount *mount,
	uint64_t node,
	struct cl_open **result)
{
	*result = NULL;
	return mount_prepare(mount, node, 0, result);
}

/*
 * The job of a node, taken off the list for an OPEN once no thread works on
 * it; NULL when there is none (a job that finishes is waited for).  With
 * choosing held.
 */
static struct cl_open *
mount_adopt(
	struct cl_mount *mount,
	uint64_t node)
{
	struct cl_open *job;

	(void)pthread_mutex_lock(&mount->lock);

	for (;;) {
		for (job = mount->jobs; job != NULL; job = job->next) {
			if (job->node == node)
				break;
		}
		if (job == NULL)
			break;
		if (job->released == 0) {
			cl_fetch_adopt_locked(mount->fetch, job);
			if (job->users == 0U)
				break;
		}
		(void)pthread_cond_wait(&mount->left, &mount->lock);
	}
	if (job != NULL)
		mount_content_remove_locked(mount, job);

	(void)pthread_mutex_unlock(&mount->lock);

	return job;
}

/*
 * An OPEN that gives no content: one someone waits for goes back to the jobs,
 * any other is dropped.
 */
static void
mount_content_give_up(
	struct cl_mount *mount,
	struct cl_open *open_content)
{
	uint64_t file;
	int waiting;
	int written;
	int unused;

	(void)pthread_mutex_lock(&mount->lock);

	mount_content_remove_locked(mount, open_content);
	written = open_content->written != 0 && open_content->gone == 0;
	file = open_content->file;
	unused = open_content->unused;
	waiting = cl_fetch_waiting_locked(open_content);
	if (waiting != 0) {
		open_content->content = 0ULL;
		open_content->next = mount->jobs;
		mount->jobs = open_content;
		cl_fetch_adopted_locked(mount->fetch, open_content);
	}

	(void)pthread_mutex_unlock(&mount->lock);

	if (waiting != 0)
		return;
	mount_content_drop(mount, open_content);
	if (written != 0)
		cl_mount_settle_queue(mount, file, unused, 0);
}

/*
 * Stops the job of a node, whose bytes are about to be replaced, and finishes
 * it; waiting callers of cl_fetch_whole are told it was cancelled.
 */
void
cl_mount_job_stop(
	struct cl_mount *mount,
	uint64_t node)
{
	struct cl_open *job;

	(void)pthread_mutex_lock(&mount->choosing);
	job = mount_adopt(mount, node);
	(void)pthread_mutex_unlock(&mount->choosing);
	if (job == NULL)
		return;

	(void)pthread_mutex_lock(&mount->lock);
	job->released = 1;
	(void)pthread_mutex_unlock(&mount->lock);
	cl_mount_content_finish(mount, job);
}

/* Takes the account lock for the store. */
static void
mount_store_lock(
	void *context)
{
	/* Also brings the tree and the order up to date with the tables. */
	cl_account_lock((struct cl_account *)context);
}

/* Gives the account lock back for the store. */
static void
mount_store_unlock(
	void *context)
{
	/* A settle that ended here passes its file's number on first. */
	cl_mount_standing_unlock((struct cl_account *)context);

	/* Lets the other threads of the account go on. */
	cl_account_unlock((struct cl_account *)context);
}

/*
 * Reports whether changes wait for object, and whether the last bytes among
 * them are the written bytes, going to the place the write names.  Called
 * with the account locked.
 */
static int
mount_store_last(
	void *context,
	const char *object,
	const struct cl_write *write,
	const char *sha256,
	int *waiting,
	int *there)
{
	struct cl_account *account;
	const struct cl_change *entry;
	size_t at;
	int differs;
	int same;
	int error;

	/* Refuses missing arguments. */
	if (context == NULL || object == NULL || write == NULL || waiting == NULL || there == NULL)
		return EINVAL;
	*waiting = 0;
	*there = 0;
	account = (struct cl_account *)context;

	/* A write that stands for a thing passes its number on at the unlock. */
	cl_mount_standing_note(account, write);

	/* Walks every waiting change of the object, the earliest first. */
	differs = 0;
	at = 0U;
	for (;;) {
		error = cl_order_of(account->order, object, &at, &entry);
		if (error != 0)
			break;
		*waiting = 1;

		/* A change that cannot be read, or removes the thing, ends any sameness. */
		if (entry->edit == NULL || entry->edit->op == CL_REMOVE) {
			differs = 1;
			continue;
		}

		/* A change that goes somewhere else than the write ends it too. */
		same = mount_same_place(account, entry->edit, write);
		if (same == 0)
			differs = 1;
	}

	/* Nothing waits, or something waiting does not fit: the bytes are sent. */
	if (*waiting == 0 || differs != 0)
		return 0;

	/* Without a hash of the write there is nothing to compare. */
	if (sha256 == NULL || sha256[0] == '\0')
		return 0;

	/* Compares with the last bytes among the waiting changes. */
	same = mount_same_bytes(account, object, at, sha256);
	if (same != 0)
		*there = 1;

	/* Succeeded: waiting and there say what the queue holds. */
	return 0;
}

/* Adds one change of a finished write, its bytes in payload/<uuid>. */
static int
mount_store_add(
	void *context,
	const char *object,
	const struct cl_edit *edit,
	const char *base,
	const char *uuid,
	uint64_t size,
	const char *sha256)
{
	struct ol_change change;
	struct cl_edit copy;
	uint64_t sequence;
	int error;

	/* Refuses missing arguments. */
	if (context == NULL || object == NULL || edit == NULL || base == NULL || uuid == NULL || sha256 == NULL)
		return EINVAL;

	/* The queue's record of the change; its strings are only borrowed. */
	memset(&change, 0, sizeof(change));
	(void)snprintf(change.uuid, sizeof(change.uuid), "%s", uuid);
	change.object = (char *)object;
	change.base = (char *)base;
	change.payload = (char *)uuid;
	change.payload_size = size;
	(void)snprintf(change.payload_hash, sizeof(change.payload_hash), "%s", sha256);

	/* The engine marks its own copy of the edit. */
	copy = *edit;
	sequence = 0ULL;
	error = cl_engine_add((struct cl_account *)context, &change, &copy, &sequence);
	if (error != 0)
		return error;

	/* Succeeded: the change is durable and waits to be sent. */
	return 0;
}

/* Reports 1 when every name and place the edit sets is what the write has. */
static int
mount_same_place(
	struct cl_account *account,
	const struct cl_edit *edit,
	const struct cl_write *write)
{
	const char *replaces;
	int same;

	/* A folder the edit moves to must be the write's folder, under either id. */
	if (edit->parent != NULL && edit->parent[0] != '\0') {
		same = mount_same_object(account, edit->parent, write->parent);
		if (same == 0)
			return 0;
	}

	/* A name the edit gives must be the write's name. */
	if (edit->name != NULL && edit->name[0] != '\0') {
		if (write->name == NULL || strcmp(edit->name, write->name) != 0)
			return 0;
	}

	/* A thing the edit replaces must be the one the write replaces. */
	if (edit->replaces != NULL && edit->replaces[0] != '\0') {
		replaces = write->replaces;
		if (replaces == NULL || strcmp(edit->replaces, replaces) != 0)
			return 0;
	}

	/* Succeeded: the edit goes where the write goes. */
	return 1;
}

/*
 * Reports 1 when two ids mean one thing: a thing that got its id at the
 * service may still be named by its "new-" id.
 */
static int
mount_same_object(
	struct cl_account *account,
	const char *one,
	const char *other)
{
	struct cl_seen first;
	struct cl_seen second;
	int error;
	int other_error;
	int compared;

	/* A write without the id can match nothing. */
	if (other == NULL)
		return 0;

	/* Equal ids need no lookup. */
	compared = strcmp(one, other);
	if (compared == 0)
		return 1;

	/* Resolves both ids; a thing that cannot be seen is not the same. */
	error = cl_tree_get(account->tree, one, &first);
	other_error = cl_tree_get(account->tree, other, &second);
	if (error != 0 || other_error != 0)
		return 0;

	/* Compares what each id means now. */
	compared = strcmp(first.object, second.object);
	if (compared != 0)
		return 0;

	/* Succeeded: both ids mean the same thing. */
	return 1;
}

/*
 * Reports 1 when the last waiting change of object that carries bytes carries
 * bytes with this SHA-256.  count: how many changes wait for object.
 */
static int
mount_same_bytes(
	struct cl_account *account,
	const char *object,
	size_t count,
	const char *sha256)
{
	const struct cl_change *entry;
	struct ol_change change;
	size_t index;
	size_t at;
	int carries;
	int same;
	int error;

	/* Goes back from the latest change until one has bytes. */
	for (index = count; index > 0U; index--) {
		at = index - 1U;
		error = cl_order_of(account->order, object, &at, &entry);
		if (error != 0)
			break;

		/* The queue's own record holds the hash of the bytes. */
		memset(&change, 0, sizeof(change));
		error = ol_queue_next(account->queue, NULL, entry->seq - 1ULL, &change);
		if (error != 0)
			break;

		/* A change that was settled meanwhile is not compared. */
		if (change.seq != entry->seq) {
			ol_change_clear(&change);
			break;
		}

		/* A change without bytes says nothing: looks further back. */
		carries = 0;
		if (change.payload != NULL && change.payload[0] != '\0')
			carries = 1;
		if (carries == 0) {
			ol_change_clear(&change);
			continue;
		}

		/* The latest bytes decide. */
		same = 0;
		if (strcmp(change.payload_hash, sha256) == 0)
			same = 1;
		ol_change_clear(&change);
		return same;
	}

	/* No bytes to compare with. */
	return 0;
}
