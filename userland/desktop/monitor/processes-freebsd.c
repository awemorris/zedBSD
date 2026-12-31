/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU card's processes on FreeBSD: not read yet, so the card shows its
 * graph alone.
 */

#include "processes.h"

#include <errno.h>

/*
 * Says that the processes cannot be read.
 */
int
sm_processes_begin(
	struct sm_processes *list)
{
	(void)list;

	/* Not supported. */
	return ENOTSUP;
}

/*
 * Gives no process.
 */
int
sm_processes_next(
	struct sm_processes *list,
	struct sm_process *process)
{
	(void)list;
	(void)process;

	/* At the end at once. */
	return ENOENT;
}

/*
 * Closes nothing.
 */
void
sm_processes_end(
	struct sm_processes *list)
{
	(void)list;
}

/*
 * Says that a process cannot be read.
 */
int
sm_processes_one(
	struct sm_processes *list,
	int pid,
	struct sm_process *process)
{
	(void)list;
	(void)pid;
	(void)process;

	/* Not supported. */
	return ENOTSUP;
}
