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
 * clears the address when it wakes (BUG-788, BUG-789).  The system device
 * adds the threads of a process one by one into a summary: how many are
 * asleep, how many of those sleep without being open to a signal, and where
 * the first of them sleeps.  A process that does not die on SIGKILL can then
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
 * The sum over the threads of one process.
 *
 * first_pc is zero while no sleeping thread has been added; the name is then
 * empty.  The counts only ever grow.
 */
struct wait_summary {
	uintptr_t first_pc;
	char first_name[WAIT_NAME_MAX];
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
	summary->sleeping = 0U;
	summary->uninterruptible = 0U;
	for (index = 0U; index < WAIT_NAME_MAX; index++)
		summary->first_name[index] = '\0';
}

/*
 * Adds one thread to a summary.
 *
 * pc is the address the thread's sleep was entered from, zero when the
 * thread is not asleep; interruptible says the sleep was open to a signal;
 * name is the thread's recorded queue name.  A thread that is not asleep
 * changes nothing.
 */
static __inline void
wait_summary_add(
	struct wait_summary *summary,
	uintptr_t pc,
	unsigned interruptible,
	const char *name)
{
	/* A thread that is not asleep adds nothing. */
	if (pc == 0U)
		return;

	/* Counts the sleeping thread. */
	summary->sleeping++;

	/* Counts it again when no signal can end its sleep. */
	if (interruptible == 0U)
		summary->uninterruptible++;

	/* The first sleeping thread names where the process waits. */
	if (summary->first_pc == 0U) {
		summary->first_pc = pc;
		wait_name_copy(summary->first_name, name);
	}
}

#endif
