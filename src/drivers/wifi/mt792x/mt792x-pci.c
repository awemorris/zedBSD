/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x PCI attach, power ownership and reset.
 *
 * Declared in mt792x-hw.h and pci-mt792x.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include <drivers/wifi/mt792x/pci-mt792x.h>
#include "mt792x-hw.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns 0.
 */
int
drv_pci_mt792x_driver_register(void)
{
	return 0;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It does nothing.
 */
void
drv_pci_mt792x_devices_ready(void)
{
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_driver_own(
	struct mt792x_controller *controller)
{
	(void)controller;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_firmware_own(
	struct mt792x_controller *controller)
{
	(void)controller;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_wfsys_reset(
	struct mt792x_controller *controller)
{
	(void)controller;

	return ENOSYS;
}
