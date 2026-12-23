/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bridge: the compositor draws on one GPU (which may have no display)
 * and shows the picture on a display of another.  The drawn picture is read
 * back into host memory, handed to a thread of the bridge, and uploaded to a
 * swapchain of the display's GPU; the cursor is laid over it on that side so
 * that it moves without waiting for a frame.
 */

#ifndef KWL_BRIDGE_H
#define KWL_BRIDGE_H

#include "bridge-rules.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct kwl_server;

/* The bridge's state, which compose->bridge points to while the bridge is open. */
struct kwl_bridge;

/* What the last picture shown was, for a test image's capture. */
struct kwl_bridge_shot {
	/* One of the KWL_BRIDGE_PATH_ values. */
	unsigned path;
	/* Where the picture sits in the display's mode, and the scale it was enlarged by. */
	struct kwl_bridge_rect rect;
	uint32_t scale;
	/* Where the cursor was laid, its top left (the pointer minus the hotspot); INT32_MIN for both when it was not laid. */
	int32_t cursor_x;
	int32_t cursor_y;
};

/*
 * Makes what the bridge needs on the scanout device, without starting its
 * thread.
 *
 * On the scanout device (compose->scanout_physical): a VkDevice with one
 * graphics queue and VK_KHR_swapchain, the first display that can show an
 * unrotated image, its list of modes, and the mode the picture is shown in
 * (kwl_bridge_mode_pick, with the display's current size as native and
 * server->scanout_exact), with the picture's place in it (kwl_bridge_fit).
 * It logs the choice as "KWL BRIDGE mode".  The cursor's arrow pixels are
 * made at the cursor scale.
 *
 * Errors: ENODEV (the scanout device has no usable display), ENOTSUP (no
 * mode can hold the picture), ENOMEM, EIO (a Vulkan call failed).  On an
 * error everything made is destroyed and compose->bridge stays NULL;
 * kwl_compose_open turns every error into EIO.
 */
int kwl_bridge_open(struct kwl_server *server);

/* Starts the bridge's thread.  Called once, after the open and before the event loop. */
int kwl_bridge_start(struct kwl_server *server);

/*
 * Called by the render thread after a frame is read back: hands the pixels
 * (width x height, BGRA, rows packed) to the bridge's thread without
 * waiting.  A frame of another size is only counted as dropped.
 */
void kwl_bridge_frame(struct kwl_bridge *bridge, const void *pixels, uint32_t width, uint32_t height);

/*
 * Called by the render thread for each picture it read back: microseconds is how long the read back took (it is
 * the window's longest that the statistics show) and failed is nonzero when the read back failed, in which case the
 * picture is not handed on and is counted as dropped.
 */
void kwl_bridge_readback_done(struct kwl_bridge *bridge, uint64_t microseconds, int failed);

/*
 * Called by the render thread for each frame the GPU finished: microseconds is how long the frame took from its
 * submission to its fence (the window's longest is what the statistics show).  Does nothing for a NULL bridge.
 */
void kwl_bridge_gpu_done(struct kwl_bridge *bridge, uint64_t microseconds);

/*
 * Called by the main thread once on each turn of the event loop: passes on
 * whether the pointer shows, reports a failure of the bridge's thread, and
 * logs its statistics at their interval.
 */
void kwl_bridge_tick(struct kwl_server *server);

/* Drops the statistics' counts without saying them (a secret's typing, input-secret.c). */
void kwl_bridge_forget(struct kwl_server *server);

/* Tells whether the bridge lays the cursor itself (1 while it is open, a drag included), else 0. */
int kwl_bridge_cursor_takes(const struct kwl_server *server);

/*
 * Stops the bridge and releases everything it made, the display included.
 *
 * Safe to call more than once and when the bridge was never opened.  The
 * render thread must have stopped, and the Vulkan instance must still exist.
 */
void kwl_bridge_close(struct kwl_server *server);

/*
 * For a test image only: copies the last picture shown (cursor laid, in
 * the BGRA order before any swizzle) into pixels and describes it in info.
 * Returns 0, EINVAL (size is too small) or ENOENT (nothing shown yet, or no
 * bridge).
 */
int kwl_bridge_snapshot(struct kwl_server *server, void *pixels, size_t size, struct kwl_bridge_shot *info);

#ifdef __cplusplus
}
#endif

#endif
