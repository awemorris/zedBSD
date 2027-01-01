/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's masks, the alphas of the pieces of shapes, the ramps and
 * fills of its gradients, the sampling of its patterns' pictures, and the
 * drawing of quads of whole pixels into the pixels of a canvas with them.
 */

#include "canvas/canvas.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most the offsets of a coordinate in a picture may be, past which a pixel is taken as outside. */
#define CANVAS_PATTERN_LIMIT 1.0e9

static uint32_t canvas_sampling_pixel(const struct canvas_sampling *sampling, const uint32_t *pixels, size_t stride, long x, long y, int *inside);
static uint32_t canvas_sampling_point(const struct canvas_sampling *sampling, const uint32_t *pixels, size_t stride, double u, double v);
static void canvas_quad_paint(struct canvas_output *out, enum canvas_run_kind kind, const struct canvas_quad *quad, const struct canvas_mask *mask);
static void canvas_fill_quad(struct canvas_output *out, const struct canvas_fill *fill, const struct canvas_quad *quad, const struct canvas_mask *mask);
static uint32_t canvas_straight_color(uint32_t premultiplied);

/* The serial the next mask takes; changed atomically, as pages may make masks on their own threads. */
static uint64_t canvas_mask_serial = 1;

/* The serial the next ramp takes; changed atomically, as the masks' is. */
static uint64_t canvas_ramp_serial = 1;

/*
 * Makes a mask of width by height pixels, both above 0, whose alphas are
 * all 0, held once by the caller.  Returns NULL when memory is short.
 */
struct canvas_mask *
canvas_mask_create(
	int width,
	int height)
{
	struct canvas_mask *mask;
	size_t bytes;

	/* The record and its alphas in one piece. */
	bytes = sizeof(*mask) + (size_t)width * (size_t)height;
	mask = calloc(1, bytes);
	if (mask == NULL)
		return NULL;
	mask->refs = 1U;
	mask->serial = portable_atomic_fetch_add(&canvas_mask_serial, 1U, PORTABLE_RELAXED);
	mask->width = width;
	mask->height = height;
	mask->kept = 0;
	mask->counted = 0U;
	mask->alpha = (unsigned char *)(mask + 1);
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)bytes);

	/* Succeeded: the caller holds the mask. */
	return mask;
}

/* Counts one more holder of a mask (none when there is none). */
void
canvas_mask_retain(
	struct canvas_mask *mask)
{
	/* No mask has nothing to count. */
	if (mask == NULL)
		return;
	portable_atomic_fetch_add(&mask->refs, 1U, PORTABLE_RELAXED);
}

/* Lets go of a mask: it goes with its last holder. */
void
canvas_mask_release(
	struct canvas_mask *mask)
{
	size_t bytes;
	unsigned refs;

	/* Nothing held. */
	if (mask == NULL)
		return;

	/* One holder less; others still hold it. */
	refs = portable_atomic_sub_fetch(&mask->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: the alphas go with the record. */
	bytes = sizeof(*mask) + (size_t)mask->width * (size_t)mask->height;
	wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)bytes);
	free(mask);
}

/*
 * Draws quads into the pixels of a canvas, in order: each painted over (or
 * taken from) the pixels by its color, its coverage and its mask.  masks
 * holds the masks the quads name (their place plus one).  What of a quad is
 * outside the output is left out.
 */
void
canvas_quads_paint(
	struct canvas_output *out,
	enum canvas_run_kind kind,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks)
{
	const struct canvas_mask *mask;
	size_t index;

	/* Each quad with its mask, when it names one. */
	for (index = 0; index < count; index++) {
		mask = NULL;
		if (quads[index].mask != 0U)
			mask = masks[quads[index].mask - 1U];
		canvas_quad_paint(out, kind, &quads[index], mask);
	}
}

/* Draws one quad into the pixels, with its mask or without one (NULL). */
static void
canvas_quad_paint(
	struct canvas_output *out,
	enum canvas_run_kind kind,
	const struct canvas_quad *quad,
	const struct canvas_mask *mask)
{
	const unsigned char *alphas;
	uint32_t *pixels;
	uint32_t pixel;
	unsigned level;
	int left;
	int top;
	int right;
	int bottom;
	int row;
	int column;

	/* The quad, cut to the output. */
	left = quad->left;
	if (left < out->left)
		left = out->left;
	top = quad->top;
	if (top < out->top)
		top = out->top;
	right = quad->right;
	if (right > out->right)
		right = out->right;
	bottom = quad->bottom;
	if (bottom > out->bottom)
		bottom = out->bottom;
	if (right <= left || bottom <= top)
		return;

	/*
	 * A quad wholly covered without a mask is set at once when it clears (transparent black is left) or paints an
	 * opaque color (the color itself), as the pixel by pixel way below would.
	 */
	if (mask == NULL && quad->coverage == 255U && kind == CANVAS_RUN_CLEAR) {
		for (row = top; row < bottom; row++) {
			pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
			memset(pixels + (left - out->left), 0, (size_t)(right - left) * sizeof(*pixels));
		}
		return;
	}
	if (mask == NULL && quad->coverage == 255U && (quad->color >> 24) == 0xffU) {
		for (row = top; row < bottom; row++) {
			pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
			for (column = left; column < right; column++)
				pixels[column - out->left] = quad->color;
		}
		return;
	}

	/* Each pixel, its level the coverage cut by the mask's alpha there. */
	for (row = top; row < bottom; row++) {
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		alphas = NULL;
		if (mask != NULL)
			alphas = mask->alpha + (size_t)(quad->mask_y + row - quad->top) * (size_t)mask->width;
		for (column = left; column < right; column++) {
			level = quad->coverage;
			if (alphas != NULL)
				level = ((unsigned)alphas[quad->mask_x + column - quad->left] * level + 127U) / 255U;
			if (level == 0U)
				continue;
			pixel = pixels[column - out->left];
			if (kind == CANVAS_RUN_CLEAR)
				pixel = canvas_clear_pixel(pixel, level);
			else
				pixel = canvas_composite_pixel(pixel, quad->color, level);
			pixels[column - out->left] = pixel;
		}
	}
}

/*
 * Makes the ramp of a gradient's stops, the widest there is (a pixel then
 * takes the color of its own position to within a thousandth of the
 * gradient's length), held once by the caller.  Returns NULL when memory is
 * short or the stops are not usable.
 */
struct canvas_ramp *
canvas_ramp_create(
	const struct vec_gradient *gradient)
{
	struct canvas_ramp *ramp;
	size_t bytes;
	uint32_t hash;
	int index;
	int opaque;
	int error;

	/* The record and its texels in one piece. */
	bytes = sizeof(*ramp) + (size_t)VEC_RAMP_WIDTH_MAX * sizeof(*ramp->texels);
	ramp = calloc(1, bytes);
	if (ramp == NULL)
		return NULL;
	ramp->texels = (uint32_t *)(ramp + 1);
	ramp->width = VEC_RAMP_WIDTH_MAX;
	error = vec_gradient_ramp(gradient, ramp->width, ramp->texels);
	if (error != 0) {
		free(ramp);
		return NULL;
	}

	/* Exact straight colors at the two gradient ends, used outside [0, 1]. */
	ramp->first_color = canvas_straight_color(vec_gradient_color_at(gradient->stops, gradient->count, gradient->premultiplied, 0.0f));
	ramp->last_color = canvas_straight_color(vec_gradient_color_at(gradient->stops, gradient->count, gradient->premultiplied, 1.0f));

	/* What it holds: a hash to find an equal one by, and whether it is all opaque. */
	hash = 2166136261U;
	opaque = 1;
	if ((ramp->first_color >> 24) != 0xffU || (ramp->last_color >> 24) != 0xffU)
		opaque = 0;
	for (index = 0; index < ramp->width; index++) {
		hash = (hash ^ ramp->texels[index]) * 16777619U;
		if ((ramp->texels[index] >> 24) != 0xffU)
			opaque = 0;
	}
	ramp->hash = hash;
	ramp->opaque = opaque;
	ramp->refs = 1U;
	ramp->serial = portable_atomic_fetch_add(&canvas_ramp_serial, 1U, PORTABLE_RELAXED);
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)bytes);

	/* Succeeded: the caller holds the ramp. */
	return ramp;
}

/* Counts one more holder of a ramp (none when there is none). */
void
canvas_ramp_retain(
	struct canvas_ramp *ramp)
{
	/* No ramp has nothing to count. */
	if (ramp == NULL)
		return;
	portable_atomic_fetch_add(&ramp->refs, 1U, PORTABLE_RELAXED);
}

/* Lets go of a ramp: it goes with its last holder. */
void
canvas_ramp_release(
	struct canvas_ramp *ramp)
{
	size_t bytes;
	unsigned refs;

	/* Nothing held. */
	if (ramp == NULL)
		return;

	/* One holder less; others still hold it. */
	refs = portable_atomic_sub_fetch(&ramp->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: the texels go with the record. */
	bytes = sizeof(*ramp) + (size_t)ramp->width * sizeof(*ramp->texels);
	wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)bytes);
	free(ramp);
}

/*
 * Makes a fill of a gradient's geometry, the global alpha and a ramp, which
 * the fill holds once more; held once by the caller.  Returns NULL when
 * memory is short.
 */
struct canvas_fill *
canvas_fill_create(
	const struct vec_gradient *gradient,
	double alpha,
	struct canvas_ramp *ramp)
{
	struct canvas_fill *fill;

	/* The geometry, without the stops, which the ramp stands for. */
	fill = calloc(1, sizeof(*fill));
	if (fill == NULL)
		return NULL;
	fill->refs = 1U;
	fill->gradient = *gradient;
	fill->gradient.stops = NULL;
	fill->gradient.count = 0U;
	fill->alpha = alpha;
	fill->ramp = ramp;
	canvas_ramp_retain(ramp);
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)sizeof(*fill));

	/* Succeeded: the caller holds the fill. */
	return fill;
}

/*
 * Makes the fill of a picture sampled: the picture (whose hold the fill keeps,
 * so that its pixels stay as they are), the size of the whole picture it is
 * of, how it is sampled and the global alpha.  Returns NULL when memory is
 * short.
 */
struct canvas_fill *
canvas_fill_create_picture(
	const struct img_bitmap *picture,
	int source_width,
	int source_height,
	const struct canvas_sampling *sampling,
	double alpha)
{
	struct canvas_fill *fill;

	/* The picture alone, without the record or frame of a canvas it may be. */
	fill = calloc(1, sizeof(*fill));
	if (fill == NULL)
		return NULL;
	fill->refs = 1U;
	fill->alpha = alpha;
	fill->picture = *picture;
	fill->picture.record = NULL;
	fill->picture.drawn = NULL;
	img_hold_retain(&fill->picture);
	fill->source_width = source_width;
	fill->source_height = source_height;
	fill->sampling = *sampling;
	wb_stats_memory_add(WB_MEMORY_IMAGE, (int64_t)sizeof(*fill));

	/* Succeeded: the caller holds the fill. */
	return fill;
}

/* Counts one more holder of a fill (none when there is none). */
void
canvas_fill_retain(
	struct canvas_fill *fill)
{
	/* No fill has nothing to count. */
	if (fill == NULL)
		return;
	portable_atomic_fetch_add(&fill->refs, 1U, PORTABLE_RELAXED);
}

/* Lets go of a fill: it goes with its last holder, and lets go of its ramp and its picture. */
void
canvas_fill_release(
	struct canvas_fill *fill)
{
	unsigned refs;

	/* Nothing held. */
	if (fill == NULL)
		return;

	/* One holder less; others still hold it. */
	refs = portable_atomic_sub_fetch(&fill->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: the ramp and the picture's pixels, then the record. */
	canvas_ramp_release(fill->ramp);
	img_hold_release(fill->picture.hold);
	wb_stats_memory_add(WB_MEMORY_IMAGE, -(int64_t)sizeof(*fill));
	free(fill);
}

/*
 * Gives the colors a gradient paints count pixels of a row with, from the
 * pixel (x, y) on (1 to CANVAS_GRADIENT_SPAN of them), from its ramp:
 * 0xAARRGGBB, straight alpha; 0 where it paints nothing.  The drawing into
 * pixels and the pixels made of a record both take them from here.
 */
void
canvas_gradient_colors(
	const struct vec_gradient *gradient,
	const struct canvas_ramp *ramp,
	int x,
	int y,
	int count,
	uint32_t *colors)
{
	float parameters[CANVAS_GRADIENT_SPAN];
	int painted[CANVAS_GRADIENT_SPAN];
	int exact_ends;
	int index;
	int texel;

	/* How far along the gradient each pixel's centre is. */
	vec_gradient_parameters(gradient, (float)x + 0.5f, (float)y + 0.5f, (size_t)count, parameters, painted);

	/* Linear and radial gradients at or outside [0, 1] take the exact endpoint color instead of an edge texel. */
	exact_ends = gradient->kind == VEC_GRADIENT_LINEAR || gradient->kind == VEC_GRADIENT_RADIAL;

	/* Each pixel's color, made straight. */
	for (index = 0; index < count; index++) {
		if (!painted[index]) {
			colors[index] = 0;
			continue;
		}
		if (exact_ends && parameters[index] <= 0.0f) {
			colors[index] = ramp->first_color;
			continue;
		}
		if (exact_ends && parameters[index] >= 1.0f) {
			colors[index] = ramp->last_color;
			continue;
		}

		/* The ramp's texel there, as vec_gradient_sample finds it: what is left lies in [0, 1], where a canvas's gradient (VEC_SPREAD_PAD) has no spread. */
		texel = (int)(parameters[index] * (float)ramp->width);
		if (texel > ramp->width - 1)
			texel = ramp->width - 1;
		colors[index] = canvas_straight_color(ramp->texels[texel]);
	}
}

/*
 * Gives the color a sampled picture paints the pixel (x, y) with: the
 * picture at the point the pixel's centre maps to, 0xAARRGGBB, straight
 * alpha; 0 where it paints nothing.  The drawing into pixels and the pixels
 * made of a record both take it from here.
 */
uint32_t
canvas_sampling_color(
	const struct canvas_sampling *sampling,
	const uint32_t *pixels,
	size_t stride,
	int x,
	int y)
{
	struct vec_point point;
	uint32_t color;

	/* A picture drawn in a rectangle is sampled as drawImage samples it. */
	if (sampling->held) {
		color = canvas_sampling_held(sampling, pixels, stride, x, y);
		return color;
	}

	/* The pixel's centre in the picture's pixels. */
	point.x = (float)x + 0.5f;
	point.y = (float)y + 0.5f;
	point = vec_matrix_apply(&sampling->inverse, point);

	/* Succeeded: the picture's color there. */
	color = canvas_sampling_point(sampling, pixels, stride, (double)point.x, (double)point.y);
	return color;
}

/*
 * Draws quads of a fill into the pixels of a canvas, in order: each pixel
 * painted over by the fill's color there, the global alpha in it, by the
 * quad's coverage and mask, as the drawing into pixels paints it.
 */
void
canvas_fill_paint(
	struct canvas_output *out,
	const struct canvas_fill *fill,
	const struct canvas_quad *quads,
	size_t count,
	struct canvas_mask *const *masks)
{
	const struct canvas_mask *mask;
	size_t index;

	/* Each quad with its mask, when it names one. */
	for (index = 0; index < count; index++) {
		mask = NULL;
		if (quads[index].mask != 0U)
			mask = masks[quads[index].mask - 1U];
		canvas_fill_quad(out, fill, &quads[index], mask);
	}
}

/* Draws one quad of a fill into the pixels, with its mask or without one (NULL). */
static void
canvas_fill_quad(
	struct canvas_output *out,
	const struct canvas_fill *fill,
	const struct canvas_quad *quad,
	const struct canvas_mask *mask)
{
	const unsigned char *alphas;
	const uint32_t *part;
	uint32_t colors[CANVAS_GRADIENT_SPAN];
	uint32_t *pixels;
	uint32_t color;
	size_t stride;
	unsigned level;
	int left;
	int top;
	int right;
	int bottom;
	int row;
	int column;
	int place;
	int count;

	/* The quad, cut to the output. */
	left = quad->left;
	if (left < out->left)
		left = out->left;
	top = quad->top;
	if (top < out->top)
		top = out->top;
	right = quad->right;
	if (right > out->right)
		right = out->right;
	bottom = quad->bottom;
	if (bottom > out->bottom)
		bottom = out->bottom;
	if (right <= left || bottom <= top)
		return;

	/* A sampled picture's part, its first pixel and its rows' stride. */
	part = NULL;
	stride = 0U;
	if (fill->ramp == NULL) {
		stride = (size_t)fill->picture.width;
		part = fill->picture.pixels + (size_t)fill->sampling.part[1] * stride + (size_t)fill->sampling.part[0];
	}

	/* Each pixel, its level the coverage cut by the mask's alpha there, its color the gradient's or the picture's. */
	for (row = top; row < bottom; row++) {
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		alphas = NULL;
		if (mask != NULL)
			alphas = mask->alpha + (size_t)(quad->mask_y + row - quad->top) * (size_t)mask->width;
		for (column = left; column < right; column++) {
			/* A gradient gives the colors of a run at once. */
			place = (column - left) % CANVAS_GRADIENT_SPAN;
			if (fill->ramp != NULL && place == 0) {
				count = right - column;
				if (count > CANVAS_GRADIENT_SPAN)
					count = CANVAS_GRADIENT_SPAN;
				canvas_gradient_colors(&fill->gradient, fill->ramp, column, row, count, colors);
			}

			/* How much of the pixel is covered, and its color over it. */
			level = quad->coverage;
			if (alphas != NULL)
				level = ((unsigned)alphas[quad->mask_x + column - quad->left] * level + 127U) / 255U;
			if (level == 0U)
				continue;
			if (fill->ramp != NULL)
				color = colors[place];
			else
				color = canvas_sampling_color(&fill->sampling, part, stride, column, row);
			color = canvas_fade(color, fill->alpha);
			if ((color >> 24) == 0U)
				continue;
			pixels[column - out->left] = canvas_composite_pixel(pixels[column - out->left], color, level);
		}
	}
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
 * Reads the pixel (x, y) of a sampled picture, counted from the part's left
 * top: wrapped in a direction that repeats, transparent outside the part in
 * one that does not (*inside is then 0).
 */
static uint32_t
canvas_sampling_pixel(
	const struct canvas_sampling *sampling,
	const uint32_t *pixels,
	size_t stride,
	long x,
	long y,
	int *inside)
{
	long width;
	long height;

	/* The part's size. */
	width = sampling->part[2] - sampling->part[0];
	height = sampling->part[3] - sampling->part[1];

	/* Each direction wraps or leaves transparent outside. */
	*inside = 1;
	if (x < 0 || x >= width) {
		if (!sampling->repeat_x) {
			*inside = 0;
			return 0;
		}
		x %= width;
		if (x < 0)
			x += width;
	}
	if (y < 0 || y >= height) {
		if (!sampling->repeat_y) {
			*inside = 0;
			return 0;
		}
		y %= height;
		if (y < 0)
			y += height;
	}

	/* Succeeded: the part's pixel. */
	return pixels[(size_t)y * stride + (size_t)x];
}

/*
 * Gives a sampled picture's color at a point of it (in its pixels, the pixel
 * (i, j) covering i to i + 1 and j to j + 1): the nearest pixel, or the four
 * around the point by the weights of their distances, each also weighted by
 * its alpha so that a transparent pixel gives no color.  A pixel outside a
 * picture that does not repeat is transparent and counts in the weights.
 */
static uint32_t
canvas_sampling_point(
	const struct canvas_sampling *sampling,
	const uint32_t *pixels,
	size_t stride,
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

	/* A point too far to count, or no number. */
	if (!(fabs(u) < CANVAS_PATTERN_LIMIT) || !(fabs(v) < CANVAS_PATTERN_LIMIT))
		return 0;

	/* Without smoothing, the pixel the point is in. */
	if (!sampling->smooth) {
		pixel = canvas_sampling_pixel(sampling, pixels, stride, (long)floor(u) - sampling->part[0], (long)floor(v) - sampling->part[1], &inside);
		if (!inside)
			return 0;
		return pixel;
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
		pixel = canvas_sampling_pixel(sampling, pixels, stride, x0 + (corner & 1) - sampling->part[0], y0 + (corner >> 1) - sampling->part[1], &inside);
		if (!inside || (pixel >> 24) == 0U)
			continue;
		alpha += weight * (double)(pixel >> 24);
		red += weight * (double)(pixel >> 24) * (double)((pixel >> 16) & 0xffU);
		green += weight * (double)(pixel >> 24) * (double)((pixel >> 8) & 0xffU);
		blue += weight * (double)(pixel >> 24) * (double)(pixel & 0xffU);
	}
	if (alpha <= 0.0)
		return 0;

	/* Succeeded: the colors back from their weighted sums. */
	red /= alpha;
	green /= alpha;
	blue /= alpha;
	return ((uint32_t)(alpha + 0.5) << 24) | ((uint32_t)(red + 0.5) << 16) | ((uint32_t)(green + 0.5) << 8) | (uint32_t)(blue + 0.5);
}
