/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of numbers and expressions.
 */

#include "format.h"

#include <string.h>

/*
 * Gives the signs of a language.
 */
const struct calc_locale *
calc_locale_of(
	const char *language)
{
	static const struct calc_locale english = {".", ","};

	/* Not written yet. */
	(void)language;

	return &english;
}

/*
 * Writes a number.
 */
size_t
calc_format_answer(
	const struct number *number,
	const struct calc_locale *locale,
	enum calc_form form,
	int digits,
	char *text,
	size_t size)
{
	/* Not written yet. */
	(void)number;
	(void)locale;
	(void)form;
	(void)digits;
	(void)size;
	text[0] = '\0';

	return 0;
}

/*
 * Writes what one item is shown as.
 */
size_t
calc_format_item(
	const struct calc_expression *expression,
	int index,
	const struct calc_locale *locale,
	char *text,
	size_t size)
{
	/* Not written yet. */
	(void)expression;
	(void)index;
	(void)locale;
	(void)size;
	text[0] = '\0';

	return 0;
}

/*
 * Writes the whole expression for the clipboard.
 */
size_t
calc_format_copy(
	const struct calc_expression *expression,
	const struct calc_locale *locale,
	char *text,
	size_t size)
{
	/* Not written yet. */
	(void)expression;
	(void)locale;
	(void)size;
	text[0] = '\0';

	return 0;
}

/*
 * Gives what a kind is shown as.
 */
const char *
calc_kind_shown(
	enum calc_kind kind)
{
	/* Not written yet. */
	(void)kind;

	return "";
}
