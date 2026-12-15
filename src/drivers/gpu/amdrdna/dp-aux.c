/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AUX channel's engine: what a DisplayPort source sends to its
 * receiver over the one-wire AUX channel.
 *
 * A request is a header and, for a write, its bytes; the engine sends it,
 * waits for the reply and reads it back.  On top of that single request
 * sit the retries the standard asks for (a receiver that defers, a reply
 * that never comes, one that is garbled), the native reads and writes of
 * the receiver's DPCD, and the display's EDID read through the receiver's
 * I2C bridge (a read of an EDID block is a series of requests that keep the
 * bridge's bus held until a last, empty request lets it go).
 *
 * The registers are reached through a port, so the kernel's display
 * registers and a host test's model of a sink run the same code.  A caller
 * holds the display's AUX lock over each public call.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-hw.h"

/*
 * The AUX channel's control word: enable (bit 0), reset (bit 4) and its
 * done flag (bit 5), the low-speed read enable (bit 8) and the hot-plug
 * line the channel watches (bits 22:20).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DP_AUX0_AUX_CONTROL__AUX_EN_MASK, AUX_RESET_MASK, AUX_RESET_DONE_MASK,
 * AUX_LS_READ_EN_MASK, AUX_HPD_SEL_MASK).
 */
#define AUX_CONTROL_ENABLE		0x00000001U
#define AUX_CONTROL_RESET		0x00000010U
#define AUX_CONTROL_RESET_DONE		0x00000020U
#define AUX_CONTROL_LOW_SPEED_READ	0x00000100U
#define AUX_CONTROL_HOTPLUG_SHIFT	20U
#define AUX_CONTROL_HOTPLUG_FIELD	0x00700000U

/*
 * The request control word: go (bit 0), the delay before the reply is
 * expected (bits 7:4) and the number of bytes to send (bits 20:16).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DP_AUX0_AUX_SW_CONTROL__AUX_SW_GO_MASK, AUX_SW_START_DELAY_MASK,
 * AUX_SW_WR_BYTES_MASK).
 */
#define AUX_REQUEST_GO			0x00000001U
#define AUX_REQUEST_DELAY_FIELD		0x000000f0U
#define AUX_REQUEST_BYTES_SHIFT		16U
#define AUX_REQUEST_BYTES_FIELD		0x001f0000U

/*
 * The arbitration word: who may use the channel's registers (bits 3:2; 1 is
 * software, 2 is the display micro-controller), the request for them (bit
 * 16) and the notice that software is done with them (bit 17).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DP_AUX0_AUX_ARB_CONTROL__AUX_REG_RW_CNTL_STATUS_MASK,
 * AUX_SW_USE_AUX_REG_REQ_MASK, AUX_SW_DONE_USING_AUX_REG_MASK) and
 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c (SW_CAN_ACCESS_AUX,
 * DMCU_CAN_ACCESS_AUX).
 */
#define AUX_ARBITRATION_OWNER_SHIFT	2U
#define AUX_ARBITRATION_OWNER_FIELD	0x3U
#define AUX_ARBITRATION_SOFTWARE	1U
#define AUX_ARBITRATION_MICROCONTROLLER	2U
#define AUX_ARBITRATION_REQUEST		0x00010000U
#define AUX_ARBITRATION_DONE		0x00020000U

/*
 * The interrupt control word's acknowledgement of a finished request (bit
 * 1).
 *
 * Value referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DP_AUX0_AUX_INTERRUPT_CONTROL__AUX_SW_DONE_ACK_MASK).
 */
#define AUX_INTERRUPT_DONE_ACK		0x00000002U

/*
 * The status word: the request is done (bit 0), the receive timeouts (bits
 * 6:4 and bit 7), the hot-plug line dropped (bit 9), the receive errors
 * (bit 14, and bits 20, 22 and 23) and the number of reply bytes (bits
 * 28:24), the status byte included.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DP_AUX0_AUX_SW_STATUS__AUX_SW_DONE_MASK, AUX_SW_RX_TIMEOUT_STATE_MASK,
 * AUX_SW_RX_TIMEOUT_MASK, AUX_SW_HPD_DISCON_MASK,
 * AUX_SW_RX_INVALID_STOP_MASK, AUX_SW_RX_RECV_NO_DET_MASK,
 * AUX_SW_RX_RECV_INVALID_H_MASK, AUX_SW_RX_RECV_INVALID_L_MASK,
 * AUX_SW_REPLY_BYTE_COUNT_MASK).
 */
#define AUX_STATUS_DONE			0x00000001U
#define AUX_STATUS_TIMEOUT		0x000000f0U
#define AUX_STATUS_DISCONNECTED		0x00000200U
#define AUX_STATUS_BAD_REPLY		0x00d04000U
#define AUX_STATUS_REPLY_SHIFT		24U
#define AUX_STATUS_REPLY_FIELD		0x1fU

/*
 * The data word: a read (bit 0), the byte (bits 15:8), the index (bits
 * 20:16) and, on the write that sets the index, the switch that keeps the
 * index from stepping (bit 31).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DP_AUX0_AUX_SW_DATA__AUX_SW_DATA_RW_MASK, AUX_SW_DATA_MASK,
 * AUX_SW_INDEX_MASK, AUX_SW_AUTOINCREMENT_DISABLE_MASK).
 */
#define AUX_DATA_READ			0x00000001U
#define AUX_DATA_SHIFT			8U
#define AUX_DATA_FIELD			0x0000ff00U
#define AUX_DATA_NO_STEP		0x80000000U

/*
 * The AUX pad's mode: bit 16 of a line's pad word makes the pad carry AUX
 * rather than I2C.
 *
 * Value referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (DC_GPIO_DDC1_MASK__AUX_PAD1_MODE_MASK).
 */
#define AUX_PAD_MODE			0x00010000U

/*
 * How long each wait of a request is: the engine's reset is polled in steps
 * of 1 us for 11 us, and a request's done flag in steps of 10 us for 3 ms
 * (a little over the 2.4 ms the Linux driver allows for a reply).
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c (acquire_engine,
 * submit_channel_request, get_channel_status: the reset's and the
 * request's polls) and dce_aux.h (the 6 x 400 us reply wait).
 */
#define AUX_RESET_STEPS			11U
#define AUX_RESET_STEP_US		1U
#define AUX_WAIT_STEPS			300U
#define AUX_WAIT_STEP_US		10U

/*
 * How many times a request is repeated before the transfer gives up: a
 * receiver that defers is asked 32 times (after 500 us, native or I2C), a
 * reply that never comes 3 times (more after a defer, see the transfer),
 * an engine that does not finish 3 times, and a garbled reply 2 times.
 *
 * Values referenced: Linux v7.2 drivers/gpu/drm/display/drm_dp_helper.c
 * (AUX_RETRY_INTERVAL and the 32 tries of a native request) and
 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c (AUX_MAX_TIMEOUT_RETRIES,
 * AUX_MAX_INVALID_REPLY_RETRIES).
 */
#define AUX_DEFER_TRIES			32U
#define AUX_I2C_DEFER_TRIES		32U
#define AUX_TIMEOUT_TRIES		3U
#define AUX_INVALID_TRIES		2U
#define AUX_DEFER_WAIT_US		500U
#define AUX_I2C_DEFER_WAIT_US		500U

/*
 * How many short replies one read or EDID block puts up with: a receiver
 * that answers fewer bytes than asked has the rest asked again, a bounded
 * number of times.
 */
#define AUX_SHORT_TRIES			16U

/*
 * The I2C addresses an EDID read uses: the EDID's own (0x50) and the
 * segment pointer (0x30) that selects which 256 bytes of a long EDID the
 * address answers with, and the sizes of the EDID's blocks.
 *
 * Values referenced: VESA Enhanced Display Data Channel Standard (E-DDC)
 * Version 1.2, section 2.2 (the EDID's address 0x50, the segment pointer
 * 0x30, 128-byte blocks, two to a segment).
 */
#define AUX_EDID_ADDRESS		0x50U
#define AUX_EDID_SEGMENT_ADDRESS	0x30U
#define AUX_EDID_BLOCK_BYTES		128U
#define AUX_EDID_SEGMENT_BLOCKS		2U
#define AUX_EDID_BLOCKS_MAX		256U

/*
 * One request: its command, the address it is for, how many bytes it reads
 * or writes, whether it writes, and the bytes of a write.
 */
struct aux_message {
	unsigned command;
	uint32_t address;
	unsigned length;
	bool write;
	const uint8_t *data;
};

/*
 * The reply to one request: its first byte (whose high nibble is the
 * answer), the bytes after it and how many they are.
 */
struct aux_reply {
	uint8_t first;
	uint8_t data[AMDRDNA_AUX_REQUEST_BYTES];
	unsigned count;
};

/*
 * How a single request ended, before the retries judge it.  TIMEOUT is a
 * receiver that did not answer (the engine finished); STALLED is an engine
 * that never finished.
 */
enum aux_outcome {
	AUX_OUTCOME_DONE,
	AUX_OUTCOME_BUSY,
	AUX_OUTCOME_DISCONNECTED,
	AUX_OUTCOME_TIMEOUT,
	AUX_OUTCOME_STALLED,
	AUX_OUTCOME_INVALID
};

static int aux_take(struct amdrdna_aux_port *port, uint32_t *saved_pad, bool *pad_changed);
static void aux_give_back(struct amdrdna_aux_port *port, uint32_t saved_pad, bool pad_changed);
static enum aux_outcome aux_transaction(struct amdrdna_aux_port *port, const struct aux_message *request, struct aux_reply *reply);
static int aux_transfer(struct amdrdna_aux_port *port, const struct aux_message *request, struct aux_reply *reply, struct amdrdna_aux_counts *counts, bool *disconnected);
static int aux_edid_stop(struct amdrdna_aux_port *port, struct amdrdna_aux_counts *counts);
static void aux_count_clear(struct amdrdna_aux_counts *counts);
static uint32_t aux_read(struct amdrdna_aux_port *port, enum amdrdna_dcn_register which, unsigned instance);
static void aux_write(struct amdrdna_aux_port *port, enum amdrdna_dcn_register which, unsigned instance, uint32_t value);

/*
 * Reads bytes of the receiver's DPCD with native AUX reads.
 *
 * Any count is split into requests of 16 bytes.  A receiver that answers
 * fewer bytes than asked has the rest asked again.  Gives 0; EBUSY when
 * the display micro-controller has the channel; ENXIO when the receiver is
 * unplugged or refuses; ETIMEDOUT when no reply ever came; EIO when the
 * replies were garbled; EINVAL for a read that makes no sense.
 */
int
amdrdna_aux_native_read(
	struct amdrdna_aux_port *port,
	uint32_t address,
	uint8_t *bytes,
	unsigned count,
	struct amdrdna_aux_counts *counts)
{
	struct aux_message request;
	struct aux_reply reply;
	unsigned done;
	unsigned want;
	unsigned shorts;
	unsigned index;
	int error;

	/* Refuses a read with nowhere to put it, or without a channel. */
	if (port == NULL || bytes == NULL || count == 0U)
		return EINVAL;

	/* Starts the counts afresh. */
	aux_count_clear(counts);

	/* Reads in requests of at most 16 bytes, asking again for what a short reply left. */
	done = 0U;
	shorts = 0U;
	while (done < count) {
		want = count - done;
		if (want > AMDRDNA_AUX_REQUEST_BYTES)
			want = AMDRDNA_AUX_REQUEST_BYTES;

		/* Sends one native read request. */
		request.command = AMDRDNA_AUX_NATIVE_READ;
		request.address = address + done;
		request.length = want;
		request.write = false;
		request.data = NULL;
		error = aux_transfer(port, &request, &reply, counts, NULL);
		if (error != 0)
			return error;

		/* Keeps the bytes the reply carried. */
		for (index = 0U; index < reply.count && index < want; index++)
			bytes[done + index] = reply.data[index];

		/* Notes a reply shorter than asked, and gives up when the receiver keeps answering short. */
		if (reply.count < want) {
			shorts++;
			if (counts != NULL)
				counts->short_replies++;
			if (shorts > AUX_SHORT_TRIES)
				return EIO;
		}

		/* Moves on by the bytes the reply carried. */
		done += reply.count;
	}

	/* Succeeded: every byte is read. */
	return 0;
}

/*
 * Writes bytes of the receiver's DPCD with native AUX writes.
 *
 * Any count is split into requests of 16 bytes.  Gives the errors of
 * amdrdna_aux_native_read().
 */
int
amdrdna_aux_native_write(
	struct amdrdna_aux_port *port,
	uint32_t address,
	const uint8_t *bytes,
	unsigned count,
	struct amdrdna_aux_counts *counts)
{
	struct aux_message request;
	struct aux_reply reply;
	unsigned done;
	unsigned want;
	unsigned written;
	unsigned shorts;
	int error;

	/* Refuses a write without bytes, or without a channel. */
	if (port == NULL || bytes == NULL || count == 0U)
		return EINVAL;

	/* Starts the counts afresh. */
	aux_count_clear(counts);

	/* Writes in requests of at most 16 bytes. */
	done = 0U;
	shorts = 0U;
	while (done < count) {
		want = count - done;
		if (want > AMDRDNA_AUX_REQUEST_BYTES)
			want = AMDRDNA_AUX_REQUEST_BYTES;

		/* Sends one native write request. */
		request.command = AMDRDNA_AUX_NATIVE_WRITE;
		request.address = address + done;
		request.length = want;
		request.write = true;
		request.data = bytes + done;
		error = aux_transfer(port, &request, &reply, counts, NULL);
		if (error != 0)
			return error;

		/* A reply that names how many bytes it took; no count means all of them. */
		written = want;
		if (reply.count >= 1U)
			written = reply.data[0];

		/* A receiver that took fewer bytes than sent has the rest sent again, a bounded number of times. */
		if (written < want) {
			shorts++;
			if (counts != NULL)
				counts->short_replies++;
			if (shorts > AUX_SHORT_TRIES)
				return EIO;
		}

		/* Moves on by the bytes the receiver took. */
		done += written;
	}

	/* Succeeded: every byte is written. */
	return 0;
}

/*
 * Reads one 128-byte EDID block through the receiver's I2C bridge.
 *
 * Block numbers count from 0; two blocks make a segment, which is chosen
 * with the segment pointer before the block's offset is written.  The
 * bridge's bus is held (the middle-of-transaction flag) from the first
 * request to the last read, and a final empty read lets it go, also when a
 * request failed.  Gives 0; ENXIO when the bridge or the display does not
 * answer; the other errors of amdrdna_aux_native_read().
 */
int
amdrdna_aux_edid_read(
	struct amdrdna_aux_port *port,
	unsigned block,
	uint8_t *bytes,
	struct amdrdna_aux_counts *counts)
{
	struct aux_message request;
	struct aux_reply reply;
	uint8_t segment;
	uint8_t offset;
	unsigned done;
	unsigned want;
	unsigned shorts;
	unsigned index;
	int error;
	int stop_error;

	/* Refuses a read with nowhere to put it, or a block no segment pointer can name. */
	if (port == NULL || bytes == NULL || block >= AUX_EDID_BLOCKS_MAX)
		return EINVAL;

	/* Starts the counts afresh. */
	aux_count_clear(counts);

	/* The segment of the block, and where in the segment its bytes start. */
	segment = (uint8_t)(block / AUX_EDID_SEGMENT_BLOCKS);
	offset = (uint8_t)((block % AUX_EDID_SEGMENT_BLOCKS) * AUX_EDID_BLOCK_BYTES);
	error = 0;

	/* Chooses a segment other than the first with the segment pointer. */
	if (segment != 0U) {
		request.command = AMDRDNA_AUX_I2C_WRITE | AMDRDNA_AUX_I2C_MOT;
		request.address = AUX_EDID_SEGMENT_ADDRESS;
		request.length = 1U;
		request.write = true;
		request.data = &segment;
		error = aux_transfer(port, &request, &reply, counts, NULL);
	}

	/* Writes the offset the read starts at, keeping the bus held. */
	if (error == 0) {
		request.command = AMDRDNA_AUX_I2C_WRITE | AMDRDNA_AUX_I2C_MOT;
		request.address = AUX_EDID_ADDRESS;
		request.length = 1U;
		request.write = true;
		request.data = &offset;
		error = aux_transfer(port, &request, &reply, counts, NULL);
	}

	/* Reads the block in eight requests of 16 bytes, asking again for what a short reply left. */
	done = 0U;
	shorts = 0U;
	while (error == 0 && done < AUX_EDID_BLOCK_BYTES) {
		want = AUX_EDID_BLOCK_BYTES - done;
		if (want > AMDRDNA_AUX_REQUEST_BYTES)
			want = AMDRDNA_AUX_REQUEST_BYTES;

		/* Sends one read that keeps the bus held. */
		request.command = AMDRDNA_AUX_I2C_READ | AMDRDNA_AUX_I2C_MOT;
		request.address = AUX_EDID_ADDRESS;
		request.length = want;
		request.write = false;
		request.data = NULL;
		error = aux_transfer(port, &request, &reply, counts, NULL);
		if (error != 0)
			break;

		/* Keeps the bytes the reply carried. */
		for (index = 0U; index < reply.count && index < want; index++)
			bytes[done + index] = reply.data[index];

		/* Notes a reply shorter than asked, and gives up when the receiver keeps answering short. */
		if (reply.count < want) {
			shorts++;
			if (counts != NULL)
				counts->short_replies++;
			if (shorts > AUX_SHORT_TRIES)
				error = EIO;
		}

		/* Moves on by the bytes the reply carried. */
		done += reply.count;
	}

	/* Lets the bridge's bus go, whether the block was read or not. */
	stop_error = aux_edid_stop(port, counts);

	/* Reports the failure of the read, which is the better explanation. */
	if (error != 0)
		return error;

	/* A stop that found the display unplugged says so, though the block was read. */
	if (stop_error != 0)
		return stop_error;

	/* Succeeded: the block is read. */
	return 0;
}

/*
 * Takes the channel for one request: the micro-controller must not have
 * it; the channel is enabled (and reset, when it was off) and set to watch
 * the output's hot-plug line (a channel already on is only pointed at it); the pad is put in AUX mode (its word kept);
 * and software's use of the registers is requested and must be granted.
 *
 * Gives 0, or EBUSY when the channel is not the driver's to use (the pad is
 * given back then).
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c (acquire_engine),
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (dcn10_aux_initialize: the hot-plug line the channel watches) and
 * drivers/gpu/drm/amd/display/dc/gpio/hw_ddc.c (set_config: the AUX pad
 * mode).
 */
static int
aux_take(
	struct amdrdna_aux_port *port,
	uint32_t *saved_pad,
	bool *pad_changed)
{
	uint32_t arbitration;
	uint32_t control;
	uint32_t pad;
	uint32_t owner;
	unsigned step;

	/* Leaves a channel the display micro-controller is using. */
	*pad_changed = false;
	arbitration = aux_read(port, AMDRDNA_DCN_AUX_ARBITRATION, port->channel);
	owner = (arbitration >> AUX_ARBITRATION_OWNER_SHIFT) & AUX_ARBITRATION_OWNER_FIELD;
	if (owner == AUX_ARBITRATION_MICROCONTROLLER)
		return EBUSY;

	/* Enables a channel that is off, resetting it and pointing it at the output's hot-plug line. */
	control = aux_read(port, AMDRDNA_DCN_AUX_CONTROL, port->channel);
	if ((control & AUX_CONTROL_ENABLE) == 0U) {
		control |= AUX_CONTROL_ENABLE | AUX_CONTROL_RESET;
		control &= ~(AUX_CONTROL_HOTPLUG_FIELD | AUX_CONTROL_LOW_SPEED_READ);
		control |= (port->hotplug << AUX_CONTROL_HOTPLUG_SHIFT) & AUX_CONTROL_HOTPLUG_FIELD;
		aux_write(port, AMDRDNA_DCN_AUX_CONTROL, port->channel, control);

		/* Waits for the reset to take. */
		for (step = 0U; step < AUX_RESET_STEPS; step++) {
			control = aux_read(port, AMDRDNA_DCN_AUX_CONTROL, port->channel);
			if ((control & AUX_CONTROL_RESET_DONE) != 0U)
				break;
			port->wait(port->owner, AUX_RESET_STEP_US);
		}

		/* Lets the reset go, and waits for that. */
		control = aux_read(port, AMDRDNA_DCN_AUX_CONTROL, port->channel);
		control &= ~AUX_CONTROL_RESET;
		aux_write(port, AMDRDNA_DCN_AUX_CONTROL, port->channel, control);
		for (step = 0U; step < AUX_RESET_STEPS; step++) {
			control = aux_read(port, AMDRDNA_DCN_AUX_CONTROL, port->channel);
			if ((control & AUX_CONTROL_RESET_DONE) == 0U)
				break;
			port->wait(port->owner, AUX_RESET_STEP_US);
		}
	} else if (((control & AUX_CONTROL_HOTPLUG_FIELD) >> AUX_CONTROL_HOTPLUG_SHIFT) != port->hotplug) {
		/* A channel that is on but watches another output's hot-plug line is pointed at this one's (no reset). */
		control &= ~AUX_CONTROL_HOTPLUG_FIELD;
		control |= (port->hotplug << AUX_CONTROL_HOTPLUG_SHIFT) & AUX_CONTROL_HOTPLUG_FIELD;
		aux_write(port, AMDRDNA_DCN_AUX_CONTROL, port->channel, control);
	}

	/* Puts the pad in AUX mode, keeping its word to put back. */
	pad = aux_read(port, AMDRDNA_DCN_DDC_PAD_MASK, port->pad_line);
	*saved_pad = pad;
	if ((pad & AUX_PAD_MODE) == 0U) {
		aux_write(port, AMDRDNA_DCN_DDC_PAD_MASK, port->pad_line, pad | AUX_PAD_MODE);
		*pad_changed = true;
	}

	/* Asks for software's use of the registers, and takes it only when it is granted. */
	arbitration = aux_read(port, AMDRDNA_DCN_AUX_ARBITRATION, port->channel);
	aux_write(port, AMDRDNA_DCN_AUX_ARBITRATION, port->channel, arbitration | AUX_ARBITRATION_REQUEST);
	arbitration = aux_read(port, AMDRDNA_DCN_AUX_ARBITRATION, port->channel);
	owner = (arbitration >> AUX_ARBITRATION_OWNER_SHIFT) & AUX_ARBITRATION_OWNER_FIELD;
	if (owner != AUX_ARBITRATION_SOFTWARE) {
		aux_give_back(port, *saved_pad, *pad_changed);
		return EBUSY;
	}

	/* Succeeded: the channel is the driver's for one request. */
	return 0;
}

/*
 * Gives the channel back after one request: software's use of the
 * registers is withdrawn and the pad's word is put back when it was
 * changed.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c (release_engine).
 */
static void
aux_give_back(
	struct amdrdna_aux_port *port,
	uint32_t saved_pad,
	bool pad_changed)
{
	uint32_t arbitration;

	/* Withdraws the request and says software is done with the registers. */
	arbitration = aux_read(port, AMDRDNA_DCN_AUX_ARBITRATION, port->channel);
	arbitration &= ~AUX_ARBITRATION_REQUEST;
	arbitration |= AUX_ARBITRATION_DONE;
	aux_write(port, AMDRDNA_DCN_AUX_ARBITRATION, port->channel, arbitration);

	/* Puts back the pad's mode when this request changed it. */
	if (pad_changed)
		aux_write(port, AMDRDNA_DCN_DDC_PAD_MASK, port->pad_line, saved_pad);
}

/*
 * Sends one request and reads its reply.
 *
 * The channel is taken for the request and given back; the request's
 * header (and bytes, for a write) are written to the channel's buffer,
 * the send is started, and the engine's status is waited for.  A reply
 * that arrived is read into the reply.  Gives how the request ended; the
 * answer the reply carries is for the caller to judge.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c (submit_channel_request,
 * get_channel_status, read_channel_reply).
 */
static enum aux_outcome
aux_transaction(
	struct amdrdna_aux_port *port,
	const struct aux_message *request,
	struct aux_reply *reply)
{
	uint8_t header[AMDRDNA_AUX_HEADER_BYTES];
	unsigned header_bytes;
	unsigned send_bytes;
	unsigned step;
	unsigned index;
	unsigned reply_bytes;
	uint32_t saved_pad;
	uint32_t word;
	uint32_t status;
	bool pad_changed;
	enum aux_outcome outcome;
	int error;

	/* Builds the header the request is sent with. */
	header_bytes = amdrdna_aux_header(request->command, request->address, request->length, header);
	if (header_bytes == 0U)
		return AUX_OUTCOME_INVALID;

	/* Takes the channel; a channel someone else uses cannot carry this request. */
	error = aux_take(port, &saved_pad, &pad_changed);
	if (error != 0)
		return AUX_OUTCOME_BUSY;

	/* Acknowledges the last request's done flag and waits for it to clear. */
	word = aux_read(port, AMDRDNA_DCN_AUX_INTERRUPT_CONTROL, port->channel);
	aux_write(port, AMDRDNA_DCN_AUX_INTERRUPT_CONTROL, port->channel, word | AUX_INTERRUPT_DONE_ACK);
	for (step = 0U; step < AUX_WAIT_STEPS; step++) {
		status = aux_read(port, AMDRDNA_DCN_AUX_SEND_STATUS, port->channel);
		if ((status & AUX_STATUS_DONE) == 0U)
			break;
		port->wait(port->owner, AUX_WAIT_STEP_US);
	}

	/* Tells the engine how many bytes to send: the header, and a write's bytes. */
	send_bytes = header_bytes;
	if (request->write)
		send_bytes += request->length;
	word = aux_read(port, AMDRDNA_DCN_AUX_SEND_CONTROL, port->channel);
	word &= ~(AUX_REQUEST_DELAY_FIELD | AUX_REQUEST_BYTES_FIELD);
	word |= (send_bytes << AUX_REQUEST_BYTES_SHIFT) & AUX_REQUEST_BYTES_FIELD;
	aux_write(port, AMDRDNA_DCN_AUX_SEND_CONTROL, port->channel, word);

	/* Writes the header from the buffer's first byte, which also stops the index from stepping. */
	aux_write(port, AMDRDNA_DCN_AUX_SEND_DATA, port->channel,
		  AUX_DATA_NO_STEP | ((uint32_t)header[0] << AUX_DATA_SHIFT));
	for (index = 1U; index < header_bytes; index++) {
		aux_write(port, AMDRDNA_DCN_AUX_SEND_DATA, port->channel, (uint32_t)header[index] << AUX_DATA_SHIFT);
	}

	/* Writes the bytes of a write request after the header. */
	if (request->write) {
		for (index = 0U; index < request->length; index++) {
			aux_write(port, AMDRDNA_DCN_AUX_SEND_DATA, port->channel,
				  (uint32_t)request->data[index] << AUX_DATA_SHIFT);
		}
	}

	/* Starts the send. */
	word = aux_read(port, AMDRDNA_DCN_AUX_SEND_CONTROL, port->channel);
	aux_write(port, AMDRDNA_DCN_AUX_SEND_CONTROL, port->channel, word | AUX_REQUEST_GO);

	/* Waits for the engine to finish the request and its reply. */
	status = 0U;
	for (step = 0U; step < AUX_WAIT_STEPS; step++) {
		status = aux_read(port, AMDRDNA_DCN_AUX_SEND_STATUS, port->channel);
		if ((status & AUX_STATUS_DONE) != 0U)
			break;
		port->wait(port->owner, AUX_WAIT_STEP_US);
	}

	/* Judges how the request ended: an unplugged display, no reply, a garbled one, or a reply. */
	reply->first = 0U;
	reply->count = 0U;
	reply_bytes = (status >> AUX_STATUS_REPLY_SHIFT) & AUX_STATUS_REPLY_FIELD;
	if ((status & AUX_STATUS_DISCONNECTED) != 0U) {
		outcome = AUX_OUTCOME_DISCONNECTED;
	} else if ((status & AUX_STATUS_DONE) == 0U) {
		outcome = AUX_OUTCOME_STALLED;
	} else if ((status & AUX_STATUS_TIMEOUT) != 0U) {
		outcome = AUX_OUTCOME_TIMEOUT;
	} else if ((status & AUX_STATUS_BAD_REPLY) != 0U) {
		outcome = AUX_OUTCOME_INVALID;
	} else if (reply_bytes == 0U) {
		outcome = AUX_OUTCOME_INVALID;
	} else if (reply_bytes - 1U > AMDRDNA_AUX_REQUEST_BYTES) {
		outcome = AUX_OUTCOME_INVALID;
	} else {
		outcome = AUX_OUTCOME_DONE;
	}

	/* Reads a reply that arrived: its first byte (the answer), then the bytes after it. */
	if (outcome == AUX_OUTCOME_DONE) {
		reply->count = reply_bytes - 1U;
		aux_write(port, AMDRDNA_DCN_AUX_SEND_DATA, port->channel, AUX_DATA_NO_STEP | AUX_DATA_READ);
		word = aux_read(port, AMDRDNA_DCN_AUX_SEND_DATA, port->channel);
		reply->first = (uint8_t)((word & AUX_DATA_FIELD) >> AUX_DATA_SHIFT);
		for (index = 0U; index < reply->count; index++) {
			word = aux_read(port, AMDRDNA_DCN_AUX_SEND_DATA, port->channel);
			reply->data[index] = (uint8_t)((word & AUX_DATA_FIELD) >> AUX_DATA_SHIFT);
		}
	}

	/* Gives the channel back. */
	aux_give_back(port, saved_pad, pad_changed);

	/* How the request ended. */
	return outcome;
}

/*
 * Sends one request, repeating it as the standard asks, and gives the
 * reply of the one that was answered.
 *
 * A receiver that defers is asked again after a wait (500 us, native or
 * I2C) up to 32 times; a request the receiver does not answer is repeated
 * up to 3 times, or, once the receiver has deferred, counted as one more
 * defer of the last kind; an engine that does not finish is repeated up
 * to 3 times; a garbled reply up to 2; a refusal and an unplugged display
 * end it at once.  Gives 0 when the reply acknowledges; ENXIO when the
 * display is unplugged or the receiver refuses (disconnected, when not
 * NULL, says which); EBUSY when the channel is not the driver's; ETIMEDOUT
 * when the receiver kept deferring or kept not answering; EIO when the
 * replies were garbled.
 *
 * At most about 32 defers of 2 to 4 ms each, or 3 stalls of about 0.3 s,
 * pass with the channel's lock held; the caller may sleep.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c
 * (dce_aux_transfer_with_retries: the retry counts and what each reply
 * kind does).
 */
static int
aux_transfer(
	struct amdrdna_aux_port *port,
	const struct aux_message *request,
	struct aux_reply *reply,
	struct amdrdna_aux_counts *counts,
	bool *disconnected)
{
	enum aux_outcome outcome;
	enum amdrdna_aux_reply kind;
	unsigned defers;
	unsigned i2c_defers;
	unsigned timeouts;
	unsigned invalid;
	unsigned last_defer;

	/* Repeats the request until it has an answer or a repeat count runs out. */
	defers = 0U;
	i2c_defers = 0U;
	timeouts = 0U;
	invalid = 0U;
	last_defer = 0U;
	while (true) {
		outcome = aux_transaction(port, request, reply);

		/* A channel in the micro-controller's hands is not retried. */
		if (outcome == AUX_OUTCOME_BUSY)
			return EBUSY;

		/* An unplugged display is not retried either. */
		if (outcome == AUX_OUTCOME_DISCONNECTED) {
			if (disconnected != NULL)
				*disconnected = true;
			return ENXIO;
		}

		/* An engine that did not finish: repeats the request up to the limit. */
		if (outcome == AUX_OUTCOME_STALLED) {
			timeouts++;
			if (counts != NULL)
				counts->timeouts++;
			if (timeouts >= AUX_TIMEOUT_TRIES)
				return ETIMEDOUT;
			continue;
		}

		/*
		 * No answer from the receiver.  Before any defer the request is
		 * repeated up to the limit.
		 *
		 * Procedure referenced: Linux v7.2
		 * drivers/gpu/drm/amd/display/dc/dce/dce_aux.c
		 * (dce_aux_transfer_with_retries: a timeout after a native or an
		 * I2C-over-AUX defer counts as a defer).  The driver also counts a
		 * timeout after an I2C defer that way, bounds every defer by the 32
		 * tries of drm_dp_helper.c, and never counts an engine that did not
		 * finish (no done bit) as a defer.
		 */
		if (outcome == AUX_OUTCOME_TIMEOUT) {
			if (counts != NULL)
				counts->timeouts++;
			if (last_defer == 0U) {
				timeouts++;
				if (timeouts >= AUX_TIMEOUT_TRIES)
					return ETIMEDOUT;
				continue;
			}
			if (last_defer == 1U) {
				defers++;
				if (defers >= AUX_DEFER_TRIES)
					return ETIMEDOUT;
				port->wait(port->owner, AUX_DEFER_WAIT_US);
			} else {
				i2c_defers++;
				if (i2c_defers >= AUX_I2C_DEFER_TRIES)
					return ETIMEDOUT;
				port->wait(port->owner, AUX_I2C_DEFER_WAIT_US);
			}
			continue;
		}

		/* A garbled reply: repeats the request up to the limit. */
		if (outcome == AUX_OUTCOME_INVALID) {
			invalid++;
			if (counts != NULL)
				counts->invalid++;
			if (invalid >= AUX_INVALID_TRIES)
				return EIO;
			continue;
		}

		/* A reply: what it says decides what happens next. */
		kind = amdrdna_aux_reply_kind(reply->first);
		if (kind == AMDRDNA_AUX_REPLY_ACK)
			return 0;
		if (kind == AMDRDNA_AUX_REPLY_NACK || kind == AMDRDNA_AUX_REPLY_I2C_NACK)
			return ENXIO;
		if (kind == AMDRDNA_AUX_REPLY_DEFER) {
			defers++;
			if (counts != NULL)
				counts->defers++;
			last_defer = 1U;
			if (defers >= AUX_DEFER_TRIES)
				return ETIMEDOUT;
			port->wait(port->owner, AUX_DEFER_WAIT_US);
			continue;
		}

		/* An I2C bridge that defers is asked again after a wait, up to its limit. */
		if (kind == AMDRDNA_AUX_REPLY_I2C_DEFER) {
			i2c_defers++;
			last_defer = 2U;
			if (counts != NULL)
				counts->i2c_defers++;
			if (i2c_defers >= AUX_I2C_DEFER_TRIES)
				return ETIMEDOUT;
			port->wait(port->owner, AUX_I2C_DEFER_WAIT_US);
			continue;
		}

		/* An answer the standard does not define is a garbled reply. */
		invalid++;
		if (counts != NULL)
			counts->invalid++;
		if (invalid >= AUX_INVALID_TRIES)
			return EIO;
	}
}

/*
 * Sends the empty read that lets the receiver's I2C bridge release its
 * bus after an EDID read.
 *
 * The request is the three-byte header of an I2C read of length 0 without
 * the middle-of-transaction flag.  Its reply is of no use; only an
 * unplugged display matters (ENXIO), which is told apart from a refusal by
 * the engine's own report.
 */
static int
aux_edid_stop(
	struct amdrdna_aux_port *port,
	struct amdrdna_aux_counts *counts)
{
	struct aux_message request;
	struct aux_reply reply;
	bool disconnected;
	int error;

	/* The stop: an I2C read of no bytes, which ends the bridge's transaction. */
	request.command = AMDRDNA_AUX_I2C_READ;
	request.address = AUX_EDID_ADDRESS;
	request.length = 0U;
	request.write = false;
	request.data = NULL;
	disconnected = false;
	error = aux_transfer(port, &request, &reply, counts, &disconnected);

	/* Only an unplugged display is told; any other answer to the stop is of no use. */
	if (error == ENXIO && disconnected)
		return ENXIO;

	/* Succeeded: the stop was sent, whatever the reply was. */
	return 0;
}

/* Sets the counts to zero. */
static void
aux_count_clear(
	struct amdrdna_aux_counts *counts)
{
	/* A caller that does not want the counts passes none. */
	if (counts == NULL)
		return;

	/* Every count starts at zero. */
	counts->defers = 0U;
	counts->i2c_defers = 0U;
	counts->timeouts = 0U;
	counts->invalid = 0U;
	counts->short_replies = 0U;
}

/* Reads one of the channel's registers through the port. */
static uint32_t
aux_read(
	struct amdrdna_aux_port *port,
	enum amdrdna_dcn_register which,
	unsigned instance)
{
	uint32_t value;

	/* The port's read. */
	value = port->read(port->owner, which, instance);

	/* The register's value. */
	return value;
}

/* Writes one of the channel's registers through the port. */
static void
aux_write(
	struct amdrdna_aux_port *port,
	enum amdrdna_dcn_register which,
	unsigned instance,
	uint32_t value)
{
	/* The port's write. */
	port->write(port->owner, which, instance, value);
}
