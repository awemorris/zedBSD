/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text of numbers and expressions.
 *
 * Numbers are written with the point and the digit groups of the screen's
 * language, a negative one with the minus sign (U+2212), and a large or small
 * one with a power of ten.  The expression is written item by item, so that the
 * screen can place the caret between any two; the clipboard's text is the same
 * items without the groups and without a power of ten that has no digit yet.
 * Nothing here allocates.
 */

#include "format.h"

#include <assert.h>
#include <string.h>

/* The digits above which and below which an answer is written with a power of ten. */
#define FORMAT_EXPONENT_HIGH	15
#define FORMAT_EXPONENT_LOW	(-6)

/* The signs written around numbers, in UTF-8. */
#define FORMAT_MINUS		"\xe2\x88\x92"
#define FORMAT_TIMES_TEN	" \xc3\x97 10"
#define FORMAT_RAISED_MINUS	"\xe2\x81\xbb"

/*
 * The signs of the languages: the point and the group mark.  They never change.
 */
static const struct calc_locale format_english = {".", ","};
static const struct calc_locale format_german = {",", "."};
static const struct calc_locale format_french = {",", "\xe2\x80\xaf"};

/*
 * The raised digits of a power of ten, from 0 to 9.  They never change.
 */
static const char *const format_raised[10] = {
	"\xe2\x81\xb0", "\xc2\xb9", "\xc2\xb2", "\xc2\xb3", "\xe2\x81\xb4",
	"\xe2\x81\xb5", "\xe2\x81\xb6", "\xe2\x81\xb7", "\xe2\x81\xb8", "\xe2\x81\xb9"
};

/*
 * What each kind is shown as, in the order of enum calc_kind.  It never changes.
 */
static const char *const format_kinds[CALC_KINDS] = {
	"",				/* CALC_DIGIT */
	"",				/* CALC_POINT */
	"E",
	"+",
	FORMAT_MINUS,
	"\xc3\x97",			/* the times sign */
	"\xc3\xb7",			/* the division sign */
	"^",
	"\xcb\xa3\xe2\x88\x9a",		/* a raised x and the root sign */
	"(",
	")",
	"%",
	"!",
	"\xc2\xb2",			/* a raised 2 */
	"\xcf\x80",			/* pi */
	"e",
	"",				/* CALC_VALUE */
	"",				/* CALC_LETTER */
	"sin(",
	"cos(",
	"tan(",
	"sin\xe2\x81\xbb\xc2\xb9(",
	"cos\xe2\x81\xbb\xc2\xb9(",
	"tan\xe2\x81\xbb\xc2\xb9(",
	"sinh(",
	"cosh(",
	"tanh(",
	"sinh\xe2\x81\xbb\xc2\xb9(",
	"cosh\xe2\x81\xbb\xc2\xb9(",
	"tanh\xe2\x81\xbb\xc2\xb9(",
	"ln(",
	"log(",
	"log\xe2\x82\x82(",
	"\xe2\x88\x9a(",
	"\xc2\xb3\xe2\x88\x9a(",
	"abs("
};

static size_t format_put(char *text, size_t used, const char *piece);
static size_t format_put_digit(char *text, size_t used, unsigned digit);
static size_t format_fixed(char *text, size_t used, const struct number *number, const char *point, const char *group);
static size_t format_exponential(char *text, size_t used, const struct number *number, const char *point, enum calc_form form);
static size_t format_power(char *text, size_t used, int exponent, enum calc_form form);
static size_t format_item_at(const struct calc_expression *expression, int index, const struct calc_locale *locale, enum calc_form form, char *text, size_t size);
static size_t format_digit_item(const struct calc_expression *expression, int index, const struct calc_locale *locale, char *text);
static size_t format_value_item(const struct calc_expression *expression, int index, const struct calc_locale *locale, enum calc_form form, char *text);
static int format_is_binary(const struct calc_expression *expression, int index);
static int format_empty_exponent(const struct calc_expression *expression, int index);

/*
 * Gives the signs of a language.
 *
 * A language is told by its first two letters, followed by nothing, "-" or "_".
 */
const struct calc_locale *
calc_locale_of(
	const char *language)
{
	char second;
	char after;

	/* A name shorter than two letters is no language known here. */
	if (language[0] == '\0' || language[1] == '\0')
		return &format_english;

	/* Refuses a third character that carries the name on. */
	second = language[1];
	after = language[2];
	if (after != '\0' &&
	    after != '-' &&
	    after != '_')
		return &format_english;

	/* German and Spanish write the point as a comma, French also groups with a narrow space. */
	if ((language[0] == 'd' && second == 'e') ||
	    (language[0] == 'e' && second == 's'))
		return &format_german;

	/* French writes a comma and groups with a space. */
	if (language[0] == 'f' && second == 'r')
		return &format_french;

	/* Succeeded: English, Japanese, Chinese and the rest. */
	return &format_english;
}

/*
 * Writes a number to digits digits.
 *
 * It is rounded for showing first, so that the form is chosen by the rounded
 * value.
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
	struct number shown;
	const char *group;
	size_t used;
	int exponential;

	/* The room holds the longest answer. */
	assert(size >= CALC_ANSWER_ROOM);

	/* Zero is the same in every form. */
	number_round_shown(&shown, number, digits);
	if (shown.count == 0) {
		used = format_put(text, 0, "0");
		return used;
	}

	/* The sign, in ASCII only on the clipboard. */
	used = 0;
	if (shown.negative != 0) {
		if (form == CALC_FORM_COPY)
			used = format_put(text, used, "-");
		else
			used = format_put(text, used, FORMAT_MINUS);
	}

	/* A large or a small number takes a power of ten. */
	exponential = 0;
	if (shown.exponent >= FORMAT_EXPONENT_HIGH || shown.exponent < FORMAT_EXPONENT_LOW)
		exponential = 1;

	/* The scientific form takes one whatever the size. */
	if (form == CALC_FORM_SCIENTIFIC)
		exponential = 1;

	/* Writes it with its power of ten. */
	if (exponential != 0) {
		used = format_exponential(text, used, &shown, locale->point, form);
		return used;
	}

	/* The clipboard takes no groups. */
	group = locale->group;
	if (form == CALC_FORM_COPY)
		group = "";

	/* Writes it without one. */
	used = format_fixed(text, used, &shown, locale->point, group);

	/* Succeeded: reports the length. */
	return used;
}

/*
 * Writes what one item is shown as, with the space or the group's sign before
 * it.
 */
size_t
calc_format_item(
	const struct calc_expression *expression,
	int index,
	const struct calc_locale *locale,
	char *text,
	size_t size)
{
	size_t used;

	/* A value in the expression takes the inline form. */
	used = format_item_at(expression, index, locale, CALC_FORM_INLINE, text, size);

	/* Succeeded: reports the length. */
	return used;
}

/*
 * Writes the whole expression for the clipboard.
 *
 * A power of ten still without digits, "E" or "E" and its sign, is left out:
 * pasted back it would read as the constant e.  A space keeps apart the two places where the items alone would read as
 * others: a digit or a point after the constant e, which would look like a
 * power of ten, and two squares, which would look like a raised 22.
 */
size_t
calc_format_copy(
	const struct calc_expression *expression,
	const struct calc_locale *locale,
	char *text,
	size_t size)
{
	struct calc_locale plain;
	size_t used;
	size_t length;
	int kind;
	int previous;
	int unfinished;
	int i;

	/* The room holds the longest expression. */
	assert(size >= CALC_EXPRESSION_ROOM);

	/* The clipboard takes no groups. */
	plain.point = locale->point;
	plain.group = "";
	used = 0;
	previous = -1;
	for (i = 0; i < expression->count; i++) {
		/* A mark of a power of ten with no digit, and its sign, are not written. */
		unfinished = format_empty_exponent(expression, i);
		if (unfinished > 0) {
			i += unfinished - 1;
			continue;
		}

		/* Keeps two places apart where the items alone would read otherwise. */
		kind = expression->items[i].kind;
		if (previous == CALC_EULER && (kind == CALC_DIGIT || kind == CALC_POINT))
			used = format_put(text, used, " ");

		/* Two squares side by side need a space. */
		if (previous == CALC_SQUARE && kind == CALC_SQUARE)
			used = format_put(text, used, " ");

		/* Writes the item as the clipboard takes it. */
		length = format_item_at(expression, i, &plain, CALC_FORM_COPY, text + used, size - used);
		used += length;
		previous = kind;
	}

	/* Ends the text. */
	text[used] = '\0';

	/* Succeeded: reports the length. */
	return used;
}

/*
 * Gives what a kind is shown as with no spaces.
 */
const char *
calc_kind_shown(
	enum calc_kind kind)
{
	/* A kind outside the list has no text. */
	if (kind < CALC_DIGIT || kind >= CALC_KINDS)
		return "";

	/* Succeeded: the text of the kind. */
	return format_kinds[kind];
}

/* Appends a piece and its terminator, and gives the new length. */
static size_t
format_put(
	char *text,
	size_t used,
	const char *piece)
{
	size_t length;

	/* Copies the piece with its terminator. */
	length = strlen(piece);
	memcpy(text + used, piece, length + 1);

	/* Succeeded: the piece is at the end. */
	return used + length;
}

/* Appends one digit and a terminator. */
static size_t
format_put_digit(
	char *text,
	size_t used,
	unsigned digit)
{
	text[used] = (char)('0' + digit);
	text[used + 1] = '\0';

	/* Succeeded: the digit is at the end. */
	return used + 1;
}

/* Writes a number without a power of ten, its integer part in groups of three. */
static size_t
format_fixed(
	char *text,
	size_t used,
	const struct number *number,
	const char *point,
	const char *group)
{
	unsigned digit;
	int integers;
	int i;

	/* A value below 1 starts with 0, the point and the zeros down to its first digit. */
	if (number->exponent < 0) {
		used = format_put(text, used, "0");
		used = format_put(text, used, point);
		for (i = -1; i > number->exponent; i--)
			used = format_put(text, used, "0");

		/* The digits follow the zeros. */
		for (i = 0; i < number->count; i++)
			used = format_put_digit(text, used, number->digit[i]);

		/* Succeeded: the fraction is written. */
		return used;
	}

	/* The integer part, zeros past the last digit, a mark before each group of three. */
	integers = number->exponent + 1;
	for (i = 0; i < integers; i++) {
		if (i > 0 && (integers - i) % 3 == 0)
			used = format_put(text, used, group);

		/* A place past the last digit is zero. */
		digit = 0U;
		if (i < number->count)
			digit = number->digit[i];

		/* Writes the digit of this place. */
		used = format_put_digit(text, used, digit);
	}

	/* The fraction, when there is one. */
	if (number->count > integers) {
		used = format_put(text, used, point);
		for (i = integers; i < number->count; i++)
			used = format_put_digit(text, used, number->digit[i]);
	}

	/* Succeeded: the number is written. */
	return used;
}

/* Writes a number as its first digit, the rest after the point and a power of ten. */
static size_t
format_exponential(
	char *text,
	size_t used,
	const struct number *number,
	const char *point,
	enum calc_form form)
{
	int i;

	/* The mantissa. */
	used = format_put_digit(text, used, number->digit[0]);
	if (number->count > 1) {
		used = format_put(text, used, point);
		for (i = 1; i < number->count; i++)
			used = format_put_digit(text, used, number->digit[i]);
	}

	/* The power. */
	used = format_power(text, used, number->exponent, form);

	/* Succeeded: the number is written. */
	return used;
}

/* Writes the power of ten in the way of the form. */
static size_t
format_power(
	char *text,
	size_t used,
	int exponent,
	enum calc_form form)
{
	unsigned digits[8];
	unsigned magnitude;
	int raised;
	int count;

	/* The mark: a times ten on a line of its own, an E or e otherwise. */
	raised = 0;
	if (form == CALC_FORM_SHOWN || form == CALC_FORM_SCIENTIFIC) {
		raised = 1;
		used = format_put(text, used, FORMAT_TIMES_TEN);
	} else if (form == CALC_FORM_INLINE) {
		used = format_put(text, used, "E");
	} else {
		used = format_put(text, used, "e");
	}

	/* The sign. */
	magnitude = (unsigned)exponent;
	if (exponent < 0) {
		magnitude = (unsigned)(-exponent);
		if (form == CALC_FORM_COPY)
			used = format_put(text, used, "-");
		else if (raised != 0)
			used = format_put(text, used, FORMAT_RAISED_MINUS);
		else
			used = format_put(text, used, FORMAT_MINUS);
	}

	/* The digits, taken off from the last and written from the first. */
	count = 0;
	do {
		digits[count] = magnitude % 10U;
		count++;
		magnitude /= 10U;
	} while (magnitude != 0U);
	while (count > 0) {
		count--;
		if (raised != 0)
			used = format_put(text, used, format_raised[digits[count]]);
		else
			used = format_put_digit(text, used, digits[count]);
	}

	/* Succeeded: the power is written. */
	return used;
}

/* Writes one item, values in the given form. */
static size_t
format_item_at(
	const struct calc_expression *expression,
	int index,
	const struct calc_locale *locale,
	enum calc_form form,
	char *text,
	size_t size)
{
	const struct calc_item *item;
	const char *shown;
	size_t used;
	int binary;

	/* The longest item is a value in parentheses. */
	assert(size >= CALC_ANSWER_ROOM);

	/* The kinds written from their detail, and the signs that take spaces. */
	item = &expression->items[index];
	text[0] = '\0';
	switch (item->kind) {
	case CALC_DIGIT:
		used = format_digit_item(expression, index, locale, text);
		break;
	case CALC_POINT:
		used = format_put(text, 0, locale->point);
		break;
	case CALC_VALUE:
		used = format_value_item(expression, index, locale, form, text);
		break;
	case CALC_LETTER:
		text[0] = (char)item->detail;
		text[1] = '\0';
		used = 1;
		break;
	case CALC_ADD:
	case CALC_SUBTRACT:
	case CALC_MULTIPLY:
	case CALC_DIVIDE:
		shown = calc_kind_shown((enum calc_kind)item->kind);
		binary = format_is_binary(expression, index);
		used = 0;
		if (binary != 0)
			used = format_put(text, used, " ");

		/* Writes the sign, with a space after it when it stands between operands. */
		used = format_put(text, used, shown);
		if (binary != 0)
			used = format_put(text, used, " ");

		break;
	default:
		shown = calc_kind_shown((enum calc_kind)item->kind);
		used = format_put(text, 0, shown);
		break;
	}

	/* Succeeded: reports the length. */
	return used;
}

/* Writes a digit, with the group mark before it where its integer part needs one. */
static size_t
format_digit_item(
	const struct calc_expression *expression,
	int index,
	const struct calc_locale *locale,
	char *text)
{
	const struct calc_item *items;
	size_t used;
	int start;
	int end;
	int kind;
	int grouped;

	/* The run of digits around this one. */
	items = expression->items;
	start = index;
	while (start > 0 && items[start - 1].kind == CALC_DIGIT)
		start--;

	/* The run ends before the next item that is no digit. */
	end = index;
	while (end + 1 < expression->count && items[end + 1].kind == CALC_DIGIT)
		end++;

	/* Only an integer part is grouped: not after a point, an E or an exponent's sign. */
	grouped = 1;
	if (start > 0) {
		kind = items[start - 1].kind;
		if (kind == CALC_POINT || kind == CALC_EXPONENT)
			grouped = 0;

		/* Nor one after the sign of an exponent. */
		if ((kind == CALC_ADD || kind == CALC_SUBTRACT) &&
		    start > 1 &&
		    items[start - 2].kind == CALC_EXPONENT)
			grouped = 0;
	}

	/* A mark stands where the digits from here on make whole groups. */
	used = 0;
	text[0] = '\0';
	if (grouped != 0 &&
	    index > start &&
	    (end - index + 1) % 3 == 0)
		used = format_put(text, used, locale->group);

	/* Writes the digit itself. */
	used = format_put_digit(text, used, items[index].detail);

	/* Succeeded: reports the length. */
	return used;
}

/* Writes a value, in parentheses when a minus sign before it would change what it means. */
static size_t
format_value_item(
	const struct calc_expression *expression,
	int index,
	const struct calc_locale *locale,
	enum calc_form form,
	char *text)
{
	const struct number *value;
	char number[CALC_ANSWER_ROOM];
	size_t used;
	int parentheses;
	int next;

	/* The number itself. */
	value = &expression->values[expression->items[index].detail];
	calc_format_answer(value, locale, form, CALC_SHOWN_DIGITS, number, sizeof(number));

	/* A negative one stands bare only first, with nothing that binds to it after. */
	parentheses = 0;
	if (value->negative != 0) {
		next = -1;
		if (index + 1 < expression->count)
			next = expression->items[index + 1].kind;

		/* A sign or an operation that binds tighter would take the minus away from it. */
		if (index != 0 ||
		    next == CALC_POWER ||
		    next == CALC_ROOT ||
		    next == CALC_SQUARE ||
		    next == CALC_FACTORIAL ||
		    next == CALC_PERCENT)
			parentheses = 1;
	}

	/* Starts with an empty text. */
	used = 0;
	text[0] = '\0';
	if (parentheses != 0)
		used = format_put(text, used, "(");

	/* Writes the number. */
	used = format_put(text, used, number);
	if (parentheses != 0)
		used = format_put(text, used, ")");

	/* Succeeded: reports the length. */
	return used;
}

/* Tells whether a sign at an index stands between two operands. */
static int
format_is_binary(
	const struct calc_expression *expression,
	int index)
{
	enum calc_kind left;
	int ends;
	int kind;

	/* Times and divide always do. */
	kind = expression->items[index].kind;
	if (kind == CALC_MULTIPLY || kind == CALC_DIVIDE)
		return 1;

	/* A plus or minus does after an operand. */
	if (index == 0)
		return 0;

	/* The item before must end an operand. */
	left = (enum calc_kind)expression->items[index - 1].kind;
	ends = calc_kind_ends(left);
	if (ends == 0)
		return 0;

	/* Succeeded: it stands between two operands. */
	return 1;
}

/* Gives how many items at an index make a power of ten without a digit, or 0. */
static int
format_empty_exponent(
	const struct calc_expression *expression,
	int index)
{
	int items;
	int next;
	int kind;

	/* Only the mark starts one. */
	if (expression->items[index].kind != CALC_EXPONENT)
		return 0;

	/* Its sign, if any, goes with it. */
	items = 1;
	next = index + 1;
	if (next < expression->count) {
		kind = expression->items[next].kind;
		if (kind == CALC_ADD || kind == CALC_SUBTRACT) {
			items++;
			next++;
		}
	}

	/* A digit after them completes it. */
	if (next < expression->count && expression->items[next].kind == CALC_DIGIT)
		return 0;

	/* Succeeded: the power of ten is still empty. */
	return items;
}
