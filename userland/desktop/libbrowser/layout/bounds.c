/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rectangle a node takes on the laid out page (ws074-p056): the union
 * of the border boxes of the blocks it makes and of the pieces of lines
 * its text and inline replaced boxes make.  The focus ring is drawn
 * around it, and a focused element is scrolled into view by it.
 *
 * An inline element makes no box of its own with a place (its text's
 * fragments have the places), so the lines of every block are searched for
 * the fragments of the node's descendants.
 */

#include "layout/layout.h"

#include <string.h>

static void bounds_walk(const struct layout_box *box, const struct dom_node *node, struct layout_rect *rect, int *found, int depth);
static void bounds_lines(const struct layout_box *box, const struct dom_node *node, struct layout_rect *rect, int *found);
static void bounds_add(struct layout_rect *rect, int *found, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static const struct layout_box *bounds_start(const struct layout_tree *tree, const struct layout_box *box, const struct dom_node *node);
static const struct layout_box *bounds_find(const struct layout_box *box, const struct dom_node *node, int depth);
static void bounds_line_walk(const struct layout_tree *tree, const struct layout_box *box, const struct dom_node *node, int culled, struct layout_rect *rects, size_t max, size_t *count, int depth);
static int bounds_inline_boxed(const struct layout_box *box);
static const struct layout_box *bounds_unit(const struct layout_box *piece, const struct dom_node *node);
static void bounds_line_end(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, struct layout_rect *rect);

/*
 * Finds a node's rectangle in layout units from the document's top left.
 *
 * Returns whether any native box exists; all empty boxes retain their first rectangle.
 */
int
layout_node_bounds(
	const struct layout_tree *tree,
	const struct dom_node *node,
	struct layout_rect *rect)
{
	int found;

	/* Nothing is found until a box is. */
	found = 0;
	rect->x = 0;
	rect->y = 0;
	rect->width = 0;
	rect->height = 0;

	/* The whole box tree. */
	if (tree->root != NULL)
		bounds_walk(tree->root, node, rect, &found, 0);

	/* No native box is different from a first empty rectangle preserved by the walk. */
	if (found == 0)
		return 0;

	/* Succeeded: a positive union or actual first empty fragment supplied geometry. */
	return 1;
}

/*
 * Finds the block whose part of the box tree holds every box of a node and of its descendants, from one box of the
 * node: the nearest block above it that is neither the node's nor a descendant's; the root when there is none (or
 * when no box is given).
 */
static const struct layout_box *
bounds_start(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct dom_node *node)
{
	const struct layout_box *up;

	/* Without a box of the node, the whole tree. */
	if (box == NULL)
		return tree->root;

	/* The first block above that the node does not make. */
	for (up = box->parent; up != NULL; up = up->parent) {
		if (up->kind == LAYOUT_BLOCK && up->node != NULL && !dom_is_inclusive_ancestor(node, up->node))
			return up;
	}

	/* Succeeded: none, so the whole tree. */
	return tree->root;
}

/*
 * Finds a node's rectangle like layout_node_bounds, in the part of the tree below the block that holds every box
 * of the node (bounds_start); box is one box of the node, NULL for the whole tree.
 */
int
layout_node_bounds_from(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct dom_node *node,
	struct layout_rect *rect)
{
	const struct layout_box *start;
	int found;

	/* Nothing is found until a box is. */
	found = 0;
	rect->x = 0;
	rect->y = 0;
	rect->width = 0;
	rect->height = 0;

	/* The part of the box tree that holds the node's boxes. */
	start = bounds_start(tree, box, node);
	if (start != NULL)
		bounds_walk(start, node, rect, &found, 0);

	/* Succeeded: whether any native box exists. */
	if (found == 0)
		return 0;
	return 1;
}

/*
 * Finds the first native box of a node in tree order, or NULL when absent.
 *
 * The caret measures its form control through this first box's used style.
 */
const struct layout_box *
layout_box_of(
	const struct layout_tree *tree,
	const struct dom_node *node)
{
	const struct layout_box *found;

	/* The whole box tree. */
	found = NULL;
	if (tree->root != NULL)
		found = bounds_find(tree->root, node, 0);

	/* Succeeded: reports the first actual box or normal absence. */
	return found;
}

/* Searches a box and its descendants for the first box of a node. */
static const struct layout_box *
bounds_find(
	const struct layout_box *box,
	const struct dom_node *node,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *found;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return NULL;

	/* The box itself. */
	if (box->node == node)
		return box;

	/* Its children in order. */
	for (child = box->first_child;
	     child != NULL;
	     child = child->next) {
		found = bounds_find(child, node, depth + 1);
		if (found != NULL)
			return found;
	}

	/* Succeeded: this bounded native subtree has no box for the requested node. */
	return NULL;
}

/* Adds a box's part of a node's rectangle (its border box, or its lines' fragments), and its children's. */
static void
bounds_walk(
	const struct layout_box *box,
	const struct dom_node *node,
	struct layout_rect *rect,
	int *found,
	int depth)
{
	const struct layout_box *child;
	layout_unit width;
	layout_unit height;
	int inside;
	int in_line;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* A block of the node or of its descendants adds its border box. */
	inside = 0;
	if (box->node != NULL)
		inside = dom_is_inclusive_ancestor(node, box->node);

	/* A replaced box among inline content is a piece of its line, which the lines add. */
	in_line = 0;
	if (box->kind == LAYOUT_REPLACED &&
	    box->parent != NULL &&
	    box->parent->children_inline)
		in_line = 1;

	/* The blocks and the replaced boxes that stand as blocks have places of their own. */
	if (inside &&
	    !in_line &&
	    (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_REPLACED)) {
		width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		bounds_add(rect, found, box->x, box->y, width, height);
	}

	/* A block of lines adds the fragments of the node's text. */
	if (box->children_inline)
		bounds_lines(box, node, rect, found);

	/* The children, which may hold more of the node (floats and positioned boxes among inline content too). */
	for (child = box->first_child;
	     child != NULL;
	     child = child->next)
		bounds_walk(child, node, rect, found, depth + 1);

	/* Succeeded: every bounded descendant supplied its native box or line geometry. */
	return;
}

/* Adds the fragments of a block's lines that belong to a node or its descendants. */
static void
bounds_lines(
	const struct layout_box *box,
	const struct dom_node *node,
	struct layout_rect *rect,
	int *found)
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	const struct layout_box *piece;
	layout_unit left;
	layout_unit top;
	layout_unit x;
	layout_unit y;
	size_t index;
	size_t item;
	int inside;

	/* The content box's origin, which the lines are placed from. */
	left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	/* Each fragment of each line whose box is the node's. */
	for (index = 0; index < box->line_count; index++) {
		line = &box->lines[index];

		/* Each actual fragment may contribute only its selected native node descendants. */
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];

			/* A fragment of another node's text is passed by. */
			inside = 0;
			if (fragment->box != NULL && fragment->box->node != NULL)
				inside = dom_is_inclusive_ancestor(node, fragment->box->node);
			if (!inside)
				continue;

			/* Vertical lines advance in physical y and occupy their line's physical x band. */
			if (box->vertical_inline) {
				x = left + line->y;
				y = top + line->left + fragment->x;
				bounds_add(rect, found, x, y, line->height, fragment->width);
				continue;
			}

			/* The fragment's run, from its ascent above the baseline to its descent below. */
			x = left + line->left + fragment->x;
			y = top + line->y + line->baseline + fragment->shift - fragment->ascent;

			/* An inline replaced box's piece is its margin box: the box itself is inside the margins, as large as its transform scaled it. */
			if (fragment->box != NULL && fragment->box->kind == LAYOUT_REPLACED && fragment->box->node == node) {
				piece = fragment->box;
				bounds_add(rect, found, x + piece->margin[CSS_LEFT], y + piece->margin[CSS_TOP],
				    piece->border[CSS_LEFT] + piece->padding[CSS_LEFT] + piece->width + piece->padding[CSS_RIGHT] + piece->border[CSS_RIGHT],
				    piece->border[CSS_TOP] + piece->padding[CSS_TOP] + piece->height + piece->padding[CSS_BOTTOM] + piece->border[CSS_BOTTOM]);
				continue;
			}
			bounds_add(rect, found, x, y, fragment->width, fragment->ascent + fragment->descent);
		}
	}

	/* Succeeded: all actual line fragments were considered without creating boxes. */
	return;
}

/* Unions positive rectangles while preserving the first actual empty rectangle as a fallback. */
static void
bounds_add(
	struct layout_rect *rect,
	int *found,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	layout_unit right;
	layout_unit bottom;

	/* A negative native extent cannot supply a valid border rectangle. */
	if (width < 0 || height < 0)
		return;

	/* All-empty results keep the first actual fragment, without enlarging a positive union. */
	if (width == 0 || height == 0) {
		/* A negative marker records fallback geometry until a positive-area rectangle replaces it. */
		if (*found == 0) {
			rect->x = x;
			rect->y = y;
			rect->width = width;
			rect->height = height;
			*found = -1;
		}

		/* Later empty fragments cannot enlarge or replace the chosen rectangle. */
		return;
	}

	/* The first positive rectangle replaces any provisional empty fragment. */
	if (*found <= 0) {
		rect->x = x;
		rect->y = y;
		rect->width = width;
		rect->height = height;
		*found = 1;
		return;
	}

	/* The union's far edges. */
	right = rect->x + rect->width;
	bottom = rect->y + rect->height;
	if (x + width > right)
		right = x + width;

	/* The farther vertical edge expands the accumulated positive union. */
	if (y + height > bottom)
		bottom = y + height;

	/* Its near edges, and the size between them. */
	if (x < rect->x)
		rect->x = x;

	/* The smaller vertical origin preserves all accumulated positive rectangles. */
	if (y < rect->y)
		rect->y = y;

	/* Publishes the extents between the final near and far edges. */
	rect->width = right - rect->x;
	rect->height = bottom - rect->y;

	/* Succeeded: the positive union includes this native rectangle. */
	return;
}

/*
 * Lists the rectangles an inline node takes (what getClientRects reports for an inline element).  An inline box
 * that paints or places something of its own (bounds_inline_boxed) takes one rectangle on each line, the union of
 * its pieces there.  Any other inline box makes no box of its own, and lists what its content makes instead: each
 * run of a text node's pieces on a line, each forced line break, and each such boxed inline box below it on a line.
 * Returns how many were written to rects (at most max).
 */
size_t
layout_node_line_rects(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct dom_node *node,
	struct layout_rect *rects,
	size_t max)
{
	const struct layout_box *start;
	size_t count;
	int culled;

	/* Whether the node lists its content's pieces rather than its lines. */
	culled = box != NULL && box->kind == LAYOUT_INLINE && box->node == node && !bounds_inline_boxed(box);

	/* The part of the box tree that holds the node's lines, in order. */
	count = 0;
	start = bounds_start(tree, box, node);
	if (start != NULL)
		bounds_line_walk(tree, start, node, culled, rects, max, &count, 0);

	/* Succeeded: the rectangles of the lines. */
	return count;
}

/*
 * Tells whether an inline box has a box of its own on its lines: when it paints a background, a border, a shadow or
 * an outline, has margins or padding, is positioned or painted in a layer of its own, or is the nearest inline box
 * around an atomic piece of its line.
 */
static int
bounds_inline_boxed(
	const struct layout_box *box)
{
	const struct layout_box *child;
	int side;

	/* What it paints of its own. */
	if ((box->style->background_color >> 24) != 0 || layout_box_has_background(box))
		return 1;
	if (box->style->outline_width > 0 || box->style->shadow_count > 0)
		return 1;
	for (side = 0; side < 4; side++) {
		if (box->margin[side] != 0 || box->border[side] != 0 || box->padding[side] != 0)
			return 1;
	}

	/* Positioned, or in a layer of its own. */
	if (box->style->position != CSS_POSITION_STATIC || box->style->opacity < 1.0f || box->style->filter_count > 0)
		return 1;

	/* An atomic piece (a replaced box or an inline block) right inside it. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->out_of_flow && !child->floating && (child->kind == LAYOUT_REPLACED || child->atomic))
			return 1;
	}

	/* Succeeded: none, so it is culled into its content. */
	return 0;
}

/* Finds what a piece of a culled node's line is listed as: the outermost boxed inline box around it below the node, else the piece's own box. */
static const struct layout_box *
bounds_unit(
	const struct layout_box *piece,
	const struct dom_node *node)
{
	const struct layout_box *up;
	const struct layout_box *unit;

	/* The boxes between the piece and the node's own. */
	unit = piece;
	for (up = piece->parent; up != NULL && up->kind == LAYOUT_INLINE && up->node != node; up = up->parent) {
		if (bounds_inline_boxed(up))
			unit = up;
	}

	/* Succeeded: the box the piece is listed with. */
	return unit;
}

/* Finds the rectangle of the forced break that ends a line: empty, at the end of the line's pieces, as tall as the breaking box's font. */
static void
bounds_line_end(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	struct layout_rect *rect)
{
	const struct layout_fragment *fragment;
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit shift;
	layout_unit end;
	layout_unit left;
	layout_unit top;
	size_t item;
	int seen;

	/* Where the line's pieces end (the list marker is not one of them), on the left for a right-to-left block. */
	left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	end = 0;
	seen = 0;
	for (item = 0; item < line->fragment_count; item++) {
		fragment = &line->fragments[item];
		if (fragment->box == block)
			continue;
		if (block->style->direction == CSS_DIRECTION_RTL) {
			if (!seen || fragment->x < end)
				end = fragment->x;
		} else if (!seen || fragment->x + fragment->width > end) {
			end = fragment->x + fragment->width;
		}
		seen = 1;
	}

	/* The break is moved up or down with the last piece of its own inline box (none: on the baseline). */
	shift = 0;
	for (item = line->fragment_count; item > 0; item--) {
		fragment = &line->fragments[item - 1U];
		if (fragment->box != NULL && fragment->box->parent == line->break_box->parent) {
			shift = fragment->shift;
			break;
		}
	}

	/* Vertical lines run down, across their line's band. */
	if (block->vertical_inline) {
		rect->x = left + line->y;
		rect->y = top + line->left + end;
		rect->width = line->height;
		rect->height = 0;
		return;
	}

	/* Succeeded: from the font's ascent above the baseline to its descent below. */
	layout_strut(tree, line->break_box->style, &ascent, &descent, &above);
	rect->x = left + line->left + end;
	rect->y = top + line->y + line->baseline + shift - ascent;
	rect->width = 0;
	rect->height = ascent + descent;
}

/* Adds the rectangles of a block's lines, and of the blocks below it. */
static void
bounds_line_walk(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct dom_node *node,
	int culled,
	struct layout_rect *rects,
	size_t max,
	size_t *count,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *unit;
	const struct layout_box *previous;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	struct layout_rect rect;
	layout_unit left;
	layout_unit top;
	layout_unit x;
	layout_unit y;
	size_t index;
	size_t item;
	int found;
	int inside;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* Each line of a block of lines gives the union of its fragments of the node, or of each run of one unit's. */
	if (box->children_inline) {
		left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
		top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
		for (index = 0; index < box->line_count; index++) {
			line = &box->lines[index];
			found = 0;
			previous = NULL;
			memset(&rect, 0, sizeof(rect));
			for (item = 0; item < line->fragment_count; item++) {
				fragment = &line->fragments[item];
				inside = 0;
				if (fragment->box != NULL && fragment->box->node != NULL)
					inside = dom_is_inclusive_ancestor(node, fragment->box->node);
				if (!inside)
					continue;

				/* A culled node starts a rectangle where another unit's pieces start. */
				unit = culled ? bounds_unit(fragment->box, node) : NULL;
				if (unit != previous && found != 0) {
					if (*count < max)
						rects[(*count)++] = rect;
					found = 0;
					memset(&rect, 0, sizeof(rect));
				}
				previous = unit;
				if (box->vertical_inline) {
					x = left + line->y;
					y = top + line->left + fragment->x;
					bounds_add(&rect, &found, x, y, line->height, fragment->width);
					continue;
				}
				x = left + line->left + fragment->x;
				y = top + line->y + line->baseline + fragment->shift - fragment->ascent;
				bounds_add(&rect, &found, x, y, fragment->width, fragment->ascent + fragment->descent);
			}
			if (found != 0 && *count < max)
				rects[(*count)++] = rect;

			/* A culled node lists the forced break of its own that ends the line. */
			if (culled && line->break_box != NULL && line->break_box->node != NULL &&
			    dom_is_inclusive_ancestor(node, line->break_box->node) && bounds_unit(line->break_box, node) == line->break_box &&
			    *count < max) {
				bounds_line_end(tree, box, line, &rect);
				rects[(*count)++] = rect;
			}
		}
	}

	/* The blocks below, which may hold more lines of the node: not an atomic piece, which is one piece of its line, nor a float or a positioned box. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->atomic || child->floating || child->out_of_flow)
			continue;
		bounds_line_walk(tree, child, node, culled, rects, max, count, depth + 1);
	}
}
