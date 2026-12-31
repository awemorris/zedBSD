/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scroll timelines of the page's animations (scroll-driven animations).
 *
 * The clocks are css/motion.c's; this measures the scroller each asks for on
 * a layout: the nearest scroll container of the subject's containing block
 * chain, the document's scroller, the element itself, or the one that gives
 * the name the animation asks for, its axis and how far it scrolls.  A name
 * is looked for in the boxes' tree (the flat tree), at the element and each
 * above it, and in what is below an element whose timeline-scope holds it;
 * the names are gathered of a layout once, when the first one is asked for.
 * View timelines are not measured yet.  A sample is taken before the frame's callbacks
 * (page_timeline_tick, without laying out) and again after a layout
 * (page_timelines_settle), which asks for one more layout when a timeline
 * new to it or changed in range gives another value.  A page whose count of
 * such clocks is 0 calls none of this.
 */

#include "page/page.h"
#include "bind/internal.h"
#include "base/stats.h"

#include <math.h>
#include <string.h>

/* What a sample measures on: the page's document or a frame's. */
struct page_timeline_view {
	struct page *page;
	/* The window whose document the scrollers are in. */
	struct bind_window *window;
	/* The layout to measure on (NULL: only where scrollers are can be read), its size and zoom. */
	const struct layout_tree *tree;
	double width;
	double height;
	double zoom;
	/* The names of this layout, and its number. */
	struct page_timeline_table *table;
	uint32_t serial;
};

/* A name one element gives one of its scroll or view timelines. */
struct page_timeline_definer {
	const struct vm_string *name;
	struct dom_element *element;
	int view;
	int axis;
	/* The nearest scope that holds the name around the element or on it (an index of the scopes; -1: none). */
	int scope;
};

/* An element whose timeline-scope holds names, and the nearest such element above it (an index of the scopes; -1: none). */
struct page_timeline_scope {
	struct dom_element *element;
	const struct css_timeline_names *names;
	int parent;
};

static int page_timeline_measure(void *context, struct dom_element *element, int pseudo, struct css_timeline_state *state, int full, double *position);
static void page_timeline_find(const struct page_timeline_view *view, struct dom_element *element, int pseudo, struct css_timeline_state *state);
static const struct layout_box *page_timeline_box(const struct page_timeline_view *view, const struct dom_node *node);
static const struct page_timeline_definer *page_timeline_named(const struct page_timeline_view *view, const struct layout_box *box, const struct vm_string *name);
static const struct page_timeline_definer *page_timeline_definer_of(const struct page_timeline_table *table, const struct dom_element *element, int scope, const struct vm_string *name);
static int page_timeline_scope_of(const struct page_timeline_table *table, const struct dom_element *element);
static int page_timeline_scoped(const struct css_timeline_names *names, const struct vm_string *name);
static int page_timeline_gather(struct page_timeline_table *table, const struct layout_box *box, int scope, int depth);
static int page_timeline_define(struct page_timeline_table *table, struct dom_element *element, const struct vm_string *name, int view, int axis, int scope);
static int page_timeline_scrolls(const struct layout_box *box);
static int page_timelines_lend(struct page *page, struct page_timeline_view *view, struct page_snap_view *lent);

/*
 * Samples the timelines before the frame's callbacks
 * (bind_host.timeline_tick).  Nothing is laid out: the page's document is
 * measured again only on a layout that stands, a frame's only after its own.
 */
void
page_timeline_tick(
	void *context,
	struct bind_window *window)
{
	struct page_timeline_view view;
	struct page_snap_view lent;
	struct css_motions *motions;
	struct page *page;
	int borrowed;

	/* The window's table: the page's own, or a frame's. */
	page = context;
	memset(&view, 0, sizeof(view));
	view.page = page;
	view.window = window;
	view.table = &page->timelines;
	view.serial = page->layout_serial;
	borrowed = 0;
	if (window->frame != NULL) {
		motions = window->motions_state != NULL ? window->motions_state->motions : NULL;
	} else {
		motions = page->motions;
		if (motions != NULL && page->laid_out && !page_needs_layout(page))
			borrowed = page_timelines_lend(page, &view, &lent);
	}
	if (motions == NULL)
		return;
	css_motions_timelines_sample(motions, 0, page_timeline_measure, &view, page->layout_serial, NULL);
	if (borrowed)
		page_snap_return(page, &lent);
}

/*
 * Samples the page's own timelines after a layout.  Returns 1 when one more
 * layout is wanted.
 */
int
page_timelines_settle(
	struct page *page)
{
	struct page_timeline_view view;
	struct page_snap_view lent;
	int relayout;
	int borrowed;

	/* Only a page with a clock on a scroll timeline. */
	if (page->motions == NULL || page->window == NULL || css_motions_timelines(page->motions) == 0U)
		return 0;
	memset(&view, 0, sizeof(view));
	view.page = page;
	view.window = page->window;
	view.table = &page->timelines;
	view.serial = page->layout_serial;
	borrowed = page_timelines_lend(page, &view, &lent);
	if (!borrowed)
		return 0;
	relayout = 0;
	css_motions_timelines_sample(page->motions, 1, page_timeline_measure, &view, page->layout_serial, &relayout);
	page_snap_return(page, &lent);
	return relayout;
}

/* Samples a frame's timelines on the layout lent of its document; returns 1 when one more layout is wanted. */
int
page_child_timelines_settle(
	struct page *page,
	struct bind_window *window,
	const struct layout_tree *tree,
	double width,
	double height,
	double zoom)
{
	struct page_timeline_view view;
	struct page_timeline_table table;
	int relayout;

	/* A frame's table. */
	if (window->motions_state == NULL || css_motions_timelines(window->motions_state->motions) == 0U)
		return 0;
	view.page = page;
	view.window = window;
	view.tree = tree;
	view.width = width;
	view.height = height;
	view.zoom = zoom;

	/* The frame's tree may be made again without the page's number moving: its names are gathered for this sample only. */
	memset(&table, 0, sizeof(table));
	view.table = &table;
	view.serial = page->layout_serial;
	relayout = 0;
	css_motions_timelines_sample(window->motions_state->motions, 1, page_timeline_measure, &view, page->layout_serial, &relayout);
	page_timeline_table_release(&table);
	return relayout;
}

/* Tells the page's window how many clocks run along scroll timelines (css_motions_watch_timelines). */
void
page_timelines_changed(
	void *context,
	unsigned count)
{
	struct page *page;

	page = context;
	if (page->window != NULL)
		page->window->timelines = count;
}

/* The same for a frame's table. */
void
page_child_timelines_changed(
	void *context,
	unsigned count)
{
	struct bind_motions *state;

	state = context;
	state->window->timelines = count;
}

/* Frees the names gathered of a layout. */
void
page_timeline_table_release(
	struct page_timeline_table *table)
{
	wb_vector_release(&table->definers);
	wb_vector_release(&table->scopes);
	table->serial = 0;
}

/* Lends the layout of the page's own document to a sample. */
static int
page_timelines_lend(
	struct page *page,
	struct page_timeline_view *view,
	struct page_snap_view *lent)
{
	int laid_out;

	laid_out = page_snap_borrow(page, page->document, lent);
	if (!laid_out)
		return 0;
	view->tree = lent->tree;
	view->width = lent->width;
	view->height = lent->height;
	view->zoom = lent->zoom;

	/* Succeeded: it is returned with page_snap_return. */
	return 1;
}

/* Measures one clock's timeline (css_timeline_measure_fn). */
static int
page_timeline_measure(
	void *context,
	struct dom_element *element,
	int pseudo,
	struct css_timeline_state *state,
	int full,
	double *position)
{
	const struct page_timeline_view *view;
	double x;
	double y;

	/* The scroller, its axis and range, on the layout. */
	view = context;
	if (full) {
		if (view->tree == NULL)
			return 0;
		page_timeline_find(view, element, pseudo, state);
	}

	/* Where the scroller is, in CSS pixels. */
	x = 0.0;
	y = 0.0;
	if (state->document) {
		bind_window_scroll(view->window, &x, &y);
	} else if (state->source != NULL) {
		x = state->source->scroll_x;
		y = state->source->scroll_y;
	}
	*position = state->horizontal ? x : y;
	return 1;
}

/*
 * Finds a timeline's scroller and how far it scrolls along the asked axis.
 * Without one (no box, no scroll container, no element that gives the name)
 * the state has neither source nor document.  View timelines are not found
 * yet: they stay inactive.
 */
static void
page_timeline_find(
	const struct page_timeline_view *view,
	struct dom_element *element,
	int pseudo,
	struct css_timeline_state *state)
{
	const struct layout_box *box;
	const struct layout_box *up;
	const struct dom_node *root;
	const struct css_style *style;
	const struct page_timeline_definer *named;
	struct page_scroll_state range;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double low;
	double high;
	double zoom;
	int vertical;
	int ranged;
	int axis;

	state->source = NULL;
	state->document = 0;
	state->origin = 0.0;
	state->range = 0.0;
	if (state->use.kind != CSS_TIMELINE_SCROLL && state->use.kind != CSS_TIMELINE_NAME)
		return;
	box = page_timeline_box(view, &element->node);
	if (box == NULL)
		return;
	for (root = element->node.document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;

	/* The scroller: the one that gives the name, the document's, the element itself, or the nearest one above the subject (a pseudo-element's starts at its element). */
	axis = state->use.axis;
	if (state->use.kind == CSS_TIMELINE_NAME) {
		named = page_timeline_named(view, box, state->use.name);
		if (named == NULL || named->view)
			return;
		axis = named->axis;
		if (&named->element->node == root) {
			state->document = 1;
		} else {
			up = page_timeline_box(view, &named->element->node);
			if (up == NULL || !page_timeline_scrolls(up))
				return;
			state->source = named->element;
		}
	} else if (state->use.scroller == CSS_TIMELINE_ROOT) {
		state->document = 1;
	} else if (state->use.scroller == CSS_TIMELINE_SELF) {
		ranged = page_script_scroll_range(view->tree, element, &range);
		if (!ranged)
			return;
		state->source = element;
	} else {
		up = box;
		if (pseudo == CSS_PSEUDO_ELEMENT_NONE)
			up = box->out_of_flow ? layout_containing_box(box) : layout_above(box);
		for (; up != NULL; up = up->out_of_flow ? layout_containing_box(up) : layout_above(up)) {
			if (up->node == NULL || up->node->type != DOM_ELEMENT || (up->node == &element->node && pseudo == CSS_PSEUDO_ELEMENT_NONE))
				continue;
			if (up->node == root)
				break;
			if (page_timeline_scrolls(up)) {
				state->source = (struct dom_element *)up->node;
				break;
			}
		}
		if (state->source == NULL)
			state->document = 1;
	}

	/* How far it scrolls each way, in CSS pixels, and the writing mode that names its axes. */
	if (state->document) {
		page_scroll_limits(view->tree, view->width, view->height, &low_x, &high_x, &low_y, &high_y);
		zoom = view->zoom;
		up = root != NULL ? page_timeline_box(view, root) : NULL;
	} else {
		ranged = page_script_scroll_range(view->tree, state->source, &range);
		if (!ranged) {
			state->source = NULL;
			return;
		}
		low_x = range.low_x;
		high_x = range.high_x;
		low_y = range.low_y;
		high_y = range.high_y;
		zoom = range.zoom;
		up = page_timeline_box(view, &state->source->node);
	}
	style = up != NULL ? up->style : NULL;
	vertical = style != NULL && style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	state->horizontal = axis == CSS_TIMELINE_X || (axis == CSS_TIMELINE_BLOCK && vertical) || (axis == CSS_TIMELINE_INLINE && !vertical);

	/* The end the scroll starts at is 0 percent: a flipped axis scrolls below it. */
	low = state->horizontal ? low_x : low_y;
	high = state->horizontal ? high_x : high_y;
	state->range = (fabs(low) > fabs(high) ? low : high) / (zoom > 0.0 ? zoom : 1.0);
}

/* A node's first box in the layout measured on (the page's own through its index). */
static const struct layout_box *
page_timeline_box(
	const struct page_timeline_view *view,
	const struct dom_node *node)
{
	const struct layout_box *box;

	if (view->tree == &view->page->layout)
		box = page_layout_box(view->page, node);
	else
		box = layout_box_of(view->tree, node);
	return box;
}

/*
 * The element whose scroll or view timeline a name asks for, from a
 * subject's box up: the first element that gives the name itself, or whose
 * timeline-scope holds it (then the last one in tree order that gives it
 * within that scope, and NULL when none does).
 */
static const struct page_timeline_definer *
page_timeline_named(
	const struct page_timeline_view *view,
	const struct layout_box *box,
	const struct vm_string *name)
{
	const struct page_timeline_definer *found;
	struct page_timeline_table *table;
	struct dom_element *element;
	int error;
	int scoped;
	int scope;

	/* The names of the layout, gathered again when it is another one. */
	table = view->table;
	if (view->tree->root == NULL)
		return NULL;
	if (table->serial == 0U || table->serial != view->serial) {
		if (table->definers.item_size == 0U) {
			wb_vector_init(&table->definers, sizeof(struct page_timeline_definer));
			wb_vector_init(&table->scopes, sizeof(struct page_timeline_scope));
		}
		wb_vector_clear(&table->definers);
		wb_vector_clear(&table->scopes);
		wb_stats_add(WB_STAT_TIMELINE_WALK_COUNT, 1);
		error = page_timeline_gather(table, view->tree->root, -1, 0);
		if (error != 0) {
			table->serial = 0;
			return NULL;
		}
		table->serial = view->serial;
	}

	/* The subject's box and each above it. */
	for (; box != NULL; box = box->parent) {
		if (box->style->timeline_names == NULL || box->pseudo != CSS_PSEUDO_ELEMENT_NONE ||
		    box->node == NULL || box->node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)box->node;
		found = page_timeline_definer_of(table, element, -1, name);
		if (found != NULL)
			return found;
		scoped = page_timeline_scoped(box->style->timeline_names, name);
		if (scoped) {
			scope = page_timeline_scope_of(table, element);
			return scope < 0 ? NULL : page_timeline_definer_of(table, NULL, scope, name);
		}
	}

	/* No element above gives the name. */
	return NULL;
}

/*
 * The last definer of a name: of an element, or (element NULL) within a
 * scope.  An element's view names are gathered before its scroll names, so
 * a scroll timeline wins over a view timeline of the same name.
 */
static const struct page_timeline_definer *
page_timeline_definer_of(
	const struct page_timeline_table *table,
	const struct dom_element *element,
	int scope,
	const struct vm_string *name)
{
	const struct page_timeline_definer *definer;
	size_t index;

	for (index = table->definers.count; index > 0U; index--) {
		definer = wb_vector_at(&table->definers, index - 1U);
		if (definer->name != name)
			continue;
		if (element != NULL ? definer->element == element : definer->scope == scope)
			return definer;
	}
	return NULL;
}

/* The scope of an element's timeline-scope; -1 when it has none gathered. */
static int
page_timeline_scope_of(
	const struct page_timeline_table *table,
	const struct dom_element *element)
{
	const struct page_timeline_scope *scope;
	size_t index;

	for (index = 0; index < table->scopes.count; index++) {
		scope = wb_vector_at(&table->scopes, index);
		if (scope->element == element)
			return (int)index;
	}
	return -1;
}

/* Tells whether an element's timeline-scope holds a name. */
static int
page_timeline_scoped(
	const struct css_timeline_names *names,
	const struct vm_string *name)
{
	int index;

	if (names->scope_all)
		return 1;
	for (index = 0; index < (int)names->scope_count; index++) {
		if (names->scope[index] == name)
			return 1;
	}
	return 0;
}

/*
 * Gathers the names and scopes of a box and the boxes below it in tree
 * order; scope is the nearest scope above (-1: none).  Returns ENOMEM when
 * one could not be kept.
 */
static int
page_timeline_gather(
	struct page_timeline_table *table,
	const struct layout_box *box,
	int scope,
	int depth)
{
	const struct css_timeline_names *names;
	const struct layout_box *child;
	struct page_timeline_scope entry;
	struct dom_element *element;
	int index;
	int error;
	int held;

	/* Stops at the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* What the box's element gives: an element's own box, not a pseudo-element's. */
	names = box->style->timeline_names;
	if (names != NULL && box->pseudo == CSS_PSEUDO_ELEMENT_NONE && box->node != NULL && box->node->type == DOM_ELEMENT) {
		element = (struct dom_element *)box->node;
		if (names->scope_count != 0U || names->scope_all) {
			held = page_timeline_scope_of(table, element);
			if (held < 0) {
				entry.element = element;
				entry.names = names;
				entry.parent = scope;
				error = wb_vector_push(&table->scopes, &entry);
				if (error != 0)
					return error;
				held = (int)table->scopes.count - 1;
			}
			scope = held;
		}

		/* A later part of a split box gives its element's names again. */
		if (box->split_of == NULL && !box->continuation) {
			for (index = 0; index < (int)names->view_count; index++) {
				error = page_timeline_define(table, element, names->view[index], 1,
				    names->view_axes != 0U ? names->view_axis[index % (int)names->view_axes] : CSS_TIMELINE_BLOCK, scope);
				if (error != 0)
					return error;
			}
			for (index = 0; index < (int)names->scroll_count; index++) {
				error = page_timeline_define(table, element, names->scroll[index], 0,
				    names->scroll_axes != 0U ? names->scroll_axis[index % (int)names->scroll_axes] : CSS_TIMELINE_BLOCK, scope);
				if (error != 0)
					return error;
			}
		}
	}

	/* Its children in order. */
	for (child = box->first_child; child != NULL; child = child->next) {
		error = page_timeline_gather(table, child, scope, depth + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded. */
	return 0;
}

/* Keeps one name an element gives (none for a NULL name), with the nearest scope that holds it. */
static int
page_timeline_define(
	struct page_timeline_table *table,
	struct dom_element *element,
	const struct vm_string *name,
	int view,
	int axis,
	int scope)
{
	const struct page_timeline_scope *held;
	struct page_timeline_definer definer;
	int scoped;

	/* none names nothing. */
	if (name == NULL)
		return 0;

	/* The nearest scope around the element (or on it) that holds the name. */
	for (; scope >= 0; scope = held->parent) {
		held = wb_vector_at(&table->scopes, (size_t)scope);
		scoped = page_timeline_scoped(held->names, name);
		if (scoped)
			break;
	}
	definer.name = name;
	definer.element = element;
	definer.view = view;
	definer.axis = axis;
	definer.scope = scope;
	return wb_vector_push(&table->definers, &definer);
}

/* Tells whether a box is a scroll container: a block whose overflow clips and is hidden, scroll or auto. */
static int
page_timeline_scrolls(
	const struct layout_box *box)
{
	int x;
	int y;

	if (box->kind != LAYOUT_BLOCK || !layout_clips(box))
		return 0;
	x = box->style->overflow_x;
	y = box->style->overflow_y;
	return x == CSS_OVERFLOW_HIDDEN || x == CSS_OVERFLOW_SCROLL || x == CSS_OVERFLOW_AUTO ||
	    y == CSS_OVERFLOW_HIDDEN || y == CSS_OVERFLOW_SCROLL || y == CSS_OVERFLOW_AUTO;
}
