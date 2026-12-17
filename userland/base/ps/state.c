/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the state and WCHAN columns of the ps report.
 */

#include <stdio.h>

#include "state.h"

/* The state numbers of KERN_SYSTEM_GET_PROCESS (enum process_state in the kernel). */
#define PS_STATE_RUNNING	1U

/*
 * The letter of each state number, by the number: new and unknown give "?",
 * running R, stopped T, exiting X, zombie Z and dead X.
 *
 * The table is constant: it only maps a number to a letter.
 */
static const char ps_state_letters[] = "?RTXZX";

/*
 * Gives the letter of a process's state.
 *
 * A running process shows R while any thread can run, D when none can run
 * and one waits for something a signal does not end, and S when all of them
 * wait for something a signal ends.
 */
char
ps_state_letter(
	uint32_t state,
	uint32_t threads,
	uint32_t sleeping_threads,
	uint32_t uninterruptible_threads,
	int kernel)
{
	/* A state the table does not have. */
	if (state >= sizeof(ps_state_letters) - 1U)
		return '?';

	/* A process that is not running keeps the letter of its state. */
	if (state != PS_STATE_RUNNING)
		return ps_state_letters[state];

	/* No thread count or a thread that can run: the process runs. */
	if (threads == 0U || sleeping_threads < threads)
		return 'R';

	/* The kernel's own workers wait by design; it is not shown as stuck. */
	if (!kernel && uninterruptible_threads > 0U)
		return 'D';

	/* Succeeded: every thread waits for something a signal ends. */
	return 'S';
}

/* Writes where a process waits. */
void
ps_wchan_text(
	char *out,
	size_t size,
	uint64_t wait_pc)
{
	/* No address: nothing sleeps, or the caller is not told. */
	if (wait_pc == 0U) {
		(void)snprintf(out, size, "-");
		return;
	}

	/* The address, in hexadecimal. */
	(void)snprintf(out, size, "%llx", (unsigned long long)wait_pc);
}
