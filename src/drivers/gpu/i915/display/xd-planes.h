/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan of several planes of one pipe on display 11 to 13
 * (xd-planes.c): the watermarks of each plane, the split of the pipe's
 * share of the display buffer between them, and the check that the
 * running CD clock and the allowed memory bandwidth carry them.
 *
 * A plane of the plan is one scanned surface: an RGB plane, or one half
 * of an NV12 picture (the CbCr half on its HDR plane, the Y half on its Y
 * plane, each with its own buffer range and watermarks from display 11
 * on).  The plan of one plane is the screen's plan (xd-screen.c) bit for
 * bit: the same levels, the same cut, the same range and the same
 * cursor part.  Nothing is written by the plan; drv_i915_xd_planes_write()
 * writes the planes' watermarks and ranges, which their surface write
 * arms.
 */

#ifndef DRIVERS_GPU_I915_DISPLAY_XD_PLANES_H
#define DRIVERS_GPU_I915_DISPLAY_XD_PLANES_H

#include <stdint.h>

#include "xd-dbuf.h"
#include "xd-io.h"
#include "xd-platform.h"

/* The most planes one plan holds: the desktop and the two halves of an NV12 picture. */
#define I915_XD_PLANES_MAX		3U

/*
 * Why a plan was refused: a surface the plan does not take (no plane, a
 * plane number past the pipe's, an empty rectangle), watermarks no
 * buffer range holds, a CD clock above the running one, more memory
 * bandwidth than the allowed QGV point gives.
 */
#define I915_XD_PLANES_OK		0U
#define I915_XD_PLANES_SHAPE		1U
#define I915_XD_PLANES_WM		2U
#define I915_XD_PLANES_CDCLK		3U
#define I915_XD_PLANES_QGV		4U

/*
 * One surface of the plan: the hardware plane that scans it (1 to 5),
 * the source rectangle's size and the size it is shown at on the pipe
 * (both in the picture's pixels: for an NV12 picture, the luma's), its
 * bytes per pixel and layout (I915_XD_WM_LINEAR or I915_XD_WM_Y_TILED),
 * and whether it is the CbCr half of a 4:2:0 picture (half the width and
 * height in its own samples).
 */
struct i915_xd_planes_surface {
	unsigned plane;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_width;
	uint32_t dst_height;
	unsigned cpp;
	unsigned layout;
	int chroma;
};

/*
 * What a plan is computed from: the platform; the pipe's watermark
 * description (levels, latencies, isochronous priority control, SAGV
 * block time; its pixel rate and line total come from below), the
 * mode's pixel rate, line total, lines of the vertical blank and the
 * frame start delay; the pipe's share of the display buffer and the
 * cursor's fixed part of it (as the screen's plan computed them); the
 * running CD clock; the bandwidth of the allowed QGV point for this
 * many active planes (MB/s, the caller derates it); and the surfaces in
 * the order of their plane numbers.
 */
struct i915_xd_planes_input {
	const struct i915_xd_platform *platform;
	struct i915_xd_wm_pipe wm;
	uint32_t pixel_khz;
	uint32_t htotal;
	uint32_t vblank_lines;
	unsigned frame_start_delay;
	struct i915_xd_ddb pipe_ddb;
	uint16_t cursor_blocks;
	uint32_t cdclk_khz;
	uint32_t qgv_mbps;
	unsigned count;
	struct i915_xd_planes_surface surface[I915_XD_PLANES_MAX];
};

/*
 * A plan: for each surface its pixel rate (after downscaling, kHz), its
 * data rate (kB/s), its relative data rate (the buffer's share), its
 * watermarks and its buffer range; the cursor's range; the levels kept
 * (the deepest the vertical blank and the buffer allow); the CD clock
 * each part needs (the planes, the display buffer's bandwidth, the
 * memory's read bandwidth) and their largest; the data rate of all the
 * planes (MB/s); why it was refused, and the allocation's error.
 */
struct i915_xd_planes_plan {
	unsigned count;
	unsigned wm_levels;
	uint32_t pixel_khz[I915_XD_PLANES_MAX];
	uint32_t data_kbps[I915_XD_PLANES_MAX];
	uint64_t relative_rate[I915_XD_PLANES_MAX];
	struct i915_xd_plane_wm wm[I915_XD_PLANES_MAX];
	struct i915_xd_ddb ddb[I915_XD_PLANES_MAX];
	struct i915_xd_ddb cursor_ddb;
	unsigned deepest;
	unsigned level;
	uint32_t plane_min_cdclk_khz;
	uint32_t dbuf_min_cdclk_khz;
	uint32_t bw_min_cdclk_khz;
	uint32_t min_cdclk_khz;
	uint32_t data_mbps;
	unsigned refused;
	int wm_error;
};

/* The colour spaces of an NV12 picture's input CSC (as GPU_IMAGE_NV12_BT*). */
#define I915_XD_PLANES_BT601		0U
#define I915_XD_PLANES_BT709		1U
#define I915_XD_PLANES_BT2020		2U

/*
 * An NV12 picture on a plane pair: the CbCr half's HDR plane (1 to 3) and
 * the Y half's plane (4 or 5 on display 13), whether it is in Y tiles,
 * the pitch of both halves, the Y half's GGTT address (on a page) and the
 * CbCr half's offset from it, the source rectangle (luma pixels, even),
 * where it is shown (dst), whether a pipe scaler shows it (then the CbCr
 * plane sits at the pipe's origin), its colour space and whether it is
 * full range.
 */
struct i915_xd_planes_nv12 {
	unsigned uv_plane;
	unsigned y_plane;
	int tiled;
	uint32_t pitch;
	uint32_t surf;
	uint32_t uv_offset;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	int scaled;
	unsigned colorspace;
	int full_range;
};

/*
 * The words of the pair: the two controls, the shared colour control, the
 * CbCr plane's chroma upsampler, each half's stride, position, offset and
 * surface, the shared size, and the CbCr plane's input CSC (coefficients,
 * pre-offsets, post-offsets).
 */
struct i915_xd_planes_nv12_words {
	uint32_t uv_ctl;
	uint32_t y_ctl;
	uint32_t color_ctl;
	uint32_t cus_ctl;
	uint32_t stride;
	uint32_t size;
	uint32_t uv_pos;
	uint32_t y_pos;
	uint32_t uv_offset;
	uint32_t y_offset;
	uint32_t uv_surf;
	uint32_t y_surf;
	uint32_t csc[6];
	uint32_t preoff[3];
	uint32_t postoff[3];
};

/* A pipe scaler's words: the control, the window's position and size, the vertical and horizontal phases. */
struct i915_xd_planes_scaler {
	uint32_t ctrl;
	uint32_t win_pos;
	uint32_t win_sz;
	uint32_t vphase;
	uint32_t hphase;
};

unsigned drv_i915_xd_planes_plan(const struct i915_xd_planes_input *input, struct i915_xd_planes_plan *plan);
int drv_i915_xd_planes_nv12_words(const struct i915_xd_platform *platform, const struct i915_xd_planes_nv12 *picture, struct i915_xd_planes_nv12_words *words);
uint16_t drv_i915_xd_planes_scaler_phase(unsigned sub, uint32_t scale, int cosited);
int drv_i915_xd_planes_scaler_words(unsigned plane, uint32_t src_width, uint32_t src_height, uint32_t dst_x, uint32_t dst_y, uint32_t dst_width, uint32_t dst_height, struct i915_xd_planes_scaler *scaler);
uint32_t drv_i915_xd_planes_dpt_off(struct i915_xd_io *io);
int drv_i915_xd_planes_allocate(const struct i915_xd_wm_pipe *pipe, const struct i915_xd_ddb *range, uint16_t cursor_blocks, unsigned count, struct i915_xd_plane_wm *wm, const uint64_t *rates, struct i915_xd_ddb *ddb, struct i915_xd_ddb *cursor_ddb, unsigned *level);
uint32_t drv_i915_xd_planes_dbuf_cdclk(const struct i915_xd_platform *platform, unsigned count, const struct i915_xd_ddb *ddb, const uint32_t *data_kbps);
void drv_i915_xd_planes_write(struct i915_xd_io *io, const struct i915_xd_platform *platform, unsigned pipe, const struct i915_xd_planes_input *input, const struct i915_xd_planes_plan *plan);
const char *drv_i915_xd_planes_refusal_name(unsigned refused);

#endif /* DRIVERS_GPU_I915_DISPLAY_XD_PLANES_H */
