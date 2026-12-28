/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The undo and redo of the user's edits, as the keys and the commands of
 * execCommand ask for them.
 *
 * The keys ask for the focused document's history; execCommand asks for its
 * own document's, and is told no beforeinput.
 *
 * The history itself is the window's, kept by the prelude (editing-undo.js):
 * it names the element whose edit comes next.  Here the page is told of the
 * change to come (beforeinput), the focus goes to that element when another
 * text control or editing host has it, the history takes the edit back or
 * makes it again, and the page hears of the change (input).  The page's
 * listeners may change anything meanwhile, so the history is asked again
 * after each of them.
 *
 * The document is kept alive from start to end, and its window is looked up
 * again before each use: a listener may take away the iframe the document is
 * shown in, or move the element out of the document, and a window nothing
 * reaches any longer is freed by the collector.
 */

#include "page/page.h"

static int history_of_document(struct page *page, struct dom_document *document, int redo, int script, int *handled);
static struct bind_window *history_window(struct page *page, struct dom_document *document);
static int history_again(struct page *page, struct dom_document *document, int redo, const struct dom_element *element, int *same);
static int history_carry_out(struct page *page, struct dom_document *document, struct dom_element *element, int redo, int script);

/*
 * Undoes (redo 0) or redoes (redo 1) the last edit of a document, the
 * focused one when document is NULL.  script says a command asked for it,
 * which is told no beforeinput.  *handled says nothing is left for the caller
 * to do with the request; a command with nothing to undo leaves it 0.
 */
int
page_history(
	struct page *page,
	struct dom_document *document,
	int redo,
	int script,
	int *handled)
{
	int error;

	/* The document's history, kept alive across the page's listeners; the keys ask for the focused one. */
	*handled = 0;
	if (document == NULL)
		document = page_focused_document(page);
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&document);
	if (error != 0)
		return error;
	error = history_of_document(page, document, redo, script, handled);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&document);
	if (error != 0)
		return error;

	/* Succeeded: the edit is undone or redone, or nothing is. */
	return 0;
}

/* Whether a command can undo (redo 1: redo) an edit of a document the page shows. */
int
page_history_enabled(
	struct page *page,
	struct dom_document *document,
	int redo)
{
	struct bind_window *window;
	struct dom_element *element;
	int host_newest;
	int error;

	/* A document without a window has no history. */
	window = history_window(page, document);
	if (window == NULL)
		return 0;

	/* The edits of an editing host are not recorded yet: nothing while one of them is the newest. */
	host_newest = bind_undo_host_newest(window);
	if (host_newest)
		return 0;

	/* The element whose edit comes next, if any. */
	element = NULL;
	error = bind_undo_next(window, document, redo, &element);
	if (error != 0 || element == NULL)
		return 0;

	/* There is an edit to take back, or to make again. */
	return 1;
}

/* Undoes or redoes the last edit of a document the caller keeps alive (page_history). */
static int
history_of_document(
	struct page *page,
	struct dom_document *document,
	int redo,
	int script,
	int *handled)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *host;
	int host_newest;
	int error;

	/* A document without a window has no history. */
	window = history_window(page, document);
	if (window == NULL)
		return 0;

	/*
	 * The edits of an editing host are not recorded yet: the keys leave the
	 * undo alone while such a host has the focus, and a command below, while
	 * an edit of one is the newest.
	 */
	host = page_editing_host(page);
	if (!script && host != NULL && host->node.document == document)
		return 0;

	/* What an input method composes becomes an edit of its own first. */
	element = page_focused_element(page);
	error = page_compose_commit(page, element);
	if (error != 0)
		return error;

	/* A listener of the composition's end may have taken the document away. */
	window = history_window(page, document);
	if (window == NULL) {
		*handled = 1;
		return 0;
	}

	/* A command takes back no edit made before the newest one of a host, which it cannot take back. */
	host_newest = bind_undo_host_newest(window);
	if (script && host_newest)
		return 0;

	/* The element whose edit comes next; none is nothing to do, and a key has had its say. */
	element = NULL;
	error = bind_undo_next(window, document, redo, &element);
	if (error != 0)
		return error;
	if (element == NULL) {
		if (!script)
			*handled = 1;
		return 0;
	}

	/* The element is kept alive across the page's listeners. */
	*handled = 1;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = history_carry_out(page, document, element, redo, script);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the edit is undone or redone, or the page refused it. */
	return 0;
}

/* The window of a document the page still shows (NULL: the document is gone from the page, or has none). */
static struct bind_window *
history_window(
	struct page *page,
	struct dom_document *document)
{
	struct bind_window *window;
	int shown;

	/* A frame's document whose iframe is gone is not shown: its history is left as it is. */
	(void)page_frame_owner(page, document, &shown);
	if (!shown)
		return NULL;

	/* Looked up anew each time, as the page's listeners run between two uses. */
	window = page_input_window(page, &document->node);
	return window;
}

/* Asks whether the history still names the same element after the page's listeners ran. */
static int
history_again(
	struct page *page,
	struct dom_document *document,
	int redo,
	const struct dom_element *element,
	int *same)
{
	struct bind_window *window;
	struct dom_element *next;
	int error;

	/* A document the page shows no longer names none. */
	*same = 0;
	window = history_window(page, document);
	if (window == NULL)
		return 0;

	/* The element the next edit is of now. */
	next = NULL;
	error = bind_undo_next(window, document, redo, &next);
	if (error != 0)
		return error;
	if (next == element)
		*same = 1;

	/* Succeeded: the answer is given. */
	return 0;
}

/* Tells the page, moves the focus and makes the change of one edit of element, which the caller keeps alive. */
static int
history_carry_out(
	struct page *page,
	struct dom_document *document,
	struct dom_element *element,
	int redo,
	int script)
{
	struct bind_window *window;
	struct dom_element *editable;
	struct dom_element *host;
	const char *input_type;
	int canceled;
	int connected;
	int restored;
	int takes;
	int same;
	int error;

	/* What the change is called. */
	input_type = "historyUndo";
	if (redo)
		input_type = "historyRedo";

	/* The page hears of the change to come and can refuse it, for the person's own request. */
	if (!script) {
		error = page_control_history_before(page, element, input_type, &canceled);
		if (error != 0)
			return error;
		if (canceled)
			return 0;
		error = history_again(page, document, redo, element, &same);
		if (error != 0 || !same)
			return error;
	}

	/* A control that takes no typing now (read-only, disabled) is not given the focus. */
	takes = 1;
	if (element->control != NULL)
		takes = page_control_types(element);

	/*
	 * The focus goes to the element from another text control or editing host of the same document; from anything else,
	 * and from another document's (a command asked from outside the frame that has the focus), it stays.
	 */
	editable = page_control_editable(page);
	if (editable != NULL && (editable == element || editable->node.document != document))
		editable = NULL;
	host = page_editing_host(page);
	if (host != NULL && host->node.document != document)
		host = NULL;
	if (takes && (editable != NULL || host != NULL)) {
		error = page_focus_host(page, element, BIND_FOCUS_SCRIPT);
		if (error != 0)
			return error;
		error = history_again(page, document, redo, element, &same);
		if (error != 0 || !same)
			return error;
	}

	/* The history takes the edit back, or makes it again. */
	window = history_window(page, document);
	if (window == NULL)
		return 0;
	error = bind_undo_apply(window, element, redo, &restored);
	if (error != 0 || !restored)
		return error;

	/* The page hears of the change, while the element is still in the document. */
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;
	error = page_control_history_input(page, element, input_type);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the change. */
	return 0;
}
