/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expression broken into lines at its items.  A number stays whole, an
 * operator between two operands stays with the one before it, and a number
 * too long for a line is broken after a group mark, which stays at the end of
 * the line.
 */

#include "view-lines.h"
#include "view-text.h"

#include <keiland/keiland_text.h>

#include <string.h>

static int view_chunk_end(const struct calc_expression *expression, int start);
static int view_group_before(const struct calc_expression *expression, const struct calc_view_frame *frame, int first, int index);
static int view_is_number_part(const struct calc_expression *expression, int index);

/*
 * Measures each item as it is shown, with the space after an operator and the
 * group mark before a digit.
 */
void
calc_view_measure(
	const struct calc_view *view,
	const struct kl_style *style,
	const struct calc_expression *expression,
	struct calc_view_frame *frame)
{
	const struct calc_item *item;
	char text[CALC_ANSWER_ROOM];
	size_t length;
	size_t group;
	int space;
	int mark;
	int order;
	int i;

	/* The widths of the space beside an operator and of the mark between groups of digits. */
	space = kl_text_width(style->text, " ", 1U, frame->pixels, 0);
	group = strlen(view->locale->group);
	mark = kl_text_width(style->text, view->locale->group, group, frame->pixels, 0);
	for (i = 0; i < expression->count; i++) {
		length = calc_format_item(expression, i, view->locale, text, sizeof(text));
		frame->widths[i] = calc_view_text_width(style, text, length, frame->pixels, 0);

		/* A digit that starts a group is written with the mark before it. */
		frame->marks[i] = 0;
		item = &expression->items[i];
		if (item->kind == CALC_DIGIT &&
		    group != 0U &&
		    length > group) {
			order = strncmp(text, view->locale->group, group);
			if (order == 0)
				frame->marks[i] = mark;
		}

		/* An operator between two operands takes spaces on both sides. */
		frame->trims[i] = 0;
		if (length > 0U && text[length - 1U] == ' ')
			frame->trims[i] = space;

		/* An operator written with a space before it joins two operands. */
		frame->binary[i] = 0;
		if (text[0] == ' ')
			frame->binary[i] = 1;

		/* A power and a root join their two operands, too. */
		if (item->kind == CALC_POWER || item->kind == CALC_ROOT)
			frame->binary[i] = 1;
	}
}

/*
 * Breaks the expression into lines: a number stays whole, and an operator
 * between two operands goes with the one before it.  Only a unit wider than a
 * line is broken, between its items: after a group mark where the number has
 * one on the line, which then ends the line.
 */
void
calc_view_break(
	struct calc_view *view,
	const struct calc_expression *expression,
	const struct calc_view_frame *frame)
{
	int start;
	int end;
	int width;
	int full;
	int trim;
	int split;
	int over;
	int mark;
	int from;
	int i;

	/* The first line starts at the first item. */
	view->lines[0] = 0;
	view->line_count = 1;
	width = 0;
	for (start = 0; start < expression->count; start = end) {
		/* A number, or one item, and the operators that go with it. */
		end = view_chunk_end(expression, start);
		while (end < expression->count && frame->binary[end] != 0)
			end++;

		/* The unit's width. */
		full = 0;
		for (i = start; i < end; i++)
			full += frame->widths[i];

		/* The space at its end, which a line's end drops. */
		trim = frame->trims[end - 1];

		/* It starts a new line when it does not fit this one. */
		if (width > 0 && width + full - trim > frame->room) {
			view->lines[view->line_count] = start;
			view->line_count++;
			width = 0;
		}

		/* A number wider than a line is broken between its digits. */
		split = 0;
		if (width == 0 && full - trim > frame->room)
			split = 1;

		/* A unit that fits goes on the line as it is. */
		if (split == 0) {
			width += full;
			continue;
		}

		/* Else it is broken between its items. */
		for (i = start; i < end; i++) {
			/* Room is kept for the next item's mark, which stays here if the line ends after this one. */
			mark = 0;
			if (i + 1 < end)
				mark = frame->marks[i + 1];

			/* Whether the item would go past the line's room. */
			over = 0;
			if (width > 0 && width + frame->widths[i] + mark - frame->trims[i] > frame->room)
				over = 1;

			/* The item stays on this line, as does one that may not start a line. */
			if (over == 0 || frame->binary[i] != 0) {
				width += frame->widths[i];
				continue;
			}

			/* A new line, from the last group mark when there is one; the item is then tried on it. */
			from = view_group_before(expression, frame, view->lines[view->line_count - 1], i);
			view->lines[view->line_count] = from;
			view->line_count++;
			width = -frame->marks[from];
			for (; from < i; from++)
				width += frame->widths[from];

			/* An item that begins the new line is placed; a later one is tried again. */
			if (i == view->lines[view->line_count - 1])
				width += frame->widths[i];
			else
				i--;
		}
	}

	/* The end of the last line. */
	view->lines[view->line_count] = expression->count;
}

/*
 * Finds the line the caret is shown on: the later one at a break, the last at
 * the end.
 */
int
calc_view_caret_line(
	const struct calc_view *view,
	const struct calc_expression *expression)
{
	int line;

	/* At the end of the expression the caret is on the last line. */
	if (expression->caret >= expression->count)
		return view->line_count - 1;

	/* The line that holds the item after the caret. */
	for (line = 0; line < view->line_count - 1; line++) {
		if (expression->caret < view->lines[line + 1])
			break;
	}

	/* Succeeded: the caret's line. */
	return line;
}

/*
 * Finds the x of the edge before an item of a line; the lines end at the right
 * margin.
 */
int
calc_view_boundary_x(
	const struct calc_view *view,
	const struct calc_view_frame *frame,
	int count,
	int line,
	int index)
{
	int first;
	int last;
	int width;
	int x;
	int i;

	/* A line broken before the end drops its last space and takes the next item's mark. */
	first = view->lines[line];
	last = view->lines[line + 1];
	width = 0;
	for (i = first; i < last; i++)
		width += calc_view_item_width(frame, first, i);

	/* The next item's mark stays on this line, and its last space goes. */
	if (last < count)
		width += frame->marks[last] - frame->trims[last - 1];

	/* The line ends at the right margin; each item before the edge moves it right. */
	x = frame->right - width;
	for (i = first; i < index; i++)
		x += calc_view_item_width(frame, first, i);

	/* Succeeded: the edge's place. */
	return x;
}

/*
 * Tells how wide an item is on a line that starts at first: the first one's
 * mark is on the line before.
 */
int
calc_view_item_width(
	const struct calc_view_frame *frame,
	int first,
	int index)
{
	if (index == first)
		return frame->widths[index] - frame->marks[index];

	/* Succeeded: the whole item. */
	return frame->widths[index];
}

/* Finds where the unit starting at an item ends: a whole number, or the item alone. */
static int
view_chunk_end(
	const struct calc_expression *expression,
	int start)
{
	int part;
	int end;

	/* The item alone, unless it begins a number. */
	end = start + 1;
	part = view_is_number_part(expression, start);
	if (part == 0)
		return end;

	/* Every part of the number that follows. */
	for (; end < expression->count; end++) {
		part = view_is_number_part(expression, end);
		if (part == 0)
			break;
	}

	/* Succeeded: the number's end. */
	return end;
}

/* Finds where to end a full line before an item: after the last group mark of its digits, or right there. */
static int
view_group_before(
	const struct calc_expression *expression,
	const struct calc_view_frame *frame,
	int first,
	int index)
{
	int i;

	/* Back over the digits of the line, but not to its start. */
	for (i = index; i > first; i--) {
		if (frame->marks[i] != 0)
			return i;

		/* An item that is no digit ends the run of digits. */
		if (expression->items[i - 1].kind != CALC_DIGIT)
			break;
	}

	/* Succeeded: no mark to break after. */
	return index;
}

/* Tells whether an item is written as part of a number: a digit, the point, an exponent or its sign. */
static int
view_is_number_part(
	const struct calc_expression *expression,
	int index)
{
	enum calc_kind kind;
	enum calc_kind before;

	/* Digits, the point and the exponent's mark. */
	kind = (enum calc_kind)expression->items[index].kind;
	if (kind == CALC_DIGIT ||
	    kind == CALC_POINT ||
	    kind == CALC_EXPONENT)
		return 1;

	/* A sign right after the exponent's mark is the exponent's. */
	if (index == 0 ||
	    (kind != CALC_ADD && kind != CALC_SUBTRACT))
		return 0;

	/* What stands before the sign tells whose it is. */
	before = (enum calc_kind)expression->items[index - 1].kind;
	if (before == CALC_EXPONENT)
		return 1;

	/* Succeeded: not a part of a number. */
	return 0;
}
