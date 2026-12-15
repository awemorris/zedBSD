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

#include <drivers/kapi/kcrt.h>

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

/* The pipe scalers a display 11 to 13 pipe has; an update binds the picture to one of them. */
#define I915_XD_PLANES_SCALERS		2U

/* The Y plane of an NV12 picture on display 13 (plane 5 is kept for a second picture). */
#define I915_XD_PLANES_Y_PLANE		4U

/*
 * The alignment of a linear surface, the CbCr half of a linear NV12
 * picture included (256 KiB).
 *
 * Value referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_fb.c
 * (intel_linear_alignment, intel_surf_alignment: a semi-planar CbCr plane
 * of a linear framebuffer on display 12 and later).
 */
#define I915_XD_PLANES_LINEAR_ALIGN	0x40000U

static unsigned i915_xd_planes_shape(const struct i915_xd_planes_input *input);
static void i915_xd_planes_add(struct i915_xd_planes_update *update, uint32_t offset, uint32_t value);
static void i915_xd_planes_add_pair(struct i915_xd_planes_update *update, unsigned pipe, unsigned plane, const struct i915_xd_planes_nv12_words *words, int uv);
static void i915_xd_planes_add_arm(struct i915_xd_planes_update *update, unsigned plane, int desktop, uint32_t ctl, uint32_t surf, const struct i915_xd_ddb *ddb);
static void i915_xd_planes_add_wm(struct i915_xd_planes_update *update, unsigned plane, const struct i915_xd_plane_wm *wm, const struct i915_xd_ddb *ddb);
static int i915_xd_planes_in(unsigned plane, const struct i915_xd_planes_state *state);
static int i915_xd_planes_overlaps(const struct i915_xd_ddb *range, const struct i915_xd_ddb *ranges, unsigned plane);
static uint64_t i915_xd_planes_adjust(uint64_t rate, const struct i915_xd_planes_surface *surface);
static uint64_t i915_xd_planes_relative(const struct i915_xd_planes_surface *surface);
static void i915_xd_planes_fit(struct i915_xd_wm_level *level, const struct i915_xd_ddb *ddb);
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
	unsigned index;

	/* Each plane of the plan, on its own plane's words. */
	for (index = 0U; index < plan->count; index++)
		drv_i915_xd_wm_write_plane_n(io, platform, pipe, input->surface[index].plane, plan->wm_levels, &plan->wm[index], 0, &plan->ddb[index]);
}

/*
 * The input CSC of an HDR plane for each colour space: six coefficient
 * words (full-range YCbCr to full-range RGB, after the plane's range
 * correction), and the pre-offsets that centre Cb and Cr.
 *
 * Values referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_program_input_csc: input_csc_matrix, PREOFF_YUV_TO_RGB_HI, _ME, _LO,
 * ROFF, GOFF, BOFF).
 */
static const uint32_t i915_xd_planes_csc[3][6] = {
	{ 0x7af87800U, 0x00000000U, 0x8b287800U, 0x9ac00000U, 0x00007800U, 0x7dd80000U },
	{ 0x7c987800U, 0x00000000U, 0x9ef87800U, 0xac000000U, 0x00007800U, 0x7ed80000U },
	{ 0x7bc87800U, 0x00000000U, 0x89287800U, 0xaa880000U, 0x00007800U, 0x7f100000U }
};
static const uint32_t i915_xd_planes_preoff[3] = { 0x1800U, 0x0000U, 0x1800U };

/*
 * Fills the words of an NV12 picture on a plane pair: the CbCr plane's
 * control (enabled, NV12, linear or Y tiles, no arbiter slot on display
 * 13 for a 1-byte format) and the Y plane's (the same with its Y-plane
 * bit), the colour control both share (no plane gamma, the input CSC on,
 * the range correction off for a full-range picture), the CbCr plane's
 * chroma upsampler (the Y plane named, MPEG-2 siting), the stride (64-byte
 * units linear, 128-byte tiles), the size of the source in luma pixels for
 * both, the positions (the CbCr plane at the origin under a scaler, the
 * Y plane where the picture is shown), the surfaces (the Y half on a
 * page, a linear CbCr half on 256 KiB) with the rest of each half's start
 * and the source's origin in the offsets, and
 * the input CSC.  Returns 0, or EINVAL for planes the pair cannot be, an
 * odd or empty source, a pitch not of the layout's unit, a surface off a
 * page, or a Y-tiled CbCr half not on a row of tiles.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (skl_plane_ctl, adlp_plane_ctl_arb_slots, glk_plane_color_ctl,
 * skl_plane_check's cus_ctl, icl_plane_update_noarm, skl_plane_stride,
 * icl_program_input_csc), display/intel_display.c (icl_check_nv12_planes:
 * the Y plane's control and colour control, its rectangles).
 */
int
drv_i915_xd_planes_nv12_words(
	const struct i915_xd_platform *platform,
	const struct i915_xd_planes_nv12 *picture,
	struct i915_xd_planes_nv12_words *words)
{
	uint32_t uv_start;
	uint32_t rest;
	uint32_t unit;
	unsigned index;

	/* Nothing filled yet. */
	kern_memset(words, 0, sizeof(*words));

	/* A CbCr HDR plane, a Y plane of display 13, an even source, a known colour space. */
	if (picture->uv_plane == 0U || picture->uv_plane > I915_XD_PLANE_HDR_LAST)
		return EINVAL;
	if (picture->y_plane != 4U && picture->y_plane != 5U)
		return EINVAL;
	if (picture->src_width < 2U || picture->src_height < 2U ||
	    ((picture->src_x | picture->src_y | picture->src_width | picture->src_height) & 1U) != 0U)
		return EINVAL;
	if (picture->colorspace > I915_XD_PLANES_BT2020)
		return EINVAL;

	/* The pitch in the layout's unit, the surface on a page. */
	unit = 64U;
	if (picture->tiled)
		unit = 128U;
	if (picture->pitch == 0U || (picture->pitch % unit) != 0U || picture->pitch / unit > I915_XD_PLANE_STRIDE_UNITS)
		return EINVAL;
	if ((picture->surf & 0xfffU) != 0U)
		return EINVAL;

	/* The controls: NV12, the layout, the Y half's bit. */
	words->uv_ctl = I915_XD_PLANE_CTL_ENABLE | i915_xd_field_put(I915_XD_PLANE_CTL_FORMAT, I915_XD_PLANE_CTL_FORMAT_NV12);
	if (picture->tiled)
		words->uv_ctl |= i915_xd_field_put(I915_XD_PLANE_CTL_TILING, I915_XD_PLANE_CTL_TILING_Y);
	if (platform->display_ver == 13U)
		words->uv_ctl |= i915_xd_field_put(I915_XD_PLANE_CTL_ARB_SLOTS, 0U);
	words->y_ctl = words->uv_ctl | I915_XD_PLANE_CTL_Y_PLANE;

	/* The colour control both halves share, and the CbCr plane's upsampler. */
	words->color_ctl = I915_XD_PLANE_COLOR_GAMMA_OFF | I915_XD_PLANE_COLOR_INPUT_CSC;
	if (picture->full_range)
		words->color_ctl |= I915_XD_PLANE_COLOR_RANGE_OFF;
	words->cus_ctl = I915_XD_PLANE_CUS_ENABLE | I915_XD_PLANE_CUS_VPHASE_NEGATIVE | I915_XD_PLANE_CUS_VPHASE_QUARTER;
	if (picture->y_plane == 5U)
		words->cus_ctl |= I915_XD_PLANE_CUS_Y_PLANE_5;

	/* The stride, the source's size, the positions. */
	words->stride = i915_xd_field_put(I915_XD_PLANE_STRIDE_UNITS, picture->pitch / unit);
	words->size = ((picture->src_height - 1U) << 16) | (picture->src_width - 1U);
	words->y_pos = (picture->dst_y << 16) | picture->dst_x;
	words->uv_pos = words->y_pos;
	if (picture->scaled)
		words->uv_pos = 0U;

	/* The Y half: its surface and the source's origin. */
	words->y_surf = picture->surf;
	words->y_offset = (picture->src_y << 16) | picture->src_x;

	/* The CbCr half: 256 KiB in a linear picture (the rest in rows and pairs), a row of tiles in a tiled one. */
	uv_start = picture->surf + picture->uv_offset;
	if (picture->tiled) {
		if ((picture->uv_offset % (picture->pitch * 32U)) != 0U)
			return EINVAL;
		words->uv_surf = uv_start;
		words->uv_offset = ((picture->src_y / 2U) << 16) | (picture->src_x / 2U);
	} else {
		words->uv_surf = uv_start & ~(I915_XD_PLANES_LINEAR_ALIGN - 1U);
		rest = uv_start - words->uv_surf;
		words->uv_offset = (((rest / picture->pitch) + picture->src_y / 2U) << 16) | (((rest % picture->pitch) / 2U) + picture->src_x / 2U);
	}

	/* The input CSC of the colour space. */
	for (index = 0U; index < 6U; index++)
		words->csc[index] = i915_xd_planes_csc[picture->colorspace][index];
	for (index = 0U; index < 3U; index++)
		words->preoff[index] = i915_xd_planes_preoff[index];

	/* Succeeded: the words. */
	return 0;
}

/*
 * Reports a scaler's initial phase for a scale (16.16, source over
 * destination) of a component subsampled by sub (1 or 2), co-sited or
 * not: half a destination pixel's worth of source from -0.5, in u2.13
 * with the trip bit for a phase at or past 0.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_scaler.c
 * (skl_scaler_calc_phase).
 */
uint16_t
drv_i915_xd_planes_scaler_phase(
	unsigned sub,
	uint32_t scale,
	int cosited)
{
	int32_t phase;
	uint16_t trip;

	/* From -0.5, the co-sited start, half a pixel of the scale. */
	phase = -0x8000;
	if (cosited)
		phase += (int32_t)(((sub - 1U) * 0x8000U) / sub);
	phase += (int32_t)(scale / (2U * sub));

	/* A negative phase wraps; one at or past 0 trips. */
	trip = 0U;
	if (phase < 0) {
		phase = 0x10000 + phase;
	} else {
		trip = I915_XD_PS_PHASE_TRIP;
	}

	/* Succeeded: u2.13 with the trip bit. */
	return (uint16_t)((((uint32_t)phase >> 2) & I915_XD_PS_PHASE_MASK) | trip);
}

/*
 * Fills a pipe scaler's words for a plane (1 to 5) of an HDR plane's
 * picture (an RGB plane, or the CbCr plane of an NV12 pair, whose
 * upsampler leaves the scaler full-resolution samples): enabled, bound to
 * the plane, the normal mode and the medium filter; the window where the
 * picture is shown; the CbCr or RGB phase of the scale each way (the Y
 * phase is not used: 0).  Returns 0, or EINVAL for a plane past the fifth
 * or an empty rectangle.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_scaler.c
 * (skl_program_plane_scaler, intel_atomic_setup_scaler's PS_SCALER_MODE_NORMAL
 * for an HDR plane).
 */
int
drv_i915_xd_planes_scaler_words(
	unsigned plane,
	uint32_t src_width,
	uint32_t src_height,
	uint32_t dst_x,
	uint32_t dst_y,
	uint32_t dst_width,
	uint32_t dst_height,
	struct i915_xd_planes_scaler *scaler)
{
	uint32_t hscale;
	uint32_t vscale;

	/* Nothing filled yet; a plane and a rectangle. */
	kern_memset(scaler, 0, sizeof(*scaler));
	if (plane == 0U || plane > I915_XD_PLANES_LAST)
		return EINVAL;
	if (src_width == 0U || src_height == 0U || dst_width == 0U || dst_height == 0U)
		return EINVAL;

	/* Enabled and bound to the plane. */
	scaler->ctrl = I915_XD_PS_CTRL_ENABLE | i915_xd_field_put(I915_XD_PS_CTRL_BINDING, plane);

	/* The window. */
	scaler->win_pos = i915_xd_field_put(I915_XD_PS_WIN_HIGH, dst_x) | i915_xd_field_put(I915_XD_PS_WIN_LOW, dst_y);
	scaler->win_sz = i915_xd_field_put(I915_XD_PS_WIN_HIGH, dst_width) | i915_xd_field_put(I915_XD_PS_WIN_LOW, dst_height);

	/* The phases of the scale each way. */
	hscale = (uint32_t)(((uint64_t)src_width << 16) / dst_width);
	vscale = (uint32_t)(((uint64_t)src_height << 16) / dst_height);
	scaler->hphase = i915_xd_field_put(I915_XD_PS_PHASE_UV_RGB, drv_i915_xd_planes_scaler_phase(1U, hscale, 0));
	scaler->vphase = i915_xd_field_put(I915_XD_PS_PHASE_UV_RGB, drv_i915_xd_planes_scaler_phase(1U, vscale, 0));

	/* Succeeded: the words. */
	return 0;
}

/*
 * Turns display 13's display page table off for the surfaces that are not
 * linear (CHICKEN_MISC_2 bit 30, read, changed, written): the planes then
 * read Y tiles through the GGTT.  Done when a pipe is lit and before a
 * Y-tiled plane is armed.  Returns the register as it was.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_dpt_common.c
 * (intel_dpt_configure, with enable_dpt=0).
 */
uint32_t
drv_i915_xd_planes_dpt_off(
	struct i915_xd_io *io)
{
	uint32_t old;

	/* What it holds, then the bit set and the rest kept. */
	old = drv_i915_xd_io_read(io, I915_XD_CHICKEN_MISC_2);
	(void)drv_i915_xd_io_rmw(io, I915_XD_CHICKEN_MISC_2, 0U, I915_XD_CHICKEN_MISC_2_DPT_OFF);

	/* Succeeded: what it held. */
	return old;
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
 * Makes an update of a pipe's planes from the arrangement they have now
 * to the one a picture asks for: none when it is hidden (request NULL or
 * not shown), under when it stacks below the screen's buffer, over
 * otherwise.  For a shown picture the planes are planned together (the
 * screen's buffer at the screen's size, the picture's two halves at its
 * source and shown sizes, in the order of their planes) and the picture's
 * words made; the screen's buffer takes the plan's watermarks and range,
 * and premultiplied alpha under a picture.  A scaled picture binds the
 * scaler it had when it stays on the same CbCr plane, and the other one
 * when it moves (the one it leaves is let go after the planes), so no
 * binding moves within one update.  The planes the arrangement leaves are
 * turned off with no watermarks and no range.  The screen's own plan's
 * range of its buffer (screen_ddb) is the buffer's range with no picture.
 * Nothing is written.  Returns I915_XD_PLANES_OK with the update and the
 * arrangement it leaves (next), or a plan's refusal, or
 * I915_XD_PLANES_WORDS when the picture's or the scaler's words cannot
 * be made; nothing is to be written then.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_display.c
 * (icl_check_nv12_planes: the Y plane takes the CbCr plane's words),
 * display/skl_scaler.c (intel_atomic_setup_scaler, skl_detach_scaler),
 * display/intel_atomic_plane.c (skl_crtc_planes_update_arm).
 */
unsigned
drv_i915_xd_planes_build(
	const struct i915_xd_planes_input *pipe_input,
	const struct i915_xd_ddb *screen_ddb,
	unsigned pipe,
	uint32_t screen_width,
	uint32_t screen_height,
	const struct i915_xd_planes_state *now,
	const struct i915_xd_planes_request *request,
	struct i915_xd_planes_update *update,
	struct i915_xd_planes_state *next,
	struct i915_xd_planes_plan *plan)
{
	static const struct i915_xd_plane_wm no_wm;
	static const struct i915_xd_ddb no_ddb;
	struct i915_xd_planes_input input;
	struct i915_xd_planes_nv12 picture;
	struct i915_xd_planes_nv12_words words;
	struct i915_xd_planes_scaler scaler;
	struct i915_xd_planes_surface *surface;
	unsigned now_desktop;
	unsigned uv_index;
	unsigned y_index;
	unsigned desktop_index;
	unsigned leaving[3];
	unsigned plane;
	unsigned index;
	unsigned refused;
	int error;

	/* Nothing made yet. */
	kern_memset(update, 0, sizeof(*update));
	kern_memset(next, 0, sizeof(*next));
	kern_memset(plan, 0, sizeof(*plan));

	/* A lit pipe whose arrangement was never changed has the screen's buffer on plane 1. */
	now_desktop = now->desktop_plane;
	if (now_desktop == 0U)
		now_desktop = 1U;

	/* A hidden picture: the screen's buffer alone on plane 1, opaque, on the screen's own plan. */
	if (request == NULL || !request->shown) {
		next->arrangement = I915_XD_PLANES_NONE;
		next->desktop_plane = 1U;
		update->desktop_plane = 1U;
		update->desktop_ddb = *screen_ddb;
	} else {
		/* Under or over the screen's buffer: the planes each arrangement puts things on. */
		next->arrangement = I915_XD_PLANES_OVER;
		next->uv_plane = 2U;
		next->desktop_plane = 1U;
		uv_index = 1U;
		desktop_index = 0U;
		if (request->below) {
			next->arrangement = I915_XD_PLANES_UNDER;
			next->uv_plane = 1U;
			next->desktop_plane = 2U;
			uv_index = 0U;
			desktop_index = 1U;
		}
		next->y_plane = I915_XD_PLANES_Y_PLANE;
		y_index = 2U;

		/* The plan's surfaces in the order of their planes: the screen's buffer and the picture's halves. */
		input = *pipe_input;
		input.count = 3U;
		surface = &input.surface[desktop_index];
		kern_memset(surface, 0, sizeof(*surface));
		surface->plane = next->desktop_plane;
		surface->src_width = screen_width;
		surface->src_height = screen_height;
		surface->dst_width = screen_width;
		surface->dst_height = screen_height;
		surface->cpp = 4U;
		surface->layout = I915_XD_WM_LINEAR;
		surface = &input.surface[uv_index];
		kern_memset(surface, 0, sizeof(*surface));
		surface->plane = next->uv_plane;
		surface->src_width = request->src_width;
		surface->src_height = request->src_height;
		surface->dst_width = request->dst_width;
		surface->dst_height = request->dst_height;
		surface->cpp = 2U;
		surface->layout = I915_XD_WM_LINEAR;
		if (request->tiled)
			surface->layout = I915_XD_WM_Y_TILED;
		surface->chroma = 1;
		input.surface[y_index] = *surface;
		input.surface[y_index].plane = next->y_plane;
		input.surface[y_index].cpp = 1U;
		input.surface[y_index].chroma = 0;

		/* The plan: the running display must carry the three planes. */
		refused = drv_i915_xd_planes_plan(&input, plan);
		if (refused != I915_XD_PLANES_OK)
			return refused;

		/* The picture's words: the pair, at the origin of the pipe under a scaler. */
		kern_memset(&picture, 0, sizeof(picture));
		picture.uv_plane = next->uv_plane;
		picture.y_plane = next->y_plane;
		picture.tiled = request->tiled;
		picture.pitch = request->pitch;
		picture.surf = request->surf;
		picture.uv_offset = request->uv_offset;
		picture.src_x = request->src_x;
		picture.src_y = request->src_y;
		picture.src_width = request->src_width;
		picture.src_height = request->src_height;
		picture.dst_x = request->dst_x;
		picture.dst_y = request->dst_y;
		if (request->src_width != request->dst_width || request->src_height != request->dst_height)
			picture.scaled = 1;
		picture.colorspace = request->colorspace;
		picture.full_range = request->full_range;
		error = drv_i915_xd_planes_nv12_words(pipe_input->platform, &picture, &words);
		if (error != 0)
			return I915_XD_PLANES_WORDS;

		/* A scaled picture keeps its scaler on the same CbCr plane and takes the other one when it moves. */
		next->scaled = picture.scaled;
		if (next->scaled) {
			next->scaler = 0U;
			if (now->scaled && now->uv_plane == next->uv_plane) {
				next->scaler = now->scaler;
			} else if (now->scaled) {
				next->scaler = (now->scaler + 1U) % I915_XD_PLANES_SCALERS;
			}

			error = drv_i915_xd_planes_scaler_words(next->uv_plane, request->src_width, request->src_height, request->dst_x, request->dst_y, request->dst_width, request->dst_height, &scaler);
			if (error != 0)
				return I915_XD_PLANES_WORDS;
		}

		/* The screen's buffer: the plan's watermarks and range, premultiplied over a picture below it. */
		update->desktop_plane = next->desktop_plane;
		update->premultiplied = request->below;
		update->planned = 1;
		update->wm_levels = plan->wm_levels;
		update->desktop_wm = plan->wm[desktop_index];
		update->desktop_ddb = plan->ddb[desktop_index];
		update->tiled = request->tiled;

		/* The picture's halves: their watermarks and ranges, their words that do not arm. */
		i915_xd_planes_add_wm(update, next->uv_plane, &plan->wm[uv_index], &plan->ddb[uv_index]);
		i915_xd_planes_add_wm(update, next->y_plane, &plan->wm[y_index], &plan->ddb[y_index]);
		i915_xd_planes_add_pair(update, pipe, next->uv_plane, &words, 1);
		i915_xd_planes_add_pair(update, pipe, next->y_plane, &words, 0);

		/* The scaler's phases go with the words that do not arm; its binding and window inside the window. */
		if (next->scaled) {
			i915_xd_planes_add(update, I915_XD_PS_VPHASE(pipe, next->scaler), scaler.vphase);
			i915_xd_planes_add(update, I915_XD_PS_HPHASE(pipe, next->scaler), scaler.hphase);
			update->attach[0].offset = I915_XD_PS_CTRL(pipe, next->scaler);
			update->attach[0].value = scaler.ctrl;
			update->attach[1].offset = I915_XD_PS_WIN_POS(pipe, next->scaler);
			update->attach[1].value = scaler.win_pos;
			update->attach[2].offset = I915_XD_PS_WIN_SZ(pipe, next->scaler);
			update->attach[2].value = scaler.win_sz;
			update->attach_count = 3U;
		}

		/* The picture's halves are armed with their control words and surfaces. */
		i915_xd_planes_add_arm(update, next->uv_plane, 0, words.uv_ctl, words.uv_surf, &plan->ddb[uv_index]);
		i915_xd_planes_add_arm(update, next->y_plane, 0, words.y_ctl, words.y_surf, &plan->ddb[y_index]);
	}

	/* The screen's buffer is armed too (its words are the screen's). */
	i915_xd_planes_add_arm(update, update->desktop_plane, 1, 0U, 0U, &update->desktop_ddb);

	/* Every plane the arrangement leaves goes off, with no watermarks and no range. */
	leaving[0] = now->uv_plane;
	leaving[1] = now->y_plane;
	leaving[2] = now_desktop;
	for (index = 0U; index < 3U; index++) {
		plane = leaving[index];
		if (plane == 0U)
			continue;
		if (i915_xd_planes_in(plane, next))
			continue;

		/* The upsampler of an HDR plane off with the other words, the plane off with the arms. */
		if (plane <= I915_XD_PLANE_HDR_LAST)
			i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_CUS_CTL(pipe), plane), 0U);
		i915_xd_planes_add_wm(update, plane, &no_wm, &no_ddb);
		i915_xd_planes_add_arm(update, plane, 0, 0U, 0U, &no_ddb);
	}

	/* A scaler the picture no longer reads through is let go after the planes. */
	if (now->scaled && (!next->scaled || next->scaler != now->scaler)) {
		update->detach[0].offset = I915_XD_PS_CTRL(pipe, now->scaler);
		update->detach[0].value = 0U;
		update->detach[1].offset = I915_XD_PS_WIN_POS(pipe, now->scaler);
		update->detach[1].value = 0U;
		update->detach[2].offset = I915_XD_PS_WIN_SZ(pipe, now->scaler);
		update->detach[2].value = 0U;
		update->detach_count = 3U;
	}

	/* Succeeded: the update and the arrangement it leaves. */
	return I915_XD_PLANES_OK;
}

/*
 * Orders an update's arms so that no plane takes a range of the display
 * buffer another plane still has: from the ranges the planes have now
 * (now, by plane number), each step arms the first plane whose new range
 * overlaps no other plane's, which then has its new range.  When no plane
 * can go (the ranges cross), the rest go in their own order.  Fills order
 * with indexes into arm and returns how many arms had to go overlapping
 * (0 for an update whose every arm found its place).
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/intel_atomic_plane.c
 * (skl_crtc_planes_update_arm, skl_next_plane_to_commit),
 * display/skl_watermark.c (skl_ddb_allocation_overlaps).
 */
unsigned
drv_i915_xd_planes_arm_order(
	const struct i915_xd_ddb *now,
	const struct i915_xd_planes_arm *arm,
	unsigned count,
	unsigned *order)
{
	struct i915_xd_ddb ranges[I915_XD_PLANES_PIPE_PLANES + 1U];
	unsigned placed[I915_XD_PLANES_PIPE_PLANES];
	unsigned done;
	unsigned index;
	unsigned forced;
	int found;
	int overlaps;

	/* The ranges now; nothing placed. */
	for (index = 0U; index <= I915_XD_PLANES_PIPE_PLANES; index++)
		ranges[index] = now[index];
	for (index = 0U; index < I915_XD_PLANES_PIPE_PLANES; index++)
		placed[index] = 0U;
	done = 0U;
	forced = 0U;

	/* One arm a step, the first whose new range is free of every other plane's. */
	while (done < count) {
		found = 0;
		for (index = 0U; index < count; index++) {
			if (placed[index])
				continue;
			overlaps = i915_xd_planes_overlaps(&arm[index].ddb, ranges, arm[index].plane);
			if (overlaps)
				continue;

			/* This plane goes next and has its new range from here. */
			order[done] = index;
			done++;
			placed[index] = 1U;
			ranges[arm[index].plane] = arm[index].ddb;
			found = 1;
			break;
		}

		/* Crossing ranges: the rest go as they come. */
		if (!found) {
			for (index = 0U; index < count; index++) {
				if (placed[index])
					continue;
				order[done] = index;
				done++;
				placed[index] = 1U;
				ranges[arm[index].plane] = arm[index].ddb;
				forced++;
			}
		}
	}

	/* Succeeded: the order, and the arms that had to overlap. */
	return forced;
}

/*
 * Reads the range of the display buffer each universal plane of a pipe
 * has now (now, by plane number; index 0 is left empty).  Read between
 * updates, after the last one latched, the words are the ones in use.
 */
void
drv_i915_xd_planes_ddb_read(
	struct i915_xd_io *io,
	unsigned pipe,
	struct i915_xd_ddb *now)
{
	uint32_t word;
	unsigned plane;

	/* Index 0 names no plane. */
	now[0].start = 0U;
	now[0].end = 0U;

	/* Each plane's range: no range for a zero word, else the start and the last block. */
	for (plane = 1U; plane <= I915_XD_PLANES_PIPE_PLANES; plane++) {
		word = drv_i915_xd_io_read(io, I915_XD_PLANE_N(I915_XD_PLANE_BUF_CFG(pipe), plane));
		now[plane].start = 0U;
		now[plane].end = 0U;
		if (word == 0U)
			continue;
		now[plane].start = (uint16_t)i915_xd_field_get(I915_XD_BUF_CFG_START, word);
		now[plane].end = (uint16_t)(i915_xd_field_get(I915_XD_BUF_CFG_END, word) + 1U);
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

/* Adds a word that does not arm to an update's list (the list is sized for the most an update writes). */
static void
i915_xd_planes_add(
	struct i915_xd_planes_update *update,
	uint32_t offset,
	uint32_t value)
{
	/* A full list takes no more. */
	if (update->noarm_count >= I915_XD_PLANES_WRITES)
		return;

	/* Succeeded: one more word. */
	update->noarm[update->noarm_count].offset = offset;
	update->noarm[update->noarm_count].value = value;
	update->noarm_count++;
}

/*
 * Adds the words of one half of an NV12 picture that do not arm (uv
 * nonzero: the CbCr half, with its upsampler and input CSC): the stride,
 * the position, the size, no colour key and an opaque plane alpha, the
 * offset, no auxiliary surface, and the colour control.
 *
 * Procedure referenced: Linux v6.8.12 drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_update_noarm, icl_program_input_csc).
 */
static void
i915_xd_planes_add_pair(
	struct i915_xd_planes_update *update,
	unsigned pipe,
	unsigned plane,
	const struct i915_xd_planes_nv12_words *words,
	int uv)
{
	unsigned index;

	/* The stride both halves share, the half's position, the source's size. */
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_STRIDE(pipe), plane), words->stride);
	if (uv) {
		i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_POS(pipe), plane), words->uv_pos);
	} else {
		i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_POS(pipe), plane), words->y_pos);
	}
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_SIZE(pipe), plane), words->size);

	/* No colour key, the plane opaque. */
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_KEYVAL(pipe), plane), 0U);
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_KEYMSK(pipe), plane), 0U);
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_KEYMAX(pipe), plane), I915_XD_PLANE_KEYMAX_ALPHA);

	/* The half's offset, no auxiliary surface. */
	if (uv) {
		i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_OFFSET(pipe), plane), words->uv_offset);
	} else {
		i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_OFFSET(pipe), plane), words->y_offset);
	}
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_AUX_DIST(pipe), plane), 0U);

	/* The colour control both halves share. */
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_COLOR_CTL(pipe), plane), words->color_ctl);

	/* The Y half has no upsampler and no input CSC of its own. */
	if (!uv)
		return;

	/* The CbCr half's upsampler, naming the Y plane. */
	i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_CUS_CTL(pipe), plane), words->cus_ctl);

	/* Its input CSC: the coefficients, the pre-offsets and the post-offsets. */
	for (index = 0U; index < 6U; index++)
		i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_INPUT_CSC_COEFF(pipe, index), plane), words->csc[index]);
	for (index = 0U; index < 3U; index++)
		i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_INPUT_CSC_PREOFF(pipe, index), plane), words->preoff[index]);
	for (index = 0U; index < 3U; index++)
		i915_xd_planes_add(update, I915_XD_PLANE_N(I915_XD_PLANE_INPUT_CSC_POSTOFF(pipe, index), plane), words->postoff[index]);
}

/* Adds a plane's arming to an update: the screen's buffer, or a plane's control word and surface. */
static void
i915_xd_planes_add_arm(
	struct i915_xd_planes_update *update,
	unsigned plane,
	int desktop,
	uint32_t ctl,
	uint32_t surf,
	const struct i915_xd_ddb *ddb)
{
	struct i915_xd_planes_arm *arm;

	/* A pipe's planes are armed once each at most. */
	if (update->arm_count >= I915_XD_PLANES_PIPE_PLANES)
		return;

	/* Succeeded: one more arm. */
	arm = &update->arm[update->arm_count];
	arm->plane = plane;
	arm->desktop = desktop;
	arm->ctl = ctl;
	arm->surf = surf;
	arm->ddb = *ddb;
	update->arm_count++;
}

/* Adds a plane's watermarks and range to an update. */
static void
i915_xd_planes_add_wm(
	struct i915_xd_planes_update *update,
	unsigned plane,
	const struct i915_xd_plane_wm *wm,
	const struct i915_xd_ddb *ddb)
{
	struct i915_xd_planes_wm_write *write;

	/* A pipe's planes have one entry each at most. */
	if (update->wm_count >= I915_XD_PLANES_PIPE_PLANES)
		return;

	/* Succeeded: one more plane's watermarks. */
	write = &update->wm[update->wm_count];
	write->plane = plane;
	write->wm = *wm;
	write->ddb = *ddb;
	update->wm_count++;
}

/* Tells whether an arrangement puts something on a plane. */
static int
i915_xd_planes_in(
	unsigned plane,
	const struct i915_xd_planes_state *state)
{
	/* The picture's halves and the screen's buffer. */
	if (plane == state->uv_plane)
		return 1;
	if (plane == state->y_plane)
		return 1;
	if (plane == state->desktop_plane)
		return 1;

	/* Succeeded: the plane is free. */
	return 0;
}

/*
 * Tells whether a range overlaps the range of any plane but one (ranges
 * by plane number); an empty range overlaps nothing.
 */
static int
i915_xd_planes_overlaps(
	const struct i915_xd_ddb *range,
	const struct i915_xd_ddb *ranges,
	unsigned plane)
{
	unsigned other;

	/* An empty range. */
	if (range->end <= range->start)
		return 0;

	/* Each other plane's range that is not empty. */
	for (other = 1U; other <= I915_XD_PLANES_PIPE_PLANES; other++) {
		if (other == plane)
			continue;
		if (ranges[other].end <= ranges[other].start)
			continue;
		if (range->start < ranges[other].end && ranges[other].start < range->end)
			return 1;
	}

	/* Succeeded: the range is free. */
	return 0;
}
