/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The custom highlights (::highlight()) and the selection (::selection) over
 * the texts of a page, as the painting reads them: for each text node a row of
 * parts, each with the highlights that cover it in their painting order, the
 * text a URL's directive named over them, then the selection, and over that
 * the places find in the page found (the one marked darker); no script sees
 * the directive's text or find's places.
 *
 * page_paint brings the copies of the windows' registries up to date on the
 * page's thread (that runs script, page_highlights_refresh);
 * page_highlights_make makes the table of one window's document from its copy
 * when a painting starts, on whatever thread paints, and calls no script;
 * page_highlights_release frees it once the list is built.  The nodes and
 * names it keeps are those the copy keeps, for that time only.  The texts the
 * selection's rules paint stay in the tree (selection_texts) until the next
 * table, for the engine's own color not to be laid over them, and so does the
 * style of the selection in the focused field, whose text the list draws.
 */

#include "page/find.h"
#include "page/page.h"

#include "bind/internal.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The most parts of texts gathered for one painting, and the most nodes looked at, so that one painting is not held up. */
#define HIGHLIGHT_ENTRIES_MAX	1000000U
#define HIGHLIGHT_NODES_MAX	4000000U

/* The style of a highlight that paints nothing over an element. */
#define HIGHLIGHT_NO_STYLE	UINT32_MAX

/* The parts of a highlight's style that paint something. */
#define HIGHLIGHT_PAINTED	(CSS_HIGHLIGHT_COLOR | CSS_HIGHLIGHT_BACKGROUND | CSS_HIGHLIGHT_DECORATION | CSS_HIGHLIGHT_SHADOW)

/* The ground of the text a URL names when no ::target-text rule gives it a color or a ground, with black text on it. */
#define HIGHLIGHT_TARGET_GROUND	0xffe4d5ffU

/* The memory's first size, which it doubles from. */
#define HIGHLIGHT_MEMO_FIRST	64U

/* A registered highlight that can paint, at its rank in the painting order; the selection's has no name. */
struct highlight_given {
	int index;
	int priority;
	const struct vm_string *name;
	size_t ranges;
};

/* A part of a text node's data one range of the highlight of a rank covers. */
struct highlight_entry {
	const struct dom_node *node;
	uint32_t from;
	uint32_t to;
	uint32_t rank;
};

/* A highlight that covers the place the walk over a text is at, up to to. */
struct highlight_active {
	uint32_t rank;
	uint32_t to;
};

/*
 * What one element takes from the highlight of one rank, for the time of one
 * table: its style (HIGHLIGHT_NO_STYLE when nothing is painted).  A slot of the
 * memory without an element is empty.
 */
struct highlight_memo {
	const struct dom_element *element;
	uint32_t rank;
	uint32_t style;
};

/*
 * What the elements below a style of the table inherit from it beyond what
 * the style itself holds (the color as computed, which its painting color is
 * made of); the one at a place goes with the style there.
 */
struct highlight_kept {
	uint32_t color;
	uint32_t color_target;
	/* Set for a named text painted over the default colors, which are not inherited. */
	int defaulted;
};

/* What the making of one table holds. */
struct highlight_making {
	struct page *page;
	struct css_engine *engine;
	struct layout_tree *tree;
	struct layout_highlights *table;
	struct highlight_given *given;
	struct highlight_memo *memo;
	size_t memo_capacity;
	size_t memo_count;
	struct wb_vector kept;
	struct wb_vector chain;
	struct wb_vector active;
	/* The style being computed, and the one above it as the computing reads it. */
	struct css_style *scratch;
	struct css_style *above;
	/* The selection's rank (UINT32_MAX without one), whether the text being cut can be selected, and was painted by its rules. */
	uint32_t selection;
	int selectable;
	int selected;
	/* The rank of find's places (the marked one's one higher; UINT32_MAX without them), and their two styles. */
	uint32_t find;
	uint32_t find_styles[2];
	/* The rank of the text a directive named (UINT32_MAX without any), and its style. */
	uint32_t target;
	uint32_t target_style;
};

static int highlight_control(struct highlight_making *making, struct dom_element *element);
static struct dom_element *highlight_field(const struct page *page, const struct layout_tree *tree, const struct dom_document *document);
static int highlight_selectable(struct highlight_making *making, const struct dom_element *element, const struct dom_node *node);
static int highlight_order(const void *a, const void *b);
static int highlight_entry_order(const void *a, const void *b);
static int highlight_marks(struct wb_vector *entries, const struct page *page, const struct dom_document *document, uint32_t rank);
static int highlight_found_styles(struct highlight_making *making);
static int highlight_fixed_style(struct highlight_making *making, uint32_t ground, uint32_t *style);
static int highlight_gather(struct wb_vector *entries, const struct dom_document *document, const struct bind_highlight_range *range, uint32_t rank, size_t *looked);
static int highlight_end_holds(const struct dom_node *node, const struct dom_document *document, uint32_t offset);
static const struct dom_node *highlight_root(const struct dom_node *node);
static struct dom_node *highlight_after(struct dom_node *node);
static struct dom_node *highlight_next(struct dom_node *node);
static struct dom_node *highlight_child(struct dom_node *node, uint32_t offset);
static int highlight_text(struct highlight_making *making, const struct highlight_entry *entries, size_t count);
static int highlight_cover(struct highlight_making *making, uint32_t rank, uint32_t to);
static int highlight_span(struct highlight_making *making, struct dom_element *element, size_t first_span, uint32_t from, uint32_t to);
static int highlight_style(struct highlight_making *making, struct dom_element *element, uint32_t rank, uint32_t *style);
static int highlight_compute(struct highlight_making *making, struct dom_element *element, uint32_t rank, uint32_t above, uint32_t *style);
static const struct css_style *highlight_inherited(struct highlight_making *making, uint32_t above);
static struct dom_element *highlight_parent(const struct dom_element *element);
static struct highlight_memo *highlight_memo_slot(struct highlight_memo *memo, size_t capacity, const struct dom_element *element, uint32_t rank);
static int highlight_remember(struct highlight_making *making, const struct dom_element *element, uint32_t rank, uint32_t style);

/*
 * Brings the copy of each window's custom highlights up to date, before the
 * page is painted.  The copy is made by script, which may take windows out of
 * the page, so the list is walked again from its head after each one.
 */
void
page_highlights_refresh(
	struct page *page)
{
	struct bind_window *window;
	int stale;

	/* One window at a time, until none is out of date. */
	window = page->windows;
	while (window != NULL) {
		stale = bind_highlights_stale(window);
		if (!stale) {
			window = window->list_next;
			continue;
		}

		/* A refreshed window is out of date no longer, whether or not its copy was made. */
		(void)bind_highlights_refresh(window);
		window = page->windows;
	}
}

/*
 * Gives the range of the selection a painting styles: the window's, while the
 * view has the focus and it covers something.  0 when there is none.
 */
int
page_highlights_selection(
	struct page *page,
	struct bind_window *window,
	struct bind_highlight_range *range)
{
	int backward;
	int found;

	/* Only a view with the focus shows its selection. */
	if (!page->window_focused)
		return 0;
	found = bind_selection_points(window, &range->start, &range->start_offset, &range->end, &range->end_offset, &backward);
	if (!found)
		return 0;

	/* A caret covers nothing. */
	if (range->start == range->end && range->start_offset == range->end_offset)
		return 0;

	/* Succeeded: the range. */
	return 1;
}

/*
 * Makes the table of the custom highlights and the selection of a window's
 * document for one painting of a tree.  Without any, or without an engine or
 * memory, the tree has none and paints as before.
 */
void
page_highlights_make(
	struct page *page,
	struct css_engine *engine,
	struct layout_tree *tree,
	struct bind_window *window)
{
	struct highlight_making making;
	struct bind_highlight highlight;
	struct bind_highlight_range range;
	struct bind_highlight_range selection;
	struct wb_vector given;
	struct wb_vector entries;
	struct highlight_given one;
	struct dom_element *field;
	const struct highlight_entry *all;
	struct highlight_given *ranked;
	size_t looked;
	size_t rank;
	size_t at;
	size_t first;
	size_t last;
	int selected;
	int marked;
	int targeted;
	int index;
	int found;
	int error;

	/* What the last painting's selection styled no longer counts. */
	tree->highlights = NULL;
	wb_vector_release(&tree->selection_texts);
	wb_vector_init(&tree->selection_texts, sizeof(struct dom_node *));
	tree->selection_control = NULL;
	if (engine == NULL || window == NULL || window->detached || window->document == NULL)
		return;

	/* The selection counts only where a ::selection rule has matched; composed text is marked by its grounds instead. */
	selected = 0;
	field = NULL;
	found = css_engine_selection_seen(engine);
	if (found != 0 && !tree->composition_marked) {
		selected = page_highlights_selection(page, window, &selection);
		field = highlight_field(page, tree, window->document);
	}

	/* The places find in the page found in this document, and the text a directive named. */
	marked = page_find_marked(page, window->document);
	targeted = bind_text_target_count(window) != 0U;
	css_engine_target_marked(engine, targeted);

	/* A page without highlights, selection, places and named text ends here, before anything is taken. */
	found = bind_highlights_at(window, 0, &highlight);
	if (found == 0 && !selected && field == NULL && !marked && !targeted)
		return;

	/* The highlights with a name and a range, which can paint. */
	memset(&making, 0, sizeof(making));
	making.page = page;
	making.engine = engine;
	making.tree = tree;
	making.selection = UINT32_MAX;
	making.find = UINT32_MAX;
	making.target = UINT32_MAX;
	wb_vector_init(&given, sizeof(struct highlight_given));
	wb_vector_init(&entries, sizeof(struct highlight_entry));
	wb_vector_init(&making.active, sizeof(struct highlight_active));
	wb_vector_init(&making.kept, sizeof(struct highlight_kept));
	wb_vector_init(&making.chain, sizeof(struct dom_element *));
	error = 0;
	for (index = 0; error == 0; index++) {
		found = bind_highlights_at(window, index, &highlight);
		if (found == 0)
			break;
		if (highlight.name == NULL || highlight.ranges == 0)
			continue;
		one.index = index;
		one.priority = highlight.priority;
		one.name = highlight.name;
		one.ranges = highlight.ranges;
		error = wb_vector_push(&given, &one);
	}

	/* The painting order: by priority, and at one priority by registration; a highlight's place in it is its rank. */
	ranked = given.items;
	if (error == 0 && given.count != 0)
		qsort(ranked, given.count, sizeof(*ranked), highlight_order);

	/* The text a directive named goes over every highlight, under the selection. */
	if (error == 0 && targeted) {
		memset(&one, 0, sizeof(one));
		making.target = (uint32_t)given.count;
		error = wb_vector_push(&given, &one);
		ranked = given.items;
	}

	/* The selection goes over every highlight, its own range gathered after theirs. */
	if (error == 0 && (selected || field != NULL)) {
		memset(&one, 0, sizeof(one));
		making.selection = (uint32_t)given.count;
		error = wb_vector_push(&given, &one);
		ranked = given.items;
	}

	/* Find's places go over the selection; they are no highlight of the registry. */
	if (marked)
		making.find = (uint32_t)given.count;

	/* The parts of texts the ranges cover. */
	looked = 0;
	for (rank = 0; error == 0 && rank < given.count && looked <= HIGHLIGHT_NODES_MAX; rank++) {
		for (at = 0; error == 0 && at < ranked[rank].ranges && looked <= HIGHLIGHT_NODES_MAX; at++) {
			found = bind_highlights_range(window, ranked[rank].index, at, &range);
			if (found != 0)
				error = highlight_gather(&entries, window->document, &range, (uint32_t)rank, &looked);
		}
	}
	for (at = 0; error == 0 && targeted && at < bind_text_target_count(window) && looked <= HIGHLIGHT_NODES_MAX; at++) {
		found = bind_text_target_range(window, at, &range);
		if (found != 0)
			error = highlight_gather(&entries, window->document, &range, making.target, &looked);
	}
	if (error == 0 && selected)
		error = highlight_gather(&entries, window->document, &selection, making.selection, &looked);
	if (error == 0 && marked)
		error = highlight_marks(&entries, page, window->document, making.find);

	/* The table, its parts found a text node at a time. */
	if (error == 0 && (entries.count != 0 || field != NULL)) {
		making.table = malloc(sizeof(*making.table));
		making.scratch = malloc(sizeof(*making.scratch));
		making.above = malloc(sizeof(*making.above));
		if (making.table == NULL || making.scratch == NULL || making.above == NULL) {
			free(making.table);
			making.table = NULL;
			error = ENOMEM;
		} else {
			wb_vector_init(&making.table->texts, sizeof(struct layout_highlight_text));
			wb_vector_init(&making.table->spans, sizeof(struct layout_highlight_span));
			wb_vector_init(&making.table->layers, sizeof(struct layout_highlight_layer));
			wb_vector_init(&making.table->styles, sizeof(struct layout_highlight_style));
			making.given = ranked;
			if (entries.count > 1U)
				qsort(entries.items, entries.count, sizeof(struct highlight_entry), highlight_entry_order);
			if (marked)
				error = highlight_found_styles(&making);
			if (error == 0 && targeted)
				error = highlight_fixed_style(&making, HIGHLIGHT_TARGET_GROUND, &making.target_style);
		}
	}
	all = entries.items;
	for (first = 0; error == 0 && making.table != NULL && first < entries.count; first = last) {
		for (last = first + 1U; last < entries.count && all[last].node == all[first].node; last++)
			continue;
		error = highlight_text(&making, all + first, last - first);
	}

	/* The focused field's selection, drawn with its text. */
	if (error == 0 && making.table != NULL && field != NULL)
		error = highlight_control(&making, field);

	/* The tree takes the table; after a failure it takes none, and the selection is the engine's color. */
	tree->highlights = making.table;
	if (error != 0) {
		tree->selection_texts.count = 0;
		tree->selection_control = NULL;
		page_highlights_release(tree);
	}
	free(making.memo);
	free(making.scratch);
	free(making.above);
	wb_vector_release(&making.kept);
	wb_vector_release(&making.chain);
	wb_vector_release(&making.active);
	wb_vector_release(&entries);
	wb_vector_release(&given);
}

/* Frees the table of a tree's custom highlights, when it has one. */
void
page_highlights_release(
	struct layout_tree *tree)
{
	struct layout_highlights *table;

	table = (struct layout_highlights *)tree->highlights;
	if (table == NULL)
		return;
	wb_vector_release(&table->texts);
	wb_vector_release(&table->spans);
	wb_vector_release(&table->layers);
	wb_vector_release(&table->styles);
	free(table);
	tree->highlights = NULL;
}

/*
 * Gives the focused element of a painting when it is a field of the document
 * with a selection to show (not while text is composed in it), or NULL.
 */
static struct dom_element *
highlight_field(
	const struct page *page,
	const struct layout_tree *tree,
	const struct dom_document *document)
{
	const struct dom_control *control;
	const struct dom_element *element;

	/* The element the focus is on, of this document, while the view has the focus. */
	element = tree->focused;
	if (!page->window_focused || element == NULL || element->node.document != document)
		return NULL;

	/* A field with something selected. */
	control = element->control;
	if (control == NULL || control->caret == control->anchor || control->compose_length != 0)
		return NULL;

	/* Succeeded: the field. */
	return (struct dom_element *)element;
}

/* Adds the parts of texts find's places cover, at their rank (the marked place's one higher). */
static int
highlight_marks(
	struct wb_vector *entries,
	const struct page *page,
	const struct dom_document *document,
	uint32_t rank)
{
	const struct page_find_mark *found;
	struct highlight_entry entry;
	struct wb_vector marks;
	size_t index;
	int error;

	/* The places of the search in this document. */
	wb_vector_init(&marks, sizeof(struct page_find_mark));
	error = page_find_marks(page, document, &marks);

	/* Each as an entry of its text, up to as many as a table takes. */
	for (index = 0; error == 0 && index < marks.count && entries->count < HIGHLIGHT_ENTRIES_MAX; index++) {
		found = wb_vector_at(&marks, index);
		entry.node = found->node;
		entry.from = found->from;
		entry.to = found->to;
		entry.rank = rank + (found->current ? 1U : 0U);
		error = wb_vector_push(entries, &entry);
	}
	wb_vector_release(&marks);
	if (error != 0)
		return error;

	/* Succeeded: the places are among the entries. */
	return 0;
}

/* Puts the two styles of find's places in the table: black text on pale yellow, and on orange for the marked one. */
static int
highlight_found_styles(
	struct highlight_making *making)
{
	static const uint32_t grounds[2] = { 0xffffe066U, 0xffff9632U };
	size_t index;
	int error;

	/* Each of the two grounds. */
	for (index = 0; index < 2U; index++) {
		error = highlight_fixed_style(making, grounds[index], &making->find_styles[index]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the styles are in the table. */
	return 0;
}

/* Puts a style of black text on a ground in the table, with what elements below it would inherit kept beside it. */
static int
highlight_fixed_style(
	struct highlight_making *making,
	uint32_t ground,
	uint32_t *style)
{
	struct layout_highlight_style made;
	struct highlight_kept kept;
	int error;

	memset(&made, 0, sizeof(made));
	made.declared = CSS_HIGHLIGHT_BACKGROUND | CSS_HIGHLIGHT_COLOR;
	made.color = 0xff000000U;
	made.background = ground;
	memset(&kept, 0, sizeof(kept));
	*style = (uint32_t)making->table->styles.count;
	error = wb_vector_push(&making->table->styles, &made);
	if (error == 0)
		error = wb_vector_push(&making->kept, &kept);
	if (error != 0)
		return error;

	/* Succeeded: the style is the table's last. */
	return 0;
}

/* Keeps in the tree the style of the focused field's selection, when a ::selection rule gives it one. */
static int
highlight_control(
	struct highlight_making *making,
	struct dom_element *element)
{
	uint32_t style;
	int error;

	/* The selection's style over the field, inherited as a text's is. */
	error = highlight_style(making, element, making->selection, &style);
	if (error != 0)
		return error;
	if (style == HIGHLIGHT_NO_STYLE)
		return 0;

	/* The list draws the field's text in it. */
	making->tree->selection_control = element;
	making->tree->selection_style = ((const struct layout_highlight_style *)making->table->styles.items)[style];

	/* Succeeded: the style is kept. */
	return 0;
}

/* Tells whether a text of an element can be selected: not one its user-select keeps out, unless it is edited. */
static int
highlight_selectable(
	struct highlight_making *making,
	const struct dom_element *element,
	const struct dom_node *node)
{
	const struct css_style *style;
	int allowed;

	/* An element the engine keeps no style of is not kept out. */
	style = css_engine_kept_style(making->engine, element);
	if (style == NULL)
		return 1;
	allowed = page_selection_allows(style, node);
	return allowed;
}

/* Orders highlights as they paint: by priority, then by registration. */
static int
highlight_order(
	const void *a,
	const void *b)
{
	const struct highlight_given *one;
	const struct highlight_given *other;

	one = a;
	other = b;
	if (one->priority < other->priority)
		return -1;
	if (one->priority > other->priority)
		return 1;
	if (one->index < other->index)
		return -1;
	if (one->index > other->index)
		return 1;
	return 0;
}

/* Orders the parts of texts by node, then start, then rank. */
static int
highlight_entry_order(
	const void *a,
	const void *b)
{
	const struct highlight_entry *one;
	const struct highlight_entry *other;

	one = a;
	other = b;
	if ((uintptr_t)one->node < (uintptr_t)other->node)
		return -1;
	if ((uintptr_t)one->node > (uintptr_t)other->node)
		return 1;
	if (one->from < other->from)
		return -1;
	if (one->from > other->from)
		return 1;
	if (one->rank < other->rank)
		return -1;
	if (one->rank > other->rank)
		return 1;
	return 0;
}

/*
 * Gathers the parts of texts a range covers.  A range whose ends are out of
 * the document, in two trees, past their nodes' lengths or the wrong way
 * round covers none.
 */
static int
highlight_gather(
	struct wb_vector *entries,
	const struct dom_document *document,
	const struct bind_highlight_range *range,
	uint32_t rank,
	size_t *looked)
{
	struct highlight_entry entry;
	struct dom_node *node;
	struct dom_node *stop;
	const struct dom_node *root;
	const struct dom_node *end_root;
	size_t before;
	uint32_t from;
	uint32_t to;
	int holds;
	int arrived;
	int error;

	/* Both ends stand in one tree of the document, at places their nodes have. */
	holds = highlight_end_holds(range->start, document, range->start_offset);
	if (holds == 0)
		return 0;
	holds = highlight_end_holds(range->end, document, range->end_offset);
	if (holds == 0)
		return 0;
	root = highlight_root(range->start);
	end_root = highlight_root(range->end);
	if (root != end_root)
		return 0;

	/* The first node of the range, and the first one past it (a text node at the end is itself the last). */
	node = range->start;
	if (node->type != DOM_TEXT) {
		node = highlight_child(range->start, range->start_offset);
		if (node == NULL)
			node = highlight_after(range->start);
	}
	stop = NULL;
	if (range->end->type != DOM_TEXT) {
		stop = highlight_child(range->end, range->end_offset);
		if (stop == NULL)
			stop = highlight_after(range->end);
	}

	/* Each text node of it, its part inside the range. */
	before = entries->count;
	arrived = 0;
	while (node != NULL && node != stop) {
		(*looked)++;
		if (*looked > HIGHLIGHT_NODES_MAX)
			return 0;
		if (node->type == DOM_TEXT) {
			from = 0;
			if (node == range->start)
				from = range->start_offset;
			to = (uint32_t)((const struct dom_character_data *)node)->data.length;
			if (node == range->end)
				to = range->end_offset;
			if (from < to && entries->count < HIGHLIGHT_ENTRIES_MAX) {
				entry.node = node;
				entry.from = from;
				entry.to = to;
				entry.rank = rank;
				error = wb_vector_push(entries, &entry);
				if (error != 0)
					return error;
			}
			if (node == range->end) {
				arrived = 1;
				break;
			}
		}
		node = highlight_next(node);
	}
	if (node != NULL && node == stop)
		arrived = 1;

	/* The end was never met: it stands before the start, and the range covers nothing. */
	if (!arrived && (range->end->type == DOM_TEXT || stop != NULL)) {
		while (entries->count > before)
			wb_vector_pop(entries);
	}

	/* Succeeded: the range's parts are gathered. */
	return 0;
}

/* Tells whether a range's end stands in the document at a place its node has. */
static int
highlight_end_holds(
	const struct dom_node *node,
	const struct dom_document *document,
	uint32_t offset)
{
	const struct dom_node *child;
	size_t length;
	int connected;

	if (node == NULL || node->document != document)
		return 0;
	connected = dom_is_connected(node);
	if (connected == 0)
		return 0;

	/* A text's length is its data's, another node's its children's. */
	if (node->type == DOM_TEXT) {
		length = ((const struct dom_character_data *)node)->data.length;
	} else {
		length = 0;
		for (child = node->first_child; child != NULL; child = child->next)
			length++;
	}
	if (offset > length)
		return 0;
	return 1;
}

/* Gives the root of a node's tree. */
static const struct dom_node *
highlight_root(
	const struct dom_node *node)
{
	while (node->parent != NULL)
		node = node->parent;
	return node;
}

/* Gives the node after a node in tree order with its descendants passed over (NULL at the tree's end). */
static struct dom_node *
highlight_after(
	struct dom_node *node)
{
	struct dom_node *walk;

	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk->next != NULL)
			return walk->next;
	}
	return NULL;
}

/* Gives the node after a node in tree order (NULL at the tree's end). */
static struct dom_node *
highlight_next(
	struct dom_node *node)
{
	if (node->first_child != NULL)
		return node->first_child;
	return highlight_after(node);
}

/* Gives a node's child at an offset (NULL past the last one). */
static struct dom_node *
highlight_child(
	struct dom_node *node,
	uint32_t offset)
{
	struct dom_node *child;
	uint32_t index;

	child = node->first_child;
	for (index = 0; index < offset && child != NULL; index++)
		child = child->next;
	return child;
}

/*
 * Cuts one text node's parts into spans, each covered by the same highlights:
 * the entries come by start, and the walk goes from one start or end of them
 * to the next.
 */
static int
highlight_text(
	struct highlight_making *making,
	const struct highlight_entry *entries,
	size_t count)
{
	struct layout_highlight_text text;
	const struct highlight_active *active;
	struct highlight_active *kept;
	struct dom_node *above;
	struct dom_element *element;
	size_t first_span;
	size_t next;
	size_t index;
	size_t still;
	uint32_t at;
	uint32_t boundary;
	int error;

	/* The element the text is in, whose ::highlight() styles it takes. */
	above = dom_flat_parent_assigned(entries[0].node);
	while (above != NULL && above->type != DOM_ELEMENT)
		above = dom_flat_parent_assigned(above);
	if (above == NULL)
		return 0;
	element = (struct dom_element *)above;

	/* Whether the text can be selected, which only the selection asks. */
	making->selected = 0;
	making->selectable = highlight_selectable(making, element, entries[0].node);

	making->active.count = 0;
	first_span = making->table->spans.count;
	at = entries[0].from;
	next = 0;
	for (;;) {
		/* The entries that start at the place the walk is at cover it from now on. */
		while (next < count && entries[next].from <= at) {
			error = highlight_cover(making, entries[next].rank, entries[next].to);
			if (error != 0)
				return error;
			next++;
		}
		if (making->active.count == 0) {
			if (next >= count)
				break;
			at = entries[next].from;
			continue;
		}

		/* The next place where what covers the text changes. */
		boundary = UINT32_MAX;
		if (next < count)
			boundary = entries[next].from;
		active = making->active.items;
		for (index = 0; index < making->active.count; index++) {
			if (active[index].to < boundary)
				boundary = active[index].to;
		}

		/* The span up to there. */
		error = highlight_span(making, element, first_span, at, boundary);
		if (error != 0)
			return error;

		/* The highlights that end there cover no more. */
		at = boundary;
		kept = making->active.items;
		still = 0;
		for (index = 0; index < making->active.count; index++) {
			if (kept[index].to > at)
				kept[still++] = kept[index];
		}
		making->active.count = still;
	}

	/* The text's row of spans. */
	if (making->table->spans.count == first_span)
		return 0;
	text.node = entries[0].node;
	text.first = first_span;
	text.count = making->table->spans.count - first_span;
	error = wb_vector_push(&making->table->texts, &text);
	if (error != 0)
		return error;

	/* A text the selection's rules paint is not painted the engine's color; the texts come in the order of their addresses. */
	if (making->selected)
		return wb_vector_push(&making->tree->selection_texts, &entries[0].node);

	/* Succeeded: the text is cut. */
	return 0;
}

/* Adds a highlight to those covering the walk's place, kept in ascending ranks; one already there goes on to the further end. */
static int
highlight_cover(
	struct highlight_making *making,
	uint32_t rank,
	uint32_t to)
{
	struct highlight_active *active;
	struct highlight_active one;
	size_t low;
	size_t high;
	size_t middle;
	int error;

	active = making->active.items;
	low = 0;
	high = making->active.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (active[middle].rank < rank)
			low = middle + 1U;
		else
			high = middle;
	}
	if (low < making->active.count && active[low].rank == rank) {
		if (to > active[low].to)
			active[low].to = to;
		return 0;
	}

	/* A new one goes in its place. */
	one.rank = rank;
	one.to = to;
	error = wb_vector_push(&making->active, &one);
	if (error != 0)
		return error;
	active = making->active.items;
	memmove(active + low + 1U, active + low, (making->active.count - 1U - low) * sizeof(*active));
	active[low] = one;
	return 0;
}

/*
 * Adds the span from from to to of the highlights covering it, the highest
 * LAYOUT_HIGHLIGHT_LAYERS of them that paint over the element; a span that
 * goes on from the text's last with the same layers makes it longer.
 */
static int
highlight_span(
	struct highlight_making *making,
	struct dom_element *element,
	size_t first_span,
	uint32_t from,
	uint32_t to)
{
	struct layout_highlight_layer layers[LAYOUT_HIGHLIGHT_LAYERS];
	const struct layout_highlight_layer *before;
	struct layout_highlight_span span;
	struct layout_highlight_span *last;
	const struct highlight_active *active;
	size_t index;
	size_t count;
	uint32_t style;
	int same;
	int error;

	/* The styles of the highest highlights, the lowest first. */
	active = making->active.items;
	index = 0;
	if (making->active.count > LAYOUT_HIGHLIGHT_LAYERS)
		index = making->active.count - LAYOUT_HIGHLIGHT_LAYERS;
	count = 0;
	for (; index < making->active.count; index++) {
		if (active[index].rank == making->selection && !making->selectable)
			continue;
		error = highlight_style(making, element, active[index].rank, &style);
		if (error != 0)
			return error;
		if (style == HIGHLIGHT_NO_STYLE)
			continue;
		if (active[index].rank == making->selection)
			making->selected = 1;
		layers[count].style = style;
		layers[count].rank = active[index].rank;
		count++;
	}
	if (count == 0)
		return 0;

	/* The span before goes on when it ends here with these layers. */
	if (making->table->spans.count > first_span) {
		last = (struct layout_highlight_span *)making->table->spans.items + making->table->spans.count - 1U;
		if (last->to == from && last->count == count) {
			before = (const struct layout_highlight_layer *)making->table->layers.items + last->first;
			same = memcmp(before, layers, count * sizeof(layers[0]));
			if (same == 0) {
				last->to = to;
				return 0;
			}
		}
	}

	/* A new span with its layers. */
	span.from = from;
	span.to = to;
	span.first = making->table->layers.count;
	span.count = count;
	for (index = 0; index < count; index++) {
		error = wb_vector_push(&making->table->layers, &layers[index]);
		if (error != 0)
			return error;
	}
	return wb_vector_push(&making->table->spans, &span);
}

/*
 * Finds the style of the highlight of a rank over an element: that of the
 * highlight's rules over it, inherited from the same highlight over the
 * elements above it in the flat tree.  Each element is computed once a table.
 */
static int
highlight_style(
	struct highlight_making *making,
	struct dom_element *element,
	uint32_t rank,
	uint32_t *style)
{
	struct highlight_memo *slot;
	struct dom_element *walk;
	struct dom_element **pending;
	uint32_t found;
	size_t index;
	int error;

	/* Find's places have their fixed styles. */
	if (rank >= making->find) {
		*style = making->find_styles[rank - making->find];
		return 0;
	}

	/* Goes up from the element to the first one already known, keeping the others (no recursion, the tree may be deep). */
	making->chain.count = 0;
	found = HIGHLIGHT_NO_STYLE;
	for (walk = element; walk != NULL; walk = highlight_parent(walk)) {
		if (making->memo_capacity != 0) {
			slot = highlight_memo_slot(making->memo, making->memo_capacity, walk, rank);
			if (slot->element != NULL) {
				found = slot->style;
				break;
			}
		}
		error = wb_vector_push(&making->chain, &walk);
		if (error != 0)
			return error;
	}

	/* Computes those kept from the highest down, each from the one above, and remembers each. */
	pending = making->chain.items;
	for (index = making->chain.count; index > 0; index--) {
		error = highlight_compute(making, pending[index - 1U], rank, found, &found);
		if (error != 0)
			return error;
		error = highlight_remember(making, pending[index - 1U], rank, found);
		if (error != 0)
			return error;
	}

	/* The text a URL names is painted in the default colors where no rule gives it anything. */
	if (rank == making->target && found == HIGHLIGHT_NO_STYLE)
		found = making->target_style;

	/* Succeeded: the element's style. */
	*style = found;
	return 0;
}

/* Computes what an element takes from the highlight of a rank, given what the element above takes. */
static int
highlight_compute(
	struct highlight_making *making,
	struct dom_element *element,
	uint32_t rank,
	uint32_t above,
	uint32_t *style)
{
	struct layout_highlight_style made;
	struct highlight_kept kept;
	const struct css_style *element_style;
	const struct css_style *inherited;
	struct dom_element *parent;
	uint32_t painted;
	int pseudo;
	int error;

	/* The element's style, or the one of the element above when the engine keeps none; with neither, it takes what that takes. */
	element_style = css_engine_kept_style(making->engine, element);
	if (element_style == NULL) {
		parent = highlight_parent(element);
		if (parent != NULL)
			element_style = css_engine_kept_style(making->engine, parent);
	}
	if (element_style == NULL) {
		*style = above;
		return 0;
	}

	/* Which highlight the rank is. */
	pseudo = CSS_PSEUDO_ELEMENT_HIGHLIGHT;
	if (rank == making->selection)
		pseudo = CSS_PSEUDO_ELEMENT_SELECTION;
	if (rank == making->target)
		pseudo = CSS_PSEUDO_ELEMENT_TARGET_TEXT;

	/* An element no ::selection or ::target-text rule matched takes what the one above takes, without a cascade. */
	if (pseudo != CSS_PSEUDO_ELEMENT_HIGHLIGHT && (element_style->pseudo_elements & (1 << pseudo)) == 0) {
		*style = above;
		return 0;
	}

	/* The cascade of the highlight over the element, inheriting from the one above. */
	inherited = highlight_inherited(making, above);
	error = css_engine_compute_highlight(making->engine, element, pseudo, making->given[rank].name, element_style, inherited, making->scratch);
	if (error != 0)
		return error;

	/*
	 * A style that paints nothing is none, and the elements below inherit nothing from it.  A selection's and a named text's
	 * count with whatever their rules give them, a transparent ground too: it takes the place of the default color.
	 */
	painted = making->scratch->highlight_declared & HIGHLIGHT_PAINTED;
	if (pseudo != CSS_PSEUDO_ELEMENT_HIGHLIGHT)
		painted = making->scratch->highlight_declared;
	if (painted == 0U) {
		*style = HIGHLIGHT_NO_STYLE;
		return 0;
	}

	/* The style as it paints. */
	memset(&made, 0, sizeof(made));
	made.declared = making->scratch->highlight_declared;
	made.background = making->scratch->background_color;
	made.color = making->scratch->paint_color;
	memcpy(made.shadows, making->scratch->text_shadows, sizeof(made.shadows));
	made.shadow_count = making->scratch->text_shadow_count;
	made.lines = making->scratch->text_decoration_line;
	made.line_style = making->scratch->text_decoration_style;
	made.line_color = making->scratch->text_decoration_color;
	made.line_current = making->scratch->text_decoration_current_color;
	made.line_thickness_kind = making->scratch->text_decoration_thickness_kind;
	made.line_thickness = making->scratch->text_decoration_thickness;
	made.line_offset = making->scratch->text_underline_offset;
	memset(&kept, 0, sizeof(kept));

	/*
	 * A named text whose rules give neither a color nor a ground (only a decoration, say) is painted over the default
	 * colors, which the elements below do not inherit: a color rule of theirs takes both away.
	 */
	if (pseudo == CSS_PSEUDO_ELEMENT_TARGET_TEXT && (made.declared & (CSS_HIGHLIGHT_COLOR | CSS_HIGHLIGHT_BACKGROUND)) == 0U) {
		made.declared |= CSS_HIGHLIGHT_COLOR | CSS_HIGHLIGHT_BACKGROUND;
		made.color = 0xff000000U;
		made.background = HIGHLIGHT_TARGET_GROUND;
		kept.defaulted = 1;
	}
	error = wb_vector_push(&making->table->styles, &made);
	if (error != 0)
		return error;

	/* And what the elements below inherit beside it. */
	kept.color = making->scratch->color;
	kept.color_target = making->scratch->color_target;
	error = wb_vector_push(&making->kept, &kept);
	if (error != 0)
		return error;

	/* Succeeded: the style is the table's last. */
	*style = (uint32_t)(making->table->styles.count - 1U);
	return 0;
}

/* Gives the highlight above as the computing of one below reads it, or NULL when nothing is painted above. */
static const struct css_style *
highlight_inherited(
	struct highlight_making *making,
	uint32_t above)
{
	const struct layout_highlight_style *made;
	const struct highlight_kept *kept;
	struct css_style *inherited;

	/* Nothing above gives nothing. */
	if (above == HIGHLIGHT_NO_STYLE)
		return NULL;

	/* Puts back the fields the computing reads, over an empty style. */
	made = (const struct layout_highlight_style *)making->table->styles.items + above;
	kept = (const struct highlight_kept *)making->kept.items + above;
	inherited = making->above;
	memset(inherited, 0, sizeof(*inherited));
	inherited->highlight_declared = made->declared;
	if (kept->defaulted != 0)
		inherited->highlight_declared &= ~(CSS_HIGHLIGHT_COLOR | CSS_HIGHLIGHT_BACKGROUND);
	inherited->background_color = made->background;
	inherited->color = kept->color;
	inherited->color_target = kept->color_target;
	inherited->paint_color = made->color;
	memcpy(inherited->text_shadows, made->shadows, sizeof(inherited->text_shadows));
	inherited->text_shadow_count = made->shadow_count;
	inherited->text_decoration_line = made->lines;
	inherited->text_decoration_style = made->line_style;
	inherited->text_decoration_color = made->line_color;
	inherited->text_decoration_current_color = made->line_current;
	inherited->text_decoration_thickness_kind = made->line_thickness_kind;
	inherited->text_decoration_thickness = made->line_thickness;

	/* Succeeded: the style above. */
	return inherited;
}

/* Gives the element above an element in the flat tree (NULL at its top, or out of it). */
static struct dom_element *
highlight_parent(
	const struct dom_element *element)
{
	struct dom_node *above;

	/* Passes over the roots, which are no elements. */
	above = dom_flat_parent_assigned(&element->node);
	while (above != NULL && above->type != DOM_ELEMENT)
		above = dom_flat_parent_assigned(above);
	return (struct dom_element *)above;
}

/* Gives the memory's slot of an element and a rank: the one that holds them, or the empty one they go in. */
static struct highlight_memo *
highlight_memo_slot(
	struct highlight_memo *memo,
	size_t capacity,
	const struct dom_element *element,
	uint32_t rank)
{
	uint64_t mixed;
	size_t index;

	/* Starts at the place the element's address and the rank give. */
	mixed = (uint64_t)(uintptr_t)element ^ ((uint64_t)rank << 32);
	mixed *= 0x9e3779b97f4a7c15ULL;
	index = (size_t)(mixed >> 32) & (capacity - 1U);

	/* Goes on past the slots of others. */
	while (memo[index].element != NULL && (memo[index].element != element || memo[index].rank != rank))
		index = (index + 1U) & (capacity - 1U);
	return &memo[index];
}

/* Remembers what an element takes from the highlight of a rank; the memory doubles before it is too full. */
static int
highlight_remember(
	struct highlight_making *making,
	const struct dom_element *element,
	uint32_t rank,
	uint32_t style)
{
	struct highlight_memo *grown;
	struct highlight_memo *slot;
	size_t capacity;
	size_t index;

	/* Past seven parts in ten full, every slot moves into a table twice the size. */
	if ((making->memo_count + 1U) * 10U >= making->memo_capacity * 7U) {
		capacity = making->memo_capacity * 2U;
		if (capacity == 0U)
			capacity = HIGHLIGHT_MEMO_FIRST;
		grown = calloc(capacity, sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		for (index = 0; index < making->memo_capacity; index++) {
			if (making->memo[index].element == NULL)
				continue;
			slot = highlight_memo_slot(grown, capacity, making->memo[index].element, making->memo[index].rank);
			*slot = making->memo[index];
		}
		free(making->memo);
		making->memo = grown;
		making->memo_capacity = capacity;
	}

	/* The new one, in its slot. */
	slot = highlight_memo_slot(making->memo, making->memo_capacity, element, rank);
	slot->element = element;
	slot->rank = rank;
	slot->style = style;
	making->memo_count++;

	/* Succeeded: it is remembered. */
	return 0;
}
