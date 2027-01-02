/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Process virtual-memory ownership and demand paging.
 *
 * A vmspace owns a sorted list of regions, each backed by anonymous
 * memory, a file, or a shared VM object.  Pages are materialized on
 * demand by vmspace_fault(), which pins the region and marks the page
 * BUSY so that unmap, protect, fork, and the reclaimer wait rather than
 * race the HAL mapping.  Per-page metadata lives in slab pages so that
 * the fault path never depends on the general kernel heap.
 */

#include "kern/vmspace.h"
#include "kern/vm-device.h"
#include "kern/file.h"
#include "kern/kmem.h"
#include "kern/lock.h"
#include "kern/page.h"
#include "kern/sched.h"
#include "kern/swap.h"
#include "kern/sysv-ipc.h"
#include "kern/vm-commit.h"
#include "kern/vm-lock.h"
#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include <uapi/errno.h>
#include <uapi/mman.h>
#include <kern/kcrt.h>
#include "kern/clock.h"
#include "kern/vm-phys-hal.h"
#include "vmspace-internal.h"

/*
 * The address space the kernel itself runs in.
 *
 * It is statically constructed with a reference that is never dropped, so
 * that early code can map before any allocator is up.
 */
struct vmspace kernel_vmspace = {
	.space = HAL_SPACE_SYS,
	.refs = { 1 },
};

/*
 * Guards the reap queue and the reaper callback below.
 */
static struct spinlock vmspace_reap_lock;

/*
 * The head of the queue of address spaces waiting to be torn down.
 *
 * A final reference is dropped from scheduler context, which may not sleep,
 * so the address space is queued here and the reaper finishes it.
 */
static struct vmspace *vmspace_reap_head;

/*
 * The tail of that queue, so an enqueue is a constant-time append.
 */
static struct vmspace *vmspace_reap_tail;

/*
 * The address layout this platform gives every user address space.
 *
 * It is filled once, on the first call that needs it, and read without a
 * lock afterwards.
 */
struct vm_layout vm_layout;

/*
 * Whether the layout above has been filled.
 */
static int vm_layout_initialized;

/*
 * How many user address spaces exist.
 *
 * It is raised when one is created and lowered when one is finally reaped,
 * so a shutdown can wait for it to fall to zero.
 */
static atomic_uint_t vmspace_live;

/*
 * The argument handed back to the reaper callback.
 *
 * It is published under the reap lock together with the callback itself, so
 * a queue item that predates registration still reaches the right reaper.
 */
static void *vmspace_reap_notify_argument;

static void (*vmspace_reap_notify)(void *);

/*
 * Where the teardown of address spaces is, for the report of a wait that goes
 * long.  The teardown may close a device a region mapped, which can take a
 * long time; these say how many teardowns are inside the call, and what the
 * last one to move on was doing (its stage and the start of its region).
 * They are written without a lock and read without one: with more than one
 * teardown at a time they show only the latest step.
 */
static atomic_uint_t vmspace_destroy_active;
static atomic_uint_t vmspace_destroy_stage;
static volatile uint64_t vmspace_destroy_region_start;

static void
vmspace_destroy_step(
	unsigned stage,
	const struct vm_region *region)
{
	atomic_store_release(&vmspace_destroy_stage, stage);
	atomic_u64_store_release(&vmspace_destroy_region_start,
	    region != NULL ? (uint64_t)region->start : 0U);
}
static void vmspace_destroy(struct vmspace *vm);
/*
 * Initializes the user address layout and the metadata allocators once.
 */
void
vmspace_layout_init(
	void)
{
	uintptr_t minimum;
	uintptr_t limit;

	if (vm_layout_initialized)
		return;

	/* Initializes the slab and reaper locks. */
	spin_init(&vm_page_slab_lock, LOCK_RANK_VM_OBJECT, "VM page metadata");
	spin_init(&vm_private_page_slab_lock, LOCK_RANK_VM_OBJECT, "VM private metadata");
	spin_init(&vmspace_reap_lock, LOCK_RANK_VMSPACE, "VM space reaper");

	/* Starts every slab list, reap queue and reaper hook out empty. */
	vm_page_slabs = NULL;
	vm_private_page_slabs = NULL;
	vmspace_reap_head = NULL;
	vmspace_reap_tail = NULL;
	vmspace_reap_notify = NULL;
	vmspace_reap_notify_argument = NULL;
	vm_metadata_init();

	/* Takes the user range from the HAL and derives the fixed layout. */
	hal_space_get_user_range(&minimum, &limit);
	if (minimum < PAGE_SIZE ||
	    (minimum & (PAGE_SIZE - 1U)) != 0 ||
	    limit <= minimum ||
	    (limit & (PAGE_SIZE - 1U)) != 0)
		HAL_FATAL("invalid HAL user address range");

	vm_layout.user_minimum = minimum;
	vm_layout.user_limit = limit;

	/* Places the break and the mmap area where this ABI expects them. */
#ifdef KERN_USER_ABI_LP64
	vm_layout.brk_limit = 0x0000000100000000ULL;
	vm_layout.mmap_base = 0x0000000100000000ULL;
#else
	vm_layout.brk_limit = 0x10000000U;
	vm_layout.mmap_base = 0x10000000U;
#endif

	/*
	 * A user range that starts at or above that place (the 32-bit
	 * PowerPC's starts at 1 GiB, above the kernel's RAM) keeps the same
	 * layout from its own start.
	 */
	if (minimum >= vm_layout.brk_limit) {
		vm_layout.brk_limit += minimum;
		vm_layout.mmap_base += minimum;
	}

	if (vm_layout.brk_limit >= limit ||
	    vm_layout.mmap_base >= limit ||
	    limit - minimum <= PAGE_SIZE)
		HAL_FATAL("user address range too small");

	vm_layout.stack_top = limit - PAGE_SIZE;
	vm_layout_initialized = 1;
}

/*
 * Creates an empty vmspace with a fresh HAL address space.
 */
struct vmspace *
vmspace_create(
	void)
{
	struct vmspace *vm;

	/* Allocates the address space record and the layout it uses. */
	vm = kern_calloc(1, sizeof(*vm));
	vmspace_layout_init();
	if (vm == NULL)
		return NULL;

	/* Asks the HAL for the hardware address space. */
	vm->space = vm_space_create();
	if (vm->space == NULL) {
		kern_free(vm);
		return NULL;
	}

	/* Starts with one reference and the maximum limits. */
	refcount_init(&vm->refs, 1);
	(void)rwlock_init(&vm->lock, LOCK_RANK_VMSPACE, "VM space");
	waitq_init(&vm->fault_waitq, "VM fault");

	vm->generation = 1;
	vm->address_limit = vmspace_address_cap();
	vm->data_limit = vm->address_limit;
	vm->stack_limit = vm->address_limit;
	vm->lock_limit = UINT64_MAX;
	(void)atomic_fetch_add_relaxed(&vmspace_live, 1U);

	return vm;
}

/*
 * Takes a reference on a vmspace unless it is already being destroyed.
 */
int
vmspace_tryref(
	struct vmspace *vm)
{
	int acquired;

	if (vm == NULL)
		return 0;

	acquired = refcount_tryget(&vm->refs);

	return acquired;
}

/*
 * Takes a reference on a vmspace.
 */
void
vmspace_ref(
	struct vmspace *vm)
{
	if (vm != NULL)
		refcount_get(&vm->refs);
}

/*
 * Drops a reference on a vmspace, destroying it with the last one.
 */
void
vmspace_put(
	struct vmspace *vm)
{
	if (vm == NULL || vm == &kernel_vmspace)
		return;
	if (refcount_put(&vm->refs))
		vmspace_destroy(vm);
}

/*
 * Drops a reference on a vmspace from a non-sleeping context, handing a
 * final reference to the reaper.
 */
void
vmspace_put_deferred(
	struct vmspace *vm)
{
	void *notify_argument;
	unsigned long irq;
	void (*notify)(void *);

	if (vm == NULL || vm == &kernel_vmspace)
		return;
	if (!refcount_put(&vm->refs))
		return;

	/*
	 * Scheduler retirement is non-sleeping.  Transfer final ownership
	 * to the process reaper instead of entering VFS/object teardown
	 * here.
	 */
	vm->reap_next = NULL;
	irq = spin_lock_irqsave(&vmspace_reap_lock);

	if (vmspace_reap_tail != NULL)
		vmspace_reap_tail->reap_next = vm;
	else
		vmspace_reap_head = vm;
	vmspace_reap_tail = vm;
	notify = vmspace_reap_notify;
	notify_argument = vmspace_reap_notify_argument;

	spin_unlock_irqrestore(&vmspace_reap_lock, irq);

	/*
	 * Enqueue owns the wakeup.  The callback is deliberately invoked
	 * after dropping the queue lock and must only retain a scheduler
	 * notification; final puts can arrive while higher-ranked
	 * VM/reclaim locks are held.
	 */
	if (notify != NULL)
		notify(notify_argument);
}

/*
 * Registers the function that runs once the space has been destroyed.
 */
void
vmspace_set_teardown_hook(
	struct vmspace *vm,
	void (*hook)(void *),
	void *argument)
{
	if (vm == NULL || vm == &kernel_vmspace)
		return;

	/* The caller's own reference keeps the space from being destroyed meanwhile. */
	vm->teardown_hook = hook;
	vm->teardown_argument = argument;
}

/*
 * Sets the most bytes of the space that may be locked in memory.
 */
int
vmspace_set_lock_limit(
	struct vmspace *vm,
	uint64_t limit)
{
	/* Refuses a missing space and the kernel's. */
	if (vm == NULL || vm == &kernel_vmspace)
		return EINVAL;

	/* Publishes the limit under the locks that guard it. */
	vm_metadata_enter();
	rwlock_wlock(&vm->lock);

	vm->lock_limit = limit;

	rwlock_wunlock(&vm->lock);
	vm_metadata_leave();

	/* Succeeded: the limit holds for the next lock. */
	return 0;
}

/*
 * Counts a vfork child that runs on this space.
 */
void
vmspace_borrow_begin(
	struct vmspace *vm)
{
	if (vm == NULL || vm == &kernel_vmspace)
		return;
	(void)atomic_fetch_add_relaxed(&vm->borrowers, 1U);
}

/*
 * Ends the count of a vfork child that no longer runs on this space.
 */
void
vmspace_borrow_end(
	struct vmspace *vm)
{
	unsigned before;

	if (vm == NULL || vm == &kernel_vmspace)
		return;
	before = atomic_fetch_add_relaxed(&vm->borrowers, (unsigned)-1);

	/* An end without a begin would make every later count read as lent. */
	HAL_ASSERT(before != 0U);
}

/*
 * Reports whether a vfork child still runs on this space.
 */
int
vmspace_is_borrowed(
	struct vmspace *vm)
{
	if (vm == NULL || vm == &kernel_vmspace)
		return 0;
	return atomic_load_acquire(&vm->borrowers) != 0U;
}

/*
 * Installs the callback that wakes the reaper when a vmspace is queued.
 */
void
vmspace_set_reaper_notify(
	void (*notify)(void *),
	void *argument)
{
	int pending;
	unsigned long irq;

	/* Publishes the callback and notes whether work already waits. */
	vmspace_layout_init();

	irq = spin_lock_irqsave(&vmspace_reap_lock);

	vmspace_reap_notify = notify;
	vmspace_reap_notify_argument = argument;
	pending = vmspace_reap_head != NULL;

	spin_unlock_irqrestore(&vmspace_reap_lock, irq);

	/*
	 * A queue item may predate registration.  Publish the retained wake
	 * only after the callback and argument have been installed
	 * atomically.
	 */
	if (pending && notify != NULL)
		notify(argument);
}

/*
 * Takes the first queued address space off the queue, or NULL.
 */
static struct vmspace *
vmspace_reap_take_first(
	void)
{
	struct vmspace *vm;
	unsigned long irq;

	irq = spin_lock_irqsave(&vmspace_reap_lock);

	vm = vmspace_reap_head;
	if (vm != NULL) {
		vmspace_reap_head = vm->reap_next;
		if (vmspace_reap_head == NULL)
			vmspace_reap_tail = NULL;
		vm->reap_next = NULL;
	}

	spin_unlock_irqrestore(&vmspace_reap_lock, irq);

	return vm;
}

/*
 * Destroys every vmspace queued for the reaper and counts them.
 *
 * It takes one space off the queue at a time, so a wait that wants its own
 * child's space finds it queued until this reaches it, and does not wait for
 * the destruction of the spaces taken before it.
 */
unsigned
vmspace_reap_pending(
	void)
{
	struct vmspace *vm;
	unsigned count;

	count = 0;

	/* Destroys each queued address space outside the queue lock. */
	for (;;) {
		vm = vmspace_reap_take_first();
		if (vm == NULL)
			break;
		vmspace_destroy(vm);
		count++;
	}

	return count;
}

/*
 * Reports the queue of the reaper and the teardown in progress.
 */
void
vmspace_reap_report(
	struct vmspace_reap_report *report)
{
	struct vmspace *vm;
	unsigned long irq;
	unsigned queued;

	/* Counts the queue under its lock. */
	queued = 0;
	irq = spin_lock_irqsave(&vmspace_reap_lock);
	for (vm = vmspace_reap_head; vm != NULL; vm = vm->reap_next)
		queued++;
	spin_unlock_irqrestore(&vmspace_reap_lock, irq);

	/* The progress of the teardowns is read as it stands. */
	report->queued = queued;
	report->destroying = atomic_load_acquire(&vmspace_destroy_active);
	report->stage = atomic_load_acquire(&vmspace_destroy_stage);
	report->region_start = atomic_u64_load_acquire(&vmspace_destroy_region_start);
}

/*
 * Destroys the queued address space that carries the given hook and
 * argument, in the caller's context.
 */
unsigned
vmspace_reap_owned(
	void (*hook)(void *),
	void *argument)
{
	struct vmspace *previous;
	struct vmspace *vm;
	unsigned long irq;

	irq = spin_lock_irqsave(&vmspace_reap_lock);

	previous = NULL;
	for (vm = vmspace_reap_head; vm != NULL; vm = vm->reap_next) {
		if (vm->teardown_hook == hook &&
		    vm->teardown_argument == argument)
			break;
		previous = vm;
	}
	if (vm != NULL) {
		if (previous != NULL)
			previous->reap_next = vm->reap_next;
		else
			vmspace_reap_head = vm->reap_next;
		if (vmspace_reap_tail == vm)
			vmspace_reap_tail = previous;
		vm->reap_next = NULL;
	}

	spin_unlock_irqrestore(&vmspace_reap_lock, irq);

	if (vm == NULL)
		return 0;
	vmspace_destroy(vm);

	return 1;
}

/*
 * Reports the number of live user vmspaces.
 */
unsigned
vmspace_count(
	void)
{
	unsigned count;

	count = atomic_load_acquire(&vmspace_live);
	return count;
}

/*
 * Reports the size of the whole user address range.
 */
uint64_t
vmspace_address_cap(
	void)
{
	vmspace_layout_init();
	return (uint64_t)(vm_layout.user_limit - vm_layout.user_minimum);
}

/*
 * Advances the generation, skipping zero; the caller holds the VM lock.
 */
void
vmspace_generation_advance_locked(
	struct vmspace *vm)
{
	vm->generation++;
	if (vm->generation == 0)
		vm->generation++;
}

/* Tears down a vmspace whose last reference is gone. */
static void
vmspace_destroy(
	struct vmspace *vm)
{
	struct vm_region *region;
	struct vm_page *page;
	void (*hook)(void *);
	void *hook_argument;

	/* A borrower ends its count before it drops its reference. */
	HAL_ASSERT(atomic_load_acquire(&vm->borrowers) == 0U);

	/* Gives back what is locked while the commit it is part of is still counted. */
	vmspace_lock_destroy(vm);

	/* Takes the regions off one at a time, freeing each outside the lock. */
	(void)atomic_fetch_add_relaxed(&vmspace_destroy_active, 1U);
	vm_metadata_enter();

	/* Starts at the first region. */
	region = vm->regions;
	while (region != NULL) {
		/*
		 * Only the reverse mappings are removed under the lock; the
		 * backings and the page records are freed after it, as unmap
		 * does.  The space is not unmapped page by page: it goes whole.
		 * A reverse mapping on a page of this region may already be
		 * gone: vmspace_object_page_revoke() takes the mappings of a
		 * dying space off the object page itself (BUG-726).
		 */
		vmspace_region_index_remove(vm, region);
		vm->regions = region->next;
		for (page = region->pages;
		     page != NULL;
		     page = page->next) {
			vmspace_detach_page(page);
		}

		/* Frees the pages and the region's resources outside the lock. */
		vm_metadata_leave();
		vmspace_release_detached_region_pages(region);
		if ((region->flags & VM_REGION_SYSV_SHM) != 0)
			sysv_shm_region_detached(region->file);

		/* Gives back the file the region held. */
		if (region->file != NULL) {
			vmspace_destroy_step(VMSPACE_DESTROY_FILE_CLOSE, region);
			(void)file_close(region->file);
		}
		if (region->object != NULL) {
			vmspace_destroy_step(VMSPACE_DESTROY_OBJECT_PUT, region);
			vm_object_put(region->object);
		}
		if (region->snapshot != NULL) {
			vmspace_destroy_step(VMSPACE_DESTROY_SNAPSHOT_PUT, region);
			file_exec_snapshot_put(region->snapshot);
		}
		if (region->device != NULL) {
			vmspace_destroy_step(VMSPACE_DESTROY_DEVICE_PUT, region);
			vm_device_put(region->device);
		}
		vmspace_destroy_step(VMSPACE_DESTROY_REGION_DONE, region);
		if (region->commit_size != 0)
			vm_commit_release(region->commit_size);
		vmspace_region_page_index_free(region);
		kern_free(region);

		/* Takes the lock back for the next region. */
		vm_metadata_enter();
		region = vm->regions;
	}

#ifdef VM_RECLAIM_STAT_VERIFY
	/* A space without pages counts none; a wrong step anywhere shows here. */
	if (atomic_load_acquire(&vm->resident_private) != 0U ||
	    atomic_load_acquire(&vm->resident_object) != 0U)
		HAL_FATAL("VM space ended with pages in its counts");
#endif

	/* The space goes whole, and one fewer address space lives. */
	hal_space_destroy(vm->space);
	(void)atomic_raw_fetch_add_relaxed(&vmspace_live.value, (unsigned)-1);

	/* Leaves the lock. */
	vm_metadata_leave();

	/* Takes the hook before the record goes, and tells its owner. */
	hook = vm->teardown_hook;
	hook_argument = vm->teardown_argument;

	/* Frees the address space itself. */
	kern_free(vm);
	vmspace_destroy_step(VMSPACE_DESTROY_NONE, NULL);
	(void)atomic_fetch_add_relaxed(&vmspace_destroy_active, (unsigned)-1);
	if (hook != NULL)
		hook(hook_argument);
}
