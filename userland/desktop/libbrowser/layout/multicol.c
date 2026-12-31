/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Multiple columns (https://drafts.csswg.org/css-multicol-1/): a block
 * container with column-count or column-width lays its content out one
 * column wide as a single flow, and the flow is then cut into columns.
 *
 * The cut works on leaves, the pieces the flow can be cut between: the
 * lines of a block with inline content, and the blocks that cannot be
 * split (replaced, avoid breaks, tables, flex and grid containers, empty
 * blocks).  The blocks around the leaves are not split: each is moved
 * with its first leaf and keeps the height of the part in its first
 * column.  A box with column-span: all breaks the flow into segments,
 * each cut into columns of its own, with the box across all of them.
 *
 * A float is not among the leaves: it is cut beside the flow.  It starts
 * where it stood by the leaf before it, no higher than the float before it
 * (nor than it was stacked below that one), and may go on into later
 * columns without the flow following it.  An empty float with a height is
 * cut where a column ends; another goes to the next column when it does not
 * fit.
 */

#include "layout/layout.h"

#include <string.h>

/* The deepest tree the walks follow. */
#define MULTICOL_DEPTH	64

/* The most layout units a column can be (no limit). */
#define MULTICOL_UNLIMITED	0x3fffffff

/*
 * How far the floats of a run have come: the next to put, where the last one
 * was put and where it ends, and the last column one reaches.
 */
struct multicol_floated {
	size_t next;
	int column;
	layout_unit top;
	int last;
	int end_column;
	layout_unit end;
};

/* A piece of the flow: where it is in the flow, what is forced around it, and where the cut puts it. */
struct multicol_leaf {
	struct layout_box *box;
	struct layout_line *line;
	layout_unit top;
	layout_unit bottom;
	layout_unit gap;
	int forced_before;
	int forced_after;
	int splittable;
	int split;
	int segment;
	int column;
	layout_unit target;
	layout_unit dx;
	layout_unit dy;
	/* A leaf that was cut between columns: its pieces (from piece_first, piece_count of them) in the pieces' list. */
	size_t piece_first;
	size_t piece_count;
	/* How far down the columns reached before the cut put this leaf (taken back when a break moves above it). */
	layout_unit deepest_before;
	/* How far the floats had come then (taken back with it). */
	struct multicol_floated floated;
};

/* A float in the flow: its margin box there, the number of leaves before it, and where the cut puts it. */
struct multicol_float {
	struct layout_box *box;
	size_t after;
	layout_unit top;
	layout_unit bottom;
	int splittable;
	int column;
	layout_unit target;
	layout_unit dx;
	layout_unit dy;
	/* A float that was cut between columns: its pieces in the pieces' list. */
	size_t piece_first;
	size_t piece_count;
};

/* The flow of a container: its leaves and its floats, each in flow order. */
struct multicol_flow {
	struct wb_vector leaves;
	struct wb_vector floats;
};

/* One part of a leaf or a float cut between columns: its column and where it is in the columns, and its height. */
struct multicol_piece {
	int column;
	layout_unit top;
	layout_unit height;
	layout_unit dx;
	layout_unit abs_top;
};

/* One run of leaves and floats between column-span: all boxes, and where it lies in the flow and in the result. */
struct multicol_segment {
	size_t first;
	size_t count;
	size_t float_first;
	size_t float_count;
	layout_unit flow_top;
	layout_unit target_top;
	layout_unit height;
	/* The margin below the last block of the run. */
	layout_unit tail;
};

/* What is cut into columns at a time: the leaves and floats of a segment, and the number of leaves before them. */
struct multicol_run {
	struct multicol_leaf *leaves;
	size_t count;
	size_t first;
	struct multicol_float *floats;
	size_t float_count;
	layout_unit flow_top;
};

/* What the cut made of the flow, and how far the walk that moves the boxes has come in it. */
struct multicol_result {
	const struct multicol_leaf *leaves;
	size_t count;
	size_t next;
	const struct multicol_float *floats;
	size_t float_count;
	size_t float_next;
	const struct multicol_piece *pieces;
};

static int multicol_leaf_block(const struct layout_box *box);
static int multicol_forced(int value);
static int multicol_splittable(const struct layout_box *box);
static int multicol_avoids(int value);
static int multicol_in_flow(const struct layout_box *box);
static int multicol_floating(const struct layout_box *box);
static int multicol_holds_floats(const struct layout_box *box);
static layout_unit multicol_outer(const struct layout_box *box);
static int multicol_add_float(struct layout_box *box, layout_unit origin, size_t after, struct multicol_flow *flow);
static int multicol_collect_floats(struct layout_box *node, layout_unit origin, size_t first, size_t after, struct multicol_flow *flow, int depth);
static int multicol_collect_child(struct layout_box *child, layout_unit origin, int segment, struct multicol_flow *flow, size_t first, int depth);
static int multicol_collect(struct layout_box *box, layout_unit origin, int segment, struct multicol_flow *flow, size_t first, int depth);
static size_t multicol_line_break(const struct multicol_leaf *leaves, size_t count, size_t column_first, size_t at, int *broken);
static int multicol_split(struct wb_vector *pieces, layout_unit limit, layout_unit top, layout_unit height, int *column, layout_unit *bottom, layout_unit *deepest, size_t *piece_first, size_t *piece_count);
static int multicol_place_floats(const struct multicol_run *run, size_t index, layout_unit limit, int column, layout_unit bottom, struct wb_vector *pieces, struct multicol_floated *floated, layout_unit *deepest);
static int multicol_pack(const struct multicol_run *run, layout_unit limit, struct wb_vector *pieces, int *columns, layout_unit *extent, int *broken);
static layout_unit multicol_limit(const struct multicol_run *run, int wanted, layout_unit definite, int balance);
static void multicol_apply(struct layout_tree *tree, struct layout_box *box, struct multicol_result *result, layout_unit parent_dx, layout_unit parent_dy, layout_unit origin, int container, int depth);
static void multicol_apply_float(struct layout_tree *tree, struct layout_box *box, struct multicol_result *result, layout_unit parent_dx, layout_unit parent_dy);
static void multicol_apply_floats(struct layout_tree *tree, struct layout_box *node, struct multicol_result *result, layout_unit parent_dx, layout_unit parent_dy, int depth);
static void multicol_cut_block(struct layout_tree *tree, struct layout_box *box, layout_unit flow_top, layout_unit lead, layout_unit trail, const struct multicol_piece *pieces, size_t piece_count, layout_unit parent_dx, layout_unit parent_dy);
static void multicol_move_static(struct layout_box *box, const struct multicol_result *result, int after, layout_unit parent_dx, layout_unit parent_dy);
static void multicol_move_line(struct layout_line *line, layout_unit dx, layout_unit dy);

/* Tells whether a block is a multicol container: columns asked for, and a block that lays its content out as a flow. */
int
layout_multicol_wanted(
	const struct layout_box *box)
{
	if (box->kind != LAYOUT_BLOCK || box->replaced || box->parent == NULL)
		return 0;
	if (box->style->multicol_count <= 0 && box->style->multicol_width <= 0.0f)
		return 0;
	return box->style->display == CSS_DISPLAY_BLOCK || box->style->display == CSS_DISPLAY_INLINE_BLOCK ||
	    box->style->display == CSS_DISPLAY_LIST_ITEM;
}

/*
 * Works out the columns of a container whose content is width wide: how many,
 * how wide, and the gap between them (column-gap's normal is 1em).
 */
void
layout_multicol_geometry(
	const struct layout_box *box,
	layout_unit width,
	int *count,
	layout_unit *column,
	layout_unit *gap)
{
	layout_unit room;
	layout_unit span;
	int wanted;
	int fit;

	if (box->style->column_gap.unit == CSS_UNIT_PX)
		*gap = layout_from_px(box->style->column_gap.value);
	else if (css_length_relative(&box->style->column_gap))
		*gap = layout_length_percent(width, &box->style->column_gap);
	else
		*gap = layout_from_px(box->style->font_size);
	if (*gap < 0)
		*gap = 0;

	/* column-width asks for as many columns that wide as fit, up to column-count when it is given. */
	wanted = box->style->multicol_count;
	if (box->style->multicol_width > 0.0f) {
		span = layout_from_px(box->style->multicol_width);
		if (span < 1)
			span = 1;
		fit = (int)((width + *gap) / (span + *gap));
		if (fit < 1)
			fit = 1;
		if (wanted <= 0 || fit < wanted)
			wanted = fit;
	}
	if (wanted < 1)
		wanted = 1;
	room = width - (layout_unit)(wanted - 1) * *gap;
	if (room < 0)
		room = 0;
	*count = wanted;
	*column = room / wanted;
}

/* Tells whether a block is a piece that is not cut inside. */
static int
multicol_leaf_block(
	const struct layout_box *box)
{
	const struct layout_box *child;

	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 1;
	if (box->replaced || box->atomic || multicol_avoids(box->style->break_inside))
		return 1;
	switch (box->style->display) {
	case CSS_DISPLAY_TABLE:
	case CSS_DISPLAY_INLINE_TABLE:
	case CSS_DISPLAY_FLEX:
	case CSS_DISPLAY_INLINE_FLEX:
	case CSS_DISPLAY_GRID:
	case CSS_DISPLAY_INLINE_GRID:
	case CSS_DISPLAY_INLINE_BLOCK:
		return 1;
	default:
		break;
	}
	if (box->control != 0)
		return 1;
	if (box->children_inline)
		return box->line_count == 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (multicol_in_flow(child))
			return 0;
	}
	return 1;
}

/* Tells whether a leaf block is one a real fragmentation cuts (an empty block with a height), whole as it is here. */
static int
multicol_splittable(
	const struct layout_box *box)
{
	return (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK) && !box->replaced && !box->atomic &&
	    !multicol_avoids(box->style->break_inside) && box->control == 0 && box->style->display == CSS_DISPLAY_BLOCK &&
	    box->first_child == NULL && box->line_count == 0;
}

/* Tells whether a break value forces a break in a column (always, all and column). */
static int
multicol_forced(
	int value)
{
	return value == 2 || value == 3 || value == 10;
}

/* Tells whether a break-inside value avoids a break inside the box. */
static int
multicol_avoids(
	int value)
{
	return value == 1 || value == 4 || value == 11 || value == 13;
}

/* Reports a box's border-box height. */
static layout_unit
multicol_outer(
	const struct layout_box *box)
{
	return box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
}

/* Tells whether a box is in the flow that the columns cut (not a float, not out of the flow). */
static int
multicol_in_flow(
	const struct layout_box *box)
{
	return !box->out_of_flow && box->floating == CSS_FLOAT_NONE && !box->continuation;
}

/* Tells whether a box is a float the columns cut beside the flow (not a part made by a cut). */
static int
multicol_floating(
	const struct layout_box *box)
{
	return !box->out_of_flow && box->floating != CSS_FLOAT_NONE && !box->continuation;
}

/*
 * Tells whether the floats in a block that is a leaf are cut beside it: a
 * block with nothing in the flow, or no lines, that may be broken and holds
 * no formatting context of its own (else the floats go with the block).
 */
static int
multicol_holds_floats(
	const struct layout_box *box)
{
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	if (multicol_avoids(box->style->break_inside) || box->control != 0)
		return 0;
	return !layout_owns_context(box);
}

/* Adds a float to the flow, after a number of leaves (never fewer than the float before it has). */
static int
multicol_add_float(
	struct layout_box *box,
	layout_unit origin,
	size_t after,
	struct multicol_flow *flow)
{
	const struct multicol_float *last;
	struct multicol_float added;

	memset(&added, 0, sizeof(added));
	added.box = box;
	added.after = after;
	added.top = origin + box->y - box->margin[CSS_TOP];
	added.bottom = origin + box->y + multicol_outer(box) + box->margin[CSS_BOTTOM];
	if (added.bottom < added.top)
		added.bottom = added.top;
	added.splittable = multicol_splittable(box);
	if (flow->floats.count > 0) {
		last = wb_vector_at(&flow->floats, flow->floats.count - 1U);
		if (added.after < last->after)
			added.after = last->after;
	}
	return wb_vector_push(&flow->floats, &added);
}

/*
 * Adds the floats among a block's content that is not in the flow: its float
 * children and those inside its inline boxes, in document order.  origin is
 * the content box of the block they are placed in, and each comes before the
 * first leaf from first that reaches below its top (after when none does).
 */
static int
multicol_collect_floats(
	struct layout_box *node,
	layout_unit origin,
	size_t first,
	size_t after,
	struct multicol_flow *flow,
	int depth)
{
	const struct multicol_leaf *leaf;
	struct layout_box *child;
	layout_unit top;
	size_t at;
	int error;

	if (depth > MULTICOL_DEPTH)
		return 0;
	at = first;
	for (child = node->first_child; child != NULL; child = child->next) {
		error = 0;
		if (multicol_floating(child)) {
			top = origin + child->y - child->margin[CSS_TOP];
			for (; at < after; at++) {
				leaf = wb_vector_at(&flow->leaves, at);
				if (leaf->bottom > top)
					break;
			}
			error = multicol_add_float(child, origin, at, flow);
		} else if (!child->out_of_flow && child->kind == LAYOUT_INLINE) {
			error = multicol_collect_floats(child, origin, at, after, flow, depth + 1);
		}
		if (error != 0)
			return error;
	}
	return 0;
}

/* Adds the leaves and floats of one child block of a container (flow coordinates are from the container's content box). */
static int
multicol_collect_child(
	struct layout_box *child,
	layout_unit origin,
	int segment,
	struct multicol_flow *flow,
	size_t first,
	int depth)
{
	struct multicol_leaf leaf;
	layout_unit content;
	layout_unit top;
	size_t before;
	size_t count;
	int error;

	top = origin + child->y;
	content = top + child->border[CSS_TOP] + child->padding[CSS_TOP];
	before = flow->leaves.count;
	if (multicol_leaf_block(child)) {
		memset(&leaf, 0, sizeof(leaf));
		leaf.box = child;
		leaf.top = top;
		leaf.bottom = top + multicol_outer(child);
		leaf.segment = segment;
		leaf.splittable = multicol_splittable(child);
		error = wb_vector_push(&flow->leaves, &leaf);
		if (error == 0 && multicol_holds_floats(child))
			error = multicol_collect_floats(child, content, flow->leaves.count, flow->leaves.count, flow, depth + 1);
	} else {
		error = multicol_collect(child, content, segment, flow, first, depth + 1);
	}
	if (error != 0)
		return error;
	count = flow->leaves.count - before;
	if (count == 0)
		return 0;

	/* A break asked for before the box is before its first piece, one after it after its last. */
	if (multicol_forced(child->style->break_before))
		((struct multicol_leaf *)wb_vector_at(&flow->leaves, before))->forced_before = 1;
	if (multicol_forced(child->style->break_after))
		((struct multicol_leaf *)wb_vector_at(&flow->leaves, before + count - 1U))->forced_after = 1;
	return 0;
}

/* Adds the leaves and floats of a block's content, in flow order (first is the first leaf of the run). */
static int
multicol_collect(
	struct layout_box *box,
	layout_unit origin,
	int segment,
	struct multicol_flow *flow,
	size_t first,
	int depth)
{
	struct multicol_leaf leaf;
	struct layout_box *child;
	size_t before;
	size_t index;
	int error;

	if (depth > MULTICOL_DEPTH)
		return 0;
	if (box->children_inline) {
		before = flow->leaves.count;
		for (index = 0; index < box->line_count; index++) {
			memset(&leaf, 0, sizeof(leaf));
			leaf.box = box;
			leaf.line = &box->lines[index];
			leaf.top = origin + box->lines[index].y;
			leaf.bottom = leaf.top + box->lines[index].height;
			leaf.segment = segment;
			error = wb_vector_push(&flow->leaves, &leaf);
			if (error != 0)
				return error;
		}
		return multicol_collect_floats(box, origin, before, flow->leaves.count, flow, depth);
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		error = 0;
		if (multicol_floating(child))
			error = multicol_add_float(child, origin, flow->leaves.count, flow);
		else if (multicol_in_flow(child))
			error = multicol_collect_child(child, origin, segment, flow, first, depth);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Moves a break between two lines of a block to where orphans and widows
 * want it: at least orphans lines of the block before it in the column and
 * at least widows lines after it.  at is the leaf that does not fit and
 * column_first the first leaf of the column.  With too few lines before the
 * break, the whole block goes to the next column, unless it starts the
 * column (orphans are then not kept and *broken is set); with too few after
 * it, the break moves up as far as orphans let it.  Returns the leaf the
 * next column starts with.
 */
static size_t
multicol_line_break(
	const struct multicol_leaf *leaves,
	size_t count,
	size_t column_first,
	size_t at,
	int *broken)
{
	const struct layout_box *box;
	size_t start;
	size_t end;
	size_t from;
	size_t orphans;
	size_t widows;
	size_t wanted;

	box = leaves[at].box;
	if (at == 0 || leaves[at].line == NULL || leaves[at - 1U].line == NULL || leaves[at - 1U].box != box)
		return at;
	start = at - 1U;
	while (start > 0 && leaves[start - 1U].line != NULL && leaves[start - 1U].box == box)
		start--;
	end = at + 1U;
	while (end < count && leaves[end].line != NULL && leaves[end].box == box)
		end++;
	from = start > column_first ? start : column_first;
	orphans = box->style->orphans > 1 ? (size_t)box->style->orphans : 1U;
	widows = box->style->widows > 1 ? (size_t)box->style->widows : 1U;
	if (at - from < orphans) {
		if (start > column_first)
			return start;
		if (broken != NULL)
			*broken = 1;
		return at;
	}
	if (end - at < widows) {
		wanted = from + orphans;
		if (widows < end && end - widows > wanted)
			wanted = end - widows;
		if (wanted < at)
			return wanted;
	}
	return at;
}

/*
 * Cuts a height that starts at top in a column and ends below the column's
 * end at limit: the column and the bottom of its last part are given back,
 * and with pieces set the parts are added to it (their first and number are
 * set).  Returns 0, or an errno value.
 */
static int
multicol_split(
	struct wb_vector *pieces,
	layout_unit limit,
	layout_unit top,
	layout_unit height,
	int *column,
	layout_unit *bottom,
	layout_unit *deepest,
	size_t *piece_first,
	size_t *piece_count)
{
	struct multicol_piece piece;
	layout_unit room;
	layout_unit part;
	int error;

	*piece_first = pieces != NULL ? pieces->count : 0;
	*piece_count = 0;
	room = height;
	if (pieces == NULL) {
		/* Only the count of columns matters: the whole columns between are worked out, not walked. */
		part = limit - top;
		room -= part;
		if (top + part > *deepest)
			*deepest = top + part;
		*column += 1 + (int)((room - 1) / limit);
		*bottom = room - ((room - 1) / limit) * limit;
		if (room > limit && limit > *deepest)
			*deepest = limit;
		if (*bottom > *deepest)
			*deepest = *bottom;
		return 0;
	}
	for (;;) {
		part = limit - top;
		if (part > room)
			part = room;
		piece.column = *column;
		piece.top = top;
		piece.height = part;
		piece.dx = 0;
		piece.abs_top = 0;
		error = wb_vector_push(pieces, &piece);
		if (error != 0)
			return error;
		(*piece_count)++;
		room -= part;
		if (top + part > *deepest)
			*deepest = top + part;
		if (room <= 0) {
			*bottom = top + part;
			break;
		}
		(*column)++;
		top = 0;
	}
	return 0;
}

/*
 * Puts into the columns the floats of a run that come before the leaf at
 * index (all left, when index is the count of leaves), after the leaves
 * before it, which reach bottom in column.  Each starts as far below the
 * leaf before it as in the flow, no higher than the float before it (and
 * one stacked below that one in the flow no higher than as far below its
 * end), and in the next column when the columns end above it.  An empty one is cut where
 * the column ends, and another that does not fit goes to the next column
 * unless it stands at a column's top.  Returns 0, or an errno value.
 */
static int
multicol_place_floats(
	const struct multicol_run *run,
	size_t index,
	layout_unit limit,
	int column,
	layout_unit bottom,
	struct wb_vector *pieces,
	struct multicol_floated *floated,
	layout_unit *deepest)
{
	const struct multicol_float *previous;
	struct multicol_float *placed;
	layout_unit height;
	layout_unit stacked;
	layout_unit top;
	layout_unit end;
	int at;
	int error;

	while (floated->next < run->float_count && run->floats[floated->next].after <= run->first + index) {
		placed = &run->floats[floated->next];
		floated->next++;
		height = placed->bottom - placed->top;

		/* At the run's start it is measured from where the run starts in the flow. */
		at = column;
		if (index == 0) {
			top = placed->top - run->flow_top;
			if (top < 0)
				top = 0;
		} else {
			top = bottom + (placed->top - run->leaves[index - 1U].bottom);
		}
		if (at < floated->column || (at == floated->column && top < floated->top)) {
			at = floated->column;
			top = floated->top;
		}

		/* One stacked below the float before it in the flow is no higher than that far below where that one ends in the columns. */
		previous = floated->next > 1U ? &run->floats[floated->next - 2U] : NULL;
		if (previous != NULL && placed->top >= previous->bottom) {
			stacked = floated->end + (placed->top - previous->bottom);
			if (at < floated->end_column || (at == floated->end_column && top < stacked)) {
				at = floated->end_column;
				top = stacked;
			}
		}
		if (top > 0 && top >= limit && height > 0) {
			at++;
			top = 0;
		}
		placed->piece_count = 0;
		end = top + height;
		if (end > limit && height > 0 && placed->splittable && limit > 0) {
			placed->column = at;
			placed->target = top;
			error = multicol_split(pieces, limit, top, height, &at, &end, deepest, &placed->piece_first, &placed->piece_count);
			if (error != 0)
				return error;
			floated->column = placed->column;
			floated->top = placed->target;
		} else {
			if (end > limit && top > 0) {
				at++;
				top = 0;
				end = height;
			}
			placed->column = at;
			placed->target = top;
			floated->column = at;
			floated->top = top;
			if (end > *deepest)
				*deepest = end;
		}
		if (at > floated->last)
			floated->last = at;
		floated->end_column = at;
		floated->end = end;
	}
	return 0;
}

/*
 * Puts the leaves and floats of a run into columns of a height, the way the
 * content flows: a leaf that does not fit below the one before it starts the
 * next column (unless it is the first in its column), and a forced break
 * starts one too.  A break between two lines of a block keeps the block's
 * orphans and widows where it can.  A leaf that is empty (splittable) is cut
 * where the column ends instead.  With pieces set the leaves and floats get
 * their column and their place in it (from the top of the columns), and the
 * parts of the cut ones are added to pieces; the number of columns used and
 * how far down the lowest leaf or float reaches are returned, and *broken
 * (when given) is set when a block's orphans could not be kept.  Returns 0,
 * or an errno value.
 */
static int
multicol_pack(
	const struct multicol_run *run,
	layout_unit limit,
	struct wb_vector *pieces,
	int *columns,
	layout_unit *extent,
	int *broken)
{
	const struct multicol_piece *part;
	struct multicol_floated floated;
	struct multicol_leaf *leaves;
	layout_unit start_gap;
	layout_unit bottom;
	layout_unit top;
	layout_unit height;
	layout_unit deepest;
	size_t count;
	size_t index;
	size_t column_first;
	size_t at;
	int column;
	int first;
	int forced;
	int error;

	leaves = run->leaves;
	count = run->count;
	start_gap = count > 0 ? leaves[0].top - run->flow_top : 0;
	if (start_gap < 0)
		start_gap = 0;
	memset(&floated, 0, sizeof(floated));
	column = 0;
	bottom = 0;
	deepest = 0;
	first = 1;
	column_first = 0;
	if (broken != NULL)
		*broken = 0;
	for (index = 0; ; index++) {
		error = multicol_place_floats(run, index, limit, column, bottom, pieces, &floated, &deepest);
		if (error != 0)
			return error;
		if (index >= count)
			break;
		height = leaves[index].bottom - leaves[index].top;
		leaves[index].deepest_before = deepest;
		leaves[index].floated = floated;
		forced = index > 0 && (leaves[index].forced_before || leaves[index - 1U].forced_after);
		if (forced && !first) {
			column++;
			first = 1;
			column_first = index;
		}
		if (first)
			top = index == 0 ? start_gap : (forced ? leaves[index].gap : 0);
		else
			top = bottom + leaves[index].gap;

		/* An empty block is cut where the column ends (or at the column's height when it is the first and too tall). */
		if (leaves[index].splittable && limit < MULTICOL_UNLIMITED && limit > 0 && top + height > limit &&
		    (first ? height > limit : limit - top > 0)) {
			error = multicol_split(pieces, limit, top, height, &column, &bottom, &deepest, &leaves[index].piece_first, &leaves[index].piece_count);
			if (error != 0)
				return error;
			column_first = index;
			first = 0;
			if (pieces != NULL) {
				part = wb_vector_at(pieces, leaves[index].piece_first);
				leaves[index].column = part->column;
				leaves[index].target = part->top;
			}
			continue;
		}
		if (!first && top + height > limit) {
			/* The lines from where the break moved up to go to the next column again. */
			at = multicol_line_break(leaves, count, column_first, index, broken);
			if (at < index) {
				index = at;
				deepest = leaves[index].deepest_before;
				floated = leaves[index].floated;
				height = leaves[index].bottom - leaves[index].top;
			}
			column++;
			first = 1;
			column_first = index;
			top = 0;
		}
		bottom = top + height;
		if (bottom > deepest)
			deepest = bottom;
		if (pieces != NULL) {
			leaves[index].column = column;
			leaves[index].target = top;
			leaves[index].piece_count = 0;
		}
		first = 0;
	}
	*columns = (column > floated.last ? column : floated.last) + 1;
	*extent = deepest;
	return 0;
}

/*
 * Works out the column height for a run: the definite height given, or none
 * (the flow is as tall as it is, cut by forced breaks only) with
 * column-fill: auto; when balanced, the least height that needs no more
 * columns than there are (or the most there is when none will do), no less
 * than a float that is not cut.
 */
static layout_unit
multicol_limit(
	const struct multicol_run *run,
	int wanted,
	layout_unit definite,
	int balance)
{
	layout_unit low;
	layout_unit high;
	layout_unit middle;
	layout_unit extent;
	size_t index;
	int columns;
	int broken;

	if (!balance)
		return definite >= 0 ? definite : MULTICOL_UNLIMITED;
	multicol_pack(run, MULTICOL_UNLIMITED, NULL, &columns, &extent, NULL);
	high = extent;
	if (definite >= 0 && high > definite)
		high = definite;
	multicol_pack(run, high, NULL, &columns, &extent, NULL);
	if (columns > wanted)
		return high;
	low = 0;
	for (index = 0; index < run->float_count; index++) {
		if (!run->floats[index].splittable && run->floats[index].bottom - run->floats[index].top > low)
			low = run->floats[index].bottom - run->floats[index].top;
	}

	/*
	 * A column is never balanced lower than the tallest content that is not cut, a leaf beside the floats too: else an empty
	 * float would be cut lower than that leaf.  A run without floats is balanced as before, its leaves overflowing.
	 */
	for (index = 0; run->float_count > 0 && index < run->count; index++) {
		if (!run->leaves[index].splittable && run->leaves[index].bottom - run->leaves[index].top > low)
			low = run->leaves[index].bottom - run->leaves[index].top;
	}
	if (low > high)
		low = high;
	while (low < high) {
		middle = low + (high - low) / 2;

		/* A height that leaves a block fewer lines than its orphans at the top of a column is too low. */
		multicol_pack(run, middle, NULL, &columns, &extent, &broken);
		if (columns <= wanted && !broken)
			high = middle;
		else
			low = middle + 1;
	}
	return high;
}

/* Moves one line of a block with the inline blocks standing in it. */
static void
multicol_move_line(
	struct layout_line *line,
	layout_unit dx,
	layout_unit dy)
{
	size_t index;

	line->y += dy;
	line->left += dx;
	line->column_x += dx;
	for (index = 0; index < line->fragment_count; index++) {
		if (line->fragments[index].box != NULL && line->fragments[index].box->atomic &&
		    line->fragments[index].box->kind == LAYOUT_BLOCK) {
			line->fragments[index].box->x += dx;
			line->fragments[index].box->y += dy;
		}
	}
}

/*
 * Moves the static position of a block's child that is out of the flow with
 * the content before it (the leaf before next), or, when it stands before
 * all the block's content or right after a box across all the columns (after
 * is 0), with the leaf that follows it.
 */
static void
multicol_move_static(
	struct layout_box *box,
	const struct multicol_result *result,
	int after,
	layout_unit parent_dx,
	layout_unit parent_dy)
{
	const struct multicol_leaf *leaf;
	const struct multicol_piece *piece;
	layout_unit dx;
	layout_unit dy;

	/* A box before it whose content was left out for its depth has no leaf. */
	if (result->next == 0)
		after = 0;

	/* Nothing in the columns to move with. */
	if (!after && result->next >= result->count)
		return;
	leaf = after ? &result->leaves[result->next - 1U] : &result->leaves[result->next];
	dx = leaf->dx;
	dy = leaf->dy;

	/* What follows a leaf that was cut stands under its last part. */
	if (after && leaf->piece_count > 1U) {
		piece = &result->pieces[leaf->piece_first + leaf->piece_count - 1U];
		dx = piece->dx;
		dy = piece->abs_top + piece->height - leaf->bottom;
	}
	box->static_x += dx - parent_dx;
	box->static_y += dy - parent_dy;
}

/*
 * Cuts an empty block or float between the columns its pieces are in: the box
 * stays as the first part and a copy of it (a continuation, with nothing
 * inside) follows for each other part.  The borders and the padding are where
 * the box starts and ends, not at each cut.  flow_top is where the cut height
 * started in the flow, lead and trail the parts of it above and below the
 * border box (the margins of a float).
 */
static void
multicol_cut_block(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit flow_top,
	layout_unit lead,
	layout_unit trail,
	const struct multicol_piece *pieces,
	size_t piece_count,
	layout_unit parent_dx,
	layout_unit parent_dy)
{
	const struct multicol_piece *piece;
	struct layout_box *clone;
	struct layout_box *after;
	layout_unit old_x;
	layout_unit old_y;
	layout_unit top_edge;
	layout_unit bottom_edge;
	layout_unit border_bottom;
	layout_unit padding_bottom;
	layout_unit margin_bottom;
	size_t index;
	int error;

	/* The box as it was: the first part, which is the box itself, gives its bottom edge up below. */
	old_x = box->x;
	old_y = box->y;
	border_bottom = box->border[CSS_BOTTOM];
	padding_bottom = box->padding[CSS_BOTTOM];
	margin_bottom = box->margin[CSS_BOTTOM];
	top_edge = lead + box->border[CSS_TOP] + box->padding[CSS_TOP];
	bottom_edge = trail + box->border[CSS_BOTTOM] + box->padding[CSS_BOTTOM];
	after = box;
	for (index = 0; index < piece_count; index++) {
		piece = &pieces[index];
		if (index == 0) {
			clone = box;
		} else {
			clone = wb_arena_alloc(&tree->arena, sizeof(*clone));
			if (clone == NULL)
				return;
			*clone = *box;
			clone->cuts = NULL;
			clone->cut_serial = 0;

			/* A cut part has a copy of the style of its own, and tracks of its own: the layout writes the part's, not the box's. */
			error = layout_style_clone(tree, clone, box);
			if (error != 0)
				return;
			clone->continuation = 1;
			clone->first_child = NULL;
			clone->last_child = NULL;
			clone->split_lead = NULL;
			clone->split_tail = NULL;
			clone->split_done = 0;
			clone->lines = NULL;
			clone->line_count = 0;
			memset(&clone->line_store, 0, sizeof(clone->line_store));
			clone->next = after->next;
			after->next = clone;
			if (box->parent->last_child == after)
				box->parent->last_child = clone;
			after = clone;
			clone->border[CSS_TOP] = 0;
			clone->padding[CSS_TOP] = 0;
			clone->margin[CSS_TOP] = 0;
			clone->border[CSS_BOTTOM] = border_bottom;
			clone->padding[CSS_BOTTOM] = padding_bottom;
			clone->margin[CSS_BOTTOM] = margin_bottom;
		}
		clone->x = old_x + piece->dx - parent_dx;
		clone->y = old_y + (piece->abs_top - flow_top) - parent_dy - (index == 0 ? 0 : lead);
		clone->fragmented = 1;

		/* Where the block goes on in a later part, it has no bottom edge here, and where it comes from, no top edge. */
		if (index + 1U < piece_count) {
			clone->border[CSS_BOTTOM] = 0;
			clone->padding[CSS_BOTTOM] = 0;
			clone->margin[CSS_BOTTOM] = 0;
		}
		clone->height = piece->height - (index == 0 ? top_edge : 0) - (index + 1U == piece_count ? bottom_edge : 0);
		if (clone->height < 0)
			clone->height = 0;
	}
}

/* Moves the next float to where the cut put it (parent_dx and parent_dy are how far the block it is placed in has moved). */
static void
multicol_apply_float(
	struct layout_tree *tree,
	struct layout_box *box,
	struct multicol_result *result,
	layout_unit parent_dx,
	layout_unit parent_dy)
{
	const struct multicol_float *moved;

	/* A float left out for its depth is not in the list. */
	if (result->float_next >= result->float_count || result->floats[result->float_next].box != box)
		return;
	moved = &result->floats[result->float_next];
	result->float_next++;
	if (moved->piece_count > 1U) {
		multicol_cut_block(tree, box, moved->top, box->margin[CSS_TOP], box->margin[CSS_BOTTOM],
		    &result->pieces[moved->piece_first], moved->piece_count, parent_dx, parent_dy);
		return;
	}
	box->x += moved->dx - parent_dx;
	box->y += moved->dy - parent_dy;
}

/* Moves the floats among a block's content that is not in the flow (in the order multicol_collect_floats found them). */
static void
multicol_apply_floats(
	struct layout_tree *tree,
	struct layout_box *node,
	struct multicol_result *result,
	layout_unit parent_dx,
	layout_unit parent_dy,
	int depth)
{
	struct layout_box *child;

	if (depth > MULTICOL_DEPTH)
		return;
	for (child = node->first_child; child != NULL; child = child->next) {
		if (multicol_floating(child))
			multicol_apply_float(tree, child, result, parent_dx, parent_dy);
		else if (!child->out_of_flow && child->kind == LAYOUT_INLINE)
			multicol_apply_floats(tree, child, result, parent_dx, parent_dy, depth + 1);
	}
}

/*
 * Moves the boxes of a block's content to where the cut put their leaves and
 * floats (the walk visits them in the order they were collected): a leaf by
 * what its place needs; a block that was not a leaf with its first leaf, and
 * its height becomes what its first column holds of it.  parent_dx and
 * parent_dy are how far the block's parent has been moved already, and
 * origin is where the block's content box is in the flow.
 */
static void
multicol_apply(
	struct layout_tree *tree,
	struct layout_box *box,
	struct multicol_result *result,
	layout_unit parent_dx,
	layout_unit parent_dy,
	layout_unit origin,
	int container,
	int depth)
{
	const struct multicol_leaf *leaves;
	const struct multicol_leaf *leaf;
	struct layout_box *child;
	layout_unit content;
	layout_unit reach;
	size_t index;
	size_t first;
	size_t last;
	int split;
	int after;

	if (depth > MULTICOL_DEPTH)
		return;
	leaves = result->leaves;
	if (box->children_inline) {
		for (index = 0; index < box->line_count && result->next < result->count; index++) {
			leaf = &leaves[result->next];
			result->next++;
			multicol_move_line(&box->lines[index], leaf->dx - parent_dx, leaf->dy - parent_dy);
		}
		multicol_apply_floats(tree, box, result, parent_dx, parent_dy, depth);
		return;
	}
	after = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			multicol_move_static(child, result, after, parent_dx, parent_dy);
			continue;
		}
		if (multicol_floating(child)) {
			multicol_apply_float(tree, child, result, parent_dx, parent_dy);
			continue;
		}
		if (!multicol_in_flow(child))
			continue;
		if (container && child->style->multicol_span == 1) {
			after = 0;
			continue;
		}
		after = 1;
		first = result->next;
		if (first >= result->count)
			return;
		leaf = &leaves[first];
		content = origin + child->y + child->border[CSS_TOP] + child->padding[CSS_TOP];
		if (multicol_leaf_block(child)) {
			result->next++;
			if (leaf->piece_count > 1U) {
				multicol_cut_block(tree, child, leaf->top, 0, 0, &result->pieces[leaf->piece_first], leaf->piece_count,
				    parent_dx, parent_dy);
				continue;
			}
			child->x += leaf->dx - parent_dx;
			child->y += leaf->dy - parent_dy;
			if (leaf->split)
				child->fragmented = 1;
			if (multicol_holds_floats(child))
				multicol_apply_floats(tree, child, result, leaf->dx, leaf->dy, depth + 1);
			continue;
		}

		/* The block moves with its first piece; what is inside it follows, its own pieces by what they need. */
		child->x += leaf->dx - parent_dx;
		child->y += leaf->dy - parent_dy;
		multicol_apply(tree, child, result, leaf->dx, leaf->dy, content, 0, depth + 1);
		if (result->next == first)
			continue;
		last = result->next - 1U;
		split = 0;
		for (index = first; index <= last; index++) {
			if (leaves[index].column != leaves[first].column || leaves[index].segment != leaves[first].segment) {
				split = 1;
				break;
			}
		}
		if (!split) {
			child->height += leaves[last].dy - leaves[first].dy;
			continue;
		}
		child->fragmented = 1;

		/* A block cut between columns keeps what lies in its first one. */
		reach = 0;
		for (index = first; index <= last; index++) {
			if (leaves[index].column != leaves[first].column || leaves[index].segment != leaves[first].segment)
				break;
			reach = leaves[index].bottom + leaves[index].dy;
		}
		child->height = reach - (content + leaf->dy);
		if (child->height < 0)
			child->height = 0;
	}
}

/*
 * Takes back what an earlier cut left below a container (one the tree took
 * from the previous one, laid out again): the continuations go and no box is
 * cut any more.
 */
void
layout_multicol_uncut(
	struct layout_box *box,
	int depth)
{
	struct layout_box *child;
	struct layout_box *previous;
	struct layout_box *next;

	if (depth > MULTICOL_DEPTH)
		return;
	previous = NULL;
	for (child = box->first_child; child != NULL; child = next) {
		next = child->next;
		if (child->continuation) {
			if (previous == NULL)
				box->first_child = next;
			else
				previous->next = next;
			if (box->last_child == child)
				box->last_child = previous;
			continue;
		}
		child->fragmented = 0;
		layout_multicol_uncut(child, depth + 1);
		previous = child;
	}
}

/*
 * Cuts the flow of a container, laid out one column wide, into its columns
 * (width is the container's content width, columns how many there are and
 * column how wide each is).  The container's height becomes the columns'
 * when it has none of its own.
 *
 * Returns 0, or an errno value.
 */
int
layout_multicol_cut(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit width,
	int columns,
	layout_unit column,
	layout_unit gap)
{
	struct multicol_flow flow;
	struct wb_vector segments;
	struct wb_vector pieces;
	struct multicol_segment segment;
	struct multicol_segment *made;
	struct multicol_result result;
	struct multicol_run run;
	struct multicol_leaf *list;
	struct multicol_float *floats;
	struct multicol_float *placed;
	struct layout_box *child;
	struct layout_box *follower;
	layout_unit definite;
	layout_unit limit;
	layout_unit cursor;
	layout_unit original_y;
	layout_unit original_outer;
	layout_unit lead;
	layout_unit below;
	layout_unit share;
	layout_unit pitch;
	layout_unit saved_x;
	layout_unit saved_y;
	size_t index;
	size_t at;
	size_t next;
	size_t piece_at;
	int used;
	int balance;
	int mirror;
	int spanned;
	int error;

	wb_vector_init(&flow.leaves, sizeof(struct multicol_leaf));
	wb_vector_init(&flow.floats, sizeof(struct multicol_float));
	wb_vector_init(&segments, sizeof(struct multicol_segment));
	wb_vector_init(&pieces, sizeof(struct multicol_piece));
	pitch = column + gap;
	mirror = box->style->direction == CSS_DIRECTION_RTL;
	definite = tree->containing_height_definite ? tree->containing_height : -1;
	error = 0;

	/* The leaves and floats, in runs: a box that spans all the columns ends one and starts the next. */
	memset(&segment, 0, sizeof(segment));
	if (box->children_inline) {
		error = multicol_collect(box, 0, 0, &flow, 0, 0);
		segment.count = flow.leaves.count;
		segment.float_count = flow.floats.count;
		if (error == 0)
			error = wb_vector_push(&segments, &segment);
	} else {
		for (child = box->first_child; child != NULL && error == 0; child = child->next) {
			if (multicol_floating(child)) {
				error = multicol_add_float(child, 0, flow.leaves.count, &flow);
				segment.float_count = flow.floats.count - segment.float_first;
				continue;
			}
			if (!multicol_in_flow(child))
				continue;
			if (child->style->multicol_span == 1) {
				error = wb_vector_push(&segments, &segment);
				segment.first = flow.leaves.count;
				segment.count = 0;
				segment.float_first = flow.floats.count;
				segment.float_count = 0;
				segment.flow_top = child->y + multicol_outer(child);
				segment.tail = 0;
				continue;
			}
			segment.tail = layout_margin_value(child->collapsed_bottom);
			error = multicol_collect_child(child, 0, (int)segments.count, &flow, segment.first, 0);
			segment.count = flow.leaves.count - segment.first;
			segment.float_count = flow.floats.count - segment.float_first;
		}
		if (error == 0)
			error = wb_vector_push(&segments, &segment);
	}
	if (error != 0)
		goto done;
	list = flow.leaves.count > 0 ? wb_vector_at(&flow.leaves, 0) : NULL;
	floats = flow.floats.count > 0 ? wb_vector_at(&flow.floats, 0) : NULL;

	/* How far each leaf is from the one before it in the flow. */
	for (index = 0; index < segments.count; index++) {
		made = wb_vector_at(&segments, index);
		for (at = 1; at < made->count; at++)
			list[made->first + at].gap = list[made->first + at].top - list[made->first + at - 1U].bottom;
	}

	/* Each run is cut, then what spans the columns after it is laid out across them. */
	box->multicol_used = 0;
	cursor = 0;
	below = 0;
	spanned = 0;
	for (index = 0; index < segments.count; index++) {
		made = wb_vector_at(&segments, index);
		made->target_top = cursor;
		run.leaves = made->count > 0 ? list + made->first : NULL;
		run.count = made->count;
		run.first = made->first;
		run.floats = made->float_count > 0 ? floats + made->float_first : NULL;
		run.float_count = made->float_count;
		run.flow_top = made->flow_top;
		balance = box->style->multicol_fill != 1 || index + 1U < segments.count;
		limit = multicol_limit(&run, columns, index + 1U == segments.count && definite >= 0 ? definite - cursor : -1, balance);
		error = multicol_pack(&run, limit, &pieces, &used, &made->height, NULL);
		if (error != 0)
			goto done;
		if (box->multicol_used < used)
			box->multicol_used = used;

		/* Balanced columns are no shorter than their share of the flow with the margin that ends it. */
		if (balance && definite < 0 && made->count > 0) {
			share = (list[made->first + made->count - 1U].bottom + made->tail - made->flow_top) / columns;
			if (made->height < share)
				made->height = share;
		}
		for (at = 0; at < made->count; at++) {
			struct multicol_leaf *leaf = &list[made->first + at];

			leaf->dx = (mirror ? (width - column) - (layout_unit)leaf->column * pitch : (layout_unit)leaf->column * pitch);
			leaf->dy = cursor + leaf->target - leaf->top;
			for (piece_at = 0; piece_at < leaf->piece_count; piece_at++) {
				struct multicol_piece *piece = wb_vector_at(&pieces, leaf->piece_first + piece_at);

				piece->dx = (mirror ? (width - column) - (layout_unit)piece->column * pitch : (layout_unit)piece->column * pitch);
				piece->abs_top = cursor + piece->top;
			}
		}
		for (at = 0; at < made->float_count; at++) {
			placed = &floats[made->float_first + at];
			placed->dx = (mirror ? (width - column) - (layout_unit)placed->column * pitch : (layout_unit)placed->column * pitch);
			placed->dy = cursor + placed->target - placed->top;
			for (piece_at = 0; piece_at < placed->piece_count; piece_at++) {
				struct multicol_piece *piece = wb_vector_at(&pieces, placed->piece_first + piece_at);

				piece->dx = (mirror ? (width - column) - (layout_unit)piece->column * pitch : (layout_unit)piece->column * pitch);
				piece->abs_top = cursor + piece->top;
			}
		}
		cursor += made->height;

		/* The spanning box that ends the run (the next run starts after it). */
		if (index + 1U < segments.count) {
			next = 0;
			for (child = box->first_child; child != NULL; child = child->next) {
				if (!multicol_in_flow(child) || child->style->multicol_span != 1)
					continue;
				if (next++ != (size_t)spanned)
					continue;
				original_y = child->y;
				original_outer = multicol_outer(child);

				/* The margin below it that the flow took beyond the margin of what follows, which the next run keeps. */
				for (follower = child->next; follower != NULL && !multicol_in_flow(follower); follower = follower->next)
					continue;
				lead = 0;
				if (follower != NULL)
					lead = follower->y - layout_margin_value(follower->collapsed_top) - (original_y + original_outer);
				if (lead < 0)
					lead = 0;
				saved_x = tree->origin_x;
				saved_y = tree->origin_y;
				tree->origin_y += cursor;
				error = layout_block(tree, child, width);
				tree->origin_x = saved_x;
				tree->origin_y = saved_y;
				if (error != 0)
					goto done;
				child->x = child->margin[CSS_LEFT];

				/* Its margins stand clear of the columns, and meet those of a box across all the columns right before it. */
				if (made->count == 0 && made->float_count == 0 && index > 0)
					cursor -= below < child->margin[CSS_TOP] ? below : child->margin[CSS_TOP];
				child->y = cursor + child->margin[CSS_TOP];
				below = child->margin[CSS_BOTTOM];
				cursor = child->y + multicol_outer(child) + below;
				((struct multicol_segment *)wb_vector_at(&segments, index + 1U))->flow_top = original_y + original_outer + lead;
				break;
			}
			spanned++;
		}
	}

	/* The boxes go where the cut put them. */
	memset(&result, 0, sizeof(result));
	result.leaves = list;
	result.count = flow.leaves.count;
	result.floats = floats;
	result.float_count = flow.floats.count;
	result.pieces = pieces.count > 0 ? wb_vector_at(&pieces, 0) : NULL;
	multicol_apply(tree, box, &result, 0, 0, 0, 1, 0);
	/* The columns' height, which a box of a height of its own that aligns its content needs too. */
	if (definite < 0 || layout_content_valign(box) >= 0)
		box->height = cursor;

done:
	wb_vector_release(&pieces);
	wb_vector_release(&segments);
	wb_vector_release(&flow.floats);
	wb_vector_release(&flow.leaves);
	return error;
}
