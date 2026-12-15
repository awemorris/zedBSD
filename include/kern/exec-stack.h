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
 *
 * The mapping (the reserve) is never smaller than EXEC_STACK_RESERVE_MIN, so
 * a program that raises its soft limit after exec still has room.  The soft
 * limit itself is enforced when a page is first touched: a page deeper than
 * the soft limit allows is refused, and the pages between that depth and the
 * end of the mapping are never used.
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
 * The least a new image's stack mapping is, even when the soft limit is lower
 * (a program may raise its soft limit later, up to the hard limit).
 */
#define EXEC_STACK_RESERVE_MIN		(8U * 1024U * 1024U)

/*
 * The most stack a new image gets, even when the soft limit is higher or
 * infinite.  The whole size is committed at exec, so this bounds what one
 * process takes from the commit pool.
 */
#define EXEC_STACK_RESERVE_MAX		(64U * 1024U * 1024U)

/* The inaccessible page below the stack. */
#define EXEC_STACK_GUARD_SIZE		KERN_PAGE_SIZE

/*
 * Returns the depth the soft RLIMIT_STACK allows, in whole pages.
 *
 * soft is the process's soft RLIMIT_STACK (RLIM_INFINITY for none).  The
 * value is the soft limit rounded up to a page and held within
 * EXEC_STACK_MIN and EXEC_STACK_RESERVE_MAX; an infinite or huge soft limit
 * gives EXEC_STACK_RESERVE_MAX.
 */
uint64_t
exec_stack_soft_size(uint64_t soft);

/*
 * Decides the size of the mapping of the main stack of a new image.
 *
 * soft is the process's soft RLIMIT_STACK (RLIM_INFINITY for none), and
 * address_budget is how many bytes of the address space limit are still free
 * for the stack and its guard.  The wanted size is the depth the soft limit
 * allows (exec_stack_soft_size), raised to EXEC_STACK_RESERVE_MIN, and it is
 * cut to what the budget leaves after the guard.  It fails with ENOMEM when
 * not even EXEC_STACK_MIN fits, and with EINVAL when size_out is NULL.
 */
int
exec_stack_reserve_size(
	uint64_t soft,
	uint64_t address_budget,
	size_t *size_out);

/*
 * Decides whether the page at page_address of the main stack may be used.
 *
 * top is the end of the stack mapping, *reach is the lowest page address
 * already allowed (it starts at top), and soft is the soft RLIMIT_STACK.  A
 * page at or above *reach is always allowed, so a page that was allowed once
 * stays usable when the soft limit is lowered.  A page below it is allowed
 * only when it is no deeper than the soft limit allows, and then *reach is
 * lowered to it.  Returns 1 when the page is allowed and 0 when it is not;
 * *reach does not change when it is not.
 */
int
exec_stack_fault_allowed(
	uintptr_t top,
	uintptr_t *reach,
	uint64_t soft,
	uintptr_t page_address);

/*
 * Returns the lowest address of the stack to report to a program (the stack
 * the soft limit allows, or the pages already used when they are deeper).
 *
 * stack_bottom is the start of the mapping, top its end, reach the lowest
 * page address allowed so far, and soft the soft RLIMIT_STACK.  The result is
 * never below stack_bottom.
 */
uintptr_t
exec_stack_report_bottom(
	uintptr_t stack_bottom,
	uintptr_t top,
	uintptr_t reach,
	uint64_t soft);

#endif
