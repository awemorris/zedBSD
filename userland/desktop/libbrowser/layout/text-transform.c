/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The text text-transform changes.  Once the boxes are built, each text box
 * whose style has a text-transform other than none takes a transformed copy
 * of its text in the tree's arena, which the lines measure and break and the
 * painting draws.  A character may become more than one (ß in upper case is
 * SS), so such a box keeps, for each unit of its text, where in its node's
 * data the character it came from starts (text_map); the caret, the point
 * under the pointer and the rectangles of a range go through it.
 *
 * uppercase and lowercase are Unicode's full case mappings (lowercase's
 * capital sigma is final by what is around it); capitalize puts the first
 * letter of each word in titlecase, a word starting where the character
 * before it, the case-ignorable ones passed by, is neither a cased letter nor
 * a digit.  That character may be in another box of the same line content:
 * a line break, a replaced box and a block start the content again, and an
 * inline block, a float and a box out of the flow are content of their own.
 * https://drafts.csswg.org/css-text-3/#text-transform-property
 */

#include "layout/layout.h"
#include "base/unicode.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

static int transform_walk(struct layout_tree *tree, struct layout_box *box, uint32_t *previous, int depth);
static int transform_text(struct layout_tree *tree, struct layout_box *box, uint32_t *previous);
static unsigned transform_point(int kind, const uint16_t *text, size_t length, size_t next, uint32_t code_point, uint32_t previous, uint32_t mapped[WB_CASE_MAX]);
static int transform_joins(uint32_t code_point);
static int transform_sigma_final(const uint16_t *text, size_t length, size_t next, uint32_t previous);
static uint32_t transform_last(const struct layout_box *box, uint32_t previous);

/* Transforms the text of the boxes this build made below a root.  Returns 0 or ENOMEM. */
int
layout_text_transform(
	struct layout_tree *tree,
	struct layout_box *root)
{
	uint32_t previous;

	previous = 0;
	return transform_walk(tree, root, &previous, 0);
}

/* Walks a box in the order of its content, with the last character before it that is not case-ignorable (0: none). */
static int
transform_walk(
	struct layout_tree *tree,
	struct layout_box *box,
	uint32_t *previous,
	int depth)
{
	struct layout_box *child;
	uint32_t own;
	int error;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* Text: transformed (a box of the previous tree was when it was made), and its last character. */
	if (box->kind == LAYOUT_TEXT) {
		if (box->born == tree->serial && box->style->text_transform != CSS_TEXT_TRANSFORM_NONE)
			return transform_text(tree, box, previous);
		*previous = transform_last(box, *previous);
		return 0;
	}

	/* A line break and a replaced box start the content after them again. */
	if (box->kind == LAYOUT_LINE_BREAK || box->kind == LAYOUT_REPLACED || box->replaced) {
		*previous = 0;
		return 0;
	}

	/* An inline block, a float and a box out of the flow are content of their own; the content around them goes on. */
	if (box->atomic || box->out_of_flow || box->floating != CSS_FLOAT_NONE) {
		if (box->born != tree->serial)
			return 0;
		own = 0;
		for (child = box->first_child; child != NULL; child = child->next) {
			error = transform_walk(tree, child, &own, depth + 1);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* An inline box's content is part of the content around it. */
	if (box->kind == LAYOUT_INLINE) {
		for (child = box->first_child; child != NULL; child = child->next) {
			error = transform_walk(tree, child, previous, depth + 1);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* A block starts its content, and the content after it starts again; one of the previous tree is as it was made. */
	*previous = 0;
	if (box->born == tree->serial) {
		for (child = box->first_child; child != NULL; child = child->next) {
			error = transform_walk(tree, child, previous, depth + 1);
			if (error != 0)
				return error;
		}
	}
	*previous = 0;
	return 0;
}

/* Gives a text box its transformed text (and its map when characters changed their length). */
static int
transform_text(
	struct layout_tree *tree,
	struct layout_box *box,
	uint32_t *previous)
{
	uint32_t mapped[WB_CASE_MAX];
	uint32_t code_point;
	uint32_t walk;
	uint16_t *units;
	size_t *map;
	size_t offset;
	size_t used;
	size_t count;
	size_t length;
	size_t at;
	size_t written;
	unsigned items;
	unsigned item;
	int kind;
	int changed;
	int sized;

	kind = box->style->text_transform;

	/* The length of the transformed text, and whether any character changes or changes its length. */
	length = 0;
	changed = 0;
	sized = 0;
	walk = *previous;
	for (offset = 0; offset < box->text_length; offset += used) {
		used = wb_utf16_decode(box->text + offset, box->text_length - offset, &code_point);
		items = transform_point(kind, box->text, box->text_length, offset + used, code_point, walk, mapped);
		count = 0;
		for (item = 0; item < items; item++) {
			count += mapped[item] > 0xffffU ? 2U : 1U;
			if (mapped[item] != code_point)
				changed = 1;
		}
		if (items != 1U)
			changed = 1;
		if (count != used)
			sized = 1;
		length += count;
		if (!wb_case_is_ignorable(code_point))
			walk = code_point;
	}

	/* Text that does not change keeps the node's data. */
	if (!changed) {
		*previous = walk;
		return 0;
	}

	/* The transformed text, and where its units came from. */
	units = wb_arena_alloc(&tree->arena, length * sizeof(*units));
	if (units == NULL)
		return ENOMEM;
	map = NULL;
	if (sized) {
		map = wb_arena_alloc(&tree->arena, (length + 1U) * sizeof(*map));
		if (map == NULL)
			return ENOMEM;
	}
	at = 0;
	walk = *previous;
	for (offset = 0; offset < box->text_length; offset += used) {
		used = wb_utf16_decode(box->text + offset, box->text_length - offset, &code_point);
		items = transform_point(kind, box->text, box->text_length, offset + used, code_point, walk, mapped);
		for (item = 0; item < items; item++) {
			written = wb_utf16_encode(mapped[item], units + at);
			if (map != NULL) {
				map[at] = box->text_source + offset;
				if (written == 2U)
					map[at + 1U] = box->text_source + offset;
			}
			at += written;
		}
		if (!wb_case_is_ignorable(code_point))
			walk = code_point;
	}
	if (map != NULL)
		map[length] = box->text_source + box->text_length;

	/* The box shows the transformed text. */
	box->text = units;
	box->text_length = length;
	box->text_map = map;
	*previous = walk;
	return 0;
}

/* Maps one code point by a text-transform; next is where the text after it starts.  Reports how many code points it became. */
static unsigned
transform_point(
	int kind,
	const uint16_t *text,
	size_t length,
	size_t next,
	uint32_t code_point,
	uint32_t previous,
	uint32_t mapped[WB_CASE_MAX])
{
	switch (kind) {
	case CSS_TEXT_TRANSFORM_UPPERCASE:
		return wb_case_map(code_point, 1, mapped);
	case CSS_TEXT_TRANSFORM_LOWERCASE:
		if (code_point == 0x03a3U) {
			mapped[0] = transform_sigma_final(text, length, next, previous) ? 0x03c2U : 0x03c3U;
			return 1;
		}
		return wb_case_map(code_point, 0, mapped);
	case CSS_TEXT_TRANSFORM_CAPITALIZE:
		mapped[0] = code_point;
		if (!wb_case_is_ignorable(code_point) && !transform_joins(previous))
			mapped[0] = wb_case_title(code_point);
		return 1;
	default:
		break;
	}
	mapped[0] = code_point;
	return 1;
}

/* Tells whether a character continues the word a letter after it is in: a cased letter or a digit. */
static int
transform_joins(
	uint32_t code_point)
{
	if (code_point == 0)
		return 0;
	if ((code_point >= 0x30U && code_point <= 0x39U) || (code_point >= 0xff10U && code_point <= 0xff19U))
		return 1;
	return wb_case_is_cased(code_point);
}

/* Tells whether a capital sigma is final: a cased letter before it and none after it in the text (case-ignorable ones passed by). */
static int
transform_sigma_final(
	const uint16_t *text,
	size_t length,
	size_t next,
	uint32_t previous)
{
	uint32_t code_point;
	size_t used;

	if (!wb_case_is_cased(previous))
		return 0;
	for (; next < length; next += used) {
		used = wb_utf16_decode(text + next, length - next, &code_point);
		if (wb_case_is_ignorable(code_point))
			continue;
		return !wb_case_is_cased(code_point);
	}
	return 1;
}

/* Finds the last character of a text box's text that is not case-ignorable (previous when it has none). */
static uint32_t
transform_last(
	const struct layout_box *box,
	uint32_t previous)
{
	uint32_t code_point;
	size_t offset;
	uint16_t unit;

	offset = box->text_length;
	while (offset > 0) {
		unit = box->text[offset - 1U];
		code_point = unit;
		offset--;
		if (unit >= 0xdc00U && unit <= 0xdfffU && offset > 0 && box->text[offset - 1U] >= 0xd800U && box->text[offset - 1U] <= 0xdbffU) {
			code_point = 0x10000U + (((uint32_t)box->text[offset - 1U] - 0xd800U) << 10) + ((uint32_t)unit - 0xdc00U);
			offset--;
		}
		if (!wb_case_is_ignorable(code_point))
			return code_point;
	}
	return previous;
}

/*
 * Reports where a unit of a text box's text (0 to its length) is in its node's data: where the character it came
 * from starts, or, when after is set and the unit is inside what one character became, where that character ends.
 */
size_t
layout_text_source(
	const struct layout_box *box,
	size_t unit,
	int after)
{
	if (unit > box->text_length)
		unit = box->text_length;
	if (box->text_map == NULL)
		return box->text_source + unit;
	if (after) {
		while (unit > 0 && unit < box->text_length && box->text_map[unit] == box->text_map[unit - 1U])
			unit++;
	}
	return box->text_map[unit];
}

/* Finds the unit of a text box's text where a place in its node's data is drawn: the first whose place is at or after it. */
size_t
layout_text_unit(
	const struct layout_box *box,
	size_t source)
{
	size_t low;
	size_t high;
	size_t middle;

	if (box->text_map == NULL) {
		if (source <= box->text_source)
			return 0;
		if (source - box->text_source > box->text_length)
			return box->text_length;
		return source - box->text_source;
	}
	low = 0;
	high = box->text_length;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (box->text_map[middle] < source) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}
	return low;
}

/* Finds the place in a text box's node's data nearest a unit of its text: inside what one character became, its start or end, whichever is nearer. */
size_t
layout_text_nearest(
	const struct layout_box *box,
	size_t unit)
{
	size_t start;
	size_t end;

	if (unit > box->text_length)
		unit = box->text_length;
	if (box->text_map == NULL)
		return box->text_source + unit;
	if (unit == 0 || unit == box->text_length || box->text_map[unit] != box->text_map[unit - 1U])
		return box->text_map[unit];
	start = unit;
	while (start > 0 && box->text_map[start] == box->text_map[start - 1U])
		start--;
	end = unit;
	while (end < box->text_length && box->text_map[end] == box->text_map[end - 1U])
		end++;
	if ((unit - start) * 2U < end - start)
		return box->text_map[start];
	return box->text_map[end];
}
