/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The USB vendor and product numbers of the PL2303 and FTDI serial
 * adapters, and the lookup in such a table.
 */

#include <drivers/usb/usb-pl2303.h>
#include <drivers/usb/usb-serial-ids.h>

/*
 * The PL2303 adapters.
 *
 * Not implemented yet: no entry, so the count is 0; the one zeroed
 * element only keeps the array a valid C object.
 */
const struct drv_usb_id drv_pl2303_ids[1] = {
	{ 0 }
};

/* The entries of drv_pl2303_ids. */
const size_t drv_pl2303_id_count = 0;

/*
 * The FTDI adapters.
 *
 * Not implemented yet: no entry, so the count is 0; the one zeroed
 * element only keeps the array a valid C object.
 */
const struct drv_usb_id drv_ftdi_ids[1] = {
	{ 0 }
};

/* The entries of drv_ftdi_ids. */
const size_t drv_ftdi_id_count = 0;

/*
 * Finds the entry of a table for a vendor and product.
 *
 * Not implemented yet.
 */
const struct drv_usb_id *
drv_usb_serial_id_find(
	const struct drv_usb_id *ids,
	size_t count,
	uint16_t vendor,
	uint16_t product)
{
	(void)ids;
	(void)count;
	(void)vendor;
	(void)product;

	/* Not implemented yet. */
	return NULL;
}
