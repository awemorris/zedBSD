/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Synchronizing dirty object pages to their inode, write-back preparation
 * and the delayed content path.
 */

#include "kern/vm-object.h"
#include "kern/cred.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/page.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-lock.h"
#include "kern/vmspace.h"
#include "kern/vm-commit.h"
#include "kern/io-pool.h"
#include "kern/disk.h"
#include "kern/cache-memory.h"
#include "kern/writeback.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include "kern/lock.h"
#include "kern/swap.h"
#include <hal/hal.h>
#include <kern/pmem.h>
#include <limits.h>
#include "kern/sched.h"
#include "kern/clock.h"
#include "kern/thread.h"
#include "kern/process.h"
#include "kern/signal.h"
#include "kern/klog.h"
#include "kern/slow-report.h"
#include "kern/io-epoch.h"
#include "kern/mount.h"
#include "kern/inode.h"
#include <uapi/signal.h>
#include <kern/kcrt.h>
#include "reclaim-internal.h"
#include "object-internal.h"

/*
 * Optional collaborators.
 *
 * Each of these lives in a translation unit that some platforms leave out of
 * the kernel, so the reference is weak and every call site tests it first.
 */
extern void *io_pool_borrow(size_t, size_t *) __attribute__((weak));
extern void io_pool_release(void *) __attribute__((weak));
extern int vmspace_object_page_revoke(struct vm_object_page *, uint32_t *) __attribute__((weak));
extern int vmspace_object_page_write_protect(struct vm_object_page *, uint32_t *) __attribute__((weak));
extern void io_error_record(struct io_error_state *, int) __attribute__((weak));
extern int io_error_passes(int) __attribute__((weak));
extern void cache_memory_get_stats(struct cache_memory_stats *) __attribute__((weak));

/*
 * Internal sync flags, above the msync() flags: no durability barrier after
 * the writes (a journal that orders the data before its own commit), no
 * wait for the inode's I/O lock or a transaction (EBUSY instead), and a
 * caller that learns of an earlier failure from the mount's own record (a
 * mount's sync), so that the object need not hold it back for that caller.
 * The creation of a snapshot drains the mount the same way and does not look
 * at the record: the mount's next sync still reports the failure.
 */
#define VM_OBJECT_SYNC_NO_BARRIER	0x10000000
#define VM_OBJECT_SYNC_RECORDED		0x40000000

/* How many pages a pass passes over under one hold of the object lock. */
#define VM_OBJECT_SYNC_SKIP_RUN		256U

/*
 * The share of the cache target, in quarters, past which a pass lets the
 * pages it wrote go instead of keeping them clean (drop_behind_wanted).
 */
#define VM_OBJECT_SYNC_DROP_BEHIND_QUARTERS	3U

/*
 * How long a sync of one file takes, in milliseconds, before the file is
 * named in the log; how often a write-back that goes on says how far it
 * has got; and how long a sync waits for one page before it names the page.
 * The log lines let a sync that runs long be told from one that makes no
 * progress.
 */
#define VM_OBJECT_SYNC_SLOW_INODE_MS	5000ULL
#define VM_OBJECT_SYNC_PROGRESS_MS	30000ULL
#define VM_OBJECT_SYNC_PAGE_WAIT_MS	30000ULL

/*
 * How long the failed writes of one pass over a file may take together, in
 * milliseconds, before the pass leaves the rest of the file for the next
 * one: a sync that makes the file durable, and a pass without the barrier
 * (the background writer, a journal's commit), which others wait behind.
 */
#define VM_OBJECT_SYNC_FAILING_MS	10000ULL
#define VM_OBJECT_SYNC_FAILING_BRIEF_MS	1000ULL

/*
 * How long the failed files of one recorded mount sync pass outside a
 * shutdown may take together, in milliseconds, before the pass stops and
 * leaves the remaining files for the next sync.
 */
#define VM_OBJECT_SYNC_MOUNT_FAILING_MS	30000ULL

/*
 * How many pages the device's writer writes back of one file under one hold
 * of the file's I/O lock.  The pages and their dirty credit come back at the
 * end of each part, so the writers that wait for them go on while a large
 * file is written.
 */
#define VM_OBJECT_SYNC_PART_PAGES	2048U

/*
 * The part of a file one call of vm_object_sync_range_buffer() writes back.
 *
 * It lives on the stack of a write-back that goes through a file in parts,
 * which zeroes it before the first one.
 */
struct vm_object_sync_part {
	/* Where the next part starts. */
	uint64_t position;
	/* Where the file's last part ends, as the first part found it: a file that grows is not chased. */
	uint64_t end;
	/* The most pages a part takes, 0 for all that are left. */
	unsigned most;
	/* The last part stopped at its most pages, so there may be more. */
	int more;
};

/*
 * One walk of a shutdown over the files of a mount.
 *
 * It takes each file once, marking it with the walk's number: those never
 * tried, then the tried ones left, with two tried files to retry ahead of them
 * where the walk retries first, and once no file never tried is left.  It
 * lives on the stack of the pass, and the files are chosen under the registry
 * lock.
 */
struct vm_object_shutdown_walk {
	/* The walk's number on the files it takes, 0 for a pass that is no shutdown's. */
	unsigned number;
	/* The retried files go ahead of those never tried, until one of those is taken. */
	int retry_first;
	/* Retried files still to take. */
	unsigned retries;
	/* The next file never tried is the newest of those left, not the oldest. */
	int from_new;
	/* The file last taken was the first of the two retried. */
	int first_retry;
};

/*
 * The parts a kernel may be built without, asked between two files of a pass.
 *
 * Without the page write-back's writers no pass is waited for, and without the
 * shutdown's time limit no volume is ever given up and no walk is numbered;
 * every call site tests the symbol first.
 */
extern int writeback_pass_ends(void) __attribute__((weak));
extern unsigned shutdown_limit_pass(struct mount *, int *) __attribute__((weak));
extern int shutdown_limit_file(struct mount *, int, unsigned) __attribute__((weak));

static int vm_object_sync_range_buffer(struct vm_object *object, off_t offset, size_t size, int flags, int detaching, int resize_owner, off_t resize_target, void *scratch, size_t capacity, struct vm_object_sync_part *part);
static int sync_in_parts(struct vm_object *object, void *scratch, size_t capacity, int flags);
static int sync_inode_flags(struct inode *inode, void *scratch, size_t capacity, int flags);
static int sync_mount_pass(struct mount *mount, void *scratch, size_t capacity, int flags, unsigned *busy);
static struct vm_object *pick_object(struct mount *mount, uint64_t cutoff, struct vm_object_shutdown_walk *walk);
static int walk_takes(const struct vm_object *object, const struct mount *mount, uint64_t cutoff, unsigned number);
static int retry_better(const struct vm_object *object, const struct vm_object *best, unsigned retries);
static unsigned walk_marks(struct mount *mount, uint64_t cutoff, struct vm_object_shutdown_walk *walk, unsigned what, int error);
static int walk_has_more(struct mount *mount, uint64_t cutoff, unsigned number);
static int object_left_locked(struct vm_object *object);
static int object_has_writeback_locked(struct vm_object *object);
static void mark_write_failed(struct vm_object *object, uint64_t generation, uint64_t start, uint64_t end, uint64_t last_end, int error, int partly);
static unsigned batch_limit(const struct vm_object *object, const struct vm_object_page *page, unsigned most);
static int drop_behind_wanted(void);
static int run_barrier(struct vm_object *object, struct file *file);
static int settle_written(struct vm_object *object);
static void record_failure(struct vm_object *object, int error);
static int write_dirty_pages(struct vm_object *object, uint64_t generation, uint64_t first, uint64_t last_end, off_t logical_size, int inode_io_owned, uint64_t failing_limit_ms, void *reserved_scratch, size_t reserved_capacity, uint64_t *written_end);
static int write_page_run(struct vm_object *object, struct vm_object_page *first, uint64_t generation, off_t logical_size, unsigned io_flags, struct vm_object_page **pages, unsigned limit, uint64_t *position);
static ssize_t write_through_file(void *argument, off_t offset, const void *buffer, size_t length);
static ssize_t transfer_whole(struct file_io *io, const void *buffer, size_t length);
static int run_stored(struct vm_object *object, struct vm_object_page *const *pages, unsigned count);

/*
 * Synchronizes a range of an object, as msync() does.
 */
int
vm_object_sync_range(
	struct vm_object *object,
	off_t offset,
	size_t size,
	int flags)
{
	unsigned long irq;
	int lost;
	int error;

	/* Rejects a missing object. */
	if (object == NULL)
		return EINVAL;

	/* Runs the sync as an operation once no transaction is active. */
	error = vm_object_wait_resize(object);
	if (error != 0)
		return error;
	error = vm_object_operation_begin(object);
	if (error != 0)
		return error;
	error = vm_object_sync_range_internal(object, offset, size, flags, 0, 0,
	    0);

	/* Bytes another pass wrote may still lie in the device's cache. */
	if (error == 0 && (flags & MS_SYNC) != 0)
		error = settle_written(object);

	/*
	 * Takes a loss that an earlier pass left for a mapping.  A sync that
	 * failed for another reason leaves it for the next one.
	 */
	irq = spin_lock_irqsave(&object->lock);

	lost = object->lost_error;
	if (error == 0 || error == lost)
		object->lost_error = 0;

	spin_unlock_irqrestore(&object->lock, irq);

	/* A sync that otherwise succeeded tells of the loss once. */
	if (error == 0)
		error = lost;

	vm_object_operation_end(object);

	/* Reports why the sync failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Notes that bytes of a file, already written back from its pages, were
 * given up below them.
 *
 * The file system calls it when it drops content that the disk did not take,
 * or loads a file that lost some; it may hold its own inode locks.  The pages went clean when the file system took
 * them, so only this lets the next msync() of a mapping tell of the loss.
 */
void
vm_object_content_lost(
	struct inode *inode,
	int error)
{
	struct vm_object *object;
	unsigned long irq;
	bool enabled;

	/* Looks for the object the file's mappings share. */
	enabled = vm_object_registry_lock();

	for (object = object_hash[vm_object_hash_index(inode)]; object != NULL;
	     object = object->hash_next) {
		if (object->inode != inode)
			continue;

		/* Keeps the loss where a mapping could have stored the bytes. */
		irq = spin_lock_irqsave(&object->lock);

		if (object->store_mapped != 0)
			object->lost_error = error;

		spin_unlock_irqrestore(&object->lock, irq);
	}

	vm_object_registry_unlock(enabled);
}

/*
 * Writes back an inode's object, unlinking a retained one that becomes
 * clean.
 */
int
vm_object_sync_inode(
	struct inode *inode)
{
	int error;

	/* Uses optional shared scratch for an ordinary caller. */

	/* Reports the failure. */
	error = vm_object_sync_inode_buffer(inode, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes back an inode's object for a caller nobody waits on, as the reaper
 * of retired objects: a lack of memory is not recorded.
 */
int
vm_object_sync_inode_background(
	struct inode *inode)
{
	int error;

	/* Writes everything back and makes it durable. */
	error = sync_inode_flags(inode, NULL, 0, MS_SYNC | VM_OBJECT_SYNC_BACKGROUND);

	/* Reports why the writeback failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes back the dirty pages of a range of an inode's object, without the
 * file's durability barrier: for a journal that has the data on the disk
 * before it seals the commit that makes new blocks reachable, and makes
 * the writes durable with its own flush.  With try_lock the call gives up
 * (EBUSY) rather than wait for the inode's I/O lock, a transaction on the
 * object or the object's teardown, and never takes the lock the caller
 * already holds.  An inode without an object has nothing to write.
 */
int
vm_object_write_inode_range(
	struct inode *inode,
	off_t offset,
	size_t size,
	int try_lock)
{
	struct vm_object *object;
	bool enabled;
	int flags;
	int error;

	/* Rejects a call that names no inode or no bytes. */
	if (inode == NULL || offset < 0 || size == 0)
		return EINVAL;

	/* A caller that holds the inode's I/O lock cannot have it taken again. */
	if (try_lock && mutex_owned(&inode->i_io_lock))
		return EBUSY;

	/* Holds the object as an operation, unless it is going away or resizing. */
	enabled = vm_object_registry_lock();
	for (object = object_hash[vm_object_hash_index(inode)]; object != NULL;
	     object = object->hash_next) {
		if (object->inode == inode)
			break;
	}
	if (object != NULL &&
	    (object->flags & (VM_OBJECT_DETACHING | VM_OBJECT_RESIZING)) != 0)
		object = NULL;
	if (object != NULL) {
		object->active_operations++;
		if (object->active_operations == 0)
			HAL_FATAL("VM object operation counter overflow");
		refcount_get(&object->refs);
	}
	vm_object_registry_unlock(enabled);

	/* An uncached inode, or one busy changing its object, has nothing written here. */
	if (object == NULL)
		return 0;

	/* Writes the range back, without the barrier; the journal that asks reads no failure. */
	flags = MS_SYNC | VM_OBJECT_SYNC_NO_BARRIER | VM_OBJECT_SYNC_BACKGROUND;
	if (try_lock)
		flags |= VM_OBJECT_SYNC_TRY;
	error = vm_object_sync_range_buffer(object, offset, size, flags, 0, 0, 0, NULL, 0, NULL);

	/* Ends the operation and drops the reference. */
	vm_object_operation_end(object);
	if (refcount_put(&object->refs))
		vm_object_destroy(object);

	/* Reports why the range could not be written. */
	if (error != 0)
		return error;

	/* Succeeded: the range's dirty pages are written. */
	return 0;
}

/*
 * Drains one inode using an optional caller-owned transfer reserve.
 */
int
vm_object_sync_inode_buffer(
	struct inode *inode,
	void *scratch,
	size_t capacity)
{
	int error;

	/* Writes everything back and makes it durable. */
	error = sync_inode_flags(inode, scratch, capacity, MS_SYNC);

	/* Reports why the writeback failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Drains one inode with the sync flags given (MS_SYNC, and
 * VM_OBJECT_SYNC_NO_BARRIER, VM_OBJECT_SYNC_TRY or
 * VM_OBJECT_SYNC_BACKGROUND).  With VM_OBJECT_SYNC_TRY an inode whose I/O
 * lock or object is busy is left as it is and EBUSY reported, without
 * recording a write-back error.
 */
static int
sync_inode_flags(
	struct inode *inode,
	void *scratch,
	size_t capacity,
	int flags)
{
	struct vm_object *object;
	bool enabled;
	int error;
	uint64_t sequence;
	int unrecorded;

retry_lookup:
	/* Holds the object as an operation, waiting out teardown and resize. */
	object = NULL;
	enabled = vm_object_registry_lock();
	for (object = object_hash[vm_object_hash_index(inode)]; object != NULL;
	     object = object->hash_next) {
		if (object->inode != inode)
			continue;
		if ((object->flags & VM_OBJECT_DETACHING) != 0) {
			sequence = waitq_sequence(&object->registry_waitq);

			object->registry_waiters++;
			if (object->registry_waiters == 0)
				HAL_FATAL("VM object registry waiter overflow");

			refcount_get(&object->refs);
			vm_object_registry_unlock(enabled);

			error = vm_object_wait_registry_transition(object, sequence);
			if (error != 0 && error != EAGAIN)
				return error;

			goto retry_lookup;
		}

		/* Waits out a resize and looks the object up again. */
		if ((object->flags & VM_OBJECT_RESIZING) != 0) {
			refcount_get(&object->refs);
			vm_object_registry_unlock(enabled);

			error = vm_object_wait_resize(object);

			if (refcount_put(&object->refs))
				vm_object_destroy(object);

			if (error != 0)
				return error;
			goto retry_lookup;
		}

		/* Counts this sync as an operation and pins the object. */
		object->active_operations++;
		if (object->active_operations == 0)
			HAL_FATAL("VM object operation counter overflow");

		refcount_get(&object->refs);
		break;
	}

	vm_object_registry_unlock(enabled);

	/* An uncached inode has nothing to write back. */
	if (object == NULL)
		return 0;

	/* Writes everything back, in parts for the device's writer, whom nobody waits for. */
	if ((flags & VM_OBJECT_SYNC_BACKGROUND) != 0 &&
	    (flags & VM_OBJECT_SYNC_NO_BARRIER) != 0) {
		error = sync_in_parts(object, scratch, capacity, flags);
	} else {
		error = vm_object_sync_range_buffer(object, 0, SIZE_MAX, flags, 0, 0,
		    0, scratch, capacity, NULL);
	}

	/* A busy inode left for later keeps everything as it was. */
	if (error == EBUSY && (flags & VM_OBJECT_SYNC_TRY) != 0) {
		vm_object_operation_end(object);
		if (refcount_put(&object->refs))
			vm_object_destroy(object);
		return EBUSY;
	}

	/*
	 * Settles the idle object, then ends this sync's operation and
	 * reference.  A lack of memory in a write-back nobody waits for keeps
	 * the object for another pass without a record.
	 */
	unrecorded = 0;
	if ((flags & VM_OBJECT_SYNC_BACKGROUND) != 0 && error == ENOMEM)
		unrecorded = 1;
	if (unrecorded)
		vm_object_sync_inode_end_unrecorded(object, error);
	else
		vm_object_sync_inode_end(object, error);

	/* Reports why the writeback failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes an object back part by part for the device's writer, letting the
 * inode's I/O lock and the written pages go between two parts.
 *
 * Each page of the file as it is now is looked at once.  After a failure the
 * rest is written in one part, as a whole write-back would go on, unless the
 * failed part took as long as failures may take; the first failure is
 * reported.  An inode busy before any part failed reports EBUSY, whatever was
 * written before.
 */
static int
sync_in_parts(
	struct vm_object *object,
	void *scratch,
	size_t capacity,
	int flags)
{
	struct vm_object_sync_part part;
	uint64_t started;
	uint64_t took_ms;
	int first_error;
	int error;

	/* Starts at the head of the file. */
	kern_memset(&part, 0, sizeof(part));
	part.most = VM_OBJECT_SYNC_PART_PAGES;
	first_error = 0;

	/* Writes one part after the other until the last one. */
	do {
		started = clock_ticks();
		error = vm_object_sync_range_buffer(object, 0, SIZE_MAX, flags,
		    0, 0, 0, scratch, capacity, &part);
		if (error == 0)
			continue;

		/* Keeps the first failure, and takes all that is left at once after it. */
		if (first_error == 0)
			first_error = error;
		part.most = 0;

		/* A busy inode was not looked at, and slow failures leave the rest to the next pass. */
		took_ms = kern_ticks_to_ms(slow_report_ticks(started, clock_ticks()));
		if (error == EBUSY || took_ms >= VM_OBJECT_SYNC_FAILING_BRIEF_MS)
			break;
	} while (part.more);

	/* Reports the first failure. */
	if (first_error != 0)
		return first_error;

	/* Succeeded: every part was written. */
	return 0;
}

/*
 * Establishes an independent writer before taking any file/content lease.
 */
int
vm_object_writeback_prepare(
	struct file *file,
	struct vm_object **result)
{
	struct vm_object *object;
	struct file *writer;
	struct backing_mutation_guard guard;
	struct inode *inode;
	bool enabled;
	int evicted;
	int error;

	if (result == NULL)
		return EINVAL;

	*result = NULL;

	/* Refuses a handle that cannot own write-back of a regular file. */
	if (file == NULL ||
	    file->f_inode == NULL ||
	    file->f_path.p_inode == NULL ||
	    file->f_inode->i_type != INODE_REG ||
	    file->f_backing_claim != NULL ||
	    file->f_format_claim != NULL ||
	    !file_access_writable(file_status_flags_get(file)))
		return EOPNOTSUPP;

	inode = file_vm_inode(file);
	if (inode != file->f_inode ||
	    (inode->i_flags & (INODE_LOOPFILE | INODE_SWAPFILE)) != 0)
		return EOPNOTSUPP;

	error = backing_mutation_begin_inode(inode, &guard);
	if (error != 0)
		return error;

	/*
	 * Joins or admits the file's cache object.  A full cache refuses a new
	 * one with ENOMEM, and once as many files as the cache holds have been
	 * read or written it stays full: without making room, every later
	 * write to another file would lose its delayed write for good.  The
	 * admission is retried once after the cheapest idle object is evicted,
	 * as an optional read admission is.
	 */
	error = vm_object_get_shared_internal(file, &object, 1);
	if (error == ENOMEM) {
		evicted = vm_object_cache_evict_one(NULL);
		if (evicted)
			error = vm_object_get_shared_internal(file, &object, 1);
	}

	backing_mutation_end(&guard);
	if (error != 0)
		return error;

	writer = NULL;

	enabled = vm_object_registry_lock();
	if (object->write_file != NULL) {
		vm_object_registry_unlock(enabled);
		*result = object;
		return 0;
	}

	vm_object_registry_unlock(enabled);

	/*
	 * The caller already owns write access; the clone never reaches
	 * userland.
	 */
	error = file_open_resolved_class(&file->f_path, O_RDWR | O_NOFOLLOW,
	    &writer, 0);
	if (error == 0 && file_vm_inode(writer) != inode)
		error = EAGAIN;
	if (error == 0) {
		enabled = vm_object_registry_lock();
		if (object->write_file == NULL) {
			object->write_file = writer;
			writer = NULL;
		}

		vm_object_registry_unlock(enabled);
	}

	if (writer != NULL)
		(void)file_close(writer);

	if (error != 0) {
		vm_object_writeback_release(object);
		return error;
	}

	*result = object;

	return 0;
}

/*
 * Releases the object a write-back preparation returned.
 *
 * Ends the operation the preparation began and drops its reference; a null
 * object, from a file without one, is ignored.
 */
void
vm_object_writeback_release(
	struct vm_object *object)
{
	if (object == NULL)
		return;

	vm_object_operation_end(object);

	if (refcount_put(&object->refs))
		vm_object_destroy(object);
}

/*
 * Reports the most pages a delayed write may take on an object.
 *
 * A file whose data the page cache writes back itself takes one syscall
 * chunk at once; any other keeps the short delayed write.
 */
unsigned
vm_object_delayed_pages(
	struct vm_object *object)
{
	int page_io;

	/* Without an object there is no delayed write at all. */
	if (object == NULL)
		return 0;

	/* A file the page cache writes back takes a whole chunk. */
	page_io = vm_object_page_io_candidate(object);
	if (page_io)
		return VM_OBJECT_DELAYED_PAGE_IO_PAGES;

	/* Any other file takes the short delayed write. */
	return VM_OBJECT_DELAYED_PAGES;
}

/*
 * Reports whether the page cache reads and writes an object's file data
 * itself, through the inode's data_map, rather than through the file.
 */
int
vm_object_page_io(
	struct vm_object *object)
{
	int page_io;

	/* Without an object there is nothing to say. */
	if (object == NULL)
		return 0;

	/* Asks whether the object is a candidate. */
	page_io = vm_object_page_io_candidate(object);

	/* Reports the answer. */
	return page_io;
}

/*
 * Takes the existing content transaction without flushing its old dirty image.
 * New pages remain private until all old bytes and mapping revocations succeed.
 * The caller drops inode I/O locks while this preparation performs backend reads.
 *
 * A new page the write covers whole is only zeroed: once this preparation
 * succeeds the caller commits the write without a failure in between, so
 * the page never shows its zeroes.  A new page the write covers in part is
 * read first, for the bytes the write leaves of the file as it was; a page
 * past the old end of file has none.  Inside a resize the write may reach
 * the resize's new end of file, whose blocks the caller has allocated.
 */
int
vm_object_content_prepare_delayed(
	struct vm_object_content *content,
	struct vm_object *object,
	struct writeback_ticket *ticket)
{
	struct vm_object_page *small_pages[VM_OBJECT_DELAYED_PAGES];
	unsigned small_fresh[VM_OBJECT_DELAYED_PAGES];
	struct vm_object_page **pages;
	unsigned *fresh;
	void *storage;
	uint64_t base;
	uint64_t end;
	uint64_t current;
	uint64_t valid_end;
	uint64_t old_end;
	off_t size_limit;
	unsigned count;
	unsigned limit;
	unsigned index;
	unsigned long irq;
	uint32_t observed;
	size_t wanted;
	ssize_t received;
	int error;

	/* Refuses a transaction that is not an unprepared, writable, non-empty one for this object. */
	if (content == NULL ||
	    !content->active ||
	    content->prepared ||
	    object == NULL ||
	    object->inode != content->inode ||
	    ticket == NULL ||
	    ticket->budget == NULL ||
	    object->write_file == NULL ||
	    content->length == 0)
		return EINVAL;

	/*
	 * The write stays inside the file, or inside the new end of file of
	 * the resize it is part of.
	 */
	size_limit = object->logical_size;
	if (content->resize_owner != NULL)
		size_limit = content->resize_owner->target_size;
	if (content->offset < 0 ||
	    content->offset > size_limit ||
	    content->length > (uint64_t)(size_limit - content->offset))
		return EAGAIN;

	/* The file's old bytes end at the published end of file. */
	old_end = (uint64_t)object->logical_size;

	base = (uint64_t)content->offset & ~(uint64_t)(PAGE_SIZE - 1U);
	end = (uint64_t)content->offset + content->length;

	/* Refuses a write longer than the object takes delayed, or than the ticket covers. */
	count = (unsigned)((end - base + PAGE_SIZE - 1U) / PAGE_SIZE);
	limit = vm_object_delayed_pages(object);
	if (count > limit || ticket->reserved < (uint64_t)count * PAGE_SIZE)
		return EAGAIN;

	/* Keeps the page records on the stack for a short write, on the heap for a long one. */
	storage = NULL;
	pages = small_pages;
	fresh = small_fresh;
	if (count > VM_OBJECT_DELAYED_PAGES) {
		storage = kern_malloc((sizeof(*pages) + sizeof(*fresh)) * count);
		if (storage == NULL)
			return EAGAIN;
		pages = storage;
		fresh = (unsigned *)(pages + count);
	}

	kern_memset(pages, 0, sizeof(*pages) * count);
	kern_memset(fresh, 0, sizeof(*fresh) * count);
	error = 0;

	/*
	 * Existing readers/pins remain authoritative; no partial taking on
	 * refusal.
	 */
	irq = spin_lock_irqsave(&object->lock);

	if ((object->flags & VM_OBJECT_CONTENT) == 0 ||
	    object->content_generation != content->generation)
		HAL_FATAL("delayed write lost content gate");

	for (index = 0; index < count; index++) {
		pages[index] = vm_object_find_page(object, (off_t)(base + index * PAGE_SIZE));

		/*
		 * Refuses the whole transaction when a page this write would
		 * take is not free to take.  That is the case when the page
		 * exists and any of the following holds:
		 *
		 * - it is busy, so another transaction owns it;
		 * - it is under write-back, so its contents are being written
		 *   out and must not change underneath;
		 * - it carries an error, so its contents are not trustworthy;
		 * - it is orphaned, so it no longer belongs to this object;
		 * - its hold count and its pin count disagree, which means a
		 *   holder other than a pin is still looking at it.
		 */
		if (pages[index] != NULL &&
		    ((pages[index]->flags &
		      (VM_OBJECT_PAGE_BUSY |
		       VM_OBJECT_PAGE_WRITEBACK |
		       VM_OBJECT_PAGE_ERROR |
		       VM_OBJECT_PAGE_ORPHANED)) != 0 ||
		     pages[index]->hold_count != pages[index]->pin_count)) {
			spin_unlock_irqrestore(&object->lock, irq);
			kern_free(storage);
			return EAGAIN;
		}
	}

	/* Takes every page that already exists, under this transaction's generation. */
	for (index = 0; index < count; index++) {
		if (pages[index] != NULL) {
			pages[index]->flags |= VM_OBJECT_PAGE_BUSY;
			vm_object_page_isync_drop(pages[index]);
			pages[index]->content_generation = content->generation;
		}
	}

	spin_unlock_irqrestore(&object->lock, irq);

	for (index = 0; index < count; index++) {
		/* Allocates a page for a hole this transaction covers. */
		current = base + (uint64_t)index * PAGE_SIZE;
		if (pages[index] == NULL) {
			pages[index] = vm_object_alloc_page(object, (off_t)current, 1);
			if (pages[index] == NULL) {
				error = EAGAIN;
				goto failed;
			}

			fresh[index] = 1;

			/* The new page is this write's, not a read's fill. */
			pages[index]->flags &= ~VM_OBJECT_PAGE_FILL;
			kern_memset(hal_pmem_to_kernel(pages[index]->pmem.paddr), 0, PAGE_SIZE);
			pages[index]->content_generation = content->generation;

			/* A page past the old end of file has no old bytes; it keeps its zeroes. */
			if (current >= old_end)
				continue;

			/* The file's old bytes in this page end at the page's end or at the old end of file. */
			valid_end = current + PAGE_SIZE;
			if (valid_end > old_end)
				valid_end = old_end;

			/* A page the write covers whole keeps its zeroes until the commit fills it. */
			if ((uint64_t)content->offset <= current && end >= valid_end)
				continue;

			/* Reads the old bytes of a page the write covers in part. */
			wanted = (size_t)(valid_end - current);
			received = file_pread_internal(object->file,
						       hal_pmem_to_kernel(pages[index]->pmem.paddr),
						       wanted,
						       (off_t)current,
						       FILE_IO_VM_OBJECT);
			if (received != (ssize_t)wanted) {
				error = received < 0 ? (int)-received : EIO;
				goto failed;
			}

			continue;
		}

		observed = 0;

		/* Revokes every mapping of a taken page before it may change. */
		if (pages[index]->mapping_count != 0) {
			if (vmspace_object_page_revoke == NULL)
				error = EOPNOTSUPP;
			else
				error = vmspace_object_page_revoke(pages[index], &observed);
		}

		irq = spin_lock_irqsave(&object->lock);

		if ((observed & HAL_SPACE_PAGE_DIRTY) != 0)
			vm_object_page_store_mark(pages[index]);

		spin_unlock_irqrestore(&object->lock, irq);

		if (error != 0)
			goto failed;
	}

	/* Recheck all private identities before publishing any of them. */
	irq = spin_lock_irqsave(&object->lock);

	/* Refuses the transaction when a fault published one of these pages first. */
	for (index = 0; index < count; index++) {
		if (fresh[index]) {
			if (vm_object_find_page(object, pages[index]->offset) != NULL) {
				spin_unlock_irqrestore(&object->lock, irq);
				error = EAGAIN;
				goto failed;
			}
		}
	}

	/* Publishes the pages this transaction allocated. */
	for (index = 0; index < count; index++) {
		if (fresh[index]) {
			vm_object_page_index_insert(object, pages[index]);
			(void)atomic_fetch_add_relaxed(&object_pages, 1);
		}
	}

	content->prepared = 1;
	content->writeback_ticket = ticket;

	spin_unlock_irqrestore(&object->lock, irq);

	kern_free(storage);

	return 0;

failed:
	irq = spin_lock_irqsave(&object->lock);

	vm_object_content_release_pages_locked(object, content);

	spin_unlock_irqrestore(&object->lock, irq);

	for (index = 0; index < count; index++) {
		if (fresh[index])
			vm_object_release_page_storage(pages[index]);
	}

	kern_free(storage);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Drains mount objects published before this call without allocating a snapshot.
 * New publications have larger registry identities and cannot extend this pass.
 * A shutdown's pass takes them in the order of its walk instead, each once.
 */
int
vm_object_sync_mount_buffer(
	struct mount *mount,
	void *scratch,
	size_t capacity)
{
	int error;

	/* Writes every object back, each made durable on its own. */
	error = sync_mount_pass(mount, scratch, capacity, MS_SYNC | VM_OBJECT_SYNC_RECORDED, NULL);

	/* Reports whether every captured owner reached its durability boundary. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes back the dirty pages of a mount's objects in the background, for
 * the device's writer, which makes the mount durable after it.  The files
 * are not made durable one by one, an object with nothing to write is not
 * looked at, and a file busy under its own I/O lock is left until the
 * others are done; then it is waited for.
 */
int
vm_object_writeback_mount(
	struct mount *mount,
	void *scratch,
	size_t capacity)
{
	unsigned busy;
	int error;
	int second;

	/* Rejects a call that names no mount. */
	if (mount == NULL)
		return EINVAL;

	/* Writes the files nobody is using now. */
	busy = 0;
	error = sync_mount_pass(mount, scratch, capacity,
	    MS_SYNC | VM_OBJECT_SYNC_NO_BARRIER | VM_OBJECT_SYNC_TRY |
	    VM_OBJECT_SYNC_BACKGROUND, &busy);

	/* Comes back for the files that were busy, waiting for them this time. */
	if (busy != 0) {
		second = sync_mount_pass(mount, scratch, capacity,
		    MS_SYNC | VM_OBJECT_SYNC_NO_BARRIER |
		    VM_OBJECT_SYNC_BACKGROUND, NULL);
		if (error == 0)
			error = second;
	}

	/* Reports the first failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Counts the dirty pages of the files of a mount, and in *files the files that
 * have at least one.
 *
 * A shutdown asks to see whether a volume takes less than it did at its last
 * try, and to say on the screen what it has left.
 */
uint64_t
vm_object_mount_dirty_pages(
	struct mount *mount,
	uint64_t *files)
{
	struct vm_object *object;
	struct vm_object_page *page;
	uint64_t count;
	unsigned long irq;
	bool enabled;

	/* Walks each object's list of dirty pages under the object's lock. */
	count = 0;
	*files = 0;
	enabled = vm_object_registry_lock();

	for (object = shared_objects; object != NULL; object = object->next) {
		/* Skips an object of another mount. */
		if (object->inode == NULL || object->inode->i_mount != mount)
			continue;

		irq = spin_lock_irqsave(&object->lock);

		if (object->dirty_pages != NULL)
			(*files)++;
		for (page = object->dirty_pages; page != NULL; page = page->dirty_next)
			count++;

		spin_unlock_irqrestore(&object->lock, irq);
	}

	vm_object_registry_unlock(enabled);

	/* Succeeded: what the mount still has to write. */
	return count;
}

/*
 * One pass over the objects of a mount (or of every mount but the reserved
 * ones, when mount is NULL) published before it starts, with the sync
 * flags given.  A pass that may skip busy files (VM_OBJECT_SYNC_TRY) also
 * skips the objects with nothing to write and counts the busy files in
 * *busy.  A recorded pass outside a shutdown bounds the time spent on
 * failing files and remembers where to resume on the next pass so every file
 * is visited across calls.  A recorded pass that a shutdown's preparation
 * makes takes the files in its walk's order and tells the limit what it took.
 */
static int
sync_mount_pass(
	struct mount *mount,
	void *scratch,
	size_t capacity,
	int flags,
	unsigned *busy)
{
	struct vm_object_shutdown_walk walk;
	struct vm_object *object;
	struct inode *inode;
	uint64_t cutoff;
	uint64_t resume;
	uint64_t cursor;
	uint64_t upper;
	uint64_t next;
	uint64_t failing_ms;
	unsigned long irq;
	uint64_t started;
	uint64_t took_ms;
	const char *mount_path;
	bool enabled;
	unsigned what;
	int lean;
	int limited;
	int wrapped;
	int idle;
	int ends;
	int over;
	int error;
	int first_error;

	/* A shutdown's preparation numbers its walk, which takes the files in its own order. */
	lean = (flags & VM_OBJECT_SYNC_TRY) != 0;
	kern_memset(&walk, 0, sizeof(walk));
	walk.retries = 2;
	if ((flags & VM_OBJECT_SYNC_RECORDED) != 0 && shutdown_limit_pass != NULL)
		walk.number = shutdown_limit_pass(mount, &walk.retry_first);

	/* A recorded pass outside a shutdown bounds the time spent on failing files. */
	limited = 0;
	if ((flags & VM_OBJECT_SYNC_RECORDED) != 0 && walk.number == 0)
		limited = 1;

	/* Captures a finite publication frontier and any resume point before sleeping I/O. */
	enabled = vm_object_registry_lock();

	cutoff = object_registry_generation;
	resume = 0;
	if (limited && mount != NULL)
		resume = mount->m_sync_resume;

	vm_object_registry_unlock(enabled);

	/* Discards a stale resume point at or past the captured frontier. */
	if (resume >= cutoff)
		resume = 0;

	/*
	 * A pass with a saved resume point below cutoff visits (resume, cutoff]
	 * first and then (0, resume], visiting each published object at most once.
	 */
	if (resume != 0) {
		cursor = resume;
		upper = cutoff;
		wrapped = 0;
	} else {
		cursor = 0;
		upper = cutoff;
		wrapped = 1;
	}

	/* Initializes the pass counters before inspecting any file. */
	failing_ms = 0;
	first_error = 0;

	/*
	 * Pins only the next inode, allowing each completed object to retire
	 * normally.
	 */
	for (;;) {
		inode = NULL;
		next = UINT64_MAX;
		what = 0;
		enabled = vm_object_registry_lock();
		if (walk.number != 0) {
			/* A shutdown's walk chooses its file and marks it here. */
			object = pick_object(mount, cutoff, &walk);
			if (object != NULL) {
				if (object->shutdown_tries == 0)
					what |= SHUTDOWN_FILE_FRESH;
				object->shutdown_pass = walk.number;
				object->shutdown_tries++;
				inode = object->inode;

				/* A file with a page to write is one the screen counts as left. */
				irq = spin_lock_irqsave(&object->lock);
				if (object->dirty_pages != NULL)
					what |= SHUTDOWN_FILE_DIRTY;
				spin_unlock_irqrestore(&object->lock, irq);
			}
		} else {
			for (object = shared_objects; object != NULL; object = object->next) {
				/* Skips what this pass has done, or outside this interval. */
				if (object->registry_generation <= cursor ||
				    object->registry_generation > upper ||
				    object->registry_generation > next || object->inode == NULL)
					continue;

				/* Skips an object outside the mount the caller named. */
				if (mount != NULL && object->inode->i_mount != mount)
					continue;
				if (mount == NULL && vm_object_mount_reserved(object))
					continue;

				/*
				 * A background pass leaves an object with nothing to
				 * write, unless its file has lost its last name and the
				 * cache of it has to go (below).
				 */
				if (lean && !vm_object_inode_unnamed(object->inode)) {
					irq = spin_lock_irqsave(&object->lock);
					idle = !object_has_writeback_locked(object);
					spin_unlock_irqrestore(&object->lock, irq);
					if (idle && object->write_file == NULL &&
					    (object->flags & VM_OBJECT_RETAINED_WRITEBACK) == 0)
						continue;
				}
				next = object->registry_generation;
				inode = object->inode;
			}
		}

		/* Pins the chosen inode, wraps to the first interval, or stops when none is left. */
		if (inode != NULL)
			inode_ref(inode);
		vm_object_registry_unlock(enabled);
		if (inode == NULL) {
			/* Wraps to the first interval once the tail past resume finishes. */
			if (!wrapped) {
				wrapped = 1;
				cursor = 0;
				upper = resume;
				continue;
			}

			/* Ends the pass once every interval is exhausted. */
			break;
		}

		/*
		 * Retains the first failure while independent owners still get
		 * a drain attempt.
		 */
		cursor = next;

		/* A writer's pass that somebody waits for leaves the rest to them. */
		ends = 0;
		if (writeback_pass_ends != NULL)
			ends = writeback_pass_ends();
		if (ends) {
			inode_release(inode);
			return EAGAIN;
		}

		started = clock_ticks();
		error = sync_inode_flags(inode, scratch, capacity, flags);

		/* Names a file whose sync took long, with the mount it is on. */
		took_ms = kern_ticks_to_ms(slow_report_ticks(started, clock_ticks()));
		if (slow_report_reached(took_ms, VM_OBJECT_SYNC_SLOW_INODE_MS)) {
			mount_path = "none";
			if (inode->i_mount != NULL)
				mount_path = inode->i_mount->m_path;
			kern_logf("vm: the sync of inode %llu on %s took %llu ms (error %d)\n",
				  (unsigned long long)inode->i_ino,
				  mount_path,
				  (unsigned long long)took_ms,
				  error);
		}
		if (error == EBUSY && lean) {
			/* A busy file waits for the pass that comes back for it. */
			if (busy != NULL)
				(*busy)++;
			error = 0;
		}

		/*
		 * A removed file's cache goes once it is idle: it would keep the
		 * file's storage, and the removal's own discard finds it busy
		 * when it comes while a pass like this one holds it.
		 */
		if (error == 0 && vm_object_inode_unnamed(inode))
			(void)vm_object_cache_discard_inode(inode);
		inode_release(inode);
		if (error != 0 && first_error == 0)
			first_error = error;

		/*
		 * A recorded pass outside a shutdown stops once failing files
		 * have spent its budget, saving where to resume on the next pass.
		 */
		if (limited && error != 0) {
			/* Adds the time spent on this failed file without overflowing. */
			if (took_ms >= UINT64_MAX - failing_ms)
				failing_ms = UINT64_MAX;
			else
				failing_ms += took_ms;

			/* Ends the pass once failing files have used up the budget. */
			if (failing_ms >= VM_OBJECT_SYNC_MOUNT_FAILING_MS) {
				/* Records the last file examined so the next sync resumes past it. */
				if (mount != NULL) {
					enabled = vm_object_registry_lock();

					mount->m_sync_resume = cursor;

					vm_object_registry_unlock(enabled);
				}

				/* Logs once that this mount sync stopped short. */
				mount_path = "none";
				if (mount != NULL)
					mount_path = mount->m_path;
				kern_logf("vm: the sync of %s stopped after %llu ms of failing files (error %d)\n",
					  mount_path,
					  (unsigned long long)failing_ms,
					  first_error);

				/* Reports the first failure seen before the budget ran out. */
				return first_error;
			}
		}

		/* Says what the walk knows of the file it synced. */
		if (walk.number != 0)
			what = walk_marks(mount, cutoff, &walk, what, error);

		/* A shutdown ends the pass of a volume new to failing, or one it gives up. */
		over = 0;
		if (shutdown_limit_file != NULL)
			over = shutdown_limit_file(mount, error, what);
		if (over)
			return first_error;
	}

	/* A full recorded pass resets the resume point so the next sync starts at the beginning. */
	if (limited && mount != NULL) {
		enabled = vm_object_registry_lock();

		mount->m_sync_resume = 0;

		vm_object_registry_unlock(enabled);
	}

	/* Reports the first failure. */
	if (first_error != 0)
		return first_error;

	/* Succeeded. */
	return 0;
}

/*
 * Chooses the file a shutdown's walk takes next, NULL when none is left.  The
 * caller holds the registry lock and marks the file.
 */
static struct vm_object *
pick_object(
	struct mount *mount,
	uint64_t cutoff,
	struct vm_object_shutdown_walk *walk)
{
	struct vm_object *object;
	struct vm_object *retry;
	struct vm_object *untried;
	struct vm_object *tried;
	unsigned long irq;
	int takes;
	int better;
	int left;

	retry = NULL;
	untried = NULL;
	tried = NULL;

	/* Looks for the next file of each group in one walk of the registry. */
	for (object = shared_objects; object != NULL; object = object->next) {
		/* Skips a file the walk has taken, or that is not its own. */
		takes = walk_takes(object, mount, cutoff, walk->number);
		if (!takes)
			continue;

		/* A file never tried: the oldest, or the newest after a failure of one. */
		if (object->shutdown_tries == 0) {
			if (untried == NULL)
				untried = object;
			else if (walk->from_new && object->registry_generation > untried->registry_generation)
				untried = object;
			else if (!walk->from_new && object->registry_generation < untried->registry_generation)
				untried = object;
			continue;
		}

		/* A tried file, for the last group: the oldest. */
		if (tried == NULL || object->registry_generation < tried->registry_generation)
			tried = object;

		/* A retried one has something left to write. */
		if (walk->retries == 0)
			continue;
		irq = spin_lock_irqsave(&object->lock);

		left = object_left_locked(object);

		spin_unlock_irqrestore(&object->lock, irq);

		/* Keeps the better of the ones to retry. */
		if (!left)
			continue;
		better = retry_better(object, retry, walk->retries);
		if (better)
			retry = object;
	}

	/* A retried file goes first where the walk retries first, or nothing is left untried. */
	walk->first_retry = 0;
	if (retry != NULL && (walk->retry_first || untried == NULL)) {
		walk->retries--;
		if (walk->retries == 1)
			walk->first_retry = 1;
		return retry;
	}
	walk->retry_first = 0;

	/* A file never tried goes before the tried ones left. */
	if (untried != NULL)
		return untried;

	/* Succeeded: a tried file, or NULL when the walk has taken every file. */
	return tried;
}

/* Tells whether a walk has still to take a file of the mount it goes over. */
static int
walk_takes(
	const struct vm_object *object,
	const struct mount *mount,
	uint64_t cutoff,
	unsigned number)
{
	/* A file of this mount. */
	if (object->inode == NULL || object->inode->i_mount != mount)
		return 0;

	/* One published before the pass began. */
	if (object->registry_generation > cutoff)
		return 0;

	/* One the walk has not taken. */
	if (object->shutdown_pass == number)
		return 0;

	/* Succeeded: the walk has still to take it. */
	return 1;
}

/*
 * Tells whether a tried file goes before the best one to retry so far: fewer
 * tries first, and among equals the newest for the first retry and the oldest
 * for the second.
 */
static int
retry_better(
	const struct vm_object *object,
	const struct vm_object *best,
	unsigned retries)
{
	/* The first one found. */
	if (best == NULL)
		return 1;

	/* The one tried the fewest times. */
	if (object->shutdown_tries != best->shutdown_tries) {
		if (object->shutdown_tries < best->shutdown_tries)
			return 1;
		return 0;
	}

	/* The second retry takes the oldest of them. */
	if (retries == 1) {
		if (object->registry_generation < best->registry_generation)
			return 1;
		return 0;
	}

	/* The first takes the newest. */
	if (object->registry_generation > best->registry_generation)
		return 1;

	/* Succeeded: the one so far stays. */
	return 0;
}

/*
 * Completes what the limit is told of the file the walk synced.  The marks
 * given say what the file was when it was taken; after a failure it adds
 * whether files are left for the walk, and whether this was the first retried
 * one.  A failure of a file never tried turns the walk to the other end of
 * those left.
 */
static unsigned
walk_marks(
	struct mount *mount,
	uint64_t cutoff,
	struct vm_object_shutdown_walk *walk,
	unsigned what,
	int error)
{
	int more;

	/* Nothing more is asked after a file that was written. */
	if (error == 0)
		return what;

	/* Files left to write let the volume rest rather than be given up. */
	more = walk_has_more(mount, cutoff, walk->number);
	if (more) {
		what |= SHUTDOWN_FILE_MORE;
		if (walk->first_retry)
			what |= SHUTDOWN_FILE_RETRY;
	}

	/* Steps out of a run of broken files never tried. */
	if ((what & SHUTDOWN_FILE_FRESH) != 0)
		walk->from_new = !walk->from_new;

	/* Succeeded: what is known of the failed file. */
	return what;
}

/*
 * Tells whether a file the walk has not taken still has something to write: one
 * never tried may have a mapping's stores, one tried has what it left.
 */
static int
walk_has_more(
	struct mount *mount,
	uint64_t cutoff,
	unsigned number)
{
	struct vm_object *object;
	unsigned long irq;
	bool enabled;
	int takes;
	int has;

	/* Looks at each file the walk has still to take until one has something. */
	has = 0;
	enabled = vm_object_registry_lock();

	for (object = shared_objects; object != NULL && !has; object = object->next) {
		takes = walk_takes(object, mount, cutoff, number);
		if (!takes)
			continue;

		irq = spin_lock_irqsave(&object->lock);

		if (object->shutdown_tries == 0)
			has = object_has_writeback_locked(object);
		else
			has = object_left_locked(object);

		spin_unlock_irqrestore(&object->lock, irq);
	}

	vm_object_registry_unlock(enabled);

	/* Succeeded: whether any is left. */
	return has;
}

/*
 * Tells whether a file that was tried still has bytes to write: a dirty page
 * or a failed write-back.  A shared mapping left open does not count, as the
 * sync wrote what it had stored.  The caller holds the object lock.
 */
static int
object_left_locked(
	struct vm_object *object)
{
	/* A page still to be written. */
	if (object->dirty_pages != NULL)
		return 1;

	/* A write-back that failed. */
	if (object->writeback_error != 0)
		return 1;

	/* Succeeded: it left nothing. */
	return 0;
}

/*
 * Tests whether an object has bytes a write-back may have to write: a
 * dirty page, a page a shared mapping may have stored into, or a failed
 * write-back to retry.  The caller holds the object lock.
 */
static int
object_has_writeback_locked(
	struct vm_object *object)
{
	return object->dirty_pages != NULL || object->store_mapped != 0 ||
	    object->writeback_error != 0;
}

/*
 * Remembers the first writeback error; the caller holds the object lock.
 */
void
vm_object_record_writeback_error_locked(
	struct vm_object *object,
	int error)
{
	if (error == 0)
		return;

	/* Keeps the first failure. */
	if (object->writeback_error == 0)
		object->writeback_error = error;

	/* Keeps failed dirty ownership observable after another descriptor retries it. */
	record_failure(object, error);
}

/*
 * Writes a page's data to the backend through the writeback file.
 */
int
vm_object_write_page_data(
	struct vm_object *object,
	struct vm_object_page *page,
	off_t logical_size,
	int inode_io_owned)
{
	struct file_io io;
	size_t length;
	ssize_t count;
	unsigned io_flags;
	int stored;
	int error;

	/* Only a writable object can write back. */
	if (object->write_file == NULL)
		return EACCES;
	if (page->offset < 0)
		return EIO;

	/* Truncate already discarded full pages beyond the new EOF. */
	if (page->offset >= logical_size)
		return 0;

	length = (size_t)(logical_size - page->offset);
	if (length > PAGE_SIZE)
		length = PAGE_SIZE;

	/* Writes as a content change, inside the caller's inode I/O when owned. */
	io_flags = FILE_IO_VM_OBJECT | FILE_IO_CONTENT_CHANGE | FILE_IO_DRAIN;
	if (inode_io_owned)
		io_flags |= FILE_IO_INODE_IO_OWNED;

	/* Learns whether a store through a mapping changed the page. */
	stored = run_stored(object, &page, 1);

	error = file_io_begin(object->write_file, FILE_IO_PWRITE, page->offset, io_flags, &io);
	if (error != 0)
		return error;

	/* Leaves the file's times to the write() that put the bytes in the cache. */
	if (!stored)
		io.keep_times = 1;

	io.context.content_generation = page->write_dirty_generation;
	count = transfer_whole(&io, hal_pmem_to_kernel(page->pmem.paddr), length);
	file_io_end(&io);

	/* Reports why the page could not be written. */
	if (count < 0)
		return (int)-count;

	/* Succeeded. */
	return 0;
}

/*
 * Revokes, writes back, and optionally invalidates the pages of a range.
 */
int
vm_object_sync_range_internal(
	struct vm_object *object,
	off_t offset,
	size_t size,
	int flags,
	int detaching,
	int resize_owner,
	off_t resize_target)
{
	int error;

	/* Preserves the ordinary entry point without reserving a second payload. */
	error = vm_object_sync_range_buffer(object, offset, size, flags, detaching,
					    resize_owner, resize_target, NULL, 0, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Indexes resident dirty data, excluding resize-orphaned storage.
 */
void
vm_object_page_dirty_link(
	struct vm_object_page *page)
{
	/*
	 * Leaves clean, already indexed and orphaned descriptors out of
	 * publication.
	 */
	if (page->dirty_linked ||
	    (page->flags & VM_OBJECT_PAGE_DIRTY) == 0 ||
	    (page->flags & VM_OBJECT_PAGE_ORPHANED) != 0)
		return;

	/*
	 * Adds membership without scanning or sorting other resident pages.
	 *
	 * The page goes to the head of the owner's dirty list: its previous
	 * link is cleared, its next link takes what the head held, the old
	 * head points back at it when there was one, and the owner's head
	 * becomes this page.  The membership flag then records that the page
	 * is on the list, so a second mark does nothing.
	 */
	page->dirty_previous = NULL;
	page->dirty_next = page->owner->dirty_pages;
	if (page->dirty_next != NULL)
		page->dirty_next->dirty_previous = page;
	page->owner->dirty_pages = page;
	page->dirty_linked = 1;

	/* Widens the offsets the dirty pages lie within to take this one. */
	if (page->dirty_next == NULL) {
		page->owner->dirty_low = page->offset;
		page->owner->dirty_high = page->offset + (off_t)PAGE_SIZE;
	} else {
		if (page->offset < page->owner->dirty_low)
			page->owner->dirty_low = page->offset;
		if (page->offset + (off_t)PAGE_SIZE > page->owner->dirty_high)
			page->owner->dirty_high = page->offset + (off_t)PAGE_SIZE;
	}
}

/*
 * Removes writeback membership before a clean transition, orphan or retirement.
 */
void
vm_object_page_dirty_unlink(
	struct vm_object_page *page)
{
	/*
	 * Accepts never-dirty and already detached pages without touching their
	 * owner.
	 */
	if (!page->dirty_linked)
		return;

	/*
	 * Repairs the owner list before the descriptor may leave its resident
	 * index.
	 */
	if (page->dirty_previous != NULL)
		page->dirty_previous->dirty_next = page->dirty_next;
	else
		page->owner->dirty_pages = page->dirty_next;

	/* Closes the list from the other side as well. */
	if (page->dirty_next != NULL)
		page->dirty_next->dirty_previous = page->dirty_previous;

	/* Leaves the page off the list and records that it is off it. */
	page->dirty_previous = NULL;
	page->dirty_next = NULL;
	page->dirty_linked = 0;

	/* An empty list has no offsets left for a dirty page. */
	if (page->owner->dirty_pages == NULL) {
		page->owner->dirty_low = 0;
		page->owner->dirty_high = 0;
	}
}

/*
 * Advances dirty content and publishes eligible membership as one owner
 * transition.
 */
void
vm_object_page_dirty_mark(
	struct vm_object_page *page)
{
	/* A page that has been written is no longer a prefetch of the file. */
	vm_object_prefetch_retire(page);

	/* New contents are not yet in step with the instruction stream. */
	vm_object_page_isync_drop(page);

	/* Records the new contents as not yet written back. */
	page->flags |= VM_OBJECT_PAGE_DIRTY;

	/* Stamps the change, so a write-back knows what it cleaned. */
	page->dirty_generation = vm_object_next_generation(page->owner);

	/* Publishes the page to the owner's dirty list. */
	vm_object_page_dirty_link(page);
}

/*
 * Records a store through a mapping into a page: the page is dirty, its
 * write-back stamps the file's modification time, and its file's set-id
 * bits are cleared when it is written back.
 *
 * The caller holds the owner's lock.
 */
void
vm_object_page_store_mark(
	struct vm_object_page *page)
{
	/* Leaves the new contents for the next write-back. */
	vm_object_page_dirty_mark(page);

	/*
	 * A store changes the file without a write() to stamp its times, so
	 * STORED tells the write-back that carries the page to stamp them.
	 */
	page->flags |= VM_OBJECT_PAGE_STORED;

	/* A store has no credential, so its write-back judges it as unprivileged. */
	vfs_note_mapped_store(page->owner->inode);
}

/*
 * Drains the captured range while using the supplied worker reserve when
 * present.  With a part, which comes with the whole object as the range, it
 * drains only the next part and moves the part on.
 */
static int
vm_object_sync_range_buffer(
	struct vm_object *object,
	off_t offset,
	size_t size,
	int flags,
	int detaching,
	int resize_owner,
	off_t resize_target,
	void *scratch,
	size_t capacity,
	struct vm_object_sync_part *part)
{
	struct vm_object_page *page;
	struct vm_object_page *next;
	struct vm_object_page *retired;
	off_t write_limit;
	uint64_t start;
	uint64_t end;
	uint64_t position;
	uint64_t scan;
	uint64_t sync_generation;
	uint64_t sequence;
	unsigned long irq;
	int first_error;
	int selected_write;
	int retry_writeback;
	int held_inode_io;
	int transaction_active;
	int error;
	struct vm_object_page *candidate;
	int has_mappings;
	int wait_for_page;
	int dirty;
	int barrier;
	int try_lock;
	int recorded;
	int unrecorded;
	int background;
	int passes;
	int recorded_error;
	int given_up;
	int durable;
	int lean;
	int store_mapped;
	int yield;
	unsigned skipped;
	unsigned taken;
	uint64_t scan_start;
	uint64_t scan_end;
	uint64_t taken_low;
	uint64_t taken_high;
	uint64_t written_end;
	uint64_t settling;
	uint32_t observed;
	unsigned dropped;
	int drop_behind;
	int keep_mapped;
	struct slow_report_gate wait_gate;
	uint64_t wait_started;
	uint64_t wait_now;
	uint64_t waited_ms;
	off_t waited_offset;
	unsigned waited_flags;
	unsigned waited_holds;
	unsigned waited_pins;
	int waiting;

	retired = NULL;
	dropped = 0;
	written_end = 0;
	durable = 0;
	waiting = 0;
	wait_started = 0;
	waited_offset = 0;
	wait_gate.last_ms = 0;
	wait_gate.armed = 0;
	first_error = 0;
	selected_write = 0;
	held_inode_io = 0;

	/* Takes the internal flags off the msync() ones. */
	barrier = (flags & VM_OBJECT_SYNC_NO_BARRIER) == 0;
	try_lock = (flags & VM_OBJECT_SYNC_TRY) != 0;
	recorded = (flags & VM_OBJECT_SYNC_RECORDED) != 0;
	background = (flags & VM_OBJECT_SYNC_BACKGROUND) != 0;
	flags &= ~(VM_OBJECT_SYNC_NO_BARRIER | VM_OBJECT_SYNC_TRY | VM_OBJECT_SYNC_RECORDED |
	    VM_OBJECT_SYNC_BACKGROUND);

	/* Rejects a call that names no object to sync. */
	if (object == NULL)
		return EINVAL;

	/* Rejects an offset before the start of the object. */
	if (offset < 0)
		return EINVAL;

	/* Rejects an empty range. */
	if (size == 0)
		return EINVAL;

	/* Rejects a flag this call does not define. */
	if ((flags & ~(MS_ASYNC | MS_INVALIDATE | MS_SYNC)) != 0)
		return EINVAL;

	/* Rejects a call that says neither whether to wait nor not to. */
	if ((flags & (MS_ASYNC | MS_SYNC)) == 0)
		return EINVAL;

	/* Rejects a call that asks both to wait and not to. */
	if ((flags & (MS_ASYNC | MS_SYNC)) == (MS_ASYNC | MS_SYNC))
		return EINVAL;

	/* offset zero plus SIZE_MAX is the internal full-object sentinel. */
	start = (uint64_t)offset;
	if (start == 0 && size == SIZE_MAX) {
		end = UINT64_MAX;
	} else {
		end = start + size;
		if (end < start)
			end = UINT64_MAX;
	}

	(void)resize_target;

	/* A part goes on where the one before it ended, and is the last unless it finds otherwise. */
	if (part != NULL) {
		start = part->position;
		part->more = 0;
	}

	/* An ordinary sync holds the inode's I/O lock outside any transaction. */
	if (!resize_owner && object->inode != NULL) {
		for (;;) {
			/* Takes the lock, or gives up when asked not to wait. */
			if (!try_lock)
				mutex_lock(&object->inode->i_io_lock);
			else if (!mutex_trylock(&object->inode->i_io_lock))
				return EBUSY;

			irq = spin_lock_irqsave(&object->lock);
			transaction_active = (object->flags & (VM_OBJECT_RESIZING | VM_OBJECT_CONTENT)) != 0;
			spin_unlock_irqrestore(&object->lock, irq);

			if (!transaction_active)
				break;

			mutex_unlock(&object->inode->i_io_lock);

			/* A caller that may not wait gives up on a transaction under way. */
			if (try_lock)
				return EBUSY;

			/* Waits out the transaction and takes the lock again. */
			error = vm_object_wait_resize(object);
			if (error != 0)
				return error;
		}

		held_inode_io = 1;
	}

	/*
	 * A pass that only writes back leaves the pages mapped, without
	 * store, so that a program does not fault all of them in again after
	 * each pass.  Under cache pressure it takes the mappings off, as the
	 * pages can leave the cache only without them.
	 */
	drop_behind = drop_behind_wanted();

	/* Samples the end of file and starts a sync generation. */
	irq = spin_lock_irqsave(&object->lock);

	write_limit = object->logical_size;

	/* The first part finds where the file ends, the page of its last byte included. */
	if (part != NULL) {
		if (part->end == 0) {
			part->end = (uint64_t)object->logical_size + PAGE_SIZE - 1U;
			part->end -= part->end % PAGE_SIZE;
			if (object->dirty_pages != NULL && (uint64_t)object->dirty_high > part->end)
				part->end = (uint64_t)object->dirty_high;
		}

		end = part->end;
	}

	if (resize_owner && (object->flags & VM_OBJECT_RESIZING) == 0)
		HAL_FATAL("VM resize writeback without transaction ownership");

	/* A detaching object must have no mapping left anywhere. */
	if (detaching) {
		/* Traps on the first page a mapping still refers to. */
		for (page = vm_object_page_at_or_after(object, 0);
		     page != NULL;
		     page = vm_object_page_after(object, page)) {
			if (page->mappings != NULL || page->mapping_count != 0)
				HAL_FATAL("detaching VM object still has reverse mappings");
		}
	}

	/* Stamps this pass, so a page is taken at most once by it. */
	sync_generation = vm_object_next_generation(object);

	/*
	 * A pass that only writes back (no invalidation, resize or teardown)
	 * leaves alone a page that is clean and that no mapping can store
	 * into: there is nothing in it to write, and taking it would only
	 * cost the time of every resident page of a large cache.  Without a
	 * shared mapping that may store, the pages to write are the dirty
	 * ones, which lie within the dirty list's offsets.
	 */
	lean = !detaching && !resize_owner && (flags & MS_INVALIDATE) == 0;
	keep_mapped = lean && !drop_behind;
	store_mapped = object->store_mapped != 0;
	scan_start = start;
	scan_end = end;
	if (lean && !store_mapped) {
		if (object->dirty_pages == NULL) {
			scan_end = scan_start;
		} else {
			if ((uint64_t)object->dirty_low > scan_start)
				scan_start = (uint64_t)object->dirty_low;
			if ((uint64_t)object->dirty_high < scan_end)
				scan_end = (uint64_t)object->dirty_high;
			if (scan_end < scan_start)
				scan_end = scan_start;
		}
	}

	spin_unlock_irqrestore(&object->lock, irq);

	/*
	 * Revoke every resident page in the range, or the stores into it,
	 * before deciding whether it is dirty.  BUSY excludes pin copies and new fault publication
	 * while the mappings are revoked; draining the non-pin holds closes
	 * the pre-existing fault/publish window.  After the revoke, WRITEBACK
	 * alone keeps a store from the page until the pass lets it go.
	 *
	 * The pass walks the range in offset order through the page index and
	 * resumes after the page it took last.  Searching the whole
	 * page list from its head for every page made a sync quadratic in the
	 * resident pages: a 3 GiB file kept the shutdown's sync running for
	 * hours.
	 */
	position = scan_start - scan_start % PAGE_SIZE;
	taken_low = UINT64_MAX;
	taken_high = 0;
	taken = 0;
	for (;;) {
		/* Ends a part that has its pages; the next one goes on from here. */
		if (part != NULL && part->most != 0 && taken == part->most) {
			part->position = position;
			part->more = 1;
			break;
		}

		candidate = NULL;
		has_mappings = 0;
		wait_for_page = 0;
		yield = 0;
		dirty = 0;
		observed = 0;
		skipped = 0;

		/* Looks for the next page of the range this pass has not taken. */
		irq = spin_lock_irqsave(&object->lock);
		scan = position;
		for (;;) {
			/* Finds the first resident page at or after the search point. */
			page = vm_object_page_at_or_after(object, scan);
			if (page == NULL)
				break;

			/* A page past the range, or one without an offset, ends the search. */
			if (page->offset < 0 || (uint64_t)page->offset >= scan_end) {
				page = NULL;
				break;
			}

			/* Moves the search point past this page whatever is decided about it. */
			scan = (uint64_t)page->offset + PAGE_SIZE;

			/* Skips a page outside the range this call names. */
			if (!vm_object_page_overlaps(page, start, end))
				continue;

			/* Skips a page this pass has already taken. */
			if (page->write_generation == sync_generation)
				continue;

			/*
			 * Leaves a clean page no mapping can store into, letting
			 * the lock go now and then over a long run of them.
			 */
			if (lean && (page->flags & VM_OBJECT_PAGE_DIRTY) == 0 &&
			    (page->mapping_count == 0 || !object->store_mapped)) {
				if (++skipped < VM_OBJECT_SYNC_SKIP_RUN)
					continue;
				yield = 1;
				break;
			}

			/*
			 * Leaves a page that a read is still filling to that read
			 * when this pass holds the inode's I/O lock.  A fill
			 * (BUSY with FILL) takes the same lock to read the
			 * backend, so waiting for it here would wait forever
			 * (BUG-082).  Until the fill publishes the page it is
			 * clean and unmapped: there is nothing in it for this
			 * pass to revoke or write.
			 */
			if (held_inode_io &&
			    (page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_FILL)) ==
			    (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_FILL))
				continue;

			/* Waits out a page another transaction owns or is writing. */
			if ((page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK)) != 0) {
				wait_for_page = 1;
				break;
			}

			/*
			 * Waits out a page a reader other than a pin still holds.
			 * A pin is not waited for, by an invalidating sync
			 * either: it may last as long as a program runs from
			 * the page, or wait for the I/O lock this pass holds.
			 */
			if (page->hold_count != page->pin_count) {
				wait_for_page = 1;
				break;
			}

			candidate = page;
			break;
		}

		/* Lets the lock go after a long run of pages left alone, and goes on after them. */
		if (yield) {
			position = scan;
			spin_unlock_irqrestore(&object->lock, irq);
			continue;
		}

		/* Sleeps until a page that is still busy reports progress. */
		if (wait_for_page) {
			/* Notes the page and what holds it, for the line a long wait writes. */
			waited_flags = (unsigned)page->flags;
			waited_holds = (unsigned)page->hold_count;
			waited_pins = (unsigned)page->pin_count;
			if (!waiting || waited_offset != page->offset) {
				waiting = 1;
				waited_offset = page->offset;
				wait_started = clock_ticks();
				wait_gate.last_ms = 0;
				wait_gate.armed = 0;
			}

			/*
			 * Wakes now and then, so that a page that never frees
			 * is named; the page is looked at again either way.
			 */
			sequence = waitq_sequence(&object->page_waitq);
			error = waitq_sleep(&object->page_waitq, &object->lock, sequence,
			    clock_ticks() + kern_ms_to_ticks(VM_OBJECT_SYNC_PAGE_WAIT_MS), 0);
			if (error != 0 && error != EAGAIN && error != ETIMEDOUT) {
				first_error = error;
				spin_unlock_irqrestore(&object->lock, irq);
				break;
			}

			spin_unlock_irqrestore(&object->lock, irq);

			/* Names a page this pass has waited long for, once in a while. */
			wait_now = clock_ticks();
			waited_ms = kern_ticks_to_ms(slow_report_ticks(wait_started, wait_now));
			if (slow_report_reached(waited_ms, VM_OBJECT_SYNC_PAGE_WAIT_MS) &&
			    slow_report_gate_admit(&wait_gate, kern_ticks_to_ms(wait_now), VM_OBJECT_SYNC_PAGE_WAIT_MS)) {
				kern_logf("vm: a sync has waited %llu ms for the page at offset %llu of inode %llu (flags %x, holds %u, pins %u)\n",
					  (unsigned long long)waited_ms,
					  (unsigned long long)waited_offset,
					  object->inode != NULL ? (unsigned long long)object->inode->i_ino : 0ULL,
					  waited_flags,
					  waited_holds,
					  waited_pins);
			}
			continue;
		}

		/* A page that is free again ends the wait for the one before. */
		waiting = 0;

		/* Ends the pass once the range holds no untaken page. */
		if (candidate == NULL) {
			spin_unlock_irqrestore(&object->lock, irq);
			break;
		}

		/* Takes the page out of service for this sync generation. */
		candidate->flags |= VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK;
		candidate->write_generation = sync_generation;
		has_mappings = candidate->mapping_count != 0;
		if ((uint64_t)candidate->offset < taken_low)
			taken_low = (uint64_t)candidate->offset;
		taken_high = (uint64_t)candidate->offset + PAGE_SIZE;
		taken++;

		/* The next search starts after the page just taken. */
		position = (uint64_t)candidate->offset + PAGE_SIZE;

		spin_unlock_irqrestore(&object->lock, irq);

		/*
		 * Revokes the mappings, or only their stores when the page
		 * stays in service, and writes the page back when dirty.
		 */
		if (has_mappings) {
			if (vmspace_object_page_revoke == NULL ||
			    vmspace_object_page_write_protect == NULL)
				first_error = EOPNOTSUPP;
			else if (keep_mapped)
				first_error = vmspace_object_page_write_protect(candidate, &observed);
			else
				first_error = vmspace_object_page_revoke(candidate,
				    &observed);
		}

		/* Folds the revoked hardware state into the page's dirty record. */
		irq = spin_lock_irqsave(&object->lock);

		if ((observed & HAL_SPACE_PAGE_DIRTY) != 0) {
			vm_object_page_store_mark(candidate);
		}

		dirty = (candidate->flags & VM_OBJECT_PAGE_DIRTY) != 0;
		candidate->write_dirty_generation = candidate->dirty_generation;

		/*
		 * A pass that only writes back gives the page to readers once
		 * its mappings are revoked, keeping it under write-back alone:
		 * a reader may hold it, copy out of it and map it where the
		 * mapping cannot store, while a writer, a store-capable fault,
		 * a pin's write, another sync and reclaim still wait for the
		 * write-back to end, so the bytes stay as they are until this
		 * pass lets the page go.  Without it a cat of a file just
		 * written waited for the whole write-back of the file.  A pass
		 * that invalidates, resizes or tears down keeps the page busy,
		 * because it takes the page out afterwards and no new holder
		 * or mapping may come meanwhile.  The queue is woken only when
		 * a sleeper waits for a busy state alone: the others wait for
		 * the write-back to end and would only sleep again.
		 */
		if (lean) {
			candidate->flags &= ~VM_OBJECT_PAGE_BUSY;
			if (object->busy_waiters != 0)
				waitq_wake_all(&object->page_waitq);
		}

		spin_unlock_irqrestore(&object->lock, irq);

		/* Notes that a file-backed dirty page has to be written. */
		if (first_error == 0 && dirty &&
		    (object->flags & VM_OBJECT_ANONYMOUS) == 0) {
			selected_write = 1;
		}

		/* Preserves the first failure before a later revoke can overwrite it. */
		if (first_error != 0)
			break;
	}

	/* Writes immutable adjacent dirty pages as bounded backend transactions. */
	if (first_error == 0 && selected_write) {
		first_error = write_dirty_pages(object,
						sync_generation,
						taken_low,
						taken_high,
						write_limit,
						!resize_owner,
						barrier ? VM_OBJECT_SYNC_FAILING_MS : VM_OBJECT_SYNC_FAILING_BRIEF_MS,
						scratch,
						capacity,
						&written_end);
	}

	/*
	 * Notes an earlier failure the object is still carrying, and whether it
	 * is all that is left: the failure was recorded and there are no bytes
	 * left to write, so a barrier that finds the volume stopped may let the
	 * object's copy of it go, whatever it was.  Notes as well, after the
	 * writes and before the barrier, what the barrier will cover.
	 */
	irq = spin_lock_irqsave(&object->lock);

	settling = object->unsettled;
	retry_writeback = object->writeback_error != 0;
	given_up = 0;
	if (!selected_write &&
	    object->dirty_pages == NULL &&
	    object->writeback_error != 0)
		given_up = 1;

	spin_unlock_irqrestore(&object->lock, irq);

	/* A resize that fails leaves the file as it was, with every page still to write. */
	if (resize_owner)
		written_end = 0;

	/*
	 * Resize writeback is immediately followed by its serialized
	 * mutation; ordinary sync/final-put waits for the backend's
	 * durability barrier.  A pass that could not write some of its pages
	 * goes without it: the barrier could make a journal settle the blocks
	 * those pages were to fill, on the disk that just refused them.  The
	 * pages it did write go clean, and the object carries the failure: the
	 * next sync that returns 0 has waited for the barrier first, even with
	 * nothing left to write.  Only a pass without a barrier that writes the
	 * rest ends that, as it does for any page it writes by itself.
	 */
	if (barrier && !resize_owner && (selected_write || retry_writeback) && first_error == 0) {
		if (object->write_file == NULL) {
			/*
			 * Nothing was opened for writing, so the data this
			 * pass wrote out cannot be made durable.
			 */
			error = EACCES;
		} else {
			/* Waits until the device holds what was written. */
			error = run_barrier(object, object->write_file);

			/* Only a barrier that went well covers what had gone clean. */
			if (error == 0)
				durable = 1;
		}

		/*
		 * A volume that takes no writes any more refuses its barrier
		 * for good.  An object with nothing left to write lets its old
		 * failure go here, or its mount could never be unmounted; the
		 * caller finds the failure in the mount's record.
		 */
		if (error == EROFS &&
		    recorded &&
		    given_up)
			error = 0;

		/* Bytes that may not be durable are written again. */
		if (error != 0) {
			first_error = error;
			written_end = 0;
		}
	}

	/*
	 * Decides, before the object lock, whether the pages this pass wrote
	 * leave the cache with it.  Only global reclaim frees clean pages
	 * otherwise, and it passes over an object while any operation is on
	 * it: an object a writer keeps writing to a slow device is under
	 * write-back all the time, so the pages it wrote would stay until the
	 * file is left alone, however full the cache.  A locked page stays.
	 */
	drop_behind = 0;
	if (first_error == 0 && !resize_owner && (flags & MS_INVALIDATE) == 0)
		drop_behind = drop_behind_wanted();

	/* Releases the pages, orphaning or retiring the ones a caller asked for. */
	irq = spin_lock_irqsave(&object->lock);

	/* A barrier that went well covers what had gone clean before it. */
	if (durable && object->settled < settling)
		object->settled = settling;

	/*
	 * Walks the range once in offset order, releasing every page this
	 * pass took and taking the ones that leave as orphans or retirements
	 * out of the index.  The pass took pages of the range only, and the
	 * next page is found before this one may leave the index.
	 */
	page = NULL;
	if (taken_low < taken_high)
		page = vm_object_page_at_or_after(object, taken_low);
	for (;
	     page != NULL && (uint64_t)page->offset < taken_high;
	     page = next) {
		/* Visits only the pages this sync generation took. */
		next = vm_object_page_after(object, page);
		if (page->write_generation != sync_generation)
			continue;

		/*
		 * Clears the dirty record of a page that was written and that
		 * nothing raced.  A failure of other pages does not keep it:
		 * a disk that fails now and then would otherwise have the
		 * whole file written over and over.
		 */
		if ((first_error == 0 || (uint64_t)page->offset < written_end) &&
		    (page->flags & VM_OBJECT_PAGE_WRITE_FAILED) == 0 &&
		    page->write_dirty_generation != 0 &&
		    page->dirty_generation == page->write_dirty_generation) {
			vm_object_clear_page_dirty_locked(page);
			page->write_failures = 0;
			page->write_limit = 0;

			/* No barrier covers this write: the next msync() waits for one. */
			if (!durable)
				object->unsettled++;
		}

		/*
		 * EROFS comes from a volume that stopped taking writes, which
		 * takes none until it is mounted again, and that forgets this
		 * cache.  A device that refuses writes by itself answers the
		 * same and is treated the same: its bytes are lost even if it
		 * takes writes again later.  A run given up at a time would
		 * keep the volume from being unmounted for as many syncs as
		 * there are runs, so every page of the pass is at its last
		 * failure.
		 */
		if (first_error == EROFS && (page->flags & VM_OBJECT_PAGE_DIRTY) != 0) {
			page->flags |= VM_OBJECT_PAGE_WRITE_FAILED;
			page->write_failures = VM_OBJECT_WRITE_FAILURES_MAX;
		}

		/*
		 * A page whose write has failed VM_OBJECT_WRITE_FAILURES_MAX
		 * times running is let go clean: the bytes are lost, and the
		 * failure stays recorded against the file and its mount, where
		 * fsync() and sync() report it.  Without it a disk that keeps
		 * failing would hold dirty pages until every writer waits.
		 * A write that fails for its own bytes is tried again in smaller
		 * batches, so that the pages around the bad ones are written
		 * before they reach their last failure.
		 */
		if ((page->flags & VM_OBJECT_PAGE_WRITE_FAILED) != 0) {
			page->flags &= ~VM_OBJECT_PAGE_WRITE_FAILED;
			if (page->write_failures < VM_OBJECT_WRITE_FAILURES_MAX)
				page->write_failures++;
			if (page->write_failures == VM_OBJECT_WRITE_FAILURES_MAX &&
			    (page->flags & VM_OBJECT_PAGE_DIRTY) != 0) {
				vm_object_clear_page_dirty_locked(page);
				page->write_failures = 0;
				page->write_limit = 0;
				dropped++;
			}
		}

		/* Puts the page back into service. */
		page->write_generation = 0;
		page->write_dirty_generation = 0;
		page->flags &= ~(VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK);

		/* A resize owner orphans a pinned page instead of releasing it. */
		if (first_error == 0 && resize_owner && page->pin_count != 0) {
			/*
			 * Traps unless the page is one an orphan may be made
			 * of: no mapping refers to it and the only holders
			 * left are its pins.
			 */
			if (page->mappings != NULL ||
			    page->mapping_count != 0 ||
			    page->hold_count != page->pin_count)
				HAL_FATAL("invalid VM resize orphan candidate");

			/* Moves it to the orphan list, out of the indexes. */
			vm_object_page_index_remove(object, page);
			vm_object_page_dirty_unlink(page);
			page->flags |= VM_OBJECT_PAGE_ORPHANED;
			page->next = object->orphan_pages;
			object->orphan_pages = page;

			continue;
		}

		/* MS_INVALIDATE retires a page nothing references any more. */
		if (first_error == 0 && (flags & MS_INVALIDATE) != 0) {
			/*
			 * Traps if a mapping or a holder other than a pin came
			 * back while this pass owned the page.
			 */
			if (page->mappings != NULL ||
			    page->mapping_count != 0 ||
			    page->hold_count != page->pin_count)
				HAL_FATAL("invalid VM invalidate retire candidate");

			/*
			 * A pinned page may not be dropped from under its pin,
			 * whether the pin was there before this pass or came
			 * while the pass owned the page.  The page holds what
			 * the file holds, as it is the file's one cached copy
			 * and has just been written if it was dirty, so it
			 * stays in service, clean.  A copy into it through the
			 * pin waited for the busy state and the write-back,
			 * under the object's lock held here, and makes the page
			 * dirty again for the next sync.
			 */
			if (page->pin_count != 0)
				continue;

			/*
			 * A page any space locked stays, clean.  A change of size
			 * takes it all the same: a page past the end or the old
			 * last page no longer holds what the file does, and the
			 * page that takes its place is marked as it enters.
			 */
			if (page->locked != 0 && !resize_owner)
				continue;

			/* Moves it to the list this call frees on the way out. */
			vm_object_page_index_remove(object, page);
			page->next = retired;
			retired = page;

			continue;
		}

		/*
		 * Under cache pressure a page this pass wrote leaves when it
		 * came out clean and nothing maps, holds, pins or locks it.  A pass
		 * that only writes back let readers hold, map and pin the page
		 * during the write, and one may still do so; the checks below
		 * keep such a page, and the object lock keeps a new user away
		 * until it is out of the index.  A page dirtied again during
		 * the write stays for the next pass.
		 */
		if (drop_behind &&
		    (page->flags &
		    ~(VM_OBJECT_PAGE_ERROR | VM_OBJECT_PAGE_ISYNCED)) == 0 &&
		    page->mappings == NULL &&
		    page->mapping_count == 0 &&
		    page->hold_count == 0 &&
		    page->pin_count == 0 &&
		    page->locked == 0) {
			vm_object_page_index_remove(object, page);
			page->next = retired;
			retired = page;

			continue;
		}
	}

	/*
	 * Records the failure once page retirement has run, so the outcome is
	 * strictly either: every unwritten page stayed dirty (a passing error
	 * or background shortage is not recorded against the file or mount),
	 * or dirty pages were given up (recorded as EIO if the error itself
	 * would otherwise pass or go unrecorded, so the loss is never silent).
	 */
	unrecorded = 0;
	if (background && first_error == ENOMEM)
		unrecorded = 1;
	recorded_error = first_error;
	if (dropped != 0) {
		passes = 0;
		if (io_error_passes != NULL)
			passes = io_error_passes(first_error);
		if (first_error == 0 || passes || unrecorded) {
			recorded_error = EIO;
			unrecorded = 0;
		}
	}
	if (recorded_error != 0 && !unrecorded)
		vm_object_record_writeback_error_locked(object, recorded_error);

	/* Keeps the loss for the msync() of a mapping, which reads no record. */
	if (dropped != 0 && object->store_mapped != 0)
		object->lost_error = recorded_error;

	/* An object with nothing left to write starts its count of failed writes again. */
	if (object->dirty_pages == NULL)
		object->write_fail_run = 0;

	waitq_wake_all(&object->page_waitq);

	/*
	 * A clean pass over an object with nothing dirty left clears the
	 * remembered write-back error, because there is no longer any data
	 * the error could still apply to.
	 */
	if (first_error == 0 && !vm_object_has_dirty_pages_locked(object))
		object->writeback_error = 0;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Counts the pages given up against the mount, for what a shutdown says it lost. */
	if (dropped != 0 && object->inode != NULL && object->inode->i_mount != NULL)
		(void)atomic_u64_fetch_add_relaxed(&object->inode->i_mount->m_pages_dropped, dropped);

	/* Tells of the bytes given up. */
	if (dropped != 0)
		kern_logf("vm: %u dirty pages of inode %llu given up, as they could not be written (error %d)\n",
		    dropped, object->inode != NULL ? (unsigned long long)object->inode->i_ino : 0ULL,
		    first_error);

	/* Frees the retired pages and releases the inode. */
	while (retired != NULL) {
		page = retired;
		retired = page->next;
		vm_object_free_page(page);
	}

	if (held_inode_io)
		mutex_unlock(&object->inode->i_io_lock);

	return first_error;
}

/*
 * Copies already revoked WRITEBACK pages into bounded immutable transfer runs.
 *
 * A batch that fails for its own bytes, or that was taken in part before the
 * room ran out, does not keep the ones behind it from the disk: the pass goes
 * on until its failures have taken failing_limit_ms.  It reports the first
 * failure; a batch refused for lack of room or quota whose pages are all
 * written in smaller batches is not one.  Every page of the pass before
 * *written_end is on the volume or marked as failed; it is 0 after any other
 * failure, which leaves every page as it was.
 */
static int
write_dirty_pages(
	struct vm_object *object,
	uint64_t generation,
	uint64_t first,
	uint64_t last_end,
	off_t logical_size,
	int inode_io_owned,
	uint64_t failing_limit_ms,
	void *reserved_scratch,
	size_t reserved_capacity,
	uint64_t *written_end)
{
	struct vm_object_page *page;
	struct vm_object_page **run_pages;
	struct file_io io;
	void *scratch;
	size_t capacity;
	size_t bytes;
	size_t amount;
	uint64_t position;
	uint64_t dirty_generation;
	off_t start;
	unsigned long irq;
	unsigned io_flags;
	unsigned skipped;
	ssize_t count;
	struct slow_report_gate progress_gate;
	uint64_t progress_started;
	uint64_t progress_now;
	uint64_t pages_written;
	uint64_t batch_start;
	uint64_t batch_pages;
	uint64_t failing_ms;
	uint64_t split_end;
	uint64_t remaining;
	unsigned most;
	unsigned limit;
	unsigned narrowed;
	unsigned split_limit;
	unsigned split_max;
	int batch_open;
	int page_io;
	int stored;
	int partly;
	int splitting;
	int split_wrote;
	int split_failed_before;
	int split_retry;
	int stop_pass;
	int marked_failed;
	int batch_failed_before;
	int last_try;
	int first_error;
	int split_error;
	int error;

	/*
	 * A file whose data the page cache writes itself goes from its pages
	 * straight to the disk, a run of them at a time; the list of a run's
	 * pages comes from the heap (it is sixteen kilobytes).  Without the list,
	 * the pages go through the file as any other file's.
	 */
	run_pages = NULL;
	page_io = vm_object_page_io_candidate(object);
	if (page_io)
		run_pages = kern_malloc(sizeof(*run_pages) * VM_OBJECT_WRITE_RUN_PAGES);

	/*
	 * Borrows optional scratch without waiting on a nested drain's owner.
	 */
	capacity = 0;

	/* Uses the caller's staging, or borrows one from the pool. */
	scratch = NULL;
	if (reserved_scratch != NULL && reserved_capacity >= PAGE_SIZE) {
		scratch = reserved_scratch;
		capacity = reserved_capacity;
	} else if (io_pool_borrow != NULL && io_pool_release != NULL) {
		scratch = io_pool_borrow(KERN_IO_BATCH_MAX, &capacity);
	}

	if (capacity > KERN_IO_BATCH_MAX)
		capacity = KERN_IO_BATCH_MAX;

	*written_end = last_end;
	position = first;
	start = 0;
	error = 0;
	io_flags = FILE_IO_VM_OBJECT | FILE_IO_CONTENT_CHANGE | FILE_IO_DRAIN;

	/* Starts the count of the pages written and the clock of the progress line. */
	pages_written = 0;
	batch_start = 0;
	batch_open = 0;
	partly = 0;
	splitting = 0;
	split_end = 0;
	split_limit = 0;
	split_max = 0;
	split_wrote = 0;
	split_failed_before = 0;
	marked_failed = 0;
	batch_failed_before = 0;
	first_error = 0;
	split_error = 0;
	failing_ms = 0;
	progress_started = clock_ticks();
	progress_now = progress_started;
	slow_report_gate_start(&progress_gate, kern_ticks_to_ms(progress_started));

	if (inode_io_owned)
		io_flags |= FILE_IO_INODE_IO_OWNED;

	/*
	 * Walks offsets once; only this captured sync generation owns the
	 * pages.
	 */
	for (;;) {
		/*
		 * Counts the pages of the batch that was just written, and says
		 * how far the write-back has got once in a while, so that a
		 * write-back that goes on can be told from one that is stuck.
		 */
		batch_pages = 0;
		if (batch_open)
			batch_pages = (position - batch_start) / PAGE_SIZE;

		if (batch_open && error == 0) {
			pages_written += batch_pages;

			/* A batch that was written ends a run of failed smaller writes. */
			irq = spin_lock_irqsave(&object->lock);
			object->write_fail_run = 0;
			spin_unlock_irqrestore(&object->lock, irq);

			/*
			 * Inside an ENOSPC/EDQUOT split, a written sub-batch proves
			 * this batch holds blocks on the volume: grow the local cap
			 * back toward the original batch size and leave splitting
			 * once the whole range has been covered.
			 */
			if (splitting) {
				split_wrote = 1;
				if (split_limit < split_max) {
					if (split_limit > split_max / 2U)
						split_limit = split_max;
					else
						split_limit *= 2U;
				}
				if (position >= split_end)
					splitting = 0;
			}
		} else if (batch_open) {
			split_retry = 0;
			stop_pass = 0;

			if ((error == ENOSPC || error == EDQUOT) && batch_pages >= 2U) {
				/*
				 * A multi-page batch refused for lack of space or quota
				 * is split in place without marking or counting its pages,
				 * so pages that already have blocks are still written.  The
				 * refusal is not reported while every page of the batch may
				 * still be written.
				 */
				split_retry = 1;
			} else if (splitting && (error == ENOSPC || error == EDQUOT)) {
				/*
				 * A single page has no room: mark only this page (never
				 * clearing write_limit across the rest of the pass) and
				 * move on through the split range.
				 */
				mark_write_failed(object, generation, batch_start, position, position, error, 0);
				marked_failed = 1;

				/* A page marked as failed is a failure the caller has to hear of. */
				if (first_error == 0)
					first_error = error;

				/* Notes a partial transfer as progress inside the split range. */
				if (partly)
					split_wrote = 1;

				/* Leaves splitting once the entire original batch is covered. */
				if (position >= split_end) {
					splitting = 0;

					/*
					 * Not one page of the split range could be
					 * written: lift write_limit on the rest of
					 * the pass once, and stop only on a first-time
					 * failure so previously failed hole groups can
					 * advance in a single pass.
					 */
					if (!split_wrote) {
						mark_write_failed(object, generation, split_end, split_end, last_end, error, 0);

						/* Stops on a first-time all-hole batch; advances on a repeated one. */
						if (!split_failed_before)
							stop_pass = 1;
					}
				}
			} else {
				/*
				 * Notes the pages of the batch that failed, for the count of
				 * their failures; a failure that says nothing of the medium
				 * (memory, a busy or interrupted wait, no writer) is not
				 * counted, nor is a device that did not answer in time or was
				 * recovering its queues: that passes, and the pages are
				 * written again later.  A device that is gone for good has its
				 * mount's dirty pages discarded by the media's revocation
				 * instead.
				 */
				if (error != ENOMEM &&
				    error != EBUSY &&
				    error != EAGAIN &&
				    error != EINTR &&
				    error != EACCES &&
				    error != ETIMEDOUT &&
				    error != ENXIO) {
					mark_write_failed(object, generation, batch_start, position, last_end, error, partly);
					marked_failed = 1;
				}

				/*
				 * Stops at a failure that is not of these bytes alone, except
				 * past a batch of which a part was taken before the volume or
				 * a quota ran out of room (the batches behind it may have
				 * their blocks already), or past a batch whose leading page
				 * already failed in an earlier pass (scattered holes advance
				 * together).  A pass may go on only past a batch whose pages
				 * are marked as failed, as the release of the pages cleans
				 * every unmarked one before written_end.
				 */
				if (error != EIO && error != EFBIG &&
				    !((partly || batch_failed_before) &&
				      (error == ENOSPC || error == EDQUOT)))
					stop_pass = 1;

				/*
				 * A pass that stops inside a split leaves pages refused for
				 * lack of room unwritten, so that refusal came first.
				 */
				if (stop_pass && splitting && first_error == 0)
					first_error = split_error;

				/* Any other error ends splitting. */
				splitting = 0;

				/* A volume that stopped meanwhile (EROFS) outweighs what failed before. */
				if (first_error == 0 || error == EROFS)
					first_error = error;
			}

			/*
			 * Whole-pass stop exit: *written_end = 0 leaves the range
			 * before *written_end empty, so no unwritten, unmarked page
			 * can be cleaned by the release loop.
			 */
			if (stop_pass) {
				*written_end = 0;
				break;
			}

			/*
			 * Measures the failed write and checks whether the pass
			 * must still probe the leading page alone before stopping:
			 * when a slow split refusal reaches the time limit with
			 * nothing resolved yet, trying one page resolves at least
			 * that page without marking pages that still have room.
			 */
			failing_ms += kern_ticks_to_ms(slow_report_ticks(progress_now, clock_ticks()));
			last_try = 0;
			if (split_retry && pages_written == 0 && !marked_failed)
				last_try = 1;

			/*
			 * Time-limit exit: on a split retry, [batch_start, position)
			 * has not been resolved yet, so *written_end stops at
			 * batch_start (every page before batch_start was written or
			 * marked failed); otherwise [batch_start, position) was just
			 * marked failed, so every page before position is written or
			 * marked failed.
			 */
			if (failing_ms >= failing_limit_ms && !last_try) {
				if (split_retry) {
					/* The refused pages stay unwritten, so the refusal is reported. */
					if (first_error == 0)
						first_error = error;

					/* Keeps *written_end before the unresolved split retry. */
					*written_end = batch_start;
				} else {
					*written_end = position;
				}

				break;
			}

			/* Enters or narrows the local split window and retries from batch_start. */
			if (split_retry) {
				if (!splitting) {
					splitting = 1;
					split_error = error;
					split_end = position;
					split_max = (unsigned)batch_pages;
					split_wrote = 0;
					split_failed_before = batch_failed_before;
				}
				split_limit = (unsigned)(batch_pages / 2U);

				/* Probes only the leading page once the failure budget is spent. */
				if (failing_ms >= failing_limit_ms)
					split_limit = 1U;

				position = batch_start;
			}

			/* Resets the batch error before the next iteration. */
			error = 0;
		}
		batch_open = 0;
		progress_now = clock_ticks();
		if (slow_report_gate_admit(&progress_gate, kern_ticks_to_ms(progress_now), VM_OBJECT_SYNC_PROGRESS_MS)) {
			kern_logf("vm: the write-back of inode %llu is at offset %llu after %llu ms, %llu pages written\n",
				  object->inode != NULL ? (unsigned long long)object->inode->i_ino : 0ULL,
				  (unsigned long long)position,
				  (unsigned long long)kern_ticks_to_ms(slow_report_ticks(progress_started, progress_now)),
				  (unsigned long long)pages_written);
		}

		irq = spin_lock_irqsave(&object->lock);

		/*
		 * Finds the next page this pass took, past the pages it did not
		 * take or that now lie past the end of file, letting the lock go
		 * now and then over a long run of them.
		 */
		skipped = 0;
		for (;;) {
			page = vm_object_page_at_or_after(object, position);
			if (page != NULL && (uint64_t)page->offset >= last_end)
				page = NULL;
			if (page == NULL)
				break;
			position = (uint64_t)page->offset + PAGE_SIZE;
			if (page->write_generation == generation &&
			    page->write_dirty_generation != 0 && page->offset < logical_size)
				break;
			if (++skipped == VM_OBJECT_SYNC_SKIP_RUN)
				break;
		}

		/*
		 * Natural end of pass: every page in [first, last_end) was
		 * visited and either written or marked failed before position
		 * moved past it, so *written_end = last_end holds.
		 */
		if (page == NULL) {
			spin_unlock_irqrestore(&object->lock, irq);
			break;
		}
		if (page->write_generation != generation ||
		    page->write_dirty_generation == 0 || page->offset >= logical_size) {
			spin_unlock_irqrestore(&object->lock, irq);
			continue;
		}

		/*
		 * Notes where the batch starts, the newest content it carries,
		 * and whether a mapping stored into its first page.
		 */
		start = page->offset;
		batch_start = (uint64_t)start;
		batch_open = 1;
		partly = 0;
		dirty_generation = page->write_dirty_generation;
		stored = 0;
		if ((page->flags & VM_OBJECT_PAGE_STORED) != 0)
			stored = 1;

		/* Remembers whether the leading page already failed in an earlier pass. */
		batch_failed_before = 0;
		if (page->write_failures != 0)
			batch_failed_before = 1;

		/* Limits the batch to what a write that failed before allows. */
		most = (unsigned)(capacity / PAGE_SIZE);
		if (run_pages != NULL)
			most = VM_OBJECT_WRITE_RUN_PAGES;
		limit = batch_limit(object, page, most);
		if (splitting) {
			/*
			 * Bounds the sub-batch to the local split cap and to
			 * the remainder of [batch_start, split_end).
			 */
			if (limit > split_limit)
				limit = split_limit;
			remaining = (split_end - batch_start) / PAGE_SIZE;
			if (remaining == 0)
				remaining = 1;
			if (limit > remaining)
				limit = (unsigned)remaining;
		}
		narrowed = page->write_limit;
		spin_unlock_irqrestore(&object->lock, irq);

		/* Writes a run of the page cache's own file straight from its pages. */
		if (run_pages != NULL) {
			error = write_page_run(object, page, generation, logical_size, io_flags, run_pages, limit, &position);
			continue;
		}

		/*
		 * Keeps a scalar drain available when all optional scratch is
		 * occupied.
		 */
		if (scratch == NULL || capacity < PAGE_SIZE) {
			error = vm_object_write_page_data(object, page, logical_size, inode_io_owned);
			continue;
		}

		/*
		 * Coalesces adjacent captured pages; WRITEBACK keeps their
		 * bytes still outside the lock.
		 */
		bytes = 0;
		for (;;) {
			amount = (size_t)(logical_size - page->offset);
			if (amount > PAGE_SIZE)
				amount = PAGE_SIZE;

			kern_memcpy((char *)scratch + bytes, hal_pmem_to_kernel(page->pmem.paddr), amount);

			bytes += amount;

			position = (uint64_t)page->offset + PAGE_SIZE;
			if (amount != PAGE_SIZE || capacity - bytes < PAGE_SIZE || bytes / PAGE_SIZE >= limit)
				break;

			/*
			 * Requires exact adjacency and immutable ownership
			 * before the next copy.
			 */
			irq = spin_lock_irqsave(&object->lock);

			/* Stops the batch at the first page that does not continue it. */
			page = vm_object_page_at_or_after(object, position);
			if (page == NULL ||
			    (uint64_t)page->offset != position ||
			    page->write_generation != generation ||
			    page->write_dirty_generation == 0 ||
			    page->write_limit != narrowed ||
			    page->offset >= logical_size) {
				spin_unlock_irqrestore(&object->lock, irq);
				break;
			}

			if (page->write_dirty_generation > dirty_generation)
				dirty_generation = page->write_dirty_generation;

			/* Notes a store through a mapping into the page the batch takes in. */
			if ((page->flags & VM_OBJECT_PAGE_STORED) != 0)
				stored = 1;

			spin_unlock_irqrestore(&object->lock, irq);
		}

		/*
		 * Submits one bounded content drain for the captured contiguous
		 * bytes.
		 */
		if (object->write_file == NULL) {
			error = EACCES;
			continue;
		}

		error = file_io_begin(object->write_file, FILE_IO_PWRITE, start, io_flags, &io);
		if (error != 0)
			continue;

		/* Leaves the file's times to the write() that put the bytes in the cache. */
		if (!stored)
			io.keep_times = 1;

		io.context.content_generation = dirty_generation;
		count = transfer_whole(&io, scratch, bytes);

		/*
		 * Notes a batch of which a part was taken, by the offset the
		 * transaction stepped past it, before the transaction ends.
		 */
		if (count < 0 && io.offset != start)
			partly = 1;

		file_io_end(&io);

		if (count < 0)
			error = (int)-count;
	}

	/* Returns scratch before the caller performs its durability barrier. */
	if (scratch != NULL && scratch != reserved_scratch)
		io_pool_release(scratch);
	kern_free(run_pages);

	/* Reports the failure. */
	if (first_error != 0)
		return first_error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes one run of captured, adjacent pages of a file whose data the page
 * cache writes itself, from first, of at most limit pages that share first's
 * batch limit: the run goes straight from the pages to the disk where the
 * file system leaves it to the cache, and through the file elsewhere.  The
 * write counts as the file's content change, as a write through the file
 * does: it clears the set-user-ID and set-group-ID bits, and touches the
 * modification time when a store through a mapping changed a page of the
 * run (a write() stamped its own bytes when it made them).  position moves
 * past the run.
 * WRITEBACK keeps the pages' bytes still outside the object lock.
 */
static int
write_page_run(
	struct vm_object *object,
	struct vm_object_page *first,
	uint64_t generation,
	off_t logical_size,
	unsigned io_flags,
	struct vm_object_page **pages,
	unsigned limit,
	uint64_t *position)
{
	struct vm_object_page *page;
	struct file_io io;
	struct mount *mount;
	uint64_t dirty_generation;
	size_t bytes;
	size_t amount;
	unsigned count;
	unsigned index;
	unsigned long irq;
	ssize_t written;
	int stored;
	int error;

	/* Gathers the run: adjacent pages this pass took, up to limit, ending at a short page. */
	page = first;
	dirty_generation = page->write_dirty_generation;
	count = 0;
	bytes = 0;
	for (;;) {
		amount = (size_t)(logical_size - page->offset);
		if (amount > PAGE_SIZE)
			amount = PAGE_SIZE;
		pages[count++] = page;
		bytes += amount;
		*position = (uint64_t)page->offset + PAGE_SIZE;
		if (amount != PAGE_SIZE || count == limit)
			break;

		irq = spin_lock_irqsave(&object->lock);

		/* Stops the run at the first page that does not continue it. */
		page = vm_object_page_at_or_after(object, *position);
		if (page == NULL ||
		    (uint64_t)page->offset != *position ||
		    page->write_generation != generation ||
		    page->write_dirty_generation == 0 ||
		    page->write_limit != first->write_limit ||
		    page->offset >= logical_size) {
			spin_unlock_irqrestore(&object->lock, irq);
			break;
		}

		if (page->write_dirty_generation > dirty_generation)
			dirty_generation = page->write_dirty_generation;

		spin_unlock_irqrestore(&object->lock, irq);
	}

	/* Learns whether a store through a mapping changed a page of the run. */
	stored = run_stored(object, pages, count);

	/* Writes as the file's content change, inside its I/O lock. */
	if (object->write_file == NULL)
		return EACCES;
	error = file_io_begin(object->write_file, FILE_IO_PWRITE, first->offset, io_flags, &io);
	if (error != 0)
		return error;
	io.context.content_generation = dirty_generation;

	/* Leaves the file's times to the write() that put the bytes in the cache. */
	if (!stored)
		io.keep_times = 1;

	/*
	 * Clears the set-id bits before the first byte changes when the run
	 * carries stores through mappings, as a write-back through the file
	 * does.  A write was judged when it was made.
	 */
	error = vfs_clear_setid_on_writeback(object->inode);
	if (error != 0) {
		file_io_end(&io);
		return error;
	}
	io.setid_prepared = 1;

	/*
	 * Writes the run inside the mount's write epoch: straight from the
	 * pages, or all of it through the file when the file system does not
	 * map it for the page cache after all.
	 */
	mount = object->inode->i_mount;
	io_epoch_begin(&mount->m_write_epoch);
	error = vm_object_io_write_pages(object->inode, first->offset, pages, count, bytes, &io.context,
	    write_through_file, &io);
	if (error == EOPNOTSUPP) {
		/* Writes each page through the file, the last one up to the end of file. */
		error = 0;
		for (index = 0; index < count && error == 0; index++) {
			amount = PAGE_SIZE;
			if (index == count - 1U && bytes % PAGE_SIZE != 0)
				amount = bytes % PAGE_SIZE;
			written = write_through_file(&io, pages[index]->offset,
			    hal_pmem_to_kernel(pages[index]->pmem.paddr), amount);
			if (written < 0)
				error = (int)-written;
			else if ((size_t)written != amount)
				error = EIO;
		}
	}
	io_epoch_end(&mount->m_write_epoch);

	/*
	 * A written run counts as transferred when the transaction ends: a
	 * run that carries a store through a mapping stamps the file's times.
	 */
	if (error == 0)
		io.transferred = 1;
	file_io_end(&io);

	/* Reports why the run could not be written. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Writes part of a page through the file's own write, inside the caller's
 * file_io (a positional write of FILE_IO_VM_OBJECT, which holds the
 * inode's I/O lock).
 */
static ssize_t
write_through_file(
	void *argument,
	off_t offset,
	const void *buffer,
	size_t length)
{
	struct file_io *io;
	ssize_t count;

	/* Writes at the offset the page cache names. */
	io = argument;
	io->offset = offset;
	count = transfer_whole(io, buffer, length);

	/* Reports length, or why the bytes could not all be written. */
	return count;
}

/*
 * Writes length bytes through a file, and what a short write left of them
 * once more, so that the error that stopped it (a full volume, a spent
 * quota) is the one told.  Reports length, or a negative error: -EIO when
 * the first write took nothing, or the second was short as well.
 */
static ssize_t
transfer_whole(
	struct file_io *io,
	const void *buffer,
	size_t length)
{
	ssize_t count;
	ssize_t rest;

	/* Writes the bytes. */
	count = file_io_transfer(io, (void *)buffer, length);
	if (count < 0)
		return count;
	if (count == (ssize_t)length)
		return count;
	if (count == 0)
		return -EIO;

	/* Writes what was left, from where the transfer stepped the offset to. */
	rest = file_io_transfer(io, (void *)((const char *)buffer + count), length - (size_t)count);
	if (rest < 0)
		return rest;
	if (rest != (ssize_t)length - count)
		return -EIO;

	/* Succeeded. */
	return (ssize_t)length;
}

/*
 * Reports whether a store through a mapping changed a page of a run this
 * write-back holds.
 */
static int
run_stored(
	struct vm_object *object,
	struct vm_object_page *const *pages,
	unsigned count)
{
	unsigned long irq;
	unsigned index;
	int stored;

	/* Looks for a stored page under the lock that orders the pages' flags. */
	stored = 0;
	irq = spin_lock_irqsave(&object->lock);

	for (index = 0; index < count; index++) {
		if ((pages[index]->flags & VM_OBJECT_PAGE_STORED) != 0) {
			stored = 1;
			break;
		}
	}

	spin_unlock_irqrestore(&object->lock, irq);

	/* Reports whether the run carries a store. */
	return stored;
}

/*
 * Notes that the write of the pages a pass took within [start, end)
 * failed; the pass counts it when it lets them go.  A failure of the bytes
 * themselves, or a batch of which only a part was taken (partly), makes the
 * next writes of those pages smaller, so that the pages past the one that
 * stopped it are written where they can be (not where a whole batch starts at
 * a page without room).  Any other failure lifts the limit from every page of
 * the pass up to last_end, so that a volume that fails for another reason is
 * not tried page by page.
 *
 * Smaller writes change only the size of a batch: every pass over a volume
 * that keeps refusing writes at least one page or counts a failure against
 * one, and a page is given up at its last failure, so such a volume comes to
 * an end.
 */
static void
mark_write_failed(
	struct vm_object *object,
	uint64_t generation,
	uint64_t start,
	uint64_t end,
	uint64_t last_end,
	int error,
	int partly)
{
	struct vm_object_page *page;
	uint64_t walk_end;
	unsigned long irq;
	unsigned limit;
	int narrow;

	/* A failure of the bytes themselves, or a batch taken in part, makes the writes smaller. */
	narrow = error == EIO || error == EFBIG;
	if (partly)
		narrow = 1;

	/* Picks the next limit from the number of pages the failed batch had. */
	limit = 1;
	if ((end - start) / PAGE_SIZE > VM_OBJECT_WRITE_NARROW_PAGES)
		limit = VM_OBJECT_WRITE_NARROW_PAGES;

	/* A narrowing stays inside the batch; lifting the limit covers the pass. */
	walk_end = last_end;
	if (narrow)
		walk_end = end;

	irq = spin_lock_irqsave(&object->lock);

	/* Counts a failed write that was already smaller, so that the writes grow again. */
	page = vm_object_page_at_or_after(object, start);
	if (narrow &&
	    page != NULL &&
	    page->write_limit != 0 &&
	    object->write_fail_run < VM_OBJECT_WRITE_RUN_PAGES)
		object->write_fail_run++;

	/* Marks each page of the failed batch and sets its limit. */
	for (;
	     page != NULL && (uint64_t)page->offset < walk_end;
	     page = vm_object_page_after(object, page)) {
		/* Visits only the pages this pass took. */
		if (page->write_generation != generation)
			continue;

		/* The pages of the batch failed. */
		if ((uint64_t)page->offset < end)
			page->flags |= VM_OBJECT_PAGE_WRITE_FAILED;

		/* A page that failed before is written alone at its last try. */
		if (!narrow)
			page->write_limit = 0;
		else if (page->write_limit != 0)
			page->write_limit = 1;
		else
			page->write_limit = (uint16_t)limit;
	}

	spin_unlock_irqrestore(&object->lock, irq);
}

/* Says how many pages a batch that starts at a page may take, at most most (object lock). */
static unsigned
batch_limit(
	const struct vm_object *object,
	const struct vm_object_page *page,
	unsigned most)
{
	unsigned limit;
	unsigned run;

	/* A page no write has failed for is not limited. */
	limit = page->write_limit;
	if (limit == 0)
		return most;

	/*
	 * Writes that keep failing grow again, so that a volume that refuses
	 * everything comes to an end.
	 */
	for (run = object->write_fail_run;
	     run > VM_OBJECT_WRITE_NARROW_FAILURES && limit < most;
	     run--)
		limit *= 2U;

	/* Says the limit, never more than a batch takes anyway. */
	if (limit < most)
		return limit;
	return most;
}

/* Waits until the device holds what was written to an object, through one of its files. */
static int
run_barrier(
	struct vm_object *object,
	struct file *file)
{
	int error;

	/* Where neither offers a barrier, what was written is already durable. */
	error = 0;
	if (file != NULL &&
	    file->f_ops != NULL &&
	    file->f_ops->fsync != NULL) {
		/* The open file offers a barrier of its own. */
		error = file->f_ops->fsync(file);
	} else if (object->inode != NULL &&
	    object->inode->i_op != NULL &&
	    object->inode->i_op->sync != NULL) {
		/* The file system offers one instead. */
		error = object->inode->i_op->sync(object->inode);
	}

	/* Reports why the bytes may not be durable. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Makes the pages that went clean without a barrier durable, for an msync().
 *
 * It calls the file's barrier and not file_fsync(), which would write all of
 * the object back once more and take the failures recorded for the
 * descriptor (f_write_error_cursor) as read, so that a later fsync() would
 * miss them.
 *
 * It runs without the inode's I/O lock, as the barrier of an fsync() does:
 * a journal's commit can then write the file's other dirty pages before it
 * settles for zeroes in their new blocks.  The caller's reference and its
 * operation keep the object and both of its files meanwhile.  A failure
 * goes to the records alone: an object without a writer could never retry
 * one it carried.
 */
static int
settle_written(
	struct vm_object *object)
{
	struct file *file;
	uint64_t settling;
	unsigned long irq;
	int pending;
	int error;

	/* Notes what the barrier will cover, before it starts. */
	irq = spin_lock_irqsave(&object->lock);

	settling = object->unsettled;
	pending = 0;
	if (object->settled < settling)
		pending = 1;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Has nothing to do when a barrier covered every page, or no file holds them. */
	if (!pending || object->inode == NULL)
		return 0;

	/* Uses the file the pages are read through when nothing writes. */
	file = object->write_file;
	if (file == NULL)
		file = object->file;
	error = run_barrier(object, file);

	/* Notes what is durable now; a failure leaves it for the next one. */
	irq = spin_lock_irqsave(&object->lock);

	if (error == 0) {
		/* Never goes back behind what another msync() noted. */
		if (object->settled < settling)
			object->settled = settling;
	} else if (error != EINVAL &&
	    error != EBADF &&
	    error != EOPNOTSUPP) {
		/* Keeps an operation a file does not have out of the records, as fsync() does. */
		record_failure(object, error);
	}

	spin_unlock_irqrestore(&object->lock, irq);

	/* Reports why the bytes may not be durable. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Records a failure of an object's writes against its file and its mount. */
static void
record_failure(
	struct vm_object *object,
	int error)
{
	int passes;

	/* A passing error says nothing was lost, so it does not overwrite an earlier failure. */
	passes = 0;
	if (io_error_passes != NULL)
		passes = io_error_passes(error);
	if (passes)
		return;

	/* A kernel without the records, or an object without a file, has nowhere to put it. */
	if (object->inode != NULL && io_error_record != NULL) {
		/* Records the failure against the file itself. */
		io_error_record(&object->inode->i_write_error, error);

		/* And against the file system it belongs to. */
		if (object->inode->i_mount != NULL)
			io_error_record(&object->inode->i_mount->m_write_error, error);
	}
}

/*
 * Reports whether the cache holds so much that a pass should let the pages
 * it wrote go: more than VM_OBJECT_SYNC_DROP_BEHIND_QUARTERS quarters of
 * the cache target, which leaves the rest to every other cache user.
 */
static int
drop_behind_wanted(void)
{
	struct cache_memory_stats stats;
	uint64_t limit;

	/* Without the cache memory accounting there is no pressure to see. */
	if (cache_memory_get_stats == NULL)
		return 0;

	/* Reads how much the cache owns against its target. */
	cache_memory_get_stats(&stats);
	if (!stats.initialized)
		return 0;
	limit = stats.target_bytes / 4U * VM_OBJECT_SYNC_DROP_BEHIND_QUARTERS;

	/* Below the limit the written pages stay cached, clean. */
	if (stats.resident_bytes + stats.pending_bytes <= limit)
		return 0;

	/* Succeeded: the cache is under pressure. */
	return 1;
}
