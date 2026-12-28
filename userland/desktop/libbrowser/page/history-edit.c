/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The undo and redo of the user's edits, as the keys ask for them.
 *
 * The history itself is the window's, kept by the prelude (editing-undo.js):
 * it names the element whose edit comes next.  Here the page is told of the
 * change to come (beforeinput), the focus goes to that element when another
 * text control or editing host has it, the history takes the edit back or
 * makes it again, and the page hears of the change (input).  The page's
 * listeners may change anything meanwhile, so the history is asked again
 * after each of them.
 */

#include "page/page.h"

static int history_again(struct bind_window *window, struct dom_document *document, int redo, const struct dom_element *element, int *same);
static int history_carry_out(struct page *page, struct bind_window *window, struct dom_document *document, struct dom_element *element, int redo, int script);

/*
 * Undoes (redo 0) or redoes (redo 1) the last edit of the focused document.
 * script says a command asked for it, which is told no beforeinput.
 * *handled says nothing is left for the caller to do with the request.
 */
int
page_history(
	struct page *page,
	int redo,
	int script,
	int *handled)
{
	struct dom_document *document;
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *host;
	int error;

	/* The history of the window whose document has the focus. */
	*handled = 0;
	document = page_focused_document(page);
	window = page_input_window(page, &document->node);
	if (window == NULL)
		return 0;

	/* The edits of an editing host are not recorded yet, so its undo is left alone. */
	host = page_editing_host(page);
	if (host != NULL)
		return 0;

	/* What an input method composes becomes an edit of its own first. */
	element = page_focused_element(page);
	error = page_compose_commit(page, element);
	if (error != 0)
		return error;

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
	error = history_carry_out(page, window, document, element, redo, script);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the edit is undone or redone, or the page refused it. */
	return 0;
}

/* Asks whether the history still names the same element after the page's listeners ran. */
static int
history_again(
	struct bind_window *window,
	struct dom_document *document,
	int redo,
	const struct dom_element *element,
	int *same)
{
	struct dom_element *next;
	int error;

	/* The element the next edit is of now. */
	next = NULL;
	error = bind_undo_next(window, document, redo, &next);
	if (error != 0)
		return error;
	*same = 0;
	if (next == element)
		*same = 1;

	/* Succeeded: the answer is given. */
	return 0;
}

/* Tells the page, moves the focus and makes the change of one edit of element, which the caller keeps alive. */
static int
history_carry_out(
	struct page *page,
	struct bind_window *window,
	struct dom_document *document,
	struct dom_element *element,
	int redo,
	int script)
{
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
		error = history_again(window, document, redo, element, &same);
		if (error != 0 || !same)
			return error;
	}

	/* A control that takes no typing now (read-only, disabled) is not given the focus. */
	takes = 1;
	if (element->control != NULL)
		takes = page_control_types(element);

	/* The focus goes to the element from another text control or editing host; from anything else it stays. */
	editable = page_control_editable(page);
	host = page_editing_host(page);
	if (takes && ((editable != NULL && editable != element) || host != NULL)) {
		error = page_focus_host(page, element, BIND_FOCUS_SCRIPT);
		if (error != 0)
			return error;
		error = history_again(window, document, redo, element, &same);
		if (error != 0 || !same)
			return error;
	}

	/* The history takes the edit back, or makes it again. */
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
