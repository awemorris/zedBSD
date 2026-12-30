/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AArch64 NEON code of the scaling and the inverse transforms of the
 * residual (8.5.12, 8.5.13) and of the construction of the samples (8.5.14)
 * of the software H.264 decoder: the two residual entries of the table of
 * sample operations.
 *
 * Every function gives the samples of the C code (h264sw-transform.c).  The
 * levels are put in raster order and scaled in 32-bit lanes, four at a time.
 * The C code holds cij, dij, eij and the like to -32768..32767 as soon as
 * each is computed; the transforms here are made in 16-bit lanes, where the
 * saturating add and subtract of two 16-bit values give exactly that held
 * value.  The four values of the 8x8 transform that sum three or four terms
 * (e1, e3, e5, e7) are summed in 32 bits and narrowed with saturation, so
 * the value is held once, where the C code holds it.
 */

#include "h264sw-dsp-neon.h"

#ifdef H264SW_DSP_NEON

#include "h264sw-tables.h"
#include "userland/desktop/portable.h"

#include <arm_neon.h>
#include <string.h>

/* The bound of a product of a level and a scale value before a left shift, as transform_clamp_wide32 of h264sw-transform.c holds it. */
#define NEON_PRODUCT_LIMIT 65536

/*
 * How the levels of one block are scaled (8.5.12.1, 8.5.13.1), the same for
 * every lane: the product of level and scale value is held to low..high,
 * add is added to it and it is shifted by shift (a negative shift is a right
 * shift).  A left shift holds the product to -2^16..2^16 as the C code does
 * and adds nothing; a right shift holds nothing and adds half of the divisor
 * to round.  It lives for one block.
 */
struct neon_scaling {
	int32x4_t low;
	int32x4_t high;
	int32x4_t add;
	int32x4_t shift;
};

/*
 * The bytes of the sixteen 16-bit levels of a 4x4 block in scan order that
 * make rows 0 and 1 and rows 2 and 3 of the block in raster order: the
 * inverse of the 4x4 zig-zag scan, two bytes a level.  They are read-only
 * and live as long as the program.
 *
 * Values referenced: ITU-T H.264 (08/2021) Table 8-13 (the zig-zag row).
 */
static const uint8_t neon_rows01[16] = {
	0, 1, 2, 3, 10, 11, 12, 13,
	4, 5, 8, 9, 14, 15, 24, 25
};
static const uint8_t neon_rows23[16] = {
	6, 7, 16, 17, 22, 23, 26, 27,
	18, 19, 20, 21, 28, 29, 30, 31
};

/* Forward declarations of the static functions. */
static PORTABLE_ALWAYS_INLINE void neon_scaling_of(struct neon_scaling *scaling, int shift);
static PORTABLE_ALWAYS_INLINE int16x4_t neon_scale(int16x4_t levels, const int32_t *scale, const struct neon_scaling *scaling);
static PORTABLE_ALWAYS_INLINE void neon_transpose4(int16x4_t *four);
static PORTABLE_ALWAYS_INLINE void neon_core4(int16x4_t *four);
static PORTABLE_ALWAYS_INLINE void neon_add4(uint8_t *dst, size_t stride, int16x8_t residual);
static PORTABLE_ALWAYS_INLINE void neon_transpose8(int16x8_t *eight);
static PORTABLE_ALWAYS_INLINE int16x8_t neon_narrow(int32x4_t low, int32x4_t high);
static PORTABLE_ALWAYS_INLINE void neon_core8(int16x8_t *eight);

/*
 * Adds the residual of one 4x4 block to the samples with NEON, as the
 * table's residual4x4 entry.
 */
void
h264sw_neon_residual4x4(
	const int16_t *coeffs,
	int dc_present,
	int32_t dc,
	const int32_t *scale,
	int qp,
	uint8_t *dst,
	size_t stride)
{
	struct neon_scaling scaling;
	uint8x16x2_t bytes;
	uint8x16_t order;
	int16x8_t upper;
	int16x8_t lower;
	int16x4_t four[4];
	int16x4_t flat;
	int16_t held;
	unsigned row;

	/* A block with only its DC gives every sample the same residual, ( DC + 32 ) >> 6 (8-354), with the DC held to its range. */
	if (coeffs == NULL) {
		held = 0;
		if (dc_present != 0)
			held = vqmovns_s32(dc);
		flat = vrshr_n_s16(vdup_n_s16(held), 6);
		upper = vcombine_s16(flat, flat);
		neon_add4(dst, stride, upper);
		neon_add4(dst + 2U * stride, stride, upper);
		return;
	}

	/* Places the levels in raster order (8.5.6): each pair of rows takes its bytes from the sixteen levels. */
	bytes.val[0] = vreinterpretq_u8_s16(vld1q_s16(coeffs));
	bytes.val[1] = vreinterpretq_u8_s16(vld1q_s16(coeffs + 8));
	order = vld1q_u8(neon_rows01);
	upper = vreinterpretq_s16_u8(vqtbl2q_u8(bytes, order));
	order = vld1q_u8(neon_rows23);
	lower = vreinterpretq_s16_u8(vqtbl2q_u8(bytes, order));
	four[0] = vget_low_s16(upper);
	four[1] = vget_high_s16(upper);
	four[2] = vget_low_s16(lower);
	four[3] = vget_high_s16(lower);

	/* Scales the levels of each row (8.5.12.1). */
	neon_scaling_of(&scaling, qp / 6 - 4);
	for (row = 0; row < 4U; row++)
		four[row] = neon_scale(four[row], scale + 4U * row, &scaling);

	/* The DC of an Intra_16x16 or chroma block is already scaled and replaces d00, held to its range. */
	if (dc_present != 0)
		four[0] = vset_lane_s16(vqmovns_s32(dc), four[0], 0);

	/* Transforms the rows, then the columns, each on the transposed block so that a lane is one line (8-338 to 8-353). */
	neon_transpose4(four);
	neon_core4(four);
	neon_transpose4(four);
	neon_core4(four);

	/* Rounds the samples to the residual (8-354) and adds them to the prediction. */
	upper = vrshrq_n_s16(vcombine_s16(four[0], four[1]), 6);
	lower = vrshrq_n_s16(vcombine_s16(four[2], four[3]), 6);
	neon_add4(dst, stride, upper);
	neon_add4(dst + 2U * stride, stride, lower);
}

/*
 * Adds the residual of one 8x8 block to the samples with NEON, as the
 * table's residual8x8 entry.
 */
void
h264sw_neon_residual8x8(
	const int16_t *coeffs,
	const int32_t *scale,
	int qp,
	uint8_t *dst,
	size_t stride)
{
	struct neon_scaling scaling;
	int16_t raster[64];
	int16x8_t eight[8];
	int16x8_t levels;
	int16x8_t residual;
	int16x8_t sum;
	int16x4_t low;
	int16x4_t high;
	uint8x8_t samples;
	unsigned index;
	unsigned row;

	/* Places the levels in raster order (8.5.7). */
	for (index = 0; index < 64U; index++)
		raster[h264sw_zigzag8x8[index]] = coeffs[index];

	/* Scales the levels of each row, four at a time (8.5.13.1). */
	neon_scaling_of(&scaling, qp / 6 - 6);
	for (row = 0; row < 8U; row++) {
		levels = vld1q_s16(raster + 8U * row);
		low = neon_scale(vget_low_s16(levels), scale + 8U * row, &scaling);
		high = neon_scale(vget_high_s16(levels), scale + 8U * row + 4U, &scaling);
		eight[row] = vcombine_s16(low, high);
	}

	/* Transforms the rows, then the columns, each on the transposed block so that a lane is one line (8-358 to 8-405). */
	neon_transpose8(eight);
	neon_core8(eight);
	neon_transpose8(eight);
	neon_core8(eight);

	/* Rounds the samples to the residual (8-406), adds them to the prediction and clips each row (8.5.14). */
	for (row = 0; row < 8U; row++) {
		residual = vrshrq_n_s16(eight[row], 6);
		samples = vld1_u8(dst + (size_t)row * stride);
		sum = vaddq_s16(residual, vreinterpretq_s16_u16(vmovl_u8(samples)));
		vst1_u8(dst + (size_t)row * stride, vqmovun_s16(sum));
	}
}

/* Sets how a block whose qP / 6 is shift + 4 (4x4) or shift + 6 (8x8) is scaled. */
static PORTABLE_ALWAYS_INLINE void
neon_scaling_of(
	struct neon_scaling *scaling,
	int shift)
{
	/* A left shift holds the product first and adds nothing; a right shift rounds and holds nothing. */
	if (shift >= 0) {
		scaling->low = vdupq_n_s32(-NEON_PRODUCT_LIMIT);
		scaling->high = vdupq_n_s32(NEON_PRODUCT_LIMIT);
		scaling->add = vdupq_n_s32(0);
	} else {
		scaling->low = vdupq_n_s32(INT32_MIN);
		scaling->high = vdupq_n_s32(INT32_MAX);
		scaling->add = vdupq_n_s32((int32_t)(1 << (-shift - 1)));
	}

	/* The same shift for every lane. */
	scaling->shift = vdupq_n_s32(shift);
}

/*
 * Scales four levels by their four scale values (8-336, 8-337, 8-356, 8-357)
 * and holds each to -32768..32767.  A scale value is within -65535..65535,
 * so the product with a level fits 32 bits, and so does the rounding added
 * to it.
 */
static PORTABLE_ALWAYS_INLINE int16x4_t
neon_scale(
	int16x4_t levels,
	const int32_t *scale,
	const struct neon_scaling *scaling)
{
	int32x4_t product;

	/* Multiplies, holds, rounds and shifts. */
	product = vmulq_s32(vmovl_s16(levels), vld1q_s32(scale));
	product = vminq_s32(vmaxq_s32(product, scaling->low), scaling->high);
	product = vshlq_s32(vaddq_s32(product, scaling->add), scaling->shift);

	/* Narrows with saturation, the range of dij. */
	return vqmovn_s32(product);
}

/* Transposes the 4x4 block held in four rows of 16-bit values. */
static PORTABLE_ALWAYS_INLINE void
neon_transpose4(
	int16x4_t *four)
{
	int16x4_t even_first;
	int16x4_t odd_first;
	int16x4_t even_second;
	int16x4_t odd_second;

	/* Swaps the values of each pair of rows. */
	even_first = vtrn1_s16(four[0], four[1]);
	odd_first = vtrn2_s16(four[0], four[1]);
	even_second = vtrn1_s16(four[2], four[3]);
	odd_second = vtrn2_s16(four[2], four[3]);

	/* Swaps the pairs of values of the two halves. */
	four[0] = vreinterpret_s16_s32(vtrn1_s32(vreinterpret_s32_s16(even_first), vreinterpret_s32_s16(even_second)));
	four[1] = vreinterpret_s16_s32(vtrn1_s32(vreinterpret_s32_s16(odd_first), vreinterpret_s32_s16(odd_second)));
	four[2] = vreinterpret_s16_s32(vtrn2_s32(vreinterpret_s32_s16(even_first), vreinterpret_s32_s16(even_second)));
	four[3] = vreinterpret_s16_s32(vtrn2_s32(vreinterpret_s32_s16(odd_first), vreinterpret_s32_s16(odd_second)));
}

/*
 * Applies the one-dimensional 4x4 inverse transform to the four lines at once,
 * four[n] holding input n and then output n of every line (8-338 to 8-353).
 * Each saturating operation holds its value as the C code holds it.
 */
static PORTABLE_ALWAYS_INLINE void
neon_core4(
	int16x4_t *four)
{
	int16x4_t e0;
	int16x4_t e1;
	int16x4_t e2;
	int16x4_t e3;

	/* Computes the intermediate values (8-338 to 8-341). */
	e0 = vqadd_s16(four[0], four[2]);
	e1 = vqsub_s16(four[0], four[2]);
	e2 = vqsub_s16(vshr_n_s16(four[1], 1), four[3]);
	e3 = vqadd_s16(four[1], vshr_n_s16(four[3], 1));

	/* Computes the outputs (8-342 to 8-345). */
	four[0] = vqadd_s16(e0, e3);
	four[1] = vqadd_s16(e1, e2);
	four[2] = vqsub_s16(e1, e2);
	four[3] = vqsub_s16(e0, e3);
}

/* Adds two residual rows of four samples each to the two rows of samples at dst and clips (8.5.14). */
static PORTABLE_ALWAYS_INLINE void
neon_add4(
	uint8_t *dst,
	size_t stride,
	int16x8_t residual)
{
	int16x8_t sum;
	uint32x2_t lanes;
	uint32_t four;

	/* Reads the four samples of each row, without assuming alignment. */
	lanes = vdup_n_u32(0U);
	memcpy(&four, dst, sizeof(four));
	lanes = vset_lane_u32(four, lanes, 0);
	memcpy(&four, dst + stride, sizeof(four));
	lanes = vset_lane_u32(four, lanes, 1);

	/* Adds the residual, which with a sample fits 16 bits, and clips to 0..255. */
	sum = vaddq_s16(residual, vreinterpretq_s16_u16(vmovl_u8(vreinterpret_u8_u32(lanes))));
	lanes = vreinterpret_u32_u8(vqmovun_s16(sum));

	/* Writes the four samples of each row. */
	four = vget_lane_u32(lanes, 0);
	memcpy(dst, &four, sizeof(four));
	four = vget_lane_u32(lanes, 1);
	memcpy(dst + stride, &four, sizeof(four));
}

/* Transposes the 8x8 block held in eight rows of 16-bit values. */
static PORTABLE_ALWAYS_INLINE void
neon_transpose8(
	int16x8_t *eight)
{
	int32x4_t pairs[8];
	int64x2_t quads[8];
	unsigned row;

	/* Swaps the values of each pair of rows. */
	for (row = 0; row < 8U; row += 2U) {
		pairs[row] = vreinterpretq_s32_s16(vtrn1q_s16(eight[row], eight[row + 1U]));
		pairs[row + 1U] = vreinterpretq_s32_s16(vtrn2q_s16(eight[row], eight[row + 1U]));
	}

	/* Swaps the pairs of values of each group of four rows. */
	for (row = 0; row < 8U; row += 4U) {
		quads[row] = vreinterpretq_s64_s32(vtrn1q_s32(pairs[row], pairs[row + 2U]));
		quads[row + 1U] = vreinterpretq_s64_s32(vtrn1q_s32(pairs[row + 1U], pairs[row + 3U]));
		quads[row + 2U] = vreinterpretq_s64_s32(vtrn2q_s32(pairs[row], pairs[row + 2U]));
		quads[row + 3U] = vreinterpretq_s64_s32(vtrn2q_s32(pairs[row + 1U], pairs[row + 3U]));
	}

	/* Swaps the halves of the two groups. */
	for (row = 0; row < 4U; row++) {
		eight[row] = vreinterpretq_s16_s64(vtrn1q_s64(quads[row], quads[row + 4U]));
		eight[row + 4U] = vreinterpretq_s16_s64(vtrn2q_s64(quads[row], quads[row + 4U]));
	}
}

/* Narrows eight 32-bit sums to 16 bits with saturation, the range of the intermediate values. */
static PORTABLE_ALWAYS_INLINE int16x8_t
neon_narrow(
	int32x4_t low,
	int32x4_t high)
{
	/* The low four values, then the high four. */
	return vcombine_s16(vqmovn_s32(low), vqmovn_s32(high));
}

/*
 * Applies the one-dimensional 8x8 inverse transform to the eight lines at
 * once, eight[n] holding input n and then output n of every line (8-358 to
 * 8-405), with each value held as the C code holds it.
 */
static PORTABLE_ALWAYS_INLINE void
neon_core8(
	int16x8_t *eight)
{
	int16x8_t half1;
	int16x8_t half3;
	int16x8_t half5;
	int16x8_t half7;
	int16x8_t e[8];
	int16x8_t f[8];
	int32x4_t low;
	int32x4_t high;

	/* Halves the odd inputs, rounding toward minus infinity as the clauses' ">>" does. */
	half1 = vshrq_n_s16(eight[1], 1);
	half3 = vshrq_n_s16(eight[3], 1);
	half5 = vshrq_n_s16(eight[5], 1);
	half7 = vshrq_n_s16(eight[7], 1);

	/* Computes the values of two terms of the first set (8-358 to 8-365). */
	e[0] = vqaddq_s16(eight[0], eight[4]);
	e[2] = vqsubq_s16(eight[0], eight[4]);
	e[4] = vqsubq_s16(vshrq_n_s16(eight[2], 1), eight[6]);
	e[6] = vqaddq_s16(eight[2], vshrq_n_s16(eight[6], 1));

	/* e1 = -in3 + in5 - in7 - ( in7 >> 1 ), summed in 32 bits. */
	low = vsubl_s16(vget_low_s16(eight[5]), vget_low_s16(eight[3]));
	low = vsubw_s16(low, vget_low_s16(eight[7]));
	low = vsubw_s16(low, vget_low_s16(half7));
	high = vsubl_high_s16(eight[5], eight[3]);
	high = vsubw_high_s16(high, eight[7]);
	high = vsubw_high_s16(high, half7);
	e[1] = neon_narrow(low, high);

	/* e3 = in1 + in7 - in3 - ( in3 >> 1 ). */
	low = vaddl_s16(vget_low_s16(eight[1]), vget_low_s16(eight[7]));
	low = vsubw_s16(low, vget_low_s16(eight[3]));
	low = vsubw_s16(low, vget_low_s16(half3));
	high = vaddl_high_s16(eight[1], eight[7]);
	high = vsubw_high_s16(high, eight[3]);
	high = vsubw_high_s16(high, half3);
	e[3] = neon_narrow(low, high);

	/* e5 = -in1 + in7 + in5 + ( in5 >> 1 ). */
	low = vsubl_s16(vget_low_s16(eight[7]), vget_low_s16(eight[1]));
	low = vaddw_s16(low, vget_low_s16(eight[5]));
	low = vaddw_s16(low, vget_low_s16(half5));
	high = vsubl_high_s16(eight[7], eight[1]);
	high = vaddw_high_s16(high, eight[5]);
	high = vaddw_high_s16(high, half5);
	e[5] = neon_narrow(low, high);

	/* e7 = in3 + in5 + in1 + ( in1 >> 1 ). */
	low = vaddl_s16(vget_low_s16(eight[3]), vget_low_s16(eight[5]));
	low = vaddw_s16(low, vget_low_s16(eight[1]));
	low = vaddw_s16(low, vget_low_s16(half1));
	high = vaddl_high_s16(eight[3], eight[5]);
	high = vaddw_high_s16(high, eight[1]);
	high = vaddw_high_s16(high, half1);
	e[7] = neon_narrow(low, high);

	/* Computes the second set of intermediate values (8-366 to 8-373). */
	f[0] = vqaddq_s16(e[0], e[6]);
	f[1] = vqaddq_s16(e[1], vshrq_n_s16(e[7], 2));
	f[2] = vqaddq_s16(e[2], e[4]);
	f[3] = vqaddq_s16(e[3], vshrq_n_s16(e[5], 2));
	f[4] = vqsubq_s16(e[2], e[4]);
	f[5] = vqsubq_s16(vshrq_n_s16(e[3], 2), e[5]);
	f[6] = vqsubq_s16(e[0], e[6]);
	f[7] = vqsubq_s16(e[7], vshrq_n_s16(e[1], 2));

	/* Computes the outputs (8-374 to 8-381). */
	eight[0] = vqaddq_s16(f[0], f[7]);
	eight[1] = vqaddq_s16(f[2], f[5]);
	eight[2] = vqaddq_s16(f[4], f[3]);
	eight[3] = vqaddq_s16(f[6], f[1]);
	eight[4] = vqsubq_s16(f[6], f[1]);
	eight[5] = vqsubq_s16(f[4], f[3]);
	eight[6] = vqsubq_s16(f[2], f[5]);
	eight[7] = vqsubq_s16(f[0], f[7]);
}

#endif
