/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The custom highlights (::highlight()) over the texts of a page, as the
 * painting reads them: for each text node a row of parts, each with the
 * highlights that cover it in their painting order.
 *
 * page_paint brings the window's copy of the registry up to date on the
 * page's thread (that runs script); page_highlights_make makes the table
 * from the copy when a painting starts, on whatever thread paints, and calls
 * no script; page_highlights_release frees it once the list is built.  The
 * nodes and names it keeps are those the copy keeps, for that time only.
 */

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

/* A registered highlight that can paint, at its rank in the painting order. */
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

/* The style found for a rank over the text whose number is text. */
struct highlight_known {
	size_t text;
	uint32_t style;
};

/* What the making of one table holds. */
struct highlight_making {
	struct page *page;
	struct css_engine *engine;
	struct layout_highlights *table;
	struct highlight_given *given;
	struct highlight_known *known;
	struct wb_vector active;
	struct css_style *scratch;
	size_t ranks;
	size_t text;
};

static int highlight_order(const void *a, const void *b);
static int highlight_entry_order(const void *a, const void *b);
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

/*
 * Makes the table of the custom highlights of a window's document for one
 * painting of a tree.  Without any highlight, or without memory, the tree
 * has none and paints as before.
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
	struct wb_vector given;
	struct wb_vector entries;
	struct highlight_given one;
	const struct highlight_entry *all;
	struct highlight_given *ranked;
	size_t looked;
	size_t rank;
	size_t at;
	size_t first;
	size_t last;
	int index;
	int found;
	int error;

	/* A page without highlights ends here, before anything is taken. */
	tree->highlights = NULL;
	if (window == NULL || window->detached || window->document == NULL)
		return;
	found = bind_highlights_at(window, 0, &highlight);
	if (found == 0)
		return;

	/* The highlights with a name and a range, which can paint. */
	memset(&making, 0, sizeof(making));
	making.page = page;
	making.engine = engine;
	wb_vector_init(&given, sizeof(struct highlight_given));
	wb_vector_init(&entries, sizeof(struct highlight_entry));
	wb_vector_init(&making.active, sizeof(struct highlight_active));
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

	/* The parts of texts the ranges cover. */
	looked = 0;
	for (rank = 0; error == 0 && rank < given.count && looked <= HIGHLIGHT_NODES_MAX; rank++) {
		for (at = 0; error == 0 && at < ranked[rank].ranges && looked <= HIGHLIGHT_NODES_MAX; at++) {
			found = bind_highlights_range(window, ranked[rank].index, at, &range);
			if (found != 0)
				error = highlight_gather(&entries, window->document, &range, (uint32_t)rank, &looked);
		}
	}

	/* The table, its parts found a text node at a time. */
	if (error == 0 && entries.count != 0) {
		making.table = malloc(sizeof(*making.table));
		making.known = calloc(given.count, sizeof(*making.known));
		making.scratch = malloc(sizeof(*making.scratch));
		if (making.table == NULL || making.known == NULL || making.scratch == NULL) {
			free(making.table);
			making.table = NULL;
			error = ENOMEM;
		} else {
			wb_vector_init(&making.table->texts, sizeof(struct layout_highlight_text));
			wb_vector_init(&making.table->spans, sizeof(struct layout_highlight_span));
			wb_vector_init(&making.table->layers, sizeof(struct layout_highlight_layer));
			wb_vector_init(&making.table->styles, sizeof(struct layout_highlight_style));
			making.given = ranked;
			making.ranks = given.count;
			qsort(entries.items, entries.count, sizeof(struct highlight_entry), highlight_entry_order);
		}
	}
	all = entries.items;
	for (first = 0; error == 0 && making.table != NULL && first < entries.count; first = last) {
		for (last = first + 1U; last < entries.count && all[last].node == all[first].node; last++)
			continue;
		error = highlight_text(&making, all + first, last - first);
	}

	/* The tree takes the table; after a failure it takes none. */
	tree->highlights = making.table;
	if (error != 0)
		page_highlights_release(tree);
	free(making.known);
	free(making.scratch);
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

	making->text++;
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
	return wb_vector_push(&making->table->texts, &text);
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
		error = highlight_style(making, element, active[index].rank, &style);
		if (error != 0)
			return error;
		if (style == HIGHLIGHT_NO_STYLE)
			continue;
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

/* Finds the style of the highlight of a rank over the element of the current text, computed once a text. */
static int
highlight_style(
	struct highlight_making *making,
	struct dom_element *element,
	uint32_t rank,
	uint32_t *style)
{
	struct highlight_known *known;
	struct layout_highlight_style made;
	const struct css_style *element_style;
	int error;

	known = &making->known[rank];
	if (known->text == making->text) {
		*style = known->style;
		return 0;
	}
	known->text = making->text;
	known->style = HIGHLIGHT_NO_STYLE;
	*style = HIGHLIGHT_NO_STYLE;

	/* An element whose style the engine does not keep takes none. */
	element_style = css_engine_kept_style(making->engine, element);
	if (element_style == NULL)
		return 0;
	error = css_engine_compute_highlight(making->engine, element, making->given[rank].name, element_style, NULL, making->scratch);
	if (error != 0)
		return error;
	if (making->scratch->highlight_declared == 0U)
		return 0;

	made.declared = making->scratch->highlight_declared;
	made.background = making->scratch->background_color;
	error = wb_vector_push(&making->table->styles, &made);
	if (error != 0)
		return error;
	known->style = (uint32_t)(making->table->styles.count - 1U);
	*style = known->style;
	return 0;
}
