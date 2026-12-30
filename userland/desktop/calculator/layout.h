/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Where the calculator's card of the expression and its keys stand in a
 * window.
 */

#ifndef CALCULATOR_LAYOUT_H
#define CALCULATOR_LAYOUT_H

#include <keiland/keiland_canvas.h>

/* The most keys a window shows at once. */
#define CALC_LAYOUT_KEYS	50

/* The keys of the keypad. */
enum calc_key {
	CALC_KEY_NONE,
	CALC_KEY_0, CALC_KEY_1, CALC_KEY_2, CALC_KEY_3, CALC_KEY_4,
	CALC_KEY_5, CALC_KEY_6, CALC_KEY_7, CALC_KEY_8, CALC_KEY_9,
	CALC_KEY_POINT, CALC_KEY_ADD, CALC_KEY_SUBTRACT, CALC_KEY_MULTIPLY, CALC_KEY_DIVIDE,
	CALC_KEY_PARENTHESIS, CALC_KEY_PERCENT, CALC_KEY_CLEAR, CALC_KEY_DELETE, CALC_KEY_EQUALS,
	CALC_KEYS
};

/* One key's place, and its row and column for the arrow keys. */
struct calc_key_place {
	enum calc_key key;
	struct kl_rect rect;
	int row;
	int column;
};

/* Where everything of the window stands, in units. */
struct calc_layout {
	struct kl_rect display;
	struct kl_rect keypad;
	struct calc_key_place keys[CALC_LAYOUT_KEYS];
	int key_count;
};

/* Lays a window of width by height units out, its cards gap apart. */
void calc_layout_make(struct calc_layout *layout, int width, int height, int gap);

/* Finds the key a place is on (its index in keys), or -1. */
int calc_layout_key_at(const struct calc_layout *layout, double x, double y);

#endif
