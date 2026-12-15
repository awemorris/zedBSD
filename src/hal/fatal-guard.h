/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The guard every architecture's fatal stop takes first: hal_fatal(),
 * hal_assert() and the stops of the HAL that end in them.
 *
 * The first CPU to stop owns the stop.  It prints its report, asks every
 * other CPU that is up to stop and, once kernel_entry() is about to be
 * called, hands the stop to kernel_fatal_handler().  The owner may stop
 * again while the kernel works on the stop (a fault or an assertion inside
 * the handler): it then prints nothing more, asks the other CPUs to stop
 * once more and hands the stop over again.  The kernel bounds how deep that
 * goes; the guard also stops handing over after HAL_FATAL_GUARD_AGAIN_MAX
 * such entries, for a stop the kernel cannot count (one that comes before
 * the kernel has taken the panic).  Any other CPU that stops meanwhile
 * halts without printing.
 *
 * A CPU is named by a value that is unique to it and that is read without
 * any check that can itself stop (the architecture says which value).  A
 * CPU whose value cannot be read is named HAL_FATAL_GUARD_CPU_UNKNOWN; such
 * a CPU can own the stop but is never taken for its owner again, since two
 * of them could not be told apart, and its stop is not handed to the
 * kernel, which could not name the CPU either.
 *
 * Everything here is inline and touches only the guard it is given, so a
 * host test can include this file.  It takes no lock and never waits.
 */

#ifndef HAL_FATAL_GUARD_H
#define HAL_FATAL_GUARD_H

/* The value of a CPU whose own value cannot be read; every value above it is taken as this. */
#define HAL_FATAL_GUARD_CPU_UNKNOWN (~0U - 1U)

/* How many times the owner is handed over again before it only halts. */
#define HAL_FATAL_GUARD_AGAIN_MAX 4U

/* What a stop does after it has taken the guard. */
enum hal_fatal_entry {
	HAL_FATAL_ENTRY_FIRST,	/* this CPU now owns the stop: report, stop the others, hand over */
	HAL_FATAL_ENTRY_AGAIN,	/* this CPU owned it already: print nothing, ask the others to stop again, hand over again */
	HAL_FATAL_ENTRY_OTHER,	/* another CPU owns it, or this CPU cannot be told from it: halt without printing */
	HAL_FATAL_ENTRY_HALT	/* the owner came back more than HAL_FATAL_GUARD_AGAIN_MAX times: halt without printing or handing over */
};

/*
 * The guard of one HAL.  Storage of static duration (zero) is an untaken
 * guard before kernel_entry().
 */
struct hal_fatal_guard {
	volatile unsigned owner;	/* 0, or the owner's value plus 1 (never 0 once set); set once, never cleared */
	volatile unsigned again;	/* AGAIN entries so far; written by the owner only */
	volatile unsigned kernel_ready;	/* 1 from just before kernel_entry(); never cleared */
};

/*
 * Takes the guard for the calling CPU.
 *
 * guard: the HAL's guard; not NULL.  cpu: the calling CPU's value, unique
 * to it and read without a check that can stop (0 before the HAL starts
 * other CPUs); a value above HAL_FATAL_GUARD_CPU_UNKNOWN is taken as
 * HAL_FATAL_GUARD_CPU_UNKNOWN, so the stored owner is never 0.
 * Interrupts must be disabled on the calling CPU, so that cpu stays its
 * value.
 * Returns FIRST when the guard was untaken (it now names cpu, with one
 * compare-and-exchange of acquire-release order); AGAIN when it names cpu
 * already, cpu is not HAL_FATAL_GUARD_CPU_UNKNOWN and fewer than
 * HAL_FATAL_GUARD_AGAIN_MAX AGAIN entries came before (the count is then
 * raised by one); HALT when it names cpu already, cpu is known and that
 * many came before; OTHER otherwise.  Never waits.
 */
static inline enum hal_fatal_entry
hal_fatal_guard_enter(
	struct hal_fatal_guard *guard,
	unsigned cpu)
{
	unsigned expected;
	unsigned stored;
	unsigned count;
	int taken;

	/* Folds every value above the unknown one into it, so that cpu + 1 never wraps to 0. */
	if (cpu > HAL_FATAL_GUARD_CPU_UNKNOWN)
		cpu = HAL_FATAL_GUARD_CPU_UNKNOWN;

	/* The owner is stored as the value plus one, so that 0 stays "untaken". */
	stored = cpu + 1U;

	/* Takes the guard when nobody owns it; otherwise learns who does. */
	expected = 0U;
	taken = __atomic_compare_exchange_n(
	    &guard->owner,
	    &expected,
	    stored,
	    0,
	    __ATOMIC_ACQ_REL,
	    __ATOMIC_ACQUIRE);
	if (taken)
		return HAL_FATAL_ENTRY_FIRST;

	/* A CPU that cannot be told from another one is never the owner again. */
	if (cpu == HAL_FATAL_GUARD_CPU_UNKNOWN)
		return HAL_FATAL_ENTRY_OTHER;

	/* Another CPU owns the stop. */
	if (expected != stored)
		return HAL_FATAL_ENTRY_OTHER;

	/* The owner has come back too often for the kernel to be left to count it. */
	count = __atomic_load_n(&guard->again, __ATOMIC_RELAXED);
	if (count >= HAL_FATAL_GUARD_AGAIN_MAX)
		return HAL_FATAL_ENTRY_HALT;

	/* Counts this entry; only the owner writes the count, so no other CPU races for it. */
	(void)__atomic_add_fetch(&guard->again, 1U, __ATOMIC_RELAXED);

	/* The owner stops again: it hands over once more. */
	return HAL_FATAL_ENTRY_AGAIN;
}

/*
 * Marks that kernel_entry() is about to be called: from now on a stop is
 * handed to the kernel.  Called once by the boot CPU immediately before its
 * call of kernel_entry() (release order).
 */
static inline void
hal_fatal_guard_kernel_entered(
	struct hal_fatal_guard *guard)
{
	/* Publishes the mark after everything the HAL set up before the call. */
	__atomic_store_n(&guard->kernel_ready, 1U, __ATOMIC_RELEASE);
}

/*
 * Reports 1 when a stop is to be handed to kernel_fatal_handler(), that is
 * once hal_fatal_guard_kernel_entered() has been called (acquire order),
 * else 0.  A stop reads this once and uses that answer throughout.
 */
static inline int
hal_fatal_guard_hands_over(
	const struct hal_fatal_guard *guard)
{
	unsigned ready;

	/* Reads the mark once. */
	ready = __atomic_load_n(&guard->kernel_ready, __ATOMIC_ACQUIRE);
	if (ready != 0U)
		return 1;

	/* kernel_entry() has not been called: the HAL halts as it did. */
	return 0;
}

#endif
