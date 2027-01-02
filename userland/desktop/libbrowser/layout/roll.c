/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rolled scroller: one scroll container whose content the drawing may
 * move for another place of its scroll without running the layout or painting
 * again.  Its pins are kept in a table of their own (layout_tree.roll_pins),
 * apart from the sticky pass's table, which a scroll of the page makes again
 * and compares: the content's pin, and one for each box that sticks to the
 * scroller.  In a painted list their numbers follow the tree's own pins.
 */

#include "layout/layout.h"

#include <errno.h>
#include <string.h>

static void roll_sticky(struct layout_tree *tree, const struct layout_box *box, size_t index);
static int roll_scaled(const struct layout_box *box, const struct layout_box *top);
static int roll_ties(const struct layout_tree *tree, const struct layout_box *box, int depth);

/*
 * Gives the number of the first pin of the rolled scroller in a tree's list:
 * after the tree's own, or after the pin 0 (none), which is always there.
 */
uint32_t
layout_roll_base(
	const struct layout_tree *tree)
{
	/* A tree without sticky and fixed boxes keeps no table of pins. */
	if (tree->pin_count == 0)
		return 1U;

	/* Succeeded: the numbers after the tree's pins. */
	return tree->pin_count;
}

/*
 * Makes a box the scroller whose content the drawing may move, and its pins,
 * without laying the page out again.  A NULL box, or a reason it may not
 * (LAYOUT_ROLL_*), makes none; the reason is kept.  Returns 0 or ENOMEM (the
 * tree is left without a rolled scroller).
 */
int
layout_roll_apply(
	struct layout_tree *tree,
	const struct layout_box *box,
	unsigned flags)
{
	struct layout_pin *pins;
	struct layout_pin *content;
	uint32_t *of;
	double x;
	double y;
	size_t index;
	int scrolled;
	int scaled;

	/* The scroller of an earlier call is forgotten. */
	tree->roll_box = NULL;
	tree->roll_count = 0;
	tree->roll_flags = 0;

	/* A box the drawing may not move, or none: only the reason is kept. */
	if (box == NULL || flags != 0U) {
		tree->roll_flags = flags;
		return 0;
	}

	/* The tables are taken once for a tree (its arena gives nothing back): a pin for the content and one for each sticky box. */
	if (tree->roll_pins == NULL) {
		pins = wb_arena_alloc(&tree->arena, (tree->sticky_count + 1U) * sizeof(struct layout_pin));
		if (pins == NULL)
			return ENOMEM;
		of = NULL;
		if (tree->pin_count != 0) {
			of = wb_arena_alloc(&tree->arena, tree->pin_count * sizeof(uint32_t));
			if (of == NULL)
				return ENOMEM;
		}
		tree->roll_pins = pins;
		tree->roll_of = of;
	}
	tree->roll_box = box;

	/* The content's pin: moved by what moves the scroller, from the place of the scroll the layout moved the content by. */
	content = &tree->roll_pins[0];
	memset(content, 0, sizeof(*content));
	content->kind = LAYOUT_PIN_ROLL;
	content->outer = layout_pin_tree_of(tree, box);
	scrolled = layout_scroll_offset(box, &x, &y);
	if (scrolled)
		content->rolled = box->scrolled_y;
	tree->roll_count = 1U;

	/* No box of the tree's table has a pin of the roll yet. */
	if (tree->pin_count != 0)
		memset(tree->roll_of, 0, tree->pin_count * sizeof(uint32_t));

	/* The sticky and fixed boxes inside the scroller, in tree order, so that the one above a box has its pin before it. */
	for (index = 0; index < tree->sticky_count; index++)
		roll_sticky(tree, box, index);

	/* A scroller painted scaled moves its content by other than the person's distance. */
	scaled = roll_scaled(box, NULL);
	if (scaled)
		tree->roll_flags |= LAYOUT_ROLL_GROUP;

	/* The anchors are looked at once for a scroller (the tree holds as many boxes as the page). */
	if (tree->roll_anchor_box != box) {
		tree->roll_anchored = roll_ties(tree, tree->root, 0);
		tree->roll_anchor_box = box;
	}
	if (tree->roll_anchored)
		tree->roll_flags |= LAYOUT_ROLL_ANCHOR;

	/* Succeeded: the content may be moved. */
	return 0;
}

/*
 * Tells whether a box moves as content of the rolled scroller: one in its flow,
 * or out of the flow with a containing block inside it (the boxes the scroll
 * moves, scroll.c).  The scroller itself does not.
 */
int
layout_roll_holds(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_box *up;
	int depth;

	/* The scroller's own box, its border and its background stay. */
	if (tree->roll_box == NULL || box == tree->roll_box)
		return 0;

	/* Up by what holds each box, to the scroller or past it. */
	depth = 0;
	for (up = box; up != NULL && depth <= LAYOUT_DEPTH_MAX; ) {
		depth++;
		if (up == tree->roll_box)
			return 1;
		if (up->out_of_flow)
			up = layout_containing_box(up);
		else
			up = layout_above(up);
	}

	/* The scroller does not hold it. */
	return 0;
}

/*
 * Gives the number of the pin the items of a box have when the box's pin of
 * the tree is pin: pin itself outside the rolled scroller's content, else the
 * roll's pin that stands for that box.
 */
uint32_t
layout_roll_pin(
	const struct layout_tree *tree,
	const struct layout_box *box,
	uint32_t pin)
{
	uint32_t base;
	int held;

	/* Without a rolled scroller, and outside its content, the tree's pin. */
	if (tree->roll_box == NULL)
		return pin;
	held = layout_roll_holds(tree, box);
	if (!held)
		return pin;

	/* A box of sticky inside the scroller has its own pin in the roll's table. */
	if (pin != 0 && pin < tree->pin_count && tree->roll_of[pin] != 0)
		return tree->roll_of[pin];

	/* Succeeded: the box moves as the content does. */
	base = layout_roll_base(tree);
	return base;
}

/*
 * Gives the pin of the tree that moves what a pin of a list holds: for a pin
 * of the rolled scroller the one that moves the scroller, else the pin itself.
 */
uint32_t
layout_pin_outer(
	const struct layout_tree *tree,
	uint32_t pin)
{
	uint32_t base;

	/* A number outside the roll's pins is a pin of the tree. */
	if (tree->roll_box == NULL)
		return pin;
	base = layout_roll_base(tree);
	if (pin < base || pin - base >= tree->roll_count)
		return pin;

	/* Succeeded: the scroller's. */
	return tree->roll_pins[pin - base].outer;
}

/*
 * Gives a sticky or fixed box of the tree (the index in layout_tree.sticky) its
 * place in the roll's table when the scroller holds it: a pin of its own when
 * it sticks to the scroller, else the pin of what is above it.
 */
static void
roll_sticky(
	struct layout_tree *tree,
	const struct layout_box *box,
	size_t index)
{
	const struct layout_box *sticky;
	struct layout_sticky_limits limits;
	struct layout_pin *pin;
	layout_unit port_top;
	layout_unit port_bottom;
	layout_unit rolled;
	layout_unit back;
	layout_unit on;
	uint32_t base;
	uint32_t upper;
	int32_t up;
	int held;
	int limited;
	int own;
	int scaled;

	/* Only a box the scroller's content holds. */
	sticky = tree->sticky[index];
	held = layout_roll_holds(tree, sticky);
	if (!held)
		return;

	/* The pin of the nearest box above it that has one in the roll's table, else the content's. */
	base = layout_roll_base(tree);
	upper = base;
	for (up = tree->pin_up[index]; up >= 0; up = tree->pin_up[up]) {
		if (tree->roll_of[(size_t)up + 1U] != 0) {
			upper = tree->roll_of[(size_t)up + 1U];
			break;
		}
	}

	/* A fixed box, and a box that does not stick to the scroller, move as what is above them does. */
	limited = 0;
	if (sticky->style->position != CSS_POSITION_FIXED)
		limited = layout_sticky_limits(sticky, 0, &limits);
	if (!limited || limits.port != box) {
		tree->roll_of[index + 1U] = upper;
		return;
	}

	/* A pin of its own: the sticky box's against the scroller's scrollport, measured from the place the content was laid out at. */
	port_top = box->y + box->border[CSS_TOP];
	port_bottom = port_top + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];
	rolled = tree->roll_pins[0].rolled;
	pin = &tree->roll_pins[tree->roll_count];
	memset(pin, 0, sizeof(*pin));
	pin->kind = LAYOUT_PIN_ROLL_STICKY;
	pin->has_lead = limits.has_lead;
	pin->has_trail = limits.has_trail;
	pin->lead = port_top + limits.lead - limits.start - rolled;
	pin->trail = port_bottom - limits.trail - limits.end - rolled;
	pin->low = limits.low;
	pin->high = limits.high;

	/* A box the scroller itself limits moves with the content while those limits stay: the rooms are kept before they are cut. */
	own = layout_sticky_port_rooms(sticky, &limits, &back, &on);
	if (own) {
		pin->port_block = 1;
		pin->low = back;
		pin->high = on;
	}
	pin->baked = sticky->sticky_dy;
	pin->rolled = rolled;
	pin->outer = tree->roll_pins[0].outer;
	tree->roll_of[index + 1U] = base + tree->roll_count;
	tree->roll_count++;

	/* A box that sticks inside another that does, or inside a scaled one: one pin cannot say how it moves. */
	scaled = roll_scaled(sticky->out_of_flow ? layout_containing_box(sticky) : layout_above(sticky), box);
	if (scaled || tree->roll_pins[upper - base].kind == LAYOUT_PIN_ROLL_STICKY)
		tree->roll_flags |= LAYOUT_ROLL_NESTED;
}

/*
 * Tells whether a box or one above it, up to the box top (not looked at;
 * NULL: the root), is painted scaled.  A walk cut off by its depth answers
 * that one is.
 */
static int
roll_scaled(
	const struct layout_box *box,
	const struct layout_box *top)
{
	const struct layout_box *up;
	layout_unit origin_x;
	layout_unit origin_y;
	float scale_x;
	float scale_y;
	int depth;
	int scaled;
	int fixed;

	/* Up by what holds each box as the scale is painted around it. */
	depth = 0;
	for (up = box; up != NULL && up != top; ) {
		if (depth > LAYOUT_DEPTH_MAX)
			return 1;
		depth++;
		scaled = layout_paint_scale(up, &scale_x, &scale_y, &origin_x, &origin_y);
		if (scaled)
			return 1;

		/* A box fixed in the viewport is painted in no box above it. */
		fixed = layout_fixed_to_viewport(up);
		if (fixed)
			break;
		up = up->out_of_flow && up->style->position == CSS_POSITION_FIXED ? layout_containing_box(up) : layout_above(up);
	}

	/* None of them is scaled. */
	return 0;
}

/*
 * Tells whether an anchor places a box of a subtree where one of the two is
 * moved by the rolled scroller and the other is not, or moved by another
 * pin.  A walk cut off by its depth answers that one does.
 */
static int
roll_ties(
	const struct layout_tree *tree,
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	uint32_t placed;
	uint32_t anchor;
	int held;
	int ties;

	if (box == NULL)
		return 0;
	if (depth > LAYOUT_DEPTH_MAX)
		return 1;

	/* This box against its anchor, when the scroller holds one of them. */
	if (box->anchored && box->anchor_box != NULL) {
		held = layout_roll_holds(tree, box) || layout_roll_holds(tree, box->anchor_box);
		if (held) {
			placed = layout_pin_of(tree, box);
			anchor = layout_pin_of(tree, box->anchor_box);
			if (placed != anchor)
				return 1;
		}
	}

	/* The boxes inside it. */
	for (child = box->first_child; child != NULL; child = child->next) {
		ties = roll_ties(tree, child, depth + 1);
		if (ties)
			return 1;
	}

	/* None inside it does. */
	return 0;
}
