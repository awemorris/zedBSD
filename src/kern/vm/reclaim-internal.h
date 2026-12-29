/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declarations private to the anonymous-page side of the VM: the private
 * pages, their mapping tracking, reclaim and page-out.  These connect
 * private-page.c, page-track.c, reclaim.c, pageout.c and the object-*.c
 * files and are not part of the kernel's public VM API.
 *
 * Internal VM API: used only between the files in src/kern/vm/.  Its
 * compatibility is not guaranteed and it may change at any time.  None of
 * these declarations belongs in the public headers under include/kern.
 *
 * reclaim_lock guards the reclaim queue; pageout_lock guards the page-out
 * worker's state and the wait queues.  Function bodies and the order
 * they take these locks are as they were in vm.c.
 */

#ifndef KERN_VM_RECLAIM_INTERNAL_H
#define KERN_VM_RECLAIM_INTERNAL_H

#include "kern/lock.h"
#include "kern/vm-phys.h"
#include "kern/vm-reclaim.h"
#include "kern/vmspace.h"
#include "kern/waitq.h"
#include <stddef.h>
#include <stdint.h>

struct vm_private_page;

#define PAGE_SIZE			KERN_PAGE_SIZE

/*
 * How many queued pages one reclaim examines at most.
 *
 * The clock below clears the accessed bit of each page it passes over, so
 * a second sweep finds a victim; the bound keeps one reclaim from walking
 * all of memory when everything was touched at once.
 */
#define VM_RECLAIM_SCAN_MAX		4096U

/*
 * How many queued pages one reclaim examines when no page can be written
 * out: only a clean page can be given back then, and each walk rotates what
 * it passes over, so the next one starts further on.
 */
#define VM_RECLAIM_SCAN_NOSWAP		128U

/* How long one wait for free memory lasts, in milliseconds. */
#define VM_FREE_WAIT_MS		10U

/*
 * How many frames the fault path takes on one reading of the allocator's
 * free count, and how far above the reserve the estimate must stay for
 * the reading to be trusted at all.
 */
#define VM_FREE_SNAPSHOT_MAX_TAKEN	64U
#define VM_FREE_SNAPSHOT_MARGIN		256U

/* Marks a private page that is on the reclaim queue or the swapped queue. */
#define VM_PAGE_TRACKED			0x0010U

/*
 * The statistics classes a private backing is counted under.
 *
 * A class is derived from the backing's flags and from whether its region
 * is file backed, and the reclaim counters hold how many backings are in
 * each class, so reading the statistics never walks the pages.
 *
 * Clean means the page can be dropped without any I/O.  Reclaim never
 * drops an anonymous page, it always writes it to swap, so a resident
 * anonymous page is always dirty.  A resident file page is dirty only when
 * it was written, and clean otherwise.
 */

/* Counted as resident: tracked, and its page is in memory. */
#define VM_STAT_RESIDENT		0x01U

/* Counted as file memory; only a resident backing carries this. */
#define VM_STAT_FILE			0x02U

/* Counted as dirty; only a resident backing carries this. */
#define VM_STAT_DIRTY			0x04U

/* Counted as busy: tracked, and some I/O owner holds the page. */
#define VM_STAT_BUSY			0x08U

/* Counted as wired; only a resident backing carries this. */
#define VM_STAT_WIRED			0x10U

/*
 * Derives the statistics class of a backing from its flags, whether it is
 * file memory and how many of its mappings are wired.
 *
 * The result depends on nothing else, so the class kept in the backing
 * and the one a fresh derivation gives can always be compared.
 */
static __inline unsigned
vm_reclaim_class_of(
	unsigned flags,
	unsigned stat_file,
	unsigned wired_mappings)
{
	unsigned class;

	/* Starts with a backing that is counted nowhere. */
	class = 0;

	/* Counts a tracked backing whose page is in memory. */
	if ((flags & VM_PAGE_TRACKED) != 0 && (flags & VM_PAGE_RESIDENT) != 0) {
		class |= VM_STAT_RESIDENT;

		/* Splits file memory from anonymous memory. */
		if (stat_file != 0)
			class |= VM_STAT_FILE;

		/* Anonymous memory is always written out, so it is always dirty. */
		if (stat_file == 0)
			class |= VM_STAT_DIRTY;

		/* A file page is dirty once it has been written. */
		if (stat_file != 0 && (flags & VM_PAGE_DIRTY) != 0)
			class |= VM_STAT_DIRTY;

		/* A page some mapping wires stays in memory. */
		if (wired_mappings != 0)
			class |= VM_STAT_WIRED;
	}

	/* Counts a tracked backing whose page is under I/O. */
	if ((flags & VM_PAGE_TRACKED) != 0 && (flags & VM_PAGE_BUSY) != 0)
		class |= VM_STAT_BUSY;

	/* Reports the class. */
	return class;
}

/*
 * Moves one counter when a backing enters or leaves the class it counts.
 */
static __inline void
vm_reclaim_class_move(
	uint32_t *counter,
	int was_counted,
	int is_counted)
{
	/* Adds a backing that entered the class. */
	if (!was_counted && is_counted)
		__atomic_fetch_add(counter, 1U, __ATOMIC_RELAXED);

	/* Removes a backing that left the class. */
	if (was_counted && !is_counted)
		__atomic_fetch_sub(counter, 1U, __ATOMIC_RELAXED);
}

/*
 * Applies the difference between two classes to the counters.
 *
 * The counters change atomically, so no lock other than the one that
 * orders the backing's own flag changes is needed.
 */
static __inline void
vm_reclaim_class_apply(
	struct vm_reclaim_stats *counters,
	unsigned old_class,
	unsigned new_class)
{
	int was_anonymous;
	int is_anonymous;
	int was_file;
	int is_file;
	int was_dirty;
	int is_dirty;
	int was_clean;
	int is_clean;
	int was_busy;
	int is_busy;
	int was_wired;
	int is_wired;

	/* Works out which counters the old class fed. */
	was_anonymous = (old_class & VM_STAT_RESIDENT) != 0 && (old_class & VM_STAT_FILE) == 0;
	was_file = (old_class & VM_STAT_RESIDENT) != 0 && (old_class & VM_STAT_FILE) != 0;
	was_dirty = (old_class & VM_STAT_RESIDENT) != 0 && (old_class & VM_STAT_DIRTY) != 0;
	was_clean = (old_class & VM_STAT_RESIDENT) != 0 && (old_class & VM_STAT_DIRTY) == 0;
	was_busy = (old_class & VM_STAT_BUSY) != 0;
	was_wired = (old_class & VM_STAT_WIRED) != 0;

	/* Works out which counters the new class feeds. */
	is_anonymous = (new_class & VM_STAT_RESIDENT) != 0 && (new_class & VM_STAT_FILE) == 0;
	is_file = (new_class & VM_STAT_RESIDENT) != 0 && (new_class & VM_STAT_FILE) != 0;
	is_dirty = (new_class & VM_STAT_RESIDENT) != 0 && (new_class & VM_STAT_DIRTY) != 0;
	is_clean = (new_class & VM_STAT_RESIDENT) != 0 && (new_class & VM_STAT_DIRTY) == 0;
	is_busy = (new_class & VM_STAT_BUSY) != 0;
	is_wired = (new_class & VM_STAT_WIRED) != 0;

	/* Moves each counter by the difference. */
	vm_reclaim_class_move(&counters->anonymous_resident, was_anonymous, is_anonymous);
	vm_reclaim_class_move(&counters->file_resident, was_file, is_file);
	vm_reclaim_class_move(&counters->dirty, was_dirty, is_dirty);
	vm_reclaim_class_move(&counters->clean, was_clean, is_clean);
	vm_reclaim_class_move(&counters->busy, was_busy, is_busy);
	vm_reclaim_class_move(&counters->wired, was_wired, is_wired);
}

/*
 * Brings a backing's counted class up to date with its flags.
 *
 * The caller holds the backing's state lock and calls this right after
 * every change to the flags that feed the class, so the counters and the
 * flags never disagree for longer than one critical section.
 */
static __inline void
vm_reclaim_class_update(
	struct vm_reclaim_stats *counters,
	struct vm_private_page *backing)
{
	unsigned new_class;

	/* Derives the class the flags give now. */
	new_class = vm_reclaim_class_of(backing->flags, backing->stat_file,
	    backing->wired_mappings);

	/* Moves the counters by what changed, and remembers the new class. */
	vm_reclaim_class_apply(counters, backing->stat_class, new_class);
	backing->stat_class = new_class;
}

/*
 * Guards the page-out worker's state and the wait queues below
 * (defined in pageout.c).
 */
extern struct spinlock pageout_lock;

/*
 * Where the page-out worker sleeps until the free count falls below the
 * low mark.
 */
extern struct wait_queue pageout_waitq;

/*
 * Where a fault that found no frame above the reserve sleeps until the
 * worker or a free makes room.
 */
extern struct wait_queue free_waitq;

/*
 * Where a caller short of memory sleeps when free memory already reached
 * the worker's target, so that nothing would wake it from the queue above:
 * the shortage is then not of frames, and the sleep runs its whole time.
 */
extern struct wait_queue retry_waitq;

/*
 * Whether the page-out worker has been started, and whether it has been
 * asked to run since it last looked.
 */
extern int pageout_started;
extern int pageout_requested;

/*
 * The mutex that guards the private page queue in reclaim.c.
 */
extern struct mutex reclaim_lock;

/*
 * Defined in reclaim.c, part of the reclaim queue of private pages and the
 * reclaim of one page to swap or to its file.
 */
void vm_reclaim_class_update_locked(struct vm_private_page *backing);
void vm_reclaim_queue_insert(struct vm_private_page *backing);
void vm_reclaim_queue_remove(struct vm_private_page *backing);
void vm_reclaim_swapped_insert(struct vm_private_page *backing);
unsigned vm_reclaim_object_fault_reserve(void);
void vm_reclaim_copy_scan_stats(struct vm_shortage_stats *output);

/*
 * Defined in pageout.c, part of the free-page estimate and the page-out
 * worker.
 */
size_t vm_free_pages(void);
void vm_reclaim_pageout_kick(void);
#if 0
/* The out-of-memory killer, compiled out (see pageout.c). */
int vm_oom_kill(void);
#endif

/*
 * Defined in private-page.c, part of the private pages that back anonymous
 * memory: their reference, I/O, pin and operation state.
 */
void vm_reclaim_private_page_advance_locked(struct vm_private_page *backing);
int vm_private_page_wait_idle_cancelable(struct vm_private_page *backing, int (*cancel)(void *), void *cancel_argument);

#endif
