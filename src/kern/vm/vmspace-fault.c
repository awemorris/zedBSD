/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Demand paging of address spaces: the page fault, its waits, the
 * file, copy-on-write and fault-around fills, and the queries of a
 * page's protection and residency.
 */

#include "kern/vmspace.h"
#include "kern/vm-device.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/page.h"
#include "kern/sched.h"
#include "kern/swap.h"
#include "kern/thread.h"
#include "kern/vm-commit.h"
#include "kern/vm-lock.h"
#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include "kern/vm-phys-hal.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include <kern/kcrt.h>
#include "kern/clock.h"
#include "kern/exec-stack.h"
#include "reclaim-internal.h"
#include "vmspace-internal.h"

/*
 * The window of fault-around is mapped as one run of maps: it is a power of
 * two of pages, aligned to its size, and no larger than the span of a run,
 * so on a HAL with leaf tables it lies inside one leaf table (one claim of
 * the tables covers it), and on one that takes a record for each page the
 * run claims for each page (vm-phys-hal.h).
 */
_Static_assert((VM_FAULT_AROUND_PAGES & (VM_FAULT_AROUND_PAGES - 1U)) == 0,
    "the fault-around window must be a power of two of pages");
_Static_assert((uint64_t)VM_FAULT_AROUND_PAGES * PAGE_SIZE <=
    VM_SPACE_MAP_RUN_SPAN, "the fault-around window must fit in one run of maps");

/* Optional: a build without the background writer holds no store back. */
extern void writeback_store_wait(struct writeback_budget *budget) __attribute__((weak));

static int fault_begin(struct vmspace *vm, uint32_t required);
static int fault_attempt(struct vmspace *vm, uintptr_t address, uint32_t required, struct writeback_budget **charged);
static int vmspace_fault_once(struct vmspace *vm, uintptr_t address, uint32_t required, struct writeback_budget **charged);
static void store_note(struct vm_object_page *page, struct writeback_budget **charged);
static int store_prepare(const struct vm_object_store_target *target, off_t offset);
static int shared_store_locked(struct vmspace *vm, struct vm_region *region, struct vm_page *page, struct writeback_budget **charged);
static int map_error(int status);
static void vmspace_fault_around_locked(struct vmspace *vm, struct vm_region *region, uintptr_t address, int copy_on_write);
static int vmspace_fault_around_page_locked(struct vmspace *vm, struct vm_region *region, uintptr_t address, uint32_t prot, int copy_on_write, struct vm_space_map_run *run);
static unsigned reclaim_page_map_reserve(struct vm_page *avoid);
static int vmspace_exec_cache_fault(struct vmspace *vm, struct vm_region *region, struct vm_page *page, uint32_t required);
static int allocate_page_frame(struct vm_private_page *backing, struct vm_page *avoid);
static int fill_file_page(struct vm_region *region, struct vm_page *page);

/*
 * Reports the protection a page is mapped with, which excludes write for
 * a copy-on-write page.
 */
uint32_t
vm_page_effective_prot(
	const struct vm_page *page)
{
	uint32_t prot;

	/* Takes write from a page a store still has to fault on. */
	prot = vm_mapping_prot(page, page->region->prot);

	/* A visible device page preserves its backing cache policy and physical identity. */
	if (prot != 0 && page->region->device != NULL)
		prot |= vm_device_page_attributes(page->region->device);

	return prot;
}

/*
 * Reports the protection that a mapping with these rights gets while a
 * store into it has to fault first.
 */
uint32_t
vm_prot_without_store(
	uint32_t prot)
{
	uint32_t readonly;

	/* No rights at all stay none. */
	if (prot == 0)
		return 0;

	/* Takes write away. */
	readonly = prot & ~HAL_SPACE_WRITE;

	/* A mapping with write alone becomes readable: the HAL takes no mapping without a right. */
	if (readonly == 0)
		readonly = HAL_SPACE_READ;

	/* Reports the rights without a store. */
	return readonly;
}

/*
 * Reports the protection one page is mapped with when its region has prot.
 */
uint32_t
vm_mapping_prot(
	const struct vm_page *page,
	uint32_t prot)
{
	uint32_t readonly;

	/* A page no store faults on keeps every right. */
	if ((page->flags & VM_MAPPING_COW) == 0)
		return prot;

	/* A copy-on-write page takes no store. */
	readonly = vm_prot_without_store(prot);

	/* Reports the rights of a copy-on-write mapping. */
	return readonly;
}

/*
 * Tests whether a page's private backing currently holds a physical
 * frame.
 */
int
vm_private_page_is_resident(
	const struct vm_page *page)
{
	struct vm_private_page *backing;
	unsigned long irq;
	int resident;

	/* A page without a private backing is never resident. */
	if (page == NULL)
		return 0;
	backing = page->private_page;
	if (backing == NULL)
		return 0;

	/* Samples the residency of the backing. */
	irq = spin_lock_irqsave(&backing->state_lock);

	resident = (backing->flags & VM_PAGE_RESIDENT) != 0;

	spin_unlock_irqrestore(&backing->state_lock, irq);

	/* Reports the sampled residency. */
	return resident;
}

/*
 * Resolves a page fault for a kernel path that reaches user memory (a copy
 * between kernel and user memory, or mlock()).
 *
 * A fault that runs short of memory holds nothing when it reports ENOMEM, so
 * it is made again from the start after a short wait, until memory comes
 * back or the wait gives up; the path then gets ENOMEM, having kept what it
 * holds itself for a bounded time only.
 *
 * A store into a shared file page is counted as dirty data here too, but the
 * path is not held back for it, since it may hold what the write-back needs.
 */
int
vmspace_fault(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t required)
{
	struct writeback_budget *charged;
	uint64_t started;
	int error;
	int waited;

	/* Refuses what no fault resolves, and counts the fault once. */
	error = fault_begin(vm, required);
	if (error != 0)
		return error;

	/* Tries until the fault has its memory or the wait for it gives up. */
	started = 0;
	charged = NULL;
	for (;;) {
		error = fault_attempt(vm, address, required, &charged);
		if (error != ENOMEM)
			break;
		waited = vm_reclaim_wait_retry(&started, VM_STALL_ANON_FRAME, 0);
		if (waited != 0)
			break;
	}

	/* Reports why the fault was not resolved. */
	if (error != 0)
		return error;

	/* Succeeded: the address is mapped. */
	return 0;
}

/*
 * Resolves a page fault of a user instruction, which waits for memory for as
 * long as it takes.
 *
 * The thread holds nothing when an attempt runs short, so it can wait, and
 * signals, stops and a kill cut the wait.  When the wait is cut or reaches
 * its time limit, this reports 0 without having mapped anything: the return
 * to user mode takes what is pending, and the instruction faults again.
 *
 * A store that made a shared file page dirty is held back for a short time
 * while the file's device holds too much dirty data.
 */
int
vmspace_fault_user(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t required)
{
	struct writeback_budget *charged;
	uint64_t started;
	int error;
	int waited;

	/* Refuses what no fault resolves, and counts the fault once. */
	error = fault_begin(vm, required);
	if (error != 0)
		return error;

	/* Tries until the fault has its memory or the thread has to return. */
	started = 0;
	charged = NULL;
	for (;;) {
		error = fault_attempt(vm, address, required, &charged);
		if (error != ENOMEM)
			break;
		waited = vm_reclaim_wait_retry(&started, VM_STALL_ANON_FRAME,
		    WAITQ_INTERRUPTIBLE);
		if (waited != 0)
			return 0;
	}

	/* Reports why the fault was not resolved. */
	if (error != 0)
		return error;

	/*
	 * Holds the thread back when its store added to more dirty data than
	 * the file's device keeps up with.  It holds nothing here.
	 */
	if (charged != NULL && writeback_store_wait != NULL)
		writeback_store_wait(charged);

	/* Succeeded: the address is mapped. */
	return 0;
}

/*
 * Reports whether a backing is held only by pins, with its page in memory.
 *
 * Such a page cannot be shared copy-on-write, because whoever pinned it
 * may still write into it; but it can be copied outright, since a pin
 * keeps the page in memory and keeps reclaim away from it.  The pin may
 * be only the brief one of a fault that is mapping the page.
 */
int
vmspace_private_page_pinned_resident(
	struct vm_private_page *backing)
{
	unsigned long irq;
	int result;

	irq = spin_lock_irqsave(&backing->state_lock);
	result = backing->pin_count != 0 &&
	    backing->active_operations == 0 &&
	    (backing->flags & (VM_PAGE_BUSY | VM_PAGE_RESIDENT)) ==
	    VM_PAGE_RESIDENT;
	spin_unlock_irqrestore(&backing->state_lock, irq);
	return result;
}

/*
 * Sleeps until the fault wait queue advances past an observed sequence.
 */
void
vmspace_wait_fault_event(
	struct vmspace *vm,
	uint64_t sequence)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&vm->lock.guard);

	(void)waitq_sleep(&vm->fault_waitq, &vm->lock.guard, sequence, 0, 0);

	spin_unlock_irqrestore(&vm->lock.guard, irq);
}

/*
 * Waits until no region is held and no page is BUSY; the caller holds the VM
 * locks.
 */
void
vmspace_wait_faults_locked(
	struct vmspace *vm)
{
	struct vm_region *region;
	int busy;
	uint64_t sequence;

	for (;;) {
		/*
		 * Scans for any fault in progress.  Every mapping marked BUSY
		 * also holds its region, so the region holds alone say whether
		 * one is; the pages need not be walked.
		 */
		busy = 0;
		for (region = vm->regions; region != NULL; region = region->next) {
			if (region->hold_count != 0) {
				busy = 1;
				break;
			}
		}

		if (!busy)
			return;

		/* Fault completion needs the outer cross-vm metadata lock. */
		sequence = waitq_sequence(&vm->fault_waitq);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		vmspace_wait_fault_event(vm, sequence);
		vm_metadata_enter();
		rwlock_wlock(&vm->lock);
	}
}

/*
 * Builds an unlinked copy of a private page while the fault owns the old one.
 */
int
vmspace_prepare_cow_copy(
	struct vm_page *page,
	struct vm_private_page *old,
	struct vm_private_page **result)
{
	struct vm_private_page *fresh;
	unsigned long irq;

	if (page == NULL || old == NULL || result == NULL)
		return EINVAL;
	/* Allocates a backing and a frame for the private copy. */
	fresh = vmspace_private_page_alloc();
	if (fresh == NULL)
		return ENOMEM;

	if (allocate_page_frame(fresh, page) != 0) {
		vm_private_page_put(fresh);
		return ENOMEM;
	}

	/* Copies the shared page and publishes the copy as resident and dirty. */
	kern_memcpy_ram((void *)hal_pmem_to_kernel(fresh->pmem.paddr), (const void *)hal_pmem_to_kernel(old->pmem.paddr),
	    PAGE_SIZE);
	irq = spin_lock_irqsave(&fresh->state_lock);

	fresh->flags = VM_PAGE_RESIDENT | VM_PAGE_DIRTY;
	vm_reclaim_class_update_locked(fresh);
	fresh->generation++;
	if (fresh->generation == 0)
		fresh->generation++;

	spin_unlock_irqrestore(&fresh->state_lock, irq);

	*result = fresh;

	/* Reports the prepared copy. */
	return 0;
}

/*
 * Wakes every waiter on the fault queue; takes only the guard spinlock.
 */
void
vmspace_fault_wake_locked(
	struct vmspace *vm)
{
	unsigned long irq;

	irq = spin_lock_irqsave(&vm->lock.guard);

	waitq_wake_all(&vm->fault_waitq);

	spin_unlock_irqrestore(&vm->lock.guard, irq);
}

/*
 * Refuses a fault request that no attempt can resolve, and counts the fault
 * for reclaim's statistics.
 */
static int
fault_begin(
	struct vmspace *vm,
	uint32_t required)
{
	/* Rejects a kernel space or an access the hardware cannot ask for. */
	if (vm == NULL ||
	    vm == &kernel_vmspace ||
	    (required != HAL_SPACE_READ &&
	    required != HAL_SPACE_WRITE &&
	    required != HAL_SPACE_EXEC))
		return EINVAL;

	/* Tells reclaim that a fault is in progress. */
	vm_reclaim_note_fault();

	/* Succeeded: the fault may be attempted. */
	return 0;
}

/*
 * Makes one attempt at a fault with the thread marked as inside it, so that a
 * wait for memory made below (a file read of the fault, say) gives up instead
 * of sleeping while the attempt holds its mapping.  *charged names the budget
 * a store of the fault was charged to, and is left alone when none was.
 */
static int
fault_attempt(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t required,
	struct writeback_budget **charged)
{
	struct thread *thread;
	unsigned active;
	int error;

	/* Marks the thread, remembering the mark of an outer fault. */
	thread = thread_current();
	active = 0;
	if (thread != NULL) {
		active = thread->vm_fault_active;
		thread->vm_fault_active = 1;
	}

	/* Resolves the fault. */
	error = vmspace_fault_once(vm, address, required, charged);

	/* Puts back what the outer fault had. */
	if (thread != NULL)
		thread->vm_fault_active = active;

	/* Reports why the attempt failed. */
	if (error != 0)
		return error;

	/* Succeeded: the address is mapped. */
	return 0;
}

/*
 * Makes one attempt at a page fault of a checked request.
 *
 * An existing private page is brought back from swap or copied for a write
 * to a copy-on-write mapping.  A missing page is filled from the region's
 * file, its shared object, or zeros.  Map-table pressure is handled by
 * reclaiming a small reserve and retrying the transaction.  It sleeps on no
 * memory: a shortage it cannot reclaim its way out of is reported as ENOMEM,
 * with every mapping, region and backing of the attempt let go.
 */
static int
vmspace_fault_once(
	struct vmspace *vm,
	uintptr_t address,
	uint32_t required,
	struct writeback_budget **charged)
{
	struct vm_private_page *reserved_backing;
	struct vm_object_page *object_page;
	struct vm_object_store_target target;
	struct vm_region *region;
	struct vm_page *page;
	int linked;
	hal_physaddr_t prepared_physical;
	uintptr_t page_address;
	uint64_t prepared_backing_generation;
	uint64_t reservation_generation;
	off_t object_offset;
	uint32_t new_reservation_prot;
	unsigned map_pressure_retries;
	int error;
	int mapped;
	int private_io_owned;
	int private_io_hold;
	uint64_t sequence;
	struct vm_private_page *fresh;
	uint32_t reservation_prot;
	unsigned long state_irq;
	int backing_owner;
	int backing_pinned;
	unsigned held_flags;
	int need_cow;
	int was_mapped;
	int old_unmapped;
	int map_pressure;
	int status;
	int retry_fault;
	int snapshot_cached;
	int may_store;
	int storable;
	int store_faults;
	int reserve_store;
	int cow_object;
	int swapped;
	uint64_t maximum_offset;
	uint32_t map_attr;
	unsigned isync_stamp;
	unsigned long irq;

	/* Starts with nothing reserved, nothing mapped, and no error. */
	reserved_backing = NULL;
	object_page = NULL;
	prepared_physical = 0;
	page_address = address & ~(uintptr_t)(PAGE_SIZE - 1U);
	prepared_backing_generation = 0;
	object_offset = 0;
	new_reservation_prot = 0;
	map_pressure_retries = 0;
	error = 0;
	mapped = 0;
	private_io_owned = 0;
	private_io_hold = 0;
	reserve_store = 0;

retry:
	/* Finds the region and any existing page, waiting out a BUSY one. */
	error = 0;
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	/*
	 * Waits out a fork that is copying this address space.  Every
	 * fault advances the generation, which the fork checks after each
	 * batch of pages, and a new page would be linked where the fork
	 * has already passed; a thread that kept writing to the pages the
	 * fork made copy-on-write would make it start over without end.
	 */
	if (vm->forking) {
		sequence = waitq_sequence(&vm->fault_waitq);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		vmspace_wait_fault_event(vm, sequence);
		goto retry;
	}

	/* Rejects an address no region covers with the access asked for. */
	region = vmspace_find_region_locked(vm, address, 1);
	if (region == NULL || (region->prot & required) == 0) {
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		return EFAULT;
	}

	/*
	 * Refuses a main stack page deeper than the soft stack limit allows
	 * (the mapping is larger than the limit when the limit is small).  A
	 * page already reached stays usable, so a page swapped in again or
	 * copied on write is never refused.
	 */
	if ((region->flags & VM_REGION_STACK) != 0 &&
	    !exec_stack_fault_allowed(vm->stack_top, &vm->stack_reach,
				      vm->stack_limit, page_address)) {
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		return EFAULT;
	}

	/* Waits out a mapping another fault already owns. */
	page = vmspace_find_page(region, page_address);
	if (page != NULL && (page->flags & VM_MAPPING_BUSY) != 0) {
		sequence = waitq_sequence(&vm->fault_waitq);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		vmspace_wait_fault_event(vm, sequence);
		goto retry;
	}

	/* Device storage remains resident; an absent PTE only needs remapping. */
	if (page != NULL && region->device != NULL) {
		if ((page->flags & VM_MAPPING_MAPPED) != 0) {
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			return 0;
		}

		/* The region hold prevents unmap or split while the HAL changes its PTE. */
		page->flags |= VM_MAPPING_BUSY;
		region->hold_count++;
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		/* Completes the held device mapping after all VM locks were released. */
		error = vmspace_device_fault(vm, region, page);
		if (error != 0)
			return error;

		/* Succeeded: the retained device page is now mapped with its original cache policy. */
		return 0;
	}

	/* An existing object mapping is served by the object cache. */
	if (page != NULL && page->object_page != NULL) {
		cow_object = region->snapshot != NULL ||
		    (region->flags & VM_REGION_PRIVATE_OBJECT) != 0;
		if (cow_object && (required == HAL_SPACE_WRITE ||
		    (page->flags & VM_MAPPING_MAPPED) == 0)) {
			page->flags |= VM_MAPPING_BUSY;
			region->hold_count++;
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			error = vmspace_exec_cache_fault(vm, region, page, required);
			if (error == EAGAIN)
				goto retry;
			return error;
		}

		/* A store into a shared page mapped without write needs the page's storage. */
		error = 0;
		if (!cow_object &&
		    required == HAL_SPACE_WRITE &&
		    (page->flags & VM_MAPPING_COW) != 0)
			error = shared_store_locked(vm, region, page, charged);

		/* Readies the page with nothing held and faults again. */
		if (error == EAGAIN) {
			object_offset = region->file_offset + (off_t)(page_address - region->start);
			vm_object_store_target_take(region->object, &target);
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			error = store_prepare(&target, object_offset);
			vm_object_store_target_release(&target);
			if (error == 0 || error == EAGAIN)
				goto retry;

			/* Reports why the page could not be made ready. */
			return error;
		}

		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		/* Reports a protection change the HAL refused. */
		if (error != 0)
			return error;

		/* Succeeded: the page allows the access. */
		return 0;
	}

	/* An existing private page is revived, copied, or simply mapped. */
	if (page != NULL) {
		fresh = NULL;
		backing_owner = 0;
		backing_pinned = 0;
		need_cow = 0;
		was_mapped = 0;
		old_unmapped = 0;
		map_pressure = 0;
		retry_fault = 0;

		if (page->private_page == NULL) {
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			return EFAULT;
		}

		region->hold_count++;

		page->flags |= VM_MAPPING_BUSY;
		reserved_backing = page->private_page;

		vm_private_page_ref(reserved_backing);

		reservation_generation = vm->generation;
		reservation_prot = region->prot;

		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		/*
		 * Holds the backing, by ownership or by a pin of this fault's
		 * own.
		 *
		 * Ownership waits for every pin to go, and a pin may belong to
		 * another process's system call blocked for as long as it
		 * likes (a read from a pipe nobody writes yet, a write to a
		 * socket waiting for its peer, which may be this very
		 * process).  While this fault waits it holds its region, so
		 * every unmap, protection change and fork of the address
		 * space would wait with it.  A pin keeps other owners,
		 * reclaim and swap away just as ownership does, and keeps the
		 * frame where it is, which is all that mapping the frame or
		 * copying it needs.  So a resident page that only pins hold
		 * is held by a pin.  Ownership is kept for a page nobody
		 * holds, because bringing a swapped-out page back needs it.
		 */
		error = vm_private_page_io_acquire_or_pin(reserved_backing,
							  &backing_pinned);
		if (error == 0 && !backing_pinned)
			backing_owner = 1;

		/* Waiting for another vmspace's owner may have changed this backing. */
		vm_metadata_enter();
		rwlock_wlock(&vm->lock);

		if (error == 0) {
			if (vmspace_find_region_locked(vm, address, 1) != region) {
				/* The region this reservation named is gone. */
				error = EAGAIN;
			} else if (vmspace_find_page(region, page_address) != page) {
				/* The region no longer holds this mapping. */
				error = EAGAIN;
			} else if (page->region != region) {
				/* The mapping now belongs to another region. */
				error = EAGAIN;
			} else if (page->address != page_address) {
				/* The mapping now covers another address. */
				error = EAGAIN;
			} else if (page->private_page != reserved_backing) {
				/* The mapping took a different backing. */
				error = EAGAIN;
			} else if (region->prot != reservation_prot) {
				/* The region's protection changed under the wait. */
				error = EAGAIN;
			} else if ((region->prot & required) == 0) {
				/* The region no longer permits this access. */
				error = EAGAIN;
			}
		}

		if (error == 0) {
			/* Full validation acknowledges unrelated generation changes. */
			reservation_generation = vm->generation;
			need_cow = required == HAL_SPACE_WRITE && (page->flags & VM_MAPPING_COW) != 0;
			was_mapped = (page->flags & VM_MAPPING_MAPPED) != 0;
		}

		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		/* Brings a swapped page back and prepares a COW copy. */
		if (error == 0 && backing_owner) {

			/* Samples the backing the copy will map, while it is still owned. */
			state_irq = spin_lock_irqsave(&reserved_backing->state_lock);
			swapped = (reserved_backing->flags & VM_PAGE_SWAPPED) != 0;
			spin_unlock_irqrestore(&reserved_backing->state_lock, state_irq);
			if (swapped)
				error = vm_private_page_in_owned(reserved_backing, page);
		}

		if (error == 0 && need_cow)
			error = vmspace_prepare_cow_copy(page, reserved_backing, &fresh);

		/*
		 * Samples what the mapping must still match when it is
		 * installed.  The owner holds the page busy; a pin holds it
		 * resident.
		 */
		held_flags = backing_owner ? VM_PAGE_BUSY | VM_PAGE_RESIDENT :
		    VM_PAGE_RESIDENT;
		if (error == 0) {
			state_irq = spin_lock_irqsave(&reserved_backing->state_lock);
			if ((reserved_backing->flags &
			    (VM_PAGE_BUSY | VM_PAGE_RESIDENT)) != held_flags) {
				error = EIO;
			} else {
				prepared_backing_generation =
				    reserved_backing->generation;
				prepared_physical = reserved_backing->pmem.paddr;
			}

			spin_unlock_irqrestore(&reserved_backing->state_lock,
			    state_irq);
		}

		/* A replacement needs a shootdown, performed with no VM lock held. */
		if (error == 0 && fresh != NULL && was_mapped) {
			if (hal_space_unmap(vm->space, (void *)page_address,
			    PAGE_SIZE) != HAL_OK)
				error = EIO;
			else
				old_unmapped = 1;
		}

		/* Revalidates everything and installs the mapping. */
		vm_metadata_enter();
		rwlock_wlock(&vm->lock);

		if (old_unmapped)
			page->flags &= ~VM_MAPPING_MAPPED;

		/*
		 * Refuses the mapping if the backing moved since it was sampled.
		 *
		 * The generation moves whenever anyone unpins or dirties the
		 * page, or takes or gives up ownership.  Under ownership nobody
		 * else can unpin or dirty it, so a change means the page was
		 * touched in a way this fault did not expect.  Under a pin,
		 * other holders of pins unpin and dirty the page all the time,
		 * and the frame can neither be freed, replaced nor swapped out,
		 * so the flags and the frame address say all there is to check.
		 * A change to the exclusion between pins and the other holds
		 * must bring this comparison back.
		 */
		if (error == 0) {
			state_irq = spin_lock_irqsave(&reserved_backing->state_lock);
			if ((reserved_backing->flags &
			    (VM_PAGE_BUSY | VM_PAGE_RESIDENT)) != held_flags ||
			    (backing_owner &&
			     reserved_backing->generation !=
			     prepared_backing_generation) ||
			    reserved_backing->pmem.paddr != prepared_physical)
				error = EAGAIN;
			spin_unlock_irqrestore(&reserved_backing->state_lock,
			    state_irq);
		}

		/* Refuses the mapping if anything the reservation named has changed. */
		if (error == 0 &&
		    (vm->generation != reservation_generation ||
		    vmspace_find_region_locked(vm, address, 1) != region ||
		    vmspace_find_page(region, page_address) != page ||
		    page->region != region ||
		    page->address != page_address ||
		    page->private_page != reserved_backing ||
		    region->prot != reservation_prot ||
		    (region->prot & required) == 0))
			error = EAGAIN;

		/* Installs the copy, giving up on map pressure so a reclaim can run. */
		if (error == 0 && fresh != NULL) {
			status = vm_space_map(vm->space, (void *)page_address,
			    fresh->pmem.paddr, PAGE_SIZE, region->prot, VM_PHYS_MAP_PAGES);
			if (status != HAL_OK) {
				error = map_error(status);
				if (error == ENOMEM)
					map_pressure = 1;
			} else {
				/* The mapping owns the creator reference. */
				vm_page_replace_private(page, fresh);
				fresh = NULL;
				page->flags &= ~VM_MAPPING_COW;
				page->flags |= VM_MAPPING_MAPPED;
			}
		} else if (error == 0 &&
		    (page->flags & VM_MAPPING_MAPPED) == 0) {
			status = vm_space_map(vm->space, (void *)page_address,
			    prepared_physical, PAGE_SIZE,
			    vm_page_effective_prot(page), VM_PHYS_MAP_PAGES);
			if (status != HAL_OK) {
				error = map_error(status);
				if (error == ENOMEM)
					map_pressure = 1;
			} else {
				page->flags |= VM_MAPPING_MAPPED;
			}
		}

		/* Map-table pressure reclaims a reserve and retries. */
		if (map_pressure) {
			rwlock_wunlock(&vm->lock);
			vm_metadata_leave();
			if (map_pressure_retries < VM_PAGE_MAP_RECLAIM_RETRIES &&
			    reclaim_page_map_reserve(page) != 0) {
				map_pressure_retries++;
				error = EAGAIN;
			}

			/* Retakes the locks and traps if the reservation did not survive. */
			vm_metadata_enter();
			rwlock_wlock(&vm->lock);
			if (vmspace_find_region_locked(vm, address, 1) != region ||
			    vmspace_find_page(region, page_address) != page ||
			    page->private_page != reserved_backing ||
			    (page->flags & VM_MAPPING_BUSY) == 0 ||
			    region->hold_count == 0)
				HAL_FATAL("VM map-pressure reservation lost");
		}

		/* Releases the reservation and the backing. */
		page->flags &= ~VM_MAPPING_BUSY;
		if (region->hold_count == 0)
			HAL_FATAL("VM fault region hold underflow");

		region->hold_count--;
		if (error == 0)
			vmspace_generation_advance_locked(vm);

		retry_fault = error == EAGAIN;
		vmspace_fault_wake_locked(vm);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		if (backing_owner)
			vm_private_page_io_release(reserved_backing);
		if (backing_pinned)
			vm_private_page_unpin(reserved_backing);

		vm_private_page_put(reserved_backing);

		if (fresh != NULL)
			vm_private_page_put(fresh);

		if (retry_fault)
			goto retry;

		return error;
	}

	/* Pin the region, then allocate a placeholder without holding the lock. */
	region->hold_count++;
	reservation_generation = vm->generation;

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	page = vm_page_alloc_metadata();
	if (page == NULL) {
		error = ENOMEM;
		goto release_region;
	}

	page->vm = vm;
	page->region = region;
	page->address = page_address;
	page->flags = VM_MAPPING_BUSY;

	/* Links the placeholder unless the page appeared meanwhile. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	if (vmspace_find_region_locked(vm, address, 1) != region ||
	    (region->prot & required) == 0) {
		error = EFAULT;
		goto unlink_locked;
	}

	/* Starts over when another fault published this page first. */
	if (vmspace_find_page(region, page_address) != NULL) {
		region->hold_count--;
		vmspace_fault_wake_locked(vm);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		vm_page_free_metadata(page);
		goto retry;
	}

	/* A generation change is allowed only after full region revalidation. */
	if (vm->generation != reservation_generation &&
	    vmspace_find_region_locked(vm, address, 1) != region) {
		error = EFAULT;
		goto unlink_locked;
	}

	/* Publishes the placeholder and samples what it is measured against. */
	vmspace_region_page_link(region, page);
	reservation_generation = vm->generation;
	new_reservation_prot = region->prot;

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* The driver has already materialized and retained every device page. */
	if (region->device != NULL) {
		/* Completes the held device mapping after all VM locks were released. */
		error = vmspace_device_fault(vm, region, page);
		if (error != 0)
			return error;

		/* Succeeded: the retained device page is now mapped with its original cache policy. */
		return 0;
	}

	/*
	 * A private region maps its object's page only where the page is all
	 * file data; a page the data ends in, or past it, is filled below.
	 */
	cow_object = 0;
	if ((region->flags & VM_REGION_PRIVATE_OBJECT) != 0 &&
	    page_address >= region->data_start &&
	    page_address - region->data_start + PAGE_SIZE <= region->data_size)
		cow_object = 1;

	/* A shared object page is mapped straight from the object cache. */
	if ((region->object != NULL &&
	    ((region->flags & VM_REGION_PRIVATE_OBJECT) == 0 || cow_object)) ||
	    region->snapshot != NULL) {
		snapshot_cached = region->snapshot != NULL || cow_object;
		if (sizeof(off_t) == 8)
			maximum_offset = (uint64_t)INT64_MAX;
		else
			maximum_offset = (uint64_t)INT32_MAX;

		/* Refuses an offset the file cannot address. */
		if (region->file_offset < 0 ||
		    (uint64_t)region->file_offset +
		    (uint64_t)(page_address - region->start) > maximum_offset) {
			error = EOVERFLOW;
			goto remove_placeholder;
		}

		/* Refuses an offset outside the snapshot this region maps. */
		object_offset = region->file_offset + (off_t)(page_address - region->start);
		if (region->snapshot != NULL) {
			if (object_offset < region->snapshot->offset ||
			    (uint64_t)(object_offset - region->snapshot->offset) >= region->snapshot->length) {
				error = EFAULT;
				goto remove_placeholder;
			}
		}

		/*
		 * A mapping that may store into the page, now or after a
		 * protection change, waits out its write-back; one that copies
		 * on write maps it read-only and needs not.
		 */
		may_store = !snapshot_cached &&
		    ((region->prot | region->max_prot) & HAL_SPACE_WRITE) != 0;

		/* Reads the page in through the object, or through the snapshot. */
		storable = 1;
		error = vm_object_fault(region->snapshot != NULL ?
					region->snapshot->input.read_object :
					region->object,
					object_offset,
					may_store,
					&storable,
					&object_page);
		if (error != 0)
			goto remove_placeholder;

		/*
		 * A page with no storage takes no store.  A store gives the page
		 * back, has the storage taken with nothing held and faults
		 * again; any other access maps the page marked, so that it stays
		 * without write also when a protection change adds write.
		 */
		if (may_store && !storable) {
			if (required == HAL_SPACE_WRITE) {
				reserve_store = 1;
				error = EAGAIN;
				goto remove_placeholder;
			}

			/* Marks the page any other access maps. */
			page->flags |= VM_MAPPING_COW;
		}

		/*
		 * A store is counted as dirty data before it is let through.
		 * Any other access maps the page marked while it is not
		 * counted, so that the first store faults.
		 */
		if (may_store && required == HAL_SPACE_WRITE) {
			store_note(object_page, charged);
		} else if (may_store) {
			store_faults = vm_object_page_store_faults(object_page);
			if (store_faults)
				page->flags |= VM_MAPPING_COW;
		}

		/*
		 * A snapshot keeps the page its offset is first mapped with,
		 * and maps that page every later time.
		 */
		if (region->snapshot != NULL) {
			error = file_exec_snapshot_keep(region->snapshot,
			    (size_t)(object_offset - region->snapshot->offset) / PAGE_SIZE,
			    object_page);
			if (error != 0)
				goto remove_placeholder;
		}

		/* A snapshot's or a private region's page is copied on its first write. */
		if (snapshot_cached)
			page->flags |= VM_MAPPING_COW;

		/* Maps the object page, read-only when it is copied on write. */
		page->object_page = object_page;
		map_attr = vm_mapping_prot(page, region->prot);
		map_attr = vm_object_page_map_attr(object_page, map_attr, &isync_stamp);
		status = vm_space_map(vm->space,
				      (void *)page_address,
				      object_page->pmem.paddr,
				      PAGE_SIZE,
				      map_attr, VM_PHYS_MAP_PAGES);
		mapped = status == HAL_OK;
		if (!mapped) {
			/*
			 * The fault hold keeps this cache page out of object
			 * reclaim, while the BUSY placeholder and region hold
			 * keep its VM metadata stable.  Reclaim other pages
			 * with no VM lock held, then retire the placeholder
			 * and retry the full transaction.  Only a lack of memory
			 * is worth another try.
			 */
			error = map_error(status);
			if (error == ENOMEM &&
			    map_pressure_retries < VM_PAGE_MAP_RECLAIM_RETRIES &&
			    reclaim_page_map_reserve(page) != 0) {
				map_pressure_retries++;
				error = EAGAIN;
			}

			goto remove_placeholder;
		}

		/* Notes an instruction stream the map brought in step with the page. */
		vm_object_page_map_done(object_page, map_attr, isync_stamp);

		page->flags |= VM_PAGE_RESIDENT | VM_MAPPING_MAPPED;

		vm_metadata_enter();
		rwlock_wlock(&vm->lock);

		if (vmspace_find_region_locked(vm, address, 1) != region ||
		    vmspace_find_page(region, page_address) != page)
			HAL_FATAL("lost VM fault reservation");

		vm_object_mapping_add(object_page, page);

		object_page = NULL;
		page->flags &= ~VM_MAPPING_BUSY;
		region->hold_count--;

		/* Maps the neighbours the object already holds, for a read. */
		if (required != HAL_SPACE_WRITE) {
			vmspace_fault_around_locked(vm, region, page_address,
			    snapshot_cached);
		}

		vmspace_generation_advance_locked(vm);
		vmspace_fault_wake_locked(vm);
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();

		if (required == HAL_SPACE_WRITE && snapshot_cached)
			goto retry;

		return 0;
	}

	/* A private page gets a new backing, a frame, and its contents. */
	page->private_page = vmspace_private_page_alloc();
	if (page->private_page == NULL) {
		error = ENOMEM;
		goto remove_placeholder;
	}

	vmspace_private_page_attach_new(page, page->private_page);
	reserved_backing = page->private_page;
	vm_private_page_ref(reserved_backing);
	private_io_hold = 1;

	error = vm_private_page_io_acquire(reserved_backing);
	if (error != 0)
		goto remove_placeholder;

	private_io_owned = 1;
	if (allocate_page_frame(page->private_page, page) != 0) {
		error = ENOMEM;
		goto remove_placeholder;
	}

	/* Fills the fresh page from the file, or with zeroes. */
	if (region->backing == VM_BACKING_FILE) {
		error = fill_file_page(region, page);
	} else {
		kern_memset((void *)hal_pmem_to_kernel(page->private_page->pmem.paddr), 0, PAGE_SIZE);
		error = 0;
	}

	/* Publishes the filled page as resident and samples what it became. */
	if (error == 0) {
		irq = spin_lock_irqsave(&page->private_page->state_lock);

		page->private_page->flags |= VM_PAGE_RESIDENT;

		/*
		 * A page a program may store into counts as written from the
		 * start.  Only its page table entry notes the store, and the
		 * entry may go while the page stays: with an unmap or a copy
		 * after a fork, with a protection change, or with a reclaim
		 * that could not write the page out.  A later reclaim would
		 * then drop the page as one that still matches the file.
		 */
		if ((new_reservation_prot & HAL_SPACE_WRITE) != 0)
			page->private_page->flags |= VM_PAGE_DIRTY;
		vm_reclaim_class_update_locked(page->private_page);

		page->private_page->generation++;
		if (page->private_page->generation == 0)
			page->private_page->generation++;

		prepared_backing_generation = page->private_page->generation;

		prepared_physical = page->private_page->pmem.paddr;

		spin_unlock_irqrestore(&page->private_page->state_lock, irq);
	}

	if (error != 0)
		goto remove_placeholder;

	/* Revalidates the reservation before mapping the frame. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	if (error == 0) {
		irq = spin_lock_irqsave(&reserved_backing->state_lock);

		if ((reserved_backing->flags & (VM_PAGE_BUSY | VM_PAGE_RESIDENT)) != (VM_PAGE_BUSY | VM_PAGE_RESIDENT) ||
		    reserved_backing->generation != prepared_backing_generation ||
		    reserved_backing->pmem.paddr != prepared_physical)
			error = EAGAIN;

		spin_unlock_irqrestore(&reserved_backing->state_lock, irq);
	}

	if (error != 0)
		goto unlink_locked;

	/* Refuses the mapping if anything the reservation named has changed. */
	if (vm->generation != reservation_generation ||
	    vmspace_find_region_locked(vm, address, 1) != region ||
	    vmspace_find_page(region, page_address) != page ||
	    page->region != region ||
	    page->address != page_address ||
	    page->private_page != reserved_backing ||
	    region->prot != new_reservation_prot ||
	    (region->prot & required) == 0) {
		error = EAGAIN;
		goto unlink_locked;
	}

	status = vm_space_map(vm->space, (void *)page_address,
	    prepared_physical, PAGE_SIZE, region->prot, VM_PHYS_MAP_PAGES);
	if (status != HAL_OK) {
		/*
		 * The frame allocator already retries after reclaim, but the
		 * HAL can need another physical page for a new page-table
		 * level.  Drop the VM locks before reclaim, retire this
		 * incomplete fault reservation, and retry the complete
		 * transaction.  Releasing the prepared frame during rollback
		 * leaves both it and the reclaimed frame available to a HAL
		 * which needs separate allocation metadata and table storage.
		 */
		rwlock_wunlock(&vm->lock);
		vm_metadata_leave();
		error = map_error(status);
		if (error == ENOMEM &&
		    map_pressure_retries < VM_PAGE_MAP_RECLAIM_RETRIES &&
		    reclaim_page_map_reserve(page) != 0) {
			map_pressure_retries++;
			error = EAGAIN;
		}

		goto remove_placeholder;
	}

	/* Publishes the mapped page and releases the backing. */
	mapped = 1;
	page->flags |= VM_MAPPING_MAPPED;
	vm_page_track(page);

	page->flags &= ~VM_MAPPING_BUSY;
	region->hold_count--;

	vmspace_generation_advance_locked(vm);
	vmspace_fault_wake_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	vm_private_page_io_release(reserved_backing);
	private_io_owned = 0;
	vm_private_page_put(reserved_backing);
	private_io_hold = 0;

	return 0;

remove_placeholder:
	/* Undoes a partial mapping and drops an object fault hold. */
	if (mapped)
		(void)hal_space_unmap(vm->space, (void *)page_address, PAGE_SIZE);

	if (object_page != NULL) {
		vm_object_fault_release(object_page);
		object_page = NULL;
	}

	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

unlink_locked:
	/* Unlinks the placeholder, if it was published, and releases the region hold. */
	linked = vmspace_region_page_linked(region, page);
	if (linked)
		vmspace_region_page_unlink(region, page);

	/* Takes what a store's reservation needs while the held region shows its object. */
	if (reserve_store)
		vm_object_store_target_take(region->object, &target);

	if (region->hold_count == 0)
		HAL_FATAL("VM fault region hold underflow");
	region->hold_count--;

	vmspace_fault_wake_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	if (page->private_page != NULL)
		vm_page_untrack(page);

	if (private_io_owned) {
		vm_private_page_io_release(reserved_backing);
		private_io_owned = 0;
	}

	if (private_io_hold) {
		vm_private_page_put(reserved_backing);
		private_io_hold = 0;
	}

	vm_page_free_metadata(page);

	/* Has the storage of a store taken, with nothing held, and faults again. */
	if (reserve_store) {
		reserve_store = 0;
		error = store_prepare(&target, object_offset);
		vm_object_store_target_release(&target);
		if (error == 0)
			goto retry;
	}

	if (error == EAGAIN)
		goto retry;

	return error;

release_region:
	/* Releases the region hold this fault took and wakes the waiters. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	if (region->hold_count == 0)
		HAL_FATAL("VM fault region hold underflow");
	region->hold_count--;

	vmspace_fault_wake_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Gets the page of a shared file mapping ready to be stored into: waits out
 * a write-back of it, and has the file system hold storage for it.  The
 * caller holds the target's references and nothing else: no VM lock, no
 * region hold, no busy mapping and no page hold.  The fault is made again
 * after it.
 */
static int
store_prepare(
	const struct vm_object_store_target *target,
	off_t offset)
{
	struct vm_object_page *object_page;
	int storable;
	int error;

	/* Faults the page in as a store does, which waits out what holds it, and lets it go. */
	storable = 1;
	error = vm_object_fault(target->object, offset, 1, &storable, &object_page);
	if (error != 0)
		return error;

	/* Gives the hold back before anything that waits for holds to go. */
	vm_object_fault_release(object_page);

	/* A page that has its storage needs nothing more. */
	if (storable)
		return 0;

	/* Has the file system take the storage under the page. */
	error = vm_object_store_reserve(target, offset);
	if (error != 0)
		return error;

	/* Succeeded: the next fault may let the store through. */
	return 0;
}

/*
 * Counts a store into an object page, which the caller holds or keeps with
 * the VM metadata lock, and names the budget when this fault charged one.
 * An earlier attempt's charge stays named, since the page keeps it.
 */
static void
store_note(
	struct vm_object_page *page,
	struct writeback_budget **charged)
{
	struct writeback_budget *budget;

	/* Charges the page unless its last store is still counted. */
	budget = vm_object_store_note(page);
	if (budget != NULL)
		*charged = budget;
}

/*
 * Lets a present page of a shared mapping take stores.  The caller holds the
 * VM locks.  Reports 0 when it does now, EFAULT when the HAL refused, or
 * EAGAIN when the page has to be made ready first (store_prepare()).
 */
static int
shared_store_locked(
	struct vmspace *vm,
	struct vm_region *region,
	struct vm_page *page,
	struct writeback_budget **charged)
{
	int storable;
	int busy;
	int status;

	/* A page with no translation has none to change. */
	if ((page->flags & VM_MAPPING_MAPPED) == 0)
		return 0;

	/* Leaves a page a write-back holds, or one with no storage, to be made ready. */
	storable = vm_object_page_storable(page->object_page, &busy);
	if (busy || !storable)
		return EAGAIN;

	/* Counts the page as dirty before a store can reach it. */
	store_note(page->object_page, charged);

	/* Lets the entry take stores; the mark stays when the HAL refuses. */
	status = hal_space_prot(vm->space, (void *)page->address, PAGE_SIZE, region->prot);
	if (status != HAL_OK)
		return EFAULT;

	/* Takes the mark off: a store no longer faults first. */
	page->flags &= ~VM_MAPPING_COW;
	vmspace_generation_advance_locked(vm);

	/* Succeeded: the page takes stores. */
	return 0;
}

/*
 * Turns a failure of vm_space_map() into an errno: only a lack of memory is
 * worth waiting and trying again, and anything else is a mistake that a wait
 * would hide.
 */
static int
map_error(
	int status)
{
	/* Names a lack of memory as such. */
	if (status == HAL_ERR_NOMEM)
		return ENOMEM;

	/* Succeeded in naming the failure: the access cannot be served. */
	return EFAULT;
}

/*
 * Reclaims a small reserve of private pages for page-table growth.
 *
 * Reports the pages taken, nonzero when the fault should try again.  It does
 * not wait, since the fault holds its mapping: with nothing to take, the
 * fault reports the shortage and the outermost caller waits.  The callers
 * bound the retries.
 */
static unsigned
reclaim_page_map_reserve(
	struct vm_page *avoid)
{
	unsigned reclaimed;

	/*
	 * A page-table miss can require more than the one page returned by
	 * a normal frame-allocation retry.  In particular, once the fixed
	 * kernel heap is full, the i386 HAL needs one page-backed descriptor
	 * and one PTE page at a new PDE boundary.  Reclaim a small bounded
	 * reserve while the fault's own mapping is BUSY, then retry the
	 * complete fault transaction.
	 */
	for (reclaimed = 0; reclaimed < VM_PAGE_MAP_RESERVE_PAGES; reclaimed++) {
		if (vm_reclaim_private_one(avoid) != 0)
			break;
	}

	/* Reports the reserve taken. */
	return reclaimed;
}

/* Allocates a frame for a private backing, reclaiming private pages while it can. */
static int
allocate_page_frame(
	struct vm_private_page *backing,
	struct vm_page *avoid)
{
	int error;

	/* Takes a frame, reclaiming while it can; a shortage is the fault's to report. */
	error = vm_reclaim_frame(&backing->pmem, avoid);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Fills a private page from the region's file, zeroing the rest. */
static int
fill_file_page(
	struct vm_region *region,
	struct vm_page *page)
{
	uintptr_t page_end;
	uintptr_t data_end;
	uintptr_t read_start;
	uintptr_t read_end;
	uint64_t offset_max;
	size_t length;
	size_t done;
	off_t offset;
	ssize_t count;
	uint8_t *frame;

	/* Intersects the page with the region's data range. */
	page_end = page->address + PAGE_SIZE;
	data_end = region->data_start + region->data_size;
	if (page->address > region->data_start)
		read_start = page->address;
	else
		read_start = region->data_start;
	if (page_end < data_end)
		read_end = page_end;
	else
		read_end = data_end;

	/* A page outside the data is zero only for an ELF zero tail. */
	frame = (uint8_t *)hal_pmem_to_kernel(page->private_page->pmem.paddr);
	if (read_start >= read_end) {
		kern_memset(frame, 0, PAGE_SIZE);
		if ((region->flags & VM_REGION_ELF_ZERO_TAIL) != 0)
			return 0;
		return ENXIO;
	}

	/* Zeroes only the bytes before and after the data the read will fill. */
	kern_memset(frame, 0, read_start - page->address);
	kern_memset(frame + (read_end - page->address), 0, page_end - read_end);

	/* Reads the overlapping bytes at their file offset. */
	length = read_end - read_start;
	if (sizeof(off_t) == sizeof(int64_t))
		offset_max = (uint64_t)INT64_MAX;
	else
		offset_max = (uint64_t)INT32_MAX;

	if (region->file_offset < 0 ||
	    (uint64_t)(read_start - region->data_start) >
	    offset_max - (uint64_t)region->file_offset) {
		kern_memset(frame, 0, PAGE_SIZE);
		return EOVERFLOW;
	}

	offset = region->file_offset +
		(off_t)(read_start - region->data_start);

	/*
	 * Reads the data into the middle of the page.  Under memory pressure a
	 * read may come back short, and the rest is read for.
	 */
	done = 0;
	count = 0;
	while (done < length) {
		count = file_pread(region->file,
				   frame + (read_start - page->address) + done,
				   length - done,
				   offset + (off_t)done);
		if (count <= 0)
			break;
		done += (size_t)count;
	}
	if (done == length)
		return 0;

	/*
	 * A failed read leaves a zero page.  A lack of memory is reported as
	 * such, so that the fault is made again; everything else is a device
	 * error.
	 */
	kern_memset(frame, 0, PAGE_SIZE);
	if (count == -(ssize_t)ENOMEM)
		return ENOMEM;

	/* Succeeded in naming the failure: the data could not be read. */
	return EIO;
}

/* Caller reserved BUSY page/region ownership and released both VM locks. */
static int
vmspace_exec_cache_fault(
	struct vmspace *vm,
	struct vm_region *region,
	struct vm_page *page,
	uint32_t required)
{
	struct vm_object_page *source;
	struct vm_private_page *fresh;
	uintptr_t address;
	uint32_t prot;
	uint32_t readonly;
	uint32_t map_attr;
	unsigned isync_stamp;
	unsigned long irq;
	int status;
	int error, writing, unmapped;
	int pinned;
	int waiting;
	int pin_error;

	/* The region's snapshot pins the immutable source during allocation and copy. */
	source = page->object_page;
	address = page->address;
	prot = region->prot;
	writing = required == HAL_SPACE_WRITE;
	fresh = NULL;
	error = 0;
	unmapped = 0;
	waiting = 0;
	if (writing) {
		fresh = vmspace_private_page_alloc();
		if (fresh == NULL)
			error = ENOMEM;
		if (error == 0)
			error = allocate_page_frame(fresh, page);
		if (error == 0) {
			irq = spin_lock_irqsave(&fresh->state_lock);

			/*
			 * The copy of a snapshot page is written to by the fault
			 * that makes it, so it starts dirty.
			 */
			fresh->flags = VM_PAGE_RESIDENT | VM_PAGE_DIRTY;
			vm_reclaim_class_update_locked(fresh);
			fresh->generation++;
			if (fresh->generation == 0)
				fresh->generation++;
			spin_unlock_irqrestore(&fresh->state_lock, irq);

			/*
			 * A snapshot pins its pages; a private region's page is
			 * only mapped, so it is pinned for the copy.
			 */
			pinned = 0;
			if (region->snapshot == NULL) {
				error = vm_object_page_pin(source);
				if (error == 0)
					pinned = 1;
			}

			/*
			 * Copies the page into the private one.  A sync that owns
			 * the page may be revoking its mappings, and waits for this
			 * reserved one (BUG-082): the reservation is given up
			 * first, and the page is waited out with a pin of its own.
			 */
			if (error == 0)
				error = vm_object_page_pin_read_nowait(source, 0, hal_pmem_to_kernel(fresh->pmem.paddr), PAGE_SIZE);
			if (error == EBUSY) {
				pin_error = vm_object_page_pin(source);
				if (pin_error == 0)
					waiting = 1;
				error = EAGAIN;
			}
			if (pinned)
				vm_object_page_unpin(source);
			if (error == 0)
				vm_private_page_mark_dirty(fresh);
		}
	}

	/* Replaces a PTE only after the complete private copy is ready. */
	if (error == 0 && writing && (page->flags & VM_MAPPING_MAPPED) != 0) {
		if (hal_space_unmap(vm->space, (void *)address, PAGE_SIZE) != HAL_OK)
			error = EIO;
		else
			unmapped = 1;
	}

	/* Revalidates everything and installs the mapping. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	if ((page->flags & VM_MAPPING_BUSY) == 0 || region->hold_count == 0)
		HAL_FATAL("exec cache fault lost reservation");

	if (unmapped)
		page->flags &= ~VM_MAPPING_MAPPED;

	if (error == 0 && (vmspace_find_region_locked(vm, address, 1) != region ||
	    vmspace_find_page(region, address) != page || page->object_page != source ||
	    (region->snapshot == NULL && (region->flags & VM_REGION_PRIVATE_OBJECT) == 0) ||
	    region->prot != prot || (prot & required) == 0))
		error = EAGAIN;

	/*
	 * Maps the private copy for a write, or the object page read-only,
	 * telling the HAL when the object page's instruction stream is in
	 * step already.
	 */
	if (error == 0 && writing) {
		status = vm_space_map(vm->space, (void *)address,
		    fresh->pmem.paddr, PAGE_SIZE, prot, VM_PHYS_MAP_PAGES);
		if (status != HAL_OK)
			error = map_error(status);
	} else if (error == 0) {
		readonly = vm_prot_without_store(prot);
		map_attr = vm_object_page_map_attr(source, readonly, &isync_stamp);
		status = vm_space_map(vm->space, (void *)address,
		    source->pmem.paddr, PAGE_SIZE, map_attr, VM_PHYS_MAP_PAGES);
		if (status != HAL_OK)
			error = map_error(status);
		else
			vm_object_page_map_done(source, map_attr, isync_stamp);
	}

	/* Publishes the mapping, taking a private copy when this was a write. */
	if (error == 0) {
		if (writing) {
			vm_object_mapping_remove(source, page);
			page->object_page = NULL;
			page->object_next = NULL;
			vmspace_private_page_attach_new(page, fresh);
			fresh = NULL;
			vm_page_track(page);
			page->flags &= ~VM_MAPPING_COW;
		}

		page->flags |= VM_MAPPING_MAPPED;
		vmspace_generation_advance_locked(vm);
	}

	/* Releases the reservation and wakes the faults that waited. */
	page->flags &= ~VM_MAPPING_BUSY;
	region->hold_count--;
	vmspace_fault_wake_locked(vm);

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	if (fresh != NULL)
		vm_private_page_put(fresh);

	/* Waits out the write-back with no reservation held, then retries. */
	if (waiting) {
		(void)vm_object_page_pin_wait(source);
		vm_object_page_unpin(source);
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Maps the neighbours of a faulted object page that the object already
 * caches; the caller holds the VM locks.
 *
 * A process that touches one page of a file mapping touches its
 * neighbours soon after, and each would otherwise take a fault of its own.
 * The window is the aligned group of VM_FAULT_AROUND_PAGES around the
 * fault, cut to the region and to what the region maps from its object.
 * Only pages that are cached and idle are mapped, read-only when the region
 * copies on write; nothing is read and nothing waits, so a neighbour that is
 * not ready simply takes its own fault later.
 *
 * A shared writable region is left alone: whether a page of it may take
 * stores, and the storage a store needs, are settled by the page's own
 * fault, so no neighbour is mapped ahead.
 *
 * The window is aligned and mapped as one run, so on a HAL with leaf tables
 * the tables its maps may take are claimed once for the whole window, at its
 * first map.
 */
static void
vmspace_fault_around_locked(
	struct vmspace *vm,
	struct vm_region *region,
	uintptr_t address,
	int copy_on_write)
{
	uintptr_t first;
	uintptr_t last;
	uintptr_t window;
	uintptr_t data_end;
	uintptr_t current;
	struct vm_space_map_run run;
	uint32_t prot;
	int mapped;

	/* Leaves a shared writable region and an inaccessible one alone. */
	prot = region->prot;
	if (!copy_on_write && (prot & HAL_SPACE_WRITE) != 0)
		return;
	if (copy_on_write)
		prot = vm_prot_without_store(prot);
	if ((prot & (HAL_SPACE_READ | HAL_SPACE_EXEC)) == 0)
		return;

	/* Takes the aligned window around the fault, cut to the region. */
	window = (uintptr_t)VM_FAULT_AROUND_PAGES * PAGE_SIZE;
	first = address & ~(window - 1U);
	last = first + window;
	if (first < region->start)
		first = region->start;
	if (last > region->start + region->size)
		last = region->start + region->size;

	/* A private region maps from its object only whole pages of file data. */
	if ((region->flags & VM_REGION_PRIVATE_OBJECT) != 0) {
		data_end = region->data_start +
		    (region->data_size & ~(size_t)(PAGE_SIZE - 1U));
		if (first < region->data_start)
			first = region->data_start;
		if (last > data_end)
			last = data_end;
	}

	/* Maps each neighbour until one cannot be mapped, under one claim. */
	vm_space_map_run_begin(&run, VM_PHYS_MAP_PAGES);
	for (current = first; current < last; current += PAGE_SIZE) {
		if (current == address)
			continue;
		mapped = vmspace_fault_around_page_locked(vm, region, current,
		    prot, copy_on_write, &run);
		if (mapped < 0)
			break;
	}

	/* Ends the claim of the window. */
	vm_space_map_run_end(&run);
}

/*
 * Maps one neighbour for fault-around; the caller holds the VM locks and
 * the run that claims the tables of the window.
 *
 * Reports 1 for a page mapped, 0 for one skipped, and -1 when metadata
 * or page-table memory ran out, which ends the window.
 */
static int
vmspace_fault_around_page_locked(
	struct vmspace *vm,
	struct vm_region *region,
	uintptr_t address,
	uint32_t prot,
	int copy_on_write,
	struct vm_space_map_run *run)
{
	struct vm_object_page *object_page;
	struct vm_object *object;
	struct vm_page *page;
	off_t offset;
	size_t index;
	uint32_t map_attr;
	unsigned isync_stamp;
	int store;
	int storable;
	int store_faults;
	int error;

	/* Skips an address that already has a mapping of its own. */
	page = vmspace_find_page(region, address);
	if (page != NULL)
		return 0;

	/* Names the object offset of the address. */
	offset = region->file_offset + (off_t)(address - region->start);
	if (offset < 0)
		return 0;

	/* A snapshot maps only the pages it keeps, from its read object. */
	index = 0;
	if (region->snapshot != NULL) {
		if (offset < region->snapshot->offset ||
		    (uint64_t)(offset - region->snapshot->offset) >=
		    region->snapshot->length)
			return 0;
		index = (size_t)(offset - region->snapshot->offset) / PAGE_SIZE;
		object = region->snapshot->input.read_object;
	} else {
		object = region->object;
	}

	/* Skips a region with no object to map from. */
	if (object == NULL)
		return 0;

	/*
	 * Holds the cached page, or leaves the address to its own fault.  A
	 * page under write-back is left too when a protection change could
	 * make the mapping store into it.
	 */
	object_page = NULL;
	store = !copy_on_write &&
	    ((region->prot | region->max_prot) & HAL_SPACE_WRITE) != 0;
	storable = 1;
	error = vm_object_fault_resident(object, offset, store, &storable, &object_page);
	if (error != 0)
		return 0;
	if (region->snapshot != NULL) {
		error = file_exec_snapshot_keep(region->snapshot, index,
		    object_page);
		if (error != 0) {
			vm_object_fault_release(object_page);
			return 0;
		}
	}

	/* Builds the mapping descriptor. */
	page = vm_page_alloc_metadata();
	if (page == NULL) {
		vm_object_fault_release(object_page);
		return -1;
	}

	/* Names the region, address and object page the descriptor maps. */
	page->vm = vm;
	page->region = region;
	page->address = address;
	page->object_page = object_page;
	page->flags = VM_PAGE_RESIDENT;
	if (copy_on_write)
		page->flags |= VM_MAPPING_COW;

	/* A page with no storage takes no store before its own fault has the storage taken. */
	if (store && !storable)
		page->flags |= VM_MAPPING_COW;

	/* Neither does one whose first store has to be counted. */
	if (store) {
		store_faults = vm_object_page_store_faults(object_page);
		if (store_faults)
			page->flags |= VM_MAPPING_COW;
	}

	/* Installs the translation, with the hint where the page has it. */
	map_attr = vm_object_page_map_attr(object_page, prot, &isync_stamp);
	error = vm_space_map_run_page(run, vm->space, (void *)address,
	    object_page->pmem.paddr, PAGE_SIZE, map_attr);
	if (error != HAL_OK) {
		vm_page_free_metadata(page);
		vm_object_fault_release(object_page);
		return -1;
	}

	/* Notes an instruction stream the map brought in step with the page. */
	vm_object_page_map_done(object_page, map_attr, isync_stamp);

	/* Records the translation. */
	page->flags |= VM_MAPPING_MAPPED;

	/* Publishes the mapping in the region and in the page's reverse map. */
	vmspace_region_page_link(region, page);
	vm_object_mapping_add(object_page, page);

	/* Reports the page mapped. */
	return 1;
}
