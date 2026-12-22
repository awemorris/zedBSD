/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The boxes of form controls (ws074-p032): an <input> or a <textarea> is a
 * replaced box whose natural size comes from its font and its attributes,
 * as Chromium sizes them -- a text field is size characters wide and one
 * line tall, a button is as wide as its label, a checkbox is 13 pixels
 * square, a textarea is cols characters by rows lines.  The text a field
 * or a button shows sits on a baseline inside its content box, which is
 * the baseline the control stands on in its line.
 */

#include "layout/layout.h"

#include <errno.h>
#include <stdlib.h>

/* The side of a checkbox or a radio button, in pixels. */
#define CONTROL_CHECK_SIZE	13

/* A text field's width in characters when its size attribute gives none. */
#define CONTROL_SIZE_DEFAULT	20

/* A textarea's columns and rows when its attributes give none. */
#define CONTROL_COLS_DEFAULT	20
#define CONTROL_ROWS_DEFAULT	2

/* The room a textarea keeps for its scroll bar, in pixels, as in Chromium. */
#define CONTROL_SCROLLBAR	15

/* The room after a list box's rows, and the weight of an optgroup's label. */
#define CONTROL_LIST_END	2
#define CONTROL_LIST_BOLD	700

/*
 * The room a themed select keeps inside its content box, in pixels at its
 * zoom: before its label, and after it for a pixel and its arrow, as in
 * Chromium's theme.
 */
#define CONTROL_SELECT_START	4
#define CONTROL_SELECT_END	16

/* How a control's line is measured: by its line-height, as a normal line, or one font height (ascent and descent). */
#define CONTROL_LINE_STYLE	0
#define CONTROL_LINE_NORMAL	1
#define CONTROL_LINE_FONT	2

/* The character whose advance stands for a character's width: the digit zero, as UTF-16. */
static const uint16_t control_zero[1] = { 0x30U };

static long control_number(const struct dom_element *element, const char *name, long fallback);
static int control_line(struct text_system *text, const struct css_style *style, int kind, layout_unit *line, layout_unit *ascent);
static layout_unit control_select_padding(const struct css_style *style);
static int control_widest_row(struct layout_tree *tree, const struct layout_box *box, struct dom_element *select, layout_unit *widest);
static int control_widest_option(struct layout_tree *tree, struct dom_element *select, const struct text_font *font, int kind, layout_unit *widest);

/*
 * Measures a form control's box: its natural width and height and the
 * baseline of its text from its content box's top.  A box that is not a
 * control is left as it is.
 */
int
layout_control_measure(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct dom_element *element;
	struct text_font font;
	struct wb_units label;
	struct layout_shown shown;
	layout_unit line;
	layout_unit ascent;
	layout_unit average;
	layout_unit extra;
	layout_unit width;
	layout_unit start;
	layout_unit end;
	long count;
	long rows;
	int average_pixels;
	int maximum_pixels;
	int error;

	/* Only an element's box can be a control. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)box->node;
	box->control = dom_control_kind(element);
	if (box->control == DOM_CONTROL_NONE || box->control == DOM_CONTROL_HIDDEN) {
		box->control = DOM_CONTROL_NONE;
		return 0;
	}

	/* A checkbox or a radio button is a small square that stands on the baseline. */
	if (box->control == DOM_CONTROL_CHECKBOX || box->control == DOM_CONTROL_RADIO) {
		box->natural_width = layout_from_px((float)CONTROL_CHECK_SIZE * box->style->zoom_eff);
		box->natural_height = layout_from_px((float)CONTROL_CHECK_SIZE * box->style->zoom_eff);
		box->has_baseline = 0;
		return 0;
	}

	/* The text's font, its line and where its baseline is in the line. */
	layout_font_of(tree, box->style, &font);
	error = layout_control_text_line(tree->text, box, &line, &ascent);
	if (error != 0)
		return error;

	/*
	 * A character's width, as Chromium takes it: the font's average width,
	 * with the room of its widest character past that added once to a field
	 * (not to a textarea); without those measures, the advance of the digit
	 * zero.
	 */
	extra = 0;
	error = text_font_char_widths(tree->text, &font, &average_pixels, &maximum_pixels);
	if (error == 0) {
		average = (layout_unit)average_pixels * LAYOUT_UNIT;
		extra = (layout_unit)(maximum_pixels - average_pixels) * LAYOUT_UNIT;
	} else {
		error = layout_units_width(tree->text, &font, control_zero, 1, &average);
		if (error != 0)
			return error;
	}

	/* A button is as wide as its label and one line tall. */
	if (box->control == DOM_CONTROL_BUTTON ||
	    box->control == DOM_CONTROL_SUBMIT ||
	    box->control == DOM_CONTROL_RESET) {
		wb_units_init(&label);
		layout_shown_init(&shown);
		error = dom_control_label(element, &label);
		if (error == 0)
			error = layout_shown_transform(box->style->text_transform, label.data, label.length, &shown);
		if (error == 0)
			error = layout_units_width(tree->text, &font, shown.text.data, shown.text.length, &width);
		layout_shown_release(&shown);
		wb_units_release(&label);
		if (error != 0)
			return error;
		box->natural_width = width;
		box->natural_height = line;
		box->control_baseline = ascent;
		box->has_baseline = 1;
		return 0;
	}

	/* A select is as wide as its widest option (in whole pixels) and the room around it, and one line tall. */
	if (box->control == DOM_CONTROL_SELECT) {
		/* A list box is as wide as its widest row, the room after it and its scroll bar, and as tall as its rows. */
		rows = dom_select_list_rows(element);
		if (rows > 0) {
			error = control_widest_row(tree, box, element, &width);
			if (error == 0)
				error = layout_control_list_row(tree->text, box->style, &extra);
			if (error != 0)
				return error;
			box->natural_width = width + layout_from_px((float)(CONTROL_LIST_END + CONTROL_SCROLLBAR) * box->style->zoom_eff);
			box->natural_height = (layout_unit)rows * extra;
			box->has_baseline = 0;
			return 0;
		}
		error = control_widest_option(tree, element, &font, box->style->text_transform, &width);
		if (error != 0)
			return error;
		layout_control_select_inset(box->style, &start, &end);
		box->natural_width = (width + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT + start + end;
		box->natural_height = line + 2 * control_select_padding(box->style);
		box->control_baseline = ascent + control_select_padding(box->style);
		box->has_baseline = 1;
		return 0;
	}

	/* A textarea is cols characters (and its scroll bar) by rows lines; its first line's baseline. */
	if (box->control == DOM_CONTROL_TEXTAREA) {
		count = control_number(element, "cols", CONTROL_COLS_DEFAULT);
		rows = control_number(element, "rows", CONTROL_ROWS_DEFAULT);
		box->natural_width = (layout_unit)count * average + CONTROL_SCROLLBAR * LAYOUT_UNIT;
		box->natural_height = (layout_unit)rows * line;
		box->control_baseline = ascent;
		box->has_baseline = 1;
		return 0;
	}

	/* A text field is size characters wide and one line tall. */
	count = control_number(element, "size", CONTROL_SIZE_DEFAULT);
	box->natural_width = (layout_unit)count * average + extra;
	box->natural_height = line;
	box->control_baseline = ascent;
	box->has_baseline = 1;

	/* Succeeded: the control's box is measured. */
	return 0;
}

/*
 * Measures the line a control's text is set in under its style's
 * line-height: its height, and how far down it the baseline is (half the
 * leading, then the ascent).
 */
int
layout_control_line(
	struct text_system *text,
	const struct css_style *style,
	layout_unit *line,
	layout_unit *ascent)
{
	return control_line(text, style, CONTROL_LINE_STYLE, line, ascent);
}

/*
 * Measures a row of a list box: the larger of a normal line and 1.2 times
 * the font size, and a pixel below it, as Chromium lays its options out.
 */
int
layout_control_list_row(
	struct text_system *text,
	const struct css_style *style,
	layout_unit *row)
{
	layout_unit line;
	layout_unit ascent;
	layout_unit least;
	int error;

	error = control_line(text, style, CONTROL_LINE_NORMAL, &line, &ascent);
	if (error != 0)
		return error;
	least = layout_from_px(1.2f * style->font_size);
	if (line < least)
		line = least;
	*row = line + layout_from_px(style->zoom_eff);
	return 0;
}

/*
 * Measures the line a control's own text is set in, as layout_control_line
 * does, except that a text field whose height is given sets its text in a
 * normal line (Chromium's inner editor drops the line-height there, and
 * the line is centered in the content box).
 */
int
layout_control_text_line(
	struct text_system *text,
	const struct layout_box *box,
	layout_unit *line,
	layout_unit *ascent)
{
	int kind;

	/* A text field with a height of its own. */
	kind = CONTROL_LINE_STYLE;
	if ((box->control == DOM_CONTROL_TEXT || box->control == DOM_CONTROL_PASSWORD) &&
	    box->style->height.unit != CSS_UNIT_AUTO)
		kind = CONTROL_LINE_NORMAL;

	/*
	 * A select's line is one font height: a themed select drops its
	 * line-height, and a normal line-height is the font's height without
	 * its line gap.
	 */
	if (box->control == DOM_CONTROL_SELECT &&
	    (box->style->appearance != CSS_APPEARANCE_NONE || box->style->line_height.unit == CSS_UNIT_NORMAL))
		kind = CONTROL_LINE_FONT;
	return control_line(text, box->style, kind, line, ascent);
}

/*
 * Finds the room a themed select keeps above and below its line inside its
 * content box: one pixel at its zoom, cut to whole pixels as Chromium's
 * theme cuts it; none for a select drawn without the theme.
 */
static layout_unit
control_select_padding(
	const struct css_style *style)
{
	if (style->appearance == CSS_APPEARANCE_NONE)
		return 0;
	return (layout_unit)(int)style->zoom_eff * LAYOUT_UNIT;
}

/*
 * Finds the room a select keeps inside its content box before its label
 * and after it (for its arrow), cut to whole pixels at its zoom as
 * Chromium's theme cuts them; none for a select drawn without the theme.
 */
void
layout_control_select_inset(
	const struct css_style *style,
	layout_unit *start,
	layout_unit *end)
{
	if (style->appearance == CSS_APPEARANCE_NONE) {
		*start = 0;
		*end = 0;
		return;
	}
	*start = (layout_unit)(int)(CONTROL_SELECT_START * style->zoom_eff) * LAYOUT_UNIT;
	*end = (layout_unit)(int)(CONTROL_SELECT_END * style->zoom_eff) * LAYOUT_UNIT;
}

/* Measures a control's line under its style's line-height, as a normal line, or as one font height, as kind says. */
static int
control_line(
	struct text_system *text,
	const struct css_style *style,
	int kind,
	layout_unit *line,
	layout_unit *ascent)
{
	struct text_font font;
	struct text_metrics metrics;
	layout_unit height;
	layout_unit content;
	int monospace;
	int error;

	/* The style's font. */
	monospace = 0;
	if (style->generic_family == CSS_FAMILY_MONOSPACE)
		monospace = 1;
	text_select_font(text, monospace, style->font_size, style->font_weight, &font);
	layout_font_language(style, &font);

	/* Its measures. */
	error = text_font_metrics(text, &font, &metrics);
	if (error != 0)
		return error;

	/* The line: normal, a multiple of the font size, or a length. */
	content = (layout_unit)(metrics.ascent + metrics.descent) * LAYOUT_UNIT;
	height = (layout_unit)metrics.line_height * LAYOUT_UNIT;
	if (kind == CONTROL_LINE_FONT)
		height = content;
	if (kind == CONTROL_LINE_STYLE && style->line_height.unit == CSS_UNIT_NUMBER)
		height = layout_from_px(style->line_height.value * style->font_size);
	if (kind == CONTROL_LINE_STYLE && style->line_height.unit == CSS_UNIT_PX)
		height = layout_from_px(style->line_height.value);

	/* Half the leading (to whole pixels) above the ascent. */
	*line = height;
	*ascent = (layout_unit)metrics.ascent * LAYOUT_UNIT + layout_leading_above(height - content);

	/* Succeeded: the line is measured. */
	return 0;
}

/*
 * Measures the advance of a run of UTF-16 text in a font, in layout units.
 */
int
layout_units_width(
	struct text_system *text,
	const struct text_font *font,
	const uint16_t *units,
	size_t length,
	layout_unit *width)
{
	struct text_glyph glyph;
	uint32_t code_point;
	size_t position;
	size_t used;
	int error;

	/* Each character's advance, added up. */
	*width = 0;
	position = 0;
	while (position < length) {
		used = wb_utf16_decode(units + position, length - position, &code_point);
		position += used;
		error = text_glyph(text, font, code_point, 0, &glyph);
		if (error != 0)
			return error;
		*width += (layout_unit)glyph.advance_units;
	}

	/* Succeeded: the run's width. */
	return 0;
}

/*
 * Measures the widest row of a list box: each option's label after the
 * room before it, an option in an optgroup after more, and an optgroup's
 * label in a bold font.
 */
static int
control_widest_row(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct dom_element *select,
	layout_unit *widest)
{
	const struct css_style *style;
	struct text_font plain;
	struct text_font bold;
	struct dom_node *row;
	struct wb_units label;
	struct layout_shown shown;
	layout_unit width;
	layout_unit indent;
	int monospace;
	int nested;
	int error;

	/* The rows' fonts: the select's own, and a bold one for an optgroup's label. */
	style = box->style;
	monospace = 0;
	if (style->generic_family == CSS_FAMILY_MONOSPACE)
		monospace = 1;
	text_select_font(tree->text, monospace, style->font_size, style->font_weight, &plain);
	layout_font_language(style, &plain);
	text_select_font(tree->text, monospace, style->font_size, CONTROL_LIST_BOLD, &bold);
	layout_font_language(style, &bold);

	/* Each row's label and the room before it, measured. */
	*widest = 0;
	error = 0;
	wb_units_init(&label);
	layout_shown_init(&shown);
	for (row = dom_select_row_next(&select->node, NULL, &nested); row != NULL && error == 0;
	    row = dom_select_row_next(&select->node, row, &nested)) {
		if (dom_element_is(row, DOM_NS_HTML, DOM_TAG_OPTION))
			error = dom_option_text((struct dom_element *)row, &label);
		else
			error = dom_optgroup_label((struct dom_element *)row, &label);
		if (error == 0)
			error = layout_shown_transform(style->text_transform, label.data, label.length, &shown);
		if (error == 0) {
			error = layout_units_width(tree->text, dom_element_is(row, DOM_NS_HTML, DOM_TAG_OPTION) ? &plain : &bold,
			    shown.text.data, shown.text.length, &width);
		}
		if (error != 0)
			break;
		indent = layout_from_px((float)(nested ? LAYOUT_LIST_NESTED : LAYOUT_LIST_START) * style->zoom_eff);
		if (width + indent > *widest)
			*widest = width + indent;
	}

	/* The label is no longer needed. */
	layout_shown_release(&shown);
	wb_units_release(&label);
	return error;
}

/* Measures the widest option label of a select (through its optgroups). */
static int
control_widest_option(
	struct layout_tree *tree,
	struct dom_element *select,
	const struct text_font *font,
	int kind,
	layout_unit *widest)
{
	struct dom_node *node;
	struct wb_units label;
	struct layout_shown shown;
	layout_unit width;
	int is_option;
	int error;

	/* Each option's label, measured. */
	*widest = 0;
	error = 0;
	wb_units_init(&label);
	layout_shown_init(&shown);
	node = select->node.first_child;
	while (node != NULL && error == 0) {
		is_option = dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTION);
		if (is_option) {
			/* The label's width widens the select. */
			error = dom_option_text((struct dom_element *)node, &label);
			if (error == 0)
				error = layout_shown_transform(kind, label.data, label.length, &shown);
			if (error == 0)
				error = layout_units_width(tree->text, font, shown.text.data, shown.text.length, &width);
			if (error == 0 && width > *widest)
				*widest = width;
		}

		/* The next node in the select: a child, else a sibling of the node or of an ancestor. */
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != NULL && node != &select->node && node->next == NULL)
			node = node->parent;
		if (node == NULL || node == &select->node)
			break;
		node = node->next;
	}

	/* The label is no longer needed. */
	layout_shown_release(&shown);
	wb_units_release(&label);
	if (error != 0)
		return error;

	/* Succeeded: the widest label. */
	return 0;
}

/*
 * Reads a positive whole number from an attribute (size, cols, rows), or
 * the fallback when the attribute is missing, not a number, or not above
 * zero.
 */
static long
control_number(
	const struct dom_element *element,
	const char *name,
	long fallback)
{
	struct vm_string *value;
	size_t index;
	uint16_t unit;
	long number;
	int digits;
	int space;

	/* The attribute. */
	value = dom_attribute_ascii(element, name);
	if (value == NULL)
		return fallback;

	/* Spaces before the digits are skipped. */
	index = 0;
	while (index < value->length) {
		unit = vm_string_at(value, index);
		space = 0;

		/* The HTML Standard's ASCII whitespace. */
		switch (unit) {
		case ' ':
		case '\t':
		case '\n':
		case '\r':
		case '\f':
			space = 1;
			break;
		default:
			break;
		}

		/* The first character that is not a space starts the number. */
		if (!space)
			break;
		index++;
	}

	/* The digits, up to a size no page needs. */
	number = 0;
	digits = 0;
	while (index < value->length) {
		unit = vm_string_at(value, index);
		if (unit < '0' || unit > '9')
			break;
		if (number < 100000L)
			number = number * 10 + (long)(unit - '0');
		digits++;
		index++;
	}

	/* No digits, or zero, is the fallback. */
	if (digits == 0 || number <= 0)
		return fallback;

	/* Succeeded: the number. */
	return number;
}

/*
 * Starts a walk over the lines of a textarea's text in a room as wide as
 * its content box, under its style's white-space, overflow-wrap and
 * word-break.
 */
void
layout_text_lines_begin(
	struct layout_text_lines *lines,
	struct text_system *text,
	const struct css_style *style,
	layout_unit room,
	const uint16_t *units,
	size_t length)
{
	int monospace;

	/* The face the text is drawn in. */
	monospace = 0;
	if (style->generic_family == CSS_FAMILY_MONOSPACE)
		monospace = 1;
	text_select_font(text, monospace, style->font_size, style->font_weight, &lines->font);
	layout_font_language(style, &lines->font);

	/* The text, the room, and how its lines may wrap. */
	lines->text = text;
	lines->units = units;
	lines->length = length;
	lines->room = room;
	lines->wrap = style->white_space != CSS_WHITE_SPACE_PRE && style->white_space != CSS_WHITE_SPACE_NOWRAP;
	lines->break_all = style->word_break == CSS_WORD_BREAK_BREAK_ALL;
	lines->anywhere = lines->break_all || style->word_break == CSS_WORD_BREAK_BREAK_WORD ||
	    style->overflow_wrap != CSS_OVERFLOW_WRAP_NORMAL;
	lines->next = 0;
	lines->done = 0;
}

/*
 * Finds the next line of the walk; found is 0 past the last (the text
 * always has one line, an empty one when it is empty, and one more after
 * a line feed at its end).
 */
int
layout_text_lines_next(
	struct layout_text_lines *lines,
	struct layout_text_line *line,
	int *found)
{
	struct text_glyph glyph;
	struct text_cluster cluster;
	uint32_t code_point;
	uint32_t previous;
	layout_unit pen;
	size_t start;
	size_t hard;
	size_t index;
	size_t used;
	size_t wrap_at;
	int joined;
	int space;
	int over;
	int error;

	/* Past the last line. */
	*found = 0;
	if (lines->done)
		return 0;

	/* The line runs at most to the next line feed. */
	start = lines->next;
	hard = start;
	while (hard < lines->length && lines->units[hard] != 0x0aU)
		hard++;
	line->start = start;
	line->end = hard;
	line->soft = 0;

	/* Where a line that wraps breaks: before the word that passes the room, or inside one that cannot fit. */
	if (lines->wrap) {
		pen = 0;
		wrap_at = start;
		over = 0;
		previous = 0;
		cluster.property = 0;
		cluster.flags = 0;
		index = start;
		while (index < hard) {
			used = wb_utf16_decode(lines->units + index, hard - index, &code_point);
			joined = text_cluster_add(&cluster, code_point);
			space = text_is_space(code_point);

			/* A break before this character (spaces stay on the line before it, a mark with its base). */
			if (index > start && !space && !joined &&
			    (lines->break_all || text_break_between(previous, code_point))) {
				if (over) {
					line->end = index;
					line->soft = 1;
					break;
				}
				wrap_at = index;
			}

			/* A character other than a space that passes the room wraps the line. */
			error = text_glyph(lines->text, &lines->font, code_point, 0, &glyph);
			if (error != 0)
				return error;
			if (index > start && !space && !joined && pen + (layout_unit)glyph.advance_units > lines->room) {
				if (wrap_at > start) {
					line->end = wrap_at;
					line->soft = 1;
					break;
				}
				if (lines->anywhere) {
					line->end = index;
					line->soft = 1;
					break;
				}
				over = 1;
			}
			pen += (layout_unit)glyph.advance_units;
			previous = code_point;
			index += used;
		}
	}

	/* The next line starts at the wrap, after the line feed, or nowhere. */
	if (line->soft)
		lines->next = line->end;
	else if (hard < lines->length)
		lines->next = hard + 1U;
	else
		lines->done = 1;
	*found = 1;
	return 0;
}
