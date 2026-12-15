/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The size of the main thread's stack of a new image.
 *
 * It is a pure function of two numbers, so a host test can run it over every
 * edge: no limit, a limit below the least stack, and an address space limit
 * that leaves too little room.
 */

#include <kern/exec-stack.h>

#include <uapi/errno.h>

/* Decides the size of the main stack of a new image. */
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

	/* Holds the soft limit within the least and the most, in whole pages. */
	size = soft;
	if (size > EXEC_STACK_RESERVE_MAX)
		size = EXEC_STACK_RESERVE_MAX;
	if (size < EXEC_STACK_MIN)
		size = EXEC_STACK_MIN;
	size = (size + KERN_PAGE_SIZE - 1U) & ~(uint64_t)(KERN_PAGE_SIZE - 1U);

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
