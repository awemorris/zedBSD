/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DisplayPort sinks and their link (see dp.h).
 *
 * The sink's receiver capabilities are its first sixteen DPCD bytes; a
 * DisplayPort 1.3 or later sink may keep truer ones at 0x2200 and says
 * so.  A link is chosen with every lane both ends take and the lowest
 * standard rate that carries the stream's data, so the PHY runs as slow
 * as it can.  A training that fails is tried again on the next lower
 * rate, then on half the lanes.
 *
 * Link training follows DisplayPort 1.4: the sink is told the link, the
 * source sends training pattern 1 with scrambling off and every lane at
 * its lowest swing, and the source moves each lane's swing and
 * pre-emphasis to what the sink asks until every lane's clock recovered;
 * then the source sends the equalization pattern (4 when both ends have
 * it, else 3, else 2) and again follows the sink's requests until every
 * lane is equalized, its symbols locked and the lanes aligned.
 */

#include "dp.h"
#include <kern/kcrt.h>

#include <uapi/errno.h>

/* Marks a parameter the function receives but does not need. */
#ifndef UNUSED_PARAMETER
#define UNUSED_PARAMETER(parameter) ((void)(parameter))
#endif

/*
 * The DPCD registers link training and the capabilities use: the
 * revision, the highest link rate, the lane count (TPS3 in bit 6,
 * enhanced framing in bit 7), the downspread byte (TPS4 in bit 7), the
 * downstream port present bit, the training read interval (bits 6:0,
 * extended capabilities present in bit 7) and the extended capabilities;
 * the link rate and lane count set (enhanced framing in bit 7), the
 * training pattern set (scrambling off in bit 5, pattern 4 coded 7), the
 * lanes' training settings, the downspread control and the channel
 * coding (8b/10b 1); the lanes' status (clock recovered, equalized,
 * symbols locked, a nibble a lane), the interlane alignment, the adjust
 * requests (swing in bits 1:0 and pre-emphasis in bits 3:2 of a lane's
 * nibble); the sink's power (D0 1, D3 2).
 *
 * Values referenced: VESA DisplayPort 1.4 (the DPCD), as Linux v6.8.12
 * include/drm/display/drm_dp.h names them (DP_DPCD_REV, DP_DPCD_REV_14,
 * DP_MAX_LINK_RATE, DP_MAX_LANE_COUNT, DP_MAX_LANE_COUNT_MASK,
 * DP_TPS3_SUPPORTED, DP_ENHANCED_FRAME_CAP, DP_MAX_DOWNSPREAD,
 * DP_TPS4_SUPPORTED, DP_DOWNSTREAMPORT_PRESENT, DP_DWN_STRM_PORT_PRESENT,
 * DP_TRAINING_AUX_RD_INTERVAL, DP_TRAINING_AUX_RD_MASK,
 * DP_EXTENDED_RECEIVER_CAP_FIELD_PRESENT, DP_DP13_DPCD_REV,
 * DP_LINK_BW_SET, DP_LINK_BW_1_62, DP_LINK_BW_2_7, DP_LINK_BW_5_4,
 * DP_LINK_BW_8_1, DP_LANE_COUNT_SET, DP_LANE_COUNT_ENHANCED_FRAME_EN,
 * DP_TRAINING_PATTERN_SET, DP_TRAINING_PATTERN_1 to 4,
 * DP_LINK_SCRAMBLING_DISABLE, DP_TRAINING_LANE0_SET, DP_DOWNSPREAD_CTRL,
 * DP_SET_ANSI_8B10B, DP_LANE0_1_STATUS, DP_LANE_CR_DONE,
 * DP_LANE_CHANNEL_EQ_DONE, DP_LANE_SYMBOL_LOCKED,
 * DP_INTERLANE_ALIGN_DONE, DP_ADJUST_REQUEST_LANE0_1, DP_SET_POWER,
 * DP_SET_POWER_D0, DP_SET_POWER_D3, DP_LINK_STATUS_SIZE).
 */
#define XE_DPCD_REVISION		0x000U
#define XE_DPCD_REVISION_14		0x14U
#define XE_DPCD_MAX_RATE		0x001U
#define XE_DPCD_MAX_LANES		0x002U
#define XE_DPCD_LANES_MASK		0x1fU
#define XE_DPCD_TPS3			0x40U
#define XE_DPCD_ENHANCED		0x80U
#define XE_DPCD_DOWNSPREAD		0x003U
#define XE_DPCD_TPS4			0x80U
#define XE_DPCD_DOWNSTREAM		0x005U
#define XE_DPCD_DOWNSTREAM_PRESENT	0x01U
#define XE_DPCD_READ_INTERVAL		0x00eU
#define XE_DPCD_READ_INTERVAL_MASK	0x7fU
#define XE_DPCD_EXTENDED_PRESENT	0x80U
#define XE_DPCD_EXTENDED		0x2200U
#define XE_DPCD_RATE_SET		0x100U
#define XE_DPCD_LANES_SET		0x101U
#define XE_DPCD_RATE_SELECT		0x115U
#define XE_DPCD_SOURCE_OUI		0x300U
#define XE_DPCD_RATE_RBR		0x06U
#define XE_DPCD_RATE_HBR		0x0aU
#define XE_DPCD_RATE_HBR2		0x14U
#define XE_DPCD_RATE_HBR3		0x1eU
#define XE_DPCD_LANES_ENHANCED		0x80U
#define XE_DPCD_PATTERN_SET		0x102U
#define XE_DPCD_PATTERN_OFF		0x00U
#define XE_DPCD_PATTERN_TPS4		0x07U
#define XE_DPCD_SCRAMBLING_OFF		0x20U
#define XE_DPCD_LANE_SET		0x103U
#define XE_DPCD_DOWNSPREAD_SET		0x107U
#define XE_DPCD_CODING_8B10B		0x01U
#define XE_DPCD_STATUS			0x202U
#define XE_DPCD_STATUS_BYTES		6U
#define XE_DPCD_CR_DONE			0x01U
#define XE_DPCD_EQ_DONE			0x02U
#define XE_DPCD_SYMBOL_LOCKED		0x04U
#define XE_DPCD_ALIGN_AT		2U
#define XE_DPCD_ALIGN_DONE		0x01U
#define XE_DPCD_ADJUST_AT		4U
#define XE_DPCD_POWER			0x600U
#define XE_DPCD_POWER_D0		0x01U
#define XE_DPCD_POWER_D3		0x02U

/*
 * An eDP sink's table lists rates in units of 200 kHz of the lane's bit
 * rate; the driver keeps a rate as the symbol rate in kHz, a tenth of the
 * bit rate (8b/10b, 8 bits of 10), so a table value is 20 kHz a step.
 * The source OUI is three bytes (00-AA-01).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_edp_set_sink_rates():
 * the table's value times 200 over 10; intel_dp_init_source_oui(): the
 * OUI 00-AA-01) and Linux v6.8.12 include/drm/display/drm_dp.h
 * (DP_LANE_COUNT_SET, DP_LINK_RATE_SET, DP_SOURCE_OUI).
 */
#define XE_DP_EDP_RATE_UNIT		20U
#define XE_DP_OUI_BYTES			3U

/*
 * The 8b/10b link rates in kHz (the lane's symbol rate times ten): RBR,
 * HBR, HBR2 and HBR3, the rates a DisplayPort sink's highest rate code
 * names.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_set_dpcd_sink_rates():
 * dp_rates).
 */
#define XE_DP_RATES			4U

/*
 * The training loops: clock recovery tried at most 10 times on a
 * DisplayPort 1.4 sink and 80 times on an older one, the same swing at
 * most 5 times; equalization at most 5 times.  The waits before reading
 * the status: 100 microseconds for clock recovery on a 1.4 sink or with
 * no interval code, 400 for equalization with none, else the code times
 * 4 ms.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_link_training.c
 * (intel_dp_link_training_clock_recovery(): max_cr_tries 10 and 80,
 * voltage_tries 5; intel_dp_link_training_channel_equalization(): 5) and
 * Linux v6.8.12 drivers/gpu/drm/display/drm_dp_helper.c
 * (__8b10b_clock_recovery_delay_us(), __8b10b_channel_eq_delay_us(),
 * __read_delay()).
 */
#define XE_DP_CR_TRIES_14		10U
#define XE_DP_CR_TRIES_OLD		80U
#define XE_DP_SAME_SWING_TRIES		5U
#define XE_DP_EQ_TRIES			5U
#define XE_DP_CR_DELAY_US		100U
#define XE_DP_EQ_DELAY_US		400U
#define XE_DP_INTERVAL_US		4000U

/*
 * The source's highest swing and pre-emphasis: level 3 each, the two
 * together at most 3.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_ddi.c (intel_ddi_dp_preemph_max():
 * level 3; intel_ddi_dp_voltage_max(): the last of the ten entries of the
 * C10/C20 DisplayPort tables, swing 3) and Linux v6.8.12
 * include/drm/display/drm_dp_helper.h (dp_voltage_max()).
 */
#define XE_DP_LEVEL_MAX			3U

/*
 * The M/N ratios: N fixed at 0x8000000 for data and 0x80000 for the link
 * (as the firmware sets them), both reduced to 24 bits, a transfer unit
 * of 64; 8b/10b carries 80 % of the symbol rate.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_link_compute_m_n(),
 * compute_m_n(), intel_reduce_m_n_ratio()) and intel_display_regs.h
 * (DATA_LINK_M_N_MASK); Linux 6.12.5
 * drivers/gpu/drm/display/drm_dp_helper.c (drm_dp_max_dprx_data_rate(),
 * drm_dp_bw_channel_coding_efficiency(): 800000).
 */
#define XE_DP_DATA_N			0x8000000U
#define XE_DP_LINK_N			0x80000U
#define XE_DP_M_N_MASK			0x00ffffffU
#define XE_DP_TU			64U

/*
 * The standard rates in kHz, slowest first.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (dp_rates).
 */
static const uint32_t xe_dp_rates[XE_DP_RATES] = {
	162000U, 270000U, 540000U, 810000U
};

static int xe_dp_lane_status(const uint8_t *status, unsigned lane, unsigned bits);
static int xe_dp_clock_recovered(const uint8_t *status, unsigned lanes);
static int xe_dp_equalized(const uint8_t *status, unsigned lanes);
static void xe_dp_adjust(const uint8_t *status, unsigned lanes, uint8_t *lane_set);
static int xe_dp_swing_maxed(const uint8_t *lane_set, unsigned lanes);
static unsigned xe_dp_cr_delay(const struct xe_dp_sink *sink);
static unsigned xe_dp_eq_delay(const struct xe_dp_sink *sink);
static int xe_dp_fits(const struct xe_dp_sink *sink, const struct xe_dp_source *source, uint32_t rate_khz, unsigned lanes, uint32_t pixel_khz, unsigned bpp);
static void xe_dp_ratio(uint32_t m, uint32_t n, uint32_t constant_n, uint32_t *ratio_m, uint32_t *ratio_n);
static uint32_t xe_dp_rate_of_code(unsigned code);
static int xe_dp_decode(const uint8_t *caps, struct xe_dp_sink *sink);

/*
 * Reads the sink's capabilities and wakes it.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/display/
 * drm_dp_helper.c (drm_dp_read_dpcd_caps(),
 * drm_dp_read_extended_dpcd_caps(): the extended capabilities kept unless
 * their revision is below the base one) and Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_set_power()).
 */
int
drv_xe_dp_sink_read(
	const struct xe_dp_train_ops *ops,
	void *context,
	struct xe_dp_sink *sink)
{
	uint8_t caps[XE_DP_CAPS_BYTES];
	uint8_t extended[XE_DP_CAPS_BYTES];
	int error;

	/* The base capabilities. */
	error = ops->dpcd(context, 0, XE_DPCD_REVISION, caps, XE_DP_CAPS_BYTES);
	if (error != 0)
		return error;

	/* The extended ones replace them when the sink has them and their revision is no older. */
	if ((caps[XE_DPCD_READ_INTERVAL] & XE_DPCD_EXTENDED_PRESENT) != 0U) {
		error = ops->dpcd(context, 0, XE_DPCD_EXTENDED, extended, XE_DP_CAPS_BYTES);
		if (error == 0 && extended[XE_DPCD_REVISION] >= caps[XE_DPCD_REVISION])
			kern_memcpy(caps, extended, XE_DP_CAPS_BYTES);
	}

	/* What they say. */
	error = drv_xe_dp_sink_parse(caps, sink);
	if (error != 0)
		return error;

	/* The sink awake. */
	error = drv_xe_dp_sink_power(ops, context, 1);
	if (error != 0)
		return error;

	/* Succeeded: the sink's capabilities. */
	return 0;
}

/*
 * Decodes the capabilities: the revision, the highest rate, the lanes,
 * the patterns, enhanced framing, a branch device, the read interval.
 */
int
drv_xe_dp_sink_parse(
	const uint8_t *caps,
	struct xe_dp_sink *sink)
{
	int error;

	error = xe_dp_decode(caps, sink);
	if (error != 0)
		return error;

	/* A rate code that names no rate answered nothing real. */
	if (sink->max_rate_khz == 0U)
		return EIO;

	/* Succeeded: the sink's capabilities. */
	return 0;
}

/*
 * Decodes what the capabilities say apart from the table of rates: the
 * revision, the highest rate by its code (0 when the code names none),
 * the lanes, the patterns, enhanced framing, a branch device, the read
 * interval.  Returns 0, or EIO for a revision of 0 or no lane.
 */
static int
xe_dp_decode(
	const uint8_t *caps,
	struct xe_dp_sink *sink)
{
	kern_memset(sink, 0, sizeof(*sink));
	kern_memcpy(sink->caps, caps, XE_DP_CAPS_BYTES);

	/* A sink without a revision or a lane answered nothing real. */
	sink->revision = caps[XE_DPCD_REVISION];
	sink->max_lanes = caps[XE_DPCD_MAX_LANES] & XE_DPCD_LANES_MASK;
	if (sink->revision == 0U || sink->max_lanes == 0U)
		return EIO;
	if (sink->max_lanes > XE_DP_LANES_MAX)
		sink->max_lanes = XE_DP_LANES_MAX;

	/* The highest rate by its code: a code past HBR3 (the 128b/132b sinks report HBR3 here) is HBR3. */
	sink->max_rate_khz = xe_dp_rate_of_code(caps[XE_DPCD_MAX_RATE]);

	/* The patterns, the framing, a branch device and the interval. */
	if ((caps[XE_DPCD_MAX_LANES] & XE_DPCD_TPS3) != 0U)
		sink->tps3 = 1U;
	if ((caps[XE_DPCD_DOWNSPREAD] & XE_DPCD_TPS4) != 0U)
		sink->tps4 = 1U;
	if ((caps[XE_DPCD_MAX_LANES] & XE_DPCD_ENHANCED) != 0U)
		sink->enhanced_framing = 1U;
	if ((caps[XE_DPCD_DOWNSTREAM] & XE_DPCD_DOWNSTREAM_PRESENT) != 0U)
		sink->branch = 1U;
	sink->read_interval = caps[XE_DPCD_READ_INTERVAL] & XE_DPCD_READ_INTERVAL_MASK;

	/* Succeeded: the sink's capabilities. */
	return 0;
}

/*
 * Reports a stream's data rate: the effective data rate with no overhead
 * beyond 8b/10b, rounded up.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_effective_data_rate()
 * with the overhead of a link without FEC, intel_dp_bw_fec_overhead()).
 */
uint32_t
drv_xe_dp_stream_rate(
	uint32_t pixel_khz,
	unsigned bpp)
{
	/* Succeeded: the bytes a second the stream needs, in thousands. */
	return (uint32_t)(((uint64_t)pixel_khz * bpp + 7U) / 8U);
}

/*
 * Reports what a link carries: the symbol rate of every lane, 80 % of
 * it data, in bytes.
 *
 * Procedure referenced: Linux 6.12.5
 * drivers/gpu/drm/display/drm_dp_helper.c (drm_dp_max_dprx_data_rate()).
 */
uint32_t
drv_xe_dp_link_rate(
	uint32_t rate_khz,
	unsigned lanes)
{
	/* Succeeded: rate times ten times lanes times 0.8, over eight bits. */
	return (uint32_t)(((uint64_t)rate_khz * 10U * lanes * 800000U) / (1000000U * 8U));
}

/*
 * Chooses the link: every lane both ends take, the lowest rate that
 * carries the stream.
 */
int
drv_xe_dp_link_choose(
	const struct xe_dp_sink *sink,
	const struct xe_dp_source *source,
	uint32_t pixel_khz,
	unsigned bpp,
	struct xe_dp_link *link)
{
	unsigned lanes;
	unsigned index;

	/* The lanes both ends take, as a power of two. */
	lanes = sink->max_lanes;
	if (lanes > source->max_lanes)
		lanes = source->max_lanes;
	if (lanes >= 4U) {
		lanes = 4U;
	} else if (lanes >= 2U) {
		lanes = 2U;
	} else if (lanes == 0U) {
		return ENOSPC;
	}

	/* The slowest rate that carries it. */
	for (index = 0U; index < XE_DP_RATES; index++) {
		if (!xe_dp_fits(sink, source, xe_dp_rates[index], lanes, pixel_khz, bpp))
			continue;
		link->rate_khz = xe_dp_rates[index];
		link->lanes = lanes;
		link->rate_select = 0U;
		return 0;
	}

	/* No link carries the stream. */
	return ENOSPC;
}

/*
 * Chooses the link after a failed training: one rate lower, or half the
 * lanes at the highest rate both ends take.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_link_training.c
 * (intel_dp_get_link_train_fallback_values(): a lower rate first, then
 * fewer lanes at the highest rate).
 */
int
drv_xe_dp_link_fallback(
	const struct xe_dp_sink *sink,
	const struct xe_dp_source *source,
	uint32_t pixel_khz,
	unsigned bpp,
	struct xe_dp_link *link)
{
	unsigned lanes;
	unsigned index;

	/* The next lower rate with the same lanes, when it still carries the stream. */
	for (index = 1U; index < XE_DP_RATES; index++) {
		if (xe_dp_rates[index] != link->rate_khz)
			continue;
		if (xe_dp_fits(sink, source, xe_dp_rates[index - 1U], link->lanes, pixel_khz, bpp)) {
			link->rate_khz = xe_dp_rates[index - 1U];
			return 0;
		}
		break;
	}

	/* Half the lanes, from the highest rate down. */
	lanes = link->lanes / 2U;
	if (lanes == 0U)
		return ENOSPC;
	for (index = XE_DP_RATES; index-- > 0U;) {
		if (!xe_dp_fits(sink, source, xe_dp_rates[index], lanes, pixel_khz, bpp))
			continue;
		link->rate_khz = xe_dp_rates[index];
		link->lanes = lanes;
		return 0;
	}

	/* Nothing smaller carries the stream. */
	return ENOSPC;
}

/*
 * Works out the M/N: data M/N the stream's data rate over the link's,
 * link M/N the pixel clock over the link symbol clock, each with its
 * fixed N.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c (intel_link_compute_m_n())
 * and intel_dp.c (intel_dp_link_symbol_clock()).
 */
void
drv_xe_dp_m_n(
	unsigned bpp,
	unsigned lanes,
	uint32_t pixel_khz,
	uint32_t rate_khz,
	struct xe_dp_m_n *m_n)
{
	uint32_t data_m;
	uint32_t data_n;

	/* The stream's data rate and the link's, in kB/s. */
	data_m = drv_xe_dp_stream_rate(pixel_khz, bpp);
	data_n = drv_xe_dp_link_rate(rate_khz, lanes);

	/* The two ratios; the link symbol clock of 8b/10b is the rate itself (ten bits a symbol). */
	m_n->tu = XE_DP_TU;
	xe_dp_ratio(data_m, data_n, XE_DP_DATA_N, &m_n->data_m, &m_n->data_n);
	xe_dp_ratio(pixel_khz, rate_khz, XE_DP_LINK_N, &m_n->link_m, &m_n->link_n);
}

/* Reports the DPCD code of a standard rate. */
unsigned
drv_xe_dp_rate_code(
	uint32_t rate_khz)
{
	/* Each standard rate's code. */
	switch (rate_khz) {
	case 162000U:
		return XE_DPCD_RATE_RBR;
	case 270000U:
		return XE_DPCD_RATE_HBR;
	case 540000U:
		return XE_DPCD_RATE_HBR2;
	case 810000U:
		return XE_DPCD_RATE_HBR3;
	default:
		break;
	}

	/* A rate the DPCD has no code for. */
	return 0U;
}

/*
 * Trains the link.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_link_training.c
 * (intel_dp_prepare_link_train(), intel_dp_link_training_set_mode(),
 * intel_dp_reset_link_train(), intel_dp_link_training_clock_recovery(),
 * intel_dp_training_pattern(), intel_dp_link_training_channel_equalization(),
 * intel_dp_adjust_request_changed(), intel_dp_link_max_vswing_reached()).
 */
int
drv_xe_dp_train(
	const struct xe_dp_train_ops *ops,
	void *context,
	const struct xe_dp_sink *sink,
	const struct xe_dp_link *link,
	uint8_t *lane_set)
{
	uint8_t bytes[1U + XE_DP_LANES_MAX];
	uint8_t status[XE_DPCD_STATUS_BYTES];
	uint8_t old_adjust[2];
	unsigned max_tries;
	unsigned same_swing;
	unsigned tries;
	unsigned source_pattern;
	unsigned sink_pattern;
	unsigned lane;
	int maxed;
	int error;

	/* A link the DPCD can name: by a rate code, or by an index in the eDP sink's table. */
	if (link->lanes == 0U || link->lanes > XE_DP_LANES_MAX)
		return EINVAL;
	if (link->rate_select > XE_DP_EDP_RATES)
		return EINVAL;
	if (link->rate_select == 0U && drv_xe_dp_rate_code(link->rate_khz) == 0U)
		return EINVAL;

	/* Every lane from the lowest setting, and the source on pattern 1. */
	for (lane = 0U; lane < XE_DP_LANES_MAX; lane++)
		lane_set[lane] = 0U;
	error = ops->levels(context, lane_set, link->lanes);
	if (error != 0)
		return error;
	error = ops->pattern(context, XE_DP_PATTERN_1);
	if (error != 0)
		return error;

	/* The link in the sink: its rate and lanes, no downspread, 8b/10b. */
	bytes[1] = (uint8_t)link->lanes;
	if (sink->enhanced_framing)
		bytes[1] |= XE_DPCD_LANES_ENHANCED;
	if (link->rate_select != 0U) {
		/* The rate by its table index: the lanes first, then the index, and the rate code is not written. */
		error = ops->dpcd(context, 1, XE_DPCD_LANES_SET, &bytes[1], 1U);
		if (error != 0)
			return error;
		bytes[0] = (uint8_t)(link->rate_select - 1U);
		error = ops->dpcd(context, 1, XE_DPCD_RATE_SELECT, bytes, 1U);
		if (error != 0)
			return error;
	} else {
		bytes[0] = (uint8_t)drv_xe_dp_rate_code(link->rate_khz);
		error = ops->dpcd(context, 1, XE_DPCD_RATE_SET, bytes, 2U);
		if (error != 0)
			return error;
	}
	bytes[0] = 0U;
	bytes[1] = XE_DPCD_CODING_8B10B;
	error = ops->dpcd(context, 1, XE_DPCD_DOWNSPREAD_SET, bytes, 2U);
	if (error != 0)
		return error;

	/* Pattern 1 with scrambling off, and the lanes' settings, in the sink. */
	bytes[0] = XE_DP_PATTERN_1 | XE_DPCD_SCRAMBLING_OFF;
	for (lane = 0U; lane < link->lanes; lane++)
		bytes[1U + lane] = lane_set[lane];
	error = ops->dpcd(context, 1, XE_DPCD_PATTERN_SET, bytes, 1U + link->lanes);
	if (error != 0)
		return error;

	/* Clock recovery: follow the sink's requests until every lane's clock recovered. */
	max_tries = XE_DP_CR_TRIES_OLD;
	if (sink->revision >= XE_DPCD_REVISION_14)
		max_tries = XE_DP_CR_TRIES_14;
	same_swing = 1U;
	maxed = 0;
	old_adjust[0] = 0U;
	old_adjust[1] = 0U;
	for (tries = 0U; tries < max_tries; tries++) {
		ops->delay_us(context, xe_dp_cr_delay(sink));
		error = ops->dpcd(context, 0, XE_DPCD_STATUS, status, XE_DPCD_STATUS_BYTES);
		if (error != 0)
			return error;
		if (xe_dp_clock_recovered(status, link->lanes))
			break;

		/* The same swing too often, or the highest reached: the clock does not recover here. */
		if (same_swing == XE_DP_SAME_SWING_TRIES || maxed)
			return EIO;

		/* The settings the sink asks for, at both ends. */
		xe_dp_adjust(status, link->lanes, lane_set);
		error = ops->levels(context, lane_set, link->lanes);
		if (error != 0)
			return error;
		error = ops->dpcd(context, 1, XE_DPCD_LANE_SET, lane_set, link->lanes);
		if (error != 0)
			return error;

		/* Counts the tries on an unchanged request. */
		if (status[XE_DPCD_ADJUST_AT] == old_adjust[0] && status[XE_DPCD_ADJUST_AT + 1U] == old_adjust[1]) {
			same_swing++;
		} else {
			same_swing = 1U;
		}
		old_adjust[0] = status[XE_DPCD_ADJUST_AT];
		old_adjust[1] = status[XE_DPCD_ADJUST_AT + 1U];
		if (xe_dp_swing_maxed(lane_set, link->lanes))
			maxed = 1;
	}
	if (tries == max_tries)
		return EIO;

	/* Equalization's pattern: 4 when the sink has it (scrambled), else 3, else 2. */
	source_pattern = XE_DP_PATTERN_2;
	sink_pattern = XE_DP_PATTERN_2 | XE_DPCD_SCRAMBLING_OFF;
	if (sink->tps4) {
		source_pattern = XE_DP_PATTERN_4;
		sink_pattern = XE_DPCD_PATTERN_TPS4;
	} else if (sink->tps3) {
		source_pattern = XE_DP_PATTERN_3;
		sink_pattern = XE_DP_PATTERN_3 | XE_DPCD_SCRAMBLING_OFF;
	}
	error = ops->pattern(context, source_pattern);
	if (error != 0)
		return error;
	bytes[0] = (uint8_t)sink_pattern;
	for (lane = 0U; lane < link->lanes; lane++)
		bytes[1U + lane] = lane_set[lane];
	error = ops->dpcd(context, 1, XE_DPCD_PATTERN_SET, bytes, 1U + link->lanes);
	if (error != 0)
		return error;

	/* Equalization: follow the sink's requests until the lanes are equalized and aligned. */
	for (tries = 0U; tries < XE_DP_EQ_TRIES; tries++) {
		ops->delay_us(context, xe_dp_eq_delay(sink));
		error = ops->dpcd(context, 0, XE_DPCD_STATUS, status, XE_DPCD_STATUS_BYTES);
		if (error != 0)
			return error;

		/* The clock must still be there. */
		if (!xe_dp_clock_recovered(status, link->lanes))
			return EIO;
		if (xe_dp_equalized(status, link->lanes))
			return 0;

		/* The settings the sink asks for, at both ends. */
		xe_dp_adjust(status, link->lanes, lane_set);
		error = ops->levels(context, lane_set, link->lanes);
		if (error != 0)
			return error;
		error = ops->dpcd(context, 1, XE_DPCD_LANE_SET, lane_set, link->lanes);
		if (error != 0)
			return error;
	}

	/* The channel did not equalize. */
	return EIO;
}

/*
 * Ends the training: the sink's pattern off, then the source's normal
 * data.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_link_training.c
 * (intel_dp_stop_link_train()).
 */
int
drv_xe_dp_train_end(
	const struct xe_dp_train_ops *ops,
	void *context)
{
	uint8_t off;
	int error;

	/* The sink stops looking for the pattern. */
	off = XE_DPCD_PATTERN_OFF;
	error = ops->dpcd(context, 1, XE_DPCD_PATTERN_SET, &off, 1U);
	if (error != 0)
		return error;

	/* The source sends pixel data. */
	error = ops->pattern(context, XE_DP_PATTERN_NORMAL);
	if (error != 0)
		return error;

	/* Succeeded: the link carries the stream. */
	return 0;
}

/*
 * Puts the sink to sleep or wakes it.  A sink coming out of D3 may not
 * answer at first, so waking is tried three times a millisecond apart.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_set_power()).
 */
int
drv_xe_dp_sink_power(
	const struct xe_dp_train_ops *ops,
	void *context,
	int on)
{
	uint8_t state;
	unsigned tries;
	int error;

	/* Sleep is one write. */
	if (!on) {
		state = XE_DPCD_POWER_D3;
		error = ops->dpcd(context, 1, XE_DPCD_POWER, &state, 1U);
		if (error != 0)
			return error;
		return 0;
	}

	/* Waking, tried again while the sink does not answer. */
	error = EIO;
	for (tries = 0U; tries < 3U; tries++) {
		state = XE_DPCD_POWER_D0;
		error = ops->dpcd(context, 1, XE_DPCD_POWER, &state, 1U);
		if (error == 0)
			break;
		ops->delay_us(context, 1000U);
	}
	if (error != 0)
		return error;

	/* Succeeded: the sink is awake. */
	return 0;
}

/*
 * Works out a lane's next setting: the pre-emphasis capped at the
 * source's highest, the swing at what that leaves, each marked when at
 * the highest.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp_link_training.c
 * (intel_dp_get_lane_adjust_vswing_preemph()).
 */
uint8_t
drv_xe_dp_lane_adjust(
	unsigned swing,
	unsigned preemph)
{
	unsigned setting;

	/* The pre-emphasis, marked at the highest. */
	setting = 0U;
	if (preemph >= XE_DP_LEVEL_MAX) {
		preemph = XE_DP_LEVEL_MAX;
		setting |= XE_DP_PREEMPH_MAX_REACHED;
	}

	/* The swing: no more than the pre-emphasis leaves, marked at the highest. */
	if (swing > XE_DP_LEVEL_MAX - preemph)
		swing = XE_DP_LEVEL_MAX - preemph;
	if (swing >= XE_DP_LEVEL_MAX) {
		swing = XE_DP_LEVEL_MAX;
		setting |= XE_DP_SWING_MAX_REACHED;
	}

	/* Succeeded: the DPCD-form setting. */
	return (uint8_t)(setting | swing | (preemph << XE_DP_PREEMPH_SHIFT));
}

/* Reports nonzero when a lane's status nibble has every one of the bits. */
static int
xe_dp_lane_status(
	const uint8_t *status,
	unsigned lane,
	unsigned bits)
{
	unsigned nibble;

	/* Two lanes a byte, the even lane in the low nibble. */
	nibble = (status[lane / 2U] >> ((lane & 1U) * 4U)) & 0x0fU;
	if ((nibble & bits) == bits)
		return 1;

	/* A bit is missing. */
	return 0;
}

/* Reports nonzero when every lane's clock recovered. */
static int
xe_dp_clock_recovered(
	const uint8_t *status,
	unsigned lanes)
{
	unsigned lane;

	/* Each lane in turn. */
	for (lane = 0U; lane < lanes; lane++) {
		if (!xe_dp_lane_status(status, lane, XE_DPCD_CR_DONE))
			return 0;
	}

	/* Succeeded: every lane. */
	return 1;
}

/*
 * Reports nonzero when the lanes are aligned and every lane is
 * equalized with its clock recovered and its symbols locked.
 */
static int
xe_dp_equalized(
	const uint8_t *status,
	unsigned lanes)
{
	unsigned lane;

	/* The lanes aligned. */
	if ((status[XE_DPCD_ALIGN_AT] & XE_DPCD_ALIGN_DONE) == 0U)
		return 0;

	/* Each lane in turn. */
	for (lane = 0U; lane < lanes; lane++) {
		if (!xe_dp_lane_status(status, lane, XE_DPCD_CR_DONE | XE_DPCD_EQ_DONE | XE_DPCD_SYMBOL_LOCKED))
			return 0;
	}

	/* Succeeded: the channel is equalized. */
	return 1;
}

/* Sets every lane to what the sink's adjust request asks for it. */
static void
xe_dp_adjust(
	const uint8_t *status,
	unsigned lanes,
	uint8_t *lane_set)
{
	unsigned request;
	unsigned lane;

	/* Each lane's own request: display 20 sets the lanes apart. */
	for (lane = 0U; lane < lanes; lane++) {
		request = (status[XE_DPCD_ADJUST_AT + lane / 2U] >> ((lane & 1U) * 4U)) & 0x0fU;
		lane_set[lane] = drv_xe_dp_lane_adjust(request & 0x03U, (request >> 2) & 0x03U);
	}
}

/* Reports nonzero when every lane is at the highest swing its pre-emphasis allows. */
static int
xe_dp_swing_maxed(
	const uint8_t *lane_set,
	unsigned lanes)
{
	unsigned swing;
	unsigned preemph;
	unsigned lane;

	/* Each lane in turn. */
	for (lane = 0U; lane < lanes; lane++) {
		if ((lane_set[lane] & XE_DP_SWING_MAX_REACHED) == 0U)
			return 0;
		swing = lane_set[lane] & XE_DP_SWING_MASK;
		preemph = (lane_set[lane] & XE_DP_PREEMPH_MASK) >> XE_DP_PREEMPH_SHIFT;
		if (swing + preemph != XE_DP_LEVEL_MAX)
			return 0;
	}

	/* Succeeded: no lane can go higher. */
	return 1;
}

/* Reports the wait before reading the status in clock recovery, in microseconds. */
static unsigned
xe_dp_cr_delay(
	const struct xe_dp_sink *sink)
{
	/* A 1.4 sink, or no interval code: the short wait. */
	if (sink->revision >= XE_DPCD_REVISION_14 || sink->read_interval == 0U)
		return XE_DP_CR_DELAY_US;

	/* Succeeded: the code's multiple of 4 ms. */
	return sink->read_interval * XE_DP_INTERVAL_US;
}

/* Reports the wait before reading the status in equalization, in microseconds. */
static unsigned
xe_dp_eq_delay(
	const struct xe_dp_sink *sink)
{
	/* No interval code: the default wait. */
	if (sink->read_interval == 0U)
		return XE_DP_EQ_DELAY_US;

	/* Succeeded: the code's multiple of 4 ms. */
	return sink->read_interval * XE_DP_INTERVAL_US;
}

/* Reports nonzero when both ends take a link and it carries the stream. */
static int
xe_dp_fits(
	const struct xe_dp_sink *sink,
	const struct xe_dp_source *source,
	uint32_t rate_khz,
	unsigned lanes,
	uint32_t pixel_khz,
	unsigned bpp)
{
	/* Each end's limits. */
	if (rate_khz > sink->max_rate_khz || rate_khz > source->max_rate_khz)
		return 0;
	if (lanes > sink->max_lanes || lanes > source->max_lanes)
		return 0;

	/* The stream on the link. */
	if (drv_xe_dp_stream_rate(pixel_khz, bpp) > drv_xe_dp_link_rate(rate_khz, lanes))
		return 0;

	/* Succeeded: the link carries it. */
	return 1;
}

/* Works out one ratio: m over n scaled to the fixed N, both halved until they fit 24 bits. */
static void
xe_dp_ratio(
	uint32_t m,
	uint32_t n,
	uint32_t constant_n,
	uint32_t *ratio_m,
	uint32_t *ratio_n)
{
	/* The scaled ratio. */
	*ratio_n = constant_n;
	*ratio_m = 0U;
	if (n != 0U)
		*ratio_m = (uint32_t)(((uint64_t)m * constant_n) / n);

	/* Halved together until both fit the registers. */
	while (*ratio_m > XE_DP_M_N_MASK || *ratio_n > XE_DP_M_N_MASK) {
		*ratio_m >>= 1;
		*ratio_n >>= 1;
	}
}

/* Reports the rate in kHz of a highest-rate code, 0 for an unknown one. */
static uint32_t
xe_dp_rate_of_code(
	unsigned code)
{
	/* The four standard codes; one past HBR3 is taken as HBR3. */
	if (code >= XE_DPCD_RATE_HBR3)
		return 810000U;
	if (code >= XE_DPCD_RATE_HBR2)
		return 540000U;
	if (code >= XE_DPCD_RATE_HBR)
		return 270000U;
	if (code >= XE_DPCD_RATE_RBR)
		return 162000U;

	/* No rate. */
	return 0U;
}

/*
 * Decodes an eDP sink's capabilities with its rate table: the table's
 * rates in units of 200 kHz of the lane's bit rate, 8b/10b leaving a
 * tenth of it as the kHz this driver keeps (the DPCD's value times 20),
 * the first 0 ending the table.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_edp_set_sink_rates()).
 */
int
drv_xe_dp_sink_parse_edp(
	const uint8_t *caps,
	const uint8_t *rates,
	struct xe_dp_sink *sink)
{
	unsigned index;
	uint32_t rate;
	int error;

	/* No table: the plain capabilities. */
	if (rates == NULL)
		return drv_xe_dp_sink_parse(caps, sink);

	/* What the capabilities say. */
	error = xe_dp_decode(caps, sink);
	if (error != 0)
		return error;

	/* The table: little-endian 16-bit rates up to the first 0. */
	for (index = 0U; index < XE_DP_EDP_RATES; index++) {
		rate = (uint32_t)rates[2U * index] | ((uint32_t)rates[2U * index + 1U] << 8);
		if (rate == 0U)
			break;
		sink->edp_rates_khz[index] = rate * XE_DP_EDP_RATE_UNIT;
	}
	sink->edp_rate_count = index;

	/* A rate code of 0: the highest of the table. */
	if (sink->max_rate_khz == 0U) {
		for (index = 0U; index < sink->edp_rate_count; index++) {
			if (sink->edp_rates_khz[index] > sink->max_rate_khz)
				sink->max_rate_khz = sink->edp_rates_khz[index];
		}
	}

	/* Neither a code nor a table: nothing to run the link at. */
	if (sink->max_rate_khz == 0U)
		return EIO;

	/* Succeeded: the sink's capabilities and rates. */
	return 0;
}

/*
 * Writes the source's OUI to an eDP sink unless it holds it: reads
 * the three bytes and writes them when they differ.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_dp.c (intel_dp_init_source_oui()).
 */
int
drv_xe_dp_source_oui(
	const struct xe_dp_train_ops *ops,
	void *context,
	unsigned *written)
{
	static const uint8_t oui[XE_DP_OUI_BYTES] = { 0x00U, 0xaaU, 0x01U };
	uint8_t bytes[XE_DP_OUI_BYTES];
	int error;

	*written = 0U;

	/* What the sink holds. */
	error = ops->dpcd(context, 0, XE_DPCD_SOURCE_OUI, bytes, XE_DP_OUI_BYTES);
	if (error != 0)
		return error;

	/* Already ours: nothing to write. */
	if (kern_memcmp(bytes, oui, XE_DP_OUI_BYTES) == 0)
		return 0;

	/* Ours now (the write was reached even when it fails). */
	*written = 1U;
	kern_memcpy(bytes, oui, XE_DP_OUI_BYTES);
	return ops->dpcd(context, 1, XE_DPCD_SOURCE_OUI, bytes, XE_DP_OUI_BYTES);
}
