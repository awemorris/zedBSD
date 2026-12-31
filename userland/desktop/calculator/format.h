/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of the calculator's numbers and expressions, with the signs of the
 * language of the screen.
 */

#ifndef CALCULATOR_FORMAT_H
#define CALCULATOR_FORMAT_H

#include "expression.h"

#include <stddef.h>

/* The digits an answer is shown to, and the room of one answer or item as text. */
#define CALC_SHOWN_DIGITS	15
#define CALC_ANSWER_ROOM	96

/* The room of a whole expression as text. */
#define CALC_EXPRESSION_ROOM	8192

/* The signs of a language's numbers, in UTF-8. */
struct calc_locale {
	const char *point;
	const char *group;
};

/* How a number is written. */
enum calc_form {
	CALC_FORM_SHOWN,	/* On its own line: groups, and a raised power of ten. */
	CALC_FORM_SCIENTIFIC,	/* The same, always with the power of ten. */
	CALC_FORM_INLINE,	/* Inside an expression: groups, the power after an E. */
	CALC_FORM_COPY		/* On the clipboard: no groups, ASCII but the point. */
};

/* Gives the signs of a language ("en", "ja", "de", ...); English's for one not known. */
const struct calc_locale *calc_locale_of(const char *language);

/* Writes a number to digits digits (1 to CALC_SHOWN_DIGITS); size is at least CALC_ANSWER_ROOM.  Returns its length. */
size_t calc_format_answer(const struct number *number, const struct calc_locale *locale, enum calc_form form, int digits, char *text, size_t size);

/* Writes what one item is shown as, with the space or the group's sign before it. */
size_t calc_format_item(const struct calc_expression *expression, int index, const struct calc_locale *locale, char *text, size_t size);

/* Writes the whole expression for the clipboard: as it is shown, without groups.  size is at least CALC_EXPRESSION_ROOM. */
size_t calc_format_copy(const struct calc_expression *expression, const struct calc_locale *locale, char *text, size_t size);

/* What a kind is shown as with no spaces ("×", "sin("); "" for a digit, a point, a value and a letter. */
const char *calc_kind_shown(enum calc_kind kind);

#endif
