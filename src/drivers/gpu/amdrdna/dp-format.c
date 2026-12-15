/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plain functions of a DisplayPort output: how the display engine's
 * encoder mode reads, what a receiver's capabilities say, which link a mode
 * needs and what to try when a link does not train, and the words of a
 * stream's description.
 *
 * Nothing here touches the hardware: every function takes the values the
 * caller read and gives back a decision or a word to write, so the same code
 * runs in the kernel and in the host tests.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <uapi/amdrdna.h>
#include <uapi/errno.h>

#include "drivers/gpu/amdrdna/amdrdna-hw.h"
#include "drivers/gpu/amdrdna/amdrdna-sink.h"

/*
 * The encoder modes of the display engine's back end (bits 18:16 of the
 * back end's control word): 0 is DisplayPort with one stream, 1 is LVDS,
 * 2 is DVI, 3 is HDMI and 5 is DisplayPort with several streams.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_link_encoder.c
 * (dcn10_link_encoder_setup: the values it writes for each signal).
 */
#define FORMAT_DIG_MODE_DP		0U
#define FORMAT_DIG_MODE_DVI		2U
#define FORMAT_DIG_MODE_HDMI		3U
#define FORMAT_DIG_MODE_DP_MST		5U

/*
 * The bits of the receiver's capability bytes (DPCD 0x000 to 0x00f) the
 * decode reads: the lane count in bits 4:0 of byte 2, the training pattern 3
 * and the enhanced framing in its bits 6 and 7, the downspread in bit 0 of
 * byte 3 and the training pattern 4 in its bit 7, the downstream port's
 * presence, coarse type, and detailed-capabilities flag in bits 0, 2:1 and 4
 * of byte 5, and the training read interval in bits 6:0 of byte 14 with the
 * extended capabilities' flag in its bit 7.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_MAX_LANE_COUNT, DP_MAX_LANE_COUNT_MASK, DP_TPS3_SUPPORTED,
 * DP_ENHANCED_FRAME_CAP, DP_MAX_DOWNSPREAD, DP_MAX_DOWNSPREAD_0_5,
 * DP_TPS4_SUPPORTED, DP_DOWNSTREAMPORT_PRESENT, DP_DWN_STRM_PORT_PRESENT,
 * DP_DWN_STRM_PORT_TYPE_MASK, DP_DETAILED_CAP_INFO_AVAILABLE,
 * DP_TRAINING_AUX_RD_INTERVAL, DP_EXTENDED_RECEIVER_CAP_FIELD_PRESENT).
 */
#define FORMAT_CAPS_REVISION		0U
#define FORMAT_CAPS_RATE		1U
#define FORMAT_CAPS_LANES		2U
#define FORMAT_CAPS_SPREAD		3U
#define FORMAT_CAPS_PORT_PRESENT	5U
#define FORMAT_CAPS_INTERVAL		14U
#define FORMAT_CAPS_LANES_FIELD		0x1fU
#define FORMAT_CAPS_TPS3		0x40U
#define FORMAT_CAPS_ENHANCED		0x80U
#define FORMAT_CAPS_DOWNSPREAD		0x01U
#define FORMAT_CAPS_TPS4		0x80U
#define FORMAT_CAPS_BRANCH		0x01U
#define FORMAT_CAPS_COARSE_SHIFT	1U
#define FORMAT_CAPS_COARSE_FIELD	0x03U
#define FORMAT_CAPS_DETAILED		0x10U
#define FORMAT_CAPS_INTERVAL_FIELD	0x7fU
#define FORMAT_CAPS_EXTENDED		0x80U

/*
 * The coarse type of a branch device's downstream port (DPCD 0x005 bits
 * 2:1): DisplayPort, analog, TMDS (DVI or HDMI) and other.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_DWN_STRM_PORT_TYPE_DP, DP_DWN_STRM_PORT_TYPE_ANALOG,
 * DP_DWN_STRM_PORT_TYPE_TMDS, DP_DWN_STRM_PORT_TYPE_OTHER).
 */
#define FORMAT_COARSE_DP		0U
#define FORMAT_COARSE_ANALOG		1U
#define FORMAT_COARSE_TMDS		2U

/*
 * A downstream port's detailed capabilities (DPCD 0x080, four bytes a
 * port): the type in bits 2:0 of byte 0, the highest TMDS clock of a DVI,
 * HDMI or dual-mode port in units of 2.5 MHz in byte 1, and the highest bits
 * per component in bits 1:0 of byte 2.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_DOWNSTREAM_PORT_0, DP_DS_PORT_TYPE_MASK, "offset 1 for DVI/HDMI is
 * maximum TMDS clock in Mbps / 2.5", DP_DS_MAX_BPC_MASK).
 */
#define FORMAT_PORT_TYPE_FIELD		0x07U
#define FORMAT_PORT_TMDS_KHZ		2500U
#define FORMAT_PORT_BPC_FIELD		0x03U
#define FORMAT_PORT_BYTES		4U

/*
 * The sink count (DPCD 0x200): the count's low six bits and, in bit 7, its
 * sixth bit.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_SINK_COUNT, DP_SINK_COUNT_CP_READY, the DP_GET_SINK_COUNT macro).
 */
#define FORMAT_SINK_COUNT_LOW_FIELD	0x3fU
#define FORMAT_SINK_COUNT_HIGH_BIT	0x80U
#define FORMAT_SINK_COUNT_HIGH_SHIFT	1U

/*
 * The lane align status (DPCD 0x204): bit 6 says that a downstream port of
 * a branch device changed its status.
 *
 * Value referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_DOWNSTREAM_PORT_STATUS_CHANGED).
 */
#define FORMAT_IRQ_PORT_CHANGED		0x40U

/*
 * The identity of a branch device (DPCD 0x500 to 0x50b): the OUI in the
 * first three bytes and the device's name in the next six.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_BRANCH_OUI, DP_BRANCH_DEVICE_ID_START).
 */
#define FORMAT_BRANCH_OUI_BYTES		3U
#define FORMAT_BRANCH_ID_BYTES		6U

/*
 * The per-lane status nibbles (DPCD 0x202 to 0x203, two lanes a byte): clock
 * recovery done in bit 0, channel equalization done in bit 1, symbol lock in
 * bit 2; and the lane alignment byte (0x204), whose bit 0 says every lane is
 * aligned.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_LANE0_1_STATUS, DP_LANE_CR_DONE, DP_LANE_CHANNEL_EQ_DONE,
 * DP_LANE_SYMBOL_LOCKED, DP_LANE_ALIGN_STATUS_UPDATED,
 * DP_INTERLANE_ALIGN_DONE).
 */
#define FORMAT_LANE_CR_DONE		0x1U
#define FORMAT_LANE_EQ_DONE		0x2U
#define FORMAT_LANE_SYMBOL_LOCKED	0x4U
#define FORMAT_LANE_ALIGNED		0x1U

/*
 * The voltage swing and pre-emphasis a lane is driven with (DPCD 0x103 to
 * 0x106: swing in bits 1:0, a flag in bit 2 that the swing cannot go higher,
 * pre-emphasis in bits 4:3 and its flag in bit 5), and how the receiver asks
 * for them (DPCD 0x206 to 0x207: two lanes a byte, swing in two bits and
 * pre-emphasis in the two above them).  The swing and the pre-emphasis may
 * not add up to more than three levels.
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_TRAINING_LANE0_SET, DP_TRAIN_VOLTAGE_SWING_MASK,
 * DP_TRAIN_MAX_SWING_REACHED, DP_TRAIN_PRE_EMPHASIS_MASK,
 * DP_TRAIN_MAX_PRE_EMPHASIS_REACHED, DP_ADJUST_REQUEST_LANE0_1,
 * DP_ADJUST_VOLTAGE_SWING_LANE0_MASK, DP_ADJUST_PRE_EMPHASIS_LANE0_MASK).
 */
#define FORMAT_ADJUST_SWING_FIELD	0x3U
#define FORMAT_ADJUST_EMPHASIS_SHIFT	2U
#define FORMAT_ADJUST_LANE_BITS		4U
#define FORMAT_LEVEL_MAX		3U
#define FORMAT_LANE_SET_EMPHASIS_SHIFT	3U
#define FORMAT_LANE_SET_SWING_MAX	0x04U
#define FORMAT_LANE_SET_EMPHASIS_MAX	0x20U

/*
 * The waits of link training: after the clock recovery pattern, 100 us for a
 * receiver of revision 1.4 or later and otherwise the receiver's interval
 * (0 reads as 100 us, a unit is 4 ms, at most four units); after the
 * equalization pattern, 400 us for an interval of 0 and otherwise four
 * milliseconds a unit.
 *
 * Values referenced: Linux v7.2 drivers/gpu/drm/display/drm_dp_helper.c
 * (__8b10b_clock_recovery_delay_us, __8b10b_channel_eq_delay_us,
 * DP_TRAINING_AUX_RD_MASK, DP_TRAINING_AUX_RD_MAX).
 */
#define FORMAT_TRAIN_REVISION_14	0x14U
#define FORMAT_TRAIN_CR_US		100U
#define FORMAT_TRAIN_EQ_US		400U
#define FORMAT_TRAIN_UNIT_US		4000U
#define FORMAT_TRAIN_UNITS_MAX		4U

/*
 * The data one lane of a link carries, in kbit/s: the rate code times
 * 27 000 kHz symbols, eight data bits to a symbol, less half a percent kept
 * back for the transmitter's downspread (995 of 1000).
 *
 * Values referenced: VESA DisplayPort Standard 1.4 section 3.5 (8b/10b
 * channel coding; a rate code is the rate in units of 270 Mbit/s), and
 * Linux v7.2 include/drm/display/drm_dp.h (DP_LINK_BW_*).
 */
#define FORMAT_SYMBOL_KHZ		27000U
#define FORMAT_DATA_BITS		8U
#define FORMAT_SPREAD_NUMERATOR		995U
#define FORMAT_SPREAD_DENOMINATOR	1000U

/*
 * The bits a mode of 24 bits a pixel needs, per kilohertz of pixel clock.
 */
#define FORMAT_BITS_PER_PIXEL		24U

/*
 * The scale of the stream's M and N values: N is fixed at 0x8000 and M is
 * the pixel clock's share of the link's symbol clock in those units.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn20/dcn20_stream_encoder.c
 * (enc2_stream_encoder_dp_unblank: N is 0x8000 and M is computed from the
 * pixel clock and the link's symbol clock).
 */
#define FORMAT_VIDEO_N			0x8000U

/*
 * The main stream attribute words the receiver is told the stream's shape
 * with: the totals in the first, the start of the active area in the second,
 * the sync widths and polarities in the third (bit 31 and bit 15 when the
 * horizontal and the vertical sync are negative) and the active size in the
 * fourth.  The start of the active area is the blanking less the front
 * porch.
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/dio/dcn10/dcn10_stream_encoder.c
 * (enc1_stream_encoder_dp_set_stream_attribute: the MSA timing parameters).
 */
#define FORMAT_MSA_HALF_SHIFT		16U
#define FORMAT_MSA_HALF_FIELD		0xffffU
#define FORMAT_MSA_H_NEGATIVE		0x80000000U
#define FORMAT_MSA_V_NEGATIVE		0x00008000U

/*
 * The pixel clock's DP timing: the rate word's bit that enables it, and the
 * share of the clock the programmed phase may be off by (a thousandth).
 *
 * Values referenced: Linux v7.2
 * drivers/gpu/drm/amd/include/asic_reg/dcn/dcn_2_0_0_sh_mask.h
 * (OTG0_PIXEL_RATE_CNTL__DP_DTO0_ENABLE_MASK).
 */
#define FORMAT_DTO_ENABLED		0x00000010U
#define FORMAT_DTO_TOLERANCE		1000U

/*
 * The first byte of an AUX request: the command in the high nibble and
 * bits 19:16 of the address in the low one; then the address's next two
 * bytes, and the length less one.  A reply's first byte carries the answer
 * in its high nibble: the native answer in the two low bits of it (0 ack,
 * 1 nack, 2 defer) and the I2C answer in the two high bits (0 ack, 1 nack,
 * 2 defer).
 *
 * Values referenced: Linux v7.2 include/drm/display/drm_dp.h
 * (DP_AUX_NATIVE_REPLY_ACK, DP_AUX_NATIVE_REPLY_NACK,
 * DP_AUX_NATIVE_REPLY_DEFER, DP_AUX_I2C_REPLY_NACK, DP_AUX_I2C_REPLY_DEFER).
 */
#define FORMAT_AUX_COMMAND_SHIFT	4U
#define FORMAT_AUX_ADDRESS_HIGH_FIELD	0x0fU
#define FORMAT_AUX_ADDRESS_MAX		0x000fffffU
#define FORMAT_AUX_REPLY_ACK		0x0U
#define FORMAT_AUX_REPLY_NACK		0x1U
#define FORMAT_AUX_REPLY_DEFER		0x2U
#define FORMAT_AUX_REPLY_I2C_NACK	0x4U
#define FORMAT_AUX_REPLY_I2C_DEFER	0x8U

/*
 * The link rates the driver knows, lowest first.
 *
 * A rate a receiver reports that is not one of these is rounded down to
 * one; the fallback after a failed training walks this table.
 */
static const uint8_t format_rates[] = {
	AMDRDNA_DP_RATE_RBR,
	AMDRDNA_DP_RATE_HBR,
	AMDRDNA_DP_RATE_HBR2,
	AMDRDNA_DP_RATE_HBR3
};

/* How many rates the table holds; the walks over it stop here. */
#define FORMAT_RATE_COUNT		4U

static uint8_t format_rate_floor(uint8_t rate);
static uint8_t format_lanes_floor(uint8_t lanes);
static uint8_t format_rate_lower(uint8_t rate);
static uint8_t format_wait_units(uint8_t interval);
static uint8_t format_lane_status(const uint8_t status[2], unsigned lane);
static bool format_lane_levels(const uint8_t adjust[2], unsigned lane, uint8_t *swing, uint8_t *emphasis);

/*
 * Translates the display engine's encoder mode to the output kind the
 * driver reports.
 *
 * The engine numbers a DisplayPort output 0, which the driver's output
 * kinds spend on "no output", so the number is translated rather than
 * passed on.  A mode the driver does not drive (LVDS and the unused
 * numbers) reads as no output.
 */
unsigned
amdrdna_dig_mode_kind(
	uint32_t mode_word)
{
	/* Names the output kind of each encoder mode the engine uses. */
	switch (mode_word) {
	case FORMAT_DIG_MODE_DP:
		return AMDRDNA_OUTPUT_DP;
	case FORMAT_DIG_MODE_DVI:
		return AMDRDNA_OUTPUT_DVI;
	case FORMAT_DIG_MODE_HDMI:
		return AMDRDNA_OUTPUT_HDMI;
	case FORMAT_DIG_MODE_DP_MST:
		return AMDRDNA_OUTPUT_DP_MST;
	default:
		break;
	}

	/* LVDS and the numbers nothing uses are no output the driver drives. */
	return AMDRDNA_OUTPUT_NONE;
}

/*
 * Decodes a receiver's capabilities from the bytes of its DPCD.
 *
 * base is DPCD 0x000 to 0x00f; extended is DPCD 0x2200 to 0x220f, or NULL,
 * and replaces base when base says the receiver has extended capabilities
 * (a receiver reports a rate and lane count there that the base bytes
 * cannot hold, and the revision it really has).  ports holds the branch
 * device's downstream port bytes (DPCD 0x080, four bytes a port when the
 * receiver has detailed capabilities, else the first four only) and
 * port_bytes how many were read; branch is the branch device's identity
 * (DPCD 0x500 to 0x50b), or NULL.  The sink count is not part of the decode;
 * amdrdna_dp_sink_count() reads it from DPCD 0x200.
 */
int
amdrdna_dp_caps_decode(
	const uint8_t base[16],
	const uint8_t *extended,
	const uint8_t *ports,
	size_t port_bytes,
	const uint8_t *branch,
	struct amdrdna_dp_caps *caps)
{
	const uint8_t *source;
	uint8_t coarse;
	uint8_t port_type;
	unsigned i;

	/* Refuses a decode without its input or its output. */
	if (base == NULL || caps == NULL)
		return EINVAL;

	/* Clears the capabilities, so a field the receiver does not give reads as absent. */
	caps->revision = 0U;
	caps->max_rate = 0U;
	caps->max_lanes = 0U;
	caps->enhanced_frame = false;
	caps->tps3 = false;
	caps->tps4 = false;
	caps->downspread = false;
	caps->extended = false;
	caps->aux_interval = 0U;
	caps->branch = false;
	caps->port_type = AMDRDNA_DP_PORT_DP;
	caps->detailed = false;
	caps->max_tmds_khz = 0U;
	caps->max_bpc_code = 0U;
	caps->sink_count = 0U;
	for (i = 0U; i < 3U; i++)
		caps->oui[i] = 0U;
	for (i = 0U; i < 7U; i++)
		caps->branch_id[i] = '\0';

	/* Takes the extended capabilities in place of the base ones when the receiver has them. */
	source = base;
	if ((base[FORMAT_CAPS_INTERVAL] & FORMAT_CAPS_EXTENDED) != 0U && extended != NULL) {
		caps->extended = true;
		source = extended;
	}

	/* Keeps the 16 bytes the rest of the decode reads. */
	for (i = 0U; i < AMDRDNA_DP_CAPS_BYTES; i++)
		caps->raw[i] = source[i];

	/* The revision, and the fastest link the receiver and its lane count allow. */
	caps->revision = source[FORMAT_CAPS_REVISION];
	caps->max_rate = format_rate_floor(source[FORMAT_CAPS_RATE]);
	caps->max_lanes = format_lanes_floor(source[FORMAT_CAPS_LANES] & FORMAT_CAPS_LANES_FIELD);

	/* The frame and training features the receiver offers. */
	if ((source[FORMAT_CAPS_LANES] & FORMAT_CAPS_ENHANCED) != 0U)
		caps->enhanced_frame = true;
	if ((source[FORMAT_CAPS_LANES] & FORMAT_CAPS_TPS3) != 0U)
		caps->tps3 = true;
	if ((source[FORMAT_CAPS_SPREAD] & FORMAT_CAPS_TPS4) != 0U)
		caps->tps4 = true;
	if ((source[FORMAT_CAPS_SPREAD] & FORMAT_CAPS_DOWNSPREAD) != 0U)
		caps->downspread = true;

	/* How long the receiver wants between a training step and its status. */
	caps->aux_interval = source[FORMAT_CAPS_INTERVAL] & FORMAT_CAPS_INTERVAL_FIELD;

	/* Whether a branch device stands between the source and the display, and what it describes. */
	if ((source[FORMAT_CAPS_PORT_PRESENT] & FORMAT_CAPS_BRANCH) != 0U)
		caps->branch = true;
	if ((source[FORMAT_CAPS_PORT_PRESENT] & FORMAT_CAPS_DETAILED) != 0U)
		caps->detailed = true;

	/* Describes the first downstream port of a branch device from its bytes. */
	if (caps->branch && ports != NULL && caps->detailed && port_bytes >= FORMAT_PORT_BYTES) {
		port_type = ports[0] & FORMAT_PORT_TYPE_FIELD;
		caps->port_type = port_type;
		caps->max_bpc_code = ports[2] & FORMAT_PORT_BPC_FIELD;

		/* A port that converts to TMDS names its highest clock; a DisplayPort port names none. */
		if (port_type == AMDRDNA_DP_PORT_DVI ||
		    port_type == AMDRDNA_DP_PORT_HDMI ||
		    port_type == AMDRDNA_DP_PORT_DP_DUAL)
			caps->max_tmds_khz = (uint32_t)ports[1] * FORMAT_PORT_TMDS_KHZ;
	} else if (caps->branch) {
		/* A receiver without detailed capabilities only has the coarse type, and no clock. */
		coarse = (source[FORMAT_CAPS_PORT_PRESENT] >> FORMAT_CAPS_COARSE_SHIFT) & FORMAT_CAPS_COARSE_FIELD;
		if (coarse == FORMAT_COARSE_DP) {
			caps->port_type = AMDRDNA_DP_PORT_DP;
		} else if (coarse == FORMAT_COARSE_ANALOG) {
			caps->port_type = AMDRDNA_DP_PORT_VGA;
		} else if (coarse == FORMAT_COARSE_TMDS) {
			/* A TMDS port is treated as HDMI, whose clock the receiver does not say. */
			caps->port_type = AMDRDNA_DP_PORT_HDMI;
		} else {
			caps->port_type = AMDRDNA_DP_PORT_NO_EDID;
		}
	}

	/* The branch device's identity, for the log. */
	if (branch != NULL) {
		for (i = 0U; i < FORMAT_BRANCH_OUI_BYTES; i++)
			caps->oui[i] = branch[i];

		/* A name byte that cannot be printed is shown as a dot. */
		for (i = 0U; i < FORMAT_BRANCH_ID_BYTES; i++) {
			if (branch[FORMAT_BRANCH_OUI_BYTES + i] >= 0x20U && branch[FORMAT_BRANCH_OUI_BYTES + i] <= 0x7eU) {
				caps->branch_id[i] = (char)branch[FORMAT_BRANCH_OUI_BYTES + i];
			} else {
				caps->branch_id[i] = '.';
			}
		}
	}

	/* Succeeded: the capabilities are decoded. */
	return 0;
}

/*
 * Decodes the number of sinks behind a receiver from its sink count byte.
 *
 * The count is the low six bits and, in the byte's bit 7, its sixth bit.
 */
uint8_t
amdrdna_dp_sink_count(
	uint8_t byte)
{
	uint8_t count;

	/* The low six bits of the count. */
	count = byte & FORMAT_SINK_COUNT_LOW_FIELD;

	/* The count's sixth bit, kept in the byte's top bit. */
	if ((byte & FORMAT_SINK_COUNT_HIGH_BIT) != 0U)
		count |= (uint8_t)(FORMAT_SINK_COUNT_HIGH_BIT >> FORMAT_SINK_COUNT_HIGH_SHIFT);

	/* The number of sinks the receiver reports. */
	return count;
}

/*
 * Gives the highest pixel clock, in kHz, a receiver and the source can
 * carry between them at 24 bits a pixel.
 *
 * The link's data rate at the lower of the receiver's and the source's rate
 * and lane count, over 24 bits; a branch device that converts to TMDS and
 * names its highest clock cuts it to that clock (a pixel of 24 bits is one
 * TMDS character).
 */
uint32_t
amdrdna_dp_limit_khz(
	const struct amdrdna_dp_caps *caps)
{
	uint64_t kbps;
	uint64_t limit;
	uint8_t rate;
	uint8_t lanes;

	/* The link both ends can run. */
	rate = caps->max_rate;
	if (rate > AMDRDNA_DP_SOURCE_RATE)
		rate = AMDRDNA_DP_SOURCE_RATE;
	lanes = caps->max_lanes;
	if (lanes > AMDRDNA_DP_SOURCE_LANES)
		lanes = AMDRDNA_DP_SOURCE_LANES;

	/* The pixels that link carries a second. */
	kbps = amdrdna_dp_link_kbps(rate, lanes);
	limit = kbps / FORMAT_BITS_PER_PIXEL;

	/* A branch device's TMDS clock, when it names one, is a lower limit. */
	if (caps->branch && caps->max_tmds_khz != 0U && caps->max_tmds_khz < limit)
		limit = caps->max_tmds_khz;

	/* The pixel clock the receiver and the source carry. */
	return (uint32_t)limit;
}

/*
 * Decodes the link as found on the receiver.
 *
 * rate_lanes is DPCD 0x100 and 0x101 (the rate, then the lane count with the
 * enhanced framing flag), status is DPCD 0x202 to 0x207.  The link is good
 * when it has lanes and every one of them is locked and aligned.
 */
void
amdrdna_dp_link_now_decode(
	const uint8_t rate_lanes[2],
	const uint8_t status[6],
	struct amdrdna_dp_link_now *now)
{
	unsigned i;

	/* The rate, the lane count, and the framing. */
	now->rate = rate_lanes[0];
	now->lanes = rate_lanes[1] & FORMAT_CAPS_LANES_FIELD;
	now->enhanced = false;
	if ((rate_lanes[1] & FORMAT_CAPS_ENHANCED) != 0U)
		now->enhanced = true;

	/* The six status bytes as read. */
	for (i = 0U; i < 6U; i++)
		now->status[i] = status[i];

	/* A link with no lanes is no link; otherwise it is good when every lane is locked and aligned. */
	now->good = false;
	if (now->lanes != 0U)
		now->good = amdrdna_dp_lanes_good(status, now->lanes, true);
}

/*
 * Tells whether every lane a link uses is locked.
 *
 * status is DPCD 0x202 to 0x204.  Clock recovery must be done on each used
 * lane; with need_eq, channel equalization and symbol lock must be done on
 * them too and the lanes must be aligned.
 */
bool
amdrdna_dp_lanes_good(
	const uint8_t status[3],
	unsigned lanes,
	bool need_eq)
{
	bool good;

	/* Equalization is the stricter question; clock recovery alone is the weaker. */
	if (need_eq) {
		good = amdrdna_dp_eq_done(status, lanes);
	} else {
		good = amdrdna_dp_cr_done(status, lanes);
	}

	/* Whether the lanes are as locked as asked. */
	return good;
}

/*
 * Decides what a receiver's short pulse asks for.
 *
 * A display going away from a branch device wins over everything.  Else a
 * branch device whose sink count changed, or whose downstream port status
 * changed, is read again; and a lit link that lost its lock is trained
 * again, after the read when both are asked.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_irq_handler.c
 * (dc_link_handle_hpd_rx_irq: the link's loss first, then the sink count
 * against its previous value).  DC does not detect again on the port
 * status bit; here the display is read again, which does nothing when its
 * EDID is the same.
 */
uint8_t
amdrdna_dp_irq_action(
	bool branch,
	uint8_t was,
	uint8_t now,
	uint8_t align,
	bool lanes_good,
	bool dark)
{
	uint8_t action;

	/* The display behind a branch device went away: nothing else matters. */
	if (branch && now == 0U)
		return AMDRDNA_DP_IRQ_GONE;

	/* A branch device whose count or ports changed: the display is read again. */
	action = AMDRDNA_DP_IRQ_KEEP;
	if (branch && (now != was || (align & FORMAT_IRQ_PORT_CHANGED) != 0U))
		action |= AMDRDNA_DP_IRQ_READ;

	/* A lit link that lost its lock or alignment: trained again. */
	if (!dark && !lanes_good)
		action |= AMDRDNA_DP_IRQ_RETRAIN;

	/* What is asked. */
	return action;
}

/*
 * Gives the data rate of a link setting in kbit/s.
 *
 * The result is what a stream of 24-bit pixels can use of the link, with
 * the share kept back for downspread taken off.
 */
uint64_t
amdrdna_dp_link_kbps(
	uint8_t rate,
	uint8_t lanes)
{
	uint64_t kbps;

	/* One lane's data in kbit/s, then every lane, then the share kept back for downspread. */
	kbps = (uint64_t)rate * FORMAT_SYMBOL_KHZ * FORMAT_DATA_BITS;
	kbps = kbps * lanes;
	kbps = kbps * FORMAT_SPREAD_NUMERATOR / FORMAT_SPREAD_DENOMINATOR;

	/* The data rate of the link. */
	return kbps;
}

/*
 * Notes the link's setting as the highest one seen aligned when it carries
 * more than the one noted before.  The link is only noted while it is
 * good.
 */
void
amdrdna_dp_link_remember(
	struct amdrdna_dp_link *link)
{
	uint64_t now_kbps;
	uint64_t best_kbps;

	/* A link that is not aligned proves nothing. */
	if (!link->good)
		return;
	if (link->lanes == 0U)
		return;

	/* The setting that carries more is the one kept. */
	now_kbps = amdrdna_dp_link_kbps(link->rate, link->lanes);
	best_kbps = amdrdna_dp_link_kbps(link->best_rate, link->best_lanes);
	if (now_kbps <= best_kbps)
		return;

	/* Notes the setting as the best seen so far. */
	link->best_rate = link->rate;
	link->best_lanes = link->lanes;
}

/*
 * Gives the highest setting seen aligned as a word with the rate code in
 * bits 15:8 and the lane count in bits 7:0, or 0 when none was.
 */
uint32_t
amdrdna_dp_best_rate_lanes(
	const struct amdrdna_dp_link *link)
{
	/* No setting was seen aligned. */
	if (link->best_lanes == 0U)
		return 0U;

	/* The best setting as the rate code over the lane count. */
	return ((uint32_t)link->best_rate << 8) | link->best_lanes;
}

/*
 * Gives the highest pixel clock in kHz a verified setting (a rate code in
 * bits 15:8 and a lane count in bits 7:0) carries, or 0 for none.
 */
uint32_t
amdrdna_dp_verified_khz(
	uint32_t rate_lanes)
{
	uint64_t kbps;
	uint8_t rate;
	uint8_t lanes;

	/* No setting verified. */
	if (rate_lanes == 0U)
		return 0U;

	/* The pixels that setting carries a second. */
	rate = (uint8_t)((rate_lanes >> 8) & 0xffU);
	lanes = (uint8_t)(rate_lanes & 0xffU);
	kbps = amdrdna_dp_link_kbps(rate, lanes);

	/* The pixel clock the verified setting carries. */
	return (uint32_t)(kbps / FORMAT_BITS_PER_PIXEL);
}

/*
 * Chooses the lowest link setting that carries a pixel clock.
 *
 * Rates are tried lowest first and, at each rate, one lane before two and
 * two before four, up to the receiver's and the source's limits; the first
 * that carries the mode's 24 bits a pixel wins, so a light mode does not
 * hold a fast link.  Reports false when none does.
 */
bool
amdrdna_dp_link_choose(
	uint8_t max_rate,
	uint8_t max_lanes,
	uint32_t pixel_khz,
	struct amdrdna_dp_link_config *config)
{
	uint64_t needed;
	uint64_t available;
	unsigned rate_index;
	unsigned lanes;

	/* The data rate the mode needs. */
	needed = (uint64_t)pixel_khz * FORMAT_BITS_PER_PIXEL;

	/* Tries each rate within the limit, lowest first. */
	for (rate_index = 0U;
	     rate_index < FORMAT_RATE_COUNT;
	     rate_index++) {
		/* Stops at the first rate past the limit. */
		if (format_rates[rate_index] > max_rate)
			break;

		/* Tries one lane, then two, then four. */
		for (lanes = 1U;
		     lanes <= 4U;
		     lanes *= 2U) {
			/* Stops at the first lane count past the limit. */
			if (lanes > max_lanes)
				break;

			/* Takes the first setting that carries the mode. */
			available = amdrdna_dp_link_kbps(format_rates[rate_index], (uint8_t)lanes);
			if (available >= needed) {
				config->rate = format_rates[rate_index];
				config->lanes = (uint8_t)lanes;

				/* Succeeded: config carries the mode. */
				return true;
			}
		}
	}

	/* No setting within the limits carries the mode. */
	return false;
}

/*
 * Gives the clock recovery failure the lane status shows.
 *
 * The kind is that of the first used lane without its clock: lane 0, lane
 * 1, or lane 2 or 3.  Reports NONE when every used lane has its clock.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_training.c
 * (dp_get_cr_failure).
 */
uint8_t
amdrdna_dp_cr_failure(
	const uint8_t status[2],
	unsigned lanes)
{
	unsigned lane;
	uint8_t nibble;

	/* The first used lane without its clock names the kind. */
	for (lane = 0U;
	     lane < lanes && lane < 4U;
	     lane++) {
		nibble = format_lane_status(status, lane);
		if ((nibble & FORMAT_LANE_CR_DONE) != 0U)
			continue;
		if (lane == 0U)
			return AMDRDNA_DP_FAIL_CR_LANE0;
		if (lane == 1U)
			return AMDRDNA_DP_FAIL_CR_LANE1;
		return AMDRDNA_DP_FAIL_CR_LANE23;
	}

	/* Every used lane has its clock. */
	return AMDRDNA_DP_FAIL_NONE;
}

/*
 * Gives the kind of a clock lost during equalization.
 *
 * Lane 0 still having its clock is a partial loss, and the fallback is
 * that of an equalization failure; lane 0 lost as well is a total loss.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_training_8b_10b.c
 * (the clock recovery check in the equalization loop).
 */
uint8_t
amdrdna_dp_eq_cr_failure(
	const uint8_t status[2])
{
	uint8_t nibble;

	/* Lane 0 with its clock: only the other lanes were lost. */
	nibble = format_lane_status(status, 0U);
	if ((nibble & FORMAT_LANE_CR_DONE) != 0U)
		return AMDRDNA_DP_FAIL_EQ_CR_PARTIAL;

	/* Lane 0 lost its clock too. */
	return AMDRDNA_DP_FAIL_EQ_CR_LOST;
}

/*
 * Gives a short English name of a failure kind for the log.
 */
const char *
amdrdna_dp_failure_name(
	uint8_t failure)
{
	/* Names the kind; an unknown value reads as none. */
	switch (failure) {
	case AMDRDNA_DP_FAIL_CR_LANE0:
		return "clock recovery, lane 0";
	case AMDRDNA_DP_FAIL_CR_LANE1:
		return "clock recovery, lane 1";
	case AMDRDNA_DP_FAIL_CR_LANE23:
		return "clock recovery, lane 2 or 3";
	case AMDRDNA_DP_FAIL_EQ:
		return "equalization";
	case AMDRDNA_DP_FAIL_EQ_CR_PARTIAL:
		return "equalization, clock lost on a lane";
	case AMDRDNA_DP_FAIL_EQ_CR_LOST:
		return "equalization, clock lost on lane 0";
	default:
		break;
	}

	/* No failure, or a value that is not a kind. */
	return "none";
}

/*
 * Steps a link setting down after a training failed with a kind of
 * failure.
 *
 * A failed clock recovery lowers the rate; when the rate is already the
 * lowest it returns to the limit's rate with fewer lanes (none for lane 0,
 * one for lane 1, two for lane 2 or 3), and gives up when that is not
 * fewer than now.  A failed equalization halves the lanes; when one lane
 * is left it lowers the rate, lowers the limit's rate to it and returns to
 * the limit's lanes.  A lost clock lowers the rate in the same way at any
 * lane count.  Reports false, with config unchanged, when there is nothing
 * lower to try.
 *
 * The limit the fallback returns to is the receiver's and the source's
 * (not the first setting tried, as the reference driver's mode set has
 * it): the first setting is the slowest that carries the mode, so a
 * faster one must stay reachable.
 *
 * Procedure referenced: Linux v7.2
 * drivers/gpu/drm/amd/display/dc/link/protocols/link_dp_capability.c
 * (decide_fallback_link_setting, the 8b/10b branches).
 */
bool
amdrdna_dp_link_fallback(
	uint8_t failure,
	uint8_t *max_rate,
	uint8_t max_lanes,
	struct amdrdna_dp_link_config *config)
{
	uint8_t lower;
	uint8_t lanes;

	switch (failure) {
	case AMDRDNA_DP_FAIL_CR_LANE0:
	case AMDRDNA_DP_FAIL_CR_LANE1:
	case AMDRDNA_DP_FAIL_CR_LANE23:
		/* Clock recovery failed: a slower rate is easier to lock. */
		lower = format_rate_lower(config->rate);
		if (lower != 0U) {
			config->rate = lower;

			/* Succeeded: a slower rate to try. */
			return true;
		}

		/* The lowest rate failed as well: with one lane there is nothing lower, and lane 0 failing says the link is dead. */
		if (config->lanes <= 1U || failure == AMDRDNA_DP_FAIL_CR_LANE0)
			return false;

		/* Lane 1 failing leaves one lane, lane 2 or 3 two; never as many as now. */
		lanes = 2U;
		if (failure == AMDRDNA_DP_FAIL_CR_LANE1)
			lanes = 1U;
		if (lanes >= config->lanes)
			return false;

		/* The fastest rate again with those lanes. */
		config->rate = format_rate_floor(*max_rate);
		config->lanes = lanes;

		/* Succeeded: fewer lanes to try. */
		return true;
	case AMDRDNA_DP_FAIL_EQ:
	case AMDRDNA_DP_FAIL_EQ_CR_PARTIAL:
		/* Equalization failed: fewer lanes cross-talk less. */
		if (config->lanes > 1U) {
			config->lanes = (uint8_t)(config->lanes / 2U);

			/* Succeeded: half the lanes to try. */
			return true;
		}
		break;
	case AMDRDNA_DP_FAIL_EQ_CR_LOST:
		/* The clock was lost on lane 0: the rate is too fast, whatever the lanes. */
		break;
	default:
		/* Not a training failure: nothing to step down for. */
		return false;
	}

	/* A slower rate, which is also the new limit, with the most lanes again. */
	lower = format_rate_lower(config->rate);
	if (lower == 0U)
		return false;
	config->rate = lower;
	*max_rate = lower;
	config->lanes = format_lanes_floor(max_lanes);

	/* Succeeded: a slower rate to try. */
	return true;
}

/*
 * Gives the next link setting to train after a failure.
 *
 * Steps down as the failure says, again and again, until a setting carries
 * the pixel clock; a setting that cannot carry it is not trained, because
 * the steps do not go down in bandwidth one by one and a later setting
 * may.  Reports false when no lower setting carries it.
 */
bool
amdrdna_dp_link_next(
	uint8_t failure,
	uint8_t *max_rate,
	uint8_t max_lanes,
	uint32_t pixel_khz,
	struct amdrdna_dp_link_config *config)
{
	uint64_t needed;
	uint64_t carried;
	bool lower;

	/* The data rate the mode needs. */
	needed = (uint64_t)pixel_khz * FORMAT_BITS_PER_PIXEL;

	/* Steps down until a setting carries the mode or there is nothing lower. */
	for (;;) {
		lower = amdrdna_dp_link_fallback(failure, max_rate, max_lanes, config);
		if (!lower)
			return false;
		carried = amdrdna_dp_link_kbps(config->rate, config->lanes);
		if (carried >= needed)
			return true;
	}
}

/*
 * Gives the lane setting to drive every lane with, from the receiver's
 * requests.
 *
 * adjust is DPCD 0x206 to 0x207.  The strongest swing and the strongest
 * pre-emphasis requested over the used lanes are taken, the pre-emphasis is
 * cut so the two add up to at most three levels, and the flags that say a
 * level cannot go higher are set.  The result is the byte for DPCD 0x103 and
 * the transmitter.
 */
uint8_t
amdrdna_dp_lane_set(
	const uint8_t adjust[2],
	unsigned lanes)
{
	unsigned lane;
	uint8_t swing;
	uint8_t emphasis;
	uint8_t lane_swing;
	uint8_t lane_emphasis;
	uint8_t lane_set;
	bool known;

	/* Finds the strongest request over the used lanes. */
	swing = 0U;
	emphasis = 0U;
	for (lane = 0U;
	     lane < lanes && lane < 4U;
	     lane++) {
		known = format_lane_levels(adjust, lane, &lane_swing, &lane_emphasis);
		if (!known)
			continue;
		if (lane_swing > swing)
			swing = lane_swing;
		if (lane_emphasis > emphasis)
			emphasis = lane_emphasis;
	}

	/* The swing and the pre-emphasis may not add up to more than three levels. */
	if (swing + emphasis > FORMAT_LEVEL_MAX)
		emphasis = (uint8_t)(FORMAT_LEVEL_MAX - swing);

	/* Builds the byte: swing, pre-emphasis, and the flags that the top level is reached. */
	lane_set = swing;
	lane_set |= (uint8_t)(emphasis << FORMAT_LANE_SET_EMPHASIS_SHIFT);
	if (swing == FORMAT_LEVEL_MAX)
		lane_set |= FORMAT_LANE_SET_SWING_MAX;
	if (emphasis == FORMAT_LEVEL_MAX)
		lane_set |= FORMAT_LANE_SET_EMPHASIS_MAX;

	/* The setting for every lane. */
	return lane_set;
}

/*
 * Tells whether clock recovery is done on every used lane.
 *
 * status is DPCD 0x202 to 0x204.
 */
bool
amdrdna_dp_cr_done(
	const uint8_t status[3],
	unsigned lanes)
{
	unsigned lane;
	uint8_t nibble;

	/* Looks at each used lane's clock recovery bit. */
	for (lane = 0U;
	     lane < lanes && lane < 4U;
	     lane++) {
		nibble = format_lane_status(status, lane);
		if ((nibble & FORMAT_LANE_CR_DONE) == 0U)
			return false;
	}

	/* Every used lane has recovered the clock. */
	return true;
}

/*
 * Tells whether channel equalization is done on every used lane.
 *
 * status is DPCD 0x202 to 0x204.  Each used lane must have recovered the
 * clock, equalized and locked its symbols, and the lanes must be aligned.
 */
bool
amdrdna_dp_eq_done(
	const uint8_t status[3],
	unsigned lanes)
{
	unsigned lane;
	uint8_t nibble;

	/* Looks at each used lane's three bits. */
	for (lane = 0U;
	     lane < lanes && lane < 4U;
	     lane++) {
		nibble = format_lane_status(status, lane);
		if ((nibble & FORMAT_LANE_CR_DONE) == 0U)
			return false;
		if ((nibble & FORMAT_LANE_EQ_DONE) == 0U)
			return false;
		if ((nibble & FORMAT_LANE_SYMBOL_LOCKED) == 0U)
			return false;
	}

	/* The lanes must also be aligned with each other. */
	if ((status[2] & FORMAT_LANE_ALIGNED) == 0U)
		return false;

	/* Every used lane is equalized, locked and aligned. */
	return true;
}

/*
 * Gives how long to wait after the clock recovery pattern, in microseconds.
 *
 * A receiver of revision 1.4 or later needs 100 us; an earlier one names its
 * interval in units of 4 ms (0 reads as 100 us).
 */
uint32_t
amdrdna_dp_cr_wait_us(
	uint8_t revision,
	uint8_t interval)
{
	uint8_t units;

	/* A receiver of revision 1.4 or later is read after a fixed 100 us. */
	if (revision >= FORMAT_TRAIN_REVISION_14)
		return FORMAT_TRAIN_CR_US;

	/* An earlier receiver names its own interval. */
	units = format_wait_units(interval);
	if (units == 0U)
		return FORMAT_TRAIN_CR_US;

	/* The receiver's interval, in microseconds. */
	return (uint32_t)units * FORMAT_TRAIN_UNIT_US;
}

/*
 * Gives how long to wait after the equalization pattern, in microseconds.
 *
 * An interval of 0 is 400 us; otherwise it counts units of 4 ms.
 */
uint32_t
amdrdna_dp_eq_wait_us(
	uint8_t interval)
{
	uint8_t units;

	/* An interval of 0 is the shortest wait. */
	units = format_wait_units(interval);
	if (units == 0U)
		return FORMAT_TRAIN_EQ_US;

	/* The receiver's interval, in microseconds. */
	return (uint32_t)units * FORMAT_TRAIN_UNIT_US;
}

/*
 * Chooses the training pattern for the equalization step.
 *
 * The newest pattern the receiver takes is used: 4, else 3, else 2.
 */
uint8_t
amdrdna_dp_eq_pattern(
	const struct amdrdna_dp_caps *caps)
{
	/* Pattern 4 is the newest and the only one for the fastest rates. */
	if (caps->tps4)
		return 4U;

	/* Pattern 3 is the one before it. */
	if (caps->tps3)
		return 3U;

	/* Every receiver takes pattern 2. */
	return 2U;
}

/*
 * Builds the four main stream attribute words of a timing.
 *
 * The words are the frame's totals, the start of the active area, the sync
 * widths with their polarities, and the active size, ready to write to the
 * encoder's four timing registers in that order.
 */
void
amdrdna_dp_msa_words(
	const struct amdrdna_timing *timing,
	uint32_t words[4])
{
	uint32_t h_total;
	uint32_t v_total;
	uint32_t h_start;
	uint32_t v_start;
	uint32_t word;

	/* The totals of a line and of a frame. */
	h_total = (uint32_t)timing->width + timing->h_blanking;
	v_total = (uint32_t)timing->height + timing->v_blanking;
	words[0] = ((h_total & FORMAT_MSA_HALF_FIELD) << FORMAT_MSA_HALF_SHIFT) | (v_total & FORMAT_MSA_HALF_FIELD);

	/* The start of the active area, which is the blanking less the front porch. */
	h_start = (uint32_t)timing->h_blanking - timing->h_porch;
	v_start = (uint32_t)timing->v_blanking - timing->v_porch;
	words[1] = ((h_start & FORMAT_MSA_HALF_FIELD) << FORMAT_MSA_HALF_SHIFT) | (v_start & FORMAT_MSA_HALF_FIELD);

	/* The sync widths, and a bit for each sync that is negative. */
	word = ((uint32_t)timing->h_pulse << FORMAT_MSA_HALF_SHIFT) | timing->v_pulse;
	if (!timing->h_positive)
		word |= FORMAT_MSA_H_NEGATIVE;
	if (!timing->v_positive)
		word |= FORMAT_MSA_V_NEGATIVE;
	words[2] = word;

	/* The size of the active area. */
	words[3] = ((uint32_t)timing->width << FORMAT_MSA_HALF_SHIFT) | timing->height;
}

/*
 * Gives the stream's M value for a pixel clock on a link rate.
 *
 * M over the fixed N is the pixel clock's share of the link's symbol clock.
 */
uint32_t
amdrdna_dp_vid_m(
	uint32_t pixel_khz,
	uint8_t rate)
{
	uint64_t numerator;
	uint64_t denominator;
	uint64_t share;

	/* Refuses a rate of zero rather than divide by it. */
	if (rate == 0U)
		return 0U;

	/* The pixel clock over the symbol clock, scaled by N. */
	numerator = (uint64_t)FORMAT_VIDEO_N * pixel_khz;
	denominator = (uint64_t)rate * FORMAT_SYMBOL_KHZ;
	share = numerator / denominator;

	/* The M value. */
	return (uint32_t)share;
}

/*
 * Tells whether the pixel clock's DP timing holds the clock that was asked.
 *
 * phase is the timing's numerator (the pixel clock in Hz), modulo its
 * denominator and rate_word the pixel rate control word.  The timing must be
 * enabled, have a denominator, and carry the pixel clock to within a
 * thousandth.
 */
bool
amdrdna_dp_dto_ok(
	uint32_t phase,
	uint32_t modulo,
	uint32_t rate_word,
	uint32_t pixel_khz)
{
	uint32_t phase_khz;
	uint32_t tolerance;
	uint32_t difference;

	/* A timing that is not enabled sets no clock. */
	if ((rate_word & FORMAT_DTO_ENABLED) == 0U)
		return false;

	/* A timing without a denominator cannot divide. */
	if (modulo == 0U)
		return false;

	/* The programmed clock in kHz and how far it is from the one asked. */
	phase_khz = phase / 1000U;
	if (phase_khz >= pixel_khz) {
		difference = phase_khz - pixel_khz;
	} else {
		difference = pixel_khz - phase_khz;
	}

	/* The distance the programmed clock may be off by. */
	tolerance = pixel_khz / FORMAT_DTO_TOLERANCE;

	/* A clock further off than a thousandth is not the one asked. */
	if (difference > tolerance)
		return false;

	/* The timing holds the clock asked. */
	return true;
}

/*
 * Writes the header of an AUX request and gives its length.
 *
 * The header is the command and the top of the address, the address's
 * other two bytes, and, when the request carries data (length above 0),
 * the length less one.  A request of length 0 is just three bytes; it is
 * how an I2C transaction is ended.  Gives 0 when the length or the address
 * does not fit a request.
 */
unsigned
amdrdna_aux_header(
	unsigned command,
	uint32_t address,
	unsigned length,
	uint8_t out[4])
{
	unsigned count;

	/* Refuses a request too long for one transfer, or an address past 20 bits. */
	if (length > AMDRDNA_AUX_REQUEST_BYTES)
		return 0U;
	if (address > FORMAT_AUX_ADDRESS_MAX)
		return 0U;

	/* The command and the address, three bytes. */
	out[0] = (uint8_t)((command << FORMAT_AUX_COMMAND_SHIFT) | ((address >> 16) & FORMAT_AUX_ADDRESS_HIGH_FIELD));
	out[1] = (uint8_t)((address >> 8) & 0xffU);
	out[2] = (uint8_t)(address & 0xffU);
	count = 3U;

	/* A request with data names its length. */
	if (length != 0U) {
		out[3] = (uint8_t)(length - 1U);
		count = 4U;
	}

	/* The bytes of the header. */
	return count;
}

/*
 * Reads what an AUX reply's first byte says about the request.
 *
 * The answer is in the byte's high nibble: the native answer in its low two
 * bits, the I2C answer in its high two.  An answer made of both, or one the
 * standard does not define, is invalid.
 */
enum amdrdna_aux_reply
amdrdna_aux_reply_kind(
	uint8_t byte)
{
	uint8_t nibble;

	/* The answer is in the high nibble. */
	nibble = (uint8_t)(byte >> FORMAT_AUX_COMMAND_SHIFT);

	/* Names each answer the standard defines. */
	switch (nibble) {
	case FORMAT_AUX_REPLY_ACK:
		return AMDRDNA_AUX_REPLY_ACK;
	case FORMAT_AUX_REPLY_NACK:
		return AMDRDNA_AUX_REPLY_NACK;
	case FORMAT_AUX_REPLY_DEFER:
		return AMDRDNA_AUX_REPLY_DEFER;
	case FORMAT_AUX_REPLY_I2C_NACK:
		return AMDRDNA_AUX_REPLY_I2C_NACK;
	case FORMAT_AUX_REPLY_I2C_DEFER:
		return AMDRDNA_AUX_REPLY_I2C_DEFER;
	default:
		break;
	}

	/* An answer the standard does not define. */
	return AMDRDNA_AUX_REPLY_INVALID;
}

/*
 * Rounds a rate code down to a rate the driver knows.
 *
 * A code below the lowest known rate reads as the lowest.
 */
static uint8_t
format_rate_floor(
	uint8_t rate)
{
	unsigned rate_index;
	uint8_t floor;

	/* Keeps the highest known rate that does not exceed the code. */
	floor = format_rates[0];
	for (rate_index = 0U;
	     rate_index < FORMAT_RATE_COUNT;
	     rate_index++) {
		if (format_rates[rate_index] <= rate)
			floor = format_rates[rate_index];
	}

	/* The known rate at or below the code. */
	return floor;
}

/*
 * Rounds a lane count down to 1, 2 or 4.
 *
 * A count of 0 reads as one lane, and a count above 4 as four.
 */
static uint8_t
format_lanes_floor(
	uint8_t lanes)
{
	/* Four or more lanes use four. */
	if (lanes >= 4U)
		return 4U;

	/* Two or three lanes use two. */
	if (lanes >= 2U)
		return 2U;

	/* One lane, or an impossible none, uses one. */
	return 1U;
}

/*
 * Gives the next known rate below a rate, or 0 when it is the lowest.
 */
static uint8_t
format_rate_lower(
	uint8_t rate)
{
	unsigned rate_index;
	uint8_t lower;

	/* Keeps the highest known rate that is below the rate. */
	lower = 0U;
	for (rate_index = 0U;
	     rate_index < FORMAT_RATE_COUNT;
	     rate_index++) {
		if (format_rates[rate_index] < rate)
			lower = format_rates[rate_index];
	}

	/* The rate below, or 0 when there is none. */
	return lower;
}

/*
 * Gives the number of 4 ms units a receiver's training interval names.
 *
 * The interval is at most four units; a larger value is read as four.
 */
static uint8_t
format_wait_units(
	uint8_t interval)
{
	/* Caps a larger value at the most the standard defines. */
	if (interval > FORMAT_TRAIN_UNITS_MAX)
		return FORMAT_TRAIN_UNITS_MAX;

	/* The number of units. */
	return interval;
}

/*
 * Gives the status nibble of one lane from DPCD 0x202 to 0x203.
 *
 * Lanes 0 and 1 are the low and high nibble of the first byte, lanes 2 and
 * 3 of the second.
 */
static uint8_t
format_lane_status(
	const uint8_t status[2],
	unsigned lane)
{
	uint8_t byte;
	unsigned shift;

	/* Two lanes share a byte. */
	byte = status[lane / 2U];
	shift = (lane % 2U) * FORMAT_ADJUST_LANE_BITS;

	/* The four bits of the lane. */
	return (uint8_t)((byte >> shift) & 0x0fU);
}

/*
 * Reads the swing and the pre-emphasis the receiver asks of one lane.
 *
 * Reports false for a lane the two request bytes do not cover.
 */
static bool
format_lane_levels(
	const uint8_t adjust[2],
	unsigned lane,
	uint8_t *swing,
	uint8_t *emphasis)
{
	uint8_t byte;
	unsigned shift;

	/* Two request bytes cover four lanes. */
	if (lane >= 4U)
		return false;

	/* Two lanes share a byte, four bits each: swing, then pre-emphasis. */
	byte = adjust[lane / 2U];
	shift = (lane % 2U) * FORMAT_ADJUST_LANE_BITS;
	*swing = (uint8_t)((byte >> shift) & FORMAT_ADJUST_SWING_FIELD);
	*emphasis = (uint8_t)((byte >> (shift + FORMAT_ADJUST_EMPHASIS_SHIFT)) & FORMAT_ADJUST_SWING_FIELD);

	/* Succeeded: the lane's levels are read. */
	return true;
}
