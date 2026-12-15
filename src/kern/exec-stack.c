/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The size of the main thread's stack of a new image.
 *
 * These are pure functions of a few numbers, so a host test can run them over
 * every edge: no limit, a limit below the least stack, an address space limit
 * that leaves too little room, and the depth a fault may reach.
 */

#include <kern/exec-stack.h>

#include <uapi/errno.h>

/* Returns the depth the soft RLIMIT_STACK allows, in whole pages. */
uint64_t
exec_stack_soft_size(uint64_t soft)
{
	uint64_t size;

	/* Takes the most before rounding, which could overflow a huge value. */
	if (soft >= EXEC_STACK_RESERVE_MAX)
		return EXEC_STACK_RESERVE_MAX;

	/* Raises a small limit to the least and rounds up to a page. */
	size = soft;
	if (size < EXEC_STACK_MIN)
		size = EXEC_STACK_MIN;
	size = (size + KERN_PAGE_SIZE - 1U) & ~(uint64_t)(KERN_PAGE_SIZE - 1U);

	return size;
}

/* Decides the size of the mapping of the main stack of a new image. */
int
exec_stack_reserve_size(
	uint64_t soft,
	uint64_t address_budget,
	size_t *size_out)
{
	uint64_t available;
	uint64_t size;

	/* Rejects a missing result. */
	if (size_out == NULL)
		return EINVAL;

	/* Wants the depth the soft limit allows, never less than the reserve. */
	size = exec_stack_soft_size(soft);
	if (size < EXEC_STACK_RESERVE_MIN)
		size = EXEC_STACK_RESERVE_MIN;

	/* Fails when the budget cannot hold even the guard. */
	if (address_budget <= EXEC_STACK_GUARD_SIZE)
		return ENOMEM;

	/* Cuts the size to what the budget leaves after the guard. */
	available = address_budget - EXEC_STACK_GUARD_SIZE;
	available &= ~(uint64_t)(KERN_PAGE_SIZE - 1U);
	if (size > available)
		size = available;

	/* Fails when not even the least stack fits. */
	if (size < EXEC_STACK_MIN)
		return ENOMEM;

	/* Reports the size. */
	*size_out = (size_t)size;

	return 0;
}

/* Decides whether the page at page_address of the main stack may be used. */
int
exec_stack_fault_allowed(
	uintptr_t top,
	uintptr_t *reach,
	uint64_t soft,
	uintptr_t page_address)
{
	/* Allows a page already reached, whatever the soft limit is now. */
	if (page_address >= *reach)
		return 1;

	/* Refuses a page deeper than the soft limit allows. */
	if ((uint64_t)(top - page_address) > exec_stack_soft_size(soft))
		return 0;

	/* Records the new depth. */
	*reach = page_address;

	return 1;
}

/* Returns the lowest address of the stack to report to a program. */
uintptr_t
exec_stack_report_bottom(
	uintptr_t stack_bottom,
	uintptr_t top,
	uintptr_t reach,
	uint64_t soft)
{
	uint64_t depth;
	uintptr_t bottom;

	/* Starts from the soft limit's depth below the top. */
	depth = exec_stack_soft_size(soft);
	if (depth >= (uint64_t)top)
		return stack_bottom;
	bottom = top - (uintptr_t)depth;

	/* Reports the pages already used when they are deeper. */
	if (reach < bottom)
		bottom = reach;

	/* Never reports below the mapping. */
	if (bottom < stack_bottom)
		bottom = stack_bottom;

	return bottom;
}
