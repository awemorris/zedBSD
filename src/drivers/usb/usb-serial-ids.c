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
 * Values referenced: Linux 7.2 drivers/usb/serial/pl2303.c (GPL-2.0)
 * id_table and drivers/usb/serial/pl2303.h (GPL-2.0+), the vendor and
 * product numbers and the quirk of each entry; data only.  The quirk of an
 * entry is DRV_PL2303_QUIRK_SPLIT_INTERRUPT where that table asks for its
 * endpoint workaround, DRV_PL2303_QUIRK_STATUS_FIRST where it asks for the
 * status byte at index 0, and 0 otherwise.
 */
const struct drv_usb_id drv_pl2303_ids[] = {
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x2303U, .driver_data = DRV_PL2303_QUIRK_SPLIT_INTERRUPT }, /* Prolific PL2303 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x04bbU, .driver_data = 0U }, /* Prolific, I-O Data RSAQ2 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x1234U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0xaaa2U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0xaaa8U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0xaaa0U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x0611U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x0612U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x0609U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x331aU, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x0307U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0xe1f1U, .driver_data = 0U }, /* (vendor 0x067b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x2304U, .driver_data = 0U }, /* Prolific PL2303TB */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x23a3U, .driver_data = 0U }, /* Prolific PL2303GC */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x23b3U, .driver_data = 0U }, /* Prolific PL2303GB */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x23c3U, .driver_data = 0U }, /* Prolific PL2303GT */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x23d3U, .driver_data = 0U }, /* Prolific PL2303GL */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x23e3U, .driver_data = 0U }, /* Prolific PL2303GE */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x067bU, .product = 0x23f3U, .driver_data = 0U }, /* Prolific PL2303GS */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x04bbU, .product = 0x0a03U, .driver_data = 0U }, /* I-O Data USB-RSAQ */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x04bbU, .product = 0x0a0eU, .driver_data = 0U }, /* I-O Data USB-RSAQ5 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0557U, .product = 0x2008U, .driver_data = DRV_PL2303_QUIRK_SPLIT_INTERRUPT }, /* ATEN UC-232A */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0557U, .product = 0x2021U, .driver_data = DRV_PL2303_QUIRK_SPLIT_INTERRUPT }, /* ATEN UC-485 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0557U, .product = 0x2022U, .driver_data = DRV_PL2303_QUIRK_SPLIT_INTERRUPT }, /* ATEN UC-232B */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0557U, .product = 0x2118U, .driver_data = 0U }, /* (vendor 0x0557) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0547U, .product = 0x2008U, .driver_data = 0U }, /* (vendor 0x0547) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x056eU, .product = 0x5003U, .driver_data = 0U }, /* Elecom UC-SGT */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x056eU, .product = 0x5004U, .driver_data = 0U }, /* Elecom UC-SGT0 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0ebaU, .product = 0x1080U, .driver_data = 0U }, /* (vendor 0x0eba) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0ebaU, .product = 0x2080U, .driver_data = 0U }, /* (vendor 0x0eba) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0df7U, .product = 0x0620U, .driver_data = 0U }, /* (vendor 0x0df7) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0584U, .product = 0xb000U, .driver_data = 0U }, /* RATOC REX-USB60 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x2478U, .product = 0x2008U, .driver_data = 0U }, /* Tripp Lite U209-000-R */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x1453U, .product = 0x4026U, .driver_data = 0U }, /* RadioShack serial adapter */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0731U, .product = 0x0528U, .driver_data = 0U }, /* Datapilot DCU-10 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x6189U, .product = 0x2068U, .driver_data = 0U }, /* (vendor 0x6189) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x11f7U, .product = 0x02dfU, .driver_data = 0U }, /* (vendor 0x11f7) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x11f5U, .product = 0x0001U, .driver_data = DRV_PL2303_QUIRK_STATUS_FIRST }, /* Siemens SX1 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x11f5U, .product = 0x0003U, .driver_data = DRV_PL2303_QUIRK_STATUS_FIRST }, /* Siemens X65 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x11f5U, .product = 0x0004U, .driver_data = DRV_PL2303_QUIRK_STATUS_FIRST }, /* Siemens X75 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x11f5U, .product = 0x0005U, .driver_data = DRV_PL2303_QUIRK_SPLIT_INTERRUPT }, /* Siemens EF81 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x04a5U, .product = 0x4027U, .driver_data = 0U }, /* BenQ S81 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0745U, .product = 0x0001U, .driver_data = 0U }, /* (vendor 0x0745) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x078bU, .product = 0x1234U, .driver_data = 0U }, /* Nokia CA-42 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x10b5U, .product = 0xac70U, .driver_data = 0U }, /* CA-42 clone */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x079bU, .product = 0x0027U, .driver_data = 0U }, /* (vendor 0x079b) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0413U, .product = 0x2101U, .driver_data = 0U }, /* (vendor 0x0413) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0e55U, .product = 0x110bU, .driver_data = 0U }, /* (vendor 0x0e55) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0731U, .product = 0x2003U, .driver_data = 0U }, /* (vendor 0x0731) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x050dU, .product = 0x0257U, .driver_data = 0U }, /* Belkin F5U257 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x058fU, .product = 0x9720U, .driver_data = DRV_PL2303_QUIRK_SPLIT_INTERRUPT }, /* Alcor Micro */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x11f6U, .product = 0x2001U, .driver_data = 0U }, /* (vendor 0x11f6) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x07aaU, .product = 0x002aU, .driver_data = 0U }, /* Corega CG-USBRS232R */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x05adU, .product = 0x0fbaU, .driver_data = 0U }, /* (vendor 0x05ad) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x5372U, .product = 0x2303U, .driver_data = 0U }, /* (vendor 0x5372) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x3524U, .driver_data = 0U }, /* HP LD220 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x4349U, .driver_data = 0U }, /* HP LD220-TA */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x0f7fU, .driver_data = 0U }, /* HP LD381 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x0183U, .driver_data = 0U }, /* HP LD381GC */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x0b39U, .driver_data = 0U }, /* HP LD960 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x4439U, .driver_data = 0U }, /* HP LD960-TA */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x3139U, .driver_data = 0U }, /* HP LCM220 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x3239U, .driver_data = 0U }, /* HP LCM960 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x026bU, .driver_data = 0U }, /* HP LM920 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x0f9bU, .driver_data = 0U }, /* HP LM930 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x5039U, .driver_data = 0U }, /* HP LM940 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x03f0U, .product = 0x0956U, .driver_data = 0U }, /* HP TD620 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x04b8U, .product = 0x0521U, .driver_data = 0U }, /* Cressi Edy */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x04b8U, .product = 0x0522U, .driver_data = 0U }, /* Zeagle N2iTion3 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x054cU, .product = 0x0437U, .driver_data = 0U }, /* Sony QN3 USB */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x11adU, .product = 0x0001U, .driver_data = 0U }, /* Sanwa PC Link */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0b63U, .product = 0x6530U, .driver_data = 0U }, /* ADLINK ND-6530 */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0b63U, .product = 0x653aU, .driver_data = 0U }, /* ADLINK ND-6530GC */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0b8cU, .product = 0x2303U, .driver_data = 0U }, /* (vendor 0x0b8c) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0caaU, .product = 0x3001U, .driver_data = 0U }, /* (vendor 0x0caa) */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x04b3U, .product = 0x4016U, .driver_data = 0U }, /* IBM serial adapter */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x345fU, .product = 0x3020U, .driver_data = 0U }, /* MacroSilicon MS3020 */
};

/* The entries of drv_pl2303_ids. */
const size_t drv_pl2303_id_count = sizeof(drv_pl2303_ids) / sizeof(drv_pl2303_ids[0]);

/*
 * The FTDI adapters.
 *
 * Values referenced: Linux 7.2 drivers/usb/serial/ftdi_sio_ids.h (GPL-2.0),
 * the vendor number and the product numbers FTDI itself assigns to its own
 * chips; data only.  Other makers' products that use FTDI's vendor number
 * are not listed, and neither is product 0x8372, the old SIO chip, which
 * the driver refuses by chip type.
 */
const struct drv_usb_id drv_ftdi_ids[] = {
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6001U, .driver_data = 0U }, /* FT232A, FT232B, FT232R, FT232BM */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6006U, .driver_data = 0U }, /* the same chips, alternate number */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0xfbfaU, .driver_data = 0U }, /* FT232RL */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6010U, .driver_data = 0U }, /* FT2232C, FT2232D, FT2232H */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6011U, .driver_data = 0U }, /* FT4232H */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6014U, .driver_data = 0U }, /* FT232H */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6015U, .driver_data = 0U }, /* FT-X series */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6040U, .driver_data = 0U }, /* FT2233HP */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6041U, .driver_data = 0U }, /* FT4233HP */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6042U, .driver_data = 0U }, /* FT2232HP */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6043U, .driver_data = 0U }, /* FT4232HP */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6044U, .driver_data = 0U }, /* FT233HP */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6045U, .driver_data = 0U }, /* FT232HP */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x6048U, .driver_data = 0U }, /* FT4232HA */
	{ .match_flags = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT, .vendor = 0x0403U, .product = 0x0000U, .driver_data = 0U } /* FT232R whose product number was overwritten with 0 */
};

/* The entries of drv_ftdi_ids. */
const size_t drv_ftdi_id_count = sizeof(drv_ftdi_ids) / sizeof(drv_ftdi_ids[0]);

/*
 * Finds the entry of a table for a vendor and product.
 *
 * Looks at each entry in order and returns the first that matches both the
 * vendor and the product.  An entry that does not ask for both is never
 * returned, because this table form matches nothing else.
 */
const struct drv_usb_id *
drv_usb_serial_id_find(
	const struct drv_usb_id *ids,
	size_t count,
	uint16_t vendor,
	uint16_t product)
{
	size_t i;
	uint32_t both;

	/* A missing table or an empty one has no entry. */
	if (ids == NULL || count == 0) {
		return NULL;
	}

	/* Both numbers must be asked for by an entry before it can match. */
	both = DRV_USB_ID_VENDOR | DRV_USB_ID_PRODUCT;

	/* Walks the table in order, so the first match wins. */
	for (i = 0; i < count; i++) {
		if ((ids[i].match_flags & both) != both) {
			continue;
		}
		if (ids[i].vendor == vendor && ids[i].product == product) {
			return &ids[i];
		}
	}

	/* No entry has this vendor and product. */
	return NULL;
}
