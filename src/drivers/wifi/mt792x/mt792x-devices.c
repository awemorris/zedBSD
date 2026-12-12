/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MT792x device table and its lookup.
 *
 * Declared in mt792x-devices.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "mt792x-devices.h"

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns NULL.
 */
const struct mt792x_device *
drv_mt792x_devices_lookup_pci(
	uint16_t vendor,
	uint16_t device)
{
	(void)vendor;
	(void)device;

	return NULL;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_devices_resolve_chip(
	const struct mt792x_device *pci_row,
	uint32_t chip_id_register,
	uint32_t hw_bound_register,
	const struct mt792x_device **result,
	int *mismatch)
{
	(void)pci_row;
	(void)chip_id_register;
	(void)hw_bound_register;
	(void)result;
	(void)mismatch;

	return ENOSYS;
}

/*
 * Stands in for the real definition until the module is written.
 *
 * It returns ENOSYS to say the operation is not available yet.
 */
int
drv_mt792x_devices_describe(
	const struct mt792x_device *row,
	const struct mt792x_identity *identity,
	const struct mt792x_device *pci_row,
	int mismatch,
	char *buffer,
	size_t capacity)
{
	(void)row;
	(void)identity;
	(void)pci_row;
	(void)mismatch;
	(void)buffer;
	(void)capacity;

	return ENOSYS;
}
