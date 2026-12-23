/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Ruby annotations (https://drafts.csswg.org/css-ruby-1/): the box of an
 * annotation (display: ruby-text in a ruby), an atomic block of one line.
 * The line layout (inline.c) keeps its base's characters together, gives
 * the base the room a wider annotation needs, lays the annotation out here
 * at the width the two come to and puts it over or under the base.
 */

#include "layout/layout.h"

#include "base/unicode.h"

#include <errno.h>
#include <string.h>

/* Function prototypes. */
static layout_unit ruby_frame(const struct layout_box *box);
static int ruby_face_em(const struct layout_tree *tree, const struct text_font *font, int face, layout_unit *over, layout_unit *under);

/*
 * Makes the style of an annotation's box that of its atomic block, in place.
 *
 * What sizes or moves a block does not apply to an annotation, so it is
 * cleared here.
 */
void
layout_ruby_text_style(
	struct css_style *style)
{
	struct css_length length;

	/* An atomic block in its base's line. */
	style->display = CSS_DISPLAY_INLINE_BLOCK;

	/* No size of its own, and no limit on one. */
	length.value = 0.0f;
	length.offset = 0.0f;
	length.unit = CSS_UNIT_AUTO;
	style->width = length;
	style->height = length;
	style->min_width = length;
	style->min_height = length;
	length.unit = CSS_UNIT_NONE;
	style->max_width = length;
	style->max_height = length;
	style->aspect_ratio = 0.0f;

	/* Nothing clips it or moves it from its baseline, and the line places it. */
	style->overflow_x = CSS_OVERFLOW_VISIBLE;
	style->overflow_y = CSS_OVERFLOW_VISIBLE;
	style->vertical_align = CSS_VALIGN_BASELINE;
	style->text_align = CSS_TEXT_ALIGN_START;

	/* It is not contained, skipped, set in columns or indented (contain's 8 is paint containment, which stays). */
	style->contain &= 8U;
	style->content_visibility = 0;
	style->multicol_count = 0;
	style->multicol_width = 0.0f;
	memset(&style->text_indent, 0, sizeof(style->text_indent));
}

/*
 * Measures the width of an annotation's margin box around its text on one line, in a block room wide.
 */
int
layout_ruby_measure(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit room,
	layout_unit *width)
{
	layout_unit content;
	int error;

	/* The text's width on one line. */
	error = layout_max_content(tree, box, &content);
	if (error != 0)
		return error;

	/* The margins, borders and paddings against the block's width, around it. */
	layout_box_model(box, room);
	*width = content + ruby_frame(box);

	/* Succeeded: the width is measured. */
	return 0;
}

/*
 * Lays an annotation out with a margin box of a width, over which it spreads its characters (ruby-align).
 */
int
layout_ruby_text(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit room,
	layout_unit width)
{
	struct css_style *own;
	struct css_length saved;
	layout_unit origin_x;
	layout_unit origin_y;
	int error;

	/* The box's own style, which the width is written into. */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;

	/* The content width the margin box's width leaves. */
	layout_box_model(box, room);
	width -= ruby_frame(box);
	if (width < 0)
		width = 0;

	/* A width under box-sizing: border-box holds the border and padding too. */
	if (own->box_sizing == CSS_BOX_SIZING_BORDER)
		width += box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];

	/* The width is given for this layout only, which leaves the origin of the block around it as it was. */
	saved = own->width;
	own->width.unit = CSS_UNIT_PX;
	own->width.value = layout_to_px(width);
	own->width.offset = 0.0f;
	origin_x = tree->origin_x;
	origin_y = tree->origin_y;

	/* Lays the block out with its characters spread over the width. */
	box->ruby_spread = 1;
	error = layout_block(tree, box, room);
	box->ruby_spread = 0;

	/* The style and the origin as they were. */
	tree->origin_x = origin_x;
	tree->origin_y = origin_y;
	own->width = saved;
	if (error != 0)
		return error;

	/* Succeeded: the annotation is laid out. */
	return 0;
}

/*
 * Gives the part of the room a ruby-align leaves each of the gaps between the characters of what is narrower.
 *
 * Gives 0 when it leaves them none.  space-around leaves half as much at
 * each end, but no more than edge (0: no limit).
 */
layout_unit
layout_ruby_share(
	int align,
	size_t gaps,
	layout_unit room,
	layout_unit edge)
{
	layout_unit share;

	/* Nothing to spread, or nowhere to put it. */
	if (gaps == 0 || room <= 0)
		return 0;

	/* space-around: one share between each pair and half a share at each end, up to the end's limit. */
	if (align == CSS_RUBY_ALIGN_SPACE_AROUND) {
		share = room / (layout_unit)(gaps + 1U);
		if (edge > 0 && share > edge * 2)
			share = (room - edge * 2) / (layout_unit)gaps;
		return share;
	}

	/* space-between: all of it between the characters. */
	if (align == CSS_RUBY_ALIGN_SPACE_BETWEEN)
		return room / (layout_unit)gaps;

	/* start and center give the characters none. */
	return 0;
}

/*
 * Measures how far a fragment's em boxes reach over and under its baseline.
 *
 * The faces its characters are drawn in are measured, its font's when it
 * has no text.  An atomic piece reaches as far as its margin box.
 */
int
layout_ruby_em(
	const struct layout_tree *tree,
	const struct layout_fragment *fragment,
	layout_unit *over,
	layout_unit *under)
{
	struct text_glyph glyph;
	uint32_t code_point;
	layout_unit up;
	layout_unit down;
	size_t offset;
	int face;
	int seen;
	int error;

	/* An atomic piece. */
	if (fragment->text == NULL && fragment->edge == 0) {
		*over = fragment->ascent;
		*under = fragment->descent;
		return 0;
	}

	/* Each face, once for a run of characters of the same one. */
	seen = 0;
	face = fragment->font.face;
	for (offset = 0; offset < fragment->length;) {
		/* The face the next character's glyph is in. */
		offset += wb_utf16_decode(fragment->text + offset, fragment->length - offset, &code_point);
		error = text_glyph(tree->text, &fragment->font, code_point, 0, &glyph);
		if (error != 0)
			return error;
		if (seen && glyph.face == face)
			continue;

		/* The face's em box widens what is reached. */
		face = glyph.face;
		error = ruby_face_em(tree, &fragment->font, face, &up, &down);
		if (error != 0)
			return error;
		if (!seen || up > *over)
			*over = up;
		if (!seen || down > *under)
			*under = down;
		seen = 1;
	}

	/* A piece with characters has been measured. */
	if (seen)
		return 0;

	/* One without any reaches as its font's face. */
	error = ruby_face_em(tree, &fragment->font, face, over, under);
	if (error != 0)
		return error;

	/* Succeeded: the piece is measured. */
	return 0;
}

/*
 * Measures how far the em boxes of fragments [first, end) of a line reach over and under its baseline.
 *
 * The edges are left out, a fragment's emphasis marks reach with it (those
 * of the style layout_emphasis_style gives with first_line_block), and its
 * vertical shift counts.  found says whether there was any fragment; when
 * there was none, both reaches are 0.
 */
int
layout_ruby_line_em(
	const struct layout_tree *tree,
	const struct layout_box *first_line_block,
	const struct layout_line *line,
	size_t first,
	size_t end,
	int *found,
	layout_unit *over,
	layout_unit *under)
{
	const struct layout_fragment *fragment;
	const struct css_style *style;
	layout_unit up;
	layout_unit down;
	layout_unit mark_up;
	layout_unit mark_down;
	size_t index;
	int error;

	/* Nothing is reached until a fragment is found. */
	*found = 0;
	*over = 0;
	*under = 0;

	/* Each fragment widens what is reached. */
	for (index = first; index < end; index++) {
		fragment = &line->fragments[index];
		if (fragment->edge != 0)
			continue;

		/* Its em boxes, moved by its shift from the baseline. */
		error = layout_ruby_em(tree, fragment, &up, &down);
		if (error != 0)
			return error;

		/* Its emphasis marks, past which an annotation or another line stands. */
		style = layout_emphasis_style(first_line_block, fragment->box);
		error = layout_emphasis_reach(tree, style, fragment, &mark_up, &mark_down);
		if (error != 0)
			return error;
		if (mark_up > up)
			up = mark_up;
		if (mark_down > down)
			down = mark_down;
		if (!*found || up - fragment->shift > *over)
			*over = up - fragment->shift;
		if (!*found || down + fragment->shift > *under)
			*under = down + fragment->shift;
		*found = 1;
	}

	/* Succeeded: the fragments are measured. */
	return 0;
}

/*
 * Measures how far a laid-out annotation reaches over and under its text's baseline.
 *
 * It is the em boxes of its text and the frame around them (the frame
 * alone for one without text).
 */
int
layout_ruby_text_extent(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit *over,
	layout_unit *under)
{
	int found;
	int error;

	/* The em boxes of its one line. */
	*over = 0;
	*under = 0;
	if (box->line_count != 0) {
		error = layout_ruby_line_em(tree, box, &box->lines[0], 0, box->lines[0].fragment_count, &found, over, under);
		if (error != 0)
			return error;
	}

	/* The margin, border and padding around them. */
	*over += box->margin[CSS_TOP] + box->border[CSS_TOP] + box->padding[CSS_TOP];
	*under += box->margin[CSS_BOTTOM] + box->border[CSS_BOTTOM] + box->padding[CSS_BOTTOM];

	/* Succeeded: the reach is measured. */
	return 0;
}

/*
 * Gives how far an annotation's text's baseline is below its border box's top.
 */
layout_unit
layout_ruby_baseline(
	const struct layout_box *box)
{
	layout_unit baseline;

	/* The frame above the text, then the line's own baseline. */
	baseline = box->border[CSS_TOP] + box->padding[CSS_TOP];
	if (box->line_count != 0)
		baseline += box->lines[0].y + box->lines[0].baseline;

	/* The baseline from the border box's top. */
	return baseline;
}

/*
 * Tells whether an annotation's text ends with white space that collapses.
 */
int
layout_ruby_ends_space(
	const struct layout_box *box)
{
	uint32_t last;

	/* The last box of it. */
	while (box->last_child != NULL)
		box = box->last_child;

	/* Only text with characters ends with white space. */
	if (box->kind != LAYOUT_TEXT || box->text_length == 0)
		return 0;

	/* Preserved white space does not collapse. */
	if (box->style->white_space == CSS_WHITE_SPACE_PRE ||
	    box->style->white_space == CSS_WHITE_SPACE_PRE_WRAP ||
	    box->style->white_space == CSS_WHITE_SPACE_BREAK_SPACES)
		return 0;

	/* It ends with a space, a tab or a line feed. */
	last = box->text[box->text_length - 1U];
	if (last == 0x20U || last == 0x09U || last == 0x0aU)
		return 1;

	/* Or with a form feed or a carriage return. */
	if (last == 0x0cU || last == 0x0dU)
		return 1;

	/* Something else ends it. */
	return 0;
}

/*
 * Gives the length of an annotation's text, in UTF-16 units.
 */
size_t
layout_ruby_length(
	const struct layout_box *box)
{
	const struct layout_box *child;
	size_t length;
	size_t inside;

	/* A text box is its own characters. */
	if (box->kind == LAYOUT_TEXT)
		return box->text_length;

	/* Any other box is what its children hold. */
	length = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		inside = layout_ruby_length(child);
		length += inside;
	}

	/* The length of everything inside. */
	return length;
}

/* The width of a box's margins, borders and paddings beside its content. */
static layout_unit
ruby_frame(
	const struct layout_box *box)
{
	layout_unit frame;

	/* The left side, then the right. */
	frame = box->margin[CSS_LEFT] + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	frame += box->padding[CSS_RIGHT] + box->border[CSS_RIGHT] + box->margin[CSS_RIGHT];

	/* The width of the frame. */
	return frame;
}

/* Measures how far the em box of a face at a font's size reaches over and under the baseline: to no more than its ascent and descent. */
static int
ruby_face_em(
	const struct layout_tree *tree,
	const struct text_font *font,
	int face,
	layout_unit *over,
	layout_unit *under)
{
	struct text_metrics metrics;
	struct text_font of;
	layout_unit top;
	layout_unit size;
	int upright;
	int error;

	/* The metrics of the face at the font's size. */
	of = *font;
	of.face = face;
	error = text_font_metrics(tree->text, &of, &metrics);
	if (error != 0)
		return error;

	/* Where the em box's top is above the baseline. */
	upright = text_upright_top(tree->text, &of, face);
	top = (layout_unit)upright;
	size = layout_from_px(text_face_size(tree->text, face, font));

	/* The em box, to whole pixels outwards. */
	*over = (top + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT;
	*under = (size - top + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT;

	/* No further than the face's ascent and descent. */
	if (*over > (layout_unit)metrics.ascent * LAYOUT_UNIT)
		*over = (layout_unit)metrics.ascent * LAYOUT_UNIT;
	if (*under > (layout_unit)metrics.descent * LAYOUT_UNIT)
		*under = (layout_unit)metrics.descent * LAYOUT_UNIT;

	/* Succeeded: the em box is measured. */
	return 0;
}
