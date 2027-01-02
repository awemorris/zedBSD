/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scroll of the elements that scroll their content (overflow other than
 * visible and clip): after the page is laid out and its boxes out of the
 * flow are placed, the content of each container moves against the container
 * by the distance it is scrolled.  The container's own box, its border and
 * its clip stay.  Lines the container holds itself (its inline content) are
 * placed from its content box, so they are moved on their own.  A box out of
 * the flow moves with the container when its containing block is the container
 * or inside it; one placed against something outside does not.  A box that is
 * placed by an anchor follows the scroll of the scroll containers the anchor
 * is in, except the ones its containing block is in too.  A container cannot stay scrolled past the end
 * of what it scrolls over (its box grew, or its content shrank): the distance
 * is held within that as the content is moved, and the tree records the
 * element's place for the page to write back.
 * https://drafts.csswg.org/css-anchor-position-1/#scroll
 * https://drafts.csswg.org/cssom-view-1/#scrolling
 */

#include "layout/layout.h"

#include "base/stats.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most nested boxes searched: as deep as the layout's other walks go. */
#define SCROLL_DEPTH	LAYOUT_DEPTH_MAX

/*
 * One measure of what a box scrolls over (layout_scroll_measure): the box
 * measured, how far its content is already moved by the scroll, the start
 * sides nothing is scrolled before, and what has been found so far (limit and
 * reach are indexed by CSS_*).  loose tells that the part being walked holds
 * something that may cover something else with no layout of it, so what it
 * covers is not kept; walked counts the boxes walked into.  It lives on the
 * measure's stack.
 */
struct scroll_measure {
	const struct layout_box *first;
	layout_unit moved_x;
	layout_unit moved_y;
	layout_unit limit[4];
	layout_unit reach[4];
	int loose;
	int walked;
};

static layout_unit scroll_clamp_unit(int64_t value);
static int scroll_moves(const struct layout_box *box, int mapped);
static void scroll_keep(struct layout_box *box, layout_unit width, layout_unit height, const layout_unit *inner);
static void scroll_lines_overflow(const struct layout_box *box, int unmoved, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_widen(layout_unit x0, layout_unit y0, layout_unit x1, layout_unit y1, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_cover(struct scroll_measure *measure, const struct layout_box *child, int depth);
static void scroll_child(const struct layout_box *child, struct scroll_measure *measure, const struct layout_box *within, int lines, int depth, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_inflow(const struct layout_box *box, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static int scroll_placed_measured(const struct layout_box *box, const struct layout_box *first);
static int scroll_placed_inside(const struct layout_box *box, const struct layout_box *root);
static void scroll_placed(const struct layout_box *box, struct scroll_measure *measure, const struct layout_box *within, int depth, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_escapes(const struct layout_box *apart, const struct layout_box *at, struct scroll_measure *measure, const struct layout_box *within, int depth, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_overflow(const struct layout_box *box, struct scroll_measure *measure, const struct layout_box *within, int depth, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_overflow_below(const struct layout_box *box, struct scroll_measure *measure, const struct layout_box *within, int depth, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static int scroll_collect(const struct layout_tree *tree, const struct layout_box *box, struct wb_vector *containers, int depth);
static void scroll_shift(struct layout_box *box, const struct layout_box *root, layout_unit dx, layout_unit dy, int self, int depth);
static int scroll_inside(const struct layout_box *box, const struct layout_box *ancestor);
static int scroll_clamp(struct layout_tree *tree, const struct layout_box *box, size_t room, double *x, double *y);
static layout_unit scroll_within(layout_unit at, layout_unit range, int flip);
static int scroll_beyond(layout_unit at, layout_unit held, layout_unit range);
static void scroll_lines(struct layout_box *box, layout_unit dx, layout_unit dy);

/*
 * Moves the content of the scroll containers, and the boxes that follow an
 * anchor's scroll, of a laid out tree.
 */
int
layout_scroll_apply(
	struct layout_tree *tree)
{
	struct wb_vector containers;
	const struct layout_box *box;
	struct dom_document *document;
	struct dom_scroll_anchor *notes;
	layout_unit view[4];
	double x;
	double y;
	layout_unit dx;
	layout_unit dy;
	size_t count;
	size_t index;
	int error;

	/* Nothing is recorded yet. */
	tree->scroll_clamps = NULL;
	tree->scroll_clamp_count = 0;

	/* The containers that are scrolled. */
	if (tree->root == NULL)
		return 0;
	wb_vector_init(&containers, sizeof(const struct layout_box *));
	error = scroll_collect(tree, tree->root, &containers, 0);
	document = (struct dom_document *)tree->document;
	if (error != 0 || (containers.count == 0 && document->scroll_anchor_count == 0)) {
		wb_vector_release(&containers);
		return error;
	}

	/*
	 * The new notes of what holds each in place (none for a tree of its own
	 * purpose); the viewport's stays.  Without memory for them nothing is
	 * noted: the layout is made all the same.
	 */
	notes = NULL;
	count = 0;
	if (tree->transition == NULL && !tree->unskip) {
		notes = calloc(containers.count + 1, sizeof(*notes));
		for (index = 0; notes != NULL && index < document->scroll_anchor_count; index++) {
			if (document->scroll_anchors[index].scroller == &document->node)
				notes[count++] = document->scroll_anchors[index];
		}
	}

	/* The content of each container. */
	for (index = 0; index < containers.count; index++) {
		box = *(const struct layout_box **)wb_vector_at(&containers, index);
		layout_scroll_offset(box, &x, &y);

		/* A scroll past the end of what the container scrolls over is held at the end. */
		error = scroll_clamp(tree, box, containers.count, &x, &y);
		if (error != 0) {
			free(notes);
			wb_vector_release(&containers);
			return error;
		}
		dx = -layout_place_from_px((float)x);
		dy = -layout_place_from_px((float)y);
		((struct layout_box *)box)->scrolled_y = -dy;
		scroll_shift((struct layout_box *)box, box, dx, dy, 0, 0);

		/*
		 * The container's own lines are placed from its content box,
		 * which stays: they move by themselves.
		 */
		scroll_lines((struct layout_box *)box, dx, dy);

		/* What now holds its place in the container. */
		if (notes != NULL && y != 0.0) {
			view[0] = box->x + box->border[CSS_LEFT];
			view[1] = box->y + box->border[CSS_TOP];
			view[2] = view[0] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT];
			view[3] = view[1] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];
			layout_anchor_note(notes, &count, box->node, box, view, box->y + dy);
		}
	}

	/* The document keeps the new notes. */
	if (notes != NULL) {
		free(document->scroll_anchors);
		document->scroll_anchors = notes;
		document->scroll_anchor_count = count;
	}
	wb_vector_release(&containers);
	return 0;
}

/*
 * Finds what a block scrolls over, as Chromium does: its padding box; what
 * the boxes and lines inside it cover, with no padding or margin; and, for a
 * box that scrolls, the places its own lines and children take in its flow,
 * with their margins and its padding around them.  A box out of the flow counts
 * as a child of its containing block: what is between them does not clip it,
 * and one a scroller contains is cut at the start sides on its own (one the
 * document's root contains is cut together with the root's box).
 * Overflow before the start of a block container cannot be scrolled to, a flex
 * or grid container's can.  moved_x and moved_y are how far the content is
 * already moved by the scroll (positive: left and up), so that the place
 * before the scroll is what is measured.
 * https://drafts.csswg.org/css-overflow-3/#scrollable
 */
void
layout_scroll_measure(
	const struct layout_box *first,
	layout_unit moved_x,
	layout_unit moved_y,
	struct layout_scroll_extent *extent)
{
	layout_unit pad_left;
	layout_unit pad_top;
	layout_unit pad_right;
	layout_unit pad_bottom;
	layout_unit left;
	layout_unit top;
	layout_unit right;
	layout_unit bottom;
	layout_unit flow_left;
	layout_unit flow_top;
	layout_unit flow_right;
	layout_unit flow_bottom;
	struct scroll_measure measure;
	const struct layout_box *child;
	int measured;
	int scrolls;
	int flex;
	int rtl;
	int wrap_reverse;
	int reversed_x;
	int reversed_y;

	/* The padding box. */
	pad_left = scroll_clamp_unit((int64_t)first->x + first->border[CSS_LEFT]);
	pad_top = scroll_clamp_unit((int64_t)first->y + first->border[CSS_TOP]);
	pad_right = scroll_clamp_unit((int64_t)pad_left + first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT]);
	pad_bottom = scroll_clamp_unit((int64_t)pad_top + first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM]);

	/* No side cuts anything until the flow's start is known. */
	measure.first = first;
	measure.moved_x = moved_x;
	measure.moved_y = moved_y;
	measure.limit[CSS_LEFT] = INT32_MIN;
	measure.limit[CSS_TOP] = INT32_MIN;
	measure.limit[CSS_RIGHT] = INT32_MAX;
	measure.limit[CSS_BOTTOM] = INT32_MAX;

	/* Nothing walked yet. */
	measure.loose = 0;
	measure.walked = 0;

	/*
	 * A container scrolls only toward its end sides: a block's or a grid's
	 * follow its writing mode and direction, a horizontal flex container's
	 * its main and cross axes (reversed ones scroll toward their starts
	 * instead); a vertical flex container's overflow all counts.
	 */
	flex = first->style->display == CSS_DISPLAY_FLEX || first->style->display == CSS_DISPLAY_INLINE_FLEX;
	extent->flip_x = 0;
	extent->flip_y = 0;
	if (!flex) {
		/* The inline axis runs backward for rtl (and for sideways-lr, which is vertical-lr with its lines flowing upward). */
		layout_scroll_flows(first->style, &extent->flip_x, &extent->flip_y);
		if (extent->flip_x)
			measure.limit[CSS_RIGHT] = pad_right;
		else
			measure.limit[CSS_LEFT] = pad_left;
		if (extent->flip_y)
			measure.limit[CSS_BOTTOM] = pad_bottom;
		else
			measure.limit[CSS_TOP] = pad_top;
	} else if (flex && first->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		rtl = first->style->direction == CSS_DIRECTION_RTL;
		wrap_reverse = first->style->flex_wrap == CSS_FLEX_WRAP_REVERSE;
		if (first->style->flex_direction == CSS_FLEX_ROW || first->style->flex_direction == CSS_FLEX_ROW_REVERSE) {
			reversed_x = rtl != (first->style->flex_direction == CSS_FLEX_ROW_REVERSE);
			reversed_y = wrap_reverse;
		} else {
			reversed_x = rtl != wrap_reverse;
			reversed_y = first->style->flex_direction == CSS_FLEX_COLUMN_REVERSE;
		}
		extent->flip_x = reversed_x;
		extent->flip_y = reversed_y;
		if (reversed_x)
			measure.limit[CSS_RIGHT] = pad_right;
		else
			measure.limit[CSS_LEFT] = pad_left;
		if (reversed_y)
			measure.limit[CSS_BOTTOM] = pad_bottom;
		else
			measure.limit[CSS_TOP] = pad_top;
	}

	/* The padding box is always scrolled over. */
	measure.reach[CSS_LEFT] = pad_left;
	measure.reach[CSS_TOP] = pad_top;
	measure.reach[CSS_RIGHT] = pad_right;
	measure.reach[CSS_BOTTOM] = pad_bottom;

	/* What the box's own lines cover, and then each child with what is inside it, each cut at the start sides. */
	scroll_cover(&measure, NULL, 0);
	for (child = first->first_child; child != NULL; child = child->next) {
		/* A box out of the flow counts when the measured box is its containing block. */
		if (child->out_of_flow) {
			measured = scroll_placed_measured(child, first);
			if (!measured)
				continue;
		}
		scroll_cover(&measure, child, 0);
	}

	/* What they reach, for the places of the flow to widen. */
	left = measure.reach[CSS_LEFT];
	top = measure.reach[CSS_TOP];
	right = measure.reach[CSS_RIGHT];
	bottom = measure.reach[CSS_BOTTOM];

	/* A box that scrolls has the places of its flow too (one that only clips is none, nor the root or a body the viewport scrolls). */
	scrolls = 0;
	if ((first->style->overflow_x != CSS_OVERFLOW_VISIBLE && first->style->overflow_x != CSS_OVERFLOW_CLIP) ||
	    (first->style->overflow_y != CSS_OVERFLOW_VISIBLE && first->style->overflow_y != CSS_OVERFLOW_CLIP))
		scrolls = layout_clips(first);
	flow_left = INT32_MAX;
	flow_top = INT32_MAX;
	flow_right = INT32_MIN;
	flow_bottom = INT32_MIN;
	if (scrolls && first->grid_flow_known) {
		/* A grid's tracks, whatever of them its items fill, where the scroll has moved them. */
		flow_left = scroll_clamp_unit((int64_t)pad_left + first->padding[CSS_LEFT] + first->grid_flow[CSS_LEFT] - moved_x);
		flow_top = scroll_clamp_unit((int64_t)pad_top + first->padding[CSS_TOP] + first->grid_flow[CSS_TOP] - moved_y);
		flow_right = scroll_clamp_unit((int64_t)pad_left + first->padding[CSS_LEFT] + first->grid_flow[CSS_RIGHT] - moved_x);
		flow_bottom = scroll_clamp_unit((int64_t)pad_top + first->padding[CSS_TOP] + first->grid_flow[CSS_BOTTOM] - moved_y);
	} else if (scrolls) {
		scroll_inflow(first, &flow_left, &flow_top, &flow_right, &flow_bottom);
	}

	/* The flow's places, moved back by the scroll, with the padding around them. */
	if (flow_left <= flow_right && flow_top <= flow_bottom) {
		scroll_widen(scroll_clamp_unit((int64_t)flow_left + moved_x - first->padding[CSS_LEFT]),
		    scroll_clamp_unit((int64_t)flow_top + moved_y - first->padding[CSS_TOP]),
		    scroll_clamp_unit((int64_t)flow_right + moved_x + first->padding[CSS_RIGHT]),
		    scroll_clamp_unit((int64_t)flow_bottom + moved_y + first->padding[CSS_BOTTOM]),
		    &left, &top, &right, &bottom);
	}

	/* Nothing before the start sides is scrolled over. */
	if (measure.limit[CSS_LEFT] != INT32_MIN)
		left = pad_left;
	if (measure.limit[CSS_TOP] != INT32_MIN)
		top = pad_top;
	if (measure.limit[CSS_RIGHT] != INT32_MAX)
		right = pad_right;
	if (measure.limit[CSS_BOTTOM] != INT32_MAX)
		bottom = pad_bottom;

	/* The boxes the measure walked into, for the counters. */
	if (measure.walked != 0)
		wb_stats_add(WB_STAT_LAYOUT_SCROLL_COVER_COUNT, measure.walked);

	/* The size of what is scrolled over. */
	extent->width = scroll_clamp_unit((int64_t)right - left);
	extent->height = scroll_clamp_unit((int64_t)bottom - top);
}

/* What a box and what is inside it cover where they stand, as what a container scrolls over counts it. */
void
layout_scroll_cover(
	const struct layout_box *box,
	layout_unit bounds[4])
{
	struct scroll_measure measure;

	/* No side cuts it, and nothing moved it. */
	memset(&measure, 0, sizeof(measure));
	measure.first = box;
	bounds[0] = INT32_MAX;
	bounds[1] = INT32_MAX;
	bounds[2] = INT32_MIN;
	bounds[3] = INT32_MIN;
	scroll_child(box, &measure, NULL, 0, 0, &bounds[0], &bounds[1], &bounds[2], &bounds[3]);
}

/* Widens a rectangle by the places a box's own lines and children take in its flow, where the scroll has moved them. */
void
layout_scroll_flow(
	const struct layout_box *box,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	scroll_inflow(box, left, top, right, bottom);
}

/*
 * Moves bounds (left, top, right and bottom) to the bounds of where a transform puts their corners.  A corner behind the
 * viewer is left out; when all are behind, their places at the nearest depth drawn are taken.
 */
void
layout_map_bounds(
	const struct layout_paint_map *map,
	layout_unit *bounds)
{
	float x[4];
	float y[4];
	int seen[4];
	float low_x;
	float low_y;
	float high_x;
	float high_y;
	int any;
	int counted;
	int index;

	/* Where the corners go, and whether any is before the viewer. */
	any = 0;
	for (index = 0; index < 4; index++) {
		seen[index] = layout_map_point(map, (float)bounds[(index & 1) != 0 ? 2 : 0], (float)bounds[(index & 2) != 0 ? 3 : 1],
		    &x[index], &y[index]);
		any |= seen[index];
	}

	/* The bounds of the corners that count, the first one starting them. */
	low_x = 0.0f;
	low_y = 0.0f;
	high_x = 0.0f;
	high_y = 0.0f;
	counted = 0;
	for (index = 0; index < 4; index++) {
		if (any && !seen[index])
			continue;
		if (counted == 0) {
			low_x = x[index];
			low_y = y[index];
			high_x = x[index];
			high_y = y[index];
			counted = 1;
			continue;
		}

		/* A further corner widens them. */
		low_x = x[index] < low_x ? x[index] : low_x;
		low_y = y[index] < low_y ? y[index] : low_y;
		high_x = x[index] > high_x ? x[index] : high_x;
		high_y = y[index] > high_y ? y[index] : high_y;
	}

	/* In layout units. */
	bounds[0] = (layout_unit)lroundf(low_x);
	bounds[1] = (layout_unit)lroundf(low_y);
	bounds[2] = (layout_unit)lroundf(high_x);
	bounds[3] = (layout_unit)lroundf(high_y);
}

/*
 * Tells which ends of the axes a style's scrolling starts at (flow runs from the right or the bottom): a horizontal rtl
 * block from the right, vertical-rl from the right, a vertical block's lines upward when rtl differs from sideways-lr.
 */
void
layout_scroll_flows(
	const struct css_style *style,
	int *flip_x,
	int *flip_y)
{
	int rtl;

	rtl = style->direction == CSS_DIRECTION_RTL;
	*flip_x = 0;
	*flip_y = 0;
	if (style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		*flip_x = rtl;
		return;
	}
	*flip_x = style->writing_mode == CSS_WRITING_VERTICAL_RL;
	*flip_y = rtl != (style->writing_sideways == 1);
}

/* Collects the scrolled containers in tree order. */
static int
scroll_collect(
	const struct layout_tree *tree,
	const struct layout_box *box,
	struct wb_vector *containers,
	int depth)
{
	const struct layout_box *child;
	double x;
	double y;
	int error;

	if (depth > SCROLL_DEPTH)
		return 0;
	if (layout_scroll_offset(box, &x, &y)) {
		error = wb_vector_push(containers, &box);
		if (error != 0)
			return error;
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		if (layout_reuse_frozen(tree, child))
			continue;
		error = scroll_collect(tree, child, containers, depth + 1);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Tells whether a box is an element that scrolls its content and is scrolled,
 * and by how much.
 */
int
layout_scroll_offset(
	const struct layout_box *box,
	double *x,
	double *y)
{
	const struct dom_element *element;
	int clips;

	/* Zeroes the output offsets before rejecting non-scrolling boxes. */
	*x = 0.0;
	*y = 0.0;

	/* Only a non-root element box can scroll its content. */
	if (box->parent == NULL || box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;

	/* Only block boxes apply an element scroll offset. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;

	/* Visible overflow on both axes does not scroll. */
	if (box->style->overflow_x == CSS_OVERFLOW_VISIBLE && box->style->overflow_y == CSS_OVERFLOW_VISIBLE)
		return 0;

	/* Unscrolled elements need no further clipping check. */
	element = (const struct dom_element *)box->node;
	if (element->scroll_x == 0.0 && element->scroll_y == 0.0)
		return 0;

	/* A box whose overflow propagates to the viewport (or a table that does not scroll) keeps no offset of its own. */
	clips = layout_clips(box);
	if (clips == 0)
		return 0;

	/* The element's scroll counts CSS pixels of its document; the layout counts the document's zoom times them. */
	*x = element->scroll_x * box->style->zoom_base;
	*y = element->scroll_y * box->style->zoom_base;

	/* Succeeded: reports that the box is scrolled. */
	return 1;
}

/*
 * Holds the distance a container is scrolled within what it scrolls over, and
 * records the element's place to be written back when it was past an end
 * (room: how many containers there are, the most that can be recorded).  The
 * distances x and y are in the layout's pixels.  Returns 0 or ENOMEM.
 */
static int
scroll_clamp(
	struct layout_tree *tree,
	const struct layout_box *box,
	size_t room,
	double *x,
	double *y)
{
	struct layout_scroll_extent extent;
	struct layout_scroll_clamp *clamp;
	struct dom_element *element;
	layout_unit range_x;
	layout_unit range_y;
	layout_unit at_x;
	layout_unit at_y;
	layout_unit held_x;
	layout_unit held_y;
	double zoom;
	double place_x;
	double place_y;
	const struct layout_box *ancestor;
	layout_unit moved;
	int columns;
	int marquee;
	int skipped;
	int beyond_x;
	int beyond_y;

	/*
	 * A control's box (a textarea scrolls the lines of its value, which are no
	 * boxes inside it) and a box cut in pieces are not measured by the boxes
	 * inside them.
	 */
	if (box->control != 0 || box->continuation != 0 || box->fragmented != 0)
		return 0;

	/* A marquee's content goes past both ends (page/marquee.c). */
	marquee = dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_MARQUEE);
	if (marquee)
		return 0;

	/* A box whose content is skipped has no boxes to measure, and keeps its place for when they are made again. */
	skipped = layout_box_skips(box) || box->unskipped != 0;
	if (skipped)
		return 0;

	/* The boxes in the columns of a multicol container are not measured where the columns put them. */
	for (ancestor = box->parent; ancestor != NULL; ancestor = ancestor->parent) {
		columns = layout_multicol_wanted(ancestor);
		if (columns)
			return 0;
	}

	/* A box of overflow clip scrolls over nothing: its place waits for the box to scroll again. */
	if (box->style->overflow_x == CSS_OVERFLOW_CLIP || box->style->overflow_y == CSS_OVERFLOW_CLIP)
		return 0;

	/* What the box scrolls over, before its content is moved, past its padding box. */
	layout_scroll_measure(box, 0, 0, &extent);
	range_x = extent.width - (box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT]);
	range_y = extent.height - (box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM]);

	/* A box as large as its content has no range. */
	if (range_x < 0)
		range_x = 0;
	if (range_y < 0)
		range_y = 0;

	/* What moved the content above the container's anchor moves the scroll by as much. */
	moved = 0;
	if (*y != 0.0 && tree->transition == NULL && !tree->unskip)
		moved = layout_anchor_moved(tree->document, box->node, box, box->y);
	*y += (double)layout_to_px(moved);

	/* The distance within the range from the scroll origin, compared in layout units. */
	at_x = layout_place_from_px((float)*x);
	at_y = layout_place_from_px((float)*y);
	held_x = scroll_within(at_x, range_x, extent.flip_x);
	held_y = scroll_within(at_y, range_y, extent.flip_y);
	if (held_x == at_x && held_y == at_y && moved == 0)
		return 0;

	/*
	 * A place past an end by less than the script's measure of the range
	 * and the layout's differ by is the end: the element keeps it, or it and
	 * the layout would write each other's end for ever, and the content moves
	 * no further than the layout's.
	 */
	beyond_x = scroll_beyond(at_x, held_x, range_x);
	beyond_y = scroll_beyond(at_y, held_y, range_y);
	if (!beyond_x && !beyond_y && moved == 0) {
		if (held_x != at_x)
			*x = (double)layout_to_px(held_x);
		if (held_y != at_y)
			*y = (double)layout_to_px(held_y);
		return 0;
	}

	/* The element's place in its document's pixels: the end it is past, on that axis alone. */
	element = (struct dom_element *)box->node;
	zoom = box->style->zoom_base > 0.0f ? (double)box->style->zoom_base : 1.0;
	place_x = element->scroll_x;
	place_y = *y / zoom;
	if (moved == 0)
		place_y = element->scroll_y;
	if (beyond_x)
		place_x = (double)layout_to_px(held_x) / zoom;
	if (beyond_y)
		place_y = (double)layout_to_px(held_y) / zoom;

	/* Recorded in the tree's arena for the page to write back to the element. */
	if (tree->scroll_clamps == NULL) {
		tree->scroll_clamps = wb_arena_alloc(&tree->arena, room * sizeof(*tree->scroll_clamps));
		if (tree->scroll_clamps == NULL)
			return ENOMEM;
	}
	clamp = &tree->scroll_clamps[tree->scroll_clamp_count];
	clamp->element = element;
	clamp->x = place_x;
	clamp->y = place_y;
	tree->scroll_clamp_count++;

	/* The content moves as the element's place will say (the distance a script's measure takes back is made the same way). */
	*x = place_x * box->style->zoom_base;
	*y = place_y * box->style->zoom_base;

	/* An axis the element keeps its place on still moves no further than the end. */
	if (!beyond_x && held_x != at_x)
		*x = (double)layout_to_px(held_x);
	if (!beyond_y && held_y != at_y)
		*y = (double)layout_to_px(held_y);

	/* Succeeded: the distance is held. */
	return 0;
}

/* Holds a distance scrolled from the scroll origin within a range that runs toward the end (flip: toward the start). */
static layout_unit
scroll_within(
	layout_unit at,
	layout_unit range,
	int flip)
{
	layout_unit low;
	layout_unit high;

	/* The range runs from the origin toward the far end, or back toward the start. */
	low = flip ? -range : 0;
	high = flip ? 0 : range;

	/* A distance past an end is that end. */
	if (at < low)
		return low;
	else if (at > high)
		return high;

	/* Succeeded: the distance is in the range. */
	return at;
}

/*
 * Tells whether a distance is past the end it is held at by more than the two measures of a range differ.  What is less
 * stays in the element, so it is no more than rounding: a box that grows a little in each frame of a transition until it
 * needs no scrolling would else keep its last part of a pixel.
 */
static int
scroll_beyond(
	layout_unit at,
	layout_unit held,
	layout_unit range)
{
	int64_t past;
	int64_t allowed;

	/* How far past the end the distance is, either way. */
	past = (int64_t)at - (int64_t)held;
	if (past < 0)
		past = -past;

	/* An eighth of a pixel, or the step of a float as large as the range when that is more. */
	allowed = range >> 22;
	if (allowed < LAYOUT_UNIT / 8)
		allowed = LAYOUT_UNIT / 8;

	/* Nothing scrolls without a range, which both measures agree on. */
	if (range == 0)
		allowed = 1;

	/* Succeeded: whether the distance is that far past. */
	return past >= allowed;
}

/* Tells whether a box is a box or inside it. */
static int
scroll_inside(
	const struct layout_box *box,
	const struct layout_box *ancestor)
{
	for (; box != NULL; box = box->parent) {
		if (box == ancestor)
			return 1;
	}
	return 0;
}

/*
 * Moves the boxes below a box (and the box too, when self is set): the ones in the flow, and the ones out of the flow
 * whose containing block is inside root.  An inline box has no place of its own, and a fixed box in the viewport stays.
 * Where a box's content box starts after the final pass moves too, as the content does: what moves the content of a
 * box later (a new transform of the box, reuse.c) moves it from there.
 */
static void
scroll_shift(
	struct layout_box *box,
	const struct layout_box *root,
	layout_unit dx,
	layout_unit dy,
	int self,
	int depth)
{
	struct layout_box *child;
	const struct layout_box *containing;

	if (depth > SCROLL_DEPTH)
		return;
	if (self && box->kind != LAYOUT_INLINE && box->kind != LAYOUT_TEXT) {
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
		if (child->out_of_flow) {
			containing = layout_containing_box(child);
			if (containing == NULL || !scroll_inside(containing, root))
				continue;
		}
		scroll_shift(child, root, dx, dy, 1, depth + 1);
	}
}

/*
 * Moves a scroll container's own lines (placed from its content box, which
 * the scroll does not move) by the scroll; their coordinates are logical,
 * so a vertical block's lines take the physical move across (y) and along
 * (left) as its painting maps them.
 */
static void
scroll_lines(
	struct layout_box *box,
	layout_unit dx,
	layout_unit dy)
{
	size_t index;

	for (index = 0; index < box->line_count; index++) {
		if (box->vertical_inline == 2) {
			/* sideways-lr: the line runs up from the content box's bottom. */
			box->lines[index].y += dx;
			box->lines[index].left -= dy;
		} else if (box->vertical_inline) {
			box->lines[index].y += dx;
			box->lines[index].left += dy;
		} else {
			box->lines[index].left += dx;
			box->lines[index].y += dy;
		}
	}
}

/*
 * Adds the extent of a block's lines to a rectangle: their fragments where their relative offsets moved them from, and,
 * unless unmoved, where they are too.
 */
static void
scroll_lines_overflow(
	const struct layout_box *box,
	int unmoved,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	layout_unit origin_x;
	layout_unit origin_y;
	layout_unit x0;
	layout_unit y0;
	layout_unit x1;
	layout_unit y1;
	layout_unit dx;
	layout_unit dy;
	size_t index;
	size_t item;

	origin_x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	origin_y = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
	for (index = 0; index < box->line_count; index++) {
		line = &box->lines[index];

		/* An empty line box (such as a preserved newline or <br>) still occupies its line height in the scrolling area. */
		if (unmoved && line->height > 0) {
			if (box->vertical_inline) {
				x0 = origin_x + line->y;
				y0 = origin_y + line->left;
				x1 = x0 + line->height;
				y1 = y0;
			} else {
				x0 = origin_x + line->left;
				y0 = origin_y + line->y;
				x1 = x0;
				y1 = y0 + line->height;
			}
			scroll_widen(x0, y0, x1, y1, left, top, right, bottom);
		}
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			if (fragment->width <= 0)
				continue;
			if (box->vertical_inline) {
				x0 = scroll_clamp_unit((int64_t)origin_x + line->y);
				y0 = scroll_clamp_unit((int64_t)origin_y + line->left + fragment->x);
				x1 = scroll_clamp_unit((int64_t)x0 + line->height);
				y1 = scroll_clamp_unit((int64_t)y0 + fragment->width);
			} else {
				x0 = scroll_clamp_unit((int64_t)origin_x + line->left + fragment->x);
				y0 = scroll_clamp_unit((int64_t)origin_y + line->y);
				x1 = scroll_clamp_unit((int64_t)x0 + fragment->width);
				y1 = scroll_clamp_unit((int64_t)y0 + line->height);
			}
			if (!unmoved)
				scroll_widen(x0, y0, x1, y1, left, top, right, bottom);

			/* The line keeps the room of a fragment moved along it. */
			layout_inline_offset(fragment->box, box, &dx, &dy);
			if (fragment->box->kind == LAYOUT_REPLACED && box->vertical_inline == 0)
				dx += fragment->box->transform_dx;
			if (box->vertical_inline)
				scroll_widen(x0, y0 - dx, x1, y1 - dx, left, top, right, bottom);
			else
				scroll_widen(x0 - dx, y0, x1 - dx, y1, left, top, right, bottom);
		}
	}
}

/*
 * Tells whether the measured box is the containing block of a box out of the
 * flow: one placed in the initial containing block counts so only for the
 * document's root (whose overflow the viewport scrolls), and one fixed to
 * the viewport never does.
 */
static int
scroll_placed_measured(
	const struct layout_box *box,
	const struct layout_box *first)
{
	const struct layout_box *containing;
	int fixed;

	/* The measured box as the containing block. */
	containing = layout_containing_box(box);
	if (containing == first)
		return 1;

	/* Another box, or a box that is not the root when the initial containing block is. */
	if (containing != NULL || first->parent != NULL)
		return 0;

	/* A box fixed to the viewport stays with the viewport. */
	fixed = layout_fixed_to_viewport(box);
	if (fixed)
		return 0;

	/* Succeeded: the root contains it. */
	return 1;
}

/* Tells whether a box out of the flow is placed in root or in a box inside it. */
static int
scroll_placed_inside(
	const struct layout_box *box,
	const struct layout_box *root)
{
	const struct layout_box *up;

	/* From its containing block up. */
	for (up = layout_containing_box(box); up != NULL; up = layout_above(up)) {
		if (up == root)
			return 1;
	}
	return 0;
}

/*
 * Adds a box out of the flow where it counts.  One the measured box contains
 * goes to the measure on its own.  Another goes to the rectangle when its
 * containing block is inside the measured box, or inside within (the nearest
 * box around that is gathered apart, NULL for none); one that neither holds is
 * left to the walk of what escapes within.
 */
static void
scroll_placed(
	const struct layout_box *box,
	struct scroll_measure *measure,
	const struct layout_box *within,
	int depth,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	const struct layout_box *holder;
	int measured;
	int inside;

	/* The measured box's own: inside a box gathered apart, that box's walk of what escapes it adds it. */
	measured = scroll_placed_measured(box, measure->first);
	if (measured) {
		if (within == NULL)
			scroll_cover(measure, box, depth);
		return;
	}

	/* One placed in a box inside what is being gathered. */
	holder = measure->first;
	if (within != NULL)
		holder = within;
	inside = scroll_placed_inside(box, holder);
	if (inside)
		scroll_child(box, measure, within, 0, depth, left, top, right, bottom);
}

/*
 * Adds the boxes out of the flow below a box gathered apart (at: where the walk
 * is) whose containing block is outside that box: its clip does not cut them
 * and they are no content of it.
 */
static void
scroll_escapes(
	const struct layout_box *apart,
	const struct layout_box *at,
	struct scroll_measure *measure,
	const struct layout_box *within,
	int depth,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	const struct layout_box *child;
	int inside;

	/* Stops at the depth the layout stops at (what is past it counts by the depth, so nothing around it is kept). */
	if (depth > 64) {
		measure->loose = 1;
		return;
	}

	/* Each box below: one that escapes is placed as a whole, the others may hold one (a fixed box in one placed inside). */
	for (child = at->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			measure->loose = 1;
			inside = scroll_placed_inside(child, apart);
			if (!inside) {
				scroll_placed(child, measure, within, depth, left, top, right, bottom);
				continue;
			}
		}

		/* One that stays inside is looked through. */
		scroll_escapes(apart, child, measure, within, depth + 1, left, top, right, bottom);
	}
}

/*
 * Adds what a box's lines and children cover to a rectangle: the border boxes
 * of its children in the flow, its floats, and the boxes out of the flow that
 * count there (scroll_placed), and of their descendants that do not clip,
 * finding those out of the flow inside inline boxes too.
 */
static void
scroll_overflow(
	const struct layout_box *box,
	struct scroll_measure *measure,
	const struct layout_box *within,
	int depth,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	const struct layout_box *child;
	int lines;

	/* Stops at the depth the layout stops at (what is past it counts by the depth, so nothing around it is kept). */
	if (depth > 64) {
		measure->loose = 1;
		return;
	}

	/* The lines of text reach as far as their fragments do, past the block when they do not wrap. */
	lines = box->children_inline || box->kind == LAYOUT_INLINE;
	if (box->children_inline)
		scroll_lines_overflow(box, 0, left, top, right, bottom);

	/* What each child and what is inside it reach. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow) {
			/* Where a box out of the flow counts depends on what is measured. */
			measure->loose = 1;
			scroll_placed(child, measure, within, depth, left, top, right, bottom);
		} else {
			scroll_child(child, measure, within, lines, depth, left, top, right, bottom);
		}
	}
}

/*
 * Adds what one child of a box and what is inside it cover, where they are:
 * a box of no width or height counts only when something inside it covers
 * some area, a transformed one is mapped as a whole, and a sticky one counts
 * where it is before its pin moved it.  A box that clips, and one of no width
 * or height, is gathered apart: what escapes it goes past it to the rectangle.
 * What a block covers is kept on it, unless something in it may change what it
 * covers with no layout of it, and stands for the walk while it holds.  lines
 * says that the child is among lines of text.
 */
static void
scroll_child(
	const struct layout_box *child,
	struct scroll_measure *measure,
	const struct layout_box *within,
	int lines,
	int depth,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	struct layout_paint_map map;
	layout_unit x0;
	layout_unit y0;
	layout_unit x1;
	layout_unit y1;
	layout_unit inner[4];
	const struct layout_box *holder;
	unsigned axes;
	int apart;
	int mapped;
	int moves;
	int block;
	int kept;
	int outer;

	/* Among lines the fragments count; an inline box may hold floats and boxes out of the flow. */
	/* The box's own map (a 3D context's chain leads past its parent, whose area is measured here). */
	mapped = layout_paint_map_own(child, &map);

	/* A box that may change what it covers with no layout keeps the boxes around it from keeping what they cover. */
	moves = scroll_moves(child, mapped);
	if (moves)
		measure->loose = 1;

	/* An inline box among lines has no area of its own: what is inside it counts. */
	if (lines && !child->out_of_flow && child->floating == CSS_FLOAT_NONE && !mapped && child->kind == LAYOUT_INLINE) {
		scroll_overflow(child, measure, within, depth + 1, left, top, right, bottom);
		return;
	}
	if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK && child->kind != LAYOUT_REPLACED)
		return;
	x0 = child->x;
	y0 = child->y;
	x1 = scroll_clamp_unit((int64_t)x0 + child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->width +
	    child->padding[CSS_RIGHT] + child->border[CSS_RIGHT]);
	y1 = scroll_clamp_unit((int64_t)y0 + child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height +
	    child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM]);

	/* Only a block keeps what it covers. */
	block = 0;
	if (child->kind == LAYOUT_BLOCK || child->kind == LAYOUT_ANONYMOUS_BLOCK)
		block = 1;

	/* What it covered when last walked stands while its border box is the size it was then. */
	kept = 0;
	if (block &&
	    child->cover_known &&
	    child->cover_width == x1 - x0 &&
	    child->cover_height == y1 - y0)
		kept = 1;

	/* Takes what was kept, or walks what is inside the box. */
	if (kept) {
		inner[0] = scroll_clamp_unit((int64_t)x0 + child->cover[0]);
		inner[1] = scroll_clamp_unit((int64_t)y0 + child->cover[1]);
		inner[2] = scroll_clamp_unit((int64_t)x0 + child->cover[2]);
		inner[3] = scroll_clamp_unit((int64_t)y0 + child->cover[3]);
	} else {
		/* What this walk finds inside it is told apart from what was found before. */
		outer = measure->loose;
		measure->loose = moves;
		measure->walked++;

		/* A box that clips, or of no area, is gathered apart (a box out of the flow inside it makes what is found loose: scroll_escapes). */
		axes = layout_clip_axes(child);
		apart = 0;
		if (axes != 0U)
			apart = 1;
		else if (x1 <= x0 || y1 <= y0)
			apart = 1;
		holder = within;
		if (apart)
			holder = child;

		/* Its own border box, when it has an area, and what is inside it. */
		inner[0] = INT32_MAX;
		inner[1] = INT32_MAX;
		inner[2] = INT32_MIN;
		inner[3] = INT32_MIN;
		if (x1 > x0 && y1 > y0)
			scroll_widen(x0, y0, x1, y1, &inner[0], &inner[1], &inner[2], &inner[3]);
		scroll_overflow_below(child, measure, holder, depth + 1, &inner[0], &inner[1], &inner[2], &inner[3]);

		/* What escapes it is no content of it (nor cut, mapped or moved as it is). */
		if (apart)
			scroll_escapes(child, child, measure, within, depth, left, top, right, bottom);

		/* A box with no area of its own or inside it counts for nothing. */
		if (inner[0] >= inner[2] || inner[1] >= inner[3]) {
			measure->loose |= outer;
			return;
		}

		/* A box of no area holding something is as long as it says (the height a list of placed rows gives a box of no width). */
		scroll_widen(x0, y0, x1, y1, &inner[0], &inner[1], &inner[2], &inner[3]);

		/* Kept for the next walk, when nothing in it moves apart from a layout. */
		if (block && !measure->loose)
			scroll_keep((struct layout_box *)child, x1 - x0, y1 - y0, inner);
		measure->loose |= outer;
	}

	/* A transformed child: what it covers, mapped as a whole. */
	if (mapped)
		layout_map_bounds(&map, inner);

	/* A sticky one is measured before its pin moved it and what is inside it. */
	scroll_widen(inner[0] - child->sticky_dx, inner[1] - child->sticky_dy, inner[2] - child->sticky_dx, inner[3] - child->sticky_dy,
	    left, top, right, bottom);
}

/*
 * Adds to the measure what the measured box's own lines (child NULL) or one
 * of the boxes it holds with what is inside it cover, moved back by the scroll
 * and cut at the start sides; what the cut leaves nothing of counts on neither
 * axis.
 */
static void
scroll_cover(
	struct scroll_measure *measure,
	const struct layout_box *child,
	int depth)
{
	const struct layout_box *first;
	const struct layout_box *containing;
	layout_unit x0;
	layout_unit y0;
	layout_unit x1;
	layout_unit y1;
	int lines;
	int rooted;

	/* What it covers. */
	first = measure->first;
	lines = first->children_inline || first->kind == LAYOUT_INLINE;
	x0 = INT32_MAX;
	y0 = INT32_MAX;
	x1 = INT32_MIN;
	y1 = INT32_MIN;
	if (child != NULL)
		scroll_child(child, measure, NULL, lines, depth, &x0, &y0, &x1, &y1);
	else if (first->children_inline)
		scroll_lines_overflow(first, 0, &x0, &y0, &x1, &y1);
	if (x0 > x1 || y0 > y1)
		return;

	/* Where it is before the scroll, without what is past a start side. */
	x0 += measure->moved_x;
	x1 += measure->moved_x;
	y0 += measure->moved_y;
	y1 += measure->moved_y;
	x0 = x0 > measure->limit[CSS_LEFT] ? x0 : measure->limit[CSS_LEFT];
	y0 = y0 > measure->limit[CSS_TOP] ? y0 : measure->limit[CSS_TOP];
	x1 = x1 < measure->limit[CSS_RIGHT] ? x1 : measure->limit[CSS_RIGHT];
	y1 = y1 < measure->limit[CSS_BOTTOM] ? y1 : measure->limit[CSS_BOTTOM];

	/*
	 * Cutting a box on its own is a scroller's rule.  The root is no scroller: what it contains is cut together
	 * with the root's box, so a box wholly before one start side still counts on the other axis.
	 */
	rooted = 0;
	if (first->parent == NULL && child != NULL && child->out_of_flow) {
		containing = layout_containing_box(child);
		if (containing == first)
			rooted = 1;
	}

	/* What the cut leaves nothing of counts on neither axis. */
	if (!rooted && (x0 >= x1 || y0 >= y1))
		return;

	/* It is scrolled over. */
	scroll_widen(x0, y0, x1, y1, &measure->reach[CSS_LEFT], &measure->reach[CSS_TOP], &measure->reach[CSS_RIGHT], &measure->reach[CSS_BOTTOM]);
}

/*
 * Adds the places a box's own flow takes to a rectangle: its lines, or else the
 * margin boxes of its children in the flow and floats, where they are before
 * relative offsets, transforms and sticky pins move them.
 */
static void
scroll_inflow(
	const struct layout_box *box,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	const struct layout_box *child;
	const struct css_length *written;
	size_t index;
	int relative;
	layout_unit x0;
	layout_unit y0;
	layout_unit x1;
	layout_unit y1;
	layout_unit dx;
	layout_unit dy;
	layout_unit margin_left;
	layout_unit margin_bottom;
	struct layout_margin_collapse combined;
	int flip_x;
	int flip_y;
	int items;
	int through;
	int columns;

	/* The lines it holds itself. */
	if (box->children_inline)
		scroll_lines_overflow(box, 1, left, top, right, bottom);
	items = box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID;
	layout_scroll_flows(box->style, &flip_x, &flip_y);
	columns = layout_multicol_wanted(box);

	/* A box whose lines hold something has only its lines in its flow (the floats among them are no part of it). */
	for (index = 0; index < box->line_count; index++) {
		if (box->lines[index].fragment_count != 0)
			return;
	}

	/* Its children in the flow and floats. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || (box->children_inline && child->floating == CSS_FLOAT_NONE))
			continue;
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK && child->kind != LAYOUT_REPLACED)
			continue;

		/* The border box where the flow put it. */
		layout_flow_shift(child, &dx, &dy);
		x0 = scroll_clamp_unit((int64_t)child->x - dx);
		y0 = scroll_clamp_unit((int64_t)child->y - dy);
		x1 = scroll_clamp_unit((int64_t)x0 + child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->width +
		    child->padding[CSS_RIGHT] + child->border[CSS_RIGHT]);
		y1 = scroll_clamp_unit((int64_t)y0 + child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height +
		    child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM]);

		/* A block's bottom margin is the one collapsed with its last child's (columns cut the margins with the box). */
		margin_bottom = child->margin[CSS_BOTTOM];
		if (!items && !columns && !child->fragmented && child->floating == CSS_FLOAT_NONE &&
		    box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
			margin_bottom = layout_margin_value(child->collapsed_bottom);

			/* A box its margins collapse through has the top one in its place already. */
			through = layout_margins_collapse_through(child);
			if (through) {
				combined = layout_margin_combine(child->collapsed_top, child->collapsed_bottom);
				margin_bottom = layout_margin_value(combined) - layout_margin_value(child->collapsed_top);
				if (margin_bottom < 0)
					margin_bottom = 0;
			}
		}

		/* A right-to-left flow gives a box's leftover room to its left margin: the margin written there counts instead. */
		margin_left = child->margin[CSS_LEFT];
		written = &child->style->margin[CSS_LEFT];
		if (flip_x && !items && box->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
		    child->floating == CSS_FLOAT_NONE && !child->atomic && written->unit != CSS_UNIT_AUTO &&
		    child->style->margin[CSS_RIGHT].unit != CSS_UNIT_AUTO) {
			margin_left = 0;
			if (written->unit == CSS_UNIT_PX)
				margin_left = layout_from_px(written->value);
			relative = css_length_relative(written);
			if (relative)
				margin_left = layout_length_percent(box->width, written);
		}
		x0 = scroll_clamp_unit((int64_t)x0 - margin_left);
		y0 = scroll_clamp_unit((int64_t)y0 - child->margin[CSS_TOP]);
		x1 = scroll_clamp_unit((int64_t)x1 + child->margin[CSS_RIGHT]);
		y1 = scroll_clamp_unit((int64_t)y1 + margin_bottom);

		/* Margins that turn the box over leave it no size at its start corner. */
		if (x1 < x0) {
			if (flip_x)
				x0 = x1;
			else
				x1 = x0;
		}
		if (y1 < y0) {
			if (flip_y)
				y0 = y1;
			else
				y1 = y0;
		}
		scroll_widen(x0, y0, x1, y1, left, top, right, bottom);
	}
}

/* Widens a rectangle to hold another, one of no area counting as well. */
static void
scroll_widen(
	layout_unit x0,
	layout_unit y0,
	layout_unit x1,
	layout_unit y1,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	/* Each side reaches as far as the further of the two. */
	*left = x0 < *left ? x0 : *left;
	*top = y0 < *top ? y0 : *top;
	*right = x1 > *right ? x1 : *right;
	*bottom = y1 > *bottom ? y1 : *bottom;
}

/*
 * Adds what a box's content reaches past the box to a rectangle, as scroll_overflow does: all of it for a box that does
 * not clip, what its clip leaves (layout_clip_area) for one of overflow: clip, and nothing for one that scrolls.
 */
static void
scroll_overflow_below(
	const struct layout_box *box,
	struct scroll_measure *measure,
	const struct layout_box *within,
	int depth,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	struct layout_clip_area area;
	layout_unit reach[4];
	layout_unit x0;
	layout_unit y0;
	layout_unit x1;
	layout_unit y1;
	unsigned contain;
	unsigned axes;

	/* Overflow of a layout-contained box is ink overflow and does not enlarge an ancestor's scrollable area. */
	contain = layout_containment(box);
	if ((contain & 2U) != 0U)
		return;

	/* Nothing cuts it. */
	axes = layout_clip_area(box, &area);
	if (axes == 0U) {
		scroll_overflow(box, measure, within, depth, left, top, right, bottom);
		return;
	}

	/* A box that scrolls, or whose clip is within its border box, shows nothing outside it. */
	if (box->style->overflow_x != CSS_OVERFLOW_CLIP && box->style->overflow_y != CSS_OVERFLOW_CLIP)
		return;
	if (axes == (LAYOUT_CLIP_X | LAYOUT_CLIP_Y) && box->style->clip_margin == 0.0f)
		return;

	/* The reach of the padding box and the content together, cut on each axis that clips (content past the clip on one axis still counts on the other). */
	reach[CSS_LEFT] = INT32_MAX;
	reach[CSS_TOP] = INT32_MAX;
	reach[CSS_RIGHT] = INT32_MIN;
	reach[CSS_BOTTOM] = INT32_MIN;
	x0 = scroll_clamp_unit((int64_t)box->x + box->border[CSS_LEFT]);
	y0 = scroll_clamp_unit((int64_t)box->y + box->border[CSS_TOP]);
	x1 = scroll_clamp_unit((int64_t)x0 + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT]);
	y1 = scroll_clamp_unit((int64_t)y0 + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM]);
	if (x1 > x0 && y1 > y0)
		scroll_widen(x0, y0, x1, y1, &reach[CSS_LEFT], &reach[CSS_TOP], &reach[CSS_RIGHT], &reach[CSS_BOTTOM]);
	scroll_overflow(box, measure, within, depth, &reach[CSS_LEFT], &reach[CSS_TOP], &reach[CSS_RIGHT], &reach[CSS_BOTTOM]);
	if ((axes & LAYOUT_CLIP_X) != 0U) {
		reach[CSS_LEFT] = reach[CSS_LEFT] > area.x ? reach[CSS_LEFT] : area.x;
		reach[CSS_RIGHT] = reach[CSS_RIGHT] < area.x + area.width ? reach[CSS_RIGHT] : area.x + area.width;
	}
	if ((axes & LAYOUT_CLIP_Y) != 0U) {
		reach[CSS_TOP] = reach[CSS_TOP] > area.y ? reach[CSS_TOP] : area.y;
		reach[CSS_BOTTOM] = reach[CSS_BOTTOM] < area.y + area.height ? reach[CSS_BOTTOM] : area.y + area.height;
	}

	/* Content cut to nothing reaches nowhere. */
	if (reach[CSS_LEFT] >= reach[CSS_RIGHT] || reach[CSS_TOP] >= reach[CSS_BOTTOM])
		return;
	*left = reach[CSS_LEFT] < *left ? reach[CSS_LEFT] : *left;
	*top = reach[CSS_TOP] < *top ? reach[CSS_TOP] : *top;
	*right = reach[CSS_RIGHT] > *right ? reach[CSS_RIGHT] : *right;
	*bottom = reach[CSS_BOTTOM] > *bottom ? reach[CSS_BOTTOM] : *bottom;
}

/* Holds a 64-bit scroll coordinate or size within the 32-bit layout_unit range. */
static layout_unit
scroll_clamp_unit(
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
 * Tells whether a box may cover something else, or somewhere else, with no layout of it: what is placed apart from the
 * flow or moved by what is painted or scrolled.
 */
static int
scroll_moves(
	const struct layout_box *box,
	int mapped)
{
	const struct css_style *style;
	double x;
	double y;
	int moves;

	/* One out of the flow, mapped, or moved by its pin. */
	if (box->out_of_flow || mapped)
		return 1;
	if (box->sticky_dx != 0 || box->sticky_dy != 0)
		return 1;

	/* One placed by a position other than in its flow. */
	style = box->style;
	if (style->position != CSS_POSITION_STATIC && style->position != CSS_POSITION_RELATIVE)
		return 1;

	/* One whose transform or motion may change with no layout (a transition that gives a box its first transform lays it out). */
	if (style->transform_set || style->transform_own != 0)
		return 1;
	moves = css_style_animates(style);
	if (moves)
		return 1;

	/* One whose content is moved by its scroll. */
	moves = layout_scroll_offset(box, &x, &y);

	/* Succeeded: whether it is scrolled. */
	return moves;
}

/* Keeps on a box what it covers, from its corner, with the size of its border box. */
static void
scroll_keep(
	struct layout_box *box,
	layout_unit width,
	layout_unit height,
	const layout_unit *inner)
{
	box->cover[0] = scroll_clamp_unit((int64_t)inner[0] - box->x);
	box->cover[1] = scroll_clamp_unit((int64_t)inner[1] - box->y);
	box->cover[2] = scroll_clamp_unit((int64_t)inner[2] - box->x);
	box->cover[3] = scroll_clamp_unit((int64_t)inner[3] - box->y);
	box->cover_width = width;
	box->cover_height = height;
	box->cover_known = 1;
}
