/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Converting rows of samples between the color spaces of JPEG files.
 *
 * The inverse transform of ITU-T T.871 (05/2011) clause 7 is evaluated in
 * fixed point with 16 fraction bits.  The corrections that the two color
 * differences make to Y are worked out for every pixel and rounded to whole
 * numbers, halves upwards, then added to Y and limited to the range of a
 * sample.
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
 * The red, green and blue of one pixel, before they are put where an output
 * format wants them.
 */
struct rgb_samples {
	uint8_t red;
	uint8_t green;
	uint8_t blue;
};

static void convert_pixel(uint8_t y, uint8_t cb, uint8_t cr, struct rgb_samples *rgb);
static uint8_t add_correction(uint8_t y, int32_t scaled);
static int32_t floor_shift(int32_t value);

/*
 * Converts one row from YCbCr to RGB.
 *
 * Only the bytes the layout names are written in each pixel.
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
	struct rgb_samples rgb;
	uint8_t *pixel;
	size_t column;

	/* Converts each pixel and places its samples as the layout says. */
	pixel = output;
	for (column = 0; column < width; column++) {
		/* Converts the three samples of this column. */
		convert_pixel(y[column], cb[column], cr[column], &rgb);

		/* Stores the colors at their positions in the pixel. */
		pixel[layout->red] = rgb.red;
		pixel[layout->green] = rgb.green;
		pixel[layout->blue] = rgb.blue;

		/* Makes the byte without color opaque, when the format has one. */
		if (layout->filler >= 0)
			pixel[layout->filler] = SAMPLE_MAX;

		/* Moves to the next pixel. */
		pixel += layout->size;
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
	struct rgb_samples rgb;
	uint8_t *pixel;
	size_t column;

	/* Converts each pixel into four bytes in the order C, M, Y, K. */
	pixel = output;
	for (column = 0; column < width; column++) {
		/* Converts the three color samples of this column. */
		convert_pixel(y[column], cb[column], cr[column], &rgb);

		/* Stores the complements of the colors and copies K. */
		pixel[0] = (uint8_t)(SAMPLE_MAX - rgb.red);
		pixel[1] = (uint8_t)(SAMPLE_MAX - rgb.green);
		pixel[2] = (uint8_t)(SAMPLE_MAX - rgb.blue);
		pixel[3] = k[column];

		/* Moves to the next pixel. */
		pixel += 4;
	}
}

/* Converts one YCbCr sample triple to red, green and blue. */
static void
convert_pixel(
	uint8_t y,
	uint8_t cb,
	uint8_t cr,
	struct rgb_samples *rgb)
{
	int32_t u;
	int32_t v;

	/* Takes the center off the color differences. */
	u = (int32_t)cb - CHROMA_CENTER;
	v = (int32_t)cr - CHROMA_CENTER;

	/* Red depends on the red difference alone. */
	rgb->red = add_correction(y, (int32_t)RED_FROM_CR * v);

	/* Green adds both products first, so that it is rounded only once. */
	rgb->green = add_correction(y, -(int32_t)GREEN_FROM_CB * u - (int32_t)GREEN_FROM_CR * v);

	/* Blue depends on the blue difference alone. */
	rgb->blue = add_correction(y, (int32_t)BLUE_FROM_CB * u);
}

/* Adds a correction in units of 1/65536 to Y and limits the sum to a sample. */
static uint8_t
add_correction(
	uint8_t y,
	int32_t scaled)
{
	int32_t correction;
	int32_t sample;

	/* Rounds the correction to a whole number. */
	correction = floor_shift(scaled + FRACTION_HALF);
	sample = (int32_t)y + correction;

	/* Limits a sum below the range of a sample. */
	if (sample < 0)
		return 0;

	/* Limits a sum above the range of a sample. */
	if (sample > SAMPLE_MAX)
		return SAMPLE_MAX;

	/* The sum is a sample as it is. */
	return (uint8_t)sample;
}

/* Divides by 65536 and rounds down, on every compiler. */
static int32_t
floor_shift(
	int32_t value)
{
	/* A value that is not negative shifts the same way everywhere. */
	if (value >= 0)
		return value >> FRACTION_BITS;

	/* For a negative one, shifts -1 - value, which is not negative, and turns it back. */
	return -1 - ((-1 - value) >> FRACTION_BITS);
}
