/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The modes of an external output (output-modes.h).
 *
 * A connector's list is every timing of its sink's EDID that the shared mode
 * code takes (the EDID's range limits, the link, the controller's pixel clock
 * and size) and that this driver can also show: a frame buffer of at most
 * I915_DISPLAY_MAX_FRAME_BYTES and a link and PLL that the port's plan makes.
 * The plan writes nothing to the hardware.  An output whose boot parameter
 * names a mode, or whose sink's EDID gives no mode, is shown in its one mode
 * and has no list.
 */

#include "output-modes.h"
#include "clock.h"
#include "dp-ext-kern.h"
#include "hpd.h"
#include "output.h"
#include "tc-port.h"
#include "xd-platform.h"

#include <drivers/gpu/display/edid.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>

#include <uapi/errno.h>
#include <uapi/gpu-display.h>

/* The bytes of one EDID block: the least an EDID has. */
#define I915_OUTPUT_MODES_EDID_BLOCK	128U

/* The controller's largest picture (the pipes of display 11 to 13). */
#define I915_OUTPUT_MODES_WIDTH_MAX	5120U
#define I915_OUTPUT_MODES_HEIGHT_MAX	4096U

/* The largest total a mode's fields hold. */
#define I915_OUTPUT_MODES_TOTAL_MAX	0xffffU

/* The mode source of an output given a listed timing by a present. */
#define I915_OUTPUT_MODES_SOURCE_PRESENT	"present"

/* What the fits check works from. */
struct i915_output_modes_context {
	const struct i915_output_modes_facts *facts;
};

static int i915_output_modes_fits(void *context, const struct gpu_display_timing *timing);
static uint32_t i915_output_modes_ref_khz(const struct i915_display *display);
static int i915_output_modes_port(struct i915_display *display, const struct i915_hpd_output *found, int *dp);
static int i915_output_modes_sink(struct i915_display *display, int port, struct i915_xd_dp_probe *sink, struct i915_output_modes_facts *facts);

/*
 * Copies a listed timing into a mode; the size in millimetres and the depth
 * stay as the mode has them.
 */
void
drv_i915_output_mode_from_timing(
	const struct gpu_display_timing *timing,
	struct i915_display_mode *mode)
{
	/* The pixel clock. */
	mode->clock_khz = (int)timing->pixel_khz;

	/* The line: active, sync start and end, total. */
	mode->hdisplay = (uint16_t)timing->h_active;
	mode->hsync_start = (uint16_t)(timing->h_active + timing->h_front);
	mode->hsync_end = (uint16_t)(timing->h_active + timing->h_front + timing->h_sync);
	mode->htotal = (uint16_t)(timing->h_active + timing->h_front + timing->h_sync + timing->h_back);

	/* The frame. */
	mode->vdisplay = (uint16_t)timing->v_active;
	mode->vsync_start = (uint16_t)(timing->v_active + timing->v_front);
	mode->vsync_end = (uint16_t)(timing->v_active + timing->v_front + timing->v_sync);
	mode->vtotal = (uint16_t)(timing->v_active + timing->v_front + timing->v_sync + timing->v_back);

	/* The sync polarities; a progressive timing is the only one listed. */
	mode->hsync_positive = (timing->flags & GPU_DISPLAY_TIMING_H_POSITIVE) != 0U;
	mode->vsync_positive = (timing->flags & GPU_DISPLAY_TIMING_V_POSITIVE) != 0U;
	mode->descriptor_index = 0;
}

/*
 * Lists the modes the facts allow, the default first.  Returns 0, ENOENT
 * without an EDID or a mode, or ENOMEM.
 */
int
drv_i915_output_modes_list(
	const struct i915_output_modes_facts *facts,
	struct gpu_mode_list *list)
{
	struct i915_output_modes_context context;
	struct gpu_link_caps caps;
	struct gpu_edid *edid;
	uint32_t max_khz;
	int scdc;
	int error;

	/* Nothing is listed until the list is built. */
	list->count = 0U;

	/* An EDID of a whole block, and for DisplayPort a sink that shares a rate and a lane. */
	if (facts->edid == NULL || facts->edid_bytes < I915_OUTPUT_MODES_EDID_BLOCK)
		return ENOENT;
	if (facts->dp) {
		if (facts->sink == NULL || facts->sink->num_common_rates <= 0 || facts->sink->max_lanes <= 0)
			return ENOENT;
	}

	/* The decode (a few kilobytes, not on the stack). */
	edid = kern_calloc(1U, sizeof(*edid));
	if (edid == NULL)
		return ENOMEM;
	error = gpu_edid_decode(facts->edid, facts->edid_bytes, edid);
	if (error != 0) {
		kern_free(edid);
		return ENOENT;
	}

	/* The link: an HDMI port's TMDS limit, or a DisplayPort sink's lanes and fastest symbol clock. */
	kern_memset(&caps, 0, sizeof(caps));
	if (facts->dp) {
		caps.kind = GPU_LINK_DP;
		caps.dp_lanes = (uint32_t)facts->sink->max_lanes;
		caps.dp_symbol_khz = (uint32_t)facts->sink->common_rates[facts->sink->num_common_rates - 1];
	} else {
		caps.kind = GPU_LINK_HDMI;
		drv_i915_output_hdmi_limits(facts->edid, facts->edid_bytes, &max_khz, &scdc);
		caps.tmds_max_khz = max_khz;
		if (scdc == 1)
			caps.flags |= GPU_LINK_SCRAMBLING;
	}

	/* The controller's limits. */
	caps.pixel_max_khz = facts->pixel_max_khz;
	caps.width_max = I915_OUTPUT_MODES_WIDTH_MAX;
	caps.height_max = I915_OUTPUT_MODES_HEIGHT_MAX;

	/* The listed modes, each passing this driver's own check too. */
	context.facts = facts;
	error = gpu_modes_build(edid, &caps, i915_output_modes_fits, &context, list);
	kern_free(edid);
	if (error != 0 || list->count == 0U)
		return ENOENT;

	/* Succeeded: the list, the default first. */
	return 0;
}

/*
 * Lists a connected external connector's modes: 0, or an error when it is
 * shown in its one mode only (ENXIO not connected, ENOTSUP a connector that
 * is not listed or a boot parameter naming the mode, ENOENT no EDID or no
 * mode).
 */
int
drv_i915_output_modes(
	struct i915_display *display,
	unsigned connector,
	struct gpu_mode_list *list)
{
	struct i915_output_modes_facts facts;
	struct i915_hpd_output found;
	struct i915_xd_dp_probe *sink;
	uint8_t *edid;
	unsigned edid_bytes;
	unsigned edid_total;
	uint32_t want_width;
	uint32_t want_height;
	uint32_t want_refresh;
	int error;

	/* Nothing is listed until the list is built. */
	list->count = 0U;

	/* A display.mode= names the one mode shown. */
	error = drv_i915_output_wanted_mode(&want_width, &want_height, &want_refresh);
	if (error != 0)
		return error;
	if (want_width != 0U)
		return ENOTSUP;

	/* The connector, connected. */
	error = drv_i915_display_output_connector(display, connector, &found);
	if (error != 0)
		return ENXIO;
	if (!found.connected)
		return ENXIO;

	/* The port of an output this driver lights: HDMI on a combo PHY port, DisplayPort on a Type-C port. */
	kern_memset(&facts, 0, sizeof(facts));
	error = i915_output_modes_port(display, &found, &facts.dp);
	if (error != 0)
		return error;

	/* The sink's EDID, as the hotplug path read it. */
	edid = kern_calloc(1U, GPU_DISPLAY_EDID_MAX);
	if (edid == NULL)
		return ENOMEM;
	sink = NULL;
	error = drv_i915_hpd_edid_copy(display, connector, edid, GPU_DISPLAY_EDID_MAX, &edid_bytes, &edid_total);
	if (error != 0) {
		kern_free(edid);
		return error;
	}

	/* What the list is made of. */
	facts.platform = display->xd.choice.platform;
	facts.ddi = (unsigned)found.port;
	facts.edid = edid;
	facts.edid_bytes = edid_bytes;
	facts.ref_khz = i915_output_modes_ref_khz(display);
	facts.pixel_max_khz = 2U * drv_i915_cdclk_max(&display->cdclk);

	/* For DisplayPort, what its probe found and the limits a failed link training left. */
	if (facts.dp) {
		sink = kern_calloc(1U, sizeof(*sink));
		if (sink == NULL) {
			kern_free(edid);
			return ENOMEM;
		}
		error = i915_output_modes_sink(display, found.port, sink, &facts);
		if (error != 0) {
			kern_free(sink);
			kern_free(edid);
			return error;
		}
	}

	/* The list. */
	error = drv_i915_output_modes_list(&facts, list);
	kern_free(sink);
	kern_free(edid);

	/* Succeeded or not: the list's answer. */
	return error;
}

/*
 * Makes next the output from in another listed timing, its link and PLL
 * planned; nothing is written.  Returns 0, or EINVAL.
 */
int
drv_i915_output_retimed(
	struct i915_display *display,
	const struct i915_display_output *from,
	const struct gpu_display_timing *timing,
	struct i915_display_output *next)
{
	const struct i915_xd_platform *platform;
	uint32_t ref_khz;
	int max_rate;
	int max_lanes;
	int error;

	/* The same output in the new timing. */
	*next = *from;
	drv_i915_output_mode_from_timing(timing, &next->mode);
	platform = display->xd.choice.platform;
	ref_khz = i915_output_modes_ref_khz(display);

	/* The link of its kind, planned for the new mode. */
	switch (from->kind) {
	case I915_OUTPUT_KIND_HDMI:
		error = drv_i915_output_link_hdmi(platform, (unsigned)from->port, &next->mode, ref_khz, &next->link);
		break;
	case I915_OUTPUT_KIND_DP_EXT:
		error = drv_i915_dp_ext_link_limits(display, from->port, &max_rate, &max_lanes);
		if (error == 0)
			error = drv_i915_output_link_dp(platform, (unsigned)from->port, &next->mode, &from->sink, max_rate, max_lanes, ref_khz, &next->link);
		break;
	default:
		error = EINVAL;
		break;
	}

	/* A mode the link does not carry is not one to present. */
	if (error != 0)
		return EINVAL;

	/* Succeeded: the output in the new mode. */
	next->mode_source = I915_OUTPUT_MODES_SOURCE_PRESENT;
	return 0;
}

/*
 * Tells whether this driver can show a listed timing: its frame buffer fits,
 * its totals fit the mode's fields, and the port's plan makes its link.  0
 * takes the timing.
 */
static int
i915_output_modes_fits(
	void *context,
	const struct gpu_display_timing *timing)
{
	const struct i915_output_modes_context *fits;
	const struct i915_output_modes_facts *facts;
	struct i915_display_mode mode;
	struct i915_display_link link;
	uint64_t frame_bytes;
	uint64_t h_total;
	uint64_t v_total;
	int error;

	fits = context;
	facts = fits->facts;

	/* A frame buffer of XRGB8888 no larger than the display's frame limit. */
	frame_bytes = (uint64_t)timing->h_active * timing->v_active * 4U;
	if (frame_bytes > I915_DISPLAY_MAX_FRAME_BYTES)
		return EINVAL;

	/* Totals the mode's 16-bit fields hold. */
	h_total = (uint64_t)timing->h_active + timing->h_front + timing->h_sync + timing->h_back;
	v_total = (uint64_t)timing->v_active + timing->v_front + timing->v_sync + timing->v_back;
	if (h_total > I915_OUTPUT_MODES_TOTAL_MAX || v_total > I915_OUTPUT_MODES_TOTAL_MAX)
		return EINVAL;

	/* The timing as the mode the plan reads, at 8 bits per colour. */
	kern_memset(&mode, 0, sizeof(mode));
	mode.edid_bpc = 8;
	drv_i915_output_mode_from_timing(timing, &mode);

	/* The link and PLL the port's plan makes of it, thrown away. */
	if (facts->dp)
		error = drv_i915_output_link_dp(facts->platform, facts->ddi, &mode, facts->sink, facts->max_rate_khz, facts->max_lanes, facts->ref_khz, &link);
	else
		error = drv_i915_output_link_hdmi(facts->platform, facts->ddi, &mode, facts->ref_khz, &link);
	if (error != 0)
		return error;

	/* Succeeded: the timing can be shown. */
	return 0;
}

/* The reference clock the port PLLs are planned from: the CDCLK state's, or the platform's. */
static uint32_t
i915_output_modes_ref_khz(
	const struct i915_display *display)
{
	/* A CDCLK state without one takes the platform's. */
	if (display->cdclk.hw.ref <= 0)
		return I915_OUTPUT_REF_KHZ;

	/* Succeeded: the state's. */
	return (uint32_t)display->cdclk.hw.ref;
}

/*
 * Tells whether a connector's port is one an external output is lit on: 0
 * with *dp saying which signal, or ENOTSUP.
 */
static int
i915_output_modes_port(
	struct i915_display *display,
	const struct i915_hpd_output *found,
	int *dp)
{
	const struct i915_xd_port_desc *port;
	int tc_port;

	/* A display whose platform is described. */
	if (display->xd.choice.platform == NULL || found->port < 0)
		return ENOTSUP;

	/* HDMI: a combo PHY port. */
	if (found->kind == I915_HPD_OUTPUT_HDMI) {
		port = drv_i915_xd_platform_port(display->xd.choice.platform, (unsigned)found->port);
		if (port == NULL || port->phy_kind != I915_XD_PHY_COMBO)
			return ENOTSUP;

		/* Succeeded: an HDMI output. */
		*dp = 0;
		return 0;
	}

	/* DisplayPort: a Type-C port; any other kind is not listed. */
	if (found->kind != I915_HPD_OUTPUT_DP)
		return ENOTSUP;
	tc_port = drv_i915_tc_port_of(display, found->port);
	if (tc_port < 0)
		return ENOTSUP;

	/* Succeeded: a DisplayPort output. */
	*dp = 1;
	return 0;
}

/* Copies what the last probe of a DisplayPort port found, with its link limits, into the facts.  0, or ENXIO. */
static int
i915_output_modes_sink(
	struct i915_display *display,
	int port,
	struct i915_xd_dp_probe *sink,
	struct i915_output_modes_facts *facts)
{
	int error;

	/* The probe's result whole. */
	error = drv_i915_dp_ext_sink_copy(display, port, sink);
	if (error != 0)
		return ENXIO;

	/* The limits a failed link training left. */
	error = drv_i915_dp_ext_link_limits(display, port, &facts->max_rate_khz, &facts->max_lanes);
	if (error != 0)
		return ENXIO;

	/* Succeeded: the sink's facts. */
	facts->sink = sink;
	return 0;
}
