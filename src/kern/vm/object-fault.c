/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Faults on object pages, page pins and the mappings an object records.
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
#include <uapi/signal.h>
#include <kern/kcrt.h>
#include "reclaim-internal.h"
#include "object-internal.h"

/*
 * Optional collaborators: a build without the background writer leaves its
 * translation unit out, and then no store is counted.
 */
extern int writeback_mount_active(struct mount *mount) __attribute__((weak));
extern struct writeback_budget *writeback_store_charge(struct mount *mount, size_t bytes) __attribute__((weak));

static int vm_object_page_pin_copy(struct vm_object_page *page, size_t offset, void *buffer, size_t length, int write, int nowait);
static unsigned fault_around_prepare(struct vm_object *object, struct vm_object_page *page, off_t size, struct vm_object_page **pages);
static ssize_t fault_read(struct vm_object *object, struct file_io *io, struct vm_object_page *const *pages, unsigned count, off_t size, unsigned *filled);
static unsigned fault_around_publish_locked(struct vm_object *object, struct vm_object_page **pages, unsigned count);
static void vm_object_busy_waiter_enter(struct vm_object *object);
static void vm_object_busy_waiter_leave(struct vm_object *object);
static int page_storable_locked(const struct vm_object_page *page);
static int page_store_counts_locked(const struct vm_object_page *page);

/*
 * The pages a fault on a file whose data the page cache reads itself
 * reads at once: the faulted page and the missing pages after it, as a
 * sequential reader or an executable's loader goes on to use them.
 */
#define VM_OBJECT_FAULT_AROUND	16U

/* The bytes a reservation asks for at once: the rest of the block comes with the page. */
#define VM_OBJECT_STORE_WINDOW	((uint64_t)16U * PAGE_SIZE)

/*
 * Reports whether an object's pages are read from the disk by the page
 * cache itself (the inode's data_map) rather than through the file's own
 * read: a file object, opened on the inode it caches (not through a
 * stacking file system), whose file system maps its data, and which no
 * backing claim reserves.
 */
int
vm_object_page_io_candidate(
	const struct vm_object *object)
{
	const struct file *file;

	/* An anonymous object, or one without its file, reads nothing from a disk. */
	if ((object->flags & VM_OBJECT_ANONYMOUS) != 0 || object->file == NULL ||
	    object->inode == NULL)
		return 0;

	/* Only a file opened on the cached inode itself, unclaimed, of a file system that maps. */
	file = object->file;
	if (file->f_inode != object->inode || file->f_backing_claim != NULL ||
	    file->f_format_claim != NULL)
		return 0;
	if (object->inode->i_op == NULL || object->inode->i_op->data_map == NULL)
		return 0;

	/* Reports that the page cache reads it. */
	return 1;
}

/*
 * Reads part of a page through the file's own read, inside the caller's
 * file_io (a read of FILE_IO_VM_OBJECT, which holds the inode's I/O lock).
 */
ssize_t
vm_object_file_read_fallback(
	void *argument,
	off_t offset,
	void *buffer,
	size_t length)
{
	struct file_io *io;
	ssize_t count;

	/* Reads at the offset the page cache names. */
	io = argument;
	io->offset = offset;
	count = file_io_transfer(io, buffer, length);

	/* Reports what the file read. */
	return count;
}

/*
 * Counts a sleeper on page_waitq that a page's busy state alone keeps out,
 * under the object lock, before it samples the queue's sequence.
 */
static void
vm_object_busy_waiter_enter(
	struct vm_object *object)
{
	/* Traps a count that would wrap. */
	if (object->busy_waiters == UINT_MAX)
		HAL_FATAL("VM object busy waiter overflow");
	object->busy_waiters++;
}

/*
 * Uncounts such a sleeper once it is back under the object lock.
 */
static void
vm_object_busy_waiter_leave(
	struct vm_object *object)
{
	/* Traps a sleeper that was never counted. */
	if (object->busy_waiters == 0)
		HAL_FATAL("VM object busy waiter underflow");
	object->busy_waiters--;
}

/*
 * Reports whether a store into a page can be written back, under the
 * owner's lock.  Only a file whose file system maps its data to the disk,
 * or keeps room ahead of a write, has pages without storage.
 */
static int
page_storable_locked(
	const struct vm_object_page *page)
{
	const struct vm_object *object;

	/* A page of no object needs no file storage. */
	object = page->owner;
	if (object == NULL)
		return 1;

	/* Neither does anonymous memory, which no file takes back. */
	if ((object->flags & VM_OBJECT_ANONYMOUS) != 0)
		return 1;

	/* A file system that neither maps data nor keeps room ahead takes what it needs in its own write. */
	if (object->inode == NULL ||
	    object->inode->i_op == NULL ||
	    (object->inode->i_op->data_map == NULL &&
	     object->inode->i_op->store_reserve == NULL))
		return 1;

	/* Refuses a page over a hole nothing holds storage for yet. */
	if (page->backed == 0)
		return 0;

	/* Reports that the storage is there. */
	return 1;
}

/*
 * Reports whether the next store into a page has to be counted as dirty
 * data: a page of a file on a mount, not charged yet.  The caller holds the
 * owner's lock.
 */
static int
page_store_counts_locked(
	const struct vm_object_page *page)
{
	const struct vm_object *object;

	/* A charged page is counted until its write-back. */
	if (page->writeback_budget != NULL)
		return 0;

	/* Anonymous memory goes to no file. */
	object = page->owner;
	if ((object->flags & VM_OBJECT_ANONYMOUS) != 0 || object->inode == NULL)
		return 0;

	/* A page cut off its file goes nowhere either. */
	if ((page->flags & VM_OBJECT_PAGE_ORPHANED) != 0)
		return 0;

	/* Reports whether the file is on a mount. */
	return object->inode->i_mount != NULL;
}

/*
 * Faults a page of an object in, returning it with a hold.
 *
 * The fault waits out resize and content transactions, retries when
 * one starts underneath it, and reads the backend outside every lock.
 * A page under write-back alone is held at once for a reader, whose use
 * cannot change its bytes; a caller that may store into it (store) waits
 * for the write-back to end, as a writer does.  storable, unless NULL,
 * is read in the same hold of the object lock that takes the page hold.
 */
int
vm_object_fault(
	struct vm_object *object,
	off_t offset,
	int store,
	int *storable,
	struct vm_object_page **result)
{
	struct vm_object_page *around[VM_OBJECT_FAULT_AROUND];
	struct vm_object_page *page;
	struct file_io io;
	unsigned around_count;
	unsigned around_filled;
	unsigned around_kept;
	int page_io;
	off_t fault_size;
	uint64_t fault_generation;
	uint64_t fault_content_generation;
	size_t length;
	ssize_t count;
	unsigned long irq;
	unsigned read_retries;
	unsigned reclaims;
	int reclaimed;
	int busy_reader;
	int error;
	uint64_t sequence;

	read_retries = 0;
	around_count = 0;
	around_filled = 1;

	/* Rejects a missing object or result, or an unaligned offset. */
	if (object == NULL ||
	    result == NULL ||
	    offset < 0 ||
	    (offset & (PAGE_SIZE - 1U)) != 0)
		return EINVAL;

retry:
	/* Waits for any transaction and samples the generations. */
	irq = spin_lock_irqsave(&object->lock);

	/* Waits out any transaction, then samples what the fault is measured against. */
	while ((object->flags & (VM_OBJECT_RESIZING | VM_OBJECT_CONTENT)) != 0) {
		sequence = waitq_sequence(&object->page_waitq);
		error = waitq_sleep(&object->page_waitq, &object->lock,
		    sequence, 0, 0);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&object->lock, irq);
			return error;
		}
	}

	fault_generation = object->size_generation;
	fault_content_generation = object->content_generation;
	fault_size = object->logical_size;

	/* A cached page is held once it is not busy and still current. */
	page = vm_object_find_page(object, offset);
	if (page != NULL) {
		/*
		 * Waits out a busy page, then looks it up again: nothing holds
		 * the page across the sleep, and the owner of the busy state
		 * (a write-back that invalidates, for one) may take it out of
		 * the index and free its descriptor meanwhile.  A page under
		 * write-back is waited out too by a caller that may store into
		 * it, and by a failed read that would fill it again.  Any
		 * other waiter is one the busy state alone keeps out, and is
		 * counted so that a write-back letting that state go wakes it.
		 */
		if ((page->flags & VM_OBJECT_PAGE_BUSY) != 0 ||
		    ((page->flags & VM_OBJECT_PAGE_WRITEBACK) != 0 &&
		     (store || (page->flags & VM_OBJECT_PAGE_ERROR) != 0))) {
			busy_reader = !store &&
			    (page->flags & VM_OBJECT_PAGE_ERROR) == 0;
			if (busy_reader)
				vm_object_busy_waiter_enter(object);
			sequence = waitq_sequence(&object->page_waitq);
			error = waitq_sleep(&object->page_waitq, &object->lock,
			    sequence, 0, 0);
			if (busy_reader)
				vm_object_busy_waiter_leave(object);
			spin_unlock_irqrestore(&object->lock, irq);
			if (error != 0 && error != EAGAIN)
				return error;
			goto retry;
		}

		if ((object->flags & (VM_OBJECT_RESIZING |
		    VM_OBJECT_CONTENT)) != 0 ||
		    object->size_generation != fault_generation ||
		    object->content_generation != fault_content_generation) {
			spin_unlock_irqrestore(&object->lock, irq);
			goto retry;
		}

		/* A page whose read failed is retried inside the file. */
		if ((page->flags & VM_OBJECT_PAGE_ERROR) != 0) {
			if (offset >= fault_size) {
				if (page->error != 0)
					error = page->error;
				else
					error = ENXIO;
				spin_unlock_irqrestore(&object->lock, irq);
				return error;
			}

			page->flags &= ~VM_OBJECT_PAGE_ERROR;
			page->flags |= VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_FILL;
			vm_object_page_isync_drop(page);
			page->error = 0;
			page->backed = 0;
			spin_unlock_irqrestore(&object->lock, irq);
			goto read_page;
		}

		/* Holds the hit for the caller and gives it a second chance on the clock. */
		page->hold_count++;
		vm_object_page_touch(page);

		/* Reads, under the lock that took the hold, whether it may be stored into. */
		if (storable != NULL)
			*storable = page_storable_locked(page);

		*result = page;
		spin_unlock_irqrestore(&object->lock, irq);
		return 0;
	}

	spin_unlock_irqrestore(&object->lock, irq);

	if (offset >= fault_size)
		return ENXIO;

	/*
	 * Allocates a new busy page, reclaiming private memory while memory is
	 * short.  It does not wait, since the callers may hold mappings and
	 * holds: the outermost of them waits and faults again.
	 */
	page = vm_object_alloc_page(object, offset, 0);
	for (reclaims = 0; page == NULL; reclaims++) {
		if (reclaims >= VM_OBJECT_FAULT_ALLOC_RECLAIMS)
			return ENOMEM;
		reclaimed = vm_reclaim_direct(NULL);
		if (reclaimed != 0)
			return ENOMEM;
		page = vm_object_alloc_page(object, offset, 0);
	}

	/* Publishes it unless the world changed or another fault won. */
	irq = spin_lock_irqsave(&object->lock);

	/*
	 * Starts over when a transaction, a size change or another fault
	 * overtook this one while the page was being read.
	 */
	if ((object->flags & (VM_OBJECT_RESIZING | VM_OBJECT_CONTENT)) != 0 ||
	    object->size_generation != fault_generation ||
	    object->content_generation != fault_content_generation ||
	    vm_object_find_page(object, offset) != NULL) {
		spin_unlock_irqrestore(&object->lock, irq);
		vm_object_release_page_storage(page);
		goto retry;
	}

	vm_object_page_index_insert(object, page);
	(void)atomic_fetch_add_relaxed(&object_pages, 1);

	spin_unlock_irqrestore(&object->lock, irq);

read_page:
	/* Reads the page's data, zero-filling past the end of file. */
	kern_memset((void *)hal_pmem_to_kernel(page->pmem.paddr), 0, PAGE_SIZE);
	length = (size_t)(fault_size - offset);
	if (length > PAGE_SIZE)
		length = PAGE_SIZE;

	/* Takes private frames for the missing pages after it, read in the same request. */
	around[0] = page;
	around_count = 1;
	page_io = vm_object_page_io_candidate(object);
	if (page_io)
		around_count = fault_around_prepare(object, page, fault_size, around);

read_io_retry:
	/* An anonymous object needs no backend read; its page starts zeroed. */
	if ((object->flags & VM_OBJECT_ANONYMOUS) != 0) {
		count = (ssize_t)length;
	} else {
		/* Reads the page through the backend under the file's I/O lease. */
		error = file_io_begin(object->file, FILE_IO_PREAD, offset,
		    FILE_IO_VM_OBJECT, &io);
		if (error != 0) {
			count = -error;
		} else {
			/*
			 * i_io_lock is now held.  A resize published after page
			 * BUSY but before the backend read is detected before
			 * stale I/O starts.
			 */
			irq = spin_lock_irqsave(&object->lock);
			error = 0;
			if ((object->flags & (VM_OBJECT_RESIZING |
			    VM_OBJECT_CONTENT)) != 0 ||
			    object->size_generation != fault_generation ||
			    object->content_generation != fault_content_generation ||
			    offset >= object->logical_size)
				error = EAGAIN;
			spin_unlock_irqrestore(&object->lock, irq);

			/* Transfers only into a page the file still describes. */
			if (error == 0)
				count = fault_read(object, &io, around, around_count, fault_size, &around_filled);
			else
				count = -error;
			file_io_end(&io);
		}
	}

	/* A read that ran out of memory retries after reclaiming a reserve. */
	if (count == -(ssize_t)ENOMEM &&
	    read_retries < VM_OBJECT_FAULT_RECLAIM_RETRIES &&
	    vm_reclaim_object_fault_reserve() != 0) {
		read_retries++;
		goto read_io_retry;
	}

	/* Publishes the result, marking the page in error on failure. */
	irq = spin_lock_irqsave(&object->lock);

	/* Fails the fault when a transaction or a size change overtook the read. */
	if ((object->flags & (VM_OBJECT_RESIZING | VM_OBJECT_CONTENT)) != 0 ||
	    object->size_generation != fault_generation ||
	    object->content_generation != fault_content_generation) {
		page->flags = VM_OBJECT_PAGE_ERROR;
		page->error = EAGAIN;
		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, irq);
		vm_object_cache_discard_prepared(around + 1, around_count - 1U);
		return EAGAIN;
	}

	/* Fails the fault when the backend did not return the whole page. */
	if (count != (ssize_t)length) {
		if (count < 0)
			error = (int)-count;
		else
			error = EIO;
		page->flags = VM_OBJECT_PAGE_ERROR;
		page->error = error;
		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, irq);
		vm_object_cache_discard_prepared(around + 1, around_count - 1U);
		return error;
	}

	page->flags = 0;
	page->error = 0;
	page->hold_count = 1;

	/* Publishes the pages read around it, against the same generations. */
	around_kept = 1;
	if (around_filled == around_count)
		around_kept = fault_around_publish_locked(object, around, around_count);

	waitq_wake_all(&object->page_waitq);

	/* Reports, with the hold, whether a store has storage to go to. */
	if (storable != NULL)
		*storable = page_storable_locked(page);

	*result = page;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Gives back the frames of the pages around it that were not published. */
	vm_object_cache_discard_prepared(around + around_kept, around_count - around_kept);

	/* Reports the held page. */
	return 0;
}

/*
 * Allocates private frames for the missing pages that follow a faulted
 * page, up to VM_OBJECT_FAULT_AROUND pages in all, the end of file and the
 * first page already resident, without waiting for memory.  pages[0] is
 * the faulted page; reports how many pages the run holds.
 */
static unsigned
fault_around_prepare(
	struct vm_object *object,
	struct vm_object_page *page,
	off_t size,
	struct vm_object_page **pages)
{
	struct vm_object_page *resident;
	struct vm_object_page *frame;
	off_t next;
	unsigned count;
	unsigned long irq;
	struct thread *thread;

	/*
	 * A thread marked as ending takes the one page it needs: its frames
	 * come from below the floor of the faults, and pages read ahead would
	 * stay in the cache.
	 */
	thread = thread_current();
	if (thread != NULL && thread->vm_exit_deadline != 0)
		return 1;

	/* Adds one page after another while it is missing and memory is to spare. */
	for (count = 1; count < VM_OBJECT_FAULT_AROUND; count++) {
		/* Stops at the end of file. */
		next = page->offset + (off_t)count * PAGE_SIZE;
		if (next >= size)
			break;

		/* Stops at a page that is already resident. */
		irq = spin_lock_irqsave(&object->lock);

		resident = vm_object_find_page(object, next);

		spin_unlock_irqrestore(&object->lock, irq);
		if (resident != NULL)
			break;

		/* Takes a frame when memory spares one, without waiting. */
		frame = vm_object_alloc_page(object, next, 1);
		if (frame == NULL)
			break;
		pages[count] = frame;
	}

	/* Reports the run. */
	return count;
}

/*
 * Reads a fault's run of pages, the faulted page first, inside its
 * file_io: from the disk by the page cache when the file allows it, else
 * the faulted page alone through the file's own read.  Reports the bytes
 * of the faulted page read or -errno.
 */
static ssize_t
fault_read(
	struct vm_object *object,
	struct file_io *io,
	struct vm_object_page *const *pages,
	unsigned count,
	off_t size,
	unsigned *filled)
{
	size_t length;
	size_t page_length;
	ssize_t count_read;
	int page_io;
	int error;

	/* The faulted page's bytes, up to the end of file. */
	*filled = 1;
	page_length = (size_t)(size - pages[0]->offset);
	if (page_length > PAGE_SIZE)
		page_length = PAGE_SIZE;

	/* Reads the run from the disk when the page cache reads this file. */
	page_io = vm_object_page_io_candidate(object);
	if (page_io) {
		length = (size_t)(size - pages[0]->offset);
		if (length > (size_t)count * PAGE_SIZE)
			length = (size_t)count * PAGE_SIZE;
		error = vm_object_io_read_pages(object->inode, pages[0]->offset, pages, count,
		    length, &io->context, vm_object_file_read_fallback, io);
		if (error == 0) {
			*filled = count;
			return (ssize_t)page_length;
		}
		if (error != EOPNOTSUPP)
			return -(ssize_t)error;
	}

	/* Reads the faulted page through the file. */
	count_read = file_io_transfer(io, (void *)hal_pmem_to_kernel(pages[0]->pmem.paddr), page_length);

	/* Reports what the file read. */
	return count_read;
}

/*
 * Publishes the pages a fault read around its page (all but pages[0]), in
 * order, up to the first offset another page took meanwhile or the end of
 * file, and reports how many pages of the run are published, the faulted
 * one included.  The caller holds the object's lock and has found the
 * file's generations unchanged since the read began, the same check the
 * faulted page is published under.
 */
static unsigned
fault_around_publish_locked(
	struct vm_object *object,
	struct vm_object_page **pages,
	unsigned count)
{
	struct vm_object_page *resident;
	struct vm_object_page *page;
	unsigned kept;

	/* Publishes each page while its offset is still free and inside the file. */
	for (kept = 1; kept < count; kept++) {
		/* Stops at the end of file, which may have moved down. */
		page = pages[kept];
		if (page->offset >= object->logical_size)
			break;

		/* Stops where another page took the offset meanwhile. */
		resident = vm_object_find_page(object, page->offset);
		if (resident != NULL)
			break;

		/* Publishes the page as resident and clean. */
		page->flags = 0;
		page->error = 0;
		vm_object_page_index_insert(object, page);
		(void)atomic_fetch_add_relaxed(&object_pages, 1);
	}

	/* Reports the published prefix. */
	return kept;
}

/*
 * Pins an object page for copying, holding its object as an operation.
 */
int
vm_object_page_pin(
	struct vm_object_page *page)
{
	struct vm_object *object;
	unsigned long irq;
	bool enabled;

	/* Rejects a missing page or one without an owner. */
	if (page == NULL)
		return EINVAL;

	object = page->owner;
	if (object == NULL)
		return EINVAL;

	/*
	 * The caller supplies a stable page pointer (normally while holding
	 * VM metadata).  Registry -> object is the same lifetime order as
	 * detach.
	 */
	enabled = vm_object_registry_lock();

	if ((object->flags & VM_OBJECT_DETACHING) != 0) {
		vm_object_registry_unlock(enabled);
		return EBUSY;
	}

	irq = spin_lock_irqsave(&object->lock);

	if (page->owner != object ||
	    page->hold_count == UINT_MAX ||
	    page->pin_count == UINT_MAX) {
		spin_unlock_irqrestore(&object->lock, irq);
		vm_object_registry_unlock(enabled);

		if (page->owner == object)
			return EOVERFLOW;

		return EINVAL;
	}

	/* Takes the hold, the pin, the operation, and a reference. */
	page->hold_count++;
	page->pin_count++;

	object->active_operations++;
	if (object->active_operations == 0)
		HAL_FATAL("VM object pin operation counter overflow");
	refcount_get(&object->refs);

	spin_unlock_irqrestore(&object->lock, irq);

	vm_object_registry_unlock(enabled);

	/* Reports the pinned page. */
	return 0;
}

/*
 * Copies out of a pinned page.
 */
int
vm_object_page_pin_read(
	struct vm_object_page *page,
	size_t offset,
	void *buffer,
	size_t length)
{
	int error;

	/* Reports why the copy failed. */
	error = vm_object_page_pin_copy(page, offset, buffer, length, 0, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies into a pinned page, marking it dirty.
 */
int
vm_object_page_pin_write(
	struct vm_object_page *page,
	size_t offset,
	const void *buffer,
	size_t length)
{
	int error;

	/* Reports why the copy failed. */
	error = vm_object_page_pin_copy(page, offset, (void *)buffer, length, 1, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Copies out of a pinned page unless a transaction holds it busy (EBUSY).  A
 * fault that holds a mapping reserved uses it: a sync holds the page busy
 * while it revokes the page's mappings, and waits for that reservation
 * meanwhile.  Once the mappings are revoked, a sync that only writes back
 * lets the busy state go, and the copy goes on while the write-back runs.
 */
int
vm_object_page_pin_read_nowait(
	struct vm_object_page *page,
	size_t offset,
	void *buffer,
	size_t length)
{
	int error;

	/* Reports why the copy failed. */
	error = vm_object_page_pin_copy(page, offset, buffer, length, 0, 1);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Waits until no transaction holds a pinned page busy, holding no VM lock.
 * A write-back that only carries the page's bytes to the disk is not waited
 * for, as a copy out of the page goes on beside it.
 */
int
vm_object_page_pin_wait(
	struct vm_object_page *page)
{
	uint8_t nothing;
	int error;

	/* A zero-length copy waits and moves nothing. */
	error = vm_object_page_pin_copy(page, 0, &nothing, 0, 0, 0);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Releases a pin, freeing a resize orphan whose last pin it was.
 */
void
vm_object_page_unpin(
	struct vm_object_page *page)
{
	struct vm_object *object;
	struct vm_object_page *free_page;
	unsigned long irq;

	free_page = NULL;

	/* Ignores a missing page or one without an owner. */
	if (page == NULL)
		return;
	object = page->owner;
	if (object == NULL)
		return;

	/* Drops the pin and hold; an orphan with no holds left is freed. */
	irq = spin_lock_irqsave(&object->lock);

	if (page->hold_count == 0 || page->pin_count == 0)
		HAL_FATAL("VM object page pin underflow");
	page->pin_count--;
	page->hold_count--;

	/* Takes an orphan out of the object once its last hold is gone. */
	if ((page->flags & VM_OBJECT_PAGE_ORPHANED) != 0 &&
	    (object->flags & VM_OBJECT_RESIZING) == 0 &&
	    page->hold_count == 0) {
		if (page->pin_count != 0 ||
		    page->mapping_count != 0 ||
		    !vm_object_unlink_page_locked(&object->orphan_pages, page))
			HAL_FATAL("lost VM object resize orphan");
		page->flags &= ~VM_OBJECT_PAGE_ORPHANED;
		free_page = page;
	}

	waitq_wake_all(&object->page_waitq);

	spin_unlock_irqrestore(&object->lock, irq);

	/* Frees the unlinked orphan and ends the pin's operation. */
	if (free_page != NULL)
		vm_object_free_page(free_page);
	vm_object_operation_end(object);

	/*
	 * A concurrent final put may have unlinked the object after the
	 * operation wake.  The pin reference makes this the unique
	 * final-destroy point.
	 */
	if (refcount_put(&object->refs))
		vm_object_destroy(object);
}

/*
 * Releases the hold a fault returned without mapping the page.
 */
void
vm_object_fault_release(
	struct vm_object_page *page)
{
	unsigned long irq;

	/* Ignores a missing page or one without an owner. */
	if (page == NULL || page->owner == NULL)
		return;

	/* Drops the hold and wakes the waiters. */
	irq = spin_lock_irqsave(&page->owner->lock);

	if (page->hold_count == 0)
		HAL_FATAL("VM object fault hold underflow");
	page->hold_count--;
	waitq_wake_all(&page->owner->page_waitq);

	spin_unlock_irqrestore(&page->owner->lock, irq);
}

/*
 * Holds a page the object already caches, without reading or waiting.
 *
 * Fault-around maps the neighbours of a faulting page only when they are
 * already there: a page that is absent, being read, failed, past the end
 * of the file, or inside a resize or content transaction is left to its
 * own fault.  The hold is released as vm_object_fault()'s is.
 */
int
vm_object_fault_resident(
	struct vm_object *object,
	off_t offset,
	int store,
	int *storable,
	struct vm_object_page **result)
{
	struct vm_object_page *page;
	unsigned long irq;
	int error;

	/* Rejects a missing object or result, or an unaligned offset. */
	if (object == NULL ||
	    result == NULL ||
	    offset < 0 ||
	    (offset & (PAGE_SIZE - 1U)) != 0)
		return EINVAL;

	/* Looks the page up under the object lock. */
	error = 0;
	page = NULL;
	irq = spin_lock_irqsave(&object->lock);

	/* Leaves the page to its own fault while a transaction runs. */
	if ((object->flags & (VM_OBJECT_RESIZING | VM_OBJECT_CONTENT)) != 0)
		error = EAGAIN;

	/* Leaves a page past the end of the file to its own fault. */
	if (error == 0 && offset >= object->logical_size)
		error = ENXIO;

	/* Finds the cached page. */
	if (error == 0) {
		page = vm_object_find_page(object, offset);
		if (page == NULL)
			error = ENOENT;
	}

	/* Skips a page being read or one whose read failed. */
	if (error == 0 &&
	    (page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_ERROR)) != 0)
		error = EAGAIN;

	/* Skips a page under write-back when the mapping may store into it. */
	if (error == 0 && store &&
	    (page->flags & VM_OBJECT_PAGE_WRITEBACK) != 0)
		error = EAGAIN;

	/* Holds the page for the caller's mapping; a hit is a use the clock remembers. */
	if (error == 0) {
		page->hold_count++;
		vm_object_page_touch(page);

		/* Reads, under the lock that took the hold, whether it may be stored into. */
		if (storable != NULL)
			*storable = page_storable_locked(page);

		*result = page;
	}

	/* Lets the object's other users in. */
	spin_unlock_irqrestore(&object->lock, irq);

	/* Reports whether the page was held. */
	return error;
}

/*
 * Reports whether a store into a page has storage to be written back to,
 * and in *busy whether a transaction or a write-back holds the page.
 */
int
vm_object_page_storable(
	struct vm_object_page *page,
	int *busy)
{
	struct vm_object *owner;
	unsigned long irq;
	int storable;

	/* A page of no object is held by nobody and needs no file storage. */
	*busy = 0;
	owner = page->owner;
	if (owner == NULL)
		return 1;

	/* Reads the page's state and its storage together. */
	irq = spin_lock_irqsave(&owner->lock);

	storable = page_storable_locked(page);

	/* A transaction or a write-back that holds the page is told of. */
	if ((page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK)) != 0)
		*busy = 1;

	spin_unlock_irqrestore(&owner->lock, irq);

	/* Reports whether a store can be written back. */
	return storable;
}

/*
 * Reports whether a mapping of a held page has to be made without write, so
 * that the first store into it faults and vm_object_store_note() counts it.
 */
int
vm_object_page_store_faults(
	struct vm_object_page *page)
{
	struct vm_object *owner;
	struct mount *mount;
	unsigned long irq;
	int counts;
	int active;

	/* Only a file's page is counted, and only where the writer exists. */
	owner = page->owner;
	if (owner == NULL || writeback_mount_active == NULL)
		return 0;

	/* Looks for a charge the page already has. */
	mount = NULL;
	irq = spin_lock_irqsave(&owner->lock);

	counts = page_store_counts_locked(page);
	if (counts)
		mount = owner->inode->i_mount;

	spin_unlock_irqrestore(&owner->lock, irq);

	/* A page that needs no charge takes stores at once. */
	if (mount == NULL)
		return 0;

	/* Only a mount the writer serves counts its stores. */
	active = writeback_mount_active(mount);

	/* Reports whether the first store has to be seen. */
	return active;
}

/*
 * Counts a page that a shared mapping is about to let stores into as dirty.
 *
 * The page stays charged, and dirty, until its write-back has taken the stores
 * from every mapping of it, so the store after that faults and is counted again.
 * Returns the budget this call charged, which writeback_store_wait() takes
 * once the caller holds nothing, or NULL when it charged nothing.  The
 * caller keeps the page from being written back meanwhile, by a hold of it
 * or by the VM metadata lock.
 */
struct writeback_budget *
vm_object_store_note(
	struct vm_object_page *page)
{
	struct writeback_budget *budget;
	struct vm_object *owner;
	unsigned long irq;
	int counts;

	/* Only a file's page is counted, and only where the writer exists. */
	owner = page->owner;
	if (owner == NULL || writeback_store_charge == NULL)
		return NULL;

	/*
	 * Charges the page and marks it dirty in one hold of the lock: only
	 * the write-back of a dirty page gives its charge back.
	 */
	budget = NULL;
	irq = spin_lock_irqsave(&owner->lock);

	counts = page_store_counts_locked(page);
	if (counts)
		budget = writeback_store_charge(owner->inode->i_mount, PAGE_SIZE);
	if (budget != NULL) {
		page->writeback_budget = budget;
		vm_object_page_store_mark(page);
	}

	spin_unlock_irqrestore(&owner->lock, irq);

	/* Reports the budget charged, or none. */
	return budget;
}

/*
 * Takes what a store's reservation of an object's storage needs: a mapping
 * reference of the object and a reference of its write handle.  The caller
 * sees a region point at the object under the address space's lock; it
 * does not sleep.
 */
void
vm_object_store_target_take(
	struct vm_object *object,
	struct vm_object_store_target *target)
{
	bool enabled;

	/* Keeps the object mapped while the caller holds nothing else. */
	vm_object_ref(object);
	target->object = object;
	target->file = NULL;

	/* Keeps the write handle, which the registry lock guards. */
	enabled = vm_object_registry_lock();

	if (object->write_file != NULL) {
		file_ref(object->write_file);
		target->file = object->write_file;
	}

	vm_object_registry_unlock(enabled);
}

/*
 * Gives a target back.  The last reference of the object writes it back and
 * tears it down, so this may sleep and the caller holds nothing.
 */
void
vm_object_store_target_release(
	struct vm_object_store_target *target)
{
	/* Closes the write handle before the object goes. */
	if (target->file != NULL)
		(void)file_close(target->file);

	/* Drops the mapping reference and leaves the target empty. */
	vm_object_put(target->object);
	target->object = NULL;
	target->file = NULL;
}

/*
 * Has the file system hold storage for the page at offset and notes it in
 * the resident pages the allocation covers.  The file's size and times stay
 * as they are.  The caller holds nothing but the target.
 *
 * A transaction on the object is not waited for, because its owner may be
 * waiting for the inode's I/O lock taken here: 0 is reported with nothing
 * noted, and the caller's next fault waits it out.
 */
int
vm_object_store_reserve(
	const struct vm_object_store_target *target,
	off_t offset)
{
	struct inode_data_extent extent;
	struct vm_object *object;
	struct vm_object_page *page;
	struct inode *inode;
	struct file_io io;
	uint64_t length;
	uint64_t least;
	off_t size;
	off_t position;
	off_t end;
	unsigned long irq;
	unsigned changing;
	int error;

	/* Rejects an offset that is not the start of a page. */
	if (offset < 0 || (offset & (PAGE_SIZE - 1U)) != 0)
		return EINVAL;

	/* Refuses an object that has no handle to write it through. */
	if (target->file == NULL)
		return EIO;

	/* Takes the inode's I/O lock, as a write of the file does. */
	error = file_io_begin(target->file, FILE_IO_PWRITE, offset,
	    FILE_IO_VM_OBJECT, &io);
	if (error != 0)
		return error;

	/* Samples the size and any transaction that is changing the file. */
	object = target->object;
	irq = spin_lock_irqsave(&object->lock);

	changing = object->flags & (VM_OBJECT_RESIZING | VM_OBJECT_CONTENT);
	size = object->logical_size;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Leaves a file under a transaction to the caller's next fault. */
	if (changing != 0) {
		file_io_end(&io);
		return 0;
	}

	/* Asks for nothing past the end the file system knows, which would grow the file. */
	inode = object->inode;
	if (size > inode->i_size)
		size = inode->i_size;

	/* Refuses a page past the end of the file. */
	if (offset >= size) {
		file_io_end(&io);
		return ENXIO;
	}

	/*
	 * A file system that keeps room ahead takes it for the one page.  One
	 * that maps its data allocates the blocks under the page and those that
	 * follow in the window.  A stacked file, or a file system that does
	 * neither, takes none ahead of its write.
	 */
	error = EOPNOTSUPP;
	if (io.content_inode == inode && inode->i_op != NULL) {
		if (inode->i_op->store_reserve != NULL) {
			/* Asks for the file's bytes of the page. */
			length = (uint64_t)(size - offset);
			if (length > PAGE_SIZE)
				length = PAGE_SIZE;

			/* The room kept is reported as a run over what was asked. */
			error = inode->i_op->store_reserve(inode, offset, (size_t)length);
			extent.offset = offset;
			extent.length = length;
		} else if (inode->i_op->data_map != NULL) {
			/* Asks for the rest of the window within the file. */
			length = (uint64_t)(size - offset);
			if (length > VM_OBJECT_STORE_WINDOW)
				length = VM_OBJECT_STORE_WINDOW;

			/* Has the blocks under those bytes allocated. */
			error = inode->i_op->data_map(inode, offset, length,
			    INODE_DATA_ALLOCATE, &io.context, &extent);
		}
	}

	/* Reports why the file system could not take the storage. */
	if (error != 0 && error != EOPNOTSUPP) {
		file_io_end(&io);
		return error;
	}

	/* A volume that allocates in its own write has only the one page noted. */
	if (error == EOPNOTSUPP) {
		length = PAGE_SIZE;
	} else {
		/* Refuses a run that is not where it was asked for, or falls short of the page. */
		least = (uint64_t)(size - offset);
		if (least > PAGE_SIZE)
			least = PAGE_SIZE;
		if (extent.offset != offset ||
		    extent.length > length ||
		    extent.length < least) {
			file_io_end(&io);
			return EIO;
		}

		length = extent.length;
	}

	/* Notes the storage in the resident pages the run covers whole, up to the end of file. */
	irq = spin_lock_irqsave(&object->lock);

	for (position = offset;
	     (uint64_t)(position - offset) < length;
	     position += (off_t)PAGE_SIZE) {
		/* A page only partly inside the run is not counted. */
		end = position + (off_t)PAGE_SIZE;
		if (end > size)
			end = size;
		if ((uint64_t)(end - offset) > length)
			break;

		/* A page being filled takes what its own read finds. */
		page = vm_object_find_page(object, position);
		if (page != NULL && (page->flags & VM_OBJECT_PAGE_FILL) == 0)
			page->backed = 1;
	}

	spin_unlock_irqrestore(&object->lock, irq);

	/* Releases the inode; nothing was transferred, so the times stand. */
	file_io_end(&io);

	/* Succeeded: a store into the page at offset can be written back. */
	return 0;
}

/*
 * Converts a fault hold into a reverse mapping.
 */
void
vm_object_mapping_add(
	struct vm_object_page *object_page,
	struct vm_page *mapping)
{
	unsigned long irq;

	/* Ignores a missing page or mapping. */
	if (object_page == NULL || mapping == NULL || object_page->owner == NULL)
		return;

	/* Links the mapping and releases the hold under the metadata lock. */
	vm_metadata_enter();
	irq = spin_lock_irqsave(&object_page->owner->lock);

	/* Turns the fault's hold into a published mapping. */
	if (object_page->hold_count == 0)
		HAL_FATAL("mapping VM object page without fault hold");

	/*
	 * Puts the mapping at the head of the list.  Each mapping's
	 * object_link points at the link that points at it, so that it can
	 * leave without a walk of the list.
	 */
	mapping->object_next = object_page->mappings;
	if (mapping->object_next != NULL)
		mapping->object_next->object_link = &mapping->object_next;
	mapping->object_link = &object_page->mappings;

	/* The mapping is published, and the fault's hold becomes it. */
	object_page->mappings = mapping;
	object_page->mapping_count++;
	object_page->hold_count--;

	/* The space counts the page while the mapping is published. */
	(void)atomic_fetch_add_relaxed(&mapping->vm->resident_object, 1U);

	/*
	 * A shared mapping that may be written can store into the page
	 * without a write through the file; from now on a sync looks at
	 * every mapped page of the object, not only the dirty ones.  A
	 * private mapping copies the page before it stores into it.
	 */
	if (mapping->region != NULL &&
	    (mapping->region->flags & VM_REGION_SHARED) != 0 &&
	    (mapping->region->max_prot & HAL_SPACE_WRITE) != 0) {
		object_page->owner->store_mapped = 1;

		/* Its stores change the bytes with nothing else to see them. */
		vm_object_page_isync_drop(object_page);
	}

	waitq_wake_all(&object_page->owner->page_waitq);

	spin_unlock_irqrestore(&object_page->owner->lock, irq);
	vm_metadata_leave();
}

/*
 * Unlinks a reverse mapping; the caller holds the owner's lock.
 */
void
vm_object_mapping_remove_locked(
	struct vm_object_page *object_page,
	struct vm_page *mapping)
{
	struct vm_page **link;

	/*
	 * The page knows the link that points at it, so it leaves without a
	 * walk of the list, which a page of a shared library makes as long
	 * as the number of processes.  A page that is not linked is left as
	 * it is.
	 */
	link = mapping->object_link;
	if (link == NULL || *link != mapping)
		return;

	/* Unlinks the mapping; the one after it now hangs from its link. */
	*link = mapping->object_next;
	if (mapping->object_next != NULL)
		mapping->object_next->object_link = link;
	mapping->object_next = NULL;
	mapping->object_link = NULL;

	/* One mapping fewer keeps the object page. */
	if (object_page->mapping_count == 0)
		HAL_FATAL("VM object mapping counter underflow");
	object_page->mapping_count--;

	/* The space no longer counts the page. */
	(void)atomic_fetch_add_relaxed(&mapping->vm->resident_object, (unsigned)-1);
}

/*
 * Unlinks a reverse mapping under the owner's lock.
 */
void
vm_object_mapping_remove(
	struct vm_object_page *object_page,
	struct vm_page *mapping)
{
	unsigned long irq;

	/* Ignores a missing page or mapping. */
	if (object_page == NULL || mapping == NULL || object_page->owner == NULL)
		return;

	/* Unlinks under the metadata and owner locks. */
	vm_metadata_enter();
	irq = spin_lock_irqsave(&object_page->owner->lock);

	vm_object_mapping_remove_locked(object_page, mapping);

	spin_unlock_irqrestore(&object_page->owner->lock, irq);
	vm_metadata_leave();
}

/*
 * Marks an object page dirty after a store through a mapping of it.
 *
 * The page takes a fresh generation, and its write-back clears the file's
 * set-id bits unless a mode change accepts the content first.
 */
void
vm_object_mark_dirty(
	struct vm_object_page *page)
{
	unsigned long irq;

	/* Ignores a missing page or one without an owner. */
	if (page == NULL || page->owner == NULL)
		return;

	/* Sets the flag under the metadata and owner locks. */
	vm_metadata_enter();
	irq = spin_lock_irqsave(&page->owner->lock);

	vm_object_page_store_mark(page);

	spin_unlock_irqrestore(&page->owner->lock, irq);
	vm_metadata_leave();
}

/*
 * Prepares the attributes of a mapping of a held object page.
 *
 * The page's bytes cannot change through a write() while the caller holds
 * it, since a content transaction waits for every hold to go.  They can
 * change through a shared mapping that may store into the object, which
 * is why no hint is given while one exists, and why a mapping that may
 * store drops the page's ISYNCED before it is made.
 */
uint32_t
vm_object_page_map_attr(
	struct vm_object_page *page,
	uint32_t attr,
	unsigned *stamp)
{
	struct vm_object *object;
	unsigned long irq;
	uint32_t prepared;

	/* Starts from the attributes without any hint. */
	prepared = attr & ~(uint32_t)HAL_SPACE_ISYNCED;
	*stamp = 0;

	/* A mapping that neither stores nor executes leaves the page as it is. */
	if ((attr & (HAL_SPACE_WRITE | HAL_SPACE_EXEC)) == 0)
		return prepared;

	/* A page no object owns has no lock to decide under. */
	object = page->owner;
	if (object == NULL)
		return prepared;

	/* Decides under the owner's lock, noting the drops so far. */
	irq = spin_lock_irqsave(&object->lock);

	if ((attr & HAL_SPACE_WRITE) != 0) {
		/*
		 * A mapping that may store may change the bytes, from the moment
		 * the HAL makes it, before vm_object_mapping_add() records it:
		 * marks the object as stored into now, so that no mapping in
		 * between sets ISYNCED or is given the hint.  The mark goes
		 * with the object's last mapping, so a failed map leaves no
		 * harm.
		 */
		object->store_mapped = 1;
		vm_object_page_isync_drop(page);
	} else if ((page->flags & VM_OBJECT_PAGE_ISYNCED) != 0 &&
		   object->store_mapped == 0) {
		/* The instruction stream already follows the bytes. */
		prepared |= HAL_SPACE_ISYNCED;
	}
	*stamp = page->isync_drops;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Succeeded: the attributes to map with. */
	return prepared;
}

/*
 * Records that a mapping prepared by vm_object_page_map_attr() was made.
 *
 * An executable mapping that cannot store and was made without the hint
 * synchronized the instruction stream with the bytes; unless they may have
 * changed since it was prepared, the page keeps that as ISYNCED.  The
 * caller still holds the page, by its fault's hold or by a mapping.
 */
void
vm_object_page_map_done(
	struct vm_object_page *page,
	uint32_t attr,
	unsigned stamp)
{
	struct vm_object *object;
	unsigned long irq;

	/* Only an executable mapping that cannot store synchronized anything. */
	if ((attr & HAL_SPACE_EXEC) == 0)
		return;
	if ((attr & HAL_SPACE_WRITE) != 0)
		return;

	/* A mapping made with the hint found the page synchronized already. */
	if ((attr & HAL_SPACE_ISYNCED) != 0)
		return;

	/* A port need not synchronize an uncached or device mapping at all. */
	if ((attr & (HAL_SPACE_NOCACHE | HAL_SPACE_DEVICE | HAL_SPACE_WC)) != 0)
		return;

	/* A page no object owns has no lock to record under. */
	object = page->owner;
	if (object == NULL)
		return;

	/*
	 * Sets ISYNCED only if no drop came in between, no transaction owns
	 * the page, and no shared mapping may store into the object.
	 */
	irq = spin_lock_irqsave(&object->lock);

	if (page->isync_drops == stamp &&
	    (page->flags & (VM_OBJECT_PAGE_BUSY |
	     VM_OBJECT_PAGE_FILL |
	     VM_OBJECT_PAGE_ERROR)) == 0 &&
	    object->store_mapped == 0)
		page->flags |= VM_OBJECT_PAGE_ISYNCED;

	spin_unlock_irqrestore(&object->lock, irq);
}

/*
 * Drops a page's ISYNCED before its bytes may change.
 *
 * The caller holds the owner's lock.  Each drop is counted, so that a
 * mapping prepared before it does not set ISYNCED again afterwards.
 */
void
vm_object_page_isync_drop(
	struct vm_object_page *page)
{
	page->flags &= ~VM_OBJECT_PAGE_ISYNCED;
	page->isync_drops++;
}

/*
 * Copies into or out of a pinned page once it is not busy.  A copy out of it
 * goes on while a write-back carries its bytes to the disk, as they do not
 * change; a copy into it waits for the write-back to end.
 */
static int
vm_object_page_pin_copy(
	struct vm_object_page *page,
	size_t offset,
	void *buffer,
	size_t length,
	int write,
	int nowait)
{
	struct vm_object *object;
	unsigned long irq;
	int error;
	uint64_t sequence;

	/* Rejects a call that names no page to copy through. */
	if (page == NULL)
		return EINVAL;

	/* Rejects a call that names no buffer to copy from or into. */
	if (buffer == NULL)
		return EINVAL;

	/* Rejects a page that no object owns, because it has no lock to take. */
	object = page->owner;
	if (object == NULL)
		return EINVAL;

	/* Rejects a start that lies past the end of the page. */
	if (offset > PAGE_SIZE)
		return EINVAL;

	/* Rejects a run that would reach past the end of the page. */
	if (length > PAGE_SIZE - offset)
		return EINVAL;

	/*
	 * Waits, still pinned, for the page to leave its busy owner; a write
	 * also waits for it to leave any write-back.
	 */
	irq = spin_lock_irqsave(&object->lock);

	for (;;) {
		if (page->owner != object || page->pin_count == 0) {
			spin_unlock_irqrestore(&object->lock, irq);
			return EINVAL;
		}

		if ((page->flags & VM_OBJECT_PAGE_BUSY) == 0 &&
		    (!write || (page->flags & VM_OBJECT_PAGE_WRITEBACK) == 0))
			break;

		/* A caller that may not wait is told the page is taken. */
		if (nowait) {
			spin_unlock_irqrestore(&object->lock, irq);
			return EBUSY;
		}

		/*
		 * A copy out of the page is kept out by the busy state alone,
		 * and is counted so that a write-back letting it go wakes it.
		 */
		if (!write)
			vm_object_busy_waiter_enter(object);
		sequence = waitq_sequence(&object->page_waitq);
		error = waitq_sleep(&object->page_waitq, &object->lock, sequence, 0, 0);
		if (!write)
			vm_object_busy_waiter_leave(object);

		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&object->lock, irq);
			return error;
		}
	}

	/*
	 * Orphan writes stay dirty so abort can restore the old cache image.
	 * Commit discards the orphan without ever putting it on writeback.
	 * A write is a store into a user's mapping, judged as one.
	 */
	if (write) {
		kern_memcpy((uint8_t *)hal_pmem_to_kernel(page->pmem.paddr) + offset, buffer, length);
		vm_object_page_store_mark(page);
	} else {
		kern_memcpy(buffer, (const uint8_t *)hal_pmem_to_kernel(page->pmem.paddr) + offset, length);
	}

	spin_unlock_irqrestore(&object->lock, irq);

	return 0;
}
