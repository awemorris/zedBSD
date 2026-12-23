/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard of a page: a copy, a cut, a paste and a select-all, of the
 * focused text control or of the page's selection.
 *
 * The person's commands come from the view (page_clipboard_command, and
 * page_clipboard_paste with the text the program read), a script's from
 * the binding (page_clipboard_calls), which has made its checks and never
 * asks for a paste.  Each goes to the document with the focus alone: the
 * page fires no event in another frame, and tells none that there was one.
 * A password is neither copied nor cut, and its page hears of neither.  What
 * the person cuts leaves the control once the program has it
 * (page_clipboard_cut_finish); a script's cut, which cannot wait, at once.
 */

#include "page/page.h"
#include "bind/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What a press was on: the element, a root of the page's heap (NULL: none, and no root). */
struct page_press_mark {
	struct dom_node *node;
};

static int clipboard_run(struct page *page, struct bind_window *window, int command, int script, int *done);
static int clipboard_take(struct page *page, struct dom_element *element, int command, int script, int *done);
static int clipboard_put(struct page *page, const struct wb_units *text, int writer);
static int clipboard_selects(struct dom_element *element, const char *text, size_t length, int *same);
static struct dom_element *clipboard_control(struct page *page, const struct dom_document *document);
static int clipboard_focused(void *context, struct bind_window *window);
static int clipboard_write(void *context, struct bind_window *window, const uint16_t *text, size_t length, uint64_t *id);
static void clipboard_forget(void *context, uint64_t id);
static int clipboard_script_command(void *context, struct bind_window *window, int command, int *done);
static int clipboard_selected(void *context, struct bind_window *window, int cut);

/* What a window's scripts may ask (its context is the page). */
const struct bind_clipboard_calls page_clipboard_calls = {
	clipboard_focused,
	clipboard_write,
	clipboard_forget,
	clipboard_script_command,
	clipboard_selected
};

/* Gives a page the program's clipboard, with its context (NULL: the page has none). */
void
page_set_clipboard(
	struct page *page,
	const struct page_clipboard_host *host,
	void *context)
{
	page->clipboard = host;
	page->clipboard_context = context;
}

/* Carries out the person's copy, cut or select-all in the document with the focus. */
int
page_clipboard_command(
	struct page *page,
	int command)
{
	struct dom_document *document;
	int done;
	int error;

	/* The focused document's window; one without scripts has it too. */
	document = page_focused_document(page);
	if (document->view == NULL)
		return 0;
	error = clipboard_run(page, document->view, command, 0, &done);
	if (error != 0)
		return error;

	/* Succeeded: the command is carried out, or the page canceled it. */
	return 0;
}

/* Tells whether a paste now would reach anybody: a control with the focus that takes typing, or a listener of the paste event there. */
int
page_clipboard_wants_paste(
	struct page *page,
	int *wanted)
{
	struct dom_document *document;
	struct dom_element *element;
	int types;
	int error;

	/* A control takes the text itself. */
	*wanted = 1;
	document = page_focused_document(page);
	element = clipboard_control(page, document);
	if (element != NULL) {
		types = page_control_types(element);
		if (types)
			return 0;
	}

	/* Somebody hears the event. */
	*wanted = 0;
	if (document->view == NULL)
		return 0;
	error = bind_clipboard_wants_paste(document->view, element != NULL ? &element->node : NULL, wanted);
	if (error != 0)
		return error;

	/* Succeeded: *wanted says whether the program is to be asked. */
	return 0;
}

/* Notes the document with the focus: the one a paste the person asked for is for. */
int
page_clipboard_expect(
	struct page *page)
{
	int error;

	/* One paste at a time. */
	page_clipboard_drop(page);
	page->clipboard_document = page_focused_document(page);
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&page->clipboard_document);
	if (error != 0) {
		page->clipboard_document = NULL;
		return error;
	}

	/* Succeeded: the document lasts until the paste. */
	return 0;
}

/* Forgets the document a paste was for, and the control a cut was of. */
void
page_clipboard_drop(
	struct page *page)
{
	/* The document. */
	if (page->clipboard_document != NULL) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&page->clipboard_document);
		page->clipboard_document = NULL;
	}

	/* The control. */
	if (page->clipboard_cut != NULL) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&page->clipboard_cut);
		page->clipboard_cut = NULL;
	}
}

/* Pastes the text the program read, when the document it was asked for has the focus still. */
int
page_clipboard_paste(
	struct page *page,
	const struct wb_units *text)
{
	struct dom_document *document;
	const struct dom_document *focused;
	struct dom_element *element;
	struct wb_units written_text;
	int written;
	int handled;
	int error;

	/* The focus left the document, or it is gone: nobody is told. */
	document = page->clipboard_document;
	page_clipboard_drop(page);
	focused = page_focused_document(page);
	if (document == NULL || focused != document || document->view == NULL)
		return 0;

	/* The paste event, at the focused control or at the page's selection. */
	element = clipboard_control(page, document);
	wb_units_init(&written_text);
	error = bind_clipboard_fire(document->view, element != NULL ? &element->node : NULL, BIND_CLIPBOARD_PASTE, text, &written_text, &written, &handled);
	wb_units_release(&written_text);
	if (error != 0)
		return error;
	if (handled || text == NULL)
		return 0;

	/* The text goes into the control with the focus now. */
	focused = page_focused_document(page);
	if (focused != document)
		return 0;
	error = page_control_paste(page, document, text);
	if (error != 0)
		return error;

	/* Succeeded: the text is pasted, or nothing took it. */
	return 0;
}

/*
 * Takes what the person cut out of its control, now that the program has it:
 * only when the control has the focus still, takes typing, and has the same
 * text selected (a page that changed it meanwhile keeps it all, and the
 * clipboard has the text).
 */
int
page_clipboard_cut_finish(
	struct page *page,
	const char *text,
	size_t length)
{
	struct dom_element *element;
	const struct dom_element *focused;
	int types;
	int same;
	int error;

	/* The control the cut was of. */
	element = page->clipboard_cut;
	if (element == NULL)
		return 0;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	page_clipboard_drop(page);

	/* It is as it was, as far as the cut goes. */
	same = 0;
	types = page_control_types(element);
	focused = page_focused_text(page);
	if (types && focused == element)
		error = clipboard_selects(element, text, length, &same);

	/* beforeinput, the text's going, and input. */
	if (error == 0 && same)
		error = page_control_cut(page, element, 0);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the text is out of the control, or left as the page has it now. */
	return 0;
}

/* Notes the element under a point of the document. */
int
page_press_mark(
	struct page *page,
	int x,
	int y,
	struct page_press_mark **mark)
{
	struct page_press_mark *made;
	int error;

	/* The note, which stays in its place: the heap has its address. */
	*mark = NULL;
	made = malloc(sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->node = page_input_element_at(page, x, y, 1);

	/* The element lasts as long as the note, so that no other one can come in its place. */
	if (made->node != NULL) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&made->node);
		if (error != 0) {
			free(made);
			return error;
		}
	}

	/* Succeeded: the caller lets it go. */
	*mark = made;
	return 0;
}

/* Tells whether the element under a point of the document is the one noted (or there is none, as then). */
int
page_press_marked(
	struct page *page,
	const struct page_press_mark *mark,
	int x,
	int y)
{
	const struct dom_node *node;
	const struct dom_node *noted;

	/* What was noted, and what is there now. */
	noted = NULL;
	if (mark != NULL)
		noted = mark->node;
	node = page_input_element_at(page, x, y, 1);
	if (node != noted)
		return 0;
	return 1;
}

/* Lets a note of page_press_mark go. */
void
page_press_mark_free(
	struct page *page,
	struct page_press_mark *mark)
{
	if (mark == NULL)
		return;
	if (mark->node != NULL)
		vm_heap_remove_root(page->heap, (struct vm_cell **)&mark->node);
	free(mark);
}

/* Carries out a copy, a cut or a select-all in a window's document, for the person or for a script; *done is 0 when the program did not take the text. */
static int
clipboard_run(
	struct page *page,
	struct bind_window *window,
	int command,
	int script,
	int *done)
{
	struct dom_document *document;
	struct dom_element *element;
	struct wb_units selected;
	struct wb_units text;
	int writer;
	int written;
	int handled;
	int kept;
	int put;
	int error;

	/* All of the control's value, or of the document. */
	*done = 1;
	document = window->document;
	element = clipboard_control(page, document);
	if (command == BIND_CLIPBOARD_SELECT_ALL && element != NULL) {
		error = page_control_select_all(page, element);
		if (error != 0)
			return error;

		/* Succeeded: the control's text is selected. */
		return 0;
	}

	/* A password's page hears nothing, and nothing is copied. */
	if (element != NULL) {
		error = page_control_selection(element, &selected, &kept);
		wb_units_release(&selected);
		if (error != 0)
			return error;
		if (kept) {
			*done = 0;
			return 0;
		}
	}

	/* The events: the page may put a text of its own there instead. */
	wb_units_init(&text);
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = bind_clipboard_fire(window, element != NULL ? &element->node : NULL, command, NULL, &text, &written, &handled);
	if (error == 0 && written) {
		writer = PAGE_CLIPBOARD_PERSON;
		if (script)
			writer = PAGE_CLIPBOARD_SCRIPT;
		put = clipboard_put(page, &text, writer);
		if (put != 0)
			*done = 0;
	}
	wb_units_release(&text);

	/* The control's own copy or cut. */
	if (error == 0 && !handled && element != NULL)
		error = clipboard_take(page, element, command, script, done);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the command is carried out, or the page canceled it. */
	return 0;
}

/* Copies or cuts what is selected in a control, after its listeners ran: the program gets it, and a cut takes it out, the person's once the program has it. */
static int
clipboard_take(
	struct page *page,
	struct dom_element *element,
	int command,
	int script,
	int *done)
{
	struct wb_units selected;
	int writer;
	int types;
	int kept;
	int put;
	int error;

	/* A control that takes no typing keeps its text. */
	types = page_control_types(element);
	if (command == BIND_CLIPBOARD_CUT && !types)
		return 0;

	/* What is selected; nothing is no copy (a listener may have made a password of it). */
	error = page_control_selection(element, &selected, &kept);
	if (error != 0 || kept || selected.length == 0) {
		wb_units_release(&selected);
		return error;
	}

	/* The person's cut waits for the answer, with its control kept. */
	writer = PAGE_CLIPBOARD_PERSON;
	if (script)
		writer = PAGE_CLIPBOARD_SCRIPT;
	if (command == BIND_CLIPBOARD_CUT && !script) {
		writer = PAGE_CLIPBOARD_CUT;
		page_clipboard_drop(page);
		page->clipboard_cut = element;
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&page->clipboard_cut);
		if (error != 0) {
			page->clipboard_cut = NULL;
			wb_units_release(&selected);
			return error;
		}
	}

	/* The program's clipboard; one that does not take it leaves the control as it is. */
	put = clipboard_put(page, &selected, writer);
	wb_units_release(&selected);
	if (put != 0) {
		*done = 0;
		if (writer == PAGE_CLIPBOARD_CUT)
			page_clipboard_drop(page);
		return 0;
	}

	/* A script's cut cannot wait: its execCommand returns with the text gone. */
	if (command == BIND_CLIPBOARD_CUT && script) {
		error = page_control_cut(page, element, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is on its way. */
	return 0;
}

/* Puts a text on the program's clipboard, for a writer other than PAGE_CLIPBOARD_PROMISE; reports why it did not begin, which is no error of the page's. */
static int
clipboard_put(
	struct page *page,
	const struct wb_units *text,
	int writer)
{
	uint64_t id;
	int error;

	/* A page without a clipboard: one of a frame of another agent. */
	if (page->clipboard == NULL)
		return ENOTSUP;
	error = page->clipboard->write(page->clipboard_context, page, writer, NULL, text->data, text->length, &id);
	if (error != 0)
		return error;

	/* Succeeded: the program has it, or answers later. */
	return 0;
}

/* Tells whether the text selected in a control is a text given as UTF-8, as the clipboard got it. */
static int
clipboard_selects(
	struct dom_element *element,
	const char *text,
	size_t length,
	int *same)
{
	struct wb_units selected;
	struct wb_buffer bytes;
	int differs;
	int kept;
	int error;

	/* The selection, made into the bytes of a write. */
	*same = 0;
	wb_buffer_init(&bytes);
	error = page_control_selection(element, &selected, &kept);
	if (error == 0 && !kept)
		error = wb_units_to_utf8(selected.data, selected.length, &bytes);

	/* The bytes, all of them. */
	if (error == 0 && !kept && length != 0 && bytes.length == length) {
		differs = memcmp(wb_buffer_string(&bytes), text, length);
		if (differs == 0)
			*same = 1;
	}
	wb_units_release(&selected);
	wb_buffer_release(&bytes);
	if (error != 0)
		return error;

	/* Succeeded: *same says whether it is. */
	return 0;
}

/* The focused text control, when it is of a document (NULL otherwise). */
static struct dom_element *
clipboard_control(
	struct page *page,
	const struct dom_document *document)
{
	struct dom_element *element;

	element = page_focused_text(page);
	if (element == NULL || element->node.document != document)
		return NULL;
	return element;
}

/* Tells whether a window's document, or one of a frame in it, has the focus of the program's window. */
static int
clipboard_focused(
	void *context,
	struct bind_window *window)
{
	struct page *page;
	struct dom_document *document;
	struct dom_element *owner;
	int shown;
	int depth;

	/* The program's window first. */
	page = context;
	if (!page->window_focused)
		return 0;

	/* From the focused document up to the page's own. */
	document = page_focused_document(page);
	for (depth = 0; document != NULL && depth < PAGE_FRAME_DEPTH; depth++) {
		if (document == window->document)
			return 1;
		owner = page_frame_owner(page, document, &shown);
		if (owner == NULL)
			break;
		document = owner->node.document;
	}
	return 0;
}

/* Puts a text a window's script writes on the program's clipboard; the answer comes to bind_clipboard_written. */
static int
clipboard_write(
	void *context,
	struct bind_window *window,
	const uint16_t *text,
	size_t length,
	uint64_t *id)
{
	struct page *page;
	int error;

	/* A page without a clipboard. */
	page = context;
	if (page->clipboard == NULL)
		return ENOTSUP;
	error = page->clipboard->write(page->clipboard_context, page, PAGE_CLIPBOARD_PROMISE, window, text, length, id);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes, or came. */
	return 0;
}

/* A window that waits for a write goes: its answer is nobody's. */
static void
clipboard_forget(
	void *context,
	uint64_t id)
{
	struct page *page;

	page = context;
	if (page->clipboard != NULL)
		page->clipboard->forget(page->clipboard_context, id);
}

/* Carries out a script's copy, cut or select-all; *done is 0 when the program did not take the text. */
static int
clipboard_script_command(
	void *context,
	struct bind_window *window,
	int command,
	int *done)
{
	int error;

	/* The person's command, but for the events that ask and the wait. */
	error = clipboard_run(context, window, command, 1, done);
	if (error != 0)
		return error;

	/* Succeeded: the command is carried out, or the page canceled it. */
	return 0;
}

/* Tells whether the focused control has a selection a copy (or a cut) takes. */
static int
clipboard_selected(
	void *context,
	struct bind_window *window,
	int cut)
{
	struct dom_element *element;
	struct dom_control *control;
	int kind;
	int types;

	/* The control, which gives a password to nobody. */
	element = clipboard_control(context, window->document);
	if (element == NULL)
		return 0;
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_PASSWORD)
		return 0;

	/* What it has selected, and whether a cut may take it. */
	types = page_control_types(element);
	if (cut && !types)
		return 0;
	control = dom_control_of(element);
	return control != NULL && control->caret != control->anchor;
}
