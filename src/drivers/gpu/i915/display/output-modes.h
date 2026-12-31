/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The modes of an external output (output-modes.c).
 *
 * The list of an HDMI or a Type-C DisplayPort connector is every timing of
 * its sink's EDID that the port's link, PLL and frame buffer take, chosen
 * and ordered by the shared mode code (the default first).  The built-in
 * panel and the resident output are not listed here: they keep their one
 * mode.
 */

#ifndef DRIVERS_GPU_I915_DISPLAY_OUTPUT_MODES_H
#define DRIVERS_GPU_I915_DISPLAY_OUTPUT_MODES_H

#include "internal.h"

#include <drivers/gpu/display/modes.h>

/*
 * What the modes of an external output are made of: the port's platform and
 * DDI, whether it is DisplayPort, the sink's EDID, and for DisplayPort what
 * the probe found and the fallback's limits (0: none).  The caller keeps
 * everything it points at for the call.
 */
struct i915_output_modes_facts {
	const struct i915_xd_platform *platform;
	unsigned ddi;
	int dp;
	const uint8_t *edid;
	unsigned edid_bytes;
	const struct i915_xd_dp_probe *sink;
	int max_rate_khz;
	int max_lanes;
	uint32_t ref_khz;
	uint32_t pixel_max_khz;
};

/* Copies a listed timing into a mode; the size in mm and the depth stay as mode has them. */
void drv_i915_output_mode_from_timing(const struct gpu_display_timing *timing, struct i915_display_mode *mode);

/* Lists the modes the facts allow, the default first: 0, ENOENT without an EDID or a mode, or ENOMEM.  Pure but for memory. */
int drv_i915_output_modes_list(const struct i915_output_modes_facts *facts, struct gpu_mode_list *list);

/* Lists a connected external connector's modes: 0, or an error when it is shown in its one mode only. */
int drv_i915_output_modes(struct i915_display *display, unsigned connector, struct gpu_mode_list *list);

/* Makes next the output from in another listed timing, its link and PLL planned; nothing is written.  0, or EINVAL. */
int drv_i915_output_retimed(struct i915_display *display, const struct i915_display_output *from, const struct gpu_display_timing *timing, struct i915_display_output *next);

#endif
