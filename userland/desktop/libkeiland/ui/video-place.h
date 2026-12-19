/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where a video's surface goes so that the compositor's rounding covers the
 * hole of the window's frame (video-place.c).  Nothing here knows Wayland
 * or the window, so the host tests run it alone.  Nothing here leaves the
 * library.
 */

#ifndef KEIUI_VIDEO_PLACE_H
#define KEIUI_VIDEO_PLACE_H

#include <keiland/keiland_video.h>

#include <stdint.h>

/*
 * The video's surface in the compositor's logical units, and the shares of
 * the picture (0 to 1) it shows: the position and size are those of the
 * sub-surface and of its viewport's destination, the shares are the place's
 * widened by what the surface covers beyond the hole and clamped to the
 * picture.  exact is 0 when no place within the window covered the hole and
 * the surface was made to cover it all the same.
 */
struct keiui_video_geometry {
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	double src_x;
	double src_y;
	double src_width;
	double src_height;
	int exact;
};

/*
 * Reports a length in logical units in the pixels the compositor makes of it
 * at a scale (120ths): the length times the scale, a half rounded up.
 */
int64_t keiui_video_pixels(int64_t units, unsigned scale120);

/*
 * Makes the geometry of a place (a hole in the window's pixels) for a window
 * of a size in pixels at a scale (120ths; 0 is 100 %): the compositor rounds
 * the surface's position and size to pixels one at a time, and the surface
 * is the smallest one of a few near the hole's that covers the hole and
 * stays within the window.  Returns 0, or EINVAL for a place that is not
 * shown, has no size or a share of the picture of no size.
 */
int keiui_video_geometry(unsigned scale120, uint32_t window_width, uint32_t window_height, const struct kl_video_place *place, struct keiui_video_geometry *geometry);

#endif
