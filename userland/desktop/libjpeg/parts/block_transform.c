/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turning one block of JPEG coefficients into samples.
 *
 * Each coefficient is first multiplied by its quantizer step (ITU-T T.81
 * (09/92) A.3.4).  The inverse cosine transform (A.3.3) is then done with
 * integer matrices in two passes, down the columns and then along the rows,
 * with one rounding after each pass.  A final level shift of 128 and a limit
 * to 0..255 give the sample.
 *
 * The matrices are part of the result: another matrix, another order of the
 * passes or another place of rounding gives other samples.
 *
 * Any int16 coefficient and uint16 step is accepted, and 64-bit sums hold all
 * of them.  A block of ordinary size, which is nearly every block of a real
 * picture, takes the same two passes with 32-bit sums and gives the same
 * samples.
 */

#include "block_transform.h"

/* The number of coefficients along one side of a block. */
#define BLOCK_SIDE 8

/* The bits taken off after the column pass of a full size block. */
#define COLUMN_SHIFT 11

/*
 * The bits taken off after the row pass of a full size block: the scale of the
 * matrix (13), the two bits the column pass kept, and the division by eight
 * that the transform itself asks for.
 */
#define ROW_SHIFT 18

/* The value that moves a signed result into the range of an unsigned sample. */
#define LEVEL_SHIFT 128

/*
 * The largest sum of the magnitudes of the 64 products for which no sum of the
 * full size transform can leave a signed 32-bit number.  The largest entry of
 * the matrix is 11363: a column sum then stays below 2^26 and a row sum below
 * 2^29.
 */
#define NARROW_LIMIT 4096

static void dequantize_block(const int16_t *coefficient, const uint16_t *quantizer, int32_t *product);
static int products_are_small(const int32_t *product);
static int64_t floor_shift_wide(int64_t value, int count);
static int32_t floor_shift_narrow(int32_t value, int count);
static uint8_t limit_sample(int64_t level);
static void transform_wide(const int32_t *product, const int32_t (*basis)[BLOCK_SIDE], int size, int extra_shift, uint8_t *sample, ptrdiff_t stride);
static void transform_narrow(const int32_t *product, uint8_t *sample, ptrdiff_t stride);

/*
 * The matrix of the full size transform, scaled by 8192.
 *
 * A row is a sample position and a column is a frequency.  The entries are the
 * scaled cosines of the transform as they come out of adding constants that
 * were rounded first, so a few of them differ by one from the cosine rounded
 * directly.  They must stay as written.  It is read only.
 */
static const int32_t basis_full[BLOCK_SIDE][BLOCK_SIDE] = {
	{ 8192,  11363,  10703,   9633,  8192,   6437,   4433,   2260 },
	{ 8192,   9633,   4433,  -2259, -8192, -11362, -10704,  -6436 },
	{ 8192,   6437,  -4433, -11362, -8192,   2261,  10704,   9633 },
	{ 8192,   2260, -10703,  -6436,  8192,   9633,  -4433, -11363 },
	{ 8192,  -2260, -10703,   6436,  8192,  -9633,  -4433,  11363 },
	{ 8192,  -6437,  -4433,  11362, -8192,  -2261,  10704,  -9633 },
	{ 8192,  -9633,   4433,   2259, -8192,  11362, -10704,   6436 },
	{ 8192, -11363,  10703,  -9633,  8192,  -6437,   4433,  -2260 }
};

/*
 * The matrix for four samples on a side.
 *
 * A row adds up two neighbouring positions of the full size transform, so one
 * more bit is taken off after each pass.  It is read only.
 */
static const int32_t basis_half[4][BLOCK_SIDE] = {
	{ 16384,  20995,  15137,   7373, 0,  -4926, -6270, -4176 },
	{ 16384,   8697, -15137, -17799, 0,  11893,  6270, -1730 },
	{ 16384,  -8697, -15137,  17799, 0, -11893,  6270,  1730 },
	{ 16384, -20995,  15137,  -7373, 0,   4926, -6270,  4176 }
};

/*
 * The matrix for two samples on a side.
 *
 * A row adds up four neighbouring positions of the full size transform, so two
 * more bits are taken off after each pass.  It is read only.
 */
static const int32_t basis_quarter[2][BLOCK_SIDE] = {
	{ 32768,  29692, 0, -10426, 0,  6967, 0, -5906 },
	{ 32768, -29692, 0,  10426, 0, -6967, 0,  5906 }
};

/*
 * Computes the 8 x 8 samples of one block.
 */
void
zjpeg_block_to_samples(
	const int16_t *coefficient,
	const uint16_t *quantizer,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int32_t product[ZJPEG_BLOCK_COEFFICIENTS];
	int small;

	/* Undoes the quantization of all 64 coefficients. */
	dequantize_block(coefficient, quantizer, product);

	/* Runs both passes with the faster 32-bit sums when they cannot overflow. */
	small = products_are_small(product);
	if (small) {
		transform_narrow(product, sample, stride);
		return;
	}

	/* Runs both passes with sums wide enough for any input. */
	transform_wide(product, basis_full, BLOCK_SIDE, 0, sample, stride);
}

/*
 * Computes the samples of one block at a reduced size.
 */
void
zjpeg_block_to_reduced_samples(
	const int16_t *coefficient,
	const uint16_t *quantizer,
	int size,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int32_t product[ZJPEG_BLOCK_COEFFICIENTS];
	int64_t level;

	/* Picks the matrix and the extra bits of the wanted size. */
	switch (size) {
	case 4:
		dequantize_block(coefficient, quantizer, product);
		transform_wide(product, basis_half, size, 1, sample, stride);
		break;
	case 2:
		dequantize_block(coefficient, quantizer, product);
		transform_wide(product, basis_quarter, size, 2, sample, stride);
		break;
	case 1:
		/* One sample is the block's average, which the DC coefficient alone holds. */
		level = floor_shift_wide((int64_t)coefficient[0] * quantizer[0] + 4, 3);
		sample[0] = limit_sample(level);
		break;
	default:
		/* Another size is a mistake of the caller, and nothing is written. */
		break;
	}
}

/* Multiplies each coefficient by its quantizer step. */
static void
dequantize_block(
	const int16_t *coefficient,
	const uint16_t *quantizer,
	int32_t *product)
{
	int i;

	/*
	 * Multiplies the 64 pairs.  The largest magnitude, 32768 * 65535, still
	 * fits a signed 32-bit number.
	 */
	for (i = 0; i < ZJPEG_BLOCK_COEFFICIENTS; i++)
		product[i] = (int32_t)coefficient[i] * (int32_t)quantizer[i];
}

/* Tells whether the products are small enough for 32-bit sums. */
static int
products_are_small(
	const int32_t *product)
{
	int64_t total;
	int64_t magnitude;
	int i;

	/* Adds up the 64 magnitudes, which no 32-bit number is sure to hold. */
	total = 0;
	for (i = 0; i < ZJPEG_BLOCK_COEFFICIENTS; i++) {
		magnitude = product[i];
		if (magnitude < 0)
			magnitude = -magnitude;
		total += magnitude;
	}

	/* A damaged or unusual block is left to the 64-bit sums. */
	if (total > NARROW_LIMIT)
		return 0;

	/* Succeeded: 32-bit sums give the exact result. */
	return 1;
}

/* Divides by a power of two, rounding toward minus infinity. */
static int64_t
floor_shift_wide(
	int64_t value,
	int count)
{
	/* A value that is not negative shifts the same way everywhere. */
	if (value >= 0)
		return value >> count;

	/*
	 * Shifting a negative value is left to the compiler by C89, so its
	 * non-negative complement is shifted and complemented back.
	 */
	return -1 - ((-1 - value) >> count);
}

/* Divides a 32-bit value by a power of two, rounding toward minus infinity. */
static int32_t
floor_shift_narrow(
	int32_t value,
	int count)
{
	/* A value that is not negative shifts the same way everywhere. */
	if (value >= 0)
		return value >> count;

	/* A negative value is shifted as its non-negative complement. */
	return -1 - ((-1 - value) >> count);
}

/* Turns a signed result of the transform into a sample. */
static uint8_t
limit_sample(
	int64_t level)
{
	int64_t shifted;

	/* Moves the result to the unsigned range. */
	shifted = level + LEVEL_SHIFT;

	/* Holds a result below the range at black. */
	if (shifted < 0)
		return 0;

	/* Holds a result above the range at white, without wrapping around. */
	if (shifted > 255)
		return 255;

	/* Reports the sample as it is. */
	return (uint8_t)shifted;
}

/*
 * Runs both passes with 64-bit sums, which holds for any input, and writes
 * size x size samples.  Each pass takes off extra_shift bits more than the
 * full size transform does.
 */
static void
transform_wide(
	const int32_t *product,
	const int32_t (*basis)[BLOCK_SIDE],
	int size,
	int extra_shift,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int64_t pass[BLOCK_SIDE][BLOCK_SIDE];
	int64_t sum;
	int64_t half;
	int64_t level;
	uint8_t *row;
	int u;
	int v;
	int x;
	int y;

	/*
	 * Transforms each column of frequencies into positions.  A sum stays
	 * below 2^48.  Adding half of the divisor before the shift rounds it.
	 */
	half = (int64_t)1 << (COLUMN_SHIFT + extra_shift - 1);
	for (u = 0; u < BLOCK_SIDE; u++) {
		for (y = 0; y < size; y++) {
			sum = 0;
			for (v = 0; v < BLOCK_SIDE; v++)
				sum += (int64_t)basis[y][v] * product[BLOCK_SIDE * v + u];
			pass[y][u] = floor_shift_wide(sum + half, COLUMN_SHIFT + extra_shift);
		}
	}

	/*
	 * Transforms each row, again rounding once, and writes the samples.  A
	 * sum stays below 2^54.
	 */
	half = (int64_t)1 << (ROW_SHIFT + extra_shift - 1);
	for (y = 0; y < size; y++) {
		row = sample + y * stride;
		for (x = 0; x < size; x++) {
			sum = 0;
			for (u = 0; u < BLOCK_SIDE; u++)
				sum += basis[x][u] * pass[y][u];
			level = floor_shift_wide(sum + half, ROW_SHIFT + extra_shift);
			row[x] = limit_sample(level);
		}
	}
}

/*
 * Runs both passes of the full size transform with 32-bit sums, for products
 * that products_are_small() accepted.
 */
static void
transform_narrow(
	const int32_t *product,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int32_t pass[BLOCK_SIDE][BLOCK_SIDE];
	int32_t sum;
	int32_t half;
	int32_t level;
	uint8_t *row;
	int u;
	int v;
	int x;
	int y;

	/* Transforms each column of frequencies into positions. */
	half = (int32_t)1 << (COLUMN_SHIFT - 1);
	for (u = 0; u < BLOCK_SIDE; u++) {
		for (y = 0; y < BLOCK_SIDE; y++) {
			sum = 0;
			for (v = 0; v < BLOCK_SIDE; v++)
				sum += basis_full[y][v] * product[BLOCK_SIDE * v + u];
			pass[y][u] = floor_shift_narrow(sum + half, COLUMN_SHIFT);
		}
	}

	/* Transforms each row and writes the samples. */
	half = (int32_t)1 << (ROW_SHIFT - 1);
	for (y = 0; y < BLOCK_SIDE; y++) {
		row = sample + y * stride;
		for (x = 0; x < BLOCK_SIDE; x++) {
			sum = 0;
			for (u = 0; u < BLOCK_SIDE; u++)
				sum += basis_full[x][u] * pass[y][u];
			level = floor_shift_narrow(sum + half, ROW_SHIFT);
			row[x] = limit_sample(level);
		}
	}
}
