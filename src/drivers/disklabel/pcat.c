/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PC/AT per-disk GPT versus legacy MBR selection.
 */

#include <drivers/disklabel/disklabel.h>

#include <uapi/errno.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/disk.h>
#include <drivers/kapi/partition.h>

#define MBR_TABLE 0x1beU
#define MBR_ENTRY_SIZE 16U

static int pcat_auto_scan(const struct partition_scheme *scheme, struct disk *disk, struct partition *entries, unsigned capacity);

const struct partition_scheme drv_partition_scheme_pcat_auto = {
	.name = "pcat-auto",
	.scan = pcat_auto_scan,
};

/* Supports the pcat auto scan operation. */
static int
pcat_auto_scan(
	const struct partition_scheme *scheme,
	struct disk *disk,
	struct partition *entries,
	unsigned capacity)
{
	int function_result;
	uint8_t *block;
	unsigned slot;
	int has_protective = 0;
	int error;

	(void)scheme;

	/* Handles the disk availability. */
	if (disk == NULL || entries == NULL || capacity == 0U ||
	    (disk->d_block_size != 512U && disk->d_block_size != 4096U)) {
		/* Failed. */
		return -EINVAL;
	}

	/* Handles the block availability. */
	block = kern_malloc(disk->d_block_size);
	if (block == NULL)
		return -ENOMEM;

	/* Checks the disk read result. */
	if (disk_read(disk, 0U, 1U, block) != 0) {
		error = -EIO;
		goto out;
	}

	/* Handles the block condition. */
	if (block[510U] != 0x55U || block[511U] != 0xaaU) {
		error = -EINVAL;
		goto out;
	}

	/* Process each element required by the operation. */
	for (slot = 0U; slot < 4U; slot++) {
		/* Handles the block condition. */
		if (block[MBR_TABLE + slot * MBR_ENTRY_SIZE + 4U] == 0xeeU) {
			has_protective = 1;
			break;
		}
	}

	/*
	 * The protective entry is already sufficient GPT evidence.  Enter the
	 * strict parser immediately so that it can recover from an unreadable
	 * primary header by validating the backup copy.
	 */
	if (has_protective) {
		kern_free(block);

		/* Computes the function result. */
		function_result = drv_partition_scheme_gpt.scan(
			&drv_partition_scheme_gpt, disk, entries, capacity);

		/* Returns the computed result. */
		return function_result;
	}

	kern_free(block);

	/*
	 * Without an EE entry the disk is not GPT, whatever its other blocks
	 * hold: a disk that held a GPT before keeps the old headers under a
	 * new MBR.
	 */
	/* Computes the function result. */
	function_result = drv_partition_scheme_mbr.scan(
		&drv_partition_scheme_mbr, disk, entries, capacity);

	/* Returns the computed result. */
	return function_result;
out:
	kern_free(block);

	/* Reports the failure. */
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}
