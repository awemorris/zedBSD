/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Spreading the rows of a subsampled component over the full image.
 *
 * The first sample of a component that is halved in a direction lies half an
 * image sample further on than the first sample of a full component.  An
 * output sample of that direction then lies a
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
 * ITU-T T.871 (05/2011) clause 9 gives the position of the samples of a
 * halved component.  Between two neighbouring samples lie two outputs, one leaning to each of
 * them, and they are made together.  The first and the last output have no
 * neighbour on their outer side; with the edge sample standing in for it, both
 * formulas give back the sample itself.
 */
void
zjpeg_expand_row_h(
	const uint8_t *input,
	uint32_t width,
	uint8_t *output)
{
	size_t column;
	unsigned int left;
	unsigned int right;

	/* A row without samples has no outputs. */
	if (width == 0)
		return;

	/* The first output is the first sample. */
	output[0] = input[0];

	/* Writes the two outputs between each pair of neighbours. */
	for (column = 0; column + 1 < width; column++) {
		left = input[column];
		right = input[column + 1];

		/* The right output of the left sample and the left one of the right. */
		output[2 * column + 1] = (uint8_t)((3U * left + right + 2U) >> 2);
		output[2 * column + 2] = (uint8_t)((3U * right + left + 1U) >> 2);
	}

	/* The last output is the last sample. */
	output[2 * column + 1] = input[column];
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
 * Makes one row of a component that is enlarged to twice its width and height.
 *
 * An input sample counts three times as much as its neighbour farther away, down
 * and then across.  Down, each column gives a sum: three times the near sample
 * plus the far sample.  It is not rounded here.
 *
 * Across, every gap between two neighbouring columns holds two output samples.
 * The left is three times the left sum plus the right sum plus 7, the right is
 * three times the right sum plus the left sum plus 8, both divided by 16 and
 * rounded down.  Outside all gaps are the first output sample, four times the
 * first sum plus 8, and the last, four times the last sum plus 7, divided alike.
 *
 * A row of one column has no gap and gives only those two samples.
 *
 * The code follows the steps written above.  The same procedure is also
 * found in libjpeg-turbo 3.1.0 (based on the Independent JPEG Group's
 * software), src/jdsample.c,
 * h2v2_fancy_upsample().
 */
void
zjpeg_expand_row_hv(
	const uint8_t *near_row,
	const uint8_t *far_row,
	uint32_t width,
	uint8_t *output)
{
	size_t column;
	unsigned int left;
	unsigned int right;

	/* A row without columns has no outputs. */
	if (width == 0)
		return;

	/* Writes the output before the first gap, from the first column's sum alone. */
	right = 3U * near_row[0] + far_row[0];
	output[0] = (uint8_t)((4U * right + 8U) >> 4);

	/* Fills each gap; the sum on its right is the one on the left of the next. */
	for (column = 0; column + 1 < width; column++) {
		left = right;
		right = 3U * near_row[column + 1] + far_row[column + 1];
		output[2 * column + 1] = (uint8_t)((3U * left + right + 7U) >> 4);
		output[2 * column + 2] = (uint8_t)((3U * right + left + 8U) >> 4);
	}

	/* Writes the output behind the last gap, from the last column's sum alone. */
	output[2 * column + 1] = (uint8_t)((4U * right + 7U) >> 4);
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
