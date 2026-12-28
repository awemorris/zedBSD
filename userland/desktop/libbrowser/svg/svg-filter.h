/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pixel operations of a filtered SVG element (Filter Effects 1): a
 * picture of premultiplied float RGBA, and what each filter function or
 * primitive does to it.  Nothing here knows of the DOM (only a CSS filter
 * function's numbers).
 */

#ifndef KEILAND_BROWSER_SVG_FILTER_H
#define KEILAND_BROWSER_SVG_FILTER_H

#include "css/css.h"

/* A picture a filter works on: premultiplied float RGBA, of the filter region alone, the rows one after another. */
struct svg_filter_image {
	float *pixels;
	int width;
	int height;
};

/* How two pictures are put together (feComposite's operator). */
enum svg_filter_composite_kind {
	SVG_FILTER_OVER,
	SVG_FILTER_IN,
	SVG_FILTER_OUT,
	SVG_FILTER_ATOP,
	SVG_FILTER_XOR,
	SVG_FILTER_LIGHTER,
	SVG_FILTER_ARITHMETIC
};

/* How two colors are blended (feBlend's mode). */
enum svg_filter_blend_kind {
	SVG_FILTER_NORMAL,
	SVG_FILTER_MULTIPLY,
	SVG_FILTER_SCREEN,
	SVG_FILTER_DARKEN,
	SVG_FILTER_LIGHTEN
};

/* The kinds of a channel's transfer function (feFuncR and its like). */
enum svg_filter_transfer_kind {
	SVG_FILTER_IDENTITY,
	SVG_FILTER_TABLE,
	SVG_FILTER_DISCRETE,
	SVG_FILTER_LINEAR,
	SVG_FILTER_GAMMA
};

/* The most values a table or discrete transfer keeps. */
#define SVG_FILTER_TABLE_MAX	256

/* The transfer function of one channel: its kind and the numbers it takes. */
struct svg_filter_transfer {
	enum svg_filter_transfer_kind kind;
	float values[SVG_FILTER_TABLE_MAX];
	int count;
	float slope;
	float intercept;
	float amplitude;
	float exponent;
	float offset;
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

/*
 * The weights of svg_filter_blur's pass along an axis, for a renderer that
 * blurs as it does: the kernel's taps, the first one's offset from the pixel
 * in *first, or 0 when the deviation blurs nothing.  A count over capacity
 * writes no weights (the caller blurs a smaller picture).
 */
int svg_filter_kernel_weights(float sigma, float *weights, int capacity, int *first);

/* Moves a picture by dx and dy pixels (bilinear between them) into another of the same size. */
void svg_filter_offset(const struct svg_filter_image *in, float dx, float dy, struct svg_filter_image *out);

/*
 * Multiplies every pixel's color (not premultiplied) and alpha by a matrix
 * of four rows, each of the four values' factors and an offset, and cuts the
 * result to 0..1.
 */
void svg_filter_matrix(struct svg_filter_image *image, const float rows[4][5]);

/* Applies a CSS color function (not a blur, a shadow or a url) to a picture. */
void svg_filter_function(struct svg_filter_image *image, const struct css_filter *function);

/* Puts a picture of the same size over another (premultiplied "over"), as feMerge does. */
void svg_filter_over(struct svg_filter_image *under, const struct svg_filter_image *over);

/* Fills the pixels of a box (left, top, right, bottom) with a color (not premultiplied r, g, b, a); the rest is transparent. */
void svg_filter_flood(struct svg_filter_image *out, const float color[4], const int box[4]);

/* Clears every pixel outside a box (left, top, right, bottom). */
void svg_filter_crop(struct svg_filter_image *image, const int box[4]);

/*
 * Puts in and in2 (premultiplied, of out's size) together into out by an
 * operator; the arithmetic one takes k1*in*in2 + k2*in + k3*in2 + k4.
 */
void svg_filter_composite(const struct svg_filter_image *in, const struct svg_filter_image *in2, enum svg_filter_composite_kind operation, const float k[4], struct svg_filter_image *out);

/* Blends in over in2 (premultiplied, of out's size) into out. */
void svg_filter_blend(const struct svg_filter_image *in, const struct svg_filter_image *in2, enum svg_filter_blend_kind mode, struct svg_filter_image *out);

/* Passes each channel of every pixel's color (not premultiplied) and alpha through its function (r, g, b, a). */
void svg_filter_transfer_channels(struct svg_filter_image *image, const struct svg_filter_transfer functions[4]);

/*
 * Lays a drop shadow under a picture: its coverage in a color (not
 * premultiplied r, g, b, a), blurred by the deviations and moved, with the
 * picture over it.  Returns 0 or ENOMEM.
 */
int svg_filter_shadow(struct svg_filter_image *image, const float color[4], float sigma_x, float sigma_y, float dx, float dy);

/* Turns a picture's colors from sRGB into linearRGB, or back. */
void svg_filter_to_linear(struct svg_filter_image *image);
void svg_filter_to_srgb(struct svg_filter_image *image);

/* One sRGB channel's value in linearRGB. */
float svg_filter_linear_of(float value);

#endif
