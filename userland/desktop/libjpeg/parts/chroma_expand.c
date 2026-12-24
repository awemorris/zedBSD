/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Spreading the rows of a subsampled component over the full image.
 *
 * ITU-T T.871 (05/2011) clause 9 places the first sample of a component that
 * is halved in a direction half an image sample further on than the first
 * sample of a full component.  An output sample of that direction then lies a
 * quarter of a source step from its nearest source sample and three quarters
 * from the next one, so the triangle methods weigh the two 3 to 1.  The term
 * added before the shift differs between neighbouring outputs, so that exact
 * halves do not all round the same way.
 *
 * Where a neighbour would lie outside the row, the edge sample stands in for
 * it, so the first and the last outputs need no formula of their own.
 */

#include "chroma_expand.h"

#include <stddef.h>

static size_t column_before(size_t column);
static size_t column_after(size_t column, uint32_t width);
static unsigned int column_sum(const uint8_t *near_row, const uint8_t *far_row, size_t column);

/*
 * Chooses the method for one component.
 *
 * The answer depends only on the ratios, the width, the scale and the request
 * for smoothing, so the caller can ask once for each component.
 */
enum zjpeg_expand_method
zjpeg_expand_choose(
	int across,
	int down,
	uint32_t width,
	int image_scale,
	int smooth)
{
	/* Repeats the samples when the application asked for plain repetition. */
	if (smooth == 0)
		return ZJPEG_EXPAND_REPEAT;

	/* Repeats at one eighth, where nothing is mixed. */
	if (image_scale <= 1)
		return ZJPEG_EXPAND_REPEAT;

	/* Mixes downwards only, however few samples the row holds. */
	if (across == 1 && down == 2)
		return ZJPEG_EXPAND_TRIANGLE_V;

	/* Repeats a row that is too short for mixing to the side. */
	if (width <= 2)
		return ZJPEG_EXPAND_REPEAT;

	/* Mixes to the side only. */
	if (across == 2 && down == 1)
		return ZJPEG_EXPAND_TRIANGLE_H;

	/* Mixes in both directions. */
	if (across == 2 && down == 2)
		return ZJPEG_EXPAND_TRIANGLE_HV;

	/* Every other ratio, including an unchanged component, is repeated. */
	return ZJPEG_EXPAND_REPEAT;
}

/*
 * Doubles one row to the side.
 *
 * Each sample gives two outputs, one leaning to its left neighbour and one to
 * its right neighbour.
 */
void
zjpeg_expand_row_h(
	const uint8_t *input,
	uint32_t width,
	uint8_t *output)
{
	size_t column;
	size_t left;
	size_t right;
	unsigned int weighted;

	/* Writes the two outputs of every sample of the row. */
	for (column = 0; column < width; column++) {
		/* Finds the neighbours, staying inside the row. */
		left = column_before(column);
		right = column_after(column, width);

		/* Mixes the sample with each neighbour in the proportion 3 to 1. */
		weighted = 3U * input[column];
		output[2 * column] = (uint8_t)((weighted + input[left] + 1U) >> 2);
		output[2 * column + 1] = (uint8_t)((weighted + input[right] + 2U) >> 2);
	}
}

/*
 * Makes one of the two output rows between two rows of a component.
 *
 * The row to lean towards is the caller's choice of `far_row`; `lower` only
 * selects the rounding.
 */
void
zjpeg_expand_row_v(
	const uint8_t *near_row,
	const uint8_t *far_row,
	uint32_t width,
	int lower,
	uint8_t *output)
{
	unsigned int rounding;
	size_t column;

	/* The upper output row rounds with 1 and the lower one with 2. */
	rounding = 1U;
	if (lower != 0)
		rounding = 2U;

	/* Mixes each sample with the one above or below it. */
	for (column = 0; column < width; column++)
		output[column] = (uint8_t)((3U * near_row[column] + far_row[column] + rounding) >> 2);
}

/*
 * Makes one output row of a component halved in both directions.
 *
 * The rows are first mixed downwards without rounding, then the column sums are
 * mixed to the side, so the result is rounded only once.
 */
void
zjpeg_expand_row_hv(
	const uint8_t *near_row,
	const uint8_t *far_row,
	uint32_t width,
	uint8_t *output)
{
	size_t column;
	size_t left;
	size_t right;
	unsigned int left_sum;
	unsigned int middle_sum;
	unsigned int right_sum;

	/* Writes the two outputs of every column of the row. */
	for (column = 0; column < width; column++) {
		/* Finds the neighbours, staying inside the row. */
		left = column_before(column);
		right = column_after(column, width);

		/* Mixes downwards in this column and in the two beside it. */
		left_sum = column_sum(near_row, far_row, left);
		middle_sum = column_sum(near_row, far_row, column);
		right_sum = column_sum(near_row, far_row, right);

		/* Mixes the sums to the side; the two outputs round differently. */
		output[2 * column] = (uint8_t)((3U * middle_sum + left_sum + 8U) >> 4);
		output[2 * column + 1] = (uint8_t)((3U * middle_sum + right_sum + 7U) >> 4);
	}
}

/*
 * Repeats every sample of one row.
 *
 * A ratio below 1 writes nothing.
 */
void
zjpeg_expand_row_repeat(
	const uint8_t *input,
	uint32_t width,
	int across,
	uint8_t *output)
{
	size_t column;
	size_t position;
	int copy;

	/* Writes each sample `across` times, one after another. */
	position = 0;
	for (column = 0; column < width; column++) {
		for (copy = 0; copy < across; copy++) {
			output[position] = input[column];
			position++;
		}
	}
}

/* Gives the column left of `column`, or `column` itself at the left edge. */
static size_t
column_before(
	size_t column)
{
	/* The first sample stands in for its missing neighbour. */
	if (column == 0)
		return column;

	/* The neighbour inside the row. */
	return column - 1;
}

/* Gives the column right of `column`, or `column` itself at the right edge. */
static size_t
column_after(
	size_t column,
	uint32_t width)
{
	/* The last sample stands in for its missing neighbour. */
	if (column + 1 >= width)
		return column;

	/* The neighbour inside the row. */
	return column + 1;
}

/* Mixes one column of two rows 3 to 1 without rounding, giving 0 to 1020. */
static unsigned int
column_sum(
	const uint8_t *near_row,
	const uint8_t *far_row,
	size_t column)
{
	/* The nearer row counts three times. */
	return 3U * near_row[column] + far_row[column];
}
