/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Converting rows of samples between the color spaces of JPEG files.
 *
 * The inputs are one row of samples for each component, already spread to the
 * width of the image.  The output is one row of pixels and does not overlap an
 * input.  No function keeps state or fails.
 *
 * Reference: ITU-T T.871 (05/2011) clause 7.
 */

#ifndef ZJPEG_COLOR_CONVERT_H
#define ZJPEG_COLOR_CONVERT_H

#include <stdint.h>

/*
 * The place of each output sample inside one pixel.
 *
 * The caller keeps one for each output format it offers and passes it with
 * every row.  All positions are smaller than `size` and differ from each other.
 */
struct zjpeg_pixel_layout {
	/* The number of bytes in one pixel, 3 or 4. */
	int size;

	/* The byte positions of the three colors. */
	int red;
	int green;
	int blue;

	/*
	 * The byte position of the sample that carries no color, or -1 when a
	 * pixel has none.  It is set to 255, which means opaque when the
	 * application reads it as alpha.
	 */
	int filler;
};

/*
 * Converts one row from YCbCr to RGB.
 *
 * Output: width * layout->size bytes.  With u = cb - 128, v = cr - 128, >>
 * rounding down, and every result limited to 0..255:
 *
 *	red   = y + ((91881 * v + 32768) >> 16)
 *	green = y + ((-22554 * u - 46802 * v + 32768) >> 16)
 *	blue  = y + ((116130 * u + 32768) >> 16)
 */
void zjpeg_color_ycc_to_rgb(const uint8_t *y, const uint8_t *cb, const uint8_t *cr, uint32_t width, const struct zjpeg_pixel_layout *layout, uint8_t *output);

/*
 * Converts one row from YCCK to CMYK.
 *
 * Output: width * 4 bytes in the order C, M, Y, K.  The first three are 255
 * minus the red, green and blue of zjpeg_color_ycc_to_rgb(), and K is copied.
 * Files written with inverted samples stay inverted.
 */
void zjpeg_color_ycck_to_cmyk(const uint8_t *y, const uint8_t *cb, const uint8_t *cr, const uint8_t *k, uint32_t width, uint8_t *output);

/*
 * Converts one row from RGB to gray.
 *
 * Output: width bytes, each
 *
 *	(19595 * red + 38470 * green + 7471 * blue + 32768) >> 16
 *
 * The three factors add up to 65536, so every result is a sample as it is.
 */
void zjpeg_color_rgb_to_gray(const uint8_t *red, const uint8_t *green, const uint8_t *blue, uint32_t width, uint8_t *output);

#endif
