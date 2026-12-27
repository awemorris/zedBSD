/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

/*
 * Threads that run one at a time, for tests/file-append-chunks-host-test.c.
 */

#ifndef FILE_APPEND_CHUNKS_THREADS_H
#define FILE_APPEND_CHUNKS_THREADS_H

/* Makes the thread of a number, which runs its entry once it is given the turn. */
void
turn_thread(
	unsigned number,
	void (*entry)(void));

/* Gives the turn to a thread, and returns when the caller has it back. */
void
turn_give(
	unsigned number);

/* Gives the turn to a thread for good; the caller's entry returns after it. */
void
turn_leave(
	unsigned number);

/* Reports the number of the running thread. */
unsigned
turn_number(void);

#endif
