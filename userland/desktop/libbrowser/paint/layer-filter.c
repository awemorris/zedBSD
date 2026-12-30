/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The numbers of a filtered group's picture (layer-filter.h), taken from the
 * filter effects module as the CPU reference renderer takes them.
 */

#include "paint/layer-filter.h"

#include "svg/svg-filter-program.h"

#include <math.h>

/* The widest kernel a standard deviation of the most gives: three boxes of the size of the largest, less two. */
#define KERNEL_WORK	768

/*
 * Takes a blur's length as the standard deviation it is drawn with: none for a
 * negative one or one not a number, at most the largest.
 */
float
layer_sigma(
	float length)
{
	/* A length that is not above zero (a negative one, or not a number, which no comparison holds for) blurs nothing. */
	if (!(length > 0.0f))
		return 0.0f;

	/* A longer one looks the same as the largest. */
	if (length > LAYER_SIGMA_MAX)
		return LAYER_SIGMA_MAX;

	/* Succeeded: the deviation. */
	return length;
}

/*
 * Finds how far the filter functions spread a group's pixels past its
 * rectangle, in whole pixels on each side: a blur by three standard
 * deviations, a drop shadow by its offset and its blur's, a url()'s program by
 * what it grows (programs is nonzero when url()'s programs run).
 */
void
layer_filter_outset(
	const struct css_filter *filters,
	int count,
	int programs,
	int *left,
	int *top,
	int *right,
	int *bottom)
{
	float reach;
	float shift_x;
	float shift_y;
	int index;

	/* Nothing is spread yet. */
	*left = 0;
	*top = 0;
	*right = 0;
	*bottom = 0;

	/* Each function adds what it reaches. */
	for (index = 0; index < count; index++) {
		if (filters[index].kind == CSS_FILTER_URL && filters[index].program != NULL && programs) {
			/* A program's growth is kept within a limit when it is made. */
			*left += (int)ceilf(filters[index].program->grow[0]);
			*top += (int)ceilf(filters[index].program->grow[1]);
			*right += (int)ceilf(filters[index].program->grow[2]);
			*bottom += (int)ceilf(filters[index].program->grow[3]);
		} else if (filters[index].kind == CSS_FILTER_BLUR) {
			reach = ceilf(3.0f * layer_sigma(filters[index].amount));
			*left += (int)reach;
			*top += (int)reach;
			*right += (int)reach;
			*bottom += (int)reach;
		} else if (filters[index].kind == CSS_FILTER_DROP_SHADOW) {
			reach = 3.0f * layer_sigma(filters[index].blur);
			shift_x = fabsf(filters[index].dx);
			shift_y = fabsf(filters[index].dy);

			/* An offset past the limit (or not a number) is off any screen: it grows nothing. */
			if (!(shift_x < LAYER_SHIFT_MAX && shift_y < LAYER_SHIFT_MAX))
				continue;

			/* The shadow reaches each side by its blur less the offset away from it. */
			if (reach - filters[index].dx > 0.0f)
				*left += (int)ceilf(reach - filters[index].dx);
			if (reach + filters[index].dx > 0.0f)
				*right += (int)ceilf(reach + filters[index].dx);
			if (reach - filters[index].dy > 0.0f)
				*top += (int)ceilf(reach - filters[index].dy);
			if (reach + filters[index].dy > 0.0f)
				*bottom += (int)ceilf(reach + filters[index].dy);
		}
	}
}

/*
 * Finds how many pixels a texel of a filtered group's picture may stand for
 * along an axis (a power of two, 1 for a picture of a texel a pixel): what a
 * wide blur leaves needs few texels to draw, and the passes over them cost
 * the square of that less.  The widest blur keeps a deviation of at least
 * least texels.
 */
uint32_t
layer_filter_scale(
	const struct css_filter *filters,
	int count,
	float least)
{
	uint32_t scale;
	float widest;
	float sigma;
	int index;

	/* The widest blur of the list, which everything the group draws goes through. */
	widest = 0.0f;
	for (index = 0; index < count && index < CSS_FILTERS; index++) {
		if (filters[index].kind != CSS_FILTER_BLUR)
			continue;
		sigma = layer_sigma(filters[index].amount);
		if (sigma > widest)
			widest = sigma;
	}

	/* Twice as few texels as long as the blur is still wide in them. */
	scale = 1U;
	while (scale < LAYER_SCALE_MAX && widest >= least * 2.0f * (float)scale)
		scale *= 2U;

	/* Succeeded: the scale. */
	return scale;
}

/* Tells whether a filter function only changes the colors of a pixel (and an opacity's alpha), as a color function does. */
int
layer_filter_is_color(
	const struct css_filter *filter)
{
	/* The functions that are neither a blur, a shadow nor a url. */
	if (filter->kind == CSS_FILTER_BLUR || filter->kind == CSS_FILTER_DROP_SHADOW || filter->kind == CSS_FILTER_URL)
		return 0;

	/* Succeeded: a color function. */
	return 1;
}

/*
 * Counts the filters of a list up to the last that is not a color function
 * (a blur or a drop shadow): the ones drawn into a picture of their own.  The
 * color functions after them are applied as the picture is composed, so a
 * picture does not depend on them (a url, which draws nothing, counts with
 * whichever it is next to).  The composition applies LAYER_FUNCTIONS of them
 * at most, and the ones before those lead too.
 */
int
layer_filter_lead(
	const struct css_filter *filters,
	int count)
{
	int colors;
	int end;

	/* Back from the end past the color functions and the urls without a program. */
	end = count;
	if (end > CSS_FILTERS)
		end = CSS_FILTERS;
	colors = 0;
	while (end > 0) {
		if (layer_filter_is_color(&filters[end - 1])) {
			/* As many color functions as the composition applies. */
			if (colors >= LAYER_FUNCTIONS)
				break;
			colors++;
		} else if (filters[end - 1].kind != CSS_FILTER_URL || filters[end - 1].program != NULL) {
			break;
		}
		end--;
	}

	/* Succeeded: how many lead. */
	return end;
}

/*
 * Gives the matrix and offsets of a color function (a filter that is not a
 * blur, a drop shadow or a url) in the 16 floats the composition's shader
 * reads: the rows of red, green and blue each as three factors and an offset,
 * then the factor the alpha is scaled by in the first.  Each result is cut to
 * 0..1 by the shader after the function, as the CPU renderer does.
 */
void
layer_filter_function(
	const struct css_filter *filter,
	float *out)
{
	float matrix[9];
	float offset[3];
	float amount;
	float mixed;
	float cosine;
	float sine;
	float factor;
	int index;

	/* The identity, with no offset and the alpha as it is. */
	matrix[0] = 1.0f; matrix[1] = 0.0f; matrix[2] = 0.0f;
	matrix[3] = 0.0f; matrix[4] = 1.0f; matrix[5] = 0.0f;
	matrix[6] = 0.0f; matrix[7] = 0.0f; matrix[8] = 1.0f;
	offset[0] = 0.0f;
	offset[1] = 0.0f;
	offset[2] = 0.0f;
	factor = 1.0f;
	amount = filter->amount;

	/* A grayscale or a sepia of an amount past 1 is the whole of it. */
	if (filter->kind == CSS_FILTER_GRAYSCALE || filter->kind == CSS_FILTER_SEPIA) {
		if (amount > 1.0f)
			amount = 1.0f;
		mixed = 1.0f - amount;
		if (filter->kind == CSS_FILTER_GRAYSCALE) {
			matrix[0] = 0.2126f + 0.7874f * mixed; matrix[1] = 0.7152f - 0.7152f * mixed; matrix[2] = 0.0722f - 0.0722f * mixed;
			matrix[3] = 0.2126f - 0.2126f * mixed; matrix[4] = 0.7152f + 0.2848f * mixed; matrix[5] = 0.0722f - 0.0722f * mixed;
			matrix[6] = 0.2126f - 0.2126f * mixed; matrix[7] = 0.7152f - 0.7152f * mixed; matrix[8] = 0.0722f + 0.9278f * mixed;
		} else {
			matrix[0] = 0.393f + 0.607f * mixed; matrix[1] = 0.769f - 0.769f * mixed; matrix[2] = 0.189f - 0.189f * mixed;
			matrix[3] = 0.349f - 0.349f * mixed; matrix[4] = 0.686f + 0.314f * mixed; matrix[5] = 0.168f - 0.168f * mixed;
			matrix[6] = 0.272f - 0.272f * mixed; matrix[7] = 0.534f - 0.534f * mixed; matrix[8] = 0.131f + 0.869f * mixed;
		}
	} else if (filter->kind == CSS_FILTER_SATURATE) {
		matrix[0] = 0.213f + 0.787f * amount; matrix[1] = 0.715f - 0.715f * amount; matrix[2] = 0.072f - 0.072f * amount;
		matrix[3] = 0.213f - 0.213f * amount; matrix[4] = 0.715f + 0.285f * amount; matrix[5] = 0.072f - 0.072f * amount;
		matrix[6] = 0.213f - 0.213f * amount; matrix[7] = 0.715f - 0.715f * amount; matrix[8] = 0.072f + 0.928f * amount;
	} else if (filter->kind == CSS_FILTER_HUE_ROTATE) {
		cosine = cosf(amount * 3.14159265f / 180.0f);
		sine = sinf(amount * 3.14159265f / 180.0f);
		matrix[0] = 0.213f + cosine * 0.787f - sine * 0.213f; matrix[1] = 0.715f - cosine * 0.715f - sine * 0.715f; matrix[2] = 0.072f - cosine * 0.072f + sine * 0.928f;
		matrix[3] = 0.213f - cosine * 0.213f + sine * 0.143f; matrix[4] = 0.715f + cosine * 0.285f + sine * 0.140f; matrix[5] = 0.072f - cosine * 0.072f - sine * 0.283f;
		matrix[6] = 0.213f - cosine * 0.213f - sine * 0.787f; matrix[7] = 0.715f - cosine * 0.715f + sine * 0.715f; matrix[8] = 0.072f + cosine * 0.928f + sine * 0.072f;
	} else if (filter->kind == CSS_FILTER_INVERT) {
		/* The color kept by one less the amount and its opposite by the amount: (1 - 2 amount) c + amount. */
		if (amount > 1.0f)
			amount = 1.0f;
		matrix[0] = 1.0f - 2.0f * amount;
		matrix[4] = 1.0f - 2.0f * amount;
		matrix[8] = 1.0f - 2.0f * amount;
		offset[0] = amount;
		offset[1] = amount;
		offset[2] = amount;
	} else if (filter->kind == CSS_FILTER_BRIGHTNESS) {
		matrix[0] = amount;
		matrix[4] = amount;
		matrix[8] = amount;
	} else if (filter->kind == CSS_FILTER_CONTRAST) {
		/* (c - 0.5) amount + 0.5. */
		matrix[0] = amount;
		matrix[4] = amount;
		matrix[8] = amount;
		offset[0] = 0.5f - 0.5f * amount;
		offset[1] = 0.5f - 0.5f * amount;
		offset[2] = 0.5f - 0.5f * amount;
	} else if (filter->kind == CSS_FILTER_OPACITY) {
		/* The colors stay; the alpha is scaled, by at most 1. */
		factor = amount > 1.0f ? 1.0f : amount;
	}

	/* The three rows with their offsets, then the alpha's factor. */
	for (index = 0; index < 3; index++) {
		out[4 * index] = matrix[3 * index];
		out[4 * index + 1] = matrix[3 * index + 1];
		out[4 * index + 2] = matrix[3 * index + 2];
		out[4 * index + 3] = offset[index];
	}
	out[12] = factor;
	out[13] = 0.0f;
	out[14] = 0.0f;
	out[15] = 0.0f;
}

/*
 * Finds the three box blurs a standard deviation is drawn with (the CPU renderer's): the pixels each reaches on its
 * left and on its right (boxes[box][0] and [1]).  Odd sizes are centred; even ones are two off centre each way and one
 * a pixel wider.  Returns the size of the boxes, or 0 when the deviation blurs nothing.
 */
int
layer_box_blur(
	float sigma,
	int boxes[3][2])
{
	int size;
	int box;

	/* A deviation is taken as the renderer draws it. */
	sigma = layer_sigma(sigma);
	size = (int)floorf(sigma * 3.0f * 2.5066283f / 4.0f + 0.5f);
	if (size < 2)
		return 0;

	/* Odd sizes are centred, even ones are two off centre each way and one a pixel wider. */
	if (size % 2 != 0) {
		for (box = 0; box < 3; box++) {
			boxes[box][0] = (size - 1) / 2;
			boxes[box][1] = (size - 1) / 2;
		}
	} else {
		boxes[0][0] = size / 2;
		boxes[0][1] = size / 2 - 1;
		boxes[1][0] = size / 2 - 1;
		boxes[1][1] = size / 2;
		boxes[2][0] = size / 2;
		boxes[2][1] = size / 2;
	}

	/* Succeeded: the boxes. */
	return size;
}

/*
 * Counts the filter functions of a backdrop that change what it shows: a blur of any size that blurs, and the color
 * functions.  An opacity, a drop shadow and a url do nothing to a backdrop (it is opaque), as the CPU renderer draws it.
 */
int
layer_backdrop_count(
	const struct css_filter *filters,
	int count)
{
	int boxes[3][2];
	int used;
	int index;

	used = 0;
	for (index = 0; index < count && index < CSS_FILTERS; index++) {
		if (filters[index].kind == CSS_FILTER_URL || filters[index].kind == CSS_FILTER_DROP_SHADOW || filters[index].kind == CSS_FILTER_OPACITY)
			continue;
		if (filters[index].kind == CSS_FILTER_BLUR && layer_box_blur(filters[index].amount, boxes) == 0)
			continue;
		used++;
	}

	/* Succeeded: how many change it. */
	return used;
}

/*
 * Makes the weights of the kernel of a blur of a standard deviation, as one
 * pass reads them: the three box blurs the CPU renderer runs along an axis,
 * made one by laying their windows over each other.  A pixel's result is the
 * sum of weights[i] times the pixel at the offset first + i from it.  Returns
 * the number of taps (the weights are written when it is no more than
 * capacity, and they add up to 1), or 0 when the deviation blurs nothing.
 */
int
layer_blur_kernel(
	float sigma,
	float *weights,
	int capacity,
	int *first)
{
	double counts[KERNEL_WORK];
	double next[KERNEL_WORK];
	double total;
	int boxes[3][2];
	int width;
	int box;
	int index;
	int offset;

	/* The size of the three boxes. */
	if (layer_box_blur(sigma, boxes) == 0)
		return 0;

	/* The windows laid over each other: the counts of ways to reach each offset, window after window. */
	width = 1;
	counts[0] = 1.0;
	*first = 0;
	for (box = 0; box < 3; box++) {
		for (index = 0; index < width + boxes[box][0] + boxes[box][1]; index++)
			next[index] = 0.0;
		for (index = 0; index < width; index++) {
			for (offset = 0; offset <= boxes[box][0] + boxes[box][1]; offset++)
				next[index + offset] += counts[index];
		}
		width += boxes[box][0] + boxes[box][1];
		for (index = 0; index < width; index++)
			counts[index] = next[index];
		*first -= boxes[box][0];
	}

	/* Too many taps for a pass: the caller blurs a smaller picture. */
	if (width > capacity)
		return width;

	/* Each count over the number of ways in all: the weights add up to 1. */
	total = 0.0;
	for (index = 0; index < width; index++)
		total += counts[index];
	for (index = 0; index < width; index++)
		weights[index] = (float)(counts[index] / total);

	/* Succeeded: the kernel. */
	return width;
}
