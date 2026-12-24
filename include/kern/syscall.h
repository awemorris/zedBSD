/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_KERN_SYSCALL_H
#define KERN_KERN_SYSCALL_H

#include <stdint.h>

struct thread;

/*
 * Relative wait deadlines are computed once per syscall attempt and retained
 * only while the dispatcher redispatches that same attempt, after a
 * transparent stop or for a signal that another thread took.
 */
int
syscall_restart_deadline_after(
	uint64_t ticks,
	uint64_t *deadline);

#ifndef KERN_HEADER_DRIVER_ONLY
/* The system call layer's own calls, which only the kernel uses. */

int
syscall_restart_deadline_rearm(
	uint64_t ticks,
	uint64_t *deadline);

void
syscall_restart_state_begin(
	struct thread *thread);

void
syscall_restart_prepare_stop(
	struct thread *thread);

void
syscall_restart_state_finish(
	struct thread *thread);

void
syscall_init(void);
#endif

#endif
