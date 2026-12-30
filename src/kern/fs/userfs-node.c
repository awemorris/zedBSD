/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names and attributes of a userfs mount: finding and making the inode of
 * a node, answering lookup and stat from the daemon, and asking it to make,
 * remove and rename names and to change attributes.
 *
 * The daemon is asked with no lock held, and it alone decides whether a
 * change may happen.  The kernel keeps no names, and it uses the attributes
 * of an answer only for a short while, and not at all once something on this
 * side has changed them.  Every request that changes something advances the
 * mount's change_sequence when it ends, whatever its end was, so that no
 * answer asked for before it is kept.
 *
 * The root is the kernel's: it has no userfs_node, its times are changed
 * under the connection's lock, and its attributes cannot be changed.
 */

#include <hal/hal.h>
#include <kern/clock.h>
#include <kern/file.h>
#include <kern/inode.h>
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/namei.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>
#include <uapi/rename.h>
#include <uapi/stat.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "kern/fs/userfs-check.h"
#include "kern/fs/userfs-internal.h"

/* How long the attributes of an answer answer for the calls that follow it. */
#define USERFS_ATTR_FRESH_MS		50U

/* The mode bits a node may show: its type and the permissions, without set-id and sticky. */
#define USERFS_NODE_MODE_MASK		(S_IFMT | 0777U)

/* The largest block count stat(2) can report. */
#ifdef KERN_USER_ABI_LP64
#define USERFS_NODE_BLOCKS_MAX		((uint64_t)INT64_MAX)
#else
#define USERFS_NODE_BLOCKS_MAX		((uint64_t)INT32_MAX)
#endif

static int userfs_node_lookup(struct inode *directory, const struct componentname *name, struct inode **result);
static int userfs_node_create(struct inode *directory, const struct componentname *name, const struct inode_creation_request *creation, struct inode **result);
static int userfs_node_mkdir(struct inode *directory, const struct componentname *name, const struct inode_creation_request *creation, struct inode **result);
static int userfs_node_unlink(struct inode *directory, const struct componentname *name);
static int userfs_node_rmdir(struct inode *directory, const struct componentname *name);
static int userfs_node_rename(struct inode *old_directory, const struct componentname *old_name, struct inode *new_directory, const struct componentname *new_name, unsigned flags);
static int userfs_node_setattr(struct inode *inode, const struct stat *status, unsigned mask);
static int userfs_node_make_name(struct inode *directory, const struct componentname *name, const struct inode_creation_request *creation, uint32_t kind, enum inode_type type, struct inode **result);
static int userfs_node_remove_name(struct inode *directory, const struct componentname *name, uint32_t kind, enum inode_type type);
static int userfs_node_copy_name(const struct componentname *name, char *component);
static int userfs_node_change(struct userfs_connection *conn, const struct userfs_request *request, const char *name, const char *name2, struct userfs_result *answer, uint64_t *sequence);
static void userfs_node_directory_changed(struct inode *directory);
static struct inode *userfs_node_find(struct mount *mountp, uint64_t number);
static void userfs_node_set_links(struct mount *mountp, uint64_t number, uint32_t links);
static int userfs_node_getattr(struct inode *inode, struct stat *status);
static void userfs_node_reclaim(struct inode *inode);
static int userfs_node_truncate(struct inode *inode, const struct inode_truncate_request *request, struct inode_truncate_result *result);
static int userfs_node_make(struct mount *mountp, const struct userfs_attr *attr, uint64_t sequence, enum inode_type type, struct inode **result);
static enum inode_type userfs_node_type(const struct userfs_attr *attr);
static void userfs_node_store(struct inode *inode, const struct userfs_attr *attr, uint64_t sequence, unsigned fresh, uint64_t now);
static int userfs_node_cached(struct inode *inode, struct userfs_attr *attr);
static int userfs_node_ask_attr(struct inode *inode, struct userfs_attr *attr);
static int userfs_node_stat(struct inode *inode, const struct userfs_attr *attr, struct stat *status);
static void userfs_root_stat(struct inode *inode, struct stat *status);

/*
 * The operations of every inode of a userfs mount, the root included.  Links,
 * symbolic links and special files are not there, so the generic code answers
 * them with EOPNOTSUPP; an ACL reads as absent.
 */
const struct inode_ops userfs_node_ops = {
	.lookup = userfs_node_lookup,
	.create = userfs_node_create,
	.mkdir = userfs_node_mkdir,
	.unlink = userfs_node_unlink,
	.rmdir = userfs_node_rmdir,
	.rename = userfs_node_rename,
	.getattr = userfs_node_getattr,
	.reclaim = userfs_node_reclaim,
	.setattr_unlocked = userfs_node_setattr,
	.truncate_unlocked = userfs_node_truncate,
};

/*
 * Finds or makes the inode of the node that an answer of the daemon names.
 *
 * sequence is the change_sequence of the mount when the request was sent.
 * On success *result holds a reference of the caller's.
 */
int
userfs_node_get(
	struct mount *mountp,
	const struct userfs_attr *attr,
	uint64_t sequence,
	struct inode **result)
{
	struct userfs_connection *conn;
	struct inode *inode;
	enum inode_type type;
	int error;

	/* Refuses missing operands. */
	if (mountp == NULL || mountp->m_data == NULL || attr == NULL || result == NULL)
		return EINVAL;

	/* Refuses attributes the daemon may not give before anything is made of them. */
	error = userfs_check_attr(attr, 0U);
	if (error != 0)
		return error;

	type = userfs_node_type(attr);
	conn = (struct userfs_connection *)mountp->m_data;

	/* The root is the kernel's: its number answers only for a directory, and keeps its own attributes. */
	if (attr->node == USERFS_ROOT_NODE) {
		if (type != INODE_DIR)
			return EIO;

		inode_ref(mountp->m_root);
		*result = mountp->m_root;
		return 0;
	}

	/* Asks the inode cache for the node, so that one node has one inode. */
	mutex_lock(&conn->node_lock);
	error = inode_get(mountp, (ino_t)attr->node, &inode);
	mutex_unlock(&conn->node_lock);

	/* Makes the inode when nothing holds it. */
	if (error != 0) {
		error = userfs_node_make(mountp, attr, sequence, type, &inode);
		if (error != 0)
			return error;
	}

	/* A node number keeps one type as long as the mount is up. */
	if (inode->i_type != type) {
		inode_release(inode);
		return EIO;
	}

	userfs_node_take(inode, attr, sequence);
	*result = inode;

	/* Succeeded: the caller holds the node's inode. */
	return 0;
}

/*
 * Takes the attributes of an answer into a node.
 *
 * sequence is the change_sequence of the mount when the request was sent.
 * Nothing is taken when something changed since, so an old answer does not
 * undo a change of this side.  The root keeps the kernel's own attributes.
 */
void
userfs_node_take(
	struct inode *inode,
	const struct userfs_attr *attr,
	uint64_t sequence)
{
	struct userfs_connection *conn;
	struct userfs_node *node;
	uint64_t current;
	uint64_t now;
	unsigned long irq;

	/* The root has no node of its own. */
	node = (struct userfs_node *)inode->i_data;
	if (node == NULL)
		return;

	conn = (struct userfs_connection *)inode->i_mount->m_data;

	/* Samples the change sequence; the connection lock is not held together with the node's. */
	irq = spin_lock_irqsave(&conn->lock);

	current = conn->change_sequence;

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Keeps an answer that a change overtook out of the node. */
	if (current != sequence)
		return;

	/* Publishes the answer unless the node already holds a newer one. */
	irq = spin_lock_irqsave(&node->lock);

	now = clock_milliseconds(NULL);
	if (sequence >= node->attr_sequence)
		userfs_node_store(inode, attr, sequence, 1U, now);

	spin_unlock_irqrestore(&node->lock, irq);
}

/*
 * Counts one change on this side: whatever was asked before it is no longer
 * kept.  Gives the new number.  Caller holds no lock.
 */
uint64_t
userfs_change_made(
	struct userfs_connection *conn)
{
	uint64_t made;
	unsigned long irq;

	irq = spin_lock_irqsave(&conn->lock);

	conn->change_sequence++;
	made = conn->change_sequence;

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Reports the number this change made. */
	return made;
}

/*
 * Takes the size and the blocks of a local file that is no longer in use into
 * its node, and its times when it was modified, so that stat(2) right after
 * the last close shows them.
 *
 * sequence is the change_sequence the end of the content made.
 */
void
userfs_node_take_local(
	struct inode *inode,
	const struct stat *status,
	int modified,
	uint64_t sequence)
{
	struct userfs_node *node;
	struct userfs_attr attr;
	uint64_t now;
	unsigned long irq;

	/* The root has no node of its own. */
	node = (struct userfs_node *)inode->i_data;
	if (node == NULL)
		return;

	/* Publishes the figures unless the node already holds a newer answer. */
	irq = spin_lock_irqsave(&node->lock);

	if (sequence >= node->attr_sequence) {
		attr = node->attr;
		attr.size = (uint64_t)status->st_size;
		attr.blocks = (uint64_t)status->st_blocks;
		if (modified != 0) {
			attr.mtime = status->st_mtime;
			attr.mtime_nsec = (uint32_t)status->st_mtim.tv_nsec;
			attr.ctime = status->st_ctime;
			attr.ctime_nsec = (uint32_t)status->st_ctim.tv_nsec;
		}
		now = clock_milliseconds(NULL);
		userfs_node_store(inode, &attr, sequence, 1U, now);
	}

	spin_unlock_irqrestore(&node->lock, irq);
}

/* Looks a name up by asking the daemon; "." and the root's ".." need no daemon. */
static int
userfs_node_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	struct userfs_connection *conn;
	struct userfs_request request;
	struct userfs_result answer;
	char component[USERFS_NAME_MAX + 1U];
	int dot;
	int dotdot;
	int error;

	/* Refuses missing operands. */
	if (directory == NULL || name == NULL || result == NULL)
		return EINVAL;
	if (directory->i_mount == NULL || directory->i_mount->m_data == NULL)
		return EINVAL;

	/* Copies the name, refusing one the protocol cannot carry. */
	error = userfs_node_copy_name(name, component);
	if (error != 0)
		return error;

	/* Recognizes "." and "..". */
	dot = 0;
	if (name->cn_namelen == 1U && name->cn_nameptr[0] == '.')
		dot = 1;

	dotdot = 0;
	if (name->cn_namelen == 2U &&
	    name->cn_nameptr[0] == '.' &&
	    name->cn_nameptr[1] == '.')
		dotdot = 1;

	/* A directory is itself, and the root is its own parent here. */
	if (dot != 0 || (dotdot != 0 && (directory->i_flags & INODE_ROOT) != 0U)) {
		inode_ref(directory);
		*result = directory;
		return 0;
	}

	conn = (struct userfs_connection *)directory->i_mount->m_data;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_LOOKUP;
	request.node = (uint64_t)directory->i_ino;
	error = userfs_call(conn, &request, component, NULL, &answer);
	if (error != 0)
		return error;

	/* Turns the answer into the node's inode. */
	error = userfs_node_get(directory->i_mount, &answer.attr, answer.sequence, result);

	/* Reports what the node turned out to be. */
	return error;
}

/* Makes a regular file in a directory; the OPEN that follows is the open path's. */
static int
userfs_node_create(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *creation,
	struct inode **result)
{
	int error;

	/* Asks the daemon for the new file. */
	error = userfs_node_make_name(directory, name, creation, USERFS_CREATE, INODE_REG, result);

	/* Reports what the daemon made. */
	return error;
}

/* Makes a directory in a directory. */
static int
userfs_node_mkdir(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *creation,
	struct inode **result)
{
	int error;

	/* Asks the daemon for the new directory. */
	error = userfs_node_make_name(directory, name, creation, USERFS_MKDIR, INODE_DIR, result);

	/* Reports what the daemon made. */
	return error;
}

/* Removes a name that is not a directory's; content in use keeps working. */
static int
userfs_node_unlink(
	struct inode *directory,
	const struct componentname *name)
{
	int error;

	/* Asks the daemon to remove it. */
	error = userfs_node_remove_name(directory, name, USERFS_UNLINK, INODE_REG);

	/* Reports what became of the name. */
	return error;
}

/* Removes an empty directory. */
static int
userfs_node_rmdir(
	struct inode *directory,
	const struct componentname *name)
{
	int error;

	/* Asks the daemon to remove it; it answers ENOTEMPTY for a full one. */
	error = userfs_node_remove_name(directory, name, USERFS_RMDIR, INODE_DIR);

	/* Reports what became of the directory. */
	return error;
}

/*
 * Renames a name.  The daemon checks and changes in one step, so what the
 * generic code checked before is only a first answer.
 */
static int
userfs_node_rename(
	struct inode *old_directory,
	const struct componentname *old_name,
	struct inode *new_directory,
	const struct componentname *new_name,
	unsigned flags)
{
	struct userfs_connection *conn;
	struct userfs_request request;
	struct userfs_result answer;
	struct inode *moved;
	char old_component[USERFS_NAME_MAX + 1U];
	char new_component[USERFS_NAME_MAX + 1U];
	uint64_t sequence;
	int error;

	/* Refuses missing operands and flags the protocol does not know. */
	if (old_directory == NULL || old_name == NULL || new_directory == NULL || new_name == NULL)
		return EINVAL;
	if (old_directory->i_mount == NULL || old_directory->i_mount->m_data == NULL ||
	    new_directory->i_mount != old_directory->i_mount)
		return EINVAL;
	if ((flags & ~RENAME_NOREPLACE) != 0U)
		return EINVAL;

	/* Copies both names. */
	error = userfs_node_copy_name(old_name, old_component);
	if (error != 0)
		return error;
	error = userfs_node_copy_name(new_name, new_component);
	if (error != 0)
		return error;

	conn = (struct userfs_connection *)old_directory->i_mount->m_data;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_RENAME;
	request.node = (uint64_t)old_directory->i_ino;
	request.node2 = (uint64_t)new_directory->i_ino;
	if ((flags & RENAME_NOREPLACE) != 0U)
		request.flags = USERFS_RENAME_NOREPLACE;
	error = userfs_node_change(conn, &request, old_component, new_component, &answer, &sequence);
	if (error != 0)
		return error;

	/* Refuses an answer that names the root, or one node as both moved and replaced. */
	error = userfs_check_attr(&answer.attr, 0U);
	if (error != 0)
		return error;
	if (answer.attr.node == USERFS_ROOT_NODE || answer.replaced == USERFS_ROOT_NODE ||
	    answer.replaced == answer.attr.node)
		return EIO;

	userfs_node_directory_changed(old_directory);
	if (new_directory != old_directory)
		userfs_node_directory_changed(new_directory);

	/* Gives the moved node, when something holds its inode, what the daemon now says of it. */
	moved = userfs_node_find(old_directory->i_mount, answer.attr.node);
	if (moved != NULL) {
		if (moved->i_type == userfs_node_type(&answer.attr))
			userfs_node_take(moved, &answer.attr, sequence);
		inode_release(moved);
	}

	/* Gives the node that lost its name the links it has left. */
	if (answer.replaced != 0U)
		userfs_node_set_links(old_directory->i_mount, answer.replaced, answer.replaced_nlink);

	/* Succeeded: the name has moved. */
	return 0;
}

/*
 * Changes the permissions and times of a node.  The owner of every node is
 * the user who mounted, so a change to anybody else is refused; the root keeps
 * what the kernel gave it.
 */
static int
userfs_node_setattr(
	struct inode *inode,
	const struct stat *status,
	unsigned mask)
{
	struct userfs_connection *conn;
	struct userfs_request request;
	struct userfs_result answer;
	uint64_t sequence;
	int error;

	/* Refuses missing operands. */
	if (inode == NULL || status == NULL || inode->i_mount == NULL || inode->i_mount->m_data == NULL)
		return EINVAL;

	/* The root's attributes are the kernel's. */
	if (inode->i_data == NULL)
		return EPERM;

	conn = (struct userfs_connection *)inode->i_mount->m_data;

	/* Refuses another owner before anything is changed. */
	if ((mask & INODE_ATTR_UID) != 0U && status->st_uid != conn->owner_uid)
		return EPERM;
	if ((mask & INODE_ATTR_GID) != 0U && status->st_gid != conn->owner_gid)
		return EPERM;

	/* Gathers what the daemon is to take; it sets the change time itself. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_SETATTR;
	request.node = (uint64_t)inode->i_ino;
	request.attr.node = (uint64_t)inode->i_ino;
	if ((mask & INODE_ATTR_MODE) != 0U) {
		request.flags |= USERFS_SET_MODE;
		request.attr.mode = (uint32_t)((inode->i_mode & S_IFMT) | (status->st_mode & 0777U));
	}
	if ((mask & INODE_ATTR_ATIME) != 0U) {
		request.flags |= USERFS_SET_ATIME;
		request.attr.atime = status->st_atime;
		request.attr.atime_nsec = (uint32_t)status->st_atim.tv_nsec;
	}
	if ((mask & INODE_ATTR_MTIME) != 0U) {
		request.flags |= USERFS_SET_MTIME;
		request.attr.mtime = status->st_mtime;
		request.attr.mtime_nsec = (uint32_t)status->st_mtim.tv_nsec;
	}

	/* A change of nothing the daemon keeps needs no request. */
	if (request.flags == 0U)
		return 0;

	error = userfs_node_change(conn, &request, NULL, NULL, &answer, &sequence);
	if (error != 0)
		return error;

	/* Refuses attributes of another node or another type. */
	error = userfs_check_attr(&answer.attr, (uint64_t)inode->i_ino);
	if (error != 0)
		return error;
	if (userfs_node_type(&answer.attr) != inode->i_type)
		return EIO;

	userfs_node_take(inode, &answer.attr, sequence);

	/* A time set on purpose stands against the local file's in use. */
	if ((mask & INODE_ATTR_MTIME) != 0U) {
		error = userfs_content_set_mtime(inode, request.attr.mtime, request.attr.mtime_nsec);
		if (error != 0)
			return error;
	}

	/* Succeeded: the daemon has made the change. */
	return 0;
}

/* The body of create and mkdir: kind asks for a node of type. */
static int
userfs_node_make_name(
	struct inode *directory,
	const struct componentname *name,
	const struct inode_creation_request *creation,
	uint32_t kind,
	enum inode_type type,
	struct inode **result)
{
	struct userfs_connection *conn;
	struct userfs_request request;
	struct userfs_result answer;
	char component[USERFS_NAME_MAX + 1U];
	uint64_t sequence;
	int error;

	/* Refuses missing operands. */
	if (directory == NULL || name == NULL || creation == NULL || result == NULL)
		return EINVAL;
	if (directory->i_mount == NULL || directory->i_mount->m_data == NULL)
		return EINVAL;

	error = userfs_node_copy_name(name, component);
	if (error != 0)
		return error;

	conn = (struct userfs_connection *)directory->i_mount->m_data;

	/* Asks the daemon, holding no lock; the owner is always the mount's. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = kind;
	request.node = (uint64_t)directory->i_ino;
	request.mode = (uint32_t)(creation->mode & 0777U);
	error = userfs_node_change(conn, &request, component, NULL, &answer, &sequence);
	if (error != 0)
		return error;

	/* A new node has the type that was asked, is not the root, and a new file is empty. */
	error = userfs_check_attr(&answer.attr, 0U);
	if (error != 0)
		return error;
	if (answer.attr.node == USERFS_ROOT_NODE || userfs_node_type(&answer.attr) != type)
		return EIO;
	if (type == INODE_REG && answer.attr.size != 0U)
		return EIO;

	userfs_node_directory_changed(directory);

	/* Turns the answer into the node's inode. */
	error = userfs_node_get(directory->i_mount, &answer.attr, sequence, result);

	/* Reports what the node turned out to be. */
	return error;
}

/* The body of unlink and rmdir: kind removes a name of a node of type. */
static int
userfs_node_remove_name(
	struct inode *directory,
	const struct componentname *name,
	uint32_t kind,
	enum inode_type type)
{
	struct userfs_connection *conn;
	struct userfs_request request;
	struct userfs_result answer;
	char component[USERFS_NAME_MAX + 1U];
	uint64_t sequence;
	int error;

	/* Refuses missing operands. */
	if (directory == NULL || name == NULL)
		return EINVAL;
	if (directory->i_mount == NULL || directory->i_mount->m_data == NULL)
		return EINVAL;

	error = userfs_node_copy_name(name, component);
	if (error != 0)
		return error;

	conn = (struct userfs_connection *)directory->i_mount->m_data;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = kind;
	request.node = (uint64_t)directory->i_ino;
	error = userfs_node_change(conn, &request, component, NULL, &answer, &sequence);
	if (error != 0)
		return error;

	/* The answer tells what was removed. */
	error = userfs_check_attr(&answer.attr, 0U);
	if (error != 0)
		return error;
	if (answer.attr.node == USERFS_ROOT_NODE || userfs_node_type(&answer.attr) != type)
		return EIO;

	userfs_node_directory_changed(directory);
	userfs_node_set_links(directory->i_mount, answer.attr.node, answer.attr.nlink);

	/* Succeeded: the name is gone. */
	return 0;
}

/* Copies a name so that it ends with a NUL; component holds USERFS_NAME_MAX bytes and the NUL. */
static int
userfs_node_copy_name(
	const struct componentname *name,
	char *component)
{
	/* Refuses a name the protocol cannot carry. */
	if (name->cn_namelen == 0U)
		return EINVAL;
	if (name->cn_namelen > USERFS_NAME_MAX)
		return ENAMETOOLONG;

	kern_memcpy(component, name->cn_nameptr, name->cn_namelen);
	component[name->cn_namelen] = '\0';

	/* Succeeded: the name is copied. */
	return 0;
}

/*
 * Sends a request that changes names or attributes, and advances the mount's
 * change_sequence when it has ended, with an answer or without one: the
 * daemon may still make a change the caller has given up on.
 *
 * *sequence is the number to take the answer's attributes with.  It is the
 * one this change made, unless another change ended while this one was under
 * way: then which of the two is newer is unknown, the number is the old one
 * the request left with, and userfs_node_take() keeps nothing.  Caller holds
 * no lock.
 */
static int
userfs_node_change(
	struct userfs_connection *conn,
	const struct userfs_request *request,
	const char *name,
	const char *name2,
	struct userfs_result *answer,
	uint64_t *sequence)
{
	uint64_t made;
	int error;

	error = userfs_call(conn, request, name, name2, answer);
	made = userfs_change_made(conn);

	*sequence = made;
	if (made != answer->sequence + 1U)
		*sequence = answer->sequence;

	/* Reports how the request ended. */
	return error;
}

/*
 * Marks a directory in which a name was made or removed: the root's times are
 * the kernel's, and another directory's attributes are asked for again.
 */
static void
userfs_node_directory_changed(
	struct inode *directory)
{
	struct userfs_connection *conn;
	struct userfs_node *node;
	struct inode_time now;
	unsigned long irq;

	node = (struct userfs_node *)directory->i_data;
	if (node == NULL) {
		conn = (struct userfs_connection *)directory->i_mount->m_data;
		clock_realtime(&now.tv_sec, &now.tv_nsec);

		irq = spin_lock_irqsave(&conn->lock);

		directory->i_mtime = now;
		directory->i_ctime = now;

		spin_unlock_irqrestore(&conn->lock, irq);
		return;
	}

	irq = spin_lock_irqsave(&node->lock);

	node->attr_fresh = 0U;

	spin_unlock_irqrestore(&node->lock, irq);
}

/* Gives the inode of a node when something already holds or caches it, with a reference; NULL when none does. */
static struct inode *
userfs_node_find(
	struct mount *mountp,
	uint64_t number)
{
	struct userfs_connection *conn;
	struct inode *inode;
	int error;

	conn = (struct userfs_connection *)mountp->m_data;

	mutex_lock(&conn->node_lock);
	error = inode_get(mountp, (ino_t)number, &inode);
	mutex_unlock(&conn->node_lock);

	if (error != 0)
		return NULL;

	/* Succeeded: the reference is the caller's. */
	return inode;
}

/*
 * Puts into a node that lost a name the links the daemon says it has left,
 * so that fstat(2) of a file still open shows 0 after its last name went.
 */
static void
userfs_node_set_links(
	struct mount *mountp,
	uint64_t number,
	uint32_t links)
{
	struct userfs_node *node;
	struct inode *inode;
	unsigned long irq;

	/* Nothing to do when nothing remembers the node. */
	inode = userfs_node_find(mountp, number);
	if (inode == NULL)
		return;

	node = (struct userfs_node *)inode->i_data;
	if (node != NULL) {
		irq = spin_lock_irqsave(&node->lock);

		node->attr.nlink = links;
		node->attr_fresh = 0U;
		inode->i_linkcount = links;

		spin_unlock_irqrestore(&node->lock, irq);
	}

	inode_release(inode);
}

/* Answers stat(2): the kernel's figures for the root, and for another node the daemon's. */
static int
userfs_node_getattr(
	struct inode *inode,
	struct stat *status)
{
	struct userfs_node *node;
	struct userfs_attr attr;
	struct userfs_content *content;
	int held;
	int error;

	/* Refuses missing operands. */
	if (inode == NULL || status == NULL || inode->i_mount == NULL || inode->i_mount->m_data == NULL)
		return EINVAL;

	/* The root is answered for everyone, whatever the daemon is doing. */
	node = (struct userfs_node *)inode->i_data;
	if (node == NULL) {
		userfs_root_stat(inode, status);
		return 0;
	}

	/*
	 * A local file in use knows the size and the blocks better than the
	 * daemon, which is not asked; the lock keeps the content while its
	 * file is read.
	 */
	held = 0;
	error = 0;
	mutex_lock(&node->content_lock);

	content = node->content;
	if (content != NULL) {
		held = 1;
		error = userfs_content_attr(content, &attr);
	}

	mutex_unlock(&node->content_lock);

	if (error != 0)
		return error;

	/* Uses the attributes of a recent answer, or asks for new ones. */
	if (held == 0 && userfs_node_cached(inode, &attr) == 0) {
		error = userfs_node_ask_attr(inode, &attr);
		if (error != 0)
			return error;
	}

	error = userfs_node_stat(inode, &attr, status);

	/* Reports the outcome of filling the record. */
	return error;
}

/* Frees the node of an inode that goes. */
static void
userfs_node_reclaim(
	struct inode *inode)
{
	struct userfs_node *node;

	/* The root has no node. */
	node = (struct userfs_node *)inode->i_data;
	if (node == NULL)
		return;

	/* Content holds a reference on the inode, so none can be left here. */
	if (node->content != NULL)
		HAL_FATAL("userfs node destroyed with content");

	inode->i_data = NULL;
	kern_free(node);
}

/* truncate(2) of a path goes through the content of the node. */
static int
userfs_node_truncate(
	struct inode *inode,
	const struct inode_truncate_request *request,
	struct inode_truncate_result *result)
{
	int error;

	error = userfs_content_truncate(inode, request, result);

	/* Reports how the truncation went. */
	return error;
}

/*
 * Makes the inode of a node, or takes the one another thread made meanwhile.
 *
 * Everything is built without node_lock: inode_alloc() may destroy another
 * inode to free a slot.
 */
static int
userfs_node_make(
	struct mount *mountp,
	const struct userfs_attr *attr,
	uint64_t sequence,
	enum inode_type type,
	struct inode **result)
{
	struct userfs_connection *conn;
	struct userfs_node *node;
	struct inode *inode;
	struct inode *winner;
	uint64_t now;
	int error;

	conn = (struct userfs_connection *)mountp->m_data;

	/* Takes the node's memory and its locks. */
	node = kern_calloc(1U, sizeof(*node));
	if (node == NULL)
		return ENOMEM;

	spin_init(&node->lock, LOCK_RANK_USERFS_STATE, "userfs node");
	waitq_init(&node->opened, "userfs opened");
	error = mutex_init(&node->content_lock, LOCK_RANK_USERFS_NODE, "userfs content");
	if (error != 0) {
		kern_free(node);
		return error;
	}

	/* Takes a slot of the inode table. */
	error = inode_alloc(mountp, &inode);
	if (error != 0) {
		kern_free(node);
		return error;
	}

	/* Fills the inode; nobody else can see it before it gets its number. */
	inode->i_type = type;
	inode->i_op = &userfs_node_ops;
	inode->i_data = node;
	if (type == INODE_DIR) {
		/* Every name below a directory is asked for again. */
		inode->i_fop = &userfs_dir_file_ops;
		inode->i_flags |= INODE_NOCACHE_CHILDREN;
	} else {
		inode->i_fop = &userfs_reg_file_ops;
	}

	/* A new node shows its first answer even when it is stale, but not as a fresh one. */
	now = clock_milliseconds(NULL);
	userfs_node_store(inode, attr, sequence, 0U, now);

	/* Publishes the inode under its number unless another thread did so first. */
	mutex_lock(&conn->node_lock);

	error = inode_get(mountp, (ino_t)attr->node, &winner);
	if (error != 0)
		inode_set_number(inode, (ino_t)attr->node);

	mutex_unlock(&conn->node_lock);

	if (error != 0) {
		/* Succeeded: the new inode is the node's. */
		*result = inode;
		return 0;
	}

	/* The loser gives its inode back and takes the winner's. */
	inode->i_flags |= INODE_DEAD;
	inode_release(inode);
	*result = winner;

	/* Succeeded: the other thread's inode is the node's. */
	return 0;
}

/* Tells which inode type checked attributes describe. */
static enum inode_type
userfs_node_type(
	const struct userfs_attr *attr)
{
	/* userfs_check_attr() has left only regular files and directories. */
	if ((attr->mode & S_IFMT) == S_IFDIR)
		return INODE_DIR;

	/* The other type that passes the check. */
	return INODE_REG;
}

/* Puts an answer into a node and the copies the generic code reads; node->lock is held or nobody else sees the inode. */
static void
userfs_node_store(
	struct inode *inode,
	const struct userfs_attr *attr,
	uint64_t sequence,
	unsigned fresh,
	uint64_t now)
{
	struct userfs_connection *conn;
	struct userfs_node *node;

	conn = (struct userfs_connection *)inode->i_mount->m_data;
	node = (struct userfs_node *)inode->i_data;

	/* Keeps the answer without the set-id and sticky bits. */
	node->attr = *attr;
	node->attr.mode &= USERFS_NODE_MODE_MASK;
	node->attr_time = now;
	node->attr_sequence = sequence;
	node->attr_fresh = fresh;

	/* Copies the type and permissions, owner and link count the generic code reads. */
	inode->i_mode = node->attr.mode;
	inode->i_uid = conn->owner_uid;
	inode->i_gid = conn->owner_gid;
	inode->i_linkcount = attr->nlink;

	/* A size past off_t stays positive here; the call that needs it says EOVERFLOW. */
	if (attr->size > USERFS_NODE_SIZE_MAX)
		inode->i_size = (off_t)USERFS_NODE_SIZE_MAX;
	else
		inode->i_size = (off_t)attr->size;
}

/* Copies a node's attributes when they still answer for this call. */
static int
userfs_node_cached(
	struct inode *inode,
	struct userfs_attr *attr)
{
	struct userfs_connection *conn;
	struct userfs_node *node;
	uint64_t current;
	uint64_t now;
	unsigned long irq;
	int usable;

	conn = (struct userfs_connection *)inode->i_mount->m_data;
	node = (struct userfs_node *)inode->i_data;

	/* Samples the change sequence the attributes must match. */
	irq = spin_lock_irqsave(&conn->lock);

	current = conn->change_sequence;

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Takes the attributes while nothing changed and they are recent. */
	usable = 0;
	irq = spin_lock_irqsave(&node->lock);

	now = clock_milliseconds(NULL);
	if (node->attr_fresh != 0U &&
	    node->attr_sequence == current &&
	    now - node->attr_time <= USERFS_ATTR_FRESH_MS) {
		*attr = node->attr;
		usable = 1;
	}

	spin_unlock_irqrestore(&node->lock, irq);

	/* Reports nonzero when the copy was made. */
	return usable;
}

/* Asks the daemon for a node's attributes, takes them in, and gives them back. */
static int
userfs_node_ask_attr(
	struct inode *inode,
	struct userfs_attr *attr)
{
	struct userfs_connection *conn;
	struct userfs_request request;
	struct userfs_result answer;
	int error;

	conn = (struct userfs_connection *)inode->i_mount->m_data;

	/* Asks the daemon, holding no lock. */
	kern_memset(&request, 0, sizeof(request));
	request.kind = USERFS_GETATTR;
	request.node = (uint64_t)inode->i_ino;
	error = userfs_call(conn, &request, NULL, NULL, &answer);
	if (error != 0)
		return error;

	/* Refuses attributes of another node or another type. */
	error = userfs_check_attr(&answer.attr, (uint64_t)inode->i_ino);
	if (error != 0)
		return error;
	if (userfs_node_type(&answer.attr) != inode->i_type)
		return EIO;

	userfs_node_take(inode, &answer.attr, answer.sequence);

	/* This call uses the answer even when the node did not keep it. */
	*attr = answer.attr;
	attr->mode &= USERFS_NODE_MODE_MASK;

	/* Succeeded: the attributes are the caller's. */
	return 0;
}

/* Fills stat(2)'s record from a node's attributes. */
static int
userfs_node_stat(
	struct inode *inode,
	const struct userfs_attr *attr,
	struct stat *status)
{
	struct userfs_connection *conn;

	conn = (struct userfs_connection *)inode->i_mount->m_data;

	/* Refuses a size that off_t cannot hold. */
	if (attr->size > USERFS_NODE_SIZE_MAX)
		return EOVERFLOW;

	/* Fills the identity; the owner is always the user who mounted. */
	kern_memset(status, 0, sizeof(*status));
	status->st_dev = mount_device_number(inode->i_mount);
	status->st_ino = inode->i_ino;
	status->st_mode = attr->mode;
	status->st_nlink = attr->nlink;
	status->st_uid = conn->owner_uid;
	status->st_gid = conn->owner_gid;

	/* Fills the size and the blocks, rounding the count down to what blkcnt_t holds. */
	status->st_size = (off_t)attr->size;
	status->st_blksize = USERFS_UNIT;
	if (attr->blocks > USERFS_NODE_BLOCKS_MAX)
		status->st_blocks = (blkcnt_t)USERFS_NODE_BLOCKS_MAX;
	else
		status->st_blocks = (blkcnt_t)attr->blocks;

	/* Fills the three times, which only the daemon keeps. */
	status->st_atime = attr->atime;
	status->st_mtime = attr->mtime;
	status->st_ctime = attr->ctime;
	status->st_atim.tv_nsec = attr->atime_nsec;
	status->st_mtim.tv_nsec = attr->mtime_nsec;
	status->st_ctim.tv_nsec = attr->ctime_nsec;

	/* Succeeded: the record is complete. */
	return 0;
}

/* Fills stat(2)'s record for the root, whose attributes the kernel keeps. */
static void
userfs_root_stat(
	struct inode *inode,
	struct stat *status)
{
	struct userfs_connection *conn;
	struct inode_time mtime;
	struct inode_time ctime;
	unsigned long irq;

	/* The times change with the names in the root. */
	conn = (struct userfs_connection *)inode->i_mount->m_data;

	irq = spin_lock_irqsave(&conn->lock);

	mtime = inode->i_mtime;
	ctime = inode->i_ctime;

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Takes every other figure from the root inode made at mount. */
	kern_memset(status, 0, sizeof(*status));
	status->st_dev = mount_device_number(inode->i_mount);
	status->st_ino = inode->i_ino;
	status->st_mode = inode->i_mode;
	status->st_nlink = inode->i_linkcount;
	status->st_uid = inode->i_uid;
	status->st_gid = inode->i_gid;
	status->st_rdev = inode->i_rdev;
	status->st_size = inode->i_size;
	status->st_atime = inode->i_atime.tv_sec;
	status->st_mtime = mtime.tv_sec;
	status->st_ctime = ctime.tv_sec;
	status->st_atim.tv_nsec = inode->i_atime.tv_nsec;
	status->st_mtim.tv_nsec = mtime.tv_nsec;
	status->st_ctim.tv_nsec = ctime.tv_nsec;
	status->st_blksize = USERFS_UNIT;
}
