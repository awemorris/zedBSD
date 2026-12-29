/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Making the styles current before the boxes are made.
 *
 * The style engine keeps the style of every element it computed, and tells the
 * page (the changed function) when a new computation comes out different from
 * the one kept; the page then marks the element for a new layout.  Computed as
 * the boxes are built, a style found different is known only after the boxes
 * above it were taken from the previous tree.  Here the styles of every element
 * the tree would be made of are brought up to date first, walking the flat tree
 * as box_build_children does: by the time the boxes are made, each element's
 * style is current and each difference has been told.
 */

#include "layout/layout.h"
#include "layout/ahead.h"

#include <errno.h>
#include <stdlib.h>

/* What the walk carries: the engine and the one style it computes into (the kept style is what the walk goes on with). */
struct restyle_walk {
	struct css_engine *css;
	struct css_style *scratch;
	struct layout_ahead *ahead;
	/* Whether the walk goes only to the elements the engine marked as stale (and the children of one it computed), not to every one. */
	int prune;
};

static int restyle_element(struct restyle_walk *walk, struct dom_element *element, const struct css_style *parent_style, int depth, int whole);
static int restyle_summary(struct restyle_walk *walk, struct dom_element *element, const struct css_style *style, int depth, int below);
static void restyle_leave(struct restyle_walk *walk, struct dom_element *element, int below);

/* Brings the styles of the element a child stands for current, and of what is below it. */
static int
restyle_child(
	struct restyle_walk *walk,
	struct dom_node *child,
	const struct css_style *style,
	int depth,
	int whole)
{
	/* Only elements have styles. */
	if (child->type != DOM_ELEMENT)
		return 0;
	return restyle_element(walk, (struct dom_element *)child, style, depth, whole);
}

/* Walks the children of a node as box_build_children does: a shadow tree's children, the nodes a slot was given (its own children when none), or the ordinary children. */
static int
restyle_children(
	struct restyle_walk *walk,
	struct dom_node *node,
	const struct css_style *style,
	int depth,
	int computed,
	int whole)
{
	struct dom_element *host;
	struct dom_node *child;
	int assigned;
	int error;
	int skip;

	/* A child with nothing marked on it or below it is current, unless its parent was computed now (the child inherits from it, and a new one has no style) or every element is visited. */
	skip = walk->prune && !whole && !computed;

	/* An element with a shadow tree stands for the shadow tree's children. */
	if (node->type == DOM_ELEMENT && ((struct dom_element *)node)->shadow_root != NULL) {
		for (child = ((struct dom_element *)node)->shadow_root->first_child; child != NULL; child = child->next) {
			if (skip && (child->change & (DOM_CHANGED_RESTYLE | DOM_CHANGED_RESTYLE_BELOW)) == 0U)
				continue;
			error = restyle_child(walk, child, style, depth, whole);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* A slot of a shadow tree stands for the nodes its host gave it. */
	if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT)) {
		host = dom_shadow_host(dom_tree_root(node));
		if (host != NULL) {
			assigned = 0;
			for (child = dom_slot_next_assigned((struct dom_element *)node, NULL); child != NULL;
			    child = dom_slot_next_assigned((struct dom_element *)node, child)) {
				assigned = 1;
				if (skip && (child->change & (DOM_CHANGED_RESTYLE | DOM_CHANGED_RESTYLE_BELOW)) == 0U)
					continue;
				error = restyle_child(walk, child, style, depth, whole);
				if (error != 0)
					return error;
			}
			if (assigned)
				return 0;
		}
	}

	/* Each child. */
	for (child = node->first_child; child != NULL; child = child->next) {
		if (skip && (child->change & (DOM_CHANGED_RESTYLE | DOM_CHANGED_RESTYLE_BELOW)) == 0U)
			continue;
		error = restyle_child(walk, child, style, depth, whole);
		if (error != 0)
			return error;
	}
	return 0;
}

/*
 * Brings the style of an element current, and the styles below it unless no box of theirs is made.  whole says that
 * every element below is visited (a shadow host's tree: a change in it is marked on the host alone; a tree whose styles
 * all went stale, marked on its top alone).
 */
static int
restyle_element(
	struct restyle_walk *walk,
	struct dom_element *element,
	const struct css_style *parent_style,
	int depth,
	int whole)
{
	const struct css_style *style;
	int computed;
	int contents;
	int childless;
	int closed;
	int below;
	int error;

	/* Boxes past the depth limit are dropped (the depth is counted as box_build_element does). */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* Whether the style is computed now, and the mark of the element is taken (a mark set while it is computed is for the next walk). */
	computed = !css_engine_style_current(walk->css, element);
	element->node.change &= ~DOM_CHANGED_RESTYLE;

	/* Whether every element below is visited: the caller's, or a tree marked whole (its elements carry no marks of their own); the top of such a tree may be current before the walk (a style read earlier computed it), so the chain of computed elements alone does not lead to the ones below it. */
	below = whole || (element->node.change & DOM_CHANGED_RESTYLE_SUBTREE) != 0U;

	/* The style, current: kept by the engine (ENOENT when it keeps none); what it marks below the element is marked up to the element alone. */
	element->node.document->restyle_computing = &element->node;
	error = layout_ahead_restyle(walk->ahead, walk->css, element, parent_style, !computed, walk->scratch, &style);
	element->node.document->restyle_computing = NULL;
	if (error != 0)
		return error;

	/* A column group's columns have styles a table's layout reads (box_build_element). */
	if (style->display == CSS_DISPLAY_TABLE_COLUMN && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_COLGROUP)) {
		struct dom_node *child;

		/* Every column is visited: what is marked below is taken now (as below an element walked into). */
		dom_changes_take_restyle_below(&element->node);
		for (child = element->node.first_child; child != NULL; child = child->next) {
			if (child->type != DOM_ELEMENT || !dom_element_is(child, DOM_NS_HTML, DOM_TAG_COL))
				continue;
			error = restyle_element(walk, (struct dom_element *)child, style, depth + 1, below);
			if (error != 0)
				return error;
		}
		return 0;
	}

	/* display: none makes no box, for the element or its children (a table column neither). */
	if (style->display == CSS_DISPLAY_NONE || style->display == CSS_DISPLAY_TABLE_COLUMN) {
		restyle_leave(walk, element, below);
		return 0;
	}

	/* An element without boxes for its children but a list box (display: contents lets the root keep its own box, as box_build_element does). */
	contents = style->display == CSS_DISPLAY_CONTENTS && depth > 0;
	childless = layout_element_restyle_childless(element, contents);
	if (!childless) {
		/* One whose content content-visibility skips has none either. */
		childless = layout_element_skips(element, style, parent_style);
	}
	if (childless) {
		restyle_leave(walk, element, below);
		return 0;
	}

	/* A closed details element has boxes for its first summary alone. */
	error = layout_details_closed(walk->css, element, style, &closed);
	if (error != 0)
		return error;
	if (closed) {
		error = restyle_summary(walk, element, style, depth + 1, below);
		return error;
	}

	/* The styles of the root's descendants are computed ahead, before the walk asks for them (not for a walk that goes only to the marked ones). */
	if (depth == 0 && !walk->prune)
		layout_ahead_run(walk->ahead, element, style, depth + 1);

	/* What is marked below is taken now, after the style was computed (the children it retired are visited now); a style computed below marks no higher than its own element. */
	dom_changes_take_restyle_below(&element->node);

	/* The children inherit from this style (a display: contents element's children do too). */
	return restyle_children(walk, &element->node, style, depth + 1, computed, below || element->shadow_root != NULL);
}

/*
 * Brings the styles of the first summary of a closed details element current, and leaves the element's other children,
 * which make no boxes, with the marks they have (restyle_leave) for the walk that finds the element open.
 */
static int
restyle_summary(
	struct restyle_walk *walk,
	struct dom_element *element,
	const struct css_style *style,
	int depth,
	int below)
{
	struct dom_node *child;
	unsigned marked;
	int error;

	/* What is marked below is taken as the walk goes to the summary, and given back: some of it may be left. */
	marked = element->node.change & DOM_CHANGED_RESTYLE_BELOW;
	dom_changes_take_restyle_below(&element->node);

	/* The first summary among the children: a later one is content. */
	for (child = element->node.first_child; child != NULL; child = child->next) {
		if (!dom_element_is(child, DOM_NS_HTML, DOM_TAG_SUMMARY))
			continue;
		error = restyle_child(walk, child, style, depth, below);
		if (error != 0)
			return error;
		break;
	}
	element->node.change |= marked;
	restyle_leave(walk, element, below);
	return 0;
}

/*
 * Leaves an element the walk does not go into with its marks below, and with a mark that every element below is to be
 * visited when the walk does go into it, when some of them may have gone stale with no mark of their own: the walk
 * visits every element (the engine could not tell which went stale), or the walk was to visit all below this one.
 */
static void
restyle_leave(
	struct restyle_walk *walk,
	struct dom_element *element,
	int below)
{
	if (!walk->prune || below)
		element->node.change |= DOM_CHANGED_RESTYLE_SUBTREE;
}

/*
 * Brings the style of every element a tree of the document would be made of up
 * to date, in the order and with the parents' styles the tree is built with.
 * An element whose style comes out different from the one kept is told to the
 * page by the engine (css_engine_set_changed) as it is made.  The walk goes
 * on past it: it is not stopped by a change.  The elements of an <svg> and of
 * an <object> shown as an image are walked too (the images are not looked up
 * here), which can only make more styles current than the tree needs.
 * The engine marks the elements whose kept style went stale or was never kept
 * (dom_changes_mark_restyle), and the walk then goes only to them, to the
 * children of an element it computed, and to the ones with a mark below; the
 * whole tree of an element with a shadow tree or of one marked with all below
 * it, and every element when the engine cannot tell which went stale.  What is
 * not walked into (display: none, an element without boxes for its children,
 * the content of a closed details) keeps its marks for the walk that gets
 * there.  The styles are computed ahead only by a walk that visits every
 * element.
 * Returns 0 when every style is current, ENOENT when the engine keeps no
 * styles (the walk stops: nothing was gained), or the error of a computation.
 */
int
layout_restyle(
	struct css_engine *css,
	struct dom_document *document)
{
	struct restyle_walk walk;
	struct dom_node *node;
	int error;

	/* The one style the walk computes into. */
	walk.css = css;
	walk.scratch = malloc(sizeof(*walk.scratch));
	if (walk.scratch == NULL)
		return ENOMEM;

	/* Whether every element is visited, or only the ones the engine marked. */
	walk.prune = !css_engine_restyle_begin(css);

	/* The styles may be computed ahead of the walk; without memory for it the walk computes them itself. */
	walk.ahead = NULL;
	error = layout_ahead_open(css, document, LAYOUT_AHEAD_RESTYLE, 0, 0, &walk.ahead);
	if (error != 0)
		walk.ahead = NULL;

	/* The root element is the first element of the document (box_build_tree takes it too). */
	error = 0;
	for (node = document->node.first_child; node != NULL; node = node->next) {
		if (node->type != DOM_ELEMENT)
			continue;
		error = restyle_element(&walk, (struct dom_element *)node, NULL, 0, 0);
		break;
	}
	layout_ahead_close(walk.ahead);
	free(walk.scratch);

	/* A walk that stopped early leaves elements unvisited with their marks taken: the next one visits every element. */
	if (error != 0)
		css_engine_restyle_abort(css);
	return error;
}
