/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pixel operations of a filtered SVG element (Filter Effects 1): a
 * picture of premultiplied float RGBA, and what each filter function or
 * primitive does to it.  Nothing here knows of the DOM.
 */

#ifndef KEILAND_BROWSER_SVG_FILTER_H
#define KEILAND_BROWSER_SVG_FILTER_H

/* A picture a filter works on: premultiplied float RGBA, of the filter region alone, the rows one after another. */
struct svg_filter_image {
	float *pixels;
	int width;
	int height;
};

/* Makes a transparent picture of width by height pixels; returns 0 or ENOMEM. */
int svg_filter_image_make(struct svg_filter_image *image, int width, int height);

/* Gives back a picture's pixels (a picture of none is let be). */
void svg_filter_image_free(struct svg_filter_image *image);

/*
 * Blurs a picture by a Gaussian of a standard deviation of each axis, in
 * pixels (none for one of 0 or less); what is past the edges is transparent.
 * Returns 0 or ENOMEM.
 */
int svg_filter_blur(struct svg_filter_image *image, float sigma_x, float sigma_y);

/* Moves a picture by dx and dy pixels (bilinear between them) into another of the same size. */
void svg_filter_offset(const struct svg_filter_image *in, float dx, float dy, struct svg_filter_image *out);

/*
 * Multiplies every pixel's color (not premultiplied) and alpha by a matrix
 * of four rows, each of the four values' factors and an offset, and cuts the
 * result to 0..1.
 */
void svg_filter_matrix(struct svg_filter_image *image, const float rows[4][5]);

/* Puts a picture of the same size over another (premultiplied "over"), as feMerge does. */
void svg_filter_over(struct svg_filter_image *under, const struct svg_filter_image *over);

#endif
