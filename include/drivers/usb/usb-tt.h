/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * USB transaction translator buffer clearing: the decisions and the request
 * words
 *
 * A high-speed hub carries a full- or low-speed device's bulk and control
 * transfers through a transaction translator (TT), which keeps a buffer for
 * each such transfer in flight.  When the host ends one of those transfers
 * in error, the buffer may be left busy, and the transfers after it can
 * fail or return old data until the hub is told to free it with the
 * Clear_TT_Buffer request (USB 2.0 section 11.24.2.3).  The USB core issues
 * that request before it resumes an endpoint the host controller stopped on
 * a transfer error.  These helpers hold no lock and touch no hardware; they
 * only decide whether the request is wanted and build its words.
 */

#ifndef KERN_DRIVERS_USB_USB_TT_H
#define KERN_DRIVERS_USB_USB_TT_H

#include <stdint.h>

/*
 * bmRequestType of a hub class request addressed to a port (USB 2.0
 * Table 11-16): host to device, class, other (port) recipient.
 */
#define DRV_USB_HUB_REQUEST_TYPE_PORT 0x23U

/* bRequest of Clear_TT_Buffer (USB 2.0 Table 11-16). */
#define DRV_USB_HUB_CLEAR_TT_BUFFER 8U

/* The endpoint type codes of Clear_TT_Buffer's wValue (USB 2.0 Table 11-17). */
#define DRV_USB_TT_TYPE_CONTROL 0U
#define DRV_USB_TT_TYPE_BULK 2U

/*
 * Why a bulk or interrupt endpoint is latched halted.
 *
 * A device STALL is a protocol answer that leaves the transaction
 * translator's buffer free.  A transfer error that stopped the endpoint in
 * the host controller may leave it busy.  The latch is non-zero in both
 * cases, so a test for "halted" is a test for non-zero.
 */
enum drv_usb_halt_latch {
	/* The endpoint is not halted. */
	DRV_USB_HALT_NONE = 0,

	/* The device answered with a STALL. */
	DRV_USB_HALT_STALL = 1,

	/* The host controller stopped the endpoint on a transfer error. */
	DRV_USB_HALT_ERROR = 2
};

/*
 * Chooses the latch a finished transfer leaves.
 *
 * stall is non-zero when the transfer ended with a STALL; hcd_halted is
 * non-zero when the host controller reports that it stopped the endpoint.
 * A STALL wins over an error, and an error over nothing.
 */
static inline unsigned
drv_usb_halt_latch_for(
	unsigned stall,
	unsigned hcd_halted)
{
	/* A STALL leaves the translator's buffer free whatever else was seen. */
	if (stall != 0)
		return DRV_USB_HALT_STALL;

	/* An endpoint the controller stopped may have left the buffer busy. */
	if (hcd_halted != 0)
		return DRV_USB_HALT_ERROR;

	/* The endpoint did not halt. */
	return DRV_USB_HALT_NONE;
}

/*
 * Builds the wValue of Clear_TT_Buffer for one endpoint of a device.
 *
 * bus_address is the address the device answers to on the wire, 0..127.
 * endpoint_address is the endpoint's bEndpointAddress: the number in bits
 * 3..0 and the direction in bit 7 (set for IN).  control is non-zero for a
 * control endpoint and 0 for a bulk one.  The value is the endpoint number
 * in bits 3..0, the device address in bits 10..4, the endpoint type in bits
 * 12..11 and the direction in bit 15 (USB 2.0 Table 11-17).  For a control
 * endpoint the request is made for each direction in turn.
 */
static inline uint16_t
drv_usb_tt_clear_value(
	unsigned bus_address,
	unsigned endpoint_address,
	unsigned control)
{
	unsigned value;
	unsigned type;

	/* The endpoint number takes the low four bits. */
	value = endpoint_address & 15U;

	/* The device address sits above the endpoint number. */
	value |= (bus_address & 127U) << 4;

	/* The endpoint type is control or bulk; nothing else is cleared. */
	type = DRV_USB_TT_TYPE_BULK;
	if (control != 0)
		type = DRV_USB_TT_TYPE_CONTROL;
	value |= type << 11;

	/* The direction is the top bit, set for an IN endpoint. */
	if ((endpoint_address & 0x80U) != 0)
		value |= 0x8000U;

	return (uint16_t)value;
}

/*
 * Builds the wIndex of Clear_TT_Buffer: the translator to clear.
 *
 * A hub with one translator for all its ports takes translator number 1; a
 * hub with a translator for each port takes the number of the port the
 * device is reached through (USB 2.0 section 11.24.2.3).
 */
static inline uint16_t
drv_usb_tt_clear_index(
	unsigned multi_tt,
	unsigned port)
{
	/* A translator for each port is named by its port. */
	if (multi_tt != 0)
		return (uint16_t)port;

	/* The only translator of the hub. */
	return 1U;
}

/*
 * Decides whether a Clear_TT_Buffer is wanted before an endpoint resumes.
 *
 * It is wanted when a full- or low-speed device (slow_device) behind a
 * translator (behind_tt) has a bulk or control endpoint (bulk_or_control)
 * that the host controller stopped on a transfer error
 * (latch == DRV_USB_HALT_ERROR).  A STALL leaves the buffer free, and some
 * hubs misbehave when asked to clear it, so it is not cleared.  An
 * interrupt or isochronous endpoint does not use a buffer that a clear
 * frees.  Every argument other than latch is 0 or 1.
 */
static inline int
drv_usb_tt_clear_wanted(
	unsigned slow_device,
	unsigned behind_tt,
	unsigned bulk_or_control,
	unsigned latch)
{
	/* A device that is not full or low speed does not use a translator. */
	if (slow_device == 0)
		return 0;

	/* A device that is not behind a translator has no buffer to clear. */
	if (behind_tt == 0)
		return 0;

	/* Only bulk and control transfers keep a buffer in the translator. */
	if (bulk_or_control == 0)
		return 0;

	/* Only a stop on a transfer error may have left the buffer busy. */
	if (latch != DRV_USB_HALT_ERROR)
		return 0;

	return 1;
}

/*
 * Finds the hub whose translator carries a device's transfers.
 *
 * high_speed lists the device's ancestors from its parent up to, but not
 * including, the root hub: element i is non-zero when that ancestor is a
 * high-speed hub.  depth is the number of elements.  On success it returns
 * 1 and stores the index of the nearest high-speed ancestor in *index; the
 * translator is that hub's, and the port to name is the one the path enters
 * the hub through.  It returns 0 and leaves *index alone when no ancestor is
 * high speed (a root device, or a path of full-speed hubs only).
 */
static inline int
drv_usb_tt_locate(
	const unsigned *high_speed,
	unsigned depth,
	unsigned *index)
{
	unsigned position;

	/* Walks from the parent upward, so the nearest translator wins. */
	for (position = 0; position < depth; position++) {
		/* A high-speed hub is the translator's hub. */
		if (high_speed[position] != 0) {
			*index = position;
			return 1;
		}
	}

	/* No high-speed hub on the path. */
	return 0;
}

#endif /* KERN_DRIVERS_USB_USB_TT_H */
