/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An input method in an editing host (an element contenteditable makes
 * editable).  The focused editing host takes the input method's text, or
 * the body of the focused document when it is a host and nothing has the
 * focus (an iframe's body editor).  A form control keeps its own text
 * (form.c).
 *
 * The page hears of what is composed and committed: a keydown of keyCode
 * 229 ("Process") and its keyup around it, compositionstart,
 * compositionupdate, at a commit beforeinput, textInput and
 * compositionend.  The DOM is not changed, so no input fires: a page that
 * draws its own text, as the large editors do, reads these events.  The
 * composition ends once, with the text last told, when the focus leaves
 * the host, the view loses the focus, the page is put away or the host
 * stops being editable; a host taken out of the document, or one in a
 * document no longer shown, hears nothing.
 */

#include "page/page.h"

#include <errno.h>
#include <string.h>

static struct dom_element *editing_body(const struct dom_document *document);
static int editing_takes(struct page *page, const struct dom_element *host);
static int editing_reachable(struct page *page, const struct dom_element *host);
static int editing_units(const char *text, int lines, struct wb_units *units);
static int editing_key(struct page *page, const char *type);
static int editing_compose(struct page *page, struct dom_element *host, const struct wb_units *composed);
static int editing_commit(struct page *page, struct dom_element *host, const struct wb_units *committed);
static int editing_told(struct page *page, struct dom_element *host, const struct wb_units *text);
static int editing_before(struct page *page, struct dom_element *host, const struct wb_units *text, int composing, int *canceled);
static const struct layout_box *editing_box_lookup(void *context, const struct dom_node *node);

/*
 * Finds the editing host that takes an input method's text: the focused
 * element, or the body of the focused document when nothing has the focus;
 * NULL when that is no editing host.
 */
struct dom_element *
page_editing_host(
	struct page *page)
{
	struct dom_element *element;
	struct dom_document *document;
	int kind;
	int host;

	/* The focused element, or the body of the document that has the focus. */
	element = page_focused_element(page);
	if (element == NULL) {
		document = page_focused_document(page);
		element = editing_body(document);
	}
	if (element == NULL)
		return NULL;

	/* A form control keeps its own text. */
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_NONE)
		return NULL;

	/* Only an editing host takes it. */
	host = dom_element_editing_host(element);
	if (!host)
		return NULL;

	/* The host. */
	return element;
}

/*
 * Tells the page the text an input method composes in the focused editing
 * host (an empty text ends the composition); nothing without a host.
 */
int
page_editing_compose(
	struct page *page,
	const char *text)
{
	struct dom_element *host;
	struct wb_units composed;
	int differs;
	int same;
	int error;

	/* Only an editing host composes. */
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The text as UTF-16, on one line. */
	error = editing_units(text, 0, &composed);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}

	/* Nothing composed and nothing to compose is no key at all, and neither is a text told already (only its cursor moved). */
	same = 0;
	if (page->editing.composing && composed.length == page->editing.composed.length) {
		differs = 0;
		if (composed.length != 0)
			differs = memcmp(composed.data, page->editing.composed.data, composed.length * sizeof(uint16_t));
		if (differs == 0)
			same = 1;
	}
	if (same || (composed.length == 0 && !page->editing.composing)) {
		wb_units_release(&composed);
		return 0;
	}

	/* The key, then the composition, while the host is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}
	error = editing_key(page, "keydown");
	if (error == 0)
		error = editing_compose(page, host, &composed);
	if (error == 0)
		error = editing_key(page, "keyup");
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	wb_units_release(&composed);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/*
 * Commits an input method's text to the focused editing host: the page
 * hears of it, and of the end of a composition; nothing without a host.
 */
int
page_editing_commit(
	struct page *page,
	const char *text)
{
	struct dom_element *host;
	struct wb_units committed;
	int error;

	/* Only an editing host takes the text. */
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The text as UTF-16, with its line breaks. */
	error = editing_units(text, 1, &committed);
	if (error != 0) {
		wb_units_release(&committed);
		return error;
	}

	/* The key, then the text, while the host is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0) {
		wb_units_release(&committed);
		return error;
	}
	error = editing_key(page, "keydown");
	if (error == 0)
		error = editing_commit(page, host, &committed);
	if (error == 0)
		error = editing_key(page, "keyup");
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	wb_units_release(&committed);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/*
 * Ends the composition in an editing host, with the text it was last told
 * of; how says who ends it (PAGE_EDITING_*).  Nothing when none is
 * composed.
 */
int
page_editing_end(
	struct page *page,
	int how)
{
	struct dom_element *host;
	struct dom_element *now;
	struct wb_units text;
	uint32_t session;
	int reachable;
	int error;

	/* Told once. */
	if (!page->editing.composing)
		return 0;
	host = page->editing.host;
	page->editing.composing = 0;
	page->editing.host = NULL;

	/* A composition the page ends itself is one the input method must drop too. */
	if (how != PAGE_EDITING_OVER)
		page->document->compose_session++;

	/* A host that hears nothing (gone, or in a document no longer shown). */
	reachable = editing_reachable(page, host);
	if (how == PAGE_EDITING_DROP || !reachable) {
		wb_units_clear(&page->editing.composed);
		return 0;
	}

	/* The text, the caller's own as a listener may start another composition. */
	wb_units_init(&text);
	error = wb_units_append(&text, page->editing.composed.data, page->editing.composed.length);
	if (error != 0) {
		wb_units_release(&text);
		return error;
	}

	/* compositionend, while the host is kept alive across the page's listeners. */
	session = page->document->compose_session;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0) {
		wb_units_release(&text);
		return error;
	}
	error = bind_fire_composition_event(page_input_window(page, &host->node), &host->node, "compositionend", text.data, text.length);
	wb_units_release(&text);

	/*
	 * A listener of an input method's own end that moved the focus away and
	 * back to the host (a blur and a focus of it) leaves the session as it
	 * was: a new session would make the program start the input method
	 * again for the field it is in.
	 */
	now = NULL;
	if (error == 0 && how == PAGE_EDITING_OVER && !page->editing.composing)
		now = page_editing_host(page);
	if (now == host)
		page->document->compose_session = session;

	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the end. */
	return 0;
}

/*
 * Finds where an editing host's caret is, for an input method's candidates:
 * the host's start, in the page's layout units (an iframe's document placed
 * on the page), as the last layout made has it.  Returns 1 when an editing
 * host takes text, with *placed when rect was found, else 0.  Nothing is
 * laid out.
 */
int
page_editing_caret(
	struct page *page,
	struct layout_rect *rect,
	int *placed)
{
	struct dom_element *host;
	struct layout_tree *tree;
	struct layout_finder find;
	layout_unit left;
	layout_unit top;
	int found;

	/* Only an editing host has one. */
	*placed = 0;
	memset(rect, 0, sizeof(*rect));
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The layout of its document. */
	found = page_frame_tree(page, host->node.document, &tree, &left, &top);
	if (!found)
		return 1;

	/* The place before its first content. */
	find.lookup = editing_box_lookup;
	find.context = tree;
	found = layout_caret_rect(tree, &find, &host->node, 0, rect);
	if (!found)
		return 1;

	/* On the page. */
	rect->x += left;
	rect->y += top;
	*placed = 1;

	/* Succeeded: an editing host, with its caret. */
	return 1;
}

/* Finds a document's body element (NULL when it has none). */
static struct dom_element *
editing_body(
	const struct dom_document *document)
{
	struct dom_node *root;
	struct dom_node *child;
	int is_body;

	/* The root element. */
	for (root = document->node.first_child; root != NULL; root = root->next) {
		if (root->type == DOM_ELEMENT)
			break;
	}
	if (root == NULL)
		return NULL;

	/* Its body child. */
	for (child = root->first_child; child != NULL; child = child->next) {
		is_body = dom_element_is(child, DOM_NS_HTML, DOM_TAG_BODY);
		if (is_body)
			return (struct dom_element *)child;
	}

	/* No body. */
	return NULL;
}

/* Tells whether the input method's text still goes to a host after the page's listeners ran: it is shown, editable and has the focus. */
static int
editing_takes(
	struct page *page,
	const struct dom_element *host)
{
	struct dom_element *now;

	/* The host found now. */
	now = page_editing_host(page);
	if (now != host)
		return 0;

	/* The host takes it still. */
	return 1;
}

/* Tells whether an editing host's window can be told of an event: the element is in its document, which the page shows. */
static int
editing_reachable(
	struct page *page,
	const struct dom_element *host)
{
	int connected;
	int shown;

	/* Still in the document. */
	connected = dom_is_connected(&host->node);
	if (!connected)
		return 0;

	/* The page's own document stays; an iframe's goes with it. */
	if (host->node.document == page->document)
		return 1;
	(void)page_frame_owner(page, host->node.document, &shown);
	return shown;
}

/* Gives UTF-8 text as UTF-16 into units, which it initializes (the caller releases it on either outcome); without its line breaks unless lines says so. */
static int
editing_units(
	const char *text,
	int lines,
	struct wb_units *units)
{
	size_t length;
	size_t index;
	size_t kept;
	int error;

	/* The text. */
	wb_units_init(units);
	length = strlen(text);
	error = wb_utf8_to_units((const unsigned char *)text, length, units);
	if (error != 0)
		return error;
	if (lines)
		return 0;

	/* Without its line breaks. */
	kept = 0;
	for (index = 0; index < units->length; index++) {
		if (units->data[index] == 0x0aU || units->data[index] == 0x0dU)
			continue;
		units->data[kept] = units->data[index];
		kept++;
	}
	units->length = kept;

	/* Succeeded: the text is in units. */
	return 0;
}

/* Tells the page of the key an input method takes (keydown or keyup of keyCode 229), at what has the keys now. */
static int
editing_key(
	struct page *page,
	const char *type)
{
	struct bind_key key;
	int canceled;
	int error;

	/* The key named "Process", which types nothing of its own. */
	memset(&key, 0, sizeof(key));
	key.key = "Process";
	key.code = "";
	error = page_key_event(page, type, &key, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the key. */
	return 0;
}

/* Carries out the composition of a text in a host, between the key's events (page_editing_compose). */
static int
editing_compose(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *composed)
{
	int takes;
	int error;

	/* A listener of the keydown may have taken the focus or the editing away. */
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* No text ends the composing: the page hears that it is empty, and that it ended. */
	if (composed->length == 0) {
		if (!page->editing.composing)
			return 0;
		error = editing_told(page, host, composed);
		if (error != 0)
			return error;
		error = page_editing_end(page, PAGE_EDITING_OVER);
		if (error != 0)
			return error;
		return 0;
	}

	/* The first text starts a composition; from now on the page is owed its end. */
	if (!page->editing.composing) {
		page->editing.composing = 1;
		page->editing.host = host;
		wb_units_clear(&page->editing.composed);
		error = bind_fire_composition_event(page_input_window(page, &host->node), &host->node, "compositionstart", NULL, 0);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
	}

	/* The text composed now. */
	error = editing_told(page, host, composed);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the composition. */
	return 0;
}

/* Carries out the commit of a text to a host, between the key's events (page_editing_commit). */
static int
editing_commit(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *committed)
{
	struct bind_window *window;
	int composing;
	int canceled;
	int skipped;
	int takes;
	int error;

	/* A listener of the keydown may have taken the focus or the editing away. */
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* The last text of a composition is told as composed, unchanged or not, as in Chromium. */
	composing = page->editing.composing;
	if (composing) {
		error = editing_told(page, host, committed);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
	}

	/* beforeinput, which a text committed outside a composition can cancel. */
	error = editing_before(page, host, committed, composing, &canceled);
	if (error != 0)
		return error;
	takes = editing_takes(page, host);
	if (!takes || (composing && !page->editing.composing))
		return 0;

	/* textInput, unless the edit was canceled. */
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "textInput");
	if (!skipped && !canceled) {
		error = bind_fire_text_event(window, &host->node, committed->data, committed->length, &canceled);
		if (error != 0)
			return error;
	}

	/* The composition is over (nothing when it already is, or none was). */
	error = page_editing_end(page, PAGE_EDITING_OVER);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/* Tells the page the text an input method composes in a host now, which compositionend tells again. */
static int
editing_told(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text)
{
	struct bind_window *window;
	int skipped;
	int error;

	/* The text is kept. */
	wb_units_clear(&page->editing.composed);
	error = wb_units_append(&page->editing.composed, text->data, text->length);
	if (error != 0)
		return error;

	/* The event, when somebody hears it. */
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "compositionupdate");
	if (skipped)
		return 0;
	error = bind_fire_composition_event(window, &host->node, "compositionupdate", text->data, text->length);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/* Fires the beforeinput of a committed text at a host; *canceled says that a listener canceled it (one of a composition cannot be). */
static int
editing_before(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int composing,
	int *canceled)
{
	struct bind_input input;
	struct bind_window *window;
	int skipped;
	int error;

	/* Nobody to hear it is nobody to cancel it. */
	*canceled = 0;
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "beforeinput");
	if (skipped)
		return 0;

	/* The edit. */
	memset(&input, 0, sizeof(input));
	input.type = "beforeinput";
	input.input_type = "insertText";
	if (composing)
		input.input_type = "insertCompositionText";
	input.data = text->data;
	input.length = text->length;
	input.composing = composing;
	input.cancelable = !composing;

	/* The event. */
	error = bind_fire_input_event(window, &host->node, &input, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the edit to come. */
	return 0;
}

/* Finds a node's first box in a layout tree for the caret (a layout_box_lookup whose context is the tree). */
static const struct layout_box *
editing_box_lookup(
	void *context,
	const struct dom_node *node)
{
	const struct layout_box *box;

	/* The tree's first box of the node. */
	box = layout_box_of(context, node);

	/* The box, or none. */
	return box;
}
