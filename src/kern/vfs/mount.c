/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mount namespace.
 *
 * Mounts live in a fixed table and form a tree under the root mount,
 * each covering a directory inode of its parent.  Filesystem types are
 * registered by name and probed in order for "auto" mounts.  Private
 * mounts stay outside the tree for boot-time inspection, and bind
 * mounts re-expose an inode of another mount under a new path.
 *
 * The unmount of a volume that stopped taking writes fails once, to say so,
 * and the next one goes on.  Each of them writes what the volume left in the
 * buffer cache, and what the disk does not take is discarded with the mount.
 */

#include "kern/mount.h"
#include "kern/cred.h"
#include "kern/vfs.h"
#include "kern/clock.h"
#include "kern/sched.h"
#include "kern/thread.h"
#include "kern/writeback.h"
#include "kern/buf.h"
#include "kern/readahead.h"
#include "kern/backing-claim.h"
#include "kern/file.h"
#include "kern/inode.h"
#include "kern/namecache.h"
#include "kern/namei.h"
#include "kern/path-buffer.h"
#include "kern/vm-object.h"
#include "kern/klog.h"
#include "kern/shutdown-limit.h"
#include "kern/slow-report.h"
#include "kern/system-event.h"
#include <hal/hal.h>
#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <uapi/statvfs.h>
#include <uapi/blkid.h>
#include <uapi/quota.h>
#include <uapi/snapshot.h>
#include <uapi/mountinfo.h>

/* The high bit marks a device number the kernel made up for a mount without a disk. */
#define MOUNT_DEVICE_SYNTHETIC 0x80000000U
#define FILESYSTEM_MAX 8U

/* How often kern_root_wait() looks at the root while it waits, in milliseconds. */
#define ROOT_WAIT_POLL_MS 10U

/* How many times mount_external() retries a concurrent-rename EAGAIN before EBUSY. */
#define MOUNT_EXTERNAL_EAGAIN_RETRIES 8U

/*
 * How long a mount's sync takes, in milliseconds, before it is named in the
 * log.  A sync is normally quick; one this long is worth knowing about
 * whether it went on to succeed or not.
 */
#define MOUNT_SLOW_SYNC_MS 10000ULL

#define MOUNT_BIND_INTERNAL 0x00000001U
/*
 * A private mount that a mount of its own disk may show instead of
 * refusing (the kernel's boot filesystems, see mount_adopt_private()).
 */
#define MOUNT_ADOPTABLE_INTERNAL 0x00000004U
#define MOUNT_HIGH __attribute__((section(".hightext")))
#ifdef KERN_STORAGE_HOST_TEST
#undef MOUNT_HIGH
#define MOUNT_HIGH
#endif

struct mount_io_boundary {
	struct writeback_unmount writeback;
	struct readahead_boundary readahead;
};

/* What an unmount knows of the lines its volume left unwritten. */
struct unmount_left {
	/* What the last writes and the discard met. */
	struct buf_left buf;

	/* The last writes were tried. */
	int written;
};

extern int readahead_boundary_begin(struct readahead_boundary *, struct mount *) __attribute__((weak));
extern void readahead_boundary_end(struct readahead_boundary *) __attribute__((weak));
extern int writeback_unmount_begin(struct mount *, struct writeback_unmount *) __attribute__((weak));
extern int writeback_unmount_begin_revoked(struct mount *, struct writeback_unmount *) __attribute__((weak));
extern void writeback_unmount_finish(struct writeback_unmount *, int) __attribute__((weak));
extern int writeback_mount_set(struct mount *, int) __attribute__((weak));

extern unsigned vm_object_cache_drain(struct mount *) __attribute__((weak));
extern int vm_object_sync_mount_buffer(struct mount *, void *, size_t) __attribute__((weak));
extern int vm_object_writeback_mount(struct mount *, void *, size_t) __attribute__((weak));
extern int vm_object_discard_mount_refs(struct mount *, struct inode *, unsigned *) __attribute__((weak));
extern int vm_object_discard_mount(struct mount *, uint64_t *) __attribute__((weak));

/* The block cache, which a kernel without a disk leaves out. */
extern int buf_sync(struct disk *) __attribute__((weak));
extern int buf_write_unjournaled(struct disk *) __attribute__((weak));
extern void buf_write_left(struct disk *, uint64_t, struct buf_left *) __attribute__((weak));
extern int buf_discard_dirty(struct disk *, struct buf_left *) __attribute__((weak));

extern void io_error_record(struct io_error_state *, int) __attribute__((weak));
extern void io_error_snapshot(struct io_error_state *, struct io_error_snapshot *) __attribute__((weak));
extern int io_error_observe(const struct io_error_snapshot *, volatile uint64_t *) __attribute__((weak));
extern int io_error_passes(int) __attribute__((weak));

/* The system's events, which a kernel without /dev/system leaves out. */
extern void kern_system_event_post(uint32_t, uint32_t, int32_t, const char *, const char *) __attribute__((weak));

static struct mount mounts[MOUNT_MAX] __attribute__((section(".vfs_bss")));
static uint8_t mount_used[MOUNT_MAX] __attribute__((section(".vfs_bss")));
static struct mount *mount_head;
static struct mount *root_mount;
static const struct filesystem_type *filesystems[FILESYSTEM_MAX]
	__attribute__((section(".vfs_bss")));
static unsigned filesystem_count;

/* Ready before the first device thread, which may ask for the root before mount_reset() ran. */
static struct spinlock namespace_lock = {
	{ 0 }, LOCK_RANK_NAMESPACE, "mount namespace", 0, 0
};

static struct mutex namespace_transaction;

static int mount_io_quiesce(struct mount *mountp, struct mount_io_boundary *boundary);
static int mount_io_quiesce_mode(struct mount *, struct mount_io_boundary *, int);
static void mount_io_finish(struct mount_io_boundary *boundary, int committed);
static struct mount * mount_alloc(void);
static void mount_free(struct mount *mountp);
static int identity_text_zero(const char *text, size_t capacity);
static int identity_text_valid(const char *text, size_t capacity, uint32_t flags, uint32_t field_flag);
static int filesystem_identity_valid(const struct block_identity *identity);
static const struct filesystem_type * find_type(const char *name, struct disk *disk, int *probe_error);
static int mount_filesystem_on_disk(struct mount *mountp, const char *type_name, struct disk *disk, int flags, void *data);
static int mount_disk_reserve(struct mount *mountp, struct disk *disk, unsigned flags);
static void mount_disk_unreserve(struct mount *mountp);
static int disk_shares_blocks(struct disk *left, struct disk *right);
static int disk_leaf_extent(struct disk *disk, struct disk **leaf, uint64_t *first, uint64_t *last);
static int mount_filesystem(struct mount *mountp, const char *type_name, int flags, void *data);
static int valid_component(const char *name);
static void link_child(struct mount *parent, struct mount *child);
static void link_global(struct mount *mountp);
static int set_mount_path(struct mount *mountp, const struct path *directory, const char *name);
static MOUNT_HIGH int valid_private_path(const char *path);
static void mount_info_private_source(struct kern_mount_info *info, const struct mount *source);
static struct mount *mount_sync_target(struct mount *mountp);
static int mount_sync_every(int final);
static int mount_media_status(struct mount *mountp);
static void mount_order_by_failure(struct mount **snapshot, unsigned count);
static int mount_failed_before(struct mount *mountp);
static void mount_leave_behind(struct mount *mountp, int medium_gone);
static int mount_adopt_private(const char *type_name, int flags, void *data, const struct path *parent, const char *name);
static void unlink_child(struct mount *mountp);
static int prepare_filesystem_destroy(struct mount *mountp, unsigned expected_refs, struct unmount_left *left);
static void finalize_filesystem_destroy(struct mount *mountp, struct unmount_left *left);
static int sync_pages(struct mount *mountp);
static int unmount_failed(struct mount *mountp, int error);
static int unmount_tell(struct mount *mountp);
static int write_left(struct mount *mountp, struct disk *disk, struct unmount_left *left);
static int write_last(struct mount *mountp, struct unmount_left *left);
static void discard_left(struct mount *mountp, struct disk *disk, struct unmount_left *left, const char *why);
static void detach_mount(struct mount *mountp);
static void mount_writeback_default(struct mount *mountp);
static int reserve_mount(struct mount *mountp, const struct path *directory, const char *name, const struct inode *expected);
static int mount_at_target(const char *type_name, const struct path *directory, const char *name, int flags, void *data, struct mount **result, const struct inode *expected);
static int unmount_owned(struct mount *mountp);
static int unmount_revoked_owned(struct mount *mountp);
static int same_inode(const struct inode *left, const struct inode *right);
static void unlink_global(struct mount *mountp);
static int namespace_gate_join(void);
static void namespace_gate_leave(void);
static int mount_is_external(const struct mount *mountp);

/*
 * Enters a mount's VFS namespace transaction.
 */
void
mount_vfs_transaction_enter(
	struct mount *mountp)
{
	/* An external mount carries no namespace transaction gate. */
	if (mountp != NULL && mountp->m_vfs_transaction_lock != NULL)
		mutex_lock(mountp->m_vfs_transaction_lock);
}

/*
 * Leaves a mount's VFS namespace transaction.
 */
void
mount_vfs_transaction_leave(
	struct mount *mountp)
{
	/* An external mount carries no namespace transaction gate. */
	if (mountp != NULL && mountp->m_vfs_transaction_lock != NULL)
		mutex_unlock(mountp->m_vfs_transaction_lock);
}

/*
 * Reports whether the calling thread holds the shared namespace transaction gate.
 */
int
mount_namespace_gate_owned(
	void)
{
	int owned;

	/* Queries ownership of the shared namespace transaction mutex directly. */
	owned = mutex_owned(&namespace_transaction);
	if (owned != 0)
		return 1;

	/* Reports that the gate is not held by the caller. */
	return 0;
}

/*
 * Clears a path.
 */
void
path_init(
	struct path *path)
{
	if (path != NULL)
		kern_memset(path, 0, sizeof(*path));
}

/*
 * Sets a path to a mount and inode, taking references to both.
 */
void
path_set(
	struct path *path,
	struct mount *mountp,
	struct inode *inode)
{
	/* Ignores a missing path. */
	if (path == NULL)
		return;

	/* Stores and references the pair. */
	path->p_mount = mountp;
	path->p_inode = inode;
	if (mountp != NULL)
		mount_ref(mountp);
	if (inode != NULL)
		inode_ref(inode);
}

/*
 * Takes another reference to a path's mount and inode.
 */
void
path_ref(
	struct path *path)
{
	if (path != NULL)
		path_set(path, path->p_mount, path->p_inode);
}

/*
 * Drops a path's references and clears it.
 */
void
path_release(
	struct path *path)
{
	/* Ignores a missing path. */
	if (path == NULL)
		return;

	/* Drops the references and clears the pair. */
	if (path->p_inode != NULL)
		inode_release(path->p_inode);
	if (path->p_mount != NULL)
		mount_release(path->p_mount);
	path_init(path);
}

/*
 * Tests whether two paths name the same mount and inode.
 */
int
path_equal(
	const struct path *left,
	const struct path *right)
{
	if (left == NULL || right == NULL)
		return 0;
	if (left->p_mount != right->p_mount)
		return 0;
	if (left->p_inode == right->p_inode)
		return 1;
	if (same_inode(left->p_inode, right->p_inode))
		return 1;

	/* Reports distinct namespace paths. */
	return 0;
}

/*
 * Registers a filesystem type by name.
 */
int
filesystem_register(
	const struct filesystem_type *type)
{
	unsigned long irq;
	unsigned i;

	/* Rejects a type without a name or mount routine. */
	if (type == NULL || type->fs_name == NULL || type->mount == NULL)
		return EINVAL;

	/* The name must be new and the registry not full. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (i = 0; i < filesystem_count; i++) {
		if (!kern_strcmp(filesystems[i]->fs_name, type->fs_name)) {
			spin_unlock_irqrestore(&namespace_lock, irq);
			return EEXIST;
		}
	}

	if (filesystem_count >= FILESYSTEM_MAX) {
		spin_unlock_irqrestore(&namespace_lock, irq);
		return ENOSPC;
	}

	filesystems[filesystem_count++] = type;

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports the registered type. */
	return 0;
}

/*
 * Identifies the filesystem on a disk.
 *
 * Every registered type that can identify is asked; exactly one must
 * claim the disk with a well-formed identity.
 */
int
filesystem_identify(
	struct disk *disk,
	struct block_identity *identity)
{
	const struct filesystem_type *snapshot[FILESYSTEM_MAX];
	struct block_identity candidate;
	struct block_identity match;
	unsigned snapshot_count;
	unsigned match_count;
	unsigned long irq;
	unsigned index;
	int saved_error;
	const struct filesystem_type *type;
	int error;

	snapshot_count = 0;
	match_count = 0;
	saved_error = EOPNOTSUPP;

	/* Rejects a missing identity or disk. */
	if (identity == NULL)
		return EINVAL;
	kern_memset(identity, 0, sizeof(*identity));
	if (disk == NULL)
		return EINVAL;

	/* Identity callbacks perform I/O, so only snapshot the registry locked. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (index = 0; index < filesystem_count; index++) {
		type = filesystems[index];
		if ((type->fs_flags & FILESYSTEM_NODEV) != 0 ||
		    type->identify == NULL)
			continue;
		snapshot[snapshot_count++] = type;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Asks each type, keeping the first real error and refusing two claims. */
	for (index = 0; index < snapshot_count; index++) {
		kern_memset(&candidate, 0, sizeof(candidate));
		error = snapshot[index]->identify(disk, &candidate);
		if (error == EOPNOTSUPP)
			continue;
		if (error == 0 && !filesystem_identity_valid(&candidate))
			error = EINVAL;
		if (error != 0) {
			if (saved_error == EOPNOTSUPP)
				saved_error = error;
			continue;
		}

		if (match_count != 0)
			return EEXIST;
		match_count++;
		match = candidate;
	}

	/* Reports the single claim, or the first error. */
	if (match_count == 0)
		return saved_error;
	*identity = match;
	return 0;
}

/*
 * Empties the mount namespace and the caches over it.
 *
 * Device threads may be looking for the root meanwhile, so the namespace lock
 * is not initialized here.
 */
void
mount_reset(
	void)
{
	namecache_reset();
	inode_cache_reset();
	(void)mutex_init(&namespace_transaction, LOCK_RANK_VFS_TRANSACTION,
	    "VFS namespace transaction");
	kern_memset(mounts, 0, sizeof(mounts));
	kern_memset(mount_used, 0, sizeof(mount_used));
	kern_memset(filesystems, 0, sizeof(filesystems));
	mount_head = NULL;
	root_mount = NULL;
	filesystem_count = 0;
}

/*
 * Tests whether a writable live mount overlaps a disk's blocks.
 */
int
mount_disk_writable_busy(
	struct disk *disk)
{
	struct disk *leaf;
	struct disk *last_leaf;
	struct disk *candidate_leaf;
	struct disk *candidate_last_leaf;
	uint64_t first;
	uint64_t last;
	uint64_t candidate_first;
	uint64_t candidate_last;
	struct mount *mountp;
	unsigned index;
	unsigned long irq;
	int busy;

	busy = 0;

	/* The disk must map onto one leaf. */
	if (disk == NULL || disk->d_block_count == 0)
		return EINVAL;
	if (disk_resolve_range(disk, 0, 1, &leaf, &first) != 0)
		return EINVAL;
	if (disk_resolve_range(disk, disk->d_block_count - 1U, 1, &last_leaf,
	    &last) != 0)
		return EINVAL;
	if (leaf != last_leaf)
		return EINVAL;

	/* Compares against every writable live mount on the same leaf. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (index = 0; index < MOUNT_MAX; index++) {
		if (!mount_used[index])
			continue;
		mountp = &mounts[index];
		if (mountp->m_state != MOUNT_STATE_LIVE ||
		    mountp->m_disk == NULL ||
		    (mountp->m_flags & MOUNT_READ_ONLY) != 0 ||
		    mountp->m_disk->d_block_count == 0)
			continue;
		if (disk_resolve_range(mountp->m_disk, 0, 1, &candidate_leaf,
		    &candidate_first) != 0)
			continue;
		if (disk_resolve_range(mountp->m_disk,
		    mountp->m_disk->d_block_count - 1U, 1,
		    &candidate_last_leaf, &candidate_last) != 0)
			continue;
		if (candidate_leaf != candidate_last_leaf)
			continue;
		if (candidate_leaf == leaf &&
		    candidate_first <= last &&
		    first <= candidate_last) {
			busy = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports an overlap as busy. */
	if (busy)
		return EBUSY;
	return 0;
}

/*
 * Asks whether a volume is mounted from the same device as a disk, be it the
 * device or a partition, and whether the medium is still there or not.
 */
int
mount_on_device(
	struct disk *disk)
{
	struct disk *device;
	struct disk *other;
	unsigned index;
	unsigned long irq;
	int found;

	/* Finds the whole device. */
	device = disk;
	while (device->d_parent != NULL)
		device = device->d_parent;

	/* Looks for a mount of it. */
	found = 0;
	irq = spin_lock_irqsave(&namespace_lock);

	for (index = 0; index < MOUNT_MAX && !found; index++) {
		if (!mount_used[index])
			continue;
		other = mounts[index].m_disk;
		while (other != NULL && other->d_parent != NULL)
			other = other->d_parent;
		if (other == device)
			found = 1;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports whether there is one. */
	return found;
}

/*
 * Takes a reference to a mount.
 */
void
mount_ref(
	struct mount *mountp)
{
	if (mountp != NULL)
		refcount_get(&mountp->m_refs);
}

/*
 * Drops a reference to a mount; the table slot outlives the last one.
 */
void
mount_release(
	struct mount *mountp)
{
	if (mountp != NULL)
		(void)refcount_put_not_last(&mountp->m_refs);
}

/*
 * Mounts a filesystem as the root of the namespace.
 */
int
mount_root_create(
	const char *type_name,
	int flags,
	void *data,
	struct mount **result)
{
	struct mount *mountp;
	unsigned long irq;
	int error;
	int entered;

	/* Rejects an absent filesystem type before allocating a root slot. */
	if (type_name == NULL)
		return EINVAL;
	mountp = mount_alloc();
	if (mountp == NULL)
		return ENOSPC;
	entered = namespace_gate_join();
	irq = spin_lock_irqsave(&namespace_lock);

	if (root_mount != NULL)
		error = EBUSY;
	else
		error = 0;

	/* Reserves the root slot before filesystem I/O releases the gate. */
	if (error == 0)
		root_mount = mountp;

	spin_unlock_irqrestore(&namespace_lock, irq);

	if (entered)
		namespace_gate_leave();
	if (error != 0) {
		mount_free(mountp);
		return error;
	}

	kern_strcpy(mountp->m_path, "/");
	error = mount_filesystem(mountp, type_name, flags, data);
	entered = namespace_gate_join();
	irq = spin_lock_irqsave(&namespace_lock);

	if (error != 0) {
		root_mount = NULL;
		spin_unlock_irqrestore(&namespace_lock, irq);
		if (entered)
			namespace_gate_leave();
		mount_free(mountp);
		return error;
	}

	/* Publishes the prepared root while the reservation remains owned. */
	mount_head = mountp;
	mountp->m_state = MOUNT_STATE_LIVE;

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Gives the reservation back while nothing can take the mount and its slot away. */
	backing_mutation_end(&mountp->m_backing_guard);
	if (entered)
		namespace_gate_leave();

	/* Starts the delayed write-back the file system asks for by default. */
	mount_writeback_default(mountp);

	if (result != NULL)
		*result = mountp;

	/* Reports the mounted root. */
	return 0;
}

/*
 * Takes a reference to the live root mount, or reports none.
 */
struct mount *
mount_root_get_ref(
	void)
{
	unsigned long irq;
	struct mount *mountp;

	irq = spin_lock_irqsave(&namespace_lock);

	/* Only a live root can be referenced. */
	mountp = root_mount;
	if (mountp != NULL && mountp->m_state == MOUNT_STATE_LIVE)
		mount_ref(mountp);
	else
		mountp = NULL;

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports the referenced root, or NULL. */
	return mountp;
}

/*
 * Reports whether the root file system is mounted and live.
 */
int
kern_root_mounted(void)
{
	struct mount *root;

	/* Takes a reference to the live root, if there is one. */
	root = mount_root_get_ref();
	if (root == NULL)
		return 0;

	/* Gives the reference back at once; only the fact is wanted. */
	mount_release(root);

	/* Succeeded: the root is mounted. */
	return 1;
}

/*
 * Waits until the root file system is mounted, or the deadline passes.
 *
 * The root is looked at once, then every ROOT_WAIT_POLL_MS until it is
 * live or the deadline is reached, never sleeping past the deadline.
 */
int
kern_root_wait(
	uint64_t deadline)
{
	struct thread *thread;
	uint64_t now;
	uint64_t wake;

	for (;;) {
		/* Stops as soon as the kernel has a live root. */
		if (kern_root_mounted())
			return 0;

		/* A deadline that has come, or is zero, ends the wait after this one look. */
		now = clock_ticks();
		if ((int64_t)(now - deadline) >= 0)
			return ETIMEDOUT;

		/* The idle thread, or a boot with no thread, must not sleep, so it looks once. */
		thread = thread_current();
		if (thread == NULL || (thread->flags & THREAD_FLAG_IDLE) != 0U)
			return ETIMEDOUT;

		/* Sleeps one step, or less when the deadline comes first. */
		wake = now + kern_ms_to_ticks(ROOT_WAIT_POLL_MS);
		if ((int64_t)(wake - deadline) > 0)
			wake = deadline;
		sched_sleep(wake);
	}
}

/*
 * Mounts a filesystem on a named entry of a directory.
 */
int
mount_at(
	const char *type_name,
	const struct path *directory,
	const char *name,
	int flags,
	void *data,
	struct mount **result)
{
	int error;

	/* Bootstrap mounts may create a namespace attachment without a covered inode. */
	error = mount_at_target(type_name, directory, name, flags, data, result, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the requested bootstrap attachment is published. */
	return 0;
}

/*
 * Binds an inode of one mount under a name in a directory.
 */
int
mount_bind_at(
	const struct path *source,
	const struct path *directory,
	const char *name,
	struct mount **result)
{
	struct mount *mountp;
	unsigned long irq;
	int external;
	int error;
	int entered;

	/* Rejects a missing source, a non-directory target, or an unusable name. */
	if (source == NULL ||
	    source->p_mount == NULL ||
	    source->p_inode == NULL ||
	    directory == NULL ||
	    directory->p_mount == NULL ||
	    directory->p_inode == NULL ||
	    directory->p_inode->i_type != INODE_DIR ||
	    !valid_component(name))
		return EINVAL;

	/* Refuses binding from or onto an external filesystem before taking the gate. */
	external = mount_is_external(source->p_mount);
	if (external)
		return EOPNOTSUPP;
	external = mount_is_external(source->p_inode->i_mount);
	if (external)
		return EOPNOTSUPP;
	external = mount_is_external(directory->p_mount);
	if (external)
		return EOPNOTSUPP;
	external = mount_is_external(directory->p_inode->i_mount);
	if (external)
		return EOPNOTSUPP;

	/* Fills a slot that shares the source mount's type, flags, and transaction lock. */
	mountp = mount_alloc();
	if (mountp == NULL)
		return ENOSPC;
	entered = namespace_gate_join();
	irq = spin_lock_irqsave(&namespace_lock);

	error = source->p_mount->m_state == MOUNT_STATE_LIVE ? 0 : EBUSY;

	spin_unlock_irqrestore(&namespace_lock, irq);

	if (error == 0 && (source->p_inode->i_flags & INODE_DEAD) != 0)
		error = ENOENT;
	if (error == 0)
		error = reserve_mount(mountp, directory, name, NULL);
	if (error != 0)
		goto fail;
	mountp->m_bind_source = source->p_mount;
	mount_ref(mountp->m_bind_source);
	mountp->m_internal_flags = MOUNT_BIND_INTERNAL;
	mountp->m_flags = source->p_mount->m_flags;
	mountp->m_type = source->p_inode->i_mount->m_type;
	mountp->m_root = source->p_inode;
	inode_ref(mountp->m_root);

	/* Publishes it in the tree. */
	irq = spin_lock_irqsave(&namespace_lock);

	mountp->m_state = MOUNT_STATE_LIVE;

	spin_unlock_irqrestore(&namespace_lock, irq);

	inode_dir_changed(directory->p_inode);
	if (entered)
		namespace_gate_leave();
	if (result != NULL)
		*result = mountp;

	/* Reports the bound mount. */
	return 0;
fail:
	if (entered)
		namespace_gate_leave();
	mount_free(mountp);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Mounts a disk privately, outside the namespace tree.
 */
MOUNT_HIGH int
mount_private(
	const char *type_name,
	struct disk *disk,
	int flags,
	void *data,
	struct mount **result)
{
	struct mount *mountp;
	unsigned long irq;
	int error;

	/* Rejects a missing type, disk, or result. */
	if (type_name == NULL || disk == NULL || result == NULL)
		return EINVAL;
	*result = NULL;

	/* Mounts the filesystem into a slot marked private. */
	mountp = mount_alloc();
	if (mountp == NULL)
		return ENOSPC;
	mountp->m_internal_flags = MOUNT_PRIVATE_INTERNAL;
	error = mount_filesystem_on_disk(mountp, type_name, disk, flags, data);
	if (error != 0) {
		mount_free(mountp);
		return error;
	}

	irq = spin_lock_irqsave(&namespace_lock);

	mountp->m_state = MOUNT_STATE_LIVE;

	spin_unlock_irqrestore(&namespace_lock, irq);

	backing_mutation_end(&mountp->m_backing_guard);

	/* Starts the delayed write-back the file system asks for by default. */
	mount_writeback_default(mountp);

	*result = mountp;

	/* Reports the private mount. */
	return 0;
}

/*
 * Makes a childless private mount the root of the namespace.
 */
MOUNT_HIGH int
mount_private_promote_root(
	struct mount *mountp,
	struct mount **result)
{
	unsigned long irq;
	int error;
	int entered;

	error = 0;

	/* Rejects anything but a private mount. */
	if (!mount_is_private(mountp))
		return EINVAL;

	/* Requires no existing root and a live, childless mount. */
	entered = namespace_gate_join();
	irq = spin_lock_irqsave(&namespace_lock);

	if (root_mount != NULL)
		error = EBUSY;
	else if (mountp->m_state != MOUNT_STATE_LIVE ||
	    mountp->m_children != NULL)
		error = EBUSY;
	if (error == 0) {
		kern_strcpy(mountp->m_path, "/");
		mountp->m_name[0] = '\0';
		mountp->m_internal_flags &= ~MOUNT_PRIVATE_INTERNAL;
		mountp->m_parent = NULL;
		mountp->m_sibling = NULL;
		mountp->m_next = NULL;
		mount_head = mountp;
		root_mount = mountp;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	if (entered)
		namespace_gate_leave();
	if (error == 0 && result != NULL)
		*result = mountp;

	/* Reports why the promotion failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Resolves a relative path inside a private mount.
 */
MOUNT_HIGH int
mount_private_lookup(
	struct mount *mountp,
	const char *relative,
	struct path *result)
{
	struct cwdinfo context;
	struct path root;
	unsigned long irq;
	int error;

	/* Rejects anything but a private mount, a missing result, or an unusable path. */
	if (!mount_is_private(mountp) ||
	    result == NULL ||
	    !valid_private_path(relative))
		return EINVAL;

	/* Resolves from a temporary working directory at the mount's root. */
	path_init(&root);
	irq = spin_lock_irqsave(&namespace_lock);

	if (mountp->m_state != MOUNT_STATE_LIVE) {
		spin_unlock_irqrestore(&namespace_lock, irq);
		return EBUSY;
	}

	path_set(&root, mountp, mountp->m_root);

	spin_unlock_irqrestore(&namespace_lock, irq);

	error = cwdinfo_init(&context, &root);
	path_release(&root);
	if (error != 0)
		return error;
	error = namei_path_at(&context, relative, result);
	cwdinfo_destroy(&context);

	/* Reports why the lookup failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Lets a mount of a private mount's disk show it instead of refusing.
 *
 * The kernel keeps each boot partition's filesystem mounted privately for
 * the system's lifetime, and a second mount of the same partition is
 * refused (BUG-065).  A boot filesystem marked here is shown instead where
 * an ordinary mount of its disk (an fstab line for /boot/esp) asks for it,
 * so that the kernel and the namespace share one filesystem state.
 */
MOUNT_HIGH int
mount_private_allow_adoption(
	struct mount *mountp)
{
	unsigned long irq;
	int private;

	/* Only a private mount can be adopted. */
	private = mount_is_private(mountp);
	if (!private)
		return EINVAL;

	/* Marks it under the namespace lock that mount lookups take. */
	irq = spin_lock_irqsave(&namespace_lock);

	/* ADOPTABLE lets mount_adopt_private() bind it for a mount of its disk. */
	mountp->m_internal_flags |= MOUNT_ADOPTABLE_INTERNAL;

	/* Lets mount lookups see the mark. */
	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Succeeded: a mount of its disk now shows it. */
	return 0;
}

/*
 * Tests whether a mount is private.
 */
MOUNT_HIGH int
mount_is_private(
	const struct mount *mountp)
{
	if (mountp == NULL)
		return 0;
	if ((mountp->m_internal_flags & MOUNT_PRIVATE_INTERNAL) == 0)
		return 0;
	return 1;
}

/*
 * Tells whether a mounted volume has stopped taking writes.
 */
int
mount_stopped(
	struct mount *mountp)
{
	int stopped;

	/* A mount without a disk, or whose type cannot stop, has not. */
	if (mountp == NULL || mountp->m_disk == NULL)
		return 0;
	if (mountp->m_type == NULL || mountp->m_type->stopped == NULL)
		return 0;

	/* Asks the file system. */
	stopped = mountp->m_type->stopped(mountp);

	/* Reports its answer. */
	return stopped;
}

/*
 * Tells the system's events, once a mount, that its volume stopped taking
 * writes.
 *
 * The background writer and a sync ask, each after its own pass: a file
 * system stops in many places, most of them under its locks.  The event is a
 * change of the disk, with the path of the mount last, cut where the record's
 * text ends.
 */
void
mount_tell_stopped(
	struct mount *mountp)
{
	char detail[KERN_SYSTEM_EVENT_DETAIL_MAX];
	unsigned told;
	int stopped;
	int private;

	/* Nobody knows a private mount by its path. */
	private = mount_is_private(mountp);
	if (kern_system_event_post == NULL || private)
		return;

	/* Only a volume that stopped has anything to tell. */
	stopped = mount_stopped(mountp);
	if (!stopped)
		return;

	/* The first to see it tells it. */
	told = __atomic_exchange_n(&mountp->m_stop_told, 1U, __ATOMIC_ACQ_REL);
	if (told != 0U)
		return;

	/* The disk, and where its volume is mounted. */
	kern_snprintf(detail, sizeof(detail), "stopped=1 mount=%s", mountp->m_path);
	kern_system_event_post(KERN_SYSTEM_EVENT_DISK, KERN_SYSTEM_EVENT_CHANGE, 1, mountp->m_disk->d_name, detail);
}

/*
 * Flushes a mount's filesystem.
 */
int
mount_sync_backend(
	struct mount *mountp)
{
	int error;
	int passes;

	/* Rejects a missing backend before dispatching a filesystem-only barrier. */
	if (mountp == NULL || mountp->m_type == NULL)
		return EINVAL;
	error = 0;
	if (mountp->m_type->sync != NULL)
		error = mountp->m_type->sync(mountp);

	/* Retains failures without certifying VM data or consuming an observer cursor. */
	if (error != 0) {
		io_epoch_mark(&mountp->m_write_epoch);
		passes = 0;
		if (io_error_passes != NULL)
			passes = io_error_passes(error);
		if (error != EINVAL && error != EBADF && error != EOPNOTSUPP &&
		    !passes && io_error_record != NULL)
			io_error_record(&mountp->m_write_error, error);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Drains VM content and the filesystem before certifying a mount sync frontier.
 */
int
mount_sync(
	struct mount *mountp)
{
	int error;

	/* Uses optional shared scratch for ordinary callers. */

	/* Reports the failure. */
	error = mount_sync_buffer(mountp, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Drains and certifies a mount with independently reserved worker scratch.
 */
int
mount_sync_buffer(
	struct mount *mountp,
	void *scratch,
	size_t capacity)
{
	int error;
	int file_system_error;
	int stopped;
	int observed;
	int passes;
	struct io_error_snapshot snapshot;
	struct io_error_snapshot before;
	uint64_t target;
	uint64_t started;
	uint64_t pages_done;
	uint64_t finished;
	uint64_t pages_ms;
	uint64_t file_system_ms;

	/* Rejects a mount without a type. */
	if (mountp == NULL || mountp->m_type == NULL)
		return EINVAL;

	target = io_epoch_target(&mountp->m_write_epoch);

	/*
	 * Notes how many failures the mount had met, so that one met while this
	 * sync writes fails it even when another sync was told of it first.
	 */
	before.sequence = 0;
	before.error = 0;
	if (io_error_snapshot != NULL && io_error_observe != NULL)
		io_error_snapshot(&mountp->m_write_error, &before);

	/* Drains authoritative VM data before publishing the filesystem barrier. */
	started = clock_ticks();
	error = 0;
	if (vm_object_sync_mount_buffer != NULL)
		error = vm_object_sync_mount_buffer(mountp, scratch, capacity);
	pages_done = clock_ticks();

	/*
	 * A file whose pages could not be written fails the sync, and does not
	 * keep the names and attributes of every other file from the disk.  A
	 * volume that stopped takes nothing more.
	 */
	stopped = 0;
	if (error != 0)
		stopped = mount_stopped(mountp);
	if (!stopped && mountp->m_type->sync != NULL) {
		file_system_error = mountp->m_type->sync(mountp);
		if (error == 0)
			error = file_system_error;
	}

	finished = clock_ticks();

	/* A volume that stopped is told of, where no background writer looks at it. */
	mount_tell_stopped(mountp);

	/* Names a sync that took long, and which of its two parts it spent the time in. */
	pages_ms = kern_ticks_to_ms(slow_report_ticks(started, pages_done));
	file_system_ms = kern_ticks_to_ms(slow_report_ticks(pages_done, finished));
	if (slow_report_reached(pages_ms + file_system_ms, MOUNT_SLOW_SYNC_MS)) {
		kern_logf("mount: the sync of %s (%s) took %llu ms (pages %llu ms, file system %llu ms, error %d)\n",
			  mountp->m_path,
			  mountp->m_type->fs_name,
			  (unsigned long long)(pages_ms + file_system_ms),
			  (unsigned long long)pages_ms,
			  (unsigned long long)file_system_ms,
			  error);
	}
	if (error == 0)
		io_epoch_complete(&mountp->m_write_epoch, target);
	else {
		io_epoch_mark(&mountp->m_write_epoch);
		passes = 0;
		if (io_error_passes != NULL)
			passes = io_error_passes(error);
		if (error != EINVAL && error != EBADF && error != EOPNOTSUPP &&
		    !passes && io_error_record != NULL)
			io_error_record(&mountp->m_write_error, error);
	}

	/* Mount sync observes independently of every open file description. */
	if (io_error_snapshot != NULL && io_error_observe != NULL) {
		io_error_snapshot(&mountp->m_write_error, &snapshot);
		if (error == 0 || error == snapshot.error) {
			observed = io_error_observe(&snapshot, &mountp->m_write_error_cursor);
			if (error == 0)
				error = observed;
		}

		/* A failure met since this sync began is a failure of this sync. */
		if (error == 0 && snapshot.sequence != before.sequence)
			error = snapshot.error;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Flushes every live non-bind mount, the private ones included, reporting
 * the first error.
 */
int
mount_sync_all(
	void)
{
	int error;

	/* Every failure counts, a medium that is gone included. */
	error = mount_sync_every(0);
	if (error != 0)
		return error;

	/* Succeeded: every volume is written out. */
	return 0;
}

/*
 * Flushes every live non-bind mount before the machine stops.
 *
 * What a medium that is gone never took is lost whatever the machine does,
 * so such a volume is named in the log and does not hold the machine.
 */
int
mount_sync_final(
	void)
{
	int error;

	/* Only a volume that is still there can be written by a retry. */
	error = mount_sync_every(1);
	if (error != 0)
		return error;

	/* Succeeded: every volume that is there is written out. */
	return 0;
}

/*
 * Reports the device number a mount's files carry in st_dev.
 *
 * A disk mount reports its disk.  A mount without a disk (tmpfs, devfs,
 * the overlay root) gets a synthetic number with the high bit set, so it
 * can never coincide with a disk's number and (st_dev, st_ino) stays
 * unique across mounts.  A bind mount reports its source's number, so the
 * same files show the same device through either path.
 */
dev_t
mount_device_number(
	const struct mount *mountp)
{
	dev_t number;

	/* A missing mount has no device. */
	if (mountp == NULL)
		return 0;

	/* A bind mount is its source's files. */
	if (mountp->m_bind_source != NULL) {
		number = mount_device_number(mountp->m_bind_source);
		return number;
	}

	/* A disk mount carries the disk's number. */
	if (mountp->m_disk != NULL)
		return mountp->m_disk->d_dev;

	/* Anything else gets the slot number above every disk. */
	number = (dev_t)(MOUNT_DEVICE_SYNTHETIC | (1U + (unsigned)(mountp - mounts)));
	return number;
}

/*
 * Fills a statvfs for a mount.
 *
 * A bind mount reports its source's figures; a type without a statvfs
 * routine reports its disk geometry.
 */
int
mount_statvfs(
	struct mount *mountp,
	struct statvfs *result)
{
	int external;
	int error;

	error = 0;

	/* Rejects a missing mount, result, or type. */
	if (mountp == NULL || result == NULL || mountp->m_type == NULL)
		return EINVAL;

	/* A bind mount reports its source, with its own flags. */
	if (mountp->m_bind_source != NULL) {
		error = mount_statvfs(mountp->m_bind_source, result);
		if (error != 0)
			return error;
		goto flags;
	}

	/* Asks the filesystem, or derives figures from the disk. */
	kern_memset(result, 0, sizeof(*result));
	if (mountp->m_type->statvfs != NULL) {
		error = mountp->m_type->statvfs(mountp, result);
	} else {
		if (mountp->m_disk != NULL)
			result->f_bsize = mountp->m_disk->d_block_size;
		else
			result->f_bsize = 1U;
		result->f_frsize = result->f_bsize;
		if (mountp->m_disk != NULL)
			result->f_blocks = mountp->m_disk->d_block_count;
		else
			result->f_blocks = 0;
		result->f_namemax = NAME_MAX;
	}

	if (error != 0)
		return error;

	/* The filesystem id is the device number, or the slot number without a disk. */
	if (mountp->m_disk != NULL)
		result->f_fsid = mountp->m_disk->d_dev;
	else
		result->f_fsid = (uint64_t)(1U + (unsigned)(mountp - mounts));
flags:
	/* The mount flags override whatever the filesystem reported. */
	result->f_flag &= ~((uint64_t)ST_RDONLY | (uint64_t)ST_NOSUID |
	    (uint64_t)ST_LOCAL);

	/*
	 * In-kernel filesystems are marked local; external filesystems wait on
	 * userland and may be backed remotely, so they omit ST_LOCAL.
	 */
	external = mount_is_external(mountp);
	if (!external)
		result->f_flag |= ST_LOCAL;
	if ((mountp->m_flags & MOUNT_READ_ONLY) != 0 ||
	    (mountp->m_disk != NULL &&
	    (mountp->m_disk->d_flags & DISK_READ_ONLY) != 0))
		result->f_flag |= ST_RDONLY;
	if ((mountp->m_flags & MOUNT_NOSUID) != 0)
		result->f_flag |= ST_NOSUID;
	if ((mountp->m_flags & MOUNT_NOEXEC) != 0)
		result->f_flag |= ST_NOEXEC;
	if (result->f_namemax == 0)
		result->f_namemax = NAME_MAX;

	/* Names the filesystem type, as Solaris does, for programs that show it. */
	kern_strncpy(result->f_basetype, mountp->m_type->fs_name,
	    sizeof(result->f_basetype) - 1U);
	result->f_basetype[sizeof(result->f_basetype) - 1U] = '\0';

	/* Reports the filled structure. */
	return 0;
}

/*
 * Forwards a quota control request to a mount's filesystem.
 */
int
mount_quotactl(
	struct mount *mountp,
	struct quota_control *request)
{
	int error;

	/* Rejects a missing mount or request. */
	if (mountp == NULL || request == NULL)
		return EINVAL;

	/* A bind mount forwards to its source. */
	if ((mountp->m_internal_flags & MOUNT_BIND_INTERNAL) != 0 &&
	    mountp->m_bind_source != NULL) {
		error = mount_quotactl(mountp->m_bind_source, request);
		return error;
	}

	/* The filesystem must support quotas. */
	if (mountp->m_type == NULL || mountp->m_type->quotactl == NULL)
		return EOPNOTSUPP;

	/* Reports the failure. */
	error = mountp->m_type->quotactl(mountp, request);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Forwards a snapshot control request to a mount's filesystem.
 */
int
mount_snapshotctl(
	struct mount *mountp,
	struct snapshot_control *request)
{
	int error;

	/* Rejects a missing mount or request. */
	if (mountp == NULL || request == NULL)
		return EINVAL;

	/* A bind mount forwards to its source. */
	if ((mountp->m_internal_flags & MOUNT_BIND_INTERNAL) != 0 &&
	    mountp->m_bind_source != NULL) {
		error = mount_snapshotctl(mountp->m_bind_source, request);
		return error;
	}

	/* The filesystem must support snapshots. */
	if (mountp->m_type == NULL || mountp->m_type->snapshotctl == NULL)
		return EOPNOTSUPP;

	/*
	 * A new snapshot holds the data written before it: the mount's dirty
	 * cached pages go to the disk first, where the snapshot finds them.
	 */
	if (request->command == KERN_SNAPSHOT_CREATE &&
	    vm_object_sync_mount_buffer != NULL) {
		error = vm_object_sync_mount_buffer(mountp, NULL, 0);
		if (error != 0)
			return error;
	}

	/* Reports the failure. */
	error = mountp->m_type->snapshotctl(mountp, request);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Mounts a filesystem on a top-level directory of the root.
 */
int
mount(
	const char *type_name,
	const char *dir,
	int flags,
	void *data)
{
	struct path root;
	struct mount *rootp;
	int error;

	/* Requires a live root and a single-component absolute directory. */
	rootp = mount_root_get_ref();
	if (rootp == NULL ||
	    dir == NULL ||
	    dir[0] != '/' ||
	    dir[1] == '\0' ||
	    kern_strchr(dir + 1, '/') != NULL) {
		mount_release(rootp);
		return EINVAL;
	}

	/* Mounts under the root directory. */
	path_set(&root, rootp, rootp->m_root);
	mount_release(rootp);
	error = mount_at(type_name, &root, dir + 1, flags, data, NULL);
	path_release(&root);

	/* Reports why the mount failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Mounts on an existing directory within one snapshot of a process's root.
 */
int
mount_context(
	struct cwdinfo *context,
	const char *type_name,
	const char *directory,
	int flags,
	void *data)
{
	struct cwdinfo *snapshot;
	struct path target;
	struct path parent;
	struct componentname component;
	char *canonical;
	char name[NAME_MAX + 1U];
	int external;
	int error;

	/* Takes the buffer the resolved path of the directory is built in. */
	canonical = kern_path_buffer_get();
	if (canonical == NULL)
		return ENOMEM;

	/* A private directory-state copy prevents a concurrent chdir from retargeting us. */
	snapshot = NULL;
	path_init(&target);
	path_init(&parent);
	error = cwdinfo_clone(context, &snapshot);
	if (error != 0) {
		kern_path_buffer_put(canonical);
		return error;
	}

	/* Walks to the directory the new mount covers. */
	error = namei_path_at(snapshot, directory, &target);
	if (error == 0 && target.p_inode->i_type != INODE_DIR)
		error = ENOTDIR;
	if (error == 0) {
		external = mount_is_external(target.p_mount);
		if (external)
			error = EOPNOTSUPP;
	}
	if (error == 0 && same_inode(target.p_inode, target.p_mount->m_root))
		error = EBUSY;

	/* Resolve final symlinks and dot components before identifying the attachment parent. */
	if (error == 0)
		error = fs_chdir_path(snapshot, &target);
	if (error == 0)
		error = fs_getcwd(snapshot, canonical, KERN_PATH_BUFFER_BYTES);
	if (error == 0 && !kern_strcmp(canonical, "/"))
		error = EBUSY;
	if (error == 0)
		error = namei_parent_path_at(snapshot, canonical, &parent,
		    &component, name);

	/* A disk the kernel holds for booting is shown rather than mounted again. */
	if (error == 0) {
		error = mount_adopt_private(type_name, flags, data, &parent,
		    name);
		if (error == ENOENT) {
			error = mount_at_target(type_name, &parent, name, flags,
			    data, NULL, target.p_inode);
		}
	}

	/* Reservation checked the covered identity before publishing or unwinding. */
	path_release(&parent);
	path_release(&target);
	cwdinfo_release(snapshot);

	/* Gives the buffer back. */
	kern_path_buffer_put(canonical);
	if (error != 0)
		return error;

	/* Succeeded: the resolved directory is covered by the new mount. */
	return 0;
}

/*
 * Mounts an external filesystem without a disk on an already-open directory.
 *
 * Does not require search permission on the covered directory itself, refuses
 * external mounts and mount roots before taking the namespace gate, and
 * retries bounded EAGAIN races from concurrent renames.  *result is not a new
 * reference.
 */
int
mount_external(
	const struct path *directory,
	const char *type_name,
	int flags,
	void *data,
	struct mount **result)
{
	struct mount *root;
	struct cwdinfo context;
	struct path parent;
	struct componentname component;
	char *canonical;
	char name[NAME_MAX + 1U];
	unsigned attempt;
	int external;
	int is_root;
	int root_cmp;
	int error;

	/* Rejects missing operands or a non-directory target. */
	if (directory == NULL ||
	    directory->p_mount == NULL ||
	    directory->p_inode == NULL ||
	    type_name == NULL)
		return EINVAL;
	if (directory->p_inode->i_type != INODE_DIR)
		return ENOTDIR;

	/* Refuses external mounts and mount roots before taking the gate. */
	external = mount_is_external(directory->p_mount);
	if (external)
		return EOPNOTSUPP;
	external = mount_is_external(directory->p_inode->i_mount);
	if (external)
		return EOPNOTSUPP;
	is_root = same_inode(directory->p_inode, directory->p_mount->m_root);
	if (is_root)
		return EOPNOTSUPP;

	/* Requires a live namespace root before constructing the temporary cwdinfo. */
	root = mount_root_get_ref();
	if (root == NULL)
		return EBUSY;

	/* Takes the path scratch buffer used to reconstruct the directory path. */
	canonical = kern_path_buffer_get();
	if (canonical == NULL) {
		mount_release(root);
		return ENOMEM;
	}

	/*
	 * Builds a temporary cwdinfo directly instead of calling fs_chdir_path(),
	 * which requires X_OK and would reject owner directories with mode 0400
	 * or 0000.
	 */
	kern_memset(&context, 0, sizeof(context));
	spin_init(&context.lock, LOCK_RANK_PROCESS_RESOURCE, "mount external");
	path_set(&context.root, root, root->m_root);
	path_set(&context.cwd, directory->p_mount, directory->p_inode);
	mount_release(root);

	/* Resolves the attachment parent and mounts, retrying EAGAIN up to 8 times. */
	error = EAGAIN;
	for (attempt = 0U; attempt <= MOUNT_EXTERNAL_EAGAIN_RETRIES; attempt++) {
		path_init(&parent);
		error = fs_getcwd(&context, canonical, KERN_PATH_BUFFER_BYTES);
		if (error == 0) {
			/* Refuses mounting on the namespace root. */
			root_cmp = kern_strcmp(canonical, "/");
			if (root_cmp == 0)
				error = EOPNOTSUPP;
		}

		if (error == 0) {
			/* Resolves the parent directory and final component name. */
			error = namei_parent_path_at(&context, canonical,
						     &parent, &component, name);
		}

		if (error == 0) {
			/* Mounts onto the resolved directory, verifying the expected inode. */
			error = mount_at_target(type_name, &parent, name, flags,
						data, result, directory->p_inode);
		}

		path_release(&parent);
		if (error != EAGAIN)
			break;
	}

	/* Exhausted concurrent-rename retries report EBUSY. */
	if (error == EAGAIN)
		error = EBUSY;

	path_release(&context.cwd);
	path_release(&context.root);
	kern_path_buffer_put(canonical);

	/* Reports why the external mount failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Updates m_flags and m_label of the live external mount carrying data.
 *
 * Preserves MOUNT_NOSUID while reflecting MOUNT_READ_ONLY and MOUNT_NOEXEC
 * from flags, and stores a NUL-terminated label under namespace_lock.
 */
int
mount_external_update(
	const struct filesystem_type *type,
	const void *data,
	int flags,
	const char *label)
{
	struct mount *mountp;
	unsigned long irq;
	unsigned updated_flags;
	unsigned i;
	int external;
	int found;

	/* Rejects a missing filesystem type. */
	if (type == NULL)
		return EINVAL;

	/* Updates the matching live external mount under namespace_lock. */
	found = 0;
	irq = spin_lock_irqsave(&namespace_lock);

	/* Scans the mount table for the live external entry with this data pointer. */
	for (i = 0U; i < MOUNT_MAX; i++) {
		if (!mount_used[i])
			continue;
		mountp = &mounts[i];
		if (mountp->m_state != MOUNT_STATE_LIVE)
			continue;
		if (mountp->m_type != type)
			continue;
		external = mount_is_external(mountp);
		if (!external)
			continue;
		if (mountp->m_data != data)
			continue;

		updated_flags = (mountp->m_flags &
		    ~(MOUNT_READ_ONLY | MOUNT_NOEXEC)) | MOUNT_NOSUID;
		if ((flags & MOUNT_READ_ONLY) != 0)
			updated_flags |= MOUNT_READ_ONLY;
		if ((flags & MOUNT_NOEXEC) != 0)
			updated_flags |= MOUNT_NOEXEC;
		mountp->m_flags = updated_flags;

		kern_memset(mountp->m_label, 0, sizeof(mountp->m_label));
		if (label != NULL) {
			kern_strncpy(mountp->m_label, label,
				     sizeof(mountp->m_label) - 1U);
			mountp->m_label[sizeof(mountp->m_label) - 1U] = '\0';
		}

		found = 1;
		break;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports when no matching live external mount exists. */
	if (!found)
		return ENOENT;

	/* Succeeded. */
	return 0;
}

/*
 * Unmounts the live external mount matching type and data.
 *
 * Takes a mount reference under namespace_lock and transfers it to
 * unmount_owned(), which consumes the reference on every outcome.
 */
int
mount_unmount_external(
	const struct filesystem_type *type,
	const void *data)
{
	struct mount *mountp;
	struct mount *target;
	unsigned long irq;
	unsigned i;
	int external;
	int error;

	/* Rejects a missing filesystem type. */
	if (type == NULL)
		return EINVAL;

	/* Locates the live external mount and references it under namespace_lock. */
	target = NULL;
	irq = spin_lock_irqsave(&namespace_lock);

	/* Scans the mount table for the live external entry with this data pointer. */
	for (i = 0U; i < MOUNT_MAX; i++) {
		if (!mount_used[i])
			continue;
		mountp = &mounts[i];
		if (mountp->m_state != MOUNT_STATE_LIVE)
			continue;
		if (mountp->m_type != type)
			continue;
		external = mount_is_external(mountp);
		if (!external)
			continue;
		if (mountp->m_data != data)
			continue;

		target = mountp;
		mount_ref(target);
		break;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports when no matching live external mount exists. */
	if (target == NULL)
		return ENOENT;

	/* Unmounts the mount, consuming the reference taken above. */
	error = unmount_owned(target);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Unmounts the resolved mount root without looking up its spelling again.
 */
int
unmount_context(
	struct cwdinfo *context,
	const char *directory)
{
	int error;

	/* Forwards internal unmounts with no credential restriction. */
	error = unmount_context_flags(context, directory, 0, NULL);
	return error;
}

/*
 * Unmounts the mount root named by directory, enforcing owner or superuser
 * privilege when cred is provided.
 */
int
unmount_context_flags(
	struct cwdinfo *context,
	const char *directory,
	int flags,
	const struct ucred *cred)
{
	struct cwdinfo *snapshot;
	struct path target;
	struct mount *mountp;
	const char *lookup_path;
	char *trimmed;
	size_t length;
	int superuser;
	int stripped;
	int external;
	int allowed;
	int error;

	/* Rejects unknown unmount flags or a missing path string. */
	if ((flags & ~(int)MNT_FORCE) != 0 || directory == NULL)
		return EINVAL;

	/* Internal callers pass cred == NULL; otherwise only euid 0 is superuser. */
	superuser = 0;
	if (cred == NULL || cred->euid == 0U)
		superuser = 1;

	/* Drops trailing slashes on paths of length 2+ so root does not trigger X_OK on userfs. */
	trimmed = NULL;
	stripped = 0;
	lookup_path = directory;
	length = kern_strlen(directory);
	if (length >= 2U &&
	    directory[length - 1U] == '/' &&
	    length < KERN_PATH_BUFFER_BYTES) {
		trimmed = kern_path_buffer_get();
		if (trimmed == NULL)
			return ENOMEM;
		kern_memcpy(trimmed, directory, length + 1U);
		while (length >= 2U && trimmed[length - 1U] == '/') {
			length--;
			trimmed[length] = '\0';
		}
		lookup_path = trimmed;
		stripped = 1;
	}

	/* Resolves the mount point under a single root/cwd snapshot. */
	snapshot = NULL;
	mountp = NULL;
	path_init(&target);
	error = cwdinfo_clone(context, &snapshot);
	if (error != 0) {
		if (trimmed != NULL)
			kern_path_buffer_put(trimmed);
		return error;
	}

	error = namei_path_at(snapshot, lookup_path, &target);
	if (trimmed != NULL)
		kern_path_buffer_put(trimmed);
	if (error == 0 && stripped != 0 && target.p_inode->i_type != INODE_DIR)
		error = ENOTDIR;
	if (error == 0 && !same_inode(target.p_inode, target.p_mount->m_root))
		error = EINVAL;

	/* Checks privilege against the resolved mount; non-superuser path errors stay EPERM. */
	if (error == 0) {
		mountp = target.p_mount;
		external = mount_is_external(mountp);
		allowed = 0;
		if (superuser != 0) {
			allowed = 1;
		} else if (external != 0 &&
			   mountp->m_owner_set != 0U &&
			   cred->euid == mountp->m_owner_uid) {
			allowed = 1;
		}

		if (allowed == 0) {
			error = EPERM;
			mountp = NULL;
		} else {
			mount_ref(mountp);
		}
	} else if (superuser == 0) {
		error = EPERM;
	}

	/* Drops temporary inode/context owners while retaining the mount through teardown. */
	path_release(&target);
	cwdinfo_release(snapshot);
	if (error != 0)
		return error;

	/* Forced unmount stops external filesystems before normal unmount_owned teardown. */
	if ((flags & MNT_FORCE) != 0) {
		external = mount_is_external(mountp);
		if (external != 0) {
			if (mountp->m_type != NULL && mountp->m_type->stop != NULL)
				mountp->m_type->stop(mountp, "force unmount", EIO);
			error = unmount_owned(mountp);
		} else {
			error = unmount_revoked_owned(mountp);
		}
	} else {
		error = unmount_owned(mountp);
	}

	if (error != 0)
		return error;

	/* Succeeded: teardown consumed the operation's held mount reference. */
	return 0;
}

/*
 * Finds a live mount by path and takes a reference.
 */
struct mount *
mount_find_ref(
	const char *path)
{
	struct mount *mountp;
	unsigned long irq;

	/* Rejects a missing path. */
	if (path == NULL)
		return NULL;

	/* Searches the global list for a live mount with the path. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (mountp = mount_head; mountp != NULL; mountp = mountp->m_next) {
		if (mountp->m_state == MOUNT_STATE_LIVE &&
		    !kern_strcmp(mountp->m_path, path)) {
			mount_ref(mountp);
			spin_unlock_irqrestore(&namespace_lock, irq);
			return mountp;
		}
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports no match. */
	return NULL;
}

/*
 * Reports the mount an inode belongs to.
 */
struct mount *
mount_for_inode(
	const struct inode *inode)
{
	if (inode == NULL)
		return NULL;
	return inode->i_mount;
}

/*
 * Finds the mount covering a named entry of a directory.
 */
int
mount_lookup_child(
	const struct path *directory,
	const struct componentname *component,
	struct path *result)
{
	struct mount *child;
	unsigned long irq;
	size_t length;

	/* Rejects a missing directory mount, component, or result. */
	if (directory == NULL || directory->p_mount == NULL ||
	    component == NULL || result == NULL)
		return EINVAL;

	/* Searches the children covering this directory inode by name. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (child = directory->p_mount->m_children; child != NULL;
	     child = child->m_sibling) {
		length = kern_strlen(child->m_name);
		if (child->m_cover.p_mount == directory->p_mount &&
		    same_inode(child->m_cover.p_inode, directory->p_inode) &&
		    length == component->cn_namelen &&
		    !kern_memcmp(child->m_name, component->cn_nameptr, length)) {
			if (child->m_state != MOUNT_STATE_LIVE) {
				spin_unlock_irqrestore(&namespace_lock, irq);
				return EBUSY;
			}

			path_set(result, child, child->m_root);
			spin_unlock_irqrestore(&namespace_lock, irq);
			return 0;
		}
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports no covering mount. */
	return ENOENT;
}

/*
 * Steps from a mount root to the directory it covers.
 */
int
mount_cross_path_parent(
	const struct path *current,
	struct path *result)
{
	unsigned long irq;

	/* Rejects a missing path or result. */
	if (current == NULL || current->p_mount == NULL || result == NULL)
		return EINVAL;

	/* Only a covered mount root has a parent to cross into. */
	irq = spin_lock_irqsave(&namespace_lock);

	if (!same_inode(current->p_inode, current->p_mount->m_root) ||
	    current->p_mount == root_mount ||
	    current->p_mount->m_cover.p_inode == NULL) {
		spin_unlock_irqrestore(&namespace_lock, irq);
		return ENOENT;
	}

	path_set(result, current->p_mount->m_cover.p_mount,
		 current->p_mount->m_cover.p_inode);

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports the covered directory. */
	return 0;
}

/*
 * Reads the next child mount of a directory as a directory entry.
 */
int
mount_readdir_child(
	const struct path *directory,
	unsigned *cursor,
	struct dirent *entry)
{
	struct mount *child;
	unsigned long irq;
	unsigned index;

	index = 0;

	/* Rejects a missing directory, cursor, or entry. */
	if (directory == NULL || cursor == NULL || entry == NULL)
		return EINVAL;

	/* Skips to the child at the cursor position. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (child = directory->p_mount->m_children; child != NULL;
	     child = child->m_sibling) {
		if (child->m_cover.p_mount != directory->p_mount ||
		    !same_inode(child->m_cover.p_inode, directory->p_inode))
			continue;
		if (child->m_state != MOUNT_STATE_LIVE) {
			spin_unlock_irqrestore(&namespace_lock, irq);
			return EBUSY;
		}

		if (index != *cursor) {
			index++;
			continue;
		}

		kern_memset(entry, 0, sizeof(*entry));
		entry->d_ino = child->m_root->i_ino;
		entry->d_type = child->m_root->i_type;
		kern_strcpy(entry->d_name, child->m_name);
		(*cursor)++;
		spin_unlock_irqrestore(&namespace_lock, irq);
		return 0;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports the end of the children. */
	return ENOENT;
}

/*
 * Tests whether a mount covers a named entry of a directory.
 */
int
mount_child_shadows(
	const struct path *directory,
	const char *name)
{
	struct componentname component;
	struct path found;
	int error;

	/* Looks the name up among the covering mounts. */
	component.cn_nameptr = name;
	component.cn_namelen = kern_strlen(name);
	component.cn_flags = 0;
	error = mount_lookup_child(directory, &component, &found);
	if (error == 0)
		path_release(&found);

	/* Keeps preparing and dying attachments visible as reserved names. */
	if (error == 0 || error == EBUSY)
		return 1;

	/* Reports an unshadowed child name. */
	return 0;
}

/*
 * Unmounts a private mount.
 */
MOUNT_HIGH int
unmount_private(
	struct mount *mountp)
{
	struct mount_io_boundary boundary = { 0 };
	struct unmount_left left = { 0 };
	unsigned expected_refs;
	unsigned long irq;
	int error, entered;

	if (!mount_is_private(mountp))
		return EINVAL;

	/* Joins optional reads before draining VM ownership or counting mount references. */
	error = mount_io_quiesce(mountp, &boundary);
	if (error != 0) {
		error = unmount_failed(mountp, error);
		return error;
	}

	expected_refs = 1;
	if (boundary.writeback.mount != NULL)
		expected_refs++;

	/* Drains dirty cache handles before counting external mount references. */
	error = sync_pages(mountp);
	if (error != 0) {
		error = unmount_failed(mountp, error);
		mount_io_finish(&boundary, 0);
		return error;
	}

	if (vm_object_cache_drain != NULL)
		(void)vm_object_cache_drain(mountp);
	entered = namespace_gate_join();
	irq = spin_lock_irqsave(&namespace_lock);

	if (!mount_is_private(mountp) || mountp->m_state != MOUNT_STATE_LIVE ||
	    mountp->m_children != NULL || refcount_load(&mountp->m_refs) != expected_refs) {
		spin_unlock_irqrestore(&namespace_lock, irq);
		if (entered)
			namespace_gate_leave();
		mount_io_finish(&boundary, 0);
		return EBUSY;
	}

	mountp->m_state = MOUNT_STATE_DYING;

	spin_unlock_irqrestore(&namespace_lock, irq);

	if (entered)
		namespace_gate_leave();
	error = prepare_filesystem_destroy(mountp, expected_refs, &left);
	if (error != 0) {
		irq = spin_lock_irqsave(&namespace_lock);
		mountp->m_state = MOUNT_STATE_LIVE;
		spin_unlock_irqrestore(&namespace_lock, irq);
		mount_io_finish(&boundary, 0);
		return error;
	}

	mount_io_finish(&boundary, 1);
	finalize_filesystem_destroy(mountp, &left);
	mount_free(mountp);

	/* Reports the unmounted filesystem. */
	return 0;
}

/*
 * Counts the mounts in use, including private ones.
 */
unsigned
mount_count(
	void)
{
	unsigned i;
	unsigned count;
	unsigned long irq;

	count = 0;
	irq = spin_lock_irqsave(&namespace_lock);

	for (i = 0; i < MOUNT_MAX; i++)
		count += mount_used[i] != 0;

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports the sampled count. */
	return count;
}

/*
 * Unmounts the mount at a path.
 *
 * The mount must be idle with no children; the root cannot be unmounted.
 */
int
unmount(
	const char *dir,
	int flags)
{
	struct mount *mountp;
	int error;

	/* Internal callers retain the existing global-path lookup contract. */
	if ((flags & ~(int)MNT_FORCE) != 0)
		return EINVAL;
	mountp = mount_find_ref(dir);
	if (mountp == NULL)
		return ENOENT;
	if (flags & MNT_FORCE) {
		if (mount_is_external(mountp)) {
			if (mountp->m_type != NULL && mountp->m_type->stop != NULL)
				mountp->m_type->stop(mountp, "force unmount", EIO);
			error = unmount_owned(mountp);
		} else {
			error = unmount_revoked_owned(mountp);
		}
	} else {
		error = unmount_owned(mountp);
	}
	if (error != 0)
		return error;

	/* Succeeded: teardown consumed the lookup reference. */
	return 0;
}

/*
 * Snapshots live mount identities while retaining paths for reconstruction.
 */
MOUNT_HIGH int
mount_info_snapshot(
	struct kern_mount_info *entries,
	unsigned capacity,
	unsigned *count_out)
{
	struct mount *mountp, *source, *snapshot[MOUNT_MAX];
	struct path targets[MOUNT_MAX], sources[MOUNT_MAX];
	struct cwdinfo context;
	unsigned count = 0, i;
	int external;
	int error = 0;
	unsigned long irq;
	struct kern_mount_info *info;

	/* Rejects a malformed request. */
	if (count_out == NULL || (capacity != 0 && entries == NULL) ||
	    capacity > KERN_MOUNT_INFO_MAX)
		return EINVAL;

	/* Counts the live mounts before deciding whether they fit. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (mountp = mount_head; mountp != NULL; mountp = mountp->m_next)
		if (mountp->m_state == MOUNT_STATE_LIVE)
			count++;
	*count_out = count;
	if (count > capacity) {
		spin_unlock_irqrestore(&namespace_lock, irq);
		return ENOSPC;
	}

	count = 0;
	kern_memset(&context, 0, sizeof(context));
	spin_init(&context.lock, LOCK_RANK_PROCESS_RESOURCE, "mount paths");
	if (root_mount != NULL && root_mount->m_state == MOUNT_STATE_LIVE)
		path_set(&context.root, root_mount, root_mount->m_root);
	for (mountp = mount_head; mountp != NULL; mountp = mountp->m_next) {
		if (mountp->m_state != MOUNT_STATE_LIVE)
			continue;
		path_init(&targets[count]);
		path_init(&sources[count]);
		snapshot[count] = mountp;
		mount_ref(mountp);
		info = &entries[count++];
		kern_memset(info, 0, sizeof(*info));
		info->flags = mountp->m_flags;
		external = mount_is_external(mountp);
		if (external) {
			/* External mounts report their recorded path without calling fs_getcwd(). */
			kern_strncpy(info->target, mountp->m_path,
				     sizeof(info->target) - 1U);
			info->target[sizeof(info->target) - 1U] = '\0';
		} else {
			path_set(&targets[count - 1], mountp, mountp->m_root);
		}
		source = mountp->m_bind_source;
		if (source != NULL) {
			info->kind = KERN_MOUNT_INFO_BIND;
			if (mount_is_private(source))
				mount_info_private_source(info, source);
			else
				path_set(&sources[count - 1], source, mountp->m_root);
		} else {
			source = mountp;
			if (source->m_disk != NULL) {
				kern_strcpy(info->source, source->m_disk->d_name);
			} else if (source->m_label[0] != '\0') {
				kern_strncpy(info->source, source->m_label,
					     sizeof(source->m_label) - 1U);
				info->source[sizeof(source->m_label) - 1U] = '\0';
			}
		}

		if (source->m_disk != NULL)
			info->device = (uint32_t)source->m_disk->d_dev;
		if (source->m_type != NULL) {
			kern_strncpy(info->type, source->m_type->fs_name,
			    sizeof(info->type) - 1U);
		}
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/*
	 * Mount references prevent teardown while pathname reconstruction performs
	 * directory I/O. Membership is captured together; pathname resolution has
	 * getcwd's bounded concurrent-rename semantics, not a rename transaction.
	 */
	for (i = 0; i < count && error == 0; i++) {
		if (targets[i].p_inode != NULL) {
			path_set(&context.cwd, targets[i].p_mount,
				 targets[i].p_inode);
			error = fs_getcwd(&context, entries[i].target,
					  sizeof(entries[i].target));
			path_release(&context.cwd);
		}
		if (error == 0 && sources[i].p_inode != NULL) {
			path_set(&context.cwd, sources[i].p_mount, sources[i].p_inode);
			error = fs_getcwd(&context, entries[i].source,
			    sizeof(entries[i].source));
			path_release(&context.cwd);
		}
	}

	for (i = 0; i < count; i++) {
		path_release(&sources[i]);
		path_release(&targets[i]);
		mount_release(snapshot[i]);
	}

	path_release(&context.root);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Rejects mutations of mounted, bound, or ancestral namespace anchors.
 */
int
mount_namespace_check_inode(
	struct inode *inode)
{
	struct inode *anchors[MOUNT_MAX * 2U];
	struct mount *mountp;
	unsigned count = 0, index;
	unsigned long irq;
	int error = 0, ancestor;
	struct inode *cover;
	struct inode *source;

	if (inode == NULL)
		return EINVAL;
	/*
	 * Covers and bind roots are stable until the owning transaction ends.
	 * Take references under spin, then perform ancestor lookups without it.
	 * Covered-entry identity also handles alternate backend spellings.
	 */
	irq = spin_lock_irqsave(&namespace_lock);

	for (mountp = mount_head; mountp != NULL; mountp = mountp->m_next) {
		cover = mountp->m_cover.p_inode;
		source = (mountp->m_internal_flags &
		    MOUNT_BIND_INTERNAL) != 0 ? mountp->m_root : NULL;
		if (same_inode(mountp->m_covered_inode, inode)) {
			error = EBUSY;
			break;
		}

		if (cover != NULL && cover->i_mount == inode->i_mount) {
			inode_ref(cover);
			anchors[count++] = cover;
		}

		if (source != NULL && source->i_mount == inode->i_mount) {
			inode_ref(source);
			anchors[count++] = source;
		}
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	for (index = 0; index < count && error == 0; index++) {
		if (same_inode(inode, anchors[index]))
			error = EBUSY;
		else if (inode->i_type == INODE_DIR &&
		    anchors[index]->i_type == INODE_DIR) {
			error = inode_is_ancestor(inode, anchors[index], &ancestor);
			if (error == 0 && ancestor)
				error = EBUSY;
		}
	}

	for (index = 0; index < count; index++)
		inode_release(anchors[index]);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Rejects names reserved by preparing, live, or dying mounts.
 */
int
mount_namespace_check_name(
	struct inode *directory,
	const struct componentname *name)
{
	struct mount *mountp;
	unsigned long irq;
	int error = 0;

	/* Rejects a malformed name. */
	if (directory == NULL || name == NULL || name->cn_nameptr == NULL ||
	    name->cn_namelen == 0 || name->cn_namelen > NAME_MAX)
		return EINVAL;

	/* Refuses a name an existing mount already covers in that directory. */
	irq = spin_lock_irqsave(&namespace_lock);

	for (mountp = mount_head; mountp != NULL; mountp = mountp->m_next) {
		if (same_inode(mountp->m_cover.p_inode, directory) &&
		    kern_strlen(mountp->m_name) == name->cn_namelen &&
		    !kern_memcmp(mountp->m_name, name->cn_nameptr, name->cn_namelen)) {
			error = EBUSY;
			break;
		}
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports whether the name is free. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Joins namespace serialization without releasing an existing owner.
 */
int
mount_vfs_transaction_join(
	struct mount *mountp)
{
	if (mountp == NULL || mountp->m_vfs_transaction_lock == NULL ||
	    mutex_owned(mountp->m_vfs_transaction_lock))
		return 0;
	mount_vfs_transaction_enter(mountp);
	return 1;
}

/* Takes a free table slot and initializes it in the preparing state. */
static struct mount *
mount_alloc(
	void)
{
	struct mount *result;
	unsigned long irq;
	unsigned i;

	result = NULL;
	irq = spin_lock_irqsave(&namespace_lock);

	/* Initializes the first unused slot. */
	for (i = 0; i < MOUNT_MAX; i++) {
		if (!mount_used[i]) {
			mount_used[i] = 1;
			kern_memset(&mounts[i], 0, sizeof(mounts[i]));
			refcount_init(&mounts[i].m_refs, 1);
			(void)mutex_init(&mounts[i].m_lock, LOCK_RANK_NAMESPACE,
			    "mount");
			mounts[i].m_vfs_transaction_lock =
			    &namespace_transaction;
			waitq_init(&mounts[i].m_waitq, "mount state");
			mounts[i].m_state = MOUNT_STATE_PREPARING;
			result = &mounts[i];
			break;
		}
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports the slot, or NULL when the table is full. */
	return result;
}

/* Frees a table slot once its last reference is dropped. */
static void
mount_free(
	struct mount *mountp)
{
	unsigned long irq;
	unsigned i;

	/* Only the last reference frees the slot. */
	if (mountp == NULL || refcount_load(&mountp->m_refs) != 1)
		return;
	backing_mutation_end(&mountp->m_backing_guard);
	irq = spin_lock_irqsave(&namespace_lock);

	if (refcount_load(&mountp->m_refs) != 1) {
		spin_unlock_irqrestore(&namespace_lock, irq);
		return;
	}

	/* Marks the slot dead, drops the reference, and clears it. */
	for (i = 0; i < MOUNT_MAX; i++) {
		if (&mounts[i] != mountp)
			continue;
		mountp->m_state = MOUNT_STATE_DEAD;
		if (!refcount_put(&mountp->m_refs)) {
			spin_unlock_irqrestore(&namespace_lock, irq);
			return;
		}

		kern_memset(mountp, 0, sizeof(*mountp));
		mount_used[i] = 0;
		break;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);
}

/* Tests that an identity text field is entirely zero. */
static int
identity_text_zero(
	const char *text,
	size_t capacity)
{
	size_t index;

	for (index = 0; index < capacity; index++) {
		if (text[index] != '\0')
			return 0;
	}

	return 1;
}

/* Tests that an identity text field is present or absent as its flag says. */
static int
identity_text_valid(
	const char *text,
	size_t capacity,
	uint32_t flags,
	uint32_t field_flag)
{
	int zero;

	/* An unflagged field must be zero. */
	if ((flags & field_flag) == 0) {
		zero = identity_text_zero(text, capacity);
		return zero;
	}

	/* A flagged field must be a non-empty terminated string. */
	if (text[0] == '\0')
		return 0;
	if (kern_memchr(text, '\0', capacity) == NULL)
		return 0;
	return 1;
}

/* Tests that an identity uses only the filesystem fields and is well-formed. */
static int
filesystem_identity_valid(
	const struct block_identity *identity)
{
	const uint32_t allowed = KERN_BLKID_TYPE | KERN_BLKID_UUID |
	    KERN_BLKID_LABEL;

	/* Requires known flags, zero reserved fields and well-formed text. */
	if ((identity->flags & ~allowed) != 0 ||
	    identity->reserved != 0 ||
	    !identity_text_zero(identity->partuuid,
	    sizeof(identity->partuuid)) ||
	    !identity_text_zero(identity->partlabel,
	    sizeof(identity->partlabel)) ||
	    !identity_text_valid(identity->type, sizeof(identity->type),
	    identity->flags, KERN_BLKID_TYPE) ||
	    !identity_text_valid(identity->uuid, sizeof(identity->uuid),
	    identity->flags, KERN_BLKID_UUID) ||
	    !identity_text_valid(identity->label, sizeof(identity->label),
	    identity->flags, KERN_BLKID_LABEL))
		return 0;
	return 1;
}

/* Finds a filesystem type by name, or by probing the disk for "auto". */
static const struct filesystem_type *
find_type(
	const char *name,
	struct disk *disk,
	int *probe_error)
{
	unsigned i;
	const struct filesystem_type *type;
	int error;

	*probe_error = EOPNOTSUPP;

	/* Considers each type the name selects. */
	for (i = 0; i < filesystem_count; i++) {
		type = filesystems[i];
		if (kern_strcmp(name, "auto") && kern_strcmp(name, type->fs_name))
			continue;

		/* A nodev type matches only by exact name. */
		if ((type->fs_flags & FILESYSTEM_NODEV) != 0) {
			if (!kern_strcmp(name, type->fs_name))
				return type;
			continue;
		}

		/* A disk type without a probe is taken on faith. */
		if (disk == NULL)
			continue;
		if (type->probe == NULL)
			return type;
		error = type->probe(disk);
		if (error == 0)
			return type;
		if (error != EOPNOTSUPP)
			*probe_error = error;
		if (kern_strcmp(name, "auto"))
			break;
	}

	/* Reports no matching type. */
	return NULL;
}

/* Mounts a filesystem of a type on a disk into a prepared slot. */
static int
mount_filesystem_on_disk(
	struct mount *mountp,
	const char *type_name,
	struct disk *disk,
	int flags,
	void *data)
{
	const struct filesystem_type *type;
	struct unmount_left left;
	unsigned check_flags;
	unsigned lost;
	int settled;
	int status;
	int error;

	/*
	 * A disk that lost writes takes no writable mount: what is written there
	 * could never be answered as safe.
	 */
	if (disk != NULL &&
	    (flags & MOUNT_READ_ONLY) == 0 &&
	    (disk->d_flags & DISK_READ_ONLY) == 0) {
		lost = disk_flush_lost(disk);
		if (lost != 0) {
			kern_logf("mount: %s: not mounted read-write: a cache flush of the disk failed before; attach the disk again or restart the system\n",
				  disk->d_name);
			return EROFS;
		}
	}

	/* Finds the type; "auto" without a disk has nothing to probe. */
	type = find_type(type_name, disk, &error);
	if (type == NULL) {
		if (disk == NULL && !kern_strcmp(type_name, "auto"))
			return ENXIO;
		return error;
	}

	if (!(type->fs_flags & FILESYSTEM_NODEV) && disk == NULL)
		return ENXIO;

	/* Refuses a disk that another mount already uses (BUG-065). */
	if (disk != NULL) {
		error = mount_disk_reserve(mountp, disk, (unsigned)flags);
		if (error != 0)
			return error;
	}

	/* Guards a writable disk against other claims and opens it. */
	if (disk != NULL) {
		if ((flags & MOUNT_READ_ONLY) == 0 &&
		    (disk->d_flags & DISK_READ_ONLY) == 0) {
			error = backing_mutation_begin_disk(
			    disk, 0, disk->d_block_count, NULL,
			    &mountp->m_backing_guard);
			if (error != 0) {
				mount_disk_unreserve(mountp);
				return error;
			}
		}

		check_flags = (unsigned)flags;
		if ((disk->d_flags & DISK_READ_ONLY) != 0)
			check_flags |= MOUNT_READ_ONLY;
		error = backing_claim_check_mount(disk, check_flags);
		if (error != 0) {
			backing_mutation_end(&mountp->m_backing_guard);
			mount_disk_unreserve(mountp);
			return error;
		}

		error = disk_open(disk);
		if (error != 0) {
			backing_mutation_end(&mountp->m_backing_guard);
			mount_disk_unreserve(mountp);
			return error;
		}
	}

	/* Mounts the filesystem, which must produce a root inode. */
	mountp->m_flags = (unsigned)flags;
	if (disk != NULL && (disk->d_flags & DISK_READ_ONLY) != 0)
		mountp->m_flags |= MOUNT_READ_ONLY;
	mountp->m_disk = disk;
	mountp->m_type = type;
	mountp->m_data = data;

	/*
	 * Writes out what others left of the disk, so that what a failed mount
	 * leaves is known to be its own.
	 */
	settled = 0;
	if (disk != NULL && (mountp->m_flags & MOUNT_READ_ONLY) == 0 &&
	    buf_sync != NULL && buf_write_unjournaled != NULL) {
		settled = 1;
		error = buf_sync(disk);
		if (error != 0)
			settled = 0;
		error = buf_write_unjournaled(disk);
		if (error != 0)
			settled = 0;
	}

	/* Mounts the file system. */
	error = type->mount(mountp);
	if (error != 0 || mountp->m_root == NULL) {
		/* What the mount wrote is written or given up, but for a want of memory. */
		if (settled) {
			status = write_left(mountp, disk, &left);
			if (status == 0)
				discard_left(mountp, disk, &left, "the mount failed");
		}
		if (disk != NULL)
			disk_close(disk);
		backing_mutation_end(&mountp->m_backing_guard);
		mount_disk_unreserve(mountp);
		if (error != 0)
			return error;
		return EIO;
	}

	/* An external filesystem runs callbacks without the namespace transaction gate. */
	if ((type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		mountp->m_vfs_transaction_lock = NULL;

	/* Reports the mounted filesystem. */
	return 0;
}

/* Mounts a filesystem by type name, resolving the disk from the mount data. */
static int
mount_filesystem(
	struct mount *mountp,
	const char *type_name,
	int flags,
	void *data)
{
	const struct fat_mount_args *args;
	struct disk *disk;
	unsigned i;
	int error;

	args = data;
	disk = NULL;

	/* A nodev filesystem owns the interpretation of its mount data. */
	for (i = 0; i < filesystem_count; i++) {
		if (!kern_strcmp(type_name, filesystems[i]->fs_name) &&
		    (filesystems[i]->fs_flags & FILESYSTEM_NODEV) != 0) {
			error = mount_filesystem_on_disk(mountp, type_name, NULL,
				flags, data);
			return error;
		}
	}

	/* Otherwise the data names the disk. */
	if (args != NULL && args->fspec != NULL)
		disk = disk_find(args->fspec);
	error = mount_filesystem_on_disk(mountp, type_name, disk,
	    flags, data);
	disk_release(disk);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Tests that a name is a usable single path component. */
static int
valid_component(
	const char *name)
{
	size_t length;

	/* Rejects an empty name, a dot name, or one containing a separator. */
	if (name == NULL ||
	    name[0] == '\0' ||
	    !kern_strcmp(name, ".") ||
	    !kern_strcmp(name, "..") ||
	    kern_strchr(name, '/') != NULL)
		return 0;

	/* Rejects a name longer than one path component may be. */
	length = kern_strlen(name);
	if (length > NAME_MAX)
		return 0;
	return 1;
}

/* Appends a child to a parent's child list. */
static void
link_child(
	struct mount *parent,
	struct mount *child)
{
	struct mount **link;

	link = &parent->m_children;
	while (*link != NULL)
		link = &(*link)->m_sibling;
	*link = child;
}

/* Appends a mount to the global list. */
static void
link_global(
	struct mount *mountp)
{
	struct mount **link;

	link = &mount_head;
	while (*link != NULL)
		link = &(*link)->m_next;
	*link = mountp;
}

/* Builds a mount's path and name from its parent directory's mount and the entry name. */
static int
set_mount_path(
	struct mount *mountp,
	const struct path *directory,
	const char *name)
{
	struct cwdinfo context;
	char *base;
	size_t base_length, name_length = kern_strlen(name);
	int error;

	/* Takes the buffer the covered directory's path is built in. */
	base = kern_path_buffer_get();
	if (base == NULL)
		return ENOMEM;

	/* Resolves the covered directory to an absolute path. */
	kern_memset(&context, 0, sizeof(context));
	spin_init(&context.lock, LOCK_RANK_PROCESS_RESOURCE, "mount path");
	path_set(&context.root, root_mount, root_mount->m_root);
	path_set(&context.cwd, directory->p_mount, directory->p_inode);
	error = fs_getcwd(&context, base, KERN_PATH_BUFFER_BYTES);
	path_release(&context.cwd);
	path_release(&context.root);
	if (error != 0) {
		kern_path_buffer_put(base);
		return error;
	}

	/* Refuses a mount point whose path would not fit. */
	base_length = kern_strlen(base);
	if (base_length + (base_length > 1U ? 1U : 0U) + name_length >=
	    sizeof(mountp->m_path)) {
		kern_path_buffer_put(base);
		return ENAMETOOLONG;
	}

	/* Joins the directory and the name into the mount's path. */
	kern_strcpy(mountp->m_path, base);
	if (base_length > 1U)
		kern_strcat(mountp->m_path, "/");
	kern_strcat(mountp->m_path, name);
	kern_strcpy(mountp->m_name, name);

	/* Gives the buffer back. */
	kern_path_buffer_put(base);

	/* Reports the recorded path. */
	return 0;
}

/*
 * Shows an adoptable private mount where a mount of its disk asks for it.
 *
 * Reports ENOENT when no adoptable private mount holds the named disk, so
 * that the caller mounts normally; 0 when the private mount's root is now
 * bound under the name; EBUSY when the request does not fit the mount the
 * kernel holds (another type, or read-only over a writable mount, which a
 * bind could not enforce).
 */
static int
mount_adopt_private(
	const char *type_name,
	int flags,
	void *data,
	const struct path *parent,
	const char *name)
{
	const struct fat_mount_args *args;
	const struct filesystem_type *type;
	struct mount *held;
	struct mount *other;
	struct disk *disk;
	struct path source;
	unsigned long irq;
	unsigned index;
	int probe_error;
	int differs;
	int error;

	/* A request that names no disk has nothing to adopt. */
	args = data;
	if (type_name == NULL || args == NULL || args->fspec == NULL)
		return ENOENT;

	/* A nodev filesystem reads its data as something else. */
	for (index = 0; index < filesystem_count; index++) {
		differs = kern_strcmp(type_name, filesystems[index]->fs_name);
		if (differs != 0)
			continue;
		if ((filesystems[index]->fs_flags & FILESYSTEM_NODEV) != 0)
			return ENOENT;
	}

	/* Finds the disk the request names. */
	disk = disk_find(args->fspec);
	if (disk == NULL)
		return ENOENT;

	/* Looks for an adoptable private mount of exactly that disk. */
	held = NULL;
	irq = spin_lock_irqsave(&namespace_lock);

	/* Takes the first live one, with a reference. */
	for (index = 0; index < MOUNT_MAX; index++) {
		other = &mounts[index];
		if (!mount_used[index] || other->m_disk != disk)
			continue;
		if (other->m_state != MOUNT_STATE_LIVE)
			continue;
		if ((other->m_internal_flags & MOUNT_ADOPTABLE_INTERNAL) == 0)
			continue;
		mount_ref(other);
		held = other;
		break;
	}

	/* Lets other mounts proceed. */
	spin_unlock_irqrestore(&namespace_lock, irq);

	/* No boot filesystem holds the disk: an ordinary mount follows. */
	if (held == NULL) {
		disk_release(disk);
		return ENOENT;
	}

	/* The requested type has to be the one the kernel mounted. */
	type = find_type(type_name, disk, &probe_error);
	disk_release(disk);
	error = 0;
	if (type != held->m_type)
		error = EBUSY;

	/* A read-only request over a writable mount cannot be honoured. */
	if ((flags & MOUNT_READ_ONLY) != 0 &&
	    (held->m_flags & MOUNT_READ_ONLY) == 0)
		error = EBUSY;

	/* Binds the private mount's root under the name. */
	if (error == 0) {
		path_init(&source);
		path_set(&source, held, held->m_root);
		error = mount_bind_at(&source, parent, name, NULL);
		path_release(&source);
	}

	/* The bind holds its own reference; the lookup's goes. */
	mount_release(held);

	/* Reports why the adoption was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the kernel's boot filesystem is visible under the name. */
	return 0;
}

/*
 * Tells which filesystem a namespace entry stands for when everything is
 * synced; the caller holds the namespace lock.
 *
 * A mount stands for itself.  A bind of a public mount stands for nothing,
 * because its source is an entry of its own.  A bind of a private mount
 * (the kernel's boot slots shown at /boot/bootN, or an fstab /boot/esp
 * that adopted one) stands for that private mount, synced once however
 * many entries show it.
 */
static struct mount *
mount_sync_target(
	struct mount *mountp)
{
	struct mount *source;
	int private;

	/* A mount that is no bind is its own filesystem. */
	source = mountp->m_bind_source;
	if (source == NULL)
		return mountp;

	/* A bind of a public mount is synced through that mount. */
	private = mount_is_private(source);
	if (!private)
		return NULL;

	/* Succeeded: the bind stands for the private mount behind it. */
	return source;
}

/* Flushes every live non-bind mount, private or not; a final flush forgives a medium that is gone. */
static int
mount_sync_every(
	int final)
{
	struct mount *snapshot[MOUNT_MAX];
	unsigned count;
	unsigned index;
	unsigned long irq;
	struct mount *mountp;
	struct mount *target;
	const char *type_name;
	int first_error;
	int error;
	int media_error;
	int private;
	int gave_up;
	int taken;

	count = 0;
	first_error = 0;
	irq = spin_lock_irqsave(&namespace_lock);

	/*
	 * The private mounts no bind shows are written too.  The pages of an
	 * overlay's files and the record of their failures are its upper
	 * volume's, which the overlay's own sync does not write or read.  They
	 * come first, so that a volume on a loop disk is written before the
	 * volume that holds its image.
	 */
	for (index = 0; index < MOUNT_MAX; index++) {
		mountp = &mounts[index];
		if (!mount_used[index] || mountp->m_state != MOUNT_STATE_LIVE)
			continue;
		private = mount_is_private(mountp);
		if (!private)
			continue;
		mount_ref(mountp);
		snapshot[count++] = mountp;
	}

	/* References keep the snapshot valid while slow filesystem sync runs. */
	for (mountp = mount_head; mountp != NULL && count < MOUNT_MAX;
	     mountp = mountp->m_next) {
		if (mountp->m_state != MOUNT_STATE_LIVE)
			continue;

		/* Picks the filesystem this entry stands for, once. */
		target = mount_sync_target(mountp);
		if (target == NULL)
			continue;
		taken = 0;
		for (index = 0; index < count; index++) {
			if (snapshot[index] == target)
				taken = 1;
		}

		/* Skips a filesystem an earlier entry already stands for. */
		if (taken)
			continue;
		mount_ref(target);
		snapshot[count++] = target;
	}

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* A shutdown writes the volumes that take their data before the failing ones. */
	if (final)
		mount_order_by_failure(snapshot, count);

	/* Syncs each mount and drops its reference. */
	for (index = 0; index < count; index++) {
		/* A volume the shutdown gave up is left alone from then on. */
		gave_up = 0;
		if (final)
			gave_up = shutdown_limit_gave_up(snapshot[index]);
		if (gave_up) {
			mount_release(snapshot[index]);
			continue;
		}

		/* What a shutdown charges the volume for failing starts here. */
		if (final)
			shutdown_limit_volume(snapshot[index]);
		media_error = 0;
		error = mount_sync(snapshot[index]);

		/*
		 * A failed sync is named, since the caller sees only the
		 * first error and a shutdown waits on it.
		 */
		if (error != 0) {
			type_name = "no type";
			if (snapshot[index]->m_type != NULL)
				type_name = snapshot[index]->m_type->fs_name;
			kern_logf("mount: the sync of %s (%s) failed: error %d\n",
				  snapshot[index]->m_path,
				  type_name,
				  error);
		}

		/*
		 * Nothing written later can save what was meant for a medium
		 * that is gone.  The medium is looked at after the sync, so one
		 * that went during it counts, and also when the file system
		 * answered success.
		 */
		if (final)
			media_error = mount_media_status(snapshot[index]);
		if (media_error != 0) {
			kern_logf("mount: the medium of %s is gone; what it had not taken is lost\n",
				  snapshot[index]->m_path);
			error = 0;
		}

		/* A volume that had its time is left behind, and holds the shutdown no more. */
		if (final) {
			error = shutdown_limit_settle(snapshot[index], error);
			mount_leave_behind(snapshot[index], media_error != 0);
		}

		/* The first failure is what the caller is told. */
		if (first_error == 0 && error != 0)
			first_error = error;
		mount_release(snapshot[index]);
	}

	/* Reports the first error. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every volume that counts is written out. */
	return 0;
}

/*
 * Reports the errno of a volume whose medium is gone, or 0 while the medium is
 * there.  An overlay has no disk of its own and is asked for the one that
 * holds its files; a volume that no disk holds has no medium to lose.
 */
static int
mount_media_status(
	struct mount *mountp)
{
	struct disk *disk;
	int error;

	/* Its own disk, or the one below it. */
	disk = mountp->m_disk;
	if (disk == NULL && mountp->m_type != NULL && mountp->m_type->storage != NULL)
		disk = mountp->m_type->storage(mountp);
	if (disk == NULL)
		return 0;

	/* Reports a medium that is gone. */
	error = disk_media_status(disk);
	if (error != 0)
		return error;

	/* Succeeded: the medium is there. */
	return 0;
}

/*
 * Puts the volumes with no record of a failure before the others, keeping the
 * order within each group; each volume is asked once, as a failing sync
 * changes the answer.
 */
static void
mount_order_by_failure(
	struct mount **snapshot,
	unsigned count)
{
	struct mount *mountp;
	unsigned first;
	unsigned index;
	unsigned move;
	int failed;

	/* Moves each volume without a record up behind those already there. */
	first = 0;
	for (index = 0; index < count; index++) {
		mountp = snapshot[index];
		failed = mount_failed_before(mountp);
		if (failed)
			continue;
		for (move = index; move > first; move--)
			snapshot[move] = snapshot[move - 1U];
		snapshot[first] = mountp;
		first++;
	}
}

/*
 * Tells whether a volume has a record of a failure: it failed at the last
 * preparation of the shutdown, or a write of it failed once.
 */
static int
mount_failed_before(
	struct mount *mountp)
{
	struct io_error_snapshot snapshot;
	int failed;

	/* The shutdown's last preparation failed on it. */
	failed = shutdown_limit_failed(mountp);
	if (failed)
		return 1;

	/* A kernel without the records of failures has nothing more to ask. */
	if (io_error_snapshot == NULL)
		return 0;

	/* A write of the mount that failed once stays on its record. */
	io_error_snapshot(&mountp->m_write_error, &snapshot);
	if (snapshot.sequence != 0)
		return 1;

	/* Succeeded: nothing of it has failed. */
	return 0;
}

/*
 * Drops what a volume the shutdown gave up still holds, and says once in the
 * log what it cost.
 */
static void
mount_leave_behind(
	struct mount *mountp,
	int medium_gone)
{
	int gave_up;

	/* Only a volume given up, and not told of yet. */
	gave_up = shutdown_limit_gave_up(mountp);
	if (!gave_up || mountp->m_shutdown.told)
		return;

	/*
	 * A stopped volume refuses every page: one more pass drops them all,
	 * without a barrier for each file, which would wait for the disk again.
	 */
	if (vm_object_writeback_mount != NULL && mountp->m_type != NULL && mountp->m_type->stop != NULL)
		(void)vm_object_writeback_mount(mountp, NULL, 0);

	/* A volume already named as gone with its medium is not named a second time. */
	if (medium_gone)
		mountp->m_shutdown.told = 1;
	shutdown_limit_tell(mountp);
}

/*
 * Names the source of a bind of a private mount in a mount listing.
 *
 * The kernel's own boot filesystems are private mounts shown through a
 * bind (/boot/bootN, an fstab /boot/esp); their disk is what a reader
 * wants to see.  A private mount without a disk stays "(private)".
 */
static void
mount_info_private_source(
	struct kern_mount_info *info,
	const struct mount *source)
{
	size_t length;

	/* A private mount without a disk has no name to show. */
	if (source->m_disk == NULL) {
		kern_strcpy(info->source, "(private)");
		return;
	}

	/* Names the disk as its /dev path, cut to the field. */
	kern_strcpy(info->source, "/dev/");
	length = kern_strlen(info->source);
	kern_strncpy(info->source + length, source->m_disk->d_name,
	    sizeof(info->source) - length - 1U);
	info->source[sizeof(info->source) - 1U] = '\0';
}

/* Tests that a private-mount path is relative with no empty, dot, or dot-dot components. */
static MOUNT_HIGH int
valid_private_path(
	const char *path)
{
	const char *component;
	const char *cursor;

	/* Rejects a missing, empty, or absolute path. */
	component = path;
	if (path == NULL || path[0] == '\0' || path[0] == '/')
		return 0;

	/* Checks each component up to a slash or the terminator. */
	for (cursor = path;; cursor++) {
		if (*cursor != '/' && *cursor != '\0')
			continue;
		if (cursor == component ||
		    (cursor - component == 1 && component[0] == '.') ||
		    (cursor - component == 2 &&
		     component[0] == '.' &&
		     component[1] == '.'))
			return 0;
		if (*cursor == '\0')
			return 1;
		component = cursor + 1;
	}
}

/* Removes a mount from its parent's child list. */
static void
unlink_child(
	struct mount *mountp)
{
	struct mount **link;

	/* The root has no parent. */
	if (mountp->m_parent == NULL)
		return;

	/* Splices the mount out of the sibling list. */
	for (link = &mountp->m_parent->m_children; *link != NULL;
	     link = &(*link)->m_sibling) {
		if (*link == mountp) {
			*link = mountp->m_sibling;
			return;
		}
	}
}

/*
 * Writes a mount's dirty pages before its unmount.  The files of a stopped
 * volume get no barrier: there is nothing one could make durable, and each
 * would wait for the failing disk or keep the volume mounted.
 */
static int
sync_pages(
	struct mount *mountp)
{
	int stopped;
	int error;

	/* Hands the pages over, with each file's barrier while the volume takes writes. */
	error = 0;
	stopped = mount_stopped(mountp);
	if (stopped) {
		if (vm_object_writeback_mount != NULL)
			error = vm_object_writeback_mount(mountp, NULL, 0);
	} else if (vm_object_sync_mount_buffer != NULL) {
		error = vm_object_sync_mount_buffer(mountp, NULL, 0);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Notes that an unmount failed because its volume stopped, and returns the
 * error to answer with.  A refusal that passes says nothing of the volume.
 */
static int
unmount_failed(
	struct mount *mountp,
	int error)
{
	struct io_error_snapshot snapshot;
	int stopped;
	int passes;

	/* Leaves a success, and a failure that is not the volume's stop, as it is. */
	passes = 0;
	if (io_error_passes != NULL)
		passes = io_error_passes(error);
	if (error == 0 || passes)
		return error;
	stopped = mount_stopped(mountp);
	if (!stopped)
		return error;

	/* The stop is told now, with the failures the mount has met so far. */
	mountp->m_unmount_told = 1;
	if (io_error_snapshot != NULL && io_error_observe != NULL) {
		io_error_snapshot(&mountp->m_write_error, &snapshot);
		(void)io_error_observe(&snapshot, &mountp->m_write_error_cursor);
	}

	/* A stopped volume was not mounted read-only: its changes may be lost. */
	if (error == EROFS)
		return EIO;

	/* Reports the failure. */
	return error;
}

/* Fails the first unmount of a stopped volume; a private mount has nobody to tell. */
static int
unmount_tell(
	struct mount *mountp)
{
	int stopped;
	int private;
	int error;

	/* Says it once, and to nobody where there is nobody to tell. */
	private = mount_is_private(mountp);
	if (mountp->m_unmount_told || private)
		return 0;

	/* Only a volume that stopped is said to have. */
	stopped = mount_stopped(mountp);
	if (stopped) {
		/* Tells the log and the caller. */
		kern_logf("mount: %s: the volume had stopped taking writes and changes may be lost; the unmount fails once to say so, and the next one goes on\n",
			  mountp->m_path);
		error = unmount_failed(mountp, EIO);

		/* Fails this one unmount. */
		return error;
	}

	/* Succeeded: there was nothing to tell. */
	return 0;
}

/*
 * Writes what a volume left in the cache, for a bounded time.  Returns ENOMEM
 * when a want of memory alone kept some of it from the disk, and 0 otherwise:
 * what the disk did not take is the caller's to discard.
 */
static int
write_left(
	struct mount *mountp,
	struct disk *disk,
	struct unmount_left *left)
{
	/* Starts the account of the last writes. */
	kern_memset(left, 0, sizeof(*left));
	left->written = 1;
	if (buf_write_left == NULL)
		return 0;

	/* Writes the lines, and names a flush that failed after them. */
	buf_write_left(disk, BUF_LAST_WRITE_MS, &left->buf);
	if (left->buf.flush_error != 0) {
		kern_logf("mount: %s: %s failed the cache flush after the last writes (error %d)\n",
			  mountp->m_path, disk->d_name, left->buf.flush_error);
	}

	/* A want of memory is worth another try later. */
	if (left->buf.no_memory)
		return ENOMEM;

	/* Succeeded, or the disk took no more. */
	return 0;
}

/*
 * Writes what a stopped volume left, and its closed transaction when the disk
 * took all of that.  Returns ENOMEM when memory was short, and 0 otherwise.
 */
static int
write_last(
	struct mount *mountp,
	struct unmount_left *left)
{
	int error;

	/* Writes the lines. */
	error = write_left(mountp, mountp->m_disk, left);

	/* Seals the transaction only behind lines the disk took, every one. */
	if (error == 0 &&
	    left->buf.ended == 0 &&
	    left->buf.failed == 0 &&
	    left->buf.flush_error == 0) {
		mountp->m_unmount_last = UNMOUNT_LAST_JOURNAL;
		error = mount_sync_backend(mountp);
		mountp->m_unmount_last = 0;
	}

	/* What the disk refused is discarded with the mount. */
	if (error != ENOMEM)
		return 0;

	/* Keeps the volume mounted: the disk may take the rest once there is memory. */
	kern_logf("mount: %s: memory was short for the last writes; the volume stays mounted\n",
		  mountp->m_path);
	return ENOMEM;
}

/* Gives up what a volume that goes away left unwritten, and says how much. */
static void
discard_left(
	struct mount *mountp,
	struct disk *disk,
	struct unmount_left *left,
	const char *why)
{
	uint64_t metadata;
	int error;

	/* A kernel without the block cache has nothing to give up. */
	if (buf_discard_dirty == NULL)
		return;

	/* Takes the lines out of the cache's unwritten ones. */
	error = buf_discard_dirty(disk, &left->buf);
	if (error != 0) {
		kern_logf("mount: %s: what %s had not taken could not be discarded (error %d)\n",
			  mountp->m_path, disk->d_name, error);
	}

	/* Says how much was lost; a journal's own copies are metadata. */
	metadata = left->buf.metadata + left->buf.journal;
	if (left->buf.content != 0 || metadata != 0) {
		kern_logf("mount: %s: at least %llu bytes of files and %llu of metadata that %s had not taken are discarded, as %s\n",
			  mountp->m_path,
			  (unsigned long long)left->buf.content,
			  (unsigned long long)metadata,
			  disk->d_name,
			  why);
	}
}

/* Checks that a mount can be destroyed and asks its filesystem to prepare. */
static int
prepare_filesystem_destroy(
	struct mount *mountp,
	unsigned expected_refs,
	struct unmount_left *left)
{
	int stopped;
	int passes;
	int status;
	int error;

	/* Children or extra references keep the mount busy. */
	if (mountp == NULL ||
	    mountp->m_children != NULL ||
	    refcount_load(&mountp->m_refs) != expected_refs)
		return EBUSY;

	/* Drops the name cache, checks the inodes, and syncs. */
	namecache_purge_mount(mountp);
	error = inode_cache_mount_busy(mountp);
	if (error != 0)
		return error;

	/* Syncs the mount; a volume that had stopped leaves its disk to the writes below. */
	stopped = mount_stopped(mountp);
	if (stopped)
		mountp->m_unmount_last = UNMOUNT_LAST_QUIET;
	error = mount_sync(mountp);
	mountp->m_unmount_last = 0;

	/*
	 * Writes what a stopped volume left, before its journal goes away: the
	 * closed transaction cannot be sealed any more after that.  An unmount
	 * that fails below has written it too, for a user who takes the medium
	 * away then.
	 */
	status = 0;
	if (stopped)
		status = write_last(mountp, left);

	/*
	 * A stopped volume's sync writes nothing here, so its failure is one the
	 * mount has on record.  Once an unmount has told of the stop, those met
	 * since are in the log: they fail no other unmount, or a disk that goes
	 * on failing between two tries would keep the volume mounted for good.
	 */
	passes = 0;
	if (error != 0 && io_error_passes != NULL)
		passes = io_error_passes(error);
	if (stopped && mountp->m_unmount_told && !passes)
		error = 0;

	/* Reports the failure of the sync. */
	if (error != 0) {
		error = unmount_failed(mountp, error);
		return error;
	}

	/* A stopped volume fails one unmount, whatever the disk took just now. */
	error = unmount_tell(mountp);
	if (error != 0)
		return error;

	/* Keeps the volume mounted while memory alone is short. */
	if (status != 0)
		return status;

	/* Lets the filesystem refuse. */
	if (mountp->m_type != NULL && mountp->m_type->prepare_unmount != NULL)
		error = mountp->m_type->prepare_unmount(mountp);
	else
		error = 0;

	/* Reports the failure. */
	if (error != 0) {
		error = unmount_failed(mountp, error);
		return error;
	}

	/* The volume may have stopped just now. */
	error = unmount_tell(mountp);
	if (error != 0)
		return error;

	/* A private mount goes on at once, so what it left is written here. */
	stopped = mount_stopped(mountp);
	if (stopped && !left->written) {
		error = write_last(mountp, left);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Releases a mount's root inode, inodes, filesystem, and disk. */
static void
finalize_filesystem_destroy(
	struct mount *mountp,
	struct unmount_left *left)
{
	int stopped;
	int status;

	/* No refusal remains: drop filesystem directory owners before inode purge. */
	inode_cache_retire_namespace(mountp);

	if (mountp->m_root != NULL) {
		inode_release(mountp->m_root);
		mountp->m_root = NULL;
	}

	inode_cache_purge_mount(mountp);

	/* Asks before the file system frees the state that answers. */
	stopped = mount_stopped(mountp);
	if (mountp->m_type != NULL && mountp->m_type->unmount != NULL)
		mountp->m_type->unmount(mountp);
	if (mountp->m_disk != NULL) {
		/*
		 * Gives up what the disk did not take while the disk is still
		 * open: its partition cannot go away, nor another mount take
		 * the range.  No refusal is possible here, so a volume that
		 * stopped only now has its last writes tried once.
		 */
		status = disk_media_status(mountp->m_disk);
		if (status != 0) {
			discard_left(mountp, mountp->m_disk, left, "its medium is gone");
		} else if (stopped) {
			if (!left->written)
				(void)write_left(mountp, mountp->m_disk, left);
			discard_left(mountp, mountp->m_disk, left, "the volume had stopped");
		}
		disk_close(mountp->m_disk);
		mountp->m_disk = NULL;
	}
}

/* The caller owns the transaction; release references after dropping spin. */
static void
detach_mount(
	struct mount *mountp)
{
	unsigned long irq = spin_lock_irqsave(&namespace_lock);

	/* Takes the mount out of the namespace. */
	unlink_child(mountp);
	unlink_global(mountp);
	mountp->m_state = MOUNT_STATE_DEAD;

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Uncovers the directory the mount was over. */
	path_release(&mountp->m_cover);
	if (mountp->m_covered_inode != NULL) {
		inode_release(mountp->m_covered_inode);
		mountp->m_covered_inode = NULL;
	}
}

/*
 * The transaction gate covers both admission and every filesystem mutation.
 * A PREPARING child reserves its name and anchors while mount I/O runs with
 * the gate released. Readers see EBUSY, never an uninitialized root inode.
 */
static int
reserve_mount(
	struct mount *mountp,
	const struct path *directory,
	const char *name,
	const struct inode *expected)
{
	struct componentname component = { name, kern_strlen(name), 0 };
	struct path existing;
	unsigned long irq;
	int error;

	/* Requires a live namespace and a live directory to mount over. */
	irq = spin_lock_irqsave(&namespace_lock);

	error = directory->p_mount->m_state == MOUNT_STATE_LIVE &&
	    root_mount != NULL && root_mount->m_state == MOUNT_STATE_LIVE ?
	    0 : EBUSY;

	spin_unlock_irqrestore(&namespace_lock, irq);

	if (error != 0)
		return error;
	if ((directory->p_inode->i_flags & INODE_DEAD) != 0)
		return ENOENT;

	/* Refuses a name another mount already occupies. */
	error = mount_lookup_child(directory, &component, &existing);
	if (error == 0) {
		path_release(&existing);
		return EBUSY;
	}

	if (error != ENOENT)
		return error;

	/* Records the mount's path and the inode it covers. */
	error = set_mount_path(mountp, directory, name);
	if (error != 0)
		return error;
	error = inode_lookup(directory->p_inode, &component,
	    &mountp->m_covered_inode);
	if (error != 0 && error != ENOENT)
		return error;

	/* A public mount must still cover the directory admitted by name lookup. */
	if (expected != NULL && !same_inode(mountp->m_covered_inode, expected)) {
		inode_release(mountp->m_covered_inode);
		mountp->m_covered_inode = NULL;
		return EAGAIN;
	}

	/* Publishes the mount in the namespace. */
	path_set(&mountp->m_cover, directory->p_mount, directory->p_inode);
	mountp->m_parent = directory->p_mount;
	irq = spin_lock_irqsave(&namespace_lock);

	link_child(directory->p_mount, mountp);
	link_global(mountp);

	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Reports the reserved mount point. */
	return 0;
}

/* Joins the shared namespace transaction gate unless the caller already owns it. */
static int
namespace_gate_join(
	void)
{
	int owned;

	/* Leaves an already-owned gate alone so only the outermost owner releases it. */
	owned = mutex_owned(&namespace_transaction);
	if (owned != 0)
		return 0;

	/* Acquires the shared namespace transaction gate directly. */
	mutex_lock(&namespace_transaction);

	/* Succeeded: this caller acquired the gate. */
	return 1;
}

/* Releases the shared namespace transaction gate acquired by namespace_gate_join(). */
static void
namespace_gate_leave(
	void)
{
	/* Releases the shared namespace transaction mutex directly. */
	mutex_unlock(&namespace_transaction);
}

/* Reports whether a mount belongs to a FILESYSTEM_EXTERNAL type. */
static int
mount_is_external(
	const struct mount *mountp)
{
	/* Rejects a missing mount or filesystem type. */
	if (mountp == NULL || mountp->m_type == NULL)
		return 0;

	/* External filesystems carry FILESYSTEM_EXTERNAL on their type. */
	if ((mountp->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return 1;

	/* Any other mount runs inside the kernel. */
	return 0;
}

/* Compares canonical inode identities within one filesystem. */
static int
same_inode(
	const struct inode *left,
	const struct inode *right)
{
	return left != NULL && right != NULL && (left == right ||
	    (left->i_mount == right->i_mount && left->i_ino == right->i_ino));
}

/* Removes a mount from the global attachment list. */
static void
unlink_global(
	struct mount *mountp)
{
	struct mount **link;

	for (link = &mount_head; *link != NULL; link = &(*link)->m_next)
		if (*link == mountp) {
			*link = mountp->m_next;
			return;
		}
}

/* Joins optional readers before reversible writeback and filesystem teardown. */
static int
mount_io_quiesce(
	struct mount *mountp,
	struct mount_io_boundary *boundary)
{
	return mount_io_quiesce_mode(mountp, boundary, 0);
}

static int
mount_io_quiesce_mode(
	struct mount *mountp,
	struct mount_io_boundary *boundary,
	int revoked)
{
	int error;

	/* Requires both halves of each optional lifecycle provider before changing state. */
	if (readahead_boundary_begin != NULL && readahead_boundary_end == NULL)
		return EOPNOTSUPP;
	if (writeback_unmount_begin != NULL && writeback_unmount_finish == NULL)
		return EOPNOTSUPP;
	if (readahead_boundary_begin != NULL) {
		error = readahead_boundary_begin(&boundary->readahead, mountp);
		if (error != 0)
			return error;
	}

	/* Keeps the read gate closed while writeback pauses and drains the same mount. */
	if (writeback_unmount_begin != NULL) {
		if (revoked)
			error = writeback_unmount_begin_revoked(mountp, &boundary->writeback);
		else
			error = writeback_unmount_begin(mountp, &boundary->writeback);
		if (error != 0) {
			if (readahead_boundary_end != NULL)
				readahead_boundary_end(&boundary->readahead);
			return error;
		}
	}

	return 0;
}

/* Restores an aborted mount boundary or releases a successfully quiesced identity. */
static void
mount_io_finish(
	struct mount_io_boundary *boundary,
	int committed)
{
	/* Restores writeback before admitting fresh optional readers after rollback. */
	if (writeback_unmount_finish != NULL)
		writeback_unmount_finish(&boundary->writeback, committed);
	if (readahead_boundary_end != NULL)
		readahead_boundary_end(&boundary->readahead);
}

/* Reserves the admitted target before filesystem preparation can yield. */
static int
mount_at_target(
	const char *type_name,
	const struct path *directory,
	const char *name,
	int flags,
	void *data,
	struct mount **result,
	const struct inode *expected)
{
	struct mount *mountp;
	unsigned long irq;
	int external;
	int error;
	int entered;

	/* Rejects a missing type, a non-directory, or an unusable name. */
	if (type_name == NULL ||
	    directory == NULL ||
	    directory->p_mount == NULL ||
	    directory->p_inode == NULL ||
	    directory->p_inode->i_type != INODE_DIR ||
	    !valid_component(name))
		return EINVAL;

	/* Refuses mounting under an external filesystem before taking the gate. */
	external = mount_is_external(directory->p_mount);
	if (external)
		return EOPNOTSUPP;
	external = mount_is_external(directory->p_inode->i_mount);
	if (external)
		return EOPNOTSUPP;

	/* Allocates a slot before reserving its name under the transaction. */
	mountp = mount_alloc();
	if (mountp == NULL)
		return ENOSPC;
	entered = namespace_gate_join();
	error = reserve_mount(mountp, directory, name, expected);
	if (entered)
		namespace_gate_leave();
	if (error != 0)
		goto fail;
	error = mount_filesystem(mountp, type_name, flags, data);
	entered = namespace_gate_join();
	if (error != 0) {
		detach_mount(mountp);
		if (entered)
			namespace_gate_leave();
		goto fail;
	}

	irq = spin_lock_irqsave(&namespace_lock);

	mountp->m_state = MOUNT_STATE_LIVE;

	spin_unlock_irqrestore(&namespace_lock, irq);

	inode_dir_changed(directory->p_inode);

	/* Gives the reservation back while nothing can take the mount and its slot away. */
	backing_mutation_end(&mountp->m_backing_guard);
	if (entered)
		namespace_gate_leave();

	/* Starts the delayed write-back the file system asks for by default. */
	mount_writeback_default(mountp);

	if (result != NULL)
		*result = mountp;

	/* Reports the mounted filesystem. */
	return 0;
fail:
	mount_free(mountp);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Consumes one held reference; only precommit refusals can restore admission. */
static int
unmount_revoked_owned(
	struct mount *mountp)
{
	struct mount_io_boundary boundary = { 0 };
	struct unmount_left left = { 0 };
	unsigned long irq;
	unsigned expected;
	unsigned vm_refs;
	unsigned dirty_inodes;
	uint64_t dirty_bytes;
	int error;
	int entered;
	int reserved;

	reserved = 0;
	error = EOPNOTSUPP;
	if (mountp->m_disk == NULL || mountp->m_type == NULL ||
	    mountp->m_type->prepare_unmount_revoked == NULL ||
	    mountp->m_type->commit_unmount_revoked == NULL)
		goto out;
	if (vm_object_discard_mount_refs == NULL || vm_object_discard_mount == NULL ||
	    writeback_unmount_begin == NULL || writeback_unmount_begin_revoked == NULL ||
	    writeback_unmount_finish == NULL || readahead_boundary_begin == NULL ||
	    readahead_boundary_end == NULL)
		goto out;
	error = EINVAL;
	if (disk_media_status(mountp->m_disk) == 0)
		goto out;
	error = EBUSY;
	if (mountp == root_mount || mount_is_private(mountp) ||
	    (mountp->m_internal_flags & MOUNT_BIND_INTERNAL) != 0)
		goto out;

	/* Join optional reads and writes without trying to sync the lost medium. */
	error = mount_io_quiesce_mode(mountp, &boundary, 1);
	if (error != 0)
		goto out;

	entered = namespace_gate_join();
	irq = spin_lock_irqsave(&namespace_lock);
	error = EBUSY;
	if (mountp->m_state == MOUNT_STATE_LIVE && mountp->m_children == NULL) {
		mountp->m_state = MOUNT_STATE_DYING;
		reserved = 1;
		error = 0;
	}
	spin_unlock_irqrestore(&namespace_lock, irq);
	if (entered)
		namespace_gate_leave();
	if (error != 0)
		goto out;

	/* Drop reconstructible lookup cache owners before counting external users. */
	namecache_purge_mount(mountp);
	error = vm_object_discard_mount_refs(mountp, NULL, &vm_refs);
	if (error != 0)
		goto out;
	expected = 2U;
	if (boundary.writeback.mount != NULL)
		expected++;
	if (vm_refs > UINT_MAX - expected) {
		error = EBUSY;
		goto out;
	}
	expected += vm_refs;
	irq = spin_lock_irqsave(&namespace_lock);
	error = refcount_load(&mountp->m_refs) == expected ? 0 : EBUSY;
	spin_unlock_irqrestore(&namespace_lock, irq);
	if (error != 0)
		goto out;
	error = inode_cache_mount_revoked_check(mountp);
	if (error != 0)
		goto out;
	error = mountp->m_type->prepare_unmount_revoked(mountp);
	if (error != 0)
		goto out;

	/* Every refusal is behind us. No write, sync or clean-superblock claim. */
	mountp->m_type->commit_unmount_revoked(mountp);
	dirty_inodes = inode_cache_discard_mount_dirty(mountp);
	error = vm_object_discard_mount(mountp, &dirty_bytes);
	if (error != 0)
		HAL_FATAL("revoked unmount lost exclusive VM ownership");
	kern_logf("unmount: %s: revoked medium discarded; VM dirty bytes=%llu, dirty inodes=%u\n",
	    mountp->m_path, (unsigned long long)dirty_bytes, dirty_inodes);

	/* The clean lines of the disk go with the disk. */
	mount_io_finish(&boundary, 1);
	finalize_filesystem_destroy(mountp, &left);
	entered = namespace_gate_join();
	inode_dir_changed(mountp->m_cover.p_inode);
	detach_mount(mountp);
	if (entered)
		namespace_gate_leave();
	mount_release(mountp);
	mount_free(mountp);
	return 0;

out:
	if (reserved) {
		entered = namespace_gate_join();
		irq = spin_lock_irqsave(&namespace_lock);
		mountp->m_state = MOUNT_STATE_LIVE;
		spin_unlock_irqrestore(&namespace_lock, irq);
		if (entered)
			namespace_gate_leave();
	}
	mount_io_finish(&boundary, 0);
	mount_release(mountp);
	return error;
}

/* Consumes one held mount reference on every teardown outcome. */
static int
unmount_owned(
	struct mount *mountp)
{
	struct mount_io_boundary boundary = { 0 };
	struct unmount_left left = { 0 };
	unsigned expected_refs;
	unsigned long irq;
	int error;
	int entered;

	/* Joins optional reads before draining VM ownership or counting mount references. */
	error = mount_io_quiesce(mountp, &boundary);
	if (error != 0) {
		error = unmount_failed(mountp, error);
		mount_release(mountp);
		return error;
	}

	expected_refs = 2;
	if (boundary.writeback.mount != NULL)
		expected_refs++;

	/* Preserves failed dirty owners instead of misreporting their handles as busy. */
	error = sync_pages(mountp);
	if (error != 0) {
		error = unmount_failed(mountp, error);
		mount_io_finish(&boundary, 0);
		mount_release(mountp);
		return error;
	}

	/* Drops clean cache paths before the namespace reference check. */
	if (vm_object_cache_drain != NULL)
		(void)vm_object_cache_drain(mountp);

	/* The root, a dying mount, or a busy one cannot be unmounted. */
	entered = namespace_gate_join();
	irq = spin_lock_irqsave(&namespace_lock);

	if (mountp == root_mount || mountp->m_state != MOUNT_STATE_LIVE) {
		mount_release(mountp);
		spin_unlock_irqrestore(&namespace_lock, irq);
		if (entered)
			namespace_gate_leave();
		mount_io_finish(&boundary, 0);
		return EBUSY;
	}

	if (mountp->m_children != NULL ||
	    refcount_load(&mountp->m_refs) != expected_refs) {
		/* Drops this caller's ref under namespace_lock so a peer unmount does not also see EBUSY. */
		mount_release(mountp);
		spin_unlock_irqrestore(&namespace_lock, irq);
		if (entered)
			namespace_gate_leave();
		mount_io_finish(&boundary, 0);
		return EBUSY;
	}

	/* Reserves the attachment while its filesystem completes teardown. */
	mountp->m_state = MOUNT_STATE_DYING;

	spin_unlock_irqrestore(&namespace_lock, irq);

	if (entered)
		namespace_gate_leave();
	/*
	 * Keep the DYING attachment reserved through every failure-capable step.
	 * Readers cannot acquire new references or fall through to covered data.
	 * Sync and teardown may call back through an overlay into the VFS.
	 */
	if ((mountp->m_internal_flags & MOUNT_BIND_INTERNAL) == 0) {
		error = prepare_filesystem_destroy(mountp, expected_refs, &left);
		if (error != 0) {
			entered = namespace_gate_join();
			irq = spin_lock_irqsave(&namespace_lock);
			mountp->m_state = MOUNT_STATE_LIVE;
			spin_unlock_irqrestore(&namespace_lock, irq);
			if (entered)
				namespace_gate_leave();
			mount_io_finish(&boundary, 0);
			mount_release(mountp);
			return error;
		}

		mount_io_finish(&boundary, 1);
		finalize_filesystem_destroy(mountp, &left);
	}

	mount_io_finish(&boundary, 1);
	entered = namespace_gate_join();
	inode_dir_changed(mountp->m_cover.p_inode);
	detach_mount(mountp);
	if ((mountp->m_internal_flags & MOUNT_BIND_INTERNAL) != 0 &&
	    mountp->m_root != NULL)
		inode_release(mountp->m_root);
	if (mountp->m_bind_source != NULL)
		mount_release(mountp->m_bind_source);
	if (entered)
		namespace_gate_leave();
	mount_release(mountp);
	mount_free(mountp);

	/* Reports the unmounted filesystem. */
	return 0;
}

/*
 * Records a disk as a mount's disk unless another mount already uses it.
 *
 * Two mounts of one volume keep two independent copies of the filesystem's
 * state -- its allocation maps, its journal, its caches -- and each writes
 * its own copy back, which corrupts the volume (BUG-065).  So a disk whose
 * blocks overlap another mount's disk is refused with EBUSY when either of
 * the two mounts can write; two read-only mounts only read, and may share
 * it.  A mount still being prepared or being torn down counts, since its
 * filesystem state is live.  The test and the recording are one critical
 * section, so of two mounts racing for one disk only one gets it.
 */
static int
mount_disk_reserve(
	struct mount *mountp,
	struct disk *disk,
	unsigned flags)
{
	struct mount *other;
	unsigned mount_flags;
	unsigned index;
	unsigned long irq;
	int shared;
	int busy;

	/* The flags the mount will have; a read-only disk makes it read-only. */
	mount_flags = flags;
	if ((disk->d_flags & DISK_READ_ONLY) != 0)
		mount_flags |= MOUNT_READ_ONLY;

	/* Compares the disk with every other mount's, and takes it when free. */
	busy = 0;
	irq = spin_lock_irqsave(&namespace_lock);

	/* Stops at the first other mount that shares the blocks. */
	for (index = 0; index < MOUNT_MAX; index++) {
		/* Skips a free slot, this mount, and a mount without a disk. */
		other = &mounts[index];
		if (!mount_used[index] || other == mountp)
			continue;
		if (other->m_disk == NULL)
			continue;

		/* Skips a mount that is gone or not yet started. */
		if (other->m_state != MOUNT_STATE_PREPARING &&
		    other->m_state != MOUNT_STATE_LIVE &&
		    other->m_state != MOUNT_STATE_DYING)
			continue;

		/* Two read-only mounts may share the blocks. */
		if ((mount_flags & MOUNT_READ_ONLY) != 0 &&
		    (other->m_flags & MOUNT_READ_ONLY) != 0)
			continue;

		/* Any other sharing of the blocks is refused. */
		shared = disk_shares_blocks(disk, other->m_disk);
		if (shared) {
			busy = 1;
			break;
		}
	}

	/*
	 * The recorded disk is what makes a later mount of the same blocks
	 * see this one, from now until the unmount or the failure clears it.
	 */
	if (!busy) {
		mountp->m_disk = disk;
		mountp->m_flags = mount_flags;
	}

	/* Leaves the section with the verdict made. */
	spin_unlock_irqrestore(&namespace_lock, irq);

	/* Refuses a disk another mount uses. */
	if (busy)
		return EBUSY;

	/* Succeeded: the mount holds the disk. */
	return 0;
}

/* Gives a disk back after a mount failed before it went live. */
static void
mount_disk_unreserve(
	struct mount *mountp)
{
	unsigned long irq;

	/* Clears the disk under the lock the reservation reads it under. */
	irq = spin_lock_irqsave(&namespace_lock);

	/* No disk means a later mount of the blocks is not refused. */
	mountp->m_disk = NULL;

	/* Leaves the section with the disk given back. */
	spin_unlock_irqrestore(&namespace_lock, irq);
}

/*
 * Reports whether two disks reach any of the same blocks.
 *
 * A partition and the disk it is on share blocks, as do two names for one
 * partition.  A disk whose blocks cannot be placed on one device is taken to
 * share only with itself.
 */
static int
disk_shares_blocks(
	struct disk *left,
	struct disk *right)
{
	struct disk *left_leaf;
	struct disk *right_leaf;
	uint64_t left_first;
	uint64_t left_last;
	uint64_t right_first;
	uint64_t right_last;
	int error;

	/* One disk always shares its own blocks. */
	if (left == right)
		return 1;

	/* Places each disk on the device that holds its blocks. */
	error = disk_leaf_extent(left, &left_leaf, &left_first, &left_last);
	if (error != 0)
		return 0;
	error = disk_leaf_extent(right, &right_leaf, &right_first,
	    &right_last);
	if (error != 0)
		return 0;

	/* Disks on different devices share nothing. */
	if (left_leaf != right_leaf)
		return 0;

	/* Extents that end before the other begins do not overlap. */
	if (left_last < right_first)
		return 0;
	if (right_last < left_first)
		return 0;

	/* The extents overlap. */
	return 1;
}

/* Finds the device that holds a disk's blocks and their first and last block there. */
static int
disk_leaf_extent(
	struct disk *disk,
	struct disk **leaf,
	uint64_t *first,
	uint64_t *last)
{
	struct disk *last_leaf;
	int error;

	/* An empty disk has no blocks to place. */
	if (disk->d_block_count == 0)
		return EINVAL;

	/* Places the first block. */
	error = disk_resolve_range(disk, 0, 1, leaf, first);
	if (error != 0)
		return error;

	/* Places the last block, which must be on the same device. */
	error = disk_resolve_range(disk, disk->d_block_count - 1U, 1,
	    &last_leaf, last);
	if (error != 0)
		return error;
	if (last_leaf != *leaf)
		return EINVAL;

	/* Succeeded: the disk is one extent of one device. */
	return 0;
}

/*
 * Turns on the delayed write-back of a just published mount's page writes
 * when its file system asks for it by default.
 *
 * A failure leaves the mount writing through its files, as before, and is
 * logged; root can still turn the write-back on or off for the mount.
 */
static void
mount_writeback_default(
	struct mount *mountp)
{
	int wanted;
	int error;

	/* Without the write-back module, or a file system that asks, nothing changes. */
	if (writeback_mount_set == NULL)
		return;
	if (mountp->m_type == NULL || mountp->m_type->writeback_default == NULL)
		return;

	/* Asks the file system whether this mount delays its page writes. */
	wanted = mountp->m_type->writeback_default(mountp);
	if (!wanted)
		return;

	/* Turns the write-back on, saying so when it could not be. */
	error = writeback_mount_set(mountp, 1);
	if (error != 0)
		kern_logf("mount: %s: the delayed write-back could not be turned on (error %d)\n",
		    mountp->m_path, error);
}
