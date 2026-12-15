/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The plan of the universal planes of the panel's pipe on display 20
 * (planes.c): which plane scans which surface, each plane's watermarks,
 * each plane's part of the pipe's share of the display buffer, and the
 * pipe scaler a scaled picture takes.  Pure arithmetic: nothing here reads
 * or writes a register, sleeps or allocates, so the host checks it.
 *
 * A pipe on display 20 has five universal planes, numbered 1 to 5, and a
 * cursor.  They stack by their number, plane 1 lowest, the cursor on top.
 * Planes 1 to 3 have a chroma upsampler and scan the CbCr half of an NV12
 * picture; planes 4 and 5 scan the Y half of one (the "Y planes").  An
 * NV12 picture is shown by a pair: its CbCr half on a plane of 1 to 3
 * (the plane the picture's position, scaler and colour belong to) and its
 * Y half on plane 4, linked to it.
 *
 * Three arrangements of the pipe's planes exist:
 *
 *   NONE   the desktop alone on plane 1 (as the firmware left the pipe).
 *   UNDER  the picture under the desktop: its CbCr half on plane 1, its Y
 *          half on plane 4, the desktop on plane 2 above it, blended with
 *          its premultiplied alpha (a transparent hole shows the picture).
 *   OVER   the picture over the desktop: the desktop on plane 1, opaque,
 *          the picture's CbCr half on plane 2 and its Y half on plane 4.
 *
 * A surface of a plan is one plane's scan: the desktop (32-bit RGB), the
 * CbCr half of a picture (two bytes a sample, half the picture's width and
 * height), or its Y half (one byte a sample).
 *
 * The plan follows Linux's for display 20 (the source is cited at each
 * function); its numbers are those of the display buffer's 512-byte blocks,
 * the pipe's lines and the memory latencies in microseconds.  The cursor's
 * part of the display buffer is fixed by cursor.c and is outside every
 * range the plan splits.  The CD clock is checked only as far as one plane's
 * pixel rate goes (the overlay's commit gives the clock running at the
 * commit); the memory bandwidth (the QGV points) is not checked.
 *
 * Conventions of every function here: a pointer argument is never NULL
 * (a NULL is the caller's bug, not an error); EINVAL is a request outside
 * the ranges this file documents, ENOSPC a request inside them that the
 * pipe cannot carry; products are formed in 64 bits and every division
 * rounds as the comment says; on error the output is zeroed unless the
 * comment says otherwise.  Inputs are the driver's own (the overlay checks
 * a session's rectangles before it asks), but the functions still never
 * read or write outside their arguments, whatever the values, and always
 * end.
 */

#ifndef DRIVERS_GPU_XE_DISPLAY_PLANES_H
#define DRIVERS_GPU_XE_DISPLAY_PLANES_H

#include <stdint.h>

#include "cursor.h"

/*
 * The universal planes of a pipe (numbered 1 to XE_PLANES_PIPE_PLANES), the
 * last plane with a chroma upsampler, the first Y plane, and the scalers.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_display_device.c
 * (intel_display_device_info_runtime_init(): four sprites and two scalers a
 * pipe on display 13 and later) and skl_universal_plane.c
 * (icl_hdr_plane_mask(): planes 1 to 3; icl_nv12_y_plane_mask(): planes 4
 * and 5 on display 13 and later).
 */
#define XE_PLANES_PIPE_PLANES		5U
#define XE_PLANES_HDR_LAST		3U
#define XE_PLANES_Y_FIRST		4U
#define XE_PLANES_SCALERS		2U

/* The most surfaces one plan holds: the desktop and the two halves of a picture. */
#define XE_PLANES_MAX			3U

/* The arrangements of the pipe's planes (the head of the file). */
#define XE_PLANES_NONE			0U
#define XE_PLANES_UNDER			1U
#define XE_PLANES_OVER			2U

/* What a surface of a plan is. */
#define XE_PLANES_DESKTOP		0U
#define XE_PLANES_CHROMA		1U
#define XE_PLANES_LUMA			2U

/*
 * How a surface lies in memory: linear rows, Tile4, or either of the two
 * from one frame to the next (the desktop, which a present flips to a
 * linear copy or a Tile4 frame where it lies; its watermarks are then the
 * larger of the two, field by field).
 */
#define XE_PLANES_LINEAR		0U
#define XE_PLANES_TILE4			1U
#define XE_PLANES_EITHER		2U

/*
 * The display buffer's block in bytes, and the rows a Tile4 surface is
 * fetched in at once without rotation.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_wm_params():
 * dbuf_block_size 512, y_min_scanlines 4 without rotation, no doubling on
 * display 20).
 */
#define XE_PLANES_BLOCK_BYTES		512U
#define XE_PLANES_Y_MIN_SCANLINES	4U

/*
 * The most lines a watermark level holds, and the min_ddb of a level no
 * part can hold.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_wm_max_lines(): 255 on
 * display 13 and later; U16_MAX for a rejected level).
 */
#define XE_PLANES_MAX_LINES		255U
#define XE_PLANES_TOO_BIG		0xffffU

/*
 * The transition watermark's fixed parts on display 11 and later: the
 * fewest blocks and the configurable amount.
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c
 * (skl_compute_transition_wm(): trans_min 4, trans_amount 10).
 */
#define XE_PLANES_TRANS_MIN		4U
#define XE_PLANES_TRANS_AMOUNT		10U

/*
 * An NV12 picture's limits on a plane of display 20, in luma pixels: the
 * narrowest and the lowest source, the widest source, the highest. The
 * source's offset and size are even (the CbCr half has half of each).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_universal_plane.c
 * (icl_plane_min_width(): 20 for NV12; icl_hdr_plane_max_width(): 4096 for
 * a semi-planar format; icl_plane_max_height(): 4320) and skl_scaler.c
 * (skl_scaler_min_src_size(): 16 by 16 for a semi-planar format, taken as
 * the lowest source whether scaled or not).
 */
#define XE_PLANES_NV12_MIN_WIDTH	20U
#define XE_PLANES_NV12_MIN_HEIGHT	16U
#define XE_PLANES_NV12_MAX_WIDTH	4096U
#define XE_PLANES_MAX_HEIGHT		4320U

/*
 * A pipe scaler's limits on display 20: the source at most 4096 by 8192,
 * the destination at least 8 by 8 and at most 8192 by 8192, and the scale
 * (source over destination, 16.16) at most just under 3.0 across and, on
 * the first scaler only, down; the second scaler does not shrink a picture
 * vertically (at most 1.0).
 *
 * Values referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_scaler_max_src_size()
 * and skl_scaler_max_dst_size() for display 14 and later,
 * skl_scaler_min_dst_size(), calculate_max_scale() for display 14 and
 * later).
 */
#define XE_PLANES_SCALER_MAX_SRC_WIDTH	4096U
#define XE_PLANES_SCALER_MAX_SRC_HEIGHT	8192U
#define XE_PLANES_SCALER_MIN_DST	8U
#define XE_PLANES_SCALER_MAX_DST	8192U
#define XE_PLANES_SCALE_MAX		0x2ffffU
#define XE_PLANES_SCALE_ONE		0x10000U

/* No scaler (struct xe_plane_arrangement.scaler). */
#define XE_PLANES_NO_SCALER		(-1)

/*
 * The pipe a plan is made for, as the native display knows it.
 *
 * wm: the memory latencies of the levels (0 turns a level and those above
 * it off), the SAGV block time (0: none), the pipe's pixel rate in kHz and
 * its line total, as cursor.h defines them; width and height: the pipe's
 * source extent in pixels (what the desktop fills); ddb_start and ddb_end:
 * the blocks [ddb_start, ddb_end) the universal planes share, the pipe's
 * share of the display buffer less the cursor's fixed part; scalers_free:
 * bit i set when scaler i is off and the plan may take it; cdclk_khz: the
 * highest CD clock the plan may count on (drv_xe_native_cdclk_ceiling(): the
 * table's highest while the clock can be raised, else the one running; 0: not
 * checked); ipc: nonzero when isochronous priority control is on, so the
 * transition watermarks are computed (zero leaves them off).
 *
 * Owned by the caller, read only.
 */
struct xe_planes_pipe {
	struct xe_wm_pipe wm;
	uint32_t width;
	uint32_t height;
	uint32_t ddb_start;
	uint32_t ddb_end;
	unsigned scalers_free;
	uint32_t cdclk_khz;
	int ipc;
};

/*
 * One surface a plane scans: what it is (XE_PLANES_DESKTOP, _CHROMA,
 * _LUMA), the plane (1 to XE_PLANES_PIPE_PLANES; 0 before the plan gives
 * one), the source's size in the surface's own samples (for the CbCr half,
 * half the picture's, rounded down), the size it covers on the pipe in
 * pixels, the bytes of a sample (4, 2 or 1), how it lies
 * (XE_PLANES_LINEAR, _TILE4, or _EITHER for the desktop alone), and the
 * source size the scale of its rates is taken from (rate_src_width and
 * rate_src_height: the picture's luma source for the CbCr half, so both
 * halves of a picture cost what the picture costs, as Linux's do; 0 for
 * either: the surface's own source size).
 *
 * A value: copied, never shared.
 */
struct xe_planes_surface {
	unsigned role;
	unsigned plane;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_width;
	uint32_t dst_height;
	unsigned cpp;
	unsigned layout;
	uint32_t rate_src_width;
	uint32_t rate_src_height;
};

/*
 * One plane's watermarks: its levels 0 to XE_WM_LEVELS - 1, its transition
 * level, its SAGV level (level 0 at the SAGV block time) and that level's
 * transition, in cursor.h's struct xe_wm_level (enable, blocks, lines,
 * min_ddb; min_ddb XE_PLANES_TOO_BIG for a level no part holds).
 *
 * A value: copied, never shared.
 */
struct xe_planes_wm {
	struct xe_wm_level level[XE_WM_LEVELS];
	struct xe_wm_level trans;
	struct xe_wm_level sagv;
	struct xe_wm_level sagv_trans;
};

/*
 * The picture a plan places, in luma pixels: whether it is shown (zero
 * asks for the arrangement NONE, every other field unused), whether it
 * goes under the desktop (zero: over), how it lies (XE_PLANES_LINEAR or
 * XE_PLANES_TILE4), the source rectangle in the picture, and the
 * destination rectangle on the pipe.
 *
 * Owned by the caller, read only.
 */
struct xe_planes_video {
	int shown;
	int below;
	unsigned layout;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t dst_width;
	uint32_t dst_height;
};

/*
 * A plan of the pipe's planes, as drv_xe_planes_plan() makes it.
 *
 * kind: XE_PLANES_NONE, _UNDER or _OVER; desktop_plane, chroma_plane and
 * luma_plane: the planes of the desktop and the picture's halves (0: none);
 * scaler: the scaler bound to the chroma plane (0 or 1), or
 * XE_PLANES_NO_SCALER when the picture is shown at its own size; count:
 * the surfaces used, in the order of their plane numbers; for each, the
 * surface, its watermarks (levels the part cannot hold turned off), its
 * relative data rate and its part [ddb_start, ddb_end) of the display
 * buffer; level: the highest watermark level every plane's part holds;
 * min_cdclk_khz: the lowest CD clock the surfaces need at two pixels a clock,
 * the largest half pixel rate (drv_xe_planes_pixel_rate() halved, rounded up)
 * of them (the desktop's included), filled whether or not the pipe gives a
 * clock.  Entries from count on are zero.
 *
 * Owned by the caller; a value.
 */
struct xe_plane_arrangement {
	unsigned kind;
	unsigned desktop_plane;
	unsigned chroma_plane;
	unsigned luma_plane;
	int scaler;
	unsigned count;
	struct xe_planes_surface surface[XE_PLANES_MAX];
	struct xe_planes_wm wm[XE_PLANES_MAX];
	uint64_t data_rate[XE_PLANES_MAX];
	uint32_t ddb_start[XE_PLANES_MAX];
	uint32_t ddb_end[XE_PLANES_MAX];
	unsigned level;
	uint32_t min_cdclk_khz;
};

/*
 * Plans the pipe's planes for the desktop and, when video->shown, one NV12
 * picture.
 *
 * Input: pipe (the pipe's facts), desktop_layout (how the desktop lies:
 * XE_PLANES_LINEAR, _TILE4 or _EITHER), video (the picture, or shown 0 for
 * the desktop alone).  Output: *arrangement, zeroed first, then filled as
 * struct xe_plane_arrangement says.
 *
 * The steps:
 *  1. The surfaces.  The desktop: src and dst the pipe's width and height,
 *     cpp 4, desktop_layout.  With a picture: the CbCr half (src
 *     src_width / 2 by src_height / 2, cpp 2) and the Y half (src
 *     src_width by src_height, cpp 1), both with the picture's dst size and
 *     layout and with the picture's src_width by src_height as the source
 *     size their rates' scale is taken from (rate_src_*).
 *  2. The planes: NONE puts the desktop on plane 1; UNDER the CbCr half on
 *     1, the desktop on 2, the Y half on XE_PLANES_Y_FIRST; OVER the desktop
 *     on 1, the CbCr half on 2, the Y half on XE_PLANES_Y_FIRST.
 *  3. The scaler: drv_xe_planes_scaler_pick() for the picture.
 *  4. The CD clock: min_cdclk_khz is the largest of the surfaces'
 *     drv_xe_planes_pixel_rate() halved and rounded up; when
 *     pipe->cdclk_khz is not 0, each surface's drv_xe_planes_pixel_rate()
 *     must be at most twice it (two pixels a clock).
 *  5. The watermarks: drv_xe_planes_wm() of each surface.
 *  6. The display buffer: drv_xe_planes_ddb() over the surfaces in the
 *     order of their plane numbers.
 *
 * Preconditions: none beyond valid pointers.
 *
 * Returns 0 with the plan, or (with *arrangement zeroed):
 *   EINVAL  desktop_layout or video->layout is not one of the above, the
 *           pipe has a zero width, height, pixel rate or line total, or
 *           ddb_end is not above ddb_start; a picture whose source is not
 *           inside XE_PLANES_NV12_* (width, height, an even x, y, width
 *           and height), whose destination is empty or not wholly inside
 *           the pipe (computed in 64 bits), or whose scaling
 *           drv_xe_planes_scaler_pick() refuses as EINVAL;
 *   ENOSPC  the picture needs a scaler and none of the free ones takes it,
 *           a surface's pixel rate is above twice the CD clock, or the
 *           display buffer cannot hold level 0 of every surface
 *           (drv_xe_planes_ddb()).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_build_pipe_wm(),
 * icl_build_plane_wm(): the Y plane's watermarks from the picture's first
 * colour plane, the CbCr plane's from its second; skl_crtc_allocate_plane_ddb())
 * and skl_universal_plane.c (icl_plane_min_cdclk(): two pixels a clock).
 */
int
drv_xe_planes_plan(
	const struct xe_planes_pipe *pipe,
	unsigned desktop_layout,
	const struct xe_planes_video *video,
	struct xe_plane_arrangement *arrangement);

/*
 * Computes one surface's watermarks on the pipe.
 *
 * Input: pipe (only pipe->wm and pipe->ipc are read), surface (cpp 1, 2 or
 * 4; layout XE_PLANES_LINEAR, _TILE4 or _EITHER; src_width the width the
 * plane fetches).  Output: *wm, zeroed first.
 *
 * For one layout: the parameters as Linux's for display 20 (block 512,
 * bytes per line src_width * cpp; linear: blocks per line
 * ceil(bytes / 512) + 1; Tile4: ceil(bytes * 4 / 512) + 1 over
 * XE_PLANES_Y_MIN_SCANLINES, in 16.16, and the Tile4 minimum 4 times that;
 * the line time in microseconds rounded up), the plane's pixel rate
 * drv_xe_planes_pixel_rate(); then for each level L whose latency
 * pipe->wm.latency_us[L] is not 0 the level as skl_compute_plane_wm()
 * makes it (method 1 and method 2, Tile4 taking the larger of method 2 and
 * the Tile4 minimum, blocks rounded up plus one and at least a line's
 * blocks, lines rounded up, min_ddb as display 11 and later make it,
 * min_ddb = max(min_ddb, blocks) + 1, a level of more than
 * XE_PLANES_MAX_LINES lines rejected), stopping at the first latency of 0
 * (that level and those above are left off with min_ddb
 * XE_PLANES_TOO_BIG); the transition level from level 0 when pipe->ipc
 * (skl_compute_transition_wm(), display 11 and later); the SAGV level at
 * the latency sagv_block_us + latency_us[0] when the block time is not 0
 * (tgl_compute_sagv_wm()), and its transition from it when pipe->ipc.
 * For XE_PLANES_EITHER: both layouts, then field by field the larger
 * blocks, lines and min_ddb, enabled only where both are.
 *
 * Returns 0, or EINVAL (with *wm zeroed) for a cpp other than 1, 2 or 4, a
 * layout outside the three, a src_width of 0, or a pipe with a zero pixel
 * rate or line total.  Arithmetic in 64 bits; nothing overflows for
 * latencies up to 65535, rates up to 4294967295 kHz and widths up to
 * 65535.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_watermark.c (skl_compute_wm_params(),
 * skl_wm_method1(), skl_wm_method2(), intel_get_linetime_us(),
 * skl_compute_plane_wm(), skl_compute_transition_wm(),
 * tgl_compute_sagv_wm(), skl_wm_latency() with no adjustment on display
 * 20).
 */
int
drv_xe_planes_wm(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_surface *surface,
	struct xe_planes_wm *wm);

/*
 * Splits the planes' range of the display buffer between the surfaces.
 *
 * Input: pipe (ddb_start, ddb_end), count (1 to XE_PLANES_MAX) surfaces in
 * the order of their plane numbers with their watermarks wm[] (as
 * drv_xe_planes_wm() made them) and relative data rates rate[]
 * (drv_xe_planes_data_rate()).  Output: start[i], end[i] (end excluded) of
 * each surface's part, *level the level kept, and wm[] with the levels,
 * transition and SAGV levels the parts cannot hold turned off (the whole
 * struct xe_wm_level zeroed).
 *
 * The steps, as Linux's for display 11 and later with the cursor's part
 * outside the range:
 *  1. size = ddb_end - ddb_start.
 *  2. The level: from XE_WM_LEVELS - 1 down to 0, the first where the sum
 *     of every surface's level min_ddb (a disabled level's XE_PLANES_TOO_BIG
 *     counts as too big) is at most size; size -= that sum.  None: ENOSPC.
 *  3. The extra: with the rates' total T (0: no extra, size = 0), each
 *     surface in turn takes extra = min(size, ceil(size * rate / T)) of
 *     what is left (size -= extra; T -= rate), and its part is level
 *     min_ddb + extra blocks from where the last part ended (the first from
 *     ddb_start); a part of 0 blocks is start = end = 0.
 *  4. Every level above the kept one whose min_ddb is more than the part
 *     is turned off; a turned-off level above 0 keeps the blocks and lines
 *     of the level below it with enable 0 (Linux's copy for the disabled
 *     levels).  The transition, SAGV and SAGV transition levels whose
 *     min_ddb is more than the part are zeroed.
 *
 * Returns 0, or (start, end and *level zeroed, wm[] unchanged): EINVAL for
 * a count of 0 or more than XE_PLANES_MAX or ddb_end not above ddb_start;
 * ENOSPC when no level fits.  Sums in 64 bits.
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
	unsigned *level);

/*
 * Reports a surface's pixel rate in kHz on a pipe of the given pixel
 * rate: the pipe's rate times the area of the surface's rate source (its
 * rate_src_* size, or its own source when either is 0) over the area it is
 * shown at, each side of the destination taken as at most the rate
 * source's (a picture shown larger costs no more than at its size),
 * rounded up; 0 for an empty source, rate source or destination.  In 64
 * bits; a result above 0xffffffff is reported as 0xffffffff.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_plane.c (intel_adjusted_rate(),
 * intel_plane_pixel_rate()).
 */
uint32_t
drv_xe_planes_pixel_rate(
	uint32_t pipe_pixel_rate_khz,
	const struct xe_planes_surface *surface);

/*
 * Reports a surface's relative data rate, its share of the leftover
 * display buffer: src_width * src_height * cpp (the surface's own source),
 * adjusted as drv_xe_planes_pixel_rate() adjusts a rate (times the rate
 * source's area over the destination's, each destination side at most the
 * rate source's, rounded up); 0 for an empty source, rate source or
 * destination.  In 64 bits; a result above the largest 64-bit value is
 * reported as the largest.
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/intel_plane.c
 * (intel_plane_relative_data_rate(): the CbCr half at half the width and
 * height) and skl_watermark.c (skl_plane_relative_data_rate()).
 */
uint64_t
drv_xe_planes_data_rate(
	const struct xe_planes_surface *surface);

/*
 * Picks the pipe scaler that shows the picture at its destination size.
 *
 * Input: pipe (scalers_free), video (shown; the source and destination
 * sizes).  Output: *scaler, XE_PLANES_NO_SCALER when the source and
 * destination sizes are equal (the plane shows it unscaled; the chroma
 * upsampler of planes 1 to 3 needs no scaler), else the lowest free scaler
 * that takes the scale.
 *
 * A scale is taken when the source is at most XE_PLANES_SCALER_MAX_SRC_*,
 * the destination at least XE_PLANES_SCALER_MIN_DST and at most
 * XE_PLANES_SCALER_MAX_DST on each side, and the horizontal scale
 * (src_width << 16) / dst_width and the vertical one, rounded down, are at
 * most XE_PLANES_SCALE_MAX, the vertical at most XE_PLANES_SCALE_ONE on
 * scaler 1.
 *
 * Returns 0 with *scaler, or (*scaler XE_PLANES_NO_SCALER): EINVAL for a
 * video not shown, a source or destination outside the limits or a scale
 * above XE_PLANES_SCALE_MAX (no scaler can show it); ENOSPC when a scaler
 * could show it but none that can is free (the second alone cannot shrink
 * it vertically, or both are taken).
 *
 * Procedure referenced: Linux 6.18.67
 * drivers/gpu/drm/i915/display/skl_scaler.c (skl_update_scaler(),
 * calculate_max_scale(), intel_atomic_setup_scaler(): the normal mode on a
 * plane with a chroma upsampler).
 */
int
drv_xe_planes_scaler_pick(
	const struct xe_planes_pipe *pipe,
	const struct xe_planes_video *video,
	int *scaler);

#endif /* DRIVERS_GPU_XE_DISPLAY_PLANES_H */
