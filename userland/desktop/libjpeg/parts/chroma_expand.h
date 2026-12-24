/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Spreading the rows of a subsampled component over the full image.
 *
 * A subsampled sample lies between the image samples it stands for, so a
 * smooth image needs a mix of the nearest sample and its neighbour in the
 * proportion 3 to 1.  These functions do one output row at a time.  The caller
 * holds the component's rows and picks the ones to pass.
 *
 * In all of them `width` is the component's real number of samples in a row,
 * at least 1 and without the samples that fill up the last block.  Nothing
 * past `width` samples of an input is read.  The output does not overlap an
 * input.  No function keeps state or fails.
 */

#ifndef ZJPEG_CHROMA_EXPAND_H
#define ZJPEG_CHROMA_EXPAND_H

#include <stdint.h>

/* How the samples of one component are spread over the output. */
enum zjpeg_expand_method {
	/* Every sample is repeated; also used when nothing has to be spread. */
	ZJPEG_EXPAND_REPEAT,

	/* Mixed with the neighbour to the side. */
	ZJPEG_EXPAND_TRIANGLE_H,

	/* Mixed with the neighbour above or below. */
	ZJPEG_EXPAND_TRIANGLE_V,

	/* Mixed in both directions. */
	ZJPEG_EXPAND_TRIANGLE_HV
};

/*
 * Chooses the method for one component.
 *
 * Input: `across` and `down` are how many output samples and rows one sample
 * covers, at least 1.  `image_scale` is the size of the output in eighths: 8,
 * 4, 2 or 1.  `smooth` is zero when the application asked for plain repetition.
 *
 * Returns a triangle method when the component is halved to the side, downwards
 * or both, `smooth` is set and `image_scale` is more than 1.  The two that mix to
 * the side also need `width` to be more than 2.  Everything else is repeated.
 */
enum zjpeg_expand_method zjpeg_expand_choose(int across, int down, uint32_t width, int image_scale, int smooth);

/*
 * Doubles one row to the side.  ITU-T T.871 (05/2011) clause 9 gives the
 * position of the samples of a halved component.
 *
 * Output: 2 * width samples.  With p the input, and p[-1] and p[width] taken as
 * the first and the last sample:
 *
 *	output[2 * i]     = (3 * p[i] + p[i - 1] + 1) >> 2
 *	output[2 * i + 1] = (3 * p[i] + p[i + 1] + 2) >> 2
 *
 * This holds for every width, including 1 and 2.
 */
void zjpeg_expand_row_h(const uint8_t *input, uint32_t width, uint8_t *output);

/*
 * Makes one of the two output rows that lie between two rows of a component
 * halved downwards.
 *
 * Input: `near_row` is the row the output belongs to.  `far_row` is the row
 * above it when `lower` is zero and the row below it otherwise; at the top and
 * at the bottom of the image it is `near_row` itself.
 *
 * Output: `width` samples, each (3 * near + far + r) >> 2, where r is 1 for the
 * upper of the two rows and 2 for the lower one.
 */
void zjpeg_expand_row_v(const uint8_t *near_row, const uint8_t *far_row, uint32_t width, int lower, uint8_t *output);

/*
 * Makes one output row of a component halved in both directions.
 *
 * Input: `near_row` and `far_row` as for zjpeg_expand_row_v().  Both output
 * rows use the same rounding, so which of them is wanted does not matter.
 *
 * Output: 2 * width samples.  With m[i] = 3 * near[i] + far[i], and m[-1] and
 * m[width] taken as the first and the last of them:
 *
 *	output[2 * i]     = (3 * m[i] + m[i - 1] + 8) >> 4
 *	output[2 * i + 1] = (3 * m[i] + m[i + 1] + 7) >> 4
 *
 * This holds for every width, including 1 and 2.
 */
void zjpeg_expand_row_hv(const uint8_t *near_row, const uint8_t *far_row, uint32_t width, uint8_t *output);

/*
 * Repeats every sample of one row `across` times.
 *
 * Output: width * across samples.  Repeating downwards is the caller's work: it
 * uses the same row again.
 */
void zjpeg_expand_row_repeat(const uint8_t *input, uint32_t width, int across, uint8_t *output);

#endif
