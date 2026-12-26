/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Lazily built 1/2-step downscaled copies (mip pyramid) owned by an img_hold,
 * and premultiplied local area averaging for partial source rectangles and
 * anisotropic downscales.
 */

#include "image/image.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <math.h>
#include <stdlib.h>

/* Minimum pixel count required before building a cached downscaled copy. */
#define IMG_MIP_MIN_PIXELS	((size_t)65536U)

/* Global memory ceiling across all cached downscaled copies. */
#define IMG_MIP_BYTES_MAX	((size_t)64 * 1024U * 1024U)

/* Highest mip level that can ever be needed within IMG_PIXELS_MAX. */
#define IMG_MIP_LEVEL_MAX	16

/*
 * Total pixel bytes currently allocated across all live mip levels.
 *
 * Updated atomically via compare-and-exchange on reservation and atomic
 * subtraction on release so concurrent builders never exceed
 * IMG_MIP_BYTES_MAX.
 */
static size_t img_mip_total_bytes;

static int img_mip_budget_take(size_t bytes);
static void img_mip_budget_give(size_t bytes);
static void img_mip_halve(const uint32_t *source, int source_width, int source_height, uint32_t *dest, int dest_width, int dest_height);
static void img_mip_halve_even(const uint32_t *source, int source_width, uint32_t *dest, int dest_width, int dest_height);
static void img_mip_halve_polyphase(const uint32_t *source, int source_width, int source_height, uint32_t *dest, int dest_width, int dest_height);
static uint32_t img_area_weight(int index, double low, double high);

/*
 * Computes the 1/2-step mip level needed for a downscale ratio.
 *
 * Ratio is source texels per destination pixel; returns 0 when below 2.0.
 */
int
img_mip_level(
	double ratio)
{
	int level;

	/* No mip level is needed when each destination pixel spans fewer than two source texels. */
	if (ratio < 2.0)
		return 0;

	/* Halves the ratio until the remaining scale lies in [1.0, 2.0). */
	level = 0;
	while (ratio >= 2.0 && level < IMG_MIP_LEVEL_MAX) {
		ratio *= 0.5;
		level++;
	}

	/* Reports the selected mip level. */
	return level;
}

/*
 * Reports whether a bitmap is eligible to cache downscaled copies on its hold.
 *
 * Small bitmaps, mutable or renewed bitmaps (such as canvases and videos),
 * and arena-backed bitmaps without a hold are excluded.
 */
int
img_bitmap_mip_eligible(
	const struct img_bitmap *bitmap)
{
	size_t count;
	int allowed;

	/* Rejects missing pixels, missing holds, or invalid dimensions. */
	if (bitmap == NULL || bitmap->pixels == NULL || bitmap->hold == NULL)
		return 0;
	if (bitmap->width <= 0 || bitmap->height <= 0)
		return 0;

	/* Rejects small images below the caching threshold. */
	count = (size_t)bitmap->width * (size_t)bitmap->height;
	if (count < IMG_MIP_MIN_PIXELS)
		return 0;

	/* Rejects mutable bitmaps, canvas records, frames, and video layers. */
	if (bitmap->lineage == 0U || bitmap->serial != bitmap->lineage)
		return 0;
	if (bitmap->record != NULL || bitmap->drawn != NULL || bitmap->layer != 0U)
		return 0;

	/* Verifies that the hold itself permits downscaled copies. */
	allowed = img_hold_allows_mip(bitmap->hold, bitmap->pixels);
	if (allowed == 0)
		return 0;

	/* Succeeded: this bitmap may cache downscaled copies. */
	return 1;
}

/*
 * Returns the requested 1/2-step mip level for an immutable bitmap, building
 * intermediate levels lazily on demand.
 *
 * Returns NULL when the bitmap is ineligible, memory is short, or the global
 * mip byte ceiling would be exceeded; callers fall back cleanly.
 */
const struct img_mip *
img_bitmap_mip(
	const struct img_bitmap *bitmap,
	int level)
{
	struct img_mip **slot;
	struct img_mip *node;
	struct img_mip *made;
	struct img_mip *expected;
	struct img_mip *result;
	const uint32_t *prev_pixels;
	int prev_width;
	int prev_height;
	int next_width;
	int next_height;
	int step;
	int eligible;
	int reserved;
	int published;
	size_t bytes;

	/* Checks that a positive level is requested on an eligible bitmap. */
	if (level <= 0)
		return NULL;
	eligible = img_bitmap_mip_eligible(bitmap);
	if (eligible == 0)
		return NULL;

	/* Walks or builds each 1/2 step up to the requested level. */
	prev_pixels = bitmap->pixels;
	prev_width = bitmap->width;
	prev_height = bitmap->height;
	slot = img_hold_mip_slot(bitmap->hold);
	result = NULL;
	for (step = 1; step <= level; step++) {
		if (prev_width <= 1 && prev_height <= 1)
			break;

		/* Reads an already-published level with acquire order. */
		node = portable_atomic_load(slot, PORTABLE_ACQUIRE);
		if (node == NULL) {
			next_width = prev_width > 1 ? prev_width / 2 : 1;
			next_height = prev_height > 1 ? prev_height / 2 : 1;
			bytes = (size_t)next_width * (size_t)next_height * sizeof(uint32_t);

			/* Reserves space under the global 64 MiB cap before allocating. */
			reserved = img_mip_budget_take(bytes);
			if (reserved == 0)
				return NULL;

			/* Allocates the mip descriptor and its pixel buffer. */
			made = calloc(1, sizeof(*made));
			if (made == NULL) {
				img_mip_budget_give(bytes);
				return NULL;
			}
			made->pixels = malloc(bytes);
			if (made->pixels == NULL) {
				free(made);
				img_mip_budget_give(bytes);
				return NULL;
			}

			/* Fills the new level by premultiplied averaging from the level above. */
			img_mip_halve(prev_pixels, prev_width, prev_height, made->pixels, next_width, next_height);
			made->width = next_width;
			made->height = next_height;
			made->bytes = bytes;
			made->next = NULL;
			wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)bytes);

			/* Publishes the completed level with release order; a loser frees its copy. */
			expected = NULL;
			published = portable_atomic_compare_exchange(slot, &expected, made, 0, PORTABLE_RELEASE, PORTABLE_ACQUIRE);
			if (published != 0) {
				node = made;
			} else {
				wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)made->bytes);
				img_mip_budget_give(made->bytes);
				free(made->pixels);
				free(made);
				node = expected;
			}
		}

		/* Advances to the published level and its child slot. */
		prev_pixels = node->pixels;
		prev_width = node->width;
		prev_height = node->height;
		slot = &node->next;
		result = node;
	}

	/* Succeeded: returns the deepest level reached. */
	return result;
}

/*
 * Computes the premultiplied area average over a continuous rectangle inside
 * [min_x, max_x) x [min_y, max_y).
 *
 * Texels outside the given bounds are never read, preventing color bleed
 * across sprite boundaries.  Returns straight 0xAARRGGBB.
 */
uint32_t
img_sample_area(
	const uint32_t *pixels,
	size_t stride,
	int min_x,
	int min_y,
	int max_x,
	int max_y,
	double low_x,
	double high_x,
	double low_y,
	double high_y)
{
	const uint32_t *row;
	uint64_t total_weight;
	uint64_t sum_a;
	uint64_t sum_r;
	uint64_t sum_g;
	uint64_t sum_b;
	uint64_t row_weight;
	uint64_t row_a;
	uint64_t row_r;
	uint64_t row_g;
	uint64_t row_b;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t wx;
	uint32_t wy;
	uint32_t share;
	uint32_t out_a;
	uint32_t out_r;
	uint32_t out_g;
	uint32_t out_b;
	int x0;
	int x1;
	int y0;
	int y1;
	int rx;
	int ry;
	int clamp_x;
	int clamp_y;

	/* Rejects an empty clamping region. */
	if (max_x <= min_x || max_y <= min_y)
		return 0U;

	/* Clamps the sampling footprint strictly inside the allowed source rectangle. */
	if (low_x < (double)min_x)
		low_x = (double)min_x;
	if (high_x > (double)max_x)
		high_x = (double)max_x;
	if (low_y < (double)min_y)
		low_y = (double)min_y;
	if (high_y > (double)max_y)
		high_y = (double)max_y;

	/* Falls back to the nearest clamped pixel if the footprint collapsed to zero area. */
	if (high_x <= low_x || high_y <= low_y) {
		clamp_x = (int)floor(low_x);
		if (clamp_x < min_x)
			clamp_x = min_x;
		if (clamp_x >= max_x)
			clamp_x = max_x - 1;
		clamp_y = (int)floor(low_y);
		if (clamp_y < min_y)
			clamp_y = min_y;
		if (clamp_y >= max_y)
			clamp_y = max_y - 1;
		return pixels[(size_t)clamp_y * stride + (size_t)clamp_x];
	}

	/* Finds the integer pixel range overlapping the clamped footprint. */
	x0 = (int)floor(low_x);
	x1 = (int)ceil(high_x);
	y0 = (int)floor(low_y);
	y1 = (int)ceil(high_y);
	if (x0 < min_x)
		x0 = min_x;
	if (x1 > max_x)
		x1 = max_x;
	if (y0 < min_y)
		y0 = min_y;
	if (y1 > max_y)
		y1 = max_y;

	/* Accumulates premultiplied channel sums weighted by pixel overlap area. */
	total_weight = 0U;
	sum_a = 0U;
	sum_r = 0U;
	sum_g = 0U;
	sum_b = 0U;
	for (ry = y0; ry < y1; ry++) {
		wy = img_area_weight(ry, low_y, high_y);
		if (wy == 0U)
			continue;
		row = pixels + (size_t)ry * stride;
		row_weight = 0U;
		row_a = 0U;
		row_r = 0U;
		row_g = 0U;
		row_b = 0U;
		for (rx = x0; rx < x1; rx++) {
			wx = img_area_weight(rx, low_x, high_x);
			if (wx == 0U)
				continue;
			pixel = row[rx];
			alpha = pixel >> 24;
			row_weight += (uint64_t)wx;
			if (alpha == 0U)
				continue;
			share = wx * alpha;
			row_a += (uint64_t)share;
			row_r += (uint64_t)share * (uint64_t)((pixel >> 16) & 0xffU);
			row_g += (uint64_t)share * (uint64_t)((pixel >> 8) & 0xffU);
			row_b += (uint64_t)share * (uint64_t)(pixel & 0xffU);
		}
		total_weight += (uint64_t)wy * row_weight;
		sum_a += (uint64_t)wy * row_a;
		sum_r += (uint64_t)wy * row_r;
		sum_g += (uint64_t)wy * row_g;
		sum_b += (uint64_t)wy * row_b;
	}

	/* Returns transparent black when nothing opaque was covered. */
	if (total_weight == 0U || sum_a == 0U)
		return 0U;

	/* Unpremultiplies by the exact accumulated alpha weight so transparent pixels never bleed. */
	out_a = (uint32_t)((sum_a + total_weight / 2U) / total_weight);
	if (out_a == 0U)
		return 0U;
	out_r = (uint32_t)((sum_r + sum_a / 2U) / sum_a);
	out_g = (uint32_t)((sum_g + sum_a / 2U) / sum_a);
	out_b = (uint32_t)((sum_b + sum_a / 2U) / sum_a);

	/* Succeeded: returns the averaged straight 0xAARRGGBB color. */
	return (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
}

/*
 * Frees an entire mip chain and updates both the global mip budget and
 * image memory statistics.
 */
void
img_mip_release(
	struct img_mip *mip)
{
	struct img_mip *next;

	/* Walks the chain freeing every level and returning its byte budget. */
	while (mip != NULL) {
		next = mip->next;
		wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)mip->bytes);
		img_mip_budget_give(mip->bytes);
		free(mip->pixels);
		free(mip);
		mip = next;
	}
}

/*
 * Reports the total pixel bytes currently held by all live mip levels.
 */
size_t
img_mip_bytes_used(
	void)
{
	size_t used;

	/* Reads the global mip byte counter. */
	used = portable_atomic_load(&img_mip_total_bytes, PORTABLE_RELAXED);

	/* Reports the current total mip bytes. */
	return used;
}

/* Reserves bytes against the global 64 MiB mip ceiling; returns 1 on success. */
static int
img_mip_budget_take(
	size_t bytes)
{
	size_t current;
	size_t desired;
	int swapped;

	/* Atomically checks and adds bytes without exceeding IMG_MIP_BYTES_MAX. */
	current = portable_atomic_load(&img_mip_total_bytes, PORTABLE_RELAXED);
	for (;;) {
		if (bytes > IMG_MIP_BYTES_MAX || current > IMG_MIP_BYTES_MAX - bytes)
			return 0;
		desired = current + bytes;
		swapped = portable_atomic_compare_exchange(&img_mip_total_bytes, &current, desired, 0, PORTABLE_RELAXED, PORTABLE_RELAXED);
		if (swapped != 0)
			return 1;
	}
}

/* Returns bytes to the global mip budget after freeing a level. */
static void
img_mip_budget_give(
	size_t bytes)
{
	/* Subtracts the freed level's bytes from the global total. */
	portable_atomic_fetch_sub(&img_mip_total_bytes, bytes, PORTABLE_RELAXED);
}

/* Halves an image into dest using premultiplied averaging. */
static void
img_mip_halve(
	const uint32_t *source,
	int source_width,
	int source_height,
	uint32_t *dest,
	int dest_width,
	int dest_height)
{
	/* Uses the fast 2x2 path when both source dimensions are even and at least 2. */
	if (source_width >= 2 && source_height >= 2 && (source_width & 1) == 0 && (source_height & 1) == 0) {
		img_mip_halve_even(source, source_width, dest, dest_width, dest_height);
		return;
	}

	/* Handles odd dimensions and 1-pixel edges with exact polyphase box weights. */
	img_mip_halve_polyphase(source, source_width, source_height, dest, dest_width, dest_height);
}

/* Fast 2x2 premultiplied box filter for even source dimensions. */
static void
img_mip_halve_even(
	const uint32_t *source,
	int source_width,
	uint32_t *dest,
	int dest_width,
	int dest_height)
{
	const uint32_t *row0;
	const uint32_t *row1;
	uint32_t *out;
	uint32_t p0;
	uint32_t p1;
	uint32_t p2;
	uint32_t p3;
	uint32_t a0;
	uint32_t a1;
	uint32_t a2;
	uint32_t a3;
	uint32_t sum_a;
	uint32_t sum_r;
	uint32_t sum_g;
	uint32_t sum_b;
	uint32_t out_a;
	uint32_t out_r;
	uint32_t out_g;
	uint32_t out_b;
	int x;
	int y;

	/* Averages each 2x2 source block into one output pixel. */
	for (y = 0; y < dest_height; y++) {
		row0 = source + (size_t)(y * 2) * (size_t)source_width;
		row1 = row0 + (size_t)source_width;
		out = dest + (size_t)y * (size_t)dest_width;
		for (x = 0; x < dest_width; x++) {
			p0 = row0[x * 2];
			p1 = row0[x * 2 + 1];
			p2 = row1[x * 2];
			p3 = row1[x * 2 + 1];

			/* All four pixels opaque: direct channel average without division. */
			if (((p0 & p1 & p2 & p3) >> 24) == 0xffU) {
				out_r = (((p0 >> 16) & 0xffU) + ((p1 >> 16) & 0xffU) + ((p2 >> 16) & 0xffU) + ((p3 >> 16) & 0xffU) + 2U) >> 2;
				out_g = (((p0 >> 8) & 0xffU) + ((p1 >> 8) & 0xffU) + ((p2 >> 8) & 0xffU) + ((p3 >> 8) & 0xffU) + 2U) >> 2;
				out_b = ((p0 & 0xffU) + (p1 & 0xffU) + (p2 & 0xffU) + (p3 & 0xffU) + 2U) >> 2;
				out[x] = 0xff000000U | (out_r << 16) | (out_g << 8) | out_b;
				continue;
			}

			/* General alpha: weigh each pixel's RGB by its own alpha. */
			a0 = p0 >> 24;
			a1 = p1 >> 24;
			a2 = p2 >> 24;
			a3 = p3 >> 24;
			sum_a = a0 + a1 + a2 + a3;
			if (sum_a == 0U) {
				out[x] = 0U;
				continue;
			}
			out_a = (sum_a + 2U) >> 2;
			if (out_a == 0U) {
				out[x] = 0U;
				continue;
			}
			sum_r = ((p0 >> 16) & 0xffU) * a0 + ((p1 >> 16) & 0xffU) * a1 + ((p2 >> 16) & 0xffU) * a2 + ((p3 >> 16) & 0xffU) * a3;
			sum_g = ((p0 >> 8) & 0xffU) * a0 + ((p1 >> 8) & 0xffU) * a1 + ((p2 >> 8) & 0xffU) * a2 + ((p3 >> 8) & 0xffU) * a3;
			sum_b = (p0 & 0xffU) * a0 + (p1 & 0xffU) * a1 + (p2 & 0xffU) * a2 + (p3 & 0xffU) * a3;
			out_r = (sum_r + sum_a / 2U) / sum_a;
			out_g = (sum_g + sum_a / 2U) / sum_a;
			out_b = (sum_b + sum_a / 2U) / sum_a;
			out[x] = (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
		}
	}
}

/* Exact polyphase box filter for odd source dimensions or 1-pixel axes. */
static void
img_mip_halve_polyphase(
	const uint32_t *source,
	int source_width,
	int source_height,
	uint32_t *dest,
	int dest_width,
	int dest_height)
{
	uint64_t wx[3];
	uint64_t wy[3];
	uint64_t total_weight;
	uint64_t sum_a;
	uint64_t sum_r;
	uint64_t sum_g;
	uint64_t sum_b;
	uint64_t weight;
	uint64_t share;
	const uint32_t *row;
	uint32_t *out;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t out_a;
	uint32_t out_r;
	uint32_t out_g;
	uint32_t out_b;
	int taps_x;
	int taps_y;
	int x;
	int y;
	int tx;
	int ty;

	/* Computes each destination pixel from 1, 2, or 3 taps per axis. */
	for (y = 0; y < dest_height; y++) {
		if (source_height == 1) {
			taps_y = 1;
			wy[0] = 1U;
		} else if ((source_height & 1) == 0) {
			taps_y = 2;
			wy[0] = 1U;
			wy[1] = 1U;
		} else {
			taps_y = 3;
			wy[0] = (uint64_t)(dest_height - y);
			wy[1] = (uint64_t)dest_height;
			wy[2] = (uint64_t)(y + 1);
		}
		out = dest + (size_t)y * (size_t)dest_width;
		for (x = 0; x < dest_width; x++) {
			if (source_width == 1) {
				taps_x = 1;
				wx[0] = 1U;
			} else if ((source_width & 1) == 0) {
				taps_x = 2;
				wx[0] = 1U;
				wx[1] = 1U;
			} else {
				taps_x = 3;
				wx[0] = (uint64_t)(dest_width - x);
				wx[1] = (uint64_t)dest_width;
				wx[2] = (uint64_t)(x + 1);
			}
			total_weight = 0U;
			sum_a = 0U;
			sum_r = 0U;
			sum_g = 0U;
			sum_b = 0U;
			for (ty = 0; ty < taps_y; ty++) {
				row = source + (size_t)(y * 2 + ty) * (size_t)source_width;
				for (tx = 0; tx < taps_x; tx++) {
					weight = wx[tx] * wy[ty];
					total_weight += weight;
					pixel = row[x * 2 + tx];
					alpha = pixel >> 24;
					if (alpha == 0U)
						continue;
					share = weight * (uint64_t)alpha;
					sum_a += share;
					sum_r += share * (uint64_t)((pixel >> 16) & 0xffU);
					sum_g += share * (uint64_t)((pixel >> 8) & 0xffU);
					sum_b += share * (uint64_t)(pixel & 0xffU);
				}
			}
			if (total_weight == 0U || sum_a == 0U) {
				out[x] = 0U;
				continue;
			}
			out_a = (uint32_t)((sum_a + total_weight / 2U) / total_weight);
			if (out_a == 0U) {
				out[x] = 0U;
				continue;
			}
			out_r = (uint32_t)((sum_r + sum_a / 2U) / sum_a);
			out_g = (uint32_t)((sum_g + sum_a / 2U) / sum_a);
			out_b = (uint32_t)((sum_b + sum_a / 2U) / sum_a);
			out[x] = (out_a << 24) | (out_r << 16) | (out_g << 8) | out_b;
		}
	}
}

/* Computes the overlap of [index, index + 1] with [low, high] in 256ths. */
static uint32_t
img_area_weight(
	int index,
	double low,
	double high)
{
	double start;
	double end;
	int scaled;

	/* Intersects the unit pixel span with the footprint interval. */
	start = (double)index;
	if (low > start)
		start = low;
	end = (double)index + 1.0;
	if (high < end)
		end = high;
	if (end <= start)
		return 0U;

	/* Converts the overlap fraction to an integer in [0, 256]. */
	scaled = (int)((end - start) * 256.0 + 0.5);
	if (scaled < 0)
		scaled = 0;
	if (scaled > 256)
		scaled = 256;

	/* Reports the overlap weight in 256ths. */
	return (uint32_t)scaled;
}
