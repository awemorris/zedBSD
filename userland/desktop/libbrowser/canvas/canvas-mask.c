/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's masks, the alphas of the pieces of shapes, and the drawing
 * of quads of whole pixels into the pixels of a canvas with them.
 */

#include "canvas/canvas.h"
#include "base/stats.h"
#include "userland/desktop/portable.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void canvas_quad_paint(struct canvas_output *out, enum canvas_run_kind kind, const struct canvas_quad *quad, const struct canvas_mask *mask);

/* The serial the next mask takes; changed atomically, as pages may make masks on their own threads. */
static uint64_t canvas_mask_serial = 1;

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
