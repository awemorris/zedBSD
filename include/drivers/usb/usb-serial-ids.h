/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The USB vendor and product numbers of the serial adapters the PL2303
 * and FTDI drivers bind to, and a lookup in such a table.
 *
 * The tables are data only, so the same file is compiled into a host
 * test.  Every entry matches on DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT
 * and nothing else.
 */

#ifndef KERN_DRIVERS_USB_SERIAL_IDS_H
#define KERN_DRIVERS_USB_SERIAL_IDS_H

#include <stddef.h>
#include <stdint.h>

#include <drivers/usb/usb.h>

/*
 * The PL2303 adapters: Prolific's own and the products built on the chip.
 *
 * driver_data holds the entry's quirks, DRV_PL2303_QUIRK_STATUS_FIRST and
 * DRV_PL2303_QUIRK_SPLIT_INTERRUPT bits (<drivers/usb/usb-pl2303.h>), 0
 * for none.  No two entries have the same vendor and product.
 */
extern const struct drv_usb_id drv_pl2303_ids[];

/* The entries of drv_pl2303_ids. */
extern const size_t drv_pl2303_id_count;

/*
 * The FTDI adapters: FTDI's own vendor number (0x0403) only, the products
 * of its chips.  driver_data is 0.  No two entries have the same vendor
 * and product.
 */
extern const struct drv_usb_id drv_ftdi_ids[];

/* The entries of drv_ftdi_ids. */
extern const size_t drv_ftdi_id_count;

/*
 * Finds the entry of a table for a vendor and product.
 *
 * Input: ids, count entries (NULL gives NULL); count, any number; vendor
 * and product, idVendor and idProduct of a device descriptor.
 * Output: the first entry whose match_flags hold both DRV_USB_ID_VENDOR
 * and DRV_USB_ID_PRODUCT and whose vendor and product are equal to them;
 * NULL when there is none.
 * Precondition: none; any context.
 * Errors: none.
 * Untrusted input: vendor and product come from the device; any value
 * is valid.  Nothing outside ids[0 .. count - 1] is read.
 */
const struct drv_usb_id *
drv_usb_serial_id_find(
	const struct drv_usb_id *ids,
	size_t count,
	uint16_t vendor,
	uint16_t product);

#endif
