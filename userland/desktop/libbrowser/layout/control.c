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

/* A slider's length along its inline axis and its thickness, in pixels, as in Chromium. */
#define CONTROL_RANGE_LENGTH	129
#define CONTROL_RANGE_THICKNESS	16

/* The room a textarea keeps for its scroll bar, in pixels, as in Chromium. */
#define CONTROL_SCROLLBAR	15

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

/* How many rows on a walk over a list box's live options looks for an option's row (layout_list_row_match). */
#define LIST_MATCH_AHEAD	64

/* The character whose advance stands for a character's width: the digit zero, as UTF-16. */
static const uint16_t control_zero[1] = { 0x30U };

/* Where the rows of a list box are being laid out: the cursor and the last margin, and the optgroup open. */
struct list_state {
	struct layout_list_rows *rows;
	layout_unit cursor;
	layout_unit margin;
	size_t group;
	int open;
	layout_unit group_cursor;
	layout_unit group_margin;
	layout_unit group_padding_end;
	layout_unit group_margin_end;
};

static long control_number(const struct dom_element *element, const char *name, long fallback);
static int control_line(struct text_system *text, const struct css_style *style, int kind, layout_unit *line, layout_unit *ascent);
static layout_unit control_select_padding(const struct css_style *style);
static layout_unit list_length(const struct css_length *length);
static layout_unit list_collapse(layout_unit above, layout_unit below);
static int list_label_width(struct layout_tree *tree, const struct css_style *select_style, const struct text_font *select_font, const struct layout_list_row *row, struct dom_node *node, int kind, layout_unit *width);
static void list_group_close(struct list_state *state);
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

	/* A slider lies along its own inline axis: across, or down in a vertical writing mode. */
	if (box->control == DOM_CONTROL_RANGE) {
		box->natural_width = layout_from_px((float)CONTROL_RANGE_LENGTH * box->style->zoom_eff);
		box->natural_height = layout_from_px((float)CONTROL_RANGE_THICKNESS * box->style->zoom_eff);
		if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
			width = box->natural_width;
			box->natural_width = box->natural_height;
			box->natural_height = width;
		}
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
		/* A list box is as wide as its widest row and its scroll bar, and as tall as its rows. */
		rows = dom_select_list_rows(element);
		if (rows > 0 && box->list_rows != NULL) {
			box->natural_width = box->list_rows->widest + layout_from_px((float)CONTROL_SCROLLBAR * box->style->zoom_eff);
			box->natural_height = (layout_unit)rows * box->list_rows->item;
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

/*
 * Tells whether a slider's value grows from its right or from its bottom:
 * where its inline axis starts.  Its painting and the place of a press on
 * it read the same.
 */
int
layout_range_reversed(
	const struct css_style *style)
{
	int reversed;

	/* A right to left direction starts at the other end. */
	reversed = 0;
	if (style->direction == CSS_DIRECTION_RTL)
		reversed = 1;

	/* So does a line that runs up (sideways-lr), which a right to left direction turns back. */
	if (style->writing_mode != CSS_WRITING_HORIZONTAL_TB && style->writing_sideways == 1)
		reversed = !reversed;

	/* Reports which end the value grows from. */
	return reversed;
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

/* The room of a pixel length; a percentage or an unset length is 0 (a row's frame does not follow its select's width). */
static layout_unit
list_length(
	const struct css_length *length)
{
	if (length->unit == CSS_UNIT_PX)
		return layout_from_px(length->value);
	return 0;
}

/* Joins two vertical margins that meet: both not negative the larger, both negative the smaller, else their sum. */
static layout_unit
list_collapse(
	layout_unit above,
	layout_unit below)
{
	if (above >= 0 && below >= 0)
		return above > below ? above : below;
	if (above < 0 && below < 0)
		return above < below ? above : below;
	return above + below;
}

/* Closes the open optgroup: it is as tall as its label, padding and options, and its margin below goes on. */
static void
list_group_close(
	struct list_state *state)
{
	struct layout_list_row *row;

	if (!state->open)
		return;
	row = &state->rows->row[state->group];
	row->height = state->group_cursor + state->group_margin + state->group_padding_end - row->y;
	state->cursor = row->y + row->height;
	state->margin = state->group_margin_end;
	state->open = 0;
}

/* Measures a row's label (an option's label or text, or an optgroup's label) in the font of its row, after its style's text-transform. */
static int
list_label_width(
	struct layout_tree *tree,
	const struct css_style *select_style,
	const struct text_font *select_font,
	const struct layout_list_row *row,
	struct dom_node *node,
	int kind,
	layout_unit *width)
{
	struct text_font font;
	struct wb_units label;
	struct layout_shown shown;
	int error;

	layout_list_row_font(tree->text, select_style, select_font, row, &font);
	wb_units_init(&label);
	layout_shown_init(&shown);
	if (row->group)
		error = dom_optgroup_label((struct dom_element *)node, &label);
	else
		error = dom_option_text((struct dom_element *)node, &label);
	if (error == 0)
		error = layout_shown_transform(kind, label.data, label.length, &shown);
	if (error == 0)
		error = layout_units_width(tree->text, &font, shown.text.data, shown.text.length, width);
	layout_shown_release(&shown);
	wb_units_release(&label);
	return error;
}

/*
 * Lays out the rows of a list box from the styles of its options and optgroups: each row's border box (its
 * margins, paddings, height, min-height and max-height, an option's margins joined with its neighbours'), where
 * its label is set, and the box's width and row height.  A row display: none has none.  The rows are kept in the
 * select's box; the previous tree's are taken instead when they would come out the same (layout_reuse_list_rows).
 */
int
layout_list_rows_build(
	struct layout_tree *tree,
	struct css_engine *css,
	struct dom_element *select,
	const struct css_style *style,
	struct layout_box *box)
{
	struct list_state state;
	struct layout_list_rows *rows;
	struct layout_list_row *row;
	struct css_style *group_style;
	struct css_style *own;
	struct text_font select_font;
	struct dom_node *node;
	struct dom_node *hidden;
	const struct css_style *parent;
	layout_unit padding[4];
	layout_unit margin[4];
	layout_unit group_padding[4];
	layout_unit group_margin[4];
	layout_unit group_x;
	layout_unit group_inset;
	layout_unit unit;
	layout_unit height;
	layout_unit line;
	layout_unit ascent;
	layout_unit bound;
	layout_unit y;
	layout_unit width;
	layout_unit item;
	const struct layout_list_rows *kept;
	struct layout_list_rows *copy;
	size_t bytes;
	long count;
	int nested;
	int side;
	int error;

	/*
	 * The rows the previous tree made, when they would come out the same: kept where this tree takes the previous one's
	 * memory (it took a box of it), copied into this tree's otherwise.
	 */
	kept = layout_reuse_list_rows(tree, css, select, style);
	if (kept != NULL) {
		if (tree->reuse_boxes == 0) {
			bytes = sizeof(*kept) + kept->count * sizeof(kept->row[0]);
			copy = wb_arena_alloc(&tree->arena, bytes);
			if (copy == NULL)
				return ENOMEM;
			memcpy(copy, kept, bytes);
			kept = copy;
		}
		box->list_rows = kept;
		return 0;
	}

	/* The rows' room: one for each option and optgroup at most. */
	count = dom_select_row_count(&select->node);
	rows = wb_arena_zalloc(&tree->arena, sizeof(*rows) + (size_t)count * sizeof(rows->row[0]));
	if (rows == NULL)
		return ENOMEM;
	group_style = malloc(sizeof(*group_style));
	own = malloc(sizeof(*own));
	if (group_style == NULL || own == NULL) {
		free(group_style);
		free(own);
		return ENOMEM;
	}
	layout_font_of(tree, style, &select_font);
	unit = layout_from_px(style->zoom_eff);
	rows->faces = text_select_serial(tree->text);
	memset(&state, 0, sizeof(state));
	state.rows = rows;
	memset(group_padding, 0, sizeof(group_padding));
	memset(group_margin, 0, sizeof(group_margin));
	group_x = 0;
	group_inset = 0;
	hidden = NULL;
	item = 0;
	error = 0;

	/* Each option and optgroup in order. */
	for (node = dom_select_row_next(&select->node, NULL, &nested); node != NULL && error == 0;
	    node = dom_select_row_next(&select->node, node, &nested)) {
		if (nested && node->parent == hidden)
			continue;
		if (!nested)
			list_group_close(&state);

		/* An optgroup: its label's row, and its options inside its padding. */
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTGROUP)) {
			error = css_engine_compute(css, (struct dom_element *)node, style, group_style);
			if (error != 0)
				break;
			if (group_style->display == CSS_DISPLAY_NONE) {
				hidden = node;
				continue;
			}
			for (side = 0; side < 4; side++) {
				group_padding[side] = list_length(&group_style->padding[side]);
				group_margin[side] = list_length(&group_style->margin[side]);
			}
			error = layout_control_list_row(tree->text, group_style, &height);
			if (error != 0)
				break;
			row = &rows->row[rows->count++];
			row->node = node;
			row->group = 1;
			row->font_size = group_style->font_size;
			row->font_weight = (int)group_style->font_weight;
			row->x = group_margin[CSS_LEFT];
			row->inset = group_margin[CSS_RIGHT];
			row->y = state.cursor + list_collapse(state.margin, group_margin[CSS_TOP]);
			row->text_x = group_padding[CSS_LEFT] + layout_from_px((float)LAYOUT_LIST_START * style->zoom_eff);
			row->text_y = group_padding[CSS_TOP];
			row->line = height - unit;
			for (side = 0; side < 4; side++)
				row->padding[side] = group_padding[side];
			if (height > item)
				item = height;
			error = list_label_width(tree, style, &select_font, row, node, style->text_transform, &width);
			if (error != 0)
				break;
			width += row->x + group_padding[CSS_LEFT] + layout_from_px(4.0f * style->zoom_eff) +
			    group_padding[CSS_RIGHT] + row->inset;
			if (width > rows->widest)
				rows->widest = width;
			state.open = 1;
			state.group = rows->count - 1;
			state.group_cursor = row->y + group_padding[CSS_TOP] + height;
			state.group_margin = 0;
			state.group_padding_end = group_padding[CSS_BOTTOM];
			state.group_margin_end = group_margin[CSS_BOTTOM];
			group_x = row->x + group_padding[CSS_LEFT];
			group_inset = row->inset + group_padding[CSS_RIGHT];
			hidden = NULL;
			continue;
		}

		/* An option: its style under its optgroup's or the select's. */
		parent = nested ? group_style : style;
		error = css_engine_compute(css, (struct dom_element *)node, parent, own);
		if (error != 0)
			break;
		if (own->display == CSS_DISPLAY_NONE)
			continue;
		for (side = 0; side < 4; side++) {
			padding[side] = list_length(&own->padding[side]);
			margin[side] = list_length(&own->margin[side]);
		}

		/* Its content's height: a normal line (the line-height is not used), or the height given, held within the maximum and minimum. */
		error = control_line(tree->text, own, CONTROL_LINE_NORMAL, &line, &ascent);
		if (error != 0)
			break;
		height = line;
		if (own->height.unit == CSS_UNIT_PX) {
			height = list_length(&own->height);
			if (own->box_sizing == CSS_BOX_SIZING_BORDER)
				height -= padding[CSS_TOP] + padding[CSS_BOTTOM];
		}
		if (own->max_height.unit == CSS_UNIT_PX) {
			bound = list_length(&own->max_height);
			if (own->box_sizing == CSS_BOX_SIZING_BORDER)
				bound -= padding[CSS_TOP] + padding[CSS_BOTTOM];
			if (height > bound)
				height = bound;
		}
		if (own->min_height.unit == CSS_UNIT_PX) {
			bound = list_length(&own->min_height);
			if (own->box_sizing == CSS_BOX_SIZING_BORDER)
				bound -= padding[CSS_TOP] + padding[CSS_BOTTOM];
			if (height < bound)
				height = bound;
		}
		if (height < 0)
			height = 0;

		/* Its place: below the margin it joins with the one above it. */
		row = &rows->row[rows->count++];
		row->node = node;
		row->group = 0;
		row->font_size = own->font_size;
		row->font_weight = (int)own->font_weight;
		row->height = height + padding[CSS_TOP] + padding[CSS_BOTTOM];
		for (side = 0; side < 4; side++)
			row->padding[side] = padding[side];
		row->x = margin[CSS_LEFT];
		row->inset = margin[CSS_RIGHT];
		if (nested) {
			row->x += group_x;
			row->inset += group_inset;
		}
		row->text_x = padding[CSS_LEFT];
		row->text_y = padding[CSS_TOP];
		row->line = line;
		if (nested) {
			y = state.group_cursor + list_collapse(state.group_margin, margin[CSS_TOP]);
			state.group_cursor = y + row->height;
			state.group_margin = margin[CSS_BOTTOM];
		} else {
			y = state.cursor + list_collapse(state.margin, margin[CSS_TOP]);
			state.cursor = y + row->height;
			state.margin = margin[CSS_BOTTOM];
		}
		row->y = y;
		if (row->height > item)
			item = row->height;
		error = list_label_width(tree, style, &select_font, row, node, style->text_transform, &width);
		if (error != 0)
			break;
		width += row->x + padding[CSS_LEFT] + padding[CSS_RIGHT] + row->inset;
		if (width > rows->widest)
			rows->widest = width;
	}
	list_group_close(&state);
	free(group_style);
	free(own);
	if (error != 0)
		return error;

	/* The rows' extent, and the row's height: an empty list box's is a normal row less its pixel. */
	rows->total = state.cursor + state.margin;
	rows->item = item;
	if (rows->count == 0) {
		error = layout_control_list_row(tree->text, style, &height);
		if (error != 0)
			return error;
		rows->item = height - unit;
	}
	box->list_rows = rows;
	return 0;
}

/* Finds the row a node (an option or an optgroup) is in a list box's rows; NULL when it has none. */
const struct layout_list_row *
layout_list_row_find(
	const struct layout_list_rows *rows,
	const struct dom_node *node)
{
	size_t index;

	if (rows == NULL)
		return NULL;
	for (index = 0; index < rows->count; index++) {
		if (rows->row[index].node == node)
			return &rows->row[index];
	}
	return NULL;
}

/*
 * Takes the node's row at or after the cursor and moves the cursor past it (a walk over the live options in order
 * passes by the rows that were left out).  The rows of nodes removed since the rows were made are passed by too: the
 * node's row is looked for a few rows on, so that a walk does not stop at them.
 */
const struct layout_list_row *
layout_list_row_match(
	const struct layout_list_rows *rows,
	const struct dom_node *node,
	size_t *cursor)
{
	size_t index;
	size_t end;

	if (rows == NULL || *cursor >= rows->count)
		return NULL;
	end = rows->count;
	if (end - *cursor > LIST_MATCH_AHEAD)
		end = *cursor + LIST_MATCH_AHEAD;
	for (index = *cursor; index < end; index++) {
		if (rows->row[index].node == node) {
			*cursor = index + 1;
			return &rows->row[index];
		}
	}
	return NULL;
}

/* Picks the font a row's label is drawn in: the select's own when the row's size and weight are the same, else the select's face at the row's. */
void
layout_list_row_font(
	struct text_system *text,
	const struct css_style *select_style,
	const struct text_font *select_font,
	const struct layout_list_row *row,
	struct text_font *font)
{
	int monospace;

	if (row->font_size == select_style->font_size && row->font_weight == (int)select_style->font_weight) {
		*font = *select_font;
		return;
	}
	monospace = 0;
	if (select_style->generic_family == CSS_FAMILY_MONOSPACE)
		monospace = 1;
	text_select_font(text, monospace, row->font_size, row->font_weight, font);
	layout_font_language(select_style, font);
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
