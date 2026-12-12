/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is connected to an external port, and its modes (see
 * connector.h).
 *
 * A probe fills the connector from nothing: a probe that fails leaves a
 * connector without a signal or modes, so a stale EDID never outlives
 * the sink it came from.  The EDID's extension count (byte 126 of the
 * base block) says how many more blocks to read; a sink that says more
 * than three gets three.
 */

#include "connector.h"
#include "cx0.h"
#include "hdmi.h"
#include "ports.h"
#include <kern/kcrt.h>

#include <kern/klog.h>

#include <uapi/errno.h>

/*
 * The EDID's block size, and where its base block keeps the count of
 * extensions.
 *
 * Values referenced: VESA E-EDID 1.4 (the base block's extension flag at
 * byte 126).
 */
#define XE_EDID_BLOCK			128U
#define XE_EDID_EXTENSIONS		126U

/*
 * The highest TMDS clock of a single-link DVI sink, in kHz.
 *
 * Values referenced: DVI 1.0 (a single link to 165 MHz).
 */
#define XE_DVI_SINGLE_KHZ		165000U

static int xe_connector_dp_fits(void *context, const struct gpu_display_timing *timing);
static int xe_connector_tmds_fits(void *context, const struct gpu_display_timing *timing);
static void xe_connector_limits(struct xe_connector *connector, uint32_t pixel_max_khz);
static int xe_connector_modes(struct xe_connector *connector, gpu_modes_fits_fn fits);

/*
 * Probes a DisplayPort sink.
 */
int
drv_xe_connector_probe_dp(
	struct xe_connector *connector,
	const struct xe_port *port,
	const struct xe_dp_train_ops *ops,
	void *dp_context,
	xe_connector_edid_fn edid,
	void *edid_context,
	const struct xe_dp_source *source,
	uint32_t pixel_max_khz)
{
	int error;

	kern_memset(connector, 0, sizeof(*connector));
	connector->port = port;
	if (port->ddi == XE_PORT_A || port->ddi == XE_PORT_B)
		connector->c10 = 1U;

	/* The sink's capabilities: no answer is no sink. */
	error = drv_xe_dp_sink_read(ops, dp_context, &connector->sink);
	if (error != 0)
		return ENXIO;

	/* Its EDID; a sink without one lists nothing. */
	error = drv_xe_connector_read_edid(edid, edid_context, connector->edid_bytes, &connector->edid_length);
	if (error == 0)
		error = gpu_edid_decode(connector->edid_bytes, connector->edid_length, &connector->edid);
	if (error != 0) {
		connector->edid_length = 0U;
		kern_logf("xe: connector: the DisplayPort sink gave no EDID that decodes: %d\n", error);
	}
	connector->signal = XE_CONNECTOR_DP;

	/* The link's limits: the lanes and the rate both ends take. */
	connector->source = *source;
	xe_connector_limits(connector, pixel_max_khz);
	connector->caps.kind = GPU_LINK_DP;
	connector->caps.dp_lanes = connector->sink.max_lanes;
	if (connector->caps.dp_lanes > source->max_lanes)
		connector->caps.dp_lanes = source->max_lanes;
	connector->caps.dp_symbol_khz = connector->sink.max_rate_khz;
	if (connector->caps.dp_symbol_khz > source->max_rate_khz)
		connector->caps.dp_symbol_khz = source->max_rate_khz;

	/* The modes. */
	error = xe_connector_modes(connector, xe_connector_dp_fits);
	if (error != 0)
		return error;

	/* Succeeded: a DisplayPort sink with modes. */
	return 0;
}

/*
 * Probes an HDMI or DVI sink.
 */
int
drv_xe_connector_probe_tmds(
	struct xe_connector *connector,
	const struct xe_port *port,
	xe_connector_edid_fn edid,
	void *edid_context,
	uint32_t pixel_max_khz)
{
	int error;

	kern_memset(connector, 0, sizeof(*connector));
	connector->port = port;
	if (port->ddi == XE_PORT_A || port->ddi == XE_PORT_B)
		connector->c10 = 1U;

	/* Its EDID: no answer is no sink. */
	error = drv_xe_connector_read_edid(edid, edid_context, connector->edid_bytes, &connector->edid_length);
	if (error != 0)
		return ENXIO;
	error = gpu_edid_decode(connector->edid_bytes, connector->edid_length, &connector->edid);
	if (error != 0) {
		kern_logf("xe: connector: the TMDS sink's EDID does not decode: %d\n", error);
		connector->edid_length = 0U;
		return ENXIO;
	}

	/* HDMI when both the sink and the port take it, else DVI. */
	xe_connector_limits(connector, pixel_max_khz);
	connector->signal = XE_CONNECTOR_DVI;
	connector->caps.kind = GPU_LINK_DVI;
	connector->caps.tmds_max_khz = XE_DVI_SINGLE_KHZ;
	if (connector->edid.hdmi && (port->signals & XE_SIGNAL_HDMI) != 0U) {
		connector->signal = XE_CONNECTOR_HDMI;
		connector->caps.kind = GPU_LINK_HDMI;
		connector->caps.tmds_max_khz = drv_xe_hdmi_source_khz(port);
		if (connector->caps.tmds_max_khz > XE_HDMI_SCRAMBLE_KHZ)
			connector->caps.flags |= GPU_LINK_SCRAMBLING;
	}

	/* The modes. */
	error = xe_connector_modes(connector, xe_connector_tmds_fits);
	if (error != 0)
		return error;

	/* Succeeded: a TMDS sink with modes. */
	return 0;
}

/*
 * Chooses the DisplayPort link for a mode.
 */
int
drv_xe_connector_dp_link(
	const struct xe_connector *connector,
	const struct gpu_display_timing *timing,
	struct xe_dp_link *link)
{
	int error;

	/* The lowest link that carries the mode. */
	error = drv_xe_dp_link_choose(&connector->sink, &connector->source, timing->pixel_khz, XE_DP_BPP, link);
	if (error != 0)
		return error;

	/* Succeeded: the link. */
	return 0;
}

/*
 * Finds a mode by its size and refresh, the rates within the framework's
 * tolerance the same.
 */
int
drv_xe_connector_find(
	const struct xe_connector *connector,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_millihz,
	uint32_t *index)
{
	const struct gpu_display_timing *timing;
	uint32_t at;
	int same;

	/* Each listed mode in order; the first that matches. */
	for (at = 0U; at < connector->modes.count; at++) {
		timing = &connector->modes.modes[at];
		if (timing->h_active != width || timing->v_active != height)
			continue;
		same = 1;
		if (refresh_millihz != 0U)
			same = gpu_display_timing_same_rate(timing->refresh_mhz, refresh_millihz);
		if (!same)
			continue;
		*index = at;
		return 0;
	}

	/* No such mode. */
	return EINVAL;
}

/*
 * Reads an EDID: the base block, then the extensions it announces.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/drm_edid.c
 * (_drm_do_get_edid(): the base block, then its extension count of
 * blocks).
 */
int
drv_xe_connector_read_edid(
	xe_connector_edid_fn edid,
	void *context,
	uint8_t *bytes,
	uint32_t *length)
{
	unsigned extensions;
	unsigned block;
	int error;

	/* The base block. */
	*length = 0U;
	error = edid(context, 0U, bytes);
	if (error != 0)
		return error;
	*length = XE_EDID_BLOCK;

	/* The extensions, at most three; one that cannot be read ends them. */
	extensions = bytes[XE_EDID_EXTENSIONS];
	if (extensions > XE_CONNECTOR_EDID_BYTES / XE_EDID_BLOCK - 1U)
		extensions = XE_CONNECTOR_EDID_BYTES / XE_EDID_BLOCK - 1U;
	for (block = 1U; block <= extensions; block++) {
		error = edid(context, block, bytes + block * XE_EDID_BLOCK);
		if (error != 0)
			break;
		*length += XE_EDID_BLOCK;
	}

	/* Succeeded: the blocks that came. */
	return 0;
}

/* The driver's own check of a DisplayPort mode: a link both ends take carries it.  Returns nonzero to refuse. */
static int
xe_connector_dp_fits(
	void *context,
	const struct gpu_display_timing *timing)
{
	const struct xe_connector *connector;
	struct xe_dp_link link;
	int error;

	connector = context;

	/* A link that carries the mode, which the PHY's tables make. */
	error = drv_xe_connector_dp_link(connector, timing, &link);
	if (error != 0)
		return 1;

	/* Succeeded: the mode fits. */
	return 0;
}

/* The driver's own check of a TMDS mode: the PHY's PLL makes its clock.  Returns nonzero to refuse. */
static int
xe_connector_tmds_fits(
	void *context,
	const struct gpu_display_timing *timing)
{
	const struct xe_connector *connector;
	struct xe_cx0_pll pll;
	int error;

	connector = context;

	/* A TMDS clock of eight bits a colour is the pixel clock. */
	error = drv_xe_cx0_pll_find(connector->c10, XE_CX0_HDMI, timing->pixel_khz, &pll);
	if (error != 0)
		return 1;

	/* Succeeded: the mode fits. */
	return 0;
}

/* Sets the controller's limits: the pixel clock and the plane's size. */
static void
xe_connector_limits(
	struct xe_connector *connector,
	uint32_t pixel_max_khz)
{
	/* The controller's limits. */
	connector->caps.pixel_max_khz = pixel_max_khz;
	connector->caps.width_max = XE_CONNECTOR_WIDTH_MAX;
	connector->caps.height_max = XE_CONNECTOR_HEIGHT_MAX;
}

/* Builds the modes; an EDID that names none the link carries lists nothing (ENOENT). */
static int
xe_connector_modes(
	struct xe_connector *connector,
	gpu_modes_fits_fn fits)
{
	const struct gpu_edid *edid;
	int error;

	/* No EDID: no modes. */
	edid = NULL;
	if (connector->edid_length != 0U)
		edid = &connector->edid;

	/* The modes the sink names that everything carries. */
	error = gpu_modes_build(edid, &connector->caps, fits, connector, &connector->modes);
	if (error != 0) {
		kern_logf("xe: connector: the sink names no mode the link carries\n");
		return ENOENT;
	}

	/* Succeeded: modes[0] is the default. */
	return 0;
}
