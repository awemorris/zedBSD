/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Converting rows of samples between the color spaces of JPEG files.
 *
 * The inverse of the color transform of JFIF is evaluated in
 * fixed point with 16 fraction bits.  The corrections that the two color
 * differences make to Y are worked out for every pixel and rounded to whole
 * numbers, halves upwards, then added to Y and limited to the range of a
 * sample.  The shape of an output pixel does not change along a row, so it is
 * looked at once and not for every pixel.
 *
 * The other direction, red, green and blue to the Y of the same clause, is
 * used to make a gray picture of a file that holds red, green and blue.
 */

#include "color_convert.h"

#include <stddef.h>

/*
 * The factors of clause 7 times 65536, rounded to whole numbers.  The two of
 * green are first taken to five decimal places, 0.34414 and 0.71414.
 */
#define RED_FROM_CR 91881	/* 1.402 */
#define GREEN_FROM_CB 22554	/* 0.34414 */
#define GREEN_FROM_CR 46802	/* 0.71414 */
#define BLUE_FROM_CB 116130	/* 1.772 */

/* The number of fraction bits of the factors, and one half in that unit. */
#define FRACTION_BITS 16
#define FRACTION_HALF 32768

/* The value of a color difference that means no color. */
#define CHROMA_CENTER 128

/* The largest value of an 8-bit sample. */
#define SAMPLE_MAX 255

/*
 * A number larger than any correction in either direction (at most 227),
 * added to a correction before its shift and taken off Y first, so that
 * nothing negative is shifted.
 */
#define CORRECTION_LIFT 256

/*
 * Each correction gathered into one constant and the products of the two
 * differences as they are stored, 0 to 255: the factors times -128, one half
 * and the lift in units of 1/65536.  For every Cb and Cr the sum of the
 * constant and the products is positive and below 2^31.
 */
#define RED_BIAS (FRACTION_HALF - RED_FROM_CR * CHROMA_CENTER + (CORRECTION_LIFT << FRACTION_BITS))
#define GREEN_BIAS (FRACTION_HALF + (GREEN_FROM_CB + GREEN_FROM_CR) * CHROMA_CENTER + (CORRECTION_LIFT << FRACTION_BITS))
#define BLUE_BIAS (FRACTION_HALF - BLUE_FROM_CB * CHROMA_CENTER + (CORRECTION_LIFT << FRACTION_BITS))

/*
 * The weights of red, green and blue in Y (ITU-T T.871 (05/2011) clause 7,
 * the weights of ITU-R BT.601) times 65536, rounded to whole numbers.  They
 * add up to 65536.
 */
#define GRAY_FROM_RED 19595U	/* 0.299 */
#define GRAY_FROM_GREEN 38470U	/* 0.587 */
#define GRAY_FROM_BLUE 7471U	/* 0.114 */

/*
 * The red, green and blue of one pixel, already limited to the range of a
 * sample, before they are put where an output format wants them.  Before the
 * limit a level lies between -227 and 480, so 16 bits hold it; the narrow
 * type lets a compiler work on more pixels of a row at once.
 */
struct rgb_levels {
	int16_t red;
	int16_t green;
	int16_t blue;
};

static inline void convert_pixel(uint8_t y, uint8_t cb, uint8_t cr, struct rgb_levels *rgb);
static inline int16_t limit_level(int16_t level);

/*
 * Converts one row from YCbCr to RGB (ITU-T T.871 (05/2011) clause 7).
 *
 * Only the bytes the layout names are written in each pixel.  The pixel has 3
 * bytes, or 4 with or without a byte that carries no color; each of the three
 * has its own loop with a fixed step.
 */
void
zjpeg_color_ycc_to_rgb(
	const uint8_t *y,
	const uint8_t *cb,
	const uint8_t *cr,
	uint32_t width,
	const struct zjpeg_pixel_layout *layout,
	uint8_t *output)
{
	struct rgb_levels rgb;
	uint8_t *red;
	uint8_t *green;
	uint8_t *blue;
	uint8_t *filler;
	size_t column;

	/* An empty row needs no positions inside the output. */
	if (width == 0)
		return;

	/* The place of each color in the first pixel; later pixels are indexed. */
	red = output + layout->red;
	green = output + layout->green;
	blue = output + layout->blue;

	/* Picks the loop of the shape of the pixel. */
	if (layout->size == 3) {
		/* Converts each pixel of three colors. */
		for (column = 0; column < width; column++) {
			convert_pixel(y[column], cb[column], cr[column], &rgb);
			red[3 * column] = (uint8_t)rgb.red;
			green[3 * column] = (uint8_t)rgb.green;
			blue[3 * column] = (uint8_t)rgb.blue;
		}
	} else if (layout->filler >= 0) {
		/* Converts each pixel and makes its fourth byte opaque. */
		filler = output + layout->filler;
		for (column = 0; column < width; column++) {
			convert_pixel(y[column], cb[column], cr[column], &rgb);
			red[4 * column] = (uint8_t)rgb.red;
			green[4 * column] = (uint8_t)rgb.green;
			blue[4 * column] = (uint8_t)rgb.blue;
			filler[4 * column] = SAMPLE_MAX;
		}
	} else {
		/* Converts each pixel and leaves its fourth byte as it is. */
		for (column = 0; column < width; column++) {
			convert_pixel(y[column], cb[column], cr[column], &rgb);
			red[4 * column] = (uint8_t)rgb.red;
			green[4 * column] = (uint8_t)rgb.green;
			blue[4 * column] = (uint8_t)rgb.blue;
		}
	}
}

/*
 * Converts one row from YCCK to CMYK.
 *
 * C, M and Y are the complements of the red, green and blue that the first
 * three samples stand for.  K is passed through.
 */
void
zjpeg_color_ycck_to_cmyk(
	const uint8_t *y,
	const uint8_t *cb,
	const uint8_t *cr,
	const uint8_t *k,
	uint32_t width,
	uint8_t *output)
{
	struct rgb_levels rgb;
	size_t column;

	/* Converts each pixel into four bytes in the order C, M, Y, K. */
	for (column = 0; column < width; column++) {
		/* Converts the three color samples of this column. */
		convert_pixel(y[column], cb[column], cr[column], &rgb);

		/* Stores the complements of the colors and copies K. */
		output[4 * column] = (uint8_t)(SAMPLE_MAX - rgb.red);
		output[4 * column + 1] = (uint8_t)(SAMPLE_MAX - rgb.green);
		output[4 * column + 2] = (uint8_t)(SAMPLE_MAX - rgb.blue);
		output[4 * column + 3] = k[column];
	}
}

/*
 * Converts one row from RGB to gray.
 */
void
zjpeg_color_rgb_to_gray(
	const uint8_t *red,
	const uint8_t *green,
	const uint8_t *blue,
	uint32_t width,
	uint8_t *output)
{
	uint32_t weighted;
	size_t column;

	/*
	 * Weighs the three samples and rounds.  The weights add up to 65536, so
	 * the result never leaves the range of a sample.
	 */
	for (column = 0; column < width; column++) {
		weighted = GRAY_FROM_RED * red[column] + GRAY_FROM_GREEN * green[column] + GRAY_FROM_BLUE * blue[column];
		output[column] = (uint8_t)((weighted + FRACTION_HALF) >> FRACTION_BITS);
	}
}

/* Converts one YCbCr sample triple to red, green and blue. */
static inline void
convert_pixel(
	uint8_t y,
	uint8_t cb,
	uint8_t cr,
	struct rgb_levels *rgb)
{
	int32_t base;

	/* Y with the lift of the corrections taken off. */
	base = (int32_t)y - CORRECTION_LIFT;

	/*
	 * Red depends on the red difference alone, blue on the blue one, and
	 * green adds both products first, so that it is rounded only once.  The
	 * sums are positive, so the shifts round down on every compiler.
	 */
	rgb->red = (int16_t)(base + ((RED_FROM_CR * (int32_t)cr + RED_BIAS) >> FRACTION_BITS));
	rgb->green = (int16_t)(base + ((GREEN_BIAS - GREEN_FROM_CB * (int32_t)cb - GREEN_FROM_CR * (int32_t)cr) >> FRACTION_BITS));
	rgb->blue = (int16_t)(base + ((BLUE_FROM_CB * (int32_t)cb + BLUE_BIAS) >> FRACTION_BITS));

	/*
	 * Most pixels need no limit, which one test finds: converted to unsigned
	 * 16-bit numbers, a level below 0 has its top bits set and one above 255
	 * has a bit set above the eighth, so the OR of the three is above 255
	 * exactly when one of them is out of range.
	 */
	if (((uint16_t)rgb->red | (uint16_t)rgb->green | (uint16_t)rgb->blue) > SAMPLE_MAX) {
		rgb->red = limit_level(rgb->red);
		rgb->green = limit_level(rgb->green);
		rgb->blue = limit_level(rgb->blue);
	}
}

/* Limits a level to the range of a sample. */
static inline int16_t
limit_level(
	int16_t level)
{
	/* Black below the range. */
	if (level < 0)
		return 0;

	/* White above the range. */
	if (level > SAMPLE_MAX)
		return SAMPLE_MAX;

	/* The level is a sample as it is. */
	return level;
}
