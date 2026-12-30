/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Functions and constants typed by their names: the letters go into the
 * expression as they are typed, and become the function or the constant when
 * something else follows.
 */

#ifndef CALCULATOR_NAMES_H
#define CALCULATOR_NAMES_H

#include "engine.h"

/* What the letters before the caret became. */
enum calc_name {
	CALC_NAME_NONE,		/* No letter stood there, or no name. */
	CALC_NAME_VALUE,	/* A constant, or the last answer. */
	CALC_NAME_FUNCTION	/* A function with its parenthesis. */
};

/* Types a letter; 0 when no name goes on so. */
int calc_names_type(struct calc_engine *engine, int letter);

/* Turns the letters before the caret into the name they make.  next is the character typed after them, or 0; *used tells that it became a part of the name. */
enum calc_name calc_names_settle(struct calc_engine *engine, int next, int *used);

#endif
