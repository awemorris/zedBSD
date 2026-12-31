/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of an external output's listed modes (display/output-modes.c):
 *
 *   - a Type-C DisplayPort sink (the 5330's USB-C monitor) lists every
 *     timing of its EDID that four HBR2 lanes and the port's plan take,
 *     the preferred 1920x1280 first;
 *   - an HDMI sink without the scrambling channel loses its 594 MHz mode,
 *     and the default falls back to 1080p60; with the channel the 4K mode
 *     is listed and is the default;
 *   - facts without an EDID, or with a part of one, list nothing (ENOENT);
 *   - a listed timing becomes the display's mode with the size and depth
 *     kept, and an output is re-timed with its link planned.
 */

#include "host-test.h"

#include "../../display/output-modes.h"
#include "../../display/xd-platform.h"

#include <drivers/gpu/display/modes.h>

#include <stdio.h>
#include <string.h>

#include <uapi/errno.h>

/* The 5330's Alder Lake-P and the reference clock of its port PLLs (kHz). */
#define OUTPUT_MODES_TEST_ADLP		0x46a6U
#define OUTPUT_MODES_TEST_ADLP_REVID	0x0cU
#define OUTPUT_MODES_TEST_REF_KHZ	38400U

/* The ports the sinks are on: DDI B (a combo PHY port) and DDI TC1. */
#define OUTPUT_MODES_TEST_HDMI_DDI	1U
#define OUTPUT_MODES_TEST_DP_DDI	3U

/* The bytes of a base block and one extension. */
#define OUTPUT_MODES_TEST_EDID_BYTES	256U

/*
 * The EDID of the 5330's monitor (the HDMI reading): 1920x1280 at
 * 164.36 MHz preferred, an HDMI vendor block limiting TMDS to 225 MHz,
 * range limits of 48 to 60 Hz; eleven timings.
 */
static const uint8_t output_modes_test_lcd_edid[256] = {
	0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00, 0x2a, 0x87, 0x30, 0x12, 0x00, 0x00, 0x00, 0x00,
	0x32, 0x23, 0x01, 0x03, 0x80, 0x1a, 0x11, 0x78, 0xea, 0x1e, 0xc5, 0xae, 0x4f, 0x34, 0xb1, 0x26,
	0x0e, 0x50, 0x54, 0x21, 0x08, 0x00, 0x81, 0xc0, 0x81, 0x00, 0x81, 0x80, 0x95, 0x00, 0xb3, 0x00,
	0xd1, 0xc0, 0x01, 0x01, 0x01, 0x01, 0x34, 0x40, 0x80, 0xa0, 0x70, 0x00, 0x25, 0x50, 0x30, 0x20,
	0x3a, 0x00, 0x03, 0xad, 0x10, 0x00, 0x00, 0x1a, 0x00, 0x00, 0x00, 0xff, 0x00, 0x4e, 0x41, 0x0a,
	0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfc, 0x00, 0x53,
	0x31, 0x32, 0x33, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x00, 0x00, 0x00, 0xfd,
	0x00, 0x30, 0x3c, 0x1e, 0xb4, 0x3c, 0x00, 0x0a, 0x20, 0x20, 0x20, 0x20, 0x20, 0x20, 0x01, 0x61,
	0x02, 0x03, 0x1a, 0xf1, 0x45, 0x01, 0x02, 0x03, 0x04, 0x10, 0x23, 0x09, 0x07, 0x07, 0x83, 0x01,
	0x00, 0x00, 0x67, 0x03, 0x0c, 0x00, 0x10, 0x00, 0x38, 0x2d, 0x02, 0x3a, 0x80, 0x18, 0x71, 0x38,
	0x2d, 0x40, 0x58, 0x2c, 0x45, 0x00, 0x03, 0xad, 0x10, 0x00, 0x00, 0x1e, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x57
};
/* A list of modes and a mode, kept off the stack. */
static struct gpu_mode_list output_modes_test_list;
static struct i915_display output_modes_test_display;

static const struct i915_xd_platform *output_modes_test_platform(void);
static void output_modes_test_sink(struct i915_xd_dp_probe *sink);
static void output_modes_test_checksum(uint8_t *block);
static void output_modes_test_hdmi_edid(uint8_t *edid, int scdc);
static void output_modes_test_hdmi_facts(struct i915_output_modes_facts *facts, const struct i915_xd_platform *platform, const uint8_t *edid);
static void output_modes_test_dp(const struct i915_xd_platform *platform);
static void output_modes_test_hdmi(const struct i915_xd_platform *platform);
static void output_modes_test_empty(const struct i915_xd_platform *platform);
static void output_modes_test_timing(const struct i915_xd_platform *platform);

/*
 * Runs the checks and reports the tally.
 */
int
main(
	int argc,
	char **argv)
{
	const struct i915_xd_platform *platform;
	int verbose_asked;
	int report;

	/* -v prints every check. */
	verbose_asked = 1;
	if (argc > 1)
		verbose_asked = strcmp(argv[1], "-v");
	if (verbose_asked == 0)
		i915_host_verbose = 1;

	/* The 5330's description. */
	platform = output_modes_test_platform();
	i915_host_check(platform != NULL, "the 5330's Alder Lake-P is described");
	if (platform == NULL) {
		report = i915_host_report("host-output-modes-test");
		return report;
	}

	/* Runs each part. */
	output_modes_test_dp(platform);
	output_modes_test_hdmi(platform);
	output_modes_test_empty(platform);
	output_modes_test_timing(platform);

	/* Reports the tally. */
	report = i915_host_report("host-output-modes-test");
	return report;
}

/* Returns the description of the 5330's Alder Lake-P, or NULL. */
static const struct i915_xd_platform *
output_modes_test_platform(void)
{
	struct i915_xd_choice choice;
	int error;

	/* The description by the product and its stepping. */
	error = drv_i915_xd_platform_choose(OUTPUT_MODES_TEST_ADLP, OUTPUT_MODES_TEST_ADLP_REVID, 0, 0U, &choice);
	if (error != 0)
		return NULL;

	/* Succeeded: the description. */
	return choice.platform;
}

/* The 5330's USB-C monitor as the probe found it: RBR, HBR, HBR2 shared, 4 lanes, not a branch. */
static void
output_modes_test_sink(
	struct i915_xd_dp_probe *sink)
{
	/* A connected DPCD 1.4 sink. */
	memset(sink, 0, sizeof(*sink));
	sink->status = I915_XD_DP_PROBE_CONNECTED;
	sink->dpcd[0] = 0x14;
	sink->dpcd_valid = 1;

	/* The shared rates and lanes. */
	sink->common_rates[0] = 162000;
	sink->common_rates[1] = 270000;
	sink->common_rates[2] = 540000;
	sink->num_common_rates = 3;
	sink->max_rate = 540000;
	sink->max_sink_lanes = 4;
	sink->max_lanes = 4;
}

/* Sets an EDID block's last byte so that its bytes add to zero. */
static void
output_modes_test_checksum(
	uint8_t *block)
{
	unsigned index;
	uint8_t sum;

	/* The sum of the bytes before the checksum. */
	sum = 0U;
	for (index = 0U; index < 127U; index++)
		sum = (uint8_t)(sum + block[index]);

	/* The byte that brings the sum to zero. */
	block[127] = (uint8_t)(0x100U - sum);
}

/*
 * Builds an HDMI monitor's EDID: detailed timings of 3840x2160 at 60 Hz
 * (594 MHz, the preferred) and 1920x1080 at 60 Hz (148.5 MHz), and a
 * CTA-861 extension with the HDMI vendor block (340 MHz); with scdc, the
 * HDMI Forum block too (600 MHz, the scrambling channel).
 */
static void
output_modes_test_hdmi_edid(
	uint8_t *edid,
	int scdc)
{
	static const uint8_t header[8] = { 0x00U, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0xffU, 0x00U };
	static const uint8_t uhd[18] = {
		0x08U, 0xe8U, 0x00U, 0x30U, 0xf2U, 0x70U, 0x5aU, 0x80U, 0xb0U,
		0x58U, 0x8aU, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x1eU
	};
	static const uint8_t fhd[18] = {
		0x02U, 0x3aU, 0x80U, 0x18U, 0x71U, 0x38U, 0x2dU, 0x40U, 0x58U,
		0x2cU, 0x45U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x1eU
	};
	uint8_t *block;
	unsigned index;

	/* The base block: the header, version 1.4, digital, every standard slot unused. */
	memset(edid, 0, OUTPUT_MODES_TEST_EDID_BYTES);
	memcpy(edid, header, sizeof(header));
	edid[18] = 1U;
	edid[19] = 4U;
	edid[20] = 0xa5U;
	for (index = 38U; index < 54U; index++)
		edid[index] = 0x01U;

	/* The two detailed timings, two dummy descriptors, one extension. */
	memcpy(edid + 54U, uhd, sizeof(uhd));
	memcpy(edid + 72U, fhd, sizeof(fhd));
	edid[90U + 3U] = 0x10U;
	edid[108U + 3U] = 0x10U;
	edid[126] = 1U;
	output_modes_test_checksum(edid);

	/* The CTA extension's HDMI vendor block: 340 MHz TMDS. */
	block = edid + 128U;
	block[0] = 0x02U;
	block[1] = 0x03U;
	block[2] = 12U;
	block[4] = (3U << 5) | 7U;
	block[5] = 0x03U;
	block[6] = 0x0cU;
	block[7] = 0x00U;
	block[11] = 68U;

	/* The HDMI Forum block: 600 MHz and SCDC. */
	if (scdc) {
		block[2] = 20U;
		block[12] = (3U << 5) | 7U;
		block[13] = 0xd8U;
		block[14] = 0x5dU;
		block[15] = 0xc4U;
		block[16] = 0x01U;
		block[17] = 120U;
		block[18] = 0x80U;
	}
	output_modes_test_checksum(block);
}

/* The facts of an HDMI output on DDI B with an EDID. */
static void
output_modes_test_hdmi_facts(
	struct i915_output_modes_facts *facts,
	const struct i915_xd_platform *platform,
	const uint8_t *edid)
{
	/* No sink probe and no fallback limits: the HDMI port. */
	memset(facts, 0, sizeof(*facts));
	facts->platform = platform;
	facts->ddi = OUTPUT_MODES_TEST_HDMI_DDI;
	facts->edid = edid;
	facts->edid_bytes = OUTPUT_MODES_TEST_EDID_BYTES;
	facts->ref_khz = OUTPUT_MODES_TEST_REF_KHZ;
}

/* A DisplayPort sink lists its eleven timings, the preferred first. */
static void
output_modes_test_dp(
	const struct i915_xd_platform *platform)
{
	struct i915_output_modes_facts facts;
	struct i915_xd_dp_probe sink;
	const struct gpu_display_timing *first;
	uint32_t index;
	int error;
	int found;

	/* The 5330's USB-C monitor on DDI TC1. */
	output_modes_test_sink(&sink);
	memset(&facts, 0, sizeof(facts));
	facts.platform = platform;
	facts.ddi = OUTPUT_MODES_TEST_DP_DDI;
	facts.dp = 1;
	facts.edid = output_modes_test_lcd_edid;
	facts.edid_bytes = OUTPUT_MODES_TEST_EDID_BYTES;
	facts.sink = &sink;
	facts.ref_khz = OUTPUT_MODES_TEST_REF_KHZ;

	/* Four HBR2 lanes carry all eleven. */
	error = drv_i915_output_modes_list(&facts, &output_modes_test_list);
	i915_host_check(error == 0 && output_modes_test_list.count == 11U, "dp: the eleven timings are listed");
	first = &output_modes_test_list.modes[0];
	i915_host_check(first->h_active == 1920U && first->v_active == 1280U && first->refresh_mhz == 59999U, "dp: 1920x1280 first");
	error = gpu_modes_find(&output_modes_test_list, 1920U, 1080U, 60000U, &index);
	i915_host_check(error == 0, "dp: 1080p60 is listed");

	/* One RBR lane (162 MHz symbol, 8b/10b) does not carry the preferred 164.36 MHz. */
	facts.max_rate_khz = 162000;
	facts.max_lanes = 1;
	error = drv_i915_output_modes_list(&facts, &output_modes_test_list);
	found = gpu_modes_find(&output_modes_test_list, 1920U, 1280U, 0U, &index);
	i915_host_check(error == 0 && found != 0, "dp: the fallback's limits drop the modes they cannot carry");
}

/* An HDMI sink's 594 MHz mode needs the scrambling channel. */
static void
output_modes_test_hdmi(
	const struct i915_xd_platform *platform)
{
	struct i915_output_modes_facts facts;
	uint8_t edid[OUTPUT_MODES_TEST_EDID_BYTES];
	const struct gpu_display_timing *first;
	uint32_t index;
	int error;
	int found;

	/* Without SCDC: 1080p60 alone, the preferred 4K left out. */
	output_modes_test_hdmi_edid(edid, 0);
	output_modes_test_hdmi_facts(&facts, platform, edid);
	error = drv_i915_output_modes_list(&facts, &output_modes_test_list);
	first = &output_modes_test_list.modes[0];
	i915_host_check(error == 0 && output_modes_test_list.count == 1U, "hdmi: one mode without SCDC");
	i915_host_check(first->h_active == 1920U && first->v_active == 1080U, "hdmi: the default is 1080p60");
	found = gpu_modes_find(&output_modes_test_list, 3840U, 2160U, 0U, &index);
	i915_host_check(found != 0, "hdmi: 594 MHz is not listed without SCDC");

	/* With SCDC: both, the preferred 4K first. */
	output_modes_test_hdmi_edid(edid, 1);
	error = drv_i915_output_modes_list(&facts, &output_modes_test_list);
	first = &output_modes_test_list.modes[0];
	i915_host_check(error == 0 && output_modes_test_list.count == 2U, "hdmi: two modes with SCDC");
	i915_host_check(first->h_active == 3840U && first->v_active == 2160U && first->refresh_mhz == 60000U, "hdmi: the default is 4K60");
}

/* No EDID, or a part of one, lists nothing. */
static void
output_modes_test_empty(
	const struct i915_xd_platform *platform)
{
	struct i915_output_modes_facts facts;
	int error;

	/* No EDID at all. */
	output_modes_test_hdmi_facts(&facts, platform, NULL);
	facts.edid_bytes = 0U;
	error = drv_i915_output_modes_list(&facts, &output_modes_test_list);
	i915_host_check(error == ENOENT && output_modes_test_list.count == 0U, "empty: no EDID is ENOENT");

	/* Half a block is not one. */
	output_modes_test_hdmi_facts(&facts, platform, output_modes_test_lcd_edid);
	facts.edid_bytes = 64U;
	error = drv_i915_output_modes_list(&facts, &output_modes_test_list);
	i915_host_check(error == ENOENT, "empty: a part of a block is ENOENT");
}

/* A timing becomes the mode; an output re-timed gets its link. */
static void
output_modes_test_timing(
	const struct i915_xd_platform *platform)
{
	static const struct gpu_display_timing fhd = {
		148500U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U,
		GPU_DISPLAY_TIMING_H_POSITIVE | GPU_DISPLAY_TIMING_V_POSITIVE,
		GPU_DISPLAY_TIMING_DETAILED, 60000U
	};
	struct i915_display_mode mode;
	struct i915_display_output from;
	struct i915_display_output next;
	int error;

	/* 1080p60: 2200 by 1125 at 148.5 MHz, the size and depth as they were. */
	memset(&mode, 0, sizeof(mode));
	mode.width_mm = 600U;
	mode.height_mm = 340U;
	mode.edid_bpc = 10;
	drv_i915_output_mode_from_timing(&fhd, &mode);
	i915_host_check(mode.clock_khz == 148500, "timing: the clock");
	i915_host_check(mode.hdisplay == 1920U && mode.hsync_start == 2008U && mode.hsync_end == 2052U && mode.htotal == 2200U,
			"timing: the line");
	i915_host_check(mode.vdisplay == 1080U && mode.vsync_start == 1084U && mode.vsync_end == 1089U && mode.vtotal == 1125U,
			"timing: the frame");
	i915_host_check(mode.hsync_positive == 1 && mode.vsync_positive == 1, "timing: the polarities");
	i915_host_check(mode.width_mm == 600U && mode.height_mm == 340U && mode.edid_bpc == 10, "timing: the size and depth are kept");

	/* An HDMI output re-timed to it: the link at the pixel clock, the pipe and port kept. */
	output_modes_test_display.xd.choice.platform = platform;
	memset(&from, 0, sizeof(from));
	from.kind = I915_OUTPUT_KIND_HDMI;
	from.pipe = 1U;
	from.port = (int)OUTPUT_MODES_TEST_HDMI_DDI;
	from.has_connector = 1;
	from.connector = 2U;
	from.mode.width_mm = 600U;
	error = drv_i915_output_retimed(&output_modes_test_display, &from, &fhd, &next);
	i915_host_check(error == 0 && next.link.rate_khz == 148500U, "retimed: HDMI's link at the pixel clock");
	i915_host_check(next.mode.hdisplay == 1920U && next.mode.width_mm == 600U && next.pipe == 1U && next.connector == 2U,
			"retimed: the output is the same, in the new mode");

	/* A panel is not re-timed. */
	from.kind = I915_OUTPUT_KIND_PANEL;
	error = drv_i915_output_retimed(&output_modes_test_display, &from, &fhd, &next);
	i915_host_check(error == EINVAL, "retimed: a panel is EINVAL");
}
