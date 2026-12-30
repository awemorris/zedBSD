/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Floats (CSS 2 §9.5): the floats of a block formatting context, the
 * placing of a float as high and as far to its side as it fits, the room
 * a line box has between the floats beside it, and clearance.
 *
 * A block formatting context keeps its floats' margin boxes in its own
 * coordinates (from its content box's top left).  While a block inside it
 * is laid out, the tree knows where that block's content box is in those
 * coordinates (origin_x, origin_y), so the block can ask about the floats
 * in its own coordinates.  A block's position is known before its content
 * is laid out only up to the collapsing of its top margin with its first
 * child's; that part of the position is left out (floats may then sit a
 * margin's height off).
 */

#include "layout/layout.h"

#include <errno.h>
#include <string.h>

/*
 * One float of a formatting context: its side and its margin box in the
 * context's coordinates.
 */
struct float_rect {
	int side;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	/* How far down the floats up to this one matter: the lowest bottom, or top of one of a negative height. */
	layout_unit reach;
	/* The shape the lines beside it follow (NULL for the margin box). */
	struct layout_shape *shape;
};

/*
 * The floats a block's content left in the formatting context the block is
 * in, in the order they were placed, for a later tree that keeps the block's
 * layout.  They and the origin the block was laid out at are in the same
 * coordinates.  The floats never change once kept: a block shares them with
 * the only one of its children that left any, and with itself in a later tree.
 */
struct layout_kept_floats {
	const struct float_rect *rects;
	size_t count;
	layout_unit x;
	layout_unit y;
};

static int float_add(struct wb_vector *floats, struct float_rect *rect);
static int float_kept_same(const struct layout_kept_floats *kept, const struct wb_vector *floats, size_t before, layout_unit *dx, layout_unit *dy);
static int float_overlaps(const struct float_rect *rect, layout_unit top, layout_unit bottom);
static void float_room(const struct layout_tree *tree, size_t count, layout_unit top, layout_unit bottom, layout_unit width, int shaped, layout_unit *left, layout_unit *right, layout_unit *until);
static layout_unit float_next_bottom(const struct layout_tree *tree, layout_unit top);

/*
 * Starts a new block formatting context for a box whose content box is at
 * the tree's origin: saves the one it is in (into context) and makes the
 * tree's floats an empty list (which the caller owns until
 * layout_context_end).
 */
void
layout_context_begin(
	struct layout_tree *tree,
	struct layout_context *context,
	struct wb_vector *floats)
{
	/* The context the box is in. */
	context->floats = tree->floats;
	context->origin_x = tree->origin_x;
	context->origin_y = tree->origin_y;
	context->clamp = tree->clamp;

	/* A line clamp counts the lines of its own context only. */
	tree->clamp = NULL;

	/* The new one, whose coordinates start at the box's content box. */
	wb_vector_init(floats, sizeof(struct float_rect));
	tree->floats = floats;
	tree->origin_x = 0;
	tree->origin_y = 0;
}

/*
 * Ends a block formatting context: frees its floats and returns to the
 * context it was in.
 */
void
layout_context_end(
	struct layout_tree *tree,
	const struct layout_context *context)
{
	/* The floats go with the context. */
	if (tree->floats != NULL)
		wb_vector_release(tree->floats);

	/* The outer context again. */
	tree->floats = context->floats;
	tree->origin_x = context->origin_x;
	tree->origin_y = context->origin_y;
	tree->clamp = context->clamp;
}

/*
 * Shifts floats recorded since from vertically by dy when their containing
 * block's final position differs from the estimate used while laying it out,
 * keeping each entry's reach prefix accurate.
 */
void
layout_shift_floats(
	struct layout_tree *tree,
	size_t from,
	layout_unit dy)
{
	struct float_rect *rect;
	const struct float_rect *prev;
	layout_unit reach;
	size_t index;

	if (tree->floats == NULL || dy == 0 || from >= tree->floats->count)
		return;
	for (index = from; index < tree->floats->count; index++) {
		rect = wb_vector_at(tree->floats, index);
		rect->y += dy;
		reach = rect->height > 0 ? rect->y + rect->height : rect->y;
		if (index > 0) {
			prev = wb_vector_at(tree->floats, index - 1U);
			if (prev->reach > reach)
				reach = prev->reach;
		}
		rect->reach = reach;
	}
}

/*
 * Places a laid out float in the current block's content box: no higher
 * than y_min, as high as it fits beside the other floats, at its side;
 * sets its x and y (its border box, relative to the content box) and adds
 * it to the context.
 */
int
layout_place_float(
	struct layout_tree *tree,
	struct layout_box *box,
	layout_unit y_min,
	layout_unit width)
{
	struct float_rect rect;
	layout_unit outer_width;
	layout_unit outer_height;
	layout_unit top;
	layout_unit left;
	layout_unit right;
	layout_unit least;
	layout_unit next;
	int tries;
	int error;

	/* The margin box. */
	outer_width = box->margin[CSS_LEFT] + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width +
	    box->padding[CSS_RIGHT] + box->border[CSS_RIGHT] + box->margin[CSS_RIGHT];
	outer_height = box->margin[CSS_TOP] + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height +
	    box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM] + box->margin[CSS_BOTTOM];

	/* No higher than asked, nor above an earlier float, nor above what it clears. */
	top = y_min;
	least = layout_float_floor(tree, box->style->clear);
	if (least > top)
		top = least;

	/* Moves down past floats until the box fits between the others (or is alone on its band). */
	for (tries = 0; tries < 1000; tries++) {
		float_room(tree, layout_floats_count(tree), top, top + outer_height, width, 0, &left, &right, &next);
		if (right - left >= outer_width)
			break;
		next = float_next_bottom(tree, top);
		if (next <= top)
			break;
		top = next;
	}

	/* The side it goes to. */
	rect.side = box->floating;
	rect.shape = NULL;
	rect.y = tree->origin_y + top;
	rect.width = outer_width;
	rect.height = outer_height;
	if (box->floating == CSS_FLOAT_RIGHT) {
		rect.x = tree->origin_x + right - outer_width;
	} else {
		rect.x = tree->origin_x + left;
	}

	/* The shape its lines follow, in the float's own coordinates. */
	error = layout_shape_build(tree, box, width, &rect.shape);
	if (error != 0)
		return error;

	/* The context keeps it. */
	if (tree->floats != NULL) {
		error = float_add(tree->floats, &rect);
		if (error != 0)
			return error;
	}

	/* Succeeded: the border box is placed in the content box. */
	box->x = rect.x - tree->origin_x + box->margin[CSS_LEFT];
	box->y = top + box->margin[CSS_TOP];
	return 0;
}

/*
 * Reports the highest a float that clears a side (CSS_FLOAT_NONE for none)
 * may go in the current block's content box: not above an earlier float's
 * top, nor above what it clears; a very low value when nothing holds it.
 */
layout_unit
layout_float_floor(
	const struct layout_tree *tree,
	int clear)
{
	const struct float_rect *earlier;
	layout_unit least;
	size_t at;

	least = layout_clearance(tree, clear);
	if (tree->floats == NULL)
		return least;
	for (at = 0; at < tree->floats->count; at++) {
		earlier = wb_vector_at(tree->floats, at);
		if (earlier->y - tree->origin_y > least)
			least = earlier->y - tree->origin_y;
	}
	return least;
}

/*
 * Reports the room a line has between the floats beside a band of the
 * current block's content box (from top to bottom): its left and right
 * edges in the content box.
 */
void
layout_line_room(
	const struct layout_tree *tree,
	layout_unit top,
	layout_unit bottom,
	layout_unit width,
	layout_unit *left,
	layout_unit *right)
{
	layout_unit until;

	/* A block laid out without a limit is measured: its lines are as long as their content, whatever floats are beside them. */
	if (tree->measuring != 0 && width >= LAYOUT_MEASURE_ROOM) {
		*left = 0;
		*right = width;
		return;
	}

	/* The room a float would have, except that a float's shape takes the place of its margin box. */
	float_room(tree, layout_floats_count(tree), top, bottom, width, 1, left, right, &until);
}

/*
 * Reports the room a box with a formatting context of its own has between
 * the floats beside a band of the current block's content box, as
 * layout_line_room does for a line: such a box keeps out of the margin box
 * of a float, whatever its shape is.  until is where the next float below
 * the band starts, in the content box (LAYOUT_BAND_ENDLESS when none does).
 */
void
layout_band_room(
	const struct layout_tree *tree,
	layout_unit top,
	layout_unit bottom,
	layout_unit width,
	layout_unit *left,
	layout_unit *right,
	layout_unit *until)
{
	/* A block laid out without a limit is measured, and its content is as wide as it is without floats. */
	if (tree->measuring != 0 && width >= LAYOUT_MEASURE_ROOM) {
		*until = LAYOUT_BAND_ENDLESS;
		*left = 0;
		*right = width;
		return;
	}

	/* The room a float would have. */
	float_room(tree, layout_floats_count(tree), top, bottom, width, 0, left, right, until);
}

/*
 * Reports the edges a list item's marker outside its line hangs from at top of
 * the current block's content box: those of the box, or of the floats beside it
 * that were there before the item (the first count of the context's).
 */
void
layout_marker_room(
	const struct layout_tree *tree,
	size_t count,
	layout_unit top,
	layout_unit width,
	layout_unit *left,
	layout_unit *right)
{
	layout_unit until;

	/* A block measured without a limit has no edge but its own. */
	if (tree->measuring != 0 && width >= LAYOUT_MEASURE_ROOM) {
		*left = 0;
		*right = width;
		return;
	}

	/* The item's own floats leave the marker where it is. */
	if (count > layout_floats_count(tree))
		count = layout_floats_count(tree);
	float_room(tree, count, top, top, width, 1, left, right, &until);
}

/* Tells whether a float of the current context has a shape of its own. */
int
layout_floats_shaped(
	const struct layout_tree *tree)
{
	const struct float_rect *rect;
	size_t index;

	if (tree->floats == NULL)
		return 0;
	for (index = 0; index < tree->floats->count; index++) {
		rect = wb_vector_at(tree->floats, index);
		if (rect->shape != NULL)
			return 1;
	}
	return 0;
}

/*
 * Reports the top of the next band of the current block's content box
 * where a float ends below top, or top when no float ends below it.
 */
layout_unit
layout_below_float(
	const struct layout_tree *tree,
	layout_unit top)
{
	layout_unit next;

	/* The nearest float bottom below the top. */
	next = float_next_bottom(tree, top);

	/* Reports it. */
	return next;
}

/*
 * Reports how far down a box that clears a side (CSS_FLOAT_LEFT,
 * CSS_FLOAT_RIGHT or CSS_CLEAR_BOTH) must start, in the current block's
 * content box: below every float of that side; a very high value when it
 * clears nothing.
 */
layout_unit
layout_clearance(
	const struct layout_tree *tree,
	int clear)
{
	const struct float_rect *rect;
	layout_unit bottom;
	size_t index;

	/* Nothing to clear. */
	bottom = -((layout_unit)1 << 30);
	if (clear == CSS_FLOAT_NONE || tree->floats == NULL)
		return bottom;

	/* The lowest bottom of the floats of the side. */
	for (index = 0; index < tree->floats->count; index++) {
		rect = wb_vector_at(tree->floats, index);
		if (clear != CSS_CLEAR_BOTH && rect->side != clear)
			continue;
		if (rect->y + rect->height - tree->origin_y > bottom)
			bottom = rect->y + rect->height - tree->origin_y;
	}

	/* Reports it. */
	return bottom;
}

/*
 * Reports the bottom of the lowest float of the current context, in the
 * current block's content box (zero when there is none).
 */
layout_unit
layout_floats_bottom(
	const struct layout_tree *tree)
{
	const struct float_rect *rect;
	layout_unit bottom;
	size_t index;

	/* The lowest bottom. */
	bottom = 0;
	if (tree->floats == NULL)
		return bottom;
	for (index = 0; index < tree->floats->count; index++) {
		rect = wb_vector_at(tree->floats, index);
		if (rect->y + rect->height - tree->origin_y > bottom)
			bottom = rect->y + rect->height - tree->origin_y;
	}

	/* Reports it. */
	return bottom;
}

/*
 * Reports how far down the floats of the current context matter, in the
 * current block's content box: the lowest bottom, or top of one of a negative
 * height; a very low value when there are none.
 */
layout_unit
layout_floats_reach(
	const struct layout_tree *tree)
{
	const struct float_rect *last;

	if (tree->floats == NULL || tree->floats->count == 0)
		return -((layout_unit)1 << 30);

	/* The last float knows it of all before it. */
	last = wb_vector_at(tree->floats, tree->floats->count - 1U);
	return last->reach - tree->origin_y;
}

/* Reports how many floats the current context has. */
size_t
layout_floats_count(
	const struct layout_tree *tree)
{
	if (tree->floats == NULL)
		return 0;
	return tree->floats->count;
}

/*
 * Keeps with a block, laid out at the tree's origin, the floats its content
 * left in the current context: those after the first before.  replaced is the
 * box of the previous tree the block stands for (NULL: none).  Tells whether
 * the block has them all (not without the memory for them).
 */
int
layout_floats_keep(
	struct layout_tree *tree,
	struct layout_box *box,
	const struct layout_box *replaced,
	size_t before)
{
	const struct layout_kept_floats *earlier;
	const struct layout_box *child;
	struct layout_kept_floats *kept;
	struct float_rect *rects;
	layout_unit dx;
	layout_unit dy;
	size_t count;

	/* None. */
	earlier = box->kept_floats;
	if (earlier == NULL && replaced != NULL)
		earlier = replaced->kept_floats;
	box->kept_floats = NULL;
	count = layout_floats_count(tree) - before;
	if (count == 0)
		return 1;
	kept = wb_arena_alloc(&tree->arena, sizeof(*kept));
	if (kept == NULL)
		return 0;
	kept->count = count;

	/* The same ones as it or the box it stands for had, or as one of its children has: the memory is shared. */
	child = box->first_child;
	while (earlier == NULL || !float_kept_same(earlier, tree->floats, before, &dx, &dy)) {
		if (child == NULL) {
			earlier = NULL;
			break;
		}
		earlier = child->kept_floats;
		child = child->next;
	}
	if (earlier != NULL) {
		kept->rects = earlier->rects;
		kept->x = tree->origin_x - dx;
		kept->y = tree->origin_y - dy;
		box->kept_floats = kept;
		return 1;
	}

	/* Its own copy. */
	rects = wb_arena_alloc(&tree->arena, count * sizeof(*rects));
	if (rects == NULL)
		return 0;
	memcpy(rects, wb_vector_at(tree->floats, before), count * sizeof(*rects));
	kept->rects = rects;
	kept->x = tree->origin_x;
	kept->y = tree->origin_y;
	box->kept_floats = kept;
	return 1;
}

/* Adds a float to a context, and notes how far down the floats up to it matter. */
static int
float_add(
	struct wb_vector *floats,
	struct float_rect *rect)
{
	const struct float_rect *last;
	int error;

	rect->reach = rect->height > 0 ? rect->y + rect->height : rect->y;
	if (floats->count != 0) {
		last = wb_vector_at(floats, floats->count - 1U);
		if (last->reach > rect->reach)
			rect->reach = last->reach;
	}
	error = wb_vector_push(floats, rect);
	return error;
}

/* Tells whether kept floats are those of a context after the first before, all moved by the same distance, and reports it. */
static int
float_kept_same(
	const struct layout_kept_floats *kept,
	const struct wb_vector *floats,
	size_t before,
	layout_unit *dx,
	layout_unit *dy)
{
	const struct float_rect *now;
	const struct float_rect *then;
	size_t index;

	if (kept->count != floats->count - before)
		return 0;
	for (index = 0; index < kept->count; index++) {
		now = wb_vector_at(floats, before + index);
		then = &kept->rects[index];
		if (index == 0) {
			*dx = now->x - then->x;
			*dy = now->y - then->y;
		}
		if (now->x - then->x != *dx || now->y - then->y != *dy || now->width != then->width || now->height != then->height ||
		    now->side != then->side || now->shape != then->shape)
			return 0;
	}
	return 1;
}

/*
 * Puts the floats kept with a block back in the current context, where the
 * block's layout at the tree's origin would leave them.
 */
int
layout_floats_return(
	struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_kept_floats *kept;
	struct float_rect rect;
	size_t index;
	int error;

	kept = box->kept_floats;
	if (kept == NULL || tree->floats == NULL)
		return 0;
	for (index = 0; index < kept->count; index++) {
		rect = kept->rects[index];
		rect.x += tree->origin_x - kept->x;
		rect.y += tree->origin_y - kept->y;
		error = float_add(tree->floats, &rect);
		if (error != 0)
			return error;
	}

	/* Succeeded: what follows the block meets its floats. */
	return 0;
}

/* Tells whether a float's margin box reaches into a band (top inclusive, bottom exclusive). */
static int
float_overlaps(
	const struct float_rect *rect,
	layout_unit top,
	layout_unit bottom)
{
	/* A float that ends above the band, or starts below it, does not. */
	if (rect->y + rect->height <= top)
		return 0;
	if (rect->y >= bottom)
		return 0;

	/* It does. */
	return 1;
}

/* Finds the room between the floats beside a band of the current content box (edges in the content box), and where the next float below the band starts; count is how many of the context's floats, from the first, are looked at. */
static void
float_room(
	const struct layout_tree *tree,
	size_t count,
	layout_unit top,
	layout_unit bottom,
	layout_unit width,
	int shaped,
	layout_unit *left,
	layout_unit *right,
	layout_unit *until)
{
	const struct float_rect *rect;
	layout_unit edge;
	layout_unit shape_left;
	layout_unit shape_right;
	size_t index;
	int overlaps;

	/* The whole width when no float is beside the band. */
	*left = 0;
	*right = width;
	*until = LAYOUT_BAND_ENDLESS;
	if (tree->floats == NULL)
		return;

	/* Each float beside the band narrows its side. */
	if (bottom <= top)
		bottom = top + 1;
	for (index = 0; index < count; index++) {
		rect = wb_vector_at(tree->floats, index);

		/* One of no width takes no room. */
		if (rect->width <= 0)
			continue;
		overlaps = float_overlaps(rect, tree->origin_y + top, tree->origin_y + bottom);
		if (!overlaps) {
			/* One that starts below the band may be beside a taller one. */
			edge = rect->y - tree->origin_y;
			if (edge >= bottom && edge < *until)
				*until = edge;
			continue;
		}

		/* Beside a shape, a band takes only what the shape reaches in it. */
		if (shaped && rect->shape != NULL) {
			if (!layout_shape_extent(rect->shape, tree->origin_y + top - rect->y, tree->origin_y + bottom - rect->y, &shape_left, &shape_right))
				continue;
			if (rect->side == CSS_FLOAT_LEFT) {
				edge = rect->x + shape_right - tree->origin_x;
				if (edge > *left)
					*left = edge;
			} else {
				edge = rect->x + shape_left - tree->origin_x;
				if (edge < *right)
					*right = edge;
			}
			continue;
		}

		/* A left float pushes the left edge right; a right one the right edge left. */
		if (rect->side == CSS_FLOAT_LEFT) {
			edge = rect->x + rect->width - tree->origin_x;
			if (edge > *left)
				*left = edge;
		} else {
			edge = rect->x - tree->origin_x;
			if (edge < *right)
				*right = edge;
		}
	}
}

/* Finds the nearest bottom of a float below top in the current content box, or top when there is none. */
static layout_unit
float_next_bottom(
	const struct layout_tree *tree,
	layout_unit top)
{
	const struct float_rect *rect;
	layout_unit bottom;
	layout_unit best;
	size_t index;
	int found;

	/* The smallest bottom below the top. */
	best = top;
	found = 0;
	if (tree->floats == NULL)
		return best;
	for (index = 0; index < tree->floats->count; index++) {
		rect = wb_vector_at(tree->floats, index);
		bottom = rect->y + rect->height - tree->origin_y;
		if (bottom <= top)
			continue;
		if (!found || bottom < best) {
			best = bottom;
			found = 1;
		}
	}

	/* The band below, or the same top. */
	return best;
}
