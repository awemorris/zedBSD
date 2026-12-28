/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The numbers the GPU renderer draws a filtered group's picture with: how far
 * the filter functions spread a picture, the matrix of a color function and
 * the weights of a blur's kernel.  They follow the CPU reference renderer
 * (software.c) step for step, so the two draw alike.  They depend on the
 * filter list only (no Vulkan), so a host test builds them alone.
 */

#ifndef KEILAND_BROWSER_PAINT_LAYER_FILTER_H
#define KEILAND_BROWSER_PAINT_LAYER_FILTER_H

#include "css/css.h"

/* The longest blur (a standard deviation in pixels) and the largest offset of a drop shadow that are drawn. */
#define LAYER_SIGMA_MAX		128.0f
#define LAYER_SHIFT_MAX		16384.0f

/* The most taps of a blur's kernel one pass reads: sixty-four vectors of four weights. */
#define LAYER_KERNEL_TAPS	256

/* The most pixels a texel of a group's picture stands for along an axis. */
#define LAYER_SCALE_MAX		16U

/* The least deviation in texels a picture made small for its blur is blurred by: when there is room for more texels, and when there is not. */
#define LAYER_SCALE_SIGMA	8.0f
#define LAYER_SCALE_SIGMA_LEAST	2.0f

/* The most color functions one pass applies, and the floats each takes (three rows of a matrix with the row's offset, and the alpha's factor). */
#define LAYER_FUNCTIONS		8
#define LAYER_FUNCTION_FLOATS	16

/* The filter functions (layer-filter.c). */
float layer_sigma(float length);
void layer_filter_outset(const struct css_filter *filters, int count, int programs, int *left, int *top, int *right, int *bottom);
uint32_t layer_filter_scale(const struct css_filter *filters, int count, float least);
int layer_filter_is_color(const struct css_filter *filter);
int layer_filter_lead(const struct css_filter *filters, int count);
void layer_filter_function(const struct css_filter *filter, float *out);
int layer_box_blur(float sigma, int boxes[3][2]);
int layer_backdrop_count(const struct css_filter *filters, int count);
int layer_blur_kernel(float sigma, float *weights, int capacity, int *first);

#endif
