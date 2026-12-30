/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The SAGV of a display 9 node (see xd9-sagv.h).
 */

#include "xd9-sagv.h"

#include "../device-info.h"
#include "../i915.h"
#include "../power.h"
#include "../intel/display-regs-xd9.h"

#include <drivers/kapi/klog.h>

#include <uapi/errno.h>

static int i915_xd9_sagv_present(const struct i915_device *device);

/*
 * Stops the SAGV when two pipes or more are lit and lets it run again when
 * one is, for the pipes lit after the change the caller is making (call
 * it before a pipe is lit, and after one is darkened).  Stopping asks the
 * mailbox again and again for a millisecond at least, until its reply says
 * the SAGV is stopped; starting only sends the request.  A failure other
 * than a Skylake that has no SAGV is logged and the next call tries again.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_sagv_enable, skl_sagv_disable, and the one pipe SAGV needs in
 * skl_crtc_can_enable_sagv).
 */
void
drv_i915_xd9_sagv_pipes(
	struct i915_xd9_sagv *sagv,
	struct i915_device *device,
	unsigned pipes)
{
	struct i915_gt *gt;
	int error;

	/* A part without SAGV, or one the firmware said has none. */
	if (!i915_xd9_sagv_present(device) || sagv->uncontrolled)
		return;

	gt = &device->gt;
	if (pipes >= 2U && !sagv->stopped) {
		/* A second pipe: the SAGV is stopped before it is lit. */
		error = drv_i915_pcode_request(&gt->sb_lock, &gt->mmio, I915_XD9_PCODE_SAGV_CONTROL, I915_XD9_SAGV_DISABLE,
		    I915_XD9_SAGV_IS_DISABLED, I915_XD9_SAGV_IS_DISABLED, 1);
		if (error == ENXIO && gt->info.platform == I915_PLATFORM_SKYLAKE) {
			sagv->uncontrolled = 1;
			kern_logf("i915: xd9-node: the firmware has no SAGV; it is not controlled\n");
			return;
		}
		if (error != 0) {
			kern_logf("i915: xd9-node: SAGV could not be stopped for %u pipes: %d\n", pipes, error);
			return;
		}
		sagv->stopped = 1;
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-node: SAGV disabled for %u pipes\n", pipes);
	} else if (pipes < 2U && sagv->stopped) {
		/* One pipe again: the SAGV the node stopped runs again. */
		error = drv_i915_pcode_write(&gt->sb_lock, &gt->mmio, I915_XD9_PCODE_SAGV_CONTROL, I915_XD9_SAGV_ENABLE);
		if (error == ENXIO && gt->info.platform == I915_PLATFORM_SKYLAKE) {
			sagv->uncontrolled = 1;
			sagv->stopped = 0;
			return;
		}
		if (error != 0) {
			kern_logf("i915: xd9-node: SAGV could not be started again: %d\n", error);
			return;
		}
		sagv->stopped = 0;
		kern_logf_debug(KERN_LOG_CLASS_I915, "i915: xd9-node: SAGV enabled again (one pipe)\n");
	}
}

/*
 * Reports nonzero when the part has SAGV to control: a display 9 part that
 * is not a low power one (the driver matches Skylake, Kaby Lake, Coffee
 * Lake and Comet Lake, and no other).
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_display_device.h
 * (HAS_SAGV).
 */
static int
i915_xd9_sagv_present(
	const struct i915_device *device)
{
	/* Display 9 only. */
	if (device->gt.graphics_ver != 9U)
		return 0;

	/* The parts of the big cores. */
	switch (device->gt.info.platform) {
	case I915_PLATFORM_SKYLAKE:
	case I915_PLATFORM_KABYLAKE:
	case I915_PLATFORM_COFFEELAKE:
	case I915_PLATFORM_COMETLAKE:
		return 1;
	default:
		return 0;
	}
}
