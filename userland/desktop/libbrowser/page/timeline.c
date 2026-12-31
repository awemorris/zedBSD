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
 * chain, the document's scroller, or the element itself, its axis and how
 * far it scrolls.  A sample is taken before the frame's callbacks
 * (page_timeline_tick, without laying out) and again after a layout
 * (page_timelines_settle), which asks for one more layout when a timeline
 * new to it or changed in range gives another value.  A page whose count of
 * such clocks is 0 calls none of this.
 */

#include "page/page.h"
#include "bind/internal.h"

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
};

static int page_timeline_measure(void *context, struct dom_element *element, int pseudo, struct css_timeline_state *state, int full, double *position);
static void page_timeline_find(const struct page_timeline_view *view, struct dom_element *element, int pseudo, struct css_timeline_state *state);
static const struct layout_box *page_timeline_box(const struct page_timeline_view *view, const struct dom_node *node);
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
	relayout = 0;
	css_motions_timelines_sample(window->motions_state->motions, 1, page_timeline_measure, &view, page->layout_serial, &relayout);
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
 * Without one (no box, no scroll container) the state has neither source nor
 * document.  Named and view timelines are not found yet: they stay inactive.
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
	if (state->use.kind != CSS_TIMELINE_SCROLL)
		return;
	box = page_timeline_box(view, &element->node);
	if (box == NULL)
		return;
	for (root = element->node.document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;

	/* The scroller: the document's, the element itself, or the nearest one above the subject (a pseudo-element's starts at its element). */
	if (state->use.scroller == CSS_TIMELINE_ROOT) {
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
	axis = state->use.axis;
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
