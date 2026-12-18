/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan of the universal planes of the panel's pipe (see planes.h).
 *
 * Everything here is arithmetic over the arguments: no register, no lock,
 * no allocation.  The host test compiles this file alone, so it calls
 * nothing outside its own functions and the C standard's integer types.
 */

#include "planes.h"

#include <uapi/errno.h>
#include <stddef.h>

/*
 * The 16.16 fixed point's one, the largest value a level's 16-bit field
 * holds (XE_PLANES_TOO_BIG is the value no part holds, so a level reaching
 * it is refused), and the divisor of the first method's arithmetic.
 */
#define XE_PLANES_FIXED_ONE		0x10000ULL
#define XE_PLANES_FIELD_MAX		0xffffULL
#define XE_PLANES_METHOD1_DIVISOR	(1000ULL * XE_PLANES_BLOCK_BYTES)

/* The levels one plane's watermarks hold in all: the levels, the transition, the SAGV level and its transition. */
#define XE_PLANES_WM_ENTRIES		(XE_WM_LEVELS + 3U)

/* The largest 64-bit and 32-bit values, as the saturating arithmetic reports them. */
#define XE_PLANES_U64_MAX		0xffffffffffffffffULL
#define XE_PLANES_U32_MAX		0xffffffffULL

/*
 * The facts of one layout's watermark arithmetic for one surface: the
 * blocks the surface needs per line (16.16), the Tile4 minimum (16.16), the
 * line time rounded up to microseconds, the plane's pixel rate, the bytes of
 * a sample and the pipe's line total.  Built by xe_planes_params_make() and
 * read by the level functions; it lives on the stack of one
 * drv_xe_planes_wm() call.
 */
struct xe_planes_params {
	uint64_t bytes_per_line;
	uint64_t blocks_per_line;
	uint64_t y_tile_minimum;
	uint64_t linetime_us;
	uint64_t plane_rate;
	unsigned cpp;
	int tiled;
	uint64_t htotal;
};

/* Fills a block of memory with zeros. */
static void xe_planes_zero(void *target, size_t size);
/* Divides rounding up, without forming numerator + denominator - 1. */
static uint64_t xe_planes_div_up(uint64_t numerator, uint64_t denominator);
/* Multiplies two 64-bit values, stopping at the largest. */
static uint64_t xe_planes_mul_sat(uint64_t left, uint64_t right);
/* Adds two 64-bit values, stopping at the largest. */
static uint64_t xe_planes_add_sat(uint64_t left, uint64_t right);
/* Works out first * second / divisor rounded up from the full 128-bit product, stopping at the largest. */
static uint64_t xe_planes_mul_div_up(uint64_t first, uint64_t second, uint64_t divisor);
/* Reports the smaller of two values. */
static uint64_t xe_planes_min(uint64_t left, uint64_t right);
/* Reports the larger of two values. */
static uint64_t xe_planes_max(uint64_t left, uint64_t right);
/* Measures the areas a surface's rates are scaled by. */
static void xe_planes_areas(const struct xe_planes_surface *surface, uint64_t *own_area, uint64_t *rate_area, uint64_t *dst_area);
/* Builds the watermark arithmetic's facts for one surface in one layout. */
static void xe_planes_params_make(const struct xe_planes_pipe *pipe, const struct xe_planes_surface *surface, unsigned layout, struct xe_planes_params *params);
/* Computes one watermark level at a latency. */
static void xe_planes_level(const struct xe_planes_params *params, uint64_t latency_us, const struct xe_wm_level *prev, struct xe_wm_level *level);
/* Computes a transition level from the level it follows. */
static void xe_planes_transition(const struct xe_planes_params *params, const struct xe_wm_level *base, struct xe_wm_level *trans);
/* Computes all of one plane's watermarks in one layout. */
static void xe_planes_wm_layout(const struct xe_planes_pipe *pipe, const struct xe_planes_surface *surface, unsigned layout, struct xe_planes_wm *wm);
/* Lists a plane's watermark levels in one array of pointers. */
static void xe_planes_wm_list(struct xe_planes_wm *wm, struct xe_wm_level **list);
/* Lists a plane's watermark levels in one array of pointers, read only. */
static void xe_planes_wm_list_const(const struct xe_planes_wm *wm, const struct xe_wm_level **list);
/* Merges the watermarks of two layouts, field by field, into the larger of the two. */
static void xe_planes_wm_merge(const struct xe_planes_wm *first, const struct xe_planes_wm *second, struct xe_planes_wm *merged);
/* Reports whether a level's smallest part is more than a part of the given blocks, or no part at all. */
static int xe_planes_level_too_big(const struct xe_wm_level *level, uint64_t part);
/* Turns a level off (the whole level zeroed) when a part of the given blocks cannot hold it. */
static void xe_planes_level_fit(struct xe_wm_level *level, uint64_t part);
/* Checks the pipe's own facts. */
static int xe_planes_pipe_check(const struct xe_planes_pipe *pipe);
/* Checks the picture a plan places. */
static int xe_planes_video_check(const struct xe_planes_pipe *pipe, const struct xe_planes_video *video);
/* Fills in one surface of a plan. */
static void xe_planes_surface_set(struct xe_planes_surface *surface, unsigned role, unsigned plane, uint32_t src_width, uint32_t src_height, uint32_t dst_width, uint32_t dst_height, unsigned cpp, unsigned layout, uint32_t rate_src_width, uint32_t rate_src_height);

/*
 * Plans the pipe's planes for the desktop and one NV12 picture.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (icl_build_plane_wm(),
 * skl_crtc_allocate_plane_ddb()) and skl_universal_plane.c
 * (icl_plane_min_cdclk(): two pixels a clock).
 */
int
drv_xe_planes_plan(
	const struct xe_planes_pipe *pipe,
	unsigned desktop_layout,
	const struct xe_planes_video *video,
	struct xe_plane_arrangement *arrangement)
{
	struct xe_plane_arrangement work;
	int error;
	int scaler;
	unsigned index;
	uint64_t pixel_rate;
	uint64_t limit;
	uint64_t need;

	/* Starts from an arrangement of zeros, which is what every refusal leaves. */
	xe_planes_zero(arrangement, sizeof(*arrangement));
	xe_planes_zero(&work, sizeof(work));

	/* Refuses a pipe with no extent, rate, line total or display buffer. */
	error = xe_planes_pipe_check(pipe);
	if (error != 0)
		return error;

	/* Refuses a desktop layout that is not one of the three. */
	if (desktop_layout != XE_PLANES_LINEAR &&
	    desktop_layout != XE_PLANES_TILE4 &&
	    desktop_layout != XE_PLANES_EITHER)
		return EINVAL;

	/* Checks the picture's layout, source and destination when one is shown. */
	if (video->shown != 0) {
		error = xe_planes_video_check(pipe, video);
		if (error != 0)
			return error;
	}

	/*
	 * Steps 1 and 2: the surfaces, in the order of their plane numbers,
	 * and the planes they go on.  The picture's two halves take the scale
	 * of their rates from the picture's luma source.
	 */
	work.scaler = XE_PLANES_NO_SCALER;
	if (video->shown == 0) {
		/* The desktop alone, on the first plane. */
		work.kind = XE_PLANES_NONE;
		work.desktop_plane = 1U;
		work.count = 1U;
		xe_planes_surface_set(&work.surface[0], XE_PLANES_DESKTOP, 1U, pipe->width, pipe->height, pipe->width, pipe->height, 4U, desktop_layout, 0U, 0U);
	} else if (video->below != 0) {
		/* The picture's CbCr half on plane 1, the desktop above it on plane 2, the Y half on its Y plane. */
		work.kind = XE_PLANES_UNDER;
		work.chroma_plane = 1U;
		work.desktop_plane = 2U;
		work.luma_plane = XE_PLANES_Y_FIRST;
		work.count = 3U;
		xe_planes_surface_set(&work.surface[0], XE_PLANES_CHROMA, 1U, video->src_width / 2U, video->src_height / 2U, video->dst_width, video->dst_height, 2U, video->layout, video->src_width, video->src_height);
		xe_planes_surface_set(&work.surface[1], XE_PLANES_DESKTOP, 2U, pipe->width, pipe->height, pipe->width, pipe->height, 4U, desktop_layout, 0U, 0U);
		xe_planes_surface_set(&work.surface[2], XE_PLANES_LUMA, XE_PLANES_Y_FIRST, video->src_width, video->src_height, video->dst_width, video->dst_height, 1U, video->layout, video->src_width, video->src_height);
	} else {
		/* The desktop on plane 1, the picture's CbCr half over it on plane 2, the Y half on its Y plane. */
		work.kind = XE_PLANES_OVER;
		work.desktop_plane = 1U;
		work.chroma_plane = 2U;
		work.luma_plane = XE_PLANES_Y_FIRST;
		work.count = 3U;
		xe_planes_surface_set(&work.surface[0], XE_PLANES_DESKTOP, 1U, pipe->width, pipe->height, pipe->width, pipe->height, 4U, desktop_layout, 0U, 0U);
		xe_planes_surface_set(&work.surface[1], XE_PLANES_CHROMA, 2U, video->src_width / 2U, video->src_height / 2U, video->dst_width, video->dst_height, 2U, video->layout, video->src_width, video->src_height);
		xe_planes_surface_set(&work.surface[2], XE_PLANES_LUMA, XE_PLANES_Y_FIRST, video->src_width, video->src_height, video->dst_width, video->dst_height, 1U, video->layout, video->src_width, video->src_height);
	}

	/* Step 3: the scaler the picture takes, when it is shown at another size than its own. */
	if (video->shown != 0) {
		scaler = XE_PLANES_NO_SCALER;
		error = drv_xe_planes_scaler_pick(pipe, video, &scaler);
		if (error != 0)
			return error;

		work.scaler = scaler;
	}

	/*
	 * Step 4: the CD clock.  Each surface needs half its pixel rate (two
	 * pixels a clock, rounded up); the largest of them is what the plan
	 * asks of the clock, and the clock the pipe offers, when it is known,
	 * must carry every surface.
	 */
	limit = (uint64_t)pipe->cdclk_khz * 2U;
	for (index = 0U; index < work.count; index++) {
		pixel_rate = drv_xe_planes_pixel_rate(pipe->wm.pixel_rate_khz, &work.surface[index]);

		/* The clock this surface needs at two pixels a clock, rounded up. */
		need = (pixel_rate + 1U) / 2U;
		if (need > UINT32_MAX)
			need = UINT32_MAX;
		if (need > work.min_cdclk_khz)
			work.min_cdclk_khz = (uint32_t)need;

		/* Refuses a surface the known clock cannot carry. */
		if (pipe->cdclk_khz != 0U && pixel_rate > limit)
			return ENOSPC;
	}

	/* Step 5: each surface's watermarks and relative data rate. */
	for (index = 0U; index < work.count; index++) {
		error = drv_xe_planes_wm(pipe, &work.surface[index], &work.wm[index]);
		if (error != 0)
			return error;

		work.data_rate[index] = drv_xe_planes_data_rate(&work.surface[index]);
	}

	/* Step 6: the display buffer's range, split between the surfaces. */
	error = drv_xe_planes_ddb(pipe, work.count, work.wm, work.data_rate, work.ddb_start, work.ddb_end, &work.level);
	if (error != 0)
		return error;

	/* Publishes the plan whole, so a refusal above left the arrangement zeroed. */
	*arrangement = work;

	/* Succeeded: the arrangement holds the plan. */
	return 0;
}

/*
 * Computes one surface's watermarks on the pipe.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_wm_params(),
 * skl_compute_plane_wm(), skl_compute_transition_wm(),
 * tgl_compute_sagv_wm(), skl_build_plane_wm_single()).
 */
int
drv_xe_planes_wm(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_surface *surface,
	struct xe_planes_wm *wm)
{
	struct xe_planes_wm linear;
	struct xe_planes_wm tiled;

	/* Starts from watermarks of zeros, which is what every refusal leaves. */
	xe_planes_zero(wm, sizeof(*wm));

	/* Refuses a pipe with no rate or line total. */
	if (pipe->wm.pixel_rate_khz == 0U)
		return EINVAL;
	if (pipe->wm.htotal == 0U)
		return EINVAL;

	/* Refuses a sample size the display buffer's arithmetic has no form for. */
	if (surface->cpp != 1U && surface->cpp != 2U && surface->cpp != 4U)
		return EINVAL;

	/* Refuses a surface of no width. */
	if (surface->src_width == 0U)
		return EINVAL;

	/* Refuses a layout that is not one of the three. */
	if (surface->layout != XE_PLANES_LINEAR &&
	    surface->layout != XE_PLANES_TILE4 &&
	    surface->layout != XE_PLANES_EITHER)
		return EINVAL;

	/* A surface of one layout: its watermarks as they are. */
	if (surface->layout != XE_PLANES_EITHER) {
		xe_planes_wm_layout(pipe, surface, surface->layout, wm);
		return 0;
	}

	/* A surface of either layout: both layouts' watermarks, then the larger of each field. */
	xe_planes_wm_layout(pipe, surface, XE_PLANES_LINEAR, &linear);
	xe_planes_wm_layout(pipe, surface, XE_PLANES_TILE4, &tiled);
	xe_planes_wm_merge(&linear, &tiled, wm);

	/* Succeeded: the merged watermarks. */
	return 0;
}

/*
 * Splits the planes' range of the display buffer between the surfaces.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_crtc_allocate_plane_ddb(), skl_allocate_plane_ddb(),
 * skl_check_wm_level(), skl_need_wm_copy_wa()).
 */
int
drv_xe_planes_ddb(
	const struct xe_planes_pipe *pipe,
	unsigned count,
	struct xe_planes_wm *wm,
	const uint64_t *rate,
	uint32_t *start,
	uint32_t *end,
	unsigned *level)
{
	unsigned index;
	unsigned limit;
	unsigned candidate;
	unsigned kept;
	unsigned above;
	int found;
	int fits;
	uint64_t size;
	uint64_t sum;
	uint64_t total_rate;
	uint64_t extra;
	uint64_t blocks;
	uint64_t next;
	uint64_t part;
	const struct xe_wm_level *entry;
	struct xe_wm_level *list[XE_PLANES_WM_ENTRIES];

	/* Starts from parts of zeros, as far as the caller's arrays reach, which is what every refusal leaves. */
	limit = count;
	if (limit > XE_PLANES_MAX)
		limit = XE_PLANES_MAX;
	for (index = 0U; index < limit; index++) {
		start[index] = 0U;
		end[index] = 0U;
	}
	*level = 0U;

	/* Refuses a count of no surface or more than a plan holds. */
	if (count == 0U || count > XE_PLANES_MAX)
		return EINVAL;

	/* Refuses a range with no block in it. */
	if (pipe->ddb_end <= pipe->ddb_start)
		return EINVAL;

	/* Step 1: the blocks the range holds. */
	size = (uint64_t)pipe->ddb_end - pipe->ddb_start;

	/* Step 2: the highest level whose smallest parts, summed over the surfaces, fit the range. */
	found = 0;
	kept = 0U;
	for (candidate = XE_WM_LEVELS; candidate > 0U; candidate--) {
		sum = 0U;
		fits = 1;

		/* Sums the smallest part each surface needs at this level; a level no part holds cannot fit. */
		for (index = 0U; index < count; index++) {
			entry = &wm[index].level[candidate - 1U];
			if (entry->min_ddb == XE_PLANES_TOO_BIG)
				fits = 0;

			sum += entry->min_ddb;
		}

		if (fits == 0)
			continue;
		if (sum > size)
			continue;

		/* This is the highest level that fits: the range less the sum is what the surfaces share on top. */
		found = 1;
		kept = candidate - 1U;
		size -= sum;
		break;
	}

	/* Refuses a range that cannot hold level 0 of every surface. */
	if (found == 0)
		return ENOSPC;

	/* Step 3: the rates' total; with no rate there is nothing to share on top. */
	total_rate = 0U;
	for (index = 0U; index < count; index++)
		total_rate = xe_planes_add_sat(total_rate, rate[index]);
	if (total_rate == 0U)
		size = 0U;

	/* Gives each surface its smallest part plus its share of what is left, one part after the other. */
	next = pipe->ddb_start;
	for (index = 0U; index < count; index++) {
		extra = 0U;
		if (rate[index] != 0U && total_rate != 0U) {
			extra = xe_planes_mul_div_up(size, rate[index], total_rate);
			extra = xe_planes_min(size, extra);
			size -= extra;
			if (rate[index] > total_rate)
				total_rate = 0U;
			else
				total_rate -= rate[index];
		}

		blocks = (uint64_t)wm[index].level[kept].min_ddb + extra;

		/* A part of no block has no place: it stays start = end = 0. */
		if (blocks == 0U)
			continue;

		start[index] = (uint32_t)next;
		next += blocks;
		end[index] = (uint32_t)next;
	}

	/* Step 4: turns off what the parts cannot hold, surface by surface. */
	for (index = 0U; index < count; index++) {
		part = (uint64_t)end[index] - start[index];
		xe_planes_wm_list(&wm[index], list);

		/* The levels above the kept one: off when the part is too small, then the lower level's blocks and lines. */
		for (above = kept + 1U; above < XE_WM_LEVELS; above++) {
			xe_planes_level_fit(list[above], part);
			if (list[above]->enable == 0U) {
				list[above]->blocks = list[above - 1U]->blocks;
				list[above]->lines = list[above - 1U]->lines;
			}
		}

		/* The transition, the SAGV level and its transition: off when the part is too small. */
		xe_planes_level_fit(list[XE_WM_LEVELS], part);
		xe_planes_level_fit(list[XE_WM_LEVELS + 1U], part);
		xe_planes_level_fit(list[XE_WM_LEVELS + 2U], part);
	}

	/* Publishes the level the parts keep. */
	*level = kept;

	/* Succeeded: the parts and the watermarks they hold. */
	return 0;
}

/*
 * Reports a surface's pixel rate in kHz.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_plane.c (intel_adjusted_rate(),
 * intel_plane_pixel_rate()).
 */
uint32_t
drv_xe_planes_pixel_rate(
	uint32_t pipe_pixel_rate_khz,
	const struct xe_planes_surface *surface)
{
	uint64_t own_area;
	uint64_t rate_area;
	uint64_t dst_area;
	uint64_t rate;

	/* Measures the areas the rate is scaled by. */
	xe_planes_areas(surface, &own_area, &rate_area, &dst_area);

	/* An empty source, rate source or destination costs nothing. */
	if (own_area == 0U || rate_area == 0U || dst_area == 0U)
		return 0U;

	/* The pipe's rate times the rate source over the destination, rounded up. */
	rate = xe_planes_mul_div_up(pipe_pixel_rate_khz, rate_area, dst_area);

	/* A rate that does not fit 32 bits is reported as the largest. */
	if (rate > XE_PLANES_U32_MAX)
		rate = XE_PLANES_U32_MAX;

	/* Succeeded: the rate. */
	return (uint32_t)rate;
}

/*
 * Reports a surface's relative data rate.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_plane.c
 * (intel_plane_relative_data_rate()) and skl_watermark.c
 * (skl_plane_relative_data_rate()).
 */
uint64_t
drv_xe_planes_data_rate(
	const struct xe_planes_surface *surface)
{
	uint64_t own_area;
	uint64_t rate_area;
	uint64_t dst_area;
	uint64_t bytes;
	uint64_t rate;

	/* Measures the areas the rate is scaled by. */
	xe_planes_areas(surface, &own_area, &rate_area, &dst_area);

	/* An empty source, rate source or destination costs nothing. */
	if (own_area == 0U || rate_area == 0U || dst_area == 0U)
		return 0U;

	/* The bytes of the surface's own source, then those scaled by the rate source over the destination, rounded up. */
	bytes = xe_planes_mul_sat(own_area, surface->cpp);
	rate = xe_planes_mul_div_up(bytes, rate_area, dst_area);

	/* Succeeded: the rate. */
	return rate;
}

/*
 * Picks the pipe scaler that shows the picture at its destination size.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_update_scaler(),
 * calculate_max_scale(), intel_atomic_setup_scaler()).
 */
int
drv_xe_planes_scaler_pick(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_video *video,
	int *scaler)
{
	uint64_t hscale;
	uint64_t vscale;
	unsigned free_scalers;

	/* Starts from no scaler, which is what every refusal leaves. */
	*scaler = XE_PLANES_NO_SCALER;

	/* Refuses a picture that is not shown. */
	if (video->shown == 0)
		return EINVAL;

	/* Refuses a source or a destination of no area: nothing is scaled to or from it. */
	if (video->src_width == 0U || video->src_height == 0U)
		return EINVAL;
	if (video->dst_width == 0U || video->dst_height == 0U)
		return EINVAL;

	/* A picture shown at its own size takes no scaler. */
	if (video->src_width == video->dst_width &&
	    video->src_height == video->dst_height)
		return 0;

	/* Refuses a source or a destination outside what a scaler takes. */
	if (video->src_width > XE_PLANES_SCALER_MAX_SRC_WIDTH)
		return EINVAL;
	if (video->src_height > XE_PLANES_SCALER_MAX_SRC_HEIGHT)
		return EINVAL;
	if (video->dst_width < XE_PLANES_SCALER_MIN_DST)
		return EINVAL;
	if (video->dst_height < XE_PLANES_SCALER_MIN_DST)
		return EINVAL;
	if (video->dst_width > XE_PLANES_SCALER_MAX_DST)
		return EINVAL;
	if (video->dst_height > XE_PLANES_SCALER_MAX_DST)
		return EINVAL;

	/* The scale across and down, source over destination in 16.16, rounded down. */
	hscale = ((uint64_t)video->src_width << 16) / video->dst_width;
	vscale = ((uint64_t)video->src_height << 16) / video->dst_height;

	/* Refuses a scale no scaler shows. */
	if (hscale > XE_PLANES_SCALE_MAX)
		return EINVAL;
	if (vscale > XE_PLANES_SCALE_MAX)
		return EINVAL;

	/* Only the scalers the pipe has count among the free ones. */
	free_scalers = pipe->scalers_free & ((1U << XE_PLANES_SCALERS) - 1U);

	/* A vertical shrink needs scaler 0: the second scaler does not shrink a picture vertically. */
	if (vscale > XE_PLANES_SCALE_ONE) {
		if ((free_scalers & 1U) == 0U)
			return ENOSPC;

		*scaler = 0;
		return 0;
	}

	/* Otherwise the lowest free scaler shows it. */
	if ((free_scalers & 1U) != 0U) {
		*scaler = 0;
	} else if ((free_scalers & 2U) != 0U) {
		*scaler = 1;
	} else {
		/* Both scalers are taken. */
		return ENOSPC;
	}

	/* Succeeded: the scaler is the lowest free one that takes the scale. */
	return 0;
}

/*
 * Fills a block of memory with zeros.
 */
static void
xe_planes_zero(
	void *target,
	size_t size)
{
	uint8_t *bytes;
	size_t index;

	bytes = (uint8_t *)target;

	/* Clears each byte. */
	for (index = 0U; index < size; index++)
		bytes[index] = 0U;
}

/*
 * Divides rounding up, without forming numerator + denominator - 1 (which
 * would overflow for a numerator near the largest).
 */
static uint64_t
xe_planes_div_up(
	uint64_t numerator,
	uint64_t denominator)
{
	uint64_t quotient;

	quotient = numerator / denominator;

	/* A remainder rounds the quotient up. */
	if (numerator % denominator != 0U)
		quotient++;

	/* Succeeded: the rounded-up quotient. */
	return quotient;
}

/*
 * Multiplies two 64-bit values, stopping at the largest instead of wrapping.
 */
static uint64_t
xe_planes_mul_sat(
	uint64_t left,
	uint64_t right)
{
	/* A zero factor makes zero, and keeps the division below defined. */
	if (left == 0U || right == 0U)
		return 0U;

	/* A product above the largest is reported as the largest. */
	if (left > XE_PLANES_U64_MAX / right)
		return XE_PLANES_U64_MAX;

	/* Succeeded: the product. */
	return left * right;
}

/*
 * Adds two 64-bit values, stopping at the largest instead of wrapping.
 */
static uint64_t
xe_planes_add_sat(
	uint64_t left,
	uint64_t right)
{
	/* A sum above the largest is reported as the largest. */
	if (left > XE_PLANES_U64_MAX - right)
		return XE_PLANES_U64_MAX;

	/* Succeeded: the sum. */
	return left + right;
}

/*
 * Works out first * second / divisor rounded up.
 *
 * The product is formed whole in 128 bits (four 32-bit partial products)
 * and divided by the divisor one bit at a time, so no input overflows; a
 * quotient that does not fit 64 bits is reported as the largest.  The
 * divisor is not 0.
 */
static uint64_t
xe_planes_mul_div_up(
	uint64_t first,
	uint64_t second,
	uint64_t divisor)
{
	uint64_t first_low;
	uint64_t first_high;
	uint64_t second_low;
	uint64_t second_high;
	uint64_t low_part;
	uint64_t middle_first;
	uint64_t middle_second;
	uint64_t high_part;
	uint64_t middle;
	uint64_t product_low;
	uint64_t product_high;
	uint64_t remainder;
	uint64_t quotient;
	uint64_t carry;
	int bit;

	/* The four 32-bit partial products of the two factors. */
	first_low = first & 0xffffffffULL;
	first_high = first >> 32;
	second_low = second & 0xffffffffULL;
	second_high = second >> 32;
	low_part = first_low * second_low;
	middle_first = first_low * second_high;
	middle_second = first_high * second_low;
	high_part = first_high * second_high;

	/* The 128-bit product from them: its low 64 bits and its high 64 bits. */
	middle = (low_part >> 32) + (middle_first & 0xffffffffULL) + (middle_second & 0xffffffffULL);
	product_low = (low_part & 0xffffffffULL) | (middle << 32);
	product_high = high_part + (middle_first >> 32) + (middle_second >> 32) + (middle >> 32);

	/* A quotient of 2^64 or more does not fit: reports the largest. */
	if (product_high >= divisor)
		return XE_PLANES_U64_MAX;

	/* Divides the low half by the divisor bit by bit, the high half being the remainder so far. */
	remainder = product_high;
	quotient = 0U;
	for (bit = 63; bit >= 0; bit--) {
		carry = remainder >> 63;
		remainder = (remainder << 1) | ((product_low >> bit) & 1U);
		quotient <<= 1;
		if (carry != 0U || remainder >= divisor) {
			remainder -= divisor;
			quotient |= 1U;
		}
	}

	/* A remainder rounds the quotient up, unless it is the largest already. */
	if (remainder != 0U && quotient != XE_PLANES_U64_MAX)
		quotient++;

	/* Succeeded: the rounded-up quotient. */
	return quotient;
}

/*
 * Reports the smaller of two values.
 */
static uint64_t
xe_planes_min(
	uint64_t left,
	uint64_t right)
{
	/* The left is the smaller or equal. */
	if (left <= right)
		return left;

	/* The right is the smaller. */
	return right;
}

/*
 * Reports the larger of two values.
 */
static uint64_t
xe_planes_max(
	uint64_t left,
	uint64_t right)
{
	/* The left is the larger or equal. */
	if (left >= right)
		return left;

	/* The right is the larger. */
	return right;
}

/*
 * Measures the areas a surface's rates are scaled by: the surface's own
 * source, the rate source (the size the scale is taken from: the surface's
 * own source unless rate_src_width and rate_src_height are both set) and
 * the destination with each side cut to the rate source's, so a surface
 * shown larger than its source costs no more than at its own size.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_plane.c (intel_adjusted_rate():
 * downscaling limits the maximum pixel rate; the CbCr half is scaled by the
 * picture's luma source and destination).
 */
static void
xe_planes_areas(
	const struct xe_planes_surface *surface,
	uint64_t *own_area,
	uint64_t *rate_area,
	uint64_t *dst_area)
{
	uint64_t rate_width;
	uint64_t rate_height;
	uint64_t dst_width;
	uint64_t dst_height;

	/* The surface's own source. */
	*own_area = (uint64_t)surface->src_width * surface->src_height;

	/* The rate source: the surface's own unless both of its sides are given. */
	rate_width = surface->src_width;
	rate_height = surface->src_height;
	if (surface->rate_src_width != 0U && surface->rate_src_height != 0U) {
		rate_width = surface->rate_src_width;
		rate_height = surface->rate_src_height;
	}

	/* The rate source's area, and the destination's sides cut to its sides. */
	*rate_area = rate_width * rate_height;
	dst_width = xe_planes_min(surface->dst_width, rate_width);
	dst_height = xe_planes_min(surface->dst_height, rate_height);

	/* The destination's area. */
	*dst_area = dst_width * dst_height;
}

/*
 * Builds the watermark arithmetic's facts for one surface in one layout.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_wm_params(),
 * intel_get_linetime_us(): display 20, no rotation, blocks of 512 bytes).
 */
static void
xe_planes_params_make(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_surface *surface,
	unsigned layout,
	struct xe_planes_params *params)
{
	uint64_t intermediate;
	uint64_t line_time;

	/* The bytes a line fetches, and the plane's pixel rate. */
	params->cpp = surface->cpp;
	params->bytes_per_line = (uint64_t)surface->src_width * surface->cpp;
	params->plane_rate = drv_xe_planes_pixel_rate(pipe->wm.pixel_rate_khz, surface);
	params->htotal = pipe->wm.htotal;
	params->tiled = 0;

	/*
	 * The blocks a line needs: a linear surface a line's blocks rounded up
	 * plus one; a Tile4 surface that for the rows fetched at once plus one,
	 * shared out over those rows (16.16).
	 */
	if (layout == XE_PLANES_TILE4) {
		params->tiled = 1;
		intermediate = xe_planes_div_up(params->bytes_per_line * XE_PLANES_Y_MIN_SCANLINES, XE_PLANES_BLOCK_BYTES);
		intermediate++;
		params->blocks_per_line = xe_planes_div_up(intermediate << 16, XE_PLANES_Y_MIN_SCANLINES);
	} else {
		intermediate = xe_planes_div_up(params->bytes_per_line, XE_PLANES_BLOCK_BYTES);
		intermediate++;
		params->blocks_per_line = intermediate << 16;
	}

	/* The Tile4 minimum: the rows fetched at once times the blocks a line needs. */
	params->y_tile_minimum = xe_planes_mul_sat(XE_PLANES_Y_MIN_SCANLINES, params->blocks_per_line);

	/* The line time in microseconds, rounded up (through 16.16 as Linux does). */
	line_time = xe_planes_div_up((params->htotal * 1000U) << 16, pipe->wm.pixel_rate_khz);
	params->linetime_us = xe_planes_div_up(line_time, XE_PLANES_FIXED_ONE);
}

/*
 * Computes one watermark level at a latency in microseconds.
 *
 * A latency of 0, more lines than a level holds, or a result a 16-bit field
 * cannot hold leaves the level off with min_ddb XE_PLANES_TOO_BIG.  The
 * blocks and lines are at least those of the level below (prev; NULL for
 * level 0).
 *
 * Procedure referenced: Linux 7.2
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_wm_method1(),
 * skl_wm_method2(), skl_compute_plane_wm(), skl_wm_max_lines(): display
 * 20).
 */
static void
xe_planes_level(
	const struct xe_planes_params *params,
	uint64_t latency_us,
	const struct xe_wm_level *prev,
	struct xe_wm_level *level)
{
	uint64_t method1;
	uint64_t method2;
	uint64_t selected;
	uint64_t blocks;
	uint64_t one_line;
	uint64_t lines;
	uint64_t extra_lines;
	uint64_t min_ddb;
	uint64_t latency_rate;

	/* Starts off: no latency, or a level no part can hold, leaves it so. */
	level->enable = 0U;
	level->blocks = 0U;
	level->lines = 0U;
	level->min_ddb = XE_PLANES_TOO_BIG;
	if (latency_us == 0U)
		return;

	/* The latency times the plane's pixel rate, which both methods start from. */
	latency_rate = xe_planes_mul_sat(latency_us, params->plane_rate);

	/* Method 1: the bytes fetched in the latency in blocks, plus one block (16.16). */
	method1 = xe_planes_mul_div_up(xe_planes_mul_sat(latency_rate, params->cpp), XE_PLANES_FIXED_ONE, XE_PLANES_METHOD1_DIVISOR);
	method1 = xe_planes_add_sat(method1, XE_PLANES_FIXED_ONE);

	/* Method 2: the lines crossed in the latency, rounded up, each a line's blocks (16.16). */
	method2 = xe_planes_mul_sat(xe_planes_div_up(latency_rate, params->htotal * 1000U), params->blocks_per_line);

	/* The result the level is built from. */
	if (params->tiled != 0) {
		/* Tile4: the larger of method 2 and the Tile4 minimum. */
		selected = xe_planes_max(method2, params->y_tile_minimum);
	} else if ((params->cpp * params->htotal) / XE_PLANES_BLOCK_BYTES < 1U &&
		   params->bytes_per_line / XE_PLANES_BLOCK_BYTES < 1U) {
		/* Linear, a line narrower than a block (and the line total too): method 2. */
		selected = method2;
	} else if (latency_us >= params->linetime_us) {
		/* Linear, a latency of a line or more: method 2. */
		selected = method2;
	} else {
		/* Linear, a latency of less than a line: method 1. */
		selected = method1;
	}

	/* The blocks: the result rounded up plus one, and at least one line's blocks. */
	blocks = xe_planes_div_up(selected, XE_PLANES_FIXED_ONE) + 1U;
	one_line = xe_planes_div_up(params->blocks_per_line, XE_PLANES_FIXED_ONE);
	blocks = xe_planes_max(blocks, one_line);

	/* The lines: the result over a line's blocks, rounded up. */
	lines = xe_planes_div_up(selected, params->blocks_per_line);

	/* At least the blocks and lines of the level below (none for level 0), which the part search relies on. */
	if (prev != NULL) {
		blocks = xe_planes_max(blocks, prev->blocks);
		lines = xe_planes_max(lines, prev->lines);
	}

	/* More lines than a level holds: no part can hold it. */
	if (lines > XE_PLANES_MAX_LINES)
		return;

	/* The smallest part: Tile4 whole rows of the rows fetched at once, linear a tenth more than the blocks. */
	if (params->tiled != 0) {
		extra_lines = XE_PLANES_Y_MIN_SCANLINES * 2U - (lines % XE_PLANES_Y_MIN_SCANLINES);
		if (lines % XE_PLANES_Y_MIN_SCANLINES == 0U)
			extra_lines = XE_PLANES_Y_MIN_SCANLINES;

		min_ddb = xe_planes_div_up((lines + extra_lines) * params->blocks_per_line, XE_PLANES_FIXED_ONE);
	} else {
		min_ddb = blocks + xe_planes_div_up(blocks, 10U);
	}

	/* The part must be above the blocks (the value is one more than the blocks). */
	min_ddb = xe_planes_max(min_ddb, blocks) + 1U;

	/* A result a 16-bit field cannot hold, or one the sentinel would be mistaken for: no part can hold it. */
	if (blocks > XE_PLANES_FIELD_MAX)
		return;
	if (min_ddb >= XE_PLANES_FIELD_MAX)
		return;

	/* Succeeded: the level is on until the display buffer's split says otherwise. */
	level->enable = 1U;
	level->blocks = (uint16_t)blocks;
	level->lines = (uint16_t)lines;
	level->min_ddb = (uint16_t)min_ddb;
}

/*
 * Computes a transition level from the level it follows (level 0, or the
 * SAGV level): the blocks of the selected result (one less than the blocks),
 * the fewest blocks and the configurable amount, plus one; for Tile4 the
 * selected result is at least twice the Tile4 minimum.  Stays zero when the
 * level it follows is off.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_compute_transition_wm(): display 11 and later).
 */
static void
xe_planes_transition(
	const struct xe_planes_params *params,
	const struct xe_wm_level *base,
	struct xe_wm_level *trans)
{
	uint64_t base_blocks;
	uint64_t tile_minimum;
	uint64_t blocks;

	/* Starts zero: a transition after a level that is off stays so. */
	trans->enable = 0U;
	trans->blocks = 0U;
	trans->lines = 0U;
	trans->min_ddb = 0U;
	if (base->enable == 0U)
		return;

	/* The level's blocks less the one block added after rounding up. */
	base_blocks = (uint64_t)base->blocks - 1U;

	/* The selected result's blocks: Tile4 at least twice the Tile4 minimum, rounded up. */
	if (params->tiled != 0) {
		tile_minimum = xe_planes_div_up(xe_planes_mul_sat(2U, params->y_tile_minimum), XE_PLANES_FIXED_ONE);
		base_blocks = xe_planes_max(base_blocks, tile_minimum);
	}

	/* The transition's blocks: the fewest blocks and the configurable amount, plus one. */
	blocks = base_blocks + XE_PLANES_TRANS_MIN + XE_PLANES_TRANS_AMOUNT + 1U;

	/* A result a 16-bit field cannot hold: no part can hold it. */
	if (blocks + 1U >= XE_PLANES_FIELD_MAX) {
		trans->min_ddb = XE_PLANES_TOO_BIG;
		return;
	}

	/* Succeeded: the transition is on until the display buffer's split says otherwise. */
	trans->enable = 1U;
	trans->blocks = (uint16_t)blocks;
	trans->min_ddb = (uint16_t)xe_planes_max(base->min_ddb, blocks + 1U);
}

/*
 * Computes all of one plane's watermarks in one layout: each level up to the
 * first latency of 0, the transition level when isochronous priority
 * control is on, and the SAGV level with its transition.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_build_plane_wm_single(), tgl_compute_sagv_wm()).
 */
static void
xe_planes_wm_layout(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_surface *surface,
	unsigned layout,
	struct xe_planes_wm *wm)
{
	struct xe_planes_params params;
	unsigned index;
	uint64_t latency;

	/* The arithmetic's facts for this surface and layout. */
	xe_planes_params_make(pipe, surface, layout, &params);

	/* Every level starts off, with no part able to hold it. */
	xe_planes_zero(wm, sizeof(*wm));
	for (index = 0U; index < XE_WM_LEVELS; index++)
		wm->level[index].min_ddb = XE_PLANES_TOO_BIG;

	/* Computes the levels, stopping at the first latency of 0 (it and those above stay off). */
	for (index = 0U; index < XE_WM_LEVELS; index++) {
		if (pipe->wm.latency_us[index] == 0U)
			break;

		xe_planes_level(&params, pipe->wm.latency_us[index], index != 0U ? &wm->level[index - 1U] : NULL, &wm->level[index]);
	}

	/* The transition level follows level 0, when isochronous priority control is on. */
	if (pipe->ipc != 0)
		xe_planes_transition(&params, &wm->level[0], &wm->trans);

	/* The SAGV level is level 0 at the SAGV block time plus level 0's latency; no block time, no level. */
	if (pipe->wm.sagv_block_us != 0U) {
		latency = (uint64_t)pipe->wm.sagv_block_us + pipe->wm.latency_us[0];
		xe_planes_level(&params, latency, &wm->level[0], &wm->sagv);

		/* Its transition follows it, under the same condition as level 0's. */
		if (pipe->ipc != 0)
			xe_planes_transition(&params, &wm->sagv, &wm->sagv_trans);
	}
}

/*
 * Lists a plane's watermark levels in one array of pointers: the levels in
 * order, then the transition, the SAGV level and its transition.
 */
static void
xe_planes_wm_list(
	struct xe_planes_wm *wm,
	struct xe_wm_level **list)
{
	unsigned index;

	/* The levels, in order. */
	for (index = 0U; index < XE_WM_LEVELS; index++)
		list[index] = &wm->level[index];

	/* The transition, the SAGV level and its transition. */
	list[XE_WM_LEVELS] = &wm->trans;
	list[XE_WM_LEVELS + 1U] = &wm->sagv;
	list[XE_WM_LEVELS + 2U] = &wm->sagv_trans;
}

/*
 * Lists a plane's watermark levels in one array of pointers, read only.
 */
static void
xe_planes_wm_list_const(
	const struct xe_planes_wm *wm,
	const struct xe_wm_level **list)
{
	unsigned index;

	/* The levels, in order. */
	for (index = 0U; index < XE_WM_LEVELS; index++)
		list[index] = &wm->level[index];

	/* The transition, the SAGV level and its transition. */
	list[XE_WM_LEVELS] = &wm->trans;
	list[XE_WM_LEVELS + 1U] = &wm->sagv;
	list[XE_WM_LEVELS + 2U] = &wm->sagv_trans;
}

/*
 * Merges the watermarks of two layouts, field by field, into the larger of
 * the two: a surface that may be either layout from one frame to the next
 * needs what either needs.  A level is on only where both are.
 */
static void
xe_planes_wm_merge(
	const struct xe_planes_wm *first,
	const struct xe_planes_wm *second,
	struct xe_planes_wm *merged)
{
	const struct xe_wm_level *first_list[XE_PLANES_WM_ENTRIES];
	const struct xe_wm_level *second_list[XE_PLANES_WM_ENTRIES];
	struct xe_wm_level *merged_list[XE_PLANES_WM_ENTRIES];
	unsigned index;

	/* Lists the levels of the three watermarks the same way. */
	xe_planes_wm_list_const(first, first_list);
	xe_planes_wm_list_const(second, second_list);
	xe_planes_wm_list(merged, merged_list);

	/* Takes the larger of each field of each level. */
	for (index = 0U; index < XE_PLANES_WM_ENTRIES; index++) {
		merged_list[index]->enable = 0U;
		if (first_list[index]->enable != 0U && second_list[index]->enable != 0U)
			merged_list[index]->enable = 1U;

		merged_list[index]->blocks = (uint16_t)xe_planes_max(first_list[index]->blocks, second_list[index]->blocks);
		merged_list[index]->lines = (uint16_t)xe_planes_max(first_list[index]->lines, second_list[index]->lines);
		merged_list[index]->min_ddb = (uint16_t)xe_planes_max(first_list[index]->min_ddb, second_list[index]->min_ddb);
	}
}

/*
 * Reports whether a level's smallest part is more than a part of the given
 * blocks.  A level no part holds (XE_PLANES_TOO_BIG) is more than any part.
 */
static int
xe_planes_level_too_big(
	const struct xe_wm_level *level,
	uint64_t part)
{
	/* The level no part holds. */
	if (level->min_ddb == XE_PLANES_TOO_BIG)
		return 1;

	/* A level whose smallest part is more than the part. */
	if ((uint64_t)level->min_ddb > part)
		return 1;

	/* The part holds the level. */
	return 0;
}

/*
 * Turns a level off, the whole level zeroed, when a part of the given
 * blocks cannot hold it.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_check_wm_level()).
 */
static void
xe_planes_level_fit(
	struct xe_wm_level *level,
	uint64_t part)
{
	int too_big;

	/* A level the part cannot hold is cleared. */
	too_big = xe_planes_level_too_big(level, part);
	if (too_big != 0)
		xe_planes_zero(level, sizeof(*level));
}

/*
 * Checks the pipe's own facts: an extent, a rate and line total, and a range
 * of the display buffer with a block in it.
 */
static int
xe_planes_pipe_check(
	const struct xe_planes_pipe *pipe)
{
	/* Refuses a pipe of no width or height. */
	if (pipe->width == 0U)
		return EINVAL;
	if (pipe->height == 0U)
		return EINVAL;

	/* Refuses a pipe of no pixel rate or line total. */
	if (pipe->wm.pixel_rate_khz == 0U)
		return EINVAL;
	if (pipe->wm.htotal == 0U)
		return EINVAL;

	/* Refuses a range of the display buffer with no block in it. */
	if (pipe->ddb_end <= pipe->ddb_start)
		return EINVAL;

	/* Succeeded: the pipe is one a plan can be made for. */
	return 0;
}

/*
 * Checks the picture a plan places: its layout, its source (inside the
 * limits of a plane and with even offsets and sizes) and its destination
 * (not empty and wholly inside the pipe, computed in 64 bits so a position
 * near the largest does not wrap).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_min_width(), icl_hdr_plane_max_width(),
 * icl_plane_max_height()) and skl_scaler.c (skl_scaler_min_src_size()).
 */
static int
xe_planes_video_check(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_video *video)
{
	uint64_t right;
	uint64_t bottom;

	/* Refuses a layout that is not linear or Tile4. */
	if (video->layout != XE_PLANES_LINEAR && video->layout != XE_PLANES_TILE4)
		return EINVAL;

	/* Refuses a source outside the limits of a plane. */
	if (video->src_width < XE_PLANES_NV12_MIN_WIDTH)
		return EINVAL;
	if (video->src_width > XE_PLANES_NV12_MAX_WIDTH)
		return EINVAL;
	if (video->src_height < XE_PLANES_NV12_MIN_HEIGHT)
		return EINVAL;
	if (video->src_height > XE_PLANES_MAX_HEIGHT)
		return EINVAL;

	/* Refuses a source whose offset or size is odd: the CbCr half has half of each. */
	if ((video->src_x & 1U) != 0U)
		return EINVAL;
	if ((video->src_y & 1U) != 0U)
		return EINVAL;
	if ((video->src_width & 1U) != 0U)
		return EINVAL;
	if ((video->src_height & 1U) != 0U)
		return EINVAL;

	/* Refuses an empty destination. */
	if (video->dst_width == 0U)
		return EINVAL;
	if (video->dst_height == 0U)
		return EINVAL;

	/* Refuses a destination that is not wholly inside the pipe. */
	right = (uint64_t)video->dst_x + video->dst_width;
	bottom = (uint64_t)video->dst_y + video->dst_height;
	if (right > pipe->width)
		return EINVAL;
	if (bottom > pipe->height)
		return EINVAL;

	/* Succeeded: the picture is one a plan can place. */
	return 0;
}

/*
 * Fills in one surface of a plan.
 */
static void
xe_planes_surface_set(
	struct xe_planes_surface *surface,
	unsigned role,
	unsigned plane,
	uint32_t src_width,
	uint32_t src_height,
	uint32_t dst_width,
	uint32_t dst_height,
	unsigned cpp,
	unsigned layout,
	uint32_t rate_src_width,
	uint32_t rate_src_height)
{
	/* The surface's kind and plane, its source and destination, and how it lies. */
	surface->role = role;
	surface->plane = plane;
	surface->src_width = src_width;
	surface->src_height = src_height;
	surface->dst_width = dst_width;
	surface->dst_height = dst_height;
	surface->cpp = cpp;
	surface->layout = layout;

	/* The source size the scale of the surface's rates is taken from. */
	surface->rate_src_width = rate_src_width;
	surface->rate_src_height = rate_src_height;
}
