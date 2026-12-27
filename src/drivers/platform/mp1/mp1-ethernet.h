/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Ethernet MAC of the Moonphaser SoC v1 (mp1).
 *
 * The driver finds the MAC in the device tree and publishes it as the network
 * interface en0.
 */

#ifndef KERN_DRIVERS_MP1_ETHERNET_H
#define KERN_DRIVERS_MP1_ETHERNET_H

#include <drivers/generic/fdt.h>

/*
 * Takes the MAC the device tree describes and publishes it as en0.
 *
 * dma_default_coherent says whether the SoC's DMA sees the CPU's caches when
 * neither the MAC's node nor a node above it says so.  Reports ENOENT for a
 * tree without the MAC or with it switched off (and writes nothing to the
 * log), ENOTSUP when the DMA does not see the caches and no uncached memory
 * can be had, ENODEV for registers that answer nothing, EBUSY for a DMA that
 * does not stop, EALREADY for a second call, or the errno of the step that
 * failed.  Every failure but ENOENT is
 * logged.  The interface is left closed.  Call it from the boot thread, with
 * interrupts on.
 */
int drv_mp1_ethernet_attach(const struct drv_fdt *fdt, int dma_default_coherent);

#endif
