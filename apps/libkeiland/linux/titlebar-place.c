/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the controls of the title bar go (titlebar-place.h).  The box takes
 * the room the others leave, between its least and most width, and leaves a
 * part of the bare bar after it to drag the window by.  When that room runs
 * short, the controls at the right give way, the last secondary one first,
 * then the last normal one; a primary one and the box stay.  Then the drag
 * room is given up.  A bar too narrow even for that hides what would not fit
 * or would lie over another part, so no two places ever overlap: the right
 * controls first, then the left ones, and a box that cannot be at its least
 * width is not shown.
 */

#include "apps/libkeiland/linux/titlebar-place.h"

#include <stddef.h>

/* The priority that stands for every one of a side. */
#define PLACE_ANY_PRIORITY	(KL_PRIORITY_SECONDARY + 1U)

static struct keiui_titlebar_item *place_measure(struct keiui_titlebar_item *items, unsigned count);
static int place_left_edge(const struct keiui_titlebar_item *items, unsigned count);
static int place_right_start(const struct keiui_titlebar_item *items, unsigned count, int right);
static unsigned place_shown(const struct keiui_titlebar_item *items, unsigned count, unsigned side);
static int place_hide_last(struct keiui_titlebar_item *items, unsigned count, unsigned side, unsigned priority);
static void place_positions(struct keiui_titlebar_item *items, unsigned count, int right);

/*
 * Reports whether a role is drawn as a picture alone: the navigation and the
 * reload, which also stand at the left.
 */
int
keiui_titlebar_is_picture(
	unsigned role)
{
	/* By the role. */
	switch (role) {
	case KL_CONTROL_BACK:
	case KL_CONTROL_FORWARD:
	case KL_CONTROL_HOME:
	case KL_CONTROL_UP:
	case KL_CONTROL_RELOAD:
		return 1;
	default:
		break;
	}

	/* A control with a label, or the box. */
	return 0;
}

/*
 * Places the controls on the bar: each one's part, place and whether it is
 * shown are written into its item.
 */
void
keiui_titlebar_place(
	struct keiui_titlebar_item *items,
	unsigned count,
	int width,
	int buttons_width)
{
	struct keiui_titlebar_item *box;
	unsigned right_count;
	unsigned left_count;
	int right;
	int least;
	int box_x;
	int right_start;
	int room;
	int apart;
	int hidden;
	int overlap;

	/* Every control is shown at first, with its width; the first box is the one that stretches. */
	box = place_measure(items, count);

	/* The right end of what the controls have: before the window's buttons when there are any. */
	right = width - KEIUI_TITLEBAR_EDGE;
	if (buttons_width > 0)
		right -= buttons_width + KEIUI_TITLEBAR_EDGE;

	/* The room the box and the drag need. */
	least = KEIUI_TITLEBAR_DRAG_ROOM;
	if (box != NULL)
		least += KEIUI_TITLEBAR_BOX_LEAST;

	/* The right controls give way while they leave too little: the secondary ones, then the normal ones. */
	for (;;) {
		box_x = place_left_edge(items, count);
		right_start = place_right_start(items, count, right);
		if (right_start - box_x >= least)
			break;

		/* The last secondary one first. */
		hidden = place_hide_last(items, count, KEIUI_TITLEBAR_RIGHT, KL_PRIORITY_SECONDARY);
		if (!hidden)
			hidden = place_hide_last(items, count, KEIUI_TITLEBAR_RIGHT, KL_PRIORITY_NORMAL);
		if (!hidden)
			break;
	}

	/* What would still lie over another part goes: the right controls first, then the left ones. */
	for (;;) {
		box_x = place_left_edge(items, count);
		right_start = place_right_start(items, count, right);
		right_count = place_shown(items, count, KEIUI_TITLEBAR_RIGHT);
		left_count = place_shown(items, count, KEIUI_TITLEBAR_LEFT);

		/* The right ones must start after the left ones; without right ones the left ones must end before the right end. */
		overlap = 0;
		if (right_count > 0U) {
			if (right_start < box_x)
				overlap = 1;
		} else if (left_count > 0U) {
			if (box_x - KEIUI_TITLEBAR_GAP > right)
				overlap = 1;
		}
		if (!overlap)
			break;

		/* The last right one, else the last left one. */
		hidden = place_hide_last(items, count, KEIUI_TITLEBAR_RIGHT, PLACE_ANY_PRIORITY);
		if (!hidden)
			hidden = place_hide_last(items, count, KEIUI_TITLEBAR_LEFT, PLACE_ANY_PRIORITY);
		if (!hidden)
			break;
	}

	/* The box takes the room between, less the drag room, which it gives up only to keep its least width. */
	if (box != NULL) {
		box_x = place_left_edge(items, count);
		right_start = place_right_start(items, count, right);
		room = right_start - box_x;

		/* It keeps the gap before the right controls even then. */
		apart = 0;
		right_count = place_shown(items, count, KEIUI_TITLEBAR_RIGHT);
		if (right_count > 0U)
			apart = KEIUI_TITLEBAR_GAP;
		if (room - KEIUI_TITLEBAR_DRAG_ROOM >= KEIUI_TITLEBAR_BOX_LEAST) {
			box->place.width = room - KEIUI_TITLEBAR_DRAG_ROOM;
			if (box->place.width > KEIUI_TITLEBAR_BOX_MOST)
				box->place.width = KEIUI_TITLEBAR_BOX_MOST;
		} else if (room - apart >= KEIUI_TITLEBAR_BOX_LEAST) {
			box->place.width = KEIUI_TITLEBAR_BOX_LEAST;
		} else {
			box->shown = 0;
		}
	}

	/* Each shown control's place along the bar. */
	place_positions(items, count, right);
}

/* Gives each control its part, height and width and shows it; returns the first box (NULL for none). */
static struct keiui_titlebar_item *
place_measure(
	struct keiui_titlebar_item *items,
	unsigned count)
{
	struct keiui_titlebar_item *item;
	struct keiui_titlebar_item *box;
	unsigned index;
	int picture;
	int is_box;

	/* Each control in turn. */
	box = NULL;
	for (index = 0U; index < count; index++) {
		item = &items[index];
		item->shown = 1;
		item->place.x = 0;
		item->place.y = (KEIUI_TITLEBAR_HEIGHT - KEIUI_TITLEBAR_SIDE) / 2;
		item->place.height = KEIUI_TITLEBAR_SIDE;

		/* The navigation and the reload are squares at the left. */
		picture = keiui_titlebar_is_picture(item->role);
		if (picture) {
			item->side = KEIUI_TITLEBAR_LEFT;
			item->place.width = KEIUI_TITLEBAR_SIDE;
			continue;
		}

		/* The first box stretches; its width is given last. */
		is_box = 0;
		if (item->role == KL_CONTROL_BREADCRUMB || item->role == KL_CONTROL_SEARCH)
			is_box = 1;
		if (is_box && box == NULL) {
			item->side = KEIUI_TITLEBAR_BOX;
			item->place.width = 0;
			box = item;
			continue;
		}

		/* Every other one is at the right: a further box at its least width, else a button that fits its label. */
		item->side = KEIUI_TITLEBAR_RIGHT;
		item->place.width = item->label_width + KEIUI_TITLEBAR_LABEL_PADDING;
		if (is_box)
			item->place.width = KEIUI_TITLEBAR_BOX_LEAST;
	}

	/* The box to stretch. */
	return box;
}

/* Reports where the part after the left controls starts: the bar's left room when there are none. */
static int
place_left_edge(
	const struct keiui_titlebar_item *items,
	unsigned count)
{
	unsigned index;
	int x;

	/* Each shown left control with the gap after it. */
	x = KEIUI_TITLEBAR_EDGE;
	for (index = 0U; index < count; index++) {
		if (!items[index].shown || items[index].side != KEIUI_TITLEBAR_LEFT)
			continue;
		x += items[index].place.width + KEIUI_TITLEBAR_GAP;
	}

	/* Past the last one and its gap. */
	return x;
}

/* Reports where the right controls start when they end at right; right itself when there are none. */
static int
place_right_start(
	const struct keiui_titlebar_item *items,
	unsigned count,
	int right)
{
	unsigned index;
	unsigned shown;
	int x;

	/* Each shown right control and the gaps between them. */
	x = right;
	shown = 0U;
	for (index = 0U; index < count; index++) {
		if (!items[index].shown || items[index].side != KEIUI_TITLEBAR_RIGHT)
			continue;
		x -= items[index].place.width;
		if (shown > 0U)
			x -= KEIUI_TITLEBAR_GAP;
		shown++;
	}

	/* The left edge of the first one. */
	return x;
}

/* Reports how many controls of a side are shown. */
static unsigned
place_shown(
	const struct keiui_titlebar_item *items,
	unsigned count,
	unsigned side)
{
	unsigned index;
	unsigned shown;

	/* Each one of the side. */
	shown = 0U;
	for (index = 0U; index < count; index++) {
		if (items[index].shown && items[index].side == side)
			shown++;
	}

	/* How many. */
	return shown;
}

/* Hides the last shown control of a side with a priority (or PLACE_ANY_PRIORITY); 1 when one was hidden. */
static int
place_hide_last(
	struct keiui_titlebar_item *items,
	unsigned count,
	unsigned side,
	unsigned priority)
{
	struct keiui_titlebar_item *item;
	unsigned index;

	/* From the last one back. */
	for (index = count; index > 0U; index--) {
		item = &items[index - 1U];
		if (!item->shown || item->side != side)
			continue;

		/* Of the priority asked for. */
		if (priority != PLACE_ANY_PRIORITY && item->priority != priority)
			continue;

		/* It gives way. */
		item->shown = 0;
		return 1;
	}

	/* None to hide. */
	return 0;
}

/* Gives each shown control its place across the bar, and a hidden one no width. */
static void
place_positions(
	struct keiui_titlebar_item *items,
	unsigned count,
	int right)
{
	struct keiui_titlebar_item *item;
	unsigned index;
	int left_x;
	int right_x;
	int box_x;

	/* The three parts' starts. */
	left_x = KEIUI_TITLEBAR_EDGE;
	box_x = place_left_edge(items, count);
	right_x = place_right_start(items, count, right);

	/* Each control in turn, in its part. */
	for (index = 0U; index < count; index++) {
		item = &items[index];
		if (!item->shown) {
			item->place.width = 0;
			continue;
		}

		/* The side it is on. */
		if (item->side == KEIUI_TITLEBAR_LEFT) {
			item->place.x = left_x;
			left_x += item->place.width + KEIUI_TITLEBAR_GAP;
		} else if (item->side == KEIUI_TITLEBAR_BOX) {
			item->place.x = box_x;
		} else {
			item->place.x = right_x;
			right_x += item->place.width + KEIUI_TITLEBAR_GAP;
		}
	}
}
