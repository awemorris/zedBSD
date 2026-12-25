/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The inverse WHT and DCT of the lossy format.
 */

#include "vp8-idct.h"

/*
 * The two constants of the inverse DCT, in 16-bit fixed point.
 *
 * The first is sqrt(2) * cos(pi/8) - 1 times 65536, the second
 * sqrt(2) * sin(pi/8) times 65536.
 *
 * Values referenced: RFC 6386 (November 2011) section 14.4.
 */
#define IDCT_COS_MINUS_ONE	20091
#define IDCT_SIN		35468

static int32_t scale_by_cosine(int32_t coefficient);
static int32_t scale_by_sine(int32_t coefficient);
static void invert_line(const int32_t frequency[4], int32_t spatial[4]);
static void idct_walsh(const int32_t *in, int32_t *out, unsigned step);

/*
 * Inverts the WHT of a Y2 block: input the 16 dequantized coefficients in
 * raster order, dc[i] the DC coefficient of Y block i.  The transform runs
 * down the columns, whose results are wrapped to 16 bits, then along the
 * rows, each result of which is rounded by (x + 3) >> 3.
 *
 * Procedure referenced: RFC 6386 (November 2011) section 14.3.
 */
void
webpc_vp8_iwht(
	const int16_t input[16],
	int16_t dc[16])
{
	int32_t block[16];
	int32_t columns[16];
	int32_t rows[16];
	int32_t rounded;
	unsigned index;

	/* Widens the coefficients for the sums. */
	for (index = 0U; index < 16U; index++)
		block[index] = input[index];

	/* Transforms each column: its four values are 4 apart. */
	for (index = 0U; index < 4U; index++)
		idct_walsh(&block[index], &columns[index], 4U);

	/* Wraps the first pass to 16 bits, as the format's words hold it. */
	for (index = 0U; index < 16U; index++)
		columns[index] = webpc_wrap16(columns[index]);

	/* Transforms each row: its four values are next to each other. */
	for (index = 0U; index < 4U; index++)
		idct_walsh(&columns[index * 4U], &rows[index * 4U], 1U);

	/* Rounds by 3 and an eighth; four 16-bit values so scaled stay within 16 bits. */
	for (index = 0U; index < 16U; index++) {
		rounded = webpc_asr(rows[index] + 3, 3);
		dc[index] = (int16_t)rounded;
	}
}

/*
 * Inverts the DCT of one 4x4 block (RFC 6386 14.4) and
 * adds it to the prediction at dst (RFC 6386 14.5), stride bytes from one
 * row to the next, each sum clamped to 0..255.
 *
 * Procedure referenced: RFC 6386 (November 2011) sections 14.4 (the
 * inverse DCT) and 14.5 (the summation of predictor and residue).
 */
void
webpc_vp8_reconstruct_block(
	const int16_t input[16],
	uint8_t *dst,
	ptrdiff_t stride)
{
	int32_t middle[16];
	int32_t column_in[4];
	int32_t column_out[4];
	int32_t row_out[4];
	uint8_t *row_start;
	int32_t residue;
	int sum;
	int row;
	int column;

	/*
	 * First pass, down each column of the input.  The results are wrapped
	 * to 16 bits, the width of the format's coefficients.
	 */
	for (column = 0; column < 4; column++) {
		/* The column's four coefficients, top to bottom. */
		for (row = 0; row < 4; row++) {
			column_in[row] = (int32_t)input[row * 4 + column];
		}

		/* The column through the one-dimensional transform. */
		invert_line(column_in, column_out);

		/* The four results go back into the same column. */
		for (row = 0; row < 4; row++) {
			middle[row * 4 + column] = webpc_wrap16(column_out[row]);
		}
	}

	/*
	 * Second pass, along each row of the first pass's result, rounded by
	 * (x + 4) >> 3 and added to the prediction row.
	 */
	for (row = 0; row < 4; row++) {
		/* The row through the one-dimensional transform. */
		row_start = dst + (ptrdiff_t)row * stride;
		invert_line(&middle[row * 4], row_out);

		/* Each of the row's four residues is added to its pixel and clamped. */
		for (column = 0; column < 4; column++) {
			residue = webpc_asr(row_out[column] + 4, 3);
			sum = (int)row_start[column] + (int)residue;
			row_start[column] = (uint8_t)webpc_clamp255(sum);
		}
	}
}

/*
 * Applies the one-dimensional inverse WHT to four values: each output is
 * one row of the 4x4 matrix of +1 and -1
 *
 *   + + + +
 *   + + - -
 *   + - - +
 *   + - + -
 *
 * times the input.  in and out hold the four values step entries apart.
 *
 * Procedure referenced: RFC 6386 (November 2011) section 14.3 (the
 * transform and the order of its outputs).
 */
static void
idct_walsh(
	const int32_t *in,
	int32_t *out,
	unsigned step)
{
	int32_t first;
	int32_t second;
	int32_t third;
	int32_t fourth;

	/* Takes the four inputs. */
	first = in[0];
	second = in[step];
	third = in[2U * step];
	fourth = in[3U * step];

	/* One output for each row of the matrix. */
	out[0] = first + second + third + fourth;
	out[step] = first + second - third - fourth;
	out[2U * step] = first - second - third + fourth;
	out[3U * step] = first - second + third - fourth;
}

/*
 * Inverts the DCT of one line of four values (RFC 6386 14.4).
 *
 *  - The four inputs fall into an even pair (0 and 2) and an odd pair
 *    (1 and 3).
 *  - The even pair gives its sum and its difference.
 *  - The odd pair is rotated by the factors sqrt(2) * cos(pi / 8) and
 *    sqrt(2) * sin(pi / 8).  The first rotated value is input 1 by the
 *    cosine factor plus input 3 by the sine factor; the second is input 1
 *    by the sine factor minus input 3 by the cosine factor.
 *  - Outputs 0 and 3 are the even sum plus and minus the first rotated
 *    value; outputs 1 and 2 are the even difference plus and minus the
 *    second.
 *
 * The inputs lie in the 16-bit range, so every product fits in 32 bits,
 * and each product is floored on its own.  No rounding is added here: the
 * order of the two passes and the rounding belong to the caller.  The two
 * arrays may be the same one.
 */
static void
invert_line(
	const int32_t frequency[4],
	int32_t spatial[4])
{
	int32_t even_sum;
	int32_t even_difference;
	int32_t odd_outer;
	int32_t odd_inner;

	/* Combines the even pair. */
	even_sum = frequency[0] + frequency[2];
	even_difference = frequency[0] - frequency[2];

	/* Rotates the odd pair: the value for outputs 0 and 3. */
	odd_outer = scale_by_cosine(frequency[1]);
	odd_outer += scale_by_sine(frequency[3]);

	/* Rotates the odd pair: the value for outputs 1 and 2. */
	odd_inner = scale_by_sine(frequency[1]);
	odd_inner -= scale_by_cosine(frequency[3]);

	/* Joins the halves, mirrored about the middle of the line. */
	spatial[0] = even_sum + odd_outer;
	spatial[1] = even_difference + odd_inner;
	spatial[2] = even_difference - odd_inner;
	spatial[3] = even_sum - odd_outer;
}

/* Multiplies a coefficient by sqrt(2) * cos(pi / 8), with a floor. */
static int32_t
scale_by_cosine(
	int32_t coefficient)
{
	int32_t excess;

	/* Takes the part of the product above the coefficient itself. */
	excess = webpc_asr(coefficient * IDCT_COS_MINUS_ONE, 16);

	/* Reports the whole product. */
	return coefficient + excess;
}

/* Multiplies a coefficient by sqrt(2) * sin(pi / 8), with a floor. */
static int32_t
scale_by_sine(
	int32_t coefficient)
{
	int32_t product;

	/* Takes the product in Q16 down to an integer. */
	product = webpc_asr(coefficient * IDCT_SIN, 16);

	/* Reports the floored product. */
	return product;
}
