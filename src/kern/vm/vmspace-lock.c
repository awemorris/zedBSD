/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The locked ranges of an address space (mlock and munlock).
 *
 * Each space keeps the ranges it locked in a table (vm-lock-table.c), which
 * is the truth: a private page of a locked range is wired, when it is
 * tracked or when mlock walks over it, and reclaim never takes a backing
 * that any mapping wires.  The pages of a range are counted against the
 * strict commit limit when it is recorded and given back when it leaves the
 * table, by munlock, by an unmap or a replacement, by a brk shrink or by
 * the end of the space.  Locking does not nest.
 *
 * mlock records the range first, marked pending, so that pages faulted in
 * meanwhile are wired at once, and then faults the pages in without holding
 * the locks between batches.  Only one mlock of a space runs at a time
 * (lock_busy), so a failure can take back exactly the pending records.
 *
 * A page of a file or shared object is not wired: it belongs to the object's
 * cache.  The record of a range that shows an object goes into the object's
 * tree of locked ranges, which marks the pages it covers, those cached and
 * those that enter later.  mlock goes in this order: record the range, mark
 * the cached pages, then bring the rest in.
 */

#include "kern/vmspace.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/page.h"
#include "kern/signal.h"
#include "kern/thread.h"
#include "kern/vm-commit.h"
#include "kern/vm-lock.h"
#include "kern/waitq.h"
#include <hal/hal.h>
#include <uapi/errno.h>
#include <kern/kcrt.h>
#include "object-internal.h"
#include "vmspace-internal.h"
#include "vm-lock-table.h"

/* The most pages one hold of the locks walks while pages are brought in. */
#define LOCK_BATCH		256U

/* The accesses a page may be asked for. */
#define LOCK_ACCESS		(HAL_SPACE_READ | HAL_SPACE_WRITE | HAL_SPACE_EXEC)

/* What a page of a locked range needs next. */
enum lock_step {
	LOCK_STEP_NEXT,		/* the page is as it should be */
	LOCK_STEP_WAIT,		/* a fault or reclaim owns its mapping */
	LOCK_STEP_FAULT		/* its page has to be brought in */
};

/* What the walk of an mlock over its range found that is not locked yet. */
struct lock_gathered {
	struct vm_lock_range *records;	/* in falling address order */
	size_t count;			/* the gaps found */
	size_t made;			/* the records made for them */
	uint64_t bytes;			/* the sum of their sizes */
	struct vm_lock_charge charge;	/* what their pages count */
	size_t count_room;		/* the records the table can still take */
	uint64_t byte_room;		/* the bytes the caller may still lock */
};

static int lock_round_range(uintptr_t start, size_t size, uintptr_t *first, uintptr_t *past);
static int lock_begin(struct vmspace *vm, int exempt);
static int lock_record_locked(struct vmspace *vm, uintptr_t start, uintptr_t end, int exempt);
static int lock_region_allows(const struct vm_region *region, uintptr_t address);
static int lock_gather(struct vm_lock_table *table, const struct vm_region *region, uintptr_t start, uintptr_t end, struct lock_gathered *gathered);
static void lock_region_charge(const struct vm_region *region, unsigned *charge, unsigned *anon);
static int lock_count_objects(struct vmspace *vm, uintptr_t start, uintptr_t end);
static int lock_populate(struct vmspace *vm, uintptr_t start, uintptr_t end);
static enum lock_step lock_page_step(struct vmspace *vm, uintptr_t address, uint32_t *access);
static uint32_t lock_fault_access(uint32_t prot);
static int lock_wait_event(struct vmspace *vm, uint64_t sequence);
static int lock_fault_failed(struct vmspace *vm, uintptr_t address, uint32_t access, int error);
static int lock_error(int error);
static void lock_finish(struct vmspace *vm, uintptr_t start, uintptr_t end, int error);
static void lock_unwire_range_locked(struct vmspace *vm, uintptr_t start, uintptr_t end);
static void lock_unwire_page(struct vmspace *vm, struct vm_page *page);

/*
 * Locks the pages of a user range in memory, rounded out to whole pages.
 *
 * Every page of the range must be mapped and accessible.  An exempt caller
 * is not held to the space's lock limit.  Returns 0, EINVAL, ENOMEM,
 * EAGAIN, EPERM or EINTR; a failure leaves what is locked as it was.
 */
int
vmspace_lock(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	int exempt)
{
	uintptr_t first;
	uintptr_t past;
	int error;

	/* Only a user space has ranges to lock; nothing is always locked. */
	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;
	if (size == 0)
		return 0;
	error = lock_round_range(start, size, &first, &past);
	if (error != 0)
		return error;

	/* Waits for another mlock of the space, then holds the locks. */
	error = lock_begin(vm, exempt);
	if (error != 0)
		return error;

	/* Records and counts the range under the same hold. */
	error = lock_record_locked(vm, first, past, exempt);
	if (error != 0) {
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		return error;
	}
	vm->lock_busy = 1;
	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/*
	 * Marks the cached pages of the objects before reading in the rest, so
	 * that a page entering an object afterwards is marked as it enters and
	 * none is left to be taken before mlock returns.
	 */
	error = lock_count_objects(vm, first, past);
	if (error == 0)
		error = lock_populate(vm, first, past);

	/* Settles the records or takes them back. */
	lock_finish(vm, first, past, error);
	if (error != 0)
		return error;

	/* Succeeded: every page of the range is locked. */
	return 0;
}

/*
 * Unlocks the pages of a user range, rounded out to whole pages.
 *
 * The range must be mapped; pages with no access right may be unlocked.
 * Returns 0, EINVAL or ENOMEM; a failure changes nothing.
 */
int
vmspace_unlock(
	struct vmspace *vm,
	uintptr_t start,
	size_t size)
{
	struct vm_lock_range *spare;
	struct vm_region *region;
	uintptr_t first;
	uintptr_t past;
	uintptr_t cursor;
	int error;

	/* Checks the arguments as mlock does. */
	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;
	if (size == 0)
		return 0;
	error = lock_round_range(start, size, &first, &past);
	if (error != 0)
		return error;

	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	/* Every page of the range must be mapped, and not as a guard. */
	region = vmspace_region_from(vm, first);
	cursor = first;
	while (cursor < past) {
		if (region == NULL || region->start > cursor ||
		    (region->flags & VM_REGION_GUARD) != 0) {
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			return ENOMEM;
		}
		cursor = region->start + region->size;
		region = region->next;
	}

	/* A range cut out of the middle of a record needs a record for the other part. */
	error = vmspace_lock_reserve_locked(vm, first, past, &spare);
	if (error != 0) {
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		return error;
	}

	/* Takes the range out of the table and the wires off its pages, in one hold. */
	vmspace_lock_forget_locked(vm, first, past, &spare);
	lock_unwire_range_locked(vm, first, past);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();
	kern_free(spare);

	/* Succeeded: nothing of the range is locked. */
	return 0;
}

/*
 * Tells whether an address lies in a locked range.
 *
 * The caller holds the metadata lock or the VM lock.
 */
int
vmspace_lock_covers(
	const struct vmspace *vm,
	uintptr_t address)
{
	int covered;

	/* A page of no space is locked by nothing. */
	if (vm == NULL)
		return 0;

	/* Asks the table. */
	covered = vm_lock_table_covers(&vm->lock_table, address);

	/* Succeeded: the answer. */
	return covered;
}

/*
 * Tells whether any address of [start, end) lies in a locked range, one
 * that an mlock is still bringing in included.
 *
 * The caller holds the metadata lock or the VM lock.
 */
int
vmspace_lock_overlaps(
	const struct vmspace *vm,
	uintptr_t start,
	uintptr_t end)
{
	const struct vm_lock_range *range;

	/* The first record ending past start overlaps if it begins before end. */
	range = vm_lock_table_from(&vm->lock_table, start);
	if (range == NULL || range->start >= end)
		return 0;

	/* Succeeded: the range holds a locked address. */
	return 1;
}

/*
 * Gets the record a removal of [start, end) would need, before the point
 * of no return; *spare is NULL when it needs none.
 *
 * The caller holds the locks.  ENOMEM changes nothing.  The record counts
 * past the table's limit, so a space at the limit can still unmap a part.
 */
int
vmspace_lock_reserve_locked(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end,
	struct vm_lock_range **spare)
{
	struct vm_lock_range *range;
	int splits;
	int error;

	*spare = NULL;

	/* Only a removal from the middle of a record makes a new one. */
	splits = vm_lock_table_splits(&vm->lock_table, start, end);
	if (!splits)
		return 0;

	/* Takes the record and its place. */
	range = kern_calloc(1, sizeof(*range));
	if (range == NULL)
		return ENOMEM;
	error = vm_lock_table_room(&vm->lock_table, 1);
	if (error != 0) {
		kern_free(range);
		return ENOMEM;
	}
	*spare = range;

	/* Succeeded: the removal cannot fail now. */
	return 0;
}

/*
 * Takes [start, end) out of the locked ranges and gives back what it
 * counted.  The wires of its pages are left to the caller.
 *
 * The caller holds the locks and has reserved *spare when the range needs
 * it.
 */
void
vmspace_lock_forget_locked(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end,
	struct vm_lock_range **spare)
{
	struct vm_lock_charge freed;

	/* A space with nothing locked has nothing to forget. */
	if (vm->lock_table.count == 0)
		return;

	/* Takes the records out and gives their pages back. */
	freed.pages = 0;
	freed.anon = 0;
	vm_lock_table_remove(&vm->lock_table, start, end, 0, spare, &freed);
	if (freed.pages != 0)
		vm_commit_unlock(freed.pages, freed.anon);
}

/*
 * Forgets every locked range of a space that is ending, before its commit
 * is returned.
 */
void
vmspace_lock_destroy(
	struct vmspace *vm)
{
	struct vm_lock_range *spare;

	/*
	 * A space that never made room for a range has nothing to give back;
	 * no other thread uses a space that is ending.
	 */
	if (vm->lock_table.ranges == NULL)
		return;

	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	/* A removal of everything cuts no record in two. */
	spare = NULL;
	vmspace_lock_forget_locked(vm, 0, UINTPTR_MAX, &spare);

	/* An mlock that was refused may have left room with no range in it. */
	kern_free(vm->lock_table.ranges);
	vm->lock_table.ranges = NULL;
	vm->lock_table.capacity = 0;

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();
}

/* Rounds a range out to whole pages within the user addresses; ENOMEM when it is not. */
static int
lock_round_range(
	uintptr_t start,
	size_t size,
	uintptr_t *first,
	uintptr_t *past)
{
	uintptr_t page_start;
	uintptr_t page_end;
	int valid;

	/* Rounds the range out and checks for wraparound. */
	page_start = start & ~(uintptr_t)(PAGE_SIZE - 1U);
	if (start > UINTPTR_MAX - size)
		return ENOMEM;
	page_end = start + size;
	if (page_end > UINTPTR_MAX - (PAGE_SIZE - 1U))
		return ENOMEM;
	page_end = (page_end + PAGE_SIZE - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U);

	/* A range outside the user addresses has nothing mapped. */
	if (page_end <= page_start)
		return ENOMEM;
	valid = vmspace_user_range_valid(page_start, page_end - page_start);
	if (!valid)
		return ENOMEM;
	*first = page_start;
	*past = page_end;

	/* Succeeded: [*first, *past) is the range in pages. */
	return 0;
}

/*
 * Takes the locks once no other mlock of the space is running.
 *
 * Returns 0 with the metadata lock and the VM lock held, or EPERM or EINTR
 * with neither.
 */
static int
lock_begin(
	struct vmspace *vm,
	int exempt)
{
	uint64_t sequence;
	int error;

	for (;;) {
		vm_metadata_enter();
		rwlock_wlock(&vm->lock);

		/* A space that may lock nothing is refused before anything waits. */
		if (vm->lock_limit == 0 && !exempt) {
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			return EPERM;
		}

		/* Succeeded: no other mlock runs, and the locks are held. */
		if (!vm->lock_busy)
			return 0;

		/* Waits for the other mlock to end. */
		sequence = waitq_sequence(&vm->fault_waitq);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		error = lock_wait_event(vm, sequence);
		if (error != 0)
			return error;
	}
}

/*
 * Adds pending records for the parts of [start, end) that are not locked
 * yet, and counts them.
 *
 * The caller holds the locks.  A failure changes nothing.
 */
static int
lock_record_locked(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end,
	int exempt)
{
	struct vm_lock_table *table;
	struct vm_lock_range *next;
	struct lock_gathered gathered;
	struct vm_region *region;
	uint64_t room;
	uintptr_t cursor;
	uintptr_t stop;
	int allowed;
	int error;

	table = &vm->lock_table;

	/* What the walk may find before the range is refused anyway. */
	gathered.records = NULL;
	gathered.count = 0;
	gathered.made = 0;
	gathered.bytes = 0;
	gathered.charge.pages = 0;
	gathered.charge.anon = 0;
	gathered.count_room = 0;
	if (table->count < VM_LOCK_RANGES_MAX)
		gathered.count_room = VM_LOCK_RANGES_MAX - table->count;
	room = 0;
	if (vm->lock_limit > table->bytes)
		room = vm->lock_limit - table->bytes;
	gathered.byte_room = room;
	if (exempt)
		gathered.byte_room = UINT64_MAX;

	/* Walks the regions of the range and gathers records for what is not locked. */
	region = vmspace_region_from(vm, start);
	for (cursor = start; cursor < end; cursor = stop) {
		/* A hole and a page that cannot be locked end the walk. */
		allowed = 0;
		if (region != NULL && region->start <= cursor)
			allowed = lock_region_allows(region, cursor);
		if (!allowed) {
			error = ENOMEM;
			goto failed;
		}
		stop = region->start + region->size;
		if (stop > end)
			stop = end;

		/* Device memory is always resident, so it is not recorded. */
		if (region->backing != VM_BACKING_DEVICE) {
			error = lock_gather(table, region, cursor, stop,
			    &gathered);
			if (error != 0)
				goto failed;
		}
		region = region->next;
	}

	/*
	 * The table holds only so many records.  A range already recorded
	 * adds none, so a table that unlocking a part took past the limit
	 * does not refuse it.
	 */
	if (gathered.count != 0 &&
	    table->count + gathered.count > VM_LOCK_RANGES_MAX) {
		error = EAGAIN;
		goto failed;
	}

	/* Holds the space to its limit. */
	if (!exempt && gathered.bytes > room) {
		error = ENOMEM;
		goto failed;
	}

	/* Every gap has its record: a walk that stopped making them was refused above. */
	HAL_ASSERT(gathered.made == gathered.count);

	/* Makes room in the table before anything is counted. */
	error = vm_lock_table_room(table, gathered.count);
	if (error != 0) {
		error = EAGAIN;
		goto failed;
	}

	/* Holds the system to its limit of locked memory. */
	error = vm_commit_lock(gathered.charge.pages, gathered.charge.anon,
	    exempt);
	if (error != 0) {
		error = EAGAIN;
		goto failed;
	}

	/* Puts the records into the table; nothing fails from here. */
	vm_lock_table_insert(table, gathered.records);

	/* Succeeded: the range is recorded and counted. */
	return 0;

failed:
	/* Frees the records that were not put in. */
	while (gathered.records != NULL) {
		next = gathered.records->next;
		kern_free(gathered.records);
		gathered.records = next;
	}

	return error;
}

/* Tells whether mlock may lock the pages of a region from an address on. */
static int
lock_region_allows(
	const struct vm_region *region,
	uintptr_t address)
{
	/* A guard and a region with no access hold nothing to lock. */
	if ((region->flags & VM_REGION_GUARD) != 0 ||
	    (region->prot & LOCK_ACCESS) == 0)
		return 0;

	/* Of the main stack only the committed part, the top, can be locked. */
	if (region->commit_size != 0 && region->commit_size < region->size &&
	    address < region->start + region->size - region->commit_size)
		return 0;

	/* Succeeded: the pages can be locked. */
	return 1;
}

/*
 * Counts each part of [start, end), within one region, that the table does
 * not hold, and makes a pending record for it while the range may still be
 * accepted.  Once the records or the bytes found pass their room the range
 * is refused, so only the counting goes on, and the caller sees the same
 * refusal as if every record had been made.
 */
static int
lock_gather(
	struct vm_lock_table *table,
	const struct vm_region *region,
	uintptr_t start,
	uintptr_t end,
	struct lock_gathered *gathered)
{
	struct vm_lock_range *range;
	struct vm_lock_range *record;
	uintptr_t position;
	uintptr_t gap_end;
	unsigned per_page;
	unsigned anon;
	uint64_t pages;

	lock_region_charge(region, &per_page, &anon);

	/* Steps over what is locked and counts the gaps. */
	for (position = start; position < end; position = gap_end) {
		range = vm_lock_table_from(table, position);
		if (range != NULL && range->start <= position) {
			gap_end = range->start + range->size;
			continue;
		}
		gap_end = end;
		if (range != NULL && range->start < gap_end)
			gap_end = range->start;

		pages = (gap_end - position) / PAGE_SIZE;
		gathered->count++;
		gathered->bytes += gap_end - position;
		gathered->charge.pages += pages * per_page;
		gathered->charge.anon += pages * anon;

		/* A range that is refused anyway needs no record. */
		if (gathered->count > gathered->count_room ||
		    gathered->bytes > gathered->byte_room)
			continue;

		record = kern_calloc(1, sizeof(*record));
		if (record == NULL)
			return EAGAIN;
		record->start = position;
		record->size = gap_end - position;
		record->flags = VM_LOCK_RANGE_PENDING;
		record->charge = per_page;
		record->anon = anon;

		/*
		 * The offset is where a fault takes the page from.  A private
		 * mapping shows the file's page until it stores to it, so it
		 * keeps the file's page like a shared one.
		 */
		if (region->object != NULL) {
			record->object = region->object;
			record->offset = (uint64_t)region->file_offset +
			    (position - region->start);
		}

		record->next = gathered->records;
		gathered->records = record;
		gathered->made++;
	}

	/* Succeeded: the gaps of the region are counted. */
	return 0;
}

/*
 * Works out what a locked page of a region counts: pinned pages per page,
 * and how many of them are already counted as anonymous commit.
 */
static void
lock_region_charge(
	const struct vm_region *region,
	unsigned *charge,
	unsigned *anon)
{
	/* A private object page may stay in the cache besides the process's copy. */
	*charge = 1;
	if ((region->flags & VM_REGION_PRIVATE_OBJECT) != 0)
		*charge = 2;

	/* Committed private memory is in the anonymous count; a shared object is not. */
	*anon = 0;
	if ((region->flags & VM_REGION_SHARED) == 0 && region->commit_size != 0)
		*anon = 1;
}

/*
 * Marks the cached pages that the records of [start, end) show of an object,
 * one batch of records or pages per hold of the locks.  The records are
 * looked up by address again after every hold, as munlock and unmap may
 * change them in between.
 */
static int
lock_count_objects(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_lock_range *range;
	struct thread *thread;
	enum signal_fatal fatal;
	uintptr_t cursor;
	unsigned looked;
	int finished;

	cursor = start;
	for (;;) {
		/* A thread that is ending stops between batches. */
		thread = thread_current();
		fatal = signal_fatal_pending(thread);
		if (fatal != SIGNAL_FATAL_NONE)
			return EINTR;

		vm_metadata_enter();
		rwlock_wlock(&vm->lock);

		/* Steps over records until one has pages left to mark. */
		finished = 0;
		for (looked = 0; looked < LOCK_BATCH; looked++) {
			range = vm_lock_table_from(&vm->lock_table, cursor);
			if (range == NULL || range->start >= end) {
				finished = 1;
				break;
			}

			/* One batch of pages per hold of the locks. */
			if (range->object != NULL && range->counted < range->size) {
				vm_object_lock_extend(range);
				break;
			}

			cursor = range->start + range->size;
		}

		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		/* Succeeded: every record of the range has its pages marked. */
		if (finished)
			return 0;
	}
}

/*
 * Brings in the pages of the locked ranges within [start, end) and wires
 * the private ones.  The locks are let go between batches and across every
 * wait and fault, and everything is looked up again after.
 */
static int
lock_populate(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_lock_range *range;
	struct thread *thread;
	enum signal_fatal fatal;
	enum lock_step step;
	uintptr_t cursor;
	uint64_t sequence;
	uint32_t access;
	unsigned pages;
	int finished;
	int error;

	cursor = start;
	for (;;) {
		/* A thread that is ending stops between batches. */
		thread = thread_current();
		fatal = signal_fatal_pending(thread);
		if (fatal != SIGNAL_FATAL_NONE)
			return EINTR;

		vm_metadata_enter();
		rwlock_wlock(&vm->lock);

		/* Walks the locked pages until one needs a wait or a fault. */
		step = LOCK_STEP_NEXT;
		access = 0;
		finished = 0;
		sequence = 0;
		for (pages = 0; pages < LOCK_BATCH; pages++) {
			/* What is no longer locked is stepped over. */
			range = vm_lock_table_from(&vm->lock_table, cursor);
			if (cursor >= end || range == NULL || range->start >= end) {
				finished = 1;
				break;
			}
			if (cursor < range->start)
				cursor = range->start;

			step = lock_page_step(vm, cursor, &access);
			if (step != LOCK_STEP_NEXT)
				break;
			cursor += PAGE_SIZE;
		}
		if (step == LOCK_STEP_WAIT)
			sequence = waitq_sequence(&vm->fault_waitq);

		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		/* Succeeded: every locked page of the range has been walked. */
		if (finished)
			return 0;

		/* Waits for the owner of a mapping, then looks again. */
		if (step == LOCK_STEP_WAIT) {
			error = lock_wait_event(vm, sequence);
			if (error != 0)
				return error;
			continue;
		}

		/* Brings the page in, then looks at it again. */
		if (step == LOCK_STEP_FAULT) {
			error = vmspace_fault(vm, cursor, access);
			if (error == 0)
				continue;
			error = lock_fault_failed(vm, cursor, access, error);
			if (error != 0)
				return error;
		}
	}
}

/*
 * Wires the page at an address if it can be, and tells what it needs next.
 *
 * The caller holds the locks.  *access is the access to fault with when the
 * answer is LOCK_STEP_FAULT.
 */
static enum lock_step
lock_page_step(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t *access)
{
	struct vm_private_page *backing;
	struct vm_region *region;
	struct vm_page *page;
	unsigned long irq;
	unsigned flags;

	/* A range with no region left has no page to lock. */
	region = vmspace_find_region_locked(vm, address, 1);
	if (region == NULL)
		return LOCK_STEP_NEXT;
	page = vmspace_find_page(region, address);

	/* A mapping a fault or reclaim owns is not read until it lets go. */
	if (page != NULL && (page->flags & VM_MAPPING_BUSY) != 0)
		return LOCK_STEP_WAIT;

	/* A page not there yet is brought in when the region allows an access. */
	*access = lock_fault_access(region->prot);
	if (page == NULL) {
		if (*access == 0)
			return LOCK_STEP_NEXT;
		return LOCK_STEP_FAULT;
	}

	/* An object page is kept by the mark the range put on it. */
	if (page->object_page != NULL)
		return LOCK_STEP_NEXT;
	backing = page->private_page;
	if (backing == NULL)
		return LOCK_STEP_NEXT;

	/* A private page is wired where it is, on swap or under I/O too. */
	vm_page_wire(page);

	irq = spin_lock_irqsave(&backing->state_lock);
	flags = backing->flags;
	spin_unlock_irqrestore(&backing->state_lock, irq);

	/* A resident page with no I/O owner is done, as is one no access reaches. */
	if (*access == 0)
		return LOCK_STEP_NEXT;
	if ((flags & (VM_PAGE_RESIDENT | VM_PAGE_BUSY)) == VM_PAGE_RESIDENT)
		return LOCK_STEP_NEXT;

	return LOCK_STEP_FAULT;
}

/* The access mlock faults a region with: a read first, so that copy-on-write stays shared. */
static uint32_t
lock_fault_access(
	uint32_t prot)
{
	/* A readable region is read. */
	if ((prot & HAL_SPACE_READ) != 0)
		return HAL_SPACE_READ;

	/* Then a writable one, then one that only runs. */
	if ((prot & HAL_SPACE_WRITE) != 0)
		return HAL_SPACE_WRITE;
	if ((prot & HAL_SPACE_EXEC) != 0)
		return HAL_SPACE_EXEC;

	/* No access at all. */
	return 0;
}

/*
 * Sleeps until the fault queue moves on from a sequence; only the end of
 * the thread cuts the sleep short, with EINTR.
 */
static int
lock_wait_event(
	struct vmspace *vm,
	uint64_t sequence)
{
	unsigned long irq;
	int error;

	irq = spin_lock_irqsave(&vm->lock.guard);
	error = waitq_sleep(&vm->fault_waitq, &vm->lock.guard, sequence, 0,
	    WAITQ_KILLABLE);
	spin_unlock_irqrestore(&vm->lock.guard, irq);

	/* A wake and a sequence that already moved both mean look again. */
	if (error == EINTR)
		return EINTR;

	/* Succeeded: something may have changed. */
	return 0;
}

/*
 * Decides what a failed fault means: 0 to look at the page again, because
 * the range or its access changed meanwhile, or the error mlock returns.
 */
static int
lock_fault_failed(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t access,
	int error)
{
	struct vm_region *region;
	int covered;
	int again;

	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	/* A page unlocked, unmapped or protected meanwhile is not a failure. */
	covered = vm_lock_table_covers(&vm->lock_table, address);
	region = vmspace_find_region_locked(vm, address, 1);
	again = 0;
	if (!covered || region == NULL || (region->prot & access) == 0)
		again = 1;

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Looks again at what changed. */
	if (again)
		return 0;

	return lock_error(error);
}

/* Turns a fault's error into the error of mlock. */
static int
lock_error(
	int error)
{
	/* The end of the thread. */
	if (error == EINTR)
		return EINTR;

	/* A part of the range that no page can back. */
	if (error == EFAULT || error == ENXIO || error == EOVERFLOW ||
	    error == EROFS || error == EFBIG)
		return ENOMEM;

	/* A shortage of memory or a device that failed. */
	return EAGAIN;
}

/*
 * Ends an mlock: settles the pending records, or takes them and their wires
 * back, and lets the next mlock of the space run.
 */
static void
lock_finish(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end,
	int error)
{
	struct vm_lock_charge freed;
	struct vm_lock_range *spare;

	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	/* A success keeps the records. */
	if (error == 0) {
		vm_lock_table_settle(&vm->lock_table, start, end);
	} else {
		/* Pending records lie within the range, so none is cut in two. */
		spare = NULL;
		freed.pages = 0;
		freed.anon = 0;
		vm_lock_table_remove(&vm->lock_table, start, end, 1, &spare,
		    &freed);
		if (freed.pages != 0)
			vm_commit_unlock(freed.pages, freed.anon);
		lock_unwire_range_locked(vm, start, end);
	}

	vm->lock_busy = 0;
	vmspace_fault_wake_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();
}

/*
 * Takes the wire off every page of [start, end) that no range covers any
 * more.  The caller holds the locks.
 */
static void
lock_unwire_range_locked(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_region *region;
	struct vm_page *page;
	uintptr_t address;
	uintptr_t low;
	uintptr_t high;

	for (region = vmspace_region_from(vm, start);
	     region != NULL && region->start < end;
	     region = region->next) {
		low = region->start;
		if (low < start)
			low = start;
		high = region->start + region->size;
		if (high > end)
			high = end;

		/* A few addresses are looked up; many are met on the page list. */
		if ((high - low) / PAGE_SIZE < region->page_count) {
			for (address = low; address < high; address += PAGE_SIZE) {
				page = vmspace_find_page(region, address);
				if (page != NULL)
					lock_unwire_page(vm, page);
			}
			continue;
		}
		for (page = region->pages; page != NULL; page = page->next) {
			if (page->address >= low && page->address < high)
				lock_unwire_page(vm, page);
		}
	}
}

/* Unwires a wired page that no range covers; the wire count is read first. */
static void
lock_unwire_page(
	struct vmspace *vm,
	struct vm_page *page)
{
	int covered;

	/* A page that is not wired may be a fault's; nothing else of it is read. */
	if (page->wire_count == 0)
		return;

	/* A page a range still holds stays wired. */
	covered = vm_lock_table_covers(&vm->lock_table, page->address);
	if (!covered)
		vm_page_unwire(page);
}
