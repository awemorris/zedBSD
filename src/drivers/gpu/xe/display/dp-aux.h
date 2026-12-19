/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DisplayPort AUX channels of display 20 (dp-aux.c).
 *
 * A DisplayPort sink is reached over its port's AUX channel: native
 * requests read and write its DPCD registers, and I2C requests carried
 * over AUX reach the I2C devices behind it (the EDID at 0x50 and its
 * segment pointer at 0x30).  The built-in panel's light and the external
 * DisplayPort outputs both use this file.
 *
 * Each request is at most 16 bytes of data; a longer DPCD read or write
 * is split.  A deferral is tried again, up to 32 times, a timeout or a
 * damaged reply up to five times, a millisecond apart.  One request at a
 * time per channel: the caller serializes the users of a channel.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_DP_AUX_H
#define DRIVERS_GPU_XE_DISPLAY_DP_AUX_H

#include <stdint.h>

struct xe_de;

/* The most data bytes one AUX request carries. */
#define XE_AUX_MAX_DATA			16U

/* The I2C addresses of a sink's EDID and its segment pointer. */
#define XE_AUX_DDC_EDID			0x50U
#define XE_AUX_DDC_SEGMENT		0x30U

/* The bytes of one EDID block. */
#define XE_AUX_EDID_BLOCK		128U

/*
 * One AUX channel: the display's registers and the channel's control
 * register.  Kept by the channel's user; it holds no lock of its own.
 */
struct xe_aux {
	struct xe_de *de;
	uint32_t control;
	unsigned channel;
};

/*
 * ==== The channel ====
 */

/* Prepares a channel by its index (XE_AUX_* of ports.h).  Returns 0, or EINVAL for a channel display 20 lacks. */
int
drv_xe_aux_init(
	struct xe_aux *aux,
	struct xe_de *de,
	unsigned channel);

/*
 * Asks for the channel's power (on nonzero) or lets it go.  Display 20
 * does not report when the power is up, so an asking caller waits a fixed
 * time, as the hardware requires.
 */
void
drv_xe_aux_power(
	struct xe_aux *aux,
	int on);

/*
 * Reads (write zero) or writes count bytes of the sink's DPCD at address,
 * split into requests of at most XE_AUX_MAX_DATA.  Returns 0, EINVAL for
 * no bytes, ETIMEDOUT when the sink keeps deferring or does not answer,
 * or EIO when it refuses or the reply is damaged.
 */
int
drv_xe_aux_dpcd(
	struct xe_aux *aux,
	int write,
	uint32_t address,
	uint8_t *data,
	unsigned count);

/*
 * Reads one 128-byte EDID block over I2C: the segment (block / 2) when
 * the block is past the first two, the offset, then the bytes, the
 * transaction ended with a stop.  Returns 0, ENXIO when nothing answers
 * at the EDID's address, ETIMEDOUT or EIO.
 */
int
drv_xe_aux_edid_block(
	struct xe_aux *aux,
	unsigned block,
	uint8_t *bytes);

/*
 * Writes count bytes to an I2C device at its 7-bit address, then ends the
 * transaction (the DP++ adapter's registers, HDMI's SCDC behind a
 * protocol converter).  Returns as drv_xe_aux_edid_block().
 */
int
drv_xe_aux_i2c_write(
	struct xe_aux *aux,
	unsigned address,
	const uint8_t *data,
	unsigned count);

/*
 * Writes an offset to an I2C device, then reads count bytes from it, the
 * transaction ended with a stop.  Returns as drv_xe_aux_edid_block().
 */
int
drv_xe_aux_i2c_read(
	struct xe_aux *aux,
	unsigned address,
	unsigned offset,
	uint8_t *data,
	unsigned count);

/*
 * ==== The arithmetic (host-tested) ====
 */

/*
 * Builds a native request's bytes: the write (write nonzero) or read of
 * count bytes at a DPCD address, then the data to write.  Returns the
 * request's length.
 */
unsigned
drv_xe_aux_request(
	uint8_t *message,
	int write,
	uint32_t address,
	const uint8_t *data,
	unsigned count);

/*
 * Builds an I2C-over-AUX request's bytes: a write (write nonzero) or read
 * of count bytes at a 7-bit I2C address, the middle-of-transaction flag
 * when more follows; count zero is an address-only request, which a
 * clear flag makes the stop.  Returns the request's length.
 */
unsigned
drv_xe_aux_i2c_request(
	uint8_t *message,
	int write,
	int more,
	unsigned address,
	const uint8_t *data,
	unsigned count);

/* Packs up to four bytes into an AUX data register, the first in the high byte. */
uint32_t
drv_xe_aux_pack(
	const uint8_t *bytes,
	unsigned count);

/* Unpacks an AUX data register into up to four bytes. */
void
drv_xe_aux_unpack(
	uint32_t word,
	uint8_t *bytes,
	unsigned count);

/* Reports the control register of an AUX channel on a display of the given traits (0 for a channel it lacks). */
uint32_t
drv_xe_aux_control(
	uint32_t traits,
	unsigned channel);

#endif /* DRIVERS_GPU_XE_DISPLAY_DP_AUX_H */
