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
#include "text/text.h"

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

/* How many font families a canvas font names, the longest name kept (in UTF-16 units) and the longest text of a font. */
#define CANVAS_FAMILIES_MAX	8
#define CANVAS_FAMILY_UNITS	64
#define CANVAS_FONT_TEXT	320

/* The values of textAlign, textBaseline and direction. */
enum canvas_align {
	CANVAS_ALIGN_START,
	CANVAS_ALIGN_END,
	CANVAS_ALIGN_LEFT,
	CANVAS_ALIGN_RIGHT,
	CANVAS_ALIGN_CENTER
};

enum canvas_baseline {
	CANVAS_BASELINE_ALPHABETIC,
	CANVAS_BASELINE_TOP,
	CANVAS_BASELINE_HANGING,
	CANVAS_BASELINE_MIDDLE,
	CANVAS_BASELINE_IDEOGRAPHIC,
	CANVAS_BASELINE_BOTTOM
};

enum canvas_direction {
	CANVAS_DIRECTION_LTR,
	CANVAS_DIRECTION_RTL,
	CANVAS_DIRECTION_INHERIT
};

/*
 * The font a context measures text with: its size in pixels, its weight
 * and style, the family names (UTF-16, in order) and the text the font
 * attribute reads as.  monospace is set when the last generic family
 * named is monospace.
 */
struct canvas_font {
	float size;
	int weight;
	int italic;
	int monospace;
	size_t family_count;
	size_t family_length[CANVAS_FAMILIES_MAX];
	uint16_t family[CANVAS_FAMILIES_MAX][CANVAS_FAMILY_UNITS];
	char text[CANVAS_FONT_TEXT];
};

/* What a shape is painted with: a color (0xAARRGGBB, straight alpha). */
struct canvas_paint {
	uint32_t color;
};

/* The state the drawing operations read: how fills and strokes are painted, and how text is measured. */
struct canvas_state {
	struct canvas_paint fill;
	struct canvas_paint stroke;
	float line_width;
	struct canvas_font font;
	int align;
	int baseline;
	int direction;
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
	/* Cleared when something of another origin was drawn on the canvas: its pixels may then not be read out of the page. */
	int origin_clean;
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
uint32_t canvas_composite_pixel(uint32_t destination, uint32_t color, unsigned coverage);

/* A picture drawn onto the canvas (canvas-image.c). */
void canvas_draw_image(struct canvas_surface *surface, const struct img_bitmap *source, double sx, double sy, double sw, double sh, double dx, double dy, double dw, double dh, int *note);

/* Measuring text (canvas-text.c): the twelve numbers of a TextMetrics, in the order of its members. */
#define CANVAS_METRICS 12
int canvas_measure(const struct canvas_state *state, int rtl, struct text_system *system, const struct text_font *font, const uint32_t *code_points, size_t count, double metrics[CANVAS_METRICS]);

#endif
