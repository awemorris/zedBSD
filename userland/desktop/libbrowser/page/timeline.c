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
 * A view timeline's subject is the element (the one that gives the name, for a
 * named one) and its scroller the nearest above it; where its border box
 * enters and leaves the scrollport, less the insets, is measured along the
 * axis (css/timeline.c makes the ranges of it).  A sample is taken before the frame's callbacks
 * (page_timeline_tick, without laying out) and again after a layout
 * (page_timelines_settle), which asks for one more layout when a timeline
 * new to it or changed in range gives another value.  A page whose count of
 * such clocks is 0 calls none of this.  The ScrollTimeline and ViewTimeline
 * objects scripts hold are measured by the same rules (page_timeline_script)
 * and sampled at the same two places (bind_timeline_sample).
 */

#include "page/page.h"
#include "bind/internal.h"
#include "base/stats.h"

#include <errno.h>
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
	/* A view timeline's view-timeline-inset for the name (auto for a scroll timeline). */
	struct css_length inset[2];
	/* The nearest scope that holds the name around the element or on it (an index of the scopes; -1: none). */
	int scope;
};

/*
 * Where an element stands in the layout measured on: a box of its own (or of
 * its pseudo-element), or for a shape drawn in an svg's picture, which has
 * none, the svg's box and the shape's rectangle in it.
 */
struct page_timeline_place {
	const struct layout_box *box;
	/* Nonzero when the box is the element's, and rect is not set. */
	int own;
	struct layout_rect rect;
};

/* An element whose timeline-scope holds names, and the nearest such element above it (an index of the scopes; -1: none). */
struct page_timeline_scope {
	struct dom_element *element;
	const struct css_timeline_names *names;
	int parent;
};

/*
 * A sticky box between a view timeline's subject and its scroller, along the
 * axis, in the layout's pixels: where the two ends of its move begin (lead:
 * the start of its border box from the start of the scrollport at scroll 0,
 * less its offset; trail: the end of it, past the end offset) and how far it
 * may move back (low) and on (high).
 */
struct page_timeline_stick {
	double lead;
	double trail;
	double low;
	double high;
	int has_lead;
	int has_trail;
};

/* The most sticky boxes whose moves are followed. */
#define PAGE_TIMELINE_STICKY	8

/* The insets of a view timeline that names none. */
static const struct css_length page_timeline_auto_inset[2] = { { 0.0f, CSS_UNIT_AUTO, 0.0f }, { 0.0f, CSS_UNIT_AUTO, 0.0f } };

static int page_timeline_measure(void *context, struct dom_element *element, int pseudo, struct css_timeline_state *state, int full, double *position);
static void page_timeline_find(const struct page_timeline_view *view, struct dom_element *element, int pseudo, struct css_timeline_state *state);
static int page_timeline_place(const struct page_timeline_view *view, const struct dom_element *element, struct page_timeline_place *place);
static int page_timeline_subject(const struct page_timeline_view *view, const struct dom_element *element, int pseudo, struct page_timeline_place *place);
static const struct layout_box *page_timeline_above(const struct layout_box *box);
static struct dom_element *page_timeline_nearest(const struct layout_box *up, const struct dom_node *self, const struct dom_node *root);
static int page_timeline_rect(const struct page_timeline_view *view, const struct layout_box *box, const struct dom_node *node, struct layout_rect *rect);
static int page_timeline_edges(const struct page_timeline_view *view, const struct page_timeline_place *place, const struct dom_element *subject, const struct css_length *insets, double zoom, struct css_timeline_state *state);
static void page_timeline_stuck(const struct page_timeline_place *place, const struct layout_box *source, int horizontal, double offset, double port, int flipped, double *edges);
static double page_timeline_held(const struct page_timeline_stick *stick, double scroll);
static double page_timeline_unstuck(const struct page_timeline_stick *stick, double at, int latest);
static const struct layout_box *page_timeline_box(const struct page_timeline_view *view, const struct dom_node *node);
static const struct page_timeline_definer *page_timeline_named(const struct page_timeline_view *view, const struct layout_box *box, const struct vm_string *name);
static const struct page_timeline_definer *page_timeline_definer_of(const struct page_timeline_table *table, const struct dom_element *element, int scope, const struct vm_string *name);
static int page_timeline_scope_of(const struct page_timeline_table *table, const struct dom_element *element);
static int page_timeline_scoped(const struct css_timeline_names *names, const struct vm_string *name);
static int page_timeline_gather(struct page_timeline_table *table, const struct layout_box *box, int scope, int depth);
static int page_timeline_define(struct page_timeline_table *table, struct dom_element *element, const struct vm_string *name, int view, int axis, const struct css_length *inset, int scope);
static int page_timeline_scrolls(const struct layout_box *box);
static int page_timelines_lend(struct page *page, struct dom_document *document, struct page_timeline_view *view, struct page_snap_view *lent);
static int page_timeline_insets(const struct page_timeline_view *view, const struct bind_timeline_query *query, struct css_length *insets);
static int page_timeline_length(const struct page_timeline_view *view, const struct bind_timeline_query *query, double *length);
static struct dom_element *page_timeline_scrolling(const struct page_timeline_view *view);
static int page_timeline_potentially_scrolls(const struct layout_box *box);
static void page_timelines_tell(struct bind_window *window, struct css_motions *motions);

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
			borrowed = page_timelines_lend(page, page->document, &view, &lent);
	}
	if (motions != NULL) {
		css_motions_timelines_sample(motions, 0, page_timeline_measure, &view, page->layout_serial, NULL);
	}
	if (borrowed)
		page_snap_return(page, &lent);
	if (motions != NULL)
		page_timelines_tell(window, motions);

	/* The timelines scripts hold read where their scrollers are; a frame's are measured again each time (serial 0). */
	if (window->script_timelines != 0U)
		(void)bind_timeline_sample(window, 0, window->frame != NULL ? 0U : page->layout_serial);
}

/*
 * Samples the page's own timelines after a layout.  Returns 1 when one more
 * layout is wanted.
 */
int
page_timelines_settle(
	struct page *page)
{
	int relayout;

	/* Only a page with a clock on a scroll timeline. */
	if (page->window == NULL)
		return 0;
	relayout = page_timelines_settle_clocks(page, 1);
	if (page->motions != NULL)
		page_timelines_tell(page->window, page->motions);

	/* The timelines scripts hold are sampled on this layout too. */
	if (page->window->script_timelines != 0U && bind_timeline_sample(page->window, 1, page->layout_serial))
		relayout = 1;
	return relayout;
}

/*
 * Samples the clocks of the page's CSS animations on progress timelines after
 * a layout (phase 1), or after one a script forced (phase 2: only those not
 * measured yet, so that a script's question is answered without measuring one
 * a second time).  Returns 1 when one more layout is wanted.
 */
int
page_timelines_settle_clocks(
	struct page *page,
	int phase)
{
	struct page_timeline_view view;
	struct page_snap_view lent;
	int relayout;
	int borrowed;

	if (page->motions == NULL || css_motions_timelines(page->motions) == 0U)
		return 0;
	memset(&view, 0, sizeof(view));
	view.page = page;
	view.window = page->window;
	view.table = &page->timelines;
	view.serial = page->layout_serial;
	borrowed = page_timelines_lend(page, page->document, &view, &lent);
	if (!borrowed)
		return 0;
	relayout = 0;
	css_motions_timelines_sample(page->motions, phase, page_timeline_measure, &view, page->layout_serial, &relayout);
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

	/* The timelines scripts hold, measured again on this layout (serial 0). */
	relayout = 0;
	if (window->script_timelines != 0U)
		relayout = bind_timeline_sample(window, 1, 0U);

	/* A frame's table. */
	if (window->motions_state == NULL || css_motions_timelines(window->motions_state->motions) == 0U)
		return relayout;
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
	css_motions_timelines_sample(window->motions_state->motions, 1, page_timeline_measure, &view, page->layout_serial, &relayout);
	page_timeline_table_release(&table);
	page_timelines_tell(window, window->motions_state->motions);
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
		page->window->timelines = count + page->window->script_timelines;
}

/* The same for a frame's table. */
void
page_child_timelines_changed(
	void *context,
	unsigned count)
{
	struct bind_motions *state;

	state = context;
	state->window->timelines = count + state->window->script_timelines;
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

/*
 * Measures the timeline a script holds (bind_host.script_timeline): 1 when it
 * is active, 0 when it is inactive (another document, no box, no scroll
 * container, nothing to scroll), -1 when only a layout could tell and none is
 * wanted.  A frame's document is laid out for every measure.  A query of a
 * length (query->length_text) gives 1 with measure->length alone.
 */
int
page_timeline_script(
	void *context,
	struct bind_window *window,
	const struct bind_timeline_query *query,
	struct bind_timeline_measure *measure)
{
	struct page_timeline_view view;
	struct page_snap_view lent;
	struct css_timeline_state state;
	struct dom_element *element;
	struct page *page;
	double position;
	int borrowed;
	int active;
	int found;

	/* The element measured: a scroll timeline's scroller or a view timeline's subject, of this window's document. */
	page = context;
	element = query->source != NULL ? query->source : query->subject;
	if (query->length_text != NULL && query->subject != NULL)
		element = query->subject;
	if (element == NULL || element->node.document != window->document)
		return 0;
	if (!query->layout && window->frame == NULL && (!page->laid_out || page_needs_layout(page)))
		return -1;

	/* The layout it is measured on. */
	memset(&view, 0, sizeof(view));
	view.page = page;
	view.window = window;
	view.table = &page->timelines;
	borrowed = page_timelines_lend(page, window->document, &view, &lent);
	if (!borrowed)
		return 0;
	view.serial = page->layout_serial;

	/* A length in the style of the element's box. */
	if (query->length_text != NULL) {
		memset(measure, 0, sizeof(*measure));
		active = page_timeline_length(&view, query, &measure->length);
		page_snap_return(page, &lent);
		return active;
	}

	/* The timeline, as scroll() or view() of the element would ask for it. */
	memset(&state, 0, sizeof(state));
	state.use.axis = query->axis;
	found = 1;
	if (query->source != NULL) {
		state.use.kind = CSS_TIMELINE_SCROLL;
		state.use.scroller = query->source == page_timeline_scrolling(&view) ? CSS_TIMELINE_ROOT : CSS_TIMELINE_SELF;
	} else {
		state.use.kind = CSS_TIMELINE_VIEW;
		found = page_timeline_insets(&view, query, state.use.inset);
	}
	if (found)
		page_timeline_find(&view, element, CSS_PSEUDO_ELEMENT_NONE, &state);

	/* One with a scroller and something to run along is active: where it is, and the points it runs between. */
	active = found && (state.source != NULL || state.document) && fabs(state.range) > 0.01;
	if (active) {
		memset(measure, 0, sizeof(*measure));
		(void)page_timeline_measure(&view, element, CSS_PSEUDO_ELEMENT_NONE, &state, 0, &position);
		measure->direction = state.range < 0.0 ? -1 : 1;
		measure->scroll = measure->direction * position;
		measure->horizontal = state.horizontal;
		measure->scroller = state.document ? NULL : state.source;
		if (state.view) {
			memcpy(measure->edge, state.edge, sizeof(measure->edge));
			measure->scroll_length = state.scroll_length;
		} else {
			measure->edge[3] = fabs(state.range);
		}
	}
	page_snap_return(page, &lent);
	return active;
}

/*
 * The element a view timeline of subject scrolls in, or with subject NULL the
 * one document.scrollingElement names (bind_host.script_timeline_source); NULL
 * for none.
 */
struct dom_element *
page_timeline_script_source(
	void *context,
	struct bind_window *window,
	struct dom_element *subject)
{
	struct page_timeline_view view;
	struct page_snap_view lent;
	struct page_timeline_place place;
	const struct layout_box *up;
	const struct dom_node *root;
	struct dom_element *element;
	struct page *page;
	int borrowed;
	int found;

	/* The layout of this window's document. */
	page = context;
	if (subject != NULL && subject->node.document != window->document)
		return NULL;
	memset(&view, 0, sizeof(view));
	view.page = page;
	view.window = window;
	view.table = &page->timelines;
	borrowed = page_timelines_lend(page, window->document, &view, &lent);
	if (!borrowed)
		return NULL;

	/* The nearest scroll container above the subject, the document's scroller without one; none for a subject with no box. */
	element = NULL;
	if (subject == NULL) {
		element = page_timeline_scrolling(&view);
	} else {
		found = page_timeline_place(&view, subject, &place);
		if (found) {
			for (root = window->document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
				continue;
			up = place.own ? page_timeline_above(place.box) : place.box;
			element = page_timeline_nearest(up, &subject->node, root);
			if (element == NULL)
				element = page_timeline_scrolling(&view);
		}
	}
	page_snap_return(page, &lent);
	return element;
}

/*
 * Tells the window's animation events of the clocks on progress timelines
 * whose phase or iteration a sample changed (op 7 of the animation hook).  The
 * changes are listed first, as telling one may move the table.
 */
static void
page_timelines_tell(
	struct bind_window *window,
	struct css_motions *motions)
{
	const struct css_timeline_change *change;
	struct wb_vector changes;
	struct wb_vector elements;
	vm_value element;
	size_t mark;
	size_t index;
	int error;

	if (css_motions_timelines(motions) == 0U)
		return;
	wb_vector_init(&changes, sizeof(struct css_timeline_change));
	wb_vector_init(&elements, sizeof(vm_value));
	(void)css_motions_timelines_changes(motions, &changes);

	/* The elements are kept alive while the hook runs (it may collect). */
	mark = vm_pin_enter(window->realm->heap);
	error = 0;
	for (index = 0; index < changes.count && error == 0; index++) {
		change = wb_vector_at(&changes, index);
		element = vm_value_cell(&change->element->node.cell);
		error = wb_vector_push(&elements, &element);
	}
	if (error == 0) {
		vm_pin_wb_vector(window->realm->heap, &elements);
		for (index = 0; index < changes.count; index++) {
			change = wb_vector_at(&changes, index);
			(void)bind_animation_sync(window, 7, change->element, NULL, (double)change->serial, (double)change->phase, change->iteration, 0U);
		}
	}
	vm_pin_leave(window->realm->heap, mark);
	wb_vector_release(&elements);
	wb_vector_release(&changes);
}

/*
 * Writes an edge of the animation-range of an element's CSS animation from a
 * script's text, computed with the element's style (bind_host.css_animation_range).
 * Gives ENOENT for an element with no window or box (it has no animation).
 */
int
page_css_animation_range(
	void *context,
	struct dom_element *element,
	uint32_t serial,
	int end,
	const uint16_t *units,
	size_t length)
{
	struct page_timeline_view view;
	struct page_snap_view lent;
	struct page_timeline_place place;
	struct css_range_edge edge;
	struct css_motions *motions;
	struct bind_window *window;
	struct css_engine *engine;
	struct page *page;
	int borrowed;
	int width;
	int height;
	int error;
	int found;

	/* The window of the element's document, and the layout of it. */
	page = context;
	window = element->node.document->view;
	if (window == NULL)
		return ENOENT;
	memset(&view, 0, sizeof(view));
	view.page = page;
	view.window = window;
	view.table = &page->timelines;
	borrowed = page_timelines_lend(page, window->document, &view, &lent);
	if (!borrowed)
		return ENOENT;

	/* The edge, with the element's box's style. */
	error = ENOENT;
	found = page_timeline_place(&view, element, &place);
	engine = page->css;
	if (window->frame != NULL && bind_window_child_styles(window, &engine, &width, &height) != 0)
		engine = NULL;
	if (found && place.box->style != NULL && engine != NULL)
		error = css_engine_timeline_edge(engine, units, length, place.box->style, end, &edge);
	page_snap_return(page, &lent);
	if (error != 0)
		return error;

	/* The clock of the window's table. */
	motions = page->motions;
	if (window->frame != NULL)
		motions = window->motions_state != NULL ? window->motions_state->motions : NULL;
	if (motions == NULL)
		return ENOENT;
	error = css_motions_animation_range(motions, serial, end, &edge);
	if (error != 0)
		return error;
	if (window->frame != NULL) {
		window->motions_state->control_clean = 0;
		window->motions_state->wake = 1;
	} else {
		page->motions_control_clean = 0;
	}
	(void)bind_rendering_request(window);

	/* Succeeded: the edge is written. */
	return 0;
}

/* Computes a script's view timeline's insets with the style of its subject's box; returns 0 without a box or a cascade. */
static int
page_timeline_insets(
	const struct page_timeline_view *view,
	const struct bind_timeline_query *query,
	struct css_length *insets)
{
	struct page_timeline_place place;
	struct css_engine *engine;
	int width;
	int height;
	int status;
	int found;
	int slot;

	/* The subject's box and the cascade of its document. */
	found = page_timeline_place(view, query->subject, &place);
	if (!found || place.box->style == NULL)
		return 0;
	engine = view->page->css;
	if (view->window->frame != NULL) {
		status = bind_window_child_styles(view->window, &engine, &width, &height);
		if (status != 0)
			return 0;
	}
	if (engine == NULL)
		return 0;

	/* Each inset as the text gives it. */
	for (slot = 0; slot < 2; slot++) {
		status = css_engine_timeline_inset(engine, query->inset[slot], query->inset_length[slot], place.box->style, &insets[slot]);
		if (status != 0)
			return 0;
	}
	return 1;
}

/*
 * Computes the pixels a query's offset of animation-range stands for, with the
 * style of the box of its subject (of its source without one); returns 0
 * without a box or a cascade, or for a text that is not an offset.
 */
static int
page_timeline_length(
	const struct page_timeline_view *view,
	const struct bind_timeline_query *query,
	double *length)
{
	struct page_timeline_place place;
	struct css_range_edge edge;
	struct css_engine *engine;
	struct dom_element *element;
	double zoom;
	int width;
	int height;
	int status;
	int found;

	/* The element's box and the cascade of its document. */
	element = query->subject != NULL ? query->subject : query->source;
	found = page_timeline_place(view, element, &place);
	if (!found || place.box->style == NULL)
		return 0;
	engine = view->page->css;
	if (view->window->frame != NULL) {
		status = bind_window_child_styles(view->window, &engine, &width, &height);
		if (status != 0)
			return 0;
	}
	if (engine == NULL)
		return 0;

	/* The offset as an edge of the range computes it, in the layout's pixels and back. */
	status = css_engine_timeline_edge(engine, query->length_text, query->length_text_length, place.box->style, 0, &edge);
	if (status != 0 || edge.name != CSS_RANGE_PLAIN)
		return 0;
	zoom = view->zoom > 0.0 ? view->zoom : 1.0;
	*length = (double)css_length_at(&edge.offset, (float)(query->length_basis * zoom)) / zoom;
	return 1;
}

/* The element document.scrollingElement names: the root, or in quirks mode the body unless it and the root both scroll. */
static struct dom_element *
page_timeline_scrolling(
	const struct page_timeline_view *view)
{
	const struct dom_node *root;
	struct dom_node *body;
	int found;
	int scrolls;

	/* The document element. */
	for (root = view->window->document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;
	if (root == NULL || view->window->document->quirks != DOM_QUIRKS)
		return (struct dom_element *)root;

	/* In quirks mode, its first body; one that scrolls by itself (as the root does) leaves none. */
	for (body = root->first_child; body != NULL; body = body->next) {
		found = dom_element_is(body, DOM_NS_HTML, DOM_TAG_BODY);
		if (found)
			break;
	}
	if (body == NULL)
		return NULL;
	scrolls = page_timeline_potentially_scrolls(page_timeline_box(view, root)) &&
	    page_timeline_potentially_scrolls(page_timeline_box(view, body));
	if (scrolls)
		return NULL;

	/* Succeeded: the body stands for the document's scroller. */
	return (struct dom_element *)body;
}

/* Tells whether a box's overflow is other than visible and clip on either axis. */
static int
page_timeline_potentially_scrolls(
	const struct layout_box *box)
{
	int x;
	int y;

	if (box == NULL || box->style == NULL)
		return 0;
	x = box->style->overflow_x;
	y = box->style->overflow_y;
	return (x != CSS_OVERFLOW_VISIBLE && x != CSS_OVERFLOW_CLIP) || (y != CSS_OVERFLOW_VISIBLE && y != CSS_OVERFLOW_CLIP);
}

/* Lends the layout of a document of the page's agent to a sample. */
static int
page_timelines_lend(
	struct page *page,
	struct dom_document *document,
	struct page_timeline_view *view,
	struct page_snap_view *lent)
{
	int laid_out;

	laid_out = page_snap_borrow(page, document, lent);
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
 * Finds a timeline's scroller and how far it scrolls along the asked axis, and
 * for a view timeline where its subject crosses the scrollport.  Without one
 * (no box, no scroll container, no element that gives the name) the state has
 * neither source nor document.
 */
static void
page_timeline_find(
	const struct page_timeline_view *view,
	struct dom_element *element,
	int pseudo,
	struct css_timeline_state *state)
{
	const struct layout_box *up;
	const struct dom_node *root;
	const struct css_style *style;
	const struct page_timeline_definer *named;
	const struct css_length *insets;
	struct page_timeline_place place;
	struct page_timeline_place subject;
	struct dom_element *measured;
	struct page_scroll_state range;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double low;
	double high;
	double zoom;
	double sign;
	double length;
	int vertical;
	int ranged;
	int found;
	int axis;
	int behind;

	state->source = NULL;
	state->document = 0;
	state->origin = 0.0;
	state->range = 0.0;
	state->view = 0;
	memset(state->edge, 0, sizeof(state->edge));
	state->port = 0.0;
	state->scroll_length = 0.0;
	state->zoom = 1.0;
	state->subject = NULL;
	state->named = state->use.kind == CSS_TIMELINE_SCROLL ? 1 : (state->use.kind == CSS_TIMELINE_VIEW ? 2 : 0);
	state->axis = state->use.axis;
	if (state->use.kind != CSS_TIMELINE_SCROLL && state->use.kind != CSS_TIMELINE_NAME && state->use.kind != CSS_TIMELINE_VIEW)
		return;
	found = page_timeline_place(view, element, &place);
	if (!found)
		return;
	for (root = element->node.document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
		continue;

	/* The subject of a view timeline, and the insets it is measured with: the element's own view(). */
	measured = NULL;
	insets = NULL;
	behind = pseudo;
	axis = state->use.axis;
	if (state->use.kind == CSS_TIMELINE_VIEW) {
		measured = element;
		insets = state->use.inset;
	}

	/* The scroller: the one that gives the name, the document's, the element itself, or the nearest one above the subject (a pseudo-element's starts at its element). */
	if (state->use.kind == CSS_TIMELINE_NAME) {
		named = page_timeline_named(view, place.box, state->use.name);
		if (named == NULL)
			return;
		axis = named->axis;
		state->named = named->view ? 2 : 1;
		state->axis = axis;
		if (named->view) {
			state->subject = named->element;
			/* A named view timeline's subject is the element that gives the name. */
			measured = named->element;
			insets = named->inset;
			behind = CSS_PSEUDO_ELEMENT_NONE;
		} else if (&named->element->node == root) {
			state->document = 1;
		} else {
			up = page_timeline_box(view, &named->element->node);
			if (up == NULL || !page_timeline_scrolls(up))
				return;
			state->source = named->element;
		}
	} else if (state->use.kind == CSS_TIMELINE_SCROLL && state->use.scroller == CSS_TIMELINE_ROOT) {
		state->document = 1;
	} else if (state->use.kind == CSS_TIMELINE_SCROLL && state->use.scroller == CSS_TIMELINE_SELF) {
		ranged = page_script_scroll_range(view->tree, element, &range);
		if (!ranged)
			return;
		state->source = element;
	} else if (state->use.kind == CSS_TIMELINE_SCROLL) {
		up = place.own && pseudo == CSS_PSEUDO_ELEMENT_NONE ? page_timeline_above(place.box) : place.box;
		state->source = page_timeline_nearest(up, pseudo == CSS_PSEUDO_ELEMENT_NONE ? &element->node : NULL, root);
		if (state->source == NULL)
			state->document = 1;
	}

	/* A view timeline's scroller is the nearest one above its subject. */
	if (measured != NULL) {
		found = page_timeline_subject(view, measured, behind, &subject);
		if (!found)
			return;
		up = subject.own ? page_timeline_above(subject.box) : subject.box;
		state->source = page_timeline_nearest(up, behind == CSS_PSEUDO_ELEMENT_NONE ? &measured->node : NULL, root);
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
	zoom = zoom > 0.0 ? zoom : 1.0;
	state->zoom = zoom;
	style = up != NULL ? up->style : NULL;
	vertical = style != NULL && style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
	state->horizontal = axis == CSS_TIMELINE_X || (axis == CSS_TIMELINE_BLOCK && vertical) || (axis == CSS_TIMELINE_INLINE && !vertical);

	/* The end the scroll starts at is 0 percent: a flipped axis scrolls below it. */
	low = state->horizontal ? low_x : low_y;
	high = state->horizontal ? high_x : high_y;
	state->range = (fabs(low) > fabs(high) ? low : high) / zoom;
	if (measured == NULL)
		return;

	/* A view timeline runs from where its subject enters what is seen to where it leaves, also on a scroller with no overflow. */
	sign = state->range < 0.0 ? -1.0 : 1.0;
	state->scroll_length = fabs(state->range);
	found = page_timeline_edges(view, &subject, measured, insets, zoom, state);
	length = state->edge[3] - state->edge[0];
	state->origin = sign * state->edge[0];
	state->range = found && length > 0.01 ? sign * length : 0.0;
}

/* Where an element stands: its first box, or for a shape drawn in an svg's picture its svg's.  Returns 0 without either. */
static int
page_timeline_place(
	const struct page_timeline_view *view,
	const struct dom_element *element,
	struct page_timeline_place *place)
{
	const struct layout_box *svg;
	struct page_svg_place picture;
	int found;

	/* A box of its own. */
	memset(place, 0, sizeof(*place));
	place->box = page_timeline_box(view, &element->node);
	if (place->box != NULL) {
		place->own = 1;
		return 1;
	}

	/* A shape in a picture stands where the picture puts it, in the svg's box. */
	if (element->ns != DOM_NS_SVG)
		return 0;
	found = page_svg_element_place(view->tree, element, &place->rect, &svg, &picture);
	if (!found)
		return 0;
	place->box = svg;

	/* Succeeded: the svg's box stands for it. */
	return 1;
}

/* Where a view timeline's subject stands: an element's box, or its pseudo-element's.  Returns 0 without one. */
static int
page_timeline_subject(
	const struct page_timeline_view *view,
	const struct dom_element *element,
	int pseudo,
	struct page_timeline_place *place)
{
	const struct layout_box *child;
	int found;

	/* The element's. */
	found = page_timeline_place(view, element, place);
	if (!found || pseudo == CSS_PSEUDO_ELEMENT_NONE)
		return found;

	/* A pseudo-element's box is a child of its element's. */
	if (!place->own)
		return 0;
	for (child = place->box->first_child; child != NULL; child = child->next) {
		if (child->pseudo == pseudo)
			break;
	}
	if (child == NULL)
		return 0;
	place->box = child;

	/* Succeeded: the pseudo-element's box. */
	return 1;
}

/* The box a box is placed in: its containing block out of the flow, its parent's box otherwise (NULL: none). */
static const struct layout_box *
page_timeline_above(
	const struct layout_box *box)
{
	const struct layout_box *up;

	/* A box out of the flow moves with its containing block. */
	if (box->out_of_flow)
		up = layout_containing_box(box);
	else
		up = layout_above(box);
	return up;
}

/*
 * The nearest scroll container from a box up, the box included, that is not
 * of the element self (NULL: any); NULL at the root element, whose scroller is
 * the document's.
 */
static struct dom_element *
page_timeline_nearest(
	const struct layout_box *up,
	const struct dom_node *self,
	const struct dom_node *root)
{
	int scrolls;

	/* Each box up to the root element's. */
	for (; up != NULL; up = page_timeline_above(up)) {
		if (up->node == NULL || up->node->type != DOM_ELEMENT || up->node == self)
			continue;
		if (up->node == root)
			break;
		scrolls = page_timeline_scrolls(up);
		if (scrolls)
			return (struct dom_element *)up->node;
	}

	/* The document's. */
	return NULL;
}

/*
 * The border box of an element's box where the layout placed it (the rectangle
 * of its line pieces for an inline one).  Returns 0 without one.
 */
static int
page_timeline_rect(
	const struct page_timeline_view *view,
	const struct layout_box *box,
	const struct dom_node *node,
	struct layout_rect *rect)
{
	int split;
	int in_line;
	int found;

	/* A block, and a replaced box that stands as a block, have a place of their own. */
	split = layout_inline_split(box);
	in_line = box->parent != NULL && box->parent->children_inline;
	if ((box->kind == LAYOUT_BLOCK && !split) || (box->kind == LAYOUT_REPLACED && !in_line)) {
		rect->x = box->x;
		rect->y = box->y;
		rect->width = box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT];
		rect->height = box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM];
		return 1;
	}

	/* The pieces of lines are found by the element, which a pseudo-element's box shares. */
	if (box->pseudo != CSS_PSEUDO_ELEMENT_NONE)
		return 0;
	found = layout_node_bounds_from(view->tree, box, node, rect);
	if (!found && box->node == node && box->kind == LAYOUT_INLINE)
		found = layout_node_line_rects(view->tree, box, node, rect, 1) > 0U;
	return found;
}

/*
 * Measures a view timeline's points along its axis: the scroll, from the start
 * of the writing direction, at which the subject's start and end edges reach
 * the end of the scrollport less its inset, and then the start of it.  The
 * subject's border box is taken without its own transform and offsets, the
 * transforms between it and the scroller, and sticky moves; the sticky boxes
 * between them are then followed as they move with the scroll.  An inset of
 * auto is the scroller's scroll-padding on that side.  Returns 0 without a
 * box.
 * https://drafts.csswg.org/scroll-animations-1/#view-timeline-inset
 */
static int
page_timeline_edges(
	const struct page_timeline_view *view,
	const struct page_timeline_place *place,
	const struct dom_element *subject,
	const struct css_length *insets,
	double zoom,
	struct css_timeline_state *state)
{
	const struct layout_box *source;
	const struct layout_box *up;
	const struct css_style *style;
	const struct dom_node *root;
	struct layout_rect rect;
	layout_unit moved_x;
	layout_unit moved_y;
	double scrolled_x;
	double scrolled_y;
	double padding[4];
	double port_x;
	double port_y;
	double port_width;
	double port_height;
	double x;
	double y;
	double distance;
	double size;
	double port;
	double start;
	double end;
	double edges[4];
	double offset;
	int side;
	int flipped;
	int start_side;
	int end_side;
	int found;

	/* The subject's rectangle. */
	rect = place->rect;
	if (place->own) {
		found = page_timeline_rect(view, place->box, &subject->node, &rect);
		if (!found)
			return 0;
	}

	/*
	 * What moved it from where the layout places it: the transforms and sticky moves of its box and those above it up to
	 * the scroller.  A relative offset is part of where it is placed.
	 */
	source = NULL;
	if (!state->document)
		source = page_timeline_box(view, &state->source->node);
	moved_x = 0;
	moved_y = 0;
	for (up = place->box; up != NULL; up = page_timeline_above(up)) {
		if (source != NULL && up->node == source->node && up->pseudo == CSS_PSEUDO_ELEMENT_NONE)
			break;
		moved_x += up->transform_dx + up->sticky_dx;
		moved_y += up->transform_dy + up->sticky_dy;
	}
	x = layout_to_px(rect.x - moved_x);
	y = layout_to_px(rect.y - moved_y);

	/* The layout has moved the content of the scroller by how far it is scrolled: the points are those of scroll 0. */
	if (source != NULL) {
		(void)layout_scroll_offset(source, &scrolled_x, &scrolled_y);
		x += scrolled_x;
		y += scrolled_y;
	}

	/* The scrollport: the viewport, or the scroller's padding box. */
	port_x = 0.0;
	port_y = 0.0;
	port_width = view->width;
	port_height = view->height;
	if (source != NULL) {
		port_x = layout_to_px(source->x + source->border[CSS_LEFT]);
		port_y = layout_to_px(source->y + source->border[CSS_TOP]);
		port_width = layout_to_px(source->padding[CSS_LEFT] + source->width + source->padding[CSS_RIGHT]);
		port_height = layout_to_px(source->padding[CSS_TOP] + source->height + source->padding[CSS_BOTTOM]);
		style = source->style;
	} else {
		for (root = subject->node.document->node.first_child; root != NULL && root->type != DOM_ELEMENT; root = root->next)
			continue;
		up = root != NULL ? page_timeline_box(view, root) : NULL;
		if (up == NULL)
			return 0;
		style = up->style;
	}

	/* The subject along the axis, from the start of the writing direction. */
	flipped = state->range < 0.0;
	if (state->horizontal) {
		size = layout_to_px(rect.width);
		port = port_width;
		distance = flipped ? port_x + port_width - (x + size) : x - port_x;
		start_side = flipped ? CSS_RIGHT : CSS_LEFT;
		end_side = flipped ? CSS_LEFT : CSS_RIGHT;
	} else {
		size = layout_to_px(rect.height);
		port = port_height;
		distance = flipped ? port_y + port_height - (y + size) : y - port_y;
		start_side = flipped ? CSS_BOTTOM : CSS_TOP;
		end_side = flipped ? CSS_TOP : CSS_BOTTOM;
	}

	/* The insets of what is seen. */
	layout_scroll_padding(style, port_width, port_height, padding);
	start = insets[0].unit == CSS_UNIT_AUTO ? padding[start_side] : (double)css_length_at(&insets[0], (float)port);
	end = insets[1].unit == CSS_UNIT_AUTO ? padding[end_side] : (double)css_length_at(&insets[1], (float)port);

	/* The four points of a subject that stays where it is placed, then as the sticky boxes around it move it. */
	edges[0] = distance - (port - end);
	edges[1] = distance + size - (port - end);
	edges[2] = distance - start;
	edges[3] = distance + size - start;
	offset = 0.0;
	if (source != NULL)
		offset = state->horizontal ? scrolled_x - port_x : scrolled_y - port_y;
	page_timeline_stuck(place, source, state->horizontal, offset, port, flipped, edges);

	/* The four points, in CSS pixels. */
	state->view = 1;
	state->port = port / zoom;
	for (side = 0; side < 4; side++)
		state->edge[side] = edges[side] / zoom;

	/* Succeeded: the points are measured. */
	return 1;
}

/*
 * Moves a view timeline's four points by the sticky boxes from its subject up
 * to its scroller (source; NULL: the document's).  The points are scroll
 * positions for a subject that stays where the flow put it, from the start of
 * the writing direction.  A sticky box moves the subject with the scroll, so
 * a point stands where the subject reaches its line instead; where it stays
 * at the line for a while, the points where it enters take the first such
 * scroll and those where it leaves take the last.  offset is what is added to
 * a position of the layout to give one from the start of the scrollport at
 * scroll 0.  With more sticky boxes than are followed the points stay.
 */
static void
page_timeline_stuck(
	const struct page_timeline_place *place,
	const struct layout_box *source,
	int horizontal,
	double offset,
	double port,
	int flipped,
	double *edges)
{
	struct page_timeline_stick sticks[PAGE_TIMELINE_STICKY];
	struct layout_sticky_limits limits;
	const struct layout_box *up;
	layout_unit moved_below;
	layout_unit moved_all;
	double natural;
	double sign;
	double at[2];
	double scroll;
	size_t count;
	size_t index;
	int side;
	int latest;

	/* How far the sticky boxes of the chain stand moved now: what is in a box's position from the boxes around it. */
	moved_all = 0;
	for (up = place->box; up != NULL; up = page_timeline_above(up)) {
		if (source != NULL && up->node == source->node && up->pseudo == CSS_PSEUDO_ELEMENT_NONE)
			break;
		moved_all += horizontal ? up->sticky_dx : up->sticky_dy;
	}

	/* The sticky boxes held by the scroller, from the subject up. */
	moved_below = 0;
	count = 0;
	for (up = place->box; up != NULL; up = page_timeline_above(up)) {
		if (source != NULL && up->node == source->node && up->pseudo == CSS_PSEUDO_ELEMENT_NONE)
			break;
		moved_below += horizontal ? up->sticky_dx : up->sticky_dy;
		if (!layout_sticky_limits(up, horizontal, &limits))
			continue;
		if (source == NULL ? limits.port != NULL : limits.port == NULL || limits.port->node != source->node)
			continue;
		if (count == PAGE_TIMELINE_STICKY)
			return;
		natural = layout_to_px(limits.start - (moved_all - moved_below)) + offset;
		sticks[count].has_lead = limits.has_lead;
		sticks[count].has_trail = limits.has_trail;
		sticks[count].lead = natural - layout_to_px(limits.lead);
		sticks[count].trail = natural + layout_to_px(limits.end - limits.start) + layout_to_px(limits.trail) - port;
		sticks[count].low = layout_to_px(limits.low);
		sticks[count].high = layout_to_px(limits.high);
		count++;
	}
	if (count == 0)
		return;

	/* Each point, from the box nearest the subject to the one nearest the scroller, as the physical scroll that reaches it. */
	sign = flipped ? -1.0 : 1.0;
	for (side = 0; side < 4; side++) {
		latest = side >= 2;
		at[0] = sign * edges[side];
		at[1] = sign * edges[side];
		for (index = 0; index < count; index++) {
			at[0] = page_timeline_unstuck(&sticks[index], at[0], 0);
			at[1] = page_timeline_unstuck(&sticks[index], at[1], 1);
		}

		/* The first or the last of them from the start of the writing direction. */
		scroll = sign > 0.0 ? at[latest] : -at[1 - latest];
		edges[side] = scroll;
	}
}

/* The scroll less how far a sticky box moves at it: where the subject stands against the scrollport. */
static double
page_timeline_held(
	const struct page_timeline_stick *stick,
	double scroll)
{
	double moved;

	/* The end offset first, so that the start one wins, then the limits (as layout_pin_shift does). */
	moved = 0.0;
	if (stick->has_trail && scroll < stick->trail)
		moved = scroll - stick->trail;
	if (stick->has_lead && moved < scroll - stick->lead)
		moved = scroll - stick->lead;
	if (moved != 0.0) {
		moved = fmin(moved, stick->high);
		moved = fmax(moved, stick->low);
	}
	return scroll - moved;
}

/*
 * The first scroll (or with latest the last) at which the place
 * page_timeline_held gives is at.  It grows with the scroll, by 1 or not at
 * all, between the points where the box starts or stops moving.
 */
static double
page_timeline_unstuck(
	const struct page_timeline_stick *stick,
	double at,
	int latest)
{
	double points[5];
	double point;
	double held;
	size_t count;
	size_t index;
	size_t other;

	/* The points where the box starts or stops moving, in order. */
	count = 0;
	if (stick->has_trail) {
		points[count++] = stick->trail + stick->low;
		points[count++] = stick->trail;
	}
	if (stick->has_lead) {
		points[count++] = stick->lead + stick->low;
		points[count++] = stick->lead;
		points[count++] = stick->lead + stick->high;
	}
	if (count == 0)
		return at;
	for (index = 1; index < count; index++) {
		point = points[index];
		for (other = index; other > 0 && points[other - 1U] > point; other--)
			points[other] = points[other - 1U];
		points[other] = point;
	}

	/* The last: from the top, the first point not above the place. */
	if (latest) {
		for (index = count; index > 0; index--) {
			held = page_timeline_held(stick, points[index - 1U]);
			if (held <= at + 0.001)
				return points[index - 1U] + (at - held);
		}
		return points[0] - (page_timeline_held(stick, points[0]) - at);
	}

	/* The first: from the bottom, the first point not below it. */
	for (index = 0; index < count; index++) {
		held = page_timeline_held(stick, points[index]);
		if (held >= at - 0.001)
			return points[index] - (held - at);
	}
	return points[count - 1U] + (at - page_timeline_held(stick, points[count - 1U]));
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
				    names->view_axes != 0U ? names->view_axis[index % (int)names->view_axes] : CSS_TIMELINE_BLOCK,
				    names->insets != 0U ? names->inset[index % (int)names->insets] : page_timeline_auto_inset, scope);
				if (error != 0)
					return error;
			}
			for (index = 0; index < (int)names->scroll_count; index++) {
				error = page_timeline_define(table, element, names->scroll[index], 0,
				    names->scroll_axes != 0U ? names->scroll_axis[index % (int)names->scroll_axes] : CSS_TIMELINE_BLOCK,
				    page_timeline_auto_inset, scope);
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
	const struct css_length *inset,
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
	definer.inset[0] = inset[0];
	definer.inset[1] = inset[1];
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

	/* An svg element clips its picture and never scrolls it. */
	if (box->node != NULL && box->node->type == DOM_ELEMENT && ((const struct dom_element *)box->node)->ns == DOM_NS_SVG)
		return 0;
	x = box->style->overflow_x;
	y = box->style->overflow_y;
	return x == CSS_OVERFLOW_HIDDEN || x == CSS_OVERFLOW_SCROLL || x == CSS_OVERFLOW_AUTO ||
	    y == CSS_OVERFLOW_HIDDEN || y == CSS_OVERFLOW_SCROLL || y == CSS_OVERFLOW_AUTO;
}
