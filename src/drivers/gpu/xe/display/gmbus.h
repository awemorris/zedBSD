/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The display's I2C controller for the DDC of HDMI and DVI ports
 * (gmbus.c).
 *
 * An HDMI sink answers on its connector's DDC lines: its EDID at I2C
 * address 0x50 (with a segment pointer at 0x30 for blocks past the first
 * two) and its status and control channel (SCDC) at 0x54.  The south
 * display's GMBUS controller drives those lines for the pin the VBT names
 * for the port.  One transfer at a time: the caller serializes the users.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_GMBUS_H
#define DRIVERS_GPU_XE_DISPLAY_GMBUS_H

#include <stdint.h>

struct xe_de;

/* The I2C addresses of a sink's EDID, its segment pointer and its SCDC. */
#define XE_GMBUS_EDID			0x50U
#define XE_GMBUS_SEGMENT		0x30U
#define XE_GMBUS_SCDC			0x54U

/* The bytes of one EDID block. */
#define XE_GMBUS_EDID_BLOCK		128U

/* The most bytes one transfer reads or writes. */
#define XE_GMBUS_MAX			511U

/* No EDID segment to write first. */
#define XE_GMBUS_NO_SEGMENT		0xffU

/*
 * ==== The controller ====
 */

/*
 * Writes an offset to the I2C device at a 7-bit address on a pin, then
 * reads count bytes from it, ending with a stop; when segment is not
 * XE_GMBUS_NO_SEGMENT, the EDID segment pointer is written first.
 * Returns 0, ENXIO when nothing answers (tried twice), ETIMEDOUT when the
 * controller does not finish, or EINVAL.
 */
int
drv_xe_gmbus_read(
	struct xe_de *de,
	unsigned pin,
	unsigned segment,
	unsigned address,
	unsigned offset,
	uint8_t *data,
	unsigned count);

/* Writes count bytes to the I2C device at a 7-bit address on a pin, ending with a stop.  Returns as drv_xe_gmbus_read(). */
int
drv_xe_gmbus_write(
	struct xe_de *de,
	unsigned pin,
	unsigned address,
	const uint8_t *data,
	unsigned count);

/* Reads one 128-byte EDID block from the sink on a pin.  Returns as drv_xe_gmbus_read(). */
int
drv_xe_gmbus_edid_block(
	struct xe_de *de,
	unsigned pin,
	unsigned block,
	uint8_t *bytes);

#endif /* DRIVERS_GPU_XE_DISPLAY_GMBUS_H */
