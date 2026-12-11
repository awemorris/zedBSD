/* -*- mode: c; tab-width: 8; indent-tabs-mode: t; c-basic-offset: 8 -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * PCI discovery entry for the Intel xe GPU driver (Meteor Lake, Arrow Lake
 * and Lunar Lake integrated graphics).
 */

#ifndef DRIVERS_PCI_XE_H
#define DRIVERS_PCI_XE_H

/*
 * Registers the xe PCI driver for the graphics devices it covers.
 */
int
drv_pci_xe_driver_register(void);

/*
 * Reports that the kernel can run the device bring-up.
 *
 * Called once from the boot path after regular threads and timer wakeups
 * are up.  Devices that attached before it start now; later ones start as
 * they attach.  Returns without waiting.
 */
void
drv_xe_runtime_ready(void);

#endif
