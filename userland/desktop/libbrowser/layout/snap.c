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

#include <math.h>
#include <string.h>

/*
 * A snapping container as a search measures it, kept on the stack of one search: the scrollport (the padding box less
 * scroll-padding) and the range its scroll runs over, on the axes that snap (index 0 is across, 1 down).
 */
struct snap_port {
	const struct layout_box *container;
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
 * The snap positions one box gives on one axis, kept on the stack while a search looks at it: a box larger than the
 * scrollport has a whole range of them (low..high), others one (low == high); stop is the aligned position, which a box
 * with scroll-snap-stop always may not be passed at.
 */
struct snap_area {
	double low;
	double high;
	double stop;
	int always;
	const struct layout_box *box;
};

static int snap_port_measure(const struct layout_box *container, struct snap_port *port);
static double snap_padding(const struct css_length *padding, double basis);
static const struct layout_box *snap_next(const struct layout_box *container, const struct layout_box *box);
static int snap_container_of(const struct layout_box *box);
static int snap_candidate(const struct snap_port *port, const struct layout_box *box);
static int snap_area_measure(const struct snap_port *port, const struct layout_box *box, int axis, struct snap_area *area);
static double snap_clamp(double value, double low, double high);
static int snap_choose(const struct snap_port *port, int axis, double wanted, double from, int way, double *position, const struct layout_box **chosen);
static int snap_limit(const struct snap_port *port, int axis, double from, int direction, double *limit);

/*
 * Finds where a scroll of a container that snaps comes to rest.  Returns whether an axis snapped; the answer's x and
 * y are the query's on an axis that did not.
 */
int
layout_snap_find(
	const struct layout_box *container,
	const struct layout_snap_query *query,
	struct layout_snap_answer *answer)
{
	struct snap_port port;
	const struct layout_box *chosen;
	double wanted;
	double from;
	double position;
	double reach;
	int measured;
	int found;
	int axis;
	int way;

	/* Nothing snaps yet. */
	memset(answer, 0, sizeof(*answer));
	answer->x = query->x;
	answer->y = query->y;

	/* A container that does not snap. */
	measured = snap_port_measure(container, &port);
	if (!measured)
		return 0;

	/* Each axis by itself. */
	for (axis = 0; axis < 2; axis++) {
		if ((query->axes & port.axes & (1U << axis)) == 0U)
			continue;
		wanted = query->x;
		from = query->from_x;
		if (axis == 1) {
			wanted = query->y;
			from = query->from_y;
		}

		/* A proximity container looks for the nearest position, whatever way the scroll was made. */
		way = query->way;
		if (!port.mandatory)
			way = LAYOUT_SNAP_END;
		found = snap_choose(&port, axis, wanted, from, way, &position, &chosen);
		if (!found)
			continue;

		/* A proximity container leaves a place more than a third of the port from any position. */
		reach = (port.end[axis] - port.start[axis]) / 3.0;
		if (!port.mandatory && fabs(position - wanted) > reach)
			continue;

		/* The axis snapped. */
		if (axis == 0) {
			answer->x = position;
			answer->area_x = chosen;
		} else {
			answer->y = position;
			answer->area_y = chosen;
		}
		answer->axes |= 1U << axis;
	}

	/* Succeeded: whether an axis snapped. */
	return answer->axes != 0U;
}

/*
 * Narrows a range of scroll to the first position before and after a place that a scroll may not pass
 * (scroll-snap-stop: always); a side without such a position keeps what the caller put there.
 */
void
layout_snap_stops(
	const struct layout_box *container,
	double x,
	double y,
	double *low_x,
	double *high_x,
	double *low_y,
	double *high_y)
{
	struct snap_port port;
	struct snap_area area;
	const struct layout_box *box;
	double at;
	double *low;
	double *high;
	int measured;
	int has;
	int axis;

	/* A container that does not snap has no stops. */
	measured = snap_port_measure(container, &port);
	if (!measured)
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
		for (box = snap_next(container, container); box != NULL; box = snap_next(container, box)) {
			has = snap_area_measure(&port, box, axis, &area);
			if (!has || !area.always)
				continue;
			if (area.stop < at - 1.0 && area.stop > *low)
				*low = area.stop;
			if (area.stop > at + 1.0 && area.stop < *high)
				*high = area.stop;
		}
	}
}

/* Measures a container for a search; returns 0 when it does not snap. */
static int
snap_port_measure(
	const struct layout_box *container,
	struct snap_port *port)
{
	const struct css_style *style;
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
	int axis;
	int side;

	/* Only an element with a scroll-snap-type. */
	style = container->style;
	type = style->scroll_snap_type;
	if (type == CSS_SNAP_NONE || container->node == NULL || container->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)container->node;
	memset(port, 0, sizeof(*port));
	port->container = container;
	port->mandatory = (type & CSS_SNAP_MANDATORY) != 0;

	/* The physical axes, the block one being across in a vertical writing mode. */
	vertical = style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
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
	layout_scroll_flows(style, &port->flip[0], &port->flip[1]);

	/* How far the tree is scrolled, and the padding box. */
	zoom = style->zoom_base > 0.0f ? (double)style->zoom_base : 1.0;
	port->current[0] = element->scroll_x * zoom;
	port->current[1] = element->scroll_y * zoom;
	left = (double)layout_to_px(container->x + container->border[CSS_LEFT]);
	top = (double)layout_to_px(container->y + container->border[CSS_TOP]);
	width = (double)layout_to_px(container->padding[CSS_LEFT] + container->width + container->padding[CSS_RIGHT]);
	height = (double)layout_to_px(container->padding[CSS_TOP] + container->height + container->padding[CSS_BOTTOM]);

	/* The range: what is scrolled over past the padding box, toward the end or back toward the start. */
	layout_scroll_measure(container, layout_from_px((float)port->current[0]), layout_from_px((float)port->current[1]), &extent);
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

	/* The scrollport: a percentage of scroll-padding is of the padding box's size. */
	for (side = 0; side < 4; side++) {
		axis = side == CSS_TOP || side == CSS_BOTTOM;
		padding[side] = snap_padding(&style->scroll_padding[side], axis ? height : width);
	}
	port->start[0] = left + padding[CSS_LEFT];
	port->end[0] = left + width - padding[CSS_RIGHT];
	port->start[1] = top + padding[CSS_TOP];
	port->end[1] = top + height - padding[CSS_BOTTOM];

	/* Succeeded: the container snaps. */
	return 1;
}

/* Resolves one side of scroll-padding against the size it is a percentage of (auto is 0). */
static double
snap_padding(
	const struct css_length *padding,
	double basis)
{
	double pixels;

	/* auto is nothing. */
	if (padding->unit == CSS_UNIT_AUTO)
		return 0.0;
	pixels = (double)css_length_at(padding, (float)basis);

	/* Succeeded: the pixels. */
	return pixels;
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
		if (up->out_of_flow)
			up = layout_containing_box(up);
		else
			up = layout_above(up);
		if (up == NULL)
			return 0;
		if (up == port->container)
			return 1;
		scrolls = snap_container_of(up);
		if (scrolls)
			return 0;
	}
}

/* Finds the positions a box gives on an axis; returns 0 when it gives none. */
static int
snap_area_measure(
	const struct snap_port *port,
	const struct layout_box *box,
	int axis,
	struct snap_area *area)
{
	const struct layout_box *up;
	struct layout_paint_map map;
	layout_unit bounds[4];
	double lo;
	double hi;
	double size;
	double near_at;
	double far_at;
	double position;
	unsigned align;
	int candidate;
	int mapped;
	int far_side;

	/* The alignment this axis takes: the block keyword's on the block axis. */
	if ((port->axes & (1U << axis)) == 0U)
		return 0;
	candidate = snap_candidate(port, box);
	if (!candidate)
		return 0;
	align = box->style->scroll_snap_align[axis == port->block_axis ? 0 : 1];
	if (align == CSS_SNAP_ALIGN_NONE)
		return 0;

	/* The border box, where the transforms of the box and of the ones around it in the container put it. */
	bounds[0] = box->x;
	bounds[1] = box->y;
	bounds[2] = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	bounds[3] = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	for (up = box; up != NULL && up != port->container; up = layout_above(up)) {
		mapped = layout_paint_map(up, &map);
		if (mapped)
			layout_map_bounds(&map, bounds);
	}

	/* The snap area: that rectangle with scroll-margin. */
	lo = (double)layout_to_px(bounds[axis]);
	hi = (double)layout_to_px(bounds[axis + 2]);
	if (axis == 0) {
		lo -= (double)box->style->scroll_margin[CSS_LEFT];
		hi += (double)box->style->scroll_margin[CSS_RIGHT];
	} else {
		lo -= (double)box->style->scroll_margin[CSS_TOP];
		hi += (double)box->style->scroll_margin[CSS_BOTTOM];
	}
	near_at = port->current[axis] + (lo - port->start[axis]);
	far_at = port->current[axis] + (hi - port->end[axis]);

	/* Where the alignment puts the scroll: end of a flipped axis is its near side. */
	if (align == CSS_SNAP_ALIGN_CENTER) {
		position = port->current[axis] + ((lo + hi) / 2.0 - (port->start[axis] + port->end[axis]) / 2.0);
	} else {
		far_side = (align == CSS_SNAP_ALIGN_END) != port->flip[axis];
		position = near_at;
		if (far_side)
			position = far_at;
	}

	/* A box larger than the port is in view over a whole range of places. */
	size = hi - lo;
	area->low = position;
	area->high = position;
	if (size > port->end[axis] - port->start[axis]) {
		area->low = near_at < far_at ? near_at : far_at;
		area->high = near_at < far_at ? far_at : near_at;
	}

	/* The places are whole pixels inside what can be scrolled. */
	area->low = snap_clamp(round(area->low), port->low[axis], port->high[axis]);
	area->high = snap_clamp(round(area->high), port->low[axis], port->high[axis]);
	area->stop = snap_clamp(round(position), port->low[axis], port->high[axis]);
	area->always = box->style->scroll_snap_stop == CSS_SNAP_STOP_ALWAYS;
	area->box = box;

	/* Succeeded: the box gives positions. */
	return 1;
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

/*
 * Picks the position of one axis: the wanted place itself inside the range of a box larger than the port; else the
 * nearest position, or with LAYOUT_SNAP_AHEAD the nearest one past where the scroll began (and not past the first
 * that may not be passed), falling back to the nearest.  Returns 0 when no box gives a position.
 */
static int
snap_choose(
	const struct snap_port *port,
	int axis,
	double wanted,
	double from,
	int way,
	double *position,
	const struct layout_box **chosen)
{
	struct snap_area area;
	const struct layout_box *box;
	const struct layout_box *container;
	double at;
	double distance;
	double ahead;
	double best_distance;
	double limit;
	int direction;
	int limited;
	int pass;
	int found;
	int has;

	/* A box larger than the port that covers it at the wanted place takes it as it is. */
	container = port->container;
	for (box = snap_next(container, container); box != NULL; box = snap_next(container, box)) {
		has = snap_area_measure(port, box, axis, &area);
		if (!has || area.low >= area.high || wanted < area.low || wanted > area.high)
			continue;
		*position = wanted;
		*chosen = area.box;
		return 1;
	}

	/* The way the scroll went (none: the nearest). */
	direction = 0;
	if (wanted > from)
		direction = 1;
	else if (wanted < from)
		direction = -1;
	if (direction == 0)
		way = LAYOUT_SNAP_END;
	limited = 0;
	limit = 0.0;
	if (way == LAYOUT_SNAP_AHEAD)
		limited = snap_limit(port, axis, from, direction, &limit);

	/* A first pass over the positions ahead, then one over all when none is. */
	found = 0;
	best_distance = 0.0;
	for (pass = way == LAYOUT_SNAP_AHEAD ? 0 : 1; pass < 2 && !found; pass++) {
		for (box = snap_next(container, container); box != NULL; box = snap_next(container, box)) {
			has = snap_area_measure(port, box, axis, &area);
			if (!has)
				continue;
			at = snap_clamp(wanted, area.low, area.high);
			if (pass == 0) {
				ahead = (at - from) * (double)direction;
				if (ahead <= 1.0)
					continue;
				if (limited && ahead > (limit - from) * (double)direction)
					continue;
			}

			/* The nearest so far; of two as near, the smaller. */
			distance = fabs(at - wanted);
			if (found && (distance > best_distance || (distance == best_distance && at >= *position)))
				continue;
			best_distance = distance;
			*position = at;
			*chosen = area.box;
			found = 1;
		}
	}

	/* Succeeded: whether there is a position. */
	return found;
}

/* Finds the first position past where the scroll began that may not be passed; returns whether there is one. */
static int
snap_limit(
	const struct snap_port *port,
	int axis,
	double from,
	int direction,
	double *limit)
{
	struct snap_area area;
	const struct layout_box *box;
	const struct layout_box *container;
	double ahead;
	double nearest;
	int found;
	int has;

	/* The closest always position ahead. */
	found = 0;
	nearest = 0.0;
	container = port->container;
	for (box = snap_next(container, container); box != NULL; box = snap_next(container, box)) {
		has = snap_area_measure(port, box, axis, &area);
		if (!has || !area.always)
			continue;
		ahead = (area.stop - from) * (double)direction;
		if (ahead <= 1.0)
			continue;
		if (found && ahead >= nearest)
			continue;
		nearest = ahead;
		*limit = area.stop;
		found = 1;
	}

	/* Succeeded: whether there is one. */
	return found;
}
