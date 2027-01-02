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

static layout_unit pin_sticky_shift(const struct layout_pin *pin, layout_unit scroll);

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

	/* Reports how far the box is moved. */
	moved = pin_sticky_shift(pin, scroll_y);
	return moved;
}

/*
 * Gives how far down a pin of a tree's list moves its box at a scroll of the
 * page from where the box was painted.  A pin of the rolled scroller moves as
 * the tree's pin that moves the scroller itself; the number 0, one outside the
 * table and a pin that holds nothing move nothing.
 */
layout_unit
layout_pin_moved(
	const struct layout_pin *pins,
	uint32_t count,
	uint32_t pin,
	layout_unit scroll_y)
{
	const struct layout_pin *held;
	layout_unit shift;

	/* A number that names no pin moves nothing. */
	if (pin == 0 || pin >= count)
		return 0;

	/* A pin of the rolled scroller is moved by what moves the scroller. */
	if (pins[pin].kind == LAYOUT_PIN_ROLL || pins[pin].kind == LAYOUT_PIN_ROLL_STICKY) {
		pin = pins[pin].outer;
		if (pin == 0 || pin >= count)
			return 0;
	}

	/* A pin that holds nothing moves nothing. */
	held = &pins[pin];
	if (held->kind == LAYOUT_PIN_NONE)
		return 0;

	/* The box's move at this scroll less the move it was painted with. */
	shift = layout_pin_shift(held, scroll_y);
	return shift - held->baked;
}

/*
 * Gives how far up an item of a pin stands from where it was painted when the
 * rolled scroller is at roll_y: the content by how far the scroller scrolled
 * on, and a box that sticks to it less by how much more it sticks.  Any other
 * pin gives 0.
 */
layout_unit
layout_pin_rolled(
	const struct layout_pin *pin,
	layout_unit roll_y)
{
	layout_unit on;
	layout_unit sticks;

	/* Only the pins of the rolled scroller. */
	if (pin->kind != LAYOUT_PIN_ROLL && pin->kind != LAYOUT_PIN_ROLL_STICKY)
		return 0;

	/* The content moves up as the scroller scrolls on. */
	on = roll_y - pin->rolled;
	if (pin->kind == LAYOUT_PIN_ROLL)
		return on;

	/* A box that sticks is also moved down by how much more it sticks. */
	sticks = pin_sticky_shift(pin, roll_y);
	return on - (sticks - pin->baked);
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
	pin->port_block = 0;
}

/*
 * The sticky pass's move of one axis for a pin at a scroll: the trail offset
 * first, so that the lead one wins, then the limits hold a box that moved.
 * A box limited by its scroller itself (port_block) moves with the content
 * while those limits stay, so its rooms change with the scroll.
 */
static layout_unit
pin_sticky_shift(
	const struct layout_pin *pin,
	layout_unit scroll)
{
	layout_unit moved;
	layout_unit low;
	layout_unit high;

	/* How far back and on the limits let the box move at this scroll (never less than not at all). */
	low = pin->low;
	high = pin->high;
	if (pin->port_block) {
		low += scroll - pin->rolled;
		high += scroll - pin->rolled;
		if (low > 0)
			low = 0;
		if (high < 0)
			high = 0;
	}

	/* The trail offset first, so that the lead one wins. */
	moved = 0;
	if (pin->has_trail && scroll + pin->trail < 0)
		moved = scroll + pin->trail;
	if (pin->has_lead && moved < scroll + pin->lead)
		moved = scroll + pin->lead;

	/* The limits the containing block's content box gives hold a box that moved. */
	if (moved != 0) {
		if (moved > high)
			moved = high;
		if (moved < low)
			moved = low;
	}

	/* Reports how far the box is moved. */
	return moved;
}
