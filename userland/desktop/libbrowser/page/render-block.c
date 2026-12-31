/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The elements the page's document holds its rendering for (HTML's
 * render-blocking): a script or a style sheet marked blocking=render, until
 * it ran or came, and a <link rel=expect blocking=render>, until the element
 * its fragment names has been parsed to its end.  While any is waited for,
 * no animation frame of the document runs (and with it no rendering
 * update); timers, tasks and the network go on.
 *
 * An element is added only while the document has no body element yet, and
 * the whole wait is given up PAGE_RENDER_WAIT_MS after the document began.
 * Each element listed is a root of the heap while it is listed.
 */

#include "page/page.h"
#include "bind/internal.h"
#include "css/css.h"
#include "net/net.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What an element is waited for as. */
enum {
	RENDER_BLOCK_NONE,
	RENDER_BLOCK_SCRIPT,
	RENDER_BLOCK_PARSER,
	RENDER_BLOCK_SHEET,
	RENDER_BLOCK_EXPECT
};

/*
 * One element the rendering waits for, allocated on its own so that the
 * root it holds stays put.  A rel=expect link also keeps the fragment its
 * href named, as written and percent-decoded.
 */
struct page_render_entry {
	struct dom_element *element;
	int kind;
	char *fragment;
	char *decoded;
};

static int render_block_body(const struct dom_document *document);
static int render_block_open(const struct page *page);
static int render_block_in_document(const struct page *page, const struct dom_element *element);
static int render_block_marked(const struct dom_element *element);
static void render_block_update(struct page *page, struct dom_element *element);
static int render_block_kind(struct page *page, struct dom_element *element, char **fragment, char **decoded);
static int render_block_expect(struct page *page, struct dom_element *element, char **fragment, char **decoded);
static int render_block_fragment(struct page *page, struct dom_element *element, char **fragment);
static int render_block_media_holds(struct page *page, struct dom_element *element);
static int render_block_names(const struct dom_element *element, const char *fragment, const char *decoded);
static void render_block_reached(struct page *page, struct dom_element *element);
static struct page_render_entry *render_block_find(const struct page *page, const struct dom_element *element, size_t *index);
static void render_block_add(struct page *page, struct dom_element *element, int kind, char *fragment, char *decoded);
static void render_block_remove(struct page *page, size_t index);

/* Makes the empty list of a new page. */
void
page_render_block_init(
	struct page *page)
{
	/* The entries are pointers: each entry's root needs its place kept. */
	wb_vector_init(&page->render_block.elements, sizeof(struct page_render_entry *));
}

/* Lets every element go, when the page is destroyed. */
void
page_render_block_release(
	struct page *page)
{
	/* From the last entry, which moves none of the others. */
	while (page->render_block.elements.count != 0)
		render_block_remove(page, page->render_block.elements.count - 1U);
	wb_vector_release(&page->render_block.elements);
}

/* Tells whether the document's rendering is held back now. */
int
page_render_blocked(
	const struct page *page)
{
	/* Nothing waited for, the usual case. */
	if (page->render_block.elements.count == 0)
		return 0;

	/* The wait is over at its limit, whatever has not come. */
	if (page->now >= PAGE_RENDER_WAIT_MS)
		return 0;

	/* Succeeded: it is held back. */
	return 1;
}

/*
 * Waits for a script of the document that is to run later (a module, a
 * deferred or async one, or one a script added), when it is marked
 * blocking=render, and for one the page's parser waits for (implicit), which
 * holds the rendering marked or not, as HTML says.  The caller knows it will
 * run or fail, either of which ends the wait (page_render_block_done).
 */
void
page_render_block_script(
	struct page *page,
	struct dom_element *script,
	int implicit)
{
	struct page_render_entry *entry;
	int marked;
	int inside;
	int open;
	int kind;

	/* Only one marked (or one the parser waits for), in the page's document, while it has no body yet. */
	marked = implicit;
	if (!marked)
		marked = render_block_marked(script);
	if (!marked)
		return;
	inside = render_block_in_document(page, script);
	if (!inside)
		return;
	open = render_block_open(page);
	if (!open)
		return;

	/* Once. */
	entry = render_block_find(page, script, NULL);
	if (entry != NULL)
		return;
	kind = RENDER_BLOCK_SCRIPT;
	if (implicit)
		kind = RENDER_BLOCK_PARSER;
	render_block_add(page, script, kind, NULL, NULL);
}

/*
 * Judges an element again: one put into the document, one whose attributes
 * changed, or one the parser closed.  A link or a style element is waited
 * for or not as it is now, a script whose mark went is waited for no more,
 * and any element may be the one a rel=expect link names.
 */
void
page_render_block_judge(
	struct page *page,
	struct dom_element *element)
{
	struct page_render_entry *entry;
	size_t index;
	int is_link;
	int is_style;
	int marked;

	/* Only the page's own document's elements. */
	if (element->node.document != page->document)
		return;

	/* A link or a style element's own wait. */
	is_link = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_LINK);
	is_style = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_STYLE);
	if (is_link || is_style)
		render_block_update(page, element);

	/* A listed script that lost its mark goes; one the parser waits for does not need it. */
	entry = render_block_find(page, element, &index);
	if (entry != NULL && entry->kind == RENDER_BLOCK_SCRIPT) {
		marked = render_block_marked(element);
		if (!marked)
			render_block_remove(page, index);
	}

	/* The element the expect links wait for may be this one. */
	if (page->render_block.expects != 0)
		render_block_reached(page, element);
}

/*
 * The parser's close hook (the context is the page): a link it inserted, or
 * an element an expect link may name.
 */
void
page_render_block_closed(
	void *context,
	struct dom_element *element)
{
	struct page *page = context;
	int is_link;

	/* Most elements matter only while an expect link waits. */
	is_link = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_LINK);
	if (!is_link && page->render_block.expects == 0)
		return;
	page_render_block_judge(page, element);
}

/* Judges the elements of a subtree a script put into the document. */
void
page_render_block_inserted(
	struct page *page,
	struct dom_node *root)
{
	struct dom_node *node;
	int open;

	/* Nothing can be added and no expect link waits: nothing to look at. */
	if (root->document != page->document)
		return;
	open = render_block_open(page);
	if (!open && page->render_block.expects == 0)
		return;

	/* The subtree in tree order. */
	node = root;
	while (node != NULL) {
		if (node->type == DOM_ELEMENT)
			page_render_block_judge(page, (struct dom_element *)node);
		if (node->first_child != NULL) {
			node = node->first_child;
			continue;
		}
		while (node != root && node->next == NULL)
			node = node->parent;
		if (node == root)
			break;
		node = node->next;
	}
}

/* Lets go of the elements of a subtree about to leave the document. */
void
page_render_block_removed(
	struct page *page,
	const struct dom_node *root)
{
	struct page_render_entry *entry;
	const struct dom_node *node;
	size_t index;

	/* Each entry, from the last one so that a removal moves none left to look at. */
	index = page->render_block.elements.count;
	while (index != 0) {
		index--;
		entry = *(struct page_render_entry **)wb_vector_at(&page->render_block.elements, index);
		for (node = &entry->element->node; node != NULL; node = node->parent) {
			if (node != root)
				continue;
			render_block_remove(page, index);
			break;
		}
	}
}

/*
 * Ends the wait for a script that ran or failed, or a sheet whose load or
 * error event was fired.  Only the element's address is compared, so an
 * element not listed (or NULL) is nothing.
 */
void
page_render_block_done(
	struct page *page,
	const struct dom_element *element)
{
	struct page_render_entry *entry;
	size_t index;

	/* A rel=expect link waits for its target, not for an event of its own. */
	entry = render_block_find(page, element, &index);
	if (entry == NULL || entry->kind == RENDER_BLOCK_EXPECT)
		return;
	render_block_remove(page, index);
}

/* Ends the waits of the rel=expect links once the document's parse is over: nothing more of it comes. */
void
page_render_block_parsed(
	struct page *page)
{
	struct page_render_entry *entry;
	size_t index;

	/* No link is waited for from here on. */
	page->render_block.satisfied = 1;

	/* Those listed go, from the last one. */
	index = page->render_block.elements.count;
	while (index != 0) {
		index--;
		entry = *(struct page_render_entry **)wb_vector_at(&page->render_block.elements, index);
		if (entry->kind == RENDER_BLOCK_EXPECT)
			render_block_remove(page, index);
	}
}

/* Tells whether a document has its body (or frameset) element. */
static int
render_block_body(
	const struct dom_document *document)
{
	const struct dom_node *root;
	const struct dom_node *child;
	int is_body;

	/* The document element. */
	for (root = document->node.first_child; root != NULL; root = root->next) {
		if (root->type == DOM_ELEMENT)
			break;
	}
	if (root == NULL)
		return 0;

	/* Its body or frameset child. */
	for (child = root->first_child; child != NULL; child = child->next) {
		is_body = dom_element_is(child, DOM_NS_HTML, DOM_TAG_BODY);
		if (is_body)
			return 1;
		is_body = dom_element_is(child, DOM_NS_HTML, DOM_TAG_FRAMESET);
		if (is_body)
			return 1;
	}

	/* None yet. */
	return 0;
}

/* Tells whether an element can still be added: an HTML document without a body, within the time limit. */
static int
render_block_open(
	const struct page *page)
{
	int body;

	/* Only an HTML document holds its rendering. */
	if (page->document == NULL || page->document->content != DOM_CONTENT_HTML)
		return 0;

	/* Past the limit a new wait would be over at once. */
	if (page->now >= PAGE_RENDER_WAIT_MS)
		return 0;

	/* What comes after the body began holds nothing back. */
	body = render_block_body(page->document);
	if (body)
		return 0;

	/* Succeeded: it can. */
	return 1;
}

/* Tells whether an element is in the page's document tree itself (not a shadow tree, not another document). */
static int
render_block_in_document(
	const struct page *page,
	const struct dom_element *element)
{
	const struct dom_node *root;

	/* Its document, then its tree's root. */
	if (element->node.document != page->document)
		return 0;
	root = dom_tree_root(&element->node);
	if (root != &page->document->node)
		return 0;

	/* Succeeded: it is connected there. */
	return 1;
}

/* Tells whether an element's blocking attribute names render. */
static int
render_block_marked(
	const struct dom_element *element)
{
	const struct vm_string *blocking;
	int render;

	/* No attribute blocks nothing. */
	blocking = dom_attribute_ascii(element, "blocking");
	if (blocking == NULL)
		return 0;
	render = page_word_in(blocking, "render");
	return render;
}

/* Lists a link or style element, changes what it waits for, or lets it go, as it is now. */
static void
render_block_update(
	struct page *page,
	struct dom_element *element)
{
	struct page_render_entry *entry;
	char *fragment;
	char *decoded;
	size_t index;
	int kind;
	int open;

	/* What it is waited for as now. */
	fragment = NULL;
	decoded = NULL;
	kind = render_block_kind(page, element, &fragment, &decoded);
	entry = render_block_find(page, element, &index);

	/* One listed for the same stays; a changed fragment replaces the old one. */
	if (entry != NULL && entry->kind == kind) {
		if (kind == RENDER_BLOCK_EXPECT) {
			free(entry->fragment);
			free(entry->decoded);
			entry->fragment = fragment;
			entry->decoded = decoded;
		}
		return;
	}

	/* One that no longer waits goes, also once the body is there. */
	if (entry != NULL)
		render_block_remove(page, index);

	/* A new wait only while elements can still be added (no link once the parse is over). */
	open = render_block_open(page);
	if (kind == RENDER_BLOCK_NONE || !open || (kind == RENDER_BLOCK_EXPECT && page->render_block.satisfied)) {
		free(fragment);
		free(decoded);
		return;
	}
	render_block_add(page, element, kind, fragment, decoded);
}

/*
 * Tells what a link or style element is waited for as: an expect link whose
 * target is not parsed yet, a sheet a script added that has not told its
 * load, or nothing.  A parser's own sheets are waited for by the parser.
 */
static int
render_block_kind(
	struct page *page,
	struct dom_element *element,
	char **fragment,
	char **decoded)
{
	const struct vm_string *rel;
	const struct vm_string *href;
	const struct vm_string *disabled;
	int marked;
	int inside;
	int is_link;
	int expect;
	int stylesheet;
	int alternate;
	int kind;

	/* Only one marked and in the document tree. */
	marked = render_block_marked(element);
	if (!marked)
		return RENDER_BLOCK_NONE;
	inside = render_block_in_document(page, element);
	if (!inside)
		return RENDER_BLOCK_NONE;

	/* A link's rel says which of the two waits it may be. */
	is_link = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_LINK);
	if (is_link) {
		rel = dom_attribute_ascii(element, "rel");
		if (rel == NULL)
			return RENDER_BLOCK_NONE;
		expect = page_word_in(rel, "expect");
		if (expect) {
			kind = render_block_expect(page, element, fragment, decoded);
			return kind;
		}

		/* A style sheet in use that names a location. */
		stylesheet = page_word_in(rel, "stylesheet");
		alternate = page_word_in(rel, "alternate");
		disabled = dom_attribute_ascii(element, "disabled");
		href = dom_attribute_ascii(element, "href");
		if (!stylesheet || alternate || disabled != NULL || href == NULL || href->length == 0)
			return RENDER_BLOCK_NONE;
	}

	/* A parser's sheet blocks the parser's scripts already, and one that told its load is here. */
	if ((element->node.flags & (DOM_NODE_PARSER_CREATED | DOM_NODE_LINK_LOADED)) != 0U)
		return RENDER_BLOCK_NONE;

	/* Succeeded: a sheet a script added that is on its way. */
	return RENDER_BLOCK_SHEET;
}

/*
 * Judges a rel=expect link: waited for while its media hold, its href names
 * a fragment of the document itself, and the element that fragment names has
 * not been parsed to its end.
 */
static int
render_block_expect(
	struct page *page,
	struct dom_element *element,
	char **fragment,
	char **decoded)
{
	struct wb_buffer name;
	struct wb_buffer plain;
	struct dom_node *target;
	int holds;
	int named;
	int open;
	int error;

	/* Its media must hold. */
	holds = render_block_media_holds(page, element);
	if (!holds)
		return RENDER_BLOCK_NONE;

	/* A fragment of this document. */
	named = render_block_fragment(page, element, fragment);
	if (!named)
		return RENDER_BLOCK_NONE;

	/* The fragment percent-decoded as well, which an id may be written as. */
	wb_buffer_init(&plain);
	error = net_percent_decode(*fragment, strlen(*fragment), &plain);
	if (error == 0)
		*decoded = strdup(wb_buffer_string(&plain));
	wb_buffer_release(&plain);
	if (error != 0 || *decoded == NULL) {
		free(*fragment);
		*fragment = NULL;
		return RENDER_BLOCK_NONE;
	}

	/* The element the document has for it now, as a navigation to the fragment would find it. */
	target = NULL;
	wb_buffer_init(&name);
	error = wb_buffer_append_string(&name, *fragment);
	if (error == 0)
		error = bind_fragment_target(page->window, &name, &target);
	wb_buffer_release(&name);

	/* One already there and closed is nothing to wait for. */
	if (error == 0 && target != NULL) {
		open = 0;
		if (page->parser != NULL)
			open = html_parser_is_open(page->parser, (const struct dom_element *)target);
		if (!open) {
			free(*fragment);
			free(*decoded);
			*fragment = NULL;
			*decoded = NULL;
			return RENDER_BLOCK_NONE;
		}
	}

	/* Succeeded: it waits. */
	return RENDER_BLOCK_EXPECT;
}

/*
 * Reads the fragment a link's href names in the document itself: its URL
 * against the document's base is the document's URL but for a non-empty
 * fragment.  Fills *fragment (the caller frees it) and returns 1, or 0.
 */
static int
render_block_fragment(
	struct page *page,
	struct dom_element *element,
	char **fragment)
{
	const struct vm_string *href;
	struct wb_buffer text;
	struct wb_buffer here;
	struct wb_buffer named;
	struct wb_buffer current;
	struct net_url base;
	struct net_url url;
	struct net_url document;
	int blank;
	int same;
	int error;

	/* The href, not a blank one. */
	href = dom_attribute_ascii(element, "href");
	if (href == NULL)
		return 0;
	wb_buffer_init(&text);
	error = vm_string_to_utf8(href, &text);
	if (error != 0) {
		wb_buffer_release(&text);
		return 0;
	}
	blank = page_url_blank(wb_buffer_string(&text));
	if (blank) {
		wb_buffer_release(&text);
		return 0;
	}

	/* The href against the base, and the document's own URL. */
	memset(&base, 0, sizeof(base));
	memset(&url, 0, sizeof(url));
	memset(&document, 0, sizeof(document));
	wb_buffer_init(&here);
	wb_buffer_init(&named);
	wb_buffer_init(&current);
	error = bind_reflection_base(page->document, &base);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&text), text.length, &base, &url);
	if (error == 0)
		error = bind_document_url(page->document, 0, &current);
	if (error == 0)
		error = net_url_parse(wb_buffer_string(&current), current.length, NULL, &document);

	/* The two without their fragments. */
	if (error == 0)
		error = net_url_serialize(&url, 1, &named);
	if (error == 0)
		error = net_url_serialize(&document, 1, &here);

	/* Another document's, or one without a fragment, is not waited for. */
	same = 0;
	if (error == 0 && url.fragment != NULL && url.fragment[0] != '\0')
		same = strcmp(wb_buffer_string(&named), wb_buffer_string(&here)) == 0;
	if (same) {
		*fragment = strdup(url.fragment);
		if (*fragment == NULL)
			same = 0;
	}

	/* The URLs go. */
	net_url_release(&base);
	net_url_release(&url);
	net_url_release(&document);
	wb_buffer_release(&text);
	wb_buffer_release(&here);
	wb_buffer_release(&named);
	wb_buffer_release(&current);
	return same;
}

/*
 * Tells whether a link's media hold, by the page's style engine, or, before
 * the page has one, by the engine its scripts' selectors use, given the
 * page's view (the viewport matters to media alone there).
 */
static int
render_block_media_holds(
	struct page *page,
	struct dom_element *element)
{
	const struct css_media *chain[CSS_MEDIA_CHAIN_MAX];
	struct css_engine *engine;
	float zoom;
	int holds;
	int error;

	/* No media attribute holds everywhere. */
	if (dom_attribute_ascii(element, "media") == NULL)
		return 1;

	/* An engine to ask. */
	engine = page->css;
	if (engine == NULL) {
		engine = page_selector_engine(page);
		if (engine == NULL)
			return 1;
		zoom = css_engine_base_zoom(engine);
		if (page->viewport_width > 0 && page->viewport_height > 0)
			css_engine_set_viewport(engine, (float)page->viewport_width / zoom, (float)page->viewport_height / zoom);
	}

	/* The element's list against it. */
	error = page_sheets_element_media(engine, element, chain);
	if (error != 0)
		return 1;
	holds = css_engine_media_holds(engine, chain[0]);
	return holds;
}

/*
 * Tells whether an element is named by a fragment as written or
 * percent-decoded.  One element is asked at a time here: a search of the
 * tree (bind_fragment_target) at each element the parser closes would be
 * quadratic.
 */
static int
render_block_names(
	const struct dom_element *element,
	const char *fragment,
	const char *decoded)
{
	int match;
	int error;

	/* As written, then decoded. */
	error = bind_fragment_match(element, fragment, strlen(fragment), &match);
	if (error == 0 && match == BIND_FRAGMENT_NONE)
		error = bind_fragment_match(element, decoded, strlen(decoded), &match);
	if (error != 0)
		return 0;
	return match != BIND_FRAGMENT_NONE;
}

/*
 * Ends the wait of the expect links an element answers: one in the document
 * tree that is named by their fragment and is parsed to its end (not on the
 * parser's stack of open elements).
 */
static void
render_block_reached(
	struct page *page,
	struct dom_element *element)
{
	struct page_render_entry *entry;
	size_t index;
	int inside;
	int open;
	int named;

	/* Only a closed element of the document tree. */
	inside = render_block_in_document(page, element);
	if (!inside)
		return;
	open = 0;
	if (page->parser != NULL)
		open = html_parser_is_open(page->parser, element);
	if (open)
		return;

	/* Each link it answers, from the last one. */
	index = page->render_block.elements.count;
	while (index != 0) {
		index--;
		entry = *(struct page_render_entry **)wb_vector_at(&page->render_block.elements, index);
		if (entry->kind != RENDER_BLOCK_EXPECT)
			continue;
		named = render_block_names(element, entry->fragment, entry->decoded);
		if (named)
			render_block_remove(page, index);
	}
}

/* Finds the entry of an element (and its place, when asked), or NULL. */
static struct page_render_entry *
render_block_find(
	const struct page *page,
	const struct dom_element *element,
	size_t *index)
{
	struct page_render_entry *entry;
	size_t at;

	/* The list is short: the head's marked elements. */
	for (at = 0; at < page->render_block.elements.count; at++) {
		entry = *(struct page_render_entry *const *)wb_vector_at(&page->render_block.elements, at);
		if (entry->element != element)
			continue;
		if (index != NULL)
			*index = at;
		return entry;
	}

	/* Not listed. */
	return NULL;
}

/*
 * Lists an element, taking over the fragment strings.  Where memory runs out
 * the element is not waited for.
 */
static void
render_block_add(
	struct page *page,
	struct dom_element *element,
	int kind,
	char *fragment,
	char *decoded)
{
	struct page_render_entry *entry;
	int error;

	/* The entry roots its element while it is listed. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL) {
		free(fragment);
		free(decoded);
		return;
	}
	entry->element = element;
	entry->kind = kind;
	entry->fragment = fragment;
	entry->decoded = decoded;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&entry->element);
	if (error == 0) {
		error = wb_vector_push(&page->render_block.elements, &entry);
		if (error != 0)
			vm_heap_remove_root(page->heap, (struct vm_cell **)&entry->element);
	}
	if (error != 0) {
		free(fragment);
		free(decoded);
		free(entry);
		return;
	}
	if (kind == RENDER_BLOCK_EXPECT)
		page->render_block.expects++;
}

/* Takes an entry off the list (the last one moves to its place) and frees it. */
static void
render_block_remove(
	struct page *page,
	size_t index)
{
	struct page_render_entry *entry;
	struct page_render_entry **slot;

	/* The last entry takes its place. */
	slot = (struct page_render_entry **)wb_vector_at(&page->render_block.elements, index);
	entry = *slot;
	*slot = *(struct page_render_entry **)wb_vector_at(&page->render_block.elements, page->render_block.elements.count - 1U);
	wb_vector_pop(&page->render_block.elements);

	/* The root and the strings go with it. */
	if (entry->kind == RENDER_BLOCK_EXPECT)
		page->render_block.expects--;
	vm_heap_remove_root(page->heap, (struct vm_cell **)&entry->element);
	free(entry->fragment);
	free(entry->decoded);
	free(entry);
}
