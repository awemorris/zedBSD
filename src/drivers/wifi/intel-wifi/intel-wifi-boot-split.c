/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi two-image firmware bring-up (8000 and 9000 families).
 */

#include "intel-wifi-boot-split.h"
#include <kern/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/*
 * Prepares the coordinator for one bring-up of a two-image device.
 */
int
drv_intel_wifi_boot_split_init(
	struct intel_wifi_boot_split *split,
	struct drv_dma_device *dma_device,
	struct intel_wifi_trans *trans,
	const struct intel_wifi_device *device,
	uint32_t generation_seed)
{
	/* Refuses missing objects. */
	if (split == NULL ||
	    dma_device == NULL ||
	    trans == NULL ||
	    device == NULL) {
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Refuses a device of another bring-up or another transport. */
	if (device->boot_flow != INTEL_WIFI_BOOT_SPLIT ||
	    device->transport != INTEL_WIFI_TRANS_GEN1) {
		return INTEL_WIFI_BOOT_SPLIT_INVALID;
	}

	/* Succeeded: a coordinator ready to run. */
	kern_memset(split, 0, sizeof(*split));
	split->dma_device = dma_device;
	split->trans = trans;
	split->device = device;
	split->generation = generation_seed;
	split->state = INTEL_WIFI_BOOT_SPLIT_STATE_READY;
	return INTEL_WIFI_BOOT_SPLIT_OK;
}

/*
 * Brings both firmware images up.
 *
 * The run takes the next epoch, so a later run never shares an epoch with an
 * earlier one, and then reports that the images cannot be brought up.
 */
int
drv_intel_wifi_boot_split_run(
	struct intel_wifi_boot_split *split)
{
	/* Refuses a coordinator that is not prepared. */
	if (split == NULL || split->state != INTEL_WIFI_BOOT_SPLIT_STATE_READY)
		return INTEL_WIFI_BOOT_SPLIT_INVALID;

	/* Takes the next epoch, skipping zero. */
	split->generation++;
	if (split->generation == 0U)
		split->generation = 1U;

	/* No image is brought up. */
	split->last_error = INTEL_WIFI_BOOT_SPLIT_UNSUPPORTED;
	return INTEL_WIFI_BOOT_SPLIT_UNSUPPORTED;
}
