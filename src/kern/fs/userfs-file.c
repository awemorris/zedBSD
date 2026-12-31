/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The open files of a userfs mount.
 *
 * The bytes of a file are not passed through the daemon: the answer to OPEN
 * is a local file of the daemon's, the backing, and each open of the node
 * gets its own file of it, which the generic code then reads and maps.  The
 * opens of one node share one content, from the first of them to the close
 * of the last.  A directory's list is a local file of records that the
 * kernel reads itself.
 *
 * The local file may have only part of the bytes.  Before a read or a
 * mapping, the missing units of the range are asked for with FETCH and are
 * written by the daemon's FILL.  A FETCH belongs to the content, not to the
 * thread that asked, and any number of threads wait for it.
 *
 * Before the first change of a content, every byte is fetched and MODIFY
 * tells the daemon that the node changes.  From then on the local file alone
 * holds the file, whatever becomes of the daemon; its size and time are the
 * node's, and the RELEASE at its end says it was modified.
 *
 * The daemon is waited for with no lock held.
 */

#include <hal/hal.h>
#include <kern/atomic.h>
#include <kern/backing-claim.h>
#include <kern/file-io-policy.h>
#include <kern/file.h>
#include <kern/inode.h>
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/signal.h>
#include <kern/thread.h>
#include <kern/uaccess.h>
#include <kern/waitq.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>
#include <uapi/fcntl.h>
#include <uapi/stat.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "kern/fs/userfs-check.h"
#include "kern/fs/userfs-internal.h"

/* How long an open waits for another open of the same node to be answered. */
#define USERFS_OPEN_WAIT_MS		30000ULL

/* The most bytes one FETCH asks for, and how long one waits while no FILL comes. */
#define USERFS_FETCH_MAX		(8ULL << 20)
#define USERFS_FETCH_STALL_MS		60000ULL

/* The bytes of a file one chunk of the table of present units covers. */
#define USERFS_CHUNK_SPAN		((uint64_t)USERFS_PRESENT_CHUNK_BYTES * 8U * USERFS_UNIT)

/*
 * A directory's position: 0 is ".", 1 is "..", and the record at byte P of
 * the list is P plus this.
 */
#define USERFS_LIST_FIRST		8

/* The bytes read for one record, which covers the longest one, and the words that hold them. */
#define USERFS_RECORD_READ		296U
#define USERFS_RECORD_WORDS		(USERFS_RECORD_READ / 8U)

/*
 * The list of a directory that an open of it reads: the kernel's own open of
 * the file the daemon wrote, held in the outer file's f_data and replaced
 * under its f_lock.
 */
struct userfs_listing {
	struct file *file;
	uint64_t size;		/* of the list when it was taken */
	off_t next;		/* where the last read left the position, to tell a seek from a broken list */
};

/*
 * One FETCH of a content, on its list until it is answered and no thread
 * waits for it.  The content's lock keeps everything but content, offset and
 * length, which are set before it can be seen.
 */
struct userfs_fetch {
	struct userfs_content *content;
	struct userfs_fetch *next;
	uint64_t offset;
	uint64_t length;
	unsigned waiters;
	unsigned answered;
	int error;
};

/* What a thread waiting for a MODIFY of another thread looks at. */
struct userfs_modify_waiting {
	struct userfs_content *content;
};

/* What a thread waiting for a FETCH looks at. */
struct userfs_fetch_waiting {
	struct userfs_content *content;
	struct userfs_fetch *fetch;
	uint64_t start;			/* the first byte the thread wants */
	uint64_t progress;		/* the content's when the thread last looked */
};

static size_t userfs_keeper_ready(struct file_keeper *keeper, off_t offset, size_t length);
static struct file *userfs_keeper_plain(struct file_keeper *keeper);
static void userfs_keeper_put(struct file_keeper *keeper);
static int userfs_reg_prepare(struct file *file, unsigned how, off_t offset, size_t length);
static int userfs_reg_truncate(struct file *file, const struct inode_truncate_request *request, struct inode_truncate_result *result);
static int userfs_file_fsync(struct file *file);
static int userfs_content_acquire(struct inode *inode, int truncate, struct userfs_content **result, int *truncated);
static int userfs_content_resize(struct userfs_content *content, const struct inode_truncate_request *request, struct inode_truncate_result *result);
static int userfs_content_modified(struct userfs_content *content);
static int userfs_modify_ask(struct userfs_content *content);
static int userfs_modify_ready(void *context, int *error);
static int userfs_dir_close(struct file *file);
static int userfs_dir_prepare(struct file *file, unsigned how, off_t offset, size_t length);
static int userfs_dir_readdir(struct file *file, struct dirent *entry, int *eof);
static struct userfs_content *userfs_content_join(struct userfs_node *node);
static int userfs_opening_claim(struct userfs_node *node);
static void userfs_opening_done(struct userfs_node *node);
static int userfs_opening_ready(void *context, int *error);
static int userfs_content_start(struct inode *inode, int truncate, struct userfs_content **result, int *truncated);
static int userfs_content_new(struct userfs_connection *conn, struct inode *inode, struct userfs_content **result);
static int userfs_content_accept(struct userfs_content *content, const struct userfs_result *answer, int truncate);
static void userfs_content_install(struct userfs_node *node, struct userfs_content *content);
static int userfs_content_attach(struct file *file, struct userfs_content *content, int flags);
static void userfs_content_release(struct userfs_content *content);
static void userfs_content_drop(struct userfs_content *content, int unused);
static void userfs_content_discard(struct userfs_content *content);
static void userfs_content_refuse(struct userfs_content *content);
static void userfs_content_late_open(struct userfs_connection *conn, struct userfs_pending *pending, int error, struct file *reply_file);
static void userfs_content_post_release(struct userfs_content *content, uint32_t flags, const struct stat *status);
static void userfs_content_release_finish(struct userfs_connection *conn, struct userfs_notice *notice);
static void userfs_content_mem_put(struct userfs_content *content);
static int userfs_backing_check_file(struct file *file, int writable);
static int userfs_backing_add(struct userfs_content *content);
static void userfs_backing_remove(struct userfs_content *content);
static int userfs_listing_take(struct inode *directory, struct userfs_listing **result);
static void userfs_listing_free(struct userfs_listing *listing);
static int userfs_fetch_step(struct userfs_content *content, uint64_t offset, uint64_t end, int *complete);
static int userfs_fetch_send(struct userfs_content *content, uint64_t start, uint64_t length);
static int userfs_fetch_wait(struct userfs_content *content, struct userfs_fetch *fetch, uint64_t start, uint64_t seen);
static int userfs_fetch_ready(void *context, int *error);
static struct userfs_fetch *userfs_fetch_find(const struct userfs_content *content, uint64_t start, uint64_t length);
static void userfs_fetch_answer(struct userfs_content *content, struct userfs_fetch *fetch, int error);
static void userfs_fetch_unlink(struct userfs_content *content, const struct userfs_fetch *fetch);
static void userfs_content_fetch_done(struct userfs_connection *conn, struct userfs_pending *pending, int error, struct file *reply_file);
static int userfs_chunks_add(struct userfs_content *content, uint64_t offset, uint64_t end);
static int userfs_fill_write(struct userfs_connection *conn, uint64_t generation, struct userfs_content *content, const struct userfs_fill *fill, uint64_t end);
static int userfs_fill_continue(struct userfs_connection *conn, uint64_t generation);
static void userfs_fill_mark(struct userfs_content *content, uint64_t start, uint64_t end);

/* What the keeper of an inner file does: it guards the bytes not there yet, and the plain file is the VM's. */
static const struct file_keeper_ops userfs_keeper_ops = {
	.ready = userfs_keeper_ready,
	.plain = userfs_keeper_plain,
	.put = userfs_keeper_put,
};

/* The file operations of a regular file; reading, writing and mapping go to the inner file. */
const struct file_ops userfs_reg_file_ops = {
	.open = userfs_content_open,
	.prepare = userfs_reg_prepare,
	.truncate = userfs_reg_truncate,
	.fsync = userfs_file_fsync,
};

/* The file operations of a directory; open is NULL so that the owner's O_DIRECTORY open needs no daemon. */
const struct file_ops userfs_dir_file_ops = {
	.open = NULL,
	.close = userfs_dir_close,
	.prepare = userfs_dir_prepare,
	.readdir = userfs_dir_readdir,
	.fsync = userfs_file_fsync,
};

/*
 * Every content's backing inode is on this list while the content uses it,
 * whatever mount it belongs to, so that two contents never share one local
 * file.  The lock is a leaf and is never held with another spinlock.
 */
static struct spinlock userfs_backings_lock;

/* The head of that list, linked through backing_next; NULL while no content uses a local file. */
static struct userfs_content *userfs_backings;

/*
 * Initializes the list of the local files in use.
 */
void
userfs_file_init(
	void)
{
	/* Empties the list. */
	spin_init(&userfs_backings_lock, LOCK_RANK_USERFS_STATE, "userfs backings");
	userfs_backings = NULL;
}

/*
 * Opens a regular file of a userfs mount.
 *
 * The first open of a node asks the daemon for its local file; later opens
 * share it.  Each gets its own inner file of the local file, kept by the
 * content.  An open for writing sends nothing yet; one with O_TRUNC that
 * may write asks for an empty local file, or cuts the one in use.
 */
int
userfs_content_open(
	struct file *file)
{
	struct userfs_content *content;
	struct userfs_node *node;
	struct inode *inode;
	uint64_t size;
	unsigned long irq;
	int flags;
	int writable;
	int truncate;
	int truncated;
	int error;

	/* Refuses a file without a node. */
	if (file == NULL || file->f_inode == NULL || file->f_inode->i_data == NULL)
		return EINVAL;
	if (file->f_inode->i_mount == NULL || file->f_inode->i_mount->m_data == NULL)
		return EINVAL;

	inode = file->f_inode;
	node = (struct userfs_node *)inode->i_data;

	/*
	 * Refuses an open that could change the bytes of a read-only mount;
	 * the generic code leaves O_TRUNC, and so this check, to this open.
	 */
	flags = file_status_flags_get(file);
	writable = file_access_writable(flags);
	if ((inode->i_mount->m_flags & MOUNT_READ_ONLY) != 0 &&
	    (writable != 0 || (flags & O_TRUNC) != 0))
		return EROFS;

	/* Only an open that may write truncates, as for any file. */
	truncate = 0;
	if ((flags & O_TRUNC) != 0 && writable != 0)
		truncate = 1;

	/* Refuses a size that off_t cannot hold. */
	irq = spin_lock_irqsave(&node->lock);

	size = node->attr.size;

	spin_unlock_irqrestore(&node->lock, irq);

	if (size > USERFS_NODE_SIZE_MAX)
		return EOVERFLOW;

	content = NULL;
	truncated = 0;
	error = userfs_content_acquire(inode, truncate, &content, &truncated);
	if (error != 0)
		return error;

	/* A content that was already there is cut by this side. */
	if (truncate != 0 && truncated == 0) {
		error = userfs_content_modify(content);
		if (error == 0)
			error = inode_truncate(content->plain->f_inode, 0);
		if (error != 0) {
			userfs_content_release(content);
			return error;
		}
	}

	/*
	 * Gives this open its own file of the local file.  When that fails for a
	 * content this open made empty by O_TRUNC, the daemon is told it was not
	 * used, so that it keeps the old bytes.
	 */
	error = userfs_content_attach(file, content, flags);
	if (error != 0) {
		userfs_content_drop(content, truncated);
		return error;
	}

	/* Succeeded: the file shows the content. */
	return 0;
}

/*
 * Makes every byte of a content be in its local file and tells the daemon
 * that the node changes, once for the content.  Every change of the bytes
 * comes after this.
 *
 * Once this has succeeded it succeeds at once, whatever becomes of the
 * daemon.  A failed MODIFY leaves the content as it was, and the next caller
 * asks again.  The caller holds an open of the content and no lock.
 */
int
userfs_content_modify(
	struct userfs_content *content)
{
	struct userfs_modify_waiting awaited;
	struct userfs_waiting waiting;
	enum userfs_modify modify;
	uint64_t size;
	unsigned long irq;
	int mine;
	int error;

	/* Looks again after every wait: a MODIFY that failed leaves nothing done. */
	for (;;) {
		irq = spin_lock_irqsave(&content->lock);

		modify = content->modify;
		size = content->present.size;

		spin_unlock_irqrestore(&content->lock, irq);

		if (modify == USERFS_MODIFY_DONE)
			return 0;

		/* One thread asks; the others wait for it. */
		if (modify == USERFS_MODIFY_ASKING) {
			error = userfs_may_wait(content->connection);
			if (error != 0)
				return error;

			awaited.content = content;
			waiting.condition_lock = &content->lock;
			waiting.waitq = &content->wait;
			waiting.done = userfs_modify_ready;
			waiting.context = &awaited;
			waiting.timeout_ms = 0ULL;
			error = userfs_wait(&waiting);
			if (error != 0)
				return error;
			continue;
		}

		/* Every byte comes first, so that the local file is whole from now on. */
		error = userfs_content_fetch(content, 0U, size);
		if (error != 0)
			return error;

		mine = 0;
		irq = spin_lock_irqsave(&content->lock);

		if (content->modify == USERFS_MODIFY_NONE) {
			content->modify = USERFS_MODIFY_ASKING;
			mine = 1;
		}

		spin_unlock_irqrestore(&content->lock, irq);

		if (mine != 0)
			break;
	}

	error = userfs_modify_ask(content);

	/* Reports 0 once the node is marked as changing. */
	return error;
}

/*
 * Truncates a node by its path: the content in use is cut, and one is made
 * for the time of the call when there is none.
 */
int
userfs_content_truncate(
	struct inode *inode,
	const struct inode_truncate_request *request,
	struct inode_truncate_result *result)
{
	struct userfs_content *content;
	struct userfs_node *node;
	uint64_t size;
	unsigned long irq;
	int truncated;
	int error;

	/* Refuses the root and a malformed request. */
	if (inode == NULL || request == NULL || result == NULL || request->size < 0)
		return EINVAL;
	node = (struct userfs_node *)inode->i_data;
	if (node == NULL)
		return EISDIR;

	truncated = 0;
	content = userfs_content_join(node);
	if (content == NULL) {
		/* A growth the limit refuses asks the daemon for nothing. */
		irq = spin_lock_irqsave(&node->lock);

		size = node->attr.size;

		spin_unlock_irqrestore(&node->lock, irq);

		if (size <= USERFS_NODE_SIZE_MAX &&
		    (uint64_t)request->size > size &&
		    (uint64_t)request->size > request->growth_limit) {
			result->limit_exceeded = 1;
			result->actual_size = (off_t)size;
			return EFBIG;
		}

		/* A truncation to nothing needs none of the old bytes. */
		error = userfs_content_acquire(inode, request->size == 0, &content, &truncated);
		if (error != 0)
			return error;
	}

	error = 0;
	if (truncated != 0)
		result->actual_size = 0;
	else
		error = userfs_content_resize(content, request, result);

	userfs_content_release(content);

	/* Reports how the truncation went. */
	return error;
}

/*
 * Puts the modification time a SETATTR set into a node and into the local
 * file of its modified content, so that neither MODIFY nor the RELEASE brings
 * an older one back.  The caller holds no lock.
 */
int
userfs_content_set_mtime(
	struct inode *inode,
	int64_t seconds,
	uint32_t nanoseconds)
{
	struct userfs_content *content;
	struct userfs_node *node;
	struct stat times;
	unsigned long irq;
	int modified;
	int error;

	node = (struct userfs_node *)inode->i_data;
	if (node == NULL)
		return 0;

	irq = spin_lock_irqsave(&node->lock);

	node->attr.mtime = seconds;
	node->attr.mtime_nsec = nanoseconds;

	spin_unlock_irqrestore(&node->lock, irq);

	/* The reference keeps the local file open while it is changed. */
	content = userfs_content_join(node);
	if (content == NULL)
		return 0;

	/* fill_lock orders this against the MODIFY that sets the local file's time. */
	error = 0;
	mutex_lock(&content->fill_lock);

	modified = userfs_content_modified(content);
	if (modified != 0) {
		kern_memset(&times, 0, sizeof(times));
		times.st_mtime = seconds;
		times.st_mtim.tv_nsec = (long)nanoseconds;
		error = inode_setattr(content->plain->f_inode, &times, INODE_ATTR_MTIME);
	}

	mutex_unlock(&content->fill_lock);

	userfs_content_release(content);

	/* Reports 0 once the time is where stat(2) looks. */
	return error;
}

/*
 * Copies the attributes of a node whose content is in use: the size and the
 * blocks are those of the local file, and so are the times once it was
 * modified; the rest are those of the node.
 *
 * The caller holds the node's content_lock, which keeps the content.
 */
int
userfs_content_attr(
	struct userfs_content *content,
	struct userfs_attr *attr)
{
	struct userfs_node *node;
	struct stat status;
	unsigned long irq;
	int error;

	node = (struct userfs_node *)content->node.p_inode->i_data;

	/* Takes what the daemon last gave. */
	irq = spin_lock_irqsave(&node->lock);

	*attr = node->attr;

	spin_unlock_irqrestore(&node->lock, irq);

	/* Takes the size and the blocks from the local file. */
	error = inode_getattr(content->plain->f_inode, &status);
	if (error != 0)
		return error;

	attr->size = (uint64_t)status.st_size;
	attr->blocks = (uint64_t)status.st_blocks;
	if (userfs_content_modified(content) != 0) {
		attr->mtime = status.st_mtime;
		attr->mtime_nsec = (uint32_t)status.st_mtim.tv_nsec;
		attr->ctime = status.st_ctime;
		attr->ctime_nsec = (uint32_t)status.st_ctim.tv_nsec;
	}

	/* Succeeded: the attributes are the local file's. */
	return 0;
}

/*
 * Tells the generic code how much of a range may be moved now: up to the
 * first unit whose bytes are not in the local file.
 */
static size_t
userfs_keeper_ready(
	struct file_keeper *keeper,
	off_t offset,
	size_t length)
{
	struct userfs_content *content;
	unsigned long irq;
	size_t ready;

	content = (struct userfs_content *)keeper;

	irq = spin_lock_irqsave(&content->lock);

	ready = userfs_present_ready(&content->present, (uint64_t)offset, length);

	spin_unlock_irqrestore(&content->lock, irq);

	/* Reports the length whose bytes are there. */
	return ready;
}

/* Gives the file of the local file that the VM may keep. */
static struct file *
userfs_keeper_plain(
	struct file_keeper *keeper)
{
	struct userfs_content *content;

	content = (struct userfs_content *)keeper;

	/* Reports the content's own open, which is not a new reference. */
	return content->plain;
}

/* Drops the hold of an inner file at its last close. */
static void
userfs_keeper_put(
	struct file_keeper *keeper)
{
	struct userfs_content *content;

	content = (struct userfs_content *)keeper;
	userfs_content_release(content);
}

/*
 * Makes a range ready: its bytes are in the local file before they are read
 * or mapped, and the content is modified before any byte changes.
 */
static int
userfs_reg_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	struct userfs_content *content;
	struct file *inner;
	uint64_t position;
	uint64_t size;
	uint64_t left;
	uint64_t end;
	unsigned long irq;
	int error;

	/* A write of nothing changes nothing. */
	if (how == FILE_PREPARE_WRITE && length == 0U)
		return 0;
	if (how != FILE_PREPARE_READ && how != FILE_PREPARE_MAP &&
	    how != FILE_PREPARE_WRITE && how != FILE_PREPARE_MAP_WRITE)
		return 0;

	/* A file without a content has nothing to fetch. */
	inner = file->f_inner;
	if (inner == NULL || inner->f_keeper == NULL)
		return 0;
	content = (struct userfs_content *)inner->f_keeper;

	if (how == FILE_PREPARE_WRITE || how == FILE_PREPARE_MAP_WRITE) {
		error = userfs_content_modify(content);

		/* Reports 0 once the bytes may change. */
		return error;
	}

	/*
	 * The shared position is read without its lock: a value that is stale
	 * by the time of the transfer is caught by the guard of ready().
	 */
	if (offset == -1)
		offset = inner->f_offset;
	position = 0U;
	if (offset > 0)
		position = (uint64_t)offset;

	irq = spin_lock_irqsave(&content->lock);

	size = content->present.size;

	spin_unlock_irqrestore(&content->lock, irq);

	/* Cuts the range at the end of the file without adding to the position, which could overflow. */
	if (position >= size)
		return 0;
	left = size - position;
	end = size;
	if ((uint64_t)length < left)
		end = position + (uint64_t)length;

	error = userfs_content_fetch(content, position, end);

	/* Reports 0 once every byte of the range is there. */
	return error;
}

/* ftruncate(2) through a descriptor: the content is modified and cut. */
static int
userfs_reg_truncate(
	struct file *file,
	const struct inode_truncate_request *request,
	struct inode_truncate_result *result)
{
	struct userfs_content *content;
	struct file *inner;
	int flags;
	int writable;
	int error;

	/* Refuses a descriptor that may not write, and one without a content. */
	if (file == NULL || request == NULL || result == NULL || request->size < 0)
		return EINVAL;
	flags = file_status_flags_get(file);
	writable = file_access_writable(flags);
	inner = file->f_inner;
	if (writable == 0 || inner == NULL || inner->f_keeper == NULL)
		return EINVAL;
	content = (struct userfs_content *)inner->f_keeper;

	error = userfs_content_resize(content, request, result);

	/* Reports how the truncation went. */
	return error;
}

/*
 * fsync(2): the generic code has made the local file durable; the daemon is
 * asked to make its record of the change durable too.
 */
static int
userfs_file_fsync(
	struct file *file)
{
	struct userfs_connection *conn;
	struct userfs_content *content;
	struct userfs_request request;
	struct userfs_result answer;
	struct inode *inode;
	struct file *inner;
	int error;

	/* Refuses a file without a mount. */
	if (file == NULL || file->f_inode == NULL || file->f_inode->i_mount == NULL ||
	    file->f_inode->i_mount->m_data == NULL)
		return EINVAL;
	inode = file->f_inode;

	/* A read-only mount has nothing of this side to keep. */
	if ((inode->i_mount->m_flags & MOUNT_READ_ONLY) != 0)
		return 0;

	conn = (struct userfs_connection *)inode->i_mount->m_data;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_SYNC;
	request.node = (uint64_t)inode->i_ino;
	inner = file->f_inner;
	if (inner != NULL && inner->f_keeper != NULL) {
		content = (struct userfs_content *)inner->f_keeper;
		request.content = content->id;
	}

	error = userfs_call(conn, &request, NULL, NULL, &answer);

	/* Reports 0 once the daemon has made it durable. */
	return error;
}

/*
 * Gives the content of a node with a reference, making it with OPEN when
 * there is none.  truncate asks a new one to be empty; *truncated is set when
 * this call made such a content, so that a found one is still to be cut.
 */
static int
userfs_content_acquire(
	struct inode *inode,
	int truncate,
	struct userfs_content **result,
	int *truncated)
{
	struct userfs_connection *conn;
	struct userfs_content *content;
	struct userfs_node *node;
	struct userfs_waiting waiting;
	int claimed;
	int error;

	node = (struct userfs_node *)inode->i_data;
	conn = (struct userfs_connection *)inode->i_mount->m_data;
	*truncated = 0;

	/* Joins the content of the node, or makes it, one open at a time. */
	for (;;) {
		content = userfs_content_join(node);
		if (content != NULL) {
			*result = content;
			return 0;
		}

		claimed = userfs_opening_claim(node);
		if (claimed != 0) {
			error = userfs_content_start(inode, truncate, result, truncated);

			/* Reports the content made, or why there is none. */
			return error;
		}

		/* Waits for the open on its way, unless this thread may not wait. */
		error = userfs_may_wait(conn);
		if (error != 0)
			return error;

		waiting.condition_lock = &node->lock;
		waiting.waitq = &node->opened;
		waiting.done = userfs_opening_ready;
		waiting.context = node;
		waiting.timeout_ms = USERFS_OPEN_WAIT_MS;
		error = userfs_wait(&waiting);
		if (error != 0)
			return error;
	}
}

/*
 * Cuts or grows the local file of a content, after the file-size limit has
 * allowed it and the content is modified.
 */
static int
userfs_content_resize(
	struct userfs_content *content,
	const struct inode_truncate_request *request,
	struct inode_truncate_result *result)
{
	struct stat status;
	int error;

	/* The local file's size is the file's. */
	error = inode_getattr(content->plain->f_inode, &status);
	if (error != 0)
		return error;
	result->limit_exceeded = 0;
	result->actual_size = status.st_size;

	/* A growth the limit refuses fetches nothing and sends no MODIFY. */
	if (request->size > status.st_size && (uint64_t)request->size > request->growth_limit) {
		result->limit_exceeded = 1;
		return EFBIG;
	}

	error = userfs_content_modify(content);
	if (error != 0)
		return error;

	error = inode_truncate_transaction(content->plain->f_inode, request, result);

	/* Reports how the local file's truncation went. */
	return error;
}

/* Tells whether a content was modified. */
static int
userfs_content_modified(
	struct userfs_content *content)
{
	unsigned long irq;
	int modified;

	irq = spin_lock_irqsave(&content->lock);

	modified = 0;
	if (content->modify == USERFS_MODIFY_DONE)
		modified = 1;

	spin_unlock_irqrestore(&content->lock, irq);

	/* Reports nonzero once MODIFY was answered well. */
	return modified;
}

/*
 * Sends the one MODIFY of a content in the ASKING state.  A good answer makes
 * the local file's time the node's and the content DONE; anything else gives
 * the state back.
 */
static int
userfs_modify_ask(
	struct userfs_content *content)
{
	struct userfs_connection *conn;
	struct userfs_node *node;
	struct userfs_request request;
	struct userfs_result answer;
	struct inode *inode;
	struct stat times;
	unsigned long irq;
	int error;

	conn = content->connection;
	inode = content->node.p_inode;
	node = (struct userfs_node *)inode->i_data;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_MODIFY;
	request.node = (uint64_t)inode->i_ino;
	request.content = content->id;
	error = userfs_call(conn, &request, NULL, NULL, &answer);
	(void)userfs_change_made(conn);

	/*
	 * fill_lock keeps a SETATTR's time and this one from overtaking each
	 * other: the local file takes the node's time, and from DONE on its own
	 * time is the file's.
	 */
	mutex_lock(&content->fill_lock);

	if (error == 0) {
		kern_memset(&times, 0, sizeof(times));

		irq = spin_lock_irqsave(&node->lock);

		times.st_mtime = node->attr.mtime;
		times.st_mtim.tv_nsec = (long)node->attr.mtime_nsec;

		spin_unlock_irqrestore(&node->lock, irq);

		error = inode_setattr(content->plain->f_inode, &times, INODE_ATTR_MTIME);
	}

	irq = spin_lock_irqsave(&content->lock);

	if (error == 0) {
		content->modify = USERFS_MODIFY_DONE;
		userfs_present_all(&content->present);
	} else {
		content->modify = USERFS_MODIFY_NONE;
	}
	waitq_wake_all(&content->wait);

	spin_unlock_irqrestore(&content->lock, irq);

	mutex_unlock(&content->fill_lock);

	/* Reports 0 once the content may change. */
	return error;
}

/* Tells a thread waiting for another's MODIFY that it has ended; content->lock is held. */
static int
userfs_modify_ready(
	void *context,
	int *error)
{
	struct userfs_modify_waiting *awaited;

	awaited = (struct userfs_modify_waiting *)context;

	/* Stops waiting once nobody is asking; the caller looks at the outcome. */
	if (awaited->content->modify != USERFS_MODIFY_ASKING) {
		*error = 0;
		return 1;
	}

	/* Keeps waiting. */
	return 0;
}

/* Frees a directory's list at the last close. */
static int
userfs_dir_close(
	struct file *file)
{
	struct userfs_listing *listing;

	listing = (struct userfs_listing *)file->f_data;
	file->f_data = NULL;
	userfs_listing_free(listing);

	/* Succeeded: the list is gone. */
	return 0;
}

/*
 * Takes a new list of a directory when the position is 0 or none is held,
 * before getdents pins any page.
 */
static int
userfs_dir_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	struct userfs_listing *listing;
	struct userfs_listing *old;
	off_t position;
	int held;
	int error;

	(void)offset;
	(void)length;

	/* Only a listing has to be ready. */
	if (how != FILE_PREPARE_READDIR)
		return 0;

	/* Samples the position the list is read from. */
	mutex_lock(&file->f_lock);

	position = file->f_offset;
	held = 0;
	if (file->f_data != NULL)
		held = 1;

	mutex_unlock(&file->f_lock);

	/* A list in the middle of being read is read to its end. */
	if (position != 0 && held != 0)
		return 0;

	/* Asks the daemon, holding no lock. */
	listing = NULL;
	error = userfs_listing_take(file->f_inode, &listing);
	if (error != 0)
		return error;

	/* Publishes the new list and closes the old one outside the lock. */
	mutex_lock(&file->f_lock);

	old = (struct userfs_listing *)file->f_data;
	file->f_data = listing;

	mutex_unlock(&file->f_lock);

	userfs_listing_free(old);

	/* Succeeded: a list is held. */
	return 0;
}

/* Reads the next name of a directory's list; the caller holds f_lock. */
static int
userfs_dir_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	struct userfs_listing *listing;
	const struct userfs_entry *record;
	const struct userfs_entry *header;
	const char *name;
	uint64_t buffer[USERFS_RECORD_WORDS];
	uint64_t offset;
	uint64_t left;
	off_t position;
	ssize_t got;
	int error;

	/* Without a list, the caller prepares one and tries again. */
	listing = (struct userfs_listing *)file->f_data;
	if (listing == NULL)
		return EAGAIN;

	position = file->f_offset;
	*eof = 0;
	if (position < 0)
		return EINVAL;

	/* "." and ".." are the directory itself here; the daemon is not asked. */
	if (position == 0 || position == 1) {
		kern_memset(entry, 0, sizeof(*entry));
		entry->d_ino = file->f_inode->i_ino;
		entry->d_type = INODE_DIR;
		entry->d_name[0] = '.';
		if (position == 0) {
			file->f_offset = 1;
		} else {
			entry->d_name[1] = '.';
			file->f_offset = USERFS_LIST_FIRST;
		}

		return 0;
	}

	/* Refuses the positions that stand for no record. */
	if (position < USERFS_LIST_FIRST)
		return EINVAL;

	offset = (uint64_t)position - USERFS_LIST_FIRST;
	if (offset > listing->size)
		return EINVAL;

	if (offset == listing->size) {
		*eof = 1;
		return 0;
	}

	if ((offset & 7U) != 0U)
		return EINVAL;

	/* Reads the record from the list, which may end in the middle of it. */
	left = listing->size - offset;
	if (left > sizeof(buffer))
		left = sizeof(buffer);

	got = file_pread(listing->file, buffer, (size_t)left, (off_t)offset);
	if (got < 0)
		return (int)-got;

	/* Checks it, and tells a seek into a record from a broken list. */
	record = NULL;
	name = NULL;
	error = userfs_check_entry(buffer, (size_t)got, offset, &record, &name);
	if (error != 0) {
		header = (const struct userfs_entry *)buffer;
		if (position != listing->next &&
		    ((size_t)got < sizeof(*header) || header->position != offset))
			return EINVAL;

		return error;
	}

	/* Hands the name over and steps past the record. */
	kern_memset(entry, 0, sizeof(*entry));
	entry->d_ino = (ino_t)record->node;
	entry->d_type = INODE_REG;
	if (record->type == S_IFDIR)
		entry->d_type = INODE_DIR;
	kern_memcpy(entry->d_name, name, record->name_length);

	file->f_offset = position + (off_t)record->size;
	listing->next = file->f_offset;

	/* Succeeded: one name was read. */
	return 0;
}

/* Joins the content of a node, holding one more reference, or gives NULL. */
static struct userfs_content *
userfs_content_join(
	struct userfs_node *node)
{
	struct userfs_content *content;
	unsigned long irq;

	/* refs only goes down under content_lock, so a content found here is alive. */
	mutex_lock(&node->content_lock);

	content = node->content;
	if (content != NULL) {
		irq = spin_lock_irqsave(&content->connection->lock);
		content->refs++;
		content->joined = 1;
		spin_unlock_irqrestore(&content->connection->lock, irq);
	}

	mutex_unlock(&node->content_lock);

	/* Reports the content, or that there is none. */
	return content;
}

/* Takes the right to send the next OPEN of a node, unless one is on its way. */
static int
userfs_opening_claim(
	struct userfs_node *node)
{
	unsigned long irq;
	int claimed;

	/* Marks the node as being opened. */
	claimed = 0;
	irq = spin_lock_irqsave(&node->lock);

	if (node->opening == 0U) {
		node->opening = 1U;
		claimed = 1;
	}

	spin_unlock_irqrestore(&node->lock, irq);

	/* Reports nonzero when this caller owns the opening. */
	return claimed;
}

/* Gives the opening of a node up and wakes those who wait for it. */
static void
userfs_opening_done(
	struct userfs_node *node)
{
	unsigned long irq;

	/* Lets the next open send its OPEN. */
	irq = spin_lock_irqsave(&node->lock);

	node->opening = 0U;
	waitq_wake_all(&node->opened);

	spin_unlock_irqrestore(&node->lock, irq);
}

/* Tells a waiting open that the one before it is answered; node->lock is held. */
static int
userfs_opening_ready(
	void *context,
	int *error)
{
	struct userfs_node *node;

	node = (struct userfs_node *)context;

	/* Stops waiting once no OPEN is on its way. */
	if (node->opening == 0U) {
		*error = 0;
		return 1;
	}

	/* Keeps waiting. */
	return 0;
}

/*
 * Makes the content of a node, holding the opening, which it gives up on
 * every way out, or hands to the request when the caller has to leave.  With
 * truncate the OPEN asks for an empty local file, and the content starts
 * modified.
 */
static int
userfs_content_start(
	struct inode *inode,
	int truncate,
	struct userfs_content **result,
	int *truncated)
{
	struct userfs_connection *conn;
	struct userfs_content *content;
	struct userfs_node *node;
	struct userfs_late late;
	struct userfs_request request;
	struct userfs_result answer;
	uint64_t made;
	uint64_t sequence;
	int kept;
	int error;

	node = (struct userfs_node *)inode->i_data;
	conn = (struct userfs_connection *)inode->i_mount->m_data;

	/* Another open may have made the content between the look and the claim. */
	content = userfs_content_join(node);
	if (content != NULL) {
		userfs_opening_done(node);
		*result = content;
		return 0;
	}

	/* Makes the content before asking, so that nothing is left to allocate. */
	content = NULL;
	error = userfs_content_new(conn, inode, &content);
	if (error != 0) {
		userfs_opening_done(node);
		return error;
	}

	/* The request holds its own reference, for the answer that comes after the caller left. */
	refcount_get(&content->mem_refs);
	kern_memset(&late, 0, sizeof(late));
	late.open = userfs_content_late_open;
	late.release = &content->release;
	late.context = content;
	late.has_content = 1U;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_OPEN;
	request.node = (uint64_t)inode->i_ino;
	request.content = content->id;
	if (truncate != 0)
		request.flags = USERFS_OPEN_TRUNCATE;
	kept = 0;
	error = userfs_call_late(conn, &request, &late, &answer, &kept);

	/* A truncating OPEN changes the node, however it ended. */
	sequence = answer.sequence;
	if (truncate != 0) {
		made = userfs_change_made(conn);
		if (made == answer.sequence + 1U)
			sequence = made;
	}

	if (kept != 0)
		return error;

	/* No good answer: the daemon never used the content, and gets no RELEASE. */
	if (error != 0) {
		if (answer.file != NULL)
			(void)file_close(answer.file);
		userfs_content_discard(content);
		return error;
	}

	/* A good answer is followed by exactly one RELEASE, used or not. */
	error = userfs_content_accept(content, &answer, truncate);
	if (answer.file != NULL)
		(void)file_close(answer.file);
	if (error != 0) {
		userfs_content_refuse(content);
		return error;
	}

	/* Publishes the content with the reference of this open. */
	userfs_node_take(inode, &answer.attr, sequence);
	userfs_content_install(node, content);
	userfs_opening_done(node);
	userfs_content_mem_put(content);
	*result = content;
	if (truncate != 0)
		*truncated = 1;

	/* Succeeded: the node has its content. */
	return 0;
}

/* Allocates a content, counts it against the mount and builds its RELEASE. */
static int
userfs_content_new(
	struct userfs_connection *conn,
	struct inode *inode,
	struct userfs_content **result)
{
	struct userfs_content *content;
	struct userfs_request *message;
	unsigned long irq;
	int full;
	int error;

	/* Takes the memory first. */
	content = kern_calloc(1U, sizeof(*content));
	if (content == NULL)
		return ENOMEM;
	spin_init(&content->lock, LOCK_RANK_USERFS_STATE, "userfs content");
	waitq_init(&content->wait, "userfs fetch");
	error = mutex_init(&content->fill_lock, LOCK_RANK_USERFS_FILL, "userfs fill");
	if (error != 0) {
		kern_free(content);
		return error;
	}

	/* Counts the content and numbers it, under the mount's limit. */
	full = 0;
	irq = spin_lock_irqsave(&conn->lock);

	if (conn->contents >= USERFS_CONTENT_MAX) {
		full = 1;
	} else {
		conn->contents++;
		content->id = conn->next_content;
		conn->next_content++;
	}

	spin_unlock_irqrestore(&conn->lock, irq);

	if (full != 0) {
		kern_free(content);
		return ENFILE;
	}

	/* Holds the mount and the inode until the content ends. */
	refcount_init(&content->mem_refs, 1U);
	userfs_connection_ref(conn);
	content->connection = conn;
	content->keeper.ops = &userfs_keeper_ops;
	content->modify = USERFS_MODIFY_NONE;
	path_set(&content->node, inode->i_mount, inode);

	/* Builds the RELEASE message now, so that sending it cannot fail. */
	message = &content->release.message;
	message->size = (uint32_t)sizeof(*message);
	message->kind = USERFS_RELEASE;
	message->node = (uint64_t)inode->i_ino;
	message->content = content->id;
	message->flags = USERFS_RELEASE_UNUSED;
	message->attr.node = (uint64_t)inode->i_ino;
	content->release.finish = userfs_content_release_finish;

	*result = content;

	/* Succeeded: the content is counted and the caller holds its memory. */
	return 0;
}

/*
 * Judges a good answer to OPEN and takes the kernel's own open of the local
 * file.  The caller closes the daemon's descriptor file.
 */
static int
userfs_content_accept(
	struct userfs_content *content,
	const struct userfs_result *answer,
	int truncate)
{
	struct inode *inode;
	struct file *plain;
	uint64_t size;
	unsigned present;
	int error;

	inode = content->node.p_inode;

	/* Refuses attributes of another node or of another type. */
	error = userfs_check_attr(&answer->attr, (uint64_t)inode->i_ino);
	if (error != 0)
		return error;
	if ((answer->attr.mode & S_IFMT) != S_IFREG)
		return EIO;

	/* Refuses a size that off_t cannot hold. */
	size = answer->attr.size;
	if (size > USERFS_NODE_SIZE_MAX)
		return EOVERFLOW;

	/* A truncating OPEN gets an empty local file. */
	if (truncate != 0 && size != 0U)
		return EIO;

	/* Refuses a descriptor that cannot hold the bytes. */
	error = userfs_backing_check_file(answer->file, 1);
	if (error != 0)
		return error;

	/* Notes which units are there; a file past 1 TiB must be complete. */
	present = answer->flags & USERFS_REPLY_PRESENT;
	error = userfs_present_init(&content->present, size, present != 0U);
	if (error != 0)
		return error;

	/* Opens the local file for the kernel itself, without a keeper. */
	plain = NULL;
	error = file_open_resolved_class(&answer->file->f_path, O_RDWR, &plain, 0);
	if (error != 0)
		return error;
	content->plain = plain;

	/* Refuses a local file of another size than the one the daemon said. */
	if (plain->f_inode->i_size < 0 || (uint64_t)plain->f_inode->i_size != size)
		return EIO;

	/* Refuses a local file another content uses. */
	error = userfs_backing_add(content);
	if (error != 0)
		return error;

	/* The TRUNCATE answer stands for the MODIFY; nobody sees the content yet. */
	if (truncate != 0)
		content->modify = USERFS_MODIFY_DONE;

	/* Succeeded: the content has its local file. */
	return 0;
}

/* Gives a node its content, with one reference for the open that made it. */
static void
userfs_content_install(
	struct userfs_node *node,
	struct userfs_content *content)
{
	struct userfs_connection *conn;
	unsigned long irq;

	conn = content->connection;
	mutex_lock(&node->content_lock);

	irq = spin_lock_irqsave(&conn->lock);

	content->refs = 1U;
	content->next = conn->live;
	conn->live = content;

	spin_unlock_irqrestore(&conn->lock, irq);

	node->content = content;

	mutex_unlock(&node->content_lock);
}

/* Makes the inner file of one open and hands the open's reference to its keeper. */
static int
userfs_content_attach(
	struct file *file,
	struct userfs_content *content,
	int flags)
{
	struct file *inner;
	int access;
	int inner_flags;
	int error;

	/* The inner file carries the access and the flags that move bytes. */
	access = flags & O_ACCMODE;
	if (access == O_EXEC)
		access = O_RDONLY;
	inner_flags = access | (flags & (O_APPEND | O_SYNC | O_DSYNC | O_NONBLOCK));

	inner = NULL;
	error = file_open_resolved_class(&content->plain->f_path, inner_flags, &inner, 0);
	if (error != 0)
		return error;

	/* The inner file's last close drops the reference this open holds. */
	inner->f_keeper = &content->keeper;
	file->f_inner = inner;

	/* Succeeded: the file shows the local file. */
	return 0;
}

/* Drops one reference of a content that was used; see userfs_content_drop(). */
static void
userfs_content_release(
	struct userfs_content *content)
{
	userfs_content_drop(content, 0);
}

/*
 * Drops one reference of a content, and ends it with the last one: the node
 * takes the local file's size and blocks, and its times when it was
 * modified, the local file is given up, and the RELEASE is queued before the
 * node may have a new content.
 *
 * A nonzero unused says that the caller's open made this content and never
 * used it.  Unless somebody joined it meanwhile, the node keeps what it had
 * and the RELEASE says UNUSED, with no times.
 */
static void
userfs_content_drop(
	struct userfs_content *content,
	int unused)
{
	struct userfs_connection *conn;
	struct userfs_content **link;
	struct userfs_node *node;
	struct inode *inode;
	struct stat status;
	const struct stat *figures;
	uint32_t *chunk;
	uint64_t sequence;
	uint32_t flags;
	unsigned long irq;
	int modified;
	int discarded;
	int last;
	int error;

	inode = content->node.p_inode;
	node = (struct userfs_node *)inode->i_data;
	conn = content->connection;

	/* Brings the count down under content_lock, so no open can join an ending content. */
	mutex_lock(&node->content_lock);

	sequence = 0U;
	last = 0;
	discarded = 0;
	irq = spin_lock_irqsave(&conn->lock);

	content->refs--;
	if (content->refs == 0U) {
		last = 1;
		if (unused != 0 && content->joined == 0)
			discarded = 1;
		for (link = &conn->live; *link != NULL; link = &(*link)->next) {
			if (*link == content) {
				*link = content->next;
				break;
			}
		}

		conn->change_sequence++;
		sequence = conn->change_sequence;
	}

	spin_unlock_irqrestore(&conn->lock, irq);

	if (last == 0) {
		mutex_unlock(&node->content_lock);
		return;
	}

	/* The RELEASE may be finished at once, so keep the memory until the end of this. */
	refcount_get(&content->mem_refs);

	/* Copies the local file's figures into the node before the content goes, unless it was never used. */
	modified = 0;
	figures = NULL;
	kern_memset(&status, 0, sizeof(status));
	if (discarded == 0) {
		modified = userfs_content_modified(content);
		error = inode_getattr(content->plain->f_inode, &status);
		if (error == 0) {
			userfs_node_take_local(inode, &status, modified, sequence);
			figures = &status;
		}
	}

	/* Frees the local file for another content before the daemon hears of the end. */
	userfs_backing_remove(content);
	flags = 0U;
	if (discarded != 0)
		flags = USERFS_RELEASE_UNUSED;
	else if (modified != 0)
		flags = USERFS_RELEASE_MODIFIED;
	userfs_content_post_release(content, flags, figures);
	node->content = NULL;

	mutex_unlock(&node->content_lock);

	/* Nobody waits or fills any more; a late answer only looks at the list of fetches. */
	while ((chunk = userfs_present_take_chunk(&content->present)) != NULL)
		kern_free(chunk);

	/* Gives the local file and the node back; the mount may go with the path. */
	(void)file_close(content->plain);
	path_release(&content->node);
	userfs_content_mem_put(content);
}

/* Ends a content whose OPEN got no good answer: no RELEASE is owed. */
static void
userfs_content_discard(
	struct userfs_content *content)
{
	struct userfs_connection *conn;
	struct userfs_node *node;
	unsigned long irq;

	conn = content->connection;
	node = (struct userfs_node *)content->node.p_inode->i_data;

	/* Gives the mount's count back. */
	irq = spin_lock_irqsave(&conn->lock);

	conn->contents--;

	spin_unlock_irqrestore(&conn->lock, irq);

	userfs_opening_done(node);
	path_release(&content->node);

	/* Drops the content's reference and the request's. */
	userfs_content_mem_put(content);
	userfs_content_mem_put(content);
}

/* Ends a content whose good answer cannot be used: the daemon gets RELEASE with UNUSED. */
static void
userfs_content_refuse(
	struct userfs_content *content)
{
	struct userfs_node *node;

	node = (struct userfs_node *)content->node.p_inode->i_data;

	/* The RELEASE is queued before another OPEN of the node can be. */
	userfs_backing_remove(content);
	userfs_content_post_release(content, USERFS_RELEASE_UNUSED, NULL);
	userfs_opening_done(node);
	if (content->plain != NULL)
		(void)file_close(content->plain);
	path_release(&content->node);

	/* Drops the request's reference; the RELEASE's finish drops the content's. */
	userfs_content_mem_put(content);
}

/*
 * Finishes an OPEN that its caller gave up: called outside the connection's
 * lock after a reply, or after a teardown drained the request.
 *
 * A good reply has already queued the RELEASE, which the request's release
 * pointer shows by being gone.
 */
static void
userfs_content_late_open(
	struct userfs_connection *conn,
	struct userfs_pending *pending,
	int error,
	struct file *reply_file)
{
	struct userfs_content *content;
	struct userfs_node *node;
	int released;

	(void)conn;
	(void)error;

	content = (struct userfs_content *)pending->late_context;
	node = (struct userfs_node *)content->node.p_inode->i_data;
	released = 0;
	if (pending->late_release == NULL)
		released = 1;

	/* Lets the next open ask, and drops the daemon's file unread. */
	userfs_opening_done(node);
	if (reply_file != NULL)
		(void)file_close(reply_file);

	/* Without a RELEASE, the content's own reference ends here. */
	if (released == 0)
		userfs_content_mem_put(content);

	/* The path keeps the inode until now; the request's reference is last. */
	path_release(&content->node);
	userfs_content_mem_put(content);
}

/* Queues the RELEASE of a content, which carries the local file's size and times. */
static void
userfs_content_post_release(
	struct userfs_content *content,
	uint32_t flags,
	const struct stat *status)
{
	struct userfs_request *message;

	message = &content->release.message;
	message->flags = flags;
	if (status != NULL) {
		message->attr.size = (uint64_t)status->st_size;
		message->attr.mtime = status->st_mtime;
		message->attr.mtime_nsec = (uint32_t)status->st_mtim.tv_nsec;
		message->attr.ctime = status->st_ctime;
		message->attr.ctime_nsec = (uint32_t)status->st_ctim.tv_nsec;
	}

	userfs_post(content->connection, &content->release.event);
}

/* Gives the mount's count back once a RELEASE is taken or dropped. */
static void
userfs_content_release_finish(
	struct userfs_connection *conn,
	struct userfs_notice *notice)
{
	struct userfs_content *content;
	unsigned long irq;

	content = (struct userfs_content *)((char *)notice - offsetof(struct userfs_content, release));

	/* The daemon has been told, or will never be. */
	irq = spin_lock_irqsave(&conn->lock);

	conn->contents--;

	spin_unlock_irqrestore(&conn->lock, irq);

	userfs_content_mem_put(content);
}

/* Drops a reference of a content's memory, and frees it with the last. */
static void
userfs_content_mem_put(
	struct userfs_content *content)
{
	int last;

	/* Keeps the memory while somebody still looks at it. */
	last = refcount_put(&content->mem_refs);
	if (last == 0)
		return;

	userfs_connection_release(content->connection);
	kern_free(content);
}

/*
 * Refuses a descriptor of the daemon that cannot stand for a node's bytes, or
 * for a directory's list: writable asks for a backing, which must be open for
 * reading and writing.
 */
static int
userfs_backing_check_file(
	struct file *file,
	int writable)
{
	struct backing_mutation_guard guard;
	struct inode *inode;
	struct mount *mountp;
	int flags;
	int readable;
	int error;

	/* Only a regular file with an inode of its own. */
	if (file == NULL)
		return EIO;
	inode = file->f_inode;
	if (inode == NULL || inode->i_type != INODE_REG)
		return EIO;

	/* The access the kernel needs through it. */
	flags = file_status_flags_get(file);
	if (writable != 0) {
		if ((flags & O_ACCMODE) != O_RDWR)
			return EIO;
	} else {
		readable = file_access_readable(flags);
		if (readable == 0)
			return EIO;
	}

	/* Not a file whose pages belong to another inode, as through an overlay. */
	if (file->f_vm_inode != inode)
		return EIO;

	/* Not on a mount that waits for a daemon, nor on a read-only one. */
	mountp = file->f_path.p_mount;
	if (mountp == NULL || mountp->m_type == NULL)
		return EIO;
	if ((mountp->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return EIO;
	if ((mountp->m_flags & MOUNT_READ_ONLY) != 0)
		return EIO;

	/* Not a swap or loop file, and not one reserved for raw access. */
	if ((inode->i_flags & (INODE_SWAPFILE | INODE_LOOPFILE)) != 0U)
		return EIO;
	if (file->f_format_claim != NULL || file->f_backing_claim != NULL)
		return EIO;

	error = backing_mutation_begin_inode(inode, &guard);
	if (error != 0)
		return EIO;
	backing_mutation_end(&guard);

	/* Succeeded: the file may stand for the node's bytes. */
	return 0;
}

/* Puts a content's local file on the list, unless another content uses it. */
static int
userfs_backing_add(
	struct userfs_content *content)
{
	struct userfs_content *other;
	struct inode *backing;
	unsigned long irq;
	int used;

	backing = content->plain->f_inode;

	/* Looks for the file and adds it in one step. */
	used = 0;
	irq = spin_lock_irqsave(&userfs_backings_lock);

	for (other = userfs_backings; other != NULL; other = other->backing_next) {
		if (other->backing == backing) {
			used = 1;
			break;
		}
	}

	if (used == 0) {
		content->backing = backing;
		content->backing_next = userfs_backings;
		userfs_backings = content;
	}

	spin_unlock_irqrestore(&userfs_backings_lock, irq);

	if (used != 0)
		return EIO;

	/* Succeeded: the file is this content's. */
	return 0;
}

/* Takes a content's local file off the list, when it is on it. */
static void
userfs_backing_remove(
	struct userfs_content *content)
{
	struct userfs_content **link;
	unsigned long irq;

	/* A content whose answer was refused may never have got there. */
	if (content->backing == NULL)
		return;

	irq = spin_lock_irqsave(&userfs_backings_lock);

	for (link = &userfs_backings; *link != NULL; link = &(*link)->backing_next) {
		if (*link == content) {
			*link = content->backing_next;
			break;
		}
	}

	spin_unlock_irqrestore(&userfs_backings_lock, irq);

	content->backing = NULL;
	content->backing_next = NULL;
}

/* Asks the daemon for a directory's list and opens the file it gives. */
static int
userfs_listing_take(
	struct inode *directory,
	struct userfs_listing **result)
{
	struct userfs_connection *conn;
	struct userfs_listing *listing;
	struct userfs_request request;
	struct userfs_result answer;
	off_t size;
	int error;

	conn = (struct userfs_connection *)directory->i_mount->m_data;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_OPENDIR;
	request.node = (uint64_t)directory->i_ino;
	error = userfs_call(conn, &request, NULL, NULL, &answer);
	if (error != 0)
		return error;

	/* Takes the record of the list. */
	listing = kern_calloc(1U, sizeof(*listing));
	if (listing == NULL) {
		if (answer.file != NULL)
			(void)file_close(answer.file);
		return ENOMEM;
	}

	/* Judges the file and its size. */
	size = 0;
	error = userfs_backing_check_file(answer.file, 0);
	if (error == 0) {
		size = answer.file->f_inode->i_size;
		if (size < 0 || (uint64_t)size > (uint64_t)USERFS_LIST_MAX)
			error = EIO;
	}

	/* Reads it through an open of the kernel's own, so the daemon's position does not matter. */
	if (error == 0)
		error = file_open_resolved_class(&answer.file->f_path, O_RDONLY, &listing->file, 0);

	if (answer.file != NULL)
		(void)file_close(answer.file);

	if (error != 0) {
		kern_free(listing);
		return error;
	}

	listing->size = (uint64_t)size;
	listing->next = USERFS_LIST_FIRST;
	*result = listing;

	/* Succeeded: the list is open. */
	return 0;
}

/* Closes and frees a directory's list, which may be NULL. */
static void
userfs_listing_free(
	struct userfs_listing *listing)
{
	/* Nothing was taken. */
	if (listing == NULL)
		return;

	(void)file_close(listing->file);
	kern_free(listing);
}

/*
 * Makes every byte of [offset, end) be in the local file, asking the daemon
 * for what is missing and waiting for it.
 *
 * The caller holds an open of the content, and no lock.
 */
int
userfs_content_fetch(
	struct userfs_content *content,
	uint64_t offset,
	uint64_t end)
{
	int complete;
	int error;

	/* Takes one step at a time until nothing of the range is missing. */
	complete = 0;
	while (complete == 0) {
		error = userfs_fetch_step(content, offset, end, &complete);

		/* A FETCH that could not be queued is asked again. */
		if (error != 0 && error != EAGAIN)
			return error;
	}

	/* Succeeded: the range is there. */
	return 0;
}

/*
 * Waits for the first missing run of the range: it joins a FETCH that asks
 * for part of it, or sends one.  Sets complete when nothing is missing.
 */
static int
userfs_fetch_step(
	struct userfs_content *content,
	uint64_t offset,
	uint64_t end,
	int *complete)
{
	struct userfs_fetch *fetch;
	uint64_t start;
	uint64_t length;
	uint64_t seen;
	unsigned long irq;
	int absent;
	int error;

	/* Looks at what is missing. */
	irq = spin_lock_irqsave(&content->lock);

	absent = userfs_present_next_absent(&content->present, offset, end, USERFS_FETCH_MAX, &start, &length);

	spin_unlock_irqrestore(&content->lock, irq);

	if (absent == 0) {
		*complete = 1;
		return 0;
	}

	/* Refuses the daemon and a thread that must not wait. */
	error = userfs_may_wait(content->connection);
	if (error != 0)
		return error;

	/* Allocates the parts of the table the answer will mark. */
	error = userfs_chunks_add(content, start, start + length);
	if (error != 0)
		return error;

	/* Waits for a FETCH already sent for part of the run. */
	irq = spin_lock_irqsave(&content->lock);

	fetch = userfs_fetch_find(content, start, length);
	seen = content->progress;
	if (fetch != NULL)
		fetch->waiters++;

	spin_unlock_irqrestore(&content->lock, irq);

	if (fetch != NULL) {
		error = userfs_fetch_wait(content, fetch, start, seen);
		return error;
	}

	error = userfs_fetch_send(content, start, length);

	/* Reports 0 to look again. */
	return error;
}

/* Sends one FETCH for a run of missing units and waits for it. */
static int
userfs_fetch_send(
	struct userfs_content *content,
	uint64_t start,
	uint64_t length)
{
	struct userfs_connection *conn;
	struct userfs_fetch *fetch;
	struct userfs_late late;
	struct userfs_request request;
	uint64_t seen;
	unsigned long irq;
	int wanted;
	int error;

	conn = content->connection;

	/* Waits for a free place first, with nothing on the content's list. */
	error = userfs_wait_room(conn);
	if (error != 0)
		return error;

	/* The FETCH keeps the content's memory until it is answered. */
	fetch = kern_calloc(1U, sizeof(*fetch));
	if (fetch == NULL)
		return ENOMEM;
	fetch->content = content;
	fetch->offset = start;
	fetch->length = length;
	fetch->waiters = 1U;
	refcount_get(&content->mem_refs);

	/* Another thread may have asked, or a FILL come, in the meantime. */
	irq = spin_lock_irqsave(&content->lock);

	wanted = 0;
	if (userfs_present_unit(&content->present, start) == 0 &&
	    userfs_fetch_find(content, start, length) == NULL)
		wanted = 1;
	seen = content->progress;
	if (wanted != 0) {
		fetch->next = content->fetches;
		content->fetches = fetch;
	}

	spin_unlock_irqrestore(&content->lock, irq);

	if (wanted == 0) {
		kern_free(fetch);
		userfs_content_mem_put(content);
		return 0;
	}

	/* Queues the request; the answer comes to userfs_content_fetch_done(). */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_FETCH;
	request.node = (uint64_t)content->node.p_inode->i_ino;
	request.content = content->id;
	request.offset = start;
	request.length = length;
	kern_memset(&late, 0, sizeof(late));
	late.open = userfs_content_fetch_done;
	late.context = fetch;
	error = userfs_send_detached(conn, &request, &late);

	/* One that was not queued is answered here, for this thread and any that joined it. */
	if (error != 0)
		userfs_fetch_answer(content, fetch, error);

	error = userfs_fetch_wait(content, fetch, start, seen);

	/* Reports 0 to look again. */
	return error;
}

/*
 * Waits until the unit at start is there or the FETCH is answered, then gives
 * it up.  seen is the content's progress when the caller joined.  Gives 0 to
 * look again, or why the bytes cannot be had: ETIMEDOUT when no FILL came for
 * 60 seconds, EIO when the answer was good but nothing came.
 */
static int
userfs_fetch_wait(
	struct userfs_content *content,
	struct userfs_fetch *fetch,
	uint64_t start,
	uint64_t seen)
{
	struct userfs_fetch_waiting state;
	struct userfs_waiting waiting;
	unsigned long irq;
	int arrived;
	int unused;
	int error;

	state.content = content;
	state.fetch = fetch;
	state.start = start;
	state.progress = seen;
	waiting.condition_lock = &content->lock;
	waiting.waitq = &content->wait;
	waiting.done = userfs_fetch_ready;
	waiting.context = &state;
	waiting.timeout_ms = USERFS_FETCH_STALL_MS;

	/* Each FILL starts the 60 seconds again. */
	for (;;) {
		error = userfs_wait(&waiting);

		irq = spin_lock_irqsave(&content->lock);

		arrived = userfs_present_unit(&content->present, start);
		if ((error == 0 || error == ETIMEDOUT) &&
		    arrived == 0 && fetch->answered == 0U &&
		    content->progress != state.progress) {
			state.progress = content->progress;
			spin_unlock_irqrestore(&content->lock, irq);
			continue;
		}

		break;
	}

	/* The answer matters only when the unit did not come. */
	if (error == 0 && arrived == 0) {
		error = fetch->error;
		if (error == 0 && content->progress == seen)
			error = EIO;
	}

	/* The last thread to give up an answered FETCH frees it. */
	fetch->waiters--;
	unused = 0;
	if (fetch->waiters == 0U && fetch->answered != 0U) {
		unused = 1;
		userfs_fetch_unlink(content, fetch);
	}

	spin_unlock_irqrestore(&content->lock, irq);

	if (unused != 0)
		kern_free(fetch);

	/* Reports 0 to look again. */
	return error;
}

/* Tells a waiting thread that something it looks at changed; the content's lock is held. */
static int
userfs_fetch_ready(
	void *context,
	int *error)
{
	struct userfs_fetch_waiting *state;
	int arrived;

	state = (struct userfs_fetch_waiting *)context;
	*error = 0;

	arrived = userfs_present_unit(&state->content->present, state->start);
	if (arrived != 0 || state->fetch->answered != 0U)
		return 1;
	if (state->content->progress != state->progress)
		return 1;

	/* Keeps waiting. */
	return 0;
}

/* Gives the unanswered FETCH that asks for the lowest part of a run; the lock is held. */
static struct userfs_fetch *
userfs_fetch_find(
	const struct userfs_content *content,
	uint64_t start,
	uint64_t length)
{
	struct userfs_fetch *fetch;
	struct userfs_fetch *found;

	found = NULL;
	for (fetch = content->fetches; fetch != NULL; fetch = fetch->next) {
		if (fetch->answered != 0U)
			continue;
		if (fetch->offset >= start + length || start >= fetch->offset + fetch->length)
			continue;
		if (found == NULL || fetch->offset < found->offset)
			found = fetch;
	}

	/* Reports it, or that the run has none. */
	return found;
}

/*
 * Hands a FETCH its answer and drops the hold it had on the content's
 * memory; the threads that wait take the answer, and the last one frees it.
 */
static void
userfs_fetch_answer(
	struct userfs_content *content,
	struct userfs_fetch *fetch,
	int error)
{
	unsigned long irq;
	int unused;

	irq = spin_lock_irqsave(&content->lock);

	fetch->answered = 1U;
	fetch->error = error;
	waitq_wake_all(&content->wait);
	unused = 0;
	if (fetch->waiters == 0U) {
		unused = 1;
		userfs_fetch_unlink(content, fetch);
	}

	spin_unlock_irqrestore(&content->lock, irq);

	if (unused != 0)
		kern_free(fetch);
	userfs_content_mem_put(content);
}

/* Takes a FETCH off its content's list; the lock is held. */
static void
userfs_fetch_unlink(
	struct userfs_content *content,
	const struct userfs_fetch *fetch)
{
	struct userfs_fetch **link;

	for (link = &content->fetches; *link != NULL; link = &(*link)->next) {
		if (*link == fetch) {
			*link = fetch->next;
			return;
		}
	}
}

/* Takes the daemon's answer to a FETCH, or the end of the mount; no lock is held. */
static void
userfs_content_fetch_done(
	struct userfs_connection *conn,
	struct userfs_pending *pending,
	int error,
	struct file *reply_file)
{
	struct userfs_fetch *fetch;

	(void)conn;

	fetch = (struct userfs_fetch *)pending->late_context;

	/* A FETCH has no descriptor; one that came anyway is dropped. */
	if (reply_file != NULL)
		(void)file_close(reply_file);

	userfs_fetch_answer(fetch->content, fetch, error);
}

/* Allocates the chunks of the table that the units of [offset, end) need. */
static int
userfs_chunks_add(
	struct userfs_content *content,
	uint64_t offset,
	uint64_t end)
{
	uint32_t *chunk;
	unsigned long irq;
	unsigned index;
	int refused;

	/* One chunk at a time, allocated with no lock held. */
	for (;;) {
		irq = spin_lock_irqsave(&content->lock);

		index = userfs_present_missing_chunk(&content->present, offset, end, 0U);

		spin_unlock_irqrestore(&content->lock, irq);

		if (index >= USERFS_PRESENT_CHUNKS)
			return 0;

		chunk = kern_calloc(1U, USERFS_PRESENT_CHUNK_BYTES);
		if (chunk == NULL)
			return ENOMEM;

		irq = spin_lock_irqsave(&content->lock);

		refused = userfs_present_give_chunk(&content->present, index, chunk);

		spin_unlock_irqrestore(&content->lock, irq);

		/* Another thread installed this one first. */
		if (refused != 0)
			kern_free(chunk);
	}
}

/*
 * Takes one FILL of the daemon that answers for the mount: the bytes are
 * written into the local file, or are there already when the address is 0.
 *
 * The content is held for the FILL, so that one that is under way when the
 * last file closes finishes before the RELEASE, and never writes into the
 * local file of a later content.
 */
int
userfs_content_fill(
	struct userfs_connection *connection,
	uint64_t generation,
	const struct userfs_fill *fill)
{
	struct userfs_content *content;
	uint64_t size;
	uint64_t end;
	unsigned long irq;
	int dead;
	int error;

	/* Finds the live content and holds it. */
	irq = spin_lock_irqsave(&connection->lock);

	dead = 0;
	if (generation != connection->channel_generation ||
	    connection->state != USERFS_CONNECTION_LIVE)
		dead = 1;
	content = NULL;
	if (dead == 0) {
		for (content = connection->live; content != NULL; content = content->next) {
			if (content->id == fill->content)
				break;
		}
	}
	if (content != NULL)
		content->refs++;

	spin_unlock_irqrestore(&connection->lock, irq);

	if (dead != 0)
		return ENODEV;
	if (content == NULL)
		return ENOENT;

	/* Judges the range against the file's size. */
	irq = spin_lock_irqsave(&content->lock);

	size = content->present.size;

	spin_unlock_irqrestore(&content->lock, irq);

	end = 0U;
	if (fill->address != 0U)
		error = userfs_check_fill(fill->offset, fill->length, size, &end);
	else
		error = userfs_check_present(fill->offset, fill->length, size, &end);

	/* One FILL writes the local file at a time. */
	if (error == 0) {
		mutex_lock(&content->fill_lock);
		error = userfs_fill_write(connection, generation, content, fill, end);
		mutex_unlock(&content->fill_lock);
	}

	/* The last holder of a content ends it, whether the FILL worked or not. */
	userfs_content_release(content);

	/* Reports how the FILL went. */
	return error;
}

/*
 * Writes the units of a FILL that are not there yet, one at a time, and marks
 * each as it is written; the content's fill_lock is held.  The units written
 * before a failure stay.
 */
static int
userfs_fill_write(
	struct userfs_connection *conn,
	uint64_t generation,
	struct userfs_content *content,
	const struct userfs_fill *fill,
	uint64_t end)
{
	unsigned char *buffer;
	uint64_t start;
	uint64_t length;
	uint64_t position;
	uint64_t step;
	uint64_t unit_end;
	unsigned long irq;
	ssize_t written;
	size_t count;
	size_t done;
	int present;
	int absent;
	int error;

	/* Nothing to do when every byte of the range is there. */
	irq = spin_lock_irqsave(&content->lock);

	absent = userfs_present_next_absent(&content->present, fill->offset, end, USERFS_UNIT, &start, &length);

	spin_unlock_irqrestore(&content->lock, irq);

	if (absent == 0)
		return 0;

	error = userfs_chunks_add(content, fill->offset, end);
	if (error != 0)
		return error;

	/* Bytes that are in the local file already are only marked, a chunk at a time. */
	if (fill->address == 0U) {
		for (position = fill->offset; position < end; position = step) {
			error = userfs_fill_continue(conn, generation);
			if (error != 0)
				return error;
			step = (position / USERFS_CHUNK_SPAN + 1U) * USERFS_CHUNK_SPAN;
			if (step > end)
				step = end;
			userfs_fill_mark(content, position, step);
		}

		return 0;
	}

	buffer = kern_malloc(USERFS_UNIT);
	if (buffer == NULL)
		return ENOMEM;

	error = 0;
	for (position = fill->offset; position < end; position += USERFS_UNIT) {
		unit_end = end;
		if (end - position > USERFS_UNIT)
			unit_end = position + USERFS_UNIT;

		/* A unit that is there is not written again. */
		irq = spin_lock_irqsave(&content->lock);

		present = userfs_present_unit(&content->present, position);

		spin_unlock_irqrestore(&content->lock, irq);

		if (present != 0)
			continue;

		error = userfs_fill_continue(conn, generation);
		if (error != 0)
			break;

		count = (size_t)(unit_end - position);
		error = copyin((uintptr_t)(fill->address + (position - fill->offset)), buffer, count);
		if (error != 0)
			break;

		/* Carries a short write on. */
		for (done = 0U; done < count; done += (size_t)written) {
			written = file_pwrite(content->plain, buffer + done, count - done, (off_t)(position + done));
			if (written < 0)
				error = (int)-written;
			else if (written == 0)
				error = EIO;
			if (error != 0)
				break;
		}
		if (error != 0)
			break;

		userfs_fill_mark(content, position, unit_end);
	}

	kern_free(buffer);

	/* Reports 0 once every unit of the range is there. */
	return error;
}

/* Tells whether a FILL may go on: not once the daemon is to die or the mount is over. */
static int
userfs_fill_continue(
	struct userfs_connection *conn,
	uint64_t generation)
{
	struct thread *thread;
	enum signal_fatal fatal;
	unsigned long irq;
	int terminating;
	int dead;

	/* Checks the signals with no spinlock held. */
	thread = curthread;
	if (thread != NULL) {
		fatal = signal_fatal_pending(thread);
		terminating = signal_terminating_pending(thread);
		if (fatal != SIGNAL_FATAL_NONE || terminating != 0)
			return EINTR;
	}

	irq = spin_lock_irqsave(&conn->lock);

	dead = 0;
	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE)
		dead = 1;

	spin_unlock_irqrestore(&conn->lock, irq);

	if (dead != 0)
		return ENODEV;

	/* Succeeded: the FILL may write more. */
	return 0;
}

/* Marks units as present and wakes the threads that wait for them. */
static void
userfs_fill_mark(
	struct userfs_content *content,
	uint64_t start,
	uint64_t end)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&content->lock);

	userfs_present_mark(&content->present, start, end);
	content->progress++;
	waitq_wake_all(&content->wait);

	spin_unlock_irqrestore(&content->lock, irq);
}
