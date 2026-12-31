/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Pins: how far the boxes that stay with the viewport (fixed and sticky
 * ones) are moved down by a scroll of the page, kept as a few numbers so that
 * the drawing can move a painted page's items for another scroll without
 * running the layout (see sticky.c, which moves the boxes and takes its
 * vertical positions from this file).
 */

#include "layout/layout.h"

/*
 * Gives how far a pin moves its box down at a scroll of the page: a fixed
 * box by the scroll plus its lead, a sticky box as sticky_axis moves it
 * (the trail offset first, so that the lead one wins, then the limits).
 */
layout_unit
layout_pin_shift(
	const struct layout_pin *pin,
	layout_unit scroll_y)
{
	layout_unit moved;

	/* A fixed box in the viewport stays where the viewport is. */
	if (pin->kind == LAYOUT_PIN_FIXED)
		return scroll_y + pin->lead;

	/* A pin that holds nothing leaves its box where it was painted. */
	if (pin->kind != LAYOUT_PIN_STICKY)
		return pin->baked;

	/* The trail offset first, so that the lead one wins. */
	moved = 0;
	if (pin->has_trail && scroll_y + pin->trail < 0)
		moved = scroll_y + pin->trail;
	if (pin->has_lead && moved < scroll_y + pin->lead)
		moved = scroll_y + pin->lead;

	/* The limits the containing block's content box gives hold a box that moved. */
	if (moved != 0) {
		if (moved > pin->high)
			moved = pin->high;
		if (moved < pin->low)
			moved = pin->low;
	}

	/* Reports how far the box is moved. */
	return moved;
}

/*
 * Gives the whole pixel at or above a scroll of the page (below it for a
 * negative one): where the boxes that stay with the viewport are placed while
 * a list that may be kept over scrolls is painted.
 */
layout_unit
layout_whole_scroll(
	layout_unit scroll_y)
{
	layout_unit rest;

	/* The fraction, taken downward. */
	rest = scroll_y % LAYOUT_UNIT;
	if (rest < 0)
		rest += LAYOUT_UNIT;
	return scroll_y - rest;
}

/*
 * Tells whether the items painted with the pins painted draw at scroll_y what
 * painting the page again would draw when each is moved by its pin: each pin
 * is of the same kind, moves its box to where the tree has it now
 * (now[].baked) and, at the whole scroll a painting places the boxes at
 * (layout_whole_scroll), by a whole number of pixels from where it was
 * painted, so that no edge rounds otherwise.  count is the number of both
 * tables (the first is none).
 */
int
layout_pins_follow(
	const struct layout_pin *painted,
	const struct layout_pin *now,
	uint32_t count,
	layout_unit scroll_y)
{
	layout_unit shift;
	layout_unit moved;
	layout_unit whole;
	uint32_t index;

	/* Each pin. */
	whole = layout_whole_scroll(scroll_y);
	for (index = 1U; index < count; index++) {
		if (painted[index].kind != now[index].kind)
			return 0;
		if (painted[index].kind == LAYOUT_PIN_NONE)
			continue;

		/* The painted pin moves the box to where the tree moved it. */
		shift = layout_pin_shift(&painted[index], scroll_y);
		if (shift != now[index].baked)
			return 0;

		/* A painting places the box at the whole scroll, so a whole move from the list's place rounds alike. */
		moved = layout_pin_shift(&painted[index], whole) - painted[index].baked;
		if (moved % LAYOUT_UNIT != 0)
			return 0;
	}

	/* Every pin follows. */
	return 1;
}

/*
 * Makes the pin of a sticky box against the viewport: start and end are the
 * top and the bottom of its border box where the flow put it, the insets are
 * the top and bottom offsets (has_lead and has_trail say whether it has
 * them), and the limits are the top and the bottom of its containing block's
 * content box (the table's, for a cell, row or row group of a table) less the
 * box's margins.
 */
void
layout_pin_sticky(
	struct layout_pin *pin,
	layout_unit start,
	layout_unit end,
	layout_unit viewport_height,
	int has_lead,
	layout_unit lead_inset,
	int has_trail,
	layout_unit trail_inset,
	layout_unit limit_start,
	layout_unit limit_end)
{
	layout_unit room_up;
	layout_unit room_down;

	/* Where the offsets put the border box against the viewport. */
	pin->kind = LAYOUT_PIN_STICKY;
	pin->has_lead = has_lead;
	pin->has_trail = has_trail;
	pin->lead = lead_inset - start;
	pin->trail = viewport_height - trail_inset - end;

	/* How far up and down the containing block's content box lets it move (at most up to the top, and down to the bottom). */
	room_up = limit_start - start;
	if (room_up > 0)
		room_up = 0;
	room_down = limit_end - end;
	if (room_down < 0)
		room_down = 0;
	pin->low = room_up;
	pin->high = room_down;
	pin->baked = 0;
}
