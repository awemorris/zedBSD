/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The AArch64 NEON code of the interpolation (8.4.2.2) and of the
 * weighted sample prediction (8.4.2.3) of the software H.264 decoder.
 *
 * Every function gives the samples of the C code (h264sw-interp.c,
 * h264sw-weight.c).  A block is made row by row, in chunks of eight
 * samples (one chunk of four or two for the narrow blocks); a chunk
 * reads exactly the samples the C code reads for it, so the last bytes of
 * a plane are never read past.  The six-tap filter of the half samples is
 * made in 16 bits: its value lies between -2550 and 10710.  The centre
 * sample j filters those values again, which needs 32 bits.
 */

#include "h264sw-dsp-neon.h"

#ifdef H264SW_DSP_NEON

#include "h264sw-weight.h"
#include "userland/desktop/portable.h"

#include <arm_neon.h>
#include <string.h>

/* The samples of a chunk of one row. */
#define NEON_CHUNK 8U

/* The rows of intermediate values of the centre sample: the block's rows and five more (two above, three below). */
#define NEON_RAW_ROWS 21U

/* The entries of one row of the intermediate values. */
#define NEON_RAW_STRIDE 16U

/* The largest log_wd of the syntax; bipred takes a larger one as this. */
#define NEON_MAX_LOG_WD 7U

/*
 * The modes of the centre half sample j in the blocks of the positions i, f, q and k of Table 8-12:
 * which half sample is averaged with it, or none for the position j itself.
 */
#define NEON_CENTRE_ALONE 0U
#define NEON_CENTRE_WITH_B 1U
#define NEON_CENTRE_WITH_S 2U
#define NEON_CENTRE_WITH_H 3U
#define NEON_CENTRE_WITH_M 4U

/* Forward declarations of the static functions. */
static PORTABLE_ALWAYS_INLINE uint8x8_t neon_load(const uint8_t *source, unsigned lanes);
static PORTABLE_ALWAYS_INLINE void neon_store(uint8_t *out, uint8x8_t value, unsigned lanes);
static PORTABLE_ALWAYS_INLINE int16x8_t neon_tap(const uint8_t *g, ptrdiff_t step, unsigned lanes);
static PORTABLE_ALWAYS_INLINE uint8x8_t neon_half_sample(const uint8_t *g, ptrdiff_t step, unsigned lanes);
static PORTABLE_ALWAYS_INLINE int32x4_t neon_raw_tap(int16x4_t a, int16x4_t b, int16x4_t c, int16x4_t d, int16x4_t e, int16x4_t f);
static PORTABLE_ALWAYS_INLINE uint8x8_t neon_centre_sample(const int16_t *first, unsigned lanes);
static PORTABLE_ALWAYS_INLINE void neon_block_half(const uint8_t *src, size_t src_stride, ptrdiff_t step, int average, const uint8_t *mate, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
static PORTABLE_ALWAYS_INLINE void neon_block_diagonal(const uint8_t *src, size_t src_stride, unsigned right_columns, unsigned down_rows, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
static PORTABLE_ALWAYS_INLINE void neon_block_centre(const uint8_t *src, size_t src_stride, unsigned mode, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
static PORTABLE_ALWAYS_INLINE void neon_luma_block(const uint8_t *src, size_t src_stride, unsigned position, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
static PORTABLE_ALWAYS_INLINE void neon_chroma_block(const uint8_t *src, size_t src_stride, const int *weight, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
static PORTABLE_ALWAYS_INLINE void neon_average_block(const uint8_t *p0, const uint8_t *p1, size_t p_stride, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
static PORTABLE_ALWAYS_INLINE uint8x8_t neon_clip_pair(int32x4_t low, int32x4_t high);
static PORTABLE_ALWAYS_INLINE void neon_single_block(const uint8_t *source, size_t source_stride, int weight, int offset, unsigned log_wd, unsigned width, unsigned height, uint8_t *out, size_t out_stride);
static PORTABLE_ALWAYS_INLINE void neon_bipred_block(const uint8_t *p0, const uint8_t *p1, size_t p_stride, int w0, int w1, int offset, unsigned log_wd, unsigned width, unsigned height, uint8_t *out, size_t out_stride);

/*
 * Interpolates a luma block at one fractional position (Table 8-12) with
 * NEON, as the table's luma_inside entry.
 */
void
h264sw_neon_luma_inside(
	const uint8_t *src,
	size_t src_stride,
	unsigned position,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	/* Selects the expansion for the block width, so that the chunks of a row are known to the compiler. */
	switch (width) {
	case 16U:
		neon_luma_block(src, src_stride, position, 16U, height, out, out_stride);
		break;
	case 8U:
		neon_luma_block(src, src_stride, position, 8U, height, out, out_stride);
		break;
	default:
		/* The table takes no other width than 4. */
		neon_luma_block(src, src_stride, position, 4U, height, out, out_stride);
		break;
	}
}

/*
 * Combines the four samples around each position of a chroma block (8-270)
 * with NEON, as the table's chroma_inside entry.
 */
void
h264sw_neon_chroma_inside(
	const uint8_t *src,
	size_t src_stride,
	const int *weight,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	/* Selects the expansion for the block width. */
	switch (width) {
	case 8U:
		neon_chroma_block(src, src_stride, weight, 8U, height, out, out_stride);
		break;
	case 4U:
		neon_chroma_block(src, src_stride, weight, 4U, height, out, out_stride);
		break;
	default:
		/* The table takes no other width than 2. */
		neon_chroma_block(src, src_stride, weight, 2U, height, out, out_stride);
		break;
	}
}

/*
 * Averages two predictions, ( p0 + p1 + 1 ) >> 1 (8-273), with NEON, as the
 * table's average entry.
 */
void
h264sw_neon_average(
	const uint8_t *p0,
	const uint8_t *p1,
	size_t p_stride,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	/* Selects the expansion for the block width. */
	switch (width) {
	case 16U:
		neon_average_block(p0, p1, p_stride, 16U, height, out, out_stride);
		break;
	case 8U:
		neon_average_block(p0, p1, p_stride, 8U, height, out, out_stride);
		break;
	case 4U:
		neon_average_block(p0, p1, p_stride, 4U, height, out, out_stride);
		break;
	default:
		/* The table takes no other width than 2. */
		neon_average_block(p0, p1, p_stride, 2U, height, out, out_stride);
		break;
	}
}

/*
 * Weights one prediction (8-274, 8-275) with NEON, as the table's single
 * entry.
 */
void
h264sw_neon_single(
	const uint8_t *source,
	size_t source_stride,
	int weight,
	int offset,
	unsigned log_wd,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	/* Selects the expansion for the block width. */
	switch (width) {
	case 16U:
		neon_single_block(source, source_stride, weight, offset, log_wd, 16U, height, out, out_stride);
		break;
	case 8U:
		neon_single_block(source, source_stride, weight, offset, log_wd, 8U, height, out, out_stride);
		break;
	case 4U:
		neon_single_block(source, source_stride, weight, offset, log_wd, 4U, height, out, out_stride);
		break;
	default:
		/* The table takes no other width than 2. */
		neon_single_block(source, source_stride, weight, offset, log_wd, 2U, height, out, out_stride);
		break;
	}
}

/*
 * Weights and combines two predictions (8-276) with NEON, as the table's
 * bipred entry.
 */
void
h264sw_neon_bipred(
	const struct h264sw_weight_factors *factors,
	const uint8_t *p0,
	const uint8_t *p1,
	size_t p_stride,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	unsigned log_wd;
	int offset;

	/* Keeps the shift in the range the syntax allows. */
	log_wd = factors->log_wd;
	if (log_wd > NEON_MAX_LOG_WD)
		log_wd = NEON_MAX_LOG_WD;

	/*
	 * Derives the rounded mean of the two offsets ( ( o0 + o1 + 1 ) >> 1 ).
	 * The sum is at least -255, so adding 512 keeps the shifted value
	 * positive; 256 is taken off again.
	 */
	offset = ((factors->o0 + factors->o1 + 1 + 512) >> 1) - 256;

	/* Selects the expansion for the block width. */
	switch (width) {
	case 16U:
		neon_bipred_block(p0, p1, p_stride, factors->w0, factors->w1, offset, log_wd, 16U, height, out, out_stride);
		break;
	case 8U:
		neon_bipred_block(p0, p1, p_stride, factors->w0, factors->w1, offset, log_wd, 8U, height, out, out_stride);
		break;
	case 4U:
		neon_bipred_block(p0, p1, p_stride, factors->w0, factors->w1, offset, log_wd, 4U, height, out, out_stride);
		break;
	default:
		/* The table takes no other width than 2. */
		neon_bipred_block(p0, p1, p_stride, factors->w0, factors->w1, offset, log_wd, 2U, height, out, out_stride);
		break;
	}
}

/*
 * Reads lanes samples (8, 4 or 2) into the low lanes of a vector.  The
 * other lanes hold no sample the caller uses.  A narrow read copies the
 * bytes, so the source needs no alignment.
 */
static PORTABLE_ALWAYS_INLINE uint8x8_t
neon_load(
	const uint8_t *source,
	unsigned lanes)
{
	uint32_t four;
	uint16_t two;

	/* Reads a whole chunk, or four or two bytes repeated over the vector. */
	if (lanes == NEON_CHUNK)
		return vld1_u8(source);
	if (lanes == 4U) {
		memcpy(&four, source, sizeof(four));
		return vreinterpret_u8_u32(vdup_n_u32(four));
	}

	/* Reads the two bytes of the narrowest block and repeats them the same way. */
	memcpy(&two, source, sizeof(two));

	return vreinterpret_u8_u16(vdup_n_u16(two));
}

/* Writes the low lanes (8, 4 or 2) samples of a vector. */
static PORTABLE_ALWAYS_INLINE void
neon_store(
	uint8_t *out,
	uint8x8_t value,
	unsigned lanes)
{
	uint32_t four;
	uint16_t two;

	/* Writes a whole chunk, or the first four or two bytes. */
	if (lanes == NEON_CHUNK) {
		vst1_u8(out, value);
	} else if (lanes == 4U) {
		four = vget_lane_u32(vreinterpret_u32_u8(value), 0);
		memcpy(out, &four, sizeof(four));
	} else {
		two = vget_lane_u16(vreinterpret_u16_u8(value), 0);
		memcpy(out, &two, sizeof(two));
	}
}

/*
 * Applies the six-tap filter ( 1, -5, 20, 20, -5, 1 ) of 8-241 and 8-242
 * to the samples two before g to three after it, the samples step apart,
 * for a chunk of positions.  The sum is made in unsigned 16 bits, whose
 * wrapping gives the signed result, which lies between -2550 and 10710.
 */
static PORTABLE_ALWAYS_INLINE int16x8_t
neon_tap(
	const uint8_t *g,
	ptrdiff_t step,
	unsigned lanes)
{
	uint16x8_t outer;
	uint16x8_t middle;
	uint16x8_t centre;

	/* Adds the pairs the taps weight by 1, by -5 and by 20. */
	outer = vaddl_u8(neon_load(g - 2 * step, lanes), neon_load(g + 3 * step, lanes));
	middle = vaddl_u8(neon_load(g - step, lanes), neon_load(g + 2 * step, lanes));
	centre = vaddl_u8(neon_load(g, lanes), neon_load(g + step, lanes));

	/* Weights and sums them. */
	outer = vmlaq_n_u16(outer, centre, 20);
	outer = vmlsq_n_u16(outer, middle, 5);

	return vreinterpretq_s16_u16(outer);
}

/* Makes the half samples of a chunk along a line: Clip1( ( v + 16 ) >> 5 ) of the filter (8-243, 8-244). */
static PORTABLE_ALWAYS_INLINE uint8x8_t
neon_half_sample(
	const uint8_t *g,
	ptrdiff_t step,
	unsigned lanes)
{
	int16x8_t raw;

	/* Rounds, shifts and saturates to the sample range. */
	raw = neon_tap(g, step, lanes);

	return vqrshrun_n_s16(raw, 5);
}

/* Applies the six-tap filter to four columns of intermediate values, in 32 bits (8-245). */
static PORTABLE_ALWAYS_INLINE int32x4_t
neon_raw_tap(
	int16x4_t a,
	int16x4_t b,
	int16x4_t c,
	int16x4_t d,
	int16x4_t e,
	int16x4_t f)
{
	int32x4_t sum;
	int32x4_t middle;
	int32x4_t centre;

	/* Adds the pairs and weights them by 1, -5 and 20. */
	sum = vaddl_s16(a, f);
	middle = vaddl_s16(b, e);
	centre = vaddl_s16(c, d);
	sum = vmlaq_n_s32(sum, centre, 20);
	sum = vmlsq_n_s32(sum, middle, 5);

	return sum;
}

/*
 * Makes the centre samples j of a chunk (8-247) from the intermediate
 * values of the six rows around it, first being the value two rows above:
 * Clip1( ( j1 + 512 ) >> 10 ).
 */
static PORTABLE_ALWAYS_INLINE uint8x8_t
neon_centre_sample(
	const int16_t *first,
	unsigned lanes)
{
	int32x4_t low;
	int32x4_t high;
	uint16x8_t narrowed;

	/* Filters the first four columns. */
	low = neon_raw_tap(vld1_s16(first), vld1_s16(first + NEON_RAW_STRIDE), vld1_s16(first + 2U * NEON_RAW_STRIDE),
			   vld1_s16(first + 3U * NEON_RAW_STRIDE), vld1_s16(first + 4U * NEON_RAW_STRIDE),
			   vld1_s16(first + 5U * NEON_RAW_STRIDE));

	/* Filters the other four columns of a whole chunk; a narrow chunk has none. */
	high = low;
	if (lanes == NEON_CHUNK) {
		high = neon_raw_tap(vld1_s16(first + 4), vld1_s16(first + 4 + NEON_RAW_STRIDE), vld1_s16(first + 4 + 2U * NEON_RAW_STRIDE),
				    vld1_s16(first + 4 + 3U * NEON_RAW_STRIDE), vld1_s16(first + 4 + 4U * NEON_RAW_STRIDE),
				    vld1_s16(first + 4 + 5U * NEON_RAW_STRIDE));
	}

	/* Rounds, shifts and saturates to the sample range in two steps. */
	narrowed = vcombine_u16(vqrshrun_n_s32(low, 10), vqrshrun_n_s32(high, 10));

	return vqmovn_u16(narrowed);
}

/*
 * Makes the half samples of a block along a line (b when step is 1, h when
 * step is the row stride), and when average is not 0 averages each with
 * the sample of mate at the same offset (the positions a, c, d and n).
 */
static PORTABLE_ALWAYS_INLINE void
neon_block_half(
	const uint8_t *src,
	size_t src_stride,
	ptrdiff_t step,
	int average,
	const uint8_t *mate,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	uint8x8_t half;
	unsigned lanes;
	unsigned row;
	unsigned col;

	/* A block narrower than a chunk is one short chunk. */
	lanes = NEON_CHUNK;
	if (width < NEON_CHUNK)
		lanes = width;

	/* Filters each chunk of each row. */
	for (row = 0; row < height; row++) {
		for (col = 0; col < width; col += lanes) {
			half = neon_half_sample(src + (size_t)row * src_stride + col, step, lanes);

			/* A quarter position averages the half sample with the mate, rounding upward. */
			if (average)
				half = vrhadd_u8(half, neon_load(mate + (size_t)row * src_stride + col, lanes));

			neon_store(out + (size_t)row * out_stride + col, half, lanes);
		}
	}
}

/*
 * Makes the quarter samples that average a horizontal and a vertical half
 * sample (e, g, p and r, 8-258 to 8-261): the horizontal one in the row
 * down_rows below, the vertical one in the column right_columns to the
 * right.
 */
static PORTABLE_ALWAYS_INLINE void
neon_block_diagonal(
	const uint8_t *src,
	size_t src_stride,
	unsigned right_columns,
	unsigned down_rows,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	uint8x8_t horizontal;
	uint8x8_t vertical;
	unsigned lanes;
	unsigned row;
	unsigned col;

	/* A block narrower than a chunk is one short chunk. */
	lanes = NEON_CHUNK;
	if (width < NEON_CHUNK)
		lanes = width;

	/* Makes the two half samples around each position and averages them. */
	for (row = 0; row < height; row++) {
		for (col = 0; col < width; col += lanes) {
			horizontal = neon_half_sample(src + (size_t)(row + down_rows) * src_stride + col, 1, lanes);
			vertical = neon_half_sample(src + (size_t)row * src_stride + right_columns + col, (ptrdiff_t)src_stride, lanes);
			neon_store(out + (size_t)row * out_stride + col, vrhadd_u8(horizontal, vertical), lanes);
		}
	}
}

/*
 * Makes the centre half samples j of a block, and averages each with
 * another half sample for the positions f, q, i and k (8-254 to 8-257).
 * The horizontal filter values of the rows from two above the block to
 * three below it are made once.
 */
static PORTABLE_ALWAYS_INLINE void
neon_block_centre(
	const uint8_t *src,
	size_t src_stride,
	unsigned mode,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	int16_t raw[NEON_RAW_ROWS * NEON_RAW_STRIDE];
	const uint8_t *line;
	const uint8_t *vertical_line;
	int16x8_t value;
	uint8x8_t centre;
	uint8x8_t other;
	ptrdiff_t step;
	unsigned lanes;
	unsigned row;
	unsigned col;

	/* The vertical filter moves one row at a time; a block narrower than a chunk is one short chunk. */
	step = (ptrdiff_t)src_stride;
	lanes = NEON_CHUNK;
	if (width < NEON_CHUNK)
		lanes = width;

	/*
	 * Makes the horizontal filter values of every row the block's filters
	 * reach.  Eight are stored for a narrow chunk too: the four bytes it
	 * reads fill both halves of its vectors, so the second four are a copy
	 * of the first and no read of the array below meets an unset entry.
	 */
	for (row = 0; row < height + 5U; row++) {
		line = src + (ptrdiff_t)row * step - 2 * step;
		for (col = 0; col < width; col += lanes) {
			value = neon_tap(line + col, 1, lanes);
			vst1q_s16(raw + row * NEON_RAW_STRIDE + col, value);
		}
	}

	/* Makes each row from the values of the six rows around it, and averages with the other half sample the mode names. */
	for (row = 0; row < height; row++) {
		vertical_line = src + (size_t)row * src_stride;
		for (col = 0; col < width; col += lanes) {
			centre = neon_centre_sample(raw + row * NEON_RAW_STRIDE + col, lanes);

			/* b is in the row of the position, s in the row below; h is at the position, m one column right. */
			if (mode != NEON_CENTRE_ALONE) {
				if (mode == NEON_CENTRE_WITH_B) {
					value = vld1q_s16(raw + (row + 2U) * NEON_RAW_STRIDE + col);
					other = vqrshrun_n_s16(value, 5);
				} else if (mode == NEON_CENTRE_WITH_S) {
					value = vld1q_s16(raw + (row + 3U) * NEON_RAW_STRIDE + col);
					other = vqrshrun_n_s16(value, 5);
				} else if (mode == NEON_CENTRE_WITH_H) {
					other = neon_half_sample(vertical_line + col, step, lanes);
				} else {
					other = neon_half_sample(vertical_line + col + 1U, step, lanes);
				}
				centre = vrhadd_u8(centre, other);
			}

			neon_store(out + (size_t)row * out_stride + col, centre, lanes);
		}
	}
}

/*
 * Derives the samples of a block at one fractional position (Table 8-12)
 * for one block width; position is xFracL * 4 + yFracL.
 */
static PORTABLE_ALWAYS_INLINE void
neon_luma_block(
	const uint8_t *src,
	size_t src_stride,
	unsigned position,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	ptrdiff_t step;
	unsigned row;

	/* The vertical filter moves one row at a time. */
	step = (ptrdiff_t)src_stride;

	/* Selects the sample of the position by Table 8-12, as the C code does. */
	switch (position) {
	case 1:
		/* d = ( G + h + 1 ) >> 1 (8-252). */
		neon_block_half(src, src_stride, step, 1, src, width, height, out, out_stride);
		break;
	case 2:
		/* h: the vertical half position (8-244). */
		neon_block_half(src, src_stride, step, 0, NULL, width, height, out, out_stride);
		break;
	case 3:
		/* n = ( M + h + 1 ) >> 1 (8-253). */
		neon_block_half(src, src_stride, step, 1, src + src_stride, width, height, out, out_stride);
		break;
	case 4:
		/* a = ( G + b + 1 ) >> 1 (8-250). */
		neon_block_half(src, src_stride, 1, 1, src, width, height, out, out_stride);
		break;
	case 5:
		/* e = ( b + h + 1 ) >> 1 (8-258). */
		neon_block_diagonal(src, src_stride, 0U, 0U, width, height, out, out_stride);
		break;
	case 6:
		/* i = ( h + j + 1 ) >> 1 (8-255). */
		neon_block_centre(src, src_stride, NEON_CENTRE_WITH_H, width, height, out, out_stride);
		break;
	case 7:
		/* p = ( h + s + 1 ) >> 1 (8-260). */
		neon_block_diagonal(src, src_stride, 0U, 1U, width, height, out, out_stride);
		break;
	case 8:
		/* b: the horizontal half position (8-243). */
		neon_block_half(src, src_stride, 1, 0, NULL, width, height, out, out_stride);
		break;
	case 9:
		/* f = ( b + j + 1 ) >> 1 (8-254). */
		neon_block_centre(src, src_stride, NEON_CENTRE_WITH_B, width, height, out, out_stride);
		break;
	case 10:
		/* j: the centre half position (8-247). */
		neon_block_centre(src, src_stride, NEON_CENTRE_ALONE, width, height, out, out_stride);
		break;
	case 11:
		/* q = ( j + s + 1 ) >> 1 (8-257). */
		neon_block_centre(src, src_stride, NEON_CENTRE_WITH_S, width, height, out, out_stride);
		break;
	case 12:
		/* c = ( H + b + 1 ) >> 1 (8-251). */
		neon_block_half(src, src_stride, 1, 1, src + 1, width, height, out, out_stride);
		break;
	case 13:
		/* g = ( b + m + 1 ) >> 1 (8-259). */
		neon_block_diagonal(src, src_stride, 1U, 0U, width, height, out, out_stride);
		break;
	case 14:
		/* k = ( j + m + 1 ) >> 1 (8-256). */
		neon_block_centre(src, src_stride, NEON_CENTRE_WITH_M, width, height, out, out_stride);
		break;
	case 15:
		/* r = ( m + s + 1 ) >> 1 (8-261). */
		neon_block_diagonal(src, src_stride, 1U, 1U, width, height, out, out_stride);
		break;
	default:
		/* G (position 0): the integer position is copied. */
		for (row = 0; row < height; row++)
			memcpy(out + (size_t)row * out_stride, src + (size_t)row * src_stride, width);
		break;
	}
}

/*
 * Combines A, B, C and D of a chroma block with their weights (8-270) for
 * one block width.  The weights add up to 64, so the sum is at most
 * 255 * 64 and fits 16 bits.
 */
static PORTABLE_ALWAYS_INLINE void
neon_chroma_block(
	const uint8_t *src,
	size_t src_stride,
	const int *weight,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	const uint8_t *upper;
	const uint8_t *lower;
	uint8x8_t weight_a;
	uint8x8_t weight_b;
	uint8x8_t weight_c;
	uint8x8_t weight_d;
	uint16x8_t sum;
	unsigned row;

	/* Copies the samples A of a whole-sample position, reading nothing else. */
	if (weight[0] == 64) {
		/* Copies each row. */
		for (row = 0; row < height; row++)
			memcpy(out + (size_t)row * out_stride, src + (size_t)row * src_stride, width);

		/* The copy is the whole prediction. */
		return;
	}

	/* Spreads each weight over a vector; each is at most 64. */
	weight_a = vdup_n_u8((uint8_t)weight[0]);
	weight_b = vdup_n_u8((uint8_t)weight[1]);
	weight_c = vdup_n_u8((uint8_t)weight[2]);
	weight_d = vdup_n_u8((uint8_t)weight[3]);

	/* Combines each row with the row below it, rounding by 8-270. */
	for (row = 0; row < height; row++) {
		upper = src + (size_t)row * src_stride;
		lower = upper + src_stride;
		sum = vmull_u8(neon_load(upper, width), weight_a);
		sum = vmlal_u8(sum, neon_load(upper + 1, width), weight_b);
		sum = vmlal_u8(sum, neon_load(lower, width), weight_c);
		sum = vmlal_u8(sum, neon_load(lower + 1, width), weight_d);
		neon_store(out + (size_t)row * out_stride, vrshrn_n_u16(sum, 6), width);
	}
}

/* Averages two predictions, rounding upward (8-273), for one block width. */
static PORTABLE_ALWAYS_INLINE void
neon_average_block(
	const uint8_t *p0,
	const uint8_t *p1,
	size_t p_stride,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	uint8x8_t average;
	unsigned lanes;
	unsigned row;
	unsigned col;

	/* A block narrower than a chunk is one short chunk. */
	lanes = NEON_CHUNK;
	if (width < NEON_CHUNK)
		lanes = width;

	/* Averages each chunk of each row. */
	for (row = 0; row < height; row++) {
		for (col = 0; col < width; col += lanes) {
			average = vrhadd_u8(neon_load(p0 + (size_t)row * p_stride + col, lanes), neon_load(p1 + (size_t)row * p_stride + col, lanes));
			neon_store(out + (size_t)row * out_stride + col, average, lanes);
		}
	}
}

/* Saturates eight 32-bit values to samples (Clip1). */
static PORTABLE_ALWAYS_INLINE uint8x8_t
neon_clip_pair(
	int32x4_t low,
	int32x4_t high)
{
	uint16x8_t narrowed;

	/* Saturates to 0..65535, then to 0..255. */
	narrowed = vcombine_u16(vqmovun_s32(low), vqmovun_s32(high));

	return vqmovn_u16(narrowed);
}

/*
 * Weights one prediction (8-274, 8-275) for one block width: the rounding
 * shift by logWD (none for 0), then the offset and the clip.  A product is
 * at most 255 * 1024 in magnitude, so 32 bits hold it.
 */
static PORTABLE_ALWAYS_INLINE void
neon_single_block(
	const uint8_t *source,
	size_t source_stride,
	int weight,
	int offset,
	unsigned log_wd,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	int16x8_t samples;
	int32x4_t low;
	int32x4_t high;
	int32x4_t shift;
	int32x4_t addend;
	int16_t factor;
	unsigned lanes;
	unsigned row;
	unsigned col;

	/* A block narrower than a chunk is one short chunk. */
	lanes = NEON_CHUNK;
	if (width < NEON_CHUNK)
		lanes = width;

	/* A negative rounding shift count shifts right with rounding, and 0 leaves the value. */
	factor = (int16_t)weight;
	shift = vdupq_n_s32(-(int32_t)log_wd);
	addend = vdupq_n_s32(offset);

	/* Weights each chunk of each row. */
	for (row = 0; row < height; row++) {
		for (col = 0; col < width; col += lanes) {
			samples = vreinterpretq_s16_u16(vmovl_u8(neon_load(source + (size_t)row * source_stride + col, lanes)));
			low = vmull_n_s16(vget_low_s16(samples), factor);
			low = vaddq_s32(vrshlq_s32(low, shift), addend);

			/* The second half holds samples only in a whole chunk. */
			high = low;
			if (lanes == NEON_CHUNK) {
				high = vmull_n_s16(vget_high_s16(samples), factor);
				high = vaddq_s32(vrshlq_s32(high, shift), addend);
			}

			neon_store(out + (size_t)row * out_stride + col, neon_clip_pair(low, high), lanes);
		}
	}
}

/*
 * Weights and combines two predictions (8-276) for one block width: the
 * sum of the products rounded and shifted by logWD + 1, then the mean of
 * the offsets and the clip.  The sum is at most 2 * 255 * 1024 in
 * magnitude, so 32 bits hold it.
 */
static PORTABLE_ALWAYS_INLINE void
neon_bipred_block(
	const uint8_t *p0,
	const uint8_t *p1,
	size_t p_stride,
	int w0,
	int w1,
	int offset,
	unsigned log_wd,
	unsigned width,
	unsigned height,
	uint8_t *out,
	size_t out_stride)
{
	int16x8_t first;
	int16x8_t second;
	int32x4_t low;
	int32x4_t high;
	int32x4_t shift;
	int32x4_t addend;
	int16_t factor0;
	int16_t factor1;
	unsigned lanes;
	unsigned row;
	unsigned col;

	/* A block narrower than a chunk is one short chunk. */
	lanes = NEON_CHUNK;
	if (width < NEON_CHUNK)
		lanes = width;

	/* A rounding shift by logWD + 1 adds 2^logWD first, as 8-276 does. */
	factor0 = (int16_t)w0;
	factor1 = (int16_t)w1;
	shift = vdupq_n_s32(-(int32_t)(log_wd + 1U));
	addend = vdupq_n_s32(offset);

	/* Combines each chunk of each row. */
	for (row = 0; row < height; row++) {
		for (col = 0; col < width; col += lanes) {
			first = vreinterpretq_s16_u16(vmovl_u8(neon_load(p0 + (size_t)row * p_stride + col, lanes)));
			second = vreinterpretq_s16_u16(vmovl_u8(neon_load(p1 + (size_t)row * p_stride + col, lanes)));
			low = vmull_n_s16(vget_low_s16(first), factor0);
			low = vmlal_n_s16(low, vget_low_s16(second), factor1);
			low = vaddq_s32(vrshlq_s32(low, shift), addend);

			/* The second half holds samples only in a whole chunk. */
			high = low;
			if (lanes == NEON_CHUNK) {
				high = vmull_n_s16(vget_high_s16(first), factor0);
				high = vmlal_n_s16(high, vget_high_s16(second), factor1);
				high = vaddq_s32(vrshlq_s32(high, shift), addend);
			}

			neon_store(out + (size_t)row * out_stride + col, neon_clip_pair(low, high), lanes);
		}
	}
}

#endif
