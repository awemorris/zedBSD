/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Typing, deleting and an input method in an editing host (an element
 * contenteditable makes editable).  The host of the focused element takes
 * the keys and the input method's text, or the body of the focused document
 * when it is a host and nothing has the focus (an iframe's body editor).  A
 * form control keeps its own text (form.c).
 *
 * A key that types, Backspace and Delete change the DOM between beforeinput
 * (which can cancel it, with the range the edit reaches), textInput for a
 * text, and input; the arrows, Home and End move the selection.  The DOM's
 * side of an edit is the prelude's editing.js.  Enter, and joining blocks,
 * are not done.
 *
 * The page hears of what is composed and committed: a keydown of keyCode
 * 229 ("Process") and its keyup around it, compositionstart (with the
 * selected text), compositionupdate, beforeinput, then the DOM takes the
 * text in place of what was composed before (of what was selected, the
 * first time) with the input method's cursor, and input.  The composed
 * text is in the DOM, underlined; beforeinput of a composition cannot be
 * canceled.  A commit also offers textInput before the DOM, and ends in
 * compositionend; no text ends the composing and takes the text out.  A
 * press inside the host composed in ends the composition.  The composition
 * ends once, with the text last told, which stays in the DOM, when the focus
 * leaves the host, the view loses the focus, the page is put away or the
 * host stops being editable; a host taken out of the document, or one in a
 * document no longer shown, hears nothing.  An input method's deletion
 * around the caret is an edit around what it composes.
 *
 * The document's selection (the prelude's selection.js) is where the input
 * method's caret is and what is painted: a press in an editing host moves
 * it there, a press elsewhere only empties a range selected outside the
 * hosts, a range of text is highlighted, and a caret is drawn while it is
 * in the focused host.  Neither is drawn over what is not seen (hidden, or
 * with no opacity).
 */

#include "page/page.h"
#include "paint/paint.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The highlight of selected text (0xAARRGGBB, drawn over it). */
#define EDITING_SELECTION_COLOR	0x59338fffU

/*
 * The most text nodes one paint highlights: in the page's layout, and in a
 * frame's, where each node is looked for in the whole tree.
 */
#define EDITING_TEXTS_MAX	4096
#define EDITING_FRAME_TEXTS_MAX	256

/* The lines of a text node asked for at first, and at most (the room is doubled until they all fit). */
#define EDITING_LINES		64
#define EDITING_LINES_MAX	65536

/* An opacity that shows nothing (as the painting skips it). */
#define EDITING_OPACITY_NONE	0.002f

/* The units of an empty text, told where a text of none has no units of its own. */
static const uint16_t editing_empty[1] = { 0 };

static int editing_takes(struct page *page, const struct dom_element *host);
static int editing_reachable(struct page *page, const struct dom_element *host);
static int editing_key(struct page *page, const char *type);
static int editing_compose(struct page *page, struct dom_element *host, const struct wb_units *composed, size_t begin, size_t cursor);
static int editing_update(struct page *page, struct dom_element *host, const struct wb_units *composed, int first, size_t begin, size_t cursor);
static int editing_select(struct page *page, struct dom_element *host);
static int editing_offset(const char *text, int bytes, size_t length, size_t *units);
static int editing_remove(struct page *page, struct dom_element *host, uint32_t before, uint32_t after);
static int editing_input(struct page *page, struct dom_element *host, int edit, const uint16_t *data, size_t length, int composing);
static int editing_commit(struct page *page, struct dom_element *host, const struct wb_units *committed);
static int editing_told(struct page *page, struct dom_element *host, const struct wb_units *text);
static int editing_before(struct page *page, struct dom_element *host, int edit, const struct wb_units *text, int composing, struct vm_cell *range, int *canceled);
static int editing_insert(struct page *page, struct dom_element *host, const struct wb_units *text, int composing, int *stopped);
static int editing_offer(struct page *page, struct dom_element *host, const struct wb_units *text, int *canceled);
static int editing_change(struct page *page, struct dom_element *host, int edit, const struct wb_units *text, int composing);
static int editing_commit_text(struct page *page, struct dom_element *host, const struct wb_units *text, int composing);
static int editing_target(struct page *page, struct dom_element *host, int edit, struct vm_cell **range);
static int editing_type(struct page *page, struct dom_element *host, int edit, const struct wb_units *text);
static int editing_move_of(const char *key);
static const char *editing_input_type(int edit, int composing);
static int editing_inside(const struct dom_node *host, const struct dom_node *node);
static struct dom_element *editing_host_of_node(struct dom_node *node);
static int editing_press_outside(struct page *page, struct dom_node *hit);
static int editing_shown(const struct layout_box *box);
static int editing_user_select(struct dom_node *node, const struct layout_box *box);
static int editing_selected(struct page *page, struct dom_element *host, struct wb_units *text);
static int editing_press_selects(const struct dom_node *node);
static struct dom_node *editing_after(struct dom_node *node);
static struct dom_node *editing_next(struct dom_node *node);
static struct dom_node *editing_child(struct dom_node *node, uint32_t offset);
static void editing_finder(struct page *page, const struct layout_tree *tree, struct layout_finder *find);
static void editing_clamp(const struct layout_tree *tree, const struct layout_finder *find, const struct dom_element *host, struct layout_rect *rect);
static int editing_paint_caret(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *node, uint32_t offset);
static int editing_paint_range(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *start, uint32_t start_offset, struct dom_node *end, uint32_t end_offset, int underline);
static int editing_paint_text(struct page *page, struct paint_list *list, const struct layout_tree *tree, struct dom_node *node, size_t from, size_t to, int underline);
static const struct layout_box *editing_box_lookup(void *context, const struct dom_node *node);
static const struct layout_box *editing_page_lookup(void *context, const struct dom_node *node);

/*
 * Finds the editing host that takes an input method's text: the host of the
 * focused element (itself when it is one), or the body of the focused
 * document when nothing has the focus and it is a host; NULL for none.
 */
struct dom_element *
page_editing_host(
	struct page *page)
{
	struct dom_element *element;
	struct dom_document *document;
	int kind;
	int host;

	/* The host of the focused element: a form control keeps its own text, and an element not edited has none. */
	element = page_focused_element(page);
	if (element != NULL) {
		kind = dom_control_kind(element);
		if (kind != DOM_CONTROL_NONE)
			return NULL;
		return dom_editing_host_of(element);
	}

	/* Without one, the body of the document that has the focus. */
	document = page_focused_document(page);
	element = page_document_body(document);
	if (element == NULL)
		return NULL;

	/* Only an editing host takes it. */
	host = dom_element_editing_host(element);
	if (!host)
		return NULL;

	/* The host. */
	return element;
}

/*
 * Puts the text an input method composes into the focused editing host (an
 * empty text ends the composition); begin and cursor are the byte offsets of
 * its cursor, begin -1 when it is a caret and cursor -1 at the text's end.
 * Nothing without a host.
 */
int
page_editing_compose(
	struct page *page,
	const char *text,
	int begin,
	int cursor)
{
	struct dom_element *host;
	struct wb_units composed;
	size_t from;
	size_t to;
	int differs;
	int same;
	int error;

	/* Only an editing host composes. */
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The text as UTF-16, on one line. */
	error = page_text_units(text, 0, &composed);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}

	/* The cursor in units: at the end when it is hidden or past it, and the chosen part from its start to it. */
	error = editing_offset(text, cursor, composed.length, &to);
	from = to;
	if (error == 0 && begin >= 0)
		error = editing_offset(text, begin, composed.length, &from);
	if (error != 0) {
		wb_units_release(&composed);
		return error;
	}

	/* Nothing composed and nothing to compose is no key at all, and neither is the text told already with its cursor where it is. */
	same = 0;
	if (page->editing.composing && composed.length == page->editing.composed.length) {
		differs = 0;
		if (composed.length != 0)
			differs = memcmp(composed.data, page->editing.composed.data, composed.length * sizeof(uint16_t));
		if (differs == 0 && from == page->editing.cursor_begin && to == page->editing.cursor)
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
		error = editing_compose(page, host, &composed, from, to);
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
 * Deletes before and after bytes of UTF-8 around the caret of the focused
 * editing host for an input method, around what it composes: an edit the page
 * hears of, and can cancel unless the input method composes.  Nothing without
 * a host.
 */
int
page_editing_delete(
	struct page *page,
	uint32_t before,
	uint32_t after)
{
	struct dom_element *host;
	int error;

	/* Only an editing host takes it. */
	host = page_editing_host(page);
	if (host == NULL)
		return 0;

	/* The edit, while the host is kept alive across the page's listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;
	error = editing_remove(page, host, before, after);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;

	/* Succeeded: the text is out, or the page kept it. */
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
	error = page_text_units(text, 1, &committed);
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
 * Does what a key does in the focused editing host: types its text in place
 * of what is selected, deletes (Backspace, Delete) or moves the caret or,
 * with Shift, the selection's focus (the arrows, Home, End).  Enter, the
 * keys held with Control, Alt or Meta and the rest are not the host's.  A
 * composition of the input method ends before the key is carried out.
 * *handled says whether the key was.
 */
int
page_editing_key(
	struct page *page,
	const char *key,
	const char *text,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *host;
	struct wb_units typed;
	unsigned held;
	int typing;
	int edit;
	int move;
	int moved;
	int differs;
	int composing;
	int error;

	/* Only an editing host takes keys, and none held with Control, Alt or Meta. */
	*handled = 0;
	host = page_editing_host(page);
	if (host == NULL || key == NULL)
		return 0;
	held = modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META);
	if (held != 0U)
		return 0;

	/* A key that types: its text, which Enter, Tab and a control character are not. */
	typing = text != NULL && text[0] != '\0';
	if (typing && ((unsigned char)text[0] < 0x20U || (unsigned char)text[0] == 0x7fU))
		typing = 0;
	differs = strcmp(key, "Enter");
	if (differs == 0)
		typing = 0;
	differs = strcmp(key, "Tab");
	if (differs == 0)
		typing = 0;

	/* What the key does: an edit, or a move of the selection. */
	edit = -1;
	if (typing)
		edit = BIND_EDIT_INSERT;
	differs = strcmp(key, "Backspace");
	if (!typing && differs == 0)
		edit = BIND_EDIT_BACKWARD;
	differs = strcmp(key, "Delete");
	if (!typing && differs == 0)
		edit = BIND_EDIT_FORWARD;
	move = -1;
	if (edit < 0)
		move = editing_move_of(key);
	if (edit < 0 && move < 0)
		return 0;

	/* What is composed ends first, as the key changes where its text stands; the input method drops it. */
	composing = page->editing.composing;
	error = page_editing_end(page, PAGE_EDITING_END);
	if (error != 0)
		return error;

	/* A listener of compositionend may have taken the host away, which ends the key. */
	host = page_editing_host(page);
	if (host == NULL) {
		*handled = composing;
		return 0;
	}

	/* The host is kept alive across the page's listeners. */
	wb_units_init(&typed);
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&host);
	if (error != 0)
		return error;

	/* A move of the selection, or an edit. */
	if (move >= 0) {
		error = bind_editing_move(page_input_window(page, &host->node), &host->node, move, (modifiers & BIND_MOD_SHIFT) != 0U, &moved);
		if (error == 0 && moved)
			*handled = 1;
	} else {
		*handled = 1;
		if (typing)
			error = page_text_units(text, 0, &typed);
		if (error == 0)
			error = editing_type(page, host, edit, &typed);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&host);
	wb_units_release(&typed);
	if (error != 0)
		return error;

	/* Succeeded: the key is carried out, or is not the host's. */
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
	if (reachable)
		bind_composition_clear(page_input_window(page, &host->node));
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
 * the selection's focus when it is in the host, else the host's start, in
 * the page's layout units (an iframe's document placed on the page), as the
 * last layout made has it, kept within a host that scrolls or clips.
 * Returns 1 when an editing host takes text, with *placed when rect was
 * found, else 0.  Nothing is laid out.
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
	struct dom_node *node;
	struct dom_node *start;
	struct dom_node *end;
	struct dom_node *focus;
	uint32_t start_offset;
	uint32_t end_offset;
	uint32_t offset;
	layout_unit left;
	layout_unit top;
	int backward;
	int inside;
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
	editing_finder(page, tree, &find);

	/* The selection's focus in the host, or the place before the host's first content. */
	node = &host->node;
	offset = 0;
	found = bind_selection_points(page_input_window(page, &host->node), &start, &start_offset, &end, &end_offset, &backward);
	if (found) {
		focus = backward ? start : end;
		inside = editing_inside(&host->node, focus);
		if (inside) {
			node = focus;
			offset = backward ? start_offset : end_offset;
		}
	}
	found = layout_caret_rect(tree, &find, node, offset, rect);
	if (!found && node != &host->node)
		found = layout_caret_rect(tree, &find, &host->node, 0, rect);
	if (!found)
		return 1;
	editing_clamp(tree, &find, host, rect);

	/* On the page. */
	rect->x += left;
	rect->y += top;
	*placed = 1;

	/* Succeeded: an editing host, with its caret. */
	return 1;
}

/*
 * Moves the selection for a press at a point of the page (the default action
 * of a mousedown, after the focus moved): inside the editing host pressed, to
 * where it landed; outside the hosts no caret is put, and only a range
 * selected outside them is emptied.  A press on a form control or an iframe
 * leaves the selection, and so does one in a host whose focus the page's
 * listeners took away (focus is the element the press moved it to).  A press
 * inside the host composed in ends the composition first.
 */
int
page_editing_place(
	struct page *page,
	int x,
	int y,
	const struct dom_element *focus)
{
	struct dom_node *hit;
	struct dom_node *node;
	struct dom_element *host;
	struct dom_element *focused;
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	layout_unit point_x;
	layout_unit point_y;
	size_t offset;
	int offset_x;
	int offset_y;
	int inside;
	int selects;
	int found;
	int error;

	/* A composition in the host pressed ends before the caret moves. */
	if (page->editing.composing) {
		hit = page_hit_node(page, x, y, &offset_x, &offset_y);
		inside = 0;
		if (hit != NULL)
			inside = editing_inside(&page->editing.host->node, hit);
		if (inside) {
			error = page_editing_end(page, PAGE_EDITING_END);
			if (error != 0)
				return error;
		}
	}

	/* What the press is on, as the layout now has it (listeners may have changed the page). */
	found = page_layout_current(page);
	if (!found)
		return 0;
	hit = page_hit_node(page, x, y, &offset_x, &offset_y);
	if (hit == NULL)
		return 0;
	selects = editing_press_selects(hit);
	if (!selects)
		return 0;

	/* Outside the editing hosts no caret is put. */
	host = editing_host_of_node(hit);
	if (host == NULL) {
		error = editing_press_outside(page, hit);
		return error;
	}

	/* The focus of the host pressed, which the page's listeners may have taken away. */
	focused = page_focused_element(page);
	if (focused != focus)
		return 0;

	/* The layout of its document (an iframe's is placed on the page apart). */
	point_x = (layout_unit)x * LAYOUT_UNIT;
	point_y = (layout_unit)y * LAYOUT_UNIT;
	found = page_frame_tree_at(page, hit->document, point_x, point_y, &tree, &left, &top);
	if (!found)
		return 0;

	/* The boundary point of the host nearest the press. */
	node = NULL;
	offset = 0;
	found = layout_position_at(tree, &host->node, point_x - left, point_y - top, &node, &offset);
	if (!found) {
		node = &host->node;
		offset = 0;
	}
	if (offset > 0xffffffffU)
		return 0;

	/* The selection collapses there. */
	error = bind_selection_place(page_input_window(page, node), node, (uint32_t)offset);
	if (error != 0)
		return error;

	/* Succeeded: the selection is where the press landed. */
	return 0;
}

/*
 * Reports the value of user-select used for a node as a layout tree has it
 * (css_user_select, never auto): what is in an editing host is text
 * whatever its property says, and auto takes the value of what holds the
 * node in the flat tree, text at the top.
 */
int
page_user_select_of(
	struct page *page,
	const struct layout_tree *tree,
	struct dom_node *node)
{
	struct layout_finder find;
	const struct layout_box *box;
	struct dom_node *walk;
	int value;

	/* The first box of the node, or of what holds it when it has none. */
	editing_finder(page, tree, &find);
	box = NULL;
	for (walk = node; walk != NULL; walk = dom_flat_parent(walk)) {
		box = find.lookup(find.context, walk);
		if (box != NULL)
			break;
	}

	/* The value the boxes give. */
	value = editing_user_select(node, box);

	/* Succeeded: the used value. */
	return value;
}

/*
 * Adds to a display list just made of a document the line under the text an
 * input method composes in it, and the highlight of its selected text, or the
 * caret of a selection collapsed in the focused editing host, while the view
 * has its program's focus.
 */
int
page_paint_editing(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct dom_document *document)
{
	struct bind_window *window;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	size_t first;
	int backward;
	int found;
	int error;

	/* The window of the document, which keeps what this paint draws of its selection (nothing until it does). */
	window = page->window;
	if (document != page->document)
		window = document->view;
	bind_selection_drawn(window, NULL, 0, NULL, 0);

	/* Only while the view has the focus. */
	if (!page->window_focused)
		return 0;

	/* The line under what is composed. */
	if (page->editing.composing) {
		found = bind_composition_points(window, &start, &start_offset, &end, &end_offset);
		if (found) {
			error = editing_paint_range(page, list, tree, start, start_offset, end, end_offset, 1);
			if (error != 0)
				return error;
		}
	}

	/* The selection of the document. */
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return 0;

	/* A caret, or a highlight. */
	first = list->items.count;
	if (start == end && start_offset == end_offset) {
		error = editing_paint_caret(page, list, tree, start, start_offset);
	} else {
		error = editing_paint_range(page, list, tree, start, start_offset, end, end_offset, 0);
	}
	if (error != 0)
		return error;

	/* What was drawn, when anything was. */
	if (list->items.count != first)
		bind_selection_drawn(window, start, start_offset, end, end_offset);

	/* Succeeded: the selection is shown. */
	return 0;
}

/*
 * Has the page paint again: the selection of one of its documents changed
 * (bind_host.selection_changed).
 */
void
page_selection_changed(
	void *context)
{
	struct page *page;

	/* A new generation of what is painted over the page. */
	page = context;
	page->focus_generation++;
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

/* Tells whether a node is a host or inside it. */
static int
editing_inside(
	const struct dom_node *host,
	const struct dom_node *node)
{
	const struct dom_node *walk;

	/* The node and its ancestors, the host among them or not. */
	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk == host)
			return 1;
	}

	/* Outside the host. */
	return 0;
}

/* Gives the editing host a node is edited in: its own element's, or its parent's for text (NULL for none). */
static struct dom_element *
editing_host_of_node(
	struct dom_node *node)
{
	struct dom_element *element;

	/* The element of the node. */
	element = NULL;
	if (node->type == DOM_ELEMENT)
		element = (struct dom_element *)node;
	else if (node->parent != NULL && node->parent->type == DOM_ELEMENT)
		element = (struct dom_element *)node->parent;
	if (element == NULL)
		return NULL;

	/* Its host. */
	return dom_editing_host_of(element);
}

/* Empties a range selected outside the editing hosts, after a press outside them; a caret or a host's selection stays. */
static int
editing_press_outside(
	struct page *page,
	struct dom_node *hit)
{
	struct bind_window *window;
	struct dom_node *start;
	struct dom_node *end;
	struct dom_element *start_host;
	struct dom_element *end_host;
	uint32_t start_offset;
	uint32_t end_offset;
	int backward;
	int found;
	int error;

	/* A range of text in the document pressed. */
	window = page_input_window(page, hit);
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return 0;
	if (start == end && start_offset == end_offset)
		return 0;

	/* One inside a host is that host's. */
	start_host = editing_host_of_node(start);
	end_host = editing_host_of_node(end);
	if (start_host != NULL && start_host == end_host)
		return 0;

	/* Emptied. */
	error = bind_selection_place(window, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: nothing is selected. */
	return 0;
}

/* Tells whether what a box holds is seen: it is visible, and neither it nor a box around it has no opacity. */
static int
editing_shown(
	const struct layout_box *box)
{
	const struct layout_box *up;

	/* Hidden text is not seen (visibility is inherited, so the box's own tells). */
	if (box->style->visibility != 0)
		return 0;

	/* Nor what is inside a box of no opacity (one in the top layer has none above it, as the painting has). */
	for (up = box; up != NULL; up = layout_above(up)) {
		if (up->style->opacity <= EDITING_OPACITY_NONE)
			return 0;
	}

	/* Seen. */
	return 1;
}

/* Reports the value of user-select used for a node whose box is given (NULL when nothing has one). */
static int
editing_user_select(
	struct dom_node *node,
	const struct layout_box *box)
{
	struct dom_element *host;
	const struct layout_box *up;

	/* What is edited is selected as text, whatever its property says. */
	host = editing_host_of_node(node);
	if (host != NULL)
		return CSS_USER_SELECT_TEXT;

	/* The first value up the boxes that is not auto (the computed value is inherited, so it is mostly the box's own). */
	for (up = box; up != NULL; up = up->parent) {
		if (up->style->user_select != CSS_USER_SELECT_AUTO)
			return up->style->user_select;
	}

	/* Auto all the way up is text. */
	return CSS_USER_SELECT_TEXT;
}

/* Appends the text selected within a host to text (nothing for a caret, or for a selection that leaves the host). */
static int
editing_selected(
	struct page *page,
	struct dom_element *host,
	struct wb_units *text)
{
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	struct bind_window *window;
	int backward;
	int inside;
	int found;

	/* A range of the host's text. */
	window = page_input_window(page, &host->node);
	found = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
	if (!found)
		return 0;
	if (start == end && start_offset == end_offset)
		return 0;
	inside = editing_inside(&host->node, start);
	if (!inside)
		return 0;
	inside = editing_inside(&host->node, end);
	if (!inside)
		return 0;

	/* Its text, as the selection's toString gives it. */
	return bind_selection_text(window, text);
}

/* Tells whether a press on a node moves the selection: not on a form control or an iframe. */
static int
editing_press_selects(
	const struct dom_node *node)
{
	const struct dom_node *walk;
	int iframe;
	int kind;

	/* The node and its ancestors. */
	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk->type != DOM_ELEMENT)
			continue;
		kind = dom_control_kind((const struct dom_element *)walk);
		if (kind != DOM_CONTROL_NONE)
			return 0;
		iframe = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IFRAME);
		if (iframe)
			return 0;
	}

	/* Text of the document. */
	return 1;
}

/* Gives the node after a node in tree order with its descendants passed over (NULL at the end of the document). */
static struct dom_node *
editing_after(
	struct dom_node *node)
{
	struct dom_node *walk;

	/* The next sibling of the node or of its nearest ancestor that has one. */
	for (walk = node; walk != NULL; walk = walk->parent) {
		if (walk->next != NULL)
			return walk->next;
	}

	/* The end. */
	return NULL;
}

/* Gives the node after a node in tree order (NULL at the end of the document). */
static struct dom_node *
editing_next(
	struct dom_node *node)
{
	/* Its first child, or what follows it. */
	if (node->first_child != NULL)
		return node->first_child;
	return editing_after(node);
}

/* Gives a node's child at an offset (NULL past the last one). */
static struct dom_node *
editing_child(
	struct dom_node *node,
	uint32_t offset)
{
	struct dom_node *child;
	uint32_t index;

	/* Counted from the first. */
	child = node->first_child;
	for (index = 0; index < offset && child != NULL; index++)
		child = child->next;

	/* The child, or none. */
	return child;
}

/* Makes the finder of a tree's boxes: the page's index for its own layout, else a search of the tree. */
static void
editing_finder(
	struct page *page,
	const struct layout_tree *tree,
	struct layout_finder *find)
{
	/* The page's own layout has an index. */
	if (tree == &page->layout) {
		find->lookup = editing_page_lookup;
		find->context = page;
		return;
	}

	/* A frame's tree is searched. */
	find->lookup = editing_box_lookup;
	find->context = (void *)tree;
}

/* Keeps a caret within a host that scrolls or clips what it holds (in the tree's coordinates). */
static void
editing_clamp(
	const struct layout_tree *tree,
	const struct layout_finder *find,
	const struct dom_element *host,
	struct layout_rect *rect)
{
	const struct layout_box *box;
	struct layout_rect bounds;
	int found;

	/* Only a box that cuts what overflows it. */
	box = find->lookup(find->context, &host->node);
	if (box == NULL)
		return;
	if (box->style->overflow_x == CSS_OVERFLOW_VISIBLE && box->style->overflow_y == CSS_OVERFLOW_VISIBLE)
		return;
	found = layout_node_bounds_from(tree, box, &host->node, &bounds);
	if (!found)
		return;

	/* Into its box, the caret's height kept. */
	if (rect->y + rect->height > bounds.y + bounds.height)
		rect->y = bounds.y + bounds.height - rect->height;
	if (rect->y < bounds.y)
		rect->y = bounds.y;
	if (rect->x > bounds.x + bounds.width - LAYOUT_UNIT)
		rect->x = bounds.x + bounds.width - LAYOUT_UNIT;
	if (rect->x < bounds.x)
		rect->x = bounds.x;
}

/* Draws the caret of a selection collapsed in the focused editing host, a pixel wide in the text's color, cut as its element is. */
static int
editing_paint_caret(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *node,
	uint32_t offset)
{
	struct dom_element *element;
	struct dom_element *host;
	struct dom_element *focused_host;
	const struct layout_box *box;
	struct layout_finder find;
	struct layout_rect rect;
	struct paint_around around;
	size_t first;
	uint32_t pin;
	int found;
	int error;

	/* Only in the host that has the focus. */
	element = NULL;
	if (node->type == DOM_ELEMENT)
		element = (struct dom_element *)node;
	else if (node->parent != NULL && node->parent->type == DOM_ELEMENT)
		element = (struct dom_element *)node->parent;
	if (element == NULL)
		return 0;
	host = dom_editing_host_of(element);
	if (host == NULL)
		return 0;
	focused_host = page_editing_host(page);
	if (host != focused_host)
		return 0;

	/* Where it is, and the box its color and clips come from. */
	editing_finder(page, tree, &find);
	found = layout_caret_rect(tree, &find, node, offset, &rect);
	if (!found)
		return 0;
	box = find.lookup(find.context, &element->node);
	if (box == NULL)
		box = find.lookup(find.context, &host->node);
	if (box == NULL)
		return 0;
	found = editing_shown(box);
	if (!found)
		return 0;

	/* The line, moving as its box does. */
	error = paint_around_begin(list, tree, box, 1, &around);
	if (error != 0)
		return error;
	first = list->items.count;
	error = paint_add_rect(list, rect.x, rect.y, LAYOUT_UNIT, rect.height, box->style->color);
	if (error != 0)
		return error;
	pin = layout_pin_of(tree, box);
	paint_pin_items(list, first, pin);
	error = paint_around_end(list, &around, pin);
	if (error != 0)
		return error;

	/* Succeeded: the caret is drawn. */
	return 0;
}

/* Highlights the text of a range from its start to its end point, or with underline draws a line under it. */
static int
editing_paint_range(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *start,
	uint32_t start_offset,
	struct dom_node *end,
	uint32_t end_offset,
	int underline)
{
	struct dom_node *node;
	struct dom_node *stop;
	size_t from;
	size_t to;
	unsigned texts;
	unsigned most;
	int error;

	/* A frame's tree is searched for each node, so fewer of them are highlighted. */
	most = EDITING_FRAME_TEXTS_MAX;
	if (tree == &page->layout)
		most = EDITING_TEXTS_MAX;

	/* The first node of the range, and the first one past it (a text node at the end is itself the last). */
	node = start;
	if (start->type != DOM_TEXT) {
		node = editing_child(start, start_offset);
		if (node == NULL)
			node = editing_after(start);
	}
	stop = NULL;
	if (end->type != DOM_TEXT) {
		stop = editing_child(end, end_offset);
		if (stop == NULL)
			stop = editing_after(end);
	}

	/* Each text node of it, its part inside the range. */
	texts = 0;
	while (node != NULL && node != stop && texts < most) {
		if (node->type == DOM_TEXT) {
			from = 0;
			if (node == start)
				from = start_offset;
			to = ((const struct dom_character_data *)node)->data.length;
			if (node == end)
				to = end_offset;
			error = editing_paint_text(page, list, tree, node, from, to, underline);
			if (error != 0)
				return error;
			texts++;
			if (node == end)
				break;
		}
		node = editing_next(node);
	}

	/* Succeeded: the range is highlighted. */
	return 0;
}

/* Highlights a part of a text node, one rectangle a line, or draws a line a pixel high at its foot, cut as its box is, when it is seen. */
static int
editing_paint_text(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	struct dom_node *node,
	size_t from,
	size_t to,
	int underline)
{
	struct layout_rect local[EDITING_LINES];
	struct layout_rect *rects;
	const struct layout_box *box;
	struct layout_finder find;
	struct paint_around around;
	size_t capacity;
	size_t count;
	size_t index;
	size_t first;
	uint32_t pin;
	int selectable;
	int seen;
	int error;

	/* A text that has a box that is seen. */
	editing_finder(page, tree, &find);
	box = find.lookup(find.context, node);
	if (box == NULL)
		return 0;
	seen = editing_shown(box);
	if (!seen)
		return 0;

	/* Text the page keeps from being selected is not highlighted (what is composed is in an editing host, always text). */
	selectable = editing_user_select(node, box);
	if (selectable == CSS_USER_SELECT_NONE)
		return 0;

	/* The lines it covers, the room doubled until they all fit. */
	rects = local;
	capacity = EDITING_LINES;
	count = layout_text_rects(tree, &find, node, from, to, rects, capacity);
	while (count == capacity && capacity < EDITING_LINES_MAX) {
		if (rects != local)
			free(rects);
		capacity *= 2U;
		rects = malloc(capacity * sizeof(*rects));
		if (rects == NULL)
			return ENOMEM;
		count = layout_text_rects(tree, &find, node, from, to, rects, capacity);
	}

	/* The rectangles, moving as the box does. */
	error = 0;
	if (count != 0)
		error = paint_around_begin(list, tree, box, 1, &around);
	if (count != 0 && error == 0) {
		first = list->items.count;
		for (index = 0; index < count && error == 0; index++) {
			if (underline)
				error = paint_add_rect(list, rects[index].x, rects[index].y + rects[index].height - LAYOUT_UNIT, rects[index].width, LAYOUT_UNIT, box->style->color);
			else
				error = paint_add_rect(list, rects[index].x, rects[index].y, rects[index].width, rects[index].height, EDITING_SELECTION_COLOR);
		}
		pin = layout_pin_of(tree, box);
		paint_pin_items(list, first, pin);
		if (error == 0)
			error = paint_around_end(list, &around, pin);
	}
	if (rects != local)
		free(rects);
	if (error != 0)
		return error;

	/* Succeeded: the part is highlighted. */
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
	const struct wb_units *composed,
	size_t begin,
	size_t cursor)
{
	struct wb_units selected;
	int first;
	int takes;
	int error;

	/* A listener of the keydown may have taken the focus or the editing away. */
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* Nothing composed and nothing to compose. */
	first = !page->editing.composing;
	if (composed->length == 0 && first)
		return 0;

	/* The first text starts a composition; from now on the page is owed its end. */
	if (first) {
		/* compositionstart tells what the composition is to replace. */
		wb_units_init(&selected);
		error = editing_selected(page, host, &selected);
		if (error != 0) {
			wb_units_release(&selected);
			return error;
		}
		page->editing.composing = 1;
		page->editing.host = host;
		wb_units_clear(&page->editing.composed);
		error = bind_fire_composition_event(page_input_window(page, &host->node), &host->node, "compositionstart", selected.data, selected.length);
		wb_units_release(&selected);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
	}

	/* The text composed now, and where its cursor is; what was composed is selected while it is replaced, as the browsers have it. */
	page->editing.cursor_begin = begin;
	page->editing.cursor = cursor;
	error = 0;
	if (!first)
		error = editing_select(page, host);
	if (error == 0)
		error = editing_told(page, host, composed);
	if (error != 0)
		return error;
	takes = editing_takes(page, host);
	if (!takes || !page->editing.composing)
		return 0;

	/* It goes into the DOM. */
	error = editing_update(page, host, composed, first, begin, cursor);
	if (error != 0)
		return error;

	/* No text ends the composing. */
	if (composed->length == 0) {
		error = page_editing_end(page, PAGE_EDITING_OVER);
		if (error != 0)
			return error;
	}

	/* Succeeded: the page heard of the composition. */
	return 0;
}

/*
 * Puts composed text into a host's DOM in place of what was composed (first:
 * of what is selected): beforeinput, the DOM, textInput for no text, which
 * takes it out, and input.  Nothing is told where the selection is not the
 * host's.
 */
static int
editing_update(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *composed,
	int first,
	size_t begin,
	size_t cursor)
{
	struct bind_window *window;
	struct vm_cell *range;
	const uint16_t *data;
	int canceled;
	int found;
	int changed;
	int takes;
	int error;

	/* The range replaced, kept alive across the listeners. */
	window = page_input_window(page, &host->node);
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = bind_editing_composing_target(window, &host->node, first, &range);

	/* beforeinput, which a composition cannot cancel. */
	found = range != NULL;
	if (error == 0 && found)
		error = editing_before(page, host, BIND_EDIT_INSERT, composed, 1, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;
	if (!found)
		return 0;
	takes = editing_takes(page, host);
	if (!takes || !page->editing.composing)
		return 0;

	/* The DOM, with the cursor. */
	data = composed->data;
	if (composed->length == 0)
		data = editing_empty;
	error = bind_editing_compose(window, &host->node, data, composed->length, begin, cursor, 0, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;

	/* A text taken out is offered as an empty one, and input carries none then. */
	if (composed->length == 0) {
		error = editing_offer(page, host, composed, &canceled);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
		data = NULL;
	}
	error = editing_input(page, host, BIND_EDIT_INSERT, data, composed->length, 1);
	if (error != 0)
		return error;

	/* Succeeded: the DOM holds the composed text. */
	return 0;
}

/* Selects what an input method composes in a host, which is about to be replaced. */
static int
editing_select(
	struct page *page,
	struct dom_element *host)
{
	struct vm_cell *range;
	int error;

	/* The range given is not needed here. */
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = bind_editing_composing_target(page_input_window(page, &host->node), &host->node, 0, &range);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;

	/* Succeeded: the composed text is selected. */
	return 0;
}

/* Gives a byte offset of an input method's text in UTF-16 units, of at most length: the end when it is hidden or past the text. */
static int
editing_offset(
	const char *text,
	int bytes,
	size_t length,
	size_t *units)
{
	struct wb_units before;
	size_t size;
	int error;

	/* The end. */
	*units = length;
	size = strlen(text);
	if (bytes < 0 || (size_t)bytes > size)
		return 0;

	/* As many units as the bytes before it make. */
	wb_units_init(&before);
	error = wb_utf8_to_units((const unsigned char *)text, (size_t)bytes, &before);
	if (error == 0 && before.length < length)
		*units = before.length;
	wb_units_release(&before);
	if (error != 0)
		return error;

	/* Succeeded: the offset in units. */
	return 0;
}

/* Carries out an input method's deletion around the caret of a host (page_editing_delete). */
static int
editing_remove(
	struct page *page,
	struct dom_element *host,
	uint32_t before,
	uint32_t after)
{
	struct bind_window *window;
	struct vm_cell *range;
	int edit;
	int composing;
	int canceled;
	int found;
	int changed;
	int takes;
	int error;

	/* What it reaches, kept alive across the listeners. */
	window = page_input_window(page, &host->node);
	composing = page->editing.composing;
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = bind_editing_around(window, &host->node, before, after, composing, &range);

	/* beforeinput: of what follows the caret when only that is asked for. */
	edit = BIND_EDIT_BACKWARD;
	if (before == 0U && after != 0U)
		edit = BIND_EDIT_FORWARD;
	found = range != NULL;
	canceled = 0;
	if (error == 0 && found)
		error = editing_before(page, host, edit, NULL, composing, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;
	if (!found || canceled)
		return 0;
	takes = editing_takes(page, host);
	if (!takes || composing != page->editing.composing)
		return 0;

	/* The DOM and input. */
	error = bind_editing_remove_around(window, &host->node, before, after, composing, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;
	error = editing_input(page, host, edit, NULL, 0, composing);
	if (error != 0)
		return error;

	/* Succeeded: the text around the caret is out. */
	return 0;
}

/* Carries out the commit of a text to a host, between the key's events (page_editing_commit). */
static int
editing_commit(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *committed)
{
	int composing;
	int stopped;
	int takes;
	int error;

	/* A listener of the keydown may have taken the focus or the editing away. */
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* The last text of a composition is told as composed, unchanged or not, as in Chromium. */
	composing = page->editing.composing;
	if (composing) {
		error = editing_select(page, host);
		if (error == 0)
			error = editing_told(page, host, committed);
		if (error != 0)
			return error;
		takes = editing_takes(page, host);
		if (!takes || !page->editing.composing)
			return 0;
	}

	/* The text goes in: beforeinput, textInput, the DOM and input; a listener of beforeinput may stop it all. */
	error = editing_insert(page, host, committed, composing, &stopped);
	if (error != 0)
		return error;
	if (stopped)
		return 0;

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

/*
 * Commits an input method's text into a host: beforeinput (which a text
 * outside a composition can cancel), textInput, the DOM and input, while the
 * host still takes it.  A page hears beforeinput and textInput even where the
 * selection is not the host's; the DOM takes nothing then.  *stopped says
 * that a listener of beforeinput took the host or the composition away, which
 * ends the commit there.
 */
static int
editing_insert(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int composing,
	int *stopped)
{
	struct vm_cell *range;
	int canceled;
	int takes;
	int error;

	/* The range the text would replace, kept alive across the listeners. */
	*stopped = 0;
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	if (composing)
		error = bind_editing_composing_target(page_input_window(page, &host->node), &host->node, 0, &range);
	else
		error = editing_target(page, host, BIND_EDIT_INSERT, &range);

	/* beforeinput. */
	canceled = 0;
	if (error == 0)
		error = editing_before(page, host, BIND_EDIT_INSERT, text, composing, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;
	takes = editing_takes(page, host);
	if (!takes || (composing && !page->editing.composing)) {
		*stopped = 1;
		return 0;
	}

	/* textInput, unless the edit was canceled. */
	if (!canceled) {
		error = editing_offer(page, host, text, &canceled);
		if (error != 0)
			return error;
	}

	/* The DOM and input, while the host still takes the text. */
	takes = editing_takes(page, host);
	if (canceled || !takes || (composing && !page->editing.composing))
		return 0;
	error = editing_commit_text(page, host, text, composing);
	if (error != 0)
		return error;

	/* Succeeded: the text is in, or the page refused it. */
	return 0;
}

/*
 * Carries out an edit a key makes in a host (a text typed, or a deletion):
 * beforeinput, textInput for a text, the DOM and input.  Nothing is told
 * where the selection is not the host's.
 */
static int
editing_type(
	struct page *page,
	struct dom_element *host,
	int edit,
	const struct wb_units *text)
{
	struct vm_cell *range;
	int canceled;
	int takes;
	int error;

	/* The range the edit reaches, kept alive across the listeners. */
	range = NULL;
	error = vm_heap_add_root(page->heap, &range);
	if (error != 0)
		return error;
	error = editing_target(page, host, edit, &range);

	/* beforeinput, when the selection is the host's. */
	canceled = 1;
	if (error == 0 && range != NULL)
		error = editing_before(page, host, edit, text, 0, range, &canceled);
	vm_heap_remove_root(page->heap, &range);
	if (error != 0)
		return error;

	/* A canceled edit, or one with no selection of the host's, changes nothing. */
	if (canceled)
		return 0;
	takes = editing_takes(page, host);
	if (!takes)
		return 0;

	/* textInput, which offers a text about to go in. */
	if (edit == BIND_EDIT_INSERT) {
		error = editing_offer(page, host, text, &canceled);
		if (error != 0)
			return error;
		if (canceled)
			return 0;
		takes = editing_takes(page, host);
		if (!takes)
			return 0;
	}

	/* The DOM and input. */
	error = editing_change(page, host, edit, text, 0);
	if (error != 0)
		return error;

	/* Succeeded: the edit is made, or there was nothing to take. */
	return 0;
}

/* Asks for the StaticRange an edit would reach in a host; *range is left NULL where the selection is not the host's. */
static int
editing_target(
	struct page *page,
	struct dom_element *host,
	int edit,
	struct vm_cell **range)
{
	int error;

	/* The range, which the page's own layout may be asked for. */
	error = bind_editing_target(page_input_window(page, &host->node), &host->node, edit, range);
	if (error != 0)
		return error;

	/* Succeeded: the range, if there is one. */
	return 0;
}

/* Fires the beforeinput of an edit at a host; *canceled says that a listener canceled it (one of a composition cannot be). */
static int
editing_before(
	struct page *page,
	struct dom_element *host,
	int edit,
	const struct wb_units *text,
	int composing,
	struct vm_cell *range,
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

	/* The edit, its text for an insert, and the range it reaches. */
	memset(&input, 0, sizeof(input));
	input.type = "beforeinput";
	input.input_type = editing_input_type(edit, composing);
	if (edit == BIND_EDIT_INSERT) {
		input.data = text->data;
		input.length = text->length;
		if (text->length == 0)
			input.data = editing_empty;
	}
	input.composing = composing;
	input.cancelable = !composing;
	input.target_range = range;

	/* The event. */
	error = bind_fire_input_event(window, &host->node, &input, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the edit to come. */
	return 0;
}

/* Offers a text about to go into a host (textInput); *canceled says that a listener refused it. */
static int
editing_offer(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int *canceled)
{
	struct bind_window *window;
	const uint16_t *data;
	int skipped;
	int error;

	/* Nobody to hear it is nobody to refuse it. */
	*canceled = 0;
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "textInput");
	if (skipped)
		return 0;

	/* The event. */
	data = text->data;
	if (text->length == 0)
		data = editing_empty;
	error = bind_fire_text_event(window, &host->node, data, text->length, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the text. */
	return 0;
}

/* Makes an edit in a host's DOM and tells the page of it (input) when anything changed. */
static int
editing_change(
	struct page *page,
	struct dom_element *host,
	int edit,
	const struct wb_units *text,
	int composing)
{
	struct bind_window *window;
	const uint16_t *data;
	size_t length;
	int changed;
	int error;

	/* The text of an insert. */
	data = NULL;
	length = 0;
	if (edit == BIND_EDIT_INSERT) {
		data = text->data;
		length = text->length;
	}

	/* The DOM's side of it. */
	window = page_input_window(page, &host->node);
	error = bind_editing_apply(window, &host->node, edit, data, length, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;

	/* input. */
	error = editing_input(page, host, edit, data, length, composing);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the change. */
	return 0;
}

/* Puts a committed text into a host's DOM: in place of what was composed, or of what is selected. */
static int
editing_commit_text(
	struct page *page,
	struct dom_element *host,
	const struct wb_units *text,
	int composing)
{
	const uint16_t *data;
	int changed;
	int error;

	/* Outside a composition it goes in as typed. */
	if (!composing) {
		error = editing_change(page, host, BIND_EDIT_INSERT, text, 0);
		return error;
	}

	/* The composed text becomes it, the caret after it. */
	data = text->data;
	if (text->length == 0)
		data = editing_empty;
	error = bind_editing_compose(page_input_window(page, &host->node), &host->node, data, text->length, text->length, text->length, 1, &changed);
	if (error != 0)
		return error;
	if (!changed)
		return 0;

	/* input. */
	error = editing_input(page, host, BIND_EDIT_INSERT, data, text->length, 1);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the change. */
	return 0;
}

/* Tells the page of an edit made (input, which cannot be canceled); with nobody to hear it, the jobs the change left are run here. */
static int
editing_input(
	struct page *page,
	struct dom_element *host,
	int edit,
	const uint16_t *data,
	size_t length,
	int composing)
{
	struct bind_input input;
	struct bind_window *window;
	int canceled;
	int skipped;
	int error;

	/* Nobody to hear it. */
	window = page_input_window(page, &host->node);
	skipped = bind_event_skip(window, &host->node, "input");
	if (skipped) {
		error = bind_checkpoint(window);
		if (error != 0)
			return error;
		return 0;
	}

	/* The event. */
	memset(&input, 0, sizeof(input));
	input.type = "input";
	input.input_type = editing_input_type(edit, composing);
	input.data = data;
	input.length = length;
	input.composing = composing;
	error = bind_fire_input_event(window, &host->node, &input, &canceled);
	if (error != 0)
		return error;

	/* Succeeded: the page heard of the edit. */
	return 0;
}

/* Gives the move of the selection a key makes (a BIND_CARET_*), or -1 for none. */
static int
editing_move_of(
	const char *key)
{
	static const char *const keys[] = { "ArrowLeft", "ArrowRight", "Home", "End" };
	static const int moves[] = { BIND_CARET_LEFT, BIND_CARET_RIGHT, BIND_CARET_HOME, BIND_CARET_END };
	size_t index;
	int differs;

	/* The table's names. */
	for (index = 0; index < sizeof(keys) / sizeof(keys[0]); index++) {
		differs = strcmp(key, keys[index]);
		if (differs == 0)
			return moves[index];
	}

	/* A key that moves nothing. */
	return -1;
}

/* Gives the inputType of an edit of a host. */
static const char *
editing_input_type(
	int edit,
	int composing)
{
	/* A deletion by its direction. */
	if (edit == BIND_EDIT_BACKWARD)
		return "deleteContentBackward";
	if (edit == BIND_EDIT_FORWARD)
		return "deleteContentForward";

	/* A text, typed or composed. */
	if (composing)
		return "insertCompositionText";
	return "insertText";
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

/* Finds a node's first box in the page's own layout through its index (a layout_box_lookup whose context is the page). */
static const struct layout_box *
editing_page_lookup(
	void *context,
	const struct dom_node *node)
{
	const struct layout_box *box;

	/* The page's index. */
	box = page_first_box(context, node);

	/* The box, or none. */
	return box;
}
