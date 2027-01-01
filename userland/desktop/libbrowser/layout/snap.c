/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * CSS Scroll Snap: where a scroll container comes to rest.  Given a container and the place a scroll wants, this
 * finds the place it snaps to, from the boxes of the container's scroll area that have a scroll-snap-align.  It reads
 * the laid out tree as it is (the boxes are already moved by the container's scroll) and writes nothing; page/snap.c
 * decides when to ask.  All positions are the layout's pixels, counted from the scroll origin.
 * https://drafts.csswg.org/css-scroll-snap-1/
 */

#include "layout/layout.h"

#include "css/css.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * A snapping container as a search measures it, kept on the stack of one search: the scrollport (the padding box less
 * scroll-padding) and the range its scroll runs over, on the axes that snap (index 0 is across, 1 down).
 */
struct snap_port {
	const struct layout_box *container;
	/* Whether this is the viewport, whose scroll the boxes of the tree are not moved by. */
	int viewport;
	/* How far the tree's boxes are scrolled already. */
	double current[2];
	/* The near and far edges of the scrollport, in the tree's coordinates. */
	double start[2];
	double end[2];
	/* The least and the most the container can be scrolled. */
	double low[2];
	double high[2];
	/* The axes that snap (1 across, 2 down), whether a place must be a snap position, and which axis the block one is. */
	unsigned axes;
	int mandatory;
	int block_axis;
	/* Whether the scroll starts at the right or bottom edge (writing mode and direction), so start and end swap. */
	int flip[2];
};

/*
 * The most looks at the areas inside larger areas one search makes (a page can nest any number of them); past it a
 * larger area is taken as usable over its whole length.
 */
#define SNAP_INNER_BUDGET 65536

/*
 * The snap area of one box as a search measured it, kept in the search's own list: near_at is the scroll position
 * that brings the area's near edge to the port's (so the area spans near_at..near_at + size in scroll positions),
 * stop the aligned position (in whole pixels inside what can be scrolled), axes the snapping axes it aligns on.
 */
struct snap_area {
	double near_at[2];
	double size[2];
	double stop[2];
	unsigned axes;
	int always;
	const struct layout_box *box;
};

/* The areas of one container and, per axis, their order by where they start, freed by the search that made it. */
struct snap_areas {
	struct snap_area *items;
	const struct snap_area **order;
	size_t count;
	size_t room;
};

/* The nearest position seen so far in one search of one axis. */
struct snap_best {
	int found;
	double distance;
	double position;
	const struct snap_area *area;
};

/*
 * One search of one axis, kept on its stack: where the scroll wants to be and where it began, the first position it
 * may not pass (with limited), and the best positions past the start, no farther than what is wanted as well, and at all.
 */
struct snap_pick {
	double wanted;
	double from;
	double limit;
	int direction;
	int limited;
	struct snap_best ahead;
	struct snap_best within;
	struct snap_best any;
};

static int snap_port_measure(const struct layout_snap_scroller *scroller, struct snap_port *port);
static const struct css_style *snap_flow_style(const struct layout_box *root);
static const struct layout_box *snap_next(const struct layout_box *container, const struct layout_box *box);
static int snap_container_of(const struct layout_box *box);
static int snap_candidate(const struct snap_port *port, const struct layout_box *box);
static int snap_area_measure(const struct snap_port *port, const struct layout_box *box, struct snap_area *area);
static double snap_clamp(double value, double low, double high);
static int snap_areas_collect(const struct snap_port *port, struct snap_areas *areas);
static void snap_areas_release(struct snap_areas *areas);
static void snap_areas_order(struct snap_areas *areas, int axis);
static int snap_order_x(const void *left, const void *right);
static int snap_order_y(const void *left, const void *right);
static int snap_visible(const struct snap_port *port, const struct snap_area *area, int axis, double at);
static const struct snap_area *snap_axis(const struct snap_port *port, struct snap_areas *areas, const struct layout_snap_query *query, int axis, const double *other_at, double *position);
static const struct snap_area *snap_choose(const struct snap_port *port, const struct snap_areas *areas, int axis, double wanted, double from, int way, const double *other_at, double *position);
static void snap_large(const struct snap_port *port, const struct snap_areas *areas, int axis, const struct snap_area *large, const double *other_at, size_t *budget, struct snap_pick *pick);
static void snap_offer_range(const struct snap_port *port, int axis, double low, double high, const struct snap_area *area, struct snap_pick *pick);
static void snap_offer(struct snap_pick *pick, double low, double high, const struct snap_area *area);
static void snap_keep(struct snap_best *best, double wanted, double at, const struct snap_area *area);
static int snap_area_nearest(const struct snap_port *port, struct snap_areas *areas, int axis, const struct snap_area *area, const double *other_at, double wanted, size_t *budget, double *position);
static const struct snap_area *snap_find_target(const struct snap_areas *areas, const struct layout_snap_target *target, int axis);
static int snap_holds(const struct layout_box *box, const struct dom_node *node);
static int snap_compare_boxes(const void *left, const void *right);
static const struct snap_area *snap_limit(const struct snap_port *port, const struct snap_areas *areas, int axis, double from, int direction, const double *other_at);

/*
 * Finds where a scroll of a container that snaps comes to rest.  Returns whether an axis snapped; the answer's x and
 * y are the query's on an axis that did not.  Without the memory to look at the areas nothing snaps.
 */
int
layout_snap_find(
	const struct layout_snap_scroller *container,
	const struct layout_snap_query *query,
	struct layout_snap_answer *answer)
{
	struct snap_port port;
	struct snap_areas areas;
	const struct snap_area *chosen[2];
	double wanted[2];
	double position[2];
	double at[2];
	unsigned axes;
	int measured;
	int status;
	int axis;
	int keep;
	int other;
	int fits;

	/* Nothing snaps yet. */
	memset(answer, 0, sizeof(*answer));
	answer->x = query->x;
	answer->y = query->y;

	/* A container that does not snap. */
	measured = snap_port_measure(container, &port);
	if (!measured)
		return 0;
	axes = query->axes & port.axes;
	if (axes == 0U)
		return 0;
	status = snap_areas_collect(&port, &areas);
	if (status != 0)
		return 0;

	/* The place asked for, inside what can be scrolled. */
	wanted[0] = snap_clamp(query->x, port.low[0], port.high[0]);
	wanted[1] = snap_clamp(query->y, port.low[1], port.high[1]);
	chosen[0] = NULL;
	chosen[1] = NULL;

	/* One axis looks only at the areas in view at the other one's place; two are chosen apart first. */
	if (axes != 3U) {
		axis = axes == 1U ? 0 : 1;
		chosen[axis] = snap_axis(&port, &areas, query, axis, &wanted[1 - axis], &position[axis]);
	} else {
		chosen[0] = snap_axis(&port, &areas, query, 0, NULL, &position[0]);
		chosen[1] = snap_axis(&port, &areas, query, 1, NULL, &position[1]);

		/* Each area chosen must be in view where the other axis comes to rest. */
		at[0] = chosen[0] != NULL ? position[0] : wanted[0];
		at[1] = chosen[1] != NULL ? position[1] : wanted[1];
		fits = chosen[0] == NULL || snap_visible(&port, chosen[0], 1, at[1]);
		if (fits)
			fits = chosen[1] == NULL || snap_visible(&port, chosen[1], 0, at[0]);
		if (!fits) {
			/* The axis that moves the least (the block one of two equal) stays, the other looks again from there. */
			keep = chosen[0] != NULL ? 0 : 1;
			if (chosen[0] != NULL && chosen[1] != NULL) {
				keep = port.block_axis;
				if (fabs(position[1 - keep] - wanted[1 - keep]) < fabs(position[keep] - wanted[keep]))
					keep = 1 - keep;
			}
			other = 1 - keep;
			if (chosen[other] == NULL) {
				/* Only one axis chose, and its area is out of view: it looks again. */
				other = keep;
				chosen[other] = snap_axis(&port, &areas, query, other, &wanted[1 - other], &position[other]);
			} else {
				chosen[other] = snap_axis(&port, &areas, query, other, &position[keep], &position[other]);
			}
		}
	}

	/* The axes that snapped. */
	if (chosen[0] != NULL) {
		answer->x = position[0];
		answer->area_x = chosen[0]->box;
		answer->axes |= 1U;
	}
	if (chosen[1] != NULL) {
		answer->y = position[1];
		answer->area_y = chosen[1]->box;
		answer->axes |= 2U;
	}
	snap_areas_release(&areas);

	/* Succeeded: whether an axis snapped. */
	return answer->axes != 0U;
}

/*
 * Narrows a range of scroll to the first position before and after a place that a scroll may not pass
 * (scroll-snap-stop: always); a side without such a position keeps what the caller put there.
 */
void
layout_snap_stops(
	const struct layout_snap_scroller *container,
	double x,
	double y,
	double *low_x,
	double *high_x,
	double *low_y,
	double *high_y)
{
	struct snap_port port;
	struct snap_areas areas;
	const struct snap_area *area;
	double at;
	double *low;
	double *high;
	size_t index;
	int measured;
	int status;
	int axis;

	/* A container that does not snap has no stops. */
	measured = snap_port_measure(container, &port);
	if (!measured)
		return;
	status = snap_areas_collect(&port, &areas);
	if (status != 0)
		return;

	/* Each axis that snaps. */
	for (axis = 0; axis < 2; axis++) {
		if ((port.axes & (1U << axis)) == 0U)
			continue;
		at = x;
		low = low_x;
		high = high_x;
		if (axis == 1) {
			at = y;
			low = low_y;
			high = high_y;
		}

		/* The nearest stop on each side, more than a pixel away. */
		for (index = 0; index < areas.count; index++) {
			area = &areas.items[index];
			if ((area->axes & (1U << axis)) == 0U || !area->always)
				continue;
			if (area->stop[axis] < at - 1.0 && area->stop[axis] > *low)
				*low = area->stop[axis];
			if (area->stop[axis] > at + 1.0 && area->stop[axis] < *high)
				*high = area->stop[axis];
		}
	}
	snap_areas_release(&areas);
}

/*
 * Lists the areas a container resting at x, y is aligned with on an axis, the
 * ones to stay with first: those with another aligned area inside them go
 * last, those aligned on both axes go first, and else they keep the order of
 * the tree; the ones that hold the focus or the :target are always kept.
 * Returns how many were written (at most room).
 */
size_t
layout_snap_aligned(
	const struct layout_snap_scroller *container,
	double x,
	double y,
	int axis,
	const struct dom_node *focus,
	const struct dom_node *target,
	struct layout_snap_target *out,
	size_t room)
{
	struct snap_port port;
	struct snap_areas areas;
	const struct snap_area **aligned;
	const struct layout_box **boxes;
	const struct layout_box *up;
	const struct layout_box *key;
	const struct snap_area *area;
	unsigned char *flags;
	double at[2];
	double position;
	size_t budget;
	size_t count;
	size_t written;
	size_t index;
	size_t slot;
	int other;
	int measured;
	int status;
	int pass;
	int holds;
	int found;

	/* A container that snaps on the axis, and its areas. */
	measured = snap_port_measure(container, &port);
	if (!measured || (port.axes & (1U << axis)) == 0U)
		return 0;
	status = snap_areas_collect(&port, &areas);
	if (status != 0)
		return 0;
	if (areas.count == 0U) {
		snap_areas_release(&areas);
		return 0;
	}
	aligned = malloc(areas.count * sizeof(*aligned));
	boxes = malloc(areas.count * sizeof(*boxes));
	flags = calloc(areas.count, 1U);
	if (aligned == NULL || boxes == NULL || flags == NULL) {
		free(aligned);
		free(boxes);
		free(flags);
		snap_areas_release(&areas);
		return 0;
	}

	/* The areas in view at the other axis' place whose position, or free stretch, is where the container rests. */
	at[0] = x;
	at[1] = y;
	other = 1 - axis;
	budget = SNAP_INNER_BUDGET;
	count = 0;
	snap_areas_order(&areas, axis);
	for (index = 0; index < areas.count; index++) {
		area = &areas.items[index];
		if ((area->axes & (1U << axis)) == 0U)
			continue;
		found = snap_area_nearest(&port, &areas, axis, area, &at[other], at[axis], &budget, &position);
		if (found && fabs(position - at[axis]) < 1.0)
			aligned[count++] = area;
	}

	/* Which are aligned on the other axis too, and which have another aligned one inside (bit 1, bit 2). */
	snap_areas_order(&areas, other);
	for (index = 0; index < count; index++) {
		area = aligned[index];
		boxes[index] = area->box;
		if ((area->axes & (1U << other)) == 0U)
			continue;
		found = snap_area_nearest(&port, &areas, other, area, &at[axis], at[other], &budget, &position);
		if (found && fabs(position - at[other]) < 1.0)
			flags[index] |= 1U;
	}
	if (count > 1U)
		qsort(boxes, count, sizeof(*boxes), snap_compare_boxes);
	for (index = 0; index < count; index++) {
		for (up = aligned[index]->box->parent; up != NULL && up != container->box; up = up->parent) {
			key = up;
			if (bsearch(&key, boxes, count, sizeof(*boxes), snap_compare_boxes) == NULL)
				continue;
			for (slot = 0; slot < count; slot++) {
				if (aligned[slot]->box == up)
					flags[slot] |= 2U;
			}
		}
	}

	/* In the order of preference: nothing inside and both axes, nothing inside, both axes, the rest. */
	written = 0;
	for (pass = 0; pass < 4 && written < room; pass++) {
		for (index = 0; index < count && written < room; index++) {
			holds = ((flags[index] & 2U) != 0U) * 2 + ((flags[index] & 1U) == 0U);
			if (holds != pass)
				continue;
			out[written].node = aligned[index]->box->node;
			out[written].pseudo = aligned[index]->box->pseudo;
			written++;
		}
	}

	/* The ones that hold the focus or the :target stay, taking the place of the last ones. */
	slot = written;
	for (index = 0; index < count && slot != 0U; index++) {
		holds = snap_holds(aligned[index]->box, focus) || snap_holds(aligned[index]->box, target);
		if (!holds)
			continue;
		found = 0;
		for (pass = 0; pass < (int)written; pass++) {
			if (out[pass].node == aligned[index]->box->node && out[pass].pseudo == aligned[index]->box->pseudo)
				found = 1;
		}
		if (found)
			continue;
		slot--;
		out[slot].node = aligned[index]->box->node;
		out[slot].pseudo = aligned[index]->box->pseudo;
	}
	free(aligned);
	free(boxes);
	free(flags);
	snap_areas_release(&areas);

	/* Succeeded: how many there are. */
	return written;
}

/*
 * Finds where a container that rested at x, y with the listed areas now goes:
 * on each axis the area that holds the focus, else the one that holds the
 * :target, else the first listed, if it is still an area of the container; an
 * axis none of whose areas is left chooses again.  Returns whether an axis
 * has a place; the answer's x and y are the given ones on an axis without.
 */
int
layout_snap_follow(
	const struct layout_snap_scroller *container,
	double x,
	double y,
	const struct layout_snap_target *const targets[2],
	const size_t counts[2],
	const struct dom_node *focus,
	const struct dom_node *target,
	struct layout_snap_answer *answer)
{
	struct snap_port port;
	struct snap_areas areas;
	struct layout_snap_query query;
	const struct snap_area *chosen[2];
	const struct snap_area *area;
	double at[2];
	double position[2];
	double nearer;
	size_t budget;
	size_t index;
	int rank[2];
	int measured;
	int status;
	int axis;
	int keep;
	int other;
	int found;
	int fits;
	int holds;

	/* Nothing moves yet. */
	memset(answer, 0, sizeof(*answer));
	answer->x = x;
	answer->y = y;
	measured = snap_port_measure(container, &port);
	if (!measured)
		return 0;
	status = snap_areas_collect(&port, &areas);
	if (status != 0)
		return 0;
	at[0] = snap_clamp(x, port.low[0], port.high[0]);
	at[1] = snap_clamp(y, port.low[1], port.high[1]);
	memset(&query, 0, sizeof(query));
	query.x = at[0];
	query.y = at[1];
	query.from_x = at[0];
	query.from_y = at[1];
	query.axes = 3U;
	query.way = LAYOUT_SNAP_END;
	budget = SNAP_INNER_BUDGET;

	/* The area each axis stays with: rank 2 for the focus', 1 for the :target's, 0 for the first of the list. */
	for (axis = 0; axis < 2; axis++) {
		chosen[axis] = NULL;
		rank[axis] = 0;
		position[axis] = at[axis];
		if ((port.axes & (1U << axis)) == 0U)
			continue;
		snap_areas_order(&areas, axis);
		for (index = 0; index < counts[axis]; index++) {
			area = snap_find_target(&areas, &targets[axis][index], axis);
			if (area == NULL)
				continue;
			holds = snap_holds(area->box, focus) ? 2 : snap_holds(area->box, target) ? 1 : 0;
			if (chosen[axis] != NULL && holds <= rank[axis])
				continue;
			chosen[axis] = area;
			rank[axis] = holds;
			if (holds == 2)
				break;
		}

		/* An area no longer than the port goes to its position; a longer one to the nearest place it can rest. */
		if (chosen[axis] != NULL) {
			position[axis] = chosen[axis]->stop[axis];
			if (chosen[axis]->size[axis] > port.end[axis] - port.start[axis]) {
				found = snap_area_nearest(&port, &areas, axis, chosen[axis], NULL, at[axis], &budget, &position[axis]);
				if (!found)
					chosen[axis] = NULL;

				/* One it would have to move within gives way to a nearer place of any area, unless it holds the focus or the :target. */
				if (found && rank[axis] == 0 && fabs(position[axis] - at[axis]) >= 1.0) {
					area = snap_axis(&port, &areas, &query, axis, NULL, &nearer);
					if (area != NULL && fabs(nearer - at[axis]) < fabs(position[axis] - at[axis])) {
						chosen[axis] = area;
						position[axis] = nearer;
					}
				}
			}
		}
		if (chosen[axis] == NULL)
			chosen[axis] = snap_axis(&port, &areas, &query, axis, NULL, &position[axis]);
	}

	/* Each area must be in view where the other axis rests; if not, the axis that ranks first stays and the other looks again. */
	if (chosen[0] != NULL && chosen[1] != NULL) {
		fits = snap_visible(&port, chosen[0], 1, position[1]);
		if (fits)
			fits = snap_visible(&port, chosen[1], 0, position[0]);
		if (!fits) {
			keep = port.block_axis;
			if (rank[1 - keep] > rank[keep])
				keep = 1 - keep;
			other = 1 - keep;
			chosen[other] = snap_axis(&port, &areas, &query, other, &position[keep], &position[other]);
			if (chosen[other] == NULL)
				position[other] = at[other];
		}
	}

	/* The axes that have a place. */
	if (chosen[0] != NULL) {
		answer->x = position[0];
		answer->area_x = chosen[0]->box;
		answer->axes |= 1U;
	}
	if (chosen[1] != NULL) {
		answer->y = position[1];
		answer->area_y = chosen[1]->box;
		answer->axes |= 2U;
	}
	snap_areas_release(&areas);

	/* Succeeded: whether an axis has a place. */
	return answer->axes != 0U;
}

/*
 * Lists the scroll containers that snap, in tree order, in the tree's arena
 * (nothing in a document where no style snaps).  Returns 0, or ENOMEM.
 */
int
layout_snap_collect(
	struct layout_tree *tree)
{
	const struct layout_box **found;
	const struct layout_box *box;
	size_t count;
	size_t index;
	int seen;
	int pass;
	int clips;
	int skips;

	/* None until counted. */
	tree->snappers = NULL;
	tree->snapper_count = 0;
	seen = css_snap_seen();
	if (!seen || tree->root == NULL)
		return 0;

	/* Counted, then listed. */
	found = NULL;
	count = 0;
	for (pass = 0; pass < 2; pass++) {
		index = 0;
		for (box = tree->root; box != NULL; box = snap_next(tree->root, box)) {
			if (box->kind != LAYOUT_BLOCK || box->control != 0 || box->style->scroll_snap_type == CSS_SNAP_NONE)
				continue;
			clips = layout_clips(box);
			skips = layout_box_skips(box);
			if (!clips || skips)
				continue;
			if (found != NULL)
				found[index] = box;
			index++;
		}
		if (pass == 0) {
			count = index;
			if (count == 0U)
				return 0;
			found = wb_arena_alloc(&tree->arena, count * sizeof(*found));
			if (found == NULL)
				return ENOMEM;
		}
	}
	tree->snappers = found;
	tree->snapper_count = count;

	/* Succeeded: the containers are listed. */
	return 0;
}

/* Finds the nearest place to wanted at which an area can rest (its position, or a free stretch of a long one); 0 when it has none in view. */
static int
snap_area_nearest(
	const struct snap_port *port,
	struct snap_areas *areas,
	int axis,
	const struct snap_area *area,
	const double *other_at,
	double wanted,
	size_t *budget,
	double *position)
{
	struct snap_pick pick;
	int visible;

	/* One out of view at the other axis' place cannot be rested on. */
	if (other_at != NULL) {
		visible = snap_visible(port, area, 1 - axis, *other_at);
		if (!visible)
			return 0;
	}

	/* Its position, and for a long one the stretches free of the areas inside it. */
	memset(&pick, 0, sizeof(pick));
	pick.wanted = wanted;
	pick.from = wanted;
	snap_offer(&pick, area->stop[axis], area->stop[axis], area);
	if (area->size[axis] > port->end[axis] - port->start[axis])
		snap_large(port, areas, axis, area, other_at, budget, &pick);
	if (!pick.any.found)
		return 0;
	*position = pick.any.position;

	/* Succeeded: the place. */
	return 1;
}

/* Finds the area of a recorded element (or its pseudo-element) that aligns on an axis, or NULL. */
static const struct snap_area *
snap_find_target(
	const struct snap_areas *areas,
	const struct layout_snap_target *target,
	int axis)
{
	const struct snap_area *area;
	size_t index;

	for (index = 0; index < areas->count; index++) {
		area = &areas->items[index];
		if ((area->axes & (1U << axis)) != 0U && area->box->node == target->node && area->box->pseudo == target->pseudo)
			return area;
	}

	/* The element has no such area any more. */
	return NULL;
}

/* Tells whether the boxes of a subtree include the box of a node (NULL: none). */
static int
snap_holds(
	const struct layout_box *box,
	const struct dom_node *node)
{
	const struct layout_box *inside;

	if (node == NULL)
		return 0;
	for (inside = box; inside != NULL; inside = snap_next(box, inside)) {
		if (inside->node == node)
			return 1;
	}

	/* None of them is the node's. */
	return 0;
}

/* Orders box pointers by address. */
static int
snap_compare_boxes(
	const void *left,
	const void *right)
{
	const struct layout_box *a = *(const struct layout_box *const *)left;
	const struct layout_box *b = *(const struct layout_box *const *)right;

	if (a < b)
		return -1;

	/* Equal or after. */
	return a > b;
}

/* Measures a container for a search; returns 0 when it does not snap. */
static int
snap_port_measure(
	const struct layout_snap_scroller *scroller,
	struct snap_port *port)
{
	const struct layout_box *container;
	const struct css_style *style;
	const struct css_style *flow;
	const struct dom_element *element;
	struct layout_scroll_extent extent;
	double zoom;
	double width;
	double height;
	double left;
	double top;
	double range_x;
	double range_y;
	double padding[4];
	unsigned type;
	int vertical;

	/* Only an element with a scroll-snap-type (the viewport's is the root element's). */
	container = scroller->box;
	if (container == NULL)
		return 0;
	style = container->style;
	type = style->scroll_snap_type;
	if (type == CSS_SNAP_NONE || container->node == NULL || container->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)container->node;
	memset(port, 0, sizeof(*port));
	port->container = container;
	port->viewport = scroller->viewport;
	port->mandatory = (type & CSS_SNAP_MANDATORY) != 0;

	/* The physical axes, the block one being across in a vertical writing mode (the body's gives the viewport's). */
	flow = style;
	if (scroller->viewport)
		flow = snap_flow_style(container);
	vertical = flow->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	port->block_axis = 1;
	if (vertical)
		port->block_axis = 0;
	switch (type & CSS_SNAP_AXIS) {
	case CSS_SNAP_X:
		port->axes = 1U;
		break;
	case CSS_SNAP_Y:
		port->axes = 2U;
		break;
	case CSS_SNAP_BLOCK:
		port->axes = 1U << port->block_axis;
		break;
	case CSS_SNAP_INLINE:
		port->axes = 1U << (1 - port->block_axis);
		break;
	default:
		port->axes = 3U;
		break;
	}
	layout_scroll_flows(flow, &port->flip[0], &port->flip[1]);

	/*
	 * How far the tree is scrolled, the port's box and the range: the viewport's are given (its boxes stand where the
	 * document has them, so the port moves with the scroll), an element's are measured from its box.
	 */
	if (scroller->viewport) {
		port->current[0] = scroller->x;
		port->current[1] = scroller->y;
		left = scroller->x;
		top = scroller->y;
		width = scroller->width;
		height = scroller->height;
		port->low[0] = scroller->low_x;
		port->high[0] = scroller->high_x;
		port->low[1] = scroller->low_y;
		port->high[1] = scroller->high_y;
	} else {
		zoom = style->zoom_base > 0.0f ? (double)style->zoom_base : 1.0;
		port->current[0] = element->scroll_x * zoom;
		port->current[1] = element->scroll_y * zoom;
		left = (double)layout_to_px(container->x + container->border[CSS_LEFT]);
		top = (double)layout_to_px(container->y + container->border[CSS_TOP]);
		width = (double)layout_to_px(container->padding[CSS_LEFT] + container->width + container->padding[CSS_RIGHT]);
		height = (double)layout_to_px(container->padding[CSS_TOP] + container->height + container->padding[CSS_BOTTOM]);

		/* The range: what is scrolled over past the padding box, toward the end or back toward the start. */
		layout_scroll_measure(container, layout_place_from_px((float)port->current[0]), layout_place_from_px((float)port->current[1]), &extent);
		range_x = (double)layout_to_px(extent.width) - width;
		range_y = (double)layout_to_px(extent.height) - height;
		if (range_x < 0.0)
			range_x = 0.0;
		if (range_y < 0.0)
			range_y = 0.0;
		if (extent.flip_x)
			port->low[0] = -range_x;
		else
			port->high[0] = range_x;
		if (extent.flip_y)
			port->low[1] = -range_y;
		else
			port->high[1] = range_y;
	}

	/* The scrollport: a percentage of scroll-padding is of the box's size. */
	layout_scroll_padding(style, width, height, padding);
	port->start[0] = left + padding[CSS_LEFT];
	port->end[0] = left + width - padding[CSS_RIGHT];
	port->start[1] = top + padding[CSS_TOP];
	port->end[1] = top + height - padding[CSS_BOTTOM];

	/* Succeeded: the container snaps. */
	return 1;
}

/* Gives the style whose writing mode and direction the viewport's scrolling takes: the body's, else the root's. */
static const struct css_style *
snap_flow_style(
	const struct layout_box *root)
{
	const struct layout_box *child;

	for (child = root->first_child; child != NULL; child = child->next) {
		if (child->node != NULL && child->style != NULL && dom_element_is(child->node, DOM_NS_HTML, DOM_TAG_BODY))
			return child->style;
	}

	/* A document with no body box. */
	return root->style;
}

/*
 * Resolves the four sides of scroll-padding (top, right, bottom, left) against the size of the box they are of, in
 * the layout's pixels (auto is 0).
 */
void
layout_scroll_padding(
	const struct css_style *style,
	double width,
	double height,
	double out[4])
{
	const struct css_length *padding;
	double basis;
	int side;

	for (side = 0; side < 4; side++) {
		padding = &style->scroll_padding[side];
		basis = side == CSS_TOP || side == CSS_BOTTOM ? height : width;
		out[side] = 0.0;
		if (padding->unit != CSS_UNIT_AUTO)
			out[side] = (double)css_length_at(padding, (float)basis);
	}
}

/* Gives the box after a box in the tree order of the boxes below a container (NULL after the last). */
static const struct layout_box *
snap_next(
	const struct layout_box *container,
	const struct layout_box *box)
{
	/* Down, else across, else up to where a sibling is left. */
	if (box->first_child != NULL)
		return box->first_child;
	while (box != container) {
		if (box->next != NULL)
			return box->next;
		box = box->parent;
	}

	/* Succeeded: there is no more. */
	return NULL;
}

/* Tells whether a box is a scroll container: it clips, and not only by visible or clip. */
static int
snap_container_of(
	const struct layout_box *box)
{
	int clips;
	int flat_x;
	int flat_y;

	/* The root's and the body's overflow are the viewport's. */
	clips = layout_clips(box);
	if (!clips)
		return 0;

	/* overflow: clip is not a scroll container. */
	flat_x = box->style->overflow_x == CSS_OVERFLOW_VISIBLE || box->style->overflow_x == CSS_OVERFLOW_CLIP;
	flat_y = box->style->overflow_y == CSS_OVERFLOW_VISIBLE || box->style->overflow_y == CSS_OVERFLOW_CLIP;
	if (flat_x && flat_y)
		return 0;

	/* Succeeded: it scrolls. */
	return 1;
}

/* Tells whether a box is one the container snaps to: it has an alignment and the container is the nearest around it. */
static int
snap_candidate(
	const struct snap_port *port,
	const struct layout_box *box)
{
	const struct layout_box *up;
	int scrolls;

	/* A box with a box of its own and an alignment (an inline box has none). */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_REPLACED)
		return 0;
	if (box->style->scroll_snap_align[0] == CSS_SNAP_ALIGN_NONE && box->style->scroll_snap_align[1] == CSS_SNAP_ALIGN_NONE)
		return 0;

	/* The containers around it, by the containing block for a box out of the flow. */
	up = box;
	for (;;) {
		/* A box fixed to the viewport does not move with its scroll, nor does anything inside it. */
		if (port->viewport && layout_fixed_to_viewport(up))
			return 0;
		if (up->out_of_flow)
			up = layout_containing_box(up);
		else
			up = layout_above(up);
		if (up == NULL)
			return port->viewport;
		if (up == port->container)
			return 1;
		scrolls = snap_container_of(up);
		if (scrolls)
			return 0;
	}
}

/* Measures the snap area of a box on both axes; returns 0 when it is not one of the container's areas. */
static int
snap_area_measure(
	const struct snap_port *port,
	const struct layout_box *box,
	struct snap_area *area)
{
	const struct layout_box *up;
	struct layout_paint_map map;
	layout_unit bounds[4];
	double lo;
	double hi;
	double near_at;
	double far_at;
	double position;
	unsigned align;
	int candidate;
	int mapped;
	int far_side;
	int axis;

	candidate = snap_candidate(port, box);
	if (!candidate)
		return 0;

	/* The border box, where the transforms of the box and of the ones around it in the container put it. */
	bounds[0] = box->x;
	bounds[1] = box->y;
	bounds[2] = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	bounds[3] = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	for (up = box; up != NULL && (port->viewport || up != port->container); up = layout_map_above(up)) {
		mapped = layout_paint_map(up, &map);
		if (mapped)
			layout_map_bounds(&map, bounds);
	}

	memset(area, 0, sizeof(*area));
	area->box = box;
	area->always = box->style->scroll_snap_stop == CSS_SNAP_STOP_ALWAYS;
	for (axis = 0; axis < 2; axis++) {
		/* The snap area: that rectangle with scroll-margin (negative margins leave no length, not less). */
		lo = (double)layout_to_px(bounds[axis]);
		hi = (double)layout_to_px(bounds[axis + 2]);
		if (axis == 0) {
			lo -= (double)box->style->scroll_margin[CSS_LEFT];
			hi += (double)box->style->scroll_margin[CSS_RIGHT];
		} else {
			lo -= (double)box->style->scroll_margin[CSS_TOP];
			hi += (double)box->style->scroll_margin[CSS_BOTTOM];
		}
		if (hi < lo)
			hi = lo;
		near_at = port->current[axis] + (lo - port->start[axis]);
		far_at = port->current[axis] + (hi - port->end[axis]);
		area->near_at[axis] = near_at;
		area->size[axis] = hi - lo;

		/* The alignment this axis takes: the block keyword's on the block axis. */
		align = box->style->scroll_snap_align[axis == port->block_axis ? 0 : 1];
		if ((port->axes & (1U << axis)) == 0U || align == CSS_SNAP_ALIGN_NONE)
			continue;

		/* Where the alignment puts the scroll: end of a flipped axis is its near side. */
		if (align == CSS_SNAP_ALIGN_CENTER) {
			position = port->current[axis] + ((lo + hi) / 2.0 - (port->start[axis] + port->end[axis]) / 2.0);
		} else {
			far_side = (align == CSS_SNAP_ALIGN_END) != port->flip[axis];
			position = near_at;
			if (far_side)
				position = far_at;
		}
		area->stop[axis] = snap_clamp(round(position), port->low[axis], port->high[axis]);
		area->axes |= 1U << axis;
	}

	/* Succeeded: whether the box aligns on a snapping axis. */
	return area->axes != 0U;
}

/* Puts a number inside a range. */
static double
snap_clamp(
	double value,
	double low,
	double high)
{
	if (value < low)
		return low;
	if (value > high)
		return high;

	/* Succeeded: it is inside. */
	return value;
}

/* Lists the areas of a container; returns ENOMEM with nothing held. */
static int
snap_areas_collect(
	const struct snap_port *port,
	struct snap_areas *areas)
{
	struct snap_area area;
	struct snap_area *items;
	const struct layout_box *box;
	size_t room;
	int has;

	memset(areas, 0, sizeof(*areas));
	for (box = snap_next(port->container, port->container); box != NULL; box = snap_next(port->container, box)) {
		has = snap_area_measure(port, box, &area);
		if (!has)
			continue;
		if (areas->count == areas->room) {
			room = areas->room == 0U ? 16U : areas->room * 2U;
			items = realloc(areas->items, room * sizeof(*items));
			if (items == NULL) {
				snap_areas_release(areas);
				return ENOMEM;
			}
			areas->items = items;
			areas->room = room;
		}
		areas->items[areas->count] = area;
		areas->count++;
	}

	/* Room for their order by start, made once the list stops moving. */
	if (areas->count != 0U) {
		areas->order = malloc(areas->count * sizeof(*areas->order));
		if (areas->order == NULL) {
			snap_areas_release(areas);
			return ENOMEM;
		}
	}

	/* Succeeded: the areas are listed. */
	return 0;
}

/* Frees what snap_areas_collect made. */
static void
snap_areas_release(
	struct snap_areas *areas)
{
	free(areas->items);
	free(areas->order);
	memset(areas, 0, sizeof(*areas));
}

/* Orders the areas by where they start on an axis. */
static void
snap_areas_order(
	struct snap_areas *areas,
	int axis)
{
	size_t index;

	for (index = 0; index < areas->count; index++)
		areas->order[index] = &areas->items[index];
	if (areas->count > 1U)
		qsort(areas->order, areas->count, sizeof(*areas->order), axis == 0 ? snap_order_x : snap_order_y);
}

/* Compares two areas of the order by their start across. */
static int
snap_order_x(
	const void *left,
	const void *right)
{
	const struct snap_area *a = *(const struct snap_area *const *)left;
	const struct snap_area *b = *(const struct snap_area *const *)right;

	if (a->near_at[0] < b->near_at[0])
		return -1;
	if (a->near_at[0] > b->near_at[0])
		return 1;

	/* Equal starts keep their place in the tree. */
	return a < b ? -1 : a > b;
}

/* Compares two areas of the order by their start down. */
static int
snap_order_y(
	const void *left,
	const void *right)
{
	const struct snap_area *a = *(const struct snap_area *const *)left;
	const struct snap_area *b = *(const struct snap_area *const *)right;

	if (a->near_at[1] < b->near_at[1])
		return -1;
	if (a->near_at[1] > b->near_at[1])
		return 1;

	/* Equal starts keep their place in the tree. */
	return a < b ? -1 : a > b;
}

/* Tells whether an area is in view along an axis when that axis is scrolled to a place. */
static int
snap_visible(
	const struct snap_port *port,
	const struct snap_area *area,
	int axis,
	double at)
{
	double length;
	double lo;
	double hi;

	length = port->end[axis] - port->start[axis];
	lo = area->near_at[axis];
	hi = lo + area->size[axis];

	/* An area of no length is a point, which may be on an edge. */
	if (area->size[axis] <= 0.0)
		return lo >= at && lo <= at + length;

	/* Succeeded: whether it overlaps the port. */
	return lo < at + length && hi > at;
}

/*
 * Chooses the position of one axis of a query, taking only the areas in view at other_at of the other axis when it
 * is given.  A proximity container leaves a place more than a third of the port from any position.  Returns the area
 * snapped to, or NULL.
 */
static const struct snap_area *
snap_axis(
	const struct snap_port *port,
	struct snap_areas *areas,
	const struct layout_snap_query *query,
	int axis,
	const double *other_at,
	double *position)
{
	const struct snap_area *area;
	double wanted;
	double from;
	double reach;
	int way;

	wanted = query->x;
	from = query->from_x;
	if (axis == 1) {
		wanted = query->y;
		from = query->from_y;
	}

	/* A proximity container looks for the nearest position, whatever way the scroll was made. */
	way = query->way;
	if (!port->mandatory)
		way = LAYOUT_SNAP_END;
	snap_areas_order(areas, axis);
	area = snap_choose(port, areas, axis, wanted, from, way, other_at, position);
	if (area == NULL)
		return NULL;
	reach = (port->end[axis] - port->start[axis]) / 3.0;
	if (!port->mandatory && fabs(*position - wanted) > reach)
		return NULL;

	/* Succeeded: the area it rests at. */
	return area;
}

/*
 * Picks the position of one axis: the nearest position, or with LAYOUT_SNAP_AHEAD the nearest one past where the
 * scroll began and not past the first that may not be passed (a scroll that wants to go past that one rests on it),
 * falling back to the nearest.  A box larger than the port gives its aligned position and the stretches of it that
 * are free of the areas inside it.
 */
static const struct snap_area *
snap_choose(
	const struct snap_port *port,
	const struct snap_areas *areas,
	int axis,
	double wanted,
	double from,
	int way,
	const double *other_at,
	double *position)
{
	const struct snap_area *area;
	const struct snap_area *limit;
	const struct snap_best *best;
	struct snap_pick pick;
	size_t budget;
	size_t index;

	/* The way the scroll went (none: the nearest). */
	memset(&pick, 0, sizeof(pick));
	pick.wanted = wanted;
	pick.from = from;
	if (wanted > from)
		pick.direction = 1;
	else if (wanted < from)
		pick.direction = -1;
	if (pick.direction == 0)
		way = LAYOUT_SNAP_END;

	/* A scroll on its way that wants past a position it may not pass rests there. */
	if (way != LAYOUT_SNAP_END) {
		limit = snap_limit(port, areas, axis, from, pick.direction, other_at);
		if (limit != NULL) {
			pick.limited = 1;
			pick.limit = limit->stop[axis];
			if ((wanted - pick.limit) * (double)pick.direction > 0.0) {
				*position = pick.limit;
				return limit;
			}
		}
	}

	budget = SNAP_INNER_BUDGET;
	for (index = 0; index < areas->count; index++) {
		area = &areas->items[index];
		if ((area->axes & (1U << axis)) == 0U)
			continue;
		if (other_at != NULL && !snap_visible(port, area, 1 - axis, *other_at))
			continue;
		snap_offer(&pick, area->stop[axis], area->stop[axis], area);
		if (area->size[axis] > port->end[axis] - port->start[axis])
			snap_large(port, areas, axis, area, other_at, &budget, &pick);
	}

	/* The positions ahead go first. */
	best = &pick.any;
	if (way != LAYOUT_SNAP_END && pick.ahead.found)
		best = &pick.ahead;

	/* A page's scroll skips no content: it stops at the last position it reaches, where there is one. */
	if (way == LAYOUT_SNAP_PAGE && pick.within.found)
		best = &pick.within;
	if (!best->found)
		return NULL;
	*position = best->position;

	/* Succeeded: the area of the position. */
	return best->area;
}

/*
 * Offers the stretches of an area larger than the port where it can rest: between two of its points (its start, the
 * positions of the areas inside it, its end) that are more than a port apart, the places free of those two areas.
 */
static void
snap_large(
	const struct snap_port *port,
	const struct snap_areas *areas,
	int axis,
	const struct snap_area *large,
	const double *other_at,
	size_t *budget,
	struct snap_pick *pick)
{
	const struct snap_area *inner;
	double length;
	double start;
	double end;
	double point;
	double next;
	double free_from;
	double free_to;
	size_t low;
	size_t high;
	size_t middle;

	length = port->end[axis] - port->start[axis];
	start = large->near_at[axis];
	end = start + large->size[axis];

	/* The first area of the order that does not start before this one. */
	low = 0;
	high = areas->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (areas->order[middle]->near_at[axis] < start)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The points in the order the areas inside it start, each stretch wider than the port offered. */
	point = start;
	free_from = start;
	for (; low < areas->count; low++) {
		inner = areas->order[low];
		if (inner->near_at[axis] >= end)
			break;
		if (*budget == 0U) {
			snap_offer_range(port, axis, start, end - length, large, pick);
			return;
		}
		(*budget)--;
		if (inner == large || (inner->axes & (1U << axis)) == 0U)
			continue;
		if (inner->near_at[axis] == start && inner->size[axis] >= large->size[axis])
			continue;
		if (other_at != NULL && !snap_visible(port, inner, 1 - axis, *other_at))
			continue;
		next = inner->stop[axis];
		if (next - point >= length) {
			free_to = inner->near_at[axis] - length;
			if (free_to < free_from)
				free_to = free_from;
			snap_offer_range(port, axis, free_from, free_to < end - length ? free_to : end - length, large, pick);
		}
		point = next;
		free_from = inner->near_at[axis] + inner->size[axis];
	}

	/* The last stretch, up to the area's end. */
	if (end - point >= length) {
		free_to = end - length;
		if (free_from > free_to)
			free_from = free_to;
		snap_offer_range(port, axis, free_from, free_to, large, pick);
	}
}

/* Offers a stretch of places in scroll positions, rounded and inside what can be scrolled; an empty one is none. */
static void
snap_offer_range(
	const struct snap_port *port,
	int axis,
	double low,
	double high,
	const struct snap_area *area,
	struct snap_pick *pick)
{
	if (low > high)
		return;
	low = snap_clamp(round(low), port->low[axis], port->high[axis]);
	high = snap_clamp(round(high), port->low[axis], port->high[axis]);
	snap_offer(pick, low, high, area);
}

/* Looks at the places low..high of an area: the nearest of them to the wanted one, ahead and at all. */
static void
snap_offer(
	struct snap_pick *pick,
	double low,
	double high,
	const struct snap_area *area)
{
	double at;
	double ahead;

	at = snap_clamp(pick->wanted, low, high);
	snap_keep(&pick->any, pick->wanted, at, area);

	/* Past where the scroll began, and not past what may not be passed. */
	ahead = (at - pick->from) * (double)pick->direction;
	if (ahead <= 1.0)
		return;
	if (pick->limited && ahead > (pick->limit - pick->from) * (double)pick->direction)
		return;
	snap_keep(&pick->ahead, pick->wanted, at, area);

	/* And no farther than the scroll asked for. */
	if ((pick->wanted - at) * (double)pick->direction >= -0.5)
		snap_keep(&pick->within, pick->wanted, at, area);
}

/* Keeps a position when it is the nearest so far (of two as near, the smaller). */
static void
snap_keep(
	struct snap_best *best,
	double wanted,
	double at,
	const struct snap_area *area)
{
	double distance;

	distance = fabs(at - wanted);
	if (best->found && (distance > best->distance || (distance == best->distance && at >= best->position)))
		return;
	best->found = 1;
	best->distance = distance;
	best->position = at;
	best->area = area;
}

/* Finds the first area past where the scroll began whose position may not be passed, or NULL. */
static const struct snap_area *
snap_limit(
	const struct snap_port *port,
	const struct snap_areas *areas,
	int axis,
	double from,
	int direction,
	const double *other_at)
{
	const struct snap_area *area;
	const struct snap_area *found;
	double ahead;
	double nearest;
	size_t index;

	found = NULL;
	nearest = 0.0;
	for (index = 0; index < areas->count; index++) {
		area = &areas->items[index];
		if ((area->axes & (1U << axis)) == 0U || !area->always)
			continue;
		if (other_at != NULL && !snap_visible(port, area, 1 - axis, *other_at))
			continue;
		ahead = (area->stop[axis] - from) * (double)direction;
		if (ahead <= 1.0)
			continue;
		if (found != NULL && ahead >= nearest)
			continue;
		nearest = ahead;
		found = area;
	}

	/* Succeeded: the area, or none. */
	return found;
}
