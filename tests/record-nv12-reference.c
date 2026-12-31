/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CPU's NV12 of a picture, which the recording's GPU pass is checked
 * against.  The columns and rows past the visible size repeat the last one,
 * a chroma sample is the average of the 2x2 pixels it covers.
 *
 * Values referenced: ITU-R BT.709 (luma weights 0.2126 0.7152 0.0722 and the
 * colour difference scales 1.8556 and 1.5748), limited range 8 bit codes.
 */

#include "tests/record-nv12-reference.h"

static void reference_pixel(const struct record_nv12_picture *picture, uint32_t column, uint32_t row, double colour[3]);
static double reference_luma(const double colour[3]);
static uint8_t reference_byte(double value);

/*
 * Writes the expected luma plane (coded_width by coded_height) and chroma
 * plane (coded_width by coded_height / 2) of a picture, rows without padding.
 */
void
record_nv12_expected(
	const struct record_nv12_picture *picture,
	uint32_t coded_width,
	uint32_t coded_height,
	uint8_t *luma,
	uint8_t *chroma)
{
	double colour[3];
	double sum[3];
	double weighted;
	uint32_t column;
	uint32_t row;
	uint32_t source_column;
	uint32_t source_row;
	uint32_t across;
	uint32_t down;
	unsigned channel;

	/* Each luma byte is one pixel's, the last column and row repeated. */
	for (row = 0U; row < coded_height; row++) {
		for (column = 0U; column < coded_width; column++) {
			source_column = column;
			if (source_column >= picture->width)
				source_column = picture->width - 1U;
			source_row = row;
			if (source_row >= picture->height)
				source_row = picture->height - 1U;
			reference_pixel(picture, source_column, source_row, colour);
			weighted = reference_luma(colour);
			luma[(size_t)row * coded_width + column] = reference_byte(16.0 + 219.0 * weighted);
		}
	}

	/* Each chroma pair is the average of the four pixels it covers. */
	for (row = 0U; row < coded_height / 2U; row++) {
		for (column = 0U; column < coded_width / 2U; column++) {
			source_column = column;
			if (source_column >= picture->width / 2U)
				source_column = picture->width / 2U - 1U;
			source_row = row;
			if (source_row >= picture->height / 2U)
				source_row = picture->height / 2U - 1U;
			sum[0] = 0.0;
			sum[1] = 0.0;
			sum[2] = 0.0;
			for (down = 0U; down < 2U; down++) {
				for (across = 0U; across < 2U; across++) {
					reference_pixel(picture, 2U * source_column + across, 2U * source_row + down, colour);
					for (channel = 0U; channel < 3U; channel++)
						sum[channel] += colour[channel] / 4.0;
				}
			}
			weighted = reference_luma(sum);
			chroma[(size_t)row * coded_width + 2U * column] = reference_byte(128.0 + 224.0 * (sum[2] - weighted) / 1.8556);
			chroma[(size_t)row * coded_width + 2U * column + 1U] = reference_byte(128.0 + 224.0 * (sum[0] - weighted) / 1.5748);
		}
	}
}

/*
 * Compares a plane the GPU wrote (pitch bytes a row) with the expected one
 * (width bytes a row), adding to the difference found so far.
 */
void
record_nv12_compare(
	const uint8_t *seen,
	size_t pitch,
	const uint8_t *expected,
	uint32_t width,
	uint32_t rows,
	unsigned plane,
	struct record_nv12_difference *difference)
{
	uint32_t column;
	uint32_t row;
	int apart;

	/* Every byte of the plane. */
	for (row = 0U; row < rows; row++) {
		for (column = 0U; column < width; column++) {
			apart = (int)seen[(size_t)row * pitch + column] - (int)expected[(size_t)row * width + column];
			if (apart < 0)
				apart = -apart;
			if ((unsigned)apart > difference->worst)
				difference->worst = (unsigned)apart;
			if ((unsigned)apart <= RECORD_NV12_TOLERANCE)
				continue;

			/* The first byte past the tolerance is reported. */
			if (difference->over == 0U) {
				difference->plane = plane;
				difference->column = column;
				difference->row = row;
			}
			difference->over++;
		}
	}
}

/* Reads one pixel as R, G and B from 0 to 1. */
static void
reference_pixel(
	const struct record_nv12_picture *picture,
	uint32_t column,
	uint32_t row,
	double colour[3])
{
	const uint8_t *pixel;

	/* The pixel's bytes, whichever order its red and blue are in. */
	pixel = picture->pixels + (size_t)row * picture->stride + (size_t)column * 4U;
	if (picture->bgra) {
		colour[0] = pixel[2] / 255.0;
		colour[2] = pixel[0] / 255.0;
	} else {
		colour[0] = pixel[0] / 255.0;
		colour[2] = pixel[2] / 255.0;
	}
	colour[1] = pixel[1] / 255.0;
}

/* The luma of a colour whose channels run from 0 to 1. */
static double
reference_luma(
	const double colour[3])
{
	double weighted;

	/* The channels by the eye's weights. */
	weighted = 0.2126 * colour[0] + 0.7152 * colour[1] + 0.0722 * colour[2];

	/* From 0 to 1, as the channels are. */
	return weighted;
}

/* Rounds a value of the 0 to 255 range to the nearest byte. */
static uint8_t
reference_byte(
	double value)
{
	/* The colour differences can reach just past the range. */
	if (value < 0.0)
		return 0U;
	if (value > 255.0)
		return 255U;

	/* Rounds to the nearest code. */
	return (uint8_t)(value + 0.5);
}
