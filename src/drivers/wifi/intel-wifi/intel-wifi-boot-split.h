/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi two-image firmware bring-up (8000 and 9000 families).
 *
 * These devices carry two firmware images in one file.  The initialization
 * image runs first: it reports the NVM and calibrates the radio, and the
 * results are kept while the device is stopped.  The runtime image is then
 * loaded, given the calibration results back and configured for operation.
 * The coordinator drives both images over the first-generation transport and
 * hands the controller the same state the unified bring-up of the newer
 * families does: the NVM answer, the command-version table, the ALIVE values
 * and the DMA memory of the running image.
 *
 * The coordinator does not bring any image up yet: a run reports that the
 * device cannot be started.
 */

#ifndef KERN_DRIVERS_INTEL_WIFI_BOOT_SPLIT_H
#define KERN_DRIVERS_INTEL_WIFI_BOOT_SPLIT_H

#include <drivers/generic/dma.h>

#include "intel-wifi-devices.h"
#include "intel-wifi-trans.h"

#include <stddef.h>
#include <stdint.h>

/* The results of the two-image coordinator. */
enum intel_wifi_boot_split_result {
	INTEL_WIFI_BOOT_SPLIT_OK = 0,
	INTEL_WIFI_BOOT_SPLIT_INVALID = 1,
	INTEL_WIFI_BOOT_SPLIT_UNSUPPORTED = 2
};

/* Where the coordinator is. */
enum intel_wifi_boot_split_state {
	INTEL_WIFI_BOOT_SPLIT_STATE_IDLE = 0,
	INTEL_WIFI_BOOT_SPLIT_STATE_READY = 1
};

/*
 * The two-image bring-up of one controller.
 *
 * The PCI controller owns one instance for its whole life and prepares it
 * before every bring-up.  The DMA device, the transport and the device row
 * belong to the controller and outlive the instance.  generation starts at
 * the controller's last epoch and advances with every run, skipping zero.
 */
struct intel_wifi_boot_split {
	struct drv_dma_device *dma_device;
	struct intel_wifi_trans *trans;
	const struct intel_wifi_device *device;
	uint32_t generation;
	uint8_t state;
	uint8_t last_error;
};

/*
 * Prepares the coordinator for one bring-up of a two-image device.
 *
 * Reports INVALID for a missing object and for a row of another bring-up.
 */
int drv_intel_wifi_boot_split_init(struct intel_wifi_boot_split *split, struct drv_dma_device *dma_device, struct intel_wifi_trans *trans, const struct intel_wifi_device *device, uint32_t generation_seed);

/*
 * Brings both firmware images up.
 *
 * Reports INVALID when the coordinator is not prepared, and UNSUPPORTED for
 * every prepared coordinator: no image is brought up and the device is left
 * as it was.
 */
int drv_intel_wifi_boot_split_run(struct intel_wifi_boot_split *split);

#endif
