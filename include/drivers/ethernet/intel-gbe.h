/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Intel gigabit Ethernet controllers of the e1000 family that the
 * driver knows: the 82574 and the I219 of a Sunrise Point PCH.
 */

#ifndef DRIVERS_ETHERNET_INTEL_GBE_H
#define DRIVERS_ETHERNET_INTEL_GBE_H

/*
 * Registers the driver for the Intel gigabit Ethernet controllers.
 */
int
drv_pci_intel_gbe_driver_register(void);

#endif
