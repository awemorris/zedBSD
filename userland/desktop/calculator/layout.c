/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The places of the card and the keys.
 *
 * The window holds the card of the expression and its answer above the card
 * of the keys.  The upper card takes about a third of the height, more when
 * the keys would grow too tall and less when they would grow too short.  The
 * keys share their card evenly, the leftover units spread among them.
 *
 * The history, when wished for, stands either in a pane at the right, the two
 * cards narrowed to the rest, or in the place of the keys' card, which then
 * holds no key.
 */

#include "layout.h"

#include <string.h>

/* The rows and columns of the Basic keys. */
#define LAYOUT_ROWS		5
#define LAYOUT_COLUMNS		4

/* The margin inside the keys' card and the space between keys. */
#define LAYOUT_PADDING		8
#define LAYOUT_KEY_GAP		6

/* The upper card's share of the height in hundredths, and its bounds. */
#define LAYOUT_DISPLAY_SHARE	34
#define LAYOUT_DISPLAY_MIN	150
#define LAYOUT_DISPLAY_MAX	220
#define LAYOUT_DISPLAY_LEAST	70

/* The tallest and the shortest a key grows. */
#define LAYOUT_KEY_TALLEST	96
#define LAYOUT_KEY_SHORTEST	48

/* The height of the keys' card for rows of keys of one height. */
#define LAYOUT_KEYPAD_FOR(key)	(LAYOUT_ROWS * (key) + (LAYOUT_ROWS - 1) * LAYOUT_KEY_GAP + 2 * LAYOUT_PADDING)

/*
 * The Basic keys, row by row.  It never changes.
 */
static const enum calc_key layout_basic[LAYOUT_ROWS][LAYOUT_COLUMNS] = {
	{CALC_KEY_CLEAR, CALC_KEY_PARENTHESIS, CALC_KEY_PERCENT, CALC_KEY_DIVIDE},
	{CALC_KEY_7, CALC_KEY_8, CALC_KEY_9, CALC_KEY_MULTIPLY},
	{CALC_KEY_4, CALC_KEY_5, CALC_KEY_6, CALC_KEY_SUBTRACT},
	{CALC_KEY_1, CALC_KEY_2, CALC_KEY_3, CALC_KEY_ADD},
	{CALC_KEY_0, CALC_KEY_POINT, CALC_KEY_DELETE, CALC_KEY_EQUALS}
};

static void layout_history_pane(struct calc_layout *layout, int width, int height, int gap, int history_width);
static int layout_display_height(int height, int gap);
static int layout_at_least_one(int value);
static void layout_keys(struct calc_layout *layout);

/*
 * Lays a window of width by height units out, its cards gap apart.
 *
 * The wish says where the history stands, if anywhere; NULL means nowhere.
 * A history over the keys takes their card's place, so no key is laid out.
 */
void
calc_layout_make(
	struct calc_layout *layout,
	int width,
	int height,
	int gap,
	const struct calc_layout_wish *wish)
{
	int display;
	int card_width;
	int over;

	/* The pane at the right, if any, narrows the cards at its left. */
	memset(layout, 0, sizeof(*layout));
	card_width = layout_at_least_one(width - 2 * gap);
	over = 0;
	if (wish != NULL)
		over = wish->history_over;
	if (wish != NULL && over == 0 && wish->history_width > 0) {
		layout_history_pane(layout, width, height, gap, wish->history_width);
		card_width = layout_at_least_one(layout->history.x - 2 * gap);
	}

	/* The two cards, one above the other, gap from each other and the edges. */
	display = layout_display_height(height, gap);
	layout->display.x = gap;
	layout->display.y = gap;
	layout->display.width = card_width;
	layout->display.height = display;
	layout->keypad.x = gap;
	layout->keypad.y = gap + display + gap;
	layout->keypad.width = card_width;
	layout->keypad.height = layout_at_least_one(height - layout->keypad.y - gap);

	/* The history in the keys' place, or the keys on the lower card. */
	if (over != 0) {
		layout->history = layout->keypad;
		return;
	}
	layout_keys(layout);
}

/*
 * Finds the key a place is on.
 *
 * A key holds its left and top edges but not its right and bottom ones.
 */
int
calc_layout_key_at(
	const struct calc_layout *layout,
	double x,
	double y)
{
	const struct kl_rect *rect;
	int i;

	/* The keys do not overlap, so the first that holds the place is the one. */
	for (i = 0; i < layout->key_count; i++) {
		rect = &layout->keys[i].rect;
		if (x >= rect->x && x < rect->x + rect->width &&
		    y >= rect->y && y < rect->y + rect->height)
			return i;
	}

	/* No key stands there. */
	return -1;
}

/* Places the history's pane at the right edge, as tall as the window inside the margins. */
static void
layout_history_pane(
	struct calc_layout *layout,
	int width,
	int height,
	int gap,
	int history_width)
{
	layout->history.x = width - gap - history_width;
	layout->history.y = gap;
	layout->history.width = history_width;
	layout->history.height = layout_at_least_one(height - 2 * gap);
}

/* Gives the height of the upper card. */
static int
layout_display_height(
	int height,
	int gap)
{
	int display;
	int rest;

	/* About a third of the window, within bounds. */
	display = height * LAYOUT_DISPLAY_SHARE / 100;
	if (display < LAYOUT_DISPLAY_MIN)
		display = LAYOUT_DISPLAY_MIN;
	if (display > LAYOUT_DISPLAY_MAX)
		display = LAYOUT_DISPLAY_MAX;

	/* The keys do not grow too tall, nor too short while this card can give. */
	rest = height - 3 * gap;
	if (rest - display > LAYOUT_KEYPAD_FOR(LAYOUT_KEY_TALLEST))
		display = rest - LAYOUT_KEYPAD_FOR(LAYOUT_KEY_TALLEST);
	if (rest - display < LAYOUT_KEYPAD_FOR(LAYOUT_KEY_SHORTEST))
		display = rest - LAYOUT_KEYPAD_FOR(LAYOUT_KEY_SHORTEST);
	if (display < LAYOUT_DISPLAY_LEAST)
		display = LAYOUT_DISPLAY_LEAST;

	/* Succeeded: the card's height. */
	return display;
}

/* Gives a length that a rectangle can have. */
static int
layout_at_least_one(
	int value)
{
	if (value < 1)
		return 1;

	/* Succeeded: the length as it is. */
	return value;
}

/* Places the keys, sharing the card's width and height among them. */
static void
layout_keys(
	struct calc_layout *layout)
{
	struct calc_key_place *place;
	int inner_width;
	int inner_height;
	int left;
	int top;
	int right;
	int bottom;
	int row;
	int column;

	/* The room inside the card's margins. */
	inner_width = layout->keypad.width - 2 * LAYOUT_PADDING;
	if (inner_width < 0)
		inner_width = 0;
	inner_height = layout->keypad.height - 2 * LAYOUT_PADDING;
	if (inner_height < 0)
		inner_height = 0;

	/* Each key starts at its share and ends a gap before the next one's. */
	for (row = 0; row < LAYOUT_ROWS; row++) {
		top = layout->keypad.y + LAYOUT_PADDING + row * (inner_height + LAYOUT_KEY_GAP) / LAYOUT_ROWS;
		bottom = layout->keypad.y + LAYOUT_PADDING + (row + 1) * (inner_height + LAYOUT_KEY_GAP) / LAYOUT_ROWS;
		for (column = 0; column < LAYOUT_COLUMNS; column++) {
			left = layout->keypad.x + LAYOUT_PADDING + column * (inner_width + LAYOUT_KEY_GAP) / LAYOUT_COLUMNS;
			right = layout->keypad.x + LAYOUT_PADDING + (column + 1) * (inner_width + LAYOUT_KEY_GAP) / LAYOUT_COLUMNS;
			place = &layout->keys[layout->key_count];
			place->key = layout_basic[row][column];
			place->row = row;
			place->column = column;
			place->rect.x = left;
			place->rect.y = top;
			place->rect.width = layout_at_least_one(right - LAYOUT_KEY_GAP - left);
			place->rect.height = layout_at_least_one(bottom - LAYOUT_KEY_GAP - top);
			layout->key_count++;
		}
	}
}
