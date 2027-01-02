/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Removal and change of mappings: unmap, protect, brk, the address,
 * data and stack limits, and the revocation of object pages.
 */

#include "kern/vmspace.h"
#include "kern/exec-stack.h"
#include "kern/vm-device.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/page.h"
#include "kern/sched.h"
#include "kern/signal.h"
#include "kern/swap.h"
#include "kern/sysv-ipc.h"
#include "kern/thread.h"
#include "kern/ipc-logic.h"
#include "kern/vm-commit.h"
#include "kern/vm-lock.h"
#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-phys-hal.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include <kern/kcrt.h>
#include "kern/clock.h"
#include "reclaim-internal.h"
#include "vmspace-internal.h"

/*
 * Maximum number of pages passed to a single hal_space_unmap() call when
 * shrinking the program break.  HAL implementations hold interrupts off
 * while walking the range, so large shrinks are cut into bounded batches.
 */
#define BRK_UNMAP_BATCH_PAGES 512U

/*
 * How much of a space one hold of the locks measures, in pages, buckets of
 * a region's index and regions; and how many times a walk starts a region
 * again, because its index changed under it, before the walk is given up.
 */
#define MEASURE_BATCH		256U
#define MEASURE_RESTARTS	64U

/* A page's size is divided among its mappings with this many bits below one byte. */
#define MEASURE_SHARE_BITS	12U

/*
 * The place a measure of a space has reached: the address the next region
 * is looked for from, the size of that region's index and the bucket to go
 * on at, and what the buckets before it held.  proportional is in parts of
 * a byte (MEASURE_SHARE_BITS) until the walk ends.
 */
struct memory_walk {
	uintptr_t cursor;
	size_t index_size;
	size_t bucket;
	unsigned restarts;
	unsigned looked;
	struct vm_memory_usage region;
	struct vm_memory_usage total;
};

static void measure_batch(struct vmspace *vm, struct memory_walk *walk, int *finished);
static int measure_region(struct vm_region *region, struct memory_walk *walk);
static void measure_page(const struct vm_page *page, struct memory_walk *walk);
static void measure_add(struct vm_memory_usage *total, const struct vm_memory_usage *part);
static void free_vm_page(struct vmspace *vm, struct vm_page *page, int unmap);
static void detach_vm_page_for_unmap(struct vmspace *vm, struct vm_page *page);
static int object_mapping_may_store(const struct vm_page *page);
static void object_mapping_note_dirty(struct vm_page *page);
static void detach_region_pages_for_unmap(struct vmspace *vm, struct vm_region *region);
static int split_region_prepared(struct vmspace *vm, struct vm_region *region, uintptr_t address, struct vm_region *fresh);
static void split_region_halves(const struct vm_region *whole, uintptr_t address, struct vm_region *left, struct vm_region *right);
static int split_range_ends(struct vmspace *vm, uintptr_t start, uintptr_t end, struct vm_region **spares, unsigned *splits);
static int split_region_at(struct vmspace *vm, uintptr_t address, struct vm_region **spares, unsigned *splits);
static void release_retired_regions(struct vm_region *retired);
static int vmspace_set_brk_start_locked(struct vmspace *vm, uintptr_t start, uint64_t static_data_bytes);
static int vmspace_brk_locked(struct vmspace *vm, uintptr_t requested, uintptr_t *result);
static void brk_free_pages(struct vmspace *vm, struct vm_region *region, uintptr_t start, uintptr_t end);
static int vmspace_unmap_locked(struct vmspace *vm, uintptr_t start, size_t size, struct vm_region **retired);
static int vmspace_can_merge_regions(const struct vm_region *a, const struct vm_region *b);
static void vmspace_coalesce_around_locked(struct vmspace *vm, uintptr_t start, uintptr_t end);
static struct vm_region *merge_regions(struct vmspace *vm, struct vm_region **link, struct vm_region *first, struct vm_region *second);
static int vmspace_protect_locked(struct vmspace *vm, uintptr_t start, size_t size, uint32_t prot);
static int vmspace_set_address_limit_locked(struct vmspace *vm, uint64_t limit);
static int vmspace_set_stack_limit_locked(struct vmspace *vm, uint64_t limit);
static int vmspace_set_data_limit_locked(struct vmspace *vm, uint64_t limit);
static void vmspace_data_uncount(struct vmspace *vm, const struct vm_region *region);
static int object_page_revoke(struct vm_object_page *object_page, int keep, uint32_t *observed_flags);

/*
 * Revokes every process mapping of a BUSY shared object page and reports
 * the accessed and dirty state observed while doing so.
 *
 * A shared-file content writer first makes its object page BUSY.
 * Existing fault holds drain before this routine is called, so no new
 * reverse mapping can appear until the writer publishes the new cache
 * bytes.  Each mapping is then pinned in metadata, revoked with no
 * VM/object lock held, and finally detached.  hal_space_prot_query()
 * returns A/D state only after the remote TLB acknowledgement, closing
 * the late-store window between a dirty snapshot and unmap.  A mapping
 * marked to fault on a store has stored nothing into the page, so it is
 * only unmapped.  So is one of a page already known to be stored into: the
 * page is reported dirty without a look, and the unmap's own
 * acknowledgement ends the stores.
 */
int
vmspace_object_page_revoke(
	struct vm_object_page *object_page,
	uint32_t *observed_flags)
{
	int error;

	/* Takes the mappings off the page. */
	error = object_page_revoke(object_page, 0, observed_flags);

	/* Reports why the page has mappings left, if it has. */
	return error;
}

/*
 * Takes the stores from every process mapping of a BUSY shared object page
 * and reports the dirty state as the revoke does.  A mapping stays, marked
 * so that its next store faults and waits for the page's write-back; one
 * marked already cannot store, and is passed over.
 */
int
vmspace_object_page_write_protect(
	struct vm_object_page *object_page,
	uint32_t *observed_flags)
{
	int error;

	/* Takes only the stores from the mappings. */
	error = object_page_revoke(object_page, 1, observed_flags);

	/* Reports why a mapping may still store, if one may. */
	return error;
}

/* Takes the mappings of a BUSY object page off it, or with keep only their stores. */
static int
object_page_revoke(
	struct vm_object_page *object_page,
	int keep,
	uint32_t *observed_flags)
{
	struct vm_object *object;
	uint32_t observed;
	struct vm_page *mapping;
	struct vm_region *region;
	struct vmspace *vm;
	uint32_t readonly;
	unsigned long irq;
	int error;
	int stores;
	int stored;
	int was_mapped;
	int acquired;
	uint64_t sequence;
	uint32_t flags;

	observed = 0;

	/* Rejects a page without an owning object. */
	if (object_page == NULL)
		return EINVAL;

	object = object_page->owner;
	if (object == NULL)
		return EINVAL;

	/* Revokes one mapping of the page at a time. */
	for (;;) {
		/* Takes the next mapping while the page is still BUSY. */
		vm_metadata_enter();

		irq = spin_lock_irqsave(&object->lock);

		if ((object_page->flags & VM_OBJECT_PAGE_BUSY) == 0) {
			spin_unlock_irqrestore(&object->lock, irq);
			vm_metadata_leave();
			return EBUSY;
		}

		/* Passes over the mappings that cannot store, when those are kept. */
		mapping = object_page->mappings;
		while (keep && mapping != NULL && (mapping->flags & VM_MAPPING_COW) != 0)
			mapping = mapping->object_next;

		/* Stops once no mapping of the page is left to revoke. */
		if (mapping == NULL) {
			spin_unlock_irqrestore(&object->lock, irq);
			vm_metadata_leave();
			break;
		}

		vm = mapping->vm;
		region = mapping->region;
		if (vm == NULL || region == NULL)
			HAL_FATAL("invalid shared VM reverse mapping");

		/*
		 * A space whose last reference is gone is being torn down: it has
		 * no thread and no reference left, and vmspace_destroy() takes its
		 * mappings off the page region by region.  The mapping is not
		 * waited out: the thread that tears the space down may be this
		 * very caller, when the last put of an object it maps syncs a
		 * file and the journal's ordered write reaches another file's page
		 * that this space still maps, and a wait would then never end
		 * (BUG-726).  The reverse mapping is taken off here instead, and
		 * the hardware mapping is left, as the teardown leaves it too.
		 */
		acquired = vmspace_tryref(vm);
		if (!acquired) {
			/*
			 * The metadata lock is still held, so vmspace_destroy()
			 * cannot have freed the region or the space: it removes a
			 * region from the space and detaches all of its pages in
			 * one metadata-lock interval, so a mapping still on the
			 * object page has a region still on the space.
			 */
			spin_unlock_irqrestore(&object->lock, irq);
			rwlock_wlock(&vm->lock);
			irq = spin_lock_irqsave(&object->lock);

			/* The page must still be ours, with the same mapping. */
			if ((object_page->flags & VM_OBJECT_PAGE_BUSY) == 0) {
				spin_unlock_irqrestore(&object->lock, irq);
				rwlock_wunlock(&vm->lock);
				vm_metadata_leave();
				return EBUSY;
			}

			if (mapping->object_page != object_page ||
			    mapping->vm != vm ||
			    mapping->region != region)
				HAL_FATAL("dying VM reverse mapping changed under the metadata lock");

			/* A dying space has no thread to hold a reservation. */
			if ((mapping->flags & VM_MAPPING_BUSY) != 0)
				HAL_FATAL("dying VM reverse mapping is reserved");

			/* A mapping that could write is taken as having dirtied the page. */
			if (object_mapping_may_store(mapping))
				observed |= HAL_SPACE_PAGE_DIRTY;

			/* Takes the mapping off the region's list and the object page. */
			vmspace_region_page_unlink(region, mapping);
			mapping->flags &= ~(VM_MAPPING_MAPPED | VM_MAPPING_BUSY);
			vm_object_mapping_remove_locked(object_page, mapping);
			mapping->object_page = NULL;
			vmspace_generation_advance_locked(vm);

			spin_unlock_irqrestore(&object->lock, irq);
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			vm_page_free_metadata(mapping);
			continue;
		}

		spin_unlock_irqrestore(&object->lock, irq);

		/* Pins the mapping in metadata. */
		rwlock_wlock(&vm->lock);
		irq = spin_lock_irqsave(&object->lock);

		if (mapping->object_page != object_page ||
		    mapping->vm != vm ||
		    mapping->region != region)
			HAL_FATAL("shared VM reverse mapping changed while pinned");

		/*
		 * A copy-on-write fault holds the mapping reserved.  It gives the
		 * reservation up rather than wait for this page, so it is waited
		 * out (BUG-082).
		 */
		if ((mapping->flags & VM_MAPPING_BUSY) != 0) {
			sequence = waitq_sequence(&vm->fault_waitq);
			spin_unlock_irqrestore(&object->lock, irq);
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			vmspace_wait_fault_event(vm, sequence);
			vmspace_put_deferred(vm);
			continue;
		}

		mapping->flags |= VM_MAPPING_BUSY;
		region->hold_count++;
		readonly = vm_prot_without_store(region->prot);
		stores = (mapping->flags & VM_MAPPING_COW) == 0;
		stored = (object_page->flags & VM_OBJECT_PAGE_STORED) != 0;
		was_mapped = (mapping->flags & VM_MAPPING_MAPPED) != 0;

		spin_unlock_irqrestore(&object->lock, irq);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		/* Revokes the hardware mapping with no lock held. */
		if (was_mapped) {
			/*
			 * A mapping a store faults on has nothing to report, and a
			 * stored page nothing new; a mapping that stays loses its
			 * right to store all the same.
			 */
			flags = 0;
			if (stores && stored && !keep) {
				flags = HAL_SPACE_PAGE_DIRTY;
			} else if (stores) {
				error = hal_space_prot_query(vm->space,
							    (void *)mapping->address,
							    PAGE_SIZE,
							    readonly,
							    &flags);
				if (error != HAL_OK)
					HAL_FATAL("shared VM write revoke failed");
			}

			if (!keep &&
			    hal_space_unmap(vm->space,
					   (void *)mapping->address,
					   PAGE_SIZE) != HAL_OK)
				HAL_FATAL("shared VM content unmap failed");

			observed |= flags;
		}

		/* Detaches the mapping from the region and the object page. */
		vm_metadata_enter();
		rwlock_wlock(&vm->lock);
		irq = spin_lock_irqsave(&object->lock);

		if (mapping->object_page != object_page ||
		    (mapping->flags & VM_MAPPING_BUSY) == 0)
			HAL_FATAL("shared VM revoke reservation lost");

		/* Keeps the mapping, whose next store faults, or takes it off the region and the page. */
		mapping->flags &= ~VM_MAPPING_BUSY;
		if (keep) {
			mapping->flags |= VM_MAPPING_COW;
		} else {
			vmspace_region_page_unlink(region, mapping);
			mapping->flags &= ~VM_MAPPING_MAPPED;
			vm_object_mapping_remove_locked(object_page, mapping);
			mapping->object_page = NULL;
		}

		/* Gives back the region hold the reservation took. */
		if (region->hold_count == 0)
			HAL_FATAL("shared VM revoke region hold underflow");
		region->hold_count--;

		vmspace_generation_advance_locked(vm);

		waitq_wake_all(&object->page_waitq);
		spin_unlock_irqrestore(&object->lock, irq);
		vmspace_fault_wake_locked(vm);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		/*
		 * The space may have ended meanwhile.  Its teardown syncs the
		 * objects it maps, which waits for the pages this caller holds
		 * BUSY, so the last reference goes to the reaper (BUG-082).
		 */
		if (!keep)
			vm_page_free_metadata(mapping);
		vmspace_put_deferred(vm);
	}

	if (observed_flags != NULL)
		*observed_flags = observed;

	return 0;
}

/*
 * Records where the program break starts and how much static data
 * counts against the data limit.
 */
int
vmspace_set_brk_start(
	struct vmspace *vm,
	uintptr_t start,
	uint64_t static_data_bytes)
{
	int error;

	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/* Runs the mapping under the metadata and space locks. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	error = vmspace_set_brk_start_locked(vm, start, static_data_bytes);
	if (error == 0)
		vmspace_generation_advance_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Moves the program break, or reports it when the request is zero.
 */
int
vmspace_brk(
	struct vmspace *vm,
	uintptr_t requested,
	uintptr_t *result)
{
	int error;

	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/* Runs the mapping under the metadata and space locks. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	error = vmspace_brk_locked(vm, requested, result);
	if (error == 0 && requested != 0)
		vmspace_generation_advance_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Unmaps a user range, retiring its regions outside the locks.
 */
int
vmspace_unmap(
	struct vmspace *vm,
	uintptr_t start,
	size_t size)
{
	struct vm_region *retired;
	int error;

	retired = NULL;

	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/* Runs the mapping under the metadata and space locks. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	error = vmspace_unmap_locked(vm, start, size, &retired);
	if (error == 0)
		vmspace_generation_advance_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	release_retired_regions(retired);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Changes the protection of a user range.
 */
int
vmspace_protect(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot)
{
	int error;

	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/* Runs the mapping under the metadata and space locks. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	error = vmspace_protect_locked(vm, start, size, prot);
	if (error == 0)
		vmspace_generation_advance_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reports per-page residency for a page-aligned chunk of a user address space.
 */
int
vmspace_mincore_chunk(
	struct vmspace *vm,
	uintptr_t start,
	size_t page_count,
	uint8_t *vec)
{
	size_t i;
	uintptr_t address;
	struct vm_region *region;
	struct vm_page *page;
	uint8_t resident;

	if (vm == NULL || vm == &kernel_vmspace || vec == NULL)
		return EINVAL;
	if ((start & (PAGE_SIZE - 1U)) != 0)
		return EINVAL;
	if (page_count == 0)
		return 0;
	if (page_count > (SIZE_MAX / PAGE_SIZE) ||
	    start > UINTPTR_MAX - page_count * PAGE_SIZE ||
	    !vmspace_user_range_valid(start, page_count * PAGE_SIZE))
		return ENOMEM;

	/* Checks each page's backing residency under the space lock. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	for (i = 0; i < page_count; i++) {
		address = start + i * PAGE_SIZE;
		region = vmspace_find_region_locked(vm, address, 1);
		if (region == NULL) {
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			return ENOMEM;
		}
		page = vmspace_find_page(region, address);
		resident = 0;
		if (page != NULL) {
			if (region->backing == VM_BACKING_DEVICE ||
			    page->object_page != NULL)
				resident = ((page->flags & VM_PAGE_RESIDENT) != 0) ? 1U : 0U;
			else if (page->private_page != NULL)
				resident = ((page->private_page->flags & VM_PAGE_RESIDENT) != 0) ? 1U : 0U;
		}
		vec[i] = resident;
	}

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();
	return 0;
}

/*
 * Measures a space page by page, letting the locks go between batches.
 *
 * All the fields come from the one walk, so unique is never more than
 * proportional, nor proportional than resident.  The space may change
 * between two batches; what is given is then no single moment of it.
 */
int
vmspace_memory_measure(
	struct vmspace *vm,
	struct vm_memory_usage *usage)
{
	struct memory_walk walk;
	struct thread *thread;
	enum signal_fatal fatal;
	int finished;

	/* The kernel's own space is not measured. */
	if (vm == NULL || vm == &kernel_vmspace || usage == NULL)
		return EINVAL;

	/* Walks the space one batch per hold of the locks. */
	kern_memset(&walk, 0, sizeof(walk));
	finished = 0;
	while (!finished) {
		/* A thread that is ending stops between batches. */
		thread = thread_current();
		fatal = signal_fatal_pending(thread);
		if (fatal != SIGNAL_FATAL_NONE)
			return EINTR;

		/* The metadata lock keeps the number of mappings of each page still. */
		vm_metadata_enter();
		rwlock_rlock(&vm->lock);

		measure_batch(vm, &walk, &finished);

		rwlock_runlock(&vm->lock);
		vm_metadata_leave();

		/* Gives up on a space that changes all the time. */
		if (walk.restarts > MEASURE_RESTARTS)
			return EAGAIN;
	}

	/* Gives the sums, the divided one in whole bytes. */
	*usage = walk.total;
	usage->proportional >>= MEASURE_SHARE_BITS;

	/* Succeeded: the space is measured. */
	return 0;
}

/*
 * Sets the limit on mapped virtual bytes.
 */
int
vmspace_set_address_limit(
	struct vmspace *vm,
	uint64_t limit)
{
	int error;

	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/* Runs the mapping under the metadata and space locks. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	error = vmspace_set_address_limit_locked(vm, limit);
	if (error == 0)
		vmspace_generation_advance_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sets the limit on data segment growth.
 */
int
vmspace_set_data_limit(
	struct vmspace *vm,
	uint64_t limit)
{
	int error;

	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/* Runs the mapping under the metadata and space locks. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	error = vmspace_set_data_limit_locked(vm, limit);
	if (error == 0)
		vmspace_generation_advance_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Sets the limit on stack size.  A higher limit charges the commit it needs
 * and fails with ENOMEM, with nothing changed, when there is no room.
 */
int
vmspace_set_stack_limit(
	struct vmspace *vm,
	uint64_t limit)
{
	int error;

	if (vm == NULL || vm == &kernel_vmspace)
		return 0;

	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	error = vmspace_set_stack_limit_locked(vm, limit);
	if (error == 0)
		vmspace_generation_advance_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Reports why the commit could not be charged. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Removes a page's reverse mappings, keeping a reference on its private
 * backing as a retire token for vmspace_release_detached_region_pages(); the
 * caller holds the VM locks.
 */
void
vmspace_detach_page(
	struct vm_page *page)
{
	struct vm_private_page *backing;

	/*
	 * An object mapping only leaves the object's reverse mapping list,
	 * once a writable one has left its stores to be written back (a space
	 * torn down at exit comes here with its hardware mappings kept).
	 */
	if (page->object_page != NULL) {
		object_mapping_note_dirty(page);
		vm_object_mapping_remove(page->object_page, page);
		page->object_page = NULL;
		page->object_next = NULL;
		return;
	}

	/*
	 * A private backing can own physical memory or a swap slot.  Take a
	 * temporary reference before vm_page_untrack() so that the
	 * reverse-map detach cannot be the operation which frees those
	 * resources.  The detached vm_page retains that reference solely as
	 * a retire token; vmspace_release_detached_region_pages() drops it after
	 * the address has been unpublished and both locks are gone.
	 */
	backing = page->private_page;
	if (backing == NULL)
		return;
	vm_private_page_ref(backing);
	vm_page_untrack(page);
	page->private_page = backing;
	page->private_next = NULL;
}

/*
 * Frees the detached pages of a retired region outside the locks.
 */
void
vmspace_release_detached_region_pages(
	struct vm_region *region)
{
	struct vm_page *page;

	/* Drops the index; the pages go one by one. */
	vmspace_region_page_index_free(region);
	region->page_count = 0;
	page = region->pages;
	while (page != NULL) {
		region->pages = page->next;
		/* Drops the private-backing retire token, if there is one. */
		if (page->private_page != NULL)
			vm_private_page_put(page->private_page);
		vm_page_free_metadata(page);
		page = region->pages;
	}
}

/*
 * Publishes a prepared region at an exact address, retiring what it overlaps.
 */
int
vmspace_replace_prepared(
	struct vmspace *vm,
	struct vm_region *prepared,
	struct vm_region **result)
{
	struct vm_region *split_first;
	struct vm_region *split_second;
	struct vm_region *retired;
	struct vm_region *region;
	struct vm_region **link;
	uintptr_t start;
	uintptr_t end;
	size_t removed;
	int error;
	uintptr_t overlap_start;
	uintptr_t overlap_end;
	struct vm_region *spares[2];
	struct vm_lock_range *lock_spare;
	unsigned splits;
	uint64_t mapped_bytes;
	uint64_t removed_data;
	int allowed;

	retired = NULL;
	removed = 0;
	removed_data = 0;
	error = 0;
	lock_spare = NULL;

	/*
	 * Two preallocated split records make the metadata commit
	 * failure-free after the first old region is changed.
	 */
	if (vm == NULL ||
	    vm == &kernel_vmspace ||
	    prepared == NULL ||
	    !vmspace_range_valid(prepared->start, prepared->size))
		return EINVAL;

	/* Preallocates both possible splits, because the commit may not fail. */
	split_first = kern_calloc(1, sizeof(*split_first));
	split_second = kern_calloc(1, sizeof(*split_second));
	if (split_first == NULL || split_second == NULL) {
		kern_free(split_first);
		kern_free(split_second);
		return ENOMEM;
	}

	start = prepared->start;
	end = start + prepared->size;
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	vmspace_wait_faults_locked(vm);

	/* Validates every overlapped region and sums the bytes removed. */
	for (region = vmspace_region_from(vm, start);
	     region != NULL && region->start < end;
	     region = region->next) {
		if ((region->flags & VM_REGION_IMMUTABLE) != 0) {
			error = EINVAL;
			goto out_locked;
		}

		if (region->hold_count != 0) {
			error = EAGAIN;
			goto out_locked;
		}

		/* Counts how much mapped address space the replacement frees. */
		if (region->start > start)
			overlap_start = region->start;
		else
			overlap_start = start;
		if (region->start + region->size < end)
			overlap_end = region->start + region->size;
		else
			overlap_end = end;
		removed += overlap_end - overlap_start;

		/* Counts the private memory the replacement frees, which a region commits whole. */
		if (vm_region_data_charge(region->flags, region->commit_size) != 0)
			removed_data += overlap_end - overlap_start;
	}

	if (removed > vm->mapped_virtual_bytes) {
		error = ENOMEM;
		goto out_locked;
	}

	/* Refuses a replacement that would exceed the address-space limit. */
	mapped_bytes = vm->mapped_virtual_bytes - removed;
	if (mapped_bytes > vm->address_limit)
		mapped_bytes = vm->address_limit;
	if ((uint64_t)prepared->size > vm->address_limit - mapped_bytes) {
		error = ENOMEM;
		goto out_locked;
	}

	/* Refuses a replacement that would take the process past RLIMIT_DATA. */
	if (removed_data > vm->data_bytes)
		removed_data = vm->data_bytes;
	allowed = vm_data_limit_allows(vm->data_bytes - removed_data,
				       vm_region_data_charge(prepared->flags,
							     prepared->commit_size),
				       vm->data_limit);
	if (!allowed) {
		error = ENOMEM;
		goto out_locked;
	}

	/* Takes the record a locked range cut by the replacement would need. */
	error = vmspace_lock_reserve_locked(vm, start, end, &lock_spare);
	if (error != 0)
		goto out_locked;

	/* Splits the regions that straddle either end of the range with the preallocated records. */
	spares[0] = split_first;
	spares[1] = split_second;
	error = split_range_ends(vm, start, end, spares, &splits);
	split_first = spares[0];
	split_second = spares[1];

	/* Only a split refused before any other changed the layout may fail the replacement. */
	if (error != 0) {
		if (splits != 0)
			HAL_FATAL("prepared VM split commit failed");
		goto out_locked;
	}

	/* Detaches the old mappings, unlinks the old regions, and links the new one. */
	for (region = vmspace_region_from(vm, start);
	     region != NULL && region->start < end;
	     region = region->next) {
		if (region->start >= start)
			detach_region_pages_for_unmap(vm, region);
	}

	link = vmspace_region_link(vm, start);

	region = *link;
	while (region != NULL && region->start < end) {
		vmspace_region_index_remove(vm, region);
		*link = region->next;
		vm->mapped_virtual_bytes -= region->size;
		vmspace_data_uncount(vm, region);
		region->next = retired;
		retired = region;
		region = *link;
	}

	/* What was replaced is no longer locked. */
	vmspace_lock_forget_locked(vm, start, end, &lock_spare);

	vmspace_insert_region(vm, prepared);
	vm->mapped_virtual_bytes += prepared->size;
	vm->data_bytes += vm_region_data_charge(prepared->flags, prepared->commit_size);
	vmspace_generation_advance_locked(vm);
	if (result != NULL)
		*result = prepared;

out_locked:
	/* Leaves the locks and frees the split records the pass reserved. */

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	kern_free(split_first);
	kern_free(split_second);
	kern_free(lock_spare);

	/* Retires the replaced regions outside every lock. */
	release_retired_regions(retired);

	/* Reports why the replacement failed. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Frees one page record during teardown, unmapping it when asked.
 *
 * A space about to be destroyed keeps its hardware mappings: the HAL
 * releases every page table of the space at once and flushes the
 * translations then, so unmapping each page first would only walk the
 * tables once more for every page.
 */
static void
free_vm_page(
	struct vmspace *vm,
	struct vm_page *page,
	int unmap)
{
	/* An object page only drops its reverse mapping. */
	if (page->object_page != NULL) {
		object_mapping_note_dirty(page);
		if (unmap && (page->flags & VM_MAPPING_MAPPED) != 0)
			(void)hal_space_unmap(vm->space, (void *)page->address, PAGE_SIZE);
		vm_object_mapping_remove(page->object_page, page);
		vm_page_free_metadata(page);
		return;
	}

	/* A private page leaves the hardware and its backing's mapping list. */
	if (unmap && (page->flags & VM_MAPPING_MAPPED) != 0)
		(void)hal_space_unmap(vm->space, (void *)page->address, PAGE_SIZE);
	vm_page_untrack(page);
	vm_page_free_metadata(page);
}

/* Removes a page's hardware and reverse mappings for unmap; the caller holds the VM locks. */
static void
detach_vm_page_for_unmap(
	struct vmspace *vm,
	struct vm_page *page)
{
	int unmapped;

	/*
	 * vmspace_unmap() has two teardown phases.  This first phase runs
	 * while both the global VM metadata lock and the vmspace lock are
	 * held.  It must remove every hardware and reverse mapping before
	 * the region list publishes the virtual address as free.
	 */
	object_mapping_note_dirty(page);
	if ((page->flags & VM_MAPPING_MAPPED) != 0) {
		unmapped = hal_space_unmap(vm->space, (void *)page->address, PAGE_SIZE);
		if (unmapped != HAL_OK)
			HAL_FATAL("VM unmap commit failed");

		/* MAPPED tells later teardown that the hardware mapping is gone. */
		page->flags &= ~VM_MAPPING_MAPPED;
	}

	/* The reverse mappings. */
	vmspace_detach_page(page);
}

/*
 * Tells whether a mapping could store into its object page: a mapped,
 * shared, writable, not copy-on-write mapping of an object page.
 */
static int
object_mapping_may_store(
	const struct vm_page *page)
{
	const struct vm_region *region;

	/* Only a mapping of an object page can dirty the file's cache. */
	if (page->object_page == NULL)
		return 0;
	if ((page->flags & VM_MAPPING_MAPPED) == 0)
		return 0;

	/* Only a shared writable mapping stores into the object page itself. */
	region = page->region;
	if (region == NULL)
		return 0;
	if ((region->flags & VM_REGION_SHARED) == 0)
		return 0;
	if ((region->prot & HAL_SPACE_WRITE) == 0)
		return 0;
	if ((page->flags & VM_MAPPING_COW) != 0)
		return 0;

	return 1;
}

/*
 * Records that a writable shared mapping may have changed its object page,
 * before the mapping goes away or loses the right to store.
 *
 * A store through a shared file mapping sets only the hardware dirty bit;
 * the object page learns of it when a sync revokes the mapping.  Unmapping
 * the page, or tearing the whole space down at exit, used to drop the
 * mapping without looking, so a file written through a mapping and then
 * unmapped without msync() kept its new contents only in the cache and
 * never reached the filesystem (BUG-026: ld.lld's output, empty on disk).
 * The page is taken as dirty whenever the mapping could write it; a page
 * that was only read is written back once more, which is harmless.
 *
 * The caller holds the VM locks until the entry is changed.  A store that
 * still comes before that is covered: a write-back makes the page clean only
 * after it has taken this mapping's stores, for which it needs those locks.
 */
static void
object_mapping_note_dirty(
	struct vm_page *page)
{
	/* Only a mapping that could store leaves the page for write-back. */
	if (!object_mapping_may_store(page))
		return;

	/* Leaves the page for the next write-back. */
	vm_object_mark_dirty(page->object_page);
}

/* Detaches every page of a region for unmap; the caller holds the VM locks. */
static void
detach_region_pages_for_unmap(
	struct vmspace *vm,
	struct vm_region *region)
{
	struct vm_page *page;

	/* Detaches each page of the region. */
	for (page = region->pages;
	     page != NULL;
	     page = page->next) {
		detach_vm_page_for_unmap(vm, page);
	}
}

/*
 * Splits a region at an address into two, using a preallocated record for
 * one of the halves.
 *
 * The new record takes the half that spans fewer pages, and only that
 * half's pages move to it, so that splitting a few pages off a large
 * region costs the few pages and not the region.  Which record ends up
 * with which half is not fixed: the caller finds the halves again by
 * address.
 */
static int
split_region_prepared(
	struct vmspace *vm,
	struct vm_region *region,
	uintptr_t address,
	struct vm_region *fresh)
{
	struct vm_region whole;
	struct vm_region *left;
	struct vm_region *right;
	size_t left_size;
	unsigned keeps;

	/* Rejects a split outside the region or of a busy or immutable one. */
	if (region == NULL ||
	    fresh == NULL ||
	    address <= region->start ||
	    address >= region->start + region->size ||
	    (address & (PAGE_SIZE - 1U)) != 0)
		return EINVAL;
	if (region->hold_count != 0)
		return EBUSY;
	if (region->flags & VM_REGION_IMMUTABLE)
		return EACCES;

	/* Chooses the record of each half: the new one gets the shorter half. */
	whole = *region;
	left_size = address - whole.start;
	if (left_size < whole.size - left_size) {
		left = fresh;
		right = region;
	} else {
		left = region;
		right = fresh;
	}

	/* The new record inherits the region and starts with no pages, no index and no place in the lists. */
	*fresh = whole;
	fresh->pages = NULL;
	fresh->page_index = NULL;
	fresh->page_index_size = 0;
	fresh->page_index_retry = 0;
	fresh->page_count = 0;
	fresh->next = NULL;
	fresh->index_left = NULL;
	fresh->index_right = NULL;
	fresh->index_height = 0;

	/* Gives each half its range, its share of the data window and of the commitment. */
	split_region_halves(&whole, address, left, right);

	/* Lets the piece that starts the attach keep the mark and takes it off the other. */
	keeps = ipc_logic_shm_split_keeps(whole.start, left->start);
	if (keeps == 0)
		left->flags &= ~VM_REGION_SYSV_SHM;

	/* Does the same for the other piece. */
	keeps = ipc_logic_shm_split_keeps(whole.start, right->start);
	if (keeps == 0)
		right->flags &= ~VM_REGION_SYSV_SHM;

	/* The new record holds its own references to what the region maps. */
	if (fresh->file != NULL)
		file_ref(fresh->file);
	if (fresh->object != NULL)
		vm_object_ref(fresh->object);
	if (fresh->snapshot != NULL)
		file_exec_snapshot_ref(fresh->snapshot);
	if (fresh->device != NULL)
		vm_device_ref(fresh->device);

	/* Moves the new record's half of the pages to it. */
	vmspace_region_pages_move(region, fresh, fresh->start, fresh->start + fresh->size);

	/*
	 * Links the new record next to the region.  A region that kept the
	 * right half now starts at the split, which leaves its place in the
	 * index of regions valid: no other region starts within the range
	 * it gave up.
	 */
	if (fresh == right) {
		fresh->next = region->next;
		region->next = fresh;
		vmspace_region_index_add(vm, fresh);
	} else {
		vmspace_insert_region(vm, fresh);
	}

	/* Succeeded: both halves are mapped and indexed. */
	return 0;
}

/*
 * Gives the two halves of a region split at an address their ranges, data
 * windows, file and device offsets and commitments, from a copy of the
 * whole region.
 */
static void
split_region_halves(
	const struct vm_region *whole,
	uintptr_t address,
	struct vm_region *left,
	struct vm_region *right)
{
	size_t left_size;
	uintptr_t original_data_start;
	uintptr_t original_data_end;
	uintptr_t left_data_start;
	uintptr_t left_data_end;
	uintptr_t right_data_start;
	uintptr_t right_data_end;
	uintptr_t region_end;

	/* The two ranges. */
	left_size = address - whole->start;
	original_data_start = whole->data_start;
	original_data_end = whole->data_start + whole->data_size;
	region_end = whole->start + whole->size;
	left->start = whole->start;
	left->size = left_size;
	right->start = address;
	right->size = whole->size - left_size;

	/* The right half keeps whatever data lies past the split. */
	if (original_data_start > address)
		right_data_start = original_data_start;
	else
		right_data_start = address;
	if (original_data_end < region_end)
		right_data_end = original_data_end;
	else
		right_data_end = region_end;
	if (right_data_end < right_data_start)
		right_data_end = right_data_start;
	right->data_start = right_data_start;
	right->data_size = right_data_end - right_data_start;

	/*
	 * Its offset in the file, or in the object shared anonymous memory
	 * lives in, follows the data it starts with, and its device offset its
	 * start.
	 */
	right->file_offset = whole->file_offset;
	if ((whole->backing == VM_BACKING_FILE ||
	     whole->object != NULL) &&
	    right_data_start > original_data_start)
		right->file_offset += (off_t)(right_data_start - original_data_start);
	right->device_offset = whole->device_offset;
	if (whole->device != NULL)
		right->device_offset += left_size;

	/* The left half keeps whatever data lies before the split, and the region's offsets. */
	if (original_data_start < address &&
	    original_data_end > whole->start) {
		left_data_start = original_data_start;
		if (original_data_end < address)
			left_data_end = original_data_end;
		else
			left_data_end = address;
	} else {
		left_data_start = whole->start;
		left_data_end = left_data_start;
	}
	left->data_start = left_data_start;
	left->data_size = left_data_end - left_data_start;
	left->file_offset = whole->file_offset;
	left->device_offset = whole->device_offset;

	/* A committed region commits each half whole. */
	left->commit_size = 0;
	right->commit_size = 0;
	if (whole->commit_size != 0) {
		left->commit_size = left->size;
		right->commit_size = right->size;
	}
}

/*
 * Splits the regions that straddle the ends of [start, end), so that the
 * range is made of whole regions.  Each split takes its record from spares
 * (two entries, the ones taken set to NULL) while it has one, and
 * allocates one otherwise; *splits counts the splits made.
 *
 * When one region holds the whole range, the end with fewer of the
 * region's pages beyond it is split first: the first split then moves
 * only that outer part, and the second only the range, never the larger
 * outer part.
 */
static int
split_range_ends(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end,
	struct vm_region **spares,
	unsigned *splits)
{
	struct vm_region *region;
	uintptr_t order[2];
	unsigned pass;
	int error;

	/* Orders the two ends. */
	*splits = 0;
	order[0] = end;
	order[1] = start;
	region = vmspace_find_region_locked(vm, start, end - start);
	if (region != NULL &&
	    start - region->start <= region->start + region->size - end) {
		order[0] = start;
		order[1] = end;
	}

	/* Splits the region that straddles each end, if one does. */
	for (pass = 0; pass < 2; pass++) {
		error = split_region_at(vm, order[pass], spares, splits);
		if (error != 0)
			return error;
	}

	/* Succeeded: the range starts and ends at region boundaries. */
	return 0;
}

/*
 * Splits the region that straddles an address, if one does, with a record
 * from spares or a new one, and counts the split in *splits.
 */
static int
split_region_at(
	struct vmspace *vm,
	uintptr_t address,
	struct vm_region **spares,
	unsigned *splits)
{
	struct vm_region *region;
	struct vm_region *fresh;
	unsigned index;
	unsigned taken;
	int error;

	/* Nothing to split when no region lies across the address. */
	region = vmspace_region_from(vm, address);
	if (region == NULL || region->start >= address)
		return 0;

	/* Picks a spare record, or allocates one. */
	fresh = NULL;
	taken = 2U;
	for (index = 0; spares != NULL && index < 2U; index++) {
		if (spares[index] != NULL) {
			fresh = spares[index];
			taken = index;
			break;
		}
	}
	if (fresh == NULL) {
		fresh = kern_calloc(1, sizeof(*fresh));
		if (fresh == NULL)
			return ENOMEM;
	}

	/* Splits the region; a failed split keeps the spare, or gives the allocated record back. */
	error = split_region_prepared(vm, region, address, fresh);
	if (error != 0) {
		if (taken == 2U)
			kern_free(fresh);
		return error;
	}

	/* Succeeded: the spare is used, and one more split is made. */
	if (taken != 2U)
		spares[taken] = NULL;
	(*splits)++;
	return 0;
}

/* Frees a list of retired regions and their resources outside the locks. */
static void
release_retired_regions(
	struct vm_region *retired)
{
	struct vm_region *region;

	/* Frees each detached region with everything it owned. */
	region = retired;
	while (region != NULL) {
		retired = region->next;
		vmspace_release_detached_region_pages(region);
		if ((region->flags & VM_REGION_SYSV_SHM) != 0)
			sysv_shm_region_detached(region->file);

		/* Gives back the file the region held. */
		if (region->file != NULL)
			(void)file_close(region->file);
		if (region->object != NULL)
			vm_object_put(region->object);
		if (region->snapshot != NULL)
			file_exec_snapshot_put(region->snapshot);
		if (region->device != NULL)
			vm_device_put(region->device);
		if (region->commit_size != 0)
			vm_commit_release(region->commit_size);
		vmspace_region_page_index_free(region);
		kern_free(region);
		region = retired;
	}
}

/* Records the program break start; the caller holds the VM locks. */
static int
vmspace_set_brk_start_locked(
	struct vmspace *vm,
	uintptr_t start,
	uint64_t static_data_bytes)
{
	if (vm == NULL ||
	    vm == &kernel_vmspace ||
	    vm->brk_start != 0 ||
	    (start & (PAGE_SIZE - 1U)) != 0 ||
	    start < vm_layout.user_minimum ||
	    start >= vm_layout.brk_limit ||
	    vmspace_overlaps(vm, start, PAGE_SIZE))
		return EINVAL;

	if (static_data_bytes > vm->data_limit)
		return ENOMEM;

	vm->brk_start = start;
	vm->brk_current = start;
	vm->static_data_bytes = static_data_bytes;

	return 0;
}

/* Grows or shrinks the program break region; the caller holds the VM locks. */
static int
vmspace_brk_locked(
	struct vmspace *vm,
	uintptr_t requested,
	uintptr_t *result)
{
	struct vm_region **link;
	struct vm_region *region;
	uintptr_t old_end;
	uintptr_t new_end;
	uint64_t mapped_bytes;
	uint64_t sequence;
	size_t difference;
	int error;
	int allowed;
	int wait;
	struct vm_lock_range *lock_spare;

	/* Requires a user space that has a program break. */
	if (vm == NULL ||
	    vm == &kernel_vmspace ||
	    result == NULL ||
	    vm->brk_start == 0)
		return EINVAL;

	/* A query returns the current break without waiting on faults. */
	if (requested == 0) {
		*result = vm->brk_current;
		return 0;
	}

	/*
	 * Samples the break state.  A shrink waits for the faults in flight in
	 * the break region.  A shrink or a growth also waits for a fork that is
	 * copying the space: a change of the layout between two of its batches
	 * makes the fork start over, and an allocator that keeps moving the
	 * break would keep it from ever ending.  Waiting drops both VM locks, so
	 * every bound, endpoint, and region pointer is re-read at the top of the
	 * loop.
	 */
	for (;;) {
		if (vm->brk_start == 0)
			return EINVAL;

		if (requested < vm->brk_start || requested >= vm_layout.brk_limit)
			return ENOMEM;

		old_end = (vm->brk_current + PAGE_SIZE - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U);
		new_end = (requested + PAGE_SIZE - 1U) & ~(uintptr_t)(PAGE_SIZE - 1U);

		region = NULL;
		link = vmspace_region_link(vm, vm->brk_start);
		if (*link != NULL &&
		    (*link)->start == vm->brk_start &&
		    ((*link)->flags & VM_REGION_BRK) != 0)
			region = *link;

		wait = 0;
		if (new_end != old_end && vm->forking)
			wait = 1;
		if (new_end < old_end && region != NULL && region->hold_count != 0)
			wait = 1;

		if (wait) {
			sequence = waitq_sequence(&vm->fault_waitq);
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			vmspace_wait_fault_event(vm, sequence);
			vm_metadata_enter();
			rwlock_wlock(&vm->lock);
			continue;
		}

		break;
	}

	/*
	 * Growth is private memory the process commits, bounded with the rest
	 * of it by RLIMIT_DATA; a break that does not move past its page, or
	 * that shrinks, takes none.
	 */
	if (new_end > old_end) {
		allowed = vm_data_limit_allows(vm->data_bytes,
					       (uint64_t)(new_end - old_end),
					       vm->data_limit);
		if (!allowed)
			return ENOMEM;
	}

	/* Growth extends or creates the break region; shrinking frees pages. */
	if (new_end > old_end) {
		difference = new_end - old_end;
		if (region == NULL) {
			error = vmspace_map_region(vm, vm->brk_start,
				new_end - vm->brk_start,
				HAL_SPACE_READ | HAL_SPACE_WRITE, VM_BACKING_ANON,
				NULL, 0, vm->brk_start, 0,
				VM_REGION_BRK | VM_REGION_IMMUTABLE,
				new_end - vm->brk_start, &region);
			if (error != 0)
				return error;
		} else {
			if (region->start + region->size != old_end ||
			    vmspace_overlaps(vm, old_end, difference))
				return ENOMEM;
			mapped_bytes = vm->mapped_virtual_bytes;
			if (mapped_bytes > vm->address_limit)
				mapped_bytes = vm->address_limit;
			if ((uint64_t)difference > vm->address_limit - mapped_bytes)
				return ENOMEM;
			error = vm_commit_reserve(difference);
			if (error != 0)
				return error;
			region->size += difference;
			region->commit_size += difference;
			vm->mapped_virtual_bytes += difference;
			vm->data_bytes += difference;
		}
	} else if (new_end < old_end) {
		if (region == NULL || region->start + region->size != old_end)
			return EINVAL;

		/* Takes the record a locked range cut by the shrink would need. */
		error = vmspace_lock_reserve_locked(vm, new_end, old_end,
		    &lock_spare);
		if (error != 0)
			return error;

		/* Frees the pages the break no longer covers. */
		brk_free_pages(vm, region, new_end, old_end);

		/* What the break released is no longer locked; its locked pages are given back first. */
		vmspace_lock_forget_locked(vm, new_end, old_end, &lock_spare);
		kern_free(lock_spare);

		/* Gives back the commitment and the address space the break released. */
		difference = old_end - new_end;
		vm_commit_release(difference);
		region->size -= difference;
		region->commit_size -= difference;
		vm->mapped_virtual_bytes -= difference;
		if (difference > vm->data_bytes)
			vm->data_bytes = 0;
		else
			vm->data_bytes -= difference;
		if (region->size == 0) {
			vmspace_region_index_remove(vm, region);
			*link = region->next;
			vmspace_region_page_index_free(region);
			kern_free(region);
		}
	}

	vm->brk_current = requested;
	*result = requested;

	/* Succeeded: the program break has been updated. */
	return 0;
}

/*
 * Frees the pages of the break region that lie in [start, end), the tail a
 * shrinking break releases.
 *
 * Hardware translations for [start, end) are removed first in bounded batches
 * of BRK_UNMAP_BATCH_PAGES so HAL interrupt-off intervals stay short and no
 * physical frame is returned while a stale translation can still reach it.
 *
 * An allocator gives small tails of a large heap back often, so the metadata
 * walk follows the tail and not the heap: when the tail holds fewer page
 * addresses than the region holds pages, each address is looked up in the
 * index; otherwise the list is walked once.  The caller holds the VM locks.
 */
static void
brk_free_pages(
	struct vmspace *vm,
	struct vm_region *region,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_page *page;
	struct vm_page *next;
	uintptr_t address;
	size_t batch_bytes;
	size_t chunk;
	size_t span;
	int unmapped;

	/* Skips both hardware unmap and metadata walk when the region has no pages. */
	if (region->page_count == 0)
		return;

	/* Removes hardware translations in bounded batches before freeing any frame. */
	batch_bytes = (size_t)BRK_UNMAP_BATCH_PAGES * PAGE_SIZE;
	for (address = start; address < end; address += chunk) {
		chunk = (size_t)(end - address);
		if (chunk > batch_bytes)
			chunk = batch_bytes;

		unmapped = hal_space_unmap(vm->space, (void *)address, chunk);
		if (unmapped != HAL_OK)
			HAL_FATAL("brk space unmap failed");
	}

	/* Looks each address of a short tail up in the index. */
	span = (end - start) / PAGE_SIZE;
	if (region->page_index != NULL && span < region->page_count) {
		for (address = start; address < end; address += PAGE_SIZE) {
			/* Frees what is at the address, asking again until nothing is left there. */
			page = vmspace_find_page(region, address);
			while (page != NULL) {
				vmspace_region_page_unlink(region, page);
				free_vm_page(vm, page, 0);
				page = vmspace_find_page(region, address);
			}
		}

		/* Succeeded: the index holds every page, so the tail is empty. */
		return;
	}

	/* Otherwise walks the list once, keeping each next page before its page goes. */
	page = region->pages;
	while (page != NULL) {
		next = page->next;
		if (page->address >= start) {
			vmspace_region_page_unlink(region, page);
			free_vm_page(vm, page, 0);
		}
		page = next;
	}
}

/* Detaches and unlinks the regions of a range; the caller holds the VM locks. */
static int
vmspace_unmap_locked(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	struct vm_region **retired)
{
	struct vm_region **link;
	struct vm_region *region;
	uintptr_t end;
	int error;
	unsigned splits;
	struct vm_lock_range *lock_spare;

	/* Rejects a kernel space, a missing output, or a malformed range. */
	if (vm == NULL ||
	    vm == &kernel_vmspace ||
	    retired == NULL ||
	    !vmspace_range_valid(start, size))
		return EINVAL;

	/* Waits for the faults in flight before changing the layout. */
	vmspace_wait_faults_locked(vm);
	end = start + size;

	/* Validate the complete transaction before split_region mutates metadata. */
	for (region = vmspace_region_from(vm, start);
	     region != NULL && region->start < end;
	     region = region->next) {
		if ((region->flags & VM_REGION_IMMUTABLE) != 0)
			return EACCES;
	}

	/* Takes the record a locked range cut by the unmap would need. */
	error = vmspace_lock_reserve_locked(vm, start, end, &lock_spare);
	if (error != 0)
		return error;

	/* Splits the regions that straddle either end of the range. */
	error = split_range_ends(vm, start, end, NULL, &splits);
	if (error != 0) {
		kern_free(lock_spare);
		return error;
	}

	/*
	 * All validation, allocation, and splitting is complete.  From this
	 * point the commit cannot report failure: a HAL failure would leave
	 * only part of the old range detached, so it is a kernel invariant
	 * violation.  Detach every old PTE/reverse map before unlinking any
	 * region.
	 */
	for (region = vmspace_region_from(vm, start);
	     region != NULL && region->start < end;
	     region = region->next) {
		if (region->start >= start)
			detach_region_pages_for_unmap(vm, region);
	}

	link = vmspace_region_link(vm, start);

	region = *link;
	while (region != NULL && region->start < end) {
		vmspace_region_index_remove(vm, region);
		*link = region->next;
		vm->mapped_virtual_bytes -= region->size;
		vmspace_data_uncount(vm, region);
		region->next = *retired;
		*retired = region;
		region = *link;
	}

	/* What was unmapped is no longer locked. */
	vmspace_lock_forget_locked(vm, start, end, &lock_spare);
	kern_free(lock_spare);

	return 0;
}

/* Returns nonzero when two adjacent regions can be merged without altering semantics. */
static int
vmspace_can_merge_regions(
	const struct vm_region *a,
	const struct vm_region *b)
{
	if (a == NULL || b == NULL)
		return 0;
	if (a->start + a->size != b->start)
		return 0;
	if (a->hold_count != 0 || b->hold_count != 0)
		return 0;
	if ((a->flags & VM_REGION_IMMUTABLE) != 0 ||
	    (b->flags & VM_REGION_IMMUTABLE) != 0)
		return 0;
	if ((a->flags & VM_REGION_SYSV_SHM) != 0 ||
	    (b->flags & VM_REGION_SYSV_SHM) != 0)
		return 0;
	if (a->prot != b->prot ||
	    a->max_prot != b->max_prot ||
	    a->flags != b->flags)
		return 0;
	if (a->backing != b->backing ||
	    a->file != b->file ||
	    a->object != b->object ||
	    a->snapshot != b->snapshot ||
	    a->device != b->device)
		return 0;
	if (!((a->data_size == 0 && b->data_size == 0) ||
	      (a->data_start == a->start && a->data_size == a->size &&
	       b->data_start == b->start && b->data_size == b->size)))
		return 0;
	if (!((a->commit_size == 0 && b->commit_size == 0) ||
	      (a->commit_size == a->size && b->commit_size == b->size)))
		return 0;
	if ((a->file != NULL ||
	     a->object != NULL) &&
	    a->file_offset + (off_t)a->size != b->file_offset)
		return 0;
	if (a->device != NULL &&
	    a->device_offset + a->size != b->device_offset)
		return 0;
	return 1;
}

/* Coalesces adjacent compatible regions touching [start, end), unless both hold many pages. */
static void
vmspace_coalesce_around_locked(
	struct vmspace *vm,
	uintptr_t start,
	uintptr_t end)
{
	struct vm_region **link;
	struct vm_region *region;
	struct vm_region *next;
	int mergeable;

	/* Starts at the first region that ends at or past the start, and the link that refers to it. */
	region = vmspace_region_from(vm, start - 1U);
	if (region == NULL)
		return;
	link = vmspace_region_link(vm, region->start);

	/* Merges each region with the next while both are compatible and touch the range. */
	while (region != NULL && region->start <= end) {
		next = region->next;
		mergeable = 0;
		if (next != NULL && next->start <= end)
			mergeable = vmspace_can_merge_regions(region, next);

		/* Leaves two regions that both hold many pages apart (VM_REGION_MERGE_PAGES). */
		if (mergeable &&
		    region->page_count > VM_REGION_MERGE_PAGES &&
		    next->page_count > VM_REGION_MERGE_PAGES)
			mergeable = 0;
		if (mergeable) {
			/* The merged region takes the place of the pair, and may merge with the next again. */
			region = merge_regions(vm, link, region, next);
			continue;
		}

		/* Moves on to the next pair. */
		link = &region->next;
		region = next;
	}
}

/*
 * Merges two adjacent compatible regions, the first referred to by link,
 * into the one that holds more pages, and frees the other: only the
 * fewer pages move.  Returns the merged region, which link then refers
 * to.  The caller holds the VM locks.
 */
static struct vm_region *
merge_regions(
	struct vmspace *vm,
	struct vm_region **link,
	struct vm_region *first,
	struct vm_region *second)
{
	struct vm_region *kept;
	struct vm_region *gone;
	size_t size;
	size_t commit_size;
	size_t data_size;

	/* The merged range, commitment and data window (both have all their data, or none). */
	size = first->size + second->size;
	commit_size = first->commit_size + second->commit_size;
	data_size = 0;
	if (first->data_size != 0)
		data_size = first->data_size + second->data_size;

	/* Keeps the record that holds more pages. */
	if (first->page_count >= second->page_count) {
		/* The second leaves the lists; the first keeps its place. */
		kept = first;
		gone = second;
		vmspace_region_index_remove(vm, second);
		first->next = second->next;
	} else {
		/*
		 * The first leaves the lists and the second takes its place
		 * and its start, file and device offsets and data start.  Its
		 * key in the index of regions moves down to the first's,
		 * which keeps the index valid: no other region starts in
		 * between.
		 */
		kept = second;
		gone = first;
		vmspace_region_index_remove(vm, first);
		*link = second;
		second->start = first->start;
		second->file_offset = first->file_offset;
		second->device_offset = first->device_offset;
		second->data_start = first->data_start;
	}
	kept->size = size;
	kept->commit_size = commit_size;
	kept->data_size = data_size;

	/* Moves the other record's pages over. */
	vmspace_region_pages_join(kept, gone);

	/* Drops the other record's references and frees it. */
	if (gone->file != NULL)
		(void)file_close(gone->file);
	if (gone->object != NULL)
		vm_object_put(gone->object);
	if (gone->snapshot != NULL)
		file_exec_snapshot_put(gone->snapshot);
	if (gone->device != NULL)
		vm_device_put(gone->device);
	vmspace_region_page_index_free(gone);
	kern_free(gone);

	/* Succeeded: the merged region. */
	return kept;
}

/* Changes the protection of a range, rolling the HAL back on failure; the caller holds the VM locks. */
static int
vmspace_protect_locked(
	struct vmspace *vm,
	uintptr_t start,
	size_t size,
	uint32_t prot)
{
	struct vm_region *region;
	struct vm_region *first;
	unsigned splits;
	struct vm_page *page;
	struct vm_page *failed_page;
	struct vm_region *failed_region;
	uintptr_t end;
	uintptr_t covered;
	size_t new_commit;
	uint64_t new_data;
	int allowed;
	int error;
	uint32_t page_prot;
	int hal_error;
	struct vm_page *rollback;
	hal_physaddr_t physical;
	int unchanged;

	failed_page = NULL;
	failed_region = NULL;
	new_commit = 0;
	new_data = 0;

	/* Rejects a malformed range or a protection the hardware has no bit for. */
	if (vm == NULL ||
	    vm == &kernel_vmspace ||
	    size == 0 ||
	    (start & (PAGE_SIZE - 1U)) != 0 ||
	    (size & (PAGE_SIZE - 1U)) != 0 ||
	    (prot & ~(HAL_SPACE_READ | HAL_SPACE_WRITE | HAL_SPACE_EXEC)) != 0)
		return EINVAL;

	/* A well-formed range that lies outside the user address space maps no memory. */
	if (!vmspace_range_valid(start, size))
		return ENOMEM;

	/* Waits for the faults in flight before changing the protections. */
	vmspace_wait_faults_locked(vm);

	/* The range must be fully mapped by mutable regions that allow prot. */
	end = start + size;
	covered = start;
	for (region = vmspace_region_from(vm, start);
	     region != NULL && covered < end;
	     region = region->next) {
		if (covered < region->start)
			return ENOMEM;
		if (covered >= region->start + region->size)
			continue;
		if (region->flags & VM_REGION_IMMUTABLE)
			return EACCES;
		if ((prot & ~region->max_prot) != 0)
			return EACCES;
		/* Writable and executable at once only in a just-in-time compiler's region (MAP_JIT). */
		if ((prot & (HAL_SPACE_WRITE | HAL_SPACE_EXEC)) ==
		    (HAL_SPACE_WRITE | HAL_SPACE_EXEC) &&
		    (region->flags & VM_REGION_JIT) == 0)
			return EACCES;
		covered = region->start + region->size;
		if (covered > end)
			covered = end;
	}

	if (covered != end)
		return ENOMEM;

	/* Does nothing when every covered region already has the requested protection. */
	unchanged = 1;
	for (region = vmspace_region_from(vm, start);
	     region != NULL && region->start < end;
	     region = region->next) {
		if (region->prot != prot) {
			unchanged = 0;
			break;
		}
	}
	if (unchanged)
		return 0;

	/* Splits the regions that straddle either end of the range. */
	error = split_range_ends(vm, start, end, NULL, &splits);
	if (error != 0)
		return error;

	/* The range's first region. */
	region = vmspace_region_from(vm, start);
	first = region;

	/*
	 * A region becoming accessible or writable needs commit first.  A
	 * shared region writes into its object and needs none; a private
	 * region that maps its object's pages copies them on write, so it
	 * does.
	 */
	for (; region != NULL && region->start < end; region = region->next) {
		if (region->commit_size == 0 &&
		    (region->flags & VM_REGION_SHARED) == 0 &&
		    (region->object == NULL ||
		    (region->flags & VM_REGION_PRIVATE_OBJECT) != 0) &&
		    ((region->backing == VM_BACKING_ANON && prot != 0) ||
		     (region->backing == VM_BACKING_FILE &&
		      (prot & HAL_SPACE_WRITE) != 0))) {
			if (new_commit > SIZE_MAX - region->size)
				return EOVERFLOW;
			new_commit += region->size;
			new_data += vm_region_data_charge(region->flags, region->size);
		}
	}

	/* Refuses to make private memory accessible past RLIMIT_DATA. */
	allowed = vm_data_limit_allows(vm->data_bytes, new_data, vm->data_limit);
	if (!allowed)
		return ENOMEM;

	if (new_commit != 0) {
		error = vm_commit_reserve(new_commit);
		if (error != 0)
			return error;
	}

	/*
	 * Counts the private file pages that stores now reach as written,
	 * before an entry lets one through: the entry that notes a store may
	 * go before a reclaim looks at it.  A copy-on-write page is left as
	 * it is, since a store into it makes a copy.
	 */
	for (region = first; region != NULL && region->start < end;
	     region = region->next) {
		if (region->backing != VM_BACKING_FILE || (prot & HAL_SPACE_WRITE) == 0)
			continue;
		for (page = region->pages; page != NULL; page = page->next) {
			if (page->private_page != NULL &&
			    (page->flags & VM_MAPPING_COW) == 0)
				vm_private_page_mark_dirty(page->private_page);
		}
	}

	/*
	 * Records what the shared mappings may have stored before they lose the
	 * right to: a sync learns nothing from an entry taken off here, and an
	 * unmap asks only for the protection the region has by then.
	 */
	if ((prot & HAL_SPACE_WRITE) == 0) {
		for (region = first; region != NULL && region->start < end;
		     region = region->next) {
			for (page = region->pages; page != NULL; page = page->next)
				object_mapping_note_dirty(page);
		}
	}

	/*
	 * Applies the new protection to every resident page.
	 *
	 * A small region that was accessible has its mapped pages changed in
	 * contiguous runs.  A region that was not accessible has had every
	 * page unmapped, so it takes the page by page loop below, which maps
	 * each page again from its backing.
	 */
	for (region = first; region != NULL && region->start < end;
	     region = region->next) {
		if (prot != 0 && region->prot != 0 && region->device == NULL &&
		    region->size <= 64U * PAGE_SIZE && region->pages != NULL) {
			uintptr_t addr;
			uintptr_t reg_end = region->start + region->size;
			uintptr_t run_start = 0;
			size_t run_size = 0;
			uint32_t run_prot = 0;

			for (addr = region->start; addr < reg_end; addr += PAGE_SIZE) {
				page = vmspace_find_page(region, addr);
				if (page == NULL || !(page->flags & VM_MAPPING_MAPPED)) {
					if (run_size != 0) {
						hal_error = hal_space_prot(vm->space,
						    (void *)run_start, run_size, run_prot);
						if (hal_error != HAL_OK) {
							failed_region = region;
							failed_page = page;
							goto rollback;
						}
						run_size = 0;
					}
					continue;
				}
				/* A page a store still faults on takes no write. */
				page_prot = vm_mapping_prot(page, prot);
				if (run_size == 0) {
					run_start = addr;
					run_size = PAGE_SIZE;
					run_prot = page_prot;
				} else if (run_start + run_size == addr && run_prot == page_prot) {
					run_size += PAGE_SIZE;
				} else {
					hal_error = hal_space_prot(vm->space,
					    (void *)run_start, run_size, run_prot);
					if (hal_error != HAL_OK) {
						failed_region = region;
						failed_page = page;
						goto rollback;
					}
					run_start = addr;
					run_size = PAGE_SIZE;
					run_prot = page_prot;
				}
			}
			if (run_size != 0) {
				hal_error = hal_space_prot(vm->space,
				    (void *)run_start, run_size, run_prot);
				if (hal_error != HAL_OK) {
					failed_region = region;
					failed_page = NULL;
					goto rollback;
				}
			}
			continue;
		}
		for (page = region->pages; page != NULL; page = page->next) {
			/* A page a store still faults on takes no write. */
			page_prot = vm_mapping_prot(page, prot);

			/* Device identity and cache policy survive every nonempty protection change. */
			if (prot != 0 && region->device != NULL)
				page_prot |= vm_device_page_attributes(region->device);
			hal_error = HAL_OK;
			if (prot == 0 && (page->flags & VM_MAPPING_MAPPED)) {
				hal_error = hal_space_unmap(vm->space,
				    (void *)page->address, PAGE_SIZE);
				if (hal_error == HAL_OK) {
					page->flags &= ~VM_MAPPING_MAPPED;
					page->flags |= VM_MAPPING_PROTECT_REMOVED;
				}
			} else if (prot != 0 &&
			    (page->flags & VM_MAPPING_MAPPED)) {
				hal_error = hal_space_prot(vm->space,
				    (void *)page->address, PAGE_SIZE, page_prot);
			} else if (prot != 0 && region->device != NULL) {
				/* Restores a previously inaccessible device page from its immutable physical extent. */
				physical = (hal_physaddr_t)(region->device->physical +
				    region->device_offset + page->address - region->start);
				hal_error = vm_space_map(
					vm->space,
					(void *)page->address,
					physical,
					PAGE_SIZE,
					page_prot, VM_PHYS_MAP_PAGES);
				if (hal_error == HAL_OK) {
					/* Rollback must remove this newly restored PTE if a later page fails. */
					page->flags |= VM_MAPPING_MAPPED | VM_MAPPING_PROTECT_ADDED;
				}
			} else if (prot != 0 && page->object_page != NULL) {
				hal_error = vm_space_map(vm->space,
				    (void *)page->address,
				    page->object_page->pmem.paddr, PAGE_SIZE, page_prot, VM_PHYS_MAP_PAGES);
				if (hal_error == HAL_OK)
					page->flags |= VM_MAPPING_MAPPED |
					    VM_MAPPING_PROTECT_ADDED;
			} else if (prot != 0 &&
			    vm_private_page_is_resident(page)) {
				hal_error = vm_space_map(vm->space,
				    (void *)page->address,
				    page->private_page->pmem.paddr, PAGE_SIZE, page_prot, VM_PHYS_MAP_PAGES);
				if (hal_error == HAL_OK)
					page->flags |= VM_MAPPING_MAPPED |
					    VM_MAPPING_PROTECT_ADDED;
			}

			/* Remembers where the failure happened so it can be rolled back. */
			if (hal_error != HAL_OK) {
				failed_region = region;
				failed_page = page;
				goto rollback;
			}
		}
	}

	/* Commits the new protection and the commit charge. */
	for (region = first; region != NULL && region->start < end;
	     region = region->next) {
		region->prot = prot;
		for (page = region->pages; page != NULL; page = page->next)
			page->flags &= ~(VM_MAPPING_PROTECT_REMOVED |
			    VM_MAPPING_PROTECT_ADDED);
		if (region->commit_size == 0 &&
		    (region->flags & VM_REGION_SHARED) == 0 &&
		    (region->object == NULL ||
		    (region->flags & VM_REGION_PRIVATE_OBJECT) != 0) &&
		    ((region->backing == VM_BACKING_ANON && prot != 0) ||
		     (region->backing == VM_BACKING_FILE &&
		      (prot & HAL_SPACE_WRITE) != 0))) {
			region->commit_size = region->size;
			vm->data_bytes += vm_region_data_charge(region->flags, region->commit_size);
		}
	}

	vmspace_coalesce_around_locked(vm, start, end);

	return 0;

rollback:
	/* Reports an allocation failure of the HAL as such, not as bad input. */
	error = (hal_error == HAL_ERR_NOMEM) ? ENOMEM : EINVAL;

	/* Another thread may have stored through the entries that took write meanwhile. */
	for (region = first; region != NULL && region->start < end;
	     region = region->next) {
		if ((prot & HAL_SPACE_WRITE) == 0 ||
		    (region->flags & VM_REGION_SHARED) == 0)
			continue;
		for (page = region->pages; page != NULL; page = page->next) {
			if (page->object_page != NULL &&
			    (page->flags & (VM_MAPPING_MAPPED | VM_MAPPING_COW)) == VM_MAPPING_MAPPED)
				vm_object_mark_dirty(page->object_page);
		}
	}

	/* Restores every page changed before the failure. */
	for (region = first; region != NULL && region->start < end;
	     region = region->next) {
		for (rollback = region->pages; rollback != NULL;
		     rollback = rollback->next) {
			if (region == failed_region && rollback == failed_page)
				break;
			if (rollback->flags & VM_MAPPING_PROTECT_ADDED) {
				if (hal_space_unmap(vm->space,
				    (void *)rollback->address, PAGE_SIZE) != HAL_OK)
					HAL_FATAL("VM protection rollback unmap failed");
				rollback->flags &= ~(VM_MAPPING_MAPPED |
				    VM_MAPPING_PROTECT_ADDED);
			} else if (rollback->flags & VM_MAPPING_PROTECT_REMOVED) {
				/* Reconstructs the original physical page from the backing which survived rollback. */
				if (region->device != NULL) {
					physical = (hal_physaddr_t)(region->device->physical +
					    region->device_offset + rollback->address - region->start);
				} else if (rollback->object_page != NULL) {
					physical = rollback->object_page->pmem.paddr;
				} else {
					physical = rollback->private_page->pmem.paddr;
				}

				/*
				 * Restores the original protection before releasing the
				 * rollback marker.  Only the path that removed the page
				 * for a zero protection sets this marker, and that path
				 * calls hal_space_unmap() alone, which does not fail for
				 * a valid user range, so a rollback never gets here.  If
				 * it did, the invariant is broken.
				 *
				 * The tables the map may take are claimed first, so
				 * that the floor holds for them.  A refusal is the same
				 * broken invariant as a failed map: the page is left
				 * unmapped, and nothing would map it as it was.
				 */
				if (vm_phys_take(VM_PHYS_MAP_PAGES,
				    VM_PHYS_FLOOR_KERNEL) != 0)
					HAL_FATAL("VM protection rollback claim refused");
				hal_error = hal_space_map(vm->space,
				    (void *)rollback->address, physical, PAGE_SIZE,
				    vm_page_effective_prot(rollback));
				vm_phys_settle(VM_PHYS_MAP_PAGES);
				if (hal_error != HAL_OK)
					HAL_FATAL("VM protection rollback map failed");
				rollback->flags &= ~VM_MAPPING_PROTECT_REMOVED;
				rollback->flags |= VM_MAPPING_MAPPED;
			} else if ((rollback->flags & VM_MAPPING_MAPPED) &&
			    hal_space_prot(vm->space, (void *)rollback->address,
				PAGE_SIZE, vm_page_effective_prot(rollback)) != HAL_OK) {
				HAL_FATAL("VM protection rollback failed");
			}
		}

		if (region == failed_region)
			break;
	}

	if (new_commit != 0)
		vm_commit_release(new_commit);
	return error;
}

/* Sets the limit on mapped virtual bytes; the caller holds the VM locks. */
static int
vmspace_set_address_limit_locked(
	struct vmspace *vm,
	uint64_t limit)
{
	if (vm == NULL || vm == &kernel_vmspace || limit > vmspace_address_cap())
		return EINVAL;
	vm->address_limit = limit;
	return 0;
}

/*
 * Sets the stack size limit; the caller holds the VM locks.
 *
 * The stack mapping is charged to the commit limit only down to the depth the
 * soft limit allows.  Raising the limit charges the difference first, so a
 * failure leaves the limit as it was.  Lowering it returns nothing: pages
 * below the new depth may be in use, and the commit charged never falls below
 * the deepest page a fault may reach (a fault deeper than the limit is
 * refused by exec_stack_fault_allowed, and one already reached is below the
 * charge).  The commit of a fork's child is copied with the region, so it
 * matches its copy of the limit and the reach.
 */
static int
vmspace_set_stack_limit_locked(
	struct vmspace *vm,
	uint64_t limit)
{
	struct vm_region *stack;
	int error;

	if (vm == NULL || vm == &kernel_vmspace)
		return 0;

	/*
	 * Charges the extra depth when a stack is mapped already.  The stack
	 * cannot be unmapped or split (it is immutable), so a stack that
	 * is recorded and not found is a broken address space: it is refused,
	 * not left with a limit that no charge backs.
	 */
	if (vm->stack_top != 0) {
		stack = vmspace_find_region_locked(vm, vm->stack_bottom, 1);
		if (stack == NULL || (stack->flags & VM_REGION_STACK) == 0)
			return EINVAL;
		error = exec_stack_commit_raise(limit, stack->size,
						&stack->commit_size);
		if (error != 0)
			return error;
	}

	vm->stack_limit = limit;

	/* Succeeded. */
	return 0;
}

/*
 * Takes a region's private commit off the bytes counted against RLIMIT_DATA,
 * as the region leaves the list.  The count cannot go below zero.
 */
static void
vmspace_data_uncount(
	struct vmspace *vm,
	const struct vm_region *region)
{
	uint64_t charge;

	/* Measures what the region counted. */
	charge = vm_region_data_charge(region->flags, region->commit_size);
	if (charge > vm->data_bytes)
		charge = vm->data_bytes;

	/* Takes it off. */
	vm->data_bytes -= charge;
}

/* Sets the data size limit; the caller holds the VM locks. */
static int
vmspace_set_data_limit_locked(
	struct vmspace *vm,
	uint64_t limit)
{
	uint64_t cap;

	cap = vmspace_address_cap();
	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/*
	 * RLIM_INFINITY is the public resource-limit representation.  The
	 * VM still needs a concrete bound for overflow-safe brk arithmetic,
	 * so map it to the largest addressable user range at this boundary.
	 */
	if (limit == UINT64_MAX)
		limit = cap;
	if (limit > cap)
		return EINVAL;
	vm->data_limit = limit;
	return 0;
}

/* Measures one batch from where the walk is, or to the end of the space. */
static void
measure_batch(
	struct vmspace *vm,
	struct memory_walk *walk,
	int *finished)
{
	struct vm_region *region;
	int measured;

	/* Measures regions until the batch is full or none is left. */
	walk->looked = 0;
	while (walk->looked < MEASURE_BATCH) {
		region = vmspace_region_from(vm, walk->cursor);
		if (region == NULL) {
			*finished = 1;
			return;
		}

		/* A device's memory is not the process's; its driver counts it. */
		measured = 1;
		if (region->backing != VM_BACKING_DEVICE)
			measured = measure_region(region, walk);
		if (!measured)
			return;

		/* Adds the region whole, and goes on after it. */
		measure_add(&walk->total, &walk->region);
		kern_memset(&walk->region, 0, sizeof(walk->region));
		walk->bucket = 0;
		walk->cursor = region->start + region->size;
		walk->looked++;
	}
}

/* Measures a region from the walk's bucket: 1 when it is done, 0 when the batch is full. */
static int
measure_region(
	struct vm_region *region,
	struct memory_walk *walk)
{
	const struct vm_page *page;

	/* A region without an index has few pages, and is measured in one hold. */
	if (region->page_index == NULL) {
		kern_memset(&walk->region, 0, sizeof(walk->region));
		for (page = region->pages; page != NULL; page = page->next)
			measure_page(page, walk);
		return 1;
	}

	/*
	 * A region that was left half way goes on from its bucket while its
	 * index has the same size.  After the index is made again its pages
	 * are in other buckets, and the region is measured from its start.
	 */
	if (walk->bucket != 0 && walk->index_size != region->page_index_size) {
		kern_memset(&walk->region, 0, sizeof(walk->region));
		walk->bucket = 0;
		walk->restarts++;
	}
	walk->index_size = region->page_index_size;

	/* Measures whole buckets until the batch is full. */
	while (walk->bucket < region->page_index_size) {
		if (walk->looked >= MEASURE_BATCH)
			return 0;
		for (page = region->page_index[walk->bucket]; page != NULL; page = page->index_next)
			measure_page(page, walk);
		walk->bucket++;
		walk->looked++;
	}

	/* Succeeded: every bucket of the region is measured. */
	return 1;
}

/* Adds one page to the region being measured. */
static void
measure_page(
	const struct vm_page *page,
	struct memory_walk *walk)
{
	const struct vm_private_page *backing;
	unsigned mappings;

	walk->looked++;

	/* A page of an object has its number of mappings there. */
	mappings = 0;
	if (page->object_link != NULL) {
		mappings = page->object_page->mapping_count;
		walk->region.shared += PAGE_SIZE;
	} else if ((page->flags & VM_MAPPING_BUSY) == 0 && page->private_page != NULL) {
		/* A private page counts once it is tracked, in memory or on swap. */
		backing = page->private_page;
		if ((backing->flags & VM_PAGE_TRACKED) == 0)
			return;
		if ((backing->flags & VM_PAGE_SWAPPED) != 0)
			walk->region.swapped += PAGE_SIZE;
		if ((backing->flags & VM_PAGE_RESIDENT) != 0)
			mappings = backing->mapping_count;
	}

	/* A page that is not in memory adds nothing more. */
	if (mappings == 0)
		return;

	/* Divides the page among its mappings. */
	walk->region.resident += PAGE_SIZE;
	walk->region.proportional += ((uint32_t)PAGE_SIZE << MEASURE_SHARE_BITS) / mappings;
	if (mappings == 1)
		walk->region.unique += PAGE_SIZE;
}

/* Adds the fields of one measure to another. */
static void
measure_add(
	struct vm_memory_usage *total,
	const struct vm_memory_usage *part)
{
	total->resident += part->resident;
	total->shared += part->shared;
	total->proportional += part->proportional;
	total->unique += part->unique;
	total->swapped += part->swapped;
}
