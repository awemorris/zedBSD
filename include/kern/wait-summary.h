/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a process's threads are waiting for, summed for a diagnostic.
 *
 * A thread that goes to sleep leaves the address its sleep was entered from
 * and the name of the queue it sleeps on in its own thread structure, and
 * clears the address when it wakes.  The system device adds the threads of
 * a process one by one into a summary: how many are alive, how many of
 * those are asleep, how many of the sleepers are not open to a signal, and
 * where the first of them sleeps.  A process that does not die on SIGKILL can then
 * be traced to the line of the kernel that holds it, by looking the address
 * up in the kernel image.
 *
 * Nothing here reads a kernel object or takes a lock, so the arithmetic can
 * be tested on its own.  The fields a sleeping thread writes are read by
 * another CPU without a lock; a torn read yields a wrong address or a
 * partly copied name, never an invalid access, and the diagnostic accepts
 * that.
 */

#ifndef KERN_KERN_WAIT_SUMMARY_H
#define KERN_KERN_WAIT_SUMMARY_H

#include <stddef.h>
#include <stdint.h>

/* The bytes of a wait queue's name that a thread keeps, with the NUL. */
#define WAIT_NAME_MAX	16U

/*
 * What a thread counts as, taken from its scheduling state and not from its
 * wait record: a woken thread keeps the record until it runs again, and a
 * thread that has ended but is not yet joined has none.
 *
 * WAIT_THREAD_GONE: the thread has not been started yet or cannot run again
 * (ended, or the idle thread); it is not counted.  WAIT_THREAD_RUNS: ready or
 * running.  WAIT_THREAD_SLEEPS: asleep in the kernel.
 */
#define WAIT_THREAD_GONE	0U
#define WAIT_THREAD_RUNS	1U
#define WAIT_THREAD_SLEEPS	2U

/*
 * The sum over the threads of one process.
 *
 * first_pc is zero while no sleeping thread with an address has been added;
 * the name is then empty.  The counts only ever grow.  live counts the
 * threads that can run or are asleep, and sleeping is a part of it.
 */
struct wait_summary {
	uintptr_t first_pc;
	char first_name[WAIT_NAME_MAX];
	uint32_t live;
	uint32_t sleeping;
	uint32_t uninterruptible;
};

/*
 * Copies a queue's name into a fixed buffer, cut to fit with the NUL.
 *
 * A null name gives an empty string.  The buffer always ends in a NUL, also
 * when the source changes while it is copied.
 */
static __inline void
wait_name_copy(
	char *destination,
	const char *source)
{
	size_t index;

	/* A sleep that names no queue leaves an empty name. */
	if (source == NULL) {
		destination[0] = '\0';
		return;
	}

	/* Copies up to the end of the buffer less the NUL. */
	for (index = 0U; index < WAIT_NAME_MAX - 1U; index++) {
		destination[index] = source[index];
		if (source[index] == '\0')
			return;
	}

	/* Cuts a longer name. */
	destination[WAIT_NAME_MAX - 1U] = '\0';
}

/* Starts a summary with nothing in it. */
static __inline void
wait_summary_init(
	struct wait_summary *summary)
{
	size_t index;

	/* No sleeping thread yet. */
	summary->first_pc = 0U;
	summary->live = 0U;
	summary->sleeping = 0U;
	summary->uninterruptible = 0U;
	for (index = 0U; index < WAIT_NAME_MAX; index++)
		summary->first_name[index] = '\0';
}

/*
 * Adds one thread to a summary.
 *
 * state_class is WAIT_THREAD_GONE, WAIT_THREAD_RUNS or WAIT_THREAD_SLEEPS,
 * chosen by the caller from the thread's scheduling state.  pc is the
 * address the thread's sleep was entered from; interruptible says the sleep
 * was open to a signal; name is the thread's recorded queue name.  Only a
 * sleeping thread uses the last three.  A thread that is gone changes
 * nothing, and one that runs counts as alive only.
 */
static __inline void
wait_summary_add_thread(
	struct wait_summary *summary,
	unsigned state_class,
	uintptr_t pc,
	unsigned interruptible,
	const char *name)
{
	/* A thread that is gone adds nothing. */
	if (state_class == WAIT_THREAD_GONE)
		return;

	/* A thread that can run is alive and not asleep, whatever it records. */
	summary->live++;
	if (state_class != WAIT_THREAD_SLEEPS)
		return;

	/* Counts the sleeping thread. */
	summary->sleeping++;

	/* Counts it again when no signal can end its sleep. */
	if (interruptible == 0U)
		summary->uninterruptible++;

	/*
	 * The first sleeping thread that has an address names where the
	 * process waits; a thread read before its address was written is
	 * passed over for the next one.
	 */
	if (summary->first_pc == 0U && pc != 0U) {
		summary->first_pc = pc;
		wait_name_copy(summary->first_name, name);
	}
}

#endif
