/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * DisplayPort sinks and their link (dp.c).
 *
 * The protocol side of an external DisplayPort output, apart from the
 * registers that carry it: what the sink's DPCD says it can take, which
 * link (rate and lanes) carries a mode, the link training that brings
 * the link up, and the M/N ratios the transcoder needs.  The link is
 * 8b/10b, single stream: RBR, HBR, HBR2 and HBR3.
 *
 * Link training talks to the sink through the DPCD and to the source
 * through three operations the caller provides: set the training pattern
 * the port sends, set each lane's voltage swing and pre-emphasis, and
 * wait.  So the training is the same code on the hardware and in the
 * host tests.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_DP_H
#define DRIVERS_GPU_XE_DISPLAY_DP_H

#include <stdint.h>

/* The most lanes a DisplayPort link has. */
#define XE_DP_LANES_MAX			4U

/* The bytes of the sink's receiver capabilities the driver reads. */
#define XE_DP_CAPS_BYTES		16U

/* The bits per pixel of the links the driver sets up (8 bits a colour, RGB). */
#define XE_DP_BPP			24U

/*
 * The patterns the source sends: training patterns 1 to 4, the idle
 * pattern, and normal pixel data.
 */
#define XE_DP_PATTERN_1			1U
#define XE_DP_PATTERN_2			2U
#define XE_DP_PATTERN_3			3U
#define XE_DP_PATTERN_4			4U
#define XE_DP_PATTERN_IDLE		5U
#define XE_DP_PATTERN_NORMAL		6U

/*
 * A lane's training setting as the DPCD carries it: the voltage swing
 * level in bits 1:0 with "the highest reached" in bit 2, the
 * pre-emphasis level in bits 4:3 with "the highest reached" in bit 5.
 */
#define XE_DP_SWING_MASK		0x03U
#define XE_DP_SWING_MAX_REACHED		0x04U
#define XE_DP_PREEMPH_MASK		0x18U
#define XE_DP_PREEMPH_SHIFT		3U
#define XE_DP_PREEMPH_MAX_REACHED	0x20U

/*
 * What a sink can take, from its receiver capabilities (the extended
 * ones when it has them).
 */
struct xe_dp_sink {
	/* The capability bytes as read. */
	uint8_t caps[XE_DP_CAPS_BYTES];

	/* The DPCD revision (0x12 for 1.2, 0x14 for 1.4). */
	unsigned revision;

	/* The highest 8b/10b link rate in kHz and the most lanes. */
	uint32_t max_rate_khz;
	unsigned max_lanes;

	/* Training patterns 3 and 4, and enhanced framing. */
	unsigned tps3;
	unsigned tps4;
	unsigned enhanced_framing;

	/* A branch device (a converter or a hub) with downstream ports. */
	unsigned branch;

	/* The training read interval code (0: the default waits). */
	unsigned read_interval;
};

/* A link: its rate in kHz (the per-lane symbol rate times ten) and its lanes. */
struct xe_dp_link {
	uint32_t rate_khz;
	unsigned lanes;
};

/*
 * What the source can drive on a port: the most lanes (the PHY's, the
 * Type-C pin assignment's and the VBT's) and the highest rate in kHz.
 */
struct xe_dp_source {
	unsigned max_lanes;
	uint32_t max_rate_khz;
};

/*
 * The transcoder's ratios for a link: data M/N (the stream's data rate to
 * the link's), link M/N (the pixel clock to the link symbol clock), and
 * the transfer unit.
 */
struct xe_dp_m_n {
	uint32_t data_m;
	uint32_t data_n;
	uint32_t link_m;
	uint32_t link_n;
	uint32_t tu;
};

/*
 * The source's side of link training, the caller's.  dpcd reads (write
 * zero) or writes the sink's DPCD; pattern sets what the port sends;
 * levels sets each lane's swing and pre-emphasis from the DPCD-form
 * settings; delay_us waits.  Each returns 0 or an error (delay_us
 * nothing).
 */
struct xe_dp_train_ops {
	int (*dpcd)(void *context, int write, uint32_t address, uint8_t *data, unsigned count);
	int (*pattern)(void *context, unsigned pattern);
	int (*levels)(void *context, const uint8_t *lane_set, unsigned lanes);
	void (*delay_us)(void *context, unsigned microseconds);
};

/*
 * ==== The sink and the link (host-tested) ====
 */

/*
 * Reads the sink's receiver capabilities over the DPCD, the extended ones
 * when the sink says it has them, and wakes the sink (D0).  Returns 0, or
 * the transfer's error, or EIO for capabilities that do not make sense.
 */
int
drv_xe_dp_sink_read(
	const struct xe_dp_train_ops *ops,
	void *context,
	struct xe_dp_sink *sink);

/* Decodes receiver capabilities.  Returns 0, or EIO for a revision of 0 or no lane. */
int
drv_xe_dp_sink_parse(
	const uint8_t *caps,
	struct xe_dp_sink *sink);

/* Reports a stream's data rate in kB/s: the pixel clock in kHz times bpp over 8, rounded up. */
uint32_t
drv_xe_dp_stream_rate(
	uint32_t pixel_khz,
	unsigned bpp);

/* Reports what a link carries in kB/s: 8b/10b leaves 80 % of the symbol rate. */
uint32_t
drv_xe_dp_link_rate(
	uint32_t rate_khz,
	unsigned lanes);

/*
 * Chooses the link for a mode: the most lanes both ends take, and the
 * lowest rate both take that carries the stream.  Returns 0 with the
 * link, or ENOSPC when no link carries it.
 */
int
drv_xe_dp_link_choose(
	const struct xe_dp_sink *sink,
	const struct xe_dp_source *source,
	uint32_t pixel_khz,
	unsigned bpp,
	struct xe_dp_link *link);

/*
 * Chooses the link to try after a training failed on *link: the next
 * lower rate with the same lanes, or at the lowest rate half the lanes at
 * the highest rate both take, as long as it carries the stream.  Returns
 * 0 with the new link, or ENOSPC.
 */
int
drv_xe_dp_link_fallback(
	const struct xe_dp_sink *sink,
	const struct xe_dp_source *source,
	uint32_t pixel_khz,
	unsigned bpp,
	struct xe_dp_link *link);

/* Works out the transcoder's M/N for a stream on a link. */
void
drv_xe_dp_m_n(
	unsigned bpp,
	unsigned lanes,
	uint32_t pixel_khz,
	uint32_t rate_khz,
	struct xe_dp_m_n *m_n);

/* Reports the DPCD link rate code of a rate in kHz (0 for a rate it has no code for). */
unsigned
drv_xe_dp_rate_code(
	uint32_t rate_khz);

/*
 * Trains a link: the link set in the sink, clock recovery on pattern 1,
 * channel equalization on pattern 2, 3 or 4, the sink's training ended.
 * The source is left sending the pattern of equalization: the caller
 * starts the stream (XE_DP_PATTERN_NORMAL) once the transcoder runs.
 * Stores the lanes' final settings in lane_set.  Returns 0, EIO when the
 * clock did not recover or the channel did not equalize (try a lower
 * link), or the transfer's error.
 */
int
drv_xe_dp_train(
	const struct xe_dp_train_ops *ops,
	void *context,
	const struct xe_dp_sink *sink,
	const struct xe_dp_link *link,
	uint8_t *lane_set);

/* Ends the sink's training (the DPCD's pattern off). */
int
drv_xe_dp_train_end(
	const struct xe_dp_train_ops *ops,
	void *context);

/* Puts the sink to sleep (D3) or wakes it (D0).  Returns 0 or the transfer's error. */
int
drv_xe_dp_sink_power(
	const struct xe_dp_train_ops *ops,
	void *context,
	int on);

/*
 * Works out a lane's next setting from the sink's adjust request: the
 * pre-emphasis capped at level 3, the swing capped so the two together
 * are at most 3, each marked when it is at the source's highest.
 */
uint8_t
drv_xe_dp_lane_adjust(
	unsigned swing,
	unsigned preemph);

#endif /* DRIVERS_GPU_XE_DISPLAY_DP_H */
