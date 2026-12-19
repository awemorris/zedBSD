/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas: the picture a <canvas> element's 2D context draws, with the
 * state it draws by.
 *
 * This module is pure computation over memory its caller gives it: it
 * touches no DOM, no script and no thread.  The pixels are an img_bitmap
 * (0xAARRGGBB, straight alpha, the form the display list, both renderers,
 * getImageData and putImageData all take), made by img_bitmap_create so
 * that a committed frame can hold them (img_hold_retain) while the
 * canvas is drawn into again (canvas_touch makes them the canvas's own).
 *
 * The pixels are made when the canvas is first drawn into (an opaque
 * canvas, whose first picture is black, has them at once), so a canvas
 * nobody draws on costs no memory.  A canvas whose size is empty or too
 * large, or whose pixels could not be had, has no bitmap: drawing on it
 * does nothing and reading it gives transparent black.
 */

#ifndef KEILAND_BROWSER_CANVAS_H
#define KEILAND_BROWSER_CANVAS_H

#include "image/image.h"

#include <stddef.h>
#include <stdint.h>

/*
 * What the page must be told after a canvas changed: nothing, that its
 * picture must be painted again, or that it must be laid out again (the
 * bitmap came, went or changed size, so the box's image is another).
 */
#define CANVAS_NOTE_NONE	0
#define CANVAS_NOTE_PAINT	1
#define CANVAS_NOTE_LAYOUT	2

/* The longest side of a canvas, in pixels. */
#define CANVAS_SIDE_MAX		16384

/* What a shape is painted with: a color (0xAARRGGBB, straight alpha). */
struct canvas_paint {
	uint32_t color;
};

/* The state the drawing operations read: how fills and strokes are painted. */
struct canvas_state {
	struct canvas_paint fill;
	struct canvas_paint stroke;
	float line_width;
};

/*
 * One canvas: its pixels and its drawing state.  width and height are the
 * size the canvas has now (the element's attributes at the last reset);
 * the bitmap has that size, or no pixels.  An opaque canvas (the context
 * was made with alpha: false) keeps every pixel's alpha at 255.
 */
struct canvas_surface {
	struct img_bitmap bitmap;
	int width;
	int height;
	int opaque;
	struct canvas_state state;
};

/* The surface (canvas-surface.c). */
void canvas_state_reset(struct canvas_state *state);
void canvas_surface_init(struct canvas_surface *surface, int opaque);
void canvas_surface_release(struct canvas_surface *surface);
int canvas_surface_reset(struct canvas_surface *surface, int width, int height);
int canvas_touch(struct canvas_surface *surface, int *note);
void canvas_read(const struct canvas_surface *surface, int64_t x, int64_t y, int64_t width, int64_t height, uint8_t *rgba);
void canvas_write(struct canvas_surface *surface, const uint8_t *rgba, int64_t image_width, int64_t image_height, int64_t x, int64_t y, int64_t dirty_x, int64_t dirty_y, int64_t dirty_width, int64_t dirty_height, int *note);

/* The drawing (canvas-draw.c). */
void canvas_fill_rect(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
void canvas_clear_rect(struct canvas_surface *surface, double x, double y, double width, double height, int *note);
void canvas_stroke_rect(struct canvas_surface *surface, double x, double y, double width, double height, int *note);

#endif
