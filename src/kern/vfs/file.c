/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Open file objects and the generic read/write transaction.
 *
 * A struct file records one open of an inode: its path, status flags,
 * and shared position.  All data transfer goes through file_io_begin(),
 * file_io_transfer(), and file_io_end(), which take the position and
 * inode I/O locks, keep a regular file coherent with any published
 * shared mapping, clear set-id bits before the first write, and apply
 * the RLIMIT_FSIZE growth limit.
 *
 * An open looks its path up once, following symbolic links, and creates a
 * missing name in the directory that lookup ended in, so O_CREAT on a link
 * whose target is missing makes the target.  O_EXCL does not follow the
 * last component: a link there is a name that exists.  When the creation
 * finds that another one took the name first, the whole path is looked up
 * again.
 */

#include "kern/file.h"
#include "kern/file-async.h"
#include "kern/file-backing.h"
#include "kern/firmware-file.h"
#include "kern/mount.h"
#include "kern/io-stats.h"
#include "kern/klog.h"
#include "kern/io-pool.h"
#include "kern/cache-memory.h"
#include "kern/disk.h"
#include "kern/page.h"
#include "kern/pmem.h"
#include "kern/vm-phys.h"
#include "kern/sched.h"
#include "kern/namei.h"
#include "kern/cred.h"
#include "kern/record-lock.h"
#include "kern/filedesc.h"
#include "kern/process.h"
#include "kern/thread.h"
#include "kern/vm-object.h"
#include "kern/boot.h"
#include "kern/fat.h"
#include "file-alloc-retry.h"
#include <kern/kcrt.h>

static int file_substitute_descriptor(struct inode *inode, int flags,
    struct file **result);
static int firmware_file_finish(struct kern_firmware_file *file);
#include "kern/kmem.h"
#include "kern/uaccess.h"
#include <uapi/errno.h>
#include <hal/hal.h>
#include <stdint.h>
#include <uapi/unistd.h>
#include <uapi/fcntl.h>
#include <uapi/ioctl.h>

/*
 * The open file descriptions of the whole system live in a pool that
 * grows by chunks as they are needed.  The most it may hold follows the
 * machine's memory, one description for every 64 KiB of it, but never
 * fewer than KERN_FILE_MAX and never more than FILE_POOL_LIMIT_MAX.
 *
 * A chunk is one page of places (FILE_POOL_CHUNK of them, worked out from
 * the size of a place), so that growing the pool never asks for more than
 * one page of memory.  A chunk is never given back while the pool lives,
 * so it is taken straight from the page allocator: taking it from the
 * kernel heap would use up the small fixed heap, which keeps what the
 * kernel allocates in small pieces.  The table of the chunks is taken once,
 * with kern_calloc; a table of two pages or more comes from the page
 * allocator too, and a smaller one (a small limit) from the fixed heap, once.
 */
#define FILE_POOL_BYTES_PER_FILE 65536U
#define FILE_POOL_LIMIT_MAX 1048576U

/*
 * How many descriptions at the end of the pool only the superuser and the
 * kernel itself may take: 1/32 of it, and at least 32 (but no more than a
 * quarter of a pool that small).
 *
 * Who counts as the taker is decided where a description is asked for.
 * An open or a pipe made for a process, and the handles an overlay opens
 * inside for it, are charged to that process's credential.  The handles the
 * page cache keeps open of its own accord are never the reserve's: they
 * are taken as an unprivileged taker.  The kernel's own opens (a mount,
 * swap-on) and a call with no process may use the reserve.  A pool that
 * users have filled to its limit less the reserve can then still be cleared
 * by a login of the superuser.
 */
#define FILE_POOL_RESERVE_MIN 32U

/*
 * How many cached file handles one open gives back before it reports that
 * the table is full: as many as the page cache can hold.
 */
#define FILE_ALLOC_EVICT_LIMIT (KERN_FILE_MAX / 8U)

#define VFS_BSS __attribute__((section(".vfs_bss")))

#define FILE_HIGH __attribute__((section(".hightext")))

/*
 * How many times an open without O_EXCL looks a name up again after
 * another creation took it between the lookup and the creation.  One more
 * lookup finds the file in every race but one that removes the name again
 * at once; the bound keeps such a churn from holding the open forever.
 */
#define FILE_OPEN_CREATE_ATTEMPTS 8U

/* How many times an external open retries ESTALE from the head of the path. */
#define FILE_OPEN_EXTERNAL_ESTALE_RETRIES 8U

/* How many times a prepared directory read retries EAGAIN before reporting EIO. */
#define FILE_READDIR_PREPARE_ATTEMPTS 8U

#ifdef KERN_USER_ABI_LP64
#define OFF_T_MAX ((off_t)INT64_MAX)
#define OFF_T_MIN ((off_t)INT64_MIN)
#else
#define OFF_T_MAX ((off_t)INT32_MAX)
#define OFF_T_MIN ((off_t)INT32_MIN)
#endif

struct file_format_extents {
	struct backing_claim_extent *entries;
	struct disk *disk;
	uint64_t blocks;
	uint64_t next_block;
	unsigned count;
	unsigned capacity;
};

/*
 * One place of the pool.  The description is the first member, so that a
 * description gives back its place by a cast.
 */
struct file_pool_slot {
	struct file file;
	struct file_pool_slot *next_free;
	uint8_t used;
};

/* How many places a chunk of one page holds. */
#define FILE_POOL_CHUNK \
	((unsigned)(KERN_PAGE_SIZE / sizeof(struct file_pool_slot)))
_Static_assert(sizeof(struct file_pool_slot) <= KERN_PAGE_SIZE,
    "a place of the file pool fits in a page");
_Static_assert(FILE_POOL_CHUNK * sizeof(struct file_pool_slot) <=
    KERN_PAGE_SIZE, "a chunk of the file pool is at most a page");

/*
 * A chunk of the pool, and the physical address its page was taken at,
 * which the page allocator needs to take the page back.
 */
struct file_pool_chunk {
	struct file_pool_slot *slots;
	hal_physaddr_t paddr;
};

struct file_pool_state {
	struct file_pool_chunk *chunks;
	struct file_pool_slot *free_list;
	void *(*alloc)(size_t);
	void (*release)(void *);
	void *(*chunk_alloc)(hal_physaddr_t *);
	void (*chunk_release)(void *, hal_physaddr_t);
	unsigned chunk_count;
	unsigned chunk_max;
	unsigned growing;
	unsigned limit;
	unsigned used;
	unsigned reserve;
};

static struct file_pool_state file_pool;

/* The last number given to a description; the next one is one more. */
static volatile uint64_t file_serial_last;

static struct spinlock file_pool_lock = {
	{ 0 }, LOCK_RANK_FILE, "file pool", 0, 0
};

/*
 * The page cache's way to give back one of its idle file handles.
 *
 * It is weak because a kernel built without the VM object cache has none;
 * every use passes it to file_alloc_retry(), which then does not retry.
 */
extern int vm_object_cache_evict_one(struct mount *) __attribute__((weak));
extern void readahead_reset(struct readahead_state *) __attribute__((weak));
extern void readahead_cancel(struct file *) __attribute__((weak));
extern int readahead_demand_begin(void) __attribute__((weak));
extern void readahead_demand_end(void) __attribute__((weak));
extern int readahead_observe(struct readahead_state *, uint64_t, size_t, uint64_t, uint64_t, int, struct readahead_request *) __attribute__((weak));
extern int readahead_submit(struct file *, struct inode *, const struct readahead_request *) __attribute__((weak));
extern void cache_memory_get_stats(struct cache_memory_stats *) __attribute__((weak));
static void file_readahead_reset_owned(struct file *file);
static int file_readdir_check(struct file *file);
static int file_readdir_locked(struct file *file, struct dirent *entry, int *eof);
static void file_readahead_completed(struct file *file, struct inode *inode, off_t start, ssize_t result, off_t eof, uint64_t generation, uint64_t useful);
extern int vm_object_read_coherent_useful(struct inode *, off_t, void *, size_t, ssize_t *, size_t *) __attribute__((weak));
extern int disk_cache_acquire(struct disk *, struct disk **) __attribute__((weak));
extern void disk_cache_release(struct disk *) __attribute__((weak));
extern void io_error_record(struct io_error_state *, int) __attribute__((weak));
extern void io_error_snapshot(struct io_error_state *, struct io_error_snapshot *) __attribute__((weak));
extern int io_error_observe(const struct io_error_snapshot *, volatile uint64_t *) __attribute__((weak));
extern void io_error_told(struct io_error_state *, uint64_t) __attribute__((weak));
extern uint64_t io_error_open(struct io_error_state *) __attribute__((weak));
extern int io_error_passes(int) __attribute__((weak));
extern int writeback_mount_admit(struct mount *, struct writeback_ticket *) __attribute__((weak));
extern void writeback_pressure(struct writeback_budget *) __attribute__((weak));
extern void writeback_ticket_release(struct writeback_ticket *) __attribute__((weak));
extern int vm_object_writeback_prepare(struct file *, struct vm_object **) __attribute__((weak));
extern void vm_object_writeback_release(struct vm_object *) __attribute__((weak));
extern int vm_object_content_prepare_delayed(struct vm_object_content *, struct vm_object *, struct writeback_ticket *) __attribute__((weak));
extern unsigned vm_object_delayed_pages(struct vm_object *) __attribute__((weak));
extern int writeback_ticket_fill(struct writeback_ticket *, uint64_t) __attribute__((weak));
extern int writeback_ticket_wait(struct writeback_ticket *, uint64_t) __attribute__((weak));
extern int vm_object_page_io(struct vm_object *) __attribute__((weak));
static void file_io_writeback_prepare(struct file_io *io, int flags);
static int file_io_delayed_credit(struct file_io *io, off_t offset, size_t length, uint64_t *bytes);
static int file_io_setid_prepare(struct file_io *io, size_t length);
static int file_io_delayed_allocatable(struct file_io *io);
static ssize_t file_io_delayed_allocate(struct file_io *io, off_t offset, size_t length);
static void file_io_allocation_undo(struct file_io *io, off_t old_size);
static int file_io_allocation_short(struct file_io *io, off_t *old_size, off_t end);
static void file_io_resources_release(struct file_io *io);
extern int vm_object_sync_inode(struct inode *) __attribute__((weak));
extern int vm_object_inode_io_wait(struct inode *inode) __attribute__((weak));
extern int vm_object_inode_resize_active(struct inode *inode)
    __attribute__((weak));
extern void vm_object_write_hold(struct inode *inode) __attribute__((weak));
extern int vm_object_write_hold_wait(struct inode *inode)
    __attribute__((weak));
extern void vm_object_write_hold_end(struct inode *inode)
    __attribute__((weak));
extern int vm_object_resize_begin(struct inode *inode, off_t size,
    struct vm_object_resize *resize) __attribute__((weak));
extern int vm_object_resize_prepare(struct vm_object_resize *resize)
    __attribute__((weak));
extern void vm_object_resize_commit(struct vm_object_resize *resize, off_t size)
    __attribute__((weak));
extern void vm_object_resize_abort(struct vm_object_resize *resize)
    __attribute__((weak));
extern int vm_object_content_begin(struct file *file, off_t offset, size_t length,
    struct vm_object_resize *resize, struct vm_object_content *content)
    __attribute__((weak));
extern int vm_object_content_prepare(struct vm_object_content *content)
    __attribute__((weak));
extern void vm_object_content_commit(struct vm_object_content *content,
    const void *buffer, size_t length) __attribute__((weak));
extern void vm_object_content_abort(struct vm_object_content *content)
    __attribute__((weak));
extern int vm_object_read_coherent(struct inode *inode, off_t offset,
    void *buffer, size_t length, ssize_t *count) __attribute__((weak));
extern int vm_object_content_read_begin(struct inode *inode) __attribute__((weak));
extern void vm_object_content_read_end(struct inode *inode) __attribute__((weak));
extern int vm_object_cache_published(struct inode *inode) __attribute__((weak));
extern void file_regular_io_lock_checkpoint(struct inode *inode)
	__attribute__((weak));
extern void vm_object_cache_prepare(struct file *) __attribute__((weak));
extern int vm_object_cache_pin(struct inode *, struct vm_object **) __attribute__((weak));
extern void vm_object_cache_unpin(struct vm_object *) __attribute__((weak));
extern size_t vm_object_cache_reclaim_pinned(struct vm_object *, size_t)
    __attribute__((weak));
static void file_io_cache_read_prepare(struct file_io *io);
extern unsigned vm_object_cache_drain(struct mount *) __attribute__((weak));
extern int vm_object_backing_busy(const struct backing_claim *)
	__attribute__((weak));
static int file_fsync_backend_locked(struct file *file);
static int file_format_reserve_locked(struct file *file, uint64_t size);
static int file_format_collect_extent(uint64_t file_block, uint64_t disk_block, uint32_t count, void *argument);
static int file_format_finalize(struct file *file, struct backing_claim *claim, uint64_t size);
static int file_format_ioctl(struct file *file, uintptr_t argument);
static int file_nread_ioctl(struct file *file, uintptr_t argument);
static struct file * file_alloc(void);
static struct file * file_alloc_privileged(void);
static int file_alloc_privileged_for(const struct ucred *cred);
static struct file * file_alloc_giving_back(int privileged);
static void file_free(struct file *file);
static int file_io_is_positional(enum file_io_kind kind);
static int file_io_is_write(enum file_io_kind kind);
static int file_io_delayed_fits(struct file_io *io, off_t offset, size_t length);
static int file_vm_resize_available(void);
static int file_vm_content_available(void);
static int file_regular_io_lock(struct inode *inode, unsigned internal_flags);
static int file_io_regular_locks_reacquire(struct file_io *io);
static void file_io_regular_locks_drop(struct file_io *io);
static int file_io_wait_for_readers(struct file_io *io);
static ssize_t file_io_once(struct file *file, enum file_io_kind kind, void *buffer, size_t length, off_t offset, unsigned internal_flags);
static int file_io_start(struct file *file, enum file_io_kind kind, off_t offset, unsigned internal_flags, const struct ucred *credential, struct file_io *io, int position_held);
static int file_mount_is_external(const struct mount *mountp);
static int file_openat_once(struct cwdinfo *context, const struct ucred *cred, const char *path, int flags, mode_t mode, struct file *file, int *file_owned, struct file **result, int exec_image, int *external_stale_out);
static int file_open_lookup_or_create(struct cwdinfo *context, const struct ucred *cred, const char *path, int flags, mode_t mode, struct path *found, int *created, int *external_stale);
static int file_openat_common(struct cwdinfo *context, const struct ucred *cred, const char *path, int flags, mode_t mode, struct file **result, int exec_image);
static int file_open_create_locked(const struct path *parent, const struct componentname *last, const struct ucred *cred, int flags, mode_t mode, struct path *found);
static void file_init_error_cursors(struct file *file);

/*
 * Reserves fixed-size formatting through an existing FAT file description.
 *
 * Idle readers remain usable; competing content and activation mutations fail.
 */
int
file_format_reserve(
	struct file *file,
	uint64_t size)
{
	int error;

	/* Rejects descriptors that cannot represent a regular backing object. */
	if (file == NULL)
		return EBADF;

	/* Validates the object before taking its regular-file I/O mutex. */
	if (file->f_inode == NULL || file->f_inode->i_type != INODE_REG)
		return EINVAL;

	/* Refuses delegated files, which do not own direct block extents. */
	if (file->f_inner != NULL)
		return EINVAL;

	/*
	 * Writes out what the file has in memory first.  A write-cached volume
	 * keeps writes in its cache, and once the file is leased a delayed
	 * write-back into its blocks would be refused.
	 */
	error = file_fsync(file);
	if (error != 0)
		return error;

	/* Closes optional readers before taking any descriptor or inode mutex. */
	if (vm_object_cache_drain != NULL)
		(void)vm_object_cache_drain(NULL);

	/* Serializes reservation publication with positional and ordinary I/O. */
	mutex_lock(&file->f_lock);
	mutex_lock(&file->f_inode->i_io_lock);

	error = file_format_reserve_locked(file, size);

	mutex_unlock(&file->f_inode->i_io_lock);
	mutex_unlock(&file->f_lock);

	/* Reports the reservation result without changing descriptor position. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Opens a path without a credential check.
 */
int
file_openat(
	struct cwdinfo *context,
	const char *path,
	int flags,
	mode_t mode,
	struct file **result)
{
	int error;

	/* Reports the failure. */
	error = file_openat_cred(context, NULL, path, flags, mode, result);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Opens a path with open(2) semantics, creating or truncating the file
 * as the flags ask and checking access against a credential.
 */
int
file_openat_cred(
	struct cwdinfo *context,
	const struct ucred *cred,
	const char *path,
	int flags,
	mode_t mode,
	struct file **result)
{
	/* Reports the result of the shared open. */
	return file_openat_common(context, cred, path, flags, mode, result, 0);
}

/*
 * Opens the file an exec reads its image from.
 *
 * Only a regular file can be an image, so the node is checked right after
 * the lookup and before the backend open.  A FIFO opened for reading
 * would sleep for a writer, and a character device would run its open
 * hook, inside the very exec that must refuse them with EACCES.  A
 * descriptor alias is left to the file it names, which the caller checks.
 */
int
file_open_exec_image(
	struct cwdinfo *context,
	const char *path,
	struct file **result)
{
	/* Reports the result of the shared open. */
	return file_openat_common(context, NULL, path, O_RDONLY, 0, result, 1);
}

/*
 * The open shared by file_openat_cred and file_open_exec_image.  A nonzero
 * exec_image refuses anything but a regular file before it is opened.
 */
static int
file_openat_common(
	struct cwdinfo *context,
	const struct ucred *cred,
	const char *path,
	int flags,
	mode_t mode,
	struct file **result,
	int exec_image)
{
	struct file *file;
	unsigned stale_retries;
	int file_owned;
	int external_stale;
	int error;

	/* Rejects unsupported or inconsistent flags. */
	if (context == NULL || path == NULL || result == NULL)
		return EINVAL;
	if ((flags & ~(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_APPEND |
		       O_DIRECTORY | O_NONBLOCK | O_NOCTTY | O_NOFOLLOW |
		       O_SYNC | O_DSYNC | O_DIRECT)) != 0 ||
	    ((flags & O_EXCL) != 0 && (flags & O_CREAT) == 0))
		return EINVAL;

	/* Opening only to execute or search never truncates what it opens. */
	if ((flags & O_ACCMODE) == O_EXEC && (flags & O_TRUNC) != 0)
		return EINVAL;

	/*
	 * Refuses O_CREAT with O_DIRECTORY before any lookup.  Creation only
	 * makes a regular file, so the pair can never open what it would
	 * create; refusing it whether or not the name exists leaves nothing
	 * behind, and is the answer Linux 6.4 and later give.
	 */
	if ((flags & (O_CREAT | O_DIRECTORY)) == (O_CREAT | O_DIRECTORY))
		return EINVAL;

	/*
	 * Reserve the system-wide open-file object before pathname
	 * operations which may create or truncate an inode.  ENFILE must
	 * not leave a namespace or data side effect behind.  A full table
	 * first gives back the page cache's idle handles.
	 */
	file = file_alloc_giving_back(file_alloc_privileged_for(cred));
	if (file == NULL)
		return ENFILE;

	/*
	 * Runs the open, retrying from the head of path up to eight times when
	 * an external filesystem reports ESTALE during create, O_TRUNC, or
	 * f_ops->open, and reporting ENOENT on the ninth ESTALE.
	 */
	file_owned = 1;
	error = 0;
	for (stale_retries = 0U; ; stale_retries++) {
		external_stale = 0;
		error = file_openat_once(context,
					 cred,
					 path,
					 flags,
					 mode,
					 file,
					 &file_owned,
					 result,
					 exec_image,
					 &external_stale);
		if (error == ESTALE && external_stale != 0) {
			if (stale_retries < FILE_OPEN_EXTERNAL_ESTALE_RETRIES)
				continue;

			error = ENOENT;
		}

		break;
	}

	/* Releases the reserved file description if this call still owns it. */
	if (error != 0) {
		if (file_owned != 0)
			file_free(file);
		return error;
	}

	/* Succeeded. */
	return 0;
}

/* Runs one open attempt with an already-reserved file description. */
static int
file_openat_once(
	struct cwdinfo *context,
	const struct ucred *cred,
	const char *path,
	int flags,
	mode_t mode,
	struct file *file,
	int *file_owned,
	struct file **result,
	int exec_image,
	int *external_stale_out)
{
	struct path found;
	struct inode *inode;
	struct file *substitute;
	unsigned attempts;
	int requested;
	int created;
	int external_stale;
	int external_mount;
	int error;

	inode = NULL;
	created = 0;
	external_stale = 0;
	*external_stale_out = 0;

	/*
	 * Another opener can make the name between this open's lookup and its
	 * creation.  Without O_EXCL that is not a failure: the name is looked
	 * up again, so the existing file is opened with the same symbolic-link,
	 * directory and truncation rules as one found the first time.  The
	 * lookups are bounded, so a name made and removed again and again
	 * still ends with EEXIST.  Each lookup starts from the path the caller
	 * gave, so a symbolic link that was replaced meanwhile, or one that
	 * took the missing name, is followed as it stands then.
	 */
	attempts = 0;
	do {
		external_stale = 0;
		error = file_open_lookup_or_create(context,
						   cred,
						   path,
						   flags,
						   mode,
						   &found,
						   &created,
						   &external_stale);
		attempts++;
	} while (error == EEXIST &&
	    (flags & O_EXCL) == 0 &&
	    attempts < FILE_OPEN_CREATE_ATTEMPTS);
	if (error != 0) {
		if (error == ESTALE && external_stale != 0)
			*external_stale_out = 1;
		goto fail_file;
	}

	/* Checks the object type and the access the flags need. */
	inode = found.p_inode;
	external_mount = file_mount_is_external(found.p_mount);
	if ((flags & O_NOFOLLOW) != 0 && inode->i_type == INODE_SYMLINK) {
		path_release(&found);
		error = ELOOP;
		goto fail_file;
	}

	/*
	 * An exec image is a regular file; anything else is refused before
	 * the backend open can sleep or run a device hook.  The type of an
	 * inode never changes, so nothing can slip in between this check and
	 * the open.
	 */
	if (exec_image != 0 &&
	    inode->i_descriptor_alias == 0U &&
	    inode->i_type != INODE_REG) {
		path_release(&found);
		error = EACCES;
		goto fail_file;
	}

	/*
	 * The open that made the file may use it in the mode it asked for,
	 * whatever permission bits the creation gave it, as POSIX requires:
	 * a file created with mode 0444 is still written through this
	 * descriptor.  Only an object that was already there is checked
	 * against the access the flags need.
	 */
	if (cred != NULL && created == 0) {
		/*
		 * Opening to execute or search needs that permission and no
		 * more; a descriptor alias leaves the decision to the
		 * descriptor it names.
		 */
		requested = 0;
		if ((flags & O_ACCMODE) == O_EXEC) {
			if (inode->i_descriptor_alias == 0U)
				requested |= X_OK;
		} else {
			/* Reading needs read permission. */
			if (file_access_readable(flags))
				requested |= R_OK;

			/* Writing, and truncating even in a read-only open, need write permission. */
			if (file_access_writable(flags) || (flags & O_TRUNC) != 0)
				requested |= W_OK;
		}

		/* Refuses an open the permissions of the existing object do not allow. */
		error = vfs_access(inode, cred, requested);
		if (error != 0) {
			path_release(&found);
			goto fail_file;
		}
	}

	if ((flags & O_DIRECTORY) && inode->i_type != INODE_DIR) {
		path_release(&found);
		error = ENOTDIR;
		goto fail_file;
	}

	/*
	 * Only a regular file or a directory can be opened to execute or
	 * search; a descriptor alias is replaced by the file it names, which
	 * the descriptor's own mode has already limited.
	 */
	if ((flags & O_ACCMODE) == O_EXEC &&
	    inode->i_type != INODE_REG &&
	    inode->i_type != INODE_DIR &&
	    inode->i_descriptor_alias == 0U) {
		path_release(&found);
		error = EINVAL;
		goto fail_file;
	}

	/*
	 * A directory is only ever opened for reading, execution or search,
	 * and never by an open that would create a regular file in its place.
	 */
	if (inode->i_type == INODE_DIR &&
	    (file_access_writable(flags) || (flags & O_CREAT) != 0)) {
		path_release(&found);
		error = EISDIR;
		goto fail_file;
	}

	/*
	 * Only a file that moves its data without a cache takes O_DIRECT, and
	 * it refuses before a truncation changes anything.  A descriptor alias
	 * is checked against the description it names.
	 */
	if ((flags & O_DIRECT) != 0 && inode->i_descriptor_alias == 0U &&
	    (inode->i_fop == NULL || inode->i_fop->pdirect == NULL)) {
		path_release(&found);
		error = EINVAL;
		goto fail_file;
	}

	/*
	 * Write access is taken before anything changes: a file an exec
	 * image maps is refused, and nothing is truncated.
	 */
	if (file_access_writable(flags) && inode->i_type == INODE_REG) {
		error = inode_write_access_begin(inode);
		if (error != 0) {
			path_release(&found);
			goto fail_file;
		}
		file->f_write_access = inode;
	}

	/*
	 * Truncation and set-id removal are one inode content transaction.
	 * A metadata failure must fail open before the backend is changed.
	 * A file this open made is empty already, and truncating it would
	 * take away the set-id bits the creation asked for.  A filesystem
	 * with truncate_unlocked handles O_TRUNC inside its open callback
	 * so it does not fetch content before discarding it.
	 */
	if ((flags & O_TRUNC) != 0 &&
	    created == 0 &&
	    inode->i_type == INODE_REG &&
	    file_access_writable(flags) &&
	    (inode->i_op == NULL || inode->i_op->truncate_unlocked == NULL)) {
		error = inode_truncate_limited_cred(inode, 0, UINT64_MAX,
		    cred, NULL);
		if (error != 0) {
			inode_write_access_end(file->f_write_access);
			file->f_write_access = NULL;
			path_release(&found);
			if (error == ESTALE && external_mount != 0)
				*external_stale_out = 1;
			goto fail_file;
		}
	}

	/*
	 * O_APPEND controls each write operation; it does not change the
	 * initial open-file-description offset.
	 */
	file->f_path = found;
	file->f_inode = inode;
	file->f_vm_inode = inode;
	file->f_ops = inode->i_fop;
	atomic_store_release(&file->f_flags, (unsigned)flags);
	file->f_offset = 0;
	if (file->f_ops != NULL && file->f_ops->open != NULL) {
		error = file->f_ops->open(file);
		if (error != 0) {
			if (file->f_write_access != NULL)
				inode_write_access_end(file->f_write_access);
			file->f_write_access = NULL;
			path_release(&file->f_path);
			file->f_inode = NULL;
			file->f_vm_inode = NULL;
			file->f_ops = NULL;
			file->f_data = NULL;
			file->f_inner = NULL;
			file->f_keeper = NULL;
			file->f_offset = 0;
			atomic_store_release(&file->f_flags, 0U);
			/*
			 * An exclusive creation is not tried again: the name the
			 * next attempt would find taken may be the one this open
			 * made, so a file that left before it was opened is
			 * reported as gone.
			 */
			if (error == ESTALE && external_mount != 0) {
				if (created != 0 && (flags & O_EXCL) != 0)
					error = ENOENT;
				else
					*external_stale_out = 1;
			}
			goto fail_file;
		}
	}

	/* A node that stands for a descriptor gives back that descriptor. */
	if (file->f_inode != NULL && file->f_inode->i_descriptor_alias != 0U) {
		error = file_substitute_descriptor(file->f_inode, flags,
		    &substitute);
		path_release(&file->f_path);
		file_free(file);
		*file_owned = 0;
		if (error != 0)
			return error;
		*result = substitute;
		return 0;
	}

	/* Starts error cursors past failures already reported to another opener. */
	file_init_error_cursors(file);

	*file_owned = 0;
	*result = file;
	return 0;

fail_file:
	/* Reports the failure; caller retains ownership of file. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Opens an already resolved path without creation or truncation, taking
 * the description from the part of the pool the caller may use.
 *
 * A nonzero privileged lets it take the places kept for the superuser and
 * the kernel; zero leaves them alone.
 */
FILE_HIGH int
file_open_resolved_class(
	const struct path *resolved,
	int flags,
	struct file **result,
	int privileged)
{
	struct file *file;
	struct file *substitute;
	int error;

	/* Rejects flags that would change the object. */
	if (resolved == NULL ||
	    resolved->p_mount == NULL ||
	    resolved->p_inode == NULL ||
	    result == NULL)
		return EINVAL;
	if ((flags & (O_CREAT | O_EXCL | O_TRUNC)) != 0 ||
	    (flags & ~(O_ACCMODE | O_APPEND | O_DIRECTORY | O_NONBLOCK |
	    O_NOCTTY | O_NOFOLLOW | O_SYNC | O_DSYNC)) != 0 ||
	    (flags & O_ACCMODE) > O_RDWR)
		return EINVAL;
	if ((flags & O_DIRECTORY) != 0 && resolved->p_inode->i_type != INODE_DIR)
		return ENOTDIR;
	if ((flags & O_NOFOLLOW) != 0 &&
	    resolved->p_inode->i_type == INODE_SYMLINK)
		return ELOOP;
	if (resolved->p_inode->i_type == INODE_SOCKET)
		return ENXIO;
	if (resolved->p_inode->i_type == INODE_DIR &&
	    file_access_writable(flags))
		return EISDIR;

	/* Binds a new file to the path and runs the backend open. */
	if (privileged != 0)
		file = file_alloc_privileged();
	else
		file = file_alloc();
	if (file == NULL)
		return ENFILE;
	if (file_access_writable(flags) &&
	    resolved->p_inode->i_type == INODE_REG) {
		error = inode_write_access_begin(resolved->p_inode);
		if (error != 0) {
			file_free(file);
			return error;
		}
		file->f_write_access = resolved->p_inode;
	}
	path_set(&file->f_path, resolved->p_mount, resolved->p_inode);
	file->f_inode = resolved->p_inode;
	file->f_vm_inode = resolved->p_inode;
	file->f_ops = resolved->p_inode->i_fop;
	atomic_store_release(&file->f_flags, (unsigned)flags);
	file->f_offset = 0;
	if (file->f_ops != NULL && file->f_ops->open != NULL) {
		error = file->f_ops->open(file);
		if (error != 0) {
			if (file->f_write_access != NULL)
				inode_write_access_end(file->f_write_access);
			path_release(&file->f_path);
			file_free(file);
			return error;
		}
	}

	/* A node that stands for a descriptor gives back that descriptor. */
	if (file->f_inode != NULL && file->f_inode->i_descriptor_alias != 0U) {
		error = file_substitute_descriptor(file->f_inode, flags,
		    &substitute);
		path_release(&file->f_path);
		file_free(file);
		if (error != 0)
			return error;
		*result = substitute;
		return 0;
	}

	/* Starts error cursors past failures already reported to another opener. */
	file_init_error_cursors(file);

	*result = file;
	return 0;
}

/*
 * Opens an already resolved path for the kernel itself: the places kept
 * for the superuser and the kernel are open to it.
 */
FILE_HIGH int
file_open_resolved(
	const struct path *resolved,
	int flags,
	struct file **result)
{
	return file_open_resolved_class(resolved, flags, result, 1);
}

/*
 * Opens an already resolved path on behalf of the calling thread: the
 * places kept for the superuser are open to it only when its credential
 * is the superuser's, or when no process is calling.
 */
FILE_HIGH int
file_open_resolved_caller(
	const struct path *resolved,
	int flags,
	struct file **result)
{
	return file_open_resolved_class(resolved, flags, result,
	    file_alloc_privileged_for(NULL));
}

/*
 * Replaces a freshly opened descriptor-alias node with the file it names.
 *
 * /dev/fd/N stands for descriptor N of whoever opened it.  The open has to
 * hand back the open file description the caller already holds rather than
 * make a second one, because that is the only thing that shares an offset,
 * shares the status flags, and shares the locks the description owns.  The
 * number is the node's minor; only the open path can do this, because only
 * it holds the descriptor table.
 */
static int
file_substitute_descriptor(
	struct inode *inode,
	int flags,
	struct file **result)
{
	struct process *process;
	struct file *target;
	unsigned requested;
	unsigned held;
	int descriptor;
	int error;

	*result = NULL;
	process = curthread != NULL ? curthread->proc : NULL;

	/* Refuses a caller with no descriptor table to name. */
	if (process == NULL || process->fd == NULL)
		return EBADF;
	descriptor = (int)(inode->i_rdev & 0xffffU);
	error = filedesc_get_file(process->fd, descriptor, &target);

	/* Reports a descriptor the caller does not hold. */
	if (error != 0)
		return error;

	/*
	 * The requested access may not exceed what the descriptor already
	 * has.  Without this, a descriptor a privileged parent opened for
	 * reading could be reopened here for writing.
	 */
	requested = (unsigned)flags & O_ACCMODE;
	held = file_status_flags_get(target) & O_ACCMODE;
	if (file_access_readable((int)requested) &&
	    !file_access_readable((int)held)) {
		(void)file_close(target);
		return EACCES;
	}
	if (file_access_writable((int)requested) &&
	    !file_access_writable((int)held)) {
		(void)file_close(target);
		return EACCES;
	}

	/* A descriptor held only to execute or search is reopened only so. */
	if ((requested == O_EXEC) != (held == O_EXEC)) {
		(void)file_close(target);
		return EACCES;
	}

	/* The description already is, or is not, without a cache; open cannot change that. */
	if ((flags & O_DIRECT) != 0 &&
	    (file_status_flags_get(target) & O_DIRECT) == 0) {
		(void)file_close(target);
		return EINVAL;
	}

	/* Succeeded: the reference the lookup acquired becomes the result. */
	*result = target;
	return 0;
}

/* Reports whether a mount belongs to a FILESYSTEM_EXTERNAL type. */
static int
file_mount_is_external(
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

/*
 * Finds the object an open names, or creates the regular file it asks for.
 *
 * One lookup answers both questions: it ends at the object, or in the
 * directory that lacks only the last name.  Symbolic links are followed on
 * the way, so the directory, the mount and the name the checks and the
 * creation use are those a link leads to.  With O_EXCL or O_NOFOLLOW a
 * link as the last component is itself the object found.
 *
 * A missing name is created under the namespace transaction, so the check
 * for a name that differs only in case and the creation see the same
 * directory.  The lookup runs outside it, so another creation can make the
 * name in between.  EEXIST means that the name exists, either because
 * O_CREAT and O_EXCL found it or because another creation made it after the
 * lookup; the caller decides whether to look again.
 * created is set only when this call made the file, so the caller can
 * tell the new file from one that was already there.
 */
static int
file_open_lookup_or_create(
	struct cwdinfo *context,
	const struct ucred *cred,
	const char *path,
	int flags,
	mode_t mode,
	struct path *found,
	int *created,
	int *external_stale)
{
	struct path parent;
	struct componentname last;
	char storage[NAME_MAX + 1U];
	unsigned namei_flags;
	int parent_external;
	int error;

	/* Nothing is made until the creation below succeeds. */
	*created = 0;
	*external_stale = 0;

	/*
	 * O_NOFOLLOW refuses a final symbolic link instead of following it, and
	 * O_EXCL, which comes only with O_CREAT, takes one for a name that
	 * exists wherever it leads.
	 */
	if ((flags & (O_NOFOLLOW | O_EXCL)) != 0)
		namei_flags = NAMEI_NOFOLLOW_FINAL;
	else
		namei_flags = 0;

	/* An open that can change nothing only looks the path up. */
	if (!file_access_writable(flags) &&
	    (flags & (O_CREAT | O_TRUNC | O_APPEND)) == 0) {
		error = namei_path_flags_at(context, path, namei_flags, found);
		if (error != 0)
			return error;

		/* Succeeded: the lookup's reference is the caller's. */
		return 0;
	}

	/* Finds the object, or the directory and the name of a missing one. */
	error = namei_path_create_at(context,
				     path,
				     namei_flags,
				     found,
				     &parent,
				     &last,
				     storage);
	if (error != 0)
		return error;

	/* An existing object is the answer unless O_EXCL forbids it. */
	if (found->p_inode != NULL) {
		if ((flags & O_EXCL) != 0) {
			path_release(found);
			return EEXIST;
		}

		/* Succeeded: the lookup's reference is the caller's. */
		return 0;
	}

	/* The checks and the creation are one namespace transaction. */
	mount_vfs_transaction_enter(parent.p_mount);

	/* Creates the file unless the name is taken or the flags forbid it. */
	error = file_open_create_locked(&parent, &last, cred, flags, mode,
	    found);

	/* Ends the transaction whatever the creation reported. */
	mount_vfs_transaction_leave(parent.p_mount);

	/* Notes external ESTALE before dropping the parent directory path. */
	parent_external = file_mount_is_external(parent.p_mount);
	if (error == ESTALE && parent_external != 0)
		*external_stale = 1;

	/* Drops the directory; a created file holds its own reference. */
	path_release(&parent);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded: the open made the file it names. */
	*created = 1;
	return 0;
}

/*
 * Creates the regular file an open asks for in its directory.
 *
 * The caller holds the namespace transaction.  EEXIST from the creation is
 * a name another creation made after the caller's lookup, and is reported
 * unchanged.
 */
static int
file_open_create_locked(
	const struct path *parent,
	const struct componentname *last,
	const struct ucred *cred,
	int flags,
	mode_t mode,
	struct path *found)
{
	struct inode *collision;
	struct inode *inode;
	struct inode_creation_request request;
	int error;

	/* Builds the owner and mode a caller's creation gives the file. */
	if (cred != NULL) {
		error = inode_creation_request_user(parent->p_inode, cred,
		    INODE_REG, mode, 0, NULL, &request);
		if (error != 0)
			return error;
	}

	/* A name that differs only in case is taken where the filesystem folds case. */
	error = inode_lookup_casefold(parent->p_inode, last, &collision);
	if (error == 0) {
		inode_release(collision);
		return EEXIST;
	}

	/* Any other failure of that lookup fails the open. */
	if (error != ENOENT && error != EOPNOTSUPP)
		return error;

	/* Without O_CREAT the name stays missing. */
	if ((flags & O_CREAT) == 0)
		return ENOENT;

	/* The regular file a creation makes cannot take O_DIRECT; nothing is created. */
	if ((flags & O_DIRECT) != 0)
		return EINVAL;

	/* Builds the owner and mode a kernel creation gives the file. */
	if (cred == NULL) {
		error = inode_creation_request_system(INODE_REG, mode, 0, 0,
		    0, &request);
		if (error != 0)
			return error;
	}

	/* Creates the file and hands its path to the caller. */
	error = inode_create(parent->p_inode, last, &request, &inode);
	if (error != 0)
		return error;
	path_set(found, parent->p_mount, inode);
	inode_release(inode);

	/* Succeeded. */
	return 0;
}

/*
 * Creates a file without an inode, served entirely by its operations.
 */
int
file_create_pseudo(
	const struct file_ops *ops,
	int flags,
	void *data,
	struct file **result)
{
	struct file *file;

	/* Requires an operation table and a result. */
	if (ops == NULL || result == NULL)
		return EINVAL;

	/*
	 * Takes one file from the pool, as the calling thread may.  A full
	 * pool first gives back the page cache's idle handles.
	 */
	file = file_alloc_giving_back(file_alloc_privileged_for(NULL));
	if (file == NULL)
		return ENFILE;

	/* Describes the file entirely by its operations and private data. */
	file->f_ops = ops;
	atomic_store_release(&file->f_flags, (unsigned)flags);
	file->f_data = data;
	*result = file;

	/* Reports the new file. */
	return 0;
}

/*
 * Passes an ioctl request to the file's backend.
 */
int
file_ioctl(
	struct file *file,
	unsigned long request,
	uintptr_t argument)
{
	int error;

	if (file == NULL)
		return EBADF;

	/* Handles the regular-file lease before filesystem-specific ioctls. */
	if (request == KERN_FILE_FORMAT_RESERVE) {
		if (file->f_inner != NULL)
			return EINVAL;
		return file_format_ioctl(file, argument);
	}

	/* Counts the unread bytes of a regular file, which has no queue to ask. */
	if (request == FIONREAD && file->f_inode != NULL &&
	    file->f_inode->i_type == INODE_REG) {
		error = file_nread_ioctl(file, argument);
		if (error != 0)
			return error;

		/* Succeeded: the count was copied out. */
		return 0;
	}
	if (file->f_ops == NULL || file->f_ops->ioctl == NULL)
		return ENOTTY;

	/*
	 * ioctl backends synchronize their own state.  A blocking ioctl
	 * must not exclude read/write on a full-duplex descriptor.
	 */

	/* Reports the failure. */
	error = file->f_ops->ioctl(file, request, argument);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reports whether open file status flags allow reading through the file.
 *
 * Only an access mode of reading or of reading and writing does.  The
 * mode that opens to execute or search takes neither, so a test written as
 * "not write-only" would wrongly let it read.
 */
int
file_access_readable(
	int flags)
{
	int mode;

	/* Takes the access mode out of the flags. */
	mode = flags & O_ACCMODE;

	/* Reading is allowed by the read-only and the read-write modes. */
	if (mode == O_RDONLY)
		return 1;
	if (mode == O_RDWR)
		return 1;

	/* Every other mode, including execute and search, does not read. */
	return 0;
}

/*
 * Reports whether open file status flags allow writing through the file.
 *
 * Only an access mode of writing or of reading and writing does.
 */
int
file_access_writable(
	int flags)
{
	int mode;

	/* Takes the access mode out of the flags. */
	mode = flags & O_ACCMODE;

	/* Writing is allowed by the write-only and the read-write modes. */
	if (mode == O_WRONLY)
		return 1;
	if (mode == O_RDWR)
		return 1;

	/* Every other mode, including execute and search, does not write. */
	return 0;
}

/*
 * Replaces the masked status flag bits of a file atomically.
 */
void
file_status_flags_update(
	struct file *file,
	int mask,
	int value)
{
	unsigned old;
	unsigned updated;

	/* Replaces the masked bits, retrying against a concurrent update. */
	if (file == NULL)
		return;
	old = atomic_load_acquire(&file->f_flags);
	do {
		updated = (old & ~(unsigned)mask) |
		    ((unsigned)value & (unsigned)mask);
	} while (!atomic_compare_exchange(&file->f_flags, &old, updated));

	/* Mirrors the status-flag update onto the inner backing file. */
	if (file->f_inner != NULL)
		file_status_flags_update(file->f_inner, mask, value);
}

/*
 * Takes a lease on the complete content of a regular file so that a
 * sequence of reads sees one consistent image.
 *
 * The lease holds the inode I/O locks and a published content gate for
 * the whole file, which keeps writers and mapping faults out until
 * file_content_lease_end().
 */
int
file_content_lease_begin(
	struct file *file,
	struct file_content_lease *lease)
{
	struct inode *content_inode;
	uint64_t content_size;
	size_t content_length;
	int error;
	int flags;
	int visible_gate;

	visible_gate = 0;

	/* Only a readable regular file with content support can be leased. */
	if (file == NULL || lease == NULL)
		return EINVAL;
	kern_memset(lease, 0, sizeof(*lease));
	content_inode = file_vm_inode(file);
	if (file->f_inode == NULL ||
	    file->f_inode->i_type != INODE_REG ||
	    content_inode == NULL ||
	    content_inode->i_type != INODE_REG ||
	    file->f_ops == NULL ||
	    file->f_ops->pread == NULL ||
	    !file_vm_content_available())
		return EOPNOTSUPP;
	flags = file_status_flags_get(file);
	if ((flags & O_ACCMODE) == O_WRONLY)
		return EBADF;
	if (file->f_inode->i_size < 0 || content_inode->i_size < 0)
		return EIO;
	content_size = (uint64_t)content_inode->i_size;
	if (content_size > SIZE_MAX)
		return EFBIG;

	/*
	 * Even an empty image needs a published gate: otherwise a concurrent
	 * grow could turn the sequence of short reads into a different
	 * image.
	 */
	if (content_size == 0)
		content_length = 1U;
	else
		content_length = (size_t)content_size;
	file_ref(file);

	/* Takes both I/O locks and publishes the content gate. */
	for (;;) {
		if (content_inode != file->f_inode) {
			error = vm_object_inode_io_wait(content_inode);
			if (error != 0)
				goto fail_file;
		}

		error = file_regular_io_lock(file->f_inode, 0);
		if (error != 0)
			goto fail_file;
		if (content_inode != file->f_inode &&
		    !mutex_trylock(&content_inode->i_io_lock)) {
			/*
			 * Stacked I/O normally takes outer then lower.  Never
			 * sleep on the lower mutex while retaining outer:
			 * drain the current lower owner without outer, then
			 * restart both gate checks.
			 */
			mutex_unlock(&file->f_inode->i_io_lock);
			error = file_regular_io_lock(content_inode, 0);
			if (error != 0)
				goto fail_file;
			mutex_unlock(&content_inode->i_io_lock);
			continue;
		}

		error = vm_object_content_begin(file, 0, content_length, NULL,
		    &lease->content);
		if (error != EBUSY && error != EAGAIN)
			break;
		if (content_inode != file->f_inode)
			mutex_unlock(&content_inode->i_io_lock);
		mutex_unlock(&file->f_inode->i_io_lock);
		error = vm_object_inode_io_wait(content_inode);
		if (error != 0)
			goto fail_file;
	}

	if (error != 0) {
		if (content_inode != file->f_inode)
			mutex_unlock(&content_inode->i_io_lock);
		mutex_unlock(&file->f_inode->i_io_lock);
		goto fail_file;
	}

	if (content_inode != file->f_inode) {
		error = vm_object_content_read_begin(file->f_inode);
		if (error != 0) {
			vm_object_content_abort(&lease->content);
			mutex_unlock(&content_inode->i_io_lock);
			mutex_unlock(&file->f_inode->i_io_lock);
			goto fail_file;
		}

		visible_gate = 1;
	}

	/*
	 * Prepare can perform old-dirty writeback.  CONTENT remains
	 * published while i_io is dropped, preventing a normal reader/writer
	 * from entering the backend and preventing new object faults from
	 * publishing PTEs.
	 */
	if (content_inode != file->f_inode)
		mutex_unlock(&content_inode->i_io_lock);

	mutex_unlock(&file->f_inode->i_io_lock);

	error = vm_object_content_prepare(&lease->content);
	mutex_lock(&file->f_inode->i_io_lock);

	if (content_inode != file->f_inode)
		mutex_lock(&content_inode->i_io_lock);
	if (error != 0) {
		vm_object_content_abort(&lease->content);
		if (visible_gate)
			vm_object_content_read_end(file->f_inode);
		if (content_inode != file->f_inode)
			mutex_unlock(&content_inode->i_io_lock);
		mutex_unlock(&file->f_inode->i_io_lock);
		goto fail_file;
	}

	lease->file = file;
	lease->io_inode = file->f_inode;
	lease->content_inode = content_inode;
	lease->size = content_inode->i_size;
	lease->held_content_inode_io = content_inode != file->f_inode;
	lease->held_visible_gate = visible_gate;
	lease->active = 1;
	return 0;

fail_file:
	(void)file_close(file);
	kern_memset(lease, 0, sizeof(*lease));

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Selects a shared lease for an exec input whose content cannot change while
 * it is held.  A file on read-only media cannot change at all; a file on a
 * writable mount is kept from changing by marking it as exec text, which
 * refuses every open for writing and every truncation with ETXTBSY until the
 * lease ends.  A file some holder may already write, and any other input,
 * takes the exclusive lease, whose loader copies the image.
 */
/*
 * Takes the exclusive lease of an exec image.
 *
 * Exec reads the image through the lease after it checked the execute
 * permission, so a descriptor opened only to execute may be read this way:
 * the lease marks its reads as an exec image read.  The mark is not set for
 * a user read, which a descriptor opened only to execute still refuses.
 */
static int
file_exec_snapshot_exclusive(struct file *file, struct file_content_lease *lease)
{
	int error;

	error = file_content_lease_begin(file, lease);
	if (error == 0)
		lease->exec_image = 1;
	return error;
}

int
file_exec_snapshot_begin(struct file *file, struct file_content_lease *lease)
{
	struct inode *inode;
	struct mount *mountp;
	int immutable;
	int error;

	/* All unsupported identities retain the existing exclusive snapshot protocol. */
	inode = file != NULL ? file_vm_inode(file) : NULL;
	mountp = inode != NULL ? inode->i_mount : NULL;
	if (lease == NULL || inode == NULL || inode != file->f_inode ||
	    inode->i_type != INODE_REG || file->f_ops == NULL ||
	    file->f_ops->pread == NULL ||
	    (file_status_flags_get(file) & O_ACCMODE) == O_WRONLY ||
	    file->f_backing_claim != NULL || file->f_format_claim != NULL ||
	    (inode->i_flags & (INODE_LOOPFILE | INODE_SWAPFILE)) != 0 ||
	    mountp == NULL || mountp->m_disk == NULL ||
	    disk_cache_acquire == NULL || disk_cache_release == NULL ||
	    !file_vm_content_available())
		return file_exec_snapshot_exclusive(file, lease);

	/* Read-only media keep the content; any other file may be written. */
	immutable = 0;
	if ((mountp->m_flags & MOUNT_READ_ONLY) != 0 &&
	    (mountp->m_disk->d_flags & DISK_READ_ONLY) != 0)
		immutable = 1;

	/* A writable file maps only while no holder may write it. */
	if (!immutable) {
		if (vm_object_cache_pin == NULL || vm_object_cache_unpin == NULL ||
		    vm_object_read_coherent == NULL)
			return file_exec_snapshot_exclusive(file, lease);
		error = inode_exec_text_begin(inode);
		if (error != 0)
			return file_exec_snapshot_exclusive(file, lease);
	}

	/* The lease remembers the exec text mark it gives back at its end. */
	kern_memset(lease, 0, sizeof(*lease));
	if (!immutable)
		lease->held_exec_text = 1;

	/* A size the loader cannot address gives the mark back at once. */
	if (inode->i_size < 0 || (uint64_t)inode->i_size > SIZE_MAX) {
		error = inode->i_size < 0 ? EIO : EFBIG;
		if (lease->held_exec_text)
			inode_exec_text_end(inode);
		kern_memset(lease, 0, sizeof(*lease));
		return error;
	}

	file_ref(file);
	error = disk_cache_acquire(mountp->m_disk, &lease->read_disk);
	if (error != 0)
		goto fail;
	/*
	 * A descriptor opened only to execute is not made the file the cache
	 * object reads through: a later page-in through it would be refused
	 * as a user read.  An object that exists already is pinned below; with
	 * none, the exclusive lease path reads the image.
	 */
	if (vm_object_cache_prepare != NULL &&
	    file_access_readable(file_status_flags_get(file)))
		vm_object_cache_prepare(file);

	/*
	 * Shared readers coexist; wait only when a replacement already owns
	 * the inode.  Exec text needs no content gate: no holder may write
	 * the file while it is marked, so no content transaction can begin.
	 */
	for (;;) {
		mutex_lock(&inode->i_io_lock);
		if (lease->held_exec_text) {
			error = 0;
			break;
		}
		error = vm_object_content_read_begin(inode);
		if (error != EBUSY && error != EAGAIN)
			break;
		mutex_unlock(&inode->i_io_lock);
		error = vm_object_inode_io_wait(inode);
		if (error != 0)
			goto fail;
	}

	if (error == 0 && (inode->i_size < 0 || (uint64_t)inode->i_size > SIZE_MAX)) {
		error = inode->i_size < 0 ? EIO : EFBIG;
		if (!lease->held_exec_text)
			vm_object_content_read_end(inode);
	}

	if (error == 0) {
		lease->file = file;
		lease->io_inode = lease->content_inode = inode;
		lease->size = inode->i_size;
		lease->active = lease->shared_read = 1;
		lease->exec_image = 1;
	}

	mutex_unlock(&inode->i_io_lock);

	if (error != 0)
		goto fail;

	/* Optional cache refusal keeps the same content gate and serialized backend. */
	if (vm_object_cache_pin != NULL && vm_object_cache_unpin != NULL &&
	    vm_object_read_coherent != NULL)
		(void)vm_object_cache_pin(inode, &lease->read_object);
	return 0;

fail:
	if (lease->read_disk != NULL)
		disk_cache_release(lease->read_disk);
	if (lease->held_exec_text)
		inode_exec_text_end(inode);
	kern_memset(lease, 0, sizeof(*lease));
	(void)file_close(file);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Opens a snapshot of full canonical pages before an executable mapping
 * becomes visible.  No page is read here: the snapshot's own lease keeps
 * the content from changing, and each page is kept as it is first mapped.
 */
int
file_exec_snapshot_create(
	struct file_content_lease *input,
	off_t offset,
	size_t length,
	struct file_exec_snapshot **result)
{
	struct file_exec_snapshot *snapshot;
	size_t count, bytes;
	int error;

	if (result == NULL)
		return EINVAL;
	*result = NULL;
	if (input == NULL || !input->active || offset < 0 || length == 0 ||
	    ((uint64_t)offset & (KERN_PAGE_SIZE - 1U)) != 0 ||
	    (length & (KERN_PAGE_SIZE - 1U)) != 0 || offset > input->size ||
	    (uint64_t)length > (uint64_t)(input->size - offset))
		return EINVAL;
	if (!input->shared_read || input->read_object == NULL)
		return EOPNOTSUPP;
	count = length / KERN_PAGE_SIZE;
	if (count > (SIZE_MAX - sizeof(*snapshot)) / sizeof(snapshot->pages[0]))
		return EOVERFLOW;
	bytes = sizeof(*snapshot) + count * sizeof(snapshot->pages[0]);
	error = cache_memory_reserve(CACHE_MEMORY_FILE_META, bytes, 1);
	if (error != 0)
		return error;
	snapshot = kern_calloc(1, bytes);
	if (snapshot == NULL) {
		cache_memory_cancel(CACHE_MEMORY_FILE_META, bytes);
		return ENOMEM;
	}

	cache_memory_commit(CACHE_MEMORY_FILE_META, bytes);
	refcount_init(&snapshot->refs, 1);
	spin_init(&snapshot->lock, LOCK_RANK_VM_OBJECT, "exec snapshot");
	snapshot->memory_bytes = bytes;
	snapshot->offset = offset;
	snapshot->length = length;
	error = file_exec_snapshot_begin(input->file, &snapshot->input);
	if (error != 0)
		goto fail;
	if (!snapshot->input.shared_read ||
	    snapshot->input.read_object != input->read_object ||
	    snapshot->input.size != input->size) {
		error = EIO;
		goto fail;
	}

	/* Every slot starts empty; the calloc left them NULL. */
	snapshot->page_count = count;
	*result = snapshot;
	return 0;

fail:
	file_exec_snapshot_put(snapshot);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Keeps the page a snapshot mapping is about to map at one slot.  The first
 * mapping of the slot pins the page; a later one must bring the same page.
 * The caller holds the page through a fault of the snapshot's read object.
 * Reports EAGAIN when another page was kept first, so that the caller looks
 * the offset up again and finds the kept one.
 */
int
file_exec_snapshot_keep(
	struct file_exec_snapshot *snapshot,
	size_t index,
	struct vm_object_page *page)
{
	struct vm_object_page *kept;
	unsigned long irq;
	int error;

	/* Rejects a missing page or a slot outside the snapshot. */
	if (snapshot == NULL || page == NULL || index >= snapshot->page_count)
		return EINVAL;

	/* Takes nothing when the slot already keeps this page. */
	irq = spin_lock_irqsave(&snapshot->lock);

	kept = snapshot->pages[index];

	spin_unlock_irqrestore(&snapshot->lock, irq);

	if (kept == page)
		return 0;
	if (kept != NULL)
		return EAGAIN;

	/* Pins the page before publishing it, outside the snapshot lock. */
	error = vm_object_page_pin(page);
	if (error != 0)
		return error;

	/* Publishes the pin unless another mapping kept a page first. */
	irq = spin_lock_irqsave(&snapshot->lock);

	kept = snapshot->pages[index];
	if (kept == NULL)
		snapshot->pages[index] = page;

	spin_unlock_irqrestore(&snapshot->lock, irq);

	/* Gives the extra pin back when the slot was taken meanwhile. */
	if (kept != NULL) {
		vm_object_page_unpin(page);
		if (kept != page)
			return EAGAIN;
	}

	/* Succeeded. */
	return 0;
}

/* Shares immutable ownership across VM regions, splits and fork. */
void
file_exec_snapshot_ref(struct file_exec_snapshot *snapshot)
{
	if (snapshot != NULL)
		refcount_get(&snapshot->refs);
}

/* No object mapping put may wait on the loader's still-active cache pin. */
void
file_exec_snapshot_put(struct file_exec_snapshot *snapshot)
{
	size_t index;

	if (snapshot == NULL || !refcount_put(&snapshot->refs))
		return;
	for (index = 0; index < snapshot->page_count; index++) {
		if (snapshot->pages[index] != NULL)
			vm_object_page_unpin(snapshot->pages[index]);
	}
	file_content_lease_end(&snapshot->input);
	cache_memory_release(CACHE_MEMORY_FILE_META, snapshot->memory_bytes);
	kern_free(snapshot);
}

/* Reads from a leased file within the size the lease captured. */
ssize_t
file_content_lease_pread(
	struct file_content_lease *lease,
	void *buffer,
	size_t length,
	off_t offset)
{
	ssize_t count;
	int error;

	/* Rejects a lease that was never taken, or a malformed request. */
	if (lease == NULL ||
	    !lease->active ||
	    lease->file == NULL ||
	    offset < 0 ||
	    (buffer == NULL && length != 0))
		return -EINVAL;

	/* A read at or past the leased end of file returns nothing. */
	if (offset >= lease->size || length == 0)
		return 0;
	if ((uint64_t)length > (uint64_t)(lease->size - offset))
		length = (size_t)(lease->size - offset);

	/* A shared lease reads through the cache; an exclusive one reads the file. */
	if (lease->shared_read && lease->read_object != NULL) {
		error = vm_object_read_coherent(lease->content_inode, offset, buffer, length, &count);
		if (error != 0)
			return error == ENOENT ? -EIO : -error;
	} else {
		/* Exec checked the execute permission, so the image read may skip the read mode. */
		count = file_pread_internal(lease->file, buffer, length, offset,
		    FILE_IO_VM_OBJECT | (lease->exec_image ? FILE_IO_EXEC_IMAGE : 0) |
		    (lease->shared_read ? 0 : FILE_IO_INODE_IO_OWNED));
	}

	/* Refuses a backend that reported more than it was asked for. */
	if (count > (ssize_t)length)
		return -EIO;

	/* Notes that this lease has produced data. */
	if (count > 0)
		lease->transferred = 1;

	/* Reports the transferred count. */
	return count;
}

/*
 * Releases a content lease and its file reference.
 */
void
file_content_lease_end(
	struct file_content_lease *lease)
{
	struct file *file;

	/* Ignores a lease that was never taken. */
	if (lease == NULL || !lease->active || lease->file == NULL)
		return;
	file = lease->file;

	/* A shared lease only has to release what it pinned in the cache. */
	if (lease->shared_read) {
		if (!lease->held_exec_text)
			vm_object_content_read_end(lease->content_inode);
		if (lease->read_object != NULL)
			vm_object_cache_unpin(lease->read_object);
		if (lease->read_disk != NULL)
			disk_cache_release(lease->read_disk);
		if (lease->held_exec_text)
			inode_exec_text_end(lease->content_inode);
		if (lease->transferred)
			inode_touch(file->f_inode, INODE_ATTR_ATIME);
		kern_memset(lease, 0, sizeof(*lease));
		(void)file_close(file);
		return;
	}

	/* An exclusive lease also gives the content gate and I/O locks back. */
	vm_object_content_abort(&lease->content);
	if (lease->held_visible_gate)
		vm_object_content_read_end(lease->io_inode);
	if (lease->transferred)
		inode_touch(file->f_inode, INODE_ATTR_ATIME);
	if (lease->held_content_inode_io)
		mutex_unlock(&lease->content_inode->i_io_lock);

	mutex_unlock(&lease->io_inode->i_io_lock);

	kern_memset(lease, 0, sizeof(*lease));
	(void)file_close(file);
}

/*
 * Starts a read or write transaction on a file with a credential.
 *
 * The transaction takes the shared position for stream reads and
 * writes, the inode I/O lock of a regular file, the content inode's
 * lock for a stacked write, and the backing mutation guard for a write.
 * With position_held the caller holds the file's position lock and keeps
 * it past the transaction.
 */
static int
file_io_start(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	struct file_io *io,
	int position_held)
{
	int flags;
	unsigned long context_irq;
	int writing;
	int positional;
	struct backing_claim *claim;
	int error;

	/* Rejects an inconsistent request or an unsupported operation. */
	if (file == NULL ||
	    io == NULL ||
	    kind < FILE_IO_READ ||
	    kind > FILE_IO_PWRITE ||
	    (internal_flags & ~(FILE_IO_LOOP_BACKING | FILE_IO_VM_OBJECT |
	    FILE_IO_INODE_IO_OWNED | FILE_IO_CONTENT_CHANGE | FILE_IO_DRAIN |
	    FILE_IO_ORDERED | FILE_IO_EXEC_IMAGE)) != 0 ||
	    ((internal_flags & FILE_IO_INODE_IO_OWNED) != 0 &&
	    (internal_flags & FILE_IO_VM_OBJECT) == 0))
		return EINVAL;
	positional = file_io_is_positional(kind);
	writing = file_io_is_write(kind);
	if (!writing && (internal_flags & (FILE_IO_CONTENT_CHANGE | FILE_IO_DRAIN |
	    FILE_IO_ORDERED)) != 0)
		return EINVAL;
	if (positional && offset < 0)
		return EINVAL;
	flags = file_status_flags_get(file);
	error = file_io_access_check(flags, writing, internal_flags);
	if (error != 0)
		return error;

	if (file->f_inode != NULL && file->f_inode->i_type == INODE_DIR)
		return EISDIR;
	if (writing && file->f_inode != NULL &&
	    (file->f_inode->i_flags & INODE_SWAPFILE) != 0)
		return EBUSY;
	if (writing && file->f_inode != NULL &&
	    (file->f_inode->i_flags & INODE_LOOPFILE) != 0 &&
	    (internal_flags & FILE_IO_LOOP_BACKING) == 0)
		return EBUSY;
	if (file->f_ops == NULL ||
	    (kind == FILE_IO_READ && file->f_ops->read == NULL) ||
	    (kind == FILE_IO_WRITE && file->f_ops->write == NULL) ||
	    (kind == FILE_IO_PREAD && file->f_ops->pread == NULL) ||
	    (kind == FILE_IO_PWRITE && file->f_ops->pwrite == NULL))
		return EOPNOTSUPP;

	/* Records the transaction and finds the content inode. */
	kern_memset(io, 0, sizeof(*io));
	io->file = file;
	if (file->f_inode != NULL && file->f_inode->i_type == INODE_REG)
		io->content_inode = file_vm_inode(file);
	else
		io->content_inode = NULL;
	if (file->f_inode != NULL && file->f_inode->i_type == INODE_REG &&
	    (io->content_inode == NULL ||
	     io->content_inode->i_type != INODE_REG)) {
		file_io_resources_release(io);
		kern_memset(io, 0, sizeof(*io));
		return EIO;
	}

	/* Carries synchronous provenance independently of the current thread. */
	io->context.flags = IO_CONTEXT_THROUGH;
	io->context.origin_inode = io->content_inode;
	if (writing && (internal_flags & (FILE_IO_VM_OBJECT | FILE_IO_DRAIN)) != 0)
		io->context.flags |= IO_CONTEXT_DRAIN;
	if ((internal_flags & FILE_IO_ORDERED) != 0)
		io->context.flags |= IO_CONTEXT_ORDERED | IO_CONTEXT_DRAIN;

	/*
	 * A formatter's write carries its lease down to the buffer cache, which
	 * then writes it to the device at once: a delayed write-back would carry
	 * no lease, and the leased range refuses it.
	 */
	if (writing && file->f_format_claim != NULL)
		io->context.claim = file->f_format_claim;

	/* Records the content generation the transfer starts from. */
	if (io->content_inode != NULL) {
		context_irq = spin_lock_irqsave(&io->content_inode->i_vm_lock);
		io->context.content_generation = io->content_inode->i_vm_content_generation;
		spin_unlock_irqrestore(&io->content_inode->i_vm_lock, context_irq);
	}

	io->credential = credential;
	io->kind = kind;
	io->offset = offset;
	io->internal_flags = internal_flags;
	io->synchronous = writing && internal_flags == 0 &&
	    (flags & (O_SYNC | O_DSYNC)) != 0 && file->f_inode != NULL &&
	    (file->f_inode->i_type == INODE_REG || file->f_inode->i_type == INODE_BLOCK);
	io->append_requested = 0;
	if (!positional && writing && (flags & O_APPEND) != 0)
		io->append_requested = 1;

	/* Captures a stream witness before acquiring any inode/content lease. */
	if (internal_flags == 0 && io->content_inode != NULL &&
	    file->f_backing_claim == NULL && file->f_format_claim == NULL &&
	    readahead_demand_begin != NULL && readahead_demand_end != NULL) {
		if (position_held || mutex_trylock(&file->f_lock)) {
			if (writing)
				file_readahead_reset_owned(file);
			io->readahead_generation = file->f_readahead.generation;
			io->readahead_observer = 1;
			if (!position_held)
				mutex_unlock(&file->f_lock);
		}

		if (readahead_demand_begin() == 0)
			io->readahead_demand = 1;
	}

	/* Prepares optional cache ownership before position and inode locks. */
	if (!writing && internal_flags == 0 && io->content_inode != NULL &&
	    vm_object_cache_prepare != NULL)
		vm_object_cache_prepare(file);

	/* Reserves delayed ownership before all position and content leases. */
	file_io_writeback_prepare(io, flags);

	/*
	 * Only regular files and block devices use the generic shared
	 * position.  Stream and device backends synchronize their queues
	 * independently.
	 */
	if (!positional && file->f_inode != NULL &&
	    (file->f_inode->i_type == INODE_REG ||
	     file->f_inode->i_type == INODE_BLOCK)) {
		if (!position_held)
			mutex_lock(&file->f_lock);
		io->held_position = 1;
		io->position_borrowed = (unsigned)position_held;
	}

	/* Pins cached reads before any speculative backend can serialize them. */
	file_io_cache_read_prepare(io);

	/* A regular file takes its I/O lock and, for a stacked write, the content inode's. */
	if (file->f_inode != NULL && file->f_inode->i_type == INODE_REG &&
	    (internal_flags & FILE_IO_INODE_IO_OWNED) == 0 &&
	    io->read_object == NULL) {
		error = file_regular_io_lock(file->f_inode, internal_flags);
		if (error != 0) {
			if (io->held_position && !io->position_borrowed)
				mutex_unlock(&file->f_lock);
			file_io_resources_release(io);
			kern_memset(io, 0, sizeof(*io));
			return error;
		}

		io->held_inode_io = 1;
		if ((internal_flags & FILE_IO_VM_OBJECT) == 0 &&
		    io->content_inode != file->f_inode &&
		    vm_object_content_read_begin != NULL &&
		    vm_object_content_read_end != NULL) {
			error = vm_object_content_read_begin(file->f_inode);
			if (error != 0) {
				mutex_unlock(&file->f_inode->i_io_lock);
				if (io->held_position && !io->position_borrowed)
					mutex_unlock(&file->f_lock);
				file_io_resources_release(io);
				kern_memset(io, 0, sizeof(*io));
				return error;
			}

			io->held_visible_gate = 1;
		}

		if (writing && io->content_inode != file->f_inode) {
			io->require_content_inode_io = 1;
			if (mutex_trylock(&io->content_inode->i_io_lock)) {
				io->held_content_inode_io = 1;
			} else {
				mutex_unlock(&file->f_inode->i_io_lock);
				io->held_inode_io = 0;
				mutex_lock(&io->content_inode->i_io_lock);
				mutex_unlock(&io->content_inode->i_io_lock);
				error = file_io_regular_locks_reacquire(io);
				if (error != 0) {
					if (io->held_visible_gate)
						vm_object_content_read_end(file->f_inode);
					if (io->held_position && !io->position_borrowed)
						mutex_unlock(&file->f_lock);
					file_io_resources_release(io);
					kern_memset(io, 0, sizeof(*io));
					return error;
				}
			}
		}
	}

	/* A write to a regular file claims the backing against reclaim. */
	if (writing && file->f_inode != NULL &&
	    file->f_inode->i_type == INODE_REG) {
		if (file->f_format_claim != NULL)
			claim = file->f_format_claim;
		else if ((internal_flags & FILE_IO_LOOP_BACKING) != 0)
			claim = file->f_backing_claim;
		else
			claim = NULL;
		error = backing_mutation_begin_inode_claimed(file->f_inode,
		    claim, &io->backing_guard);
		if (error != 0) {
			if (io->held_visible_gate)
				vm_object_content_read_end(file->f_inode);
			if (io->held_content_inode_io)
				mutex_unlock(&io->content_inode->i_io_lock);
			if (io->held_inode_io)
				mutex_unlock(&file->f_inode->i_io_lock);
			if (io->held_position && !io->position_borrowed)
				mutex_unlock(&file->f_lock);
			file_io_resources_release(io);
			kern_memset(io, 0, sizeof(*io));
			return error;
		}
	}

	/* A stream transfer starts at the shared position or at EOF. */
	if (!positional) {
		if (io->held_position)
			io->offset = file->f_offset;
		else
			io->offset = 0;
		if (io->append_requested && io->content_inode != NULL)
			io->offset = io->content_inode->i_size;
	}

	io->readahead_start = io->offset;
	return 0;
}

/*
 * Starts a read or write transaction on a file with a credential, taking
 * the position lock itself.
 */
int
file_io_begin_cred(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	struct file_io *io)
{
	int error;

	/* Reports the failure. */
	error = file_io_start(file, kind, offset, internal_flags, credential, io, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Starts one write transaction of several on a file whose position lock the
 * caller holds, so that the transactions follow one another at the shared
 * position without another writer of this open file between them.
 */
int
file_io_begin_held(
	struct file *file,
	const struct ucred *credential,
	struct file_io *io)
{
	int error;

	/* Reports the failure. */
	error = file_io_start(file, FILE_IO_WRITE, 0, 0, credential, io, 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Starts a read or write transaction without a credential.
 */
int
file_io_begin(
	struct file *file,
	enum file_io_kind kind,
	off_t offset,
	unsigned internal_flags,
	struct file_io *io)
{
	int error;

	/* Reports the failure. */
	error = file_io_begin_cred(file, kind, offset, internal_flags, NULL, io);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sets the file size limit a write transaction may grow the file to.
 */
void
file_io_set_growth_limit(
	struct file_io *io,
	uint64_t limit)
{
	if (io == NULL || io->file == NULL)
		return;
	io->growth_limit = limit;
	io->growth_limit_enabled = limit != UINT64_MAX;
}

/*
 * Reports and clears whether the last transfer hit the growth limit.
 */
int
file_io_take_growth_limit_hit(
	struct file_io *io)
{
	int hit;

	if (io == NULL)
		return 0;
	hit = io->growth_limit_hit != 0;
	io->growth_limit_hit = 0;
	return hit;
}

/*
 * Transfers one chunk of a transaction.
 *
 * A read of a regular file with a published shared mapping is served
 * from the mapping's cache under a content read lease.  A write of a
 * regular file publishes a resize and a content gate so that shared
 * mappings observe the new bytes, clears set-id bits first, and
 * respects the growth limit.
 */
ssize_t
file_io_transfer(
	struct file_io *io,
	void *buffer,
	size_t length)
{
	struct file *file;
	struct vm_object_resize resize;
	struct vm_object_content content;
	struct vm_object_resize *resize_argument;
	off_t write_start;
	uint64_t limit_existing;
	uint64_t current_existing;
	size_t requested_length;
	size_t ready;
	size_t useful;
	int resize_error;
	int content_error;
	int delayed_eligible;
	int credit_error;
	uint64_t credit_bytes;
	int allocate;
	int allocated_blocks;
	int cut;
	off_t allocation_base;
	ssize_t allocated;
	ssize_t result;
	ssize_t cached;
	int cache_published;
	int cache_retried;
	uint64_t maximum_end;
	uint64_t remaining;
	uint64_t end;
	unsigned forward_flags;
	off_t actual_end;

	write_start = 0;
	limit_existing = 0;
	requested_length = length;
	cache_retried = 0;
	allocated_blocks = 0;
	allocation_base = 0;

	/* Rejects a transfer without an operation or a buffer. */
	if (io == NULL || io->file == NULL || (buffer == NULL && length != 0))
		return -EINVAL;

	/* Keeps a guarded transfer inside the byte range already present. */
	file = io->file;
	if (file->f_keeper != NULL &&
	    io->internal_flags == 0 &&
	    length != 0 &&
	    file->f_keeper->ops != NULL &&
	    file->f_keeper->ops->ready != NULL) {
		ready = file->f_keeper->ops->ready(file->f_keeper, io->offset,
		    length);
		if (ready == 0) {
			if (io->transferred != 0)
				return 0;
			return -EAGAIN;
		}

		if (ready < length) {
			length = ready;
			requested_length = length;
		}
	}

	/* Counts the request and starts with no transaction of its own. */
	io_stats_record(file_io_is_write(io->kind) ? IO_FILE_WRITE : IO_FILE_READ,
	    length);
	kern_memset(&resize, 0, sizeof(resize));
	kern_memset(&content, 0, sizeof(content));

	/* Keeps every formatter transfer inside its original, immutable EOF. */
	if (file_io_is_write(io->kind) && file->f_format_claim != NULL) {
		/* Rejects append even when descriptor flags changed after reservation. */
		if (io->append_requested ||
		    (file_status_flags_get(file) & O_APPEND) != 0)
			return -EINVAL;

		/* Refuses stale backing metadata before calling the filesystem. */
		if (file->f_inode->i_size < 0 ||
		    (uint64_t)file->f_inode->i_size != file->f_format_size)
			return -ESTALE;

		/* Rejects the whole transfer rather than extending or clipping it. */
		if (io->offset < 0 ||
		    (uint64_t)io->offset > file->f_format_size ||
		    (uint64_t)length > file->f_format_size - (uint64_t)io->offset)
			return -EFBIG;
	}

	/*
	 * A published shared cache is the read source of truth.  Once
	 * selected, its inode read lease stays in struct file_io until
	 * file_io_end(), covering every syscall copy/iovec chunk.  Pinned
	 * reads reach resident pages without the backend inode mutex.  The
	 * fallback drops that mutex while the shared lease excludes writers
	 * and EOF changes; actual cache misses retain internal backend locking.
	 */
	if (length != 0 && !file_io_is_write(io->kind) &&
	    (io->held_inode_io || io->read_object != NULL) &&
	    (io->internal_flags & FILE_IO_VM_OBJECT) == 0 &&
	    vm_object_read_coherent != NULL &&
	    vm_object_content_read_begin != NULL &&
	    vm_object_content_read_end != NULL &&
	    vm_object_cache_published != NULL) {
		cached = 0;
		if (!io->held_content_read) {
read_cache_retry:
			cache_published = vm_object_cache_published(io->content_inode);
			if (cache_published == -EAGAIN) {
				mutex_unlock(&file->f_inode->i_io_lock);
				io->held_inode_io = 0;
				content_error = vm_object_inode_io_wait(io->content_inode);
				mutex_lock(&file->f_inode->i_io_lock);
				io->held_inode_io = 1;
				if (content_error != 0)
					return -content_error;
				goto read_cache_retry;
			}

			if (cache_published < 0)
				return cache_published;
			content_error = vm_object_content_read_begin(io->content_inode);
			if (content_error == EBUSY) {
				mutex_unlock(&file->f_inode->i_io_lock);
				io->held_inode_io = 0;
				content_error = vm_object_inode_io_wait(io->content_inode);
				mutex_lock(&file->f_inode->i_io_lock);
				io->held_inode_io = 1;
				if (content_error != 0)
					return -content_error;
				goto read_cache_retry;
			}

			if (content_error != 0)
				return -content_error;
			io->held_content_read = 1;

			/*
			 * With no published cache, the same final-inode read
			 * lease still excludes direct lower-layer writers
			 * across every backend chunk.
			 */
			io->coherent_read = cache_published != 0;
		}

		if (!io->coherent_read)
			goto backend_transfer;
		if (io->held_inode_io) {
			mutex_unlock(&file->f_inode->i_io_lock);
			io->held_inode_io = 0;
		}

read_coherent_retry:
		useful = 0;
		if (vm_object_read_coherent_useful != NULL) {
			content_error = vm_object_read_coherent_useful(io->content_inode,
			    io->offset, buffer, length, &cached, &useful);
		} else {
			content_error = vm_object_read_coherent(io->content_inode, io->offset,
			    buffer, length, &cached);
		}

		io->readahead_useful += useful;


		/*
		 * Optional pages of this read can exhaust the backend's shared
		 * credits. The inner operation has ended without returning bytes.
		 * Keep every outer identity/content lease and retry once only after
		 * the sole-owner check has actually retired disposable storage.
		 */
		if (content_error == ENOMEM && !cache_retried &&
		    io->read_object != NULL && vm_object_cache_reclaim_pinned != NULL) {
			cache_retried = 1;
			if (vm_object_cache_reclaim_pinned(io->read_object,
			    KERN_IO_BATCH_MAX) != 0)
				goto read_coherent_retry;
		}
		if (io->read_object == NULL) {
			mutex_lock(&file->f_inode->i_io_lock);
			io->held_inode_io = 1;
		}

		/* Never enter an unprotected backend if a pinned identity is lost. */
		if (content_error == ENOENT && io->read_object != NULL)
			return -EIO;
		if (content_error == ENOENT) {
			/*
			 * Final-mapping teardown flushed the old cache before
			 * removing it.  Continue the same leased read through
			 * the stable backend.
			 */
			io->coherent_read = 0;
			goto backend_transfer;
		}

		if (content_error != 0)
			return -content_error;
		io->offset += cached;
		if (io->held_position)
			file->f_offset = io->offset;
		if (cached > 0)
			io->transferred = 1;
		return cached;
	}

backend_transfer:
transaction_retry:
	/*
	 * This is a tentative EOF until resize/content begin publishes the
	 * final inode gate.  Any older generic writer makes begin return
	 * BUSY, and the retry samples its committed EOF before choosing the
	 * append range again.  Every chunk of an append is placed this way: a
	 * reader of the cache can make a later chunk wait with the inode locks
	 * dropped, and the file may have another end after it.
	 */
	length = requested_length;
	io->growth_limit_hit = 0;
	kern_memset(&resize, 0, sizeof(resize));
	kern_memset(&content, 0, sizeof(content));
	if (io->append_requested && io->content_inode != NULL)
		io->offset = io->content_inode->i_size;

	/* Clips a write to the growth limit. */
	if (length != 0 && file_io_is_write(io->kind) &&
	    io->growth_limit_enabled && io->content_inode != NULL) {
		if (io->content_inode->i_size > 0)
			limit_existing = (uint64_t)io->content_inode->i_size;
		else
			limit_existing = 0;
		if (limit_existing > io->growth_limit)
			maximum_end = limit_existing;
		else
			maximum_end = io->growth_limit;
		if (io->offset < 0 || (uint64_t)io->offset >= maximum_end) {
			io->growth_limit_hit = 1;
			return -EFBIG;
		}

		remaining = maximum_end - (uint64_t)io->offset;
		if (remaining < length) {
			if (remaining > SIZE_MAX)
				length = SIZE_MAX;
			else
				length = (size_t)remaining;
			io->growth_limit_hit = 1;
		}

		if (length == 0)
			return -EFBIG;
	} else if (io->content_inode != NULL) {
		if (io->content_inode->i_size > 0)
			limit_existing = (uint64_t)io->content_inode->i_size;
		else
			limit_existing = 0;
	}

	/* An extending write publishes a resize before touching the backend. */
	if (length != 0 && file_io_is_write(io->kind) &&
	    io->held_inode_io &&
	    (io->internal_flags & FILE_IO_VM_OBJECT) == 0 &&
	    file_vm_resize_available()) {
		write_start = io->offset;
		if (write_start < 0 || (uint64_t)write_start + length <
		    (uint64_t)write_start ||
		    (uint64_t)write_start + length > (uint64_t)OFF_T_MAX)
			return -EFBIG;
		end = (uint64_t)write_start + length;
resize_retry:
		if (vm_object_inode_resize_active(io->content_inode)) {
			resize_error = file_io_wait_for_readers(io);
			if (resize_error != 0)
				return -resize_error;
			if (io->append_requested)
				goto transaction_retry;
			goto resize_retry;
		}

		if (end > (uint64_t)io->content_inode->i_size) {
			resize_error = vm_object_resize_begin(io->content_inode,
			    (off_t)end, &resize);
			if (resize_error == EBUSY || resize_error == EAGAIN) {
				resize_error = file_io_wait_for_readers(io);
				if (resize_error != 0)
					return -resize_error;
				if (io->append_requested)
					goto transaction_retry;
				goto resize_retry;
			}

			if (resize_error != 0)
				return -resize_error;
			if (resize.active) {
				file_io_regular_locks_drop(io);
				resize_error = vm_object_resize_prepare(&resize);
				if (file_io_regular_locks_reacquire(io) != 0) {
					vm_object_resize_abort(&resize);
					return -EINTR;
				}

				if (resize_error != 0) {
					vm_object_resize_abort(&resize);
					return -resize_error;
				}
			}
		}
	}

	/*
	 * Same-EOF writes need the same gate as extending writes.  Prepare
	 * first revokes writable PTEs and flushes the old dirty image.
	 * Resident pages stay BUSY (pins are not orphaned) until the backend
	 * result is known.
	 */
	if (length != 0 && file_io_is_write(io->kind) &&
	    io->held_inode_io &&
	    (io->internal_flags & FILE_IO_VM_OBJECT) == 0 &&
	    file_vm_content_available()) {
		if (resize.active)
			resize_argument = &resize;
		else
			resize_argument = NULL;
		content_error = vm_object_content_begin(file, io->offset, length,
		    resize_argument, &content);
		if (content_error == EBUSY || content_error == EAGAIN) {
			if (resize.active)
				vm_object_resize_abort(&resize);
			content_error = file_io_wait_for_readers(io);
			if (content_error != 0)
				return -content_error;
			goto transaction_retry;
		}

		if (content_error != 0) {
			if (resize.active)
				vm_object_resize_abort(&resize);
			return -content_error;
		}

		/*
		 * The published gate closes the sample/begin window.  An older
		 * writer can finish between those operations; retry rather
		 * than committing a stale append range or RLIMIT_FSIZE
		 * decision.
		 */
		if (io->content_inode->i_size > 0)
			current_existing = (uint64_t)io->content_inode->i_size;
		else
			current_existing = 0;
		if ((io->growth_limit_enabled || io->append_requested) &&
		    current_existing != limit_existing) {
			vm_object_content_abort(&content);
			if (resize.active)
				vm_object_resize_abort(&resize);
			goto transaction_retry;
		}

		/*
		 * Proves allocation after publishing the final content gate,
		 * for a write short enough to be delayed: the proof maps every
		 * block of the range, which a longer write would only repeat
		 * in the backend.
		 */
		delayed_eligible = 0;
		allocate = 0;
		if (io->writeback_object != NULL && !resize.active &&
		    file_io_delayed_fits(io, io->offset, length) &&
		    file->f_inode->i_mount->m_type->writeback_range != NULL) {
			delayed_eligible = file->f_inode->i_mount->m_type->writeback_range(
			    file, io->offset, length);
			if (delayed_eligible < 0) {
				vm_object_content_abort(&content);
				return delayed_eligible;
			}
		}

		/*
		 * A file whose data the page cache writes itself takes a write
		 * over holes or past its end delayed too, once the file system
		 * has allocated the blocks (below).
		 */
		if (delayed_eligible == 0 && io->writeback_object != NULL &&
		    file_io_delayed_fits(io, io->offset, length) &&
		    file_io_delayed_allocatable(io)) {
			delayed_eligible = 1;
			allocate = 1;
		}

		/*
		 * Tops the write's dirty credit up for the pages a delayed
		 * write takes.  When the device holds too much dirty data
		 * already, waits for its writer outside every lock and starts
		 * the transaction again; a write that cannot have the room goes
		 * through the file.  Nothing is allocated yet.
		 */
		if (delayed_eligible > 0) {
			credit_bytes = 0;
			credit_error = file_io_delayed_credit(io, io->offset, length,
			    &credit_bytes);
			if (credit_error == ENOSPC) {
				vm_object_content_abort(&content);
				if (resize.active)
					vm_object_resize_abort(&resize);
				file_io_regular_locks_drop(io);
				credit_error = writeback_ticket_wait(&io->writeback_ticket,
				    credit_bytes);
				if (credit_error != 0)
					io->writeback_wait_failed = 1;
				if (file_io_regular_locks_reacquire(io) != 0)
					return -EINTR;
				goto transaction_retry;
			}

			if (credit_error != 0)
				delayed_eligible = 0;
		}

		/*
		 * Clears set-user-ID/set-group-ID before a delayed write is
		 * prepared: a prepared delayed write is committed with nothing
		 * left that could fail, which lets its new pages be zeroed
		 * rather than read.
		 */
		if (delayed_eligible > 0) {
			content_error = file_io_setid_prepare(io, length);
			if (content_error != 0) {
				vm_object_content_abort(&content);
				if (resize.active)
					vm_object_resize_abort(&resize);
				return -content_error;
			}
		}

		/*
		 * Allocates the holes of the range, and grows the file to its
		 * end, before any page is taken.  A range the file system
		 * allocates only in part becomes a shorter write; one it cannot
		 * start goes through the file, or fails as the file's write
		 * would.
		 */
		if (delayed_eligible > 0 && allocate) {
			allocation_base = io->content_inode->i_size;
			if (resize.active)
				allocation_base = resize.old_size;
			allocated = file_io_delayed_allocate(io, io->offset, length);
			if (allocated == -EOPNOTSUPP) {
				delayed_eligible = 0;
			} else if (allocated <= 0) {
				vm_object_content_abort(&content);
				if (resize.active)
					vm_object_resize_abort(&resize);
				if (allocated == 0)
					return -EIO;
				return allocated;
			} else {
				allocated_blocks = 1;
				if ((size_t)allocated < length) {
					length = (size_t)allocated;
					content.length = length;
				}
			}
		}

		file_io_regular_locks_drop(io);
		content_error = EAGAIN;
		if (delayed_eligible > 0) {
			content_error = vm_object_content_prepare_delayed(&content,
			    io->writeback_object, &io->writeback_ticket);
		}

		if (content_error == EAGAIN)
			content_error = vm_object_content_prepare(&content);
		if (file_io_regular_locks_reacquire(io) != 0) {
			vm_object_content_abort(&content);
			if (resize.active)
				vm_object_resize_abort(&resize);
			return -EINTR;
		}

		if (content_error != 0) {
			vm_object_content_abort(&content);
			if (resize.active)
				vm_object_resize_abort(&resize);
			if (allocated_blocks)
				file_io_allocation_undo(io, allocation_base);
			return -content_error;
		}
	}

	/*
	 * Clear set-user-ID/set-group-ID before the first externally
	 * requested regular-file backend mutation.  This is inside the same
	 * i_io/content transaction as the data write, so exec cannot observe
	 * new bytes with stale privilege metadata.  Failure leaves the
	 * backend untouched.
	 */
	content_error = file_io_setid_prepare(io, length);
	if (content_error != 0) {
		if (content.active)
			vm_object_content_abort(&content);
		if (resize.active)
			vm_object_resize_abort(&resize);
		if (allocated_blocks)
			file_io_allocation_undo(io, allocation_base);
		return -content_error;
	}

	/* Records logical mutation before any backend or leaf write is accepted. */
	if (length != 0 && file_io_is_write(io->kind) &&
	    file->f_inode != NULL && file->f_inode->i_mount != NULL)
		io_epoch_begin(&file->f_inode->i_mount->m_write_epoch);

	/* Accepts prepared delayed bytes into the same coherent content transaction. */
	if (content.writeback_ticket != NULL) {
		result = (ssize_t)length;
		io->offset += result;
	} else {
		/* Runs the backend operation. */
		switch (io->kind) {
		case FILE_IO_READ:
			if (io->held_position)
				file->f_offset = io->offset;
			result = file->f_ops->read(file, buffer, length);
			if (result > 0 && io->held_position)
				io->offset = file->f_offset;
			break;
		case FILE_IO_WRITE:
			forward_flags = io->internal_flags;
			if (io->held_content_inode_io ||
			    (io->internal_flags & FILE_IO_INODE_IO_OWNED) != 0)
				forward_flags |= FILE_IO_VM_OBJECT | FILE_IO_INODE_IO_OWNED;

			/*
			 * A stacking backend must receive the originating credential
			 * and content-change marker.  The outer file_io owns
			 * f_offset/O_APPEND, so its positional internal callback is
			 * also the canonical forwarding path for ordinary
			 * write/writev.
			 */
			if (file->f_ops->pwrite_internal != NULL) {
				result = file->f_ops->pwrite_internal(file, buffer, length,
				    io->offset, forward_flags, io->credential, &io->context);
				if (result > 0)
					io->offset += result;
			} else {
				if (io->held_position)
					file->f_offset = io->offset;
				result = file->f_ops->write(file, buffer, length);
				if (result > 0 && io->held_position)
					io->offset = file->f_offset;
			}

			break;
		case FILE_IO_PREAD:
			if (io->internal_flags != 0 &&
			    file->f_ops->pread_internal != NULL)
				result = file->f_ops->pread_internal(file, buffer, length,
				    io->offset, io->internal_flags);
			else
				result = file->f_ops->pread(file, buffer, length, io->offset);
			if (result > 0)
				io->offset += result;
			break;
		case FILE_IO_PWRITE:
			forward_flags = io->internal_flags;
			if (io->held_content_inode_io ||
			    (io->internal_flags & FILE_IO_INODE_IO_OWNED) != 0)
				forward_flags |= FILE_IO_VM_OBJECT | FILE_IO_INODE_IO_OWNED;
			if (file->f_ops->pwrite_internal != NULL)
				result = file->f_ops->pwrite_internal(file, buffer, length,
				    io->offset, forward_flags, io->credential, &io->context);
			else
				result = file->f_ops->pwrite(file, buffer, length, io->offset);
			if (result > 0)
				io->offset += result;
			break;
		default:
			result = -EINVAL;
			break;
		}
	}

	/* Commits or aborts the published content and resize. */
	if (content.active) {
		if (result > 0)
			vm_object_content_commit(&content, buffer, (size_t)result);
		else
			vm_object_content_abort(&content);
	}

	/*
	 * A write that stopped before the end it had allocated leaves the file
	 * at what was written, or at its old end.
	 */
	cut = 0;
	if (allocated_blocks && result > 0 && (size_t)result < length)
		cut = file_io_allocation_short(io, &allocation_base, write_start + result);

	if (resize.active) {
		if (result > 0) {
			actual_end = write_start + result;
			if (actual_end > io->content_inode->i_size)
				io->content_inode->i_size = actual_end;
			vm_object_resize_commit(&resize, io->content_inode->i_size);
		} else {
			io->content_inode->i_size = resize.old_size;
			vm_object_resize_abort(&resize);
		}
	}

	/* Cuts back a write that allocated and then failed or stopped short. */
	if (allocated_blocks && (result <= 0 || cut))
		file_io_allocation_undo(io, allocation_base);

	if (length != 0 && file_io_is_write(io->kind) &&
	    file->f_inode != NULL && file->f_inode->i_mount != NULL)
		io_epoch_end(&file->f_inode->i_mount->m_write_epoch);
	if (result > 0) {
		io->append_end = io->offset;
		io->transferred = 1;
	}
	return result;
}

/*
 * Reports whether a file moves its data without a cache on each transfer:
 * it was opened, or set, with O_DIRECT, which only such a file accepts.
 */
int
file_io_direct(
	struct file *file)
{
	if (file == NULL || file->f_ops == NULL || file->f_ops->pdirect == NULL)
		return 0;
	return (file_status_flags_get(file) & O_DIRECT) != 0;
}

/*
 * Transfers one pinned user range of an O_DIRECT transaction at its offset,
 * straight between the caller's pages and the file.
 *
 * The file makes a synchronous write durable itself, by a flush of the
 * device alone, so the transaction does not end with a sync of its cache.
 */
ssize_t
file_io_transfer_pinned(
	struct file_io *io,
	const struct uaccess_pin *pin,
	size_t pin_offset,
	size_t length)
{
	struct file *file;
	size_t ready;
	ssize_t result;
	int write;

	/* Rejects a transfer without an operation, a pin, or a direct file. */
	if (io == NULL || io->file == NULL || pin == NULL)
		return -EINVAL;
	file = io->file;
	if (file->f_ops == NULL || file->f_ops->pdirect == NULL)
		return -EINVAL;

	/* Keeps a guarded transfer inside the byte range already present. */
	if (file->f_keeper != NULL &&
	    io->internal_flags == 0 &&
	    length != 0 &&
	    file->f_keeper->ops != NULL &&
	    file->f_keeper->ops->ready != NULL) {
		ready = file->f_keeper->ops->ready(file->f_keeper, io->offset,
		    length);
		if (ready == 0) {
			if (io->transferred != 0)
				return 0;
			return -EAGAIN;
		}

		if (ready < length)
			length = ready;
	}

	/* Counts the request as an ordinary transfer of the file. */
	write = file_io_is_write(io->kind);
	io_stats_record(write ? IO_FILE_WRITE : IO_FILE_READ, length);
	io->synchronous = 0;

	/* Moves the bytes at the transaction's offset and steps past them. */
	if (length != 0 && write && file->f_inode != NULL &&
	    file->f_inode->i_mount != NULL)
		io_epoch_begin(&file->f_inode->i_mount->m_write_epoch);
	result = file->f_ops->pdirect(file, write, pin, pin_offset, length,
	    io->offset);
	if (length != 0 && write && file->f_inode != NULL &&
	    file->f_inode->i_mount != NULL)
		io_epoch_end(&file->f_inode->i_mount->m_write_epoch);
	if (result > 0) {
		io->offset += result;
		io->append_end = io->offset;
		io->transferred = 1;
	}

	/* Reports the bytes moved or the error. */
	return result;
}

/*
 * Completes one public transfer and reports its synchronous durability boundary.
 */
ssize_t
file_io_complete(
	struct file_io *io,
	ssize_t result)
{
	struct file *file;
	struct inode *inode;
	off_t start;
	off_t eof;
	uint64_t generation;
	uint64_t useful;
	unsigned observe;
	unsigned synchronize;
	int error;

	/* Samples authoritative EOF while the coherent read still owns its content lease. */
	if (io == NULL || io->file == NULL)
		return result;
	file = io->file;
	inode = io->content_inode;
	start = io->readahead_start;
	generation = io->readahead_generation;
	useful = io->readahead_useful;
	observe = io->readahead_demand && io->readahead_observer &&
	    !file_io_is_write(io->kind) &&
	    (io->held_content_read || result <= 0) && inode != NULL;
	eof = observe && io->held_content_read ? inode->i_size : 0;
	synchronize = io->synchronous && io->transferred &&
	    (io->context.flags & (IO_CONTEXT_DRAIN | IO_CONTEXT_ORDERED)) == 0;
	file_io_end(io);

	/* Admits optional work only after all demand leases and priority ownership leave. */
	if (observe)
		file_readahead_completed(file, inode, start, result, eof, generation, useful);

	/* Uses full fsync for both flags; O_DSYNC permits this stronger guarantee. */
	if (synchronize) {
		error = file_fsync(file);
		if (error != 0 && result >= 0)
			return -error;
	}

	/* Preserves a prior transfer error while recording any later flush failure. */
	return result;
}

/*
 * Ends a transaction, publishing the position and timestamps and
 * releasing every lock and lease it holds.
 */
void
file_io_end(
	struct file_io *io)
{
	struct file *file;
	unsigned touch_mask;

	if (io == NULL || io->file == NULL)
		return;

	/* Publishes the new position. */
	file = io->file;
	if (!file_io_is_positional(io->kind) && io->held_position) {
		if (!io->append_requested)
			file->f_offset = io->offset;
		else if (io->transferred)
			file->f_offset = io->append_end;
	}

	/*
	 * Chooses the timestamps the transfer changed: a read's access time,
	 * a write's modification and change times, and none for a write-back
	 * of bytes whose write() stamped them already.
	 */
	touch_mask = 0;
	if (io->transferred && file->f_inode != NULL) {
		if (!file_io_is_write(io->kind))
			touch_mask = INODE_ATTR_ATIME;
		else if (!io->keep_times)
			touch_mask = INODE_ATTR_MTIME | INODE_ATTR_CTIME;
	}

	/* Stamps the chosen timestamps on the file. */
	if (touch_mask != 0)
		inode_touch(file->f_inode, touch_mask);

	/*
	 * Stamps a stacked write on its content inode too: the bytes may sit
	 * in that inode's cache without a write() of its own, its write-back
	 * leaves its times alone, and the visible inode takes its times back
	 * from it.
	 */
	if ((touch_mask & INODE_ATTR_MTIME) != 0 && io->content_inode != NULL &&
	    io->content_inode != file->f_inode)
		inode_touch(io->content_inode, touch_mask);

	/* Releases the leases, the gates, and the locks in reverse order. */
	if (io->held_content_read) {
		if (vm_object_content_read_end == NULL)
			HAL_FATAL("lost VM content read lease implementation");
		vm_object_content_read_end(io->content_inode);
		io->held_content_read = 0;
	}

	if (io->held_visible_gate) {
		if (vm_object_content_read_end == NULL)
			HAL_FATAL("lost visible VM content gate implementation");
		vm_object_content_read_end(file->f_inode);
		io->held_visible_gate = 0;
	}

	if (io->held_content_inode_io) {
		mutex_unlock(&io->content_inode->i_io_lock);
		io->held_content_inode_io = 0;
	}

	if (io->held_inode_io)
		mutex_unlock(&file->f_inode->i_io_lock);
	if (io->held_position && !io->position_borrowed)
		mutex_unlock(&file->f_lock);
	backing_mutation_end(&io->backing_guard);
	file_io_resources_release(io);
	kern_memset(io, 0, sizeof(*io));
}

/*
 * Reads at the shared position.
 */
ssize_t
file_read(
	struct file *file,
	void *buffer,
	size_t length)
{
	ssize_t result;

	result = file_io_once(file, FILE_IO_READ, buffer, length, 0, 0);
	return result;
}

/*
 * Reads at an offset.
 */
ssize_t
file_pread(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset)
{
	ssize_t result;

	result = file_pread_internal(file, buffer, length, offset, 0);
	return result;
}

/*
 * Reads at an offset with internal transaction flags.
 */
ssize_t
file_pread_internal(
	struct file *file,
	void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags)
{
	ssize_t result;

	result = file_io_once(file, FILE_IO_PREAD, buffer, length, offset,
	    internal_flags);
	return result;
}

/*
 * Writes at an offset.
 */
ssize_t
file_pwrite(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset)
{
	ssize_t result;

	result = file_pwrite_internal(file, buffer, length, offset, 0);
	return result;
}

/*
 * Writes at an offset with internal transaction flags.
 */
ssize_t
file_pwrite_internal(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags)
{
	ssize_t result;

	result = file_pwrite_internal_cred(file, buffer, length, offset,
	    internal_flags, NULL);
	return result;
}

/*
 * Writes at an offset with internal transaction flags and a credential.
 */
ssize_t
file_pwrite_internal_cred(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential)
{
	ssize_t result;

	result = file_pwrite_context(file, buffer, length, offset,
	    internal_flags, credential, NULL);
	return result;
}

/*
 * Writes through a synchronous child operation with explicit inherited provenance.
 */
ssize_t
file_pwrite_context(
	struct file *file,
	const void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags,
	const struct ucred *credential,
	const struct io_context *context)
{
	struct file_io io;
	struct io_context inherited;
	ssize_t result;
	int error;

	/* Validates inherited context before taking any file or content lease. */
	error = io_context_child(&inherited, context, 0);
	if (error != 0)
		return -error;
	error = file_io_begin_cred(file, FILE_IO_PWRITE, offset,
	    internal_flags, credential, &io);
	if (error != 0)
		return -error;
	if (context != NULL) {
		inherited.flags |= io.context.flags;
		io.context = inherited;
	}

	if ((internal_flags & FILE_IO_LOOP_BACKING) != 0)
		io.context.claim = file->f_backing_claim;
	result = file_io_transfer(&io, (void *)buffer, length);
	result = file_io_complete(&io, result);
	return result;
}

/*
 * Writes at the shared position.
 */
ssize_t
file_write(
	struct file *file,
	const void *buffer,
	size_t length)
{
	ssize_t result;

	result = file_io_once(file, FILE_IO_WRITE, (void *)buffer, length, 0, 0);
	return result;
}

/*
 * Reads the next directory entry, merging in mount points and skipping
 * entries a mount shadows.
 */
int
file_readdir(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	unsigned attempt;
	int error;

	/* Requires a directory whose filesystem can list it. */
	if (entry == NULL || eof == NULL)
		return EINVAL;
	error = file_readdir_check(file);
	if (error != 0)
		return error;

	/*
	 * Prepares the listing outside f_lock and retries EAGAIN for a
	 * filesystem whose listing may be refreshed between calls.
	 */
	if (file->f_ops->prepare != NULL) {
		error = EAGAIN;
		for (attempt = 0; attempt < FILE_READDIR_PREPARE_ATTEMPTS;
		     attempt++) {
			error = file->f_ops->prepare(file,
			    FILE_PREPARE_READDIR, 0, 0);
			if (error != 0)
				return error;

			/* Reads one entry under the file's lock. */
			mutex_lock(&file->f_lock);

			error = file_readdir_locked(file, entry, eof);

			mutex_unlock(&file->f_lock);

			/* Stops once the call produced an entry, EOF, or a non-retryable error. */
			if (error != EAGAIN)
				break;
		}

		/* Reports I/O failure when EAGAIN exhausted the retry limit. */
		if (error == EAGAIN)
			return EIO;
		if (error != 0)
			return error;

		/* Succeeded: one entry or EOF was read from the prepared listing. */
		return 0;
	}

	/* Reads one entry under the file's lock. */
	mutex_lock(&file->f_lock);

	error = file_readdir_locked(file, entry, eof);

	mutex_unlock(&file->f_lock);

	/* Reports a failed directory read. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads up to limit directory entries in one hold of the file's lock.
 *
 * Each entry is handed to emit with its index in the call; an error emit
 * reports ends the call after that entry.  The backend may keep the
 * directory bytes it read between the entries of the call.  Reports how
 * many entries were handed over in count, and an error only when none
 * was.
 */
int
file_readdir_many(
	struct file *file,
	int (*emit)(void *, const struct dirent *, size_t),
	void *context,
	size_t limit,
	size_t *count)
{
	struct file_readdir_window *window;
	struct dirent entry;
	size_t emitted;
	int eof;
	int error;

	/* Requires a directory whose filesystem can list it. */
	if (emit == NULL || count == NULL)
		return EINVAL;
	*count = 0;
	error = file_readdir_check(file);
	if (error != 0)
		return error;

	/*
	 * Takes the window the backend keeps directory bytes in; without
	 * memory for it, every entry is read on its own.
	 */
	window = NULL;
	if (limit > 1U) {
		window = kern_malloc(sizeof(*window));
		if (window != NULL)
			window->fw_length = 0;
	}

	/* Reads entries until the limit, the end, or an error. */
	emitted = 0;
	mutex_lock(&file->f_lock);
	file->f_readdir_window = window;
	while (emitted < limit) {
		error = file_readdir_locked(file, &entry, &eof);
		if (error != 0 || eof)
			break;

		/*
		 * Hands the entry over.  The cursor has passed an entry emit
		 * could not take, as it has after a single read that fails to
		 * copy its entry out.
		 */
		error = emit(context, &entry, emitted);
		if (error != 0)
			break;
		emitted++;
	}
	file->f_readdir_window = NULL;
	mutex_unlock(&file->f_lock);
	kern_free(window);

	/* Entries already handed over are a success. */
	*count = emitted;
	if (emitted != 0)
		return 0;

	return error;
}

/* Checks that a file is a directory this caller may list. */
static int
file_readdir_check(
	struct file *file)
{
	/* Requires a directory. */
	if (file == NULL)
		return EINVAL;
	if (file->f_inode == NULL || file->f_inode->i_type != INODE_DIR)
		return ENOTDIR;

	/* A directory opened only to search cannot be listed. */
	if (!file_access_readable(file_status_flags_get(file)))
		return EBADF;
	if (file->f_ops == NULL || file->f_ops->readdir == NULL)
		return EOPNOTSUPP;

	return 0;
}

/*
 * Reads the next directory entry under the file's lock: mount points
 * first, from the mount cursor, then the backend entries a mount does not
 * shadow.
 */
static int
file_readdir_locked(
	struct file *file,
	struct dirent *entry,
	int *eof)
{
	int error;

	/* Mount points are listed first, from the mount cursor. */
	error = mount_readdir_child(&file->f_path, &file->f_mount_cursor, entry);
	if (error == 0) {
		*eof = 0;
		return 0;
	}
	if (error != ENOENT)
		return error;

	/* Then the backend entries, minus those a mount shadows. */
	for (;;) {
		error = file->f_ops->readdir(file, entry, eof);
		if (error != 0 || *eof)
			return error;
		if (!mount_child_shadows(&file->f_path, entry->d_name))
			return 0;
	}
}

/*
 * Moves the shared position, or asks the backend to.
 *
 * SEEK_DATA and SEEK_HOLE expose a conservative dense-file view in
 * which EOF is the only hole.
 */
off_t
file_seek(
	struct file *file,
	off_t offset,
	int whence)
{
	off_t base;
	off_t target;

	/* Seeks under the file's own lock. */
	if (file == NULL)
		return -EINVAL;
	mutex_lock(&file->f_lock);

	/* SEEK_DATA and SEEK_HOLE only apply inside a regular file. */
	if (whence == SEEK_DATA || whence == SEEK_HOLE) {
		if (file->f_inode == NULL || file->f_inode->i_type != INODE_REG) {
			mutex_unlock(&file->f_lock);
			return -EINVAL;
		}

		if (offset < 0 || offset >= file->f_inode->i_size) {
			mutex_unlock(&file->f_lock);
			return -ENXIO;
		}

		/*
		 * The current filesystems expose a conservative dense-file
		 * view.  Reporting EOF as the only hole is permitted even
		 * when a backend stores an all-zero extent sparsely.
		 */
		if (whence == SEEK_DATA)
			base = offset;
		else
			base = file->f_inode->i_size;
		file->f_offset = base;
	} else if (file->f_ops != NULL && file->f_ops->seek != NULL) {
		base = file->f_ops->seek(file, offset, whence);
	} else {
		/* Only seekable object types take the generic path. */
		if (file->f_inode == NULL ||
		    (file->f_inode->i_type != INODE_REG &&
		     file->f_inode->i_type != INODE_DIR &&
		     file->f_inode->i_type != INODE_BLOCK)) {
			mutex_unlock(&file->f_lock);
			return -ESPIPE;
		}

		if (whence == 0)
			base = 0;
		else if (whence == 1)
			base = file->f_offset;
		else if (whence == 2)
			base = file->f_inode->i_size;
		else
			base = OFF_T_MIN;
		if (base == OFF_T_MIN) {
			mutex_unlock(&file->f_lock);
			return -EINVAL;
		}

		if ((offset > 0 && base > OFF_T_MAX - offset) ||
		    (offset < 0 && base < OFF_T_MIN - offset)) {
			mutex_unlock(&file->f_lock);
			return -EOVERFLOW;
		}

		target = base + offset;
		if (target < 0) {
			mutex_unlock(&file->f_lock);
			return -EINVAL;
		}

		file->f_offset = target;

		/*
		 * The mount points come before the first backend entry: a
		 * seek to the start lists them again, and a seek to any
		 * other offset is past them.
		 */
		if (file->f_inode->i_type == INODE_DIR && whence == 0) {
			if (target == 0)
				file->f_mount_cursor = 0;
			else
				file->f_mount_cursor = UINT_MAX;
		}
		base = target;
	}

	if (base >= 0)
		file_readahead_reset_owned(file);

	mutex_unlock(&file->f_lock);

	return base;
}

/*
 * Flushes a file through its backend or its inode.
 */
int
file_fsync(
	struct file *file)
{
	struct inode *inode;
	struct io_error_snapshot snapshot;
	int error;
	int observed;
	int passes;

	/* Serializes one open-description drain and its error acknowledgement. */
	if (file == NULL)
		return EINVAL;

	/*
	 * Flushes a delegated file's inner backing file first, then runs the
	 * outer filesystem's durability hook without f_lock so it may wait.
	 */
	if (file->f_inner != NULL) {
		error = file_fsync(file->f_inner);
		if (error != 0)
			return error;

		if (file->f_ops != NULL && file->f_ops->fsync != NULL) {
			error = file->f_ops->fsync(file);
			if (error != 0)
				return error;
		}

		/* Succeeded: the inner backing file and outer state are durable. */
		return 0;
	}

	/*
	 * Runs directory fsync without f_lock when the filesystem prepares
	 * operations, because its sync hook may wait on a userspace daemon.
	 */
	if (file->f_ops != NULL &&
	    file->f_ops->prepare != NULL &&
	    file->f_inode != NULL &&
	    file->f_inode->i_type == INODE_DIR) {
		if (file->f_ops->fsync == NULL)
			return EOPNOTSUPP;
		error = file->f_ops->fsync(file);
		if (error != 0)
			return error;

		/* Succeeded: the prepared directory is durable. */
		return 0;
	}

	mutex_lock(&file->f_lock);

	inode = file_vm_inode(file);
	error = 0;
	if (inode != NULL && vm_object_sync_inode != NULL)
		error = vm_object_sync_inode(inode);

	/* Preserves the current drain failure even after an earlier notification. */
	if (error == 0)
		error = file_fsync_backend_locked(file);

	/* Records storage failures without converting unsupported or passing errors to history. */
	passes = 0;
	if (error != 0 && io_error_passes != NULL)
		passes = io_error_passes(error);
	if (inode != NULL && error != 0 && error != EINVAL && error != EBADF &&
	    error != EOPNOTSUPP && !passes && io_error_record != NULL) {
		io_error_record(&inode->i_write_error, error);
		if (inode->i_mount != NULL)
			io_error_record(&inode->i_mount->m_write_error, error);
	}

	/* Acknowledges only the captured event actually represented by this result. */
	if (inode != NULL && io_error_snapshot != NULL && io_error_observe != NULL) {
		io_error_snapshot(&inode->i_write_error, &snapshot);
		if (error == 0 || error == snapshot.error) {
			observed = io_error_observe(&snapshot, &file->f_write_error_cursor);
			if (observed != 0 && io_error_told != NULL)
				io_error_told(&inode->i_write_error, snapshot.sequence);
			if (error == 0)
				error = observed;
		}
	}

	/* A shared metadata checkpoint failure must reach every independent opener. */
	if (inode != NULL && inode->i_mount != NULL &&
	    io_error_snapshot != NULL && io_error_observe != NULL) {
		io_error_snapshot(&inode->i_mount->m_metadata_error, &snapshot);
		if (error == 0 || error == snapshot.error) {
			observed = io_error_observe(&snapshot, &file->f_metadata_error_cursor);
			if (observed != 0 && io_error_told != NULL)
				io_error_told(&inode->i_mount->m_metadata_error, snapshot.sequence);
			if (error == 0)
				error = observed;
		}
	}

	mutex_unlock(&file->f_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Drains a stacked backend after its caller already owns shared-page writeback.
 *
 * This does not start another VM drain or consume a user description's error
 * cursor. The upper operation records and reports any resulting storage error.
 */
int
file_fsync_backend(
	struct file *file)
{
	int error;

	/* Serializes the backend description without re-entering inode VM ownership. */
	if (file == NULL)
		return EINVAL;
	mutex_lock(&file->f_lock);

	error = file_fsync_backend_locked(file);

	mutex_unlock(&file->f_lock);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Invalidates speculative work when a descriptor owner drops an open description.
 */
void
file_readahead_invalidate(
	struct file *file)
{
	/* Serializes close against pending observations and optional admission. */
	if (file == NULL)
		return;
	mutex_lock(&file->f_lock);

	file_readahead_reset_owned(file);

	mutex_unlock(&file->f_lock);
}

/*
 * Drops a reference on a file, closing it with the last one.
 */
int
file_close(
	struct file *file)
{
	struct file *inner;
	struct file_keeper *keeper;
	int error;
	int inner_error;

	error = 0;

	/* Drops one reference; only the last one closes the description. */
	if (file == NULL)
		return EBADF;
	if (refcount_load(&file->f_refs) == 0)
		return EBADF;
	if (!refcount_put(&file->f_refs))
		return 0;

	/* The last reference owns the description exclusively, including its stream state. */
	file_readahead_reset_owned(file);

	/* A file that asked to be told of readiness is no longer followed, and its owner's credential goes. */
	if ((file_status_flags_get(file) & O_ASYNC) != 0 || file->f_signal_cred != NULL)
		file_async_forget(file);

	/* Releases the record locks, the backend state, and the path. */
	record_lock_release_file(file);
	if (file->f_ops != NULL && file->f_ops->close != NULL)
		error = file->f_ops->close(file);

	/* Closes the inner backing file after the outer filesystem's close. */
	inner = file->f_inner;
	file->f_inner = NULL;
	if (inner != NULL) {
		inner_error = file_close(inner);
		if (error == 0)
			error = inner_error;
	}

	/* Releases owner exclusion only after the final backend close completes. */
	if (file->f_format_claim != NULL) {
		backing_claim_release(file->f_format_claim);
		file->f_format_claim = NULL;
	}

	/* Lets an exec image map the file once no open may write it. */
	if (file->f_write_access != NULL)
		inode_write_access_end(file->f_write_access);

	if (file->f_path.p_inode != NULL)
		path_release(&file->f_path);
	else if (file->f_inode != NULL)
		inode_release(file->f_inode);

	/* Drops the keeper hold after the file's path and inode are gone. */
	keeper = file->f_keeper;
	file->f_keeper = NULL;
	if (keeper != NULL &&
	    keeper->ops != NULL &&
	    keeper->ops->put != NULL)
		keeper->ops->put(keeper);

	file_free(file);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Takes a reference on a file.
 */
void
file_ref(
	struct file *file)
{
	if (file == NULL)
		return;
	refcount_get(&file->f_refs);
}

/*
 * Reports the inode whose content backs a file's shared mappings.
 */
struct inode *
file_vm_inode(
	struct file *file)
{
	if (file == NULL)
		return NULL;
	return file->f_vm_inode;
}

/*
 * Makes a byte range or directory listing ready without changing the file
 * reference or taking any file lock.
 */
int
file_prepare(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length)
{
	int error;

	/* Rejects a missing file description. */
	if (file == NULL)
		return EINVAL;

	/* Runs the filesystem's preparation hook when requested and present. */
	if (how != FILE_PREPARE_NONE &&
	    file->f_ops != NULL &&
	    file->f_ops->prepare != NULL) {
		error = file->f_ops->prepare(file, how, offset, length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the requested range is ready or needs no preparation. */
	return 0;
}

/*
 * Prepares a byte range and returns a new reference to the file whose bytes
 * the transfer moves.
 *
 * For an ordinary file with no prepare hook and no inner backing file, this
 * takes one reference on the file itself without acquiring any lock.
 */
int
file_content_get(
	struct file *file,
	unsigned how,
	off_t offset,
	size_t length,
	struct file **result)
{
	struct file *target;
	int error;

	/* Rejects a missing file or output pointer. */
	if (file == NULL || result == NULL)
		return EINVAL;

	/* Prepares the requested range outside any lock before selecting the target. */
	if (how != FILE_PREPARE_NONE &&
	    file->f_ops != NULL &&
	    file->f_ops->prepare != NULL) {
		error = file->f_ops->prepare(file, how, offset, length);
		if (error != 0)
			return error;
	}

	/* Resolves to the inner backing file when this description delegates content. */
	target = file;
	if (file->f_inner != NULL)
		target = file->f_inner;

	/* Publishes a new reference on the content file. */
	file_ref(target);
	*result = target;

	/* Succeeded: caller holds a new reference to the content file. */
	return 0;
}

/*
 * Prepares a byte range and trades the caller's reference in *filep for a
 * reference to the inner content file when one is present.
 *
 * For an ordinary file with no prepare hook and no inner file, *filep and its
 * reference count are left untouched.  On failure *filep is unchanged.
 */
int
file_content_enter(
	struct file **filep,
	unsigned how,
	off_t offset,
	size_t length)
{
	struct file *outer;
	struct file *inner;
	int error;

	/* Rejects a missing file pointer or NULL description. */
	if (filep == NULL || *filep == NULL)
		return EINVAL;

	/* Prepares the requested range outside any lock before swapping handles. */
	outer = *filep;
	if (how != FILE_PREPARE_NONE &&
	    outer->f_ops != NULL &&
	    outer->f_ops->prepare != NULL) {
		error = outer->f_ops->prepare(outer, how, offset, length);
		if (error != 0)
			return error;
	}

	/* Keeps the caller's existing reference when the file carries its own bytes. */
	inner = outer->f_inner;
	if (inner == NULL)
		return 0;

	/* Hands the caller a reference to the inner file and drops the outer one. */
	file_ref(inner);
	*filep = inner;
	(void)file_close(outer);

	/* Succeeded: *filep now holds the caller's reference to the inner file. */
	return 0;
}

/*
 * Returns the file handle the VM may retain for file's bytes: its keeper's
 * plain handle when present, or the file itself.  Does not take a reference.
 */
struct file *
file_object_file(
	struct file *file)
{
	struct file *plain;

	/* Returns NULL when no file was supplied. */
	if (file == NULL)
		return NULL;

	/* Prefers the keeper's plain handle so VM retention does not pin the keeper. */
	if (file->f_keeper != NULL &&
	    file->f_keeper->ops != NULL &&
	    file->f_keeper->ops->plain != NULL) {
		plain = file->f_keeper->ops->plain(file->f_keeper);
		if (plain != NULL)
			return plain;
	}

	/* Uses the file itself when no keeper supplies a plain handle. */
	return file;
}

/*
 * Changes the size of a regular file through an open description, using the
 * description's truncate operation when provided or the inode path otherwise.
 */
int
file_truncate_limited_cred(
	struct file *file,
	off_t length,
	uint64_t limit,
	const struct ucred *cred,
	int *limit_exceeded)
{
	struct inode_truncate_request request;
	struct inode_truncate_result result;
	struct inode *inode;
	int error;

	/* Starts with no growth-limit violation reported. */
	if (limit_exceeded != NULL)
		*limit_exceeded = 0;

	/* Rejects a missing file, missing inode, or negative size. */
	if (file == NULL || file->f_inode == NULL || length < 0)
		return EINVAL;

	/* Rejects directories, non-regular files, active backing files, and read-only mounts. */
	inode = file->f_inode;
	if (inode->i_type == INODE_DIR)
		return EISDIR;
	if (inode->i_type != INODE_REG)
		return EINVAL;
	if ((inode->i_flags & (INODE_SWAPFILE | INODE_LOOPFILE)) != 0)
		return EBUSY;
	if (inode->i_mount != NULL &&
	    (inode->i_mount->m_flags & MOUNT_READ_ONLY) != 0)
		return EROFS;

	/* Delegates directly to the open description's truncate operation when present. */
	if (file->f_ops != NULL && file->f_ops->truncate != NULL) {
		kern_memset(&request, 0, sizeof(request));
		request.size = length;
		request.growth_limit = limit;
		request.credential = cred;
		request.content_change = 1U;

		kern_memset(&result, 0, sizeof(result));
		result.actual_size = inode->i_size;

		error = file->f_ops->truncate(file, &request, &result);
		if (limit_exceeded != NULL)
			*limit_exceeded = result.limit_exceeded;
		if (error != 0)
			return error;

		/* Succeeded: the description's truncate operation completed. */
		return 0;
	}

	/* Falls back to the inode's standard limited truncate path. */
	error = inode_truncate_limited_cred(inode,
					    length,
					    limit,
					    cred,
					    limit_exceeded);
	if (error != 0)
		return error;

	/* Succeeded: the inode truncate completed. */
	return 0;
}

/*
 * Works out the most open files a machine of that much memory may hold.
 *
 * One for every 64 KiB, not fewer than KERN_FILE_MAX and not more than
 * FILE_POOL_LIMIT_MAX.
 */
static size_t
file_pool_limit_for_memory(
	uint64_t physical_total)
{
	uint64_t limit;

	/* One description for every 64 KiB of memory. */
	limit = physical_total / FILE_POOL_BYTES_PER_FILE;

	/* Keeps it between the smallest table and the largest one. */
	if (limit < KERN_FILE_MAX)
		limit = KERN_FILE_MAX;
	if (limit > FILE_POOL_LIMIT_MAX)
		limit = FILE_POOL_LIMIT_MAX;

	/* Reports the limit. */
	return (size_t)limit;
}

/*
 * Brings the number the boot parameter file.limit= gives into the pool's
 * range: not below KERN_FILE_MAX, not above the limit the machine's memory
 * allows.  Reports the machine's limit when there is no parameter or it is
 * not a number; the parser has already checked that it is one.
 */
static size_t
file_pool_limit_given(
	size_t computed,
	const char *text,
	int *given)
{
	unsigned long long number;
	size_t index;

	*given = 0;

	/* Without the parameter the machine's memory decides. */
	if (text == NULL || text[0] == '\0')
		return computed;

	/* Reads the decimal number, which is short enough not to overflow. */
	number = 0;
	for (index = 0; text[index] != '\0'; index++) {
		if (text[index] < '0' || text[index] > '9' || index >= 9U)
			return computed;
		number = number * 10U + (unsigned)(text[index] - '0');
	}

	/* Keeps the number between the least table and the machine's limit. */
	*given = 1;
	if (number < KERN_FILE_MAX)
		return KERN_FILE_MAX;
	if (number > computed)
		return computed;
	return (size_t)number;
}

/*
 * Works out how many descriptions at the end of a pool are the superuser's.
 */
static unsigned
file_pool_reserve_for(
	unsigned slots)
{
	unsigned reserve;

	/* A thirty-second of the pool, but at least 32 of it. */
	reserve = slots / 32U;
	if (reserve < FILE_POOL_RESERVE_MIN)
		reserve = FILE_POOL_RESERVE_MIN;

	/* A very small pool keeps most of it for everyone. */
	if (reserve > slots / 4U)
		reserve = slots / 4U;

	/* Reports the count. */
	return reserve;
}

/*
 * Gives back every chunk of a pool that is no longer in use, and the table
 * of them.
 */
static void
file_pool_release_all(
	const struct file_pool_state *state)
{
	unsigned i;

	for (i = 0; i < state->chunk_count; i++)
		state->chunk_release(state->chunks[i].slots,
		    state->chunks[i].paddr);
	if (state->chunks != NULL)
		state->release(state->chunks);
}

/*
 * Prepares the pool to hold up to limit descriptions, taken in chunks.
 *
 * Only the table of the chunks is taken now, with alloc (it is cleared
 * here).  chunk_alloc gives a zeroed chunk of one page and the address its
 * page was taken at; chunk_release takes that page back.  A pool that holds
 * a description, or is taking a chunk, cannot be set up again.
 */
static int
file_pool_setup(
	size_t limit,
	void *(*alloc)(size_t),
	void (*release)(void *),
	void *(*chunk_alloc)(hal_physaddr_t *),
	void (*chunk_release)(void *, hal_physaddr_t))
{
	struct file_pool_state old;
	struct file_pool_chunk *chunks;
	unsigned long irq;
	unsigned chunk_max;

	/* Refuses what has no whole chunk, or no way to take memory. */
	if (alloc == NULL || release == NULL || chunk_alloc == NULL ||
	    chunk_release == NULL || limit < FILE_POOL_CHUNK ||
	    limit > FILE_POOL_LIMIT_MAX)
		return EINVAL;
	chunk_max = (unsigned)((limit + FILE_POOL_CHUNK - 1U) / FILE_POOL_CHUNK);

	/* Takes the table of the chunks; it starts zeroed. */
	chunks = alloc((size_t)chunk_max * sizeof(*chunks));
	if (chunks == NULL)
		return ENOMEM;
	kern_memset(chunks, 0, (size_t)chunk_max * sizeof(*chunks));

	irq = spin_lock_irqsave(&file_pool_lock);

	/* Replaces an earlier pool that holds nothing and is not growing. */
	if (file_pool.chunks != NULL &&
	    (file_pool.used != 0U || file_pool.growing != 0U)) {
		spin_unlock_irqrestore(&file_pool_lock, irq);
		release(chunks);
		return EBUSY;
	}
	old = file_pool;

	/* Starts empty. */
	kern_memset(&file_pool, 0, sizeof(file_pool));
	file_pool.chunks = chunks;
	file_pool.alloc = alloc;
	file_pool.release = release;
	file_pool.chunk_alloc = chunk_alloc;
	file_pool.chunk_release = chunk_release;
	file_pool.chunk_max = chunk_max;
	file_pool.limit = (unsigned)limit;
	file_pool.reserve = file_pool_reserve_for((unsigned)limit);

	spin_unlock_irqrestore(&file_pool_lock, irq);

	/* Gives back what the earlier pool held. */
	file_pool_release_all(&old);

	/* Succeeded. */
	return 0;
}

/*
 * Lets go of the pool's lock, and of the hold on preemption a taker that is
 * taking a chunk has.
 */
static void
file_pool_unlock(
	unsigned long irq,
	int preempt_off)
{
	spin_unlock_irqrestore(&file_pool_lock, irq);
	if (preempt_off)
		kern_preempt_enable();
}

/*
 * Takes a place of the pool and starts it with one reference.
 *
 * An unprivileged taker leaves the reserve alone.  The pool grows by one
 * chunk when it has no free place, taking the memory without the lock.
 * Reports NULL when the pool is full or has no memory to grow.
 *
 * Preemption is off from before a taker counts itself as growing until it
 * has registered the chunk.  Other takers wait for the chunk by looking
 * again; were the grower preempted on a CPU a higher priority waiter spins
 * on, the grower would never run again.  Taking the page (hal_pmem_alloc)
 * takes only a spin lock, so it does not sleep.
 */
static struct file *
file_pool_take(
	int privileged)
{
	struct file_pool_slot *slot;
	struct file_pool_slot *chunk;
	hal_physaddr_t paddr;
	unsigned long irq;
	unsigned i;
	int preempt_off;

	preempt_off = 0;
	irq = spin_lock_irqsave(&file_pool_lock);

	for (;;) {
		/* A pool that is not set up has nothing to give. */
		if (file_pool.used >= file_pool.limit ||
		    (!privileged &&
		    file_pool.used >= file_pool.limit - file_pool.reserve)) {
			file_pool_unlock(irq, preempt_off);
			return NULL;
		}

		/* Takes the first free place. */
		slot = file_pool.free_list;
		if (slot != NULL) {
			file_pool.free_list = slot->next_free;
			slot->next_free = NULL;
			slot->used = 1U;
			file_pool.used++;
			file_pool_unlock(irq, preempt_off);
			return &slot->file;
		}

		/*
		 * No place is free.  When every chunk the pool may have is
		 * taken or being taken, a chunk that is being taken will bring
		 * places in a moment, so this taker looks again; with none
		 * being taken the pool is full.
		 */
		if (file_pool.chunk_count + file_pool.growing >=
		    file_pool.chunk_max) {
			if (file_pool.growing == 0U) {
				file_pool_unlock(irq, preempt_off);
				return NULL;
			}
			file_pool_unlock(irq, preempt_off);
			preempt_off = 0;
			hal_atomic_relax();
			irq = spin_lock_irqsave(&file_pool_lock);
			continue;
		}

		/* Stops being preempted before counting as a grower. */
		if (!preempt_off) {
			spin_unlock_irqrestore(&file_pool_lock, irq);
			kern_preempt_disable();
			preempt_off = 1;
			irq = spin_lock_irqsave(&file_pool_lock);
			continue;
		}

		/* Grows by a chunk, taking the memory without the lock. */
		file_pool.growing++;
		spin_unlock_irqrestore(&file_pool_lock, irq);

		chunk = file_pool.chunk_alloc(&paddr);

		irq = spin_lock_irqsave(&file_pool_lock);
		file_pool.growing--;
		if (chunk == NULL) {
			/* Another taker may have brought places meanwhile. */
			if (file_pool.free_list != NULL)
				continue;
			file_pool_unlock(irq, preempt_off);
			return NULL;
		}

		/* Registers the chunk and puts its places on the free list. */
		file_pool.chunks[file_pool.chunk_count].slots = chunk;
		file_pool.chunks[file_pool.chunk_count].paddr = paddr;
		file_pool.chunk_count++;
		for (i = FILE_POOL_CHUNK; i > 0U; i--) {
			chunk[i - 1U].next_free = file_pool.free_list;
			file_pool.free_list = &chunk[i - 1U];
		}
	}
}

/*
 * Gives a place back to the pool.
 */
static void
file_pool_put(
	struct file *file)
{
	struct file_pool_slot *slot;
	unsigned long irq;

	/* The description is the first member of its place. */
	slot = (struct file_pool_slot *)file;

	irq = spin_lock_irqsave(&file_pool_lock);

	/* A place that is not taken has nothing to give back. */
	if (slot->used != 0U) {
		slot->used = 0U;
		slot->next_free = file_pool.free_list;
		file_pool.free_list = slot;
		file_pool.used--;
	}

	spin_unlock_irqrestore(&file_pool_lock, irq);
}

/*
 * Counts the places taken.
 */
static unsigned
file_pool_used(
	void)
{
	unsigned long irq;
	unsigned count;

	irq = spin_lock_irqsave(&file_pool_lock);
	count = file_pool.used;
	spin_unlock_irqrestore(&file_pool_lock, irq);

	/* Reports the count. */
	return count;
}

/*
 * Calls a function on every place that is taken.
 *
 * The function may give the place back.
 */
static void
file_pool_for_each_used(
	void (*visit)(struct file *))
{
	struct file_pool_slot *chunk;
	unsigned long irq;
	unsigned chunk_count;
	unsigned c;
	unsigned i;
	unsigned taken;

	irq = spin_lock_irqsave(&file_pool_lock);
	chunk_count = file_pool.chunk_count;
	spin_unlock_irqrestore(&file_pool_lock, irq);

	/* A chunk is never given back, so those counted stay in place. */
	for (c = 0; c < chunk_count; c++) {
		chunk = file_pool.chunks[c].slots;
		for (i = 0; i < FILE_POOL_CHUNK; i++) {
			irq = spin_lock_irqsave(&file_pool_lock);
			taken = chunk[i].used;
			spin_unlock_irqrestore(&file_pool_lock, irq);
			if (taken != 0U)
				visit(&chunk[i].file);
		}
	}
}

/*
 * Takes the table of the chunks, once.  Of two pages or more it comes from
 * the page allocator; a smaller one (a small limit) from the fixed kernel
 * heap, which is allowed for one allocation.
 */
static void *
file_pool_table_alloc(
	size_t size)
{
	return kern_calloc(1, size);
}

/*
 * Takes one page for a chunk, zeroed, straight from the page allocator, and
 * reports the physical address it was taken at.  The kernel heap is not
 * used: a chunk is never given back, and the fixed heap is small.
 * Reports NULL when there is no page.
 */
static void *
file_pool_chunk_alloc(
	hal_physaddr_t *paddr)
{
	void *chunk;

	/* Counts the page as pinned kernel memory and claims it above the floor of the kernel. */
	if (vm_phys_kernel_take(1U) != 0)
		return NULL;

	/* Takes a page. */
	if (hal_pmem_alloc(KERN_PAGE_SIZE, KERN_PAGE_SIZE, paddr) != HAL_OK) {
		vm_phys_kernel_cancel(1U);
		return NULL;
	}
	vm_phys_kernel_settle(1U);

	/* Addresses it in the kernel; a page that cannot be is given back. */
	chunk = hal_pmem_to_kernel(*paddr);
	if (chunk == NULL) {
		(void)hal_pmem_free(paddr, KERN_PAGE_SIZE);
		vm_phys_kernel_freed(1U);
		return NULL;
	}

	/* The page is not zeroed. */
	kern_memset(chunk, 0, KERN_PAGE_SIZE);
	return chunk;
}

/*
 * Gives the page of a chunk back.
 */
static void
file_pool_chunk_release(
	void *chunk,
	hal_physaddr_t paddr)
{
	(void)chunk;
	(void)hal_pmem_free(&paddr, KERN_PAGE_SIZE);
	vm_phys_kernel_freed(1U);
}

/*
 * Sets the file pool up for the machine's memory.
 *
 * Runs once, before the first description is taken.
 */
int
file_pool_init(
	void)
{
	struct kern_memstat memory;
	const struct kern_boot_parameters *parameters;
	const char *text;
	size_t limit;
	int given;
	int error;

	/* Runs once. */
	if (file_pool.chunks != NULL)
		return 0;

	/* Sizes the pool for the memory there is, or as file.limit= says. */
	kern_memstat(&memory);
	limit = file_pool_limit_for_memory(memory.physical_total);
	parameters = kern_boot_parameters_current();
	text = NULL;
	if (parameters != NULL)
		text = kern_boot_parameters_value(parameters,
		    KERN_BOOT_PARAMETER_FILE_LIMIT);
	limit = file_pool_limit_given(limit, text, &given);
	error = file_pool_setup(limit, file_pool_table_alloc, kern_free,
	    file_pool_chunk_alloc, file_pool_chunk_release);
	if (error != 0)
		return error;

	/* Reports how many files may be open. */
	kern_logf("kern: file table holds up to %u open files%s\n",
	    (unsigned)limit, given ? " (boot parameter)" : "");

	/* Succeeded. */
	return 0;
}

/* Closes one open file of the pool. */
static void
file_pool_close_one(
	struct file *file)
{
	(void)file_close(file);
}

/*
 * Closes every open file in the pool.
 */
void
file_pool_reset(
	void)
{
	file_pool_for_each_used(file_pool_close_one);
}

/*
 * Counts the open files in the pool.
 */
unsigned
file_count(
	void)
{
	/* Reports the live file count. */
	return file_pool_used();
}

/*
 * Takes a zeroed file from the pool with one reference.
 *
 * The superuser and the kernel may take the pool's last places; anyone
 * else may not.
 */
static struct file *
file_alloc_as(
	int privileged)
{
	struct file *file;

	/* Takes a place and starts it with one reference. */
	file = file_pool_take(privileged);
	if (file == NULL)
		return NULL;
	kern_memset(file, 0, sizeof(*file));
	file->f_inner = NULL;
	file->f_keeper = NULL;
	refcount_init(&file->f_refs, 1);
	file->f_serial = atomic_u64_fetch_add_relaxed(&file_serial_last, 1U) +
	    1U;
	(void)mutex_init(&file->f_lock, LOCK_RANK_FILE, "open file");

	/* Reports the new file. */
	return file;
}

/* Takes a file as a user process does. */
static struct file *
file_alloc(
	void)
{
	return file_alloc_as(0);
}

/* Takes a file as the superuser or the kernel does. */
static struct file *
file_alloc_privileged(
	void)
{
	return file_alloc_as(1);
}

/*
 * Takes a description for a taker that is or is not privileged.  A full
 * pool first asks the page cache to give back idle handles.
 */
static struct file *
file_alloc_giving_back(
	int privileged)
{
	return file_alloc_retry(privileged ? file_alloc_privileged :
	    file_alloc, vm_object_cache_evict_one, FILE_ALLOC_EVICT_LIMIT);
}

/*
 * Tells whether a credential may take the pool's last places.
 *
 * Without one, the credential of the calling thread decides; without a
 * calling process the kernel itself is asking.
 */
static int
file_alloc_privileged_for(
	const struct ucred *cred)
{
	if (cred == NULL)
		cred = cred_current();
	if (cred == NULL)
		return 1;
	return cred_is_superuser(cred);
}

/* Returns a file to the pool. */
static void
file_free(
	struct file *file)
{
	/* Empties the description and gives its place back. */
	kern_memset(file, 0, sizeof(*file));
	file_pool_put(file);
}

/*
 * Sets a newly opened file's error cursors to the failures already told to
 * some open file description.  Runs after f_ops->open so stacking filesystems
 * that redirect f_vm_inode to an underlying inode initialize from that inode.
 */
static void
file_init_error_cursors(
	struct file *file)
{
	struct inode *inode;
	uint64_t seen;

	/* Leaves zero cursors when the failure ledger is not linked in. */
	if (io_error_open == NULL)
		return;

	/* Leaves zero cursors for a file with no backing inode. */
	inode = file_vm_inode(file);
	if (inode == NULL)
		return;

	/* Skips file write-back failures another description has already reported. */
	seen = io_error_open(&inode->i_write_error);
	atomic_u64_store_release(&file->f_write_error_cursor, seen);

	/* Skips mount metadata failures another description has already reported. */
	if (inode->i_mount != NULL) {
		seen = io_error_open(&inode->i_mount->m_metadata_error);
		atomic_u64_store_release(&file->f_metadata_error_cursor, seen);
	}
}

/* Tests whether an operation carries its own offset. */
static int
file_io_is_positional(
	enum file_io_kind kind)
{
	if (kind == FILE_IO_PREAD)
		return 1;
	if (kind == FILE_IO_PWRITE)
		return 1;
	return 0;
}

/* Tests whether an operation writes. */
static int
file_io_is_write(
	enum file_io_kind kind)
{
	if (kind == FILE_IO_WRITE)
		return 1;
	if (kind == FILE_IO_PWRITE)
		return 1;
	return 0;
}

/* Tests whether a write's range spans few enough pages to be delayed. */
static int
file_io_delayed_fits(
	struct file_io *io,
	off_t offset,
	size_t length)
{
	uint64_t first;
	uint64_t end;
	unsigned limit;

	/* A range before the file's start is not delayed. */
	if (offset < 0)
		return 0;

	/* Nor is an empty range. */
	if (length == 0)
		return 0;

	/* Asks the object how many pages a delayed write may take on it. */
	limit = VM_OBJECT_DELAYED_PAGES;
	if (vm_object_delayed_pages != NULL)
		limit = vm_object_delayed_pages(io->writeback_object);
	if (limit == 0)
		return 0;

	/* Nor a range longer than the delayed pages could hold at all. */
	if (length > (size_t)limit * KERN_PAGE_SIZE)
		return 0;

	/* Counts the pages from the one the range starts in to the one it ends in. */
	first = (uint64_t)offset / KERN_PAGE_SIZE;
	end = ((uint64_t)offset + length + KERN_PAGE_SIZE - 1U) / KERN_PAGE_SIZE;

	/* Reports whether the delayed pages can hold them. */
	if (end - first > limit)
		return 0;
	return 1;
}

/*
 * Tops a write's ticket up for the pages its delayed write takes.
 *
 * Reports 0 with the ticket covering every page of the range, ENOSPC when
 * the device holds too much dirty data now and the caller may wait for
 * room (only until a wait has failed once in this transfer), and EAGAIN
 * when the write has to go through the file instead.  bytes receives what
 * the pages need.
 */
static int
file_io_delayed_credit(
	struct file_io *io,
	off_t offset,
	size_t length,
	uint64_t *bytes)
{
	uint64_t first;
	uint64_t end;
	int error;

	/* Counts the bytes of the pages from the one the range starts in to the one it ends in. */
	first = (uint64_t)offset / KERN_PAGE_SIZE;
	end = ((uint64_t)offset + length + KERN_PAGE_SIZE - 1U) / KERN_PAGE_SIZE;
	*bytes = (end - first) * KERN_PAGE_SIZE;

	/* A ticket that already covers them needs nothing more. */
	if (io->writeback_ticket.reserved >= *bytes)
		return 0;

	/* Without the means to top it up, the write goes through the file. */
	if (writeback_ticket_fill == NULL || writeback_ticket_wait == NULL)
		return EAGAIN;

	/* Tops the ticket up without waiting. */
	error = writeback_ticket_fill(&io->writeback_ticket, *bytes);
	if (error == 0)
		return 0;

	/* A full device is waited for, unless a wait already failed in this transfer. */
	if (error == ENOSPC && !io->writeback_wait_failed)
		return ENOSPC;

	/* Any other refusal sends the write through the file. */
	return EAGAIN;
}

/*
 * Reports whether a delayed write may have the file system allocate the
 * blocks it needs: the page cache writes the file's data itself, and the
 * file system maps it.
 */
static int
file_io_delayed_allocatable(
	struct file_io *io)
{
	struct inode *inode;
	int page_io;

	/* Without the page cache's own I/O nothing is allocated for a delayed write. */
	if (vm_object_page_io == NULL || io->writeback_object == NULL)
		return 0;
	page_io = vm_object_page_io(io->writeback_object);
	if (!page_io)
		return 0;

	/* The content inode's file system has to map its data. */
	inode = io->content_inode;
	if (inode == NULL || inode->i_op == NULL || inode->i_op->data_map == NULL)
		return 0;

	/* Succeeded: the file system can allocate for the write. */
	return 1;
}

/*
 * Has the file system allocate the holes of a delayed write's range and
 * grow the file to its end, run by run (the inode's data_map with
 * INODE_DATA_ALLOCATE).
 *
 * Reports the bytes from offset the runs cover, which may be fewer than
 * asked when the file system stops part way, or the first run's error
 * (-EOPNOTSUPP when the file system does not allocate for the page cache).
 * The caller holds the inode's I/O lock and the write's content
 * transaction.
 */
static ssize_t
file_io_delayed_allocate(
	struct file_io *io,
	off_t offset,
	size_t length)
{
	struct inode_data_extent extent;
	struct inode *inode;
	size_t done;
	int error;

	/* Allocates run by run from offset. */
	inode = io->content_inode;
	done = 0;
	error = 0;
	while (done < length) {
		/* Allocates and maps the run that starts where the last one ended. */
		error = inode->i_op->data_map(inode, offset + (off_t)done,
		    (uint64_t)(length - done), INODE_DATA_ALLOCATE, &io->context,
		    &extent);
		if (error != 0)
			break;

		/* Refuses a run that is not where it was asked for, or covers nothing. */
		if (extent.offset != offset + (off_t)done ||
		    extent.length == 0 ||
		    extent.length > (uint64_t)(length - done)) {
			error = EIO;
			break;
		}

		done += (size_t)extent.length;
	}

	/* Reports the first run's error. */
	if (done == 0 && error != 0)
		return -error;

	/* Succeeded: the runs cover these bytes. */
	return (ssize_t)done;
}

/*
 * Cuts a file back to its end before a write that allocated blocks and
 * then wrote nothing, so that no allocated block the write never filled
 * lies inside the file.  The caller holds the inode's I/O lock and no
 * transaction of the file.
 */
static void
file_io_allocation_undo(
	struct file_io *io,
	off_t old_size)
{
	struct inode *inode;
	int error;

	/*
	 * Cuts the file back, whatever its size in memory says (a failed
	 * resize has put the old size back already, but the file system
	 * recorded the grown one); a failure is the mount's to report.
	 */
	inode = io->content_inode;
	if (inode == NULL || inode->i_op == NULL || inode->i_op->truncate == NULL)
		return;
	error = inode->i_op->truncate(inode, old_size);
	if (error != 0) {
		kern_logf("file: a write that failed after allocating could not cut its file back (error %d)\n",
		    error);

		/*
		 * The file ends where it did all the same, so that no block the
		 * write never filled lies inside it.
		 */
		if (inode->i_size > old_size)
			inode->i_size = old_size;
	}
}

/*
 * Ends a file, in memory, at the end of a write that stopped short of what it
 * had allocated, or at its old end when that is farther.
 *
 * Returns 1, with that end in old_size, when the file is now shorter and its
 * blocks are to be cut back; 0 when the file has the right end already.
 */
static int
file_io_allocation_short(
	struct file_io *io,
	off_t *old_size,
	off_t end)
{
	struct inode *inode;

	/* What was there before the write stays. */
	if (end > *old_size)
		*old_size = end;

	/* A file that does not go past it is as it should be. */
	inode = io->content_inode;
	if (inode->i_size <= *old_size)
		return 0;

	inode->i_size = *old_size;

	/* Succeeded: the caller cuts the blocks once its transactions end. */
	return 1;
}

/*
 * Clears set-user-ID/set-group-ID before the first externally requested
 * regular-file backend mutation of a transfer.
 *
 * The caller holds the inode's I/O lock and the content transaction, so
 * exec cannot observe new bytes with stale privilege metadata.  A failure
 * leaves the file untouched; the clearing happens once per transfer.
 */
static int
file_io_setid_prepare(
	struct file_io *io,
	size_t length)
{
	struct file *file;
	int error;

	/* Only a write of bytes clears anything. */
	file = io->file;
	if (length == 0)
		return 0;
	if (!file_io_is_write(io->kind))
		return 0;

	/* Only of a regular file seen as itself, once per transfer. */
	if (file->f_inode == NULL || file->f_inode->i_type != INODE_REG)
		return 0;
	if (io->setid_prepared)
		return 0;
	if (file->f_inode != file_vm_inode(file))
		return 0;

	/*
	 * Clears for the writer's credential, or, for a write-back of the page
	 * cache, for the stores through mappings no mode change accepted.
	 */
	if (io->credential != NULL) {
		error = vfs_clear_setid_on_write(file->f_inode, io->credential);
	} else if ((io->internal_flags & FILE_IO_CONTENT_CHANGE) != 0) {
		error = vfs_clear_setid_on_writeback(file->f_inode);
	} else {
		/* A write on nobody's behalf without a change of content clears nothing. */
		return 0;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	io->setid_prepared = 1;
	return 0;
}

/* Tests whether the VM object resize protocol is linked in. */
static int
file_vm_resize_available(
	void)
{
	if (vm_object_inode_io_wait == NULL)
		return 0;
	if (vm_object_inode_resize_active == NULL)
		return 0;
	if (vm_object_write_hold == NULL)
		return 0;
	if (vm_object_write_hold_wait == NULL)
		return 0;
	if (vm_object_write_hold_end == NULL)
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

/* Tests whether the VM object content protocol is linked in. */
static int
file_vm_content_available(
	void)
{
	if (!file_vm_resize_available())
		return 0;
	if (vm_object_content_begin == NULL)
		return 0;
	if (vm_object_content_prepare == NULL)
		return 0;
	if (vm_object_content_commit == NULL)
		return 0;
	if (vm_object_content_abort == NULL)
		return 0;
	if (vm_object_content_read_begin == NULL)
		return 0;
	if (vm_object_content_read_end == NULL)
		return 0;
	return 1;
}

/* Takes a regular file's I/O lock outside any EOF transaction. */
static int
file_regular_io_lock(
	struct inode *inode,
	unsigned internal_flags)
{
	int error;

	/*
	 * Take i_io only after an older EOF transaction has left its
	 * publication gate, then recheck the gate to close the wait/lock
	 * race.
	 */
	if ((internal_flags & FILE_IO_VM_OBJECT) != 0 ||
	    !file_vm_resize_available()) {
		mutex_lock(&inode->i_io_lock);
		return 0;
	}

	for (;;) {
		error = vm_object_inode_io_wait(inode);
		if (error != 0)
			return error;
		if (file_regular_io_lock_checkpoint != NULL)
			file_regular_io_lock_checkpoint(inode);
		mutex_lock(&inode->i_io_lock);
		if (!vm_object_inode_resize_active(inode))
			return 0;
		mutex_unlock(&inode->i_io_lock);
	}
}

/* Retakes the visible and, for a stacked write, the content inode I/O locks. */
static int
file_io_regular_locks_reacquire(
	struct file_io *io)
{
	/*
	 * Stacked writes use visible -> final ordering.  If final is busy,
	 * drop the visible mutex before waiting and retry, so a direct lower
	 * alias never forms a final -> visible cycle.  held_visible_gate,
	 * when present, reserves the visible domain while its mutex is
	 * temporarily dropped.
	 */
	for (;;) {
		/*
		 * The caller either just drained an older gate or owns the
		 * gate being prepared.  Take the mutex directly, then let the
		 * surrounding retry revalidate publication state.
		 */
		mutex_lock(&io->file->f_inode->i_io_lock);
		io->held_inode_io = 1;
		if (!io->require_content_inode_io)
			return 0;
		if (mutex_trylock(&io->content_inode->i_io_lock)) {
			io->held_content_inode_io = 1;
			return 0;
		}

		mutex_unlock(&io->file->f_inode->i_io_lock);
		io->held_inode_io = 0;

		/*
		 * Drain the current lower owner without retaining visible.
		 * Do not use vm_object_inode_io_wait here: this may be our own
		 * published CONTENT gate while prepare temporarily released
		 * the two mutexes.
		 */
		mutex_lock(&io->content_inode->i_io_lock);
		mutex_unlock(&io->content_inode->i_io_lock);
	}
}

/*
 * Drops the inode I/O locks, waits until the content inode has no
 * transaction and no reader, and takes the locks again.  A write that has
 * written a part of its bytes holds everybody else off meanwhile, so that
 * nobody comes between its chunks.  Returns zero or an errno.
 */
static int
file_io_wait_for_readers(
	struct file_io *io)
{
	int held;
	int error;
	int lock_error;

	/* Raises the hold under the I/O lock, once bytes are written. */
	held = 0;
	if (io->transferred != 0) {
		vm_object_write_hold(io->content_inode);
		held = 1;
	}

	/* Waits with the locks dropped; its own hold does not keep the write. */
	file_io_regular_locks_drop(io);
	if (held != 0)
		error = vm_object_write_hold_wait(io->content_inode);
	else
		error = vm_object_inode_io_wait(io->content_inode);

	/* Takes the locks back before the others are let go. */
	lock_error = file_io_regular_locks_reacquire(io);
	if (held != 0)
		vm_object_write_hold_end(io->content_inode);
	if (lock_error != 0)
		return EINTR;
	if (error != 0)
		return error;

	/* Succeeded: the write may go on to its next chunk. */
	return 0;
}

/* Drops the inode I/O locks a transaction holds. */
static void
file_io_regular_locks_drop(
	struct file_io *io)
{
	if (io->held_content_inode_io) {
		mutex_unlock(&io->content_inode->i_io_lock);
		io->held_content_inode_io = 0;
	}

	if (io->held_inode_io) {
		mutex_unlock(&io->file->f_inode->i_io_lock);
		io->held_inode_io = 0;
	}
}

/* Runs one complete transfer as a single transaction. */
static ssize_t
file_io_once(
	struct file *file,
	enum file_io_kind kind,
	void *buffer,
	size_t length,
	off_t offset,
	unsigned internal_flags)
{
	struct file_io io;
	ssize_t result;
	int error;

	/* Opens the transfer. */
	error = file_io_begin(file, kind, offset, internal_flags, &io);
	if (error != 0)
		return -error;

	/* Runs it and closes it, whatever it reported. */
	result = file_io_transfer(&io, buffer, length);
	result = file_io_complete(&io, result);

	/* Reports the transferred count, or the negated error. */
	return result;
}

/* Copies and validates the fixed-width formatter request. */
static int
file_format_ioctl(
	struct file *file,
	uintptr_t argument)
{
	struct kern_file_format_reserve request;
	int error;

	/* Copies the complete request before making any reservation. */
	error = copyin(argument, &request, sizeof(request));
	if (error != 0)
		return error;

	/* Rejects unsupported versions and nonzero extension fields. */
	if (request.version != KERN_FILE_FORMAT_VERSION ||
	    request.struct_size != sizeof(request) ||
	    request.reserved[0] != 0 || request.reserved[1] != 0)
		return EINVAL;

	/* Reserves the opened object using its expected byte count. */

	/* Reports the failure. */
	error = file_format_reserve(file, request.size_bytes);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies out how many bytes a read of a regular file could take: the size
 * less the offset, nothing when the offset is at or past the end, and
 * INT32_MAX at most because the count is an int.
 */
static int
file_nread_ioctl(
	struct file *file,
	uintptr_t argument)
{
	off_t offset;
	off_t remaining;
	off_t size;
	int count;
	int error;

	/* Uses the inner backing file for position and size when present. */
	if (file->f_inner != NULL)
		file = file->f_inner;
	if (file->f_inode == NULL)
		return EINVAL;

	/* Reads the offset and the size together, as a seek does, so a seek cannot split them. */
	mutex_lock(&file->f_lock);

	offset = file->f_offset;
	size = file->f_inode->i_size;

	mutex_unlock(&file->f_lock);

	/* Works out what is left after the offset. */
	remaining = 0;
	if (size > offset)
		remaining = size - offset;
	if (remaining > INT32_MAX)
		remaining = INT32_MAX;
	count = (int)remaining;

	/* Hands the count to the caller. */
	error = copyout(&count, argument, sizeof(count));
	if (error != 0)
		return error;

	/* Succeeded: the count was copied out. */
	return 0;
}

/* Records complete, ordered FAT data extents without admitting holes. */
static int
file_format_collect_extent(
	uint64_t file_block,
	uint64_t disk_block,
	uint32_t count,
	void *argument)
{
	struct file_format_extents *collection;
	struct backing_claim_extent *entry;
	uint32_t per_block;

	/* Checks the exact logical coverage before counting another extent. */
	collection = argument;
	if (count == 0 || file_block != collection->next_block ||
	    file_block > collection->blocks ||
	    count > collection->blocks - file_block)
		return EIO;

	/*
	 * The walk reports 512-byte sectors; a claim names the disk's own
	 * blocks, so on a disk of larger blocks the extent has to lie on them.
	 */
	per_block = collection->disk->d_block_size / DISK_SECTOR_SIZE;
	if (disk_block % per_block != 0U || count % per_block != 0U)
		return EIO;

	/* Bounds the allocation count independently of file size. */
	if (collection->count == UINT32_MAX)
		return E2BIG;

	/* Fills the array on the second traversal only. */
	if (collection->entries != NULL) {
		if (collection->count >= collection->capacity)
			return EAGAIN;
		entry = &collection->entries[collection->count];
		entry->disk = collection->disk;
		entry->block = disk_block / per_block;
		entry->block_count = count / per_block;
	}

	/* Advances the expected contiguous logical position. */
	collection->count++;
	collection->next_block += count;
	return 0;
}

/* Publishes the exact physical extents protected by the prepared claim. */
static int
file_format_finalize(
	struct file *file,
	struct backing_claim *claim,
	uint64_t size)
{
	struct file_format_extents collection;
	int error;

	/* Counts complete extents while the preparing claim prevents mutation. */
	kern_memset(&collection, 0, sizeof(collection));
	collection.disk = file->f_inode->i_mount->m_disk;
	collection.blocks = size / 512U;
	error = file_backing_extents(file, file_format_collect_extent, &collection);
	if (error != 0)
		return error;

	/* Requires the complete preallocated file rather than a sparse prefix. */
	if (collection.count == 0 || collection.next_block != collection.blocks)
		return EIO;

	/* Allocates the bounded physical extent array. */
	collection.entries = kern_calloc(
		collection.count,
		sizeof(*collection.entries));
	if (collection.entries == NULL)
		return ENOMEM;

	/* Resolves the same coverage for canonical-range publication. */
	collection.capacity = collection.count;
	collection.count = 0;
	collection.next_block = 0;
	error = file_backing_extents(file, file_format_collect_extent, &collection);
	if (error == 0 && collection.next_block != collection.blocks)
		error = EIO;

	/* Checks overlap with existing claims before making the extents active. */
	if (error == 0) {
		error = backing_claim_finalize_file(
			claim,
			file,
			collection.entries,
			collection.count);
	}

	/* Releases temporary extent storage on every outcome. */
	kern_free(collection.entries);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Validates and publishes one lease while descriptor and inode I/O are held. */
static int
file_format_reserve_locked(
	struct file *file,
	uint64_t size)
{
	struct inode *inode;
	struct mount *mountp;
	struct backing_claim *claim;
	int unsupported;
	int fat;
	int flags;
	int error;

	/* Requires an explicit non-symlink, read/write description. */
	flags = file_status_flags_get(file);
	if ((flags & O_ACCMODE) != O_RDWR)
		return EBADF;

	/* Rejects append and truncation descriptions before claiming the file. */
	if ((flags & O_NOFOLLOW) == 0 ||
	    (flags & (O_APPEND | O_TRUNC)) != 0)
		return EINVAL;

	/* Requires canonical physical backing and an extent provider. */
	inode = file->f_inode;
	mountp = inode->i_mount;
	fat = 0;
	if (mountp != NULL)
		fat = fat_is_filesystem_type(mountp->m_type);
	if (mountp == NULL || mountp->m_type == NULL ||
	    mountp->m_type->file_extents == NULL ||
	    (mountp->m_type->file_backing_identity == NULL && !fat) ||
	    mountp->m_disk == NULL || file_vm_inode(file) != inode)
		return EOPNOTSUPP;

	/*
	 * Requires a disk whose blocks are whole sectors, the unit the
	 * filesystems' extent walk reports.
	 */
	unsupported = disk_sector_supported(mountp->m_disk);
	if (unsupported != 0)
		return EOPNOTSUPP;

	/* Refuses read-only media and mounts even for a previously writable FD. */
	if ((mountp->m_flags & MOUNT_READ_ONLY) != 0 ||
	    (mountp->m_disk->d_flags & DISK_READ_ONLY) != 0)
		return EROFS;

	/* Refuses active backing objects and a second reservation on this FD. */
	if (file->f_format_claim != NULL || file->f_backing_claim != NULL ||
	    (inode->i_flags & (INODE_ROOT | INODE_DEAD |
	    INODE_SWAPFILE | INODE_LOOPFILE)) != 0)
		return EBUSY;

	/* Requires complete blocks of the disk at exactly the caller's existing size. */
	if (size == 0)
		return EINVAL;
	if (size > (uint64_t)OFF_T_MAX)
		return EINVAL;
	if (size % mountp->m_disk->d_block_size != 0)
		return EINVAL;

	/* Refuses changed identity metadata before any formatting write. */
	if (inode->i_size < 0 || (uint64_t)inode->i_size != size)
		return ESTALE;

	/* Requires VM admission support rather than granting an incomplete lease. */
	if (vm_object_backing_busy == NULL)
		return EOPNOTSUPP;

	/* Excludes competing I/O, raw aliases, and swap or loop activation. */
	error = backing_claim_prepare_inode(inode, BACKING_CLAIM_FORMAT, &claim);
	if (error != 0)
		return error;

	/* Rejects published shared mappings and retained dirty cache aliases. */
	error = vm_object_backing_busy(claim);
	if (error != 0) {
		backing_claim_release(claim);
		return error;
	}

	/* Freezes the exact physical extent set while the claim still prepares. */
	error = file_format_finalize(file, claim, size);
	if (error != 0) {
		backing_claim_release(claim);
		return error;
	}

	/* Revalidates the caller's size before publishing owner write capability. */
	if (inode->i_size < 0 || (uint64_t)inode->i_size != size) {
		backing_claim_release(claim);
		return ESTALE;
	}

	/* Refuses an inode removed before its canonical claim was acquired. */
	if ((inode->i_flags & INODE_DEAD) != 0) {
		backing_claim_release(claim);
		return ESTALE;
	}

	/* Publishes a lease whose lifetime follows the open file description. */
	file->f_format_size = size;
	file->f_format_claim = claim;
	return 0;
}

/* Drains only backend/open-file state while the description lock is held. */
static int
file_fsync_backend_locked(
	struct file *file)
{
	int error;

	/* Preserves explicit directory durability capability and backend behavior. */
	if (file->f_ops != NULL && file->f_ops->fsync != NULL)
		error = file->f_ops->fsync(file);
	else if (file->f_inode != NULL && file->f_inode->i_type == INODE_DIR)
		error = EOPNOTSUPP;
	else if (file->f_inode != NULL)
		error = inode_sync(file->f_inode);
	else
		error = 0;

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Prepares optional delayed ownership only for an ordinary direct-content write. */
static void
file_io_writeback_prepare(
	struct file_io *io,
	int flags)
{
	struct file *file;
	int error;

	/* Requires complete modules and excludes every mandatory-through operation. */
	file = io->file;
	if (!file_io_is_write(io->kind) || io->internal_flags != 0 ||
	    io->content_inode == NULL || io->content_inode != file->f_inode ||
	    (flags & (O_APPEND | O_SYNC | O_DSYNC)) != 0 ||
	    file->f_format_claim != NULL || file->f_backing_claim != NULL ||
	    writeback_mount_admit == NULL || writeback_ticket_release == NULL ||
	    vm_object_writeback_prepare == NULL || vm_object_writeback_release == NULL ||
	    vm_object_content_prepare_delayed == NULL)
		return;
	error = writeback_mount_admit(file->f_inode->i_mount, &io->writeback_ticket);
	if (error != 0)
		return;
	error = vm_object_writeback_prepare(file, &io->writeback_object);
	if (error != 0)
		writeback_ticket_release(&io->writeback_ticket);
}

/* Selects an existing cache while shared leases exclude content replacement. */
static void
file_io_cache_read_prepare(
	struct file_io *io)
{
	struct file *file;
	int error;

	/* Leaves internal and claimed backend operations on their serialized path. */
	file = io->file;
	if (file_io_is_write(io->kind) || io->internal_flags != 0 ||
	    io->content_inode == NULL || file->f_backing_claim != NULL ||
	    file->f_format_claim != NULL || vm_object_cache_pin == NULL ||
	    vm_object_cache_unpin == NULL || vm_object_read_coherent == NULL ||
	    vm_object_cache_published == NULL ||
	    vm_object_content_read_begin == NULL || vm_object_content_read_end == NULL)
		return;

	/* Protects stacked identity before taking the final inode's shared lease. */
	if (io->content_inode != file->f_inode) {
		error = vm_object_content_read_begin(file->f_inode);
		if (error != 0)
			return;
		io->held_visible_gate = 1;
	}

	error = vm_object_content_read_begin(io->content_inode);
	if (error == 0) {
		error = vm_object_cache_pin(io->content_inode, &io->read_object);
		if (error == 0) {
			io->held_content_read = 1;
			io->coherent_read = 1;
			return;
		}

		vm_object_content_read_end(io->content_inode);
	}

	/* Releases our gates before falling back to any blocking inode acquisition. */
	if (io->held_visible_gate) {
		vm_object_content_read_end(file->f_inode);
		io->held_visible_gate = 0;
	}
}

/* Returns optional ownership only after the caller has released every I/O lease. */
static void
file_io_resources_release(
	struct file_io *io)
{
	/* Drops the read identity only after the outer transaction releases its locks. */
	if (io->read_object != NULL) {
		vm_object_cache_unpin(io->read_object);
		io->read_object = NULL;
	}

	/* Ends VM ownership while the live ticket still protects its physical budget. */
	if (io->writeback_object != NULL) {
		vm_object_writeback_release(io->writeback_object);
		io->writeback_object = NULL;
	}

	if (io->writeback_ticket.budget != NULL) {
		if (writeback_pressure != NULL)
			writeback_pressure(io->writeback_ticket.budget);
		writeback_ticket_release(&io->writeback_ticket);
	}

	/* Balances priority on successful completion and every failed begin path. */
	if (io->readahead_demand) {
		readahead_demand_end();
		io->readahead_demand = 0;
	}
}

/* Resets under the description lock, or under exclusive final-reference ownership. */
static void
file_readahead_reset_owned(
	struct file *file)
{
	/* Cancels identities before final pool reuse without waiting for running I/O. */
	if (readahead_reset != NULL)
		readahead_reset(&file->f_readahead);
	if (readahead_cancel != NULL)
		readahead_cancel(file);
}

/* Predicts after demand completion without allowing a prior seek/close to restart work. */
static void
file_readahead_completed(
	struct file *file,
	struct inode *inode,
	off_t start,
	ssize_t result,
	off_t eof,
	uint64_t generation,
	uint64_t useful)
{
	struct readahead_request request;
	struct cache_memory_stats memory;
	uint64_t previous;
	int pressure;
	int error;

	/* Keeps optional services absent from reduced kernels semantically harmless. */
	if (readahead_observe == NULL || readahead_submit == NULL)
		return;
	pressure = 0;
	if (cache_memory_get_stats != NULL) {
		cache_memory_get_stats(&memory);
		pressure = memory.resizing || memory.free_bytes <= memory.reserve_bytes ||
		    memory.resident_bytes >= memory.target_bytes;
	}

	/* Skips contended optional state without waiting behind a newer transaction. */
	if (!mutex_trylock(&file->f_lock))
		return;

	/* Rejects an observation invalidated after its transaction began. */
	if (file->f_readahead.generation != generation) {
		mutex_unlock(&file->f_lock);
		return;
	}

	if (result <= 0 || start < 0 || eof < 0) {
		file_readahead_reset_owned(file);
		mutex_unlock(&file->f_lock);
		return;
	}

	/*
	 * Short reads of a file the page cache reads straight into its pages
	 * (opened on the inode it caches, unclaimed, of a file system that maps
	 * its data) take the wider window.
	 */
	file->f_readahead.page_io = 0;
	if (inode != NULL && inode->i_op != NULL && inode->i_op->data_map != NULL &&
	    file->f_inode == inode && file->f_backing_claim == NULL &&
	    file->f_format_claim == NULL && (size_t)result < READAHEAD_PAGE_READ_MAX)
		file->f_readahead.page_io = 1;

	previous = file->f_readahead.generation;
	error = readahead_observe(&file->f_readahead, (uint64_t)start,
	    (size_t)result, (uint64_t)eof, useful, pressure, &request);
	if (file->f_readahead.generation != previous && readahead_cancel != NULL)
		readahead_cancel(file);

	mutex_unlock(&file->f_lock);

	/* Queue refusal never changes the already completed demand result. */
	if (error == 0 && request.length != 0)
		(void)readahead_submit(file, inode, &request);
}

/*
 * One firmware file open for reading.
 *
 * The open description and the content lease are held together, so the
 * size fixed at the open and the bytes read afterwards belong to one file.
 * The lease is begun in place inside this structure and never moved.
 */
struct kern_firmware_file {
	struct file *file;
	struct file_content_lease lease;
	uint64_t size;
};

/*
 * Opens a file of the root file system for reading and fixes its size.
 *
 * The open is made through a working directory of its own, rooted at the
 * mounted root: the kernel's own working directory is bound to the root
 * only late in the boot, and a driver may ask as soon as the root is
 * mounted.  A root that is not mounted yet is ENOENT, as a missing file is.
 */
int
kern_firmware_file_open(
	const char *path,
	unsigned flags,
	struct kern_firmware_file **result,
	uint64_t *size)
{
	struct kern_firmware_file *handle;
	struct cwdinfo context;
	struct path root_path;
	struct mount *root;
	int open_flags;
	int close_error;
	int error;

	/* Refuses missing arguments, and leaves the outputs empty from here on. */
	if (path == NULL || result == NULL || size == NULL)
		return EINVAL;
	*result = NULL;
	*size = 0U;

	/* Accepts only the one option this open knows. */
	if ((flags & ~KERN_FIRMWARE_FILE_NOFOLLOW) != 0U)
		return EINVAL;

	/* Accepts only an absolute path, which names a file of the root. */
	if (path[0] != '/')
		return EINVAL;

	/* Translates the option into the flags of an ordinary open. */
	open_flags = O_RDONLY;
	if ((flags & KERN_FIRMWARE_FILE_NOFOLLOW) != 0U)
		open_flags |= O_NOFOLLOW;

	/* Takes a reference to the live root, which may not be mounted yet. */
	root = mount_root_get_ref();
	if (root == NULL)
		return ENOENT;

	/* Roots a working directory of the open's own at the mounted root. */
	path_init(&root_path);
	path_set(&root_path, root, root->m_root);
	error = cwdinfo_init(&context, &root_path);
	path_release(&root_path);
	mount_release(root);
	if (error != 0)
		return error;

	/* Allocates the handle before the file is opened, so a failure has nothing to undo. */
	handle = kern_malloc(sizeof(*handle));
	if (handle == NULL) {
		cwdinfo_destroy(&context);
		return ENOMEM;
	}
	kern_memset(handle, 0, sizeof(*handle));

	/* Opens the file with the credential of the calling thread. */
	error = file_openat(&context, path, open_flags, 0, &handle->file);
	cwdinfo_destroy(&context);
	if (error != 0) {
		kern_free(handle);
		return error;
	}

	/* Takes the content lease that fixes the size every read sees. */
	error = file_content_lease_begin(handle->file, &handle->lease);
	if (error != 0) {
		close_error = file_close(handle->file);
		(void)close_error;
		kern_free(handle);
		return error;
	}

	/* A lease never reports a negative size; refuses one that does. */
	if (handle->lease.size < 0) {
		file_content_lease_end(&handle->lease);
		close_error = file_close(handle->file);
		(void)close_error;
		kern_free(handle);
		return EIO;
	}

	/* Hands the open handle and the fixed size to the caller. */
	handle->size = (uint64_t)handle->lease.size;
	*result = handle;
	*size = handle->size;

	/* Succeeded: the caller owns the handle until it closes it. */
	return 0;
}

/*
 * Reads part of an open firmware file, never beyond the size fixed at the open.
 */
ssize_t
kern_firmware_file_pread(
	struct kern_firmware_file *file,
	void *buffer,
	size_t length,
	uint64_t offset)
{
	uint64_t remaining;
	ssize_t count;

	/* Refuses a missing handle or buffer. */
	if (file == NULL || buffer == NULL)
		return -EINVAL;

	/* A position at or after the end of the file has nothing to read. */
	if (offset >= file->size)
		return 0;

	/* Clamps the read to the bytes the lease fixed. */
	remaining = file->size - offset;
	if ((uint64_t)length > remaining)
		length = (size_t)remaining;
	if (length == 0U)
		return 0;

	/* Reads through the lease. */
	count = file_content_lease_pread(&file->lease, buffer, length, (off_t)offset);
	if (count < 0)
		return count;

	/* A read longer than the request is not a read of this file. */
	if ((size_t)count > length)
		return -EIO;

	/* Succeeded: count bytes are in the buffer. */
	return count;
}

/*
 * Ends the lease, closes the file and frees the handle.
 *
 * A failure to close is not reported.
 */
void
kern_firmware_file_close(
	struct kern_firmware_file *file)
{
	int close_error;

	/* Closes the handle and drops what the close reports. */
	close_error = firmware_file_finish(file);
	(void)close_error;
}

/*
 * Reads a whole firmware file into a new buffer.
 */
int
kern_firmware_file_read(
	const char *path,
	unsigned flags,
	size_t max_size,
	void **image,
	size_t *size)
{
	struct kern_firmware_file *file;
	uint64_t file_size;
	uint8_t *buffer;
	size_t length;
	size_t offset;
	ssize_t count;
	int close_error;
	int error;

	/* Refuses missing arguments, and leaves the outputs empty from here on. */
	if (path == NULL || image == NULL || size == NULL)
		return EINVAL;
	*image = NULL;
	*size = 0U;

	/* Accepts only the two options this read knows, and a nonzero limit. */
	if ((flags & ~(KERN_FIRMWARE_FILE_NOFOLLOW | KERN_FIRMWARE_FILE_EXACT)) != 0U)
		return EINVAL;
	if (max_size == 0U)
		return EINVAL;

	/* Opens the file; the exact option is the reader's, not the open's. */
	file = NULL;
	error = kern_firmware_file_open(path, flags & KERN_FIRMWARE_FILE_NOFOLLOW, &file, &file_size);
	if (error != 0)
		return error;

	/* Judges the size: exactly max_size, or nonempty and no larger than it. */
	buffer = NULL;
	length = 0U;
	if ((flags & KERN_FIRMWARE_FILE_EXACT) != 0U) {
		if (file_size != (uint64_t)max_size) {
			error = EINVAL;
			goto out;
		}
	} else {
		if (file_size == 0U) {
			error = EINVAL;
			goto out;
		}
		if (file_size > (uint64_t)max_size) {
			error = EFBIG;
			goto out;
		}
	}

	/* Allocates the buffer the image is handed back in. */
	length = (size_t)file_size;
	buffer = kern_malloc(length);
	if (buffer == NULL) {
		error = ENOMEM;
		goto out;
	}

	/* Reads until the whole file is in the buffer; an empty read means the file ended early. */
	offset = 0U;
	while (offset < length) {
		count = kern_firmware_file_pread(file, buffer + offset, length - offset, (uint64_t)offset);
		if (count < 0) {
			error = (int)-count;
			goto out;
		}
		if (count == 0) {
			error = EIO;
			goto out;
		}

		/* Moves past what was read. */
		offset += (size_t)count;
	}

out:
	/* Closes the file whatever the read reported; a failed close refuses the image. */
	close_error = firmware_file_finish(file);
	if (error == 0)
		error = close_error;

	/* A refused read gives its buffer back, as it is, to the allocator. */
	if (error != 0) {
		if (buffer != NULL)
			kern_free(buffer);

		return error;
	}

	/* Succeeded: the buffer holds the whole file. */
	*image = buffer;
	*size = length;

	return 0;
}

/*
 * Ends the lease, closes the file, frees the handle, and reports the close.
 */
static int
firmware_file_finish(
	struct kern_firmware_file *file)
{
	int close_error;

	/* A missing handle has nothing to close. */
	if (file == NULL)
		return 0;

	/* Ends the lease before the file it belongs to is closed. */
	file_content_lease_end(&file->lease);
	close_error = file_close(file->file);

	/* Frees the handle itself. */
	kern_free(file);

	/* Reports what the close said. */
	return close_error;
}
