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
#include <stdlib.h>
#include <string.h>

/* Makes an empty source of a kind: no stops, no picture, the identity transform. */
void
canvas_source_init(
	struct canvas_source *source,
	enum canvas_source_kind kind)
{
	memset(source, 0, sizeof(*source));
	source->kind = kind;
	source->origin_clean = 1;
	source->opaque = -1;
	vec_matrix_identity(&source->matrix);
}

/* Frees what a source holds (its stops and its picture). */
void
canvas_source_release(
	struct canvas_source *source)
{
	free(source->stops);
	canvas_ramp_release(source->ramp);
	source->ramp = NULL;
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

	/* The ramp of the stops before is no longer theirs. */
	canvas_ramp_release(source->ramp);
	source->ramp = NULL;
	return 0;
}

/*
 * Gives a pattern its picture, which does not change when the bitmap's does,
 * and the directions it repeats in: the bitmap's own pixels held where a hold
 * keeps them (every drawer of pixels another holds draws into others, so that
 * patterns made of one picture share it), a copy of them otherwise.  origin_clean says whether the picture may be read back out of a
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

	if (image->hold != NULL && image->serial != 0U && image->pixels != NULL) {
		/* Held pixels, without the record or frame of a canvas they may be. */
		source->image = *image;
		source->image.record = NULL;
		source->image.drawn = NULL;
		img_hold_retain(&source->image);
	} else {
		/* A copy of pixels nothing holds. */
		error = img_bitmap_create(&source->image, image->width, image->height);
		if (error != 0)
			return error == ENOMEM ? ENOMEM : EINVAL;
		memcpy(source->image.pixels, image->pixels, (size_t)image->width * (size_t)image->height * sizeof(*image->pixels));
	}
	source->opaque = -1;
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
	source->opaque = -1;
	source->repeat_x = repeat_x;
	source->repeat_y = repeat_y;
	source->origin_clean = 1;
	return 0;
}

/* Tells whether every pixel of a pattern's picture is opaque; read once. */
int
canvas_source_opaque(
	struct canvas_source *source)
{
	size_t count;
	size_t index;

	/* Read before. */
	if (source->opaque >= 0)
		return source->opaque;

	/* Every pixel's alpha, up to the first that is not opaque. */
	count = 0U;
	if (source->image.pixels != NULL)
		count = (size_t)source->image.width * (size_t)source->image.height;
	for (index = 0; index < count; index++) {
		if ((source->image.pixels[index] >> 24) != 0xffU)
			break;
	}

	/* Succeeded: opaque when there is a picture and every pixel passed. */
	source->opaque = 0;
	if (count != 0U && index == count)
		source->opaque = 1;
	return source->opaque;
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
	canvas_ramp_release(shading->ramp);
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
		memset(&shading->sampling, 0, sizeof(shading->sampling));
		error = canvas_matrix_invert_single(&shading->sampling.inverse, &total, 1.0);
		if (error != 0)
			return EINVAL;
		shading->sampling.part[2] = source->image.width;
		shading->sampling.part[3] = source->image.height;
		shading->sampling.repeat_x = source->repeat_x;
		shading->sampling.repeat_y = source->repeat_y;
		shading->sampling.smooth = surface->state.smoothing;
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

	/* The ramp of the stops, made once for all the drawings that paint from them. */
	if (paint->source->ramp == NULL) {
		paint->source->ramp = canvas_ramp_create(&shading->gradient);
		if (paint->source->ramp == NULL)
			return ENOMEM;
	}
	canvas_ramp_retain(paint->source->ramp);
	canvas_ramp_release(shading->ramp);
	shading->ramp = paint->source->ramp;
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
	const struct img_bitmap *image;
	uint32_t color;

	shading = context;
	if (shading->source == NULL || shading->empty)
		return 0;

	/* A pattern: the whole picture is its part. */
	if (shading->source->kind == CANVAS_SOURCE_PATTERN) {
		image = &shading->source->image;
		color = canvas_sampling_color(&shading->sampling, image->pixels, (size_t)image->width, x, y);
		return color;
	}
	canvas_gradient_colors(&shading->gradient, shading->ramp, x, y, 1, &color);
	return color;
}
