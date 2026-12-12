/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What is connected to an external port, and the modes it can show
 * (connector.c).
 *
 * Probing a port asks its sink who it is: a DisplayPort sink answers its
 * receiver capabilities over AUX and its EDID over I2C on AUX; an HDMI or
 * DVI sink answers its EDID on the DDC.  A port that carries both signals
 * (DisplayPort with dual mode) is a DisplayPort sink when one answers the
 * DPCD, else an HDMI or DVI one.  The EDID is decoded by the GPU
 * framework's helpers, and the modes listed are those the sink names
 * that the link, the controller and the PHY can all carry: the DP lanes
 * and rate both ends take, the TMDS clock the source drives (scrambled
 * above 340 MHz for a sink that can take it), twice the display's present
 * CD clock (it is not raised), the plane's largest size, and a PLL that
 * makes the clock.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_CONNECTOR_H
#define DRIVERS_GPU_XE_DISPLAY_CONNECTOR_H

#include <stdint.h>

#include "dp.h"

#include "drivers/gpu/display/edid.h"
#include "drivers/gpu/display/link.h"
#include "drivers/gpu/display/modes.h"

struct xe_port;

/* The signal a probed sink takes. */
#define XE_CONNECTOR_NONE		0U
#define XE_CONNECTOR_DP			1U
#define XE_CONNECTOR_HDMI		2U
#define XE_CONNECTOR_DVI		3U

/* The bytes of EDID kept: the base block and up to three extensions. */
#define XE_CONNECTOR_EDID_BYTES		512U

/*
 * The largest plane a mode may need, in pixels.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display.c
 * (intel_mode_valid_max_plane_size(): display 11 to 29, 5120 by 4320).
 */
#define XE_CONNECTOR_WIDTH_MAX		5120U
#define XE_CONNECTOR_HEIGHT_MAX		4320U

/*
 * Reads one 128-byte EDID block through a transport (AUX or GMBUS).
 * Returns 0, or the transport's error.
 */
typedef int (*xe_connector_edid_fn)(void *context, unsigned block, uint8_t *bytes);

/*
 * One probed sink on one port.
 *
 * Filled by a probe and kept for the output's generation; nothing in it
 * changes until the next probe.
 */
struct xe_connector {
	/* The port, its PHY (C10 or C20) and the signal the sink takes. */
	const struct xe_port *port;
	unsigned c10;
	unsigned signal;

	/* A DisplayPort sink's capabilities and what the source drives to it. */
	struct xe_dp_sink sink;
	struct xe_dp_source source;

	/* The EDID as read, and decoded. */
	uint8_t edid_bytes[XE_CONNECTOR_EDID_BYTES];
	uint32_t edid_length;
	struct gpu_edid edid;

	/* The link's limits and the modes listed (modes[0] the default). */
	struct gpu_link_caps caps;
	struct gpu_mode_list modes;
};

/*
 * ==== The probes (host-tested over stand-in transports) ====
 */

/*
 * Probes a DisplayPort sink: its capabilities and its EDID, the link's
 * limits from the sink and the source (lanes and rate), and the modes.
 * Returns 0, ENXIO when no sink answers, or ENOENT when it names no mode
 * the link carries.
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
	uint32_t pixel_max_khz);

/*
 * Probes an HDMI or DVI sink: its EDID on the DDC, an HDMI sink when the
 * EDID says so and the port carries HDMI, the TMDS limits, and the
 * modes.  Returns 0, ENXIO when no sink answers, or ENOENT when it names
 * no mode the link carries.
 */
int
drv_xe_connector_probe_tmds(
	struct xe_connector *connector,
	const struct xe_port *port,
	xe_connector_edid_fn edid,
	void *edid_context,
	uint32_t pixel_max_khz);

/*
 * Chooses the DisplayPort link for one of the connector's modes.
 * Returns 0, or ENOSPC.
 */
int
drv_xe_connector_dp_link(
	const struct xe_connector *connector,
	const struct gpu_display_timing *timing,
	struct xe_dp_link *link);

/*
 * Finds a mode by its size and refresh (refresh 0: the first of that
 * size).  Returns 0 with its index, or EINVAL.
 */
int
drv_xe_connector_find(
	const struct xe_connector *connector,
	uint32_t width,
	uint32_t height,
	uint32_t refresh_millihz,
	uint32_t *index);

/*
 * Reads an EDID through a transport: the base block and the extensions
 * it announces, up to XE_CONNECTOR_EDID_BYTES.  Stores the bytes read.
 * Returns 0, or the transport's error for the base block (an extension
 * that cannot be read is left out).
 */
int
drv_xe_connector_read_edid(
	xe_connector_edid_fn edid,
	void *context,
	uint8_t *bytes,
	uint32_t *length);

#endif /* DRIVERS_GPU_XE_DISPLAY_CONNECTOR_H */
