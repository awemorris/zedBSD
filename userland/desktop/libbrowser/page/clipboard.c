/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The clipboard of a page: a copy, a cut, a paste and a select-all, of the
 * focused text control or editing host, or of the page's selection.
 *
 * The person's commands come from the view (page_clipboard_command, and
 * page_clipboard_paste with the forms the program read), a script's from
 * the binding (page_clipboard_calls), which has made its checks; a script's
 * read is handed to the program's clipboard, which asks the person.  Each goes to the document with the focus alone: the
 * page fires no event in another frame, and tells none that there was one.
 * A password is neither copied nor cut, and its page hears of neither.  What
 * the person cuts leaves the control once the program has it
 * (page_clipboard_cut_finish); a script's cut, which cannot wait, at once.
 */

#include "page/page.h"
#include "bind/internal.h"
#include "pdf/pdf-view.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What a press was on: the element, a root of the page's heap (NULL: none, and no root). */
struct page_press_mark {
	struct dom_node *node;
};

static int clipboard_run(struct page *page, struct bind_window *window, int command, int script, const struct wb_units *value, int *done);
static int clipboard_take(struct page *page, struct dom_element *element, int command, int script, int *done);
static int clipboard_take_editing(struct page *page, struct dom_element *host, int script, int *done);
static int clipboard_add_html(struct page *page, struct dom_element *host, struct bind_clipboard_data *copied);
static int clipboard_put(struct page *page, const struct bind_clipboard_data *data, int writer);
static int clipboard_selects(struct dom_element *element, const char *text, size_t length, int *same);
static int clipboard_editing_selects(struct page *page, struct dom_element *host, const struct dom_node *cut_start, uint32_t cut_start_offset, const struct dom_node *cut_end, uint32_t cut_end_offset, const char *text, size_t length, int *same);
static struct dom_element *clipboard_control(struct page *page, const struct dom_document *document);
static struct dom_element *clipboard_editing_host(struct page *page, const struct dom_document *document);
static int clipboard_focused(void *context, struct bind_window *window);
static int clipboard_write(void *context, struct bind_window *window, const struct bind_clipboard_data *data, uint64_t *id);
static void clipboard_forget(void *context, uint64_t id);
static int clipboard_read(void *context, struct bind_window *window, int all, uint64_t *id);
static int clipboard_read_state(void *context, struct bind_window *window);
static int clipboard_script_command(void *context, struct bind_window *window, int command, const struct wb_units *value, int *done);
static int clipboard_selected(void *context, struct bind_window *window, int command);
static int clipboard_edit_of(int command);
static int clipboard_formats(int command);

/* What a window's scripts may ask (its context is the page). */
const struct bind_clipboard_calls page_clipboard_calls = {
	clipboard_focused,
	clipboard_write,
	clipboard_forget,
	clipboard_script_command,
	clipboard_selected,
	clipboard_read,
	clipboard_read_state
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
	struct dom_element *element;
	int done;
	int taken;
	int error;

	/* The focused document. */
	document = page_focused_document(page);

	/* A PDF viewer's pages copy and select their own text, unless one of the viewer's fields has the focus. */
	element = clipboard_control(page, document);
	if (document->pdf != NULL && element == NULL) {
		error = page_pdf_command(page, document, command, &taken);
		if (error != 0)
			return error;
		if (taken)
			return 0;
	}

	/* The focused document's window; one without scripts has it too. */
	if (document->view == NULL)
		return 0;
	error = clipboard_run(page, document->view, command, 0, NULL, &done);
	if (error != 0)
		return error;

	/* Succeeded: the command is carried out, or the page canceled it. */
	return 0;
}

/*
 * Puts a plain text the person copied on the program's clipboard, where the
 * page holds it itself (a PDF's text).  Returns 0, or an errno value.
 */
int
page_clipboard_put_text(
	struct page *page,
	const char *text,
	size_t length)
{
	struct bind_clipboard_data copied;
	int error;

	/* The one plain form. */
	bind_clipboard_data_init(&copied);
	error = bind_clipboard_data_add(&copied, bind_clipboard_types[BIND_CLIPBOARD_PLAIN], text, length);
	if (error == 0)
		error = clipboard_put(page, &copied, PAGE_CLIPBOARD_PERSON);
	bind_clipboard_data_release(&copied);
	if (error != 0)
		return error;

	/* Succeeded: the program has it. */
	return 0;
}

/* Tells what a paste now would reach: a listener of the paste event, a control or an editing host with the focus that takes typing, or nobody. */
int
page_clipboard_wants_paste(
	struct page *page,
	int *wanted)
{
	struct dom_document *document;
	struct dom_element *element;
	struct dom_element *host;
	struct dom_node *target;
	int types;
	int heard;
	int error;

	/* Where a paste would go. */
	*wanted = PAGE_CLIPBOARD_WANTS_NOTHING;
	document = page_focused_document(page);
	element = clipboard_control(page, document);

	/* A listener of the paste event reads every type; a page without scripts has no window, so none. */
	heard = 0;
	target = NULL;
	if (element != NULL)
		target = &element->node;

	/* A window's listeners are asked. */
	if (document->view != NULL) {
		error = bind_clipboard_wants_paste(document->view, target, &heard);
		if (error != 0)
			return error;
	}

	/* Somebody hears it. */
	if (heard) {
		*wanted = PAGE_CLIPBOARD_WANTS_ALL;
		return 0;
	}

	/* A control takes the text itself. */
	if (element != NULL) {
		types = page_control_types(element);
		if (types) {
			*wanted = PAGE_CLIPBOARD_WANTS_TEXT;
			return 0;
		}
	}

	/* An editing host takes the text itself; a page without scripts has no editing. */
	if (document->view == NULL)
		return 0;
	host = clipboard_editing_host(page, document);
	if (host != NULL) {
		/* A rich one takes HTML too, so it asks for every form. */
		*wanted = PAGE_CLIPBOARD_WANTS_ALL;
		if (dom_element_editing_plain(host))
			*wanted = PAGE_CLIPBOARD_WANTS_TEXT;
	}

	/* Succeeded: *wanted says what the program is to be asked for. */
	return 0;
}

/*
 * Tells what can be done now with the text of the document with the focus, as
 * the sum of BROWSER_EDIT_* a menu offers: select all always, copy with
 * something selected (a password is neither copied nor cut), cut also where
 * that takes typing, and paste where a paste would reach somebody.  Returns 0,
 * or an errno value.
 */
int
page_menu_edits(
	struct page *page,
	unsigned *edits)
{
	struct dom_document *document;
	struct dom_element *element;
	struct dom_element *host;
	struct dom_control *control;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	int backward;
	int found;
	int kind;
	int selected;
	int typed;
	int wanted;
	int error;

	/* Select All can always be asked for. */
	*edits = BROWSER_EDIT_SELECT_ALL;

	/* The focused document, and the text control with the focus in it. */
	document = page_focused_document(page);
	element = clipboard_control(page, document);

	/* A PDF viewer's pages copy what is selected in them, unless one of the viewer's fields has the focus. */
	if (document->pdf != NULL && element == NULL) {
		selected = pdf_view_selected(document->pdf);
		if (selected)
			*edits |= BROWSER_EDIT_COPY;
		return 0;
	}

	/* What is selected, and whether typing reaches it: a control's own selection, else the document's. */
	selected = 0;
	typed = 0;
	if (element != NULL) {
		control = dom_control_of(element);
		if (control == NULL)
			return ENOMEM;
		kind = dom_control_kind(element);
		if (control->caret != control->anchor && kind != DOM_CONTROL_PASSWORD)
			selected = 1;
		typed = page_control_types(element);
	} else {
		/* A document without a window has no selection to act on. */
		if (document->view == NULL)
			return 0;
		found = bind_selection_points(document->view, &start, &start_offset, &end, &end_offset, &backward);
		if (found && (start != end || start_offset != end_offset))
			selected = 1;
		host = clipboard_editing_host(page, document);
		if (host != NULL)
			typed = 1;
	}

	/* Copy takes what is selected, and Cut takes it out too. */
	if (selected)
		*edits |= BROWSER_EDIT_COPY;
	if (selected && typed)
		*edits |= BROWSER_EDIT_CUT;

	/* Paste needs somebody to take it. */
	error = page_clipboard_wants_paste(page, &wanted);
	if (error != 0)
		return error;
	if (wanted != PAGE_CLIPBOARD_WANTS_NOTHING)
		*edits |= BROWSER_EDIT_PASTE;

	/* Succeeded: *edits says what can be done. */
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

	/* The control or editing host, and any saved editing selection endpoints. */
	if (page->clipboard_cut != NULL) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&page->clipboard_cut);
		page->clipboard_cut = NULL;
	}
	if (page->clipboard_cut_start != NULL) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&page->clipboard_cut_start);
		page->clipboard_cut_start = NULL;
	}
	if (page->clipboard_cut_end != NULL) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&page->clipboard_cut_end);
		page->clipboard_cut_end = NULL;
	}
	page->clipboard_cut_start_offset = 0U;
	page->clipboard_cut_end_offset = 0U;
}

/* Pastes what the program read, when the document it was asked for has the focus still. */
int
page_clipboard_paste(
	struct page *page,
	const struct bind_clipboard_data *data)
{
	struct dom_document *document;
	const struct dom_document *focused;
	struct dom_element *element;
	struct dom_element *host;
	struct dom_node *target;
	const struct browser_clipboard_item *plain;
	struct bind_clipboard_data left;
	struct wb_units text;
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
	target = NULL;
	if (element != NULL)
		target = &element->node;

	/* The event, at which the listeners read what was pasted. */
	error = bind_clipboard_fire(document->view, target, BIND_CLIPBOARD_PASTE, data, &left, &handled);
	bind_clipboard_data_release(&left);
	if (error != 0)
		return error;

	/* A canceled paste, or one with nothing, puts nothing in. */
	if (handled || data == NULL)
		return 0;

	/* The paste goes into the editing host or the control with the focus now. */
	focused = page_focused_document(page);
	if (focused != document)
		return 0;

	/* An editing host takes the forms it can use. */
	host = clipboard_editing_host(page, document);
	if (host != NULL) {
		error = page_editing_paste(page, host, data);
		return error;
	}

	/* A control takes the plain text alone. */
	plain = bind_clipboard_data_find(data, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
	if (plain == NULL)
		return 0;

	/* Its units. */
	wb_units_init(&text);
	error = wb_utf8_to_units(plain->data, plain->length, &text);
	if (error != 0) {
		wb_units_release(&text);
		return error;
	}
	error = page_control_paste(page, document, &text);

	/* The units are done with, whatever became of them. */
	wb_units_release(&text);

	/* A failure is the caller's. */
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
	struct dom_node *cut_start;
	struct dom_node *cut_end;
	uint32_t cut_start_offset;
	uint32_t cut_end_offset;
	const struct dom_element *focused;
	const struct dom_element *host;
	int kind;
	int types;
	int connected;
	int same;
	int error;

	/* The control or editing host the cut was of. */
	element = page->clipboard_cut;
	if (element == NULL)
		return 0;
	cut_start = page->clipboard_cut_start;
	cut_end = page->clipboard_cut_end;
	cut_start_offset = page->clipboard_cut_start_offset;
	cut_end_offset = page->clipboard_cut_end_offset;

	/* Roots the saved nodes locally before dropping the page's pending cut state. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	if (cut_start != NULL) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&cut_start);
		if (error != 0) {
			vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
			return error;
		}
	}
	if (cut_end != NULL) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&cut_end);
		if (error != 0) {
			if (cut_start != NULL)
				vm_heap_remove_root(page->heap, (struct vm_cell **)&cut_start);
			vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
			return error;
		}
	}
	page_clipboard_drop(page);

	/*
	 * Verifies that the target and the selection, its ends and its text, are
	 * unchanged before deleting.  Other changes of the page meanwhile (a timer
	 * of its own, say) do not keep the text the user cut.
	 */
	same = 0;
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_NONE) {
		types = page_control_types(element);
		focused = page_focused_text(page);
		if (types && focused == element)
			error = clipboard_selects(element, text, length, &same);
		if (error == 0 && same)
			error = page_control_cut(page, element, 0);
	} else {
		host = page_editing_host(page);
		connected = dom_is_connected(&element->node);
		if (host == element && connected) {
			error = clipboard_editing_selects(page,
							  element,
							  cut_start,
							  cut_start_offset,
							  cut_end,
							  cut_end_offset,
							  text,
							  length,
							  &same);
		}
		if (error == 0 && same)
			error = page_editing_cut(page, element, 0);
	}

	/* Releases local roots. */
	if (cut_end != NULL)
		vm_heap_remove_root(page->heap, (struct vm_cell **)&cut_end);
	if (cut_start != NULL)
		vm_heap_remove_root(page->heap, (struct vm_cell **)&cut_start);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the text is out of the target, or left as the page has it now. */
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

/* Carries out a copy, cut, select-all, editing, undo or redo command in a window's document; *done is 0 when the command did not run. */
static int
clipboard_run(
	struct page *page,
	struct bind_window *window,
	int command,
	int script,
	const struct wb_units *value,
	int *done)
{
	struct dom_document *document;
	struct dom_element *element;
	struct dom_element *host;
	struct dom_node *target;
	struct wb_units selected;
	struct bind_clipboard_data left;
	int edit;
	int formats;
	int plain;
	int writer;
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

	/* All the options of a list box with the focus, and nothing of the page then. */
	if (command == BIND_CLIPBOARD_SELECT_ALL && page_focused_document(page) == document) {
		error = page_list_select_all(page, &handled);
		if (error != 0 || handled)
			return error;
	}

	/* The undo and redo of the document's edits have their own history, whatever has the focus. */
	if (command == BIND_CLIPBOARD_UNDO || command == BIND_CLIPBOARD_REDO)
		return page_history(page, document, command == BIND_CLIPBOARD_REDO, 1, done);

	/* Script-initiated editing commands bypass clipboard events and work on password fields too. */
	edit = clipboard_edit_of(command);
	formats = clipboard_formats(command);
	if (edit >= 0 ||
	    command == BIND_CLIPBOARD_INSERT_TEXT ||
	    command == BIND_CLIPBOARD_INSERT_HTML) {
		*done = 0;
		if (element != NULL) {
			error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
			if (error != 0)
				return error;
			if (command == BIND_CLIPBOARD_INSERT_TEXT)
				error = page_control_insert_text(page, element, value, done);
			else if (command == BIND_CLIPBOARD_INSERT_HTML)
				error = page_control_insert_html(page, element, value, done);
			else if (command == BIND_CLIPBOARD_PARAGRAPH)
				error = page_control_break(page, element, "insertParagraph", done);
			else if (command == BIND_CLIPBOARD_LINE_BREAK)
				error = page_control_break(page, element, "insertLineBreak", done);
			else if (!formats)
				error = page_control_delete(page, element, command == BIND_CLIPBOARD_FORWARD_DELETE, done);
			vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
			return error;
		}
		host = page_editing_target_host(page, document);
		if (host != NULL) {
			/* A host of plain text has no formatting, and breaks a paragraph as a line. */
			plain = dom_element_editing_plain(host);
			if (plain && formats)
				return 0;
			if (plain && command == BIND_CLIPBOARD_PARAGRAPH)
				edit = BIND_EDIT_LINE_BREAK;
			error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
			if (error != 0)
				return error;
			if (command == BIND_CLIPBOARD_INSERT_TEXT) {
				error = page_editing_exec_insert_text(page, host, value, done);
			} else if (command == BIND_CLIPBOARD_INSERT_HTML) {
				error = page_editing_exec_insert_html(page, host, value, done);
			} else {
				error = page_editing_exec_edit(page, host, edit, done);
			}
			vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
			return error;
		}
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

	/* The control stays while its events run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Where the events go. */
	target = NULL;
	if (element != NULL)
		target = &element->node;

	/* The events: the page may put forms of its own there instead. */
	error = bind_clipboard_fire(window, target, command, NULL, &left, &handled);
	if (error == 0 && left.count != 0) {
		writer = PAGE_CLIPBOARD_PERSON;
		if (script)
			writer = PAGE_CLIPBOARD_SCRIPT;

		/* The program's clipboard, which may not take it. */
		put = clipboard_put(page, &left, writer);
		if (put != 0)
			*done = 0;
	} else if (error == 0 && left.left_out) {
		/* Everything left was too long for the clipboard. */
		*done = 0;
	}

	/* What was left is the program's copy now. */
	bind_clipboard_data_release(&left);

	/* The control's own copy or cut, or an editing host's cut. */
	if (error == 0 && !handled && element != NULL) {
		error = clipboard_take(page, element, command, script, done);
	} else if (error == 0 && !handled && element == NULL && command == BIND_CLIPBOARD_CUT) {
		host = clipboard_editing_host(page, document);
		if (host != NULL) {
			error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
			if (error == 0) {
				error = clipboard_take_editing(page, host, script, done);
				vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
			}
		}
	}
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
	struct bind_clipboard_data copied;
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

	/* Its plain text; one too long for the clipboard leaves the control as it is. */
	bind_clipboard_data_init(&copied);
	error = bind_clipboard_data_add_units(&copied, bind_clipboard_types[BIND_CLIPBOARD_PLAIN], selected.data, selected.length);
	wb_units_release(&selected);
	if (error == EFBIG) {
		*done = 0;
		return 0;
	}

	/* The other failure is the memory's. */
	if (error != 0)
		return error;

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
			bind_clipboard_data_release(&copied);
			return error;
		}
	}

	/* The program's clipboard; one that does not take it leaves the control as it is. */
	put = clipboard_put(page, &copied, writer);
	bind_clipboard_data_release(&copied);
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

/* Cuts what is selected in an editing host after its cut listeners ran: writes to clipboard first and deletes only on write success. */
static int
clipboard_take_editing(
	struct page *page,
	struct dom_element *host,
	int script,
	int *done)
{
	struct wb_units selected;
	struct bind_clipboard_data copied;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	int writer;
	int put;
	int error;

	/* Reads the selected editable text and its endpoints. */
	wb_units_init(&selected);
	error = page_editing_selection(page, host, &selected, &start, &start_offset, &end, &end_offset);
	if (error != 0 || selected.length == 0) {
		wb_units_release(&selected);
		return error;
	}

	/* Its plain text; one too long for the clipboard leaves the host as it is. */
	bind_clipboard_data_init(&copied);
	error = bind_clipboard_data_add_units(&copied, bind_clipboard_types[BIND_CLIPBOARD_PLAIN], selected.data, selected.length);
	wb_units_release(&selected);
	if (error == EFBIG) {
		*done = 0;
		return 0;
	}

	/* The other failure is the memory's. */
	if (error != 0)
		return error;

	/* The nodes of the ends are kept while the prelude reads the selection for its HTML. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&start);
	if (error != 0) {
		bind_clipboard_data_release(&copied);
		return error;
	}
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&end);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&start);
		bind_clipboard_data_release(&copied);
		return error;
	}

	/* The HTML goes with the text, as a copy puts it. */
	error = clipboard_add_html(page, host, &copied);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&end);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&start);
	if (error != 0) {
		bind_clipboard_data_release(&copied);
		return error;
	}

	/* A user-initiated cut keeps the host and the endpoints until the clipboard answers. */
	writer = PAGE_CLIPBOARD_CUT;
	if (script)
		writer = PAGE_CLIPBOARD_SCRIPT;
	if (!script) {
		page_clipboard_drop(page);
		page->clipboard_cut = host;
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&page->clipboard_cut);
		if (error != 0) {
			page->clipboard_cut = NULL;
			bind_clipboard_data_release(&copied);
			return error;
		}
		page->clipboard_cut_start = start;
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&page->clipboard_cut_start);
		if (error != 0) {
			page->clipboard_cut_start = NULL;
			page_clipboard_drop(page);
			bind_clipboard_data_release(&copied);
			return error;
		}
		page->clipboard_cut_end = end;
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&page->clipboard_cut_end);
		if (error != 0) {
			page->clipboard_cut_end = NULL;
			page_clipboard_drop(page);
			bind_clipboard_data_release(&copied);
			return error;
		}
		page->clipboard_cut_start_offset = start_offset;
		page->clipboard_cut_end_offset = end_offset;
	}

	/* Writes to the program's clipboard; a failed write never deletes text. */
	put = clipboard_put(page, &copied, writer);
	bind_clipboard_data_release(&copied);
	if (put != 0) {
		*done = 0;
		if (writer == PAGE_CLIPBOARD_CUT)
			page_clipboard_drop(page);
		return 0;
	}

	/* A script's cut deletes immediately once the clipboard accepted the text. */
	if (script) {
		error = page_editing_cut(page, host, 1);
		if (error != 0)
			return error;
	}

	/* Succeeded: the text is on its way or deleted. */
	return 0;
}

/* Adds the HTML of what is selected in an editing host to the forms of a cut; one too long for the clipboard is left out. */
static int
clipboard_add_html(
	struct page *page,
	struct dom_element *host,
	struct bind_clipboard_data *copied)
{
	struct bind_clipboard_data selection;
	const struct browser_clipboard_item *html;
	int error;

	/* The forms of the selection, of which only the HTML is added: the text is the one of the editing host. */
	error = bind_clipboard_selection(page_input_window(page, &host->node), &selection);
	if (error != 0) {
		bind_clipboard_data_release(&selection);
		return error;
	}
	html = bind_clipboard_data_find(&selection, bind_clipboard_types[BIND_CLIPBOARD_HTML]);
	if (html != NULL)
		error = bind_clipboard_data_add(copied, bind_clipboard_types[BIND_CLIPBOARD_HTML], html->data, html->length);
	bind_clipboard_data_release(&selection);

	/* One too long as it is leaves the text alone. */
	if (error == EFBIG)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the forms have the HTML, if there is one. */
	return 0;
}

/* Puts forms on the program's clipboard, for a writer other than PAGE_CLIPBOARD_PROMISE; reports why it did not begin, which is no error of the page's. */
static int
clipboard_put(
	struct page *page,
	const struct bind_clipboard_data *data,
	int writer)
{
	uint64_t id;
	int error;

	/* A page without a clipboard. */
	if (page->clipboard == NULL)
		return ENOTSUP;

	/* The write. */
	error = page->clipboard->write(page->clipboard_context, page, writer, NULL, data, &id);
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

/* Tells whether an editing host still has the exact saved selection endpoints and UTF-8 text. */
static int
clipboard_editing_selects(
	struct page *page,
	struct dom_element *host,
	const struct dom_node *cut_start,
	uint32_t cut_start_offset,
	const struct dom_node *cut_end,
	uint32_t cut_end_offset,
	const char *text,
	size_t length,
	int *same)
{
	struct wb_units selected;
	struct wb_buffer bytes;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	int differs;
	int error;

	/* Reads the current editable selection and its endpoints. */
	*same = 0;
	wb_units_init(&selected);
	wb_buffer_init(&bytes);
	error = page_editing_selection(page, host, &selected, &start, &start_offset, &end, &end_offset);
	if (error == 0 &&
	    start == cut_start &&
	    start_offset == cut_start_offset &&
	    end == cut_end &&
	    end_offset == cut_end_offset) {
		error = wb_units_to_utf8(selected.data, selected.length, &bytes);
		if (error == 0 && length != 0 && bytes.length == length) {
			differs = memcmp(wb_buffer_string(&bytes), text, length);
			if (differs == 0)
				*same = 1;
		}
	}
	wb_units_release(&selected);
	wb_buffer_release(&bytes);
	if (error != 0)
		return error;

	/* Succeeded: *same reports whether the selection is unchanged. */
	return 0;
}

/* The focused editing host, when it belongs to document (NULL otherwise). */
static struct dom_element *
clipboard_editing_host(
	struct page *page,
	const struct dom_document *document)
{
	struct dom_element *host;

	host = page_editing_host(page);
	if (host == NULL || host->node.document != document)
		return NULL;
	return host;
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

/* Puts the forms a window's script writes on the program's clipboard; the answer comes to bind_clipboard_written. */
static int
clipboard_write(
	void *context,
	struct bind_window *window,
	const struct bind_clipboard_data *data,
	uint64_t *id)
{
	struct page *page;
	int error;

	/* A page without a clipboard. */
	page = context;
	if (page->clipboard == NULL)
		return ENOTSUP;

	/* The write. */
	error = page->clipboard->write(page->clipboard_context, page, PAGE_CLIPBOARD_PROMISE, window, data, id);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes, or came. */
	return 0;
}

/* Starts a window's script's read of the program's clipboard; the answer comes to bind_clipboard_read_done. */
static int
clipboard_read(
	void *context,
	struct bind_window *window,
	int all,
	uint64_t *id)
{
	struct page *page;
	int error;

	/* A page without a clipboard. */
	page = context;
	if (page->clipboard == NULL)
		return ENOTSUP;

	/* The read. */
	error = page->clipboard->read(page->clipboard_context, page, window, all, id);
	if (error != 0)
		return error;

	/* Succeeded: the answer comes, or came. */
	return 0;
}

/* Tells whether the person has let the page read the clipboard. */
static int
clipboard_read_state(
	void *context,
	struct bind_window *window)
{
	struct page *page;
	int state;

	UNUSED_PARAMETER(window);

	/* A page without a clipboard may not. */
	page = context;
	if (page->clipboard == NULL)
		return BIND_CLIPBOARD_STATE_DENIED;

	/* Succeeded: the program's clipboard says. */
	state = page->clipboard->read_state(page->clipboard_context, page);
	return state;
}

/* A window that waits for a write or a read goes: its answer is nobody's. */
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

/* Carries out a script's clipboard or editing command; *done is 0 when the command did not run. */
static int
clipboard_script_command(
	void *context,
	struct bind_window *window,
	int command,
	const struct wb_units *value,
	int *done)
{
	int error;

	/* The person's command, but for the events that ask and the wait. */
	error = clipboard_run(context, window, command, 1, value, done);
	if (error != 0)
		return error;

	/* Succeeded: the command is carried out, or the page canceled it. */
	return 0;
}

/* Tells whether the focused control, editing host, or document selection supports a clipboard or editing command. */
static int
clipboard_selected(
	void *context,
	struct bind_window *window,
	int command)
{
	struct page *page;
	struct dom_element *element;
	struct dom_element *host;
	struct dom_control *control;
	struct wb_units selected;
	int kind;
	int types;
	int cut;
	int enabled;
	int formats;
	int plain;
	int edit;
	int error;

	/* Undo and redo ask the document's history of edits. */
	page = context;
	if (command == BIND_CLIPBOARD_UNDO || command == BIND_CLIPBOARD_REDO)
		return page_history_enabled(page, window->document, command == BIND_CLIPBOARD_REDO);

	/* Checks editing commands against an editable control or editing host with a selection. */
	element = clipboard_control(page, window->document);
	edit = clipboard_edit_of(command);
	formats = clipboard_formats(command);
	if (edit >= 0 ||
	    command == BIND_CLIPBOARD_INSERT_TEXT ||
	    command == BIND_CLIPBOARD_INSERT_HTML) {
		/* A text control has no formatting. */
		if (element != NULL && formats)
			return 0;
		if (element != NULL)
			return page_control_types(element);
		host = page_editing_target_host(page, window->document);
		if (host == NULL)
			return 0;

		/* Nor has a host of plain text. */
		plain = dom_element_editing_plain(host);
		if (plain && formats)
			return 0;
		return 1;
	}

	/* Checks the focused form control first; passwords never allow copy or cut. */
	cut = 0;
	if (command == BIND_CLIPBOARD_CUT)
		cut = 1;
	if (element != NULL) {
		kind = dom_control_kind(element);
		if (kind == DOM_CONTROL_PASSWORD)
			return 0;
		types = page_control_types(element);
		if (cut && !types)
			return 0;
		control = dom_control_of(element);
		if (control != NULL && control->caret != control->anchor)
			return 1;
		return 0;
	}

	/* Without a form control, cut requires a non-collapsed selection in the focused editing host. */
	if (cut) {
		host = clipboard_editing_host(page, window->document);
		if (host == NULL)
			return 0;
		wb_units_init(&selected);
		error = page_editing_selection(page, host, &selected, NULL, NULL, NULL, NULL);
		enabled = error == 0 && selected.length != 0;
		wb_units_release(&selected);
		return enabled;
	}

	/* For copy without a form control, any non-empty document selection is enabled. */
	wb_units_init(&selected);
	error = bind_selection_text(window, &selected);
	enabled = error == 0 && selected.length != 0;
	wb_units_release(&selected);
	return enabled;
}

/* Gives the edit of a host (BIND_EDIT_*) a command that takes no text makes, or -1 for another command. */
static int
clipboard_edit_of(
	int command)
{
	static const int commands[] = { BIND_CLIPBOARD_DELETE, BIND_CLIPBOARD_FORWARD_DELETE, BIND_CLIPBOARD_BOLD, BIND_CLIPBOARD_ITALIC,
	    BIND_CLIPBOARD_UNDERLINE, BIND_CLIPBOARD_STRIKE, BIND_CLIPBOARD_PARAGRAPH, BIND_CLIPBOARD_LINE_BREAK };
	static const int edits[] = { BIND_EDIT_BACKWARD, BIND_EDIT_FORWARD, BIND_EDIT_BOLD, BIND_EDIT_ITALIC,
	    BIND_EDIT_UNDERLINE, BIND_EDIT_STRIKE, BIND_EDIT_PARAGRAPH, BIND_EDIT_LINE_BREAK };
	size_t index;

	/* The table's commands. */
	for (index = 0; index < sizeof(commands) / sizeof(commands[0]); index++) {
		if (commands[index] == command)
			return edits[index];
	}

	/* A command of another kind. */
	return -1;
}

/* Tells whether a command formats what is selected. */
static int
clipboard_formats(
	int command)
{
	/* The four formatting commands. */
	return command == BIND_CLIPBOARD_BOLD || command == BIND_CLIPBOARD_ITALIC ||
	    command == BIND_CLIPBOARD_UNDERLINE || command == BIND_CLIPBOARD_STRIKE;
}
