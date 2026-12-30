/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rectangle being chosen for a screen recording of a part of the display
 * (record-panel.c draws it, record.c records it): the rules alone, without
 * drawing, so that a host test runs them by themselves.
 *
 * Everything is in the display's own pixels (the picture as it is turned),
 * and the rectangle always lies inside the display with its place and sides
 * even.  It is at least RECORD_AREA_LEAST pixels a side, but while a new one
 * is being drawn outside the old one: that one may be smaller until the
 * press is let go, and then gives way to the old one.
 */

#ifndef KWL_RECORD_AREA_H
#define KWL_RECORD_AREA_H

#include <stdint.h>

/* The least side of a rectangle, in the display's pixels (a smaller display gives all of itself). */
#define RECORD_AREA_LEAST	128U

/* Where a point is on a rectangle: outside it, inside it, or on one of its eight marks. */
enum record_area_part {
	RECORD_AREA_OUTSIDE = 0,
	RECORD_AREA_INSIDE,
	RECORD_AREA_N,
	RECORD_AREA_NE,
	RECORD_AREA_E,
	RECORD_AREA_SE,
	RECORD_AREA_S,
	RECORD_AREA_SW,
	RECORD_AREA_W,
	RECORD_AREA_NW
};

/*
 * The rectangle and the press on it.  held is what was pressed, grabbed what
 * the pointer holds now (a mark dragged past the other side takes its place);
 * from is where the press was and old the rectangle then (x, y, width,
 * height).  holding is 0 with no press, 1 with one, and 2 once a press
 * outside started to draw a new rectangle.  It lives as long as the session's
 * panel does.
 */
struct record_area {
	uint32_t display_width;
	uint32_t display_height;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	enum record_area_part held;
	enum record_area_part grabbed;
	int32_t from_x;
	int32_t from_y;
	int32_t old[4];
	unsigned holding;
};

/* Keeps the rectangle there is when it fits the display, else takes the middle of it. */
void record_area_begin(struct record_area *area, uint32_t display_width, uint32_t display_height);

/* Tells what a point is on: a mark within reach of it (the nearest), the rectangle, or neither. */
enum record_area_part record_area_at(const struct record_area *area, int32_t x, int32_t y, int32_t reach);

/* Starts a press at a point. */
void record_area_press(struct record_area *area, int32_t x, int32_t y, int32_t reach);

/* Follows the press to a point: a mark's sides, the whole rectangle, or a new one being drawn. */
void record_area_move(struct record_area *area, int32_t x, int32_t y);

/* Ends the press; a new rectangle that stayed too small gives way to the old one. */
void record_area_release(struct record_area *area);

/* Moves the rectangle by (dx, dy), no further than the display; nothing while a press is held. */
void record_area_nudge(struct record_area *area, int32_t dx, int32_t dy);

/* Gives the pixels of a distance in units of the screen, of which ui_size cover pixels. */
int32_t record_area_pixels(int32_t ui, uint32_t ui_size, uint32_t pixels);

#endif
