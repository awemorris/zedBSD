/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the security key dialog puts its card, each row of text, the PIN's
 * field, the keypad, the accounts and the buttons on an output
 * (key-ask-layout.c): a pure function of what the dialog shows, so the host
 * tests run it alone.  Every size is in logical pixels.
 */

#ifndef KWL_KEY_ASK_LAYOUT_H
#define KWL_KEY_ASK_LAYOUT_H

#include <stdint.h>

/* The most rows of accounts a card has: four accounts and "More accounts". */
#define KWL_KEY_ASK_ACCOUNT_ROWS	5U

/* The rows of a card, from the top. */
enum kwl_key_ask_row {
	KWL_KEY_ROW_MARK,
	KWL_KEY_ROW_HEADING,
	KWL_KEY_ROW_SITE,
	KWL_KEY_ROW_ORIGIN,
	KWL_KEY_ROW_TOP,
	KWL_KEY_ROW_APP,
	KWL_KEY_ROW_WARNING,
	KWL_KEY_ROW_USER,
	KWL_KEY_ROW_MODEL,
	KWL_KEY_ROW_BODY,
	KWL_KEY_ROW_FIELD,
	KWL_KEY_ROW_KEYPAD,
	KWL_KEY_ROW_STATUS,
	KWL_KEY_ROW_ACCOUNTS,
	KWL_KEY_ROW_BUTTONS,
	KWL_KEY_ROW_COUNT
};

/*
 * What a card is to hold on an output of width by height: each row's lines
 * of text (0: none; the field and the keypad take 0 or 1), the rows of
 * accounts and the buttons.  Columns of 0 lets the layout choose; 2 keeps
 * two where the output is wide enough, for texts already wrapped for them.
 */
struct kwl_key_ask_wants {
	int32_t width;
	int32_t height;
	uint8_t lines[KWL_KEY_ROW_COUNT];
	unsigned accounts;
	unsigned buttons;
	unsigned columns;
};

/*
 * The card laid out: its rectangle (x, y, width, height), the top of each
 * row (-1: left out), the rectangles of the field, its arrow and the keypad
 * (a height of 0: none), of the rows of accounts and of the buttons (0: OK,
 * 1: Cancel or Close; one alone is 1).  The texts and the buttons are in the
 * column text (x, width); the field, the keypad, what is wrong and the
 * accounts in the column entry, which is the same one unless there are two.
 */
struct kwl_key_ask_layout {
	int32_t card[4];
	unsigned columns;
	int32_t text[2];
	int32_t entry[2];
	int32_t top[KWL_KEY_ROW_COUNT];
	int32_t field[4];
	int32_t confirm[4];
	int32_t keypad[4];
	int32_t account[KWL_KEY_ASK_ACCOUNT_ROWS][4];
	unsigned accounts;
	int32_t button[2][4];
	unsigned buttons;
};

/* The width a line of text has on an output of this width. */
int32_t kwl_key_ask_inner(int32_t width);
void kwl_key_ask_layout(const struct kwl_key_ask_wants *wants, struct kwl_key_ask_layout *layout);

#endif
