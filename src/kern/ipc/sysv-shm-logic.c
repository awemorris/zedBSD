/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pure decisions of System V shared memory.
 */

#include <kern/ipc-logic.h>

#include <uapi/errno.h>

/*
 * Decides the address a segment is attached at.
 *
 * Zero lets the kernel choose.  With the round flag the address goes down
 * to a multiple of lba, and it is refused when that leaves zero; without
 * the flag it must already be a multiple of lba.
 */
int
ipc_logic_shm_address(
	uintptr_t address,
	uint32_t flags,
	uintptr_t lba,
	uintptr_t *start)
{
	uintptr_t rounded;

	/* An address of zero leaves the choice to the kernel. */
	if (address == 0) {
		*start = 0;
		return 0;
	}

	/* A rounded address goes down to a multiple of the boundary. */
	if ((flags & KERN_SHM_RND) != 0) {
		rounded = address & ~(lba - 1U);

		/* A request that rounds to zero names no usable address. */
		if (rounded == 0)
			return EINVAL;

		/* Succeeded: the rounded address. */
		*start = rounded;
		return 0;
	}

	/* Without rounding the address must sit on the boundary. */
	if ((address % lba) != 0)
		return EINVAL;

	/* Succeeded: the address as given. */
	*start = address;
	return 0;
}

/*
 * Checks the size a get asks for.
 *
 * A new segment needs a size inside the limits; an existing one may be
 * asked for any size up to its own, and zero asks for no particular size.
 */
int
ipc_logic_shm_size(
	uint64_t size,
	unsigned create,
	uint64_t existing)
{
	/* A new segment must be within the limits. */
	if (create != 0) {
		if (size < KERN_SYSV_SHMMIN || size > KERN_SYSV_SHMMAX)
			return EINVAL;

		/* Succeeded: the size may be created. */
		return 0;
	}

	/* An existing segment cannot be asked for more than it holds. */
	if (size != 0 && size > existing)
		return EINVAL;

	/* Succeeded: the size fits the existing segment. */
	return 0;
}

/*
 * Tells whether a piece of a split region keeps the attach mark.
 *
 * Only the piece that starts where the whole region started does, so one
 * attach is counted once however the region is split.
 */
unsigned
ipc_logic_shm_split_keeps(
	uintptr_t whole_start,
	uintptr_t piece_start)
{
	/* The first piece keeps the mark. */
	if (piece_start == whole_start)
		return 1;

	/* Every later piece loses it. */
	return 0;
}
