/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rectangle of a screen recording of a part of the display
 * (record-area.h): where a point is on it, and how a press moves its sides,
 * moves the whole of it or draws a new one.
 *
 * The sides follow the pointer from where the press was, so a press does not
 * move anything by itself.  A dragged side that crosses the one opposite
 * takes its place, when there is room for the least side on that side of it.
 */

#include "record-area.h"

#include <stddef.h>

/* The eight marks: their part and which side each drags (-1: the left or the top, 1: the right or the bottom, 0: neither). */
struct area_mark {
	enum record_area_part part;
	int horizontal;
	int vertical;
};

/* The marks in the order they are looked at: the corners before the sides, so that a corner wins a tie. */
static const struct area_mark area_marks[] = {
	{ RECORD_AREA_NW, -1, -1 },
	{ RECORD_AREA_NE, 1, -1 },
	{ RECORD_AREA_SE, 1, 1 },
	{ RECORD_AREA_SW, -1, 1 },
	{ RECORD_AREA_N, 0, -1 },
	{ RECORD_AREA_E, 1, 0 },
	{ RECORD_AREA_S, 0, 1 },
	{ RECORD_AREA_W, -1, 0 }
};

static uint32_t area_usable(uint32_t side);
static uint32_t area_least(uint32_t side);
static int32_t area_even(int64_t place, uint32_t limit);
static const struct area_mark *area_mark_of(enum record_area_part part);
static enum record_area_part area_part_of(int horizontal, int vertical);
static void area_axis(int32_t old_start, uint32_t old_length, int direction, int32_t moved, uint32_t display, int32_t *start, uint32_t *length, int *now);
static void area_draw(struct record_area *area, int32_t x, int32_t y);

/*
 * Keeps the rectangle there is when it fits the display, else takes the
 * middle of it: 60% of each side.
 */
void
record_area_begin(
	struct record_area *area,
	uint32_t display_width,
	uint32_t display_height)
{
	uint32_t usable_width;
	uint32_t usable_height;
	uint32_t least_width;
	uint32_t least_height;
	int fits;

	/* The display the rectangle lies on, and no press held. */
	area->display_width = display_width;
	area->display_height = display_height;
	area->holding = 0U;
	area->held = RECORD_AREA_OUTSIDE;
	area->grabbed = RECORD_AREA_OUTSIDE;

	/* The even part of the display the rectangle may use, and its least sides there. */
	usable_width = area_usable(display_width);
	usable_height = area_usable(display_height);
	least_width = area_least(display_width);
	least_height = area_least(display_height);

	/* The rectangle chosen before, while it still fits. */
	fits = 0;
	if (area->width >= least_width &&
	    area->height >= least_height &&
	    area->x >= 0 &&
	    area->y >= 0 &&
	    (uint32_t)area->x + area->width <= usable_width &&
	    (uint32_t)area->y + area->height <= usable_height)
		fits = 1;
	if (fits)
		return;

	/* The middle of the display, 60% of each side and never below the least. */
	area->width = (uint32_t)(((uint64_t)usable_width * 3U / 5U) & ~(uint64_t)1U);
	if (area->width < least_width)
		area->width = least_width;

	/* The same for the height. */
	area->height = (uint32_t)(((uint64_t)usable_height * 3U / 5U) & ~(uint64_t)1U);
	if (area->height < least_height)
		area->height = least_height;

	/* Centred, on even pixels. */
	area->x = area_even((int64_t)(usable_width - area->width) / 2, usable_width);
	area->y = area_even((int64_t)(usable_height - area->height) / 2, usable_height);
}

/*
 * Tells what a point is on: the nearest mark within reach of it, else the
 * inside of the rectangle, else neither.
 */
enum record_area_part
record_area_at(
	const struct record_area *area,
	int32_t x,
	int32_t y,
	int32_t reach)
{
	const struct area_mark *mark;
	enum record_area_part part;
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;
	int64_t mark_x;
	int64_t mark_y;
	int64_t dx;
	int64_t dy;
	int64_t distance;
	int64_t nearest;
	size_t index;

	/* The rectangle's sides. */
	left = area->x;
	top = area->y;
	right = left + area->width;
	bottom = top + area->height;

	/* The nearest of the marks whose square of reach holds the point. */
	part = RECORD_AREA_OUTSIDE;
	nearest = 0;
	for (index = 0U; index < sizeof(area_marks) / sizeof(area_marks[0]); index++) {
		mark = &area_marks[index];

		/* Where the mark is: a side's in the middle of it. */
		mark_x = (left + right) / 2;
		if (mark->horizontal < 0)
			mark_x = left;

		/* The right side's marks are on it. */
		if (mark->horizontal > 0)
			mark_x = right;

		/* Halfway down, unless the mark is on the top or the bottom. */
		mark_y = (top + bottom) / 2;
		if (mark->vertical < 0)
			mark_y = top;

		/* The bottom side's marks are on it. */
		if (mark->vertical > 0)
			mark_y = bottom;

		/* Only within reach of it both ways. */
		dx = x - mark_x;
		dy = y - mark_y;
		if (dx > reach ||
		    dx < -(int64_t)reach ||
		    dy > reach ||
		    dy < -(int64_t)reach)
			continue;

		/* The nearer one, the first of two as near. */
		distance = dx * dx + dy * dy;
		if (part != RECORD_AREA_OUTSIDE && distance >= nearest)
			continue;

		/* The nearest mark so far. */
		part = mark->part;
		nearest = distance;
	}

	/* A mark within reach wins over the inside. */
	if (part != RECORD_AREA_OUTSIDE)
		return part;

	/* The inside of the rectangle. */
	if (x >= left &&
	    x < right &&
	    y >= top &&
	    y < bottom)
		return RECORD_AREA_INSIDE;

	/* Succeeded: neither. */
	return RECORD_AREA_OUTSIDE;
}

/*
 * Starts a press at a point; what it is on decides what the movement does.
 */
void
record_area_press(
	struct record_area *area,
	int32_t x,
	int32_t y,
	int32_t reach)
{
	/* What was pressed, and where the press and the rectangle were. */
	area->held = record_area_at(area, x, y, reach);
	area->grabbed = area->held;
	area->from_x = x;
	area->from_y = y;
	area->old[0] = area->x;
	area->old[1] = area->y;
	area->old[2] = (int32_t)area->width;
	area->old[3] = (int32_t)area->height;
	area->holding = 1U;
}

/*
 * Follows the press to a point: the rectangle moved, a mark's sides dragged,
 * or a new rectangle drawn.
 */
void
record_area_move(
	struct record_area *area,
	int32_t x,
	int32_t y)
{
	const struct area_mark *mark;
	uint32_t usable_width;
	uint32_t usable_height;
	int32_t dx;
	int32_t dy;
	int horizontal;
	int vertical;
	int32_t start;
	uint32_t length;

	/* Only while pressed. */
	if (area->holding == 0U)
		return;

	/* A press outside draws a new rectangle. */
	if (area->held == RECORD_AREA_OUTSIDE) {
		area_draw(area, x, y);
		return;
	}

	/* How far the pointer went from the press. */
	dx = x - area->from_x;
	dy = y - area->from_y;

	/* A press inside moves the whole rectangle, no further than the display. */
	if (area->held == RECORD_AREA_INSIDE) {
		usable_width = area_usable(area->display_width);
		usable_height = area_usable(area->display_height);
		area->x = area_even((int64_t)area->old[0] + dx, usable_width - area->width);
		area->y = area_even((int64_t)area->old[1] + dy, usable_height - area->height);
		return;
	}

	/* A mark drags its side or sides. */
	mark = area_mark_of(area->held);
	horizontal = mark->horizontal;
	vertical = mark->vertical;
	if (mark->horizontal != 0) {
		area_axis(area->old[0], (uint32_t)area->old[2], mark->horizontal, dx, area->display_width, &start, &length, &horizontal);
		area->x = start;
		area->width = length;
	}

	/* The side along the other axis. */
	if (mark->vertical != 0) {
		area_axis(area->old[1], (uint32_t)area->old[3], mark->vertical, dy, area->display_height, &start, &length, &vertical);
		area->y = start;
		area->height = length;
	}

	/* The mark the pointer holds now. */
	area->grabbed = area_part_of(horizontal, vertical);
}

/*
 * Ends the press; a new rectangle that stayed below the least side gives way
 * to the old one.
 */
void
record_area_release(
	struct record_area *area)
{
	uint32_t least_width;
	uint32_t least_height;

	/* Only a press that drew a new rectangle can have left a small one. */
	if (area->holding == 2U) {
		least_width = area_least(area->display_width);
		least_height = area_least(area->display_height);
		if (area->width < least_width || area->height < least_height) {
			area->x = area->old[0];
			area->y = area->old[1];
			area->width = (uint32_t)area->old[2];
			area->height = (uint32_t)area->old[3];
		}
	}

	/* The press is over. */
	area->holding = 0U;
	area->held = RECORD_AREA_OUTSIDE;
	area->grabbed = RECORD_AREA_OUTSIDE;
}

/*
 * Moves the rectangle by (dx, dy), kept inside the display and on even pixels.
 */
void
record_area_nudge(
	struct record_area *area,
	int32_t dx,
	int32_t dy)
{
	uint32_t usable_width;
	uint32_t usable_height;

	/* A press in hand moves it on its own. */
	if (area->holding != 0U)
		return;

	/* No further than the display. */
	usable_width = area_usable(area->display_width);
	usable_height = area_usable(area->display_height);
	area->x = area_even((int64_t)area->x + dx, usable_width - area->width);
	area->y = area_even((int64_t)area->y + dy, usable_height - area->height);
}

/*
 * Gives the pixels of a distance in units of the screen, of which ui_size
 * cover pixels.
 */
int32_t
record_area_pixels(
	int32_t ui,
	uint32_t ui_size,
	uint32_t pixels)
{
	/* A screen without a size gives the distance as it is. */
	if (ui_size == 0U)
		return ui;

	/* Succeeded: rounded towards zero. */
	return (int32_t)((int64_t)ui * (int64_t)pixels / (int64_t)ui_size);
}

/* Gives the even part of a side of the display. */
static uint32_t
area_usable(
	uint32_t side)
{
	/* Succeeded: an odd last row or column is left out. */
	return side & ~1U;
}

/* Gives the least side of a rectangle on a side of the display. */
static uint32_t
area_least(
	uint32_t side)
{
	uint32_t usable;

	/* A display narrower than the least gives all of itself. */
	usable = area_usable(side);
	if (usable < RECORD_AREA_LEAST)
		return usable;

	/* Succeeded: the least side. */
	return RECORD_AREA_LEAST;
}

/* Gives a place held between 0 and limit, on an even pixel. */
static int32_t
area_even(
	int64_t place,
	uint32_t limit)
{
	/* Inside first, then down to the even pixel. */
	if (place < 0)
		place = 0;

	/* No further than the limit. */
	if (place > (int64_t)limit)
		place = (int64_t)limit;

	/* Succeeded: the even place. */
	return (int32_t)(place & ~(int64_t)1);
}

/* Finds the mark of a part that is one. */
static const struct area_mark *
area_mark_of(
	enum record_area_part part)
{
	size_t index;

	/* The mark of that part. */
	for (index = 0U; index < sizeof(area_marks) / sizeof(area_marks[0]); index++) {
		if (area_marks[index].part == part)
			return &area_marks[index];
	}

	/* Succeeded: never reached for a mark's part; the first stands in. */
	return &area_marks[0];
}

/* Gives the part of the mark that drags these sides. */
static enum record_area_part
area_part_of(
	int horizontal,
	int vertical)
{
	size_t index;

	/* The mark of those sides. */
	for (index = 0U; index < sizeof(area_marks) / sizeof(area_marks[0]); index++) {
		if (area_marks[index].horizontal == horizontal && area_marks[index].vertical == vertical)
			return area_marks[index].part;
	}

	/* Succeeded: no side. */
	return RECORD_AREA_INSIDE;
}

/*
 * Drags one side of the rectangle along one axis: direction says which side
 * the press took (-1 the left or top one, 1 the right or bottom one), moved
 * how far the pointer went.  The other side stays put.  Past it the dragged
 * side takes its place when there is room for the least side beyond it, else
 * the rectangle stays at its least.  now says which side the pointer holds.
 */
static void
area_axis(
	int32_t old_start,
	uint32_t old_length,
	int direction,
	int32_t moved,
	uint32_t display,
	int32_t *start,
	uint32_t *length,
	int *now)
{
	uint32_t usable;
	uint32_t least;
	int32_t anchor;
	int32_t place;
	int low;

	/* The side that stays, and where the pointer takes the other one. */
	usable = area_usable(display);
	least = area_least(display);
	if (direction < 0) {
		anchor = old_start + (int32_t)old_length;
		place = area_even((int64_t)old_start + moved, usable);
	} else {
		anchor = old_start;
		place = area_even((int64_t)old_start + old_length + moved, usable);
	}

	/* Which side of the anchor the dragged side is on: it crosses only where the least side fits. */
	low = 0;
	if (direction < 0)
		low = 1;

	/* The dragged side on the right or the bottom crosses to the left or top. */
	if (direction < 0 &&
	    place > anchor &&
	    usable - (uint32_t)anchor >= least)
		low = 0;
	if (direction > 0 &&
	    place < anchor &&
	    (uint32_t)anchor >= least)
		low = 1;

	/* The least side from the anchor, or as far as the pointer took it. */
	if (low) {
		if (place > anchor - (int32_t)least)
			place = anchor - (int32_t)least;

		/* The dragged side is the left or top one now. */
		*start = place;
		*length = (uint32_t)(anchor - place);
		*now = -1;
		return;
	}

	/* The least side, at least, from the anchor. */
	if (place < anchor + (int32_t)least)
		place = anchor + (int32_t)least;

	/* The anchor is the left or top side. */
	*start = anchor;
	*length = (uint32_t)(place - anchor);

	/* Succeeded: the pointer holds the right or bottom side. */
	*now = 1;
}

/* Draws a new rectangle from where the press was to a point; a point where the press was changes nothing yet. */
static void
area_draw(
	struct record_area *area,
	int32_t x,
	int32_t y)
{
	uint32_t usable_width;
	uint32_t usable_height;
	int32_t from_x;
	int32_t from_y;
	int32_t to_x;
	int32_t to_y;

	/* A press that has not moved keeps the old rectangle. */
	if (area->holding == 1U &&
	    x == area->from_x &&
	    y == area->from_y)
		return;
	area->holding = 2U;

	/* The press and the pointer, on even pixels of the display. */
	usable_width = area_usable(area->display_width);
	usable_height = area_usable(area->display_height);
	from_x = area_even(area->from_x, usable_width);
	from_y = area_even(area->from_y, usable_height);
	to_x = area_even(x, usable_width);
	to_y = area_even(y, usable_height);

	/* The rectangle between them, whichever way it was drawn. */
	area->x = from_x;
	if (to_x < from_x)
		area->x = to_x;

	/* The top is the higher of the two. */
	area->y = from_y;
	if (to_y < from_y)
		area->y = to_y;

	/* The width between them. */
	area->width = (uint32_t)(from_x - to_x);
	if (to_x > from_x)
		area->width = (uint32_t)(to_x - from_x);

	/* The height between them. */
	area->height = (uint32_t)(from_y - to_y);
	if (to_y > from_y)
		area->height = (uint32_t)(to_y - from_y);
}
