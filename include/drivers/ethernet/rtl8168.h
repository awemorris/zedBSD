/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Realtek RTL8111/8168 family of PCI Express Gigabit Ethernet
 * controllers.
 */

#ifndef DRIVERS_ETHERNET_RTL8168_H
#define DRIVERS_ETHERNET_RTL8168_H

/*
 * Registers the driver for the RTL8111/8168 controllers.
 */
int
drv_pci_rtl8168_driver_register(void);

#endif
