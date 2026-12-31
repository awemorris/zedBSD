/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's shadows (shadowColor, shadowBlur, shadowOffsetX and
 * shadowOffsetY).
 *
 * A drawing with a shadow is made into a picture of its own (canvas-mode.c),
 * over a window that also holds what lies outside the canvas or the clip but
 * casts its shadow inside.  The picture's alpha, blurred and moved, in the
 * shadow's color, is a second picture, laid on the canvas before the drawing
 * itself.  The offset and the blur are in canvas pixels, whatever the
 * transform is.
 *
 * The canvas's filter changes the first picture before its shadow is made,
 * with the functions the page's own filters use (paint/blend.h).
 */

#include "canvas/canvas.h"

#include "paint/blend.h"
#include "paint/layer-filter.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The deviation from which three boxes stand for the bell curve; a shorter one is weighed pixel by pixel. */
#define CANVAS_SHADOW_BOXES	2.0f

/* The most weights on each side of a pixel for a deviation below that. */
#define CANVAS_SHADOW_REACH	6

/* The most pixels a filter works on, sixteen bytes each. */
#define CANVAS_FILTER_PIXELS_MAX	((size_t)1 << 24)

/* A pixel's alpha of 255 in the planes the blur works on, which keep eight bits below a level. */
#define CANVAS_SHADOW_ONE	(255U << 8)

static void canvas_shadow_blur(uint16_t *plane, uint16_t *spare, int width, int height, float sigma);
static void canvas_shadow_weigh(const uint16_t *from, uint16_t *to, int width, int height, int across, const float *weights, int reach);
static void canvas_shadow_box_rows(const uint16_t *from, uint16_t *to, int width, int height, int before, int after);
static int canvas_shadow_box_columns(const uint16_t *from, uint16_t *to, int width, int height, int before, int after);

/*
 * Finds the window a drawing with the state's shadow is made in: the pixels
 * it is seen at (seen: left, top, right and bottom on the canvas) and those
 * whose shadow falls there.  Returns 1 with the window, or 0 when no shadow
 * is drawn: none shows, or it lies too far away.
 */
int
canvas_shadow_window(
	const struct canvas_state *state,
	const int seen[4],
	int window[4])
{
	float sigma;
	float across;
	float down;
	int pad;
	int left;
	int top;
	int right;
	int bottom;

	/* A shadow without a color, or one exactly behind what casts it, is not drawn. */
	if ((state->shadow_color >> 24) == 0U)
		return 0;
	if (state->shadow_blur == 0.0f && state->shadow_x == 0.0f && state->shadow_y == 0.0f)
		return 0;

	/* An offset longer than any canvas leaves no shadow on it. */
	across = fabsf(state->shadow_x);
	down = fabsf(state->shadow_y);
	if (across > (float)CANVAS_SIDE_MAX || down > (float)CANVAS_SIDE_MAX)
		return 0;

	/* What casts a shadow on the seen pixels: they moved back by the offset, and the reach of the blur around them. */
	sigma = layer_sigma(state->shadow_blur / 2.0f);
	pad = (int)ceilf(3.0f * sigma) + 1;
	left = seen[0] - (int)ceilf(state->shadow_x) - pad;
	top = seen[1] - (int)ceilf(state->shadow_y) - pad;
	right = seen[2] - (int)floorf(state->shadow_x) + pad;
	bottom = seen[3] - (int)floorf(state->shadow_y) + pad;

	/* With the seen pixels themselves. */
	window[0] = left < seen[0] ? left : seen[0];
	window[1] = top < seen[1] ? top : seen[1];
	window[2] = right > seen[2] ? right : seen[2];
	window[3] = bottom > seen[3] ? bottom : seen[3];

	/* A window longer than a canvas may be cannot be drawn in. */
	if (window[2] - window[0] > CANVAS_SIDE_MAX || window[3] - window[1] > CANVAS_SIDE_MAX)
		return 0;

	/* Succeeded: the window. */
	return 1;
}

/*
 * Makes the shadow of a picture at (left, top) of the canvas: its alpha,
 * blurred and moved as the state says, in the shadow's color, over the part
 * of area (canvas pixels) it falls on.  The color's alpha is part of the
 * pixels.  Returns 0 with the shadow and its place, ENOENT when it falls
 * nowhere on the area, or ENOMEM.
 */
int
canvas_shadow_make(
	const struct canvas_state *state,
	const struct img_bitmap *picture,
	int left,
	int top,
	const int area[4],
	struct img_bitmap *shadow,
	int *shadow_left,
	int *shadow_top)
{
	uint16_t *plane;
	uint16_t *spare;
	const uint32_t *pixels;
	uint32_t *line;
	double strength;
	float sigma;
	float part_x;
	float part_y;
	float upper;
	float lower;
	size_t size;
	int step_x;
	int step_y;
	int pad;
	int width;
	int height;
	int box[4];
	int x;
	int y;
	int row;
	int column;
	int error;

	/* The whole and the broken part of the offset, and the picture's size with the blur's reach around it. */
	step_x = (int)floorf(state->shadow_x);
	step_y = (int)floorf(state->shadow_y);
	part_x = state->shadow_x - (float)step_x;
	part_y = state->shadow_y - (float)step_y;
	sigma = layer_sigma(state->shadow_blur / 2.0f);
	pad = (int)ceilf(3.0f * sigma) + 1;
	width = picture->width + 2 * pad;
	height = picture->height + 2 * pad;

	/* Where it falls on the area; a broken offset reaches a pixel further. */
	box[0] = left - pad + step_x;
	box[1] = top - pad + step_y;
	box[2] = box[0] + width + 1;
	box[3] = box[1] + height + 1;
	if (box[0] < area[0])
		box[0] = area[0];
	if (box[1] < area[1])
		box[1] = area[1];
	if (box[2] > area[2])
		box[2] = area[2];
	if (box[3] > area[3])
		box[3] = area[3];
	if (box[2] <= box[0] || box[3] <= box[1])
		return ENOENT;

	/* The picture's alpha in the middle of a plane, and a plane beside it to blur into. */
	size = (size_t)width * (size_t)height;
	plane = calloc(size, sizeof(*plane));
	spare = malloc(size * sizeof(*spare));
	if (plane == NULL || spare == NULL) {
		free(plane);
		free(spare);
		return ENOMEM;
	}
	for (row = 0; row < picture->height; row++) {
		pixels = picture->pixels + (size_t)row * (size_t)picture->width;
		for (column = 0; column < picture->width; column++)
			plane[(size_t)(row + pad) * (size_t)width + (size_t)(column + pad)] = (uint16_t)((pixels[column] >> 24) << 8);
	}

	/* Blurred. */
	canvas_shadow_blur(plane, spare, width, height, sigma);
	free(spare);
	error = img_bitmap_create(shadow, box[2] - box[0], box[3] - box[1]);
	if (error != 0) {
		free(plane);
		return ENOMEM;
	}

	/* Each pixel of the shadow: the plane at the point the offset came from, between its four pixels, in the shadow's color. */
	strength = (double)(state->shadow_color >> 24) / (double)CANVAS_SHADOW_ONE;
	for (row = box[1]; row < box[3]; row++) {
		line = shadow->pixels + (size_t)(row - box[1]) * (size_t)shadow->width;
		y = row - step_y - (top - pad);
		for (column = box[0]; column < box[2]; column++) {
			x = column - step_x - (left - pad);
			upper = 0.0f;
			lower = 0.0f;
			if (y < height) {
				if (x < width)
					lower += (float)plane[(size_t)y * (size_t)width + (size_t)x] * (1.0f - part_x);
				if (x > 0)
					lower += (float)plane[(size_t)y * (size_t)width + (size_t)(x - 1)] * part_x;
			}
			if (y > 0) {
				if (x < width)
					upper += (float)plane[(size_t)(y - 1) * (size_t)width + (size_t)x] * (1.0f - part_x);
				if (x > 0)
					upper += (float)plane[(size_t)(y - 1) * (size_t)width + (size_t)(x - 1)] * part_x;
			}
			line[column - box[0]] = ((uint32_t)((double)(lower * (1.0f - part_y) + upper * part_y) * strength + 0.5) << 24) |
			    (state->shadow_color & 0x00ffffffU);
		}
	}
	free(plane);

	/* Succeeded: the shadow and its place. */
	*shadow_left = box[0];
	*shadow_top = box[1];
	return 0;
}

/* Blurs a plane by a standard deviation; the pixels around it count as empty. */
static void
canvas_shadow_blur(
	uint16_t *plane,
	uint16_t *spare,
	int width,
	int height,
	float sigma)
{
	float weights[CANVAS_SHADOW_REACH + 1];
	float total;
	int boxes[3][2];
	int reach;
	int index;
	int failed;

	/* A shadow that is only moved. */
	if (sigma <= 0.0f)
		return;

	/* A short blur: the weights of the bell curve itself. */
	if (sigma < CANVAS_SHADOW_BOXES) {
		reach = (int)ceilf(3.0f * sigma);
		total = 0.0f;
		for (index = 0; index <= reach; index++) {
			weights[index] = expf(-(float)(index * index) / (2.0f * sigma * sigma));
			total += index == 0 ? weights[index] : 2.0f * weights[index];
		}
		for (index = 0; index <= reach; index++)
			weights[index] /= total;
		canvas_shadow_weigh(plane, spare, width, height, 1, weights, reach);
		canvas_shadow_weigh(spare, plane, width, height, 0, weights, reach);
		return;
	}

	/* A longer one: three boxes along the rows, then three along the columns, which end in the plane again. */
	(void)layer_box_blur(sigma, boxes);
	canvas_shadow_box_rows(plane, spare, width, height, boxes[0][0], boxes[0][1]);
	canvas_shadow_box_rows(spare, plane, width, height, boxes[1][0], boxes[1][1]);
	canvas_shadow_box_rows(plane, spare, width, height, boxes[2][0], boxes[2][1]);
	failed = canvas_shadow_box_columns(spare, plane, width, height, boxes[0][0], boxes[0][1]);
	if (failed == 0)
		failed = canvas_shadow_box_columns(plane, spare, width, height, boxes[1][0], boxes[1][1]);
	if (failed == 0)
		failed = canvas_shadow_box_columns(spare, plane, width, height, boxes[2][0], boxes[2][1]);

	/* Without the memory for a row of sums the shadow is not drawn. */
	if (failed != 0)
		memset(plane, 0, (size_t)width * (size_t)height * sizeof(*plane));
}

/* Weighs each pixel of a plane with those on both sides of it, along the rows (across) or the columns. */
static void
canvas_shadow_weigh(
	const uint16_t *from,
	uint16_t *to,
	int width,
	int height,
	int across,
	const float *weights,
	int reach)
{
	const uint16_t *at;
	float sum;
	size_t stride;
	int place;
	int length;
	int row;
	int column;
	int index;

	/* The next pixel along the axis, and how many there are. */
	stride = across ? 1U : (size_t)width;
	length = across ? width : height;
	for (row = 0; row < height; row++) {
		for (column = 0; column < width; column++) {
			at = from + (size_t)row * (size_t)width + (size_t)column;
			place = across ? column : row;
			sum = (float)*at * weights[0];
			for (index = 1; index <= reach; index++) {
				if (place >= index)
					sum += (float)*(at - (size_t)index * stride) * weights[index];
				if (place + index < length)
					sum += (float)*(at + (size_t)index * stride) * weights[index];
			}
			to[(size_t)row * (size_t)width + (size_t)column] = (uint16_t)(sum + 0.5f);
		}
	}
}

/* Averages each pixel of a plane with the before pixels left of it and the after pixels right of it. */
static void
canvas_shadow_box_rows(
	const uint16_t *from,
	uint16_t *to,
	int width,
	int height,
	int before,
	int after)
{
	const uint16_t *line;
	uint16_t *out;
	uint32_t sum;
	uint32_t size;
	int row;
	int column;

	/* A sum that takes the pixel entering the box and gives up the one leaving it. */
	size = (uint32_t)(before + after + 1);
	for (row = 0; row < height; row++) {
		line = from + (size_t)row * (size_t)width;
		out = to + (size_t)row * (size_t)width;
		sum = 0;
		for (column = 0; column < after && column < width; column++)
			sum += line[column];
		for (column = 0; column < width; column++) {
			if (column + after < width)
				sum += line[column + after];
			if (column - before - 1 >= 0)
				sum -= line[column - before - 1];
			out[column] = (uint16_t)((sum + size / 2U) / size);
		}
	}
}

/* Averages each pixel of a plane with the before pixels above it and the after pixels below it.  Returns 0, or ENOMEM. */
static int
canvas_shadow_box_columns(
	const uint16_t *from,
	uint16_t *to,
	int width,
	int height,
	int before,
	int after)
{
	const uint16_t *line;
	uint16_t *out;
	uint32_t *sums;
	uint32_t size;
	int row;
	int column;

	/* A sum to each column, the rows taken one after the other. */
	size = (uint32_t)(before + after + 1);
	sums = calloc((size_t)width, sizeof(*sums));
	if (sums == NULL)
		return ENOMEM;
	for (row = 0; row < after && row < height; row++) {
		line = from + (size_t)row * (size_t)width;
		for (column = 0; column < width; column++)
			sums[column] += line[column];
	}
	for (row = 0; row < height; row++) {
		if (row + after < height) {
			line = from + (size_t)(row + after) * (size_t)width;
			for (column = 0; column < width; column++)
				sums[column] += line[column];
		}
		if (row - before - 1 >= 0) {
			line = from + (size_t)(row - before - 1) * (size_t)width;
			for (column = 0; column < width; column++)
				sums[column] -= line[column];
		}
		out = to + (size_t)row * (size_t)width;
		for (column = 0; column < width; column++)
			out[column] = (uint16_t)((sums[column] + size / 2U) / size);
	}
	free(sums);

	/* Succeeded: the plane averaged. */
	return 0;
}

/*
 * Grows a window (left, top, right, bottom) by the pixels a filter brings
 * into it: what a blur or a drop shadow spreads to one side comes from the
 * other.
 */
void
canvas_filter_window(
	const struct canvas_filter *filter,
	int window[4])
{
	int left;
	int top;
	int right;
	int bottom;

	/* The spread of the functions together. */
	layer_filter_outset(filter->functions, filter->count, 0, &left, &top, &right, &bottom);
	window[0] -= right;
	window[1] -= bottom;
	window[2] += left;
	window[3] += top;
}

/*
 * Applies a filter to a picture at (*left, *top), its alphas scaled first;
 * the picture is replaced by one with room for what the functions spread, and
 * its place moved.  Returns 0, or ENOMEM (the picture is as it was).
 */
int
canvas_filter_apply(
	const struct canvas_filter *filter,
	double alpha,
	struct img_bitmap *picture,
	int *left,
	int *top)
{
	struct img_bitmap made;
	float *colors;
	float *alphas;
	uint32_t pixel;
	size_t count;
	size_t at;
	int grow[4];
	int width;
	int height;
	int row;
	int column;
	int error;

	/* The size with the spread of the functions around it. */
	layer_filter_outset(filter->functions, filter->count, 0, &grow[0], &grow[1], &grow[2], &grow[3]);
	width = picture->width + grow[0] + grow[2];
	height = picture->height + grow[1] + grow[3];
	if (width > CANVAS_SIDE_MAX || height > CANVAS_SIDE_MAX || (size_t)width * (size_t)height > CANVAS_FILTER_PIXELS_MAX)
		return ENOMEM;
	count = (size_t)width * (size_t)height;

	/* The picture as the functions work on it, transparent around. */
	colors = calloc(count, 3U * sizeof(*colors));
	alphas = calloc(count, sizeof(*alphas));
	if (colors == NULL || alphas == NULL) {
		free(colors);
		free(alphas);
		return ENOMEM;
	}
	for (row = 0; row < picture->height; row++) {
		for (column = 0; column < picture->width; column++) {
			pixel = picture->pixels[(size_t)row * (size_t)picture->width + (size_t)column];
			at = (size_t)(row + grow[1]) * (size_t)width + (size_t)(column + grow[0]);
			colors[3U * at] = (float)((pixel >> 16) & 0xffU) / 255.0f;
			colors[3U * at + 1U] = (float)((pixel >> 8) & 0xffU) / 255.0f;
			colors[3U * at + 2U] = (float)(pixel & 0xffU) / 255.0f;
			alphas[at] = (float)((double)(pixel >> 24) / 255.0 * alpha);
		}
	}

	/* Each function, and the pixels that come of them. */
	error = paint_filter_pixels(colors, alphas, width, height, filter->functions, filter->count);
	if (error == 0)
		error = img_bitmap_create(&made, width, height);
	if (error == 0) {
		for (at = 0; at < count; at++) {
			made.pixels[at] = ((uint32_t)(alphas[at] * 255.0f + 0.5f) << 24) | ((uint32_t)(colors[3U * at] * 255.0f + 0.5f) << 16) |
			    ((uint32_t)(colors[3U * at + 1U] * 255.0f + 0.5f) << 8) | (uint32_t)(colors[3U * at + 2U] * 255.0f + 0.5f);
		}
		img_bitmap_release(picture);
		*picture = made;
		*left -= grow[0];
		*top -= grow[1];
	}
	free(colors);
	free(alphas);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the picture is what the filter made of it. */
	return 0;
}
