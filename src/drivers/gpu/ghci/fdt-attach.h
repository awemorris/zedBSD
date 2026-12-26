/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device tree binding of GHCI (fdt-attach.c), for the platform code of
 * a board whose tree describes the GPU.
 */

#ifndef DRIVERS_GPU_GHCI_FDT_ATTACH_H
#define DRIVERS_GPU_GHCI_FDT_ATTACH_H

#include <drivers/generic/fdt.h>

/*
 * Starts the GPU the tree describes.  Returns 0 with the device registered,
 * ENOENT for a tree without an enabled GPU node (no register was touched),
 * EALREADY when a GPU is already started, ENXIO for a node whose registers
 * or interrupt cannot be used, or the error of the step that failed.
 */
int
drv_ghci_fdt_attach(
	const struct drv_fdt *fdt);

/*
 * Stops what the started GPU does on its own before the machine restarts;
 * does nothing without a started GPU.
 */
void
drv_ghci_fdt_shutdown(void);

#endif
