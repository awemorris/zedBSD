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
 * of the keys.  The cards reach the window's edges, and a gap parts one from
 * another.  The upper card takes about a third of the height, more when
 * the keys would grow too tall and less when they would grow too short.  The
 * keys share their card evenly, the leftover units spread among them.
 *
 * The Scientific keys stand in five more columns left of the digits while the
 * card is wide enough; else the card shows the digits or the functions, one
 * group at a time.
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

/* The columns of the function keys, and of both groups side by side. */
#define LAYOUT_FUNCTION_COLUMNS	5
#define LAYOUT_WIDE_COLUMNS	(LAYOUT_FUNCTION_COLUMNS + LAYOUT_COLUMNS)

/* The narrowest card of the keys that holds both groups. */
#define LAYOUT_WIDE_CARD	580

/* The margin inside the keys' card, the space between keys and the wider one between the groups. */
#define LAYOUT_PADDING		8
#define LAYOUT_KEY_GAP		6
#define LAYOUT_GROUP_GAP	14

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

/*
 * The function keys, row by row.  A narrow window shows Digits in place of
 * the last.  It never changes.
 */
static const enum calc_key layout_functions[LAYOUT_ROWS][LAYOUT_FUNCTION_COLUMNS] = {
	{CALC_KEY_INVERSE, CALC_KEY_UNIT, CALC_KEY_PI, CALC_KEY_EULER, CALC_KEY_FACTORIAL},
	{CALC_KEY_SIN, CALC_KEY_COS, CALC_KEY_TAN, CALC_KEY_LN, CALC_KEY_LOG},
	{CALC_KEY_SINH, CALC_KEY_COSH, CALC_KEY_TANH, CALC_KEY_LOG2, CALC_KEY_EXP},
	{CALC_KEY_SQUARE, CALC_KEY_CUBE, CALC_KEY_POWER, CALC_KEY_RECIPROCAL, CALC_KEY_ABSOLUTE},
	{CALC_KEY_SQUARE_ROOT, CALC_KEY_CUBE_ROOT, CALC_KEY_ROOT, CALC_KEY_TEN, CALC_KEY_EXPONENT}
};

/*
 * A narrow window's first row of the digits, with the key that shows the
 * functions.  It never changes.
 */
static const enum calc_key layout_folded_top[LAYOUT_FUNCTION_COLUMNS] = {
	CALC_KEY_FUNCTIONS, CALC_KEY_CLEAR, CALC_KEY_PARENTHESIS, CALC_KEY_PERCENT, CALC_KEY_DIVIDE
};

static void layout_history_pane(struct calc_layout *layout, int width, int height, int history_width);
static int layout_display_height(int height, int gap);
static int layout_at_least_one(int value);
static void layout_keys(struct calc_layout *layout, const struct calc_layout_wish *wish);
static void layout_wide(struct calc_layout *layout);
static void layout_folded_functions(struct calc_layout *layout);
static void layout_digits(struct calc_layout *layout, int folded);
static void layout_place(struct calc_layout *layout, enum calc_key key, int row, int column, int columns, int width, int shift);

/*
 * Lays a window of width by height units out, its cards gap apart and reaching
 * the window's edges.
 *
 * The wish says where the history stands, if anywhere, and which keys are
 * wanted; NULL means no history and the Basic keys.  A history over the keys
 * takes their card's place, so no key is laid out.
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
	card_width = layout_at_least_one(width);
	over = 0;
	if (wish != NULL)
		over = wish->history_over;

	/* A history over the keys leaves the cards their width. */
	if (wish != NULL &&
	    over == 0 &&
	    wish->history_width > 0) {
		layout_history_pane(layout, width, height, wish->history_width);
		card_width = layout_at_least_one(layout->history.x - gap);
	}

	/* The two cards, one above the other with the gap between them, out to the edges. */
	display = layout_display_height(height, gap);
	layout->display.x = 0;
	layout->display.y = 0;
	layout->display.width = card_width;
	layout->display.height = display;
	layout->keypad.x = 0;
	layout->keypad.y = display + gap;
	layout->keypad.width = card_width;
	layout->keypad.height = layout_at_least_one(height - layout->keypad.y);

	/* The history in the keys' place, or the keys on the lower card. */
	if (over != 0) {
		layout->history = layout->keypad;
		return;
	}

	/* The keys go on the lower card. */
	layout_keys(layout, wish);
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
		if (x >= rect->x &&
		    x < rect->x + rect->width &&
		    y >= rect->y &&
		    y < rect->y + rect->height)
			return i;
	}

	/* No key stands there. */
	return -1;
}

/* Places the history's pane at the right edge, as tall as the window. */
static void
layout_history_pane(
	struct calc_layout *layout,
	int width,
	int height,
	int history_width)
{
	layout->history.x = width - history_width;
	layout->history.y = 0;
	layout->history.width = history_width;
	layout->history.height = layout_at_least_one(height);
}

/* Gives the height of the upper card. */
static int
layout_display_height(
	int height,
	int gap)
{
	int display;
	int rest;
	int tallest;
	int shortest;

	/* About a third of the window, within bounds. */
	display = height * LAYOUT_DISPLAY_SHARE / 100;
	if (display < LAYOUT_DISPLAY_MIN)
		display = LAYOUT_DISPLAY_MIN;

	/* Nor past the upper bound. */
	if (display > LAYOUT_DISPLAY_MAX)
		display = LAYOUT_DISPLAY_MAX;

	/* The keys do not grow too tall, nor too short while this card can give. */
	rest = height - gap;
	tallest = LAYOUT_KEYPAD_FOR(LAYOUT_KEY_TALLEST);
	shortest = LAYOUT_KEYPAD_FOR(LAYOUT_KEY_SHORTEST);
	if (rest - display > tallest)
		display = rest - tallest;

	/* The keys' shortest comes after their tallest, so it wins. */
	if (rest - display < shortest)
		display = rest - shortest;

	/* The upper card keeps room for its lines all the same. */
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
	/* A rectangle is at least one wide and one high. */
	if (value < 1)
		return 1;

	/* Succeeded: the length as it is. */
	return value;
}

/* Places the keys the wish asks for on their card. */
static void
layout_keys(
	struct calc_layout *layout,
	const struct calc_layout_wish *wish)
{
	/* The Basic keys alone. */
	if (wish == NULL || wish->scientific == 0) {
		layout_digits(layout, 0);
		return;
	}

	/* Both groups side by side where they fit, else one of them. */
	if (layout->keypad.width >= LAYOUT_WIDE_CARD) {
		layout_wide(layout);
		return;
	}

	/* A narrow card shows one group at a time. */
	layout->folded = 1;
	if (wish->functions != 0)
		layout_folded_functions(layout);
	else
		layout_digits(layout, 1);
}

/* Places the function keys and the digits side by side, row by row. */
static void
layout_wide(
	struct calc_layout *layout)
{
	int width;
	int shift;
	int row;
	int column;

	/* The nine columns share the card less the wider gap between the groups. */
	shift = LAYOUT_GROUP_GAP - LAYOUT_KEY_GAP;
	width = layout->keypad.width - 2 * LAYOUT_PADDING - shift;
	for (row = 0; row < LAYOUT_ROWS; row++) {
		/* The function keys at the left. */
		for (column = 0; column < LAYOUT_FUNCTION_COLUMNS; column++)
			layout_place(layout, layout_functions[row][column], row, column, LAYOUT_WIDE_COLUMNS, width, 0);

		/* The digits at the right, past the wider gap. */
		for (column = 0; column < LAYOUT_COLUMNS; column++) {
			layout_place(layout, layout_basic[row][column], row, LAYOUT_FUNCTION_COLUMNS + column, LAYOUT_WIDE_COLUMNS,
			    width, shift);
		}
	}
}

/* Places a narrow window's function keys, the last one the way back to the digits. */
static void
layout_folded_functions(
	struct calc_layout *layout)
{
	enum calc_key key;
	int width;
	int row;
	int column;

	/* The one group takes the whole card; its last key goes back. */
	width = layout->keypad.width - 2 * LAYOUT_PADDING;
	for (row = 0; row < LAYOUT_ROWS; row++) {
		for (column = 0; column < LAYOUT_FUNCTION_COLUMNS; column++) {
			key = layout_functions[row][column];
			if (key == CALC_KEY_EXPONENT)
				key = CALC_KEY_DIGITS;

			/* Its place in the grid is the same either way. */
			layout_place(layout, key, row, column, LAYOUT_FUNCTION_COLUMNS, width, 0);
		}
	}
}

/* Places the digits' keys; folded, the first row has the key of the functions too. */
static void
layout_digits(
	struct calc_layout *layout,
	int folded)
{
	int width;
	int row;
	int column;

	/* Folded, the first row is the row with the key of the functions. */
	width = layout->keypad.width - 2 * LAYOUT_PADDING;
	row = 0;
	if (folded != 0) {
		for (column = 0; column < LAYOUT_FUNCTION_COLUMNS; column++)
			layout_place(layout, layout_folded_top[column], 0, column, LAYOUT_FUNCTION_COLUMNS, width, 0);

		/* The digits start below that row. */
		row = 1;
	}

	/* The rows of the digits below it, or all of them. */
	for (; row < LAYOUT_ROWS; row++) {
		for (column = 0; column < LAYOUT_COLUMNS; column++)
			layout_place(layout, layout_basic[row][column], row, column, LAYOUT_COLUMNS, width, 0);
	}
}

/*
 * Places one key in a row of so many columns sharing width, moved right by
 * shift.  Each key starts at its share and ends a gap before the next one's.
 */
static void
layout_place(
	struct calc_layout *layout,
	enum calc_key key,
	int row,
	int column,
	int columns,
	int width,
	int shift)
{
	struct calc_key_place *place;
	int height;
	int left;
	int right;
	int top;
	int bottom;

	/* The room inside the card's margins. */
	if (width < 0)
		width = 0;

	/* The height inside them. */
	height = layout->keypad.height - 2 * LAYOUT_PADDING;
	if (height < 0)
		height = 0;

	/* Each edge stands at its share of the room. */
	left = layout->keypad.x + LAYOUT_PADDING + shift + column * (width + LAYOUT_KEY_GAP) / columns;
	right = layout->keypad.x + LAYOUT_PADDING + shift + (column + 1) * (width + LAYOUT_KEY_GAP) / columns;
	top = layout->keypad.y + LAYOUT_PADDING + row * (height + LAYOUT_KEY_GAP) / LAYOUT_ROWS;
	bottom = layout->keypad.y + LAYOUT_PADDING + (row + 1) * (height + LAYOUT_KEY_GAP) / LAYOUT_ROWS;

	/* Takes the next place of the list. */
	place = &layout->keys[layout->key_count];
	place->key = key;
	place->row = row;
	place->column = column;
	place->rect.x = left;
	place->rect.y = top;
	place->rect.width = layout_at_least_one(right - LAYOUT_KEY_GAP - left);
	place->rect.height = layout_at_least_one(bottom - LAYOUT_KEY_GAP - top);
	layout->key_count++;
}
