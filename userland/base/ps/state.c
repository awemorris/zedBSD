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

/* Gives the letter of a process's state. */
char
ps_state_letter(
	uint32_t state,
	uint32_t threads,
	uint32_t sleeping_threads)
{
	/* A state the table does not have. */
	if (state >= sizeof(ps_state_letters) - 1U)
		return '?';

	/* A running process whose every thread sleeps is sleeping. */
	if (state == PS_STATE_RUNNING &&
	    threads != 0U &&
	    sleeping_threads >= threads)
		return 'S';

	/* Succeeded: the state's letter. */
	return ps_state_letters[state];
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
