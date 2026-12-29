/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * VFS registration, mount/unmount lifecycle, per-user and global limits,
 * GONE mount takeover, statvfs and SPACE ioctl handling for userfs.
 */

#include <hal/hal.h>
#include <kern/clock.h>
#include <kern/cred.h>
#include <kern/file.h>
#include <kern/filedesc.h>
#include <kern/inode.h>
#include <kern/kcrt.h>
#include <kern/kmem.h>
#include <kern/lock.h>
#include <kern/mount.h>
#include <kern/process.h>
#include <kern/thread.h>
#include <kern/uaccess.h>
#include <stddef.h>
#include <stdint.h>
#include <uapi/errno.h>
#include <uapi/stat.h>
#include <uapi/statvfs.h>
#include <uapi/types.h>
#include <uapi/userfs.h>

#include "kern/fs/userfs-check.h"
#include "kern/fs/userfs-internal.h"

/* Maximum simultaneous userfs mounts in the system and per non-root user. */
#define USERFS_MOUNT_MAX		(MOUNT_MAX / 4U)
#define USERFS_USER_MOUNT_MAX		4U

static int userfs_mount_fs(struct mount *mountp);
static int userfs_prepare_unmount(struct mount *mountp);
static void userfs_unmount(struct mount *mountp);
static void userfs_stop(struct mount *mountp, const char *reason, int error);
static int userfs_statvfs(struct mount *mountp, struct statvfs *result);
static int userfs_access(const struct inode *inode, const struct ucred *cred, int requested);
static int userfs_getattr(struct inode *inode, struct stat *status);
static int userfs_mount_flags_from_req(uint32_t req_flags);
static void userfs_reap_gone_mounts(void);
static int userfs_check_limits(const struct ucred *cred);
static int userfs_mount_takeover(struct file *channel_file, struct inode *dir_inode, const struct userfs_mount *req, const struct ucred *cred, struct userfs_connection **conn_out);
static int userfs_mount_new(struct file *channel_file, const struct path *dir_path, const struct userfs_mount *req, const struct ucred *cred, struct userfs_connection **conn_out);

/*
 * Serializes USERFS_IOC_MOUNT, GONE mount takeover, and channel close unmount.
 *
 * Acquired before namespace_transaction, VFS mount locks, or conn->lock; never
 * taken inside userfs_unmount() so mount_unmount_external() cannot recurse.
 */
static struct mutex userfs_mounts_lock;

/*
 * Leaf spinlock protecting the list of mounted userfs connections and total count.
 *
 * Never nested with conn->lock, channel->lock, or any other spinlock.
 */
static struct spinlock userfs_list_lock;

/* Head of the active userfs connection list and its length, protected by userfs_list_lock. */
static struct userfs_connection *userfs_conn_list;
static unsigned userfs_conn_count;

/* Filesystem type descriptor registered for all userfs mounts. */
const struct filesystem_type userfs_fs_type = {
	.fs_name = "userfs",
	.fs_flags = FILESYSTEM_NODEV | FILESYSTEM_EXTERNAL,
	.mount = userfs_mount_fs,
	.stop = userfs_stop,
	.statvfs = userfs_statvfs,
	.prepare_unmount = userfs_prepare_unmount,
	.unmount = userfs_unmount,
	.access = userfs_access,
};

/* Root inode operations; name and attribute operations beyond root return EOPNOTSUPP. */
static const struct inode_ops userfs_inode_ops = {
	.getattr = userfs_getattr,
};

/* Directory file operations; open is NULL so owner O_DIRECTORY succeeds even when GONE. */
static const struct file_ops userfs_dir_file_ops = {
	.open = NULL,
};

/*
 * Initializes the userfs mount serialization mutex and connection list lock.
 */
int
userfs_mount_init(
	void)
{
	int error;

	/* Initializes the outer mount serialization mutex at LOCK_RANK_USERFS_MOUNT. */
	error = mutex_init(&userfs_mounts_lock, LOCK_RANK_USERFS_MOUNT, "userfs mounts");
	if (error != 0)
		return error;

	/* Initializes the leaf spinlock and empties the active mount list. */
	spin_init(&userfs_list_lock, LOCK_RANK_USERFS_STATE, "userfs list");
	userfs_conn_list = NULL;
	userfs_conn_count = 0U;

	/* Succeeded: mount tracking state is ready. */
	return 0;
}

/*
 * Handles USERFS_IOC_MOUNT to create a new userfs mount or take over a GONE one.
 */
int
userfs_mount_request(
	struct file *file,
	uintptr_t argument)
{
	struct userfs_mount req;
	struct userfs_connection *conn;
	struct thread *thread;
	struct process *proc;
	const struct ucred *cred;
	struct file *dir_file;
	struct inode *dir_inode;
	int is_takeover;
	int error;
	int copy_error;

	/* Requires a calling process credential and descriptor table. */
	cred = cred_current();
	thread = curthread;
	proc = NULL;
	if (thread != NULL)
		proc = thread->proc;
	if (cred == NULL || proc == NULL || proc->fd == NULL)
		return EINVAL;

	/* Copies the mount request into kernel memory before creating any mount. */
	error = copyin(argument, &req, sizeof(req));
	if (error != 0)
		return error;

	/* Validates protocol version, flags, reserved fields and source name. */
	error = userfs_check_mount(&req);
	if (error == EPROTONOSUPPORT) {
		req.version = USERFS_VERSION;
		copy_error = copyout(&req, argument, sizeof(req));
		if (copy_error != 0)
			return copy_error;

		return EPROTONOSUPPORT;
	}

	if (error != 0)
		return error;

	/* Reserves this channel so it can mount at most once. */
	error = userfs_channel_begin_mount(file);
	if (error != 0)
		return error;

	/* Resolves the directory descriptor in the caller's process table. */
	dir_file = filedesc_get_ref(proc->fd, req.directory);
	if (dir_file == NULL) {
		userfs_channel_finish_mount(file, NULL, 0ULL);
		return EBADF;
	}

	/* Requires an open directory inode with a valid VFS path. */
	dir_inode = dir_file->f_inode;
	if (dir_inode == NULL ||
	    dir_inode->i_type != INODE_DIR ||
	    dir_file->f_path.p_mount == NULL ||
	    dir_file->f_path.p_inode == NULL) {
		(void)file_close(dir_file);
		userfs_channel_finish_mount(file, NULL, 0ULL);
		return ENOTDIR;
	}

	/* Serializes mount admission, takeover and channel-close unmount. */
	mutex_lock(&userfs_mounts_lock);

	/* Selects takeover when the target directory is already a userfs mount root. */
	is_takeover = 0;
	if (dir_inode->i_mount != NULL &&
	    dir_inode->i_mount->m_type == &userfs_fs_type &&
	    dir_inode == dir_inode->i_mount->m_root)
		is_takeover = 1;

	conn = NULL;
	if (is_takeover != 0) {
		error = userfs_mount_takeover(file,
					      dir_inode,
					      &req,
					      cred,
					      &conn);
	} else {
		error = userfs_mount_new(file,
					 &dir_file->f_path,
					 &req,
					 cred,
					 &conn);
	}

	if (error != 0) {
		userfs_channel_finish_mount(file, NULL, 0ULL);
		mutex_unlock(&userfs_mounts_lock);
		(void)file_close(dir_file);
		return error;
	}

	/* Version 1 negotiates zero feature bits back to the daemon. */
	req.features = 0ULL;
	copy_error = copyout(&req, argument, sizeof(req));
	if (copy_error != 0) {
		/* Rolls back a new mount completely, or returns a taken-over mount to GONE. */
		if (is_takeover == 0)
			(void)mount_unmount_external(&userfs_fs_type, conn);
		userfs_connection_gone(conn);
		userfs_channel_finish_mount(file, NULL, 0ULL);
		mutex_unlock(&userfs_mounts_lock);
		userfs_connection_release(conn);
		(void)file_close(dir_file);
		return copy_error;
	}

	mutex_unlock(&userfs_mounts_lock);

	(void)file_close(dir_file);

	/* Succeeded: the mount is live and bound to this channel. */
	return 0;
}

/*
 * Updates filesystem capacity figures reported by statvfs(2) via USERFS_IOC_SPACE.
 */
int
userfs_ioctl_space(
	struct file *file,
	uintptr_t argument)
{
	struct userfs_connection *conn;
	struct userfs_space space;
	uint64_t generation;
	unsigned long irq;
	int dead;
	int error;

	/* Returns ENXIO before the channel has been mounted. */
	error = userfs_channel_snapshot(file, &conn, &generation);
	if (error != 0)
		return error;

	/* Returns ENODEV if superseded or no longer LIVE before touching user memory. */
	irq = spin_lock_irqsave(&conn->lock);

	dead = 0;
	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE)
		dead = 1;

	spin_unlock_irqrestore(&conn->lock, irq);

	if (dead != 0) {
		userfs_connection_release(conn);
		return ENODEV;
	}

	/* Copies and validates the capacity structure before locking conn->lock. */
	error = copyin(argument, &space, sizeof(space));
	if (error != 0) {
		userfs_connection_release(conn);
		return error;
	}

	error = userfs_check_space(&space);
	if (error != 0) {
		userfs_connection_release(conn);
		return error;
	}

	/* Stores the validated figures if this channel still owns the live connection. */
	irq = spin_lock_irqsave(&conn->lock);

	dead = 0;
	if (generation != conn->channel_generation ||
	    conn->state != USERFS_CONNECTION_LIVE)
		dead = 1;
	else
		conn->space = space;

	spin_unlock_irqrestore(&conn->lock, irq);

	userfs_connection_release(conn);
	if (dead != 0)
		return ENODEV;

	/* Succeeded: statvfs will report the updated figures. */
	return 0;
}

/*
 * Handles daemon channel close under userfs_mounts_lock, transitioning the
 * connection to GONE and attempting unmount if this channel owns the current
 * generation.
 */
void
userfs_mount_channel_close(
	struct userfs_connection *connection,
	uint64_t generation)
{
	int owner;

	/* Ignores a missing connection pointer. */
	if (connection == NULL)
		return;

	/* Serializes against takeover so only the active channel transitions GONE and unmounts. */
	mutex_lock(&userfs_mounts_lock);

	owner = userfs_connection_gone_generation(connection, generation);
	if (owner != 0)
		(void)mount_unmount_external(&userfs_fs_type, connection);

	mutex_unlock(&userfs_mounts_lock);
}

/* Populates a new VFS mount slot with the userfs root inode and list registration. */
static int
userfs_mount_fs(
	struct mount *mountp)
{
	struct userfs_connection *conn;
	struct inode *root;
	struct inode_time now;
	unsigned long irq;
	int full;
	int error;

	/* Refuses direct generic mounts that supply no connection object. */
	if (mountp == NULL || mountp->m_data == NULL)
		return EOPNOTSUPP;

	conn = (struct userfs_connection *)mountp->m_data;

	/* Allocates the synthetic root directory inode (node 1, mode 0700). */
	root = NULL;
	error = inode_alloc(mountp, &root);
	if (error != 0)
		return error;

	clock_realtime(&now.tv_sec, &now.tv_nsec);
	root->i_type = INODE_DIR;
	inode_set_number(root, USERFS_ROOT_NODE);
	root->i_op = &userfs_inode_ops;
	root->i_fop = &userfs_dir_file_ops;
	root->i_linkcount = 2U;
	root->i_mode = S_IFDIR | 0700U;
	root->i_uid = conn->owner_uid;
	root->i_gid = conn->owner_gid;
	root->i_atime = now;
	root->i_mtime = now;
	root->i_ctime = now;
	root->i_flags = INODE_ROOT | INODE_NOCACHE_CHILDREN;

	/* Records mount ownership and source label for unmount permission and mount(8). */
	kern_memset(mountp->m_label, 0, sizeof(mountp->m_label));
	kern_strncpy(mountp->m_label, conn->label, sizeof(mountp->m_label) - 1U);
	mountp->m_label[sizeof(mountp->m_label) - 1U] = '\0';
	mountp->m_owner_uid = conn->owner_uid;
	mountp->m_owner_set = 1U;

	/* Retains a mount reference on conn and adds it to the active connection list. */
	userfs_connection_ref(conn);
	full = 0;
	irq = spin_lock_irqsave(&userfs_list_lock);

	if (userfs_conn_count >= USERFS_MOUNT_MAX) {
		full = 1;
	} else {
		conn->list_next = userfs_conn_list;
		userfs_conn_list = conn;
		conn->listed = 1U;
		userfs_conn_count++;
	}

	spin_unlock_irqrestore(&userfs_list_lock, irq);

	if (full != 0) {
		userfs_connection_release(conn);
		inode_release(root);
		return ENOSPC;
	}

	mountp->m_root = root;

	/* Succeeded: root inode and connection tracking are active. */
	return 0;
}

/* Allows unmount preparation without waiting for the daemon. */
static int
userfs_prepare_unmount(
	struct mount *mountp)
{
	(void)mountp;

	/* Userfs never blocks unmount in prepare_unmount. */
	return 0;
}

/* Detaches the mount from the connection list without taking userfs_mounts_lock. */
static void
userfs_unmount(
	struct mount *mountp)
{
	struct userfs_connection *conn;
	struct userfs_connection **link;
	unsigned long irq;

	/* Ignores a missing mount or a mount without an attached connection. */
	if (mountp == NULL || mountp->m_data == NULL)
		return;

	conn = (struct userfs_connection *)mountp->m_data;

	/* Transitions LIVE to UNMOUNTED so pending RELEASE notices remain readable via RECEIVE. */
	userfs_connection_unmount(conn);

	/* Removes conn from the active list under userfs_list_lock alone. */
	irq = spin_lock_irqsave(&userfs_list_lock);

	if (conn->listed != 0U) {
		for (link = &userfs_conn_list;
		     *link != NULL;
		     link = &(*link)->list_next) {
			if (*link == conn) {
				*link = conn->list_next;
				conn->list_next = NULL;
				conn->listed = 0U;
				userfs_conn_count--;
				break;
			}
		}
	}

	spin_unlock_irqrestore(&userfs_list_lock, irq);

	mountp->m_data = NULL;
	userfs_connection_release(conn);
}

/* Transitions the connection to GONE on forced unmount before unmount_owned runs. */
static void
userfs_stop(
	struct mount *mountp,
	const char *reason,
	int error)
{
	(void)reason;
	(void)error;

	/* Tears down daemon communication immediately so queued requests return EIO. */
	if (mountp != NULL && mountp->m_data != NULL)
		userfs_connection_gone((struct userfs_connection *)mountp->m_data);
}

/* Reports filesystem capacity from SPACE, or USERFS_UNIT with zero counts if unset. */
static int
userfs_statvfs(
	struct mount *mountp,
	struct statvfs *result)
{
	struct userfs_connection *conn;
	struct userfs_space space;
	unsigned long irq;

	/* Rejects missing operands or an unattached mount. */
	if (mountp == NULL || result == NULL || mountp->m_data == NULL)
		return EINVAL;

	conn = (struct userfs_connection *)mountp->m_data;

	/* Samples the capacity figures under conn->lock regardless of daemon state. */
	irq = spin_lock_irqsave(&conn->lock);

	space = conn->space;

	spin_unlock_irqrestore(&conn->lock, irq);

	/* Defaults block sizes to USERFS_UNIT so df(1) never fails with EIO before SPACE. */
	if (space.block_size == 0ULL) {
		result->f_bsize = USERFS_UNIT;
		result->f_frsize = USERFS_UNIT;
		result->f_blocks = 0;
		result->f_bfree = 0;
		result->f_bavail = 0;
		result->f_files = 0;
		result->f_ffree = 0;
		result->f_favail = 0;
	} else {
		result->f_bsize = space.block_size;
		result->f_frsize = space.block_size;
		result->f_blocks = (fsblkcnt_t)space.blocks;
		result->f_bfree = (fsblkcnt_t)space.blocks_free;
		result->f_bavail = (fsblkcnt_t)space.blocks_free;
		result->f_files = (fsfilcnt_t)space.nodes;
		result->f_ffree = (fsfilcnt_t)space.nodes_free;
		result->f_favail = (fsfilcnt_t)space.nodes_free;
	}

	result->f_namemax = USERFS_NAME_MAX;

	/* Succeeded: capacity figures filled. */
	return 0;
}

/* Restricts entry into and access within a userfs mount to its mounting euid. */
static int
userfs_access(
	const struct inode *inode,
	const struct ucred *cred,
	int requested)
{
	struct userfs_connection *conn;

	(void)requested;

	/* Refuses access when credential or connection metadata is unavailable. */
	if (inode == NULL || cred == NULL || inode->i_mount == NULL)
		return EACCES;

	conn = (struct userfs_connection *)inode->i_mount->m_data;
	if (conn == NULL)
		return EACCES;

	/* Refuses every effective user other than the owner, including root. */
	if (cred->euid != conn->owner_uid)
		return EACCES;

	/* Succeeded: owner matches; generic mode checks proceed. */
	return 0;
}

/* Answers stat(2) for the synthetic root inode without contacting the daemon. */
static int
userfs_getattr(
	struct inode *inode,
	struct stat *status)
{
	/* Rejects missing operands. */
	if (inode == NULL || status == NULL)
		return EINVAL;

	/* Non-root nodes are not implemented in this mount-only stage. */
	if ((inode->i_flags & INODE_ROOT) == 0U &&
	    inode->i_ino != USERFS_ROOT_NODE)
		return EOPNOTSUPP;

	/* Populates root attributes directly from the mount's immutable root inode. */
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
	status->st_mtime = inode->i_mtime.tv_sec;
	status->st_ctime = inode->i_ctime.tv_sec;
	status->st_atim.tv_nsec = inode->i_atime.tv_nsec;
	status->st_mtim.tv_nsec = inode->i_mtime.tv_nsec;
	status->st_ctim.tv_nsec = inode->i_ctime.tv_nsec;
	status->st_blksize = 512;
	status->st_blocks = 0;

	/* Succeeded: root attributes filled without waiting on the daemon. */
	return 0;
}

/* Converts UAPI mount flags into kernel VFS mount flags, always enforcing MOUNT_NOSUID. */
static int
userfs_mount_flags_from_req(
	uint32_t req_flags)
{
	unsigned flags;

	flags = MOUNT_NOSUID;
	if ((req_flags & USERFS_MOUNT_READONLY) != 0U)
		flags |= MOUNT_READ_ONLY;
	if ((req_flags & USERFS_MOUNT_NOEXEC) != 0U)
		flags |= MOUNT_NOEXEC;

	/* Reports the combined VFS mount flags. */
	return (int)flags;
}

/* Unmounts idle GONE connections so their quota and global slots become available. */
static void
userfs_reap_gone_mounts(
	void)
{
	struct userfs_connection *snapshot[USERFS_MOUNT_MAX];
	struct userfs_connection *conn;
	unsigned count;
	unsigned index;
	unsigned long irq;
	int is_gone;

	/* Snapshots references under userfs_list_lock before inspecting conn->lock unlocked. */
	count = 0U;
	irq = spin_lock_irqsave(&userfs_list_lock);

	for (conn = userfs_conn_list;
	     conn != NULL && count < USERFS_MOUNT_MAX;
	     conn = conn->list_next) {
		userfs_connection_ref(conn);
		snapshot[count++] = conn;
	}

	spin_unlock_irqrestore(&userfs_list_lock, irq);

	/* Checks each connection under conn->lock and unmounts GONE ones once. */
	for (index = 0U; index < count; index++) {
		conn = snapshot[index];
		irq = spin_lock_irqsave(&conn->lock);

		is_gone = 0;
		if (conn->state == USERFS_CONNECTION_GONE)
			is_gone = 1;

		spin_unlock_irqrestore(&conn->lock, irq);

		if (is_gone != 0)
			(void)mount_unmount_external(&userfs_fs_type, conn);
		userfs_connection_release(conn);
	}
}

/* Verifies per-user and global mount limits under userfs_list_lock. */
static int
userfs_check_limits(
	const struct ucred *cred)
{
	struct userfs_connection *conn;
	unsigned user_count;
	unsigned total_count;
	unsigned long irq;
	int is_root;

	is_root = cred_is_superuser(cred);

	/* Counts the caller's mounts and the global userfs mount total atomically. */
	irq = spin_lock_irqsave(&userfs_list_lock);

	user_count = 0U;
	for (conn = userfs_conn_list; conn != NULL; conn = conn->list_next) {
		if (conn->owner_uid == cred->euid)
			user_count++;
	}
	total_count = userfs_conn_count;

	spin_unlock_irqrestore(&userfs_list_lock, irq);

	/* Non-root callers are capped at 4 userfs mounts. */
	if (is_root == 0 && user_count >= USERFS_USER_MOUNT_MAX)
		return EDQUOT;

	/* All callers share the global cap of MOUNT_MAX / 4 userfs mounts. */
	if (total_count >= USERFS_MOUNT_MAX)
		return ENOSPC;

	/* Succeeded: quota and global mount capacity are available. */
	return 0;
}

/* Takes over an idle GONE userfs mount onto a newly opened daemon channel. */
static int
userfs_mount_takeover(
	struct file *channel_file,
	struct inode *dir_inode,
	const struct userfs_mount *req,
	const struct ucred *cred,
	struct userfs_connection **conn_out)
{
	struct userfs_connection *conn;
	struct thread *thread;
	struct process *proc;
	uint64_t new_gen;
	unsigned long irq;
	int mount_flags;
	int busy;
	int error;

	/* Resolves the existing connection attached to the userfs root mount. */
	conn = (struct userfs_connection *)dir_inode->i_mount->m_data;
	if (conn == NULL)
		return EINVAL;

	/* Only the exact mounting euid may take over, never another user or root. */
	if (cred->euid != conn->owner_uid)
		return EPERM;

	thread = curthread;
	proc = NULL;
	if (thread != NULL)
		proc = thread->proc;

	/* Transitions GONE -> LIVE only when no open content or pending RELEASE remains. */
	busy = 0;
	new_gen = 0ULL;
	irq = spin_lock_irqsave(&conn->lock);

	if (conn->state != USERFS_CONNECTION_GONE || conn->contents != 0U) {
		busy = 1;
	} else {
		conn->channel_generation++;
		new_gen = conn->channel_generation;
		conn->state = USERFS_CONNECTION_LIVE;
		conn->daemon = proc;
		if (proc != NULL)
			conn->daemon_generation = proc->generation;
		else
			conn->daemon_generation = 0ULL;
		conn->change_sequence++;
		kern_memset(&conn->space, 0, sizeof(conn->space));
		conn->flags = req->flags;
		kern_memset(conn->label, 0, sizeof(conn->label));
		kern_strncpy(conn->label, req->name, sizeof(conn->label) - 1U);
		userfs_connection_ref(conn);
	}

	spin_unlock_irqrestore(&conn->lock, irq);

	if (busy != 0)
		return EBUSY;

	/* Binds the new channel to the incremented generation and updates mount metadata. */
	userfs_channel_finish_mount(channel_file, conn, new_gen);
	mount_flags = userfs_mount_flags_from_req(req->flags);
	error = mount_external_update(&userfs_fs_type, conn, mount_flags, req->name);
	if (error != 0) {
		userfs_connection_gone(conn);
		userfs_channel_finish_mount(channel_file, NULL, 0ULL);
		userfs_connection_release(conn);
		return error;
	}

	*conn_out = conn;

	/* Succeeded: new daemon channel owns the taken-over mount. */
	return 0;
}

/* Validates ownership, reaps stale GONE mounts, checks limits and creates a new mount. */
static int
userfs_mount_new(
	struct file *channel_file,
	const struct path *dir_path,
	const struct userfs_mount *req,
	const struct ucred *cred,
	struct userfs_connection **conn_out)
{
	struct userfs_connection *conn;
	struct mount *mountp;
	int mount_flags;
	int error;

	/* Refuses external mounts and mount roots before checking limits or mounting. */
	if (dir_path->p_mount == NULL ||
	    dir_path->p_mount->m_type == NULL ||
	    (dir_path->p_mount->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return EOPNOTSUPP;
	if (dir_path->p_inode->i_mount == NULL ||
	    dir_path->p_inode->i_mount->m_type == NULL ||
	    (dir_path->p_inode->i_mount->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return EOPNOTSUPP;
	if (dir_path->p_inode == dir_path->p_mount->m_root)
		return EOPNOTSUPP;

	/* Non-root callers only need to own the directory inode; mode X_OK/W_OK is not required. */
	if (cred_is_superuser(cred) == 0 && cred->euid != dir_path->p_inode->i_uid)
		return EPERM;

	/* Reclaims idle GONE mounts first, then enforces per-user and global limits. */
	userfs_reap_gone_mounts();
	error = userfs_check_limits(cred);
	if (error != 0)
		return error;

	/* Allocates the connection with the channel's initial reference. */
	conn = NULL;
	error = userfs_connection_create(cred->euid, cred->egid, req->flags, &conn);
	if (error != 0)
		return error;

	kern_memset(conn->label, 0, sizeof(conn->label));
	kern_strncpy(conn->label, req->name, sizeof(conn->label) - 1U);

	/* Mounts the external filesystem, which takes a second reference for the mount. */
	mount_flags = userfs_mount_flags_from_req(req->flags);
	mountp = NULL;
	error = mount_external(dir_path, "userfs", mount_flags, conn, &mountp);
	if (error != 0) {
		userfs_connection_release(conn);
		return error;
	}

	userfs_channel_finish_mount(channel_file, conn, 1ULL);
	*conn_out = conn;

	/* Succeeded: new userfs mount is live. */
	return 0;
}
