/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Positioned boxes: the placing of absolutely positioned and fixed boxes
 * in their containing blocks (CSS 2 §10.3.7 and §10.6.4, simplified), and
 * the painting order of every positioned box.
 *
 * A box out of the flow is placed after the normal flow, in tree order, so
 * its containing block (the padding box of its nearest positioned
 * ancestor, or the viewport's rectangle at the top of the document) is
 * already placed.  An auto width with left or right auto shrinks to fit:
 * the box is laid out once very wide to measure its content, then at the
 * room it has, bounded below by content that cannot break.  A fixed box
 * is placed like an absolute one against the viewport's rectangle and
 * scrolls with the page in this pass.
 *
 * The painting order lists every positioned box, and every block that
 * makes a stacking context (stacked as a positioned box with z-index 0), as
 * a layer.  A box with an explicit z-index, or with an opacity, a
 * transform, a fixed position and the like (layout_makes_context), makes a
 * stacking context of its own, which holds its descendants' layers: a box
 * under such an ancestor stays in that ancestor's outer stacking level;
 * this keeps the whole subtree above or below the ancestor's siblings.
 * Within a level, tree order keeps an ancestor before its positioned
 * descendants.  The negative levels are painted first, then the normal
 * flow, then level zero and the positive levels.
 * A context other than the page's is painted as its root's background and
 * borders, its negative levels, its root's content, then its level zero
 * and positive levels.
 */

#include "layout/layout.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#include <errno.h>
#include <string.h>

static uint32_t position_pass_serial;

static layout_unit position_outer_height(const struct layout_box *box);
static int position_beyond_scroll(const struct layout_box *box);
static void position_document_grow(struct layout_tree *tree, const struct layout_box *box, layout_unit bottom_edge);

/* Makes the document tall enough for the boxes out of the flow below a box that kept its layout (they were placed by the tree it came from, and moved with it). */
static void
position_frozen_extent(
	struct layout_tree *tree,
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	layout_unit bottom_edge;

	/* Placing writes the document's height and what elements remember: never a task's. */
	assert(tree->task == NULL);

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			bottom_edge = child->y + position_outer_height(child) + child->margin[CSS_BOTTOM];
			position_document_grow(tree, child, bottom_edge);
		}
		if ((child->kind == LAYOUT_BLOCK || child->kind == LAYOUT_ANONYMOUS_BLOCK) && child->reuse_recorded && !child->out_of_flow && !child->reuse_oof)
			continue;
		position_frozen_extent(tree, child, depth + 1);
	}
}

/* The width a box is laid out in to measure its content's widest line (262144 pixels). */
#define POSITION_MEASURE_WIDTH	((layout_unit)1 << 24)

/* The widest a sum of measured widths gets: the most a layout_unit keeps. */
#define POSITION_SUM_MAX	((layout_unit)INT32_MAX)

/*
 * A containing block: the rectangle of a positioned box's padding box, or
 * of the viewport, in absolute layout units.
 */
struct position_block {
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	/* The block's writing mode and direction (what start and end mean to a box placed in it). */
	int mode;
	int direction;
};

/*
 * One positioned box with its z-index, while the painting order is sorted.
 */
struct position_entry {
	const struct layout_box *box;
	int z;
	/* Whether the box makes a stacking context of its own (an integer z-index, or what layout_makes_context names). */
	int context;
	/* The depth to search the box's descendants at. */
	int depth;
};

/*
 * One plane of a 3D rendering context being listed (the context's root and
 * each box in it that has a map of its own): how far it is toward the viewer,
 * its z-index, and its turns in the context's list.
 */
struct position_plane {
	float depth;
	int z;
	size_t first;
	size_t end;
};

/* A 3D rendering context being listed: its root, its planes in tree order and their turns. */
struct position_space {
	const struct layout_box *root;
	struct wb_vector planes;
	struct wb_vector turns;
};

/* How near two planes are taken to be at the same depth (CSS pixels). */
#define POSITION_SAME_DEPTH	0.01f

/* What a measurement of a box's content changes on the box, kept to be put back (position_widths_save). */
struct position_widths {
	struct css_length width;
	struct css_length min_width;
	struct css_length max_width;
	float ratio;
	int hidden;
	layout_unit aside;
	int min_hidden;
	layout_unit min_aside;
};

/* The margins, paddings and borders a box was laid out with, kept while a measurement resolves them otherwise (position_edges_save). */
struct position_edges {
	layout_unit margin[4];
	layout_unit padding[4];
	layout_unit border[4];
};

/*
 * The floats that stand before a line while a box is measured: their widths
 * added, and the side of the last (CSS_FLOAT_NONE without one).
 */
struct position_floats {
	layout_unit width;
	int side;
};

/*
 * The lines of a box while their widths are measured with the floats beside
 * them: the line the walk over the content is on, the first line from it that
 * a forced break ends, the floats met on it, and the widest line so far.
 */
struct position_lines {
	const struct layout_box *box;
	int narrow;
	size_t at;
	size_t next_break;
	struct position_floats floats;
	layout_unit widest;
};

/*
 * One box of the top layer: where its turns, and those of what it holds,
 * are in the list they are made in before the top layer is put in order.
 */
struct position_top {
	const struct layout_box *box;
	/* The place it took in the top layer (a larger one is above). */
	int place;
	/* The depth to search the box's descendants at. */
	int depth;
	/* Where its turns start and end in that list. */
	size_t first;
	size_t end;
};

static void position_viewport_blocks(const struct layout_tree *tree, struct position_block *initial, struct position_block *port);
static int position_walk(struct layout_tree *tree, struct layout_box *box, const struct position_block *containing, const struct position_block *viewport, int depth);
static void position_top_static(struct layout_box *box);
static int position_place(struct layout_tree *tree, struct layout_box *box, const struct position_block *containing);
static int position_place_once(struct layout_tree *tree, struct layout_box *box, const struct position_block *containing);
static int position_height_limit(const struct css_length *limit, layout_unit area_height, layout_unit frame, layout_unit *bound);
static void position_content_width(struct css_length *length, layout_unit area_width, layout_unit frame);
static void position_parent_area(const struct layout_tree *tree, struct layout_box *box);
static int position_place_fallbacks(struct layout_tree *tree, struct layout_box *box, const struct position_block *containing);
static void position_forget(struct layout_box *box, int depth);
static int position_restore(struct layout_tree *tree, struct layout_box *box, const struct layout_box *saved);
static int position_fits(const struct layout_box *box, const struct position_block *containing);
static int position_aligned(int alignment);
static int position_physical(int alignment, int rtl);
static int position_self_aligned(int alignment);
static int position_static_self_block(const struct layout_box *box, const struct css_style *own);
static layout_unit position_static_align(int align, int safe, int rtl, layout_unit start, layout_unit end, layout_unit area_start, layout_unit area_end, layout_unit size);
static int position_static_self_x(const struct layout_box *box, const struct css_style *own, layout_unit frame, layout_unit area_left, layout_unit area_width, int area_rtl, layout_unit *x);
static int position_static_self_y(const struct layout_tree *tree, const struct layout_box *box, const struct css_style *own, layout_unit area_top, layout_unit area_height, layout_unit *y);
static layout_unit position_align(int alignment, int safe, int rtl, layout_unit start, layout_unit end, layout_unit margin_start, layout_unit margin_end, layout_unit size, layout_unit low, layout_unit high);
static int position_auto_margins(const struct css_style *style, struct layout_box *box, int across, layout_unit room, int rtl);
static uint32_t position_try_key(const struct css_style *style);
static uint32_t position_style_key(const struct css_style *style);
static int position_in_scroller(const struct layout_box *box);
static void position_padding_box(const struct layout_box *box, struct position_block *block);
static int position_containing_box(struct layout_tree *tree, const struct layout_box *box, struct position_block *block);
static int position_inline_rects(struct layout_tree *tree, const struct layout_box *box, struct layout_rect *first, struct layout_rect *last, int *found);
static void position_inline_cut(struct layout_rect *rect, const struct layout_box *box, int vertical, int ends);
static void position_inline_axis(layout_unit first_low, layout_unit first_high, layout_unit last_low, layout_unit last_high, int reversed, layout_unit *low, layout_unit *size);
static int position_holds_placed(const struct layout_box *box, int depth);
static int position_offset(const struct css_length *length, layout_unit size, layout_unit *value);
static layout_unit position_frame(const struct layout_box *box);
static layout_unit position_outer_height(const struct layout_box *box);
static int position_top_emit(struct wb_vector *tops, struct wb_vector *boxes);
static int position_top_place(const struct layout_box *box);
static int position_collect(const struct layout_box *box, struct wb_vector *entries, struct wb_vector *tops, int depth);
static int position_emit(const struct layout_box *root, int depth, struct wb_vector *boxes, struct wb_vector *tops, size_t *flow_index,
    struct position_space *space);
static int position_starts_space(const struct layout_box *box);
static int position_space_emit(const struct layout_box *root, int depth, struct wb_vector *boxes, struct wb_vector *tops);
static int position_plane_emit(struct position_space *space, const struct layout_box *box, int z, int depth, struct wb_vector *tops);
static void position_planes_sort(struct wb_vector *planes);
static int position_level(const struct layout_box *box, int *context);
static int position_splits(const struct layout_box *box);
static layout_unit position_measured_width(const struct layout_box *box, int narrow, const struct position_floats *before, int depth);
static void position_check_kept_width(const struct layout_box *box, int narrow, layout_unit kept, const struct position_floats *before, int depth);
static layout_unit position_columns_width(const struct layout_box *box, int depth);
static layout_unit position_block_width(const struct layout_box *child, int narrow, const struct position_floats *before, int depth);
static int position_child_orthogonal(const struct layout_box *box, const struct layout_box *child);
static int position_orthogonal_side(const struct layout_box *box, const struct layout_box *child, int side);
static layout_unit position_orthogonal_frame(const struct layout_box *box, const struct layout_box *child);
static int position_orthogonal_wanted(const struct layout_tree *tree, const struct layout_box *box);
static layout_unit position_limited_width(const struct layout_box *box, layout_unit width);
static layout_unit position_fixed_frame(const struct layout_box *box);
static layout_unit position_upright_frame(const struct layout_box *box, int fixed);
static layout_unit position_multicol_width(const struct layout_box *box, int narrow, layout_unit flow, layout_unit spanning);
static layout_unit position_sum(layout_unit first, layout_unit second);
static int position_floats_only(const struct layout_box *box);
static layout_unit position_beside(layout_unit margin, layout_unit floats);
static layout_unit position_side_margin(const struct layout_box *box, const struct layout_box *child, int side);
static layout_unit position_float_width(const struct layout_box *child, int narrow, int depth);
static layout_unit position_float_border(const struct layout_box *child, int narrow, int depth);
static layout_unit position_lines_width(const struct layout_box *box, int narrow, const struct position_floats *before, int depth);
static void position_lines_next(struct position_lines *lines);
static void position_lines_end(struct position_lines *lines, size_t last);
static void position_lines_walk(struct position_lines *lines, const struct layout_box *box, int depth);
static layout_unit position_line_width(const struct layout_box *box, size_t index);
static int position_bare_wanted(const struct layout_tree *tree, const struct layout_box *box, int narrowest);
static int position_measure_bare(struct layout_tree *tree, struct layout_box *box, int narrowest, layout_unit *width);
static void position_widths_save(const struct layout_box *box, struct position_widths *saved);
static void position_widths_restore(struct layout_box *box, struct css_style *own, const struct position_widths *saved);
static layout_unit position_carry(const struct layout_box *box, layout_unit frame, layout_unit upright, layout_unit height);
static layout_unit position_carried_limits(const struct layout_box *box, layout_unit frame, layout_unit upright, layout_unit basis, layout_unit width);
static void position_edges_save(const struct layout_box *box, struct position_edges *edges);
static void position_edges_restore(struct layout_box *box, const struct position_edges *edges);
static int position_row_width(struct layout_tree *tree, struct layout_box *box, layout_unit *width);
static int position_row_item(struct layout_tree *tree, const struct layout_box *box, struct layout_box *item, layout_unit *width, int *known);
static int position_height_carried(const struct layout_box *child, layout_unit *width);
static layout_unit position_sizing_height(const struct layout_box *box, layout_unit basis);
static layout_unit position_given_height(const struct layout_box *box, layout_unit basis);
static layout_unit position_content_height(const struct layout_box *box, layout_unit basis);
static layout_unit position_ancestor_height(const struct layout_box *box);
static layout_unit position_height(const struct layout_box *box, const struct css_length *length, layout_unit basis);
static void position_min_content_sizes(const struct layout_box *box, struct css_length *sizes);
static void position_min_content_under(const struct layout_tree *tree, const struct layout_box *box, struct layout_kept_narrow *held);
static int position_min_content_fits(const struct layout_box *box, const struct layout_kept_narrow *entry, const struct css_length *sizes);
static int position_min_content_same_heights(const struct layout_tree *tree, const struct layout_box *box, const struct layout_kept_narrow *entry, const struct css_length *sizes, int read);
static int position_min_content_kept(const struct layout_tree *tree, struct layout_box *box);
static void position_keep_min_content(struct layout_box *box, const struct layout_kept_narrow *held, int place);
static int position_composed_wanted(const struct layout_tree *tree, const struct layout_box *box);
static int position_composed_width(struct layout_tree *tree, struct layout_box *box, layout_unit *width);
static uint64_t position_max_content_key(const struct layout_tree *tree, const struct layout_box *box, uint64_t *rest);
static int position_max_content_kept(const struct layout_tree *tree, struct layout_box *box, uint64_t key, uint64_t rest);
static void position_keep_max_content(struct layout_box *box, const struct layout_kept_width *held, int place);
static int position_height_read(const struct layout_tree *tree, const struct layout_box *box);
static int position_height_unread(const struct layout_tree *tree, const struct layout_box *box);
static int position_height_stops(const struct layout_box *box, int depth);
static int position_height_passes(const struct layout_box *child, int all, int depth);
static int position_heights_relative(const struct css_style *style);
static uint64_t position_fold_length(uint64_t key, const struct css_length *length);
static int position_length_same(const struct css_length *first, const struct css_length *second);
static layout_unit position_fixed_padding(const struct css_length *length);

/*
 * Places every box out of the flow of a laid out tree (whose normal flow
 * has absolute positions), and makes the document tall enough for those
 * that scroll with it.
 */
int
layout_position(
	struct layout_tree *tree)
{
	struct position_block viewport;
	struct position_block port;
	int error;

	/* The initial containing block, and that of the fixed boxes. */
	if (tree->root == NULL)
		return 0;
	position_viewport_blocks(tree, &viewport, &port);

	/* Walks from the root, whose own containing block is the viewport (a new pass: no box is placed yet). */
	/* (0 is the pass of a box not placed yet: the number goes by it.) */
	do {
		tree->position_pass = (int)(portable_atomic_add_fetch(&position_pass_serial, 1, PORTABLE_RELAXED) & 0x7fffffff);
	} while (tree->position_pass == 0);
	tree->inline_block = NULL;
	error = position_walk(tree, tree->root, &viewport, &port, 0);
	if (error != 0)
		return error;

	/* Succeeded: every box is placed. */
	return 0;
}

/*
 * Places one box out of the flow now (an anchor that another box needs
 * before the walk reaches it), in the containing block its ancestors give
 * it.
 */
int
layout_position_box(
	struct layout_tree *tree,
	struct layout_box *box)
{
	struct position_block containing;
	const struct layout_box *ancestor;
	int error;

	/* Placing writes the document's height and what elements remember: never a task's. */
	assert(tree->task == NULL);

	/* Once a pass. */
	if (box->placed_pass == tree->position_pass)
		return 0;

	/* The nearest ancestor that contains it, else the viewport's rectangle. */
	containing.x = box->style->position == CSS_POSITION_FIXED ? tree->scroll_x : 0;
	containing.y = box->style->position == CSS_POSITION_FIXED ? tree->scroll_y : 0;
	containing.width = tree->viewport_width;
	containing.height = tree->viewport_height;
	containing.mode = CSS_WRITING_HORIZONTAL_TB;
	containing.direction = CSS_DIRECTION_LTR;
	for (ancestor = layout_above(box); ancestor != NULL; ancestor = layout_above(ancestor)) {
		if (box->style->position == CSS_POSITION_FIXED ? layout_contains_fixed(ancestor) : layout_contains_absolute(ancestor)) {
			/* An inline box's lines are looked at from the first: this box comes out of the walk's order. */
			tree->inline_block = NULL;
			error = position_containing_box(tree, ancestor, &containing);
			tree->inline_block = NULL;
			if (error != 0)
				return error;
			break;
		}
	}

	/* Placed there. */
	return position_place(tree, box, &containing);
}

/*
 * Lists the positioned boxes of a tree in painting order, and reports at
 * which index of the list the normal flow is painted (after the boxes
 * with a negative z-index).  boxes holds const struct layout_box pointers.
 */
int
layout_stacking_order(
	const struct layout_tree *tree,
	struct wb_vector *boxes,
	size_t *flow_index)
{
	struct wb_vector tops;
	int error;

	/* A tree with no box has nothing to list. */
	*flow_index = 0;
	if (tree->root == NULL)
		return 0;

	/* Lists the root's own stacking context, then the top layer, wherever its boxes are in the tree. */
	wb_vector_init(&tops, sizeof(struct position_top));
	error = position_emit(tree->root, 0, boxes, &tops, flow_index, NULL);
	if (error == 0 && tops.count != 0)
		error = position_top_emit(&tops, boxes);
	wb_vector_release(&tops);

	/* Reports why the order could not be listed. */
	if (error != 0)
		return error;

	/* Succeeded: the order is listed. */
	return 0;
}

/*
 * Tells whether the document's scroll brings no more of a box out of the flow into view, however far down the box goes: it
 * is fixed to the viewport or in a box that is, so that it moves with the scroll, or a box that holds it cuts what
 * passes its bottom.
 */
static int
position_beyond_scroll(
	const struct layout_box *box)
{
	const struct layout_box *up;
	unsigned axes;
	int fixed;

	/* The box, then each box up its chain of containing blocks. */
	up = box;
	while (up != NULL) {
		/* One that stays where the viewport is. */
		fixed = layout_fixed_to_viewport(up);
		if (fixed)
			return 1;

		/* One that cuts what it holds (the viewport, which the root's overflow is, cuts nothing of the document). */
		if (up != box) {
			axes = layout_clip_axes(up);
			if ((axes & LAYOUT_CLIP_Y) != 0)
				return 1;
		}

		/* The next one: where a box out of the flow is placed, or the box around one in it. */
		if (up->out_of_flow)
			up = layout_containing_box(up);
		else
			up = layout_above(up);
	}

	/* None: all of the box is the document's to scroll to. */
	return 0;
}

/*
 * Makes the document tall enough for a box out of the flow that reaches down to bottom_edge, but for one the scroll never
 * brings into view; one that lies before the side scrolled from is only remembered, for the layout to measure what of it
 * can still be scrolled to.
 */
static void
position_document_grow(
	struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit bottom_edge)
{
	int beyond;
	int before;

	/* One the scroll shows no more of: counted, one fixed to the viewport would make the document taller with each scroll. */
	beyond = position_beyond_scroll(box);
	if (beyond)
		return;

	/* One nothing scrolls to by its own box. */
	before = layout_before_scroll_start(tree, box);
	if (before) {
		if (bottom_edge > tree->before_start_bottom)
			tree->before_start_bottom = bottom_edge;
		return;
	}

	/* Any other one is held by the document. */
	if (bottom_edge > tree->document_height)
		tree->document_height = bottom_edge;
}

/*
 * Lists the boxes of the top layer after everything else, in the order they
 * went into it (tree order among equals: a ::backdrop has the place of its
 * element, and comes just before it).  tops grows while they are listed: one
 * may be inside another, and either may be the later one.
 * https://drafts.csswg.org/css-position-4/#top-layer
 */
static int
position_top_emit(
	struct wb_vector *tops,
	struct wb_vector *boxes)
{
	struct wb_vector turns;
	struct position_top *entry;
	struct position_top moved;
	size_t index;
	size_t gap;
	size_t turn;
	int error;

	/* Lists the turns of each, without those of the ones inside it, and keeps the boxes in order of their places. */
	error = 0;
	wb_vector_init(&turns, sizeof(struct layout_stack_entry));
	for (index = 0; error == 0 && index < tops->count; index++) {
		moved = *(struct position_top *)wb_vector_at(tops, index);
		moved.first = turns.count;
		error = position_emit(moved.box, moved.depth, &turns, tops, NULL, NULL);
		moved.end = turns.count;

		/* A stable insertion among those listed before it. */
		for (gap = index; gap > 0; gap--) {
			entry = wb_vector_at(tops, gap - 1U);
			if (entry->place <= moved.place)
				break;
			*(struct position_top *)wb_vector_at(tops, gap) = *entry;
		}
		*(struct position_top *)wb_vector_at(tops, gap) = moved;
	}

	/* Adds the turns in that order. */
	for (index = 0; error == 0 && index < tops->count; index++) {
		entry = wb_vector_at(tops, index);
		for (turn = entry->first; error == 0 && turn < entry->end; turn++)
			error = wb_vector_push(boxes, wb_vector_at(&turns, turn));
	}
	wb_vector_release(&turns);

	/* Reports why the top layer could not be listed. */
	if (error != 0)
		return error;

	/* Succeeded: the top layer is listed. */
	return 0;
}

/* Reports the place a box of the top layer took in it: its element's, or for a ::backdrop that of the element of the box after it. */
static int
position_top_place(
	const struct layout_box *box)
{
	/* A ::backdrop stacks where its element does, whose box is the one just after it. */
	if (box->pseudo == CSS_PSEUDO_ELEMENT_BACKDROP && box->next != NULL)
		box = box->next;

	/* A box of no element has no place of its own. */
	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;

	/* The element's place. */
	return ((const struct dom_element *)box->node)->top_place;
}

/*
 * Gives the painting order of a tree, made once and kept in the tree's arena: the walk over every box that makes it
 * is left out of each search of the boxes under a point.  The room it was made in is used again when the order is
 * made again (a change forgot it), so the arena grows only when the order is longer than it was.
 */
int
layout_stacking_kept(
	const struct layout_tree *tree,
	const struct layout_stack_entry **turns,
	size_t *count,
	size_t *flow_index)
{
	struct layout_tree *own;
	struct layout_stack_entry *room;
	struct wb_vector order;
	size_t flow;
	int error;

	/* Made already. */
	if (tree->stack_kept) {
		*turns = tree->stack_turns;
		*count = tree->stack_count;
		*flow_index = tree->stack_flow;
		return 0;
	}

	/* Made now, into the room the tree has for it or a larger one. */
	wb_vector_init(&order, sizeof(struct layout_stack_entry));
	error = layout_stacking_order(tree, &order, &flow);
	if (error != 0) {
		wb_vector_release(&order);
		return error;
	}
	own = (struct layout_tree *)tree;
	room = own->stack_turns;
	if (order.count > own->stack_room) {
		room = wb_arena_alloc(&own->arena, order.count * sizeof(*room));
		if (room == NULL) {
			wb_vector_release(&order);
			return ENOMEM;
		}
		own->stack_turns = room;
		own->stack_room = order.count;
	}
	if (order.count != 0)
		memcpy(room, wb_vector_at(&order, 0), order.count * sizeof(*room));
	own->stack_count = order.count;
	own->stack_flow = flow;
	own->stack_kept = 1;
	own->stack_serial++;
	wb_vector_release(&order);
	*turns = own->stack_count != 0 ? own->stack_turns : NULL;
	*count = own->stack_count;
	*flow_index = own->stack_flow;
	return 0;
}

/*
 * Lists the positioned boxes of one stacking context in painting order:
 * sorted by z-index (stably, so tree order among equals), and each box
 * that makes a context of its own is followed by what that context holds.
 * flow_index is set only for the root's context; any other context root
 * is listed here, split around its negative layers when it has some.
 * The boxes of the top layer are not listed, but added to tops.  space is the
 * 3D rendering context the root is in (NULL: none): the planes of it are
 * listed apart, in it, to be put in order of depth.
 */
static int
position_emit(
	const struct layout_box *root,
	int depth,
	struct wb_vector *boxes,
	struct wb_vector *tops,
	size_t *flow_index,
	struct position_space *space)
{
	struct wb_vector entries;
	struct position_entry *entry;
	struct position_entry moved;
	struct layout_stack_entry turn;
	const struct layout_box *chain_root;
	size_t index;
	size_t place;
	int split;
	int starts;
	int in_3d;
	int error;

	/* A 3D rendering context that starts here lists its planes in order of depth. */
	starts = 0;
	if (flow_index == NULL && (space == NULL || space->root != root))
		starts = position_starts_space(root);
	if (starts) {
		error = position_space_emit(root, depth, boxes, tops);
		return error;
	}

	/* The positioned boxes of the context in tree order. */
	wb_vector_init(&entries, sizeof(struct position_entry));
	error = position_collect(root, &entries, tops, depth);
	if (error != 0) {
		wb_vector_release(&entries);
		return error;
	}

	/* A stable insertion sort by z-index keeps tree order among equals. */
	for (index = 1; index < entries.count; index++) {
		entry = wb_vector_at(&entries, index);
		moved = *entry;
		for (place = index; place > 0; place--) {
			entry = wb_vector_at(&entries, place - 1U);
			if (entry->z <= moved.z)
				break;
			*(struct position_entry *)wb_vector_at(&entries, place) = *entry;
		}

		/* The entry goes into the gap. */
		*(struct position_entry *)wb_vector_at(&entries, place) = moved;
	}

	/* A context root other than the page's is painted first: whole, or only what goes under its negative layers when it has some. */
	split = 0;
	if (flow_index == NULL) {
		entry = entries.count != 0 ? wb_vector_at(&entries, 0) : NULL;
		split = entry != NULL && entry->z < 0 && position_splits(root);
		turn.box = root;
		turn.part = split ? LAYOUT_STACK_BACKGROUND : LAYOUT_STACK_WHOLE;
		error = wb_vector_push(boxes, &turn);
		if (error != 0) {
			wb_vector_release(&entries);
			return error;
		}
	}

	/* The boxes in that order, each context's own boxes after its root, the context's content after the negative ones. */
	for (index = 0; index < entries.count; index++) {
		entry = wb_vector_at(&entries, index);
		if (split && entry->z >= 0) {
			turn.box = root;
			turn.part = LAYOUT_STACK_CONTENT;
			error = wb_vector_push(boxes, &turn);
			split = 0;
			if (error != 0) {
				wb_vector_release(&entries);
				return error;
			}
		}
		/* A plane of the 3D rendering context is listed apart, in the context's order of depth. */
		in_3d = 0;
		chain_root = NULL;
		if (space != NULL)
			in_3d = layout_box_in_3d(entry->box);
		if (in_3d)
			chain_root = layout_map_root(entry->box);
		if (in_3d && chain_root == space->root) {
			error = position_plane_emit(space, entry->box, entry->z, entry->depth, tops);
		} else if (entry->context) {
			error = position_emit(entry->box, entry->depth, boxes, tops, NULL, space);
		} else {
			turn.box = entry->box;
			turn.part = LAYOUT_STACK_WHOLE;
			error = wb_vector_push(boxes, &turn);
		}
		if (error != 0) {
			wb_vector_release(&entries);
			return error;
		}

		/* The normal flow goes after the negative ones (and what they hold). */
		if (flow_index != NULL && entry->z < 0)
			*flow_index = boxes->count;
	}

	/* The content is last when no box of the context is above it. */
	if (split) {
		turn.box = root;
		turn.part = LAYOUT_STACK_CONTENT;
		error = wb_vector_push(boxes, &turn);
		if (error != 0) {
			wb_vector_release(&entries);
			return error;
		}
	}

	/* Succeeded: the order is listed. */
	wb_vector_release(&entries);
	return 0;
}

/* Tells whether a box starts a 3D rendering context: an element that keeps the depth of its children, in none itself. */
static int
position_starts_space(
	const struct layout_box *box)
{
	const struct layout_box *root;
	int preserves;

	/* A block or a replaced box of an element under the root element. */
	if ((box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_REPLACED) || box->parent == NULL || !box->node_element)
		return 0;
	preserves = css_style_preserves_3d(box->style);
	if (!preserves)
		return 0;

	/* Whether an element above keeps its depth, and so lists it. */
	root = layout_map_root(box);
	if (root != box)
		return 0;

	/* Succeeded: the context starts here. */
	return 1;
}

/*
 * Lists a 3D rendering context: the planes of it (the root's own, and each box
 * in it that has a map) from the farthest to the nearest, those at one depth by
 * z-index and then in tree order.
 */
static int
position_space_emit(
	const struct layout_box *root,
	int depth,
	struct wb_vector *boxes,
	struct wb_vector *tops)
{
	struct position_space space;
	struct position_plane *plane;
	size_t index;
	size_t turn;
	int error;

	/* The root's own plane, then those in it. */
	space.root = root;
	wb_vector_init(&space.planes, sizeof(struct position_plane));
	wb_vector_init(&space.turns, sizeof(struct layout_stack_entry));
	error = position_plane_emit(&space, root, 0, depth, tops);

	/* The planes in order of depth. */
	if (error == 0)
		position_planes_sort(&space.planes);
	for (index = 0; error == 0 && index < space.planes.count; index++) {
		plane = wb_vector_at(&space.planes, index);
		for (turn = plane->first; error == 0 && turn < plane->end; turn++)
			error = wb_vector_push(boxes, wb_vector_at(&space.turns, turn));
	}
	wb_vector_release(&space.turns);
	wb_vector_release(&space.planes);

	/* Reports why the context could not be listed. */
	if (error != 0)
		return error;

	/* Succeeded: the context is listed. */
	return 0;
}

/* Lists one plane of a 3D rendering context (a box of it with what it holds, but the planes inside it, listed after it). */
static int
position_plane_emit(
	struct position_space *space,
	const struct layout_box *box,
	int z,
	int depth,
	struct wb_vector *tops)
{
	struct position_plane plane;
	struct position_plane *held;
	struct wb_vector turns;
	size_t at;
	size_t index;
	int error;

	/* Its place among the planes is taken before those inside it take theirs. */
	memset(&plane, 0, sizeof(plane));
	plane.depth = layout_map_depth(box);
	plane.z = z;
	at = space->planes.count;
	error = wb_vector_push(&space->planes, &plane);
	if (error != 0)
		return error;

	/* Its turns, then put after those of the planes inside it. */
	wb_vector_init(&turns, sizeof(struct layout_stack_entry));
	error = position_emit(box, depth, &turns, tops, NULL, space);
	held = wb_vector_at(&space->planes, at);
	held->first = space->turns.count;
	for (index = 0; error == 0 && index < turns.count; index++)
		error = wb_vector_push(&space->turns, wb_vector_at(&turns, index));
	held = wb_vector_at(&space->planes, at);
	held->end = space->turns.count;
	wb_vector_release(&turns);

	/* Reports why the plane could not be listed. */
	if (error != 0)
		return error;

	/* Succeeded: the plane is listed. */
	return 0;
}

/* Sorts planes from the farthest to the nearest, stably, those at one depth by z-index. */
static void
position_planes_sort(
	struct wb_vector *planes)
{
	struct position_plane *entry;
	struct position_plane moved;
	size_t index;
	size_t place;
	float nearer;

	/* A stable insertion sort. */
	for (index = 1; index < planes->count; index++) {
		entry = wb_vector_at(planes, index);
		moved = *entry;
		for (place = index; place > 0; place--) {
			entry = wb_vector_at(planes, place - 1U);
			nearer = entry->depth - moved.depth;
			if (nearer < -POSITION_SAME_DEPTH)
				break;
			if (nearer <= POSITION_SAME_DEPTH && entry->z <= moved.z)
				break;
			*(struct position_plane *)wb_vector_at(planes, place) = *entry;
		}

		/* The plane goes into the gap. */
		*(struct position_plane *)wb_vector_at(planes, place) = moved;
	}
}

/*
 * Tells whether a context root's content can be painted apart from what is under its negative layers: a block that is
 * not a form control, a replaced box or a view transition's image (its background and borders go under them), or an
 * inline box (all of it goes over them: its backgrounds and borders are painted with its lines).
 */
static int
position_splits(
	const struct layout_box *box)
{
	if (box->kind == LAYOUT_INLINE)
		return 1;
	return box->kind == LAYOUT_BLOCK && box->control == DOM_CONTROL_NONE && !box->replaced && box->vt_old == NULL && box->vt_new == NULL;
}

/*
 * Lays out a box whose width is auto so it shrinks to its content: at the
 * room (minus margins, borders and padding), bounded below by its narrowest
 * broken content and above by its width without a limit
 * (layout_max_content).  A box with a width is laid out in the room as it
 * is.  The style keeps its auto width, so another room shrinks it again.
 */
int
layout_shrink_to_fit(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit room)
{
	struct css_style *own;
	struct css_length width;
	struct css_length maximum;
	layout_unit content;
	layout_unit most;
	layout_unit minimum;
	layout_unit outside;
	layout_unit available;
	int indefinite_percentage;
	int carried;
	int wanted;
	int orthogonal;
	int error;

	/* A box of the other orientation (a turned item is one) fits its content along its own inline axis when it is laid out. */
	wanted = layout_logical_wanted(tree, box);
	orthogonal = 0;
	if (wanted &&
	    (box->turned || (box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) != (tree->logical_mode == CSS_WRITING_HORIZONTAL_TB)))
		orthogonal = 1;
	if (orthogonal) {
		error = layout_block_kept(tree, box, room);
		return error;
	}

	/* A picture with only a ratio is as wide as the room, whatever its content's width. */
	if (box->style->width.unit == CSS_UNIT_AUTO && layout_replaced_fills(box)) {
		error = layout_block(tree, box, room);
		return error;
	}

	/* A percentage or stretch width is indefinite while an ancestor's intrinsic width is being measured. */
	width = box->style->width;
	indefinite_percentage = tree->measuring != 0 && (css_length_relative(&width) || width.unit == CSS_UNIT_STRETCH);
	if (width.unit != CSS_UNIT_AUTO && !indefinite_percentage) {
		error = layout_block(tree, box, room);
		return error;
	}

	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;

	/* An aspect-ratio and a definite height give an auto width, though no narrower than the content's least where that is the box's automatic minimum. */
	if (width.unit == CSS_UNIT_AUTO && !box->replaced && own->aspect_ratio > 0.0f) {
		layout_box_model(box, room);
		outside = position_frame(box);
		carried = layout_carried_width(tree, box, &content);
		if (!carried && own->height.unit == CSS_UNIT_PX) {
			content = position_carry(box, outside, position_upright_frame(box, 0), layout_from_px(own->height.value));
			carried = 1;
		}
		if (carried) {
			error = layout_ratio_floor(tree, box, &content);
			if (error != 0)
				return error;

			/* The box is laid out at that width, given for this layout only. */
			if (own->box_sizing == CSS_BOX_SIZING_BORDER)
				content += outside;
			own->width.unit = CSS_UNIT_PX;
			own->width.value = layout_to_px(content);
			own->width.offset = 0;
			error = layout_block(tree, box, room);
			own->width = width;
			return error;
		}
	}

	/* An indefinite percentage behaves as auto only for this measurement. */
	if (indefinite_percentage)
		own->width.unit = CSS_UNIT_AUTO;

	/* The content's width without a limit (the box's own max-width limits the result, not the content). */
	maximum = own->max_width;
	if (maximum.unit == CSS_UNIT_PX) {
		own->max_width.unit = CSS_UNIT_NONE;
		box->max_width_hidden = 1;
		box->max_width_aside = layout_from_px(maximum.value);

		/* A border box's limit holds the frame, which is resolved against the containing width. */
		if (own->box_sizing == CSS_BOX_SIZING_BORDER) {
			layout_box_model(box, room);
			box->max_width_aside -= position_frame(box);
		}
	}
	error = layout_max_content(tree, box, &content);
	box->max_width_hidden = 0;
	own->max_width = maximum;
	if (error != 0) {
		own->width = width;
		return error;
	}
	most = content;

	/* The room available to the content after its margins and frame. */
	layout_box_model(box, room);
	outside = position_frame(box) + box->margin[CSS_LEFT] + box->margin[CSS_RIGHT];
	available = room - outside;
	if (available < 0)
		available = 0;

	/* CSS shrink-to-fit keeps the widest unbreakable content even when the room is empty. */
	if (content > available) {
		error = layout_min_content(tree, box, &minimum);
		if (error != 0) {
			own->width = width;
			return error;
		}
		content = available;
		if (content < minimum)
			content = minimum;
		if (content > most)
			content = most;

		/* That measurement resolved the box's percentages against no room: they are of its containing block's again. */
		layout_box_model(box, room);
	}

	/* An aspect-ratio carries a minimum (or maximum) height over to the width. */
	content = position_carried_limits(box, position_frame(box), position_upright_frame(box, 0), tree->containing_height_definite ? tree->containing_height : -1, content);

	/* Under box-sizing: border-box the width given is the border box's. */
	if (own->box_sizing == CSS_BOX_SIZING_BORDER)
		content += position_frame(box);

	/* The box is laid out at that width, given for this layout only. */
	own->width.unit = CSS_UNIT_PX;
	own->width.value = layout_to_px(content);
	own->width.offset = 0;
	error = layout_block(tree, box, room);
	own->width = width;
	if (error != 0)
		return error;

	/* Succeeded: the box has shrunk to fit. */
	return 0;
}

/*
 * Measures the width an orthogonal grid item takes: its block size, laid out
 * along the inline room its row gives (the row's height when the row has a
 * fixed one, otherwise the viewport's, as a fit-content size).  The width is kept in the box as a max-content width is,
 * under what this measurement reads: a nest of such items, each measured more than once, would otherwise measure its
 * innermost one a number of times that is a power of its depth.
 */
static int
position_orthogonal_width(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	struct layout_context context;
	struct css_style *own;
	struct css_length saved_width;
	struct css_length saved_max;
	struct wb_vector floats;
	struct layout_kept_width held;
	uint64_t key;
	uint64_t rest;
	layout_unit saved_height;
	int saved_definite;
	int relative;
	int relative_padding;
	int relative_margin;
	int narrow;
	int index;
	int error;

	/* The room along the item's inline axis (a grid item uses its row's room; any other keeps the caller's). */
	saved_height = tree->containing_height;
	saved_definite = tree->containing_height_definite;
	if (box->grid_orthogonal) {
		tree->containing_height_definite = box->grid_room >= 0;
		tree->containing_height = box->grid_room >= 0 ? box->grid_room : 0;
	}

	/*
	 * Whether the item was measured before under the same sizes, in the same kind of measurement.  One with a frame that
	 * is a percentage is measured each time: its callers read the frame and the size the measurement leaves.
	 */
	relative = 0;
	for (index = 0; index < 4; index++) {
		relative_padding = css_length_relative(&box->style->padding[index]);
		relative_margin = css_length_relative(&box->style->margin[index]);
		if (relative_padding || relative_margin)
			relative = 1;
	}

	/* What it was measured under: the sizes a max-content width reads, the writing mode, and whether no room was given. */
	key = position_max_content_key(tree, box, &rest);
	narrow = 0;
	if (tree->narrowest != 0)
		narrow = 1;
	key = layout_trace_fold(key, (uint64_t)tree->logical_mode);
	key = layout_trace_fold(key, (uint64_t)narrow);

	/* Looks for the width among those kept. */
	for (index = 0; index < LAYOUT_KEPT_WIDTHS && !relative; index++) {
		if (!box->max_content[index].known || box->max_content[index].key != key)
			continue;

		/* It takes that width again, with its frame as the measurement would leave it. */
		held = box->max_content[index];
		position_keep_max_content(box, &held, index);
		if (box->grid_orthogonal)
			layout_box_model(box, 0);
		tree->containing_height = saved_height;
		tree->containing_height_definite = saved_definite;
		*width = held.width;
		return 0;
	}

	/* Percentages of the width being measured count as none. */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	saved_width = own->width;
	saved_max = own->max_width;
	if (css_length_relative(&saved_width))
		own->width.unit = CSS_UNIT_AUTO;
	if (css_length_relative(&saved_max))
		own->max_width.unit = CSS_UNIT_NONE;

	/* The item laid out in a context of its own. */
	tree->measuring++;
	layout_context_begin(tree, &context, &floats);
	error = layout_block(tree, box, 0);
	layout_context_end(tree, &context);
	tree->measuring--;
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	own->width = saved_width;
	own->max_width = saved_max;
	tree->containing_height = saved_height;
	tree->containing_height_definite = saved_definite;
	if (error != 0)
		return error;

	/* Its physical width is its block size, kept in the place of the one used longest ago. */
	held.width = box->width;
	held.known = 1;
	held.key = key;
	held.rest = key;
	if (!relative)
		position_keep_max_content(box, &held, LAYOUT_KEPT_WIDTHS - 1);

	/* Succeeded: the width is measured. */
	*width = held.width;
	return 0;
}

/*
 * Measures the width a box's content takes laid out without a limit (its
 * max-content width): the box laid out very wide, while the count of
 * measurements in progress makes the percentages inside indefinite.  The
 * width does not depend on the room the box is later laid out in, so it
 * is kept in the box, and holds while what it was measured under does.
 */
int
layout_max_content(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	struct layout_context context;
	struct wb_vector floats;
	const struct layout_box *saved_root;
	struct layout_kept_width held;
	uint64_t key;
	uint64_t rest;
	int saved_level;
	int saved_narrowest;
	int bare;
	int orthogonal;
	int kept;
	int error;

	/* The box's own keywords stand for widths of its content, which is measured without them. */
	bare = position_bare_wanted(tree, box, 0);
	if (bare) {
		error = position_measure_bare(tree, box, 0, width);
		return error;
	}

	/* Whether the box was measured before under the same sizes. */
	key = position_max_content_key(tree, box, &rest);
	kept = position_max_content_kept(tree, box, key, rest);

	/* The measurement, for the box's trace. */
	layout_trace_operation(tree, box, LAYOUT_TRACE_MAX_CONTENT, 0, kept);

	/* An orthogonal child's inline contribution in its parent's writing mode is its own block size. */
	orthogonal = position_orthogonal_wanted(tree, box);
	if (orthogonal)
		return position_orthogonal_width(tree, box, width);

	/* Such a box has its width already. */
	if (kept) {
		*width = box->max_content[0].width;
		return 0;
	}

	/*
	 * The content, laid out very wide in a formatting context of its own, so
	 * that the floats of the measurement do not stay in the context the box
	 * is in (a box that starts no context of its own is measured
	 * too, for an intrinsic width).
	 */
	tree->measuring++;
	saved_level = tree->max_content_level;
	saved_root = tree->max_content_root;
	saved_narrowest = tree->narrowest_level;
	tree->max_content_level = 0;
	tree->max_content_root = NULL;
	tree->narrowest_level = 0;
	if (tree->logical_mode == CSS_WRITING_HORIZONTAL_TB && box->physical_style == NULL) {
		tree->max_content_level = tree->measuring;
		tree->max_content_root = box;
	}
	layout_context_begin(tree, &context, &floats);
	error = layout_block(tree, box, POSITION_MEASURE_WIDTH);
	layout_context_end(tree, &context);
	tree->max_content_level = saved_level;
	tree->max_content_root = saved_root;
	tree->narrowest_level = saved_narrowest;
	if (error != 0) {
		tree->measuring--;
		return error;
	}

	/* The content's own width, with the measurement over, kept in the place of the one used longest ago. */
	held.width = position_measured_width(box, 0, NULL, 0);
	held.known = 1;
	held.key = key;
	held.rest = rest;
	position_keep_max_content(box, &held, LAYOUT_KEPT_WIDTHS - 1);
	tree->measuring--;

	/* Succeeded: the width is measured. */
	*width = held.width;
	return 0;
}

/* Forgets the intrinsic widths a box was measured to have. */
void
layout_forget_widths(
	struct layout_box *box)
{
	/* The max-content widths, and the min-content ones. */
	memset(box->max_content, 0, sizeof(box->max_content));
	memset(box->min_content, 0, sizeof(box->min_content));

	/* What changes what the box measures may change the words its text is cut into. */
	layout_cuts_discard(box);
}

/*
 * Tells whether one of a box's kept max-content widths still holds, and
 * makes it the first: it was measured under the same key, or under other
 * heights that the width of the content does not depend on.  Such a one is
 * kept under the new key from then on, so that the content is not walked
 * again for it.
 */
static int
position_max_content_kept(
	const struct layout_tree *tree,
	struct layout_box *box,
	uint64_t key,
	uint64_t rest)
{
	struct layout_kept_width held;
	int found;
	int unread;
	int index;

	/* Measured under the same sizes. */
	found = -1;
	for (index = 0; index < LAYOUT_KEPT_WIDTHS && found < 0; index++) {
		if (box->max_content[index].known && box->max_content[index].key == key)
			found = index;
	}

	/* Measured under other heights: the content is walked once for all that were. */
	for (index = 0; index < LAYOUT_KEPT_WIDTHS && found < 0; index++) {
		if (!box->max_content[index].known || box->max_content[index].rest != rest)
			continue;
		unread = position_height_unread(tree, box);
		if (!unread)
			return 0;
		found = index;
	}

	/* None. */
	if (found < 0)
		return 0;

	/* That one, first and under the key. */
	held = box->max_content[found];
	held.key = key;
	position_keep_max_content(box, &held, found);
	return 1;
}

/* Puts a max-content width first among those a box keeps, moving the ones before a place back by one, over what was in that place. */
static void
position_keep_max_content(
	struct layout_box *box,
	const struct layout_kept_width *held,
	int place)
{
	int index;

	/* The ones before it, the last first. */
	for (index = place; index > 0; index--)
		box->max_content[index] = box->max_content[index - 1];

	/* The width itself. */
	box->max_content[0] = *held;
}

/*
 * Tells whether a measurement of a box's content sets the box's own
 * keywords aside.  They stand for widths of that content, so a percentage
 * inside would otherwise be resolved twice.  narrowest tells the
 * min-content measurement, which is made whatever the box's width is; in
 * the other the keywords of the limits only count for an automatic width.
 */
static int
position_bare_wanted(
	const struct layout_tree *tree,
	const struct layout_box *box,
	int narrowest)
{
	const struct css_style *style;
	int limited;

	/* Only a horizontal box with content of its own. */
	style = box->style;
	if (box->replaced || box->physical_style != NULL || box->grid_orthogonal)
		return 0;
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB || style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* The keywords of its limits. */
	limited = layout_length_keyword(&style->min_width) || layout_length_keyword(&style->max_width);
	if (narrowest)
		return limited;

	/* The keyword of its width (min-content leaves the narrowest width). */
	if (layout_length_keyword(&style->width))
		return 1;
	return limited && style->width.unit == CSS_UNIT_AUTO;
}

/*
 * Measures a box's content with the box's own keywords set aside, and puts
 * them back.  A minimum of max-content makes the narrowest width the widest,
 * and a maximum of min-content makes the widest the narrowest (the latter is
 * what Chromium does; the specification does not say).
 */
static int
position_measure_bare(
	struct layout_tree *tree,
	struct layout_box *box,
	int narrowest,
	layout_unit *width)
{
	struct position_widths saved;
	struct css_style *own;
	int most;
	int error;

	/* The box's own copy of its style. */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	position_widths_save(box, &saved);

	/* A width of min-content is the narrowest whichever is measured. */
	if (own->width.unit == CSS_UNIT_MIN_CONTENT)
		narrowest = 1;

	/* The keywords set aside; a width in pixels stays, and so does a minimum beside it. */
	if (narrowest || own->width.unit == CSS_UNIT_MAX_CONTENT || own->width.unit == CSS_UNIT_FIT_CONTENT)
		own->width.unit = CSS_UNIT_AUTO;
	if (own->width.unit == CSS_UNIT_AUTO && layout_length_keyword(&own->min_width))
		own->min_width.unit = CSS_UNIT_AUTO;
	if (layout_length_keyword(&own->max_width))
		own->max_width.unit = CSS_UNIT_NONE;

	/* Which of the two widths the limits leave. */
	most = 0;
	if (saved.min_width.unit == CSS_UNIT_MAX_CONTENT)
		most = 1;
	if (!narrowest && saved.max_width.unit != CSS_UNIT_MIN_CONTENT)
		most = 1;

	/* The content without the keywords. */
	if (most)
		error = layout_max_content(tree, box, width);
	else
		error = layout_min_content(tree, box, width);
	position_widths_restore(box, own, &saved);
	if (error != 0)
		return error;

	/* Succeeded: the content is measured. */
	return 0;
}

/* Keeps what a measurement of a box's content changes for its time: the box's width, its limits and its ratio, and the marks of limits set aside. */
static void
position_widths_save(
	const struct layout_box *box,
	struct position_widths *saved)
{
	saved->width = box->style->width;
	saved->min_width = box->style->min_width;
	saved->max_width = box->style->max_width;
	saved->ratio = box->style->aspect_ratio;
	saved->hidden = box->max_width_hidden;
	saved->aside = box->max_width_aside;
	saved->min_hidden = box->min_width_hidden;
	saved->min_aside = box->min_width_aside;
}

/* Puts back what position_widths_save kept (own is the box's own copy of its style). */
static void
position_widths_restore(
	struct layout_box *box,
	struct css_style *own,
	const struct position_widths *saved)
{
	own->width = saved->width;
	own->min_width = saved->min_width;
	own->max_width = saved->max_width;
	own->aspect_ratio = saved->ratio;
	box->max_width_hidden = saved->hidden;
	box->max_width_aside = saved->aside;
	box->min_width_hidden = saved->min_hidden;
	box->min_width_aside = saved->min_aside;
}

/*
 * Finds the content widths that the keywords of a box's width and of its
 * limits stand for, whatever those are: without a limit (most) and as narrow
 * as it goes (least, which may be NULL when it is not wanted, as it costs a
 * measurement).  A definite height that a ratio carries over gives both: that
 * a keyword is that width is what Chromium does, not what the specification
 * says.  The pixel limits of the box do not limit its content; a percentage
 * one is left to the measurement.  The caller resolved the box's frame.
 */
int
layout_content_widths(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *most,
	layout_unit *least)
{
	struct position_widths saved;
	struct css_style *own;
	layout_unit frame;
	layout_unit upright;
	layout_unit inside;
	int carried;
	int error;

	/* What the ratio carries over from a definite height. */
	carried = layout_carried_width(tree, box, most);
	if (carried) {
		if (least != NULL)
			*least = *most;
		return 0;
	}

	/* The box's own copy of its style, and its frame before the measurement resolves that against no room. */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	frame = position_frame(box);
	upright = position_upright_frame(box, 0);
	position_widths_save(box, &saved);

	/*
	 * The width, the ratio and the limits set aside: a limit in pixels is marked, so that a grid's repeats still count
	 * with it and the measurement is kept apart from others.  A border box's limit holds the frame, so what the content
	 * has of it is the limit less the frame.
	 */
	own->width.unit = CSS_UNIT_AUTO;
	own->aspect_ratio = 0.0f;
	inside = own->box_sizing == CSS_BOX_SIZING_BORDER ? frame : 0;
	if (own->min_width.unit == CSS_UNIT_PX) {
		box->min_width_hidden = 1;
		box->min_width_aside = layout_from_px(own->min_width.value) - inside;
	}
	if (own->min_width.unit == CSS_UNIT_PX || layout_length_keyword(&own->min_width))
		own->min_width.unit = CSS_UNIT_AUTO;
	if (own->max_width.unit == CSS_UNIT_PX) {
		box->max_width_hidden = 1;
		box->max_width_aside = layout_from_px(own->max_width.value) - inside;
	}
	if (own->max_width.unit == CSS_UNIT_PX || layout_length_keyword(&own->max_width))
		own->max_width.unit = CSS_UNIT_NONE;

	/* The content without a limit, then as narrow as it goes, both with the limits marked. */
	error = layout_max_content(tree, box, most);
	if (error == 0 && least != NULL)
		error = layout_min_content(tree, box, least);
	position_widths_restore(box, own, &saved);
	if (error != 0)
		return error;

	/* The ratio carries over a minimum and a maximum height too. */
	*most = position_carried_limits(box, frame, upright, tree->containing_height_definite ? tree->containing_height : -1, *most);
	if (least != NULL)
		*least = position_carried_limits(box, frame, upright, tree->containing_height_definite ? tree->containing_height : -1, *least);

	/* Succeeded: the widths are found. */
	return 0;
}

/*
 * Finds the content width that a box's ratio carries over from a definite
 * height held within its limits, and returns 1; or returns 0 when it has no
 * ratio or no such height.  The caller resolved the box's frame.
 */
int
layout_carried_width(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit *width)
{
	const struct css_style *style;
	layout_unit basis;
	layout_unit height;
	layout_unit frame;
	int measures;

	/* Only a horizontal box with a ratio, not a picture. */
	style = box->style;
	if (box->replaced || style->aspect_ratio <= 0.0f)
		return 0;
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB || style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* The containing block's height, when it is definite (a stretch has none to fill in columns). */
	basis = -1;
	if (tree->containing_height_definite && (style->height.unit != CSS_UNIT_STRETCH || tree->in_columns == 0))
		basis = tree->containing_height;

	/*
	 * The height of the box that box-sizing names.  One that a flex container gave the box by its content is not definite
	 * for what is inside, but the box's own ratio goes by it, except while a width is measured.
	 */
	measures = layout_measures_widths(tree);
	if (style->height.unit == CSS_UNIT_PX && !measures)
		height = position_given_height(box, basis);
	else
		height = position_sizing_height(box, basis);
	if (height < 0)
		return 0;

	/* The width it gives. */
	frame = position_frame(box);
	*width = position_carry(box, frame, position_upright_frame(box, 0), height);
	return 1;
}

/* Finds the content width that a height gives through the ratio, both of the box that box-sizing names; frame and upright are the width and the height of the borders and paddings. */
static layout_unit
position_carry(
	const struct layout_box *box,
	layout_unit frame,
	layout_unit upright,
	layout_unit height)
{
	layout_unit width;
	int border;

	/* A border box is no lower than its frame, and a ratio after auto is the content box's whatever box-sizing says. */
	border = box->style->box_sizing == CSS_BOX_SIZING_BORDER;
	if (border && height < upright)
		height = upright;
	if (border && box->style->aspect_auto)
		height -= upright;

	/* The width, less the frame when the ratio is the border box's, and not below zero. */
	width = (layout_unit)((float)height * box->style->aspect_ratio);
	if (border && !box->style->aspect_auto)
		width -= frame;
	if (width < 0)
		width = 0;
	return width;
}

/* Holds a content width within what the ratio carries over from the limits of an automatic height; basis is the containing block's definite height, or -1. */
static layout_unit
position_carried_limits(
	const struct layout_box *box,
	layout_unit frame,
	layout_unit upright,
	layout_unit basis,
	layout_unit width)
{
	const struct css_style *style;
	layout_unit height;
	layout_unit limit;

	/* Only for a ratio and an automatic height. */
	style = box->style;
	if (box->replaced || style->aspect_ratio <= 0.0f || style->height.unit != CSS_UNIT_AUTO)
		return width;

	/* The maximum, then the minimum, which wins. */
	height = position_height(box, &style->max_height, basis);
	if (height >= 0) {
		limit = position_carry(box, frame, upright, height);
		if (width > limit)
			width = limit;
	}
	height = position_height(box, &style->min_height, basis);
	if (height >= 0) {
		limit = position_carry(box, frame, upright, height);
		if (width < limit)
			width = limit;
	}

	/* The width within them. */
	return width;
}

/*
 * Holds the content width of a horizontal box within what its ratio carries over from the limits of its automatic height;
 * basis is the height their percentages are of, or -1 for none.  The caller resolved the box's frame.
 */
layout_unit
layout_carried_limits(
	const struct layout_box *box,
	layout_unit basis,
	layout_unit width)
{
	/* The ratio is of the box's own axes. */
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return width;

	/* Succeeded: the width within them. */
	return position_carried_limits(box, position_frame(box), position_upright_frame(box, 0), basis, width);
}

/*
 * Tells whether a width that a box's ratio gives is raised to the narrowest
 * width of its content: it has no minimum of its own, and it does not scroll
 * (clip does not make it a scroll container).
 */
int
layout_ratio_floors(
	const struct layout_box *box)
{
	/* A minimum of its own takes the floor's place. */
	if (box->style->min_width.unit != CSS_UNIT_AUTO)
		return 0;

	/* Neither axis may scroll or hide. */
	if (box->style->overflow_x != CSS_OVERFLOW_VISIBLE && box->style->overflow_x != CSS_OVERFLOW_CLIP)
		return 0;
	if (box->style->overflow_y != CSS_OVERFLOW_VISIBLE && box->style->overflow_y != CSS_OVERFLOW_CLIP)
		return 0;

	/* Succeeded: the content holds the width up. */
	return 1;
}

/*
 * Raises a width that a box's ratio gives to the narrowest width of its
 * content, which is its automatic minimum when it shows its overflow and has
 * no minimum of its own.  The content is measured without the ratio, but
 * with the box's height, which the percentages inside are of.
 */
int
layout_ratio_floor(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	struct position_widths saved;
	struct css_style *own;
	layout_unit least;
	int floors;
	int error;

	/* A box with a minimum, or one that scrolls, has no such floor. */
	floors = layout_ratio_floors(box);
	if (!floors)
		return 0;

	/* The content's narrowest width. */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	position_widths_save(box, &saved);
	own->aspect_ratio = 0.0f;
	own->width.unit = CSS_UNIT_AUTO;
	error = layout_min_content(tree, box, &least);
	position_widths_restore(box, own, &saved);
	if (error != 0)
		return error;

	/* The width is no less. */
	if (*width < least)
		*width = least;

	/* Succeeded: the width is held. */
	return 0;
}

/* Tells whether a length is a keyword that stands for a width of the content: max-content, min-content or fit-content. */
int
layout_length_keyword(
	const struct css_length *length)
{
	/* Any of the three. */
	return length->unit == CSS_UNIT_MAX_CONTENT || length->unit == CSS_UNIT_MIN_CONTENT || length->unit == CSS_UNIT_FIT_CONTENT;
}

/* Tells whether the layout now made is the one that measures a width of the content it holds (without a limit, or as narrow as it goes), not one below or beside it. */
int
layout_measures_widths(
	const struct layout_tree *tree)
{
	/* No measurement, or the level of one of the two. */
	if (tree->measuring == 0)
		return 0;
	return tree->measuring == tree->max_content_level || tree->measuring == tree->narrowest_level;
}

/*
 * Measures a box's max-content width with its own pixel max-width set aside:
 * the max-width limits the size the box takes, not its content, which is
 * laid out without it and clamped by the caller.
 */
int
layout_max_content_unlimited(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	struct css_style *own;
	struct css_length maximum;
	layout_unit aside;
	int hidden;
	int error;

	/* Only a pixel max-width of a box in its parent's writing mode is set aside (an orthogonal box's width is its block size). */
	if (box->style->max_width.unit != CSS_UNIT_PX || box->grid_orthogonal ||
	    (box->parent != NULL && box->style->writing_mode != box->parent->style->writing_mode))
		return layout_max_content(tree, box, width);

	/* The content measured with the max-width set aside, then the style and the mark put back. */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	maximum = own->max_width;
	hidden = box->max_width_hidden;
	aside = box->max_width_aside;
	own->max_width.unit = CSS_UNIT_NONE;
	box->max_width_hidden = 1;
	box->max_width_aside = layout_from_px(maximum.value);
	if (own->box_sizing == CSS_BOX_SIZING_BORDER)
		box->max_width_aside -= position_frame(box);
	error = layout_max_content(tree, box, width);
	box->max_width_hidden = hidden;
	box->max_width_aside = aside;
	own->max_width = maximum;
	return error;
}

/* Measures the narrowest content width with every permitted line break taken. */
int
layout_min_content(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	int bare;
	int orthogonal;
	int error;

	/* The box's own keywords stand for widths of its content, which is measured without them. */
	bare = position_bare_wanted(tree, box, 1);
	if (bare) {
		error = position_measure_bare(tree, box, 1, width);
		return error;
	}

	/* The measurement, for the box's trace. */
	layout_trace_operation(tree, box, LAYOUT_TRACE_MIN_CONTENT, 0, box->replaced);

	/* A replaced item cannot break inside its own width: that is measured, not the width an earlier layout left. */
	if (box->replaced) {
		error = layout_max_content(tree, box, width);
		return error;
	}

	/* An orthogonal child's inline contribution in its parent's writing mode is its own block size. */
	orthogonal = position_orthogonal_wanted(tree, box);
	if (orthogonal)
		return position_orthogonal_width(tree, box, width);

	/* The content laid out in no room. */
	error = layout_narrowest(tree, box, width);
	if (error != 0)
		return error;

	/* A single-line row of flex items is as narrow as its items' min-content contributions side by side, whatever they would shrink to. */
	if ((box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX) &&
	    box->style->flex_wrap == CSS_FLEX_NOWRAP && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    (box->style->flex_direction == CSS_FLEX_ROW || box->style->flex_direction == CSS_FLEX_ROW_REVERSE)) {
		error = position_row_width(tree, box, width);
		if (error != 0)
			return error;
	}

	/* Succeeded: the width is measured. */
	return 0;
}

/* Keeps a box's margins, paddings and borders. */
static void
position_edges_save(
	const struct layout_box *box,
	struct position_edges *edges)
{
	memcpy(edges->margin, box->margin, sizeof(edges->margin));
	memcpy(edges->padding, box->padding, sizeof(edges->padding));
	memcpy(edges->border, box->border, sizeof(edges->border));
}

/* Puts back the margins, paddings and borders kept of a box. */
static void
position_edges_restore(
	struct layout_box *box,
	const struct position_edges *edges)
{
	memcpy(box->margin, edges->margin, sizeof(box->margin));
	memcpy(box->padding, edges->padding, sizeof(box->padding));
	memcpy(box->border, edges->border, sizeof(box->border));
}

/*
 * Lowers a single-line flex row's min-content width to the sum of its
 * items' narrowest widths.  The row was laid out already, so the height the
 * items are measured under is put back: the row's own, not the one the row
 * is in.  A row with an item this cannot sum keeps its width.
 */
static int
position_row_width(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	struct layout_box *item;
	struct position_edges edges;
	layout_unit saved_height;
	layout_unit own_height;
	layout_unit least;
	layout_unit sum;
	layout_unit gap;
	int saved_definite;
	int known;
	int items;
	int error;

	/* The row's own height, when it is definite. */
	own_height = position_content_height(box, tree->containing_height_definite ? tree->containing_height : -1);
	saved_height = tree->containing_height;
	saved_definite = tree->containing_height_definite;
	tree->containing_height = 0;
	tree->containing_height_definite = 0;
	if (own_height >= 0) {
		tree->containing_height = own_height;
		tree->containing_height_definite = 1;
	}

	/* The items' narrowest margin boxes, side by side. */
	sum = 0;
	items = 0;
	known = 1;
	error = 0;
	for (item = box->first_child; item != NULL && known; item = item->next) {
		if (item->out_of_flow)
			continue;

		/* The sum resolves the item's edges against nothing: what the item was laid out with is put back, as its content may be kept with it. */
		position_edges_save(item, &edges);
		error = position_row_item(tree, box, item, &least, &known);
		position_edges_restore(item, &edges);
		if (error != 0)
			break;
		sum += least;
		items++;
	}

	/* The row is measured under its containing block's height again. */
	tree->containing_height = saved_height;
	tree->containing_height_definite = saved_definite;
	if (error != 0)
		return error;

	/* Such a row stays as wide as it was laid out. */
	if (!known)
		return 0;

	/* A percentage gap is of nothing in a min-content size: what a calculation adds to it remains. */
	gap = 0;
	if (box->style->column_gap.unit == CSS_UNIT_PX)
		gap = layout_from_px(box->style->column_gap.value);
	if (css_length_relative(&box->style->column_gap))
		gap = layout_length_percent(0, &box->style->column_gap);
	if (items > 1 && gap > 0)
		sum += (layout_unit)(items - 1) * gap;

	/* The row is no wider than that sum. */
	if (sum < *width)
		*width = sum;

	/* Succeeded: the row's width is lowered. */
	return 0;
}

/*
 * Measures the narrowest margin box of an item of a flex row.  known is
 * cleared, with no width, for an item of another writing mode or with a
 * width that is neither in pixels nor automatic.
 */
static int
position_row_item(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_box *item,
	layout_unit *width,
	int *known)
{
	layout_unit frame;
	layout_unit margins;
	layout_unit least;
	layout_unit limit;
	int error;

	/* An item of another orientation is not summed. */
	*width = 0;
	if (item->style->writing_mode != CSS_WRITING_HORIZONTAL_TB || item->grid_orthogonal) {
		*known = 0;
		return 0;
	}

	/* The frame and the margins, their percentages of nothing, whatever width the item was last laid out in. */
	layout_box_model(item, 0);
	frame = position_frame(item);
	margins = item->margin[CSS_LEFT] + item->margin[CSS_RIGHT];

	/* The content: the width it is given, what a picture's ratio gives from the row's height, or the narrowest. */
	if (item->style->width.unit == CSS_UNIT_PX) {
		least = layout_from_px(item->style->width.value);
		if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
			least -= frame;
		if (least < 0)
			least = 0;
	} else if (item->style->width.unit == CSS_UNIT_AUTO) {
		least = -1;
		if (item->replaced) {
			error = layout_flex_picture_width(tree, box, item, &least);
			if (error != 0)
				return error;
		}
		if (least < 0) {
			error = layout_flex_item_width(tree, box, item, layout_min_content, &least);
			if (error != 0)
				return error;
		}
	} else {
		*known = 0;
		return 0;
	}

	/* An item that does not shrink takes its basis in pixels, held within its maximum, if that is wider. */
	if (item->style->flex_shrink == 0.0f && item->style->flex_basis.unit == CSS_UNIT_PX) {
		limit = layout_from_px(item->style->flex_basis.value);
		if (item->style->max_width.unit == CSS_UNIT_PX && limit > layout_from_px(item->style->max_width.value))
			limit = layout_from_px(item->style->max_width.value);
		if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= frame;
		if (least < limit)
			least = limit;
	}

	/* A picture's minimum in pixels, which its own layout leaves to the row. */
	if (item->replaced && item->style->min_width.unit == CSS_UNIT_PX) {
		limit = layout_from_px(item->style->min_width.value);
		if (item->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= frame;
		if (least < limit)
			least = limit;
	}

	/* Succeeded: the item's margin box. */
	*width = least + frame + margins;
	return 0;
}

/* Finds the definite height of a box's content, held within its minimum and maximum, or -1; basis is its containing block's definite height, or -1. */
static layout_unit
position_content_height(
	const struct layout_box *box,
	layout_unit basis)
{
	layout_unit height;

	/* A border box's height has the frame in it. */
	height = position_sizing_height(box, basis);
	if (height < 0)
		return -1;
	if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
		height -= box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (height < 0)
		height = 0;

	/* The content box's height. */
	return height;
}

/* Resolves a box's definite content height through any ancestor percentage heights, or -1 when indefinite. */
static layout_unit
position_ancestor_height(
	const struct layout_box *box)
{
	layout_unit basis;
	layout_unit height;
	int display;

	/* No ancestor or an indefinite height stops the chain. */
	if (box == NULL)
		return -1;
	if (box->height_indefinite)
		return -1;

	/* A grid or table container's height is not a direct percentage basis for its children here. */
	display = box->style->display;
	if (display == CSS_DISPLAY_GRID || display == CSS_DISPLAY_INLINE_GRID ||
	    display == CSS_DISPLAY_TABLE || display == CSS_DISPLAY_INLINE_TABLE ||
	    display == CSS_DISPLAY_TABLE_ROW || display == CSS_DISPLAY_TABLE_ROW_GROUP)
		return -1;

	/* A pixel height resolves without its parent, held within min/max limits. */
	if (box->style->height.unit == CSS_UNIT_PX) {
		height = position_sizing_height(box, -1);
		if (height < 0)
			return -1;
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
			height -= position_upright_frame(box, 1);
			if (height < 0)
				height = 0;
		}
		return height;
	}

	/* A percentage or stretch height resolves only against a definite ancestor content height. */
	if (css_length_relative(&box->style->height) || box->style->height.unit == CSS_UNIT_STRETCH) {
		basis = position_ancestor_height(box->parent);
		if (basis < 0)
			return -1;
		height = position_sizing_height(box, basis);
		if (height < 0)
			return -1;
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER) {
			height -= position_upright_frame(box, 1);
			if (height < 0)
				height = 0;
		}
		return height;
	}

	/* Any auto or intrinsic height is indefinite here. */
	return -1;
}

/* Finds the definite height of the box that box-sizing names, held within its minimum and maximum, or -1; basis is its containing block's definite height, or -1. */
static layout_unit
position_sizing_height(
	const struct layout_box *box,
	layout_unit basis)
{
	layout_unit height;

	/* A height that depends on the content is not definite. */
	if (box->height_indefinite)
		return -1;

	/* The height the box has. */
	height = position_given_height(box, basis);
	return height;
}

/*
 * Finds the height of the box that box-sizing names as its style has it, held
 * within its minimum and maximum, or -1, whether or not a flex container gave
 * it by the content; basis is the containing block's definite height, or -1.
 */
static layout_unit
position_given_height(
	const struct layout_box *box,
	layout_unit basis)
{
	layout_unit height;
	layout_unit limit;

	/* The height, in pixels or of the containing block's. */
	height = position_height(box, &box->style->height, basis);
	if (height < 0)
		return -1;

	/* The maximum, then the minimum, which wins. */
	limit = position_height(box, &box->style->max_height, basis);
	if (limit >= 0 && height > limit)
		height = limit;
	limit = position_height(box, &box->style->min_height, basis);
	if (limit >= 0 && height < limit)
		height = limit;

	/* The height within them. */
	return height;
}

/* Finds a height given in pixels, or as a percentage or stretch of a definite one (basis, or -1 when there is none); -1 for any other. */
static layout_unit
position_height(
	const struct layout_box *box,
	const struct css_length *length,
	layout_unit basis)
{
	layout_unit height;

	/* Pixels. */
	if (length->unit == CSS_UNIT_PX) {
		height = layout_from_px(length->value);
		return height;
	}

	/* A stretch height against a definite basis. */
	if (length->unit == CSS_UNIT_STRETCH && basis >= 0) {
		height = layout_stretch_height(box, basis);
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			height += box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		return height;
	}

	/* Anything but a percentage of a definite height is not definite. */
	if (!css_length_relative(length) || basis < 0)
		return -1;

	/* The percentage, not below zero. */
	height = layout_length_percent(basis, length);
	if (height < 0)
		height = 0;
	return height;
}

/*
 * Measures the width of a box's content laid out in no room, with an auto
 * width and every permitted line break taken (a min-content width before a
 * flex row's sum of its items).  The width is kept in the box with what it
 * was measured under, and a later measurement under the same sizes takes
 * it again, leaving the box's frame as the measurement would.
 */
int
layout_narrowest(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	struct css_style *own;
	struct layout_context context;
	struct wb_vector floats;
	struct css_length given;
	struct layout_kept_narrow held;
	int saved_level;
	int kept;
	int error;

	/* A box measured before under the same sizes has its width already. */
	box->min_content_asked = 1;
	kept = position_min_content_kept(tree, box);
	layout_trace_operation(tree, box, LAYOUT_TRACE_NARROWEST, 0, kept);
	if (kept) {
		layout_box_model(box, 0);
		*width = box->min_content[0].width;
		return 0;
	}

	/*
	 * What the measurement is made under.  It is put with its width once the
	 * width is measured, as a measurement of the box inside this one keeps
	 * its own.
	 */
	memset(&held, 0, sizeof(held));
	held.sizing = box->style->box_sizing;
	held.ratio = box->style->aspect_ratio;
	position_min_content_under(tree, box, &held);

	/* A box of blocks alone is as narrow as the widest of them, each of which may have its width kept. */
	if (position_composed_wanted(tree, box)) {
		error = position_composed_width(tree, box, &held.width);
		if (error != 0)
			return error;
		held.known = 1;
		position_keep_min_content(box, &held, LAYOUT_KEPT_NARROW - 1);
		*width = held.width;
		return 0;
	}

	/* Lay it out in zero room to take every allowed line break. */
	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;
	given = own->width;
	own->width.unit = CSS_UNIT_AUTO;
	tree->measuring++;
	tree->narrowest++;
	saved_level = tree->narrowest_level;
	tree->narrowest_level = tree->measuring;
	layout_context_begin(tree, &context, &floats);
	error = layout_block(tree, box, 0);
	layout_context_end(tree, &context);
	tree->narrowest_level = saved_level;
	tree->narrowest--;
	tree->measuring--;
	own->width = given;
	if (error != 0)
		return error;

	/* The widest remaining line or child, kept. */
	held.width = position_measured_width(box, 1, NULL, 0);
	held.box = box->width;
	held.known = 1;
	position_keep_min_content(box, &held, LAYOUT_KEPT_NARROW - 1);

	/* Succeeded: the width is measured. */
	*width = held.width;
	return 0;
}

/*
 * Tells whether the min-content width of a box is that of the widest of its
 * children, measured apart: a horizontal block of an automatic height that
 * holds nothing in the flow but blocks of an automatic width, no floats, with
 * no negative margins.
 */
static int
position_composed_wanted(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct css_style *style;
	const struct layout_box *child;
	int side;

	/* A block of blocks, of no size, columns or containment that its content's width goes by (a quirks document passes heights on through one). */
	style = box->style;
	if (box->kind != LAYOUT_BLOCK || box->replaced || box->children_inline || box->first_child == NULL ||
	    (style->display != CSS_DISPLAY_BLOCK && style->display != CSS_DISPLAY_LIST_ITEM) ||
	    tree->logical_mode != CSS_WRITING_HORIZONTAL_TB || box->physical_style != NULL || box->turned ||
	    style->height.unit != CSS_UNIT_AUTO || style->aspect_ratio > 0.0f || layout_containment(box) != 0U || layout_multicol_wanted(box) ||
	    (tree->document != NULL && tree->document->quirks == DOM_QUIRKS))
		return 0;

	/* Each child in the flow: one whose width goes by anything but its own content is laid out in the box. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		style = child->style;
		if ((child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK) || child->replaced || child->floating != CSS_FLOAT_NONE ||
		    child->physical_style != NULL || style->writing_mode != CSS_WRITING_HORIZONTAL_TB || style->display == CSS_DISPLAY_TABLE ||
		    style->width.unit != CSS_UNIT_AUTO || style->aspect_ratio > 0.0f ||
		    layout_length_keyword(&style->min_width) || layout_length_keyword(&style->max_width))
			return 0;
		for (side = CSS_TOP; side <= CSS_LEFT; side++) {
			if (style->margin[side].value < 0 || style->margin[side].offset < 0)
				return 0;
		}
	}
	return 1;
}

/* Measures a block's min-content width from the kept or measured widths of its children (position_composed_wanted). */
static int
position_composed_width(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit *width)
{
	struct layout_box *child;
	struct position_edges edges;
	layout_unit height;
	layout_unit widest;
	layout_unit inner;
	int definite;
	int error;

	/* The children are in a block of an automatic height. */
	height = tree->containing_height;
	definite = tree->containing_height_definite;
	tree->containing_height = 0;
	tree->containing_height_definite = 0;
	widest = 0;
	error = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;

		/* Its content, held within its limits, with its frame and its margins. */
		position_edges_save(child, &edges);
		error = layout_narrowest(tree, child, &inner);
		if (error != 0)
			break;
		layout_box_model(child, 0);
		inner = position_limited_width(child, inner);
		inner = position_sum(inner, position_fixed_frame(child));
		inner = position_sum(inner, position_side_margin(box, child, CSS_LEFT));
		inner = position_sum(inner, position_side_margin(box, child, CSS_RIGHT));

		/* The box may keep the layout it has: the child's edges are those of that layout, not of a room of nothing. */
		position_edges_restore(child, &edges);
		if (inner > widest)
			widest = inner;
	}
	tree->containing_height = height;
	tree->containing_height_definite = definite;
	if (error != 0)
		return error;

	/* Succeeded: the box's own frame, with its percentages of no room. */
	layout_box_model(box, 0);
	*width = widest;
	return 0;
}

/* Puts in a min-content measurement the sizes and the heights a box's width was measured under, or holds under. */
static void
position_min_content_under(
	const struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_kept_narrow *held)
{
	/* The box's own sizes, and its containing block's height. */
	position_min_content_sizes(box, held->sizes);
	held->containing = tree->containing_height;
	held->definite = tree->containing_height_definite;
	held->indefinite = box->height_indefinite;
	held->around = layout_given_around(tree, box);
}

/*
 * Copies the sizes of a box that its min-content measurement keeps (the
 * width is made auto for it): the minimum and maximum width, and the
 * height with its minimum and maximum.
 */
static void
position_min_content_sizes(
	const struct layout_box *box,
	struct css_length *sizes)
{
	/* The five lengths, in a fixed order. */
	sizes[0] = box->style->min_width;
	sizes[1] = box->style->max_width;
	sizes[2] = box->style->height;
	sizes[3] = box->style->min_height;
	sizes[4] = box->style->max_height;

	/* A limit set aside still bounds the repeated tracks of a grid: it stands in a unit no width takes. */
	if (box->min_width_hidden) {
		sizes[0].unit = CSS_UNIT_NORMAL;
		sizes[0].value = (float)box->min_width_aside;
		sizes[0].offset = 0;
	}
	if (box->max_width_hidden) {
		sizes[1].unit = CSS_UNIT_NORMAL;
		sizes[1].value = (float)box->max_width_aside;
		sizes[1].offset = 0;
	}
}

/*
 * Tells whether a kept min-content width was measured under the sizes of the
 * box that its width depends on whatever the heights are: the box-sizing, the
 * aspect-ratio, and the minimum and maximum width.
 */
static int
position_min_content_fits(
	const struct layout_box *box,
	const struct layout_kept_narrow *entry,
	const struct css_length *sizes)
{
	int same;
	int index;

	/* An entry that was never filled holds nothing. */
	if (!entry->known)
		return 0;

	/* What the width depends on besides the heights: the minimum and the maximum width among the sizes kept. */
	if (entry->sizing != box->style->box_sizing)
		return 0;
	if (entry->ratio != box->style->aspect_ratio)
		return 0;
	for (index = 0; index < 2; index++) {
		same = position_length_same(&sizes[index], &entry->sizes[index]);
		if (!same)
			return 0;
	}
	return 1;
}

/*
 * Tells whether a kept min-content width was measured under the same heights
 * as the box has now.  read says whether the box's layout reads its
 * containing block's height (position_height_read).
 */
static int
position_min_content_same_heights(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct layout_kept_narrow *entry,
	const struct css_length *sizes,
	int read)
{
	int same;
	int index;

	/* The box's own heights. */
	same = 1;
	for (index = 2; index < 5 && same; index++)
		same = position_length_same(&sizes[index], &entry->sizes[index]);

	/* Whether its height is indefinite, which matters only to a height it is given (by a length or a ratio). */
	if (entry->indefinite != box->height_indefinite &&
	    (box->style->height.unit != CSS_UNIT_AUTO || box->style->aspect_ratio > 0.0f))
		same = 0;

	/* The containing block's height, when the box's layout reads it (its value only matters when it is definite). */
	if (read && entry->definite != tree->containing_height_definite)
		same = 0;
	if (read && tree->containing_height_definite && entry->containing != tree->containing_height)
		same = 0;
	return same;
}

/*
 * Tells whether one of a box's kept min-content widths still holds, and makes
 * it the first: it was measured under the same sizes, box-sizing and
 * aspect-ratio, and under the same heights or under others that the width of
 * the content does not depend on (which it is kept under from then on).
 */
static int
position_min_content_kept(
	const struct layout_tree *tree,
	struct layout_box *box)
{
	struct css_length sizes[5];
	struct layout_kept_narrow held;
	uint64_t around;
	int fits;
	int same;
	int read;
	int unread;
	int walked;
	int place;

	/* A box never measured has nothing kept. */
	if (!box->min_content[0].known)
		return 0;

	/* What the box's layout reads, and the sizes it has now. */
	position_min_content_sizes(box, sizes);
	around = layout_given_around(tree, box);
	read = position_height_read(tree, box);

	/* The first that holds; the content is walked for its heights once at most. */
	unread = 0;
	walked = 0;
	for (place = 0; place < LAYOUT_KEPT_NARROW; place++) {
		fits = position_min_content_fits(box, &box->min_content[place], sizes);
		if (!fits || box->min_content[place].around != around)
			continue;
		same = position_min_content_same_heights(tree, box, &box->min_content[place], sizes, read);
		if (!same) {
			/* Under other heights, only for content that does not depend on them. */
			if (!walked) {
				unread = position_height_unread(tree, box);
				walked = 1;
			}
			if (!unread)
				continue;
		}

		/* That one, first, and under the heights of now if it holds under them. */
		held = box->min_content[place];
		if (!same)
			position_min_content_under(tree, box, &held);
		position_keep_min_content(box, &held, place);

		/* Succeeded: the kept width holds. */
		return 1;
	}

	/* None. */
	return 0;
}

/* Puts a min-content width first among those a box keeps, moving the ones before a place back by one, over what was in that place. */
static void
position_keep_min_content(
	struct layout_box *box,
	const struct layout_kept_narrow *held,
	int place)
{
	int index;

	/* The ones before it, the last first. */
	for (index = place; index > 0; index--)
		box->min_content[index] = box->min_content[index - 1];

	/* The width itself. */
	box->min_content[0] = *held;
}

/*
 * Tells whether a box's layout reads its containing block's height.  It does
 * for a percentage height of its own (a picture's too), in the coordinates
 * of another writing mode, and for a box that splits an inline, which passes
 * that height on; any other box gives what is in it its own height.
 */
static int
position_height_read(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct css_style *style;
	int split;

	/* In quirks mode, a box of an auto height passes it on. */
	if (tree->document != NULL && tree->document->quirks == DOM_QUIRKS)
		return 1;

	/* A percentage of it. */
	style = box->style;
	if (css_length_relative(&style->height) || css_length_relative(&style->min_height) || css_length_relative(&style->max_height))
		return 1;

	/* Another writing mode. */
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB || style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 1;
	if (box->physical_style != NULL || box->logical_root || box->grid_orthogonal)
		return 1;

	/* A block that splits an inline. */
	split = layout_inline_split(box);
	return split;
}

/*
 * Tells whether a box's content is as wide whatever the box's heights are,
 * and its containing block's: the box is a horizontal one without a ratio,
 * and nothing that its height reaches depends on it.
 */
static int
position_height_unread(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int split;
	int stops;

	/* Another writing mode, and a box whose own width follows from its height. */
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB || box->grid_orthogonal)
		return 0;
	if (box->replaced || box->style->aspect_ratio > 0.0f)
		return 0;

	/* A block that splits an inline passes its containing block's height on, as every block of an auto height does in quirks mode. */
	split = layout_inline_split(box);
	if (split || (tree->document != NULL && tree->document->quirks == DOM_QUIRKS))
		return 0;

	/* What the height reaches. */
	stops = position_height_stops(box, 0);
	return stops;
}

/*
 * Tells whether nothing below a box that is given a height has a width that
 * depends on it.  A height reaches the box's children, and in a flex
 * container its items' children in turn.
 */
static int
position_height_stops(
	const struct layout_box *box,
	int depth)
{
	const struct css_style *style;
	const struct layout_box *child;
	int columns;
	int all;
	int passes;

	/* Another writing mode, whose width the height is. */
	style = box->style;
	if (depth > LAYOUT_DEPTH_MAX || style->writing_mode != CSS_WRITING_HORIZONTAL_TB || box->logical_root || box->physical_style != NULL)
		return 0;

	/* Columns, which break by the height. */
	columns = layout_multicol_wanted(box);
	if (columns || style->column_count != 0)
		return 0;

	/*
	 * A flex container passes its height on to every item (all), and a
	 * column that wraps breaks its lines by it (a row that wraps does not,
	 * but is not told from it here: it is measured again).  A grid and a
	 * table size their tracks by it.
	 */
	switch (style->display) {
	case CSS_DISPLAY_INLINE:
	case CSS_DISPLAY_BLOCK:
	case CSS_DISPLAY_INLINE_BLOCK:
	case CSS_DISPLAY_LIST_ITEM:
		all = 0;
		break;
	case CSS_DISPLAY_FLEX:
	case CSS_DISPLAY_INLINE_FLEX:
		if (style->flex_wrap != CSS_FLEX_NOWRAP)
			return 0;
		all = 1;
		break;
	default:
		return 0;
	}

	/* Each child in the flow. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		passes = position_height_passes(child, all, depth);
		if (passes)
			return 0;
	}

	/* Nothing depends on it. */
	return 1;
}

/* Tells whether the height of a child's containing block reaches the width of the child or of what is in it; all tells that the child is a flex item, which is given a height too. */
static int
position_height_passes(
	const struct layout_box *child,
	int all,
	int depth)
{
	int relative;
	int stops;

	/* A picture's width and a ratio's follow from a height; an element without a box has its children stand here. */
	if (child->replaced || child->style->aspect_ratio > 0.0f || child->style->display == CSS_DISPLAY_CONTENTS)
		return 1;

	/* A child that reads the height, or lies along it. */
	relative = position_heights_relative(child->style);
	if (relative || child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 1;

	/* An inline passes the height on, as does a flex item its own. */
	if (!all && (child->style->display != CSS_DISPLAY_INLINE || child->first_child == NULL))
		return 0;
	stops = position_height_stops(child, depth + 1);
	return !stops;
}

/* Tells whether a height of a box, or its flex basis, is a percentage. */
static int
position_heights_relative(
	const struct css_style *style)
{
	/* The three heights, and the basis, which is one in a column. */
	if (css_length_relative(&style->height) || css_length_relative(&style->min_height))
		return 1;
	return css_length_relative(&style->max_height) || css_length_relative(&style->flex_basis);
}

/*
 * Hashes what a box's max-content width depends on besides its content:
 * its sizes, its box-sizing and its aspect-ratio, its containing block's
 * height when its layout reads that, and what a caller sets on the box for
 * the measurement alone (the limits set aside, and the room of an item of
 * another orientation).  rest is the hash without the heights.
 */
static uint64_t
position_max_content_key(
	const struct layout_tree *tree,
	const struct layout_box *box,
	uint64_t *rest)
{
	const struct css_style *style;
	uint64_t key;
	uint64_t around;
	float ratio;
	uint32_t bits;
	int read;

	/* The box's own widths and writing-mode orientation. */
	style = box->style;
	key = 0;
	key = position_fold_length(key, &style->width);
	key = position_fold_length(key, &style->min_width);
	key = position_fold_length(key, &style->max_width);
	key = layout_trace_fold(key, (uint64_t)style->box_sizing);
	key = layout_trace_fold(key, (uint64_t)style->writing_mode);

	/* The ratio, by its bits. */
	ratio = style->aspect_ratio;
	memcpy(&bits, &ratio, sizeof(bits));
	key = layout_trace_fold(key, bits);

	/* What is around the box. */
	around = layout_given_around(tree, box);
	key = layout_trace_fold(key, around);
	*rest = key;

	/* The box's own heights. */
	key = position_fold_length(key, &style->height);
	key = position_fold_length(key, &style->min_height);
	key = position_fold_length(key, &style->max_height);

	/* Whether its height is indefinite, which matters only to a height it is given (by a length or a ratio). */
	if (style->height.unit != CSS_UNIT_AUTO || style->aspect_ratio > 0.0f)
		key = layout_trace_fold(key, (uint64_t)box->height_indefinite);

	/* The containing block's height, when the box's layout reads it (its value only matters when it is definite). */
	read = position_height_read(tree, box);
	if (read)
		key = layout_trace_fold(key, 1U + (uint64_t)tree->containing_height_definite);
	if (read && tree->containing_height_definite)
		key = layout_trace_fold(key, (uint64_t)(int64_t)tree->containing_height);

	/* The hash. */
	return key;
}

/* Folds a length into a hash; one that is auto or none counts by its unit alone. */
static uint64_t
position_fold_length(
	uint64_t key,
	const struct css_length *length)
{
	uint32_t bits;

	/* The unit, all that an auto length or no limit says. */
	key = layout_trace_fold(key, (uint64_t)length->unit);
	if (length->unit == CSS_UNIT_AUTO || length->unit == CSS_UNIT_NONE)
		return key;

	/* The two numbers, by their bits. */
	memcpy(&bits, &length->value, sizeof(bits));
	key = layout_trace_fold(key, bits);
	memcpy(&bits, &length->offset, sizeof(bits));
	return layout_trace_fold(key, bits);
}

/* Gives the part of a padding that does not depend on a whole, the percentage taken as zero (not below zero). */
static layout_unit
position_fixed_padding(
	const struct css_length *length)
{
	layout_unit fixed;

	fixed = layout_length_percent(0, length);
	return fixed > 0 ? fixed : 0;
}

/* Tells whether two lengths are the same: their unit, value and calculated offset. */
static int
position_length_same(
	const struct css_length *first,
	const struct css_length *second)
{
	/* The unit and both numbers. */
	if (first->unit != second->unit)
		return 0;
	if (first->value != second->value)
		return 0;
	if (first->offset != second->offset)
		return 0;
	return 1;
}

/*
 * Measures the width a box laid out now holds its content at, as the measurement that made the layout reads it
 * (narrow: laid out as narrow as it goes, not without a limit), for a flex container's record of the box.
 */
layout_unit
layout_measured_width(
	const struct layout_box *box,
	int narrow)
{
	/* The walk of the content, with no floats before it. */
	return position_measured_width(box, narrow, NULL, 0);
}

/*
 * Measures the width a laid out box's content needs: its longest line, or
 * its widest child's margin box, with the floats that stand beside them.
 * narrow tells that the box was laid out as narrow as it goes, not without
 * a limit; before tells the floats before the box that stand on its first
 * line (NULL for none).
 */
static layout_unit
position_measured_width(
	const struct layout_box *box,
	int narrow,
	const struct position_floats *before,
	int depth)
{
	struct layout_natural natural;
	int fills;
	const struct layout_box *child;
	const struct position_floats *beside;
	struct position_floats around;
	layout_unit widest;
	layout_unit width;
	layout_unit left;
	layout_unit right;
	layout_unit floats_left;
	layout_unit floats_right;
	layout_unit spanning;
	layout_unit kept;
	int floats_only;
	int own_context;
	int columns;
	int given;
	int wanted;
	int verifying;
	const struct img_bitmap *picture;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* A box a flex container answered a size query of has not the content of its size: its record has the width. */
	if (box->sized && box->memo != NULL && box->memo->applied != NULL && (box->memo->applied->inner_known & (1U << narrow)) != 0U) {
		kept = box->memo->applied->inner_width[narrow];
		verifying = layout_memo_verifying();
		if (verifying)
			position_check_kept_width(box, narrow, kept, before, depth);
		return kept;
	}

	/* Size containment (or inline-size containment) gives the box the intrinsic width contain-intrinsic-width says, not its content's. */
	columns = layout_multicol_wanted(box);
	if (!box->replaced && (layout_containment(box) & 17U) != 0) {
		width = 0;
		given = layout_contained_given(box, 0, &width);
		if (columns && !given)
			width = position_multicol_width(box, narrow, width, 0);
		return width;
	}

	/*
	 * A replaced box's content is as wide as it was sized; one sized by a
	 * percentage of the width being measured is as wide as its image (a
	 * control as its natural width), since that width is indefinite.  As
	 * narrow as it goes, one that can be compressed is as wide as it was
	 * sized in no room: the percentage is of nothing.
	 */
	if (box->replaced && css_length_relative(&box->style->width)) {
		if (narrow && layout_replaced_compressible(box))
			return box->width;

		/* One that fills its containing block, and an svg, whose width without the percentage its height may give. */
		fills = layout_replaced_fills(box) || layout_svg_natural(box, &natural);
		if (fills)
			return box->width;
		picture = layout_replaced_picture(box);
		if (picture != NULL)
			return layout_from_px((float)img_natural_width(picture) * box->style->zoom_eff / layout_image_density(box));
		if (box->natural_width > 0 && box->broken == 0)
			return box->natural_width;
	}

	/* Any other replaced box. */
	if (box->replaced)
		return box->width;

	/* A grid or a table is as wide as its columns at their content's sizes. */
	if (box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID)
		return box->grid_content;
	if (box->style->display == CSS_DISPLAY_TABLE || box->style->display == CSS_DISPLAY_INLINE_TABLE)
		return box->grid_content;

	/* A formula is as wide as the content math.c placed. */
	wanted = layout_math_wanted(box);
	if (wanted)
		return box->grid_content;

	/* An operator drawn with a glyph of its size is as wide as the glyph. */
	if (box->style->math && box->math_glyph != NULL)
		return box->grid_content;

	/* A physical horizontal flex main axis is as wide as its items before they flexed. */
	if ((box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX) &&
	    ((box->style->flex_direction == CSS_FLEX_ROW || box->style->flex_direction == CSS_FLEX_ROW_REVERSE) !=
	    (box->style->writing_mode == CSS_WRITING_VERTICAL_LR))) {
		width = layout_flex_content_width(box);
		return width;
	}

	/* Flex lines that stand side by side; as narrow as it goes, such a container is as wide as its widest item, whose lines overflow it. */
	if (!narrow && (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX) &&
	    box->style->flex_wrap != CSS_FLEX_NOWRAP) {
		width = position_columns_width(box, depth);
		return width;
	}

	/* Lines, with the floats among them (a box of floats alone has none, and is measured as blocks are). */
	if (box->children_inline) {
		floats_only = position_floats_only(box);
		if (!floats_only) {
			width = position_lines_width(box, narrow, before, depth);
			if (columns)
				width = position_multicol_width(box, narrow, width, 0);
			return width;
		}
	}

	/*
	 * Blocks: each child's margin box.  The floats before a child that is no
	 * float stand side by side, and beside the child when it starts a
	 * formatting context, or on its first line when it is the anonymous
	 * block of the text that follows them; the floats after it start again.
	 * As narrow as it goes, each float stands alone.
	 */
	widest = 0;
	spanning = 0;
	floats_left = 0;
	floats_right = 0;
	around.width = 0;
	around.side = CSS_FLOAT_NONE;
	for (child = box->first_child; child != NULL; child = child->next) {
		/* A box out of the flow takes no room. */
		if (child->out_of_flow)
			continue;

		/* A box that clears the floats before it does not stand beside them. */
		if (child->style->clear == CSS_FLOAT_LEFT || child->style->clear == CSS_CLEAR_BOTH)
			floats_left = 0;
		if (child->style->clear == CSS_FLOAT_RIGHT || child->style->clear == CSS_CLEAR_BOTH)
			floats_right = 0;

		/* A float joins those of its side. */
		if (child->floating != CSS_FLOAT_NONE) {
			width = position_float_width(child, narrow, depth);
			if (!narrow) {
				if (child->floating == CSS_FLOAT_RIGHT)
					floats_right = position_sum(floats_right, width);
				else
					floats_left = position_sum(floats_left, width);
				width = position_sum(floats_left, floats_right);
				around.side = child->floating;
			}

			/* The row of floats so far, or this one alone. */
			if (width > widest)
				widest = width;
			continue;
		}

		/* A block in the flow: only the anonymous block of text takes the floats on its first line. */
		around.width = position_sum(floats_left, floats_right);
		beside = NULL;
		if (child->kind == LAYOUT_ANONYMOUS_BLOCK)
			beside = &around;
		width = position_block_width(child, narrow, beside, depth);

		/* Its margins; those of a formatting context overlap the floats beside it. */
		left = position_side_margin(box, child, CSS_LEFT);
		right = position_side_margin(box, child, CSS_RIGHT);
		if (around.width != 0) {
			own_context = layout_owns_context(child);
			if (child->replaced || own_context) {
				left = position_beside(left, floats_left);
				right = position_beside(right, floats_right);
			}
		}

		/* The widest child, and the widest of those that go across all the columns. */
		width = position_sum(width, position_sum(left, right));
		if (columns && child->style->multicol_span == 1) {
			if (width > spanning)
				spanning = width;

			/* The floats before it and after it are on the same row of the columns. */
			continue;
		}
		if (width > widest)
			widest = width;

		/* The floats after it start a row of their own. */
		floats_left = 0;
		floats_right = 0;
		around.side = CSS_FLOAT_NONE;
	}

	/* The flow of a box with columns is one column wide. */
	if (columns)
		widest = position_multicol_width(box, narrow, widest, spanning);

	/* The widest block, or the most floats side by side. */
	return widest;
}

/*
 * When verifying, the box of an answered size query has been laid out all the
 * same, so its content is there: walked, it has to be as wide as the width
 * the answer keeps.  Stops if it is not.
 */
static void
position_check_kept_width(
	const struct layout_box *box,
	int narrow,
	layout_unit kept,
	const struct position_floats *before,
	int depth)
{
	struct layout_box copy;
	layout_unit walked;

	/* A copy not marked as answered is walked into its content, which it shares. */
	copy = *box;
	copy.sized = 0;
	copy.cuts = NULL;
	walked = position_measured_width(&copy, narrow, before, depth);
	if (walked == kept)
		return;
	fprintf(stderr, "layout memo: the width an answer to a size query keeps differs from the content's (%d, walked %d, narrow %d, kind %d, %d by %d)\n",
	    kept, walked, narrow, box->kind, box->width, box->height);
	abort();
}

/*
 * Turns the width of the flow of a box with columns into the box's own: the
 * columns side by side with their gaps, and no less than what spans them all.
 *
 * As narrow as it goes, a column-width lets a column be narrower than its
 * content and only one column is counted; without a limit it is the least
 * width of a column (what Chromium does; css-multicol leaves it open).
 */
static layout_unit
position_multicol_width(
	const struct layout_box *box,
	int narrow,
	layout_unit flow,
	layout_unit spanning)
{
	layout_unit column;
	layout_unit gap;
	layout_unit width;
	int count;
	int index;

	/* The gap between the columns (a percentage is of the width being measured, and is nothing). */
	layout_multicol_geometry(box, 0, &count, &column, &gap);

	/* The width of one column. */
	column = layout_from_px(box->style->multicol_width);
	width = flow;
	if (column > 0 && (narrow ? column < width : column > width))
		width = column;

	/* The other columns, each after a gap. */
	flow = width;
	count = column > 0 && narrow ? 1 : box->style->multicol_count;
	for (index = 1; index < count; index++)
		width = position_sum(width, position_sum(gap, flow));

	/* What spans the columns is as wide as they are together. */
	if (width < spanning)
		width = spanning;
	return width;
}

/*
 * Measures the width a laid out flex container's content needs when its
 * lines stand side by side: each line's widest item, and the gaps between
 * the lines.
 */
static layout_unit
position_columns_width(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *start;
	layout_unit widest;
	layout_unit width;
	layout_unit sum;
	layout_unit gap;
	layout_unit left;
	layout_unit right;
	int items;
	int mixed;
	int measured;
	int found;
	int lines;
	int line;

	/* The items in the flow, and whether their lines follow one another in the document. */
	items = 0;
	mixed = 0;
	line = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		items++;
		if (child->item_row < line)
			mixed = 1;
		line = child->item_row;
	}

	/* Each line, whose items the layout numbered, until every item is measured. */
	sum = 0;
	measured = 0;
	lines = 0;
	start = box->first_child;
	for (line = 0; measured < items; line++) {
		/* The line's widest margin box. */
		widest = 0;
		found = 0;
		for (child = start; child != NULL; child = child->next) {
			if (child->out_of_flow)
				continue;
			if (!mixed && child->item_row > line)
				break;
			if (child->item_row != line)
				continue;
			width = position_block_width(child, 0, NULL, depth);
			left = position_side_margin(box, child, CSS_LEFT);
			right = position_side_margin(box, child, CSS_RIGHT);
			width = position_sum(width, position_sum(left, right));
			if (width > widest)
				widest = width;
			found++;
		}

		/* The next line starts where this one ended, unless the items were reordered. */
		if (!mixed)
			start = child;

		/* The line stands after those before it. */
		if (found != 0) {
			sum = position_sum(sum, widest);
			measured += found;
			lines++;
		}
	}

	/* A percentage gap is of nothing in a content size: what a calculation adds to it remains. */
	gap = 0;
	if (box->style->column_gap.unit == CSS_UNIT_PX)
		gap = layout_from_px(box->style->column_gap.value);
	if (css_length_relative(&box->style->column_gap))
		gap = layout_length_percent(0, &box->style->column_gap);
	if (gap > 0) {
		for (line = 1; line < lines; line++)
			sum = position_sum(sum, gap);
	}

	/* Reports the lines side by side. */
	return sum;
}

/* Tells whether a box holds floats, and boxes out of the flow, and nothing else. */
static int
position_floats_only(
	const struct layout_box *box)
{
	const struct layout_box *child;

	/* An empty box holds no float. */
	if (box->first_child == NULL)
		return 0;

	/* Looks for a child in the flow that is no float. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow && child->floating == CSS_FLOAT_NONE)
			return 0;
	}

	/* None. */
	return 1;
}

/* Joins a side's margin with the floats on that side: a margin overlaps them, and a negative one comes off them. */
static layout_unit
position_beside(
	layout_unit margin,
	layout_unit floats)
{
	/* A negative margin moves the box over the floats. */
	if (margin <= 0)
		return position_sum(floats, margin);

	/* A margin wider than the floats holds them. */
	if (margin > floats)
		return margin;

	/* The floats reach beyond the margin. */
	return floats;
}

/*
 * Measures a child's border box among blocks: its content measured when its
 * width is auto or a percentage (a percentage of the width being measured is
 * indefinite, so it contributes its content, as in Chromium), and its frame.
 * before tells the floats on the first line of its content.
 */
static layout_unit
position_block_width(
	const struct layout_box *child,
	int narrow,
	const struct position_floats *before,
	int depth)
{
	layout_unit width;
	int orthogonal;
	int carried;

	/* An orthogonal child laid out in its own writing mode already holds its block-axis size in child->width. */
	orthogonal = position_child_orthogonal(child->parent, child);
	if (orthogonal) {
		width = position_sum(child->width, position_orthogonal_frame(child->parent, child));
		return width;
	}

	/* The content: the width the child was given, or measured (unless its ratio gave the width from its height) and limited. */
	width = child->width;
	if (child->style->width.unit == CSS_UNIT_AUTO ||
	    css_length_relative(&child->style->width) ||
	    child->style->width.unit == CSS_UNIT_STRETCH) {
		carried = position_height_carried(child, &width);
		if (!carried) {
			width = position_measured_width(child, narrow, before, depth + 1);
			width = position_carried_limits(child, position_fixed_frame(child), position_upright_frame(child, 1), position_ancestor_height(child->parent), width);
		} else if (layout_ratio_floors(child) && !child->min_content[0].known) {
			layout_unit floor_width = position_measured_width(child, 1, before, depth + 1);
			if (width < floor_width)
				width = floor_width;
		}

		/* Caps the measured width at the content minimum before pixel limits run so min-width still wins. */
		if (child->style->max_width.unit == CSS_UNIT_MIN_CONTENT &&
		    child->min_content[0].known &&
		    width > child->min_content[0].width)
			width = child->min_content[0].width;

		width = position_limited_width(child, width);
	}

	/* The borders and paddings go around it. */
	width = position_sum(width, position_fixed_frame(child));

	/* The border box's width. */
	return width;
}

/* Tells whether a child's writing mode is orthogonal to its parent's writing mode. */
static int
position_child_orthogonal(
	const struct layout_box *box,
	const struct layout_box *child)
{
	int parent_vert;
	int child_vert;

	/* Both parent and child must exist. */
	if (box == NULL || child == NULL)
		return 0;

	/* Checks the parent's physical writing mode axis. */
	parent_vert = 0;
	if (box->physical_style != NULL) {
		if (box->physical_style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			parent_vert = 1;
	} else if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		parent_vert = 1;
	}

	/* Checks the child's physical writing mode axis. */
	child_vert = 0;
	if (child->physical_style != NULL) {
		if (child->physical_style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			child_vert = 1;
	} else if (child->style->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		child_vert = 1;
	}

	/* Reports whether the two axes are perpendicular. */
	if (parent_vert != child_vert)
		return 1;

	/* Same axis. */
	return 0;
}

/* Maps a parent's inline side to the corresponding side in an orthogonal child's physical style. */
static int
position_orthogonal_side(
	const struct layout_box *box,
	const struct layout_box *child,
	int side)
{
	/* Only a horizontal child inside a converted vertical parent has swapped style sides. */
	if (box == NULL || child == NULL || box->physical_style == NULL || child->physical_style != NULL)
		return side;

	/* sideways-lr maps line-left to physical bottom and line-right to physical top. */
	if (box->physical_style->writing_mode == CSS_WRITING_VERTICAL_LR &&
	    box->physical_style->writing_sideways != 0) {
		if (side == CSS_LEFT)
			return CSS_BOTTOM;
		if (side == CSS_RIGHT)
			return CSS_TOP;
		return side;
	}

	/* vertical-rl, vertical-lr and sideways-rl map line-left to physical top and line-right to physical bottom. */
	if (side == CSS_LEFT)
		return CSS_TOP;
	if (side == CSS_RIGHT)
		return CSS_BOTTOM;
	return side;
}

/* Computes an orthogonal child's fixed border and padding frame along its parent's inline axis. */
static layout_unit
position_orthogonal_frame(
	const struct layout_box *box,
	const struct layout_box *child)
{
	layout_unit frame;
	int left_side;
	int right_side;
	int rel_left;
	int rel_right;

	/* Starts from the frame already converted into the parent's coordinates. */
	frame = position_frame(child);
	left_side = position_orthogonal_side(box, child, CSS_LEFT);
	right_side = position_orthogonal_side(box, child, CSS_RIGHT);

	/* Replaces percentage padding on each side with its fixed part. */
	rel_left = css_length_relative(&child->style->padding[left_side]);
	if (rel_left)
		frame -= child->padding[CSS_LEFT] - position_fixed_padding(&child->style->padding[left_side]);
	rel_right = css_length_relative(&child->style->padding[right_side]);
	if (rel_right)
		frame -= child->padding[CSS_RIGHT] - position_fixed_padding(&child->style->padding[right_side]);

	/* Reports the fixed frame width along the parent's inline axis. */
	return frame;
}

/* Reports whether a direct intrinsic measurement of a box must use its orthogonal block size. */
static int
position_orthogonal_wanted(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	int box_vert;
	int tree_vert;
	int wanted;

	/* Only in-flow boxes entering a new logical domain qualify (a turned item does). */
	if (box->out_of_flow || box->logical_root)
		return 0;
	if (box->turned)
		return 1;
	if (box->physical_style != NULL)
		return 0;

	/* Compares the box's axis against the active logical layout mode. */
	box_vert = 0;
	if (box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		box_vert = 1;
	tree_vert = 0;
	if (tree->logical_mode != CSS_WRITING_HORIZONTAL_TB)
		tree_vert = 1;
	if (box_vert == tree_vert)
		return 0;

	/* Confirms that the box lays out in its own logical coordinate system. */
	wanted = layout_logical_wanted(tree, box);
	if (!wanted)
		return 0;

	/* Succeeded: the box's intrinsic contribution is its orthogonal block size. */
	return 1;
}

/*
 * Finds the content width that the ratio of a child laid out already gives
 * from its definite height, for the intrinsic width of the box it is in,
 * and returns 1; or returns 0 when it has no ratio or no such height (a
 * percentage has one in a box whose own height is given).  It is no less
 * than the narrowest width of the content, where that was the child's
 * automatic minimum.
 */
static int
position_height_carried(
	const struct layout_box *child,
	layout_unit *width)
{
	const struct css_style *style;
	layout_unit basis;
	layout_unit height;
	int floors;

	/* Only a horizontal box with a ratio, not a picture. */
	style = child->style;
	if (child->replaced || style->aspect_ratio <= 0.0f || style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		return 0;

	/* Its height. */
	basis = position_ancestor_height(child->parent);
	height = position_sizing_height(child, basis);
	if (height < 0)
		return 0;

	/* The width it gives. */
	*width = position_carry(child, position_fixed_frame(child), position_upright_frame(child, 1), height);
	floors = layout_ratio_floors(child);
	if (floors && child->min_content[0].known && *width < child->min_content[0].width)
		*width = child->min_content[0].width;
	return 1;
}

/*
 * Limits a content width by a box's own pixel max-width and min-width (the
 * min-width wins), as the width the box will take is.
 */
static layout_unit
position_limited_width(
	const struct layout_box *box,
	layout_unit width)
{
	layout_unit limit;

	/* The max-width, not below zero. */
	if (box->style->max_width.unit == CSS_UNIT_PX) {
		limit = layout_from_px(box->style->max_width.value);
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= position_fixed_frame(box);
		if (limit < 0)
			limit = 0;
		if (width > limit)
			width = limit;
	}

	/* The min-width. */
	if (box->style->min_width.unit == CSS_UNIT_PX) {
		limit = layout_from_px(box->style->min_width.value);
		if (box->style->box_sizing == CSS_BOX_SIZING_BORDER)
			limit -= position_fixed_frame(box);
		if (width < limit)
			width = limit;
	}

	/* A table's columns are as wide as they have to be, whatever its maximum. */
	if (box->style->display == CSS_DISPLAY_TABLE && box->style->max_width.unit == CSS_UNIT_PX && width < box->width)
		width = box->width;

	/* The width between them. */
	return width;
}

/*
 * Adds up a box's borders and paddings along its width while the width
 * around it is measured: a percentage padding is cyclic there, so only its
 * fixed part counts (not below zero).
 */
static layout_unit
position_fixed_frame(
	const struct layout_box *box)
{
	layout_unit frame;

	/* The frame as it was resolved, with each percentage padding replaced by its fixed part. */
	frame = position_frame(box);
	if (css_length_relative(&box->style->padding[CSS_LEFT]))
		frame -= box->padding[CSS_LEFT] - position_fixed_padding(&box->style->padding[CSS_LEFT]);
	if (css_length_relative(&box->style->padding[CSS_RIGHT]))
		frame -= box->padding[CSS_RIGHT] - position_fixed_padding(&box->style->padding[CSS_RIGHT]);

	/* The frame's width. */
	return frame;
}

/* Adds up a box's borders and paddings along its height; fixed counts only the fixed part of a percentage padding, as above. */
static layout_unit
position_upright_frame(
	const struct layout_box *box,
	int fixed)
{
	layout_unit frame;

	/* The four heights, then each percentage padding replaced. */
	frame = position_outer_height(box) - box->height;
	if (fixed && css_length_relative(&box->style->padding[CSS_TOP]))
		frame -= box->padding[CSS_TOP] - position_fixed_padding(&box->style->padding[CSS_TOP]);
	if (fixed && css_length_relative(&box->style->padding[CSS_BOTTOM]))
		frame -= box->padding[CSS_BOTTOM] - position_fixed_padding(&box->style->padding[CSS_BOTTOM]);
	return frame;
}

/* Adds two widths, held within what a width can keep. */
static layout_unit
position_sum(
	layout_unit first,
	layout_unit second)
{
	int64_t sum;

	/* Holds a sum too large for a width, either way. */
	sum = (int64_t)first + second;
	if (sum > POSITION_SUM_MAX)
		return POSITION_SUM_MAX;
	if (sum < -POSITION_SUM_MAX)
		return -POSITION_SUM_MAX;

	/* The sum. */
	return (layout_unit)sum;
}

/*
 * Gives the margin of a child's side that counts in the width measured of
 * the box it is in.  An auto margin counts as zero, since its resolved value
 * only places the child in the very wide measuring box, and a percentage as
 * its fixed part.
 */
static layout_unit
position_side_margin(
	const struct layout_box *box,
	const struct layout_box *child,
	int side)
{
	const struct css_length *margin;
	layout_unit fixed;
	int style_side;

	/* An auto margin, and a percentage (mapping sides when the child's style is physical in a logical parent). */
	style_side = position_orthogonal_side(box, child, side);
	margin = &child->style->margin[style_side];
	if (margin->unit == CSS_UNIT_AUTO)
		return 0;
	if (css_length_relative(margin)) {
		fixed = layout_length_percent(0, margin);
		return fixed;
	}

	/* In a right-to-left box the left margin took the room the box left over, and in one of a -webkit- alignment either may have: its own value counts. */
	if ((box->style->text_align_webkit || (side == CSS_LEFT && box->style->direction == CSS_DIRECTION_RTL)) &&
	    child->floating == CSS_FLOAT_NONE && !child->atomic &&
	    box->style->display != CSS_DISPLAY_FLEX && box->style->display != CSS_DISPLAY_INLINE_FLEX &&
	    box->style->display != CSS_DISPLAY_GRID && box->style->display != CSS_DISPLAY_INLINE_GRID) {
		fixed = 0;
		if (margin->unit == CSS_UNIT_PX)
			fixed = layout_from_px(margin->value);
		return fixed;
	}

	/* Any other as it was resolved. */
	return child->margin[side];
}

/*
 * Measures a float's margin box: the width it shrank to, or, when a
 * percentage of the width being measured sized it, the one its content
 * gives.
 */
static layout_unit
position_float_width(
	const struct layout_box *child,
	int narrow,
	int depth)
{
	layout_unit width;

	/* The border box, and the margins. */
	width = position_float_border(child, narrow, depth);
	width = position_sum(width, position_side_margin(child->parent, child, CSS_LEFT));
	width = position_sum(width, position_side_margin(child->parent, child, CSS_RIGHT));

	/* A float its margins move out of the content takes no room. */
	if (width < 0)
		return 0;

	/* The margin box's width. */
	return width;
}

/*
 * Measures a float's border box.  A float was measured and laid out again at
 * the width it took, so its lines may be broken by now: the width its
 * content was measured with is taken, not measured again.
 */
static layout_unit
position_float_border(
	const struct layout_box *child,
	int narrow,
	int depth)
{
	const struct layout_kept_width *kept;
	layout_unit width;
	layout_unit frame;

	/* A float no percentage or stretch of the width being measured sized is as wide as it was laid out. */
	if (!css_length_relative(&child->style->width) &&
	    !css_length_relative(&child->style->min_width) &&
	    !css_length_relative(&child->style->max_width) &&
	    child->style->width.unit != CSS_UNIT_STRETCH &&
	    child->style->min_width.unit != CSS_UNIT_STRETCH &&
	    child->style->max_width.unit != CSS_UNIT_STRETCH) {
		width = position_sum(child->width, position_frame(child));
		return width;
	}

	/* A replaced one gives its natural width. */
	if (child->replaced) {
		width = position_block_width(child, narrow, NULL, depth);
		return width;
	}

	/* An aspect-ratio and a height gave the width. */
	frame = position_fixed_frame(child);
	if (child->style->width.unit == CSS_UNIT_AUTO && child->style->aspect_ratio > 0.0f && child->style->height.unit == CSS_UNIT_PX) {
		width = position_sum(child->width, frame);
		return width;
	}

	/* The content: the width it was given in pixels, the one it was measured with, or else what it needs now. */
	kept = &child->max_content[0];
	if (child->style->width.unit == CSS_UNIT_PX) {
		width = layout_from_px(child->style->width.value);
		if (child->style->box_sizing == CSS_BOX_SIZING_BORDER)
			width -= frame;
		if (width < 0)
			width = 0;
	} else if ((narrow || child->style->width.unit == CSS_UNIT_MIN_CONTENT) &&
	    child->min_content[0].known && child->style->width.unit != CSS_UNIT_MAX_CONTENT) {
		width = child->min_content[0].width;
	} else if (kept->known && (!narrow || child->style->width.unit == CSS_UNIT_MAX_CONTENT)) {
		width = kept->width;
	} else {
		width = position_measured_width(child, narrow, NULL, depth + 1);
	}

	/* Limited by its pixel max-width and min-width, with its frame around it. */
	width = position_limited_width(child, width);
	width = position_sum(width, frame);

	/* The border box's width. */
	return width;
}

/*
 * Measures the width of a box's lines: the longest with the floats that
 * stand beside it.  A box laid out without a limit has a line for each
 * forced break, and a float belongs to the line it comes on.  As narrow as
 * it goes, each float stands alone.  before tells the floats before the
 * box, which are on its first line.
 */
static layout_unit
position_lines_width(
	const struct layout_box *box,
	int narrow,
	const struct position_floats *before,
	int depth)
{
	struct position_lines lines;
	size_t index;

	/* Vertical lines stack in physical x, so their block-axis widths add. */
	lines.widest = 0;
	if (box->vertical_inline) {
		for (index = 0; index < box->line_count; index++)
			lines.widest += box->lines[index].height;

		/* The columns the lines make. */
		return lines.widest;
	}

	/* Starts at the first line, with the floats before the box. */
	lines.box = box;
	lines.narrow = narrow;
	lines.at = 0;
	lines.next_break = 0;
	memset(&lines.floats, 0, sizeof(lines.floats));
	if (before != NULL)
		lines.floats = *before;

	/* The floats among the content, each on its line, then the lines after the last forced break. */
	position_lines_next(&lines);
	position_lines_walk(&lines, box, depth);
	position_lines_end(&lines, box->line_count);

	/* The longest line. */
	return lines.widest;
}

/* Finds the first line from the one the walk is on that a forced break ends (the count of lines when none does). */
static void
position_lines_next(
	struct position_lines *lines)
{
	/* Looks over the lines the content ran on by itself. */
	lines->next_break = lines->at;
	while (lines->next_break < lines->box->line_count && lines->box->lines[lines->next_break].break_box == NULL)
		lines->next_break++;
}

/* Ends the lines from the one the walk is on up to last: the floats met stand beside the first of them. */
static void
position_lines_end(
	struct position_lines *lines,
	size_t last)
{
	layout_unit width;

	/* The first line takes the floats, and the others none. */
	for (;
	     lines->at <= last;
	     lines->at++) {
		width = position_sum(position_line_width(lines->box, lines->at), lines->floats.width);
		if (width > lines->widest)
			lines->widest = width;
		lines->floats.width = 0;
		lines->floats.side = CSS_FLOAT_NONE;
	}
}

/* Walks a box's inline content in order: a float joins those of its line, and a forced break ends the line. */
static void
position_lines_walk(
	struct position_lines *lines,
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	layout_unit width;
	layout_unit whole;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* A box out of the flow takes no room, and the line holds an inline block or a picture. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->atomic)
			continue;

		/* The lines a forced break of this box ends (the text of a box may have more than one), then the content of an inline box. */
		if (child->floating == CSS_FLOAT_NONE) {
			while (!lines->narrow && lines->next_break < lines->box->line_count &&
			    lines->box->lines[lines->next_break].break_box == child) {
				position_lines_end(lines, lines->next_break);
				position_lines_next(lines);
			}

			/* The boxes in it. */
			position_lines_walk(lines, child, depth + 1);
			continue;
		}

		/* A float laid out as narrow as it goes stands alone. */
		width = position_float_width(child, lines->narrow, depth);
		if (lines->narrow) {
			if (width > lines->widest)
				lines->widest = width;
			continue;
		}

		/* A float that clears the one before it starts a row of its own. */
		if (lines->floats.side != CSS_FLOAT_NONE && (child->style->clear == CSS_CLEAR_BOTH || child->style->clear == lines->floats.side)) {
			whole = position_sum(position_line_width(lines->box, lines->at), lines->floats.width);
			if (whole > lines->widest)
				lines->widest = whole;
			lines->floats.width = 0;
		}

		/* The float stands beside those of its row. */
		lines->floats.width = position_sum(lines->floats.width, width);
		lines->floats.side = child->floating;
	}
}

/* Reports where a line's last piece ends, from the start of the line (zero past the last line). */
static layout_unit
position_line_width(
	const struct layout_box *box,
	size_t index)
{
	const struct layout_line *line;
	const struct layout_fragment *last;
	layout_unit width;

	/* A line past the last, or an empty one. */
	if (index >= box->line_count)
		return 0;
	line = &box->lines[index];
	if (line->fragment_count == 0)
		return 0;

	/* The piece the line ends with. */
	last = &line->fragments[line->fragment_count - 1U];

	/* A hanging marker comes after the line's pieces and ends before them. */
	if (box->marker_length != 0 && last->text == box->marker && line->fragment_count > 1U)
		last = &line->fragments[line->fragment_count - 2U];
	width = layout_pen_advance(layout_pen_advance(0, last->x), last->width);

	/* The first line is longer by its indent (a percentage of the width measured counts as none). */
	if (index == 0)
		width = layout_pen_advance(width, layout_text_indent(box, 0));

	/* The line's end. */
	return width;
}

/* Gives the initial containing block (the viewport's rectangle at the document's top left) and that of a fixed box no box contains (the viewport where the page is scrolled to). */
static void
position_viewport_blocks(
	const struct layout_tree *tree,
	struct position_block *initial,
	struct position_block *port)
{
	/* The viewport's rectangle at the document's top left. */
	initial->x = 0;
	initial->y = 0;
	initial->width = tree->viewport_width;
	initial->height = tree->viewport_height;
	initial->mode = CSS_WRITING_HORIZONTAL_TB;
	initial->direction = CSS_DIRECTION_LTR;

	/* The same where the page is scrolled to. */
	*port = *initial;
	port->x = tree->scroll_x;
	port->y = tree->scroll_y;
}

/* Places the boxes out of the flow under a box, in tree order, with the containing block its descendants have. */
static int
position_walk(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct position_block *containing,
	const struct position_block *viewport,
	int depth)
{
	struct position_block own;
	struct position_block initial;
	struct position_block port;
	struct layout_box *child;
	const struct position_block *inner;
	const struct position_block *absolute;
	const struct position_block *fixed;
	const struct layout_box *lines_block;
	size_t lines_line;
	size_t lines_item;
	int positioned;
	int fixed_holder;
	int holds;
	int top;
	int error;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* A positioned (or transformed) box is the containing block of the boxes out of the flow inside it (a transformed block, or one with a filter or containment, of the fixed ones too). */
	inner = containing;
	positioned = layout_contains_absolute(box);

	/* An inline box's place is found from its lines: not looked for when nothing under it is placed against it. */
	if (positioned && box->kind == LAYOUT_INLINE) {
		holds = position_holds_placed(box, depth);
		if (!holds)
			positioned = 0;
	}

	/* The rectangle the descendants are placed in. */
	if (positioned) {
		error = position_containing_box(tree, box, &own);
		if (error != 0)
			return error;
		inner = &own;

		/* The fixed ones too, for a box that holds them. */
		fixed_holder = layout_contains_fixed(box);
		if (fixed_holder)
			viewport = &own;
	}

	/* Each child: one out of the flow is placed first (a fixed one against the viewport), then searched. */
	for (child = box->first_child; child != NULL; child = child->next) {
		/* A foreignObject's box takes its place and transform from the svg's size, known now. */
		if (child->svg_fo != NULL && child->placed_pass != tree->position_pass) {
			error = layout_svg_foreign_fit(tree, box, child);
			if (error != 0)
				return error;
		}

		/* One in the top layer, and what is inside it, is placed in the viewport, not in the boxes above it. */
		absolute = inner;
		fixed = viewport;
		top = layout_in_top_layer(child);
		if (top) {
			position_viewport_blocks(tree, &initial, &port);
			absolute = &initial;
			fixed = &port;
		}

		/* Places the child when it is out of the flow, a fixed one against the fixed boxes' containing block. */
		if (child->out_of_flow && child->placed_pass == tree->position_pass) {
			/* An anchor of a box before it was placed for that box. */
			error = 0;
		} else if (child->out_of_flow && child->style->position == CSS_POSITION_FIXED) {
			error = position_place(tree, child, fixed);
		} else if (child->out_of_flow) {
			error = position_place(tree, child, absolute);
		} else {
			error = 0;
		}

		/* A box that could not be laid out stops the walk. */
		if (error != 0)
			return error;

		/* Its descendants (not those of a box that was taken from the previous tree, plain all the way down, unless a box above it contains some of them). */
		if (layout_reuse_frozen(tree, child) && !child->reuse_escape) {
			if (child->reuse_oof)
				position_frozen_extent(tree, child, 0);
			continue;
		}
		lines_block = tree->inline_block;
		lines_line = tree->inline_line;
		lines_item = tree->inline_item;
		error = position_walk(tree, child, absolute, fixed, depth + 1);
		if (error != 0)
			return error;

		/* A block inside had lines of its own: the boxes after the child are still looked for from the line remembered here. */
		if (lines_block != NULL && tree->inline_block != lines_block) {
			tree->inline_block = lines_block;
			tree->inline_line = lines_line;
			tree->inline_item = lines_item;
		}
	}

	/* Succeeded: the boxes under this one are placed. */
	return 0;
}

/*
 * Forgets where the parent of a box in the top layer put it: its static position is the start of its containing block, as if
 * it were beside the root element, and no grid area is its containing block.
 * https://drafts.csswg.org/css-position-4/#top-styling
 */
static void
position_top_static(
	struct layout_box *box)
{
	/* The start of the containing block (a fixed box's moves with the scroll). */
	box->static_x = 0;
	box->static_y = 0;
	box->static_scrolled = 0;

	/* No area to be aligned in. */
	box->static_x_from_right = 0;
	box->static_x_area_width = 0;
	box->static_x_align = CSS_ALIGN_AUTO;
	box->static_x_align_from_right = 0;
	box->static_y_area_height = 0;
	box->static_y_align = CSS_ALIGN_AUTO;
	box->static_line_height = 0;
	box->static_unsafe = 0;
	box->static_x_safe = 0;
	box->static_y_safe = 0;
	box->static_grid_area = 0;
	box->static_fills_parent = 0;
	box->static_fills_cb = 0;
	box->cb_set = 0;
	box->area_from_anchor = 0;
}

/*
 * Lays out and places one box out of the flow in its containing block,
 * trying its position-try-fallbacks in order when it overflows: the first
 * that fits is kept, else the box as it was.
 * https://drafts.csswg.org/css-anchor-position-1/#fallback-apply
 */
static int
position_place(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct position_block *containing)
{
	int top;
	int error;

	/* One in the top layer stands in the flow at the viewport's start, wherever its parent put it. */
	top = layout_in_top_layer(box);
	if (top)
		position_top_static(box);

	/* A fixed box in the viewport without insets sits where the flow would put it in the viewport: at the scroll the tree was built for. */
	if (box->style->position == CSS_POSITION_FIXED && !box->static_scrolled && layout_fixed_to_viewport(box)) {
		box->static_x += tree->scroll_x;
		box->static_y += tree->scroll_y;
		box->static_scrolled = 1;
	}

	/* The box, then whether position-visibility hides it. */
	error = position_place_fallbacks(tree, box, containing);
	if (error != 0)
		return error;
	box->anchor_hidden = layout_anchor_hides(tree, box) ||
	    ((box->style->position_visibility & 4) != 0 && !position_fits(box, containing));
	return 0;
}

/*
 * Whether a layout updates the position option that last fit (a rendering
 * update does; a layout a script forces does not).  Each thread has its
 * own: it belongs to the layout the thread runs.
 */
static PORTABLE_THREAD_LOCAL int position_remember = 1;

/* Tells the layouts that follow whether they update the last successful position options. */
void
layout_try_remember(
	int remember)
{
	position_remember = remember;
}

/* Tells whether the layouts this thread makes update the last successful position options (what layout_try_remember set). */
int
layout_try_remembers(void)
{
	return position_remember;
}

/* Lays out and places one box, trying its position-try-fallbacks when it overflows. */
static int
position_place_fallbacks(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct position_block *containing)
{
	struct layout_box *saved;
	struct css_style *style;
	struct css_style *copy;
	struct dom_element *element;
	uint32_t key;
	layout_unit metric[CSS_TRY_ENTRIES];
	layout_unit wide;
	layout_unit high;
	int order[CSS_TRY_ENTRIES];
	int entry;
	int index;
	int item;
	int other;
	int error;

	/* Placing writes the document's height and what elements remember: never a task's. */
	assert(tree->task == NULL);

	/* The box as it is, placed in this pass. */
	box->placed_pass = tree->position_pass;
	box->anchor_flip = 0;
	if (box->style->position_try == NULL)
		return position_place_once(tree, box, containing);

	/* Each pass starts from the style the box had before a fallback changed it. */
	if (box->try_base == NULL) {
		box->try_base = wb_arena_alloc(&tree->arena, sizeof(*box->try_base));
		if (box->try_base == NULL)
			return ENOMEM;
		*box->try_base = *box->style;

		/* The base keeps tracks of its own: the layout writes the box's, and each pass starts from these. */
		error = layout_style_keep_tracks(tree, box->try_base, box);
		if (error != 0)
			return error;
	} else {
		style = layout_style_w(tree, box);
		if (style == NULL)
			return ENOMEM;
		*style = *box->try_base;
		error = layout_box_put_tracks(tree, box, box->try_base);
		if (error != 0)
			return error;
	}
	saved = wb_arena_alloc(&tree->arena, sizeof(*saved));
	if (saved == NULL)
		return ENOMEM;
	*saved = *box;
	saved->cuts = NULL;
	saved->cut_serial = 0;

	/* The saved box has a copy of the style of its own, which the passes do not write. */
	copy = wb_arena_alloc(&tree->arena, sizeof(*copy));
	if (copy == NULL)
		return ENOMEM;
	*copy = *box->style;

	/* The saved box keeps tracks of its own too, for the box to be put back from. */
	error = layout_style_keep_tracks(tree, copy, box);
	if (error != 0)
		return error;
	saved->style = copy;
	if (!position_remember)
		tree->try_pending = 1;

	/* The position option that last fit is kept while it still fits (even when the base position fits again). */
	element = NULL;
	if (box->node != NULL && box->node->type == DOM_ELEMENT)
		element = (struct dom_element *)box->node;
	key = position_try_key(saved->style) ^ position_style_key(saved->style);
	if (element != NULL && element->anchor_last > 0 && element->anchor_last_key == key &&
	    element->anchor_last <= saved->style->position_try->count && layout_anchor_try(tree, box, element->anchor_last - 1)) {
		error = position_place_once(tree, box, containing);
		if (error != 0 || position_fits(box, containing))
			return error;
	}
	error = position_restore(tree, box, saved);
	if (error != 0)
		return error;
	error = position_place_once(tree, box, containing);
	if (error != 0 || position_fits(box, containing)) {
		/* The base position fits: nothing is remembered. */
		if (error == 0 && position_remember && box->node != NULL && box->node->type == DOM_ELEMENT)
			((struct dom_element *)box->node)->anchor_last = 0;
		return error;
	}

	/* Each fallback, from the box as it was. */

	/* position-try-order sorts the fallbacks by the size of the inset-modified containing block each gives (the largest first). */
	for (entry = 0; entry < CSS_TRY_ENTRIES; entry++) {
		order[entry] = entry;
		metric[entry] = 0;
	}
	if (saved->style->position_try_order != 0) {
		for (entry = 0; entry < saved->style->position_try->count; entry++) {
			error = position_restore(tree, box, saved);
			if (error != 0)
				return error;
			metric[entry] = -1;
			if (!layout_anchor_try(tree, box, entry))
				continue;
			error = position_place_once(tree, box, containing);
			if (error != 0)
				return error;
			wide = box->imcb[1] - box->imcb[0];
			high = box->imcb[3] - box->imcb[2];
			switch (saved->style->position_try_order) {
			case 1:
				metric[entry] = wide;
				break;
			case 2:
				metric[entry] = high;
				break;
			case 3:
				metric[entry] = containing->mode == CSS_WRITING_HORIZONTAL_TB ? high : wide;
				break;
			default:
				metric[entry] = containing->mode == CSS_WRITING_HORIZONTAL_TB ? wide : high;
				break;
			}
		}

		/* A stable insertion sort, the largest first. */
		for (entry = 1; entry < saved->style->position_try->count; entry++) {
			item = order[entry];
			for (other = entry; other > 0 && metric[order[other - 1]] < metric[item]; other--)
				order[other] = order[other - 1];
			order[other] = item;
		}
	}
	for (index = 0; index < saved->style->position_try->count; index++) {
		entry = order[index];
		error = position_restore(tree, box, saved);
		if (error != 0)
			return error;
		if (!layout_anchor_try(tree, box, entry))
			continue;
		error = position_place_once(tree, box, containing);
		if (error != 0 || position_fits(box, containing)) {
			/* The first that fits is remembered. */
			if (element != NULL && position_remember) {
				element->anchor_last = entry + 1;
				element->anchor_last_key = key;
			}
			return error;
		}
	}

	/* None fits: the last that did when the list is the same, else the box as it was. */
	error = position_restore(tree, box, saved);
	if (error != 0)
		return error;
	if (element != NULL && element->anchor_last > 0 && element->anchor_last_key == key &&
	    element->anchor_last <= saved->style->position_try->count && layout_anchor_try(tree, box, element->anchor_last - 1))
		return position_place_once(tree, box, containing);
	error = position_restore(tree, box, saved);
	if (error != 0)
		return error;
	box->anchor_flip = 0;
	return position_place_once(tree, box, containing);
}

/*
 * Ends what the records of a box and of the boxes under it say their content is as: the last placing gave the content
 * its absolute places, so the next layout makes it anew.  The sizes the records answer with stay good.
 */
static void
position_forget(
	struct layout_box *box,
	int depth)
{
	struct layout_box *child;

	/* No layout goes deeper either. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* The box's own record, then those of the boxes under it. */
	if (box->memo != NULL)
		box->memo->current = 0;
	for (child = box->first_child; child != NULL; child = child->next)
		position_forget(child, depth + 1);
}

/* Puts a box back as it was saved: its fields, and its own copy of the style with the saved one's contents.  Returns 0 or ENOMEM. */
static int
position_restore(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct layout_box *saved)
{
	const struct css_style *own;
	struct css_style *own_style;
	struct css_style *style;
	struct layout_cuts *cuts;
	uint64_t cut_serial;

	/* The box keeps the copy it owns (saved points at it as well) and the words kept for it; only the contents come back. */
	own = box->style;
	own_style = box->own_style;
	cuts = box->cuts;
	cut_serial = box->cut_serial;
	*box = *saved;
	box->style = own;
	box->own_style = own_style;
	box->cuts = cuts;
	box->cut_serial = cut_serial;

	/* What is in it stands where the last placing put it. */
	position_forget(box, 0);
	style = layout_style_w(tree, box);
	if (style == NULL)
		return ENOMEM;
	*style = *saved->style;

	/* The box's tracks are its own copies again, with what the saved style had in them. */
	return layout_box_put_tracks(tree, box, saved->style);
}

/* Tells whether a scroll container is among a box's ancestors (its containing block then reaches its scrollable overflow). */
static int
position_in_scroller(
	const struct layout_box *box)
{
	const struct layout_box *ancestor;

	for (ancestor = layout_above(box); ancestor != NULL; ancestor = layout_above(ancestor)) {
		if (ancestor->parent == NULL)
			break;
		if (ancestor->style->overflow_x != CSS_OVERFLOW_VISIBLE || ancestor->style->overflow_y != CSS_OVERFLOW_VISIBLE)
			return 1;
	}
	return 0;
}

/* Mixes a length into a hash. */
static uint32_t
position_hash_length(
	uint32_t key,
	const struct css_length *length)
{
	union {
		float number;
		uint32_t bits;
	} value;

	value.number = length->value;
	key = key * 16777619u ^ value.bits;
	key = key * 16777619u ^ (uint32_t)length->unit;
	value.number = length->offset;
	return key * 16777619u ^ value.bits;
}

/* A number that stays the same while the style that the base position and a fallback list depend on does. */
static uint32_t
position_style_key(
	const struct css_style *style)
{
	uint32_t key;
	int side;

	key = 2166136261u;
	for (side = 0; side < 4; side++) {
		key = position_hash_length(key, &style->offset[side]);
		key = position_hash_length(key, &style->margin[side]);
	}
	key = position_hash_length(key, &style->width);
	key = position_hash_length(key, &style->height);
	key = position_hash_length(key, &style->min_width);
	key = position_hash_length(key, &style->min_height);
	key = position_hash_length(key, &style->max_width);
	key = position_hash_length(key, &style->max_height);
	key = key * 16777619u ^ (uint32_t)style->position_area;
	key = key * 16777619u ^ (uint32_t)style->position_try_order;
	key = key * 16777619u ^ (uint32_t)style->justify_self;
	key = key * 16777619u ^ (uint32_t)style->align_self;
	return key;
}

/* Mixes a length into a key. */
static uint32_t
position_length_key(
	uint32_t key,
	const struct css_length *length)
{
	uint32_t bits;

	memcpy(&bits, &length->value, sizeof(bits));
	key = key * 16777619u ^ bits;
	key = key * 16777619u ^ (uint32_t)length->unit;
	return key;
}

/* A number that stays the same while a position-try-fallbacks list and the @position-try rules it names do. */
static uint32_t
position_try_key(
	const struct css_style *style)
{
	const struct css_try_list *list;
	const struct css_try_style *rule;
	uint32_t key;
	int entry;
	int tactic;
	int side;

	/* Each entry's name, tactics and area. */
	list = style->position_try;
	key = 2166136261u ^ (uint32_t)list->count;
	for (entry = 0; entry < list->count; entry++) {
		if (list->entries[entry].name != NULL)
			key = key * 16777619u ^ vm_string_hash(list->entries[entry].name);
		for (tactic = 0; tactic < list->entries[entry].tactic_count; tactic++)
			key = key * 16777619u ^ (uint32_t)list->entries[entry].tactics[tactic];
		key = key * 16777619u ^ (uint32_t)list->entries[entry].area;

		/* What the rule of a name gives. */
		rule = style->try_styles[entry];
		if (rule == NULL)
			continue;
		key = key * 16777619u ^ (uint32_t)rule->position_area;
		key = key * 16777619u ^ (uint32_t)rule->justify_self;
		key = key * 16777619u ^ (uint32_t)rule->align_self;
		for (side = 0; side < 4; side++) {
			key = position_length_key(key, &rule->offset[side]);
			key = position_length_key(key, &rule->margin[side]);
		}
		key = position_length_key(key, &rule->width);
		key = position_length_key(key, &rule->height);
	}
	return key;
}

/* Tells whether a placed box's margin box is inside its containing block. */
static int
position_fits(
	const struct layout_box *box,
	const struct position_block *containing)
{
	layout_unit x;
	layout_unit y;
	layout_unit left;
	layout_unit top;
	layout_unit right;
	layout_unit bottom;

	/* The inset-modified containing block of the placing is what it fits in. */
	(void)containing;

	/* A box a position-area had to move back inside the block did not fit. */
	if (box->area_overflow)
		return 0;

	/* The margin box against the block, where the layout placed it: a transform (of an entry animation, say) does not count. */
	x = box->x - box->transform_dx;
	y = box->y - box->transform_dy;
	left = x - box->margin[CSS_LEFT];
	top = y - box->margin[CSS_TOP];
	right = x + position_frame(box) + box->width + box->margin[CSS_RIGHT];
	bottom = y + position_outer_height(box) + box->margin[CSS_BOTTOM];
	return left >= box->imcb[0] && top >= box->imcb[2] && right <= box->imcb[1] && bottom <= box->imcb[3];
}

/*
 * Reads a min-height or max-height (pixels, or a percentage of the containing block's height) as the least or most
 * content height it allows; the frame is what a border-box limit includes.  Returns 0 for a limit that is not set.
 */
static int
position_height_limit(
	const struct css_length *limit,
	layout_unit area_height,
	layout_unit frame,
	layout_unit *bound)
{
	/* Pixels, or a percentage with its pixels. */
	if (limit->unit == CSS_UNIT_PX)
		*bound = layout_from_px(limit->value);
	else if (css_length_relative(limit))
		*bound = layout_length_percent(area_height, limit);
	else
		return 0;

	/* The content's share of it. */
	*bound -= frame;
	if (*bound < 0)
		*bound = 0;
	return 1;
}

/* Turns a border-box width (or its minimum or maximum) of pixels or a percentage into the content-box pixels it stands for. */
static void
position_content_width(
	struct css_length *length,
	layout_unit area_width,
	layout_unit frame)
{
	layout_unit width;

	/* Another unit is left as it is. */
	if (length->unit != CSS_UNIT_PX && !css_length_relative(length))
		return;

	/* The border box's width less the frame, from zero up. */
	if (length->unit == CSS_UNIT_PX)
		width = layout_from_px(length->value);
	else
		width = layout_length_percent(area_width, length);
	width -= frame;
	if (width < 0)
		width = 0;
	length->unit = CSS_UNIT_PX;
	length->value = layout_to_px(width);
	length->offset = 0;
}

/* Gives a box whose static position fills its parent's content box the area from there to the far edges (a fieldset's legend takes the room before it). */
static void
position_parent_area(
	const struct layout_tree *tree,
	struct layout_box *box)
{
	const struct layout_box *parent;
	layout_unit left;
	layout_unit top;

	/* The parent's content box, placed already. */
	parent = box->parent;
	left = parent->x + parent->border[CSS_LEFT] + parent->padding[CSS_LEFT];
	top = parent->y + parent->border[CSS_TOP] + parent->padding[CSS_TOP];

	/* A box fixed to the viewport has the scroll in its static position already (position_place): its parent's box moves with it. */
	if (box->static_scrolled) {
		left += tree->scroll_x;
		top += tree->scroll_y;
	}

	/* The static position names the area's left or right edge, and its top. */
	box->static_x_area_width = left + parent->width - box->static_x;
	if (box->static_x_from_right)
		box->static_x_area_width = box->static_x - left;
	if (box->static_x_area_width < 0)
		box->static_x_area_width = 0;
	box->static_y_area_height = top + parent->height - box->static_y;
	if (box->static_y_area_height < 0)
		box->static_y_area_height = 0;
}

/* Lays out and places one box out of the flow in its containing block. */
static int
position_place_once(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct position_block *containing)
{
	struct css_style *own;
	const struct css_length *offset;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;
	layout_unit room;
	layout_unit frame;
	layout_unit height;
	layout_unit content;
	layout_unit x;
	layout_unit y;
	layout_unit bottom_edge;
	layout_unit area_left;
	layout_unit area_top;
	layout_unit area_width;
	layout_unit area_height;
	layout_unit saved_height;
	struct css_length saved_style_height;
	struct css_length saved_box_width;
	struct css_length saved_box_min_width;
	struct css_length saved_box_max_width;
	struct css_length saved_min_height;
	struct css_length saved_max_height;
	layout_unit frame_width;
	layout_unit frame_height;
	layout_unit bound;
	layout_unit imcb_height;
	layout_unit stretch_height;
	int width_converted;
	int height_converted;
	int stretch_height_converted;
	int saved_sizing;
	int saved_width_sizing;
	struct css_length saved_width;
	struct css_length saved_orthogonal_height;
	struct css_length *across[6];
	struct css_length saved_across[6];
	size_t index;
	int saved_definite;
	int has_left;
	int has_right;
	int has_top;
	int has_bottom;
	int spec_left;
	int spec_right;
	int spec_top;
	int spec_bottom;
	int justify;
	int aligned_x;
	int aligned_y;
	int fills_y;
	int error;

	own = layout_style_w(tree, box);
	if (own == NULL)
		return ENOMEM;

	/* The position-area clamp is set again by the area. */
	box->area_clamp_x = 0;
	box->area_clamp_y = 0;
	box->area_inset_x = 0;
	box->area_inset_y = 0;
	box->area_overflow = 0;
	box->area_scrolls = position_in_scroller(box);

	/*
	 * A child of a grid or a flex container stands where a sole item would,
	 * in the container's content box.  The container laid its children out
	 * before a minimum, a maximum, an aspect ratio or its own container gave
	 * it its final size, which it has now.
	 * https://drafts.csswg.org/css-flexbox-1/#abspos-items
	 */
	if (box->static_fills_parent && box->parent != NULL)
		position_parent_area(tree, box);

	/* Insets and sizes with anchor functions are finished against the containing block. */
	if (layout_anchor_wanted(box)) {
		/* A grid area that names the containing block is what anchor() measures from. */
		if (box->static_grid_area && !box->cb_set) {
			error = layout_anchor_resolve(tree, box, box->static_x - (box->static_x_from_right ? box->static_x_area_width : 0), box->static_y,
			    box->static_x_area_width, box->static_y_area_height);
			if (error != 0)
				return error;
		} else if (box->cb_set && !box->area_from_anchor) {
			layout_unit cb_x;
			layout_unit cb_y;
			layout_unit cb_w;
			layout_unit cb_h;

			cb_x = box->cb_left_auto ? containing->x : box->cb_left;
			cb_y = box->cb_top_auto ? containing->y : box->cb_top;
			cb_w = (box->cb_right_auto ? containing->x + containing->width : box->cb_right) - cb_x;
			cb_h = (box->cb_bottom_auto ? containing->y + containing->height : box->cb_bottom) - cb_y;
			error = layout_anchor_resolve(tree, box, cb_x, cb_y, cb_w < 0 ? 0 : cb_w, cb_h < 0 ? 0 : cb_h);
			if (error != 0)
				return error;
		} else {
			error = layout_anchor_resolve(tree, box, containing->x, containing->y, containing->width, containing->height);
			if (error != 0)
				return error;
		}
	}

	/* A position-area makes an area of the grid around the anchor the containing block; anchor-center centers on the anchor. */
	if (own->position_area >= 0) {
		error = layout_anchor_area(tree, box, containing->mode, containing->direction,
		    containing->x, containing->y, containing->width, containing->height);
		if (error != 0)
			return error;
	}
	error = layout_anchor_center(tree, box, containing->x, containing->y, containing->width, containing->height);
	if (error != 0)
		return error;

	/* A definite Grid area, when supplied, is the inset containing block. */
	area_left = containing->x;
	area_top = containing->y;
	area_width = containing->width;
	area_height = containing->height;
	if (box->cb_set) {
		area_left = box->cb_left_auto ? containing->x : box->cb_left;
		area_top = box->cb_top_auto ? containing->y : box->cb_top;
		area_width = (box->cb_right_auto ? containing->x + containing->width : box->cb_right) - area_left;
		area_height = (box->cb_bottom_auto ? containing->y + containing->height : box->cb_bottom) - area_top;
		if (area_width < 0)
			area_width = 0;
		if (area_height < 0)
			area_height = 0;

		/*
		 * The static position of a grid's child is aligned in the same area.
		 * Where an edge is the grid's padding edge, the extent is known only
		 * now: the grid laid its children out before it had its own height.
		 * https://drafts.csswg.org/css-grid-1/#static-position
		 */
		if (box->static_fills_cb && !box->area_from_anchor) {
			if (box->cb_left_auto || box->cb_right_auto)
				box->static_x_area_width = area_width;
			if (box->cb_top_auto || box->cb_bottom_auto)
				box->static_y_area_height = area_height;
		}
	} else if (box->static_grid_area) {
		area_left = box->static_x -
		    (box->static_x_from_right ? box->static_x_area_width : 0);
		area_top = box->static_y;
		area_width = box->static_x_area_width;
		area_height = box->static_y_area_height;
	}

	/* The offsets that are not auto, against their containing block's size. */
	offset = own->offset;
	has_left = position_offset(&offset[CSS_LEFT], area_width, &left);
	has_right = position_offset(&offset[CSS_RIGHT], area_width, &right);
	has_top = position_offset(&offset[CSS_TOP], area_height, &top);
	has_bottom = position_offset(&offset[CSS_BOTTOM], area_height, &bottom);
	spec_left = has_left;
	spec_right = has_right;
	spec_top = has_top;
	spec_bottom = has_bottom;

	/* Under a position-area an inset that is auto is zero when the size is auto: the box fills the area's edges. */
	if (own->position_area >= 0 && box->cb_set) {
		if (own->width.unit == CSS_UNIT_AUTO) {
			if (!has_left) {
				has_left = 1;
				left = 0;
			}
			if (!has_right) {
				has_right = 1;
				right = 0;
			}
		}
		if (own->height.unit == CSS_UNIT_AUTO) {
			if (!has_top) {
				has_top = 1;
				top = 0;
			}
			if (!has_bottom) {
				has_bottom = 1;
				bottom = 0;
			}
		}
	}

	/* The containing block the insets leave: what a fallback has to fit in. */
	box->imcb[0] = area_left + (has_left ? left : 0);
	box->imcb[1] = area_left + area_width - (has_right ? right : 0);
	box->imcb[2] = area_top + (has_top ? top : 0);
	box->imcb[3] = area_top + area_height - (has_bottom ? bottom : 0);

	/* The room between the offsets that are set. */
	room = area_width;
	if (has_left)
		room -= left;
	if (has_right)
		room -= right;
	imcb_height = area_height;
	if (has_top)
		imcb_height -= top;
	if (has_bottom)
		imcb_height -= bottom;

	/* Both vertical sides auto: available height runs from the static position to the far edge, or symmetrically around a center. */
	if (!has_top && !has_bottom) {
		if (box->static_y_align == CSS_ALIGN_END ||
		    box->static_y_align == CSS_ALIGN_SELF_END) {
			imcb_height = box->static_y + box->static_y_area_height - area_top;
		} else if (box->static_y_align == CSS_ALIGN_CENTER) {
			content = box->static_y + box->static_y_area_height / 2;
			imcb_height = 2 * (content - area_top);
			if (imcb_height > 2 * (area_top + area_height - content))
				imcb_height = 2 * (area_top + area_height - content);
		} else {
			imcb_height = area_top + area_height - box->static_y;
		}
	}

	/* A static position past the containing block's far vertical side leaves nothing. */
	if (imcb_height < 0)
		imcb_height = 0;

	/* Both sides auto: the box has what its containing block leaves from its static position on, away from the side it stands at (or evenly around a center).  static_x_align_from_right says that its alignment puts it against its area's right edge, which it grows to the left of. */
	if (!has_left && !has_right && (box->static_x_align == CSS_ALIGN_AUTO || box->static_x_align_from_right)) {
		if (box->static_x_align != CSS_ALIGN_AUTO && !box->static_x_from_right)
			room = box->static_x + box->static_x_area_width - area_left;
		else if (box->static_x_from_right)
			room = box->static_x - area_left;
		else
			room = area_left + area_width - box->static_x;
	} else if (!has_left && !has_right) {
		content = box->static_x - (box->static_x_from_right ? box->static_x_area_width : 0);
		room = area_left + area_width - content;
		if (box->static_x_align == CSS_ALIGN_CENTER) {
			content += box->static_x_area_width / 2;
			room = 2 * (content - area_left);
			if (room > 2 * (area_left + area_width - content))
				room = 2 * (area_left + area_width - content);
		}
	}

	/* A table at its static position is no wider than the containing block, however far outside it the position is. */
	if (!has_left &&
	    !has_right &&
	    (own->display == CSS_DISPLAY_TABLE ||
	     own->display == CSS_DISPLAY_INLINE_TABLE) &&
	    room > area_width)
		room = area_width;

	/* A static position past the containing block's far side leaves nothing. */
	if (room < 0)
		room = 0;

	/* Auto margins are zero unless both sides are set (they then center a box of a set width). */
	if (!has_left || !has_right) {
		if (own->margin[CSS_LEFT].unit == CSS_UNIT_AUTO) {
			own->margin[CSS_LEFT].unit = CSS_UNIT_PX;
			own->margin[CSS_LEFT].value = 0.0f;
		}

		/* The same on the right. */
		if (own->margin[CSS_RIGHT].unit == CSS_UNIT_AUTO) {
			own->margin[CSS_RIGHT].unit = CSS_UNIT_PX;
			own->margin[CSS_RIGHT].value = 0.0f;
		}
	}

	/* A percentage height of the box is of its containing block's padding box. */
	saved_height = tree->containing_height;
	saved_definite = tree->containing_height_definite;
	tree->containing_height = area_height;
	tree->containing_height_definite = 1;

	/* Between two insets a self-alignment that is not normal or stretch leaves an auto size its content's (a position-area aligns by its own rules). */
	justify = position_physical(own->justify_self, own->direction == CSS_DIRECTION_RTL);
	if (own->position_area >= 0) {
		aligned_x = has_left && has_right && own->width.unit != CSS_UNIT_AUTO && position_aligned(justify);
		aligned_y = has_top && has_bottom && own->height.unit != CSS_UNIT_AUTO && position_aligned(own->align_self);
	} else {
		aligned_x = has_left && has_right && position_self_aligned(justify);
		aligned_y = has_top && has_bottom && position_self_aligned(own->align_self);
	}

	/* Vertical stretch sizes resolve against the inset-modified containing block height. */
	saved_style_height = own->height;
	saved_orthogonal_height = own->height;
	saved_sizing = own->box_sizing;
	saved_min_height = own->min_height;
	saved_max_height = own->max_height;
	stretch_height_converted = 0;
	if (own->height.unit == CSS_UNIT_STRETCH ||
	    own->min_height.unit == CSS_UNIT_STRETCH ||
	    own->max_height.unit == CSS_UNIT_STRETCH) {
		stretch_height_converted = 1;
		layout_box_model(box, area_width);
		frame_height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		stretch_height = imcb_height - box->margin[CSS_TOP] - box->margin[CSS_BOTTOM] - frame_height;
		if (stretch_height < 0)
			stretch_height = 0;
		if (saved_sizing == CSS_BOX_SIZING_BORDER)
			stretch_height += frame_height;
		if (own->height.unit == CSS_UNIT_STRETCH) {
			own->height.unit = CSS_UNIT_PX;
			own->height.value = layout_to_px(stretch_height);
			own->height.offset = 0;
		}
		if (own->min_height.unit == CSS_UNIT_STRETCH) {
			own->min_height.unit = CSS_UNIT_PX;
			own->min_height.value = layout_to_px(stretch_height);
			own->min_height.offset = 0;
		}
		if (own->max_height.unit == CSS_UNIT_STRETCH) {
			own->max_height.unit = CSS_UNIT_PX;
			own->max_height.value = layout_to_px(stretch_height);
			own->max_height.offset = 0;
		}
	}

	/* An auto height fills the room between a top and a bottom, unless it is aligned, a picture's, or made by an aspect-ratio from a width that is known. */
	fills_y = own->height.unit == CSS_UNIT_AUTO && has_top && has_bottom && !aligned_y &&
	    (!box->replaced || box->control != DOM_CONTROL_NONE);
	if (own->aspect_ratio > 0.0f && own->align_self != CSS_ALIGN_STRETCH &&
	    (own->width.unit != CSS_UNIT_AUTO || (has_left && has_right && !aligned_x)))
		fills_y = 0;

	/*
	 * A box of an auto height between a top and a bottom has a definite height, the room between them (less its
	 * max-height and more its min-height), for the percentage heights of its children.
	 */
	width_converted = 0;
	height_converted = 0;
	if (fills_y &&
	    !((own->writing_mode == CSS_WRITING_HORIZONTAL_TB) != (tree->logical_mode == CSS_WRITING_HORIZONTAL_TB) &&
	    layout_logical_wanted(tree, box))) {
		height_converted = 1;
		layout_box_model(box, area_width);
		frame_width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		frame_height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		height = area_height - top - bottom - box->margin[CSS_TOP] - box->margin[CSS_BOTTOM] - frame_height;

		/* The max-height lowers it, then the min-height raises it (which wins when they conflict). */
		if (position_height_limit(&own->max_height, area_height, saved_sizing == CSS_BOX_SIZING_BORDER ? frame_height : 0, &bound) &&
		    height > bound)
			height = bound;
		if (position_height_limit(&own->min_height, area_height, saved_sizing == CSS_BOX_SIZING_BORDER ? frame_height : 0, &bound) &&
		    height < bound)
			height = bound;
		if (height < 0)
			height = 0;
		own->height.unit = CSS_UNIT_PX;
		own->height.value = layout_to_px(height);
		own->height.offset = 0;

		/* The limits are applied: the layout sees none (as a flex item's measuring does). */
		if (own->min_height.unit == CSS_UNIT_PX || css_length_relative(&own->min_height))
			own->min_height.unit = CSS_UNIT_AUTO;
		if (own->max_height.unit == CSS_UNIT_PX || css_length_relative(&own->max_height))
			own->max_height.unit = CSS_UNIT_NONE;

		/* The box now sizes its content: a border-box width is the content width less the frame. */
		if (saved_sizing == CSS_BOX_SIZING_BORDER) {
			saved_box_width = own->width;
			saved_box_min_width = own->min_width;
			saved_box_max_width = own->max_width;
			width_converted = 1;
			position_content_width(&own->width, area_width, frame_width);
			position_content_width(&own->min_width, area_width, frame_width);
			position_content_width(&own->max_width, area_width, frame_width);
		}
		own->box_sizing = CSS_BOX_SIZING_CONTENT;
	}

	/* An orthogonal box between a left and a right (or a top and a bottom) fills the room with its block (inline) size. */
	saved_width = width_converted ? saved_box_width : own->width;
	saved_width_sizing = -1;
	if (!box->replaced && (own->writing_mode == CSS_WRITING_HORIZONTAL_TB) != (tree->logical_mode == CSS_WRITING_HORIZONTAL_TB) &&
	    ((own->width.unit == CSS_UNIT_AUTO && has_left && has_right) ||
	    (own->height.unit == CSS_UNIT_AUTO && has_top && has_bottom)) &&
	    layout_logical_wanted(tree, box)) {
		layout_box_model(box, area_width);
		saved_width_sizing = own->box_sizing;
		own->box_sizing = CSS_BOX_SIZING_CONTENT;
		if (own->width.unit == CSS_UNIT_AUTO && has_left && has_right) {
			content = room - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT] - box->border[CSS_LEFT] - box->padding[CSS_LEFT] -
			    box->padding[CSS_RIGHT] - box->border[CSS_RIGHT];
			if (content < 0)
				content = 0;
			own->width.unit = CSS_UNIT_PX;
			own->width.value = layout_to_px(content);
			own->width.offset = 0;
		}
		if (own->height.unit == CSS_UNIT_AUTO && has_top && has_bottom) {
			content = area_height - top - bottom - box->margin[CSS_TOP] - box->margin[CSS_BOTTOM] - box->border[CSS_TOP] -
			    box->padding[CSS_TOP] - box->padding[CSS_BOTTOM] - box->border[CSS_BOTTOM];
			if (content < 0)
				content = 0;
			own->height.unit = CSS_UNIT_PX;
			own->height.value = layout_to_px(content);
			own->height.offset = 0;
		}
	}

	/* A form control fills the room between a left and a right too, though it is sized as a picture is; so does a picture or a box of a ratio that is told to stretch. */
	if (own->width.unit == CSS_UNIT_AUTO && has_left && has_right && !aligned_x && (box->control != DOM_CONTROL_NONE ||
	    (own->justify_self == CSS_ALIGN_STRETCH && (box->replaced || own->aspect_ratio > 0.0f)))) {
		layout_box_model(box, area_width);
		content = room - box->margin[CSS_LEFT] - box->margin[CSS_RIGHT];
		if (own->box_sizing != CSS_BOX_SIZING_BORDER)
			content -= position_frame(box);
		if (content < 0)
			content = 0;
		own->width.unit = CSS_UNIT_PX;
		own->width.value = layout_to_px(content);
		own->width.offset = 0;
	}

	/* The percentages across are of the containing block, not of the room between the offsets. */
	across[0] = &own->margin[CSS_LEFT];
	across[1] = &own->margin[CSS_RIGHT];
	across[2] = &own->padding[CSS_LEFT];
	across[3] = &own->padding[CSS_RIGHT];
	across[4] = &own->min_width;
	across[5] = &own->max_width;
	for (index = 0; index < sizeof(across) / sizeof(across[0]); index++) {
		saved_across[index] = *across[index];
		if (room == area_width || !css_length_relative(across[index]))
			continue;
		across[index]->value = layout_to_px(layout_length_percent(area_width, across[index]));
		across[index]->unit = CSS_UNIT_PX;
		across[index]->offset = 0;
	}

	/* A width set, or both sides set, lays the box out in that room; otherwise it shrinks to fit. */
	if (own->width.unit != CSS_UNIT_AUTO || (has_left && has_right && !aligned_x)) {
		/* A percentage width is of the containing block, not of the room between the offsets. */
		error = layout_block(tree, box,
		    css_length_relative(&saved_width) ? area_width : room);
	} else {
		error = layout_shrink_to_fit(tree, box, room);
	}
	for (index = 0; index < sizeof(across) / sizeof(across[0]); index++)
		*across[index] = saved_across[index];
	own->height = saved_style_height;
	own->box_sizing = saved_sizing;
	own->width = saved_width;
	if (width_converted) {
		own->min_width = saved_box_min_width;
		own->max_width = saved_box_max_width;
	}
	if (height_converted || stretch_height_converted) {
		own->min_height = saved_min_height;
		own->max_height = saved_max_height;
	}
	own->height = saved_orthogonal_height;
	if (saved_width_sizing >= 0)
		own->box_sizing = saved_width_sizing;
	tree->containing_height = saved_height;
	tree->containing_height_definite = saved_definite;

	/* A box that could not be laid out stops the placing. */
	if (error != 0)
		return error;

	/* A height left auto between a top and a bottom fills the room between them. */
	if (fills_y && !height_converted) {
		height = area_height - top - bottom - box->margin[CSS_TOP] - box->margin[CSS_BOTTOM] -
		    box->border[CSS_TOP] - box->padding[CSS_TOP] - box->padding[CSS_BOTTOM] - box->border[CSS_BOTTOM];
		if (height < 0)
			height = 0;
		content = box->height;
		box->height = height;
		layout_place_content(box, content);
	}

	/* Horizontally: from the left, from the right, or where it would have been. */
	frame = position_frame(box);
	if (has_left && has_right && position_auto_margins(own, box, 1, area_width - left - right - box->width - frame, containing->direction == CSS_DIRECTION_RTL)) {
		/* Auto margins took the room, whatever the alignment. */
		x = area_left + left + box->margin[CSS_LEFT];
	} else if (aligned_x) {
		/* Both insets set and a width that does not stretch: justify-self aligns the box between them. */
		x = position_align(justify, own->position_area >= 0 || (own->flex_keywords & 0x1000u) != 0, containing->direction == CSS_DIRECTION_RTL,
		    area_left + left, area_left + area_width - right,
		    box->margin[CSS_LEFT], box->margin[CSS_RIGHT], box->width + frame, area_left, area_left + area_width);
	} else if (has_left && has_right && own->width.unit != CSS_UNIT_AUTO && containing->direction == CSS_DIRECTION_RTL &&
	    !box->area_inset_x) {
		/* Over-constrained in a right-to-left containing block: the left inset is ignored. */
		x = area_left + area_width - right - box->margin[CSS_RIGHT] - (box->width + frame);
	} else if (has_left && !box->area_inset_x) {
		x = area_left + left + box->margin[CSS_LEFT];
	} else if (has_right && !box->area_inset_x) {
		x = area_left + area_width - right - box->margin[CSS_RIGHT] - (box->width + frame);
	} else if (box->static_x_align == CSS_ALIGN_END ||
	    box->static_x_align == CSS_ALIGN_SELF_END ||
	    box->static_x_align == CSS_ALIGN_SELF_START ||
	    box->static_x_align == CSS_ALIGN_LEFT ||
	    box->static_x_align == CSS_ALIGN_RIGHT) {
		if (box->static_x_safe && box->static_x_area_width < box->margin[CSS_LEFT] + box->width + frame + box->margin[CSS_RIGHT]) {
			x = box->static_x + box->margin[CSS_LEFT];
		} else if (box->static_x_align_from_right) {
			x = box->static_x +
			    (box->static_x_from_right ? 0 : box->static_x_area_width) -
			    box->margin[CSS_RIGHT] - (box->width + frame);
		} else {
			x = box->static_x -
			    (box->static_x_from_right ? box->static_x_area_width : 0) +
			    box->margin[CSS_LEFT];
		}
	} else if (box->static_x_align == CSS_ALIGN_CENTER) {
		layout_unit free_width;

		free_width = box->static_x_area_width - box->margin[CSS_LEFT] -
		    (box->width + frame) - box->margin[CSS_RIGHT];
		if (free_width < 0 && box->static_x_safe == 2) {
			/* A safe overflow starts at the right edge. */
			x = box->static_x - (box->static_x_from_right ? box->static_x_area_width : 0) +
			    box->margin[CSS_LEFT] + free_width;
			goto placed_x;
		}
		if (free_width < 0 && (!box->static_unsafe || box->static_x_safe))
			free_width = 0;
		x = box->static_x -
		    (box->static_x_from_right ? box->static_x_area_width : 0) +
		    box->margin[CSS_LEFT] + free_width / 2;
	} else if (position_static_self_x(box, own, frame, area_left, area_width, containing->direction == CSS_DIRECTION_RTL, &x)) {
		/* Self-alignment within a block container's static-position rectangle. */
	} else if (box->static_x_from_right) {
		/* A Grid inline-start edge needs the width that was just measured. */
		x = box->static_x - box->margin[CSS_RIGHT] - (box->width + frame);
	} else {
		x = box->static_x + box->margin[CSS_LEFT];
	}

placed_x:
	/* A position-area's normal alignment keeps an overflowing box inside the containing block. */
	if (box->area_clamp_x && !box->area_scrolls) {
		if (x + box->width + frame + box->margin[CSS_RIGHT] > box->area_clamp[1]) {
			box->area_overflow = 1;
			x = box->area_clamp[1] - box->margin[CSS_RIGHT] - frame - box->width;
		}
		if (x - box->margin[CSS_LEFT] < box->area_clamp[0]) {
			box->area_overflow = 1;
			x = box->area_clamp[0] + box->margin[CSS_LEFT];
		}
	}

	/* anchor-center keeps the box inside its containing block across. */
	if (box->anchor_clamp_x) {
		if (x + box->width + frame + box->margin[CSS_RIGHT] > box->anchor_clamp[1])
			x = box->anchor_clamp[1] - box->margin[CSS_RIGHT] - frame - box->width;
		if (x - box->margin[CSS_LEFT] < box->anchor_clamp[0])
			x = box->anchor_clamp[0] + box->margin[CSS_LEFT];
	}

	/* Vertically: from the top, from the bottom, or where it would have been. */
	if (has_top && has_bottom && position_auto_margins(own, box, 0, area_height - top - bottom - position_outer_height(box), 0)) {
		/* Auto margins took the room, whatever the alignment. */
		y = area_top + top + box->margin[CSS_TOP];
	} else if (aligned_y) {
		y = position_align(own->align_self, own->position_area >= 0 || (own->flex_keywords & 128u) != 0, 0,
		    area_top + top, area_top + area_height - bottom,
		    box->margin[CSS_TOP], box->margin[CSS_BOTTOM], position_outer_height(box), area_top, area_top + area_height);
	} else if (has_top && !box->area_inset_y) {
		y = area_top + top + box->margin[CSS_TOP];
	} else if (has_bottom && !box->area_inset_y) {
		y = area_top + area_height - bottom - box->margin[CSS_BOTTOM] - position_outer_height(box);
	} else if ((box->static_y_align == CSS_ALIGN_END ||
	    box->static_y_align == CSS_ALIGN_SELF_END) && box->static_y_safe &&
	    box->static_y_area_height < box->margin[CSS_TOP] + position_outer_height(box) + box->margin[CSS_BOTTOM]) {
		y = box->static_y + box->margin[CSS_TOP];
	} else if (box->static_y_align == CSS_ALIGN_END ||
	    box->static_y_align == CSS_ALIGN_SELF_END) {
		y = box->static_y + box->static_y_area_height -
		    box->margin[CSS_BOTTOM] - position_outer_height(box);
	} else if (box->static_y_align == CSS_ALIGN_CENTER) {
		layout_unit free_height;

		free_height = box->static_y_area_height - box->margin[CSS_TOP] -
		    position_outer_height(box) - box->margin[CSS_BOTTOM];
		if (free_height < 0 && (!box->static_unsafe || box->static_y_safe))
			free_height = 0;
		y = box->static_y + box->margin[CSS_TOP] + free_height / 2;
	} else if (position_static_self_y(tree, box, own, area_top, area_height, &y)) {
		/* Self-alignment within a zero-height block static-position rectangle. */
	} else {
		y = box->static_y + box->margin[CSS_TOP];
	}

	/* The same down. */
	if (box->area_clamp_y && !box->area_scrolls) {
		if (y + position_outer_height(box) + box->margin[CSS_BOTTOM] > box->area_clamp[3]) {
			box->area_overflow = 1;
			y = box->area_clamp[3] - box->margin[CSS_BOTTOM] - position_outer_height(box);
		}
		if (y - box->margin[CSS_TOP] < box->area_clamp[2]) {
			box->area_overflow = 1;
			y = box->area_clamp[2] + box->margin[CSS_TOP];
		}
	}

	/* anchor-center keeps the box inside its containing block down. */
	if (box->anchor_clamp_y) {
		if (y + position_outer_height(box) + box->margin[CSS_BOTTOM] > box->anchor_clamp[3])
			y = box->anchor_clamp[3] - box->margin[CSS_BOTTOM] - position_outer_height(box);
		if (y - box->margin[CSS_TOP] < box->anchor_clamp[2])
			y = box->anchor_clamp[2] + box->margin[CSS_TOP];
	}

	/* The box and its descendants take absolute positions from there. */
	box->x = 0;
	box->y = 0;
	layout_absolute(box, x, y);

	/* Its used insets from the area it was placed in; specified sides keep their resolved lengths. */
	box->used_inset[CSS_LEFT] = spec_left ? left : (x - box->margin[CSS_LEFT] - area_left);
	box->used_inset[CSS_TOP] = spec_top ? top : (y - box->margin[CSS_TOP] - area_top);
	box->used_inset[CSS_RIGHT] = spec_right ? right : (area_left + area_width - (x + box->width + frame + box->margin[CSS_RIGHT]));
	box->used_inset[CSS_BOTTOM] = spec_bottom ? bottom : (area_top + area_height - (y + position_outer_height(box) + box->margin[CSS_BOTTOM]));
	box->used_inset_known = 1;

	/* The document is made tall enough to hold it. */
	bottom_edge = box->y + position_outer_height(box) + box->margin[CSS_BOTTOM];
	position_document_grow(tree, box, bottom_edge);

	/* Succeeded: the box is placed. */
	return 0;
}

/* A self-alignment along the horizontal axis as left, right, center or (the start side) anything else: start and end follow the direction. */
static int
position_physical(
	int alignment,
	int rtl)
{
	if (alignment == CSS_ALIGN_START || alignment == CSS_ALIGN_SELF_START || alignment == CSS_ALIGN_FLEX_START)
		return rtl ? CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;
	if (alignment == CSS_ALIGN_END || alignment == CSS_ALIGN_SELF_END || alignment == CSS_ALIGN_FLEX_END)
		return rtl ? CSS_ALIGN_LEFT : CSS_ALIGN_RIGHT;
	return alignment;
}

/* Tells whether a self-alignment moves a box that has both insets away from the start (end, center and their relatives). */
static int
position_aligned(
	int alignment)
{
	return alignment == CSS_ALIGN_END || alignment == CSS_ALIGN_CENTER || alignment == CSS_ALIGN_FLEX_END ||
	    alignment == CSS_ALIGN_RIGHT || alignment == CSS_ALIGN_SELF_END;
}

/* Tells whether a self-alignment places a box between two insets, instead of making it fill them. */
static int
position_self_aligned(
	int alignment)
{
	return alignment != CSS_ALIGN_AUTO && alignment != CSS_ALIGN_NORMAL && alignment != CSS_ALIGN_STRETCH &&
	    alignment != CSS_ALIGN_ANCHOR_CENTER;
}

/*
 * Classifies an auto-inset box's static-position rectangle for self-alignment:
 * 0 for excluded, 1 for a block container's rectangle, 2 for an inline flow's rectangle.
 */
static int
position_static_self_block(
	const struct layout_box *box,
	const struct css_style *own)
{
	const struct layout_box *parent;
	const struct layout_box *block;
	int in_inline;

	/* Top-layer boxes do not use a static-position rectangle. */
	if (layout_in_top_layer(box))
		return 0;

	/* Walks past inline wrappers to inspect the enclosing formatting context container; a box right before lines is on the first. */
	in_inline = box->static_before_lines;
	parent = box->parent;
	block = parent;
	while (block != NULL && block->kind == LAYOUT_INLINE) {
		in_inline = 1;
		block = block->parent;
	}
	if (block != NULL) {
		if (block->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			return 0;
		if (block->style->display == CSS_DISPLAY_FLEX || block->style->display == CSS_DISPLAY_INLINE_FLEX ||
		    block->style->display == CSS_DISPLAY_GRID || block->style->display == CSS_DISPLAY_INLINE_GRID)
			return 0;
		if (block->children_inline && block->line_count > 0)
			in_inline = 1;
	}

	/* Reports whether the box aligns in an inline or block static-position rectangle. */
	if (in_inline)
		return 2;

	/* A box that was inline-level and is on no line stays where it is. */
	if (own->display == CSS_DISPLAY_INLINE || own->display == CSS_DISPLAY_INLINE_BLOCK ||
	    own->display == CSS_DISPLAY_INLINE_TABLE || own->display == CSS_DISPLAY_INLINE_GRID ||
	    own->display == CSS_DISPLAY_INLINE_FLEX)
		return 0;

	/* Succeeded: horizontal block static-position rectangle. */
	return 1;
}

/*
 * Places a margin box of a size at the left (or top), center or right (or
 * bottom) of its static-position rectangle, from start to end, and returns
 * where the margin box starts.  The room of an alignment reaches from the
 * edge the box is aligned to up to the far edge of the containing block (for
 * the center, as much to both sides).  A safe alignment of a box larger than
 * that room puts it at the room's start (rtl: the containing block's
 * direction is right to left, so at its right).
 */
static layout_unit
position_static_align(
	int align,
	int safe,
	int rtl,
	layout_unit start,
	layout_unit end,
	layout_unit area_start,
	layout_unit area_end,
	layout_unit size)
{
	layout_unit middle;
	layout_unit reach;
	layout_unit low;
	layout_unit high;
	layout_unit place;

	/* Takes the room of the alignment's side, and the place in the rectangle. */
	low = start;
	high = area_end;
	place = start;
	if (align == CSS_ALIGN_CENTER) {
		middle = start + (end - start) / 2;
		reach = middle - area_start;
		if (reach > area_end - middle)
			reach = area_end - middle;
		if (reach < 0)
			reach = 0;
		low = middle - reach;
		high = middle + reach;
		place = start + (end - start - size) / 2;
	} else if (align == CSS_ALIGN_RIGHT) {
		low = area_start;
		high = end;
		place = end - size;
	}

	/* A safe alignment of a box that does not fit in that room gives the alignment up. */
	if (safe && size > high - low) {
		if (rtl)
			return high - size;
		return low;
	}

	/* Succeeded: the box stands where its alignment says. */
	return place;
}

/* Aligns an auto-inset box horizontally within its static-position rectangle. */
static int
position_static_self_x(
	const struct layout_box *box,
	const struct css_style *own,
	layout_unit frame,
	layout_unit area_left,
	layout_unit area_width,
	int area_rtl,
	layout_unit *x)
{
	const struct layout_box *parent;
	layout_unit static_width;
	layout_unit static_left;
	layout_unit outer_width;
	layout_unit place;
	int kind;
	int align;
	int parent_rtl;
	int self_rtl;
	int safe;

	/* Only horizontal block or inline static positions, not top-layer, or flex/grid children. */
	if (!position_self_aligned(own->justify_self))
		return 0;
	kind = position_static_self_block(box, own);
	if (kind == 0)
		return 0;
	parent = box->parent;
	while (parent != NULL && parent->kind == LAYOUT_INLINE)
		parent = parent->parent;

	/*
	 * Resolves logical alignment against the enclosing block's direction (or the box's own for self-start/self-end).  A box
	 * of a vertical writing mode has its block axis along the line, so vertical-rl starts from the right whatever its
	 * direction is.
	 */
	parent_rtl = parent != NULL && parent->style->direction == CSS_DIRECTION_RTL;
	self_rtl = own->direction == CSS_DIRECTION_RTL;
	if (own->writing_mode == CSS_WRITING_VERTICAL_RL)
		self_rtl = 1;
	if (own->writing_mode == CSS_WRITING_VERTICAL_LR)
		self_rtl = 0;
	if (own->justify_self == CSS_ALIGN_SELF_START || own->justify_self == CSS_ALIGN_SELF_END)
		align = position_physical(own->justify_self, self_rtl);
	else
		align = position_physical(own->justify_self, parent_rtl);

	/*
	 * In a right to left flow, browsers take left and right from the start side,
	 * and in a line self-start and self-end as well.
	 */
	if (parent_rtl && (own->justify_self == CSS_ALIGN_LEFT || own->justify_self == CSS_ALIGN_RIGHT ||
	    (kind == 2 && (own->justify_self == CSS_ALIGN_SELF_START || own->justify_self == CSS_ALIGN_SELF_END))))
		align = align == CSS_ALIGN_LEFT ? CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;

	/* After a left to right run on a line of a right to left flow the box goes on to the right from there: its start is its left. */
	if (kind == 2 && parent_rtl && !box->static_x_from_right && align != CSS_ALIGN_CENTER)
		align = align == CSS_ALIGN_LEFT ? CSS_ALIGN_RIGHT : CSS_ALIGN_LEFT;

	/* Uses a zero-width static-position rectangle in inline flow, or the parent block's content width in block flow. */
	if (kind == 2) {
		static_width = 0;
		static_left = box->static_x;
	} else {
		static_width = parent != NULL ? parent->width : area_width;
		static_left = box->static_x - (box->static_x_from_right ? static_width : 0);
	}

	/* Only the center, the right and the left move the box from its static position. */
	if (align != CSS_ALIGN_CENTER && align != CSS_ALIGN_RIGHT && align != CSS_ALIGN_LEFT)
		return 0;

	/* Places the box at the center, right, or left of the static-position rectangle. */
	outer_width = box->margin[CSS_LEFT] + box->width + frame + box->margin[CSS_RIGHT];
	safe = (own->flex_keywords & 0x1000u) != 0;
	place = position_static_align(align, safe, area_rtl, static_left, static_left + static_width,
	    area_left, area_left + area_width, outer_width);
	*x = place + box->margin[CSS_LEFT];

	/* Succeeded: the box is aligned. */
	return 1;
}

/* Aligns an auto-inset box vertically within its static-position rectangle. */
static int
position_static_self_y(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct css_style *own,
	layout_unit area_top,
	layout_unit area_height,
	layout_unit *y)
{
	const struct layout_box *lines;
	layout_unit static_height;
	layout_unit outer_height;
	layout_unit place;
	int kind;
	int align;
	int safe;
	int align_self;
	int upwards;

	/* Only horizontal block or inline static positions, not top-layer, or flex/grid children. */
	if (!position_self_aligned(own->align_self))
		return 0;
	kind = position_static_self_block(box, own);
	if (kind == 0)
		return 0;

	/* Uses the line box height in inline flow, or zero height at static_y in block flow. */
	static_height = kind == 2 ? box->static_line_height : 0;
	if (static_height < 0)
		static_height = layout_empty_line_height(tree, box);

	/* A box right before lines has the height of the first of them. */
	if (box->static_before_lines) {
		lines = box->next;
		while (lines != NULL && lines->out_of_flow)
			lines = lines->next;
		if (lines != NULL && lines->line_count != 0)
			static_height = lines->lines[0].height;
	}

	/*
	 * A box of a vertical writing mode may run its inline axis upwards: sideways-lr when its direction is ltr, the other
	 * vertical modes when it is rtl.
	 */
	upwards = 0;
	if (own->writing_mode != CSS_WRITING_HORIZONTAL_TB) {
		if (own->writing_sideways == 1)
			upwards = own->direction == CSS_DIRECTION_LTR;
		else
			upwards = own->direction == CSS_DIRECTION_RTL;
	}

	/* The own start and end of a box that runs upwards are swapped. */
	align_self = own->align_self;
	if (upwards) {
		if (align_self == CSS_ALIGN_SELF_START)
			align_self = CSS_ALIGN_SELF_END;
		else if (align_self == CSS_ALIGN_SELF_END)
			align_self = CSS_ALIGN_SELF_START;
	}

	/* The center, the end and the start move the box; the top is the left side of the alignment, the bottom its right. */
	if (align_self == CSS_ALIGN_CENTER)
		align = CSS_ALIGN_CENTER;
	else if (position_aligned(align_self))
		align = CSS_ALIGN_RIGHT;
	else if (align_self == CSS_ALIGN_START || align_self == CSS_ALIGN_SELF_START || align_self == CSS_ALIGN_FLEX_START)
		align = CSS_ALIGN_LEFT;
	else
		return 0;

	/* Places the box centered on, above, or below the static position. */
	outer_height = position_outer_height(box);
	safe = (own->flex_keywords & 128u) != 0;
	place = position_static_align(align, safe, 0, box->static_y, box->static_y + static_height,
	    area_top, area_top + area_height, box->margin[CSS_TOP] + outer_height + box->margin[CSS_BOTTOM]);
	*y = place + box->margin[CSS_TOP];

	/* Succeeded: the box is aligned. */
	return 1;
}

/*
 * Puts a margin box of a size between two edges as an alignment says;
 * returns the border box's start.  A box that does not fit stands at the
 * start when the alignment is safe; otherwise it is moved back inside the
 * containing block (from low to high), as far as it fits there (rtl: its
 * right side first).
 */
static layout_unit
position_align(
	int alignment,
	int safe,
	int rtl,
	layout_unit start,
	layout_unit end,
	layout_unit margin_start,
	layout_unit margin_end,
	layout_unit size,
	layout_unit low,
	layout_unit high)
{
	layout_unit room;
	layout_unit place;

	/* The start side, the end or the middle. */
	room = end - start - margin_start - margin_end - size;
	if (room < 0 && safe)
		room = 0;
	place = start;
	if (alignment == CSS_ALIGN_CENTER)
		place += room / 2;
	else if (position_aligned(alignment))
		place += room;

	/* A box that does not fit between the insets stays in the containing block, its start first. */
	if (room < 0) {
		if (high < end)
			high = end;
		if (low > start)
			low = start;
		size += margin_start + margin_end;
		if (rtl && place < low)
			place = low;
		if (place > high - size)
			place = high - size;
		if (!rtl && place < low)
			place = low;
	}
	return place + margin_start;
}

/*
 * Gives a box between two insets the room its size leaves (across, or
 * down) to its auto margins: one takes it all, and two share it, but across
 * they do not go below zero (the end side takes what is missing).  Returns
 * whether there is an auto margin.
 */
static int
position_auto_margins(
	const struct css_style *style,
	struct layout_box *box,
	int across,
	layout_unit room,
	int rtl)
{
	int start;
	int end;
	int start_auto;
	int end_auto;

	/* The two margins of the axis, the start's side first. */
	start = CSS_TOP;
	end = CSS_BOTTOM;
	if (across) {
		start = rtl ? CSS_RIGHT : CSS_LEFT;
		end = rtl ? CSS_LEFT : CSS_RIGHT;
	}
	start_auto = style->margin[start].unit == CSS_UNIT_AUTO;
	end_auto = style->margin[end].unit == CSS_UNIT_AUTO;

	/* Both share the room. */
	if (start_auto && end_auto) {
		box->margin[start] = across && room < 0 ? 0 : room / 2;
		box->margin[end] = room - box->margin[start];
	} else if (start_auto) {
		box->margin[start] = room - box->margin[end];
	} else if (end_auto) {
		box->margin[end] = room - box->margin[start];
	}
	return start_auto || end_auto;
}

/* Reports a box's padding box as a containing block. */
static void
position_padding_box(
	const struct layout_box *box,
	struct position_block *block)
{
	const struct css_style *style;
	layout_unit shift;

	/* Inside the borders, around the paddings. */
	block->x = box->x + box->border[CSS_LEFT];
	block->y = box->y + box->border[CSS_TOP];
	block->width = box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT];
	block->height = box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];

	/* A fieldset's rendered legend pushes the padding box's top edge below its overhang. */
	shift = layout_legend_shift(box);
	if (shift > 0) {
		block->y += shift;
		block->height -= shift;
		if (block->height < 0)
			block->height = 0;
	}
	style = box->physical_style != NULL ? box->physical_style : box->style;
	block->mode = position_area_mode(style);
	block->direction = style->direction;
}

/* Tells whether a box out of the flow is below an inline box with no box between them that holds all of them. */
static int
position_holds_placed(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	int holder;
	int below;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* Its children, and what is below those that do not hold the fixed boxes (and so not every box out of the flow). */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			return 1;
		holder = layout_contains_fixed(child);
		if (holder)
			continue;
		below = position_holds_placed(child, depth + 1);
		if (below)
			return 1;
	}

	/* Succeeded: nothing is placed against it. */
	return 0;
}

/*
 * Takes the borders off the rectangle of one line of an inline box: those on
 * the sides along the line, and with ends also those at the ends of the line.
 */
static void
position_inline_cut(
	struct layout_rect *rect,
	const struct layout_box *box,
	int vertical,
	int ends)
{
	const struct layout_box *parts[3];
	layout_unit border[4];
	int part;
	int side;

	/* The widest border of each side, over the box and, for one cut around its blocks, its parts before and after them. */
	parts[0] = box;
	parts[1] = box->split_lead;
	parts[2] = box->split_tail;
	memset(border, 0, sizeof(border));
	for (part = 0; part < 3; part++) {
		for (side = 0; side < 4 && parts[part] != NULL; side++) {
			if (parts[part]->border[side] > border[side])
				border[side] = parts[part]->border[side];
		}
	}

	/* The left and right borders: along a vertical line, or at the ends of a horizontal one. */
	if (vertical || ends) {
		rect->x += border[CSS_LEFT];
		rect->width -= border[CSS_LEFT] + border[CSS_RIGHT];
	}

	/* The top and bottom borders: along a horizontal line, or at the ends of a vertical one. */
	if (!vertical || ends) {
		rect->y += border[CSS_TOP];
		rect->height -= border[CSS_TOP] + border[CSS_BOTTOM];
	}
}

/*
 * Reports what lies along one axis from the start edge of the first rectangle
 * to the end edge of the last (the axis runs from the high side when it is
 * reversed): nothing, at the start edge, when the end comes before the start.
 */
static void
position_inline_axis(
	layout_unit first_low,
	layout_unit first_high,
	layout_unit last_low,
	layout_unit last_high,
	int reversed,
	layout_unit *low,
	layout_unit *size)
{
	layout_unit start;
	layout_unit end;

	/* From the high side down to the low one. */
	if (reversed) {
		start = first_high;
		end = last_low;
		if (end > start)
			end = start;
		*low = end;
		*size = start - end;
		return;
	}

	/* From the low side up to the high one. */
	start = first_low;
	end = last_high;
	if (end < start)
		end = start;
	*low = start;
	*size = end - start;
}

/*
 * Finds the rectangles of the first and the last line an inline box, or an
 * inline box cut around its blocks, is on (found is 0 when it has none).
 */
static int
position_inline_rects(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_rect *first,
	struct layout_rect *last,
	int *found)
{
	const struct layout_box *holder;
	struct layout_rect *rects;
	struct layout_rect few[8];
	size_t max;
	size_t at;
	size_t at_item;
	size_t count;
	size_t line;
	size_t item;
	size_t start;
	size_t end;
	int straight;

	/* The block whose lines hold it: one that is not cut can be looked for from the line of the box before it. */
	for (holder = box->parent; holder != NULL && holder->kind == LAYOUT_INLINE; holder = holder->parent)
		;
	straight = box->kind == LAYOUT_INLINE && holder != NULL && holder->children_inline;
	line = 0;
	item = 0;
	if (straight && tree->inline_block == holder) {
		line = tree->inline_line;
		item = tree->inline_item;
	}

	/* The rectangles of its lines, in the array here when they fit. */
	rects = few;
	max = sizeof(few) / sizeof(few[0]);
	at = line;
	at_item = item;
	if (straight)
		count = layout_inline_line_rects(tree, holder, box, &line, &item, rects, max);
	else
		count = layout_node_line_rects(tree, box, box->node, rects, max);

	/* A box with no line has neither. */
	*found = 0;
	if (count == 0)
		return 0;

	/* More of them than fit: listed again in an array of their number. */
	if (count > max) {
		rects = calloc(count, sizeof(*rects));
		if (rects == NULL)
			return ENOMEM;
		if (straight)
			(void)layout_inline_line_rects(tree, holder, box, &at, &at_item, rects, count);
		else
			(void)layout_node_line_rects(tree, box, box->node, rects, count);
	}

	/* The next box of the same block is looked for from this one's first line. */
	if (straight) {
		tree->inline_block = holder;
		tree->inline_line = line;
		tree->inline_item = item;
	}

	/*
	 * The two that bound it.  A cut box has an empty rectangle with no size
	 * before and after a run of blocks that has no line of it: those are not
	 * its first or last line, unless it has nothing else.
	 */
	start = 0;
	end = count - 1U;
	if (!straight) {
		while (start < count && rects[start].width == 0 && rects[start].height == 0)
			start++;
		while (start < count && end > start && rects[end].width == 0 && rects[end].height == 0)
			end--;

		/* With nothing but empty ones, the outer two. */
		if (start == count)
			start = 0;
	}
	*first = rects[start];
	*last = rects[end];
	*found = 1;
	if (rects != few)
		free(rects);

	/* Succeeded: both are given. */
	return 0;
}

/*
 * Reports the containing block a box makes: a block's padding box, and for an
 * inline box what lies between the start padding edge of its first line and
 * the end padding edge of its last, start and end being those of the block its
 * lines are in.
 * https://drafts.csswg.org/css-position-3/#def-cb
 */
static int
position_containing_box(
	struct layout_tree *tree,
	const struct layout_box *box,
	struct position_block *block)
{
	const struct layout_box *holder;
	const struct css_style *style;
	struct layout_rect first;
	struct layout_rect last;
	int split;
	int across;
	int reversed;
	int vertical;
	int ends;
	int found;
	int error;

	/* A block's (a part of an inline box cut around its blocks stands for the whole of it). */
	position_padding_box(box, block);
	if (box->split_of != NULL)
		box = box->split_of;
	split = layout_inline_split(box);
	if (box->kind != LAYOUT_INLINE && !split)
		return 0;

	/* The first and the last line it is on; with none it keeps the box's own rectangle. */
	error = position_inline_rects(tree, box, &first, &last, &found);
	if (error != 0)
		return error;
	if (!found)
		return 0;

	/* The block the lines are in: its writing mode and direction are those of the two edges. */
	for (holder = box->parent; holder != NULL; holder = holder->parent) {
		split = layout_inline_split(holder);
		if (holder->kind != LAYOUT_INLINE && !split)
			break;
	}
	style = box->style;
	if (holder != NULL) {
		style = holder->style;
		if (holder->physical_style != NULL)
			style = holder->physical_style;
	}
	vertical = position_area_mode(style) != CSS_WRITING_HORIZONTAL_TB;
	across = position_area_mode(style) == CSS_WRITING_VERTICAL_RL;
	reversed = style->direction == CSS_DIRECTION_RTL;

	/* Inside the borders: those at the ends of the lines count when the box runs the way its block does (as other browsers have it). */
	ends = box->style->direction == style->direction;
	position_inline_cut(&first, box, vertical, ends);
	position_inline_cut(&last, box, vertical, ends);

	/* From the first to the last: across, the axis of a vertical-rl block runs from the right, and along, a right-to-left one from the end. */
	if (vertical) {
		position_inline_axis(first.x, first.x + first.width, last.x, last.x + last.width, across, &block->x, &block->width);
		position_inline_axis(first.y, first.y + first.height, last.y, last.y + last.height, reversed, &block->y, &block->height);
		return 0;
	}
	position_inline_axis(first.x, first.x + first.width, last.x, last.x + last.width, reversed, &block->x, &block->width);
	position_inline_axis(first.y, first.y + first.height, last.y, last.y + last.height, 0, &block->y, &block->height);

	/* Succeeded: the block is the box's. */
	return 0;
}

/* Resolves an offset (top, right, bottom or left) against a size; zero when it is auto. */
static int
position_offset(
	const struct css_length *length,
	layout_unit size,
	layout_unit *value)
{
	/* Pixels. */
	*value = 0;
	if (length->unit == CSS_UNIT_PX) {
		*value = layout_from_px(length->value);
		return 1;
	}

	/* A percentage of the containing block. */
	if (css_length_relative(length)) {
		*value = layout_length_percent(size, length);
		return 1;
	}

	/* auto. */
	return 0;
}


/* Reports the horizontal borders and paddings of a box. */
static layout_unit
position_frame(
	const struct layout_box *box)
{
	/* The four widths. */
	return box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
}

/* Reports a box's border-box height. */
static layout_unit
position_outer_height(
	const struct layout_box *box)
{
	/* The content, paddings and borders. */
	return box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
}

/*
 * Adds the positioned boxes under a box (not the box itself) to the
 * entries, in tree order: those of the stacking context the box belongs to.
 * A positioned box with an explicit z-index makes a context of its own, so
 * it is listed but not searched here; its descendants are listed with it.
 * One in the top layer goes to tops instead, whatever context it is in.
 */
static int
position_collect(
	const struct layout_box *box,
	struct wb_vector *entries,
	struct wb_vector *tops,
	int depth)
{
	struct position_entry entry;
	struct position_top top;
	const struct layout_box *child;
	const struct layout_box **ordered;
	size_t count;
	size_t slot_index;
	int child_z;
	int error;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* The items of a flex or grid container stack in their order-modified document order. */
	ordered = NULL;
	count = 0;
	if (box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID) {
		for (child = box->first_child; child != NULL; child = child->next) {
			if (child->style->order != 0 && !child->out_of_flow)
				break;
		}
		if (child != NULL) {
			for (child = box->first_child; child != NULL; child = child->next)
				count++;
			ordered = malloc(count * sizeof(*ordered));
			if (ordered != NULL) {
				size_t place;

				count = 0;
				for (child = box->first_child; child != NULL; child = child->next) {
					/* A box out of the flow is no item: its order does not count. */
					for (place = count; place > 0 &&
					    (ordered[place - 1U]->out_of_flow ? 0 : ordered[place - 1U]->style->order) > (child->out_of_flow ? 0 : child->style->order); place--)
						ordered[place] = ordered[place - 1U];
					ordered[place] = child;
					count++;
				}
			}
		}
	}

	/* Each child: a positioned one is listed, then searched unless it is a context of its own. */
	slot_index = 0;
	for (child = box->first_child; ordered != NULL ? slot_index < count : child != NULL;
	    slot_index++, child = ordered != NULL ? NULL : child->next) {
		if (ordered != NULL)
			child = ordered[slot_index];
		/* What position-visibility hides stacks nowhere. */
		if (child->anchor_hidden)
			continue;

		/* One in the top layer is listed apart from every stacking context, and searched when the top layer is listed. */
		if (layout_in_top_layer(child) && layout_z_index_applies(child)) {
			memset(&top, 0, sizeof(top));
			top.box = child;
			top.place = position_top_place(child);
			top.depth = depth + 1;
			error = wb_vector_push(tops, &top);
			if (error != 0) {
				free(ordered);
				return error;
			}
			continue;
		}
		if (layout_is_layered(child)) {
			child_z = position_level(child, &entry.context);
			entry.box = child;
			entry.z = child_z;
			entry.depth = depth + 1;
			error = wb_vector_push(entries, &entry);
			if (error != 0) {
				free(ordered);
				return error;
			}

			/* A stacking context holds its descendants in a context of its own. */
			if (entry.context)
				continue;
		}

		/* Its descendants. */
		error = position_collect(child, entries, tops, depth + 1);
		if (error != 0) {
			free(ordered);
			return error;
		}
	}
	free(ordered);

	/* Succeeded: the boxes are listed. */
	return 0;
}

/*
 * Reports the level a layered box stacks at in its parent's stacking
 * context: its integer z-index where one applies (a positioned box, or a
 * flex or grid item in the flow), else 0.  context tells whether the box
 * makes a stacking context of its own: an integer z-index that applies, or
 * what layout_makes_context names (an opacity, a transform, a fixed
 * position...).
 */
static int
position_level(
	const struct layout_box *box,
	int *context)
{
	/* An integer z-index applies to a positioned box and to a flex or grid item. */
	if (layout_z_index_applies(box)) {
		*context = 1;
		return box->style->z_index;
	}

	/* Else level 0, a context of its own when its style makes one. */
	*context = layout_makes_context(box);
	return 0;
}
