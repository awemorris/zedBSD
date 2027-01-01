/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Block layout: the widths of CSS 2's visual formatting model, block boxes
 * stacked in normal flow, and the collapsing of their vertical margins
 * (between siblings, through empty blocks, and between a block and its
 * first and last children).  Boxes out of the flow are passed by, with the
 * static position they would have had.
 */

#include "layout/layout.h"

#include <errno.h>
#include <string.h>

/* How many floats a box steps below one at a time before it goes below them all. */
#define BLOCK_FLOAT_STEPS 64

/*
 * How many boxes tried beside floats may hold one another before a height
 * found too tall counts at any width (each may be laid out twice in every
 * layout of the one it is in, which doubles with each).
 */
#define BLOCK_FLOAT_DEPTH 4

/*
 * The room for a box with a formatting context of its own on a band of its
 * containing block, between the floats beside it.
 */
struct block_room {
	/* The band's edges between the floats, in the containing block. */
	layout_unit left;
	layout_unit right;
	/* No float is beside the band: the box may be wider than it. */
	int open;
	/* The widest border box that keeps out of the floats, with the margin at its start edge. */
	layout_unit widest;
	/* Where the next float below the band starts, in the containing block (LAYOUT_BAND_ENDLESS without one). */
	layout_unit until;
	/* Where the box's left margin starts, and the width its margin box has. */
	layout_unit offset;
	layout_unit width;
};

static layout_unit block_resolve(const struct css_length *length, layout_unit containing_width);
static void block_width(const struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit room, int unlimited, layout_unit least);
static int block_max_width_free(const struct layout_tree *tree, const struct layout_box *box);
static int block_layout_legend(struct layout_tree *tree, struct layout_box *box, struct layout_box *legend);
static layout_unit block_legend_shift(const struct layout_box *box, const struct layout_box *legend);
static void block_place_legend(struct layout_box *box, struct layout_box *legend);
static int block_children(struct layout_tree *tree, struct layout_box *box);
static void block_rises(struct layout_box *box, layout_unit top);
static layout_unit block_outer_height(const struct layout_box *box);
static void block_reset_static(const struct layout_box *box, struct layout_box *child, layout_unit y);
static void block_reset_inline_static(struct layout_box *box);
static int block_intrinsic_limit(const struct css_length *limit);
static void block_measured(const struct layout_tree *tree, struct layout_box *box);
static unsigned char block_trim_sides(const struct layout_box *box, unsigned char inherited);
static void block_trim_ends(const struct layout_box *box, const struct layout_box **first, const struct layout_box **last);
static int block_content(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width);
static int block_has_descendant_line(const struct layout_box *box, int depth);
static layout_unit block_marker_line_height(const struct layout_tree *tree, const struct layout_box *box);
static int block_columns(struct layout_tree *tree, struct layout_box *box);
static int block_ratio_floor(const struct layout_tree *tree, const struct layout_box *box);
static int block_quirk_fills(const struct layout_tree *tree, const struct layout_box *box);
static layout_unit block_quirk_room(const struct layout_box *box, layout_unit containing_height, layout_unit sizing);
static int block_quirk_passes(const struct layout_tree *tree, const struct layout_box *box);
static int block_ratio_minimum(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit *least);
static int block_intrinsic(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit beside);
static int block_limit_intrinsic(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit beside, int maximum);
static int block_is_button(const struct layout_box *box);
static int block_item_across(const struct layout_box *box);
static int block_in_flow_of_block(const struct layout_box *box);
static int block_keyword_needs(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit *needed);
static int block_needs(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit *needed);
static int block_width_known(const struct layout_tree *tree, const struct layout_box *box);
static void block_band(const struct layout_tree *tree, const struct layout_box *box, layout_unit top, layout_unit bottom, layout_unit containing_width, struct block_room *room);
static int block_beside_floats(struct layout_tree *tree, struct layout_box *box, layout_unit containing_width, layout_unit *top);
static layout_unit block_clamp_unit(int64_t value);
static layout_unit block_frame(const struct layout_box *box);
static int block_is_fieldset(const struct layout_box *box);
static int block_is_legend(const struct layout_box *box);
static int block_is_rendered_legend(const struct layout_box *box);
static int block_is_intrinsic(const struct css_length *length);

/*
 * Lays out a block box in a containing block of a width: its box model,
 * its content (lines or blocks) and its height.  The box's position is
 * set by its parent, which puts the tree's origin at the box's margin box
 * left and border box top in the block formatting context first (float.c).
 */
int
layout_block(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width)
{
	int error;

	/* No float is beside the box: it has the whole width. */
	error = layout_block_beside(tree, box, containing_width, containing_width);
	return error;
}

/*
 * Turns a single resolved vertical margin into a collapsed-margin pair
 * holding its positive and negative parts separately.
 */
struct layout_margin_collapse
layout_margin_from(
	layout_unit margin)
{
	struct layout_margin_collapse collapsed;

	/* Splits the margin into its positive or negative component. */
	collapsed.pos = 0;
	collapsed.neg = 0;
	if (margin > 0)
		collapsed.pos = margin;
	if (margin < 0)
		collapsed.neg = margin;

	/* Returns the initialized positive/negative pair. */
	return collapsed;
}

/*
 * Builds an empty collapsed-margin pair with zero positive and negative
 * contributions.
 */
struct layout_margin_collapse
layout_margin_zero(void)
{
	struct layout_margin_collapse collapsed;

	/* Zeroes both components. */
	collapsed.pos = 0;
	collapsed.neg = 0;

	/* Returns the zero pair. */
	return collapsed;
}

/*
 * Combines two collapsed-margin pairs by taking the largest positive
 * margin and the most negative margin from each.
 */
struct layout_margin_collapse
layout_margin_combine(
	struct layout_margin_collapse first,
	struct layout_margin_collapse second)
{
	struct layout_margin_collapse collapsed;

	/* Keeps the larger positive contribution. */
	collapsed.pos = first.pos;
	if (second.pos > collapsed.pos)
		collapsed.pos = second.pos;

	/* Keeps the more negative contribution. */
	collapsed.neg = first.neg;
	if (second.neg < collapsed.neg)
		collapsed.neg = second.neg;

	/* Returns the combined positive/negative pair. */
	return collapsed;
}

/*
 * Resolves a collapsed-margin pair to its single net offset: the largest
 * positive margin plus the most negative margin.
 */
layout_unit
layout_margin_value(
	struct layout_margin_collapse margin)
{
	/* Sums the positive and negative contributions. */
	return margin.pos + margin.neg;
}

/*
 * Tells whether a box's own top and bottom margins collapse through it:
 * it must not start a formatting context, hold in-flow content or line
 * boxes, or have non-zero height, vertical padding, or vertical border.
 */
int
layout_margins_collapse_through(
	const struct layout_box *box)
{
	int owns;

	/* A formatting context root keeps its margins apart. */
	owns = layout_owns_context(box);
	if (owns)
		return 0;

	/* A child that separates margins, any line box, or any height stops pass-through. */
	if (box->margins_apart || box->line_count != 0 || box->height != 0)
		return 0;

	/* Vertical borders or paddings separate the top and bottom margins. */
	if (box->border[CSS_TOP] != 0 || box->border[CSS_BOTTOM] != 0 ||
	    box->padding[CSS_TOP] != 0 || box->padding[CSS_BOTTOM] != 0)
		return 0;

	/* Reports that the box's margins collapse through it. */
	return 1;
}

/*
 * Lays out a block box as layout_block does, where floats beside it leave
 * only a room of its containing block's width: percentages are of the
 * containing block, an auto width and auto margins fill the room.
 */
int
layout_block_beside(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room)
{
	struct layout_context context;
	struct wb_vector floats;
	layout_unit saved_x;
	layout_unit saved_y;
	layout_unit height;
	layout_unit basis;
	layout_unit sizing;
	layout_unit specified_height;
	layout_unit content_height;
	layout_unit aligned_height;
	layout_unit saved_containing_height;
	struct css_length saved_style_height;
	struct css_length saved_style_minimum;
	struct css_length saved_style_maximum;
	struct css_style *style;
	struct css_style *written;
	struct layout_box *legend;
	layout_unit legend_shift;
	layout_unit legend_avail;
	layout_unit ratio_height;
	layout_unit ratio_least;
	layout_unit ratio_inside;
	layout_unit fill_height;
	layout_unit bound;
	int ratio_floor;
	int ratio_flow;
	int ratio_shares;
	int intrinsic_minimum;
	int intrinsic_maximum;
	size_t floats_before;
	int own_context;
	int intrinsic;
	int height_definite;
	int stretch_height_definite;
	int saved_height_definite;
	int limits_written;
	int fills;
	int passes;
	int split;
	int table;
	int wanted;
	int error;

	/* The layout, for the box's trace. */
	layout_trace_operation(tree, box, LAYOUT_TRACE_BLOCK, containing_width, box->replaced);

	/* What a flex container remembers of this box, and of the boxes it is in, no longer holds. */
	layout_memo_touch(tree, box);

	/* A box laid out has not what a flex container put back from a layout of an earlier tree, or answered from its record. */
	box->replayed = 0;
	box->sized = 0;
	box->hollow = 0;

	/* A measuring layout invalidates the layout records of the box and of those it is in. */
	if (tree->measuring != 0)
		block_measured(tree, box);

	/* A box of another writing mode than the system it is laid out in has coordinates of its own. */
	wanted = layout_logical_wanted(tree, box);
	if (wanted) {
		struct css_length saved_margin[4];
		struct css_length saved_padding[4];
		const struct layout_box *containing;
		layout_unit basis;
		int margin_relative;
		int padding_relative;
		int sides_saved;
		int vertical;
		int side;

		/* What it covered is of the layout before this one. */
		box->cover_known = 0;

		/*
		 * Percentage margins and paddings resolve against the containing block's inline size, not the child's.  A box
		 * out of the flow of a vertical containing block is given the room across the lines, which is not that size:
		 * its own placement resolves them.
		 */
		sides_saved = 0;
		basis = containing_width >= LAYOUT_MEASURE_ROOM ? 0 : containing_width;
		vertical = 0;
		if (box->out_of_flow) {
			containing = layout_containing_box(box);
			vertical = containing != NULL && containing->style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
		}
		for (side = 0; side < 4 && !vertical; side++) {
			margin_relative = css_length_relative(&box->style->margin[side]);
			padding_relative = css_length_relative(&box->style->padding[side]);
			if (margin_relative || padding_relative) {
				sides_saved = 1;
				break;
			}
		}

		/* The relative sides become lengths for the layout, which the box's own coordinates cannot resolve. */
		if (sides_saved) {
			style = layout_style_w(tree, box);
			if (style == NULL)
				return ENOMEM;
			memcpy(saved_margin, style->margin, sizeof(saved_margin));
			memcpy(saved_padding, style->padding, sizeof(saved_padding));
			for (side = 0; side < 4; side++) {
				margin_relative = css_length_relative(&style->margin[side]);
				if (margin_relative) {
					style->margin[side].value = layout_to_px(block_resolve(&saved_margin[side], basis));
					style->margin[side].offset = 0;
					style->margin[side].unit = CSS_UNIT_PX;
				}
				padding_relative = css_length_relative(&style->padding[side]);
				if (padding_relative) {
					style->padding[side].value = layout_to_px(block_resolve(&saved_padding[side], basis));
					style->padding[side].offset = 0;
					style->padding[side].unit = CSS_UNIT_PX;
				}
			}
		}
		tree->across_depth++;
		error = layout_logical(tree, box, containing_width, room);
		tree->across_depth--;
		if (sides_saved) {
			style = layout_style_w(tree, box);
			if (style != NULL) {
				memcpy(style->margin, saved_margin, sizeof(saved_margin));
				memcpy(style->padding, saved_padding, sizeof(saved_padding));
			}
		}
		return error;
	}

	/* A block the previous tree made, laid out with the same things given, keeps what it has. */
	if (tree->reuse != NULL && !box->replaced) {
		int grafted;

		error = layout_reuse_graft(tree, box, containing_width, room, layout_owns_context(box), &grafted);
		if (error != 0)
			return error;
		if (grafted)
			return 0;
	}

	/* A box laid out again covers what this layout makes (one taken as it is keeps what it covered). */
	box->cover_known = 0;

	/*
	 * A width an aspect-ratio carries over from the height is no narrower than the content's narrowest, for a block in a
	 * block's flow (a container gives its items theirs), measured before anything of the box is written.
	 */
	ratio_least = -1;
	ratio_flow = block_in_flow_of_block(box);
	if (ratio_flow && !box->replaced && box->style->width.unit == CSS_UNIT_AUTO && box->style->aspect_ratio > 0.0f && !block_is_intrinsic(&box->style->max_width)) {
		error = block_ratio_minimum(tree, box, containing_width, &ratio_least);
		if (error != 0)
			return error;
	}

	box->born = tree->serial;
	box->reuse_float_entry = layout_floats_reach(tree);
	box->rise = 0;
	floats_before = layout_floats_count(tree);

	/* A width of max-content, min-content or fit-content is measured first (ws074-p074). */
	intrinsic = block_is_intrinsic(&box->style->width);
	if (intrinsic && !box->replaced) {
		error = block_intrinsic(tree, box, containing_width, room);
		return error;
	}

	/* A min-width or a max-width of max-content, min-content or fit-content is the content's width, measured first. */
	if (!intrinsic && !box->replaced && block_is_intrinsic(&box->style->min_width)) {
		error = block_limit_intrinsic(tree, box, containing_width, room, 0);
		return error;
	}
	if (!intrinsic && !box->replaced && block_is_intrinsic(&box->style->max_width)) {
		error = block_limit_intrinsic(tree, box, containing_width, room, 1);
		return error;
	}

	/* A block-level button of an auto width in a block's flow fits its content, as an inline one does. */
	if (tree->measuring == 0 && box->style->width.unit == CSS_UNIT_AUTO && !box->replaced && !box->out_of_flow && block_is_button(box) &&
	    box->parent != NULL && box->parent->kind == LAYOUT_BLOCK && !box->parent->children_inline &&
	    (box->parent->style->display == CSS_DISPLAY_BLOCK || box->parent->style->display == CSS_DISPLAY_INLINE_BLOCK ||
	     box->parent->style->display == CSS_DISPLAY_LIST_ITEM || box->parent->style->display == CSS_DISPLAY_TABLE_CELL ||
	     box->parent->style->display == CSS_DISPLAY_TABLE_CAPTION)) {
		style = layout_style_w(tree, box);
		if (style == NULL)
			return ENOMEM;
		style->width.unit = CSS_UNIT_FIT_CONTENT;
		error = block_intrinsic(tree, box, containing_width, room);
		style->width.unit = CSS_UNIT_AUTO;
		return error;
	}

	/* The margins, borders and paddings. */
	layout_box_model(box, containing_width);

	/* A replaced box (an <img> as a block) is sized by its image, and has no content to lay out. */
	if (box->replaced) {
		error = layout_control_fit(tree, box, containing_width, room);
		if (error != 0)
			return error;
		layout_replaced_size(box, layout_replaced_basis(tree, box, containing_width), room, tree->containing_height, tree->containing_height_definite);
		layout_auto_margins(box, room);
		box->collapsed_top = layout_margin_from(box->margin[CSS_TOP]);
		box->collapsed_bottom = layout_margin_from(box->margin[CSS_BOTTOM]);

		/* Recorded too: a later tree may take the box (and the picture it shows) while nothing changed under its element, and size it again. */
		layout_reuse_record(tree, box, containing_width, room, layout_owns_context(box), floats_before);
		return 0;
	}

	/* The content width. */
	block_width(tree, box, containing_width, room, block_max_width_free(tree, box), ratio_least);

	/* Under border-box sizing an explicit height includes this vertical frame. */
	sizing = 0;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		sizing = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* A pixel height is definite; a percentage or stretch is definite only when its containing block's height is. */
	height_definite = 0;
	specified_height = 0;
	stretch_height_definite = tree->containing_height_definite && tree->in_columns == 0;
	if (box->style->height.unit == CSS_UNIT_PX) {
		specified_height = layout_from_px(box->style->height.value);
		height_definite = 1;
	} else if (css_length_relative(&box->style->height) && tree->containing_height_definite) {
		specified_height = layout_length_percent(tree->containing_height, &box->style->height);
		height_definite = 1;
	} else if (box->style->height.unit == CSS_UNIT_STRETCH && stretch_height_definite) {
		specified_height = layout_stretch_height(box, tree->containing_height) + sizing;
		height_definite = 1;
	}

	/*
	 * An auto height from aspect-ratio and the width: definite when the box
	 * scrolls or clips (its automatic minimum is zero), otherwise a floor the
	 * content may exceed.
	 */
	ratio_height = -1;
	ratio_floor = 0;
	if (!height_definite && box->style->aspect_ratio > 0.0f && box->style->height.unit != CSS_UNIT_PX) {
		layout_unit frame_x;
		layout_unit frame_y;

		frame_x = 0;
		frame_y = 0;
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER && !box->style->aspect_auto) {
			frame_x = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
			frame_y = sizing;
		}
		ratio_height = layout_from_units((float)(box->width + frame_x) / box->style->aspect_ratio) - frame_y;
		if (ratio_height < 0)
			ratio_height = 0;
		ratio_floor = block_ratio_floor(tree, box);
		if (!ratio_floor) {
			specified_height = ratio_height + sizing;
			height_definite = 1;
		}
	}

	/*
	 * A definite specified size becomes the nonnegative content height, held within a definite minimum and maximum (a
	 * stretched minimum of a table has its captions in it, and is left to the finished box).
	 */
	table = box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE;
	if (height_definite) {
		bound = -1;
		if (box->style->max_height.unit == CSS_UNIT_PX)
			bound = layout_from_px(box->style->max_height.value);
		else if (css_length_relative(&box->style->max_height) && tree->containing_height_definite)
			bound = layout_length_percent(tree->containing_height, &box->style->max_height);
		else if (box->style->max_height.unit == CSS_UNIT_STRETCH && stretch_height_definite)
			bound = layout_stretch_height(box, tree->containing_height) + sizing;
		if (bound >= 0 && specified_height > bound)
			specified_height = bound;
		bound = -1;
		if (box->style->min_height.unit == CSS_UNIT_PX)
			bound = layout_from_px(box->style->min_height.value);
		else if (css_length_relative(&box->style->min_height) && tree->containing_height_definite)
			bound = layout_length_percent(tree->containing_height, &box->style->min_height);
		else if (box->style->min_height.unit == CSS_UNIT_STRETCH && stretch_height_definite && !table)
			bound = layout_stretch_height(box, tree->containing_height) + sizing;
		if (bound >= 0 && specified_height < bound)
			specified_height = bound;
		height = specified_height - sizing;
		if (height < 0)
			height = 0;
		specified_height = height;
	}

	/* What the ratio gives the inside of a box that may grow past it (-1: nothing, as while its width is being measured), within a definite maximum. */
	ratio_inside = -1;
	ratio_shares = box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID;
	if (ratio_floor && (tree->measuring == 0 || box->style->width.unit != CSS_UNIT_AUTO)) {
		ratio_inside = ratio_height;
		if (box->style->max_height.unit == CSS_UNIT_PX ||
		    (css_length_relative(&box->style->max_height) && tree->containing_height_definite)) {
			bound = block_resolve(&box->style->max_height, tree->containing_height) - sizing;
			if (bound < 0)
				bound = 0;
			if (ratio_inside > bound)
				ratio_inside = bound;
		}
	}

	/*
	 * Children resolve percentage heights against this content height.  An
	 * inline with block children is represented as a block in this pass, but
	 * it does not establish a containing block: keep the nearest block
	 * ancestor's definite height through that generated wrapper.  A flex or
	 * grid item that started inline is blockified by its container and does
	 * establish one, and so do a float, a positioned box and the root, which
	 * are blocks whatever their display says.
	 */
	written = NULL;
	/*
	 * A flex or a grid container shares its space within its minimum and maximum, as a table does among its rows, and sees
	 * those that are percentages as pixels too (not a wrapping column, which breaks its lines at a maximum in pixels).
	 */
	limits_written = table || box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID;
	if ((box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX) &&
	    (box->style->flex_wrap == CSS_FLEX_NOWRAP || box->style->flex_direction == CSS_FLEX_ROW || box->style->flex_direction == CSS_FLEX_ROW_REVERSE))
		limits_written = 1;
	if (height_definite || !tree->containing_height_definite ||
	    (!css_length_relative(&box->style->min_height) &&
	     !css_length_relative(&box->style->max_height) &&
	     !(stretch_height_definite &&
	       (box->style->min_height.unit == CSS_UNIT_STRETCH || box->style->max_height.unit == CSS_UNIT_STRETCH))))
		limits_written = 0;
	if ((table && box->style->height.unit == CSS_UNIT_PX) || css_length_relative(&box->style->height) || box->style->height.unit == CSS_UNIT_STRETCH || limits_written) {
		written = layout_style_w(tree, box);
		if (written == NULL)
			return ENOMEM;
	}
	saved_containing_height = tree->containing_height;
	saved_height_definite = tree->containing_height_definite;
	/*
	 * In quirks mode the root and the body fill the room, and the percentages under a box of an auto height are of what is around
	 * it; a block that splits an inline passes that on in any mode.
	 */
	fill_height = -1;
	fills = 0;
	passes = 0;
	if (!height_definite) {
		fills = block_quirk_fills(tree, box);
		split = layout_inline_split(box);
		passes = block_quirk_passes(tree, box);
		if (split)
			passes = 1;
	}
	if (fills) {
		fill_height = block_quirk_room(box, saved_containing_height, sizing);
		tree->containing_height = fill_height;
		tree->containing_height_definite = 1;
	} else if (passes) {
		tree->containing_height = saved_containing_height;
		tree->containing_height_definite = saved_height_definite;
	} else if (ratio_inside >= 0 && !ratio_shares) {
		/* The height the ratio gives is definite for the percentages inside, though a taller content makes the box taller. */
		tree->containing_height = ratio_inside;
		tree->containing_height_definite = 1;
	} else {
		/* The height a flex container gives an item is no definite one, unless the item's own ratio makes it. */
		tree->containing_height = specified_height;
		tree->containing_height_definite = height_definite && (!box->height_indefinite || box->style->aspect_ratio > 0.0f);
	}

	/* Descendants see a resolved percentage or stretch height as pixels, or an indefinite one as auto (a table's rows see it within its limits). */
	saved_style_height = box->style->height;
	if (height_definite && (css_length_relative(&saved_style_height) || saved_style_height.unit == CSS_UNIT_STRETCH ||
	    (table && saved_style_height.unit == CSS_UNIT_PX))) {
		written->height.unit = CSS_UNIT_PX;
		written->height.value = layout_to_px(specified_height + sizing);
		written->height.offset = 0;
	} else if (!height_definite && (css_length_relative(&saved_style_height) || saved_style_height.unit == CSS_UNIT_STRETCH)) {
		written->height.unit = CSS_UNIT_AUTO;
		written->height.value = 0;
		written->height.offset = 0;
	}

	/* So do those of a flex, grid or table container of an auto height. */
	saved_style_minimum = box->style->min_height;
	saved_style_maximum = box->style->max_height;
	if (limits_written && css_length_relative(&saved_style_minimum)) {
		written->min_height.unit = CSS_UNIT_PX;
		written->min_height.value = layout_to_px(block_resolve(&saved_style_minimum, saved_containing_height));
		written->min_height.offset = 0;
	} else if (limits_written && saved_style_minimum.unit == CSS_UNIT_STRETCH && stretch_height_definite) {
		written->min_height.unit = CSS_UNIT_PX;
		written->min_height.value = layout_to_px(layout_stretch_height(box, saved_containing_height) + sizing);
		written->min_height.offset = 0;
	}
	if (limits_written && css_length_relative(&saved_style_maximum)) {
		written->max_height.unit = CSS_UNIT_PX;
		written->max_height.value = layout_to_px(block_resolve(&saved_style_maximum, saved_containing_height));
		written->max_height.offset = 0;
	} else if (limits_written && saved_style_maximum.unit == CSS_UNIT_STRETCH && stretch_height_definite) {
		written->max_height.unit = CSS_UNIT_PX;
		written->max_height.value = layout_to_px(layout_stretch_height(box, saved_containing_height) + sizing);
		written->max_height.offset = 0;
	}

	/* A box that starts a formatting context lays its content out in it; another moves the origin to its content box. */
	saved_x = tree->origin_x;
	saved_y = tree->origin_y;
	own_context = layout_owns_context(box);
	if (own_context) {
		layout_context_begin(tree, &context, &floats);
	} else {
		tree->origin_x += box->margin[CSS_LEFT] + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
		tree->origin_y += box->border[CSS_TOP] + box->padding[CSS_TOP];
	}

	/* The floats its content is laid out beside were there before the box's own. */
	box->floats_before = layout_floats_count(tree);

	/* A fieldset's rendered legend is laid out apart, and is not there for the content. */
	error = 0;
	legend_shift = 0;
	legend = layout_rendered_legend(box);
	if (legend != NULL) {
		error = block_layout_legend(tree, box, legend);
		legend->out_of_flow = 1;
	}

	/* What the legend takes below the top border leaves less content height for the fieldset's inner box. */
	if (error == 0 && legend != NULL) {
		legend_shift = block_legend_shift(box, legend);
		if (legend_shift > 0 && height_definite) {
			legend_avail = specified_height - legend_shift;
			if (legend_avail < 0)
				legend_avail = 0;
			if (tree->containing_height_definite)
				tree->containing_height = legend_avail;
			if (written == NULL) {
				written = layout_style_w(tree, box);
				if (written == NULL)
					error = ENOMEM;
			}
			if (error == 0) {
				written->height.unit = CSS_UNIT_PX;
				written->height.value = layout_to_px(legend_avail + sizing);
				written->height.offset = 0;
			}
		} else if (legend_shift > 0 && !height_definite &&
		    (box->style->min_height.unit == CSS_UNIT_PX || box->style->max_height.unit == CSS_UNIT_PX)) {
			if (written == NULL) {
				written = layout_style_w(tree, box);
				if (written == NULL)
					error = ENOMEM;
			}
			if (error == 0) {
				limits_written = 1;
				if (written->min_height.unit == CSS_UNIT_PX) {
					legend_avail = layout_from_px(written->min_height.value) - legend_shift;
					if (legend_avail < sizing)
						legend_avail = sizing;
					written->min_height.value = layout_to_px(legend_avail);
				}
				if (written->max_height.unit == CSS_UNIT_PX) {
					legend_avail = layout_from_px(written->max_height.value) - legend_shift;
					if (legend_avail < sizing)
						legend_avail = sizing;
					written->max_height.value = layout_to_px(legend_avail);
				}
			}
		}
	}

	/*
	 * The height may be held by a limit of the content's height (not that of a box whose ratio, containment or columns say what
	 * its content comes to; a grid's rows share the set height before a maximum looks at them).
	 */
	intrinsic_minimum = 0;
	intrinsic_maximum = 0;
	if ((!height_definite || saved_style_height.unit != CSS_UNIT_AUTO) && !table && !box->replaced && !layout_multicol_wanted(box) &&
	    (layout_containment(box) & 1U) == 0) {
		intrinsic_minimum = block_intrinsic_limit(&saved_style_minimum);
		intrinsic_maximum = block_intrinsic_limit(&saved_style_maximum) &&
		    box->style->display != CSS_DISPLAY_GRID && box->style->display != CSS_DISPLAY_INLINE_GRID;
	}

	/* A flex or a grid container of a set height finds its content's height first, and shares the height it comes to. */
	if (error == 0 && ratio_shares && height_definite && legend == NULL && (intrinsic_minimum || intrinsic_maximum)) {
		if (written == NULL)
			written = layout_style_w(tree, box);
		error = ENOMEM;
		if (written != NULL) {
			written->height.unit = CSS_UNIT_AUTO;
			tree->containing_height_definite = 0;
			error = block_content(tree, box, containing_width);
			if (intrinsic_maximum && specified_height > box->height)
				specified_height = box->height;
			if (intrinsic_minimum && specified_height < box->height)
				specified_height = box->height;
			written->height.unit = CSS_UNIT_PX;
			written->height.value = layout_to_px(specified_height + sizing);
			written->height.offset = 0;
			tree->containing_height = specified_height;
			tree->containing_height_definite = !box->height_indefinite || box->style->aspect_ratio > 0.0f;
		}
	}

	/* The content; a formatting context of its own holds its floats too. */
	if (error == 0)
		error = block_content(tree, box, containing_width);

	/*
	 * A flex or a grid container shares out the height its ratio gives as a
	 * height of its own, once its content turns out to be no taller.
	 */
	if (error == 0 && ratio_shares && ratio_inside >= 0 && ratio_inside > box->height) {
		if (written == NULL)
			written = layout_style_w(tree, box);
		error = ENOMEM;
		if (written != NULL) {
			written->height.unit = CSS_UNIT_PX;
			written->height.value = layout_to_px(ratio_inside + sizing);
			written->height.offset = 0;
			tree->containing_height = ratio_inside;
			tree->containing_height_definite = 1;
			error = block_content(tree, box, containing_width);
		}
	}
	if (legend != NULL)
		legend->out_of_flow = 0;

	/* A box its line clamp cut does not grow to hold the floats in it; a box with columns has the columns' height, floats and all. */
	if (error == 0 && own_context && !box->clamped && !layout_multicol_wanted(box)) {
		height = layout_floats_bottom(tree);
		if (height > box->height)
			box->height = height;
	}

	/* The formatting context and the origin are the caller's again. */
	if (own_context)
		layout_context_end(tree, &context);
	tree->origin_x = saved_x;
	tree->origin_y = saved_y;
	tree->containing_height = saved_containing_height;
	tree->containing_height_definite = saved_height_definite;
	if (written != NULL)
		written->height = saved_style_height;
	if (limits_written) {
		written->min_height = saved_style_minimum;
		written->max_height = saved_style_maximum;
	}

	/* Propagates a content that could not be laid out. */
	if (error != 0)
		return error;

	/* The rendered legend sits on the top border, and moves the content down. */
	if (legend != NULL)
		block_place_legend(box, legend);

	/* What the box aligns is its content itself, whatever size containment says of it. */
	aligned_height = box->height;

	/* Size containment lays the box out as if it had no content, of the height contain-intrinsic-height gives. */
	if ((layout_containment(box) & 1U) != 0 && !height_definite && !box->replaced)
		box->height = layout_contained_size(box, 1);

	/* An outside-marker list item with no laid-out lines takes at least one line height so consecutive markers do not overlap. */
	if (box->style->display == CSS_DISPLAY_LIST_ITEM &&
	    layout_has_marker(box) &&
	    !box->style->list_style_inside &&
	    (layout_containment(box) & 1U) == 0 &&
	    !block_has_descendant_line(box, 0)) {
		height = block_marker_line_height(tree, box);
		if (height > box->height)
			box->height = height;
	}

	/* An explicit height replaces the content's. */
	content_height = box->height;
	if (height_definite) {
		box->height = specified_height;
	}

	/* The root and the body of a quirks-mode document are never shorter than the room. */
	if (box->height < fill_height)
		box->height = fill_height;

	/* An aspect-ratio height is the least a box that shows its overflow has. */
	if (ratio_floor && box->height < ratio_height)
		box->height = ratio_height;

	/* max-height lowers a taller box before min-height, which wins when the constraints conflict. */
	if (box->style->max_height.unit == CSS_UNIT_PX ||
	    (css_length_relative(&box->style->max_height) && saved_height_definite)) {
		basis = 0;
		if (css_length_relative(&box->style->max_height))
			basis = saved_containing_height;
		height = block_resolve(&box->style->max_height, basis) - sizing;
		if (height < 0)
			height = 0;
		if (box->height > height)
			box->height = height;
	} else if (box->style->max_height.unit == CSS_UNIT_STRETCH && stretch_height_definite) {
		height = layout_stretch_height(box, saved_containing_height);
		if (box->height > height)
			box->height = height;
	} else if (intrinsic_maximum && (!ratio_shares || !height_definite) && box->height > content_height) {
		box->height = content_height;
	}

	/* min-height raises a shorter box, including one lowered by a smaller max-height. */
	if (box->style->min_height.unit == CSS_UNIT_PX ||
	    (css_length_relative(&box->style->min_height) && saved_height_definite)) {
		basis = 0;
		if (css_length_relative(&box->style->min_height))
			basis = saved_containing_height;
		height = block_resolve(&box->style->min_height, basis) - sizing;
		if (box->height < height)
			box->height = height;
	} else if (box->style->min_height.unit == CSS_UNIT_STRETCH && stretch_height_definite) {
		height = layout_stretch_height(box, saved_containing_height);
		if (box->height < height)
			box->height = height;
	} else if (intrinsic_minimum && (!ratio_shares || !height_definite) && box->height < content_height) {
		box->height = content_height;
	}

	/* A table is never shorter than its rows and captions, whatever its height and maximum say. */
	if (table && box->height < content_height)
		box->height = content_height;

	/* A <button> centers its content in the height it was given beyond it, and a block container aligns its own; a grid or a flex one has aligned it already. */
	if (!ratio_shares)
		layout_place_content(box, aligned_height);

	/* What the layout was made with, for a later tree to take the content as it is. */
	layout_reuse_record(tree, box, containing_width, room, own_context, floats_before);

	/* Succeeded: the box has its size. */
	return 0;
}

/* Tells whether a minimum or a maximum height is one of the content's height: in the block axis all three keywords are the height auto gives. */
static int
block_intrinsic_limit(
	const struct css_length *limit)
{
	return limit->unit == CSS_UNIT_MIN_CONTENT || limit->unit == CSS_UNIT_MAX_CONTENT || limit->unit == CSS_UNIT_FIT_CONTENT;
}

/*
 * Ends the layout records of a box that is laid out for a measurement, and of the boxes it is in: a box measured by its
 * children (position_composed_width) is not laid out itself, and its content is not what its record is of any more.
 * One above that is being laid out records its own again.
 */
static void
block_measured(
	const struct layout_tree *tree,
	struct layout_box *box)
{
	const struct layout_box *root;

	/* What is above a task's box is not the task's to write: its container is being laid out. */
	root = NULL;
	if (tree->task != NULL)
		root = tree->task->root;
	for (; box != NULL; box = box->parent) {
		box->reuse_recorded = 0;

		/* A box out of the flow is laid out again after what holds it. */
		if (box->out_of_flow || box == root)
			break;
	}
}

/* Finds a fieldset's rendered legend: its first legend child in the flow, wherever it is among its children (NULL for none). */
struct layout_box *
layout_rendered_legend(
	const struct layout_box *box)
{
	struct layout_box *child;
	int legend;

	/* Only a fieldset with blocks inside. */
	if (!block_is_fieldset(box) || box->children_inline)
		return NULL;

	/* The first of its children in the flow that is a legend; one styled as a float is an item of a flex or grid fieldset, not its legend. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->style->float_side != CSS_FLOAT_NONE)
			continue;
		legend = block_is_legend(child);
		if (legend)
			return child;
	}
	return NULL;
}

/* Lays out a fieldset's rendered legend, as wide as its content, and places it across: by its auto margins, or by its text's alignment. */
static int
block_layout_legend(
	struct layout_tree *tree,
	struct layout_box *box,
	struct layout_box *legend)
{
	const struct css_style *style;
	layout_unit outer;
	layout_unit room;
	int right;
	int center;
	int error;

	/* As wide as its content, unless it has a width. */
	error = layout_shrink_to_fit(tree, legend, box->width);
	if (error != 0)
		return error;

	/* The side it stands at: the one an auto margin leaves, or its text's (the start one in the fieldset's direction). */
	style = legend->style;
	center = style->text_align == CSS_TEXT_ALIGN_CENTER;
	right = style->text_align == CSS_TEXT_ALIGN_RIGHT ||
	    (style->text_align == CSS_TEXT_ALIGN_END && box->style->direction != CSS_DIRECTION_RTL) ||
	    ((style->text_align == CSS_TEXT_ALIGN_START || style->text_align == CSS_TEXT_ALIGN_JUSTIFY) && box->style->direction == CSS_DIRECTION_RTL);
	if (style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO || style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO) {
		center = style->margin[CSS_LEFT].unit == style->margin[CSS_RIGHT].unit;
		right = style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO;
		if (style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO)
			legend->margin[CSS_LEFT] = 0;
		if (style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO)
			legend->margin[CSS_RIGHT] = 0;
	}

	/* The room beside its margin box goes to the other side, or to both. */
	outer = legend->border[CSS_LEFT] + legend->padding[CSS_LEFT] + legend->width + legend->padding[CSS_RIGHT] + legend->border[CSS_RIGHT];
	room = box->width - legend->margin[CSS_LEFT] - outer - legend->margin[CSS_RIGHT];
	if (center)
		room = room > 0 ? room / 2 : 0;
	else if (!right)
		room = 0;
	legend->x = legend->margin[CSS_LEFT] + room;
	return 0;
}

/* Reports how far a fieldset's rendered legend extends below the fieldset's top border. */
static layout_unit
block_legend_shift(
	const struct layout_box *box,
	const struct layout_box *legend)
{
	layout_unit border;
	layout_unit height;
	layout_unit top;
	layout_unit shift;

	/* The legend is centered on a taller border, or starts at the top of a shorter one. */
	border = box->border[CSS_TOP];
	height = block_outer_height(legend);
	top = border > height ? (border - height) / 2 : 0;
	shift = top + height + legend->margin[CSS_BOTTOM] - border;
	if (shift < 0)
		shift = 0;

	/* Succeeded: reports the vertical overhang into the fieldset's content area. */
	return shift;
}

/* Reports the vertical overhang of a fieldset's rendered legend below its top border. */
layout_unit
layout_legend_shift(
	const struct layout_box *box)
{
	const struct layout_box *legend;

	/* Only a fieldset with a rendered legend shifts its content below the top border. */
	legend = layout_rendered_legend(box);
	if (legend == NULL)
		return 0;
	return block_legend_shift(box, legend);
}

/*
 * Puts a fieldset's rendered legend on its top border: its border box is
 * centered on a border that is taller, and starts with one that is not.
 * The content starts below the taller of the border and the legend with
 * its bottom margin (its top margin moves nothing).
 */
static void
block_place_legend(
	struct layout_box *box,
	struct layout_box *legend)
{
	struct layout_box *child;
	layout_unit border;
	layout_unit height;
	layout_unit top;
	layout_unit shift;

	/* The legend from the top of the fieldset's border box. */
	border = box->border[CSS_TOP];
	height = block_outer_height(legend);
	top = border > height ? (border - height) / 2 : 0;
	legend->y = top - border - box->padding[CSS_TOP];

	/* What the legend takes below the border moves the content down. */
	shift = block_legend_shift(box, legend);
	if (shift <= 0)
		return;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child == legend)
			continue;
		if (child->out_of_flow) {
			child->static_y += shift;
			if (child->cb_set && !child->area_from_anchor) {
				if (!child->cb_top_auto)
					child->cb_top += shift;
				if (!child->cb_bottom_auto)
					child->cb_bottom += shift;
			}
		} else {
			child->y += shift;
		}
	}
	box->height += shift;
}

/*
 * Reports how a block container's content is aligned down its content box, as
 * the vertical-align that says the same: a cell's own vertical-align or the
 * align-content declared, and -1 when the box declares none or is no block
 * container.  The content is one piece, so each way of sharing the space
 * among pieces is the position it falls back to.
 */
int
layout_content_valign(
	const struct layout_box *box)
{
	const struct css_style *style;
	int split;

	/* The initial normal is kept as a stretch that was not declared. */
	style = box->style;
	if (style->align_content == CSS_ALIGN_NORMAL ||
	    (style->align_content == CSS_ALIGN_STRETCH && (style->flex_keywords & CSS_FLEX_CONTENT_STRETCH) == 0U))
		return style->display == CSS_DISPLAY_TABLE_CELL ? style->vertical_align : -1;

	/* A flex container, a grid and a table share their space themselves; an inline cut around its blocks is no block container. */
	split = layout_inline_split(box);
	if (box->kind != LAYOUT_BLOCK || box->replaced || split || style->math || style->ruby != 0)
		return -1;
	if (style->display != CSS_DISPLAY_BLOCK && style->display != CSS_DISPLAY_INLINE_BLOCK && style->display != CSS_DISPLAY_LIST_ITEM &&
	    style->display != CSS_DISPLAY_TABLE_CELL && style->display != CSS_DISPLAY_TABLE_CAPTION && style->display != CSS_DISPLAY_INLINE)
		return -1;

	/* The position, or the one the space around the only piece makes; a last baseline falls back to the end. */
	if (style->align_content == CSS_ALIGN_CENTER || style->align_content == CSS_ALIGN_SPACE_AROUND || style->align_content == CSS_ALIGN_SPACE_EVENLY)
		return CSS_VALIGN_MIDDLE;
	if (style->align_content == CSS_ALIGN_END || (style->align_content == CSS_ALIGN_BASELINE && (style->last_baselines & 2U) != 0U))
		return CSS_VALIGN_BOTTOM;
	if (style->align_content == CSS_ALIGN_BASELINE)
		return CSS_VALIGN_BASELINE;
	return CSS_VALIGN_TOP;
}

/*
 * Centers a <button>'s content vertically: a button is taller than its
 * content when it has a height or a min-height, and its content (the in-flow
 * children and the lines) sits in the middle of the room, not at the top.
 * Another block container's content is placed by its align-content; one taller
 * than the box stays at the start unless the alignment is unsafe.
 */
void
layout_place_content(
	struct layout_box *box,
	layout_unit content_height)
{
	const struct layout_box *legend;
	struct layout_box *child;
	layout_unit shift;
	size_t index;
	int button;
	int align;

	/* A button's content is in the middle whatever it declares; a cell is aligned in its rows by the table. */
	button = block_is_button(box);
	align = button ? CSS_VALIGN_MIDDLE : layout_content_valign(box);
	if (align != CSS_VALIGN_MIDDLE && align != CSS_VALIGN_BOTTOM)
		return;
	if (!button && box->style->display == CSS_DISPLAY_TABLE_CELL)
		return;

	/* The room over the content, or what the content is taller by (which only an unsafe alignment puts above the box). */
	shift = box->height - content_height;
	if (shift <= 0 && (button || (box->style->flex_keywords & (2U << 16)) == 0U))
		return;
	if (align == CSS_VALIGN_MIDDLE)
		shift /= 2;

	/* The static position of a box out of the flow on no line is found again later, and moves with the content then. */
	box->content_shift += shift;

	/* A fieldset's legend stays on the border. */
	legend = layout_rendered_legend(box);

	/* The lines, the in-flow children, and the static positions of the others. */
	for (index = 0; index < box->line_count; index++)
		box->lines[index].y += shift;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child == legend)
			continue;
		if (child->out_of_flow) {
			/* One a grid or a flex container aligns in the button's whole box has its place there already. */
			if (!child->static_fills_parent && !child->static_fills_cb)
				child->static_y += shift;
			continue;
		}
		child->y += shift;

		/* An inline box's own place is its lines', but what stands inside it is placed from the button. */
		if (child->kind == LAYOUT_INLINE)
			layout_shift_inline_content(child, shift);
	}
}

/*
 * Moves down the floats and the inline blocks inside an inline box, however
 * deep in inline boxes they are: they are placed from the block that holds the
 * lines, and move when its lines do.  A box out of the flow is left, as its
 * static position is found from the lines later.
 */
void
layout_shift_inline_content(
	struct layout_box *box,
	layout_unit shift)
{
	struct layout_box *child;

	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;

		/* One placed from the block carries its own content with it; another inline box is searched through. */
		if (child->floating != CSS_FLOAT_NONE || child->atomic || child->svg_foreign)
			child->y += shift;
		else if (child->kind == LAYOUT_INLINE)
			layout_shift_inline_content(child, shift);
	}
}

/* Tells whether a box is the root, or the body in the flow, of a quirks-mode document, of an auto height: it fills the room it is in. */
static int
block_quirk_fills(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_box *parent;
	const struct dom_node *above;
	int body;
	int root;
	int kind;

	/* A block of an auto height in the flow, of an element in quirks mode, where the room is known. */
	if (tree->document == NULL || tree->document->quirks != DOM_QUIRKS || !tree->containing_height_definite)
		return 0;
	if (box->style->height.unit != CSS_UNIT_AUTO || box->node == NULL || box->floating != CSS_FLOAT_NONE || box->out_of_flow)
		return 0;
	if (box->style->position == CSS_POSITION_ABSOLUTE || box->style->position == CSS_POSITION_FIXED)
		return 0;

	/* A table is as high as its rows. */
	kind = box->style->display;
	if (kind == CSS_DISPLAY_TABLE)
		return 0;

	/* The root element of the document. */
	above = box->node->parent;
	root = above != NULL && above->type == DOM_DOCUMENT;
	if (root)
		return 1;

	/* The body, a block of the root. */
	parent = box->parent;
	if (parent == NULL || parent->node == NULL || kind == CSS_DISPLAY_INLINE_BLOCK)
		return 0;
	above = parent->node->parent;
	if (above == NULL || above->type != DOM_DOCUMENT)
		return 0;
	body = dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_BODY);

	/* Reports whether it is the body. */
	return body;
}

/* Finds the content height a box that fills the room has: the room less its margins, kept within its limits. */
static layout_unit
block_quirk_room(
	const struct layout_box *box,
	layout_unit containing_height,
	layout_unit sizing)
{
	const struct css_style *style;
	layout_unit room;
	layout_unit limit;
	int relative;

	/* The limits are of the box the sizing names, so the frame is taken off a content-box one before them. */
	style = box->style;
	room = containing_height - box->margin[CSS_TOP] - box->margin[CSS_BOTTOM];
	if (style->box_sizing != CSS_BOX_SIZING_BORDER)
		room -= box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* max-height lowers it, then min-height raises it. */
	relative = css_length_relative(&style->max_height);
	if (style->max_height.unit == CSS_UNIT_PX || relative) {
		limit = block_resolve(&style->max_height, containing_height);
		if (room > limit)
			room = limit;
	}
	relative = css_length_relative(&style->min_height);
	if (style->min_height.unit == CSS_UNIT_PX || relative) {
		limit = block_resolve(&style->min_height, containing_height);
		if (room < limit)
			room = limit;
	}
	room -= sizing;
	if (room < 0)
		room = 0;

	/* Succeeded: the height it fills. */
	return room;
}

/*
 * Tells whether a box of an auto height is looked through, in quirks mode, for the height the percentages inside it are of: a
 * block in the flow or a float, but not a cell, a table, a flex or a grid container, or one with columns.
 */
static int
block_quirk_passes(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int kind;

	if (tree->document == NULL || tree->document->quirks != DOM_QUIRKS)
		return 0;
	if (box->style->height.unit != CSS_UNIT_AUTO || box->out_of_flow || box->replaced)
		return 0;
	if (layout_multicol_wanted(box))
		return 0;
	kind = box->style->display;
	return kind == CSS_DISPLAY_BLOCK || kind == CSS_DISPLAY_INLINE_BLOCK || kind == CSS_DISPLAY_LIST_ITEM;
}

/*
 * Tells whether the height a box's ratio gives is a floor that its content
 * may exceed, and not a definite height: for a box with an automatic minimum,
 * and while the width of its content is measured, since the ratio then only
 * has the room of the measurement to work from.
 */
static int
block_ratio_floor(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int measures;

	/* A box that does not scroll, and has no minimum of its own. */
	if (box->style->min_height.unit == CSS_UNIT_AUTO &&
	    (box->style->overflow_x == CSS_OVERFLOW_VISIBLE || box->style->overflow_x == CSS_OVERFLOW_CLIP) &&
	    (box->style->overflow_y == CSS_OVERFLOW_VISIBLE || box->style->overflow_y == CSS_OVERFLOW_CLIP))
		return 1;

	/* The room of a measurement, which only a width that follows from it takes. */
	if (box->style->width.unit != CSS_UNIT_AUTO && !css_length_relative(&box->style->width))
		return 0;
	measures = layout_measures_widths(tree);
	return measures;
}

/* Tells whether a box is a block in the flow of a box that lays its children as blocks (not out of flow, floated, inline, or a flex or grid item). */
static int
block_in_flow_of_block(
	const struct layout_box *box)
{
	int display;

	/* A box in the flow of a block container. */
	if (box->out_of_flow || box->floating != CSS_FLOAT_NONE || box->atomic)
		return 0;
	if (box->parent == NULL || box->parent->kind != LAYOUT_BLOCK)
		return 0;

	/* Not an item of a flex or grid container. */
	display = box->parent->style->display;
	if (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* Succeeded: a block in a block's flow. */
	return 1;
}

/*
 * Finds the narrowest width a box may take from the ratio and its definite
 * height: the content's narrowest where that is the automatic minimum (-1
 * when the ratio gives no width).  It lays the box out to measure it, so it
 * is asked before the layout of the box writes anything.
 */
static int
block_ratio_minimum(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit *least)
{
	int carried;
	int error;

	/* The width the ratio carries over, the frame resolved for it. */
	*least = -1;
	layout_box_model(box, containing_width);
	carried = layout_carried_width(tree, box, least);
	if (!carried)
		return 0;

	/* Raised to the content's narrowest. */
	error = layout_ratio_floor(tree, box, least);
	return error;
}

/*
 * Lays out a box whose width is an intrinsic size: its
 * content's width without a limit (max-content), with a line at every
 * opportunity (min-content), or the room between them the containing
 * block leaves (fit-content), then the box at that width as if it had
 * been given in pixels (its style keeps the keyword).  beside is what the
 * floats beside it leave of the containing block's width.
 */
static int
block_intrinsic(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit beside)
{
	struct css_style *style;
	struct css_length width;
	layout_unit most;
	layout_unit least;
	layout_unit room;
	layout_unit used;
	int carried;
	int error;

	/* The box's own copy of the style. */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	width = style->width;

	/* A width the ratio gives is the same for each keyword, and no narrower than the content of a box that shows its overflow. */
	layout_box_model(box, containing_width);
	carried = layout_carried_width(tree, box, &most);
	if (carried) {
		error = layout_ratio_floor(tree, box, &most);
		if (error != 0)
			return error;
		least = most;
	} else if (width.unit == CSS_UNIT_MAX_CONTENT) {
		least = 0;
		error = layout_content_widths(tree, box, &most, NULL);
		if (error != 0)
			return error;
	} else {
		/* The widest word too, for min-content and fit-content: the content laid out as narrow as it goes. */
		error = layout_content_widths(tree, box, &most, &least);
		if (error != 0)
			return error;
	}

	/* The width: max-content, min-content, or the room clamped between them. */
	used = most;
	if (width.unit == CSS_UNIT_MIN_CONTENT)
		used = least;
	if (width.unit == CSS_UNIT_FIT_CONTENT) {
		layout_box_model(box, containing_width);
		room = block_clamp_unit((int64_t)beside - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT] -
		    box->border[CSS_LEFT] - box->padding[CSS_LEFT] - box->padding[CSS_RIGHT] - box->border[CSS_RIGHT]);
		used = room;
		if (used > most)
			used = most;
		if (used < least)
			used = least;
	}

	/* The box at that content width (its borders and paddings outside it). */
	style->width.unit = CSS_UNIT_PX;
	style->width.value = layout_to_px(used);
	style->width.offset = 0;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
		layout_box_model(box, containing_width);
		style->width.value = layout_to_px(used + box->border[CSS_LEFT] + box->padding[CSS_LEFT] +
		    box->padding[CSS_RIGHT] + box->border[CSS_RIGHT]);
	}

	/* The layout at that width, the style's keyword put back after it. */
	error = layout_block_beside(tree, box, containing_width, beside);
	style->width = width;
	if (error != 0)
		return error;

	/* Succeeded: the box has its intrinsic width. */
	return 0;
}

/* Lays a box out with its intrinsic-keyword min-width (or max-width) replaced by the pixels the keyword stands for. */
static int
block_limit_intrinsic(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit beside,
	int maximum)
{
	struct css_style *style;
	struct css_length *field;
	struct css_length minimum;
	layout_unit most;
	layout_unit least;
	layout_unit room;
	layout_unit used;
	int error;

	/* The box's own copy of the style. */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	field = maximum ? &style->max_width : &style->min_width;
	minimum = *field;

	/* The widths of the content, the narrower one only when the keyword needs it. */
	layout_box_model(box, containing_width);
	least = 0;
	if (minimum.unit == CSS_UNIT_MAX_CONTENT)
		error = layout_content_widths(tree, box, &most, NULL);
	else
		error = layout_content_widths(tree, box, &most, &least);
	if (error != 0)
		return error;

	/* The width the keyword stands for. */
	used = most;
	if (minimum.unit == CSS_UNIT_MIN_CONTENT)
		used = least;
	layout_box_model(box, containing_width);
	if (minimum.unit == CSS_UNIT_FIT_CONTENT) {
		room = block_clamp_unit((int64_t)beside - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT] -
		    box->border[CSS_LEFT] - box->padding[CSS_LEFT] - box->padding[CSS_RIGHT] - box->border[CSS_RIGHT]);
		used = room;
		if (used > most)
			used = most;
		if (used < least)
			used = least;
	}
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		used += box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];

	/* The layout with that limit, the keyword put back after it. */
	field->unit = CSS_UNIT_PX;
	field->value = layout_to_px(used);
	field->offset = 0;
	error = layout_block_beside(tree, box, containing_width, beside);
	*field = minimum;
	return error;
}

/* Tells whether a box is an HTML button's. */
static int
block_is_button(
	const struct layout_box *box)
{
	const struct dom_element *element;

	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BUTTON;
}

/*
 * Measures the least content width that a box with an intrinsic keyword for
 * its width can take beside floats: the width its ratio gives, the widest
 * line for max-content, or the widest word for min-content and fit-content.
 */
static int
block_keyword_needs(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit *needed)
{
	layout_unit most;
	int carried;
	int error;

	/* A width the ratio gives, no narrower than the content of a box that shows its overflow. */
	layout_box_model(box, containing_width);
	carried = layout_carried_width(tree, box, needed);
	if (carried) {
		error = layout_ratio_floor(tree, box, needed);
		return error;
	}

	/* The widths of the content, the narrower one only when the keyword needs it. */
	if (box->style->width.unit == CSS_UNIT_MAX_CONTENT)
		error = layout_content_widths(tree, box, needed, NULL);
	else
		error = layout_content_widths(tree, box, &most, needed);
	return error;
}

/*
 * Measures the narrowest border box of a box whose content makes its width
 * (a table, a button, a width of a keyword): its content's min-content width
 * (or its max-content one when its width is that) within its min-width and
 * max-width, and no less than a width it was given.  Zero for one that its
 * layout tells (coordinates of its own, a keyword as a limit).
 */
static int
block_needs(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit *needed)
{
	struct css_style *style;
	struct css_length width;
	layout_unit least;
	layout_unit limit;
	layout_unit frame;
	layout_unit outside;
	int keyword;
	int error;

	/* A box with coordinates of its own, or whose limit is its content's width. */
	*needed = 0;
	if (layout_logical_wanted(tree, box) || block_is_intrinsic(&box->style->min_width) || block_is_intrinsic(&box->style->max_width))
		return 0;

	/* The width a keyword names, or the content measured with an auto width, in the box's own copy of the style. */
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	width = style->width;
	keyword = block_is_intrinsic(&width);
	if (keyword) {
		error = block_keyword_needs(tree, box, containing_width, &least);
	} else {
		style->width.unit = CSS_UNIT_AUTO;
		error = layout_min_content(tree, box, &least);
		style->width = width;
	}
	if (error != 0)
		return error;

	/* The frame in its containing block, which a border-box length has in it. */
	layout_box_model(box, containing_width);
	frame = block_frame(box);
	outside = frame;
	if (style->box_sizing == CSS_BOX_SIZING_BORDER)
		outside = 0;

	/* The border box, no narrower than a width given, no wider than the max-width and no narrower than the min-width. */
	least += frame;
	if (width.unit == CSS_UNIT_PX || css_length_relative(&width)) {
		limit = block_resolve(&width, containing_width) + outside;
		if (least < limit)
			least = limit;
	}
	if (style->max_width.unit == CSS_UNIT_PX || css_length_relative(&style->max_width)) {
		limit = block_resolve(&style->max_width, containing_width) + outside;
		if (least > limit)
			least = limit;
	}
	if (style->min_width.unit == CSS_UNIT_PX || css_length_relative(&style->min_width)) {
		limit = block_resolve(&style->min_width, containing_width) + outside;
		if (least < limit)
			least = limit;
	}

	/* Succeeded: the border box's width. */
	*needed = least;
	return 0;
}

/* Tells whether a box is an HTML fieldset's. */
static int
block_is_fieldset(
	const struct layout_box *box)
{
	const struct dom_element *element;

	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_FIELDSET;
}

/* Tells whether a box is an HTML legend's. */
static int
block_is_legend(
	const struct layout_box *box)
{
	const struct dom_element *element;

	/* An element's box. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;

	/* Any other element. */
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_LEGEND)
		return 0;

	/* The box is a legend's. */
	return 1;
}

/*
 * Tells whether a box is the rendered legend of the fieldset it is in.
 *
 * The box itself is looked at first.  Finding the fieldset's legend goes
 * over the fieldset's children, so if every child asked for it, the layout
 * would take a time that grows with the square of their number.
 */
static int
block_is_rendered_legend(
	const struct layout_box *box)
{
	const struct layout_box *legend;
	int is_legend;

	/* Only a legend is rendered as one. */
	is_legend = block_is_legend(box);
	if (!is_legend || box->parent == NULL)
		return 0;

	/* Another legend of the fieldset may be the one, or the parent is no fieldset. */
	legend = layout_rendered_legend(box->parent);
	if (legend != box)
		return 0;

	/* The box is the one the fieldset's border goes around. */
	return 1;
}

/* Tells whether a width is one of the intrinsic keywords. */
static int
block_is_intrinsic(
	const struct css_length *length)
{
	/* max-content, min-content and fit-content. */
	if (length->unit == CSS_UNIT_MAX_CONTENT)
		return 1;
	if (length->unit == CSS_UNIT_MIN_CONTENT)
		return 1;
	if (length->unit == CSS_UNIT_FIT_CONTENT)
		return 1;

	/* Any other width. */
	return 0;
}

/*
 * Resolves a box's margins, borders and paddings against its containing
 * block's width.
 */
void
layout_box_model(
	struct layout_box *box,
	layout_unit containing_width)
{
	int side;

	/* A box cut around its blocks has no edges: its parts have them. */
	if (layout_inline_split(box)) {
		for (side = 0; side < 4; side++) {
			box->margin[side] = 0;
			box->padding[side] = 0;
			box->border[side] = 0;
		}
		return;
	}

	/* A percentage of the room a max-content width is measured in counts as zero. */
	if (containing_width >= LAYOUT_MEASURE_ROOM)
		containing_width = 0;

	/* Every side: percentages of the containing width, a padding below zero none, borders only where they are drawn. */
	for (side = 0; side < 4; side++) {
		box->margin[side] = block_resolve(&box->style->margin[side], containing_width);
		box->padding[side] = block_resolve(&box->style->padding[side], containing_width);
		if (box->padding[side] < 0)
			box->padding[side] = 0;
		box->border[side] = 0;
		if (box->style->border_style[side] != CSS_BORDER_NONE)
			box->border[side] = layout_from_px(box->style->border_width[side]);
	}

	/* A table whose borders collapse and its cells have half the borders as resolved; the table has no paddings. */
	if (box->collapsed != NULL && box->physical_style == NULL) {
		for (side = 0; side < 4; side++) {
			box->border[side] = box->collapsed->side[side].width / 2;
			if (box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE)
				box->padding[side] = 0;
		}
	}
}

/*
 * Shares what a sized box leaves of its containing block's width among
 * its auto horizontal margins: both center it, one takes it all (a
 * float's are zero).
 */
void
layout_auto_margins(
	struct layout_box *box,
	layout_unit containing_width)
{
	layout_unit room;
	int left_auto;
	int right_auto;
	int aligned;
	int across;
	int formula;
	int item;
	int rtl;

	/*
	 * Auto margins share what is left of a sized box: both center it, one
	 * takes it all (a float's and an inline block's are zero).
	 */
	left_auto = 0;
	if (box->style->margin[CSS_LEFT].unit == CSS_UNIT_AUTO && box->floating == CSS_FLOAT_NONE)
		left_auto = 1;
	right_auto = 0;
	if (box->style->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO && box->floating == CSS_FLOAT_NONE)
		right_auto = 1;

	/* A formula places its parts itself: theirs are zero too, and no alignment or direction moves them. */
	formula = 0;
	if (box->parent != NULL)
		formula = layout_math_wanted(box->parent);
	if (box->atomic || formula) {
		left_auto = 0;
		right_auto = 0;
	}

	/* A -webkit- alignment on the parent aligns the boxes of its flow (not a flex or grid container's items). */
	aligned = 0;
	if (box->parent != NULL && box->parent->style->text_align_webkit &&
	    box->parent->style->display != CSS_DISPLAY_FLEX &&
	    box->parent->style->display != CSS_DISPLAY_INLINE_FLEX &&
	    box->parent->style->display != CSS_DISPLAY_GRID &&
	    box->parent->style->display != CSS_DISPLAY_INLINE_GRID &&
	    box->floating == CSS_FLOAT_NONE && !box->atomic && !box->out_of_flow && !formula)
		aligned = 1;

	/* What such an alignment gave its margins before (a table's are shared again when its width changes) is not theirs. */
	if (aligned && box->style->margin[CSS_LEFT].unit == CSS_UNIT_PX)
		box->margin[CSS_LEFT] = layout_from_px(box->style->margin[CSS_LEFT].value);
	if (aligned && box->style->margin[CSS_RIGHT].unit == CSS_UNIT_PX)
		box->margin[CSS_RIGHT] = layout_from_px(box->style->margin[CSS_RIGHT].value);

	/* The room the sized box and its other margin leave, which the auto margins share: none when it is wider. */
	if (left_auto)
		box->margin[CSS_LEFT] = 0;
	if (right_auto)
		box->margin[CSS_RIGHT] = 0;

	/* These margins of a box laid out across its parent's lines have no room to share, and layout_logical gives it the others. */
	across = layout_logical_across(box);
	if (across)
		return;

	/* An orthogonal flex or grid item's room is shared by its container. */
	item = block_item_across(box);
	if (item)
		return;
	room = block_clamp_unit((int64_t)containing_width - box->margin[CSS_LEFT] - box->width - block_frame(box) -
	    box->margin[CSS_RIGHT]);
	if (room < 0) {
		room = 0;
		left_auto = 0;
		right_auto = 0;
	}

	/* A -webkit- alignment on the parent places a box that has no auto margin of its own. */
	if (aligned && !left_auto && !right_auto) {
		if (box->parent->style->text_align == CSS_TEXT_ALIGN_CENTER) {
			box->margin[CSS_LEFT] += room / 2;
			box->margin[CSS_RIGHT] += room - room / 2;
		} else if (box->parent->style->text_align == CSS_TEXT_ALIGN_RIGHT) {
			box->margin[CSS_LEFT] += room;
		}
		return;
	}

	/*
	 * Without an auto margin, a box in a right-to-left containing block
	 * keeps its right margin and the left one takes the rest (ws074-p073):
	 * the box stands at the right.  A flex or grid item's margins are its
	 * container's to give.
	 */
	rtl = 0;
	if (box->parent != NULL && box->parent->style->direction == CSS_DIRECTION_RTL)
		rtl = 1;

	/* The viewport around the root box has the root's direction. */
	if (box->parent == NULL)
		rtl = box->style->direction == CSS_DIRECTION_RTL;
	if (rtl && box->parent != NULL && (box->parent->style->display == CSS_DISPLAY_FLEX ||
	    box->parent->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->parent->style->display == CSS_DISPLAY_GRID ||
	    box->parent->style->display == CSS_DISPLAY_INLINE_GRID))
		rtl = 0;
	if (rtl && !left_auto && !right_auto && box->floating == CSS_FLOAT_NONE && !box->atomic && !box->out_of_flow && !formula) {
		box->margin[CSS_LEFT] = block_clamp_unit((int64_t)containing_width - box->width - block_frame(box) -
		    box->margin[CSS_RIGHT]);
		return;
	}

	/* The auto margins take the room. */
	if (left_auto && right_auto) {
		box->margin[CSS_LEFT] = room / 2;
		box->margin[CSS_RIGHT] = room - room / 2;
	} else if (left_auto) {
		box->margin[CSS_LEFT] = room;
	} else if (right_auto) {
		box->margin[CSS_RIGHT] = room;
	}
}

/*
 * Tells whether a box is an orthogonal item of a flex or grid container being laid out as the root of its own domain:
 * its container gives it its margins.
 */
static int
block_item_across(
	const struct layout_box *box)
{
	int display;
	int own;
	int outer;

	/* Only the root of a domain in the flow of a parent. */
	if (!box->logical_root || box->parent == NULL || box->out_of_flow)
		return 0;

	/* The parent is a flex or grid container. */
	display = box->parent->style->display;
	if (display != CSS_DISPLAY_FLEX && display != CSS_DISPLAY_INLINE_FLEX &&
	    display != CSS_DISPLAY_GRID && display != CSS_DISPLAY_INLINE_GRID)
		return 0;

	/* One of the two is vertical, and the other is not. */
	own = layout_physical_mode(box) == CSS_WRITING_HORIZONTAL_TB;
	outer = layout_physical_mode(box->parent) == CSS_WRITING_HORIZONTAL_TB;
	return own != outer;
}

/*
 * Tells the sides a box's own lines are trimmed at: those its ancestors hand
 * down, unless its border or padding stands between them, and its own.  Only
 * a block container trims lines of its own (a flex, grid or table container,
 * a box with columns and a fieldset do not).
 */
static unsigned char
block_trim_sides(
	const struct layout_box *box,
	unsigned char inherited)
{
	const struct dom_element *element;
	unsigned sides;
	int columned;
	int display;

	/* A float, a box out of the flow or an atomic one starts anew. */
	if (box->floating != CSS_FLOAT_NONE || box->out_of_flow || box->atomic)
		inherited = 0;

	/* Not for the containers that lay their content out otherwise. */
	display = box->style->display;
	if (display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX ||
	    display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID ||
	    display == CSS_DISPLAY_TABLE || display == CSS_DISPLAY_INLINE_TABLE)
		return 0;
	columned = layout_multicol_wanted(box);
	if (columned)
		return 0;
	if (box->node != NULL && box->node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)box->node;
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_FIELDSET)
			return 0;

		/* A button takes nothing from outside, only its own. */
		if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_BUTTON)
			inherited = 0;
	}

	/* Its own border or padding stands between its ancestors and its lines. */
	sides = inherited;
	if (box->border[CSS_TOP] != 0 || box->padding[CSS_TOP] != 0)
		sides &= ~(unsigned)CSS_TEXT_BOX_TRIM_START;
	if (box->border[CSS_BOTTOM] != 0 || box->padding[CSS_BOTTOM] != 0)
		sides &= ~(unsigned)CSS_TEXT_BOX_TRIM_END;

	/* Succeeded: the inherited sides left and the box's own. */
	sides |= (unsigned)box->style->text_box_trim;
	return (unsigned char)sides;
}

/* Finds the first and the last child of a box that are in its flow (NULL when none is). */
static void
block_trim_ends(
	const struct layout_box *box,
	const struct layout_box **first,
	const struct layout_box **last)
{
	const struct layout_box *child;

	/* One walk over the children, whatever is out of the flow among them. */
	*first = NULL;
	*last = NULL;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;
		if (*first == NULL)
			*first = child;
		*last = child;
	}
}

/* Lays out a block's content: lines of inline content, or the child blocks. */
static int
block_content(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width)
{
	struct layout_clamp clamp;
	struct layout_clamp *outer;
	unsigned char inherited;
	int columned;
	int error;

	/* The margins the content may collapse with. */
	box->collapsed_top = layout_margin_from(box->margin[CSS_TOP]);
	box->collapsed_bottom = layout_margin_from(box->margin[CSS_BOTTOM]);
	box->margins_apart = 0;
	box->content_shift = 0;

	/* What a line clamp cut before is shown again unless this layout cuts it. */
	box->clamp_line = 0;
	box->clamped = 0;

	/* The sides of text-box-trim its lines take; nothing within takes them but what block_children hands on. */
	inherited = tree->trim_inherited;
	box->trim = block_trim_sides(box, inherited);
	tree->trim_inherited = 0;

	/* The lines of a -webkit-box without a line clamp of its own are not counted by the clamp around it. */
	outer = tree->clamp;
	if (box->kind == LAYOUT_BLOCK && box->style->legacy_box == CSS_LEGACY_BOX_PLAIN)
		tree->clamp = NULL;

	/* A box with a line clamp counts the lines of its own formatting context (a box with columns does not clamp). */
	if (box->kind == LAYOUT_BLOCK && box->style->legacy_box == CSS_LEGACY_BOX_CLAMPS) {
		columned = layout_multicol_wanted(box);
		if (!columned) {
			memset(&clamp, 0, sizeof(clamp));
			clamp.root = box;
			clamp.left = box->style->line_clamp;
			tree->clamp = &clamp;
		}
	}

	/* The flex items, the grid items, the lines, or the children. */
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX) {
		error = layout_flex(tree, box);
	} else if (box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID) {
		error = layout_grid(tree, box);
	} else if (box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE) {
		error = layout_table(tree, box, containing_width);
	} else if (layout_multicol_wanted(box)) {
		error = block_columns(tree, box);
	} else if (layout_math_wanted(box)) {
		error = layout_math(tree, box);
	} else if (box->children_inline) {
		block_reset_inline_static(box);
		error = layout_inline(tree, box);
		if (error == 0)
			error = layout_math_token(tree, box);
	} else {
		error = block_children(tree, box);
	}

	/* The clamp around this box is the one again, and what it took from its ancestors, whatever became of the content. */
	tree->clamp = outer;
	tree->trim_inherited = inherited;

	/* Propagates a content that could not be laid out. */
	if (error != 0)
		return error;

	/* Succeeded: the content is laid out. */
	return 0;
}

/* Reports whether a box or any of its in-flow descendants holds at least one laid-out line. */
static int
block_has_descendant_line(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	int found;

	/* Guards against deep trees. */
	if (depth >= 64)
		return 0;

	/* Counts the box's own lines. */
	if (box->line_count != 0)
		return 1;

	/* Searches in-flow children in document order. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating != CSS_FLOAT_NONE)
			continue;
		found = block_has_descendant_line(child, depth + 1);
		if (found != 0)
			return 1;
	}

	/* Reports that no laid-out line exists in this subtree. */
	return 0;
}

/* Computes the one-line strut height of a list item's own style for an outside marker on a lineless item. */
static layout_unit
block_marker_line_height(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit total;

	/* Reads the strut extent from the list item's own font and line-height. */
	layout_strut(tree, box->style, &ascent, &descent, &above);
	total = above + (above - ascent) + descent;
	if (total < 0)
		total = 0;

	/* Reports the strut height. */
	return total;
}

/* Lays out the content of a box with columns: as a flow one column wide, which is then cut into the columns. */
static int
block_columns(
	struct layout_tree *tree,
	struct layout_box *box)
{
	layout_unit width;
	layout_unit column;
	layout_unit gap;
	int columns;
	int error;

	width = box->width;
	layout_multicol_uncut(box, 0);
	layout_multicol_geometry(box, width, &columns, &column, &gap);

	/* A share of the room a max-content width is measured in is no width either: the flow is measured in the whole of it. */
	box->width = column;
	if (tree->measuring != 0 && width >= LAYOUT_MEASURE_ROOM)
		box->width = width;

	/* The flow, and then the box's own width again. */
	tree->in_columns++;
	if (box->children_inline) {
		block_reset_inline_static(box);
		error = layout_inline(tree, box);
	} else {
		error = block_children(tree, box);
	}
	tree->in_columns--;
	box->width = width;
	if (error != 0)
		return error;
	return layout_multicol_cut(tree, box, width, columns, column, gap);
}

/*
 * Resolves a stretch content width within a definite available room.
 *
 * Margins, borders and paddings are subtracted regardless of box-sizing, and
 * the resulting content width is clamped to zero.
 */
layout_unit
layout_stretch_width(
	const struct layout_box *box,
	layout_unit room)
{
	layout_unit frame;
	layout_unit width;

	/* Subtracts the horizontal frame and margins from the available room. */
	frame = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	width = room - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT] - frame;
	if (width < 0)
		width = 0;

	/* Succeeded: reports the non-negative content width. */
	return width;
}

/*
 * Resolves a stretch content height within a definite containing height.
 *
 * Vertical margins that collapse through a non-BFC parent's borderless,
 * paddingless edge are not subtracted from the containing height.
 */
layout_unit
layout_stretch_height(
	const struct layout_box *box,
	layout_unit containing_height)
{
	layout_unit margin_top;
	layout_unit margin_bottom;
	layout_unit frame;
	layout_unit height;
	int parent_bfc;

	/* Starts from the box's resolved vertical margins. */
	margin_top = box->margin[CSS_TOP];
	margin_bottom = box->margin[CSS_BOTTOM];

	/* Excludes vertical margins that collapse with a non-BFC parent's edges. */
	if (!box->out_of_flow && box->floating == CSS_FLOAT_NONE && !box->atomic && box->parent != NULL) {
		parent_bfc = layout_owns_context(box->parent);
		if (!parent_bfc) {
			if (box->parent->border[CSS_TOP] == 0 && box->parent->padding[CSS_TOP] == 0)
				margin_top = 0;
			if (box->parent->border[CSS_BOTTOM] == 0 && box->parent->padding[CSS_BOTTOM] == 0)
				margin_bottom = 0;
		}
	}

	/* Subtracts the vertical frame and remaining margins, clamping at zero. */
	frame = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	height = containing_height - margin_top - margin_bottom - frame;
	if (height < 0)
		height = 0;

	/* Succeeded: reports the non-negative content height. */
	return height;
}

/*
 * Tells whether a box starts a block formatting context of its own (the root,
 * floats, boxes out of the flow, clipping boxes, inline blocks, cells, flex).
 */
int
layout_owns_context(
	const struct layout_box *box)
{
	int clips;
	int legend;

	/* The root, the root of a writing mode's domain, a replaced box, a float, a box out of the flow. */
	if (box->parent == NULL)
		return 1;
	if (box->replaced)
		return 1;
	if (box->logical_root)
		return 1;
	if (layout_physical_mode(box) != layout_physical_mode(box->parent))
		return 1;
	if (box->floating != CSS_FLOAT_NONE)
		return 1;
	if (box->out_of_flow)
		return 1;

	/* A box with layout or paint containment is the root of its own formatting context. */
	if ((layout_containment(box) & 6U) != 0)
		return 1;

	/* A box that clips its overflow and can be scrolled (overflow: clip makes no formatting context). */
	clips = layout_clips(box);
	if (clips &&
	    ((box->style->overflow_x != CSS_OVERFLOW_VISIBLE && box->style->overflow_x != CSS_OVERFLOW_CLIP) ||
	     (box->style->overflow_y != CSS_OVERFLOW_VISIBLE && box->style->overflow_y != CSS_OVERFLOW_CLIP)))
		return 1;

	/* The displays that make a formatting context (an inline block, a flow-root, and the table cells laid out as blocks in this pass). */
	if (box->atomic || box->style->math)
		return 1;
	if (box->style->display == CSS_DISPLAY_INLINE_BLOCK)
		return 1;
	if (box->style->display == CSS_DISPLAY_TABLE_CELL)
		return 1;
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX)
		return 1;
	if (box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID)
		return 1;
	if (box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE)
		return 1;
	if (box->style->display == CSS_DISPLAY_TABLE_CAPTION)
		return 1;
	if (box->style->display_root &&
	    (box->style->display == CSS_DISPLAY_BLOCK || box->style->display == CSS_DISPLAY_LIST_ITEM))
		return 1;

	/* A box with columns, and a block container that aligns its content. */
	if (layout_multicol_wanted(box) || layout_content_valign(box) >= 0)
		return 1;

	/* A button, a fieldset, whose rendered legend and content are its own, and a rendered legend. */
	if (block_is_button(box) || block_is_fieldset(box))
		return 1;
	legend = block_is_rendered_legend(box);
	if (legend)
		return 1;

	/* A flex or grid item. */
	if (box->parent->style->display == CSS_DISPLAY_FLEX || box->parent->style->display == CSS_DISPLAY_INLINE_FLEX)
		return 1;
	if (box->parent->style->display == CSS_DISPLAY_GRID ||
	    box->parent->style->display == CSS_DISPLAY_INLINE_GRID)
		return 1;

	/* A block in its parent's context. */
	return 0;
}

/* Resolves a computed length against the containing block's width (auto and none resolve to 0). */
static layout_unit
block_resolve(
	const struct css_length *length,
	layout_unit containing_width)
{
	layout_unit value;

	/* Pixels, a percentage of the width, or nothing. */
	value = 0;
	if (length->unit == CSS_UNIT_PX)
		value = layout_from_px(length->value);
	if (css_length_relative(length))
		value = layout_length_percent(containing_width, length);

	/* Reports the length. */
	return value;
}

/*
 * Whether a block's max-width is left out. While a box's max-content is
 * measured, an auto-width block in the flow is laid out at its own
 * max-content width; the contribution is then clamped by the min-width and
 * max-width in the measured width (position.c).
 */
static int
block_max_width_free(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int display;

	if (tree->max_content_level == 0 || tree->measuring != tree->max_content_level)
		return 0;
	if (box == tree->max_content_root || box->parent == NULL)
		return 0;
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB || box->physical_style != NULL)
		return 0;
	if (box->style->width.unit != CSS_UNIT_AUTO || box->replaced || box->out_of_flow || box->atomic ||
	    box->floating != CSS_FLOAT_NONE)
		return 0;
	if (box->style->display != CSS_DISPLAY_BLOCK && box->style->display != CSS_DISPLAY_LIST_ITEM)
		return 0;
	display = box->parent->style->display;
	if ((box->parent->kind != LAYOUT_BLOCK && display != CSS_DISPLAY_TABLE_CELL) || box->parent->children_inline)
		return 0;

	/* An item of a column flex container that does not wrap is a block in the flow of the container's width. */
	if ((display == CSS_DISPLAY_FLEX || display == CSS_DISPLAY_INLINE_FLEX) &&
	    (box->parent->style->flex_direction == CSS_FLEX_COLUMN || box->parent->style->flex_direction == CSS_FLEX_COLUMN_REVERSE) &&
	    box->parent->style->writing_mode == CSS_WRITING_HORIZONTAL_TB && box->parent->style->flex_wrap == CSS_FLEX_NOWRAP)
		return 1;
	if (display != CSS_DISPLAY_BLOCK && display != CSS_DISPLAY_INLINE_BLOCK && display != CSS_DISPLAY_LIST_ITEM &&
	    display != CSS_DISPLAY_TABLE_CELL && display != CSS_DISPLAY_TABLE_CAPTION)
		return 0;
	return 1;
}

/*
 * Computes a block's content width and its horizontal margins (auto margins
 * center a sized box).  An auto width and auto margins take the room, what
 * the floats beside the box leave of the containing block's width.  A width
 * an aspect-ratio gives is no narrower than least (-1: nothing), within the
 * limits as any width is.
 */
static void
block_width(
	const struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit room,
	int unlimited,
	layout_unit least)
{
	layout_unit frame;
	layout_unit limit;
	layout_unit width;
	layout_unit sizing;
	int cyclic;
	int carried;

	/* A percentage of the room a max-content width is measured in has no basis: the width is auto, and there are no limits. */
	cyclic = containing_width >= LAYOUT_MEASURE_ROOM;

	/* Neither has a maximum in the no room a narrowest width is measured in: a width the box has of its own is not cut by it. */
	if (tree->narrowest_level != 0 && tree->measuring == tree->narrowest_level && containing_width == 0 &&
	    (box->style->width.unit == CSS_UNIT_PX || layout_length_keyword(&box->style->width)) &&
	    (css_length_relative(&box->style->max_width) || box->style->max_width.unit == CSS_UNIT_STRETCH))
		unlimited = 1;

	/* The borders and paddings around the content. */
	frame = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];

	/*
	 * Under box-sizing: border-box the given widths size the border box, so
	 * the frame comes off them to give the content's.
	 */
	sizing = 0;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		sizing = frame;

	/* An auto width fills the containing block, unless an aspect-ratio makes it from a definite height. */
	carried = 0;
	if (box->style->width.unit == CSS_UNIT_AUTO ||
	    (cyclic && (css_length_relative(&box->style->width) || box->style->width.unit == CSS_UNIT_STRETCH)))
		carried = layout_carried_width(tree, box, &width);
	if (carried) {
		/* The ratio's width of the content, raised to the content's narrowest. */
		if (width < least)
			width = least;
	} else if (box->style->width.unit == CSS_UNIT_AUTO && box->style->aspect_ratio > 0.0f && box->style->height.unit == CSS_UNIT_PX) {
		layout_unit ratio_height;

		ratio_height = layout_from_px(box->style->height.value);
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER && box->style->aspect_auto) {
			ratio_height -= box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
			if (ratio_height < 0)
				ratio_height = 0;
			width = (layout_unit)((float)ratio_height * box->style->aspect_ratio);
		} else {
			width = (layout_unit)((float)ratio_height * box->style->aspect_ratio) - sizing;
		}
	} else if (box->style->width.unit == CSS_UNIT_STRETCH && !cyclic) {
		width = layout_stretch_width(box, room);
	} else if (box->style->width.unit == CSS_UNIT_AUTO ||
	    (cyclic && (css_length_relative(&box->style->width) || box->style->width.unit == CSS_UNIT_STRETCH))) {
		width = block_clamp_unit((int64_t)room - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT] - frame);

		/* The limits of its height limit it too, through the ratio (a measurement of the widest content goes without limits). */
		if (box->style->width.unit == CSS_UNIT_AUTO && tree->logical_mode == CSS_WRITING_HORIZONTAL_TB && containing_width < LAYOUT_MEASURE_ROOM)
			width = layout_carried_limits(box, tree->containing_height_definite ? tree->containing_height : -1, width);
	} else {
		width = block_resolve(&box->style->width, containing_width) - sizing;
	}

	/* min-width and max-width. */
	if (!unlimited && (box->style->max_width.unit == CSS_UNIT_PX || (css_length_relative(&box->style->max_width) && !cyclic))) {
		limit = block_resolve(&box->style->max_width, containing_width) - sizing;
		if (width > limit)
			width = limit;
	} else if (!unlimited && box->style->max_width.unit == CSS_UNIT_STRETCH && !cyclic) {
		limit = layout_stretch_width(box, room);
		if (width > limit)
			width = limit;
	}

	/* min-width wins over max-width, and no width is negative. */
	if (box->style->min_width.unit == CSS_UNIT_STRETCH) {
		limit = cyclic ? 0 : layout_stretch_width(box, room);
	} else {
		limit = block_resolve(&box->style->min_width, cyclic ? 0 : containing_width) - sizing;
	}
	if (width < limit)
		width = limit;
	if (width < 0)
		width = 0;
	box->width = width;

	/* Auto margins share what is left. */
	layout_auto_margins(box, room);
}

/* Holds a 64-bit block coordinate or size within the 32-bit layout_unit range. */
static layout_unit
block_clamp_unit(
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

/* Reports the width of a box's borders and paddings. */
static layout_unit
block_frame(
	const struct layout_box *box)
{
	/* Both sides'. */
	return box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
}

/* Tells whether block_width gives the width a box's layout ends with: its content does not widen or narrow it. */
static int
block_width_known(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct css_style *style;
	layout_unit carried;
	int floors;
	int definite;

	/* A picture, a table, a width or a limit made of the content, a box with coordinates of its own. */
	style = box->style;
	if (box->replaced)
		return 0;
	if (style->display == CSS_DISPLAY_TABLE || style->display == CSS_DISPLAY_INLINE_TABLE)
		return 0;
	if (block_is_intrinsic(&style->width) || block_is_intrinsic(&style->min_width) || block_is_intrinsic(&style->max_width))
		return 0;

	/*
	 * A width that an aspect-ratio carries over from a definite height may be raised to the content's narrowest, which
	 * only a layout measures.
	 */
	if (style->width.unit == CSS_UNIT_AUTO && style->aspect_ratio > 0.0f) {
		floors = layout_ratio_floors(box);
		definite = layout_carried_width(tree, box, &carried);
		if (floors && definite)
			return 0;
	}
	if (style->width.unit == CSS_UNIT_AUTO && block_is_button(box))
		return 0;
	if (layout_logical_wanted(tree, box))
		return 0;

	/* Any other. */
	return 1;
}

/*
 * Finds the room a box with a formatting context of its own has on a band
 * of its containing block.  Its margins are measured from the containing
 * block's edges, not from the floats: they overlap the floats beside it.
 */
static void
block_band(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit top,
	layout_unit bottom,
	layout_unit containing_width,
	struct block_room *room)
{
	layout_unit before;
	layout_unit after;
	layout_unit start;
	layout_unit end;
	int rtl;

	/* The band between the floats: without one, the containing block's. */
	layout_band_room(tree, top, bottom, containing_width, &room->left, &room->right, &room->until);
	rtl = box->parent->style->direction == CSS_DIRECTION_RTL;
	room->open = 0;
	if (room->left == 0 && room->right == containing_width)
		room->open = 1;

	/* A containing block without a width has no room to lose to a float at the other edge: the box stays at its start edge. */
	if (containing_width == 0 && ((rtl && room->right == 0) || (!rtl && room->left == 0)))
		room->open = 1;
	room->widest = containing_width;
	room->offset = 0;
	room->width = containing_width;
	if (room->open)
		return;

	/* What the margins (an auto one is none yet) leave of it. */
	before = block_resolve(&box->style->margin[CSS_LEFT], containing_width);
	after = block_resolve(&box->style->margin[CSS_RIGHT], containing_width);
	start = room->left;
	if (start < before)
		start = before;
	end = room->right;
	if (after > 0 && end > containing_width - after)
		end = containing_width - after;

	/* The margin box a box that fills the room has. */
	room->width = before + after;
	if (end > start)
		room->width += end - start;
	if (room->width < 0)
		room->width = 0;

	/* It stands at the start edge (the right one in a right-to-left block); a margin at the other edge gives way. */
	room->offset = start - before;
	if (rtl)
		room->offset = end + after - room->width;

	/* The widest border box there, which nothing is in the place floats of both sides take all of. */
	room->widest = room->right - room->left;
	if (room->widest < 0)
		room->widest = 0;
	if (room->right < room->left && room->left > 0 && room->right < containing_width)
		room->widest = -1;
	if (!rtl && room->right != containing_width && room->widest > room->right - start && start > room->left)
		room->widest = room->right - start;
	if (rtl && room->left != 0 && room->widest > end - room->left && end < room->right)
		room->widest = end - room->left;
}

/* Tells which entry of what a box was too tall with is of the layout being made (a measurement and a definite height have other rules). */
static int
block_tall_kind(
	const struct layout_tree *tree)
{
	int kind;

	/* A measurement or not, and a definite height or not. */
	kind = 0;
	if (tree->measuring != 0)
		kind += 2;
	if (tree->containing_height_definite)
		kind += 1;
	return kind;
}

/*
 * Reports how high a box is at least at a width, when an earlier try in this
 * pass found it too tall beside a float: its content is no lower at a width
 * no greater.  Zero when nothing tells.
 */
static layout_unit
block_least_height(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit width)
{
	const struct layout_tall *tall;
	int kind;

	/* Only what this pass found. */
	tall = box->tall;
	if (tall == NULL || tall->epoch != tree->memo_epoch)
		return 0;

	/* With the same height for its percentages. */
	kind = block_tall_kind(tree);
	if (tree->containing_height_definite && tall->kinds[kind].containing != tree->containing_height)
		return 0;

	/* At a greater width it may be lower, which only a box deep among such boxes gives up. */
	if (width > tall->kinds[kind].width && tree->beside_depth <= BLOCK_FLOAT_DEPTH)
		return 0;

	/* As high as it was. */
	return tall->kinds[kind].height;
}

/* Keeps the height of a box found too tall beside a float, for its later tries in this pass (block_least_height); without memory they are all made. */
static void
block_note_height(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit width,
	layout_unit height)
{
	struct layout_tall *tall;
	layout_unit known;
	int kind;

	/* The box's entries, none of which is of another pass. */
	if (box->tall == NULL) {
		box->tall = wb_arena_zalloc(&tree->arena, sizeof(*box->tall));
		if (box->tall == NULL)
			return;
	}
	tall = box->tall;
	if (tall->epoch != tree->memo_epoch) {
		memset(tall, 0, sizeof(*tall));
		tall->epoch = tree->memo_epoch;
	}

	/* The height at the greatest width tells the most; deep among such boxes, the greatest height does. */
	kind = block_tall_kind(tree);
	known = block_least_height(tree, box, 0);
	if (known > 0 && width < tall->kinds[kind].width && (tree->beside_depth <= BLOCK_FLOAT_DEPTH || height <= known))
		return;
	tall->kinds[kind].width = width;
	tall->kinds[kind].height = height;
	tall->kinds[kind].containing = tree->containing_height;
}

/*
 * Lays out a box with a formatting context of its own where it fits beside
 * the floats, as high as it does: from *top down, on a band as tall as the
 * box, at the width it has there.  Sets the box's x, and *top to the top of
 * the band.
 */
static int
block_beside_floats(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit containing_width,
	layout_unit *top)
{
	struct block_room room;
	layout_unit start;
	layout_unit bottom;
	layout_unit below;
	layout_unit needed;
	layout_unit width;
	layout_unit laid_width;
	layout_unit outer;
	layout_unit height;
	layout_unit least;
	layout_unit skipped;
	int unlimited;
	int measured;
	int known;
	int laid;
	int same;
	int fits;
	int exact;
	int steps;
	int error;

	/* Without a float beside it or below, the box has the containing block's width where it is. */
	start = *top;
	block_band(tree, box, start, start + 1, containing_width, &room);
	if (room.open && room.until == LAYOUT_BAND_ENDLESS) {
		error = layout_block_kept(tree, box, containing_width);
		box->x = box->margin[CSS_LEFT];
		return error;
	}

	/* One measured without any width goes nowhere. */
	measured = tree->measuring != 0 && containing_width == 0;

	/* The least width of a box that takes its width from its content. */
	known = block_width_known(tree, box);
	needed = 0;
	if (!known && !room.open && !measured && !box->replaced) {
		error = block_needs(tree, box, containing_width, &needed);
		if (error != 0)
			return error;
	}

	/* Every band and height the box is tried on. */
	unlimited = block_max_width_free(tree, box);
	laid = 0;
	laid_width = 0;
	skipped = -1;
	exact = 0;
	for (steps = 0;; steps++) {
		/* The width it has there (the room that makes it, when only its layout tells), and whether it was laid out as wide already. */
		width = room.width;
		if (known) {
			layout_box_model(box, containing_width);
			block_width(tree, box, containing_width, room.width, unlimited, -1);
			width = box->width;
			needed = width + block_frame(box);
		}
		same = laid && width == laid_width;
		fits = room.open || measured || needed <= room.widest;

		/* Its layout there, unless it is the one it has, or it is known to be too tall already. */
		least = 0;
		if (fits && !same) {
			if (!exact)
				least = block_least_height(tree, box, width);
			if (*top + least <= room.until)
				least = 0;
			if (least == 0) {
				tree->beside_depth++;
				error = layout_block_beside(tree, box, containing_width, room.width);
				tree->beside_depth--;
				if (error != 0)
					return error;
				laid = 1;
				laid_width = width;
			}
		}

		/* One laid out wider than the room is as narrow as it gets. */
		if (fits && least == 0) {
			outer = box->width + block_frame(box);
			if (!room.open && !measured && outer > room.widest) {
				needed = outer;
				fits = 0;
			}
		}

		/* It stays when no other float is beside its whole height; otherwise it is tried on a band as tall (past many tries, on all there is below). */
		if (fits) {
			height = least;
			if (least == 0) {
				height = block_outer_height(box);
				if (*top + height <= room.until) {
					/* One lower than a try left out had room for may have fit there after all: every try is made. */
					if (exact || height > skipped || tree->beside_depth > BLOCK_FLOAT_DEPTH)
						break;
					exact = 1;
					*top = start;
					block_band(tree, box, start, start + 1, containing_width, &room);
					continue;
				}
				block_note_height(tree, box, width, height);
			} else if (room.until - *top > skipped) {
				skipped = room.until - *top;
			}
			bottom = *top + height;
			below = layout_clearance(tree, CSS_CLEAR_BOTH);
			if (steps > BLOCK_FLOAT_STEPS && bottom < below)
				bottom = below;
			block_band(tree, box, *top, bottom, containing_width, &room);
			continue;
		}

		/* It goes below the next float to end (past many tries, below them all). */
		if (steps > BLOCK_FLOAT_STEPS)
			*top = layout_clearance(tree, CSS_CLEAR_BOTH);
		else
			*top = layout_below_float(tree, *top);
		block_band(tree, box, *top, *top + 1, containing_width, &room);
	}

	/* Succeeded: its margin box starts at the room's edge. */
	box->x = room.offset + box->margin[CSS_LEFT];
	return 0;
}

/* Resets the static position fields of a direct out-of-flow child of a block. */
static void
block_reset_static(
	const struct layout_box *box,
	struct layout_box *child,
	layout_unit y)
{
	child->static_x = 0;
	child->static_y = y;
	child->static_x_from_right = 0;
	if (box->style->direction == CSS_DIRECTION_RTL && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		/* In a right to left block the box would have started at the right edge. */
		child->static_x = box->width;
		child->static_x_from_right = 1;
	}
	child->static_x_area_width = 0;
	child->static_y_area_height = 0;
	child->static_x_align = CSS_ALIGN_AUTO;
	child->static_y_align = CSS_ALIGN_AUTO;
	child->static_x_align_from_right = 0;
	child->static_x_safe = 0;
	child->static_y_safe = 0;
}

/* Resets the static position fields of direct out-of-flow children before inline layout. */
static void
block_reset_inline_static(
	struct layout_box *box)
{
	struct layout_box *child;

	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			block_reset_static(box, child, 0);
	}
}

/*
 * Lays out a block's block children one under another, collapsing the
 * margins that meet.
 */
static int
block_children(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct layout_box *child;
	layout_unit cursor;
	struct layout_margin_collapse pending;
	struct layout_margin_collapse child_top;
	struct layout_margin_collapse child_bottom;
	struct layout_margin_collapse combined;
	struct layout_margin_collapse own_top;
	const struct layout_box *trim_first;
	const struct layout_box *trim_last;
	layout_unit resolved_top;
	layout_unit origin_x;
	layout_unit origin_y;
	layout_unit estimate;
	layout_unit clearance;
	layout_unit below;
	unsigned sides;
	int own_context;
	int collapse_top;
	int collapse_bottom;
	int first;
	layout_unit collapsed_y;
	layout_unit clamped;
	int empty;
	int counting;
	int reached;
	int here;
	size_t floats_before;
	int error;

	/*
	 * The box's own top margin meets its first child's unless a border,
	 * padding, or the root separates them; likewise at the bottom when the
	 * height is auto.
	 */
	collapse_top = 0;
	if (box->parent != NULL && !layout_owns_context(box) &&
	    box->border[CSS_TOP] == 0 && box->padding[CSS_TOP] == 0)
		collapse_top = 1;
	collapse_bottom = 0;
	if (box->parent != NULL && !layout_owns_context(box) &&
	    box->border[CSS_BOTTOM] == 0 && box->padding[CSS_BOTTOM] == 0 &&
	    (box->style->height.unit == CSS_UNIT_AUTO ||
	     box->style->height.unit == CSS_UNIT_FIT_CONTENT ||
	     box->style->height.unit == CSS_UNIT_MIN_CONTENT ||
	     box->style->height.unit == CSS_UNIT_MAX_CONTENT))
		collapse_bottom = 1;

	/* Stacks the children, carrying the margin that has not been placed yet. */
	cursor = 0;
	pending = layout_margin_zero();
	first = 1;
	origin_x = tree->origin_x;
	origin_y = tree->origin_y;
	counting = 0;
	if (tree->clamp != NULL && !tree->clamp->cut)
		counting = 1;
	reached = 0;
	clamped = 0;

	/* The children at the two ends of the flow, which take the box's text-box-trim on their side. */
	trim_first = NULL;
	trim_last = NULL;
	if (box->trim != 0)
		block_trim_ends(box, &trim_first, &trim_last);

	for (child = box->first_child; child != NULL; child = child->next) {
		/* A box out of the flow takes no room; its static position is where the next block would start. */
		if (child->out_of_flow) {
			block_reset_static(box, child, (first && collapse_top) ? 0 : cursor + layout_margin_value(pending));
			continue;
		}

		/* A float shrinks to fit and goes to its side, no higher than where the next block would start (margins that are the box's own put it no lower). */
		if (child->floating != CSS_FLOAT_NONE) {
			estimate = block_clamp_unit((int64_t)cursor + layout_margin_value(pending));
			if (first && collapse_top)
				estimate = cursor;
			block_rises(box, estimate);
			tree->origin_x = origin_x;
			tree->origin_y = block_clamp_unit((int64_t)origin_y + estimate);
			error = layout_shrink_to_fit(tree, child, box->width);
			tree->origin_x = origin_x;
			tree->origin_y = origin_y;
			if (error == 0)
				error = layout_place_float(tree, child, estimate, box->width);
			if (error != 0)
				return error;
			continue;
		}

		/* A child after the line a clamp cut at is not where the box's last baseline is. */
		child->clamp_after = (unsigned char)reached;

		/* The child's border box starts about here (before its margin collapses with its first child's). */
		resolved_top = block_resolve(&child->style->margin[CSS_TOP], box->width);
		combined = layout_margin_combine(pending, layout_margin_from(resolved_top));
		estimate = block_clamp_unit((int64_t)cursor + layout_margin_value(combined));
		if (first && collapse_top)
			estimate = 0;
		block_rises(box, estimate);
		clearance = layout_clearance(tree, child->style->clear);
		if (estimate < clearance)
			estimate = clearance;

		/* The first and the last child in the flow take the box's trim at their end. */
		sides = 0;
		if (child == trim_first)
			sides |= box->trim & CSS_TEXT_BOX_TRIM_START;
		if (child == trim_last)
			sides |= box->trim & CSS_TEXT_BOX_TRIM_END;
		tree->trim_inherited = (unsigned char)sides;

		/* A child with its own formatting context keeps out of the floats beside it; another has them inside it, where they are. */
		own_context = layout_owns_context(child);
		floats_before = layout_floats_count(tree);
		if (own_context) {
			below = estimate;
			error = block_beside_floats(tree, child, box->width, &below);

			/* One the floats pushed down clears those above it. */
			if (below > estimate)
				clearance = below;
		} else {
			tree->origin_x = origin_x;
			tree->origin_y = block_clamp_unit((int64_t)origin_y + estimate);
			error = layout_block(tree, child, box->width);
			tree->origin_x = origin_x;
			tree->origin_y = origin_y;
			child->x = child->margin[CSS_LEFT];
			block_rises(box, block_clamp_unit((int64_t)estimate - child->rise));
		}
		tree->trim_inherited = 0;
		if (error != 0)
			return error;
		child_top = child->collapsed_top;
		child_bottom = child->collapsed_bottom;

		/*
		 * An empty block's margins collapse through it into the margin carried on; the root of a formatting context
		 * keeps its margins apart, as one with content or a line box does, and so does a block with such a child.
		 */
		empty = layout_margins_collapse_through(child);

		/* The child a line clamp cut in ends the box's content, however short it is. */
		here = 0;
		if (counting && !reached && tree->clamp->cut) {
			here = 1;
			empty = 0;
		}

		/* An empty block that clears floats is pushed below them, and its margins no longer collapse through (a clearfix). */
		combined = layout_margin_combine(pending, child_top);
		collapsed_y = block_clamp_unit((int64_t)cursor + layout_margin_value(combined));
		block_rises(box, collapsed_y);
		if (empty && collapsed_y < clearance)
			empty = 0;
		if (empty) {
			/*
			 * Its border edge sits where the margins met so far and its own top
			 * margin put it, as if a bottom border held its bottom margin back.
			 */
			if (first && collapse_top) {
				child->y = 0;
			} else {
				child->y = collapsed_y;
			}
			if (!own_context && child->y != estimate)
				layout_shift_floats(tree, floats_before, child->y - estimate);

			/* All of its margins join the margin carried on. */
			pending = layout_margin_combine(combined, child_bottom);
			continue;
		}

		/* The first child's top margin joins the box's own when they meet; otherwise it joins the carried one. */
		if (first && collapse_top) {
			box->collapsed_top = layout_margin_combine(box->collapsed_top, combined);
			child->y = 0;
		} else {
			child->y = collapsed_y;
		}

		/* A child that clears floats starts below them (its margin is then not the box's, but those of the empty blocks before it still are). */
		if (child->y < clearance) {
			child->y = clearance;
			if (first && collapse_top) {
				own_top = layout_margin_from(box->margin[CSS_TOP]);
				box->collapsed_top = layout_margin_combine(own_top, pending);
			}
		}
		if (!own_context && child->y != estimate)
			layout_shift_floats(tree, floats_before, child->y - estimate);

		/* The box's content ends at the end of the child a clamp cut in; what comes after stacks under it and is not counted. */
		if (here) {
			reached = 1;
			clamped = block_clamp_unit((int64_t)child->y + block_outer_height(child));
		}

		/* The children after this one are not the first to meet the box's top margin. */
		first = 0;

		/* The cursor moves past the child's border box; its bottom margin is carried to the next. */
		cursor = block_clamp_unit((int64_t)child->y + block_outer_height(child));
		pending = child_bottom;
	}

	/* A box a line clamp cut ends at that line, and its bottom margin does not meet its children's. */
	if (reached) {
		box->height = clamped < 0 ? 0 : clamped;
		box->clamped = 1;
		box->margins_apart = 1;
		return 0;
	}

	/* The last margin joins the box's own bottom margin, or stays inside the box unless it is the top one's (below). */
	if (collapse_bottom) {
		if (box->style->aspect_ratio <= 0.0f)
			box->collapsed_bottom = layout_margin_combine(box->collapsed_bottom, pending);
		box->height = cursor;
	} else if (first && collapse_top) {
		box->height = cursor;
	} else {
		box->height = block_clamp_unit((int64_t)cursor + layout_margin_value(pending));
	}
	if (box->height < 0)
		box->height = 0;

	/* The margins of a box's children that were all empty are its own top margin's. */
	if (first && collapse_top)
		box->collapsed_top = layout_margin_combine(box->collapsed_top, pending);
	box->margins_apart = (unsigned char)!first;

	/* Succeeded: the children are placed. */
	return 0;
}

/* Notes that something in a block's content met the floats at a top in its content box, which may be above the box's own. */
static void
block_rises(
	struct layout_box *box,
	layout_unit top)
{
	layout_unit rise;

	rise = block_clamp_unit(-((int64_t)box->border[CSS_TOP] + box->padding[CSS_TOP] + top));
	if (rise > box->rise)
		box->rise = rise;
}

/* Reports a box's border-box height. */
static layout_unit
block_outer_height(
	const struct layout_box *box)
{
	/* The content, paddings and borders. */
	return block_clamp_unit((int64_t)box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height +
	    box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM]);
}
