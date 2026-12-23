/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's gradients and patterns: what a shape is painted from when
 * the fill or the stroke is not a color.
 *
 * A gradient keeps its stops in order of offset (those at one offset in
 * the order they were added) and the geometry it was made with.  When a
 * drawing paints with it, the geometry is taken as being in the user's
 * space of that moment: the inverse of the current transform maps each
 * device pixel to the gradient's space, where vector/ finds the pixel's
 * position on the gradient and its color from a ramp of the stops (a
 * row of colors, interpolated over the RGBA space without premultiplying
 * the alpha, as the HTML Standard says).  A pixel the radial
 * gradient does not reach, and every pixel of a gradient without stops,
 * are transparent black.  A linear gradient whose two points are the same
 * paints nothing, as does a radial one whose two circles are the same.
 *
 * A pattern repeats its picture, in the directions it was asked to,
 * through the pattern's transform and the current one.  The pixels it
 * takes from the picture are blended by their distances when smoothing is
 * on (the picture's pixels at their centers), or the nearest one when it
 * is off.  A direction it does not repeat in leaves transparent black
 * outside the picture.
 */

#include "canvas/canvas.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most the offsets of a coordinate in a picture may be, past which a pixel is taken as outside. */
#define CANVAS_PATTERN_LIMIT 1.0e9

static uint32_t canvas_straight_color(uint32_t premultiplied);
static uint32_t canvas_pattern_pixel(const struct canvas_shading *shading, long x, long y, int *inside);
static uint32_t canvas_pattern_color(const struct canvas_shading *shading, double u, double v);

/* Makes an empty source of a kind: no stops, no picture, the identity transform. */
void
canvas_source_init(
	struct canvas_source *source,
	enum canvas_source_kind kind)
{
	memset(source, 0, sizeof(*source));
	source->kind = kind;
	source->origin_clean = 1;
	vec_matrix_identity(&source->matrix);
}

/* Frees what a source holds (its stops and its picture). */
void
canvas_source_release(
	struct canvas_source *source)
{
	free(source->stops);
	source->stops = NULL;
	source->stop_count = 0;
	source->stop_capacity = 0;
	img_bitmap_release(&source->image);
}

/*
 * Adds a stop to a gradient: after the stops at offsets up to its own, so
 * that stops at the same offset stay in the order they were added.  The
 * color is straight alpha.
 *
 * Returns 0, EINVAL when the gradient has the most stops, or ENOMEM.
 */
int
canvas_source_add_stop(
	struct canvas_source *source,
	double offset,
	uint32_t color)
{
	struct vec_stop *grown;
	size_t capacity;
	size_t place;

	/* Room for one more. */
	if (source->stop_count >= VEC_GRADIENT_STOPS_MAX)
		return EINVAL;
	if (source->stop_count == source->stop_capacity) {
		capacity = source->stop_capacity == 0U ? 8U : source->stop_capacity * 2U;
		grown = realloc(source->stops, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		source->stops = grown;
		source->stop_capacity = capacity;
	}

	/* The place: after every stop whose offset is not past this one. */
	place = source->stop_count;
	while (place > 0U && (double)source->stops[place - 1U].offset > offset)
		place--;
	memmove(&source->stops[place + 1U], &source->stops[place], (source->stop_count - place) * sizeof(*source->stops));
	memset(&source->stops[place], 0, sizeof(source->stops[place]));
	source->stops[place].offset = (float)offset;
	source->stops[place].color = color;
	source->stops[place].has_offset = 1;
	source->stop_count++;
	return 0;
}

/*
 * Gives a pattern its picture: a copy of the whole bitmap (the pattern
 * does not change when the picture does), and the directions it repeats
 * in.  origin_clean says whether the picture may be read back out of a
 * canvas painted with it.
 *
 * Returns 0, or ENOMEM.
 */
int
canvas_source_set_image(
	struct canvas_source *source,
	const struct img_bitmap *image,
	int repeat_x,
	int repeat_y,
	int origin_clean)
{
	int error;

	error = img_bitmap_create(&source->image, image->width, image->height);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : EINVAL;
	memcpy(source->image.pixels, image->pixels, (size_t)image->width * (size_t)image->height * sizeof(*image->pixels));
	source->repeat_x = repeat_x;
	source->repeat_y = repeat_y;
	source->origin_clean = origin_clean;
	return 0;
}

/*
 * Gives a pattern a transparent picture of a size (the picture of a canvas
 * nothing was drawn on), and the directions it repeats in.
 *
 * Returns 0, ENOMEM, or EINVAL for a size no picture has.
 */
int
canvas_source_set_blank(
	struct canvas_source *source,
	int width,
	int height,
	int repeat_x,
	int repeat_y)
{
	int error;

	error = img_bitmap_create(&source->image, width, height);
	if (error != 0)
		return error == ENOMEM ? ENOMEM : EINVAL;
	source->repeat_x = repeat_x;
	source->repeat_y = repeat_y;
	source->origin_clean = 1;
	return 0;
}

/* Makes a shading that paints nothing yet. */
void
canvas_shading_init(
	struct canvas_shading *shading)
{
	memset(shading, 0, sizeof(*shading));
}

/* Frees what a shading made. */
void
canvas_shading_release(
	struct canvas_shading *shading)
{
	free(shading->ramp);
	shading->ramp = NULL;
}

/*
 * Prepares to paint with a paint's source for the drawing that follows,
 * under the surface's current transform and smoothing: *shader is the
 * function that gives each pixel's color, with the shading as its
 * context.  A paint that is a color gives no shader (*shader NULL).
 * Painting with a pattern of another origin makes the surface unreadable.
 *
 * Returns 0, or an error when nothing is to be painted (ENOMEM; EINVAL for
 * a transform that cannot be inverted, a gradient the numbers make empty
 * or a source without a picture).
 */
int
canvas_paint_shader(
	struct canvas_surface *surface,
	const struct canvas_paint *paint,
	struct canvas_shading *shading,
	canvas_shader *shader)
{
	const struct canvas_source *source;
	struct vec_matrix inverse;
	struct vec_matrix total;
	double scale;
	int error;

	/* A color needs nothing. */
	*shader = NULL;
	source = paint->source;
	if (source == NULL)
		return 0;
	shading->source = source;
	shading->empty = 0;
	*shader = canvas_shading_color;

	/* A pattern: the device pixel to the picture's pixel, through the transforms. */
	if (source->kind == CANVAS_SOURCE_PATTERN) {
		if (source->image.pixels == NULL || source->image.width <= 0 || source->image.height <= 0)
			return EINVAL;
		if (!source->origin_clean)
			surface->origin_clean = 0;
		vec_matrix_multiply(&total, &source->matrix, &surface->state.matrix);
		error = canvas_matrix_invert_single(&shading->inverse, &total, 1.0);
		if (error != 0)
			return EINVAL;
		shading->smooth = surface->state.smoothing;
		return 0;
	}

	/*
	 * A gradient is sampled in the user's space measured in units of its length
	 * on the canvas, its geometry in the same units, so that the numbers stay
	 * the size of the canvas's (its colors do not change with the units).
	 */
	scale = canvas_matrix_scale(&surface->state.matrix);
	error = canvas_matrix_invert_single(&inverse, &surface->state.matrix, scale);
	if (error != 0)
		return EINVAL;

	/* A gradient without stops, or without a line or circles to paint by, is transparent. */
	if (source->stop_count == 0U) {
		shading->empty = 1;
		return 0;
	}
	memset(&shading->gradient, 0, sizeof(shading->gradient));
	shading->gradient.spread = VEC_SPREAD_PAD;
	shading->gradient.premultiplied = 0;
	shading->gradient.stops = source->stops;
	shading->gradient.count = source->stop_count;
	shading->gradient.to_gradient = inverse;
	if (source->kind == CANVAS_SOURCE_LINEAR) {
		shading->gradient.kind = VEC_GRADIENT_LINEAR;
		shading->gradient.start.x = (float)(source->x0 * scale);
		shading->gradient.start.y = (float)(source->y0 * scale);
		shading->gradient.end.x = (float)(source->x1 * scale);
		shading->gradient.end.y = (float)(source->y1 * scale);
		if (source->x0 == source->x1 && source->y0 == source->y1) {
			shading->empty = 1;
			return 0;
		}
	} else if (source->kind == CANVAS_SOURCE_RADIAL) {
		shading->gradient.kind = VEC_GRADIENT_RADIAL;
		shading->gradient.focal.x = (float)(source->x0 * scale);
		shading->gradient.focal.y = (float)(source->y0 * scale);
		shading->gradient.focal_radius = (float)(source->r0 * scale);
		shading->gradient.center.x = (float)(source->x1 * scale);
		shading->gradient.center.y = (float)(source->y1 * scale);
		shading->gradient.radius = (float)(source->r1 * scale);
		if (source->x0 == source->x1 && source->y0 == source->y1 && source->r0 == source->r1) {
			shading->empty = 1;
			return 0;
		}
	} else {
		/* The canvas counts its angle from the positive x axis, the gradient from straight up. */
		shading->gradient.kind = VEC_GRADIENT_CONIC;
		shading->gradient.center.x = (float)(source->x0 * scale);
		shading->gradient.center.y = (float)(source->y0 * scale);
		shading->gradient.start_angle = (float)(source->r0 + 1.57079632679489661923);
	}

	/* The ramp of the stops, the widest there is: a pixel then takes the color of its own position to within a thousandth of the gradient's length. */
	shading->ramp_width = VEC_RAMP_WIDTH_MAX;
	free(shading->ramp);
	shading->ramp = malloc((size_t)shading->ramp_width * sizeof(*shading->ramp));
	if (shading->ramp == NULL)
		return ENOMEM;
	error = vec_gradient_ramp(&shading->gradient, shading->ramp_width, shading->ramp);
	if (error != 0)
		return EINVAL;
	return 0;
}

/* Gives the color a shading paints a pixel with (0xAARRGGBB, straight alpha; 0 where it paints nothing). */
uint32_t
canvas_shading_color(
	void *context,
	int x,
	int y)
{
	const struct canvas_shading *shading;
	struct vec_point point;
	uint32_t color;

	shading = context;
	if (shading->source == NULL || shading->empty)
		return 0;
	if (shading->source->kind == CANVAS_SOURCE_PATTERN) {
		point.x = (float)x + 0.5f;
		point.y = (float)y + 0.5f;
		point = vec_matrix_apply(&shading->inverse, point);
		return canvas_pattern_color(shading, (double)point.x, (double)point.y);
	}
	color = vec_gradient_sample(&shading->gradient, shading->ramp, shading->ramp_width, (float)x + 0.5f, (float)y + 0.5f);
	return canvas_straight_color(color);
}

/* Makes a premultiplied color straight. */
static uint32_t
canvas_straight_color(
	uint32_t premultiplied)
{
	uint32_t alpha;
	uint32_t red;
	uint32_t green;
	uint32_t blue;

	alpha = premultiplied >> 24;
	if (alpha == 0U)
		return 0;
	if (alpha == 255U)
		return premultiplied;
	red = (((premultiplied >> 16) & 0xffU) * 255U + alpha / 2U) / alpha;
	green = (((premultiplied >> 8) & 0xffU) * 255U + alpha / 2U) / alpha;
	blue = ((premultiplied & 0xffU) * 255U + alpha / 2U) / alpha;
	if (red > 255U)
		red = 255U;
	if (green > 255U)
		green = 255U;
	if (blue > 255U)
		blue = 255U;
	return (alpha << 24) | (red << 16) | (green << 8) | blue;
}

/*
 * Reads the pattern's pixel (x, y) of the repeated picture: wrapped in a
 * direction that repeats, transparent outside the picture in one that does
 * not (*inside is then 0).
 */
static uint32_t
canvas_pattern_pixel(
	const struct canvas_shading *shading,
	long x,
	long y,
	int *inside)
{
	const struct canvas_source *source;
	long width;
	long height;

	source = shading->source;
	width = source->image.width;
	height = source->image.height;
	*inside = 1;
	if (x < 0 || x >= width) {
		if (!source->repeat_x) {
			*inside = 0;
			return 0;
		}
		x %= width;
		if (x < 0)
			x += width;
	}
	if (y < 0 || y >= height) {
		if (!source->repeat_y) {
			*inside = 0;
			return 0;
		}
		y %= height;
		if (y < 0)
			y += height;
	}
	return source->image.pixels[(size_t)y * (size_t)width + (size_t)x];
}

/*
 * Gives the pattern's color at a point of the picture (in its pixels, the
 * pixel (i, j) covering i to i + 1 and j to j + 1): the nearest pixel, or
 * the four around the point by the weights of their distances, each also
 * weighted by its alpha so that a transparent pixel gives no color.  A
 * pixel outside a picture that does not repeat is transparent and counts
 * in the weights.
 */
static uint32_t
canvas_pattern_color(
	const struct canvas_shading *shading,
	double u,
	double v)
{
	double fx;
	double fy;
	double tx;
	double ty;
	double weight;
	double alpha;
	double red;
	double green;
	double blue;
	uint32_t pixel;
	long x0;
	long y0;
	int corner;
	int inside;

	if (!(fabs(u) < CANVAS_PATTERN_LIMIT) || !(fabs(v) < CANVAS_PATTERN_LIMIT))
		return 0;

	/* Without smoothing, the pixel the point is in. */
	if (!shading->smooth) {
		pixel = canvas_pattern_pixel(shading, (long)floor(u), (long)floor(v), &inside);
		return inside ? pixel : 0;
	}

	/* The pixel centers are the half points: the point is between the pixels x0 and x0 + 1. */
	fx = u - 0.5;
	fy = v - 0.5;
	x0 = (long)floor(fx);
	y0 = (long)floor(fy);
	tx = fx - (double)x0;
	ty = fy - (double)y0;
	alpha = 0.0;
	red = 0.0;
	green = 0.0;
	blue = 0.0;
	for (corner = 0; corner < 4; corner++) {
		weight = ((corner & 1) != 0 ? tx : 1.0 - tx) * ((corner >> 1) != 0 ? ty : 1.0 - ty);
		if (weight <= 0.0)
			continue;
		pixel = canvas_pattern_pixel(shading, x0 + (corner & 1), y0 + (corner >> 1), &inside);
		if (!inside || (pixel >> 24) == 0U)
			continue;
		alpha += weight * (double)(pixel >> 24);
		red += weight * (double)(pixel >> 24) * (double)((pixel >> 16) & 0xffU);
		green += weight * (double)(pixel >> 24) * (double)((pixel >> 8) & 0xffU);
		blue += weight * (double)(pixel >> 24) * (double)(pixel & 0xffU);
	}
	if (alpha <= 0.0)
		return 0;
	red /= alpha;
	green /= alpha;
	blue /= alpha;
	return ((uint32_t)(alpha + 0.5) << 24) | ((uint32_t)(red + 0.5) << 16) | ((uint32_t)(green + 0.5) << 8) | (uint32_t)(blue + 0.5);
}
