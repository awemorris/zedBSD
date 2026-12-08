/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan of several planes of one pipe (see xd-planes.h).
 *
 * Each surface gets its pixel rate (the pipe's, raised by downscaling),
 * its watermarks for its width, bytes per pixel and layout, and the
 * levels the vertical blank does not hold go off for all of them (the
 * blank is measured against the most lines any plane's level 0 needs).
 * The pipe's share of the display buffer is handed out as for one plane:
 * the cursor's fixed part at the end, then for the deepest level whose
 * smallest allocations of all the planes fit together, each plane its
 * smallest allocation of that level and a share of what is left by its
 * relative data rate, in the order of the planes; the deeper levels a
 * plane's range cannot hold go off.  The planes need a CD clock of half
 * their pixel rate, the display buffer's bandwidth (on each slice, the
 * largest data rate of a plane there times the planes there, over 64)
 * and the memory's read bandwidth (the data rate times 10 over 512); the
 * largest must not pass the running CD clock, which a plan never
 * changes.  The planes' data rate must fit the allowed QGV point.
 */

#include "xd-planes.h"

#include "../intel/display-regs-xd.h"

#include <kern/kcrt.h>

#include <uapi/errno.h>
#include <stddef.h>

/* The highest plane number of a pipe on display 11 to 13 (five universal planes). */
#define I915_XD_PLANES_LAST		5U

/* The memory read bandwidth's CD clock: the data rate times 10 over 512 (as xd-screen.c). */
#define I915_XD_PLANES_BW_MUL		10U
#define I915_XD_PLANES_BW_DIV		512U

/* The display buffer's bandwidth: the data rate a plane may take on a slice, over 64. */
#define I915_XD_PLANES_DBUF_DIV		64U

/* The most display buffer slices a platform has. */
#define I915_XD_PLANES_SLICES		4U

static unsigned i915_xd_planes_shape(const struct i915_xd_planes_input *input);
static uint64_t i915_xd_planes_adjust(uint64_t rate, const struct i915_xd_planes_surface *surface);
static uint64_t i915_xd_planes_relative(const struct i915_xd_planes_surface *surface);
static void i915_xd_planes_fit(struct i915_xd_wm_level *level, const struct i915_xd_ddb *ddb);
static uint32_t i915_xd_planes_word(const struct i915_xd_wm_level *level);
static uint32_t i915_xd_planes_div_round_up(uint64_t numerator, uint64_t denominator);

/*
 * Computes a plan of several planes (see the head of the file).  Returns
 * the refusal, also kept in plan->refused (I915_XD_PLANES_OK for none).
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_build_plane_wm, skl_max_wm0_lines, skl_wm_check_vblank,
 * skl_crtc_allocate_plane_ddb), display/intel_atomic_plane.c
 * (intel_adjusted_rate, intel_plane_pixel_rate, intel_plane_data_rate,
 * intel_plane_relative_data_rate), display/skl_universal_plane.c
 * (icl_plane_min_cdclk), display/intel_bw.c (intel_bw_dbuf_min_cdclk,
 * skl_plane_calc_dbuf_bw, intel_bw_crtc_min_cdclk).
 */
unsigned
drv_i915_xd_planes_plan(
	const struct i915_xd_planes_input *input,
	struct i915_xd_planes_plan *plan)
{
	const struct i915_xd_platform *platform;
	const struct i915_xd_planes_surface *surface;
	struct i915_xd_wm_pipe pipe;
	struct i915_xd_wm_surface wm_surface;
	uint64_t data_kbps;
	unsigned index;
	unsigned wm0_lines;
	unsigned refused;
	uint32_t need;
	int sagv_too_short;
	int error;

	/* Nothing planned yet. */
	kern_memset(plan, 0, sizeof(*plan));
	platform = input->platform;

	/* Refuses a set of surfaces the plan does not take. */
	refused = i915_xd_planes_shape(input);
	if (refused != I915_XD_PLANES_OK) {
		plan->refused = refused;
		return plan->refused;
	}
	plan->count = input->count;

	/* The pipe at the mode's pixel rate and line total. */
	pipe = input->wm;
	pipe.pixel_rate_khz = input->pixel_khz;
	pipe.htotal = input->htotal;
	plan->wm_levels = pipe.levels;

	/* Each surface's rates and watermarks, and the most lines a level 0 needs. */
	wm0_lines = 0U;
	data_kbps = 0U;
	for (index = 0U; index < input->count; index++) {
		surface = &input->surface[index];
		plan->pixel_khz[index] = (uint32_t)i915_xd_planes_adjust(input->pixel_khz, surface);
		plan->data_kbps[index] = plan->pixel_khz[index] * surface->cpp;
		plan->relative_rate[index] = i915_xd_planes_relative(surface);
		data_kbps += plan->data_kbps[index];

		kern_memset(&wm_surface, 0, sizeof(wm_surface));
		wm_surface.width = surface->src_width;
		if (surface->chroma)
			wm_surface.width = surface->src_width / 2U;
		wm_surface.cpp = surface->cpp;
		wm_surface.layout = surface->layout;
		wm_surface.pixel_rate_khz = plan->pixel_khz[index];
		drv_i915_xd_wm_plane(platform, &pipe, &wm_surface, &plan->wm[index]);
		if (plan->wm[index].level[0].lines > wm0_lines)
			wm0_lines = plan->wm[index].level[0].lines;
	}

	/* The deepest level the vertical blank holds, for every plane. */
	error = drv_i915_xd_wm_vblank_level(&pipe, input->pixel_khz, input->vblank_lines, input->frame_start_delay, wm0_lines, &plan->deepest, &sagv_too_short);
	if (error != 0) {
		plan->wm_error = error;
		plan->refused = I915_XD_PLANES_WM;
		return plan->refused;
	}

	/* The deeper levels go off; before display 12 the SAGV's block time does not count. */
	if (platform->display_ver < 12U)
		sagv_too_short = 0;
	for (index = 0U; index < input->count; index++)
		drv_i915_xd_wm_cut(&plan->wm[index], pipe.levels, plan->deepest, sagv_too_short);

	/* The pipe's share handed out between the planes. */
	error = drv_i915_xd_planes_allocate(&pipe, &input->pipe_ddb, input->cursor_blocks, input->count, plan->wm, plan->relative_rate, plan->ddb, &plan->cursor_ddb, &plan->level);
	if (error != 0) {
		plan->wm_error = error;
		plan->refused = I915_XD_PLANES_WM;
		return plan->refused;
	}

	/* The planes' CD clock: half the fastest plane's pixel rate. */
	need = 0U;
	for (index = 0U; index < input->count; index++) {
		if (i915_xd_planes_div_round_up(plan->pixel_khz[index], 2U) > need)
			need = i915_xd_planes_div_round_up(plan->pixel_khz[index], 2U);
	}

	/* A platform that can underrun at half the pixel rate needs the pipe's whole pixel rate. */
	if ((platform->wa & I915_XD_WA_CDCLK_PIXEL_RATE) != 0U && input->pixel_khz > need)
		need = input->pixel_khz;
	plan->plane_min_cdclk_khz = need;

	/* The display buffer's bandwidth and, from display 12 on, the memory's read bandwidth. */
	plan->dbuf_min_cdclk_khz = drv_i915_xd_planes_dbuf_cdclk(platform, input->count, plan->ddb, plan->data_kbps);
	plan->bw_min_cdclk_khz = 0U;
	if (platform->display_ver >= 12U)
		plan->bw_min_cdclk_khz = i915_xd_planes_div_round_up(data_kbps * I915_XD_PLANES_BW_MUL, I915_XD_PLANES_BW_DIV);

	/* The largest need, against the running CD clock (a plan never changes it). */
	if (plan->dbuf_min_cdclk_khz > need)
		need = plan->dbuf_min_cdclk_khz;
	if (plan->bw_min_cdclk_khz > need)
		need = plan->bw_min_cdclk_khz;
	plan->min_cdclk_khz = need;
	if (need > input->cdclk_khz) {
		plan->refused = I915_XD_PLANES_CDCLK;
		return plan->refused;
	}

	/* The allowed QGV point must carry the planes. */
	plan->data_mbps = i915_xd_planes_div_round_up(data_kbps, 1000U);
	if (input->qgv_mbps == 0U || plan->data_mbps > input->qgv_mbps) {
		plan->refused = I915_XD_PLANES_QGV;
		return plan->refused;
	}

	/* Succeeded: the running display carries the planes. */
	return I915_XD_PLANES_OK;
}

/*
 * Hands a pipe's share out between planes: the cursor's part at the end,
 * then for the deepest level whose smallest allocations of all the
 * planes fit together, each plane in order its smallest allocation of
 * that level and a share of the rest by its relative data rate; the
 * deeper levels a plane's range cannot hold are turned off and given the
 * blocks and lines of the level below, and the transition and SAGV
 * watermarks that do not fit are turned off.  With one plane this is
 * drv_i915_xd_wm_allocate() exactly.  Returns 0 with the level kept, or
 * EINVAL when not even level 0 fits.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_crtc_allocate_plane_ddb, skl_allocate_plane_ddb, skl_check_wm_level,
 * skl_need_wm_copy_wa).
 */
int
drv_i915_xd_planes_allocate(
	const struct i915_xd_wm_pipe *pipe,
	const struct i915_xd_ddb *range,
	uint16_t cursor_blocks,
	unsigned count,
	struct i915_xd_plane_wm *wm,
	const uint64_t *rates,
	struct i915_xd_ddb *ddb,
	struct i915_xd_ddb *cursor_ddb,
	unsigned *level)
{
	struct i915_xd_wm_level *below;
	struct i915_xd_wm_level *at;
	uint64_t total_rate;
	uint32_t size;
	uint32_t blocks;
	uint32_t extra;
	uint16_t start;
	unsigned index;
	unsigned step;
	unsigned found;
	int fits;

	/* Nothing to hand out. */
	for (index = 0U; index < count; index++) {
		ddb[index].start = 0U;
		ddb[index].end = 0U;
	}
	cursor_ddb->start = 0U;
	cursor_ddb->end = 0U;
	*level = 0U;
	size = (uint32_t)(range->end - range->start);
	if (size == 0U)
		return 0;

	/* The cursor's part at the end. */
	size -= cursor_blocks;
	cursor_ddb->start = (uint16_t)(range->end - cursor_blocks);
	cursor_ddb->end = range->end;

	/* The deepest level whose smallest allocations fit together. */
	fits = 0;
	found = 0U;
	for (step = pipe->levels; step > 0U; step--) {
		blocks = 0U;
		for (index = 0U; index < count; index++)
			blocks += wm[index].level[step - 1U].min_ddb;
		if (blocks <= size) {
			size -= blocks;
			found = step - 1U;
			fits = 1;
			break;
		}
	}

	/* Refuses planes whose level 0 does not fit. */
	if (!fits)
		return EINVAL;

	/* The rest by relative data rate, in the planes' order. */
	total_rate = 0U;
	for (index = 0U; index < count; index++)
		total_rate += rates[index];
	if (total_rate == 0U)
		size = 0U;

	/* Each plane's range: its smallest allocation and its share. */
	start = range->start;
	for (index = 0U; index < count; index++) {
		extra = 0U;
		if (rates[index] != 0U) {
			extra = i915_xd_planes_div_round_up((uint64_t)size * rates[index], total_rate);
			if (extra > size)
				extra = size;
			size -= extra;
			total_rate -= rates[index];
		}

		blocks = wm[index].level[found].min_ddb + extra;
		if (blocks != 0U) {
			ddb[index].start = start;
			ddb[index].end = (uint16_t)(start + blocks);
			start = ddb[index].end;
		}
	}

	/* The deeper levels each range cannot hold, given the level below. */
	for (step = found + 1U; step < pipe->levels && step < I915_XD_WM_LEVELS; step++) {
		for (index = 0U; index < count; index++) {
			at = &wm[index].level[step];
			below = &wm[index].level[step - 1U];
			i915_xd_planes_fit(at, &ddb[index]);
			if (!at->enable) {
				at->blocks = below->blocks;
				at->lines = below->lines;
				at->ignore_lines = below->ignore_lines;
			}
		}
	}

	/* The transition and the SAGV watermarks. */
	for (index = 0U; index < count; index++) {
		i915_xd_planes_fit(&wm[index].trans, &ddb[index]);
		i915_xd_planes_fit(&wm[index].sagv, &ddb[index]);
		i915_xd_planes_fit(&wm[index].sagv_trans, &ddb[index]);
	}

	/* Succeeded: the share is handed out. */
	*level = found;
	return 0;
}

/*
 * Reports the CD clock the display buffer's bandwidth needs: on each
 * slice, the largest data rate of a plane whose range lies on it, times
 * the planes there (the arbiter shares a slice equally), the largest of
 * the slices, over 64.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_bw.c
 * (intel_bw_dbuf_min_cdclk, skl_plane_calc_dbuf_bw), display/skl_watermark.c
 * (skl_ddb_dbuf_slice_mask).
 */
uint32_t
drv_i915_xd_planes_dbuf_cdclk(
	const struct i915_xd_platform *platform,
	unsigned count,
	const struct i915_xd_ddb *ddb,
	const uint32_t *data_kbps)
{
	uint64_t slice_most;
	uint64_t most;
	uint32_t slice_blocks;
	unsigned slice;
	unsigned first;
	unsigned last;
	unsigned planes;
	unsigned index;

	/* A platform without slices has no such need. */
	if (platform->dbuf_slices == 0U || platform->dbuf_blocks == 0U)
		return 0U;
	slice_blocks = platform->dbuf_blocks / platform->dbuf_slices;

	/* Each slice: the planes whose range touches it. */
	most = 0U;
	for (slice = 0U; slice < platform->dbuf_slices && slice < I915_XD_PLANES_SLICES; slice++) {
		slice_most = 0U;
		planes = 0U;
		for (index = 0U; index < count; index++) {
			if (ddb[index].end <= ddb[index].start)
				continue;

			first = ddb[index].start / slice_blocks;
			last = (unsigned)(ddb[index].end - 1U) / slice_blocks;
			if (slice < first || slice > last)
				continue;

			planes++;
			if (data_kbps[index] > slice_most)
				slice_most = data_kbps[index];
		}

		/* The slice's need, the largest kept. */
		if (slice_most * planes > most)
			most = slice_most * planes;
	}

	/* Succeeded: the clock, rounded up. */
	return i915_xd_planes_div_round_up(most, I915_XD_PLANES_DBUF_DIV);
}

/*
 * Writes each planned plane's watermarks (each level, the transition, on
 * display 13 the hardware SAGV level and its transition, level 0 not
 * from the SAGV watermark) and its buffer range.  The plane's surface
 * write arms them.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_write_plane_wm).
 */
void
drv_i915_xd_planes_write(
	struct i915_xd_io *io,
	const struct i915_xd_platform *platform,
	unsigned pipe,
	const struct i915_xd_planes_input *input,
	const struct i915_xd_planes_plan *plan)
{
	const struct i915_xd_plane_wm *wm;
	const struct i915_xd_ddb *ddb;
	unsigned index;
	unsigned level;
	unsigned plane;
	uint32_t word;

	/* Each plane of the plan. */
	for (index = 0U; index < plan->count; index++) {
		plane = input->surface[index].plane;
		wm = &plan->wm[index];
		ddb = &plan->ddb[index];

		/* The levels and the transition. */
		for (level = 0U; level < plan->wm_levels && level < I915_XD_WM_LEVELS; level++)
			drv_i915_xd_io_write(io, I915_XD_PLANE_N(I915_XD_PLANE_WM(pipe, level), plane), i915_xd_planes_word(&wm->level[level]));
		drv_i915_xd_io_write(io, I915_XD_PLANE_N(I915_XD_PLANE_WM_TRANS(pipe), plane), i915_xd_planes_word(&wm->trans));

		/* The hardware SAGV levels. */
		if (platform->hw_sagv_wm) {
			drv_i915_xd_io_write(io, I915_XD_PLANE_N(I915_XD_PLANE_WM_SAGV(pipe), plane), i915_xd_planes_word(&wm->sagv));
			drv_i915_xd_io_write(io, I915_XD_PLANE_N(I915_XD_PLANE_WM_SAGV_TRANS(pipe), plane), i915_xd_planes_word(&wm->sagv_trans));
		}

		/* The buffer range (end less one; none is 0). */
		word = 0U;
		if (ddb->end != 0U)
			word = i915_xd_field_put(I915_XD_BUF_CFG_END, ddb->end - 1U) | i915_xd_field_put(I915_XD_BUF_CFG_START, ddb->start);
		drv_i915_xd_io_write(io, I915_XD_PLANE_N(I915_XD_PLANE_BUF_CFG(pipe), plane), word);
	}
}

/* Names a refusal for the log. */
const char *
drv_i915_xd_planes_refusal_name(
	unsigned refused)
{
	/* Each refusal. */
	switch (refused) {
	case I915_XD_PLANES_OK:
		return "ok";
	case I915_XD_PLANES_SHAPE:
		return "shape";
	case I915_XD_PLANES_WM:
		return "watermarks";
	case I915_XD_PLANES_CDCLK:
		return "cdclk";
	case I915_XD_PLANES_QGV:
		return "qgv";
	default:
		return "unknown";
	}
}

/*
 * Tells whether the plan takes the surfaces: one to three, each on a
 * plane of the pipe with a non-empty source and destination, bytes per
 * pixel, a known layout, and memory that names its levels.
 */
static unsigned
i915_xd_planes_shape(
	const struct i915_xd_planes_input *input)
{
	const struct i915_xd_planes_surface *surface;
	unsigned index;

	/* The count and the levels. */
	if (input->platform == NULL || input->count == 0U || input->count > I915_XD_PLANES_MAX)
		return I915_XD_PLANES_SHAPE;
	if (input->wm.levels == 0U || input->wm.levels > I915_XD_WM_LEVELS)
		return I915_XD_PLANES_SHAPE;

	/* Each surface. */
	for (index = 0U; index < input->count; index++) {
		surface = &input->surface[index];
		if (surface->plane == 0U || surface->plane > I915_XD_PLANES_LAST)
			return I915_XD_PLANES_SHAPE;
		if (surface->src_width == 0U || surface->src_height == 0U || surface->dst_width == 0U || surface->dst_height == 0U)
			return I915_XD_PLANES_SHAPE;
		if (surface->cpp == 0U)
			return I915_XD_PLANES_SHAPE;
		if (surface->layout != I915_XD_WM_LINEAR && surface->layout != I915_XD_WM_Y_TILED)
			return I915_XD_PLANES_SHAPE;
	}

	/* Succeeded: the plan takes them. */
	return I915_XD_PLANES_OK;
}

/*
 * Raises a rate by the area a surface is shrunk by (an enlarged one is
 * read no faster): the rate times the source's area over the shown
 * area, the shown sides no larger than the source's, rounded up.
 */
static uint64_t
i915_xd_planes_adjust(
	uint64_t rate,
	const struct i915_xd_planes_surface *surface)
{
	uint64_t dst_width;
	uint64_t dst_height;
	uint64_t area;

	/* No faster than the source. */
	dst_width = surface->dst_width;
	if (dst_width > surface->src_width)
		dst_width = surface->src_width;
	dst_height = surface->dst_height;
	if (dst_height > surface->src_height)
		dst_height = surface->src_height;

	/* The rate times the source's area over the shown area. */
	area = dst_width * dst_height;
	return (rate * surface->src_width * surface->src_height + area - 1U) / area;
}

/*
 * Reports a surface's relative data rate, its claim on the rest of the
 * buffer: its samples' bytes (a CbCr half has a quarter of the
 * picture's samples), raised by the area it is shrunk by.
 */
static uint64_t
i915_xd_planes_relative(
	const struct i915_xd_planes_surface *surface)
{
	uint64_t width;
	uint64_t height;

	/* The samples. */
	width = surface->src_width;
	height = surface->src_height;
	if (surface->chroma) {
		width /= 2U;
		height /= 2U;
	}

	/* Their bytes, shrunk or not. */
	return i915_xd_planes_adjust(width * height * surface->cpp, surface);
}

/* Turns a watermark off when the range cannot hold its smallest allocation. */
static void
i915_xd_planes_fit(
	struct i915_xd_wm_level *level,
	const struct i915_xd_ddb *ddb)
{
	/* A watermark the range holds stays. */
	if (level->min_ddb <= (uint16_t)(ddb->end - ddb->start))
		return;

	/* The watermark goes. */
	level->enable = 0U;
	level->ignore_lines = 0U;
	level->blocks = 0U;
	level->lines = 0U;
	level->min_ddb = 0U;
}

/* Encodes a watermark level as its register word. */
static uint32_t
i915_xd_planes_word(
	const struct i915_xd_wm_level *level)
{
	uint32_t word;

	/* The blocks and the lines, the enable and the lines ignored. */
	word = i915_xd_field_put(I915_XD_WM_BLOCKS, level->blocks) | i915_xd_field_put(I915_XD_WM_LINES, level->lines);
	if (level->enable)
		word |= I915_XD_WM_ENABLE;
	if (level->ignore_lines)
		word |= I915_XD_WM_IGNORE_LINES;

	/* Succeeded: the word. */
	return word;
}

/* Divides, rounding up (0 for a zero divisor). */
static uint32_t
i915_xd_planes_div_round_up(
	uint64_t numerator,
	uint64_t denominator)
{
	/* Nothing divides by zero. */
	if (denominator == 0U)
		return 0U;

	/* Succeeded: the quotient, rounded up. */
	return (uint32_t)((numerator + denominator - 1U) / denominator);
}
