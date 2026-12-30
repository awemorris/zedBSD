/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AArch64 NEON code of the colour conversion and of the bilinear
 * interpolation of the CPU scaler of video pictures (picture.c), and of the
 * interleaving of the decoded chroma into a picture (h264sw-backend.c).
 *
 * Each gives exactly the bytes of the C code.  The conversion multiplies by
 * the 16.16 factors of struct media_picture_factors instead of reading the
 * tables; the rounding and saturation of the final shift are those of the C
 * code.  The interpolation works on the difference of the two pixels,
 * a + ((b - a) * f + 32768) / 65536 with the division rounded down, which is
 * the C code's (a * (65536 - f) + b * f + 32768) / 65536.
 */

#include "picture-neon.h"

#ifdef MEDIA_PICTURE_NEON

#include "userland/desktop/portable.h"

#include <arm_neon.h>
#include <stddef.h>

/* The pixels of one step of the conversion and of one step of the interpolation, and the pairs of one step of the interleave. */
#define NEON_CONVERT_STEP 8U
#define NEON_BLEND_STEP 4U
#define NEON_INTERLEAVE_STEP 16U

static PORTABLE_ALWAYS_INLINE int32x4_t neon_contribution(int32x4_t sample, int32x4_t bias, int32_t whole, int32_t fraction);
static PORTABLE_ALWAYS_INLINE int32x4_t neon_bias(int32x4_t sample);
static PORTABLE_ALWAYS_INLINE uint8x8_t neon_channel(int32x4_t low, int32x4_t high);
static PORTABLE_ALWAYS_INLINE uint32x4_t neon_gather(const uint32_t *row, const unsigned *indices, unsigned side);
static PORTABLE_ALWAYS_INLINE int16x8_t neon_toward(int16x8_t from, int16x8_t to, int32_t first_fraction, int32_t second_fraction);

/*
 * Converts the leading groups of eight pixels of one NV12 row into opaque
 * canvas pixels and returns how many pixels it converted.
 */
uint32_t
media_picture_neon_convert_row(
	const struct media_picture_factors *factors,
	const uint8_t *luma,
	const uint8_t *chroma,
	uint32_t width,
	uint32_t *pixels)
{
	uint8x8_t luma_offset;
	uint8x8_t chroma_offset;
	uint8x8_t luma_bytes;
	uint8x8_t pair_bytes;
	uint8x8x2_t split;
	int16x8_t luma_wide;
	int32x4_t luma_low;
	int32x4_t luma_high;
	int32x4_t blue_difference;
	int32x4_t red_difference;
	int32x4_t blue_bias;
	int32x4_t red_bias;
	int32x4_t red_part;
	int32x4_t green_part;
	int32x4_t blue_part;
	int32x4x2_t red_twice;
	int32x4x2_t green_twice;
	int32x4x2_t blue_twice;
	uint8x8x4_t output;
	uint32_t x;

	/* The zero points of the samples, and the opaque alpha of every pixel. */
	luma_offset = vdup_n_u8((uint8_t)factors->luma_offset);
	chroma_offset = vdup_n_u8(128U);
	output.val[3] = vdup_n_u8(255U);

	/* Each step converts eight luma samples and the four chroma pairs they share. */
	for (x = 0U; x + NEON_CONVERT_STEP <= width; x += NEON_CONVERT_STEP) {
		/* The samples, less their zero points, as 32-bit differences. */
		luma_bytes = vld1_u8(luma + x);
		pair_bytes = vld1_u8(chroma + x);
		split = vuzp_u8(pair_bytes, pair_bytes);
		luma_wide = vreinterpretq_s16_u16(vsubl_u8(luma_bytes, luma_offset));
		luma_low = vmovl_s16(vget_low_s16(luma_wide));
		luma_high = vmovl_s16(vget_high_s16(luma_wide));
		blue_difference = vmovl_s16(vget_low_s16(vreinterpretq_s16_u16(vsubl_u8(split.val[0], chroma_offset))));
		red_difference = vmovl_s16(vget_low_s16(vreinterpretq_s16_u16(vsubl_u8(split.val[1], chroma_offset))));

		/* The luma contribution of each pixel. */
		luma_low = neon_contribution(luma_low, neon_bias(luma_low), factors->whole[0], factors->fraction[0]);
		luma_high = neon_contribution(luma_high, neon_bias(luma_high), factors->whole[0], factors->fraction[0]);

		/* The chroma contributions of each pair; green's two are subtracted together. */
		blue_bias = neon_bias(blue_difference);
		red_bias = neon_bias(red_difference);
		red_part = neon_contribution(red_difference, red_bias, factors->whole[1], factors->fraction[1]);
		green_part = vaddq_s32(neon_contribution(blue_difference, blue_bias, factors->whole[2], factors->fraction[2]),
				       neon_contribution(red_difference, red_bias, factors->whole[3], factors->fraction[3]));
		blue_part = neon_contribution(blue_difference, blue_bias, factors->whole[4], factors->fraction[4]);

		/* Each pair's contribution for both of its pixels. */
		red_twice = vzipq_s32(red_part, red_part);
		green_twice = vzipq_s32(green_part, green_part);
		blue_twice = vzipq_s32(blue_part, blue_part);

		/* The rounded and saturated channels, stored as blue, green, red and alpha bytes. */
		output.val[0] = neon_channel(vaddq_s32(luma_low, blue_twice.val[0]), vaddq_s32(luma_high, blue_twice.val[1]));
		output.val[1] = neon_channel(vsubq_s32(luma_low, green_twice.val[0]), vsubq_s32(luma_high, green_twice.val[1]));
		output.val[2] = neon_channel(vaddq_s32(luma_low, red_twice.val[0]), vaddq_s32(luma_high, red_twice.val[1]));
		vst4_u8((uint8_t *)(pixels + x), output);
	}

	/* Succeeded: the leading pixels are converted. */
	return x;
}

/*
 * Interpolates the leading groups of four destination pixels of a scaled row
 * from two converted rows and returns how many pixels it made.
 */
uint32_t
media_picture_neon_blend_row(
	const uint32_t *top_row,
	const uint32_t *bottom_row,
	const unsigned *indices,
	const unsigned *fractions,
	unsigned fraction,
	uint32_t width,
	uint32_t *pixels)
{
	uint8x16_t left;
	uint8x16_t right;
	int16x8_t top_first;
	int16x8_t top_second;
	int16x8_t bottom_first;
	int16x8_t bottom_second;
	uint8x16_t output;
	uint32x4_t alpha;
	uint32_t x;

	/* The canvas pixels are opaque. */
	alpha = vdupq_n_u32(0xff000000U);

	/* Each step makes four pixels, each from two columns of both rows. */
	for (x = 0U; x + NEON_BLEND_STEP <= width; x += NEON_BLEND_STEP) {
		/* The top row's columns, interpolated horizontally. */
		left = vreinterpretq_u8_u32(neon_gather(top_row, indices + x * 2U, 0U));
		right = vreinterpretq_u8_u32(neon_gather(top_row, indices + x * 2U, 1U));
		top_first = neon_toward(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(left))),
					vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(right))),
					(int32_t)fractions[x],
					(int32_t)fractions[x + 1U]);
		top_second = neon_toward(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(left))),
					 vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(right))),
					 (int32_t)fractions[x + 2U],
					 (int32_t)fractions[x + 3U]);

		/* The bottom row's columns, interpolated horizontally. */
		left = vreinterpretq_u8_u32(neon_gather(bottom_row, indices + x * 2U, 0U));
		right = vreinterpretq_u8_u32(neon_gather(bottom_row, indices + x * 2U, 1U));
		bottom_first = neon_toward(vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(left))),
					   vreinterpretq_s16_u16(vmovl_u8(vget_low_u8(right))),
					   (int32_t)fractions[x],
					   (int32_t)fractions[x + 1U]);
		bottom_second = neon_toward(vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(left))),
					    vreinterpretq_s16_u16(vmovl_u8(vget_high_u8(right))),
					    (int32_t)fractions[x + 2U],
					    (int32_t)fractions[x + 3U]);

		/* The two rows, interpolated vertically by the row's fraction. */
		top_first = neon_toward(top_first, bottom_first, (int32_t)fraction, (int32_t)fraction);
		top_second = neon_toward(top_second, bottom_second, (int32_t)fraction, (int32_t)fraction);

		/* The four pixels. */
		output = vcombine_u8(vqmovun_s16(top_first), vqmovun_s16(top_second));
		vst1q_u32(pixels + x, vorrq_u32(vreinterpretq_u32_u8(output), alpha));
	}

	/* Succeeded: the leading pixels are made. */
	return x;
}

/*
 * Interleaves the leading groups of sixteen Cb and Cr samples of one chroma
 * row into pairs (Cb first) and returns how many samples of each it took.
 */
uint32_t
media_picture_neon_interleave_row(
	const uint8_t *cb,
	const uint8_t *cr,
	uint32_t width,
	uint8_t *pairs)
{
	uint8x16x2_t both;
	uint32_t x;

	/* Each step stores sixteen pairs. */
	for (x = 0U; x + NEON_INTERLEAVE_STEP <= width; x += NEON_INTERLEAVE_STEP) {
		both.val[0] = vld1q_u8(cb + x);
		both.val[1] = vld1q_u8(cr + x);
		vst2q_u8(pairs + (size_t)x * 2U, both);
	}

	/* Succeeded: the leading samples are interleaved. */
	return x;
}

/* Multiplies sample differences by one factor, truncating toward zero; bias is neon_bias of the samples. */
static PORTABLE_ALWAYS_INLINE int32x4_t
neon_contribution(
	int32x4_t sample,
	int32x4_t bias,
	int32_t whole,
	int32_t fraction)
{
	int32x4_t product;

	/* The fraction's part, then the whole part. */
	product = vshrq_n_s32(vmlaq_n_s32(bias, sample, fraction), 16);
	return vmlaq_n_s32(product, sample, whole);
}

/* Gives 65535 for a negative lane and 0 otherwise, which makes a shift by 16 truncate toward zero. */
static PORTABLE_ALWAYS_INLINE int32x4_t
neon_bias(
	int32x4_t sample)
{
	uint32x4_t negative;

	/* The sign bit of each lane, spread over its low sixteen bits. */
	negative = vreinterpretq_u32_s32(vshrq_n_s32(sample, 31));
	return vreinterpretq_s32_u32(vshrq_n_u32(negative, 16));
}

/* Rounds eight 16.16 channel values to bytes, saturating below 0 and above 255. */
static PORTABLE_ALWAYS_INLINE uint8x8_t
neon_channel(
	int32x4_t low,
	int32x4_t high)
{
	uint16x8_t rounded;

	/* A rounding shift with saturation to unsigned 16 bits, then to 8. */
	rounded = vcombine_u16(vqrshrun_n_s32(low, 16), vqrshrun_n_s32(high, 16));
	return vqmovn_u16(rounded);
}

/* Loads the left (side 0) or right (side 1) source pixels of four destination pixels. */
static PORTABLE_ALWAYS_INLINE uint32x4_t
neon_gather(
	const uint32_t *row,
	const unsigned *indices,
	unsigned side)
{
	uint32x4_t gathered;

	/* One pixel to each lane. */
	gathered = vdupq_n_u32(row[indices[side]]);
	gathered = vld1q_lane_u32(row + indices[2U + side], gathered, 1);
	gathered = vld1q_lane_u32(row + indices[4U + side], gathered, 2);
	gathered = vld1q_lane_u32(row + indices[6U + side], gathered, 3);
	return gathered;
}

/*
 * Moves the four channels of two pixels from one value toward another by each
 * pixel's 16.16 fraction (0 to 65536), rounding.
 */
static PORTABLE_ALWAYS_INLINE int16x8_t
neon_toward(
	int16x8_t from,
	int16x8_t to,
	int32_t first_fraction,
	int32_t second_fraction)
{
	int16x8_t difference;
	int32x4_t first;
	int32x4_t second;
	int16x8_t step;

	/* The differences, each times its pixel's fraction. */
	difference = vsubq_s16(to, from);
	first = vmulq_n_s32(vmovl_s16(vget_low_s16(difference)), first_fraction);
	second = vmulq_n_s32(vmovl_s16(vget_high_s16(difference)), second_fraction);

	/* The rounded steps, which fit 16 bits, added to the start. */
	step = vcombine_s16(vrshrn_n_s32(first, 16), vrshrn_n_s32(second, 16));
	return vaddq_s16(from, step);
}

#endif
