/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rectangle a node takes on the laid out page: the union
 * of the border boxes of the blocks it makes and of the pieces of lines
 * its text and inline replaced boxes make, leaving out what is inside a
 * box that clips its overflow.  The focus ring is drawn around it, and a
 * focused element is scrolled into view by it.
 *
 * An inline element makes no box of its own with a place (its text's
 * fragments have the places), so the lines of every block are searched for
 * the fragments of the node's descendants.
 */

#include "layout/layout.h"

#include <stdint.h>
#include <string.h>

/* How many boxes bounds_boxed keeps its answers for, and how many fonts bounds_font keeps the ascent and descent of. */
#define BOUNDS_MEMO_SIZE	127
#define BOUNDS_FONTS	4

/* The answers already found while one node's rectangles are listed: of bounds_inline_boxed by box, and of fonts. */
struct bounds_memo {
	const struct layout_tree *tree;
	const struct layout_box *box[BOUNDS_MEMO_SIZE];
	unsigned char boxed[BOUNDS_MEMO_SIZE];
	const struct css_style *font[BOUNDS_FONTS];
	layout_unit ascent[BOUNDS_FONTS];
	layout_unit descent[BOUNDS_FONTS];
	size_t fonts;
	/*
	 * The block whose lines are looked at from a later line than the first (NULL: none), that line (the node and the
	 * piece before it are on no line before it), and a piece of it, in a line left in its order, that comes before the
	 * node (0: its first).
	 */
	const struct layout_box *from;
	size_t from_line;
	size_t from_item;
	/* The lines looked at of one block, and no box below it (NULL: every line of every block). */
	const struct layout_line_range *range;
};

/*
 * Where the lines of a boxed inline box that holds blocks stand: whether no line of it has come since its start or
 * its last run of blocks (it then has an empty rectangle there), whether a run has come, and the empty rectangle at
 * the end of the last run.
 */
struct bounds_gap {
	int open;
	int ran;
	struct layout_rect end;
};

static void bounds_walk(const struct layout_tree *tree, const struct layout_box *box, const struct dom_node *node, struct layout_rect *rect, int *found, int depth);
static int bounds_inside(const struct layout_box *box, const struct dom_node *node);
static int bounds_boxed_in(const struct layout_box *box, const struct layout_box *own);
static void bounds_lines(const struct layout_tree *tree, const struct layout_box *box, size_t first, size_t end, const struct dom_node *node, struct layout_rect *rect, int *found);
static void bounds_down(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, const struct layout_fragment *fragment, const struct dom_node *node,
    layout_unit start, layout_unit length, struct layout_rect *rect, int *found);
static void bounds_add(struct layout_rect *rect, int *found, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static layout_unit bounds_hang_pulled(const struct layout_line *line);
static layout_unit bounds_hang_step(const struct layout_fragment *fragment, layout_unit *pushed, layout_unit *pulled);
static layout_unit bounds_edge_trim(const struct layout_fragment *fragment, const struct dom_node *node, int vertical, layout_unit *at);
static layout_unit bounds_hang_x(const struct layout_line *line, const struct layout_fragment *fragment);
static const struct layout_box *bounds_start(const struct layout_tree *tree, const struct layout_box *box, const struct dom_node *node);
static const struct layout_box *bounds_find(const struct layout_box *box, const struct dom_node *node, int depth);
static void bounds_line_walk(struct bounds_memo *memo, const struct layout_box *box, const struct dom_node *node, const struct layout_box *own, int culled, int wbr, struct layout_rect *rects, size_t max, size_t *count, int depth);
static void bounds_split_walk(struct bounds_memo *memo, const struct layout_box *box, const struct dom_node *node, const struct layout_box *own, struct bounds_gap *gap, struct layout_rect *rects, size_t max, size_t *count, int depth);
static void bounds_split_own(struct bounds_memo *memo, const struct layout_box *box, const struct dom_node *node, struct layout_rect *rects, size_t max, size_t *count, int depth);
static int bounds_split_unit(struct bounds_memo *memo, const struct layout_box *box);
static void bounds_part_lines(struct bounds_memo *memo, const struct layout_box *part, const struct dom_node *node, const struct layout_box *own, struct layout_rect *rects, size_t max, size_t *count);
static const struct layout_box *bounds_line_part(const struct layout_line *line, const struct layout_box *split);
static void bounds_run(struct layout_rect *rects, size_t max, size_t *count, const struct layout_rect *run, struct bounds_gap *gap);
static int bounds_inline_boxed(struct bounds_memo *memo, const struct layout_box *box);
static void bounds_font(struct bounds_memo *memo, const struct css_style *style, layout_unit *ascent, layout_unit *descent);
static int bounds_boxed(struct bounds_memo *memo, const struct layout_box *box);
static const struct layout_box *bounds_unit(struct bounds_memo *memo, const struct layout_box *piece, const struct dom_node *node);
static void bounds_put(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, const struct layout_box *band, struct layout_rect *rect, struct layout_rect *rects, size_t max, size_t *count);
static int bounds_same_font(const struct css_style *a, const struct css_style *b);
static int bounds_is_wbr(const struct layout_box *box);
static int bounds_hollow(const struct layout_box *box, int depth);
static int bounds_before(const struct layout_box *a, const struct layout_box *b, const struct layout_box *block);
static int bounds_has_wbr(const struct layout_box *box);
static int bounds_fragment_before(const struct layout_fragment *a, const struct layout_fragment *b, const struct layout_box *block);
static int bounds_reordered(const struct layout_line *line);
static int bounds_shared(const struct layout_box *box, const struct layout_box *other, const struct layout_box *block);
static int bounds_solid(const struct layout_fragment *fragment);
static const struct layout_box *bounds_after(const struct layout_box *box, const struct layout_box *block, int into);
static int bounds_wbr_between(struct bounds_memo *memo, const struct layout_box *block, const struct layout_line *line, const struct dom_node *node, const struct layout_box *from, const struct layout_box *to, const struct layout_fragment *at, int end, struct layout_rect *rects, size_t max, size_t *count);
static void bounds_line_end(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, struct layout_rect *rect);
static void bounds_list(struct layout_rect *rects, size_t max, size_t *count, const struct layout_rect *rect);
static layout_unit bounds_inside_marker_shift(const struct layout_tree *tree, const struct layout_box *holder, const struct layout_line *line);
static int bounds_clone_edge(const struct layout_box *holder, size_t line_index, const struct layout_box *owner, int edge);
static int bounds_collapsed_space_before(const struct layout_fragment *at, const struct layout_box *box, const struct layout_box *holder);
static void bounds_empty_place(struct bounds_memo *memo, const struct layout_box *box, struct layout_rect *rects, size_t max, size_t *count);
static layout_unit bounds_empty_line_x(const struct layout_box *block);
static layout_unit bounds_empty_shift(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, const struct layout_box *box);
static void bounds_break_place(const struct layout_tree *tree, const struct layout_box *box, struct layout_rect *rects, size_t max, size_t *count);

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
		bounds_walk(tree, tree->root, node, rect, &found, 0);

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

	/*
	 * A replaced element has no box but its own (and those inside it), and its piece of a line is in the lines of the
	 * nearest block above, anonymous or not: that block holds all of it, however much its named block holds besides.
	 */
	if (box->kind == LAYOUT_REPLACED && box->node == node && box->split_of == NULL) {
		for (up = box->parent; up != NULL; up = up->parent) {
			if (up->kind == LAYOUT_BLOCK || up->kind == LAYOUT_ANONYMOUS_BLOCK)
				return up;
		}
		return tree->root;
	}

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
	struct layout_line_range range;
	const struct layout_box *start;
	int known;
	int found;

	/* Nothing is found until a box is. */
	found = 0;
	rect->x = 0;
	rect->y = 0;
	rect->width = 0;
	rect->height = 0;

	/* The node's pieces on the lines it is known to be on, and the box, which holds all else of it. */
	start = NULL;
	known = 0;
	if (box != NULL && box->node == node)
		known = layout_line_index_find(tree, box, &range);
	if (known) {
		bounds_lines(tree, range.block, range.first, range.end, node, rect, &found);
		start = box;
	}

	/* Otherwise the part of the box tree that holds the node's boxes. */
	if (!known)
		start = bounds_start(tree, box, node);
	if (start != NULL)
		bounds_walk(tree, start, node, rect, &found, 0);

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

	/* The box itself (a part of a split box stands for the split box). */
	if (box->node == node)
		return box->split_of != NULL ? box->split_of : box;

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
	const struct layout_tree *tree,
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

		/* A box that clips its overflow shows nothing of its content outside it, so its border box is all it adds. */
		if (layout_clips(box))
			return;
	}

	/* A block of lines adds the fragments of the node's text. */
	if (box->children_inline)
		bounds_lines(tree, box, 0, box->line_count, node, rect, found);

	/* The children, which may hold more of the node (floats and positioned boxes among inline content too). */
	for (child = box->first_child;
	     child != NULL;
	     child = child->next)
		bounds_walk(tree, child, node, rect, found, depth + 1);

	/* Succeeded: every bounded descendant supplied its native box or line geometry. */
	return;
}

/*
 * Tells whether a piece of a line is a node's or a descendant's.  Generated content belongs to no node: it stands for the
 * element of the box around it, but not when it floats or is positioned (it is then no part of the lines around it).
 */
static int
bounds_inside(
	const struct layout_box *box,
	const struct dom_node *node)
{
	const struct layout_box *up;
	int inside;

	/* A piece of no box, or of an anonymous block, is no element's. */
	if (box == NULL || (box->node == NULL && box->kind == LAYOUT_ANONYMOUS_BLOCK))
		return 0;

	/* The nearest box around generated content that has a node. */
	for (up = box; up != NULL && up->node == NULL; up = up->parent) {
		if (up->out_of_flow || up->floating != CSS_FLOAT_NONE)
			return 0;
	}
	if (up == NULL)
		return 0;

	/* Whether that box is of the node or of a descendant. */
	inside = dom_is_inclusive_ancestor(node, up->node);
	return inside;
}

/*
 * Tells whether a piece of a line is in the box of an inline box, or in a part
 * of it when it is cut around its blocks.  What a shadow tree or a slot puts
 * in a box is no descendant of the box's node in the document.
 */
static int
bounds_boxed_in(
	const struct layout_box *box,
	const struct layout_box *own)
{
	const struct layout_box *up;
	int split;

	/* The boxes around the piece, as far as the first block that is no part of an inline box. */
	for (up = box; up != NULL; up = up->parent) {
		if (up == own || up->split_of == own)
			return 1;
		if (up == box || up->kind != LAYOUT_BLOCK)
			continue;
		split = layout_inline_split(up);
		if (!split)
			break;
	}

	/* Succeeded: it is not in it. */
	return 0;
}

/* Adds the fragments of a block's lines [first, end) that belong to a node or its descendants. */
static void
bounds_lines(
	const struct layout_tree *tree,
	const struct layout_box *box,
	size_t first,
	size_t end,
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
	layout_unit shift;
	layout_unit pushed;
	layout_unit pulled;
	layout_unit length;
	size_t index;
	size_t item;
	int inside;

	/* The content box's origin, which the lines are placed from. */
	left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	/* Each fragment of each line whose box is the node's. */
	for (index = first; index < end; index++) {
		line = &box->lines[index];
		pushed = 0;
		pulled = bounds_hang_pulled(line);

		/* Each actual fragment may contribute only its selected native node descendants. */
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			shift = bounds_hang_step(fragment, &pushed, &pulled);

			/* A fragment of another node's text is passed by. */
			inside = bounds_inside(fragment->box, node);
			if (!inside)
				continue;

			/* Vertical lines advance in physical y and occupy their line's physical x band. */
			length = bounds_edge_trim(fragment, node, box->vertical_inline, &shift);
			if (box->vertical_inline) {
				bounds_down(tree, box, line, fragment, node, line->left + fragment->x + shift, length, rect, found);
				continue;
			}

			/* The fragment's run, from its ascent above the baseline to its descent below. */
			x = left + line->left + fragment->x + shift;
			y = top + line->y + line->baseline + fragment->shift - fragment->ascent;

			/* An inline replaced box's piece is its margin box: the box itself is inside the margins. */
			if (fragment->box != NULL && fragment->box->kind == LAYOUT_REPLACED && fragment->box->node == node) {
				piece = fragment->box;
				bounds_add(rect, found, x + piece->margin[CSS_LEFT], y + piece->margin[CSS_TOP],
				    piece->border[CSS_LEFT] + piece->padding[CSS_LEFT] + piece->width + piece->padding[CSS_RIGHT] + piece->border[CSS_RIGHT],
				    piece->border[CSS_TOP] + piece->padding[CSS_TOP] + piece->height + piece->padding[CSS_BOTTOM] + piece->border[CSS_BOTTOM]);
				continue;
			}
			bounds_add(rect, found, x, y, length, fragment->ascent + fragment->descent);
		}
	}

	/* Succeeded: all actual line fragments were considered without creating boxes. */
	return;
}

/*
 * Unions the rectangle of a piece of a vertical line, which starts at a place along the line and is as long as length.  Across
 * the line it reaches from its font's descent to its ascent beside the line's baseline, as it is painted.
 */
static void
bounds_down(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_fragment *fragment,
	const struct dom_node *node,
	layout_unit start,
	layout_unit length,
	struct layout_rect *rect,
	int *found)
{
	const struct layout_box *piece;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit natural;
	layout_unit shown;
	int combined;
	int error;

	/* The ascent is toward the right and the line runs down, except in sideways-lr, whose lines run up. */
	x = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT] + line->y;
	y = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	if (block->vertical_inline == 2) {
		x += line->baseline + fragment->shift - fragment->ascent;
		y += block->height - start - length;
	} else {
		x += line->height - line->baseline - fragment->shift - fragment->descent;
		y += start;
	}
	width = fragment->ascent + fragment->descent;
	piece = fragment->box;

	/* An inline replaced box's piece is its margin box: the box itself is inside the margins. */
	if (piece != NULL && piece->kind == LAYOUT_REPLACED && piece->node == node) {
		x += piece->margin[CSS_LEFT];
		y += piece->margin[CSS_TOP];
		width -= piece->margin[CSS_LEFT] + piece->margin[CSS_RIGHT];
		length = piece->border[CSS_TOP] + piece->padding[CSS_TOP] + piece->height + piece->padding[CSS_BOTTOM] + piece->border[CSS_BOTTOM];
	}

	/* An inline box's side is as wide as its border box. */
	if (piece != NULL && piece->kind == LAYOUT_INLINE && (fragment->edge == 1 || fragment->edge == 2)) {
		x -= piece->border[CSS_LEFT] + piece->padding[CSS_LEFT];
		width += piece->border[CSS_LEFT] + piece->padding[CSS_LEFT] + piece->padding[CSS_RIGHT] + piece->border[CSS_RIGHT];
	}

	/* A combined text is as wide as its characters are shown, in the middle of the line's band. */
	combined = 0;
	if (piece != NULL && piece->node == node && fragment->edge == 0 && fragment->text != NULL)
		combined = layout_combines(piece);
	if (combined) {
		error = layout_combined_width(tree->text, fragment, &natural, &shown);
		if (error == 0) {
			x += (width - shown) / 2;
			width = shown;
		}
	}
	bounds_add(rect, found, x, y, width, length);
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
 * Starts the walk of a line's fragments for bounds_hang_step: how much white space hangs past the line's end in its
 * right-to-left runs.
 */
static layout_unit
bounds_hang_pulled(
	const struct layout_line *line)
{
	layout_unit pulled;
	size_t item;

	pulled = 0;
	for (item = 0; item < line->fragment_count; item++) {
		if ((line->fragments[item].level & 1) != 0)
			pulled += line->fragments[item].hang;
	}
	return pulled;
}

/*
 * Steps over the next fragment of a line, in order, and tells how far it is from its place when the white space
 * hanging past the line's end takes its whole width (as layout_text_rects places it): what hangs up to the fragment
 * (to its left, itself included) pushes it right, and what hangs after it in a right-to-left run pulls it left; its
 * own hang is counted once, so it comes off.  The fragment is then fragment->hang wider.
 */
static layout_unit
bounds_hang_step(
	const struct layout_fragment *fragment,
	layout_unit *pushed,
	layout_unit *pulled)
{
	if ((fragment->level & 1) != 0)
		*pulled -= fragment->hang;
	else
		*pushed += fragment->hang;
	return *pushed - *pulled - fragment->hang;
}

/*
 * Tells how long a fragment of a line is along it, without the margin when it is an edge of the node's own inline box
 * (its rectangles are its border box's); a margin before the edge moves *at past it.
 */
static layout_unit
bounds_edge_trim(
	const struct layout_fragment *fragment,
	const struct dom_node *node,
	int vertical,
	layout_unit *at)
{
	const struct layout_box *box;
	int rtl;

	/* Text, a replaced box, or the edge of another node's box, whose margin is inside the node's. */
	box = fragment->box;
	if ((fragment->edge != 1 && fragment->edge != 2) || box->node != node)
		return fragment->width + fragment->hang;

	/* The start edge comes first along the line, or last in a right-to-left box. */
	rtl = box->style->direction == CSS_DIRECTION_RTL;
	if ((fragment->edge == 1) == rtl)
		return fragment->width + fragment->hang - box->margin[vertical ? CSS_BOTTOM : CSS_RIGHT];
	*at += box->margin[vertical ? CSS_TOP : CSS_LEFT];
	return fragment->width + fragment->hang - box->margin[vertical ? CSS_TOP : CSS_LEFT];
}

/* Tells where a fragment of a line starts when the white space hanging past the line's end takes its whole width (bounds_hang_step). */
static layout_unit
bounds_hang_x(
	const struct layout_line *line,
	const struct layout_fragment *fragment)
{
	layout_unit pushed;
	layout_unit pulled;
	layout_unit shift;
	size_t item;

	pushed = 0;
	pulled = bounds_hang_pulled(line);
	for (item = 0; item < line->fragment_count; item++) {
		shift = bounds_hang_step(&line->fragments[item], &pushed, &pulled);
		if (&line->fragments[item] == fragment)
			return fragment->x + shift;
	}
	return fragment->x;
}

/*
 * Lists the rectangles an inline node takes (what getClientRects reports for an inline element).  An inline box
 * that paints or places something of its own (bounds_inline_boxed) takes one rectangle on each line, across its
 * pieces there and as tall as its own font (bounds_put).  Any other inline box makes no box of its own, and lists
 * what its content makes instead: each run of a text node's pieces on a line, each forced line break, each <wbr>,
 * and each such boxed inline box below it on a line.  An inline box that holds blocks also lists a rectangle for
 * each run of its blocks (bounds_split_walk), and has a box of its own when a block is right inside it.  Writes the
 * first max of them to rects, and returns how many there are, more than max when rects has too little room for them
 * all.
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
	const struct layout_box *own;
	struct layout_line_range range;
	struct bounds_memo memo;
	size_t count;
	int culled;
	int known;
	int wbr;
	int unit;

	/* A <wbr>'s own box is only a chance to break, with no place of its own. */
	if (box != NULL && box->node == node && box->kind == LAYOUT_INLINE && bounds_is_wbr(box))
		return 0;

	/* An inline box that holds blocks lists the pieces of its lines and a rectangle for each run of its blocks. */
	count = 0;
	memset(&memo, 0, sizeof(memo));
	memo.tree = tree;
	if (box != NULL && box->node == node && layout_inline_split(box)) {
		unit = bounds_split_unit(&memo, box);
		if (box->split_lead != NULL)
			bounds_part_lines(&memo, box->split_lead, node, unit ? box->split_lead : NULL, rects, max, &count);
		/* The runs of its blocks are lines of anonymous blocks, which word breaks do not cut. */
		if (unit)
			bounds_split_own(&memo, box, node, rects, max, &count, 0);
		else
			bounds_split_walk(&memo, box, node, NULL, NULL, rects, max, &count, 0);
		if (box->split_tail != NULL)
			bounds_part_lines(&memo, box->split_tail, node, unit ? box->split_tail : NULL, rects, max, &count);
		return count;
	}

	/* Whether the node lists its content's pieces rather than its lines. */
	culled = box != NULL && box->kind == LAYOUT_INLINE && box->node == node && !bounds_inline_boxed(&memo, box);
	wbr = culled && bounds_has_wbr(box);
	own = NULL;
	if (!culled && box != NULL && box->kind == LAYOUT_INLINE && box->node == node)
		own = box;

	/* The lines the node is known to be on, and then the box alone; a word break may be on a line no piece of the node is on. */
	start = NULL;
	known = 0;
	if (box != NULL && box->node == node && !wbr)
		known = layout_line_index_find(tree, box, &range);
	if (known) {
		memo.range = &range;
		bounds_line_walk(&memo, range.block, node, own, culled, wbr, rects, max, &count, 0);
		memo.range = NULL;
		start = box;
	}

	/* Otherwise the part of the box tree that holds the node's lines, in order. */
	if (!known)
		start = bounds_start(tree, box, node);
	if (start != NULL)
		bounds_line_walk(&memo, start, node, own, culled, wbr, rects, max, &count, 0);

	/* An inline box with nothing on its lines (empty, or holding only floats and positioned boxes) still has its place. */
	if (count == 0 && box != NULL && box->kind == LAYOUT_INLINE && box->node == node)
		bounds_empty_place(&memo, box, rects, max, &count);

	/* A forced break's own box is the break that ends its line. */
	if (count == 0 && box != NULL && box->kind == LAYOUT_LINE_BREAK && box->node == node)
		bounds_break_place(tree, box, rects, max, &count);

	/* Succeeded: the rectangles of the lines. */
	return count;
}

/*
 * Lists the rectangles of an inline box that has a box of its own as layout_node_line_rects does, for the inline boxes
 * of one block taken in tree order: line holds the first line the box can be on, and takes the line it was found on,
 * where the next box is looked for; item holds a piece of that line that comes before the box, and takes one that
 * comes before the next.
 */
size_t
layout_inline_line_rects(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_box *box,
	size_t *line,
	size_t *item,
	struct layout_rect *rects,
	size_t max)
{
	struct bounds_memo memo;
	size_t count;
	int hollow;

	/* The answers kept for this box, and the line to look from. */
	count = 0;
	memset(&memo, 0, sizeof(memo));
	memo.tree = tree;
	memo.from = block;
	memo.from_line = *line;
	memo.from_item = *item;

	/* Its pieces on the lines (a box with nothing in the flow and no edges has none), else its place among them. */
	hollow = bounds_hollow(box, 0);
	if (!hollow)
		bounds_line_walk(&memo, block, box->node, box, 0, 0, rects, max, &count, 0);
	if (count == 0)
		bounds_empty_place(&memo, box, rects, max, &count);
	*line = memo.from_line;
	*item = memo.from_item;

	/* Succeeded: the rectangles of its lines. */
	return count;
}

/* Tells whether an inline box has nothing in the flow and no edges. */
static int
bounds_hollow(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	int hollow;
	int side;

	/* Its edges take room on a line. */
	for (side = 0; side < 4; side++) {
		if (box->margin[side] != 0 || box->border[side] != 0 || box->padding[side] != 0)
			return 0;
	}

	/* Its children in the flow are inline boxes with nothing either. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow)
			continue;
		if (child->kind != LAYOUT_INLINE || depth > LAYOUT_DEPTH_MAX)
			return 0;
		hollow = bounds_hollow(child, depth + 1);
		if (!hollow)
			return 0;
	}

	/* Succeeded: hollow. */
	return 1;
}

/* Reports the inline advance of an inside list marker on line 0 when content follows it in the positive direction. */
static layout_unit
bounds_inside_marker_shift(
	const struct layout_tree *tree,
	const struct layout_box *holder,
	const struct layout_line *line)
{
	const struct layout_fragment *marker;
	struct layout_marker_symbol symbol;
	struct text_glyph glyph;
	int symbolic;
	layout_unit gap;
	size_t index;

	/* Only horizontal LTR or vertical inside markers shift following content forward. */
	if (holder->marker_length == 0 || !holder->style->list_style_inside)
		return 0;
	if (!holder->vertical_inline && holder->physical_style == NULL &&
	    holder->style->writing_mode == CSS_WRITING_HORIZONTAL_TB &&
	    holder->style->direction == CSS_DIRECTION_RTL)
		return 0;

	/* Finds the marker fragment belonging to the list item itself. */
	marker = NULL;
	for (index = 0; index < line->fragment_count; index++) {
		if (line->fragments[index].box == holder && line->fragments[index].text == holder->marker) {
			marker = &line->fragments[index];
			break;
		}
	}
	if (marker == NULL)
		return 0;

	/* Includes the space gap placed between the inside marker and following content. */
	gap = 0;
	if (tree != NULL && tree->text != NULL && text_glyph(tree->text, &marker->font, 0x20U, 0, &glyph) == 0)
		gap = layout_glyph_advance(tree->text, holder, &marker->font, 0x20U, &glyph);

	/* A bullet or a triangle has a room of its own. */
	if (tree != NULL && tree->text != NULL) {
		symbolic = layout_marker_symbol(tree, holder, &marker->font, &symbol);
		if (symbolic)
			gap = symbol.gap;
	}

	/* Reports the marker advance plus its trailing space. */
	return marker->width + gap;
}

/* Reports whether an ancestor's opening or closing edge on a line is a cloned continuation edge. */
static int
bounds_clone_edge(
	const struct layout_box *holder,
	size_t line_index,
	const struct layout_box *owner,
	int edge)
{
	const struct layout_line *line;
	size_t check;
	size_t item;
	int inside;

	/* Only box-decoration-break: clone repeats edges across wrapped lines. */
	if (owner->style->box_decoration_break != CSS_BOX_DECORATION_CLONE)
		return 0;

	/* A cloned opening edge follows an earlier line that already holds part of the same box. */
	if (edge == 1) {
		for (check = line_index; check > 0; check--) {
			line = &holder->lines[check - 1U];
			if (line->fragment_count == 0)
				continue;
			for (item = 0; item < line->fragment_count; item++) {
				inside = bounds_boxed_in(line->fragments[item].box, owner);
				if (inside)
					return 1;
			}
			return 0;
		}
		return 0;
	}

	/* A cloned closing edge precedes a later line that still holds part of the same box. */
	if (edge == 2) {
		for (check = line_index + 1U; check < holder->line_count; check++) {
			line = &holder->lines[check];
			if (line->fragment_count == 0)
				continue;
			for (item = 0; item < line->fragment_count; item++) {
				inside = bounds_boxed_in(line->fragments[item].box, owner);
				if (inside)
					return 1;
			}
			return 0;
		}
		return 0;
	}

	/* Any other edge kind is not a cloned boundary. */
	return 0;
}

/* Reports whether only collapsible whitespace separates the end of a fragment from an empty inline box. */
static int
bounds_collapsed_space_before(
	const struct layout_fragment *at,
	const struct layout_box *box,
	const struct layout_box *holder)
{
	const struct layout_box *walk;
	size_t pos;
	int ws;
	int collapses;
	int space;
	int has_space;

	/* Starts by checking trailing text left inside the fragment's own text box after the fragment. */
	has_space = 0;
	if (at->edge == 0 && at->box != NULL && at->box->kind == LAYOUT_TEXT &&
	    at->box->text != NULL && at->unit != SIZE_MAX) {
		ws = at->box->style->white_space;
		collapses = !css_white_space_preserves(ws);
		for (pos = at->unit + at->length; pos < at->box->text_length; pos++) {
			if (!collapses)
				return 0;
			space = text_is_space(at->box->text[pos]);
			if (!space)
				return 0;
			if (at->box->text[pos] == 0x0aU && css_white_space_breaks(ws))
				return 0;
			has_space = 1;
		}
	}

	/* Walks boxes in tree order between the fragment and the empty inline box. */
	walk = bounds_after(at->box, holder, at->edge == 1);
	while (walk != NULL && walk != box) {
		/* Floats and out-of-flow boxes do not participate in the inline break opportunity. */
		if (walk->out_of_flow || walk->floating) {
			walk = bounds_after(walk, holder, 0);
			continue;
		}

		/* Atomic inline content, replaced boxes and forced breaks are not collapsible whitespace. */
		if (walk->atomic || walk->kind == LAYOUT_REPLACED || walk->kind == LAYOUT_LINE_BREAK)
			return 0;

		/* Enters inline wrappers to inspect any whitespace or empty inline descendants. */
		if (walk->kind == LAYOUT_INLINE) {
			walk = bounds_after(walk, holder, 1);
			continue;
		}

		/* Accepts text boxes whose characters are all collapsible whitespace. */
		if (walk->kind == LAYOUT_TEXT) {
			ws = walk->style->white_space;
			collapses = !css_white_space_preserves(ws);
			for (pos = 0; pos < walk->text_length; pos++) {
				if (!collapses)
					return 0;
				space = text_is_space(walk->text[pos]);
				if (!space)
					return 0;
				if (walk->text[pos] == 0x0aU && css_white_space_breaks(ws))
					return 0;
				has_space = 1;
			}
			walk = bounds_after(walk, holder, 0);
			continue;
		}

		/* Any other box kind breaks the whitespace-only span. */
		return 0;
	}

	/* Requires reaching the target box with at least one collapsed whitespace character before it. */
	if (walk != box || !has_space)
		return 0;

	/* Succeeded: a collapsed space immediately precedes the empty inline box. */
	return 1;
}

/*
 * Lists the one empty rectangle of an inline box that has nothing on its lines, on the lines of its paragraph (those
 * the forced breaks before and after it end): where the last piece before it in tree order ends, else where the first
 * piece after it starts, else where the paragraph's line (one that holds only its forced break) starts, as tall as its
 * own font, as the line holds its strut.  With no line after the forced break before it, or no line at all, it is
 * below the lines where an empty line would start (bounds_empty_line_x), with no height.
 */
static void
bounds_empty_place(
	struct bounds_memo *memo,
	const struct layout_box *box,
	struct layout_rect *rects,
	size_t max,
	size_t *count)
{
	const struct layout_box *holder;
	const struct layout_box *up;
	const struct layout_line *line;
	const struct layout_line *at_line;
	const struct layout_fragment *fragment;
	const struct layout_fragment *at;
	const struct layout_line *after_line;
	const struct layout_fragment *after;
	const struct layout_fragment *next;
	struct layout_rect rect;
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit left;
	layout_unit top;
	layout_unit start;
	size_t looked;
	size_t skipped;
	size_t first;
	size_t last;
	size_t index;
	size_t item;
	int reordered;
	int cloned;
	int space_break;
	int outer;
	int right;
	int solid;
	int base;
	int rtl;
	int end;

	/* The block whose lines hold it. */
	for (holder = box->parent; holder != NULL && holder->kind == LAYOUT_INLINE; holder = holder->parent)
		;
	if (holder == NULL || !holder->children_inline)
		return;
	left = holder->x + holder->border[CSS_LEFT] + holder->padding[CSS_LEFT];
	top = holder->y + holder->border[CSS_TOP] + holder->padding[CSS_TOP];

	/*
	 * The last piece before it and the first after it (the closing edge of an inline box around it is after it), in
	 * the content's order: a line put in the bidirectional order holds its pieces in their visual order.  On the line
	 * of the first after it, next is the first after it that is no edge, and solid tells whether more than white
	 * space and edges follows it.
	 */
	at = NULL;
	at_line = NULL;
	after = NULL;
	after_line = NULL;
	next = NULL;
	solid = 0;
	looked = 0;
	if (memo->from == holder)
		looked = memo->from_line;
	for (index = looked; index < holder->line_count && after == NULL; index++) {
		line = &holder->lines[index];
		reordered = bounds_reordered(line);
		skipped = 0;
		if (memo->from == holder && index == looked && !reordered)
			skipped = memo->from_item;
		for (item = skipped; item < line->fragment_count && (after == NULL || reordered); item++) {
			fragment = &line->fragments[item];
			if (fragment->box == NULL || fragment->box == holder)
				continue;
			for (up = box->parent; up != holder && up != fragment->box; up = up->parent)
				;

			/* Ignores cloned opening or closing edges repeated on continuation lines of an ancestor. */
			if (up == fragment->box && (fragment->edge == 1 || fragment->edge == 2)) {
				cloned = bounds_clone_edge(holder, index, up, fragment->edge);
				if (cloned)
					continue;
			}

			if (bounds_before(box, fragment->box, holder) || (up == fragment->box && fragment->edge == 2)) {
				if (!solid)
					solid = bounds_solid(fragment);
				if (after == NULL || (reordered && bounds_fragment_before(fragment, after, holder))) {
					after = fragment;
					after_line = line;
				}
				if (fragment->edge == 0 && (next == NULL || (reordered && bounds_fragment_before(fragment, next, holder))))
					next = fragment;
			} else if (at == NULL || at_line != line || !reordered || bounds_fragment_before(at, fragment, holder)) {
				at = fragment;
				at_line = line;
			}
		}
	}

	/*
	 * Its paragraph's lines: from the one after the last line a forced break before it ends (line_count: none), to the
	 * first line a forced break after it ends (line_count: to the last line).  Pieces on other lines do not count,
	 * but for one before it in a vertical block with no line after its forced break.
	 */
	first = looked;
	last = holder->line_count;
	for (index = first; index < holder->line_count && last == holder->line_count; index++) {
		line = &holder->lines[index];
		if (line->break_box == NULL)
			continue;
		if (bounds_before(line->break_box, box, holder))
			first = index + 1U;
		else if (last == holder->line_count)
			last = index;
	}
	if (at != NULL && (size_t)(at_line - holder->lines) < first)
		at = NULL;
	if (after != NULL && ((size_t)(after_line - holder->lines) < first || (last < holder->line_count && (size_t)(after_line - holder->lines) > last))) {
		after = NULL;
		after_line = NULL;
	}

	/*
	 * The next box is looked for from its paragraph's first line, or from the line of the piece before it, and from that
	 * piece too in a line left in its order.
	 */
	if (memo->from == holder && first < holder->line_count && first > memo->from_line) {
		memo->from_line = first;
		memo->from_item = 0;
	}
	if (memo->from == holder && at != NULL) {
		memo->from_line = (size_t)(at_line - holder->lines);
		memo->from_item = 0;
		reordered = bounds_reordered(at_line);
		if (!reordered)
			memo->from_item = (size_t)(at - at_line->fragments);
	}

	/* It goes with the content before it, else with that after it (also after a trailing space that wrapped to the next line). */
	end = 1;
	space_break = 0;
	if (at != NULL && after != NULL && (size_t)(after_line - holder->lines) > (size_t)(at_line - holder->lines))
		space_break = bounds_collapsed_space_before(at, box, holder);
	if ((at == NULL || space_break) && after != NULL) {
		at = after;
		at_line = after_line;
		end = 0;
	}

	/* On a line of its paragraph with no piece: where the line's content starts, as tall as its own font. */
	memset(&rect, 0, sizeof(rect));
	if (at == NULL && first < holder->line_count) {
		line = &holder->lines[first];
		start = line->left;
		if (first == 0)
			start += bounds_inside_marker_shift(memo->tree, holder, line);
		if (holder->vertical_inline) {
			rect.x = left + line->y;
			rect.y = top + start;
			rect.width = line->height;
			bounds_list(rects, max, count, &rect);
			return;
		}
		rect.x = left + start;
		bounds_put(memo->tree, holder, line, box, &rect, rects, max, count);
		return;
	}

	/* With no horizontal line from the forced break before it on: where an empty line would start, below the lines. */
	if (at == NULL && holder->style->writing_mode == CSS_WRITING_HORIZONTAL_TB) {
		rect.x = left + bounds_empty_line_x(holder);
		rect.y = top;
		if (holder->line_count != 0)
			rect.y += holder->lines[holder->line_count - 1U].y + holder->lines[holder->line_count - 1U].height;
		bounds_list(rects, max, count, &rect);
		return;
	}

	/* With no vertical line from the forced break before it on: the next empty line's block-start and inline-start corner. */
	if (at == NULL) {
		rect.x = left;
		if (holder->line_count != 0) {
			line = &holder->lines[holder->line_count - 1U];
			if (holder->style->writing_mode == CSS_WRITING_VERTICAL_RL)
				rect.x = left + line->y;
			else
				rect.x = left + line->y + line->height;
		} else if (holder->style->writing_mode == CSS_WRITING_VERTICAL_RL) {
			rect.x = left + holder->width;
		}
		rect.y = top;
		if ((holder->style->direction == CSS_DIRECTION_RTL) !=
		    (holder->style->writing_mode == CSS_WRITING_VERTICAL_LR && holder->style->writing_sideways != 0))
			rect.y = top + holder->height;
		bounds_list(rects, max, count, &rect);
		return;
	}

	/* Where that piece starts or ends on its line (with the white space hanging past the line's end), as tall as its own font. */
	start = bounds_hang_x(at_line, at);
	if (holder->vertical_inline) {
		rect.x = left + at_line->y;
		rect.y = top + at_line->left + start + (end ? at->width + at->hang : 0);
		rect.width = at_line->height;
		bounds_list(rects, max, count, &rect);
		return;
	}
	layout_strut(memo->tree, box->style, &ascent, &descent, &above);

	/*
	 * In a line put in the bidirectional order it goes where the first piece after it on the line starts, or where the
	 * last before it ends when that one is deeper in the boxes around it (an edge counts as outside its box, whose
	 * sides go by the box's direction).  With only white space and edges after it on the line, or when the last
	 * piece before it is above the paragraph's level and the first after it that is no edge is at that level, it
	 * takes the paragraph's level: at the paragraph's end side of the run above that level the last piece before it
	 * (or the box whose end edge that is, when the box is not around it) is in, within the boxes around it.
	 */
	rtl = holder->style->direction == CSS_DIRECTION_RTL;
	right = end != rtl;
	if (bounds_reordered(at_line)) {
		base = rtl ? 1 : 0;
		for (up = box->parent; at->edge != 0 && up != holder && up != at->box; up = up->parent)
			;
		outer = at->edge == 2 && up != at->box;
		if (end && (outer || (at->edge == 0 && at->level != base)) && (after_line != at_line || !solid || (next != NULL && next->level == base))) {
			/* The end edge of a box not around it stands for that box, from the box's side the paragraph ends at. */
			for (item = (size_t)(at - at_line->fragments); outer && (rtl ? item > 0 : item + 1U < at_line->fragment_count); item = rtl ? item - 1U : item + 1U) {
				fragment = &at_line->fragments[rtl ? item - 1U : item + 1U];
				for (up = fragment->box; up != NULL && up != holder && up != at->box; up = up->parent)
					;
				if (up != at->box)
					break;
			}
			for (; at_line->fragments[item].level != base && (rtl ? item > 0 : item + 1U < at_line->fragment_count); item = rtl ? item - 1U : item + 1U) {
				fragment = &at_line->fragments[rtl ? item - 1U : item + 1U];
				for (up = box->parent; fragment->edge != 0 && up != holder && up != fragment->box; up = up->parent)
					;
				if (fragment->level == base || (fragment->edge != 0 && up == fragment->box))
					break;
			}
			at = &at_line->fragments[item];
			right = !rtl;
		} else {
			if (end && after_line == at_line && solid &&
			    !(after->edge == 1 && (after->box->style->direction == CSS_DIRECTION_RTL) != ((after->level & 1) != 0)) &&
			    bounds_shared(box, after->box, holder) >= bounds_shared(box, at->box, holder)) {
				at = after;
				end = 0;
			}
			right = end != (at->edge != 0 ? at->box->style->direction == CSS_DIRECTION_RTL : (at->level & 1) != 0);
		}
		start = bounds_hang_x(at_line, at);
	}
	rect.x = left + at_line->left + start;
	if (right)
		rect.x += at->width + at->hang;
	rect.y = top + at_line->y + at_line->baseline + bounds_empty_shift(memo->tree, holder, at_line, box) - ascent;
	rect.height = ascent + descent;
	bounds_put(memo->tree, holder, at_line, box, &rect, rects, max, count);
}

/*
 * Finds where an empty line after a block's lines would start, from its content's left: in the room the floats leave
 * the line (all the width when the layout found none), less the first line's indent at its start edge when the block
 * has no line, placed by the block's text-align, whose start and end are the right and the left in a right-to-left
 * block.
 */
static layout_unit
bounds_empty_line_x(
	const struct layout_box *block)
{
	layout_unit left;
	layout_unit room;
	layout_unit indent;
	int align;
	int rtl;

	/* The room beside the floats, its start indented. */
	rtl = block->style->direction == CSS_DIRECTION_RTL;
	left = 0;
	room = block->width;
	if (block->empty_line_set) {
		left = block->empty_line_left;
		room = block->empty_line_room;
	}
	indent = 0;
	if (block->line_count == 0)
		indent = layout_text_indent(block, 1);
	if (!rtl)
		left += indent;
	room -= indent;
	if (room < 0)
		room = 0;

	/* The alignment of a last line (an empty one is), a justified one at its start. */
	align = css_text_align_line(block->style, 1);
	if (align == CSS_TEXT_ALIGN_JUSTIFY)
		align = rtl ? CSS_TEXT_ALIGN_RIGHT : CSS_TEXT_ALIGN_LEFT;
	if (align == CSS_TEXT_ALIGN_CENTER)
		return left + room / 2;
	if (align == CSS_TEXT_ALIGN_RIGHT)
		return left + room;
	return left;
}

/*
 * Finds how far an inline box with no piece on a line has its baseline below the line's (negative: above): where the
 * nearest box around it whose text or edges the line holds stands, moved by the vertical-align of each box between as
 * the line put them (one at the line's top or bottom goes by the line), and by their relative offsets.
 */
static layout_unit
bounds_empty_shift(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_box *box)
{
	const struct layout_fragment *fragment;
	const struct layout_box *up;
	layout_unit shift;
	layout_unit dx;
	layout_unit dy;
	size_t item;
	int edge;

	/* The fragments' shifts hold the relative offsets of the boxes around them: those of the boxes between are added. */
	layout_inline_offset(box, block, &dx, &shift);
	for (up = box; up != NULL && up != block && up->kind == LAYOUT_INLINE; up = up->parent) {
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			if (fragment->box != NULL && (fragment->box == up || (fragment->box->kind == LAYOUT_TEXT && fragment->box->parent == up))) {
				layout_inline_offset(up, block, &dx, &dy);
				return shift + fragment->shift - dy;
			}
		}
		shift += layout_inline_empty_shift(tree, line, up, &edge);
		if (edge)
			break;
	}
	return shift;
}

/* Lists the rectangle of a forced break's box: that of the break ending the line it ends (bounds_line_end). */
static void
bounds_break_place(
	const struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_rect *rects,
	size_t max,
	size_t *count)
{
	const struct layout_box *holder;
	struct layout_rect rect;
	size_t index;

	/* The block whose lines it ends. */
	for (holder = box->parent; holder != NULL && holder->kind == LAYOUT_INLINE; holder = holder->parent)
		;
	if (holder == NULL || !holder->children_inline)
		return;

	/* The line it ends. */
	for (index = 0; index < holder->line_count; index++) {
		if (holder->lines[index].break_box != box)
			continue;
		bounds_line_end(tree, holder, &holder->lines[index], &rect);
		bounds_list(rects, max, count, &rect);
		return;
	}
}

/*
 * Tells whether an inline box has a box of its own on its lines: when it paints a background, a border, a shadow or
 * an outline, has margins or padding, is positioned or painted in a layer of its own, is the nearest inline box
 * around an atomic piece of its line, or holds right inside it an inline box with margins, off the baseline, or with
 * a font of another ascent or descent.
 */
static int
bounds_inline_boxed(
	struct bounds_memo *memo,
	const struct layout_box *box)
{
	const struct layout_box *child;
	const struct css_style *style;
	layout_unit ascent;
	layout_unit descent;
	layout_unit child_ascent;
	layout_unit child_descent;
	int holder;
	int measured;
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

	/* Positioned or otherwise the containing block of positioned boxes, or in a layer of its own. */
	holder = layout_contains_absolute(box);
	if (holder || box->style->opacity < 1.0f || box->style->filter_count > 0)
		return 1;

	/*
	 * An atomic piece (a replaced box or an inline block) right inside it, or an inline box with margins, off the
	 * baseline, or with a font of other ascent and descent (one of the same font has the same).
	 */
	measured = 0;
	ascent = 0;
	descent = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->out_of_flow || child->floating)
			continue;
		if (child->kind == LAYOUT_REPLACED || child->atomic)
			return 1;
		if (child->kind != LAYOUT_INLINE)
			continue;
		for (side = 0; side < 4; side++) {
			if (child->margin[side] != 0)
				return 1;
		}
		style = child->style;
		if (style->vertical_align != CSS_VALIGN_BASELINE)
			return 1;
		if (bounds_same_font(box->style, style))
			continue;
		if (!measured) {
			bounds_font(memo, box->style, &ascent, &descent);
			measured = 1;
		}
		bounds_font(memo, style, &child_ascent, &child_descent);
		if (child_ascent != ascent || child_descent != descent)
			return 1;
	}

	/* Succeeded: none, so it is culled into its content. */
	return 0;
}

/* Tells whether two styles choose the same font: the same size and size adjustment, family, weight, slant and language. */
static int
bounds_same_font(
	const struct css_style *a,
	const struct css_style *b)
{
	int index;

	if (a == b)
		return 1;
	if (a->font_size != b->font_size || a->generic_family != b->generic_family || a->font_weight != b->font_weight ||
	    a->font_italic != b->font_italic || a->language != b->language || a->family_count != b->family_count ||
	    a->family_generics != b->family_generics)
		return 0;
	if (a->font_adjust_metric != b->font_adjust_metric || a->font_adjust != b->font_adjust)
		return 0;
	if (a->font_stretch != b->font_stretch || a->font_variation_settings != b->font_variation_settings ||
	    (a->font_non_shorthand & CSS_FONT_OPTICAL_NONE) != (b->font_non_shorthand & CSS_FONT_OPTICAL_NONE))
		return 0;
	for (index = 0; index < a->family_count; index++) {
		if (a->families[index] != b->families[index])
			return 0;
	}
	return 1;
}

/* Finds the ascent and descent of a style's font (layout_strut), measured once for each font. */
static void
bounds_font(
	struct bounds_memo *memo,
	const struct css_style *style,
	layout_unit *ascent,
	layout_unit *descent)
{
	layout_unit above;
	size_t index;
	size_t slot;

	for (index = 0; index < memo->fonts && index < BOUNDS_FONTS; index++) {
		if (bounds_same_font(memo->font[index], style)) {
			*ascent = memo->ascent[index];
			*descent = memo->descent[index];
			return;
		}
	}
	layout_strut(memo->tree, style, ascent, descent, &above);
	slot = memo->fonts % BOUNDS_FONTS;
	memo->font[slot] = style;
	memo->ascent[slot] = *ascent;
	memo->descent[slot] = *descent;
	memo->fonts++;
}

/* Tells whether an inline box has a box of its own on its lines (bounds_inline_boxed), found once for each box. */
static int
bounds_boxed(
	struct bounds_memo *memo,
	const struct layout_box *box)
{
	size_t slot;

	slot = (size_t)(((uintptr_t)box >> 4) % BOUNDS_MEMO_SIZE);
	if (memo->box[slot] != box) {
		memo->boxed[slot] = (unsigned char)bounds_inline_boxed(memo, box);
		memo->box[slot] = box;
	}
	return memo->boxed[slot];
}

/* Finds what a piece of a culled node's line is listed as: the outermost boxed inline box around it below the node, else the piece's own box. */
static const struct layout_box *
bounds_unit(
	struct bounds_memo *memo,
	const struct layout_box *piece,
	const struct dom_node *node)
{
	const struct layout_box *up;
	const struct layout_box *unit;

	/* The boxes between the piece and the node's own. */
	unit = piece;
	for (up = piece->parent; up != NULL && up->kind == LAYOUT_INLINE && up->node != node; up = up->parent) {
		if (bounds_boxed(memo, up) || (up->split_of != NULL && bounds_split_unit(memo, up->split_of)))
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
	layout_unit pushed;
	layout_unit pulled;
	layout_unit x;
	size_t item;
	int seen;

	/*
	 * Where the line's pieces end (the list marker is not one of them), on the left for a right-to-left block, past
	 * the white space hanging past the line's end.
	 */
	left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	end = 0;
	seen = 0;
	pushed = 0;
	pulled = bounds_hang_pulled(line);
	for (item = 0; item < line->fragment_count; item++) {
		fragment = &line->fragments[item];
		x = fragment->x + bounds_hang_step(fragment, &pushed, &pulled);
		if (fragment->box == block)
			continue;
		if (block->style->direction == CSS_DIRECTION_RTL) {
			if (!seen || x < end)
				end = x;
		} else if (!seen || x + fragment->width + fragment->hang > end) {
			end = x + fragment->width + fragment->hang;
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

/*
 * Tells whether a box is an inline box laid out as a block because it holds blocks: its lines are in the anonymous
 * blocks among its children.  The root, a float, a positioned box and a flex or grid item are blocks of their own.
 */
int
layout_inline_split(
	const struct layout_box *box)
{
	int display;

	if (box->kind != LAYOUT_BLOCK || box->style->display != CSS_DISPLAY_INLINE || box->atomic || box->floating || box->out_of_flow)
		return 0;
	if (box->parent == NULL)
		return 0;
	display = box->parent->style->display;
	return display != CSS_DISPLAY_FLEX && display != CSS_DISPLAY_INLINE_FLEX && display != CSS_DISPLAY_GRID && display != CSS_DISPLAY_INLINE_GRID;
}

/*
 * Adds a rectangle of a line to the list.  A boxed inline box's rectangle (band) is as tall as its own font's ascent
 * and descent with its padding and border, at its own baseline, whatever its content reaches.
 */
static void
bounds_put(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_box *band,
	struct layout_rect *rect,
	struct layout_rect *rects,
	size_t max,
	size_t *count)
{
	const struct layout_fragment *fragment;
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit shift;
	size_t item;
	int pass;
	int seen;

	/*
	 * The baseline the box is on: that of its text, else of its edges, else the one the line painted it on, else the
	 * one the boxes around it give it (each moved by the relative offsets of the box and the inline boxes around it, as
	 * its pieces are).
	 */
	seen = 0;
	shift = 0;
	if (band != NULL && layout_inline_split(band))
		band = bounds_line_part(line, band);
	if (band != NULL && (band->kind == LAYOUT_INLINE || layout_inline_split(band)) && !block->vertical_inline) {
		for (pass = 0; pass < 2 && !seen; pass++) {
			for (item = 0; item < line->fragment_count && !seen; item++) {
				fragment = &line->fragments[item];
				if (fragment->box == NULL)
					continue;
				if (pass == 0 ? fragment->box->kind == LAYOUT_TEXT && fragment->box->parent == band : fragment->box == band) {
					shift = fragment->shift;
					seen = 1;
				}
			}
		}
		for (item = 0; item < line->decoration_count && !seen; item++) {
			if (line->decorations[item].box == band) {
				shift = line->decorations[item].shift;
				seen = 1;
			}
		}
		if (!seen)
			shift = bounds_empty_shift(tree, block, line, band);
		layout_strut(tree, band->style, &ascent, &descent, &above);
		rect->y = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP] + line->y + line->baseline + shift - ascent -
		    band->border[CSS_TOP] - band->padding[CSS_TOP];
		rect->height = band->border[CSS_TOP] + band->padding[CSS_TOP] + ascent + descent + band->padding[CSS_BOTTOM] + band->border[CSS_BOTTOM];
	}
	bounds_list(rects, max, count, rect);
}

/* Counts a rectangle of the list, and writes it to rects while they have room for it. */
static void
bounds_list(
	struct layout_rect *rects,
	size_t max,
	size_t *count,
	const struct layout_rect *rect)
{
	if (*count < max)
		rects[*count] = *rect;
	(*count)++;
}

/* Tells whether a box is a <wbr>'s. */
static int
bounds_is_wbr(
	const struct layout_box *box)
{
	const struct dom_element *element;

	if (box->node == NULL || box->node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)box->node;
	return element->ns == DOM_NS_HTML && element->tag == DOM_TAG_WBR;
}

/* Tells whether a box or one below it is a <wbr>'s (walked in tree order without recursion; a text box is none). */
static int
bounds_has_wbr(
	const struct layout_box *box)
{
	const struct layout_box *walk;

	walk = box;
	for (;;) {
		if (walk->kind != LAYOUT_TEXT && bounds_is_wbr(walk))
			return 1;
		if (walk->first_child != NULL) {
			walk = walk->first_child;
			continue;
		}
		while (walk != box && walk->next == NULL)
			walk = walk->parent;
		if (walk == box)
			return 0;
		walk = walk->next;
	}
}

/*
 * Tells whether a piece of a block's line comes before another in the content's order, whatever their order on the
 * line: by the tree order of their boxes and their places in the same text, an inline box's start edge before what it
 * holds and its end edge after.
 */
static int
bounds_fragment_before(
	const struct layout_fragment *a,
	const struct layout_fragment *b,
	const struct layout_box *block)
{
	const struct layout_box *up;

	if (a->box == b->box)
		return a->edge != b->edge ? a->edge < b->edge : a->source < b->source;
	for (up = b->box; a->edge != 0 && up != NULL && up != block && up != a->box; up = up->parent)
		;
	if (a->edge != 0 && up == a->box)
		return a->edge == 1;
	for (up = a->box; b->edge != 0 && up != NULL && up != block && up != b->box; up = up->parent)
		;
	if (b->edge != 0 && up == b->box)
		return b->edge == 2;
	return bounds_before(a->box, b->box, block);
}

/* Tells whether a line was put in the bidirectional order: some piece of it has a level other than 0 (otherwise its order is the content's). */
static int
bounds_reordered(
	const struct layout_line *line)
{
	size_t item;

	for (item = 0; item < line->fragment_count; item++) {
		if (line->fragments[item].level != 0)
			return 1;
	}
	return 0;
}

/* Tells how deep in a block the innermost inline box around both a box and another is (0: none, only the block). */
static int
bounds_shared(
	const struct layout_box *box,
	const struct layout_box *other,
	const struct layout_box *block)
{
	const struct layout_box *up;
	const struct layout_box *walk;
	int depth;

	for (up = box->parent; up != NULL && up != block; up = up->parent) {
		for (walk = other->parent; walk != NULL && walk != block && walk != up; walk = walk->parent)
			;
		if (walk == up)
			break;
	}
	depth = 0;
	for (; up != NULL && up != block; up = up->parent)
		depth++;
	return depth;
}

/* Tells whether a piece of a line is more than white space and an inline box's edge. */
static int
bounds_solid(
	const struct layout_fragment *fragment)
{
	size_t index;

	if (fragment->edge != 0)
		return 0;
	for (index = 0; fragment->text != NULL && index < fragment->length; index++) {
		if (fragment->text[index] != ' ' && fragment->text[index] != '\t' && fragment->text[index] != '\n' && fragment->text[index] != '\f' && fragment->text[index] != '\r')
			return 1;
	}
	return fragment->text == NULL;
}

/*
 * Tells whether a box comes before another in tree order inside a block (the block itself comes before all its
 * content).  Walks from the two towards each other, so it takes as long as they are apart.
 */
static int
bounds_before(
	const struct layout_box *a,
	const struct layout_box *b,
	const struct layout_box *block)
{
	const struct layout_box *x;
	const struct layout_box *y;
	int deep_a;
	int deep_b;

	if (a == b)
		return 0;

	/* The two at the same depth: one is inside the other when they meet. */
	deep_a = 0;
	for (x = a; x != NULL && x != block; x = x->parent)
		deep_a++;
	deep_b = 0;
	for (y = b; y != NULL && y != block; y = y->parent)
		deep_b++;
	for (x = a; deep_a > deep_b; deep_a--)
		x = x->parent;
	for (y = b; deep_b > deep_a; deep_b--)
		y = y->parent;
	if (x == NULL || y == NULL)
		return 0;
	if (x == y)
		return x == a;

	/* Their outermost boxes that are siblings, in the order their siblings put them. */
	while (x->parent != y->parent) {
		if (x->parent == NULL || y->parent == NULL)
			return 0;
		x = x->parent;
		y = y->parent;
	}
	for (a = x->next, b = y->next;; a = a->next, b = b->next) {
		if (a == y)
			return 1;
		if (b == x || a == NULL)
			return 0;
		if (b == NULL)
			return 1;
	}
}

/*
 * Finds the box after a box in tree order inside a block's inline content (into: its first child first, unless it
 * is a piece of its own, or a float or a positioned box), or NULL at the block's end.
 */
static const struct layout_box *
bounds_after(
	const struct layout_box *box,
	const struct layout_box *block,
	int into)
{
	if (into && box->first_child != NULL && box->kind == LAYOUT_INLINE && !box->atomic && !box->floating && !box->out_of_flow)
		return box->first_child;
	for (; box != NULL && box != block; box = box->parent) {
		if (box->next != NULL)
			return box->next;
	}
	return NULL;
}

/*
 * Lists the <wbr> elements of a culled node between two pieces of a line (from the box after from, or the block's
 * start when from is the block, up to to, or to the block's end when to is NULL): each empty, where the piece at ends
 * (end) or starts.  Lists none when to is not after from (pieces of one box, or a line reordered for its direction).
 * Returns how many there are.
 */
static int
bounds_wbr_between(
	struct bounds_memo *memo,
	const struct layout_box *block,
	const struct layout_line *line,
	const struct dom_node *node,
	const struct layout_box *from,
	const struct layout_box *to,
	const struct layout_fragment *at,
	int end,
	struct layout_rect *rects,
	size_t max,
	size_t *count)
{
	const struct layout_tree *tree;
	const struct layout_box *walk;
	struct layout_rect rect;
	layout_unit ascent;
	layout_unit descent;
	layout_unit above;
	layout_unit x;
	int pass;
	int found;

	tree = memo->tree;
	if (from == to || (to != NULL && !bounds_before(from, to, block)))
		return 0;
	found = 0;
	for (pass = 0; pass < 2; pass++) {
		for (walk = from == block ? block->first_child : bounds_after(from, block, 0); walk != NULL && walk != to; walk = bounds_after(walk, block, 1)) {
			if (!bounds_is_wbr(walk) || !dom_is_inclusive_ancestor(node, walk->node) || bounds_unit(memo, walk, node) != walk)
				continue;
			if (pass == 0) {
				found++;
				continue;
			}
			x = bounds_hang_x(line, at) + (end ? at->width + at->hang : 0);
			if (block->vertical_inline) {
				rect.x = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT] + line->y;
				rect.y = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP] + line->left + x;
				rect.width = line->height;
				rect.height = 0;
			} else {
				layout_strut(tree, walk->style, &ascent, &descent, &above);
				rect.x = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT] + line->left + x;
				rect.y = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP] + line->y + line->baseline + at->shift - ascent;
				rect.width = 0;
				rect.height = ascent + descent;
			}
			bounds_list(rects, max, count, &rect);
		}
		if (walk != to || found == 0)
			return 0;
		if (rects == NULL)
			return found;
	}
	return found;
}

/*
 * Tells whether an inline box laid out as a block because it holds blocks has a box of its own on its lines: when a
 * block is right inside it (not only inside an inline box inside it), or it has one for what it paints or places.
 */
static int
bounds_split_unit(
	struct bounds_memo *memo,
	const struct layout_box *box)
{
	const struct layout_box *child;

	for (child = box->first_child; child != NULL; child = child->next) {
		if (!child->floating && !child->out_of_flow && child->kind != LAYOUT_ANONYMOUS_BLOCK && !layout_inline_split(child))
			return 1;
	}
	if (box->split_lead != NULL && bounds_boxed(memo, box->split_lead))
		return 1;
	if (box->split_tail != NULL && bounds_boxed(memo, box->split_tail))
		return 1;
	return bounds_boxed(memo, box);
}

/* Adds the rectangles of a part of a cut box on the lines it is on. */
static void
bounds_part_lines(
	struct bounds_memo *memo,
	const struct layout_box *part,
	const struct dom_node *node,
	const struct layout_box *own,
	struct layout_rect *rects,
	size_t max,
	size_t *count)
{
	const struct layout_box *holder;

	for (holder = part->parent; holder != NULL && holder->kind == LAYOUT_INLINE; holder = holder->parent)
		;
	if (holder != NULL)
		bounds_line_walk(memo, holder, node, own, own == NULL, 0, rects, max, count, 0);
}

/* Returns the part of a cut box that a line holds, else the box itself. */
static const struct layout_box *
bounds_line_part(
	const struct layout_line *line,
	const struct layout_box *split)
{
	const struct layout_box *up;
	size_t item;

	for (item = 0; item < line->fragment_count; item++) {
		for (up = line->fragments[item].box; up != NULL && (up->kind == LAYOUT_INLINE || up->kind == LAYOUT_TEXT); up = up->parent) {
			if (up->split_of == split)
				return up;
		}
	}
	return split;
}

/*
 * Adds the rectangles of an inline box that holds blocks and has a box of its own: one on each of its lines, one for
 * each run of its blocks, and an empty one on each line around a run that has nothing of it.
 */
static void
bounds_split_own(
	struct bounds_memo *memo,
	const struct layout_box *box,
	const struct dom_node *node,
	struct layout_rect *rects,
	size_t max,
	size_t *count,
	int depth)
{
	struct bounds_gap gap;

	memset(&gap, 0, sizeof(gap));
	gap.open = box->split_lead == NULL;
	bounds_split_walk(memo, box, node, box, &gap, rects, max, count, depth);
	if (gap.open && gap.ran && box->split_tail == NULL)
		bounds_list(rects, max, count, &gap.end);
}

/* Lists a run of blocks, and notes that no line of the boxed inline box around it has come after it yet. */
static void
bounds_run(
	struct layout_rect *rects,
	size_t max,
	size_t *count,
	const struct layout_rect *run,
	struct bounds_gap *gap)
{
	bounds_list(rects, max, count, run);
	if (gap == NULL)
		return;
	gap->open = 1;
	gap->ran = 1;
	gap->end.x = run->x;
	gap->end.y = run->y + run->height;
	gap->end.width = 0;
	gap->end.height = 0;
}

/*
 * Adds the rectangles of an inline box laid out as a block because it holds blocks: those of the lines of its
 * anonymous blocks (as own's when it is not NULL, else as a culled node's), and one for each run of its blocks, as
 * wide as its content and from the first one's border box to the last one's.  Below a culled node, an inline box
 * that holds blocks and has a box of its own lists its rectangles as one unit (bounds_split_own).
 */
static void
bounds_split_walk(
	struct bounds_memo *memo,
	const struct layout_box *box,
	const struct dom_node *node,
	const struct layout_box *own,
	struct bounds_gap *gap,
	struct layout_rect *rects,
	size_t max,
	size_t *count,
	int depth)
{
	const struct layout_box *child;
	struct layout_rect empty;
	struct layout_rect run;
	layout_unit bottom;
	layout_unit top;
	int found;

	if (depth > LAYOUT_DEPTH_MAX)
		return;
	found = 0;
	memset(&run, 0, sizeof(run));
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->floating || child->out_of_flow)
			continue;
		if (child->kind == LAYOUT_ANONYMOUS_BLOCK || layout_inline_split(child)) {
			if (found)
				bounds_run(rects, max, count, &run, gap);
			found = 0;
			if (child->kind == LAYOUT_ANONYMOUS_BLOCK) {
				bounds_line_walk(memo, child, node, own, own == NULL, 0, rects, max, count, depth + 1);
				if (gap != NULL && child->line_count > 0)
					gap->open = 0;
			} else if (own == NULL && bounds_split_unit(memo, child)) {
				bounds_split_own(memo, child, node, rects, max, count, depth + 1);
			} else {
				bounds_split_walk(memo, child, node, own, gap, rects, max, count, depth + 1);
			}
			continue;
		}
		top = child->y;
		bottom = child->y + child->border[CSS_TOP] + child->padding[CSS_TOP] + child->height + child->padding[CSS_BOTTOM] + child->border[CSS_BOTTOM];
		if (!found) {
			run.x = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
			run.width = box->width;
			run.y = top;
			run.height = bottom - top;
			found = 1;
			if (gap != NULL && gap->open) {
				empty.x = run.x;
				empty.y = top;
				empty.width = 0;
				empty.height = 0;
				bounds_list(rects, max, count, &empty);
			}
			continue;
		}
		if (top < run.y) {
			run.height += run.y - top;
			run.y = top;
		}
		if (bottom > run.y + run.height)
			run.height = bottom - run.y;
	}
	if (found)
		bounds_run(rects, max, count, &run, gap);
}

/* Adds the rectangles of a block's lines, and of the blocks below it. */
static void
bounds_line_walk(
	struct bounds_memo *memo,
	const struct layout_box *box,
	const struct dom_node *node,
	const struct layout_box *own,
	int culled,
	int wbr,
	struct layout_rect *rects,
	size_t max,
	size_t *count,
	int depth)
{
	const struct layout_tree *tree;
	const struct layout_box *child;
	const struct layout_box *unit;
	const struct layout_box *previous;
	const struct layout_box *last;
	const struct layout_box *to;
	const struct layout_line *line;
	const struct layout_line *ahead;
	const struct layout_fragment *fragment;
	const struct layout_fragment *at;
	struct layout_rect rect;
	layout_unit left;
	layout_unit top;
	layout_unit x;
	layout_unit y;
	layout_unit shift;
	layout_unit pushed;
	layout_unit pulled;
	layout_unit length;
	size_t looked;
	size_t lower;
	size_t end;
	size_t index;
	size_t item;
	size_t next;
	int found;
	int inside;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;
	tree = memo->tree;

	/* Each line of a block of lines gives the union of its fragments of the node, or of each run of one unit's. */
	if (box->children_inline) {
		left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
		top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
		looked = 0;
		if (memo->from == box)
			looked = memo->from_line;
		end = box->line_count;
		if (memo->range != NULL) {
			looked = memo->range->first;
			end = memo->range->end;
		}
		for (index = looked; index < end; index++) {
			line = &box->lines[index];
			found = 0;
			previous = NULL;
			last = index == 0 ? box : NULL;
			at = NULL;
			if (wbr && index > 0 && box->lines[index - 1U].break_box != NULL && box->lines[index - 1U].break_box->kind == LAYOUT_LINE_BREAK)
				last = box->lines[index - 1U].break_box;
			memset(&rect, 0, sizeof(rect));
			pushed = 0;
			pulled = bounds_hang_pulled(line);
			for (item = 0; item < line->fragment_count; item++) {
				fragment = &line->fragments[item];
				shift = bounds_hang_step(fragment, &pushed, &pulled);

				/* The word breaks of a culled node between this piece and the one before end the run before them. */
				if (wbr && fragment->box != NULL && fragment->box != box && fragment->edge == 0) {
					if (last != NULL && bounds_wbr_between(memo, box, line, node, last, fragment->box, at != NULL ? at : fragment, at != NULL, NULL, 0, count) > 0) {
						if (found != 0)
							bounds_put(tree, box, line, previous, &rect, rects, max, count);
						found = 0;
						previous = NULL;
						memset(&rect, 0, sizeof(rect));
						(void)bounds_wbr_between(memo, box, line, node, last, fragment->box, at != NULL ? at : fragment, at != NULL, rects, max, count);
					}
					last = fragment->box;
					at = fragment;
				}

				inside = bounds_inside(fragment->box, node);
				if (!inside && own != NULL)
					inside = bounds_boxed_in(fragment->box, own);
				if (!inside)
					continue;

				/* A culled node starts a rectangle where another unit's pieces start. */
				unit = culled ? bounds_unit(memo, fragment->box, node) : NULL;
				if (unit != previous && found != 0) {
					bounds_put(tree, box, line, previous, &rect, rects, max, count);
					found = 0;
					memset(&rect, 0, sizeof(rect));
				}
				previous = unit;
				length = bounds_edge_trim(fragment, node, box->vertical_inline, &shift);
				if (box->vertical_inline) {
					bounds_down(tree, box, line, fragment, node, line->left + fragment->x + shift, length, &rect, &found);
					continue;
				}
				x = left + line->left + fragment->x + shift;
				y = top + line->y + line->baseline + fragment->shift - fragment->ascent;
				bounds_add(&rect, &found, x, y, length, fragment->ascent + fragment->descent);
			}

			/*
			 * The next box is looked for from before the first line found: one inside this box can precede its first piece
			 * (an empty one before a forced break, or left at the end of a line), so from the nearest line before with a
			 * piece.  Past the last line found nothing more follows.
			 */
			if (memo->from == box) {
				if (found != 0 && *count == 0) {
					for (lower = index; lower > memo->from_line; lower--) {
						if (box->lines[lower - 1U].fragment_count != 0)
							break;
					}
					if (lower > memo->from_line) {
						memo->from_line = lower - 1U;
						memo->from_item = 0;
					}
				} else if (found == 0 && *count != 0 && line->fragment_count != 0) {
					return;
				}
			}

			if (found != 0)
				bounds_put(tree, box, line, culled ? previous : own, &rect, rects, max, count);

			/* The word breaks of a culled node after the line's last piece, up to the next line's first or the line's break. */
			if (wbr && last != NULL && at != NULL) {
				to = NULL;
				if (line->break_box != NULL && line->break_box->kind == LAYOUT_LINE_BREAK) {
					to = line->break_box;
				} else {
					for (next = index + 1U; next < box->line_count && to == NULL; next++) {
						ahead = &box->lines[next];
						for (item = 0; item < ahead->fragment_count && to == NULL; item++) {
							if (ahead->fragments[item].box != NULL && ahead->fragments[item].box != box && ahead->fragments[item].edge == 0)
								to = ahead->fragments[item].box;
						}
					}
				}
				(void)bounds_wbr_between(memo, box, line, node, last, to, at, 1, rects, max, count);
			}

			/* A culled node lists the forced break of its own that ends the line. */
			if (culled && line->break_box != NULL && line->break_box->node != NULL &&
			    dom_is_inclusive_ancestor(node, line->break_box->node) && bounds_unit(memo, line->break_box, node) == line->break_box) {
				bounds_line_end(tree, box, line, &rect);
				bounds_list(rects, max, count, &rect);
			}
		}
	}

	/* An inline box looked for in its own block has all its pieces in that block's lines. */
	if (memo->from == box || memo->range != NULL)
		return;

	/* The blocks below, which may hold more lines of the node: not an atomic piece, which is one piece of its line, nor a float or a positioned box. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->atomic || child->floating || child->out_of_flow)
			continue;
		bounds_line_walk(memo, child, node, own, culled, wbr, rects, max, count, depth + 1);
	}
}
