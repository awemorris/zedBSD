/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AArch64 NEON code of the deblocking filter (8.7.2) of the software
 * H.264 decoder: the four edge entries of the table of sample operations.
 *
 * Every function gives the samples of the C code (h264sw-deblock.c).  The
 * 16 lines of an edge are filtered side by side, lane n being line n (for
 * the chroma edges lines 0 to 7 are Cb's and 8 to 15 Cr's).  The filters
 * of bS 1 to 3 and of bS 4 are both made where the edge has such lines, and
 * each line takes its own result through a mask.  A horizontal edge is
 * read straight from the rows of the plane; the lines of a vertical edge
 * are read as columns, turned into rows of 16 samples, and turned back.
 */

#include "h264sw-dsp-neon.h"

#ifdef H264SW_DSP_NEON

#include "userland/desktop/portable.h"

#include <arm_neon.h>
#include <string.h>

/* The lines of a luma edge: the samples p3 to q3 of each of the 16 lines, lane n being line n.  It lives for one edge. */
struct neon_luma_lines {
	uint8x16_t p3;
	uint8x16_t p2;
	uint8x16_t p1;
	uint8x16_t p0;
	uint8x16_t q0;
	uint8x16_t q1;
	uint8x16_t q2;
	uint8x16_t q3;
};

/* The new samples the filter of bS 4 gives to one side of an edge, nearest the edge first.  It lives for one edge. */
struct neon_side {
	uint8x16_t s0;
	uint8x16_t s1;
	uint8x16_t s2;
};

/* Forward declarations of the static functions. */
static PORTABLE_ALWAYS_INLINE int neon_any(uint8x16_t mask);
static PORTABLE_ALWAYS_INLINE uint8x16_t neon_lines_on(uint8x16_t p1, uint8x16_t p0, uint8x16_t q0, uint8x16_t q1, uint8x16_t mode, uint8x16_t alpha, uint8x16_t beta);
static PORTABLE_ALWAYS_INLINE void neon_normal_half(uint8x8_t p1, uint8x8_t p0, uint8x8_t q0, uint8x8_t q1, uint8x8_t tc, uint8x8_t *new_p0, uint8x8_t *new_q0);
static PORTABLE_ALWAYS_INLINE void neon_normal_pair(uint8x16_t p1, uint8x16_t p0, uint8x16_t q0, uint8x16_t q1, uint8x16_t tc, uint8x16_t *new_p0, uint8x16_t *new_q0);
static PORTABLE_ALWAYS_INLINE uint8x8_t neon_second_half(uint8x8_t s2, uint8x8_t s1, uint8x8_t average, uint8x8_t tc0);
static PORTABLE_ALWAYS_INLINE uint8x16_t neon_second(uint8x16_t s2, uint8x16_t s1, uint8x16_t average, uint8x16_t tc0);
static PORTABLE_ALWAYS_INLINE uint8x8_t neon_three_tap(uint8x8_t s1, uint8x8_t s0, uint8x8_t o1);
static PORTABLE_ALWAYS_INLINE void neon_wide_half(uint8x8_t s3, uint8x8_t s2, uint8x8_t s1, uint8x8_t s0, uint8x8_t o0, uint8x8_t o1, uint8x8_t *wide0, uint8x8_t *wide1, uint8x8_t *wide2);
static PORTABLE_ALWAYS_INLINE void neon_strong_side(uint8x16_t s3, uint8x16_t s2, uint8x16_t s1, uint8x16_t s0, uint8x16_t o0, uint8x16_t o1, uint8x16_t wide, struct neon_side *side);
static PORTABLE_ALWAYS_INLINE void neon_luma_filter(struct neon_luma_lines *lines, const struct h264sw_dsp_edge *edge, uint8x16_t on);
static PORTABLE_ALWAYS_INLINE void neon_chroma_filter(uint8x16_t p1, uint8x16_t *p0, uint8x16_t *q0, uint8x16_t q1, const struct h264sw_dsp_chroma_edge *edge, uint8x16_t on);
static PORTABLE_ALWAYS_INLINE void neon_transpose(uint8x8_t *eight);
static PORTABLE_ALWAYS_INLINE uint8x16_t neon_load_four_rows(const uint8_t *source, size_t stride);

/*
 * Filters the 16 lines of a vertical luma edge with NEON, as the table's
 * luma_edge_across entry.
 */
void
h264sw_neon_luma_edge_across(
	uint8_t *q0,
	size_t stride,
	const struct h264sw_dsp_edge *edge)
{
	struct neon_luma_lines lines;
	uint8x8_t first[8];
	uint8x8_t second[8];
	uint8x16_t on;
	uint8_t samples[8];
	unsigned line;
	int any;

	/* Reads the samples p3 to q3 of the 16 rows, eight rows to a set. */
	for (line = 0;
	     line < 8U;
	     line++) {
		first[line] = vld1_u8(q0 + (size_t)line * stride - 4);
		second[line] = vld1_u8(q0 + (size_t)(8U + line) * stride - 4);
	}

	/* Turns the rows into columns, so that each vector holds one of p3 to q3 of all 16 lines. */
	neon_transpose(first);
	neon_transpose(second);
	lines.p3 = vcombine_u8(first[0], second[0]);
	lines.p2 = vcombine_u8(first[1], second[1]);
	lines.p1 = vcombine_u8(first[2], second[2]);
	lines.p0 = vcombine_u8(first[3], second[3]);
	lines.q0 = vcombine_u8(first[4], second[4]);
	lines.q1 = vcombine_u8(first[5], second[5]);
	lines.q2 = vcombine_u8(first[6], second[6]);
	lines.q3 = vcombine_u8(first[7], second[7]);

	/* Leaves the edge alone when no line is let through. */
	on = neon_lines_on(lines.p1, lines.p0, lines.q0, lines.q1, vld1q_u8(edge->mode), vdupq_n_u8(edge->alpha), vdupq_n_u8(edge->beta));
	any = neon_any(on);
	if (any == 0)
		return;

	/* Filters the 16 lines. */
	neon_luma_filter(&lines, edge, on);

	/* Turns the columns back into rows. */
	first[0] = vget_low_u8(lines.p3);
	first[1] = vget_low_u8(lines.p2);
	first[2] = vget_low_u8(lines.p1);
	first[3] = vget_low_u8(lines.p0);
	first[4] = vget_low_u8(lines.q0);
	first[5] = vget_low_u8(lines.q1);
	first[6] = vget_low_u8(lines.q2);
	first[7] = vget_low_u8(lines.q3);
	second[0] = vget_high_u8(lines.p3);
	second[1] = vget_high_u8(lines.p2);
	second[2] = vget_high_u8(lines.p1);
	second[3] = vget_high_u8(lines.p0);
	second[4] = vget_high_u8(lines.q0);
	second[5] = vget_high_u8(lines.q1);
	second[6] = vget_high_u8(lines.q2);
	second[7] = vget_high_u8(lines.q3);
	neon_transpose(first);
	neon_transpose(second);

	/* Writes back the samples p2 to q2, the only ones the filter may change. */
	for (line = 0;
	     line < 8U;
	     line++) {
		vst1_u8(samples, first[line]);
		memcpy(q0 + (size_t)line * stride - 3, samples + 1, 6);
		vst1_u8(samples, second[line]);
		memcpy(q0 + (size_t)(8U + line) * stride - 3, samples + 1, 6);
	}
}

/*
 * Filters the 16 columns of a horizontal luma edge with NEON, as the table's
 * luma_edge_down entry.
 */
void
h264sw_neon_luma_edge_down(
	uint8_t *q0,
	size_t stride,
	const struct h264sw_dsp_edge *edge)
{
	struct neon_luma_lines lines;
	uint8x16_t on;
	int any;

	/* Reads the four rows that decide whether a column is filtered. */
	lines.p1 = vld1q_u8(q0 - 2U * stride);
	lines.p0 = vld1q_u8(q0 - stride);
	lines.q0 = vld1q_u8(q0);
	lines.q1 = vld1q_u8(q0 + stride);

	/* Leaves the edge alone when no column is let through. */
	on = neon_lines_on(lines.p1, lines.p0, lines.q0, lines.q1, vld1q_u8(edge->mode), vdupq_n_u8(edge->alpha), vdupq_n_u8(edge->beta));
	any = neon_any(on);
	if (any == 0)
		return;

	/* Reads the next row of each side; the fourth only matters to bS 4. */
	lines.p2 = vld1q_u8(q0 - 3U * stride);
	lines.q2 = vld1q_u8(q0 + 2U * stride);
	lines.p3 = lines.p2;
	lines.q3 = lines.q2;
	if (edge->strong != 0) {
		lines.p3 = vld1q_u8(q0 - 4U * stride);
		lines.q3 = vld1q_u8(q0 + 3U * stride);
	}

	/* Filters the 16 columns. */
	neon_luma_filter(&lines, edge, on);

	/* Writes back the rows p2 to q2, the only ones the filter may change. */
	vst1q_u8(q0 - 3U * stride, lines.p2);
	vst1q_u8(q0 - 2U * stride, lines.p1);
	vst1q_u8(q0 - stride, lines.p0);
	vst1q_u8(q0, lines.q0);
	vst1q_u8(q0 + stride, lines.q1);
	vst1q_u8(q0 + 2U * stride, lines.q2);
}

/*
 * Filters the 8 lines of the vertical chroma edges of Cb and Cr with NEON,
 * as the table's chroma_edge_across entry.
 */
void
h264sw_neon_chroma_edge_across(
	uint8_t *cb,
	uint8_t *cr,
	size_t cb_stride,
	size_t cr_stride,
	const struct h264sw_dsp_chroma_edge *edge)
{
	uint8x16x2_t cb_parts;
	uint8x16x2_t cr_parts;
	uint8x16x2_t outer;
	uint8x16x2_t inner;
	uint8x16x2_t pairs;
	uint8x16_t first;
	uint8x16_t second;
	uint8x16_t third;
	uint8x16_t fourth;
	uint8x16_t p1;
	uint8x16_t p0;
	uint8x16_t q0;
	uint8x16_t q1;
	uint8x16_t on;
	uint8_t samples[32];
	unsigned line;
	int any;

	/* Reads the samples p1 to q1 of the 8 rows of each component, four rows to a vector. */
	first = neon_load_four_rows(cb - 2, cb_stride);
	second = neon_load_four_rows(cb + 4U * cb_stride - 2, cb_stride);
	third = neon_load_four_rows(cr - 2, cr_stride);
	fourth = neon_load_four_rows(cr + 4U * cr_stride - 2, cr_stride);

	/* Separates the four columns in two steps, giving vectors of one column of all 16 lines. */
	cb_parts = vuzpq_u8(first, second);
	cr_parts = vuzpq_u8(third, fourth);
	outer = vuzpq_u8(cb_parts.val[0], cr_parts.val[0]);
	inner = vuzpq_u8(cb_parts.val[1], cr_parts.val[1]);
	p1 = outer.val[0];
	q0 = outer.val[1];
	p0 = inner.val[0];
	q1 = inner.val[1];

	/* Leaves the edges alone when no line is let through. */
	on = neon_lines_on(p1, p0, q0, q1, vld1q_u8(edge->mode), vld1q_u8(edge->alpha), vld1q_u8(edge->beta));
	any = neon_any(on);
	if (any == 0)
		return;

	/* Filters the 16 lines. */
	neon_chroma_filter(p1, &p0, &q0, q1, edge, on);

	/* Pairs the p0 and q0 of each line, the two samples a row gets back. */
	pairs = vzipq_u8(p0, q0);
	vst1q_u8(samples, pairs.val[0]);
	vst1q_u8(samples + 16, pairs.val[1]);

	/* Writes them into the rows of each component. */
	for (line = 0;
	     line < 8U;
	     line++) {
		memcpy(cb + (size_t)line * cb_stride - 1, samples + 2U * line, 2);
		memcpy(cr + (size_t)line * cr_stride - 1, samples + 16U + 2U * line, 2);
	}
}

/*
 * Filters the 8 columns of the horizontal chroma edges of Cb and Cr with
 * NEON, as the table's chroma_edge_down entry.
 */
void
h264sw_neon_chroma_edge_down(
	uint8_t *cb,
	uint8_t *cr,
	size_t cb_stride,
	size_t cr_stride,
	const struct h264sw_dsp_chroma_edge *edge)
{
	uint8x16_t p1;
	uint8x16_t p0;
	uint8x16_t q0;
	uint8x16_t q1;
	uint8x16_t on;
	int any;

	/* Reads the four rows of each component, Cb's columns in the low half and Cr's in the high one. */
	p1 = vcombine_u8(vld1_u8(cb - 2U * cb_stride), vld1_u8(cr - 2U * cr_stride));
	p0 = vcombine_u8(vld1_u8(cb - cb_stride), vld1_u8(cr - cr_stride));
	q0 = vcombine_u8(vld1_u8(cb), vld1_u8(cr));
	q1 = vcombine_u8(vld1_u8(cb + cb_stride), vld1_u8(cr + cr_stride));

	/* Leaves the edges alone when no column is let through. */
	on = neon_lines_on(p1, p0, q0, q1, vld1q_u8(edge->mode), vld1q_u8(edge->alpha), vld1q_u8(edge->beta));
	any = neon_any(on);
	if (any == 0)
		return;

	/* Filters the 16 columns. */
	neon_chroma_filter(p1, &p0, &q0, q1, edge, on);

	/* Writes back the rows p0 and q0, the only ones the filter may change. */
	vst1_u8(cb - cb_stride, vget_low_u8(p0));
	vst1_u8(cr - cr_stride, vget_high_u8(p0));
	vst1_u8(cb, vget_low_u8(q0));
	vst1_u8(cr, vget_high_u8(q0));
}

/* Tells whether any lane of a mask is set. */
static PORTABLE_ALWAYS_INLINE int
neon_any(
	uint8x16_t mask)
{
	uint8_t largest;

	/* The largest lane is 0 only when every lane is. */
	largest = vmaxvq_u8(mask);
	if (largest != 0U)
		return 1;

	/* Succeeded: no lane is set. */
	return 0;
}

/* Masks the lines that are filtered: bS not 0, and the step across the edge and the slopes beside it below the thresholds (8-460). */
static PORTABLE_ALWAYS_INLINE uint8x16_t
neon_lines_on(
	uint8x16_t p1,
	uint8x16_t p0,
	uint8x16_t q0,
	uint8x16_t q1,
	uint8x16_t mode,
	uint8x16_t alpha,
	uint8x16_t beta)
{
	uint8x16_t on;

	/* A line of bS 0 is off; the mode is not 0 for the others. */
	on = vtstq_u8(mode, mode);

	/* The step across the edge is below alpha. */
	on = vandq_u8(on, vcltq_u8(vabdq_u8(p0, q0), alpha));

	/* The slope on the p side is below beta. */
	on = vandq_u8(on, vcltq_u8(vabdq_u8(p1, p0), beta));

	/* The slope on the q side is below beta. */
	on = vandq_u8(on, vcltq_u8(vabdq_u8(q1, q0), beta));

	/* Succeeded: the mask of the lines. */
	return on;
}

/* Moves p0 and q0 of eight lines toward each other by the step's eighth clipped to tC (8-467 to 8-469). */
static PORTABLE_ALWAYS_INLINE void
neon_normal_half(
	uint8x8_t p1,
	uint8x8_t p0,
	uint8x8_t q0,
	uint8x8_t q1,
	uint8x8_t tc,
	uint8x8_t *new_p0,
	uint8x8_t *new_q0)
{
	int16x8_t delta;
	int16x8_t limit;

	/* Takes (q0 - p0) * 4 + (p1 - q1); the unsigned differences wrap to the signed values. */
	delta = vshlq_n_s16(vreinterpretq_s16_u16(vsubl_u8(q0, p0)), 2);
	delta = vaddq_s16(delta, vreinterpretq_s16_u16(vsubl_u8(p1, q1)));

	/* Adds 4 and shifts right by 3, then clips to -tC..tC. */
	delta = vrshrq_n_s16(delta, 3);
	limit = vreinterpretq_s16_u16(vmovl_u8(tc));
	delta = vminq_s16(delta, limit);
	delta = vmaxq_s16(delta, vnegq_s16(limit));

	/* Applies the change to the two samples, clamped to a byte. */
	*new_p0 = vqmovun_s16(vaddq_s16(vreinterpretq_s16_u16(vmovl_u8(p0)), delta));
	*new_q0 = vqmovun_s16(vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(q0)), delta));
}

/* Gives the new p0 and q0 of the normal filter for 16 lines. */
static PORTABLE_ALWAYS_INLINE void
neon_normal_pair(
	uint8x16_t p1,
	uint8x16_t p0,
	uint8x16_t q0,
	uint8x16_t q1,
	uint8x16_t tc,
	uint8x16_t *new_p0,
	uint8x16_t *new_q0)
{
	uint8x8_t low_p0;
	uint8x8_t low_q0;
	uint8x8_t high_p0;
	uint8x8_t high_q0;

	/* Works out the two halves of the lines. */
	neon_normal_half(vget_low_u8(p1), vget_low_u8(p0), vget_low_u8(q0), vget_low_u8(q1), vget_low_u8(tc), &low_p0, &low_q0);
	neon_normal_half(vget_high_u8(p1), vget_high_u8(p0), vget_high_u8(q0), vget_high_u8(q1), vget_high_u8(tc), &high_p0, &high_q0);

	/* Joins them. */
	*new_p0 = vcombine_u8(low_p0, high_p0);
	*new_q0 = vcombine_u8(low_q0, high_q0);
}

/* Moves the second sample of a flat side of eight lines by at most tC0 (8-470 to 8-473). */
static PORTABLE_ALWAYS_INLINE uint8x8_t
neon_second_half(
	uint8x8_t s2,
	uint8x8_t s1,
	uint8x8_t average,
	uint8x8_t tc0)
{
	int16x8_t delta;
	int16x8_t limit;

	/* Takes (s2 + average - 2 * s1) >> 1, the average being that of p0 and q0 rounded up. */
	delta = vreinterpretq_s16_u16(vaddl_u8(s2, average));
	delta = vsubq_s16(delta, vreinterpretq_s16_u16(vshll_n_u8(s1, 1)));
	delta = vshrq_n_s16(delta, 1);

	/* Clips the change to -tC0..tC0. */
	limit = vreinterpretq_s16_u16(vmovl_u8(tc0));
	delta = vminq_s16(delta, limit);
	delta = vmaxq_s16(delta, vnegq_s16(limit));

	/* Succeeded: the moved sample, clamped to a byte. */
	return vqmovun_s16(vaddq_s16(vreinterpretq_s16_u16(vmovl_u8(s1)), delta));
}

/* Gives the new second sample of one side for 16 lines. */
static PORTABLE_ALWAYS_INLINE uint8x16_t
neon_second(
	uint8x16_t s2,
	uint8x16_t s1,
	uint8x16_t average,
	uint8x16_t tc0)
{
	uint8x8_t low;
	uint8x8_t high;

	/* Works out the two halves of the lines. */
	low = neon_second_half(vget_low_u8(s2), vget_low_u8(s1), vget_low_u8(average), vget_low_u8(tc0));
	high = neon_second_half(vget_high_u8(s2), vget_high_u8(s1), vget_high_u8(average), vget_high_u8(tc0));

	/* Succeeded: the two halves joined. */
	return vcombine_u8(low, high);
}

/* Averages (2 * s1 + s0 + o1 + 2) >> 2 for eight lines (8-480, 8-482, 8-487, 8-489). */
static PORTABLE_ALWAYS_INLINE uint8x8_t
neon_three_tap(
	uint8x8_t s1,
	uint8x8_t s0,
	uint8x8_t o1)
{
	uint16x8_t sum;

	/* Adds the weighted samples. */
	sum = vaddq_u16(vshll_n_u8(s1, 1), vaddl_u8(s0, o1));

	/* Succeeded: the rounded quarter of the sum. */
	return vrshrn_n_u16(sum, 2);
}

/*
 * Gives the three new samples of a wide side of eight lines (8-477 to 8-479,
 * 8-484 to 8-486): s0 to s3 are the side's samples nearest the edge first,
 * o0 and o1 the other side's first two.
 */
static PORTABLE_ALWAYS_INLINE void
neon_wide_half(
	uint8x8_t s3,
	uint8x8_t s2,
	uint8x8_t s1,
	uint8x8_t s0,
	uint8x8_t o0,
	uint8x8_t o1,
	uint8x8_t *wide0,
	uint8x8_t *wide1,
	uint8x8_t *wide2)
{
	uint16x8_t three;
	uint16x8_t sum;

	/* Takes s1 + s0 + o0, which all three filters use. */
	three = vaddw_u8(vaddl_u8(s1, s0), o0);

	/* The first sample: (s2 + 2 s1 + 2 s0 + 2 o0 + o1 + 4) >> 3. */
	sum = vaddq_u16(vshlq_n_u16(three, 1), vaddl_u8(s2, o1));
	*wide0 = vrshrn_n_u16(sum, 3);

	/* The second sample: (s2 + s1 + s0 + o0 + 2) >> 2. */
	sum = vaddw_u8(three, s2);
	*wide1 = vrshrn_n_u16(sum, 2);

	/* The third sample: (2 s3 + 3 s2 + s1 + s0 + o0 + 4) >> 3. */
	sum = vaddq_u16(vshlq_n_u16(vaddl_u8(s3, s2), 1), vaddw_u8(three, s2));
	*wide2 = vrshrn_n_u16(sum, 3);
}

/*
 * Gives the new samples of one side of the strong filter for 16 lines: the
 * three of the wide filter on the lines of the mask wide, else only the
 * first sample, from its three-tap average, and the other two as they are.
 */
static PORTABLE_ALWAYS_INLINE void
neon_strong_side(
	uint8x16_t s3,
	uint8x16_t s2,
	uint8x16_t s1,
	uint8x16_t s0,
	uint8x16_t o0,
	uint8x16_t o1,
	uint8x16_t wide,
	struct neon_side *side)
{
	uint8x8_t low0;
	uint8x8_t low1;
	uint8x8_t low2;
	uint8x8_t high0;
	uint8x8_t high1;
	uint8x8_t high2;
	uint8x16_t narrow;

	/* Works out the wide filter of the two halves of the lines. */
	neon_wide_half(vget_low_u8(s3), vget_low_u8(s2), vget_low_u8(s1), vget_low_u8(s0), vget_low_u8(o0), vget_low_u8(o1), &low0, &low1, &low2);
	neon_wide_half(vget_high_u8(s3), vget_high_u8(s2), vget_high_u8(s1), vget_high_u8(s0), vget_high_u8(o0), vget_high_u8(o1), &high0, &high1, &high2);

	/* Works out the three-tap average of the lines that are not wide. */
	narrow = vcombine_u8(neon_three_tap(vget_low_u8(s1), vget_low_u8(s0), vget_low_u8(o1)), neon_three_tap(vget_high_u8(s1), vget_high_u8(s0), vget_high_u8(o1)));

	/* Takes each line's samples. */
	side->s0 = vbslq_u8(wide, vcombine_u8(low0, high0), narrow);
	side->s1 = vbslq_u8(wide, vcombine_u8(low1, high1), s1);
	side->s2 = vbslq_u8(wide, vcombine_u8(low2, high2), s2);
}

/* Filters 16 luma lines in place, those of the mask on; the others keep their samples. */
static PORTABLE_ALWAYS_INLINE void
neon_luma_filter(
	struct neon_luma_lines *lines,
	const struct h264sw_dsp_edge *edge,
	uint8x16_t on)
{
	struct neon_side p_side;
	struct neon_side q_side;
	uint8x16_t mode;
	uint8x16_t beta;
	uint8x16_t flat_p;
	uint8x16_t flat_q;
	uint8x16_t normal;
	uint8x16_t strong;
	uint8x16_t small_gap;
	uint8x16_t tc0;
	uint8x16_t tc;
	uint8x16_t average;
	uint8x16_t new_p0;
	uint8x16_t new_q0;
	uint8x16_t new_p1;
	uint8x16_t new_q1;

	/* Finds how flat each side is next to the edge (8-463, 8-464). */
	mode = vld1q_u8(edge->mode);
	beta = vdupq_n_u8(edge->beta);
	flat_p = vcltq_u8(vabdq_u8(lines->p2, lines->p0), beta);
	flat_q = vcltq_u8(vabdq_u8(lines->q2, lines->q0), beta);

	/* Filters the lines with bS 1 to 3 (8.7.2.3), when there are any. */
	if (edge->normal != 0) {
		/* tC is tC0 and one for each flat side (8-465): a mask is -1, so taking it away adds one. */
		normal = vandq_u8(on, vceqq_u8(mode, vdupq_n_u8(H264SW_DSP_LINE_NORMAL)));
		tc0 = vld1q_u8(edge->tc0);
		tc = vsubq_u8(vsubq_u8(tc0, flat_p), flat_q);

		/* Works out the new samples from those the lines had. */
		neon_normal_pair(lines->p1, lines->p0, lines->q0, lines->q1, tc, &new_p0, &new_q0);
		average = vrhaddq_u8(lines->p0, lines->q0);
		new_p1 = neon_second(lines->p2, lines->p1, average, tc0);
		new_q1 = neon_second(lines->q2, lines->q1, average, tc0);

		/* Takes them on the lines of the normal filter; p1 and q1 change on a flat side only. */
		lines->p0 = vbslq_u8(normal, new_p0, lines->p0);
		lines->q0 = vbslq_u8(normal, new_q0, lines->q0);
		lines->p1 = vbslq_u8(vandq_u8(normal, flat_p), new_p1, lines->p1);
		lines->q1 = vbslq_u8(vandq_u8(normal, flat_q), new_q1, lines->q1);
	}

	/* Filters the lines with bS 4 (8.7.2.4), when there are any; their samples are still as they were. */
	if (edge->strong != 0) {
		/* The wide filter takes a flat side of a small step (8-476, 8-483). */
		strong = vandq_u8(on, vceqq_u8(mode, vdupq_n_u8(H264SW_DSP_LINE_STRONG)));
		small_gap = vcltq_u8(vabdq_u8(lines->p0, lines->q0), vdupq_n_u8((uint8_t)((edge->alpha >> 2) + 2)));

		/* Works out both sides from the samples the lines had. */
		neon_strong_side(lines->p3, lines->p2, lines->p1, lines->p0, lines->q0, lines->q1, vandq_u8(small_gap, flat_p), &p_side);
		neon_strong_side(lines->q3, lines->q2, lines->q1, lines->q0, lines->p0, lines->p1, vandq_u8(small_gap, flat_q), &q_side);

		/* Takes them on the lines of the strong filter. */
		lines->p0 = vbslq_u8(strong, p_side.s0, lines->p0);
		lines->p1 = vbslq_u8(strong, p_side.s1, lines->p1);
		lines->p2 = vbslq_u8(strong, p_side.s2, lines->p2);
		lines->q0 = vbslq_u8(strong, q_side.s0, lines->q0);
		lines->q1 = vbslq_u8(strong, q_side.s1, lines->q1);
		lines->q2 = vbslq_u8(strong, q_side.s2, lines->q2);
	}
}

/* Filters p0 and q0 of 16 chroma lines in place, those of the mask on; the others keep their samples. */
static PORTABLE_ALWAYS_INLINE void
neon_chroma_filter(
	uint8x16_t p1,
	uint8x16_t *p0,
	uint8x16_t *q0,
	uint8x16_t q1,
	const struct h264sw_dsp_chroma_edge *edge,
	uint8x16_t on)
{
	uint8x16_t mode;
	uint8x16_t normal;
	uint8x16_t strong;
	uint8x16_t tc;
	uint8x16_t new_p0;
	uint8x16_t new_q0;

	/* Reads which filter each line takes. */
	mode = vld1q_u8(edge->mode);

	/* Filters the lines with bS 1 to 3, when there are any: tC is tC0 + 1 (8-466). */
	if (edge->normal != 0) {
		normal = vandq_u8(on, vceqq_u8(mode, vdupq_n_u8(H264SW_DSP_LINE_NORMAL)));
		tc = vaddq_u8(vld1q_u8(edge->tc0), vdupq_n_u8(1));
		neon_normal_pair(p1, *p0, *q0, q1, tc, &new_p0, &new_q0);
		*p0 = vbslq_u8(normal, new_p0, *p0);
		*q0 = vbslq_u8(normal, new_q0, *q0);
	}

	/* Filters the lines with bS 4, when there are any: the three-tap averages (8-480, 8-487); their samples are still as they were. */
	if (edge->strong != 0) {
		strong = vandq_u8(on, vceqq_u8(mode, vdupq_n_u8(H264SW_DSP_LINE_STRONG)));
		new_p0 = vcombine_u8(neon_three_tap(vget_low_u8(p1), vget_low_u8(*p0), vget_low_u8(q1)), neon_three_tap(vget_high_u8(p1), vget_high_u8(*p0), vget_high_u8(q1)));
		new_q0 = vcombine_u8(neon_three_tap(vget_low_u8(q1), vget_low_u8(*q0), vget_low_u8(p1)), neon_three_tap(vget_high_u8(q1), vget_high_u8(*q0), vget_high_u8(p1)));
		*p0 = vbslq_u8(strong, new_p0, *p0);
		*q0 = vbslq_u8(strong, new_q0, *q0);
	}
}

/*
 * Transposes eight rows of eight samples in place: row n becomes column n.
 * Doing it twice gives the rows back.
 */
static PORTABLE_ALWAYS_INLINE void
neon_transpose(
	uint8x8_t *eight)
{
	uint8x8x2_t pair01;
	uint8x8x2_t pair23;
	uint8x8x2_t pair45;
	uint8x8x2_t pair67;
	uint16x4x2_t even_low;
	uint16x4x2_t odd_low;
	uint16x4x2_t even_high;
	uint16x4x2_t odd_high;
	uint32x2x2_t column04;
	uint32x2x2_t column15;
	uint32x2x2_t column26;
	uint32x2x2_t column37;

	/* Interleaves the samples of neighbouring rows. */
	pair01 = vtrn_u8(eight[0], eight[1]);
	pair23 = vtrn_u8(eight[2], eight[3]);
	pair45 = vtrn_u8(eight[4], eight[5]);
	pair67 = vtrn_u8(eight[6], eight[7]);

	/* Interleaves the pairs of samples of the first four rows and of the last four. */
	even_low = vtrn_u16(vreinterpret_u16_u8(pair01.val[0]), vreinterpret_u16_u8(pair23.val[0]));
	odd_low = vtrn_u16(vreinterpret_u16_u8(pair01.val[1]), vreinterpret_u16_u8(pair23.val[1]));
	even_high = vtrn_u16(vreinterpret_u16_u8(pair45.val[0]), vreinterpret_u16_u8(pair67.val[0]));
	odd_high = vtrn_u16(vreinterpret_u16_u8(pair45.val[1]), vreinterpret_u16_u8(pair67.val[1]));

	/* Joins the halves of four samples of the first and the last four rows: each is a column. */
	column04 = vtrn_u32(vreinterpret_u32_u16(even_low.val[0]), vreinterpret_u32_u16(even_high.val[0]));
	column15 = vtrn_u32(vreinterpret_u32_u16(odd_low.val[0]), vreinterpret_u32_u16(odd_high.val[0]));
	column26 = vtrn_u32(vreinterpret_u32_u16(even_low.val[1]), vreinterpret_u32_u16(even_high.val[1]));
	column37 = vtrn_u32(vreinterpret_u32_u16(odd_low.val[1]), vreinterpret_u32_u16(odd_high.val[1]));

	/* Puts the columns in order. */
	eight[0] = vreinterpret_u8_u32(column04.val[0]);
	eight[1] = vreinterpret_u8_u32(column15.val[0]);
	eight[2] = vreinterpret_u8_u32(column26.val[0]);
	eight[3] = vreinterpret_u8_u32(column37.val[0]);
	eight[4] = vreinterpret_u8_u32(column04.val[1]);
	eight[5] = vreinterpret_u8_u32(column15.val[1]);
	eight[6] = vreinterpret_u8_u32(column26.val[1]);
	eight[7] = vreinterpret_u8_u32(column37.val[1]);
}

/* Reads four bytes from each of four rows into one vector, row by row. */
static PORTABLE_ALWAYS_INLINE uint8x16_t
neon_load_four_rows(
	const uint8_t *source,
	size_t stride)
{
	uint32x4_t rows;
	uint32_t word;

	/* Copies each row's four bytes into a lane; memcpy reads them at any alignment. */
	rows = vdupq_n_u32(0);
	memcpy(&word, source, 4);
	rows = vsetq_lane_u32(word, rows, 0);
	memcpy(&word, source + stride, 4);
	rows = vsetq_lane_u32(word, rows, 1);
	memcpy(&word, source + 2U * stride, 4);
	rows = vsetq_lane_u32(word, rows, 2);
	memcpy(&word, source + 3U * stride, 4);
	rows = vsetq_lane_u32(word, rows, 3);

	/* Succeeded: the 16 bytes, the first row's first. */
	return vreinterpretq_u8_u32(rows);
}

#endif
