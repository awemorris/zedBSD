/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * File operation
 */

#ifndef KERN_KERN_FILE_H
#define KERN_KERN_FILE_H

#ifndef KERN_HEADER_DRIVER_ONLY
#include <kern/file-io-policy.h>
#include <kern/readahead.h>
#include "kern/inode.h"
#include "kern/mount.h"
#endif
#include "kern/backing-claim.h"
#include "kern/atomic.h"
#include "kern/io-context.h"
#include "kern/lock.h"
#ifndef KERN_HEADER_DRIVER_ONLY
#include "kern/vm-object.h"
#include "kern/writeback.h"
#endif
#include <uapi/fcntl.h>
#include <limits.h>
#include <uapi/limits.h>
#include <stddef.h>
#include <stdint.h>

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
/*
 * The fewest open file descriptions the whole system may hold.  The pool
 * of them grows with the machine's memory (file_pool_init() sizes it): it
 * takes memory as descriptions are opened, and never gives it back, so the
 * most that were open at once stays taken.  A kernel for a machine of a few
 * MiB keeps fewer.  The size of the page cache's share of them follows from
 * this least size.
 */
#if CONFIG_KERN_SMALL_MEMORY
#define KERN_FILE_MAX 256U
#else
#define KERN_FILE_MAX 2048U
#endif

#ifndef NAME_MAX
#define NAME_MAX	255U
#endif

#ifndef O_DIRECTORY
#define O_DIRECTORY	0x0100
#endif

#ifndef O_NOFOLLOW
#define O_NOFOLLOW	0x40000
#endif

/* Public lseek() whence values used by the kernel implementation. */
#ifndef SEEK_DATA
#define SEEK_DATA	3
#endif
#ifndef SEEK_HOLE
#define SEEK_HOLE	4
#endif

/* Range-preparation modes passed to file_prepare() and file_content_get(). */
#define FILE_PREPARE_NONE	0U
#define FILE_PREPARE_READ	1U
#define FILE_PREPARE_WRITE	2U
#define FILE_PREPARE_MAP	3U
#define FILE_PREPARE_MAP_WRITE	4U
#define FILE_PREPARE_READDIR	5U

#endif

struct cwdinfo;
struct ucred;
struct process;
struct file;
struct file_keeper;
struct vm_device_mapping;
struct uaccess_pin;

#ifndef KERN_HEADER_DRIVER_ONLY
/* Kernel-internal; drivers do not see these. */
enum file_io_kind {
	FILE_IO_READ,
	FILE_IO_WRITE,
	FILE_IO_PREAD,
	FILE_IO_PWRITE,
};

struct file_io {
	off_t readahead_start;
	uint64_t readahead_generation;
	unsigned readahead_demand;
	unsigned readahead_observer;
	uint64_t readahead_useful;
	struct writeback_ticket writeback_ticket;
	struct vm_object *writeback_object;
	struct io_context context;
	struct file *file;

	/*
	 * The visible inode owns syscall-level ordering; this is the
	 * final inode whose pages and EOF form the shared VM content
	 * domain.
	 */
	struct inode *content_inode;

	/*
	 * Borrowed for the lifetime of this operation.  Syscall
	 * dispatch keeps process credentials alive until
	 * file_io_end().
	 */
	const struct ucred *credential;

	enum file_io_kind kind;
	off_t offset;
	unsigned internal_flags;
	unsigned synchronous;
	unsigned held_position;

	/* The caller holds the position lock and releases it itself. */
	unsigned position_borrowed;
	unsigned held_inode_io;

	/*
	 * Stacked writes retain the authoritative final inode mutex
	 * for the whole file_io.  This makes a multi-chunk
	 * write/O_APPEND one operation relative to direct aliases of
	 * the lower inode.
	 */
	unsigned require_content_inode_io;

	unsigned held_content_inode_io;

	/*
	 * A stacked operation temporarily drops the visible mutex
	 * while the final content domain performs I/O.  This gate
	 * prevents outer setattr/I/O from taking that mutex and then
	 * waiting back on the final domain.
	 */
	unsigned held_visible_gate;

	/*
	 * A coherent shared-cache read lease spans every transfer
	 * belonging to this file_io, not merely one syscall copy
	 * chunk.
	 */
	unsigned held_content_read;
	unsigned coherent_read;
	struct vm_object *read_object;

	/*
	 * O_APPEND selects the final content inode's EOF at each transfer,
	 * while its VM content transaction excludes competing writers.
	 */
	unsigned append_requested;

	/*
	 * Where the last bytes an append wrote end.  It becomes the shared
	 * position, not offset: a transfer that failed has moved offset to
	 * the EOF of that time already.
	 */
	off_t append_end;

	uint64_t growth_limit;
	unsigned growth_limit_enabled;
	unsigned growth_limit_hit;

	/*
	 * Set after the first regular-file backend write has had its
	 * set-id metadata transition prepared.  One file_io can span
	 * many syscall chunks and iovecs, but the transition is
	 * performed exactly once.
	 */
	unsigned setid_prepared;

	/*
	 * Set once a wait for room for delayed pages failed: the rest of
	 * the transfer goes through the file rather than waiting again.
	 */
	unsigned writeback_wait_failed;

	unsigned transferred;

	/*
	 * Set by a write-back of the page cache that carries no store through
	 * a mapping: the write() that put its bytes in the cache stamped the
	 * file's times already, so the transfer leaves them as they stand,
	 * a utimes() made since then included.
	 */
	unsigned keep_times;

	struct backing_mutation_guard backing_guard;
};

/*
 * A stable view of one regular file. The ordinary begin is exclusive: it revokes
 * writable MAP_SHARED translations, writes their dirty cache image to
 * the backend and then keeps the inode content transaction plus i_io
 * lock until end.  This is intended for multi-read consumers such as
 * exec image loading, not ordinary read(2), whose shared lease is
 * carried by struct file_io. file_exec_snapshot_begin may instead select a
 * shared lease and cache pin for a direct input that cannot change while the
 * lease is held: one on read-only media, under a shared content gate, or one
 * the lease marks as exec text, which refuses writers with ETXTBSY.  That
 * lease holds no inode I/O mutex across reads. Both forms use the same
 * pread/end API.
 */
struct file_content_lease {
	struct vm_object *read_object;
	struct disk *read_disk;
	unsigned shared_read;
	unsigned exec_image;
	struct file *file;
	struct inode *io_inode;
	struct inode *content_inode;
	struct vm_object_content content;
	off_t size;
	unsigned held_content_inode_io;
	unsigned held_visible_gate;
	unsigned held_exec_text;
	unsigned active;
	unsigned transferred;
};

struct dirent {
	ino_t d_ino;
	enum inode_type d_type;
	char d_name[NAME_MAX + 1U];
};

/* The bytes of directory a backend may keep between the entries of one read. */
#define FILE_READDIR_WINDOW_BYTES	2048U

/*
 * A window of a directory's contents that file_readdir_many lends the
 * backend for one call, so that the entries of one block are read once.
 * The backend fills it and tells what it holds; the window is empty when
 * fw_length is zero.
 */
struct file_readdir_window {
	off_t fw_offset;
	size_t fw_length;
	uint8_t fw_bytes[FILE_READDIR_WINDOW_BYTES];
};

/*
 * Operations of a keeper attached to an inner backing file.
 *
 * A keeper reports which prefix of a byte range is ready now without sleeping,
 * exposes a plain read-write handle the VM may retain independently of the
 * inner file's lifetime, and drops the inner file's hold on its final close.
 */
struct file_keeper_ops {
	/* How many of length bytes from offset may be moved now; never sleeps. */
	size_t (*ready)(struct file_keeper *, off_t offset, size_t length);

	/* A file of the same bytes, open for reading and writing, that the VM may keep for as long as it likes; not a new reference. */
	struct file *(*plain)(struct file_keeper *);

	/* Drops the file's hold.  Called at the end of its last close; no lock is held. */
	void (*put)(struct file_keeper *);
};

/*
 * Keeper header embedded in a filesystem's content record and pointed to by
 * an inner backing file's f_keeper field.
 */
struct file_keeper {
	const struct file_keeper_ops *ops;
};

struct file_ops {
	int (*open)(struct file *);
	ssize_t (*read)(struct file *, void *, size_t);
	ssize_t (*write)(struct file *, const void *, size_t);
	ssize_t (*pread)(struct file *, void *, size_t, off_t);
	ssize_t (*pwrite)(struct file *, const void *, size_t, off_t);

	/*
	 * Stacking filesystems forward VM/content-owner I/O without re-entering
	 * the lower inode's generic coherence transaction.
	 */
	ssize_t (*pread_internal)(struct file *, void *, size_t, off_t, unsigned);
	ssize_t (*pwrite_internal)(struct file *, const void *, size_t, off_t, unsigned, const struct ucred *, const struct io_context *);
	int (*readdir)(struct file *, struct dirent *, int *);
	off_t (*seek)(struct file *, off_t, int);
	int (*ioctl)(struct file *, unsigned long, uintptr_t);
	int (*poll)(struct file *, short, short *);
	int (*fsync)(struct file *);
	int (*close)(struct file *);

	/* Driver tokens select a shared device view; success transfers one reference the caller releases. */
	int (*mmap)(struct file *, off_t, size_t, uint32_t, struct vm_device_mapping **);

	/*
	 * Moves bytes between a pinned user range, from its pin_offset, and
	 * the file at an offset without any cache (O_DIRECT).  Only a file
	 * that has it accepts O_DIRECT.  Reports the bytes moved or -errno.
	 */
	ssize_t (*pdirect)(struct file *, int write, const struct uaccess_pin *, size_t pin_offset, size_t, off_t);

	/*
	 * Called each time a descriptor that refers to the file is closed
	 * (close, the descriptor dup2 replaces, exec, the end of the table),
	 * with the process the table belongs to.  Holds no lock; may sleep.
	 */
	void (*descriptor_closed)(struct file *, struct process *);

	/*
	 * The object whose readiness changes an O_ASYNC owner is told of: the
	 * key the file's poll names to poll_wait_object and the readiness
	 * changes name to poll_notify_object.  A file that cannot be followed
	 * has none.  It may prepare the object to report changes, which a
	 * socket does only once something watches it.
	 */
	const void *(*async_key)(struct file *);

	/*
	 * Makes a range ready before a call takes any lock or pins any page.
	 * It may sleep for long.  how is FILE_PREPARE_READ, _WRITE, _MAP,
	 * _MAP_WRITE or _READDIR.  offset is -1 for the shared position,
	 * and a length of SIZE_MAX reaches the end of the file.  NULL when
	 * there is nothing to wait for.
	 */
	int (*prepare)(struct file *, unsigned how, off_t offset, size_t length);

	/*
	 * Changes the size through the description.  The caller holds no lock.
	 * NULL uses the inode's truncate path.
	 */
	int (*truncate)(struct file *, const struct inode_truncate_request *, struct inode_truncate_result *);

	/* Exec closes the file's descriptors even without FD_CLOEXEC. */
	unsigned close_on_exec;
};

struct file {
	struct readahead_state f_readahead;
	volatile uint64_t f_write_error_cursor;
	volatile uint64_t f_metadata_error_cursor;
	/*
	 * A number given when the description is taken, from a counter that
	 * only goes up.  It is never zero and is not reused, so it tells two
	 * open descriptions apart without showing where one lives.
	 */
	uint64_t f_serial;
	struct path f_path;
	struct inode *f_inode;
	struct inode *f_vm_inode;
	const struct file_ops *f_ops;
	off_t f_offset;
	atomic_uint_t f_flags;
	/*
	 * F_SETOWN state for asynchronous-I/O signal delivery: the process
	 * (positive) or process group (negative) that receives SIGIO when the
	 * file becomes ready while O_ASYNC is set.  The fcntl interface
	 * validates and preserves it.  SIGURG for out-of-band data has no
	 * producer yet.
	 */
	volatile int f_signal_owner;

	/*
	 * Which process the positive owner is (its generation), and the
	 * credential of the caller that named the owner.  The signal that
	 * follows readiness is sent only to a process of that generation that
	 * the credential may signal.  They change with the owner, under the
	 * lock of the registry in file-async.c, and the last close drops the
	 * credential.
	 */
	uint64_t f_signal_generation;
	struct ucred *f_signal_cred;
	refcount_t f_refs;
	struct mutex f_lock;
	unsigned f_mount_cursor;
	/*
	 * Set by file_readdir_many under f_lock for the length of one call,
	 * and NULL otherwise: the window the backend's readdir may keep
	 * directory bytes in between the entries of that call.
	 */
	struct file_readdir_window *f_readdir_window;
	void *f_data;
	struct backing_claim *f_backing_claim;
	/* Block administration; f_lock guards publication, final close releases. */
	struct backing_claim *f_block_claim;
	/* Published under the regular inode I/O lock; final close releases it. */
	struct backing_claim *f_format_claim;
	uint64_t f_format_size;
	/* The inode this open holds write access to; final close gives it back. */
	struct inode *f_write_access;

	/*
	 * The file whose bytes this one shows; set once by the file system's
	 * open, owned by this file, NULL for most files.
	 */
	struct file *f_inner;

	/*
	 * What must be told when this file closes, and asked before its bytes
	 * are read; set only on an f_inner.
	 */
	struct file_keeper *f_keeper;
};

int file_format_reserve(struct file *, uint64_t);

int
file_openat(
	struct cwdinfo *context,
	const char *path,
	int flags,
	mode_t mode,
	struct file **result);

int
file_openat_cred(
	struct cwdinfo *context,
	const struct ucred *cred,
	const char *path,
	int flags,
	mode_t mode,
	struct file **result);

int
file_open_exec_image(
	struct cwdinfo *context,
	const char *path,
	struct file **result);

int
file_open_resolved(
	const struct path *resolved,
	int flags,
	struct file **result);

int
file_open_resolved_class(
	const struct path *resolved,
	int flags,
	struct file **result,
	int privileged);

int
file_open_resolved_caller(
	const struct path *resolved,
	int flags,
	struct file **result);

int
file_create_pseudo(
	const struct file_ops *ops,
	int flags,
	void *data,
	struct file **result);

int
file_io_begin_cred(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	struct file_io *io);

int
file_io_begin_held(
	struct file *file,
	const struct ucred *credential,
	struct file_io *io);

int
file_io_begin(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	struct file_io *io);

void
file_io_set_growth_limit(
	struct file_io *io,
	uint64_t limit);

int
file_io_take_growth_limit_hit(
	struct file_io *io);

ssize_t
file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length);

/*
 * Transfers a pinned user range of an O_DIRECT transaction straight between
 * the caller's pages and the file, without a bounce buffer.
 */
ssize_t
file_io_transfer_pinned(
	struct file_io *io,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length);

/* Reports whether a file moves its data without a cache on each transfer. */
int
file_io_direct(
	struct file *file);

ssize_t
file_io_complete(
	struct file_io *io,
	ssize_t result);

void
file_io_end(
	struct file_io *io);

int
file_content_lease_begin(
	struct file *file,
	struct file_content_lease *lease);

/* Immutable direct inputs may use a shared cache lease; others retain copy semantics. */
int file_exec_snapshot_begin(struct file *file, struct file_content_lease *lease);

/*
 * Immutable full cache pages; references may outlive the loader's input lease.
 * The input lease keeps the content from changing, and each page is pinned
 * the first time it is mapped, so that every later mapping of the same
 * offset gets the same page.  A slot stays empty until then.
 */
struct file_exec_snapshot {
	refcount_t refs;
	struct file_content_lease input;
	off_t offset;
	size_t length;
	size_t memory_bytes;
	size_t page_count;
	struct spinlock lock;
	struct vm_object_page *pages[];
};
int file_exec_snapshot_create(struct file_content_lease *input, off_t offset,
    size_t length, struct file_exec_snapshot **result);
int file_exec_snapshot_keep(struct file_exec_snapshot *snapshot, size_t index,
    struct vm_object_page *page);
void file_exec_snapshot_ref(struct file_exec_snapshot *snapshot);
void file_exec_snapshot_put(struct file_exec_snapshot *snapshot);

ssize_t
file_content_lease_pread(
	struct file_content_lease *lease,
	void *buffer,
	size_t length,
	off_t offset);

void
file_content_lease_end(
	struct file_content_lease *lease);

ssize_t
file_read(
	struct file *file,
	void *buffer,
	size_t length);

ssize_t
file_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset);

ssize_t
file_pread_internal(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags);

ssize_t
file_pwrite(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset);

ssize_t
file_pwrite_internal(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags);

ssize_t file_pwrite_context(struct file *file, const void *buffer, size_t length, off_t offset, unsigned flags, const struct ucred *credential, const struct io_context *context);

ssize_t
file_pwrite_internal_cred(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential);

ssize_t
file_write(
	struct file *file,
	const void *buffer,
	size_t length);

int
file_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof);

int
file_readdir_many(
	struct file *file,
	int (*emit)(void *, const struct dirent *, size_t),
	void *context,
	size_t limit,
	size_t *count);

off_t
file_seek(
	struct file *file,
	off_t offset,
	int whence);

int
file_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument);

/*
 * Flush this open file/backend; VM pages are synchronized by vm-object.
 */
int file_fsync_backend(struct file *file);

int
file_fsync(
	struct file *file);

void file_readahead_invalidate(struct file *file);

int
file_close(
	struct file *file);

void
file_ref(
	struct file *file);

static inline int
file_status_flags_get(
	const struct file *file)
{
	return file != NULL ? (int)atomic_load_acquire(&file->f_flags) : 0;
}

void
file_status_flags_update(
	struct file *file,
	int mask,
	int value);

struct inode *
file_vm_inode(
	struct file *file);

/*
 * Gives a new reference to the file whose bytes a transfer moves, after
 * making the range ready (which may sleep for long).  For most files that is
 * the file itself.  FILE_PREPARE_NONE only finds the file.
 */
int
file_content_get(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length,
	struct file **result);

/*
 * Replaces the caller's reference in *filep with a reference to the file
 * whose bytes a transfer moves, after making the range ready.  On an error
 * *filep is as it was.
 */
int
file_content_enter(
	struct file **filep,
	unsigned how,
	off_t offset,
	size_t length);

/* Makes a range ready and changes nothing else. */
int
file_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length);

/*
 * The file the VM may keep for the bytes of file: its keeper's plain one,
 * or the file itself.  Not a new reference.
 */
struct file *
file_object_file(
	struct file *file);

/*
 * Changes the size through an open description, by its own operation or by
 * its inode's.
 */
int
file_truncate_limited_cred(
	struct file *file,
	off_t length,
	uint64_t limit,
	const struct ucred *cred,
	int *limit_exceeded);

/*
 * Sets the pool of open files up for the machine's memory.  The first
 * description cannot be taken before it.
 */
int
file_pool_init(void);

void
file_pool_reset(void);

unsigned
file_count(void);
#endif

#endif
