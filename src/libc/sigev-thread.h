/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declares the SIGEV_THREAD service that libc's timers, asynchronous I/O
 * and message queues share: one handler for the reserved signal and one
 * worker thread.
 */

#ifndef LIBC_SIGEV_THREAD_H
#define LIBC_SIGEV_THREAD_H

#include <pthread.h>
#include <signal.h>

/*
 * One kind of SIGEV_THREAD event that shares libc's worker.
 *
 * A source is a constant table owned by the code that raises the event; the
 * service keeps only its address, so the table must live as long as the
 * process.
 */
struct __libc_sigev_source {
	int code;					/* the si_code it owns: SI_TIMER, SI_MESGQ, SI_ASYNCIO */
	int (*mark)(const siginfo_t *information);	/* in the handler; async-signal-safe; 0 when the event is its own */
	void (*dispatch)(void);				/* in the worker: runs what mark recorded */
	void (*fork_child)(void);			/* in the child after fork: forgets everything */
};

/* Adds a source; the first one installs the handler and starts the worker.  0 or an error number. */
int __libc_sigev_register(const struct __libc_sigev_source *source);

/* Runs function(value) as the start function of a new thread made with attributes (NULL for the defaults), as SIGEV_THREAD asks.  0 or an error number. */
int __libc_sigev_start_thread(void (*function)(union sigval), union sigval value, const pthread_attr_t *attributes);

/* In the child after fork: restores the reserved signal, calls every source's fork_child and forgets the worker. */
void __libc_sigev_fork_child(void);

#endif
