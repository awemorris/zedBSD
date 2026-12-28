/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The PCI Express root port of the Moonphaser SoC v1 (mp1).
 *
 * The driver finds the root port in the device tree, waits for the link,
 * places the BARs of the device below it, and hands the bus to the PCI core,
 * which binds the drivers registered for it.  A device is found at boot only.
 */

#ifndef KERN_DRIVERS_MP1_PCIE_H
#define KERN_DRIVERS_MP1_PCIE_H

#include <drivers/generic/fdt.h>

/*
 * Brings up the root port the device tree describes and enumerates the
 * device below it.
 *
 * dma_default_coherent says whether the SoC's DMA sees the CPU's caches when
 * neither the root port's node nor a node above it says so.  Reports ENOENT
 * for a tree without the root port or with it switched off (and writes
 * nothing to the log), ENXIO for a node that lacks a property, ENODEV when
 * there is no link, no root port or no device, EALREADY for a second call,
 * or the errno of the step that failed.  Every failure but ENOENT and
 * EALREADY is logged.  Call it from the boot thread, with interrupts on.
 */
int drv_mp1_pcie_init(const struct drv_fdt *fdt, int dma_default_coherent);

/*
 * Looks behind the USB root ports and publishes the NVMe namespaces, once
 * interrupts are on.  Does nothing when the root port did not start.
 */
void drv_mp1_pcie_refresh(void);

/*
 * Lets the USB keyboards and mice type once the input core is ready.  Does
 * nothing when the root port did not start.
 */
void drv_mp1_pcie_input_ready(void);

#endif
