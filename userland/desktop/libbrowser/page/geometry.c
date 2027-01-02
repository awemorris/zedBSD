/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What a page's scripts ask the page about its layout and its selectors
 * through the window's host callbacks behind querySelector,
 * getBoundingClientRect, clientWidth, scrollY and the like.
 *
 * A question about the geometry lays the page out first when the document
 * changed since the last layout, at the view's size and with its fonts,
 * as other browsers lay out when a script asks; a page whose view has not
 * given it fonts yet (or whose fonts do not open) has no layout, and its
 * nodes no boxes.  The selectors are matched with a style engine of their
 * own, which lives as long as the page: the styling's engine is made anew
 * at each change of the document.
 *
 * A script also asks for an element's computed style (its
 * box's, or the cascade's from the root down when it has no box: display
 * none, or no layout) and moves the scroll (kept inside the laid out
 * document; the view takes it as its own).
 */

#include "base/stats.h"
#include "base/thread.h"
#include "page/page.h"
#include "bind/internal.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The fewest slots the index of boxes has. */
#define GEOMETRY_INDEX_MIN 64U

/* The deepest element whose style is computed without a box. */
#define GEOMETRY_STYLE_DEPTH 512

/* What a frame's size under its zoom may fall short of the whole pixels of its box by (the box's size was divided by the zoom). */
#define GEOMETRY_PIXEL_SLACK 1e-6

/* How far out of the view (a part of its size, on each side) an element that turns still counts as in sight, and how many of its boxes are read for its visibility. */
#define GEOMETRY_TURN_MARGIN 0.5
#define GEOMETRY_TURN_BOXES 256

/* The visibility: hidden of a style (the keyword the cascade gives). */
#define GEOMETRY_VISIBILITY_HIDDEN 1

/* The part of the viewport's size around it that content-visibility auto counts as near, on each side. */
#define GEOMETRY_AUTO_MARGIN 1.5

/* How far a clip reaches along an axis it leaves open, in pixels. */
#define GEOMETRY_OPEN 1e6

/*
 * One slot of the page's index of boxes: a node and its first box (an
 * empty slot has no node).  For a text node, first_line and end_line are the
 * lines [first_line, end_line) of its block that hold pieces of it, filled
 * in for the page's index only when first asked (page_text_lines); end_line
 * is 0 when no line holds a piece of it.
 */
struct page_box_slot {
	const struct dom_node *node;
	const struct layout_box *box;
	uint32_t first_line;
	uint32_t end_line;
	/* The tree (the low bits of its serial) whose update of the index last set the box. */
	uint32_t stamp;
};

/* What the making of an index found: how many entries it holds, and whether the tree has split inline boxes. */
struct geometry_index_fill {
	size_t used;
	int split;
};

/*
 * The cascade of one element lent to the style thread (geometry_cascade):
 * the page, the element, the style it writes and where it says the layout
 * decides the style (NULL: not asked).
 */
struct geometry_cascade_args {
	struct page *page;
	struct dom_element *element;
	struct css_style *style;
	int *bound;
	int *hidden;
};

/*
 * The text of one block that the contentful paint's walk joins (bind_host.paint_candidates): the block's element,
 * the place the list keeps for its candidate, and the area its text covers in CSS pixels, clipped to the viewport.
 */
struct geometry_paint_holder {
	struct dom_node *node;
	size_t slot;
	int has;
	double x0;
	double y0;
	double x1;
	double y1;
};

/*
 * What the walk keeps of one paint: the list it fills, the page, the viewport and the scroll it measures against, the
 * least size a candidate may have, whether a background picture is on its way, and the error that stopped it.
 */
struct geometry_paint {
	struct wb_vector *list;
	struct page *page;
	double scroll_x;
	double scroll_y;
	double width;
	double height;
	double largest;
	double zoom;
	int waiting;
	int error;
};

/* What page_node_svg_matrix asks of a layout: an SVG element's matrices and box (bind_host.node_svg_matrix). */
struct geometry_svg_query {
	double near[6];
	double screen[6];
	double box[4];
	/* Where the characters of a text go (bind_host.node_svg_text), NULL when only the place is asked. */
	struct bind_svg_chars *chars;
};

/* A layout of a frame's document lent to a reader: a reference to the record it is in, and its tree. */
struct geometry_child_lease {
	struct layout_tree *tree;
	struct page_child_tree *record;
};

/*
 * The fragments of one text node the walk of a block's lines has met in a row: the node (a generated text's box),
 * whether any has a word, and where they reach in layout units.
 */
struct geometry_paint_run {
	const void *key;
	int has;
	int words;
	layout_unit x0;
	layout_unit y0;
	layout_unit x1;
	layout_unit y1;
};

static int geometry_node_box(struct page *page, struct dom_node *node, struct bind_box *box, int scroll);
static int geometry_size_kept(struct page *page, struct dom_node *node, unsigned axes, struct bind_box *box);
static int geometry_boxless(void *context, const struct dom_node *node);
static void geometry_sizes_read(void *argument);
static int geometry_tree_box(const struct layout_tree *tree, const struct layout_box *first, struct dom_node *node, struct bind_box *box, int scroll);
static int geometry_tree_box_layout(const struct layout_tree *tree, const struct layout_box *first, struct dom_node *node, struct bind_box *box, int scroll);
static int geometry_scroll_range(const struct layout_tree *tree, const struct dom_element *element, struct page_scroll_state *state, int person);
static struct dom_node *geometry_list_select(struct dom_node *node);
static int geometry_edges_into(const struct layout_box *box, double edges[4]);
static int geometry_list_row(const struct layout_tree *tree, const struct layout_box *first, struct dom_node *select, struct dom_node *node, struct bind_box *box);
static int geometry_list_inner(const struct layout_tree *tree, const struct layout_box *first, struct dom_node *select, double edges[4]);
static double geometry_page_zoom(const struct page *page);
static double geometry_box_zoom(const struct layout_box *box);
static double geometry_own_zoom(const struct layout_box *box);
static void geometry_rect_unscale(struct bind_rect *rect, double zoom);
static void geometry_margins_scale(const struct bind_margins *margins, double zoom, struct bind_margins *out);
static int geometry_child_box(struct page *page, struct dom_node *node, int pseudo, struct bind_box *box, int scroll, struct geometry_svg_query *svg);
static const struct layout_box *geometry_pseudo_child(const struct layout_box *first, int pseudo);
static int geometry_grid_copy(const struct layout_box *box, int columns, struct wb_vector *sizes, int *leading, int *repeats, int *found);
static int geometry_child_tree(struct page *page, struct bind_window *window, struct geometry_child_lease *lease, int *width, int *height, double *zoom);
static int geometry_child_lend(struct page *page, struct dom_document *document, struct css_engine *engine, int width, int height, double zoom, struct geometry_child_lease *lease);
static int geometry_child_settle(struct page *page, struct dom_document *document, struct css_engine *engine, int width, int height, double zoom, struct page_child_tree *record);
static void geometry_child_laid(const struct page *page, const struct dom_document *document, const struct css_engine *engine, int width, int height, layout_unit scroll_x, layout_unit scroll_y, struct frame_laid *laid);
static int geometry_child_same(const struct frame_laid *left, const struct frame_laid *right);
static int geometry_child_keeps(const struct frame_laid *left, const struct frame_laid *right);
static int geometry_child_current(const struct page_child_tree *record, const struct css_engine *engine, const struct dom_document *document, const struct frame_laid *laid);
static void geometry_child_stand(struct page *page, struct page_child_tree *record, struct css_engine *engine, struct dom_document *document, const struct frame_laid *laid);
static int geometry_child_make(struct page *page, struct dom_document *document, struct css_engine *engine, struct bind_style_context *styles, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, int apart, struct page_child_tree **made, int *built);
static int geometry_child_build(struct page *page, struct page_child_tree *record, struct css_engine *engine, struct bind_style_context *styles, struct dom_document *document, int width, int height, layout_unit scroll_x, layout_unit scroll_y, const struct layout_transition *transition, int reuse, int cached, uint64_t *serial);
static int geometry_child_enter(struct page *page, struct page_child_tree *record);
static void geometry_child_trim(struct page *page);
static void geometry_child_remove(struct page *page, size_t index);
static void geometry_child_clear(struct page_child_tree *record);
static void geometry_child_return(struct page *page, struct geometry_child_lease *lease);
static int geometry_child_animations(struct page *page, struct bind_window *window, const struct dom_node *root, struct wb_vector *out);
static int geometry_child_has_containers(const struct css_engine *engine);
static int geometry_child_needs_layout_for_motions(struct page *page, struct bind_window *window, struct page_child_tree **record_out);
static const struct layout_tree *geometry_text_tree(struct page *page, struct dom_document *document, struct geometry_child_lease *lease, struct layout_finder *find, double *zoom);
static const struct layout_box *geometry_lease_lookup(void *context, const struct dom_node *node);
static const struct layout_box *geometry_lease_box(struct page *page, const struct geometry_child_lease *lease, const struct dom_node *node);
static int geometry_child_size(const struct bind_window *window, double zoom, int *width, int *height);
static void geometry_scroll_size(const struct layout_box *first, struct bind_box *box);
static void geometry_scroll_snap(const struct layout_tree *tree, const struct layout_box *first, const struct dom_node *node, struct bind_box *box);
static void geometry_textarea_size(const struct layout_tree *tree, const struct layout_box *first, struct dom_element *element, struct bind_box *box);
static void geometry_list_box_size(const struct layout_box *first, struct dom_element *element, struct bind_box *box);
static int geometry_layout(struct page *page);
static int geometry_layout_whole(struct page *page);
static int geometry_layout_as(struct page *page, int frames_too);
static const struct layout_box *geometry_first_box(struct page *page, const struct dom_node *node);
static int geometry_skipped(struct page *page, const struct dom_node *node, const struct layout_box **holder);
static const struct layout_tree *geometry_unskipped_tree(struct page *page, const struct layout_box *holder);
static const struct layout_box *geometry_unskipped_lookup(void *context, const struct dom_node *node);
static const struct layout_box *geometry_unskipped_box(struct page *page, const struct dom_node *node);
static void geometry_scroll_place(struct page *page, double x, double y, int laid_out);
static int geometry_scroll_bound(struct page *page, double *x, double *y);
static void geometry_scroll_followers(struct page *page, int laid_out);
static void geometry_scroll_kept(struct page *page);
static int geometry_scroll_within(const struct page *page, double x, double y);
static void geometry_scroll_keep(struct page *page);
static void geometry_timelines_flush(struct page *page);
static void geometry_auto_tell(struct page *page);
static void geometry_auto_set(struct page *page, struct dom_element *element, unsigned state);
static int geometry_auto_held(struct page *page, const struct dom_element *element);
static int geometry_auto_top(struct dom_node *node, int depth);
static int geometry_own_place(const struct layout_box *box);
static int geometry_box_plain(const struct layout_box *box);
static int geometry_uncovered(const struct layout_tree *tree, const struct layout_box *box, const double edges[4]);
static int geometry_frames_seen(struct page *page, const struct dom_document *document);
static const struct layout_box *geometry_turn_nearest(struct page *page, const struct dom_element *element, const struct layout_box *first);
static const struct layout_box *geometry_turn_around(const struct layout_box *nearest);
static int geometry_turn_in_view(struct page *page, const struct layout_box *first);
static void geometry_edges(const struct layout_box *box, layout_unit margin[4], layout_unit padding[4]);
static layout_unit geometry_side(const struct css_length *length, layout_unit width);
static void geometry_scale_rect(const struct layout_box *box, struct layout_rect *rect);
static void geometry_map_rect(const struct layout_box *box, const struct layout_box *end, struct layout_rect *rect);
static int geometry_map_points(const struct layout_box *box, const struct layout_box *end, float *xs, float *ys, unsigned char *behind, int count);
static int geometry_svg_query(const struct layout_tree *tree, struct dom_node *node, struct geometry_svg_query *query);
static int geometry_svg_box(const struct layout_tree *tree, struct dom_node *node, struct bind_box *box);
static void geometry_box_moved(const struct layout_box *first, struct bind_box *box);
static void geometry_box_unzoom(const struct layout_box *first, struct bind_box *box);
static void geometry_offset_lines(const struct layout_tree *tree, const struct layout_box *first, const struct dom_node *node, struct bind_rect *offset);
static const struct layout_box *geometry_box_lookup(void *context, const struct dom_node *node);
static int geometry_index(struct page *page);
static int geometry_index_make(const struct layout_tree *tree, struct page_box_slot **slots, size_t *capacity, struct geometry_index_fill *fill);
static size_t geometry_count_boxes(const struct layout_box *box, int depth);
static void geometry_index_boxes(struct page_box_slot *slots, size_t capacity, const struct layout_box *box, int depth, struct geometry_index_fill *fill);
static int geometry_index_new(struct page *page, const struct layout_box *box, int depth);
static int geometry_box_stands(const struct layout_tree *tree, const struct layout_box *box);
static void geometry_index_lines(struct page_box_slot *slots, size_t capacity, const struct layout_box *box, int depth);
static size_t geometry_slot_of(const struct page_box_slot *slots, size_t capacity, const struct dom_node *node);
static int geometry_cascade(struct page *page, struct dom_element *element, struct css_style *style, int *bound);
static int geometry_computed_style(struct page *page, struct dom_element *element, struct css_style *style);
static int geometry_hidden(struct page *page, struct dom_node *node);
static int geometry_cascade_work(void *argument);
static int geometry_own_flow(struct page *page, struct dom_element *root, struct css_style *style);
static int geometry_root_flow(struct page *page, struct dom_element *root, struct css_style *style, int *bound);
static int geometry_paint_space(uint16_t unit);
static int geometry_paint_dimmed(const struct layout_box *box, const struct layout_box *block);
static void geometry_paint_push(struct geometry_paint *paint, int kind, struct dom_node *node, double size, const struct vm_string *url);
static int geometry_paint_clip(const struct geometry_paint *paint, layout_unit x, layout_unit y, layout_unit width, layout_unit height, double *x0, double *y0, double *x1, double *y1);
static void geometry_paint_picture(struct geometry_paint *paint, struct dom_node *node, int kind, const struct vm_string *url, const struct img_bitmap *bitmap, layout_unit x, layout_unit y, layout_unit width, layout_unit height);
static void geometry_paint_replaced(struct geometry_paint *paint, const struct layout_box *box, layout_unit x, layout_unit y);
static void geometry_paint_background(struct geometry_paint *paint, const struct layout_box *box);
static void geometry_paint_flush(const struct geometry_paint *paint, struct geometry_paint_holder *holder, const struct geometry_paint_run *run);
static void geometry_paint_lines(struct geometry_paint *paint, const struct layout_box *block, struct geometry_paint_holder *holder);
static void geometry_paint_walk(struct geometry_paint *paint, const struct layout_box *box, struct geometry_paint_holder *holder, int depth);

/*
 * Finds or creates the script selector engine for bind_host.selector_engine.
 * Returns NULL when the engine cannot be made.
 */
struct css_engine *
page_selector_engine(
	void *context)
{
	struct page *page;
	int error;

	/* The engine made before. */
	page = context;
	if (page->query_css != NULL)
		return page->query_css;

	/* A new one; without memory, none. */
	error = css_engine_create(&page->query_css, page->heap);
	if (error != 0) {
		page->query_css = NULL;
		return NULL;
	}

	/* Succeeded: the engine, told of the active view transition and the color scheme. */
	css_engine_set_control_check(page->query_css, bind_control_check, NULL);
	css_engine_set_view_transition(page->query_css, page->vt_active, page->vt_types, page->vt_type_count);
	css_engine_set_color_scheme(page->query_css, page->dark);
	css_engine_set_window_fullscreen(page->query_css, page->window_fullscreen);
	css_engine_set_screen(page->query_css, (float)page->screen_width, (float)page->screen_height);
	css_engine_set_base_zoom(page->query_css, (float)page->device_scale);
	return page->query_css;
}

/*
 * Brings the states of the user's doings up to date for
 * bind_host.user_states_settle, as page_update_styles does before the
 * styles are looked at: what left the page loses them, and the focus's
 * follow what moved.
 */
void
page_user_states_settle(
	void *context)
{
	struct page *page;

	page = context;
	page_user_sweep(page);
	page_focus_settle(page);
}

/*
 * Finds the geometry of an element's ::before or ::after box for
 * bind_host.pseudo_box (0 when the element has no such box).
 */
int
page_pseudo_box(
	void *context,
	struct dom_node *node,
	int pseudo,
	struct bind_box *box)
{
	struct page *page;
	const struct layout_box *first;
	const struct layout_box *child;
	int found;

	page = page_of_document(context, node->document);
	memset(box, 0, sizeof(*box));

	/* A frame's node is read in its frame's layout. */
	if (node->document != page->document) {
		found = geometry_child_box(page, node, pseudo, box, 0, NULL);
		return found;
	}

	/* The page's own layout, made current. */
	if (!geometry_layout(page))
		return 0;
	first = geometry_first_box(page, node);
	child = geometry_pseudo_child(first, pseudo);
	if (child == NULL)
		return 0;
	found = geometry_tree_box(&page->layout, child, node, box, 0);
	return found;
}

/* Finds the box of the ::before or ::after of the element a box is of, or NULL (first may be NULL). */
static const struct layout_box *
geometry_pseudo_child(
	const struct layout_box *first,
	int pseudo)
{
	const struct layout_box *child;

	/* No box, so no pseudo-element of it. */
	if (first == NULL)
		return NULL;

	/* The children made for it, or the view transition tree's root box under the root element's. */
	for (child = first->first_child; child != NULL; child = child->next) {
		if (child->pseudo == pseudo && child->kind == LAYOUT_BLOCK)
			return child;
		if (child->vt_tree && pseudo == CSS_PSEUDO_ELEMENT_VT_ROOT && CSS_PSEUDO_KIND(child->vt_pseudo) == pseudo)
			return child;
	}

	/* None of them. */
	return NULL;
}

/*
 * Finds a node's current geometry for bind_host.node_box, without what a block scrolls over.
 * Refreshes changed layout and reports whether the node has a box.
 */
int
page_node_box(
	void *context,
	struct dom_node *node,
	struct bind_box *box)
{
	return geometry_node_box(page_of_document(context, node->document), node, box, 0);
}

/*
 * Gives one font unit of a media query a script asks (measure, CSS_FONT_MEASURE_*) in CSS pixels by the initial font at
 * its initial size; negative where the page cannot be laid out or has no fonts open.  context is the page.
 */
float
page_media_font_unit(
	void *context,
	int measure)
{
	struct page *page;
	struct css_zero_font key;
	float size;
	int laid;

	/* The fonts are those the layout opens. */
	page = context;
	laid = geometry_layout(page);
	if (!laid || !page->text_open)
		return -1.0f;

	/* The initial font's measure, as the styles measure it. */
	css_media_font_key(measure, &key);
	if (measure == CSS_FONT_MEASURE_ZERO)
		size = layout_zero_width(&page->text, page->document->font_scope, &key);
	else
		size = layout_font_measure(&page->text, page->document->font_scope, &key);

	/* Succeeded: the measure. */
	return size;
}

/*
 * Tells for bind_host.layout_waiting whether the page that shows the document
 * is to be laid out again.  Nothing is styled or laid out to answer.
 */
int
page_layout_waiting(
	void *context,
	const struct dom_document *document)
{
	struct page *page;
	int waiting;

	/* A frame's document is shown by its own page. */
	page = page_of_document(context, document);
	waiting = page_needs_layout(page);

	/* Succeeded: whether a layout is still to be done. */
	return waiting;
}

/*
 * Finds the size of an element's box for bind_host.node_size, without a new
 * layout when the changes since the last one cannot move it
 * (geometry_size_kept); otherwise as page_node_box does.  In box only the
 * sizes of the axes asked, the borders, the zoom and whether it is a block are
 * to be read.
 */
int
page_node_size(
	void *context,
	struct dom_node *node,
	unsigned axes,
	struct bind_box *box)
{
	struct page *page;
	int kept;

	/* The tree that stands, when it has the answer; the layout otherwise. */
	page = page_of_document(context, node->document);
	kept = geometry_size_kept(page, node, axes, box);
	if (kept)
		return 1;
	return geometry_node_box(page, node, box, 0);
}

/* The same with what a block scrolls over (bind_host.node_scroll_box), which walks the boxes inside it. */
int
page_node_scroll_box(
	void *context,
	struct dom_node *node,
	struct bind_box *box)
{
	return geometry_node_box(page_of_document(context, node->document), node, box, 1);
}

/*
 * Takes a point of a node's document back through the transforms on its box and around it (bind_host.node_local_point):
 * in the page's own layout, made current as for node_box, or in its frame's, which the caller's query of the node's box
 * has just brought up to date (a frame whose painting is held is read as it was painted).  A node of no box (an option of
 * a list box, drawn as a row of its select) takes those of the nearest node around it that has one.
 */
int
page_node_local_point(
	void *context,
	struct dom_node *node,
	double *x,
	double *y)
{
	struct page *page;
	struct layout_tree *tree;
	const struct layout_box *box;
	const struct dom_node *walk;
	layout_unit left;
	layout_unit top;
	layout_unit point_x;
	layout_unit point_y;
	double zoom;
	int primary;
	int found;

	/* The layout the node is in. */
	page = page_of_document(context, node->document);
	primary = 0;
	if (node->document == page->document)
		primary = 1;
	if (primary) {
		found = geometry_layout(page);
		tree = &page->layout;
	} else {
		found = page_frame_tree(page, node->document, &tree, &left, &top);
	}
	if (!found)
		return 0;

	/* The box whose transforms count, the node's or that of the nearest node around it. */
	box = NULL;
	for (walk = node; walk != NULL && box == NULL; walk = dom_flat_parent(walk)) {
		if (primary)
			box = geometry_first_box(page, walk);
		else
			box = layout_box_of(tree, walk);
	}
	if (box == NULL)
		return 0;

	/* The point in the layout's pixels, taken back, and in CSS pixels again. */
	zoom = geometry_box_zoom(box);
	point_x = layout_place_from_px((float)(*x * zoom));
	point_y = layout_place_from_px((float)(*y * zoom));
	found = layout_point_into(box, &point_x, &point_y);
	if (!found)
		return 0;
	*x = (double)layout_to_px(point_x) / zoom;
	*y = (double)layout_to_px(point_y) / zoom;

	/* Succeeded: the point where the layout placed what is there. */
	return 1;
}

/*
 * Gives an SVG element's matrices and bounding box for
 * bind_host.node_svg_matrix, in the page's layout made current or in its
 * frame's: near is the element's space to its nearest viewport's and screen is
 * it to the document's (CSS pixels, before the document's scroll); box is in the
 * element's own space.  Returns 0 when the element is in no svg that is shown.
 */
int
page_node_svg_matrix(
	void *context,
	struct dom_node *node,
	double near[6],
	double screen[6],
	double box[4])
{
	struct page *page;
	struct geometry_svg_query query;
	struct bind_box unused;
	int found;

	/* A frame's node is read in its frame's layout, the page's own made current otherwise. */
	page = page_of_document(context, node->document);
	memset(&query, 0, sizeof(query));
	if (node->document != page->document) {
		memset(&unused, 0, sizeof(unused));
		found = geometry_child_box(page, node, 0, &unused, 0, &query);
	} else {
		found = geometry_layout(page) && geometry_svg_query(&page->layout, node, &query);
	}
	if (!found)
		return 0;

	/* Copies what the query worked out. */
	memcpy(near, query.near, sizeof(query.near));
	memcpy(screen, query.screen, sizeof(query.screen));
	memcpy(box, query.box, sizeof(query.box));

	/* Succeeded: the element is in a shown svg. */
	return 1;
}

/*
 * Gives the characters of the <text> an SVG element is in for
 * bind_host.node_svg_text, in the page's layout made current or in its
 * frame's, with the range of those inside the element.  Returns 0, with no
 * characters, when the element is in no text of a shown svg; the caller frees
 * the items either way.
 */
int
page_node_svg_text(
	void *context,
	struct dom_node *node,
	struct bind_svg_chars *chars)
{
	struct page *page;
	struct geometry_svg_query query;
	struct bind_box unused;
	struct dom_node *text;
	const struct dom_element *element;
	int same;
	int found;

	/* The <text> the element is or is in, through SVG elements only. */
	memset(chars, 0, sizeof(*chars));
	for (text = node; text != NULL && text->type == DOM_ELEMENT; text = text->parent) {
		element = (const struct dom_element *)text;
		if (element->ns != DOM_NS_SVG)
			return 0;
		same = vm_string_equal_ascii(element->local_name, "text");
		if (same)
			break;
	}
	if (text == NULL || text->type != DOM_ELEMENT)
		return 0;

	/* The text is laid out as for its place, its characters recorded on the way. */
	page = page_of_document(context, text->document);
	chars->reader = (const struct dom_element *)node;
	memset(&query, 0, sizeof(query));
	query.chars = chars;
	if (text->document != page->document) {
		memset(&unused, 0, sizeof(unused));
		found = geometry_child_box(page, text, 0, &unused, 0, &query);
	} else {
		found = geometry_layout(page) && geometry_svg_query(&page->layout, text, &query);
	}
	if (!found) {
		chars->count = 0U;
		chars->first = 0U;
		chars->last = 0U;
		return 0;
	}

	/* Succeeded: the characters are recorded. */
	return 1;
}

/*
 * Works out an SVG element's matrices in a layout: the picture's pixels are
 * placed by its svg's content box and mapped as the painting maps the box and
 * its ancestors, then given in CSS pixels.
 */
static int
geometry_svg_query(
	const struct layout_tree *tree,
	struct dom_node *node,
	struct geometry_svg_query *query)
{
	const struct dom_element *element;
	const struct layout_box *box;
	struct page_svg_place place;
	layout_unit left;
	layout_unit top;
	float xs[3];
	float ys[3];
	double map[6];
	double zoom;
	double unit;
	double span;
	int index;
	int known;

	/* Only an SVG element is in a picture. */
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_SVG)
		return 0;
	known = page_svg_element_geometry(tree, element, &box, &left, &top, &place, query->chars);
	if (!known)
		return 0;

	/*
	 * Three points of the picture (its origin and 1024 pixels along each axis,
	 * which keeps the precision of the differences) mapped as the box is painted.
	 */
	unit = (double)layout_from_px(1.0f);
	span = 1024.0;
	xs[0] = (float)left;
	ys[0] = (float)top;
	xs[1] = (float)((double)left + span * unit);
	ys[1] = (float)top;
	xs[2] = (float)left;
	ys[2] = (float)((double)top + span * unit);
	geometry_map_points(box, NULL, xs, ys, NULL, 3);
	zoom = geometry_box_zoom(box);
	map[0] = ((double)xs[1] - (double)xs[0]) / span / unit / zoom;
	map[1] = ((double)ys[1] - (double)ys[0]) / span / unit / zoom;
	map[2] = ((double)xs[2] - (double)xs[0]) / span / unit / zoom;
	map[3] = ((double)ys[2] - (double)ys[0]) / span / unit / zoom;
	map[4] = (double)xs[0] / unit / zoom;
	map[5] = (double)ys[0] / unit / zoom;

	/* The element's space through the picture to the document. */
	query->screen[0] = map[0] * place.placed[0] + map[2] * place.placed[1];
	query->screen[1] = map[1] * place.placed[0] + map[3] * place.placed[1];
	query->screen[2] = map[0] * place.placed[2] + map[2] * place.placed[3];
	query->screen[3] = map[1] * place.placed[2] + map[3] * place.placed[3];
	query->screen[4] = map[0] * place.placed[4] + map[2] * place.placed[5] + map[4];
	query->screen[5] = map[1] * place.placed[4] + map[3] * place.placed[5] + map[5];

	/* Near the element the picture's pixels are CSS pixels once the zoom is taken off; a nested viewport's units are already. */
	for (index = 0; index < 6; index++)
		query->near[index] = place.nested ? (double)place.near[index] : (double)place.near[index] / zoom;
	for (index = 0; index < 4; index++)
		query->box[index] = (double)place.box[index];

	/* Succeeded: the matrices are worked out. */
	return 1;
}

/* Finds a node's current geometry, with what a block scrolls over when scroll is nonzero. */
static int
geometry_node_box(
	struct page *page,
	struct dom_node *node,
	struct bind_box *box,
	int scroll)
{
	const struct layout_box *first;
	const struct layout_box *holder;
	const struct layout_tree *tree;
	struct dom_node *select;
	int laid_out;
	int found;

	/* The Page owns fonts and primary layout resources for this synchronous query. */
	memset(box, 0, sizeof(*box));

	/* Foreign nodes use their own active child cascade and actual content viewport. */
	if (node->document != page->document) {
		found = geometry_child_box(page, node, 0, box, scroll, NULL);
		if (!found)
			return 0;

		/* Succeeded: the active child supplied copied geometry. */
		return 1;
	}

	/* A node the cascade gives no box needs no layout to say so. */
	if (geometry_hidden(page, node)) {
		box->no_generated_box = 1;
		return 0;
	}

	/* Primary layout keeps its existing indexed first-box lookup. */
	laid_out = geometry_layout(page);
	if (!laid_out)
		return 0;

	/* Resolves the first indexed box and its current native bounds. */
	first = geometry_first_box(page, node);

	/* An option or optgroup of a list box has no box of its own: the row drawn for it stands for one. */
	select = first == NULL ? geometry_list_select(node) : NULL;
	if (select != NULL && geometry_list_row(&page->layout, geometry_first_box(page, select), select, node, box))
		return 1;

	/* A node in skipped content is measured in the layout that has its content made. */
	if (first == NULL && geometry_skipped(page, node, &holder)) {
		tree = geometry_unskipped_tree(page, holder);
		first = tree != NULL ? geometry_unskipped_box(page, node) : NULL;
		box->skipped = 1;
		if (first != NULL)
			return geometry_tree_box(tree, first, node, box, scroll);
	}

	/* An SVG element drawn as part of a picture has no box of its own: it is where the picture puts it. */
	if (first == NULL && geometry_svg_box(&page->layout, node, box))
		return 1;

	/* A successful layout distinguishes absent boxes from unavailable geometry. */
	if (first == NULL)
		box->no_generated_box = 1;

	/* Copies any ordinary bounds separately from the no-box proof. */
	found = geometry_tree_box(&page->layout, first, node, box, scroll);
	if (!found)
		return 0;

	/* Succeeded: the current native primary layout supplied the node's geometry. */
	return 1;
}

/* Reads whether the environment turns the sizes from a tree that is out of date off, once. */
static void
geometry_sizes_read(
	void *argument)
{
	const char *value;
	int *sizes;

	sizes = argument;
	value = getenv("BROWSER_LAYOUT_SIZES");
	*sizes = value == NULL || strcmp(value, "off") != 0;
}

/*
 * Answers the size of an element from the layout that stands, when a layout is
 * due and would give the same: every change since is inside the element
 * (dom_changes_within) and its size is not made of what is inside it
 * (layout_size_steady).  The styles are made current first, as the layout a
 * script forces makes them: a value a script set before it asked is one the
 * element had.  The marks stay for the next layout, which takes all the changes
 * at once.  With no axes (the root's client area, which is the viewport) only
 * the styles are made current.  Returns 0 when the page is to be laid out.
 */
static int
geometry_size_kept(
	struct page *page,
	struct dom_node *node,
	unsigned axes,
	struct bind_box *box)
{
	static struct wb_once once = WB_ONCE_INIT;
	static int sizes;
	const struct layout_box *first;
	layout_unit width;
	layout_unit height;
	int current;
	int found;
	int steady;
	int within;
	int dirty;

	/* Only when it is not turned off. */
	memset(box, 0, sizeof(*box));
	wb_once_run(&once, geometry_sizes_read, &sizes);
	if (!sizes)
		return 0;

	/* The page's own document, with a layout that is out of date and that nothing is reading. */
	if (node->type != DOM_ELEMENT || node->document != page->document || !page->laid_out || page->gate_verifying || page->painting != 0 || page->laying_out)
		return 0;
	dirty = page_needs_layout_boxes(page);
	if (!dirty)
		return 0;
	page->cache.sizes_laid++;

	/* Content that is skipped or shown by where it is, content-visibility auto, is judged by the layout. */
	if (page->auto_count != 0)
		return 0;

	/* The element's box, and the marks there are before the styles are looked at. */
	first = NULL;
	if (axes != 0U) {
		first = geometry_first_box(page, node);
		if (first == NULL || !geometry_own_place(first) || first->node != node)
			return 0;
		within = dom_changes_within((const struct dom_element *)node, geometry_boxless, page);
		if (!within)
			return 0;
	}

	/* The styles, and what they marked. */
	if (page->timed_changes)
		return 0;
	current = page_restyle_standing(page);
	if (!current || page->timed_changes)
		return 0;
	if (axes != 0U) {
		within = dom_changes_within((const struct dom_element *)node, geometry_boxless, page);
		if (!within)
			return 0;
		steady = layout_size_steady(page->css, first, axes);
		if (!steady)
			return 0;

		/* The box, as page_node_box gives it. */
		found = geometry_tree_box(&page->layout, first, node, box, 0);
		if (!found)
			return 0;
		if (page_cache_mode() == PAGE_CACHE_VERIFY) {
			width = first->border[CSS_LEFT] + first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT] + first->border[CSS_RIGHT];
			height = first->border[CSS_TOP] + first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM] + first->border[CSS_BOTTOM];
			(void)page_verify_size(page, node, width, height, axes);
		}
	}

	/* Succeeded: the tree that stands has the size. */
	page->cache.sizes_laid--;
	page->cache.sizes_kept++;
	return 1;
}

/*
 * Tells whether a node makes no box, in the page's layout nor now (a
 * dom_changes_within of the page): its kept style is of no display, and the
 * layout that stands has no box of it.
 */
static int
geometry_boxless(
	void *context,
	const struct dom_node *node)
{
	const struct css_style *style;
	const struct layout_box *box;
	struct page *page;

	page = context;
	if (node->type != DOM_ELEMENT || page->css == NULL)
		return 0;
	style = css_engine_kept_style(page->css, (const struct dom_element *)node);
	if (style == NULL || style->display != CSS_DISPLAY_NONE)
		return 0;
	box = geometry_first_box(page, node);

	/* Succeeded: whether the standing layout had none either. */
	return box == NULL;
}

/* One target of page_intersections: its node, its place in the caller's items and its first box. */
struct geometry_target {
	const struct dom_node *node;
	size_t item;
	const struct layout_box *first;
};

/* Orders the targets by their node's address. */
static int
geometry_target_compare(
	const void *left,
	const void *right)
{
	const struct geometry_target *first;
	const struct geometry_target *second;
	uintptr_t a;
	uintptr_t b;

	/* The lower address first. */
	first = left;
	second = right;
	a = (uintptr_t)first->node;
	b = (uintptr_t)second->node;
	if (a < b)
		return -1;
	if (a > b)
		return 1;
	return 0;
}

/* Gives each target its first box (in tree order) from one walk of a box and its descendants. */
static void
geometry_target_boxes(
	const struct layout_box *box,
	struct geometry_target *targets,
	size_t count,
	int depth)
{
	const struct layout_box *child;
	struct geometry_target key;
	struct geometry_target *found;

	/* Past the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* A target's first box is the first the walk meets. */
	if (box->node != NULL) {
		key.node = box->node;
		found = bsearch(&key, targets, count, sizeof(*targets), geometry_target_compare);
		if (found != NULL && found->first == NULL)
			found->first = box;
	}

	/* Each child. */
	for (child = box->first_child; child != NULL; child = child->next)
		geometry_target_boxes(child, targets, count, depth + 1);
}

/* Writes a box's border box (padding 0) or padding box as left, top, right and bottom, in pixels of the layout's page. */
static void
geometry_edges_of(
	const struct layout_box *box,
	int padding,
	double edges[4])
{
	double left;
	double top;
	double width;
	double height;

	/* The origin and the size of the box between its border edges. */
	left = layout_to_px(box->x);
	top = layout_to_px(box->y);
	width = layout_to_px(box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT]);
	height = layout_to_px(box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM]);

	/* The padding box is inside the borders. */
	if (padding) {
		left += layout_to_px(box->border[CSS_LEFT]);
		top += layout_to_px(box->border[CSS_TOP]);
		width -= layout_to_px(box->border[CSS_LEFT]) + layout_to_px(box->border[CSS_RIGHT]);
		height -= layout_to_px(box->border[CSS_TOP]) + layout_to_px(box->border[CSS_BOTTOM]);
	}
	edges[0] = left;
	edges[1] = top;
	edges[2] = left + width;
	edges[3] = top + height;
}

/* Grows a rectangle (left, top, right, bottom) by margins (a percentage is of the rectangle's own width or height). */
static void
geometry_edges_grow(
	double edges[4],
	const struct bind_margins *margins)
{
	double amount[4];
	double width;
	double height;
	unsigned side;

	/* Each side: pixels, or a part of the rectangle's size along it. */
	width = edges[2] - edges[0];
	height = edges[3] - edges[1];
	for (side = 0; side < 4U; side++) {
		amount[side] = margins->value[side];
		if ((margins->percent & (1U << side)) != 0U)
			amount[side] = margins->value[side] / 100.0 * ((side & 1U) != 0U ? width : height);
	}
	edges[1] -= amount[0];
	edges[2] += amount[1];
	edges[3] += amount[2];
	edges[0] -= amount[3];
}

/*
 * Moves a rectangle (left, top, right, bottom, in pixels) of a box's layout to where the transforms of the box and of the boxes
 * above it, up to end (NULL: the tree's root) and not of it, put it: the bounds of where its corners land.
 */
static void
geometry_edges_map(
	const struct layout_box *box,
	const struct layout_box *end,
	double edges[4])
{
	struct layout_paint_map map;
	struct layout_rect rect;

	/* One that nothing maps stays as it is. */
	while (box != NULL && box != end && !layout_paint_map(box, &map))
		box = layout_map_above(box);
	if (box == NULL || box == end)
		return;

	/* In layout units, as the maps are. */
	rect.x = layout_place_from_px((float)edges[0]);
	rect.y = layout_place_from_px((float)edges[1]);
	rect.width = layout_place_from_px((float)edges[2]) - rect.x;
	rect.height = layout_place_from_px((float)edges[3]) - rect.y;
	geometry_map_rect(box, end, &rect);
	edges[0] = layout_to_px(rect.x);
	edges[1] = layout_to_px(rect.y);
	edges[2] = layout_to_px(rect.x + rect.width);
	edges[3] = layout_to_px(rect.y + rect.height);
}

/*
 * Moves a rectangle (left, top, right, bottom, in pixels) of the document a box is in back to where the box is laid out, the
 * other way than geometry_edges_map does up to the tree's root: the bounds of where its corners come from.  Reports 0 when
 * the box or one above it is scaled to nothing, so that no place in the box is anywhere.
 */
static int
geometry_edges_into(
	const struct layout_box *box,
	double edges[4])
{
	struct layout_paint_map map;
	const struct layout_box *up;
	double from[4];
	double place_x;
	double place_y;
	layout_unit x;
	layout_unit y;
	unsigned corner;
	int mapped;
	int inside;

	/* One that nothing maps stays as it is. */
	mapped = 0;
	for (up = box; up != NULL; up = layout_map_above(up)) {
		mapped = layout_paint_map(up, &map);
		if (mapped)
			break;
	}
	if (!mapped)
		return 1;

	/* Each corner (left or right, top or bottom), and the bounds of them. */
	memcpy(from, edges, sizeof(from));
	for (corner = 0; corner < 4U; corner++) {
		x = layout_place_from_px((float)from[(corner & 1U) * 2U]);
		y = layout_place_from_px((float)from[(corner & 2U) + 1U]);
		inside = layout_point_into(box, &x, &y);
		if (!inside)
			return 0;
		place_x = layout_to_px(x);
		place_y = layout_to_px(y);
		if (corner == 0U || place_x < edges[0])
			edges[0] = place_x;
		if (corner == 0U || place_y < edges[1])
			edges[1] = place_y;
		if (corner == 0U || place_x > edges[2])
			edges[2] = place_x;
		if (corner == 0U || place_y > edges[3])
			edges[3] = place_y;
	}

	/* Succeeded: the rectangle is where the box is laid out. */
	return 1;
}

/* Cuts a rectangle to what it shares with another (edges that touch share a line); 0 when nothing is shared. */
static int
geometry_edges_meet(
	double clip[4],
	const double other[4])
{
	/* The inner edges. */
	if (other[0] > clip[0])
		clip[0] = other[0];
	if (other[1] > clip[1])
		clip[1] = other[1];
	if (other[2] < clip[2])
		clip[2] = other[2];
	if (other[3] < clip[3])
		clip[3] = other[3];

	/* Succeeded: whether anything is left. */
	if (clip[0] > clip[2] || clip[1] > clip[3])
		return 0;
	return 1;
}

/*
 * What the top-level viewport shows of a document's viewport: clip (left, top, right, bottom, in the document's
 * viewport; bounded 0: no iframe and no frame of another agent cut it yet), any (0: none of it), top (the top-level
 * viewport is the page's own; 0 in a page a frame of another agent shows) and view (the top-level viewport, grown by an
 * observer's margins, in the document's viewport, when top).
 */
struct geometry_seen {
	double clip[4];
	int bounded;
	int any;
	int top;
	double view[4];
};

/*
 * Cuts clip (the border box of the element of first) by the clipping boxes between it and root_box (NULL: the tree's
 * root), except the ones it escapes (fixed in the viewport: all; absolute or fixed in a box: up to its containing block), each grown by
 * scroll_margins (NULL: not grown; in the document's pixels, enlarged by each box's own zoom).  The clip is where the transforms
 * below root_box put it, and so is what each box cuts it by.  Reports 0 when nothing is left; *reached is 0 when the element
 * escapes the root.
 */
static int
geometry_clip_up(
	const struct layout_box *first,
	const struct layout_box *root_box,
	const struct bind_margins *scroll_margins,
	double clip[4],
	int *reached)
{
	const struct layout_box *up;
	struct layout_clip_area area;
	struct bind_margins grown;
	double step[4];
	unsigned axes;
	int escape;
	int ok;

	escape = 0;
	if (layout_fixed_to_viewport(first))
		escape = 2;
	else if (first->style->position == CSS_POSITION_FIXED)
		escape = 3;
	else if (first->style->position == CSS_POSITION_ABSOLUTE)
		escape = 1;
	*reached = root_box == NULL;
	ok = 1;
	for (up = layout_above(first); up != NULL && ok; up = layout_above(up)) {
		if ((escape == 1 && layout_contains_absolute(up)) || (escape == 3 && layout_contains_fixed(up)))
			escape = 0;
		if (up == root_box) {
			*reached = escape == 0;
			break;
		}
		axes = layout_clip_area(up, &area);
		if (escape == 0 && up->kind == LAYOUT_BLOCK && axes != 0U) {
			step[0] = layout_to_px(area.x);
			step[1] = layout_to_px(area.y);
			step[2] = step[0] + layout_to_px(area.width);
			step[3] = step[1] + layout_to_px(area.height);
			if (scroll_margins != NULL) {
				geometry_margins_scale(scroll_margins, geometry_own_zoom(up), &grown);
				geometry_edges_grow(step, &grown);
			}
			/* An axis the box leaves open does not cut. */
			if ((axes & LAYOUT_CLIP_X) == 0U) {
				step[0] = -GEOMETRY_OPEN;
				step[2] = GEOMETRY_OPEN;
			}
			if ((axes & LAYOUT_CLIP_Y) == 0U) {
				step[1] = -GEOMETRY_OPEN;
				step[3] = GEOMETRY_OPEN;
			}
			geometry_edges_map(up, root_box, step);
			ok = geometry_edges_meet(clip, step);
		}
		if (layout_fixed_to_viewport(up))
			escape = 2;
		else if (up->style->position == CSS_POSITION_FIXED && escape == 0)
			escape = 3;
		else if (up->style->position == CSS_POSITION_ABSOLUTE && escape == 0)
			escape = 1;
	}
	return ok;
}

/* Narrows what is seen of a document to what is seen of the document an iframe element of it holds (one iframe down). */
static void
geometry_seen_step(
	struct page *page,
	const struct dom_element *element,
	struct geometry_seen *seen)
{
	struct dom_document *parent;
	struct geometry_child_lease local;
	struct layout_rect bounds;
	const struct layout_box *first;
	double edges[4];
	double clip[4];
	double sx;
	double sy;
	double zoom;
	unsigned side;
	int width;
	int height;
	int child;
	int reached;
	int ok;

	parent = element->node.document;
	child = parent != page->document;
	first = NULL;
	if (!child) {
		if (!geometry_layout(page)) {
			seen->any = 0;
			return;
		}
		first = geometry_first_box(page, &element->node);
		sx = page->scroll_x;
		sy = page->scroll_y;
	} else {
		if (parent->view == NULL || !geometry_child_tree(page, parent->view, &local, &width, &height, &zoom)) {
			seen->any = 0;
			return;
		}
		first = geometry_lease_box(page, &local, &element->node);
		sx = parent->scroll_x * zoom;
		sy = parent->scroll_y * zoom;
	}
	ok = 0;
	/* An iframe's box is a replaced box in a line or outside one: either way its own rectangle. */
	if (first != NULL && (first->kind == LAYOUT_BLOCK || first->kind == LAYOUT_REPLACED)) {
		if (geometry_own_place(first)) {
			geometry_edges_of(first, 1, edges);
		} else {
			/* In a line the box has no place of its own; its piece of the line is its border box. */
			if (!layout_node_bounds_from(child ? local.tree : &page->layout, first, &element->node, &bounds)) {
				seen->any = 0;
				if (child)
					geometry_child_return(page, &local);
				return;
			}
			edges[0] = layout_to_px(bounds.x) + layout_to_px(first->border[CSS_LEFT]);
			edges[1] = layout_to_px(bounds.y) + layout_to_px(first->border[CSS_TOP]);
			edges[2] = layout_to_px(bounds.x) + layout_to_px(bounds.width) - layout_to_px(first->border[CSS_RIGHT]);
			edges[3] = layout_to_px(bounds.y) + layout_to_px(bounds.height) - layout_to_px(first->border[CSS_BOTTOM]);
		}
		edges[0] += layout_to_px(first->padding[CSS_LEFT]);
		edges[1] += layout_to_px(first->padding[CSS_TOP]);
		edges[2] -= layout_to_px(first->padding[CSS_RIGHT]);
		edges[3] -= layout_to_px(first->padding[CSS_BOTTOM]);

		/* What the boxes around the iframe leave of it, where their transforms put it in the document. */
		memcpy(clip, edges, sizeof(clip));
		geometry_edges_map(first, NULL, clip);
		ok = geometry_clip_up(first, NULL, NULL, clip, &reached);

		/* Cut by what is seen of the document, whose viewport is scrolled over it. */
		for (side = 0; side < 4U; side += 2U) {
			seen->clip[side] += sx;
			seen->clip[side + 1U] += sy;
			seen->view[side] += sx;
			seen->view[side + 1U] += sy;
		}
		if (ok && seen->bounded)
			ok = geometry_edges_meet(clip, seen->clip);

		/* Back to where the iframe is laid out; the bounds of a turned one may be wider than it is. */
		if (ok)
			ok = geometry_edges_into(first, clip);
		if (ok)
			ok = geometry_edges_into(first, seen->view);
		if (ok)
			ok = geometry_edges_meet(clip, edges);

		/* In the viewport of the document it holds. */
		for (side = 0; side < 4U; side++) {
			seen->clip[side] = clip[side] - edges[side & 1U];
			seen->view[side] -= edges[side & 1U];
		}
		seen->bounded = 1;
	}
	if (!ok)
		seen->any = 0;
	if (child)
		geometry_child_return(page, &local);
}

/*
 * Finds what the top-level viewport, grown by margins (NULL: not grown), shows of a document of the page: its viewport as
 * the iframes above it, and the page's own frame, cut it.
 */
static void
geometry_document_seen(
	struct page *page,
	const struct dom_document *document,
	const struct bind_margins *margins,
	struct geometry_seen *seen)
{
	struct dom_element *chain[PAGE_FRAME_DEPTH + 1];
	struct dom_element *owner;
	const struct dom_document *walk;
	int count;
	int shown;

	memset(seen, 0, sizeof(*seen));
	seen->any = 1;
	seen->top = !page->frame_seen_given;
	if (seen->top) {
		seen->view[2] = page->viewport_width;
		seen->view[3] = page->viewport_height;
		if (margins != NULL)
			geometry_edges_grow(seen->view, margins);
	}
	if (page->frame_seen_given) {
		memcpy(seen->clip, page->frame_seen, sizeof(seen->clip));
		seen->bounded = 1;
		seen->any = page->frame_seen_any;
	}
	count = 0;
	for (walk = document; walk != page->document; walk = owner->node.document) {
		owner = page_frame_owner(page, walk, &shown);
		if (owner == NULL || count > PAGE_FRAME_DEPTH) {
			seen->any = 0;
			return;
		}
		chain[count++] = owner;
	}
	while (count > 0 && seen->any) {
		count--;
		geometry_seen_step(page, chain[count], seen);
	}
}

/*
 * Finds what of the content of an iframe element the top-level viewport shows, in the frame's viewport, for the page
 * of a frame of another agent (the margins of an observer are not used there).
 */
void
page_frame_seen(
	struct page *page,
	const struct dom_element *element,
	double edges[4],
	int *any)
{
	struct geometry_seen seen;
	int met;

	geometry_document_seen(page, element->node.document, NULL, &seen);
	if (seen.any)
		geometry_seen_step(page, element, &seen);
	if (seen.any && seen.top) {
		met = geometry_edges_meet(seen.clip, seen.view);
		if (!met)
			seen.any = 0;
	}
	*any = seen.any && seen.bounded;

	/* Nothing seen is the same whatever the page scrolled to. */
	if (*any)
		memcpy(edges, seen.clip, sizeof(seen.clip));
	else
		memset(edges, 0, sizeof(seen.clip));
}

/*
 * Moves a rectangle in the viewport of the frame of another agent that an
 * iframe element shows (layout units) to where the page draws it: into the
 * iframe's content box, under the transforms of the box and what is around
 * it, and by the place of the iframe's document.  The page is not laid out;
 * returns 0 (the rectangle untouched) when the box has no place in the last
 * layout.
 */
int
page_frame_rect(
	struct page *page,
	struct dom_element *element,
	struct layout_rect *rect)
{
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	layout_unit origin_x;
	layout_unit origin_y;
	int found;
	int placed;

	/* The layout of the iframe's document and the iframe's box in it. */
	found = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!found)
		return 0;
	box = layout_box_of(tree, &element->node);
	if (box == NULL)
		return 0;
	placed = page_box_content_origin(tree, box, &element->node, &origin_x, &origin_y);
	if (!placed)
		return 0;

	/* The rectangle in the box's content, as the painting maps the box, on the page. */
	rect->x += origin_x;
	rect->y += origin_y;
	geometry_scale_rect(box, rect);
	rect->x += left;
	rect->y += top;

	/* Succeeded: the rectangle is in the page's coordinates. */
	return 1;
}

/* Tells whether a box is shown and nothing around it fades, filters, blends, clips, masks, turns or shrinks it. */
static int
geometry_box_plain(
	const struct layout_box *box)
{
	const struct layout_box *around;
	const struct css_style *style;
	struct layout_paint_map map;
	int masked;
	int mapped;

	if (box->style->visibility != 0)
		return 0;
	for (around = box; around != NULL; around = around->parent) {
		style = around->style;
		masked = css_style_masked(style);
		if (style->opacity < 1.0f || style->filter_count != 0 || style->mix_blend_mode != 0 || masked ||
		    style->clip_url != NULL || style->clip_shape != NULL || around->anchor_hidden)
			return 0;

		/* A translation or an even scale that does not shrink leaves it as it is seen; a perspective does not. */
		mapped = layout_paint_map(around, &map);
		if (mapped && (map.e != 0.0f || map.f != 0.0f || map.g != 0.0f || map.h != 0.0f))
			return 0;
		if (mapped && (fabsf(map.b) > 1e-5f || fabsf(map.c) > 1e-5f || fabsf(map.a - map.d) > 1e-5f || map.a < 1.0f - 1e-5f))
			return 0;
	}
	return 1;
}

/* Tells whether nothing is drawn over the part of a box's document given by edges in its layout's pixels. */
static int
geometry_uncovered(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const double edges[4])
{
	struct layout_rect rect;
	int covered;

	rect.x = layout_place_from_px((float)edges[0]);
	rect.y = layout_place_from_px((float)edges[1]);
	rect.width = layout_place_from_px((float)edges[2]) - rect.x;
	rect.height = layout_place_from_px((float)edges[3]) - rect.y;
	covered = layout_rect_covered(tree, box, &rect);
	return !covered;
}

/* Tells whether every iframe element around a frame's document is seen in the document it is in. */
static int
geometry_frames_seen(
	struct page *page,
	const struct dom_document *document)
{
	struct geometry_child_lease local;
	const struct layout_tree *tree;
	const struct layout_box *box;
	struct dom_element *owner;
	const struct dom_document *walk;
	struct dom_document *parent;
	struct layout_rect bounds;
	double edges[4];
	double zoom;
	int width;
	int height;
	int shown;
	int depth;
	int child;
	int seen;
	int found;

	/* A frame of another agent cannot see what is over it in the page. */
	if (page->frame_seen_given)
		return 0;
	depth = 0;
	for (walk = document; walk != page->document; walk = parent) {
		owner = page_frame_owner(page, walk, &shown);
		if (owner == NULL || !shown || depth++ > PAGE_FRAME_DEPTH)
			return 0;
		parent = owner->node.document;
		child = parent != page->document;
		box = NULL;
		if (!child) {
			if (!geometry_layout(page))
				return 0;
			tree = &page->layout;
			box = geometry_first_box(page, &owner->node);
		} else {
			if (parent->view == NULL || !geometry_child_tree(page, parent->view, &local, &width, &height, &zoom))
				return 0;
			tree = local.tree;
			box = geometry_lease_box(page, &local, &owner->node);
		}

		/* The iframe element's border box, where it is painted. */
		seen = box != NULL && geometry_box_plain(box);
		if (seen) {
			found = 1;
			if (geometry_own_place(box)) {
				geometry_edges_of(box, 0, edges);
			} else {
				found = layout_node_bounds_from(tree, box, &owner->node, &bounds);
				if (found) {
					edges[0] = layout_to_px(bounds.x);
					edges[1] = layout_to_px(bounds.y);
					edges[2] = edges[0] + layout_to_px(bounds.width);
					edges[3] = edges[1] + layout_to_px(bounds.height);
				}
			}
			if (found) {
				geometry_edges_map(box, NULL, edges);
				seen = geometry_uncovered(tree, box, edges);
			} else {
				seen = 0;
			}
		}
		if (child)
			geometry_child_return(page, &local);
		if (!seen)
			return 0;
	}
	return 1;
}

/*
 * Finds how an IntersectionObserver's targets meet its root for bind_host.intersections: each target's border
 * box cut by the clipping boxes between it and the root (as the painting clips it), then by the root's rectangle
 * grown by the margins.  Coordinates are those of the document's viewport.  A target asked about whether it is
 * seen (want_visible) is when it and the frames around it are shown plain and nothing is drawn over it.
 */
int
page_intersections(
	void *context,
	struct dom_document *document,
	struct dom_node *root,
	const struct bind_margins *margins,
	const struct bind_margins *scroll_margins,
	double root_rect[4],
	int *root_given,
	struct bind_intersection *items,
	size_t count)
{
	struct page *page;
	struct geometry_child_lease local;
	const struct layout_tree *tree;
	const struct layout_box *root_box;
	const struct layout_box *first;
	const struct layout_box **firsts;
	struct geometry_target *targets;
	struct layout_rect bounds;
	struct geometry_seen seen;
	struct dom_node *node;
	struct dom_node *select;
	struct bind_box row;
	double rr[4];
	double frame_rr[4];
	double clip[4];
	double inner[4];
	double place[4];
	double unit;
	struct bind_margins grown;
	struct bind_margins grown_scroll;
	struct bind_margins grown_inner;
	const struct bind_margins *original;
	const struct bind_margins *original_scroll;
	double scroll_x;
	double scroll_y;
	double zoom;
	size_t index;
	int viewport_width;
	int viewport_height;
	int child;
	int reached;
	int framed;
	int hidden;
	int dead;
	int frames;
	int error;
	int ok;

	/* Nothing is found until the layout says. */
	page = page_of_document(context, document);
	memset(root_rect, 0, 4U * sizeof(double));
	for (index = 0; index < count; index++) {
		items[index].found = 0;
		items[index].intersects = 0;
		items[index].visible = 0;
		memset(items[index].target_rect, 0, sizeof(items[index].target_rect));
		memset(items[index].rect, 0, sizeof(items[index].rect));
	}
	*root_given = 1;
	if (document == NULL)
		return 0;

	/* The margins are in CSS pixels; the viewport the implicit root of a frame's document is counts device pixels. */
	original = margins;
	original_scroll = scroll_margins;
	geometry_margins_scale(original, geometry_page_zoom(page), &grown);
	margins = &grown;

	/* The implicit root of a frame's document is the top-level viewport, seen through the iframes. */
	framed = 0;
	hidden = 0;
	if (root == NULL && (document != page->document || page->frame_seen_given)) {
		framed = 1;
		geometry_document_seen(page, document, margins, &seen);
		if (seen.top) {
			frame_rr[0] = 0.0;
			frame_rr[1] = 0.0;
			frame_rr[2] = page->viewport_width;
			frame_rr[3] = page->viewport_height;
			geometry_edges_grow(frame_rr, margins);
			root_rect[0] = frame_rr[0] / geometry_page_zoom(page);
			root_rect[1] = frame_rr[1] / geometry_page_zoom(page);
			root_rect[2] = (frame_rr[2] - frame_rr[0]) / geometry_page_zoom(page);
			root_rect[3] = (frame_rr[3] - frame_rr[1]) / geometry_page_zoom(page);
			memcpy(frame_rr, seen.view, sizeof(frame_rr));
			if (seen.bounded && !geometry_edges_meet(frame_rr, seen.clip))
				hidden = 1;
		} else {
			*root_given = 0;
			memcpy(frame_rr, seen.clip, sizeof(frame_rr));
		}
		if (!seen.any)
			hidden = 1;
	}

	/* Whether the frames around the document are seen, asked once (it lays out other documents). */
	frames = 0;
	for (index = 0; index < count; index++) {
		if (items[index].want_visible) {
			frames = geometry_frames_seen(page, document);
			break;
		}
	}

	/* The page's own document uses its layout; a frame's document is laid out once for all the targets. */
	child = document != page->document;
	tree = &page->layout;
	scroll_x = page->scroll_x;
	scroll_y = page->scroll_y;
	viewport_width = page->viewport_width;
	viewport_height = page->viewport_height;
	zoom = geometry_page_zoom(page);
	if (!child) {
		if (!geometry_layout(page))
			return 0;
	} else {
		if (document->view == NULL || !geometry_child_tree(page, document->view, &local, &viewport_width, &viewport_height, &zoom))
			return 0;
		tree = local.tree;
		scroll_x = document->scroll_x * zoom;
		scroll_y = document->scroll_y * zoom;
	}

	/* The margins are in the document's CSS pixels; the layout's are device pixels. */
	geometry_margins_scale(original, zoom, &grown);
	margins = &grown;
	if (scroll_margins != NULL) {
		geometry_margins_scale(scroll_margins, zoom, &grown_scroll);
		scroll_margins = &grown_scroll;
	}

	/* The first box of each target: the page's index, or one walk of a frame's tree. */
	targets = malloc((count != 0 ? count : 1U) * sizeof(*targets));
	firsts = malloc((count != 0 ? count : 1U) * sizeof(*firsts));
	if (targets == NULL || firsts == NULL) {
		free(targets);
		free(firsts);
		if (child)
			geometry_child_return(page, &local);
		return ENOMEM;
	}
	for (index = 0; index < count; index++) {
		targets[index].node = items[index].target;
		targets[index].item = index;
		targets[index].first = NULL;
		firsts[index] = NULL;
		if (!child)
			firsts[index] = geometry_first_box(page, items[index].target);
	}
	if (child && count != 0 && tree->root != NULL) {
		qsort(targets, count, sizeof(*targets), geometry_target_compare);
		geometry_target_boxes(tree->root, targets, count, 0);
		for (index = 0; index < count; index++)
			firsts[targets[index].item] = targets[index].first;
	}

	/* The root's rectangle: the viewport, or an element's padding box (its border box when it does not clip). */
	root_box = NULL;
	rr[0] = scroll_x;
	rr[1] = scroll_y;
	rr[2] = scroll_x + viewport_width;
	rr[3] = scroll_y + viewport_height;
	dead = 0;
	if (root != NULL && root->type == DOM_ELEMENT) {
		if (root->document == document)
			root_box = child ? geometry_lease_box(page, &local, root) : geometry_first_box(page, root);
		if (root_box != NULL && root_box->kind == LAYOUT_BLOCK) {
			geometry_edges_of(root_box, layout_clips(root_box), rr);
		} else if (!geometry_list_inner(tree, root_box, root, rr)) {
			/* An element without a block box, unless a list box (where it draws its rows), is no root: nothing meets it. */
			dead = 1;
			root_box = NULL;
		}
	}
	if (framed) {
		rr[0] = frame_rr[0] + scroll_x;
		rr[1] = frame_rr[1] + scroll_y;
		rr[2] = frame_rr[2] + scroll_x;
		rr[3] = frame_rr[3] + scroll_y;
	} else if (!dead) {
		/* An element root's own zoom enlarges the margins, as it does its lengths. */
		if (root_box != NULL)
			geometry_margins_scale(original, zoom * geometry_own_zoom(root_box), &grown);
		geometry_edges_grow(rr, margins);
		memcpy(place, rr, sizeof(place));
		geometry_edges_map(root_box, NULL, place);
		root_rect[0] = (place[0] - scroll_x) / zoom;
		root_rect[1] = (place[1] - scroll_y) / zoom;
		root_rect[2] = (place[2] - place[0]) / zoom;
		root_rect[3] = (place[3] - place[1]) / zoom;
	}

	/* Each target, in the order given. */
	for (index = 0; index < count && !dead; index++) {
		node = items[index].target;
		first = firsts[index];
		select = first == NULL && node->document == document ? geometry_list_select(node) : NULL;
		if (select != NULL)
			first = child ? geometry_lease_box(page, &local, select) : geometry_first_box(page, select);
		if (first == NULL || node->document != document || !dom_is_connected(node))
			continue;

		/*
		 * Its border box: the row a list box draws for an option or optgroup of it (the select's box stands for its box
		 * below), a block's own, or the union of an inline element's pieces within the block that holds them.
		 */
		if (select != NULL) {
			if (!geometry_list_row(tree, first, select, node, &row) || !geometry_list_inner(tree, first, select, inner))
				continue;
			unit = geometry_box_zoom(first);
			clip[0] = row.offset.x * unit;
			clip[1] = row.offset.y * unit;
			clip[2] = clip[0] + row.offset.width * unit;
			clip[3] = clip[1] + row.offset.height * unit;
		} else if (geometry_own_place(first)) {
			geometry_edges_of(first, 0, clip);
		} else {
			if (!layout_node_bounds_from(tree, first, node, &bounds))
				continue;
			clip[0] = layout_to_px(bounds.x);
			clip[1] = layout_to_px(bounds.y);
			clip[2] = clip[0] + layout_to_px(bounds.width);
			clip[3] = clip[1] + layout_to_px(bounds.height);
		}

		/* Where its transforms and those around it put it in the document, and in the root's own box, where it is cut. */
		memcpy(place, clip, sizeof(place));
		geometry_edges_map(first, NULL, place);
		geometry_edges_map(first, root_box, clip);
		items[index].found = 1;
		items[index].target_rect[0] = (place[0] - scroll_x) / zoom;
		items[index].target_rect[1] = (place[1] - scroll_y) / zoom;
		items[index].target_rect[2] = (place[2] - place[0]) / zoom;
		items[index].target_rect[3] = (place[3] - place[1]) / zoom;

		/* The clipping boxes between it and the root cut it: for a row, where its list box draws the rows first (none when that box is the root). */
		ok = 1;
		reached = 1;
		if (select == NULL || first != root_box) {
			if (select != NULL) {
				if (scroll_margins != NULL) {
					geometry_margins_scale(scroll_margins, geometry_own_zoom(first), &grown_inner);
					geometry_edges_grow(inner, &grown_inner);
				}
				geometry_edges_map(first, root_box, inner);
				ok = geometry_edges_meet(clip, inner);
			}
			if (ok)
				ok = geometry_clip_up(first, root_box, scroll_margins, clip, &reached);
		}

		/* Then the root's rectangle. */
		if (ok && reached)
			ok = geometry_edges_meet(clip, rr);
		if (!ok || !reached || hidden)
			continue;
		geometry_edges_map(root_box, NULL, clip);
		items[index].intersects = 1;
		items[index].rect[0] = (clip[0] - scroll_x) / zoom;
		items[index].rect[1] = (clip[1] - scroll_y) / zoom;
		items[index].rect[2] = (clip[2] - clip[0]) / zoom;
		items[index].rect[3] = (clip[3] - clip[1]) / zoom;
		if (items[index].want_visible && frames)
			items[index].visible = geometry_box_plain(first) && geometry_uncovered(tree, first, clip);
	}

	/* This document's targets are measured. */
	free(targets);
	free(firsts);
	if (child)
		geometry_child_return(page, &local);

	/* One in another document of the page (a frame's) meets the implicit root as one observed there does; no element root is above it. */
	for (index = 0; index < count && root == NULL; index++) {
		node = items[index].target;
		if (node->document == NULL || node->document == document)
			continue;
		error = page_intersections(context, node->document, NULL, original, original_scroll, place, &reached, &items[index], 1U);
		if (error != 0)
			return error;
	}

	/* Succeeded: every target is measured. */
	return 0;
}

/*
 * Lists the rectangles of an inline node's lines for bind_host.node_rects:
 * writes the first max, and counts them all.  Reports 0 for a node whose one
 * box is its rectangle, or in a child Document.
 */
int
page_node_rects(
	void *context,
	struct dom_node *node,
	struct bind_rect *rects,
	size_t max,
	size_t *count)
{
	struct page *page;
	struct layout_rect local[64];
	struct layout_rect *lines;
	const struct layout_box *first;
	const struct layout_box *holder;
	const struct layout_tree *tree;
	size_t found;
	size_t written;
	size_t index;

	/* Only the primary document's inline content is listed by line. */
	page = page_of_document(context, node->document);
	*count = 0;
	if (node->document != page->document || !geometry_layout(page))
		return 0;
	first = geometry_first_box(page, node);
	tree = &page->layout;
	if (first == NULL && geometry_skipped(page, node, &holder)) {
		tree = geometry_unskipped_tree(page, holder);
		first = tree != NULL ? geometry_unskipped_box(page, node) : NULL;
	}
	if (first == NULL || first->kind == LAYOUT_REPLACED || geometry_own_place(first))
		return 0;

	/* Room for as many as asked for, on the heap when that is more than a few. */
	lines = local;
	if (max > sizeof(local) / sizeof(local[0])) {
		lines = max <= SIZE_MAX / sizeof(*lines) ? malloc(max * sizeof(*lines)) : NULL;
		if (lines == NULL)
			return 0;
	}
	found = layout_node_line_rects(tree, first, node, lines, max);
	if (found == 0) {
		if (lines != local)
			free(lines);
		return 0;
	}

	/* The rectangles in pixels, where they are painted: those there was room for. */
	written = found < max ? found : max;
	for (index = 0; index < written; index++) {
		geometry_scale_rect(first, &lines[index]);
		rects[index].x = layout_to_px(lines[index].x);
		rects[index].y = layout_to_px(lines[index].y);
		rects[index].width = layout_to_px(lines[index].width);
		rects[index].height = layout_to_px(lines[index].height);
		geometry_rect_unscale(&rects[index], geometry_box_zoom(first));
	}
	*count = found;
	if (lines != local)
		free(lines);

	/* Succeeded: one rectangle for each line. */
	return 1;
}

/* Finds the caret's rectangle at a boundary point for bind_host.caret_rect. */
int
page_caret_rect(
	void *context,
	struct dom_node *node,
	uint32_t offset,
	int painted,
	struct bind_rect *rect)
{
	struct page *page;
	struct geometry_child_lease lease;
	struct layout_rect caret;
	struct layout_finder find;
	const struct layout_tree *tree;
	const struct layout_box *box;
	const struct dom_node *walk;
	double zoom;
	int found;

	/* In the layout of the node's document, the page's or a frame's. */
	page = page_of_document(context, node->document);
	tree = geometry_text_tree(page, node->document, &lease, &find, &zoom);
	if (tree == NULL)
		return 0;
	found = layout_caret_rect(tree, &find, node, offset, &caret);

	/* Painted: the transforms of the node's box, or the nearest one around it, and of the boxes around that. */
	if (found && painted) {
		box = NULL;
		for (walk = node; walk != NULL && box == NULL; walk = dom_flat_parent(walk))
			box = find.lookup(find.context, walk);
		if (box != NULL)
			geometry_scale_rect(box, &caret);
	}
	geometry_child_return(page, &lease);
	if (!found)
		return 0;
	rect->x = layout_to_px(caret.x);
	rect->y = layout_to_px(caret.y);
	rect->width = layout_to_px(caret.width);
	rect->height = layout_to_px(caret.height);
	geometry_rect_unscale(rect, zoom);
	return 1;
}

/* Finds the boundary point nearest a point of the viewport of the root's document for bind_host.position_at. */
int
page_position_at(
	void *context,
	struct dom_node *root,
	double x,
	double y,
	struct dom_node **node,
	uint32_t *offset)
{
	struct page *page;
	struct dom_document *document;
	struct geometry_child_lease lease;
	struct layout_finder find;
	const struct layout_tree *tree;
	double zoom;
	size_t place;
	int found;

	/* The document looked into: the root's, or the page's own. */
	page = context;
	document = page->document;
	if (root != NULL) {
		document = root->document;
		page = page_of_document(page, document);
	}

	/* Its layout: the page's, or a frame's. */
	tree = geometry_text_tree(page, document, &lease, &find, &zoom);
	if (tree == NULL)
		return 0;

	/* A document as the root is all of its boxes, those of its shadow trees too. */
	if (root == &document->node)
		root = NULL;

	/* Layout uses document coordinates, in the pixels of the zoom; a frame's document keeps its scroll in CSS pixels. */
	if (document == page->document) {
		x = x * zoom + page->scroll_x;
		y = y * zoom + page->scroll_y;
	} else {
		x = (x + document->scroll_x) * zoom;
		y = (y + document->scroll_y) * zoom;
	}

	/* The boundary point nearest it. */
	place = 0;
	found = page_tree_position_at(tree, root, layout_place_from_px((float)x), layout_place_from_px((float)y), node, &place);
	geometry_child_return(page, &lease);
	if (!found)
		return 0;

	/* The prelude's offsets are 32 bits wide. */
	if (place > 4294967295U)
		return 0;
	*offset = (uint32_t)place;

	/* Succeeded: a boundary point is near. */
	return 1;
}

/* Lists the rectangles of a part of a text node for bind_host.text_rects. */
int
page_text_rects(
	void *context,
	struct dom_node *node,
	uint32_t start,
	uint32_t end,
	struct bind_rect *rects,
	size_t max,
	size_t *count)
{
	struct page *page;
	struct layout_rect local[64];
	struct layout_rect *lines;
	struct geometry_child_lease lease;
	struct layout_finder find;
	const struct layout_box *holder;
	const struct layout_tree *tree;
	double zoom;
	size_t found;
	size_t index;
	size_t first_line;
	size_t end_line;

	page = page_of_document(context, node->document);
	*count = 0;

	/* Room for as many as asked for, on the heap when that is more than a few. */
	lines = local;
	if (max > sizeof(local) / sizeof(local[0])) {
		lines = max <= SIZE_MAX / sizeof(*lines) ? malloc(max * sizeof(*lines)) : NULL;
		if (lines == NULL)
			return 0;
	}

	/* In the layout of the node's document, the page's or a frame's. */
	found = 0;
	tree = geometry_text_tree(page, node->document, &lease, &find, &zoom);
	if (tree != NULL) {
		/* In the page's own layout only the lines that hold the text are looked at; a frame's has no such index. */
		first_line = 0;
		end_line = SIZE_MAX;
		if (tree == &page->layout)
			page_text_lines(page, node, &first_line, &end_line);
		found = layout_text_rects_in(tree, &find, node, start, end, lines, max, first_line, end_line);
		geometry_child_return(page, &lease);
	}

	/* A text in skipped content of the page is measured in the layout that has its content made. */
	if (found == 0 && tree == &page->layout && geometry_skipped(page, node, &holder)) {
		tree = geometry_unskipped_tree(page, holder);
		if (tree != NULL) {
			find.lookup = geometry_unskipped_lookup;
			find.context = page;
			found = layout_text_rects(tree, &find, node, start, end, lines, max);
		}
	}
	if (found == 0) {
		if (lines != local)
			free(lines);
		return 0;
	}

	/* The rectangles in pixels. */
	for (index = 0; index < found; index++) {
		rects[index].x = layout_to_px(lines[index].x);
		rects[index].y = layout_to_px(lines[index].y);
		rects[index].width = layout_to_px(lines[index].width);
		rects[index].height = layout_to_px(lines[index].height);
		geometry_rect_unscale(&rects[index], zoom);
	}
	*count = found;
	if (lines != local)
		free(lines);

	/* Succeeded: one rectangle for each line. */
	return 1;
}

/*
 * Copies a primary Grid's final used tracks into caller-owned native storage.
 * No borrowed arena pointer escapes the query or a later layout generation.
 */
int
page_grid_tracks(
	void *context,
	struct dom_node *node,
	int columns,
	struct wb_vector *sizes,
	int *leading,
	int *repeats,
	int *found)
{
	struct page *page;
	struct geometry_child_lease lease;
	int width;
	int height;
	double zoom;
	int laid_out;
	int error;

	page = page_of_document(context, node->document);
	*found = 0;
	*leading = 0;
	*repeats = 0;

	/* A frame's grid is read in the layout of its document, which is lent until its tracks are copied. */
	if (node->document != page->document) {
		if (node->document->view == NULL || !geometry_child_tree(page, node->document->view, &lease, &width, &height, &zoom))
			return 0;
		error = geometry_grid_copy(geometry_lease_box(page, &lease, node), columns, sizes, leading, repeats, found);
		geometry_child_return(page, &lease);
		return error;
	}

	/* Flush style and layout before reading the current generation's solver output. */
	laid_out = geometry_layout(page);
	if (!laid_out)
		return 0;
	return geometry_grid_copy(geometry_first_box(page, node), columns, sizes, leading, repeats, found);
}

/* Copies the used tracks of one axis of a grid's box; found stays as it is when the box (or none) has no used tracks. */
static int
geometry_grid_copy(
	const struct layout_box *box,
	int columns,
	struct wb_vector *sizes,
	int *leading,
	int *repeats,
	int *found)
{
	const double *tracks;
	int count;
	int index;
	int error;

	/* Only a real supported Grid snapshot supplies used rather than computed tracks. */
	if (box == NULL)
		return 0;

	/* Unsupported axes and non-Grid boxes retain the existing computed-value fallback. */
	if (!box->grid_used_valid)
		return 0;

	/* Columns and rows are independent logical track sequences. */
	tracks = box->grid_used_rows;
	count = box->grid_used_row_count;
	*leading = box->grid_leading_rows;
	*repeats = box->style->row_repeat.count;
	if (columns) {
		tracks = box->grid_used_columns;
		count = box->grid_used_column_count;
		*leading = box->grid_leading_columns;
		*repeats = box->style->column_repeat.count;
	}

	/* A subgrid axis reports how many tracks of its parent it spans. */
	if (columns && box->subgrid_column_span > 0)
		*repeats = box->subgrid_column_span;
	if (!columns && box->subgrid_row_span > 0)
		*repeats = box->subgrid_row_span;

	/* Copy every value while the current arena is still alive and unchanged (layout pixels: the caller takes the zoom off). */
	for (index = 0; index < count; index++) {
		error = wb_vector_push(sizes, &tracks[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: even an empty sequence is a resolved Grid axis rather than a missing box. */
	*found = 1;
	return 0;
}

/*
 * Finds the size a document laid out in a tree scrolls over, in the tree's
 * pixels: its viewport and the range its scroll limits leave beyond it.
 */
static void
geometry_document_extent(
	const struct layout_tree *tree,
	double *width,
	double *height)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;

	*width = layout_to_px(tree->viewport_width);
	*height = layout_to_px(tree->viewport_height);
	page_scroll_limits(tree, *width, *height, &low_x, &high_x, &low_y, &high_y);
	*width += high_x - low_x;
	*height += high_y - low_y;
}

/*
 * Finds the laid-out document dimensions for bind_host.document_size.
 * Refreshes changed layout and reports zero when it cannot be laid out.
 */
void
page_document_size(
	void *context,
	double *width,
	double *height)
{
	struct page *page;
	int laid_out;

	/* Nothing until the page is laid out. */
	page = context;
	*width = 0.0;
	*height = 0.0;
	laid_out = geometry_layout(page);
	if (!laid_out)
		return;

	/* What the viewport scrolls over (as far as script scrolls it), in CSS pixels. */
	geometry_document_extent(&page->layout, width, height);
	*width /= geometry_page_zoom(page);
	*height /= geometry_page_zoom(page);

	/* Succeeded: both dimensions reflect the current layout. */
	return;
}

/*
 * The rendering update after an animation frame's callbacks: the page is laid out as they left it (again, when a layout a script
 * forced chose among position-try-fallbacks) so that the position options that last fit are remembered (bind_host.rendering).
 */
void
page_rendering(
	void *context)
{
	struct page *page;
	int laid_out;
	int judged;
	int moved;

	page = context;
	page->rendering = 1;
	if (page->laid_out && page->layout.try_pending)
		dom_note_change(&page->document->node, DOM_CHANGE_DOCUMENT, NULL, NULL);
	laid_out = geometry_layout_whole(page);

	/* Keeps the sizes of what is shown (a layout that failed left an older one, whose elements may be gone). */
	if (laid_out)
		page_auto_remember(page);

	/* What came near the viewport or went far with content-visibility auto is shown or skipped, and laid out so; where that moved things to is judged in the next update. */
	judged = page_auto_judge(page, 0);
	if (judged) {
		/* Lays it out as judged (the layout keeps the scroll where it was in the content), keeps the sizes of what is now shown, and asks for the next update. */
		laid_out = geometry_layout_whole(page);
		if (laid_out)
			page_auto_remember(page);
		if (page->window != NULL)
			(void)bind_rendering_request(page->window);
	}

	/* A scroll timeline new to this layout, or whose range it changed, is sampled and laid out once more. */
	if (page_timelines_settle(page)) {
		laid_out = geometry_layout_whole(page);
		if (laid_out)
			page_auto_remember(page);
	}
	page->rendering = 0;

	/* Tells the page of the elements whose content is shown or skipped otherwise than their last event told. */
	geometry_auto_tell(page);

	/* Builds the display list once in virtual-clock mode to record paint timing before animation-frame observers run. */
	if (laid_out && !page->frames_presented)
		page_paint_for_timing(page);

	/*
	 * The animations and transitions this update's styles began start at its frame's time, as the frame that resolved them
	 * shows them first: not one frame later, at the tick of the next.
	 */
	if (page->motions != NULL)
		css_motions_start_pending(page->motions);

	/* The images with loading=lazy that came near the viewport start to load. */
	page_images_lazy_check(page);

	/* The images that came near or went far since the last time are decoded or held. */
	page_images_tiers_check(page);

	/* The autofocus candidates, then the focus leaves an element that can no longer have it (the update's focus fixup; a failure leaves it for the next). */
	(void)page_autofocus_flush(page, &moved);
	(void)page_focus_fixup(page, &moved);
}

/*
 * Updates the display list once on the script thread when a virtual-clock page
 * without a drawing thread has changed and still needs first paint timing.
 * Leaves unchanged documents untouched without queuing any timer or frame.
 */
void
page_paint_for_timing(
	struct page *page)
{
	int waiting;
	int blocking;
	int needs_layout;
	int needs_paint;
	int laid_out;
	int error;

	/* Normal windows with a drawing thread record paint timing on their own frame commits. */
	if (page == NULL || page->frames_presented || page->window == NULL || page->css == NULL)
		return;
	if (page->parser != NULL)
		return;
	if (page->gate_verifying || page->painting != 0 || page->laying_out)
		return;
	blocking = page_sheets_blocking(page);
	if (blocking)
		return;

	/* Exits immediately once every visible window has recorded paint timing or remains unchanged. */
	waiting = page_paint_timing_waiting(page);
	if (!waiting)
		return;

	/* Checks an already-painted display list once when a previously hidden document or child frame becomes visible. */
	needs_layout = page_needs_layout(page);
	needs_paint = page_needs_paint(page);
	if (!needs_layout && !needs_paint) {
		if ((page->paint_skipped_hidden || page->frame_paint_skipped_hidden) && page->painted && !page->paint_taken)
			page_paint_timing_record(page, &page->paint);
		page_paint_timing_mark_checked(page);
		return;
	}

	/* Skips layout and painting when no fonts or viewport size are available. */
	if (page->viewport_width <= 0 || page->viewport_height <= 0)
		return;
	if (!page->text_open && page->font_paths == NULL)
		return;

	/* Lays the page out when the document or a frame changed since the last layout. */
	if (needs_layout) {
		if (page->font_paths != NULL) {
			laid_out = geometry_layout_whole(page);
		} else {
			error = page_layout(page, page->viewport_width, page->viewport_height);
			laid_out = error == 0;
		}
		if (!laid_out)
			return;
	}

	/* Paints once so page_paint records paint timing from the new display list. */
	needs_paint = page_needs_paint(page);
	if (needs_paint)
		(void)page_paint(page);
	page_paint_timing_mark_checked(page);
}

/*
 * Finds the element that is to stay where it is in the viewport while the page is laid out again: what is added, taken out
 * or sized otherwise above it would move all that the person sees (css-scroll-anchoring).  A page at its top has none:
 * what is added there comes into view.
 */
void
page_auto_anchor(
	struct page *page,
	struct page_anchor *anchor)
{
	const struct layout_box *box;
	layout_unit view[4];

	/* None for a page at its top, or one not laid out yet. */
	anchor->node = NULL;
	anchor->top = 0;
	anchor->path = 0U;
	if (!page->laid_out || !(page->scroll_y > 0.0))
		return;

	/* None when the root element opts out (overflow-anchor: none), and so all in it. */
	box = page->layout.root;
	if (box != NULL &&
	    box->style != NULL &&
	    box->style->overflow_anchor == CSS_OVERFLOW_ANCHOR_NONE)
		return;

	/* None when the scale changed since the layout: its boxes do not measure the scroll. */
	if (page->laid_out_scale != page->device_scale)
		return;

	/* What the viewport shows. */
	view[0] = layout_place_from_px((float)page->scroll_x);
	view[1] = layout_place_from_px((float)page->scroll_y);
	view[2] = view[0] + (layout_unit)page->viewport_width * LAYOUT_UNIT;
	view[3] = view[1] + (layout_unit)page->viewport_height * LAYOUT_UNIT;
	box = NULL;
	(void)layout_anchor_find(page->layout.root, view, 0, &box);
	if (box == NULL)
		return;
	anchor->node = box->node;

	/* Its top, of the box the next layout is asked for, and what of the styles would make a move the page's own. */
	box = geometry_first_box(page, anchor->node);
	if (box == NULL) {
		anchor->node = NULL;
	} else {
		anchor->top = box->y;
		anchor->path = layout_anchor_path(box, NULL);
	}
}

/*
 * Moves the page's scroll by as much as the layout made since page_auto_anchor moved the element it found, so that the
 * element stays where it was in the viewport.  The scroll event is due: the scripts see another scroll position.
 */
void
page_auto_hold(
	struct page *page,
	const struct page_anchor *anchor)
{
	const struct layout_box *box;
	struct page_scroll_motion *motion;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double by;
	double y;
	uint64_t path;
	int moved;

	/* Nothing to hold, or the element lost its box. */
	if (anchor->node == NULL || !page->laid_out || page->document->scroll_anchor_off)
		return;
	box = geometry_first_box(page, anchor->node);
	if (box == NULL || box->y == anchor->top)
		return;

	/* The page moved it itself when it changed how the element or one around it is placed or sized. */
	path = layout_anchor_path(box, NULL);
	if (path != anchor->path)
		return;

	/* The place it is at now less where it was, on the scroll the view counts, within the document. */
	y = layout_to_px(layout_place_from_px((float)page->scroll_y) + box->y - anchor->top);
	page_scroll_limits(&page->layout, page->viewport_width, page->viewport_height, &low_x, &high_x, &low_y, &high_y);
	page_scroll_clamp(&y, low_y, high_y);

	/* The scroll to the URL's fragment is told from another one by where it left the page. */
	page->fragment_y += y - page->scroll_y;

	/* A scroll the person has under way goes on by as much more. */
	page->scroll_held += y - page->scroll_y;

	/* A scroll that moves by itself goes from and to places moved by as much (CSS pixels). */
	motion = page_scroll_motion_find(page, &page->document->node);
	if (motion != NULL) {
		by = (y - page->scroll_y) / geometry_page_zoom(page);
		motion->from_y += by;
		motion->to_y += by;
	}
	moved = y != page->scroll_y;
	geometry_scroll_place(page, page->scroll_x, y, 1);
	if (moved)
		geometry_scroll_kept(page);
}

/*
 * Puts the page's own scroll on the snap position a new layout keeps it on (device pixels, inside the document);
 * the view takes the place, and the document's scroll events wait for the next rendering update.
 */
void
page_scroll_snapped(
	struct page *page,
	double x,
	double y)
{
	if (x == page->scroll_x && y == page->scroll_y)
		return;

	/* The scroll to the URL's fragment is told from another one by where it left the page. */
	page->fragment_y += y - page->scroll_y;
	geometry_scroll_place(page, x, y, 1);
	geometry_scroll_kept(page);
}

/*
 * Lends a search for snap positions an up to date layout of a document with its viewport: the page's own, or a
 * frame's while its window shows it.  Returns 0 (nothing lent) without one.
 */
int
page_snap_borrow(
	struct page *page,
	struct dom_document *document,
	struct page_snap_view *view)
{
	struct geometry_child_lease lease;
	double zoom;
	int width;
	int height;
	int laid_out;

	/* The page's own. */
	memset(view, 0, sizeof(*view));
	if (document == page->document) {
		laid_out = page_layout_current(page);
		if (!laid_out)
			return 0;
		view->tree = &page->layout;
		view->scroll_x = page->scroll_x;
		view->scroll_y = page->scroll_y;
		view->width = (double)page->viewport_width;
		view->height = (double)page->viewport_height;
		view->zoom = geometry_page_zoom(page);
		return 1;
	}

	/* A frame's, lent until it is given back. */
	if (document->view == NULL || bind_window_child_document(document->view) != document ||
	    !geometry_child_tree(page, document->view, &lease, &width, &height, &zoom))
		return 0;
	view->tree = lease.tree;
	view->record = lease.record;
	view->scroll_x = document->scroll_x * zoom;
	view->scroll_y = document->scroll_y * zoom;
	view->width = (double)width;
	view->height = (double)height;
	view->zoom = zoom;

	/* Succeeded: the layout is lent. */
	return 1;
}

/* Gives back a layout page_snap_borrow lent. */
void
page_snap_return(
	struct page *page,
	struct page_snap_view *view)
{
	struct geometry_child_lease lease;

	if (view->record != NULL) {
		lease.tree = NULL;
		lease.record = view->record;
		geometry_child_return(page, &lease);
	}
	view->tree = NULL;
	view->record = NULL;
}

/*
 * Writes the places a layout held elements' scrolls at (their boxes grew or
 * their content shrank past them) back to the elements, on the page's thread,
 * when the page takes the tree; their scroll events wait for the next
 * rendering update.
 */
void
page_scroll_settle(
	struct page *page,
	const struct layout_tree *tree)
{
	const struct layout_scroll_clamp *clamp;
	const struct page_scroll_motion *motion;
	struct dom_element *element;
	size_t index;

	/* Each element the layout held. */
	for (index = 0; index < tree->scroll_clamp_count; index++) {
		clamp = &tree->scroll_clamps[index];
		element = clamp->element;

		/* An element written back already (a tree taken again) is left. */
		if (element->scroll_x == clamp->x && element->scroll_y == clamp->y)
			continue;
		element->scroll_x = clamp->x;
		element->scroll_y = clamp->y;

		/* One moving by itself is held on its way: its last step brings the one scrollend. */
		motion = page_scroll_motion_find(page, &element->node);
		if (motion != NULL)
			(void)bind_note_scroll(&element->node, 3);
		else
			(void)bind_note_scroll_kept(&element->node);

		/* A box an anchor placed was put where the scroll stood before: the page is laid out again. */
		if (tree->anchor_followed)
			dom_note_change(&element->node, DOM_CHANGE_SCROLL, NULL, NULL);
	}
}

/*
 * Tells whether a place of the page's scroll is surely within the range of its
 * layout (page_scroll_limits), without the walk of every box that finds the
 * range: the origin always is, and a document that scrolls down scrolls at
 * least to the end of its own height.
 */
static int
geometry_scroll_within(
	const struct page *page,
	double x,
	double y)
{
	const struct layout_box *root;
	double room;

	/* A scroll along the lines is measured. */
	if (x != 0.0)
		return 0;
	if (y == 0.0)
		return 1;

	/* Down the blocks of a horizontal root that is no flex container (which may start at the end). */
	root = page->layout.root;
	if (root == NULL || root->style->writing_mode != CSS_WRITING_HORIZONTAL_TB ||
	    root->style->display == CSS_DISPLAY_FLEX || root->style->display == CSS_DISPLAY_INLINE_FLEX)
		return 0;

	/* Within the document's height, when it is a number at all. */
	room = layout_to_px(page->layout.document_height) - page->viewport_height;
	return y > 0.0 && y <= room;
}

/*
 * Holds the page's own scroll within what its layout now scrolls over (the
 * document shrank, or the viewport grew); the view takes the place, and the
 * document's scroll events wait for the next rendering update.
 */
static void
geometry_scroll_keep(
	struct page *page)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double x;
	double y;
	int within;

	/* A scroll within the document's own height is in the range, whatever else reaches past it: nothing is measured. */
	within = geometry_scroll_within(page, page->scroll_x, page->scroll_y);
	if (within)
		return;

	/* The range of the layout, and the scroll held within it. */
	page_scroll_limits(&page->layout, page->viewport_width, page->viewport_height, &low_x, &high_x, &low_y, &high_y);
	x = page->scroll_x;
	y = page->scroll_y;
	page_scroll_clamp(&x, low_x, high_x);
	page_scroll_clamp(&y, low_y, high_y);
	if (x == page->scroll_x && y == page->scroll_y)
		return;

	/* The scroll to the URL's fragment is told from another one by where it left the page. */
	page->fragment_y += y - page->scroll_y;
	geometry_scroll_place(page, x, y, 1);
	geometry_scroll_kept(page);
}

/* Puts the page's scroll at a place (device pixels) for the view to take, with the boxes that stay with the viewport. */
static void
geometry_scroll_place(
	struct page *page,
	double x,
	double y,
	int laid_out)
{
	int moved;

	/* The boxes that stay with the viewport (fixed ones) move with the scroll now; the display list is kept or dropped. */
	if (laid_out) {
		moved = layout_sticky_apply(&page->layout, layout_place_from_px((float)x), layout_place_from_px((float)y));
		page_paint_scrolled(page, moved);
	}

	/* A validation bubble is placed again, and closes when its control was scrolled away. */
	if (page->bubble.owner != NULL && (x != page->scroll_x || y != page->scroll_y))
		page->focus_generation++;

	/* The view takes it. */
	page->scroll_x = x;
	page->scroll_y = y;
	page->scroll_requested = 1;
}

/*
 * Holds a place (device pixels) of the page's scroll within what its layout,
 * brought up to date, scrolls over; returns whether it is laid out (a page
 * that is not has no range: the origin).
 */
static int
geometry_scroll_bound(
	struct page *page,
	double *x,
	double *y)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	int laid_out;

	/* The document's size less the view's is the furthest to go on each axis. */
	low_x = 0.0;
	high_x = 0.0;
	low_y = 0.0;
	high_y = 0.0;
	laid_out = geometry_layout(page);
	if (laid_out)
		page_scroll_limits(&page->layout, page->viewport_width, page->viewport_height, &low_x, &high_x, &low_y, &high_y);

	/* The place, within the limits (a number that is not one is the origin). */
	page_scroll_clamp(x, low_x, high_x);
	page_scroll_clamp(y, low_y, high_y);

	/* Succeeded: whether there was a layout to measure. */
	return laid_out;
}

/* Has what follows the page's scroll placed again after it moved. */
static void
geometry_scroll_followers(
	struct page *page,
	int laid_out)
{
	size_t index;

	/* An open select picker is placed again. */
	if (page->picker.owner != NULL)
		page->focus_generation++;

	/* A box an anchor places in the viewport chooses its position by what the viewport shows: the page is laid out again. */
	if (!laid_out)
		return;
	for (index = 0; index < page->layout.sticky_count; index++) {
		if (page->layout.sticky[index]->style->position == CSS_POSITION_FIXED && page->layout.sticky[index]->anchored) {
			dom_note_change(&page->document->node, DOM_CHANGE_DOCUMENT, NULL, NULL);
			break;
		}
	}
}

/*
 * Notes that the layout moved the page's scroll: a part of the scroll that
 * moves by itself while one is under way (its last step brings the one
 * scrollend), else a scroll the page made itself.
 */
static void
geometry_scroll_kept(
	struct page *page)
{
	const struct page_scroll_motion *motion;

	/* One under way goes on. */
	motion = page_scroll_motion_find(page, &page->document->node);
	if (motion != NULL) {
		(void)bind_note_scroll(&page->document->node, 3);
		return;
	}

	/* One of its own, or a part of the person's scroll that has not settled. */
	(void)bind_note_scroll_kept(&page->document->node);
}

/*
 * Judges which elements with content-visibility auto are near the viewport (css-contain-2, "relevant to the user": the
 * focus or an element of the top layer in one counts too), in the layout as it is; new_only leaves the ones judged before as they are.  Returns 1 when the page is to be laid out again.
 */
int
page_auto_judge(
	struct page *page,
	int new_only)
{
	const struct layout_auto *listed;
	struct bind_intersection *items;
	struct bind_margins margins;
	struct dom_element *element;
	double root_rect[4];
	uint32_t before;
	size_t count;
	size_t index;
	unsigned state;
	int current;
	int near;
	int held;
	int given;
	int error;

	/* Nothing to judge until the page is laid out. */
	if (!page->laid_out)
		return 0;

	/* Has the layout current, whose elements are judged. */
	current = geometry_layout(page);
	if (!current)
		return 0;

	/* Counts the elements the layout lists. */
	count = 0;
	for (listed = page->layout.auto_first; listed != NULL; listed = listed->next)
		count++;
	if (count == 0)
		return 0;

	/* Makes a question for each (a failure for memory leaves them as they are). */
	items = calloc(count, sizeof(*items));
	if (items == NULL)
		return 0;

	/* Takes the ones to judge. */
	count = 0;
	for (listed = page->layout.auto_first; listed != NULL; listed = listed->next) {
		element = (struct dom_element *)listed->box->node;
		if (listed->box->style->content_visibility == 1 && (!new_only || element->auto_state == DOM_AUTO_NEW))
			items[count++].target = &element->node;
	}

	/* How they meet the viewport grown on every side, and a scroll container grown by as much. */
	memset(&margins, 0, sizeof(margins));
	margins.value[0] = GEOMETRY_AUTO_MARGIN * page->viewport_height / geometry_page_zoom(page);
	margins.value[1] = GEOMETRY_AUTO_MARGIN * page->viewport_width / geometry_page_zoom(page);
	margins.value[2] = margins.value[0];
	margins.value[3] = margins.value[1];
	given = 0;
	if (count != 0) {
		/* Asks which of them meet it; on a failure none is judged. */
		error = page_intersections(page, page->document, NULL, &margins, &margins, root_rect, &given, items, count);
		if (error != 0)
			count = 0;
	}

	/* Shows each that is near the viewport or holds the focus or an element of the top layer, skips the rest. */
	before = page->auto_generation;
	for (index = 0; index < count; index++) {
		element = (struct dom_element *)items[index].target;

		/* Merely touching the viewport margin edge with zero overlap is not near. */
		near = items[index].found && items[index].intersects &&
		    !(items[index].target_rect[2] > 0.0 && items[index].rect[2] <= 0.0) &&
		    !(items[index].target_rect[3] > 0.0 && items[index].rect[3] <= 0.0);

		/* Tells whether the focus is in it. */
		held = geometry_auto_held(page, element);

		/* Or an element of the top layer (what opens in skipped content has it shown, page_auto_reveal: one skipped has none). */
		if (!held &&
		    element->auto_state != DOM_AUTO_SKIPPED &&
		    !near)
			held = geometry_auto_top(&element->node, 0);

		/* Marks it where its state changed. */
		state = DOM_AUTO_SKIPPED;
		if (near || held)
			state = DOM_AUTO_SHOWN;
		if (state != element->auto_state)
			geometry_auto_set(page, element, state);
	}
	free(items);

	/* Reports whether any is to be laid out otherwise. */
	return page->auto_generation != before;
}

/*
 * Keeps the size each element with content-visibility auto or an auto contain-intrinsic-size has with its content laid out.
 *
 * The element has that size again while its content is skipped (the last remembered size).  It is kept as inline and block
 * sizes, of the axes its style asks for (content-visibility auto asks for both), and counts the updates that kept the sizes,
 * by which an element that left the document loses them.
 */
void
page_auto_remember(
	struct page *page)
{
	const struct layout_auto *listed;
	const struct layout_box *box;
	struct dom_element *element;
	float sizes[2];
	int vertical;
	int logical;
	int axis;

	/* Nothing to keep until the page is laid out. */
	if (!page->laid_out)
		return;

	/* An element out of the document since before this update has its sizes no more. */
	page->document->remember_count++;

	/* Takes the size of each whose content is laid out. */
	for (listed = page->layout.auto_first; listed != NULL; listed = listed->next) {
		box = listed->box;
		if (layout_box_skips(box) || box->physical_style != NULL || !(box->style->zoom_eff > 0.0f))
			continue;
		element = (struct dom_element *)box->node;
		/* A list's scroll bar is no part of the size it is remembered with. */
		sizes[0] = layout_to_px(box->width - layout_control_bar(box)) / box->style->zoom_eff;
		sizes[1] = layout_to_px(box->height) / box->style->zoom_eff;
		vertical = box->style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
		for (axis = 0; axis < 2; axis++) {
			if (box->style->content_visibility != 1 && box->style->contain_intrinsic_auto[axis] == 0U)
				continue;
			logical = vertical ? 1 - axis : axis;
			element->auto_size[logical] = sizes[axis];
			element->auto_sized |= (uint8_t)(1U << logical);
		}
	}
}

/*
 * Tells whether a node without a box in the page's layout is in the content that content-visibility auto skips now, and is
 * drawn (it has a box that visibility does not hide) when that content is shown: it can have the focus then, which shows it.
 */
int
page_auto_shown(
	struct page *page,
	const struct dom_node *node)
{
	const struct layout_box *box;
	const struct layout_box *holder;
	const struct layout_box *up;
	const struct layout_tree *tree;
	int current;
	int skipped;

	/* Only the page's own document has content skipped so. */
	if (page->auto_count == 0 || node->document != page->document)
		return 0;

	/* Has the layout current, which the one with the skipped content made is made from. */
	current = geometry_layout(page);
	if (!current)
		return 0;

	/* Finds the box that skips it; content-visibility hidden keeps its content from being shown. */
	skipped = geometry_skipped(page, node, &holder);
	if (!skipped || !holder->auto_skipped)
		return 0;

	/* Finds its box in the layout that has the content made. */
	tree = geometry_unskipped_tree(page, holder);
	if (tree == NULL)
		return 0;
	box = geometry_unskipped_box(page, node);
	if (box == NULL || box->style->visibility != 0)
		return 0;

	/* That layout has the content of content-visibility hidden inside it (a closed details' too) made as well, which stays skipped. */
	for (up = box->parent; up != NULL; up = up->parent) {
		if (up->style != NULL && up->style->content_visibility == 2)
			return 0;
	}

	/* The node is drawn with the content shown. */
	return 1;
}

/*
 * Has the content a node is in shown where content-visibility auto skips it (the focus goes there, or the node enters the top layer).
 *
 * The elements between the node and its nearest ancestor with a box are all marked as shown, whatever their
 * content-visibility is (they have no boxes, so which of them skip content is not known); only one with content-visibility
 * auto reads the mark, and the next judgement of the page's elements sets it as its place says.
 */
void
page_auto_reveal(
	void *context,
	struct dom_node *node)
{
	struct page *page;
	const struct layout_box *box;
	struct dom_node *walk;

	/* Only the page's own document, laid out, has skipped content. */
	page = context;
	if (page->auto_count == 0 || !page->laid_out || node->document != page->document)
		return;

	/* Walks up to the first element with a box, the one that skips the node if any does. */
	for (walk = node; walk != NULL; walk = dom_flat_parent(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;

		/* Finds the element's box. */
		box = geometry_first_box(page, walk);
		if (box != NULL) {
			if (box->auto_skipped)
				geometry_auto_set(page, (struct dom_element *)walk, DOM_AUTO_SHOWN);
			return;
		}

		/* One without a box is marked whether or not it has content-visibility auto: one that has is shown at once when its box is made. */
		((struct dom_element *)walk)->auto_state = DOM_AUTO_SHOWN;
	}
}

/* Lays the page out when it changed, as a script's geometry query does; returns whether it is laid out. */
int
page_layout_current(
	struct page *page)
{
	return geometry_layout_whole(page);
}

/*
 * Lends a reader the layout of a document of the page's agent: the page's
 * own, or a frame's (laid out when it is not).  NULL (nothing lent) when the
 * document has none.  Every lend, also one that gave NULL, is returned with
 * page_tree_return.
 */
const struct layout_tree *
page_tree_lend(
	struct page *page,
	struct dom_document *document,
	struct page_tree_lease *lease)
{
	struct geometry_child_lease lent;
	struct layout_finder find;
	const struct layout_tree *tree;
	double zoom;

	/* The same lend the carets and texts of a document are measured with. */
	tree = geometry_text_tree(page, document, &lent, &find, &zoom);
	lease->record = lent.record;

	/* Succeeded: the tree, or NULL. */
	return tree;
}

/*
 * Returns a layout page_tree_lend lent.
 */
void
page_tree_return(
	struct page *page,
	struct page_tree_lease *lease)
{
	struct geometry_child_lease lent;

	/* A page's own layout has no record to let go. */
	lent.tree = NULL;
	lent.record = lease->record;
	geometry_child_return(page, &lent);
	lease->record = NULL;
}

/* Finds a node's first box in the page's layout as it is, through its index; NULL when it has none. */
const struct layout_box *
page_first_box(
	struct page *page,
	const struct dom_node *node)
{
	const struct layout_box *box;

	/* The page's own layout. */
	box = geometry_first_box(page, node);

	/* Succeeded: the box, or none. */
	return box;
}

/*
 * Finds the range of its block's lines that hold pieces of a text node, in
 * the page's layout as it is: [*first, *end), empty when no line holds one.
 * The whole range [0, SIZE_MAX) is given when there is no memory for the
 * index.
 */
void
page_text_lines(
	struct page *page,
	const struct dom_node *node,
	size_t *first,
	size_t *end)
{
	size_t slot;
	int error;

	/* Without an index every line is looked at. */
	error = geometry_index(page);
	if (error != 0) {
		*first = 0;
		*end = SIZE_MAX;
		return;
	}

	/* The lines of every text, found once for this index: one walk over all the lines of the layout. */
	if (!page->box_index_lined && page->layout.root != NULL) {
		/* An index brought up to date may hold the lines of the layout before. */
		if (page->box_index_updated) {
			for (slot = 0; slot < page->box_index_capacity; slot++) {
				page->box_index[slot].first_line = 0;
				page->box_index[slot].end_line = 0;
			}
		}

		geometry_index_lines(page->box_index, page->box_index_capacity, page->layout.root, 0);
		page->box_index_lined = 1;
	}

	/* A node without a box has an empty slot, whose range is empty. */
	slot = geometry_slot_of(page->box_index, page->box_index_capacity, node);
	*first = page->box_index[slot].first_line;
	*end = page->box_index[slot].end_line;

	/* Succeeded: the caller has the lines to look at. */
	return;
}

/*
 * Finds the view's scroll offset in CSS pixels for bind_host.scroll.
 */
void
page_scroll(
	void *context,
	double *x,
	double *y)
{
	struct page *page;

	/* What the view last said (it counts in device pixels). */
	page = context;
	*x = page->scroll_x / geometry_page_zoom(page);
	*y = page->scroll_y / geometry_page_zoom(page);

	/* Succeeded: the caller receives the last reported view offsets. */
	return;
}

/* Tells whether a node is another one or one of what it is in, in the flat tree. */
static int
geometry_flat_holds(
	const struct dom_node *holder,
	struct dom_node *node)
{
	/* Up from the node. */
	while (node != NULL && node != holder)
		node = dom_flat_parent(node);

	/* NULL: it is not in the holder. */
	return node != NULL;
}

/*
 * Puts the SVG elements under a point inside an inline svg, from the one drawn there up to the svg's child, in front of
 * the svg in the list a point's hit lists, and makes the one drawn there the click's target in place of the svg.  HTML
 * in a foreignObject that the svg does not show at the point leaves the list.
 */
static int
geometry_svg_elements(
	const struct layout_tree *tree,
	layout_unit x,
	layout_unit y,
	struct wb_vector *elements,
	struct dom_node **target)
{
	struct dom_node *first;
	struct dom_node *hit;
	struct dom_node *walk;
	struct dom_node *none;
	size_t count;
	size_t extra;
	size_t index;
	int holds;

	if (elements->count == 0)
		return 0;
	first = *(struct dom_node **)wb_vector_at(elements, 0);
	hit = page_hit_svg(tree, first, x, y);
	if (hit == first)
		return 0;

	/* The first of the list that holds what is drawn there: the svg, or what it is in. */
	for (index = 0; index < elements->count; index++) {
		holds = geometry_flat_holds(*(struct dom_node **)wb_vector_at(elements, index), hit);
		if (holds)
			break;
	}

	/* A list of the top one alone has the HTML the svg does not show there: what is drawn there takes its place. */
	if (index == elements->count) {
		*(struct dom_node **)wb_vector_at(elements, 0) = hit;
		elements->count = 1;
		if (*target == first)
			*target = hit;
		return 0;
	}

	/* The listed HTML the svg does not show there leaves the front of a longer list. */
	if (index > 0) {
		if (*target == first)
			*target = hit;
		first = *(struct dom_node **)wb_vector_at(elements, index);
		for (count = index; count < elements->count; count++)
			*(struct dom_node **)wb_vector_at(elements, count - index) = *(struct dom_node **)wb_vector_at(elements, count);
		elements->count -= index;
		if (hit == first)
			return 0;
	}

	/* The chain from the element drawn there up to the svg, which is not in it. */
	extra = 0;
	for (walk = hit; walk != NULL && walk != first; walk = dom_flat_parent(walk))
		extra++;
	if (walk == NULL)
		return 0;

	/* Room in front, then the chain. */
	count = elements->count;
	none = NULL;
	for (index = 0; index < extra; index++) {
		if (wb_vector_push(elements, &none) != 0)
			return ENOMEM;
	}
	for (index = count; index > 0; index--)
		*(struct dom_node **)wb_vector_at(elements, index - 1 + extra) = *(struct dom_node **)wb_vector_at(elements, index - 1);
	for (walk = hit, index = 0; index < extra; walk = dom_flat_parent(walk), index++)
		*(struct dom_node **)wb_vector_at(elements, index) = walk;
	if (*target == first)
		*target = hit;
	return 0;
}

/*
 * Lists the elements at a point in viewport coordinates, from the top (flat tree elements, not retargeted), and gives
 * the element a click there targets.
 * ENOENT when the point is outside the viewport or there is no current layout.
 */
int
page_elements_at(
	void *context,
	double x,
	double y,
	int all,
	struct wb_vector *elements,
	struct dom_node **target)
{
	struct page *page;
	int status;

	page = context;

	/* The point is in CSS pixels: the page's pixels are the device's. */
	x *= geometry_page_zoom(page);
	y *= geometry_page_zoom(page);
	if (!(x >= 0.0) || !(y >= 0.0) || x >= page->viewport_width || y >= page->viewport_height)
		return ENOENT;
	if (!geometry_layout(page))
		return ENOENT;
	x += page->scroll_x;
	y += page->scroll_y;
	status = layout_hit_elements(&page->layout, (layout_unit)(x * LAYOUT_UNIT), (layout_unit)(y * LAYOUT_UNIT), all, elements, target);
	if (status == 0)
		status = geometry_svg_elements(&page->layout, (layout_unit)(x * LAYOUT_UNIT), (layout_unit)(y * LAYOUT_UNIT), elements, target);
	if (status == 0 && *target != NULL)
		*target = page_hit_image_map(&page->layout, *target, (layout_unit)(x * LAYOUT_UNIT), (layout_unit)(y * LAYOUT_UNIT));
	if (status == 0 && *target != NULL)
		*target = page_hit_list_box(&page->layout, *target, (layout_unit)(x * LAYOUT_UNIT), (layout_unit)(y * LAYOUT_UNIT));
	return status;
}

/*
 * Lists the elements of a frame's document at a point in that frame's viewport, in a transient layout of the
 * document made at the frame's viewport size, with the element a click there targets.  ENOENT when the frame has nothing there.
 */
int
page_child_elements_at(
	void *context,
	struct bind_window *window,
	double x,
	double y,
	int all,
	struct wb_vector *elements,
	struct dom_node **target)
{
	struct page *page;
	struct dom_document *document;
	struct css_engine *engine;
	struct geometry_child_lease tree;
	struct vm_cell *root;
	double zoom;
	int width;
	int height;
	int status;

	page = context;
	document = bind_window_child_document(window);
	if (document == NULL)
		return ENOENT;
	if (!geometry_layout(page))
		return ENOENT;
	status = bind_window_child_styles(window, &engine, &width, &height);
	if (status != 0 || engine == NULL)
		return ENOENT;
	if (!(x >= 0.0) || !(y >= 0.0) || x >= width || y >= height)
		return ENOENT;

	/* The document is laid out in the pixels of its zoom, at the size its paint has: its viewport, scroll and the point are scaled to them. */
	zoom = (double)css_engine_base_zoom(engine);
	if (!geometry_child_size(window, zoom, &width, &height) || width <= 0 || height <= 0)
		return ENOENT;
	root = &document->node.cell;
	status = vm_heap_add_root(page->heap, &root);
	if (status != 0)
		return status;
	status = geometry_child_lend(page, document, engine, width, height, zoom, &tree);
	if (status == 0 && bind_window_child_document(window) != document)
		status = ENOENT;
	if (status == 0)
		status = layout_hit_elements(tree.tree, (layout_unit)((x + document->scroll_x) * zoom * LAYOUT_UNIT), (layout_unit)((y + document->scroll_y) * zoom * LAYOUT_UNIT), all, elements, target);
	if (status == 0)
		status = geometry_svg_elements(tree.tree, (layout_unit)((x + document->scroll_x) * zoom * LAYOUT_UNIT), (layout_unit)((y + document->scroll_y) * zoom * LAYOUT_UNIT), elements, target);
	if (status == 0 && *target != NULL)
		*target = page_hit_list_box(tree.tree, *target, (layout_unit)((x + document->scroll_x) * zoom * LAYOUT_UNIT), (layout_unit)((y + document->scroll_y) * zoom * LAYOUT_UNIT));
	if (status == 0 && *target != NULL)
		*target = page_hit_image_map(tree.tree, *target, (layout_unit)((x + document->scroll_x) * zoom * LAYOUT_UNIT), (layout_unit)((y + document->scroll_y) * zoom * LAYOUT_UNIT));
	geometry_child_return(page, &tree);
	vm_heap_remove_root(page->heap, &root);
	return status;
}

/*
 * Computes an element's style for bind_host.computed_style.
 * Uses its box when available and otherwise the cascade; reports ENOENT
 * for an element outside the document.
 */
int
page_computed_style(
	void *context,
	struct dom_element *element,
	struct css_style *style)
{
	const struct dom_node *walk;
	struct page *page;

	/* An element outside the document, or out of its flat tree, has no style. */
	page = page_of_document(context, element->node.document);
	for (walk = &element->node; dom_flat_parent_assigned(walk) != NULL; walk = dom_flat_parent_assigned(walk))
		continue;
	if (walk != &page->document->node)
		return ENOENT;

	/* Its style. */
	return geometry_computed_style(page, element, style);
}

/* Cascades every element in a DOM subtree when layout is not yet available (no fonts or viewport size). */
static void
geometry_cascade_subtree(
	struct page *page,
	struct dom_node *root,
	struct css_style *style)
{
	struct dom_node *node;
	struct dom_node *next;

	/* Pre-order walk of the subtree without recursion. */
	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT)
			(void)geometry_cascade(page, (struct dom_element *)node, style, NULL);
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != NULL && node != root && node->next == NULL)
			node = node->parent;
		if (node == NULL || node == root)
			break;
		next = node->next;
		node = next;
	}
}

/*
 * Lists the CSS transitions and animations the page runs under root in composite order,
 * after bringing style and layout (including container queries) up to date.
 */
int
page_css_animations(
	void *context,
	const struct dom_node *root,
	struct wb_vector *out)
{
	struct bind_window *window;
	struct page *page;
	struct css_style *style;
	struct dom_node *walk_root;

	/* Resolves the page that owns root's document. */
	if (root != NULL && root->document != NULL)
		page = page_of_document(context, root->document);
	else
		page = context;
	if (page == NULL)
		return 0;

	/* A frame's document has its window's table: its layout first, which makes and updates it. */
	window = root != NULL ? page_frame_window(root->document) : NULL;
	if (window != NULL)
		return geometry_child_animations(page, window, root, out);

	/* Brings style and layout up to date before reading active motions (which also creates page->motions). */
	if (geometry_layout(page)) {
		geometry_timelines_flush(page);
	} else {
		walk_root = root != NULL ? (struct dom_node *)root : (page->document != NULL ? &page->document->node : NULL);
		if (walk_root != NULL) {
			style = malloc(sizeof(*style));
			if (style != NULL) {
				geometry_cascade_subtree(page, walk_root, style);
				free(style);
			}
		}
	}
	if (page->motions == NULL)
		return 0;
	return css_motions_list(page->motions, root, out);
}

/*
 * Samples, on the layout a script forced, the progress timelines of the CSS
 * animations that have no sample yet or a new range (the others wait for the
 * next frame), laid out once more for what that changes.
 */
static void
geometry_timelines_flush(
	struct page *page)
{
	if (page->window != NULL && page_timelines_settle_clocks(page, 2))
		(void)geometry_layout(page);
}

/*
 * Lists what moves under a node of a frame's document (page_css_animations for one): the frame laid out first, which brings
 * its styles and its window's table up to now.
 */
static int
geometry_child_animations(
	struct page *page,
	struct bind_window *window,
	const struct dom_node *root,
	struct wb_vector *out)
{
	struct geometry_child_lease lease;
	struct bind_box box;
	double zoom;
	int width;
	int height;
	int shown;

	/* A frame that shows nothing has no layout to make, and only what was kept of it. */
	shown = geometry_child_tree(page, window, &lease, &width, &height, &zoom);
	if (shown)
		geometry_child_return(page, &lease);
	if (window->detached || window->motions_state == NULL)
		return 0;

	/* A frame of no box (display: none, or below one) has no CSS animation or transition, as nothing of it is shown. */
	if (window->frame == NULL || !page_node_box(page, &window->frame->node, &box))
		return 0;
	return css_motions_list(window->motions_state->motions, root, out);
}

/* Tells whether a child frame's style engine observed any query container. */
static int
geometry_child_has_containers(
	const struct css_engine *engine)
{
	size_t uses;
	int missed;
	int unkept;

	/* Checks whether any style queried a container in this engine. */
	uses = css_engine_container_uses(engine);
	if (uses != 0U)
		return 1;

	/* Checks whether any container query missed a container size. */
	missed = css_engine_container_missed(engine);
	if (missed)
		return 1;

	/* Checks whether any unkept style depended on a container. */
	unkept = css_engine_container_unkept(engine);
	if (unkept)
		return 1;

	/* No query container was observed by this engine. */
	return 0;
}

/* Tells whether a child frame needs a layout flush before reading CSS animation state. */
static int
geometry_child_needs_layout_for_motions(
	struct page *page,
	struct bind_window *window,
	struct page_child_tree **record_out)
{
	struct dom_document *document;
	struct page_child_tree *record;
	struct bind_box box;
	int main_dirty;
	int has_box;

	/* Clears the optional child tree output before validation. */
	if (record_out != NULL)
		*record_out = NULL;

	/* Rejects a detached, unowned, or uninitialized child frame window. */
	if (window == NULL ||
	    window->detached ||
	    window->frame == NULL ||
	    window->motions_state == NULL ||
	    window->motions_state->motions == NULL)
		return 1;

	/* Falls back conservatively for nested iframes whose embedding frame lives in another child document. */
	if (window->frame->node.document != page->document)
		return 1;

	/* Resolves the child frame's active document. */
	document = bind_window_child_document(window);
	if (document == NULL)
		return 1;

	/* Any change on the main page may affect the iframe's visibility, size, or media environment. */
	main_dirty = page_needs_layout_boxes(page);
	if (main_dirty)
		return 1;

	/* Confirms that the embedding iframe currently owns a layout box on the clean main page. */
	has_box = page_node_box(page, &window->frame->node, &box);
	if (!has_box)
		return 1;

	/* Requires an active cached child tree for the frame's document. */
	record = page_child_tree_find(page, document);
	if (record == NULL || !record->on)
		return 1;

	/* Checks all non-generation inputs that invalidate the cached child layout. */
	if (record->laid.images != document->images_generation ||
	    record->laid.images_whole != page->images_whole_generation ||
	    record->laid.fonts != page->fonts_generation ||
	    record->laid.fonts_hidden != page->fonts_hidden_generation ||
	    record->laid.visits != page->visits_generation ||
	    record->laid_frame_sheets != page->frame_sheets_generation ||
	    record->laid_page_serial != page->layout_serial ||
	    document->change_sheets != 0U ||
	    document->change_shadow_sheets != 0U)
		return 1;

	/* Publishes the verified child tree record for callers that want to inspect container state. */
	if (record_out != NULL)
		*record_out = record;

	/* Clean when the child document has not changed since the cached child layout. */
	if (record->laid.generation == document->generation)
		return 0;

	/* Clean for motion queries when only animation controls ran since that clean child layout. */
	if (window->motions_state->control_clean &&
	    record->laid.generation == window->motions_state->control_laid_generation &&
	    document->generation == window->motions_state->control_generation &&
	    page->frame_sheets_generation == window->motions_state->control_frame_sheets)
		return 0;

	/* Succeeded: a non-control change occurred and a child layout flush is needed. */
	return 1;
}

/*
 * Syncs a single CSS animation or transition by serial without scanning a subtree when style and
 * motion state are unchanged since (*revision, *motion_time).  When serial is 0, writes the current
 * clean stamp (0 when dirty) and returns 0.  Otherwise returns 0 when unchanged, 1 when *out holds
 * the updated entry, or -1 when serial is no longer active.
 */
int
page_css_animation_sync(
	void *context,
	struct dom_node *root,
	uint32_t serial,
	uint32_t *revision,
	double *motion_time,
	struct css_motion_listed *out)
{
	struct geometry_child_lease lease;
	struct bind_window *window;
	struct bind_box box;
	struct page *page;
	struct css_motions *motions;
	struct css_style *style;
	uint32_t cur_revision;
	double cur_time;
	double zoom;
	int width;
	int height;
	int dirty;
	int shown;
	int laid_out;
	int found;
	int has_box;

	/* Resolves the page owning root's document. */
	if (root != NULL && root->document != NULL)
		page = page_of_document(context, root->document);
	else
		page = context;
	if (page == NULL || revision == NULL || motion_time == NULL)
		return -1;

	/* Advances the frame clock when a long idle gap elapsed since the last frame. */
	if (serial != 0U)
		(void)page_animation_time(page);

	/* Selects the owning frame window's motions table or the main page's table. */
	window = NULL;
	if (root != NULL)
		window = page_frame_window(root->document);
	if (window != NULL) {
		/* Rejects a detached frame window. */
		if (window->detached)
			return -1;

		/* Brings the child frame motions clock up to the page's animation time before checking state. */
		if (serial != 0U && window->motions_state != NULL)
			page_child_motions_clock(page, window->motions_state);

		/* Reads the child frame's dirty state and motions table. */
		dirty = geometry_child_needs_layout_for_motions(page, window, NULL);
		motions = NULL;
		if (window->motions_state != NULL)
			motions = window->motions_state->motions;
	} else {
		/* One on a progress timeline is asked about with its timeline sampled on the layout. */
		if (serial != 0U && page->motions != NULL && css_motions_timelines(page->motions) != 0U && geometry_layout(page))
			geometry_timelines_flush(page);
		dirty = page_needs_layout_for_motions(page);
		motions = page->motions;
	}

	/* Reports or compares the clean (revision, motion_time) stamp without laying out or scanning. */
	if (!dirty && motions != NULL) {
		cur_revision = css_motions_revision(motions);
		cur_time = page->motion_time;
		if (serial == 0U) {
			*revision = cur_revision;
			*motion_time = cur_time;

			/* Succeeded: reported current clean stamp. */
			return 0;
		}
		if (*revision != 0U &&
		    *revision == cur_revision &&
		    *motion_time == cur_time) {
			/* Succeeded: style and motion state unchanged. */
			return 0;
		}
	} else if (serial == 0U) {
		*revision = 0U;
		*motion_time = 0.0;

		/* Succeeded: dirty or no motions table yet. */
		return 0;
	}

	/* Flushes dirty style and layout for the owning child frame or main page. */
	if (window != NULL) {
		if (dirty || window->motions_state == NULL) {
			shown = geometry_child_tree(page, window, &lease, &width, &height, &zoom);
			if (shown)
				geometry_child_return(page, &lease);
		}

		/* Stops when the child frame was detached or has no embedding frame element. */
		if (window->detached || window->frame == NULL) {
			*revision = 0U;
			*motion_time = 0.0;
			return -1;
		}

		/* Stops when the iframe element has no layout box. */
		has_box = page_node_box(page, &window->frame->node, &box);
		if (!has_box) {
			*revision = 0U;
			*motion_time = 0.0;
			return -1;
		}

		/* Stops when the child frame has no active motions table after layout. */
		if (window->detached ||
		    window->motions_state == NULL ||
		    window->motions_state->motions == NULL) {
			*revision = 0U;
			*motion_time = 0.0;
			return -1;
		}

		/* Ensures the child frame clock matches the page's animation time before querying serial. */
		page_child_motions_clock(page, window->motions_state);
		motions = window->motions_state->motions;
		dirty = geometry_child_needs_layout_for_motions(page, window, NULL);
	} else {
		if (dirty) {
			laid_out = geometry_layout(page);
			if (!laid_out && root != NULL) {
				style = malloc(sizeof(*style));
				if (style != NULL) {
					if (root->type == DOM_ELEMENT)
						(void)geometry_cascade(page, (struct dom_element *)root, style, NULL);
					else
						geometry_cascade_subtree(page, root, style);
					free(style);
				}
			}
		}

		/* Reads the main page's motions table and post-flush dirty state. */
		motions = page->motions;
		dirty = page_needs_layout_for_motions(page);
	}

	/* Stops when no motions table exists after flushing. */
	if (motions == NULL) {
		*revision = 0U;
		*motion_time = 0.0;
		return -1;
	}

	/* Records the updated stamp using the page's animation clock and queries serial. */
	cur_revision = css_motions_revision(motions);
	*revision = dirty ? 0U : cur_revision;
	*motion_time = page->motion_time;
	found = css_motions_query(motions, serial, out);
	if (!found)
		return -1;

	/* Succeeded: animation state synced. */
	return 1;
}

/*
 * Controls a CSS animation or transition by serial on the page owning document,
 * asking for a rendering update when its clock or state changes.
 */
int
page_css_animation_control(
	void *context,
	struct dom_document *document,
	uint32_t serial,
	int operation,
	double time,
	double *elapsed)
{
	struct bind_window *window;
	struct page_child_tree *record;
	struct page *page;
	int needs_layout;
	int was_clean;
	int error;

	/* A frame's document has its window's table, whose rendering update tells an operation's change. */
	window = page_frame_window(document);
	if (window != NULL) {
		if (window->motions_state == NULL)
			return ENOENT;

		/* Records whether this child frame was already clean (or control-only dirty) without query containers. */
		page = window->motions_state->context;
		record = NULL;
		was_clean = 0;
		if (operation != 0 && page != NULL) {
			needs_layout = geometry_child_needs_layout_for_motions(page, window, &record);
			if (!needs_layout && record != NULL && !record->has_containers)
				was_clean = 1;
		}

		/* Applies the query or state transition in the child frame's motions table. */
		error = css_motions_animation_control(window->motions_state->motions, serial, operation, time, elapsed);
		if (error != 0)
			return error;

		/* Preserves the control-only clean state so subsequent syncs avoid redundant child layouts. */
		if (operation != 0) {
			if (was_clean && document != NULL) {
				window->motions_state->control_clean = 1;
				window->motions_state->control_generation = document->generation;
				window->motions_state->control_laid_generation = record->laid.generation;
				window->motions_state->control_frame_sheets = page->frame_sheets_generation;
			} else {
				window->motions_state->control_clean = 0;
			}

			/* Wakes the child frame so the next rendering update reflects the control change. */
			window->motions_state->wake = 1;
			(void)bind_rendering_request(window);
		}

		/* Succeeded: applied the child frame animation control operation. */
		return 0;
	}

	/* Resolves the page that owns document. */
	if (document != NULL)
		page = page_of_document(context, document);
	else
		page = context;
	if (page == NULL || page->motions == NULL)
		return ENOENT;

	/* Records whether the main page was already clean (or control-only dirty) without query containers. */
	was_clean = 0;
	if (operation != 0 && page->document != NULL && page->containers.count == 0U) {
		needs_layout = page_needs_layout_for_motions(page);
		if (!needs_layout)
			was_clean = 1;
	}

	/* Applies the query or state transition in the motions table. */
	error = css_motions_animation_control(page->motions, serial, operation, time, elapsed);
	if (error != 0)
		return error;

	/* An operation that changed it marked its element for a new style and layout: a rendering update is asked for. */
	if (operation != 0) {
		if (was_clean) {
			page->motions_control_clean = 1;
			page->motions_control_generation = page_generation(page);
		} else {
			page->motions_control_clean = 0;
		}

		/* Schedules a rendering update for the main page. */
		page->motions_none = 0;
		if (page->window != NULL)
			(void)bind_rendering_request(page->window);
	}

	/* Succeeded: applied the main page animation control operation. */
	return 0;
}

/*
 * Populates from and to styles with the start and end values of the active transition
 * identified by serial on the page or child frame owning document.
 */
int
page_css_transition_endpoints(
	void *context,
	struct dom_document *document,
	uint32_t serial,
	struct css_style *from,
	struct css_style *to,
	const char **property)
{
	struct bind_window *window;
	struct page *page;
	int error;

	/* Reads the child frame's motions table when document belongs to a subframe. */
	window = page_frame_window(document);
	if (window != NULL) {
		/* Stops when the child frame has no motions table. */
		if (window->motions_state == NULL)
			return ENOENT;

		/* Reads the transition endpoints from the child frame's motions table. */
		error = css_motions_transition_endpoints(window->motions_state->motions,
							 serial,
							 from,
							 to,
							 property);
		if (error != 0)
			return error;

		/* Succeeded: child frame transition endpoints populated. */
		return 0;
	}

	/* Resolves the page that owns document. */
	if (document != NULL)
		page = page_of_document(context, document);
	else
		page = context;

	/* Stops when no page or motions table owns document. */
	if (page == NULL || page->motions == NULL)
		return ENOENT;

	/* Reads the transition endpoints from the page's motions table. */
	error = css_motions_transition_endpoints(page->motions,
						 serial,
						 from,
						 to,
						 property);
	if (error != 0)
		return error;

	/* Succeeded: page transition endpoints populated. */
	return 0;
}

/* Computes the style of an element of the page's document as page_computed_style does: its box's, or else the cascade's. */
static int
geometry_computed_style(
	struct page *page,
	struct dom_element *element,
	struct css_style *style)
{
	const struct layout_box *box;
	int laid_out;
	int error;

	/* The box's style, when the element has a box (a script reading the style without an animation's value takes the cascade's). */
	laid_out = geometry_layout(page);
	box = NULL;
	if (laid_out && !css_animation_is_off())
		box = geometry_first_box(page, &element->node);
	/* A foreignObject's box has a style made to place it, which is not the element's: it takes the cascade's. */
	if (box != NULL && box->svg_fo == NULL) {
		*style = box->split_style != NULL ? *box->split_style : *box->style;
		return 0;
	}

	/* Otherwise the cascade's. */
	error = geometry_cascade(page, element, style, NULL);
	if (error != 0)
		return error;

	/* A foreignObject is a block, as its box is (its own display stays when it asks for none). */
	if (box != NULL && box->svg_fo != NULL && style->display == CSS_DISPLAY_INLINE)
		style->display = CSS_DISPLAY_BLOCK;

	/* Succeeded: the style. */
	return 0;
}

/*
 * Computes an element's style for bind_host.cascaded_style, for the
 * properties whose values do not depend on the layout: the cascade's
 * without laying the page out again, as page_computed_style would give
 * it.  A page laid out as it is now gives its box's style as
 * page_computed_style does; so does an element whose style the layout
 * changes or decides: one whose style or an ancestor's met a query
 * container or has a vertical writing mode, and any while a view
 * transition is shown.  The root's writing mode and direction are its
 * own, not the body's its box is laid out with.  ENOENT for an element outside the document.
 */
int
page_cascaded_style(
	void *context,
	struct dom_element *element,
	struct css_style *style)
{
	const struct dom_node *walk;
	struct page *page;
	int is_root;
	int changed;
	int bound;
	int error;

	/* An element outside the document, or out of its flat tree, has no style. */
	page = page_of_document(context, element->node.document);
	for (walk = &element->node; dom_flat_parent_assigned(walk) != NULL; walk = dom_flat_parent_assigned(walk))
		continue;
	if (walk != &page->document->node)
		return ENOENT;

	/* A page laid out as it is now, or one showing a view transition, takes its boxes' styles. */
	is_root = dom_flat_parent(&element->node) == &page->document->node;
	changed = page_needs_layout_boxes(page);
	if (!changed || page->transition_on) {
		error = geometry_computed_style(page, element, style);
		if (error == 0 && is_root)
			error = geometry_own_flow(page, element, style);
		return error;
	}

	/* The cascade's, unless the layout would change or decide it. */
	bound = 0;
	error = geometry_cascade(page, element, style, &bound);
	if (error != 0)
		return error;

	/* The root element's box takes its body's writing mode and direction, which may make the layout decide. */
	if (!bound && is_root) {
		error = geometry_root_flow(page, element, style, &bound);
		if (error != 0)
			return error;
	}

	/* A style the layout decides is the layout's. */
	if (bound) {
		error = geometry_computed_style(page, element, style);
		if (error != 0)
			return error;
	}

	/* The computed values of the root element are its own, not the body's its box is laid out with. */
	if (is_root)
		return geometry_own_flow(page, element, style);

	/* Succeeded: the style. */
	return 0;
}

/*
 * Computes an element's style for bind_host.custom_style: the engine's own,
 * which a style's custom properties live as long as (a box's copy of it is
 * not changed when only a custom property is).  A page whose layout is out
 * of date is laid out first when the layout would change or decide the style
 * (bound, as for page_cascaded_style: a query container's size is the
 * layout's).  ENOENT for an element outside the document.
 */
int
page_custom_style(
	void *context,
	struct dom_element *element,
	struct css_style *style)
{
	const struct dom_node *walk;
	struct page *page;
	int changed;
	int laid_out;
	int bound;
	int error;

	/* An element outside the document, or out of its flat tree, has no style. */
	page = page_of_document(context, element->node.document);
	for (walk = &element->node; dom_flat_parent_assigned(walk) != NULL; walk = dom_flat_parent_assigned(walk))
		continue;
	if (walk != &page->document->node)
		return ENOENT;

	/* The cascade's. */
	changed = page_needs_layout_boxes(page);
	bound = 0;
	error = geometry_cascade(page, element, style, &bound);
	if (error != 0)
		return error;

	/* One that the layout decides is computed again once the page is laid out as it is now. */
	if (bound && changed) {
		laid_out = geometry_layout(page);
		if (laid_out)
			error = geometry_cascade(page, element, style, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: the style. */
	return 0;
}

/*
 * Puts the page back at the place a reload left its document at (restore_x,
 * restore_y), once: as soon as the document reaches that far, or with last
 * nonzero (at its load) as far toward it as it goes.  A document that restores
 * the scroll by hand is left alone.  Returns 1 when the page was put there,
 * and 0 while it waits or when there is nothing to restore.
 */
int
page_scroll_restore(
	struct page *page,
	int last)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double zoom;
	int manual;
	int laid_out;

	/* Nothing waits. */
	if (!page->restore_pending)
		return 0;

	/* A document that asked to load at its top stays there. */
	if (bind_window_loads_at_top(page->window)) {
		page->restore_pending = 0;
		return 0;
	}

	/* The document's scripts restore it themselves. */
	manual = bind_window_history_manual(page->window);
	if (manual) {
		page->restore_pending = 0;
		return 0;
	}

	/* A page that cannot be laid out has no range to wait for; at its load it gives up. */
	laid_out = geometry_layout(page);
	if (!laid_out) {
		if (last)
			page->restore_pending = 0;
		return 0;
	}

	/* A document still too short is waited for until its load (a pixel of rounding is let pass). */
	page_scroll_limits(&page->layout, page->viewport_width, page->viewport_height, &low_x, &high_x, &low_y, &high_y);
	if (!last && (page->restore_y > high_y + 1.0 || page->restore_y < low_y - 1.0))
		return 0;

	/* The place is put back, over the scroll to the URL's fragment; the scroll is in CSS pixels. */
	page->restore_pending = 0;
	page->fragment_pending = 0;
	zoom = geometry_page_zoom(page);
	page_scroll_to(page, page->restore_x / zoom, page->restore_y / zoom);

	/* Succeeded: the page is where the reload left it. */
	return 1;
}

/*
 * Moves the page's scroll within document bounds for bind_host.scroll_to.
 * The range of each axis runs from the scroll origin: zero up to the overflow, or down to minus the overflow when the
 * root's writing mode and direction start that axis at the far edge.
 */
void
page_scroll_to(
	void *context,
	double x,
	double y)
{
	struct page *page;
	struct page_scroll_motion *motion;
	int laid_out;
	int moved;

	/* A scroll made at once takes the page from one that moves by itself. */
	page = context;
	motion = page_scroll_motion_find(page, &page->document->node);
	if (motion != NULL) {
		motion->scroller = NULL;
		(void)bind_note_scroll(&page->document->node, 0);
	}

	/* The place is in CSS pixels; the view scrolls in device pixels. */
	x *= geometry_page_zoom(page);
	y *= geometry_page_zoom(page);
	laid_out = geometry_scroll_bound(page, &x, &y);

	/* The page is there now, and the scroll event is due when it moved. */
	moved = x != page->scroll_x || y != page->scroll_y;
	geometry_scroll_place(page, x, y, laid_out);
	if (moved) {
		(void)bind_note_scroll(&page->document->node, 0);
		geometry_scroll_followers(page, laid_out);
	}

	/* Succeeded: the view will consume the bounded scroll request. */
	return;
}

/*
 * Holds a place (CSS pixels) of the page's scroll within what the document
 * scrolls over, as page_scroll_to would put it there.
 */
void
page_scroll_bound(
	struct page *page,
	double *x,
	double *y)
{
	double across;
	double down;
	double zoom;

	/* In device pixels, within the limits, and back. */
	zoom = geometry_page_zoom(page);
	across = *x * zoom;
	down = *y * zoom;
	(void)geometry_scroll_bound(page, &across, &down);
	*x = across / zoom;
	*y = down / zoom;
}

/*
 * Puts the page's scroll at a step (CSS pixels) of one that moves by itself,
 * in whole device pixels on the way and on the view's units at its end (last).
 * The range is that of the layout as it is: none is made here, and the next
 * one holds the scroll within its own.
 */
void
page_scroll_motion_place(
	struct page *page,
	double x,
	double y,
	int last)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	int within;
	int current;
	int needed;
	int moved;

	/* The view counts in layout units, and a place on the way in whole pixels so that the view keeps it as it is. */
	x *= geometry_page_zoom(page);
	y *= geometry_page_zoom(page);
	if (last) {
		x = layout_to_px(layout_place_from_px((float)x));
		y = layout_to_px(layout_place_from_px((float)y));
	} else {
		x = rint(x);
		y = rint(y);
	}

	/* Within the range of the layout there is. */
	if (page->laid_out) {
		within = geometry_scroll_within(page, x, y);
		if (!within) {
			page_scroll_limits(&page->layout, page->viewport_width, page->viewport_height, &low_x, &high_x, &low_y, &high_y);
			page_scroll_clamp(&x, low_x, high_x);
			page_scroll_clamp(&y, low_y, high_y);
		}
	}

	/* The page is there now; the boxes of a layout that is current move with it. */
	moved = x != page->scroll_x || y != page->scroll_y;
	if (moved) {
		current = 0;
		if (page->laid_out) {
			needed = page_needs_layout(page);
			if (!needed)
				current = 1;
		}
		geometry_scroll_place(page, x, y, current);
		geometry_scroll_followers(page, current);
	}

	/* A step on the way has its scroll event, the last one the scrollend too. */
	if (moved || last)
		(void)bind_note_scroll(&page->document->node, last ? 0 : 3);
}

/*
 * Finds how far a document laid out in a tree scrolls in a viewport of a size (in the tree's pixels): from the scroll
 * origin up to the overflow on each axis, or down to minus it when the root's writing mode and direction start that
 * axis at the far edge.
 */
void
page_scroll_limits(
	const struct layout_tree *tree,
	double width,
	double height,
	double *low_x,
	double *high_x,
	double *low_y,
	double *high_y)
{
	struct bind_box extent;
	double origin_x;
	double origin_y;
	double far_x;
	double far_y;
	double reach_y;

	*low_x = 0.0;
	*high_x = 0.0;
	*low_y = 0.0;
	*high_y = layout_to_px(tree->document_height) - height;
	memset(&extent, 0, sizeof(extent));

	/* Accounts for the root's own margin and border offset in the viewport when measuring scrollable overflow. */
	if (tree->root != NULL) {
		geometry_scroll_size(tree->root, &extent);
		origin_x = layout_to_px(tree->root->x + tree->root->border[CSS_LEFT]);
		origin_y = layout_to_px(tree->root->y + tree->root->border[CSS_TOP]);
		if (extent.scroll_flip_x) {
			far_x = origin_x + layout_to_px(tree->root->padding[CSS_LEFT] + tree->root->width + tree->root->padding[CSS_RIGHT]);
			*high_x = extent.scroll_width - far_x;
		} else {
			*high_x = origin_x + extent.scroll_width - width;
		}
		if (extent.scroll_flip_y) {
			far_y = origin_y + layout_to_px(tree->root->padding[CSS_TOP] + tree->root->height + tree->root->padding[CSS_BOTTOM]);
			*high_y = extent.scroll_height - far_y;
		} else {
			reach_y = origin_y + extent.scroll_height - height;
			if (reach_y > *high_y)
				*high_y = reach_y;
		}
	}
	if (extent.scroll_flip_x) {
		*low_x = -*high_x;
		*high_x = 0.0;
	}
	if (extent.scroll_flip_y) {
		*low_y = -*high_y;
		*high_y = 0.0;
	}
	if (*high_x < 0.0)
		*high_x = 0.0;
	if (*high_y < 0.0)
		*high_y = 0.0;
	if (*low_x > 0.0)
		*low_x = 0.0;
	if (*low_y > 0.0)
		*low_y = 0.0;
}

/* Puts a scroll inside its limits (a number that is not one is the origin). */
void
page_scroll_clamp(
	double *value,
	double low,
	double high)
{
	if (*value != *value)
		*value = 0.0;
	if (*value < low)
		*value = low;
	if (*value > high)
		*value = high;
}

/*
 * Tells the events of the transitions and animations of a frame's document after a rendering update of its window, as the
 * frame shows it now (bind_host.child_rendering): those of a shown frame from its layout, those of one not shown end.
 */
void
page_child_rendering(
	void *context,
	struct bind_window *window)
{
	struct page *page;
	struct dom_document *document;
	struct css_engine *engine;
	struct bind_style_context *styles;
	struct bind_motions *state;
	const struct layout_transition *transition;
	struct page_child_tree *over;
	struct geometry_child_lease lease;
	struct bind_box box;
	struct vm_cell *root;
	double zoom;
	int width;
	int height;
	int shown;
	int status;
	int relayout;
	int built;

	/* A window with something to tell (a frame with nothing moving is not laid out for it). */
	page = context;
	state = window->motions_state;
	if (state == NULL || (!state->active && !bind_window_motions_due(state)))
		return;

	/* Its document and cascade, after the page's own layout (which sizes the frame). */
	document = bind_window_child_document(window);
	if (document == NULL || !geometry_layout(page))
		return;
	status = bind_window_child_styles(window, &engine, &width, &height);
	if (status != 0 || engine == NULL || bind_window_child_document(window) != document)
		return;

	/* The table stays while it is used, even when the window lets it go meanwhile. */
	state = bind_window_motions_hold(window);
	if (state == NULL)
		return;
	state->wake = 0;

	/* A frame of no box (display: none, or below one) shows nothing of its document. */
	shown = window->frame != NULL && page_node_box(page, &window->frame->node, &box);
	if (!shown) {
		page_child_animations_hidden(state);
		bind_window_motions_let_go(state);
		return;
	}

	/* The document laid out in the pixels of its zoom, at a viewport of no width or height too. */
	zoom = (double)css_engine_base_zoom(engine);
	if (width < 0 || height < 0 || !geometry_child_size(window, zoom, &width, &height)) {
		bind_window_motions_let_go(state);
		return;
	}
	root = &document->node.cell;
	status = vm_heap_add_root(page->heap, &root);
	if (status != 0) {
		bind_window_motions_let_go(state);
		return;
	}

	/* The events of what the layout shows. */
	styles = bind_window_child_styles_hold(window, engine);
	if (styles != NULL) {
		status = geometry_child_lend(page, document, engine, width, height, zoom, &lease);
		if (status == 0) {
			/*
			 * While a view transition is shown, its pseudo-elements' animations are told from a layout with its tree (without
			 * it they would be forgotten as not shown, and never end).  No entry of the frame cache goes meanwhile.
			 */
			page->frame_cache_busy++;
			over = NULL;
			transition = page_frame_transition(page, document);
			if (transition != NULL && transition->show) {
				status = page_child_tree_make(page, document, engine, width, height, lease.record->laid.scroll_x, lease.record->laid.scroll_y, transition,
				    0, &over, &built);
				if (status != 0)
					over = NULL;
			}
			page_child_animations_sync(state, engine, over != NULL ? &over->tree : lease.tree);
			page_child_tree_unref(over);
			page->frame_cache_busy--;
			relayout = page_child_timelines_settle(page, window, lease.tree, (double)width, (double)height, zoom);
			geometry_child_return(page, &lease);

			/* A scroll timeline's new sample is laid out once more. */
			if (relayout && geometry_child_lend(page, document, engine, width, height, zoom, &lease) == 0) {
				page_child_animations_sync(state, engine, lease.tree);
				geometry_child_return(page, &lease);
			}
		}
		bind_window_child_styles_discard(styles);
	}
	vm_heap_remove_root(page->heap, &root);
	bind_window_motions_let_go(state);
}

/*
 * Gives a frame's cascade the sizes of its document's query containers, from a
 * layout of it as it is now (one kept of it serves), and retires the styles
 * made with other sizes (bind_host.child_containers_sync).  A frame of no
 * width or height is laid out too.  Nothing is done for a window with no
 * document, cascade or viewport, or without memory.
 */
void
page_child_containers_sync(
	void *context,
	struct bind_window *window)
{
	struct page *page;
	struct dom_document *document;
	struct css_engine *engine;
	struct bind_style_context *styles;
	struct geometry_child_lease lease;
	struct vm_cell *root;
	uint32_t lookups;
	double zoom;
	int width;
	int height;
	int status;

	/* A window with a document and a cascade, after the page's own layout (which sizes the frame). */
	page = context;
	document = bind_window_child_document(window);
	if (document == NULL || !geometry_layout(page))
		return;
	status = bind_window_child_styles(window, &engine, &width, &height);
	if (status != 0 || engine == NULL || bind_window_child_document(window) != document)
		return;

	/* A cascade none of whose styles asked for a query container has nothing to be told. */
	lookups = css_engine_container_lookups(engine);
	if (lookups == 0U)
		return;

	/* The document laid out in the pixels of its zoom, at a viewport of no width or height too. */
	zoom = (double)css_engine_base_zoom(engine);
	if (width < 0 || height < 0 || !geometry_child_size(window, zoom, &width, &height))
		return;
	root = &document->node.cell;
	status = vm_heap_add_root(page->heap, &root);
	if (status != 0)
		return;

	/* The engine is held for the whole call, as a layout made with it holds it. */
	styles = bind_window_child_styles_hold(window, engine);
	if (styles == NULL) {
		vm_heap_remove_root(page->heap, &root);
		return;
	}
	status = geometry_child_lend(page, document, engine, width, height, zoom, &lease);
	vm_heap_remove_root(page->heap, &root);
	if (status != 0) {
		bind_window_child_styles_discard(styles);
		return;
	}

	/* The sizes of its query containers go to the cascade; without memory it has none, and answers as before them. */
	(void)page_child_containers_note(engine, lease.tree);
	geometry_child_return(page, &lease);
	bind_window_child_styles_discard(styles);
}

/*
 * Finds the laid-out size of a frame's document for bind_host.child_document_size: what its viewport scrolls over
 * (zero when it cannot be laid out).
 */
void
page_child_document_size(
	void *context,
	struct bind_window *window,
	double *width,
	double *height)
{
	struct geometry_child_lease tree;
	double zoom;
	int viewport_width;
	int viewport_height;

	*width = 0.0;
	*height = 0.0;
	if (!geometry_child_tree(context, window, &tree, &viewport_width, &viewport_height, &zoom))
		return;
	geometry_document_extent(tree.tree, width, height);
	*width /= zoom;
	*height /= zoom;
	geometry_child_return(context, &tree);
}

/*
 * Moves a frame's document's scroll within the document for bind_host.child_scroll_to, as page_scroll_to does the
 * page's; a change is noted on the document, so that the page paints the frame again.
 */
void
page_child_scroll_to(
	void *context,
	struct bind_window *window,
	double x,
	double y)
{
	struct dom_document *document;
	struct geometry_child_lease tree;
	double zoom;
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	int width;
	int height;

	/* The document's limits, from a layout of it at its viewport's size (none: the origin), in its CSS pixels. */
	document = bind_window_child_document(window);
	if (document == NULL)
		return;
	low_x = 0.0;
	high_x = 0.0;
	low_y = 0.0;
	high_y = 0.0;
	if (geometry_child_tree(context, window, &tree, &width, &height, &zoom)) {
		page_scroll_limits(tree.tree, (double)width, (double)height, &low_x, &high_x, &low_y, &high_y);
		low_x /= zoom;
		high_x /= zoom;
		low_y /= zoom;
		high_y /= zoom;
		geometry_child_return(context, &tree);
	}
	if (bind_window_child_document(window) != document)
		return;

	/* The place, within them. */
	page_scroll_clamp(&x, low_x, high_x);
	page_scroll_clamp(&y, low_y, high_y);
	if (x == document->scroll_x && y == document->scroll_y)
		return;

	/* Succeeded: the document is scrolled, and painted again. */
	document->scroll_x = x;
	document->scroll_y = y;
	dom_note_change(&document->node, DOM_CHANGE_SCROLL, NULL, NULL);
	(void)bind_note_scroll(&document->node, 0);
}

/*
 * Tells which axes of a document's viewport the person may scroll (a wheel, a key, a finger): the viewport's overflow
 * is the root's, or the body's when the root leaves its own visible on both axes; hidden and clip keep the person
 * from an axis (a script still scrolls it), any other value lets the person scroll it.
 */
void
page_viewport_user_axes(
	const struct layout_tree *tree,
	int *user_x,
	int *user_y)
{
	const struct layout_box *from;
	const struct layout_box *child;

	*user_x = 1;
	*user_y = 1;
	from = tree->root;
	if (from == NULL || from->style == NULL)
		return;
	if (!layout_propagation_stopped(from) &&
	    from->style->overflow_x == CSS_OVERFLOW_VISIBLE &&
	    from->style->overflow_y == CSS_OVERFLOW_VISIBLE) {
		for (child = from->first_child; child != NULL; child = child->next) {
			if (child->node != NULL && child->style != NULL && dom_element_is(child->node, DOM_NS_HTML, DOM_TAG_BODY)) {
				from = child;
				break;
			}
		}
	}
	*user_x = from->style->overflow_x != CSS_OVERFLOW_HIDDEN && from->style->overflow_x != CSS_OVERFLOW_CLIP;
	*user_y = from->style->overflow_y != CSS_OVERFLOW_HIDDEN && from->style->overflow_y != CSS_OVERFLOW_CLIP;
}

/*
 * Moves the scroll of the page's own document by a distance (device pixels, down and right positive) as the person
 * does, inside the document, on the axes its overflow lets the person scroll, or only tells whether it would (apply 0);
 * for a page no view keeps the scroll of.  Its scroll event is due.  Returns whether it moves.
 */
int
page_scroll_own(
	struct page *page,
	int apply,
	double delta_x,
	double delta_y)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double x;
	double y;
	int user_x;
	int user_y;
	int laid_out;

	/* The document's range, as it is laid out now. */
	laid_out = page_layout_current(page);
	if (!laid_out)
		return 0;
	page_scroll_limits(&page->layout, page->viewport_width, page->viewport_height, &low_x, &high_x, &low_y, &high_y);
	page_viewport_user_axes(&page->layout, &user_x, &user_y);

	/* The place, on each axis the person may scroll. */
	x = page->scroll_x;
	y = page->scroll_y;
	if (user_x) {
		x += delta_x;
		page_scroll_clamp(&x, low_x, high_x);
	}
	if (user_y) {
		y += delta_y;
		page_scroll_clamp(&y, low_y, high_y);
	}
	if (x == page->scroll_x && y == page->scroll_y)
		return 0;

	/* The page is there now. */
	if (apply)
		page_set_scroll(page, x, y, 1);
	return 1;
}

/* Keeps the scroll of the page's own document inside the document as it is laid out now, for a page no view keeps the scroll of. */
void
page_scroll_keep(
	struct page *page)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double x;
	double y;

	page_scroll_limits(&page->layout, page->viewport_width, page->viewport_height, &low_x, &high_x, &low_y, &high_y);
	x = page->scroll_x;
	y = page->scroll_y;
	page_scroll_clamp(&x, low_x, high_x);
	page_scroll_clamp(&y, low_y, high_y);
	if (x != page->scroll_x || y != page->scroll_y)
		page_set_scroll(page, x, y, 0);
}

/* Tells whether an axis's overflow lets the person scroll it (auto or scroll; visible counts as auto when the other axis is not visible or clip). */
static int
geometry_user_axis(
	int own,
	int other)
{
	if (own == CSS_OVERFLOW_VISIBLE && other != CSS_OVERFLOW_VISIBLE && other != CSS_OVERFLOW_CLIP)
		own = CSS_OVERFLOW_AUTO;
	return own == CSS_OVERFLOW_AUTO || own == CSS_OVERFLOW_SCROLL;
}

/* Finds an element's scroll range and place (person: an axis its overflow keeps from the person has none). */
static int
geometry_scroll_range(
	const struct layout_tree *tree,
	const struct dom_element *element,
	struct page_scroll_state *state,
	int person)
{
	const struct layout_box *first;
	struct bind_box box;
	double range_x;
	double range_y;
	double zoom;
	int list;
	int textarea;
	int own_x;
	int own_y;
	int user_x;
	int user_y;

	memset(state, 0, sizeof(*state));
	first = layout_box_of(tree, &element->node);
	if (first == NULL)
		return 0;
	/* A list box is replaced, or a block when it is positioned or floats. */
	list = first->control == DOM_CONTROL_SELECT && (first->kind == LAYOUT_REPLACED || (first->kind == LAYOUT_BLOCK && first->list_rows != NULL));
	textarea = (first->kind == LAYOUT_REPLACED || first->kind == LAYOUT_BLOCK) && first->control == DOM_CONTROL_TEXTAREA;
	if (!list && !textarea && (first->kind != LAYOUT_BLOCK || !layout_clips(first)))
		return 0;
	memset(&box, 0, sizeof(box));
	if (!geometry_tree_box_layout(tree, first, (struct dom_node *)&element->node, &box, 1) || !box.scrolls)
		return 0;
	zoom = geometry_box_zoom(first);
	range_x = box.scroll_width - (box.width - box.border_left - box.border_right);
	range_y = box.scroll_height - (box.height - box.border_top - box.border_bottom);
	/* A textarea scrolls whatever its overflow, and its visible is auto (hidden still keeps the person from an axis). */
	own_x = first->style->overflow_x;
	own_y = first->style->overflow_y;
	if (textarea && own_x == CSS_OVERFLOW_VISIBLE)
		own_x = CSS_OVERFLOW_AUTO;
	if (textarea && own_y == CSS_OVERFLOW_VISIBLE)
		own_y = CSS_OVERFLOW_AUTO;
	user_x = 1;
	user_y = 1;
	if (person) {
		user_x = geometry_user_axis(own_x, own_y);
		user_y = geometry_user_axis(own_y, own_x);
	}
	if (range_x < 0.0 || list || !user_x)
		range_x = 0.0;
	if (range_y < 0.0 || (!list && !user_y))
		range_y = 0.0;
	if (box.scroll_flip_x)
		state->low_x = -range_x;
	else
		state->high_x = range_x;
	if (box.scroll_flip_y)
		state->low_y = -range_y;
	else
		state->high_y = range_y;
	/* The element's scroll counts CSS pixels of its document; the state, the layout's pixels. */
	state->zoom = zoom;
	state->x = element->scroll_x * zoom;
	state->y = element->scroll_y * zoom;
	state->width = box.width - box.border_left - box.border_right;
	state->height = box.height - box.border_top - box.border_bottom;

	/* Succeeded: it scrolls. */
	return 1;
}

/*
 * Finds how far the person may scroll an element of a laid out tree (a wheel, a finger), in that tree's pixels: the
 * range of each axis from the scroll origin, as script scrolls it, and none on an axis its overflow keeps from the
 * person (hidden scrolls by script only).  Returns 0 when its box is not a scroll container (the root's and the body's
 * overflow are the viewport's).
 */
int
page_user_scroll_range(
	const struct layout_tree *tree,
	const struct dom_element *element,
	struct page_scroll_state *state)
{
	int ranged;

	/* The axes the person may move. */
	ranged = geometry_scroll_range(tree, element, state, 1);

	/* Reports whether it scrolls. */
	return ranged;
}

/* Finds how far a script may scroll an element, as page_user_scroll_range does but with a hidden axis's range too. */
int
page_script_scroll_range(
	const struct layout_tree *tree,
	const struct dom_element *element,
	struct page_scroll_state *state)
{
	int ranged;

	/* Every axis that has a way to go. */
	ranged = geometry_scroll_range(tree, element, state, 0);

	/* Reports whether it scrolls. */
	return ranged;
}

/*
 * Frees the page's index of boxes.
 */
void
page_box_index_release(
	struct page *page)
{
	/* The slots, and with them the lines found for the texts. */
	free(page->box_index);
	page->box_index = NULL;
	page->box_index_capacity = 0;
	page->box_index_used = 0;
	page->box_index_updated = 0;
	page->box_index_split = 0;
	page->box_index_lined = 0;
	layout_line_index_release(&page->line_index);

	/* Succeeded: no native box pointer remains cached. */
	return;
}

/*
 * Brings the index of the boxes up to the layout just made (page.layout, whose
 * serial page.layout_serial has not counted yet).  When that layout took boxes
 * of the tree the index is of, the boxes it made are put into it and the ones
 * it took keep their entries, so only what was built again is walked.  The
 * entry of a box that went stays: its box is in the memory the new tree has,
 * and a lookup finds that it is not in the tree.  An index that cannot be
 * brought up to date (a tree made whole or made twice for its query
 * containers, split inline boxes, too many entries) is released, to be made
 * again when next asked for.
 */
void
page_box_index_update(
	struct page *page)
{
	int error;

	if (page->box_index == NULL)
		return;

	/* Only the index of the tree whose memory this one took. */
	if (page->box_index_split || page->layout.root == NULL || page->layout.adopted_serial == 0 ||
	    page->layout.adopted_serial != page->box_index_tree) {
		page_box_index_release(page);
		return;
	}
	error = geometry_index_new(page, page->layout.root, 0);
	if (error != 0) {
		page_box_index_release(page);
		return;
	}
	page->box_index_serial = page->layout_serial;
	page->box_index_tree = page->layout.serial;
	page->box_index_updated = 1;
	page->box_index_lined = 0;

	/* Succeeded: the index describes the new layout. */
	return;
}

/*
 * Writes the place an inline node's lines give it for offsetLeft and its kin: the top left corner of its first
 * line's rectangle, and the size of its lines' rectangles together (an empty one counts only while every one before
 * it is empty too).  Leaves offset as it is when the node lists no rectangle.
 */
static void
geometry_offset_lines(
	const struct layout_tree *tree,
	const struct layout_box *first,
	const struct dom_node *node,
	struct bind_rect *offset)
{
	struct layout_rect local[64];
	struct layout_rect *lines;
	struct layout_rect all;
	layout_unit right;
	layout_unit bottom;
	size_t found;
	size_t count;
	size_t index;

	/* The rectangles, on the heap when there are more than a few; without memory, the first few. */
	found = layout_node_line_rects(tree, first, node, local, sizeof(local) / sizeof(local[0]));
	if (found == 0)
		return;
	lines = local;
	count = found;
	if (found > sizeof(local) / sizeof(local[0])) {
		lines = found <= SIZE_MAX / sizeof(*lines) ? malloc(found * sizeof(*lines)) : NULL;
		if (lines == NULL) {
			lines = local;
			count = sizeof(local) / sizeof(local[0]);
		} else {
			count = layout_node_line_rects(tree, first, node, lines, found);
			if (count > found)
				count = found;
		}
	}

	/* The first, then each of the rest united with it. */
	all = lines[0];
	for (index = 1; index < count; index++) {
		if (all.width <= 0 || all.height <= 0) {
			all = lines[index];
			continue;
		}
		if (lines[index].width <= 0 || lines[index].height <= 0)
			continue;
		right = all.x + all.width > lines[index].x + lines[index].width ? all.x + all.width : lines[index].x + lines[index].width;
		bottom = all.y + all.height > lines[index].y + lines[index].height ? all.y + all.height : lines[index].y + lines[index].height;
		all.x = all.x < lines[index].x ? all.x : lines[index].x;
		all.y = all.y < lines[index].y ? all.y : lines[index].y;
		all.width = right - all.x;
		all.height = bottom - all.y;
	}

	/* Succeeded: where its first line starts, and how large its lines are. */
	offset->x = layout_to_px(lines[0].x);
	offset->y = layout_to_px(lines[0].y);
	offset->width = layout_to_px(all.width);
	offset->height = layout_to_px(all.height);
	if (lines != local)
		free(lines);
}

/*
 * Finds the used margins and paddings of a box, in the order top, right, bottom, left.  A box cut around its blocks
 * has no edges of its own: its parts before and after its blocks have them on all four sides, and without such a
 * part its style as given is resolved against its containing block's inline size, which is its own.
 */
static void
geometry_edges(
	const struct layout_box *box,
	layout_unit margin[4],
	layout_unit padding[4])
{
	const struct layout_box *part;
	const struct css_style *style;
	layout_unit basis;
	int side;

	/* An ordinary box's, or the part's. */
	part = box;
	if (layout_inline_split(box))
		part = box->split_lead != NULL ? box->split_lead : box->split_tail;
	if (part != NULL) {
		for (side = 0; side < 4; side++) {
			margin[side] = part->margin[side];
			padding[side] = part->padding[side];
		}
		return;
	}

	/* Its style as given, against its own inline size (its height in a vertical writing mode). */
	style = box->split_style != NULL ? box->split_style : box->style;
	basis = box->width;
	if (box->parent->style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
		basis = box->height;
	for (side = 0; side < 4; side++) {
		margin[side] = geometry_side(&style->margin[side], basis);
		padding[side] = geometry_side(&style->padding[side], basis);
	}
}

/* Resolves a margin or a padding: pixels, or a percentage of a width; auto is none. */
static layout_unit
geometry_side(
	const struct css_length *length,
	layout_unit width)
{
	if (length->unit == CSS_UNIT_PX)
		return layout_from_px(length->value);
	if (css_length_relative(length))
		return layout_length_percent(width, length);
	return 0;
}

/*
 * Tells the zoom the page's own document is under: its device pixels for each CSS pixel.  The layout, the paint and the
 * view's scroll are in device pixels; what a script sees is in CSS pixels.
 */
static double
geometry_page_zoom(
	const struct page *page)
{
	return page->device_scale > 0.0 ? page->device_scale : 1.0;
}

/* Tells the zoom the document of a box is under (the base zoom of its engine). */
static double
geometry_box_zoom(
	const struct layout_box *box)
{
	if (box == NULL || box->style == NULL || !(box->style->zoom_base > 0.0f))
		return 1.0;
	return (double)box->style->zoom_base;
}

/* Tells the zoom of a box besides its document's: the product of the zoom properties of its element and its ancestors. */
static double
geometry_own_zoom(
	const struct layout_box *box)
{
	if (box == NULL || box->style == NULL || !(box->style->zoom_eff > 0.0f))
		return 1.0;
	return (double)box->style->zoom_eff / geometry_box_zoom(box);
}

/* Makes margins of CSS pixels ones of device pixels (a percentage stays as it is). */
static void
geometry_margins_scale(
	const struct bind_margins *margins,
	double zoom,
	struct bind_margins *out)
{
	unsigned side;

	*out = *margins;
	for (side = 0; side < 4U; side++) {
		if ((margins->percent & (1U << side)) == 0U)
			out->value[side] *= zoom;
	}
}

/* Divides a rectangle by the zoom. */
static void
geometry_rect_unscale(
	struct bind_rect *rect,
	double zoom)
{
	rect->x /= zoom;
	rect->y /= zoom;
	rect->width /= zoom;
	rect->height /= zoom;
}

/*
 * Reports a node's box, as the layout of tree has it, for a script: in the CSS pixels of the document, that is the
 * layout's pixels without the document's zoom (box->zoom is the zoom of the box besides it).
 */
static int
geometry_tree_box(
	const struct layout_tree *tree,
	const struct layout_box *first,
	struct dom_node *node,
	struct bind_box *box,
	int scroll)
{
	if (!geometry_tree_box_layout(tree, first, node, box, scroll))
		return 0;
	geometry_box_unzoom(first, box);
	return 1;
}

/*
 * Gives a box measured in the layout's pixels the zoom of the box first it was measured in, and turns its lengths into the
 * CSS pixels of the document.
 */
static void
geometry_box_unzoom(
	const struct layout_box *first,
	struct bind_box *box)
{
	double zoom;
	unsigned index;

	zoom = geometry_box_zoom(first);
	box->device_zoom = (double)first->style->zoom_eff;
	box->zoom = (double)first->style->zoom_eff / zoom;
	if (zoom == 1.0)
		return;
	box->x /= zoom;
	box->y /= zoom;
	box->width /= zoom;
	box->height /= zoom;
	geometry_rect_unscale(&box->offset, zoom);
	geometry_rect_unscale(&box->drawn, zoom);
	box->moved_x /= zoom;
	box->moved_y /= zoom;
	box->border_top /= zoom;
	box->border_right /= zoom;
	box->border_bottom /= zoom;
	box->border_left /= zoom;
	box->margin_top /= zoom;
	box->margin_right /= zoom;
	box->margin_bottom /= zoom;
	box->margin_left /= zoom;
	box->padding_top /= zoom;
	box->padding_right /= zoom;
	box->padding_bottom /= zoom;
	box->padding_left /= zoom;
	for (index = 0; index < 4U; index++)
		box->inset[index] /= zoom;
	box->scroll_width /= zoom;
	box->scroll_height /= zoom;
	for (index = 0; index < 4U; index++) {
		box->scroll_margin[index] /= zoom;
		box->scroll_padding[index] /= zoom;
	}
}

/*
 * Reports a node's box in the pixels of the layout of tree: the same border and content geometry from the page's own tree or
 * a child's.  What a block scrolls over walks the boxes inside it: it is measured only when scroll is nonzero.
 */
static int
geometry_tree_box_layout(
	const struct layout_tree *tree,
	const struct layout_box *first,
	struct dom_node *node,
	struct bind_box *box,
	int scroll)
{
	struct layout_rect rect;
	const struct layout_box *up;
	layout_unit margin[4];
	layout_unit padding[4];
	int own;
	int found;
	int block;
	int fixed;
	int held;
	int index;

	/* A block's own border box differs from the union of ordinary inline fragments. */
	own = geometry_own_place(first);
	if (own) {
		rect.x = first->x;
		rect.y = first->y;
		rect.width = first->border[CSS_LEFT] + first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT] + first->border[CSS_RIGHT];
		rect.height = first->border[CSS_TOP] + first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM] + first->border[CSS_BOTTOM];
	} else {
		/* No box: nothing to measure (display: none or contents). */
		if (first == NULL)
			return 0;
		found = layout_node_bounds_from(tree, first, node, &rect);

		/* An inline box or a forced break with no piece of its own still has its place on its line. */
		if (!found && first->node == node && (first->kind == LAYOUT_INLINE || first->kind == LAYOUT_LINE_BREAK))
			found = layout_node_line_rects(tree, first, node, &rect, 1) > 0;
		if (!found)
			return 0;
	}

	/* The rectangle in pixels. */
	box->x = layout_to_px(rect.x);
	box->y = layout_to_px(rect.y);
	box->width = layout_to_px(rect.width);
	box->height = layout_to_px(rect.height);

	/* What the offset measures take: an inline element's lines, else the same rectangle. */
	box->offset.x = box->x;
	box->offset.y = box->y;
	box->offset.width = box->width;
	box->offset.height = box->height;
	if (!own && (first->kind == LAYOUT_INLINE || layout_inline_split(first)) && node->type == DOM_ELEMENT)
		geometry_offset_lines(tree, first, node, &box->offset);

	/* Where it is painted, under the scales around it. */
	geometry_scale_rect(first, &rect);
	box->drawn.x = layout_to_px(rect.x);
	box->drawn.y = layout_to_px(rect.y);
	box->drawn.width = layout_to_px(rect.width);
	box->drawn.height = layout_to_px(rect.height);

	/* How far transforms and scrolling moved it. */
	geometry_box_moved(first, box);

	/* A foreignObject's box is placed by its svg, whose viewport its own computed values are of. */
	if (first != NULL && first->svg_fo != NULL) {
		box->svg_known = 1;
		for (index = 0; index < 4; index++)
			box->svg_box[index] = (double)first->svg_fo->rect[index];
		box->svg_view[0] = (double)first->svg_fo->view[0];
		box->svg_view[1] = (double)first->svg_fo->view[1];
	}

	/* The first box: a block (or a replaced or atomic box) has a client area and borders, an inline box (one cut around its blocks too) not. */
	block = 0;
	if (first != NULL) {
		if (first->kind == LAYOUT_BLOCK && !layout_inline_split(first)) {
			block = 1;
		} else if (first->kind == LAYOUT_REPLACED) {
			block = 1;
		} else if (first->atomic) {
			block = 1;
		}
	}

	/* Its borders, in the order top, right, bottom, left. */
	box->block = block;
	if (block) {
		box->table = first->style->display == CSS_DISPLAY_TABLE || first->style->display == CSS_DISPLAY_INLINE_TABLE;
		box->border_top = layout_to_px(first->border[0]);
		box->border_right = layout_to_px(first->border[1]);
		box->border_bottom = layout_to_px(first->border[2]);
		box->border_left = layout_to_px(first->border[3]);
	}

	/* Its used margins and paddings. */
	if (first != NULL) {
		geometry_edges(first, margin, padding);
		box->margin_top = layout_to_px(margin[0]);
		box->margin_right = layout_to_px(margin[1]);
		box->margin_bottom = layout_to_px(margin[2]);
		box->margin_left = layout_to_px(margin[3]);
		box->padding_top = layout_to_px(padding[0]);
		box->padding_right = layout_to_px(padding[1]);
		box->padding_bottom = layout_to_px(padding[2]);
		box->padding_left = layout_to_px(padding[3]);
		box->vertical = first->style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
		geometry_scroll_snap(tree, first, node, box);
		box->inset_known = first->used_inset_known;
		box->inset[0] = layout_to_px(first->used_inset[0]);
		box->inset[1] = layout_to_px(first->used_inset[1]);
		box->inset[2] = layout_to_px(first->used_inset[2]);
		box->inset[3] = layout_to_px(first->used_inset[3]);

		/* How the layout places it and what it places (layout_containing_box). */
		box->contains_fixed = layout_contains_fixed(first);
		box->contains_absolute = layout_contains_absolute(first) ||
		    (first->kind == LAYOUT_INLINE && first->style->position != CSS_POSITION_STATIC);
		if (first->out_of_flow)
			box->out_of_flow = first->style->position == CSS_POSITION_FIXED ? CSS_POSITION_FIXED : CSS_POSITION_ABSOLUTE;
		/* Fixed to the viewport: the outermost fixed box out of the flow around it has no box above it that contains it. */
		fixed = 0;
		held = 0;
		for (up = first; up != NULL; up = layout_above(up)) {
			if (up->out_of_flow && up->style->position == CSS_POSITION_FIXED) {
				fixed = 1;
				held = 0;
			} else if (fixed && layout_contains_fixed(up)) {
				held = 1;
			}
		}
		box->viewport_fixed = fixed && !held;
	}

	/* What a block scrolls over. */
	if (first != NULL && block && first->kind == LAYOUT_BLOCK) {
		if (scroll)
			geometry_scroll_size(first, box);
		box->scrolls = layout_clips(first) && (first->style->overflow_x == CSS_OVERFLOW_HIDDEN ||
		    first->style->overflow_x == CSS_OVERFLOW_SCROLL || first->style->overflow_x == CSS_OVERFLOW_AUTO ||
		    first->style->overflow_y == CSS_OVERFLOW_HIDDEN || first->style->overflow_y == CSS_OVERFLOW_SCROLL ||
		    first->style->overflow_y == CSS_OVERFLOW_AUTO);
	}

	/* A list box scrolls over its rows. */
	if (first != NULL && (first->kind == LAYOUT_REPLACED || first->kind == LAYOUT_BLOCK) && first->control == DOM_CONTROL_SELECT && node->type == DOM_ELEMENT)
		geometry_list_box_size(first, (struct dom_element *)node, box);

	/* A textarea, atomic inline or a block, scrolls over the lines of its value whatever its overflow (visible is auto for it). */
	if (first != NULL && (first->kind == LAYOUT_REPLACED || first->kind == LAYOUT_BLOCK) && first->control == DOM_CONTROL_TEXTAREA &&
	    node->type == DOM_ELEMENT) {
		geometry_textarea_size(tree, first, (struct dom_element *)node, box);
		box->scrolls = 1;
	}

	/* Succeeded: the node has a box. */
	return 1;
}

/* Finds the select of the list box an option or optgroup is a row of; NULL when it is not such a row. */
static struct dom_node *
geometry_list_select(
	struct dom_node *node)
{
	struct dom_node *select;
	int option;

	option = dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTION);
	if (!option && !dom_element_is(node, DOM_NS_HTML, DOM_TAG_OPTGROUP))
		return NULL;
	select = node->parent;
	if (option && select != NULL && dom_element_is(select, DOM_NS_HTML, DOM_TAG_OPTGROUP))
		select = select->parent;
	if (select == NULL || !dom_element_is(select, DOM_NS_HTML, DOM_TAG_SELECT) || dom_select_list_rows((struct dom_element *)select) == 0)
		return NULL;
	return select;
}

/* Writes where a list box draws its rows (its content box less the room of its scroll bar) in pixels of the layout; 0 when first is no list box's. */
static int
geometry_list_inner(
	const struct layout_tree *tree,
	const struct layout_box *first,
	struct dom_node *select,
	double edges[4])
{
	layout_unit left;
	layout_unit top;
	struct layout_list_bar bar;

	if (first == NULL || first->control != DOM_CONTROL_SELECT || dom_select_list_rows((struct dom_element *)select) == 0 ||
	    !page_box_content_origin(tree, first, select, &left, &top))
		return 0;
	layout_list_bar(first, 0, &bar);
	edges[0] = layout_to_px(left + bar.rows_x);
	edges[1] = layout_to_px(top);
	edges[2] = edges[0] + layout_to_px(first->width > bar.width ? first->width - bar.width : 0);
	edges[3] = edges[1] + layout_to_px(first->height);
	return 1;
}

/*
 * Reports the row a list box draws for an option or optgroup of it, in the CSS pixels of the document, from the select's first
 * box in a layout of that document: across the select's content box less the room of its scroll bar, an optgroup's with the
 * rows of its options below it, and the paddings the row is drawn with.  Returns 0 when the select has no box.
 */
static int
geometry_list_row(
	const struct layout_tree *tree,
	const struct layout_box *first,
	struct dom_node *select,
	struct dom_node *node,
	struct bind_box *box)
{
	const struct layout_list_row *entry;
	struct layout_rect rect;
	struct bind_box held;
	layout_unit left;
	layout_unit top;
	struct layout_list_bar bar;
	double zoom;

	/* The select's box, and the row its layout gave the node (a row display: none has none). */
	if (first == NULL || first->control != DOM_CONTROL_SELECT || !page_box_content_origin(tree, first, select, &left, &top))
		return 0;
	entry = layout_list_row_find(first->list_rows, node);
	if (entry == NULL)
		return 0;

	/* What it shares with the select: the zoom, the writing mode, the transforms and being fixed to the viewport. */
	if (!geometry_tree_box(tree, first, select, &held, 0))
		return 0;
	memset(box, 0, sizeof(*box));
	box->zoom = held.zoom;
	box->device_zoom = held.device_zoom;
	box->vertical = held.vertical;
	box->moved_x = held.moved_x;
	box->moved_y = held.moved_y;
	box->viewport_fixed = held.viewport_fixed;

	/* The row's rectangle, where the layout places it and where it is painted. */
	zoom = geometry_box_zoom(first);
	layout_list_bar(first, 0, &bar);
	rect.x = left + bar.rows_x + entry->x;
	rect.y = top + entry->y - layout_place_from_px((float)(((struct dom_element *)select)->scroll_y * first->style->zoom_eff));
	rect.width = first->width - bar.width - entry->x - entry->inset;
	if (rect.width < 0)
		rect.width = 0;
	rect.height = entry->height;
	box->x = layout_to_px(rect.x) / zoom;
	box->y = layout_to_px(rect.y) / zoom;
	box->width = layout_to_px(rect.width) / zoom;
	box->height = layout_to_px(rect.height) / zoom;
	box->offset.x = box->x;
	box->offset.y = box->y;
	box->offset.width = box->width;
	box->offset.height = box->height;
	geometry_scale_rect(first, &rect);
	box->drawn.x = layout_to_px(rect.x);
	box->drawn.y = layout_to_px(rect.y);
	box->drawn.width = layout_to_px(rect.width);
	box->drawn.height = layout_to_px(rect.height);
	geometry_rect_unscale(&box->drawn, zoom);

	/* A block without borders, with the paddings its style gave (its style tells its own). */
	box->block = 1;
	box->spacing_styled = 1;
	box->padding_top = layout_to_px(entry->padding[CSS_TOP]) / zoom;
	box->padding_right = layout_to_px(entry->padding[CSS_RIGHT]) / zoom;
	box->padding_bottom = layout_to_px(entry->padding[CSS_BOTTOM]) / zoom;
	box->padding_left = layout_to_px(entry->padding[CSS_LEFT]) / zoom;

	/* Succeeded: the row. */
	return 1;
}

/*
 * Finds where the content box of a node's first box starts in a layout, in layout units from its document's top left:
 * the box's own place for a block or a replaced box that stands as one, its piece of its line for a replaced box
 * among inline content.  Returns 0 when it has none.
 */
int
page_box_content_origin(
	const struct layout_tree *tree,
	const struct layout_box *box,
	const struct dom_node *node,
	layout_unit *x,
	layout_unit *y)
{
	struct layout_rect rect;

	*x = 0;
	*y = 0;
	if (box == NULL)
		return 0;
	if (geometry_own_place(box)) {
		rect.x = box->x;
		rect.y = box->y;
	} else if (!layout_node_bounds_from(tree, box, node, &rect)) {
		return 0;
	}
	*x = rect.x + box->border[CSS_LEFT] + box->padding[CSS_LEFT];
	*y = rect.y + box->border[CSS_TOP] + box->padding[CSS_TOP];
	return 1;
}

/*
 * Reports what scrollIntoView and focus() read of a box's scroll-margin and scroll-padding, in the layout's
 * pixels.  The root element's scroll-padding is of the viewport, which its document scrolls.
 */
static void
geometry_scroll_snap(
	const struct layout_tree *tree,
	const struct layout_box *first,
	const struct dom_node *node,
	struct bind_box *box)
{
	const struct css_style *style;
	double width;
	double height;
	int side;

	style = first->style;
	for (side = 0; side < 4; side++)
		box->scroll_margin[side] = (double)style->scroll_margin[side];
	box->scroll_smooth = style->scroll_behavior == CSS_SCROLL_BEHAVIOR_SMOOTH;

	/* The padding box, or for the root element the viewport and the way its document scrolls. */
	width = layout_to_px(first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT]);
	height = layout_to_px(first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM]);
	if (node->type == DOM_ELEMENT && node->parent != NULL && node->parent->type == DOM_DOCUMENT) {
		width = layout_to_px(tree->viewport_width);
		height = layout_to_px(tree->viewport_height);
		layout_scroll_flows(style, &box->scroll_flip_x, &box->scroll_flip_y);
	}
	layout_scroll_padding(style, width, height, box->scroll_padding);
}

/*
 * Reports what a block scrolls over, in pixels, and the ends its scrolling
 * starts at (layout_scroll_measure), for the box a script reads.
 */
static void
geometry_scroll_size(
	const struct layout_box *first,
	struct bind_box *box)
{
	const struct dom_element *element;
	struct layout_scroll_extent extent;
	layout_unit moved_x;
	layout_unit moved_y;

	/* The content is moved by the element's scroll. */
	moved_x = 0;
	moved_y = 0;
	if (first->node != NULL && first->node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)first->node;
		moved_x = layout_place_from_px((float)(element->scroll_x * geometry_box_zoom(first)));
		moved_y = layout_place_from_px((float)(element->scroll_y * geometry_box_zoom(first)));
	}

	/* What the block scrolls over. */
	layout_scroll_measure(first, moved_x, moved_y, &extent);
	box->scroll_width = layout_to_px(extent.width);
	box->scroll_height = layout_to_px(extent.height);
	box->scroll_flip_x = extent.flip_x;
	box->scroll_flip_y = extent.flip_y;
	box->scroll_vertical = first->style->writing_mode != CSS_WRITING_HORIZONTAL_TB;
}

/*
 * Reads a node's box, or with pseudo nonzero its ::before's or ::after's, in a
 * layout of its frame's document (the one kept while the document is as it was,
 * geometry_child_lend).
 */
static int
geometry_child_box(
	struct page *page,
	struct dom_node *node,
	int pseudo,
	struct bind_box *box,
	int scroll,
	struct geometry_svg_query *svg)
{
	struct bind_window *window;
	struct dom_document *document;
	struct css_engine *engine;
	struct geometry_child_lease lease;
	const struct layout_box *first;
	struct dom_node *select;
	struct vm_cell *roots[2];
	unsigned index;
	double zoom;
	int width;
	int height;
	int connected;
	int status;
	int found;
	int laid_out;

	/* Only a connected node of an actual binding-owned child can have child geometry. */
	document = node->document;
	window = document->view;
	if (window == NULL || document->context == NULL)
		return 0;
	connected = dom_is_connected(node);
	if (!connected)
		return 0;

	/* Owner Document and queried node survive parent layout callbacks that retire the child. */
	roots[0] = &document->node.cell;
	roots[1] = &node->cell;
	for (index = 0; index < 2U; index++) {
		status = vm_heap_add_root(page->heap, &roots[index]);
		if (status != 0) {
			/* Failed root publication releases only slots that were registered earlier. */
			while (index != 0) {
				index--;
				vm_heap_remove_root(page->heap, &roots[index]);
			}

			/* No partial root registration authorizes child layout. */
			return 0;
		}
	}

	/* Opens borrowed fonts only after the queried native graph is rooted. */
	found = 0;
	engine = NULL;
	laid_out = geometry_layout(page);
	if (!laid_out)
		goto release_roots;

	/* Rejects retirement after the actual viewport refresh callback. */
	status = bind_window_child_styles(window, &engine, &width, &height);
	if (status != 0)
		goto release_roots;

	/* A callback cannot publish layout for an adopted node or retired owner. */
	if (node->document != document || document->view != window)
		goto release_roots;
	if (engine == NULL)
		goto release_roots;

	/* Checked bounds precede signed fixed-unit viewport multiplication (the document is laid out in the pixels of its zoom, at the size its paint has). */
	zoom = (double)css_engine_base_zoom(engine);
	if (width >= 0 && height >= 0 && geometry_child_size(window, zoom, &width, &height)) {
		/*
		 * A frame's document is laid out, painted and hit at its own scroll (frame_tree, page_child_elements_at):
		 * the page's scroll is the top document's and does not place the frame's fixed and sticky boxes.
		 */
		status = geometry_child_lend(page, document, engine, width, height, zoom, &lease);
		if (status != 0)
			goto release_roots;

		/* The matrices of an SVG element are read from the same layout in place of its box. */
		if (svg != NULL) {
			found = geometry_svg_query(lease.tree, node, svg);
			geometry_child_return(page, &lease);
			goto release_roots;
		}

		/* Copies actual child bounds before giving the layout back. */
		first = geometry_lease_box(page, &lease, node);

		/* A pseudo-element is a box inside the element's; it has no row or absence of its own. */
		if (pseudo != 0) {
			first = geometry_pseudo_child(first, pseudo);
			if (first != NULL)
				found = geometry_tree_box(lease.tree, first, node, box, scroll);
			geometry_child_return(page, &lease);
			goto release_roots;
		}

		/* An option or optgroup of a list box stands for the row drawn for it, as in the page's own document. */
		select = first == NULL ? geometry_list_select(node) : NULL;
		if (select != NULL && geometry_list_row(lease.tree, geometry_lease_box(page, &lease, select), select, node, box)) {
			geometry_child_return(page, &lease);
			found = 1;
			goto release_roots;
		}

		/* An SVG element drawn as part of a picture is where the picture puts it. */
		if (first == NULL && geometry_svg_box(lease.tree, node, box)) {
			geometry_child_return(page, &lease);
			found = 1;
			goto release_roots;
		}

		/* Retains only a scalar absence proof after this child's layout is given back. */
		if (first == NULL)
			box->no_generated_box = 1;

		/* Copies available bounds without changing the ordinary found contract. */
		found = geometry_tree_box(lease.tree, first, node, box, scroll);
		geometry_child_return(page, &lease);
	}

release_roots:
	/* No queried DOM or child context remains rooted by this observation. */
	for (index = 0; index < 2U; index++)
		vm_heap_remove_root(page->heap, &roots[index]);

	/* No ordinary bounds were copied; a separate absence proof may still be present. */
	if (!found)
		return 0;

	/* Succeeded: actual child layout supplied a copied native box without retained storage. */
	return 1;
}

/*
 * Lays a frame's document out at its viewport's size and its scroll into a tree the caller releases, and gives that
 * size; returns 0 (no tree) when the window has no document, cascade or viewport.
 */
static int
geometry_child_tree(
	struct page *page,
	struct bind_window *window,
	struct geometry_child_lease *lease,
	int *width,
	int *height,
	double *zoom_out)
{
	struct dom_document *document;
	struct css_engine *engine;
	struct vm_cell *root;
	double zoom;
	int status;

	*width = 0;
	*height = 0;
	*zoom_out = 1.0;
	document = bind_window_child_document(window);
	if (document == NULL || !geometry_layout(page))
		return 0;
	status = bind_window_child_styles(window, &engine, width, height);
	if (status != 0 || engine == NULL || bind_window_child_document(window) != document)
		return 0;

	/* The document is laid out in the pixels of its zoom, and the size given is the viewport's in them (the size its paint has). */
	zoom = (double)css_engine_base_zoom(engine);
	*zoom_out = zoom > 0.0 ? zoom : 1.0;
	if (*width <= 0 || *height <= 0 || !geometry_child_size(window, zoom, width, height) || *width <= 0 || *height <= 0)
		return 0;

	/* The document stays alive while it is laid out. */
	root = &document->node.cell;
	if (vm_heap_add_root(page->heap, &root) != 0)
		return 0;
	status = geometry_child_lend(page, document, engine, *width, *height, zoom, lease);
	vm_heap_remove_root(page->heap, &root);
	if (status != 0)
		return 0;
	return 1;
}

/*
 * Lends a reader a layout of a frame's document at a size and its scroll, styled with its engine, which it gives back with
 * geometry_child_return (page_child_tree_make).  One made now has its scrolls held within what it scrolls over.  A layout
 * keeps no node alive: one taken out of the document or freed makes the document's generation another, and the kept layout
 * is not read again.  Reports 0 (lease->tree set) or the layout's error.
 */
static int
geometry_child_lend(
	struct page *page,
	struct dom_document *document,
	struct css_engine *engine,
	int width,
	int height,
	double zoom,
	struct geometry_child_lease *lease)
{
	struct page_child_tree *record;
	layout_unit scroll_x;
	layout_unit scroll_y;
	int built;
	int status;

	/* The layout of the document as it is now. */
	lease->tree = NULL;
	lease->record = NULL;
	scroll_x = layout_place_from_px((float)(document->scroll_x * zoom));
	scroll_y = layout_place_from_px((float)(document->scroll_y * zoom));
	status = page_child_tree_make(page, document, engine, width, height, scroll_x, scroll_y, NULL, 0, &record, &built);
	if (status != 0)
		return status;

	/* The reader keeps it from being made again in place. */
	record->readers++;

	/* The scrolls it now holds within what they scroll over are the document's and elements' now (it may be laid out again). */
	if (built) {
		status = geometry_child_settle(page, document, engine, width, height, zoom, record);
		if (status != 0) {
			record->readers--;
			page_child_tree_unref(record);
			return status;
		}

		/* What the document no longer needs keep for the layouts made before goes. */
		page_frames_settle(page, document);
	}
	lease->record = record;
	lease->tree = &record->tree;

	/* Succeeded: the reader has the tree. */
	return 0;
}

/*
 * Holds the scroll of a frame's document, and of its elements, within what a
 * new layout of it scrolls over, as the frame's painting does (frame_tree):
 * the document's move lays it out once more, and their scroll events wait for
 * the next rendering update.  The scroll, the generation and the engine's serial
 * the layout is kept under become what they are after that.  Returns 0 or the
 * layout's error (the record then has no tree).
 */
static int
geometry_child_settle(
	struct page *page,
	struct dom_document *document,
	struct css_engine *engine,
	int width,
	int height,
	double zoom,
	struct page_child_tree *record)
{
	double low_x;
	double high_x;
	double low_y;
	double high_y;
	double x;
	double y;
	size_t index;
	uint32_t before;
	layout_unit scroll_x;
	layout_unit scroll_y;
	layout_unit moved_by;
	int moved;
	int reuse;
	int snapped;
	int seen;
	int status;

	/* A frame of no size shows nothing to scroll over: its places wait for it to have one. */
	if (width == 0 || height == 0)
		return 0;

	/* The generation before the writes of this settle. */
	before = document->generation;

	/* The document's scroll held within the range of the layout. */
	page_scroll_limits(&record->tree, (double)width, (double)height, &low_x, &high_x, &low_y, &high_y);
	x = document->scroll_x;
	y = document->scroll_y;

	/* What moved the content above the viewport's anchor moves the scroll by as much (css-scroll-anchoring). */
	if (y > 0.0) {
		moved_by = layout_anchor_moved(document, &document->node, record->tree.root, 0);
		y += (double)layout_to_px(moved_by) / zoom;
	}

	/* The scroll kept within what the document scrolls over. */
	page_scroll_clamp(&x, low_x / zoom, high_x / zoom);
	page_scroll_clamp(&y, low_y / zoom, high_y / zoom);
	moved = x != document->scroll_x || y != document->scroll_y;

	/* A document that moved is laid out again at its new place, taking what it can from the tree just made. */
	if (moved) {

		/* The containers this tree held elsewhere are written back before the tree goes: its notes are already the new ones. */
		page_scroll_settle(page, &record->tree);
		document->scroll_x = x;
		document->scroll_y = y;
		scroll_x = layout_place_from_px((float)(x * zoom));
		scroll_y = layout_place_from_px((float)(y * zoom));
		reuse = record->restyled && record->laid.serial == css_engine_serial(engine) && document->change_full_layout == 0U &&
		    !css_engine_container_unkept(engine);
		page->frame_why = PAGE_FRAME_WHY_SCROLL;
		status = geometry_child_build(page, record, engine, record->styles, document, width, height, scroll_x, scroll_y, NULL, reuse, record->restyled,
		    &record->laid.serial);
		if (status != 0)
			return status;
		record->laid.scroll_x = scroll_x;
		record->laid.scroll_y = scroll_y;
		dom_note_change(&document->node, DOM_CHANGE_SCROLL, NULL, NULL);
		(void)bind_note_scroll_kept(&document->node);
	}

	/* The elements the layout held, noted as changed too: this layout is not always followed by a painting. */
	page_scroll_settle(page, &record->tree);
	for (index = 0; index < record->tree.scroll_clamp_count; index++)
		dom_note_change(&record->tree.scroll_clamps[index].element->node, DOM_CHANGE_SCROLL, NULL, NULL);

	/* A scroller that rests on a snap position stays with it; one that moved for it has the document laid out once more. */
	snapped = 0;
	seen = css_snap_seen();
	if (seen)
		snapped = page_snap_settle(page, document, &record->tree, (double)width, (double)height, zoom);
	if (snapped) {
		scroll_x = layout_place_from_px((float)(document->scroll_x * zoom));
		scroll_y = layout_place_from_px((float)(document->scroll_y * zoom));
		page->frame_why = PAGE_FRAME_WHY_SCROLL;
		status = geometry_child_build(page, record, engine, record->styles, document, width, height, scroll_x, scroll_y, NULL, 0, record->restyled,
		    &record->laid.serial);
		if (status != 0)
			return status;
		record->laid.scroll_x = scroll_x;
		record->laid.scroll_y = scroll_y;
		page_scroll_settle(page, &record->tree);
	}

	/* What the viewport now holds in place is noted for the next layout. */
	layout_anchor_frame_note(document, &record->tree, zoom);

	/* A box an anchor placed before a scroll was held is laid out again next time: this tree is not kept as current. */
	if (record->tree.anchor_followed && record->tree.scroll_clamp_count != 0)
		return 0;

	/* What was written back is part of what this layout was made from, unless something else changed the document while it was laid out. */
	if ((moved || snapped || record->tree.scroll_clamp_count != 0) && before == record->laid.generation)
		record->laid.generation = document->generation;

	/* Succeeded: the scrolls are held. */
	return 0;
}

/*
 * Gives a reference to a layout of a frame's document at a size and scroll (page_child_tree_unref lets it go): the
 * table's one of the document when it was made of all the same; otherwise, with the cache on, the styles are made current
 * and the table's one stands when nothing that reaches a box changed; else one is made now, in the table's record when no
 * reader holds it and the frame's painting is not held, taking the boxes of the unchanged blocks from the tree it
 * replaces, and else in a new record that takes its place.  One made with a view transition, or apart (for a transition
 * to be measured), or of a document of another heap, stays out of the table.  *built says it was made now.  A tree made
 * holds the cascade of its engine as long as it is kept.  Reports 0, EAGAIN when the engine is not the one of the
 * document's window now, or the layout's error.
 */
int
page_child_tree_make(
	struct page *page,
	struct dom_document *document,
	struct css_engine *engine,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	int apart,
	struct page_child_tree **made,
	int *built)
{
	struct bind_style_context *styles;
	int status;

	/* A layout holds its engine, from before it is made. */
	*made = NULL;
	*built = 0;
	styles = bind_window_child_styles_hold(document->view, engine);
	if (styles == NULL)
		return EAGAIN;

	/* The layout, taken from the table or made. */
	status = geometry_child_make(page, document, engine, styles, width, height, scroll_x, scroll_y, transition, apart, made, built);
	bind_window_child_styles_discard(styles);
	if (status != 0)
		return status;

	/* The styles the engine's changed from are of no use once a layout shows the new ones, and what changed is told next frame. */
	if (document->view != NULL) {
		bind_window_child_styles_settle(document->view, engine);
		bind_window_motions_wake(document->view);
	}

	/* Succeeded: the caller has the reference. */
	return 0;
}

/* Gives page_child_tree_make its record, with the cascade of the engine held (styles). */
static int
geometry_child_make(
	struct page *page,
	struct dom_document *document,
	struct css_engine *engine,
	struct bind_style_context *styles,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	int apart,
	struct page_child_tree **made,
	int *built)
{
	struct page_child_tree *record;
	struct frame_laid laid;
	const struct bind_window *window;
	uint64_t stamp;
	int readable;
	int shared;
	int cached;
	uint32_t fonts;
	int restyled;
	int reuse;
	int hold;
	int same;
	int status;

	/*
	 * The faces its sheets declare are known to the text before it is laid out, so that its text asks for them in this layout.
	 * A painting, or a layout of the page, holds glyphs of the text: the page's next layout makes them known then.
	 */
	if (!page->laying_out && page->painting == 0 && !page->gate_verifying) {
		fonts = page->fonts_generation;
		status = page_fonts_add_frame(page, document, engine);
		if (status != 0)
			return status;
		if (page->fonts_generation != fonts)
			(void)page_fonts_open(page);
	}

	/* What the layout is made from, taken before it is made (what changes while it is made makes the next one again). */
	geometry_child_laid(page, document, engine, width, height, scroll_x, scroll_y, &laid);

	/* The table's one, made from all the same. */
	shared = !apart && transition == NULL && document->heap == page->heap;
	record = NULL;
	if (shared)
		record = page_child_tree_find(page, document);
	same = record != NULL && record->on && geometry_child_same(&record->laid, &laid);
	if (same) {
		record->refs++;
		record->used = ++page->child_tree_clock;
		*made = record;
		return 0;
	}

	/*
	 * With the cache on, the styles of the document are made current first: the elements whose styles come out different
	 * are marked then (and the ones a script asked for in between were), so the marks tell all that changed since the
	 * table's tree was made.  An inline svg that names an element by id is marked when that may have changed.
	 */
	cached = shared && page_cache_mode() != PAGE_CACHE_OFF;
	restyled = 0;
	if (cached) {
		restyled = page_lend_child_restyle(page, engine, document);

		/* What the end of a lent work starts may have replaced or removed the table's record: it is found again. */
		record = page_child_tree_find(page, document);

		/* An inline svg that names an element by id, and the boxes of masks, are marked when what they draw may have changed. */
		if (restyled && record != NULL && record->on)
			page_svg_references_mark(page, document, &record->svg_reference_seen, &record->tree);
	}

	/* The table's tree stands when nothing that reaches a box changed. */
	if (restyled && record != NULL && record->on && geometry_child_current(record, engine, document, &laid)) {
		geometry_child_stand(page, record, engine, document, &laid);
		*made = record;
		return 0;
	}

	/* Why a new one is made, for the lines of BROWSER_WATCH (a caller may have said). */
	if (page->frame_why == 0U)
		page_frame_why(page, document, laid.serial, width, height, scroll_x, scroll_y);

	/* The boxes of the table's tree may be taken when the marks tell all that changed and it was made for the same engine and resources. */
	window = document->view;
	hold = window != NULL && window->frame_hold;
	reuse = restyled && record != NULL && record->on && record->readers == 0 && !hold && document->change_full_layout == 0U &&
	    !css_engine_container_unkept(engine) && geometry_child_keeps(&record->laid, &laid);

	/* The table's record made again in place, or a new one (a held painting's tree and one being read stay as they are). */
	if (record != NULL && record->readers == 0 && !hold) {
		record->refs++;
	} else {
		record = calloc(1, sizeof(*record));
		if (record == NULL)
			return ENOMEM;
		record->refs = 1U;
		record->document = document;
		record->svg_reference_seen = document->svg_reference_generation;
		if (shared)
			(void)geometry_child_enter(page, record);
	}

	/* The animations made while it is computed are of this layout. */
	if (window != NULL && window->motions_state != NULL) {
		css_motions_layout_begin(window->motions_state->motions);
		window->motions_state->doc_generation = document->generation - document->quiet_generation;
	}

	/* Its nodes are all alive from now on when the document keeps what is taken out of it. */
	readable = record->readable;
	stamp = record->stamp;
	record->readable = document->keep_removed != 0;
	record->stamp = record->readable ? dom_detach_serial() : 0U;

	/* The layout (a reader of the record while it is made: nothing makes it again in place meanwhile). */
	record->readers++;
	status = geometry_child_build(page, record, engine, styles, document, width, height, scroll_x, scroll_y, transition, reuse, cached, &laid.serial);
	record->readers--;
	if (status != 0) {
		/* A tree that stayed is as it was. */
		record->readable = readable;
		record->stamp = stamp;
		page_child_tree_unref(record);
		return status;
	}
	record->restyled = restyled;
	record->laid = laid;
	record->laid_frame_sheets = page->frame_sheets_generation;
	record->laid_page_serial = page->layout_serial;
	record->has_containers = geometry_child_has_containers(engine);
	if (window != NULL && window->motions_state != NULL)
		window->motions_state->control_clean = 0;
	record->used = ++page->child_tree_clock;
	if (shared)
		geometry_child_trim(page);

	/* The table keeps this tree, which has all the document's marks in it: they go. */
	if (cached && page_child_tree_find(page, document) == record)
		dom_changes_clear_layout(document);
	*made = record;
	*built = 1;

	/* Succeeded: the caller has the reference. */
	return 0;
}

/* Finds the record the page's table keeps of a frame's document (NULL: none). */
struct page_child_tree *
page_child_tree_find(
	const struct page *page,
	const struct dom_document *document)
{
	struct page_child_tree *record;
	size_t index;

	for (index = 0; index < page->child_trees.count; index++) {
		record = *(struct page_child_tree **)wb_vector_at(&page->child_trees, index);
		if (record->document == document)
			return record;
	}
	return NULL;
}

/* Lets go of a reference to a layout of a frame's document (NULL: none); the last frees it. */
void
page_child_tree_unref(
	struct page_child_tree *record)
{
	if (record == NULL)
		return;
	record->refs--;
	if (record->refs != 0U)
		return;
	geometry_child_clear(record);
	free(record);
}

/* Reads what a layout of a frame's document would be made of now, at a size and a scroll in the pixels of its zoom. */
static void
geometry_child_laid(
	const struct page *page,
	const struct dom_document *document,
	const struct css_engine *engine,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	struct frame_laid *laid)
{
	laid->generation = document->generation;

	/* The engine and its settings. */
	laid->serial = css_engine_serial(engine);
	laid->width = width;
	laid->height = height;
	laid->scroll_x = scroll_x;
	laid->scroll_y = scroll_y;
	laid->images = document->images_generation;
	laid->images_whole = page->images_whole_generation;
	laid->fonts = page->fonts_generation;
	laid->fonts_hidden = page->fonts_hidden_generation;
	laid->visits = page->visits_generation;
}

/* Tells whether two layouts of a frame's document were made of all the same. */
static int
geometry_child_same(
	const struct frame_laid *left,
	const struct frame_laid *right)
{
	int keeps;

	keeps = geometry_child_keeps(left, right);
	return keeps && left->generation == right->generation && left->width == right->width && left->height == right->height &&
	    left->scroll_x == right->scroll_x && left->scroll_y == right->scroll_y && left->images == right->images;
}

/*
 * Tells whether two layouts of a frame's document were made with the same engine and settings, pictures of the same
 * sizes, fonts and visited links: the boxes of the one may then be taken for the other (the marks tell what else changed).
 */
static int
geometry_child_keeps(
	const struct frame_laid *left,
	const struct frame_laid *right)
{
	return left->serial == right->serial && left->images_whole == right->images_whole && left->fonts == right->fonts &&
	    left->fonts_hidden == right->fonts_hidden && left->visits == right->visits;
}

/*
 * Tells whether the tree of a record is the one a layout made now would make, the styles of the document current: nothing
 * it keeps changed, the size and the scroll are its own, no change of the document reaches a box or what is painted of one
 * (its marks are all clear), and no style asked for the size of a query container that was not known.
 */
static int
geometry_child_current(
	const struct page_child_tree *record,
	const struct css_engine *engine,
	const struct dom_document *document,
	const struct frame_laid *laid)
{
	const struct frame_laid *kept;
	int keeps;

	kept = &record->laid;
	keeps = geometry_child_keeps(kept, laid);
	if (!keeps || kept->width != laid->width || kept->height != laid->height || kept->scroll_x != laid->scroll_x || kept->scroll_y != laid->scroll_y)
		return 0;
	if (document->change_full_layout != 0U ||
	    (document->node.change & (DOM_CHANGED_LAYOUT | DOM_CHANGED_LAYOUT_BELOW | DOM_CHANGED_PAINT | DOM_CHANGED_PAINT_BELOW)) != 0U)
		return 0;
	if (css_engine_container_missed(engine))
		return 0;

	/* The tree stands. */
	return 1;
}

/*
 * Gives a reference to a record whose tree stands for the document as it is now (what a layout made now would keep it
 * under), and tells what waits for a layout of the document.
 */
static void
geometry_child_stand(
	struct page *page,
	struct page_child_tree *record,
	struct css_engine *engine,
	struct dom_document *document,
	const struct frame_laid *laid)
{
	struct bind_window *window;

	/* Clears layout marks and records the standing tree's metadata. */
	dom_changes_clear_layout(document);
	record->laid = *laid;
	record->laid_frame_sheets = page->frame_sheets_generation;
	record->laid_page_serial = page->layout_serial;
	record->has_containers = geometry_child_has_containers(engine);
	window = document->view;
	if (window != NULL && window->motions_state != NULL)
		window->motions_state->control_clean = 0;
	record->refs++;
	record->used = ++page->child_tree_clock;
	page->cache.frame_gated++;
	page->frame_why = 0U;

	/* Its nodes are all alive now: none that has a box left the document. */
	if (document->keep_removed != 0) {
		record->readable = 1;
		record->stamp = dom_detach_serial();
	}

	/* Its document.fonts.ready may be resolved at the page's next turn, as after a layout. */
	if (!document->fonts_settled) {
		document->fonts_laid_out = 1;
		page->frame_fonts_due = 1;
	}

	/* Verifying: the tree is compared with a whole one, painted as it is (the focus is set for each painting). */
	if (page_cache_mode() == PAGE_CACHE_VERIFY) {
		record->tree.focused = NULL;
		record->tree.range_pressed = NULL;
		record->tree.mark_count = 0;
		record->tree.composition_marked = 0;
		record->tree.caret_block_control = NULL;
		record->tree.caret_block_end = 0;
		page_child_verify(page, document, engine, &record->tree, laid->width, laid->height, laid->scroll_x, laid->scroll_y);
	}

	/* What the document no longer needs keep for the layouts made before goes. */
	page_frames_settle(page, document);
}

/*
 * Lays a frame's document out into a record's tree, which then asks what a painting asks (the same tree is painted and
 * hit).  With reuse the new tree takes what it can from the one the record has.  The tree takes a hold of its own of
 * styles, the cascade of engine; a tree goes before its cascade's hold does.  Reports 0 or the layout's error: the
 * record then keeps the tree it had when none of its boxes were taken, and else has none.
 */
static int
geometry_child_build(
	struct page *page,
	struct page_child_tree *record,
	struct css_engine *engine,
	struct bind_style_context *styles,
	struct dom_document *document,
	int width,
	int height,
	layout_unit scroll_x,
	layout_unit scroll_y,
	const struct layout_transition *transition,
	int reuse,
	int cached,
	uint64_t *serial)
{
	struct layout_tree previous;
	struct bind_style_context *previous_styles;
	int took;
	int status;

	/* The new tree's hold of its cascade is taken first: it may be the one the record holds now. */
	bind_window_child_styles_keep(styles);

	/* The tree the record has is moved aside to be taken from, with its cascade, or goes. */
	memset(&previous, 0, sizeof(previous));
	previous_styles = NULL;
	if (reuse && record->on) {
		previous = record->tree;
		previous_styles = record->styles;
		memset(&record->tree, 0, sizeof(record->tree));
		record->on = 0;
		record->styles = NULL;
	} else {
		reuse = 0;
	}
	geometry_child_clear(record);

	took = 0;
	status = page_lend_layout(page, &record->tree, engine, document, width, height, scroll_x, scroll_y, transition, reuse ? &previous : NULL, cached, serial,
	    &took);
	if (status != 0) {
		layout_release(&record->tree);
		memset(&record->tree, 0, sizeof(record->tree));

		/* The one before stays when the new one took none of its boxes. */
		if (reuse && !took) {
			record->tree = previous;
			record->styles = previous_styles;
			record->on = 1;
		} else if (reuse) {
			layout_release(&previous);
			bind_window_child_styles_discard(previous_styles);
		}

		/* The new tree's hold goes, its tree gone already. */
		bind_window_child_styles_discard(styles);
		return status;
	}
	if (reuse) {
		/* The boxes taken are of the cascade the new tree holds. */
		assert(previous_styles == styles);
		page->cache.frame_grafts += record->tree.reuse_grafts;
		layout_release(&previous);
		bind_window_child_styles_discard(previous_styles);
	}
	record->styles = styles;
	record->on = 1;
	record->tree.image_variant = page_image_variant;
	record->tree.image_pending = page_image_url_pending;
	record->tree.frame_paint = page_frame_paint;
	record->tree.frame_remote = page_frame_remote;
	record->tree.clip_lookup = page_svg_clip_shape;
	record->tree.clip_cover = page_svg_clip_cover;
	record->tree.clip_outline = page_svg_clip_outline;
	record->tree.filter_lookup = page_svg_filter_lookup;
	record->tree.overlay_lookup = page_media_overlay;
	record->tree.caption_lookup = page_media_captions;

	/* Succeeded: the tree is made. */
	return 0;
}

/* Puts a record in the page's table, in place of the one it kept of the same document.  Returns 0 or ENOMEM. */
static int
geometry_child_enter(
	struct page *page,
	struct page_child_tree *record)
{
	struct page_child_tree **slot;
	size_t index;

	for (index = 0; index < page->child_trees.count; index++) {
		slot = wb_vector_at(&page->child_trees, index);
		if ((*slot)->document == record->document) {
			page_child_tree_unref(*slot);
			*slot = record;
			record->refs++;
			return 0;
		}
	}
	if (wb_vector_push(&page->child_trees, &record) != 0)
		return ENOMEM;
	record->refs++;

	/* Succeeded: the table has it. */
	return 0;
}

/* Lets the table's records that nothing else holds go, but the PAGE_CHILD_TREES lent last. */
static void
geometry_child_trim(
	struct page *page)
{
	struct page_child_tree *record;
	uint64_t used;
	size_t oldest;
	size_t count;
	size_t index;

	for (;;) {
		count = 0;
		oldest = 0;
		used = UINT64_MAX;
		for (index = 0; index < page->child_trees.count; index++) {
			record = *(struct page_child_tree **)wb_vector_at(&page->child_trees, index);
			if (record->refs != 1U || record->readers != 0)
				continue;
			count++;
			if (record->used < used) {
				used = record->used;
				oldest = index;
			}
		}
		if (count <= PAGE_CHILD_TREES)
			return;
		geometry_child_remove(page, oldest);
	}
}

/* Takes a record out of the page's table (the last takes its place). */
static void
geometry_child_remove(
	struct page *page,
	size_t index)
{
	struct page_child_tree **slot;
	struct page_child_tree *record;

	slot = wb_vector_at(&page->child_trees, index);
	record = *slot;
	*slot = *(struct page_child_tree **)wb_vector_at(&page->child_trees, page->child_trees.count - 1U);
	wb_vector_pop(&page->child_trees);
	page_child_tree_unref(record);
}

/* Lets the table's layouts of documents no frame shows go (those no reader holds), and the ones over its bound. */
void
page_child_tree_settle(
	struct page *page)
{
	struct page_child_tree *record;
	struct dom_document *document;
	size_t index;

	for (index = page->child_trees.count; index > 0; index--) {
		record = *(struct page_child_tree **)wb_vector_at(&page->child_trees, index - 1U);
		document = record->document;
		if (record->readers != 0)
			continue;
		if (record->on && document != NULL && document->view != NULL && bind_window_child_document(document->view) == document)
			continue;
		geometry_child_remove(page, index - 1U);

		/* What the document kept for the layout goes, when no painted frame needs it. */
		page_frames_settle(page, document);
	}
	geometry_child_trim(page);
}

/*
 * The oldest select serial a layout in the page's table was prepared under
 * (UINT64_MAX: none holds a tree).  One older than need that nothing else
 * holds is let go: it is made again when it is asked for.
 */
uint64_t
page_child_tree_fonts_oldest(
	struct page *page,
	uint64_t need)
{
	struct page_child_tree *record;
	struct dom_document *document;
	uint64_t oldest;
	size_t index;

	oldest = UINT64_MAX;
	for (index = page->child_trees.count; index > 0; index--) {
		record = *(struct page_child_tree **)wb_vector_at(&page->child_trees, index - 1U);
		if (!record->on)
			continue;

		/* A stale one of the table alone goes. */
		if (record->tree.font_prepared < need && record->refs == 1U && record->readers == 0) {
			document = record->document;
			geometry_child_remove(page, index - 1U);
			page_frames_settle(page, document);
			continue;
		}
		if (record->tree.font_prepared < oldest)
			oldest = record->tree.font_prepared;
	}

	/* Succeeded: the oldest of those kept. */
	return oldest;
}

/* Lets go of the page's table of layouts of frames' documents (no reader holds them). */
void
page_child_tree_release(
	struct page *page)
{
	size_t index;

	for (index = 0; index < page->child_trees.count; index++)
		page_child_tree_unref(*(struct page_child_tree **)wb_vector_at(&page->child_trees, index));
	wb_vector_release(&page->child_trees);
}

/*
 * Marks the pictures the layouts in the page's table point at, for page_images_sweep: a painting may take one of them as
 * it is (page_child_tree_make) after layouts of the page that looked up none of its pictures.
 */
void
page_child_tree_mark_images(
	struct page *page,
	struct page_image_marks *marks)
{
	struct page_child_tree *record;
	size_t index;

	for (index = 0; index < page->child_trees.count; index++) {
		record = *(struct page_child_tree **)wb_vector_at(&page->child_trees, index);
		if (record->on)
			page_image_marks_tree(marks, &record->tree);
	}
}

/* Lets go of a record's tree, of the index of its boxes, and then of the cascade it was made with. */
static void
geometry_child_clear(
	struct page_child_tree *record)
{
	if (record->on)
		layout_release(&record->tree);
	memset(&record->tree, 0, sizeof(record->tree));
	record->on = 0;
	free(record->index);
	record->index = NULL;
	record->index_capacity = 0;

	/* The cascade the tree held goes after it. */
	bind_window_child_styles_discard(record->styles);
	record->styles = NULL;
}

/* Gives back a layout geometry_child_lend lent. */
static void
geometry_child_return(
	struct page *page,
	struct geometry_child_lease *lease)
{
	UNUSED_PARAMETER(page);
	if (lease->record != NULL) {
		lease->record->readers--;
		page_child_tree_unref(lease->record);
	}
	lease->tree = NULL;
	lease->record = NULL;
}

/*
 * Gives the up to date layout a document's carets and text are measured in, how its boxes are found and its zoom: the
 * page's own, or a frame's, lent until geometry_child_return (to be called for either).  NULL (nothing lent) without one.
 */
static const struct layout_tree *
geometry_text_tree(
	struct page *page,
	struct dom_document *document,
	struct geometry_child_lease *lease,
	struct layout_finder *find,
	double *zoom)
{
	int width;
	int height;

	/* A frame's document, while it is the one its window shows. */
	memset(lease, 0, sizeof(*lease));
	if (document != page->document) {
		find->lookup = geometry_lease_lookup;
		find->context = lease;
		if (document->view == NULL || bind_window_child_document(document->view) != document ||
		    !geometry_child_tree(page, document->view, lease, &width, &height, zoom))
			return NULL;
		return lease->tree;
	}

	/* The page's own. */
	find->lookup = geometry_box_lookup;
	find->context = page;
	*zoom = geometry_page_zoom(page);
	return geometry_layout(page) ? &page->layout : NULL;
}

/* Finds a node's first box in the lent layout that is the context (a layout_box_lookup). */
static const struct layout_box *
geometry_lease_lookup(
	void *context,
	const struct dom_node *node)
{
	return geometry_lease_box(NULL, context, node);
}

/*
 * Finds a node's first box (in tree order) in a layout geometry_child_lend lent, through the index of its boxes, made when
 * it is first asked; without memory for the index, by searching it.
 */
static const struct layout_box *
geometry_lease_box(
	struct page *page,
	const struct geometry_child_lease *lease,
	const struct dom_node *node)
{
	struct page_child_tree *record;
	struct geometry_index_fill fill;
	size_t slot;

	UNUSED_PARAMETER(page);
	record = lease->record;
	if (record->index == NULL && geometry_index_make(&record->tree, &record->index, &record->index_capacity, &fill) != 0)
		return layout_box_of(&record->tree, node);
	slot = geometry_slot_of(record->index, record->index_capacity, node);
	return record->index[slot].box;
}

/*
 * Gives the size a frame's document is laid out at in the pixels of its zoom: the real size of its viewport (its frame's box
 * divided by the zoom) times the zoom, in whole pixels down, as its paint lays it out at the box's size.  Returns 0 when the
 * size does not fit the layout's units.
 */
static int
geometry_child_size(
	const struct bind_window *window,
	double zoom,
	int *width,
	int *height)
{
	double exact_width;
	double exact_height;

	bind_window_viewport_exact(window, &exact_width, &exact_height);
	exact_width *= zoom;
	exact_height *= zoom;
	if (!(exact_width >= 0.0) || !(exact_height >= 0.0) || exact_width > (double)(INT_MAX / LAYOUT_UNIT) ||
	    exact_height > (double)(INT_MAX / LAYOUT_UNIT))
		return 0;
	*width = (int)floor(exact_width + GEOMETRY_PIXEL_SLACK);
	*height = (int)floor(exact_height + GEOMETRY_PIXEL_SLACK);
	return 1;
}

/*
 * Lays the primary Page out with its real fonts before synchronous geometry queries, when its own document changed:
 * a change of a frame's document alone leaves the boxes of the page as they are (the next rendering lays it out).
 */
static int
geometry_layout(
	struct page *page)
{
	return geometry_layout_as(page, 0);
}

/* The same, also when only the document of a frame changed (the rendering, and what is done for it). */
static int
geometry_layout_whole(
	struct page *page)
{
	return geometry_layout_as(page, 1);
}

/* Lays the page out when it changed (with frames_too, when the document of one of its frames did). */
static int
geometry_layout_as(
	struct page *page,
	int frames_too)
{
	int changed;
	int animation_off;
	int error;

	/* A gated layout being verified, display lists being built, or a layout under way: the tree that stands answers (a layout started now would free or move the boxes being read). */
	if (page->gate_verifying || page->painting != 0 || page->laying_out)
		return page->laid_out;

	/* A page laid out as it is now. */
	changed = frames_too ? page_needs_layout(page) : page_needs_layout_boxes(page);
	if (!changed)
		return 1;

	/* A page whose view has given it no fonts or no size yet cannot be laid out. */
	if (page->font_paths == NULL)
		return 0;
	if (page->viewport_width <= 0 || page->viewport_height <= 0)
		return 0;

	/* The fonts, opened once. */
	error = page_open_fonts(page, page->font_paths);
	if (error != 0)
		return 0;

	/* The layout, which a script forced: the position options that last fit stay as the last rendering left them. One that fails leaves the page without boxes. */
	layout_try_remember(page->rendering);

	/* The page is laid out as it is shown, with its animations, also for a script that reads a style without them. */
	animation_off = css_animation_is_off();
	css_animation_off(0);
	error = page_layout(page, page->viewport_width, page->viewport_height);
	css_animation_off(animation_off);
	layout_try_remember(1);
	if (error != 0)
		return 0;

	/* A page scrolled past what it now scrolls over comes back into it, for what a script reads next. */
	geometry_scroll_keep(page);

	/* Succeeded: the page is laid out. */
	return 1;
}

/* A node's first box in the page's own layout, which the caller has made current (NULL when it has none). */
const struct layout_box *
page_layout_box(
	struct page *page,
	const struct dom_node *node)
{
	const struct layout_box *box;

	box = geometry_first_box(page, node);
	return box;
}

/*
 * Finds a node's first box (in tree order) in the page's layout through
 * the index, made again after each layout; NULL when the node has none.
 * Without memory for the index the layout is searched.
 */
static const struct layout_box *
geometry_first_box(
	struct page *page,
	const struct dom_node *node)
{
	const struct layout_box *box;
	size_t slot;
	int error;

	/* The index of this layout. */
	error = geometry_index(page);
	if (error != 0) {
		/* Index allocation failure retains the ordinary tree-search fallback. */
		box = layout_box_of(&page->layout, node);
		if (box == NULL)
			return NULL;

		/* Succeeded: the layout supplies the box without a cached index. */
		return box;
	}

	/* Reads the node's indexed first box, or its empty slot. */
	slot = geometry_slot_of(page->box_index, page->box_index_capacity, node);
	box = page->box_index[slot].box;
	if (box == NULL)
		return NULL;

	/* An index brought up to date may keep the entry of a box that is gone. */
	if (page->box_index_updated && !geometry_box_stands(&page->layout, box))
		return NULL;

	/* Succeeded: the index supplies the node's first box. */
	return box;
}

/* Finds a node's first box for the layout's caret and text rectangles (a layout_box_lookup of the page). */
static const struct layout_box *
geometry_box_lookup(
	void *context,
	const struct dom_node *node)
{
	return geometry_first_box(context, node);
}

/* Finds a node's box in the layout that has the content of the skipped boxes made, of the page that is the context. */
static const struct layout_box *
geometry_unskipped_lookup(
	void *context,
	const struct dom_node *node)
{
	return geometry_unskipped_box(context, node);
}

/*
 * Finds a node's first box (in tree order) in the page's layout that has the content of the skipped boxes made, which the
 * page has, through the index of its boxes, made when it is first asked; without memory for the index the layout is searched.
 */
static const struct layout_box *
geometry_unskipped_box(
	struct page *page,
	const struct dom_node *node)
{
	struct geometry_index_fill fill;
	size_t slot;

	if (page->unskipped_index == NULL &&
	    geometry_index_make(&page->unskipped_tree, &page->unskipped_index, &page->unskipped_index_capacity, &fill) != 0)
		return layout_box_of(&page->unskipped_tree, node);
	slot = geometry_slot_of(page->unskipped_index, page->unskipped_index_capacity, node);
	return page->unskipped_index[slot].box;
}

/* Lets go of the page's layout that has the content of the skipped boxes made, and of the index of its boxes. */
void
page_unskipped_release(
	struct page *page)
{
	if (page->unskipped_on)
		layout_release(&page->unskipped_tree);
	page->unskipped_on = 0;
	page->unskipped_failed = 0;
	page->unskipped_holder = NULL;
	free(page->unskipped_index);
	page->unskipped_index = NULL;
	page->unskipped_index_capacity = 0;

	/* The engine the tree was made with goes after it. */
	css_engine_destroy(page->unskipped_css);
	page->unskipped_css = NULL;
}

/* Queues contentvisibilityautostatechange for each element with content-visibility auto whose content is shown or skipped otherwise than its last event told. */
static void
geometry_auto_tell(
	struct page *page)
{
	const struct layout_auto *listed;
	struct dom_element *element;
	int status;

	/* Only a page with a script hears of it, and only its laid out elements are judged. */
	if (page->window == NULL || !page->laid_out)
		return;

	/* Queues a task for each (one for which there is no memory is told of in a later update). */
	for (listed = page->layout.auto_first; listed != NULL; listed = listed->next) {
		/* One not judged yet, or shown or skipped as its last event told, has nothing to hear. */
		element = (struct dom_element *)listed->box->node;
		if (element->auto_state == DOM_AUTO_NEW || element->auto_state == element->auto_told)
			continue;

		status = bind_visibility_changed(page->window, element);
		if (status != 0)
			return;
	}
}

/* Marks an element with content-visibility auto whose content is to be shown or skipped otherwise than the layout has it. */
static void
geometry_auto_set(
	struct page *page,
	struct dom_element *element,
	unsigned state)
{
	int shown;

	/* From not judged to skipped changes nothing of the layout (the content of both is skipped). */
	shown = element->auto_state == DOM_AUTO_SHOWN;
	element->auto_state = (uint8_t)state;
	if (shown == (state == DOM_AUTO_SHOWN))
		return;

	/* Has its box made again. */
	dom_note_change(&element->node, DOM_CHANGE_RESOURCE, NULL, NULL);

	/* Has the styles below it, which went stale while it was skipped, computed again. */
	if (state == DOM_AUTO_SHOWN)
		dom_changes_mark_restyle_tree(&element->node);

	/* Tells that the page's layout is not the current one. */
	page->auto_generation++;
}

/* Tells whether an element is, or has in it (in the flat tree), the focused element, or has some of the selection in it. */
static int
geometry_auto_held(
	struct page *page,
	const struct dom_element *element)
{
	const struct dom_node *walk;

	/* Starts at the focused element, if there is one. */
	walk = NULL;
	if (page->focused != NULL)
		walk = &page->focused->node;

	/* Walks up from it looking for the element. */
	while (walk != NULL) {
		if (walk == &element->node)
			return 1;
		walk = dom_flat_parent(walk);
	}

	/* Nor is the selection in a document with none. */
	if (page->window == NULL || page->window->selection_range == NULL)
		return 0;

	/* Tells whether the selection covers any of it. */
	return bind_range_meets(page->window->selection_range, (struct dom_node *)&element->node);
}

/* Tells whether a node is an element of the top layer, or has one in it (in the flat tree, to a depth past which there are no boxes). */
static int
geometry_auto_top(
	struct dom_node *node,
	int depth)
{
	struct dom_element *element;
	struct dom_node *child;
	int found;

	/* Only an element is in the top layer or has anything in it. */
	if (node->type != DOM_ELEMENT || depth > LAYOUT_DEPTH_MAX)
		return 0;
	element = (struct dom_element *)node;
	if (element->popover_open != 0)
		return 1;

	/* The nodes a slot was given stand in the slot. */
	found = 0;
	child = NULL;
	if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_SLOT))
		child = dom_slot_next_assigned(element, NULL);
	if (child != NULL) {
		for (; child != NULL && !found; child = dom_slot_next_assigned(element, child))
			found = geometry_auto_top(child, depth + 1);
		return found;
	}

	/* Otherwise its shadow tree's nodes, or its children. */
	child = element->shadow_root != NULL ? element->shadow_root->first_child : node->first_child;
	for (; child != NULL && !found; child = child->next)
		found = geometry_auto_top(child, depth + 1);
	return found;
}

/*
 * Tells whether a node has no box because it is in skipped content: its nearest ancestor with a box has content-visibility
 * hidden, or is a details element whose content (the box of its ::details-content, which has no node) is; *holder is
 * that box (the ancestor's, or its ::details-content's).  A node with no box otherwise (in an svg, display: contents,
 * under no display) is not.
 */
static int
geometry_skipped(
	struct page *page,
	const struct dom_node *node,
	const struct layout_box **holder)
{
	const struct layout_box *above;
	const struct layout_box *child;
	const struct dom_node *walk;
	int depth;

	*holder = NULL;
	walk = node->type == DOM_ELEMENT ? node : dom_flat_parent(node);
	for (depth = 0; walk != NULL && depth < LAYOUT_DEPTH_MAX; depth++, walk = dom_flat_parent(walk)) {
		above = geometry_first_box(page, walk);
		if (above == NULL)
			continue;
		if (above->style != NULL && layout_box_skips(above)) {
			*holder = above;
			return 1;
		}
		for (child = above->first_child; child != NULL; child = child->next) {
			if (child->node == NULL && child->style != NULL && child->style->content_visibility == 2) {
				*holder = child;
				return 1;
			}
		}
		return 0;
	}
	return 0;
}

/*
 * Gives a layout with the content of a box of the page's layout whose content is skipped (holder) made: of holder's
 * content alone when it is laid out apart, else of the whole document with the content of every box with
 * content-visibility hidden made (NULL: none could be made, or a layout is being made or read that must not move).
 * The page keeps it while its layout, its document and its scroll are as they were (and holder is the one, for one of
 * holder's content); the layout of the page itself is not touched.  One that could not be made is not made again
 * for the same.
 */
static const struct layout_tree *
geometry_unskipped_tree(
	struct page *page,
	const struct layout_box *holder)
{
	layout_unit scroll_x;
	layout_unit scroll_y;
	uint32_t generation;
	uint32_t images;
	uint32_t images_whole;
	uint32_t fonts;
	int width;
	int height;
	int same;
	int whole;
	const struct layout_box *apart;
	struct css_engine *engine;

	if (page->gate_verifying || page->painting != 0 || page->laying_out || !page->laid_out)
		return NULL;

	/* What the layout is made from, taken before it is made (what changes while it is made makes the next one again). */
	scroll_x = layout_place_from_px((float)page->scroll_x);
	scroll_y = layout_place_from_px((float)page->scroll_y);
	generation = page->document->generation;
	images = page->images_generation;
	images_whole = page->images_whole_generation;
	fonts = page->fonts_generation;
	width = page->viewport_width;
	height = page->viewport_height;
	same = page->unskipped_document == page->document && page->unskipped_serial == page->layout_serial &&
	    page->unskipped_generation == generation && page->unskipped_scroll_x == scroll_x && page->unskipped_scroll_y == scroll_y &&
	    page->unskipped_images == images && page->unskipped_images_whole == images_whole && page->unskipped_fonts == fonts &&
	    page->unskipped_width == width && page->unskipped_height == height;

	/* The tree kept answers for the same, the whole document's for any holder; one that failed is not made again for the same. */
	if (same && page->unskipped_on && (page->unskipped_holder == NULL || page->unskipped_holder == holder))
		return &page->unskipped_tree;
	if (same && page->unskipped_failed && page->unskipped_holder == holder)
		return NULL;
	/* A second holder asked for while the tree kept answers for one: the whole document's answers for any, so alternating between them makes it once. */
	apart = holder;
	if (same && page->unskipped_on && page->unskipped_holder != NULL && page->unskipped_holder != holder)
		apart = NULL;
	page_unskipped_release(page);
	whole = 1;
	engine = NULL;
	if (page_lend_layout_unskipped(page, &page->unskipped_tree, apart, &whole, &engine) != 0) {
		page->unskipped_failed = 1;
		page->unskipped_holder = holder;
	} else {
		page->unskipped_on = 1;
		page->unskipped_css = engine;
		page->unskipped_holder = whole ? NULL : holder;
	}
	page->unskipped_document = page->document;
	page->unskipped_serial = page->layout_serial;
	page->unskipped_generation = generation;
	page->unskipped_scroll_x = scroll_x;
	page->unskipped_scroll_y = scroll_y;
	page->unskipped_images = images;
	page->unskipped_images_whole = images_whole;
	page->unskipped_fonts = fonts;
	page->unskipped_width = width;
	page->unskipped_height = height;
	return page->unskipped_on ? &page->unskipped_tree : NULL;
}

/* Tells whether a node of the page's own document has a box in the layout, by the box index. */
int
page_node_has_box(
	struct page *page,
	const struct dom_node *node)
{
	return geometry_first_box(page, node) != NULL;
}

/*
 * Reports whether an element of the page's document currently has a visible,
 * non-empty box in the layout and returns its dimensions.
 */
void
page_frame_box_state(
	struct page *page,
	const struct dom_node *node,
	int *visible,
	layout_unit *width,
	layout_unit *height)
{
	const struct layout_box *box;

	/* Initializes outputs to the hidden empty state. */
	*visible = 0;
	*width = 0;
	*height = 0;
	if (!page->laid_out || page->laying_out || page->gate_verifying || page->painting != 0)
		return;

	/* Looks up the element's box in the layout index. */
	box = geometry_first_box(page, node);
	if (box == NULL)
		return;

	/* Records box visibility and dimensions when the box can paint. */
	*width = box->width;
	*height = box->height;
	if (box->width > 0 && box->height > 0 && box->style != NULL &&
	    box->style->visibility == 0 && box->style->opacity > 0.0f) {
		*visible = 1;
	}
}

/* Tells whether the box a node of the page's own document has in the layout shows a picture at a density (0 when no layout stands to tell). */
int
page_node_shows(
	struct page *page,
	const struct dom_node *node,
	const struct img_bitmap *image,
	float density)
{
	const struct layout_box *box;

	/* A layout under way, or none. */
	if (!page->laid_out || page->laying_out || page->gate_verifying || page->painting != 0)
		return 0;

	/* The node's box, and the picture it was made with. */
	box = geometry_first_box(page, node);
	return box != NULL && box->replaced && box->broken == 0 && box->image == image &&
	    !(box->image_density < density) && !(box->image_density > density);
}

/* Tells whether a box and the boxes below it are all visibility: hidden (a box past the budget counts as shown). */
static int
geometry_all_hidden(
	const struct layout_box *box,
	int depth,
	int *budget)
{
	const struct layout_box *child;

	if (depth > LAYOUT_DEPTH_MAX || --*budget < 0 || box->style == NULL || box->style->visibility != GEOMETRY_VISIBILITY_HIDDEN)
		return 0;
	for (child = box->first_child; child != NULL; child = child->next) {
		if (!geometry_all_hidden(child, depth + 1, budget))
			return 0;
	}
	return 1;
}

/*
 * Tells whether an element of the page's document whose animation only turns may be in sight, by the layout that stands: 0 when its
 * boxes are all visibility: hidden, or when where it is painted (its transforms taken; the layout moved it by the scroll of its
 * scroll containers) is more than GEOMETRY_TURN_MARGIN of the view away from what the view shows; 1 when it is not.  Whatever the
 * layout cannot tell for sure is never 0: an element without a box of its own place (in a line, or inside an svg) is as much in sight
 * as the box around it, and when that one is not or is hidden, as when the element is of another document or the page is a frame that
 * nothing is shown of, the answer is CSS_MOTIONS_SEEN_UNSURE.  One fixed to the viewport or sticky (or in such a box), and one asked
 * of while a layout is under way, is 1.
 */
int
page_turn_seen(
	void *context,
	const struct dom_element *element)
{
	struct page *page;
	const struct layout_box *first;
	const struct layout_box *nearest;
	const struct layout_box *around;
	int budget;
	int seen;
	int own;
	int hidden;

	/* An element of another document. */
	page = context;
	if (element->node.document != page->document)
		return CSS_MOTIONS_SEEN_UNSURE;

	/* A frame of another agent: what its parent shows of it. */
	if (page->frame_seen_given) {
		if (!page->frame_seen_any)
			return CSS_MOTIONS_SEEN_UNSURE;
		return 1;
	}

	/* No layout to ask now. */
	if (!page->laid_out || page->laying_out || page->painting != 0 || page->gate_verifying)
		return 1;

	/* An element with no place of its own: the box around it tells no more than that it may be in sight. */
	first = geometry_first_box(page, &element->node);
	own = 0;
	if (first != NULL && first->style != NULL)
		own = geometry_own_place(first);
	if (!own) {
		nearest = geometry_turn_nearest(page, element, first);
		around = geometry_turn_around(nearest);
		if (around == NULL)
			return CSS_MOTIONS_SEEN_UNSURE;
		seen = geometry_turn_in_view(page, around);
		if (!seen)
			return CSS_MOTIONS_SEEN_UNSURE;

		/* Its own box, or that of the svg it is in, is hidden (what has no box, a shape of the svg, may be shown all the same). */
		budget = GEOMETRY_TURN_BOXES;
		hidden = geometry_all_hidden(nearest, 0, &budget);
		if (hidden)
			return CSS_MOTIONS_SEEN_UNSURE;
		return 1;
	}

	/* Hidden, and nothing inside it shown. */
	budget = GEOMETRY_TURN_BOXES;
	if (geometry_all_hidden(first, 0, &budget))
		return 0;

	/* Whether the view shows where it is painted, or is near it. */
	seen = geometry_turn_in_view(page, first);
	return seen;
}

/*
 * Finds the box of an element, or of the nearest element above it that has one (the svg around a shape); first is the element's own
 * first box (NULL: it has none).  NULL when there is none.
 */
static const struct layout_box *
geometry_turn_nearest(
	struct page *page,
	const struct dom_element *element,
	const struct layout_box *first)
{
	const struct layout_box *box;
	const struct dom_node *up;

	/* Its own, or the first one found on the way up. */
	box = first;
	for (up = element->node.parent; box == NULL && up != NULL; up = up->parent)
		box = geometry_first_box(page, up);

	return box;
}

/* Finds the first box that stands at a place of its own, from a box up; NULL when there is none (or no box). */
static const struct layout_box *
geometry_turn_around(
	const struct layout_box *nearest)
{
	const struct layout_box *box;
	int own;

	/* The box itself, then the ones it is in. */
	for (box = nearest; box != NULL; box = box->parent) {
		own = 0;
		if (box->style != NULL)
			own = geometry_own_place(box);
		if (own)
			break;
	}

	return box;
}

/* Tells whether a box of its own place is painted in what the view shows or near it (GEOMETRY_TURN_MARGIN), or moves with the view. */
static int
geometry_turn_in_view(
	struct page *page,
	const struct layout_box *first)
{
	const struct layout_box *up;
	struct layout_rect rect;
	double edges[4];
	double view[4];

	/* Where it is painted, under the transforms of it and its ancestors. */
	rect.x = first->x;
	rect.y = first->y;
	rect.width = first->border[CSS_LEFT] + first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT] + first->border[CSS_RIGHT];
	rect.height = first->border[CSS_TOP] + first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM] + first->border[CSS_BOTTOM];
	geometry_scale_rect(first, &rect);
	edges[0] = layout_to_px(rect.x);
	edges[1] = layout_to_px(rect.y);
	edges[2] = edges[0] + layout_to_px(rect.width);
	edges[3] = edges[1] + layout_to_px(rect.height);

	/* A box that moves with the view (or one in such a box) is in sight; the layout moved the content of the scroll containers already. */
	for (up = first; up != NULL; up = up->parent) {
		if (up->style == NULL || up->style->position == CSS_POSITION_STICKY || up->style->position == CSS_POSITION_FIXED || layout_fixed_to_viewport(up))
			return 1;
	}

	/* What the view shows, grown on each side. */
	view[0] = page->scroll_x - page->viewport_width * GEOMETRY_TURN_MARGIN;
	view[1] = page->scroll_y - page->viewport_height * GEOMETRY_TURN_MARGIN;
	view[2] = page->scroll_x + page->viewport_width * (1.0 + GEOMETRY_TURN_MARGIN);
	view[3] = page->scroll_y + page->viewport_height * (1.0 + GEOMETRY_TURN_MARGIN);
	return geometry_edges_meet(edges, view);
}

/*
 * Tells whether a node's first box has a place of its own that is the
 * node's rectangle: a block, or a replaced box outside a line.
 */
static int
geometry_own_place(
	const struct layout_box *box)
{
	/* No box. */
	if (box == NULL)
		return 0;

	/* A block, atomic or not, except an inline box laid out as a block: it is its lines. */
	if (box->kind == LAYOUT_BLOCK)
		return !layout_inline_split(box);

	/* A replaced box among inline content is a piece of its line. */
	if (box->kind != LAYOUT_REPLACED)
		return 0;
	if (box->parent != NULL && box->parent->children_inline)
		return 0;

	/* Succeeded: a replaced box that stands as a block. */
	return 1;
}

/*
 * Reports the box of an SVG element that has none of its own in the layout of
 * tree: the rectangle its svg's picture puts it in, in the svg's box, in the CSS
 * pixels of the document.  The box is zeroed by the caller.
 */
static int
geometry_svg_box(
	const struct layout_tree *tree,
	struct dom_node *node,
	struct bind_box *box)
{
	const struct dom_element *element;
	const struct layout_box *svg_box;
	struct page_svg_place place;
	struct layout_rect rect;
	int found;
	int index;

	/* Only an SVG element is drawn as part of a picture. */
	if (node->type != DOM_ELEMENT)
		return 0;
	element = (const struct dom_element *)node;
	if (element->ns != DOM_NS_SVG)
		return 0;
	found = page_svg_element_place(tree, element, &rect, &svg_box, &place);
	if (!found)
		return 0;

	/* The rectangle where the layout places it, which is also what the offsets measure. */
	box->x = layout_to_px(rect.x);
	box->y = layout_to_px(rect.y);
	box->width = layout_to_px(rect.width);
	box->height = layout_to_px(rect.height);
	box->offset.x = box->x;
	box->offset.y = box->y;
	box->offset.width = box->width;
	box->offset.height = box->height;

	/* Where it is painted, and how far transforms and scrolling moved it, as the svg's box is. */
	geometry_scale_rect(svg_box, &rect);
	box->drawn.x = layout_to_px(rect.x);
	box->drawn.y = layout_to_px(rect.y);
	box->drawn.width = layout_to_px(rect.width);
	box->drawn.height = layout_to_px(rect.height);
	geometry_box_moved(svg_box, box);

	/* It is no box with borders: its margins and paddings are the style's. */
	box->spacing_styled = 1;
	box->svg_known = 1;
	for (index = 0; index < 4; index++)
		box->svg_box[index] = (double)place.box[index];
	box->svg_view[0] = (double)place.view[0];
	box->svg_view[1] = (double)place.view[1];
	geometry_box_unzoom(svg_box, box);
	return 1;
}

/* Adds how far the transforms of a box and its ancestors, and scrolled ancestors, moved what the layout placed. */
static void
geometry_box_moved(
	const struct layout_box *first,
	struct bind_box *box)
{
	const struct layout_box *up;
	const struct layout_box *next;
	double sx;
	double sy;

	/* How far the transforms of it and its ancestors moved it. */
	for (up = first; up != NULL; up = layout_above(up)) {
		box->moved_x += layout_to_px(up->transform_dx);
		box->moved_y += layout_to_px(up->transform_dy);
	}

	/* How far scrolled ancestors along its containing-block chain shifted it. */
	for (up = first; up != NULL; up = next) {
		next = up->out_of_flow ? layout_containing_box(up) : layout_above(up);
		if (next == NULL)
			break;
		if (layout_scroll_offset(next, &sx, &sy)) {
			box->moved_x -= layout_to_px(layout_place_from_px((float)sx));
			box->moved_y -= layout_to_px(layout_place_from_px((float)sy));
		}
	}
}

/*
 * Moves a rectangle of a box's layout (its border box or a part of its content) to where it is painted: its corners
 * are mapped by the transform of the box and then of each ancestor, about each one's origin, as the painting maps them,
 * and the rectangle is the bounds of where they land.
 */
static void
geometry_scale_rect(
	const struct layout_box *box,
	struct layout_rect *rect)
{
	geometry_map_rect(box, NULL, rect);
}

/* The same by the transforms of the boxes from box up to end, and not of end. */
static void
geometry_map_rect(
	const struct layout_box *box,
	const struct layout_box *end,
	struct layout_rect *rect)
{
	float corner_x[4];
	float corner_y[4];
	float left;
	float top;
	float right;
	float bottom;
	float limit;
	unsigned char behind[4];
	int index;
	int mapped;
	int first;

	/* The corners. */
	corner_x[0] = (float)rect->x;
	corner_y[0] = (float)rect->y;
	corner_x[1] = (float)((int64_t)rect->x + (int64_t)rect->width);
	corner_y[1] = (float)rect->y;
	corner_x[2] = (float)rect->x;
	corner_y[2] = (float)((int64_t)rect->y + (int64_t)rect->height);
	corner_x[3] = (float)((int64_t)rect->x + (int64_t)rect->width);
	corner_y[3] = (float)((int64_t)rect->y + (int64_t)rect->height);

	/* The box, then each ancestor that maps what is inside it. */
	memset(behind, 0, sizeof(behind));
	mapped = geometry_map_points(box, end, corner_x, corner_y, behind, 4);
	if (!mapped)
		return;

	/* The bounds of the mapped corners before the viewer (of all of them when none is). */
	first = 0;
	while (first < 3 && behind[first])
		first++;
	if (behind[first])
		first = 0;
	left = corner_x[first];
	right = corner_x[first];
	top = corner_y[first];
	bottom = corner_y[first];
	for (index = first + 1; index < 4; index++) {
		if (behind[index] && !behind[first])
			continue;
		if (corner_x[index] < left)
			left = corner_x[index];
		if (corner_x[index] > right)
			right = corner_x[index];
		if (corner_y[index] < top)
			top = corner_y[index];
		if (corner_y[index] > bottom)
			bottom = corner_y[index];
	}

	/* A large scale may put an open edge past what a layout unit holds: the edges stop where their differences still fit. */
	limit = (float)(INT32_MAX / 4);
	left = fmaxf(-limit, fminf(left, limit));
	top = fmaxf(-limit, fminf(top, limit));
	right = fmaxf(-limit, fminf(right, limit));
	bottom = fmaxf(-limit, fminf(bottom, limit));
	rect->x = (layout_unit)lroundf(left);
	rect->y = (layout_unit)lroundf(top);
	rect->width = (layout_unit)lroundf(right) - rect->x;
	rect->height = (layout_unit)lroundf(bottom) - rect->y;
}

/*
 * Moves points of a box's layout (in layout units) to where they are painted:
 * each is mapped by the transform of the box and then of each ancestor up to
 * end (not of end), about each one's origin, as the painting maps them.  behind
 * (NULL: not wanted) gets 1 for a point some box put behind its viewer.  Tells
 * whether any box mapped them.
 */
static int
geometry_map_points(
	const struct layout_box *box,
	const struct layout_box *end,
	float *xs,
	float *ys,
	unsigned char *behind,
	int count)
{
	const struct layout_box *up;
	struct layout_paint_map map;
	int index;
	int mapped;
	int seen;

	/* The box, then each ancestor that maps what is inside it. */
	mapped = 0;
	for (up = box; up != NULL && up != end; up = layout_map_above(up)) {
		if (!layout_paint_map(up, &map))
			continue;
		mapped = 1;

		/* A point behind the viewer is held at the nearest depth drawn, and told. */
		for (index = 0; index < count; index++) {
			seen = layout_map_point(&map, xs[index], ys[index], &xs[index], &ys[index]);
			if (!seen && behind != NULL)
				behind[index] = 1;
		}
	}

	/* Succeeded: whether a transform was applied. */
	return mapped;
}

/*
 * Makes the index of the page's boxes when the layout changed since it
 * was made: twice as many slots as boxes, a power of two.
 */
static int
geometry_index(
	struct page *page)
{
	struct geometry_index_fill fill;
	int error;

	/* An index of this layout stays. */
	if (page->box_index != NULL && page->box_index_serial == page->layout_serial)
		return 0;

	/* The index of the boxes there are, in place of the last one. */
	page_box_index_release(page);
	error = geometry_index_make(&page->layout, &page->box_index, &page->box_index_capacity, &fill);
	if (error != 0)
		return error;
	page->box_index_serial = page->layout_serial;
	page->box_index_tree = page->layout.serial;
	page->box_index_used = fill.used;
	page->box_index_split = (unsigned char)fill.split;

	/* Succeeded: the index describes the current layout serial. */
	return 0;
}

/*
 * Makes an index of the boxes of a tree, each node's first box in tree order: twice as many slots as boxes, a power of two
 * (reports 0, or ENOMEM with nothing made).
 */
static int
geometry_index_make(
	const struct layout_tree *tree,
	struct page_box_slot **slots,
	size_t *capacity,
	struct geometry_index_fill *fill)
{
	struct page_box_slot *made;
	size_t count;
	size_t size;

	/* The slots for the boxes there are. */
	count = 0;
	if (tree->root != NULL)
		count = geometry_count_boxes(tree->root, 0);
	size = GEOMETRY_INDEX_MIN;
	while (size < count * 2U)
		size *= 2U;

	/* Empty slots, then each node's first box in tree order. */
	made = calloc(size, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	fill->used = 0;
	fill->split = 0;
	if (tree->root != NULL)
		geometry_index_boxes(made, size, tree->root, 0, fill);
	*slots = made;
	*capacity = size;

	/* Succeeded: the index describes the tree. */
	return 0;
}

/* Counts a box and its descendants, down to the depth the layout stops at. */
static size_t
geometry_count_boxes(
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	size_t count;

	/* Past the depth there are none. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* The box and each child's. */
	count = 1;
	for (child = box->first_child; child != NULL; child = child->next)
		count += geometry_count_boxes(child, depth + 1);

	/* Succeeded: the count includes every box within the layout depth bound. */
	return count;
}

/* Puts a box, then its descendants in tree order, in the index where their nodes have no box yet. */
static void
geometry_index_boxes(
	struct page_box_slot *slots,
	size_t capacity,
	const struct layout_box *box,
	int depth,
	struct geometry_index_fill *fill)
{
	const struct layout_box *child;
	size_t slot;

	/* Past the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* Counts the box the index looks at. */
	wb_stats_add(WB_STAT_LAYOUT_WALK_BOXES_COUNT, 1);

	/* The node's first box. */
	if (box->split_of != NULL)
		fill->split = 1;
	if (box->node != NULL) {
		slot = geometry_slot_of(slots, capacity, box->node);
		if (slots[slot].node == NULL) {
			slots[slot].node = box->node;
			slots[slot].box = box->split_of != NULL ? box->split_of : box;
			fill->used++;
		}
	}

	/* Each child. */
	for (child = box->first_child; child != NULL; child = child->next)
		geometry_index_boxes(slots, capacity, child, depth + 1, fill);

	/* Succeeded: every eligible descendant has its first-box index entry. */
	return;
}

/*
 * Puts into the page's index the boxes the layout just made (this box and the
 * ones below it that the layout made or laid out): each node's first in tree
 * order, in place of the entry the node had.  Returns 0, or ENOSPC when the
 * index would be too full or the boxes have split inline boxes.
 */
static int
geometry_index_new(
	struct page *page,
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	struct page_box_slot *slot;
	size_t at;
	int error;

	/* Past the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return 0;

	/* Counts the box the index looks at. */
	wb_stats_add(WB_STAT_LAYOUT_WALK_BOXES_COUNT, 1);
	if (box->split_of != NULL)
		return ENOSPC;

	/* The node's first box, unless this update set one before. */
	if (box->node != NULL) {
		at = geometry_slot_of(page->box_index, page->box_index_capacity, box->node);
		slot = &page->box_index[at];
		if (slot->node == NULL) {
			/* At most three slots in four are taken, so that a search stays short. */
			if ((page->box_index_used + 1U) * 4U > page->box_index_capacity * 3U)
				return ENOSPC;
			slot->node = box->node;
			page->box_index_used++;
		}
		if (slot->stamp != (uint32_t)page->layout.serial) {
			slot->box = box;
			slot->stamp = (uint32_t)page->layout.serial;
		}
	}

	/* Below it, only what this layout made: a box taken keeps the entries below it. */
	for (child = box->first_child; child != NULL; child = child->next) {
		if (child->born != page->layout.serial)
			continue;
		error = geometry_index_new(page, child, depth + 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the index holds the boxes made below this one. */
	return 0;
}

/* Tells whether a box is in a tree: its parents lead to the tree's root (those of a box that is gone lead to an older one). */
static int
geometry_box_stands(
	const struct layout_tree *tree,
	const struct layout_box *box)
{
	while (box->parent != NULL)
		box = box->parent;
	return box == tree->root;
}

/*
 * Widens, in the index, the line range of each text node by the lines of a
 * box and of its descendants that hold its pieces.  A node whose pieces are
 * in two blocks gets one range over the lines of both.
 */
static void
geometry_index_lines(
	struct page_box_slot *slots,
	size_t capacity,
	const struct layout_box *box,
	int depth)
{
	const struct layout_box *child;
	const struct layout_line *line;
	const struct layout_box *piece;
	const struct dom_node *node;
	size_t index;
	size_t item;
	size_t slot;

	/* Past the depth the layout stops at. */
	if (depth > LAYOUT_DEPTH_MAX)
		return;

	/* The pieces of text on the box's lines; a text mostly has several in a row, so its slot is looked up once. */
	node = NULL;
	slot = 0;
	for (index = 0; index < box->line_count; index++) {
		line = &box->lines[index];
		for (item = 0; item < line->fragment_count; item++) {
			/* Only a piece of a text node's data takes part. */
			piece = line->fragments[item].box;
			if (piece == NULL || piece->node == NULL || piece->node->type != DOM_TEXT)
				continue;

			/* Looks the node's slot up when it is not the last one's. */
			if (piece->node != node) {
				node = piece->node;
				slot = geometry_slot_of(slots, capacity, node);
			}

			/* A node the index has no box of is not asked for. */
			if (slots[slot].node == NULL)
				continue;

			/* The first piece starts the range; the others widen it. */
			if (slots[slot].end_line == 0)
				slots[slot].first_line = (uint32_t)index;
			if (index < slots[slot].first_line)
				slots[slot].first_line = (uint32_t)index;
			if (slots[slot].end_line < index + 1U)
				slots[slot].end_line = (uint32_t)(index + 1U);
		}
	}

	/* Each child. */
	for (child = box->first_child; child != NULL; child = child->next)
		geometry_index_lines(slots, capacity, child, depth + 1);

	/* Succeeded: the ranges cover every line of the descendants. */
	return;
}

/* Finds a node's slot in the index: its own, or the empty one it would take. */
static size_t
geometry_slot_of(
	const struct page_box_slot *slots,
	size_t capacity,
	const struct dom_node *node)
{
	size_t mask;
	size_t slot;

	/* From the hash of the node's address, on to the next slot while another node has it. */
	mask = capacity - 1U;
	slot = (size_t)((((uintptr_t)node >> 4) * 2654435761U) & mask);
	while (slots[slot].node != NULL && slots[slot].node != node)
		slot = (slot + 1U) & mask;

	/* Succeeded: the slot is owned by this node or remains empty. */
	return slot;
}

/*
 * Computes an element's style with the cascade, from the root element
 * down to it (an element without a box has no style of its own kept).
 * When bound is not NULL it is set when the layout would give the
 * element's box another style or decide it: the style of the element or an
 * ancestor met a query container, or has a vertical writing mode.
 */
static int
geometry_cascade(
	struct page *page,
	struct dom_element *element,
	struct css_style *style,
	int *bound)
{
	struct geometry_cascade_args args;
	int error;

	/* The styles as the document and its sheets are now (the fetches and events of the sheets are this thread's). */
	error = page_update_styles(page);
	if (error != 0)
		return error;

	/* Advances transition generation once per distinct document generation for standalone cascades. */
	if (page->motions != NULL && page->motions_generation != page_generation(page)) {
		page->motions_generation = page_generation(page);
		css_motions_generation_advance(page->motions);
	}

	/* The cascade, on the style thread. */
	args.page = page;
	args.element = element;
	args.style = style;
	args.bound = bound;
	args.hidden = NULL;
	error = page_lend(page, geometry_cascade_work, &args);
	if (error != 0)
		return error;

	/* Succeeded: the style. */
	return 0;
}

/*
 * Tells, without laying the page out, that a node of the page's document has
 * no box: the cascade gives its element (a node that is not an element goes
 * by its parent), or an element above it in the flat tree, no display, or the
 * element is not in the document (any more).  Asked only of a page laid out
 * before whose layout is out of date; while a view
 * transition is shown, or when a style met a query container or has a
 * vertical flow, the layout decides (the answer is then 0, as it is for an
 * element that may have a box).
 */
static int
geometry_hidden(
	struct page *page,
	struct dom_node *node)
{
	struct geometry_cascade_args args;
	struct css_style *style;
	int hidden;
	int bound;
	int error;

	/* Only a page whose layout is out of date, with no tree being read and no view transition shown. */
	if (!page->laid_out || page->gate_verifying || page->painting != 0 || page->laying_out || page->transition_on)
		return 0;
	if (!page_needs_layout_boxes(page))
		return 0;

	/* The element the node's box would be made for. */
	if (node->type != DOM_ELEMENT)
		node = dom_flat_parent(node);
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* The styles as the document and its sheets are now. */
	error = page_update_styles(page);
	if (error != 0)
		return 0;

	/* The cascade from the root down to the element, on the style thread (the style on the heap: it is large). */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return 0;
	hidden = 0;
	bound = 0;
	args.page = page;
	args.element = (struct dom_element *)node;
	args.style = style;
	args.bound = &bound;
	args.hidden = &hidden;
	error = page_lend(page, geometry_cascade_work, &args);
	free(style);
	if (error != 0 || bound)
		return 0;

	/* Succeeded: whether the cascade puts the node under no display. */
	return hidden;
}

/* Computes an element's style from the root element down to it (a work lent by geometry_cascade); ENOENT for one outside the document. */
static int
geometry_cascade_work(
	void *argument)
{
	struct geometry_cascade_args *args;
	struct dom_element **chain;
	struct dom_element *element;
	struct css_style *parent;
	struct css_style *style;
	const struct css_style *inherited;
	struct dom_node *walk;
	struct page *page;
	size_t count;
	size_t index;
	int *bound;
	int connected;
	int contained;
	int error;

	/* What was lent. */
	args = argument;
	page = args->page;
	element = args->element;
	style = args->style;
	bound = args->bound;

	/*
	 * An element outside the document has no box and no style.  The cascade must not be asked of it: the engine and the
	 * motions keep what they are asked of until it leaves the document, and one that is outside already never does, so they
	 * would keep it after its memory is another's.
	 */
	connected = dom_is_connected(&element->node);
	if (!connected) {
		if (args->hidden == NULL)
			return ENOENT;
		*args->hidden = 1;
		return 0;
	}

	/* The element's ancestors that are elements, it first. */
	chain = malloc(GEOMETRY_STYLE_DEPTH * sizeof(*chain));
	if (chain == NULL)
		return ENOMEM;

	/* Records element ancestors within the existing finite depth bound. */
	count = 0;
	for (walk = &element->node;
	     walk != NULL &&
	     walk->type == DOM_ELEMENT &&
	     count < GEOMETRY_STYLE_DEPTH;
	     walk = dom_flat_parent(walk)) {
		chain[count] = (struct dom_element *)walk;
		count++;
	}

	/* The parent's style, which each step computes the next one from. */
	parent = malloc(sizeof(*parent));
	if (parent == NULL) {
		free(chain);
		return ENOMEM;
	}

	/* Each one from the root down; the last is the element's. */
	inherited = NULL;
	for (index = count; index > 0; index--) {
		error = css_engine_compute(page->css, chain[index - 1U], inherited, style);
		if (error != 0) {
			free(parent);
			free(chain);
			return error;
		}

		/* A vertical flow makes the layout's style a logical one, and a style that met a query container depends on its laid out size (as do the styles that inherit from it). */
		contained = css_engine_computed_contained(page->css);
		if (bound != NULL && style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			*bound = 1;
		if (bound != NULL && contained)
			*bound = 1;

		/* An element of no display has no box, nor has any element below it. */
		if (args->hidden != NULL && style->display == CSS_DISPLAY_NONE)
			*args->hidden = 1;

		/* The next one inherits from this one. */
		*parent = *style;
		inherited = parent;
	}

	/* A chain cut short at the depth bound does not start at the root: its styles say nothing sure. */
	if (args->hidden != NULL && walk != NULL && walk->type == DOM_ELEMENT)
		*args->hidden = 0;

	/* The chain and the copy are no longer needed. */
	free(parent);
	free(chain);

	/* Succeeded: the style. */
	return 0;
}

/*
 * Gives the root element's style the writing mode and direction of its
 * first body child that makes a box, as the root's box takes them
 * (layout's box_root_flow).  bound is set when a child that makes no box
 * of its own but whose children do (display: contents) comes first, which
 * the layout decides.
 */
static int
geometry_root_flow(
	struct page *page,
	struct dom_element *root,
	struct css_style *style,
	int *bound)
{
	struct dom_element *element;
	struct css_style *child_style;
	struct dom_node *child;
	int is_body;
	int error;

	/* Containment on the root element stops writing-mode and direction propagation from the body. */
	if (style->contain != 0 ||
	    style->container_type != CSS_CONTAINER_NORMAL ||
	    style->content_visibility != 0)
		return 0;

	/* The children's styles (on the heap: they are large). */
	child_style = malloc(sizeof(*child_style));
	if (child_style == NULL)
		return ENOMEM;

	/* Each element child, in order, until the first body that makes a box. */
	for (child = root->node.first_child; child != NULL; child = child->next) {
		if (child->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)child;
		error = geometry_cascade(page, element, child_style, NULL);
		if (error != 0) {
			free(child_style);
			return error;
		}

		/* A child of no box is passed over; one whose children take its place is the layout's to decide. */
		if (child_style->display == CSS_DISPLAY_NONE || child_style->display == CSS_DISPLAY_TABLE_COLUMN)
			continue;
		if (child_style->display == CSS_DISPLAY_CONTENTS) {
			*bound = 1;
			break;
		}

		/* Only an HTML body child supplies the root's flow. */
		is_body = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_BODY);
		if (!is_body)
			continue;

		/* Containment on the first HTML body stops writing-mode and direction propagation. */
		if (child_style->contain != 0 ||
		    child_style->container_type != CSS_CONTAINER_NORMAL ||
		    child_style->content_visibility != 0)
			break;

		/* Copies the body's writing mode and direction onto the root style. */
		style->writing_mode = child_style->writing_mode;
		style->writing_sideways = child_style->writing_sideways;
		style->direction = child_style->direction;

		/* A vertical flow makes the root's box style a logical one. */
		if (style->writing_mode != CSS_WRITING_HORIZONTAL_TB)
			*bound = 1;
		break;
	}

	/* Succeeded: the root's flow is its box's. */
	free(child_style);
	return 0;
}

/*
 * Puts the writing mode and direction the root element's own cascade gives back in its style: those its box takes from
 * the body are used values, which getComputedStyle does not tell.
 * https://drafts.csswg.org/css-writing-modes-4/#principal-flow
 */
static int
geometry_own_flow(
	struct page *page,
	struct dom_element *root,
	struct css_style *style)
{
	struct css_style *own;
	int error;

	/* The style is large: it is on the heap. */
	own = malloc(sizeof(*own));
	if (own == NULL)
		return ENOMEM;
	error = geometry_cascade(page, root, own, NULL);
	if (error == 0) {
		style->writing_mode = own->writing_mode;
		style->writing_sideways = own->writing_sideways;
		style->direction = own->direction;
	}
	free(own);
	return error;
}

/*
 * Tells what a finger that goes down at a point of the page (document pixels) leaves to the browser besides the
 * page's events: the directions of a pan and the pinch, and the double tap (CSS_TOUCH_ALLOW_* and
 * PAGE_TOUCH_DOUBLE_TAP).  They are what every element from the one under the point up to the root allows, by
 * its touch-action; an element whose touch-action does not apply (no box, a box that is a non-replaced inline, a
 * table row, a row group or a column) allows everything.  A slider allows only the pans across it.  A point in an
 * iframe of the page's agent is read by its document's elements alone.
 */
unsigned
page_touch_action(
	struct page *page,
	int x,
	int y)
{
	const struct layout_tree *tree;
	const struct layout_box *box;
	const struct dom_node *node;
	unsigned actions;
	unsigned allowed;
	int offset_x;
	int offset_y;
	int track;
	int blank;

	/* Everything, unless an element says otherwise. */
	actions = CSS_TOUCH_ALLOW_ALL | PAGE_TOUCH_DOUBLE_TAP;
	if (!page->laid_out)
		return actions;

	/* A blank document whose context is not made yet has no element to say otherwise. */
	node = page_hit_node_in(page, x, y, &offset_x, &offset_y, &tree, &blank);
	if (node == NULL || tree == NULL || blank)
		return actions;

	/* Each element from the one under the point to the root of its document, by the flat tree (a shadow tree's elements, then its host and the host's). */
	for (; node != NULL; node = dom_flat_parent(node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		box = NULL;
		if (tree == &page->layout)
			box = geometry_first_box(page, node);
		else
			box = layout_box_of(tree, node);
		if (box == NULL || box->style == NULL || box->kind == LAYOUT_INLINE)
			continue;
		if (box->style->display == CSS_DISPLAY_TABLE_ROW || box->style->display == CSS_DISPLAY_TABLE_ROW_GROUP || box->style->display == CSS_DISPLAY_TABLE_COLUMN)
			continue;

		/* What this one allows; the double tap only where the touch-action is auto. */
		allowed = css_touch_action_allowed(box->style->touch_action);
		if (box->style->touch_action == 0U)
			allowed |= PAGE_TOUCH_DOUBLE_TAP;

		/* A slider keeps the fingers that go along it, and leaves the others to the browser. */
		if (box->control == DOM_CONTROL_RANGE)
			allowed &= page_range_pan(page, (const struct dom_element *)node, x, y);

		/* So does the track of a media element's controls. */
		track = page_media_track_hit(page, (const struct dom_element *)node, x, y);
		if (track)
			allowed &= CSS_TOUCH_ALLOW_PAN_UP | CSS_TOUCH_ALLOW_PAN_DOWN;
		actions &= allowed;
	}

	/* Succeeded: the actions the browser keeps. */
	return actions;
}

/* Writes what a list box scrolls over: its rows, below its padding box's top (a select drawn as a drop-down menu scrolls over nothing). */
static void
geometry_list_box_size(
	const struct layout_box *first,
	struct dom_element *element,
	struct bind_box *box)
{
	layout_unit padding;
	double rows;

	if (dom_select_list_rows(element) == 0)
		return;
	padding = first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM];
	rows = layout_to_px(first->padding[CSS_TOP] + first->padding[CSS_BOTTOM]);
	if (first->list_rows != NULL)
		rows += layout_to_px(first->list_rows->total);
	box->scroll_width = layout_to_px(first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT]);
	box->scroll_height = layout_to_px(padding);
	if (rows > box->scroll_height)
		box->scroll_height = rows;
	box->scroll_flip_x = 0;
	box->scroll_flip_y = 0;
	box->scrolls = 1;
}

/*
 * Finds what a textarea scrolls over: its padding box, and its value's
 * lines as the display list sets them (in the text its text-transform
 * makes, in the width it drew them in once drawn), with the padding around
 * them.  The spaces a wrapped line ends in hang past its end and are not
 * counted.
 */
static void
geometry_textarea_size(
	const struct layout_tree *tree,
	const struct layout_box *first,
	struct dom_element *element,
	struct bind_box *box)
{
	struct dom_control *control;
	struct wb_units value;
	struct layout_shown shown;
	struct layout_text_lines lines;
	struct layout_text_line row;
	layout_unit room;
	layout_unit line;
	layout_unit ascent;
	layout_unit height;
	layout_unit width;
	layout_unit widest;
	double pad_width;
	double pad_height;
	double zoom;
	double max_x;
	double max_y;
	size_t end;
	int found;
	int error;

	/* Its padding box. */
	box->scroll_width = layout_to_px(first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT]);
	box->scroll_height = layout_to_px(first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM]);

	/* The width its lines wrap in: the one they were drawn in, or its content box's. */
	control = dom_control_of(element);
	if (control == NULL)
		return;
	room = first->width;
	if (control->drawn)
		room = control->content_width;

	/* The text it shows of its value (a measure that fails leaves the padding box). */
	error = layout_control_line(tree, first->style, &line, &ascent);
	if (error != 0)
		return;
	wb_units_init(&value);
	layout_shown_init(&shown);
	error = dom_control_value(element, &value);
	if (error == 0)
		error = layout_shown_transform(first->style->text_transform, value.data, value.length, &shown);
	wb_units_release(&value);
	if (error != 0) {
		layout_shown_release(&shown);
		return;
	}

	/* Its lines, the widest and how many. */
	height = 0;
	widest = 0;
	layout_text_lines_begin(&lines, tree, first->style, room, shown.text.data, shown.text.length);
	for (;;) {
		error = layout_text_lines_next(&lines, &row, &found);
		if (error != 0 || !found)
			break;
		end = row.end;
		while (row.soft && end > row.start && text_is_space(shown.text.data[end - 1U]))
			end--;
		error = layout_units_place(tree->text, &lines.font, shown.text.data, shown.text.length, row.start, row.end, end, &width);
		if (error != 0)
			break;
		if (width > widest)
			widest = width;
		height += line;
	}
	layout_shown_release(&shown);
	if (error != 0)
		return;

	/* With the padding around them, when they pass the padding box. */
	pad_width = layout_to_px(first->padding[CSS_LEFT] + first->width + first->padding[CSS_RIGHT]);
	pad_height = layout_to_px(first->padding[CSS_TOP] + first->height + first->padding[CSS_BOTTOM]);
	width = first->padding[CSS_LEFT] + widest + first->padding[CSS_RIGHT];
	height += first->padding[CSS_TOP] + first->padding[CSS_BOTTOM];
	if (layout_to_px(width) > box->scroll_width)
		box->scroll_width = layout_to_px(width);
	if (layout_to_px(height) > box->scroll_height)
		box->scroll_height = layout_to_px(height);

	/* Clamps any stored scroll offset to the textarea's current scrollable range. */
	zoom = first->style->zoom_eff > 0.0f ? (double)first->style->zoom_eff : 1.0;
	max_x = (box->scroll_width - pad_width) / zoom;
	max_y = (box->scroll_height - pad_height) / zoom;
	if (max_x < 0.0)
		max_x = 0.0;
	if (max_y < 0.0)
		max_y = 0.0;
	if (element->scroll_x > max_x)
		element->scroll_x = max_x;
	if (element->scroll_x < 0.0)
		element->scroll_x = 0.0;
	if (element->scroll_y > max_y)
		element->scroll_y = max_y;
	if (element->scroll_y < 0.0)
		element->scroll_y = 0.0;
}

/*
 * Lists the text and the pictures the page paints that are larger than largest, for bind_host.paint_candidates:
 * from the layout's boxes, without a question to each element, and leaving out what an earlier call found.  Reports
 * a negative number for a document that is not the page's own (the caller asks the elements).
 */
int
page_paint_candidates(
	void *context,
	const struct dom_document *document,
	double scroll_x,
	double scroll_y,
	double width,
	double height,
	double largest,
	struct wb_vector *list,
	int *waiting)
{
	struct geometry_paint paint;
	struct page *page;

	/* Only the page's own document has boxes in its layout. */
	page = context;
	*waiting = 0;
	if (document != page->document)
		return -1;

	/* A page with no layout paints nothing. */
	if (!geometry_layout_whole(page) || page->layout.root == NULL)
		return 0;

	/* The walk. */
	memset(&paint, 0, sizeof(paint));
	paint.list = list;
	paint.page = page;
	paint.zoom = geometry_page_zoom(page);
	paint.scroll_x = scroll_x * paint.zoom;
	paint.scroll_y = scroll_y * paint.zoom;
	paint.width = width * paint.zoom;
	paint.height = height * paint.zoom;
	paint.largest = largest;
	geometry_paint_walk(&paint, page->layout.root, NULL, 0);

	/* Succeeded: the list, background picture wait bit (bit 0), and post-FCP image change bit (bit 1). */
	*waiting = 0;
	if (paint.waiting != 0)
		*waiting = 1;
	if (page->images_generation != page->fcp_images_generation ||
	    page->images_pixels_generation != page->fcp_images_pixels_generation) {
		*waiting |= 2;
	}
	return paint.error;
}

/* Tells whether a UTF-16 unit is white space as a script's /\s/ takes it. */
static int
geometry_paint_space(
	uint16_t unit)
{
	if (unit <= 0x20U)
		return unit == 0x20U || (unit >= 0x09U && unit <= 0x0DU);
	return unit == 0xA0U || unit == 0x1680U || (unit >= 0x2000U && unit <= 0x200AU) || unit == 0x2028U ||
	    unit == 0x2029U || unit == 0x202FU || unit == 0x205FU || unit == 0x3000U || unit == 0xFEFFU;
}

/* Tells whether a box between a fragment's box and the block that holds its line has no opacity. */
static int
geometry_paint_dimmed(
	const struct layout_box *box,
	const struct layout_box *block)
{
	const struct layout_box *up;

	for (up = box->parent; up != NULL && up != block; up = up->parent) {
		if (up->style->opacity <= 0.0f)
			return 1;
	}
	return 0;
}

/* Puts a candidate at the end of the list. */
static void
geometry_paint_push(
	struct geometry_paint *paint,
	int kind,
	struct dom_node *node,
	double size,
	const struct vm_string *url)
{
	struct bind_paint_candidate item;

	if (paint->error != 0)
		return;
	item.node = node;
	item.kind = kind;
	item.size = size;
	item.url = url;
	paint->error = wb_vector_push(paint->list, &item);
}

/* Clips a rectangle of the document (layout units) to the viewport (CSS pixels); tells whether any of it is left. */
static int
geometry_paint_clip(
	const struct geometry_paint *paint,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height,
	double *x0,
	double *y0,
	double *x1,
	double *y1)
{
	double left;
	double top;

	left = (double)x / LAYOUT_UNIT - paint->scroll_x;
	top = (double)y / LAYOUT_UNIT - paint->scroll_y;
	*x0 = left > 0.0 ? left : 0.0;
	*y0 = top > 0.0 ? top : 0.0;
	*x1 = left + (double)width / LAYOUT_UNIT;
	if (*x1 > paint->width)
		*x1 = paint->width;
	*y1 = top + (double)height / LAYOUT_UNIT;
	if (*y1 > paint->height)
		*y1 = paint->height;
	return *x1 > *x0 && *y1 > *y0;
}

/*
 * Notes a picture's place: its area in the viewport, scaled down to the picture's natural size when it is shown
 * larger; one that covers the whole viewport is a background, not content.  A picture found before (of any size) is
 * not a candidate again; one still on its way (bitmap NULL) is waited for when it could be one.
 */
static void
geometry_paint_picture(
	struct geometry_paint *paint,
	struct dom_node *node,
	int kind,
	const struct vm_string *url,
	const struct img_bitmap *bitmap,
	layout_unit x,
	layout_unit y,
	layout_unit width,
	layout_unit height)
{
	struct dom_element *element;
	const void *key;
	double x0;
	double y0;
	double x1;
	double y1;
	double left;
	double top;
	double shown_width;
	double shown_height;
	double shown;
	double natural;
	double area;

	/* Nothing of it is in the viewport. */
	if (!geometry_paint_clip(paint, x, y, width, height, &x0, &y0, &x1, &y1))
		return;

	/* One that covers the viewport. */
	left = (double)x / LAYOUT_UNIT - paint->scroll_x;
	top = (double)y / LAYOUT_UNIT - paint->scroll_y;
	shown_width = (double)width / LAYOUT_UNIT;
	shown_height = (double)height / LAYOUT_UNIT;
	if (left <= 0.0 && top <= 0.0 && left + shown_width >= paint->width && top + shown_height >= paint->height)
		return;

	/* The same picture of the element was found before. */
	element = (struct dom_element *)node;
	key = url != NULL ? (const void *)url : (const void *)bitmap;
	if (element->paint_seen_picture == key)
		return;

	/* Its area in CSS pixels; one on its way is no larger than its place, and is waited for when that is large enough. */
	area = (x1 - x0) * (y1 - y0) / (paint->zoom * paint->zoom);
	if (bitmap == NULL) {
		if (area + 1.0 >= paint->largest)
			paint->waiting = 1;
		return;
	}

	/* No more than the picture itself has; found now, whether it is a candidate or not. */
	shown = shown_width * shown_height / (paint->zoom * paint->zoom);
	natural = (double)bitmap->width * (double)bitmap->height;
	if (shown > natural && shown > 0.0)
		area = area * natural / shown;
	element->paint_seen_picture = key;
	if (area + 1.0 < paint->largest)
		return;
	geometry_paint_push(paint, kind, node, area, url);
}

/* Notes a picture of an <img> that stands as a block, or in a line (its fragment's place). */
static void
geometry_paint_replaced(
	struct geometry_paint *paint,
	const struct layout_box *box,
	layout_unit x,
	layout_unit y)
{
	if (box->node == NULL || box->node->type != DOM_ELEMENT || !dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_IMG))
		return;
	if (box->image == NULL || box->image->width <= 0 || box->image->height <= 0 ||
	    box->style->visibility != 0 || box->style->opacity <= 0.0f) {
		return;
	}
	geometry_paint_picture(paint, box->node, BIND_PAINT_IMAGE, NULL, box->image, x, y,
	    box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT],
	    box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM]);
}

/* Notes the background picture of a block: its first layer that names one, shown over the block's border box. */
static void
geometry_paint_background(
	struct geometry_paint *paint,
	const struct layout_box *box)
{
	struct css_background_layer layer;
	const struct img_bitmap *bitmap;
	int layers;
	int index;

	/* Only an element's own box with a background that names a picture, and neither the body nor the root's. */
	if (box->pseudo != 0 || box->node == NULL || box->node->type != DOM_ELEMENT || box->style->visibility != 0)
		return;
	if (box->style->background_image == NULL && box->style->background_more == NULL)
		return;
	if (dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_BODY) || dom_element_is(box->node, DOM_NS_HTML, DOM_TAG_HTML))
		return;

	/* The first layer that names a picture. */
	layers = css_background_layer_count(box->style);
	for (index = 0; index < layers; index++) {
		css_background_layer(box->style, index, &layer);
		if (layer.image != NULL)
			break;
	}
	if (index >= layers)
		return;

	/* Its picture; one that is not decoded yet counts only while it is on its way. */
	bitmap = index == 0 ? box->background : (box->background_layers != NULL ? box->background_layers[index] : NULL);
	if (bitmap == NULL || bitmap->width <= 0 || bitmap->height <= 0) {
		if (!page_image_url_pending(paint->page, box->node->document, layer.image))
			return;
		bitmap = NULL;
	}
	geometry_paint_picture(paint, box->node, BIND_PAINT_BACKGROUND, layer.image, bitmap, box->x, box->y,
	    box->border[CSS_LEFT] + box->padding[CSS_LEFT] + box->width + box->padding[CSS_RIGHT] + box->border[CSS_RIGHT],
	    box->border[CSS_TOP] + box->padding[CSS_TOP] + box->height + box->padding[CSS_BOTTOM] + box->border[CSS_BOTTOM]);
}

/* Joins a run of one text node's fragments (clipped to the viewport) into its block's text. */
static void
geometry_paint_flush(
	const struct geometry_paint *paint,
	struct geometry_paint_holder *holder,
	const struct geometry_paint_run *run)
{
	double x0;
	double y0;
	double x1;
	double y1;

	if (holder == NULL || !run->has || !run->words)
		return;
	if (!geometry_paint_clip(paint, run->x0, run->y0, run->x1 - run->x0, run->y1 - run->y0, &x0, &y0, &x1, &y1))
		return;
	if (!holder->has) {
		holder->x0 = x0;
		holder->y0 = y0;
		holder->x1 = x1;
		holder->y1 = y1;
		holder->has = 1;
		return;
	}
	if (x0 < holder->x0)
		holder->x0 = x0;
	if (y0 < holder->y0)
		holder->y0 = y0;
	if (x1 > holder->x1)
		holder->x1 = x1;
	if (y1 > holder->y1)
		holder->y1 = y1;
}

/* Walks the lines of a block: the text its fragments show, and the pictures that stand among them. */
static void
geometry_paint_lines(
	struct geometry_paint *paint,
	const struct layout_box *block,
	struct geometry_paint_holder *holder)
{
	const struct layout_line *line;
	const struct layout_fragment *fragment;
	const struct layout_box *piece;
	struct geometry_paint_run run;
	const void *key;
	layout_unit left;
	layout_unit top;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	size_t index;
	size_t item;
	size_t at;

	left = block->x + block->border[CSS_LEFT] + block->padding[CSS_LEFT];
	top = block->y + block->border[CSS_TOP] + block->padding[CSS_TOP];
	memset(&run, 0, sizeof(run));
	for (index = 0; index < block->line_count; index++) {
		line = &block->lines[index];
		for (item = 0; item < line->fragment_count; item++) {
			fragment = &line->fragments[item];
			piece = fragment->box;
			if (piece == NULL)
				continue;

			/* A piece of text. */
			if (piece->kind == LAYOUT_TEXT && !fragment->edge) {
				key = piece->node != NULL ? (const void *)piece->node : (const void *)piece->parent;
				if (key != run.key) {
					geometry_paint_flush(paint, holder, &run);
					memset(&run, 0, sizeof(run));
					run.key = key;
				}

				/* Hidden, or of no colour (and no shadow or outline to show), it paints nothing. */
				if (piece->style->visibility != 0 || piece->style->opacity <= 0.0f || geometry_paint_dimmed(piece, block))
					continue;
				if ((fragment->color >> 24) == 0U && piece->style->text_shadow_count == 0 && !(piece->style->text_stroke_width > 0.0f))
					continue;

				/* Where the run is, and whether it has a word. */
				if (block->vertical_inline) {
					x = left + line->y;
					y = top + line->left + fragment->x;
					width = line->height;
					height = fragment->width;
				} else {
					x = left + line->left + fragment->x;
					y = top + line->y + line->baseline + fragment->shift - fragment->ascent;
					width = fragment->width;
					height = fragment->ascent + fragment->descent;
				}
				for (at = 0; at < fragment->length; at++) {
					if (!geometry_paint_space(fragment->text[at])) {
						run.words = 1;
						break;
					}
				}
				if (width <= 0 || height <= 0)
					continue;
				if (!run.has) {
					run.x0 = x;
					run.y0 = y;
					run.x1 = x + width;
					run.y1 = y + height;
					run.has = 1;
					continue;
				}
				if (x < run.x0)
					run.x0 = x;
				if (y < run.y0)
					run.y0 = y;
				if (x + width > run.x1)
					run.x1 = x + width;
				if (y + height > run.y1)
					run.y1 = y + height;
				continue;
			}

			/* A picture among the text, the piece's margin box being its place. */
			if (piece->kind == LAYOUT_REPLACED && !block->vertical_inline && !geometry_paint_dimmed(piece, block)) {
				x = left + line->left + fragment->x + piece->margin[CSS_LEFT];
				y = top + line->y + line->baseline + fragment->shift - fragment->ascent + piece->margin[CSS_TOP];
				geometry_paint_replaced(paint, piece, x, y);
			}
		}
	}
	geometry_paint_flush(paint, holder, &run);
}

/*
 * Walks a box and its descendants in tree order.  An element's block keeps a place in the list for the text it
 * holds (BIND_PAINT_NONE unless it has some), unless its text was found before; a box of no opacity, and what is in
 * it, paints nothing.
 */
static void
geometry_paint_walk(
	struct geometry_paint *paint,
	const struct layout_box *box,
	struct geometry_paint_holder *holder,
	int depth)
{
	struct geometry_paint_holder own;
	struct geometry_paint_holder *use;
	struct bind_paint_candidate *items;
	struct dom_element *element;
	const struct layout_box *child;
	double area;

	if (depth > LAYOUT_DEPTH_MAX || paint->error != 0 || box->style->opacity <= 0.0f)
		return;

	/*
	 * A block of an element takes the text of its lines (and its anonymous and generated blocks') as its own; once
	 * found, none of it is a candidate again.  A broken <img>'s fallback alt text is not a DOM text candidate.
	 */
	use = holder;
	element = NULL;
	if (box->kind == LAYOUT_BLOCK && box->pseudo == 0 && box->broken == 0 && box->node != NULL && box->node->type == DOM_ELEMENT && !layout_inline_split(box)) {
		element = (struct dom_element *)box->node;
		use = NULL;
		if (!element->paint_seen_text) {
			memset(&own, 0, sizeof(own));
			own.node = box->node;
			own.slot = paint->list->count;
			geometry_paint_push(paint, BIND_PAINT_NONE, NULL, 0.0, NULL);
			use = &own;
		}
	}

	/* The box's own pictures and text. */
	if (box->kind == LAYOUT_BLOCK && !layout_inline_split(box))
		geometry_paint_background(paint, box);
	else if (box->kind == LAYOUT_REPLACED && (box->parent == NULL || !box->parent->children_inline))
		geometry_paint_replaced(paint, box, box->x, box->y);
	if (box->children_inline && box->broken == 0)
		geometry_paint_lines(paint, box, use);
	if (box->broken == 0) {
		for (child = box->first_child; child != NULL; child = child->next)
			geometry_paint_walk(paint, child, use, depth + 1);
	}

	/* The block's text, once all of it is joined: found now, whether it is a candidate or not. */
	if (element != NULL && use == &own && paint->error == 0 && own.has) {
		element->paint_seen_text = 1;
		area = (own.x1 - own.x0) * (own.y1 - own.y0) / (paint->zoom * paint->zoom);
		if (area + 1.0 >= paint->largest) {
			items = paint->list->items;
			items[own.slot].node = own.node;
			items[own.slot].kind = BIND_PAINT_TEXT;
			items[own.slot].size = area;
		}
	}
}
