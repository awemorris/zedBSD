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
	/* The Scientific keys. */
	CALC_KEY_INVERSE, CALC_KEY_UNIT, CALC_KEY_PI, CALC_KEY_EULER, CALC_KEY_FACTORIAL,
	CALC_KEY_SIN, CALC_KEY_COS, CALC_KEY_TAN, CALC_KEY_LN, CALC_KEY_LOG,
	CALC_KEY_SINH, CALC_KEY_COSH, CALC_KEY_TANH, CALC_KEY_LOG2, CALC_KEY_EXP,
	CALC_KEY_SQUARE, CALC_KEY_CUBE, CALC_KEY_POWER, CALC_KEY_RECIPROCAL, CALC_KEY_ABSOLUTE,
	CALC_KEY_SQUARE_ROOT, CALC_KEY_CUBE_ROOT, CALC_KEY_ROOT, CALC_KEY_TEN, CALC_KEY_EXPONENT,
	/* The keys that change which keys a narrow window shows. */
	CALC_KEY_FUNCTIONS, CALC_KEY_DIGITS,
	CALC_KEYS
};

/* One key's place, and its row and column for the arrow keys. */
struct calc_key_place {
	enum calc_key key;
	struct kl_rect rect;
	int row;
	int column;
};

/* What the window is to show besides the calculator. */
struct calc_layout_wish {
	int history_width;	/* Of the pane beside the calculator, or 0. */
	int history_over;	/* The history stands in the keypad's place. */
	int scientific;		/* The function keys are wished for. */
	int functions;		/* A narrow window shows them instead of the digits. */
};

/* Where everything of the window stands, in units. */
struct calc_layout {
	struct kl_rect display;
	struct kl_rect keypad;
	struct kl_rect history;	/* Width 0 while there is none. */
	struct calc_key_place keys[CALC_LAYOUT_KEYS];
	int key_count;
	int folded;		/* Too narrow for the digits and the functions side by side. */
};

/* Lays a window of width by height units out, its cards gap apart and reaching its edges; wish may be NULL. */
void calc_layout_make(struct calc_layout *layout, int width, int height, int gap, const struct calc_layout_wish *wish);

/* Finds the key a place is on (its index in keys), or -1. */
int calc_layout_key_at(const struct calc_layout *layout, double x, double y);

#endif
