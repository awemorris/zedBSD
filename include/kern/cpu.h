/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPUs the kernel runs on: which one the caller is on, how many there
 * are, holding off preemption, and describing the CPUs for placing threads.
 */

#ifndef KERN_KERN_CPU_H
#define KERN_KERN_CPU_H

#include <stdint.h>

/*
 * Holds off preemption of the caller on its CPU.
 *
 * While preemption is held off, the scheduler's tick defers a context
 * switch; kern_preempt_enable() runs one that was deferred.  The calls nest:
 * each kern_preempt_disable() is undone by one kern_preempt_enable() on the
 * same CPU, in the same thread.
 *
 * Input: none.
 * Output: none.  The caller's preemption depth on its CPU is one more.
 * Precondition: thread context; the call itself does not sleep.
 * Errors: none.
 * Untrusted input: none.
 */
void
kern_preempt_disable(void);

/*
 * Undoes one kern_preempt_disable().
 *
 * When the depth reaches zero and a context switch was deferred, the caller
 * may give up the CPU before the call returns.
 *
 * Input: none.
 * Output: none.  The caller's preemption depth on its CPU is one less, or
 * stays zero when it was zero.
 * Precondition: thread context, paired with an earlier
 * kern_preempt_disable() of the same thread; no spinlock held, because a
 * deferred switch can be due.
 * Errors: none.
 * Untrusted input: none.
 */
void
kern_preempt_enable(void);

/*
 * Reports the number of the CPU the caller runs on.
 *
 * The answer is stable only while the caller cannot move: with preemption
 * or interrupts disabled, or in interrupt context.
 *
 * Input: none.
 * Output: the CPU's number, from 0 to kern_cpu_count() - 1.
 * Precondition: any context.
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
kern_cpu_current(void);

/*
 * Reports how many CPUs the kernel runs on.
 *
 * CPUs are numbered 0 .. count - 1, and the count does not change once the
 * secondary CPUs have joined the scheduler.
 *
 * Input: none.
 * Output: the number of CPUs, at least 1.
 * Precondition: any context, no lock.
 * Errors: none.
 * Untrusted input: none.
 */
unsigned
kern_cpu_count(void);

/* The rank of the fastest CPU, and the most any CPU is given. */
#define KERN_CPU_PLACE_RANK_FASTEST	1000U

/*
 * The rank of an efficient core when no measured speed is known: below any
 * performance core, as the kinds alone say nothing finer.
 */
#define KERN_CPU_PLACE_RANK_EFFICIENT	700U

/*
 * What one CPU is, for placing threads.
 *
 * One entry describes one CPU, and the table passed to kern_cpu_places_set()
 * has one entry per CPU, indexed by the CPU's number.  The caller fills it
 * and owns it; the call copies it.
 */
struct kern_cpu_place {
	/*
	 * The next CPU of the same core, so that the CPUs of one core form a
	 * ring; a CPU alone in its core names itself.  Range: 0 to the number
	 * of CPUs - 1.
	 */
	uint16_t sibling;

	/*
	 * The speed one thread gets on the CPU while the rest of its core is
	 * idle, comparable across the kinds of core.  Range: 0 to
	 * KERN_CPU_PLACE_RANK_FASTEST.
	 */
	uint16_t rank;
};

/*
 * Publishes the description of every CPU for placing threads.
 *
 * Input: places, a table of count entries, may be released or changed once
 * the call returns; NULL withdraws the description.  count, the number of
 * CPUs the scheduler runs.
 * Output: none.  The table is copied.  A NULL table, a count that is not
 * the number of CPUs, a rank above KERN_CPU_PLACE_RANK_FASTEST, or siblings
 * that do not form rings withdraw the published description, so that every
 * CPU is again its own core of one speed.  A failure to allocate the copy
 * is only logged and leaves the published description as it was.
 * Precondition: thread context; one caller at a time (the caller
 * serializes); takes no CPU lock.
 * Errors: none are reported.
 * Untrusted input: a table that is out of range is withdrawn, never read
 * past its count entries.
 */
void
kern_cpu_places_set(
	const struct kern_cpu_place *places,
	unsigned count);

#endif
