/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Turning one block of JPEG coefficients into samples.
 *
 * Each coefficient is first multiplied by its quantizer step.  The inverse
 * cosine transform is then done with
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
 * samples.  Those passes leave out the products that are known to be zero,
 * and use the mirror symmetry of the matrix: the samples at position n and at
 * the opposite position share the sum over the even frequencies and differ in
 * the sign of the sum over the odd ones.
 */

#include "block_transform.h"

#include <string.h>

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
 * A block takes the 32-bit passes when no product is larger in magnitude than
 * NARROW_PRODUCT_MAX and the magnitudes of all 64 add up to NARROW_TOTAL_MAX
 * at most.  With S that sum and m the largest entry of the matrix of a size
 * (11363, 20995 and 32768), a column sum is at most m * S in magnitude, a
 * column result then stays within a signed 16-bit number, and a row sum is at
 * most 7.8 * 10^8, which leaves room for the numbers added below.
 *
 * The first limit also keeps the second sum honest: 64 magnitudes of at most
 * NARROW_PRODUCT_MAX cannot wrap a 32-bit number around, but single products
 * near 2^31 could.  NARROW_PRODUCT_MAX is one less than a power of two, so the
 * test can be made on the OR of all magnitudes.
 */
#define NARROW_PRODUCT_MAX 8191U
#define NARROW_TOTAL_MAX 5900U

/*
 * Right shifts are applied only to numbers that are not negative.  A multiple
 * of the divisor is added before the shift and its quotient is taken off after
 * it, which rounds down like the shift of the signed value would.
 *
 * A column sum is at least -m * S > -2^28, so adding COLUMN_LIFT = 2^29 makes
 * it positive.  A row sum is at least -7.8 * 10^8 and ROW_LIFT = 2^30 is
 * about 1.07 * 10^9.  Neither passes 2^31 from above: a row sum is at most
 * 7.8 * 10^8, the rounding and the level shift at most 1.4 * 10^8 more.
 */
#define COLUMN_LIFT ((int32_t)1 << 29)
#define ROW_LIFT ((int32_t)1 << 30)

/*
 * The DC-only case: the rounding and the level shift of the eighth, and a lift
 * of 8192, which is more than NARROW_TOTAL_MAX.
 */
#define FLAT_LIFT ((int32_t)1 << 13)
#define FLAT_BIAS (FLAT_LIFT + 4 + LEVEL_SHIFT * 8)

/* The extra bits that the smaller sizes take off after each pass. */
#define HALF_EXTRA 1
#define QUARTER_EXTRA 2

/* What the look through one block found about where its coefficients are. */
struct block_extent {
	/* Nonzero when a coefficient has a vertical frequency of 4 or more. */
	int lower_rows;

	/* Nonzero when a coefficient has a horizontal frequency of 4 or more. */
	int right_columns;

	/* Nonzero when a coefficient other than the DC one is not zero. */
	int varies;
};

static void dequantize_block(const int16_t *coefficient, const uint16_t *quantizer, int32_t *product);
static int scan_block(const int16_t *coefficient, const uint16_t *quantizer, int16_t *product, struct block_extent *extent);
static int64_t floor_shift_wide(int64_t value, int count);
static uint8_t sample_within_range(int64_t level);
static void transform_wide(const int32_t *product, const int32_t (*basis)[BLOCK_SIDE], int size, int extra_shift, uint8_t *sample, ptrdiff_t stride);
static inline int32_t column_bias(int extra);
static inline int16_t finish_column(int32_t lifted, int extra);
static inline int32_t row_bias(int extra);
static inline uint8_t finish_sample(int32_t lifted, int extra);
static inline uint8_t clamp_level(int32_t level);
static inline void fill_flat(int32_t dc, int size, uint8_t *sample, ptrdiff_t stride);
static inline void transform_columns(const int16_t *product, int16_t *pass, int lower_rows);
static inline void transform_rows(const int16_t *pass, int right_columns, uint8_t *sample, ptrdiff_t stride);
static void transform_half(const int16_t *product, uint8_t *sample, ptrdiff_t stride);
static void transform_quarter(const int16_t *product, uint8_t *sample, ptrdiff_t stride);
static void reduce_block(const int16_t *coefficient, const uint16_t *quantizer, int size, uint8_t *sample, ptrdiff_t stride);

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
 * Computes the 8 x 8 samples of one block: the coefficients are multiplied by
 * their quantizer steps (ITU-T T.81 (09/92) A.3.4) and turned into samples by
 * the inverse cosine transform (A.3.3).
 */
void
zjpeg_block_to_samples(
	const int16_t *coefficient,
	const uint16_t *quantizer,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int16_t product[ZJPEG_BLOCK_COEFFICIENTS];
	int32_t wide_product[ZJPEG_BLOCK_COEFFICIENTS];
	int16_t pass[ZJPEG_BLOCK_COEFFICIENTS];
	struct block_extent extent;
	int narrow;

	/* Undoes the quantization and finds out where the coefficients are. */
	narrow = scan_block(coefficient, quantizer, product, &extent);

	/* An unusual block runs both passes with sums wide enough for any input. */
	if (narrow == 0) {
		dequantize_block(coefficient, quantizer, wide_product);
		transform_wide(wide_product, basis_full, BLOCK_SIDE, 0, sample, stride);
		return;
	}

	/* A block with the DC coefficient alone is one flat value. */
	if (extent.varies == 0) {
		fill_flat(product[0], BLOCK_SIDE, sample, stride);
		return;
	}

	/* Runs the columns, with the four lower frequencies only when those are all. */
	if (extent.lower_rows != 0)
		transform_columns(product, pass, 1);
	else
		transform_columns(product, pass, 0);

	/* Runs the rows the same way for the horizontal frequencies. */
	if (extent.right_columns != 0)
		transform_rows(pass, 1, sample, stride);
	else
		transform_rows(pass, 0, sample, stride);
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
	int64_t level;

	/* Picks the way of the wanted size. */
	switch (size) {
	case 4:
	case 2:
		reduce_block(coefficient, quantizer, size, sample, stride);
		break;
	case 1:
		/* One sample is the block's average, which the DC coefficient alone holds. */
		level = floor_shift_wide((int64_t)coefficient[0] * quantizer[0] + 4, 3);
		sample[0] = sample_within_range(level);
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

/*
 * Multiplies the coefficients by their steps into 16-bit numbers, noting where
 * the coefficients are.  Returns nonzero when the block may take the 32-bit
 * passes; otherwise `product` and `extent` are not to be used.
 *
 * A row of eight zero coefficients is not multiplied; its products are set to
 * zero.  The coefficients are taken as two 64-bit words only to ask whether
 * they are zero and to collect their OR, which is the same whatever the byte
 * order of the machine.
 */
static int
scan_block(
	const int16_t *coefficient,
	const uint16_t *quantizer,
	int16_t *product,
	struct block_extent *extent)
{
	uint64_t words[2];
	uint64_t left_marks;
	uint64_t right_marks;
	uint64_t below_marks;
	uint64_t lower_marks;
	uint64_t row_marks;
	int16_t column_marks[BLOCK_SIDE];
	uint32_t total;
	uint32_t magnitudes;
	uint32_t magnitude;
	int32_t scaled;
	int row;
	int column;
	int place;

	/* Looks through the rows, multiplying those that hold something. */
	left_marks = 0;
	right_marks = 0;
	below_marks = 0;
	lower_marks = 0;
	total = 0;
	magnitudes = 0;
	for (row = 0; row < BLOCK_SIDE; row++) {
		memcpy(words, coefficient + BLOCK_SIDE * row, sizeof(words));
		row_marks = words[0] | words[1];

		/* A row without coefficients has products of zero. */
		if (row_marks == 0) {
			memset(product + BLOCK_SIDE * row, 0, BLOCK_SIDE * sizeof(*product));
			continue;
		}

		/* Collects where the coefficients are, by column and by row. */
		left_marks |= words[0];
		right_marks |= words[1];

		/* Any row but the first holds vertical frequencies above 0. */
		if (row != 0)
			below_marks |= row_marks;

		/* The second half of the rows holds those of 4 and above. */
		if (row >= BLOCK_SIDE / 2)
			lower_marks |= row_marks;

		/*
		 * Multiplies, and adds up the magnitudes in unsigned numbers.
		 * That sum may wrap around, which the OR of the magnitudes gives
		 * away.  The 16-bit copy of a product out of range is
		 * implementation-defined, not undefined, and is not used when
		 * the block is refused.
		 */
		for (column = 0; column < BLOCK_SIDE; column++) {
			place = BLOCK_SIDE * row + column;
			scaled = (int32_t)coefficient[place] * (int32_t)quantizer[place];
			product[place] = (int16_t)scaled;

			/*
			 * The magnitude, taken in unsigned numbers: negating there
			 * undoes the conversion of a negative product.
			 */
			magnitude = (uint32_t)scaled;
			if (scaled < 0)
				magnitude = 0U - magnitude;
			total += magnitude;
			magnitudes |= magnitude;
		}
	}

	/* A damaged or unusual block with a large product is left to the 64-bit sums. */
	if (magnitudes > NARROW_PRODUCT_MAX)
		return 0;

	/* So is one whose products are too large together; the sum is exact here. */
	if (total > NARROW_TOTAL_MAX)
		return 0;

	/* Finds the columns again, as 16-bit numbers in the order of the row. */
	memcpy(column_marks, &left_marks, sizeof(left_marks));
	memcpy(column_marks + BLOCK_SIDE / 2, &right_marks, sizeof(right_marks));

	/* Tells whether the vertical frequencies of 4 and above occur. */
	extent->lower_rows = 0;
	if (lower_marks != 0)
		extent->lower_rows = 1;

	/* Tells the same of the horizontal frequencies. */
	extent->right_columns = 0;
	if (right_marks != 0)
		extent->right_columns = 1;

	/* Tells whether anything but the DC coefficient is there. */
	extent->varies = 0;
	if ((below_marks | right_marks) != 0)
		extent->varies = 1;
	else if ((column_marks[1] | column_marks[2] | column_marks[3]) != 0)
		extent->varies = 1;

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

/* Turns a signed result of the transform into a sample. */
static uint8_t
sample_within_range(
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
			row[x] = sample_within_range(level);
		}
	}
}

/*
 * The number added to a column sum before its shift: the lift and half of the
 * divisor.  `extra` is 0 for the full size, 1 and 2 for the smaller ones.
 */
static inline int32_t
column_bias(
	int extra)
{
	/* The lift is a multiple of the divisor, so it comes off exactly. */
	return COLUMN_LIFT + ((int32_t)1 << (COLUMN_SHIFT + extra - 1));
}

/*
 * Shifts a column sum that holds column_bias() and takes the lift off again.
 * The result fits 16 bits for every block of the 32-bit passes.
 */
static inline int16_t
finish_column(
	int32_t lifted,
	int extra)
{
	/* The sum is positive, so the shift rounds down on every compiler. */
	return (int16_t)((lifted >> (COLUMN_SHIFT + extra)) - (COLUMN_LIFT >> (COLUMN_SHIFT + extra)));
}

/*
 * The number added to a row sum before its shift: the lift, half of the
 * divisor and the level shift in units of the divisor.
 */
static inline int32_t
row_bias(
	int extra)
{
	/* At most 2^30 + 2^19 + 2^27. */
	return ROW_LIFT + ((int32_t)1 << (ROW_SHIFT + extra - 1)) + ((int32_t)LEVEL_SHIFT << (ROW_SHIFT + extra));
}

/* Shifts a row sum that holds row_bias() and gives the sample. */
static inline uint8_t
finish_sample(
	int32_t lifted,
	int extra)
{
	uint8_t sample;

	/* Takes the lift off the quotient and limits what is left. */
	sample = clamp_level((lifted >> (ROW_SHIFT + extra)) - (ROW_LIFT >> (ROW_SHIFT + extra)));

	/* The sample, level shift included. */
	return sample;
}

/* Limits a level that already holds the level shift to the range of a sample. */
static inline uint8_t
clamp_level(
	int32_t level)
{
	/* Black below the range. */
	if (level < 0)
		return 0;

	/* White above the range. */
	if (level > 255)
		return 255;

	/* The level is a sample as it is. */
	return (uint8_t)level;
}

/*
 * Writes size x size copies of the one value that a block with the DC product
 * `dc` alone gives, the rounded eighth of it above the level shift.
 */
static inline void
fill_flat(
	int32_t dc,
	int size,
	uint8_t *sample,
	ptrdiff_t stride)
{
	uint8_t level;
	int y;

	/* The lifted sum is positive, so the shift rounds down. */
	level = clamp_level(((dc + FLAT_BIAS) >> 3) - (FLAT_LIFT >> 3));

	/* Fills every row. */
	for (y = 0; y < size; y++)
		memset(sample + y * stride, level, (size_t)size);
}

/*
 * The column pass of a full size block: eight columns of frequencies into
 * columns of positions, as 16-bit numbers in rows of positions.  With
 * lower_rows zero the frequencies 4 to 7 are zero and are not read.
 *
 * The even frequencies make the same sum for a position and its opposite, and
 * the odd ones the same sum with the sign turned.
 */
static inline void
transform_columns(
	const int16_t *product,
	int16_t *pass,
	int lower_rows)
{
	int32_t outer_flat;
	int32_t inner_flat;
	int32_t outer_wave;
	int32_t inner_wave;
	int32_t even0;
	int32_t even1;
	int32_t even2;
	int32_t even3;
	int32_t odd0;
	int32_t odd1;
	int32_t odd2;
	int32_t odd3;
	int column;

	/* Each column is independent of the others. */
	for (column = 0; column < BLOCK_SIDE; column++) {
		/* The frequencies 0 and 2, common to two or more positions. */
		outer_flat = column_bias(0) + basis_full[0][0] * product[column];
		inner_flat = outer_flat;
		outer_wave = basis_full[0][2] * product[16 + column];
		inner_wave = basis_full[1][2] * product[16 + column];

		/* The frequencies 1 and 3 for the four positions of the first half. */
		odd0 = basis_full[0][1] * product[8 + column] + basis_full[0][3] * product[24 + column];
		odd1 = basis_full[1][1] * product[8 + column] + basis_full[1][3] * product[24 + column];
		odd2 = basis_full[2][1] * product[8 + column] + basis_full[2][3] * product[24 + column];
		odd3 = basis_full[3][1] * product[8 + column] + basis_full[3][3] * product[24 + column];

		/* The frequencies 4 to 7, when the block has any. */
		if (lower_rows != 0) {
			outer_flat += basis_full[0][4] * product[32 + column];
			inner_flat += basis_full[1][4] * product[32 + column];
			outer_wave += basis_full[0][6] * product[48 + column];
			inner_wave += basis_full[1][6] * product[48 + column];
			odd0 += basis_full[0][5] * product[40 + column] + basis_full[0][7] * product[56 + column];
			odd1 += basis_full[1][5] * product[40 + column] + basis_full[1][7] * product[56 + column];
			odd2 += basis_full[2][5] * product[40 + column] + basis_full[2][7] * product[56 + column];
			odd3 += basis_full[3][5] * product[40 + column] + basis_full[3][7] * product[56 + column];
		}

		/* The positions 0 and 3 share one pair of even terms, 1 and 2 the other. */
		even0 = outer_flat + outer_wave;
		even1 = inner_flat + inner_wave;
		even2 = inner_flat - inner_wave;
		even3 = outer_flat - outer_wave;

		/* Each position and its opposite, from 0 with 7 to 3 with 4. */
		pass[column] = finish_column(even0 + odd0, 0);
		pass[56 + column] = finish_column(even0 - odd0, 0);
		pass[8 + column] = finish_column(even1 + odd1, 0);
		pass[48 + column] = finish_column(even1 - odd1, 0);
		pass[16 + column] = finish_column(even2 + odd2, 0);
		pass[40 + column] = finish_column(even2 - odd2, 0);
		pass[24 + column] = finish_column(even3 + odd3, 0);
		pass[32 + column] = finish_column(even3 - odd3, 0);
	}
}

/*
 * The row pass of a full size block, writing the samples.  With right_columns
 * zero the frequencies 4 to 7 of every row are zero and are not read.
 */
static inline void
transform_rows(
	const int16_t *pass,
	int right_columns,
	uint8_t *sample,
	ptrdiff_t stride)
{
	const int16_t *line;
	uint8_t *row;
	int32_t outer_flat;
	int32_t inner_flat;
	int32_t outer_wave;
	int32_t inner_wave;
	int32_t even0;
	int32_t even1;
	int32_t even2;
	int32_t even3;
	int32_t odd0;
	int32_t odd1;
	int32_t odd2;
	int32_t odd3;
	int y;

	/* Each row of positions is one row of samples. */
	for (y = 0; y < BLOCK_SIDE; y++) {
		line = pass + BLOCK_SIDE * y;
		row = sample + y * stride;

		/* The frequencies 0 and 2, common to two or more samples. */
		outer_flat = row_bias(0) + basis_full[0][0] * line[0];
		inner_flat = outer_flat;
		outer_wave = basis_full[0][2] * line[2];
		inner_wave = basis_full[1][2] * line[2];

		/* The frequencies 1 and 3 for the four samples of the left half. */
		odd0 = basis_full[0][1] * line[1] + basis_full[0][3] * line[3];
		odd1 = basis_full[1][1] * line[1] + basis_full[1][3] * line[3];
		odd2 = basis_full[2][1] * line[1] + basis_full[2][3] * line[3];
		odd3 = basis_full[3][1] * line[1] + basis_full[3][3] * line[3];

		/* The frequencies 4 to 7, when the block has any. */
		if (right_columns != 0) {
			outer_flat += basis_full[0][4] * line[4];
			inner_flat += basis_full[1][4] * line[4];
			outer_wave += basis_full[0][6] * line[6];
			inner_wave += basis_full[1][6] * line[6];
			odd0 += basis_full[0][5] * line[5] + basis_full[0][7] * line[7];
			odd1 += basis_full[1][5] * line[5] + basis_full[1][7] * line[7];
			odd2 += basis_full[2][5] * line[5] + basis_full[2][7] * line[7];
			odd3 += basis_full[3][5] * line[5] + basis_full[3][7] * line[7];
		}

		/* The samples 0 and 3 share one pair of even terms, 1 and 2 the other. */
		even0 = outer_flat + outer_wave;
		even1 = inner_flat + inner_wave;
		even2 = inner_flat - inner_wave;
		even3 = outer_flat - outer_wave;

		/* Each sample and its mirror image. */
		row[0] = finish_sample(even0 + odd0, 0);
		row[7] = finish_sample(even0 - odd0, 0);
		row[1] = finish_sample(even1 + odd1, 0);
		row[6] = finish_sample(even1 - odd1, 0);
		row[2] = finish_sample(even2 + odd2, 0);
		row[5] = finish_sample(even2 - odd2, 0);
		row[3] = finish_sample(even3 + odd3, 0);
		row[4] = finish_sample(even3 - odd3, 0);
	}
}

/*
 * Both passes of a block at half size.  The column of frequency 4 is zero in
 * the matrix; the frequencies 2 and 6 change sign between the two positions of
 * a half.
 */
static void
transform_half(
	const int16_t *product,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int16_t pass[4 * BLOCK_SIDE];
	const int16_t *line;
	uint8_t *row;
	int32_t flat;
	int32_t wave;
	int32_t odd0;
	int32_t odd1;
	int column;
	int y;

	/* Turns each column of frequencies into four positions. */
	for (column = 0; column < BLOCK_SIDE; column++) {
		flat = column_bias(HALF_EXTRA) + basis_half[0][0] * product[column];
		wave = basis_half[0][2] * product[16 + column] + basis_half[0][6] * product[48 + column];
		odd0 = basis_half[0][1] * product[8 + column] + basis_half[0][3] * product[24 + column]
			+ basis_half[0][5] * product[40 + column] + basis_half[0][7] * product[56 + column];
		odd1 = basis_half[1][1] * product[8 + column] + basis_half[1][3] * product[24 + column]
			+ basis_half[1][5] * product[40 + column] + basis_half[1][7] * product[56 + column];

		/* The positions 0 and 3, then 1 and 2. */
		pass[column] = finish_column(flat + wave + odd0, HALF_EXTRA);
		pass[24 + column] = finish_column(flat + wave - odd0, HALF_EXTRA);
		pass[8 + column] = finish_column(flat - wave + odd1, HALF_EXTRA);
		pass[16 + column] = finish_column(flat - wave - odd1, HALF_EXTRA);
	}

	/* Turns each of the four rows into four samples. */
	for (y = 0; y < 4; y++) {
		line = pass + BLOCK_SIDE * y;
		row = sample + y * stride;
		flat = row_bias(HALF_EXTRA) + basis_half[0][0] * line[0];
		wave = basis_half[0][2] * line[2] + basis_half[0][6] * line[6];
		odd0 = basis_half[0][1] * line[1] + basis_half[0][3] * line[3]
			+ basis_half[0][5] * line[5] + basis_half[0][7] * line[7];
		odd1 = basis_half[1][1] * line[1] + basis_half[1][3] * line[3]
			+ basis_half[1][5] * line[5] + basis_half[1][7] * line[7];

		/* The samples 0 and 3, then 1 and 2. */
		row[0] = finish_sample(flat + wave + odd0, HALF_EXTRA);
		row[3] = finish_sample(flat + wave - odd0, HALF_EXTRA);
		row[1] = finish_sample(flat - wave + odd1, HALF_EXTRA);
		row[2] = finish_sample(flat - wave - odd1, HALF_EXTRA);
	}
}

/*
 * Both passes of a block at quarter size.  Of the even frequencies only 0 has
 * a place in the matrix, so the two samples of a pass differ in the sign of
 * the odd sum.
 */
static void
transform_quarter(
	const int16_t *product,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int16_t pass[2 * BLOCK_SIDE];
	const int16_t *line;
	uint8_t *row;
	int32_t flat;
	int32_t odd;
	int column;
	int y;

	/* Turns each column of frequencies into two positions. */
	for (column = 0; column < BLOCK_SIDE; column++) {
		flat = column_bias(QUARTER_EXTRA) + basis_quarter[0][0] * product[column];
		odd = basis_quarter[0][1] * product[8 + column] + basis_quarter[0][3] * product[24 + column]
			+ basis_quarter[0][5] * product[40 + column] + basis_quarter[0][7] * product[56 + column];

		/* The upper and the lower position. */
		pass[column] = finish_column(flat + odd, QUARTER_EXTRA);
		pass[8 + column] = finish_column(flat - odd, QUARTER_EXTRA);
	}

	/* Turns each of the two rows into two samples. */
	for (y = 0; y < 2; y++) {
		line = pass + BLOCK_SIDE * y;
		row = sample + y * stride;
		flat = row_bias(QUARTER_EXTRA) + basis_quarter[0][0] * line[0];
		odd = basis_quarter[0][1] * line[1] + basis_quarter[0][3] * line[3]
			+ basis_quarter[0][5] * line[5] + basis_quarter[0][7] * line[7];

		/* The left and the right sample. */
		row[0] = finish_sample(flat + odd, QUARTER_EXTRA);
		row[1] = finish_sample(flat - odd, QUARTER_EXTRA);
	}
}

/* Computes the samples of a block at half or quarter size. */
static void
reduce_block(
	const int16_t *coefficient,
	const uint16_t *quantizer,
	int size,
	uint8_t *sample,
	ptrdiff_t stride)
{
	int16_t product[ZJPEG_BLOCK_COEFFICIENTS];
	int32_t wide_product[ZJPEG_BLOCK_COEFFICIENTS];
	struct block_extent extent;
	int narrow;

	/* Undoes the quantization and finds out where the coefficients are. */
	narrow = scan_block(coefficient, quantizer, product, &extent);

	/* An unusual block takes the 64-bit sums with the matrix of its size. */
	if (narrow == 0) {
		dequantize_block(coefficient, quantizer, wide_product);

		/* Takes the matrix of the size. */
		if (size == 4)
			transform_wide(wide_product, basis_half, size, HALF_EXTRA, sample, stride);
		else
			transform_wide(wide_product, basis_quarter, size, QUARTER_EXTRA, sample, stride);
		return;
	}

	/* A block with the DC coefficient alone is one flat value. */
	if (extent.varies == 0) {
		fill_flat(product[0], size, sample, stride);
		return;
	}

	/* Runs both passes of the size. */
	if (size == 4)
		transform_half(product, sample, stride);
	else
		transform_quarter(product, sample, stride);
}
