/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Intel Wi-Fi PCI driver.
 */

#ifndef KERN_DRIVERS_PCI_INTEL_WIFI_H
#define KERN_DRIVERS_PCI_INTEL_WIFI_H

/*
 * Registers the exact Intel Wi-Fi PCI transport driver.
 */
int
drv_pci_intel_wifi_driver_register(void);

/* Publishes retained controllers after platform interrupt initialization. */
void
drv_pci_intel_wifi_devices_ready(void);

#endif
