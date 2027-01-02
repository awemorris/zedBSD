/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * position: sticky against the scroll of the page.
 *
 * A sticky box is laid out where it would be in the flow (it is a positioned
 * box); this pass then moves it, with everything inside it, so that its
 * border box stays inside the scrollport shrunk by its top, right, bottom and
 * left offsets, as far as its containing block's content box less the box's
 * margins allows (the table's, for a cell, row or row group of a table; an
 * auto margin counts as none; see
 * https://drafts.csswg.org/css-position-3/#stickypos-insets).  The scrollport
 * is the viewport at the page's scroll, or, for a box inside a scroll
 * container (up the boxes that contain it: a fixed box is held by the
 * viewport, not by what is above it), that element's padding box (the scroll
 * of such an element is already in the position of the boxes inside it).  The pass can be run again for
 * another scroll without laying the page out again: each box remembers how
 * far it is moved.
 */

#include "layout/layout.h"

#include <errno.h>
#include <string.h>

/* The most nested boxes searched: as deep as the layout's other walks go. */
#define STICKY_DEPTH	LAYOUT_DEPTH_MAX

static int sticky_collect(struct layout_tree *tree, struct layout_box *box, struct wb_vector *found, int depth, int inside);
static int sticky_followed(const struct layout_box *box, const struct layout_box *sticky, int depth);
static int sticky_anchors(const struct layout_box *box, int depth);
static int sticky_inside(const struct layout_box *box, const struct layout_box *outer);
static void sticky_shift(struct layout_box *box, const struct layout_box *root, layout_unit dx, layout_unit dy, int depth);
static void sticky_follow(struct layout_box *box, const struct layout_box *sticky, layout_unit dx, layout_unit dy, int depth);
static int sticky_edge(const struct css_length *length, layout_unit size, layout_unit *result);
static layout_unit sticky_clamp(layout_unit shift, layout_unit low, layout_unit high);
static layout_unit sticky_margin(const struct layout_box *box, int side);
static struct layout_box *sticky_limit_box(const struct layout_box *box);
static void sticky_limit_edges(const struct layout_box *box, const struct layout_box *block, layout_unit *left, layout_unit *right, layout_unit *top, layout_unit *bottom);
static void sticky_rooms(layout_unit start, layout_unit end, layout_unit limit_start, layout_unit limit_end, layout_unit *low, layout_unit *high);
static const struct layout_box *sticky_scrollport(const struct layout_box *block);
static void sticky_axis(layout_unit start, layout_unit end, layout_unit port_start, layout_unit port_end, const struct css_length *lead, const struct css_length *trail, layout_unit limit_start, layout_unit limit_end, layout_unit *shift);

/*
 * Finds the sticky boxes of a laid out tree (in tree order), makes their pins
 * (pin.c: how far the drawing moves what they hold) and places them for a
 * page scrolled by scroll_y.
 */
int
layout_sticky_build(
	struct layout_tree *tree)
{
	struct wb_vector found;
	struct layout_box **boxes;
	struct layout_box *box;
	struct layout_pin *pins;
	int32_t *pin_up;
	const struct layout_box *up;
	size_t index;
	int anchors;
	int followed;
	int depth;
	int error;

	/* The boxes, in tree order, and the pins the drawing moves them by (none yet). */
	tree->sticky = NULL;
	tree->sticky_count = 0;
	tree->sticky_scroll = -1;
	tree->sticky_scroll_x = -1;
	tree->pins = NULL;
	tree->pin_count = 0;
	tree->pin_up = NULL;
	tree->pin_flags = 0;
	tree->roll_box = NULL;
	tree->roll_pins = NULL;
	tree->roll_count = 0;
	tree->roll_of = NULL;
	tree->roll_flags = 0;
	tree->roll_anchor_box = NULL;
	tree->roll_anchored = 0;
	tree->scroll_apart = 0;
	error = layout_snap_collect(tree);
	if (error != 0)
		return error;
	if (tree->root == NULL)
		return 0;
	wb_vector_init(&found, sizeof(struct layout_box *));
	error = sticky_collect(tree, tree->root, &found, 0, 0);
	if (error != 0) {
		wb_vector_release(&found);
		tree->pin_flags = 0;
		return error;
	}
	if (found.count == 0) {
		wb_vector_release(&found);
		return 0;
	}

	/* They live as long as the tree. */
	boxes = wb_arena_alloc(&tree->arena, found.count * sizeof(struct layout_box *));
	if (boxes == NULL) {
		wb_vector_release(&found);
		tree->pin_flags = 0;
		return ENOMEM;
	}
	pins = wb_arena_alloc(&tree->arena, (found.count + 1U) * sizeof(struct layout_pin));
	if (pins == NULL) {
		wb_vector_release(&found);
		tree->pin_flags = 0;
		return ENOMEM;
	}
	pin_up = wb_arena_alloc(&tree->arena, found.count * sizeof(int32_t));
	if (pin_up == NULL) {
		wb_vector_release(&found);
		tree->pin_flags = 0;
		return ENOMEM;
	}

	/* The boxes, none of them moving yet. */
	for (index = 0; index < found.count; index++)
		boxes[index] = *(struct layout_box **)wb_vector_at(&found, index);
	memset(pins, 0, (found.count + 1U) * sizeof(struct layout_pin));
	memset(pin_up, 0, found.count * sizeof(int32_t));
	tree->sticky = boxes;
	tree->sticky_count = found.count;
	tree->pins = pins;
	tree->pin_count = (uint32_t)found.count + 1U;
	tree->pin_up = pin_up;
	wb_vector_release(&found);

	/* The nearest sticky or fixed box above each (a fixed box in the viewport does not move what is inside it with the box above it). */
	for (index = 0; index < tree->sticky_count; index++) {
		box = tree->sticky[index];
		pin_up[index] = -1;
		depth = 0;
		up = box->out_of_flow && box->style->position == CSS_POSITION_FIXED ? layout_containing_box(box) : layout_above(box);
		while (up != NULL && depth <= STICKY_DEPTH) {
			depth++;
			if (up->pin_serial == tree->serial && up->pin != 0) {
				pin_up[index] = (int32_t)up->pin - 1;
				break;
			}
			if (layout_fixed_to_viewport(up))
				break;

			/* A fixed box in a box that contains it is held by that box, not by what is between. */
			up = up->out_of_flow && up->style->position == CSS_POSITION_FIXED ? layout_containing_box(up) : layout_above(up);
		}
	}

	/* A box a sticky box does not hold but an anchor ties to it follows it from outside: the drawing cannot move that alike. */
	anchors = sticky_anchors(tree->root, 0);
	for (index = 0; anchors && index < tree->sticky_count; index++) {
		box = tree->sticky[index];
		if (box->style->position == CSS_POSITION_FIXED)
			continue;
		followed = sticky_followed(tree->root, box, 0);
		if (followed)
			tree->pin_flags |= LAYOUT_PIN_FOLLOW;
	}

	/* Placed for the scroll. */
	layout_sticky_apply(tree, tree->scroll_x, tree->scroll_y);
	return 0;
}

/*
 * Tells whether a box that its pin moves is inside a box painted scaled: the
 * drawing would have to move it by the scaled move, which the pins do not say.
 */
int
layout_sticky_scaled(
	const struct layout_tree *tree)
{
	const struct layout_box *box;
	const struct layout_box *up;
	layout_unit origin_x;
	layout_unit origin_y;
	float scale_x;
	float scale_y;
	size_t index;
	int depth;
	int scaled;
	int fixed;

	/* Each box that moves, up to the next one that does (which is looked at in its own turn). */
	for (index = 0; index < tree->sticky_count; index++) {
		if (tree->pins[index + 1U].kind == LAYOUT_PIN_NONE)
			continue;
		box = tree->sticky[index];
		up = box->out_of_flow && box->style->position == CSS_POSITION_FIXED ? layout_containing_box(box) : layout_above(box);
		depth = 0;
		while (up != NULL) {
			if (depth > STICKY_DEPTH)
				return 1;
			depth++;
			if (up->pin_serial == tree->serial && up->pin != 0 && up->pin < tree->pin_count && tree->pins[up->pin].kind != LAYOUT_PIN_NONE)
				break;

			/* A box painted scaled around it (a fixed box in the viewport can be the one). */
			scaled = layout_paint_scale(up, &scale_x, &scale_y, &origin_x, &origin_y);
			if (scaled)
				return 1;
			fixed = layout_fixed_to_viewport(up);
			if (fixed)
				break;
			up = up->out_of_flow && up->style->position == CSS_POSITION_FIXED ? layout_containing_box(up) : layout_above(up);
		}
	}

	/* No box that moves is in a scaled one. */
	return 0;
}

/*
 * Moves the sticky boxes for a page scrolled by scroll_y; reports whether
 * any box moved (the display list is then built again).  Each box's pin is
 * made with the move: how far the boxes it holds move for any other scroll.
 */
int
layout_sticky_apply(
	struct layout_tree *tree,
	layout_unit scroll_x,
	layout_unit scroll_y)
{
	struct layout_box *box;
	struct layout_box *block;
	const struct layout_box *clip;
	struct layout_pin own;
	struct layout_pin effective;
	const struct layout_pin *above;
	layout_unit port_left;
	layout_unit port_right;
	layout_unit port_top;
	layout_unit port_bottom;
	layout_unit port_width;
	layout_unit port_height;
	layout_unit natural_x;
	layout_unit natural_y;
	layout_unit lead_inset;
	layout_unit trail_inset;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;
	layout_unit dx;
	layout_unit dy;
	size_t index;
	int32_t up;
	int above_moves;
	int has_lead;
	int has_trail;
	int moved;

	/* The same scroll leaves the boxes where they are. */
	moved = 0;
	if (tree->sticky_count == 0 || (tree->sticky_scroll == scroll_y && tree->sticky_scroll_x == scroll_x))
		return 0;
	tree->sticky_scroll = scroll_y;
	tree->sticky_scroll_x = scroll_x;

	/* Boxes are about to move: the reaches kept for the searches are forgotten. */
	tree->hit_serial = 0;

	/* The boxes in tree order, so that the one above a box has its pin before it. */
	tree->pin_flags &= ~LAYOUT_PIN_NESTED;
	for (index = 0; index < tree->sticky_count; index++) {
		box = tree->sticky[index];

		/* What moves the boxes around this one: the pin of the box above it, when that one moves. */
		memset(&effective, 0, sizeof(effective));
		above = NULL;
		above_moves = 0;
		up = tree->pin_up[index];
		if (up >= 0) {
			above = &tree->pins[(size_t)up + 1U];
			if (above->kind != LAYOUT_PIN_NONE)
				above_moves = 1;
		}

		/* A fixed box in the viewport was placed in the viewport at the scroll the tree was built for; it moves with any further scroll so that it stays there (one an anchor places scrolls with the anchor). */
		if (box->style->position == CSS_POSITION_FIXED) {
			dx = box->anchored ? 0 : scroll_x - tree->scroll_x;
			dy = box->anchored ? 0 : scroll_y - tree->scroll_y;
			if (!box->anchored) {
				effective.kind = LAYOUT_PIN_FIXED;
				effective.lead = -tree->scroll_y;
				effective.baked = dy;
			}
			tree->pins[index + 1U] = effective;
			if (dx == box->sticky_dx && dy == box->sticky_dy)
				continue;
			sticky_shift(box, box, dx - box->sticky_dx, dy - box->sticky_dy, 0);
			box->sticky_dx = dx;
			box->sticky_dy = dy;
			moved = 1;
			continue;
		}

		/* Its containing block gives the limit (a table's cell, row or row group: the table), the nearest scroll container from there the scrollport. */
		block = sticky_limit_box(box);
		if (block == NULL) {
			/* Not moved by itself: what is inside it moves with the box above, if any. */
			if (above_moves)
				effective = *above;
			tree->pins[index + 1U] = effective;
			continue;
		}
		clip = sticky_scrollport(block);
		if (clip != NULL) {
			port_left = clip->x + clip->border[CSS_LEFT];
			port_right = port_left + clip->padding[CSS_LEFT] + clip->width + clip->padding[CSS_RIGHT];
			port_top = clip->y + clip->border[CSS_TOP];
			port_bottom = port_top + clip->padding[CSS_TOP] + clip->height + clip->padding[CSS_BOTTOM];
		} else {
			port_left = scroll_x;
			port_right = scroll_x + tree->viewport_width;
			port_top = scroll_y;
			port_bottom = scroll_y + tree->viewport_height;
		}

		/* Records the sticky box's non-auto insets resolved against its scrollport. */
		port_width = port_right - port_left;
		port_height = port_bottom - port_top;
		box->used_inset[CSS_TOP] = 0;
		box->used_inset[CSS_RIGHT] = 0;
		box->used_inset[CSS_BOTTOM] = 0;
		box->used_inset[CSS_LEFT] = 0;
		(void)sticky_edge(&box->style->offset[CSS_TOP], port_height, &box->used_inset[CSS_TOP]);
		(void)sticky_edge(&box->style->offset[CSS_RIGHT], port_width, &box->used_inset[CSS_RIGHT]);
		(void)sticky_edge(&box->style->offset[CSS_BOTTOM], port_height, &box->used_inset[CSS_BOTTOM]);
		(void)sticky_edge(&box->style->offset[CSS_LEFT], port_width, &box->used_inset[CSS_LEFT]);
		box->used_inset_known = 1;

		/* Where the border box would be without the move or its own translation (which is added to where it sticks), and the room its containing block's content box less its margins gives. */
		natural_x = box->x - box->sticky_dx - box->transform_dx;
		natural_y = box->y - box->sticky_dy - box->transform_dy;
		sticky_limit_edges(box, block, &left, &right, &top, &bottom);
		dx = 0;
		dy = 0;
		sticky_axis(natural_x,
		    natural_x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT],
		    port_left, port_right, &box->style->offset[CSS_LEFT], &box->style->offset[CSS_RIGHT], left, right, &dx);
		if (clip != NULL) {
			/* A scroll container is the scrollport at scroll zero: the box moves the same for every scroll of the page. */
			sticky_axis(natural_y,
			    natural_y + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM],
			    port_top, port_bottom, &box->style->offset[CSS_TOP], &box->style->offset[CSS_BOTTOM], top, bottom, &dy);
			if (above_moves) {
				if (sticky_inside(clip, tree->sticky[up]))
					effective = *above;
				else
					tree->pin_flags |= LAYOUT_PIN_NESTED;
			}
		} else {
			/* The viewport is the scrollport: the pin says where the box is for any scroll, and gives this one. */
			lead_inset = 0;
			trail_inset = 0;
			has_trail = sticky_edge(&box->style->offset[CSS_BOTTOM], tree->viewport_height, &trail_inset);
			has_lead = sticky_edge(&box->style->offset[CSS_TOP], tree->viewport_height, &lead_inset);
			memset(&own, 0, sizeof(own));
			layout_pin_sticky(&own,
			    natural_y,
			    natural_y + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM],
			    tree->viewport_height, has_lead, lead_inset, has_trail, trail_inset, top, bottom);
			dy = layout_pin_shift(&own, scroll_y);
			own.baked = dy;

			/* What the box holds moves as the box does when nothing around it moves, as the box above does when this one stays, and as a fixed box above does (this box stays in it). */
			if (!has_lead && !has_trail) {
				if (above_moves)
					effective = *above;
			} else if (!above_moves) {
				effective = own;
			} else if (above->kind == LAYOUT_PIN_FIXED) {
				effective = *above;
			} else {
				tree->pin_flags |= LAYOUT_PIN_NESTED;
			}
		}
		tree->pins[index + 1U] = effective;
		if (dx == box->sticky_dx && dy == box->sticky_dy)
			continue;

		/* The box and what is inside it, and the boxes placed by an anchor in it. */
		sticky_shift(box, box, dx - box->sticky_dx, dy - box->sticky_dy, 0);
		sticky_follow(tree->root, box, dx - box->sticky_dx, dy - box->sticky_dy, 0);
		box->sticky_dx = dx;
		box->sticky_dy = dy;
		moved = 1;
	}
	return moved;
}

/*
 * Gives where a sticky box stands and how far it may move along one axis (the
 * horizontal one when horizontal is nonzero), as the pass moves it.  Positions
 * are those of the laid out tree with the move and the translation of the box
 * itself taken out; the move of a box around it is in them still.  Returns 0
 * for a box the pass does not move on the axis.
 */
int
layout_sticky_limits(
	const struct layout_box *box,
	int horizontal,
	struct layout_sticky_limits *limits)
{
	const struct layout_box *block;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;
	layout_unit unused;
	int lead;
	int trail;

	/* Only the boxes the pass moves, once it has resolved their offsets. */
	if (box->style->position != CSS_POSITION_STICKY || box->out_of_flow || !box->used_inset_known)
		return 0;
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	lead = horizontal ? CSS_LEFT : CSS_TOP;
	trail = horizontal ? CSS_RIGHT : CSS_BOTTOM;
	block = sticky_limit_box(box);
	if (block == NULL)
		return 0;

	/* The offsets of the axis, and the scrollport they are against. */
	memset(limits, 0, sizeof(*limits));
	limits->has_lead = sticky_edge(&box->style->offset[lead], 0, &unused);
	limits->has_trail = sticky_edge(&box->style->offset[trail], 0, &unused);
	if (!limits->has_lead && !limits->has_trail)
		return 0;
	limits->lead = box->used_inset[lead];
	limits->trail = box->used_inset[trail];
	limits->port = sticky_scrollport(block);

	/* The border box where the flow put it, and the room its containing block's content box less its margins gives. */
	sticky_limit_edges(box, block, &left, &right, &top, &bottom);
	if (horizontal) {
		limits->start = box->x - box->sticky_dx - box->transform_dx;
		limits->end = limits->start + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		sticky_rooms(limits->start, limits->end, left, right, &limits->low, &limits->high);
	} else {
		limits->start = box->y - box->sticky_dy - box->transform_dy;
		limits->end = limits->start + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		sticky_rooms(limits->start, limits->end, top, bottom, &limits->low, &limits->high);
	}
	return 1;
}

/*
 * Tells whether the scroll container a sticky box is held in (limits->port)
 * is also what limits it, and if so gives the room its content box less the
 * box's margins leaves before the box's start (back) and past its end (on) on
 * the vertical axis, before they are cut at 0 as layout_sticky_limits cuts
 * them.  Returns 0 for a box another box limits.
 */
int
layout_sticky_port_rooms(
	const struct layout_box *box,
	const struct layout_sticky_limits *limits,
	layout_unit *back,
	layout_unit *on)
{
	const struct layout_box *block;
	layout_unit left;
	layout_unit right;
	layout_unit top;
	layout_unit bottom;

	/* Only a box its scroll container itself limits. */
	block = sticky_limit_box(box);
	if (block == NULL || block != limits->port)
		return 0;

	/* The edges of that content box less the margins, from where the flow put the box. */
	sticky_limit_edges(box, block, &left, &right, &top, &bottom);
	*back = top - limits->start;
	*on = bottom - limits->end;

	/* Succeeded: the scroller limits the box. */
	return 1;
}

/* Moves the boxes placed by an anchor inside a sticky box (and not themselves inside it) with it. */
static void
sticky_follow(
	struct layout_box *box,
	const struct layout_box *sticky,
	layout_unit dx,
	layout_unit dy,
	int depth)
{
	struct layout_box *child;
	const struct layout_box *up;
	int inside;

	if (depth > STICKY_DEPTH)
		return;
	if (box->anchored && box->anchor_box != NULL && box != sticky) {
		inside = 0;
		for (up = box->anchor_box; up != NULL; up = up->parent) {
			if (up == sticky) {
				inside = 1;
				break;
			}
		}
		for (up = box; inside && up != NULL; up = up->parent) {
			if (up == sticky)
				inside = 0;
		}
		if (inside)
			sticky_shift(box, box, dx, dy, 0);
	}
	for (child = box->first_child; child != NULL; child = child->next)
		sticky_follow(child, sticky, dx, dy, depth + 1);
}

/*
 * Finds the sticky boxes under a box, in tree order, and gives each its pin's
 * number.  inside says that a box that moves is above this one: a box the
 * drawing could not paint as a layer of its own there (a fixed box in the viewport that is
 * not a block, or a box that is not a plain block) is noted, since it would
 * not move with the pin of the box that holds it.
 */
static int
sticky_collect(
	struct layout_tree *tree,
	struct layout_box *box,
	struct wb_vector *found,
	int depth,
	int inside)
{
	struct layout_box *child;
	int block;
	int held;
	int error;

	/* Boxes this deep are not searched, so none of them is known to stay right for another scroll. */
	if (depth > STICKY_DEPTH) {
		tree->scroll_apart = 1;
		return 0;
	}

	/* Where an anchor places a box may be asked of the viewport's scroll, and the pass does not ask again. */
	if (box->anchored)
		tree->scroll_apart = 1;

	/* A block or an inline block with the position (the lines of an inline box are not boxes to move); a fixed box in the viewport stays where the viewport is. */
	held = 0;
	block = box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK;
	if (((box->style->position == CSS_POSITION_STICKY && !box->out_of_flow) ||
	    layout_fixed_to_viewport(box)) && block) {
		held = 1;
		box->sticky_dx = 0;
		box->sticky_dy = 0;

		/* The pin is the next one in the tree's table (the first is none). */
		box->pin = (uint32_t)found->count + 1U;
		box->pin_serial = tree->serial;
		error = wb_vector_push(found, &box);
		if (error != 0)
			return error;

		/* Only a plain block is painted as a layer of its own. */
		if (inside && box->kind != LAYOUT_BLOCK)
			tree->pin_flags |= LAYOUT_PIN_ODD;
	} else if (layout_fixed_to_viewport(box)) {
		/* A fixed box in the viewport that is not a block is not moved by the pass, and not by its parent's move either. */
		tree->scroll_apart = 1;
		if (inside)
			tree->pin_flags |= LAYOUT_PIN_ODD;
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		if (layout_reuse_frozen(tree, child))
			continue;
		error = sticky_collect(tree, child, found, depth + 1, inside || held);
		if (error != 0)
			return error;
	}
	return 0;
}

/* Reports whether a box is a box or inside it. */
static int
sticky_inside(
	const struct layout_box *box,
	const struct layout_box *outer)
{
	const struct layout_box *up;
	int depth;

	/* Walks up from the box to the outer one. */
	depth = 0;
	for (up = box; up != NULL && depth <= STICKY_DEPTH; up = up->parent) {
		depth++;
		if (up == outer)
			return 1;
	}

	/* Not under it. */
	return 0;
}

/* Reports whether any box under a box (the box too) is placed by an anchor. */
static int
sticky_anchors(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	int found;

	if (depth > STICKY_DEPTH)
		return 0;
	if (box->anchored && box->anchor_box != NULL)
		return 1;
	for (child = box->first_child; child != NULL; child = child->next) {
		found = sticky_anchors(child, depth + 1);
		if (found)
			return 1;
	}
	return 0;
}

/*
 * Reports whether a sticky box has a box that follows it from outside (the
 * boxes sticky_follow moves), without moving anything.
 */
static int
sticky_followed(
	const struct layout_box *box,
	const struct layout_box *sticky,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *up;
	int inside;
	int found;

	if (depth > STICKY_DEPTH)
		return 0;
	if (box->anchored && box->anchor_box != NULL && box != sticky) {
		inside = 0;
		for (up = box->anchor_box; up != NULL; up = up->parent) {
			if (up == sticky) {
				inside = 1;
				break;
			}
		}
		for (up = box; inside && up != NULL; up = up->parent) {
			if (up == sticky)
				inside = 0;
		}
		if (inside)
			return 1;
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		found = sticky_followed(child, sticky, depth + 1);
		if (found)
			return 1;
	}
	return 0;
}

/*
 * Gives the pin the items painted for a box have: the pin of the box that
 * moves it (layout_pin_tree_of), or, for a box of the content of the rolled
 * scroller, the roll's pin that stands for it (layout_roll_pin).
 */
uint32_t
layout_pin_of(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	uint32_t pin;
	uint32_t shown;

	/* The tree's pin of the box that moves it, and what stands for it in the rolled scroller's content. */
	pin = layout_pin_tree_of(tree, box);
	shown = layout_roll_pin(tree, box, pin);

	/* Succeeded: the pin of the box's items. */
	return shown;
}

/*
 * Gives the pin of the box that moves the box (the box's own, or the nearest
 * one around it that is a sticky or fixed box of the tree): 0 for none.  A
 * fixed box in the viewport that is not one of the tree's boxes does not move
 * what is inside it, so the search stops there; one in a box that contains it
 * is held by that box, so the search goes on from that box.
 */
uint32_t
layout_pin_tree_of(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_box *up;
	int depth;

	/* Walks up from the box to the first that has a pin of this tree. */
	depth = 0;
	for (up = box; up != NULL && depth <= STICKY_DEPTH; ) {
		depth++;
		if (up->pin != 0 && up->pin_serial == tree->serial && up->pin < tree->pin_count)
			return up->pin;
		if (layout_fixed_to_viewport(up))
			return 0;
		if (up->out_of_flow && up->style->position == CSS_POSITION_FIXED)
			up = layout_containing_box(up);
		else
			up = layout_above(up);
	}

	/* No box that moves holds it. */
	return 0;
}

/*
 * Moves a box and the boxes that are placed absolutely inside it.  A fixed
 * box stays; an inline box has no place of its own (its lines move with the
 * block that holds them).  Where a box's content box starts after the final
 * pass moves too: the next tree, which may take the box, moves the box's
 * content from there (reuse.c), and the content is here now.
 */
static void
sticky_shift(
	struct layout_box *box,
	const struct layout_box *root,
	layout_unit dx,
	layout_unit dy,
	int depth)
{
	struct layout_box *child;
	int top;
	int fixed;

	if (depth > STICKY_DEPTH)
		return;
	if (box->kind != LAYOUT_INLINE && box->kind != LAYOUT_TEXT) {
		box->x += dx;
		box->y += dy;
		/* Only the placing of a box out of the flow reads these; one in the flow keeps what a flex record compares. */
		if (box->out_of_flow) {
			box->static_x += dx;
			box->static_y += dy;
			box->cb_left += dx;
			box->cb_right += dx;
			box->cb_top += dy;
			box->cb_bottom += dy;
		}
		box->abs_x += dx;
		box->abs_y += dy;
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		/* One in the top layer is placed in the viewport, not in this box. */
		top = layout_in_top_layer(child);
		if (top)
			continue;

		/* Nor does a box fixed to the viewport move. */
		fixed = layout_fixed_to_viewport(child);
		if (fixed)
			continue;
		if (child->out_of_flow && child->style->position == CSS_POSITION_FIXED) {
			const struct layout_box *cb;
			for (cb = layout_containing_box(child); cb != NULL && cb != root; cb = cb->parent)
				;
			if (cb == NULL)
				continue;
		}
		sticky_shift(child, root, dx, dy, depth + 1);
	}
}

/* Resolves an offset against the scrollport's size; reports whether it is not auto. */
static int
sticky_edge(
	const struct css_length *length,
	layout_unit size,
	layout_unit *result)
{
	if (length->unit == CSS_UNIT_PX) {
		*result = layout_from_px(length->value);
		return 1;
	}
	if (css_length_relative(length)) {
		*result = layout_length_percent(size, length);
		return 1;
	}
	return 0;
}

/* Keeps a shift between two limits (the low one is not above the high one). */
static layout_unit
sticky_clamp(
	layout_unit shift,
	layout_unit low,
	layout_unit high)
{
	if (shift > high)
		shift = high;
	if (shift < low)
		shift = low;
	return shift;
}

/*
 * One axis: the border box from start to end moves into the scrollport
 * shrunk by the lead and trail offsets, the trail offset first so that the lead
 * one wins; then the limits (the containing block's content box less the box's
 * margins) hold it.
 */
static void
sticky_axis(
	layout_unit start,
	layout_unit end,
	layout_unit port_start,
	layout_unit port_end,
	const struct css_length *lead,
	const struct css_length *trail,
	layout_unit limit_start,
	layout_unit limit_end,
	layout_unit *shift)
{
	layout_unit inset;
	layout_unit moved;
	layout_unit low;
	layout_unit high;

	moved = 0;
	if (sticky_edge(trail, port_end - port_start, &inset) && end > port_end - inset)
		moved = port_end - inset - end;
	if (sticky_edge(lead, port_end - port_start, &inset) && start + moved < port_start + inset)
		moved = port_start + inset - start;
	if (moved != 0) {
		sticky_rooms(start, end, limit_start, limit_end, &low, &high);
		moved = sticky_clamp(moved, low, high);
	}
	*shift = moved;
}

/* How far back and on the limits let a box from start to end move (never less than not at all). */
static void
sticky_rooms(
	layout_unit start,
	layout_unit end,
	layout_unit limit_start,
	layout_unit limit_end,
	layout_unit *low,
	layout_unit *high)
{
	*low = limit_start - start < 0 ? limit_start - start : 0;
	*high = limit_end - end > 0 ? limit_end - end : 0;
}

/* The edges of the containing block's content box less a sticky box's margins. */
static void
sticky_limit_edges(
	const struct layout_box *box,
	const struct layout_box *block,
	layout_unit *left,
	layout_unit *right,
	layout_unit *top,
	layout_unit *bottom)
{
	*left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	*right = *left + block->width;
	*top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	*bottom = *top + block->height;
	*left += sticky_margin(box, CSS_LEFT);
	*right -= sticky_margin(box, CSS_RIGHT);
	*top += sticky_margin(box, CSS_TOP);
	*bottom -= sticky_margin(box, CSS_BOTTOM);
}

/* The margin a sticky box keeps from its containing block's content box: an auto one counts as none. */
static layout_unit
sticky_margin(
	const struct layout_box *box,
	int side)
{
	if (box->style->margin[side].unit == CSS_UNIT_AUTO)
		return 0;
	return box->margin[side];
}

/*
 * Gives the box whose content box limits how far a sticky box moves: for a
 * table's cell, row or row group the table (rows and row groups are not
 * containers of their own), for any other box the nearest block around it;
 * NULL for none.
 */
static struct layout_box *
sticky_limit_box(
	const struct layout_box *box)
{
	struct layout_box *up;
	int display;
	int depth;

	/* A part of a table: up through its row and row group to the table. */
	display = box->style->display;
	if (display == CSS_DISPLAY_TABLE_CELL || display == CSS_DISPLAY_TABLE_ROW || display == CSS_DISPLAY_TABLE_ROW_GROUP) {
		up = box->parent;
		depth = 0;
		while (up != NULL && depth <= STICKY_DEPTH &&
		    (up->style->display == CSS_DISPLAY_TABLE_ROW || up->style->display == CSS_DISPLAY_TABLE_ROW_GROUP)) {
			up = up->parent;
			depth++;
		}
		if (up != NULL && (up->kind == LAYOUT_BLOCK || up->kind == LAYOUT_ANONYMOUS_BLOCK) &&
		    (up->style->display == CSS_DISPLAY_TABLE || up->style->display == CSS_DISPLAY_INLINE_TABLE))
			return up;
	}

	/* Any other box, and a cell that is not in a table (a flex item): the nearest block around it. */
	up = box->parent;
	while (up != NULL && up->kind != LAYOUT_BLOCK && up->kind != LAYOUT_ANONYMOUS_BLOCK)
		up = up->parent;
	return up;
}

/*
 * Gives the scroll container a sticky box is held in, from the block that
 * limits it up the boxes that contain it; NULL for the viewport.  A box that
 * clips with overflow: clip is no scroll container, and nothing above a box
 * that is fixed to the viewport scrolls what is inside that box.
 */
static const struct layout_box *
sticky_scrollport(
	const struct layout_box *block)
{
	const struct layout_box *up;
	const struct css_style *style;
	int depth;
	int clips;
	int fixed;

	/* Up from the block, by what contains each box. */
	depth = 0;
	for (up = block; up != NULL && depth <= STICKY_DEPTH; ) {
		depth++;

		/* A box that scrolls or hides on an axis (visible beside clip does neither). */
		style = up->style;
		clips = layout_clips(up);
		if (clips &&
		    ((style->overflow_x != CSS_OVERFLOW_VISIBLE && style->overflow_x != CSS_OVERFLOW_CLIP) ||
		    (style->overflow_y != CSS_OVERFLOW_VISIBLE && style->overflow_y != CSS_OVERFLOW_CLIP)))
			return up;

		/* The viewport holds a fixed box no ancestor contains. */
		fixed = layout_fixed_to_viewport(up);
		if (fixed)
			return NULL;

		/* A box out of the flow is held by its containing block, not by what is between. */
		if (up->out_of_flow)
			up = layout_containing_box(up);
		else
			up = layout_above(up);
	}

	/* No scroll container holds it. */
	return NULL;
}
