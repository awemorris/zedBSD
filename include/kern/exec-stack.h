/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The size of the main thread's stack of a new image.
 *
 * The stack is one fixed mapping made at exec, committed in full, so its size
 * is decided once from the soft RLIMIT_STACK of the process and from how much
 * of the address space limit is left.  The program's own PT_GNU_STACK size is
 * not an input.
 */

#ifndef KERN_KERN_EXEC_STACK_H
#define KERN_KERN_EXEC_STACK_H

#include <stddef.h>
#include <stdint.h>
#include <kern/page.h>

/* The soft RLIMIT_STACK a fresh process starts with, the usual 8 MiB. */
#define EXEC_STACK_DEFAULT_SIZE		(8U * 1024U * 1024U)

/* The least stack a new image gets, even when the soft limit is lower. */
#define EXEC_STACK_MIN			(128U * 1024U)

/*
 * The most stack a new image gets, even when the soft limit is higher or
 * infinite.  The whole size is committed at exec, so this bounds what one
 * process takes from the commit pool.
 */
#define EXEC_STACK_RESERVE_MAX		(64U * 1024U * 1024U)

/* The inaccessible page below the stack. */
#define EXEC_STACK_GUARD_SIZE		KERN_PAGE_SIZE

/*
 * Decides the size of the main stack of a new image.
 *
 * soft is the process's soft RLIMIT_STACK (RLIM_INFINITY for none), and
 * address_budget is how many bytes of the address space limit are still free
 * for the stack and its guard.  The size is the soft limit rounded up to a
 * page, held within EXEC_STACK_MIN and EXEC_STACK_RESERVE_MAX, then cut to
 * what the budget leaves after the guard.  It fails with ENOMEM when not even
 * EXEC_STACK_MIN fits, and with EINVAL when size_out is NULL.
 */
int
exec_stack_reserve_size(
	uint64_t soft,
	uint64_t address_budget,
	size_t *size_out);

#endif
