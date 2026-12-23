/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The security key dialog's placement (key-ask-layout.h).
 *
 * The card is at most 480 wide in the middle of the output, its rows one
 * under another: the mark, the heading, the site, where the page is, the
 * program that asks, the warning, the account, the model, what to do, the
 * PIN's field with its arrow, the keypad, what is wrong, the accounts and
 * the buttons.  The field and the keypad have a column of at most 332 in the
 * middle of the card.
 *
 * When the rows do not fit the output's height, the model, the account, the
 * heading and the embedding page are left out, in that order, then the
 * keypad (a keyboard types the PIN).  The site, the program, the warning,
 * the field and the buttons are never left out; a card still too tall starts
 * at the output's top.  It uses no compositor state, so the host tests run it
 * alone.
 */

#include "userland/desktop/wayland/key-ask-layout.h"
#include "userland/desktop/wayland/lock-keypad.h"

#include <string.h>

/* The card's widest, the room left beside it, and the margins inside it. */
#define LAYOUT_CARD_WIDTH	480
#define LAYOUT_SIDE_ROOM	32
#define LAYOUT_PAD_X		24
#define LAYOUT_PAD_Y		20

/* The field's column, the field, the arrow beside it and the gap between them. */
#define LAYOUT_COLUMN		332
#define LAYOUT_FIELD		44
#define LAYOUT_ARROW		44
#define LAYOUT_ARROW_GAP	8

/* The buttons, the accounts' rows, and their gaps. */
#define LAYOUT_BUTTON_WIDTH	150
#define LAYOUT_BUTTON_HEIGHT	40
#define LAYOUT_BUTTON_GAP	14
#define LAYOUT_ACCOUNT_HEIGHT	40
#define LAYOUT_ACCOUNT_GAP	6

/* Each row's height for one line of its text (the field, the keypad, the accounts and the buttons take their own). */
static const int32_t layout_line[KWL_KEY_ROW_COUNT] = {
	[KWL_KEY_ROW_MARK] = 24,
	[KWL_KEY_ROW_HEADING] = 24,
	[KWL_KEY_ROW_SITE] = 32,
	[KWL_KEY_ROW_ORIGIN] = 20,
	[KWL_KEY_ROW_TOP] = 20,
	[KWL_KEY_ROW_APP] = 20,
	[KWL_KEY_ROW_WARNING] = 20,
	[KWL_KEY_ROW_USER] = 20,
	[KWL_KEY_ROW_MODEL] = 20,
	[KWL_KEY_ROW_BODY] = 20,
	[KWL_KEY_ROW_STATUS] = 20
};

/* The room above each row that stands apart from the one before it. */
static const int32_t layout_gap[KWL_KEY_ROW_COUNT] = {
	[KWL_KEY_ROW_BODY] = 10,
	[KWL_KEY_ROW_FIELD] = 8,
	[KWL_KEY_ROW_KEYPAD] = 8,
	[KWL_KEY_ROW_STATUS] = 6,
	[KWL_KEY_ROW_ACCOUNTS] = 8,
	[KWL_KEY_ROW_BUTTONS] = 14
};

/* The rows left out when the card does not fit, in the order they go. */
static const enum kwl_key_ask_row layout_optional[] = {
	KWL_KEY_ROW_MODEL,
	KWL_KEY_ROW_USER,
	KWL_KEY_ROW_HEADING,
	KWL_KEY_ROW_TOP,
	KWL_KEY_ROW_KEYPAD
};

static int32_t layout_card_width(int32_t width);
static int32_t layout_row_height(const struct kwl_key_ask_wants *wants, unsigned row);
static int32_t layout_total(const struct kwl_key_ask_wants *wants, const uint8_t *left_out);
static void layout_field(struct kwl_key_ask_layout *layout, int32_t column, int32_t top);
static void layout_accounts(struct kwl_key_ask_layout *layout, unsigned accounts, int32_t top);
static void layout_buttons(struct kwl_key_ask_layout *layout, unsigned buttons, int32_t top);

/* Gives the width a line of text has on an output of this width. */
int32_t
kwl_key_ask_inner(
	int32_t width)
{
	/* The card's inside, never less than nothing. */
	width = layout_card_width(width) - 2 * LAYOUT_PAD_X;
	if (width < 0)
		width = 0;

	/* Succeeded: the inside width. */
	return width;
}

/* Lays out what the card is to hold on the output. */
void
kwl_key_ask_layout(
	const struct kwl_key_ask_wants *wants,
	struct kwl_key_ask_layout *layout)
{
	uint8_t left_out[KWL_KEY_ROW_COUNT];
	int32_t total;
	int32_t height;
	int32_t column;
	int32_t y;
	unsigned place;
	unsigned row;

	/* Rows are left out while the card is taller than the output. */
	memset(left_out, 0, sizeof(left_out));
	total = layout_total(wants, left_out);
	for (place = 0U; place < sizeof(layout_optional) / sizeof(layout_optional[0]); place++) {
		if (total <= wants->height)
			break;

		/* Leaves out optional rows until the card fits. */
		left_out[layout_optional[place]] = 1U;
		total = layout_total(wants, left_out);
	}

	/* The card in the middle, or from the top when it still does not fit. */
	memset(layout, 0, sizeof(*layout));
	layout->card[2] = layout_card_width(wants->width);
	layout->card[0] = (wants->width - layout->card[2]) / 2;
	layout->card[1] = (wants->height - total) / 2;
	if (layout->card[1] < 0)
		layout->card[1] = 0;

	/* Its height is what its rows take. */
	layout->card[3] = total;

	/* The field's column, the keypad's too. */
	column = kwl_key_ask_inner(wants->width);
	if (column > LAYOUT_COLUMN)
		column = LAYOUT_COLUMN;

	/* Each row from the top. */
	y = layout->card[1] + LAYOUT_PAD_Y;
	for (row = 0U; row < KWL_KEY_ROW_COUNT; row++) {
		layout->top[row] = -1;
		height = layout_row_height(wants, row);
		if (height == 0 || left_out[row])
			continue;

		/* Places each row below the last. */
		y += layout_gap[row];
		layout->top[row] = y;
		y += height;
	}

	/* The rectangles of the rows that have them. */
	if (layout->top[KWL_KEY_ROW_FIELD] >= 0)
		layout_field(layout, column, layout->top[KWL_KEY_ROW_FIELD]);

	/* Places the keypad in the field's column. */
	if (layout->top[KWL_KEY_ROW_KEYPAD] >= 0) {
		layout->keypad[0] = layout->card[0] + (layout->card[2] - column) / 2;
		layout->keypad[1] = layout->top[KWL_KEY_ROW_KEYPAD];
		layout->keypad[2] = column;
		layout->keypad[3] = kwl_keypad_height();
	}

	/* Places the accounts. */
	if (layout->top[KWL_KEY_ROW_ACCOUNTS] >= 0)
		layout_accounts(layout, wants->accounts, layout->top[KWL_KEY_ROW_ACCOUNTS]);

	/* Places the buttons. */
	if (layout->top[KWL_KEY_ROW_BUTTONS] >= 0)
		layout_buttons(layout, wants->buttons, layout->top[KWL_KEY_ROW_BUTTONS]);
}

/* Gives the card's width on an output of this width. */
static int32_t
layout_card_width(
	int32_t width)
{
	int32_t card;

	/* The card is narrower than the screen. */
	card = width - LAYOUT_SIDE_ROOM;
	if (card > LAYOUT_CARD_WIDTH)
		card = LAYOUT_CARD_WIDTH;

	/* A screen too narrow gives no card. */
	if (card < 0)
		card = 0;

	/* Succeeded: the width of the card. */
	return card;
}

/* Gives a row's height, 0 for a row the card does not hold. */
static int32_t
layout_row_height(
	const struct kwl_key_ask_wants *wants,
	unsigned row)
{
	unsigned accounts;

	/* The rows with a height of their own. */
	switch (row) {
	case KWL_KEY_ROW_FIELD:
		if (wants->lines[row] != 0U)
			return LAYOUT_FIELD;

		/* A state without one takes no height. */
		return 0;
	case KWL_KEY_ROW_KEYPAD:
		if (wants->lines[row] != 0U)
			return kwl_keypad_height();

		/* A state without one takes no height. */
		return 0;
	case KWL_KEY_ROW_ACCOUNTS:
		accounts = wants->accounts;
		if (accounts > KWL_KEY_ASK_ACCOUNT_ROWS)
			accounts = KWL_KEY_ASK_ACCOUNT_ROWS;

		/* No accounts take no height. */
		if (accounts == 0U)
			return 0;

		/* Succeeded: the rows with their gaps. */
		return (int32_t)accounts * (LAYOUT_ACCOUNT_HEIGHT + LAYOUT_ACCOUNT_GAP) - LAYOUT_ACCOUNT_GAP;
	case KWL_KEY_ROW_BUTTONS:
		if (wants->buttons != 0U)
			return LAYOUT_BUTTON_HEIGHT;

		/* A state without them takes no height. */
		return 0;
	default:
		break;
	}

	/* The rows of text, a line or more. */
	return (int32_t)wants->lines[row] * layout_line[row];
}

/* Gives the card's height with the rows marked left out left out. */
static int32_t
layout_total(
	const struct kwl_key_ask_wants *wants,
	const uint8_t *left_out)
{
	int32_t total;
	int32_t height;
	unsigned row;

	/* The padding and every row that stays. */
	total = 2 * LAYOUT_PAD_Y;
	for (row = 0U; row < KWL_KEY_ROW_COUNT; row++) {
		height = layout_row_height(wants, row);
		if (height == 0 || left_out[row])
			continue;

		/* Adds the gap above the row. */
		total += layout_gap[row] + height;
	}

	/* Succeeded: the height of the whole card. */
	return total;
}

/* The field and the arrow beside it, at the column's width. */
static void
layout_field(
	struct kwl_key_ask_layout *layout,
	int32_t column,
	int32_t top)
{
	layout->field[0] = layout->card[0] + (layout->card[2] - column) / 2;
	layout->field[1] = top;
	layout->field[2] = column - LAYOUT_ARROW - LAYOUT_ARROW_GAP;
	layout->field[3] = LAYOUT_FIELD;
	layout->confirm[0] = layout->field[0] + column - LAYOUT_ARROW;
	layout->confirm[1] = top;
	layout->confirm[2] = LAYOUT_ARROW;
	layout->confirm[3] = LAYOUT_ARROW;
}

/* The accounts' rows, the card's inside wide. */
static void
layout_accounts(
	struct kwl_key_ask_layout *layout,
	unsigned accounts,
	int32_t top)
{
	unsigned row;

	/* No more accounts than the rows. */
	if (accounts > KWL_KEY_ASK_ACCOUNT_ROWS)
		accounts = KWL_KEY_ASK_ACCOUNT_ROWS;

	/* Places each account's button. */
	for (row = 0U; row < accounts; row++) {
		layout->account[row][0] = layout->card[0] + LAYOUT_PAD_X;
		layout->account[row][1] = top + (int32_t)row * (LAYOUT_ACCOUNT_HEIGHT + LAYOUT_ACCOUNT_GAP);
		layout->account[row][2] = layout->card[2] - 2 * LAYOUT_PAD_X;
		layout->account[row][3] = LAYOUT_ACCOUNT_HEIGHT;
	}

	/* Remembers how many there are. */
	layout->accounts = accounts;
}

/* OK and Cancel side by side, or the one button in the middle; narrower on a card too narrow for them. */
static void
layout_buttons(
	struct kwl_key_ask_layout *layout,
	unsigned buttons,
	int32_t top)
{
	int32_t inner;
	int32_t width;
	int32_t left;

	/* Their width. */
	inner = layout->card[2] - 2 * LAYOUT_PAD_X;
	width = LAYOUT_BUTTON_WIDTH;
	if (buttons >= 2U && 2 * width + LAYOUT_BUTTON_GAP > inner)
		width = (inner - LAYOUT_BUTTON_GAP) / 2;

	/* No wider than the card. */
	if (width > inner)
		width = inner;

	/* One alone is Cancel or Close, in the middle. */
	layout->buttons = 1U;
	left = layout->card[0] + (layout->card[2] - width) / 2;
	if (buttons >= 2U) {
		layout->buttons = 2U;
		left = layout->card[0] + (layout->card[2] - 2 * width - LAYOUT_BUTTON_GAP) / 2;
		layout->button[0][0] = left;
		layout->button[0][1] = top;
		layout->button[0][2] = width;
		layout->button[0][3] = LAYOUT_BUTTON_HEIGHT;
		left += width + LAYOUT_BUTTON_GAP;
	}

	/* Cancel is on the right, or in the middle when alone. */
	layout->button[1][0] = left;
	layout->button[1][1] = top;
	layout->button[1][2] = width;
	layout->button[1][3] = LAYOUT_BUTTON_HEIGHT;
}
