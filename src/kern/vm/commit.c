/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commitment accounting that bounds anonymous and pinned memory.
 *
 * There are two books: the anonymous memory that may go to swap (anon) and
 * the pinned memory by kind (see vm_commit_pin_kind).  Locked anonymous
 * memory stays in the anonymous book and is in the pinned book too, so what
 * counts against T is the reservation less the locked part of it.  The
 * arithmetic is in vm-commit-logic.c; this file holds the books, the lock
 * around them and the question of who is asking.
 */

#include "kern/vm-commit.h"
#include "kern/vm-phys.h"
#include "kern/atomic.h"
#include "kern/clock.h"
#include "kern/cred.h"
#include "kern/hal-window.h"
#include "kern/irq.h"
#include "kern/klog.h"
#include "kern/process.h"
#include "kern/sched.h"
#include "kern/swap.h"
#include "kern/thread.h"
#include "kern/vm-object.h"
#include "kern/vm-reclaim.h"
#include "vm-commit-logic.h"
#include <hal/hal.h>
#include <kern/kcrt.h>
#include <uapi/errno.h>
#include <limits.h>
#include <stdint.h>

/* The kinds of the public enum and of the arithmetic's book are the same, in the same order. */
_Static_assert((int)VM_COMMIT_PIN_KERNEL == (int)VM_PINNED_KERNEL &&
    (int)VM_COMMIT_PIN_PAGES == (int)VM_PINNED_PAGES &&
    (int)VM_COMMIT_PIN_EXEC == (int)VM_PINNED_EXEC &&
    (int)VM_COMMIT_PIN_META == (int)VM_PINNED_META &&
    (int)VM_COMMIT_PIN_PT == (int)VM_PINNED_PT &&
    (int)VM_COMMIT_PIN_SPACE == (int)VM_PINNED_SPACE &&
    (int)VM_COMMIT_PIN_THREAD == (int)VM_PINNED_THREAD &&
    (int)VM_COMMIT_PIN_HALFIX == (int)VM_PINNED_HALFIX &&
    (int)VM_COMMIT_PIN_PIN == (int)VM_PINNED_PIN &&
    (int)VM_COMMIT_PIN_LOCK == (int)VM_PINNED_LOCK &&
    (int)VM_COMMIT_PIN_KIND_COUNT == (int)VM_PINNED_KIND_COUNT,
    "the pinned kinds of the header and of the arithmetic must agree");

/* The log of a stall is written at most once in this many milliseconds. */
#define VM_STALL_LOG_INTERVAL_MS	60000ULL

/* The log of a difference found by the audit is written at most once in this many milliseconds. */
#define VM_AUDIT_LOG_INTERVAL_MS	600000ULL

/*
 * The commitment accounting that bounds anonymous memory.
 *
 * It holds the physical and swap capacity, the limit those two add up to,
 * and how much of that limit is already committed.
 */
static struct vm_commit_stats commit_stats;

/*
 * The pinned book, the limits derived from it and the sizes they were
 * derived from.
 */
static struct vm_pinned_book commit_pinned;
static struct vm_commit_limits commit_limits;
static uint64_t commit_r0_pages;
static uint64_t commit_rres_pages;
static uint64_t commit_ram_pages;

/*
 * The metadata pools: the record slots reserved and the slabs that exist,
 * and what a slab of the pool holds.
 */
static uint64_t commit_meta_slots[VM_META_POOL_COUNT];
static uint64_t commit_meta_slabs[VM_META_POOL_COUNT];
static const uint64_t commit_meta_per_slab[VM_META_POOL_COUNT] = {
	VM_META_PAGE_PER_SLAB,
	VM_META_PRIVATE_PER_SLAB,
	(uint64_t)VM_OBJECT_PAGE_SLAB_CAPACITY(VM_COMMIT_PAGE_SIZE)
};

/* The leaf tables of the HAL's stack window the books have counted so far. */
static uint64_t commit_halfix_tables;

/* The page tables the HAL held when the books started, which the audit subtracts. */
static uint64_t commit_page_table_base;

/*
 * The tables of the HAL's windows the window books counted when the books
 * started.  The audit subtracts them from the books' count of today, as it
 * does the tables above, and they are written only by an attempt to start
 * that succeeds.
 */
static uint64_t commit_window_tables_base;

/*
 * The generation of the attempts to start the books.
 *
 * An attempt makes it odd before it reads the window books and the memory,
 * and even again when it ends, however it ends.  A call of a window function
 * that began before the books started reads it, to learn whether an attempt
 * was reading while the call was in progress; see vm_commit_init_generation().
 * Attempts are made one after another, by one thread.
 */
static uint64_t commit_init_generation;

/* When the log of a stall and of the audit were last written, and whether they were. */
static uint64_t commit_stall_log_ms;
static int commit_stall_logged;
static uint64_t commit_audit_log_ms;
static int commit_audit_logged;

/*
 * The lock that guards everything above.
 *
 * It is a leaf: nothing else is taken or logged while it is held, so the
 * books can be touched from under any other lock.  It has no rank for the
 * same reason (the heap's lock is of the same kind).
 */
static atomic_uint_t commit_lock;

/*
 * Whether the commitment limit has been published.
 *
 * Until it is, nothing can commit and a swap resize only seeds the
 * accounting rather than changing a live limit.
 */
static atomic_uint_t commit_initialized;

static int commit_init_attempt(uint64_t window_total);
static uint64_t commit_anon_locked(bool enabled);

/* Tells whether the limits are published; the store that publishes them is a release. */
static inline int
commit_started(
	void)
{
	return atomic_load_acquire(&commit_initialized) != 0U;
}

/*
 * Whether a swap capacity has been seeded before initialization.
 *
 * The prepared manager and the published backend must agree on the
 * capacity, so initialization compares against what a resize left here.
 */
static int commit_swap_seeded;

/* Takes the lock with interrupts off; reports whether they were on. */
static bool
commit_lock_enter(
	void)
{
	bool enabled;

	enabled = hal_irq_disable();

	/* Spins for the lock. */
	while (!atomic_try_acquire_zero(&commit_lock))
		hal_compiler_barrier();

	/* Reports the interrupt state to restore. */
	return enabled;
}

/* Releases the lock and restores the interrupt state. */
static void
commit_lock_leave(
	bool enabled)
{
	atomic_store_release(&commit_lock, 0U);

	/* Turns interrupts on only when they were on before. */
	if (enabled)
		hal_irq_enable();
}

/*
 * Tells who is asking for memory: the kernel and the superuser may use the
 * reserve that an ordinary user may not.
 *
 * The first row that fits decides.
 */
static enum vm_commit_actor_class
vm_commit_actor(
	void)
{
	struct thread *thread;

	/* There is no thread yet early in the boot: the kernel itself. */
	thread = thread_current();
	if (thread == NULL)
		return VM_COMMIT_ACTOR_PRIV;

	/* A handler of an interrupt works for the kernel. */
	if (kern_in_interrupt())
		return VM_COMMIT_ACTOR_PRIV;

	/* A kernel thread belongs to process0. */
	if (thread->proc == &process0)
		return VM_COMMIT_ACTOR_PRIV;

	/* A system call of the superuser runs with the credential it took at its entry. */
	if (thread->cred != NULL && cred_is_superuser(thread->cred))
		return VM_COMMIT_ACTOR_PRIV;

	/*
	 * Everything else is an ordinary user, including a fault of a user
	 * thread, which has not taken a credential and whose process's
	 * credential may change under it.
	 */
	return VM_COMMIT_ACTOR_USER;
}

/*
 * Derives the limits from the books' sizes.  The lock is held.
 */
static void
commit_limits_derive(
	void)
{
	commit_limits = vm_commit_limits_from_reserve(commit_r0_pages,
	    commit_rres_pages, commit_stats.swap_pages, commit_ram_pages);
	commit_stats.physical_pages =
	    commit_r0_pages > commit_rres_pages ?
	    commit_r0_pages - commit_rres_pages : 0;
	commit_stats.limit_pages = commit_limits.t_limit;
}

/*
 * Adds pinned pages to a kind by force.  The lock is held.
 *
 * Before the books start everything is counted this way; afterwards it is
 * the exception and is counted as one.
 */
static void
commit_pinned_force(
	enum vm_commit_pin_kind kind,
	uint64_t pages)
{
	vm_pinned_add(&commit_pinned, (enum vm_pinned_kind)kind, pages);
	if (commit_started())
		commit_stats.forced_after_init++;
}

/*
 * Gives the anonymous reservation that is not locked: what counts against T
 * beside the pinned book, which already holds the locked part.  The lock is
 * held; the caller says how to leave it.
 */
static uint64_t
commit_anon_locked(
	bool enabled)
{
	/* More locked than committed means the books are wrong. */
	if (commit_stats.lock_anon_pages > commit_stats.used_pages) {
		commit_lock_leave(enabled);
		HAL_FATAL("VM locked pages exceed the commit");
	}

	/* Succeeded: the reservation without the locked part. */
	return commit_stats.used_pages - commit_stats.lock_anon_pages;
}

/*
 * Checks that a request for more pinned pages is inside the limits for the
 * actor, leaving share of the kernel's share of T free, and notes a refusal
 * that only the reserve for the superuser caused.  The lock is held.
 */
static int
commit_pinned_fits(
	enum vm_commit_actor_class actor,
	uint64_t add_pinned,
	uint64_t share,
	bool enabled)
{
	enum vm_commit_check answer;
	uint64_t anonymous;
	unsigned refused;

	/* Asks the limits with the unlocked reservation and the pinned total as they stand. */
	anonymous = commit_anon_locked(enabled);
	answer = vm_commit_limit_check(actor, &commit_limits,
	    anonymous, vm_pinned_total(&commit_pinned), 0,
	    add_pinned, share, &refused);
	if (refused)
		commit_stats.user_refused++;

	/* Succeeded when no limit is passed. */
	return answer == VM_COMMIT_CHECK_OK;
}

/*
 * Computes the limits from the free physical memory and the swap capacity.
 *
 * A swap size seeded earlier by vm_commit_resize_swap() must match the
 * published backend, otherwise the initialization is retried later.
 */
int
vm_commit_init(
	void)
{
	uint64_t window_total;
	uint64_t window_inflight;
	uint64_t previous;
	int error;

	/*
	 * Opens the generation, which an odd number marks, before anything is
	 * read: a call of a window function that sees it odd, or sees it
	 * change, was in progress while this attempt read.
	 */
	previous = atomic_u64_fetch_add_release(&commit_init_generation, 1U);
#ifdef CONFIG_VM_COMMIT_VERIFY
	if ((previous & 1U) != 0U)
		HAL_FATAL("VM commit attempts to start overlap");
#else
	(void)previous;
#endif

	/* Orders the opening of the generation before the reads that follow it. */
	hal_mb();

	/*
	 * Reads the tables of the window books before the memory, so that a
	 * table that is in both is counted in the base twice rather than in
	 * neither.
	 */
	kern_hal_window_tables(&window_total, &window_inflight);

	/* Reads the memory and starts the books if it can. */
	error = commit_init_attempt(window_total);

	/* Closes the generation, whatever the attempt reported. */
	(void)atomic_u64_fetch_add_release(&commit_init_generation, 1U);

	/* Reports what the attempt reported. */
	return error;
}

/*
 * Reads the generation of the attempts to start the books.
 */
uint64_t
vm_commit_init_generation(
	void)
{
	/* Succeeded: the generation, read as an acquire so that a published start is seen with it. */
	return atomic_u64_load_acquire(&commit_init_generation);
}

/*
 * Makes one attempt to start the books, given the tables the window books
 * counted before the attempt began to read.
 */
static int
commit_init_attempt(
	uint64_t window_total)
{
	struct hal_memstat memory;
	struct swap_backend *swap;
	struct vm_floor_input floor_input;
	struct vm_floors floors;
	uint32_t swap_pages;
	uint32_t swap_free;
	uint64_t kernel_before;
	uint64_t kernel_after;
	unsigned small_memory;
	bool enabled;

	swap_pages = 0;
	swap_free = 0;

	/*
	 * Reads what the kernel has counted for itself before the memory, and
	 * again after it: an allocation counts itself before the memory leaves
	 * the free pages and a release counts itself after the memory returns,
	 * so the smaller of the two never counts a page both as free and as
	 * the kernel's.
	 */
	enabled = commit_lock_enter();
	kernel_before = commit_pinned.kind[VM_PINNED_KERNEL];
	commit_lock_leave(enabled);

	/* Reads the memory and the swap outside the lock, where they take locks of their own. */
	hal_get_memstat(&memory);
	swap = swap_system_backend();
	if (swap != NULL)
		(void)swap_get_stats(swap, &swap_pages, &swap_free);

	/*
	 * Works out the floors and the reserve from the CPUs, the memory and
	 * the kind of build.  They depend on nothing the books hold, so the
	 * arithmetic is done outside the lock.
	 */
	small_memory = 0;
#ifdef CONFIG_VM_IO_TOKEN_MIN
	small_memory = 1;
#endif
	floor_input = vm_floor_input_for((uint64_t)hal_cpu_count(),
	    (uint64_t)memory.physical_total / VM_COMMIT_PAGE_SIZE, small_memory);
	floors = vm_commit_limits_compute(&floor_input);

	/* Rejects a second initialization. */
	enabled = commit_lock_enter();
	if (commit_started()) {
		commit_lock_leave(enabled);
		return EBUSY;
	}

	/*
	 * The prepared manager and published backend must describe the same
	 * capacity before user commitment can begin.
	 */
	if (!commit_swap_seeded) {
		commit_stats.swap_pages = swap_pages;
	} else if (commit_stats.swap_pages != swap_pages) {
		commit_lock_leave(enabled);
		return EAGAIN;
	}

	/*
	 * The memory the books manage is what is free now and what the
	 * kernel has already counted for itself, which was free once.  The
	 * other pinned kinds are reservations that are no larger than what
	 * they stand for, and adding them would count memory twice.
	 */
	commit_ram_pages = (uint64_t)memory.physical_total / VM_COMMIT_PAGE_SIZE;
	commit_r0_pages = (uint64_t)memory.physical_free / VM_COMMIT_PAGE_SIZE;
	kernel_after = commit_pinned.kind[VM_PINNED_KERNEL];
	commit_r0_pages += kernel_before < kernel_after ? kernel_before : kernel_after;
	commit_rres_pages = floors.rres;
	commit_page_table_base = memory.page_table_count;

	/* Publishes the limits; a zero limit means nothing can ever commit. */
	commit_limits_derive();
	if (commit_stats.limit_pages == 0) {
		commit_lock_leave(enabled);
		return ENOMEM;
	}

	/* Keeps the window tables of the attempt that succeeds, and of no other. */
	commit_window_tables_base = window_total;

	/* Publishes the floors the claims of physical memory are judged by, with the limits. */
	vm_phys_floor_frame_set((size_t)floors.lf);
	vm_phys_floor_kernel_set((size_t)floors.lk);
	atomic_store_release(&commit_initialized, 1U);

	commit_lock_leave(enabled);

	/* Reports the initialized accounting. */
	return 0;
}

/*
 * Tells whether the limits have been published.
 */
int
vm_commit_initialized(
	void)
{
	return commit_started();
}

/*
 * Replaces the swap capacity in the commit limit.
 *
 * The caller states the capacity it expects to replace, so a concurrent
 * change is detected.  Before initialization the new capacity only seeds
 * the accounting.
 */
int
vm_commit_resize_swap(
	uint64_t expected_pages,
	uint64_t replacement_pages)
{
	struct vm_commit_limits candidate;
	uint64_t anonymous;
	uint64_t limit;
	bool enabled;

	/* Rejects a resize based on a stale capacity. */
	enabled = commit_lock_enter();
	if (commit_stats.swap_pages != expected_pages) {
		commit_lock_leave(enabled);
		return EAGAIN;
	}

	/* Rejects a limit that would overflow. */
	if (replacement_pages > UINT64_MAX - commit_stats.physical_pages) {
		commit_lock_leave(enabled);
		return EOVERFLOW;
	}

	/*
	 * Rejects a limit below what the books hold.  After the start the
	 * limit is the one the derivation would give, which differs from the
	 * plain sum on a machine whose memory is smaller than the reserve.
	 */
	limit = commit_stats.physical_pages + replacement_pages;
	if (commit_started()) {
		candidate = vm_commit_limits_from_reserve(commit_r0_pages,
		    commit_rres_pages, replacement_pages, commit_ram_pages);
		anonymous = commit_anon_locked(enabled);
		if (!vm_commit_total_fits(anonymous,
		    vm_pinned_total(&commit_pinned), candidate.t_limit)) {
			commit_lock_leave(enabled);
			return ENOMEM;
		}
	}

	/* Publishes the new capacity, seeding the accounting when early. */
	commit_stats.swap_pages = replacement_pages;
	if (commit_started()) {
		commit_limits_derive();
	} else {
		commit_stats.limit_pages = limit;
		commit_swap_seeded = 1;
	}

	commit_lock_leave(enabled);

	/* Reports the accepted resize. */
	return 0;
}

/*
 * Commits pages against the limit.
 */
int
vm_commit_reserve(
	size_t bytes)
{
	enum vm_commit_actor_class actor;
	enum vm_commit_check answer;
	unsigned refused;
	uint64_t anonymous;
	uint64_t pages;
	bool enabled;

	/* Rejects an empty or unaligned reservation. */
	if (bytes == 0 || (bytes & (VM_COMMIT_PAGE_SIZE - 1U)) != 0)
		return EINVAL;
	pages = bytes / VM_COMMIT_PAGE_SIZE;

	/* Finds who asks before the lock. */
	actor = vm_commit_actor();

	/* A reservation before initialization is a programming error. */
	enabled = commit_lock_enter();
	if (!commit_started()) {
		commit_lock_leave(enabled);
		HAL_FATAL("VM commit before initialization");
	}

	/* Refuses to exceed the limit. */
	anonymous = commit_anon_locked(enabled);
	answer = vm_commit_limit_check(actor, &commit_limits,
	    anonymous, vm_pinned_total(&commit_pinned), pages, 0, 0,
	    &refused);
	if (refused)
		commit_stats.user_refused++;
	if (answer != VM_COMMIT_CHECK_OK) {
		commit_lock_leave(enabled);
		return ENOMEM;
	}

	commit_stats.used_pages += pages;

	commit_lock_leave(enabled);

	/* Reports the committed pages. */
	return 0;
}

/*
 * Returns committed pages to the limit.
 */
void
vm_commit_release(
	size_t bytes)
{
	uint64_t anonymous;
	uint64_t pages;
	bool enabled;

	/* An empty or unaligned release is a programming error. */
	if (bytes == 0 || (bytes & (VM_COMMIT_PAGE_SIZE - 1U)) != 0)
		HAL_FATAL("invalid VM commit release");
	pages = bytes / VM_COMMIT_PAGE_SIZE;

	/* A release before initialization is a programming error. */
	enabled = commit_lock_enter();
	if (!commit_started()) {
		commit_lock_leave(enabled);
		HAL_FATAL("VM commit release before initialization");
	}

	/* Releasing more than was committed and is not locked is a programming error. */
	anonymous = commit_anon_locked(enabled);
	if (pages > anonymous) {
		commit_lock_leave(enabled);
		HAL_FATAL("VM commit accounting underflow");
	}

	commit_stats.used_pages -= pages;

	commit_lock_leave(enabled);
}

/*
 * Counts locked memory in the pinned book, keeping apart the part of it that
 * the anonymous book already holds, so that T does not see that part twice.
 */
int
vm_commit_lock(
	uint64_t pages,
	uint64_t anon,
	int exempt)
{
	enum vm_commit_actor_class actor;
	enum vm_commit_check answer;
	uint64_t anonymous;
	uint64_t half;
	uint64_t locked;
	unsigned refused;
	bool enabled;
	int over_half;

	/* Nothing to count. */
	if (pages == 0)
		return 0;

	/* The anonymous pages are some of the pages being locked. */
	if (anon > pages)
		HAL_FATAL("VM lock of more anonymous pages than pages");

	/* The caller says who it acts for: a fault has no credential of its own. */
	actor = VM_COMMIT_ACTOR_USER;
	if (exempt)
		actor = VM_COMMIT_ACTOR_PRIV;

	/* Before the limits exist nothing is committed, and the rest is counted without a check. */
	enabled = commit_lock_enter();
	if (!commit_started()) {
		if (anon != 0) {
			commit_lock_leave(enabled);
			HAL_FATAL("VM lock of committed memory before initialization");
		}
		vm_pinned_add(&commit_pinned, VM_PINNED_LOCK, pages);
		commit_lock_leave(enabled);
		return 0;
	}

	/* The anonymous pages being locked must be committed and not locked yet. */
	anonymous = commit_anon_locked(enabled);
	if (anon > anonymous) {
		commit_lock_leave(enabled);
		HAL_FATAL("VM lock of pages that are not committed");
	}

	/* Asks the limits as if the anonymous pages had already left that side. */
	answer = vm_commit_limit_check(actor, &commit_limits, anonymous - anon,
	    vm_pinned_total(&commit_pinned), 0, pages, 0, &refused);

	/* Holds a caller that is not exempt to half of the pinned limit, whoever locked before. */
	over_half = 0;
	half = commit_limits.p_limit / 2U;
	locked = commit_pinned.kind[VM_PINNED_LOCK];
	if (!exempt) {
		if (locked > half)
			over_half = 1;
		else if (pages > half - locked)
			over_half = 1;
	}

	/* A user refused by the reserve alone, or past the half whatever else refused, is counted once. */
	if (refused || over_half)
		commit_stats.user_refused++;

	/* Counts nothing when either refuses. */
	if (answer != VM_COMMIT_CHECK_OK || over_half) {
		commit_lock_leave(enabled);
		return ENOMEM;
	}

	/* Counts both, the pinned pages and the anonymous ones among them. */
	vm_pinned_add(&commit_pinned, VM_PINNED_LOCK, pages);
	commit_stats.lock_anon_pages += anon;

	commit_lock_leave(enabled);

	/* Succeeded: the pages are counted as locked. */
	return 0;
}

/*
 * Takes locked memory out of the books, both counts together or neither.
 *
 * The locked anonymous pages are some of the locked pages, before and after.
 */
void
vm_commit_unlock(
	uint64_t pages,
	uint64_t anon)
{
	uint64_t locked;
	bool enabled;
	int failed;

	/* Gives the pages back unless the two counts would no longer fit each other. */
	enabled = commit_lock_enter();
	locked = commit_pinned.kind[VM_PINNED_LOCK];
	if (anon > pages || anon > commit_stats.lock_anon_pages)
		failed = 1;
	else if (pages > locked || commit_stats.lock_anon_pages - anon > locked - pages)
		failed = 1;
	else
		failed = vm_pinned_sub(&commit_pinned, VM_PINNED_LOCK, pages);
	if (!failed)
		commit_stats.lock_anon_pages -= anon;
	commit_lock_leave(enabled);

	/* Giving back more than is locked is a programming error. */
	if (failed)
		HAL_FATAL("VM lock accounting underflow");
}

/*
 * Counts pinned memory of a kind.
 */
int
vm_commit_pin(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	enum vm_commit_actor_class actor;
	uint64_t share;
	bool enabled;

	/* A kind that does not exist is a programming error. */
	if ((unsigned)kind >= (unsigned)VM_COMMIT_PIN_KIND_COUNT)
		HAL_FATAL("invalid VM pin kind");

	/* Nothing to count. */
	if (pages == 0)
		return 0;

	actor = vm_commit_actor();

	/* Before the limits exist everything is counted, without a check. */
	enabled = commit_lock_enter();
	if (!commit_started()) {
		vm_pinned_add(&commit_pinned, (enum vm_pinned_kind)kind, pages);
		commit_lock_leave(enabled);
		return 0;
	}

	/* Counts the pages when the limits for the actor allow it; a large request must also leave the kernel's share. */
	share = vm_commit_pin_share(&commit_limits, pages);
	if (!commit_pinned_fits(actor, pages, share, enabled)) {
		commit_lock_leave(enabled);
		return ENOMEM;
	}
	vm_pinned_add(&commit_pinned, (enum vm_pinned_kind)kind, pages);

	commit_lock_leave(enabled);

	/* Reports the counted pages. */
	return 0;
}

/*
 * Gives pinned pages of a kind back.
 */
void
vm_commit_unpin(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	bool enabled;
	int failed;

	/* A kind that does not exist is a programming error. */
	if ((unsigned)kind >= (unsigned)VM_COMMIT_PIN_KIND_COUNT)
		HAL_FATAL("invalid VM pin kind");

	/* Takes the pages out of the book. */
	enabled = commit_lock_enter();
	failed = vm_pinned_sub(&commit_pinned, (enum vm_pinned_kind)kind, pages);
	commit_lock_leave(enabled);

	/* Giving back more than the kind holds is a programming error. */
	if (failed)
		HAL_FATAL("VM pinned accounting underflow");
}

/*
 * Counts pinned memory without looking at the limits.
 */
void
vm_commit_pin_forced(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	bool enabled;

	/* A kind that does not exist is a programming error. */
	if ((unsigned)kind >= (unsigned)VM_COMMIT_PIN_KIND_COUNT)
		HAL_FATAL("invalid VM pin kind");

	/* Counts the pages whatever the limits say. */
	enabled = commit_lock_enter();
	commit_pinned_force(kind, pages);
	commit_lock_leave(enabled);
}

/*
 * Counts pinned memory without refusing, and says whether the limit was passed.
 */
int
vm_commit_pin_unchecked(
	enum vm_commit_pin_kind kind,
	size_t pages)
{
	enum vm_commit_check answer;
	uint64_t anonymous;
	unsigned refused;
	bool enabled;
	int over;

	/* A kind that does not exist is a programming error. */
	if ((unsigned)kind >= (unsigned)VM_COMMIT_PIN_KIND_COUNT)
		HAL_FATAL("invalid VM pin kind");

	/* Nothing to count. */
	if (pages == 0)
		return 0;

	/*
	 * Counts the pages whatever the limits say.  Before the limits exist
	 * nothing is over; afterwards the question is asked as the kernel
	 * itself, whoever the thread works for, since a thread that holds an
	 * I/O token does the kernel's work.
	 */
	over = 0;
	enabled = commit_lock_enter();
	if (commit_started()) {
		anonymous = commit_anon_locked(enabled);
		answer = vm_commit_limit_check(VM_COMMIT_ACTOR_PRIV, &commit_limits,
		    anonymous, vm_pinned_total(&commit_pinned), 0,
		    pages, 0, &refused);
		if (answer != VM_COMMIT_CHECK_OK)
			over = 1;
	}
	vm_pinned_add(&commit_pinned, (enum vm_pinned_kind)kind, pages);
	commit_lock_leave(enabled);

	/* Reports whether the pages went past the limit of the kernel. */
	return over;
}

/*
 * Notes that pinned memory was left counted above the limit.
 */
void
vm_commit_forced_note(
	void)
{
	bool enabled;

	/* Counts the excess so that the audit reports it. */
	enabled = commit_lock_enter();
	commit_stats.forced_after_init++;
	commit_lock_leave(enabled);
}

/*
 * Reports the pages that a pool's reservation and slabs are charged.
 */
static uint64_t
commit_meta_pool_charge(
	enum vm_meta_pool pool)
{
	return vm_commit_meta_charge(commit_meta_slots[pool],
	    commit_meta_slabs[pool], commit_meta_per_slab[pool]);
}

/*
 * Reserves record slots of a metadata pool.
 */
int
vm_commit_meta_reserve(
	enum vm_meta_pool pool,
	size_t slots)
{
	enum vm_commit_actor_class actor;
	uint64_t before;
	uint64_t after;
	bool enabled;

	/* A pool that does not exist is a programming error. */
	if ((unsigned)pool >= (unsigned)VM_META_POOL_COUNT)
		HAL_FATAL("invalid VM metadata pool");

	/* Nothing to reserve. */
	if (slots == 0)
		return 0;

	actor = vm_commit_actor();
	enabled = commit_lock_enter();

	/* A reservation that overflows the count cannot be met. */
	if (slots > UINT64_MAX - commit_meta_slots[pool]) {
		commit_lock_leave(enabled);
		return ENOMEM;
	}

	/* Prices the slabs the larger reservation fills. */
	before = commit_meta_pool_charge(pool);
	commit_meta_slots[pool] += slots;
	after = commit_meta_pool_charge(pool);

	/* Counts the new slabs inside the limits, once the limits exist. */
	if (after > before && commit_started() &&
	    !commit_pinned_fits(actor, after - before, 0, enabled)) {
		commit_meta_slots[pool] -= slots;
		commit_lock_leave(enabled);
		return ENOMEM;
	}
	if (after > before)
		vm_pinned_add(&commit_pinned, VM_PINNED_META, after - before);

	commit_lock_leave(enabled);

	/* Reports the reserved slots. */
	return 0;
}

/*
 * Gives record slots of a metadata pool back.
 */
void
vm_commit_meta_unreserve(
	enum vm_meta_pool pool,
	size_t slots)
{
	uint64_t before;
	uint64_t after;
	bool enabled;
	int failed;

	/* A pool that does not exist is a programming error. */
	if ((unsigned)pool >= (unsigned)VM_META_POOL_COUNT)
		HAL_FATAL("invalid VM metadata pool");

	/* Gives the slots back and the slabs they no longer fill. */
	enabled = commit_lock_enter();
	failed = slots > commit_meta_slots[pool];
	if (!failed) {
		before = commit_meta_pool_charge(pool);
		commit_meta_slots[pool] -= slots;
		after = commit_meta_pool_charge(pool);
		if (before > after)
			failed = vm_pinned_sub(&commit_pinned, VM_PINNED_META,
			    before - after);
	}
	commit_lock_leave(enabled);

	/* Giving back more than is reserved is a programming error. */
	if (failed)
		HAL_FATAL("VM metadata reservation underflow");
}

/*
 * Notes that a slab was added to a pool.
 */
void
vm_commit_meta_slab_added(
	enum vm_meta_pool pool)
{
	uint64_t before;
	uint64_t after;
	bool enabled;

	/* A pool that does not exist is a programming error. */
	if ((unsigned)pool >= (unsigned)VM_META_POOL_COUNT)
		HAL_FATAL("invalid VM metadata pool");

	/* Prices the slabs with the new one. */
	enabled = commit_lock_enter();
	before = commit_meta_pool_charge(pool);
	commit_meta_slabs[pool]++;
	after = commit_meta_pool_charge(pool);

	/*
	 * A slab the reservation does not cover is counted by force and
	 * noted: the reservation was too small.
	 */
	if (after > before) {
		commit_pinned_force(VM_COMMIT_PIN_META, after - before);
		if (commit_started())
			commit_stats.meta_overrun++;
	}
	commit_lock_leave(enabled);
}

/*
 * Notes that a slab was removed from a pool.
 */
void
vm_commit_meta_slab_removed(
	enum vm_meta_pool pool)
{
	uint64_t before;
	uint64_t after;
	bool enabled;
	int failed;

	/* A pool that does not exist is a programming error. */
	if ((unsigned)pool >= (unsigned)VM_META_POOL_COUNT)
		HAL_FATAL("invalid VM metadata pool");

	/* Removes the slab and gives back the pages it was charged. */
	enabled = commit_lock_enter();
	failed = commit_meta_slabs[pool] == 0;
	if (!failed) {
		before = commit_meta_pool_charge(pool);
		commit_meta_slabs[pool]--;
		after = commit_meta_pool_charge(pool);
		if (before > after)
			failed = vm_pinned_sub(&commit_pinned, VM_PINNED_META,
			    before - after);
	}
	commit_lock_leave(enabled);

	/* Removing a slab that was never added is a programming error. */
	if (failed)
		HAL_FATAL("VM metadata slab underflow");
}

/*
 * Takes pages from the pin reserve of the calling thread.
 */
int
vm_commit_thread_pin_take(
	size_t pages)
{
	struct thread *thread;

	/* Only a thread has a reserve, and only what it has kept can be taken. */
	thread = thread_current();
	if (thread == NULL || pages > thread->vm_pin_spare)
		return ENOSPC;

	thread->vm_pin_spare -= (unsigned)pages;

	/* Reports the pages taken. */
	return 0;
}

/*
 * Gives pages back to the pin reserve of the calling thread.
 */
void
vm_commit_thread_pin_give(
	size_t pages)
{
	struct thread *thread;

	/* Only the thread that took them can give them back. */
	thread = thread_current();
	if (thread == NULL)
		HAL_FATAL("VM pin reserve returned outside a thread");

	/* A reserve larger than it was made is a programming error. */
	if (pages > VM_COMMIT_PIN_THREAD_PAGES ||
	    thread->vm_pin_spare + pages > VM_COMMIT_PIN_THREAD_PAGES)
		HAL_FATAL("VM pin reserve overflow");

	thread->vm_pin_spare += (unsigned)pages;
}

/*
 * Raises the high-water mark of the stack window's leaf tables.
 */
int
vm_commit_halfix_high_water(
	size_t tables)
{
	enum vm_commit_actor_class actor;
	uint64_t pages;
	bool enabled;

	actor = vm_commit_actor();
	enabled = commit_lock_enter();

	/* A mark that is not higher counts nothing. */
	if (tables <= commit_halfix_tables) {
		commit_lock_leave(enabled);
		return 0;
	}

	/* Counts the tables above the mark inside the limits. */
	pages = vm_pt_pages_for_tables(tables - commit_halfix_tables);
	if (commit_started() && !commit_pinned_fits(actor, pages, 0, enabled)) {
		commit_lock_leave(enabled);
		return ENOMEM;
	}
	vm_pinned_add(&commit_pinned, VM_PINNED_HALFIX, pages);
	commit_halfix_tables = tables;

	commit_lock_leave(enabled);

	/* Reports the raised mark. */
	return 0;
}

/*
 * Copies the current commit statistics.
 */
void
vm_commit_get_stats(
	struct vm_commit_stats *output)
{
	bool enabled;
	unsigned kind;

	/* Ignores a missing record. */
	if (output == NULL)
		return;

	/* Copies the statistics under the lock. */
	enabled = commit_lock_enter();

	kern_memcpy(output, &commit_stats, sizeof(*output));
	for (kind = 0; kind < (unsigned)VM_COMMIT_PIN_KIND_COUNT; kind++)
		output->pinned_kind_pages[kind] = commit_pinned.kind[kind];
	output->pinned_used_pages = vm_pinned_total(&commit_pinned);
	output->pinned_limit_pages = commit_limits.p_limit;
	output->reserve_pages = commit_started() ? commit_rres_pages : 0;
	output->working_min_pages = commit_limits.wmin;
	output->root_reserve_t_pages = commit_limits.root_t;
	output->root_reserve_p_pages = commit_limits.root_p;
	output->kernel_share_pages = commit_limits.kernel_share;

	commit_lock_leave(enabled);

	/* The frame floor is the memory a user frame must leave. */
	output->floor_frame_pages = vm_free_min_pages();

	/* The interrupt depth keeps its own counts, outside the books' lock. */
	output->irq_trampoline_records = kern_irq_trampoline_records();
	output->irq_depth_switches = kern_irq_depth_switches();
}

/*
 * Reports the time in milliseconds for the rate limit of the logs.
 */
static uint64_t
commit_now_ms(
	void)
{
	return kern_ticks_to_ms(sched_ticks());
}

/*
 * Names a stall site for the log.
 */
static const char *
commit_stall_site_name(
	enum vm_stall_site site)
{
	switch (site) {
	case VM_STALL_ANON_FRAME:
		return "anon frame";
	case VM_STALL_OBJECT_FRAME:
		return "object frame";
	case VM_STALL_MAP:
		return "page table";
	case VM_STALL_RETRY_MEMORY:
		return "retry for memory";
	case VM_STALL_BUF_LINE:
		return "buffer line";
	case VM_STALL_IO_TOKEN:
		return "I/O token";
	default:
		return "unknown";
	}
}

/*
 * Notes that a wait for memory lasted too long.
 *
 * Physical memory or the kernel's commit ran short of what the books
 * promised.  Nothing is killed or stopped: the log says who waited, what the
 * books held, how much swap there is and what the waits have cost, so the
 * administrator can end a process or add swap.
 */
void
vm_commit_stall_note(
	enum vm_stall_site site,
	uint64_t waited_ms)
{
	struct vm_commit_stats stats;
	struct vm_shortage_stats shortage;
	struct hal_memstat memory;
	struct swap_backend *swap;
	struct thread *thread;
	const char *name;
	uint32_t swap_total;
	uint32_t swap_free;
	uint64_t now;
	long pid;
	bool enabled;
	int storable;
	int log;

	/* A short wait is nothing to report. */
	if (waited_ms < VM_STALL_REPORT_MS)
		return;

	/* Counts the stall and decides whether this one is logged. */
	now = commit_now_ms();
	enabled = commit_lock_enter();
	commit_stats.stalls++;
	log = !commit_stall_logged ||
	    now - commit_stall_log_ms >= VM_STALL_LOG_INTERVAL_MS;
	if (log) {
		commit_stall_logged = 1;
		commit_stall_log_ms = now;
	}
	commit_lock_leave(enabled);
	if (!log)
		return;

	/* Reads the books and the memory for the log, outside the lock. */
	vm_commit_get_stats(&stats);
	hal_get_memstat(&memory);

	/* Reads the swap, which may be absent, and the cost of the waits. */
	swap = swap_system_backend();
	swap_total = 0U;
	swap_free = 0U;
	if (swap != NULL)
		(void)swap_get_stats(swap, &swap_total, &swap_free);
	storable = swap_can_store();
	vm_reclaim_get_shortage_stats(&shortage);

	/* Names who waited; the kernel's own threads have no command. */
	thread = thread_current();
	name = "kernel";
	pid = 0L;
	if (thread != NULL && thread->proc != NULL &&
	    thread->proc->command[0] != '\0') {
		name = thread->proc->command;
		pid = (long)thread->proc->pid;
	}

	/* Says what happened and what the books held. */
	kern_logf("kern: VM STALL: a thread has waited %llu s for memory (%s): %s (pid %ld)\n",
	    (unsigned long long)(waited_ms / 1000U),
	    commit_stall_site_name(site), name, pid);
	kern_logf("kern: VM STALL: physical memory or the kernel's commit ran short; nothing is killed\n");
	kern_logf("kern: VM STALL: page faults keep waiting, system calls fail with ENOMEM; end a process or add swap with swapon\n");
	kern_logf("kern: VM STALL: commit limit=%llu used=%llu pinned=%llu/%llu kernel=%llu pin=%llu lock=%llu reserve=%llu wmin=%llu root=%llu/%llu\n",
	    (unsigned long long)stats.limit_pages,
	    (unsigned long long)stats.used_pages,
	    (unsigned long long)stats.pinned_used_pages,
	    (unsigned long long)stats.pinned_limit_pages,
	    (unsigned long long)stats.pinned_kind_pages[VM_COMMIT_PIN_KERNEL],
	    (unsigned long long)stats.pinned_kind_pages[VM_COMMIT_PIN_PIN],
	    (unsigned long long)stats.pinned_kind_pages[VM_COMMIT_PIN_LOCK],
	    (unsigned long long)stats.reserve_pages,
	    (unsigned long long)stats.working_min_pages,
	    (unsigned long long)stats.root_reserve_t_pages,
	    (unsigned long long)stats.root_reserve_p_pages);
	kern_logf("kern: VM STALL: free=%llu floor=%llu\n",
	    (unsigned long long)(memory.physical_free / VM_COMMIT_PAGE_SIZE),
	    (unsigned long long)stats.floor_frame_pages);
	if (swap_total == 0U)
		kern_logf("kern: VM STALL: swap: none\n");
	else if (!storable)
		kern_logf("kern: VM STALL: swap: full\n");
	else
		kern_logf("kern: VM STALL: swap: %u of %u slots free\n",
		    (unsigned)swap_free, (unsigned)swap_total);
	kern_logf("kern: VM STALL: waits=%llu timeouts=%llu scans=%llu scanned=%llu scan total=%llu us longest=%llu us\n",
	    (unsigned long long)shortage.waits,
	    (unsigned long long)shortage.timeouts,
	    (unsigned long long)shortage.scans,
	    (unsigned long long)shortage.scanned,
	    (unsigned long long)shortage.scan_us,
	    (unsigned long long)shortage.scan_us_max);
	kern_logf("kern: VM STALL: hal tables=%u tasks=%u meta overrun=%llu forced=%llu\n",
	    (unsigned)memory.page_table_count, (unsigned)memory.task_count,
	    (unsigned long long)stats.meta_overrun,
	    (unsigned long long)stats.forced_after_init);
	kern_logf("kern: VM STALL: irq records=%llu depth switches=%llu\n",
	    (unsigned long long)stats.irq_trampoline_records,
	    (unsigned long long)stats.irq_depth_switches);
}

/*
 * Compares the books with what the kernel really holds.
 *
 * It only reports: nothing is killed and nothing stops.
 */
void
vm_commit_audit(
	void)
{
	struct hal_memstat memory;
	struct vm_commit_stats stats;
	uint64_t now;
	uint64_t tables;
	uint64_t allowed;
	uint64_t window_total;
	uint64_t window_inflight;
	uint64_t window_allowed;
	bool enabled;
	int meta_bad;
	int forced_bad;
	int tables_bad;
	int log;

	/* Reads the memory and the clock first, as they take locks of their own. */
	hal_get_memstat(&memory);
	vm_commit_get_stats(&stats);
	now = commit_now_ms();

	/*
	 * Reads the window books after the memory: a table the HAL made is in
	 * a call's share until the call ends and in the total after, so read
	 * in this order the memory never holds a table the books lack.
	 */
	kern_hal_window_tables(&window_total, &window_inflight);

	/* Page tables beyond the reservation, the window and the base mean a table that nobody paid for. */
	enabled = commit_lock_enter();
	window_allowed = window_inflight;
	if (window_total > commit_window_tables_base)
		window_allowed += window_total - commit_window_tables_base;
	allowed = stats.pinned_kind_pages[VM_COMMIT_PIN_PT] /
	    VM_PT_PAGES_PER_TABLE + commit_halfix_tables + window_allowed;
	tables = memory.page_table_count > commit_page_table_base ?
	    memory.page_table_count - commit_page_table_base : 0;
	meta_bad = stats.meta_overrun != 0;
	forced_bad = stats.forced_after_init != 0;
	tables_bad = commit_started() && tables > allowed;

	/* Decides whether this report is logged. */
	log = (meta_bad || forced_bad || tables_bad) &&
	    (!commit_audit_logged ||
	    now - commit_audit_log_ms >= VM_AUDIT_LOG_INTERVAL_MS);
	if (log) {
		commit_audit_logged = 1;
		commit_audit_log_ms = now;
	}
	commit_lock_leave(enabled);
	if (!log)
		return;

	/* Says which books differ. */
	if (tables_bad)
		kern_logf("kern: VM AUDIT: page tables %llu exceed what is reserved %llu\n",
		    (unsigned long long)tables, (unsigned long long)allowed);
	if (meta_bad)
		kern_logf("kern: VM AUDIT: metadata slabs beyond the reservation: %llu\n",
		    (unsigned long long)stats.meta_overrun);
	if (forced_bad)
		kern_logf("kern: VM AUDIT: pinned memory counted by force after the start: %llu\n",
		    (unsigned long long)stats.forced_after_init);
}
