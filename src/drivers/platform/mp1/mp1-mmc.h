/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SD card slot's controller of the Moonphaser SoC v1 (mp1).
 *
 * The driver finds the controller in the device tree, runs it for the SD
 * memory card layer and publishes the card in the slot as a disk.
 */

#ifndef KERN_DRIVERS_MP1_MMC_H
#define KERN_DRIVERS_MP1_MMC_H

#include <drivers/generic/fdt.h>

struct disk;

/*
 * Brings up the SD card slot's controller and publishes its card as mmcblk0.
 *
 * Reports ENOENT for a tree without the controller, ENXIO for a node without
 * usable registers, ENODEV for an empty slot, EALREADY for a second call, or
 * the errno of the step that failed; a failed call leaves no disk.  Call it
 * from the boot thread, with interrupts on.
 */
int drv_mp1_mmc_attach(const struct drv_fdt *fdt, struct disk **disk);

#endif
