/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MediaTek MT792x PCIe Wi-Fi driver's entry points for the kernel's
 * driver startup.
 */

#ifndef KERN_DRIVERS_WIFI_MT792X_PCI_MT792X_H
#define KERN_DRIVERS_WIFI_MT792X_PCI_MT792X_H

/*
 * Registers the PCI driver.  Called once at driver startup, before the PCI
 * scan.  Returns 0 or the PCI core's error.
 */
int drv_pci_mt792x_driver_register(void);

/*
 * Publishes every attached adapter as a network device with a WLAN station.
 * Called once the network stack is up; adapters already published are
 * skipped.  Failures are logged per adapter.
 */
void drv_pci_mt792x_devices_ready(void);

#endif
