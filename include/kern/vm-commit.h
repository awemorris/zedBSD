/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Strict commitment accounting
 *
 * Two books.  The swappable book (anon) holds the anonymous memory that may
 * go to swap; the pinned book holds what never leaves RAM, by kind.  Both
 * are bounded by limits that follow from the physical memory and the swap,
 * and an ordinary user stops short of them by a reserve that the superuser
 * and the kernel may still use.  A locked anonymous page is in both books,
 * so the limit of the swappable book is held against its reservation less
 * the locked part, plus the pinned book.
 */

#ifndef KERN_KERN_VM_COMMIT_H
#define KERN_KERN_VM_COMMIT_H

#include <stddef.h>
#include <stdint.h>

#define VM_COMMIT_PAGE_SIZE	4096U

/* The kinds of pinned memory, in the order of the pinned book. */
enum vm_commit_pin_kind {
	VM_COMMIT_PIN_KERNEL,
	VM_COMMIT_PIN_PAGES,
	VM_COMMIT_PIN_EXEC,
	VM_COMMIT_PIN_META,
	VM_COMMIT_PIN_PT,
	VM_COMMIT_PIN_SPACE,
	VM_COMMIT_PIN_THREAD,
	VM_COMMIT_PIN_HALFIX,
	VM_COMMIT_PIN_PIN,
	VM_COMMIT_PIN_LOCK,
	VM_COMMIT_PIN_KIND_COUNT
};

/* The pools of metadata records whose slabs the books reserve (class R). */
enum vm_meta_pool {
	VM_META_PAGE_R,
	VM_META_PRIVATE_R,
	VM_META_OBJECT_R,
	VM_META_POOL_COUNT
};

/*
 * How many descriptors of VM_META_OBJECT_R one slab holds is
 * VM_OBJECT_PAGE_SLAB_CAPACITY() of kern/vm-object.h, computed from the
 * descriptor and slab structures, so it follows the architecture.
 */

/* The pages of pins a thread keeps in reserve for itself. */
#define VM_COMMIT_PIN_THREAD_PAGES	8U

/* The places where a thread can wait for memory and report that it waited too long. */
enum vm_stall_site {
	VM_STALL_ANON_FRAME,
	VM_STALL_OBJECT_FRAME,
	VM_STALL_MAP,
	VM_STALL_RETRY_MEMORY,
	VM_STALL_BUF_LINE,
	VM_STALL_IO_TOKEN,
	VM_STALL_SITE_COUNT
};

/* How long one wait for memory may last before it is a stall, in milliseconds. */
#define VM_STALL_REPORT_MS	10000U

/*
 * The books, in pages unless a name says otherwise.
 *
 * limit_pages is the limit T of the swappable book and used_pages the
 * anonymous reservation in it (the pinned memory counts against T as well,
 * so T is compared with used_pages less lock_anon_pages plus the pinned
 * total).
 * physical_pages is what physical memory gives to T: the memory the books
 * were started with less the reserve.
 */
struct vm_commit_stats {
	uint64_t physical_pages;
	uint64_t swap_pages;
	uint64_t limit_pages;
	uint64_t used_pages;

	/* Of used_pages, the pages that are locked and so counted in the pinned book too. */
	uint64_t lock_anon_pages;

	uint64_t pinned_limit_pages;
	uint64_t pinned_used_pages;
	uint64_t pinned_kind_pages[VM_COMMIT_PIN_KIND_COUNT];
	uint64_t reserve_pages;
	uint64_t floor_frame_pages;
	uint64_t working_min_pages;
	uint64_t root_reserve_t_pages;
	uint64_t root_reserve_p_pages;

	/*
	 * Of T, the pages an ordinary user's anonymous memory and large pins
	 * leave free for the kernel's small allocations.
	 */
	uint64_t kernel_share_pages;

	uint64_t stalls;
	uint64_t meta_overrun;
	uint64_t forced_after_init;
	uint64_t user_refused;

	/*
	 * Kept inside the kernel only, not in the user interface: the
	 * records of the interrupt trampoline, and the thread switches made
	 * at an interrupt depth other than 0 (which is a mistake).
	 */
	uint64_t irq_trampoline_records;
	uint64_t irq_depth_switches;
};

int
vm_commit_init(void);

int
vm_commit_reserve(
	size_t bytes);

/*
 * Replace the swap contribution to the commit limit as one serialized
 * transition.  expected_pages closes a stale manager snapshot race.  The
 * operation is also valid before vm_commit_init(); initialization then adds
 * the physical-memory contribution without losing the prepared swap total.
 */
int
vm_commit_resize_swap(
	uint64_t expected_pages,
	uint64_t replacement_pages);

void
vm_commit_release(
	size_t bytes);

void
vm_commit_get_stats(
	struct vm_commit_stats *output);

/*
 * Gives what an ordinary user may still take of a limit, in pages: the
 * limit less the reserve of the superuser and less what is held (the
 * anonymous reservation and the pinned memory).  The superuser goes on into
 * the reserve, so the books may be past it; the answer stops at zero.
 */
uint64_t
vm_commit_available_pages(
	uint64_t limit,
	uint64_t root_reserve,
	uint64_t anon,
	uint64_t pinned);

/* Tells whether vm_commit_init() has published the limits. */
int
vm_commit_initialized(void);

/*
 * Counts pinned memory of a kind and checks it against the limits for the
 * caller (see the reserve for the superuser above).  Returns 0, or ENOMEM
 * with nothing counted.
 */
int
vm_commit_pin(
	enum vm_commit_pin_kind kind,
	size_t pages);

/*
 * Gives pinned pages back.  Giving back more than the kind holds is a
 * programming error and stops the kernel.
 */
void
vm_commit_unpin(
	enum vm_commit_pin_kind kind,
	size_t pages);

/*
 * Counts pinned memory without looking at the limits.  Before
 * vm_commit_init() it is the normal way in; afterwards it is only for the
 * records the books cannot refuse, and each use is counted as
 * forced_after_init.
 */
void
vm_commit_pin_forced(
	enum vm_commit_pin_kind kind,
	size_t pages);

/*
 * Counts pinned memory without refusing it and without noting it as forced.
 * Returns 1 when the count passed the limit of the kernel itself (the
 * reserve for the superuser is the kernel's own), whoever the calling
 * thread works for, and 0 otherwise; before vm_commit_init() it returns 0.
 * The window books of a thread that holds an I/O token use it: the thread
 * must go on, and the excess it leaves is told by vm_commit_forced_note().
 */
int
vm_commit_pin_unchecked(
	enum vm_commit_pin_kind kind,
	size_t pages);

/*
 * Notes that memory was left counted above the limit, which the audit
 * reports as pinned memory counted by force after the start.
 */
void
vm_commit_forced_note(void);

/*
 * Counts locked memory: pages pinned pages, of which anon are already in
 * the anonymous book.  A caller that is not exempt is also held to half of
 * the pinned limit.  Returns 0, or ENOMEM with nothing counted.
 */
int
vm_commit_lock(
	uint64_t pages,
	uint64_t anon,
	int exempt);

/*
 * Gives locked pages back, with the anonymous ones among them.  Giving back
 * more than is locked is a programming error and stops the kernel.
 */
void
vm_commit_unlock(
	uint64_t pages,
	uint64_t anon);

/*
 * Reads the generation of the attempts to start the books.  An attempt makes
 * it odd while it reads the window books and the memory and even when it
 * ends; a call of a window function that began before the books started
 * compares what it reads at its beginning and at its end.  Attempts are made
 * one after another, by one thread.
 */
uint64_t
vm_commit_init_generation(void);

/*
 * Reserves record slots of a metadata pool, which counts the slabs they
 * fill as META.  Returns 0, or ENOMEM with nothing reserved.
 */
int
vm_commit_meta_reserve(
	enum vm_meta_pool pool,
	size_t slots);

/* Gives record slots back; more than are reserved is a programming error. */
void
vm_commit_meta_unreserve(
	enum vm_meta_pool pool,
	size_t slots);

/*
 * A slab of the pool was added or removed.  A slab beyond what the
 * reserved slots fill is counted by force and as meta_overrun.
 */
void
vm_commit_meta_slab_added(
	enum vm_meta_pool pool);

void
vm_commit_meta_slab_removed(
	enum vm_meta_pool pool);

/*
 * Takes pages from the pin reserve of the calling thread, which the pin
 * paths use without touching the books.  Returns ENOSPC when the thread has
 * not that many left, and the caller goes through vm_commit_pin() instead.
 */
int
vm_commit_thread_pin_take(
	size_t pages);

/* Gives pages back to the pin reserve of the calling thread. */
void
vm_commit_thread_pin_give(
	size_t pages);

/*
 * Raises the high-water mark of the leaf tables of the HAL's stack window
 * to the given number of tables and counts the new ones as HALFIX.  A
 * number at or below the mark does nothing.  Returns 0, or ENOMEM with
 * the mark unchanged.
 */
int
vm_commit_halfix_high_water(
	size_t tables);

/*
 * A thread has waited waited_ms for memory at a site: physical memory or
 * the kernel's commit ran short.  A wait of VM_STALL_REPORT_MS or more is
 * counted, and who waited, the books, the swap and the cost of the waits are
 * logged at most once a minute.  Nothing is killed.  The caller reports a
 * wait once.
 */
void
vm_commit_stall_note(
	enum vm_stall_site site,
	uint64_t waited_ms);

/* Compares the books with what the kernel really holds and logs a difference, at most once in ten minutes. */
void
vm_commit_audit(void);

#endif
