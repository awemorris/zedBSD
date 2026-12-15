/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What RLIMIT_DATA counts.
 *
 * The limit bounds the private memory a process has committed: the break, the
 * private anonymous mappings, the writable private file mappings (data, bss,
 * copy-on-write), the memory of a just-in-time compiler, and the stacks of
 * threads.  The main stack is bounded by RLIMIT_STACK, and shared mappings by
 * their objects, so neither is counted.  A mapping that is not accessible has
 * no commit charge and is counted when mprotect makes it accessible.
 *
 * These two functions hold the rules, so that they can be tested on the host
 * without a kernel.
 */

#include <kern/vmspace.h>

/*
 * Returns the bytes a region counts against RLIMIT_DATA.
 */
uint64_t
vm_region_data_charge(
	unsigned flags,
	size_t commit_size)
{
	/* A region with no commit charge holds nothing private. */
	if (commit_size == 0)
		return 0;

	/* A shared mapping is bounded by its object. */
	if ((flags & VM_REGION_SHARED) != 0)
		return 0;

	/* The main stack is bounded by RLIMIT_STACK. */
	if ((flags & VM_REGION_STACK) != 0)
		return 0;

	/* An attached System V segment is shared. */
	if ((flags & VM_REGION_SYSV_SHM) != 0)
		return 0;

	/* Everything else counts what it committed. */
	return (uint64_t)commit_size;
}

/*
 * Returns nonzero when adding bytes stays within a limit.
 */
int
vm_data_limit_allows(
	uint64_t used,
	uint64_t add,
	uint64_t limit)
{
	/* Adding nothing is allowed whatever the limit is. */
	if (add == 0)
		return 1;

	/* A limit set below what is counted allows no growth. */
	if (used > limit)
		return 0;

	/* The room left is compared, so that the sum cannot overflow. */
	if (add > limit - used)
		return 0;

	/* The bytes fit. */
	return 1;
}
