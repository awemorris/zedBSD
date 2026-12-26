/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The floors of physical memory.
 *
 * Every allocation of physical memory the kernel makes goes through
 * vm_phys_take() first.  The book of the free memory keeps the last exact
 * reading of the HAL and counts down from it, so the HAL's own lock is
 * taken only when the estimate comes near the floor.  The arithmetic of the
 * book is in vm-commit-logic.c; this file holds the book, the lock around it
 * and the floors.
 */

#include "kern/vm-phys.h"
#include "kern/atomic.h"
#include "kern/clock.h"
#include "kern/irq.h"
#include "kern/kcrt.h"
#include "kern/klog.h"
#include "kern/thread.h"
#include "kern/vm-commit.h"
#include "vm-commit-logic.h"
#include <hal/hal.h>
#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/*
 * How long after a line about a refused kernel allocation the next one may
 * be written, in milliseconds: the first gap, the second, and every later
 * one.  A line that comes PHYS_REFUSAL_QUIET_MS or more after the one before
 * starts again at the first gap.  A machine that stays short of memory would
 * otherwise push its own boot messages out of the log.
 */
#define PHYS_REFUSAL_GAP_FIRST_MS	1000ULL
#define PHYS_REFUSAL_GAP_SECOND_MS	10000ULL
#define PHYS_REFUSAL_GAP_LATER_MS	60000ULL
#define PHYS_REFUSAL_QUIET_MS		120000ULL

/* The most bytes of a line about a refused kernel allocation, its NUL included. */
#define PHYS_REFUSAL_LINE_BYTES		160U

/*
 * The reserve the kernel has always kept, in pages, once it has been
 * worked out (0 until then), and the floors the commit books publish (0
 * until they start).
 *
 * The first depends on the managed memory only, which does not change, so
 * it is worked out when it is first needed.  The floors are separate
 * variables so that the answer is the same whenever the books start: nothing
 * holds on to an earlier answer.
 */
static atomic_uint_t free_min_old_pages;
static atomic_uint_t floor_frame_pages;
static atomic_uint_t floor_kernel_pages;

/*
 * The book of the free memory, the count of pages freed, and the lock that
 * guards both.
 *
 * The lock is a leaf with no rank: nothing else is taken or logged while it
 * is held, so physical memory can be claimed from under any other lock and
 * from an interrupt.  The HAL's exact reading is made outside it.
 */
static struct vm_phys_book phys_book;
static uint64_t phys_freed_pages;
static atomic_uint_t phys_lock;

/*
 * When a refused kernel allocation was last logged, how long after it the
 * next line may come (0 until the first line), and how many have been
 * refused since then without a line of their own.
 * Guarded by phys_lock; they are kept for the life of the kernel.
 */
static uint64_t phys_refusal_log_ms;
static uint64_t phys_refusal_gap_ms;
static unsigned phys_refusal_unlogged;

/* Takes the lock with interrupts off; reports whether they were on. */
static bool phys_lock_enter(void);

/* Releases the lock and restores the interrupt state. */
static void phys_lock_leave(bool enabled);

/* Gives the floor in pages. */
static uint64_t phys_floor_pages(enum vm_phys_floor floor);

/* Notes in the calling thread that a claim was refused. */
static void phys_note_shortage(enum vm_phys_floor floor, size_t pages, uint64_t freed_mark);

/* Names the architecture the kernel is built for, as the table arithmetic knows it. */
static enum vm_pt_arch phys_arch(void);

/* Logs a refused kernel allocation, less often while the refusals go on. */
static void phys_report_refusal(int floor_refused, size_t pages);

/*
 * Reports the reserve of free pages a user frame may not take.
 */
size_t
vm_free_min_pages(
	void)
{
	struct hal_memstat stats;
	size_t minimum;
	size_t floor;

	/* Works the old reserve out when it is first needed. */
	minimum = atomic_load_acquire(&free_min_old_pages);
	if (minimum == 0) {
		/* Takes a share of managed memory, with a floor for a small machine. */
		hal_get_memstat(&stats);
		minimum = (size_t)vm_free_min_old(
		    (uint64_t)stats.physical_total / VM_COMMIT_PAGE_SIZE);
		atomic_store_release(&free_min_old_pages, (unsigned)minimum);
	}

	/* Reports the larger of the old reserve and the published floor. */
	floor = atomic_load_acquire(&floor_frame_pages);
	return floor > minimum ? floor : minimum;
}

/*
 * Publishes the frame floor.
 */
void
vm_phys_floor_frame_set(
	size_t pages)
{
	atomic_store_release(&floor_frame_pages, (unsigned)pages);
}

/*
 * Publishes the kernel floor.
 */
void
vm_phys_floor_kernel_set(
	size_t pages)
{
	atomic_store_release(&floor_kernel_pages, (unsigned)pages);
}

/*
 * Claims pages of physical memory against a floor.
 *
 * The claim is counted first, so allocations running at the same time see
 * each other and cannot together pass the floor.  When the estimate of the
 * free memory is short the HAL is asked for the exact count, outside the
 * lock; the answer is judged together with the count of pages taken when it
 * was read, so that a page taken meanwhile is counted twice (which only
 * makes the answer more careful) and never missed.
 */
int
vm_phys_take(
	size_t pages,
	enum vm_phys_floor floor)
{
	struct vm_phys_book reading;
	struct hal_memstat stats;
	uint64_t floor_pages;
	uint64_t freed_mark;
	uint64_t taken_before;
	bool enabled;
	int enough;

	/* Nothing to claim is always allowed. */
	if (pages == 0)
		return 0;

	/* Works out the floor, which may ask the HAL, before the lock is taken. */
	floor_pages = phys_floor_pages(floor);

	/* Counts the claim and asks the estimate. */
	enabled = phys_lock_enter();
	vm_phys_book_claim(&phys_book, pages);
	enough = vm_phys_book_enough(&phys_book, floor_pages);
	taken_before = vm_phys_book_refresh_start(&phys_book);
	phys_lock_leave(enabled);
	if (enough)
		return 0;

	/* Asks the HAL for the exact free memory, outside the lock. */
	hal_get_memstat(&stats);

	/*
	 * Keeps the reading for the next claim and judges this one by the
	 * reading itself.  The book keeps the newer of two readings, and one
	 * taken at the same count as the book's replaces it; judging by the
	 * book alone would hold a low reading after memory is freed and
	 * nothing has been taken to move the count.
	 */
	enabled = phys_lock_enter();
	vm_phys_book_write_begin(&phys_book);
	vm_phys_book_write_set(&phys_book, taken_before,
	    (uint64_t)stats.physical_free / VM_COMMIT_PAGE_SIZE);
	vm_phys_book_write_end(&phys_book);
	reading = phys_book;
	reading.snapshot = (uint64_t)stats.physical_free / VM_COMMIT_PAGE_SIZE;
	reading.base = taken_before;
	enough = vm_phys_book_enough(&reading, floor_pages);
	if (!enough)
		vm_phys_book_cancel(&phys_book, pages);
	freed_mark = phys_freed_pages;
	phys_lock_leave(enabled);
	if (enough)
		return 0;

	/* Refused: notes why, for a thread that will wait for memory. */
	phys_note_shortage(floor, pages, freed_mark);
	return ENOMEM;
}

/*
 * Ends a claim whose allocation ran.
 */
void
vm_phys_settle(
	size_t pages)
{
	bool enabled;
	bool owed;

	/* The pages move from claimed to taken. */
	enabled = phys_lock_enter();
	owed = phys_book.inflight >= pages;
	vm_phys_book_settle(&phys_book, pages);
	phys_lock_leave(enabled);

	/* A claim ended that was never made, or ended twice, is a mistake in the caller. */
#ifdef CONFIG_VM_COMMIT_VERIFY
	if (!owed)
		HAL_FATAL("physical claim settled beyond what is in flight");
#else
	(void)owed;
#endif
}

/*
 * Ends a claim whose allocation did not run.
 */
void
vm_phys_cancel(
	size_t pages)
{
	bool enabled;
	bool owed;

	/* The pages go back; nothing was taken. */
	enabled = phys_lock_enter();
	owed = phys_book.inflight >= pages;
	vm_phys_book_cancel(&phys_book, pages);
	phys_lock_leave(enabled);

	/* A claim ended that was never made, or ended twice, is a mistake in the caller. */
#ifdef CONFIG_VM_COMMIT_VERIFY
	if (!owed)
		HAL_FATAL("physical claim cancelled beyond what is in flight");
#else
	(void)owed;
#endif
}

/*
 * Notes that pages went back to the allocator.
 */
void
vm_phys_freed(
	size_t pages)
{
	bool enabled;

	/* Adds them to the count a waiting thread compares. */
	enabled = phys_lock_enter();
	phys_freed_pages += pages;
	phys_lock_leave(enabled);
}

/*
 * Gives the count of pages freed so far.
 */
uint64_t
vm_phys_freed_mark(
	void)
{
	uint64_t mark;
	bool enabled;

	/* Reads the count under the lock. */
	enabled = phys_lock_enter();
	mark = phys_freed_pages;
	phys_lock_leave(enabled);

	/* Reports the count. */
	return mark;
}

/*
 * Counts pages as pinned kernel memory and claims them from the kernel floor.
 */
int
vm_phys_kernel_take(
	size_t pages)
{
	int error;

	/* Counts the pages, which the limits may refuse. */
	error = vm_commit_pin(VM_COMMIT_PIN_KERNEL, pages);
	if (error != 0) {
		/* The books' limits refused: say so, or nothing tells which refusal a caller saw. */
		phys_report_refusal(0, pages);
		return ENOMEM;
	}

	/* Claims them against the kernel floor, and takes the count back when it is refused. */
	error = vm_phys_take(pages, VM_PHYS_FLOOR_KERNEL);
	if (error != 0) {
		vm_commit_unpin(VM_COMMIT_PIN_KERNEL, pages);

		/* The free memory is below the kernel's floor: say so, after the count is taken back. */
		phys_report_refusal(1, pages);
		return ENOMEM;
	}

	/* Succeeded. */
	return 0;
}

/*
 * Ends the claim of an allocation of the kernel that ran.
 */
void
vm_phys_kernel_settle(
	size_t pages)
{
	vm_phys_settle(pages);
}

/*
 * Undoes the count and the claim of an allocation of the kernel that failed.
 */
void
vm_phys_kernel_cancel(
	size_t pages)
{
	/* Ends the claim and takes the count back. */
	vm_phys_cancel(pages);
	vm_commit_unpin(VM_COMMIT_PIN_KERNEL, pages);
}

/*
 * Takes the count back of memory of the kernel that went to the HAL.
 */
void
vm_phys_kernel_freed(
	size_t pages)
{
	/* Takes the count back, and notes the pages as freed. */
	vm_commit_unpin(VM_COMMIT_PIN_KERNEL, pages);
	vm_phys_freed(pages);
}

/*
 * Gives the pages the HAL may take to map a range.
 */
size_t
vm_phys_map_pages_for_range(
	uint64_t start,
	uint64_t end)
{
	struct vm_pt_shape shape;

	/* Counts the tables of the range and prices them, a table and a record each. */
	shape = vm_pt_shape_for_arch(phys_arch());
	return (size_t)vm_pt_pages_for_tables(vm_pt_tables_for_range(start, end, &shape));
}

/*
 * Gives the pages a fork takes before it maps a run.
 */
size_t
vm_phys_fork_run_pages(
	uint64_t run_start,
	uint64_t run_end)
{
	struct vm_pt_shape shape;

	/* Takes the smaller of two pages for each page of the run and two for each table of it. */
	shape = vm_pt_shape_for_arch(phys_arch());
	return (size_t)vm_fork_prealloc_pages(run_start, run_end, &shape);
}

/*
 * Takes the lock with interrupts off.
 */
static bool
phys_lock_enter(
	void)
{
	bool enabled;

	enabled = hal_irq_disable();

	/* Spins for the lock. */
	while (!atomic_try_acquire_zero(&phys_lock))
		hal_compiler_barrier();

	/* Reports the interrupt state to restore. */
	return enabled;
}

/*
 * Releases the lock and restores the interrupt state.
 */
static void
phys_lock_leave(
	bool enabled)
{
	atomic_store_release(&phys_lock, 0U);

	/* Turns interrupts on only when they were on before. */
	if (enabled)
		hal_irq_enable();
}

/*
 * Gives the floor in pages.
 */
static uint64_t
phys_floor_pages(
	enum vm_phys_floor floor)
{
	/* The frame floor is the larger of the old reserve and the published one. */
	if (floor == VM_PHYS_FLOOR_FRAME)
		return vm_free_min_pages();

	/* The kernel floor is 0 until the books publish it. */
	if (floor == VM_PHYS_FLOOR_KERNEL)
		return atomic_load_acquire(&floor_kernel_pages);

	/* A budget set aside beforehand has no floor. */
	return 0;
}

/*
 * Notes in the calling thread that a claim was refused.
 */
static void
phys_note_shortage(
	enum vm_phys_floor floor,
	size_t pages,
	uint64_t freed_mark)
{
	struct thread *thread;

	/*
	 * An interrupt runs on the thread it interrupted, which did not ask
	 * for this claim: the note is not its own to write.
	 */
	if (kern_in_interrupt())
		return;

	/* Early in the boot there is no thread to note it in. */
	thread = thread_current();
	if (thread == NULL)
		return;

	/* Writes the floor, the pages and the count of pages freed at that moment. */
	thread->vm_last_shortage.floor = floor;
	thread->vm_last_shortage.pages = pages;
	thread->vm_last_shortage.freed_mark = freed_mark;
}

/*
 * Logs a refused kernel allocation, less often while the refusals go on.
 *
 * A kernel allocation is refused with interrupts off and in an interrupt, so
 * the line goes to the kernel's log only (dmesg) and not to the consoles:
 * waiting for a serial line would stop the caller for milliseconds.  A line
 * the log cannot take within its bound is dropped.  The caller must not hold
 * the lock of the free memory, that of the books or those of the HAL's
 * memory statistics, which are taken here one at a time.
 */
static void
phys_report_refusal(
	int floor_refused,
	size_t pages)
{
	struct vm_commit_stats stats;
	struct hal_memstat memory;
	char line[PHYS_REFUSAL_LINE_BYTES];
	const char *reason;
	uint64_t now;
	uint64_t since;
	uint64_t pinned_room;
	uint64_t available;
	unsigned unlogged;
	bool enabled;
	int length;
	int log;

	/* Decides whether this refusal gets a line, and counts it when it does not. */
	enabled = phys_lock_enter();
	now = kern_ticks_to_ms(clock_ticks());
	since = now - phys_refusal_log_ms;
	log = 1;
	if (since < phys_refusal_gap_ms)
		log = 0;
	unlogged = 0;
	if (log) {
		unlogged = phys_refusal_unlogged;
		phys_refusal_unlogged = 0;
		phys_refusal_log_ms = now;

		/* Sets the gap to the next line, longer while the refusals go on. */
		if (phys_refusal_gap_ms == 0 || since >= PHYS_REFUSAL_QUIET_MS)
			phys_refusal_gap_ms = PHYS_REFUSAL_GAP_FIRST_MS;
		else if (phys_refusal_gap_ms == PHYS_REFUSAL_GAP_FIRST_MS)
			phys_refusal_gap_ms = PHYS_REFUSAL_GAP_SECOND_MS;
		else
			phys_refusal_gap_ms = PHYS_REFUSAL_GAP_LATER_MS;
	} else {
		phys_refusal_unlogged++;
	}
	phys_lock_leave(enabled);
	if (!log)
		return;

	/* Reads the books and the free memory for the line. */
	vm_commit_get_stats(&stats);
	hal_get_memstat(&memory);

	/* Names the refusal: the floor, or the limit of the books that the pages pass. */
	pinned_room = vm_commit_available_pages(stats.pinned_limit_pages,
	    stats.root_reserve_p_pages, 0, stats.pinned_used_pages);
	if (floor_refused) {
		reason = "floor";
	} else if ((uint64_t)pages > pinned_room) {
		reason = "commit P";
	} else {
		reason = "commit T";
	}

	/* Says what was refused, what the books still give an ordinary user, and the free memory. */
	available = vm_commit_available_pages(stats.limit_pages,
	    stats.root_reserve_t_pages + stats.kernel_share_pages,
	    stats.used_pages - stats.lock_anon_pages,
	    stats.pinned_used_pages);
	length = kern_snprintf(line, sizeof(line),
	    "kern: kernel memory refused (%s): %u pages; available=%llu free=%llu KiB (%u more)\n",
	    reason,
	    (unsigned)pages,
	    (unsigned long long)(available * VM_COMMIT_PAGE_SIZE / 1024U),
	    (unsigned long long)(memory.physical_free / 1024U),
	    unlogged);

	/* Records it in the log without waiting; the longest line fits the buffer. */
	if (length > 0 && (size_t)length < sizeof(line))
		(void)kern_log_write_unblocked(line, (size_t)length);
}

/*
 * Names the architecture the kernel is built for.
 */
static enum vm_pt_arch
phys_arch(
	void)
{
#if defined(__x86_64__)
	return VM_PT_ARCH_X86_64;
#elif defined(__aarch64__)
	return VM_PT_ARCH_ARM64;
#elif defined(__riscv)
	return VM_PT_ARCH_RISCV64;
#else
	return VM_PT_ARCH_OTHER;
#endif
}
