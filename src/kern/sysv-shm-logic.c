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
 * Every request is refused until the rule is filled in.
 */
int
ipc_logic_shm_address(
	uintptr_t address,
	uint32_t flags,
	uintptr_t lba,
	uintptr_t *start)
{
	(void)address;
	(void)flags;
	(void)lba;
	(void)start;

	/* Reports that the address is refused. */
	return EINVAL;
}

/*
 * Checks the size a get asks for.
 *
 * Every size is refused until the rule is filled in.
 */
int
ipc_logic_shm_size(
	uint64_t size,
	unsigned create,
	uint64_t existing)
{
	(void)size;
	(void)create;
	(void)existing;

	/* Reports that the size is refused. */
	return EINVAL;
}

/*
 * Tells whether a piece of a split region keeps the attach mark.
 *
 * No piece keeps the mark until the rule is filled in.
 */
unsigned
ipc_logic_shm_split_keeps(
	uintptr_t whole_start,
	uintptr_t piece_start)
{
	(void)whole_start;
	(void)piece_start;

	/* Reports that the piece does not keep the mark. */
	return 0;
}
