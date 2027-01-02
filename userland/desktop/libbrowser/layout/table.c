/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Table layout (ws074-p037), CSS 2's automatic table layout in short: the
 * captions above the table, then the rows one under another (a row group
 * is the box around its rows); each row's cells in the columns (a cell
 * spans colspan of them), the columns as wide as their cells' content
 * allows between the narrowest (min-content) and the widest (max-content)
 * the table's width leaves, a column of a cell with a width in pixels at
 * that width and one with a percentage at that share of the table while
 * the others take the rest (an auto table widens to let the percentages
 * hold), the spacing between the
 * cells, each row as tall as its tallest cell, cells spanning rows holding
 * enough height across those rows, and a cell's content moved down in it by
 * its vertical-align (middle, bottom).  A table of an auto
 * width is as wide as its columns want, at most its containing block's
 * width.  Collapsed borders are approximated: the cells overlap by the
 * first cell's border (one line where they meet, when the borders are
 * alike) and the table's edges have no spacing.  Not in this pass: the
 * resolution of collapsed borders and baselines.
 *
 * A table of table-layout: fixed and a width of its own takes the fixed
 * layout, which reads no cell's content: a column takes the width of its
 * column element, else of its first row's cell (a width in pixels, or a
 * percentage of the table); the table is as wide as its width, at least
 * its columns of a width in pixels; what is left goes to the columns of no
 * width (the percentages first shrinking to fit), else to the columns of a
 * width in pixels in proportion (the percentages first, when those add up to
 * nothing), else to the percentages; a cell's content
 * is laid out in its column's width, and overflows it when it cannot break.
 */

#include "layout/layout.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* What a column of a fixed layout's table is given (the fixed array of the table's state). */
#define TABLE_COLUMN_AUTO	0
#define TABLE_COLUMN_FIXED	1
#define TABLE_COLUMN_PERCENT	2

/* The widest a table's columns make it, in pixels: what it wants where its percentages leave nothing to a column that has content. */
#define TABLE_WIDEST		1000000.0f

/* The most rows a cell spans, as HTML has it; a rowspan of 0 is read as this, for the row group's end cuts it. */
#define TABLE_ROW_SPAN_MAX	65534

/*
 * One cell on its way through the algorithm: its box, its row's index and
 * first column, and how many columns it spans.
 */
struct table_cell {
	struct layout_box *box;
	size_t row;
	int column;
	int span;
	int row_span;
	layout_unit wanted;

	/* How far the first line's baseline lies below the cell's top, for a cell its row aligns by it. */
	layout_unit baseline;
	int has_baseline;
};

/*
 * A table's layout: the spacing between the cells (negative where
 * collapsed borders overlap) and at the table's edges, its rows (the
 * boxes) and cells in order, and each column's narrowest, widest, whether
 * a cell or a column element gave it a width in pixels, the share of the
 * table one gave it (0 for none), and its width.  In the fixed layout,
 * fixed holds what a column was given (TABLE_COLUMN_*): a width in pixels
 * in least, or a share in percent with the pixels added to it in most.
 */
struct table_state {
	layout_unit across;
	layout_unit down;
	layout_unit edge_x;
	layout_unit edge_y;
	struct wb_vector rows;
	struct wb_vector cells;
	int columns;
	layout_unit *least;
	layout_unit *most;
	int *fixed;
	float *percent;
	layout_unit *widths;
	/* The columns run from the right (direction: rtl), over the width the table's cells span. */
	int rtl;
	layout_unit span_width;
	/*
	 * While the rows are gathered: for each of the slots columns, the first
	 * row (an index in rows) that no cell gathered so far covers.
	 */
	size_t *free_from;
	int slots;
};

/*
 * The part of a cell's style that its layout in its column overrides,
 * kept to be put back afterwards.
 */
struct table_sizes {
	int box_sizing;
	struct css_length width;
	struct css_length min_width;
	struct css_length max_width;
	struct css_length height;
	struct css_length min_height;
	struct css_length max_height;
	struct css_length margin[4];
	struct css_length padding[4];
};

static int table_collect(struct layout_box *box, struct table_state *state);
static int table_collect_row(struct layout_box *row, struct table_state *state);
static void table_group_end(struct table_state *state, size_t *first);
static int table_group_pass(const struct layout_box *group);
static int table_slot_taken(const struct table_state *state, size_t row, int column);
static int table_cover(struct table_state *state, size_t row, int column, int span, int row_span);
static int table_span(const struct layout_box *cell, const char *name, int zero, int most);
static int table_measure(struct layout_tree *tree, struct table_state *state);
static int table_cell_widths(struct layout_tree *tree, struct layout_box *cell, layout_unit *least, layout_unit *most, int *fixed, float *percent);
static layout_unit table_wanted(const struct table_state *state, layout_unit spacing, layout_unit sum_most);
static layout_unit table_share_width(layout_unit part, float share);
static int table_compare_spans(const void *left, const void *right);
static void table_spread_percent(struct table_state *state, int first, int span, float percent);
static void table_spread_min(struct table_state *state, int first, int span, layout_unit wanted);
static void table_spread_max(struct table_state *state, int first, int span, layout_unit wanted);
static int table_given(const struct layout_table_column *item, struct css_length *width);
static void table_auto_widths(struct layout_box *box, struct table_state *state);
static void table_columns(struct table_state *state, layout_unit room);
static void table_fixed_widths(struct layout_box *box, struct table_state *state);
static void table_fixed_set(struct table_state *state, int first, int span, const struct css_length *width, layout_unit frame, int only_auto);
static void table_fixed_least(const struct layout_box *box, struct table_state *state);
static void table_fixed_columns(struct table_state *state, layout_unit room);
static int table_lay_rows(struct layout_tree *tree, struct table_state *state, layout_unit used, layout_unit *cursor, layout_unit total);
static void table_place_groups(struct layout_box *box, layout_unit edge, layout_unit used, layout_unit cursor);
static void table_collapse(struct table_state *state);
static int table_lay_cell(struct layout_tree *tree, struct layout_box *cell, layout_unit table_width, layout_unit width, layout_unit height, layout_unit *wanted);
static int table_cell_across(const struct layout_tree *tree, const struct layout_box *cell);
static layout_unit table_height_across(const struct layout_tree *tree, const struct layout_box *cell);
static int table_settle_across(struct layout_tree *tree, struct layout_box *cell, layout_unit table_width, layout_unit height);
static int table_cell_aligns(const struct layout_box *cell);
static void table_row_baselines(struct table_state *state, layout_unit *baselines, layout_unit *heights);
static void table_shift_across(struct layout_box *box, layout_unit offset, int all);
static void table_shift(struct layout_box *cell, layout_unit offset);
static void table_release(struct table_state *state);
static int table_caption_least(struct layout_tree *tree, struct layout_box *box, layout_unit *caption_least);
static layout_unit table_frame(const struct layout_box *box);
static layout_unit table_frame_down(const struct layout_box *box);

/*
 * Lays out the content of a table (its box model and width set by the
 * block layout): its captions, row groups, rows and cells, their places
 * relative to the table's content box, the table's width when it is auto,
 * and its content height.
 */
int
layout_table(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width)
{
	struct table_state state;
	struct layout_box *child;
	layout_unit spacing;
	layout_unit sum_least;
	layout_unit sum_most;
	layout_unit used;
	layout_unit containing;
	layout_unit cursor;
	layout_unit captions;
	layout_unit top_captions;
	layout_unit bottom_captions;
	layout_unit outer_width;
	layout_unit rows_start;
	layout_unit caption_least;
	layout_unit min_limit;
	layout_unit total;
	layout_unit sizing;
	const struct layout_table_column *item;
	uint32_t index;
	int column;
	int fixed;
	int error;

	/* The spacing between the cells and at the edges. */
	memset(&state, 0, sizeof(state));
	state.across = layout_from_px(box->style->border_spacing[0]);
	state.down = layout_from_px(box->style->border_spacing[1]);
	state.rtl = box->style->direction == CSS_DIRECTION_RTL;

	/* The rows and cells (collapsed borders overlap instead of the spacing), and each column's narrowest and widest. */
	wb_vector_init(&state.rows, sizeof(struct layout_box *));
	wb_vector_init(&state.cells, sizeof(struct table_cell));
	error = table_collect(box, &state);
	state.edge_x = state.across;
	state.edge_y = state.down;
	if (box->style->border_collapse && box->collapsed == NULL && error == 0)
		error = layout_table_collapse(tree, box);
	if (box->style->border_collapse)
		table_collapse(&state);
	fixed = layout_table_fixed(box);
	if (fixed && box->table_columns != NULL && box->table_columns->columns > state.columns)
		state.columns = box->table_columns->columns;
	if (!fixed && box->table_columns != NULL) {
		/* The auto layout's columns of no cells count when a column element gives them a width. */
		for (index = 0; index < box->table_columns->count; index++) {
			item = &box->table_columns->items[index];
			if (table_given(item, NULL) && item->first + item->span > state.columns)
				state.columns = item->first + item->span;
		}
	}
	if (error == 0) {
		state.least = calloc((size_t)state.columns + 1U, sizeof(*state.least));
		state.most = calloc((size_t)state.columns + 1U, sizeof(*state.most));
		state.fixed = calloc((size_t)state.columns + 1U, sizeof(*state.fixed));
		state.percent = calloc((size_t)state.columns + 1U, sizeof(*state.percent));
		state.widths = calloc((size_t)state.columns + 1U, sizeof(*state.widths));
		if (state.least == NULL || state.most == NULL || state.fixed == NULL || state.percent == NULL || state.widths == NULL)
			error = ENOMEM;
	}

	/* The columns' narrowest and widest (the fixed layout reads no cell's content); the column elements' widths first. */
	if (error == 0 && !fixed) {
		table_auto_widths(box, &state);
		error = table_measure(tree, &state);
	}
	if (error != 0) {
		table_release(&state);
		return error;
	}

	/* The spacing between the columns and at the table's edges. */
	spacing = 0;
	if (state.columns > 0)
		spacing = 2 * state.edge_x + state.across * (layout_unit)(state.columns - 1);

	/* The narrowest content width the captions leave the table. */
	error = table_caption_least(tree, box, &caption_least);
	if (error != 0) {
		table_release(&state);
		return error;
	}

	if (fixed) {
		/* The columns' widths come from the column elements and the first row; the table is as wide as its width, at least its fixed columns and captions. */
		table_fixed_widths(box, &state);
		sum_least = spacing;
		for (column = 0; column < state.columns; column++) {
			if (state.fixed[column] == TABLE_COLUMN_FIXED)
				sum_least += state.least[column];
		}
		used = box->width;
		if (used < sum_least)
			used = sum_least;
		if (used < caption_least)
			used = caption_least;
		box->grid_content = used;
		if (used != box->width) {
			containing = box->margin[CSS_LEFT] + table_frame(box) + box->width + box->margin[CSS_RIGHT];
			box->width = used;
			layout_auto_margins(box, containing);
		}
		table_fixed_columns(&state, used - spacing);
	} else {
		/* The table's width: its columns' wants (the percentages holding) within the room, at least their least. */
		sum_least = spacing;
		sum_most = spacing;
		for (column = 0; column < state.columns; column++) {
			sum_least += state.least[column];
			sum_most += state.most[column];
		}

		/* Resolves the table's min-width as a content width floor; percentages resolve to zero under an indefinite containing width. */
		min_limit = 0;
		if (box->style->min_width.unit == CSS_UNIT_PX) {
			min_limit = layout_from_px(box->style->min_width.value);
		} else if (css_length_relative(&box->style->min_width)) {
			if (containing_width >= LAYOUT_MEASURE_ROOM)
				min_limit = layout_length_percent(0, &box->style->min_width);
			else
				min_limit = layout_length_percent(containing_width, &box->style->min_width);
		}
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER && min_limit > 0)
			min_limit -= table_frame(box);
		if (min_limit < 0)
			min_limit = 0;
		if (box->style->min_width.unit == CSS_UNIT_STRETCH && containing_width < LAYOUT_MEASURE_ROOM)
			min_limit = layout_stretch_width(box, containing_width);

		/* An auto table is as wide as it wants (at most the room), and never narrower than its min-width, columns' least or captions'. */
		box->grid_content = table_wanted(&state, spacing, sum_most);
		if (box->grid_content < caption_least)
			box->grid_content = caption_least;
		used = box->width;
		if ((box->style->width.unit == CSS_UNIT_AUTO ||
		     (box->style->width.unit == CSS_UNIT_STRETCH && containing_width >= LAYOUT_MEASURE_ROOM)) &&
		    used > box->grid_content)
			used = box->grid_content;
		if (used < min_limit)
			used = min_limit;
		if (used < sum_least)
			used = sum_least;
		if (used < caption_least)
			used = caption_least;

		/*
		 * The content is as wide as the table is in this room with its width
		 * left to it: its wants in a room wide enough (its max-content width),
		 * its columns' and captions' least in no room (its min-content width).
		 */
		if (box->style->width.unit == CSS_UNIT_AUTO ||
		    css_length_relative(&box->style->width) ||
		    box->style->width.unit == CSS_UNIT_STRETCH) {
			if (box->width < box->grid_content)
				box->grid_content = box->width;
			if (box->grid_content < sum_least)
				box->grid_content = sum_least;
			if (box->grid_content < caption_least)
				box->grid_content = caption_least;
		}

		/* A narrower (or wider) table takes its auto margins again in the same containing block. */
		if (used != box->width) {
			containing = box->margin[CSS_LEFT] + table_frame(box) + box->width + box->margin[CSS_RIGHT];
			box->width = used;
			layout_auto_margins(box, containing);
		}

		/* The columns' widths in what the spacing leaves. */
		table_columns(&state, used - spacing);
	}

	/* Captions span the table's border box and sit outside its border and padding. */
	outer_width = used + table_frame(box);
	cursor = 0;
	captions = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->style->display != CSS_DISPLAY_TABLE_CAPTION)
			continue;
		error = layout_block(tree, child, outer_width);
		if (error != 0)
			break;
		captions += child->margin[CSS_TOP] + table_frame_down(child) + child->height + child->margin[CSS_BOTTOM];
		if (child->style->caption_side != 0)
			continue;
		child->x = child->margin[CSS_LEFT] - box->border[CSS_LEFT] - box->padding[CSS_LEFT];
		child->y = cursor + child->margin[CSS_TOP] - box->border[CSS_TOP] - box->padding[CSS_TOP];
		cursor += child->margin[CSS_TOP] + table_frame_down(child) + child->height + child->margin[CSS_BOTTOM];
	}
	top_captions = cursor;

	/* A height of the table is the least its rows fill: the rows share what the captions leave. */
	total = -1;
	sizing = 0;
	if (box->style->box_sizing != CSS_BOX_SIZING_BORDER)
		sizing = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (box->style->height.unit == CSS_UNIT_PX)
		total = layout_from_px(box->style->height.value) - table_frame_down(box) + sizing - (box->table_wrapper_height ? captions : 0);
	if (box->style->min_height.unit == CSS_UNIT_PX &&
	    layout_from_px(box->style->min_height.value) - table_frame_down(box) + sizing > total)
		total = layout_from_px(box->style->min_height.value) - table_frame_down(box) + sizing;

	/* The rows, then the row groups around them. */
	rows_start = cursor;
	if (error == 0)
		error = table_lay_rows(tree, &state, used, &cursor, total);
	table_release(&state);
	if (error != 0)
		return error;

	/* A table with a height is that tall below its captions even when it has no rows. */
	if (total > 0 && cursor - rows_start < total)
		cursor = rows_start + total;
	table_place_groups(box, state.edge_x, used, cursor);

	/* The captions below the table's bottom border and padding. */
	bottom_captions = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->style->display != CSS_DISPLAY_TABLE_CAPTION || child->style->caption_side == 0)
			continue;
		child->x = child->margin[CSS_LEFT] - box->border[CSS_LEFT] - box->padding[CSS_LEFT];
		child->y = cursor + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM] + child->margin[CSS_TOP];
		cursor += child->margin[CSS_TOP] + table_frame_down(child) + child->height + child->margin[CSS_BOTTOM];
		bottom_captions += child->margin[CSS_TOP] + table_frame_down(child) + child->height + child->margin[CSS_BOTTOM];
	}

	/* Succeeded: the table is as tall as its captions, rows and spacing. */
	box->table_caption_top = top_captions;
	box->table_caption_bottom = bottom_captions;
	box->height = cursor;
	return 0;
}

/* Tells whether a table takes the fixed layout: table-layout: fixed and a width of its own (not one its container's layout put in its style). */
int
layout_table_fixed(
	const struct layout_box *box)
{
	return box->style->table_layout == CSS_TABLE_LAYOUT_FIXED && !box->table_auto &&
	    (box->style->width.unit == CSS_UNIT_PX || css_length_relative(&box->style->width));
}

/*
 * Reads a table span attribute as an HTML non-negative integer, clamped to
 * one through most; zero is what the value 0 stands for.
 *
 * Leading ASCII whitespace is skipped, an optional sign is accepted (a
 * negative non-zero value is an error), and any invalid value falls back
 * to one.
 */
int
layout_table_span(
	const struct dom_element *element,
	const char *name,
	int zero,
	int most)
{
	const struct vm_string *attribute;
	size_t index;
	uint16_t unit;
	int negative;
	int span;

	/* Reads the attribute, falling back to one when it is absent. */
	attribute = dom_attribute_ascii(element, name);
	if (attribute == NULL)
		return 1;

	/* Skips leading ASCII whitespace (TAB, LF, FF, CR and SPACE). */
	index = 0;
	while (index < attribute->length) {
		unit = vm_string_at(attribute, index);
		if (unit != 0x09U && unit != 0x0aU && unit != 0x0cU && unit != 0x0dU && unit != 0x20U)
			break;
		index++;
	}

	/* An attribute of only whitespace is invalid. */
	if (index >= attribute->length)
		return 1;

	/* Accepts one leading sign: '+' stays positive, '-' is only valid for zero. */
	negative = 0;
	unit = vm_string_at(attribute, index);
	if (unit == '+') {
		index++;
	} else if (unit == '-') {
		negative = 1;
		index++;
	}

	/* At least one ASCII digit must follow any leading whitespace or sign. */
	if (index >= attribute->length)
		return 1;
	unit = vm_string_at(attribute, index);
	if (unit < '0' || unit > '9')
		return 1;

	/* Collects the base-ten digits, saturating at the limit. */
	span = 0;
	while (index < attribute->length) {
		unit = vm_string_at(attribute, index);
		if (unit < '0' || unit > '9')
			break;
		span = span * 10 + (int)(unit - '0');
		if (span > most)
			span = most;
		index++;
	}

	/* Any non-zero negative integer is an error, and zero is the caller's. */
	if (negative && span != 0)
		return 1;
	if (span == 0)
		return zero;

	/* Succeeded: reports the clamped span. */
	return span;
}

/* Gathers a table's rows (those of its row groups too) and their cells in order; counts the columns. */
static int
table_collect(
	struct layout_box *box,
	struct table_state *state)
{
	struct layout_box *child;
	struct layout_box *row;
	size_t first;
	int pass;
	int error;

	/* The rows among the table's children, and in its row groups: the head's first, the foot's last. */
	first = 0;
	for (pass = 0; pass < 3; pass++) {
		for (child = box->first_child; child != NULL; child = child->next) {
			if (child->out_of_flow) {
				child->static_x = 0;
				child->static_y = 0;
				continue;
			}
			if (child->style->display == CSS_DISPLAY_TABLE_ROW) {
				if (pass != 1)
					continue;
				error = table_collect_row(child, state);
				if (error != 0)
					return error;
				continue;
			}

			/* A row group's rows. */
			if (child->style->display != CSS_DISPLAY_TABLE_ROW_GROUP)
				continue;
			if (table_group_pass(child) != pass)
				continue;
			table_group_end(state, &first);
			for (row = child->first_child; row != NULL; row = row->next) {
				if (row->out_of_flow) {
					row->static_x = 0;
					row->static_y = 0;
				}
				if (row->out_of_flow || row->style->display != CSS_DISPLAY_TABLE_ROW)
					continue;
				error = table_collect_row(row, state);
				if (error != 0)
					return error;
			}
			table_group_end(state, &first);
		}
	}

	/* The rows of the table's own after its last group end here. */
	table_group_end(state, &first);

	/* Succeeded: the rows and cells are gathered. */
	return 0;
}

/*
 * Ends a row group at the last row gathered: no cell gathered from *first
 * on spans past it, nor covers a column of the rows to come.  *first moves
 * to the cell the next group starts with.
 */
static void
table_group_end(
	struct table_state *state,
	size_t *first)
{
	struct table_cell *cell;
	int column;

	/* The cells of the group. */
	for (; *first < state->cells.count; (*first)++) {
		cell = wb_vector_at(&state->cells, *first);
		if ((size_t)cell->row_span > state->rows.count - cell->row)
			cell->row_span = (int)(state->rows.count - cell->row);
	}

	/* The columns they covered. */
	for (column = 0; column < state->slots; column++) {
		if (state->free_from[column] > state->rows.count)
			state->free_from[column] = state->rows.count;
	}
}

/* Tells when a row group's rows go: 0 for a table head (first), 2 for a table foot (last), 1 otherwise. */
static int
table_group_pass(
	const struct layout_box *group)
{
	const struct dom_element *element;

	/* A group whose display makes it the header or the footer. */
	if (group->style->table_group == CSS_TABLE_GROUP_HEADER)
		return 0;
	if (group->style->table_group == CSS_TABLE_GROUP_FOOTER)
		return 2;

	/* Otherwise only an HTML thead or tfoot. */
	if (group->node == NULL || group->node->type != DOM_ELEMENT)
		return 1;
	element = (const struct dom_element *)group->node;
	if (element->ns != DOM_NS_HTML)
		return 1;
	if (element->tag == DOM_TAG_THEAD)
		return 0;
	if (element->tag == DOM_TAG_TFOOT)
		return 2;
	return 1;
}

/* Adds a row and its cells, left to right; the widest row makes the columns. */
static int
table_collect_row(
	struct layout_box *row,
	struct table_state *state)
{
	struct table_cell cell;
	struct layout_box *child;
	size_t row_number;
	int column;
	int taken;
	int error;

	/* The row. */
	error = wb_vector_push(&state->rows, &row);
	if (error != 0)
		return error;
	row_number = state->rows.count - 1U;

	/* Its cells. */
	column = 0;
	for (child = row->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->static_x = 0;
			child->static_y = 0;
		}
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;
		cell.span = table_span(child, "colspan", 1, LAYOUT_TABLE_SPAN_MAX);
		cell.row_span = table_span(child, "rowspan", TABLE_ROW_SPAN_MAX, TABLE_ROW_SPAN_MAX);

		/* The first column that no cell from an earlier row covers; the cell's further columns may lie over such a cell. */
		taken = table_slot_taken(state, row_number, column);
		while (taken) {
			column++;
			taken = table_slot_taken(state, row_number, column);
		}

		/* Remembers the cell and the rows and columns it covers. */
		cell.box = child;
		cell.row = row_number;
		cell.column = column;
		cell.wanted = 0;

		/* Marks the columns the cell covers, for the cells of the later rows. */
		error = table_cover(state, row_number, column, cell.span, cell.row_span);
		if (error != 0)
			return error;
		error = wb_vector_push(&state->cells, &cell);
		if (error != 0)
			return error;
		column += cell.span;
	}

	/* The columns. */
	if (column > state->columns)
		state->columns = column;

	/* Succeeded: the row and its cells are gathered. */
	return 0;
}

/* Says whether a column in a row is already covered by a cell. */
static int
table_slot_taken(
	const struct table_state *state,
	size_t row,
	int column)
{
	/* A column past the slots is covered by none. */
	if (column >= state->slots)
		return 0;
	return state->free_from[column] > row;
}

/*
 * Marks the columns of a cell as covered from its row through its row span,
 * and grows the table of covered columns when the cell reaches past it.
 */
static int
table_cover(
	struct table_state *state,
	size_t row,
	int column,
	int span,
	int row_span)
{
	size_t *grown;
	size_t need;
	size_t room;
	size_t index;

	/* The columns the cell reaches must fit in an int. */
	need = (size_t)column + (size_t)span;
	if (need > (size_t)INT_MAX)
		return EOVERFLOW;

	/* Grows to the larger of the need and twice the slots, never under 16. */
	if (need > (size_t)state->slots) {
		room = (size_t)state->slots * 2U;
		if (room < need)
			room = need;
		if (room < 16U)
			room = 16U;
		if (room > (size_t)INT_MAX)
			room = (size_t)INT_MAX;
		if (room > SIZE_MAX / sizeof(*grown))
			return ENOMEM;
		grown = realloc(state->free_from, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;

		/* The new columns are covered by none: row 0 is never past a row. */
		memset(grown + state->slots, 0, (room - (size_t)state->slots) * sizeof(*grown));
		state->free_from = grown;
		state->slots = (int)room;
	}

	/* Each column of the cell stays covered until the row after its last (or after that of a longer cell it lies over). */
	for (index = (size_t)column; index < need; index++) {
		if (state->free_from[index] < row + (size_t)row_span)
			state->free_from[index] = row + (size_t)row_span;
	}

	/* Succeeded: the columns are marked. */
	return 0;
}

/* Reads the number of columns or rows a cell spans: its attribute, or one. */
static int
table_span(
	const struct layout_box *cell,
	const char *name,
	int zero,
	int most)
{
	int span;

	/* An anonymous cell has no element and spans one. */
	if (cell->node == NULL || cell->node->type != DOM_ELEMENT)
		return 1;

	/* Parses the span attribute of the cell element. */
	span = layout_table_span((const struct dom_element *)cell->node, name, zero, most);

	/* Succeeded: reports the cell's span. */
	return span;
}

/*
 * Measures each column's narrowest and widest: the one-column cells'
 * min-content and max-content widths (a width of its own in pixels counts
 * as both, and fixes the column), then the spanning cells in order of
 * increasing span distributing percentage widths and excess min/max widths
 * across their columns in proportion to each column's max-content width.
 */
static int
table_measure(
	struct layout_tree *tree,
	struct table_state *state)
{
	struct table_cell *cell;
	struct table_cell **spans;
	size_t span_count;
	size_t index;
	size_t pos;
	layout_unit narrow;
	layout_unit wide;
	float percent;
	int column;
	int fixed;
	int error;

	/* Measures every one-column cell first to establish each column's base widths. */
	span_count = 0;
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);
		if (cell->column + cell->span > state->columns)
			continue;
		if (cell->span != 1) {
			span_count++;
			continue;
		}

		/* Measures the one-column cell's min-content, max-content, fixed and percentage widths. */
		error = table_cell_widths(tree, cell->box, &narrow, &wide, &fixed, &percent);
		if (error != 0)
			return error;

		/* Updates the column's constraints from this cell. */
		column = cell->column;
		if (narrow > state->least[column])
			state->least[column] = narrow;
		if (fixed && (!state->fixed[column] || wide > state->most[column]))
			state->most[column] = wide;
		else if (!fixed && !state->fixed[column] && wide > state->most[column])
			state->most[column] = wide;
		if (fixed)
			state->fixed[column] = 1;
		if (percent > state->percent[column])
			state->percent[column] = percent;
	}

	/* Ensures no column is wider at its least than at its most before spanning cells run. */
	for (column = 0; column < state->columns; column++) {
		if (state->most[column] < state->least[column])
			state->most[column] = state->least[column];
	}

	/* Returns immediately when the table has no spanning cells. */
	if (span_count == 0U)
		return 0;

	/* Collects the spanning cells so they can be ordered by span length. */
	spans = malloc(span_count * sizeof(*spans));
	if (spans == NULL)
		return ENOMEM;

	pos = 0;
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);
		if (cell->span == 1 || cell->column + cell->span > state->columns)
			continue;
		spans[pos] = cell;
		pos++;
	}

	/* The shorter spans first, those of one length in the document's order. */
	qsort(spans, span_count, sizeof(*spans), table_compare_spans);

	/* Distributes each spanning cell's percentage, min-content and max-content widths across its columns. */
	for (index = 0; index < span_count; index++) {
		cell = spans[index];
		error = table_cell_widths(tree, cell->box, &narrow, &wide, &fixed, &percent);
		if (error != 0) {
			free(spans);
			return error;
		}

		/* Applies percentage width, then excess min-content and max-content widths. */
		column = cell->column;
		if (percent > 0.0f)
			table_spread_percent(state, column, cell->span, percent);
		table_spread_min(state, column, cell->span, narrow);
		table_spread_max(state, column, cell->span, wide);

		/* Keeps each spanned column's max-content width at least its min-content width. */
		for (pos = (size_t)column; pos < (size_t)(column + cell->span); pos++) {
			if (state->most[pos] < state->least[pos])
				state->most[pos] = state->least[pos];
		}
	}

	/* Releases the temporary span order array. */
	free(spans);

	/* Succeeded: the columns are measured. */
	return 0;
}

/*
 * Measures a cell's border box at its min-content and max-content widths
 * (or its own width in pixels, which fixes it), and the share of the
 * table its percentage width asks for (0 for none).
 */
static int
table_cell_widths(
	struct layout_tree *tree,
	struct layout_box *cell,
	layout_unit *least,
	layout_unit *most,
	int *fixed,
	float *percent)
{
	struct css_style *style;
	struct css_length width;
	struct css_length max_width;
	layout_unit frame;
	layout_unit content;
	layout_unit limit;
	int across;
	int error;

	/* The widest: its content without width limits (measured with auto width and no max-width, in the cell's own copy of the style). */
	style = layout_style_w(tree, cell);
	if (style == NULL)
		return ENOMEM;
	*fixed = 0;
	*percent = 0.0f;
	width = style->width;
	max_width = style->max_width;
	style->width.unit = CSS_UNIT_AUTO;
	style->max_width.unit = CSS_UNIT_NONE;
	error = layout_max_content(tree, cell, &content);
	if (error != 0) {
		style->width = width;
		style->max_width = max_width;
		return error;
	}

	/* Its borders and paddings count too, their percentages of nothing. */
	layout_box_model(cell, 0);
	frame = table_frame(cell);
	*most = content + frame;

	/* The narrowest: its content laid out as narrow as it goes (kept in the cell, as nested tables measure it again while their ancestors are measured). */
	error = layout_narrowest(tree, cell, &content);
	style->width = width;
	style->max_width = max_width;
	if (error != 0)
		return error;
	*least = content + frame;

	/* Lines that run down stand side by side, which no narrower column brings closer. */
	across = table_cell_across(tree, cell);
	if (across && *least < *most)
		*least = *most;

	/* A width of its own in pixels sets the column's preferred width without raising its minimum. */
	if (width.unit == CSS_UNIT_PX) {
		content = layout_from_px(width.value);
		if (cell->style->box_sizing != CSS_BOX_SIZING_BORDER)
			content += frame;
		if (content < *least)
			content = *least;
		*most = content;
		*fixed = 1;
	}

	/* A definite pixel max-width bounds both the narrowest and preferred widths, never below the cell's frame. */
	if (max_width.unit == CSS_UNIT_PX) {
		limit = layout_from_px(max_width.value);
		if (limit < 0)
			limit = 0;
		if (cell->style->box_sizing != CSS_BOX_SIZING_BORDER) {
			/* A limit near the largest length stays there instead of overflowing. */
			if (limit > INT32_MAX - frame)
				limit = INT32_MAX - frame;
			limit += frame;
		} else if (limit < frame) {
			limit = frame;
		}
		if (*least > limit)
			*least = limit;
		if (*most > limit)
			*most = limit;
	}

	/* A minimum width in pixels raises the narrowest width (beating max-width, and raising the widest via the clamp below). */
	if (style->min_width.unit == CSS_UNIT_PX) {
		content = layout_from_px(style->min_width.value);
		if (cell->style->box_sizing != CSS_BOX_SIZING_BORDER)
			content += frame;
		if (content > *least)
			*least = content;
	}

	/* A percentage is a share of the table (at most all of it). */
	if (width.unit == CSS_UNIT_PERCENT && width.value > 0.0f) {
		*percent = width.value / 100.0f;
		if (*percent > 1.0f)
			*percent = 1.0f;
	}

	/* The widest is never narrower than the narrowest. */
	if (*most < *least)
		*most = *least;

	/* Succeeded: the widths are measured. */
	return 0;
}

/* Orders two spanning cells (pointers into the table's cells) by their spans, then as they are in the document. */
static int
table_compare_spans(
	const void *left,
	const void *right)
{
	const struct table_cell *first;
	const struct table_cell *second;

	/* The spans, then the places in the vector. */
	first = *(struct table_cell *const *)left;
	second = *(struct table_cell *const *)right;
	if (first->span != second->span)
		return first->span < second->span ? -1 : 1;
	if (first == second)
		return 0;
	return first < second ? -1 : 1;
}

/*
 * Distributes a spanning cell's excess percentage width across the
 * non-percentage columns in its span in proportion to their max-content
 * widths (or equally when none has a positive max-content width).
 */
static void
table_spread_percent(
	struct table_state *state,
	int first,
	int span,
	float percent)
{
	layout_unit sum_most;
	float existing;
	float remaining;
	int non_percent;
	int column;

	/* Sums existing percentages and max-content widths of non-percentage columns in the span. */
	existing = 0.0f;
	sum_most = 0;
	non_percent = 0;
	for (column = first; column < first + span; column++) {
		if (state->percent[column] > 0.0f) {
			existing += state->percent[column];
		} else {
			sum_most += state->most[column];
			non_percent++;
		}
	}

	/* Stops when existing percentages already cover the cell or no column can receive the remainder. */
	remaining = percent - existing;
	if (remaining <= 0.0f || non_percent == 0)
		return;

	/* Assigns each non-percentage column its share of the remaining percentage. */
	for (column = first; column < first + span; column++) {
		if (state->percent[column] > 0.0f)
			continue;
		if (sum_most > 0) {
			state->percent[column] = remaining * (float)state->most[column] / (float)sum_most;
		} else {
			state->percent[column] = remaining / (float)non_percent;
		}
	}
}

/*
 * Distributes a spanning cell's excess min-content width across its columns:
 * first reducing excess by what spanned percentage columns will absorb when
 * non-percentage columns are present, then growing each column's min-content
 * toward its max-content width before expanding beyond max-content in
 * proportion to max-content width (unconstrained columns first, then fixed,
 * then all spanned columns).
 */
static void
table_spread_min(
	struct table_state *state,
	int first,
	int span,
	layout_unit wanted)
{
	layout_unit spacing;
	layout_unit have;
	layout_unit excess;
	layout_unit pct_have;
	layout_unit pct_need;
	layout_unit room;
	layout_unit give;
	layout_unit given;
	layout_unit share;
	layout_unit weight_sum;
	float pct_sum;
	int auto_count;
	int fixed_count;
	int target_kind;
	int target_count;
	int last;
	int column;
	int pass;

	/* Computes current min-content coverage and classifies the spanned columns. */
	spacing = state->across * (layout_unit)(span - 1);
	have = spacing;
	pct_have = 0;
	pct_sum = 0.0f;
	auto_count = 0;
	fixed_count = 0;
	for (column = first; column < first + span; column++) {
		have += state->least[column];
		if (state->percent[column] > 0.0f) {
			pct_have += state->least[column];
			pct_sum += state->percent[column];
		} else if (state->fixed[column]) {
			fixed_count++;
		} else {
			auto_count++;
		}
	}

	/* Returns when the spanned columns already hold the spanning cell's min-content width. */
	if (have >= wanted)
		return;
	excess = wanted - have;

	/* Subtracts the extra width that percentage columns will take when non-percentage columns exist. */
	if (pct_sum > 0.0f && (auto_count > 0 || fixed_count > 0)) {
		if (pct_sum > 1.0f)
			pct_sum = 1.0f;
		pct_need = (layout_unit)((float)(wanted - spacing) * pct_sum);
		if (pct_need > pct_have)
			excess -= pct_need - pct_have;
		if (excess <= 0)
			return;
	}

	/* First grows min-content up to max-content without inflating column max-content widths (auto, then fixed). */
	for (pass = 0; pass < 2 && excess > 0; pass++) {
		room = 0;
		last = -1;
		for (column = first; column < first + span; column++) {
			if (state->percent[column] > 0.0f)
				continue;
			if (pass == 0 && state->fixed[column])
				continue;
			if (pass == 1 && !state->fixed[column])
				continue;
			if (state->most[column] > state->least[column]) {
				room += state->most[column] - state->least[column];
				last = column;
			}
		}
		if (room <= 0)
			continue;

		/* Distributes up to the available min-to-max slack proportionally. */
		give = excess < room ? excess : room;
		given = 0;
		for (column = first; column < first + span; column++) {
			if (state->percent[column] > 0.0f)
				continue;
			if (pass == 0 && state->fixed[column])
				continue;
			if (pass == 1 && !state->fixed[column])
				continue;
			if (state->most[column] <= state->least[column])
				continue;
			if (column == last) {
				share = give - given;
			} else {
				share = (layout_unit)((float)give * (float)(state->most[column] - state->least[column]) / (float)room);
			}
			state->least[column] += share;
			given += share;
		}
		excess -= give;
	}

	/* Stops when min-to-max slack absorbed all excess. */
	if (excess <= 0)
		return;

	/* Selects the priority group for remaining excess: auto, else fixed, else all columns. */
	if (auto_count > 0) {
		target_kind = 0;
		target_count = auto_count;
	} else if (fixed_count > 0) {
		target_kind = 1;
		target_count = fixed_count;
	} else {
		target_kind = 2;
		target_count = span;
	}

	/* Sums max-content weights for the selected group. */
	weight_sum = 0;
	last = first;
	for (column = first; column < first + span; column++) {
		if (target_kind == 0 && (state->percent[column] > 0.0f || state->fixed[column]))
			continue;
		if (target_kind == 1 && (state->percent[column] > 0.0f || !state->fixed[column]))
			continue;
		weight_sum += state->most[column];
		last = column;
	}

	/* Distributes remaining excess proportionally to max-content width (or equally when all are zero). */
	given = 0;
	for (column = first; column < first + span; column++) {
		if (target_kind == 0 && (state->percent[column] > 0.0f || state->fixed[column]))
			continue;
		if (target_kind == 1 && (state->percent[column] > 0.0f || !state->fixed[column]))
			continue;
		if (column == last) {
			share = excess - given;
		} else if (weight_sum > 0) {
			share = (layout_unit)((float)excess * (float)state->most[column] / (float)weight_sum);
		} else {
			share = excess / target_count;
		}
		state->least[column] += share;
		given += share;
	}
}

/*
 * Distributes a spanning cell's excess max-content width across its columns
 * in proportion to their max-content widths (unconstrained columns first,
 * then fixed, then all spanned columns), accounting for percentage columns
 * when non-percentage columns are present.
 */
static void
table_spread_max(
	struct table_state *state,
	int first,
	int span,
	layout_unit wanted)
{
	layout_unit spacing;
	layout_unit have;
	layout_unit excess;
	layout_unit pct_have;
	layout_unit pct_need;
	layout_unit weight_sum;
	layout_unit given;
	layout_unit share;
	float pct_sum;
	int auto_count;
	int fixed_count;
	int target_kind;
	int target_count;
	int last;
	int column;

	/* Computes current max-content coverage and classifies the spanned columns. */
	spacing = state->across * (layout_unit)(span - 1);
	have = spacing;
	pct_have = 0;
	pct_sum = 0.0f;
	auto_count = 0;
	fixed_count = 0;
	for (column = first; column < first + span; column++) {
		have += state->most[column];
		if (state->percent[column] > 0.0f) {
			pct_have += state->most[column];
			pct_sum += state->percent[column];
		} else if (state->fixed[column]) {
			fixed_count++;
		} else {
			auto_count++;
		}
	}

	/* Returns when the spanned columns already hold the spanning cell's max-content width. */
	if (have >= wanted)
		return;
	excess = wanted - have;

	/* Subtracts the extra width that percentage columns will take when non-percentage columns exist. */
	if (pct_sum > 0.0f && (auto_count > 0 || fixed_count > 0)) {
		if (pct_sum > 1.0f)
			pct_sum = 1.0f;
		pct_need = (layout_unit)((float)(wanted - spacing) * pct_sum);
		if (pct_need > pct_have)
			excess -= pct_need - pct_have;
		if (excess <= 0)
			return;
	}

	/* Selects the priority group: auto, else fixed, else all columns. */
	if (auto_count > 0) {
		target_kind = 0;
		target_count = auto_count;
	} else if (fixed_count > 0) {
		target_kind = 1;
		target_count = fixed_count;
	} else {
		target_kind = 2;
		target_count = span;
	}

	/* Sums max-content weights for the selected group. */
	weight_sum = 0;
	last = first;
	for (column = first; column < first + span; column++) {
		if (target_kind == 0 && (state->percent[column] > 0.0f || state->fixed[column]))
			continue;
		if (target_kind == 1 && (state->percent[column] > 0.0f || !state->fixed[column]))
			continue;
		weight_sum += state->most[column];
		last = column;
	}

	/* Distributes excess max-content width proportionally to max-content width (or equally when all are zero). */
	given = 0;
	for (column = first; column < first + span; column++) {
		if (target_kind == 0 && (state->percent[column] > 0.0f || state->fixed[column]))
			continue;
		if (target_kind == 1 && (state->percent[column] > 0.0f || !state->fixed[column]))
			continue;
		if (column == last) {
			share = excess - given;
		} else if (weight_sum > 0) {
			share = (layout_unit)((float)excess * (float)state->most[column] / (float)weight_sum);
		} else {
			share = excess / target_count;
		}
		state->most[column] += share;
		given += share;
	}
}

/*
 * Tells whether a column element gives the auto layout's columns a width in
 * pixels or a share of the table: its own, else its column group's width in
 * pixels; puts it in width (unless NULL).
 */
static int
table_given(
	const struct layout_table_column *item,
	struct css_length *width)
{
	const struct css_length *given;

	given = &item->width;
	if (given->unit != CSS_UNIT_PX && given->unit != CSS_UNIT_PERCENT) {
		if (item->group.unit != CSS_UNIT_PX)
			return 0;
		given = &item->group;
	}
	if (width != NULL)
		*width = *given;
	return 1;
}

/*
 * Gives the auto layout's columns the column elements' widths: one in
 * pixels is the column's widest (the cells' widths and narrowest still
 * count), a percentage its share of the table, and a min-width in pixels
 * the least the column's narrowest starts from.
 */
static void
table_auto_widths(
	struct layout_box *box,
	struct table_state *state)
{
	const struct layout_table_column *item;
	struct css_length width;
	uint32_t index;
	int column;

	if (box->table_columns == NULL)
		return;
	for (index = 0; index < box->table_columns->count; index++) {
		item = &box->table_columns->items[index];
		for (column = item->first; column < item->first + item->span && column < state->columns; column++) {
			if (state->least[column] < item->least)
				state->least[column] = item->least;
		}

		/* The width, when it has one. */
		if (!table_given(item, &width))
			continue;
		for (column = item->first; column < item->first + item->span && column < state->columns; column++) {
			if (width.unit == CSS_UNIT_PX) {
				state->fixed[column] = 1;
				state->most[column] = layout_from_px(width.value);
				if (state->most[column] < 0)
					state->most[column] = 0;
			} else if (width.value > 0.0f) {
				state->percent[column] = width.value / 100.0f;
				if (state->percent[column] > 1.0f)
					state->percent[column] = 1.0f;
			}
		}
	}
}

/*
 * Measures how wide an auto table wants to be: its columns at their
 * widest, widened so that each percentage column's widest is its share,
 * and the other columns' widest the share the percentages leave.
 */
static layout_unit
table_wanted(
	const struct table_state *state,
	layout_unit spacing,
	layout_unit sum_most)
{
	layout_unit wanted;
	layout_unit rest;
	layout_unit width;
	float shares;
	float share;
	int column;

	/* Each percentage column's widest is its share of the columns' room. */
	wanted = sum_most;
	rest = 0;
	shares = 0.0f;
	for (column = 0; column < state->columns; column++) {
		if (state->percent[column] <= 0.0f) {
			rest += state->most[column];
			continue;
		}

		/* A percentage column: the shares come to the whole at most, and one that is left none is a column like the others. */
		share = state->percent[column];
		if (share > 1.0f - shares)
			share = 1.0f - shares;
		if (share <= 0.0f) {
			rest += state->most[column];
			continue;
		}
		shares += share;
		width = table_share_width(state->most[column], share) + spacing;
		if (width > wanted)
			wanted = width;
	}

	/* The other columns take what the percentages leave; where that is nothing, no width is enough. */
	if (shares > 0.0f && rest > 0) {
		width = table_share_width(rest, 1.0f - shares) + spacing;
		if (width > wanted)
			wanted = width;
	}

	/* The width. */
	return wanted;
}

/* Finds the width of which a part is the given share (the widest a table gets, where the share is next to nothing). */
static layout_unit
table_share_width(
	layout_unit part,
	float share)
{
	layout_unit widest;

	/* No share makes more than the widest. */
	widest = layout_from_px(TABLE_WIDEST);
	if ((float)part >= share * (float)widest)
		return widest;
	return (layout_unit)((float)part / share);
}

/*
 * Shares a room among the columns: a percentage column takes between its
 * narrowest and its share of the room (total percentages capped at 100%
 * left to right), shrunk proportionally to its growth above its narrowest
 * so that all other columns' narrowest widths still fit; the rest goes to
 * the other columns, all of them at their widest and what is left to the
 * columns without a width of their own (to all when every column has one)
 * in proportion to their widest (equally when they want nothing) when it
 * is enough; between their narrowest and widest when it is not, the
 * columns with a width of their own first and then the rest, in proportion
 * to the difference; their narrowest when even that does not fit.  What no
 * other column takes goes to the percentage columns.
 */
static void
table_columns(
	struct table_state *state,
	layout_unit room)
{
	layout_unit sum_least;
	layout_unit sum_most;
	layout_unit sum_free;
	layout_unit sum_shares;
	layout_unit sum_pct_least;
	layout_unit sum_delta;
	layout_unit avail;
	layout_unit delta;
	layout_unit given;
	layout_unit share;
	layout_unit sum_from;
	layout_unit sum_to;
	layout_unit extra;
	float remaining_percent;
	float effective_percent;
	int last_growing;
	int fixed_grow;
	int free_count;
	int others;
	int any_free;
	int column;

	/* Sums the other columns' narrowest widths and computes each percentage column's uncapped target. */
	sum_least = 0;
	sum_pct_least = 0;
	sum_delta = 0;
	remaining_percent = 1.0f;
	last_growing = -1;
	others = 0;
	for (column = 0; column < state->columns; column++) {
		if (state->percent[column] <= 0.0f) {
			sum_least += state->least[column];
			others++;
			continue;
		}

		/* Caps cumulative percentages at 100% from left to right. */
		effective_percent = state->percent[column];
		if (effective_percent > remaining_percent)
			effective_percent = remaining_percent;
		remaining_percent -= effective_percent;

		/* Its target share, at least its narrowest. */
		state->widths[column] = (layout_unit)((float)room * effective_percent);
		if (state->widths[column] < state->least[column])
			state->widths[column] = state->least[column];
		sum_pct_least += state->least[column];
		delta = state->widths[column] - state->least[column];
		if (delta > 0) {
			sum_delta += delta;
			last_growing = column;
		}
	}

	/* Limits percentage-column growth above their narrowest widths to what the other columns' minimums leave. */
	avail = room - sum_least - sum_pct_least;
	if (avail < 0)
		avail = 0;
	if (sum_delta > avail && sum_delta > 0) {
		given = 0;
		for (column = 0; column < state->columns; column++) {
			if (state->percent[column] <= 0.0f)
				continue;
			delta = state->widths[column] - state->least[column];
			if (delta <= 0)
				continue;
			if (column == last_growing) {
				share = avail - given;
			} else {
				share = (layout_unit)((float)avail * (float)delta / (float)sum_delta);
			}
			state->widths[column] = state->least[column] + share;
			given += share;
		}
	}

	/* Sums the final percentage-column widths and subtracts them from the room left for the other columns. */
	sum_shares = 0;
	for (column = 0; column < state->columns; column++) {
		if (state->percent[column] > 0.0f)
			sum_shares += state->widths[column];
	}
	room -= sum_shares;

	/* Without other columns, the percentage columns take what is left in proportion to their widths. */
	if (others == 0) {
		if (room > 0 && sum_shares > 0) {
			for (column = 0; column < state->columns; column++)
				state->widths[column] += (layout_unit)((float)room * (float)state->widths[column] / (float)sum_shares);
		}

		/* Nothing else to share. */
		return;
	}

	/* The sums of the other columns, and those that take the rest. */
	sum_most = 0;
	sum_free = 0;
	free_count = 0;
	for (column = 0; column < state->columns; column++) {
		if (state->percent[column] > 0.0f)
			continue;
		sum_most += state->most[column];
		if (!state->fixed[column]) {
			sum_free += state->most[column];
			free_count++;
		}
	}

	/* Without a free column, every other column takes the rest. */
	any_free = free_count > 0;
	if (!any_free) {
		sum_free = sum_most;
		free_count = others;
	}

	/* Room for every column at its widest: the rest to the free columns. */
	if (room >= sum_most) {
		extra = room - sum_most;
		for (column = 0; column < state->columns; column++) {
			if (state->percent[column] > 0.0f)
				continue;
			state->widths[column] = state->most[column];
			if (any_free && state->fixed[column])
				continue;
			if (sum_free > 0) {
				state->widths[column] += (layout_unit)((float)extra * (float)state->most[column] / (float)sum_free);
			} else {
				state->widths[column] += extra / free_count;
			}
		}

		/* The room is shared. */
		return;
	}

	/* Room between the least and the most: the columns with a width of their own grow to it first, the rest then. */
	if (room > sum_least && sum_most > sum_least) {
		sum_from = sum_least;
		for (column = 0; column < state->columns; column++) {
			if (state->percent[column] <= 0.0f && state->fixed[column])
				sum_from += state->most[column] - state->least[column];
		}

		/* Which of the two groups grows, and the sums it grows between. */
		fixed_grow = room < sum_from;
		if (fixed_grow) {
			sum_to = sum_from;
			sum_from = sum_least;
		} else {
			sum_to = sum_most;
		}

		/* The growing group in proportion to the differences; the other at its least before its turn and at its most after it. */
		for (column = 0; column < state->columns; column++) {
			if (state->percent[column] > 0.0f)
				continue;
			state->widths[column] = state->fixed[column] && !fixed_grow ? state->most[column] : state->least[column];
			if ((state->fixed[column] != 0) != fixed_grow || sum_to <= sum_from)
				continue;
			state->widths[column] += (layout_unit)((float)(room - sum_from) * (float)(state->most[column] - state->least[column]) / (float)(sum_to - sum_from));
		}

		/* The room is shared. */
		return;
	}


	/* Not even that: each at its least. */
	for (column = 0; column < state->columns; column++) {
		if (state->percent[column] <= 0.0f)
			state->widths[column] = state->least[column];
	}
}

/* Takes the fixed layout's column widths from the column elements, then from the first row's cells. */
static void
table_fixed_widths(
	struct layout_box *box,
	struct table_state *state)
{
	const struct layout_table_column *item;
	struct table_cell *cell;
	layout_unit frame;
	size_t index;
	uint32_t number;

	if (box->table_columns != NULL) {
		for (number = 0; number < box->table_columns->count; number++) {
			item = &box->table_columns->items[number];
			table_fixed_set(state, item->first, item->span, &item->width, -1, 0);
		}
	}

	/* The cells run in the order of their rows: the first row's come first. */
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);
		if (cell->row != 0)
			break;
		layout_box_model(cell->box, 0);
		frame = 0;
		if (cell->box->style->box_sizing != CSS_BOX_SIZING_BORDER)
			frame = table_frame(cell->box);
		table_fixed_set(state, cell->column, cell->span, &cell->box->style->width, frame, 1);
	}

	/* The column elements' least widths come after the widths they limit. */
	table_fixed_least(box, state);
}

/* Raises the fixed layout's columns that have a width to the least widths of their column elements (a column of no width shares what is left, whatever its least). */
static void
table_fixed_least(
	const struct layout_box *box,
	struct table_state *state)
{
	const struct layout_table_column *item;
	layout_unit asked;
	uint32_t number;
	int column;

	/* A table of no column elements has no least widths. */
	if (box->table_columns == NULL)
		return;

	/* Each column of each element that asks for a least width. */
	for (number = 0; number < box->table_columns->count; number++) {
		item = &box->table_columns->items[number];
		for (column = item->first; column < item->first + item->span && column < state->columns; column++) {
			if (state->fixed[column] == TABLE_COLUMN_AUTO)
				continue;

			/* What the column asks for: its pixels, or its share of the table. */
			asked = state->least[column];
			if (state->fixed[column] == TABLE_COLUMN_PERCENT)
				asked = (layout_unit)((float)box->width * state->percent[column]) + state->most[column];

			/* Less than the least width: a column of that width in pixels. */
			if (asked < item->least) {
				state->fixed[column] = TABLE_COLUMN_FIXED;
				state->least[column] = item->least;
			}
		}
	}
}

/*
 * Gives columns a width in pixels or a share of the table.  A column
 * element's (frame -1) is each column's whole; a cell's, with the frame it
 * adds to its columns, is divided among the columns it spans (only_auto:
 * the columns a column element gave nothing).
 */
static void
table_fixed_set(
	struct table_state *state,
	int first,
	int span,
	const struct css_length *width,
	layout_unit frame,
	int only_auto)
{
	layout_unit each;
	layout_unit add;
	float share;
	int column;

	if (width->unit != CSS_UNIT_PX && width->unit != CSS_UNIT_PERCENT)
		return;
	each = 0;
	add = 0;
	share = 0.0f;
	if (frame < 0) {
		if (width->unit == CSS_UNIT_PX)
			each = layout_from_px(width->value);
		else {
			share = width->value / 100.0f;
			add = layout_from_px(width->offset);
		}
	} else if (width->unit == CSS_UNIT_PX) {
		each = (layout_from_px(width->value) + frame - state->across * (layout_unit)(span - 1)) / span;
	} else {
		share = width->value / 100.0f / (float)span;
		add = (layout_from_px(width->offset) + frame - state->across * (layout_unit)(span - 1)) / span;
	}
	if (each < 0)
		each = 0;
	for (column = first; column < first + span && column < state->columns; column++) {
		if (only_auto && state->fixed[column] != TABLE_COLUMN_AUTO)
			continue;
		if (width->unit == CSS_UNIT_PX) {
			state->fixed[column] = TABLE_COLUMN_FIXED;
			state->least[column] = each;
		} else {
			state->fixed[column] = TABLE_COLUMN_PERCENT;
			state->percent[column] = share;
			state->most[column] = add;
		}
	}
}

/*
 * Shares the room among the fixed layout's columns: those of a width in
 * pixels take it, the percentages their share of the room (shrunk together
 * to fit what the others leave), and what is left goes to the columns of no
 * width, else to those of a width in pixels (but the percentages come
 * before columns of a width in pixels adding up to nothing), else to the
 * percentages, in proportion to their widths (equally when those are none).
 */
static void
table_fixed_columns(
	struct table_state *state,
	layout_unit room)
{
	layout_unit sum_fixed;
	layout_unit sum_percent;
	layout_unit left;
	layout_unit rest;
	layout_unit given;
	layout_unit base;
	layout_unit share;
	int autos;
	int kind;
	int count;
	int last;
	int column;

	sum_fixed = 0;
	sum_percent = 0;
	autos = 0;
	for (column = 0; column < state->columns; column++) {
		state->widths[column] = 0;
		if (state->fixed[column] == TABLE_COLUMN_FIXED) {
			state->widths[column] = state->least[column];
			sum_fixed += state->widths[column];
		} else if (state->fixed[column] == TABLE_COLUMN_PERCENT) {
			state->widths[column] = (layout_unit)((float)room * state->percent[column]) + state->most[column];
			if (state->widths[column] < 0)
				state->widths[column] = 0;
			sum_percent += state->widths[column];
		} else {
			autos++;
		}
	}

	/* The percentages shrink together to what the columns of a width in pixels leave. */
	left = room - sum_fixed;
	if (left < 0)
		left = 0;
	if (sum_percent > left) {
		given = 0;
		for (column = 0; column < state->columns; column++) {
			if (state->fixed[column] != TABLE_COLUMN_PERCENT)
				continue;
			state->widths[column] = (layout_unit)((float)left * (float)state->widths[column] / (float)sum_percent);
			given += state->widths[column];
		}
		sum_percent = given;
	}

	/* What is left goes to the columns of no width, else those of a width in pixels, else the percentages. */
	rest = room - sum_fixed - sum_percent;
	if (rest <= 0 || state->columns == 0)
		return;
	kind = TABLE_COLUMN_AUTO;
	count = 0;
	last = 0;
	if (autos == 0) {
		/* The columns of a width in pixels, unless their widths add up to nothing: the percentages come before those. */
		kind = TABLE_COLUMN_FIXED;
		if (sum_fixed <= 0) {
			for (column = 0; column < state->columns; column++) {
				if (state->fixed[column] == TABLE_COLUMN_PERCENT)
					kind = TABLE_COLUMN_PERCENT;
			}
		}
	}
	for (column = 0; column < state->columns; column++) {
		if (state->fixed[column] == kind) {
			count++;
			last = column;
		}
	}
	if (count == 0)
		return;
	base = 0;
	if (kind == TABLE_COLUMN_FIXED)
		base = sum_fixed;
	else if (kind == TABLE_COLUMN_PERCENT)
		base = sum_percent;
	given = 0;
	for (column = 0; column < state->columns; column++) {
		if (state->fixed[column] != kind)
			continue;
		if (column == last)
			share = rest - given;
		else if (base > 0)
			share = (layout_unit)((float)rest * (float)state->widths[column] / (float)base);
		else
			share = rest / count;
		state->widths[column] += share;
		given += share;
	}
}

/*
 * Lays out the rows from a place down the table's content box: each row's
 * cells in their columns, the row as tall as its tallest cell (or its own
 * height), the cells as tall as the row with their content moved down by
 * their vertical-align, and the spacing around the rows; the place moves
 * below them.
 */
static int
table_lay_rows(
	struct layout_tree *tree,
	struct table_state *state,
	layout_unit used,
	layout_unit *cursor,
	layout_unit total)
{
	struct table_cell *cell;
	struct layout_box *row;
	layout_unit *heights;
	layout_unit x;
	layout_unit width;
	layout_unit height;
	layout_unit wanted;
	layout_unit target;
	layout_unit offset;
	layout_unit *row_baselines;
	layout_unit have;
	layout_unit missing;
	layout_unit next_x;
	int next_column;
	size_t index;
	size_t number;
	size_t last_row;
	int column;
	int align;
	int across;
	int error;

	/* Each row starts at the height it explicitly asks for. */
	heights = calloc(state->rows.count + 1U, sizeof(*heights));
	if (heights == NULL)
		return ENOMEM;
	row_baselines = calloc(state->rows.count + 1U, sizeof(*row_baselines));
	if (row_baselines == NULL) {
		free(heights);
		return ENOMEM;
	}
	for (number = 0; number < state->rows.count; number++) {
		row = *(struct layout_box **)wb_vector_at(&state->rows, number);
		if (row->style->height.unit == CSS_UNIT_PX)
			heights[number] = layout_from_px(row->style->height.value);
	}

	/* Lay every cell out at its width, and let one-row cells size their row. */
	next_column = 0;
	next_x = 0;
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);

		/*
		 * The cells come left to right in a row, so the left edge goes on
		 * from the previous cell's; it restarts at the first column when
		 * the cells go back.
		 */
		if (cell->column < next_column) {
			next_column = 0;
			next_x = 0;
		}
		for (; next_column < cell->column; next_column++)
			next_x += state->widths[next_column] + state->across;
		x = next_x;
		width = state->across * (layout_unit)(cell->span - 1);
		for (column = cell->column;
		    column < cell->column + cell->span && column < state->columns;
		    column++)
			width += state->widths[column];
		error = table_lay_cell(tree, cell->box, used, width, table_height_across(tree, cell->box), &wanted);
		if (error != 0) {
			free(row_baselines);
			free(heights);
			return error;
		}

		/* A table of direction rtl has its first column at the right. */
		if (state->rtl)
			x = used - 2 * state->edge_x - x - width;

		/* Keeps the cell at its horizontal grid position until rows are placed. */
		cell->box->x = x;
		cell->box->y = 0;
		if (wanted < cell->box->height)
			wanted = cell->box->height;
		cell->wanted = wanted + table_frame_down(cell->box);
		if (cell->row_span == 1 && cell->wanted > heights[cell->row])
			heights[cell->row] = cell->wanted;
	}

	/* The rows' baselines, and the height the cells they move down need. */
	table_row_baselines(state, row_baselines, heights);

	/* A spanning cell may make the last row it reaches taller. */
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);
		if (cell->row_span == 1)
			continue;
		last_row = cell->row + (size_t)cell->row_span;
		if (last_row > state->rows.count)
			last_row = state->rows.count;
		have = state->down * (layout_unit)(last_row - cell->row - 1U);
		for (number = cell->row; number < last_row; number++)
			have += heights[number];
		if (have < cell->wanted) {
			missing = cell->wanted - have;
			heights[last_row - 1U] += missing;
		}
	}

	/* A table with a height of its own: the rows grow in proportion to share what its content leaves (the first row's share when none has a height). */
	if (total >= 0 && state->rows.count != 0) {
		layout_unit sum;
		layout_unit extra;
		layout_unit given;

		sum = state->edge_y + state->edge_y + state->down * (layout_unit)(state->rows.count - 1U);
		for (number = 0; number < state->rows.count; number++)
			sum += heights[number];
		extra = total - sum;
		if (extra > 0) {
			layout_unit heights_sum;
			size_t auto_count;
			size_t last_taker;
			int *takes;

			/* Rows with no height of their own (the row's, or a cell's) take the extra first; with none, every row shares it. */
			takes = calloc(state->rows.count + 1U, sizeof(*takes));
			if (takes == NULL) {
				free(row_baselines);
				free(heights);
				return ENOMEM;
			}
			for (number = 0; number < state->rows.count; number++) {
				row = *(struct layout_box **)wb_vector_at(&state->rows, number);
				takes[number] = row->style->height.unit == CSS_UNIT_AUTO;
			}
			for (index = 0; index < state->cells.count; index++) {
				cell = wb_vector_at(&state->cells, index);
				if (cell->box->style->height.unit != CSS_UNIT_AUTO)
					takes[cell->row] = 0;
			}
			auto_count = 0;
			for (number = 0; number < state->rows.count; number++) {
				if (takes[number])
					auto_count++;
			}
			if (auto_count == 0) {
				for (number = 0; number < state->rows.count; number++)
					takes[number] = 1;
				auto_count = state->rows.count;
			}
			heights_sum = 0;
			last_taker = 0;
			for (number = 0; number < state->rows.count; number++) {
				if (takes[number]) {
					heights_sum += heights[number];
					last_taker = number;
				}
			}
			given = 0;
			for (number = 0; number < state->rows.count; number++) {
				layout_unit share;

				if (!takes[number])
					continue;
				if (number == last_taker) {
					share = extra - given;
				} else if (heights_sum > 0) {
					share = (layout_unit)((float)extra * (float)heights[number] / (float)heights_sum);
				} else {
					share = extra / (layout_unit)auto_count;
				}
				heights[number] += share;
				given += share;
			}
			free(takes);
		}
	}

	/* The spacing above the first row. */
	if (state->rows.count != 0)
		*cursor += state->edge_y;

	/* Place the rows from top to bottom. */
	for (number = 0; number < state->rows.count; number++) {
		row = *(struct layout_box **)wb_vector_at(&state->rows, number);
		height = heights[number];

		/* The row's box, in the table's content box inside the spacing, with no margins, borders or paddings of its own. */
		row->cover_known = 0;
		memset(row->margin, 0, sizeof(row->margin));
		memset(row->border, 0, sizeof(row->border));
		memset(row->padding, 0, sizeof(row->padding));
		row->x = state->edge_x;
		row->y = *cursor;
		row->width = used - 2 * state->edge_x;
		if (row->width < 0)
			row->width = 0;
		row->height = height;
		row->collapsed_top = layout_margin_zero();
		row->collapsed_bottom = layout_margin_zero();
		*cursor += height;
		if (number + 1U < state->rows.count) {
			*cursor += state->down;
		} else {
			*cursor += state->edge_y;
		}
	}

	/* Each cell fills all the rows it spans, with its content vertically aligned. */
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);
		last_row = cell->row + (size_t)cell->row_span;
		if (last_row > state->rows.count)
			last_row = state->rows.count;
		height = state->down * (layout_unit)(last_row - cell->row - 1U);
		for (number = cell->row; number < last_row; number++)
			height += heights[number];
		target = height - table_frame_down(cell->box);
		if (target < 0)
			target = 0;

		/* A cell whose lines run down is laid out again in the height it has now, and aligned across. */
		across = table_cell_across(tree, cell->box);
		if (across) {
			error = table_settle_across(tree, cell->box, used, target);
			if (error != 0) {
				free(row_baselines);
				free(heights);
				return error;
			}
			continue;
		}
		offset = 0;
		align = layout_content_valign(cell->box);
		if (align == CSS_VALIGN_MIDDLE)
			offset = (target - cell->box->height) / 2;
		if (align == CSS_VALIGN_BOTTOM)
			offset = target - cell->box->height;
		if (cell->has_baseline && row_baselines[cell->row] > cell->baseline)
			offset = row_baselines[cell->row] - cell->baseline;
		if (offset > 0)
			table_shift(cell->box, offset);
		cell->box->height = target;
	}

	/* The row heights are no longer needed. */
	free(row_baselines);
	free(heights);

	/* Succeeded: the rows are laid out. */
	return 0;
}

/*
 * Places each row group around its rows (as wide as they are, from the
 * top of the first to the bottom of the last; an empty one at the bottom),
 * the rows then relative to it.
 */
static void
table_place_groups(
	struct layout_box *box,
	layout_unit edge,
	layout_unit used,
	layout_unit cursor)
{
	struct layout_box *group;
	struct layout_box *row;
	layout_unit top;
	layout_unit bottom;
	int any;

	/* Each row group. */
	for (group = box->first_child; group != NULL; group = group->next) {
		if (group->out_of_flow || group->style->display != CSS_DISPLAY_TABLE_ROW_GROUP)
			continue;

		/* The extent of its rows. */
		any = 0;
		top = cursor;
		bottom = cursor;
		for (row = group->first_child; row != NULL; row = row->next) {
			if (row->out_of_flow || row->style->display != CSS_DISPLAY_TABLE_ROW)
				continue;
			if (!any || row->y < top)
				top = row->y;
			if (!any || row->y + row->height > bottom)
				bottom = row->y + row->height;
			any = 1;
		}

		/* The group's box, with no margins, borders or paddings of its own. */
		group->cover_known = 0;
		memset(group->margin, 0, sizeof(group->margin));
		memset(group->border, 0, sizeof(group->border));
		memset(group->padding, 0, sizeof(group->padding));
		group->x = edge;
		group->y = top;
		group->width = used - 2 * edge;
		if (group->width < 0)
			group->width = 0;
		group->height = bottom - top;
		group->collapsed_top = layout_margin_zero();
		group->collapsed_bottom = layout_margin_zero();

		/* Its rows, relative to it. */
		for (row = group->first_child; row != NULL; row = row->next) {
			if (row->out_of_flow || row->style->display != CSS_DISPLAY_TABLE_ROW)
				continue;
			row->x -= edge;
			row->y -= top;
		}
	}
}

/*
 * Makes the spacing of a table whose borders collapse: none between the
 * cells and at the edges (the cells' and the table's borders are half the
 * borders resolved where they are shared, layout_table_collapse).
 */
static void
table_collapse(
	struct table_state *state)
{
	/* No spacing. */
	state->across = 0;
	state->down = 0;
	state->edge_x = 0;
	state->edge_y = 0;
}

/* Ranks a border style for an edge whose borders are equally wide: double over solid, dashed, dotted, ridge, outset, groove, inset. */
static int
table_style_rank(
	int style)
{
	/* The order of CSS 2's conflict resolution. */
	switch (style) {
	case CSS_BORDER_DOUBLE:
		return 8;
	case CSS_BORDER_SOLID:
		return 7;
	case CSS_BORDER_DASHED:
		return 6;
	case CSS_BORDER_DOTTED:
		return 5;
	case CSS_BORDER_RIDGE:
		return 4;
	case CSS_BORDER_OUTSET:
		return 3;
	case CSS_BORDER_GROOVE:
		return 2;
	case CSS_BORDER_INSET:
		return 1;
	default:
		return 0;
	}
}

/*
 * Offers a box's border on one of its sides for an edge: hidden takes the
 * edge whatever else is offered, none never does, a wider border wins, then
 * the higher ranked style; what was offered first wins a tie (the caller
 * offers a cell before a row, a row group and the table, and the cell
 * before or above the edge first).
 */
static void
table_offer(
	struct layout_collapsed_side *edge,
	int *hidden,
	const struct layout_box *from,
	int side)
{
	layout_unit width;
	int style;

	/* A hidden border took the edge, or takes it. */
	if (from == NULL || *hidden)
		return;
	style = from->style->border_style[side];
	if (style == CSS_BORDER_HIDDEN) {
		*hidden = 1;
		edge->width = 0;
		edge->from = NULL;
		return;
	}

	/* None never wins; a wider border, then a higher ranked style, does. */
	if (style == CSS_BORDER_NONE)
		return;
	width = layout_from_px(from->style->border_width[side]);
	if (edge->from != NULL) {
		if (width < edge->width)
			return;
		if (width == edge->width &&
		    table_style_rank(style) <= table_style_rank(edge->from->style->border_style[edge->from_side]))
			return;
	}
	edge->width = width;
	edge->from = from;
	edge->from_side = side;
}

/* Gives a cell's side what an edge it shares along it resolved to: the widest such edge, and whether the cell paints the side. */
static void
table_take(
	struct layout_collapsed *own,
	int side,
	const struct layout_collapsed_side *edge,
	int paints)
{
	/* The widest edge along the side. */
	if (edge->width > own->side[side].width || (own->side[side].from == NULL && edge->from != NULL && edge->width == own->side[side].width))
		own->side[side] = *edge;

	/* The cell painted after the other one paints the edge (over the other's background). */
	if (paints && edge->from != NULL && edge->width > 0)
		own->paints |= 1U << side;
}

/* Gives a box its record of resolved borders in the tree's arena (the one it has, made again from nothing). */
static struct layout_collapsed *
table_collapsed_take(
	struct layout_tree *tree,
	struct layout_box *box)
{
	/* A record of this tree is used again. */
	if (box->collapsed == NULL || box->born != tree->serial)
		box->collapsed = wb_arena_alloc(&tree->arena, sizeof(*box->collapsed));
	if (box->collapsed != NULL)
		memset(box->collapsed, 0, sizeof(*box->collapsed));
	return box->collapsed;
}

/* The row group a row is in, or NULL. */
static const struct layout_box *
table_row_group(
	const struct table_state *state,
	size_t row)
{
	const struct layout_box *box;

	box = *(struct layout_box *const *)wb_vector_at(&state->rows, row);
	if (box->parent != NULL && box->parent->style->display == CSS_DISPLAY_TABLE_ROW_GROUP)
		return box->parent;
	return NULL;
}

/*
 * Resolves the borders of a table whose borders collapse, with its box tree
 * (its rows and cells, and their styles, decide them): every edge between
 * two slots of the grid, and at the table's edges, takes the border that
 * wins among those of the cells on both sides, the rows and row groups it
 * bounds and the table (CSS 2's conflict resolution); each cell records
 * the widest edge along each side, and the table the widest along each of
 * its edges.  Column elements take no part.
 */
int
layout_table_collapse(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct table_state state;
	struct layout_collapsed_side edge;
	struct layout_collapsed *table;
	const struct table_cell *cell;
	const struct layout_box *row;
	const struct layout_box *group;
	const struct layout_box *group_above;
	layout_unit outer[4];
	size_t number;
	size_t next;
	size_t index;
	long *above;
	long *below;
	long *swap;
	long first;
	long second;
	int column;
	int start;
	int end;
	int span;
	int hidden;
	int error;

	/* The rows and cells. */
	memset(&state, 0, sizeof(state));
	wb_vector_init(&state.rows, sizeof(struct layout_box *));
	wb_vector_init(&state.cells, sizeof(struct table_cell));
	error = table_collect(box, &state);
	table = table_collapsed_take(tree, box);
	if (error == 0 && table == NULL)
		error = ENOMEM;
	for (index = 0; index < state.cells.count && error == 0; index++) {
		cell = wb_vector_at(&state.cells, index);
		if (table_collapsed_take(tree, cell->box) == NULL)
			error = ENOMEM;
	}
	if (error != 0 || state.cells.count == 0 || state.columns <= 0) {
		table_release(&state);
		return error;
	}

	/* The cells over each slot of the row above an edge and of the row below it (-1 for none). */
	above = malloc((size_t)state.columns * sizeof(*above));
	below = malloc((size_t)state.columns * sizeof(*below));
	if (above == NULL || below == NULL) {
		free(above);
		free(below);
		table_release(&state);
		return ENOMEM;
	}
	for (column = 0; column < state.columns; column++)
		above[column] = -1;
	memset(outer, 0, sizeof(outer));
	start = box->style->direction == CSS_DIRECTION_RTL ? CSS_RIGHT : CSS_LEFT;
	end = box->style->direction == CSS_DIRECTION_RTL ? CSS_LEFT : CSS_RIGHT;

	/* Each row, and the edge above it (the last edge is below the last row). */
	next = 0;
	for (number = 0; number <= state.rows.count; number++) {
		/* The cells over the row's slots: those from above that span down into it, and its own. */
		for (column = 0; column < state.columns; column++) {
			below[column] = -1;
			if (number < state.rows.count && above[column] >= 0) {
				cell = wb_vector_at(&state.cells, (size_t)above[column]);
				if (cell->row + (size_t)cell->row_span > number)
					below[column] = above[column];
			}
		}
		while (number < state.rows.count && next < state.cells.count) {
			cell = wb_vector_at(&state.cells, next);
			if (cell->row != number)
				break;
			for (span = 0; span < cell->span && cell->column + span < state.columns; span++)
				below[cell->column + span] = (long)next;
			next++;
		}
		row = number < state.rows.count ? *(struct layout_box **)wb_vector_at(&state.rows, number) : NULL;
		group = number < state.rows.count ? table_row_group(&state, number) : NULL;
		group_above = number > 0 ? table_row_group(&state, number - 1U) : NULL;

		/* The edge above the row: the cells above and below it, the rows and row groups it bounds, the table at its top and bottom. */
		for (column = 0; column < state.columns; column++) {
			first = above[column];
			second = below[column];
			if (first == second && first >= 0)
				continue;
			memset(&edge, 0, sizeof(edge));
			hidden = 0;
			if (first >= 0)
				table_offer(&edge, &hidden, ((const struct table_cell *)wb_vector_at(&state.cells, (size_t)first))->box, CSS_BOTTOM);
			if (second >= 0)
				table_offer(&edge, &hidden, ((const struct table_cell *)wb_vector_at(&state.cells, (size_t)second))->box, CSS_TOP);
			if (number > 0)
				table_offer(&edge, &hidden, *(struct layout_box **)wb_vector_at(&state.rows, number - 1U), CSS_BOTTOM);
			if (row != NULL)
				table_offer(&edge, &hidden, row, CSS_TOP);
			if (group_above != NULL && group_above != group)
				table_offer(&edge, &hidden, group_above, CSS_BOTTOM);
			if (group != NULL && group != group_above)
				table_offer(&edge, &hidden, group, CSS_TOP);
			if (number == 0)
				table_offer(&edge, &hidden, box, CSS_TOP);
			if (number == state.rows.count)
				table_offer(&edge, &hidden, box, CSS_BOTTOM);
			if (first >= 0)
				table_take(((const struct table_cell *)wb_vector_at(&state.cells, (size_t)first))->box->collapsed, CSS_BOTTOM, &edge, second < first);
			if (second >= 0)
				table_take(((const struct table_cell *)wb_vector_at(&state.cells, (size_t)second))->box->collapsed, CSS_TOP, &edge, first < second);
			if (number == 0 && edge.width > outer[CSS_TOP])
				outer[CSS_TOP] = edge.width;
			if (number == state.rows.count && edge.width > outer[CSS_BOTTOM])
				outer[CSS_BOTTOM] = edge.width;
		}

		/* The edges between the row's slots: the cells before and after them, the row and its group and the table at its start and end. */
		for (column = 0; row != NULL && column <= state.columns; column++) {
			first = column > 0 ? below[column - 1] : -1;
			second = column < state.columns ? below[column] : -1;
			if (first == second && (first >= 0 || (column > 0 && column < state.columns)))
				continue;
			memset(&edge, 0, sizeof(edge));
			hidden = 0;
			if (first >= 0)
				table_offer(&edge, &hidden, ((const struct table_cell *)wb_vector_at(&state.cells, (size_t)first))->box, end);
			if (second >= 0)
				table_offer(&edge, &hidden, ((const struct table_cell *)wb_vector_at(&state.cells, (size_t)second))->box, start);
			if (column == 0 || column == state.columns) {
				table_offer(&edge, &hidden, row, column == 0 ? start : end);
				table_offer(&edge, &hidden, group, column == 0 ? start : end);
				table_offer(&edge, &hidden, box, column == 0 ? start : end);
			}
			if (first >= 0)
				table_take(((const struct table_cell *)wb_vector_at(&state.cells, (size_t)first))->box->collapsed, end, &edge, second < first);
			if (second >= 0)
				table_take(((const struct table_cell *)wb_vector_at(&state.cells, (size_t)second))->box->collapsed, start, &edge, first < second);
			if (column == 0 && edge.width > outer[start])
				outer[start] = edge.width;
			if (column == state.columns && edge.width > outer[end])
				outer[end] = edge.width;
		}

		/* The row below the next edge. */
		swap = above;
		above = below;
		below = swap;
	}

	/* The table's edges: the widest along each, painted by its cells. */
	for (column = 0; column < 4; column++)
		table->side[column].width = outer[column];
	free(above);
	free(below);
	table_release(&state);
	return 0;
}

/*
 * Lays a cell out as a block whose border box is a width, as tall as its
 * content or, when it is not negative, with a content height (its style's
 * sizes and margins are put back afterwards); reports the content height
 * its own height in pixels asks for (0 when none).
 */
static int
table_lay_cell(
	struct layout_tree *tree,
	struct layout_box *cell,
	layout_unit table_width,
	layout_unit width,
	layout_unit height,
	layout_unit *wanted)
{
	struct table_sizes saved;
	struct css_style *style;
	layout_unit content;
	int side;
	int error;

	/* Keeps the style's sizes and margins, which the layout in the column overrides. */
	style = layout_style_w(tree, cell);
	if (style == NULL)
		return ENOMEM;
	saved.box_sizing = style->box_sizing;
	saved.width = style->width;
	saved.min_width = style->min_width;
	saved.max_width = style->max_width;
	saved.height = style->height;
	saved.min_height = style->min_height;
	saved.max_height = style->max_height;
	memcpy(saved.margin, style->margin, sizeof(saved.margin));
	memcpy(saved.padding, style->padding, sizeof(saved.padding));

	/* The content width the border box leaves; a cell has no margins, and its content's height (the row's is set later). */
	layout_box_model(cell, table_width);
	content = width - table_frame(cell);
	if (content < 0) {
		/* Paddings wider than the column leave no content, and the cell is as wide as the column. */
		cell->padding[CSS_RIGHT] += content;
		if (cell->padding[CSS_RIGHT] < 0)
			cell->padding[CSS_RIGHT] = 0;
		content = 0;
	}
	style->box_sizing = CSS_BOX_SIZING_CONTENT;
	style->width.unit = CSS_UNIT_PX;
	style->width.value = layout_to_px(content);
	style->width.offset = 0;
	style->min_width.unit = CSS_UNIT_PX;
	style->min_width.value = 0;
	style->max_width.unit = CSS_UNIT_NONE;
	style->height.unit = CSS_UNIT_AUTO;
	if (height >= 0) {
		style->height.unit = CSS_UNIT_PX;
		style->height.value = layout_to_px(height);
		style->height.offset = 0;
	}
	style->min_height.unit = CSS_UNIT_PX;
	style->min_height.value = 0;
	style->max_height.unit = CSS_UNIT_NONE;
	for (side = 0; side < 4; side++) {
		style->margin[side].unit = CSS_UNIT_PX;
		style->margin[side].value = 0;
		style->margin[side].offset = 0;

		/* A percentage of a padding is of the table, not of the column. */
		style->padding[side].unit = CSS_UNIT_PX;
		style->padding[side].value = layout_to_px(cell->padding[side]);
		style->padding[side].offset = 0;
	}

	/* The layout in the column. */
	error = layout_block_kept(tree, cell, width);

	/* The style is the cell's own again. */
	style->box_sizing = saved.box_sizing;
	style->width = saved.width;
	style->min_width = saved.min_width;
	style->max_width = saved.max_width;
	style->height = saved.height;
	style->min_height = saved.min_height;
	style->max_height = saved.max_height;
	memcpy(style->margin, saved.margin, sizeof(saved.margin));
	memcpy(style->padding, saved.padding, sizeof(saved.padding));

	/* Reports a cell that could not be laid out. */
	if (error != 0)
		return error;

	/* The content height its own height asks for (the frame comes off a border-box height). */
	*wanted = 0;
	if (saved.height.unit == CSS_UNIT_PX) {
		*wanted = layout_from_px(saved.height.value);
		if (saved.box_sizing == CSS_BOX_SIZING_BORDER)
			*wanted -= table_frame_down(cell);
		if (*wanted < 0)
			*wanted = 0;
	}

	/* Succeeded: the cell is laid out in its column. */
	return 0;
}

/* Tells whether a cell is one its row aligns by the baseline: any but one aligned to the top, the middle or the bottom. */
static int
table_cell_aligns(
	const struct layout_box *cell)
{
	int align;

	align = layout_content_valign(cell);
	return align != CSS_VALIGN_TOP && align != CSS_VALIGN_MIDDLE && align != CSS_VALIGN_BOTTOM;
}

/*
 * Finds each row's baseline, the farthest down the first baselines of the
 * cells it aligns lie (a spanning cell counts in the row it starts in), and
 * makes a row tall enough for what a one-row cell holds below its own once
 * the cell is moved down to the row's.
 */
static void
table_row_baselines(
	struct table_state *state,
	layout_unit *baselines,
	layout_unit *heights)
{
	struct table_cell *cell;
	layout_unit need;
	size_t index;
	int aligns;
	int found;

	/* Each aligned cell's baseline, and the lowest in its row. */
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);
		cell->baseline = 0;
		cell->has_baseline = 0;
		aligns = table_cell_aligns(cell->box);
		if (!aligns || cell->row >= state->rows.count)
			continue;
		found = layout_first_baseline(cell->box, &cell->baseline);
		if (!found)
			continue;
		cell->has_baseline = 1;
		if (cell->baseline > baselines[cell->row])
			baselines[cell->row] = cell->baseline;
	}

	/* The room a moved cell needs: the row's baseline and what the cell holds below its own. */
	for (index = 0; index < state->cells.count; index++) {
		cell = wb_vector_at(&state->cells, index);
		if (!cell->has_baseline || cell->row_span != 1)
			continue;
		need = baselines[cell->row] + cell->box->height + table_frame_down(cell->box) - cell->baseline;
		if (need > heights[cell->row])
			heights[cell->row] = need;
	}
}

/* Tells whether a cell's lines run down in a table laid out in horizontal lines. */
static int
table_cell_across(
	const struct layout_tree *tree,
	const struct layout_box *cell)
{
	/* A table in vertical lines has its cells turned with it. */
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	return layout_physical_mode(cell) != CSS_WRITING_HORIZONTAL_TB;
}

/* The content height a cell whose lines run down asks for in pixels, which its lines are broken in, or -1. */
static layout_unit
table_height_across(
	const struct layout_tree *tree,
	const struct layout_box *cell)
{
	layout_unit height;
	int across;

	across = table_cell_across(tree, cell);
	if (!across || cell->style->height.unit != CSS_UNIT_PX)
		return -1;

	/* The frame comes off a border-box height. */
	height = layout_from_px(cell->style->height.value);
	if (cell->style->box_sizing == CSS_BOX_SIZING_BORDER)
		height -= table_frame_down(cell);
	if (height < 0)
		height = 0;
	return height;
}

/*
 * Lays out a cell whose lines run down again, in the content height its rows
 * give it, and moves its content across the cell by its vertical-align.
 */
static int
table_settle_across(
	struct layout_tree *tree,
	struct layout_box *cell,
	layout_unit table_width,
	layout_unit height)
{
	struct layout_box *child;
	layout_unit wanted;
	layout_unit x;
	layout_unit slack;
	layout_unit used;
	size_t index;
	int align;
	int leftward;
	int error;

	/* The place in the row holds while the cell is laid out. */
	x = cell->x;
	error = table_lay_cell(tree, cell, table_width, cell->width + table_frame(cell), height, &wanted);
	if (error != 0)
		return error;
	cell->x = x;
	cell->y = 0;
	cell->height = height;

	/* How far the content reaches from the side its first line is at. */
	leftward = layout_physical_mode(cell) == CSS_WRITING_VERTICAL_RL;
	used = 0;
	for (index = 0; cell->children_inline && index < cell->line_count; index++) {
		slack = cell->lines[index].y + cell->lines[index].height;
		if (leftward)
			slack = cell->width - cell->lines[index].y;
		if (slack > used)
			used = slack;
	}
	for (child = cell->first_child; !cell->children_inline && child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		slack = child->x + table_frame(child) + child->width + child->margin[CSS_RIGHT];
		if (leftward)
			slack = cell->width - child->x + child->margin[CSS_LEFT];
		if (slack > used)
			used = slack;
	}

	/* The room beyond it is shared by the alignment. */
	slack = cell->width - used;
	align = layout_content_valign(cell);
	if (align == CSS_VALIGN_MIDDLE)
		slack /= 2;
	if (slack <= 0 || (align != CSS_VALIGN_MIDDLE && align != CSS_VALIGN_BOTTOM))
		return 0;

	/* A line's place down its block is across the cell here, from the left as a box's. */
	if (leftward)
		slack = -slack;

	/* What the cell covered is not what its moved content covers. */
	cell->cover_known = 0;
	for (index = 0; cell->children_inline && index < cell->line_count; index++)
		cell->lines[index].y += slack;
	table_shift_across(cell, slack, !cell->children_inline);

	/* Succeeded: the content is aligned. */
	return 0;
}

/* Moves the boxes a box places to the right by an offset: all of them, or, among inline content, those that are not in the lines. */
static void
table_shift_across(
	struct layout_box *box,
	layout_unit offset,
	int all)
{
	struct layout_box *child;

	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			child->static_x += offset;
		else if (all || child->floating != CSS_FLOAT_NONE || child->atomic || child->svg_foreign)
			child->x += offset;
		else if (child->kind == LAYOUT_INLINE)
			table_shift_across(child, offset, 0);
	}
}

/* Moves a laid out cell's content down by an offset: its lines, or its child boxes (floats and boxes out of the flow too). */
static void
table_shift(
	struct layout_box *cell,
	layout_unit offset)
{
	struct layout_box *child;
	size_t index;

	/* What the cell covered is not what its moved content covers. */
	cell->cover_known = 0;

	/* The lines of a cell of inline content. */
	if (cell->children_inline) {
		for (index = 0; index < cell->line_count; index++)
			cell->lines[index].y += offset;
	}

	/* The child boxes (the floats and inline blocks of inline content are placed relative to the cell too). */
	for (child = cell->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			child->static_y += offset;
			continue;
		}

		/* A box in the flow, a float or an inline block; an inline box is moved with the lines, but not the ones inside it. */
		if (!cell->children_inline || child->floating != CSS_FLOAT_NONE || child->atomic || child->svg_foreign)
			child->y += offset;
		else if (child->kind == LAYOUT_INLINE)
			layout_shift_inline_content(child, offset);
	}
}

/* Frees a table's layout state. */
static void
table_release(
	struct table_state *state)
{
	/* The columns, rows and cells. */
	free(state->least);
	free(state->most);
	free(state->fixed);
	free(state->percent);
	free(state->widths);
	free(state->free_from);
	wb_vector_release(&state->rows);
	wb_vector_release(&state->cells);
}

/* Finds the content width of a table whose border box is as wide as its widest caption's narrowest width (0 with none). */
static int
table_caption_least(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *caption_least)
{
	struct layout_box *child;
	layout_unit least;
	layout_unit widest;
	int error;

	/* The widest caption's narrowest margin box. */
	widest = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->style->display != CSS_DISPLAY_TABLE_CAPTION)
			continue;
		error = layout_min_content(tree, child, &least);
		if (error != 0)
			return error;

		/* The caption's own margins, borders and padding count. */
		least += child->margin[CSS_LEFT] + child->margin[CSS_RIGHT] + table_frame(child);
		if (least > widest)
			widest = least;
	}

	/* The table's borders and padding are under the caption too. */
	widest -= table_frame(box);
	if (widest < 0)
		widest = 0;

	/* Succeeded: the narrowest content width. */
	*caption_least = widest;
	return 0;
}

/* Measures a box's borders and paddings across. */
static layout_unit
table_frame(
	const struct layout_box *box)
{
	/* The four. */
	return box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
}

/* Measures a box's borders and paddings down. */
static layout_unit
table_frame_down(
	const struct layout_box *box)
{
	/* The four. */
	return box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
}
