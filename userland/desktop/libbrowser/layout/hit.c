/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Hit testing: the box under a point of the laid out page.
 *
 * A point on a line's fragment hits the text box the fragment was cut
 * from; a point on no text hits the topmost block around it (a click's
 * target and the link under a point are found this way).  The layers
 * (the positioned boxes, and the blocks under an opacity below one) are
 * searched first, the one painted last first (layout_stacking_order; a
 * context with negative layers has a background turn and a content turn,
 * searched in the order they are painted in), then
 * the normal flow, then the layers painted below it; a layer is searched
 * only inside the clips it is painted in.  Blocks are searched by painting
 * phase as in the normal flow: the in-flow blocks, then the floats over them,
 * then the inline blocks and the flex or grid items over both, a later box
 * over an earlier one of its phase, the content that overflows a block
 * included; a layered box is searched only in its own layer.  A box with
 * pointer-events: none or visibility: hidden is never the one hit (what is
 * under it is), though its descendants may be.  While a view transition is
 * shown, the boxes it captured (and what is in them) are painted only by its
 * images, so they are not hit where they stand; the images are.  A block that clips its
 * overflow has its content hit only inside its padding box (its border is
 * the box's own).  A fragment moved by relatively
 * positioned inline boxes is hit where it is painted.
 *
 * So that a point is not searched for in every box, each block keeps how far up
 * and down a point can hit it and what is searched with it (hit_reach_box), and
 * a search passes over a block whose reach the point is outside.  The reaches
 * are made only once a tree has been searched more than once as it stands, and
 * are forgotten whenever a box moves (layout_tree.hit_serial).  A reach may be
 * wider than it need be: that only makes a search look at more boxes.  With
 * BROWSER_LAYOUT_HIT_CHECK=1 in the environment, each search is made again
 * without the reaches and the process stops when the two differ.
 */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "base/base.h"
#include "base/thread.h"
#include "layout/layout.h"
#include "vector/vec-flatten.h"
#include "userland/desktop/portable.h"

#if defined(__clang__) && __GCC_ATOMIC_LLONG_LOCK_FREE != 2
/*
 * Where an 8-byte atomic is not lock-free (i386), the C library's runtime
 * serializes the reach serials under a lock.  Clang notes that such an
 * operation is slower than a lock-free one, which that target accepts.  The
 * serials stay within this process.
 */
#pragma clang diagnostic ignored "-Watomic-alignment"
#endif

/* What a search looks for: text only, or text and then the topmost block. */
#define HIT_TEXT	0
#define HIT_ANY		1

/* The kinds of box a list gathers apart, in the order they are listed: the one painted last first. */
#define LIST_TEXT	0
#define LIST_ATOMIC	1
#define LIST_FLOAT	2
#define LIST_BLOCK	3
#define LIST_KINDS	4

/* The farthest a point is put back from a transform's origin (layout units; half of what one counts). */
#define HIT_REACH_MAX	1073741824.0f

/*
 * The topmost box under a point found so far in each painting phase of a
 * flow: in-flow blocks paint first, floats over them, and inline blocks and
 * flex or grid items (painted as a whole with the inline content) last.
 */
struct hit_flow {
	const struct layout_box *block;
	const struct layout_box *floated;
	const struct layout_box *atomic;
};

/*
 * A question of whether something is painted over a box: the box, the rectangle asked about (edges left, top,
 * right, bottom in layout units), whether the walk has passed the box in the order of its layer, and the answer.
 */
struct hit_cover {
	const struct layout_box *target;
	const struct layout_tree *tree;
	double rect[4];
	int passed;
	int covered;
};

/* An item of a flex or grid container and its place among the children, to sort the items in the order they paint. */
struct hit_slot {
	const struct layout_box *box;
	size_t index;
};

/* The lines of a block whose bands hold a point, from the first to past the last: found once for the turns of the boxes in the block. */
struct hit_band {
	const struct layout_box *block;
	layout_unit x;
	layout_unit y;
	size_t from;
	size_t to;
};

/*
 * The number of the reaches made last, in the whole process.  A tree takes a new one each time it makes its reaches, so
 * that a box kept from before a box moved, or carried over from another tree, does not have the number its tree has.  It
 * only grows; the first number given is 2, as 0 and 1 mean a tree without reaches, and 64 bits are not gone round.
 */
static uint64_t hit_reach_serial = 1;

/* Whether a search is checked against one without the reaches: read from the environment once, at the first search. */
static int hit_check;
static struct wb_once hit_check_once = WB_ONCE_INIT;

static void hit_check_read(void *argument);
static const struct layout_box *hit_search(const struct layout_tree *tree, layout_unit x, layout_unit y, int what);

static void hit_reach_keep(const struct layout_tree *tree);
static void hit_reach_box(struct layout_tree *tree, struct layout_box *box, uint64_t serial, int mapped, int depth, layout_unit *top, layout_unit *bottom);
static void hit_reach_add(int64_t from, int64_t to, layout_unit *top, layout_unit *bottom);
static void hit_line_reach(const struct layout_box *box, const struct layout_line *line, layout_unit *low, layout_unit *high);
static int hit_far(const struct layout_tree *tree, const struct layout_box *box, layout_unit y);
static int hit_unscale(const struct layout_box *box, layout_unit *x, layout_unit *y);
static int hit_into(const struct layout_box *box, const struct layout_box *top, layout_unit *x, layout_unit *y);
static const struct layout_box *hit_box(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth);
static const struct layout_box *hit_block(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth);
static void hit_flow_block(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, struct hit_flow *flow);
static void hit_flow_inline(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *box, layout_unit x, layout_unit y, int depth, struct hit_flow *flow);
static int hit_is_items(const struct layout_box *box);
static const struct layout_box *hit_items(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, int text);
static const struct layout_box *hit_items_unsorted(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, int text);
static int hit_item(const struct layout_tree *tree, const struct layout_box *item, layout_unit x, layout_unit y, int depth, int text, const struct layout_box **found);
static int hit_slot_compare(const void *first, const void *second);
static int hit_line_across(const struct layout_box *box, const struct layout_line *line, layout_unit left, layout_unit top, layout_unit x, layout_unit y, layout_unit *across);
static void hit_band_range(const struct layout_box *block, layout_unit x, layout_unit y, struct hit_band *hint, size_t *from, size_t *to);
static const struct layout_box *hit_lines(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, const struct layout_line **at_line, const struct layout_fragment **at_fragment, const struct layout_box *only, size_t from, size_t to);
static const struct layout_box *hit_replaced_turn(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y);
static const struct layout_box *hit_inline_turn(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int what, struct hit_band *hint);
static const struct layout_box *hit_line_layer(const struct layout_box *piece, const struct layout_box *block);
static int hit_list_inline_turn(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, struct wb_vector *boxes, struct hit_band *hint);
static const struct layout_box *hit_in(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int what);
static const struct layout_box *hit_turn(const struct layout_tree *tree, const struct layout_stack_entry *turn, layout_unit x, layout_unit y, int what, struct hit_band *hint);
static const struct layout_box *hit_any(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, const struct layout_box **block);
static const struct layout_box *hit_any_flow(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, struct hit_flow *flow);
static const struct layout_box *hit_any_inline(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *box, layout_unit x, layout_unit y, int depth, struct hit_flow *flow);
static const struct layout_box *hit_any_items(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, struct hit_flow *flow);
static int hit_item_covers(const struct layout_tree *tree, const struct layout_box *item, layout_unit x, layout_unit y);
static const struct layout_box *hit_inline_floats(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *box, layout_unit x, layout_unit y, int depth);
static const struct layout_box *hit_ordered(const struct layout_tree *tree, layout_unit x, layout_unit y, int what);
static int hit_target(const struct layout_tree *tree, const struct layout_box *box);
static int hit_captured(const struct layout_tree *tree, const struct layout_box *box);
static int hit_unclipped(const struct layout_tree *tree, const struct layout_box *layer, layout_unit x, layout_unit y);
static int hit_clipped_out(const struct layout_box *box, layout_unit x, layout_unit y);
static int hit_inside(const struct layout_box *box, layout_unit x, layout_unit y);
static int hit_clip_path_out(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y);
static int hit_shape_out(const struct layout_clip_shape *shape, layout_unit origin_x, layout_unit origin_y, layout_unit x, layout_unit y);
static int hit_outline_out(const struct layout_tree *tree, const struct layout_box *box, float x, float y);
static int hit_inline_clip_out(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *from, layout_unit x, layout_unit y, int whole);
static int hit_piece_holds(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *piece, layout_unit x, layout_unit y);
static int hit_inline_reach(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, const struct layout_box *node, layout_unit *top, layout_unit *bottom);
static int hit_inline_holds(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, const struct layout_fragment *fragment, const struct layout_box *node, layout_unit x, layout_unit y);
static const struct layout_box *hit_inline_behind(const struct layout_tree *tree, const struct layout_box *block, const struct layout_line *line, const struct layout_fragment *fragment, layout_unit x, layout_unit y, const struct layout_box *stop);
static int list_element(const struct layout_box *box, struct wb_vector *elements);
static int list_ordered(const struct layout_tree *tree, layout_unit x, layout_unit y, struct wb_vector *boxes);
static int list_turn(const struct layout_tree *tree, const struct layout_stack_entry *turn, layout_unit x, layout_unit y, struct wb_vector *boxes, struct hit_band *hint);
static int list_unit(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, int skip, struct wb_vector *boxes);
static int list_walk(const struct layout_tree *tree, const struct layout_box *box, layout_unit x, layout_unit y, int depth, int skip, struct wb_vector *parts);
static int list_walk_inline(const struct layout_tree *tree, const struct layout_box *block, const struct layout_box *box, layout_unit x, layout_unit y, int depth, struct wb_vector *parts);
static void list_sort_items(struct wb_vector *items, size_t first);
static void cover_walk(struct hit_cover *cover, const struct layout_box *box, const struct layout_box *top, const double clip[4], int depth);
static void cover_lines(struct hit_cover *cover, const struct layout_box *block, const struct layout_box *only, const double clip[4]);
static void cover_turn(struct hit_cover *cover, const struct layout_stack_entry *turn);
static int cover_within(const struct hit_cover *cover, const struct layout_box *box);
static int cover_hidden(const struct layout_box *box);
static int cover_meets(const struct hit_cover *cover, const struct layout_box *box, const double edges[4], const double clip[4]);
static void cover_map(const struct layout_box *box, double edges[4]);
static void cover_clip(const struct layout_box *box, double clip[4]);

/*
 * Finds the box of the text under a point in document coordinates (layout
 * units); NULL when the point is on no text.
 */
const struct layout_box *
layout_hit(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *found;

	/* An empty page has nothing to hit. */
	if (tree->root == NULL)
		return NULL;

	/* Searches the layers from the top. */
	found = hit_ordered(tree, x, y, HIT_TEXT);

	/* Reports the box, or NULL. */
	return found;
}

/* Gives the box of the element a ::backdrop box is drawn for (the box after it), or the box itself when it is no ::backdrop. */
static const struct layout_box *
hit_backdrop_owner(
	const struct layout_box *box)
{
	if (box != NULL && box->pseudo == CSS_PSEUDO_ELEMENT_BACKDROP && box->next != NULL)
		return box->next;
	return box;
}

/*
 * Gives the element a box stands for by itself: its own, or that of display: contents whose ::before or ::after it is.
 * NULL for a text, an anonymous block or another generated box, which stands for the element around it.
 */
static struct dom_node *
hit_element(
	const struct layout_box *box)
{
	if (box->contents_of != NULL)
		return &box->contents_of->node;
	if (box->node != NULL && box->node_element)
		return box->node;
	return NULL;
}

/*
 * Finds the DOM node under a point in document coordinates (layout
 * units): the text there, or else the topmost block whose border box holds
 * the point (NULL outside the root's box).  A click's target is this
 * node's element.
 */
struct dom_node *
layout_hit_node(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *found;

	/* The text under the point, or the topmost block around it, from the top layer down. */
	found = NULL;
	if (tree->root != NULL)
		found = hit_ordered(tree, x, y, HIT_ANY);

	/* A ::backdrop stands for its element (the box after it); an anonymous block for its parent's node. */
	found = hit_backdrop_owner(found);
	while (found != NULL && found->node == NULL && found->contents_of == NULL)
		found = found->parent;
	if (found == NULL)
		return NULL;

	/* The element the ::before or ::after is of, which has no box. */
	if (found->contents_of != NULL)
		return &found->contents_of->node;

	/* The node. */
	return found->node;
}

/*
 * Lists the elements under a point in document coordinates (layout units),
 * from the top, each once: first the one layout_hit_node finds, then those of
 * every box under the point in the order they are painted, from the last
 * (a text stands for its element, and the inline boxes around a text or a
 * replaced piece whose own border box holds the point follow it; a box the
 * pointer passes through is left out).  Items are struct dom_node *, as the
 * boxes have them (not retargeted).  Also gives the element a click there
 * targets (NULL when there is none): for a text, the element it is a child of
 * in the document tree, which is not always the element of the box around it
 * (a text a slot holds is a child of the shadow host).  Unless all is set, only
 * the first element and the target are wanted: the boxes under the point are
 * listed only when the box found there has no element to stand for it.
 */
int
layout_hit_elements(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y,
	int all,
	struct wb_vector *elements,
	struct dom_node **target)
{
	const struct layout_box *box;
	const struct layout_box *around;
	struct wb_vector boxes;
	size_t index;
	int status;

	/* An empty page has nothing under any point. */
	*target = NULL;
	if (tree->root == NULL)
		return 0;

	/* The box a click there targets comes first, so the first element is the one elementFromPoint reports. */
	box = hit_backdrop_owner(hit_ordered(tree, x, y, HIT_ANY));
	status = 0;
	if (box != NULL) {
		status = list_element(box, elements);
		if (box->node != NULL && !box->node_element && box->node->parent != NULL && box->node->parent->type == DOM_ELEMENT) {
			*target = box->node->parent;
		} else if (box->node != NULL && !box->node_element && box->node->parent != NULL && dom_shadow_host(box->node->parent) != NULL) {
			/* Text right in a shadow root targets its host. */
			*target = &dom_shadow_host(box->node->parent)->node;
		} else {
			for (around = box; around != NULL && *target == NULL; around = around->parent)
				*target = hit_element(around);
		}
	}

	/* The element found and its target are all elementFromPoint needs. */
	if (status != 0 || (!all && *target != NULL && elements->count > 0))
		return status;

	/* Then every box under the point, from the one painted last. */
	wb_vector_init(&boxes, sizeof(const struct layout_box *));
	status = list_ordered(tree, x, y, &boxes);
	for (index = 0; status == 0 && index < boxes.count; index++)
		status = list_element(*(const struct layout_box **)wb_vector_at(&boxes, index), elements);
	wb_vector_release(&boxes);
	return status;
}

/*
 * Finds the node of the details whose made summary (the box it shows in place of a summary child it lacks) is under a
 * point in document coordinates (layout units), as layout_hit_node finds the box there: NULL when that box is in no
 * made summary.
 */
struct dom_node *
layout_hit_made_summary(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *found;
	int made;

	/* The box under the point, then the boxes without a node around it, one of which may be a made summary. */
	if (tree->root == NULL)
		return NULL;
	found = hit_backdrop_owner(hit_ordered(tree, x, y, HIT_ANY));
	made = 0;
	while (found != NULL && found->node == NULL && found->contents_of == NULL) {
		made |= found->made_summary;
		found = found->parent;
	}
	if (!made || found == NULL)
		return NULL;

	/* The details it was made for. */
	return found->node;
}

/*
 * Tells whether something may be painted over a rectangle of a box (document coordinates, layout units): a box
 * later than it in the painting order whose own box (after its transforms, cut by the clips around it) meets the
 * rectangle with some area, other than the box itself, what is inside it and what is around it.  A box with no
 * background and one the pointer passes through count; a box of no opacity or not visible does not.  Where the
 * order is not certain (text and floats of the box's own layer before it), it counts.
 */
int
layout_rect_covered(
	const struct layout_tree *tree,
	const struct layout_box *target,
	const struct layout_rect *rect)
{
	struct hit_cover cover;
	const struct layout_stack_entry *order;
	const struct layout_box *around;
	double all[4];
	size_t count;
	size_t flow_index;
	size_t turn;
	size_t index;
	int found;

	/* Nothing is painted over nothing. */
	if (tree->root == NULL || rect->width <= 0 || rect->height <= 0)
		return 0;
	memset(&cover, 0, sizeof(cover));
	cover.target = target;
	cover.tree = tree;
	cover.rect[0] = rect->x;
	cover.rect[1] = rect->y;
	cover.rect[2] = (double)rect->x + rect->width;
	cover.rect[3] = (double)rect->y + rect->height;
	all[0] = -1e12;
	all[1] = -1e12;
	all[2] = 1e12;
	all[3] = 1e12;

	/* The positioned boxes in painting order; without them only the flow is walked. */
	if (layout_stacking_kept(tree, &order, &count, &flow_index) != 0)
		return 1;

	/* The turn the box is painted in: the first of its own layer, else the last of the nearest layer around it. */
	found = 0;
	turn = 0;
	for (around = target; around != NULL && !found; around = around->parent) {
		for (index = 0; index < count; index++) {
			if (order[index].box != around)
				continue;
			turn = index;
			found = 1;
			if (around == target)
				break;
		}
	}

	/* What is painted later in the box's own layer, and in the flow when the layer is below it. */
	if (found) {
		around = order[turn].box;
		if (around != target)
			cover_walk(&cover, around, around, all, 0);
		if (turn < flow_index) {
			cover.passed = 1;
			cover_walk(&cover, tree->root, tree->root, all, 0);
		}
		index = turn + 1U;
	} else {
		cover_walk(&cover, tree->root, tree->root, all, 0);
		index = flow_index;
	}

	/* The layers painted after it. */
	for (; !cover.covered && index < count; index++)
		cover_turn(&cover, &order[index]);

	/* Reports what the walks found. */
	return cover.covered;
}

/* Walks a box and what is inside it, in tree order, leaving out the layers inside it (their own turns paint them). */
static void
cover_walk(
	struct hit_cover *cover,
	const struct layout_box *box,
	const struct layout_box *top,
	const double clip[4],
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *around;
	double edges[4];
	double inner[4];
	int later;
	int within;

	/* What is not painted, or too deep to be laid out. */
	if (cover->covered || depth > LAYOUT_DEPTH_MAX || layout_box_unseen(box) || box->style->opacity <= 0.0f)
		return;

	/* The box itself and what is inside it paint over nothing of it. */
	if (box == cover->target) {
		cover->passed = 1;
		return;
	}
	within = cover_within(cover, box);
	if (within)
		return;

	/* A layer inside is painted in a turn of its own. */
	if (box != top && layout_is_layered(box))
		return;

	/* A box of the flow covers once it comes after the box, a float or an inline block wherever it comes; a box around it never does. */
	memcpy(inner, clip, sizeof(inner));
	if (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK || box->kind == LAYOUT_REPLACED) {
		later = cover->passed || box->floating != CSS_FLOAT_NONE || box->atomic || box->kind == LAYOUT_REPLACED;
		for (around = cover->target; around != NULL && around != box; around = around->parent)
			;
		if (later && around == NULL && box->style->visibility == 0) {
			edges[0] = box->x;
			edges[1] = box->y;
			edges[2] = (double)box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
			edges[3] = (double)box->y + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
			if (cover_meets(cover, box, edges, clip)) {
				cover->covered = 1;
				return;
			}
		}
		cover_clip(box, inner);
		if (box->children_inline)
			cover_lines(cover, box, NULL, inner);
	}

	/* The boxes inside. */
	for (child = box->first_child; child != NULL; child = child->next)
		cover_walk(cover, child, top, inner, depth + 1);
}

/* Looks at the pieces of text in a block's lines that belong to one layer (only: NULL for the block's own). */
static void
cover_lines(
	struct hit_cover *cover,
	const struct layout_box *block,
	const struct layout_box *only,
	const double clip[4])
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	const struct layout_box *piece;
	double edges[4];
	double left;
	double top;
	size_t index;
	size_t item;
	int within;
	int hidden;

	/* The content box's origin, which the lines are placed from. */
	left = (double)block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	top = (double)block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	for (index = 0; index < block->line_count && !cover->covered; index++) {
		line = &block->lines[index];
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			piece = fragment->box;

			/* Atomic and replaced pieces have boxes of their own, and another layer's pieces their own turn. */
			if (piece->atomic || piece->kind == LAYOUT_REPLACED || hit_line_layer(piece, block) != only)
				continue;
			within = cover_within(cover, piece);
			hidden = cover_hidden(piece);
			if (within || hidden || piece->style->visibility != 0)
				continue;

			/* A vertical line is taken as its whole block. */
			if (block->vertical_inline) {
				edges[0] = block->x;
				edges[1] = block->y;
				edges[2] = left + block->width;
				edges[3] = top + block->height;
			} else {
				edges[0] = left + line->left + fragment->x;
				edges[1] = top + line->y + line->baseline + fragment->shift - fragment->ascent;
				edges[2] = edges[0] + fragment->width;
				edges[3] = top + line->y + line->baseline + fragment->shift + fragment->descent;
			}
			if (cover_meets(cover, block, edges, clip)) {
				cover->covered = 1;
				return;
			}
		}
	}
}

/* Looks at one turn of a layer painted after the box. */
static void
cover_turn(
	struct hit_cover *cover,
	const struct layout_stack_entry *turn)
{
	const struct layout_box *around[LAYOUT_CLIP_DEPTH];
	const struct layout_box *box;
	const struct layout_box *block;
	const struct layout_box *child;
	double clip[4];
	double edges[4];
	int count;
	int index;
	int hidden;
	int within;

	/* The box's own layers, and those not painted, cover nothing. */
	box = turn->box;
	within = cover_within(cover, box);
	hidden = cover_hidden(box);
	if (within || hidden)
		return;

	/* The clips the layer is painted in. */
	clip[0] = -1e12;
	clip[1] = -1e12;
	clip[2] = 1e12;
	clip[3] = 1e12;
	count = layout_layer_clips(box, around, LAYOUT_CLIP_DEPTH);
	for (index = 0; index < count; index++)
		cover_clip(around[index], clip);
	cover->passed = 1;

	/* A positioned inline box's pieces are in the lines of the block around it. */
	if (box->kind == LAYOUT_INLINE) {
		if (turn->part == LAYOUT_STACK_BACKGROUND)
			return;
		for (block = box->parent; block != NULL && !block->children_inline; block = block->parent)
			;
		if (block != NULL)
			cover_lines(cover, block, box, clip);
		for (child = box->first_child; child != NULL; child = child->next)
			cover_walk(cover, child, box, clip, 1);
		return;
	}

	/* The background turn is the box alone; the content turn what is inside it; else both. */
	if (turn->part == LAYOUT_STACK_BACKGROUND) {
		edges[0] = box->x;
		edges[1] = box->y;
		edges[2] = (double)box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		edges[3] = (double)box->y + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		if (box->style->visibility == 0 && cover_meets(cover, box, edges, clip))
			cover->covered = 1;
		return;
	}
	if (turn->part == LAYOUT_STACK_CONTENT) {
		cover_clip(box, clip);
		if (box->children_inline)
			cover_lines(cover, box, NULL, clip);
		for (child = box->first_child; child != NULL; child = child->next)
			cover_walk(cover, child, box, clip, 1);
		return;
	}
	cover_walk(cover, box, box, clip, 0);
}

/* Tells whether a box is the asked box or inside it (by its place in the tree, or by its node). */
static int
cover_within(
	const struct hit_cover *cover,
	const struct layout_box *box)
{
	const struct layout_box *around;
	const struct dom_node *node;
	const struct dom_node *target;
	const struct dom_element *host;

	/* Inside the box in the tree. */
	for (around = box; around != NULL; around = around->parent) {
		if (around == cover->target)
			return 1;
	}

	/* A box of a part of it that the layout put elsewhere (a piece of an inline box cut around blocks). */
	target = cover->target->node;
	if (target == NULL || box->node == NULL)
		return 0;
	node = box->node;
	while (node != NULL) {
		if (node == target)
			return 1;
		host = node->parent == NULL ? dom_shadow_host(node) : NULL;
		node = host != NULL ? &host->node : node->parent;
	}
	return 0;
}

/* Tells whether a box or a box around it is painted with no opacity or hidden with its anchor. */
static int
cover_hidden(
	const struct layout_box *box)
{
	const struct layout_box *around;

	for (around = box; around != NULL; around = around->parent) {
		if (layout_box_unseen(around) || around->style->opacity <= 0.0f)
			return 1;
	}
	return 0;
}

/* Tells whether a box's edges, moved by the transforms on it and cut by the clips, meet the rectangle with some area. */
static int
cover_meets(
	const struct hit_cover *cover,
	const struct layout_box *box,
	const double edges[4],
	const double clip[4])
{
	double placed[4];
	double left;
	double top;
	double right;
	double bottom;

	memcpy(placed, edges, sizeof(placed));
	cover_map(box, placed);
	left = fmax(fmax(placed[0], clip[0]), cover->rect[0]);
	top = fmax(fmax(placed[1], clip[1]), cover->rect[1]);
	right = fmin(fmin(placed[2], clip[2]), cover->rect[2]);
	bottom = fmin(fmin(placed[3], clip[3]), cover->rect[3]);
	return right > left && bottom > top;
}

/* Moves edges by the transforms of a box and the boxes around it, as they are painted. */
static void
cover_map(
	const struct layout_box *box,
	double edges[4])
{
	const struct layout_box *around;
	struct layout_paint_map map;
	layout_unit bounds[4];
	int index;

	for (around = box; around != NULL; around = layout_map_above(around)) {
		if (!layout_paint_map(around, &map))
			continue;
		for (index = 0; index < 4; index++)
			bounds[index] = (layout_unit)edges[index];
		layout_map_bounds(&map, bounds);
		for (index = 0; index < 4; index++)
			edges[index] = bounds[index];
	}
}

/* Cuts a clip by what a box that clips its overflow leaves of its content. */
static void
cover_clip(
	const struct layout_box *box,
	double clip[4])
{
	struct layout_clip_area area;
	double edges[4];
	unsigned axes;

	axes = layout_clip_area(box, &area);
	if (axes == 0U)
		return;
	edges[0] = area.x;
	edges[1] = area.y;
	edges[2] = (double)area.x + area.width;
	edges[3] = (double)area.y + area.height;
	cover_map(box, edges);
	if ((axes & LAYOUT_CLIP_X) != 0U) {
		clip[0] = fmax(clip[0], edges[0]);
		clip[2] = fmin(clip[2], edges[2]);
	}
	if ((axes & LAYOUT_CLIP_Y) != 0U) {
		clip[1] = fmax(clip[1], edges[1]);
		clip[3] = fmin(clip[3], edges[3]);
	}
}

/* Adds the element a box under the point stands for, once. */
static int
list_element(
	const struct layout_box *box,
	struct wb_vector *elements)
{
	const struct layout_box *element;
	struct dom_node *node;
	size_t index;

	/* A text, an anonymous block or a generated box stands for the element around it (a ::backdrop for its own). */
	element = hit_backdrop_owner(box);
	node = NULL;
	for (; element != NULL && node == NULL; element = element->parent)
		node = hit_element(element);
	if (node == NULL)
		return 0;

	/* Each element once, where it is first found. */
	for (index = 0; index < elements->count; index++) {
		if (*(struct dom_node **)wb_vector_at(elements, index) == node)
			return 0;
	}
	return wb_vector_push(elements, &node);
}

/* Lists the boxes under a point from the layer painted last down to the first, the normal flow in its place among them. */
static int
list_ordered(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y,
	struct wb_vector *boxes)
{
	const struct layout_stack_entry *order;
	struct hit_band hint;
	size_t count;
	size_t flow_index;
	size_t index;
	int status;

	hint.block = NULL;

	/* The positioned boxes in painting order, as hit_ordered takes them. */
	if (layout_stacking_kept(tree, &order, &count, &flow_index) != 0) {
		count = 0;
		flow_index = 0;
	}

	/* The layers above the flow, the flow, then the layers below it. */
	status = 0;
	for (index = count; status == 0 && index > flow_index; index--)
		status = list_turn(tree, &order[index - 1U], x, y, boxes, &hint);
	/* The root's own box is painted below the layers under the flow (its background is the canvas). */
	if (status == 0)
		status = list_unit(tree, tree->root, x, y, 0, 1, boxes);
	for (index = flow_index; status == 0 && index > 0; index--)
		status = list_turn(tree, &order[index - 1U], x, y, boxes, &hint);
	if (status == 0 && !layout_box_unseen(tree->root) && hit_target(tree, tree->root) && hit_inside(tree->root, x, y))
		status = wb_vector_push(boxes, &tree->root);
	return status;
}

/* Lists the boxes under a point in one turn of a layer: the whole box, its own border box only, or what is inside it. */
static int
list_turn(
	const struct layout_tree *tree,
	const struct layout_stack_entry *turn,
	layout_unit x,
	layout_unit y,
	struct wb_vector *boxes,
	struct hit_band *hint)
{
	const struct layout_box *box;
	int far;

	/* A layer the point is above or below is passed over; where a box above maps it, the point is moved first. */
	box = turn->box;
	far = hit_far(tree, box, y);
	if (far && !box->hit_mapped)
		return 0;

	/* A layer is searched only inside the clips it is painted in. */
	if (!hit_unclipped(tree, box, x, y))
		return 0;

	/* The point where the layer is painted, its ancestors' scales undone. */
	if (!hit_into(box, NULL, &x, &y))
		return 0;
	if (box->kind == LAYOUT_REPLACED)
		return hit_replaced_turn(tree, box, x, y) != NULL ? wb_vector_push(boxes, &box) : 0;
	if (box->kind == LAYOUT_INLINE)
		return turn->part != LAYOUT_STACK_BACKGROUND ? hit_list_inline_turn(tree, box, x, y, boxes, hint) : 0;
	if (turn->part != LAYOUT_STACK_BACKGROUND)
		return list_unit(tree, box, x, y, 0, turn->part == LAYOUT_STACK_CONTENT, boxes);

	/* The background turn: the box itself, when its border box holds the point where its scale puts it. */
	if (layout_box_unseen(box) || !hit_target(tree, box) || !hit_unscale(box, &x, &y) || !hit_inside(box, x, y) || hit_clip_path_out(tree, box, x, y))
		return 0;
	return wb_vector_push(boxes, &box);
}

/*
 * Lists the boxes under a point in a box painted as a whole (a layer, a float,
 * an inline block, an item), from the top: the texts, then the inline blocks
 * and items, then the floats (each with what it holds), then the blocks, each
 * kind from the last in tree order; a layered box is left to its own layer.
 * The box itself is left out when skip is set (its background has its own turn).
 */
static int
list_unit(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	int skip,
	struct wb_vector *boxes)
{
	struct wb_vector parts[LIST_KINDS];
	const struct layout_box *part;
	layout_unit part_x;
	layout_unit part_y;
	size_t index;
	int kind;
	int status;

	/* The boxes under the point, each kind apart, in tree order. */
	for (kind = 0; kind < LIST_KINDS; kind++)
		wb_vector_init(&parts[kind], sizeof(const struct layout_box *));
	status = list_walk(tree, box, x, y, depth, skip, parts);

	/* Each kind from the box painted last, an inline block or a float with what it holds. */
	for (kind = 0; status == 0 && kind < LIST_KINDS; kind++) {
		for (index = parts[kind].count; status == 0 && index > 0; index--) {
			part = *(const struct layout_box **)wb_vector_at(&parts[kind], index - 1U);
			part_x = x;
			part_y = y;
			if (kind == LIST_ATOMIC || kind == LIST_FLOAT) {
				/* Where the part is painted: the scales between the box and it undone. */
				if (hit_into(part, box, &part_x, &part_y))
					status = list_unit(tree, part, part_x, part_y, depth + 1, 0, boxes);
			} else
				status = wb_vector_push(boxes, &part);
		}
	}
	for (kind = 0; kind < LIST_KINDS; kind++)
		wb_vector_release(&parts[kind]);
	return status;
}

/* Gathers the boxes under a point in a block of a flow and its in-flow descendants in tree order, as hit_flow_block searches them. */
static int
list_walk(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	int skip,
	struct wb_vector *parts)
{
	const struct layout_box *child;
	const struct layout_box *text;
	const struct layout_box *around;
	const struct layout_box **slot;
	const struct layout_box **last;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	size_t first;
	size_t high;
	int status;
	int far;

	/* What hit_flow_block leaves out. */
	if (layout_box_unseen(box) || depth > LAYOUT_DEPTH_MAX)
		return 0;
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	if (!hit_unscale(box, &x, &y) || hit_clip_path_out(tree, box, x, y))
		return 0;
	if (!hit_inside(box, x, y) && hit_clipped_out(box, x, y))
		return 0;

	/* The block itself, then what it paints over it unless it clips that out there. */
	if (!skip && hit_inside(box, x, y) && hit_target(tree, box)) {
		status = wb_vector_push(&parts[LIST_BLOCK], &box);
		if (status != 0)
			return status;
	}
	if (hit_clipped_out(box, x, y))
		return 0;

	/* The items of a flex or grid container in the order they paint (by order, then in tree order). */
	if (!box->children_inline && hit_is_items(box)) {
		first = parts[LIST_ATOMIC].count;
		for (child = box->first_child; child != NULL; child = child->next) {
			far = hit_far(tree, child, y);
			if (far)
				continue;
			if (layout_is_layered(child))
				continue;
			status = wb_vector_push(&parts[LIST_ATOMIC], &child);
			if (status != 0)
				return status;
		}
		list_sort_items(&parts[LIST_ATOMIC], first);
		return 0;
	}

	/*
	 * A block of lines: the text under the point and the inline boxes around it whose own border box holds the point
	 * (each over the boxes around it; those whose reach is not known are listed as well), then its floats and inline blocks.
	 */
	if (box->children_inline) {
		text = hit_lines(tree, box, x, y, &line, &fragment, NULL, 0, box->line_count);
		first = parts[LIST_TEXT].count;
		for (around = text; around != NULL && around != box && (around == text || around->kind == LAYOUT_INLINE); around = around->parent) {
			if (around != text && (!hit_target(tree, around) || hit_inline_holds(tree, box, line, fragment, around, x, y) == 0))
				continue;
			status = wb_vector_push(&parts[LIST_TEXT], &around);
			if (status != 0)
				return status;
		}
		/* Outermost first, as the list is read from its end. */
		for (high = parts[LIST_TEXT].count; first + 1U < high; first++, high--) {
			slot = wb_vector_at(&parts[LIST_TEXT], first);
			last = wb_vector_at(&parts[LIST_TEXT], high - 1U);
			around = *slot;
			*slot = *last;
			*last = around;
		}
		return list_walk_inline(tree, box, box, x, y, depth + 1, parts);
	}

	/* The children in tree order; a float is painted as a whole. */
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (layout_is_layered(child))
			continue;
		if (child->floating != CSS_FLOAT_NONE)
			status = wb_vector_push(&parts[LIST_FLOAT], &child);
		else
			status = list_walk(tree, child, x, y, depth + 1, 0, parts);
		if (status != 0)
			return status;
	}
	return 0;
}

/* Gathers the floats and inline blocks among a block's inline content in tree order (inline boxes are searched through). */
static int
list_walk_inline(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	struct wb_vector *parts)
{
	const struct layout_box *child;
	int status;
	int far;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (child->out_of_flow || layout_is_layered(child))
			continue;
		status = 0;
		if (child->floating != CSS_FLOAT_NONE)
			status = wb_vector_push(&parts[LIST_FLOAT], &child);
		else if (child->atomic)
			status = wb_vector_push(&parts[LIST_ATOMIC], &child);
		else if (!hit_inline_clip_out(tree, block, child, x, y, 0))
			status = list_walk_inline(tree, block, child, x, y, depth + 1, parts);
		if (status != 0)
			return status;
	}
	return 0;
}

/* Puts the items of one container, from first on, in the order they paint: by order, then in tree order (an insertion sort keeps the tree order of equal ones). */
static void
list_sort_items(
	struct wb_vector *items,
	size_t first)
{
	const struct layout_box **slot;
	const struct layout_box *item;
	size_t index;
	size_t place;

	for (index = first + 1U; index < items->count; index++) {
		item = *(const struct layout_box **)wb_vector_at(items, index);
		for (place = index; place > first; place--) {
			slot = wb_vector_at(items, place - 1U);
			if ((*slot)->style->order <= item->style->order)
				break;
			*(const struct layout_box **)wb_vector_at(items, place) = *slot;
		}
		*(const struct layout_box **)wb_vector_at(items, place) = item;
	}
}

/* Tells whether a box's border box holds a point (not outside its rounded corners). */
static int
hit_inside(
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	layout_unit radius[4][2];
	layout_unit width;
	layout_unit height;

	width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
	if (x < box->x || x >= box->x + width || y < box->y || y >= box->y + height)
		return 0;
	if (!layout_border_radii(box, radius))
		return 1;
	return layout_round_holds(box->x, box->y, width, height, radius, x, y);
}

/*
 * Finds the rectangle the clip: rect() of a positioned box cuts its painting
 * to, which the painting clips to and a point is looked for in: the edges are
 * from the border box's top left, an auto edge being the box's own.  Reports
 * 0 when it cuts nothing.
 * https://drafts.fxtf.org/css-masking-1/#clip-property
 */
int
layout_clip_rect(
	const struct layout_box *box,
	struct layout_rect *out)
{
	layout_unit edge[4];
	int side;

	/* It applies to a box out of the flow alone. */
	if (!box->style->clip_rect || (box->style->position != CSS_POSITION_ABSOLUTE && box->style->position != CSS_POSITION_FIXED))
		return 0;

	/* The edges. */
	for (side = 0; side < 4; side++) {
		edge[side] = 0;
		if (box->style->clip_edges[side].unit == CSS_UNIT_PX)
			edge[side] = layout_from_px(box->style->clip_edges[side].value);
	}
	if (box->style->clip_edges[CSS_RIGHT].unit == CSS_UNIT_AUTO)
		edge[CSS_RIGHT] = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	if (box->style->clip_edges[CSS_BOTTOM].unit == CSS_UNIT_AUTO)
		edge[CSS_BOTTOM] = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];

	/* The rectangle between them; edges past one another leave nothing. */
	out->x = box->x + edge[CSS_LEFT];
	out->y = box->y + edge[CSS_TOP];
	out->width = edge[CSS_RIGHT] > edge[CSS_LEFT] ? edge[CSS_RIGHT] - edge[CSS_LEFT] : 0;
	out->height = edge[CSS_BOTTOM] > edge[CSS_TOP] ? edge[CSS_BOTTOM] - edge[CSS_TOP] : 0;
	return 1;
}

/* Tells whether a point is outside what a box's clip: rect() or clip-path clips its painting to (nothing of the box or inside it is hit there). */
static int
hit_clip_path_out(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	struct layout_clip_shape shape;
	struct layout_rect rect;
	int cut;

	/* clip: rect() cuts in place of the clip-path, as in the painting. */
	cut = layout_clip_rect(box, &rect);
	if (cut)
		return x < rect.x || x >= rect.x + rect.width || y < rect.y || y >= rect.y + rect.height;

	/* Most boxes have no clip-path. */
	if (box->style->clip_url == NULL && box->style->clip_shape == NULL)
		return 0;

	/* An inline box's stands over its spans on the page. */
	if (box->kind == LAYOUT_INLINE)
		return layout_inline_clip_shape(tree, NULL, box, &shape) && hit_shape_out(&shape, 0, 0, x, y);

	/* The shape's rectangle, as the painting clips to it, then its outline when it is more than that. */
	if (!layout_clip_path_shape(tree, box, &shape))
		return 0;
	if (hit_shape_out(&shape, box->x, box->y, x, y))
		return 1;
	return hit_outline_out(tree, box, layout_to_px(x - box->x), layout_to_px(y - box->y));
}

/* Tells whether a point (in pixels from a box's border box's top left) is outside the outline its clip-path clips to. */
static int
hit_outline_out(
	const struct layout_tree *tree,
	const struct layout_box *box,
	float x,
	float y)
{
	struct vec_lines lines;
	const struct vec_contour *contour;
	const struct vec_vertex *from;
	const struct vec_vertex *to;
	size_t index;
	size_t at;
	int evenodd;
	int found;
	int winding;
	int crossings;
	int out;
	float cross;

	/* An outline that cannot be had (or none) leaves the rectangle's answer. */
	vec_lines_init(&lines);
	out = 0;
	if (layout_clip_path_outline(tree, box, &lines, &evenodd, &found) != 0 || !found) {
		vec_lines_release(&lines);
		return 0;
	}

	/* The edges crossing the ray to the right of the point, each contour closed. */
	winding = 0;
	crossings = 0;
	for (index = 0; index < lines.contour_count; index++) {
		contour = &lines.contours[index];
		for (at = 0; at < contour->count; at++) {
			from = &lines.vertices[contour->first + at];
			to = &lines.vertices[contour->first + (at + 1U) % contour->count];
			if ((from->y <= y) == (to->y <= y))
				continue;
			cross = from->x + (y - from->y) * (to->x - from->x) / (to->y - from->y);
			if (cross <= x)
				continue;
			crossings++;
			winding += to->y > from->y ? 1 : -1;
		}
	}
	out = evenodd ? (crossings & 1) == 0 : winding == 0;
	vec_lines_release(&lines);

	/* Succeeded: whether it is outside. */
	return out;
}

/* Tells whether a point is outside a clip shape that stands from a point (outside its rectangle or its round corners). */
static int
hit_shape_out(
	const struct layout_clip_shape *shape,
	layout_unit origin_x,
	layout_unit origin_y,
	layout_unit x,
	layout_unit y)
{
	layout_unit radius[4][2];
	layout_unit left;
	layout_unit top;
	layout_unit width;
	layout_unit height;
	int corner;

	left = origin_x + layout_from_px(shape->x);
	top = origin_y + layout_from_px(shape->y);
	width = layout_from_px(shape->width);
	height = layout_from_px(shape->height);
	if (x < left || x >= left + width || y < top || y >= top + height)
		return 1;
	for (corner = 0; corner < 4; corner++) {
		radius[corner][0] = layout_from_px(shape->radius[corner][0]);
		radius[corner][1] = layout_from_px(shape->radius[corner][1]);
	}
	return !layout_round_holds(left, top, width, height, radius, x, y);
}

/*
 * Tells whether a point is outside the clip-path of an inline box of a block's lines: of the box alone, or (whole set)
 * of it and the inline boxes around it up to the block (a text or replaced box's is the one it stands in).
 */
static int
hit_inline_clip_out(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_box *from,
	layout_unit x,
	layout_unit y,
	int whole)
{
	struct layout_clip_shape shape;
	const struct layout_box *node;

	node = from;
	if (whole && node->kind != LAYOUT_INLINE)
		node = node->parent;
	for (; node != NULL && node != block && node->kind == LAYOUT_INLINE; node = node->parent) {
		if ((node->style->clip_url != NULL || node->style->clip_shape != NULL) &&
		    layout_inline_clip_shape(tree, block, node, &shape) && hit_shape_out(&shape, 0, 0, x, y))
			return 1;
		if (!whole)
			break;
	}
	return 0;
}

/*
 * Tells whether a replaced piece of a block's line holds a point: in its border box as it was painted (the point is moved
 * back through its transform), and not cut off by a clip around it or by its own clip-path.
 */
static int
hit_piece_holds(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_box *piece,
	layout_unit x,
	layout_unit y)
{
	layout_unit at_x;
	layout_unit at_y;
	int mapped;
	int inside;
	int cut;

	/* The point before the piece's transform; one scaled to nothing holds no point. */
	at_x = x;
	at_y = y;
	mapped = hit_unscale(piece, &at_x, &at_y);
	if (!mapped)
		return 0;

	/* Inside its border box there. */
	inside = hit_inside(piece, at_x, at_y);
	if (!inside)
		return 0;

	/* The clips of the inline boxes around it cut where the point is on the page. */
	cut = hit_inline_clip_out(tree, block, piece, x, y, 1);
	if (cut)
		return 0;

	/* Its own clip-path goes with its transform. */
	cut = hit_clip_path_out(tree, piece, at_x, at_y);
	if (cut)
		return 0;

	/* Succeeded: the piece holds the point. */
	return 1;
}

/*
 * Finds how far an inline box's border box reaches down a horizontal line, as the line painted its background: from
 * its decoration, else from its own text on the line, else from its font on the baseline (only when it and the boxes
 * around it up to the block stand on the baseline).  0 when that is not known.
 */
static int
hit_inline_reach(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_box *node,
	layout_unit *top,
	layout_unit *bottom)
{
	const struct layout_fragment *fragment;
	const struct layout_box *up;
	layout_unit ascent;
	layout_unit descent;
	layout_unit shift;
	layout_unit dx;
	int known;
	int own;
	size_t item;

	known = 0;
	own = 0;
	ascent = 0;
	descent = 0;
	shift = 0;
	for (item = 0; item < line->decoration_count && !known; item++) {
		if (line->decorations[item].box == node) {
			ascent = line->decorations[item].ascent;
			descent = line->decorations[item].descent;
			shift = line->decorations[item].shift;
			known = 1;
		}
	}
	for (item = 0; item < line->fragment_count && !known; item++) {
		fragment = &line->fragments[item];
		if (fragment->box->kind != LAYOUT_TEXT || fragment->box->parent != node)
			continue;
		if (!own || fragment->ascent > ascent)
			ascent = fragment->ascent;
		if (!own || fragment->descent > descent)
			descent = fragment->descent;
		if (!own)
			shift = fragment->shift;
		own = 1;
	}
	if (!known && !own) {
		for (up = node; up != NULL && up != block && up->kind == LAYOUT_INLINE; up = up->parent) {
			if (up->style->vertical_align != CSS_VALIGN_BASELINE)
				return 0;
		}
		layout_strut(tree, node->style, &ascent, &descent, &dx);
		layout_inline_offset(node, block, &dx, &shift);
	}
	*top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP] + line->y + line->baseline + shift - ascent -
	    node->padding[CSS_TOP] - node->border[CSS_TOP];
	*bottom = *top + node->border[CSS_TOP] + node->padding[CSS_TOP] + ascent + descent + node->padding[CSS_BOTTOM] +
	    node->border[CSS_BOTTOM];
	return 1;
}

/*
 * Tells whether an inline box around a fragment of a line has its own border box hold a point: 1 when it does, 0 when
 * it does not, -1 when that is not known (a vertical line, or a box whose reach across the line is not known).  A box's
 * span along the line is its decoration's, else the fragment's where the box itself stands: the box does not move with
 * its descendants' relative offsets or a replaced piece's transform.
 */
static int
hit_inline_holds(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_fragment *fragment,
	const struct layout_box *node,
	layout_unit x,
	layout_unit y)
{
	const struct layout_decoration *decoration;
	layout_unit origin;
	layout_unit moved;
	layout_unit start;
	layout_unit end;
	layout_unit dx;
	layout_unit dy;
	layout_unit top;
	layout_unit bottom;
	size_t item;

	/* A vertical line's boxes are not measured. */
	if (block->vertical_inline != 0)
		return -1;

	/* Its span along the line, from the line's start. */
	origin = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT] + line->left;
	decoration = NULL;
	for (item = 0; item < line->decoration_count && decoration == NULL; item++) {
		if (line->decorations[item].box == node)
			decoration = &line->decorations[item];
	}
	if (decoration != NULL) {
		start = origin + decoration->x + (decoration->has_left ? node->margin[CSS_LEFT] : 0);
		end = origin + decoration->x + decoration->width - (decoration->has_right ? node->margin[CSS_RIGHT] : 0);
	} else {
		/* The fragment less how far its inline boxes' relative offsets and its transform moved it, plus the box's own offset. */
		layout_inline_offset(fragment->box, block, &moved, &dy);
		if (fragment->box->kind == LAYOUT_REPLACED)
			moved += fragment->box->transform_dx;
		layout_inline_offset(node, block, &dx, &dy);
		start = origin + fragment->x - moved + dx;
		end = start + fragment->width;
	}
	if (x < start || x >= end)
		return 0;

	/* Across the line, and inside its clip. */
	if (!hit_inline_reach(tree, block, line, node, &top, &bottom))
		return -1;
	return y >= top && y < bottom && !hit_inline_clip_out(tree, block, node, x, y, 1);
}

/*
 * Finds the innermost inline box around a fragment of a horizontal line whose own border box holds a point that no
 * fragment takes there (the fragment passes the pointer through, its clip-path cuts the point away, or the point lies
 * across the line from where the fragment was painted), or NULL.
 */
static const struct layout_box *
hit_inline_behind(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_line *line,
	const struct layout_fragment *fragment,
	layout_unit x,
	layout_unit y,
	const struct layout_box *stop)
{
	const struct layout_box *node;

	/* Each box around the fragment that the pointer can take, from the innermost, up to stop (that one included) when it is given. */
	node = fragment->box->kind == LAYOUT_INLINE ? fragment->box : fragment->box->parent;
	for (; node != NULL && node != block && node->kind == LAYOUT_INLINE; node = node->parent) {
		if (hit_target(tree, node) && hit_inline_holds(tree, block, line, fragment, node, x, y) == 1)
			return node;
		if (node == stop)
			break;
	}

	return NULL;
}

/* Searches a block and its descendants for the text under a point. */
static const struct layout_box *
hit_box(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *child_hit;
	const struct layout_box *found;
	int far;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return NULL;

	/* Only blocks hold lines or blocks. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return NULL;

	/* The point where the box is laid out, its scale undone (nothing is under it in a box scaled to nothing, nor outside its clip-path). */
	if (!hit_unscale(box, &x, &y) || hit_clip_path_out(tree, box, x, y))
		return NULL;

	/* A block that clips its overflow paints none of its content outside its padding box. */
	if (hit_clipped_out(box, x, y))
		return NULL;

	/* A block of lines: the fragment under the point (in-flow inline), else a float among its content. */
	if (box->children_inline) {
		found = hit_lines(tree, box, x, y, NULL, NULL, NULL, 0, box->line_count);
		if (found != NULL)
			return found;
		found = hit_inline_floats(tree, box, box, x, y, depth);
		return found;
	}

	/* The items of a flex or grid container are searched from the one painted last. */
	if (hit_is_items(box))
		return hit_items(tree, box, x, y, depth, 1);

	/* A block of blocks: the last child with text under the point (a layered one is searched in its own turn). */
	found = NULL;
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (layout_is_layered(child))
			continue;
		child_hit = hit_box(tree, child, x, y, depth + 1);
		if (child_hit != NULL)
			found = child_hit;
	}

	/* Returns the last matching descendant text box, or NULL. */
	return found;
}

/* Tells whether the band a line's fragments are painted in holds a point, and gives the point's place across the line. */
static int
hit_line_across(
	const struct layout_box *box,
	const struct layout_line *line,
	layout_unit left,
	layout_unit top,
	layout_unit x,
	layout_unit y,
	layout_unit *across)
{
	layout_unit band;
	layout_unit low;
	layout_unit high;

	/* The line occupies an x band vertically and a y band horizontally. */
	if (box->vertical_inline) {
		*across = x;
		band = left + line->y;
	} else {
		*across = y;
		band = top + line->y;
	}

	/* The band widens to where the line's fragments are painted. */
	hit_line_reach(box, line, &low, &high);
	return *across >= band + low && *across < band + line->height + high;
}

/*
 * Finds how far before and past a line's own band its fragments are painted: moved by relatively positioned inline boxes,
 * or reaching past the line by their content areas (a vertical-rl or vertical-lr line paints them mirrored, a sideways one
 * does not).
 */
static void
hit_line_reach(
	const struct layout_box *box,
	const struct layout_line *line,
	layout_unit *low,
	layout_unit *high)
{
	layout_unit reach;

	*low = line->relative_low < line->reach_low ? line->relative_low : line->reach_low;
	*high = line->relative_high > line->reach_high ? line->relative_high : line->reach_high;
	if (box->vertical_inline == 1) {
		reach = *low;
		*low = -*high;
		*high = -reach;
	}
}

/* Finds the lines of a block whose bands hold a point (the hint keeps them for the next box in the block). */
static void
hit_band_range(
	const struct layout_box *block,
	layout_unit x,
	layout_unit y,
	struct hit_band *hint,
	size_t *from,
	size_t *to)
{
	layout_unit left;
	layout_unit top;
	layout_unit across;
	size_t index;

	if (hint->block != block || hint->x != x || hint->y != y) {
		left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
		top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
		hint->block = block;
		hint->x = x;
		hint->y = y;
		hint->from = 0;
		hint->to = 0;
		for (index = 0; index < block->line_count; index++) {
			if (!hit_line_across(block, &block->lines[index], left, top, x, y, &across))
				continue;
			if (hint->to == 0)
				hint->from = index;
			hint->to = index + 1U;
		}
	}
	*from = hint->from;
	*to = hint->to;
}

/*
 * Finds the fragment of a block's lines under a point and reports its box, and (when asked) the line and fragment it was found on:
 * of all the fragments but those of positioned replaced boxes (searched in their own turns), or (only set) of that box alone.
 */
static const struct layout_box *
hit_lines(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	const struct layout_line **at_line,
	const struct layout_fragment **at_fragment,
	const struct layout_box *only,
	size_t from,
	size_t to)
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	const struct layout_fragment *found_at;
	const struct layout_fragment *behind_at;
	const struct layout_line *found_line;
	const struct layout_line *behind_line;
	const struct layout_box *found;
	const struct layout_box *behind;
	const struct layout_box *other;
	layout_unit left;
	layout_unit top;
	layout_unit start;
	layout_unit across;
	layout_unit above;
	layout_unit below;
	const struct layout_box *piece;
	size_t index;
	size_t item;
	int taken;
	int held;

	/* The content box's origin, which the lines are placed from. */
	left = box->x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	top = box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];

	/* Fragments painted later win, so every line is searched and the last hit is kept (of the boxes behind, the first on the last line that has one). */
	found = NULL;
	behind = NULL;
	found_at = NULL;
	behind_at = NULL;
	found_line = NULL;
	behind_line = NULL;
	for (index = from; index < to; index++) {
		line = &box->lines[index];
		taken = 0;

		/* The line occupies an x band vertically and a y band horizontally. */
		if (!hit_line_across(box, line, left, top, x, y, &across))
			continue;

		/* A line of a positioned inline box's turn that holds none of it has nothing in it. */
		if (only != NULL && only->kind == LAYOUT_INLINE && !layout_line_has(line, box, only))
			continue;

		/* The fragments of that line whose run holds the point (an inline block's text was searched before). */
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];

			/* Atomic content has a separately tested box; text the pointer passes through is not hit. */
			if (fragment->box->atomic)
				continue;
			if (hit_line_layer(fragment->box, box) != only)
				continue;
			if (!hit_target(tree, fragment->box)) {
				if (!taken) {
					other = hit_inline_behind(tree, box, line, fragment, x, y, only);
					taken = other != NULL;
					if (taken) {
						behind = other;
						behind_at = fragment;
						behind_line = line;
					}
				}

				continue;
			}

			/* A replaced piece is hit in its border box, where it was painted (the point is moved back through its transform). */
			piece = fragment->box;
			if (piece->kind == LAYOUT_REPLACED) {
				held = hit_piece_holds(tree, box, piece, x, y);
				if (held) {
					found = piece;
					found_at = fragment;
					found_line = line;
				} else if (!taken) {
					other = hit_inline_behind(tree, box, line, fragment, x, y, only);
					taken = other != NULL;
					if (taken) {
						behind = other;
						behind_at = fragment;
						behind_line = line;
					}
				}

				continue;
			}

			/* The run's logical advance maps to the physical y or x axis. */
			if (box->vertical_inline) {
				start = top + line->left + fragment->x;
				if (y < start || y >= start + fragment->width)
					continue;
			} else {
				start = left + line->left + fragment->x;
				if (x < start || x >= start + fragment->width)
					continue;
			}

			/* The fragment is hit across the line over its content area, where it was painted (its shift holds the offsets of its inline boxes). */
			if (box->vertical_inline == 1) {
				above = left + line->y + line->height - line->baseline - fragment->shift - fragment->descent;
				below = left + line->y + line->height - line->baseline - fragment->shift + fragment->ascent;
			} else if (box->vertical_inline == 2) {
				above = left + line->y + line->baseline + fragment->shift - fragment->ascent;
				below = left + line->y + line->baseline + fragment->shift + fragment->descent;
			} else {
				above = top + line->y + line->baseline + fragment->shift - fragment->ascent;
				below = top + line->y + line->baseline + fragment->shift + fragment->descent;
			}
			if (across >= above && across < below && !hit_inline_clip_out(tree, box, fragment->box, x, y, 1)) {
				found = fragment->box;
				found_at = fragment;
				found_line = line;
			} else if (!taken) {
				other = hit_inline_behind(tree, box, line, fragment, x, y, only);
				taken = other != NULL;
				if (taken) {
					behind = other;
					behind_at = fragment;
					behind_line = line;
				}
			}
		}
	}

	/* Where no fragment is hit, the inline box whose own border box holds the point (a replaced box's turn holds none). */
	if (only != NULL && only->kind == LAYOUT_REPLACED)
		behind = NULL;
	if (at_line != NULL) {
		*at_line = found != NULL ? found_line : behind_line;
		*at_fragment = found != NULL ? found_at : behind_at;
	}
	return found != NULL ? found : behind;
}

/* Searches a positioned inline replaced box in its own turn: its fragment in the lines of the block that holds it. */
static const struct layout_box *
hit_replaced_turn(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *block;

	for (block = box->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
		;
	if (block == NULL || layout_box_unseen(box))
		return NULL;
	return hit_lines(tree, block, x, y, NULL, NULL, box, 0, block->line_count);
}

/* Finds the layer whose turn a piece of a block's lines is searched in: a positioned replaced piece's own, else the innermost positioned inline box's around it (NULL: the block's). */
static const struct layout_box *
hit_line_layer(
	const struct layout_box *piece,
	const struct layout_box *block)
{
	if (piece->kind == LAYOUT_REPLACED && layout_is_layered(piece))
		return piece;
	return layout_line_layer(piece, block);
}

/*
 * Searches a positioned inline box in its own turn: the text, then (when a block is wanted) the inline blocks and
 * floats inside it, over the lines of the block that holds it.
 */
static const struct layout_box *
hit_inline_turn(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int what,
	struct hit_band *hint)
{
	const struct layout_box *block;
	const struct layout_box *found;
	struct hit_flow flow;
	size_t from;
	size_t to;

	for (block = box->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
		;
	if (block == NULL || layout_box_unseen(box))
		return NULL;
	found = hit_inline_floats(tree, block, box, x, y, 1);
	if (found == NULL) {
		hit_band_range(block, x, y, hint, &from, &to);
		found = hit_lines(tree, block, x, y, NULL, NULL, box, from, to);
	}
	if (found != NULL || what != HIT_ANY)
		return found;
	flow.block = NULL;
	flow.floated = NULL;
	flow.atomic = NULL;
	hit_flow_inline(tree, block, box, x, y, 1, &flow);
	return flow.atomic != NULL ? flow.atomic : flow.floated;
}

/* Lists the boxes under a point in a positioned inline box's turn: the text and the inline boxes around it up to the box whose border box holds the point, then the inline blocks and floats inside it. */
static int
hit_list_inline_turn(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	struct wb_vector *boxes,
	struct hit_band *hint)
{
	struct wb_vector parts[LIST_KINDS];
	const struct layout_box *block;
	const struct layout_box *text;
	const struct layout_box *around;
	const struct layout_box *part;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	layout_unit part_x;
	layout_unit part_y;
	size_t index;
	size_t from;
	size_t to;
	int kind;
	int status;

	for (block = box->parent; block != NULL && block->kind == LAYOUT_INLINE; block = block->parent)
		;
	if (block == NULL || layout_box_unseen(box))
		return 0;
	status = 0;
	text = NULL;
	line = NULL;
	fragment = NULL;
	hit_band_range(block, x, y, hint, &from, &to);
	text = hit_lines(tree, block, x, y, &line, &fragment, box, from, to);
	for (around = text; status == 0 && around != NULL && around != block && (around == text || around->kind == LAYOUT_INLINE); around = around->parent) {
		if (around == text || (hit_target(tree, around) && hit_inline_holds(tree, block, line, fragment, around, x, y) != 0))
			status = wb_vector_push(boxes, &around);
		if (around == box)
			break;
	}
	for (kind = 0; kind < LIST_KINDS; kind++)
		wb_vector_init(&parts[kind], sizeof(const struct layout_box *));
	if (status == 0)
		status = list_walk_inline(tree, block, box, x, y, 1, parts);
	for (kind = LIST_ATOMIC; status == 0 && kind <= LIST_FLOAT; kind++) {
		for (index = parts[kind].count; status == 0 && index > 0; index--) {
			part = *(const struct layout_box **)wb_vector_at(&parts[kind], index - 1U);
			part_x = x;
			part_y = y;
			if (hit_into(part, box, &part_x, &part_y))
				status = list_unit(tree, part, part_x, part_y, 1, 0, boxes);
		}
	}
	for (kind = 0; kind < LIST_KINDS; kind++)
		wb_vector_release(&parts[kind]);
	return status;
}

/*
 * Finds the topmost block box whose border box holds a point, from a block
 * down: an inline block or a flex or grid item, else a float, else an in-flow
 * block, each the last painted of its kind.
 */
static const struct layout_box *
hit_block(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth)
{
	struct hit_flow flow;

	/* The block and its flow, each phase apart. */
	flow.block = NULL;
	flow.floated = NULL;
	flow.atomic = NULL;
	hit_flow_block(tree, box, x, y, depth, &flow);

	/* The phase painted last wins. */
	if (flow.atomic != NULL)
		return flow.atomic;
	if (flow.floated != NULL)
		return flow.floated;
	return flow.block;
}

/* Searches a block of a flow and its in-flow descendants in tree order, keeping the last box found of each phase. */
static void
hit_flow_block(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	struct hit_flow *flow)
{
	const struct layout_box *child;
	const struct layout_box *found;
	int inside;
	int clipped;
	int far;

	/* A box position-visibility hides cannot be hit. */
	if (layout_box_unseen(box))
		return;

	/* Stops at the depth the layout stops at, and at boxes that are not blocks. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return;

	/* The point where the box is laid out, its scale undone (nothing is under it in a box scaled to nothing, nor outside its clip-path). */
	if (!hit_unscale(box, &x, &y) || hit_clip_path_out(tree, box, x, y))
		return;

	/* The box itself is hit only inside its border box; its content only inside its padding box when it clips its overflow (on the axes it clips). */
	inside = hit_inside(box, x, y);
	clipped = hit_clipped_out(box, x, y);
	if (!inside && clipped)
		return;

	/* The box paints before its content: what its content holds is over it. */
	if (inside && hit_target(tree, box))
		flow->block = box;

	/* On the border of a box that clips its overflow none of its content is painted: only the box itself is hit there. */
	if (clipped)
		return;

	/* The items of a flex or grid container paint each as a whole, over the in-flow blocks and the floats. */
	if (!box->children_inline && hit_is_items(box)) {
		found = hit_items(tree, box, x, y, depth, 0);
		if (found != NULL)
			flow->atomic = found;
		return;
	}

	/* A block of lines: its floats and inline blocks. */
	if (box->children_inline) {
		hit_flow_inline(tree, box, box, x, y, depth + 1, flow);
		return;
	}

	/* The children in tree order; a layered child is searched by its own layer, and a float as a whole. */
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (layout_is_layered(child))
			continue;
		if (child->floating != CSS_FLOAT_NONE) {
			found = hit_block(tree, child, x, y, depth + 1);
			if (found != NULL)
				flow->floated = found;
			continue;
		}
		hit_flow_block(tree, child, x, y, depth + 1, flow);
	}
}

/* Searches the floats and inline blocks among a block's inline content in tree order (inline boxes are searched through). */
static void
hit_flow_inline(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	struct hit_flow *flow)
{
	const struct layout_box *child;
	const struct layout_box *found;
	int far;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* A float or an inline block is searched as a whole; a layered one by its own layer. */
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (child->out_of_flow || layout_is_layered(child))
			continue;
		if (child->floating != CSS_FLOAT_NONE) {
			found = hit_block(tree, child, x, y, depth + 1);
			if (found != NULL)
				flow->floated = found;
		} else if (child->atomic) {
			found = hit_block(tree, child, x, y, depth + 1);
			if (found != NULL)
				flow->atomic = found;
		} else if (!hit_inline_clip_out(tree, block, child, x, y, 0)) {
			hit_flow_inline(tree, block, child, x, y, depth + 1, flow);
		}
	}
}

/* Tells whether a block is a flex or grid container. */
static int
hit_is_items(
	const struct layout_box *box)
{
	return box->style->display == CSS_DISPLAY_FLEX || box->style->display == CSS_DISPLAY_INLINE_FLEX ||
	    box->style->display == CSS_DISPLAY_GRID || box->style->display == CSS_DISPLAY_INLINE_GRID;
}

/* Finds the topmost block holding a point among a container's items, searching them from the last in order painting (order, then document order). */
static const struct layout_box *
hit_items(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	int text)
{
	struct hit_slot *slots;
	const struct layout_box *child;
	const struct layout_box *found;
	size_t count;
	size_t index;
	int ordered;

	/* The number of items, and whether any of them is moved by order. */
	count = 0;
	ordered = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style->order != 0)
			ordered = 1;
		count++;
	}
	if (count == 0)
		return NULL;

	/* The items in document order (without memory for them, searched without the list). */
	slots = malloc(count * sizeof(*slots));
	if (slots == NULL)
		return hit_items_unsorted(tree, box, x, y, depth, text);
	index = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		slots[index].box = child;
		slots[index].index = index;
		index++;
	}

	/* Then in the order they paint: by order, then in document order. */
	if (ordered)
		qsort(slots, count, sizeof(*slots), hit_slot_compare);

	/* From the item painted last. */
	found = NULL;
	for (index = count; index > 0; index--) {
		if (hit_item(tree, slots[index - 1U].box, x, y, depth, text, &found))
			break;
	}
	free(slots);
	return found;
}

/* Searches a container's items from the last in order painting without a list of them, each step taking the item that paints last among those not yet searched. */
static const struct layout_box *
hit_items_unsorted(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	int text)
{
	const struct layout_box *found;
	const struct layout_box *best;
	const struct layout_box *child;
	size_t best_index;
	size_t limit_index;
	size_t index;
	int best_order;
	int limit_order;
	int limit_set;

	limit_set = 0;
	limit_order = 0;
	limit_index = 0;
	found = NULL;
	for (;;) {
		/* The item painting last before the one searched last (a later one of the same order paints over an earlier). */
		best = NULL;
		best_order = 0;
		best_index = 0;
		index = 0;
		for (child = box->first_child; child != NULL; child = child->next, index++) {
			if (limit_set && (child->style->order > limit_order || (child->style->order == limit_order && index >= limit_index)))
				continue;
			if (best == NULL || child->style->order >= best_order) {
				best = child;
				best_order = child->style->order;
				best_index = index;
			}
		}
		if (best == NULL)
			return NULL;
		if (hit_item(tree, best, x, y, depth, text, &found))
			return found;
		limit_set = 1;
		limit_order = best_order;
		limit_index = best_index;
	}
}

/* Searches one item of a container; tells whether the search ends there (the box found, or an item without text over the point). */
static int
hit_item(
	const struct layout_tree *tree,
	const struct layout_box *item,
	layout_unit x,
	layout_unit y,
	int depth,
	int text,
	const struct layout_box **found)
{
	int far;

	/* A layered item is searched in its own turn, not under a block (the layers are searched by the caller). */
	*found = NULL;
	far = hit_far(tree, item, y);
	if (far)
		return 0;
	if (layout_is_layered(item))
		return 0;
	if (text)
		*found = hit_box(tree, item, x, y, depth + 1);
	else
		*found = hit_block(tree, item, x, y, depth + 1);
	if (*found != NULL)
		return 1;

	/* An item over the point without text of its own covers the ones under it. */
	return text && hit_item_covers(tree, item, x, y);
}

/* Tells whether an item of a container covers the items under it where it has no text: its border box holds the point where its scale puts it (one the pointer passes through does not). */
static int
hit_item_covers(
	const struct layout_tree *tree,
	const struct layout_box *item,
	layout_unit x,
	layout_unit y)
{
	if (!hit_target(tree, item) || !hit_unscale(item, &x, &y))
		return 0;
	return hit_inside(item, x, y) && !hit_clip_path_out(tree, item, x, y);
}

/* Orders two items of a container as they paint: by order, then in document order. */
static int
hit_slot_compare(
	const void *first,
	const void *second)
{
	const struct hit_slot *one;
	const struct hit_slot *other;

	one = first;
	other = second;
	if (one->box->style->order != other->box->style->order)
		return one->box->style->order < other->box->style->order ? -1 : 1;
	if (one->index != other->index)
		return one->index < other->index ? -1 : 1;
	return 0;
}

/* Searches one layer (a positioned box, or the root's normal flow) for text, then for a block when asked. */
static const struct layout_box *
hit_in(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int what)
{
	const struct layout_box *found;
	const struct layout_box *block;

	/* The text alone. */
	if (what != HIT_ANY)
		return hit_box(tree, box, x, y, 0);

	/* The text first, else the topmost block, found in one walk. */
	block = NULL;
	found = hit_any(tree, box, x, y, 0, &block);
	if (found != NULL)
		return found;
	return block;
}

/*
 * Searches a box painted as a whole (a layer, a float, an inline block, an item) once for what hit_box and then hit_block
 * find in it: reports the text hit_box finds, else NULL with *block set to the box hit_block finds (left as it is when
 * there is none).
 */
static const struct layout_box *
hit_any(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	const struct layout_box **block)
{
	struct hit_flow flow;
	const struct layout_box *found;

	/* The box and its flow, each phase apart. */
	flow.block = NULL;
	flow.floated = NULL;
	flow.atomic = NULL;
	found = hit_any_flow(tree, box, x, y, depth, &flow);
	if (found != NULL)
		return found;

	/* In-flow inline content (text, inline-blocks, flex/grid items) paints above floats and block backgrounds. */
	if (flow.atomic != NULL)
		return flow.atomic;
	if (flow.floated != NULL)
		*block = flow.floated;
	else if (flow.block != NULL)
		*block = flow.block;
	return NULL;
}

/*
 * Searches a block of a flow and what is inside it in tree order, as hit_box and hit_flow_block do together: reports the
 * first text hit_box finds (the walk ends there), and keeps in flow the last box of each phase hit_flow_block finds on the
 * way.  A layered box is searched in its own turn, and one position-visibility hides cannot be hit.
 */
static const struct layout_box *
hit_any_flow(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	struct hit_flow *flow)
{
	const struct layout_box *child;
	const struct layout_box *found;
	int inside;
	int clipped;
	int far;

	/* Stops at the depth the layout stops at, and at boxes that are not blocks. */
	if (depth > LAYOUT_DEPTH_MAX)
		return NULL;
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return NULL;

	/* A box position-visibility hides cannot be hit. */
	if (layout_box_unseen(box))
		return NULL;

	/* The point where the box is laid out, its scale undone (nothing is under it in a box scaled to nothing, nor outside its clip-path). */
	if (!hit_unscale(box, &x, &y) || hit_clip_path_out(tree, box, x, y))
		return NULL;

	/* The box itself only inside its border box, its content only inside its padding box when it clips its overflow. */
	inside = hit_inside(box, x, y);
	clipped = hit_clipped_out(box, x, y);
	if (!inside && clipped)
		return NULL;
	if (inside && hit_target(tree, box))
		flow->block = box;
	if (clipped)
		return NULL;

	/* A block of lines: floats and inline-blocks among its content, then the fragment under the point. */
	if (box->children_inline) {
		found = hit_any_inline(tree, box, box, x, y, depth, flow);
		if (found != NULL)
			flow->atomic = found;
		found = hit_lines(tree, box, x, y, NULL, NULL, NULL, 0, box->line_count);
		if (found != NULL)
			flow->atomic = found;
		return NULL;
	}

	/* The items of a flex or grid container, from the one painted last. */
	if (hit_is_items(box)) {
		found = hit_any_items(tree, box, x, y, depth, flow);
		if (found != NULL)
			flow->atomic = found;
		return NULL;
	}

	/* The children in tree order: later siblings overwrite earlier hits in the same painting phase. */
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (layout_is_layered(child))
			continue;
		if (child->floating != CSS_FLOAT_NONE) {
			found = hit_any(tree, child, x, y, depth + 1, &flow->floated);
			if (found != NULL)
				flow->floated = found;
		} else {
			found = hit_any_flow(tree, child, x, y, depth + 1, flow);
			if (found != NULL)
				flow->atomic = found;
		}
	}
	return NULL;
}

/* Searches the floats and inline blocks among a block's inline content in tree order for both hit_inline_floats and hit_flow_inline (inline boxes are searched through). */
static const struct layout_box *
hit_any_inline(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	struct hit_flow *flow)
{
	const struct layout_box *child;
	const struct layout_box *found;
	int far;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return NULL;

	/* A float or an inline block as a whole (a layered one is searched in its own turn); an inline box searched through. */
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (child->out_of_flow || layout_is_layered(child))
			continue;
		if (child->floating != CSS_FLOAT_NONE) {
			found = hit_any(tree, child, x, y, depth + 1, &flow->floated);
			if (found != NULL)
				flow->floated = found;
		} else if (child->atomic) {
			found = hit_any(tree, child, x, y, depth + 1, &flow->atomic);
			if (found != NULL)
				flow->atomic = found;
		} else if (!hit_inline_clip_out(tree, block, child, x, y, 0)) {
			found = hit_any_inline(tree, block, child, x, y, depth + 1, flow);
			if (found != NULL)
				flow->atomic = found;
		}
	}
	return NULL;
}

/*
 * Searches the items of a flex or grid container from the one painted last for both hit_items' searches: the text, which an
 * item without text over the point ends (hit_item), and the topmost block among the items that are not layered.
 */
static const struct layout_box *
hit_any_items(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth,
	struct hit_flow *flow)
{
	struct hit_slot *slots;
	const struct layout_box *child;
	const struct layout_box *item;
	const struct layout_box *found;
	const struct layout_box *top;
	size_t count;
	size_t index;
	int ordered;
	int text;
	int far;

	/* The number of items, and whether any of them is moved by order. */
	count = 0;
	ordered = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->style->order != 0)
			ordered = 1;
		count++;
	}
	if (count == 0)
		return NULL;

	/* Without memory for a list, the two searches one after the other. */
	slots = malloc(count * sizeof(*slots));
	if (slots == NULL) {
		found = hit_items_unsorted(tree, box, x, y, depth, 1);
		if (found != NULL)
			return found;
		top = hit_items_unsorted(tree, box, x, y, depth, 0);
		if (top != NULL)
			flow->atomic = top;
		return NULL;
	}
	index = 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		slots[index].box = child;
		slots[index].index = index;
		index++;
	}
	if (ordered)
		qsort(slots, count, sizeof(*slots), hit_slot_compare);

	/* From the item painted last, until the text is found or covered and the topmost block is found. */
	found = NULL;
	top = NULL;
	text = 1;
	for (index = count; index > 0 && (text || top == NULL); index--) {
		item = slots[index - 1U].box;
		far = hit_far(tree, item, y);
		if (far)
			continue;
		if (layout_is_layered(item))
			continue;
		if (text && top == NULL)
			found = hit_any(tree, item, x, y, depth + 1, &top);
		else if (text)
			found = hit_box(tree, item, x, y, depth + 1);
		else
			top = hit_block(tree, item, x, y, depth + 1);
		if (found != NULL)
			break;
		if (text && hit_item_covers(tree, item, x, y))
			text = 0;
	}
	free(slots);
	if (found != NULL)
		return found;
	if (top != NULL)
		flow->atomic = top;
	return NULL;
}

/* Searches one turn of a layer: the whole box, its own border box only (its background turn), or what is inside it (its content turn). */
static const struct layout_box *
hit_turn(
	const struct layout_tree *tree,
	const struct layout_stack_entry *turn,
	layout_unit x,
	layout_unit y,
	int what,
	struct hit_band *hint)
{
	const struct layout_box *box;
	const struct layout_box *found;

	/* The point where the layer is painted, its ancestors' scales undone (it is painted apart from them). */
	box = turn->box;
	if (!hit_into(box, NULL, &x, &y))
		return NULL;

	/* The whole box (a positioned inline replaced one where its line put it). */
	if (box->kind == LAYOUT_REPLACED)
		return hit_replaced_turn(tree, box, x, y);
	if (box->kind == LAYOUT_INLINE)
		return turn->part != LAYOUT_STACK_BACKGROUND ? hit_inline_turn(tree, box, x, y, what, hint) : NULL;
	if (turn->part == LAYOUT_STACK_WHOLE)
		return hit_in(tree, box, x, y, what);

	/* The content: its text and the blocks inside it, the box itself being hit in its background turn. */
	if (turn->part == LAYOUT_STACK_CONTENT) {
		found = hit_in(tree, box, x, y, what);
		return found == box ? NULL : found;
	}

	/* The background: the box itself when its border box holds the point and a block is wanted. */
	if (what != HIT_ANY || layout_box_unseen(box) || !hit_target(tree, box) || !hit_unscale(box, &x, &y) || !hit_inside(box, x, y) ||
	    hit_clip_path_out(tree, box, x, y))
		return NULL;
	return box;
}

/* Searches a point as hit_search does, making the reaches when they are due (and checking their answer when that is asked). */
static const struct layout_box *
hit_ordered(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y,
	int what)
{
	const struct layout_box *found;
	const struct layout_box *walked;
	struct layout_tree *own;
	uint64_t serial;

	/* The reaches of the boxes, once enough searches without them have been made. */
	hit_reach_keep(tree);
	found = hit_search(tree, x, y, what);

	/* Without the check, or without reaches to check, that is the answer. */
	wb_once_run(&hit_check_once, hit_check_read, NULL);
	if (!hit_check || tree->hit_serial < 2U)
		return found;

	/* The same search with every box looked at, then the reaches as they were. */
	own = (struct layout_tree *)tree;
	serial = own->hit_serial;
	own->hit_serial = 1;
	walked = hit_search(tree, x, y, what);
	own->hit_serial = serial;

	/* The two must be one. */
	if (walked != found) {
		fprintf(stderr, "layout: a point is hit in another box without the reaches (%d, %d)\n", x, y);
		abort();
	}

	/* The box found, or NULL. */
	return found;
}

/* Reads whether the answers of the searches are checked, once. */
static void
hit_check_read(
	void *argument)
{
	const char *value;

	UNUSED_PARAMETER(argument);
	value = getenv("BROWSER_LAYOUT_HIT_CHECK");
	hit_check = value != NULL && strcmp(value, "1") == 0;
}

/* Searches the layers from the one painted last down to the first, the normal flow in its place among them. */
static const struct layout_box *
hit_search(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y,
	int what)
{
	const struct layout_box *found;
	const struct layout_stack_entry *order;
	const struct layout_stack_entry *turn;
	struct hit_band hint;
	size_t count;
	size_t flow_index;
	size_t index;
	int far;

	hint.block = NULL;

	/* The positioned boxes in painting order, as the tree keeps it (without them, only the flow is searched). */
	if (layout_stacking_kept(tree, &order, &count, &flow_index) != 0) {
		count = 0;
		flow_index = 0;
	}

	/* From the top: the layers above the flow, the flow, then the layers below it. */
	found = NULL;
	for (index = count; found == NULL && index > flow_index; index--) {
		turn = &order[index - 1U];

		/* A layer the point is above or below is passed over; where a box above maps it, the point is moved first. */
		far = hit_far(tree, turn->box, y);
		if (far && !turn->box->hit_mapped)
			continue;
		if (hit_unclipped(tree, turn->box, x, y))
			found = hit_turn(tree, turn, x, y, what, &hint);
	}

	/* The flow, then the layers under it. */
	if (found == NULL)
		found = hit_in(tree, tree->root, x, y, what);
	for (index = flow_index; found == NULL && index > 0; index--) {
		turn = &order[index - 1U];
		far = hit_far(tree, turn->box, y);
		if (far && !turn->box->hit_mapped)
			continue;
		if (hit_unclipped(tree, turn->box, x, y))
			found = hit_turn(tree, turn, x, y, what, &hint);
	}

	/* The box found, or NULL. */
	return found;
}

/* Notes that a point is searched, and makes the reaches of the boxes once searches without them have looked at as many boxes as the making walks. */
static void
hit_reach_keep(
	const struct layout_tree *tree)
{
	struct layout_tree *own;
	layout_unit top;
	layout_unit bottom;
	uint64_t serial;
	int mapped;

	/* The reaches stand. */
	if (tree->hit_serial >= 2U)
		return;

	/* The searches take the tree const, and keep what they make of it in it. */
	own = (struct layout_tree *)tree;

	/* The first search since a box last moved walks the boxes as they are: a tree searched once pays nothing. */
	if (own->hit_serial == 0U) {
		own->hit_serial = 1;
		own->hit_looks = 0;
		return;
	}

	/* Making them is worth it only once the searches without them have looked at as many boxes as it walks. */
	if (own->hit_looks < own->hit_boxes)
		return;

	/* A root that hangs from another tree has boxes above it that may map it. */
	mapped = 0;
	if (own->root->parent != NULL)
		mapped = 1;

	/* Walks the boxes from the root, counting them, and then gives the tree the number they now have. */
	serial = portable_atomic_add_fetch(&hit_reach_serial, 1, PORTABLE_RELAXED);
	own->hit_boxes = 0;
	hit_reach_box(own, own->root, serial, mapped, 0, &top, &bottom);
	own->hit_serial = serial;
}

/* Finds how far up and down a point can hit a box and what is searched with it, and keeps it in the blocks. */
static void
hit_reach_box(
	struct layout_tree *tree,
	struct layout_box *box,
	uint64_t serial,
	int mapped,
	int depth,
	layout_unit *top,
	layout_unit *bottom)
{
	struct layout_paint_map map;
	struct layout_box *child;
	const struct layout_line *line;
	layout_unit child_top;
	layout_unit child_bottom;
	layout_unit low;
	layout_unit high;
	int64_t from;
	int64_t to;
	int64_t content;
	size_t index;
	unsigned axes;
	int block;
	int own_map;
	int cut;
	int child_mapped;
	int top_layer;
	int layered;

	/* Past the depth the layout stops at nothing is told, and nothing below takes the number. */
	if (depth > LAYOUT_DEPTH_MAX) {
		*top = INT32_MIN;
		*bottom = INT32_MAX;
		return;
	}

	/* One of the boxes the making walks; its reach starts empty. */
	tree->hit_boxes++;
	*top = INT32_MAX;
	*bottom = INT32_MIN;

	block = 0;
	if (box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_ANONYMOUS_BLOCK)
		block = 1;

	/* A block's border box (the x and y of a box of another kind say nothing). */
	if (block) {
		from = box->y;
		to = from + box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		hit_reach_add(from, to, top, bottom);
	}

	/* A box the painting maps (a block, or a replaced piece, which may hold boxes as an svg holds a foreignObject's) is searched where the map puts its points. */
	own_map = layout_paint_map(box, &map);

	/* Content a block clips up and down, with no margin to its clip, is not hit outside its border box. */
	cut = 0;
	if (block) {
		axes = layout_clip_axes(box);
		if ((axes & LAYOUT_CLIP_Y) != 0U && box->style->clip_margin == 0.0f && box->style->clip_margin_box == CSS_CLIP_PADDING_BOX)
			cut = 1;
	}

	/* Every child takes the number; what a point can hit of it here widens this box's reach. */
	for (child = box->first_child; child != NULL; child = child->next) {
		/* A box in the top layer has no box above it to map it. */
		child_mapped = 0;
		if (mapped || own_map)
			child_mapped = 1;
		top_layer = layout_in_top_layer(child);
		if (top_layer)
			child_mapped = 0;
		hit_reach_box(tree, child, serial, child_mapped, depth + 1, &child_top, &child_bottom);

		/* A layered box is searched in its own turn, which looks at its own reach. */
		layered = layout_is_layered(child);
		if (!cut && !layered)
			hit_reach_add(child_top, child_bottom, top, bottom);
	}

	/* The bands of its lines, outside which hit_lines searches nothing; the bands of a vertical line run across. */
	if (!cut && box->children_inline) {
		if (box->vertical_inline != 0) {
			*top = INT32_MIN;
			*bottom = INT32_MAX;
		} else {
			content = (int64_t)box->y + box->border[CSS_TOP] + box->padding[CSS_TOP];
			for (index = 0; index < box->line_count; index++) {
				line = &box->lines[index];
				hit_line_reach(box, line, &low, &high);
				from = content + line->y + low;
				to = content + line->y + line->height + high;
				hit_reach_add(from, to, top, bottom);
			}
		}
	}

	/* A box the painting maps is hit where no run of its own coordinates tells. */
	if (own_map) {
		*top = INT32_MIN;
		*bottom = INT32_MAX;
	}

	/* Blocks alone keep their reach; the others only pass theirs up. */
	if (!block)
		return;
	box->hit_top = *top;
	box->hit_bottom = *bottom;
	box->hit_mapped = (unsigned char)mapped;
	box->hit_serial = serial;
}

/* Widens a reach to take in a run up and down, or to everything when the run goes past what a layout unit counts. */
static void
hit_reach_add(
	int64_t from,
	int64_t to,
	layout_unit *top,
	layout_unit *bottom)
{
	/* A search adds in 32 bits, which wraps round past the ends: nothing of such a run can be told. */
	if (from < INT32_MIN || from > INT32_MAX || to < INT32_MIN || to > INT32_MAX) {
		*top = INT32_MIN;
		*bottom = INT32_MAX;
		return;
	}

	/* Takes the run in. */
	if ((layout_unit)from < *top)
		*top = (layout_unit)from;
	if ((layout_unit)to > *bottom)
		*bottom = (layout_unit)to;
}

/* Tells whether a point is above or below all that is searched with a block (0 when that is not known); a search without the reaches counts the box. */
static int
hit_far(
	const struct layout_tree *tree,
	const struct layout_box *box,
	layout_unit y)
{
	struct layout_tree *own;

	/* Without the reaches the search looks at the box, which counts towards making them. */
	if (tree->hit_serial < 2U) {
		own = (struct layout_tree *)tree;
		own->hit_looks++;
		return 0;
	}

	/* Only a block whose reach stands tells anything. */
	if (box->kind != LAYOUT_BLOCK && box->kind != LAYOUT_ANONYMOUS_BLOCK)
		return 0;
	if (box->hit_serial != tree->hit_serial)
		return 0;

	/* Above it, or below it (a reach with no lower end takes in the last unit as well). */
	if (y < box->hit_top)
		return 1;
	if (box->hit_bottom != INT32_MAX && y >= box->hit_bottom)
		return 1;

	/* Inside the reach: the box is searched. */
	return 0;
}

/* Searches the floats and the inline blocks among a block's inline content for the text under a point. */
static const struct layout_box *
hit_inline_floats(
	const struct layout_tree *tree,
	const struct layout_box *block,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *found;
	int far;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return NULL;

	/* A float or an inline block is searched like a block; an inline box is searched through. */
	for (child = box->first_child; child != NULL; child = child->next) {
		far = hit_far(tree, child, y);
		if (far)
			continue;
		if (child->out_of_flow || layout_is_layered(child))
			continue;
		if (child->floating != CSS_FLOAT_NONE || child->atomic) {
			found = hit_box(tree, child, x, y, depth + 1);
		} else if (!layout_is_layered(child) && !hit_inline_clip_out(tree, block, child, x, y, 0)) {
			found = hit_inline_floats(tree, block, child, x, y, depth + 1);
		} else {
			found = NULL;
		}

		/* The first text found. */
		if (found != NULL)
			return found;
	}

	/* No float has text under the point. */
	return NULL;
}

/* Tells whether a box can be the target of the pointer: not pointer-events: none, not visibility: hidden, not inert, and inside what blocks the document. */
static int
hit_target(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_box *around;

	/* What the box's own style refuses. */
	if (box->style->pointer_events == CSS_POINTER_NONE || box->style->visibility != 0 || box->style->inert != 0)
		return 0;

	/* What a shown view transition captured is not in its place (the pseudo-elements that stand for it are). */
	if (tree->transition != NULL && tree->transition->show && hit_captured(tree, box))
		return 0;

	/* Nothing blocks the document. */
	if (tree->modal == NULL)
		return 1;

	/* Inside the blocking element's box (a ::backdrop is its element's). */
	for (around = hit_backdrop_owner(box); around != NULL; around = around->parent) {
		if (around->node == &tree->modal->node)
			return 1;
	}

	/* Outside it. */
	return 0;
}

/*
 * Tells whether a box is painted by a shown view transition's images and not
 * where it stands: a box the transition has a name of, or one inside it, or any
 * box but the root element's when the root itself is captured.  The boxes of
 * the transition's own tree are never that.
 */
static int
hit_captured(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	const struct layout_transition *transition;
	const struct layout_transition_name *entry;
	const struct layout_box *around;
	int named;
	int covered;

	/* Up to the root element's box, which stands for the page even when it is captured. */
	transition = tree->transition;
	for (around = box; around->parent != NULL; around = around->parent) {
		if (around->vt_tree)
			return 0;
		named = layout_transition_named(around);
		if (!named)
			continue;
		entry = layout_transition_find(transition, layout_transition_name_of(transition, around));
		if (entry != NULL)
			return 1;
	}
	if (box->parent == NULL)
		return 0;

	/* Everything else is part of the root's image when the root is captured. */
	covered = layout_transition_covers(transition);
	return covered;
}

/* Tells whether a point is inside the padding boxes, on the axes each clips, of every box that clips a layer's painting, and what the clip-paths and clip: rect()s around it leave. */
static int
hit_unclipped(
	const struct layout_tree *tree,
	const struct layout_box *layer,
	layout_unit x,
	layout_unit y)
{
	const struct layout_box *around[LAYOUT_CLIP_DEPTH];
	const struct layout_box *up;
	layout_unit clip_x;
	layout_unit clip_y;
	int count;
	int index;

	/* Each clipping box's padding box must hold the point, where the scales of the box and its ancestors put it. */
	count = layout_layer_clips(layer, around, LAYOUT_CLIP_DEPTH);
	for (index = 0; index < count; index++) {
		clip_x = x;
		clip_y = y;
		if (!hit_into(around[index], NULL, &clip_x, &clip_y) || !hit_unscale(around[index], &clip_x, &clip_y) ||
		    hit_clipped_out(around[index], clip_x, clip_y))
			return 0;
	}

	/* A clip-path and a clip: rect() cut all that is inside their box, wherever the layer's containing block is. */
	for (up = layout_above(layer); up != NULL; up = layout_above(up)) {
		if (up->style->clip_url == NULL && up->style->clip_shape == NULL && !up->style->clip_rect)
			continue;
		clip_x = x;
		clip_y = y;
		if (!hit_into(up, NULL, &clip_x, &clip_y) || !hit_unscale(up, &clip_x, &clip_y) || hit_clip_path_out(tree, up, clip_x, clip_y))
			return 0;
	}

	/* No clip leaves it out. */
	return 1;
}

/*
 * Tells whether a point is where a box that clips its overflow paints none of
 * its content (layout_clip_area): outside its padding box, or that grown by
 * overflow-clip-margin, on an axis it clips (an axis left visible beside clip
 * is not clipped), or, clipped on both, outside the rounded corners.
 */
static int
hit_clipped_out(
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	struct layout_clip_area area;
	unsigned axes;

	/* A box that does not clip leaves its overflow everywhere. */
	axes = layout_clip_area(box, &area);
	if (axes == 0U)
		return 0;

	/* What it leaves, on each axis the box clips. */
	if ((axes & LAYOUT_CLIP_X) != 0U && (x < area.x || x >= area.x + area.width))
		return 1;
	if ((axes & LAYOUT_CLIP_Y) != 0U && (y < area.y || y >= area.y + area.height))
		return 1;

	/* The corners, cut where both axes are. */
	if (!area.rounded)
		return 0;
	return !layout_round_holds(area.x, area.y, area.width, area.height, area.radius, x, y);
}

/*
 * Moves a point from where a box is painted to where it is laid out: the
 * painting maps what is painted for the box and inside it about its origin
 * (layout_paint_map), so the point is mapped back.  Reports 0 when the box
 * is mapped to nothing, so that nothing in it is under the point.
 */
static int
hit_unscale(
	const struct layout_box *box,
	layout_unit *x,
	layout_unit *y)
{
	struct layout_paint_map map;
	float determinant;
	float dx;
	float dy;
	float back_x;
	float back_y;
	float at_x;
	float at_y;
	int found;

	/* A box that the painting does not map. */
	if (!layout_paint_map(box, &map))
		return 1;

	/* One seen in perspective: the point is mapped back through the division. */
	if (map.e != 0.0f || map.f != 0.0f || map.g != 0.0f || map.h != 0.0f) {
		found = layout_map_back(&map, (float)*x, (float)*y, &at_x, &at_y);
		if (!found)
			return 0;

		/* A box pressed almost flat: the point is farther out than a box reaches (or than a layout unit counts). */
		if (!(fabsf(at_x - (float)map.origin_x) < HIT_REACH_MAX) || !(fabsf(at_y - (float)map.origin_y) < HIT_REACH_MAX))
			return 0;
		*x = (layout_unit)at_x;
		*y = (layout_unit)at_y;
		return 1;
	}

	/* One mapped to nothing covers no point. */
	determinant = map.a * map.d - map.b * map.c;
	if (fabsf(determinant) < 1e-6f)
		return 0;
	dx = (float)(*x - map.origin_x);
	dy = (float)(*y - map.origin_y);
	back_x = (map.d * dx - map.c * dy) / determinant;
	back_y = (map.a * dy - map.b * dx) / determinant;

	/* A box pressed almost flat: the point is farther out than a box reaches (or than a layout unit counts). */
	if (!(fabsf(back_x) < HIT_REACH_MAX) || !(fabsf(back_y) < HIT_REACH_MAX))
		return 0;
	*x = map.origin_x + (layout_unit)back_x;
	*y = map.origin_y + (layout_unit)back_y;
	return 1;
}

/*
 * Moves a point from where top's own box is painted (NULL: the page) to where
 * a box inside it is painted: the scales of the box's ancestors below top and
 * of top itself are undone, the outermost first.  Reports 0 when one of them
 * is scaled to nothing.
 */
static int
hit_into(
	const struct layout_box *box,
	const struct layout_box *top,
	layout_unit *x,
	layout_unit *y)
{
	const struct layout_box *above;

	/* At top, at the root, or in the top layer, the point is where it is (a plane of a 3D context has its chain's whole map). */
	above = layout_map_above(box);
	if (box == top || above == NULL)
		return 1;

	/* The parent's place first, then the parent's own scale. */
	if (!hit_into(above, top, x, y))
		return 0;
	return hit_unscale(above, x, y);
}

/*
 * Moves a point from the page to where the box is laid out: the scales of the
 * box's ancestors and of the box itself are undone.  Reports 0 when one of
 * them is scaled to nothing, so that nothing in the box is under the point.
 */
int
layout_point_into(
	const struct layout_box *box,
	layout_unit *x,
	layout_unit *y)
{
	return hit_into(box, NULL, x, y) && hit_unscale(box, x, y);
}
