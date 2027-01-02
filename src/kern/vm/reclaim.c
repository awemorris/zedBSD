/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reclaim queue of private pages and the reclaim of one page to swap
 * or to its file.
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
#include "kern/vm-phys.h"
#include "kern/vm-phys-hal.h"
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
#include "kern/atomic.h"
#include <uapi/signal.h>
#include <kern/kcrt.h>
#include "reclaim-internal.h"
#include "vmspace-internal.h"

#define VM_OBJECT_FAULT_RESERVE_PAGES	4U

/*
 * How many pages a frame allocation reclaims before it gives up
 * (vm_reclaim_frame()); each pass frees one page or stops.
 */
#define VM_PRIVATE_FRAME_ATTEMPTS	64U

#define stats				vm_reclaim_counters

/*
 * The list of private pages that reclaim may write to swap.
 */
static struct vm_private_page *page_queue;

/*
 * The oldest end of the reclaim queue, where the clock hand starts.
 *
 * Pages enter at the head; one that was used since the hand last passed
 * is moved back to the head, so the tail holds the pages left alone the
 * longest.
 */
static struct vm_private_page *page_queue_tail;

/*
 * The tracked backings whose page is on swap.
 *
 * They leave the reclaim queue when they are written out, so the clock
 * never walks pages that cannot be reclaimed, and return to it when they
 * are read back in.  Draining a swap source finds its pages here.
 */
static struct vm_private_page *swapped_queue;

/*
 * The tracked backings whose page is in memory and that some mapping wires.
 *
 * The clock never walks them, so a locked page is never taken; a backing
 * returns to the reclaim queue when its last wired mapping goes.
 */
static struct vm_private_page *wired_queue;

/*
 * The mutex that guards the private page queue above.
 */
struct mutex reclaim_lock;

/*
 * The walks reclaim has made over the private pages, the pages they looked
 * at, and the microseconds they held the locks, in all and at the longest.
 * Written under reclaim_lock and read without it.
 */
static uint64_t scan_count;
static uint64_t scan_pages;
static uint64_t scan_total_us;
static uint64_t scan_longest_us;

/*
 * The reclaim statistics, published for the sysctl that reports them.
 */
struct vm_reclaim_stats vm_reclaim_counters;

/*
 * Optional collaborators.
 *
 * Each of these lives in a translation unit that some platforms leave out of
 * the kernel, so the reference is weak and every call site tests it first.
 */
extern size_t cache_memory_reclaim(size_t) __attribute__((weak));

static uint32_t mapping_prot(const struct vm_page *page);
static int backing_wired_or_avoided(struct vm_private_page *backing, struct vm_page *avoid);
static int backing_has_busy_mapping(struct vm_private_page *backing);
static uint32_t backing_pte_flags(struct vm_private_page *backing);
static void backing_clear_accessed(struct vm_private_page *backing);
static int backing_hold_spaces(struct vm_private_page *backing);
static void backing_release_spaces(struct vm_private_page *backing);
static int reclaim_take_candidate(struct vm_private_page *backing);
static void reclaim_count_scan(unsigned walked, bool timed, uint64_t started);
static void pin_backing_mappings(struct vm_private_page *backing);
static void unpin_backing_mappings(struct vm_private_page *backing);
static int unmap_backing_ptes(struct vm_private_page *backing, uint32_t *pte_flags);
static void rollback_backing_ptes(struct vm_private_page *backing);
static int swap_out_backing_owned(struct vm_private_page *backing);
static int discard_file_backing_owned(struct vm_private_page *backing);
static int private_page_targets_source(struct vm_private_page *backing, unsigned source_id);
static void drain_mapping_pins_release(struct vm_private_page *backing);
static int reclaim_backing_owned(struct vm_private_page *backing, int file_candidate);
#ifdef VM_RECLAIM_STAT_VERIFY
static void reclaim_stats_verify(void);
static void reclaim_stats_verify_list(struct vm_private_page *head, struct vm_reclaim_stats *scanned, int *backing_mismatch);
#endif

/*
 * Initializes the reclaim queue and statistics.
 */
void
vm_reclaim_init(
	void)
{
	vm_metadata_init();

	page_queue = NULL;
	page_queue_tail = NULL;
	swapped_queue = NULL;
	wired_queue = NULL;

	/* The page-out worker starts on first need, once threads exist. */
	spin_init(&pageout_lock, LOCK_RANK_VM_OBJECT, "VM page-out");
	waitq_init(&pageout_waitq, "VM page-out");
	waitq_init(&free_waitq, "VM free memory");
	waitq_init(&retry_waitq, "vm retry");
	pageout_started = 0;
	pageout_requested = 0;

	kern_memset(&stats, 0, sizeof(stats));

	(void)mutex_init(&reclaim_lock, LOCK_RANK_VMSPACE, "VM reclaim");
}

/*
 * Takes one page back without writing back a file's object page and without
 * waiting for memory: disposable cache first, then one private page, swapped
 * out or dropped as a clean copy of its file.
 *
 * Reports 0 when a page was given back, EAGAIN when no private page could be
 * taken, and otherwise why the reclaim of one failed.
 */
int
vm_reclaim_direct(
	struct vm_page *avoid)
{
	size_t released;
	int error;

	/* Returns disposable cache before initiating private-page swap. */
	released = 0;
	if (cache_memory_reclaim != NULL)
		released = cache_memory_reclaim(PAGE_SIZE);
	if (released != 0)
		return 0;

	/* Reclaims one private page. */
	error = vm_reclaim_private_one(avoid);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reclaims, in order, disposable cache, an unused clean file page, a
 * private page, and last a file page that may need writing back.
 *
 * Only the page-out worker calls this: writing a file's page back can need
 * a lock that another caller holds.
 */
int
vm_reclaim_one(
	void)
{
	size_t released;
	int result;

	/* Returns disposable cache nobody maps, which costs nothing to lose. */
	released = 0;
	if (cache_memory_reclaim != NULL)
		released = cache_memory_reclaim(PAGE_SIZE);
	if (released != 0)
		return 0;

	/* Gives back a clean file page nobody has used for a while, mapped or not. */
	result = vm_object_reclaim_mapped(0);

	/* A private page goes to swap when no such file page is found. */
	if (result != 0) {
		result = vm_reclaim_private_one(NULL);
		if (result == 0)
			return 0;

		/*
		 * No private page could be taken, without swap for one: looks
		 * again for an unused file page, through a whole turn of the
		 * clock and without waiting for the next one.
		 */
		result = vm_object_reclaim_mapped(1);
	}

	/*
	 * Any file page is the last choice, whatever stopped the private ones:
	 * without swap none of those may be taken while a file's page still can.
	 * Object writeback can sleep in VFS I/O.  It must not inherit either the
	 * private-page queue lock or the global cross-VM metadata lock from the
	 * candidate scan above.
	 */
	if (result != 0) {
		result = vm_object_reclaim_one();
		if (result != 0)
			return ENOMEM;
	}

	/* Counts the object page given back. */
	vm_metadata_enter();
	mutex_lock(&reclaim_lock);

	stats.reclaims++;

	mutex_unlock(&reclaim_lock);
	vm_metadata_leave();

	/* Reports the reclaimed object page. */
	return 0;
}

/*
 * Allocates one page frame, reclaiming private pages until one is free.
 *
 * A frame is taken only while the free count is above the reserve, so the
 * page tables and records the same fault needs next can still be
 * allocated.  Below it the caller wakes the page-out worker and gives back
 * disposable cache or swaps out one private page itself.  It never writes
 * back a file's page, which could need a lock the caller holds, and it
 * never sleeps: when nothing can be reclaimed it reports ENOMEM, and the
 * outermost caller, which holds nothing, waits and tries again.
 */
int
vm_reclaim_frame(
	struct kern_pmem *memory,
	struct vm_page *avoid)
{
	struct thread *thread;
	size_t free_pages;
	size_t minimum;
	unsigned attempt;
	int error;
	int owned;

	/*
	 * A caller inside the metadata lock takes a page or gives up: reclaim
	 * needs that lock.
	 */
	owned = vm_metadata_owned();
	if (owned) {
		error = vm_private_page_alloc(memory);
		if (error == HAL_OK)
			return 0;
		vm_reclaim_pageout_kick();
		return ENOMEM;
	}

	/* The reserve a frame must leave for what the same fault needs next. */
	minimum = vm_free_min_pages();

	/* Tries, then reclaims one page, a bounded number of times. */
	for (attempt = 0; attempt < VM_PRIVATE_FRAME_ATTEMPTS; attempt++) {
		/* Takes a free frame while the reserve stays intact. */
		free_pages = vm_free_pages();
		if (free_pages > minimum) {
			error = vm_private_page_alloc(memory);
			if (error == HAL_OK) {
				if (free_pages < 2U * minimum)
					vm_reclaim_pageout_kick();
				return 0;
			}
		}

		/* Asks the worker to refill and reclaims a page directly. */
		vm_reclaim_pageout_kick();
		error = vm_reclaim_direct(avoid);
		if (error != 0)
			break;
	}

	/*
	 * A thread that is ending may take below the reserve, down to the
	 * floor of the kernel: what it needs is what lets the others that
	 * wait on it go on.
	 */
	thread = thread_current();
	if (thread != NULL && thread->vm_exit_deadline != 0) {
		error = vm_private_page_alloc(memory);
		if (error == HAL_OK)
			return 0;
	}

	/* Nothing could be taken. */
	return ENOMEM;
}

/*
 * Allocates one page frame for file system data, reclaiming private pages.
 *
 * It is vm_reclaim_frame() for a caller inside a file system's write path.
 */
int
vm_reclaim_frame_private(
	struct kern_pmem *memory)
{
	int error;

	/* Takes a frame as a fault does: the reclaim writes no file back. */
	error = vm_reclaim_frame(memory, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the frame is the caller's. */
	return 0;
}

/*
 * Counts a page fault.  The count is atomic, so a fault never waits for
 * the reclaim lock (held through a whole pass of vm_reclaim_get_stats).
 */
void
vm_reclaim_note_fault(
	void)
{
	__atomic_fetch_add(&stats.faults, 1U, __ATOMIC_RELAXED);
}

/*
 * Brings a backing's counted class up to date with its flags.
 *
 * The caller holds the backing's state lock and has just changed the flags
 * that feed the class.  The page counters are moved here, atomically, so a
 * reader never has to walk the queue to classify the pages.
 */
void
vm_reclaim_class_update_locked(
	struct vm_private_page *backing)
{
	/* Moves the counters by the difference. */
	vm_reclaim_class_update(&stats, backing);
}

/*
 * Copies what the walks over the private pages have cost; no lock keeps the
 * counts still.
 */
void
vm_reclaim_copy_scan_stats(
	struct vm_shortage_stats *output)
{
	output->scans = atomic_u64_load_acquire(&scan_count);
	output->scanned = atomic_u64_load_acquire(&scan_pages);
	output->scan_us = atomic_u64_load_acquire(&scan_total_us);
	output->scan_us_max = atomic_u64_load_acquire(&scan_longest_us);
}

/*
 * Copies the reclaim statistics.
 *
 * The page classes are counters kept up to date as the pages change, so
 * this takes no more than a copy, and a fault is never held up by it.
 */
void
vm_reclaim_get_stats(
	struct vm_reclaim_stats *output)
{
	/* Ignores a missing result. */
	if (output == NULL)
		return;

	/* Takes the counters under the reclaim lock. */
	vm_metadata_enter();
	mutex_lock(&reclaim_lock);

	kern_memcpy(output, &stats, sizeof(*output));

	/* Reads the counters that change without this lock. */
	output->faults = __atomic_load_n(&stats.faults, __ATOMIC_RELAXED);
	output->anonymous_resident = __atomic_load_n(&stats.anonymous_resident, __ATOMIC_RELAXED);
	output->file_resident = __atomic_load_n(&stats.file_resident, __ATOMIC_RELAXED);
	output->wired = __atomic_load_n(&stats.wired, __ATOMIC_RELAXED);
	output->busy = __atomic_load_n(&stats.busy, __ATOMIC_RELAXED);
	output->dirty = __atomic_load_n(&stats.dirty, __ATOMIC_RELAXED);
	output->clean = __atomic_load_n(&stats.clean, __ATOMIC_RELAXED);

#ifdef VM_RECLAIM_STAT_VERIFY
	/* Cross-checks the counters against the pages themselves. */
	reclaim_stats_verify();
#endif

	/* Adds the object store, whose pages are not on this queue. */
	output->file_resident += vm_object_page_count();
	output->resident += vm_object_page_count();

	mutex_unlock(&reclaim_lock);
	vm_metadata_leave();
}

/*
 * Reads every page of a draining swap source back into memory.
 *
 * A cancel callback, when given, is polled between pages and while
 * waiting for a busy backing.
 */
int
vm_reclaim_drain_swap_source_cancelable(
	unsigned source_id,
	int (*cancel)(void *),
	void *cancel_argument)
{
	struct vm_private_page *selected;
	struct vm_private_page *wait_backing;
	struct vm_private_page *backing;
	struct vm_page *accounting_page;
	struct swap_backend *backend;
	struct swap_source_stats source_stats;
	int error;

	/* Rejects a source id out of range. */
	if (source_id >= SWAP_SOURCE_COUNT)
		return EINVAL;

	/* Pages in one backing per pass until the source is empty. */
	for (;;) {
		selected = NULL;
		wait_backing = NULL;
		accounting_page = NULL;

		/* Honors a cancellation between passes. */
		if (cancel != NULL) {
			error = cancel(cancel_argument);
			if (error != 0)
				return error;
		}

		/*
		 * Select and pin one target while reverse mappings are stable.  No
		 * VM metadata lock survives physical allocation or backing I/O.
		 */
		vm_metadata_enter();
		mutex_lock(&reclaim_lock);
		for (backing = swapped_queue; backing != NULL;
		     backing = backing->queue_next) {
			if (!private_page_targets_source(backing, source_id))
				continue;

			if (backing_has_busy_mapping(backing) ||
			    vm_private_page_io_try_acquire(backing) != 0) {
				vm_private_page_ref(backing);
				wait_backing = backing;
				break;
			}

			/*
			 * A fault may have completed between the first observation
			 * and our exclusive acquisition.
			 */
			if (!private_page_targets_source(backing, source_id)) {
				vm_private_page_io_release(backing);
				vm_private_page_put(backing);
				continue;
			}

			if (backing->mappings == NULL)
				HAL_FATAL("tracked swapped backing has no mapping");
			pin_backing_mappings(backing);
			accounting_page = backing->mappings;
			selected = backing;
			break;
		}

		mutex_unlock(&reclaim_lock);
		vm_metadata_leave();

		/* Pages the selected backing in and goes around again. */
		if (selected != NULL) {
			error = vm_private_page_in_owned(selected, accounting_page);
			drain_mapping_pins_release(selected);
			vm_private_page_io_release(selected);
			vm_private_page_put(selected);
			if (error != 0)
				return error;
			if (cancel != NULL) {
				error = cancel(cancel_argument);
				if (error != 0)
					return error;
			}

			continue;
		}

		/* Waits for a busy backing to become idle. */
		if (wait_backing != NULL) {
			error = vm_private_page_wait_idle_cancelable(wait_backing,
			    cancel, cancel_argument);
			vm_private_page_put(wait_backing);
			if (error != 0 && error != EAGAIN)
				return error;
			sched_yield();
			continue;
		}

		/*
		 * A slot allocator which crossed begin_drain may not have published
		 * its backing token yet.  Source counters close that
		 * scan/publication window; yield until it finishes, then scan
		 * again.
		 */
		backend = swap_system_backend();
		if (backend == NULL)
			return ENXIO;
		error = swap_source_get_stats(backend, source_id, &source_stats);
		if (error != 0)
			return error;
		if (source_stats.state != SWAP_SOURCE_STATE_DRAINING)
			return EBUSY;
		if (source_stats.allocated_slots == 0 &&
		    source_stats.inflight == 0)
			return 0;
		sched_yield();
	}
}

/*
 * Reads every page of a draining swap source back into memory.
 */
int
vm_reclaim_drain_swap_source(
	unsigned source_id)
{
	int error;

	/* Reports why the drain failed. */
	error = vm_reclaim_drain_swap_source_cancelable(source_id, NULL, NULL);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/*
 * Reclaims one resident private page, avoiding a given mapping.
 *
 * The victim is chosen by a clock over the reclaim queue: the hand starts
 * at the oldest page, and a page used since the hand last passed has its
 * accessed bit cleared and goes back to the newest end, a second chance.
 * The first page found unused is taken.  The walk is bounded; when it ends
 * without one, the first usable page it passed is taken instead, so memory
 * that was all touched at once is still reclaimed in constant time per
 * page rather than by walking every page twice.
 * With no swap to write to, only a clean page is taken, the walk is short
 * and rotates the pages it passes over, and with no clean page at all
 * nothing is walked.
 * Reports EAGAIN when no candidate is available.
 */
int
vm_reclaim_private_one(
	struct vm_page *avoid)
{
	struct vm_private_page *selected;
	struct vm_private_page *fallback;
	struct vm_private_page *previous;
	int file_candidate;
	struct vm_private_page *backing;
	uint64_t started;
	uint64_t frequency;
	unsigned state_flags;
	unsigned state_class;
	unsigned long irq;
	unsigned walked;
	unsigned limit;
	uint32_t flags;
	uint32_t clean;
	int storable;
	bool timed;
	int error;
	int busy;

	selected = NULL;
	fallback = NULL;
	file_candidate = 0;

	/* Whether a page can be written out decides what may be taken. */
	storable = swap_can_store();

	/* Without that only a clean page can go; with none, nothing is walked. */
	if (!storable) {
		clean = __atomic_load_n(&stats.clean, __ATOMIC_RELAXED);
		if (clean == 0)
			return EAGAIN;
	}

	/* And the walk is short. */
	limit = VM_RECLAIM_SCAN_MAX;
	if (!storable)
		limit = VM_RECLAIM_SCAN_NOSWAP;

	/* Walks the queue from its oldest end under the reclaim lock. */
	vm_metadata_enter();
	mutex_lock(&reclaim_lock);

	timed = kern_rtc_read_counter(&started, &frequency);

	/* Moves the hand from the oldest page toward the newest. */
	backing = page_queue_tail;
	walked = 0;
	while (backing != NULL && walked < limit) {
		walked++;
		previous = backing->queue_prev;

		/* Skips a backing that is absent, busy, wired or avoided. */
		irq = spin_lock_irqsave(&backing->state_lock);
		state_flags = backing->flags;
		state_class = vm_reclaim_class_of(backing->flags,
		    backing->stat_file, backing->wired_mappings);
		spin_unlock_irqrestore(&backing->state_lock, irq);
		busy = (state_flags & VM_PAGE_RESIDENT) == 0 ||
		    (state_flags & VM_PAGE_BUSY) != 0;
		if (!busy)
			busy = backing_wired_or_avoided(backing, avoid);
		if (busy) {
			backing = previous;
			continue;
		}

		/*
		 * A page that would have to be written out, and cannot be, goes to
		 * the newest end with its mappings left as they are.
		 */
		if (!storable && (state_class & VM_STAT_DIRTY) != 0) {
			vm_reclaim_queue_remove(backing);
			vm_reclaim_queue_insert(backing);
			backing = previous;
			continue;
		}

		/* Gives a recently used page a second chance at the newest end. */
		flags = backing_pte_flags(backing);
		if ((flags & HAL_SPACE_PAGE_ACCESSED) != 0) {
			backing_clear_accessed(backing);
			vm_reclaim_queue_remove(backing);
			vm_reclaim_queue_insert(backing);
			if (fallback == NULL)
				fallback = backing;
			backing = previous;
			continue;
		}

		/* Takes the first unused page whose I/O and address spaces it can hold. */
		error = reclaim_take_candidate(backing);
		if (error == 0) {
			selected = backing;
			break;
		}

		/*
		 * Moves on past a page another reclaim owns.  Without swap it is
		 * rotated too, so that pinned pages at the old end do not fill the
		 * short walk for ever.
		 */
		if (!storable) {
			vm_reclaim_queue_remove(backing);
			vm_reclaim_queue_insert(backing);
		}
		backing = previous;
	}

	/* Falls back to the first usable page the walk passed over. */
	if (selected == NULL && fallback != NULL) {
		error = reclaim_take_candidate(fallback);
		if (error == 0)
			selected = fallback;
	}

	/* Pins the victim's mappings, then drops the check's extra references. */
	if (selected != NULL) {
		file_candidate = selected->mappings != NULL &&
		    selected->mappings->region->backing == VM_BACKING_FILE;
		pin_backing_mappings(selected);
		backing_release_spaces(selected);
	}

	reclaim_count_scan(walked, timed, started);

	mutex_unlock(&reclaim_lock);
	vm_metadata_leave();

	/* Reclaims the selected backing outside the locks. */
	if (selected != NULL) {
		error = reclaim_backing_owned(selected, file_candidate);
		return error;
	}

	/* Reports no candidate. */
	return EAGAIN;
}

/*
 * Puts a backing at the head of the reclaim queue, or of the wired list
 * when a mapping wires it; the caller holds the reclaim lock.
 */
void
vm_reclaim_queue_insert(
	struct vm_private_page *backing)
{
	/* Refuses a backing that is already on a list. */
	if (backing->queue_kind != VM_QUEUE_NONE)
		HAL_FATAL("VM private backing is already queued");

	/* A wired backing goes to the list reclaim does not walk. */
	if (backing->wired_mappings != 0) {
		backing->queue_prev = NULL;
		backing->queue_next = wired_queue;
		if (wired_queue != NULL)
			wired_queue->queue_prev = backing;
		wired_queue = backing;
		backing->queue_kind = VM_QUEUE_WIRED;
		return;
	}

	/* Links the backing in front of the old head. */
	backing->queue_prev = NULL;
	backing->queue_next = page_queue;
	if (page_queue != NULL)
		page_queue->queue_prev = backing;
	page_queue = backing;

	/* Records the list, which is how vm_reclaim_queue_remove() knows the head to fix. */
	backing->queue_kind = VM_QUEUE_RECLAIM;

	/* The first backing is also the oldest. */
	if (page_queue_tail == NULL)
		page_queue_tail = backing;
}

/*
 * Puts a backing at the head of the swapped list; the caller holds the
 * reclaim lock.
 */
void
vm_reclaim_swapped_insert(
	struct vm_private_page *backing)
{
	/* Refuses a backing that is already on a list. */
	if (backing->queue_kind != VM_QUEUE_NONE)
		HAL_FATAL("VM private backing is already queued");

	/* Links the backing in front of the old head. */
	backing->queue_prev = NULL;
	backing->queue_next = swapped_queue;
	if (swapped_queue != NULL)
		swapped_queue->queue_prev = backing;
	swapped_queue = backing;

	/* Records the list, which is how vm_reclaim_queue_remove() knows the head to fix. */
	backing->queue_kind = VM_QUEUE_SWAPPED;
}

/*
 * Takes a backing off the reclaim queue; the caller holds the reclaim lock.
 *
 * Each backing knows its neighbours, so this does not walk the queue: a walk
 * from the head made tearing down a process cost its pages times every
 * tracked page of the system (BUG-033).  A backing that is not on the queue
 * is left alone.
 */
void
vm_reclaim_queue_remove(
	struct vm_private_page *backing)
{
	/* A backing on no list is left alone. */
	if (backing->queue_kind == VM_QUEUE_NONE)
		return;

	/* Joins the neighbours around the backing, on whichever list it is. */
	if (backing->queue_prev != NULL)
		backing->queue_prev->queue_next = backing->queue_next;
	else if (backing->queue_kind == VM_QUEUE_RECLAIM)
		page_queue = backing->queue_next;
	else if (backing->queue_kind == VM_QUEUE_WIRED)
		wired_queue = backing->queue_next;
	else
		swapped_queue = backing->queue_next;
	if (backing->queue_next != NULL)
		backing->queue_next->queue_prev = backing->queue_prev;
	else if (backing->queue_kind == VM_QUEUE_RECLAIM)
		page_queue_tail = backing->queue_prev;

	/* Leaves the backing off the lists. */
	backing->queue_kind = VM_QUEUE_NONE;
	backing->queue_next = NULL;
	backing->queue_prev = NULL;
}

/*
 * Reclaims a few private pages so a fault's backend read has scratch memory.
 */
unsigned
vm_reclaim_object_fault_reserve(
	void)
{
	unsigned reclaimed;

	/*
	 * A filesystem page read may need page-backed scratch storage after
	 * the object frame itself has consumed the page obtained by normal
	 * reclaim.  Reclaim a small bounded reserve only from the lockless
	 * fault-I/O boundary; the current object page is BUSY and therefore
	 * cannot be selected.
	 */
	for (reclaimed = 0; reclaimed < VM_OBJECT_FAULT_RESERVE_PAGES; reclaimed++) {
		if (vm_reclaim_private_one(NULL) != 0)
			break;
	}

	return reclaimed;
}

/*
 * Counts a walk over the private pages and, with a counter to read, the time
 * it held the locks.  The caller holds reclaim_lock.
 */
static void
reclaim_count_scan(
	unsigned walked,
	bool timed,
	uint64_t started)
{
	uint64_t finished;
	uint64_t frequency;
	uint64_t micros;
	uint64_t longest;
	bool ended;

	atomic_u64_fetch_add_relaxed(&scan_count, 1U);
	atomic_u64_fetch_add_relaxed(&scan_pages, walked);

	/* Without a counter only the walk is counted. */
	ended = false;
	if (timed)
		ended = kern_rtc_read_counter(&finished, &frequency);
	if (!ended || frequency == 0U)
		return;

	/* A count read on another processor may be behind the one at the start. */
	if (finished < started)
		return;

	micros = (finished - started) * 1000000U / frequency;
	atomic_u64_fetch_add_relaxed(&scan_total_us, micros);
	longest = atomic_u64_load_acquire(&scan_longest_us);
	if (micros > longest)
		atomic_u64_store_release(&scan_longest_us, micros);
}

/* Reports the protection a mapping should carry, read-only when copy-on-write. */
static uint32_t
mapping_prot(
	const struct vm_page *page)
{
	uint32_t prot;

	/* Takes write from a page a store still has to fault on. */
	prot = vm_mapping_prot(page, page->region->prot);

	return prot;
}

/* Tests whether any mapping is wired, busy, or the one to avoid. */
static int
backing_wired_or_avoided(
	struct vm_private_page *backing,
	struct vm_page *avoid)
{
	struct vm_page *page;

	/* Looks for a mapping that reclaim must not take. */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		if (page == avoid ||
		    page->wire_count != 0 ||
		    (page->flags & VM_MAPPING_BUSY) != 0)
			return 1;
	}

	/* Reports a backing every mapping allows. */
	return 0;
}

/* Tests whether any mapping is busy in a fault or reclaim. */
static int
backing_has_busy_mapping(
	struct vm_private_page *backing)
{
	struct vm_page *page;

	for (page = backing->mappings; page != NULL; page = page->private_next) {
		if ((page->flags & VM_MAPPING_BUSY) != 0)
			return 1;
	}

	return 0;
}

/*
 * Takes a reclaim candidate: holds every address space that maps it, then
 * its I/O ownership.  The caller holds the metadata and reclaim locks.
 *
 * An address space whose last reference is gone is being torn down; its
 * pages stay on the reclaim queue until the teardown untracks them, and
 * pinning one would take a reference on a dead space.  Such a candidate
 * is refused.  Reports 0 when the candidate is taken, holding one extra
 * reference per mapping for the caller to drop after pinning.
 */
static int
reclaim_take_candidate(
	struct vm_private_page *backing)
{
	int held;
	int error;

	/* Refuses a page of an address space that is going away. */
	held = backing_hold_spaces(backing);
	if (!held)
		return EBUSY;

	/* Takes the I/O ownership, or lets the spaces go again. */
	error = vm_private_page_io_try_acquire(backing);
	if (error != 0) {
		backing_release_spaces(backing);
		return error;
	}

	/* Reports the taken candidate. */
	return 0;
}

/*
 * Holds every address space that maps a backing; the caller holds the
 * metadata and reclaim locks.  Reports 0, holding nothing, when one of
 * them has already lost its last reference.
 */
static int
backing_hold_spaces(
	struct vm_private_page *backing)
{
	struct vm_page *page;
	struct vm_page *undo;
	int acquired;

	/* Tries each mapping's address space in turn. */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		acquired = vmspace_tryref(page->vm);
		if (acquired)
			continue;

		/* Drops what was taken before the dead space. */
		for (undo = backing->mappings; undo != page; undo = undo->private_next)
			vmspace_put_deferred(undo->vm);
		return 0;
	}

	/* Reports every space held. */
	return 1;
}

/* Drops the references backing_hold_spaces() took. */
static void
backing_release_spaces(
	struct vm_private_page *backing)
{
	struct vm_page *page;

	/* Releases one reference per mapping, never the last. */
	for (page = backing->mappings; page != NULL; page = page->private_next)
		vmspace_put_deferred(page->vm);
}

/* Clears the accessed PTE flag of every mapping of a backing. */
static void
backing_clear_accessed(
	struct vm_private_page *backing)
{
	struct vm_page *page;

	/* Clears the flag in each live mapping; a failure only leaves it set. */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		if (!(page->flags & VM_MAPPING_MAPPED))
			continue;
		(void)hal_space_clear_flags(page->vm->space, (void *)page->address,
		    HAL_SPACE_PAGE_ACCESSED);
	}
}

/* Combines the accessed and dirty PTE flags of every mapping. */
static uint32_t
backing_pte_flags(
	struct vm_private_page *backing)
{
	struct vm_page *page;
	uint32_t combined;
	uint32_t flags;

	/* Ors the hardware flags of every live mapping of this backing. */
	combined = 0;
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		if (!(page->flags & VM_MAPPING_MAPPED))
			continue;
		flags = 0;
		if (hal_space_query(page->vm->space, (void *)page->address,
		    &flags) == HAL_OK)
			combined |= flags;
	}

	/* Reports the combined flags. */
	return combined;
}

/* Marks every mapping busy and holds its region; called with the metadata and reclaim locks held. */
static void
pin_backing_mappings(
	struct vm_private_page *backing)
{
	struct vm_page *page;

	/* Pins every mapping and the address space that holds it. */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		vmspace_ref(page->vm);
		rwlock_wlock(&page->vm->lock);

		/*
		 * Traps on a mapping that cannot be pinned: one a pass
		 * already owns, or one whose region hold count would wrap.
		 */
		if ((page->flags & VM_MAPPING_BUSY) != 0 ||
		    page->region->hold_count == (unsigned)-1)
			HAL_FATAL("VM reclaim mapping pin invariant failed");

		/*
		 * BUSY marks the mapping as owned by this reclaim pass, so a
		 * fault on it waits instead of racing.  The region hold keeps
		 * the address space from retiring it underneath.
		 */
		page->flags |= VM_MAPPING_BUSY;
		page->region->hold_count++;

		rwlock_wunlock(&page->vm->lock);
	}
}

/* Undoes pin_backing_mappings(), publishing unmapped PTEs; called with the metadata and reclaim locks held. */
static void
unpin_backing_mappings(
	struct vm_private_page *backing)
{
	struct vm_page *page;
	struct vmspace *vm;

	/* Releases the pin this reclaim pass took on every mapping. */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		/* Retires the reclaim state the pass left on the mapping. */
		vm = page->vm;
		rwlock_wlock(&vm->lock);

		/*
		 * A mapping this pass unmapped is published as no longer
		 * mapped, so the next fault reads it in again.
		 */
		if ((page->flags & VM_MAPPING_RECLAIM_UNMAPPED) != 0) {
			page->flags &= ~(VM_MAPPING_RECLAIM_UNMAPPED |
			    VM_MAPPING_RECLAIM_PROTECTED | VM_MAPPING_MAPPED);
		}

		/*
		 * Drops the write protection the pass installed, and then the
		 * ownership itself, which lets a waiting fault proceed.
		 */
		page->flags &= ~VM_MAPPING_RECLAIM_PROTECTED;
		page->flags &= ~VM_MAPPING_BUSY;

		/* Releases the region and wakes the faults that waited. */
		if (page->region->hold_count == 0)
			HAL_FATAL("VM reclaim region hold underflow");

		/* Releases the hold that kept the region from retiring. */
		page->region->hold_count--;

		/*
		 * Advances the address space's generation so a fault that
		 * sampled it before this change knows to look again.  Zero is
		 * skipped, because it is the never-sampled value.
		 */
		vm->generation++;
		if (vm->generation == 0)
			vm->generation++;

		vmspace_fault_wake_locked(vm);

		rwlock_wunlock(&vm->lock);

		/* Never run final vmspace destruction under either VM metadata lock. */
		vmspace_put_deferred(vm);
	}
}

/* Revokes and unmaps every PTE of an owned backing, collecting the dirty flags. */
static int
unmap_backing_ptes(
	struct vm_private_page *backing,
	uint32_t *pte_flags)
{
	struct vm_page *page;
	int error;
	uint32_t flags;
	uint32_t prot;
	uint32_t readonly;

	error = 0;

	/* Rejects a missing result. */
	if (pte_flags == NULL)
		return EINVAL;
	*pte_flags = 0;

	/*
	 * A pre-unmap query is not a stable dirty snapshot: userspace can write
	 * between the query and shootdown.  First make every mapping read-only
	 * and wait for that protection change, then collect flags and remove
	 * the PTEs.
	 */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		flags = 0;

		if ((page->flags & VM_MAPPING_MAPPED) == 0)
			continue;

		/* A mapping with write alone is asked about as a readable one. */
		prot = mapping_prot(page);
		readonly = vm_prot_without_store(prot);
		if (hal_space_prot_query(page->vm->space,
		    (void *)page->address, PAGE_SIZE, readonly, &flags) != HAL_OK) {
			error = EIO;
			break;
		}

		page->flags |= VM_MAPPING_RECLAIM_PROTECTED;

		*pte_flags |= flags;
	}

	if (error != 0)
		goto rollback;

	/* Removes the protected PTEs. */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		if ((page->flags & VM_MAPPING_MAPPED) == 0 ||
		    (page->flags & VM_MAPPING_RECLAIM_UNMAPPED) != 0)
			continue;

		if (hal_space_unmap(page->vm->space, (void *)page->address, PAGE_SIZE) != HAL_OK) {
			error = EIO;
			break;
		}

		page->flags |= VM_MAPPING_RECLAIM_UNMAPPED;
	}

	if (error == 0)
		return 0;

rollback:
	/* Roll back outside all VM locks.  A failed remap remains lazy. */
	for (page = backing->mappings; page != NULL; page = page->private_next) {
		if ((page->flags & VM_MAPPING_RECLAIM_UNMAPPED) != 0) {
			if (vm_space_map(page->vm->space, (void *)page->address,
			    backing->pmem.paddr, PAGE_SIZE,
			    mapping_prot(page), VM_PHYS_MAP_PAGES) == HAL_OK)
				page->flags &= ~(VM_MAPPING_RECLAIM_UNMAPPED |
				    VM_MAPPING_RECLAIM_PROTECTED);
			continue;
		}

		if ((page->flags & VM_MAPPING_RECLAIM_PROTECTED) == 0)
			continue;

		if (hal_space_prot(page->vm->space, (void *)page->address,
		    PAGE_SIZE, mapping_prot(page)) == HAL_OK) {
			page->flags &= ~VM_MAPPING_RECLAIM_PROTECTED;
			continue;
		}

		/* A stale read-only PTE would livelock a later write fault. */
		if (hal_space_unmap(page->vm->space, (void *)page->address, PAGE_SIZE) != HAL_OK)
			HAL_FATAL("VM reclaim protection rollback failed");

		page->flags |= VM_MAPPING_RECLAIM_UNMAPPED;
	}

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Restores the PTEs of a backing whose reclaim was abandoned. */
static void
rollback_backing_ptes(
	struct vm_private_page *backing)
{
	struct vm_page *page;

	for (page = backing->mappings; page != NULL; page = page->private_next) {
		/* A failed remap remains lazy until the next fault. */
		if ((page->flags & VM_MAPPING_RECLAIM_UNMAPPED) != 0) {
			if (vm_space_map(page->vm->space, (void *)page->address,
			    backing->pmem.paddr, PAGE_SIZE,
			    mapping_prot(page), VM_PHYS_MAP_PAGES) == HAL_OK)
				page->flags &= ~(VM_MAPPING_RECLAIM_UNMAPPED |
				    VM_MAPPING_RECLAIM_PROTECTED);
			continue;
		}

		if ((page->flags & VM_MAPPING_RECLAIM_PROTECTED) == 0)
			continue;

		/* Restores the protection reclaim took away from this mapping. */
		if (hal_space_prot(page->vm->space,
				  (void *)page->address,
				  PAGE_SIZE,
				  mapping_prot(page)) == HAL_OK) {
			page->flags &= ~VM_MAPPING_RECLAIM_PROTECTED;
			continue;
		}

		/* A stale read-only PTE is removed rather than left behind. */
		if (hal_space_unmap(page->vm->space,
				   (void *)page->address,
				   PAGE_SIZE) != HAL_OK)
			HAL_FATAL("VM reclaim PTE rollback failed");

		page->flags |= VM_MAPPING_RECLAIM_UNMAPPED;
	}
}

/* Writes an owned, unmapped backing to swap and frees its page. */
static int
swap_out_backing_owned(
	struct vm_private_page *backing)
{
	struct swap_backend *backend;
	struct vm_page *page;
	struct kern_pmem memory;
	uint32_t slot;
	unsigned long irq;
	int slot_allocated;
	int error;

	backend = swap_system_backend();
	slot_allocated = 0;

	/* Allocates a slot and writes the page. */
	if (PAGE_SIZE != SWAP_PAGE_SIZE || backend == NULL) {
		error = ENOSPC;
	} else {
		error = swap_alloc_slot(backend, &slot);
		if (error == 0)
			slot_allocated = 1;
	}

	if (error == 0) {
		error = swap_write_page(backend,
					slot,
					(const void *)hal_pmem_to_kernel(backing->pmem.paddr));
	}

	/* A failure restores the PTEs and releases everything. */
	if (error != 0) {
		rollback_backing_ptes(backing);

		if (slot_allocated)
			swap_free_slot(backend, slot);

		vm_metadata_enter();
		mutex_lock(&reclaim_lock);
		unpin_backing_mappings(backing);

		if (error != ENOSPC)
			stats.io_errors++;

		/*
		 * A page that could not be written goes to the newest end, so
		 * that the next reclaim takes another one.
		 */
		if (backing->queue_kind == VM_QUEUE_RECLAIM) {
			vm_reclaim_queue_remove(backing);
			vm_reclaim_queue_insert(backing);
		}

		mutex_unlock(&reclaim_lock);
		vm_metadata_leave();

		vm_private_page_io_release(backing);
		vm_private_page_put(backing);

		return error;
	}

	/* PTE shootdown and swap I/O are complete before the state is published. */
	memory = backing->pmem;
	if (hal_pmem_free(&memory.paddr, memory.size) == HAL_OK)
		vm_phys_freed(memory.size / PAGE_SIZE);

	/* Publishes the backing as swapped out rather than resident. */
	vm_metadata_enter();
	mutex_lock(&reclaim_lock);
	irq = spin_lock_irqsave(&backing->state_lock);

	if ((backing->flags & (VM_PAGE_BUSY | VM_PAGE_RESIDENT)) != (VM_PAGE_BUSY | VM_PAGE_RESIDENT) ||
	    (backing->flags & VM_PAGE_SWAPPED) != 0)
		HAL_FATAL("VM swap-out state changed under I/O owner");

	kern_memset(&backing->pmem, 0, sizeof(backing->pmem));
	backing->swap_slot = slot;
	backing->flags &= ~(VM_PAGE_RESIDENT | VM_PAGE_DIRTY);
	backing->flags |= VM_PAGE_SWAPPED;

	vm_reclaim_class_update_locked(backing);
	vm_reclaim_private_page_advance_locked(backing);

	spin_unlock_irqrestore(&backing->state_lock, irq);

	/* Takes the page off the count of every space that maps it, which the pins keep alive. */
	for (page = backing->mappings; page != NULL; page = page->private_next)
		(void)atomic_fetch_add_relaxed(&page->vm->resident_private, (unsigned)-1);

	/* Releases the mappings and moves the page between the counters. */
	unpin_backing_mappings(backing);

	/* Moves the backing from the reclaim queue to the swapped list. */
	vm_reclaim_queue_remove(backing);
	vm_reclaim_swapped_insert(backing);

	if (stats.resident)
		stats.resident--;

	stats.swapped++;
	stats.page_outs++;
	stats.reclaims++;

	mutex_unlock(&reclaim_lock);
	vm_metadata_leave();

	/* Releases the ownership this reclaim pass held. */
	vm_private_page_io_release(backing);
	vm_private_page_put(backing);

	/* Reports the swapped-out backing. */
	return 0;
}

/* Discards a clean file-backed page, removing its mappings from their regions. */
static int
discard_file_backing_owned(
	struct vm_private_page *backing)
{
	struct vm_page *page;
	struct vm_page *next;
	struct kern_pmem memory;
	unsigned long irq;
	struct vmspace *vm;

	/* Detaches every mapping from its region and frees it. */
	vm_metadata_enter();
	mutex_lock(&reclaim_lock);

	for (page = backing->mappings; page != NULL; page = next) {
		/* Splices the page out of its region. */
		vm = page->vm;
		next = page->private_next;
		rwlock_wlock(&vm->lock);

		vmspace_region_page_unlink(page->region, page);

		/* Releases the region and wakes the faults that waited. */
		if (page->region->hold_count == 0)
			HAL_FATAL("VM discard region hold underflow");

		page->region->hold_count--;

		vm->generation++;
		if (vm->generation == 0)
			vm->generation++;

		vmspace_fault_wake_locked(vm);

		rwlock_wunlock(&vm->lock);

		/* The space no longer maps the page. */
		(void)atomic_fetch_add_relaxed(&vm->resident_private, (unsigned)-1);

		/* Frees the mapping and its share of the backing. */
		page->private_page = NULL;
		page->private_next = NULL;
		page->wire_count = 0;

		if (refcount_put(&backing->refs))
			HAL_FATAL("VM discard lost I/O lifetime hold");

		vm_page_free_metadata(page);
		vmspace_put_deferred(vm);
	}

	/* Takes the backing off the queue and drops its page. */
	backing->mappings = NULL;
	vm_reclaim_queue_remove(backing);
	irq = spin_lock_irqsave(&backing->state_lock);

	if (backing->mapping_count == 0 ||
	    (backing->flags & (VM_PAGE_BUSY | VM_PAGE_TRACKED)) !=
	    (VM_PAGE_BUSY | VM_PAGE_TRACKED))
		HAL_FATAL("invalid VM file-discard backing state");

	backing->mapping_count = 0;
	backing->wired_mappings = 0;
	backing->flags &= ~(VM_PAGE_TRACKED | VM_PAGE_RESIDENT | VM_PAGE_DIRTY);

	memory = backing->pmem;

	kern_memset(&backing->pmem, 0, sizeof(backing->pmem));

	vm_reclaim_class_update_locked(backing);
	vm_reclaim_private_page_advance_locked(backing);

	spin_unlock_irqrestore(&backing->state_lock, irq);

	/* Discharges the page from the reclaim counters. */
	if (stats.resident)
		stats.resident--;

	stats.reclaims++;

	mutex_unlock(&reclaim_lock);
	vm_metadata_leave();

	/* Frees the memory and releases the ownership this pass held. */
	if (hal_pmem_free(&memory.paddr, memory.size) == HAL_OK)
		vm_phys_freed(memory.size / PAGE_SIZE);
	vm_private_page_io_release(backing);
	vm_private_page_put(backing);

	/* Reports the discarded backing. */
	return 0;
}

/* Tests whether a backing's swap slot lies in a source. */
static int
private_page_targets_source(
	struct vm_private_page *backing,
	unsigned source_id)
{
	uint32_t slot;
	unsigned decoded_source;
	unsigned flags;
	unsigned long irq;

	/* Samples the swap state. */
	irq = spin_lock_irqsave(&backing->state_lock);

	flags = backing->flags;
	slot = backing->swap_slot;

	spin_unlock_irqrestore(&backing->state_lock, irq);

	/* Reports no match for a page that is not on swap at all. */
	if ((flags & VM_PAGE_SWAPPED) == 0)
		return 0;

	/* Reports no match for a page that holds no slot. */
	if (slot == SWAP_SLOT_NONE)
		return 0;

	/* Reports no match for a slot that does not decode. */
	if (swap_slot_decode(slot, &decoded_source, NULL) != 0)
		return 0;

	/* Reports no match for a slot on some other source. */
	if (decoded_source != source_id)
		return 0;

	/* Succeeded: the page is on the source the caller named. */
	return 1;
}

/* Unpins a drained backing's mappings under the locks. */
static void
drain_mapping_pins_release(
	struct vm_private_page *backing)
{
	vm_metadata_enter();
	mutex_lock(&reclaim_lock);

	unpin_backing_mappings(backing);

	mutex_unlock(&reclaim_lock);
	vm_metadata_leave();
}

/* Reclaims an owned, pinned backing by discard or swap-out. */
static int
reclaim_backing_owned(
	struct vm_private_page *backing,
	int file_candidate)
{
	uint32_t pte_flags;
	unsigned state_flags;
	unsigned long irq;
	int error;

	/* Revokes the mappings, giving up on a shootdown failure. */
	error = unmap_backing_ptes(backing, &pte_flags);
	if (error != 0) {
		vm_metadata_enter();
		mutex_lock(&reclaim_lock);

		unpin_backing_mappings(backing);
		stats.io_errors++;

		mutex_unlock(&reclaim_lock);
		vm_metadata_leave();

		/*
		 * Gives up the I/O ownership and the reference this pass
		 * held, leaving the backing exactly as it was found.
		 */
		vm_private_page_io_release(backing);
		vm_private_page_put(backing);

		/* Reports the shootdown failure. */
		return error;
	}

	/* Samples the state that decides between discard and swap-out. */
	irq = spin_lock_irqsave(&backing->state_lock);

	state_flags = backing->flags;

	spin_unlock_irqrestore(&backing->state_lock, irq);

	/*
	 * A file page neither the software nor the hardware recorded as
	 * written still matches the file, so it is discarded rather than
	 * written to swap.
	 */
	if (file_candidate &&
	    (state_flags & VM_PAGE_DIRTY) == 0 &&
	    (pte_flags & HAL_SPACE_PAGE_DIRTY) == 0) {
		/* Reports why the page could not be discarded. */
		error = discard_file_backing_owned(backing);
		if (error != 0)
			return error;

		/* Succeeded: the page was dropped without any write. */
		return 0;
	}

	/* Anything else keeps its only copy on swap. */
	error = swap_out_backing_owned(backing);
	if (error != 0)
		return error;

	/* Succeeded: the page now lives on swap. */
	return 0;
}

#ifdef VM_RECLAIM_STAT_VERIFY

/*
 * Whether a disagreement was already reported.
 *
 * One report is enough to show the counters are wrong, and a later one
 * would only repeat it on every read of the statistics.
 */
static int stats_verify_reported;

/*
 * Counts the backings of one list from their flags and checks each one.
 *
 * Every backing is judged under its state lock, where the flags and the
 * class kept for it change together, so a disagreement found here is
 * never a race.
 */
static void
reclaim_stats_verify_list(
	struct vm_private_page *head,
	struct vm_reclaim_stats *scanned,
	int *backing_mismatch)
{
	struct vm_private_page *backing;
	unsigned long irq;
	unsigned derived;
	unsigned kept;

	/* Visits every backing of the list. */
	for (backing = head; backing != NULL; backing = backing->queue_next) {
		/* Takes the class derived from the flags and the class kept. */
		irq = spin_lock_irqsave(&backing->state_lock);
		derived = vm_reclaim_class_of(backing->flags, backing->stat_file,
		    backing->wired_mappings);
		kept = backing->stat_class;
		spin_unlock_irqrestore(&backing->state_lock, irq);

		/* Notes a backing whose kept class is stale. */
		if (derived != kept)
			*backing_mismatch = 1;

		/* Counts the busy backings. */
		if ((derived & VM_STAT_BUSY) != 0)
			scanned->busy++;

		/* Leaves a backing without a resident page out of the page counts. */
		if ((derived & VM_STAT_RESIDENT) == 0)
			continue;

		/* Counts anonymous and file memory. */
		if ((derived & VM_STAT_FILE) != 0)
			scanned->file_resident++;
		else
			scanned->anonymous_resident++;

		/* Counts dirty and clean pages. */
		if ((derived & VM_STAT_DIRTY) != 0)
			scanned->dirty++;
		else
			scanned->clean++;

		/* Counts the wired pages. */
		if ((derived & VM_STAT_WIRED) != 0)
			scanned->wired++;
	}
}

/*
 * Checks the page counters against the pages themselves.
 *
 * The caller holds the reclaim lock.  The totals are compared only when
 * the counters did not move during the walk, because a page changes
 * without the reclaim lock and a total taken over time would differ from
 * the counters by changes made meanwhile.
 */
static void
reclaim_stats_verify(
	void)
{
	struct vm_reclaim_stats before;
	struct vm_reclaim_stats after;
	struct vm_reclaim_stats scanned;
	int backing_mismatch;
	int total_mismatch;

	/* Reads the counters before the walk. */
	before.anonymous_resident = __atomic_load_n(&stats.anonymous_resident, __ATOMIC_RELAXED);
	before.file_resident = __atomic_load_n(&stats.file_resident, __ATOMIC_RELAXED);
	before.busy = __atomic_load_n(&stats.busy, __ATOMIC_RELAXED);
	before.dirty = __atomic_load_n(&stats.dirty, __ATOMIC_RELAXED);
	before.clean = __atomic_load_n(&stats.clean, __ATOMIC_RELAXED);
	before.wired = __atomic_load_n(&stats.wired, __ATOMIC_RELAXED);

	/* Counts every tracked backing from its flags alone. */
	kern_memset(&scanned, 0, sizeof(scanned));
	backing_mismatch = 0;
	reclaim_stats_verify_list(page_queue, &scanned, &backing_mismatch);
	reclaim_stats_verify_list(swapped_queue, &scanned, &backing_mismatch);
	reclaim_stats_verify_list(wired_queue, &scanned, &backing_mismatch);

	/* Reads the counters after the walk. */
	after.anonymous_resident = __atomic_load_n(&stats.anonymous_resident, __ATOMIC_RELAXED);
	after.file_resident = __atomic_load_n(&stats.file_resident, __ATOMIC_RELAXED);
	after.busy = __atomic_load_n(&stats.busy, __ATOMIC_RELAXED);
	after.dirty = __atomic_load_n(&stats.dirty, __ATOMIC_RELAXED);
	after.clean = __atomic_load_n(&stats.clean, __ATOMIC_RELAXED);
	after.wired = __atomic_load_n(&stats.wired, __ATOMIC_RELAXED);

	/* Compares the totals when nothing moved during the walk. */
	total_mismatch = 0;
	if (before.anonymous_resident == after.anonymous_resident &&
	    before.file_resident == after.file_resident &&
	    before.busy == after.busy &&
	    before.dirty == after.dirty &&
	    before.clean == after.clean &&
	    before.wired == after.wired) {
		if (scanned.anonymous_resident != after.anonymous_resident ||
		    scanned.file_resident != after.file_resident ||
		    scanned.busy != after.busy ||
		    scanned.dirty != after.dirty ||
		    scanned.clean != after.clean ||
		    scanned.wired != after.wired)
			total_mismatch = 1;
	}

	/* Says nothing when the counters agree, or once a report was made. */
	if (!backing_mismatch && !total_mismatch)
		return;
	if (stats_verify_reported)
		return;
	stats_verify_reported = 1;

	/* Reports the disagreement once, with both sets of numbers. */
	kern_logf("vm: statistics counters disagree with the pages (backing %d, total %d): "
	    "anonymous %u/%u file %u/%u dirty %u/%u clean %u/%u busy %u/%u wired %u/%u (counted/walked)\n",
	    backing_mismatch, total_mismatch,
	    (unsigned)after.anonymous_resident, (unsigned)scanned.anonymous_resident,
	    (unsigned)after.file_resident, (unsigned)scanned.file_resident,
	    (unsigned)after.dirty, (unsigned)scanned.dirty,
	    (unsigned)after.clean, (unsigned)scanned.clean,
	    (unsigned)after.busy, (unsigned)scanned.busy,
	    (unsigned)after.wired, (unsigned)scanned.wired);
}

#endif
