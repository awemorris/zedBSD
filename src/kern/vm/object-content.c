/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Changes to an object's content and size: the content and resize
 * transactions, inode I/O waits and coherent reads.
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
 * The most idle, clean and unmapped pages a content transaction takes under
 * one hold of the object lock, with interrupts off.
 */
#define VM_OBJECT_CONTENT_BATCH 64U

/*
 * Optional collaborators.
 *
 * Each of these lives in a translation unit that some platforms leave out of
 * the kernel, so the reference is weak and every call site tests it first.
 */
extern void writeback_ticket_commit(struct writeback_ticket *, size_t) __attribute__((weak));
extern int disk_cache_acquire(struct disk *, struct disk **) __attribute__((weak));
extern void disk_cache_release(struct disk *) __attribute__((weak));
extern int vmspace_object_page_revoke(struct vm_object_page *, uint32_t *) __attribute__((weak));
extern struct file *file_object_file(struct file *file) __attribute__((weak));

static int inode_io_quiet(struct inode *inode, int own_hold);
static void vm_object_content_finish(struct vm_object_content *content, const void *buffer, size_t committed, int commit);
static void vm_object_resize_finish(struct vm_object_resize *resize, off_t logical_size, int commit);
static uint64_t content_first_position(uint64_t start);
static struct vm_object_page *content_page_locked(struct vm_object *object, uint64_t position, uint64_t end);
static void content_page_commit_locked(const struct vm_object_content *content, struct vm_object_page *page, const void *buffer, uint64_t write_start, uint64_t write_end);
static int resize_grow_keep_eof_page(struct vm_object *object, off_t old_size);

/*
 * Waits until an inode has no resize, content, or read transaction, no
 * write holding it, and no object in final teardown.
 */
int
vm_object_inode_io_wait(
	struct inode *inode)
{
	int error;

	/* Waits for every transaction and hold to go. */
	error = inode_io_quiet(inode, 0);
	if (error != 0)
		return error;

	/* Succeeded: the inode is quiet. */
	return 0;
}

/*
 * Tests whether an inode has a resize, content, or read transaction, or a
 * write holding it.
 */
int
vm_object_inode_resize_active(
	struct inode *inode)
{
	unsigned long irq;
	int active;

	/* Ignores a missing inode. */
	if (inode == NULL)
		return 0;

	/* Samples the gates together. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	active = 0;
	if (inode->i_vm_resize_active != 0 ||
	    inode->i_vm_content_active != 0 ||
	    inode->i_vm_content_readers != 0 ||
	    inode->i_vm_write_held != 0)
		active = 1;

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);

	/* Reports the sampled state. */
	return active;
}

/*
 * Holds an inode for a write that has written a part of its bytes and is
 * about to drop the I/O lock to wait.
 *
 * Nobody else begins a read, a write or a resize until the hold ends.  The
 * caller holds the inode's I/O lock.
 *
 * A write that has written a part of its bytes and comes back from waiting
 * for the device to take dirty data can pass another write's hold, and ends
 * that hold with its own.
 */
void
vm_object_write_hold(
	struct inode *inode)
{
	unsigned long irq;

	/* Ignores a missing inode. */
	if (inode == NULL)
		return;

	/* Raises the hold. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	inode->i_vm_write_held = 1;

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
}

/*
 * Waits as vm_object_inode_io_wait() does, for the write that holds the
 * inode: its own hold does not keep it.
 */
int
vm_object_write_hold_wait(
	struct inode *inode)
{
	int error;

	/* Waits for the transactions and the readers to go. */
	error = inode_io_quiet(inode, 1);
	if (error != 0)
		return error;

	/* Succeeded: only the hold remains. */
	return 0;
}

/*
 * Ends a write's hold and wakes those it kept waiting.
 *
 * The write calls this after it has taken the inode's I/O lock again, so
 * that nobody takes the lock before it.
 */
void
vm_object_write_hold_end(
	struct inode *inode)
{
	unsigned long irq;

	/* Ignores a missing inode. */
	if (inode == NULL)
		return;

	/* Lowers the hold and wakes the waiters. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	inode->i_vm_write_held = 0;
	waitq_wake_all(&inode->i_vm_waitq);

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
}

/*
 * Takes a read lease on an inode's content, excluding resizes and
 * content writes.
 */
int
vm_object_content_read_begin(
	struct inode *inode)
{
	unsigned long irq;

	/* Rejects anything but a regular file. */
	if (inode == NULL || inode->i_type != INODE_REG)
		return EINVAL;

	/* Counts the reader unless a transaction is in progress. */

	/* Refuses a reader while a resize or a write owns or holds the inode. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);
	if (inode->i_vm_resize_active ||
	    inode->i_vm_content_active ||
	    inode->i_vm_write_held) {
		spin_unlock_irqrestore(&inode->i_vm_lock, irq);
		return EBUSY;
	}

	/* Refuses a reader the counter cannot hold. */
	if (inode->i_vm_content_readers == UINT_MAX) {
		spin_unlock_irqrestore(&inode->i_vm_lock, irq);
		return EOVERFLOW;
	}

	inode->i_vm_content_readers++;

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);

	/* Reports the taken lease. */
	return 0;
}

/*
 * Releases a read lease, waking transactions waiting for the last one.
 */
void
vm_object_content_read_end(
	struct inode *inode)
{
	unsigned long irq;

	/* Ignores a missing inode. */
	if (inode == NULL)
		return;

	/* Counts the reader down. */
	irq = spin_lock_irqsave(&inode->i_vm_lock);

	if (inode->i_vm_content_readers == 0)
		HAL_FATAL("VM content read lease underflow");

	inode->i_vm_content_readers--;
	if (inode->i_vm_content_readers == 0)
		waitq_wake_all(&inode->i_vm_waitq);

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
}

/*
 * Reports whether an inode has a published object: 1, 0, or -EAGAIN
 * while one is in final teardown.
 */
int
vm_object_cache_published(
	struct inode *inode)
{
	struct vm_object *object;
	bool enabled;
	int result;

	/* Rejects a missing inode. */
	if (inode == NULL)
		return -EINVAL;

	/* Classifies the registry entry. */
	enabled = vm_object_registry_lock();

	/* Classifies the registry entry the inode has, if it has one. */
	object = vm_object_find_by_inode_locked(inode);
	if (object == NULL)
		result = 0;
	else if ((object->flags & VM_OBJECT_DETACHING) != 0)
		result = -EAGAIN;
	else
		result = 1;

	vm_object_registry_unlock(enabled);

	/* Reports a teardown in progress as a refusal. */
	if (result < 0)
		return result;

	/* Succeeded: reports whether an object is published. */
	return result;
}

/*
 * Begins a content write transaction on a file's inode.
 *
 * The transaction may nest inside a prepared resize by the same owner.
 * A published object is marked so that faults wait for the commit.
 */
int
vm_object_content_begin(
	struct file *file,
	off_t offset,
	size_t length,
	struct vm_object_resize *resize_owner,
	struct vm_object_content *content)
{
	struct inode *inode;
	struct file *obj_file;
	struct vm_object *object;
	unsigned long inode_irq;
	unsigned long object_irq;
	uint64_t generation;
	bool enabled;

	/* Rejects a missing file or content, or a range that wraps. */
	if (file == NULL ||
	    content == NULL ||
	    offset < 0 ||
	    (uint64_t)offset + length < (uint64_t)offset)
		return EINVAL;

	kern_memset(content, 0, sizeof(*content));

	/* An empty range needs no transaction. */
	if (length == 0)
		return 0;

	/* Requires a regular file that carries VM state. */
	inode = file_vm_inode(file);
	if (inode == NULL || inode->i_type != INODE_REG)
		return EINVAL;

	/* Only one content transaction runs, and never under a read lease. */
	enabled = vm_object_registry_lock();
	inode_irq = spin_lock_irqsave(&inode->i_vm_lock);

	if (inode->i_vm_content_active ||
	    inode->i_vm_content_readers != 0 ||
	    inode->i_vm_write_held) {
		spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);
		vm_object_registry_unlock(enabled);
		return EBUSY;
	}

	/* A resize owner must own the inode's current prepared resize. */
	if (resize_owner != NULL) {
		if (!resize_owner->active ||
		    !resize_owner->prepared ||
		    resize_owner->inode != inode ||
		    !inode->i_vm_resize_active ||
		    inode->i_vm_resize_generation != resize_owner->generation) {
			spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);
			vm_object_registry_unlock(enabled);
			return EINVAL;
		}
	} else if (inode->i_vm_resize_active) {
		spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);
		vm_object_registry_unlock(enabled);
		return EBUSY;
	}

	/* Refuses an object that is already tearing down. */
	object = vm_object_find_by_inode_locked(inode);
	if (object != NULL && (object->flags & VM_OBJECT_DETACHING) != 0) {
		spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);
		vm_object_registry_unlock(enabled);
		return EAGAIN;
	}

	/* Publishes the transaction on the inode and the object. */
	generation = vm_object_next_inode_content_generation_locked(inode);
	inode->i_vm_content_active = 1;
	inode->i_vm_content_start = offset;
	inode->i_vm_content_end = offset + (off_t)length;
	if (object != NULL) {
		object_irq = spin_lock_irqsave(&object->lock);
		if ((object->flags & VM_OBJECT_CONTENT) != 0)
			HAL_FATAL("VM object content gate diverged from inode");
		object->flags |= VM_OBJECT_CONTENT;
		object->content_generation = generation;
		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, object_irq);
		object->active_operations++;
		if (object->active_operations == 0)
			HAL_FATAL("VM object operation counter overflow");

		/* A mapped object keeps the writer that may flush its pages. */
		if (object->mapping_count != 0 && object->write_file == NULL) {
			obj_file = file;
			if (file_object_file != NULL)
				obj_file = file_object_file(file);
			if (obj_file != NULL) {
				file_ref(obj_file);
				object->write_file = obj_file;
			}
		}
	}

	spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);

	vm_object_registry_unlock(enabled);

	/* Describes the transaction to its caller. */
	content->inode = inode;
	content->resize_owner = resize_owner;
	content->offset = offset;
	content->length = length;
	content->generation = generation;
	content->active = 1;

	/* Reports the begun transaction. */
	return 0;
}

/*
 * Prepares a content transaction by revoking and flushing the cached
 * pages it overlaps.
 *
 * The pages stay busy under the transaction until it finishes, so no
 * fault or pin can see the old data once the backend changes.
 */
int
vm_object_content_prepare(
	struct vm_object_content *content)
{
	struct vm_object *object;
	uint64_t start;
	uint64_t end;
	bool enabled;
	int first_error;
	unsigned long irq;
	struct vm_object_page *page;
	int dirty;
	int has_mappings;
	struct vm_object_page *scan;
	uint64_t position;
	int overlaps;
	int wait;
	uint64_t sequence;
	int error;
	uint32_t observed;
	unsigned batched;

	first_error = 0;

	/* Rejects an inactive transaction. */
	if (content == NULL || !content->active || content->inode == NULL)
		return EINVAL;
	start = (uint64_t)content->offset;
	end = start + content->length;

	/* Holds the object across the page work; none means nothing cached. */
	enabled = vm_object_registry_lock();
	object = vm_object_find_by_inode_locked(content->inode);
	if (object != NULL) {
		irq = spin_lock_irqsave(&object->lock);
		if ((object->flags & VM_OBJECT_CONTENT) == 0 ||
		    object->content_generation != content->generation)
			HAL_FATAL("VM object lost content transaction");
		spin_unlock_irqrestore(&object->lock, irq);
		refcount_get(&object->refs);
	}

	vm_object_registry_unlock(enabled);

	/* An uncached inode has no page to prepare. */
	if (object == NULL) {
		content->prepared = 1;
		return 0;
	}

	/*
	 * Takes each overlapping page in turn once it is idle, in offset order
	 * through the page index, resuming after the page taken last.
	 * Searching the whole page list from its head for every page made a
	 * write over a file whose pages a read had cached quadratic in the
	 * resident pages.
	 */
	position = content_first_position(start);
	batched = 0;
	irq = spin_lock_irqsave(&object->lock);
	for (;;) {
		/* Waits for the next overlapping page to become takeable. */
		page = NULL;
		for (;;) {
			/* Looks for the next overlapping page this transaction has not taken. */
			wait = 0;
			scan = content_page_locked(object, position, end);
			while (scan != NULL) {
				/* Stops at a page inside the range that is not taken yet. */
				overlaps = vm_object_page_overlaps(scan, start, end);
				if (overlaps && scan->content_generation != content->generation)
					break;

				/* Moves past a page outside the range or already taken. */
				scan = content_page_locked(object, (uint64_t)scan->offset + 1U, end);
			}

			/* Waits out a page that is busy or held, or takes an idle one. */
			if (scan != NULL &&
			    ((scan->flags & (VM_OBJECT_PAGE_BUSY |
			      VM_OBJECT_PAGE_WRITEBACK)) != 0 ||
			     scan->hold_count != scan->pin_count)) {
				wait = 1;
			} else {
				page = scan;
			}

			/* Stops once a page is found or none has to be waited for. */
			if (page != NULL || !wait)
				break;

			/* Sleeps until the object reports page progress. */
			sequence = waitq_sequence(&object->page_waitq);
			error = waitq_sleep(&object->page_waitq,
			    &object->lock, sequence, 0, 0);
			if (error != 0 && error != EAGAIN) {
				first_error = error;
				break;
			}
		}

		/* Ends the pass when no page is left or the wait failed. */
		if (page == NULL || first_error != 0)
			break;

		/* Takes the page out of service for this transaction, and the search past it. */
		page->flags |= VM_OBJECT_PAGE_BUSY;
		vm_object_page_isync_drop(page);
		vm_object_prefetch_retire(page);
		page->content_generation = content->generation;
		has_mappings = page->mapping_count != 0;
		position = (uint64_t)page->offset + 1U;

		/*
		 * A page no mapping can change and with nothing to write back
		 * is taken whole here, under the same hold of the lock as the
		 * pages before it, a bounded number of them, so that a write
		 * over a file whose clean pages a read cached does not take
		 * and let go of the lock three times for each page.
		 */
		if (!has_mappings && (page->flags & VM_OBJECT_PAGE_DIRTY) == 0) {
			page->write_dirty_generation = page->dirty_generation;
			batched++;
			if (batched < VM_OBJECT_CONTENT_BATCH)
				continue;

			/* Lets interrupts in between two batches. */
			batched = 0;
			spin_unlock_irqrestore(&object->lock, irq);
			irq = spin_lock_irqsave(&object->lock);
			continue;
		}

		batched = 0;
		spin_unlock_irqrestore(&object->lock, irq);

		/* Revokes the mappings, collecting the hardware dirty bit. */
		observed = 0;
		error = 0;
		if (has_mappings) {
			if (vmspace_object_page_revoke == NULL)
				error = EOPNOTSUPP;
			else
				error = vmspace_object_page_revoke(page,
				    &observed);
		}

		/* Folds the revoked state into the page's dirty record. */
		irq = spin_lock_irqsave(&object->lock);
		if ((observed & HAL_SPACE_PAGE_DIRTY) != 0) {
			vm_object_page_store_mark(page);
		}

		dirty = (page->flags & VM_OBJECT_PAGE_DIRTY) != 0;
		page->write_dirty_generation = page->dirty_generation;
		spin_unlock_irqrestore(&object->lock, irq);

		/* Writes a dirty page back before the caller overwrites it, marked as under write-back meanwhile. */
		if (error == 0 && dirty) {
			irq = spin_lock_irqsave(&object->lock);
			page->flags |= VM_OBJECT_PAGE_WRITEBACK;
			spin_unlock_irqrestore(&object->lock, irq);
			error = vm_object_write_page_data(object, page,
			    object->logical_size, 0);
		}

		/* Clears the dirty record only for a write nothing raced, and goes on under the lock. */
		irq = spin_lock_irqsave(&object->lock);
		page->flags &= ~VM_OBJECT_PAGE_WRITEBACK;
		if (error == 0 && dirty &&
		    page->dirty_generation == page->write_dirty_generation) {
			vm_object_clear_page_dirty_locked(page);

			/* The page was written: its failures and its batch limit start again. */
			page->write_failures = 0;
			page->write_limit = 0;

			/* No barrier covers this write: the next msync() waits for one. */
			object->unsettled++;
		} else if (error != 0) {
			vm_object_record_writeback_error_locked(object, error);
			first_error = error;
		}

		if (first_error != 0)
			break;
	}
	spin_unlock_irqrestore(&object->lock, irq);

	/* A failure releases the pages taken so far. */
	if (first_error != 0) {
		irq = spin_lock_irqsave(&object->lock);
		vm_object_content_release_pages_locked(object, content);
		spin_unlock_irqrestore(&object->lock, irq);
	} else {
		content->prepared = 1;
	}

	/* Drops the reference this transaction held on the object. */
	if (refcount_put(&object->refs))
		HAL_FATAL("content transaction lost registry reference");

	/* Reports the preparation result. */
	return first_error;
}

/*
 * Commits a content transaction, copying the written bytes into the
 * cached pages.
 */
void
vm_object_content_commit(
	struct vm_object_content *content,
	const void *buffer,
	size_t committed)
{
	vm_object_content_finish(content, buffer, committed, 1);
}

/*
 * Abandons a content transaction, leaving the cached pages as they were.
 */
void
vm_object_content_abort(
	struct vm_object_content *content)
{
	vm_object_content_finish(content, NULL, 0, 0);
}

/*
 * Reads from an inode through its published object, faulting pages in.
 *
 * Reports ENOENT without a published object; a short read at the end
 * of file is not an error.
 */
int
vm_object_read_coherent(
	struct inode *inode,
	off_t offset,
	void *buffer,
	size_t length,
	ssize_t *result)
{
	int error;

	/* Preserves the existing coherent-read contract for callers without feedback. */

	/* Reports the failure. */
	error = vm_object_read_coherent_useful(inode, offset, buffer, length, result, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reads coherent bytes while reporting newly confirmed speculative consumption.
 */
int
vm_object_read_coherent_useful(
	struct inode *inode,
	off_t offset,
	void *buffer,
	size_t length,
	ssize_t *result,
	size_t *useful)
{
	struct vm_object *object;
	struct disk *cache_disk;
	uint8_t *bytes;
	size_t done;
	bool enabled;
	int error;
	uint64_t sequence;
	struct vm_object_page *page;
	off_t current;
	off_t logical_size;
	off_t page_offset;
	size_t in_page;
	size_t chunk;
	unsigned long irq;
	ssize_t populated;
	int handled;
	int stop;
	size_t consumed;
	uint64_t started;
	int waited;

	if (useful != NULL)
		*useful = 0;
	bytes = buffer;
	done = 0;
	error = 0;
	started = 0;

	/* Rejects a missing inode, result, or buffer, or a negative offset. */
	if (inode == NULL ||
	    result == NULL ||
	    offset < 0 ||
	    (buffer == NULL && length != 0))
		return EINVAL;

retry_lookup:
	/* Holds the object as an operation, waiting out a teardown. */
	enabled = vm_object_registry_lock();
	object = vm_object_find_by_inode_locked(inode);
	if (object == NULL) {
		vm_object_registry_unlock(enabled);
		return ENOENT;
	}

	/* Waits out a teardown and looks the object up again. */
	if ((object->flags & VM_OBJECT_DETACHING) != 0) {
		sequence = waitq_sequence(&object->registry_waitq);
		object->registry_waiters++;
		if (object->registry_waiters == 0)
			HAL_FATAL("VM object registry waiter overflow");
		refcount_get(&object->refs);
		vm_object_registry_unlock(enabled);
		error = vm_object_wait_registry_transition(object, sequence);
		if (error == 0 || error == EAGAIN)
			goto retry_lookup;
		return error;
	}

	/* Counts this read as an operation and pins the object. */
	object->active_operations++;
	if (object->active_operations == 0)
		HAL_FATAL("VM object read operation counter overflow");
	refcount_get(&object->refs);
	vm_object_registry_unlock(enabled);

	/* Covers cache hits with the same detach barrier as device-backed reads. */
	cache_disk = NULL;
	if (inode->i_mount != NULL && inode->i_mount->m_disk != NULL &&
	    disk_cache_acquire != NULL && disk_cache_release != NULL)
		error = disk_cache_acquire(inode->i_mount->m_disk, &cache_disk);

	/* Reports device retirement as an error rather than the fault EOF sentinel. */
	if (error != 0) {
		vm_object_operation_end(object);
		if (refcount_put(&object->refs))
			vm_object_destroy(object);
		return error;
	}

	/* Copies resident pages or bounded miss runs up to the end of file. */
	while (error == 0 && done < length) {
		/* Places the next byte inside its page and clamps the copy. */
		current = offset + (off_t)done;
		page_offset = current & ~(off_t)(PAGE_SIZE - 1U);
		in_page = (size_t)(current - page_offset);
		chunk = PAGE_SIZE - in_page;
		irq = spin_lock_irqsave(&object->lock);
		logical_size = object->logical_size;
		spin_unlock_irqrestore(&object->lock, irq);
		if (current >= logical_size)
			break;
		if (chunk > length - done)
			chunk = length - done;
		if ((off_t)chunk > logical_size - current)
			chunk = (size_t)(logical_size - current);

		/* Serves an absent run through one bounded internal backend request. */
		error = vm_object_cache_read_missing(object, current, bytes + done,
		    length - done, &populated, &handled, &stop);
		if (error != 0)
			break;
		if (handled) {
			done += (size_t)populated;
			if (stop || populated == 0)
				break;
			started = 0;
			continue;
		}

		/*
		 * Faults the page in and copies the overlapping bytes out of
		 * it; a page under write-back is read without waiting for it.
		 */
		error = vm_object_fault(object, page_offset, 0, NULL, &page);
		if (error == ENOMEM) {
			/*
			 * The fault gave up its frame and holds nothing: waits
			 * for memory and faults the page again, rather than
			 * cutting the read short.
			 */
			waited = vm_reclaim_wait_retry(&started,
			    VM_STALL_OBJECT_FRAME, 0);
			if (waited == 0) {
				error = 0;
				continue;
			}
		}
		if (error != 0)
			break;
		irq = spin_lock_irqsave(&object->lock);
		if (page->hold_count == 0)
			HAL_FATAL("VM object coherent read lost fault hold");
		kern_memcpy_ram(bytes + done, (const uint8_t *)hal_pmem_to_kernel(page->pmem.paddr) + in_page,
		    chunk);

		/* Credits the prefetch that made this page resident. */
		consumed = vm_object_prefetch_consume(page, in_page, chunk);
		if (useful != NULL)
			*useful += consumed;

		/* Releases the fault hold and reports the progress. */
		page->hold_count--;
		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, irq);
		done += chunk;
		started = 0;
	}

	/* Releases the device admission and the object this read held. */
	if (cache_disk != NULL)
		disk_cache_release(cache_disk);
	vm_object_operation_end(object);
	if (refcount_put(&object->refs))
		vm_object_destroy(object);

	/* Data, a clean end, or the end of file is a success. */
	if (done != 0 || error == 0 || error == ENXIO) {
		*result = (ssize_t)done;
		return 0;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Begins a resize transaction on an inode.
 *
 * A published object records the transaction so faults wait for it; a
 * resize to the current size completes immediately.
 */
int
vm_object_resize_begin(
	struct inode *inode,
	off_t target_size,
	struct vm_object_resize *resize)
{
	struct vm_object *object;
	unsigned long inode_irq;
	unsigned long object_irq;
	uint64_t generation;
	bool enabled;

	/* Rejects a missing inode or result, or a negative size. */
	if (inode == NULL || resize == NULL || target_size < 0)
		return EINVAL;
	kern_memset(resize, 0, sizeof(*resize));

	/* Only one transaction runs, and never under a read lease. */
	enabled = vm_object_registry_lock();

	/* Refuses a resize under another transaction, a reader or a hold. */
	inode_irq = spin_lock_irqsave(&inode->i_vm_lock);
	if (inode->i_vm_resize_active ||
	    inode->i_vm_content_active ||
	    inode->i_vm_content_readers != 0 ||
	    inode->i_vm_write_held) {
		spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);
		vm_object_registry_unlock(enabled);
		return EBUSY;
	}

	/* Refuses an object that is already tearing down. */
	object = vm_object_find_by_inode_locked(inode);
	if (object != NULL && (object->flags & VM_OBJECT_DETACHING) != 0) {
		spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);
		vm_object_registry_unlock(enabled);
		return EAGAIN;
	}

	/*
	 * Once published, the object's EOF is authoritative for mappings.
	 * Generic writes/truncates keep it equal to inode->i_size.
	 */
	resize->old_size = inode->i_size;
	if (object != NULL) {
		object_irq = spin_lock_irqsave(&object->lock);
		if ((object->flags & VM_OBJECT_RESIZING) != 0)
			HAL_FATAL("VM object resize state diverged from inode");
		resize->old_size = object->logical_size;
		spin_unlock_irqrestore(&object->lock, object_irq);
	}

	/* A resize to the current size has nothing to publish. */
	resize->inode = inode;
	resize->target_size = target_size;
	if (resize->old_size == target_size) {
		spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);
		vm_object_registry_unlock(enabled);
		return 0;
	}

	/* Publishes the transaction on the inode and the object. */
	generation = vm_object_next_inode_resize_generation_locked(inode);
	inode->i_vm_resize_active = 1;
	inode->i_vm_resize_old_size = resize->old_size;
	inode->i_vm_resize_target_size = target_size;
	resize->generation = generation;
	resize->active = 1;
	if (object != NULL) {
		object_irq = spin_lock_irqsave(&object->lock);
		object->flags |= VM_OBJECT_RESIZING;
		object->resize_generation = generation;
		object->size_generation = generation;
		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, object_irq);
		object->active_operations++;
		if (object->active_operations == 0)
			HAL_FATAL("VM object operation counter overflow");
	}

	spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);

	vm_object_registry_unlock(enabled);

	/* Reports the begun transaction. */
	return 0;
}

/*
 * Prepares a resize transaction: a shrink writes back and invalidates the
 * pages the new end of file affects; a growth clears the cached page the
 * old end falls in past that end.
 */
int
vm_object_resize_prepare(
	struct vm_object_resize *resize)
{
	struct vm_object *object;
	uint64_t start;
	uint64_t length;
	bool enabled;
	int error;

	error = 0;

	/* Rejects an inactive transaction. */
	if (resize == NULL || !resize->active || resize->inode == NULL)
		return EINVAL;

	/* Holds the object across the page work; none means nothing cached. */
	enabled = vm_object_registry_lock();
	object = vm_object_find_by_inode_locked(resize->inode);
	if (object != NULL) {
		if ((object->flags & VM_OBJECT_RESIZING) == 0 ||
		    object->resize_generation != resize->generation)
			HAL_FATAL("VM object lost resize transaction");
		refcount_get(&object->refs);
	}

	vm_object_registry_unlock(enabled);
	if (object == NULL) {
		resize->prepared = 1;
		return 0;
	}

	/*
	 * Shrink invalidates every possibly discarded page.  Grow only needs
	 * the old partial EOF page; it may contain mmap stores beyond the old
	 * EOF, which must never become visible after extension.
	 */
	if (resize->target_size < resize->old_size) {
		start = (uint64_t)resize->target_size &
		    ~(uint64_t)(PAGE_SIZE - 1U);
		length = (uint64_t)resize->old_size - start;
	} else if (resize->old_size != 0 &&
	    ((uint64_t)resize->old_size & (PAGE_SIZE - 1U)) != 0) {
		start = (uint64_t)resize->old_size &
		    ~(uint64_t)(PAGE_SIZE - 1U);
		length = (uint64_t)resize->old_size - start;

		/*
		 * Keeps the page in the cache with its bytes past the old
		 * end cleared, rather than writing it back and dropping it:
		 * a write that appends a little at a time would otherwise
		 * write the page and read it back on every call.  A page
		 * that cannot be kept that way goes as a shrink's does.
		 */
		error = resize_grow_keep_eof_page(object, resize->old_size);
		if (error != EAGAIN)
			length = 0;
		else
			error = 0;
	} else {
		start = 0;
		length = 0;
	}

	if (length != 0)
		error = vm_object_sync_range_internal(object, (off_t)start,
		    (size_t)length, MS_SYNC | MS_INVALIDATE, 0, 1,
		    resize->target_size);
	if (refcount_put(&object->refs))
		HAL_FATAL("resize transaction lost VM object registry reference");
	if (error == 0)
		resize->prepared = 1;

	/* Reports why the preparation failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Keeps the page the old end of file falls in through a growth, the caller
 * owning the resize: takes the page once it is idle, revokes its mappings,
 * clears its bytes past the old end and puts it back into service.  Those
 * bytes are not the file's; a store through a mapping may have changed them,
 * and the growth has to show them as zeroes.  The file holds zeroes past its
 * end on the backend as well, so a page that is not cached needs nothing.
 *
 * Reports EAGAIN when the page has to be written back and dropped instead:
 * a pin may still copy into it, or its contents are not to be trusted.
 */
static int
resize_grow_keep_eof_page(
	struct vm_object *object,
	off_t old_size)
{
	struct vm_object_page *page;
	uint8_t *bytes;
	uint64_t sequence;
	off_t start;
	unsigned long irq;
	uint32_t observed;
	size_t keep;
	size_t index;
	int has_mappings;
	int error;

	/* The page the old end falls in, and the file's bytes it holds. */
	start = old_size & ~(off_t)(PAGE_SIZE - 1U);
	keep = (size_t)(old_size - start);

	/* An old end on a page boundary leaves no bytes of the file's in a page to keep. */
	if (keep == 0)
		return 0;

	/*
	 * Waits until the page is idle, as a resize's write-back would: no
	 * transaction owns it, no write-back is writing it, and no reader
	 * other than a pin holds it.  RESIZING keeps new faults away.
	 */
	irq = spin_lock_irqsave(&object->lock);
	for (;;) {
		/* A page that is not cached has nothing to clear. */
		page = vm_object_find_page(object, start);
		if (page == NULL) {
			spin_unlock_irqrestore(&object->lock, irq);
			return 0;
		}

		/* Stops waiting once the page is idle. */
		if ((page->flags & (VM_OBJECT_PAGE_BUSY | VM_OBJECT_PAGE_WRITEBACK)) == 0 &&
		    page->hold_count == page->pin_count)
			break;

		/* Sleeps until the object reports page progress, and looks again. */
		sequence = waitq_sequence(&object->page_waitq);
		error = waitq_sleep(&object->page_waitq, &object->lock, sequence, 0, 0);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&object->lock, irq);
			return error;
		}
	}

	/*
	 * Leaves to the write-back a page a pin may copy into after the clear
	 * (the write-back orphans it), and one whose contents a failed read
	 * or write left uncertain.
	 */
	if (page->pin_count != 0 ||
	    (page->flags & (VM_OBJECT_PAGE_ERROR |
	     VM_OBJECT_PAGE_ORPHANED |
	     VM_OBJECT_PAGE_FILL |
	     VM_OBJECT_PAGE_WRITE_FAILED)) != 0) {
		spin_unlock_irqrestore(&object->lock, irq);
		return EAGAIN;
	}

	/* Takes the page out of service while its mappings go; its tail may be cleared. */
	page->flags |= VM_OBJECT_PAGE_BUSY;
	vm_object_page_isync_drop(page);
	has_mappings = page->mapping_count != 0;

	spin_unlock_irqrestore(&object->lock, irq);

	/* Revokes the mappings, collecting the hardware dirty bit. */
	observed = 0;
	error = 0;
	if (has_mappings) {
		if (vmspace_object_page_revoke == NULL)
			error = EOPNOTSUPP;
		else
			error = vmspace_object_page_revoke(page, &observed);
	}

	irq = spin_lock_irqsave(&object->lock);

	/* Folds the revoked state into the page's dirty record. */
	if ((observed & HAL_SPACE_PAGE_DIRTY) != 0)
		vm_object_page_store_mark(page);

	/*
	 * Gives the page to the write-back when a pin, a holder or a mapping
	 * reached it while the mappings were revoked.
	 */
	if (error == 0 &&
	    (page->pin_count != 0 ||
	     page->hold_count != 0 ||
	     page->mapping_count != 0 ||
	     page->mappings != NULL))
		error = EAGAIN;

	/*
	 * Clears the bytes past the old end.  The file has zeroes there
	 * already, so the clear only makes the cache agree with it and does
	 * not make the page dirty (an object may have no writer to write it).
	 */
	if (error == 0) {
		bytes = (uint8_t *)hal_pmem_to_kernel(page->pmem.paddr);

		/* Looks for a byte past the old end that is not zero. */
		for (index = keep; index < PAGE_SIZE; index++) {
			if (bytes[index] != 0)
				break;
		}

		/* Clears them all when one is not. */
		if (index < PAGE_SIZE)
			kern_memset(bytes + keep, 0, PAGE_SIZE - keep);
	}

	/* The file's bytes now go on past the storage the page was known to have. */
	page->backed = 0;

	/* Puts the page back into service. */
	page->flags &= ~VM_OBJECT_PAGE_BUSY;
	waitq_wake_all(&object->page_waitq);

	spin_unlock_irqrestore(&object->lock, irq);

	/* Reports a page left to the write-back, or why it could not be kept. */
	if (error != 0)
		return error;

	/* Succeeded: the page stays cached, reading as zeroes past the old end. */
	return 0;
}

/*
 * Commits a resize transaction with the final size.
 */
void
vm_object_resize_commit(
	struct vm_object_resize *resize,
	off_t logical_size)
{
	vm_object_resize_finish(resize, logical_size, 1);
}

/*
 * Abandons a resize transaction, restoring the old size.
 */
void
vm_object_resize_abort(
	struct vm_object_resize *resize)
{
	off_t old_size;

	if (resize != NULL)
		old_size = resize->old_size;
	else
		old_size = 0;

	vm_object_resize_finish(resize, old_size, 0);
}

/*
 * Gives an unpublished object the inode's end of file and any transaction in
 * progress.
 */
void
vm_object_initialize_eof_locked(
	struct vm_object *object,
	struct inode *inode)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&inode->i_vm_lock);

	/* A resize in progress pins registry teardown until it finishes. */
	if (inode->i_vm_resize_active) {
		/*
		 * Adopts the size the resize started from, and joins the
		 * resize as one more operation holding the object open.
		 */
		object->logical_size = inode->i_vm_resize_old_size;
		object->size_generation = inode->i_vm_resize_generation;
		object->resize_generation = inode->i_vm_resize_generation;
		object->flags |= VM_OBJECT_RESIZING;
		object->active_operations = 1;
	} else {
		/* Adopts the size the file has right now. */
		object->logical_size = inode->i_size;

		/*
		 * Continues the inode's size generation where a past resize
		 * left it, and starts at one when there has never been one.
		 */
		if (inode->i_vm_resize_generation != 0)
			object->size_generation = inode->i_vm_resize_generation;
		else
			object->size_generation = 1U;
	}

	/* So does a content write in progress. */
	if (inode->i_vm_content_active) {
		/*
		 * Adopts the write's content generation and joins it as one
		 * more operation holding the object open.
		 */
		object->flags |= VM_OBJECT_CONTENT;
		object->content_generation = inode->i_vm_content_generation;
		object->active_operations++;

		/* Traps when the operation counter wraps. */
		if (object->active_operations == 0)
			HAL_FATAL("VM object operation counter overflow");
	}

	spin_unlock_irqrestore(&inode->i_vm_lock, irq);
}

/*
 * Waits until no resize or content transaction is active on an object.
 */
int
vm_object_wait_resize(
	struct vm_object *object)
{
	unsigned long irq;
	int error;
	uint64_t sequence;

	/* Sleeps while a resize or content transaction owns the object. */
	irq = spin_lock_irqsave(&object->lock);

	/* Sleeps until no transaction owns the object. */
	while ((object->flags & (VM_OBJECT_RESIZING | VM_OBJECT_CONTENT)) != 0) {
		sequence = waitq_sequence(&object->page_waitq);
		error = waitq_sleep(&object->page_waitq, &object->lock,
		    sequence, 0, 0);
		if (error != 0 && error != EAGAIN) {
			spin_unlock_irqrestore(&object->lock, irq);
			return error;
		}
	}

	spin_unlock_irqrestore(&object->lock, irq);

	/* Reports an object no transaction owns any more. */
	return 0;
}

/*
 * Releases the pages a content transaction took; the caller holds the object
 * lock.
 */
void
vm_object_content_release_pages_locked(
	struct vm_object *object,
	const struct vm_object_content *content)
{
	struct vm_object_page *page;
	uint64_t start;
	uint64_t end;

	/* Puts every page this transaction took, all inside its range, back into service. */
	start = (uint64_t)content->offset;
	end = start + content->length;
	page = content_page_locked(object, content_first_position(start), end);
	while (page != NULL) {
		/* Returns a page of this transaction to service, owned by no transaction. */
		if (page->content_generation == content->generation) {
			page->content_generation = 0;
			page->write_generation = 0;
			page->write_dirty_generation = 0;
			page->flags &= ~VM_OBJECT_PAGE_BUSY;
		}

		/* Goes on with the next page of the range. */
		page = content_page_locked(object, (uint64_t)page->offset + 1U, end);
	}

	/* Wakes whoever waited for those pages. */
	waitq_wake_all(&object->page_waitq);
}

/* Ends a content transaction, copying committed bytes into the taken pages. */
static void
vm_object_content_finish(
	struct vm_object_content *content,
	const void *buffer,
	size_t committed,
	int commit)
{
	struct inode *inode;
	struct vm_object *object;
	unsigned long inode_irq;
	unsigned long object_irq;
	unsigned ended;
	bool enabled;
	struct vm_object_page *page;
	uint64_t write_start;
	uint64_t write_end;
	uint64_t range_end;

	/* Starts with no operation ended. */
	ended = 0;

	/* Ignores an inactive transaction; a commit must be prepared and bounded. */
	if (content == NULL || !content->active || content->inode == NULL)
		return;
	if (commit) {
		/*
		 * Traps on a commit that cannot be honoured: one the
		 * transaction never prepared, one claiming more bytes than
		 * the transaction covers, or one with bytes but no buffer.
		 */
		if (!content->prepared ||
		    committed > content->length ||
		    (committed != 0 && buffer == NULL))
			HAL_FATAL("invalid VM content commit");
	}

	/* Enters the inode under the registry, refusing a lost transaction. */
	inode = content->inode;
	enabled = vm_object_registry_lock();
	inode_irq = spin_lock_irqsave(&inode->i_vm_lock);

	if (!inode->i_vm_content_active ||
	    inode->i_vm_content_generation != content->generation)
		HAL_FATAL("inode lost VM content transaction");

	/* Updates the taken pages from the committed bytes and releases them. */
	object = vm_object_find_by_inode_locked(inode);
	if (object != NULL) {
		write_start = (uint64_t)content->offset;
		write_end = write_start + committed;

		object_irq = spin_lock_irqsave(&object->lock);

		/*
		 * Traps when the object no longer carries this transaction,
		 * because the pages below would then belong to another one.
		 */
		if ((object->flags & VM_OBJECT_CONTENT) == 0 ||
		    object->content_generation != content->generation)
			HAL_FATAL("VM object content generation mismatch");

		/*
		 * Copies the committed bytes into every page this transaction
		 * took, all inside its range, and puts the page back into
		 * service, in one pass in offset order through the page index.
		 */
		range_end = write_start + content->length;
		page = content_page_locked(object, content_first_position(write_start), range_end);
		for (;
		     page != NULL;
		     page = content_page_locked(object, (uint64_t)page->offset + 1U, range_end)) {
			/* Skips a page that belongs to another transaction. */
			if (page->content_generation != content->generation)
				continue;

			/* Updates the page from the committed bytes. */
			if (commit && committed != 0)
				content_page_commit_locked(content, page, buffer, write_start, write_end);

			/* Returns the page to service, owned by no transaction. */
			page->content_generation = 0;
			page->write_generation = 0;
			page->write_dirty_generation = 0;
			page->flags &= ~VM_OBJECT_PAGE_BUSY;
		}

		/* Wakes whoever waited for those pages, and closes the transaction on the object. */
		waitq_wake_all(&object->page_waitq);
		object->flags &= ~VM_OBJECT_CONTENT;
		object->content_generation = vm_object_next_generation(object);
		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, object_irq);

		/* Drops the operation, leaving the finish to the end of the transaction. */
		ended = vm_object_operation_end_locked(object);
	}

	/* Closes the transaction on the inode. */
	inode->i_vm_content_active = 0;
	inode->i_vm_content_start = 0;
	inode->i_vm_content_end = 0;

	(void)vm_object_next_inode_content_generation_locked(inode);
	waitq_wake_all(&inode->i_vm_waitq);

	spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);

	vm_object_registry_unlock(enabled);

	/*
	 * Releases the object outside every lock, waking whoever waited on
	 * the registry for this transaction to end.
	 */
	if (object != NULL)
		vm_object_operation_end_finish(object, ended);

	/* Empties the descriptor so a second finish does nothing. */
	kern_memset(content, 0, sizeof(*content));
}

/* Ends a resize transaction, publishing the size and settling the orphans. */
static void
vm_object_resize_finish(
	struct vm_object_resize *resize,
	off_t logical_size,
	int commit)
{
	struct inode *inode;
	struct vm_object *object;
	struct vm_object_page *free_pages;
	unsigned long inode_irq;
	unsigned long object_irq;
	uint64_t stable_generation;
	unsigned ended;
	bool enabled;
	struct vm_object_page *page;
	struct vm_object_page **link;

	/* Starts with no page to free and nobody to wake. */
	free_pages = NULL;
	ended = 0;

	/* Ignores an inactive transaction; a commit must be prepared. */
	if (resize == NULL || !resize->active || resize->inode == NULL)
		return;

	/*
	 * Traps on a commit the transaction never prepared, or one that
	 * names a size no file can have.
	 */
	if (commit && (!resize->prepared || logical_size < 0))
		HAL_FATAL("committing unprepared VM object resize");

	inode = resize->inode;

	enabled = vm_object_registry_lock();
	inode_irq = spin_lock_irqsave(&inode->i_vm_lock);

	/* Traps when the inode no longer carries this resize. */
	if (!inode->i_vm_resize_active ||
	    inode->i_vm_resize_generation != resize->generation)
		HAL_FATAL("inode lost VM object resize transaction");

	/* Takes the generation the settled size is published under. */
	stable_generation = vm_object_next_inode_resize_generation_locked(inode);

	/* Finds the object this resize has to settle, if one exists. */
	object = vm_object_find_by_inode_locked(inode);

	if (object != NULL) {
		object_irq = spin_lock_irqsave(&object->lock);

		if ((object->flags & VM_OBJECT_RESIZING) == 0 ||
		    object->resize_generation != resize->generation)
			HAL_FATAL("VM object resize generation mismatch");

		if (commit) {
			/*
			 * Orphans still pinned remain owner-linked until their
			 * last unpin.  Orphans whose pins drained during prepare
			 * can be reclaimed as soon as the transaction is
			 * published.
			 */
			object->logical_size = logical_size;
			link = &object->orphan_pages;
			while (*link != NULL) {
				page = *link;
				if (page->hold_count != 0) {
					link = &page->next;
					continue;
				}

				if (page->pin_count != 0 || page->mapping_count != 0)
					HAL_FATAL("invalid VM resize orphan state");
				*link = page->next;
				page->flags &= ~VM_OBJECT_PAGE_ORPHANED;
				page->next = free_pages;
				free_pages = page;
			}
		} else {
			/*
			 * No replacement page can be faulted while RESIZING is
			 * set, so an abort may atomically return every orphan to
			 * the cache.
			 */
			object->logical_size = resize->old_size;
			page = object->orphan_pages;
			while (page != NULL) {
				object->orphan_pages = page->next;
				page->flags &= ~VM_OBJECT_PAGE_ORPHANED;
				page->next = NULL;
				vm_object_page_index_insert(object, page);
				vm_object_page_dirty_link(page);
				page = object->orphan_pages;
			}
		}

		object->size_generation = stable_generation;
		object->resize_generation = 0;
		object->flags &= ~VM_OBJECT_RESIZING;

		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, object_irq);

		/* Drops the operation, leaving the finish to the end of the transaction. */
		ended = vm_object_operation_end_locked(object);
	}

	/* Closes the transaction on the inode and frees the settled orphans. */
	inode->i_vm_resize_active = 0;
	inode->i_vm_resize_old_size = 0;
	inode->i_vm_resize_target_size = 0;

	waitq_wake_all(&inode->i_vm_waitq);

	spin_unlock_irqrestore(&inode->i_vm_lock, inode_irq);

	vm_object_registry_unlock(enabled);

	/*
	 * Releases the object outside every lock, waking whoever waited on
	 * the registry for this resize to end.
	 */
	if (object != NULL)
		vm_object_operation_end_finish(object, ended);

	/* Frees the orphans the resize left behind, outside every lock. */
	while (free_pages != NULL) {
		page = free_pages;
		free_pages = page->next;
		vm_object_free_page(page);
	}

	/* Empties the descriptor so a second finish does nothing. */
	kern_memset(resize, 0, sizeof(*resize));
}

/*
 * Reports the lowest page offset whose page can reach a byte position: one
 * page short of it, so that a page that covers the position is found
 * wherever it starts.
 */
static uint64_t
content_first_position(
	uint64_t start)
{
	/* A position inside the first page is reached from the file's start. */
	if (start < PAGE_SIZE)
		return 0;

	/* Succeeded: the offset one byte past a page that would end at the position. */
	return start - PAGE_SIZE + 1U;
}

/*
 * Finds the first page at or after a position that starts before an end, or
 * none; the caller holds the object lock.
 */
static struct vm_object_page *
content_page_locked(
	struct vm_object *object,
	uint64_t position,
	uint64_t end)
{
	struct vm_object_page *page;

	/* Looks the position up in the object's page index. */
	page = vm_object_page_at_or_after(object, position);
	if (page == NULL)
		return NULL;

	/* A page without an offset, or one at or past the end, is outside the range. */
	if (page->offset < 0 || (uint64_t)page->offset >= end)
		return NULL;

	/* Succeeded: the page. */
	return page;
}

/*
 * Copies the committed bytes a page of a content transaction covers into
 * it, and charges a delayed write's credit for it; the caller holds the
 * object lock.
 */
static void
content_page_commit_locked(
	const struct vm_object_content *content,
	struct vm_object_page *page,
	const void *buffer,
	uint64_t write_start,
	uint64_t write_end)
{
	uint64_t page_start;
	uint64_t page_end;
	uint64_t copy_start;
	uint64_t copy_end;

	/* Intersects this page with the committed byte range. */
	page_start = (uint64_t)page->offset;
	page_end = page_start + PAGE_SIZE;

	if (page_start > write_start)
		copy_start = page_start;
	else
		copy_start = write_start;

	if (page_end < write_end)
		copy_end = page_end;
	else
		copy_end = write_end;

	/* Leaves a page the committed range does not reach. */
	if (copy_start >= copy_end)
		return;

	/* Copies the overlapping bytes into the page. */
	kern_memcpy_ram((uint8_t *)hal_pmem_to_kernel(page->pmem.paddr) +
	       (copy_start - page_start),
	       (const uint8_t *)buffer +
	       (copy_start - write_start),
	       (size_t)(copy_end - copy_start));

	/* Leaves an immediate write without delayed credit. */
	if (content->writeback_ticket == NULL)
		return;

	/*
	 * Charges the page against the transaction's credit the first time it
	 * is dirtied, and refuses a page that changed owner.
	 */
	if (page->writeback_budget == NULL) {
		if (writeback_ticket_commit == NULL)
			HAL_FATAL("missing delayed write credit owner");

		writeback_ticket_commit(content->writeback_ticket, PAGE_SIZE);
		page->writeback_budget = content->writeback_ticket->budget;
	} else if (page->writeback_budget != content->writeback_ticket->budget) {
		HAL_FATAL("delayed page changed credit owner");
	}

	/* Publishes the page as dirty for the syncer. */
	vm_object_page_dirty_mark(page);
}

/*
 * Waits until an inode has no resize, content, or read transaction and no
 * object in final teardown; a write's hold counts unless the caller is the
 * write that has it.
 */
static int
inode_io_quiet(
	struct inode *inode,
	int own_hold)
{
	struct vm_object *object;
	unsigned long irq;
	bool enabled;
	int error;
	uint64_t sequence;

	/* Rejects a missing inode. */
	if (inode == NULL)
		return EINVAL;

	/* Retries until both the inode and its object are quiet. */
	for (;;) {
		irq = spin_lock_irqsave(&inode->i_vm_lock);
		if (inode->i_vm_resize_active ||
		    inode->i_vm_content_active ||
		    inode->i_vm_content_readers != 0 ||
		    (!own_hold && inode->i_vm_write_held)) {
			sequence = waitq_sequence(&inode->i_vm_waitq);
			error = waitq_sleep(&inode->i_vm_waitq, &inode->i_vm_lock,
			    sequence, 0, 0);
			spin_unlock_irqrestore(&inode->i_vm_lock, irq);
			if (error != 0 && error != EAGAIN)
				return error;
			continue;
		}

		spin_unlock_irqrestore(&inode->i_vm_lock, irq);

		/*
		 * A resize cannot join an object while its final writeback owns
		 * the DETACHING transition.  Wait here, outside
		 * inode->i_io_lock.
		 */
		enabled = vm_object_registry_lock();

		object = vm_object_find_by_inode_locked(inode);
		if (object == NULL ||
		    (object->flags & VM_OBJECT_DETACHING) == 0) {
			vm_object_registry_unlock(enabled);

			/* Succeeded: no teardown stands in the way. */
			return 0;
		}

		sequence = waitq_sequence(&object->registry_waitq);

		object->registry_waiters++;
		if (object->registry_waiters == 0)
			HAL_FATAL("VM object registry waiter overflow");

		refcount_get(&object->refs);
		vm_object_registry_unlock(enabled);

		error = vm_object_wait_registry_transition(object, sequence);
		if (error != 0 && error != EAGAIN)
			return error;
	}
}
