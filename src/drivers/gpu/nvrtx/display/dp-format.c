/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DisplayPort decoding and arithmetic of the nvrtx display that touch no
 * hardware.
 *
 * The sink's receiver capabilities (its DPCD), the choice of a link for a
 * mode, the single-stream watermark and blank symbols, the lane status of a
 * training, and the AUX transactions that read and write the sink's bytes and
 * its EDID over I2C.  The AUX transactions go through a table of operations,
 * so the resource manager carries them in the driver and a fake sink carries
 * them in the host test.  See nvrtx-disp.h.
 */

#include <stddef.h>
#include <stdint.h>

#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/display/nvrtx-disp.h"

/*
 * The receiver capability bytes the decoding reads.
 *
 * Values referenced: VESA DisplayPort 1.4 (DPCD 0x000 to 0x005, 0x080 to
 * 0x083, 0x200 to 0x204) as Linux v7.2 include/drm/display/drm_dp.h
 * (DP_DPCD_REV, DP_MAX_LINK_RATE, DP_MAX_LANE_COUNT, DP_ENHANCED_FRAME_CAP,
 * DP_TPS3_SUPPORTED, DP_TPS4_SUPPORTED, DP_DOWNSTREAMPORT_PRESENT,
 * DP_DWN_STRM_PORT_TYPE_*, DP_DETAILED_CAP_INFO_AVAILABLE, DP_DS_PORT_TYPE_*,
 * DP_GET_SINK_COUNT, DP_LANE0_1_STATUS, DP_LANE_CR_DONE, DP_LANE_CHANNEL_EQ_DONE,
 * DP_LANE_SYMBOL_LOCKED, DP_INTERLANE_ALIGN_DONE).
 */
#define FORMAT_RECEIVER_MIN		6U
#define FORMAT_REVISION_AT		0U
#define FORMAT_RATE_AT			1U
#define FORMAT_LANES_AT			2U
#define FORMAT_LANES_MASK		0x1fU
#define FORMAT_ENHANCED_BIT		0x80U
#define FORMAT_TPS3_BIT			0x40U
#define FORMAT_TPS4_AT			3U
#define FORMAT_TPS4_BIT			0x80U
#define FORMAT_DOWNSTREAM_AT		5U
#define FORMAT_BRANCH_BIT		0x01U
#define FORMAT_DOWNSTREAM_TYPE_MASK	0x06U
#define FORMAT_DOWNSTREAM_TYPE_TMDS	0x04U
#define FORMAT_DETAILED_BIT		0x10U
#define FORMAT_PORT_TYPE_MASK		0x07U
#define FORMAT_PORT_DVI			2U
#define FORMAT_PORT_HDMI		3U
#define FORMAT_PORT_DUAL_MODE		4U
#define FORMAT_REVISION_PORT_CAPS	0x11U
#define FORMAT_SINK_COUNT_LOW_MASK	0x3fU
#define FORMAT_SINK_COUNT_HIGH_BIT	0x80U
#define FORMAT_LANE_OK			0x07U
#define FORMAT_LANE_STATUS_BYTES	3U
#define FORMAT_ALIGN_DONE		0x01U

/*
 * The TMDS clocks a branch device's port carries when its capability bytes
 * give no more: a DVI port 165 MHz, an HDMI port 300 MHz; with the detail,
 * the byte counts 2.5 MHz steps.
 *
 * Values referenced: Linux v7.2 drivers/gpu/drm/display/drm_dp_helper.c
 * (drm_dp_downstream_max_tmds_clock).
 */
#define FORMAT_TMDS_DVI_KHZ		165000U
#define FORMAT_TMDS_HDMI_KHZ		300000U
#define FORMAT_TMDS_STEP_KHZ		2500U

/*
 * The AUX transactions' retries and pauses: a transaction the sink defers is
 * asked again after one millisecond, up to seven more times.
 *
 * Values referenced: VESA DisplayPort 1.4 (AUX transaction retries) as
 * Linux v7.2 drivers/gpu/drm/display/drm_dp_helper.c (drm_dp_dpcd_access's
 * seven retries after a defer).
 */
#define FORMAT_AUX_RETRIES		7U
#define FORMAT_AUX_PAUSE_US		1000U

/*
 * The EDID's I2C addresses and layout over the AUX channel: the segment
 * pointer, the EDID itself, 128-byte blocks read in 16-byte pieces, and
 * the extension count in the first block.
 *
 * Values referenced: VESA E-DDC 1.2 (segment pointer 0x30, EDID 0x50) as
 * Linux v7.2 drivers/gpu/drm/display/drm_dp_helper.c (drm_dp_i2c_xfer) shows
 * their use over AUX.
 */
#define FORMAT_EDID_SEGMENT_ADDRESS	0x30U
#define FORMAT_EDID_ADDRESS		0x50U
#define FORMAT_EDID_BLOCK		128U
#define FORMAT_EDID_BLOCKS_MAX		4U
#define FORMAT_EDID_EXTENSIONS_AT	126U
#define FORMAT_EDID_PIECE		16U

/*
 * The link's choices: the lane counts and the rate codes, from the lowest.
 *
 * Values referenced: VESA DisplayPort 1.4 (link configuration).
 */
#define FORMAT_RATES			4U

/*
 * The single-stream calculation's constants: 8 bits for each of three colors
 * (24 bits a pixel), a scale of 100000 for its fixed-point ratios, the
 * 64-symbol transfer unit, the least and the most watermark, and the
 * frame-start symbols.
 *
 * Values referenced: Linux v7.2 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_sor_dp_watermark_sst) and NVIDIA open-gpu-kernel-modules 570.144
 * ctrl0073dp.h (the stream's watermark and blank symbol fields).
 */
#define FORMAT_DEPTH			24ULL
#define FORMAT_SCALE			100000ULL
#define FORMAT_TU			64ULL
#define FORMAT_WATERMARK_MAX		39ULL
#define FORMAT_ADJUST_NORMAL		2ULL
#define FORMAT_ADJUST_INCREASED		8ULL
#define FORMAT_MINIMUM_NORMAL		20ULL
#define FORMAT_MINIMUM_INCREASED	22ULL
#define FORMAT_HACTIVE_MIN		60ULL
#define FORMAT_HBLANK_FIXED		12ULL
#define FORMAT_VBLANK_FLOOR		40ULL

static int format_downstream_tmds_khz(const uint8_t *receiver, const uint8_t *port, uint32_t revision, uint32_t *clock_khz);
static int format_aux_transfer(const struct nvrtx_dp_aux_ops *ops, uint32_t command, uint32_t address, uint8_t *data, uint32_t *length);
static int format_i2c_write(const struct nvrtx_dp_aux_ops *ops, uint32_t address, uint8_t value);
static int format_edid_block(const struct nvrtx_dp_aux_ops *ops, uint32_t block, uint8_t *data);

/*
 * Decodes a sink's receiver capabilities: the DPCD bytes 0x000 and on, the
 * downstream port's bytes (0x080 to 0x083) and the sink count byte (0x200).
 *
 * The receiver bytes are those of the extended field (0x2200) when the sink
 * has one, which the caller reads in their place.  Returns 0, or EINVAL when
 * the bytes are too few or name no lane.
 */
int
nvrtx_dp_caps_decode(
	const uint8_t *receiver,
	size_t receiver_length,
	const uint8_t *port,
	size_t port_length,
	uint8_t sink_count,
	struct nvrtx_dp_caps *caps)
{
	uint8_t port_bytes[4];
	uint32_t lanes;
	uint32_t downstream;
	size_t index;
	int branch;

	/* Starts empty, so a refusal leaves nothing half decoded. */
	caps->revision = 0U;
	caps->max_rate = 0U;
	caps->max_lanes = 0U;
	caps->enhanced_framing = 0;
	caps->tps3 = 0;
	caps->tps4 = 0;
	caps->branch = 0;
	caps->port_type = 0U;
	caps->dfp_max_tmds_khz = 0U;
	caps->sink_count = 0U;

	/* The bytes through the downstream port field are needed. */
	if (receiver == NULL || receiver_length < FORMAT_RECEIVER_MIN)
		return EINVAL;

	/* The lanes the sink takes: its count, rounded down to one of 1, 2 or 4. */
	lanes = (uint32_t)receiver[FORMAT_LANES_AT] & FORMAT_LANES_MASK;
	if (lanes == 0U)
		return EINVAL;

	if (lanes >= 4U) {
		lanes = 4U;
	} else if (lanes == 3U) {
		lanes = 2U;
	}

	/* The revision, the highest rate and the lane count. */
	caps->revision = receiver[FORMAT_REVISION_AT];
	caps->max_rate = receiver[FORMAT_RATE_AT];
	caps->max_lanes = lanes;

	/* The framing and the training patterns the sink supports. */
	if ((receiver[FORMAT_LANES_AT] & FORMAT_ENHANCED_BIT) != 0U)
		caps->enhanced_framing = 1;
	if ((receiver[FORMAT_LANES_AT] & FORMAT_TPS3_BIT) != 0U)
		caps->tps3 = 1;
	if ((receiver[FORMAT_TPS4_AT] & FORMAT_TPS4_BIT) != 0U)
		caps->tps4 = 1;

	/* Whether a branch device (a converter, a hub) is in front of the monitor. */
	branch = 0;
	downstream = receiver[FORMAT_DOWNSTREAM_AT];
	if ((downstream & FORMAT_BRANCH_BIT) != 0U)
		branch = 1;

	caps->branch = branch;

	/* The sink count: bits 5:0 and bit 7, which stands for bit 6. */
	caps->sink_count = (uint32_t)(sink_count & FORMAT_SINK_COUNT_LOW_MASK);
	if ((sink_count & FORMAT_SINK_COUNT_HIGH_BIT) != 0U)
		caps->sink_count |= 0x40U;

	/* A sink that is not a branch has no downstream port to bound the clock. */
	if (branch == 0)
		return 0;

	/* The first downstream port's bytes, zero for those the caller did not read. */
	for (index = 0U; index < 4U; index++) {
		port_bytes[index] = 0U;
		if (port != NULL && index < port_length)
			port_bytes[index] = port[index];
	}

	caps->port_type = (uint32_t)(port_bytes[0] & FORMAT_PORT_TYPE_MASK);
	if (caps->revision < FORMAT_REVISION_PORT_CAPS)
		caps->port_type = 0U;

	/* The TMDS clock the port carries, if it is a TMDS port. */
	(void)format_downstream_tmds_khz(receiver, port_bytes, caps->revision, &caps->dfp_max_tmds_khz);

	/* Succeeded: the sink's capabilities are decoded. */
	return 0;
}

/*
 * Converts a link rate code to the link symbol clock in kHz, or 0 for a code
 * that names no rate.
 */
uint32_t
nvrtx_dp_rate_khz(
	uint32_t rate)
{
	/* The rate codes are multiples of 27 MHz. */
	if (rate == NVRTX_DP_RATE_RBR)
		return 162000U;
	if (rate == NVRTX_DP_RATE_HBR)
		return 270000U;
	if (rate == NVRTX_DP_RATE_HBR2)
		return 540000U;
	if (rate == NVRTX_DP_RATE_HBR3)
		return 810000U;

	/* A code that is no rate. */
	return 0U;
}

/*
 * Converts the resource manager's field of the source's highest rate (1 to 4)
 * to a rate code, or 0 for a field that names none.
 */
uint32_t
nvrtx_dp_source_rate(
	uint32_t max_link_rate_field)
{
	/* The field counts the rates from the lowest. */
	if (max_link_rate_field == 1U)
		return NVRTX_DP_RATE_RBR;
	if (max_link_rate_field == 2U)
		return NVRTX_DP_RATE_HBR;
	if (max_link_rate_field == 3U)
		return NVRTX_DP_RATE_HBR2;
	if (max_link_rate_field == 4U)
		return NVRTX_DP_RATE_HBR3;

	/* A field that names no rate. */
	return 0U;
}

/*
 * Lists the links that can carry a pixel clock, in the order they are tried.
 *
 * The lanes come from the most the sink takes down to one (1, 2 or 4) and,
 * for each, the rates from the lowest up to the lower of the sink's and the
 * source's.  A lower rate on more lanes is tried first: it leaves more margin
 * for a converter or a long cable.  A source rate of 0 names no rate and
 * lists nothing.  Returns how many links were listed, at most capacity.
 */
unsigned
nvrtx_dp_link_list(
	const struct nvrtx_dp_caps *caps,
	uint32_t source_rate,
	uint32_t pixel_khz,
	struct nvrtx_dp_link *list,
	unsigned capacity)
{
	static const uint32_t rates[FORMAT_RATES] = {
		NVRTX_DP_RATE_RBR, NVRTX_DP_RATE_HBR, NVRTX_DP_RATE_HBR2, NVRTX_DP_RATE_HBR3
	};
	uint32_t lanes;
	uint32_t highest;
	unsigned count;
	unsigned index;
	struct nvrtx_dp_link link;
	int carries;

	/* The highest rate both ends take. */
	highest = caps->max_rate;
	if (source_rate < highest)
		highest = source_rate;

	/* Lists, for each lane count, every rate up to the highest that carries the clock. */
	count = 0U;
	for (lanes = 4U; lanes >= 1U; lanes /= 2U) {
		/* A lane count above the sink's is not offered. */
		if (lanes > caps->max_lanes)
			continue;

		for (index = 0U; index < FORMAT_RATES; index++) {
			if (rates[index] > highest)
				break;

			link.lanes = lanes;
			link.rate = rates[index];
			carries = nvrtx_dp_link_carries(&link, pixel_khz);
			if (carries == 0)
				continue;

			if (count == capacity)
				return count;

			list[count] = link;
			count++;
		}
	}

	/* Reports how many links can carry the clock. */
	return count;
}

/*
 * Reports whether a link carries a pixel clock at 24 bits a pixel.
 *
 * The link must carry more than the pixels need: a clock that uses the whole
 * link is refused, as the stream's watermark calculation refuses it.
 */
int
nvrtx_dp_link_carries(
	const struct nvrtx_dp_link *link,
	uint32_t pixel_khz)
{
	uint64_t capacity;
	uint64_t need;

	/* The link's bits a second against the pixels' (both in thousands). */
	capacity = (uint64_t)nvrtx_dp_rate_khz(link->rate) * (uint64_t)link->lanes * 8ULL;
	need = (uint64_t)pixel_khz * FORMAT_DEPTH;

	/* A link of no rate carries nothing. */
	if (capacity == 0ULL)
		return 0;

	/* A clock that fills the link has no room for the blanking's symbols. */
	if (capacity > need)
		return 1;

	/* The link is too slow. */
	return 0;
}

/*
 * Calculates the single-stream setup of a mode on a link: the watermark and
 * the blank symbols.
 *
 * Returns 0, or ERANGE when the link cannot carry the mode (the clock fills
 * the link, the watermark is out of range, the blanking is too short for the
 * symbols it must hold, or the line is too short).
 *
 * Procedure referenced: Linux v7.2 drivers/gpu/drm/nouveau/dispnv50/disp.c
 * (nv50_sor_dp_watermark_sst).
 */
int
nvrtx_dp_stream_compute(
	const struct nvrtx_disp_timing *timing,
	const struct nvrtx_dp_link *link,
	int enhanced,
	int increased,
	struct nvrtx_dp_stream *stream)
{
	uint64_t pixel_hz;
	uint64_t rate_hz;
	uint64_t lanes;
	uint64_t hactive;
	uint64_t htotal;
	uint64_t ratio;
	uint64_t fraction;
	uint64_t watermark;
	uint64_t adjust;
	uint64_t minimum;
	uint64_t bits;
	uint64_t clocks;
	uint64_t min_hblank;
	uint64_t hblank_room;
	int64_t hblank;
	int64_t vblank;
	int64_t hblank_fixed;
	int64_t vblank_fixed;

	pixel_hz = (uint64_t)timing->clock_khz * 1000ULL;
	rate_hz = (uint64_t)nvrtx_dp_rate_khz(link->rate) * 1000ULL;
	lanes = link->lanes;
	hactive = timing->hdisplay;
	htotal = timing->htotal;

	/* A link of no rate or no lane carries nothing. */
	if (rate_hz == 0ULL || lanes == 0ULL || pixel_hz == 0ULL)
		return ERANGE;

	/* A clock that fills the link leaves no room for the blanking. */
	if (pixel_hz * FORMAT_DEPTH >= 8ULL * rate_hz * lanes)
		return ERANGE;

	/* The share of the link the pixels use, and the watermark that share asks for. */
	adjust = FORMAT_ADJUST_NORMAL;
	minimum = FORMAT_MINIMUM_NORMAL;
	if (increased != 0) {
		adjust = FORMAT_ADJUST_INCREASED;
		minimum = FORMAT_MINIMUM_INCREASED;
	}

	ratio = pixel_hz * FORMAT_DEPTH * FORMAT_SCALE / (8ULL * rate_hz * lanes);
	fraction = ratio * FORMAT_TU * (FORMAT_SCALE - ratio) / FORMAT_SCALE;
	watermark = adjust + (2ULL * (FORMAT_DEPTH * FORMAT_SCALE / (8ULL * lanes)) + fraction) / FORMAT_SCALE;

	/* A watermark the transmitter or the line cannot hold. */
	if (watermark > FORMAT_WATERMARK_MAX)
		return ERANGE;
	if (watermark > hactive * FORMAT_DEPTH / (8ULL * lanes))
		return ERANGE;

	if (watermark < minimum)
		watermark = minimum;

	/* The symbols the blanking must hold: the lanes' fill, the framing's, and the line's partial last group. */
	bits = FORMAT_DEPTH * lanes;
	if (enhanced != 0)
		bits += FORMAT_DEPTH * lanes;

	bits += 96ULL;
	if ((hactive % lanes) != 0ULL)
		bits += (lanes - hactive % lanes) * FORMAT_DEPTH;

	clocks = bits * FORMAT_SCALE / (8ULL * lanes);
	min_hblank = clocks * pixel_hz / rate_hz / FORMAT_SCALE + FORMAT_HBLANK_FIXED;

	/* A blanking too short for them, or a line too short to be steered. */
	if (htotal < hactive)
		return ERANGE;

	hblank_room = htotal - hactive;
	if (min_hblank > hblank_room)
		return ERANGE;
	if (hactive <= FORMAT_HACTIVE_MIN)
		return ERANGE;

	/* The horizontal blank's symbols, never below zero. */
	hblank_fixed = 3;
	if (lanes == 1ULL)
		hblank_fixed = 9;
	if (lanes == 2ULL)
		hblank_fixed = 6;

	hblank = (int64_t)((hblank_room - min_hblank) * rate_hz / pixel_hz) - 1 - 3 - hblank_fixed;
	if (hblank < 0)
		hblank = 0;

	/* The vertical blank's symbols, never below zero. */
	vblank = 0;
	if (hactive >= FORMAT_VBLANK_FLOOR) {
		vblank_fixed = 12;
		if (lanes == 1ULL)
			vblank_fixed = 39;
		if (lanes == 2ULL)
			vblank_fixed = 21;

		vblank = (int64_t)((hactive - FORMAT_VBLANK_FLOOR) * rate_hz / pixel_hz) - 1 - vblank_fixed;
		if (vblank < 0)
			vblank = 0;
	}

	/* Publishes the setup. */
	stream->watermark = (uint32_t)watermark;
	stream->hblank_symbols = (uint32_t)hblank;
	stream->vblank_symbols = (uint32_t)vblank;

	/* Succeeded: the mode fits the link. */
	return 0;
}

/*
 * Reports whether the lane status bytes (0x202 to 0x204) show a trained link
 * of the given lanes: clock recovery, equalization and symbol lock on each
 * lane, and the lanes aligned.
 */
int
nvrtx_dp_lanes_ok(
	const uint8_t *status,
	uint32_t lanes)
{
	uint32_t lane;
	uint32_t byte;
	uint32_t shift;
	uint32_t nibble;

	/* The lanes' status: two lanes to a byte, the first in the low nibble. */
	for (lane = 0U; lane < lanes; lane++) {
		byte = (uint32_t)status[lane / 2U];
		shift = 0U;
		if ((lane % 2U) != 0U)
			shift = 4U;

		nibble = (byte >> shift) & FORMAT_LANE_OK;
		if (nibble != FORMAT_LANE_OK)
			return 0;
	}

	/* The lanes are aligned with each other. */
	if ((status[FORMAT_LANE_STATUS_BYTES - 1U] & FORMAT_ALIGN_DONE) == 0U)
		return 0;

	/* Every lane is trained and aligned. */
	return 1;
}

/*
 * Builds the request code of an AUX transaction: native or I2C, a read or a
 * write, and whether more of the same I2C transaction follows.
 *
 * Values referenced: VESA DisplayPort 1.4 (AUX request commands) as Linux
 * v7.2 include/drm/display/drm_dp.h (DP_AUX_NATIVE_READ, DP_AUX_NATIVE_WRITE,
 * DP_AUX_I2C_READ, DP_AUX_I2C_WRITE, DP_AUX_I2C_MOT).
 */
uint32_t
nvrtx_dp_aux_command(
	int native,
	int read,
	int more)
{
	uint32_t command;

	/* A native transaction sets bit 3, a read bit 0, and an I2C one that continues bit 2. */
	command = 0U;
	if (native != 0)
		command |= 0x8U;
	if (more != 0)
		command |= 0x4U;
	if (read != 0)
		command |= 0x1U;

	/* Reports the code. */
	return command;
}

/*
 * Reads bytes from the sink's DPCD, in transactions of at most 16 bytes.
 *
 * A reply with fewer bytes than asked is followed by a read of the rest.
 * Returns 0, or the error that stopped it (EIO for a refusal or a sink that
 * stayed busy).
 */
int
nvrtx_dp_aux_read(
	const struct nvrtx_dp_aux_ops *ops,
	uint32_t address,
	uint8_t *data,
	uint32_t length)
{
	uint32_t done;
	uint32_t piece;
	uint32_t command;
	int error;

	/* Reads each piece until the bytes asked for are all there. */
	command = nvrtx_dp_aux_command(1, 1, 0);
	done = 0U;
	while (done < length) {
		piece = length - done;
		if (piece > NVRTX_DP_AUX_DATA_MAX)
			piece = NVRTX_DP_AUX_DATA_MAX;

		error = format_aux_transfer(ops, command, address + done, data + done, &piece);
		if (error != 0)
			return error;

		/* A reply of no bytes would never finish. */
		if (piece == 0U)
			return EIO;

		done += piece;
	}

	/* Succeeded: every byte was read. */
	return 0;
}

/*
 * Writes bytes to the sink's DPCD, in transactions of at most 16 bytes.
 *
 * Returns 0, or the error that stopped it.
 */
int
nvrtx_dp_aux_write(
	const struct nvrtx_dp_aux_ops *ops,
	uint32_t address,
	const uint8_t *data,
	uint32_t length)
{
	uint8_t piece_bytes[NVRTX_DP_AUX_DATA_MAX];
	uint32_t done;
	uint32_t piece;
	uint32_t asked;
	uint32_t command;
	uint32_t index;
	int error;

	/* Writes each piece until every byte is written. */
	command = nvrtx_dp_aux_command(1, 0, 0);
	done = 0U;
	while (done < length) {
		piece = length - done;
		if (piece > NVRTX_DP_AUX_DATA_MAX)
			piece = NVRTX_DP_AUX_DATA_MAX;

		for (index = 0U; index < piece; index++)
			piece_bytes[index] = data[done + index];

		asked = piece;
		error = format_aux_transfer(ops, command, address + done, piece_bytes, &piece);
		if (error != 0)
			return error;

		/* A sink that took none of the bytes, or fewer than sent, takes the rest in the next piece. */
		if (piece == 0U || piece > asked)
			return EIO;

		done += piece;
	}

	/* Succeeded: every byte was written. */
	return 0;
}

/*
 * Reads the sink's EDID over I2C through the AUX channel.
 *
 * Each 128-byte block is read in 16-byte pieces after the segment (for the
 * blocks past the second) and the offset are written, and the transaction is
 * ended with an address-only one.  The blocks read are the first and as many
 * extensions as it names, at most four, and as many as capacity holds.
 * Returns 0 with the bytes and their count, or the error that stopped it.
 */
int
nvrtx_dp_edid_read(
	const struct nvrtx_dp_aux_ops *ops,
	uint8_t *edid,
	uint32_t capacity,
	uint32_t *length)
{
	uint32_t blocks;
	uint32_t block;
	int error;

	/* Nothing is read until a block is. */
	*length = 0U;

	/* The first block, which names how many more there are. */
	if (capacity < FORMAT_EDID_BLOCK)
		return ENOSPC;

	error = format_edid_block(ops, 0U, edid);
	if (error != 0)
		return error;

	blocks = 1U + (uint32_t)edid[FORMAT_EDID_EXTENSIONS_AT];
	if (blocks > FORMAT_EDID_BLOCKS_MAX)
		blocks = FORMAT_EDID_BLOCKS_MAX;

	/* The blocks the buffer has room for. */
	if (blocks > capacity / FORMAT_EDID_BLOCK)
		blocks = capacity / FORMAT_EDID_BLOCK;

	/* The extension blocks. */
	for (block = 1U; block < blocks; block++) {
		error = format_edid_block(ops, block, edid + block * FORMAT_EDID_BLOCK);
		if (error != 0)
			return error;
	}

	/* Succeeded: the blocks are read. */
	*length = blocks * FORMAT_EDID_BLOCK;
	return 0;
}

/*
 * Builds the training control's words for a link: what to set (the lanes, the
 * rate and, when asked, the enhanced framing, with the repeaters trained) and
 * its lane count and rate code, the target being the sink itself.
 *
 * A link of no lanes takes the link down.
 */
void
nvrtx_dp_train_words(
	const struct nvrtx_dp_link *link,
	int enhanced,
	uint32_t *command,
	uint32_t *data)
{
	/* Sets the lane count and the rate, and trains the repeaters on the way. */
	*command = NVRTX_DP_TRAIN_SET_LANES | NVRTX_DP_TRAIN_SET_RATE | NVRTX_DP_TRAIN_REPEATER;
	if (enhanced != 0)
		*command |= NVRTX_DP_TRAIN_SET_ENHANCED;

	/* The lane count in the low byte and the rate code above it; the sink is target 0. */
	*data = link->lanes | (link->rate << NVRTX_DP_TRAIN_RATE_SHIFT);
}

/*
 * Works out the TMDS clock a branch device's first port carries.
 *
 * A sink older than 1.1 has no port bytes and carries 165 MHz when it is a
 * TMDS converter; a newer one names the port's type in its first byte: DVI
 * (the clock in 2.5 MHz steps in the second byte when the detail is there,
 * else 165 MHz), HDMI and dual-mode (the same, else 300 MHz).  Any other
 * port leaves the clock to the link.  Returns 1 when a clock was found.
 */
static int
format_downstream_tmds_khz(
	const uint8_t *receiver,
	const uint8_t *port,
	uint32_t revision,
	uint32_t *clock_khz)
{
	uint32_t type;
	int detailed;

	*clock_khz = 0U;

	/* A sink before 1.1 has no port bytes: its type is in the receiver bytes. */
	if (revision < FORMAT_REVISION_PORT_CAPS) {
		if ((receiver[FORMAT_DOWNSTREAM_AT] & FORMAT_DOWNSTREAM_TYPE_MASK) == FORMAT_DOWNSTREAM_TYPE_TMDS) {
			*clock_khz = FORMAT_TMDS_DVI_KHZ;
			return 1;
		}

		return 0;
	}

	/* Whether the port bytes carry the detail. */
	detailed = 0;
	if ((receiver[FORMAT_DOWNSTREAM_AT] & FORMAT_DETAILED_BIT) != 0U)
		detailed = 1;

	/* The port's type decides the clock. */
	type = (uint32_t)(port[0] & FORMAT_PORT_TYPE_MASK);
	if (type == FORMAT_PORT_DVI) {
		*clock_khz = FORMAT_TMDS_DVI_KHZ;
		if (detailed != 0)
			*clock_khz = (uint32_t)port[1] * FORMAT_TMDS_STEP_KHZ;

		return 1;
	}

	if (type == FORMAT_PORT_HDMI || type == FORMAT_PORT_DUAL_MODE) {
		*clock_khz = FORMAT_TMDS_HDMI_KHZ;
		if (detailed != 0)
			*clock_khz = (uint32_t)port[1] * FORMAT_TMDS_STEP_KHZ;

		return 1;
	}

	/* A DisplayPort or analog port leaves the clock to the link. */
	return 0;
}

/*
 * Runs one AUX transaction, asking again after a defer.
 *
 * A defer is asked again after a pause, up to seven more times; a refusal, or
 * a sink that stayed busy, is EIO.  *length is the bytes to move and is set to
 * the bytes that moved.
 */
static int
format_aux_transfer(
	const struct nvrtx_dp_aux_ops *ops,
	uint32_t command,
	uint32_t address,
	uint8_t *data,
	uint32_t *length)
{
	uint32_t asked;
	uint32_t reply;
	unsigned attempt;
	int error;

	asked = *length;

	/* Asks, and asks again while the sink defers. */
	for (attempt = 0U; attempt <= FORMAT_AUX_RETRIES; attempt++) {
		*length = asked;
		reply = NVRTX_DP_REPLY_NACK;
		error = ops->transfer(ops->context, command, address, data, length, &reply);
		if (error != 0)
			return error;

		/* An acknowledgement ends it. */
		if (reply == NVRTX_DP_REPLY_ACK)
			return 0;

		/* Only a defer is asked again; a refusal is the sink's answer. */
		if (reply != NVRTX_DP_REPLY_DEFER && reply != NVRTX_DP_REPLY_I2C_DEFER)
			return EIO;

		ops->pause_us(ops->context, FORMAT_AUX_PAUSE_US);
	}

	/* The sink deferred every time. */
	return EIO;
}

/*
 * Writes one byte to an I2C device through the AUX channel, ready for the
 * read that follows: the transaction is left open (more to come).
 */
static int
format_i2c_write(
	const struct nvrtx_dp_aux_ops *ops,
	uint32_t address,
	uint8_t value)
{
	uint32_t command;
	uint32_t length;
	int error;

	/* A one-byte I2C write that continues. */
	command = nvrtx_dp_aux_command(0, 0, 1);
	length = 1U;
	error = format_aux_transfer(ops, command, address, &value, &length);
	if (error != 0)
		return error;

	/* A sink that took no byte did not set the pointer. */
	if (length != 1U)
		return EIO;

	/* Succeeded: the byte is written. */
	return 0;
}

/*
 * Reads one 128-byte EDID block.
 *
 * The segment pointer is written for the blocks past the second, then the
 * offset, then the block is read in 16-byte pieces (a short reply is followed
 * by a read of the rest), and an address-only transaction ends it.
 */
static int
format_edid_block(
	const struct nvrtx_dp_aux_ops *ops,
	uint32_t block,
	uint8_t *data)
{
	uint32_t command;
	uint32_t piece;
	uint32_t done;
	uint32_t length;
	int error;

	/* The segment pointer for a block in the second 256 bytes. */
	if (block >= 2U) {
		error = format_i2c_write(ops, FORMAT_EDID_SEGMENT_ADDRESS, (uint8_t)(block / 2U));
		if (error != 0)
			return error;
	}

	/* The offset of the block's first byte in its segment. */
	error = format_i2c_write(ops, FORMAT_EDID_ADDRESS, (uint8_t)((block % 2U) * FORMAT_EDID_BLOCK));
	if (error != 0)
		return error;

	/* The block, in pieces; a short reply is followed by the rest. */
	command = nvrtx_dp_aux_command(0, 1, 1);
	done = 0U;
	while (done < FORMAT_EDID_BLOCK) {
		piece = FORMAT_EDID_PIECE;
		if (piece > FORMAT_EDID_BLOCK - done)
			piece = FORMAT_EDID_BLOCK - done;

		error = format_aux_transfer(ops, command, FORMAT_EDID_ADDRESS, data + done, &piece);
		if (error != 0)
			return error;

		/* A reply of no bytes would never finish. */
		if (piece == 0U)
			return EIO;

		done += piece;
	}

	/* The address-only transaction that ends the read. */
	command = nvrtx_dp_aux_command(0, 1, 0);
	length = 0U;
	error = format_aux_transfer(ops, command, FORMAT_EDID_ADDRESS, data, &length);
	if (error != 0)
		return error;

	/* Succeeded: the block is read. */
	return 0;
}
