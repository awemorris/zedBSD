/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SAGV of a display 9 node (xd9-sagv.c).
 *
 * SAGV lets the system agent change its voltage and clocks, and the
 * display's memory reads are blocked for as long as a change takes.  The
 * display 9 watermarks only allow that with one pipe lit, so the node
 * stops SAGV when a second pipe is about to be lit and lets it run again
 * when the lit pipes are one again.  Only a SAGV the node stopped is
 * started again.  A part without SAGV (the low power parts, which the
 * driver does not match, and a Skylake whose firmware answers that it has
 * none) is left alone.
 */

#ifndef DRIVERS_GPU_I915_DISPLAY_XD9_SAGV_H
#define DRIVERS_GPU_I915_DISPLAY_XD9_SAGV_H

struct i915_device;

/*
 * What the node remembers of the SAGV: whether the part has none to
 * control, and whether the node stopped it.  Zero is the start.
 */
struct i915_xd9_sagv {
	int uncontrolled;
	int stopped;
};

void drv_i915_xd9_sagv_pipes(struct i915_xd9_sagv *sagv, struct i915_device *device, unsigned pipes);

#endif /* DRIVERS_GPU_I915_DISPLAY_XD9_SAGV_H */
