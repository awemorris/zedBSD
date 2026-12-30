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
#include <stdlib.h>

static int transform_walk(struct layout_tree *tree, struct layout_box *box, uint32_t *previous, int depth);
static int transform_text(struct layout_tree *tree, struct layout_box *box, uint32_t *previous);
static unsigned transform_point(int kind, const uint16_t *text, size_t length, size_t next, uint32_t code_point, uint32_t previous, uint32_t mapped[WB_CASE_MAX]);
static uint32_t transform_math(uint32_t code_point);
static int transform_joins(uint32_t code_point);
static int transform_sigma_final(const uint16_t *text, size_t length, size_t next, uint32_t previous);
static uint32_t transform_last(const struct layout_box *box, uint32_t previous);
static uint32_t transform_measure(int kind, const uint16_t *text, size_t length, uint32_t previous, size_t *count, int *changed, int *sized);
static void transform_write(int kind, const uint16_t *text, size_t length, size_t base, uint32_t previous, uint16_t *units, size_t *map);
static size_t transform_find(const size_t *map, size_t length, size_t source);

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
	uint16_t *units;
	size_t *map;
	size_t length;
	uint32_t walk;
	int kind;
	int changed;
	int sized;

	/* The length of the transformed text, and whether any character changes or changes its length. */
	kind = box->style->text_transform;
	walk = transform_measure(kind, box->text, box->text_length, *previous, &length, &changed, &sized);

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
	transform_write(kind, box->text, box->text_length, box->text_source, *previous, units, map);

	/* The box shows the transformed text. */
	box->text = units;
	box->text_length = length;
	box->text_map = map;
	*previous = walk;
	return 0;
}

/*
 * Measures what a run of text becomes: how many units, whether any character changes, and whether any changes
 * its length.  Returns the run's last character that is not case-ignorable (previous when it has none).
 */
static uint32_t
transform_measure(
	int kind,
	const uint16_t *text,
	size_t length,
	uint32_t previous,
	size_t *count,
	int *changed,
	int *sized)
{
	uint32_t mapped[WB_CASE_MAX];
	uint32_t code_point;
	size_t offset;
	size_t used;
	size_t units;
	unsigned items;
	unsigned item;

	*count = 0;
	*changed = 0;
	*sized = 0;
	for (offset = 0; offset < length; offset += used) {
		used = wb_utf16_decode(text + offset, length - offset, &code_point);
		items = transform_point(kind, text, length, offset + used, code_point, previous, mapped);
		units = 0;
		for (item = 0; item < items; item++) {
			units += mapped[item] > 0xffffU ? 2U : 1U;
			if (mapped[item] != code_point)
				*changed = 1;
		}
		if (items != 1U)
			*changed = 1;
		if (units != used)
			*sized = 1;
		*count += units;
		if (!wb_case_is_ignorable(code_point))
			previous = code_point;
	}
	return previous;
}

/*
 * Writes what a run of text becomes into units (as many as transform_measure counted) and, when map is not
 * NULL, for each unit base plus where in the run its character starts, and base plus the run's length after
 * the last.
 */
static void
transform_write(
	int kind,
	const uint16_t *text,
	size_t length,
	size_t base,
	uint32_t previous,
	uint16_t *units,
	size_t *map)
{
	uint32_t mapped[WB_CASE_MAX];
	uint32_t code_point;
	size_t offset;
	size_t used;
	size_t at;
	size_t written;
	unsigned items;
	unsigned item;

	at = 0;
	for (offset = 0; offset < length; offset += used) {
		used = wb_utf16_decode(text + offset, length - offset, &code_point);
		items = transform_point(kind, text, length, offset + used, code_point, previous, mapped);
		for (item = 0; item < items; item++) {
			written = wb_utf16_encode(mapped[item], units + at);
			if (map != NULL) {
				map[at] = base + offset;
				if (written == 2U)
					map[at + 1U] = base + offset;
			}
			at += written;
		}
		if (!wb_case_is_ignorable(code_point))
			previous = code_point;
	}
	if (map != NULL)
		map[at] = base + length;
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
	size_t units;

	switch (kind) {
	case CSS_TEXT_TRANSFORM_MATH_AUTO:
		/* Only a text of one character is a letter of a formula (a name as "sin" stands). */
		units = code_point > 0xffffU ? 2U : 1U;
		mapped[0] = code_point;
		if (next == length && units == length)
			mapped[0] = transform_math(code_point);
		return 1;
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

/* Gives the mathematical italic form of a letter (the italic mappings of MathML Core), or the letter itself. */
static uint32_t
transform_math(
	uint32_t code_point)
{
	/* Each run of letters and where its italic forms start; h alone has its italic apart, as Planck's constant. */
	static const struct {
		uint32_t first;
		uint32_t last;
		uint32_t italic;
	} runs[] = {
		{ 0x41U, 0x5aU, 0x1d434U },
		{ 0x68U, 0x68U, 0x210eU },
		{ 0x61U, 0x7aU, 0x1d44eU },
		{ 0x131U, 0x131U, 0x1d6a4U },
		{ 0x237U, 0x237U, 0x1d6a5U },
		{ 0x391U, 0x3a1U, 0x1d6e2U },
		{ 0x3a3U, 0x3a9U, 0x1d6f4U },
		{ 0x3b1U, 0x3c9U, 0x1d6fcU },
		{ 0x3d1U, 0x3d1U, 0x1d717U },
		{ 0x3d5U, 0x3d5U, 0x1d719U },
		{ 0x3d6U, 0x3d6U, 0x1d71bU },
		{ 0x3f0U, 0x3f0U, 0x1d718U },
		{ 0x3f1U, 0x3f1U, 0x1d71aU },
		{ 0x3f4U, 0x3f4U, 0x1d6f3U },
		{ 0x3f5U, 0x3f5U, 0x1d716U },
		{ 0x2202U, 0x2202U, 0x1d715U },
		{ 0x2207U, 0x2207U, 0x1d6fbU }
	};
	size_t index;

	/* The first run the letter is in. */
	for (index = 0; index < sizeof(runs) / sizeof(runs[0]); index++) {
		if (code_point >= runs[index].first && code_point <= runs[index].last)
			return runs[index].italic + (code_point - runs[index].first);
	}

	/* A letter without an italic form. */
	return code_point;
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
	if (box->text_map == NULL) {
		if (source <= box->text_source)
			return 0;
		if (source - box->text_source > box->text_length)
			return box->text_length;
		return source - box->text_source;
	}
	return transform_find(box->text_map, box->text_length, source);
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

/* Finds in a map of a text of length units the first unit whose place is at or after source. */
static size_t
transform_find(
	const size_t *map,
	size_t length,
	size_t source)
{
	size_t low;
	size_t high;
	size_t middle;

	low = 0;
	high = length;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (map[middle] < source) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}
	return low;
}

/* Prepares the text a form control shows, empty. */
void
layout_shown_init(
	struct layout_shown *shown)
{
	wb_units_init(&shown->text);
	shown->map = NULL;
}

/* Frees the text a form control shows. */
void
layout_shown_release(
	struct layout_shown *shown)
{
	wb_units_release(&shown->text);
	free(shown->map);
	shown->map = NULL;
}

/*
 * Makes the text a form control shows of a run of its value or label standing alone (its content starts with
 * it) by a text-transform.  Returns 0 or ENOMEM.
 */
int
layout_shown_transform(
	int kind,
	const uint16_t *text,
	size_t length,
	struct layout_shown *shown)
{
	size_t count;
	int changed;
	int sized;
	int error;

	/* Nothing of a former run stays. */
	wb_units_clear(&shown->text);
	free(shown->map);
	shown->map = NULL;

	/* Text that no character of changes shows as it is. */
	changed = 0;
	sized = 0;
	count = length;
	if (kind != CSS_TEXT_TRANSFORM_NONE)
		(void)transform_measure(kind, text, length, 0, &count, &changed, &sized);
	if (!changed)
		return wb_units_append(&shown->text, text, length);

	/* The transformed text, and where its units came from when characters changed their length. */
	error = wb_units_reserve(&shown->text, count);
	if (error != 0)
		return error;
	if (sized) {
		shown->map = malloc((count + 1U) * sizeof(*shown->map));
		if (shown->map == NULL)
			return ENOMEM;
	}
	transform_write(kind, text, length, 0, 0, shown->text.data, shown->map);
	shown->text.length = count;
	return 0;
}

/* Finds the unit of the text a form control shows where a place in its run (0 to the run's length) is drawn. */
size_t
layout_shown_unit(
	const struct layout_shown *shown,
	size_t source)
{
	if (shown->map == NULL)
		return source < shown->text.length ? source : shown->text.length;
	return transform_find(shown->map, shown->text.length, source);
}

/* Finds the place in a control's run (its value or label) of a unit of the text it shows, which a character's units share. */
size_t
layout_shown_source(
	const struct layout_shown *shown,
	size_t unit)
{
	if (unit > shown->text.length)
		unit = shown->text.length;
	if (shown->map == NULL)
		return unit;
	return shown->map[unit];
}
