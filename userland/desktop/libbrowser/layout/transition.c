/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * View transitions (https://drafts.csswg.org/css-view-transitions-1/): the names a transition has and where
 * their boxes are, measured from a laid out tree.  The tree of pseudo-elements itself is built with the boxes
 * (box.c) and painted from the snapshots (paint/list.c).
 */

#include "layout/layout.h"
#include "paint/paint.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct layout_box *transition_node_box(const struct layout_box *box, const struct dom_node *node, int depth);
static void transition_matrix_move(double *matrix, double x, double y);
static void transition_matrix_paint(double *matrix, const struct layout_paint_map *paint);
static void transition_matrix_apply(double *matrix, const double *step);
static int transition_collect(const struct layout_tree *tree, const struct layout_box *box, struct layout_transition *transition, int old_state, int depth);
static struct layout_transition_name *transition_add(struct layout_transition *transition, struct vm_string *name);
static void transition_rect(const struct layout_box *box, struct layout_rect *rect);
static void transition_sort(const struct layout_tree *tree, struct layout_transition *transition);

/* Tells whether a box may be captured by a name of its own: a block, a replaced box or an inline one of an element or of a pseudo-element. */
int
layout_transition_named(
	const struct layout_box *box)
{
	/* A box of a pseudo-element has no node, for a name to be made from. */
	if (box->style->view_transition_name == NULL)
		return 0;
	if (box->node == NULL && (box->pseudo == CSS_PSEUDO_ELEMENT_NONE || vm_string_equal_ascii(box->style->view_transition_name, "match-element")))
		return 0;
	return box->kind == LAYOUT_BLOCK || box->kind == LAYOUT_REPLACED || box->kind == LAYOUT_INLINE;
}

/* Tells whether the shown tree has the page's own new picture, so that the page is not painted under it. */
int
layout_transition_covers(
	const struct layout_transition *transition)
{
	size_t index;

	/* The root's new state is one of the names. */
	for (index = 0; index < transition->count; index++) {
		if (transition->names[index].has_new && transition->names[index].new_is_root)
			return 1;
	}

	/* None: the page is live. */
	return 0;
}

/*
 * The name a box has in a transition: its view-transition-name, or for match-element a name made from its
 * element (the same one in both states), or NULL.
 */
struct vm_string *
layout_transition_name_of(
	const struct layout_transition *transition,
	const struct layout_box *box)
{
	struct vm_string *name;
	char text[48];
	uint16_t units[48];
	size_t index;
	int length;

	name = box->style->view_transition_name;
	if (name == NULL || transition->heap == NULL || !vm_string_equal_ascii(name, "match-element"))
		return name;
	length = snprintf(text, sizeof(text), "-ua-match-%llx", (unsigned long long)(uintptr_t)box->node);
	for (index = 0; index < (size_t)length; index++)
		units[index] = (uint16_t)text[index];
	return vm_atom_from_units(transition->heap, units, (size_t)length);
}

/* Finds the entry of a name (NULL when the transition has none). */
struct layout_transition_name *
layout_transition_find(
	const struct layout_transition *transition,
	const struct vm_string *name)
{
	size_t index;

	if (transition == NULL || name == NULL)
		return NULL;
	for (index = 0; index < transition->count; index++) {
		if (transition->names[index].name != NULL && vm_string_equal(transition->names[index].name, name))
			return &transition->names[index];
	}
	return NULL;
}

/* Finds the box of a name in a laid out tree (NULL: none). */
const struct layout_box *
layout_transition_box(
	const struct layout_transition *transition,
	const struct layout_box *box,
	const struct vm_string *name,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *found;

	if (depth > LAYOUT_DEPTH_MAX || box->vt_tree)
		return NULL;
	if (box->parent != NULL && layout_transition_named(box) &&
	    vm_string_equal(layout_transition_name_of(transition, box), name))
		return box;
	for (child = box->first_child; child != NULL; child = child->next) {
		found = layout_transition_box(transition, child, name, depth + 1);
		if (found != NULL)
			return found;
	}
	return NULL;
}

/* Frees what a transition holds (not the transition itself). */
void
layout_transition_release(
	struct layout_transition *transition)
{
	size_t index;

	for (index = 0; index < transition->count; index++) {
		paint_snapshot_release(transition->names[index].old_image);
		free(transition->names[index].look);
		free(transition->names[index].old_backdrop);
	}
	free(transition->names);
	free(transition->rules);
	memset(transition, 0, sizeof(*transition));
}

/* Adds an entry for a name at the end. */
static struct layout_transition_name *
transition_add(
	struct layout_transition *transition,
	struct vm_string *name)
{
	struct layout_transition_name *grown;
	struct layout_transition_name *entry;
	size_t capacity;

	if (transition->count == transition->capacity) {
		capacity = transition->capacity == 0 ? 8U : transition->capacity * 2U;
		grown = realloc(transition->names, capacity * sizeof(*grown));
		if (grown == NULL)
			return NULL;
		transition->names = grown;
		transition->capacity = capacity;
	}
	entry = &transition->names[transition->count++];
	memset(entry, 0, sizeof(*entry));
	entry->name = name;
	return entry;
}

/* A box's border box in the document. */
static void
transition_rect(
	const struct layout_box *box,
	struct layout_rect *rect)
{
	rect->x = box->x;
	rect->y = box->y;
	rect->width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
	rect->height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
}

/*
 * The rectangle of a named inline box: the union of the border boxes it has on its lines (its decoration's
 * where it has one, else the text it holds).  Returns 0 when it has none, or its block's lines run vertically.
 */
static int
transition_inline_rect(
	const struct layout_box *inline_box,
	struct layout_rect *rect)
{
	const struct layout_box *block;
	const struct layout_box *up;
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	const struct layout_decoration *decoration;
	layout_unit left;
	layout_unit top;
	layout_unit x0;
	layout_unit x1;
	layout_unit y0;
	layout_unit y1;
	layout_unit baseline;
	layout_unit minimum_x;
	layout_unit minimum_y;
	layout_unit maximum_x;
	layout_unit maximum_y;
	size_t index;
	size_t item;
	int found;
	int own;

	block = inline_box->parent;
	while (block != NULL && block->kind == LAYOUT_INLINE)
		block = block->parent;
	if (block == NULL || block->vertical_inline || block->lines == NULL)
		return 0;
	left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	minimum_x = 0;
	minimum_y = 0;
	maximum_x = 0;
	maximum_y = 0;
	found = 0;
	for (index = 0; index < block->line_count; index++) {
		line = &block->lines[index];
		baseline = top + line->y + line->baseline;

		/* The box's own decoration on this line: its border box. */
		own = 0;
		for (item = 0; item < line->decoration_count; item++) {
			decoration = &line->decorations[item];
			if (decoration->box != inline_box)
				continue;
			x0 = left + line->left + decoration->x;
			x1 = x0 + decoration->width;
			if (decoration->has_left)
				x0 += inline_box->margin[CSS_LEFT];
			if (decoration->has_right)
				x1 -= inline_box->margin[CSS_RIGHT];
			y0 = baseline + decoration->shift - decoration->ascent - inline_box->padding[CSS_TOP] - inline_box->border[CSS_TOP];
			y1 = baseline + decoration->shift + decoration->descent + inline_box->padding[CSS_BOTTOM] + inline_box->border[CSS_BOTTOM];
			if (x1 <= x0)
				continue;
			own = 1;
			if (!found || x0 < minimum_x)
				minimum_x = x0;
			if (!found || y0 < minimum_y)
				minimum_y = y0;
			if (!found || x1 > maximum_x)
				maximum_x = x1;
			if (!found || y1 > maximum_y)
				maximum_y = y1;
			found = 1;
		}
		if (own)
			continue;

		/* No decoration: the text of the box on this line. */
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			if (fragment->edge != 0 || fragment->width <= 0)
				continue;
			for (up = fragment->box; up != NULL && up != block && up != inline_box; up = up->parent)
				;
			if (up != inline_box)
				continue;
			x0 = left + line->left + fragment->x;
			x1 = x0 + fragment->width;
			y0 = baseline + fragment->shift - fragment->ascent;
			y1 = baseline + fragment->shift + fragment->descent;
			if (!found || x0 < minimum_x)
				minimum_x = x0;
			if (!found || y0 < minimum_y)
				minimum_y = y0;
			if (!found || x1 > maximum_x)
				maximum_x = x1;
			if (!found || y1 > maximum_y)
				maximum_y = y1;
			found = 1;
		}
	}
	if (!found)
		return 0;
	rect->x = minimum_x;
	rect->y = minimum_y;
	rect->width = maximum_x - minimum_x;
	rect->height = maximum_y - minimum_y;
	return 1;
}

/* A named box's border box in the document (an inline box's is the union of what it covers on its lines); 0 when it has none. */
int
layout_transition_box_rect(
	const struct layout_box *box,
	struct layout_rect *rect)
{
	if (box->kind == LAYOUT_INLINE)
		return transition_inline_rect(box, rect);
	transition_rect(box, rect);
	return 1;
}

/*
 * Maps a named box's border box, as it is painted without its own transform, from its top left (CSS px) to the
 * viewport the tree was laid out at: through its own transform with its parent's perspective, those of everything
 * above it, and the page's scroll (the groups of the transition are in the viewport, and stay with it).  The map
 * is 3 by 3 in row order, its last row 0 0 1 but for a perspective.  size gets the border box's width and height,
 * at no place.  Returns 0 when the box has no rectangle.
 */
int
layout_transition_map(
	const struct layout_tree *tree,
	const struct layout_box *box,
	double map[9],
	struct layout_rect *size)
{
	const struct layout_box *up;
	struct layout_paint_map paint;
	struct layout_rect rect;
	double step[9];
	int found;
	int mapped;
	int index;

	/* Where the layout put it, which its own translation is in already. */
	found = layout_transition_box_rect(box, &rect);
	if (!found)
		return 0;
	transition_matrix_move(map, (double)layout_to_px(rect.x), (double)layout_to_px(rect.y));

	/* Each map the painting applies to it, the nearest first. */
	for (up = box; up != NULL; up = layout_map_above(up)) {
		mapped = layout_paint_map(up, &paint);
		if (!mapped)
			continue;
		transition_matrix_paint(step, &paint);
		transition_matrix_apply(map, step);
	}

	/* From the corner the page is scrolled to. */
	transition_matrix_move(step, -(double)layout_to_px(tree->scroll_x), -(double)layout_to_px(tree->scroll_y));
	transition_matrix_apply(map, step);

	/* The last element is 1 where there is one to divide by (a map that presses the box to nothing is kept as it is). */
	if (fabs(map[8]) > 1e-9 && map[8] != 1.0) {
		double scale;

		scale = map[8];
		for (index = 0; index < 9; index++)
			map[index] /= scale;
	}

	/* The size alone. */
	size->x = 0;
	size->y = 0;
	size->width = rect.width;
	size->height = rect.height;

	/* Succeeded: the box is mapped. */
	return 1;
}

/* Tells whether a node is one a transition captured, in either state. */
int
layout_transition_captured(
	const struct layout_transition *transition,
	const struct dom_node *node)
{
	size_t index;

	/* Each name's two elements. */
	if (node == NULL)
		return 0;
	for (index = 0; index < transition->count; index++) {
		if (transition->names[index].old_node == node || transition->names[index].new_node == node)
			return 1;
	}

	/* None is it. */
	return 0;
}

/*
 * The box a name's new image shows: the box that has the name now, or the captured element's once it has the name
 * no longer (NULL: none).
 */
const struct layout_box *
layout_transition_live_box(
	const struct layout_transition *transition,
	const struct layout_box *root,
	const struct layout_transition_name *entry)
{
	const struct layout_box *box;

	box = layout_transition_box(transition, root, entry->name, 0);
	if (box == NULL && entry->new_node != NULL)
		box = transition_node_box(root, entry->new_node, 0);
	return box;
}

/* Finds the box of an element below a box (itself included; NULL: none). */
static const struct layout_box *
transition_node_box(
	const struct layout_box *box,
	const struct dom_node *node,
	int depth)
{
	const struct layout_box *child;
	const struct layout_box *found;

	/* The transition's own boxes are none of the page's. */
	if (depth > LAYOUT_DEPTH_MAX || box->vt_tree)
		return NULL;
	if (box->node == node && box->node_element && box->pseudo == CSS_PSEUDO_ELEMENT_NONE)
		return box;
	for (child = box->first_child; child != NULL; child = child->next) {
		found = transition_node_box(child, node, depth + 1);
		if (found != NULL)
			return found;
	}
	return NULL;
}

/* Makes a 3 by 3 matrix that moves. */
static void
transition_matrix_move(
	double *matrix,
	double x,
	double y)
{
	int index;

	for (index = 0; index < 9; index++)
		matrix[index] = index % 4 == 0 ? 1.0 : 0.0;
	matrix[2] = x;
	matrix[5] = y;
}

/*
 * Makes the 3 by 3 matrix, over document coordinates in CSS px, of a map the painting applies about its origin in
 * layout units.
 */
static void
transition_matrix_paint(
	double *matrix,
	const struct layout_paint_map *paint)
{
	double unit;
	double x;
	double y;
	int row;

	/* About the origin's place, in px: the moves shrink to px and the divisions are per px. */
	unit = (double)LAYOUT_UNIT;
	x = (double)paint->origin_x / unit;
	y = (double)paint->origin_y / unit;
	matrix[0] = (double)paint->a;
	matrix[1] = (double)paint->c;
	matrix[2] = (double)paint->e / unit;
	matrix[3] = (double)paint->b;
	matrix[4] = (double)paint->d;
	matrix[5] = (double)paint->f / unit;
	matrix[6] = (double)paint->g * unit;
	matrix[7] = (double)paint->h * unit;
	matrix[8] = 1.0;

	/* Move there after the map, and back before it. */
	for (row = 0; row < 3; row++) {
		matrix[row] += x * matrix[6 + row];
		matrix[3 + row] += y * matrix[6 + row];
	}
	for (row = 0; row < 3; row++)
		matrix[row * 3 + 2] -= x * matrix[row * 3] + y * matrix[row * 3 + 1];
}

/* Applies a step after a matrix: the product with the step on the left, into the matrix. */
static void
transition_matrix_apply(
	double *matrix,
	const double *step)
{
	double product[9];
	int column;
	int row;

	for (row = 0; row < 3; row++) {
		for (column = 0; column < 3; column++)
			product[row * 3 + column] = step[row * 3] * matrix[column] + step[row * 3 + 1] * matrix[3 + column] + step[row * 3 + 2] * matrix[6 + column];
	}
	memcpy(matrix, product, sizeof(product));
}

/*
 * Finds the boxes with a view-transition-name below a box, in tree order, and records each in the transition:
 * the old state makes entries, the new one marks them.  A name two boxes share makes the transition fail.
 */
static int
transition_collect(
	const struct layout_tree *tree,
	const struct layout_box *box,
	struct layout_transition *transition,
	int old_state,
	int depth)
{
	const struct layout_box *child;
	struct layout_transition_name *entry;
	struct layout_rect rect;
	struct vm_string *name;
	double map[9];
	int error;

	if (depth > LAYOUT_DEPTH_MAX)
		return 0;
	if (box->vt_tree)
		return 0;
	if (layout_transition_named(box) && box->style->display != CSS_DISPLAY_NONE && !box->fragmented &&
	    layout_transition_map(tree, box, map, &rect)) {
		name = layout_transition_name_of(transition, box);
		entry = layout_transition_find(transition, name);
		if (box->parent == NULL) {
			/* The root is the whole viewport. */
			transition_matrix_move(map, 0.0, 0.0);
			rect.x = 0;
			rect.y = 0;
			rect.width = tree->viewport_width;
			rect.height = tree->viewport_height;
		}
		if (old_state) {
			if (entry != NULL && entry->has_old)
				return EEXIST;
			entry = transition_add(transition, name);
			if (entry == NULL)
				return ENOMEM;
			entry->has_old = 1;
			entry->is_root = box->parent == NULL;
			entry->old_rect = rect;
			memcpy(entry->old_map, map, sizeof(map));
			entry->old_node = box->node_element && box->pseudo == CSS_PSEUDO_ELEMENT_NONE && box->parent != NULL ? box->node : NULL;
			entry->classes = box->style->view_transition_class;
		} else {
			if (entry != NULL && entry->has_new)
				return EEXIST;
			if (entry == NULL) {
				entry = transition_add(transition, name);
				if (entry == NULL)
					return ENOMEM;
			}
			entry->has_new = 1;
			entry->new_is_root = box->parent == NULL;
			entry->new_rect = rect;
			memcpy(entry->new_map, map, sizeof(map));
			entry->new_node = box->node_element && box->pseudo == CSS_PSEUDO_ELEMENT_NONE && box->parent != NULL ? box->node : NULL;
			entry->classes = box->style->view_transition_class;
		}
	}
	for (child = box->first_child; child != NULL; child = child->next) {
		error = transition_collect(tree, child, transition, old_state, depth + 1);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Measures a laid out tree for a transition: with old_state, makes an entry for the root and each named box
 * (the old rectangles); otherwise marks the entries whose boxes are in the tree and adds the ones new to it.
 * Fails (EEXIST) when two boxes have one name.
 */
int
layout_transition_measure(
	const struct layout_tree *tree,
	struct layout_transition *transition,
	int old_state)
{
	size_t index;
	int error;

	if (tree->root == NULL)
		return EINVAL;
	if (!old_state) {
		for (index = 0; index < transition->count; index++) {
			transition->names[index].has_new = 0;
			transition->names[index].new_node = NULL;
		}
	}
	error = transition_collect(tree, tree->root, transition, old_state, 0);
	if (error != 0)
		return error;
	transition_sort(tree, transition);

	/* The names of the tree to be shown are numbered in its order, which their animations are listed in. */
	if (!old_state && transition->serials != NULL) {
		for (index = 0; index < transition->count; index++) {
			*transition->serials = *transition->serials % CSS_PSEUDO_SERIAL_MAX + 1U;
			transition->names[index].serial = *transition->serials;
		}
	}
	return 0;
}

/*
 * Puts the entries in the order their boxes are painted in (the groups stack that way): the boxes of the normal
 * flow in tree order, between the positioned boxes below them and above them in their stacking order.  The root
 * stays first.
 */
static void
transition_sort(
	const struct layout_tree *tree,
	struct layout_transition *transition)
{
	struct wb_vector order;
	struct layout_transition_name held;
	const struct layout_box *box;
	const struct layout_box *named;
	const struct layout_box *layer;
	size_t flow_index;
	size_t first;
	size_t index;
	size_t other;
	size_t slot;
	double *keys;
	double key;

	first = transition->count != 0 && transition->names[0].is_root ? 1U : 0U;
	if (transition->count < first + 2U)
		return;
	wb_vector_init(&order, sizeof(struct layout_stack_entry));
	if (layout_stacking_order(tree, &order, &flow_index) != 0) {
		wb_vector_release(&order);
		return;
	}
	keys = calloc(transition->count, sizeof(*keys));
	if (keys == NULL) {
		wb_vector_release(&order);
		return;
	}
	for (index = first; index < transition->count; index++) {
		keys[index] = (double)flow_index - 0.5 + (double)index / 100000.0;
		named = layout_transition_box(transition, tree->root, transition->names[index].name, 0);
		if (named == NULL)
			continue;

		/* An inline box paints in the flow of its block: after the layer it is in. */
		for (box = named; box != NULL; box = box->parent) {
			for (slot = 0; slot < order.count; slot++) {
				layer = ((const struct layout_stack_entry *)wb_vector_at(&order, slot))->box;
				if (layer == box)
					break;
			}
			if (slot < order.count) {
				keys[index] = (double)slot + (box == named ? 0.0 : 0.5);
				break;
			}
			if (named->kind != LAYOUT_INLINE)
				break;
		}
	}

	/* An insertion sort keeps equal keys in the order they came. */
	for (index = first + 1U; index < transition->count; index++) {
		held = transition->names[index];
		key = keys[index];
		for (other = index; other > first && keys[other - 1] > key; other--) {
			transition->names[other] = transition->names[other - 1];
			keys[other] = keys[other - 1];
		}
		transition->names[other] = held;
		keys[other] = key;
	}
	free(keys);
	wb_vector_release(&order);
}
