/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pieces a drawing on a canvas is made of: rectangles of whole pixels
 * with a color, a coverage and, when the shape has edges inside them, a
 * mask that says how much of each pixel they cover (canvas-mask.c).  A
 * glyph of a text is such a rectangle with its own mask.  None of them
 * knows a GPU or the DOM.
 */

#ifndef KEILAND_BROWSER_CANVAS_LOG_H
#define KEILAND_BROWSER_CANVAS_LOG_H

#include <stddef.h>
#include <stdint.h>

/*
 * Where a drawing writes its pixels: the pixel (x, y) of the canvas, inside
 * left..right and top..bottom (which are inside the canvas), is
 * pixels[(y - top) * stride + (x - left)].  The canvas's surface points it
 * at its bitmap once the pixels are the canvas's own (canvas_touch).
 */
struct canvas_output {
	uint32_t *pixels;
	int stride;
	int left;
	int top;
	int right;
	int bottom;
};

/*
 * A mask: how much of each pixel a piece of a shape covers.  It never
 * changes after it is made, and refs is changed atomically: the records of
 * a drawing, the cache of the glyphs and the frames may hold it on their
 * own threads.
 */
struct canvas_mask {
	unsigned refs;
	/* A number no other mask of the program had. */
	uint64_t serial;
	int width;
	int height;
	/* width by height alphas, row by row. */
	unsigned char *alpha;
};

/* How the quads of a run change the pixels. */
enum canvas_run_kind {
	CANVAS_RUN_OVER,
	CANVAS_RUN_CLEAR
};

/*
 * One rectangle of whole pixels: its edges, its color (0xAARRGGBB, straight
 * alpha, the global alpha in it), its coverage (0 to 255), and the mask that
 * covers it too (its place in the batch's masks plus one; 0 for none) with
 * the mask's texel at the rectangle's top left.
 */
struct canvas_quad {
	int left;
	int top;
	int right;
	int bottom;
	uint32_t color;
	uint32_t coverage;
	uint32_t mask;
	int mask_x;
	int mask_y;
};

/* The masks and the quads (canvas-mask.c). */
struct canvas_mask *canvas_mask_create(int width, int height);
void canvas_mask_retain(struct canvas_mask *mask);
void canvas_mask_release(struct canvas_mask *mask);
void canvas_quads_paint(struct canvas_output *out, enum canvas_run_kind kind, const struct canvas_quad *quads, size_t count, struct canvas_mask *const *masks);

#endif
