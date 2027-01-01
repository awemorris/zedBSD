/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inode cache and the generic inode operations.
 *
 * Every live inode of a disk filesystem, devfs, a pipe or a socket sits in
 * one cache slot; a slot is reclaimed from an unreferenced clean inode when
 * the cache is full.  The inodes of a filesystem marked FILESYSTEM_RESIDENT
 * (tmpfs) are the files themselves: they sit on a list of their mount, take
 * no slot, and are never evicted.  The generic
 * operations validate a request, check the read-only state of the
 * mount, call the filesystem's callback, and then maintain the
 * timestamps, the directory sequence, and the name cache so that every
 * filesystem gets the same semantics.
 */

#include "kern/inode.h"
#include "kern/backing-claim.h"
#include "kern/cred.h"
#include "kern/atomic.h"
#include "kern/mount.h"
#include "kern/kmem.h"
#include "kern/namecache.h"
#include "kern/namei.h"
#include "kern/clock.h"
#include "kern/record-lock.h"
#include "kern/posix-acl.h"
#include "kern/vm-object.h"
#include <hal/hal.h>
#include <kern/kcrt.h>

#include <uapi/rename.h>
#include <uapi/errno.h>

extern int posix_acl_chmod(struct inode *inode, mode_t mode) __attribute__((weak));
extern int posix_acl_inherit(struct inode *parent, struct inode *child,
    mode_t *mode) __attribute__((weak));
extern int io_error_untold(struct io_error_state *state) __attribute__((weak));
extern int vm_object_inode_io_wait(struct inode *inode) __attribute__((weak));
extern int vm_object_inode_resize_active(struct inode *inode)
    __attribute__((weak));
extern int vm_object_resize_begin(struct inode *inode, off_t size,
    struct vm_object_resize *resize) __attribute__((weak));
extern int vm_object_resize_prepare(struct vm_object_resize *resize)
    __attribute__((weak));
extern void vm_object_resize_commit(struct vm_object_resize *resize, off_t size)
    __attribute__((weak));
extern void vm_object_resize_abort(struct vm_object_resize *resize)
    __attribute__((weak));
extern int vm_object_cache_discard_inode(struct inode *inode) __attribute__((weak));
extern int vm_object_discard_mount_refs(struct mount *, struct inode *, unsigned *)
    __attribute__((weak));

/*
 * The inodes kept in static memory for the filesystems without storage of
 * their own; more come from the heap.  A kernel for a machine of a few MiB
 * keeps fewer, since each is about 330 bytes whether used or not.
 */
#if CONFIG_KERN_SMALL_MEMORY
#define INODE_COMMON_MAX 64U
#else
#define INODE_COMMON_MAX 512U
#endif
/*
 * The inode cache's slots.  A slot holds an inode that can be evicted when
 * nothing uses it (a disk filesystem's, a device's), so this bounds how many
 * of those stay in memory.  The inodes of a FILESYSTEM_RESIDENT filesystem
 * take no slot.  A 32-bit machine keeps a smaller table, and a machine of a
 * few MiB, whose memory holds no more inodes than that, a smaller one still.
 */
#if CONFIG_KERN_SMALL_MEMORY
#define INODE_CACHE_MAX 1024U
#elif defined(HAL_ARCH_I386)
#define INODE_CACHE_MAX 4096U
#else
#define INODE_CACHE_MAX 16384U
#endif
#define VFS_BSS __attribute__((section(".vfs_bss")))
#define INODE_HIGH __attribute__((section(".hightext")))
#define INODE_CACHE_RESERVED ((struct inode *)(uintptr_t)1U)
/* How many cached inodes a filesystem with its own storage may evict for one inode. */
#define INODE_STORAGE_EVICT_MAX 4U

/*
 * Maximum parent steps walked by inode_is_ancestor().
 *
 * PATH_MAX is 4096 bytes, so any reachable path with single-character
 * directory names has at most 2048 components (PATH_MAX / 2).  Allowing
 * 4096 parent steps therefore never limits a normal filesystem tree while
 * bounding an external filesystem that invents a fresh parent on every ".."
 * lookup and defeats cycle detection.
 */
#define INODE_ANCESTOR_DEPTH_MAX 4096U

static struct inode common_pool[INODE_COMMON_MAX] VFS_BSS;
static uint8_t common_used[INODE_COMMON_MAX] VFS_BSS;
static struct inode *inode_cache[INODE_CACHE_MAX] VFS_BSS;

/*
 * The mount of each cache slot's inode, kept beside inode_cache under
 * inode_cache_lock and set whenever a slot is published or cleared.  A
 * lookup compares it before touching the inode, so it walks a dense array
 * of pointers rather than every inode in the cache.  NULL for an empty or
 * reserved slot, and for an inode without a mount.
 */
static struct mount *inode_cache_mount[INODE_CACHE_MAX] VFS_BSS;

/*
 * The index of the cache's inodes by mount and number, so that a lookup
 * does not visit every slot: one chain per bucket (as many as slots) of
 * the slots whose mount and number hash there, each link a slot plus one
 * (0 ends a chain).  Every slot that holds an inode is on the chain of the
 * number it was indexed by (inode_cache_ino), which inode_set_number keeps
 * equal to the inode's own.  Kept under inode_cache_lock.
 */
static unsigned inode_hash_head[INODE_CACHE_MAX] VFS_BSS;
static unsigned inode_hash_next[INODE_CACHE_MAX] VFS_BSS;
static ino_t inode_cache_ino[INODE_CACHE_MAX] VFS_BSS;
static uint8_t inode_cache_hashed[INODE_CACHE_MAX] VFS_BSS;
static struct spinlock inode_cache_lock = {
	{ 0 }, LOCK_RANK_INODE, "inode cache", 0, 0
};

/*
 * The inodes of every FILESYSTEM_RESIDENT mount together.
 *
 * It is what inode_cache_count() adds to the occupied slots, so that the
 * number of inodes in memory includes the files of tmpfs, which no slot
 * holds.  It rises when a resident inode joins its mount's list and falls
 * when it leaves; zero when no such mount holds a file.  Kept under
 * inode_cache_lock.
 */
static unsigned inode_resident_total;

static int inode_create_locked(struct inode *i, const struct componentname *n, const struct inode_creation_request *request, struct inode **r);
static int inode_mkdir_locked(struct inode *i, const struct componentname *n, const struct inode_creation_request *request, struct inode **r);
static int inode_mknod_locked(struct inode *i, const struct componentname *n, const struct inode_creation_request *request, struct inode **r);
static int new_name_check(struct inode *directory, const struct componentname *name);
static int inode_unlink_locked(struct inode *i, const struct componentname *n);
static int inode_rmdir_locked(struct inode *i, const struct componentname *n);
static int inode_rename_locked(struct inode *od, const struct componentname *on, struct inode *nd, const struct componentname *nn, unsigned flags);
static int inode_link_locked(struct inode *directory, const struct componentname *name, struct inode *target);
static int inode_symlink_locked(struct inode *directory, const struct componentname *name, const char *target, const struct inode_creation_request *request, struct inode **result);
static int common_index(const struct inode *inode);
static int inode_storage_take(struct mount *mountp, struct inode **result);
static int evict_filesystem_inode(const struct filesystem_type *type);
static int inode_failure_untold(struct inode *inode);
static void inode_cache_clear_slot(unsigned slot);
static unsigned inode_hash_bucket(const struct mount *mountp, ino_t ino);
static void inode_hash_insert_locked(unsigned slot);
static void inode_hash_remove_locked(unsigned slot);
static int cache_index(const struct inode *inode);
static int inode_mount_resident(const struct mount *mountp);
static void inode_resident_link_locked(struct inode *inode);
static void inode_resident_unlink_locked(struct inode *inode);
static int inode_busy_beyond_cache(const struct mount *mountp, const struct inode *inode);
static void inode_initialize(struct inode *inode, struct mount *mountp);
static void destroy_inode(struct inode *inode);
static void inode_stamp(struct inode *inode, unsigned mask);
static void inode_attributes(const struct inode *inode, struct stat *status);
static int reserve_cache_slot(struct inode **victim);
static int readonly(const struct inode *inode);
static int inode_is_external(const struct inode *inode);
static int inode_content_io_lock(struct inode *inode);
static int creation_request_valid(const struct inode_creation_request *request);
static int inode_creation_preserve_acl(struct inode *source, struct inode *child, const char *name);
static int inode_same(const struct inode *left, const struct inode *right);
static int inode_parent_step(struct inode **cursor, int *at_root);
static int inode_vm_resize_available(void);
static int inode_truncate_transaction_impl(struct inode *i, const struct inode_truncate_request *request, struct inode_truncate_result *result);
static int inode_truncate_limited_impl(struct inode *i, off_t size, uint64_t growth_limit, const struct ucred *cred, int content_change, int *limit_exceeded);
static int xattr_name_valid(const char *name);
static int inode_namespace_enter(struct inode *directory, const struct componentname *name, int creation, int *entered);

/*
 * Maps an inode type to its stat mode bits.
 */
mode_t
inode_type_mode(
	enum inode_type type)
{
	switch (type) {
	case INODE_REG:
		return S_IFREG;
	case INODE_DIR:
		return S_IFDIR;
	case INODE_BLOCK:
		return S_IFBLK;
	case INODE_CHAR:
		return S_IFCHR;
	case INODE_SYMLINK:
		return S_IFLNK;
	case INODE_SOCKET:
		return S_IFSOCK;
	case INODE_FIFO:
		return S_IFIFO;
	default:
		return 0;
	}
}

/*
 * Allocates an inode for a mount with one cache reference and one caller
 * reference.
 *
 * The inode enters the inode cache, or, when the mount's filesystem is
 * FILESYSTEM_RESIDENT, the mount's list of resident inodes, which takes no
 * cache slot.  Reports 0 and stores the inode in result.  A failure is
 * ENFILE when the table of inodes in memory is full (every cache slot is in
 * use, or the filesystem's own fixed table is), and ENOMEM when memory for
 * the inode is lacking.  Only memory can make a resident inode fail.
 */
int
inode_alloc(
	struct mount *mountp,
	struct inode **result)
{
	struct inode *inode;
	struct inode *victim;
	unsigned long irq;
	int slot;
	int resident;
	int error;

	inode = NULL;

	/* Decides whether the inode is cached in a slot or stays resident. */
	resident = inode_mount_resident(mountp);
	if (resident) {
		/* Takes storage from the filesystem, the pool, or the heap. */
		error = inode_storage_take(mountp, &inode);
		if (error != 0)
			return error;

		/* Starts the inode with the list's reference and the caller's. */
		inode_initialize(inode, mountp);

		/* Publishes the inode on its mount's list of resident inodes. */
		irq = spin_lock_irqsave(&inode_cache_lock);

		inode_resident_link_locked(inode);

		spin_unlock_irqrestore(&inode_cache_lock, irq);

		/* Succeeded: the resident inode, which no slot holds. */
		*result = inode;
		return 0;
	}

	/* Reserves a cache slot, evicting a clean inode when needed; a table with no slot to give is full. */
	slot = reserve_cache_slot(&victim);
	if (slot < 0)
		return ENFILE;
	if (victim != NULL)
		destroy_inode(victim);

	/* Takes storage from the filesystem, the pool, or the heap. */
	error = inode_storage_take(mountp, &inode);
	if (error != 0) {
		irq = spin_lock_irqsave(&inode_cache_lock);
		inode_cache_clear_slot((unsigned)slot);
		spin_unlock_irqrestore(&inode_cache_lock, irq);
		return error;
	}

	/* One cache reference and one reference returned to the caller. */
	inode_initialize(inode, mountp);
	irq = spin_lock_irqsave(&inode_cache_lock);

	/* Publishes the inode in its slot, indexed by its number (none yet). */
	inode_cache[slot] = inode;
	inode_cache_mount[slot] = mountp;
	inode->i_cache_slot = (unsigned)slot + 1U;
	inode_hash_insert_locked((unsigned)slot);

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* Succeeded: the cached inode. */
	*result = inode;
	return 0;
}

/*
 * Sets an inode's number.  An inode in the cache moves to the chain of
 * its new number in the cache's index, so that inode_get finds it by it.
 */
void
inode_set_number(
	struct inode *inode,
	ino_t ino)
{
	unsigned long irq;
	unsigned slot;

	/* Takes the cached inode off the chain of its old number, renumbers it, and indexes it again. */
	irq = spin_lock_irqsave(&inode_cache_lock);

	slot = inode->i_cache_slot;
	if (slot != 0U && slot <= INODE_CACHE_MAX && inode_cache[slot - 1U] == inode) {
		inode_hash_remove_locked(slot - 1U);
		inode->i_ino = ino;
		inode_hash_insert_locked(slot - 1U);
	} else {
		inode->i_ino = ino;
	}

	spin_unlock_irqrestore(&inode_cache_lock, irq);
}

/*
 * Removes a clean inode held only by the cache, or by its mount's list of
 * resident inodes, and destroys it.
 */
void
inode_free(
	struct inode *inode)
{
	int cindex;
	unsigned long irq;

	if (inode == NULL ||
	    refcount_load(&inode->i_refs) != 1 ||
	    (inode->i_flags & INODE_DIRTY))
		return;

	/* Rechecks the reference count under the cache lock. */
	irq = spin_lock_irqsave(&inode_cache_lock);

	/* A resident inode leaves its mount's list instead of a cache slot. */
	if (inode->i_resident) {
		if (refcount_load(&inode->i_refs) != 1) {
			spin_unlock_irqrestore(&inode_cache_lock, irq);
			return;
		}

		inode_resident_unlink_locked(inode);
		(void)refcount_put(&inode->i_refs);

		spin_unlock_irqrestore(&inode_cache_lock, irq);

		destroy_inode(inode);
		return;
	}

	cindex = cache_index(inode);
	if (cindex < 0 || refcount_load(&inode->i_refs) != 1) {
		spin_unlock_irqrestore(&inode_cache_lock, irq);
		return;
	}

	/* Takes the inode and the cache's reference out of the cache. */
	inode_cache_clear_slot((unsigned)cindex);
	(void)refcount_put(&inode->i_refs);

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	destroy_inode(inode);
}

/*
 * Finds a cached inode of a mount by number and takes a reference.
 */
int
inode_get(
	struct mount *mountp,
	ino_t ino,
	struct inode **result)
{
	unsigned i;
	unsigned link;
	unsigned long irq;
	struct inode *inode;

	/* Rejects a query without a mount or a result. */
	if (mountp == NULL || result == NULL)
		return EINVAL;

	/* Reports a live cached inode of that mount and number, from the chain of its bucket. */
	irq = spin_lock_irqsave(&inode_cache_lock);

	link = inode_hash_head[inode_hash_bucket(mountp, ino)];
	while (link != 0U) {
		/* Looks at the inode only when the slot's mount and number are the ones wanted. */
		i = link - 1U;
		link = inode_hash_next[i];
		if (inode_cache_mount[i] != mountp || inode_cache_ino[i] != ino)
			continue;
		inode = inode_cache[i];
		if (inode != NULL &&
		    inode != INODE_CACHE_RESERVED &&
		    inode->i_mount == mountp &&
		    inode->i_ino == ino &&
		    !(inode->i_flags & INODE_DEAD)) {
			inode_ref(inode);
			*result = inode;
			spin_unlock_irqrestore(&inode_cache_lock, irq);
			return 0;
		}
	}

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	return ENOENT;
}

/*
 * Takes a reference on an inode.
 */
void
inode_ref(
	struct inode *inode)
{
	if (inode != NULL)
		refcount_get(&inode->i_refs);
}

/*
 * Drops a reference on an inode, freeing a dead one the cache alone
 * still holds.
 */
void
inode_release(
	struct inode *inode)
{
	unsigned remaining;

	/* Frees a dead, clean inode once only the cache still holds it. */
	if (inode != NULL) {
		remaining = refcount_put_not_last(&inode->i_refs);
		if (remaining == 1 &&
		    (inode->i_flags & INODE_DEAD) != 0 &&
		    (inode->i_flags & (INODE_DIRTY | INODE_ROOT)) == 0)
			inode_free(inode);
	}
}

/* Retains one filesystem directory entry's owner within the total count. */
void
inode_namespace_ref(
	struct inode *inode)
{
	/* Classify only a reference already present in the total ownership. */
	inode_ref(inode);
	(void)atomic_fetch_add_relaxed(&inode->i_namespace_refs, 1U);
}

/* Releases a directory entry without confusing it with an external owner. */
void
inode_namespace_release(
	struct inode *inode)
{
	/* Remove the allowance before releasing the corresponding total reference. */
	(void)atomic_fetch_add_relaxed(&inode->i_namespace_refs, (unsigned)-1);
	inode_release(inode);
}

/* Retires namespace owners after all failure-capable unmount steps succeed. */
void
inode_cache_retire_namespace(
	struct mount *mountp)
{
	struct inode *inode;
	struct inode *next;
	unsigned long irq;
	unsigned i;

	/* Pin all members before any directory releases its owners of later nodes. */
	irq = spin_lock_irqsave(&inode_cache_lock);

	for (i = 0; i < INODE_CACHE_MAX; i++) {
		inode = inode_cache[i];
		if (inode != NULL && inode != INODE_CACHE_RESERVED &&
		    inode->i_mount == mountp)
			inode_ref(inode);
	}

	/* The resident inodes of the mount, which no slot holds, are pinned the same way. */
	for (inode = mountp->m_resident;
	     inode != NULL;
	     inode = inode->i_resident_next)
		inode_ref(inode);

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* The admitted mount cannot gain members; pins also prevent cache eviction. */
	for (i = 0; i < INODE_CACHE_MAX; i++) {
		irq = spin_lock_irqsave(&inode_cache_lock);

		inode = inode_cache[i];
		if (inode == INODE_CACHE_RESERVED)
			inode = NULL;
		if (inode != NULL && inode->i_mount != mountp)
			inode = NULL;
		spin_unlock_irqrestore(&inode_cache_lock, irq);

		/* The temporary owner permits reclaim callbacks outside the cache lock. */
		if (inode != NULL) {
			if (inode->i_op != NULL && inode->i_op->retire_namespace != NULL)
				inode->i_op->retire_namespace(inode);
		}
	}

	/*
	 * Retires the namespace of each resident inode.  The pins keep every
	 * one of them on the list, so the walk resumes from the inode it just
	 * retired after taking the lock again.
	 */
	irq = spin_lock_irqsave(&inode_cache_lock);

	inode = mountp->m_resident;
	while (inode != NULL) {
		spin_unlock_irqrestore(&inode_cache_lock, irq);

		if (inode->i_op != NULL && inode->i_op->retire_namespace != NULL)
			inode->i_op->retire_namespace(inode);

		irq = spin_lock_irqsave(&inode_cache_lock);
		inode = inode->i_resident_next;
	}

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* All namespaces are empty before any pin can release a dead inode. */
	for (i = 0; i < INODE_CACHE_MAX; i++) {
		irq = spin_lock_irqsave(&inode_cache_lock);

		inode = inode_cache[i];
		if (inode == INODE_CACHE_RESERVED)
			inode = NULL;
		if (inode != NULL && inode->i_mount != mountp)
			inode = NULL;

		spin_unlock_irqrestore(&inode_cache_lock, irq);

		if (inode != NULL)
			inode_release(inode);
	}

	/*
	 * Releases the pins of the resident inodes.  A release may free the
	 * inode it drops, so the next one is read first; it is still pinned,
	 * and therefore still on the list.
	 */
	irq = spin_lock_irqsave(&inode_cache_lock);

	inode = mountp->m_resident;
	while (inode != NULL) {
		next = inode->i_resident_next;

		spin_unlock_irqrestore(&inode_cache_lock, irq);

		inode_release(inode);

		irq = spin_lock_irqsave(&inode_cache_lock);
		inode = next;
	}

	spin_unlock_irqrestore(&inode_cache_lock, irq);
}

/*
 * Destroys every clean, unreferenced cached inode of a mount.
 */
void
inode_cache_purge_mount(
	struct mount *mountp)
{
	struct inode *victim;
	unsigned long irq;
	unsigned i;
	struct inode *inode;
	int resident;

	/* A resident mount's inodes are on its list, never in a slot. */
	resident = inode_mount_resident(mountp);

	/* Takes one victim per pass so destruction runs without the lock. */
	for (;;) {
		victim = NULL;
		irq = spin_lock_irqsave(&inode_cache_lock);

		if (resident) {
			/* Looks along the list for a clean inode only the list holds. */
			for (inode = mountp->m_resident;
			     inode != NULL;
			     inode = inode->i_resident_next) {
				if (refcount_load(&inode->i_refs) == 1 &&
				    (inode->i_flags & INODE_DIRTY) == 0) {
					inode_resident_unlink_locked(inode);
					(void)refcount_put(&inode->i_refs);
					victim = inode;
					break;
				}
			}
		} else {
			/* Looks through the slots for a clean inode of the mount only the cache holds. */
			for (i = 0; i < INODE_CACHE_MAX; i++) {
				inode = inode_cache[i];
				if (inode != NULL &&
				    inode != INODE_CACHE_RESERVED &&
				    inode->i_mount == mountp &&
				    refcount_load(&inode->i_refs) == 1 &&
				    (inode->i_flags & INODE_DIRTY) == 0) {
					inode_cache_clear_slot(i);
					(void)refcount_put(&inode->i_refs);
					victim = inode;
					break;
				}
			}
		}

		spin_unlock_irqrestore(&inode_cache_lock, irq);
		if (victim == NULL)
			break;
		destroy_inode(victim);
	}
}

/* Checks revoked ownership without holding the cache lock across VM inspection. */
int
inode_cache_mount_revoked_check(
	struct mount *mountp)
{
	struct inode *inode;
	unsigned long irq;
	unsigned i;
	unsigned allowed;
	unsigned internal;
	unsigned vm_refs;
	int error;

	if (mountp == NULL)
		return EINVAL;

	/* A resident filesystem has no disk to lose, so no revoked teardown. */
	if (inode_mount_resident(mountp))
		return EOPNOTSUPP;
	if (mountp->m_state != MOUNT_STATE_DYING)
		return EBUSY;
	if (vm_object_discard_mount_refs == NULL)
		return EOPNOTSUPP;

	/* Even an empty inode cache must not hide a busy or live-medium VM owner. */
	error = vm_object_discard_mount_refs(mountp, NULL, &vm_refs);
	if (error != 0)
		return error;

	for (i = 0; i < INODE_CACHE_MAX; i++) {
		irq = spin_lock_irqsave(&inode_cache_lock);
		inode = inode_cache[i];
		if (inode == NULL || inode == INODE_CACHE_RESERVED ||
		    inode->i_mount != mountp) {
			spin_unlock_irqrestore(&inode_cache_lock, irq);
			continue;
		}

		/* The pin prevents eviction while the VM registry is inspected. */
		if (refcount_load(&inode->i_refs) == UINT_MAX) {
			spin_unlock_irqrestore(&inode_cache_lock, irq);
			return EBUSY;
		}
		inode_ref(inode);
		spin_unlock_irqrestore(&inode_cache_lock, irq);
		error = vm_object_discard_mount_refs(mountp, inode, &vm_refs);

		irq = spin_lock_irqsave(&inode_cache_lock);
		if (error == 0) {
			/* Cache and temporary pin; the mount also owns its root. */
			allowed = 2U;
			if (inode == mountp->m_root)
				allowed++;
			internal = atomic_load_acquire(&inode->i_namespace_refs);
			if (internal > UINT_MAX - allowed)
				error = EBUSY;
			else
				allowed += internal;
			if (error == 0 && vm_refs > UINT_MAX - allowed)
				error = EBUSY;
			if (error == 0) {
				allowed += vm_refs;
				if (refcount_load(&inode->i_refs) != allowed)
					error = EBUSY;
			}
		}

		/* Undo only this pin; do not invoke dead-inode reclamation on refusal. */
		(void)refcount_put_not_last(&inode->i_refs);
		spin_unlock_irqrestore(&inode_cache_lock, irq);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Allows local destruction of dirty inodes without claiming they were synced. */
unsigned
inode_cache_discard_mount_dirty(
	struct mount *mountp)
{
	struct inode *inode;
	unsigned long irq;
	unsigned i;
	unsigned discarded;

	if (mountp == NULL || mountp->m_disk == NULL)
		HAL_FATAL("inode revoked discard without disk");
	if (mountp->m_state != MOUNT_STATE_DYING || disk_media_status(mountp->m_disk) == 0)
		HAL_FATAL("inode revoked discard without closed lost mount");

	/* Caller has completed all ownership checks and suppressed backend reclaim. */
	discarded = 0;
	irq = spin_lock_irqsave(&inode_cache_lock);
	for (i = 0; i < INODE_CACHE_MAX; i++) {
		inode = inode_cache[i];
		if (inode == NULL || inode == INODE_CACHE_RESERVED ||
		    inode->i_mount != mountp)
			continue;
		if (inode->i_flags & INODE_DIRTY) {
			inode->i_flags &= ~INODE_DIRTY;
			discarded++;
		}
	}
	spin_unlock_irqrestore(&inode_cache_lock, irq);
	return discarded;
}

/*
 * Tests whether any inode of a mount is referenced beyond the cache.
 */
INODE_HIGH int
inode_cache_mount_busy(
	struct mount *mountp)
{
	unsigned i;
	unsigned long irq;
	struct inode *inode;
	int busy;

	busy = 0;

	/* The root inode also carries the mount's own reference. */
	irq = spin_lock_irqsave(&inode_cache_lock);

	for (i = 0; i < INODE_CACHE_MAX; i++) {
		inode = inode_cache[i];
		if (inode == NULL ||
		    inode == INODE_CACHE_RESERVED ||
		    inode->i_mount != mountp)
			continue;
		if (inode_busy_beyond_cache(mountp, inode)) {
			busy = 1;
			break;
		}
	}

	/* The resident inodes of the mount are judged the same way. */
	for (inode = mountp->m_resident;
	     inode != NULL && !busy;
	     inode = inode->i_resident_next) {
		if (inode_busy_beyond_cache(mountp, inode))
			busy = 1;
	}

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	if (busy)
		return EBUSY;
	return 0;
}

/*
 * Counts the cached inodes of a mount, resident ones included.
 */
INODE_HIGH unsigned
inode_cache_mount_count(
	struct mount *mountp)
{
	unsigned i;
	unsigned count;
	unsigned long irq;

	/* Counts the cached inodes that belong to the mount. */
	count = 0;
	irq = spin_lock_irqsave(&inode_cache_lock);

	for (i = 0; i < INODE_CACHE_MAX; i++) {
		if (inode_cache[i] != NULL &&
		    inode_cache[i] != INODE_CACHE_RESERVED &&
		    inode_cache[i]->i_mount == mountp)
			count++;
	}

	/* The mount's resident inodes are cached by the mount itself. */
	count += mountp->m_resident_count;

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* Reports the count. */
	return count;
}

/*
 * Destroys every clean, unreferenced cached inode of every mount.
 *
 * It runs before any mount exists, so no resident inode is left to destroy;
 * the resident inodes of a mount end with its purge.
 */
void
inode_cache_reset(
	void)
{
	struct inode *victim;
	unsigned long irq;
	unsigned i;
	struct inode *inode;

	namecache_reset();

	/* Takes one victim per pass so destruction runs without the lock. */
	for (;;) {
		victim = NULL;
		irq = spin_lock_irqsave(&inode_cache_lock);
		for (i = 0; i < INODE_CACHE_MAX; i++) {
			inode = inode_cache[i];
			if (inode != NULL &&
			    inode != INODE_CACHE_RESERVED &&
			    refcount_load(&inode->i_refs) == 1 &&
			    (inode->i_flags & INODE_DIRTY) == 0) {
				inode_cache_clear_slot(i);
				(void)refcount_put(&inode->i_refs);
				victim = inode;
				break;
			}
		}

		spin_unlock_irqrestore(&inode_cache_lock, irq);
		if (victim == NULL)
			break;
		destroy_inode(victim);
	}
}

/*
 * Looks a name up in a directory through the name cache and the
 * filesystem.
 */
int
inode_lookup(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	struct inode *child;
	uint64_t sequence;
	int error;

	/* Rejects a malformed name or a non-directory. */
	if (directory == NULL ||
	    name == NULL ||
	    result == NULL ||
	    name->cn_namelen == 0 ||
	    name->cn_namelen > NAME_MAX)
		return EINVAL;
	if (directory->i_type != INODE_DIR)
		return ENOTDIR;

	/* Answers from the name cache where the directory allows it. */
	if ((directory->i_flags & INODE_NOCACHE_CHILDREN) == 0 &&
	    namecache_lookup(directory, name, result) == 0)
		return 0;
	if (directory->i_op == NULL || directory->i_op->lookup == NULL)
		return EOPNOTSUPP;

	/* A filesystem answer is validated and cached. */
	sequence = atomic_u64_load_acquire(&directory->i_dirseq);
	error = directory->i_op->lookup(directory, name, &child);
	if (error != 0)
		return error;
	if (child == NULL || child->i_mount == NULL || child->i_type == INODE_NONE) {
		if (child != NULL)
			inode_release(child);
		return EIO;
	}

	if ((directory->i_flags & INODE_NOCACHE_CHILDREN) == 0)
		(void)namecache_enter(directory, name, child, sequence);
	*result = child;
	return 0;
}

/*
 * Looks a name up in a directory ignoring case, where the filesystem
 * supports it.
 */
int
inode_lookup_casefold(
	struct inode *directory,
	const struct componentname *name,
	struct inode **result)
{
	int error;

	/* Rejects a malformed name or a non-directory. */
	if (directory == NULL ||
	    name == NULL ||
	    result == NULL ||
	    name->cn_namelen == 0 ||
	    name->cn_namelen > NAME_MAX)
		return EINVAL;
	if (directory->i_type != INODE_DIR)
		return ENOTDIR;

	/* Only a filesystem that folds case can answer this. */
	if (directory->i_op == NULL || directory->i_op->lookup_casefold == NULL)
		return EOPNOTSUPP;

	/* Reports why the lookup failed. */
	error = directory->i_op->lookup_casefold(directory, name, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Fills a stat record from the filesystem or from the generic fields.
 */
int
inode_getattr(
	struct inode *inode,
	struct stat *status)
{
	int error;

	/* A filesystem that keeps its own attributes answers for itself. */
	if (inode == NULL || status == NULL)
		return EINVAL;
	if (inode->i_op != NULL && inode->i_op->getattr != NULL) {
		error = inode->i_op->getattr(inode, status);
		return error;
	}

	/* Derives the record from the cached inode fields. */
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

	/* Return the same timestamp precision as the inode stores. */
	status->st_atim.tv_nsec = inode->i_atime.tv_nsec;
	status->st_mtim.tv_nsec = inode->i_mtime.tv_nsec;
	status->st_ctim.tv_nsec = inode->i_ctime.tv_nsec;

	status->st_blksize = 512;
	if (inode->i_size > 0)
		status->st_blocks =
		    (blkcnt_t)(((uint64_t)inode->i_size + 511U) / 512U);
	else
		status->st_blocks = 0;
	return 0;
}

/*
 * Sets the selected timestamps of an inode to the current time, and tells the
 * filesystem of a modification or change time it may have to keep.
 */
void
inode_touch(
	struct inode *inode,
	unsigned mask)
{
	/* Ignores a missing inode. */
	if (inode == NULL)
		return;

	/* Stamps the inode in memory. */
	inode_stamp(inode, mask);

	/* A time of reading is kept with the inode's next change. */
	if ((mask & (INODE_ATTR_MTIME | INODE_ATTR_CTIME)) == 0)
		return;
	if (inode->i_op != NULL && inode->i_op->touched != NULL)
		inode->i_op->touched(inode);
}

/*
 * Advances a directory's change sequence, purging its name cache
 * entries when the sequence wraps.
 */
void
inode_dir_changed(
	struct inode *inode)
{
	uint64_t sequence;
	uint64_t next;
	int exchanged;

	/* Ignores a missing inode or one that is not a directory. */
	if (inode == NULL || inode->i_type != INODE_DIR)
		return;

	/* Advances the sequence atomically, purging cached names before a wrap. */
	sequence = atomic_u64_load_acquire(&inode->i_dirseq);
	for (;;) {
		if (sequence == UINT64_MAX) {
			namecache_purge_inode(inode);
			next = 1U;
		} else {
			next = sequence + 1U;
		}

		exchanged = atomic_u64_compare_exchange(&inode->i_dirseq,
							&sequence,
							next);
		if (exchanged)
			break;
	}
}

/*
 * Changes the attributes of an inode.
 *
 * A size change runs as a truncate transaction.  Mode and ownership
 * changes take the inode I/O lock so they cannot restore set-id bits
 * between a writer's privilege check and its content mutation.
 */
int
inode_setattr(
	struct inode *i,
	const struct stat *s,
	unsigned mask)
{
	const unsigned valid = INODE_ATTR_MODE | INODE_ATTR_UID |
		INODE_ATTR_GID | INODE_ATTR_SIZE | INODE_ATTR_ATIME |
		INODE_ATTR_MTIME | INODE_ATTR_CTIME |
		INODE_ATTR_ATIME_NOW | INODE_ATTR_MTIME_NOW;
	struct stat requested;
	struct stat previous;
	struct inode_time now;
	unsigned accepted_store;
	int held_io;
	int error;

	held_io = 0;
	accepted_store = 0;

	if (i == NULL || s == NULL || (mask & ~valid) != 0)
		return EINVAL;

	/* Refuses a change on a read-only filesystem. */
	if (readonly(i))
		return EROFS;

	/* Resolves the "now" markers into explicit timestamps. */
	requested = *s;
	if (mask & (INODE_ATTR_ATIME_NOW | INODE_ATTR_MTIME_NOW)) {
		clock_realtime(&now.tv_sec, &now.tv_nsec);
		if (mask & INODE_ATTR_ATIME_NOW) {
			requested.st_atime = now.tv_sec;
			requested.st_atim.tv_nsec = now.tv_nsec;
			mask |= INODE_ATTR_ATIME;
		}

		if (mask & INODE_ATTR_MTIME_NOW) {
			requested.st_mtime = now.tv_sec;
			requested.st_mtim.tv_nsec = now.tv_nsec;
			mask |= INODE_ATTR_MTIME;
		}

		mask &= ~(INODE_ATTR_ATIME_NOW | INODE_ATTR_MTIME_NOW);
	}

	if ((mask & INODE_ATTR_MODE) != 0 &&
	    (requested.st_mode & S_IFMT) != 0 &&
	    (requested.st_mode & S_IFMT) != (i->i_mode & S_IFMT))
		return EINVAL;

	/*
	 * EOF changes use the same VM-visible transaction as ftruncate and
	 * extending write.  Filesystem setattr callbacks therefore never
	 * mutate size behind an already-published shared object's
	 * generation.
	 */
	if ((mask & INODE_ATTR_SIZE) != 0) {
		error = inode_truncate(i, requested.st_size);
		if (error != 0)
			return error;
		mask &= ~INODE_ATTR_SIZE;
		if (mask == 0)
			return 0;
	}

	/*
	 * Delegates directly for a filesystem that must not be called under
	 * i_io_lock once validation, timestamps, and any size change are done.
	 */
	if (i->i_op != NULL && i->i_op->setattr_unlocked != NULL) {
		if (mask == 0)
			return 0;
		error = i->i_op->setattr_unlocked(i, &requested, mask);
		if (error != 0)
			return error;

		/* Succeeded. */
		return 0;
	}

	/*
	 * Copy-up can create/rename upper entries. Complete it before i_io_lock,
	 * because namespace creation takes the transaction gate before this lock
	 * when observing a parent's ownership and set-GID attributes.
	 */
	if (i->i_op != NULL && i->i_op->prepare_mutation != NULL) {
		error = i->i_op->prepare_mutation(i);
		if (error != 0)
			return error;
	}

	/*
	 * Mode and ownership participate in the same regular-inode I/O
	 * domain as writes and truncate.  This prevents chmod/chown from
	 * restoring set-id bits between a writer's privilege-bit
	 * invalidation and its backend content mutation.  Stacked
	 * filesystems naturally acquire outer then content-inode locks
	 * through their setattr callback.
	 */
	if ((mask & (INODE_ATTR_MODE | INODE_ATTR_UID | INODE_ATTR_GID)) != 0 &&
	    !mutex_owned(&i->i_io_lock)) {
		error = inode_content_io_lock(i);
		if (error != 0)
			return error;
		held_io = 1;
	}

	if (i->i_op == NULL || i->i_op->setattr == NULL) {
		error = EOPNOTSUPP;
		goto out;
	}

	/*
	 * A mode with set-id bits accepts the content stored through
	 * mappings so far, so their later write-back leaves the new bits.
	 * Under i_io_lock, a write-back sees the store either accepted or
	 * pending, never between.
	 */
	if ((mask & INODE_ATTR_MODE) != 0)
		accepted_store = vfs_setid_accept_begin(i, requested.st_mode);

	/* Keeps what the attributes were, for a failure after they are committed. */
	inode_attributes(i, &previous);

	/* Commits the attributes; a failure leaves the stores unaccepted. */
	error = i->i_op->setattr(i, &requested, mask);
	if (error != 0) {
		vfs_setid_accept_abort(i, accepted_store);
		goto out;
	}

	if ((mask & INODE_ATTR_MODE) != 0 && posix_acl_chmod != NULL) {
		error = posix_acl_chmod(i, requested.st_mode);
		if (error != 0) {
			/*
			 * A call that fails changes nothing: the access ACL has
			 * its old entries, so the attributes go back too.
			 */
			(void)i->i_op->setattr(i, &previous, mask);
			vfs_setid_accept_abort(i, accepted_store);
			goto out;
		}
	}

	/* Mirrors the committed attributes into the cached fields. */
	if (mask & INODE_ATTR_MODE)
		i->i_mode = (i->i_mode & S_IFMT) |
			(requested.st_mode & ~S_IFMT);
	if (mask & INODE_ATTR_UID)
		i->i_uid = requested.st_uid;
	if (mask & INODE_ATTR_GID)
		i->i_gid = requested.st_gid;
	if (mask & INODE_ATTR_ATIME) {
		i->i_atime.tv_sec = requested.st_atime;
		i->i_atime.tv_nsec = requested.st_atim.tv_nsec;
	}

	if (mask & INODE_ATTR_MTIME) {
		i->i_mtime.tv_sec = requested.st_mtime;
		i->i_mtime.tv_nsec = requested.st_mtim.tv_nsec;
	}

	if (mask & INODE_ATTR_CTIME) {
		i->i_ctime.tv_sec = requested.st_ctime;
		i->i_ctime.tv_nsec = requested.st_ctim.tv_nsec;
	} else if (mask != 0) {
		inode_touch(i, INODE_ATTR_CTIME);
	}

out:
	if (held_io)
		mutex_unlock(&i->i_io_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Builds a creation request on behalf of a user, checking that the
 * credential may create in the parent and applying set-group-id
 * inheritance.
 */
int
inode_creation_request_user(
	struct inode *parent,
	const struct ucred *credential,
	enum inode_type type,
	mode_t mode,
	dev_t rdev,
	void *special,
	struct inode_creation_request *request)
{
	int error;

	/* Rejects an unknown type or a mode carrying type bits. */
	if (parent == NULL ||
	    credential == NULL ||
	    request == NULL ||
	    type <= INODE_NONE ||
	    type > INODE_FIFO ||
	    (mode & S_IFMT) != 0)
		return EINVAL;
	kern_memset(request, 0, sizeof(*request));

	/*
	 * Authorization and the set-GID/GID snapshot are one metadata
	 * observation.  inode_setattr() publishes parent mode and ownership
	 * under i_io_lock; taking the same domain prevents a child from
	 * combining an old S_ISGID bit with a newly published parent GID.
	 */
	error = inode_content_io_lock(parent);
	if (error != 0)
		return error;
	error = vfs_may_create(parent, credential);
	if (error != 0) {
		mutex_unlock(&parent->i_io_lock);
		return error;
	}

	request->origin = INODE_CREATION_USER;
	request->type = type;
	request->mode = mode & 07777U;
	request->uid = credential->euid;
	if ((parent->i_mode & S_ISGID) != 0)
		request->gid = parent->i_gid;
	else
		request->gid = credential->egid;
	if (type == INODE_DIR && (parent->i_mode & S_ISGID) != 0)
		request->mode |= S_ISGID;
	request->rdev = rdev;
	request->special = special;

	mutex_unlock(&parent->i_io_lock);

	if (!creation_request_valid(request))
		return EINVAL;
	return 0;
}

/*
 * Builds a creation request on behalf of the kernel with explicit
 * ownership.
 */
int
inode_creation_request_system(
	enum inode_type type,
	mode_t mode,
	uid_t uid,
	gid_t gid,
	dev_t rdev,
	struct inode_creation_request *request)
{
	if (request == NULL ||
	    type <= INODE_NONE ||
	    type > INODE_FIFO ||
	    (mode & S_IFMT) != 0)
		return EINVAL;
	kern_memset(request, 0, sizeof(*request));
	request->origin = INODE_CREATION_SYSTEM;
	request->type = type;
	request->mode = mode & 07777U;
	request->uid = uid;
	request->gid = gid;
	request->rdev = rdev;
	if (!creation_request_valid(request))
		return EINVAL;
	return 0;
}

/*
 * Builds a creation request that copies the identity of an existing
 * inode.
 */
int
inode_creation_request_preserve(
	const struct inode *source,
	struct inode_creation_request *request)
{
	if (source == NULL ||
	    request == NULL ||
	    source->i_type <= INODE_NONE ||
	    source->i_type > INODE_FIFO)
		return EINVAL;
	kern_memset(request, 0, sizeof(*request));
	request->origin = INODE_CREATION_PRESERVE;
	request->type = source->i_type;
	request->mode = source->i_mode & 07777U;
	request->uid = source->i_uid;
	request->gid = source->i_gid;
	request->rdev = source->i_rdev;
	if (source->i_type == INODE_SOCKET)
		request->special = source->i_special;
	else
		request->special = NULL;
	request->source = source;
	if (!creation_request_valid(request))
		return EINVAL;
	return 0;
}

/*
 * Applies a creation request to a newly created child: mode, ownership,
 * device number, ACLs, the special endpoint, and timestamps.
 */
int
inode_creation_prepare(
	struct inode *parent,
	struct inode *child,
	const struct inode_creation_request *request)
{
	mode_t inherited;
	int error;

	/* Rejects a request the child does not match. */
	if (parent == NULL ||
	    child == NULL ||
	    !creation_request_valid(request) ||
	    child->i_type != request->type ||
	    (request->special != NULL && request->type != INODE_SOCKET))
		return EINVAL;

	/* Gives the child the requested identity and permissions. */
	child->i_mode = inode_type_mode(request->type) |
	    (request->mode & 07777U);
	child->i_uid = request->uid;
	child->i_gid = request->gid;
	child->i_rdev = request->rdev;

	/* A preserved child copies the source ACLs; a new one inherits. */
	if (request->origin == INODE_CREATION_PRESERVE &&
	    (request->type == INODE_REG || request->type == INODE_DIR)) {
		error = inode_creation_preserve_acl((struct inode *)request->source,
		    child, POSIX_ACL_XATTR_ACCESS);
		if (error == 0 && request->type == INODE_DIR)
			error = inode_creation_preserve_acl(
			    (struct inode *)request->source, child,
			    POSIX_ACL_XATTR_DEFAULT);
		if (error != 0)
			return error;
	} else if (request->origin != INODE_CREATION_PRESERVE &&
	    (request->type == INODE_REG || request->type == INODE_DIR) &&
	    posix_acl_inherit != NULL) {
		inherited = child->i_mode;
		error = posix_acl_inherit(parent, child, &inherited);
		if (error != 0)
			return error;
		child->i_mode = inherited;
	}

	/* A socket binds its endpoint exactly once. */
	if (request->special != NULL) {
		mutex_lock(&child->i_lock);
		if (child->i_special != NULL) {
			error = EADDRINUSE;
		} else {
			child->i_special = request->special;
			error = 0;
		}

		mutex_unlock(&child->i_lock);
		if (error != 0)
			return error;
	}

	if (request->origin == INODE_CREATION_PRESERVE) {
		child->i_atime = request->source->i_atime;
		child->i_mtime = request->source->i_mtime;
		child->i_ctime = request->source->i_ctime;
	} else {
		/* The filesystem is still making the child, and writes its times itself. */
		inode_stamp(child, INODE_ATTR_ATIME | INODE_ATTR_MTIME |
		    INODE_ATTR_CTIME);
	}

	return 0;
}

/*
 * Reads the target of a symbolic link.
 */
ssize_t
inode_readlink(
	struct inode *inode,
	char *buffer,
	size_t capacity)
{
	ssize_t count;

	/* Only a symbolic link has a target to read. */
	if (inode == NULL || buffer == NULL)
		return -EINVAL;
	if (inode->i_type != INODE_SYMLINK)
		return -EINVAL;

	/* Asks the filesystem for the target. */
	if (inode->i_op != NULL && inode->i_op->readlink != NULL)
		count = inode->i_op->readlink(inode, buffer, capacity);
	else
		count = -EOPNOTSUPP;

	/* Reports the target length, or the negated error. */
	return count;
}

/*
 * Runs a truncate transaction under the inode's backing guard.
 */
int
inode_truncate_transaction(
	struct inode *i,
	const struct inode_truncate_request *request,
	struct inode_truncate_result *result)
{
	struct backing_mutation_guard guard;
	int error;

	/* Initializes the outcome even when backing admission refuses the call. */
	if (result != NULL) {
		kern_memset(result, 0, sizeof(*result));
		if (i != NULL)
			result->actual_size = i->i_size;
	}

	/* A malformed request is refused by the implementation itself. */
	if (i == NULL || request == NULL) {
		error = inode_truncate_transaction_impl(i, request, result);
		return error;
	}

	/* Excludes conflicting claims on the file for the whole truncate. */
	error = backing_mutation_begin_inode(i, &guard);
	if (error != 0)
		return error;
	error = inode_truncate_transaction_impl(i, request, result);
	backing_mutation_end(&guard);

	/* Reports why the truncate failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes write access to a regular file.  A file an exec image maps is
 * refused with ETXTBSY, so that the image never sees its pages change.
 */
int
inode_write_access_begin(
	struct inode *inode)
{
	unsigned long irq;
	int error;

	/* Only a regular file's content is mapped by an exec image. */
	if (inode == NULL || inode->i_type != INODE_REG)
		return 0;

	/* Counts the writer unless an image maps the file. */
	error = 0;
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	if (inode->i_exec_text != 0)
		error = ETXTBSY;
	else if (inode->i_write_access == UINT_MAX)
		error = ENFILE;
	else
		inode->i_write_access++;

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);

	/* Reports the refusal. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Gives back write access taken with inode_write_access_begin().
 */
void
inode_write_access_end(
	struct inode *inode)
{
	unsigned long irq;

	/* Other inode types took nothing. */
	if (inode == NULL || inode->i_type != INODE_REG)
		return;

	/* Counts the writer down; the last one lets exec images map the file. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	if (inode->i_write_access == 0)
		HAL_FATAL("inode write access underflow");
	inode->i_write_access--;

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
}

/*
 * Marks a regular file as mapped by an exec image.  A file some holder may
 * write is refused with ETXTBSY; the caller then copies the image instead.
 */
int
inode_exec_text_begin(
	struct inode *inode)
{
	unsigned long irq;
	int error;

	/* Only a regular file can back an exec image. */
	if (inode == NULL || inode->i_type != INODE_REG)
		return EINVAL;

	/* Counts the image unless a writer holds the file. */
	error = 0;
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	if (inode->i_write_access != 0)
		error = ETXTBSY;
	else if (inode->i_exec_text == UINT_MAX)
		error = EOVERFLOW;
	else
		inode->i_exec_text++;

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);

	/* Reports the refusal. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Ends an exec image's mapping of a file; its writers may then open it.
 */
void
inode_exec_text_end(
	struct inode *inode)
{
	unsigned long irq;

	/* Ignores a missing inode. */
	if (inode == NULL)
		return;

	/* Counts the image down; the last one lets writers open the file. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	if (inode->i_exec_text == 0)
		HAL_FATAL("inode exec text underflow");
	inode->i_exec_text--;

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
}

/*
 * Truncates a file under a growth limit with a credential.
 */
int
inode_truncate_limited_cred(
	struct inode *i,
	off_t size,
	uint64_t growth_limit,
	const struct ucred *cred,
	int *limit_exceeded)
{
	int error;

	/* Reports the failure. */
	error = inode_truncate_limited_impl(i, size, growth_limit, cred, 0,
	    limit_exceeded);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Truncates a file under a growth limit.
 */
int
inode_truncate_limited(
	struct inode *i,
	off_t size,
	uint64_t growth_limit,
	int *limit_exceeded)
{
	int error;

	/* Reports the failure. */
	error = inode_truncate_limited_impl(i, size, growth_limit, NULL, 0,
	    limit_exceeded);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Truncates a file without a growth limit.
 */
int
inode_truncate(
	struct inode *i,
	off_t size)
{
	int error;

	/* Reports the failure. */
	error = inode_truncate_limited_impl(i, size, UINT64_MAX, NULL, 0, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Truncates a file as a content change that clears set-id bits.
 */
int
inode_truncate_content_change(
	struct inode *i,
	off_t size)
{
	int error;

	/* Reports the failure. */
	error = inode_truncate_limited_impl(i, size, UINT64_MAX, NULL, 1, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads an extended attribute.
 */
ssize_t
inode_getxattr(
	struct inode *inode,
	const char *name,
	void *value,
	size_t size)
{
	ssize_t count;

	/* Rejects a malformed name or an oversized buffer. */
	if (inode == NULL ||
	    !xattr_name_valid(name) ||
	    (value == NULL && size != 0) ||
	    size > INODE_XATTR_SIZE_MAX)
		return -EINVAL;

	/* Only a filesystem that stores attributes can answer. */
	if (inode->i_op != NULL && inode->i_op->getxattr != NULL)
		count = inode->i_op->getxattr(inode, name, value, size);
	else
		count = -EOPNOTSUPP;

	/* Reports the attribute length, or the negated error. */
	return count;
}

/*
 * Writes an extended attribute.
 */
int
inode_setxattr(
	struct inode *inode,
	const char *name,
	const void *value,
	size_t size,
	unsigned flags)
{
	int error;

	/* Rejects a malformed name, an oversized value, or contradictory flags. */
	if (inode == NULL ||
	    !xattr_name_valid(name) ||
	    (value == NULL && size != 0) ||
	    size > INODE_XATTR_SIZE_MAX ||
	    (flags & ~(INODE_XATTR_CREATE | INODE_XATTR_REPLACE)) != 0 ||
	    flags == (INODE_XATTR_CREATE | INODE_XATTR_REPLACE))
		return EINVAL;

	/* Refuses a change on a read-only filesystem. */
	if (readonly(inode))
		return EROFS;

	/* Only a filesystem that stores attributes can accept one. */
	if (inode->i_op != NULL && inode->i_op->setxattr != NULL)
		error = inode->i_op->setxattr(inode, name, value, size, flags);
	else
		error = EOPNOTSUPP;

	/* Forgets that the inode had no access ACL, as the attempt may have stored one. */
	inode_xattr_changed(inode);

	/* A stored attribute changes the inode's status time. */
	if (error == 0)
		inode_touch(inode, INODE_ATTR_CTIME);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Lists the extended attribute names.
 */
ssize_t
inode_listxattr(
	struct inode *inode,
	char *list,
	size_t size)
{
	ssize_t count;

	/* Rejects a missing or oversized buffer. */
	if (inode == NULL ||
	    (list == NULL && size != 0) ||
	    size > INODE_XATTR_SIZE_MAX)
		return -EINVAL;

	/* Only a filesystem that stores attributes can list them. */
	if (inode->i_op != NULL && inode->i_op->listxattr != NULL)
		count = inode->i_op->listxattr(inode, list, size);
	else
		count = -EOPNOTSUPP;

	/* Reports the list length, or the negated error. */
	return count;
}

/*
 * Removes an extended attribute.
 */
int
inode_removexattr(
	struct inode *inode,
	const char *name)
{
	int error;

	if (inode == NULL || !xattr_name_valid(name))
		return EINVAL;

	/* Refuses a change on a read-only filesystem. */
	if (readonly(inode))
		return EROFS;

	/* Delegates to the filesystem. */
	if (inode->i_op != NULL && inode->i_op->removexattr != NULL)
		error = inode->i_op->removexattr(inode, name);
	else
		error = EOPNOTSUPP;

	/* Forgets what a check knew of the access ACL, as attributes changed. */
	inode_xattr_changed(inode);

	/* A stored change updates the inode status time. */
	if (error == 0)
		inode_touch(inode, INODE_ATTR_CTIME);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Notes a change to an inode's extended attributes.
 *
 * Clears the bit that says the inode has no access ACL and counts the
 * change in the same step, so that a permission check which looked for an
 * ACL before the change cannot set the bit after it.
 */
void
inode_xattr_changed(
	struct inode *inode)
{
	unsigned state;
	unsigned next;
	int exchanged;

	/* Ignores a missing inode. */
	if (inode == NULL)
		return;

	/* Counts the change and clears the bit, again if another change raced. */
	state = atomic_load_acquire(&inode->i_acl_state);
	for (;;) {
		next = (state & ~INODE_ACL_ABSENT) + INODE_ACL_CHANGE;
		exchanged = atomic_compare_exchange(&inode->i_acl_state, &state, next);
		if (exchanged)
			break;
	}
}

/*
 * Writes an inode back through the filesystem.
 */
int
inode_sync(
	struct inode *i)
{
	int error;

	/* A filesystem without a sync operation has nothing to do. */
	if (i == NULL)
		return EINVAL;
	if (i->i_op != NULL && i->i_op->sync != NULL)
		error = i->i_op->sync(i);
	else
		error = 0;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Counts the inodes in memory: the occupied cache slots and the resident
 * inodes of every mount.
 */
unsigned
inode_cache_count(
	void)
{
	unsigned i;
	unsigned count;
	unsigned long irq;

	/* Counts the occupied slots of the inode cache. */
	count = 0;
	irq = spin_lock_irqsave(&inode_cache_lock);

	for (i = 0; i < INODE_CACHE_MAX; i++) {
		if (inode_cache[i] != NULL &&
		    inode_cache[i] != INODE_CACHE_RESERVED)
			count++;
	}

	/* The resident inodes take no slot, so they are added. */
	count += inode_resident_total;

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* Reports the count. */
	return count;
}

/*
 * Creates a regular inode under namespace admission.
 */
int
inode_create(
	struct inode *i,
	const struct componentname *n,
	const struct inode_creation_request *request,
	struct inode **r)
{
	int entered;
	int error;

	/* Reserves namespace admission before calling the backend. */
	error = inode_namespace_enter(i, n, 1, &entered);

	if (error == 0)
		error = inode_create_locked(i, n, request, r);
	if (entered)
		mount_vfs_transaction_leave(i->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Links an inode under namespace admission.
 */
int
inode_link(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target)
{
	int entered;
	int error;

	/* Reserves namespace admission before calling the backend. */
	error = inode_namespace_enter(directory, name, 1, &entered);

	if (error == 0)
		error = inode_link_locked(directory, name, target);
	if (entered)
		mount_vfs_transaction_leave(directory->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Creates a directory under namespace admission.
 */
int
inode_mkdir(
	struct inode *i,
	const struct componentname *n,
	const struct inode_creation_request *request,
	struct inode **r)
{
	int entered;
	int error;

	/* Reserves namespace admission before calling the backend. */
	error = inode_namespace_enter(i, n, 1, &entered);

	if (error == 0)
		error = inode_mkdir_locked(i, n, request, r);
	if (entered)
		mount_vfs_transaction_leave(i->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Creates a special inode under namespace admission.
 */
int
inode_mknod(
	struct inode *i,
	const struct componentname *n,
	const struct inode_creation_request *request,
	struct inode **r)
{
	int entered;
	int error;

	/* Reserves namespace admission before calling the backend. */
	error = inode_namespace_enter(i, n, 1, &entered);

	if (error == 0)
		error = inode_mknod_locked(i, n, request, r);
	if (entered)
		mount_vfs_transaction_leave(i->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Renames an entry while retaining both namespace reservations.
 */
int
inode_rename(
	struct inode *od,
	const struct componentname *on,
	struct inode *nd,
	const struct componentname *nn,
	unsigned flags)
{
	int entered, error;

	/* A rename never crosses a mount. */
	if (od == NULL || nd == NULL || nn == NULL ||
	    (flags & ~RENAME_NOREPLACE) != 0)
		return EINVAL;
	if (od->i_mount != nd->i_mount)
		return EXDEV;

	/* Enters the namespace transaction and validates the destination. */
	error = inode_namespace_enter(od, on, 0, &entered);
	if (error == 0 && readonly(nd))
		error = EROFS;
	if (error == 0 && (nd->i_flags & INODE_DEAD) != 0)
		error = ENOENT;
	if (error == 0)
		error = mount_namespace_check_name(nd, nn);

	/* Performs the rename and leaves the transaction. */
	if (error == 0)
		error = inode_rename_locked(od, on, nd, nn, flags);
	if (entered)
		mount_vfs_transaction_leave(od->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Tells whether a rename writes a name of its own directory in other bytes.
 *
 * Both names find the same object in the same directory of a file system
 * that takes a name in any case, so the new name counts as a free one and
 * the rename writes the directory.  A file system without a case-blind
 * lookup can give one file two names in a directory (hard links), and a
 * rename of one onto the other changes nothing.
 */
int
inode_rename_respells(
	const struct inode *od,
	const struct componentname *on,
	const struct inode *nd,
	const struct componentname *nn,
	const struct inode *source,
	const struct inode *target)
{
	int same;

	/* A name that is not there spells nothing again. */
	if (source == NULL || target == NULL)
		return 0;

	/* Only a name of the very directory, found again, is a new spelling. */
	same = inode_same(od, nd);
	if (!same)
		return 0;
	same = inode_same(source, target);
	if (!same)
		return 0;

	/* Only a file system that folds case takes other bytes for one name. */
	if (od->i_op == NULL || od->i_op->lookup_casefold == NULL)
		return 0;

	/* Names of different lengths differ. */
	if (on->cn_namelen != nn->cn_namelen)
		return 1;

	/* The same bytes are the same name, and nothing is written. */
	if (kern_memcmp(on->cn_nameptr, nn->cn_nameptr, on->cn_namelen) == 0)
		return 0;

	/* Reports a new spelling. */
	return 1;
}

/*
 * Removes a directory while retaining namespace admission.
 */
int
inode_rmdir(
	struct inode *i,
	const struct componentname *n)
{
	int entered;
	int error;

	/* Reserves namespace admission before calling the backend. */
	error = inode_namespace_enter(i, n, 0, &entered);

	if (error == 0)
		error = inode_rmdir_locked(i, n);
	if (entered)
		mount_vfs_transaction_leave(i->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Creates a symbolic link under namespace admission.
 */
int
inode_symlink(
	struct inode *directory,
	const struct componentname *name,
	const char *target,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int entered;
	int error;

	/* Reserves namespace admission before calling the backend. */
	error = inode_namespace_enter(directory, name, 1, &entered);

	if (error == 0)
		error = inode_symlink_locked(directory, name, target, request, result);
	if (entered)
		mount_vfs_transaction_leave(directory->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Unlinks a name while retaining namespace admission.
 */
int
inode_unlink(
	struct inode *i,
	const struct componentname *n)
{
	int entered;
	int error;

	/* Reserves namespace admission before calling the backend. */
	error = inode_namespace_enter(i, n, 0, &entered);

	if (error == 0)
		error = inode_unlink_locked(i, n);
	if (entered)
		mount_vfs_transaction_leave(i->i_mount);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Checks ancestry without permitting malformed parent cycles.
 */
int
inode_is_ancestor(
	struct inode *source,
	struct inode *new_parent,
	int *result)
{
	struct inode *current;
	struct inode *fast;
	int error;
	int at_root;
	unsigned step;
	unsigned depth;

	if (source == NULL || new_parent == NULL || result == NULL)
		return EINVAL;
	*result = 0;

	current = new_parent;
	fast = new_parent;
	error = 0;
	depth = 0;

	/*
	 * A directory cannot become a child of itself.  Walk the
	 * destination parent chain in the generic layer so every filesystem
	 * gets identical semantics.  The second cursor is Floyd cycle
	 * detection: a malformed pre-existing tree is reported as EIO
	 * instead of making rename loop forever.  The depth bound stops a
	 * filesystem that returns a fresh parent on every ".." lookup.
	 */
	inode_ref(current);
	inode_ref(fast);
	for (;;) {
		if (inode_same(current, source)) {
			*result = 1;
			break;
		}

		error = inode_parent_step(&current, &at_root);
		if (error != 0 || at_root)
			break;

		/* Enforces the bounded ancestry depth after each parent step. */
		depth++;
		if (depth > INODE_ANCESTOR_DEPTH_MAX) {
			error = ELOOP;
			break;
		}

		if (fast == NULL)
			continue;
		for (step = 0; step < 2; step++) {
			error = inode_parent_step(&fast, &at_root);
			if (error != 0)
				goto out;
			if (at_root) {
				inode_release(fast);
				fast = NULL;
				break;
			}
		}

		if (fast != NULL && inode_same(current, fast)) {
			error = EIO;
			break;
		}
	}

out:
	inode_release(current);
	if (fast != NULL)
		inode_release(fast);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Creates a regular file in a directory.
 */
static int
inode_create_locked(
	struct inode *i,
	const struct componentname *n,
	const struct inode_creation_request *request,
	struct inode **r)
{
	int error;

	/* Rejects a malformed request. */
	if (i == NULL ||
	    n == NULL ||
	    r == NULL ||
	    !creation_request_valid(request) ||
	    request->type != INODE_REG)
		return EINVAL;

	/* Refuses a change on a read-only filesystem. */
	if (readonly(i))
		return EROFS;

	/* Delegates to the filesystem. */
	if (i->i_op != NULL && i->i_op->create != NULL)
		error = i->i_op->create(i, n, request, r);
	else
		error = EOPNOTSUPP;

	/* A successful change updates the directory. */
	if (error == 0) {
		inode_dir_changed(i);
		inode_touch(i, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Creates a directory in a directory.
 */
static int
inode_mkdir_locked(
	struct inode *i,
	const struct componentname *n,
	const struct inode_creation_request *request,
	struct inode **r)
{
	int error;

	/* Rejects a malformed request. */
	if (i == NULL ||
	    n == NULL ||
	    r == NULL ||
	    !creation_request_valid(request) ||
	    request->type != INODE_DIR)
		return EINVAL;

	/* Refuses a change on a read-only filesystem. */
	if (readonly(i))
		return EROFS;

	/* Delegates to the filesystem. */
	if (i->i_op != NULL && i->i_op->mkdir != NULL)
		error = i->i_op->mkdir(i, n, request, r);
	else
		error = EOPNOTSUPP;

	/* A successful change updates the directory. */
	if (error == 0) {
		inode_dir_changed(i);
		inode_touch(i, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Refuses to make a non-directory under a name a slash follows: EEXIST when the name is taken, ENOENT when it is free. */
static int
new_name_check(
	struct inode *directory,
	const struct componentname *name)
{
	struct inode *existing;
	int error;

	/* A slash after the name leaves nothing to make under it here. */
	if ((name->cn_flags & COMPONENT_DIRECTORY) != 0) {
		/* Tells a taken name from a free one, which the lookup reports. */
		error = inode_lookup(directory, name, &existing);
		if (error != 0)
			return error;

		/* Gives back the object, of which only its being there matters. */
		inode_release(existing);

		/* Reports the taken name. */
		return EEXIST;
	}

	/* Succeeded: the new object may take the name. */
	return 0;
}

/*
 * Creates a FIFO, socket, or device node in a directory.
 */
static int
inode_mknod_locked(
	struct inode *i,
	const struct componentname *n,
	const struct inode_creation_request *request,
	struct inode **r)
{
	int error;

	/* Rejects a malformed request. */
	if (i == NULL ||
	    n == NULL ||
	    r == NULL ||
	    !creation_request_valid(request))
		return EINVAL;
	if (request->type != INODE_FIFO &&
	    request->type != INODE_SOCKET &&
	    request->type != INODE_CHAR &&
	    request->type != INODE_BLOCK)
		return EOPNOTSUPP;
	if (readonly(i))
		return EROFS;

	/* Refuses a slash after the name, as only a directory may take one. */
	error = new_name_check(i, n);
	if (error != 0)
		return error;

	/* Delegates to the filesystem. */
	if (i->i_op != NULL && i->i_op->mknod != NULL)
		error = i->i_op->mknod(i, n, request, r);
	else
		error = EOPNOTSUPP;

	/* A successful change updates the directory. */
	if (error == 0) {
		inode_dir_changed(i);
		inode_touch(i, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Removes a non-directory name from a directory.
 */
static int
inode_unlink_locked(
	struct inode *i,
	const struct componentname *n)
{
	struct inode *target;
	struct backing_mutation_guard guard;
	int error;

	if (i == NULL || n == NULL)
		return EINVAL;

	/* Refuses a change on a read-only filesystem. */
	if (readonly(i))
		return EROFS;

	/* The target must be an ordinary object with no special role. */
	error = inode_lookup(i, n, &target);
	if (error != 0)
		return error;

	/* A slash after the name asks for a directory. */
	if ((n->cn_flags & COMPONENT_DIRECTORY) != 0 && target->i_type != INODE_DIR) {
		inode_release(target);
		return ENOTDIR;
	}

	/* Preserves mounted and bound namespace anchors. */
	error = mount_namespace_check_inode(target);
	if (error != 0) {
		inode_release(target);
		return error;
	}

	error = backing_mutation_begin_inode(target, &guard);
	if (error != 0) {
		inode_release(target);
		return error;
	}

	if (target->i_type == INODE_DIR) {
		backing_mutation_end(&guard);
		inode_release(target);
		return EPERM;
	}

	if ((target->i_flags & (INODE_ROOT |
	    INODE_SWAPFILE | INODE_LOOPFILE)) != 0) {
		backing_mutation_end(&guard);
		inode_release(target);
		return EBUSY;
	}

	/*
	 * A file losing its last name gives its storage back when the last
	 * holder lets go.  An idle page cache of it holds a read handle of its
	 * own and would keep the storage until it is evicted (BUG-075), so it
	 * is dropped first; a failed removal loses only clean cached pages.
	 */
	if (target->i_type == INODE_REG && target->i_linkcount <= 1 &&
	    vm_object_cache_discard_inode != NULL)
		(void)vm_object_cache_discard_inode(target);

	inode_release(target);
	if (i->i_op != NULL && i->i_op->unlink != NULL)
		error = i->i_op->unlink(i, n);
	else
		error = EOPNOTSUPP;
	backing_mutation_end(&guard);
	if (error == 0) {
		namecache_remove(i, n);
		inode_dir_changed(i);
		inode_touch(i, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Removes a directory name from a directory.
 */
static int
inode_rmdir_locked(
	struct inode *i,
	const struct componentname *n)
{
	struct inode *target;
	int error;

	if (i == NULL || n == NULL)
		return EINVAL;

	/* Refuses a change on a read-only filesystem. */
	if (readonly(i))
		return EROFS;

	/* The target must be a directory with no special role. */
	error = inode_lookup(i, n, &target);
	if (error != 0)
		return error;

	/* Preserves mounted and bound namespace anchors. */
	error = mount_namespace_check_inode(target);
	if (error != 0) {
		inode_release(target);
		return error;
	}

	if (target->i_type != INODE_DIR) {
		inode_release(target);
		return ENOTDIR;
	}

	if ((target->i_flags & (INODE_ROOT |
	    INODE_SWAPFILE | INODE_LOOPFILE)) != 0) {
		inode_release(target);
		return EBUSY;
	}

	if (i->i_op != NULL && i->i_op->rmdir != NULL)
		error = i->i_op->rmdir(i, n);
	else
		error = EOPNOTSUPP;
	if (error == 0) {
		namecache_remove(i, n);

		/*
		 * Forgets the entries the removed directory is in, as directory
		 * or as child: an entry holds both inodes, so one under it (its
		 * "..", which a rename's ancestry walk looks up) would keep it
		 * and its parent from being reclaimed until evicted.
		 */
		namecache_purge_inode(target);
		inode_dir_changed(i);
		inode_touch(i, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	/* The removed directory is reclaimed when its last holder lets go. */
	inode_release(target);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Renames a name within one mount.
 *
 * A directory is checked against becoming its own descendant, a
 * replaced target must match the source's kind, and both objects are
 * guarded against backing reclaim across the filesystem rename.
 */
static int
inode_rename_locked(
	struct inode *od,
	const struct componentname *on,
	struct inode *nd,
	const struct componentname *nn,
	unsigned flags)
{
	struct inode *source;
	struct inode *target;
	struct inode *replaced;
	struct backing_mutation_guard source_guard;
	struct backing_mutation_guard target_guard;
	int target_guarded;
	int error;
	int ancestor;
	int external;
	int respelled;
	unsigned op_flags;

	target_guarded = 0;
	replaced = NULL;

	/* A rename never crosses a mount or touches a read-only one. */
	if (od == NULL || on == NULL || nd == NULL || nn == NULL ||
	    (flags & ~RENAME_NOREPLACE) != 0)
		return EINVAL;
	if (od->i_mount != nd->i_mount)
		return EXDEV;
	if (readonly(od) || readonly(nd))
		return EROFS;

	/* Guards the source and checks it may move. */
	error = inode_lookup(od, on, &source);
	if (error != 0)
		return error;

	/* A slash after the old name asks for a directory. */
	if ((on->cn_flags & COMPONENT_DIRECTORY) != 0 && source->i_type != INODE_DIR) {
		inode_release(source);
		return ENOTDIR;
	}

	/* Keeps a source that a mount covers, or that holds one, in its place. */
	error = mount_namespace_check_inode(source);
	if (error != 0) {
		inode_release(source);
		return error;
	}

	error = backing_mutation_begin_inode(source, &source_guard);
	if (error != 0) {
		inode_release(source);
		return error;
	}

	if ((source->i_flags & (INODE_ROOT |
	    INODE_SWAPFILE | INODE_LOOPFILE)) != 0) {
		backing_mutation_end(&source_guard);
		inode_release(source);
		return EBUSY;
	}

	if (source->i_type == INODE_DIR && !inode_same(od, nd)) {
		error = inode_is_ancestor(source, nd, &ancestor);
		if (error == 0 && ancestor)
			error = EINVAL;
		if (error != 0) {
			backing_mutation_end(&source_guard);
			inode_release(source);
			return error;
		}
	}

	/* Looks up what the new name refers to now. */
	error = inode_lookup(nd, nn, &target);
	if (error == 0) {
		/* A new spelling of the source's own name is a free name. */
		respelled = inode_rename_respells(od, on, nd, nn, source, target);
		if (respelled) {
			inode_release(target);
			error = ENOENT;
		}
	}

	/* Guards a replaced target and checks it matches the source's kind. */
	if (error == 0) {
		/* The namespace lock makes destination refusal atomic with rename. */
		if ((flags & RENAME_NOREPLACE) != 0) {
			inode_release(target);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return EEXIST;
		}

		/* A slash after the new name asks for a directory; a directory already there is judged below. */
		if ((nn->cn_flags & COMPONENT_DIRECTORY) != 0 &&
		    source->i_type != INODE_DIR &&
		    target->i_type != INODE_DIR) {
			inode_release(target);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return ENOTDIR;
		}

		error = mount_namespace_check_inode(target);
		if (error != 0) {
			inode_release(target);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return error;
		}

		if (target == source || (target->i_mount == source->i_mount &&
		    target->i_ino == source->i_ino)) {
			inode_release(target);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return 0;
		}

		error = backing_mutation_begin_inode(target, &target_guard);
		if (error != 0) {
			inode_release(target);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return error;
		}

		target_guarded = 1;
		if ((target->i_flags & (INODE_ROOT |
		    INODE_SWAPFILE | INODE_LOOPFILE)) != 0) {
			inode_release(target);
			backing_mutation_end(&target_guard);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return EBUSY;
		}

		if (source->i_type == INODE_DIR && target->i_type != INODE_DIR) {
			inode_release(target);
			backing_mutation_end(&target_guard);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return ENOTDIR;
		}

		if (source->i_type != INODE_DIR && target->i_type == INODE_DIR) {
			inode_release(target);
			backing_mutation_end(&target_guard);
			backing_mutation_end(&source_guard);
			inode_release(source);
			return EISDIR;
		}

		/* Keeps the replaced target until its cache entries are forgotten. */
		replaced = target;
	} else if (error != ENOENT) {
		backing_mutation_end(&source_guard);
		inode_release(source);
		return error;
	} else if ((nn->cn_flags & COMPONENT_DIRECTORY) != 0 &&
	    source->i_type != INODE_DIR) {
		/* A free new name with a slash after it takes only a directory. */
		backing_mutation_end(&source_guard);
		inode_release(source);
		return ENOTDIR;
	}

	/*
	 * External filesystems run without the namespace transaction gate and
	 * must enforce RENAME_NOREPLACE atomically themselves; in-kernel
	 * filesystems already had it checked under the gate and expect zero.
	 */
	external = inode_is_external(od);
	if (external)
		op_flags = flags;
	else
		op_flags = 0U;

	/* Runs the filesystem rename and updates both directories. */
	if (od->i_op != NULL && od->i_op->rename != NULL)
		error = od->i_op->rename(od, on, nd, nn, op_flags);
	else
		error = EOPNOTSUPP;
	if (error == 0) {
		namecache_remove(od, on);
		namecache_remove(nd, nn);
		inode_dir_changed(od);
		if (!inode_same(nd, od))
			inode_dir_changed(nd);

		/*
		 * A directory's visible ".." entry changes on reparenting; its
		 * cached ".." would hold the old parent until evicted.
		 */
		if (source->i_type == INODE_DIR && !inode_same(od, nd)) {
			namecache_purge_inode(source);
			inode_dir_changed(source);
		}

		/* A replaced directory is gone: its entries would keep it and its parent. */
		if (replaced != NULL && replaced->i_type == INODE_DIR)
			namecache_purge_inode(replaced);

		/*
		 * A replaced file that lost its last name drops its idle page
		 * cache: the cache holds a read handle of its own and would keep
		 * the storage until it is evicted.
		 */
		if (replaced != NULL && replaced->i_type == INODE_REG &&
		    (replaced->i_flags & INODE_DEAD) != 0 &&
		    vm_object_cache_discard_inode != NULL)
			(void)vm_object_cache_discard_inode(replaced);

		inode_touch(od, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
		if (!inode_same(nd, od))
			inode_touch(nd, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	if (target_guarded)
		backing_mutation_end(&target_guard);
	if (replaced != NULL)
		inode_release(replaced);
	backing_mutation_end(&source_guard);
	inode_release(source);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Adds a hard link to a non-directory within one mount.
 */
static int
inode_link_locked(
	struct inode *directory,
	const struct componentname *name,
	struct inode *target)
{
	struct backing_mutation_guard guard;
	int error;

	/* A link stays inside one mount and never names a directory. */
	if (directory == NULL || name == NULL || target == NULL)
		return EINVAL;
	if (directory->i_type != INODE_DIR)
		return ENOTDIR;
	if (target->i_type == INODE_DIR)
		return EPERM;
	if (directory->i_mount != target->i_mount)
		return EXDEV;
	if (readonly(directory))
		return EROFS;

	/* Refuses a slash after the new name, which a link to a non-directory cannot take. */
	error = new_name_check(directory, name);
	if (error != 0)
		return error;

	/*
	 * Refuses a target whose last name was removed.
	 *
	 * The caller resolved the target before it entered the namespace
	 * transaction, so a removal that won the transaction may have taken
	 * the last name since.  Linking it again would give a name to an
	 * inode that is already marked dead.
	 */
	if ((target->i_flags & INODE_DEAD) != 0)
		return ENOENT;

	/* Excludes conflicting claims on the target for the link. */
	error = backing_mutation_begin_inode(target, &guard);
	if (error != 0)
		return error;

	/* Delegates to the filesystem. */
	if (directory->i_op != NULL && directory->i_op->link != NULL)
		error = directory->i_op->link(directory, name, target);
	else
		error = EOPNOTSUPP;
	backing_mutation_end(&guard);

	/* A successful link updates the directory and the target; the filesystem has counted the new name. */
	if (error == 0) {
		inode_dir_changed(directory);
		inode_touch(target, INODE_ATTR_CTIME);
		inode_touch(directory, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Creates a symbolic link in a directory.
 */
static int
inode_symlink_locked(
	struct inode *directory,
	const struct componentname *name,
	const char *target,
	const struct inode_creation_request *request,
	struct inode **result)
{
	int error;

	/* Requires a directory and a non-empty link target. */
	if (directory == NULL ||
	    name == NULL ||
	    target == NULL ||
	    result == NULL ||
	    !creation_request_valid(request) ||
	    request->type != INODE_SYMLINK)
		return EINVAL;
	if (directory->i_type != INODE_DIR)
		return ENOTDIR;
	if (target[0] == '\0')
		return ENOENT;
	if (readonly(directory))
		return EROFS;

	/* Refuses a slash after the name, which a symbolic link cannot take. */
	error = new_name_check(directory, name);
	if (error != 0)
		return error;

	/* Delegates to the filesystem. */
	if (directory->i_op != NULL && directory->i_op->symlink != NULL)
		error = directory->i_op->symlink(directory, name, target, request,
		    result);
	else
		error = EOPNOTSUPP;

	/* A successful change updates the directory. */
	if (error == 0) {
		inode_dir_changed(directory);
		inode_touch(directory, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Reports the pool index of a pool inode, or -1. */
static int
common_index(
	const struct inode *inode)
{
	unsigned i;

	for (i = 0; i < INODE_COMMON_MAX; i++) {
		if (&common_pool[i] == inode)
			return (int)i;
	}

	return -1;
}

/*
 * Takes storage for a new inode.
 *
 * A filesystem that allocates its own inodes is asked first.  Any other
 * inode comes from the static pool, which serves the filesystems mounted
 * before the general allocator exists, and from the heap once the pool is
 * used up, so that many tmpfs files or open pipes do not leave the rest of
 * the system without inodes (BUG-029).  The storage's origin is recorded
 * in i_storage for destroy_inode.
 *
 * Reports 0 and stores the inode in result, or why none could be had: the
 * error of the filesystem that was asked (ENFILE for a full fixed table,
 * ENOMEM for lack of memory), or ENOMEM when the heap has none.
 */
static int
inode_storage_take(
	struct mount *mountp,
	struct inode **result)
{
	struct inode *inode;
	unsigned long irq;
	unsigned i;
	int evicted;
	int error;

	/*
	 * A filesystem with its own inodes provides the storage.  Its pool
	 * is fixed (FAT's holds 256 for every FAT mount), and the cache keeps
	 * inodes nothing uses any more, so a full pool first gives back one of
	 * those of the same filesystem type (BUG-076).
	 */
	if (mountp != NULL && mountp->m_type != NULL &&
	    mountp->m_type->alloc_inode != NULL) {
		error = ENOMEM;
		for (i = 0; i <= INODE_STORAGE_EVICT_MAX; i++) {
			inode = NULL;
			error = mountp->m_type->alloc_inode(mountp, &inode);
			if (error == 0) {
				inode->i_storage = INODE_STORAGE_FILESYSTEM;
				*result = inode;
				return 0;
			}

			/* A resident filesystem's inodes are not in the cache, so none can be given back. */
			if (inode_mount_resident(mountp))
				break;

			/* Stops when nothing of the type can be given back. */
			if (i == INODE_STORAGE_EVICT_MAX)
				break;
			evicted = evict_filesystem_inode(mountp->m_type);
			if (!evicted)
				break;
		}

		/* Reports why the filesystem has no inode to give. */
		return error;
	}

	/* Takes a free slot of the pool. */
	inode = NULL;
	irq = spin_lock_irqsave(&inode_cache_lock);

	/* Looks for the first slot nobody uses. */
	for (i = 0; i < INODE_COMMON_MAX; i++) {
		if (!common_used[i]) {
			common_used[i] = 1;
			inode = &common_pool[i];
			break;
		}
	}

	/* Lets other allocations look at the pool again. */
	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* Records a pool slot as such. */
	if (inode != NULL) {
		inode->i_storage = INODE_STORAGE_POOL;
		*result = inode;
		return 0;
	}

	/* A full pool falls back to the heap. */
	inode = kern_calloc(1, sizeof(*inode));
	if (inode == NULL)
		return ENOMEM;

	/* Succeeded: the heap inode is freed to the heap again. */
	inode->i_storage = INODE_STORAGE_HEAP;
	*result = inode;
	return 0;
}

/*
 * Gives back the storage of one cached inode of a filesystem type that
 * nothing uses any more.
 *
 * Only an inode that the cache alone holds is taken: not one that is open
 * or referenced (a swap file or loop image is), not a dirty one, not a
 * mount root, and not a dead one (an unlinked file whose storage its
 * filesystem still has to release).  One that holds a failure nobody was
 * told of is taken only when there is no other.  Reports whether one was
 * given back.
 */
static int
evict_filesystem_inode(
	const struct filesystem_type *type)
{
	struct inode *inode;
	struct inode *victim;
	unsigned long irq;
	unsigned refs;
	unsigned i;
	unsigned found;
	unsigned last;
	int untold;

	/* Nothing is taken yet. */
	victim = NULL;
	found = INODE_CACHE_MAX;
	last = INODE_CACHE_MAX;
	irq = spin_lock_irqsave(&inode_cache_lock);

	/* Looks for a clean inode of the type that only the cache holds. */
	for (i = 0; i < INODE_CACHE_MAX; i++) {
		inode = inode_cache[i];
		if (inode == NULL || inode == INODE_CACHE_RESERVED)
			continue;
		if (inode_cache_mount[i] == NULL)
			continue;
		if (inode_cache_mount[i]->m_type != type)
			continue;
		refs = refcount_load(&inode->i_refs);
		if (refs != 1)
			continue;
		if ((inode->i_flags & (INODE_DIRTY | INODE_ROOT | INODE_DEAD |
		    INODE_SWAPFILE | INODE_LOOPFILE)) != 0)
			continue;

		/* Keeps one that alone knows of a failure for the last. */
		untold = inode_failure_untold(inode);
		if (untold) {
			if (last == INODE_CACHE_MAX)
				last = i;
			continue;
		}

		found = i;
		break;
	}

	/* Falls back on one that holds a failure; its mount has it too. */
	if (found == INODE_CACHE_MAX)
		found = last;

	/* Takes it and the cache's reference out of the cache. */
	if (found != INODE_CACHE_MAX) {
		victim = inode_cache[found];
		inode_cache_clear_slot(found);
		(void)refcount_put(&victim->i_refs);
	}

	/* Lets the cache change again. */
	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* Nothing of the type could be given back. */
	if (victim == NULL)
		return 0;

	/* Succeeded: its storage returns to the filesystem. */
	destroy_inode(victim);
	return 1;
}

/*
 * Tells whether an inode holds the only record of a write of its file that
 * failed: nobody was told yet, and a file opened later would be.  A file
 * without a name has nobody left to ask.
 */
static int
inode_failure_untold(
	struct inode *inode)
{
	int untold;

	/* A kernel without the records has none to keep. */
	if (io_error_untold == NULL)
		return 0;
	if ((inode->i_flags & INODE_DEAD) != 0)
		return 0;

	/* Asks the file's record. */
	untold = io_error_untold(&inode->i_write_error);

	/* Succeeded: whether the record is still wanted. */
	return untold;
}

/* Empties one cache slot and its mount; the caller holds the cache lock. */
static void
inode_cache_clear_slot(
	unsigned slot)
{
	struct inode *inode;

	/* The inode leaves the index and no longer names the slot. */
	inode = inode_cache[slot];
	inode_hash_remove_locked(slot);
	if (inode != NULL && inode != INODE_CACHE_RESERVED)
		inode->i_cache_slot = 0;

	/* The slot neither holds an inode nor names a mount any more. */
	inode_cache[slot] = NULL;
	inode_cache_mount[slot] = NULL;
}

/* Picks the bucket of the cache's index a mount and a number fall in. */
static unsigned
inode_hash_bucket(
	const struct mount *mountp,
	ino_t ino)
{
	uint64_t mixed;

	/* Mixes the number with the mount's address and keeps as many bits as there are buckets. */
	mixed = (uint64_t)ino ^ ((uint64_t)(uintptr_t)mountp >> 4);
	mixed *= 0x9e3779b97f4a7c15ULL;
	mixed ^= mixed >> 32;

	/* Succeeded: the bucket. */
	return (unsigned)(mixed & (uint64_t)(INODE_CACHE_MAX - 1U));
}

/* Puts a slot's inode on the chain of its mount and number; the caller holds the cache lock. */
static void
inode_hash_insert_locked(
	unsigned slot)
{
	unsigned bucket;

	/* Records the number the slot is indexed by and links it at the head of its chain. */
	inode_cache_ino[slot] = inode_cache[slot]->i_ino;
	bucket = inode_hash_bucket(inode_cache_mount[slot], inode_cache_ino[slot]);
	inode_hash_next[slot] = inode_hash_head[bucket];
	inode_hash_head[bucket] = slot + 1U;
	inode_cache_hashed[slot] = 1U;
}

/* Takes a slot off the chain it was indexed on, if it is on one; the caller holds the cache lock. */
static void
inode_hash_remove_locked(
	unsigned slot)
{
	unsigned *link;

	/* A slot that is not indexed has nothing to leave. */
	if (!inode_cache_hashed[slot])
		return;

	/* Walks the chain of the slot's mount and number to the link that refers to it. */
	link = &inode_hash_head[inode_hash_bucket(inode_cache_mount[slot], inode_cache_ino[slot])];
	while (*link != slot + 1U) {
		if (*link == 0U)
			HAL_FATAL("inode cache slot missing from its index chain");
		link = &inode_hash_next[*link - 1U];
	}

	/* Unlinks it. */
	*link = inode_hash_next[slot];
	inode_hash_next[slot] = 0;
	inode_cache_hashed[slot] = 0U;
}

/* Tells whether a mount's filesystem keeps its inodes resident instead of in the cache. */
static int
inode_mount_resident(
	const struct mount *mountp)
{
	if (mountp == NULL)
		return 0;
	if (mountp->m_type == NULL)
		return 0;
	if ((mountp->m_type->fs_flags & FILESYSTEM_RESIDENT) == 0)
		return 0;

	/* The filesystem's inodes are the files themselves. */
	return 1;
}

/* Puts an inode at the head of its mount's list of resident inodes; the caller holds the cache lock. */
static void
inode_resident_link_locked(
	struct inode *inode)
{
	struct mount *mountp;

	/* The list is doubly linked so that one inode can leave it in constant time. */
	mountp = inode->i_mount;
	inode->i_resident_prev = NULL;
	inode->i_resident_next = mountp->m_resident;
	if (mountp->m_resident != NULL)
		mountp->m_resident->i_resident_prev = inode;
	mountp->m_resident = inode;

	/* The counts say how many inodes the mount and the whole system keep resident. */
	mountp->m_resident_count++;
	inode_resident_total++;
	inode->i_resident = 1;
}

/* Takes an inode off its mount's list of resident inodes; the caller holds the cache lock. */
static void
inode_resident_unlink_locked(
	struct inode *inode)
{
	struct mount *mountp;

	mountp = inode->i_mount;

	/* Joins the neighbours, or moves the head when the inode was first. */
	if (inode->i_resident_prev != NULL)
		inode->i_resident_prev->i_resident_next = inode->i_resident_next;
	else
		mountp->m_resident = inode->i_resident_next;
	if (inode->i_resident_next != NULL)
		inode->i_resident_next->i_resident_prev = inode->i_resident_prev;

	/* The inode names no neighbour and no longer counts as resident. */
	inode->i_resident_prev = NULL;
	inode->i_resident_next = NULL;
	inode->i_resident = 0;
	if (mountp->m_resident_count != 0)
		mountp->m_resident_count--;
	if (inode_resident_total != 0)
		inode_resident_total--;
}

/*
 * Tells whether an inode of a mount is referenced beyond the cache's own
 * reference, the mount's reference to its root, and the references that
 * directory entries hold; the caller holds the cache lock.
 */
static int
inode_busy_beyond_cache(
	const struct mount *mountp,
	const struct inode *inode)
{
	unsigned allowed;
	unsigned internal;

	/* The root inode also carries the mount's own reference. */
	if (inode == mountp->m_root)
		allowed = 2U;
	else
		allowed = 1U;

	/* Directory entries retire only after this entire mount is admitted. */
	internal = atomic_load_acquire(&inode->i_namespace_refs);
	if (internal > UINT_MAX - allowed)
		return 1;

	allowed += internal;
	if (refcount_load(&inode->i_refs) > allowed)
		return 1;

	/* Nothing outside the mount holds the inode. */
	return 0;
}

/* Starts a freshly taken inode with the cache's reference and the caller's, and no state. */
static void
inode_initialize(
	struct inode *inode,
	struct mount *mountp)
{
	enum inode_storage storage;

	/* Clears the inode but for the record of where its storage came from. */
	storage = inode->i_storage;
	kern_memset(inode, 0, sizeof(*inode));
	inode->i_storage = storage;
	inode->i_mount = mountp;
	inode->i_dirseq = 1;

	/* One cache reference and one reference returned to the caller. */
	refcount_init(&inode->i_refs, 2);
	(void)mutex_init(&inode->i_io_lock, LOCK_RANK_INODE_IO, "inode I/O");

	/* Many threads fault on one file through this lock; one that keeps losing must get its turn. */
	mutex_set_fair(&inode->i_io_lock);
	spin_init(&inode->i_vm_lock, LOCK_RANK_VM_RESIZE, "inode VM resize");
	waitq_init(&inode->i_vm_waitq, "inode VM resize");
	(void)mutex_init(&inode->i_lock, LOCK_RANK_INODE, "inode");
}

/* Reports the cache slot of an inode, or -1; the caller holds the cache lock. */
static int
cache_index(
	const struct inode *inode)
{
	unsigned slot;

	/* The slot the inode records, if the slot still holds it. */
	slot = inode->i_cache_slot;
	if (slot != 0U && slot <= INODE_CACHE_MAX && inode_cache[slot - 1U] == inode)
		return (int)(slot - 1U);

	/* The inode is not in the cache. */
	return -1;
}

/* Sets the selected timestamps of an inode in memory to the current time. */
static void
inode_stamp(
	struct inode *inode,
	unsigned mask)
{
	struct inode_time now;
	int external;

	/*
	 * External filesystems run namespace mutations without the shared
	 * transaction gate and keep timestamps under their own lock; writing
	 * the 16-byte timestamps here without a lock would race.
	 */
	external = inode_is_external(inode);
	if (external)
		return;

	/* Stamps the requested timestamps with one reading of the clock. */
	clock_realtime(&now.tv_sec, &now.tv_nsec);
	if (mask & INODE_ATTR_ATIME)
		inode->i_atime = now;
	if (mask & INODE_ATTR_MTIME)
		inode->i_mtime = now;
	if (mask & INODE_ATTR_CTIME)
		inode->i_ctime = now;
}

/* Describes the attributes an inode has, which setattr can give it again. */
static void
inode_attributes(
	const struct inode *inode,
	struct stat *status)
{
	/* The mode and the owners. */
	kern_memset(status, 0, sizeof(*status));
	status->st_mode = inode->i_mode;
	status->st_uid = inode->i_uid;
	status->st_gid = inode->i_gid;

	/* The times. */
	status->st_atim.tv_sec = inode->i_atime.tv_sec;
	status->st_atim.tv_nsec = inode->i_atime.tv_nsec;
	status->st_mtim.tv_sec = inode->i_mtime.tv_sec;
	status->st_mtim.tv_nsec = inode->i_mtime.tv_nsec;
	status->st_ctim.tv_sec = inode->i_ctime.tv_sec;
	status->st_ctim.tv_nsec = inode->i_ctime.tv_nsec;
}

/* Tears down an inode that has left the cache. */
static void
destroy_inode(
	struct inode *inode)
{
	struct mount *mountp;
	enum inode_storage storage;
	void *special;
	int pindex;
	unsigned long irq;

	void (*special_destroy)(void *);

	/* Destroys the special endpoint, then lets the filesystem reclaim. */
	record_lock_inode_destroy(inode);
	mutex_lock(&inode->i_lock);

	special = inode->i_special;
	special_destroy = inode->i_special_destroy;
	inode->i_special = NULL;
	inode->i_special_destroy = NULL;

	mutex_unlock(&inode->i_lock);

	if (special != NULL && special_destroy != NULL)
		special_destroy(special);
	if (inode->i_op != NULL && inode->i_op->reclaim != NULL)
		inode->i_op->reclaim(inode);

	/*
	 * Leaves the mount the barrier the file still owes: nothing else keeps
	 * it for the msync() of a later mapping.  A file with no name left is
	 * never mapped again.
	 */
	mountp = inode->i_mount;
	if (mountp != NULL && inode->i_vm_unsettled != 0 && inode->i_linkcount != 0)
		__atomic_store_n(&mountp->m_vm_unsettled, 1U, __ATOMIC_RELEASE);

	/* Returns the storage to the pool, the heap, or the filesystem. */
	storage = inode->i_storage;
	pindex = common_index(inode);
	if (storage == INODE_STORAGE_HEAP) {
		kern_free(inode);
	} else if (pindex >= 0) {
		kern_memset(inode, 0, sizeof(*inode));
		irq = spin_lock_irqsave(&inode_cache_lock);
		common_used[pindex] = 0;
		spin_unlock_irqrestore(&inode_cache_lock, irq);
	} else if (mountp != NULL && mountp->m_type != NULL &&
	    mountp->m_type->free_inode != NULL) {
		mountp->m_type->free_inode(inode);
	}
}

/*
 * Reserves a cache slot, evicting a clean unreferenced inode if needed.
 *
 * An inode that holds a failure nobody was told of is evicted only when
 * there is no other: a later fsync() of its file would answer success.
 */
static int
reserve_cache_slot(
	struct inode **victim)
{
	unsigned i;
	unsigned found;
	unsigned last;
	unsigned long irq;
	struct inode *inode;
	int untold;

	irq = spin_lock_irqsave(&inode_cache_lock);

	*victim = NULL;

	/* A free slot is reserved directly. */
	for (i = 0; i < INODE_CACHE_MAX; i++) {
		if (inode_cache[i] == NULL) {
			inode_cache[i] = INODE_CACHE_RESERVED;
			spin_unlock_irqrestore(&inode_cache_lock, irq);
			return (int)i;
		}
	}

	/* Otherwise a clean inode held only by the cache is looked for. */
	found = INODE_CACHE_MAX;
	last = INODE_CACHE_MAX;
	for (i = 0; i < INODE_CACHE_MAX; i++) {
		inode = inode_cache[i];
		if (inode == INODE_CACHE_RESERVED)
			continue;
		if (refcount_load(&inode->i_refs) != 1)
			continue;
		if ((inode->i_flags & (INODE_DIRTY | INODE_ROOT)) != 0)
			continue;

		/* Keeps one that alone knows of a failure for the last. */
		untold = inode_failure_untold(inode);
		if (untold) {
			if (last == INODE_CACHE_MAX)
				last = i;
			continue;
		}

		found = i;
		break;
	}

	/* Falls back on one that holds a failure; its mount has it too. */
	if (found == INODE_CACHE_MAX)
		found = last;

	/* Every inode is in use. */
	if (found == INODE_CACHE_MAX) {
		spin_unlock_irqrestore(&inode_cache_lock, irq);
		return -1;
	}

	/* The victim leaves the index and the slot, which stays reserved. */
	inode = inode_cache[found];
	inode_hash_remove_locked(found);
	inode->i_cache_slot = 0;
	inode_cache[found] = INODE_CACHE_RESERVED;
	inode_cache_mount[found] = NULL;
	(void)refcount_put(&inode->i_refs);
	*victim = inode;

	spin_unlock_irqrestore(&inode_cache_lock, irq);

	/* Succeeded: the reserved slot. */
	return (int)found;
}

/* Tests whether an inode lives on a read-only mount. */
static int
readonly(
	const struct inode *inode)
{
	if (inode == NULL)
		return 0;
	if (inode->i_mount == NULL)
		return 0;
	if ((inode->i_mount->m_flags & MOUNT_READ_ONLY) != 0)
		return 1;
	return 0;
}

/* Tests whether an inode belongs to an external filesystem mount. */
static int
inode_is_external(
	const struct inode *inode)
{
	/* Rejects a missing inode, mount, or filesystem type. */
	if (inode == NULL ||
	    inode->i_mount == NULL ||
	    inode->i_mount->m_type == NULL)
		return 0;

	/* External filesystems carry FILESYSTEM_EXTERNAL on their type. */
	if ((inode->i_mount->m_type->fs_flags & FILESYSTEM_EXTERNAL) != 0U)
		return 1;

	/* Any other mount runs inside the kernel. */
	return 0;
}

/* Takes a regular file's I/O lock outside any content or resize transaction. */
static int
inode_content_io_lock(
	struct inode *inode)
{
	int error;

	/*
	 * Enter the regular-file content domain before changing privilege
	 * metadata.  A content/resize owner deliberately drops i_io while
	 * revoking mappings and writing old dirty data, so taking the mutex
	 * alone would enter the middle of its transaction.  Wait for the
	 * publication gate, acquire i_io, then recheck to close that
	 * hand-off window.
	 */
	if (vm_object_inode_io_wait == NULL ||
	    vm_object_inode_resize_active == NULL) {
		mutex_lock(&inode->i_io_lock);
		return 0;
	}

	for (;;) {
		error = vm_object_inode_io_wait(inode);
		if (error != 0)
			return error;
		mutex_lock(&inode->i_io_lock);
		if (!vm_object_inode_resize_active(inode))
			return 0;
		mutex_unlock(&inode->i_io_lock);
	}
}

/* Tests whether a creation request is internally consistent. */
static int
creation_request_valid(
	const struct inode_creation_request *request)
{
	if (request == NULL ||
	    request->origin < INODE_CREATION_USER ||
	    request->origin > INODE_CREATION_PRESERVE ||
	    request->type <= INODE_NONE ||
	    request->type > INODE_FIFO ||
	    (request->mode & S_IFMT) != 0)
		return 0;
	if (request->type != INODE_CHAR && request->type != INODE_BLOCK &&
	    request->rdev != 0)
		return 0;
	if ((request->type == INODE_SOCKET) != (request->special != NULL))
		return 0;

	/* Only a preserving request names a source, and it must match. */
	if (request->origin == INODE_CREATION_PRESERVE) {
		if (request->source == NULL)
			return 0;
		if (request->source->i_type != request->type)
			return 0;
		return 1;
	}

	if (request->source != NULL)
		return 0;
	return 1;
}

/* Copies one ACL attribute from a source inode to a new child. */
static int
inode_creation_preserve_acl(
	struct inode *source,
	struct inode *child,
	const char *name)
{
	struct posix_acl acl;
	int error;

	/* A source without this ACL leaves the child without one. */
	error = posix_acl_load(source, name, &acl);
	if (error == ENODATA || error == EOPNOTSUPP)
		return 0;
	if (error != 0)
		return error;

	/* Copies the ACL onto the child. */

	/* Reports the failure. */
	error = posix_acl_store(child, name, &acl);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Tests whether two inode pointers name the same object. */
static int
inode_same(
	const struct inode *left,
	const struct inode *right)
{
	if (left == right)
		return 1;
	if (left == NULL || right == NULL)
		return 0;
	if (left->i_mount != right->i_mount)
		return 0;
	if (left->i_ino != right->i_ino)
		return 0;
	return 1;
}

/* Moves a cursor one component towards the root, transferring the reference. */
static int
inode_parent_step(
	struct inode **cursor,
	int *at_root)
{
	static const struct componentname dotdot = {
		.cn_nameptr = "..",
		.cn_namelen = 2,
		.cn_flags = COMPONENT_DOTDOT,
	};
	struct inode *current;
	struct inode *parent;
	int error;

	/*
	 * The VFS transaction lock held by the rename caller keeps every
	 * observed ".." entry stable until the final filesystem rename
	 * commits.
	 */
	if (cursor == NULL || *cursor == NULL || at_root == NULL)
		return EINVAL;
	current = *cursor;
	*at_root = 0;
	if (current->i_mount == NULL || current->i_mount->m_root == NULL)
		return EIO;
	if (inode_same(current, current->i_mount->m_root)) {
		*at_root = 1;
		return 0;
	}

	/* The parent must be a directory of the same mount other than itself. */
	error = inode_lookup(current, &dotdot, &parent);
	if (error != 0)
		return error;
	if (parent->i_type != INODE_DIR || parent->i_mount != current->i_mount) {
		inode_release(parent);
		return EIO;
	}

	if (inode_same(parent, current)) {
		inode_release(parent);
		return EIO;
	}

	inode_release(current);
	*cursor = parent;
	return 0;
}

/* Tests whether the VM object resize protocol is linked in. */
static int
inode_vm_resize_available(
	void)
{
	if (vm_object_inode_io_wait == NULL)
		return 0;
	if (vm_object_inode_resize_active == NULL)
		return 0;
	if (vm_object_resize_begin == NULL)
		return 0;
	if (vm_object_resize_prepare == NULL)
		return 0;
	if (vm_object_resize_commit == NULL)
		return 0;
	if (vm_object_resize_abort == NULL)
		return 0;
	return 1;
}

/* Runs a truncate transaction under the inode I/O lock with a published resize. */
static int
inode_truncate_transaction_impl(
	struct inode *i,
	const struct inode_truncate_request *request,
	struct inode_truncate_result *result)
{
	struct vm_object_resize resize;
	struct inode_truncate_result local_result;
	struct inode_truncate_result inner;
	int delegated;
	int vm_resize;
	int error;

	/* Reports the current size even on a rejected request. */
	if (result == NULL)
		result = &local_result;
	kern_memset(result, 0, sizeof(*result));
	if (i != NULL)
		result->actual_size = i->i_size;
	else
		result->actual_size = 0;
	if (i == NULL || request == NULL || request->size < 0)
		return EINVAL;
	if (i->i_flags & (INODE_SWAPFILE | INODE_LOOPFILE))
		return EBUSY;
	if (readonly(i))
		return EROFS;

	/*
	 * Delegates directly for a filesystem that must not be called under
	 * i_io_lock or a VM resize publication on the outer inode.
	 */
	if (i->i_op != NULL && i->i_op->truncate_unlocked != NULL) {
		error = i->i_op->truncate_unlocked(i, request, result);
		if (error != 0)
			return error;

		/* Succeeded. */
		return 0;
	}

	/* Prepares copy-up before entering the inode I/O domain. */
	if (i->i_op != NULL && i->i_op->prepare_mutation != NULL) {
		error = i->i_op->prepare_mutation(i);
		result->actual_size = i->i_size;
		if (error != 0)
			return error;
	}

	delegated = i->i_op != NULL && i->i_op->truncate_limited != NULL;
retry:
	/* Takes the I/O lock outside any published resize. */
	vm_resize = inode_vm_resize_available();
	if (vm_resize) {
		error = vm_object_inode_io_wait(i);
		if (error != 0)
			return error;
	}

	mutex_lock(&i->i_io_lock);

	/* Close the publication-to-i_io acquisition window. */
	if (vm_resize && vm_object_inode_resize_active(i)) {
		mutex_unlock(&i->i_io_lock);
		goto retry;
	}

	/*
	 * RLIMIT_FSIZE constrains growth, not shrinking or replacement of
	 * data in a file which was already larger when the process limit
	 * was lowered.  Check under i_io_lock so another writer cannot
	 * change the comparison between validation and the filesystem
	 * truncate transaction.
	 */
	if (!delegated && request->size > i->i_size &&
	    (uint64_t)request->size > request->growth_limit) {
		result->limit_exceeded = 1;
		result->actual_size = i->i_size;
		mutex_unlock(&i->i_io_lock);
		return EFBIG;
	}

	/* Publishes and prepares the resize. */
	kern_memset(&resize, 0, sizeof(resize));
	if (vm_resize) {
		error = vm_object_resize_begin(i, request->size, &resize);
		if (error == EBUSY || error == EAGAIN) {
			mutex_unlock(&i->i_io_lock);
			goto retry;
		}

		if (error != 0) {
			mutex_unlock(&i->i_io_lock);
			return error;
		}
	}

	if (resize.active) {
		/*
		 * Fault I/O which predates begin may already be committed to
		 * taking i_io_lock, so preparation must wait without holding
		 * it.
		 */
		mutex_unlock(&i->i_io_lock);
		error = vm_object_resize_prepare(&resize);
		mutex_lock(&i->i_io_lock);
		if (error != 0) {
			vm_object_resize_abort(&resize);
			mutex_unlock(&i->i_io_lock);
			return error;
		}
	}

	/*
	 * Exclude exec/content publication while removing privilege bits.
	 * Doing this immediately before the backend mutation prevents an
	 * executable image from observing new bytes with the old set-id
	 * mode.
	 */
	if (!delegated &&
	    (request->credential != NULL || request->content_change)) {
		if (request->content_change)
			error = vfs_clear_setid_on_content_change(i);
		else
			error = vfs_clear_setid_on_write(i, request->credential);
		if (error != 0) {
			if (resize.active)
				vm_object_resize_abort(&resize);
			mutex_unlock(&i->i_io_lock);
			return error;
		}
	}

	/* Runs the filesystem truncate and commits the published size. */
	if (delegated) {
		kern_memset(&inner, 0, sizeof(inner));
		inner.actual_size = i->i_size;
		error = i->i_op->truncate_limited(i, request, &inner);

		/*
		 * A stacking backend must report the final content inode's
		 * size on every outcome.  Publish it even after EIO: the
		 * mutation may have crossed its irreversible backend boundary
		 * before failing.
		 */
		if (inner.actual_size < 0) {
			if (error == 0)
				error = EIO;
			inner.actual_size = i->i_size;
		}

		i->i_size = inner.actual_size;
		result->actual_size = inner.actual_size;
		result->limit_exceeded = inner.limit_exceeded;
		if (resize.active)
			vm_object_resize_commit(&resize, inner.actual_size);
		if (error == 0)
			inode_touch(i, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
	} else {
		if (i->i_op != NULL && i->i_op->truncate != NULL)
			error = i->i_op->truncate(i, request->size);
		else
			error = EOPNOTSUPP;
		if (error == 0) {
			i->i_size = request->size;
			result->actual_size = request->size;
			if (resize.active)
				vm_object_resize_commit(&resize, request->size);
			inode_touch(i, INODE_ATTR_MTIME | INODE_ATTR_CTIME);
		} else {
			/*
			 * Set-id removal is irreversible even if the backend
			 * reports a later error.  The plain backend contract
			 * has not published a changed EOF, so abort only the
			 * tentative resize state.
			 */
			if (resize.active) {
				i->i_size = resize.old_size;
				vm_object_resize_abort(&resize);
			}

			result->actual_size = i->i_size;
		}
	}

	mutex_unlock(&i->i_io_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Builds a truncate request and runs it as a transaction. */
static int
inode_truncate_limited_impl(
	struct inode *i,
	off_t size,
	uint64_t growth_limit,
	const struct ucred *cred,
	int content_change,
	int *limit_exceeded)
{
	const struct inode_truncate_request request = {
		.size = size,
		.growth_limit = growth_limit,
		.credential = cred,
		.content_change = content_change != 0,
	};
	struct inode_truncate_result result;
	int error;

	error = inode_truncate_transaction(i, &request, &result);
	if (limit_exceeded != NULL)
		*limit_exceeded = result.limit_exceeded;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Tests whether an extended attribute name is non-empty and bounded. */
static int
xattr_name_valid(
	const char *name)
{
	size_t length;

	/* Measures the name without reading past the permitted length. */
	if (name == NULL)
		return 0;
	length = 0;
	while (length <= INODE_XATTR_NAME_MAX && name[length] != '\0')
		length++;

	/* An empty or overlong name is not a valid attribute name. */
	if (length == 0)
		return 0;
	if (length > INODE_XATTR_NAME_MAX)
		return 0;

	/* Reports a usable name. */
	return 1;
}

/*
 * Join before checking attachments and retain the sleeping gate through the
 * backend commit. The outer syscall/copy-up owner keeps its own acquisition.
 */
static int
inode_namespace_enter(
	struct inode *directory,
	const struct componentname *name,
	int creation,
	int *entered)
{
	int error;

	*entered = 0;
	if (directory == NULL || name == NULL)
		return EINVAL;
	*entered = mount_vfs_transaction_join(directory->i_mount);
	if (readonly(directory))
		return EROFS;
	if ((directory->i_flags & INODE_DEAD) != 0)
		return ENOENT;
	error = mount_namespace_check_name(directory, name);
	return creation && error == EBUSY ? EEXIST : error;
}
