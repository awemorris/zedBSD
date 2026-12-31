/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a pasted text as the calculator's expression.
 */

#ifndef CALCULATOR_PASTE_H
#define CALCULATOR_PASTE_H

#include "format.h"

/* The longest text taken from the clipboard. */
#define CALC_PASTE_MAX	4096U

/*
 * Reads a text as an expression: the signs people write for the operators,
 * full-width letters, and the language's point and groups.  Returns 1 with the
 * expression, its caret at the end, or 0 for a text that is not wholly one,
 * which leaves *expression as it was.
 */
int calc_paste_read(struct calc_expression *expression, const char *text, size_t length, const struct calc_locale *locale);

#endif
