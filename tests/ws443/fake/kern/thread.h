/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread interface of the host tests.
 *
 * It shadows the kernel header, which does not compile on the host (it pulls
 * in the signal types that clash with the host libc), and declares the calls
 * the driver uses with the kernel's signatures.  fake-kern.c implements them
 * with pthreads.
 */

#ifndef KERN_KERN_THREAD_H
#define KERN_KERN_THREAD_H

#include <stdint.h>

struct thread;

struct thread *
thread_current(void);

#define curthread	(thread_current())

int
kthread_create(
	void (*entry)(void *),
	void *arg,
	int priority,
	struct thread **result);

void
thread_start(
	struct thread *thread);

void
thread_ref(
	struct thread *thread);

void
thread_release(
	struct thread *thread);

int
thread_wait(
	struct thread *thread,
	int *status);

int
kern_thread_wait_exit_until(
	struct thread *thread,
	uint64_t deadline);

void
kern_thread_start_detached(
	struct thread *thread);

#endif
