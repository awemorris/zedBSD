/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Drawing the loader menu into a picture in memory: rectangles, rounded
 * rectangles and frames, the check mark and the arrows, and text from the
 * menu's font tables.  Edges are smoothed against what the picture holds.
 * Nothing is written outside the picture or the clip, whatever the
 * coordinates; a box with no width or height draws nothing.
 */

#ifndef ZBL_CANVAS_H
#define ZBL_CANVAS_H

#include <stddef.h>
#include <stdint.h>

#include "menu-font.h"

/* A picture in memory: 0x00RRGGBB in each pixel, stride pixels a row. */
struct zbl_canvas {
	uint32_t *pixels;
	uint32_t width;
	uint32_t height;
	uint32_t stride;
	int clip_left;
	int clip_top;
	int clip_right;
	int clip_bottom;
};

/* Which way an arrow points; LEFT and RIGHT are triangles, UP and DOWN have a stem. */
enum zbl_canvas_way {
	ZBL_CANVAS_LEFT,
	ZBL_CANVAS_RIGHT,
	ZBL_CANVAS_UP,
	ZBL_CANVAS_DOWN
};

void zbl_canvas_init(struct zbl_canvas *canvas, uint32_t *pixels, uint32_t width, uint32_t height, uint32_t stride);
void zbl_canvas_clip(struct zbl_canvas *canvas, int left, int top, int right, int bottom);
void zbl_canvas_fill(struct zbl_canvas *canvas, int left, int top, int width, int height, uint32_t color);
void zbl_canvas_round(struct zbl_canvas *canvas, int left, int top, int width, int height, int radius, uint32_t color);
void zbl_canvas_frame(struct zbl_canvas *canvas, int left, int top, int width, int height, int radius, int line, uint32_t color);
void zbl_canvas_check(struct zbl_canvas *canvas, int left, int top, int size, uint32_t color);
void zbl_canvas_arrow(struct zbl_canvas *canvas, int left, int top, int size, enum zbl_canvas_way way, uint32_t color);
int zbl_text_width(const struct zbl_font *font, int pixels, const char *text, size_t length);
int zbl_text_draw(struct zbl_canvas *canvas, const struct zbl_font *font, int pixels, int left, int baseline, uint32_t color, const char *text, size_t length);

#endif
