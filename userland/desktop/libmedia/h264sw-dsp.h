/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the sample operations of the software H.264 decoder that
 * may have more than one implementation: the C code is the reference,
 * and a faster one gives the same samples for every input the table's
 * contract takes.
 *
 * The decoder chooses a table once and keeps it in the picture, so there
 * is no global state.  The callers of the table's entries are the C code
 * around them (h264sw-interp.c, h264sw-weight.c, h264sw-deblock.c): it
 * clamps the reference positions outside the picture, checks the ranges of
 * the factors, handles a destination that is also a source and derives the
 * edges of the deblocking filter, and hands an entry only what the
 * contract below allows.
 *
 * The contract of every entry:
 *
 *   - The destination (out, dst) does not overlap any input; an edge entry
 *     filters in place, and the two planes of a chroma edge do not overlap.
 *   - A luma block is 4, 8 or 16 samples wide and 4, 8 or 16 high; a
 *     chroma block 2, 4 or 8 wide and high.  A weighted or averaged
 *     block, luma or chroma, is 2, 4, 8 or 16 wide and high.  Blocks of
 *     other sizes go through the C code around the table.
 *   - The reference samples of luma_inside: two samples before the block
 *     and three after it, in both directions, are inside the plane.  Those
 *     of chroma_inside: one sample to the right of the block and one below
 *     it are inside the plane (the C code reads them only when a fraction
 *     is not zero).  An entry reads no sample the C code does not read
 *     from its own block and those margins.
 *   - The weights and offsets of single and bipred are within -1024 to
 *     1024 (weight_fits_fast of h264sw-weight.c); log_wd is 0 to 7, and
 *     bipred takes a larger factors->log_wd as 7.
 *   - The levels of residual4x4 and residual8x8 are in scan order, every
 *     value of the scale table is within -65535 to 65535, qp is 0 to 51,
 *     and a NULL coeffs means a block with only its DC (residual4x4 only).
 *   - An edge entry takes an edge at least one of whose lines can change
 *     (every field of the edge is filled); normal and strong are 1 exactly
 *     when a line has that mode.  q0 is the first q0 sample, and the
 *     samples of every line of the edge are inside the plane: p3 to q3 for
 *     luma_edge_across, p2 to q2 (p3 to q3 when strong) for
 *     luma_edge_down, p1 to q1 of both planes for the chroma entries.  An
 *     entry reads no other sample, and changes p2 to q2 of a luma edge and
 *     p0 and q0 of a chroma edge only.
 *
 * residual4x4 and residual8x8 are NULL in every table so far: no code uses
 * them yet.
 */

#ifndef LIBMEDIA_H264SW_DSP_H
#define LIBMEDIA_H264SW_DSP_H

#include "h264sw.h"
#include "h264sw-weight.h"

/* The mode of a line of an edge: left alone (bS 0), the filter of bS 1 to 3 (8.7.2.3), the filter of bS 4 (8.7.2.4). */
#define H264SW_DSP_LINE_OFF 0
#define H264SW_DSP_LINE_NORMAL 1
#define H264SW_DSP_LINE_STRONG 2

/*
 * What a luma edge filter needs of one edge: the thresholds, and for each
 * of the 16 lines along the edge its mode and its tC0.  active is 0 when
 * no line of the edge can change; normal is 1 when a line has bS 1 to 3
 * and strong is 1 when a line has bS 4; alpha and beta are those of
 * Table 8-16; mode[line] is H264SW_DSP_LINE_*; tc0[line] is tC0 of
 * Table 8-17 (0 for the other modes).  It lives for one edge.
 */
struct h264sw_dsp_edge {
	int active;
	int normal;
	int strong;
	uint8_t alpha;
	uint8_t beta;
	uint8_t mode[16];
	uint8_t tc0[16];
};

/*
 * The 16 lines of the chroma edges of Cb and Cr that one chroma filter
 * takes (lines 0 to 7 Cb's, 8 to 15 Cr's): the mode, tC0 and thresholds of
 * each line, which differ between the components, and whether a line uses
 * the normal filter (normal) or the strong one (strong).  It lives for one
 * edge.
 */
struct h264sw_dsp_chroma_edge {
	int normal;
	int strong;
	uint8_t mode[16];
	uint8_t tc0[16];
	uint8_t alpha[16];
	uint8_t beta[16];
};

/*
 * One implementation of the sample operations.  An instance is a constant
 * that every decoder shares; see the top of this file for the contract of
 * the entries.
 *
 * luma_inside: the prediction of a luma block at the position xFracL * 4 +
 *   yFracL (Table 8-12); src is the sample G of the block's upper-left
 *   position.
 * chroma_inside: the prediction of a chroma block with the four bilinear
 *   weights of 8-270 (A, B, C, D, which add up to 64); src is the sample A
 *   of the block's upper-left position.
 * average: ( p0 + p1 + 1 ) >> 1 of two predictions (8-273).
 * single: one prediction weighted (8-274, 8-275).
 * bipred: two predictions weighted and combined (8-276).
 * residual4x4, residual8x8: the residual of a block added to the samples at
 *   dst (8.5.12, 8.5.13); dc replaces the first level when dc_present.
 * luma_edge_across, luma_edge_down: the filter of a vertical edge (the
 *   samples left and right of it) and of a horizontal edge of a luma plane,
 *   16 lines from q0.
 * chroma_edge_across, chroma_edge_down: the same for the Cb and Cr edges,
 *   8 lines of each.
 */
struct h264sw_dsp {
	void (*luma_inside)(const uint8_t *src, size_t src_stride, unsigned position, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
	void (*chroma_inside)(const uint8_t *src, size_t src_stride, const int *weight, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
	void (*average)(const uint8_t *p0, const uint8_t *p1, size_t p_stride, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
	void (*single)(const uint8_t *source, size_t source_stride, int weight, int offset, unsigned log_wd, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
	void (*bipred)(const struct h264sw_weight_factors *factors, const uint8_t *p0, const uint8_t *p1, size_t p_stride, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
	void (*residual4x4)(const int16_t *coeffs, int dc_present, int32_t dc, const int32_t *scale, int qp, uint8_t *dst, size_t stride);
	void (*residual8x8)(const int16_t *coeffs, const int32_t *scale, int qp, uint8_t *dst, size_t stride);
	void (*luma_edge_across)(uint8_t *q0, size_t stride, const struct h264sw_dsp_edge *edge);
	void (*luma_edge_down)(uint8_t *q0, size_t stride, const struct h264sw_dsp_edge *edge);
	void (*chroma_edge_across)(uint8_t *cb, uint8_t *cr, size_t cb_stride, size_t cr_stride, const struct h264sw_dsp_chroma_edge *edge);
	void (*chroma_edge_down)(uint8_t *cb, uint8_t *cr, size_t cb_stride, size_t cr_stride, const struct h264sw_dsp_chroma_edge *edge);
};

/* Gives the table of the C code, the reference the others agree with. */
const struct h264sw_dsp *h264sw_dsp_c(void);

/* Gives the fastest table this build has; it is the C table where there is no other. */
const struct h264sw_dsp *h264sw_dsp_best(void);

#endif
