/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The driver calls the lifetime test links against and never reaches: the
 * display, the Vulkan executor, the park and the parts of the GT the test's
 * requests do not touch.  Each names itself and stops the program.
 */

#include <stdio.h>
#include <stdlib.h>

#define LIFETIME_UNREACHED(name) \
	void name(void); \
	void \
	name(void) \
	{ \
		printf("host: unreached driver call " #name "\n"); \
		fflush(stdout); \
		abort(); \
	}

LIFETIME_UNREACHED(drv_dma_alloc_coherent)
LIFETIME_UNREACHED(drv_dma_free_coherent)
LIFETIME_UNREACHED(drv_dma_vector_count)
LIFETIME_UNREACHED(drv_dma_vector_segment)
LIFETIME_UNREACHED(drv_gpu_capacity_changed)
LIFETIME_UNREACHED(drv_i915_device_park_gt)
LIFETIME_UNREACHED(drv_i915_device_unpark_gt)
LIFETIME_UNREACHED(drv_i915_display_backlight_serve)
LIFETIME_UNREACHED(drv_i915_dma_in_range)
LIFETIME_UNREACHED(drv_i915_gt_display_unbind)
LIFETIME_UNREACHED(drv_i915_gt_ggtt_unbind)
LIFETIME_UNREACHED(drv_i915_head_frame)
LIFETIME_UNREACHED(drv_i915_head_stop)
LIFETIME_UNREACHED(drv_i915_overlay_available)
LIFETIME_UNREACHED(drv_i915_park_begin)
LIFETIME_UNREACHED(drv_i915_park_end)
LIFETIME_UNREACHED(drv_i915_park_entered)
LIFETIME_UNREACHED(drv_i915_park_left)
LIFETIME_UNREACHED(drv_i915_park_reached)
LIFETIME_UNREACHED(drv_i915_park_stays)
LIFETIME_UNREACHED(drv_i915_present_blob_frame)
LIFETIME_UNREACHED(drv_i915_present_frame)
LIFETIME_UNREACHED(drv_i915_present_hold_console)
LIFETIME_UNREACHED(drv_i915_present_hold_over)
LIFETIME_UNREACHED(drv_i915_present_hold_prepare)
LIFETIME_UNREACHED(drv_i915_present_hold_released)
LIFETIME_UNREACHED(drv_i915_present_hold_start)
LIFETIME_UNREACHED(drv_i915_present_lease_failed)
LIFETIME_UNREACHED(drv_i915_present_relight_begin)
LIFETIME_UNREACHED(drv_i915_present_unplug_pending)
LIFETIME_UNREACHED(drv_i915_present_window)
LIFETIME_UNREACHED(drv_i915_present_window_ready)
LIFETIME_UNREACHED(drv_i915_render_blob_attach)
LIFETIME_UNREACHED(drv_i915_render_blob_detach)
LIFETIME_UNREACHED(drv_i915_render_close)
LIFETIME_UNREACHED(drv_i915_render_describe_nv12)
LIFETIME_UNREACHED(drv_i915_render_execute)
LIFETIME_UNREACHED(drv_i915_render_get_capset)
LIFETIME_UNREACHED(drv_i915_render_open)
LIFETIME_UNREACHED(drv_i915_render_transport_reply)
LIFETIME_UNREACHED(drv_i915_udelay)
