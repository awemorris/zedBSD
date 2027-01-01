/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Grid layout, the common part of CSS Grid Layout 1: the
 * explicit column and row templates (lengths, percentages, fr, auto,
 * minmax()'s minimum), items placed by line numbers (negative from the
 * end) and spans or else row after row in the first cells that are free
 * (with row dense backfilling earlier holes),
 * implicit auto tracks for what goes past the templates, row/column sparse
 * and dense auto-placement, the gaps, and
 * each item laid out as a block in its area and aligned in it
 * (align-self, align-items).  Columns are sized in three steps: the fixed
 * ones, then the auto ones at their items' content width, then the fr
 * ones sharing what is left (auto columns share it when there is no fr);
 * rows are as tall as their items unless the template fixes them.  Direct
 * absolute children with definite lines use their area's static origin in
 * horizontal LTR/RTL grids, without taking part in track sizing.  Not in
 * this pass: named lines and areas, full inline-axis
 * alignment, order, full baseline alignment, subgrid, and auto-fill and auto-fit.
 */

#include "layout/layout.h"
#include "layout/grid-track.h"
#include "layout/profile.h"

#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/*
 * How many subgrids orthogonal to their parents may be nested.  A parent lays
 * such a subgrid out several times over to size its tracks, and each of those
 * does the same to the ones inside, so the time multiplies with every level:
 * one deeper than this has tracks of its own.
 */
#define GRID_ORTHOGONAL_SUBGRIDS 4

/*
 * One item on its way through the algorithm: its box, and its area's
 * first column and row and how many of each it spans.
 */
struct grid_item {
	struct layout_box *box;
	int column;
	int column_span;
	int row;
	int row_span;
};

/*
 * The grid being laid out: its items, its columns' and rows' sizes and
 * offsets, and which cells are taken (rows of column_count cells).
 */
struct grid_state {
	struct grid_item *items;
	size_t item_count;
	int column_count;
	int row_count;
	layout_unit *columns;
	layout_unit *rows;
	unsigned char *taken;
	int taken_rows;
	/* Tracks of an auto-fit repeat that no item uses: they take no room (NULL when none). */
	unsigned char *column_collapsed;
	unsigned char *row_collapsed;
	/* Whether an item aligns by a baseline across the columns, and across the rows. */
	int column_baselines;
	int row_baselines;
	/* The height the rows gave before percentage rows were resolved against it (-1 when the rows' own sum is the height). */
	layout_unit intrinsic_height;
};

/*
 * The part of an item's style that its layout in its area overrides, kept
 * to be put back afterwards.
 */
struct grid_sizes {
	int box_sizing;
	struct css_length width;
	struct css_length min_width;
	struct css_length max_width;
	struct css_length height;
	struct css_length min_height;
	struct css_length max_height;
	struct css_length margin[4];
};

/* The sizing entries of one axis (below), which the baseline functions take. */
struct grid_flat;
struct grid_flat_list;

static int grid_fixed_rows_height(const struct layout_box *box, const struct grid_item *item, layout_unit gap, layout_unit *height);
static int grid_single_row_height(const struct layout_tree *tree, const struct layout_box *box, int row_count, const struct grid_item *item, layout_unit *height);
static int grid_normal_starts(const struct layout_box *box, const struct layout_box *grid, int inline_axis, int height_known);
static int grid_ratio_stretched(const struct layout_box *box, const struct layout_box *grid, int *fit);
static int grid_ratio_outgrows(const struct layout_tree *tree, struct layout_box *box, const struct grid_state *grid, const struct grid_item *item, layout_unit column_gap, layout_unit row_gap);
static int grid_fixed_area_height(const struct layout_box *box, const struct grid_item *item, layout_unit gap, layout_unit *height);
static void grid_keep_flow(struct layout_box *box, const struct grid_state *grid, layout_unit column_gap, layout_unit row_gap, layout_unit shift, layout_unit row_shift);
static int grid_save_used_tracks(struct layout_tree *tree, struct layout_box *box, const struct grid_state *grid);
static int grid_copy_used_axis(struct layout_tree *tree, const layout_unit *sizes, int count, double **copy);
static int grid_layout(struct layout_tree *tree, struct layout_box *box, struct layout_profile *profile);
static int grid_collect(struct layout_box *box, struct grid_state *grid);
static int grid_vertical_fixed(struct layout_tree *tree, struct layout_box *box, int *handled);
static int grid_vertical_auto(struct layout_tree *tree, struct layout_box *box, int *handled);
static void grid_resolve(const struct css_grid_place *place, int explicit_count, int *start, int *span);
static void grid_static_position(struct layout_box *box, const struct grid_state *grid,
    layout_unit column_gap, layout_unit row_gap, layout_unit shift, layout_unit row_shift);
static void grid_static_vertical_start(struct layout_box *box);
static void grid_abspos_one(struct layout_box *box, struct layout_box *child, const struct grid_state *grid, layout_unit column_gap, layout_unit row_gap, layout_unit shift, layout_unit row_shift, layout_unit off_x, layout_unit off_y, int direct);
static void grid_abspos_deeper(struct layout_box *box, struct layout_box *walk, const struct grid_state *grid, layout_unit column_gap, layout_unit row_gap, layout_unit shift, layout_unit row_shift, layout_unit off_x, layout_unit off_y, int depth);
static void grid_abspos_areas(struct layout_box *box, const struct grid_state *grid,
    layout_unit column_gap, layout_unit row_gap, layout_unit shift, layout_unit row_shift);
static int grid_place(struct grid_state *grid, int auto_flow);
static int grid_place_row(struct grid_state *grid, int dense);
static void grid_subgrid_keep(const struct layout_box *sub, struct grid_state *grid);
static int grid_free_column(struct grid_state *grid, struct grid_item *item);
static int grid_fits(const struct grid_state *grid, int row, int column, int row_span, int column_span);
static int grid_take(struct grid_state *grid, struct grid_item *item);
static const struct css_track *grid_column_track(const struct css_style *style, int column);
static const struct css_track *grid_row_track(const struct css_style *style, int row);
static int grid_size_columns(struct layout_tree *tree, struct layout_box *box, struct grid_state *grid, layout_unit gap);
static int grid_lay_item(struct layout_tree *tree, struct layout_box *item, layout_unit width, int justify);
static int grid_orthogonal_measure(struct layout_tree *tree, struct grid_item *item, layout_unit width, int justify, int squeezed);
static int grid_rows_squeeze(const struct layout_box *box, const struct grid_item *item);
static int grid_orthogonal_changes(const struct grid_state *grid, const struct grid_item *item, layout_unit gap);
static layout_unit grid_ratio_height(const struct layout_tree *tree, struct layout_box *item, layout_unit width);
static layout_unit grid_transfer_ratio_width(const struct layout_box *item, int box_sizing, layout_unit content_height, layout_unit frame_x, layout_unit frame_y);
static int grid_stretch_asked(const struct layout_box *item);
static int grid_size_rows(struct layout_tree *tree, struct layout_box *box, struct grid_state *grid, layout_unit *gap_io);
static const struct css_style *grid_inner_style(const struct layout_box *box);
static int grid_subgrid_orthogonal(const struct layout_box *sub);
static int grid_subgrid_turns(const struct layout_box *sub);
static int grid_subgrid_own_axis(const struct layout_box *sub, int columns);
static int grid_subgrid_span(const struct layout_box *sub, int columns);
static void grid_subgrid_spans(struct layout_box *child, const struct grid_item *item);
static int grid_axis_side(const struct css_style *style, int columns, int start);
static int grid_subgrid_axis(const struct layout_box *box, int columns);
static int grid_percent_below(const struct layout_box *box, int depth);
static int grid_hint_rows_height(const struct layout_box *box, const struct grid_item *item, layout_unit gap, layout_unit *height);
static int grid_given_rows_height(const struct layout_box *box, const struct grid_item *item, layout_unit gap, layout_unit *height);
static int grid_subgrid_flipped(const struct layout_box *sub, int columns);
static int grid_subgrid_clamp_area(int area_start, int area_end, int first, int span, int flipped, int *out_start, int *out_end);
static int grid_subgrid_outer_areas(struct layout_tree *tree, struct layout_box *sub, int columns, const struct layout_box *parent, int first);
static int grid_subgrid_prepare(struct layout_tree *tree, struct layout_box *sub, const struct layout_box *parent, int column_first, int row_first);
static int grid_subgrid_preset(struct layout_tree *tree, struct layout_box *sub, int columns, const layout_unit *sizes, int first, int tracks, layout_unit gap);
static int grid_subgrid_record(struct layout_tree *tree, struct layout_box *box, const struct grid_state *grid, int columns);
static int grid_subgrid_measure(struct layout_tree *tree, struct layout_box *box, int nested);
static int grid_subgrid_measure_one(struct layout_tree *tree, struct layout_box *sub);
static int grid_flat_orthogonal(struct grid_flat_list *list, struct layout_box *sub, int columns, int first, layout_unit edge_start, layout_unit edge_end, layout_unit half, int flipped);
static int grid_holds_grid(const struct layout_box *item);
static int grid_item_aligns_baseline(const struct layout_box *container, const struct layout_box *child, int columns, int *last);
static int grid_measure_baseline(struct layout_tree *tree, struct layout_box *box, const struct grid_state *grid, struct grid_flat *entry);
static int grid_size_cyclic(const struct layout_box *box, const struct grid_flat *entry, int columns);
static void grid_entry_baseline(struct grid_flat *entry, const struct layout_box *box, const struct layout_box *container, int columns, int last, int rtl);
static void grid_group_baselines(struct grid_flat_list *list, int rtl);
static int grid_flat_group(const struct grid_flat *entry, int rtl);
static int grid_flat_baselines(struct grid_flat_list *list, const struct layout_box *box, int columns);
static int grid_align_baselines(struct layout_box *box, struct grid_state *grid, int columns, layout_unit gap);
static int grid_relays(const struct layout_box *box, const struct layout_box *item);
static int grid_relay_item(struct layout_tree *tree, struct layout_box *item, layout_unit width, layout_unit height, int align);
static layout_unit grid_clamp_height(const struct layout_box *item, layout_unit content, layout_unit area, layout_unit frame);
static layout_unit grid_keyword_height(const struct layout_box *item, layout_unit content, layout_unit own);
static int grid_width_limit(struct layout_tree *tree, struct layout_box *item, const struct css_length *limit, layout_unit area, layout_unit *bound);
static layout_unit grid_clamp_unit(int64_t value);
static layout_unit grid_area_content(const struct layout_box *item, layout_unit area, layout_unit frame);
static layout_unit grid_outer_height(const struct layout_box *item);
static layout_unit grid_percent_limit(layout_unit whole, const struct css_length *length);
static layout_unit grid_track_length(const struct css_length *length, layout_unit whole, int measuring);
static void grid_release(struct grid_state *grid);
static int grid_expand_axis(struct layout_tree *tree, struct layout_box *box, int columns, layout_unit available, layout_unit gap, int at_least);
static int grid_expand_repeats(struct layout_tree *tree, struct layout_box *box);
static layout_unit grid_repeat_gap(const struct css_length *length, layout_unit content, int definite);
static void grid_height_limits(const struct layout_tree *tree, const struct layout_box *box, layout_unit *maximum, layout_unit *minimum);
static layout_unit grid_held_height(const struct layout_tree *tree, const struct layout_box *box, layout_unit content);
static int grid_collapse_tracks(struct layout_box *box, struct grid_state *grid);
static void grid_distribute(int value, int reversed, layout_unit free_space, int tracks, layout_unit *offset, layout_unit *extra);
static int grid_live_tracks(const unsigned char *collapsed, int count);
static layout_unit grid_fixed_row_gap(const struct layout_tree *tree, const struct layout_box *box);
static int grid_ratio_width(const struct layout_tree *tree, const struct layout_box *box, int row_count, const struct grid_item *item, layout_unit gap, layout_unit *width);
static int grid_ratio_width_floored(const struct layout_box *item);
static int grid_ratio_content_floor(struct layout_tree *tree, struct layout_box *item, struct css_style *own, int box_sizing, layout_unit *limit);
static int grid_ratio_limit(struct layout_tree *tree, struct layout_box *item, layout_unit *content);
static layout_unit grid_ratio_sized_height(const struct css_style *own, layout_unit sized_width, layout_unit frame);
static int grid_content_stretches(int value);
static int grid_ratio_floor(struct layout_tree *tree, struct layout_box *item, int grows, layout_unit frame, layout_unit margins, layout_unit *width);

/* The size one track of a repeat is counted at: its definite maximum, else its minimum. */
static layout_unit
grid_repeat_track(
	const struct css_track *track,
	layout_unit basis)
{
	const struct css_length *length;

	layout_unit size;
	layout_unit least;

	length = &track->size;
	if (track->kind != CSS_TRACK_LENGTH)
		length = &track->minimum;
	size = 0;
	if (length->unit == CSS_UNIT_PX)
		size = layout_from_px(length->value);
	else if (css_length_relative(length) && basis >= 0)
		size = layout_length_percent(basis, length);

	/* A maximum below the minimum counts as the minimum. */
	if (track->kind == CSS_TRACK_LENGTH && track->minimum_rule != 0) {
		least = 0;
		if (track->minimum.unit == CSS_UNIT_PX)
			least = layout_from_px(track->minimum.value);
		else if (css_length_relative(&track->minimum) && basis >= 0)
			least = layout_length_percent(basis, &track->minimum);
		if (least > size)
			size = least;
	}
	return size;
}

/*
 * Puts an auto-fill or auto-fit repeat's tracks in a template as many
 * times as fill the available size (once when it is indefinite).
 */
static int
grid_expand_axis(
	struct layout_tree *tree,
	struct layout_box *box,
	int columns,
	layout_unit available,
	layout_unit gap,
	int at_least)
{
	struct css_style *style;
	struct css_track *tracks;
	struct css_track_repeat *repeat;
	int *count;
	int error;
	int64_t others;
	int64_t pattern;
	int64_t denominator;
	int64_t numerator;
	int64_t fitting;
	int others_count;
	int times;
	int index;
	int tail;

	/* The axis of the box's own style and tracks. */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	tracks = box->own_rows;
	count = &style->row_count;
	repeat = &style->row_repeat;
	if (columns) {
		tracks = box->own_columns;
		count = &style->column_count;
		repeat = &style->column_repeat;
	}

	/* A template with no automatic repeat stays as it is. */
	if (repeat->length <= 0 || repeat->at + repeat->length > *count)
		return 0;

	/* A template that is already expanded returns to its single repeat first. */
	if (repeat->count > 1) {
		tail = *count - (repeat->at + repeat->length * repeat->count);
		memmove(&tracks[repeat->at + repeat->length],
		    &tracks[repeat->at + repeat->length * repeat->count],
		    (size_t)tail * sizeof(tracks[0]));
		*count -= repeat->length * (repeat->count - 1);
	}
	repeat->count = 1;

	/* The repeats that fit: the other tracks and the gaps come out of the room first (a layout unit does not hold every sum of them). */
	fitting = 1;
	if (available >= 0) {
		others = 0;
		others_count = 0;
		for (index = 0; index < *count; index++) {
			if (index >= repeat->at && index < repeat->at + repeat->length)
				continue;
			others += grid_repeat_track(&tracks[index], available);
			others_count++;
		}
		pattern = 0;
		for (index = repeat->at; index < repeat->at + repeat->length; index++)
			pattern += grid_repeat_track(&tracks[index], available);
		denominator = pattern + (int64_t)gap * repeat->length;
		numerator = (int64_t)available - others - (int64_t)gap * (others_count - 1);
		if (denominator > 0 && numerator > denominator)
			fitting = numerator / denominator;

		/* Sized by a minimum alone, the room has to be reached: the next repeat that covers it. */
		if (at_least && denominator > 0 && numerator > denominator * fitting)
			fitting++;
	}

	/* No more repeats than the template has room for beside its other tracks. */
	times = (CSS_TRACKS - (*count - repeat->length)) / repeat->length;
	if (fitting < times)
		times = (int)fitting;
	if (times <= 1)
		return 0;

	/* Room for the repeats, which may move the tracks. */
	error = layout_box_tracks_room(tree, box, columns, *count + repeat->length * (times - 1));
	if (error != 0)
		return error;
	tracks = box->own_rows;
	if (columns)
		tracks = box->own_columns;

	/* Shifts the tracks after the pattern and copies the pattern. */
	tail = *count - (repeat->at + repeat->length);
	memmove(&tracks[repeat->at + repeat->length * times],
	    &tracks[repeat->at + repeat->length], (size_t)tail * sizeof(tracks[0]));
	for (index = 1; index < times; index++)
		memcpy(&tracks[repeat->at + repeat->length * index], &tracks[repeat->at],
		    (size_t)repeat->length * sizeof(tracks[0]));
	*count += repeat->length * (times - 1);
	repeat->count = times;

	/* Succeeded: the repeats are in the template. */
	return 0;
}

/* Expands the auto-fill and auto-fit repeats of a horizontal grid against its definite sizes.  Returns 0 or ENOMEM. */
static int
grid_expand_repeats(
	struct layout_tree *tree,
	struct layout_box *box)
{
	int measuring;

	layout_unit available;
	layout_unit gap;
	layout_unit frame;
	layout_unit minimum;
	layout_unit maximum;
	int definite;
	int definite_width;
	int at_least;
	int error;

	/* The repeats are written into the box's own copies of the tracks, which an engine's shared value cannot take. */
	error = layout_box_own_tracks(tree, box);
	if (error != 0)
		return error;
	measuring = tree->measuring;

	/* The columns: a block-level grid fills its container, and one out of the flow the room between two insets; others need a width of their own. */
	available = -1;
	definite = box->style->width.unit != CSS_UNIT_AUTO ||
	    (box->style->display == CSS_DISPLAY_GRID && box->floating == CSS_FLOAT_NONE &&
	    !box->out_of_flow) ||
	    (box->out_of_flow && box->style->offset[CSS_LEFT].unit != CSS_UNIT_AUTO &&
	    box->style->offset[CSS_RIGHT].unit != CSS_UNIT_AUTO);

	/* An aspect-ratio makes the width of a definite height (the one a container of an auto height is given by its ratio too). */
	if (box->style->aspect_ratio > 0.0f && box->style->height.unit == CSS_UNIT_PX)
		definite = 1;
	if (definite && !measuring)
		available = box->width;
	definite_width = available >= 0;
	gap = grid_repeat_gap(&box->style->column_gap, box->width, definite_width);
	if (available < 0 && box->style->max_width.unit == CSS_UNIT_PX)
		available = layout_from_px(box->style->max_width.value);
	if (available < 0 && css_length_relative(&box->style->max_width) && box->parent != NULL && box->parent->width < LAYOUT_MEASURE_ROOM)
		available = grid_percent_limit(box->parent->width, &box->style->max_width);

	/* A minimum larger than the maximum (or alone) is the size the repeats fill. */
	minimum = -1;
	if (box->style->min_width.unit == CSS_UNIT_PX)
		minimum = layout_from_px(box->style->min_width.value);
	if (css_length_relative(&box->style->min_width) && box->parent != NULL && box->parent->width < LAYOUT_MEASURE_ROOM)
		minimum = grid_percent_limit(box->parent->width, &box->style->min_width);

	/* A border-box limit holds the padding and the border too: the repeats fill what is left of it. */
	if (!definite_width && box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		frame = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		if (available >= 0)
			available = available > frame ? available - frame : 0;
		if (minimum >= 0)
			minimum = minimum > frame ? minimum - frame : 0;
	}

	/*
	 * A pixel limit set aside while the content is measured still bounds the repeats, which make that content.  It was
	 * set aside as a content width, so it takes no frame off again.
	 */
	if (!definite_width && available < 0 && box->max_width_hidden)
		available = box->max_width_aside > 0 ? box->max_width_aside : 0;
	if (!definite_width && minimum < 0 && box->min_width_hidden)
		minimum = box->min_width_aside > 0 ? box->min_width_aside : 0;

	/* An aspect-ratio carries a pixel minimum height over to a minimum width. */
	if (!definite_width && box->style->aspect_ratio > 0.0f && box->style->height.unit == CSS_UNIT_AUTO &&
	    box->style->min_height.unit == CSS_UNIT_PX) {
		layout_unit transferred;

		transferred = (layout_unit)((float)layout_from_px(box->style->min_height.value) * box->style->aspect_ratio);
		if (transferred > minimum)
			minimum = transferred;
	}
	at_least = 0;
	if (!definite_width && minimum > available) {
		/* A maximum, even a smaller one, keeps the repeats from overflowing: only a minimum alone has to be reached. */
		at_least = available < 0 && !box->max_width_hidden;
		available = minimum;
	}
	error = grid_expand_axis(tree, box, 1, available, gap, at_least);
	if (error != 0)
		return error;

	/* The rows need a definite height. */
	available = -1;
	at_least = 0;
	frame = 0;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	grid_height_limits(tree, box, &maximum, &minimum);

	/* A pixel height is held within them; without one the maximum, or the minimum when it is larger or alone, is the room. */
	if (box->style->height.unit == CSS_UNIT_PX) {
		available = grid_held_height(tree, box, layout_from_px(box->style->height.value) - frame);
		gap = grid_repeat_gap(&box->style->row_gap, available, 1);
	} else {
		gap = grid_repeat_gap(&box->style->row_gap, 0, 0);

		/* The limits of a border box hold the frame too. */
		if (maximum >= 0)
			maximum = maximum > frame ? maximum - frame : 0;
		if (minimum >= 0)
			minimum = minimum > frame ? minimum - frame : 0;
		available = maximum;
		at_least = 0;
		if (minimum > available) {
			at_least = available < 0;
			available = minimum;
		}
	}
	error = grid_expand_axis(tree, box, 0, available, gap, at_least);
	if (error != 0)
		return error;

	/* Succeeded: both axes hold their repeats. */
	return 0;
}

/*
 * Resolves a gap that the repeats leave between their tracks: a percentage
 * is of the definite content size, and of nothing when the size is not
 * definite yet, which leaves the pixels a calculation adds; none is negative.
 */
static layout_unit
grid_repeat_gap(
	const struct css_length *length,
	layout_unit content,
	int definite)
{
	layout_unit gap;

	gap = 0;
	if (length->unit == CSS_UNIT_PX)
		gap = layout_from_px(length->value);
	else if (css_length_relative(length) && definite)
		gap = layout_length_percent(content, length);
	else if (css_length_relative(length))
		gap = layout_length_percent(0, length);
	if (gap < 0)
		gap = 0;
	return gap;
}

/* Finds the maximum and the minimum height, in pixels or a percentage of a height that is known (-1: none). */
static void
grid_height_limits(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit *maximum,
	layout_unit *minimum)
{
	layout_unit basis;

	*maximum = -1;
	if (box->style->max_height.unit == CSS_UNIT_PX)
		*maximum = layout_from_px(box->style->max_height.value);
	else if (css_length_relative(&box->style->max_height) && layout_grid_parent_height(tree, box, &basis))
		*maximum = grid_percent_limit(basis, &box->style->max_height);
	*minimum = -1;
	if (box->style->min_height.unit == CSS_UNIT_PX)
		*minimum = layout_from_px(box->style->min_height.value);
	else if (css_length_relative(&box->style->min_height) && layout_grid_parent_height(tree, box, &basis))
		*minimum = grid_percent_limit(basis, &box->style->min_height);
}

/* Holds a content height between the maximum and the minimum height, the minimum winning; none is negative. */
static layout_unit
grid_held_height(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit content)
{
	layout_unit frame;
	layout_unit maximum;
	layout_unit minimum;

	/* The limits of a border box hold the frame too. */
	frame = 0;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	grid_height_limits(tree, box, &maximum, &minimum);
	if (maximum >= 0 && content > maximum - frame)
		content = maximum - frame;
	if (minimum >= 0 && content < minimum - frame)
		content = minimum - frame;
	if (content < 0)
		content = 0;
	return content;
}

/* Resolves a percentage max- or min-size of a whole with the pixels a calculation adds; none is negative. */
static layout_unit
grid_percent_limit(
	layout_unit whole,
	const struct css_length *length)
{
	layout_unit size;

	size = layout_length_percent(whole, length);
	if (size < 0)
		size = 0;
	return size;
}

/* Marks the tracks of an auto-fit repeat that hold no item (the others keep their sizes). */
static int
grid_collapse_tracks(
	struct layout_box *box,
	struct grid_state *grid)
{
	const struct grid_item *item;
	size_t index;
	int track;
	int last;

	/* Columns. */
	if (box->style->column_repeat.fit && box->style->column_repeat.count > 0) {
		grid->column_collapsed = calloc((size_t)grid->column_count + 1U, 1U);
		if (grid->column_collapsed == NULL)
			return ENOMEM;
		last = box->style->column_repeat.at +
		    box->style->column_repeat.length * box->style->column_repeat.count;
		for (track = box->style->column_repeat.at; track < last && track < grid->column_count; track++)
			grid->column_collapsed[track] = 1;
		for (index = 0; index < grid->item_count; index++) {
			item = &grid->items[index];
			for (track = item->column; track < item->column + item->column_span &&
			    track < grid->column_count; track++)
				grid->column_collapsed[track] = 0;
		}
	}

	/* Rows. */
	if (box->style->row_repeat.fit && box->style->row_repeat.count > 0) {
		grid->row_collapsed = calloc((size_t)grid->row_count + 1U, 1U);
		if (grid->row_collapsed == NULL)
			return ENOMEM;
		last = box->style->row_repeat.at +
		    box->style->row_repeat.length * box->style->row_repeat.count;
		for (track = box->style->row_repeat.at; track < last && track < grid->row_count; track++)
			grid->row_collapsed[track] = 1;
		for (index = 0; index < grid->item_count; index++) {
			item = &grid->items[index];
			for (track = item->row; track < item->row + item->row_span &&
			    track < grid->row_count; track++)
				grid->row_collapsed[track] = 0;
		}
	}
	return 0;
}

/* Counts the tracks an auto-fit repeat did not collapse (the ones content distribution spaces). */
static int
grid_live_tracks(
	const unsigned char *collapsed,
	int count)
{
	int live;
	int index;

	/* Every track without a collapsed mark. */
	live = 0;
	for (index = 0; index < count; index++) {
		if (collapsed == NULL || !collapsed[index])
			live++;
	}
	return live;
}

/* Normal content distribution stretches the auto tracks. */
static int
grid_content_stretches(
	int value)
{
	return value == CSS_ALIGN_NORMAL || value == CSS_ALIGN_STRETCH;
}

/*
 * Resolves a content-distribution value over the free space of a track
 * list: the physical offset of the first track (from the left or top) and
 * the extra space added to each gap.  A reversed list starts at the far end.
 */
static void
grid_distribute(
	int value,
	int reversed,
	layout_unit free_space,
	int tracks,
	layout_unit *offset,
	layout_unit *extra)
{
	int empty;

	*offset = 0;
	*extra = 0;
	empty = tracks <= 0;
	if (empty)
		tracks = 1;

	/* Distribution needs positive space; an overflow falls back as the specification says. */
	if (free_space <= 0 || (tracks == 1 && value == CSS_ALIGN_SPACE_BETWEEN)) {
		if (value == CSS_ALIGN_SPACE_BETWEEN)
			value = CSS_ALIGN_START;
		else if (value == CSS_ALIGN_SPACE_AROUND || value == CSS_ALIGN_SPACE_EVENLY)
			value = free_space < 0 ? CSS_ALIGN_START : CSS_ALIGN_CENTER;
	}
	switch (value) {
	case CSS_ALIGN_RIGHT:
		*offset = free_space;
		break;
	case CSS_ALIGN_END:
		if (!reversed)
			*offset = free_space;
		break;
	case CSS_ALIGN_START:
	case CSS_ALIGN_NORMAL:
	case CSS_ALIGN_STRETCH:
		if (reversed)
			*offset = free_space;
		break;
	case CSS_ALIGN_CENTER:
		*offset = free_space / 2;
		break;
	case CSS_ALIGN_SPACE_BETWEEN:
		*extra = free_space / (layout_unit)(tracks - 1);
		break;
	case CSS_ALIGN_SPACE_AROUND:
		*extra = free_space / (layout_unit)tracks;
		*offset = *extra / 2;
		break;
	case CSS_ALIGN_SPACE_EVENLY:
		*extra = free_space / (layout_unit)(tracks + 1);
		*offset = *extra;
		break;
	default:
		break;
	}

	/* No track: the empty grid is positioned by its alignment, and no gap spreads. */
	if (empty)
		*extra = 0;
}

/* Existing in-flow Grid paths use their logical start and end positions. */
static int
grid_in_flow_align(int align)
{
	if (align == CSS_ALIGN_SELF_START)
		return CSS_ALIGN_START;
	if (align == CSS_ALIGN_SELF_END)
		return CSS_ALIGN_END;
	if (align == CSS_ALIGN_ANCHOR_CENTER)
		return CSS_ALIGN_CENTER;
	return align;
}

/*
 * Finds the height a percentage height of a grid is of: its parent's, when
 * that is a length (the tree's when the parent's is not one).  Returns 0 when
 * there is none.  The parent's height is read from its style, which a flex
 * container overrides while it lays the parent out, so its record of the grid
 * keys on this.
 */
int
layout_grid_parent_height(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit *basis)
{
	const struct layout_box *parent;
	layout_unit frame;

	/* A parent with a height in pixels. */
	parent = box->parent;
	if (parent != NULL && parent->style->height.unit == CSS_UNIT_PX) {
		frame = 0;
		if (parent->style->box_sizing == CSS_BOX_SIZING_BORDER)
			frame = parent->border[CSS_TOP] + parent->padding[CSS_TOP] + parent->padding[CSS_BOTTOM] + parent->border[CSS_BOTTOM];
		*basis = layout_from_px(parent->style->height.value) - frame;
		if (*basis < 0)
			*basis = 0;
		return 1;
	}

	/* Otherwise what the tree knows. */
	if (tree->containing_height_definite) {
		*basis = tree->containing_height;
		return 1;
	}
	return 0;
}

/*
 * Lays out the content of a grid container: its in-flow children as grid
 * items in their areas; sets their positions (their border boxes relative
 * to the container's content box), the container's content height, and
 * the width its columns need at their content's sizes (for the
 * containers around it that shrink to fit).
 */
int
layout_grid(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_profile *profile;
	int error;

	/* The layout, measured when the profile is on. */
	profile = layout_profile_begin(tree, box, LAYOUT_PROFILE_GRID);
	error = grid_layout(tree, box, profile);
	layout_profile_end(profile, error);
	return error;
}

/* Lays out the content of a grid container (layout_grid), adding the time of its phases to the profile's record. */
static int
grid_layout(
	struct layout_tree *tree,
	struct layout_box *box,
	struct layout_profile *profile)
{
	int64_t began;
	int justify_safe;
	int align_safe;
	layout_unit available_height;
	layout_unit frame_height;
	struct grid_state grid;
	struct grid_item *item;
	struct layout_box *child;
	layout_unit column_gap;
	layout_unit row_gap;
	layout_unit row_gap_base;
	layout_unit x;
	layout_unit y;
	layout_unit area_width;
	layout_unit area_height;
	layout_unit own_height;
	layout_unit outer;
	layout_unit outer_width;
	layout_unit frame;
	layout_unit room;
	layout_unit used;
	layout_unit shift;
	layout_unit row_shift;
	layout_unit distribution;
	struct css_style *item_style;
	struct css_length subgrid_width;
	struct css_length subgrid_min;
	struct css_length subgrid_max;
	layout_unit free_height;
	layout_unit free_width;
	layout_unit saved_height;
	layout_unit known_height;
	size_t index;
	int position;
	int justify;
	int align;
	int last;
	int auto_top;
	int auto_bottom;
	int auto_block_margin;
	int auto_left;
	int auto_right;
	int auto_inline_margin;
	int ratio_fit;
	int saved_definite;
	int subgrid;
	int handled;
	int relaid;
	int error;

	/* Only a final layout can replace a previously published used-track snapshot. */
	if (tree->measuring == 0) {
		box->grid_used_valid = 0;
		box->grid_used_columns = NULL;
		box->grid_used_rows = NULL;
		box->grid_used_column_count = 0;
		box->grid_used_row_count = 0;
	}
	box->grid_flow_known = 0;

	/* The children out of the flow have their static place at the content box's corner. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow)
			continue;
		child->static_x = 0;
		child->static_y = 0;
		child->static_x_from_right = 0;
		child->static_x_area_width = 0;
		child->static_x_align = CSS_ALIGN_AUTO;
		child->static_x_align_from_right = 0;
		child->static_y_area_height = 0;
		child->static_y_align = CSS_ALIGN_AUTO;
		child->static_grid_area = 0;
		child->static_fills_parent = 0;
		child->cb_set = 0;
		child->static_fills_cb = 0;
		child->area_from_anchor = 0;
		child->static_unsafe = 1;
		child->static_x_safe = 0;
		child->static_y_safe = 0;
	}

	/* Fixed vertical grids map their logical tracks to physical axes before laying out items. */
	handled = 0;
	error = grid_vertical_fixed(tree, box, &handled);
	if (error != 0)
		return error;
	if (handled)
		return 0;
	error = grid_vertical_auto(tree, box, &handled);
	if (error != 0)
		return error;
	if (handled)
		return 0;

	/* The lines and the template are as written again: the repeats may have other counts than in the layout before. */
	error = layout_grid_names_restore(tree, box);
	if (error != 0)
		return error;

	/* Automatic repeats take their track counts from the definite size. */
	error = grid_expand_repeats(tree, box);
	if (error != 0)
		return error;

	/* Named lines and spans become line numbers once the repeats have their counts. */
	error = layout_grid_names(tree, box);
	if (error != 0)
		return error;

	/* The items, placed in their cells. */
	memset(&grid, 0, sizeof(grid));
	error = grid_collect(box, &grid);
	if (error == 0)
		error = grid_place(&grid, box->style->grid_auto_flow);
	if (error == 0)
		grid_subgrid_keep(box, &grid);
	if (error == 0)
		error = grid_collapse_tracks(box, &grid);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/* An item that is a subgrid takes the tracks it spans from this grid: its own items are placed against them. */
	for (index = 0; index < grid.item_count; index++) {
		child = grid.items[index].box;
		grid_subgrid_spans(child, &grid.items[index]);

		/* A second pass keeps what the first one's layouts sized an orthogonal subgrid's tracks to. */
		if (box->grid_row_hint == NULL)
			child->subgrid_sized = NULL;
		if (child->subgrid_column_span > 0 || child->subgrid_row_span > 0) {
			error = grid_subgrid_prepare(tree, child, box, grid.items[index].column, grid.items[index].row);
			if (error != 0) {
				grid_release(&grid);
				return error;
			}
		}
	}

	/* The gaps between the tracks. */
	column_gap = 0;
	if (box->style->column_gap.unit == CSS_UNIT_PX)
		column_gap = layout_from_px(box->style->column_gap.value);
	if (css_length_relative(&box->style->column_gap) && tree->measuring)
		column_gap = layout_length_percent(0, &box->style->column_gap);
	else if (css_length_relative(&box->style->column_gap))
		column_gap = layout_length_percent(box->width, &box->style->column_gap);
	row_gap = grid_fixed_row_gap(tree, box);

	/* An item with a vertical writing mode lays its lines along the row's height. */
	for (index = 0; index < grid.item_count; index++) {
		item = &grid.items[index];
		child = item->box;
		child->item_row = item->row + 1;
		child->item_column = item->column + 1;
		child->item_row_span = item->row_span;
		child->item_column_span = item->column_span;
		child->grid_orthogonal = 0;
		child->grid_room = -1;

		/* A second pass keeps what the first one measured. */
		if (box->grid_row_hint == NULL) {
			child->grid_least = -1;
			child->grid_most = -1;
		}
		if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
		    child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB ||
		    child->replaced || child->atomic)
			continue;
		child->grid_orthogonal = 1;

		/* In a second pass the rows the first one sized are its room. */
		if (grid_hint_rows_height(box, item, row_gap, &child->grid_room))
			continue;
		if (item->row_span == 1 &&
		    grid_row_track(box->style, item->row)->kind == CSS_TRACK_LENGTH &&
		    grid_row_track(box->style, item->row)->size.unit == CSS_UNIT_PX)
			child->grid_room = layout_from_px(grid_row_track(box->style, item->row)->size.value);
		else if (item->row_span == 1 && grid.row_count == 1 && box->style->height.unit == CSS_UNIT_PX &&
		    grid_row_track(box->style, item->row)->kind == CSS_TRACK_AUTO) {
			/* The only row, left to stretch in a grid with a height of its own, is as tall as that. */
			child->grid_room = layout_from_px(box->style->height.value);
			if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
				child->grid_room -= box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] +
				    box->border[CSS_BOTTOM];
			if (child->grid_room < 0)
				child->grid_room = 0;
		}
	}

	/* A subgrid lays its tracks with its own gap (the parent's when it gave none) once the parent has given the tracks. */
	if (box->subgrid_columns != NULL)
		column_gap = box->subgrid_column_gap;
	if (box->subgrid_rows != NULL)
		row_gap = box->subgrid_row_gap;
	row_gap_base = row_gap;

	/* The columns' widths. */
	for (index = 0; profile != NULL && index < grid.item_count; index++)
		layout_profile_item(profile, grid.items[index].box);
	layout_profile_shape(profile, (size_t)grid.column_count, (size_t)grid.row_count);
	began = layout_profile_start(profile);
	error = grid_size_columns(tree, box, &grid, column_gap);
	layout_profile_add(profile, LAYOUT_PROFILE_COLUMNS, began);
	if (error == 0)
		error = grid_subgrid_record(tree, box, &grid, 1);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/* A collapsed track and its gap take no room together. */
	for (position = 0; grid.column_collapsed != NULL && position < grid.column_count; position++) {
		if (grid.column_collapsed[position])
			grid.columns[position] = -column_gap;
	}

	/* The columns side by side: where they start (justify-content moves a grid narrower than its box). */
	used = column_gap * (layout_unit)(grid.column_count - 1);
	for (position = 0; position < grid.column_count; position++)
		used += grid.columns[position];
	if (grid.column_collapsed != NULL && grid_live_tracks(grid.column_collapsed, grid.column_count) == 0)
		used = 0;
	box->grid_content = used;
	room = box->width - used;
	/* A safe alignment that would overflow falls back to the start. */
	grid_distribute((box->style->flex_keywords & 16u) != 0 && room < 0 ? CSS_ALIGN_START : box->style->justify_content,
	    box->style->direction == CSS_DIRECTION_RTL &&
	    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB,
	    room, grid_live_tracks(grid.column_collapsed, grid.column_count), &shift, &distribution);
	column_gap += distribution;

	/* A collapsed track still takes its widened gap with it. */
	for (position = 0; grid.column_collapsed != NULL && position < grid.column_count; position++) {
		if (grid.column_collapsed[position])
			grid.columns[position] = -column_gap;
	}

	/* Each item laid out in its area's width. */
	for (index = 0; index < grid.item_count; index++) {
		item = &grid.items[index];
		area_width = column_gap * (layout_unit)(item->column_span - 1);
		for (position = item->column; position < item->column + item->column_span; position++)
			area_width += grid.columns[position];
		justify = item->box->style->justify_self;
		if (justify == CSS_ALIGN_AUTO)
			justify = box->style->justify_items;
		if (justify == CSS_ALIGN_NORMAL)
			justify = grid_normal_starts(item->box, box, 1, css_length_relative(&item->box->style->height) &&
			    grid_fixed_area_height(box, item, row_gap, &known_height)) ? CSS_ALIGN_START : CSS_ALIGN_STRETCH;
		if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
		    (item->box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB &&
		    !item->box->grid_orthogonal))
			justify = CSS_ALIGN_STRETCH;
		if (item->box->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO ||
		    item->box->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
			justify = CSS_ALIGN_START;

		/* A subgrid in columns is given the columns it spans. */
		subgrid = grid_subgrid_span(item->box, 1);
		if (subgrid > 0) {
			error = grid_subgrid_preset(tree, item->box, 1, grid.columns, item->column, grid.column_count, column_gap);
			if (error != 0) {
				grid_release(&grid);
				return error;
			}
		}

		/* Percentage heights are of the grid area: its fixed rows' height, or indefinite while the rows are sized. */
		saved_height = tree->containing_height;
		saved_definite = tree->containing_height_definite;
		if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
			tree->containing_height_definite = grid_fixed_area_height(box, item, row_gap, &tree->containing_height);
			if (!tree->containing_height_definite && item->box->style->aspect_ratio > 0.0f &&
			    css_length_relative(&item->box->style->height) &&
			    grid_single_row_height(tree, box, grid.row_count, item, &known_height) &&
			    (float)area_width / item->box->style->aspect_ratio <= (float)known_height + (float)LAYOUT_UNIT) {
				tree->containing_height = known_height;
				tree->containing_height_definite = 1;
			}
			if (!tree->containing_height_definite && item->box->grid_orthogonal && item->box->grid_room >= 0) {
				/* An orthogonal item's lines run along the row, which a grid with a height of its own stretches to. */
				tree->containing_height = item->box->grid_room;
				tree->containing_height_definite = 1;
			}
			if (!tree->containing_height_definite)
				tree->containing_height = 0;
		}

		/* A subgrid in columns fills the area it spans whatever its width says. */
		item_style = layout_style_w(tree, item->box);
		if (item_style == NULL) {
			grid_release(&grid);
			return ENOMEM;
		}
		subgrid_width = item_style->width;
		subgrid_min = item_style->min_width;
		subgrid_max = item_style->max_width;
		if (subgrid > 0) {
			item_style->width.unit = CSS_UNIT_AUTO;
			item_style->min_width.unit = CSS_UNIT_AUTO;
			item_style->max_width.unit = CSS_UNIT_NONE;
			justify = CSS_ALIGN_STRETCH;
		}
		/* An orthogonal item with auto vertical margins does not stretch along the row. */
		align = item_style->align_self;
		if (item->box->grid_orthogonal &&
		    (item_style->margin[CSS_TOP].unit == CSS_UNIT_AUTO || item_style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO))
			item_style->align_self = CSS_ALIGN_START;

		/* An item of a vertical writing mode in rows not yet fixed says how tall its lines make them. */
		if (item->box->grid_orthogonal && box->grid_row_hint == NULL &&
		    !grid_fixed_rows_height(box, item, row_gap, &known_height)) {
			error = grid_orthogonal_measure(tree, item, area_width, justify, grid_rows_squeeze(box, item));
			if (error != 0) {
				grid_release(&grid);
				return error;
			}
		}

		/* An item the rows' heights lay out again is only asked for its sizes now, which its record may know: a nest of grids is not laid out twice at each level. */
		began = layout_profile_start(profile);
		relaid = grid_relays(box, item->box);
		tree->sizing += relaid;
		error = 0;

		/* An item measured without its room fixed is already laid out as it would be here. */
		if (item->box->grid_most < 0 || item->box->grid_room >= 0)
			error = grid_lay_item(tree, item->box, area_width, justify);
		tree->sizing -= relaid;
		layout_profile_add(profile, LAYOUT_PROFILE_L, began);
		item_style->align_self = align;
		item_style->width = subgrid_width;
		item_style->min_width = subgrid_min;
		item_style->max_width = subgrid_max;
		tree->containing_height = saved_height;
		tree->containing_height_definite = saved_definite;
		if (error != 0) {
			grid_release(&grid);
			return error;
		}
	}

	/* The rows' heights from the items. */
	began = layout_profile_start(profile);
	error = grid_size_rows(tree, box, &grid, &row_gap);
	layout_profile_add(profile, LAYOUT_PROFILE_ROWS, began);
	if (error == 0)
		error = grid_subgrid_record(tree, box, &grid, 0);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/*
	 * An item whose height is a percentage of rows that were not fixed, or whose width the rows' heights change (an item
	 * of a vertical writing mode), contributes to the columns by that height: the columns are resolved once more with the
	 * rows the first pass gave.
	 */
	if (box->grid_row_hint == NULL && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		size_t again;

		for (again = 0; again < grid.item_count; again++) {
			item = &grid.items[again];

			/* An orthogonal item's lines are broken at its rows' height, which the columns follow even while the grid is measured. */
			if (grid_orthogonal_changes(&grid, item, row_gap))
				break;
			if (tree->measuring != 0)
				continue;
			if (item->box->style->width.unit == CSS_UNIT_AUTO && !grid_fixed_rows_height(box, item, row_gap, &area_height) &&
			    !(grid_single_row_height(tree, box, grid.row_count, item, &area_height) && grid.row_count == 1 && grid.rows[0] == area_height) &&
			    ((css_length_relative(&item->box->style->height) &&
			    (item->box->replaced || item->box->style->aspect_ratio > 0.0f ||
			    item->box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || grid_percent_below(item->box, 0))) ||
			    (item->box->style->height.unit == CSS_UNIT_AUTO && grid_percent_below(item->box, 0)) ||
			    grid_ratio_outgrows(tree, box, &grid, item, column_gap, row_gap)))
				break;
		}
		if (again < grid.item_count && grid.row_count > 0) {
			layout_unit *hint;

			hint = wb_arena_alloc(&tree->arena, (size_t)grid.row_count * sizeof(*hint));
			if (hint != NULL) {
				memcpy(hint, grid.rows, (size_t)grid.row_count * sizeof(*hint));
				box->grid_row_hint = hint;
				box->grid_row_hint_count = grid.row_count;
				grid_release(&grid);
				error = layout_grid(tree, box);
				box->grid_row_hint = NULL;
				box->grid_row_hint_count = 0;
				return error;
			}
		}
	}
	for (position = 0; grid.row_collapsed != NULL && position < grid.row_count; position++) {
		if (grid.row_collapsed[position])
			grid.rows[position] = -row_gap;
	}
	row_shift = 0;
	if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    (box->style->height.unit == CSS_UNIT_PX ||
	    grid.intrinsic_height >= 0 ||
	    (box->style->height.unit == CSS_UNIT_AUTO &&
	    (box->style->min_height.unit == CSS_UNIT_PX || box->style->max_height.unit == CSS_UNIT_PX)))) {
		frame_height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		used = 0;
		if (grid.row_count > 0)
			used = row_gap * (layout_unit)(grid.row_count - 1);
		for (position = 0; position < grid.row_count; position++)
			used += grid.rows[position];
		if (grid.row_collapsed != NULL && grid_live_tracks(grid.row_collapsed, grid.row_count) == 0)
			used = 0;
		/* A pixel height, or an automatic one that is the rows' extent, held between the maximum and the minimum. */
		available_height = used;
		if (box->style->height.unit == CSS_UNIT_PX) {
			available_height = layout_from_px(box->style->height.value);
			if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
				available_height -= frame_height;
		} else if (grid.intrinsic_height >= 0) {
			available_height = grid.intrinsic_height;
		}
		available_height = grid_held_height(tree, box, available_height);
		grid_distribute((box->style->flex_keywords & 32u) != 0 && available_height < used ? CSS_ALIGN_START :
		    box->style->align_content, 0, available_height - used,
		    grid_live_tracks(grid.row_collapsed, grid.row_count), &row_shift, &distribution);
		row_gap += distribution;
		for (position = 0; grid.row_collapsed != NULL && position < grid.row_count; position++) {
			if (grid.row_collapsed[position])
				grid.rows[position] = -row_gap;
		}
	}

	/* Absolute children use valid definite grid areas without sizing the tracks. */
	grid_static_position(box, &grid, column_gap, row_gap, shift, row_shift);
	grid_abspos_areas(box, &grid, column_gap, row_gap, shift, row_shift);

	/* Each item in its area, aligned in it across the rows. */
	for (index = 0; index < grid.item_count; index++) {
		item = &grid.items[index];
		child = item->box;

		/* The area's width, then its corner and height. */
		area_width = column_gap * (layout_unit)(item->column_span - 1);
		for (position = item->column; position < item->column + item->column_span; position++)
			area_width += grid.columns[position];
		x = shift;
		if (box->style->direction == CSS_DIRECTION_RTL &&
		    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
			for (position = item->column + item->column_span;
			     position < grid.column_count; position++)
				x += grid.columns[position] + column_gap;
		} else {
			for (position = 0; position < item->column; position++)
				x += grid.columns[position] + column_gap;
		}
		y = row_shift;
		for (position = 0; position < item->row; position++)
			y += grid.rows[position] + row_gap;
		area_height = row_gap * (layout_unit)(item->row_span - 1);
		for (position = item->row; position < item->row + item->row_span; position++)
			area_height += grid.rows[position];
		/* The item's alignment: its align-self, or the container's align-items. */
		align = grid_in_flow_align(child->style->align_self);
		if (child->grid_orthogonal && child->style->direction == CSS_DIRECTION_RTL) {
			/* The item's inline axis is vertical and runs from the bottom. */
			if (child->style->align_self == CSS_ALIGN_SELF_START)
				align = CSS_ALIGN_END;
			else if (child->style->align_self == CSS_ALIGN_SELF_END)
				align = CSS_ALIGN_START;
		}
		if (align == CSS_ALIGN_AUTO)
			align = box->style->align_items;
		if (align == CSS_ALIGN_NORMAL)
			align = grid_normal_starts(child, box, 0, 1) ? CSS_ALIGN_START : CSS_ALIGN_STRETCH;
		/* Horizontal grid areas have their final height by now, so block-axis auto margins distribute any leftover space. */
		auto_top = child->style->margin[CSS_TOP].unit == CSS_UNIT_AUTO;
		auto_bottom = child->style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO;
		auto_block_margin = 0;
		if ((auto_top || auto_bottom) && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
			auto_block_margin = 1;
		if (auto_block_margin)
			align = CSS_ALIGN_START;
		if (grid_item_aligns_baseline(box, child, 0, &last))
			align = CSS_ALIGN_BASELINE;
		else if (align == CSS_ALIGN_BASELINE)
			align = CSS_ALIGN_START;

		/* A subgrid in rows fills the area whatever its alignment says. */
		subgrid = grid_subgrid_span(child, 0);
		if (subgrid > 0)
			align = CSS_ALIGN_STRETCH;

		/* A subgrid in rows is given the rows it spans. */
		if (subgrid > 0) {
			error = grid_subgrid_preset(tree, child, 0, grid.rows, item->row, grid.row_count, row_gap);
			if (error != 0) {
				grid_release(&grid);
				return error;
			}
		}

		/* The area in the physical frame the relative offsets resolve in (a vertical grid is laid out in logical coordinates). */
		child->grid_area_set = 1;
		if (box->physical_style != NULL && layout_physical_mode(box) != CSS_WRITING_HORIZONTAL_TB) {
			child->grid_area_width = area_height;
			child->grid_area_height = area_width;
		} else {
			child->grid_area_width = area_width;
			child->grid_area_height = area_height;
		}

		/* A definite grid area must reach percentage descendants of a stretched item. */
		began = layout_profile_start(profile);
		error = grid_relay_item(tree, child, area_width, area_height, align);
		layout_profile_add(profile, LAYOUT_PROFILE_S, began);
		if (error != 0) {
			grid_release(&grid);
			return error;
		}

		/* A stretching item without a height of its own fills the area's height. */
		frame = grid_clamp_unit((int64_t)child->border[CSS_TOP] + child->padding[CSS_TOP] +
		    child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM]);
		if (align == CSS_ALIGN_STRETCH && child->style->height.unit == CSS_UNIT_AUTO &&
		    child->style->display != CSS_DISPLAY_TABLE && child->style->display != CSS_DISPLAY_INLINE_TABLE &&
		    (!grid_ratio_stretched(child, box, &ratio_fit) || !ratio_fit)) {
			own_height = child->height;
			child->height = grid_area_content(child, area_height, frame);
			if (child->height < 0)
				child->height = 0;
			if (subgrid == 0) {
				child->height = grid_clamp_height(child, child->height, area_height, frame);
				child->height = grid_keyword_height(child, child->height, own_height);
			}
		}

		/* Its place, moved down by the room it leaves when it is at the end or the center. */
		child->x = grid_clamp_unit((int64_t)x + child->margin[CSS_LEFT]);

		/* An orthogonal item's auto left and right margins take the room its area leaves (the item's layout did not). */
		auto_left = child->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO;
		auto_right = child->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO;
		auto_inline_margin = 0;
		if ((auto_left || auto_right) && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB && child->grid_orthogonal)
			auto_inline_margin = 1;
		if (auto_inline_margin) {
			/* Auto margins absorb only positive space left in the area. */
			outer_width = grid_clamp_unit((int64_t)child->margin[CSS_LEFT] + child->border[CSS_LEFT] +
			    child->padding[CSS_LEFT] + child->width + child->padding[CSS_RIGHT] +
			    child->border[CSS_RIGHT] + child->margin[CSS_RIGHT]);
			free_width = grid_clamp_unit((int64_t)area_width - outer_width);
			if (auto_right)
				free_width /= 2;
			if (free_width > 0 && auto_left)
				child->x = grid_clamp_unit((int64_t)child->x + free_width);
		} else if (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    (child->style->width.unit != CSS_UNIT_AUTO ||
		    ((child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB || child->grid_orthogonal) &&
		    child->style->margin[CSS_LEFT].unit != CSS_UNIT_AUTO &&
		    child->style->margin[CSS_RIGHT].unit != CSS_UNIT_AUTO))) {
			justify = child->style->justify_self;
			if (justify == CSS_ALIGN_AUTO)
				justify = box->style->justify_items;
			if (justify == CSS_ALIGN_NORMAL)
				justify = grid_normal_starts(child, box, 1, 1) ? CSS_ALIGN_START : CSS_ALIGN_STRETCH;
			if (justify == CSS_ALIGN_STRETCH)
				justify = CSS_ALIGN_START;
			if (justify == CSS_ALIGN_SELF_START && child->grid_orthogonal)
				justify = child->style->writing_mode == CSS_WRITING_VERTICAL_RL ?
				    CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;
			else if (justify == CSS_ALIGN_SELF_END && child->grid_orthogonal)
				justify = child->style->writing_mode == CSS_WRITING_VERTICAL_RL ?
				    CSS_ALIGN_LEFT : CSS_ALIGN_RIGHT;
			if (justify == CSS_ALIGN_SELF_START)
				justify = child->style->direction == CSS_DIRECTION_RTL ? CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;
			if (justify == CSS_ALIGN_SELF_END)
				justify = child->style->direction == CSS_DIRECTION_RTL ? CSS_ALIGN_LEFT : CSS_ALIGN_RIGHT;
			outer_width = grid_clamp_unit((int64_t)child->margin[CSS_LEFT] + child->border[CSS_LEFT] +
			    child->padding[CSS_LEFT] + child->width + child->padding[CSS_RIGHT] +
			    child->border[CSS_RIGHT] + child->margin[CSS_RIGHT]);
			/* An item wider than its area is aligned truly (it overflows on the end side) unless safe is asked for. */
			justify_safe = (child->style->justify_self != CSS_ALIGN_AUTO ?
			    (child->style->flex_keywords & 0x1000u) : (box->style->flex_keywords & 0x2000u)) != 0;
			if ((area_width > outer_width || !justify_safe) &&
			    (justify == CSS_ALIGN_RIGHT ||
			    (justify == CSS_ALIGN_END && box->style->direction == CSS_DIRECTION_LTR) ||
			    (justify == CSS_ALIGN_START && box->style->direction == CSS_DIRECTION_RTL)))
				child->x = grid_clamp_unit((int64_t)child->x + (int64_t)area_width - outer_width);
			if ((area_width > outer_width || !justify_safe) && justify == CSS_ALIGN_CENTER)
				child->x = grid_clamp_unit((int64_t)child->x + ((int64_t)area_width - outer_width) / 2);
		}

		/* One that shares a baseline along the row waits at the start of its area (grid_align_baselines). */
		if (grid_item_aligns_baseline(box, child, 1, &last))
			child->x = grid_clamp_unit((int64_t)x + child->margin[CSS_LEFT]);

		/* Down in the area: at its start, then by its auto margins or its alignment. */
		child->y = grid_clamp_unit((int64_t)y + child->margin[CSS_TOP]);
		if (auto_block_margin) {
			/* Auto margins absorb only positive space left in the final row. */
			free_height = grid_clamp_unit((int64_t)area_height - grid_outer_height(child));
			if (free_height > 0 && auto_top)
				child->y = grid_clamp_unit((int64_t)child->y + (auto_bottom ? free_height / 2 : free_height));
		}
		outer = grid_outer_height(child);
		align_safe = (child->style->align_self != CSS_ALIGN_AUTO ?
		    (child->style->flex_keywords & 128u) : (box->style->flex_keywords & 64u)) != 0;
		if (align == CSS_ALIGN_END && (area_height > outer || !align_safe))
			child->y = grid_clamp_unit((int64_t)child->y + (int64_t)area_height - outer);
		if (align == CSS_ALIGN_CENTER && (area_height > outer || !align_safe))
			child->y = grid_clamp_unit((int64_t)child->y + ((int64_t)area_height - outer) / 2);
	}

	/* Items that share a baseline move to it from the start of their areas, now that all have their final sizes. */
	error = 0;
	if (grid.column_baselines)
		error = grid_align_baselines(box, &grid, 1, column_gap);
	if (error == 0 && grid.row_baselines)
		error = grid_align_baselines(box, &grid, 0, row_gap);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/* The boxes out of the flow deeper in the grid items that the grid contains are placed in their areas too (the items have their places now). */
	if (layout_contains_absolute(box) && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    (box->style->direction == CSS_DIRECTION_LTR || box->style->direction == CSS_DIRECTION_RTL))
		grid_abspos_deeper(box, box, &grid, column_gap, row_gap, shift, row_shift, 0, 0, 0);

	/* Where the tracks are, with the gaps as the alignment widened them, for a grid that scrolls. */
	grid_keep_flow(box, &grid, column_gap, row_gap, shift, row_shift);

	/* The container's content height: its rows and the gaps between them. */
	row_gap = row_gap_base;
	box->height = row_gap * (layout_unit)(grid.row_count - 1);
	if (grid.row_count == 0)
		box->height = 0;
	for (position = 0; position < grid.row_count; position++)
		box->height += grid.rows[position];
	if (grid.intrinsic_height >= 0)
		box->height = grid.intrinsic_height;

	/* Keep the actual resolved tracks before the transient sizing arrays leave. */
	error = grid_save_used_tracks(tree, box, &grid);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/* The state is no longer needed. */
	grid_release(&grid);

	/* Succeeded: the container's content is laid out. */
	return 0;
}

/*
 * Keeps where the tracks of a horizontal grid start and end in its content box: at shift and row_shift, one after another
 * with a gap between two.  A grid with no item has only the tracks its template names.
 * https://drafts.csswg.org/css-overflow-3/#scrollable
 */
static void
grid_keep_flow(
	struct layout_box *box,
	const struct grid_state *grid,
	layout_unit column_gap,
	layout_unit row_gap,
	layout_unit shift,
	layout_unit row_shift)
{
	int64_t right;
	int64_t bottom;
	int columns;
	int rows;
	int index;

	/* A vertical grid's axes are not the ones kept. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return;
	if (box->physical_style != NULL && layout_physical_mode(box) != CSS_WRITING_HORIZONTAL_TB)
		return;

	/* The tracks there are. */
	columns = grid->column_count;
	rows = grid->row_count;
	if (grid->item_count == 0) {
		if (box->style->column_count == 0)
			columns = 0;
		if (box->style->row_count == 0)
			rows = 0;
	}

	/* Each with the gap after it (a collapsed one takes that back), but for the last one's. */
	right = shift;
	for (index = 0; index < columns; index++)
		right += (int64_t)grid->columns[index] + column_gap;
	if (right > shift)
		right -= column_gap;
	bottom = row_shift;
	for (index = 0; index < rows; index++)
		bottom += (int64_t)grid->rows[index] + row_gap;
	if (bottom > row_shift)
		bottom -= row_gap;

	/* The four sides. */
	box->grid_flow[CSS_LEFT] = shift;
	box->grid_flow[CSS_TOP] = row_shift;
	box->grid_flow[CSS_RIGHT] = grid_clamp_unit(right);
	box->grid_flow[CSS_BOTTOM] = grid_clamp_unit(bottom);
	box->grid_flow_known = 1;
}

/* Publishes final horizontal used tracks under the layout arena's lifetime. */
static int
grid_save_used_tracks(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct grid_state *grid)
{
	double *columns;
	double *rows;
	int column_count;
	int row_count;
	int error;

	/* Intrinsic measurement and the separate vertical solvers do not publish this snapshot. */
	if (tree->measuring != 0)
		return 0;

	/* Vertical resolved values require their own logical-axis snapshot in a later partial scope. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* Empty-grid algorithm placeholders are not real implicit tracks. */
	column_count = grid->column_count;
	row_count = grid->row_count;
	if (grid->item_count == 0) {
		/* Explicit tracks remain real even when no item occupies them. */
		if (box->style->column_count == 0)
			column_count = 0;

		/* The independent row axis can also have no explicit or implicit track. */
		if (box->style->row_count == 0)
			row_count = 0;
	}

	/* Both independent arrays must be complete before the box marks its snapshot valid. */
	error = grid_copy_used_axis(tree, grid->columns, column_count, &columns);
	if (error != 0)
		return error;

	/* A later failure leaves only arena-owned unpublished scratch storage. */
	error = grid_copy_used_axis(tree, grid->rows, row_count, &rows);
	if (error != 0)
		return error;

	/* These arrays survive sizing-state release and leave with the entire layout arena. */
	box->grid_used_columns = columns;
	box->grid_used_rows = rows;
	box->grid_used_column_count = column_count;
	box->grid_used_row_count = row_count;
	box->grid_used_valid = 1;

	/* Succeeded: the snapshot describes this final horizontal Grid layout. */
	return 0;
}

/* Copies one resolved track axis to arena-owned CSS-pixel values. */
static int
grid_copy_used_axis(
	struct layout_tree *tree,
	const layout_unit *sizes,
	int count,
	double **copy)
{
	double *pixels;
	layout_unit length;
	int index;

	/* Empty axes have no allocation and serialize as none. */
	*copy = NULL;
	if (count == 0)
		return 0;

	/* Reject an invalid native count before sizing the arena allocation. */
	if (count < 0)
		return EINVAL;

	/* Preserve the multiplication bound on both 32-bit and 64-bit hosts. */
	if ((size_t)count > SIZE_MAX / sizeof(*pixels))
		return ENOMEM;

	/* The layout arena retains these values until its complete generation is released. */
	pixels = wb_arena_alloc(&tree->arena, (size_t)count * sizeof(*pixels));
	if (pixels == NULL)
		return ENOMEM;

	/* Collapsed tracks use negative gap placeholders internally but resolve to zero CSS pixels. */
	for (index = 0; index < count; index++) {
		length = sizes[index];
		if (length < 0)
			length = 0;

		/* Convert actual solver units without including distribution gaps in track sizes. */
		pixels[index] = layout_to_px(length);
	}

	/* Succeeded: the caller receives the complete arena-owned axis. */
	*copy = pixels;
	return 0;
}

/* Lays out two implicit auto tracks on each physical axis of a definite vertical Grid. */
static int
grid_vertical_auto(
	struct layout_tree *tree,
	struct layout_box *box,
	int *handled)
{
	struct grid_state grid;
	struct grid_item *placed;
	struct layout_box *child;
	struct layout_box *text_box;
	struct css_style *own;
	struct css_length saved_height;
	const struct css_track *track;
	const struct layout_line *line;
	const struct layout_fragment *last;
	layout_unit columns[2];
	layout_unit rows[2];
	layout_unit natural_height[4];
	layout_unit width;
	layout_unit height;
	layout_unit area_width;
	layout_unit area_height;
	layout_unit outer_width;
	layout_unit outer_height;
	layout_unit content_height;
	layout_unit remaining;
	int occupied[4];
	size_t index;
	size_t line_index;
	size_t text_index;
	int align;
	int justify;
	int side;
	int cell;
	int error;

	/* Leaves other Grid forms to the existing layout path. */
	*handled = 0;
	if (box->style->display != CSS_DISPLAY_INLINE_GRID ||
	    (box->style->writing_mode != CSS_WRITING_VERTICAL_LR &&
	    box->style->writing_mode != CSS_WRITING_VERTICAL_RL) ||
	    box->style->direction != CSS_DIRECTION_LTR ||
	    box->style->width.unit != CSS_UNIT_PX ||
	    box->style->height.unit != CSS_UNIT_PX ||
	    box->style->box_sizing != CSS_BOX_SIZING_CONTENT ||
	    box->style->column_count != 0 || box->style->row_count != 0 ||
	    box->style->column_gap.value != 0 || box->style->row_gap.value != 0)
		return 0;

	/* Padding and borders require a separate content-box mapping. */
	for (side = 0; side < 4; side++) {
		if (box->border[side] != 0 || box->padding[side] != 0)
			return 0;
	}

	/* Every item must use the bounded text and box model. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->replaced ||
		    (child->style->writing_mode != box->style->writing_mode &&
		    child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) ||
		    child->style->width.unit != CSS_UNIT_AUTO ||
		    child->style->height.unit != CSS_UNIT_AUTO)
			return 0;

		/* The measured path uses one unwrapped sideways Latin text run. */
		text_box = child->first_child;
		if (text_box == NULL || text_box->kind != LAYOUT_TEXT ||
		    text_box->next != NULL ||
		    (child->style->writing_mode == box->style->writing_mode &&
		    child->style->text_orientation == CSS_TEXT_ORIENTATION_UPRIGHT))
			return 0;

		/* Other scripts need upright glyph metrics and shaping. */
		for (text_index = 0; text_index < text_box->text_length; text_index++) {
			if (text_box->text[text_index] > 0x7fU)
				return 0;
		}

		/* The physical frame and margins must have definite nonnegative sizes. */
		layout_box_model(child, 0);
		if (child->style->box_sizing != CSS_BOX_SIZING_CONTENT)
			return 0;
		for (side = 0; side < 4; side++) {
			if (child->style->margin[side].unit != CSS_UNIT_PX ||
			    child->style->padding[side].unit != CSS_UNIT_PX ||
			    child->margin[side] < 0 || child->border[side] < 0 ||
			    child->padding[side] < 0)
				return 0;
		}
	}

	/* Collects the items before the common placer resolves their implicit tracks. */
	memset(&grid, 0, sizeof(grid));
	error = grid_collect(box, &grid);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/* Resolves each explicit line against the two implicit auto tracks. */
	error = grid_place(&grid, box->style->grid_auto_flow);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/* A larger or incomplete grid belongs to the general path. */
	if (grid.column_count != 2 || grid.row_count != 2 || grid.item_count != 4) {
		grid_release(&grid);
		return 0;
	}

	/* Every implicit track must have the default auto sizing function. */
	for (cell = 0; cell < 2; cell++) {
		track = grid_column_track(box->style, cell);
		if (track->kind != CSS_TRACK_AUTO) {
			grid_release(&grid);
			return 0;
		}
		track = grid_row_track(box->style, cell);
		if (track->kind != CSS_TRACK_AUTO) {
			grid_release(&grid);
			return 0;
		}
	}

	/* One item per cell keeps the item and track contributions unambiguous. */
	memset(occupied, 0, sizeof(occupied));
	for (index = 0; index < grid.item_count; index++) {
		placed = &grid.items[index];
		if (placed->column_span != 1 || placed->row_span != 1 ||
		    placed->column < 0 || placed->column >= 2 ||
		    placed->row < 0 || placed->row >= 2) {
			grid_release(&grid);
			return 0;
		}
		cell = placed->row * 2 + placed->column;
		if (occupied[cell]) {
			grid_release(&grid);
			return 0;
		}
		occupied[cell] = 1;

		/* The bounded painter and placement handle only start and stretch. */
		child = placed->box;
		align = grid_in_flow_align(child->style->align_self);
		if (align == CSS_ALIGN_AUTO)
			align = box->style->align_items;
		if (align == CSS_ALIGN_NORMAL)
			align = CSS_ALIGN_STRETCH;
		justify = child->style->justify_self;
		if (justify == CSS_ALIGN_AUTO)
			justify = box->style->justify_items;
		if (justify == CSS_ALIGN_NORMAL)
			justify = CSS_ALIGN_STRETCH;
		if ((align != CSS_ALIGN_START && align != CSS_ALIGN_STRETCH) ||
		    (justify != CSS_ALIGN_START && justify != CSS_ALIGN_STRETCH)) {
			grid_release(&grid);
			return 0;
		}
	}

	/* Measure each item's physical content extents before sharing free track room. */
	columns[0] = 0;
	columns[1] = 0;
	rows[0] = 0;
	rows[1] = 0;
	for (index = 0; index < grid.item_count; index++) {
		placed = &grid.items[index];
		child = placed->box;
		own = layout_style_w(tree, child);
		if (own == NULL) {
			grid_release(&grid);
			return ENOMEM;
		}
		saved_height = own->height;

		/* A definite inline room gives a vertical text run its physical line width. */
		if (child->style->writing_mode == box->style->writing_mode) {
			own->height.unit = CSS_UNIT_PX;
			content_height = layout_from_px(box->style->height.value) -
			    child->margin[CSS_TOP] - child->margin[CSS_BOTTOM] -
			    child->border[CSS_TOP] - child->border[CSS_BOTTOM] -
			    child->padding[CSS_TOP] - child->padding[CSS_BOTTOM];
			if (content_height < 0)
				content_height = 0;
			own->height.value = layout_to_px(content_height);
			own->height.offset = 0;
			memset(child->max_content, 0, sizeof(child->max_content));
		}
		error = layout_max_content(tree, child, &width);
		own->height = saved_height;
		if (error != 0) {
			grid_release(&grid);
			return error;
		}
		height = child->height;
		if (child->style->writing_mode == box->style->writing_mode) {
			height = 0;

			/* The last glyph of each line gives its natural inline advance. */
			for (line_index = 0; line_index < child->line_count; line_index++) {
				line = &child->lines[line_index];
				if (line->fragment_count == 0)
					continue;
				last = &line->fragments[line->fragment_count - 1U];
				if (last->x + last->width > height)
					height = last->x + last->width;
			}
		}
		natural_height[index] = height;
		outer_width = width + child->margin[CSS_LEFT] + child->margin[CSS_RIGHT] +
		    child->border[CSS_LEFT] + child->border[CSS_RIGHT] +
		    child->padding[CSS_LEFT] + child->padding[CSS_RIGHT];
		outer_height = height + child->margin[CSS_TOP] + child->margin[CSS_BOTTOM] +
		    child->border[CSS_TOP] + child->border[CSS_BOTTOM] +
		    child->padding[CSS_TOP] + child->padding[CSS_BOTTOM];
		if (outer_width > rows[placed->row])
			rows[placed->row] = outer_width;
		if (outer_height > columns[placed->column])
			columns[placed->column] = outer_height;
	}

	/* Each auto track receives an equal share after its content minimum. */
	remaining = box->width - rows[0] - rows[1];
	if (remaining > 0) {
		rows[0] += remaining / 2;
		rows[1] += remaining - remaining / 2;
	}
	remaining = layout_from_px(box->style->height.value) - columns[0] - columns[1];
	if (remaining > 0) {
		columns[0] += remaining / 2;
		columns[1] += remaining - remaining / 2;
	}
	box->height = layout_from_px(box->style->height.value);
	box->grid_content = rows[0] + rows[1];

	/* Lay each item out in its physical row width and column height. */
	for (index = 0; index < grid.item_count; index++) {
		placed = &grid.items[index];
		child = placed->box;
		area_width = rows[placed->row];
		area_height = columns[placed->column];
		align = grid_in_flow_align(child->style->align_self);
		if (align == CSS_ALIGN_AUTO)
			align = box->style->align_items;
		if (align == CSS_ALIGN_NORMAL)
			align = CSS_ALIGN_STRETCH;
		justify = child->style->justify_self;
		if (justify == CSS_ALIGN_AUTO)
			justify = box->style->justify_items;
		if (justify == CSS_ALIGN_NORMAL)
			justify = CSS_ALIGN_STRETCH;
		own = layout_style_w(tree, child);
		if (own == NULL) {
			grid_release(&grid);
			return ENOMEM;
		}
		saved_height = own->height;
		if (child->style->writing_mode == box->style->writing_mode) {
			own->height.unit = CSS_UNIT_PX;
			content_height = area_height - child->margin[CSS_TOP] -
			    child->margin[CSS_BOTTOM] - child->border[CSS_TOP] -
			    child->border[CSS_BOTTOM] - child->padding[CSS_TOP] -
			    child->padding[CSS_BOTTOM];
			if (content_height < 0)
				content_height = 0;
			own->height.value = layout_to_px(content_height);
			own->height.offset = 0;
		}
		error = grid_lay_item(tree, child, area_width, align);
		if (error == 0 && child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
			error = grid_relay_item(tree, child, area_width, area_height, justify);
		own->height = saved_height;
		if (error != 0) {
			grid_release(&grid);
			return error;
		}
		if (child->style->writing_mode == box->style->writing_mode && justify == CSS_ALIGN_START)
			child->height = natural_height[index];
		if (box->style->writing_mode == CSS_WRITING_VERTICAL_RL) {
			/* The row's block-start edge is on the physical right. */
			child->x = box->width - (placed->row == 0 ? 0 : rows[0]) -
			    child->margin[CSS_RIGHT] - child->border[CSS_LEFT] -
			    child->padding[CSS_LEFT] - child->width -
			    child->padding[CSS_RIGHT] - child->border[CSS_RIGHT];
		} else {
			child->x = (placed->row == 0 ? 0 : rows[0]) + child->margin[CSS_LEFT];
		}
		child->y = (placed->column == 0 ? 0 : columns[0]) + child->margin[CSS_TOP];
	}

	/* The common Grid state no longer owns any output. */
	grid_release(&grid);
	*handled = 1;

	/* Succeeded: the physical axis mapping consumed this Grid. */
	return 0;
}

/* Lays out bounded fixed vertical tracks in physical x/y axes. */
static int
grid_vertical_fixed(
	struct layout_tree *tree,
	struct layout_box *box,
	int *handled)
{
	struct grid_state grid;
	struct grid_item *placed;
	struct layout_box *child;
	layout_unit *columns;
	layout_unit *rows;
	layout_unit area_width;
	layout_unit area_height;
	size_t index;
	int column;
	int row;
	int align;
	int justify;
	int side;
	int error;

	/* Other writing modes and Grid forms retain their existing layout path. */
	*handled = 0;
	if ((box->style->writing_mode != CSS_WRITING_VERTICAL_LR &&
	    box->style->writing_mode != CSS_WRITING_VERTICAL_RL) ||
	    box->style->direction != CSS_DIRECTION_LTR ||
	    box->style->display != CSS_DISPLAY_INLINE_GRID ||
	    box->style->height.unit != CSS_UNIT_AUTO ||
	    box->style->column_count == 0 || box->style->row_count == 0 ||
	    box->style->column_gap.value != 0 || box->style->row_gap.value != 0)
		return 0;

	/* The explicit tracks must have definite pixel sizes. */
	for (column = 0; column < box->style->column_count; column++) {
		if (box->style->columns[column].kind != CSS_TRACK_LENGTH ||
		    box->style->columns[column].size.unit != CSS_UNIT_PX)
			return 0;
	}
	for (row = 0; row < box->style->row_count; row++) {
		if (box->style->rows[row].kind != CSS_TRACK_LENGTH ||
		    box->style->rows[row].size.unit != CSS_UNIT_PX)
			return 0;
	}

	/* An inline grid can be laid out again at its shrink-to-fit physical width. */
	area_width = 0;
	for (row = 0; row < box->style->row_count; row++)
		area_width += layout_from_px(box->style->rows[row].size.value);
	if (box->style->width.unit != CSS_UNIT_AUTO &&
	    (box->style->width.unit != CSS_UNIT_PX ||
	    layout_from_px(box->style->width.value) != area_width))
		return 0;

	/* Out-of-flow or separately sized children still use the established path. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->replaced ||
		    (child->style->writing_mode != box->style->writing_mode &&
		    child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) ||
		    child->style->width.unit != CSS_UNIT_AUTO ||
		    child->style->height.unit != CSS_UNIT_AUTO)
			return 0;
		for (side = 0; side < 4; side++) {
			if (child->style->margin[side].unit == CSS_UNIT_AUTO)
				return 0;
		}
	}

	/* Placement remains the common logical grid algorithm. */
	memset(&grid, 0, sizeof(grid));
	error = grid_collect(box, &grid);
	if (error == 0)
		error = grid_place(&grid, box->style->grid_auto_flow);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}
	if (grid.column_count != box->style->column_count ||
	    grid.row_count != box->style->row_count) {
		grid_release(&grid);
		return 0;
	}

	/* This first physical mapping covers one track per item and start/stretch only. */
	for (index = 0; index < grid.item_count; index++) {
		placed = &grid.items[index];
		if (placed->column_span != 1 || placed->row_span != 1) {
			grid_release(&grid);
			return 0;
		}
		child = placed->box;
		align = grid_in_flow_align(child->style->align_self);
		if (align == CSS_ALIGN_AUTO)
			align = box->style->align_items;
		if (align == CSS_ALIGN_NORMAL)
			align = CSS_ALIGN_STRETCH;
		justify = child->style->justify_self;
		if (justify == CSS_ALIGN_AUTO)
			justify = box->style->justify_items;
		if (justify == CSS_ALIGN_NORMAL)
			justify = CSS_ALIGN_STRETCH;
		if ((align != CSS_ALIGN_START && align != CSS_ALIGN_STRETCH) ||
		    (justify != CSS_ALIGN_START && justify != CSS_ALIGN_STRETCH)) {
			grid_release(&grid);
			return 0;
		}
	}

	/* The line positions of both axes, one more than the tracks. */
	columns = wb_arena_alloc(&tree->arena, ((size_t)grid.column_count + 1U) * sizeof(*columns));
	if (columns == NULL) {
		grid_release(&grid);
		return ENOMEM;
	}
	rows = wb_arena_alloc(&tree->arena, ((size_t)grid.row_count + 1U) * sizeof(*rows));
	if (rows == NULL) {
		grid_release(&grid);
		return ENOMEM;
	}

	/* Columns advance downwards; rows advance in the writing mode's block direction. */
	columns[0] = 0;
	for (column = 0; column < grid.column_count; column++)
		columns[column + 1] = columns[column] + layout_from_px(box->style->columns[column].size.value);
	rows[0] = 0;
	for (row = 0; row < grid.row_count; row++)
		rows[row + 1] = rows[row] + layout_from_px(box->style->rows[row].size.value);
	box->width = rows[grid.row_count];
	box->height = columns[grid.column_count];
	box->grid_content = box->width;

	/* Each item receives the physical width of its row and height of its column. */
	for (index = 0; index < grid.item_count; index++) {
		placed = &grid.items[index];
		child = placed->box;
		area_width = rows[placed->row + 1] - rows[placed->row];
		area_height = columns[placed->column + 1] - columns[placed->column];
		align = grid_in_flow_align(child->style->align_self);
		if (align == CSS_ALIGN_AUTO)
			align = box->style->align_items;
		if (align == CSS_ALIGN_NORMAL)
			align = CSS_ALIGN_STRETCH;
		justify = child->style->justify_self;
		if (justify == CSS_ALIGN_AUTO)
			justify = box->style->justify_items;
		if (justify == CSS_ALIGN_NORMAL)
			justify = CSS_ALIGN_STRETCH;
		error = grid_lay_item(tree, child, area_width, align);
		if (error != 0) {
			grid_release(&grid);
			return error;
		}
		error = grid_relay_item(tree, child, area_width, area_height, justify);
		if (error != 0) {
			grid_release(&grid);
			return error;
		}
		if (box->style->writing_mode == CSS_WRITING_VERTICAL_RL) {
			/* The row's block-start edge is on the physical right. */
			child->x = box->width - rows[placed->row] - child->margin[CSS_RIGHT] -
			    child->border[CSS_LEFT] - child->padding[CSS_LEFT] - child->width -
			    child->padding[CSS_RIGHT] - child->border[CSS_RIGHT];
		} else {
			child->x = rows[placed->row] + child->margin[CSS_LEFT];
		}
		child->y = columns[placed->column] + child->margin[CSS_TOP];
	}

	/* Succeeded: the physical Grid path consumed this bounded case. */
	grid_release(&grid);
	*handled = 1;
	return 0;
}

/* Gathers a container's in-flow children as items, with the places their styles give on each axis. */
static int
grid_collect(
	struct layout_box *box,
	struct grid_state *grid)
{
	struct layout_box *child;
	struct grid_item *item;
	size_t count;
	size_t index;

	/* Counts the in-flow children. */
	count = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow)
			count++;
	}

	/* The array (one place at least, so that none is not NULL). */
	grid->items = calloc(count + 1U, sizeof(*grid->items));
	if (grid->items == NULL)
		return ENOMEM;

	/* The columns and rows of the explicit grid: the templates', or the areas' when they have more. */
	grid->column_count = box->style->column_count;
	grid->row_count = box->style->row_count;
	if (box->style->areas != NULL && box->style->areas->columns > grid->column_count)
		grid->column_count = box->style->areas->columns;
	if (box->style->areas != NULL && box->style->areas->rows > grid->row_count)
		grid->row_count = box->style->areas->rows;

	/* Each child, its places resolved against the explicit grid. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		item = &grid->items[grid->item_count];
		item->box = child;
		grid_resolve(&child->style->grid_column, grid->column_count, &item->column, &item->column_span);
		grid_resolve(&child->style->grid_row, grid->row_count, &item->row, &item->row_span);
		grid->item_count++;
	}

	/* The items in order-modified document order (a stable sort by order). */
	for (index = 1; index < grid->item_count; index++) {
		struct grid_item moving;
		size_t place;

		moving = grid->items[index];
		place = index;
		while (place > 0 && grid->items[place - 1U].box->style->order > moving.box->style->order) {
			grid->items[place] = grid->items[place - 1U];
			place--;
		}
		grid->items[place] = moving;
	}

	/* Succeeded: the items are gathered. */
	return 0;
}

/*
 * Resolves an item's place on one axis to its first track (-1 for auto)
 * and its span: lines count from 1, negative lines from the end of the
 * explicit tracks; a start and an end line give the span between them.
 * The area is held inside the most tracks, so sums of places stay small.
 */
static void
grid_resolve(
	const struct css_grid_place *place,
	int explicit_count,
	int *start,
	int *span)
{
	int first;
	int last;

	/* The start line's track, or none. */
	first = -1;
	if (place->start > 0)
		first = place->start - 1;
	if (place->start < 0)
		first = explicit_count + 1 + place->start;
	if (place->start < 0 && first < 0)
		first = 0;

	/* The end line's track (the one after the area), or none. */
	last = -1;
	if (place->end > 0)
		last = place->end - 1;
	if (place->end < 0)
		last = explicit_count + 1 + place->end;
	if (place->end < 0 && last < 0)
		last = 0;

	/* The span: between the lines, or the one given, or one. */
	*span = place->start_span;
	if (place->end_span > *span)
		*span = place->end_span;
	if (*span < 1)
		*span = 1;
	if (first >= 0 && last >= 0) {
		if (last < first) {
			*span = first - last;
			first = last;
		} else if (last > first) {
			*span = last - first;
		}
	} else if (first < 0 && last >= 0) {
		/* Only the end is known: the area ends there. */
		first = last - *span;
		if (first < 0)
			first = 0;
	}

	/* The area stays inside the most tracks. */
	if (first >= LAYOUT_GRID_TRACKS)
		first = LAYOUT_GRID_TRACKS - 1;
	if (*span > LAYOUT_GRID_TRACKS)
		*span = LAYOUT_GRID_TRACKS;
	if (first >= 0 && *span > LAYOUT_GRID_TRACKS - first)
		*span = LAYOUT_GRID_TRACKS - first;

	/* The first track, or -1 for auto. */
	*start = first;
}

/* Gives bounded vertical Grid absolute items their physical area and alignment. */
static void
grid_static_vertical_start(
	struct layout_box *box)
{
	struct layout_box *child;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	int column;
	int column_span;
	int row;
	int row_span;
	int align;
	int justify;
	int index;
	int framed;
	int horizontal_child;

	/* Only fixed two-by-two LTR tracks have this definite physical mapping. */
	if (box->style->position != CSS_POSITION_RELATIVE ||
	    box->style->display != CSS_DISPLAY_INLINE_GRID ||
	    box->style->direction != CSS_DIRECTION_LTR ||
	    box->style->column_count != 2 || box->style->row_count != 2 ||
	    box->style->column_gap.value != 0 || box->style->row_gap.value != 0)
		return;
	for (index = 0; index < 2; index++) {
		if (box->style->columns[index].kind != CSS_TRACK_LENGTH ||
		    box->style->columns[index].size.unit != CSS_UNIT_PX ||
		    box->style->rows[index].kind != CSS_TRACK_LENGTH ||
		    box->style->rows[index].size.unit != CSS_UNIT_PX)
			return;
	}
	framed = 0;
	for (index = 0; index < 4; index++) {
		if (box->border[index] != 0 || box->padding[index] != 0)
			framed = 1;
	}
	width = layout_from_px(box->style->rows[0].size.value + box->style->rows[1].size.value);
	if (box->width != width)
		return;

	/* Absolute children keep their sizing and are positioned after Grid layout. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style->position != CSS_POSITION_ABSOLUTE ||
		    child->style->width.unit != CSS_UNIT_AUTO ||
		    child->style->height.unit != CSS_UNIT_AUTO)
			continue;
		horizontal_child = !framed &&
		    child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    ((child->style->direction == CSS_DIRECTION_LTR &&
		    child->style->grid_row.start == 1 &&
		    child->style->grid_row.end == 2 &&
		    child->style->offset[CSS_TOP].unit == CSS_UNIT_AUTO &&
		    child->style->offset[CSS_BOTTOM].unit == CSS_UNIT_AUTO &&
		    ((child->style->grid_column.start == 1 &&
		    child->style->grid_column.end == 2 &&
		    child->style->offset[CSS_LEFT].unit == CSS_UNIT_PX &&
		    child->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO) ||
		    (child->style->grid_column.start == 2 &&
		    child->style->grid_column.end == 3 &&
		    child->style->offset[CSS_LEFT].unit == CSS_UNIT_AUTO &&
		    child->style->offset[CSS_RIGHT].unit == CSS_UNIT_PX))) ||
		    (child->style->direction == CSS_DIRECTION_RTL &&
		    child->style->grid_row.start == 2 &&
		    child->style->grid_row.end == 3 &&
		    child->style->offset[CSS_TOP].unit == CSS_UNIT_PX &&
		    child->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO &&
		    child->style->offset[CSS_BOTTOM].unit == CSS_UNIT_AUTO &&
		    ((box->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
		    child->style->grid_column.start == 1 &&
		    child->style->grid_column.end == 2 &&
		    child->style->offset[CSS_LEFT].unit == CSS_UNIT_AUTO) ||
		    (box->style->writing_mode == CSS_WRITING_VERTICAL_LR &&
		    child->style->grid_column.start == 2 &&
		    child->style->grid_column.end == 3 &&
		    child->style->offset[CSS_LEFT].unit == CSS_UNIT_PX))));
		/* These horizontal children have no frame in this bounded mapping. */
		for (index = 0; horizontal_child && index < 4; index++) {
			if (child->border[index] != 0 || child->padding[index] != 0)
				horizontal_child = 0;
		}
		if (child->style->writing_mode != box->style->writing_mode &&
		    !horizontal_child &&
		    !(((box->style->writing_mode == CSS_WRITING_VERTICAL_LR &&
		    child->style->writing_mode == CSS_WRITING_VERTICAL_RL) ||
		    (box->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
		    child->style->writing_mode == CSS_WRITING_VERTICAL_LR)) &&
		    child->style->direction == CSS_DIRECTION_LTR))
			continue;
		/* Explicit insets still use the same definite Grid area. */
		grid_resolve(&child->style->grid_column, 2, &column, &column_span);
		grid_resolve(&child->style->grid_row, 2, &row, &row_span);
		if (column < 0 || column >= 2 || row < 0 || row >= 2 ||
		    column_span != 1 || row_span != 1)
			continue;
		for (index = 0; index < 4; index++) {
			if (child->style->offset[index].unit != CSS_UNIT_AUTO)
				break;
		}
		if (index != 4 && child->style->grid_column.start > 0 &&
		    child->style->grid_column.end > 0 &&
		    child->style->grid_row.start > 0 &&
		    child->style->grid_row.end > 0)
			child->static_grid_area = 1;
		if (framed && index == 4 &&
		    (child->style->writing_mode != box->style->writing_mode ||
		    child->style->direction != CSS_DIRECTION_LTR))
			continue;
		if (framed && index != 4 && !child->static_grid_area)
			continue;
		align = child->style->align_self;
		if (align == CSS_ALIGN_AUTO)
			align = box->style->align_items;
		justify = child->style->justify_self;
		if (justify == CSS_ALIGN_AUTO)
			justify = box->style->justify_items;
		/* Invalid align-self:left/right falls back to normal, the static start edge. */
		if (align == CSS_ALIGN_NORMAL)
			align = CSS_ALIGN_START;
		if (justify == CSS_ALIGN_NORMAL)
			justify = CSS_ALIGN_START;
		if ((align != CSS_ALIGN_START && align != CSS_ALIGN_END &&
		    align != CSS_ALIGN_CENTER && align != CSS_ALIGN_LEFT &&
		    align != CSS_ALIGN_RIGHT && align != CSS_ALIGN_SELF_START &&
		    align != CSS_ALIGN_SELF_END) ||
		    (justify != CSS_ALIGN_START && justify != CSS_ALIGN_END &&
		    justify != CSS_ALIGN_CENTER && justify != CSS_ALIGN_LEFT &&
		    justify != CSS_ALIGN_RIGHT && justify != CSS_ALIGN_SELF_START &&
		    justify != CSS_ALIGN_SELF_END))
			continue;

		/* Logical columns descend; logical rows go right or left. */
		y = column == 0 ? 0 : layout_from_px(box->style->columns[0].size.value);
		x = row == 0 ? 0 : layout_from_px(box->style->rows[0].size.value);
		if (box->style->writing_mode == CSS_WRITING_VERTICAL_RL) {
			child->static_x = box->width - x;
			child->static_x_from_right = 1;
		} else {
			child->static_x = x;
		}
		child->static_y = y;
		if (align == CSS_ALIGN_SELF_START)
			child->static_x_align = child->style->writing_mode ==
			    CSS_WRITING_VERTICAL_RL ? CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;
		else if (align == CSS_ALIGN_SELF_END)
			child->static_x_align = child->style->writing_mode ==
			    CSS_WRITING_VERTICAL_RL ? CSS_ALIGN_LEFT : CSS_ALIGN_RIGHT;
		else
			child->static_x_align = align;
		child->static_x_area_width = layout_from_px(box->style->rows[row].size.value);
		child->static_x_align_from_right =
		    child->static_x_align == CSS_ALIGN_RIGHT ||
		    (child->static_x_align == CSS_ALIGN_END &&
		    box->style->writing_mode == CSS_WRITING_VERTICAL_LR);
		child->static_y_align =
		    (child->style->direction == CSS_DIRECTION_RTL &&
		    justify == CSS_ALIGN_SELF_START) ? CSS_ALIGN_END :
		    (child->style->direction == CSS_DIRECTION_RTL &&
		    justify == CSS_ALIGN_SELF_END) ? CSS_ALIGN_START :
		    justify == CSS_ALIGN_RIGHT ? CSS_ALIGN_END :
		    justify == CSS_ALIGN_LEFT ? CSS_ALIGN_START : justify;
		child->static_y_area_height =
		    layout_from_px(box->style->columns[column].size.value);
	}
}

/* Gives one direct absolute child the origin of its definite grid area. */
static void
grid_static_child(
	struct layout_box *box,
	struct layout_box *child,
	const struct grid_state *grid,
	layout_unit column_gap,
	layout_unit row_gap,
	layout_unit shift,
	layout_unit row_shift)
{
	layout_unit x;
	layout_unit y;
	int column;
	int column_span;
	int row;
	int row_span;
	int index;
	int justify;
	int align;
	int full_inline;
	int full_block;
	int auto_start_row;
	int auto_end_row;
	int explicit_inset;
	int orthogonal_rtl_inset;
	int orthogonal_frame_auto;
	int orthogonal_y_align;
	int parent_frame;
	int child_frame;
	layout_unit available_height;

	explicit_inset = child->style->offset[CSS_LEFT].unit != CSS_UNIT_AUTO ||
	    child->style->offset[CSS_RIGHT].unit != CSS_UNIT_AUTO ||
	    child->style->offset[CSS_TOP].unit != CSS_UNIT_AUTO ||
	    child->style->offset[CSS_BOTTOM].unit != CSS_UNIT_AUTO;
	if (explicit_inset &&
	    (child->style->grid_column.start <= 0 ||
	    child->style->grid_column.end <= 0 ||
	    child->style->grid_row.start <= 0 ||
	    child->style->grid_row.end <= 0))
		return;

	/* An absolute box never creates a track or enters auto-placement. */
	grid_resolve(&child->style->grid_column, box->style->column_count,
	    &column, &column_span);
	grid_resolve(&child->style->grid_row, box->style->row_count,
	    &row, &row_span);
	available_height = 0;
	if (box->style->align_content == CSS_ALIGN_CENTER &&
	    box->style->height.unit == CSS_UNIT_PX &&
	    box->padding[CSS_TOP] == 0 && box->padding[CSS_BOTTOM] == 0 &&
	    box->border[CSS_TOP] == 0 && box->border[CSS_BOTTOM] == 0)
		available_height = layout_from_px(box->style->height.value);
	full_block = available_height > 0 && child->style->grid_row.start == 0 &&
	    child->style->grid_row.end == 0 &&
	    child->style->grid_row.start_span == 0 &&
	    child->style->grid_row.end_span == 0;
	auto_start_row = available_height > 0 && child->style->grid_row.start == 0 &&
	    child->style->grid_row.end == 1;
	auto_end_row = available_height > 0 && child->style->grid_row.start == 2 &&
	    child->style->grid_row.end == 0;
	full_inline = child->style->grid_column.start == 0 &&
	    child->style->grid_column.end == 0 &&
	    child->style->grid_column.start_span == 0 &&
	    child->style->grid_column.end_span == 0;
	if (full_inline && (box->padding[CSS_LEFT] != 0 ||
	    box->padding[CSS_RIGHT] != 0 || box->border[CSS_LEFT] != 0 ||
	    box->border[CSS_RIGHT] != 0))
		return;
	if (column < 0 && !full_inline)
		return;
	if (row < 0 && !full_block)
		return;
	if (column_span < 1)
		return;
	if (row_span < 1)
		return;
	if (!full_inline && column + column_span > box->style->column_count)
		return;
	if (!full_block && row + row_span > box->style->row_count)
		return;
	justify = child->style->justify_self;
	if (justify == CSS_ALIGN_AUTO)
		justify = box->style->justify_items;
	parent_frame = 0;
	child_frame = 0;
	orthogonal_frame_auto = box->style->display == CSS_DISPLAY_INLINE_GRID &&
	    (box->style->direction == CSS_DIRECTION_LTR ||
	    box->style->direction == CSS_DIRECTION_RTL) &&
	    box->style->column_count == 2 && box->style->row_count == 2 &&
	    box->style->column_gap.value == 0 && box->style->row_gap.value == 0 &&
	    column_span == 1 && row == 0 && row_span == 1 &&
	    child->style->grid_column.start == column + 1 &&
	    child->style->grid_column.end == column + 2 &&
	    child->style->grid_row.start == 1 && child->style->grid_row.end == 2 &&
	    ((column == 0 &&
	    child->style->writing_mode == CSS_WRITING_VERTICAL_LR &&
	    justify == CSS_ALIGN_RIGHT) ||
	    (column == 1 &&
	    child->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
	    justify == CSS_ALIGN_CENTER)) &&
	    child->style->direction == box->style->direction &&
	    (child->style->width.unit == CSS_UNIT_AUTO ||
	    child->style->width.unit == CSS_UNIT_PX) &&
	    child->style->height.unit == CSS_UNIT_AUTO &&
	    !explicit_inset;
	for (index = 0; orthogonal_frame_auto && index < 2; index++) {
		if (box->style->columns[index].kind != CSS_TRACK_LENGTH ||
		    box->style->columns[index].size.unit != CSS_UNIT_PX ||
		    box->style->rows[index].kind != CSS_TRACK_LENGTH ||
		    box->style->rows[index].size.unit != CSS_UNIT_PX)
			orthogonal_frame_auto = 0;
	}
	if (orthogonal_frame_auto) {
		for (index = 0; index < 4; index++) {
			if (box->border[index] != 0 || box->padding[index] != 0)
				parent_frame = 1;
			if ((child->style->border_style[index] != CSS_BORDER_NONE &&
			    child->style->border_width[index] > 0) ||
			    (child->style->padding[index].unit == CSS_UNIT_PX &&
			    child->style->padding[index].value != 0))
				child_frame = 1;
		}
		orthogonal_frame_auto = parent_frame && child_frame;
	}
	orthogonal_rtl_inset = box->style->display == CSS_DISPLAY_INLINE_GRID &&
	    box->style->direction == CSS_DIRECTION_RTL &&
	    box->style->column_count == 2 && box->style->row_count == 2 &&
	    box->style->column_gap.value == 0 && box->style->row_gap.value == 0 &&
	    column_span == 1 && row_span == 1 &&
	    child->style->direction == CSS_DIRECTION_RTL &&
	    child->style->width.unit == CSS_UNIT_AUTO &&
	    child->style->height.unit == CSS_UNIT_AUTO &&
	    child->style->offset[CSS_BOTTOM].unit == CSS_UNIT_AUTO &&
	    ((row == 0 && column == 0 &&
	    child->style->writing_mode == CSS_WRITING_VERTICAL_LR &&
	    child->style->offset[CSS_TOP].unit == CSS_UNIT_AUTO &&
	    child->style->offset[CSS_LEFT].unit == CSS_UNIT_PX &&
	    child->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO) ||
	    (row == 0 && column == 1 &&
	    child->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
	    child->style->offset[CSS_TOP].unit == CSS_UNIT_AUTO &&
	    child->style->offset[CSS_RIGHT].unit == CSS_UNIT_PX &&
	    child->style->offset[CSS_LEFT].unit == CSS_UNIT_AUTO) ||
	    (row == 1 && column == 1 &&
	    child->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
	    child->style->offset[CSS_LEFT].unit == CSS_UNIT_PX &&
	    child->style->offset[CSS_TOP].unit == CSS_UNIT_PX &&
	    child->style->offset[CSS_RIGHT].unit == CSS_UNIT_AUTO));
	/* Only definite pixel tracks supply this orthogonal area. */
	for (index = 0; orthogonal_rtl_inset && index < 2; index++) {
		if (box->style->columns[index].kind != CSS_TRACK_LENGTH ||
		    box->style->columns[index].size.unit != CSS_UNIT_PX ||
		    box->style->rows[index].kind != CSS_TRACK_LENGTH ||
		    box->style->rows[index].size.unit != CSS_UNIT_PX)
			orthogonal_rtl_inset = 0;
	}
	/* A framed area stays on its established RTL path. */
	for (index = 0; orthogonal_rtl_inset && index < 4; index++) {
		if (box->border[index] != 0 || box->padding[index] != 0 ||
		    child->border[index] != 0 || child->padding[index] != 0)
			orthogonal_rtl_inset = 0;
	}
	if (box->style->direction == CSS_DIRECTION_RTL &&
	    justify != CSS_ALIGN_START && justify != CSS_ALIGN_END &&
	    justify != CSS_ALIGN_SELF_END && justify != CSS_ALIGN_CENTER &&
	    justify != CSS_ALIGN_LEFT && justify != CSS_ALIGN_RIGHT &&
	    justify != CSS_ALIGN_SELF_START &&
	    !(justify == CSS_ALIGN_NORMAL && orthogonal_rtl_inset))
		return;

	/* Track offsets include the container's content distribution and gaps. */
	x = shift;
	if (full_inline) {
		x = box->style->direction == CSS_DIRECTION_RTL ? box->width : 0;
		child->static_x_from_right = box->style->direction == CSS_DIRECTION_RTL;
	} else if (box->style->direction == CSS_DIRECTION_RTL) {
		/* The right edge includes the current column and every track after it. */
		for (index = column; index < grid->column_count; index++) {
			x += grid->columns[index];
			if (index + 1 < grid->column_count)
				x += column_gap;
		}
		child->static_x_from_right = 1;
	} else {
		for (index = 0; index < column; index++)
			x += grid->columns[index] + column_gap;
	}
	/* An auto start line reaches the padding edge, before content distribution. */
	if (child->style->grid_column.start == 0 &&
	    child->style->grid_column.end == 1)
		x = box->style->direction == CSS_DIRECTION_RTL ? box->width : 0;
	y = child->style->grid_row.start > 0 ? row_shift : 0;
	for (index = 0; !full_block && index < row; index++)
		y += grid->rows[index] + row_gap;
	child->static_x = x;
	child->static_y = y;
	if ((child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB ||
	    orthogonal_frame_auto) &&
	    (justify == CSS_ALIGN_END || justify == CSS_ALIGN_SELF_END ||
	    justify == CSS_ALIGN_CENTER || justify == CSS_ALIGN_LEFT ||
	    justify == CSS_ALIGN_RIGHT || justify == CSS_ALIGN_SELF_START)) {
		child->static_x_align = justify;
		child->static_x_safe = (child->style->justify_self != CSS_ALIGN_AUTO ?
		    (child->style->flex_keywords & 0x1000u) : (box->style->flex_keywords & 0x2000u)) != 0;
		if (justify == CSS_ALIGN_SELF_END)
			child->static_x_align_from_right =
			    child->style->direction == CSS_DIRECTION_LTR;
		else if (justify == CSS_ALIGN_SELF_START)
			child->static_x_align_from_right =
			    child->style->direction == CSS_DIRECTION_RTL;
		else
			child->static_x_align_from_right =
			    justify == CSS_ALIGN_RIGHT ||
			    (justify == CSS_ALIGN_END && box->style->direction == CSS_DIRECTION_LTR);
		if (full_inline) {
			child->static_x_area_width = box->width;
		} else {
			for (index = column; index < column + column_span; index++) {
				child->static_x_area_width += grid->columns[index];
				if (index + 1 < column + column_span)
					child->static_x_area_width += column_gap;
			}
		}
		/* An auto end line reaches the opposite padding edge. */
		if (child->style->grid_column.start == 2 &&
		    child->style->grid_column.end == 0)
			child->static_x_area_width = box->style->direction == CSS_DIRECTION_RTL ?
			    x : box->width - x;
		if (child->static_x_area_width < 0)
			child->static_x_area_width = 0;
	}
	align = grid_in_flow_align(child->style->align_self);
	if (align == CSS_ALIGN_AUTO)
		align = box->style->align_items;
	orthogonal_y_align = box->style->display == CSS_DISPLAY_INLINE_GRID &&
	    (box->style->direction == CSS_DIRECTION_LTR ||
	    box->style->direction == CSS_DIRECTION_RTL) &&
	    box->style->column_count == 2 && box->style->row_count == 2 &&
	    box->style->column_gap.value == 0 && box->style->row_gap.value == 0 &&
	    box->style->columns[0].kind == CSS_TRACK_LENGTH &&
	    box->style->columns[1].kind == CSS_TRACK_LENGTH &&
	    box->style->rows[0].kind == CSS_TRACK_LENGTH &&
	    box->style->rows[1].kind == CSS_TRACK_LENGTH &&
	    box->style->columns[0].size.unit == CSS_UNIT_PX &&
	    box->style->columns[1].size.unit == CSS_UNIT_PX &&
	    box->style->rows[0].size.unit == CSS_UNIT_PX &&
	    box->style->rows[1].size.unit == CSS_UNIT_PX &&
	    column == 1 && column_span == 1 && row == 0 && row_span == 1 &&
	    child->style->writing_mode == CSS_WRITING_VERTICAL_RL &&
	    child->style->direction == box->style->direction &&
	    child->style->width.unit == CSS_UNIT_AUTO &&
	    child->style->height.unit == CSS_UNIT_AUTO &&
	    child->style->offset[CSS_RIGHT].unit == CSS_UNIT_PX &&
	    child->style->offset[CSS_TOP].unit == CSS_UNIT_AUTO &&
	    child->style->offset[CSS_BOTTOM].unit == CSS_UNIT_AUTO;
	/* The orthogonal Y alignment applies to this frameless fixed area only. */
	for (index = 0; orthogonal_y_align && index < 4; index++) {
		if (box->border[index] != 0 || box->padding[index] != 0 ||
		    child->border[index] != 0 || child->padding[index] != 0)
			orthogonal_y_align = 0;
	}
	if ((child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB ||
	    orthogonal_y_align || (orthogonal_frame_auto && column == 1)) &&
	    (align == CSS_ALIGN_END || align == CSS_ALIGN_SELF_END ||
	    align == CSS_ALIGN_CENTER)) {
		child->static_y_align = align;
		child->static_y_safe = (child->style->align_self != CSS_ALIGN_AUTO ?
		    (child->style->flex_keywords & 128u) : (box->style->flex_keywords & 64u)) != 0;
		if (full_block) {
			child->static_y_area_height = available_height;
		} else if (auto_start_row) {
			child->static_y_area_height = row_shift;
		} else if (auto_end_row) {
			child->static_y_area_height = available_height - y;
		} else {
			for (index = row; index < row + row_span; index++) {
				child->static_y_area_height += grid->rows[index];
				if (index + 1 < row + row_span)
					child->static_y_area_height += row_gap;
			}
		}
		if (child->static_y_area_height < 0)
			child->static_y_area_height = 0;
	}
	/* Explicit insets use this definite Grid area as their containing block. */
	if (explicit_inset) {
		child->static_grid_area = 1;
		child->static_x_area_width = 0;
		for (index = column; index < column + column_span; index++) {
			child->static_x_area_width += grid->columns[index];
			if (index + 1 < column + column_span)
				child->static_x_area_width += column_gap;
		}
		child->static_y_area_height = 0;
		for (index = row; index < row + row_span; index++) {
			child->static_y_area_height += grid->rows[index];
			if (index + 1 < row + row_span)
				child->static_y_area_height += row_gap;
		}
	}
}

/* Sets how an absolute child is aligned in its static-position rectangle: justify-self across and align-self down. */
static void
grid_static_alignment(
	struct layout_box *box,
	struct layout_box *child)
{
	int justify;
	int align;
	int raw_align;
	int orthogonal;
	int rtl;
	int box_mode;
	int block_start_left;
	int inline_start_top;
	int item_left;

	rtl = box->style->direction == CSS_DIRECTION_RTL;
	justify = child->style->justify_self;
	if (justify == CSS_ALIGN_AUTO)
		justify = box->style->justify_items;
	align = grid_in_flow_align(child->style->align_self);
	if (align == CSS_ALIGN_AUTO)
		align = box->style->align_items;
	align = grid_in_flow_align(align);

	/* An item whose writing mode is orthogonal has its inline axis along the column axis: self-start and self-end follow its direction there. */
	orthogonal = child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB &&
	    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB;
	raw_align = child->style->align_self;
	if (raw_align == CSS_ALIGN_AUTO)
		raw_align = box->style->align_items;
	if (orthogonal && raw_align == CSS_ALIGN_SELF_END)
		align = child->style->direction == CSS_DIRECTION_RTL ? CSS_ALIGN_START : CSS_ALIGN_END;
	else if (orthogonal && raw_align == CSS_ALIGN_SELF_START)
		align = child->style->direction == CSS_DIRECTION_RTL ? CSS_ALIGN_END : CSS_ALIGN_START;

	/*
	 * A horizontal item of a vertical grid has its inline axis along the grid's block axis and its block axis
	 * (top to bottom) along the grid's inline axis: self-start and self-end name the item's edges there.
	 */
	if (box->physical_style != NULL && layout_physical_mode(box) != CSS_WRITING_HORIZONTAL_TB &&
	    child->physical_style == NULL && child->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		box_mode = layout_physical_mode(box);
		block_start_left = box_mode != CSS_WRITING_VERTICAL_RL;
		inline_start_top = (box->style->direction == CSS_DIRECTION_LTR) !=
		    (box->physical_style->writing_mode == CSS_WRITING_VERTICAL_LR && box->physical_style->writing_sideways == 1);
		item_left = child->style->direction == CSS_DIRECTION_LTR;
		raw_align = child->style->align_self;
		if (raw_align == CSS_ALIGN_AUTO)
			raw_align = box->style->align_items;
		if (raw_align == CSS_ALIGN_SELF_START)
			align = item_left == block_start_left ? CSS_ALIGN_START : CSS_ALIGN_END;
		else if (raw_align == CSS_ALIGN_SELF_END)
			align = item_left == block_start_left ? CSS_ALIGN_END : CSS_ALIGN_START;
		if (justify == CSS_ALIGN_SELF_START)
			justify = inline_start_top ? CSS_ALIGN_START : CSS_ALIGN_END;
		else if (justify == CSS_ALIGN_SELF_END)
			justify = inline_start_top ? CSS_ALIGN_END : CSS_ALIGN_START;
	}
	child->static_x_align = CSS_ALIGN_AUTO;
	child->static_y_align = CSS_ALIGN_AUTO;
	if (justify == CSS_ALIGN_END || justify == CSS_ALIGN_SELF_END ||
	    justify == CSS_ALIGN_CENTER || justify == CSS_ALIGN_LEFT ||
	    justify == CSS_ALIGN_RIGHT || justify == CSS_ALIGN_SELF_START) {
		child->static_x_align = justify;
		child->static_x_safe = (child->style->justify_self != CSS_ALIGN_AUTO ?
		    (child->style->flex_keywords & 0x1000u) : (box->style->flex_keywords & 0x2000u)) != 0;
		if (justify == CSS_ALIGN_SELF_END && orthogonal)
			child->static_x_align_from_right = child->style->writing_mode == CSS_WRITING_VERTICAL_LR;
		else if (justify == CSS_ALIGN_SELF_START && orthogonal)
			child->static_x_align_from_right = child->style->writing_mode == CSS_WRITING_VERTICAL_RL;
		else if (justify == CSS_ALIGN_SELF_END)
			child->static_x_align_from_right = child->style->direction == CSS_DIRECTION_LTR;
		else if (justify == CSS_ALIGN_SELF_START)
			child->static_x_align_from_right = child->style->direction == CSS_DIRECTION_RTL;
		else
			child->static_x_align_from_right = justify == CSS_ALIGN_RIGHT ||
			    (justify == CSS_ALIGN_END && !rtl);
	}
	if (align == CSS_ALIGN_END || align == CSS_ALIGN_CENTER) {
		child->static_y_align = align;
		child->static_y_safe = (child->style->align_self != CSS_ALIGN_AUTO ?
		    (child->style->flex_keywords & 128u) : (box->style->flex_keywords & 64u)) != 0;
	}
}

/*
 * The static position of an absolute child of a grid container that is not
 * its containing block: the content box is the rectangle, and the child's
 * grid area is not used.
 */
static void
grid_static_content_box(
	struct layout_box *box,
	struct layout_box *child,
	layout_unit content_height)
{
	int rtl;

	rtl = box->style->direction == CSS_DIRECTION_RTL;
	child->static_x = rtl ? box->width : 0;
	child->static_y = 0;
	child->static_x_from_right = rtl;
	child->static_x_area_width = box->width;
	child->static_y_area_height = content_height;
	child->static_fills_parent = 1;
	grid_static_alignment(box, child);
}

/* Gives each direct absolute child the origin of its definite grid area. */
static void
grid_static_position(
	struct layout_box *box,
	const struct grid_state *grid,
	layout_unit column_gap,
	layout_unit row_gap,
	layout_unit shift,
	layout_unit row_shift)
{
	struct layout_box *child;
	layout_unit content_height;
	int own_block;
	int index;

	/* Other writing directions retain their existing static-position path. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		if (box->style->position == CSS_POSITION_RELATIVE)
			grid_static_vertical_start(box);
		return;
	}
	if (box->style->direction != CSS_DIRECTION_LTR &&
	    box->style->direction != CSS_DIRECTION_RTL)
		return;

	/* A direct absolute child can use a definite explicit area without becoming a grid item. */
	/* A container that is not a containing block does not use the child's grid area. */
	own_block = layout_contains_absolute(box);
	content_height = box->style->height.unit == CSS_UNIT_PX ?
	    layout_from_px(box->style->height.value) : 0;
	if (box->style->height.unit != CSS_UNIT_PX) {
		for (index = 0; index < grid->row_count; index++)
			content_height += grid->rows[index];
		if (grid->row_count > 1)
			content_height += row_gap * (layout_unit)(grid->row_count - 1);
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style->position != CSS_POSITION_ABSOLUTE && child->style->position != CSS_POSITION_FIXED)
			continue;

		/* A fixed child of a grid that does not contain it is aligned in the content box, as an absolute one is. */
		if (!own_block || (child->style->position == CSS_POSITION_FIXED && layout_containing_box(child) != box))
			grid_static_content_box(box, child, content_height);
		else
			grid_static_child(box, child, grid, column_gap, row_gap, shift, row_shift);
	}
}

/*
 * Finds the lines an absolute child's placement names, as 1-based line
 * numbers (0 when the edge is auto).  A line outside the implicit grid
 * is auto, and a span next to a definite line counts from it.
 */
static void
grid_abspos_lines(
	const struct css_grid_place *place,
	int explicit_count,
	int tracks,
	int *first,
	int *last)
{
	int start;
	int end;

	start = 0;
	end = 0;
	if (place->start > 0)
		start = place->start;
	else if (place->start < 0)
		start = explicit_count + 2 + place->start;
	if (place->end > 0)
		end = place->end;
	else if (place->end < 0)
		end = explicit_count + 2 + place->end;
	if (start == 0 && end != 0 && place->start_span > 0)
		start = end - place->start_span;
	if (end == 0 && start != 0 && place->end_span > 0)
		end = start + place->end_span;
	if (start != 0 && end != 0 && end < start) {
		int swap;

		swap = start;
		start = end;
		end = swap;
	}
	if (start != 0 && start == end)
		end = start + 1;
	if (start < 1 || start > tracks + 1)
		start = 0;
	if (end < 1 || end > tracks + 1)
		end = 0;
	*first = start;
	*last = end;
}

/*
 * Gives each absolute child of a grid that contains it the containing block its
 * lines name: the tracks' edges, or the padding edge where a line is auto.
 */
static void
grid_abspos_areas(
	struct layout_box *box,
	const struct grid_state *grid,
	layout_unit column_gap,
	layout_unit row_gap,
	layout_unit shift,
	layout_unit row_shift)
{
	struct layout_box *child;

	/* The grid is the containing block only when it contains absolute boxes (positioned, transformed, will-change); other flows keep their paths. */
	if (!layout_contains_absolute(box) ||
	    box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
	    (box->style->direction != CSS_DIRECTION_LTR && box->style->direction != CSS_DIRECTION_RTL))
		return;
	for (child = box->first_child; child != NULL; child = child->next)
		grid_abspos_one(box, child, grid, column_gap, row_gap, shift, row_shift, 0, 0, 1);
}

/*
 * Finds the boxes out of the flow below the grid's items whose containing block is the grid (the grid-placement
 * properties name their area), with the offset of their parent's content box from the grid's.
 */
static void
grid_abspos_deeper(
	struct layout_box *box,
	struct layout_box *walk,
	const struct grid_state *grid,
	layout_unit column_gap,
	layout_unit row_gap,
	layout_unit shift,
	layout_unit row_shift,
	layout_unit off_x,
	layout_unit off_y,
	int depth)
{
	struct layout_box *child;

	if (depth > 32)
		return;
	for (child = walk->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			if (walk != box && child->style->position == CSS_POSITION_ABSOLUTE && layout_containing_box(child) == box)
				grid_abspos_one(box, child, grid, column_gap, row_gap, shift, row_shift, off_x, off_y, 0);
			continue;
		}
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK)
			continue;

		/* A grid inside lays its own items out; what its lines name (a subgrid's) is not the outer grid's. */
		if (child->style->display == CSS_DISPLAY_GRID || child->style->display == CSS_DISPLAY_INLINE_GRID ||
		    child->style->column_subgrid != NULL || child->style->row_subgrid != NULL)
			continue;
		grid_abspos_deeper(box, child, grid, column_gap, row_gap, shift, row_shift,
		    off_x + child->x + child->border[CSS_LEFT] + child->padding[CSS_LEFT] + (walk == box ? 0 : 0),
		    off_y + child->y + child->border[CSS_TOP] + child->padding[CSS_TOP], depth + 1);
	}
}

/*
 * Gives a box out of the flow the grid area its grid-placement properties name as its containing block (and, for a
 * child of the grid, the static position at the area's start corner).  off_x and off_y are the offsets of its parent's
 * content box from the grid's, which the cb of a deeper box is relative to.
 */
static void
grid_abspos_one(
	struct layout_box *box,
	struct layout_box *child,
	const struct grid_state *grid,
	layout_unit column_gap,
	layout_unit row_gap,
	layout_unit shift,
	layout_unit row_shift,
	layout_unit off_x,
	layout_unit off_y,
	int direct)
{
	layout_unit begin;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;
	layout_unit total;
	layout_unit content_height;
	int first_column;
	int last_column;
	int first_row;
	int last_row;
	int index;
	int rtl;

	rtl = box->style->direction == CSS_DIRECTION_RTL;
	{
		if ((child->style->position != CSS_POSITION_ABSOLUTE &&
		    !(child->style->position == CSS_POSITION_FIXED && layout_containing_box(child) == box)) ||
		    child->static_grid_area)
			return;
		if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			return;
		/* A grid without items has no implicit tracks: a line beyond the explicit ones is auto. */
		grid_abspos_lines(&child->style->grid_column, box->style->column_count,
		    grid->item_count == 0 ? box->style->column_count : grid->column_count, &first_column, &last_column);
		grid_abspos_lines(&child->style->grid_row, box->style->row_count,
		    grid->item_count == 0 ? box->style->row_count : grid->row_count, &first_row, &last_row);

		/* A deeper box that names no line keeps the grid's padding box, and one that names lines by name leaves them to a subgrid. */
		if (!direct && first_column == 0 && last_column == 0 && first_row == 0 && last_row == 0)
			return;
		if (!direct && (child->style->grid_column.start_name != NULL || child->style->grid_column.end_name != NULL ||
		    child->style->grid_row.start_name != NULL || child->style->grid_row.end_name != NULL))
			return;

		/* The columns: logical offsets from the start of the track strip. */
		/* A collapsed (auto-fit) track is as wide as its gutter is negative; with every track collapsed nothing is left. */
		total = column_gap * (layout_unit)(grid->column_count - 1);
		for (index = 0; index < grid->column_count; index++)
			total += grid->columns[index];
		if (grid->column_collapsed != NULL && grid_live_tracks(grid->column_collapsed, grid->column_count) == 0)
			total = 0;
		left = 0;
		right = 0;
		begin = 0;
		child->cb_left_auto = 0;
		child->cb_right_auto = 0;
		for (index = 0; index < grid->column_count; index++) {
			if (first_column == index + 1)
				left = begin;
			begin += grid->columns[index];
			if (last_column == index + 2)
				right = begin < 0 ? 0 : begin;
			begin += column_gap;
		}
		if (first_column == grid->column_count + 1)
			left = total;
		if (last_column == 1)
			right = 0;
		if (rtl) {
			/* The strip runs from the right: logical start is the physical right. */
			layout_unit physical_left;
			layout_unit physical_right;
			int left_auto;
			int right_auto;

			left_auto = last_column == 0;
			right_auto = first_column == 0;
			physical_left = shift + total - right;
			physical_right = shift + total - left;
			child->cb_left_auto = left_auto;
			child->cb_right_auto = right_auto;
			child->cb_left = (left_auto ? -box->padding[CSS_LEFT] : physical_left) - off_x;
			child->cb_right = (right_auto ? box->width + box->padding[CSS_RIGHT] : physical_right) - off_x;
		} else {
			child->cb_left_auto = first_column == 0;
			child->cb_right_auto = last_column == 0;
			child->cb_left = (child->cb_left_auto ? -box->padding[CSS_LEFT] : shift + left) - off_x;
			child->cb_right = (child->cb_right_auto ? box->width + box->padding[CSS_RIGHT] : shift + right) - off_x;
		}

		/* The rows. */
		total = row_gap * (layout_unit)(grid->row_count - 1);
		for (index = 0; index < grid->row_count; index++)
			total += grid->rows[index];
		if (grid->row_collapsed != NULL && grid_live_tracks(grid->row_collapsed, grid->row_count) == 0)
			total = 0;
		top = 0;
		bottom = 0;
		begin = 0;
		for (index = 0; index < grid->row_count; index++) {
			if (first_row == index + 1)
				top = begin;
			begin += grid->rows[index];
			if (last_row == index + 2)
				bottom = begin < 0 ? 0 : begin;
			begin += row_gap;
		}
		if (first_row == grid->row_count + 1)
			top = total;
		if (last_row == 1)
			bottom = 0;
		child->cb_top_auto = first_row == 0;
		child->cb_bottom_auto = last_row == 0;
		child->cb_top = (child->cb_top_auto ? -box->padding[CSS_TOP] : row_shift + top) - off_y;
		child->cb_bottom = (child->cb_bottom_auto ? 0 : row_shift + bottom) - off_y;
		child->cb_set = 1;
		child->area_from_anchor = 0;

		/* A deeper box's auto edges are the grid's padding edges in the same frame as its lines (the grid's own coordinates are not its parent's). */
		if (!direct) {
			if (child->cb_left_auto) {
				child->cb_left = -box->padding[CSS_LEFT] - off_x;
				child->cb_left_auto = 0;
			}
			if (child->cb_right_auto) {
				child->cb_right = box->width + box->padding[CSS_RIGHT] - off_x;
				child->cb_right_auto = 0;
			}
			if (child->cb_top_auto) {
				child->cb_top = -box->padding[CSS_TOP] - off_y;
				child->cb_top_auto = 0;
			}
			if (child->cb_bottom_auto) {
				/* The content height is not final yet: the definite height, or the rows. */
				content_height = box->style->height.unit == CSS_UNIT_PX ? layout_from_px(box->style->height.value) : 0;
				if (box->style->height.unit != CSS_UNIT_PX) {
					for (index = 0; index < grid->row_count; index++)
						content_height += grid->rows[index];
					if (grid->row_count > 1)
						content_height += row_gap * (layout_unit)(grid->row_count - 1);
				}
				child->cb_bottom = content_height + box->padding[CSS_BOTTOM] - off_y;
				child->cb_bottom_auto = 0;
			}
			return;
		}

		/* The static position starts at the area's start corner; up to an auto edge its extent waits for the grid's height. */
		child->static_fills_cb = 1;
		child->static_x = rtl ? child->cb_right : child->cb_left;
		child->static_x_from_right = rtl;
		child->static_x_area_width = child->cb_right - child->cb_left;
		if (child->static_x_area_width < 0)
			child->static_x_area_width = 0;
		child->static_y = child->cb_top;
		if (!child->cb_bottom_auto) {
			child->static_y_area_height = child->cb_bottom - child->cb_top;
			if (child->static_y_area_height < 0)
				child->static_y_area_height = 0;
		}
		grid_static_alignment(box, child);
	}
}

/*
 * Places every item in the cells: the ones with both lines given first,
 * then the ones with a row, then the rest row after row in the first free
 * cells after the last one placed.  The grid grows to hold them.
 */
static int
grid_place(
	struct grid_state *grid,
	int auto_flow)
{
	struct grid_item *item;
	size_t index;
	int exchanged;
	int error;

	/* Column flow is row flow with the grid's two axes exchanged. */
	if (!(auto_flow & CSS_GRID_FLOW_COLUMN))
		return grid_place_row(grid, auto_flow & CSS_GRID_FLOW_DENSE);
	for (index = 0; index < grid->item_count; index++) {
		item = &grid->items[index];
		exchanged = item->column;
		item->column = item->row;
		item->row = exchanged;
		exchanged = item->column_span;
		item->column_span = item->row_span;
		item->row_span = exchanged;
	}
	exchanged = grid->column_count;
	grid->column_count = grid->row_count;
	grid->row_count = exchanged;

	/* The occupancy map is only needed inside placement, in its transposed axes. */
	error = grid_place_row(grid, auto_flow & CSS_GRID_FLOW_DENSE);
	exchanged = grid->column_count;
	grid->column_count = grid->row_count;
	grid->row_count = exchanged;
	for (index = 0; index < grid->item_count; index++) {
		item = &grid->items[index];
		exchanged = item->column;
		item->column = item->row;
		item->row = exchanged;
		exchanged = item->column_span;
		item->column_span = item->row_span;
		item->row_span = exchanged;
	}
	return error;
}

/* Places items in row order, optionally starting each search at the first cell. */
static int
grid_place_row(
	struct grid_state *grid,
	int dense)
{
	struct grid_item *item;
	int *past;
	size_t index;
	int columns;
	int cursor_row;
	int cursor_column;
	int error;
	int pass;
	int fits;

	/* The columns: the template's, and as many more as the items given a column need. */
	for (index = 0; index < grid->item_count; index++) {
		item = &grid->items[index];
		if (item->column >= 0 && item->column + item->column_span > grid->column_count)
			grid->column_count = item->column + item->column_span;
		if (item->column_span > grid->column_count)
			grid->column_count = item->column_span;
	}

	/* A grid has one column at least. */
	if (grid->column_count < 1)
		grid->column_count = 1;

	/* An auto item's span is at most the columns there are. */
	for (index = 0; index < grid->item_count; index++) {
		item = &grid->items[index];
		if (item->column_span > grid->column_count)
			item->column_span = grid->column_count;
	}

	/*
	 * The items with a column and a row, then those with a row only: in free columns of their rows, past the last ones they
	 * took (a row is always one of the most tracks).
	 */
	columns = grid->column_count;
	past = NULL;
	for (pass = 0; pass < 2; pass++) {
		for (index = 0; index < grid->item_count; index++) {
			item = &grid->items[index];
			if (item->row < 0)
				continue;
			if (pass == 0 && item->column < 0)
				continue;
			if (pass == 1 && item->column >= 0)
				continue;

			/* An item with a row only takes the first columns free in it. */
			if (item->column < 0) {
				if (past == NULL)
					past = calloc(LAYOUT_GRID_TRACKS, sizeof(*past));
				if (past == NULL)
					return ENOMEM;
				item->column = 0;
				if (!dense)
					item->column = past[item->row];
				error = grid_free_column(grid, item);
				if (error != 0) {
					free(past);
					return error;
				}
			}

			/* The item takes its cells. */
			error = grid_take(grid, item);
			if (error != 0) {
				free(past);
				return error;
			}
			if (pass == 1)
				past[item->row] = item->column + item->column_span;
			if (item->column + item->column_span > columns)
				columns = item->column + item->column_span;
		}
	}

	/* The grid keeps the columns that were needed. */
	free(past);
	for (index = 1; columns < grid->column_count && index < (size_t)grid->taken_rows; index++)
		memmove(grid->taken + index * (size_t)columns, grid->taken + index * (size_t)grid->column_count, (size_t)columns);
	grid->column_count = columns;

	/* The rest, row after row from the last one placed. */
	cursor_row = 0;
	cursor_column = 0;
	for (index = 0; index < grid->item_count; index++) {
		item = &grid->items[index];
		if (item->row >= 0)
			continue;
		if (dense) {
			cursor_row = 0;
			cursor_column = 0;
		}

		/* A column given: the first row from the cursor where the area is free. */
		if (item->column >= 0) {
			if (item->column < cursor_column)
				cursor_row++;
			fits = grid_fits(grid, cursor_row, item->column, item->row_span, item->column_span);
			while (!fits && cursor_row < LAYOUT_GRID_TRACKS) {
				cursor_row++;
				fits = grid_fits(grid, cursor_row, item->column, item->row_span, item->column_span);
			}

			/* The cursor is at the item's column. */
			cursor_column = item->column;
		} else {
			/* No column: the first free cells from the cursor, row after row. */
			fits = 0;
			while (!fits && cursor_row < LAYOUT_GRID_TRACKS) {
				if (cursor_column + item->column_span > grid->column_count) {
					cursor_row++;
					cursor_column = 0;
					continue;
				}

				/* The area at the cursor, or the next column. */
				fits = grid_fits(grid, cursor_row, cursor_column, item->row_span, item->column_span);
				if (!fits)
					cursor_column++;
			}
		}

		/* The item takes its cells, and the cursor moves past them. */
		if (item->column < 0)
			item->column = cursor_column;
		item->row = cursor_row;
		error = grid_take(grid, item);
		if (error != 0)
			return error;
		cursor_column = item->column + item->column_span;
	}

	/* The rows: the template's, and as many more as the items took. */
	if (grid->taken_rows > grid->row_count)
		grid->row_count = grid->taken_rows;

	/* Succeeded: every item has its area. */
	return 0;
}

/* Moves an item with a row right to the first columns free from its column on, adding columns when there are none. */
static int
grid_free_column(
	struct grid_state *grid,
	struct grid_item *item)
{
	unsigned char *taken;
	size_t columns;
	size_t row;
	int fits;

	for (;;) {
		/* The columns there are. */
		while (item->column + item->column_span <= grid->column_count) {
			fits = grid_fits(grid, item->row, item->column, item->row_span, item->column_span);
			if (fits)
				return 0;
			item->column++;
		}

		/* Past them: twice as many, up to the most a grid has (the item then overlaps the last ones). */
		if (grid->column_count >= LAYOUT_GRID_TRACKS)
			return 0;
		columns = (size_t)grid->column_count * 2U + (size_t)item->column_span;
		if (columns > LAYOUT_GRID_TRACKS)
			columns = LAYOUT_GRID_TRACKS;
		taken = calloc((size_t)grid->taken_rows + 1U, columns);
		if (taken == NULL)
			return ENOMEM;
		for (row = 0; row < (size_t)grid->taken_rows; row++)
			memcpy(taken + row * columns, grid->taken + row * (size_t)grid->column_count, (size_t)grid->column_count);
		free(grid->taken);
		grid->taken = taken;
		grid->column_count = (int)columns;
	}
}

/*
 * Puts the items placed past the tracks a subgrid takes from its parent on the
 * last of them: it has no implicit ones.
 * https://drafts.csswg.org/css-grid-2/#subgrid-implicit
 */
static void
grid_subgrid_keep(
	const struct layout_box *sub,
	struct grid_state *grid)
{
	struct grid_item *item;
	size_t index;
	int columns;
	int rows;

	columns = sub->subgrid_column_span;
	rows = sub->subgrid_row_span;
	for (index = 0; index < grid->item_count; index++) {
		item = &grid->items[index];
		if (columns > 0 && item->column >= columns)
			item->column = columns - 1;
		if (columns > 0 && item->column_span > columns - item->column)
			item->column_span = columns - item->column;
		if (rows > 0 && item->row >= rows)
			item->row = rows - 1;
		if (rows > 0 && item->row_span > rows - item->row)
			item->row_span = rows - item->row;
	}
	if (columns > 0 && grid->column_count > columns)
		grid->column_count = columns;
	if (rows > 0 && grid->row_count > rows)
		grid->row_count = rows;
}

/* Tells whether an area's cells are all free (rows past the grid's are free). */
static int
grid_fits(
	const struct grid_state *grid,
	int row,
	int column,
	int row_span,
	int column_span)
{
	int y;
	int x;

	/* Each cell of the area inside the rows there are. */
	for (y = row; y < row + row_span && y < grid->taken_rows; y++) {
		for (x = column; x < column + column_span; x++) {
			if (grid->taken[(size_t)y * (size_t)grid->column_count + (size_t)x])
				return 0;
		}
	}

	/* The area is free. */
	return 1;
}

/*
 * Marks an item's cells taken, growing the rows to hold it.  An area past the
 * most rows or past the columns is moved inside them first: the item keeps the
 * area that was taken, which its tracks are read by.
 */
static int
grid_take(
	struct grid_state *grid,
	struct grid_item *item)
{
	unsigned char *taken;
	int rows;
	int y;
	int x;

	/* The area stays inside the most rows and the columns there are (no span is wider than them). */
	if (item->row >= LAYOUT_GRID_TRACKS)
		item->row = LAYOUT_GRID_TRACKS - 1;
	if (item->row_span > LAYOUT_GRID_TRACKS - item->row)
		item->row_span = LAYOUT_GRID_TRACKS - item->row;
	if (item->column > grid->column_count - item->column_span)
		item->column = grid->column_count - item->column_span;

	/* More rows when the area reaches past them. */
	rows = item->row + item->row_span;
	if (rows > grid->taken_rows) {
		taken = realloc(grid->taken, (size_t)rows * (size_t)grid->column_count);
		if (taken == NULL)
			return ENOMEM;
		memset(taken + (size_t)grid->taken_rows * (size_t)grid->column_count, 0,
		    (size_t)(rows - grid->taken_rows) * (size_t)grid->column_count);
		grid->taken = taken;
		grid->taken_rows = rows;
	}

	/* The cells. */
	for (y = item->row; y < item->row + item->row_span; y++) {
		for (x = item->column; x < item->column + item->column_span; x++)
			grid->taken[(size_t)y * (size_t)grid->column_count + (size_t)x] = 1;
	}

	/* Succeeded: the area is taken. */
	return 0;
}

/* Returns a declared column track, cycling implicit sizes after the explicit grid. */
static const struct css_track *
grid_column_track(
	const struct css_style *style,
	int column)
{
	if (column < style->column_count)
		return &style->columns[column];
	return &style->auto_columns[(column - style->column_count) % style->auto_column_count];
}

/* Returns a declared row track, cycling implicit sizes after the explicit grid. */
static const struct css_track *
grid_row_track(
	const struct css_style *style,
	int row)
{
	if (row < style->row_count)
		return &style->rows[row];
	return &style->auto_rows[(row - style->row_count) % style->auto_row_count];
}

/* No group on a track: farther back than any baseline. */
#define GRID_BASELINE_NONE (-(layout_unit)0x3fffffff)

/*
 * One entry of an axis' sizing: a box (or a stand-in of a fixed size) with
 * the tracks it covers and what its edges add; the items of a subgrid
 * stand in the parent's list at the parent's track numbers.
 */
struct grid_flat {
	struct layout_box *box;
	int start;
	int span;
	int row;
	int row_span;
	layout_unit extra;
	/* The part of extra on the first track's side. */
	layout_unit extra_start;
	/* The container whose alignment the item follows (a subgrid for its items). */
	const struct layout_box *container;
	/* Its baseline group (0 none, 1 flush to the left or top, 2 to the right or bottom), and how far its margin box, with extra, reaches before and after its baseline. */
	int group;
	/* Whether its size depends on the tracks its made baseline would size: it only goes to its group's side. */
	int alone;
	layout_unit before;
	layout_unit after;
	/* What sharing the group's baseline adds to its contribution. */
	layout_unit shim;
	/* Its max-content outer width when that was asked for its baseline. */
	layout_unit measured;
	/* At least zero: a stand-in of this size, without a box. */
	layout_unit fixed_size;
	/* What a stand-in contributes where the max-content one is not asked for. */
	layout_unit fixed_least;
};

/* The entries of one axis' sizing and how many tracks the axis has. */
struct grid_flat_list {
	struct grid_flat *entries;
	size_t count;
	size_t capacity;
	int tracks;
	/* The farthest each track's two groups reach (before for the first, after for the second); NULL when no item aligns by a baseline. */
	layout_unit *baselines;
};

/*
 * A subgrid's tracks are asked for by the parent's axis (columns 1 its
 * columns), and are kept by the subgrid's own one.
 */

/* Returns the style a box has as its own children see it: a turned item's physical one. */
static const struct css_style *
grid_inner_style(
	const struct layout_box *box)
{
	/* A turned item's style is the one seen from outside; its children keep their physical ones. */
	if (box->turned)
		return box->physical_style;
	return box->style;
}

/* Tells whether a subgrid's writing mode is orthogonal to the grid it is in. */
static int
grid_subgrid_orthogonal(
	const struct layout_box *sub)
{
	const struct css_style *outer;
	int horizontal;
	int outer_horizontal;

	/* A box in no grid is orthogonal to none. */
	if (sub->parent == NULL)
		return 0;

	/* Parallel writing modes are both horizontal, or both vertical. */
	outer = grid_inner_style(sub->parent);
	horizontal = 0;
	if (sub->style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
		horizontal = 1;
	outer_horizontal = 0;
	if (outer->writing_mode == CSS_WRITING_HORIZONTAL_TB)
		outer_horizontal = 1;
	if (horizontal != outer_horizontal)
		return 1;

	/* Succeeded: the two are parallel. */
	return 0;
}

/*
 * Counts the orthogonal subgrids a box is nested in, itself among them.  Only
 * what the tree and its styles declare is read, so the answer is the same all
 * through a layout.
 */
static int
grid_subgrid_turns(
	const struct layout_box *sub)
{
	const struct layout_box *box;
	int display;
	int outer_display;
	int mode;
	int outer_mode;
	int horizontal;
	int outer_horizontal;
	int turns;

	/* Each box from here up that is a grid in a grid and declares a subgrid. */
	turns = 0;
	for (box = sub; box->parent != NULL; box = box->parent) {
		if (box->style->column_subgrid == NULL && box->style->row_subgrid == NULL)
			continue;
		display = box->style->display;
		if (display != CSS_DISPLAY_GRID && display != CSS_DISPLAY_INLINE_GRID)
			continue;
		outer_display = box->parent->style->display;
		if (outer_display != CSS_DISPLAY_GRID && outer_display != CSS_DISPLAY_INLINE_GRID)
			continue;

		/* The writing modes the two were given, whichever coordinates they are laid out in now. */
		mode = layout_physical_mode(box);
		outer_mode = layout_physical_mode(box->parent);
		horizontal = 0;
		if (mode == CSS_WRITING_HORIZONTAL_TB)
			horizontal = 1;
		outer_horizontal = 0;
		if (outer_mode == CSS_WRITING_HORIZONTAL_TB)
			outer_horizontal = 1;
		if (horizontal != outer_horizontal)
			turns++;
	}

	/* Succeeded: the count. */
	return turns;
}

/* Returns the subgrid's own axis that lies along an axis of its parent. */
static int
grid_subgrid_own_axis(
	const struct layout_box *sub,
	int columns)
{
	int orthogonal;

	/* An orthogonal subgrid's rows lie along its parent's columns, and its columns along the rows. */
	orthogonal = grid_subgrid_orthogonal(sub);
	if (orthogonal)
		return !columns;

	/* Succeeded: a parallel subgrid's axes are its parent's. */
	return columns;
}

/* Returns how many tracks of its parent's axis a subgrid takes (0 when it takes none there). */
static int
grid_subgrid_span(
	const struct layout_box *sub,
	int columns)
{
	int own;

	/* Most items take no tracks at all, and their parent's style is not read. */
	if (sub->subgrid_column_span == 0 && sub->subgrid_row_span == 0)
		return 0;

	/* The span of the subgrid's own axis along that one. */
	own = grid_subgrid_own_axis(sub, columns);
	if (own)
		return sub->subgrid_column_span;

	/* Succeeded: its rows lie along that axis. */
	return sub->subgrid_row_span;
}

/* Gives a grid's item the spans of the axes it takes from the grid. */
static void
grid_subgrid_spans(
	struct layout_box *child,
	const struct grid_item *item)
{
	int columns;
	int shared;
	int span;
	int own;

	/* No track is taken until an axis says so. */
	child->subgrid_column_span = 0;
	child->subgrid_row_span = 0;
	child->subgrid_columns = NULL;
	child->subgrid_rows = NULL;

	/* Each axis of the parent gives its span to the subgrid's axis along it. */
	for (columns = 0; columns < 2; columns++) {
		shared = grid_subgrid_axis(child, columns);
		if (!shared)
			continue;
		span = item->row_span;
		if (columns)
			span = item->column_span;
		own = grid_subgrid_own_axis(child, columns);
		if (own)
			child->subgrid_column_span = span;
		else
			child->subgrid_row_span = span;
	}
}

/*
 * Returns the side (CSS_TOP to CSS_LEFT) an axis of a grid of that style
 * starts or ends at: the columns run along its lines, the rows the way its
 * lines follow each other.
 */
static int
grid_axis_side(
	const struct css_style *style,
	int columns,
	int start)
{
	int side;

	/* The side the axis starts at. */
	if (columns && style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		side = CSS_LEFT;
		if (style->direction == CSS_DIRECTION_RTL)
			side = CSS_RIGHT;
	} else if (columns && style->writing_mode == CSS_WRITING_VERTICAL_LR && style->writing_sideways == 1) {
		/* The lines of sideways-lr run from the bottom up. */
		side = CSS_BOTTOM;
		if (style->direction == CSS_DIRECTION_RTL)
			side = CSS_TOP;
	} else if (columns) {
		side = CSS_TOP;
		if (style->direction == CSS_DIRECTION_RTL)
			side = CSS_BOTTOM;
	} else if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		side = CSS_TOP;
	} else if (style->writing_mode == CSS_WRITING_VERTICAL_RL) {
		side = CSS_RIGHT;
	} else {
		side = CSS_LEFT;
	}

	/* The end is the side across (the four go round from the top). */
	if (!start)
		side = (side + 2) % 4;

	/* Succeeded: the side. */
	return side;
}

/*
 * Tells whether a grid item takes its tracks of an axis of the grid it is in
 * (columns 1 the grid's columns) from that grid.
 */
static int
grid_subgrid_axis(
	const struct layout_box *box,
	int columns)
{
	int orthogonal;
	int turns;
	int own;

	/* Only an in-flow grid container. */
	if (box->out_of_flow || box->replaced)
		return 0;
	if (box->style->display != CSS_DISPLAY_GRID && box->style->display != CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* A box with layout or paint containment is an independent formatting context, which is no subgrid. */
	if ((layout_containment(box) & 6U) != 0)
		return 0;

	/* An orthogonal box that is laid out as one piece, or is nested too deep among such subgrids, keeps tracks of its own. */
	orthogonal = grid_subgrid_orthogonal(box);
	if (orthogonal) {
		if (box->atomic)
			return 0;
		turns = grid_subgrid_turns(box);
		if (turns > GRID_ORTHOGONAL_SUBGRIDS)
			return 0;
	}

	/* The subgrid's axis along the grid's one, as declared. */
	own = grid_subgrid_own_axis(box, columns);
	if (own)
		return box->style->column_subgrid != NULL;
	return box->style->row_subgrid != NULL;
}

/*
 * Tells whether a subgrid's axis along an axis of its parent's (columns 1 the
 * parent's columns) runs the other way round to it.
 */
static int
grid_subgrid_flipped(
	const struct layout_box *sub,
	int columns)
{
	const struct css_style *outer;
	int orthogonal;
	int own;
	int own_side;
	int outer_side;

	/* A box in no grid has nothing to run against. */
	if (sub->parent == NULL)
		return 0;
	outer = grid_inner_style(sub->parent);

	/* Across writing modes, the lines are counted backwards when the two axes start at different sides. */
	orthogonal = grid_subgrid_orthogonal(sub);
	if (orthogonal) {
		own = grid_subgrid_own_axis(sub, columns);
		own_side = grid_axis_side(sub->style, own, 1);
		outer_side = grid_axis_side(outer, columns, 1);
		if (own_side != outer_side)
			return 1;
		return 0;
	}

	/* Only the inline axis of a horizontal grid has a direction. */
	if (!columns)
		return 0;
	if (sub->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || outer->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	return sub->style->direction != outer->direction;
}

/* Finds how much margin, border and padding a box has on the start (or end) side of one of its own axes. */
static layout_unit
grid_edge(
	const struct layout_box *box,
	int columns,
	int start)
{
	int side;

	/* The side the axis starts or ends at (a right to left grid's columns start at the right). */
	side = grid_axis_side(box->style, columns, start);
	return box->margin[side] + box->border[side] + box->padding[side];
}

/*
 * Finds the gap a subgrid lays its tracks of an axis with: its own when it
 * gave a length or a percentage, else the one of the grid it is in.  A
 * percentage is of the subgrid's content size along the axis when that is
 * definite, and of nothing while the parent's tracks are still being sized.
 */
static layout_unit
grid_gap_of(
	const struct layout_box *box,
	int columns,
	layout_unit parent_gap,
	layout_unit content,
	int definite)
{
	const struct css_length *gap;

	/* A normal gap is the parent's. */
	gap = columns ? &box->style->column_gap : &box->style->row_gap;
	if (gap->unit != CSS_UNIT_PX && gap->unit != CSS_UNIT_PERCENT)
		return parent_gap;
	return grid_repeat_gap(gap, content, definite);
}

/* Adds an entry to a list (the tracks it covers are held within the axis). */
static int
grid_flat_add(
	struct grid_flat_list *list,
	struct layout_box *box,
	int start,
	int span,
	int row,
	int row_span,
	layout_unit extra,
	layout_unit fixed_size)
{
	struct grid_flat *grown;
	size_t capacity;

	/* A place outside the axis counts for nothing. */
	if (start < 0 || start >= list->tracks)
		return 0;
	if (span < 1)
		span = 1;
	if (start + span > list->tracks)
		span = list->tracks - start;

	/* Room for one more. */
	if (list->count == list->capacity) {
		capacity = list->capacity == 0 ? 16U : list->capacity * 2U;
		grown = realloc(list->entries, capacity * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		list->entries = grown;
		list->capacity = capacity;
	}

	/* The entry. */
	memset(&list->entries[list->count], 0, sizeof(list->entries[list->count]));
	list->entries[list->count].box = box;
	list->entries[list->count].start = start;
	list->entries[list->count].span = span;
	list->entries[list->count].row = row;
	list->entries[list->count].row_span = row_span;
	list->entries[list->count].extra = extra;
	list->entries[list->count].fixed_size = fixed_size;
	list->entries[list->count].fixed_least = fixed_size;
	list->count++;
	return 0;
}

/*
 * Adds what an orthogonal subgrid gives a parent's axis: its items lie across
 * the parent's frame, so each of its tracks along the axis stands in the list
 * for them, sized as the subgrid's own layouts sized it, with the edges and
 * half the gap's difference as for any subgrid.
 */
static int
grid_flat_orthogonal(
	struct grid_flat_list *list,
	struct layout_box *sub,
	int columns,
	int first,
	layout_unit edge_start,
	layout_unit edge_end,
	layout_unit half,
	int flipped)
{
	const layout_unit *most;
	const layout_unit *least;
	layout_unit size;
	layout_unit low;
	layout_unit start_extra;
	layout_unit end_extra;
	size_t entries;
	int count;
	int index;
	int place;
	int own;
	int error;

	/* The subgrid's axis along the list's, and what its layouts sized those tracks to. */
	own = grid_subgrid_own_axis(sub, columns);
	count = own ? sub->subgrid_column_span : sub->subgrid_row_span;
	most = NULL;
	least = NULL;
	if (sub->subgrid_sized != NULL) {
		most = sub->subgrid_sized->most[own];
		least = sub->subgrid_sized->least[own];
	}

	/* Each of its tracks, at its place in the order of the parent's. */
	for (index = 0; index < count; index++) {
		place = index;
		if (flipped)
			place = count - 1 - index;

		/* The edge on the first and last tracks, half the gap's difference on each side between. */
		start_extra = half;
		if (place == 0)
			start_extra = edge_start;
		end_extra = half;
		if (place == count - 1)
			end_extra = edge_end;
		size = start_extra + end_extra;
		if (most != NULL)
			size += most[index];
		low = start_extra + end_extra;
		if (least != NULL)
			low += least[index];

		/* A track between the edges that takes nothing needs no stand-in. */
		if (place != 0 && place != count - 1 && size == 0)
			continue;
		entries = list->count;
		error = grid_flat_add(list, NULL, first + place, 1, 0, 1, 0, size);
		if (error != 0)
			return error;
		if (list->count > entries)
			list->entries[list->count - 1].fixed_least = low;
	}

	/* Succeeded: the tracks stand in the list. */
	return 0;
}

/*
 * Adds the items of a subgrid to a parent's list, at the parent's track
 * numbers (columns says which of the parent's axes the list is of): what the subgrid's edges (margin, border, padding) add goes to
 * the items on its first and last tracks, and half of what its gap differs
 * from the parent's to the items on each interior side.  A track at an edge
 * with no item of the subgrid on it gets a stand-in for the edge alone.
 */
static int
grid_flatten(
	struct grid_flat_list *list,
	struct layout_box *sub,
	int columns,
	int first,
	layout_unit parent_gap,
	layout_unit extra_start,
	layout_unit extra_end,
	layout_unit inherited,
	int flipped)
{
	struct layout_box *child;
	layout_unit edge_start;
	layout_unit edge_end;
	layout_unit gap;
	layout_unit half;
	layout_unit start_extra;
	layout_unit end_extra;
	int count;
	int start;
	int span;
	int touched_start;
	int touched_end;
	int own;
	int nested;
	int orthogonal;
	int error;

	/* The subgrid's tracks, its edges and its gap; the edges and the items are counted in the order of the grid it is laid in. */
	own = grid_subgrid_own_axis(sub, columns);
	count = own ? sub->subgrid_column_span : sub->subgrid_row_span;
	layout_box_model(sub, 0);
	flipped ^= grid_subgrid_flipped(sub, columns);
	edge_start = grid_edge(sub, own, flipped ? 0 : 1) + extra_start;
	edge_end = grid_edge(sub, own, flipped ? 1 : 0) + extra_end;
	gap = grid_gap_of(sub, own, parent_gap, 0, 0);
	half = inherited + (gap - parent_gap) / 2;

	/* An orthogonal subgrid's items lie across the grid's frame: its tracks stand for them. */
	orthogonal = grid_subgrid_orthogonal(sub);
	if (orthogonal) {
		error = grid_flat_orthogonal(list, sub, columns, first, edge_start, edge_end, half, flipped);
		if (error != 0)
			return error;
		return 0;
	}

	/* Each item of the subgrid. */
	touched_start = 0;
	touched_end = 0;
	for (child = sub->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		start = (own ? child->item_column : child->item_row) - 1;
		span = own ? child->item_column_span : child->item_row_span;
		if (start < 0 || start >= count)
			continue;
		if (span < 1)
			span = 1;
		if (start + span > count)
			span = count - start;
		if (flipped)
			start = count - start - span;

		/* What each side adds: the edge on the subgrid's first and last tracks, else half the gap's difference. */
		start_extra = half;
		end_extra = half;
		if (start == 0) {
			start_extra = edge_start;
			touched_start = 1;
		}
		if (start + span == count) {
			end_extra = edge_end;
			touched_end = 1;
		}

		/* A subgrid inside passes its sides on; any other item stands in the list. */
		nested = grid_subgrid_span(child, own);
		if (nested > 0) {
			error = grid_flatten(list, child, own, first + start, gap, start_extra, end_extra, half, flipped);
		} else {
			error = grid_flat_add(list, child, first + start, span, child->item_row - 1,
			    child->item_row_span, start_extra + end_extra, -1);
			if (error == 0) {
				list->entries[list->count - 1].extra_start = start_extra;
				list->entries[list->count - 1].container = sub;
			}
		}
		if (error != 0)
			return error;
	}

	/* An edge no item reaches still takes room. */
	if (count == 1 && !touched_start && !touched_end)
		return grid_flat_add(list, NULL, first, 1, 0, 1, 0, edge_start + edge_end);
	if (!touched_start) {
		error = grid_flat_add(list, NULL, first, 1, 0, 1, 0, edge_start);
		if (error != 0)
			return error;
	}
	if (!touched_end)
		return grid_flat_add(list, NULL, first + count - 1, 1, 0, 1, 0, edge_end);
	return 0;
}

/* Makes the list of an axis' entries: the grid's items, and the items of its subgrids in place of them. */
static int
grid_flat_build(
	struct grid_flat_list *list,
	const struct grid_state *grid,
	int columns,
	layout_unit gap)
{
	const struct grid_item *item;
	size_t index;
	int subgrid;
	int error;

	/* Each item of the grid. */
	list->entries = NULL;
	list->count = 0;
	list->capacity = 0;
	list->baselines = NULL;
	list->tracks = columns ? grid->column_count : grid->row_count;
	for (index = 0; index < grid->item_count; index++) {
		item = &grid->items[index];
		subgrid = grid_subgrid_span(item->box, columns);
		if (columns && subgrid > 0) {
			error = grid_flatten(list, item->box, 1, item->column, gap, 0, 0, 0, 0);
		} else if (!columns && subgrid > 0) {
			error = grid_flatten(list, item->box, 0, item->row, gap, 0, 0, 0, 0);
		} else if (columns) {
			error = grid_flat_add(list, item->box, item->column, item->column_span, item->row, item->row_span, 0, -1);
		} else {
			error = grid_flat_add(list, item->box, item->row, item->row_span, item->column, item->column_span, 0, -1);
		}
		if (error != 0)
			return error;
	}
	return 0;
}

/* Adds a line's names (atoms) to another's, once each and no more than a line keeps. */
static void
grid_names_merge(
	struct css_line_names *line,
	const struct css_line_names *names)
{
	int index;
	int have;

	/* Each name not there yet. */
	for (index = 0; index < names->count; index++) {
		for (have = 0; have < line->count; have++) {
			if (line->names[have] == names->names[index])
				break;
		}
		if (have == line->count && line->count < CSS_LINE_NAMES) {
			line->names[line->count] = names->names[index];
			line->count++;
		}
	}
}

/*
 * Gives a subgrid's axis along an axis of its parent (columns 1 the parent's
 * columns) the names of its lines: the list it declares (laid out over the
 * lines it spans, a repeat(auto-fill) taking what the others leave) and the
 * names of the parent's lines that are the same lines.
 */
static int
grid_subgrid_line_names(
	struct layout_tree *tree,
	struct layout_box *sub,
	int columns,
	const struct layout_box *parent,
	int first)
{
	struct css_style *own;
	const struct css_subgrid_names *declared;
	struct css_line_names outer;
	struct css_name_lines *lines;
	int line;
	int same;
	int count;
	int axis;

	/* The array of the lines it spans plus the last. */
	axis = grid_subgrid_own_axis(sub, columns);
	count = axis ? sub->subgrid_column_span : sub->subgrid_row_span;
	if (count > CSS_TRACKS)
		count = CSS_TRACKS;
	count++;
	lines = wb_arena_zalloc(&tree->arena, sizeof(*lines) + (size_t)count * sizeof(lines->lines[0]));
	if (lines == NULL)
		return ENOMEM;
	lines->count = count;

	/* The declared names over the lines. */
	declared = axis ? sub->style->column_subgrid_names : sub->style->row_subgrid_names;
	css_subgrid_lines(declared, count, lines->lines);

	/* The parent's names of the same lines. */
	for (line = 0; line < count; line++) {
		same = first + line;
		if (grid_subgrid_flipped(sub, columns))
			same = first + count - 1 - line;
		layout_grid_names_line(parent, columns, same, &outer);
		grid_names_merge(&lines->lines[line], &outer);
	}

	own = layout_style_w(tree, sub);
	if (own == NULL)
		return ENOMEM;

	/* Kept for the placement of its items. */
	if (axis)
		own->column_names = lines;
	else
		own->row_names = lines;
	return 0;
}

/* Clips an ancestor area's 1-based line interval to a subgrid axis; returns 0 if it does not overlap. */
static int
grid_subgrid_clamp_area(
	int area_start,
	int area_end,
	int first,
	int span,
	int flipped,
	int *out_start,
	int *out_end)
{
	int sub_start;
	int sub_end;
	int last;

	/* Shifts the parent's 1-based lines into the subgrid's 1-based lines. */
	sub_start = area_start - first;
	sub_end = area_end - first;
	last = span + 1;
	if (sub_end <= 1 || sub_start >= last)
		return 0;

	/* Clamps partially overlapping edges to the subgrid's boundary lines. */
	if (sub_start < 1)
		sub_start = 1;
	if (sub_end > last)
		sub_end = last;

	/* Reverses line numbers and swaps start/end when direction differs from parent. */
	if (flipped) {
		*out_start = last + 1 - sub_end;
		*out_end = last + 1 - sub_start;
	} else {
		*out_start = sub_start;
		*out_end = sub_end;
	}

	/* Succeeded: the clamped interval lies within the subgrid. */
	return 1;
}

/*
 * Builds the inherited area edge list of a subgrid's axis along an axis of
 * its parent (columns 1 the parent's columns) from the parent's areas and the
 * ancestors' edges.
 */
static int
grid_subgrid_outer_areas(
	struct layout_tree *tree,
	struct layout_box *sub,
	int columns,
	const struct layout_box *parent,
	int first)
{
	const struct css_grid_areas *areas;
	const struct css_grid_area_edge *parent_outer;
	struct css_grid_area_edge *edges;
	struct css_style *own;
	struct vm_string *cell;
	struct vm_string *left;
	struct vm_string *above;
	struct vm_string *next;
	int parent_outer_count;
	int span;
	int flipped;
	int explicit_first;
	int pass;
	int count;
	int row;
	int col;
	int end;
	int area_start;
	int area_end;
	int clamped_start;
	int clamped_end;
	int index;
	int overlaps;
	int axis;
	int orthogonal;

	/* Determines the subgrid span, direction flip, and parent area sources for this axis. */
	axis = grid_subgrid_own_axis(sub, columns);
	span = axis ? sub->subgrid_column_span : sub->subgrid_row_span;
	if (span > CSS_TRACKS)
		span = CSS_TRACKS;
	flipped = grid_subgrid_flipped(sub, columns);

	/* Across writing modes an area keeps its parent's line numbers even where the lines are counted backwards, as browsers have it. */
	orthogonal = grid_subgrid_orthogonal(sub);
	if (orthogonal)
		flipped = 0;
	explicit_first = first - (columns ? parent->grid_leading_columns : parent->grid_leading_rows);
	areas = parent->style->areas;
	parent_outer = columns ? parent->style->column_outer_areas : parent->style->row_outer_areas;
	parent_outer_count = columns ? parent->style->column_outer_area_count : parent->style->row_outer_area_count;
	edges = NULL;
	count = 0;

	/* Pass 0 counts overlapping areas; pass 1 populates the arena-allocated edge table. */
	for (pass = 0; pass < 2; pass++) {
		count = 0;

		/* Scans the parent's explicit grid-template-areas once per rectangular area. */
		if (areas != NULL) {
			for (row = 0; row < areas->rows; row++) {
				for (col = 0; col < areas->columns; col++) {
					cell = css_grid_area_at(areas, row, col);
					if (cell == NULL)
						continue;

					/* Only the area's top left cell: one with another name, or none, left of it and above it. */
					left = css_grid_area_at(areas, row, col - 1);
					if (left == cell)
						continue;
					above = css_grid_area_at(areas, row - 1, col);
					if (above == cell)
						continue;

					/* Measures the area's 1-based start and end lines along the requested axis. */
					if (columns) {
						area_start = col + 1;
						end = col + 1;
						next = css_grid_area_at(areas, row, end);
						while (next == cell) {
							end++;
							next = css_grid_area_at(areas, row, end);
						}
						area_end = end + 1;
					} else {
						area_start = row + 1;
						end = row + 1;
						next = css_grid_area_at(areas, end, col);
						while (next == cell) {
							end++;
							next = css_grid_area_at(areas, end, col);
						}
						area_end = end + 1;
					}

					overlaps = grid_subgrid_clamp_area(area_start,
									   area_end,
									   explicit_first,
									   span,
									   flipped,
									   &clamped_start,
									   &clamped_end);
					if (overlaps) {
						if (pass == 1) {
							edges[count].name = cell;
							edges[count].start = clamped_start;
							edges[count].end = clamped_end;
						}
						count++;
					}
				}
			}
		}

		/* Includes area edges inherited from earlier ancestors along this axis. */
		for (index = 0; index < parent_outer_count; index++) {
			overlaps = grid_subgrid_clamp_area(parent_outer[index].start,
							   parent_outer[index].end,
							   first,
							   span,
							   flipped,
							   &clamped_start,
							   &clamped_end);
			if (overlaps) {
				if (pass == 1) {
					edges[count].name = parent_outer[index].name;
					edges[count].start = clamped_start;
					edges[count].end = clamped_end;
				}
				count++;
			}
		}

		/* Allocates exact space after counting on pass 0. */
		if (pass == 0) {
			if (count == 0)
				break;
			edges = wb_arena_alloc(&tree->arena, (size_t)count * sizeof(*edges));
			if (edges == NULL)
				return ENOMEM;
		}
	}

	/* Stores the inherited area table on the subgrid's writable style. */
	own = layout_style_w(tree, sub);
	if (own == NULL)
		return ENOMEM;

	if (axis) {
		own->column_outer_areas = edges;
		own->column_outer_area_count = count;
	} else {
		own->row_outer_areas = edges;
		own->row_outer_area_count = count;
	}

	/* Succeeded: inherited area edges are attached to the subgrid axis. */
	return 0;
}

/*
 * Places the items of a subgrid against the tracks it spans (its explicit
 * grid is those tracks), recording where each went and which of them are
 * subgrids in turn.
 */
static int
grid_subgrid_prepare(
	struct layout_tree *tree,
	struct layout_box *sub,
	const struct layout_box *parent,
	int column_first,
	int row_first)
{
	struct css_style *own;
	struct grid_state grid;
	struct grid_item *item;
	struct layout_box *child;
	size_t index;
	int count;
	int track;
	int columns_shared;
	int rows_shared;
	int orthogonal;
	int error;

	/* An orthogonal subgrid's layouts say what they sized its tracks to, for its parent's. */
	orthogonal = grid_subgrid_orthogonal(sub);
	if (orthogonal && sub->subgrid_sized == NULL) {
		sub->subgrid_sized = wb_arena_zalloc(&tree->arena, sizeof(*sub->subgrid_sized));
		if (sub->subgrid_sized == NULL)
			return ENOMEM;
	}

	/* The tracks and the line names of a subgrid are written into its own copies of the tracks. */
	error = layout_box_own_tracks(tree, sub);
	if (error != 0)
		return error;

	own = layout_style_w(tree, sub);
	if (own == NULL)
		return ENOMEM;

	/* The tracks it spans are its explicit grid: one auto track each. */
	if (sub->subgrid_column_span > 0) {
		count = sub->subgrid_column_span;
		if (count > CSS_TRACKS)
			count = CSS_TRACKS;
		error = layout_box_tracks_room(tree, sub, 1, count);
		if (error != 0)
			return error;
		own->column_count = count;
		memset(&own->column_repeat, 0, sizeof(own->column_repeat));
		for (track = 0; track < count; track++) {
			memset(&sub->own_columns[track], 0, sizeof(sub->own_columns[track]));
			sub->own_columns[track].kind = CSS_TRACK_AUTO;
			sub->own_columns[track].minimum.unit = CSS_UNIT_AUTO;
		}
	}
	if (sub->subgrid_row_span > 0) {
		count = sub->subgrid_row_span;
		if (count > CSS_TRACKS)
			count = CSS_TRACKS;
		error = layout_box_tracks_room(tree, sub, 0, count);
		if (error != 0)
			return error;
		own->row_count = count;
		memset(&own->row_repeat, 0, sizeof(own->row_repeat));
		for (track = 0; track < count; track++) {
			memset(&sub->own_rows[track], 0, sizeof(sub->own_rows[track]));
			sub->own_rows[track].kind = CSS_TRACK_AUTO;
			sub->own_rows[track].minimum.unit = CSS_UNIT_AUTO;
		}
	}

	/* Resets inherited area edge tables before computing them per subgridded axis. */
	own->column_outer_areas = NULL;
	own->column_outer_area_count = 0;
	own->row_outer_areas = NULL;
	own->row_outer_area_count = 0;

	/* Collects inherited area edges from parent and ancestor grids on each shared axis. */
	columns_shared = grid_subgrid_span(sub, 1);
	rows_shared = grid_subgrid_span(sub, 0);
	if (columns_shared > 0) {
		error = grid_subgrid_outer_areas(tree, sub, 1, parent, column_first);
		if (error != 0)
			return error;
	}
	if (rows_shared > 0) {
		error = grid_subgrid_outer_areas(tree, sub, 0, parent, row_first);
		if (error != 0)
			return error;
	}

	/* The line names of the axes it shares: its own list, and the parent's lines it spans. */
	if (columns_shared > 0) {
		error = grid_subgrid_line_names(tree, sub, 1, parent, column_first);
		if (error != 0)
			return error;
	}
	if (rows_shared > 0) {
		error = grid_subgrid_line_names(tree, sub, 0, parent, row_first);
		if (error != 0)
			return error;
	}

	/* The items placed. */
	error = layout_grid_names(tree, sub);
	if (error != 0)
		return error;
	memset(&grid, 0, sizeof(grid));
	error = grid_collect(sub, &grid);
	if (error == 0)
		error = grid_place(&grid, own->grid_auto_flow);
	if (error == 0)
		grid_subgrid_keep(sub, &grid);
	if (error != 0) {
		grid_release(&grid);
		return error;
	}

	/* Where each went, and the subgrids among them. */
	for (index = 0; index < grid.item_count; index++) {
		item = &grid.items[index];
		child = item->box;
		child->item_row = item->row + 1;
		child->item_column = item->column + 1;
		child->item_row_span = item->row_span;
		child->item_column_span = item->column_span;
		grid_subgrid_spans(child, item);
		child->subgrid_sized = NULL;
		if (child->subgrid_column_span > 0 || child->subgrid_row_span > 0) {
			error = grid_subgrid_prepare(tree, child, sub, item->column, item->row);
			if (error != 0)
				break;
		}
	}
	grid_release(&grid);
	return error;
}

/*
 * Gives a subgrid the tracks it spans of its parent's axis (columns 1 the
 * parent's columns), as the tracks of its own axis along it: each track of
 * the parent, less the subgrid's edges at its first and last, with half
 * the gap's difference added on each interior side.
 */
static int
grid_subgrid_preset(
	struct layout_tree *tree,
	struct layout_box *sub,
	int columns,
	const layout_unit *sizes,
	int first,
	int tracks,
	layout_unit gap)
{
	layout_unit *given;
	layout_unit content;
	layout_unit own_gap;
	layout_unit half;
	layout_unit size;
	int count;
	int index;
	int own;

	/* The tracks it spans that the parent has. */
	own = grid_subgrid_own_axis(sub, columns);
	count = own ? sub->subgrid_column_span : sub->subgrid_row_span;
	if (first + count > tracks)
		count = tracks - first;
	if (count < 1)
		return 0;
	given = wb_arena_alloc(&tree->arena, (size_t)count * sizeof(*given));
	if (given == NULL)
		return ENOMEM;

	/* Its content size along the axis: the tracks and gaps it spans, less its edges. */
	layout_box_model(sub, 0);
	content = gap * (layout_unit)(count - 1) - grid_edge(sub, own, 1) - grid_edge(sub, own, 0);
	for (index = 0; index < count; index++)
		content += sizes[first + index];

	/* Each track as the subgrid has it. */
	own_gap = grid_gap_of(sub, own, gap, content, 1);
	half = (gap - own_gap) / 2;
	for (index = 0; index < count; index++) {
		size = sizes[first + (grid_subgrid_flipped(sub, columns) ? count - 1 - index : index)];
		if (index == 0)
			size -= grid_edge(sub, own, 1);
		if (index == count - 1)
			size -= grid_edge(sub, own, 0);
		if (index > 0)
			size += half;
		if (index < count - 1)
			size += half;
		given[index] = size;
	}

	/* Kept for its layout. */
	if (own) {
		sub->subgrid_columns = given;
		sub->subgrid_column_gap = own_gap;
	} else {
		sub->subgrid_rows = given;
		sub->subgrid_row_gap = own_gap;
	}
	return 0;
}

/*
 * Records what a layout of an orthogonal subgrid sized the tracks of one of
 * its own axes (columns 1 its columns) to, where its parent has given it
 * none there yet.
 */
static int
grid_subgrid_record(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct grid_state *grid,
	int columns)
{
	const layout_unit *given;
	const layout_unit *sizes;
	layout_unit *recorded;
	int span;
	int count;
	int track;

	/* Only an orthogonal subgrid in this axis, before its parent's tracks. */
	if (box->subgrid_sized == NULL)
		return 0;
	span = box->subgrid_row_span;
	given = box->subgrid_rows;
	sizes = grid->rows;
	count = grid->row_count;
	if (columns) {
		span = box->subgrid_column_span;
		given = box->subgrid_columns;
		sizes = grid->columns;
		count = grid->column_count;
	}
	if (span == 0 || given != NULL)
		return 0;

	/* As many as it spans, a track the grid does not have taking nothing. */
	recorded = wb_arena_alloc(&tree->arena, (size_t)span * sizeof(*recorded));
	if (recorded == NULL)
		return ENOMEM;
	for (track = 0; track < span; track++) {
		recorded[track] = 0;
		if (track < count)
			recorded[track] = sizes[track];
	}
	box->subgrid_sized->own[columns] = recorded;

	/* Succeeded: the sizes are recorded. */
	return 0;
}

/*
 * Lays out the orthogonal subgrids of a grid's columns, and of the parallel
 * subgrids in it, to learn what their tracks across those columns take.
 * nested says the box is such a parallel subgrid, whose own layout has not
 * yet said which of its items lie across it.
 */
static int
grid_subgrid_measure(
	struct layout_tree *tree,
	struct layout_box *box,
	int nested)
{
	struct layout_box *child;
	int shared;
	int orthogonal;
	int error;

	/* Each item that takes columns from this grid. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		shared = grid_subgrid_span(child, 1);
		if (shared == 0)
			continue;

		/* A parallel one passes them on to its own items. */
		orthogonal = grid_subgrid_orthogonal(child);
		if (!orthogonal) {
			error = grid_subgrid_measure(tree, child, 1);
			if (error != 0)
				return error;
			continue;
		}
		if (nested) {
			child->grid_orthogonal = 1;
			child->grid_room = -1;
		}
		error = grid_subgrid_measure_one(tree, child);
		if (error != 0)
			return error;
	}

	/* Succeeded: each has been measured. */
	return 0;
}

/*
 * Lays an orthogonal subgrid out twice before its parent's columns are sized:
 * with no line broken and with its lines broken wherever they may, keeping
 * what its rows, which lie along those columns, came to each time.
 */
static int
grid_subgrid_measure_one(
	struct layout_tree *tree,
	struct layout_box *sub)
{
	struct css_style *own;
	struct css_length saved_width;
	struct css_length saved_min;
	struct css_length saved_max;
	layout_unit saved_height;
	layout_unit width;
	int saved_definite;
	int error;

	/* The widths it says are not its contribution: it fills the columns it takes. */
	own = layout_style_w(tree, sub);
	if (own == NULL)
		return ENOMEM;
	saved_width = own->width;
	saved_min = own->min_width;
	saved_max = own->max_width;
	own->width.unit = CSS_UNIT_AUTO;
	own->min_width.unit = CSS_UNIT_AUTO;
	own->max_width.unit = CSS_UNIT_NONE;

	/* The room along its lines is its rows', as for any orthogonal item. */
	saved_height = tree->containing_height;
	saved_definite = tree->containing_height_definite;
	tree->containing_height = 0;
	tree->containing_height_definite = 0;
	if (sub->grid_room >= 0) {
		tree->containing_height = sub->grid_room;
		tree->containing_height_definite = 1;
	}
	tree->sizing++;

	/* With no line broken (the width kept from before would leave its tracks unsized). */
	layout_forget_widths(sub);
	error = layout_max_content(tree, sub, &width);
	if (error == 0 && sub->subgrid_sized != NULL)
		sub->subgrid_sized->most[0] = sub->subgrid_sized->own[0];

	/* With every break taken: in no width at all. */
	own = layout_style_w(tree, sub);
	if (own == NULL && error == 0)
		error = ENOMEM;
	if (error == 0) {
		own->width.unit = CSS_UNIT_PX;
		own->width.value = 0.0f;
		error = layout_grid_item(tree, sub, 0);
		if (error == 0 && sub->subgrid_sized != NULL)
			sub->subgrid_sized->least[0] = sub->subgrid_sized->own[0];
	}

	/* Puts everything back. */
	tree->sizing--;
	tree->containing_height = saved_height;
	tree->containing_height_definite = saved_definite;
	own = layout_style_w(tree, sub);
	if (own == NULL)
		return ENOMEM;
	own->width = saved_width;
	own->min_width = saved_min;
	own->max_width = saved_max;
	layout_forget_widths(sub);

	/* Reports a layout's failure. */
	if (error != 0)
		return error;

	/* Succeeded: its rows are measured. */
	return 0;
}

/*
 * Describes one declared track to the track sizing algorithm: its minimum
 * and maximum sizing functions, with a percentage resolved against the
 * definite whole (or taken as auto when the whole is not known yet).
 */
static void
grid_track_spec_of(
	const struct css_track *track,
	layout_unit whole,
	struct grid_track_spec *spec)
{
	/* A track starts as auto and auto. */
	memset(spec, 0, sizeof(*spec));
	spec->minimum = GRID_TRACK_AUTO;
	spec->maximum = GRID_TRACK_AUTO;

	/* The maximum, and the minimum a plain length also has. */
	if (track->kind == CSS_TRACK_LENGTH) {
		if (track->size.unit == CSS_UNIT_PX || (css_length_relative(&track->size) && whole >= 0)) {
			spec->maximum = GRID_TRACK_LENGTH;
			spec->maximum_length = grid_track_length(&track->size, whole, 0);
			spec->minimum = GRID_TRACK_LENGTH;
			spec->minimum_length = spec->maximum_length;
		}
	} else if (track->kind == CSS_TRACK_FR) {
		spec->maximum = GRID_TRACK_FLEX;
		spec->flex = track->fr;
	} else if (track->maximum_rule == CSS_TRACK_MAXIMUM_MIN_CONTENT) {
		/* A plain min-content is minmax(min-content, min-content). */
		spec->maximum = GRID_TRACK_MIN_CONTENT;
		if (track->minimum_rule == CSS_TRACK_MINIMUM_NONE)
			spec->minimum = GRID_TRACK_MIN_CONTENT;
	} else if (track->maximum_rule == CSS_TRACK_MAXIMUM_MAX_CONTENT) {
		/* A plain max-content is minmax(max-content, max-content). */
		spec->maximum = GRID_TRACK_MAX_CONTENT;
		if (track->minimum_rule == CSS_TRACK_MINIMUM_NONE)
			spec->minimum = GRID_TRACK_MAX_CONTENT;
	} else if (track->maximum_rule == CSS_TRACK_MAXIMUM_FIT_CONTENT) {
		/* fit-content(P) with a percentage that is not known yet is max-content. */
		spec->maximum = GRID_TRACK_MAX_CONTENT;
		if (track->size.unit == CSS_UNIT_PX || (css_length_relative(&track->size) && whole >= 0)) {
			spec->maximum = GRID_TRACK_FIT_CONTENT;
			spec->maximum_length = grid_track_length(&track->size, whole, 0);
		}
	}

	/* The minimum a minmax() gave. */
	if (track->minimum_rule == CSS_TRACK_MINIMUM_LENGTH) {
		spec->minimum = GRID_TRACK_AUTO;
		if (track->minimum.unit == CSS_UNIT_PX || (css_length_relative(&track->minimum) && whole >= 0)) {
			spec->minimum = GRID_TRACK_LENGTH;
			spec->minimum_length = grid_track_length(&track->minimum, whole, 0);
		}
	} else if (track->minimum_rule == CSS_TRACK_MINIMUM_AUTO) {
		spec->minimum = GRID_TRACK_AUTO;
	} else if (track->minimum_rule == CSS_TRACK_MINIMUM_MIN_CONTENT) {
		spec->minimum = GRID_TRACK_MIN_CONTENT;
	} else if (track->minimum_rule == CSS_TRACK_MINIMUM_MAX_CONTENT) {
		spec->minimum = GRID_TRACK_MAX_CONTENT;
	}
}

/* Resolves a length or percentage bound of an item (a percentage of the definite whole), held at zero; -1 when it cannot be resolved. */
static layout_unit
grid_item_bound(
	const struct css_length *length,
	layout_unit whole)
{
	layout_unit bound;

	/* A length, or a percentage of the whole when that is known. */
	if (length->unit == CSS_UNIT_PX)
		bound = layout_from_px(length->value) + layout_from_px(length->offset);
	else if (css_length_relative(length) && whole >= 0)
		bound = layout_length_percent(whole, length);
	else
		return -1;

	/* A calculation that comes out negative is held at zero. */
	if (bound < 0)
		bound = 0;
	return bound;
}

/*
 * Finds a minimum or a maximum width of an item as the width its box-sizing names, or -1 for none: a length, a percentage
 * of its area (-1: not known yet), or a width of its content that a keyword stands for.  The item's box model is left
 * resolved against the area.
 */
static int
grid_width_limit(
	struct layout_tree *tree,
	struct layout_box *item,
	const struct css_length *limit,
	layout_unit area,
	layout_unit *bound)
{
	layout_unit most;
	layout_unit least;
	layout_unit frame;
	layout_unit room;
	int keyword;
	int error;

	/* No keyword, or a picture, whose size its own layout limits. */
	*bound = grid_item_bound(limit, area);
	keyword = layout_length_keyword(limit);
	if (!keyword || item->replaced || item->grid_orthogonal || item->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* The widths of the content. */
	layout_box_model(item, area < 0 ? 0 : area);
	error = layout_content_widths(tree, item, &most, &least);
	if (error != 0)
		return error;
	layout_box_model(item, area < 0 ? 0 : area);
	frame = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];

	/* The one the keyword stands for: fit-content is the room in the area, within the two. */
	*bound = limit->unit == CSS_UNIT_MIN_CONTENT ? least : most;
	if (limit->unit == CSS_UNIT_FIT_CONTENT && area >= 0) {
		room = grid_clamp_unit((int64_t)area - item->margin[CSS_LEFT] - item->margin[CSS_RIGHT] - frame);
		if (*bound > room)
			*bound = room;
		if (*bound < least)
			*bound = least;
	}

	/* A border box holds the frame too. */
	if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
		*bound = grid_clamp_unit((int64_t)*bound + frame);

	/* Succeeded: the limit is known. */
	return 0;
}

/*
 * Measures what an item contributes to a column: its margin box's width
 * when its content is sized at its min-content or max-content width (or its
 * own width, when that is a length), held within its minimum and maximum
 * widths.  The minimum contribution of an item whose preferred width is
 * auto is its minimum width, or its automatic minimum.
 */
static int
grid_column_item_contribution(
	struct layout_tree *tree,
	const struct layout_box *grid_box,
	int row_count,
	const struct grid_item *grid_item,
	int kind,
	int automatic,
	layout_unit *fixed,
	layout_unit *outer)
{
	struct css_style *own;
	struct layout_box *item;
	layout_unit content;
	layout_unit frame;
	layout_unit margins;
	layout_unit bound;
	layout_unit ratio_width;
	layout_unit basis;
	layout_unit limit_area;
	layout_unit rows;
	struct css_length saved_height;
	int definite;
	int error;
	int item_rows;
	int grows;
	int basis_definite;
	int keyword;

	/* A percentage maximum depends on the area the contribution decides, so it counts as none; a percentage minimum counts as one of zero. */
	item = grid_item->box;
	*fixed = -1;
	basis = -1;
	item_rows = item->parent == grid_box ? row_count : 0;
	grows = (item->style->height.unit == CSS_UNIT_AUTO || (css_length_relative(&item->style->height) && item->style->height.value >= 100.0f)) &&
	    !grid_fixed_rows_height(item->parent, grid_item, grid_fixed_row_gap(tree, item->parent), &rows);

	/* The frame and margins around the content. */
	layout_box_model(item, 0);
	frame = grid_clamp_unit((int64_t)item->border[CSS_LEFT] + item->padding[CSS_LEFT] +
	    item->padding[CSS_RIGHT] + item->border[CSS_RIGHT]);
	margins = grid_clamp_unit((int64_t)item->margin[CSS_LEFT] + item->margin[CSS_RIGHT]);

	/* A picture with a limit of its own size is as wide as it is by itself, whatever its rows are. */
	if (item->replaced && !layout_replaced_fills(item) && !css_length_relative(&item->style->width) && !css_length_relative(&item->style->max_width) &&
	    (layout_length_keyword(&item->style->min_width) || layout_length_keyword(&item->style->max_width) ||
	    layout_length_keyword(&item->style->min_height) || layout_length_keyword(&item->style->max_height))) {
		layout_replaced_size(item, LAYOUT_MEASURE_ROOM, LAYOUT_MEASURE_ROOM, 0, 0);
		*outer = grid_clamp_unit((int64_t)item->width + frame + margins);
		return 0;
	}

	/* A width the fixed rows and the ratio give (floored by min-content when automatic minimum applies). */
	if (kind != GRID_CONTRIBUTION_MINIMUM &&
	    grid_ratio_width(tree, item->parent, item_rows, grid_item, grid_fixed_row_gap(tree, item->parent), &ratio_width)) {
		error = grid_ratio_floor(tree, item, grows, frame, margins, &ratio_width);
		if (error != 0)
			return error;
		*outer = ratio_width;
		return 0;
	}

	/* A replaced item with a percentage width or maximum width is compressible: its minimum contribution is nothing. */
	if (kind == GRID_CONTRIBUTION_MINIMUM && item->replaced && item->style->min_width.unit == CSS_UNIT_AUTO &&
	    (css_length_relative(&item->style->width) || css_length_relative(&item->style->max_width))) {
		*outer = grid_clamp_unit((int64_t)frame + margins);
		return 0;
	}

	/* The preferred width, when it is a length. */
	definite = item->style->width.unit == CSS_UNIT_PX;

	/* One that is the widest or the narrowest width of the content is that in every contribution. */
	keyword = 0;
	if (!item->replaced && !item->grid_orthogonal && item->physical_style == NULL && item->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		if (item->style->width.unit == CSS_UNIT_MAX_CONTENT) {
			kind = GRID_CONTRIBUTION_MAX_CONTENT;
			keyword = 1;
		} else if (item->style->width.unit == CSS_UNIT_MIN_CONTENT) {
			kind = GRID_CONTRIBUTION_MIN_CONTENT;
			keyword = 1;
		}
	}

	/* The minimum contribution of an item with an auto width is its minimum width, when that is a length. */
	if (kind == GRID_CONTRIBUTION_MINIMUM && !definite && !keyword) {
		bound = grid_item_bound(&item->style->min_width, 0);
		if (bound >= 0) {
			if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
				bound -= frame;
			if (bound < 0)
				bound = 0;
			*outer = grid_clamp_unit((int64_t)bound + frame + margins);
			return 0;
		}

		/* An intrinsic minimum width is the content's width of that kind. */
		if (item->style->min_width.unit == CSS_UNIT_MIN_CONTENT) {
			kind = GRID_CONTRIBUTION_MIN_CONTENT;
		} else if (item->style->min_width.unit == CSS_UNIT_MAX_CONTENT || item->style->min_width.unit == CSS_UNIT_FIT_CONTENT) {
			kind = GRID_CONTRIBUTION_MAX_CONTENT;
		} else if (!automatic || item->style->min_width.unit != CSS_UNIT_AUTO || layout_item_scrolls(item, 1)) {
			/* No automatic minimum: a scroll container keeps its frame and margins, and an item without an auto minimum contributes 0. */
			*outer = layout_item_scrolls(item, 1) ? grid_clamp_unit((int64_t)frame + margins) : 0;
			return 0;
		} else {
			/* The automatic minimum is the content's min-content width, or the width the ratio gives. */
			*fixed = grid_clamp_unit((int64_t)frame + margins);
			if (grid_ratio_width(tree, item->parent, item_rows, grid_item, grid_fixed_row_gap(tree, item->parent), &ratio_width)) {
				error = grid_ratio_floor(tree, item, grows, frame, margins, &ratio_width);
				if (error != 0)
					return error;
				*outer = ratio_width;
				return 0;
			}
			kind = GRID_CONTRIBUTION_MIN_CONTENT;
		}
	}

	own = layout_style_w(tree, item);
	if (own == NULL)
		return ENOMEM;

	/*
	 * A percentage height resolves against the fixed rows (or a single
	 * stretched definite row) the item spans, which are known before the
	 * columns are.  Other rows are no basis yet, nor is the height around
	 * the grid.
	 */
	saved_height = own->height;
	basis_definite = tree->containing_height_definite;
	if (css_length_relative(&own->height) &&
	    (grid_fixed_rows_height(item->parent, grid_item, grid_fixed_row_gap(tree, item->parent), &rows) ||
	    grid_single_row_height(tree, item->parent, item_rows, grid_item, &rows))) {
		own->height.value = layout_to_px(layout_length_percent(rows, &own->height));
		own->height.offset = 0;
		own->height.unit = CSS_UNIT_PX;
	} else if (css_length_relative(&own->height) && !item->replaced &&
	    (item->parent->style->height.unit != CSS_UNIT_PX || grid_item->row != 0 || grid_item->row_span < item_rows)) {
		tree->containing_height_definite = 0;
	}

	/* An item that stretches to rows the first pass sized (or a subgrid was given) has their height, which its percentages resolve against. */
	if (own->height.unit == CSS_UNIT_AUTO && item->parent != NULL &&
	    (item->parent->grid_row_hint != NULL || item->parent->subgrid_rows != NULL) &&
	    own->margin[CSS_TOP].unit != CSS_UNIT_AUTO && own->margin[CSS_BOTTOM].unit != CSS_UNIT_AUTO &&
	    (grid_given_rows_height(item->parent, grid_item, grid_fixed_row_gap(tree, item->parent), &rows) ||
	    grid_hint_rows_height(item->parent, grid_item, grid_fixed_row_gap(tree, item->parent), &rows))) {
		int align;

		align = grid_in_flow_align(own->align_self);
		if (align == CSS_ALIGN_AUTO)
			align = item->parent->style->align_items;
		if (align == CSS_ALIGN_NORMAL)
			align = grid_normal_starts(item, item->parent, 0, 1) ? CSS_ALIGN_START : CSS_ALIGN_STRETCH;
		if (align == CSS_ALIGN_STRETCH) {
			rows = grid_area_content(item, rows, grid_clamp_unit((int64_t)item->border[CSS_TOP] +
			    item->padding[CSS_TOP] + item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM]));
			if (rows < 0)
				rows = 0;
			own->height.value = layout_to_px(rows);
			own->height.offset = 0;
			own->height.unit = CSS_UNIT_PX;
			item->table_wrapper_height = own->display == CSS_DISPLAY_TABLE ||
			    own->display == CSS_DISPLAY_INLINE_TABLE;
		}
	}

	/* The content's width. */
	error = 0;
	if (definite) {
		content = layout_from_px(own->width.value);
		if (own->box_sizing == CSS_BOX_SIZING_BORDER)
			content -= frame;
	} else if (kind != GRID_CONTRIBUTION_MAX_CONTENT && layout_replaced_compressible(item) &&
	    (css_length_relative(&own->width) || css_length_relative(&own->max_width))) {
		/* A percentage width (or maximum) of a picture counts as zero in its narrowest width. */
		content = 0;
		layout_box_model(item, 0);
	} else if (kind == GRID_CONTRIBUTION_MAX_CONTENT || item->replaced) {
		/* A picture or a form control is as wide at the least as it naturally is. */
		error = layout_max_content_unlimited(tree, item, &content);
		if (error == 0)
			layout_box_model(item, 0);
	} else {
		error = layout_min_content(tree, item, &content);
		if (error == 0)
			layout_box_model(item, 0);
	}
	item->table_wrapper_height = 0;
	own->height = saved_height;
	tree->containing_height_definite = basis_definite;
	if (error != 0)
		return error;

	/* A maximum height limits an auto width through the ratio, before the item's own limits. */
	if (!definite) {
		error = grid_ratio_limit(tree, item, &content);
		if (error != 0)
			return error;
	}

	/* Held within the maximum and minimum widths; fit-content has no room for the narrowest one. */
	limit_area = basis;
	if (own->max_width.unit == CSS_UNIT_FIT_CONTENT && kind != GRID_CONTRIBUTION_MAX_CONTENT)
		limit_area = 0;
	error = grid_width_limit(tree, item, &own->max_width, limit_area, &bound);
	if (error != 0)
		return error;
	if (bound >= 0) {
		if (own->box_sizing == CSS_BOX_SIZING_BORDER)
			bound -= frame;
		if (content > bound)
			content = bound;
	}
	bound = grid_item_bound(&own->min_width, 0);
	if (bound < 0) {
		/* A minimum of fit-content is the narrowest width in no room, and the widest without a limit. */
		error = grid_width_limit(tree, item, &own->min_width, kind == GRID_CONTRIBUTION_MAX_CONTENT ? -1 : 0, &bound);
		if (error != 0)
			return error;
	}
	if (bound >= 0) {
		if (own->box_sizing == CSS_BOX_SIZING_BORDER)
			bound -= frame;
		if (content < bound)
			content = bound;
	}
	if (content < 0)
		content = 0;

	/* Succeeded: the margin box. */
	*outer = grid_clamp_unit((int64_t)content + frame + margins);
	return 0;
}

/*
 * Limits an item's content width to what its maximum height, a length, is
 * through its ratio, when both its sizes are automatic; its automatic
 * minimum keeps the narrowest width of the content.  The box model of the
 * item is resolved, before and after.
 */
static int
grid_ratio_limit(
	struct layout_tree *tree,
	struct layout_box *item,
	layout_unit *content)
{
	const struct css_style *style;
	layout_unit frame_x;
	layout_unit frame_y;
	layout_unit bound;
	layout_unit least;
	int error;

	/* Only a horizontal box with a ratio of its own. */
	style = item->style;
	if (item->replaced || style->aspect_ratio <= 0.0f || style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
	    style->width.unit != CSS_UNIT_AUTO || style->height.unit != CSS_UNIT_AUTO || style->max_height.unit != CSS_UNIT_PX)
		return 0;

	/* The maximum height of the content, through the ratio. */
	frame_x = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];
	frame_y = item->border[CSS_TOP] + item->padding[CSS_TOP] + item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM];
	bound = grid_item_bound(&style->max_height, -1);
	if (style->box_sizing == CSS_BOX_SIZING_BORDER)
		bound = bound > frame_y ? bound - frame_y : 0;
	bound = grid_transfer_ratio_width(item, style->box_sizing, bound, frame_x, frame_y);
	if (*content <= bound)
		return 0;

	/* No narrower than its content can be. */
	if (layout_ratio_floors(item)) {
		error = layout_min_content(tree, item, &least);
		if (error != 0)
			return error;
		layout_box_model(item, 0);
		if (bound < least)
			bound = least;
	}
	if (*content > bound)
		*content = bound;

	/* Succeeded: within the limit. */
	return 0;
}

/*
 * Holds the outer width a ratio gives an item at its content's least width,
 * which its own maximum limits, while the automatic minimum applies.  A row
 * that grows with its content (grows) is as high as the ratio makes the
 * content's whole width, so an item stretched to it has that width.
 */
static int
grid_ratio_floor(
	struct layout_tree *tree,
	struct layout_box *item,
	int grows,
	layout_unit frame,
	layout_unit margins,
	layout_unit *width)
{
	layout_unit bound;
	layout_unit least;
	int error;

	/* Only a box with content that shows its overflow has the minimum. */
	if (item->replaced || item->first_child == NULL)
		return 0;
	if (grows) {
		if ((item->style->overflow_x != CSS_OVERFLOW_VISIBLE && item->style->overflow_x != CSS_OVERFLOW_CLIP) ||
		    (item->style->overflow_y != CSS_OVERFLOW_VISIBLE && item->style->overflow_y != CSS_OVERFLOW_CLIP))
			return 0;
		error = layout_max_content_unlimited(tree, item, &least);
	} else {
		if (!layout_ratio_floors(item))
			return 0;
		error = layout_min_content(tree, item, &least);
	}
	if (error != 0)
		return error;

	/* Its border box, no wider than the maximum height makes it through the ratio, nor than the maximum. */
	layout_box_model(item, 0);
	error = grid_ratio_limit(tree, item, &least);
	if (error != 0)
		return error;
	least += frame;
	bound = grid_item_bound(&item->style->max_width, 0);
	if (bound >= 0 && item->style->box_sizing != CSS_BOX_SIZING_BORDER)
		bound += frame;
	if (bound >= 0 && least > bound)
		least = bound;
	if (*width < least + margins)
		*width = least + margins;

	/* Succeeded. */
	return 0;
}

/* What the callback of the column sizing needs to answer for an entry. */
struct grid_column_context {
	struct layout_tree *tree;
	const struct layout_box *box;
	int row_count;
	const struct grid_flat *flat;
	layout_unit whole;
	int error;
};

/* Answers the track sizing for a column entry (a failure is kept in the context and answered as nothing). */
static layout_unit
grid_column_answer(
	void *context,
	size_t index,
	int kind,
	int automatic,
	layout_unit *fixed)
{
	struct grid_column_context *state;
	const struct grid_flat *entry;
	struct grid_item stand_in;
	layout_unit outer;
	int error;

	/* A stand-in for a subgrid's edge has its size, nothing when a negative margin or gap takes more. */
	state = context;
	entry = &state->flat[index];
	*fixed = -1;
	if (entry->fixed_size >= 0) {
		if (kind == GRID_CONTRIBUTION_MAX_CONTENT)
			return entry->fixed_size;
		if (entry->fixed_least < 0)
			return 0;
		return entry->fixed_least;
	}
	if (entry->box == NULL)
		return 0;

	/* The box's contribution. */
	outer = 0;
	if (state->error != 0)
		return 0;
	memset(&stand_in, 0, sizeof(stand_in));
	stand_in.box = entry->box;
	stand_in.column = entry->start;
	stand_in.column_span = entry->span;
	stand_in.row = entry->row < 0 ? 0 : entry->row;
	stand_in.row_span = entry->row_span < 1 ? 1 : entry->row_span;
	error = grid_column_item_contribution(state->tree, state->box, state->row_count, &stand_in, kind, automatic, fixed, &outer);
	if (error != 0) {
		state->error = error;
		return 0;
	}

	/* What the subgrid's edges and gap add, and the shared baseline. */
	outer += entry->extra;
	if (kind != GRID_CONTRIBUTION_MINIMUM || *fixed >= 0 || entry->box->style->width.unit == CSS_UNIT_PX) {
		outer += entry->shim;
		if (*fixed >= 0)
			*fixed += entry->shim;
	}
	if (outer < 0)
		outer = 0;
	if (*fixed >= 0 && entry->extra > 0)
		*fixed += entry->extra;
	return outer;
}

/*
 * Sizes the columns with the track sizing algorithm: the declared tracks
 * and the items' column contributions go in, and the widths come out.  A
 * container being measured is sized under a min-content or max-content
 * constraint, otherwise at its width.
 */
static int
grid_size_columns(
	struct layout_tree *tree,
	struct layout_box *box,
	struct grid_state *grid,
	layout_unit gap)
{
	struct grid_column_context context;
	struct grid_track_input input;
	struct grid_track_spec *tracks;
	struct grid_track_item *items;
	struct grid_flat_list list;
	layout_unit whole;
	size_t index;
	int constraint;
	int column;
	int error;

	/* The row of widths. */
	grid->columns = calloc((size_t)grid->column_count + 1U, sizeof(*grid->columns));
	if (grid->columns == NULL)
		return ENOMEM;

	/* A subgrid has the tracks its parent gave it. */
	if (box->subgrid_columns != NULL) {
		for (column = 0; column < grid->column_count && column < box->subgrid_column_span; column++)
			grid->columns[column] = box->subgrid_columns[column];
		return 0;
	}

	/* An empty implicit grid has no track for its auto-column size to occupy. */
	if (grid->column_count == 0 || (grid->item_count == 0 && box->style->column_count == 0))
		return 0;

	/* The constraint: the box's width, or the content's size while the tree measures it. */
	constraint = GRID_TRACK_DEFINITE;
	whole = box->width;
	if (tree->measuring != 0 && box->width <= 0) {
		constraint = GRID_TRACK_MIN_CONSTRAINT;
		whole = -1;
	} else if (tree->measuring != 0 && box->width >= ((layout_unit)1 << 23)) {
		constraint = GRID_TRACK_MAX_CONSTRAINT;
		whole = -1;
	}

	/* The orthogonal subgrids say what their tracks across these columns take. */
	error = grid_subgrid_measure(tree, box, 0);
	if (error != 0)
		return error;

	/* The tracks and the items in the form the algorithm takes. */
	error = grid_flat_build(&list, grid, 1, gap);

	/* Items that share a baseline across a column take the room that adds. */
	for (index = 0; error == 0 && index < list.count; index++)
		error = grid_measure_baseline(tree, box, grid, &list.entries[index]);
	if (error == 0)
		error = grid_flat_baselines(&list, box, 1);
	grid->column_baselines = list.baselines != NULL;
	tracks = calloc((size_t)grid->column_count, sizeof(*tracks));
	items = calloc(list.count + 1U, sizeof(*items));
	if (error != 0 || tracks == NULL || items == NULL) {
		free(list.entries);
		free(list.baselines);
		free(tracks);
		free(items);
		return error != 0 ? error : ENOMEM;
	}
	for (column = 0; column < grid->column_count; column++) {
		grid_track_spec_of(grid_column_track(box->style, column), whole, &tracks[column]);
		if (grid->column_collapsed != NULL && grid->column_collapsed[column])
			tracks[column].collapsed = 1;
	}
	for (index = 0; index < list.count; index++) {
		items[index].start = list.entries[index].start;
		items[index].span = list.entries[index].span;
	}

	/* The sizing. */
	memset(&context, 0, sizeof(context));
	context.tree = tree;
	context.box = box;
	context.row_count = grid->row_count;
	context.flat = list.entries;
	context.whole = whole;
	memset(&input, 0, sizeof(input));
	input.tracks = tracks;
	input.count = grid->column_count;
	input.items = items;
	input.item_count = list.count;
	input.gap = gap;
	input.constraint = constraint;
	input.available = whole;
	input.container_minimum = -1;
	input.container_maximum = -1;
	input.stretch_auto = grid_content_stretches(box->style->justify_content);
	input.contribution = grid_column_answer;
	input.context = &context;
	error = grid_track_size(&input, grid->columns);
	free(list.entries);
	free(list.baselines);
	free(tracks);
	free(items);
	if (error != 0)
		return error;

	/* A failure while measuring an item. */
	return context.error;
}

/*
 * The row gap the rows are sized with: a percentage is of the definite
 * content height held between the limits, and an indefinite height leaves
 * the pixels a calculation adds.
 */
static layout_unit
grid_fixed_row_gap(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	layout_unit content;

	/* A subgrid in rows lays them with the gap it was given. */
	if (box->subgrid_rows != NULL)
		return box->subgrid_row_gap;

	/* An indefinite height. */
	if (box->style->height.unit != CSS_UNIT_PX)
		return grid_repeat_gap(&box->style->row_gap, 0, 0);

	/* A pixel height, without the frame of a border box. */
	content = layout_from_px(box->style->height.value);
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		content -= box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	return grid_repeat_gap(&box->style->row_gap, grid_held_height(tree, box, content), 1);
}

/*
 * Finds the width an item with an aspect-ratio and an auto width
 * contributes when its height is a length, or a percentage of rows that
 * all have fixed sizes: the height through the ratio, with the margins,
 * borders and paddings.
 */
static int
grid_ratio_width(
	const struct layout_tree *tree,
	const struct layout_box *box,
	int row_count,
	const struct grid_item *item,
	layout_unit gap,
	layout_unit *width)
{
	struct layout_box *child;
	layout_unit rows;
	layout_unit height;
	layout_unit frame_x;
	layout_unit limit;
	layout_unit frame_y;
	float ratio;

	/* An auto width and a ratio: the style's for a box that is not replaced, the picture's for one that is. */
	child = item->box;
	rows = -1;
	ratio = child->style->aspect_ratio;
	if (child->replaced) {
		if (child->style->aspect_ratio > 0.0f || !layout_replaced_ratio(child, &ratio))
			return 0;
	}
	if (child->style->width.unit != CSS_UNIT_AUTO || ratio <= 0.0f)
		return 0;

	/* The height: a length, or a percentage of the fixed rows (or a single stretched definite row) the item spans. */
	if (child->style->height.unit == CSS_UNIT_PX) {
		height = layout_from_px(child->style->height.value);
	} else if (css_length_relative(&child->style->height)) {
		if (!grid_fixed_rows_height(box, item, gap, &rows) &&
		    !grid_single_row_height(tree, box, row_count, item, &rows))
			return 0;
		height = layout_length_percent(rows, &child->style->height);
	} else if (child->style->height.unit == CSS_UNIT_AUTO && child->style->margin[CSS_TOP].unit != CSS_UNIT_AUTO &&
	    child->style->margin[CSS_BOTTOM].unit != CSS_UNIT_AUTO) {
		int align;

		/* An item stretched in fixed rows is as tall as they are (less its margins); a normal alignment stretches a box that is not replaced. */
		align = child->style->align_self;
		if (align == CSS_ALIGN_AUTO)
			align = box->style->align_items;
		if (align == CSS_ALIGN_NORMAL && !child->replaced)
			align = CSS_ALIGN_STRETCH;
		if (align != CSS_ALIGN_STRETCH)
			return 0;
		if (!grid_fixed_rows_height(box, item, gap, &rows) &&
		    !grid_single_row_height(tree, box, row_count, item, &rows))
			return 0;
		layout_box_model(child, 0);
		height = grid_clamp_unit((int64_t)rows - child->margin[CSS_TOP] - child->margin[CSS_BOTTOM]);
		if (child->style->box_sizing != CSS_BOX_SIZING_BORDER)
			height = grid_clamp_unit((int64_t)height - child->border[CSS_TOP] - child->padding[CSS_TOP] -
			    child->padding[CSS_BOTTOM] - child->border[CSS_BOTTOM]);
		if (height < 0)
			height = 0;
	} else {
		return 0;
	}

	/* Through the ratio (which relates the border boxes under border-box). */
	layout_box_model(child, 0);
	frame_x = child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->padding[CSS_RIGHT] + child->border[CSS_RIGHT];
	frame_y = child->border[CSS_TOP] + child->padding[CSS_TOP] + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];

	/* The height keeps within its limits first (a percentage is of the rows), and the width within its own after. */
	limit = grid_item_bound(&child->style->max_height, rows);
	if (limit >= 0 && height > limit)
		height = limit;
	limit = grid_item_bound(&child->style->min_height, rows);
	if (limit >= 0 && height < limit)
		height = limit;
	if (child->style->box_sizing == CSS_BOX_SIZING_BORDER && !child->style->aspect_auto) {
		*width = (layout_unit)((float)height * ratio);
	} else if (child->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		height -= frame_y;
		if (height < 0)
			height = 0;
		*width = (layout_unit)((float)height * ratio) + frame_x;
	} else {
		*width = (layout_unit)((float)height * ratio) + frame_x;
	}
	if (child->style->max_width.unit == CSS_UNIT_PX &&
	    *width > layout_from_px(child->style->max_width.value) + (child->style->box_sizing == CSS_BOX_SIZING_BORDER ? 0 : frame_x))
		*width = layout_from_px(child->style->max_width.value) + (child->style->box_sizing == CSS_BOX_SIZING_BORDER ? 0 : frame_x);
	if (child->style->min_width.unit == CSS_UNIT_PX &&
	    *width < layout_from_px(child->style->min_width.value) + (child->style->box_sizing == CSS_BOX_SIZING_BORDER ? 0 : frame_x))
		*width = layout_from_px(child->style->min_width.value) + (child->style->box_sizing == CSS_BOX_SIZING_BORDER ? 0 : frame_x);
	*width = grid_clamp_unit((int64_t)*width + child->margin[CSS_LEFT] + child->margin[CSS_RIGHT]);

	/* Succeeded: the width is known. */
	return 1;
}

/*
 * Tells whether a maximum a ratio transfers to an item's width keeps the content's width: a vertical item whose
 * automatic minimum applies, and whose own maximum width is a length, a percentage or none.
 */
static int
grid_ratio_width_floored(
	const struct layout_box *item)
{
	const struct css_style *style;
	int relative;

	/* Only an item of a vertical writing mode (or one turned to be seen as such); a horizontal one takes the transferred maximum as it is. */
	style = item->style;
	if ((item->physical_style != NULL && !item->turned) || style->writing_mode == CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* Only the automatic minimum of a box that shows its overflow. */
	if (style->min_width.unit != CSS_UNIT_AUTO)
		return 0;
	if (style->overflow_x != CSS_OVERFLOW_VISIBLE || style->overflow_y != CSS_OVERFLOW_VISIBLE)
		return 0;

	/* A keyword maximum width is left to itself. */
	relative = css_length_relative(&style->max_width);
	if (style->max_width.unit != CSS_UNIT_NONE && style->max_width.unit != CSS_UNIT_PX && !relative)
		return 0;

	/* Succeeded: the content's width holds. */
	return 1;
}

/*
 * Raises a content width that the ratio made of a height limit to the item's narrowest content width, measured without its
 * ratio, which would give the width from the height, and without a width the caller has written.  The style and the box's
 * size, margins and padding are left as they were.  A percentage padding counts as nothing in both widths, so what the box
 * takes for it comes out of them (the limit of a border box, which box_sizing names, is without it already).
 */
static int
grid_ratio_content_floor(
	struct layout_tree *tree,
	struct layout_box *item,
	struct css_style *own,
	int box_sizing,
	layout_unit *limit)
{
	struct css_length given;
	layout_unit width;
	layout_unit taken;
	layout_unit margin[4];
	layout_unit padding[4];
	layout_unit kept_width;
	layout_unit kept_height;
	layout_unit bare;
	float ratio;
	int side;
	int error;

	/* What the measurement writes: the sizes of the style, and of the box itself (percentages of an edge resolve in no room). */
	given = own->width;
	ratio = own->aspect_ratio;
	kept_width = item->width;
	kept_height = item->height;
	memcpy(margin, item->margin, sizeof(margin));
	memcpy(padding, item->padding, sizeof(padding));
	own->width.unit = CSS_UNIT_AUTO;
	own->aspect_ratio = 0.0f;

	/* Measures the content, and puts everything back whatever it reports. */
	error = layout_min_content(tree, item, &width);
	own->width = given;
	own->aspect_ratio = ratio;
	item->width = kept_width;
	item->height = kept_height;
	memcpy(item->margin, margin, sizeof(margin));
	memcpy(item->padding, padding, sizeof(padding));

	/* Reports a measurement that failed. */
	if (error != 0)
		return error;

	/*
	 * The percentage padding along the width comes out of the content's share.  The pixels a calc() adds to it, which the
	 * measurement counted, stay.
	 */
	taken = 0;
	for (side = 0; side < 4; side++) {
		if ((side != CSS_LEFT && side != CSS_RIGHT) || own->padding[side].unit != CSS_UNIT_PERCENT)
			continue;
		bare = layout_length_percent(0, &own->padding[side]);
		if (bare < 0)
			bare = 0;
		taken += padding[side] - bare;
	}
	if (box_sizing != CSS_BOX_SIZING_BORDER || own->aspect_auto)
		*limit -= taken;
	if (*limit < width - taken)
		*limit = width - taken;
	if (*limit < 0)
		*limit = 0;

	/* Succeeded: the limit is no narrower than the content. */
	return 0;
}

/*
 * Gives the content height a style's ratio makes of a width, which is measured in the box the style's box-sizing names; the
 * frame is the item's padding and border down its height.
 */
static layout_unit
grid_ratio_sized_height(
	const struct css_style *own,
	layout_unit sized_width,
	layout_unit frame)
{
	layout_unit height;

	/* The ratio relates the box the width is in. */
	height = (layout_unit)((float)sized_width / own->aspect_ratio);
	if (own->box_sizing == CSS_BOX_SIZING_BORDER)
		height -= frame;

	/* Succeeded: the content box's height. */
	return height;
}

/*
 * Lays an item out as a block in its area's width. An auto-width item
 * stretches by default; non-stretch self-alignment uses its max-content
 * width capped by the area. Its style is put back afterwards.
 */
static int
grid_lay_item(
	struct layout_tree *tree,
	struct layout_box *item,
	layout_unit width,
	int justify)
{
	struct css_style *own;
	struct grid_sizes saved;
	layout_unit content;
	layout_unit intrinsic;
	layout_unit minimum;
	layout_unit remaining;
	layout_unit frame;
	layout_unit frame_y;
	layout_unit sizing;
	layout_unit sizing_y;
	layout_unit limit_h;
	layout_unit transferred_max;
	layout_unit transferred_min;
	layout_unit ratio_height;
	layout_unit most_width;
	layout_unit least_width;
	int floored;
	struct css_length saved_height;
	int left_auto;
	int right_auto;
	int side;
	int error;
	const struct img_bitmap *picture;

	/* An item with a width of its own is laid out in the area as a block is. */
	if (item->style->width.unit != CSS_UNIT_AUTO) {
		error = layout_grid_item(tree, item, width);
		return error;
	}
	if (item->replaced && justify != CSS_ALIGN_STRETCH) {
		error = layout_grid_item(tree, item, width);
		return error;
	}
	ratio_height = -1;
	if (justify != CSS_ALIGN_STRETCH)
		ratio_height = grid_ratio_height(tree, item, width);
	intrinsic = 0;
	if (justify != CSS_ALIGN_STRETCH && ratio_height < 0) {
		error = layout_max_content_unlimited(tree, item, &intrinsic);
		if (error != 0)
			return error;
	}

	/* The most and the least its limits let it be. */
	error = grid_width_limit(tree, item, &item->style->max_width, width, &most_width);
	if (error == 0)
		error = grid_width_limit(tree, item, &item->style->min_width, width, &least_width);
	if (error != 0)
		return error;

	own = layout_style_w(tree, item);
	if (own == NULL)
		return ENOMEM;

	/* Keeps the style's sizes and margins, which the layout at the area's width overrides. */
	saved.box_sizing = own->box_sizing;
	saved.width = own->width;
	saved.min_width = own->min_width;
	saved.max_width = own->max_width;
	memcpy(saved.margin, own->margin, sizeof(saved.margin));
	left_auto = own->margin[CSS_LEFT].unit == CSS_UNIT_AUTO;
	right_auto = own->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO;

	/* The content width that fills the area: the area less the margins (auto ones are none), borders and paddings. */
	layout_box_model(item, width);
	for (side = CSS_RIGHT; side <= CSS_LEFT; side += 2) {
		if (own->margin[side].unit == CSS_UNIT_AUTO) {
			own->margin[side].unit = CSS_UNIT_PX;
			own->margin[side].value = 0;
			own->margin[side].offset = 0;
			item->margin[side] = 0;
		}
	}

	/* What is left of the area for the content. */
	content = grid_clamp_unit((int64_t)width - item->margin[CSS_LEFT] - item->margin[CSS_RIGHT] -
	    item->border[CSS_LEFT] - item->padding[CSS_LEFT] - item->padding[CSS_RIGHT] - item->border[CSS_RIGHT]);
	if (content < 0)
		content = 0;

	if (ratio_height >= 0) {
		/* The width the ratio gives (relating the border boxes under border-box unless auto is present), whatever the area's width. */
		frame = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];
		if (saved.box_sizing == CSS_BOX_SIZING_BORDER && !item->style->aspect_auto)
			content = (layout_unit)((float)(ratio_height + item->border[CSS_TOP] + item->padding[CSS_TOP] +
			    item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM]) * item->style->aspect_ratio) - frame;
		else
			content = (layout_unit)((float)ratio_height * item->style->aspect_ratio);

		/* A box that shows its overflow is no narrower than its content's least width (no wider limit than that). */
		intrinsic = content;
		if (item->style->overflow_x == CSS_OVERFLOW_VISIBLE && item->style->overflow_y == CSS_OVERFLOW_VISIBLE)
			intrinsic = INT32_MAX;
	}
	if (ratio_height < 0 && justify != CSS_ALIGN_STRETCH && content > intrinsic)
		content = intrinsic;
	if (justify != CSS_ALIGN_STRETCH && content < intrinsic) {
		/* A line that cannot break may be wider than its grid area. */
		error = layout_min_content(tree, item, &minimum);
		if (error != 0) {
			own->box_sizing = saved.box_sizing;
			own->width = saved.width;
			own->min_width = saved.min_width;
			own->max_width = saved.max_width;
			memcpy(own->margin, saved.margin, sizeof(saved.margin));
			return error;
		}
		if (content < minimum)
			content = minimum;
		if (content > intrinsic)
			content = intrinsic;
	}

	/* The width stays within the item's maximum and minimum (percentages are of the area), the minimum winning. */
	frame = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];
	sizing = saved.box_sizing == CSS_BOX_SIZING_BORDER ? frame : 0;

	/* Transfers definite block-axis limits through an aspect-ratio before explicit inline limits apply (a width that is explicitly stretched is definite: they do not change it). */
	if ((justify != CSS_ALIGN_STRETCH || !grid_stretch_asked(item)) && !item->replaced && item->style->aspect_ratio > 0.0f && item->style->height.unit == CSS_UNIT_AUTO) {
		frame_y = item->border[CSS_TOP] + item->padding[CSS_TOP] +
		    item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM];
		sizing_y = saved.box_sizing == CSS_BOX_SIZING_BORDER ? frame_y : 0;
		transferred_max = -1;
		transferred_min = -1;
		if (item->style->max_height.unit == CSS_UNIT_PX) {
			limit_h = layout_from_px(item->style->max_height.value) - sizing_y;
			if (limit_h < 0)
				limit_h = 0;
			transferred_max = grid_transfer_ratio_width(item, saved.box_sizing, limit_h, frame, frame_y);
		} else if (css_length_relative(&item->style->max_height) && tree->containing_height_definite) {
			limit_h = grid_percent_limit(tree->containing_height, &item->style->max_height) - sizing_y;
			if (limit_h < 0)
				limit_h = 0;
			transferred_max = grid_transfer_ratio_width(item, saved.box_sizing, limit_h, frame, frame_y);
		}
		if (item->style->min_height.unit == CSS_UNIT_PX) {
			limit_h = layout_from_px(item->style->min_height.value) - sizing_y;
			if (limit_h < 0)
				limit_h = 0;
			transferred_min = grid_transfer_ratio_width(item, saved.box_sizing, limit_h, frame, frame_y);
		} else if (css_length_relative(&item->style->min_height) && tree->containing_height_definite) {
			limit_h = grid_percent_limit(tree->containing_height, &item->style->min_height) - sizing_y;
			if (limit_h < 0)
				limit_h = 0;
			transferred_min = grid_transfer_ratio_width(item, saved.box_sizing, limit_h, frame, frame_y);
		}
		if (transferred_max >= 0 && transferred_min >= 0 && transferred_max < transferred_min)
			transferred_max = transferred_min;

		/* A transferred maximum narrower than the width is no narrower than the content of a vertical item. */
		floored = 0;
		if (transferred_max >= 0 && content > transferred_max)
			floored = grid_ratio_width_floored(item);
		if (floored) {
			error = grid_ratio_content_floor(tree, item, own, saved.box_sizing, &transferred_max);
			if (error != 0) {
				own->box_sizing = saved.box_sizing;
				own->width = saved.width;
				own->min_width = saved.min_width;
				own->max_width = saved.max_width;
				memcpy(own->margin, saved.margin, sizeof(saved.margin));
				return error;
			}
		}
		if (transferred_max >= 0 && content > transferred_max)
			content = transferred_max;
		if (transferred_min >= 0 && content < transferred_min)
			content = transferred_min;
	}

	if (most_width >= 0 && content > most_width - sizing)
		content = most_width - sizing;
	if (least_width >= 0 && content < least_width - sizing)
		content = least_width - sizing;
	if (content < 0)
		content = 0;

	/* The layout at that width (a border box under border-box, so the heights keep their own sizing). */
	own->width.unit = CSS_UNIT_PX;
	own->width.value = layout_to_px(content + sizing);
	own->width.offset = 0;
	own->min_width.unit = CSS_UNIT_PX;
	own->min_width.value = 0;
	own->max_width.unit = CSS_UNIT_NONE;

	/* A picture stretched across takes its height from its ratio (a form control has none). */
	saved_height = own->height;
	if (item->replaced && justify == CSS_ALIGN_STRETCH && own->height.unit == CSS_UNIT_AUTO) {
		layout_unit ratio_width;
		layout_unit ratio_height;
		layout_unit swap;
		int sideways;

		ratio_width = item->control == DOM_CONTROL_NONE ? item->natural_width : 0;
		ratio_height = item->control == DOM_CONTROL_NONE ? item->natural_height : 0;
		picture = layout_replaced_picture(item);
		if (picture != NULL) {
			ratio_width = picture->no_ratio ? 0 : (layout_unit)picture->width;
			ratio_height = picture->no_ratio ? 0 : (layout_unit)picture->height;
		}

		/* A turned item's picture has its width along the block axis. */
		sideways = layout_replaced_sideways(item);
		if (sideways) {
			swap = ratio_width;
			ratio_width = ratio_height;
			ratio_height = swap;
		}
		if (ratio_width > 0 && ratio_height > 0) {
			own->height.unit = CSS_UNIT_PX;
			own->height.value = layout_to_px((layout_unit)((float)content * (float)ratio_height / (float)ratio_width));
			own->height.offset = 0;
			if (saved.box_sizing == CSS_BOX_SIZING_BORDER)
				own->height.value += layout_to_px(item->border[CSS_TOP] + item->padding[CSS_TOP] +
				    item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM]);
		}
	}
	error = layout_grid_item(tree, item, width);
	own->height = saved_height;
	if (error == 0 && (left_auto || right_auto)) {
		/* Auto margins absorb only the area left after the item's content-sized box. */
		remaining = grid_clamp_unit((int64_t)width - item->margin[CSS_LEFT] - item->border[CSS_LEFT] -
		    item->padding[CSS_LEFT] - item->width - item->padding[CSS_RIGHT] -
		    item->border[CSS_RIGHT] - item->margin[CSS_RIGHT]);
		if (remaining < 0)
			remaining = 0;
		if (left_auto && right_auto) {
			item->margin[CSS_LEFT] = remaining / 2;
			item->margin[CSS_RIGHT] = remaining - item->margin[CSS_LEFT];
		} else if (left_auto) {
			item->margin[CSS_LEFT] = remaining;
		} else {
			item->margin[CSS_RIGHT] = remaining;
		}
	}

	/* The style is the item's own again. */
	own->box_sizing = saved.box_sizing;
	own->width = saved.width;
	own->min_width = saved.min_width;
	own->max_width = saved.max_width;
	memcpy(own->margin, saved.margin, sizeof(saved.margin));

	/* Reports an item that could not be laid out. */
	if (error != 0)
		return error;

	/* Succeeded: the item's width follows its self-alignment. */
	return 0;
}

/*
 * Finds the content height that gives an item with an aspect-ratio and an
 * auto width its width: a pixel height, or a percentage of a definite area,
 * kept within the item's own maximum and minimum heights; -1 for none.
 */
static layout_unit
grid_ratio_height(
	const struct layout_tree *tree,
	struct layout_box *item,
	layout_unit width)
{
	layout_unit height;
	layout_unit frame;

	/* A box that is not replaced, with a ratio of its own and an auto width. */
	if (item->replaced || item->style->aspect_ratio <= 0.0f || item->style->width.unit != CSS_UNIT_AUTO)
		return -1;

	/* The height: a length, or a percentage of an area whose height is known. */
	if (item->style->height.unit == CSS_UNIT_PX)
		height = layout_from_px(item->style->height.value);
	else if (css_length_relative(&item->style->height) && tree->containing_height_definite)
		height = layout_length_percent(tree->containing_height, &item->style->height);
	else
		return -1;

	/* The content box's, within the limits (percentages of an area of unknown height are none). */
	layout_box_model(item, width);
	frame = item->border[CSS_TOP] + item->padding[CSS_TOP] + item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM];
	if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
		height -= frame;
	if (height < 0)
		height = 0;
	if (tree->containing_height_definite ||
	    (!css_length_relative(&item->style->max_height) && !css_length_relative(&item->style->min_height)))
		height = grid_clamp_height(item, height, tree->containing_height, frame);
	return height;
}

/* Tells whether an item's style, or its grid's for it, asks for stretch along the row, which a normal alignment does not. */
static int
grid_stretch_asked(
	const struct layout_box *item)
{
	if (item->style->justify_self == CSS_ALIGN_AUTO && item->parent != NULL)
		return item->parent->style->justify_items == CSS_ALIGN_STRETCH;
	return item->style->justify_self == CSS_ALIGN_STRETCH;
}

/* Converts a content-box block-axis limit into the corresponding content-box inline limit through aspect-ratio. */
static layout_unit
grid_transfer_ratio_width(
	const struct layout_box *item,
	int box_sizing,
	layout_unit content_height,
	layout_unit frame_x,
	layout_unit frame_y)
{
	layout_unit transferred;

	/* Uses border-box sizing when box-sizing is border-box and auto is not combined with the ratio. */
	if (box_sizing == CSS_BOX_SIZING_BORDER && !item->style->aspect_auto)
		transferred = (layout_unit)((float)(content_height + frame_y) * item->style->aspect_ratio) - frame_x;
	else
		transferred = (layout_unit)((float)content_height * item->style->aspect_ratio);

	/* Clamps negative content widths to zero. */
	if (transferred < 0)
		transferred = 0;

	/* Returns the transferred content-box inline limit. */
	return transferred;
}

/* What the callback of the row sizing needs to answer for an entry. */
struct grid_row_context {
	const struct grid_flat *flat;
};

/*
 * Measures an item of a vertical writing mode in rows not yet fixed: with no
 * line broken (grid_most), and, where its rows may be lower than that
 * (squeezed), with its lines broken wherever they may (grid_least, else the
 * same).  A percentage of the rows counts as auto, a maximum as none.  The
 * item is left laid out with no line broken.
 */
static int
grid_orthogonal_measure(
	struct layout_tree *tree,
	struct grid_item *item,
	layout_unit width,
	int justify,
	int squeezed)
{
	struct css_style *own;
	struct css_length saved_height;
	struct css_length saved_min;
	struct css_length saved_max;
	layout_unit saved_containing_height;
	layout_unit saved_room;
	int saved_definite;
	int saved_align;
	int shared;
	int error;

	/* The item's own style, which the measurements change and put back. */
	own = layout_style_w(tree, item->box);
	if (own == NULL)
		return ENOMEM;

	/* Keeps what the two measurements change. */
	saved_align = own->align_self;
	saved_height = own->height;
	saved_min = own->min_height;
	saved_max = own->max_height;
	saved_room = item->box->grid_room;
	saved_containing_height = tree->containing_height;
	saved_definite = tree->containing_height_definite;
	if (css_length_relative(&own->height))
		own->height.unit = CSS_UNIT_AUTO;
	if (css_length_relative(&own->min_height))
		own->min_height.unit = CSS_UNIT_AUTO;
	if (css_length_relative(&own->max_height))
		own->max_height.unit = CSS_UNIT_NONE;

	/* A subgrid of the rows fills them, whatever heights it says. */
	shared = grid_subgrid_span(item->box, 0);
	if (shared > 0) {
		own->height.unit = CSS_UNIT_AUTO;
		own->min_height.unit = CSS_UNIT_AUTO;
		own->max_height.unit = CSS_UNIT_NONE;
	}
	tree->sizing++;
	error = 0;

	/* The least: the lines in no room at all, so that every break is taken. */
	if (squeezed) {
		own->align_self = CSS_ALIGN_START;
		tree->containing_height = 0;
		tree->containing_height_definite = 1;
		item->box->grid_room = 0;
		error = grid_lay_item(tree, item->box, width, justify);
		item->box->grid_least = grid_outer_height(item->box);
		own->align_self = saved_align;
		if (item->box->subgrid_sized != NULL)
			item->box->subgrid_sized->least[1] = item->box->subgrid_sized->own[1];
	}

	/* The most: the lines in a room with no end. */
	if (error == 0) {
		tree->containing_height = 0;
		tree->containing_height_definite = 0;
		item->box->grid_room = -1;
		error = grid_lay_item(tree, item->box, width, justify);
		item->box->grid_most = grid_outer_height(item->box);
		if (!squeezed)
			item->box->grid_least = item->box->grid_most;
		if (item->box->subgrid_sized != NULL) {
			item->box->subgrid_sized->most[1] = item->box->subgrid_sized->own[1];
			if (!squeezed)
				item->box->subgrid_sized->least[1] = item->box->subgrid_sized->own[1];
		}
	}

	/* Puts everything back. */
	tree->sizing--;
	own->height = saved_height;
	own->min_height = saved_min;
	own->max_height = saved_max;
	item->box->grid_room = saved_room;
	tree->containing_height = saved_containing_height;
	tree->containing_height_definite = saved_definite;

	/* Reports a layout's failure. */
	return error;
}

/*
 * Tells whether an item's rows may be lower than its content makes them: the
 * grid has a height or a limit of one, or one of the rows is a length, has a
 * minimum or is limited by less than its content.  Rows of auto, max-content
 * and fr in a grid as tall as its content are never lower.
 */
static int
grid_rows_squeeze(
	const struct layout_box *box,
	const struct grid_item *item)
{
	const struct css_track *track;
	int row;

	/* The grid's own height. */
	if (box->style->height.unit != CSS_UNIT_AUTO || box->style->max_height.unit != CSS_UNIT_NONE)
		return 1;

	/* Each row the item spans. */
	for (row = item->row; row < item->row + item->row_span; row++) {
		track = grid_row_track(box->style, row);
		if (track->kind == CSS_TRACK_LENGTH || track->minimum_rule != CSS_TRACK_MINIMUM_NONE ||
		    (track->maximum_rule != CSS_TRACK_MAXIMUM_DEFAULT && track->maximum_rule != CSS_TRACK_MAXIMUM_MAX_CONTENT))
			return 1;
	}

	/* The rows are as tall as the content. */
	return 0;
}

/*
 * Tells whether the rows the first pass sized change the width of an item of
 * a vertical writing mode: its height or limit is a percentage of them, or
 * they are lower than it is with no line broken.
 */
static int
grid_orthogonal_changes(
	const struct grid_state *grid,
	const struct grid_item *item,
	layout_unit gap)
{
	const struct css_style *style;
	layout_unit height;
	int row;

	/* Only a measured item. */
	if (item->box->grid_most < 0)
		return 0;

	/* A percentage is solved against the rows. */
	style = item->box->style;
	if (css_length_relative(&style->height) || css_length_relative(&style->max_height))
		return 1;

	/* The rows it spans and the gaps between them. */
	height = gap * (layout_unit)(item->row_span - 1);
	for (row = item->row; row < item->row + item->row_span; row++)
		height += grid->rows[row];

	/* Succeeded: the lines break when the rows are lower. */
	return height < item->box->grid_most;
}

/*
 * Answers the track sizing for a row entry: its margin box's height once
 * laid out in its columns (a stand-in is a baseline group of a row or a
 * subgrid's edge).  The minimum contribution of an item with an auto height
 * is its minimum height, or its automatic minimum.
 */
static layout_unit
grid_row_answer(
	void *context,
	size_t index,
	int kind,
	int automatic,
	layout_unit *fixed)
{
	const struct grid_row_context *state;
	const struct grid_flat *entry;
	const struct layout_box *item;
	layout_unit height;
	layout_unit outer;
	layout_unit frame;
	layout_unit bound;

	/* A stand-in has its size, nothing when a negative margin or gap takes more. */
	state = context;
	entry = &state->flat[index];
	*fixed = -1;
	if (entry->fixed_size >= 0) {
		if (kind == GRID_CONTRIBUTION_MAX_CONTENT)
			return entry->fixed_size;
		if (entry->fixed_least < 0)
			return 0;
		return entry->fixed_least;
	}
	if (entry->box == NULL)
		return 0;

	/* The item's margin box, with what a subgrid's edges and gap add; an orthogonal item's was measured both ways. */
	item = entry->box;
	height = grid_outer_height(item);
	if (item->grid_orthogonal && item->grid_least >= 0) {
		height = item->grid_least;
		if (kind == GRID_CONTRIBUTION_MAX_CONTENT)
			height = item->grid_most;
	}
	outer = grid_clamp_unit((int64_t)height + entry->extra + entry->shim);
	if (outer < 0)
		outer = 0;
	if (kind != GRID_CONTRIBUTION_MINIMUM)
		return outer;

	/* A height that is a length is the least the item can be. */
	if (item->style->height.unit == CSS_UNIT_PX)
		return outer;

	/* A minimum height that is a length is the least. */
	if (item->style->min_height.unit == CSS_UNIT_PX) {
		frame = grid_clamp_unit((int64_t)item->border[CSS_TOP] + item->padding[CSS_TOP] +
		    item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM]);
		bound = layout_from_px(item->style->min_height.value);
		if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
			bound = grid_clamp_unit((int64_t)bound - frame);
		if (bound < 0)
			bound = 0;
		return grid_clamp_unit((int64_t)bound + frame + item->margin[CSS_TOP] +
		    item->margin[CSS_BOTTOM] + entry->extra);
	}

	/* What cannot shrink: the edges around the content. */
	bound = grid_clamp_unit((int64_t)item->border[CSS_TOP] + item->padding[CSS_TOP] +
	    item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM] +
	    item->margin[CSS_TOP] + item->margin[CSS_BOTTOM]);
	if (entry->extra > 0)
		bound = grid_clamp_unit((int64_t)bound + entry->extra);

	/* A scroll container, or an item with another kind of minimum, has nothing more from its content. */
	if (!automatic || item->style->min_height.unit != CSS_UNIT_AUTO || layout_item_scrolls(item, 0))
		return bound;

	/* Otherwise the automatic minimum is its content's height, which a fixed maximum caps. */
	*fixed = grid_clamp_unit((int64_t)bound + entry->shim);
	return outer;
}

/*
 * Finds the definite content height of a container (-1 when its height is
 * not one) and its minimum and maximum heights (-1 for none).
 */
static layout_unit
grid_row_space(
	struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit *minimum,
	layout_unit *maximum)
{
	layout_unit frame;
	layout_unit basis;
	layout_unit available;

	/* The frame a border-box size includes. */
	frame = 0;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* The minimum and the maximum, in pixels or a percentage of a height that is known. */
	*maximum = -1;
	if (box->style->max_height.unit == CSS_UNIT_PX)
		*maximum = layout_from_px(box->style->max_height.value) - frame;
	else if (css_length_relative(&box->style->max_height) && layout_grid_parent_height(tree, box, &basis))
		*maximum = grid_percent_limit(basis, &box->style->max_height) - frame;
	*minimum = -1;
	if (box->style->min_height.unit == CSS_UNIT_PX)
		*minimum = layout_from_px(box->style->min_height.value) - frame;
	else if (css_length_relative(&box->style->min_height) && layout_grid_parent_height(tree, box, &basis))
		*minimum = grid_percent_limit(basis, &box->style->min_height) - frame;
	if (*maximum >= 0 && *maximum < *minimum)
		*maximum = *minimum;
	if (*maximum < -1)
		*maximum = 0;

	/* A height in pixels is the definite size, held within them. */
	available = -1;
	if (box->style->height.unit == CSS_UNIT_PX) {
		available = layout_from_px(box->style->height.value) - frame;
		if (*maximum >= 0 && available > *maximum)
			available = *maximum;
		if (*minimum >= 0 && available < *minimum)
			available = *minimum;
		if (available < 0)
			available = 0;
	}
	return available;
}

/*
 * Sizes the rows with the track sizing algorithm: the declared tracks and
 * the heights of the items laid out in their columns go in, and the row
 * heights come out.  A height that is not definite sizes the rows under a
 * max-content constraint; a percentage row of such a grid is then sized
 * again against the height that gave.
 */
static int
grid_size_rows(
	struct layout_tree *tree,
	struct layout_box *box,
	struct grid_state *grid,
	layout_unit *gap_io)
{
	struct grid_row_context context;
	struct grid_track_input input;
	struct grid_track_spec *tracks;
	struct grid_track_item *items;
	struct grid_flat_list list;
	const struct css_track *track;
	layout_unit gap;
	layout_unit available;
	layout_unit minimum;
	layout_unit maximum;
	layout_unit total;
	size_t index;
	int percentages;
	int gap_percent;
	int again;
	int row;
	int error;

	/* Starts from the caller's initial row gap before percentage resolution. */
	gap = *gap_io;

	/* The column of heights (none when the grid has no rows). */
	grid->intrinsic_height = -1;
	grid->rows = calloc((size_t)grid->row_count + 1U, sizeof(*grid->rows));
	if (grid->rows == NULL)
		return ENOMEM;
	if (grid->row_count == 0)
		return 0;

	/* A subgrid has the tracks its parent gave it. */
	if (box->subgrid_rows != NULL) {
		for (row = 0; row < grid->row_count && row < box->subgrid_row_span; row++)
			grid->rows[row] = box->subgrid_rows[row];
		return 0;
	}

	/* The room: the definite height, or the container's minimum and maximum. */
	available = grid_row_space(tree, box, &minimum, &maximum);

	/* The tracks, and the items (a subgrid's in its place). */
	error = grid_flat_build(&list, grid, 0, gap);
	percentages = 0;
	for (row = 0; row < grid->row_count && error == 0; row++) {
		track = grid_row_track(box->style, row);
		if (css_length_relative(&track->size) || css_length_relative(&track->minimum) || track->kind == CSS_TRACK_FR)
			percentages = 1;
	}
	if (error == 0)
		error = grid_flat_baselines(&list, box, 0);
	grid->row_baselines = list.baselines != NULL;
	tracks = calloc((size_t)grid->row_count, sizeof(*tracks));
	items = calloc(list.count + 1U, sizeof(*items));
	if (error != 0 || tracks == NULL || items == NULL) {
		free(list.entries);
		free(list.baselines);
		free(tracks);
		free(items);
		return ENOMEM;
	}
	for (index = 0; index < list.count; index++) {
		items[index].start = list.entries[index].start;
		items[index].span = list.entries[index].span;
	}

	/* A percentage row gap with an indefinite height resolves after the first pass and resizes the rows. */
	gap_percent = 0;
	if (css_length_relative(&box->style->row_gap) && grid->row_count > 1)
		gap_percent = 1;

	/* The sizing; a percentage row or gap of an indefinite height is sized once as auto and again against the height that gave. */
	again = 0;
	for (;;) {
		for (row = 0; row < grid->row_count; row++) {
			grid_track_spec_of(grid_row_track(box->style, row), available, &tracks[row]);
			if (grid->row_collapsed != NULL && grid->row_collapsed[row])
				tracks[row].collapsed = 1;
		}
		memset(&context, 0, sizeof(context));
		context.flat = list.entries;
		memset(&input, 0, sizeof(input));
		input.tracks = tracks;
		input.count = grid->row_count;
		input.items = items;
		input.item_count = list.count;
		input.gap = gap;
		input.constraint = available >= 0 ? GRID_TRACK_DEFINITE : GRID_TRACK_INDEFINITE;
		input.available = available;
		input.container_minimum = minimum;
		input.container_maximum = maximum;
		input.stretch_auto = grid_content_stretches(box->style->align_content);
		input.contribution = grid_row_answer;
		input.context = &context;
		error = grid_track_size(&input, grid->rows);
		if (error != 0 || again || available >= 0 || (!percentages && !gap_percent))
			break;

		/* The height the rows gave, within the container's limits, is what the percentages are of. */
		total = gap * (layout_unit)(grid->row_count - 1);
		for (row = 0; row < grid->row_count; row++) {
			if (grid->row_collapsed != NULL && grid->row_collapsed[row])
				total -= gap;
			else
				total += grid->rows[row];
		}

		/* Clamps the first-pass container height to the container's limits before resolving percentages. */
		if (maximum >= 0 && total > maximum)
			total = maximum;
		if (minimum >= 0 && total < minimum)
			total = minimum;

		/* Resolves a percentage row gap against the clamped container height and exposes it to placement. */
		if (gap_percent) {
			gap = layout_length_percent(total, &box->style->row_gap);
			if (gap < 0)
				gap = 0;
			*gap_io = gap;
		}

		/* Keeps the first-pass container height as the intrinsic height while resizing tracks against it. */
		available = total;
		grid->intrinsic_height = total;
		again = 1;
	}
	free(list.entries);
	free(list.baselines);
	free(tracks);
	free(items);
	if (error != 0)
		return error;

	/* Succeeded: every row has its height. */
	return 0;
}

/*
 * Tells whether an item is sure to be laid out again at its rows' height (grid_relay_item): it has a percentage height,
 * or an automatic one that is stretched.
 */
static int
grid_relays(
	const struct layout_box *box,
	const struct layout_box *item)
{
	int align;
	int rows;
	int columns;
	int last;

	/* Not a subgrid, whose items the rows are sized by, nor in a vertical grid. */
	if (item->subgrid_column_span > 0 || item->subgrid_row_span > 0 || box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* Nor an item that shares a baseline, which is read off its lines: it is laid out whole now. */
	rows = grid_item_aligns_baseline(box, item, 0, &last);
	columns = grid_item_aligns_baseline(box, item, 1, &last);
	if (rows || columns)
		return 0;

	/* A percentage height is always laid out again. */
	if (css_length_relative(&item->style->height))
		return 1;
	if (item->style->height.unit != CSS_UNIT_AUTO || item->style->margin[CSS_TOP].unit == CSS_UNIT_AUTO ||
	    item->style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO)
		return 0;

	/* The alignment that stretches, and no last baseline that takes its place. */
	align = grid_in_flow_align(item->style->align_self);
	if (align == CSS_ALIGN_AUTO)
		align = box->style->align_items;
	if (align == CSS_ALIGN_NORMAL)
		align = grid_normal_starts(item, box, 0, 1) ? CSS_ALIGN_START : CSS_ALIGN_STRETCH;
	return align == CSS_ALIGN_STRETCH && (item->style->last_baselines & 8u) == 0 && (box->style->last_baselines & 4u) == 0;
}

/* Tells whether a box has a grid container under it (walked without recursion). */
static int
grid_holds_grid(
	const struct layout_box *item)
{
	const struct layout_box *box;

	/* Looks at each box under it, down first. */
	box = item->first_child;
	while (box != NULL) {
		/* One grid under it is enough. */
		if (box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID)
			return 1;

		/* Its children come next. */
		if (box->first_child != NULL) {
			box = box->first_child;
			continue;
		}

		/* A box without any is followed by the next one, past the subtrees that are done. */
		while (box != item && box->next == NULL)
			box = box->parent;
		if (box == item)
			break;
		box = box->next;
	}

	/* Succeeded: there is no grid under it. */
	return 0;
}

/*
 * Lays a grid item out again at the area's definite cross size when it is
 * stretched, or when its percentage height or limits can use the area.  Placement
 * used to change only item->height, leaving its percentage descendants at
 * the intrinsic height from the first pass.
 */
static int
grid_relay_item(
	struct layout_tree *tree,
	struct layout_box *item,
	layout_unit width,
	layout_unit height,
	int align)
{
	struct css_style *own;
	struct grid_sizes saved;
	layout_unit frame;
	layout_unit content;
	layout_unit ratio_width;
	layout_unit ratio_height;
	layout_unit swap;
	layout_unit minimum;
	layout_unit minimum_height;
	layout_unit maximum_height;
	layout_unit side;
	layout_unit sizing;
	layout_unit bound;
	layout_unit ratio_floor;
	int floored;
	int auto_floor;
	int stretched;
	int limited;
	int table;
	int nested;
	int justify;
	int fit;
	int has_intrinsic_ratio;
	int sideways;
	int subgrid;
	int error;
	const struct img_bitmap *picture;

	/* The target content height: the whole area for a subgrid in rows, else from the percentage or the area's stretch. */
	frame = item->border[CSS_TOP] + item->padding[CSS_TOP] +
	    item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM];
	limited = 0;
	table = item->style->display == CSS_DISPLAY_TABLE || item->style->display == CSS_DISPLAY_INLINE_TABLE;
	subgrid = grid_subgrid_span(item, 0);
	if (subgrid > 0) {
		content = grid_area_content(item, height, frame);
	} else if (css_length_relative(&item->style->height)) {
		content = layout_length_percent(height, &item->style->height);
		if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
			content -= frame;
		content = grid_clamp_unit((int64_t)content + item->table_caption_top + item->table_caption_bottom);
	} else if (item->style->height.unit == CSS_UNIT_STRETCH) {
		content = grid_area_content(item, height, frame);
	} else if (item->style->height.unit == CSS_UNIT_AUTO && align == CSS_ALIGN_STRETCH) {
		content = grid_area_content(item, height, frame);
	} else if (((item->style->height.unit == CSS_UNIT_PX ||
	    item->style->height.unit == CSS_UNIT_AUTO) &&
	    (css_length_relative(&item->style->min_height) ||
	     css_length_relative(&item->style->max_height) ||
	     item->style->min_height.unit == CSS_UNIT_STRETCH ||
	     item->style->max_height.unit == CSS_UNIT_STRETCH)) ||
	    ((item->style->height.unit == CSS_UNIT_MIN_CONTENT ||
	     item->style->height.unit == CSS_UNIT_MAX_CONTENT ||
	     item->style->height.unit == CSS_UNIT_FIT_CONTENT) &&
	    !item->replaced &&
	    (item->style->min_height.unit == CSS_UNIT_STRETCH ||
	     item->style->max_height.unit == CSS_UNIT_STRETCH))) {
		/* The content's height, once a limit that is a percentage or stretch of the area changes it. */
		content = grid_clamp_height(item, item->height, height, frame);
		if (content == item->height)
			return 0;

		/*
		 * A box with a ratio that has grids in it keeps what it has: laid out again for its limit at every level of
		 * nested grids, it would take time that doubles with each.
		 */
		nested = 0;
		if (item->style->height.unit == CSS_UNIT_AUTO && item->style->aspect_ratio > 0.0f)
			nested = grid_holds_grid(item);
		if (nested)
			return 0;

		/* A height that was auto or an intrinsic keyword is held by its limits for the second layout (a table's rows share it). */
		limited = item->style->height.unit != CSS_UNIT_PX && !table;
	} else {
		return 0;
	}

	/* No content size is negative. */
	if (content < 0)
		content = 0;

	/* The definite height keeps within the item's own maximum and minimum heights (a subgrid in rows fills the area). */
	if (subgrid == 0) {
		content = grid_clamp_height(item, content, height, frame);
		content = grid_keyword_height(item, content, item->height);
	}

	/* A box with a ratio that its area stretches is no narrower than its content's least width while it shows its overflow. */
	fit = 0;
	stretched = align == CSS_ALIGN_STRETCH && subgrid == 0 && grid_ratio_stretched(item, item->parent, &fit);

	/* Nor is one whose height the area or its limits make definite: that height gives its width, unless it is asked to stretch along the row. */
	justify = item->style->justify_self;
	if (justify == CSS_ALIGN_AUTO && item->parent != NULL)
		justify = item->parent->style->justify_items;
	if (item->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || item->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
		justify = CSS_ALIGN_START;
	if (!item->replaced && subgrid == 0 && item->style->aspect_ratio > 0.0f && justify != CSS_ALIGN_STRETCH &&
	    item->style->width.unit == CSS_UNIT_AUTO && item->style->height.unit != CSS_UNIT_AUTO) {
		stretched = 1;
		fit = 0;
	}
	minimum = 0;
	if (stretched && item->style->min_width.unit == CSS_UNIT_AUTO && item->style->overflow_x == CSS_OVERFLOW_VISIBLE &&
	    item->style->overflow_y == CSS_OVERFLOW_VISIBLE) {
		error = layout_min_content(tree, item, &minimum);
		if (error != 0)
			return error;
	}

	/* The content heights the limits hold it between (no maximum leaves the greatest there is). */
	minimum_height = grid_clamp_height(item, 0, height, frame);
	maximum_height = grid_clamp_height(item, INT32_MAX, height, frame);

	own = layout_style_w(tree, item);
	if (own == NULL)
		return ENOMEM;

	/* Keep the item's style while the definite content box is laid out. */
	saved.box_sizing = own->box_sizing;
	saved.width = own->width;
	saved.min_width = own->min_width;
	saved.max_width = own->max_width;
	saved.height = own->height;
	saved.min_height = own->min_height;
	saved.max_height = own->max_height;
	memcpy(saved.margin, own->margin, sizeof(saved.margin));
	own->box_sizing = CSS_BOX_SIZING_CONTENT;
	own->width.unit = CSS_UNIT_PX;
	own->width.value = layout_to_px(item->width);
	ratio_width = item->control == DOM_CONTROL_NONE ? item->natural_width : 0;
	ratio_height = item->control == DOM_CONTROL_NONE ? item->natural_height : 0;
	picture = layout_replaced_picture(item);
	if (picture != NULL) {
		ratio_width = picture->no_ratio ? 0 : (layout_unit)picture->width;
		ratio_height = picture->no_ratio ? 0 : (layout_unit)picture->height;
	}

	/* The columns and rows of a vertical grid are turned, and so are the two sides of the item's own size. */
	sideways = layout_replaced_sideways(item);
	if (sideways) {
		swap = ratio_width;
		ratio_width = ratio_height;
		ratio_height = swap;
	}

	/* How the item is aligned along the row. */
	justify = own->justify_self;
	if (justify == CSS_ALIGN_AUTO && item->parent != NULL)
		justify = item->parent->style->justify_items;
	if (justify == CSS_ALIGN_NORMAL || justify == CSS_ALIGN_AUTO)
		justify = grid_normal_starts(item, item->parent, 1, 1) ? CSS_ALIGN_START : CSS_ALIGN_STRETCH;
	if (own->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || own->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
		justify = CSS_ALIGN_START;
	has_intrinsic_ratio = ratio_width > 0 && ratio_height > 0 &&
	    !(picture == NULL && item->node != NULL && item->node->type == DOM_ELEMENT &&
	    ((const struct dom_element *)item->node)->ns == DOM_NS_HTML &&
	    ((const struct dom_element *)item->node)->tag == DOM_TAG_IFRAME);
	if (item->replaced && saved.width.unit == CSS_UNIT_AUTO &&
	    (has_intrinsic_ratio || own->aspect_ratio > 0.0f) &&
	    ((((align == CSS_ALIGN_STRETCH && own->height.unit == CSS_UNIT_AUTO) || limited) && justify != CSS_ALIGN_STRETCH) ||
	    saved.height.unit != CSS_UNIT_AUTO)) {
		/* A stretched or definite-height replaced item keeps its aspect ratio in the other axis. */
		side = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];
		if (has_intrinsic_ratio && (own->aspect_ratio <= 0.0f || own->aspect_auto))
			ratio_width = (layout_unit)((float)content * (float)ratio_width / (float)ratio_height);
		else if (saved.box_sizing == CSS_BOX_SIZING_BORDER)
			ratio_width = (layout_unit)((float)(content + frame) * own->aspect_ratio) - side;
		else
			ratio_width = (layout_unit)((float)content * own->aspect_ratio);

		/* Its own maximum and minimum widths hold it. */
		sizing = saved.box_sizing == CSS_BOX_SIZING_BORDER ? side : 0;
		bound = grid_item_bound(&saved.max_width, width);
		if (bound >= 0 && ratio_width > bound - sizing)
			ratio_width = bound - sizing;
		bound = grid_item_bound(&saved.min_width, width);
		if (bound >= 0 && ratio_width < bound - sizing)
			ratio_width = bound - sizing;
		if (ratio_width < 0)
			ratio_width = 0;
		own->width.value = layout_to_px(ratio_width);
	}
	if (stretched) {
		/* A box with a ratio takes its width from the stretched height (border boxes under border-box unless auto is present), within its limits. */
		side = item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];
		sizing = saved.box_sizing == CSS_BOX_SIZING_BORDER ? side : 0;
		if (saved.box_sizing == CSS_BOX_SIZING_BORDER && !own->aspect_auto)
			ratio_width = (layout_unit)((float)(content + frame) * own->aspect_ratio) - side;
		else
			ratio_width = (layout_unit)((float)content * own->aspect_ratio);
		bound = grid_item_bound(&saved.max_width, width);
		if (bound >= 0 && ratio_width > bound - sizing)
			ratio_width = bound - sizing;
		if (bound >= 0 && minimum > bound - sizing)
			minimum = bound - sizing;
		bound = grid_item_bound(&saved.min_width, width);
		if (bound >= 0 && ratio_width < bound - sizing)
			ratio_width = bound - sizing;
		if (ratio_width < minimum)
			ratio_width = minimum;
		if (ratio_width < 0)
			ratio_width = 0;
		own->width.value = layout_to_px(ratio_width);

		/* Auto margins share what the area leaves beside that width. */
		bound = width - ratio_width - side - (saved.margin[CSS_LEFT].unit == CSS_UNIT_AUTO ? 0 : item->margin[CSS_LEFT]) -
		    (saved.margin[CSS_RIGHT].unit == CSS_UNIT_AUTO ? 0 : item->margin[CSS_RIGHT]);
		if (bound < 0)
			bound = 0;
		if (saved.margin[CSS_LEFT].unit == CSS_UNIT_AUTO && saved.margin[CSS_RIGHT].unit == CSS_UNIT_AUTO) {
			item->margin[CSS_LEFT] = bound / 2;
			item->margin[CSS_RIGHT] = bound - bound / 2;
		} else if (saved.margin[CSS_LEFT].unit == CSS_UNIT_AUTO) {
			item->margin[CSS_LEFT] = bound;
		} else if (saved.margin[CSS_RIGHT].unit == CSS_UNIT_AUTO) {
			item->margin[CSS_RIGHT] = bound;
		}

		/* A normal alignment's height comes back from that width through the ratio. */
		if (fit) {
			if (saved.box_sizing == CSS_BOX_SIZING_BORDER && !own->aspect_auto)
				content = (layout_unit)((float)(ratio_width + side) / own->aspect_ratio) - frame;
			else
				content = (layout_unit)((float)ratio_width / own->aspect_ratio);
			if (content < 0)
				content = 0;
			if (content > maximum_height)
				content = maximum_height;
			if (content < minimum_height)
				content = minimum_height;
		}
	}

	/* Transfers resolved block-axis limits through aspect-ratio for an auto-sized item whose inline size was not derived from block stretch. */
	if (!stretched && (justify != CSS_ALIGN_STRETCH || !grid_stretch_asked(item)) && !item->replaced && subgrid == 0 &&
	    own->aspect_ratio > 0.0f && saved.width.unit == CSS_UNIT_AUTO &&
	    saved.height.unit == CSS_UNIT_AUTO &&
	    (saved.max_height.unit != CSS_UNIT_NONE || saved.min_height.unit != CSS_UNIT_NONE)) {
		side = item->border[CSS_LEFT] + item->padding[CSS_LEFT] +
		    item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];
		sizing = saved.box_sizing == CSS_BOX_SIZING_BORDER ? side : 0;
		ratio_width = item->width;
		if (saved.max_height.unit != CSS_UNIT_NONE) {
			bound = grid_transfer_ratio_width(item, saved.box_sizing, maximum_height, side, frame);

			/* A transferred maximum narrower than the width is no narrower than the content of a vertical item. */
			floored = 0;
			if (ratio_width > bound)
				floored = grid_ratio_width_floored(item);
			if (floored) {
				error = grid_ratio_content_floor(tree, item, own, saved.box_sizing, &bound);
				if (error != 0) {
					own->box_sizing = saved.box_sizing;
					own->width = saved.width;
					own->min_width = saved.min_width;
					own->max_width = saved.max_width;
					own->height = saved.height;
					own->min_height = saved.min_height;
					own->max_height = saved.max_height;
					memcpy(own->margin, saved.margin, sizeof(saved.margin));
					return error;
				}
			}
			if (ratio_width > bound)
				ratio_width = bound;
		}
		if (saved.min_height.unit != CSS_UNIT_NONE) {
			bound = grid_transfer_ratio_width(item, saved.box_sizing, minimum_height, side, frame);
			if (ratio_width < bound)
				ratio_width = bound;
		}
		bound = grid_item_bound(&saved.max_width, width);
		if (bound >= 0 && ratio_width > bound - sizing)
			ratio_width = bound - sizing;
		bound = grid_item_bound(&saved.min_width, width);
		if (bound >= 0 && ratio_width < bound - sizing)
			ratio_width = bound - sizing;
		if (ratio_width < 0)
			ratio_width = 0;
		own->width.value = layout_to_px(ratio_width);
	}
	own->width.offset = 0;
	own->min_width.unit = CSS_UNIT_PX;
	own->min_width.value = 0;
	own->max_width.unit = CSS_UNIT_NONE;
	own->height.unit = CSS_UNIT_PX;
	own->height.value = layout_to_px(content);
	own->height.offset = 0;
	own->min_height.unit = CSS_UNIT_PX;
	own->min_height.value = 0;
	own->max_height.unit = CSS_UNIT_NONE;

	/* A height that only its limits hold stays automatic (percentages of it inside have no basis), between the limits in pixels. */
	auto_floor = 0;
	if (limited) {
		own->height.unit = CSS_UNIT_AUTO;
		if (saved.box_sizing == CSS_BOX_SIZING_BORDER && own->aspect_ratio > 0.0f && !own->aspect_auto) {
			side = item->border[CSS_LEFT] + item->padding[CSS_LEFT] +
			    item->padding[CSS_RIGHT] + item->border[CSS_RIGHT];
			own->box_sizing = CSS_BOX_SIZING_BORDER;
			own->width.value += layout_to_px(side);
			own->min_height.value = layout_to_px(minimum_height + frame);
			own->min_height.offset = 0;
			if (saved.max_height.unit != CSS_UNIT_NONE) {
				own->max_height.unit = CSS_UNIT_PX;
				own->max_height.value = layout_to_px(maximum_height + frame);
				own->max_height.offset = 0;
			}
		} else {
			own->min_height.value = layout_to_px(minimum_height);
			own->min_height.offset = 0;
			if (saved.max_height.unit != CSS_UNIT_NONE) {
				own->max_height.unit = CSS_UNIT_PX;
				own->max_height.value = layout_to_px(maximum_height);
				own->max_height.offset = 0;
			}
		}
	}
	/*
	 * A box with a ratio keeps its automatic minimum at first, or the ratio's height would cut its content: a minimum of
	 * nothing is what lets percentages inside resolve against that height, which the second layout below gives.  A maximum
	 * no taller than the ratio's height leaves the content nothing to make taller, so such a box is laid out once: two
	 * layouts at every level of nested grids would take time that doubles with each.
	 */
	if (limited && own->aspect_ratio > 0.0f && saved.min_height.unit == CSS_UNIT_AUTO) {
		ratio_floor = grid_ratio_sized_height(own, layout_from_px(own->width.value), frame);
		if (saved.max_height.unit == CSS_UNIT_NONE || maximum_height > ratio_floor) {
			own->min_height = saved.min_height;
			auto_floor = 1;
		}
	}
	own->margin[CSS_LEFT].unit = CSS_UNIT_PX;
	own->margin[CSS_LEFT].value = layout_to_px(item->margin[CSS_LEFT]);
	own->margin[CSS_LEFT].offset = 0;
	own->margin[CSS_RIGHT].unit = CSS_UNIT_PX;
	own->margin[CSS_RIGHT].value = layout_to_px(item->margin[CSS_RIGHT]);
	own->margin[CSS_RIGHT].offset = 0;

	/* The height found for a table has its captions in it. */
	item->table_wrapper_height = table;
	error = layout_grid_item(tree, item, width);
	item->table_wrapper_height = 0;

	/* A height the content did not make taller than the ratio's is laid out again with no minimum. */
	if (error == 0 && auto_floor) {
		/* The ratio relates the border boxes when the box was given in them. */
		bound = item->width;
		if (own->box_sizing == CSS_BOX_SIZING_BORDER)
			bound += side;
		ratio_floor = grid_ratio_sized_height(own, bound, frame);
		if (item->height <= ratio_floor) {
			own->min_height.unit = CSS_UNIT_PX;
			own->min_height.value = 0;
			own->min_height.offset = 0;
			error = layout_grid_item(tree, item, width);
		}
	}
	own->box_sizing = saved.box_sizing;
	own->width = saved.width;
	own->min_width = saved.min_width;
	own->max_width = saved.max_width;
	own->height = saved.height;
	own->min_height = saved.min_height;
	own->max_height = saved.max_height;
	memcpy(own->margin, saved.margin, sizeof(saved.margin));
	return error;
}

/* Holds a 64-bit layout coordinate or size within the 32-bit layout_unit range. */
static layout_unit
grid_clamp_unit(
	int64_t value)
{
	/* Values past the 32-bit range stay at the nearest end. */
	if (value > INT32_MAX)
		return INT32_MAX;
	if (value < INT32_MIN)
		return INT32_MIN;

	/* Reports the value within layout_unit range. */
	return (layout_unit)value;
}

/*
 * Reports the content height that fills an area of height area once the
 * item's margins and its frame (border and padding) are taken out.  A sum
 * past the range of a layout_unit is held at the end of the range.
 */
static layout_unit
grid_area_content(
	const struct layout_box *item,
	layout_unit area,
	layout_unit frame)
{
	/* Extreme margins take the sum out of 32 bits. */
	return grid_clamp_unit((int64_t)area - item->margin[CSS_TOP] - item->margin[CSS_BOTTOM] - frame);
}

/*
 * Keeps a definite content height within the item's max-height and min-height (lengths and percentages of the area).
 * A table's height here has its captions in it, which those lengths leave out.
 */
static layout_unit
grid_clamp_height(
	const struct layout_box *item,
	layout_unit content,
	layout_unit area,
	layout_unit frame)
{
	layout_unit limit;

	/* The maximum, a length, percentage or stretch of the area. */
	if (item->style->max_height.unit == CSS_UNIT_PX || css_length_relative(&item->style->max_height)) {
		if (item->style->max_height.unit == CSS_UNIT_PX)
			limit = layout_from_px(item->style->max_height.value);
		else
			limit = layout_length_percent(area, &item->style->max_height);
		limit = grid_clamp_unit((int64_t)limit + item->table_caption_top + item->table_caption_bottom);
		if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= frame;
		if (limit < 0)
			limit = 0;
		if (content > limit)
			content = limit;
	} else if (item->style->max_height.unit == CSS_UNIT_STRETCH) {
		limit = grid_area_content(item, area, frame);
		if (limit < 0)
			limit = 0;
		if (content > limit)
			content = limit;
	}

	/* The minimum. */
	if (item->style->min_height.unit == CSS_UNIT_PX || css_length_relative(&item->style->min_height)) {
		if (item->style->min_height.unit == CSS_UNIT_PX)
			limit = layout_from_px(item->style->min_height.value);
		else
			limit = layout_length_percent(area, &item->style->min_height);
		limit = grid_clamp_unit((int64_t)limit + item->table_caption_top + item->table_caption_bottom);
		if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= frame;
		if (limit > content)
			content = limit;
	} else if (item->style->min_height.unit == CSS_UNIT_STRETCH) {
		limit = grid_area_content(item, area, frame);
		if (limit < 0)
			limit = 0;
		if (limit > content)
			content = limit;
	}
	return content;
}

/* Holds a content height an item is given within the limits that are its content's height, which it was laid out with (own). */
static layout_unit
grid_keyword_height(
	const struct layout_box *item,
	layout_unit content,
	layout_unit own)
{
	int limited;

	/* No taller than a maximum. */
	limited = layout_item_holds(item, &item->style->max_height);
	if (limited && content > own)
		return own;

	/* No shorter than a minimum. */
	limited = layout_item_holds(item, &item->style->min_height);
	if (limited && content < own)
		return own;

	/* The height as it was given. */
	return content;
}

/* Measures an item's margin box's height. */
static layout_unit
grid_outer_height(
	const struct layout_box *item)
{
	/* The content, paddings, borders and margins. */
	return grid_clamp_unit((int64_t)item->margin[CSS_TOP] + item->border[CSS_TOP] + item->padding[CSS_TOP] +
	    item->height + item->padding[CSS_BOTTOM] + item->border[CSS_BOTTOM] + item->margin[CSS_BOTTOM]);
}

/*
 * Tells whether an item takes part in the first or last baseline alignment
 * of its container's columns or rows, and which of the two (last).  Its
 * alignment along the axis is a baseline, it has no auto margin there, it is
 * in the flow and it is no subgrid of the axis (whose items take part in its
 * place).
 */
static int
grid_item_aligns_baseline(
	const struct layout_box *container,
	const struct layout_box *child,
	int columns,
	int *last)
{
	int align;
	int subgrid;
	int before;
	int after;

	/* The alignment along the axis: the item's own, or the container's for its items. */
	*last = 0;
	if (columns) {
		align = child->style->justify_self;
		*last = (child->style->last_baselines & 0x100u) != 0;
		if (align == CSS_ALIGN_AUTO) {
			align = container->style->justify_items;
			*last = (container->style->last_baselines & 0x200u) != 0;
		}
	} else {
		align = grid_in_flow_align(child->style->align_self);
		*last = (child->style->last_baselines & 8u) != 0;
		if (align == CSS_ALIGN_AUTO) {
			align = container->style->align_items;
			*last = (container->style->last_baselines & 4u) != 0;
		}
	}

	/* Most items align by none, and are answered first. */
	if (align != CSS_ALIGN_BASELINE && !*last)
		return 0;

	/* Only a box in the flow of a horizontal container, and no subgrid of the axis. */
	if (container->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || child->out_of_flow)
		return 0;
	subgrid = grid_subgrid_span(child, columns);
	if (subgrid > 0)
		return 0;

	/* An auto margin along the axis places the box itself. */
	before = columns ? CSS_LEFT : CSS_TOP;
	after = columns ? CSS_RIGHT : CSS_BOTTOM;
	if (child->style->margin[before].unit == CSS_UNIT_AUTO || child->style->margin[after].unit == CSS_UNIT_AUTO)
		return 0;
	return 1;
}

/*
 * Lays an item out to its max-content width when its baseline across the
 * columns is wanted: the columns are sized from it before the item has its
 * final width.  Returns 0 or ENOMEM.
 */
static int
grid_measure_baseline(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct grid_state *grid,
	struct grid_flat *entry)
{
	const struct layout_box *container;
	struct grid_item stand_in;
	layout_unit fixed;
	layout_unit outer;
	int aligns;
	int error;
	int last;

	/* Only an item that takes part. */
	if (entry->box == NULL)
		return 0;
	container = entry->container != NULL ? entry->container : box;
	aligns = grid_item_aligns_baseline(container, entry->box, 1, &last);
	if (!aligns)
		return 0;

	/* Its max-content contribution, as of an item at its place in this grid. */
	memset(&stand_in, 0, sizeof(stand_in));
	stand_in.box = entry->box;
	stand_in.column = entry->start;
	stand_in.column_span = entry->span;
	stand_in.row = entry->row < 0 ? 0 : entry->row;
	stand_in.row_span = entry->row_span < 1 ? 1 : entry->row_span;
	error = grid_column_item_contribution(tree, box, grid->row_count, &stand_in, GRID_CONTRIBUTION_MAX_CONTENT, 0, &fixed, &outer);
	if (error != 0)
		return error;

	/* Succeeded: the width its baseline is found at. */
	entry->measured = outer;
	return 0;
}

/* Tells whether an item's size along an axis is a percentage of tracks that its content sizes. */
static int
grid_size_cyclic(
	const struct layout_box *box,
	const struct grid_flat *entry,
	int columns)
{
	const struct css_style *style;
	const struct css_track *track;
	int index;

	/* A size, a minimum or a maximum along the axis that is a percentage. */
	style = entry->box->style;
	if (columns && !css_length_relative(&style->width) && !css_length_relative(&style->min_width) && !css_length_relative(&style->max_width))
		return 0;
	if (!columns && !css_length_relative(&style->height) && !css_length_relative(&style->min_height) && !css_length_relative(&style->max_height))
		return 0;

	/* A track it covers whose size is not fixed: its minimum and its maximum are not both lengths or percentages. */
	for (index = entry->start; index < entry->start + entry->span; index++) {
		track = columns ? grid_column_track(box->style, index) : grid_row_track(box->style, index);
		if (track->kind != CSS_TRACK_LENGTH ||
		    (track->minimum_rule != CSS_TRACK_MINIMUM_NONE && track->minimum_rule != CSS_TRACK_MINIMUM_LENGTH))
			return 1;
	}
	return 0;
}

/*
 * Finds where a participating item's baseline is: how far its margin box,
 * with what its subgrids' edges add, reaches before and after it (from the
 * left or the top), the group it is in, and whether it goes to its group's
 * side alone.
 */
static void
grid_entry_baseline(
	struct grid_flat *entry,
	const struct layout_box *box,
	const struct layout_box *container,
	int columns,
	int last,
	int rtl)
{
	struct layout_box *item;
	layout_unit offset;
	layout_unit outer;
	layout_unit low;
	layout_unit saved;
	int at_end;
	int found;

	/* The baseline, read at the width the columns are sized from when one was measured. */
	item = entry->box;
	saved = item->width;
	if (entry->measured > 0)
		item->width = entry->measured - (item->margin[CSS_LEFT] + item->border[CSS_LEFT] + item->padding[CSS_LEFT] +
		    item->padding[CSS_RIGHT] + item->border[CSS_RIGHT] + item->margin[CSS_RIGHT]);
	found = layout_item_baseline(container, item, columns, last, &offset, &at_end);
	if (columns)
		outer = item->margin[CSS_LEFT] + item->border[CSS_LEFT] + item->padding[CSS_LEFT] + item->width +
		    item->padding[CSS_RIGHT] + item->border[CSS_RIGHT] + item->margin[CSS_RIGHT];
	else
		outer = grid_outer_height(item);
	item->width = saved;

	/* The distances from the left or the top, with the edges of the subgrids on that side (the far side's in a right-to-left axis). */
	low = rtl ? entry->extra - entry->extra_start : entry->extra_start;
	entry->before = item->margin[columns ? CSS_LEFT : CSS_TOP] + offset + low;
	entry->after = outer + entry->extra - entry->before;
	entry->group = at_end ? 2 : 1;

	/* A made baseline of a size that is a percentage of the tracks it would size does not size them. */
	entry->alone = !found && grid_size_cyclic(box, entry, columns);
}

/* Finds the farthest each track's two groups reach, and what sharing its group's baseline adds to each item. */
static void
grid_group_baselines(
	struct grid_flat_list *list,
	int rtl)
{
	struct grid_flat *entry;
	layout_unit reach;
	size_t index;
	int group;

	/* The farthest of each group, from the side the group is flush to. */
	for (index = 0; index < list->count; index++) {
		entry = &list->entries[index];
		if (entry->group == 0 || entry->alone)
			continue;
		group = grid_flat_group(entry, rtl);
		reach = entry->group == 2 ? entry->after : entry->before;
		if (reach > list->baselines[group])
			list->baselines[group] = reach;
	}

	/* What each item lacks of it. */
	for (index = 0; index < list->count; index++) {
		entry = &list->entries[index];
		if (entry->group == 0 || entry->alone)
			continue;
		group = grid_flat_group(entry, rtl);
		entry->shim = list->baselines[group] - (entry->group == 2 ? entry->after : entry->before);
	}
}

/* The place of an entry's group: two for each track, on the track its side of the area is on. */
static int
grid_flat_group(
	const struct grid_flat *entry,
	int rtl)
{
	int track;

	/* The first track is on the left or the top, except in a right-to-left axis. */
	track = entry->start;
	if ((entry->group == 2) != (rtl != 0))
		track += entry->span - 1;
	return 2 * track + (entry->group == 2);
}

/*
 * Finds the baselines of an axis' entries and the groups they share on each
 * track; the list's baselines stay NULL when no item aligns by one.
 * Returns 0 or ENOMEM.
 */
static int
grid_flat_baselines(
	struct grid_flat_list *list,
	const struct layout_box *box,
	int columns)
{
	struct grid_flat *entry;
	const struct layout_box *container;
	size_t index;
	int aligns;
	int rtl;
	int last;
	int group;

	/* The columns of a right-to-left grid run from the right. */
	rtl = columns && box->style->direction == CSS_DIRECTION_RTL && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB;

	/* Each participating item's baseline; the groups' places are made when the first one is met. */
	for (index = 0; index < list->count; index++) {
		entry = &list->entries[index];
		if (entry->box == NULL)
			continue;
		container = entry->container != NULL ? entry->container : box;
		aligns = grid_item_aligns_baseline(container, entry->box, columns, &last);
		if (!aligns)
			continue;
		if (list->baselines == NULL) {
			list->baselines = malloc((size_t)list->tracks * 2U * sizeof(*list->baselines));
			if (list->baselines == NULL)
				return ENOMEM;
			for (group = 0; group < list->tracks * 2; group++)
				list->baselines[group] = GRID_BASELINE_NONE;
		}
		grid_entry_baseline(entry, box, container, columns, last, rtl);
	}

	/* The groups, where there are any. */
	if (list->baselines != NULL)
		grid_group_baselines(list, rtl);
	return 0;
}

/*
 * Moves the items that share a baseline from the start of their areas to
 * it, once every item has its final size.  A subgrid's items are moved by
 * the grid above it, so an axis that is a subgrid's is left.  Returns 0 or
 * ENOMEM.
 */
static int
grid_align_baselines(
	struct layout_box *box,
	struct grid_state *grid,
	int columns,
	layout_unit gap)
{
	struct grid_flat_list list;
	struct grid_flat *entry;
	const struct layout_box *container;
	const layout_unit *given;
	layout_unit area;
	layout_unit shift;
	size_t index;
	int error;

	/* The parent does a shared axis. */
	given = columns ? box->subgrid_columns : box->subgrid_rows;
	if (given != NULL)
		return 0;

	/* The groups of the items as they are now. */
	error = grid_flat_build(&list, grid, columns, gap);
	if (error == 0)
		error = grid_flat_baselines(&list, box, columns);

	/* Each member's distance from the start of its area. */
	for (index = 0; error == 0 && index < list.count; index++) {
		entry = &list.entries[index];
		if (entry->group == 0)
			continue;
		shift = entry->shim;
		if (entry->group == 2) {
			/* From the end of the area (turned for a vertical container's logical frame), back by what reaches past the baseline. */
			container = entry->container != NULL ? entry->container : box;
			area = columns ? entry->box->grid_area_width : entry->box->grid_area_height;
			if (container->physical_style != NULL && layout_physical_mode(container) != CSS_WRITING_HORIZONTAL_TB)
				area = columns ? entry->box->grid_area_height : entry->box->grid_area_width;
			shift = area + entry->extra - (entry->before + entry->after) - entry->shim;

			/* One that goes to its side alone and is larger than the area stays at the start. */
			if (entry->alone && shift < 0)
				shift = 0;
		}
		if (columns)
			entry->box->x = grid_clamp_unit((int64_t)entry->box->x + shift);
		else
			entry->box->y = grid_clamp_unit((int64_t)entry->box->y + shift);
	}
	free(list.entries);
	free(list.baselines);
	return error;
}

/* Finds the height of an item's rows when every one is a fixed pixel track (gaps included). */
static int
grid_fixed_area_height(
	const struct layout_box *box,
	const struct grid_item *item,
	layout_unit gap,
	layout_unit *height)
{
	const struct css_track *track;
	int row;

	/* The rows a subgrid was given, or each row the item spans. */
	if (grid_given_rows_height(box, item, gap, height))
		return 1;
	*height = gap * (layout_unit)(item->row_span - 1);
	for (row = item->row; row < item->row + item->row_span; row++) {
		track = grid_row_track(box->style, row);
		if (track->kind != CSS_TRACK_LENGTH || track->size.unit != CSS_UNIT_PX ||
		    track->minimum_rule != CSS_TRACK_MINIMUM_NONE) {
			/* An auto row's percentages are auto while it is sized; only an item of the other writing mode is measured against a first pass's rows. */
			if (item->box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
				return grid_hint_rows_height(box, item, gap, height);
			return 0;
		}
		*height += layout_from_px(track->size.value);
	}

	/* Succeeded: the area's height is definite. */
	return 1;
}

/* Resolves a track's nonnegative length: pixels or a percentage of the definite whole. */
static layout_unit
grid_track_length(
	const struct css_length *length,
	layout_unit whole,
	int measuring)
{
	layout_unit resolved;

	/* Pixels. */
	if (length->unit == CSS_UNIT_PX) {
		if (length->value < 0)
			return 0;
		return layout_from_px(length->value);
	}

	/* A percentage of a definite whole. */
	if (css_length_relative(length) && measuring == 0) {
		resolved = layout_length_percent(whole, length);
		if (resolved < 0)
			return 0;
		return resolved;
	}

	/* Nothing definite. */
	return 0;
}

/* Frees what a layout's state holds. */
static void
grid_release(
	struct grid_state *grid)
{
	/* The arrays. */
	free(grid->items);
	free(grid->columns);
	free(grid->rows);
	free(grid->taken);
	free(grid->column_collapsed);
	free(grid->row_collapsed);
}

/*
 * Tells whether a normal alignment of a grid item behaves as start in an
 * axis (the inline one, or the block one): a picture or a frame does, and a
 * form control stretches as any other box.  A box with an
 * aspect-ratio does in the inline axis when its height is set (a percentage
 * one only once the area's height is known), and in the block axis unless it
 * fills the inline axis (an auto width stretched there), so that its size in
 * the other axis comes through the ratio.
 */
static int
grid_normal_starts(
	const struct layout_box *box,
	const struct layout_box *grid,
	int inline_axis,
	int height_known)
{
	int justify;
	int align;

	/* A picture or a frame. */
	if (box->replaced && box->control == DOM_CONTROL_NONE)
		return 1;

	/* Any other box without a ratio stretches. */
	if (box->style->aspect_ratio <= 0.0f)
		return 0;

	/* The inline axis: a set height gives the width, and so does the area's height once known under an explicit stretch. */
	if (inline_axis && box->style->height.unit == CSS_UNIT_AUTO) {
		align = grid_in_flow_align(box->style->align_self);
		if (align == CSS_ALIGN_AUTO && grid != NULL)
			align = grid->style->align_items;
		return height_known && align == CSS_ALIGN_STRETCH && box->style->margin[CSS_TOP].unit != CSS_UNIT_AUTO &&
		    box->style->margin[CSS_BOTTOM].unit != CSS_UNIT_AUTO;
	}
	if (inline_axis)
		return !css_length_relative(&box->style->height) || height_known;

	/* The block axis: a width that fills the area gives the height. */
	if (box->style->width.unit != CSS_UNIT_AUTO)
		return 1;
	if (box->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || box->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
		return 0;
	justify = box->style->justify_self;
	if (justify == CSS_ALIGN_AUTO && grid != NULL)
		justify = grid->style->justify_items;
	return justify == CSS_ALIGN_NORMAL || justify == CSS_ALIGN_AUTO || justify == CSS_ALIGN_STRETCH;
}

/*
 * Tells whether an item with an aspect-ratio and an auto width and height
 * takes its width from the height its area stretches it to, its inline axis
 * not being stretched; *fit tells that the stretch came from a normal
 * alignment, so that its height follows that width back through the ratio.
 */
static int
grid_ratio_stretched(
	const struct layout_box *box,
	const struct layout_box *grid,
	int *fit)
{
	int align;
	int justify;

	/* A box that is not replaced, with a ratio of its own and auto sizes, in a horizontal grid. */
	*fit = 0;
	if (box->replaced || box->style->aspect_ratio <= 0.0f || box->style->width.unit != CSS_UNIT_AUTO ||
	    box->style->height.unit != CSS_UNIT_AUTO ||
	    grid == NULL || grid->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* Stretched in the block axis, explicitly or by a normal alignment. */
	if (box->style->margin[CSS_TOP].unit == CSS_UNIT_AUTO || box->style->margin[CSS_BOTTOM].unit == CSS_UNIT_AUTO)
		return 0;
	align = grid_in_flow_align(box->style->align_self);
	if (align == CSS_ALIGN_AUTO)
		align = grid->style->align_items;
	if (align == CSS_ALIGN_NORMAL) {
		if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || grid_normal_starts(box, grid, 0, 1))
			return 0;
		*fit = 1;
	} else if (align != CSS_ALIGN_STRETCH) {
		return 0;
	}

	/* Not stretched in the inline axis. */
	if (box->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || box->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
		return 1;
	justify = box->style->justify_self;
	if (justify == CSS_ALIGN_AUTO)
		justify = grid->style->justify_items;
	if (justify == CSS_ALIGN_NORMAL)
		return grid_normal_starts(box, grid, 1, 1);
	return justify != CSS_ALIGN_STRETCH;
}

/*
 * Tells whether an item with an aspect-ratio and an auto height, stretched
 * in rows that were not fixed, would through their height from the first
 * pass size its columns anew: it contributes more width than they have, or
 * one of them shares the free width with other automatic columns, which
 * starts from what each contributes.
 */
static int
grid_ratio_outgrows(
	const struct layout_tree *tree,
	struct layout_box *box,
	const struct grid_state *grid,
	const struct grid_item *item,
	layout_unit column_gap,
	layout_unit row_gap)
{
	layout_unit width;
	layout_unit area;
	const struct css_track *track;
	int position;
	int known;
	int shared;
	int sharing;

	/* A box that is not replaced, with a ratio of its own and an auto height. */
	if (item->box->replaced || item->box->style->aspect_ratio <= 0.0f || item->box->style->height.unit != CSS_UNIT_AUTO)
		return 0;

	/* Its contribution with the first pass's rows. */
	box->grid_row_hint = grid->rows;
	box->grid_row_hint_count = grid->row_count;
	known = grid_ratio_width(NULL, box, 0, item, row_gap, &width);
	box->grid_row_hint = NULL;
	box->grid_row_hint_count = 0;
	if (!known)
		return 0;

	/* More than the columns it spans. */
	area = column_gap * (layout_unit)(item->column_span - 1);
	for (position = item->column; position < item->column + item->column_span; position++)
		area += grid->columns[position];
	if (width > area)
		return 1;

	/* A row known from the start was in the contributions already. */
	if (grid_single_row_height(tree, box, grid->row_count, item, &width))
		return 0;

	/* An automatic column that shares the free width with another one. */
	shared = 0;
	sharing = 0;
	for (position = 0; position < grid->column_count; position++) {
		track = grid_column_track(box->style, position);
		if (track->kind != CSS_TRACK_AUTO || track->maximum_rule != CSS_TRACK_MAXIMUM_DEFAULT)
			continue;
		sharing++;
		if (position >= item->column && position < item->column + item->column_span)
			shared = 1;
	}
	return shared && sharing > 1 && grid_content_stretches(box->style->justify_content);
}

/* Tells whether a box has a descendant (a few levels down) whose inline size depends on a percentage height. */
static int
grid_percent_below(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;

	if (depth > 4)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		if (css_length_relative(&child->style->height) &&
		    (child->replaced || child->style->aspect_ratio > 0.0f ||
		    child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB))
			return 1;
		if (grid_percent_below(child, depth + 1))
			return 1;
	}
	return 0;
}

/* Adds up the rows an item spans from a first pass's sizes (and the gaps between them); tells whether they are known. */
static int
grid_hint_rows_height(
	const struct layout_box *box,
	const struct grid_item *item,
	layout_unit gap,
	layout_unit *height)
{
	layout_unit rows;
	int row;

	/* Only the second pass has them. */
	if (box->grid_row_hint == NULL || item->row < 0 || item->row + item->row_span > box->grid_row_hint_count)
		return 0;
	rows = gap * (layout_unit)(item->row_span - 1);
	for (row = item->row; row < item->row + item->row_span; row++)
		rows += box->grid_row_hint[row];
	*height = rows;
	return 1;
}

/* Adds up the rows a subgrid was given that an item spans (and the gaps between them); tells whether it has them. */
static int
grid_given_rows_height(
	const struct layout_box *box,
	const struct grid_item *item,
	layout_unit gap,
	layout_unit *height)
{
	layout_unit rows;
	int row;

	/* Only a subgrid in rows, once its parent has sized them. */
	if (box->subgrid_rows == NULL || item->row < 0 || item->row + item->row_span > box->subgrid_row_span)
		return 0;
	rows = gap * (layout_unit)(item->row_span - 1);
	for (row = item->row; row < item->row + item->row_span; row++)
		rows += box->subgrid_rows[row];
	*height = rows;
	return 1;
}

/* Adds up the fixed (pixel) rows an item spans and the gaps between them; tells whether every one of them is fixed. */
static int
grid_fixed_rows_height(
	const struct layout_box *box,
	const struct grid_item *item,
	layout_unit gap,
	layout_unit *height)
{
	const struct css_track *track;
	layout_unit rows;
	int row;

	/* The rows a subgrid was given are as fixed. */
	if (grid_given_rows_height(box, item, gap, height))
		return 1;
	rows = gap * (layout_unit)(item->row_span - 1);
	for (row = item->row; row < item->row + item->row_span; row++) {
		track = grid_row_track(box->style, row);
		if (track->kind != CSS_TRACK_LENGTH || track->size.unit != CSS_UNIT_PX)
			return grid_hint_rows_height(box, item, gap, height);
		rows += layout_from_px(track->size.value);
	}
	*height = rows;
	return 1;
}

/* Finds the definite height of a single stretched auto/fr row in a definite-height horizontal grid before row sizing. */
static int
grid_single_row_height(
	const struct layout_tree *tree,
	const struct layout_box *box,
	int row_count,
	const struct grid_item *item,
	layout_unit *height)
{
	const struct layout_box *child;
	const struct css_track *track;
	int based;
	int parent_display;
	layout_unit basis;
	layout_unit content;
	layout_unit frame;
	layout_unit limit;
	layout_unit outer;

	/* Only a single-row horizontal grid whose lone auto/fr row stretches to the container's definite height. */
	if (tree == NULL || box == NULL || row_count != 1 || item->row != 0 || item->row_span != 1)
		return 0;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;
	if (!grid_content_stretches(box->style->align_content))
		return 0;
	track = grid_row_track(box->style, 0);
	if (track->kind != CSS_TRACK_AUTO && track->kind != CSS_TRACK_FR)
		return 0;

	/* The tree's containing height is no basis for a flex item. */
	parent_display = box->parent != NULL ? box->parent->style->display : CSS_DISPLAY_BLOCK;
	based = parent_display != CSS_DISPLAY_FLEX && parent_display != CSS_DISPLAY_INLINE_FLEX;

	/* Resolves the grid's own definite height (px, or percentage against a definite containing height). */
	basis = tree->containing_height_definite && tree->containing_height >= 0 ? tree->containing_height : -1;
	if (box->style->height.unit == CSS_UNIT_PX)
		content = layout_from_px(box->style->height.value);
	else if (css_length_relative(&box->style->height) && basis >= 0 && based && !box->height_indefinite)
		content = layout_length_percent(basis, &box->style->height);
	else
		return 0;

	/* Converts border-box sizing to content height and applies max-height / min-height limits. */
	frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		content -= frame;
		if (content < 0)
			content = 0;
	}
	limit = grid_item_bound(&box->style->max_height, basis);
	if (limit >= 0) {
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
			limit -= frame;
			if (limit < 0)
				limit = 0;
		}
		if (content > limit)
			content = limit;
	}
	limit = grid_item_bound(&box->style->min_height, basis);
	if (limit >= 0) {
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
			limit -= frame;
			if (limit < 0)
				limit = 0;
		}
		if (content < limit)
			content = limit;
	}
	if (content < 0)
		content = 0;

	/*
	 * An item whose height is a percentage makes the row as high as its
	 * width asks for: when it asks for more than the row, or the grid is
	 * wide enough for that, the row is only known once it is sized.
	 */
	child = item->box;
	if (tree->measuring == 0 && css_length_relative(&child->style->height) &&
	    child->style->aspect_ratio > 0.0f && !child->replaced) {
		outer = layout_length_percent(content, &child->style->height) + child->margin[CSS_TOP] + child->margin[CSS_BOTTOM];
		if (child->style->box_sizing != CSS_BOX_SIZING_BORDER)
			outer += child->border[CSS_TOP] + child->padding[CSS_TOP] + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
		if (outer > content + LAYOUT_UNIT || (float)box->width / child->style->aspect_ratio > (float)content + (float)LAYOUT_UNIT)
			return 0;
	}

	/* Succeeded: single row height is known in Pass 1. */
	*height = content;
	return 1;
}
