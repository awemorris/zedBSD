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
 * placed from its content box, so they are moved on their own.  A box out of the flow moves with the container when its
 * containing block is the container or inside it; one placed against
 * something outside does not.  A box that is placed by an anchor follows the
 * scroll of the scroll containers the anchor is in, except the ones its
 * containing block is in too.  A container cannot stay scrolled past the end
 * of what it scrolls over (its box grew, or its content shrank): the distance
 * is held within that as the content is moved, and the tree records the
 * element's place for the page to write back.
 * https://drafts.csswg.org/css-anchor-position-1/#scroll
 * https://drafts.csswg.org/cssom-view-1/#scrolling
 */

#include "layout/layout.h"

#include <errno.h>
#include <math.h>
#include <string.h>

/* The most nested boxes searched. */
#define SCROLL_DEPTH	256

static void scroll_lines_overflow(const struct layout_box *box, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_flows(const struct css_style *style, int *flip_x, int *flip_y);
static int scroll_placed_inside(const struct layout_box *box, const struct layout_box *root);
static void scroll_overflow(const struct layout_box *box, const struct layout_box *root, int depth, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
static void scroll_overflow_below(const struct layout_box *box, const struct layout_box *root, int depth, layout_unit *left, layout_unit *top, layout_unit *right, layout_unit *bottom);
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
	double x;
	double y;
	layout_unit dx;
	layout_unit dy;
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
	tree->scrolled = error == 0 && containers.count != 0;
	if (error != 0 || containers.count == 0) {
		wb_vector_release(&containers);
		return error;
	}

	/* The content of each container. */
	for (index = 0; index < containers.count; index++) {
		box = *(const struct layout_box **)wb_vector_at(&containers, index);
		layout_scroll_offset(box, &x, &y);

		/* A scroll past the end of what the container scrolls over is held at the end. */
		error = scroll_clamp(tree, box, containers.count, &x, &y);
		if (error != 0) {
			wb_vector_release(&containers);
			return error;
		}
		dx = -layout_from_px((float)x);
		dy = -layout_from_px((float)y);
		scroll_shift((struct layout_box *)box, box, dx, dy, 0, 0);

		/*
		 * The container's own lines are placed from its content box,
		 * which stays: they move by themselves.
		 */
		scroll_lines((struct layout_box *)box, dx, dy);
	}
	wb_vector_release(&containers);
	return 0;
}

/*
 * Finds what a block scrolls over: its padding box, and its content's
 * overflow with the padding at the far sides; overflow before the start
 * of a block container cannot be scrolled to, a flex or grid container's
 * can.  moved_x and moved_y are how far the content is already moved by the
 * scroll (positive: left and up), so that the place before the scroll is
 * what is measured.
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
	int flex;
	int rtl;
	int wrap_reverse;
	int reversed_x;
	int reversed_y;

	/* The padding box. */
	pad_left = first->x + first->border[CSS_LEFT];
	pad_top = first->y + first->border[CSS_TOP];
	pad_right = pad_left + first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT];
	pad_bottom = pad_top + first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM];

	/* The content, with the padding around it. */
	left = pad_right;
	top = pad_bottom;
	right = pad_left;
	bottom = pad_top;
	scroll_overflow(first, first, 0, &left, &top, &right, &bottom);

	/* The content is moved by the scroll: its place before is what is measured. */
	if (right > left) {
		left += moved_x;
		right += moved_x;
		top += moved_y;
		bottom += moved_y;
	}
	if (right > left) {
		left -= first->padding[CSS_LEFT];
		right += first->padding[CSS_RIGHT];
	}
	if (bottom > top) {
		top -= first->padding[CSS_TOP];
		bottom += first->padding[CSS_BOTTOM];
	}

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
		scroll_flows(first->style, &extent->flip_x, &extent->flip_y);
		if (extent->flip_x)
			right = pad_right;
		else
			left = pad_left;
		if (extent->flip_y)
			bottom = pad_bottom;
		else
			top = pad_top;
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
			right = pad_right;
		else
			left = pad_left;
		if (reversed_y)
			bottom = pad_bottom;
		else
			top = pad_top;
	}
	if (left > pad_left)
		left = pad_left;
	if (top > pad_top)
		top = pad_top;
	if (right < pad_right)
		right = pad_right;
	if (bottom < pad_bottom)
		bottom = pad_bottom;

	/* The size of what is scrolled over. */
	extent->width = right - left;
	extent->height = bottom - top;
}

/* Moves bounds (left, top, right and bottom) to the bounds of where a transform puts their corners. */
void
layout_map_bounds(
	const struct layout_paint_map *map,
	layout_unit *bounds)
{
	float x;
	float y;
	float dx;
	float dy;
	float low_x;
	float low_y;
	float high_x;
	float high_y;
	int index;

	/* The bounds of the mapped corners, the first one starting them. */
	low_x = 0.0f;
	low_y = 0.0f;
	high_x = 0.0f;
	high_y = 0.0f;
	for (index = 0; index < 4; index++) {
		dx = (float)bounds[(index & 1) != 0 ? 2 : 0] - (float)map->origin_x;
		dy = (float)bounds[(index & 2) != 0 ? 3 : 1] - (float)map->origin_y;
		x = (float)map->origin_x + map->a * dx + map->c * dy;
		y = (float)map->origin_y + map->b * dx + map->d * dy;
		if (index == 0) {
			low_x = x;
			low_y = y;
			high_x = x;
			high_y = y;
			continue;
		}

		/* A further corner widens them. */
		low_x = x < low_x ? x : low_x;
		low_y = y < low_y ? y : low_y;
		high_x = x > high_x ? x : high_x;
		high_y = y > high_y ? y : high_y;
	}

	/* In layout units. */
	bounds[0] = (layout_unit)lroundf(low_x);
	bounds[1] = (layout_unit)lroundf(low_y);
	bounds[2] = (layout_unit)lroundf(high_x);
	bounds[3] = (layout_unit)lroundf(high_y);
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

/* Tells whether a box is an element that scrolls its content and is scrolled, and by how much. */
int
layout_scroll_offset(
	const struct layout_box *box,
	double *x,
	double *y)
{
	const struct dom_element *element;

	*x = 0.0;
	*y = 0.0;
	if (box->parent == NULL || box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	if (box->style->overflow_x == CSS_OVERFLOW_VISIBLE && box->style->overflow_y == CSS_OVERFLOW_VISIBLE)
		return 0;
	element = (const struct dom_element *)box->node;
	if (element->scroll_x == 0.0 && element->scroll_y == 0.0)
		return 0;
	/* The element's scroll counts CSS pixels of its document; the layout counts the document's zoom times them. */
	*x = element->scroll_x * box->style->zoom_base;
	*y = element->scroll_y * box->style->zoom_base;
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
	int columns;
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

	/* The distance within the range from the scroll origin, compared in layout units. */
	at_x = layout_from_px((float)*x);
	at_y = layout_from_px((float)*y);
	held_x = scroll_within(at_x, range_x, extent.flip_x);
	held_y = scroll_within(at_y, range_y, extent.flip_y);
	if (held_x == at_x && held_y == at_y)
		return 0;

	/*
	 * A place past an end by less than the script's measure of the range
	 * and the layout's differ by is the end: the element keeps it, or it and
	 * the layout would write each other's end for ever, and the content moves
	 * no further than the layout's.
	 */
	beyond_x = scroll_beyond(at_x, held_x, range_x);
	beyond_y = scroll_beyond(at_y, held_y, range_y);
	if (!beyond_x && !beyond_y) {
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

/* Tells whether a distance is past the end it is held at by as much as a pixel, more than the two measures of a range differ. */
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

	/* A pixel, or the step of a float as large as the range when that is more. */
	allowed = range >> 22;
	if (allowed < LAYOUT_UNIT)
		allowed = LAYOUT_UNIT;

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
		box->static_x += dx;
		box->static_y += dy;
		box->cb_left += dx;
		box->cb_right += dx;
		box->cb_top += dy;
		box->cb_bottom += dy;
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

/* Adds the extent of a block's lines (their fragments, where they are and where their relative offsets moved them from) to a rectangle. */
static void
scroll_lines_overflow(
	const struct layout_box *box,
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
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			if (fragment->width <= 0)
				continue;
			if (box->vertical_inline) {
				x0 = origin_x + line->y;
				y0 = origin_y + line->left + fragment->x;
				x1 = x0 + line->height;
				y1 = y0 + fragment->width;
			} else {
				x0 = origin_x + line->left + fragment->x;
				y0 = origin_y + line->y;
				x1 = x0 + fragment->width;
				y1 = y0 + line->height;
			}
			if (x0 < *left)
				*left = x0;
			if (y0 < *top)
				*top = y0;
			if (x1 > *right)
				*right = x1;
			if (y1 > *bottom)
				*bottom = y1;

			/* The line keeps the room of a fragment moved along it. */
			layout_inline_offset(fragment->box, box, &dx, &dy);
			if (fragment->box->kind == LAYOUT_REPLACED && box->vertical_inline == 0)
				dx += fragment->box->transform_dx;
			if (box->vertical_inline) {
				*top = y0 - dx < *top ? y0 - dx : *top;
				*bottom = y1 - dx > *bottom ? y1 - dx : *bottom;
			} else {
				*left = x0 - dx < *left ? x0 - dx : *left;
				*right = x1 - dx > *right ? x1 - dx : *right;
			}
		}
	}
}

/*
 * Tells which ends of the axes a style's scrolling starts at (flow runs from the right or the bottom): a horizontal rtl
 * block from the right, vertical-rl from the right, a vertical block's lines upward when rtl differs from sideways-lr.
 */
static void
scroll_flows(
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

/*
 * Tells whether a box out of the flow is placed in root or in a box inside
 * it; one placed in the initial containing block counts only for the
 * document's root (whose overflow the viewport scrolls), and one fixed to
 * the viewport never does.
 */
static int
scroll_placed_inside(
	const struct layout_box *box,
	const struct layout_box *root)
{
	const struct layout_box *up;

	up = layout_containing_box(box);
	if (up == NULL)
		return root->parent == NULL && !layout_fixed_to_viewport(box);
	for (; up != NULL; up = layout_above(up)) {
		if (up == root)
			return 1;
	}
	return 0;
}

/*
 * Adds the border boxes of a box's children in the flow, its floats, and
 * the boxes out of the flow placed in root or in a box inside it (and their
 * descendants that do not clip) to a rectangle, finding those out of the
 * flow inside inline boxes too; a flex or grid item's margins count too.
 * What a transformed child covers counts where its transform puts it.  When
 * root scrolls, the place its child takes in the flow counts too, wherever the
 * child's offsets, transform or sticky move put it.
 * https://drafts.csswg.org/css-overflow-3/#scrollable
 */
static void
scroll_overflow(
	const struct layout_box *box,
	const struct layout_box *root,
	int depth,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	int flip_x;
	int flip_y;
	const struct layout_box *child;
	layout_unit x0;
	layout_unit y0;
	layout_unit x1;
	layout_unit y1;
	layout_unit inner[4];
	layout_unit dx;
	layout_unit dy;
	struct layout_paint_map map;
	int items;
	int lines;
	int mapped;
	int scrolls;

	/* Stops at the depth the layout stops at. */
	if (depth > 64)
		return;

	/* The lines of text reach as far as their fragments do, past the block when they do not wrap. */
	lines = box->children_inline || box->kind == LAYOUT_INLINE;
	if (box->children_inline)
		scroll_lines_overflow(box, left, top, right, bottom);
	items = box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID;

	/* Whether the box is the scroll container measured (one that clips without scrolling is none). */
	scrolls = 0;
	if (box == root && root->style->overflow_x != CSS_OVERFLOW_CLIP && root->style->overflow_y != CSS_OVERFLOW_CLIP)
		scrolls = layout_clips(root);

	/* What each child and what is inside it reach. */
	for (child = box->first_child; child != NULL; child = child->next) {
		/* A box out of the flow counts when it is placed in root or in a box inside it. */
		if (child->out_of_flow && !scroll_placed_inside(child, root))
			continue;

		/* Among lines the fragments count (a transformed replaced piece by its box below); an inline box may hold floats and boxes out of the flow. */
		mapped = layout_paint_map(child, &map);
		if (lines && !child->out_of_flow && child->floating == CSS_FLOAT_NONE && !mapped) {
			if (child->kind == LAYOUT_INLINE)
				scroll_overflow(child, root, depth + 1, left, top, right, bottom);
			continue;
		}
		if (child->kind != LAYOUT_BLOCK && child->kind != LAYOUT_ANONYMOUS_BLOCK && child->kind != LAYOUT_REPLACED)
			continue;
		x0 = child->x;
		y0 = child->y;
		x1 = x0 + child->border[CSS_LEFT] + child->padding[CSS_LEFT] + child->width + child->padding[CSS_RIGHT] +
		    child->border[CSS_RIGHT];
		y1 = y0 + child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height + child->padding[CSS_BOTTOM] +
		    child->border[CSS_BOTTOM];

		/* A transformed child: what it and what is inside it cover, mapped as a whole. */
		if (mapped) {
			inner[0] = x0;
			inner[1] = y0;
			inner[2] = x1;
			inner[3] = y1;
			scroll_overflow_below(child, root, depth + 1, &inner[0], &inner[1], &inner[2], &inner[3]);
			layout_map_bounds(&map, inner);

			/* The mapped bounds count. */
			*left = inner[0] < *left ? inner[0] : *left;
			*top = inner[1] < *top ? inner[1] : *top;
			*right = inner[2] > *right ? inner[2] : *right;
			*bottom = inner[3] > *bottom ? inner[3] : *bottom;

			/* The place the child takes in the flow may count too. */
			if (!scrolls || lines || child->out_of_flow)
				continue;
		}

		/* The place a scroll container's child takes in the flow: where it is (which a transformed child's mapped bounds hold already) counts by itself. */
		if (scrolls && !child->out_of_flow) {
			layout_flow_shift(child, &dx, &dy);
			if (!mapped && (dx != 0 || dy != 0)) {
				*left = x0 < *left ? x0 : *left;
				*top = y0 < *top ? y0 : *top;
				*right = x1 > *right ? x1 : *right;
				*bottom = y1 > *bottom ? y1 : *bottom;
			}
			x0 -= dx;
			x1 -= dx;
			y0 -= dy;
			y1 -= dy;
		}

		/* The margins that count with it. */
		if (items && !child->out_of_flow) {
			x0 -= child->margin[CSS_LEFT] > 0 ? child->margin[CSS_LEFT] : 0;
			y0 -= child->margin[CSS_TOP] > 0 ? child->margin[CSS_TOP] : 0;
			x1 += child->margin[CSS_RIGHT] > 0 ? child->margin[CSS_RIGHT] : 0;
			y1 += child->margin[CSS_BOTTOM] > 0 ? child->margin[CSS_BOTTOM] : 0;
		} else if (!child->out_of_flow && child->kind == LAYOUT_BLOCK) {
			/* A block child's margin at the end sides is scrollable too. */
			scroll_flows(box->style, &flip_x, &flip_y);
			if (flip_x)
				x0 -= child->margin[CSS_LEFT] > 0 ? child->margin[CSS_LEFT] : 0;
			else
				x1 += child->margin[CSS_RIGHT] > 0 ? child->margin[CSS_RIGHT] : 0;
			if (flip_y)
				y0 -= child->margin[CSS_TOP] > 0 ? child->margin[CSS_TOP] : 0;
			else
				y1 += child->margin[CSS_BOTTOM] > 0 ? child->margin[CSS_BOTTOM] : 0;
		}
		if (x0 < *left)
			*left = x0;
		if (y0 < *top)
			*top = y0;
		if (x1 > *right)
			*right = x1;
		if (y1 > *bottom)
			*bottom = y1;

		/* What is inside it, which a transformed child's mapped bounds hold already. */
		if (!mapped)
			scroll_overflow_below(child, root, depth + 1, left, top, right, bottom);
	}
}

/*
 * Adds what a box's content reaches past the box to a rectangle, as scroll_overflow does: all of it for a box that does
 * not clip, what its clip leaves (layout_clip_area) for one of overflow: clip, and nothing for one that scrolls.
 */
static void
scroll_overflow_below(
	const struct layout_box *box,
	const struct layout_box *root,
	int depth,
	layout_unit *left,
	layout_unit *top,
	layout_unit *right,
	layout_unit *bottom)
{
	struct layout_clip_area area;
	layout_unit reach[4];
	unsigned axes;

	/* Nothing cuts it. */
	axes = layout_clip_area(box, &area);
	if (axes == 0U) {
		scroll_overflow(box, root, depth, left, top, right, bottom);
		return;
	}

	/* A box that scrolls, or whose clip is within its border box, shows nothing outside it. */
	if (box->style->overflow_x != CSS_OVERFLOW_CLIP && box->style->overflow_y != CSS_OVERFLOW_CLIP)
		return;
	if (axes == (LAYOUT_CLIP_X | LAYOUT_CLIP_Y) && box->style->clip_margin == 0.0f)
		return;

	/* The reach of the padding box and the content together, cut on each axis that clips (content past the clip on one axis still counts on the other). */
	reach[CSS_LEFT] = box->x + box->border[CSS_LEFT];
	reach[CSS_TOP] = box->y + box->border[CSS_TOP];
	reach[CSS_RIGHT] = reach[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT];
	reach[CSS_BOTTOM] = reach[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM];
	scroll_overflow(box, root, depth, &reach[CSS_LEFT], &reach[CSS_TOP], &reach[CSS_RIGHT], &reach[CSS_BOTTOM]);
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
