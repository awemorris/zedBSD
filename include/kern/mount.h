/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * mount
 */

#ifndef KERN_KERN_MOUNT_H
#define KERN_KERN_MOUNT_H

#include "kern/disk.h"
#include "kern/atomic.h"
#include <kern/io-epoch.h>
#include <kern/io-error.h>
#include <kern/shutdown-limit.h>
#include <uapi/mountinfo.h>
#include <uapi/unmount.h>
#include "kern/backing-claim.h"
#include "kern/lock.h"
#include "kern/waitq.h"
#include <limits.h>
#include <uapi/limits.h>
#include <uapi/types.h>

#ifndef PATH_MAX
#define PATH_MAX		4096U
#endif
#ifndef NAME_MAX
#define NAME_MAX		255U
#endif
#ifndef KERN_PATH_MAX
#define KERN_PATH_MAX		PATH_MAX
#endif

/*
 * The longest mount point path, with its terminating NUL.
 *
 * It is the size of the path field of the mount list the kernel gives to
 * user programs, so a mount point longer than the list can show is refused
 * with ENAMETOOLONG instead of being mounted.
 */
#define KERN_MOUNT_PATH_MAX	256U

_Static_assert(KERN_MOUNT_PATH_MAX <= KERN_MOUNT_INFO_PATH_MAX,
	       "a mount point must fit the mount list's path field");

/*
 * The mounts at once, private ones included.  A kernel for a machine of a
 * few MiB keeps fewer.
 */
#if CONFIG_KERN_SMALL_MEMORY
#define MOUNT_MAX		16U
#else
#define MOUNT_MAX		64U
#endif
#define MOUNT_READ_ONLY		0x00000001U
#define MOUNT_NOSUID		0x00000002U
/* The same bit as MNT_WRITETHRU: writes reach the device synchronously. */
#define MOUNT_WRITE_THROUGH	0x00000004U
/* The same bit as MNT_NOJOURNAL: no journal of metadata changes. */
#define MOUNT_NO_JOURNAL	0x00000008U
/* The same bit as MNT_NOEXEC: no file of the mount is executed. */
#define MOUNT_NOEXEC		0x00000010U
#define MOUNT_PRIVATE_INTERNAL	0x00000002U
#define FILESYSTEM_NODEV	0x00000001U

/*
 * What the sync of a stopped file system does while an unmount writes what is
 * left of it: nothing on the disk, or the closed transaction's seal once more.
 */
#define UNMOUNT_LAST_QUIET	1
#define UNMOUNT_LAST_JOURNAL	2

/*
 * The inodes of the filesystem are the files themselves: each one stays in
 * memory for as long as its file exists and is never evicted, so it takes no
 * slot of the inode cache and is not found by inode_get().  The filesystem
 * reaches its inodes through its own structures, and the mount lists them
 * for unmount (m_resident).
 */
#define FILESYSTEM_RESIDENT	0x00000002U
/*
 * The filesystem keeps the data of its files in memory itself.  A copy of a
 * file's pages in the page cache would not save any I/O, only use the memory
 * twice, so such a file is not kept as an optional cache object.  A mapped
 * file still has an object for as long as it is mapped.  This is a property
 * of where the data lives, separate from where the inodes live
 * (FILESYSTEM_RESIDENT).
 */
#define FILESYSTEM_MEMORY_DATA	0x00000004U
/* The filesystem's callbacks wait for a user program, for long: its mounts are not under the namespace transaction gate. */
#define FILESYSTEM_EXTERNAL	0x00000008U

struct file;
struct inode;
struct mount;
struct ucred;
struct componentname;
struct dirent;
struct statvfs;
struct quota_control;
struct snapshot_control;
struct kern_mount_info;
int mount_info_snapshot(struct kern_mount_info *, unsigned, unsigned *);
struct block_identity;

struct path {
	struct mount *p_mount;
	struct inode *p_inode;
};

enum mount_state {
	MOUNT_STATE_FREE = 0,
	MOUNT_STATE_PREPARING,
	MOUNT_STATE_LIVE,
	MOUNT_STATE_DYING,
	MOUNT_STATE_DEAD,
};

typedef int (*file_extent_cb)(uint64_t, uint64_t, uint32_t, void *);
typedef int (*file_metadata_extent_cb)(uint64_t, uint32_t, void *);

struct filesystem_type {
	const char *fs_name;
	unsigned fs_flags;
	int (*probe)(struct disk *);
	/*
	 * Return 0 after recognizing the disk and filling only filesystem-owned
	 * TYPE/UUID/LABEL metadata, or EOPNOTSUPP for a format mismatch.  Other
	 * errno values report bounded metadata-read or validation failures.
	 */
	int (*identify)(struct disk *, struct block_identity *);
	int (*mount)(struct mount *);
	int (*sync)(struct mount *);
	/*
	 * Optional, for a file system without a disk of its own: the disk its
	 * files are written to, or NULL when no disk holds them.  The caller
	 * holds the mount, which keeps the disk.
	 */
	struct disk *(*storage)(struct mount *);
	/*
	 * Optional: makes the volume refuse writes until it is mounted
	 * again, saying why and with which errno.  The caller holds none of
	 * the file system's locks.  NULL when the file system cannot stop.
	 */
	void (*stop)(struct mount *, const char *reason, int error);
	/*
	 * Optional: 1 when the volume was mounted to be written and has stopped
	 * taking writes; a read-only mount has not stopped.  The caller holds
	 * none of the file system's locks.
	 */
	int (*stopped)(struct mount *);
	int (*statvfs)(struct mount *, struct statvfs *);
	int (*quotactl)(struct mount *, struct quota_control *);
	int (*snapshotctl)(struct mount *, struct snapshot_control *);

	/*
	 * Last failure-capable step before namespace/inode state is destroyed.
	 */
	int (*prepare_unmount)(struct mount *);
	/*
	 * Optional revoked-media preflight, before any destructive cache discard.
	 * Caller closes admission and joins I/O owners. Must not issue backend
	 * I/O, nor mutate state when it refuses: a refused mount is live again.
	 * The commit follows at once. NULL means revoked teardown is unsupported.
	 */
	int (*prepare_unmount_revoked)(struct mount *);
	/* No-fail/no-I/O commit after all owners pass preflight, before file close. */
	void (*commit_unmount_revoked)(struct mount *);
	void (*unmount)(struct mount *);
	/*
	 * Optional: takes the storage of a new inode of the mount.  Reports 0
	 * and stores the inode in the second argument; ENFILE when the
	 * filesystem's fixed table of inodes is full, ENOMEM when memory is
	 * lacking.
	 */
	int (*alloc_inode)(struct mount *, struct inode **);
	void (*free_inode)(struct inode *);
	/* Caller holds the inode I/O lease. 1: allocated existing data,
	 * 0: through required, negative errno: validation failure. */
	int (*writeback_range)(struct file *, off_t, size_t);
	/*
	 * Optional: 1 when a live mount delays its files' page writes by
	 * default (the page cache writes them back itself), 0 otherwise.
	 * Asked once, right after the mount is published.
	 */
	int (*writeback_default)(struct mount *);
	/* Caller retains a prepared backing claim. Report ordered logical and
	 * physical 512-byte sectors; never allocate blocks or retain the callback. */
	int (*file_extents)(struct file *, file_extent_cb, void *);
	/* Optional exclusive metadata ranges in physical 512-byte sectors, never
	 * shared allocation tables.  These protect layout; they are not part of
	 * the logical file I/O map. */
	int (*file_metadata_extents)(struct file *, file_metadata_extent_cb, void *);
	/* Stable file identity across separate mounts; no mutation or admission. */
	int (*file_backing_identity)(struct inode *, struct disk **, uint64_t *);
	/* Optional: judges the access before any other rule, the superuser's too.  0 goes on to the usual rules. */
	int (*access)(const struct inode *, const struct ucred *, int requested);
};

struct mount {
	char m_path[KERN_MOUNT_PATH_MAX];
	char m_name[NAME_MAX + 1U];
	unsigned m_flags;
	struct io_epoch m_write_epoch;
	struct io_error_state m_write_error;
	/* Shared metadata failures have no single data-inode owner. */
	struct io_error_state m_metadata_error;
	volatile uint64_t m_write_error_cursor;
	/*
	 * Nonzero once an inode left memory while its file still owed the
	 * barrier of i_vm_unsettled.  Nobody can tell any more which file that
	 * was, so every VM object made on the mount since starts as owing one.
	 * It is never cleared: an object pays at most one barrier for it.
	 */
	volatile unsigned m_vm_unsettled;
	refcount_t m_refs;
	struct mutex m_lock;
	/*
	 * All mounts share one sleeping namespace transaction gate. It serializes
	 * permission checks, namespace commits and mount admission; ordinary file
	 * I/O does not take it. Stacking filesystems join an already-owned gate.
	 * Lock order: transaction, namespace spinlock (briefly), filesystem locks.
	 */
	struct mutex *m_vfs_transaction_lock;
	struct wait_queue m_waitq;
	enum mount_state m_state;
	unsigned m_internal_flags;
	/* Held from writable mount preparation through LIVE publication. */
	struct backing_mutation_guard m_backing_guard;
	struct disk *m_disk;
	const struct filesystem_type *m_type;
	struct inode *m_root;
	struct mount *m_parent;
	struct path m_cover;
	/* Optional backing entry hidden by this attachment, held by reference. */
	struct inode *m_covered_inode;
	struct mount *m_bind_source;
	struct mount *m_children;
	struct mount *m_sibling;
	void *m_data;
	struct mount *m_next;

	/*
	 * The inodes of a FILESYSTEM_RESIDENT filesystem, which the inode cache
	 * does not hold: the head of their list and how many are on it.  Both
	 * are kept under the inode cache lock; the list stays empty for any
	 * other filesystem.
	 */
	struct inode *m_resident;
	unsigned m_resident_count;

	/*
	 * The dirty pages of its files the page write-back gave up since the
	 * mount, added atomically, which a shutdown's log tells.
	 */
	volatile uint64_t m_pages_dropped;

	/* What a shutdown charged the volume for failing writes; the preparing thread's alone. */
	struct shutdown_limit m_shutdown;

	/* An unmount has said that the volume stopped, so the next one goes on. */
	int m_unmount_told;

	/* The stop was told to the system's events, which hear of it once (mount_tell_stopped; atomic). */
	volatile unsigned m_stop_told;

	/* What a stopped volume's sync does for the unmount that runs it (UNMOUNT_LAST_*), or 0. */
	int m_unmount_last;

	char m_label[32];		/* the source shown for a mount without a disk; empty shows what it showed before */
	uid_t m_owner_uid;		/* who may unmount it besides the superuser */
	unsigned m_owner_set;

	/*
	 * The registry generation of the last object a recorded mount sync
	 * stopped on after spending its failing-file budget; 0 when the next
	 * pass starts from the beginning.  Protected by the VM object
	 * registry lock.
	 */
	uint64_t m_sync_resume;
};

/*
 * The mount data of a disk filesystem: the disk, and the owner a
 * filesystem without owners (FAT) shows for its files when owner_set is
 * nonzero (ws132-p004); otherwise root.
 */
struct fat_mount_args {
	const char *fspec;
	unsigned owner_set;
	uid_t owner_uid;
	gid_t owner_gid;
};

int
filesystem_register(
	const struct filesystem_type *type);

/* Dispatch registered identity callbacks without mounting the disk. */
int
filesystem_identify(
	struct disk *disk,
	struct block_identity *identity);

void
mount_reset(void);

void
path_init(
	struct path *path);

void
mount_ref(
	struct mount *mountp);

void
mount_release(
	struct mount *mountp);

void
path_set(
	struct path *path,
	struct mount *mountp,
	struct inode *inode);

void
path_ref(
	struct path *path);

void
path_release(
	struct path *path);

int
path_equal(
	const struct path *left,
	const struct path *right);

int
mount_root_create(
	const char *type_name,
	int flags,
	void *data,
	struct mount **result);

struct mount *
mount_root_get_ref(void);

int
mount_at(
	const char *type_name,
	const struct path *directory,
	const char *name,
	int flags,
	void *data,
	struct mount **result);

int
mount_bind_at(
	const struct path *source,
	const struct path *directory,
	const char *name,
	struct mount **result);

int
mount_private(
	const char *type_name,
	struct disk *disk,
	int flags,
	void *data,
	struct mount **result);

int
mount_private_lookup(
	struct mount *mountp,
	const char *relative,
	struct path *result);

int
mount_private_promote_root(
	struct mount *mountp,
	struct mount **result);

int
unmount_private(
	struct mount *mountp);

int
mount_private_allow_adoption(
	struct mount *mountp);

int
mount_is_private(
	const struct mount *mountp);

/* Internal filesystem barrier: never reenters VM or consumes sync errors. */
int mount_sync_backend(struct mount *mountp);
int mount_sync_buffer(struct mount *mountp, void *scratch, size_t capacity);

/* Tells whether a mounted volume has stopped taking writes. */
int mount_stopped(struct mount *mountp);
void mount_tell_stopped(struct mount *mountp);

int
mount_sync(
	struct mount *mountp);

int
mount_sync_all(void);

/* The last sync before the machine stops: a volume whose medium is gone does not count. */
int
mount_sync_final(void);

int
mount_disk_writable_busy(
	struct disk *disk);

int
mount_on_device(
	struct disk *disk);

int
mount_statvfs(
	struct mount *mountp,
	struct statvfs *result);

/*
 * Reports the device number a mount's files carry in st_dev: the disk's
 * number, or a synthetic one for a mount without a disk.
 */
dev_t mount_device_number(const struct mount *mountp);

int
mount_quotactl(
	struct mount *mountp,
	struct quota_control *request);

int
mount_snapshotctl(
	struct mount *mountp,
	struct snapshot_control *request);

int
mount(
	const char *type_name,
	const char *dir,
	int flags,
	void *data);

/* Process path operations retain resolved identities across namespace changes. */
struct cwdinfo;
int mount_context(struct cwdinfo *context, const char *type_name, const char *directory, int flags, void *data);
int unmount_context(struct cwdinfo *context, const char *directory);
int unmount_context_flags(struct cwdinfo *, const char *, int, const struct ucred *);

int
unmount(
	const char *dir,
	int flags);

struct mount *
mount_find_ref(
	const char *path);

struct mount *
mount_for_inode(
	const struct inode *inode);

int
mount_lookup_child(
	const struct path *directory,
	const struct componentname *component,
	struct path *result);

int
mount_cross_path_parent(
	const struct path *current,
	struct path *result);

int
mount_readdir_child(
	const struct path *directory,
	unsigned *cursor,
	struct dirent *entry);

int
mount_child_shadows(
	const struct path *directory,
	const char *name);

void
mount_vfs_transaction_enter(
	struct mount *mountp);

void
mount_vfs_transaction_leave(
	struct mount *mountp);

/* Return one only when this call acquired the gate; leave only in that case. */
int
mount_vfs_transaction_join(
	struct mount *mountp);

/* Mounts a filesystem without a disk on a directory that is already open.  *result is not a new reference. */
int
mount_external(
	const struct path *directory,
	const char *type_name,
	int flags,
	void *data,
	struct mount **result);

/* Updates m_flags and m_label of the live external mount that has this m_data under namespace_lock; ENOENT when there is none. */
int
mount_external_update(
	const struct filesystem_type *type,
	const void *data,
	int flags,
	const char *label);

/* Unmounts the live mount of the type that has this m_data; ENOENT when there is none, EBUSY while it is used. */
int
mount_unmount_external(
	const struct filesystem_type *type,
	const void *data);

/* Whether the calling thread holds the namespace transaction gate. */
int
mount_namespace_gate_owned(void);

/* Caller holds the namespace transaction through its filesystem commit.
 * Name checks include attachments in every bind view of the backing parent.
 * Inode checks reject mount anchors and their ancestors (EBUSY), preserving
 * reachability and cached mount paths. Ancestor I/O never holds a spinlock. */
int
mount_namespace_check_name(
	struct inode *directory,
	const struct componentname *name);

int
mount_namespace_check_inode(
	struct inode *inode);

unsigned
mount_count(void);

#endif
