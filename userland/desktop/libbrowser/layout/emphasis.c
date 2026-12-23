/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Text emphasis marks (https://drafts.csswg.org/css-text-decor-3/#emphasis-marks):
 * a small mark over or under each character of an emphasized text, at half
 * the text's font size.  The line layout (inline.c) asks here how far the
 * marks of a line reach, to make room for them as it does for ruby
 * annotations; the painting asks which mark is drawn, in what font and
 * beside which characters.
 */

#include "layout/layout.h"

#include "base/unicode.h"

#include <errno.h>

/*
 * A range of code points that get no mark.
 */
struct emphasis_range {
	uint32_t first;
	uint32_t last;
};

/*
 * The characters that get no mark: separators, controls, formats and
 * punctuation.  The punctuation characters that stand for words or signs
 * (# % & * @, the section and pilcrow signs, the per mille signs, the
 * daggers and their kin) are not listed: they get marks.
 */
static const struct emphasis_range emphasis_unmarked[] = {
	{ 0x0000, 0x0022 }, { 0x0027, 0x0029 }, { 0x002c, 0x002f }, { 0x003a, 0x003b }, { 0x003f, 0x003f },
	{ 0x005b, 0x005d }, { 0x005f, 0x005f }, { 0x007b, 0x007b }, { 0x007d, 0x007d }, { 0x007f, 0x00a1 },
	{ 0x00ab, 0x00ab }, { 0x00ad, 0x00ad }, { 0x00b7, 0x00b7 }, { 0x00bb, 0x00bb }, { 0x00bf, 0x00bf },
	{ 0x037e, 0x037e }, { 0x0387, 0x0387 }, { 0x055a, 0x055f }, { 0x0589, 0x058a }, { 0x05be, 0x05be },
	{ 0x05c0, 0x05c0 }, { 0x05c3, 0x05c3 }, { 0x05c6, 0x05c6 }, { 0x05f3, 0x05f4 }, { 0x0609, 0x060a },
	{ 0x060c, 0x060d }, { 0x061b, 0x061b }, { 0x061d, 0x061f }, { 0x066c, 0x066d }, { 0x06d4, 0x06d4 },
	{ 0x0700, 0x070d }, { 0x07f7, 0x07f9 }, { 0x0964, 0x0965 }, { 0x0970, 0x0970 }, { 0x0e4f, 0x0e4f },
	{ 0x0e5a, 0x0e5b }, { 0x0f04, 0x0f12 }, { 0x0f14, 0x0f14 }, { 0x0f3a, 0x0f3d }, { 0x0f85, 0x0f85 },
	{ 0x104a, 0x104f }, { 0x10fb, 0x10fb }, { 0x1360, 0x1368 }, { 0x166e, 0x166e }, { 0x1680, 0x1680 },
	{ 0x169b, 0x169c }, { 0x17d4, 0x17d6 }, { 0x17d8, 0x17da }, { 0x1800, 0x180a }, { 0x2000, 0x202f },
	{ 0x2032, 0x203a }, { 0x203c, 0x2041 }, { 0x2043, 0x2043 }, { 0x2045, 0x2046 }, { 0x2048, 0x2051 },
	{ 0x2053, 0x206f }, { 0x207d, 0x207e }, { 0x208d, 0x208e }, { 0x2308, 0x230b }, { 0x2329, 0x232a },
	{ 0x2768, 0x2775 }, { 0x27c5, 0x27c6 }, { 0x27e6, 0x27ef }, { 0x2983, 0x2998 }, { 0x29d8, 0x29db },
	{ 0x29fc, 0x29fd }, { 0x2cf9, 0x2cfc }, { 0x2cfe, 0x2cff }, { 0x2d70, 0x2d70 }, { 0x2e00, 0x2e2e },
	{ 0x2e30, 0x2e4f }, { 0x2e52, 0x2e5d }, { 0x3000, 0x3003 }, { 0x3008, 0x3011 }, { 0x3014, 0x301f },
	{ 0x3030, 0x3030 }, { 0x303d, 0x303d }, { 0x30a0, 0x30a0 }, { 0x30fb, 0x30fb }, { 0xa4fe, 0xa4ff },
	{ 0xa60d, 0xa60f }, { 0xa673, 0xa673 }, { 0xa67e, 0xa67e }, { 0xfe10, 0xfe19 }, { 0xfe30, 0xfe52 },
	{ 0xfe54, 0xfe5e }, { 0xfe60, 0xfe61 }, { 0xfe63, 0xfe63 }, { 0xfe68, 0xfe68 }, { 0xfe6b, 0xfe6b },
	{ 0xfeff, 0xfeff }, { 0xff01, 0xff02 }, { 0xff07, 0xff0a }, { 0xff0c, 0xff0f }, { 0xff1a, 0xff1b },
	{ 0xff1f, 0xff20 }, { 0xff3b, 0xff3d }, { 0xff3f, 0xff3f }, { 0xff5b, 0xff5b }, { 0xff5d, 0xff5d },
	{ 0xff5f, 0xff65 }
};

/* Function prototypes. */
static int emphasis_same(const struct css_style *first, const struct css_style *second);

/*
 * Gives the style a box's marks are drawn by: on the first line of a block
 * with a ::first-line style (first_line_block, NULL on other lines), the
 * ::first-line's when the box has the block's marks (it inherits them),
 * the box's own otherwise.
 */
const struct css_style *
layout_emphasis_style(
	const struct layout_box *first_line_block,
	const struct layout_box *box)
{
	int same;

	/* Only the first line of a block with its own style for it differs. */
	if (first_line_block == NULL || first_line_block->first_line_style == NULL)
		return box->style;

	/* A box with marks of its own keeps them. */
	same = emphasis_same(box->style, first_line_block->style);
	if (!same)
		return box->style;
	return first_line_block->first_line_style;
}

/*
 * Gives the character a style's marks are drawn with in a horizontal or
 * vertical line, or 0 when it has none.
 */
uint32_t
layout_emphasis_code_point(
	const struct css_style *style,
	int vertical)
{
	uint32_t code_point;
	uint16_t units[2];
	size_t length;
	int mark;
	int open;

	/* The shape the keywords ask for: by default a dot in a horizontal line and a sesame in a vertical one. */
	mark = style->text_emphasis_mark;
	open = style->text_emphasis_open;
	if (mark == CSS_EMPHASIS_AUTO)
		mark = vertical ? CSS_EMPHASIS_SESAME : CSS_EMPHASIS_DOT;

	/* The character of each shape, filled or open. */
	switch (mark) {
	case CSS_EMPHASIS_DOT:
		return open ? 0x25e6U : 0x2022U;
	case CSS_EMPHASIS_CIRCLE:
		return open ? 0x25cbU : 0x25cfU;
	case CSS_EMPHASIS_DOUBLE_CIRCLE:
		return open ? 0x25ceU : 0x25c9U;
	case CSS_EMPHASIS_TRIANGLE:
		return open ? 0x25b3U : 0x25b2U;
	case CSS_EMPHASIS_SESAME:
		return open ? 0xfe46U : 0xfe45U;
	default:
		break;
	}

	/* A string draws its first character. */
	if (mark != CSS_EMPHASIS_STRING || style->text_emphasis_text == NULL || style->text_emphasis_text->length == 0U)
		return 0;
	length = 1;
	units[0] = vm_string_at(style->text_emphasis_text, 0);
	if (style->text_emphasis_text->length > 1U) {
		units[1] = vm_string_at(style->text_emphasis_text, 1);
		length = 2;
	}
	(void)wb_utf16_decode(units, length, &code_point);
	return code_point;
}

/*
 * Tells whether a character gets a mark.
 */
int
layout_emphasis_marked(
	uint32_t code_point)
{
	size_t low;
	size_t high;
	size_t middle;

	/* The ranges are in order, so the one that could hold the character is found by halving. */
	low = 0;
	high = sizeof(emphasis_unmarked) / sizeof(emphasis_unmarked[0]);
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (code_point < emphasis_unmarked[middle].first)
			high = middle;
		else if (code_point > emphasis_unmarked[middle].last)
			low = middle + 1U;
		else
			return 0;
	}

	/* A character in no range is marked. */
	return 1;
}

/*
 * Makes the font of a text's marks: the text's, at half its size.
 */
void
layout_emphasis_font(
	const struct text_font *base,
	struct text_font *font)
{
	float rounded;

	/* The same faces, drawn at half the size and without an outline. */
	*font = *base;
	font->size = base->size / 2.0f;
	font->stroke = 0;

	/* The rasterizer asks for a whole size of at least one pixel. */
	rounded = font->size + 0.5f;
	if (rounded < 1.0f)
		rounded = 1.0f;
	font->pixels = (unsigned)rounded;
}

/*
 * Measures how far a fragment's marks reach from its baseline.
 *
 * They reach over its ascent or under its descent by the height of their
 * font.  *over and *under are 0 on a side with no mark, as both are for a
 * fragment with no character that is marked.  Returns 0 or an error of
 * the text system.
 */
int
layout_emphasis_reach(
	const struct layout_tree *tree,
	const struct css_style *style,
	const struct layout_fragment *fragment,
	layout_unit *over,
	layout_unit *under)
{
	struct text_metrics metrics;
	struct text_font font;
	layout_unit height;
	uint32_t code_point;
	size_t offset;
	int marked;
	int error;

	/* Most text has no marks, and a box's edge has no characters. */
	*over = 0;
	*under = 0;
	if (style->text_emphasis_mark == CSS_EMPHASIS_NONE || fragment->edge != 0 || fragment->text == NULL)
		return 0;
	if (fragment->font.size == 0.0f || layout_emphasis_code_point(style, 0) == 0U)
		return 0;

	/* A piece of spaces and punctuation alone has no mark to make room for. */
	marked = 0;
	for (offset = 0; offset < fragment->length && !marked;) {
		offset += wb_utf16_decode(fragment->text + offset, fragment->length - offset, &code_point);
		marked = layout_emphasis_marked(code_point);
	}
	if (!marked)
		return 0;

	/* The height of the marks' font. */
	layout_emphasis_font(&fragment->font, &font);
	error = text_font_metrics(tree->text, &font, &metrics);
	if (error != 0)
		return error;
	height = (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT;

	/* The marks stand past the text on the side the style puts them. */
	if (style->text_emphasis_under)
		*under = fragment->descent + height;
	else
		*over = fragment->ascent + height;

	/* Succeeded: the reach is measured. */
	return 0;
}

/*
 * Widens how far a horizontal line reaches over and under its baseline by
 * the marks of its fragments (first_line_block as layout_emphasis_style).
 * Returns 0 or an error of the text system.
 */
int
layout_emphasis_line_reach(
	const struct layout_tree *tree,
	const struct layout_box *first_line_block,
	const struct layout_line *line,
	layout_unit *over,
	layout_unit *under)
{
	const struct layout_fragment *fragment;
	const struct css_style *style;
	layout_unit up;
	layout_unit down;
	size_t index;
	int error;

	/* Each fragment's marks, moved by its shift from the baseline. */
	for (index = 0; index < line->fragment_count; index++) {
		fragment = &line->fragments[index];
		style = layout_emphasis_style(first_line_block, fragment->box);
		error = layout_emphasis_reach(tree, style, fragment, &up, &down);
		if (error != 0)
			return error;
		if (up != 0 && up - fragment->shift > *over)
			*over = up - fragment->shift;
		if (down != 0 && down + fragment->shift > *under)
			*under = down + fragment->shift;
	}

	/* Succeeded: the line's marks are measured. */
	return 0;
}

/* Tells whether two styles draw the same marks. */
static int
emphasis_same(
	const struct css_style *first,
	const struct css_style *second)
{
	return first->text_emphasis_mark == second->text_emphasis_mark &&
	    first->text_emphasis_open == second->text_emphasis_open &&
	    first->text_emphasis_text == second->text_emphasis_text &&
	    first->text_emphasis_color == second->text_emphasis_color &&
	    first->text_emphasis_current_color == second->text_emphasis_current_color &&
	    first->text_emphasis_under == second->text_emphasis_under &&
	    first->text_emphasis_left == second->text_emphasis_left;
}
