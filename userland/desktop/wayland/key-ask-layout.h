/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the security key dialog puts its card, each row of text, the PIN's
 * field, the keypad, the picture, the accounts and the buttons on an output
 * (key-ask-layout.c): a pure function of what the dialog shows, so the host
 * tests run it alone.  Every size is in logical pixels.
 */

#ifndef KWL_KEY_ASK_LAYOUT_H
#define KWL_KEY_ASK_LAYOUT_H

#include <stdint.h>

/* The most rows of accounts a card has: four accounts and "More accounts". */
#define KWL_KEY_ASK_ACCOUNT_ROWS	5U

/* The smallest picture the dialog draws. */
#define KWL_KEY_ASK_PICTURE_MIN		60

/*
 * Which way the card is shaped: after the output, and kept while a dialog
 * shows until the other side is a tenth longer (KWL_KEY_SIDE_NONE: nothing
 * shown yet).
 */
enum kwl_key_side {
	KWL_KEY_SIDE_NONE,
	KWL_KEY_SIDE_WIDE,
	KWL_KEY_SIDE_TALL
};

/*
 * How the card puts what is checked and what is to be done: one column, one
 * above the other (TALL), or two side by side (WIDE, and LOW on an output too
 * small for WIDE).
 */
enum kwl_key_shape {
	KWL_KEY_SHAPE_TALL,
	KWL_KEY_SHAPE_WIDE,
	KWL_KEY_SHAPE_LOW
};

/* What an output gives the card: the side, the shape, and the widths of the two columns (TALL: the card's inside, both). */
struct kwl_key_ask_space {
	enum kwl_key_side side;
	enum kwl_key_shape shape;
	int32_t text;
	int32_t entry;
};

/* The rows of a card, from the top (in two columns the rows from BODY to ACCOUNTS are on the right). */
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
	KWL_KEY_ROW_STATUS,
	KWL_KEY_ROW_KEYPAD,
	KWL_KEY_ROW_PICTURE,
	KWL_KEY_ROW_NOTE,
	KWL_KEY_ROW_ACCOUNTS,
	KWL_KEY_ROW_BUTTONS,
	KWL_KEY_ROW_COUNT
};

/*
 * What a card is to hold on an output of width by height, with the side shown
 * before (KWL_KEY_SIDE_NONE at the opening): each row's lines of text (0:
 * none; the field takes 1 for a PIN's card, which holds the keypad and the
 * status with it; the picture takes 0 or 1; NOTE takes the note's lines
 * alone), the rows of accounts and the buttons.
 *
 * What to do (BODY) is given in the sizes it may take: whether it fits one
 * line at 36 (body_big), how many lines it takes at 24 (body_lines) and
 * whether it fits one line at 20 (body_sign).  A state with a long text is
 * plain: lines[KWL_KEY_ROW_BODY] counts its lines at 15.  note_late keeps a
 * line saying the time is nearly over, under the picture's note or, without a
 * picture, under the accounts; shrinks says that a card of one column is only
 * as tall as what it holds.
 */
struct kwl_key_ask_wants {
	int32_t width;
	int32_t height;
	enum kwl_key_side before;
	uint8_t lines[KWL_KEY_ROW_COUNT];
	unsigned accounts;
	unsigned buttons;
	unsigned body_big;
	unsigned body_lines;
	unsigned body_sign;
	unsigned plain;
	unsigned note_late;
	unsigned shrinks;
};

/*
 * The card laid out: the output's space, its rectangle (x, y, width, height),
 * the top of each row (-1: left out), the place what is to be done takes
 * (stage) and the picture's place in it (a height of 0: none), the size of
 * what to do (36, 24, 20 or 15; 0: none), the lines of the PIN's status,
 * whether the picture's note shows, the lines the site and the page have (a
 * column too tall even with every name left out gives their second lines up),
 * the rectangles of the field, its arrow and
 * the keypad (a height of 0: none), of the rows of accounts and of the buttons
 * (0: OK, 1: Cancel or Close; one alone is 1).  The names and the buttons are
 * in the column text (x, width), what to do in the column entry, which is the
 * same one in a card of one column.
 */
struct kwl_key_ask_layout {
	struct kwl_key_ask_space space;
	int32_t card[4];
	unsigned columns;
	int32_t text[2];
	int32_t entry[2];
	int32_t top[KWL_KEY_ROW_COUNT];
	int32_t stage[4];
	int32_t picture[4];
	unsigned body_size;
	unsigned status_lines;
	unsigned note;
	unsigned site_lines;
	unsigned origin_lines;
	int32_t field[4];
	int32_t confirm[4];
	int32_t keypad[4];
	int32_t account[KWL_KEY_ASK_ACCOUNT_ROWS][4];
	unsigned accounts;
	int32_t button[2][4];
	unsigned buttons;
};

/* The side, the shape and the columns' widths of a card on an output, after the side shown before. */
void kwl_key_ask_shape(int32_t width, int32_t height, enum kwl_key_side before, struct kwl_key_ask_space *space);
void kwl_key_ask_layout(const struct kwl_key_ask_wants *wants, struct kwl_key_ask_layout *layout);

#endif
