/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where a video's surface goes: the compositor shows a surface of logical
 * units at pixels it rounds one number at a time (its position, and its size
 * apart), so a surface the size of a hole of the window's frame may leave a
 * pixel of the hole uncovered.  The place is chosen among a few near the
 * hole's so that the pixels the compositor makes cover it.
 */

#include "video-place.h"

#include <errno.h>
#include <string.h>

/* The compositor's denominator: a scale of 120 is 100 %. */
#define VIDEO_SCALE_ONE	120

/* How many places of an axis are tried: the start and the one before it, the size and the two after it. */
#define VIDEO_STARTS	2
#define VIDEO_SIZES	3

/* The most units a search past those places adds to the size to cover the hole. */
#define VIDEO_COVER_MOST	8

static int64_t video_floor(int64_t number, int64_t divisor);
static int64_t video_ceil(int64_t number, int64_t divisor);
static int video_axis(unsigned scale120, int64_t window, int64_t first, int64_t length, int64_t *start, int64_t *size, int64_t *covered_first, int64_t *covered_end);
static void video_axis_cover(unsigned scale120, int64_t first, int64_t length, int64_t *start, int64_t *size, int64_t *covered_first, int64_t *covered_end);
static void video_share(double first, double length, int64_t hole_first, int64_t hole_length, int64_t covered_first, int64_t covered_end, double *begin, double *size);

/*
 * Reports a length in logical units in the pixels the compositor makes of
 * it at a scale (120ths): the length times the scale, a half rounded up.
 */
int64_t
keiui_video_pixels(
	int64_t units,
	unsigned scale120)
{
	int64_t pixels;

	/* floor(units * scale / 120 + 1/2), the compositor's rule for a position and a size. */
	pixels = video_floor(units * (int64_t)scale120 + VIDEO_SCALE_ONE / 2, VIDEO_SCALE_ONE);

	/* Succeeded: the pixels. */
	return pixels;
}

/*
 * Makes the geometry of a place (a hole in the window's pixels) for a window
 * of a size in pixels at a scale (120ths; 0 is 100 %): the compositor
 * rounds the surface's position and size to pixels one at a time, and the
 * surface is the smallest one of a few near the hole's that covers the hole
 * and stays within the window.  Returns 0, or EINVAL for a place that is not
 * shown, has no size or a share of the picture of no size.
 */
int
keiui_video_geometry(
	unsigned scale120,
	uint32_t window_width,
	uint32_t window_height,
	const struct kl_video_place *place,
	struct keiui_video_geometry *geometry)
{
	int64_t covered_first[2];
	int64_t covered_end[2];
	int64_t start[2];
	int64_t size[2];
	int exact[2];

	/* Refuses a place that is not shown, or has no size or no share of the picture. */
	if (place == NULL || geometry == NULL || !place->shown)
		return EINVAL;
	if (place->width == 0U || place->height == 0U)
		return EINVAL;
	if (!(place->src_width > 0.0) || !(place->src_height > 0.0))
		return EINVAL;

	/* No scale told is 100 %. */
	if (scale120 == 0U)
		scale120 = VIDEO_SCALE_ONE;

	/* Chooses the surface of the horizontal axis, then of the vertical one. */
	exact[0] = video_axis(scale120, (int64_t)window_width, (int64_t)place->x, (int64_t)place->width, &start[0], &size[0], &covered_first[0], &covered_end[0]);
	exact[1] = video_axis(scale120, (int64_t)window_height, (int64_t)place->y, (int64_t)place->height, &start[1], &size[1], &covered_first[1], &covered_end[1]);

	/* Makes the surface's place and size. */
	memset(geometry, 0, sizeof(*geometry));
	geometry->x = (int32_t)start[0];
	geometry->y = (int32_t)start[1];
	geometry->width = (uint32_t)size[0];
	geometry->height = (uint32_t)size[1];

	/* Widens the shares of the picture by the pixels the surface covers beyond the hole. */
	video_share(place->src_x, place->src_width, (int64_t)place->x, (int64_t)place->width, covered_first[0], covered_end[0], &geometry->src_x, &geometry->src_width);
	video_share(place->src_y, place->src_height, (int64_t)place->y, (int64_t)place->height, covered_first[1], covered_end[1], &geometry->src_y, &geometry->src_height);
	geometry->exact = 0;
	if (exact[0] && exact[1])
		geometry->exact = 1;

	/* Succeeded: the surface covers the hole. */
	return 0;
}

/* Reports a number divided by a positive divisor, rounded down. */
static int64_t
video_floor(
	int64_t number,
	int64_t divisor)
{
	int64_t quotient;

	/* C rounds toward zero: a negative number with a remainder is one lower. */
	quotient = number / divisor;
	if (number % divisor != 0 && number < 0)
		quotient--;

	/* Succeeded: the quotient rounded down. */
	return quotient;
}

/* Reports a number divided by a positive divisor, rounded up. */
static int64_t
video_ceil(
	int64_t number,
	int64_t divisor)
{
	int64_t quotient;

	/* C rounds toward zero: a positive number with a remainder is one higher. */
	quotient = number / divisor;
	if (number % divisor != 0 && number > 0)
		quotient++;

	/* Succeeded: the quotient rounded up. */
	return quotient;
}

/*
 * Chooses the surface of one axis for a hole of pixels from first, length
 * long, in a window window pixels long: the start and the size in logical
 * units, and the pixels the compositor makes of them, covered_first to
 * covered_end.  Of the starts and sizes near the hole's (the start the
 * nearest unit and the one before, the size the nearest length and the two
 * after) the best has its pixels begin no later than the hole, end no sooner
 * and end within the window, with the fewest pixels outside the hole.
 * Returns 1 for it; when there is none, 0 with the smallest surface that
 * covers the hole (it may reach a pixel past the window's end).
 */
static int
video_axis(
	unsigned scale120,
	int64_t window,
	int64_t first,
	int64_t length,
	int64_t *start,
	int64_t *size,
	int64_t *covered_first,
	int64_t *covered_end)
{
	int64_t start_near;
	int64_t size_near;
	int64_t best_cost;
	int64_t candidate_start;
	int64_t candidate_size;
	int64_t begin;
	int64_t end;
	int64_t cost;
	int found;
	int start_index;
	int size_index;

	/* Finds the units nearest the hole's first pixel and length. */
	start_near = video_floor(first * VIDEO_SCALE_ONE + (int64_t)scale120 / 2, (int64_t)scale120);
	size_near = video_floor(length * VIDEO_SCALE_ONE + (int64_t)scale120 / 2, (int64_t)scale120);

	/* Tries each start and size near them for the one that wastes the fewest pixels. */
	found = 0;
	best_cost = 0;
	for (start_index = 0;
	     start_index < VIDEO_STARTS;
	     start_index++) {
		candidate_start = start_near - start_index;
		for (size_index = 0;
		     size_index < VIDEO_SIZES;
		     size_index++) {
			candidate_size = size_near + size_index;
			if (candidate_size <= 0)
				continue;

			/* Keeps a place that covers the hole within the window. */
			begin = keiui_video_pixels(candidate_start, scale120);
			end = begin + keiui_video_pixels(candidate_size, scale120);
			if (begin > first || end < first + length || end > window)
				continue;

			/* Keeps the first of the places that waste the fewest pixels. */
			cost = (first - begin) + (end - (first + length));
			if (found && cost >= best_cost)
				continue;
			found = 1;
			best_cost = cost;
			*start = candidate_start;
			*size = candidate_size;
			*covered_first = begin;
			*covered_end = end;
		}
	}

	/* Reports the best place. */
	if (found)
		return 1;

	/* No place covers the hole within the window: covers it past the window's end. */
	video_axis_cover(scale120, first, length, start, size, covered_first, covered_end);

	/* Reports that the place is not one the hole fits. */
	return 0;
}

/*
 * Chooses the smallest surface of one axis that covers a hole of pixels
 * from first, length long, wherever it ends: the start is the unit the first
 * pixel is in (or the one before, when the compositor rounds it past the
 * pixel), the size as many units as cover the end.
 */
static void
video_axis_cover(
	unsigned scale120,
	int64_t first,
	int64_t length,
	int64_t *start,
	int64_t *size,
	int64_t *covered_first,
	int64_t *covered_end)
{
	int64_t candidate_start;
	int64_t candidate_size;
	int64_t begin;
	int64_t end;
	int index;

	/* Starts at the unit the first pixel is in, which the compositor never rounds past it. */
	candidate_start = video_floor(first * VIDEO_SCALE_ONE, (int64_t)scale120);
	begin = keiui_video_pixels(candidate_start, scale120);
	while (begin > first) {
		candidate_start--;
		begin = keiui_video_pixels(candidate_start, scale120);
	}

	/* Takes as many units as reach the hole's end, and more while the compositor's rounding falls short. */
	candidate_size = video_ceil((first + length) * VIDEO_SCALE_ONE, (int64_t)scale120) - candidate_start;
	if (candidate_size <= 0)
		candidate_size = 1;
	end = begin + keiui_video_pixels(candidate_size, scale120);
	for (index = 0;
	     index < VIDEO_COVER_MOST && end < first + length;
	     index++) {
		candidate_size++;
		end = begin + keiui_video_pixels(candidate_size, scale120);
	}

	/* Succeeded: the surface that covers the hole. */
	*start = candidate_start;
	*size = candidate_size;
	*covered_first = begin;
	*covered_end = end;
}

/*
 * Makes the share of the picture an axis shows from the surface that covers
 * more than the hole: the hole's pixels from hole_first, hole_length long,
 * show the share from first, length long (0 to 1), so the covered pixels
 * show it widened, then clamped to the picture.  A clamp that leaves nothing
 * keeps the hole's own.
 */
static void
video_share(
	double first,
	double length,
	int64_t hole_first,
	int64_t hole_length,
	int64_t covered_first,
	int64_t covered_end,
	double *begin,
	double *size)
{
	double per_pixel;
	double low;
	double high;

	/* Finds the share one pixel of the hole shows, and the shares the covered pixels span. */
	per_pixel = length / (double)hole_length;
	low = first + (double)(covered_first - hole_first) * per_pixel;
	high = first + (double)(covered_end - hole_first) * per_pixel;

	/* Keeps the shares within the picture. */
	if (low < 0.0)
		low = 0.0;
	if (high > 1.0)
		high = 1.0;

	/* Nothing is left within the picture: the hole's own share. */
	if (high <= low) {
		*begin = first;
		*size = length;
		return;
	}

	/* Succeeded: the widened share. */
	*begin = low;
	*size = high - low;
}
