/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The firmware's Video BIOS Table (vbt.c).
 *
 * The VBT describes the board's display: the panel and its light, and
 * the ports with what is wired to them.  The firmware keeps it in the
 * OpRegion it names in the GPU's PCI configuration.  The display reads a
 * copy of it once at its start and takes the blocks it needs.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_VBT_H
#define DRIVERS_GPU_XE_DISPLAY_VBT_H

#include <stddef.h>
#include <stdint.h>

struct xe_device;

/*
 * ==== The device ====
 */

/*
 * Reads the firmware's VBT: the OpRegion ASLS names, and the VBT in its
 * mailbox or the raw one it names.  Returns 0 with a copy the caller
 * frees with kern_free(), or ENOENT (logged).
 */
int
drv_xe_vbt_read(
	struct xe_device *device,
	uint8_t **copy,
	uint32_t *copy_size);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Finds the VBT in an 8 KiB OpRegion at physical address asls: its
 * physical address and size (the raw VBT the version 2 OpRegion names, or
 * the copy in mailbox 4, *in_mailbox nonzero).  Returns 0, or EINVAL.
 */
int
drv_xe_vbt_locate(
	const uint8_t *opregion,
	size_t size,
	uint64_t asls,
	uint64_t *address,
	uint32_t *vbt_size,
	int *in_mailbox);

/*
 * Finds a block of a VBT by its id: its data, its size and the BDB's
 * version.  Returns 0, or EINVAL for a VBT that does not check or lacks
 * the block.
 */
int
drv_xe_vbt_block(
	const uint8_t *vbt,
	size_t size,
	unsigned id,
	const uint8_t **block,
	uint32_t *block_size,
	uint32_t *version);

#endif /* DRIVERS_GPU_XE_DISPLAY_VBT_H */
