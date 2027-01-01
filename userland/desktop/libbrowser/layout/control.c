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
#include "base/unicode.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The side of a checkbox or a radio button, in pixels. */
#define CONTROL_CHECK_SIZE	13

/* A text field's width in characters when its size attribute gives none. */
#define CONTROL_SIZE_DEFAULT	20

/* A textarea's columns and rows when its attributes give none. */
#define CONTROL_COLS_DEFAULT	20
#define CONTROL_ROWS_DEFAULT	2

/* A slider's length along its inline axis, in pixels, as in Chromium. */
#define CONTROL_RANGE_LENGTH	129

/*
 * The most a length of a slider's track or thumb comes to (about a million pixels), so that the sums of its edges and
 * sizes stay within a layout unit.
 */
#define CONTROL_RANGE_LIMIT	(1 << 26)

/* The side of the square at a corner of a box that takes its resize grip, in pixels at its zoom, as in Chromium. */
#define CONTROL_GRIP		15

/*
 * The scroll bar of a list box, in pixels at its zoom, as in Chromium's
 * Linux theme: its width (scrollbar-width auto and thin; a textarea keeps
 * as much, whatever its zoom), the room left free at each end of the
 * thumb's track, the room an arrow stands in (at most; half the bar's
 * height when that is less) and the shortest thumb.
 */
#define CONTROL_BAR_WIDTH	15
#define CONTROL_BAR_THIN	10
#define CONTROL_BAR_END		18
#define CONTROL_BAR_THIN_END	12
#define CONTROL_BAR_BUTTON	17
#define CONTROL_BAR_THIN_BUTTON	11
#define CONTROL_BAR_THUMB	17

/* The room of a number field's spin button, in CSS pixels. */
#define CONTROL_SPIN_BUTTON	15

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

/* The most UTF-16 units of a chosen file's name a file input measures; a longer one keeps half of them from each end. */
#define CONTROL_FILE_UNITS	1024

/* The number of zero digits a file input is at least as wide as. */
#define CONTROL_FILE_ZEROS	34

/* How many rows on a walk over a list box's live options looks for an option's row (layout_list_row_match). */
#define LIST_MATCH_AHEAD	64

/* The character a password field shows for each unit of its value. */
#define CONTROL_PASSWORD_BULLET	0x2022U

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

static int control_dir_auto(const struct dom_element *element);
static int control_run_order(const void *left, const void *right);
static int control_run_x(const struct layout_units_line *line, const struct layout_units_run *run, size_t place, layout_unit *x);
static layout_unit control_zero_width(const struct layout_tree *tree, const struct text_font *font);
static long control_number(const struct dom_element *element, const char *name, long fallback);
static int control_line(const struct layout_tree *tree, const struct css_style *style, int kind, layout_unit *line, layout_unit *ascent);
static layout_unit control_select_padding(const struct css_style *style);
static int control_list_bar_width(const struct css_style *style);
static void range_measure(const struct layout_box *box, layout_unit length, layout_unit breadth, double ratio, struct layout_range *range);
static void range_translation(const struct layout_box *part, layout_unit *x, layout_unit *y);
static void range_offset(const struct layout_box *part, const struct css_style *containing, layout_unit basis_x, layout_unit basis_y, layout_unit *x, layout_unit *y);
static layout_unit range_inset(const struct css_length *near, const struct css_length *far, layout_unit basis, int far_wins);
static int range_inset_length(const struct css_length *inset, layout_unit basis, layout_unit *value);
static int range_part_size(struct layout_box *part, int axis, layout_unit whole, layout_unit natural, int sized);
static layout_unit range_across(const struct layout_box *part, int across, int margins);
static void range_thumb_size(struct layout_box *thumb, int vertical, layout_unit content, layout_unit room);
static layout_unit range_ratio_size(const struct layout_box *part, int axis, float ratio);
static int range_intrinsic(const struct css_length *length);
static void range_model(struct layout_box *part, layout_unit whole);
static layout_unit range_tick_room(const struct layout_box *box);
static layout_unit range_limit(layout_unit value);
static layout_unit list_length(const struct css_length *length);
static void list_row_side(struct layout_list_row *row, const struct css_style *style);
static layout_unit list_collapse(layout_unit above, layout_unit below);
static int list_label_width(struct layout_tree *tree, const struct css_style *select_style, const struct text_font *select_font, const struct layout_list_row *row, struct dom_node *node, int kind, layout_unit *width);
static void list_group_close(struct list_state *state);
static layout_unit control_characters_width(long count, float average, float extra);
static long control_number_length(const struct dom_element *element);
static void control_number_parts(const struct vm_string *text, long *whole, long *fraction);
static int control_widest_option(struct layout_tree *tree, struct dom_element *select, const struct text_font *font, int kind, layout_unit *widest);
static int control_field_measure(struct layout_tree *tree, struct layout_box *box, struct dom_element *element, const struct text_font *font, layout_unit line, layout_unit ascent);
static int control_text_field_measure(struct layout_tree *tree, struct layout_box *box, struct dom_element *element, const struct text_font *font, layout_unit line, layout_unit ascent);
static int control_select_measure(struct layout_tree *tree, struct layout_box *box, struct dom_element *element, const struct text_font *font, layout_unit line, layout_unit ascent);
static int control_textarea_measure(struct layout_tree *tree, struct layout_box *box, struct dom_element *element, layout_unit line, layout_unit ascent);
static int control_textarea_shown(const struct layout_box *box, struct dom_element *element, struct layout_shown *shown, const struct css_style **style);
static int control_textarea_lines(const struct layout_tree *tree, const struct css_style *style, const struct wb_units *text, layout_unit room, int words, layout_unit *widest, size_t *rows);
static layout_unit control_rows_extent(size_t rows, layout_unit line);
static int control_emptied(const struct layout_box *box, int axis);
static int control_datetime_input(const struct dom_element *element);
static int control_datetime_widest(struct text_system *text, const struct text_font *font, const struct dom_datetime *datetime, int field, layout_unit *width);
static int control_datetime_width(struct text_system *text, const struct text_font *font, const char *utf8, layout_unit *width);
static size_t control_datetime_units(const char *utf8, uint16_t *units, size_t limit);
static void control_datetime_icon(const struct layout_box *box, const struct dom_datetime *datetime, struct layout_datetime *edit, layout_unit *room, layout_unit *box_size);
static int control_file_parts(struct text_system *text, const struct text_font *font, const struct dom_element *element, const struct layout_box *box, struct layout_file *file);
static int control_file_fit(struct text_system *text, const struct text_font *font, struct wb_units *units, layout_unit room, layout_unit *width);
static int control_file_join(const struct wb_units *units, size_t kept, struct wb_units *out);
static size_t control_file_head(const struct wb_units *units, size_t head);
static size_t control_file_tail(const struct wb_units *units, size_t tail);

/*
 * Picks the font a form control measures, wraps, and draws its text with.
 *
 * The style's letter-spacing is stored on the font so control text paths
 * share one spacing value without affecting page inline fragments.
 */
void
layout_control_font(
	const struct layout_tree *tree,
	const struct css_style *style,
	struct text_font *font)
{
	/* Selects the style's faces, size, and language, then records its letter-spacing. */
	layout_font_of(tree, style, font);
	font->letter = (int)layout_letter_spacing(style);
}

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
	const struct vm_string *alt;
	struct text_font font;
	struct text_font zero_font;
	struct wb_units label;
	struct layout_shown shown;
	struct layout_range range;
	struct layout_datetime edit;
	struct layout_file choose;
	const struct dom_datetime *datetime;
	int dated;
	layout_unit line;
	layout_unit length;
	const struct css_length *given;
	layout_unit thickness;
	layout_unit used;
	layout_unit ascent;
	layout_unit zero;
	layout_unit width;
	layout_unit height;
	layout_unit baseline;
	layout_unit icon;
	layout_unit start;
	layout_unit end;
	long count;
	long rows;
	long digits;
	float average;
	float average_exact;
	float average_rounded;
	float extra;
	int maximum_pixels;
	int input_type;
	int image_button;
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

	/* A slider lies along its own inline axis: across, or down in a vertical writing mode.  It is as thick as its track and the track's margins. */
	if (box->control == DOM_CONTROL_RANGE) {
		/* Its parts laid out before the slider has a breadth of its own. */
		length = layout_from_px((float)CONTROL_RANGE_LENGTH * box->style->zoom_eff);

		/* A length its style gives in pixels is what a track's aspect-ratio makes the thickness from. */
		given = &box->style->width;
		if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			given = &box->style->height;
		used = length;
		if (given->unit == CSS_UNIT_PX)
			used = layout_from_px(given->value);
		range_measure(box, used, -1, 0.0, &range);
		thickness = range_across(&range.track, range.vertical, 1) + range_tick_room(box);

		/* The length goes along its axis and the thickness across it. */
		if (range.vertical) {
			box->natural_width = thickness;
			box->natural_height = length;
		} else {
			box->natural_width = length;
			box->natural_height = thickness;
		}
		box->has_baseline = 0;
		return 0;
	}

	/* The text's font, its line and where its baseline is in the line. */
	layout_control_font(tree, box->style, &font);
	error = layout_control_text_line(tree, box, &line, &ascent);
	if (error != 0)
		return error;

	/* A date or time input is as wide as its fields and their indicator; without memory for them it is a text field. */
	dated = control_datetime_input(element);
	if (dated) {
		datetime = dom_datetime_of(element);
		if (datetime != NULL) {
			error = layout_control_datetime(tree, tree->text, box, &edit);
			if (error != 0)
				return error;
			box->natural_width = edit.natural_width;
			box->natural_height = edit.natural_height;
			box->control_baseline = (edit.natural_height - edit.line) / 2 + edit.ascent;
			box->has_baseline = 1;
			return 0;
		}
	}

	/* A file input is as wide as its button and the words for nothing chosen (or wider), and as tall as its button. */
	error = layout_control_file(tree, tree->text, box, &choose);
	if (error == 0) {
		box->natural_width = choose.natural_width;
		box->natural_height = choose.button_height;
		box->control_baseline = choose.baseline;
		box->has_baseline = 1;
		layout_file_release(&choose);
		return 0;
	}

	/* Any other error than "not a file input" stops the measuring. */
	if (error != ENOENT)
		return error;

	/* A field sized by its content is as large as what it shows. */
	if (box->style->field_sizing == CSS_FIELD_SIZING_CONTENT) {
		error = control_field_measure(tree, box, element, &font, line, ascent);
		if (error != ENOENT)
			return error;
	}

	/*
	 * A character's width, as Chromium takes it: the font's average width,
	 * rounded to whole pixels only when that makes it wider, with the room
	 * of its widest character past that added once to a field (not to a
	 * textarea).  The average of a font of full-width characters, far wider
	 * than its digit zero, says nothing of a letter's: the zero's width is
	 * taken then, and no more room.  Without those measures, the advance of
	 * the digit zero.  An advance in layout units is up to half a unit too
	 * wide, which the widths below leave out.
	 */
	extra = 0.0f;
	error = text_font_char_widths(tree->text, &font, &average_exact, &maximum_pixels);
	if (error == 0) {
		average = average_exact;
		average_rounded = floorf(average_exact + 0.5f);
		if (average_rounded > average)
			average = average_rounded;
		if ((float)maximum_pixels > average)
			extra = (float)maximum_pixels - average;
		zero = control_zero_width(tree, &font);
		if (average_exact * (float)LAYOUT_UNIT > (float)zero * 1.7f) {
			average = ((float)zero - 0.5f) / (float)LAYOUT_UNIT;
			extra = 0.0f;
		}
	} else {
		/* Intrinsic size and cols widths measure the digit zero without letter-spacing. */
		zero_font = font;
		zero_font.letter = 0;
		error = layout_units_width(tree->text, &zero_font, control_zero, 1, &zero);
		if (error != 0)
			return error;
		average = ((float)zero - 0.5f) / (float)LAYOUT_UNIT;
	}

	/* A button is as wide as its label and one line tall. */
	if (box->control == DOM_CONTROL_BUTTON ||
	    box->control == DOM_CONTROL_SUBMIT ||
	    box->control == DOM_CONTROL_RESET) {
		/* A broken image button with an explicit empty alt attribute collapses to 0x0 with no baseline. */
		image_button = 0;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT) {
			input_type = dom_input_type(element);
			if (input_type == DOM_INPUT_IMAGE)
				image_button = 1;
		}
		if (image_button != 0) {
			alt = dom_attribute_ascii(element, "alt");
			if (alt != NULL && alt->length == 0) {
				box->natural_width = 0;
				box->natural_height = 0;
				box->control_baseline = 0;
				box->has_baseline = 0;
				return 0;
			}
		}

		/* Measures the button's transformed label width. */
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

		/* Negative letter-spacing cannot give a button a negative natural width. */
		if (width < 0)
			width = 0;

		/* A broken image button reserves 16px for its fallback icon beside the label. */
		height = line;
		baseline = ascent;
		if (image_button != 0) {
			icon = layout_from_px(16.0f * box->style->zoom_eff);
			width += icon;
			if (icon > height) {
				baseline = ascent + (icon - line) / 2;
				height = icon;
			}
		}

		/* Publishes the button's measured box size and text baseline. */
		box->natural_width = width;
		box->natural_height = height;
		box->control_baseline = baseline;
		box->has_baseline = 1;

		/* A broken image button given both its sizes is a box that clips its label: its bottom stands on the line. */
		if (image_button != 0 && box->style->width.unit != CSS_UNIT_AUTO && box->style->height.unit != CSS_UNIT_AUTO)
			box->has_baseline = 0;
		return 0;
	}

	/* A select is as wide as its widest option (in whole pixels) and the room around it, and one line tall. */
	if (box->control == DOM_CONTROL_SELECT) {
		/* A list box is as wide as its widest row and its scroll bar, and as tall as its rows. */
		rows = dom_select_list_rows(element);
		if (rows > 0 && box->list_rows != NULL) {
			box->natural_width = box->list_rows->widest + layout_from_px((float)control_list_bar_width(box->style) * box->style->zoom_eff);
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

	/* A textarea is cols characters (and its scroll bar, as wide as the style makes it and none where its lines never scroll) by rows lines; its first line's baseline. */
	if (box->control == DOM_CONTROL_TEXTAREA) {
		count = control_number(element, "cols", CONTROL_COLS_DEFAULT);
		rows = control_number(element, "rows", CONTROL_ROWS_DEFAULT);
		box->natural_width = control_characters_width(count, average, 0.0f);
		box->natural_width += control_list_bar_width(box->style) * LAYOUT_UNIT;
		box->natural_height = (layout_unit)rows * line;
		box->control_baseline = ascent;
		box->has_baseline = 1;
		return 0;
	}

	/* A text field is size characters wide and one line tall (swapped in vertical writing modes). */
	count = control_number(element, "size", CONTROL_SIZE_DEFAULT);
	width = control_characters_width(count, average, extra);

	/* A number field with both limits is as wide as the longest of them and its step, and the room of its spin button. */
	digits = control_number_length(element);
	if (digits > 0)
		width = control_characters_width(digits, average, extra) + layout_from_px((float)CONTROL_SPIN_BUTTON * box->style->zoom_eff);
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		box->natural_width = line;
		box->natural_height = width;
	} else {
		box->natural_width = width;
		box->natural_height = line;
	}
	box->control_baseline = ascent;
	box->has_baseline = 1;

	/* Succeeded: the control's box is measured. */
	return 0;
}

/*
 * Puts what size containment gives a measured control in place of its natural size: contain-intrinsic-size, or what the
 * control has with no content (a field, a check and a slider's length are the control's own, and stay).
 */
void
layout_control_contain(
	struct layout_box *box)
{
	layout_unit size;
	layout_unit bar;
	layout_unit start;
	layout_unit end;
	unsigned bits;
	int vertical;
	int listed;
	int given;
	int whole;

	/* What is contained: both axes, or the inline one alone. */
	bits = layout_containment(box);
	if (box->control == DOM_CONTROL_NONE || (bits & 17U) == 0U)
		return;

	/* Which way the inline axis goes, and whether the box is a list. */
	whole = (bits & 1U) != 0U;
	vertical = box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	listed = box->control == DOM_CONTROL_SELECT && box->list_rows != NULL;

	/* The width; a list's scroll bar is beside it. */
	if (whole || !vertical) {
		bar = layout_control_bar(box);
		given = layout_contained_given(box, 0, &size);
		if (given) {
			box->natural_width = size + bar;
		} else if (listed || control_emptied(box, 0)) {
			box->natural_width = bar;
		} else if (whole && box->control == DOM_CONTROL_SELECT) {
			layout_control_select_inset(box->style, &start, &end);
			box->natural_width = start + end;
		}
	}

	/* The height. */
	if (whole || vertical) {
		given = layout_contained_given(box, 1, &size);
		if (given)
			box->natural_height = size;
		else if (control_emptied(box, 1))
			box->natural_height = 0;
	}
}

/* The width of the scroll bar beside a list's rows, which is part of the box's width (0 for any other box). */
layout_unit
layout_control_bar(
	const struct layout_box *box)
{
	/* Only a select shown as a list has one. */
	if (box->control != DOM_CONTROL_SELECT || box->list_rows == NULL)
		return 0;
	return layout_from_px((float)control_list_bar_width(box->style) * box->style->zoom_eff);
}

/*
 * Finds the resize grip of a box: which way it can be resized by it
 * (LAYOUT_GRIP_WIDTH and LAYOUT_GRIP_HEIGHT; 0: it has none) and the grip's
 * square in the box's own coordinates (from its border box's top left), at the
 * end of the lines at the bottom of its padding box.  A grip is on a box whose
 * resize is not none, that is not replaced, and that scrolls (a textarea
 * always).
 */
int
layout_grip(
	const struct layout_box *box,
	layout_unit *x,
	layout_unit *y,
	layout_unit *size)
{
	const struct css_style *style;
	layout_unit width;
	layout_unit height;
	int resize;
	int vertical;
	int clips;
	int axes;

	/* A box of an element, not a line of text or an inline box. */
	style = box->style;
	resize = style->hints[CSS_HINT_RESIZE];
	if (resize == CSS_RESIZE_NONE || box->node == NULL || !box->node_element)
		return 0;
	if (box->kind == LAYOUT_TEXT || box->kind == LAYOUT_INLINE || box->kind == LAYOUT_LINE_BREAK)
		return 0;

	/* A textarea has one; another box only when it is not replaced and scrolls (overflow hidden, scroll or auto). */
	if (box->control != DOM_CONTROL_TEXTAREA) {
		if (box->control != DOM_CONTROL_NONE || box->replaced)
			return 0;
		clips = layout_clips(box);
		if (!clips)
			return 0;
		if ((style->overflow_x == CSS_OVERFLOW_VISIBLE || style->overflow_x == CSS_OVERFLOW_CLIP) &&
		    (style->overflow_y == CSS_OVERFLOW_VISIBLE || style->overflow_y == CSS_OVERFLOW_CLIP))
			return 0;
	}

	/* The sides it changes: inline and block are the sides of the writing mode. */
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	if (resize == CSS_RESIZE_HORIZONTAL || (resize == CSS_RESIZE_INLINE && !vertical) || (resize == CSS_RESIZE_BLOCK && vertical))
		axes = LAYOUT_GRIP_WIDTH;
	else if (resize == CSS_RESIZE_VERTICAL || (resize == CSS_RESIZE_INLINE && vertical) || (resize == CSS_RESIZE_BLOCK && !vertical))
		axes = LAYOUT_GRIP_HEIGHT;
	else
		axes = LAYOUT_GRIP_WIDTH | LAYOUT_GRIP_HEIGHT;

	/* The square inside the bottom corner of the padding box, on the left when the lines go from right to left. */
	*size = layout_from_px((float)CONTROL_GRIP * style->zoom_eff);
	width = box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT];
	height = box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];
	*x = box->border[CSS_LEFT];
	if (style->direction != CSS_DIRECTION_RTL)
		*x += width - *size;
	*y = box->border[CSS_TOP] + height - *size;

	/* Succeeded: the sides the grip changes. */
	return axes;
}

/*
 * Writes the text a one-line field shows: its value, which holds what an
 * input method composes, or its placeholder when the value is empty (with
 * the line breaks left out), as text-transform makes it, with a bullet for
 * each unit of a password's value.  hinted says that it is the placeholder.
 */
int
layout_control_field_text(
	const struct layout_box *box,
	struct dom_element *element,
	struct layout_shown *shown,
	int *hinted)
{
	struct vm_string *placeholder;
	struct wb_units value;
	size_t index;
	uint16_t unit;
	int transform;
	int hint;
	int error;

	/* The field's value. */
	hint = 0;
	wb_units_init(&value);
	error = dom_control_value(element, &value);

	/* An empty field shows its placeholder, a one-line field leaving the line breaks out. */
	placeholder = dom_attribute_ascii(element, "placeholder");
	if (error == 0 && value.length == 0 && placeholder != NULL) {
		hint = 1;
		for (index = 0; index < placeholder->length && error == 0; index++) {
			unit = vm_string_at(placeholder, index);
			if (unit == 0x0aU || unit == 0x0dU)
				continue;
			error = wb_units_append(&value, &unit, 1);
		}
	}

	/* The text as its text-transform makes it, the placeholder's by the style rules give it. */
	*hinted = hint;
	transform = box->style->text_transform;
	if (hint && box->placeholder != NULL)
		transform = box->placeholder->style->text_transform;
	if (error == 0)
		error = layout_shown_transform(transform, value.data, value.length, shown);
	wb_units_release(&value);
	if (error != 0)
		return error;

	/* A password shows a bullet for each unit. */
	if (box->control == DOM_CONTROL_PASSWORD && !hint) {
		for (index = 0; index < shown->text.length; index++)
			shown->text.data[index] = CONTROL_PASSWORD_BULLET;
	}

	/* Succeeded: the text is written. */
	return 0;
}

/* Appends a textarea's placeholder to shown as it is drawn: each line break one line feed. */
int
layout_control_textarea_placeholder(
	struct dom_element *element,
	struct wb_units *shown)
{
	struct vm_string *placeholder;
	size_t index;
	uint16_t unit;
	int error;

	/* Nothing to show without the attribute. */
	placeholder = dom_attribute_ascii(element, "placeholder");
	if (placeholder == NULL)
		return 0;

	/* Each unit, but a line feed whose carriage return has already ended the line. */
	error = 0;
	for (index = 0; index < placeholder->length && error == 0; index++) {
		unit = vm_string_at(placeholder, index);
		if (unit == 0x0aU && index > 0 && vm_string_at(placeholder, index - 1U) == 0x0dU)
			continue;

		/* A carriage return ends a line as a line feed does. */
		if (unit == 0x0dU)
			unit = 0x0aU;

		/* The unit joins the text. */
		error = wb_units_append(shown, &unit, 1);
	}

	/* Reports whether the whole placeholder is written. */
	return error;
}

/*
 * Measures a control whose size is its content's (field-sizing: content): a
 * text field, a textarea or a select.  ENOENT for a control that keeps its
 * own size.
 */
static int
control_field_measure(
	struct layout_tree *tree,
	struct layout_box *box,
	struct dom_element *element,
	const struct text_font *font,
	layout_unit line,
	layout_unit ascent)
{
	int type;

	/* A select is as large as its chosen option, or as all its rows. */
	if (box->control == DOM_CONTROL_SELECT)
		return control_select_measure(tree, box, element, font, line, ascent);

	/* A textarea is as large as its lines. */
	if (box->control == DOM_CONTROL_TEXTAREA)
		return control_textarea_measure(tree, box, element, line, ascent);

	/* Only the inputs that hold typed text: a date or time input that lost its fields keeps its size. */
	if (box->control != DOM_CONTROL_TEXT && box->control != DOM_CONTROL_PASSWORD)
		return ENOENT;
	type = dom_input_type(element);
	if (type != DOM_INPUT_TEXT && type != DOM_INPUT_SEARCH && type != DOM_INPUT_URL && type != DOM_INPUT_TEL &&
	    type != DOM_INPUT_EMAIL && type != DOM_INPUT_PASSWORD && type != DOM_INPUT_NUMBER)
		return ENOENT;

	/* Succeeded: the field is as wide as its text. */
	return control_text_field_measure(tree, box, element, font, line, ascent);
}

/*
 * Sizes a one-line field as wide as the text it shows (a pixel when it shows
 * none), its text-indent and, for a number or a search field, the room of its
 * button, and one line tall (swapped in vertical writing modes).
 */
static int
control_text_field_measure(
	struct layout_tree *tree,
	struct layout_box *box,
	struct dom_element *element,
	const struct text_font *font,
	layout_unit line,
	layout_unit ascent)
{
	struct layout_shown shown;
	struct text_font shown_font;
	const struct css_length *indent;
	layout_unit width;
	size_t length;
	int hinted;
	int relative;
	int type;
	int error;

	/* The text shown, and the font it is drawn in: a placeholder's in its own style's. */
	layout_shown_init(&shown);
	error = layout_control_field_text(box, element, &shown, &hinted);
	shown_font = *font;
	if (error == 0 && hinted && box->placeholder != NULL)
		layout_control_font(tree, box->placeholder->style, &shown_font);

	/* Its width. */
	width = 0;
	if (error == 0)
		error = layout_units_width(tree->text, &shown_font, shown.text.data, shown.text.length, &width);
	length = shown.text.length;
	layout_shown_release(&shown);
	if (error != 0)
		return error;

	/* A field that shows nothing is a pixel wide. */
	if (length == 0)
		width = layout_from_px(box->style->zoom_eff);

	/* The indent before it; a percentage has no basis while the content is measured. */
	indent = &box->style->text_indent;
	relative = css_length_relative(indent);
	if (!relative)
		width += layout_from_px(indent->value);

	/* The spin button of a number field, or a search field's cancel button. */
	type = dom_input_type(element);
	if (type == DOM_INPUT_NUMBER || type == DOM_INPUT_SEARCH)
		width += layout_from_px((float)CONTROL_SPIN_BUTTON * box->style->zoom_eff);
	if (width < 0)
		width = 0;

	/* One line across the field's inline axis. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		box->natural_width = line;
		box->natural_height = width;
	} else {
		box->natural_width = width;
		box->natural_height = line;
	}
	box->control_baseline = ascent;
	box->has_baseline = 1;

	/* Succeeded: the field is measured. */
	return 0;
}

/*
 * Sizes a select by its content: a drop-down as wide as the option it shows
 * and the room around it, a list box as tall as all its rows.
 */
static int
control_select_measure(
	struct layout_tree *tree,
	struct layout_box *box,
	struct dom_element *element,
	const struct text_font *font,
	layout_unit line,
	layout_unit ascent)
{
	struct dom_element *option;
	struct wb_units label;
	struct layout_shown shown;
	layout_unit width;
	layout_unit start;
	layout_unit end;
	long rows;
	int error;

	/* A list box is as wide as ever, and shows every row (an optgroup's label is one), whatever its size says. */
	rows = dom_select_list_rows(element);
	if (rows > 0) {
		if (box->list_rows == NULL)
			return ENOENT;
		box->natural_width = box->list_rows->widest + layout_from_px((float)control_list_bar_width(box->style) * box->style->zoom_eff);
		box->natural_height = (layout_unit)box->list_rows->count * box->list_rows->item;
		box->has_baseline = 0;
		return 0;
	}

	/* The chosen option's label, the one the box shows. */
	wb_units_init(&label);
	layout_shown_init(&shown);
	option = dom_select_chosen(element);
	error = 0;
	if (option != NULL)
		error = dom_option_text(option, &label);
	if (error == 0)
		error = layout_shown_transform(box->style->text_transform, label.data, label.length, &shown);
	width = 0;
	if (error == 0)
		error = layout_units_width(tree->text, font, shown.text.data, shown.text.length, &width);
	layout_shown_release(&shown);
	wb_units_release(&label);
	if (error != 0)
		return error;

	/* The label (in whole pixels) and the room around it, one line tall. */
	layout_control_select_inset(box->style, &start, &end);
	if (width < 0)
		width = 0;
	box->natural_width = (width + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT + start + end;
	box->natural_height = line + 2 * control_select_padding(box->style);
	box->control_baseline = ascent + control_select_padding(box->style);
	box->has_baseline = 1;

	/* Succeeded: the select is measured. */
	return 0;
}

/*
 * Measures a textarea by the text it shows: its longest line and longest
 * word, and one line's height; its natural size is that of its lines
 * unwrapped, which layout_control_fit settles once its width is known.
 */
static int
control_textarea_measure(
	struct layout_tree *tree,
	struct layout_box *box,
	struct dom_element *element,
	layout_unit line,
	layout_unit ascent)
{
	const struct css_style *style;
	struct layout_shown shown;
	layout_unit widest;
	layout_unit word;
	layout_unit least;
	layout_unit across;
	size_t rows;
	size_t words;
	int wraps;
	int error;

	/* The text shown, and the style it is drawn in: a placeholder's in its own. */
	layout_shown_init(&shown);
	error = control_textarea_shown(box, element, &shown, &style);
	if (error == 0 && style != box->style)
		error = layout_control_text_line(tree, box->placeholder, &line, &ascent);

	/* The longest line, and the lines the line feeds make. */
	widest = 0;
	rows = 0;
	if (error == 0)
		error = control_textarea_lines(tree, style, &shown.text, LAYOUT_MEASURE_ROOM, 0, &widest, &rows);

	/* The longest word, below which the box is not narrowed: a textarea that does not wrap keeps its longest line. */
	word = widest;
	wraps = css_white_space_wraps(style->white_space);
	if (error == 0 && wraps)
		error = control_textarea_lines(tree, style, &shown.text, 0, 1, &word, &words);
	layout_shown_release(&shown);
	if (error != 0)
		return error;

	/* A textarea that shows nothing is a pixel wide. */
	least = layout_from_px(box->style->zoom_eff);
	if (widest < least)
		widest = least;
	if (word < least)
		word = least;

	/* What layout_control_fit works from. */
	box->field_widest = widest;
	box->field_word = word;
	box->field_line = line;
	box->field_rows = 0;

	/* The size unwrapped, turned in vertical writing modes. */
	across = control_rows_extent(rows, line);
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		box->natural_width = across;
		box->natural_height = widest;
	} else {
		box->natural_width = widest;
		box->natural_height = across;
	}
	box->control_baseline = ascent;
	box->has_baseline = 1;

	/* Succeeded: the textarea is measured. */
	return 0;
}

/*
 * Writes the text a textarea shows (its value, or its placeholder when that
 * is empty) as text-transform makes it, and the style it is drawn in.
 */
static int
control_textarea_shown(
	const struct layout_box *box,
	struct dom_element *element,
	struct layout_shown *shown,
	const struct css_style **style)
{
	struct wb_units value;
	int error;

	/* The value, or the placeholder in its style. */
	*style = box->style;
	wb_units_init(&value);
	error = dom_control_value(element, &value);
	if (error == 0 && value.length == 0) {
		if (box->placeholder != NULL)
			*style = box->placeholder->style;
		error = layout_control_textarea_placeholder(element, &value);
	}

	/* The text as its text-transform makes it. */
	if (error == 0)
		error = layout_shown_transform((*style)->text_transform, value.data, value.length, shown);
	wb_units_release(&value);

	/* Reports whether the text is written. */
	return error;
}

/*
 * Walks a textarea's lines in a room: the width of the widest, with the
 * first line's text-indent, and their number.  words: each line is taken to
 * its last character that is not a space, and no word is broken to fit.
 */
static int
control_textarea_lines(
	const struct layout_tree *tree,
	const struct css_style *style,
	const struct wb_units *text,
	layout_unit room,
	int words,
	layout_unit *widest,
	size_t *rows)
{
	struct layout_text_lines lines;
	struct layout_text_line line;
	layout_unit width;
	layout_unit indent;
	size_t end;
	uint16_t unit;
	int relative;
	int found;
	int error;

	/* The indent of the first line; a percentage has no basis while the content is measured. */
	indent = 0;
	relative = css_length_relative(&style->text_indent);
	if (!relative)
		indent = layout_from_px(style->text_indent.value);

	/* Each line of the walk. */
	layout_text_lines_begin(&lines, tree, style, room, text->data, text->length);
	if (words)
		lines.anywhere = 0;
	*widest = 0;
	*rows = 0;
	for (;;) {
		error = layout_text_lines_next(&lines, &line, &found);
		if (error != 0)
			return error;
		if (!found)
			break;
		(*rows)++;

		/* A word's width leaves out the spaces after it. */
		end = line.end;
		while (words && end > line.start) {
			unit = text->data[end - 1U];
			if (unit != 0x20U && unit != 0x09U)
				break;
			end--;
		}
		error = layout_units_width(tree->text, &lines.font, text->data + line.start, end - line.start, &width);
		if (error != 0)
			return error;
		if (*rows == 1U)
			width = layout_pen_advance(width, indent);
		if (width > *widest)
			*widest = width;
	}

	/* Succeeded: the lines are walked. */
	return 0;
}

/* The extent of a number of lines, held within what a length can tell. */
static layout_unit
control_rows_extent(
	size_t rows,
	layout_unit line)
{
	int64_t extent;

	/* Lines past the furthest pen position are all out of sight. */
	extent = (int64_t)rows * (int64_t)line;
	if (extent > (int64_t)LAYOUT_PEN_MAX || rows > (size_t)LAYOUT_PEN_MAX)
		extent = LAYOUT_PEN_MAX;

	/* Succeeded: the extent. */
	return (layout_unit)extent;
}

/*
 * Settles the natural size of a textarea sized by its content, once its box
 * model is resolved: as wide as its longest line but no wider than the room,
 * though never narrower than its longest word, and as tall as the lines it
 * wraps into at the width it then takes.  Any other box is left as it is.
 * The caller sizes the box next (layout_replaced_size).
 */
int
layout_control_fit(
	const struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room)
{
	const struct css_style *style;
	struct dom_element *element;
	struct layout_shown shown;
	layout_unit available;
	layout_unit longest;
	layout_unit inline_size;
	layout_unit across;
	layout_unit widest;
	size_t rows;
	int vertical;
	int error;

	/* Only a textarea sized by its content. */
	if (box->field_line == 0)
		return 0;

	/* The longest line, narrowed to the room but not below the longest word; in a vertical mode it is the height. */
	vertical = 0;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		vertical = 1;
	if (vertical) {
		box->natural_height = box->field_widest;
	} else {
		available = room - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT] - box->border[CSS_LEFT] - box->border[CSS_RIGHT] -
		    box->padding[CSS_LEFT] - box->padding[CSS_RIGHT];
		longest = box->field_widest;
		if (containing_width < LAYOUT_MEASURE_ROOM && available < longest)
			longest = available;
		if (longest < box->field_word)
			longest = box->field_word;
		box->natural_width = longest;
	}

	/* The inline size the box takes of its styles, which the lines wrap at. */
	layout_replaced_size(box, containing_width, room, tree->containing_height, tree->containing_height_definite);
	inline_size = box->width;
	if (vertical)
		inline_size = box->height;

	/* The lines at that size, counted again only when it changed. */
	if (box->field_rows == 0 || box->field_room != inline_size) {
		element = (struct dom_element *)box->node;
		layout_shown_init(&shown);
		error = control_textarea_shown(box, element, &shown, &style);
		rows = 0;
		if (error == 0)
			error = control_textarea_lines(tree, style, &shown.text, inline_size, 0, &widest, &rows);
		layout_shown_release(&shown);
		if (error != 0)
			return error;
		box->field_room = inline_size;
		box->field_rows = rows;
	}

	/* The block size is the lines'. */
	across = control_rows_extent(box->field_rows, box->field_line);
	if (vertical)
		box->natural_width = across;
	else
		box->natural_height = across;

	/* Succeeded: the box's natural size is settled. */
	return 0;
}

/*
 * Lays out what a date or time input's box holds: each field as wide as the
 * text it shows and a pixel on each side, the separators, and the picker's
 * indicator at the right.  The box is by itself wide enough for the widest text
 * of each field; the fields are aligned by text-align in it or cut, and the
 * indicator stays at the right.  Only reads the input's fields, which the layout made.
 */
int
layout_control_datetime(
	const struct layout_tree *tree,
	struct text_system *text,
	const struct layout_box *box,
	struct layout_datetime *edit)
{
	const struct dom_element *element;
	const struct dom_datetime *datetime;
	struct dom_datetime_piece pieces[DOM_DATETIME_PIECE_MAX];
	struct layout_datetime_part *part;
	struct text_font font;
	char field_text[64];
	const char *shown;
	layout_unit pad;
	layout_unit shown_width;
	layout_unit total;
	layout_unit widest;
	layout_unit natural;
	layout_unit room;
	layout_unit icon_box;
	layout_unit avail;
	layout_unit lead;
	layout_unit height;
	layout_unit width;
	int count;
	int index;
	int dated;
	int type;
	int error;

	/* Only an input with the fields of its type. */
	memset(edit, 0, sizeof(*edit));
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return ENOENT;
	element = (const struct dom_element *)box->node;
	dated = control_datetime_input(element);
	if (!dated || element->control == NULL || element->control->datetime == NULL)
		return ENOENT;
	datetime = element->control->datetime;
	type = dom_input_type(element);
	if (datetime->type != type)
		return ENOENT;

	/* The line the fields are set in. */
	layout_control_font(tree, box->style, &font);
	error = layout_control_text_line(tree, box, &edit->line, &edit->ascent);
	if (error != 0)
		return error;

	/* The width of each field and separator, in order. */
	count = dom_datetime_pieces(datetime, pieces, DOM_DATETIME_PIECE_MAX);
	pad = layout_from_px(box->style->zoom_eff);
	total = 0;
	widest = 0;
	for (index = 0; index < count; index++) {
		part = &edit->parts[index];
		part->field = pieces[index].field;
		shown = pieces[index].literal;
		if (part->field >= 0) {
			dom_datetime_field_text(datetime, part->field, field_text, sizeof(field_text));
			shown = field_text;
		}
		part->length = control_datetime_units(shown, part->units, LAYOUT_DATETIME_UNITS);
		if (part->field >= 0) {
			/* A field is as wide as what it shows; the input has room for the widest it can show. */
			error = control_datetime_widest(text, &font, datetime, part->field, &width);
			if (error != 0)
				return error;
			error = layout_units_width(text, &font, part->units, part->length, &shown_width);
			if (error != 0)
				return error;
			part->width = shown_width + 2 * pad;
			part->pad = pad;
			widest += width + 2 * pad;
		} else {
			error = layout_units_width(text, &font, part->units, part->length, &part->width);
			if (error != 0)
				return error;
			part->pad = 0;
			widest += part->width;
		}
		part->x = total;
		total += part->width;
	}
	edit->count = count;
	natural = (widest + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT;

	/* The indicator takes its room after the fields. */
	control_datetime_icon(box, datetime, edit, &room, &icon_box);
	edit->natural_width = natural + room;
	height = edit->line + 2 * pad;
	if (icon_box > height)
		height = icon_box;
	edit->natural_height = height;

	/* In the box as it is (not yet known while measuring): the fields aligned in what the indicator leaves, and it at the right. */
	width = box->width;
	height = box->height;
	if (width <= 0 && height <= 0) {
		width = edit->natural_width;
		height = edit->natural_height;
	}
	avail = width - room;
	if (avail < 0)
		avail = 0;
	lead = 0;
	if (box->style->text_align == CSS_TEXT_ALIGN_CENTER)
		lead = (avail - total) / 2;
	else if (box->style->text_align == CSS_TEXT_ALIGN_RIGHT || box->style->text_align == CSS_TEXT_ALIGN_END)
		lead = avail - total;
	if (lead < 0)
		lead = 0;
	for (index = 0; index < count; index++)
		edit->parts[index].x += lead;
	edit->clip_width = avail;
	edit->top = (height - edit->line) / 2;
	edit->icon_x = width - (icon_box > 0 ? icon_box - (icon_box - edit->icon_size) / 2 : 0);
	if (edit->icon_x < 0)
		edit->icon_x = 0;
	edit->icon_y = (height - edit->icon_size) / 2;

	/* Succeeded: the content is laid out. */
	return 0;
}

/*
 * Lays out a file input's box: its button in the start corner with its label,
 * and beside it the chosen file's name (or the words for none), cut in its
 * middle to the room there is.  Right to left mirrors the two.  Only reads the
 * input's chosen files.  In a box not yet sized (while measuring) the texts are
 * placed as in one of the natural width.
 */
int
layout_control_file(
	const struct layout_tree *tree,
	struct text_system *text,
	const struct layout_box *box,
	struct layout_file *file)
{
	const struct dom_element *element;
	struct text_font font;
	layout_unit line;
	layout_unit ascent;
	float zoom;
	int type;
	int error;

	/* Only a file input has these parts. */
	memset(file, 0, sizeof(*file));
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return ENOENT;
	element = (const struct dom_element *)box->node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return ENOENT;
	type = dom_input_type(element);
	if (type != DOM_INPUT_FILE)
		return ENOENT;

	/* The line the texts are set in. */
	layout_control_font(tree, box->style, &font);
	error = layout_control_text_line(tree, box, &line, &ascent);
	if (error != 0)
		return error;

	/* The button is a line with two pixels of border and one of padding above and below, at the box's zoom. */
	zoom = 1.0f;
	if (box->style->zoom_eff > 0.0f)
		zoom = box->style->zoom_eff;
	file->button_height = line + layout_from_px(6.0f * zoom);
	file->baseline = layout_from_px(3.0f * zoom) + ascent;

	/* The texts, their widths and their places. */
	wb_units_init(&file->label);
	wb_units_init(&file->shown);
	error = control_file_parts(text, &font, element, box, file);
	if (error != 0) {
		layout_file_release(file);
		return error;
	}

	/* Succeeded: the content is laid out. */
	return 0;
}

/* Lets go of the texts of a file input's layout. */
void
layout_file_release(
	struct layout_file *file)
{
	/* The label and the text beside it. */
	wb_units_release(&file->label);
	wb_units_release(&file->shown);
}

/*
 * Measures the line a control's text is set in under its style's
 * line-height: its height, and how far down it the baseline is (half the
 * leading, then the ascent).
 */
int
layout_control_line(
	const struct layout_tree *tree,
	const struct css_style *style,
	layout_unit *line,
	layout_unit *ascent)
{
	return control_line(tree, style, CONTROL_LINE_STYLE, line, ascent);
}

/*
 * Measures a row of a list box: the larger of a normal line and 1.2 times
 * the font size, and a pixel below it, as Chromium lays its options out.
 */
int
layout_control_list_row(
	const struct layout_tree *tree,
	const struct css_style *style,
	layout_unit *row)
{
	layout_unit line;
	layout_unit ascent;
	layout_unit least;
	int error;

	error = control_line(tree, style, CONTROL_LINE_NORMAL, &line, &ascent);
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
	const struct layout_tree *tree,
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
	return control_line(tree, box->style, kind, line, ascent);
}

/* Writes a file input's texts into its layout, with the widths and the places they take in the box. */
static int
control_file_parts(
	struct text_system *text,
	const struct text_font *font,
	const struct dom_element *element,
	const struct layout_box *box,
	struct layout_file *file)
{
	struct text_font zero_font;
	struct wb_units none;
	layout_unit label_width;
	layout_unit none_width;
	layout_unit zero_width;
	layout_unit shown_width;
	layout_unit natural;
	layout_unit width;
	layout_unit gap;
	layout_unit room;
	layout_unit lead;
	float zoom;
	int error;

	/* The pixels around the label and between the button and the name, at the box's zoom. */
	zoom = 1.0f;
	if (box->style->zoom_eff > 0.0f)
		zoom = box->style->zoom_eff;
	lead = layout_from_px(8.0f * zoom);
	gap = layout_from_px(4.0f * zoom);

	/* The button is as wide as its label with two pixels of border and six of padding on each side. */
	error = dom_input_file_button(element, &file->label);
	if (error != 0)
		return error;
	error = layout_units_width(text, font, file->label.data, file->label.length, &label_width);
	if (error != 0)
		return error;
	if (label_width < 0)
		label_width = 0;
	file->button_width = label_width + 2 * lead;

	/* The natural width holds the button and the words for nothing chosen, whatever is chosen. */
	wb_units_init(&none);
	error = dom_input_file_shown(element, 1, &none);
	if (error == 0)
		error = layout_units_width(text, font, none.data, none.length, &none_width);
	wb_units_release(&none);
	if (error != 0)
		return error;

	/* It is also at least as wide as a row of zeros, measured without letter-spacing. */
	zero_font = *font;
	zero_font.letter = 0;
	error = layout_units_width(text, &zero_font, control_zero, 1, &zero_width);
	if (error != 0)
		return error;
	natural = file->button_width + gap + none_width;
	if (natural < CONTROL_FILE_ZEROS * zero_width)
		natural = CONTROL_FILE_ZEROS * zero_width;
	file->natural_width = (natural + LAYOUT_UNIT - 1) / LAYOUT_UNIT * LAYOUT_UNIT;

	/* The box as it is (not yet known while measuring). */
	width = box->width;
	if (width <= 0)
		width = file->natural_width;

	/* The name is cut to what the button and the gap leave. */
	room = width - file->button_width - gap;
	if (room < 0)
		room = 0;
	error = dom_input_file_shown(element, 0, &file->shown);
	if (error != 0)
		return error;
	error = control_file_fit(text, font, &file->shown, room, &shown_width);
	if (error != 0)
		return error;

	/* The button at the left with the name after it; right to left, the button at the right with the name before it. */
	file->button_x = 0;
	file->shown_x = file->button_width + gap;
	if (box->style->direction == CSS_DIRECTION_RTL) {
		file->button_x = width - file->button_width;
		file->shown_x = file->button_x - gap - shown_width;
	}
	file->label_x = file->button_x + lead;

	/* Succeeded: the parts are placed. */
	return 0;
}

/*
 * Cuts a text wider than its room in its middle, keeping as many characters as
 * fit, half from its start and half from its end, around an ellipsis; writes
 * the width of what is left.  An ellipsis stays in a room too narrow for one.
 */
static int
control_file_fit(
	struct text_system *text,
	const struct text_font *font,
	struct wb_units *units,
	layout_unit room,
	layout_unit *width)
{
	struct wb_units joined;
	size_t head;
	size_t tail;
	size_t low;
	size_t high;
	size_t middle;
	int shortened;
	int error;

	/* A very long name keeps only its two ends, so that it is not measured again and again. */
	shortened = 0;
	if (units->length > CONTROL_FILE_UNITS) {
		head = control_file_head(units, CONTROL_FILE_UNITS / 2);
		tail = control_file_tail(units, CONTROL_FILE_UNITS / 2);
		memmove(units->data + head, units->data + units->length - tail, tail * sizeof(units->data[0]));
		units->length = head + tail;
		shortened = 1;
	}

	/* A whole name that fits is shown as it is. */
	error = layout_units_width(text, font, units->data, units->length, width);
	if (error != 0)
		return error;
	if (*width <= room && !shortened)
		return 0;

	/* The most units that fit around the ellipsis, found by halving. */
	wb_units_init(&joined);
	low = 0;
	high = units->length - 1;
	while (low < high) {
		middle = low + (high - low + 1) / 2;
		error = control_file_join(units, middle, &joined);
		if (error == 0)
			error = layout_units_width(text, font, joined.data, joined.length, width);
		if (error != 0) {
			wb_units_release(&joined);
			return error;
		}
		if (*width <= room)
			low = middle;
		else
			high = middle - 1;
	}

	/* The cut name, with its width. */
	error = control_file_join(units, low, &joined);
	if (error == 0)
		error = layout_units_width(text, font, joined.data, joined.length, width);
	if (error != 0) {
		wb_units_release(&joined);
		return error;
	}
	wb_units_release(units);
	*units = joined;

	/* Succeeded: the name fits, or only the ellipsis is left. */
	return 0;
}

/* Writes kept units of a text around an ellipsis: half from its start (one more when odd) and half from its end. */
static int
control_file_join(
	const struct wb_units *units,
	size_t kept,
	struct wb_units *out)
{
	static const uint16_t ellipsis[1] = { 0x2026U };
	size_t head;
	size_t tail;
	int error;

	/* The two ends, neither splitting a pair of surrogates. */
	head = control_file_head(units, kept - kept / 2);
	tail = control_file_tail(units, kept / 2);

	/* The start, the ellipsis and the end. */
	wb_units_clear(out);
	error = wb_units_append(out, units->data, head);
	if (error != 0)
		return error;
	error = wb_units_append(out, ellipsis, 1);
	if (error != 0)
		return error;
	error = wb_units_append(out, units->data + units->length - tail, tail);
	if (error != 0)
		return error;

	/* Succeeded: the joined text is written. */
	return 0;
}

/* Takes a unit off the end of a text's start when it is the first half of a surrogate pair. */
static size_t
control_file_head(
	const struct wb_units *units,
	size_t head)
{
	/* A high surrogate would be left without its low one. */
	if (head > 0 &&
	    units->data[head - 1] >= 0xd800U &&
	    units->data[head - 1] <= 0xdbffU)
		return head - 1;

	/* Succeeded: the start ends between characters. */
	return head;
}

/* Takes a unit off the start of a text's end when it is the second half of a surrogate pair. */
static size_t
control_file_tail(
	const struct wb_units *units,
	size_t tail)
{
	/* A low surrogate would be left without its high one. */
	if (tail > 0 &&
	    units->data[units->length - tail] >= 0xdc00U &&
	    units->data[units->length - tail] <= 0xdfffU)
		return tail - 1;

	/* Succeeded: the end starts between characters. */
	return tail;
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
 * Finds the scroll bar of a list box scrolled to a place (in the layout's
 * units): at the right of its padding box (at the left in a right-to-left
 * box), as tall as the padding box, with an arrow's room at each end and the
 * thumb on the track between.  A box whose rows all fit has no thumb, and
 * neither does one too short for it; scrollbar-width none and an overflow
 * that hides give no bar at all.
 * https://drafts.csswg.org/css-scrollbars-1/#scrollbar-width
 */
void
layout_list_bar(
	const struct layout_box *box,
	layout_unit scrolled,
	struct layout_list_bar *bar)
{
	const struct css_style *style;
	float zoom;
	float end;
	float button;
	float height;
	float content;
	float range;
	float track;
	float length;
	float place;
	int width;

	/* No bar until it is found to have one. */
	memset(bar, 0, sizeof(*bar));
	style = box->style;
	width = control_list_bar_width(style);
	if (width == 0)
		return;
	zoom = style->zoom_eff > 0.0f ? style->zoom_eff : 1.0f;

	/* The bar along the padding box's side, the rows beside it. */
	bar->width = layout_from_px((float)width * zoom);
	bar->x = box->width + box->padding[CSS_RIGHT] - bar->width;
	if (style->direction == CSS_DIRECTION_RTL) {
		bar->x = -box->padding[CSS_LEFT];
		bar->rows_x = bar->width;
	}
	bar->top = -box->padding[CSS_TOP];
	bar->height = box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];

	/* The room of the arrows, and the track the thumb moves on. */
	end = CONTROL_BAR_END;
	button = CONTROL_BAR_BUTTON;
	if (style->scrollbar_width == CSS_SCROLLBAR_THIN) {
		end = CONTROL_BAR_THIN_END;
		button = CONTROL_BAR_THIN_BUTTON;
	}
	bar->button = layout_from_px(button * zoom);
	if (bar->button > bar->height / 2)
		bar->button = bar->height / 2;
	bar->track_at = layout_from_px(end * zoom);
	bar->track = bar->height - 2 * bar->track_at;

	/* The share of the content the box shows, its rows below its padding's top and above its bottom's. */
	height = layout_to_px(bar->height) / zoom;
	content = layout_to_px(box->padding[CSS_TOP] + box->padding[CSS_BOTTOM]) / zoom;
	if (box->list_rows != NULL)
		content += layout_to_px(box->list_rows->total) / zoom;
	track = height - 2.0f * end;
	if (content <= height || track <= 0.0f)
		return;

	/* The thumb, whole pixels long and no shorter than it can be grasped, on the track. */
	length = floorf(track * height / content);
	if (length < CONTROL_BAR_THUMB)
		length = CONTROL_BAR_THUMB;
	if (length > track)
		length = floorf(track);
	range = content - height;
	place = layout_to_px(scrolled) / zoom;
	if (place < 0.0f)
		place = 0.0f;
	if (place > range)
		place = range;
	bar->thumb = layout_from_px(length * zoom);
	bar->thumb_at = bar->track_at + layout_from_px(floorf((track - length) * place / range + 0.5f) * zoom);
}

/* The width of a list box's or a textarea's scroll bar in pixels before its zoom: none for scrollbar-width none or an overflow that hides it. */
static int
control_list_bar_width(
	const struct css_style *style)
{
	/* The properties that take the bar away. */
	if (style->scrollbar_width == CSS_SCROLLBAR_NONE ||
	    style->overflow_y == CSS_OVERFLOW_HIDDEN || style->overflow_y == CSS_OVERFLOW_CLIP)
		return 0;

	/* A thin one, or a whole one. */
	if (style->scrollbar_width == CSS_SCROLLBAR_THIN)
		return CONTROL_BAR_THIN;
	return CONTROL_BAR_WIDTH;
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

/*
 * Places a slider's track and thumb in its content box as laid out, for a value a part of the way (ratio, 0 to 1)
 * from its least to its most.
 */
void
layout_range_place(
	const struct layout_box *box,
	double ratio,
	struct layout_range *range)
{
	layout_unit room;

	/* The slider's length lies along the width, or along the height in a vertical writing mode; a ticked one keeps room beside its track. */
	room = range_tick_room(box);
	if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		range_measure(box, box->width, box->height > room ? box->height - room : box->height, ratio, range);
	} else {
		range_measure(box, box->height, box->width > room ? box->width - room : box->width, ratio, range);
	}
}

/* The room across a slider for the ticks of its datalist, beside the track; 0 without one. */
static layout_unit
range_tick_room(
	const struct layout_box *box)
{
	const struct dom_element *element;

	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	if (dom_input_datalist(element) == NULL)
		return 0;
	return layout_from_px((float)LAYOUT_RANGE_TICK_ROOM * box->style->zoom_eff);
}

/*
 * Lays a slider's track and thumb out as Chromium's boxes of them: the track is a block that fills the slider's
 * length (its margins, min- and max- sizes count, its own length does not) and stands in the middle of its breadth;
 * the thumb is a block at the start of the track, moved along it by the value (its margins do not shorten the way).
 * The theme's thumb is a square whatever its sizes say.  breadth is negative while the slider's own is not known.
 */
static void
range_measure(
	const struct layout_box *box,
	layout_unit length,
	layout_unit breadth,
	double ratio,
	struct layout_range *range)
{
	struct layout_box *track;
	struct layout_box *thumb;
	const struct css_style *flow;
	layout_unit along;
	layout_unit across;
	layout_unit side;
	layout_unit room;
	layout_unit content;
	layout_unit outer;
	layout_unit thumb_near;
	layout_unit basis_x;
	layout_unit basis_y;
	layout_unit move_x;
	layout_unit move_y;
	layout_unit turned_x;
	layout_unit turned_y;
	double share;
	int sized;
	int gone;
	int near_side;
	int far_side;
	int top_side;
	int bottom_side;
	int from_right;

	/* Which way it lies. */
	range->vertical = 0;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		range->vertical = 1;

	/* The end it starts from is the track's, which its rules may turn (the arrow keys keep the slider's). */
	flow = box->style;
	if (box->range_track != NULL)
		flow = box->range_track->style;
	range->reversed = layout_range_reversed(flow);
	from_right = 0;
	if (box->style->writing_mode == CSS_WRITING_VERTICAL_RL)
		from_right = 1;

	/* The sides along it and across it. */
	near_side = range->vertical ? CSS_TOP : CSS_LEFT;
	far_side = range->vertical ? CSS_BOTTOM : CSS_RIGHT;
	top_side = range->vertical ? CSS_LEFT : CSS_TOP;
	bottom_side = range->vertical ? CSS_RIGHT : CSS_BOTTOM;

	/* A track some rule takes out holds no thumb either and gives the slider no thickness (the theme paints its own). */
	gone = 0;
	if (box->range_track != NULL && box->range_track->style->display == CSS_DISPLAY_NONE)
		gone = 1;

	/* The track starts as nothing, with the edges its rules give it. */
	track = &range->track;
	thumb = &range->thumb;
	memset(track, 0, sizeof(*track));
	memset(thumb, 0, sizeof(*thumb));
	if (box->range_track != NULL && !gone) {
		*track = *box->range_track;
		range_model(track, length);
	}

	/* The track's length is all of the slider's but its margins. */
	(void)range_part_size(track, range->vertical, length, length - track->margin[near_side] - track->margin[far_side], 0);
	content = track->width;
	if (range->vertical)
		content = track->height;

	/* A thumb some rule takes out is none; one the slider and its rules leave the theme is the theme's. */
	range->has_thumb = 1;
	if (gone)
		range->has_thumb = 0;
	range->native_thumb = 1;
	if (box->range_thumb != NULL) {
		if (box->range_thumb->style->display == CSS_DISPLAY_NONE)
			range->has_thumb = 0;
		if (box->style->appearance == CSS_APPEARANCE_NONE && box->range_thumb->style->appearance == CSS_APPEARANCE_NONE)
			range->native_thumb = 0;
	}

	/* The thumb's edges are its rules'. */
	if (range->has_thumb && box->range_thumb != NULL) {
		*thumb = *box->range_thumb;
		range_model(thumb, content);
	}

	/* A part of the track's thickness has a basis only when the track's style gives it one. */
	sized = range_part_size(track, !range->vertical, breadth, 0, 1);
	room = -1;
	if (sized) {
		room = track->height;
		if (range->vertical)
			room = track->width;
	}

	/* Its sizes: the theme's square, which has no edges, or a block's. */
	if (range->has_thumb && range->native_thumb) {
		side = layout_from_px((float)LAYOUT_RANGE_THUMB * box->style->zoom_eff);
		memset(thumb->border, 0, sizeof(thumb->border));
		memset(thumb->padding, 0, sizeof(thumb->padding));
		thumb->width = side;
		thumb->height = side;
	} else if (range->has_thumb) {
		range_thumb_size(thumb, range->vertical, content, room);
	}

	/* The percentages of the thumb's offsets are of the track's content: along it always, across it with that basis. */
	basis_x = content;
	basis_y = room;
	if (range->vertical) {
		basis_x = room;
		basis_y = content;
	}

	/* The thumb's margin box across, never below nothing. */
	side = 0;
	if (range->has_thumb)
		side = range_across(thumb, range->vertical, 1);
	if (side < 0)
		side = 0;

	/* The track is as thick as that and its own edges, unless its style says otherwise. */
	side += track->border[top_side] + track->padding[top_side] + track->padding[bottom_side] + track->border[bottom_side];

	/* Its aspect-ratio makes it thicker from its length, but not thinner than what it holds. */
	if (track->style != NULL && track->style->aspect_ratio > 0.0f) {
		outer = range_ratio_size(track, !range->vertical, track->style->aspect_ratio);
		if (outer > side)
			side = outer;
	}
	(void)range_part_size(track, !range->vertical, breadth, side, 1);

	/* The track's place along the slider: its margin at the end the slider starts from. */
	along = track->margin[near_side];
	if (range->reversed) {
		outer = range_across(track, !range->vertical, 0);
		along = length - track->margin[far_side] - outer;
	}

	/* Across, it stands in the middle. */
	outer = range_across(track, range->vertical, 1);
	across = (breadth - outer) / 2 + track->margin[top_side];
	track->x = range->vertical ? across : along;
	track->y = range->vertical ? along : across;

	/* The thumb's way is the track's content less the thumb's border box. */
	range->travel = 0;
	if (range->has_thumb) {
		outer = range_across(thumb, !range->vertical, 0);
		range->travel = content - outer;
	}

	/* It starts at the content box of the track, after the thumb's own margin at the end the slider starts from. */
	thumb_near = thumb->margin[near_side];
	if (range->reversed)
		thumb_near = -thumb->margin[far_side];
	range->from = along + track->border[near_side] + track->padding[near_side] + thumb_near;

	/* The value moves it from there. */
	share = ratio;
	if (range->reversed)
		share = 1.0 - ratio;
	along = range->from + (layout_unit)((double)range->travel * share);

	/* Its place across, from the side the track's blocks start at. */
	across += track->border[top_side] + track->padding[top_side];
	if (from_right) {
		outer = range_across(thumb, range->vertical, 0);
		room = track->height;
		if (range->vertical)
			room = track->width;
		across += room - thumb->margin[bottom_side] - outer;
	} else {
		across += thumb->margin[top_side];
	}

	/* The thumb's place on the two axes. */
	thumb->x = range->vertical ? across : along;
	thumb->y = range->vertical ? along : across;

	/* A relative position moves it from there. */
	range_offset(thumb, flow, basis_x, basis_y, &move_x, &move_y);
	thumb->x += move_x;
	thumb->y += move_y;

	/* One on the track moves the track and all it holds, of the slider's content box. */
	basis_x = length;
	basis_y = breadth;
	if (range->vertical) {
		basis_x = breadth;
		basis_y = length;
	}
	range_offset(track, box->style, basis_x, basis_y, &move_x, &move_y);

	/* So does the translation of its transform, after its position. */
	range_translation(track, &turned_x, &turned_y);
	move_x += turned_x;
	move_y += turned_y;
	track->x += move_x;
	track->y += move_y;
	thumb->x += move_x;
	thumb->y += move_y;

	/* The way the value is read on moves with the track. */
	if (range->vertical) {
		range->from += move_y;
	} else {
		range->from += move_x;
	}

	/* The thumb's own translation moves it alone: a press is on it where it shows, and the value is read along its way. */
	range_translation(thumb, &range->moved_x, &range->moved_y);
	thumb->x += range->moved_x;
	thumb->y += range->moved_y;
}

/* Gives how far (in *x and *y) the translation of a transform moves a slider's track or thumb. */
static void
range_translation(
	const struct layout_box *part,
	layout_unit *x,
	layout_unit *y)
{
	struct css_matrix matrix;
	layout_unit width;
	layout_unit height;

	/* Only one with a style that has a transform moves. */
	*x = 0;
	*y = 0;
	if (part->style == NULL || (part->style->transform_op_count == 0 && part->style->transform_own == 0))
		return;

	/* The percentages of a translation are of its border box. */
	width = range_across(part, 1, 0);
	height = range_across(part, 0, 0);
	css_transform_own_matrix(part->style, layout_to_px(width), layout_to_px(height), &matrix);
	*x = range_limit(layout_from_px(matrix.e));
	*y = range_limit(layout_from_px(matrix.f));
}

/*
 * Gives how far (in *x and *y) the offsets of a relative position move a slider's track or thumb.  containing is the
 * style of its containing block, which says which of two opposite offsets wins; basis_x and basis_y are what their
 * percentages are of (negative: not known, and such an offset does nothing).
 */
static void
range_offset(
	const struct layout_box *part,
	const struct css_style *containing,
	layout_unit basis_x,
	layout_unit basis_y,
	layout_unit *x,
	layout_unit *y)
{
	const struct css_length *inset;
	int far_wins;

	/* Only a positioned one with a style moves. */
	*x = 0;
	*y = 0;
	if (part->style == NULL || part->style->position != CSS_POSITION_RELATIVE)
		return;
	inset = part->style->offset;

	/* Across the page the left offset wins, unless the containing block's lines or blocks start at its right. */
	far_wins = 0;
	if (containing->writing_mode == CSS_WRITING_HORIZONTAL_TB && containing->direction == CSS_DIRECTION_RTL)
		far_wins = 1;
	if (containing->writing_mode == CSS_WRITING_VERTICAL_RL)
		far_wins = 1;
	*x = range_inset(&inset[CSS_LEFT], &inset[CSS_RIGHT], basis_x, far_wins);

	/* Down the page the top one does, unless the containing block's lines run up it. */
	far_wins = 0;
	if (containing->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		far_wins = layout_range_reversed(containing);
	*y = range_inset(&inset[CSS_TOP], &inset[CSS_BOTTOM], basis_y, far_wins);
}

/*
 * Gives the move one pair of opposite offsets makes: the near one (left or top) toward the far side, the far one back.
 * far_wins says which counts when both are given.
 */
static layout_unit
range_inset(
	const struct css_length *near,
	const struct css_length *far,
	layout_unit basis,
	int far_wins)
{
	layout_unit toward;
	layout_unit back;
	int known_near;
	int known_far;

	/* What the two come to. */
	known_near = range_inset_length(near, basis, &toward);
	known_far = range_inset_length(far, basis, &back);

	/* The far one counts alone, or over the near one when it wins. */
	if (known_far && (far_wins || !known_near))
		return -back;
	if (known_near)
		return toward;

	/* Neither moves it. */
	return 0;
}

/* Gives an offset's length in *value (0 when it gives none), and tells whether it gives one. */
static int
range_inset_length(
	const struct css_length *inset,
	layout_unit basis,
	layout_unit *value)
{
	int relative;

	/* Pixels, or a part of a known basis. */
	*value = 0;
	if (inset->unit == CSS_UNIT_PX) {
		*value = range_limit(layout_from_px(inset->value));
		return 1;
	}
	relative = css_length_relative(inset);
	if (relative && basis >= 0) {
		*value = range_limit(layout_length_percent(basis, inset));
		return 1;
	}

	/* auto, or a part of what is not known. */
	return 0;
}

/*
 * Gives a slider's track or thumb its content size on one axis (axis 0: its width, 1: its height) from its style:
 * whole is what its percentages are of (negative: not known), natural the border box's size when the style gives none
 * (at least its edges).  sized is 0 for a track along the slider, whose own length does not count, but its limits do.
 * Reports whether the style gave the size.
 */
static int
range_part_size(
	struct layout_box *part,
	int axis,
	layout_unit whole,
	layout_unit natural,
	int sized)
{
	const struct css_length *given[3];
	layout_unit sizes[3];
	layout_unit frame;
	layout_unit size;
	int known[3];
	int relative;
	int index;

	/* Its edges on the axis. */
	if (axis == 0) {
		frame = part->border[CSS_LEFT] + part->padding[CSS_LEFT] + part->padding[CSS_RIGHT] + part->border[CSS_RIGHT];
	} else {
		frame = part->border[CSS_TOP] + part->padding[CSS_TOP] + part->padding[CSS_BOTTOM] + part->border[CSS_BOTTOM];
	}
	size = natural;
	known[0] = 0;

	/* The size, the most and the least its style gives, each as a border box's. */
	if (part->style != NULL) {
		given[0] = axis == 0 ? &part->style->width : &part->style->height;
		given[1] = axis == 0 ? &part->style->max_width : &part->style->max_height;
		given[2] = axis == 0 ? &part->style->min_width : &part->style->min_height;
		for (index = 0; index < 3; index++) {
			/* A length of pixels, a percentage of a known whole, or nothing. */
			known[index] = 1;
			sizes[index] = 0;
			relative = css_length_relative(given[index]);
			if (given[index]->unit == CSS_UNIT_PX) {
				sizes[index] = layout_from_px(given[index]->value);
			} else if (relative && whole >= 0) {
				sizes[index] = layout_length_percent(whole, given[index]);
			} else {
				known[index] = 0;
			}
			sizes[index] = range_limit(sizes[index]);

			/* A size of a content box grows by the edges. */
			if (known[index] && part->style->box_sizing != CSS_BOX_SIZING_BORDER)
				sizes[index] += frame;
		}

		/* A track's length is not its style's to give. */
		if (!sized)
			known[0] = 0;

		/* The size within the most and the least. */
		if (known[0])
			size = sizes[0];
		if (known[1] && size > sizes[1])
			size = sizes[1];
		if (known[2] && size < sizes[2])
			size = sizes[2];
	}

	/* What is left inside its edges. */
	size -= frame;
	if (size < 0)
		size = 0;
	if (axis == 0) {
		part->width = size;
	} else {
		part->height = size;
	}

	/* Reports whether the style gave the size. */
	return known[0];
}

/*
 * Gives a slider's thumb its content sizes: along the slider it fills the track's content (content) when its style gives
 * no size, across it is what its style gives of the track's thickness (room, negative when that is not known).  With an
 * aspect-ratio, a size the style does not give comes from the other one.
 */
static void
range_thumb_size(
	struct layout_box *thumb,
	int vertical,
	layout_unit content,
	layout_unit room)
{
	const struct css_length *given;
	const struct css_length *most;
	layout_unit natural;
	layout_unit derived;
	layout_unit used;
	float ratio;
	int along_axis;
	int across_axis;
	int known_along;
	int known_across;
	int intrinsic;

	/* Which of its axes lies along the slider. */
	along_axis = 0;
	across_axis = 1;
	if (vertical) {
		along_axis = 1;
		across_axis = 0;
	}
	ratio = thumb->style->aspect_ratio;

	/* Along, it fills the track less its margins; a size of its content (it holds none) leaves only its edges. */
	if (vertical) {
		natural = content - thumb->margin[CSS_TOP] - thumb->margin[CSS_BOTTOM];
		given = &thumb->style->height;
		most = &thumb->style->max_height;
	} else {
		natural = content - thumb->margin[CSS_LEFT] - thumb->margin[CSS_RIGHT];
		given = &thumb->style->width;
		most = &thumb->style->max_width;
	}
	intrinsic = range_intrinsic(given);
	if (intrinsic)
		natural = 0;
	known_along = range_part_size(thumb, along_axis, content, natural, 1);

	/* So does the most it may be of its content, unless a ratio gives the content a size. */
	intrinsic = range_intrinsic(most);
	if (intrinsic && ratio <= 0.0f)
		(void)range_part_size(thumb, along_axis, content, 0, 0);

	/* Across, it is what its style says, or as thick as its edges. */
	known_across = range_part_size(thumb, across_axis, room, 0, 1);
	if (ratio <= 0.0f)
		return;

	/* A ratio gives the size along from a given one across. */
	if (!known_along && known_across) {
		derived = range_ratio_size(thumb, along_axis, ratio);
		(void)range_part_size(thumb, along_axis, content, derived, 1);
		return;
	}
	if (known_across)
		return;

	/* Or the size across from the one along, held within its limits. */
	derived = range_ratio_size(thumb, across_axis, ratio);
	(void)range_part_size(thumb, across_axis, room, derived, 1);
	if (known_along)
		return;

	/* A limit that held the size across holds the filled size along with it. */
	used = range_across(thumb, vertical, 0);
	if (used == derived)
		return;
	derived = range_ratio_size(thumb, along_axis, ratio);
	(void)range_part_size(thumb, along_axis, content, derived, 1);
}

/*
 * Gives the border box's size on one axis (axis 0: the width, 1: the height) that an aspect-ratio (the width over the
 * height) makes of the part's size on the other, between the boxes its box-sizing names.
 */
static layout_unit
range_ratio_size(
	const struct layout_box *part,
	int axis,
	float ratio)
{
	layout_unit frame_x;
	layout_unit frame_y;
	layout_unit other;
	double size;

	/* The edges on the two axes. */
	frame_x = part->border[CSS_LEFT] + part->padding[CSS_LEFT] + part->padding[CSS_RIGHT] + part->border[CSS_RIGHT];
	frame_y = part->border[CSS_TOP] + part->padding[CSS_TOP] + part->padding[CSS_BOTTOM] + part->border[CSS_BOTTOM];

	/* The other axis's size, with its edges for a ratio of border boxes. */
	other = part->width;
	if (axis == 0)
		other = part->height;
	if (part->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		if (axis == 0) {
			other += frame_y;
		} else {
			other += frame_x;
		}
	}

	/* The ratio of it, within the limit. */
	if (axis == 0) {
		size = (double)other * (double)ratio;
	} else {
		size = (double)other / (double)ratio;
	}
	if (size > (double)CONTROL_RANGE_LIMIT)
		size = (double)CONTROL_RANGE_LIMIT;

	/* A ratio of content boxes leaves the edges to add. */
	if (part->style->box_sizing != CSS_BOX_SIZING_BORDER) {
		if (axis == 0) {
			size += (double)frame_x;
		} else {
			size += (double)frame_y;
		}
	}

	/* Reports the border box's size. */
	return (layout_unit)size;
}

/* Tells whether a length asks for the size of the content (max-content, min-content or fit-content). */
static int
range_intrinsic(
	const struct css_length *length)
{
	/* Any of the three. */
	if (length->unit == CSS_UNIT_MAX_CONTENT)
		return 1;
	if (length->unit == CSS_UNIT_MIN_CONTENT)
		return 1;
	if (length->unit == CSS_UNIT_FIT_CONTENT)
		return 1;

	/* Any other length. */
	return 0;
}

/* Gives a slider's track or thumb its edges, against a containing block of a width, each within the limit. */
static void
range_model(
	struct layout_box *part,
	layout_unit whole)
{
	int side;

	/* Its margins, borders and paddings as a block's, held to where their sums fit. */
	layout_box_model(part, whole);
	for (side = 0; side < 4; side++) {
		part->margin[side] = range_limit(part->margin[side]);
		part->border[side] = range_limit(part->border[side]);
		part->padding[side] = range_limit(part->padding[side]);
	}
}

/* Holds a length of a slider's track or thumb within the limit, on both sides of zero. */
static layout_unit
range_limit(
	layout_unit value)
{
	/* Neither past it nor past its negative. */
	if (value > CONTROL_RANGE_LIMIT)
		return CONTROL_RANGE_LIMIT;
	if (value < -CONTROL_RANGE_LIMIT)
		return -CONTROL_RANGE_LIMIT;

	/* Within it as it is. */
	return value;
}

/* Reports how wide (across not 0) or how tall a slider's track or thumb is, its border box or its margin box. */
static layout_unit
range_across(
	const struct layout_box *part,
	int across,
	int margins)
{
	layout_unit size;

	/* The content with its edges, and the margins when asked, on the axis asked. */
	if (across) {
		size = part->border[CSS_LEFT] + part->padding[CSS_LEFT] + part->width + part->padding[CSS_RIGHT] + part->border[CSS_RIGHT];
		if (margins)
			size += part->margin[CSS_LEFT] + part->margin[CSS_RIGHT];
	} else {
		size = part->border[CSS_TOP] + part->padding[CSS_TOP] + part->height + part->padding[CSS_BOTTOM] + part->border[CSS_BOTTOM];
		if (margins)
			size += part->margin[CSS_TOP] + part->margin[CSS_BOTTOM];
	}

	/* Reports the size. */
	return size;
}

/* Measures a control's line under its style's line-height, as a normal line, or as one font height, as kind says. */
static int
control_line(
	const struct layout_tree *tree,
	const struct css_style *style,
	int kind,
	layout_unit *line,
	layout_unit *ascent)
{
	struct text_font font;
	struct text_metrics metrics;
	layout_unit height;
	layout_unit content;
	int error;

	/* The style's font, as the page's other text picks it (web fonts first). */
	layout_font_of(tree, style, &font);

	/* Its measures. */
	error = text_font_metrics(tree->text, &font, &metrics);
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
 * Measures the advance of a run of UTF-16 text in a font, in layout units, as
 * the walk over its glyphs draws it (an emoji sequence is one picture).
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
	struct text_shape_walk walk;
	struct text_shaped shaped;
	layout_unit letter;
	int more;
	int error;

	/* Each glyph's advance, plus letter-spacing once per grapheme cluster. */
	*width = 0;
	letter = (layout_unit)font->letter;
	text_shape_begin(&walk, text, font, units, length, 0, length, layout_shape_joins(letter, 0));
	for (more = text_shape_next(&walk, &shaped);
	     more > 0;
	     more = text_shape_next(&walk, &shaped)) {
		error = text_shaped_glyph(&walk, &shaped, &glyph);
		if (error != 0)
			return error;
		*width = layout_pen_advance(*width, (layout_unit)glyph.advance_units);

		/* Adds the cluster's trailing letter-spacing at its first glyph. */
		if (letter != 0 && shaped.starts)
			*width = layout_pen_advance(*width, letter);
	}

	/* Succeeded: the run's width. */
	return 0;
}

/*
 * Starts a walk over the line from start to end of the text a control shows.
 *
 * The units are the whole text shown (length of them), so that the letters at
 * the line's ends and at the places asked for take the forms their neighbours
 * give them, as they are drawn.  The text, the font and the text system are
 * kept by their pointers and must outlive the walk.
 */
void
layout_units_begin(
	struct layout_units_walk *walk,
	struct text_system *text,
	const struct text_font *font,
	const uint16_t *units,
	size_t length,
	size_t start,
	size_t end)
{
	/* Stands at the line's start, with no glyph read or held. */
	walk->pen = 0;
	walk->seen = 0;
	walk->held = 0;
	walk->offset = 0;
	walk->units = 0;
	walk->advance = 0;

	/* The glyphs of the line, as the drawing walks them. */
	text_shape_begin(&walk->shape, text, font, units, length, start, end, layout_shape_joins((layout_unit)font->letter, 0));

	/* An opening mark that heads the line stays whole, whatever ends the line before it. */
	walk->shape.beside.head = TEXT_HEAD_WHOLE;
}

/*
 * Measures how far from the line's start a place of a walk's text is drawn.
 *
 * The place must not be before the one asked for last.  One inside a glyph
 * that draws several characters (a lam and alef) takes its share of the
 * glyph's advance; one past the line's end stands at its end.
 */
int
layout_units_to(
	struct layout_units_walk *walk,
	size_t place,
	layout_unit *x)
{
	struct text_glyph glyph;
	struct text_shaped shaped;
	layout_unit letter;
	layout_unit share;
	int more;
	int tail;
	int error;

	/* Nothing is measured until the glyphs before the place are passed. */
	*x = 0;
	letter = (layout_unit)walk->shape.font->letter;

	/* Passes each glyph that ends at or before the place; the one that does not stays held for the next place. */
	for (;;) {
		/* A glyph is read only when none is left from the place before. */
		if (!walk->held) {
			/* The next glyph of the line, when there is one. */
			more = text_shape_next(&walk->shape, &shaped);
			if (more == 0) {
				/* Trailing letter-spacing follows the last cluster at the end of the line. */
				if (letter != 0 && walk->seen) {
					walk->pen = layout_pen_advance(walk->pen, letter);
					walk->seen = 0;
				}

				/* Stops at the end of the line. */
				break;
			}

			/* A new cluster finishes the preceding one, whose letter-spacing precedes this glyph. */
			if (letter != 0 && walk->seen && shaped.starts)
				walk->pen = layout_pen_advance(walk->pen, letter);

			/* Holds this glyph until a requested place moves past it. */
			walk->seen = 1;
			walk->held = 1;
			walk->offset = shaped.offset;
			walk->units = shaped.units;
			walk->advance = 0;

			/* Its advance, with those of the glyphs drawn for the same characters. */
			do {
				error = text_shaped_glyph(&walk->shape, &shaped, &glyph);
				if (error != 0)
					return error;
				walk->advance += (layout_unit)glyph.advance_units;

				/* A part of a sign drawn after the consonant follows this glyph. */
				tail = shaped.tail;
				if (tail)
					more = text_shape_next(&walk->shape, &shaped);
			} while (more > 0 && tail);
		}

		/* A glyph that reaches past the place is where the place stands. */
		if (walk->offset + walk->units > place)
			break;

		/* The pen moves past the glyph, which is let go. */
		walk->pen = layout_pen_advance(walk->pen, walk->advance);
		walk->held = 0;
	}

	/* A place inside the glyph held takes its share of the glyph's advance. */
	share = 0;
	if (walk->held && place > walk->offset)
		share = walk->advance * (layout_unit)(place - walk->offset) / (layout_unit)walk->units;
	*x = walk->pen + share;

	/* Succeeded: the place is measured. */
	return 0;
}

/*
 * Measures how far from its line's start one place of the text a control
 * shows is drawn (the arguments are layout_units_begin's).
 */
int
layout_units_place(
	struct text_system *text,
	const struct text_font *font,
	const uint16_t *units,
	size_t length,
	size_t start,
	size_t end,
	size_t place,
	layout_unit *x)
{
	struct layout_units_walk walk;
	int error;

	/* Walks the line up to the place. */
	layout_units_begin(&walk, text, font, units, length, start, end);
	error = layout_units_to(&walk, place, x);
	if (error != 0)
		return error;

	/* Succeeded: the place is measured. */
	return 0;
}

/*
 * Lays out the line from start to end of the text a control shows, for a control of the direction rtl: its runs in the
 * order they show from the left, with their places and widths.  The arguments are layout_units_begin's; the line keeps
 * the text, font and text system by their pointers, and layout_units_line_end frees what it holds.
 */
int
layout_units_line_begin(
	struct layout_units_line *line,
	struct text_system *text,
	const struct text_font *font,
	const uint16_t *units,
	size_t length,
	size_t start,
	size_t end,
	int rtl)
{
	struct layout_units_walk walk;
	struct layout_bidi_run *runs;
	struct layout_units_run **order;
	struct layout_units_run *run;
	layout_unit reached;
	layout_unit place;
	layout_unit pen;
	size_t count;
	size_t index;
	size_t solid;
	int space;
	int error;

	/* The line, and its runs. */
	memset(line, 0, sizeof(*line));
	line->text = text;
	line->font = font;
	line->units = units;
	line->length = length;
	line->start = start;
	line->end = end;
	line->rtl = rtl;
	line->runs = &line->one;
	line->count = 1;
	line->one.start = start;
	line->one.end = end;
	error = layout_bidi_runs(units, length, start, end, rtl, &runs, &count);
	if (error != 0)
		return error;

	/* A line of one run keeps it in itself. */
	if (count > 1) {
		line->runs = malloc(count * sizeof(*line->runs));
		if (line->runs == NULL) {
			line->runs = &line->one;
			free(runs);
			return ENOMEM;
		}
		line->count = count;
	}
	for (index = 0; index < count; index++) {
		line->runs[index].start = runs[index].start;
		line->runs[index].end = runs[index].end;
		line->runs[index].level = runs[index].level;
	}
	free(runs);

	/* The runs in the order of the text, which one walk measures them in. */
	order = malloc(line->count * sizeof(*order));
	if (order == NULL) {
		layout_units_line_end(line);
		return ENOMEM;
	}
	for (index = 0; index < line->count; index++)
		order[index] = &line->runs[index];
	qsort(order, line->count, sizeof(*order), control_run_order);
	layout_units_begin(&walk, text, font, units, length, start, end);
	reached = 0;
	for (index = 0; index < line->count; index++) {
		run = order[index];
		error = layout_units_to(&walk, run->end, &place);
		if (error != 0) {
			free(order);
			layout_units_line_end(line);
			return error;
		}
		run->width = place - reached;
		reached = place;
	}
	free(order);

	/* Each stands after the one that shows before it. */
	pen = 0;
	for (index = 0; index < line->count; index++) {
		line->runs[index].x = pen;
		pen += line->runs[index].width;
	}
	line->width = pen;

	/* How wide the white space that ends the line is. */
	solid = end;
	while (solid > start) {
		space = text_is_space(units[solid - 1U]);
		if (!space)
			break;
		solid--;
	}
	if (solid < end) {
		error = layout_units_place(text, font, units, length, start, end, solid, &place);
		if (error != 0) {
			layout_units_line_end(line);
			return error;
		}
		line->hang = line->width - place;
	}

	/* Succeeded: the line is laid out. */
	return 0;
}

/* Frees what a line holds. */
void
layout_units_line_end(
	struct layout_units_line *line)
{
	/* A line of one run holds nothing of its own. */
	if (line->runs != &line->one)
		free(line->runs);
	line->runs = &line->one;
	line->count = 0;
}

/*
 * Tells how far from a line's left a caret at a place of it stands: at the end of the character before it or the start
 * of the one after it, whichever's run has the lower level (the one before at equal levels).  Before the line's start
 * and past its end stands the control's own direction.
 */
int
layout_units_line_x(
	const struct layout_units_line *line,
	size_t place,
	layout_unit *x)
{
	const struct layout_units_run *before;
	const struct layout_units_run *after;
	const struct layout_units_run *run;
	size_t index;
	int before_level;
	int after_level;
	int error;

	/* A place outside the line stands at its end. */
	if (place < line->start)
		place = line->start;
	if (place > line->end)
		place = line->end;

	/* The runs of the characters before and after the place. */
	before = NULL;
	after = NULL;
	for (index = 0; index < line->count; index++) {
		run = &line->runs[index];
		if (run->start < place && place <= run->end)
			before = run;
		if (run->start <= place && place < run->end)
			after = run;
	}

	/* Outside the line, the level is that of the control's direction. */
	before_level = line->rtl != 0;
	if (before != NULL)
		before_level = before->level;
	after_level = line->rtl != 0;
	if (after != NULL)
		after_level = after->level;

	/* The side of the lower level; outside, the side of the line where its direction starts or ends. */
	if (before_level <= after_level) {
		run = before;
		*x = 0;
		if (line->rtl)
			*x = line->width;
	} else {
		run = after;
		*x = line->width;
		if (line->rtl)
			*x = 0;
	}
	if (run == NULL)
		return 0;

	/* The place in that run. */
	error = control_run_x(line, run, place, x);
	if (error != 0)
		return error;

	/* Succeeded: the caret's place is measured. */
	return 0;
}

/*
 * Tells the left and right, from a line's left, of what a run of it shows of the places from from to to; they are
 * equal when the run has none of them.
 */
int
layout_units_run_span(
	const struct layout_units_line *line,
	size_t run,
	size_t from,
	size_t to,
	layout_unit *left,
	layout_unit *right)
{
	const struct layout_units_run *span;
	struct layout_units_walk walk;
	layout_unit begin;
	layout_unit finish;
	int error;

	/* The part of the run in the range. */
	span = &line->runs[run];
	*left = 0;
	*right = 0;
	if (from < span->start)
		from = span->start;
	if (to > span->end)
		to = span->end;
	if (from >= to)
		return 0;

	/* Where the part starts and ends from the run's start. */
	layout_units_begin(&walk, line->text, line->font, line->units, line->length, span->start, span->end);
	error = layout_units_to(&walk, from, &begin);
	if (error != 0)
		return error;
	error = layout_units_to(&walk, to, &finish);
	if (error != 0)
		return error;

	/* A run at an odd level runs from its right. */
	if (span->level & 1) {
		*left = span->x + span->width - finish;
		*right = span->x + span->width - begin;
	} else {
		*left = span->x + begin;
		*right = span->x + finish;
	}

	/* Succeeded: the part is measured. */
	return 0;
}

/* Finds the run of a line that x, from the line's left, is on; the end run when it is past the line. */
size_t
layout_units_line_run(
	const struct layout_units_line *line,
	layout_unit x)
{
	size_t index;

	/* The first run that reaches past x. */
	for (index = 0; index + 1U < line->count; index++) {
		if (x < line->runs[index].x + line->runs[index].width)
			break;
	}
	return index;
}

/*
 * Tells the place a run's left edge (or its right one) stands for: that of the side of the lower level, the run or what
 * is beside it (outside the line, the control's direction), so that a caret drawn there is at that edge.
 */
size_t
layout_units_line_edge(
	const struct layout_units_line *line,
	size_t run,
	int right)
{
	const struct layout_units_run *own;
	const struct layout_units_run *beside;
	size_t place;
	size_t other;
	int turned;
	int level;
	int base;

	/* The run's place at that edge: its end at the right of a run from the left, its start at the right of a turned one. */
	own = &line->runs[run];
	turned = own->level & 1;
	place = own->start;
	if (turned != (right != 0))
		place = own->end;

	/* What is beside it there, and its place at the edge they share. */
	beside = NULL;
	if (right && run + 1U < line->count)
		beside = &line->runs[run + 1U];
	if (!right && run > 0)
		beside = &line->runs[run - 1U];
	if (beside != NULL) {
		level = beside->level;
		turned = beside->level & 1;
		other = beside->start;
		if (turned != (right == 0))
			other = beside->end;
	} else {
		base = line->rtl != 0;
		level = base;
		other = line->start;
		if (base != (right != 0))
			other = line->end;
	}

	/* The lower level's place; the run's at equal levels. */
	if (level < own->level)
		return other;
	return place;
}

/*
 * Tells whether a control's line runs from the right: by the first strong character of the paragraph of its text that
 * holds start when its dir is auto (left to right when there is none), else by its direction.  An empty field's text is
 * passed empty, so that its placeholder gives it no direction.
 */
int
layout_control_rtl(
	const struct dom_element *element,
	const struct css_style *style,
	const uint16_t *units,
	size_t length,
	size_t start)
{
	uint32_t code_point;
	size_t offset;
	size_t used;
	int automatic;
	int class;

	automatic = control_dir_auto(element);
	if (!automatic)
		return style->direction == CSS_DIRECTION_RTL;

	/* The paragraph that holds start, from its first character. */
	while (start > 0 && units[start - 1U] != 0x0aU)
		start--;
	for (offset = start; offset < length && units[offset] != 0x0aU; offset += used) {
		used = wb_utf16_decode(units + offset, length - offset, &code_point);
		class = wb_bidi_class(code_point);
		if (class == WB_BIDI_RIGHT)
			return 1;
		if (class == WB_BIDI_LEFT)
			return 0;
	}
	return 0;
}

/*
 * Tells how far from the left of a control's content box (room wide) its line (width wide, its last hang of it white
 * space) starts, by text-align (text-align-last when the line is a last one, which no wrap ends: last) and the direction
 * rtl; indent is the text's indent, at the line's start.  A line too wide for the box shows its start.
 */
layout_unit
layout_control_lead(
	const struct css_style *style,
	int rtl,
	layout_unit room,
	layout_unit indent,
	layout_unit width,
	layout_unit hang,
	int last)
{
	layout_unit solid;
	layout_unit lead;
	int align;

	/* Aligns a negative text advance (large negative letter-spacing) as zero width. */
	if (width < 0)
		width = 0;

	/* Clamps negative hanging whitespace width to zero as well. */
	if (hang < 0)
		hang = 0;

	/* Computes the solid line width after subtracting trailing hanging whitespace. */
	align = css_text_align_value(style, last);
	solid = width - hang;
	if (solid < 0)
		solid = 0;

	/* A line wider than its room starts at the start of its direction. */
	if (indent + solid > room) {
		if (rtl)
			return room - indent - width;
		return indent;
	}

	/* At the right. */
	if (align == CSS_TEXT_ALIGN_RIGHT ||
	    (!rtl && align == CSS_TEXT_ALIGN_END) ||
	    (rtl && (align == CSS_TEXT_ALIGN_START || align == CSS_TEXT_ALIGN_JUSTIFY))) {
		if (rtl)
			return room - indent - width;
		return room - solid;
	}

	/* In the middle. */
	if (align == CSS_TEXT_ALIGN_CENTER) {
		lead = indent + (room - indent - solid) / 2;
		if (rtl)
			lead -= hang;
		return lead;
	}

	/* At the left. */
	if (rtl)
		return -hang;
	return indent;
}

/*
 * Tells how far from the left of a textarea's content box (room wide) the line of one of its rows starts, by
 * text-align and the row's direction; the white space that ends a wrapped row (soft) hangs past it.  A row too wide
 * for a textarea that does not wrap starts at the left, from where it scrolls.
 */
layout_unit
layout_control_row_lead(
	const struct css_style *style,
	const struct layout_units_line *line,
	layout_unit room,
	int soft,
	int wraps)
{
	layout_unit hang;

	/* Scrolling cannot reach left of the box. */
	if (!wraps && line->width > room)
		return 0;

	/* Placed as a field's line is, with no indent. */
	hang = 0;
	if (soft)
		hang = line->hang;
	return layout_control_lead(style, line->rtl, room, 0, line->width, hang, !soft);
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

/* Notes which side of its row a label is at, and what it is indented by (a percentage has nothing to be of), from its own style. */
static void
list_row_side(
	struct layout_list_row *row,
	const struct css_style *style)
{
	/* The label is the one line there is, so the last. */
	row->align = css_text_align_line(style, 1);
	row->rtl = style->direction == CSS_DIRECTION_RTL;
	row->indent = 0;
	if (style->text_indent.unit == CSS_UNIT_PX)
		row->indent = layout_from_px(style->text_indent.value);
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

/* Whether an element's dir attribute is auto, in any case. */
static int
control_dir_auto(
	const struct dom_element *element)
{
	static const char keyword[] = "auto";
	struct vm_string *value;
	size_t index;
	uint16_t unit;

	value = dom_attribute_ascii(element, "dir");
	if (value == NULL || value->length != sizeof(keyword) - 1U)
		return 0;

	/* Each letter, folded to lower case. */
	for (index = 0; index < value->length; index++) {
		unit = vm_string_at(value, index);
		if (unit >= 'A' && unit <= 'Z')
			unit = (uint16_t)(unit - 'A' + 'a');
		if (unit != (uint16_t)keyword[index])
			return 0;
	}
	return 1;
}

/* Orders two runs of a line by where they are in its text. */
static int
control_run_order(
	const void *left,
	const void *right)
{
	const struct layout_units_run *first;
	const struct layout_units_run *second;

	first = *(const struct layout_units_run *const *)left;
	second = *(const struct layout_units_run *const *)right;
	if (first->start < second->start)
		return -1;
	if (first->start > second->start)
		return 1;
	return 0;
}

/* Tells how far from its line's left a place of a run stands. */
static int
control_run_x(
	const struct layout_units_line *line,
	const struct layout_units_run *run,
	size_t place,
	layout_unit *x)
{
	layout_unit reached;
	int error;

	/* How far the place is from the run's start. */
	error = layout_units_place(line->text, line->font, line->units, line->length, run->start, run->end, place, &reached);
	if (error != 0)
		return error;

	/* A run at an odd level runs from its right. */
	*x = run->x + reached;
	if (run->level & 1)
		*x = run->x + run->width - reached;

	/* Succeeded: the place is measured. */
	return 0;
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
	layout_control_font(tree, style, &select_font);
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
			error = layout_control_list_row(tree, group_style, &height);
			if (error != 0)
				break;
			row = &rows->row[rows->count++];
			row->node = node;
			row->group = 1;
			row->font_size = group_style->font_size;
			row->font_weight = (int)group_style->font_weight;
			list_row_side(row, group_style);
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
		error = control_line(tree, own, CONTROL_LINE_NORMAL, &line, &ascent);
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
		list_row_side(row, own);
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
		error = layout_control_list_row(tree, style, &height);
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
	font->letter = select_font->letter;
}

/*
 * Gives how wide a field of some characters is, in layout units of whole
 * pixels: the width of the characters (pixels each) up to the next unit,
 * and the extra room (pixels), cut to units, up to the next pixel.
 */
static layout_unit
control_characters_width(
	long count,
	float average,
	float extra)
{
	layout_unit room;
	float units;
	float pixels;

	/* The characters, and the room past them. */
	units = ceilf((float)count * average * (float)LAYOUT_UNIT);
	room = (layout_unit)(extra * (float)LAYOUT_UNIT);

	/* Whole pixels; a width past the longest length is that length. */
	pixels = ceilf((units + (float)room) / (float)LAYOUT_UNIT);
	return layout_from_px(pixels);
}

/*
 * Counts the characters of the longest value of a number field, from its min, its max and its step: zero when one of the
 * limits is missing or not a number, or any step is allowed.
 */
static long
control_number_length(
	const struct dom_element *element)
{
	static const char *const names[] = { "min", "max", "step" };
	const struct vm_string *value;
	double number;
	size_t index;
	long whole;
	long fraction;
	long most_whole;
	long most_fraction;
	int type;
	int valid;

	/* Only a number field. */
	type = DOM_INPUT_TEXT;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_INPUT)
		type = dom_input_type(element);
	if (type != DOM_INPUT_NUMBER)
		return 0;

	/* A field that takes any step may hold a number of any length. */
	value = dom_attribute_ascii(element, "step");
	if (value != NULL) {
		valid = vm_string_equal_ascii(value, "any");
		if (valid)
			return 0;
	}

	/* The longest whole part and the longest fraction; a step that is no positive number is one. */
	most_whole = 1;
	most_fraction = 0;
	for (index = 0; index < sizeof(names) / sizeof(names[0]); index++) {
		valid = dom_input_attribute_number(element, DOM_INPUT_NUMBER, names[index], &number) == 0;
		if (index == 2U && (!valid || number <= 0.0))
			break;
		if (!valid)
			return 0;
		control_number_parts(dom_attribute_ascii(element, names[index]), &whole, &fraction);
		if (whole > most_whole)
			most_whole = whole;
		if (fraction > most_fraction)
			most_fraction = fraction;
	}

	/* The point is a character too. */
	if (most_fraction > 0)
		most_fraction++;

	/* Succeeded: the length of the longest value. */
	return most_whole + most_fraction;
}

/* Counts the characters of a number's text before its point (a sign too, no leading zeros) and after it. */
static void
control_number_parts(
	const struct vm_string *text,
	long *whole,
	long *fraction)
{
	size_t index;
	uint16_t unit;
	long digits;
	long places;
	long exponent;
	int point;
	int sign;

	/* The digits from the first that is not zero, and how many are after the point. */
	digits = 0;
	places = 0;
	point = 0;
	for (index = 0; index < text->length; index++) {
		unit = vm_string_at(text, index);
		if (unit == 'e' || unit == 'E')
			break;
		if (unit == '.')
			point = 1;
		if (unit < '0' || unit > '9')
			continue;
		if (digits > 0 || unit != '0')
			digits++;
		places += point;
	}

	/* An exponent moves the point; one longer than any field's width is no more. */
	exponent = 0;
	sign = 1;
	for (; index < text->length; index++) {
		unit = vm_string_at(text, index);
		if (unit == '-')
			sign = -1;
		if (unit >= '0' && unit <= '9' && exponent < 400)
			exponent = exponent * 10 + (unit - '0');
	}
	places -= sign * exponent;
	if (places < 0)
		places = 0;

	/* What is before the point: a zero at least, and the sign. */
	digits -= places;
	if (digits < 1)
		digits = 1;
	unit = vm_string_at(text, 0);
	if (unit == '-')
		digits++;
	*whole = digits;
	*fraction = places;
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

/* Reports how wide a font's own digit zero is: half the font's size when its first face has none. */
static layout_unit
control_zero_width(
	const struct layout_tree *tree,
	const struct text_font *font)
{
	struct text_glyph glyph;
	int error;

	/* The digit's glyph, when the face the font's measures come from has it. */
	error = text_glyph(tree->text, font, control_zero[0], 0, &glyph);
	if (error == 0 && glyph.index != 0 && glyph.face == font->face)
		return (layout_unit)glyph.advance_units;

	/* The width the ch unit has without it. */
	return layout_from_px(font->size / 2.0f);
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
	const struct layout_tree *tree,
	const struct css_style *style,
	layout_unit room,
	const uint16_t *units,
	size_t length)
{
	/* The face and letter-spacing the text is drawn with. */
	layout_control_font(tree, style, &lines->font);

	/* The text, the room, and how its lines may wrap. */
	lines->text = tree->text;
	lines->units = units;
	lines->length = length;
	lines->room = room;
	lines->wrap = css_white_space_wraps(style->white_space);
	lines->break_all = style->word_break == CSS_WORD_BREAK_BREAK_ALL;
	lines->keep_all = style->word_break == CSS_WORD_BREAK_KEEP_ALL;
	lines->ideographic_hangs = style->white_space != CSS_WHITE_SPACE_BREAK_SPACES;
	lines->break_flags = layout_break_flags(style, style->language);
	lines->anywhere = style->word_break == CSS_WORD_BREAK_BREAK_WORD || style->overflow_wrap != CSS_OVERFLOW_WRAP_NORMAL ||
	    style->line_break == CSS_LINE_BREAK_ANYWHERE;
	lines->next = 0;
	lines->hard = 0;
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
	struct text_shape_walk walk;
	struct text_shaped shaped;
	uint32_t code_point;
	uint32_t previous;
	layout_unit pen;
	layout_unit advance;
	layout_unit next_pen;
	layout_unit letter;
	int more;
	int tail;
	size_t start;
	size_t hard;
	size_t index;
	size_t used;
	size_t wrap_at;
	int joined;
	uint32_t marked;
	int space;
	int hangs;
	int can_break;
	int over;
	int error;

	/* Past the last line. */
	*found = 0;
	if (lines->done)
		return 0;

	/* The line runs at most to the next line feed, which the lines wrapped before this one have found already. */
	start = lines->next;
	hard = lines->hard;
	if (start == 0 || start > hard) {
		hard = start;
		while (hard < lines->length && lines->units[hard] != 0x0aU)
			hard++;
		lines->hard = hard;
	}
	line->start = start;
	line->end = hard;
	line->soft = 0;

	/* Where a line that wraps breaks: before the word that passes the room, or inside one that cannot fit. */
	if (lines->wrap) {
		pen = 0;
		letter = (layout_unit)lines->font.letter;
		wrap_at = start;
		over = 0;
		previous = 0;
		cluster.property = 0;
		cluster.flags = 0;
		index = start;

		/* The glyphs of the line, as the drawing walks them: an opening mark that heads it is whole. */
		text_shape_begin(&walk, lines->text, &lines->font, lines->units, hard, start, hard, layout_shape_joins(letter, 0));
		walk.beside.head = TEXT_HEAD_WHOLE;
		more = text_shape_next(&walk, &shaped);
		while (index < hard) {
			used = wb_utf16_decode(lines->units + index, hard - index, &code_point);
			joined = text_cluster_add(&cluster, code_point);
			space = text_is_space(code_point);
			hangs = space || (code_point == 0x3000U && lines->ideographic_hangs);

			/* A break before this character (spaces stay on the line before it, a mark with its base). */
			can_break = 0;
			if (index > start && !space && !joined) {
				marked = text_break_next(code_point, lines->units + index + used, hard - index - used);
				if (lines->keep_all)
					can_break = text_break_keep_all(previous, marked, lines->break_flags);
				else
					can_break = text_break_between(previous, marked, lines->break_flags);
				if (lines->break_all && !can_break)
					can_break = text_break_letters(previous, marked, lines->break_flags);
			}
			if (can_break) {
				if (over) {
					line->end = index;
					line->soft = 1;
					break;
				}
				wrap_at = index;
			}

			/*
			 * The glyph that starts here, when one does, with those drawn for the same characters: a character the
			 * glyph before covers takes no room.
			 */
			advance = 0;
			if (more > 0 && shaped.offset == index) {
				/* Includes letter-spacing once for the glyph starting each grapheme cluster. */
				if (letter != 0 && shaped.starts)
					advance = layout_pen_advance(advance, letter);

				/* Sums the advances of this glyph and any trailing reordered glyphs for the same units. */
				do {
					error = text_shaped_glyph(&walk, &shaped, &glyph);
					if (error != 0)
						return error;
					advance = layout_pen_advance(advance, (layout_unit)glyph.advance_units);
					tail = shaped.tail;
					more = text_shape_next(&walk, &shaped);
				} while (more > 0 && tail);
			}

			/* A character other than one that hangs wraps the line when it passes the room. */
			next_pen = layout_pen_advance(pen, advance);
			if (index > start && !hangs && !joined && next_pen > lines->room) {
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
			pen = next_pen;
			previous = text_break_previous(previous, code_point);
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

/* Tells whether a control has no size along an axis (0 the width, 1 the height) without its content: a button and a date input have none, a file input and a slider no height. */
static int
control_emptied(
	const struct layout_box *box,
	int axis)
{
	const struct dom_element *element;
	enum dom_input_type type;
	int dated;

	/* A button shows its label alone. */
	if (box->control == DOM_CONTROL_BUTTON || box->control == DOM_CONTROL_SUBMIT || box->control == DOM_CONTROL_RESET)
		return 1;
	if (box->control == DOM_CONTROL_RANGE)
		return axis == 1;

	/* Date and time inputs show their fields, and a file input its button. */
	element = (const struct dom_element *)box->node;
	dated = control_datetime_input(element);
	if (dated)
		return 1;
	if (axis != 1 || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_input_type(element);
	return type == DOM_INPUT_FILE;
}

/* Tells whether an element is an input of a date or time type. */
static int
control_datetime_input(
	const struct dom_element *element)
{
	int type;

	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_input_type(element);
	if (type < DOM_INPUT_DATE || type > DOM_INPUT_DATETIME_LOCAL)
		return 0;

	return 1;
}

/* Measures the widest text a field can show: its largest number, its month names, AM and PM, or its placeholder. */
static int
control_datetime_widest(
	struct text_system *text,
	const struct text_font *font,
	const struct dom_datetime *datetime,
	int field,
	layout_unit *width)
{
	struct dom_datetime sample;
	layout_unit measured;
	char shown[64];
	int kind;
	int month;
	int count;
	int index;
	int error;

	/* The placeholder of the empty field. */
	sample = *datetime;
	sample.fields[field].has = 0;
	dom_datetime_field_text(&sample, field, shown, sizeof(shown));
	error = control_datetime_width(text, font, shown, width);
	if (error != 0)
		return error;

	/* The largest numbers of the field; a month input names each of its months. */
	kind = datetime->fields[field].kind;
	count = 1;
	if (kind == DOM_DATETIME_MONTH)
		count = 12;
	else if (kind == DOM_DATETIME_MERIDIEM)
		count = 2;
	for (index = 0; index < count; index++) {
		sample.fields[field].has = 1;
		month = index + 1;
		switch (kind) {
		case DOM_DATETIME_YEAR:
			sample.fields[field].value = datetime->year_digits == 4 ? 9999 : 275760;
			break;
		case DOM_DATETIME_MONTH:
			sample.fields[field].value = month;
			break;
		case DOM_DATETIME_MILLISECOND:
			sample.fields[field].value = 999;
			break;
		case DOM_DATETIME_MERIDIEM:
			sample.fields[field].value = index;
			break;
		default:
			sample.fields[field].value = 12;
			break;
		}
		dom_datetime_field_text(&sample, field, shown, sizeof(shown));
		error = control_datetime_width(text, font, shown, &measured);
		if (error != 0)
			return error;
		if (measured > *width)
			*width = measured;
	}

	/* Succeeded: the widest is found. */
	return 0;
}

/* Measures a UTF-8 text of a field or a separator. */
static int
control_datetime_width(
	struct text_system *text,
	const struct text_font *font,
	const char *utf8,
	layout_unit *width)
{
	uint16_t units[LAYOUT_DATETIME_UNITS];
	size_t length;
	int error;

	length = control_datetime_units(utf8, units, LAYOUT_DATETIME_UNITS);
	error = layout_units_width(text, font, units, length, width);
	if (error != 0)
		return error;

	/* Succeeded: the width is measured. */
	return 0;
}

/* Writes a short UTF-8 text of the language table (all of it in the basic plane) as UTF-16 units. */
static size_t
control_datetime_units(
	const char *utf8,
	uint16_t *units,
	size_t limit)
{
	const unsigned char *bytes;
	uint32_t code_point;
	size_t left;
	size_t used;
	size_t count;

	bytes = (const unsigned char *)utf8;
	left = strlen(utf8);
	count = 0;
	while (left > 0 && count < limit) {
		used = wb_utf8_decode(bytes, left, &code_point);
		if (used == 0)
			break;
		units[count] = (uint16_t)code_point;
		count++;
		bytes += used;
		left -= used;
	}

	/* Succeeded: the units are written. */
	return count;
}

/*
 * Decides the picker's indicator of a date input: its size, the room it takes
 * after the fields (none when it is display: none or positioned out of the
 * flow), the box around it and whether and how it is drawn.
 */
static void
control_datetime_icon(
	const struct layout_box *box,
	const struct dom_datetime *datetime,
	struct layout_datetime *edit,
	layout_unit *room,
	layout_unit *box_size)
{
	const struct css_style *style;
	struct vm_string *read_only;
	float zoom;
	float side;
	float margin;
	float gap;
	uint32_t color;
	uint32_t alpha;
	int disabled;

	/* An indicator of a time is a clock, slightly larger and set apart; of a date a calendar. */
	*room = 0;
	*box_size = 0;
	zoom = box->style->zoom_eff;
	side = box->style->font_size;
	margin = 2.0f * zoom;
	gap = 0.0f;
	edit->icon_clock = 0;
	if (datetime->type == DOM_INPUT_TIME) {
		edit->icon_clock = 1;
		side *= 1.05f;
		margin = 3.0f * zoom;
		gap = 8.0f * zoom;
	}

	/* The page's rules for the indicator may take it away, move it out of the flow or hide it. */
	style = NULL;
	if (box->picker_icon != NULL)
		style = box->picker_icon->style;
	if (style != NULL && style->display == CSS_DISPLAY_NONE)
		return;
	edit->icon_size = layout_from_px(side);
	*box_size = edit->icon_size + 2 * layout_from_px(margin);
	edit->icon_pad = layout_from_px(margin);
	if (style != NULL && style->position == CSS_POSITION_ABSOLUTE) {
		*box_size = 0;
		edit->icon_whole = 1;
		return;
	}
	*room = *box_size + layout_from_px(gap);

	/* Black, or white in a dark color scheme; the page's own color when a rule names one. */
	color = 0xff000000U;
	if (box->style->scheme_dark)
		color = 0xffffffffU;
	if (style != NULL && style->color != box->style->color)
		color = style->color;
	if (style != NULL && style->opacity < 1.0f) {
		alpha = (uint32_t)((float)(color >> 24) * style->opacity + 0.5f);
		color = (color & 0x00ffffffU) | (alpha << 24);
	}
	edit->icon_color = color;

	/* A disabled or read-only input draws none, though its room stays. */
	disabled = dom_element_disabled((const struct dom_element *)box->node);
	read_only = dom_attribute_ascii((const struct dom_element *)box->node, "readonly");
	if (!disabled && read_only == NULL && (color >> 24) != 0U)
		edit->icon_drawn = 1;
}
