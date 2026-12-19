/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The DisplayPort AUX channels of display 20 (see dp-aux.h).
 *
 * A request writes its bytes into the channel's data registers (the first
 * byte in a register's high byte), then the control with the request's
 * size, which starts it; the control is read every millisecond until the
 * channel is no longer busy.  The reply's first byte carries the native
 * reply in bits 5:4 and, for an I2C request, the I2C reply in bits 7:6.
 * The channel's power request is kept set in every control word.
 *
 * An I2C transfer over AUX follows the I2C bus: each message begins with
 * an address-only request (the start), its bytes follow in requests with
 * the middle-of-transaction flag, and the transaction ends with an
 * address-only request without the flag (the stop).  A read the sink
 * answers with fewer bytes than asked is continued from where it ended.
 */

#include "dp-aux.h"
#include "power-well.h"
#include "../platform.h"
#include <kern/kcrt.h>

#include <kern/clock.h>
#include <kern/sched.h>

#include <uapi/errno.h>

/*
 * The AUX channels of display 20: A and B after the four Type-C
 * channels, 0x200 apart from USB-C 1's at 0x16f210, the data registers
 * after the control; the control's busy, done, timeout error, the longest
 * timeout, receive error, message size (bits 24:20), power request, and
 * the fast wake and ordinary sync pulse counts less one.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux_regs.h
 * (__xe2lpd_aux_ch_idx(), _XELPDP_USBC1_AUX_CH_CTL,
 * _XELPDP_USBC2_AUX_CH_CTL, _XELPDP_USBC1_AUX_CH_DATA1,
 * DP_AUX_CH_CTL_SEND_BUSY, DP_AUX_CH_CTL_DONE,
 * DP_AUX_CH_CTL_TIME_OUT_ERROR, DP_AUX_CH_CTL_TIME_OUT_MAX,
 * DP_AUX_CH_CTL_RECEIVE_ERROR, DP_AUX_CH_CTL_MESSAGE_SIZE_MASK,
 * XELPDP_DP_AUX_CH_CTL_POWER_REQUEST) and intel_dp_aux.c
 * (skl_get_aux_send_ctl(), intel_dp_aux_sync_len(): 32,
 * intel_dp_aux_fw_sync_len(): 18).
 */
#define XE_AUX_REGISTERS		0x16f210U
#define XE_AUX_CHANNEL_STRIDE		0x200U
#define XE_AUX_CHANNELS			6U
#define XE_AUX_DATA			4U
#define XE_AUX_DATA_REGISTERS		5U
#define XE_AUX_BUSY			0x80000000U
#define XE_AUX_DONE			0x40000000U
#define XE_AUX_TIMEOUT			0x10000000U
#define XE_AUX_TIMEOUT_MAX		0x0c000000U
#define XE_AUX_RECEIVE_ERROR		0x02000000U
#define XE_AUX_SIZE_SHIFT		20U
#define XE_AUX_SIZE_MASK		0x01f00000U
#define XE_AUX_POWER_REQUEST		0x00080000U
#define XE_AUX_FAST_SYNC		((18U - 1U) << 5)
#define XE_AUX_SYNC			(32U - 1U)

/*
 * A display with its own registers for A and B (XE_DISPLAY_LEGACY_AB):
 * the control of A at 0x64010 and of B 0x100 after it, the Type-C
 * channels unchanged.
 *
 * Values referenced: Linux 7.2 drivers/gpu/drm/i915/display/
 * intel_dp_aux_regs.h lines 21 to 45 (_DPA_AUX_CH_CTL, _DPB_AUX_CH_CTL,
 * XELPDP_DP_AUX_CH_CTL).
 */
#define XE_AUX_LEGACY			0x64010U
#define XE_AUX_LEGACY_STRIDE		0x100U
#define XE_AUX_CHANNEL_A		4U

/*
 * How long the channel's power takes: display 20's AUX power has no
 * usable status, and the driver waits 600 microseconds after asking
 * (rounded up to the scheduler's millisecond).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_power_well.c
 * (xelpdp_aux_power_well_enable()).
 */
#define XE_AUX_POWER_MS			1U

/*
 * An AUX request: the native write 8 and read 9, the I2C write 0 and read
 * 1 with the middle-of-transaction flag 4, in the high nibble of the
 * first byte; the reply's native code in bits 5:4 and I2C code in bits
 * 7:6 (each 0 acknowledged, 1 refused, 2 deferred); at most 16 bytes of
 * data after a four-byte header (three for an address-only request).
 *
 * Values referenced: VESA DisplayPort 1.4 (the AUX request transaction
 * syntax and the reply codes), as Linux v6.8.12
 * include/drm/display/drm_dp.h names them (DP_AUX_I2C_WRITE,
 * DP_AUX_I2C_READ, DP_AUX_I2C_MOT, DP_AUX_NATIVE_WRITE,
 * DP_AUX_NATIVE_READ, DP_AUX_NATIVE_REPLY_ACK, DP_AUX_NATIVE_REPLY_NACK,
 * DP_AUX_NATIVE_REPLY_DEFER, DP_AUX_I2C_REPLY_ACK, DP_AUX_I2C_REPLY_NACK,
 * DP_AUX_I2C_REPLY_DEFER, DP_AUX_MAX_PAYLOAD_BYTES; drm_dp_helper.c
 * shifts the reply byte right by four).
 */
#define XE_AUX_I2C_WRITE		0x0U
#define XE_AUX_I2C_READ			0x1U
#define XE_AUX_I2C_MORE			0x4U
#define XE_AUX_NATIVE_WRITE		0x8U
#define XE_AUX_NATIVE_READ		0x9U
#define XE_AUX_NATIVE_MASK		0x30U
#define XE_AUX_NATIVE_ACK		0x00U
#define XE_AUX_NATIVE_NACK		0x10U
#define XE_AUX_NATIVE_DEFER		0x20U
#define XE_AUX_I2C_MASK			0xc0U
#define XE_AUX_I2C_ACK			0x00U
#define XE_AUX_I2C_NACK			0x40U
#define XE_AUX_I2C_DEFER		0x80U
#define XE_AUX_HEADER			4U
#define XE_AUX_ADDRESS_ONLY		3U

/* How often an AUX request is tried, and how long the channel may stay busy, in milliseconds. */
#define XE_AUX_ERROR_TRIES		5U
#define XE_AUX_DEFER_TRIES		32U
#define XE_AUX_BUSY_MS			10U

static int xe_aux_native(struct xe_aux *aux, int write, uint32_t address, uint8_t *data, unsigned count);
static int xe_aux_i2c(struct xe_aux *aux, int write, int more, unsigned address, uint8_t *data, unsigned count, unsigned *moved);
static int xe_aux_i2c_message(struct xe_aux *aux, int write, unsigned address, uint8_t *data, unsigned count);
static void xe_aux_i2c_stop(struct xe_aux *aux, int write, unsigned address);
static int xe_aux_once(struct xe_aux *aux, const uint8_t *message, unsigned length, uint8_t *reply, unsigned *reply_length);
static int xe_aux_once_gated(struct xe_aux *aux, const uint8_t *message, unsigned length, uint8_t *reply, unsigned *reply_length);
static void xe_aux_pause(void);

/*
 * Prepares a channel by its index.
 */
int
drv_xe_aux_init(
	struct xe_aux *aux,
	struct xe_de *de,
	unsigned channel)
{
	uint32_t control;

	/* A channel the display lacks. */
	control = drv_xe_aux_control(drv_xe_de_traits(de), channel);
	if (control == 0U)
		return EINVAL;

	/* Succeeded: the channel. */
	aux->de = de;
	aux->control = control;
	aux->channel = channel;
	return 0;
}

/*
 * Asks for the channel's power, or lets it go.
 */
void
drv_xe_aux_power(
	struct xe_aux *aux,
	int on)
{
	/* Lets the power go. */
	if (!on) {
		(void)drv_xe_de_rmw(aux->de, aux->control, XE_AUX_POWER_REQUEST, 0U);
		return;
	}

	/* Asks for it and waits the time it takes. */
	(void)drv_xe_de_rmw(aux->de, aux->control, XE_AUX_POWER_REQUEST, XE_AUX_POWER_REQUEST);
	sched_sleep(clock_ticks() + kern_ms_to_ticks(XE_AUX_POWER_MS));
}

/*
 * Reads or writes a run of DPCD bytes, a request of at most
 * XE_AUX_MAX_DATA at a time.
 */
int
drv_xe_aux_dpcd(
	struct xe_aux *aux,
	int write,
	uint32_t address,
	uint8_t *data,
	unsigned count)
{
	unsigned done;
	unsigned chunk;
	int error;

	/* No bytes is no request. */
	if (count == 0U)
		return EINVAL;

	/* Each request's share. */
	for (done = 0U; done < count; done += chunk) {
		chunk = count - done;
		if (chunk > XE_AUX_MAX_DATA)
			chunk = XE_AUX_MAX_DATA;
		error = xe_aux_native(aux, write, address + done, data + done, chunk);
		if (error != 0)
			return error;
	}

	/* Succeeded: every byte moved. */
	return 0;
}

/*
 * Reads one EDID block: the segment pointer for blocks past the first
 * two, the offset, the bytes, the stop.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/drm_edid.c
 * (drm_do_probe_ddc_edid(): the segment, offset and read messages,
 * DDC_SEGMENT_ADDR, DDC_ADDR).
 */
int
drv_xe_aux_edid_block(
	struct xe_aux *aux,
	unsigned block,
	uint8_t *bytes)
{
	uint8_t segment;
	uint8_t offset;
	int error;

	/* The segment of a block past the first two. */
	if (block >= 2U) {
		segment = (uint8_t)(block / 2U);
		error = xe_aux_i2c_message(aux, 1, XE_AUX_DDC_SEGMENT, &segment, 1U);
		if (error != 0) {
			xe_aux_i2c_stop(aux, 1, XE_AUX_DDC_SEGMENT);
			return error;
		}
	}

	/* The block's offset within its segment, then its bytes. */
	offset = (uint8_t)((block & 1U) * XE_AUX_EDID_BLOCK);
	error = xe_aux_i2c_message(aux, 1, XE_AUX_DDC_EDID, &offset, 1U);
	if (error == 0)
		error = xe_aux_i2c_message(aux, 0, XE_AUX_DDC_EDID, bytes, XE_AUX_EDID_BLOCK);

	/* The stop ends the transaction either way. */
	xe_aux_i2c_stop(aux, 0, XE_AUX_DDC_EDID);
	if (error != 0)
		return error;

	/* Succeeded: the block. */
	return 0;
}

/*
 * Writes bytes to an I2C device, then the stop.
 */
int
drv_xe_aux_i2c_write(
	struct xe_aux *aux,
	unsigned address,
	const uint8_t *data,
	unsigned count)
{
	uint8_t copy[XE_AUX_MAX_DATA];
	int error;

	/* At most one request's bytes. */
	if (count == 0U || count > XE_AUX_MAX_DATA)
		return EINVAL;
	kern_memcpy(copy, data, count);

	/* The message, and the stop. */
	error = xe_aux_i2c_message(aux, 1, address, copy, count);
	xe_aux_i2c_stop(aux, 1, address);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are written. */
	return 0;
}

/*
 * Writes an offset to an I2C device, reads its bytes, then the stop.
 */
int
drv_xe_aux_i2c_read(
	struct xe_aux *aux,
	unsigned address,
	unsigned offset,
	uint8_t *data,
	unsigned count)
{
	uint8_t byte;
	int error;

	/* The offset, then the bytes. */
	byte = (uint8_t)offset;
	error = xe_aux_i2c_message(aux, 1, address, &byte, 1U);
	if (error == 0)
		error = xe_aux_i2c_message(aux, 0, address, data, count);

	/* The stop ends the transaction either way. */
	xe_aux_i2c_stop(aux, 0, address);
	if (error != 0)
		return error;

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Builds a native request: the request in the high nibble of the first
 * byte with the address's bits 19:16, its bits 15:8 and 7:0, the byte
 * count less one, then a write's data.
 */
unsigned
drv_xe_aux_request(
	uint8_t *message,
	int write,
	uint32_t address,
	const uint8_t *data,
	unsigned count)
{
	unsigned request;
	unsigned index;

	/* The header. */
	request = XE_AUX_NATIVE_READ;
	if (write)
		request = XE_AUX_NATIVE_WRITE;
	message[0] = (uint8_t)((request << 4) | ((address >> 16) & 0x0fU));
	message[1] = (uint8_t)(address >> 8);
	message[2] = (uint8_t)address;
	message[3] = (uint8_t)(count - 1U);

	/* A read carries no data. */
	if (!write)
		return XE_AUX_HEADER;

	/* A write's data after the header. */
	for (index = 0U; index < count; index++)
		message[XE_AUX_HEADER + index] = data[index];

	/* Succeeded: the header and the data. */
	return XE_AUX_HEADER + count;
}

/*
 * Builds an I2C-over-AUX request: the I2C request (with the middle flag)
 * in the high nibble of the first byte, zero, the 7-bit address, and
 * unless the request is address-only the byte count less one and a
 * write's data.
 */
unsigned
drv_xe_aux_i2c_request(
	uint8_t *message,
	int write,
	int more,
	unsigned address,
	const uint8_t *data,
	unsigned count)
{
	unsigned request;
	unsigned index;

	/* The header. */
	request = XE_AUX_I2C_READ;
	if (write)
		request = XE_AUX_I2C_WRITE;
	if (more)
		request |= XE_AUX_I2C_MORE;
	message[0] = (uint8_t)(request << 4);
	message[1] = 0U;
	message[2] = (uint8_t)(address & 0x7fU);

	/* An address-only request ends there. */
	if (count == 0U)
		return XE_AUX_ADDRESS_ONLY;
	message[3] = (uint8_t)(count - 1U);

	/* A read carries no data. */
	if (!write)
		return XE_AUX_HEADER;

	/* A write's data after the header. */
	for (index = 0U; index < count; index++)
		message[XE_AUX_HEADER + index] = data[index];

	/* Succeeded: the header and the data. */
	return XE_AUX_HEADER + count;
}

/* Packs up to four bytes, the first in the high byte. */
uint32_t
drv_xe_aux_pack(
	const uint8_t *bytes,
	unsigned count)
{
	uint32_t word;
	unsigned index;

	/* Each byte from the high end down. */
	word = 0U;
	for (index = 0U; index < count && index < 4U; index++)
		word |= (uint32_t)bytes[index] << (24U - 8U * index);

	/* Succeeded: the register's word. */
	return word;
}

/* Unpacks up to four bytes, the first from the high byte. */
void
drv_xe_aux_unpack(
	uint32_t word,
	uint8_t *bytes,
	unsigned count)
{
	unsigned index;

	/* Each byte from the high end down. */
	for (index = 0U; index < count && index < 4U; index++)
		bytes[index] = (uint8_t)(word >> (24U - 8U * index));
}

/*
 * Reports a channel's control register: the Type-C channels 0 to 3, then
 * A (4) and B (5), 0x200 apart, or at their own registers on a display
 * with XE_DISPLAY_LEGACY_AB.
 */
uint32_t
drv_xe_aux_control(
	uint32_t traits,
	unsigned channel)
{
	/* A channel the display lacks. */
	if (channel >= XE_AUX_CHANNELS)
		return 0U;

	/* A and B of a display with registers of their own. */
	if ((traits & XE_DISPLAY_LEGACY_AB) != 0U && channel >= XE_AUX_CHANNEL_A)
		return XE_AUX_LEGACY + (channel - XE_AUX_CHANNEL_A) * XE_AUX_LEGACY_STRIDE;

	/* Succeeded: the channel's control. */
	return XE_AUX_REGISTERS + channel * XE_AUX_CHANNEL_STRIDE;
}

/*
 * Sends one native request and tries again until the sink acknowledges
 * it: a deferral up to XE_AUX_DEFER_TRIES times, a channel error up to
 * XE_AUX_ERROR_TRIES, a millisecond apart.  A read's bytes are copied out.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux.c (intel_dp_aux_transfer(),
 * intel_dp_aux_xfer()).
 */
static int
xe_aux_native(
	struct xe_aux *aux,
	int write,
	uint32_t address,
	uint8_t *data,
	unsigned count)
{
	uint8_t message[XE_AUX_HEADER + XE_AUX_MAX_DATA];
	uint8_t reply[XE_AUX_DATA_REGISTERS * 4U];
	unsigned length;
	unsigned reply_length;
	unsigned errors;
	unsigned defers;
	unsigned code;
	unsigned index;
	int error;

	/* At most one message's data. */
	if (count == 0U || count > XE_AUX_MAX_DATA)
		return EINVAL;
	length = drv_xe_aux_request(message, write, address, data, count);

	/* Tries until the sink acknowledges or the tries run out. */
	errors = 0U;
	defers = 0U;
	for (;;) {
		reply_length = 0U;
		error = xe_aux_once(aux, message, length, reply, &reply_length);
		if (error != 0) {
			/* A channel error, tried again. */
			errors++;
			if (errors >= XE_AUX_ERROR_TRIES)
				return error;
			xe_aux_pause();
			continue;
		}

		/* The sink's answer. */
		code = reply[0] & XE_AUX_NATIVE_MASK;
		if (code == XE_AUX_NATIVE_ACK)
			break;
		if (code != XE_AUX_NATIVE_DEFER)
			return EIO;
		defers++;
		if (defers >= XE_AUX_DEFER_TRIES)
			return ETIMEDOUT;
		xe_aux_pause();
	}

	/* A write is done; a read's data follows the reply's code. */
	if (write)
		return 0;
	if (reply_length < count + 1U)
		return EIO;
	for (index = 0U; index < count; index++)
		data[index] = reply[1U + index];

	/* Succeeded: the bytes are read. */
	return 0;
}

/*
 * Sends one I2C-over-AUX request and tries again while the sink or the
 * I2C device defers.  Stores in *moved the bytes the request moved (a
 * read may be answered short).  Returns 0, ENXIO when the I2C device does
 * not answer, ETIMEDOUT, or EIO.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/display/
 * drm_dp_helper.c (drm_dp_i2c_do_msg(): the native and I2C reply codes,
 * a short read).
 */
static int
xe_aux_i2c(
	struct xe_aux *aux,
	int write,
	int more,
	unsigned address,
	uint8_t *data,
	unsigned count,
	unsigned *moved)
{
	uint8_t message[XE_AUX_HEADER + XE_AUX_MAX_DATA];
	uint8_t reply[XE_AUX_DATA_REGISTERS * 4U];
	unsigned length;
	unsigned reply_length;
	unsigned errors;
	unsigned defers;
	unsigned index;
	int error;

	/* At most one message's data. */
	if (count > XE_AUX_MAX_DATA)
		return EINVAL;
	length = drv_xe_aux_i2c_request(message, write, more, address, data, count);

	/* Tries until both the sink and the I2C device acknowledge. */
	errors = 0U;
	defers = 0U;
	*moved = 0U;
	for (;;) {
		reply_length = 0U;
		error = xe_aux_once(aux, message, length, reply, &reply_length);
		if (error != 0) {
			/* A channel error, tried again. */
			errors++;
			if (errors >= XE_AUX_ERROR_TRIES)
				return error;
			xe_aux_pause();
			continue;
		}

		/* The sink refused, or deferred. */
		if ((reply[0] & XE_AUX_NATIVE_MASK) == XE_AUX_NATIVE_NACK)
			return EIO;
		if ((reply[0] & XE_AUX_NATIVE_MASK) == XE_AUX_NATIVE_DEFER) {
			defers++;
			if (defers >= XE_AUX_DEFER_TRIES)
				return ETIMEDOUT;
			xe_aux_pause();
			continue;
		}

		/* The I2C device acknowledged, refused, or deferred. */
		if ((reply[0] & XE_AUX_I2C_MASK) == XE_AUX_I2C_ACK)
			break;
		if ((reply[0] & XE_AUX_I2C_MASK) == XE_AUX_I2C_NACK)
			return ENXIO;
		defers++;
		if (defers >= XE_AUX_DEFER_TRIES)
			return ETIMEDOUT;
		xe_aux_pause();
	}

	/* A write moved its bytes; a read moved those that came back. */
	if (write) {
		*moved = count;
		return 0;
	}
	if (count == 0U)
		return 0;
	if (reply_length < 2U)
		return EIO;
	*moved = reply_length - 1U;
	if (*moved > count)
		*moved = count;
	for (index = 0U; index < *moved; index++)
		data[index] = reply[1U + index];

	/* Succeeded: the bytes that came back. */
	return 0;
}

/*
 * Moves one I2C message: the start (an address-only request with the
 * middle flag), then its bytes in requests of at most XE_AUX_MAX_DATA,
 * each with the middle flag; the caller sends the stop.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/display/
 * drm_dp_helper.c (drm_dp_i2c_xfer()).
 */
static int
xe_aux_i2c_message(
	struct xe_aux *aux,
	int write,
	unsigned address,
	uint8_t *data,
	unsigned count)
{
	unsigned done;
	unsigned chunk;
	unsigned moved;
	int error;

	/* The start. */
	error = xe_aux_i2c(aux, write, 1, address, NULL, 0U, &moved);
	if (error != 0)
		return error;

	/* The bytes; a short read goes on from where it ended. */
	for (done = 0U; done < count; done += moved) {
		chunk = count - done;
		if (chunk > XE_AUX_MAX_DATA)
			chunk = XE_AUX_MAX_DATA;
		error = xe_aux_i2c(aux, write, 1, address, data + done, chunk, &moved);
		if (error != 0)
			return error;
		if (moved == 0U)
			return EIO;
	}

	/* Succeeded: the message's bytes moved. */
	return 0;
}

/* Ends an I2C transaction: an address-only request without the middle flag. */
static void
xe_aux_i2c_stop(
	struct xe_aux *aux,
	int write,
	unsigned address)
{
	unsigned moved;

	/* A stop the sink does not answer leaves nothing to undo. */
	(void)xe_aux_i2c(aux, write, 0, address, NULL, 0U, &moved);
}

/*
 * Sends one AUX message and collects its reply, holding the device's
 * display gate (when the engine has one) for the one message, so no CD
 * clock change runs while it does.  The gate is let go between the
 * messages of a retry.  Returns what xe_aux_once_gated() returns.
 */
static int
xe_aux_once(
	struct xe_aux *aux,
	const uint8_t *message,
	unsigned length,
	uint8_t *reply,
	unsigned *reply_length)
{
	struct mutex *gate;
	int error;

	/* Holds the display gate for the message. */
	gate = drv_xe_de_gate(aux->de);
	if (gate != NULL)
		mutex_lock(gate);

	/* Sends the message and collects its reply. */
	error = xe_aux_once_gated(aux, message, length, reply, reply_length);

	/* Lets the display gate go. */
	if (gate != NULL)
		mutex_unlock(gate);

	/* Reports what the message came to. */
	return error;
}

/*
 * Sends one AUX message and collects its reply.  Returns 0 with the
 * reply, ETIMEDOUT when the channel stays busy or the sink does not
 * answer, or EIO for a damaged reply.  The caller holds the display gate.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_aux.c (intel_dp_aux_xfer(),
 * skl_get_aux_send_ctl(), intel_dp_aux_pack(), intel_dp_aux_unpack()).
 */
static int
xe_aux_once_gated(
	struct xe_aux *aux,
	const uint8_t *message,
	unsigned length,
	uint8_t *reply,
	unsigned *reply_length)
{
	uint64_t deadline;
	uint64_t now;
	uint32_t control;
	uint32_t status;
	unsigned index;
	unsigned chunk;

	/* The message's bytes into the data registers. */
	for (index = 0U; index < length; index += 4U) {
		chunk = length - index;
		if (chunk > 4U)
			chunk = 4U;
		drv_xe_de_write(aux->de, aux->control + XE_AUX_DATA + index, drv_xe_aux_pack(message + index, chunk));
	}

	/* The control starts it, clearing the last status and keeping the power request. */
	control = XE_AUX_BUSY |
		XE_AUX_DONE |
		XE_AUX_TIMEOUT |
		XE_AUX_TIMEOUT_MAX |
		XE_AUX_RECEIVE_ERROR |
		((length << XE_AUX_SIZE_SHIFT) & XE_AUX_SIZE_MASK) |
		XE_AUX_FAST_SYNC |
		XE_AUX_SYNC |
		XE_AUX_POWER_REQUEST;
	drv_xe_de_write(aux->de, aux->control, control);

	/* Waits until the channel is no longer busy. */
	deadline = clock_ticks() + kern_ms_to_ticks(XE_AUX_BUSY_MS);
	for (;;) {
		/* Done once the channel is not busy. */
		status = drv_xe_de_read(aux->de, aux->control);
		if ((status & XE_AUX_BUSY) == 0U)
			break;

		/* The time ran out. */
		now = clock_ticks();
		if (now >= deadline)
			return ETIMEDOUT;

		/* Sleeps a millisecond before looking again. */
		sched_sleep(now + kern_ms_to_ticks(1U));
	}

	/* The status is cleared for the next message. */
	drv_xe_de_write(aux->de, aux->control, (status & ~XE_AUX_BUSY) | XE_AUX_DONE | XE_AUX_TIMEOUT | XE_AUX_RECEIVE_ERROR | XE_AUX_POWER_REQUEST);

	/* No answer, or a damaged one. */
	if ((status & XE_AUX_TIMEOUT) != 0U)
		return ETIMEDOUT;
	if ((status & XE_AUX_RECEIVE_ERROR) != 0U)
		return EIO;

	/* The reply's bytes out of the data registers. */
	*reply_length = (status & XE_AUX_SIZE_MASK) >> XE_AUX_SIZE_SHIFT;
	if (*reply_length == 0U || *reply_length > XE_AUX_DATA_REGISTERS * 4U)
		return EIO;
	for (index = 0U; index < *reply_length; index += 4U) {
		chunk = *reply_length - index;
		if (chunk > 4U)
			chunk = 4U;
		drv_xe_aux_unpack(drv_xe_de_read(aux->de, aux->control + XE_AUX_DATA + index), reply + index, chunk);
	}

	/* Succeeded: the reply. */
	return 0;
}

/* Waits a millisecond before a request is tried again. */
static void
xe_aux_pause(void)
{
	/* The scheduler's millisecond. */
	sched_sleep(clock_ticks() + kern_ms_to_ticks(1U));
}
