/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Selecting the page's text with the pointer: a press of the main button (or
 * a tap) and the drag after it, in the document pressed.  This file decides
 * what a press can select and finds the boundary points under the pointer in
 * the layout; the selection itself, selectstart included, is the prelude's
 * (selection-pointer.js).
 *
 * A press on a text field empties the document's selection; one on another
 * control, an iframe, a link (one in an editing host excepted), an image, a
 * canvas, a video or another draggable element, or on text kept from being
 * selected (user-select none, outside the editing hosts) leaves it.  A press
 * inside the selection waits: the pointer moving from it drags the selected
 * text out, when the program takes drags and the mouse's main button alone
 * moves it, and otherwise begins a new selection there; a release empties the
 * selection (or puts the caret there in an editing host).  A drag that began in an editing host stays in it; one that
 * began outside stops before a host it reaches.  The pointer outside the view
 * counts as at its edge.
 *
 * A second press of the mouse selects the word there and a third the
 * paragraph, which a drag then extends by; a press with shift extends from
 * where the selection started; text of user-select all is taken whole.
 *
 * A drag held at or beyond an edge of the page, or of a scroller or frame that
 * holds the press, scrolls it while the pointer waits, the innermost that can
 * move first, and the selection follows.
 */

#include "page/page.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* How many pixels inside an edge a drag held there begins to scroll from (a quarter of a small box at most). */
#define SELECTING_BELT	20

/* What a press on a node may do with the selection: leave it, empty it (a text field), or select. */
enum selecting_press {
	SELECTING_LEAVE,
	SELECTING_EMPTY,
	SELECTING_START
};

static int selecting_press_on(struct page *page, struct dom_node *hit, enum selecting_press *what);
static void selecting_keep(struct page *page, struct dom_node *hit, const struct page_pointer *pointer);
static int selecting_none(struct page *page, struct dom_node *hit, int *none);
static int selecting_begin(struct page *page, int how);
static int selecting_extend(struct page *page, int x, int y);
static int selecting_at(struct page *page, int x, int y, int how, int *answer);
static int selecting_point(struct page *page, struct dom_node *pressed, int x, int y, int how, int *answer);
static int selecting_shown(struct page *page);
static int selecting_drag_out(struct page *page, const struct page_pointer *pointer, int *dragged);
static void selecting_clamp(const struct page *page, const struct page_pointer *pointer, int *x, int *y);
static void selecting_arm(struct page *page);
static double selecting_past(double place, double size);
static int selecting_box_past(struct page *page, struct dom_node *scroller, double *past_x, double *past_y);
static int selecting_scroll_axis(struct page *page, int across, double sign);

/*
 * Begins to select for the main button's press or a tap, after it moved the
 * focus (the default action of a mousedown): selectstart, then the caret
 * where it landed (focus is the element the press moved the focus to; a host
 * whose focus the page's listeners took away gets no caret).  A press inside
 * the host composed in ends the composition first.
 */
int
page_selecting_press(
	struct page *page,
	const struct page_pointer *pointer,
	const struct dom_element *focus)
{
	struct dom_node *hit;
	struct dom_element *host;
	struct dom_element *focused;
	enum selecting_press what;
	int offset_x;
	int offset_y;
	int found;
	int taken;
	int error;
	int how;

	/* A drag whose release never came is over. */
	page_selecting_forget(page);

	/* A composition in the host pressed ends before the caret moves. */
	error = page_editing_press_ends(page, pointer->x, pointer->y);
	if (error != 0)
		return error;

	/* What the press is on, as the layout now has it (listeners may have changed the page): the root element where no box is. */
	found = page_layout_current(page);
	if (!found)
		return 0;
	hit = page_hit_node(page, pointer->x, pointer->y, &offset_x, &offset_y);
	if (hit == NULL)
		hit = page_input_element_at(page, pointer->x, pointer->y, 0);
	if (hit == NULL)
		return 0;

	/* A press on a PDF viewer's pages selects in the PDF's own text, which the viewer holds. */
	error = page_pdf_select_press(page, hit, pointer, &taken);
	if (error != 0)
		return error;
	if (taken) {
		selecting_keep(page, hit, pointer);
		page->selecting.pdf = 1;
		page->selecting.pending = 1;
		return 0;
	}

	/* What it may do with the selection. */
	error = selecting_press_on(page, hit, &what);
	if (error != 0)
		return error;
	if (what == SELECTING_LEAVE)
		return 0;
	if (what == SELECTING_EMPTY) {
		error = bind_selection_place(page_input_window(page, hit), NULL, 0);
		return error;
	}

	/* The focus of the host pressed, which the page's listeners may have taken away. */
	host = page_editing_host_of_node(hit);
	focused = page_focused_element(page);
	if (host != NULL && focused != focus)
		return 0;

	/* The press is kept for the drag and the release. */
	selecting_keep(page, hit, pointer);

	/* The mouse's shift extends, its second press takes the word and its third the paragraph. */
	how = BIND_SELECT_START;
	if (pointer->contact == 0U) {
		if ((pointer->modifiers & BIND_MOD_SHIFT) != 0U)
			how |= BIND_SELECT_EXTEND;
		if (pointer->clicks == 2)
			how |= BIND_SELECT_WORD;
		if (pointer->clicks >= 3)
			how |= BIND_SELECT_PARAGRAPH;
	}

	/* The selection begins where the press landed; a plain press inside it keeps it, and so does one that asks for a menu. */
	if (how == BIND_SELECT_START || pointer->button == BROWSER_BUTTON_SECONDARY)
		how |= BIND_SELECT_KEEP;
	error = selecting_begin(page, how);
	if (error != 0)
		return error;

	/* Succeeded: the press is carried out. */
	return 0;
}

/*
 * Places the focus and the selection for a press of the secondary button, or
 * a finger's long press, before the program shows a menu: as the main
 * button's press does, but a press inside the selection keeps it and no drag
 * follows.  A finger takes the word at the point.  Returns 0, or an errno
 * value.
 */
int
page_menu_press(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct page_pointer placed;
	int error;

	/* One plain press of its own: no finger, no key, one click; a finger takes the word as a second click does. */
	placed = *pointer;
	placed.contact = 0U;
	placed.modifiers = 0U;
	placed.clicks = 1;
	if (pointer->contact != 0U)
		placed.clicks = 2;

	/* The focus and the selection go where a press of the main button would put them. */
	if (pointer->contact == 0U)
		error = page_focus_pressed(page, &placed);
	else
		error = page_focus_at(page, &placed);

	/* No drag follows the press, whatever came of it: the selection stays as the press left it. */
	page_selecting_forget(page);
	if (error != 0)
		return error;

	/* Succeeded: the press is placed. */
	return 0;
}

/*
 * Extends the selection to where the pointer moved with the main button held
 * (a canceled mousemove does not stop it); a move with the button let go ends
 * the drag.
 */
int
page_selecting_drag(
	struct page *page,
	const struct page_pointer *pointer)
{
	int dragged;
	int shown;
	int moved_x;
	int moved_y;
	int x;
	int y;
	int error;

	/* A drag in a text control is the control's own (form.c). */
	if (page->text_drag.element != NULL) {
		error = page_text_drag(page, pointer);
		if (error != 0)
			return error;
		return 0;
	}

	/* Only while a press drags. */
	if (page->selecting.node == NULL)
		return 0;
	if ((pointer->buttons & 1U) == 0U) {
		page_selecting_forget(page);
		return 0;
	}

	/* Where the pointer is in the view, outside it too, for the scroll of a drag held there. */
	page->selecting.client_x = pointer->client_x;
	page->selecting.client_y = pointer->client_y;
	page->selecting.shift_x = pointer->x - pointer->client_x;

	/* The place, within the view; the same place as before changes nothing. */
	selecting_clamp(page, pointer, &x, &y);
	if (x == page->selecting.last_x && y == page->selecting.last_y)
		return 0;
	page->selecting.last_x = x;
	page->selecting.last_y = y;

	/* The node pressed must still be shown. */
	shown = selecting_shown(page);
	if (!shown) {
		page_selecting_forget(page);
		return 0;
	}

	/* A press on a PDF's pages selects once the pointer has moved from it. */
	if (page->selecting.pdf && page->selecting.pending) {
		moved_x = abs(pointer->client_x - page->selecting.press_client_x);
		moved_y = abs(pointer->client_y - page->selecting.press_client_y);
		if (moved_x <= PAGE_DRAG_SLOP && moved_y <= PAGE_DRAG_SLOP)
			return 0;
		page->selecting.pending = 0;
	}

	/* A press inside the selection drags its text out, or begins a new selection, once the pointer moves from it. */
	if (page->selecting.pending) {
		moved_x = abs(pointer->client_x - page->selecting.press_client_x);
		moved_y = abs(pointer->client_y - page->selecting.press_client_y);
		if (moved_x <= PAGE_DRAG_SLOP && moved_y <= PAGE_DRAG_SLOP)
			return 0;
		error = selecting_drag_out(page, pointer, &dragged);
		if (error != 0)
			return error;

		/* The program has the text: the page does no more with the press. */
		if (dragged) {
			page_selecting_forget(page);
			return 0;
		}

		/* A listener of dragstart may have changed the page under the press. */
		shown = 0;
		if (page->selecting.node != NULL)
			shown = selecting_shown(page);
		if (!shown) {
			page_selecting_forget(page);
			return 0;
		}

		error = selecting_begin(page, BIND_SELECT_START);
		if (error != 0)
			return error;
		if (page->selecting.node == NULL)
			return 0;
	}

	/* The selection goes from where it began to here. */
	error = selecting_extend(page, x, y);
	if (error != 0)
		return error;

	/* A drag held at an edge scrolls on. */
	selecting_arm(page);

	/* Succeeded: the selection follows the pointer. */
	return 0;
}

/*
 * Ends the drag at the release of the main button, after the click: the
 * selection reaches the place of the release; a press inside the selection
 * that never moved empties it, or puts the caret there in an editing host.
 */
int
page_selecting_release(
	struct page *page,
	const struct page_pointer *pointer)
{
	int answer;
	int shown;
	int x;
	int y;
	int error;

	/* A drag in a text control ends itself. */
	if (page->text_drag.element != NULL) {
		error = page_text_release(page, pointer);
		if (error != 0)
			return error;
		return 0;
	}

	/* Only a press that drags has something to end. */
	if (page->selecting.node == NULL)
		return 0;
	shown = selecting_shown(page);
	if (!shown) {
		page_selecting_forget(page);
		return 0;
	}

	/* A press on a PDF's pages that never moved is over: the viewer emptied its selection at the press. */
	if (page->selecting.pdf && page->selecting.pending) {
		page_selecting_forget(page);
		return 0;
	}

	/* A press inside the selection that stayed, else the last step of the drag. */
	error = 0;
	if (page->selecting.pending) {
		error = selecting_at(page, page->selecting.press_x, page->selecting.press_y, BIND_SELECT_DROP, &answer);
	} else {
		selecting_clamp(page, pointer, &x, &y);
		if (x != page->selecting.last_x || y != page->selecting.last_y)
			error = selecting_extend(page, x, y);
	}
	page_selecting_forget(page);
	if (error != 0)
		return error;

	/* Succeeded: the drag is over. */
	return 0;
}

/*
 * Takes one step of the scroll of a drag held at an edge (scroll_due came):
 * what holds the press scrolls that way and the selection goes on to the
 * place now under the pointer.  The next step is due while something moved;
 * with nothing to move, the pointer's next move asks again.  Returns 0 or an
 * errno.
 */
int
page_selecting_scroll(
	struct page *page)
{
	struct page_pointer pointer;
	int shown;
	int found;
	int moved;
	int step;
	int x;
	int y;
	int error;

	/* Only while a press drags, and not while it waits inside the selection. */
	page->selecting.scroll_due = 0.0;
	if (page->selecting.node == NULL || page->selecting.pending)
		return 0;

	/* The node pressed must still be shown, and the page laid out. */
	shown = selecting_shown(page);
	if (!shown) {
		page_selecting_forget(page);
		return 0;
	}
	found = page_layout_current(page);
	if (!found)
		return 0;

	/* Up, down, left and right. */
	moved = 0;
	step = selecting_scroll_axis(page, 0, -1.0);
	moved |= step;
	step = selecting_scroll_axis(page, 0, 1.0);
	moved |= step;
	step = selecting_scroll_axis(page, 1, -1.0);
	moved |= step;
	step = selecting_scroll_axis(page, 1, 1.0);
	moved |= step;
	if (!moved)
		return 0;

	/* The pointer's place in the document as it has scrolled, within the view. */
	memset(&pointer, 0, sizeof(pointer));
	pointer.client_x = page->selecting.client_x;
	pointer.client_y = page->selecting.client_y;
	pointer.x = page->selecting.client_x + page->selecting.shift_x;
	pointer.y = page->selecting.client_y + (int)page->scroll_y;
	selecting_clamp(page, &pointer, &x, &y);
	page->selecting.last_x = x;
	page->selecting.last_y = y;
	error = selecting_extend(page, x, y);
	if (error != 0)
		return error;

	/* The drag goes on, unless the page's selection ended it. */
	if (page->selecting.node != NULL)
		page->selecting.scroll_due = page->now + PAGE_LIST_SCROLL_MS;

	/* Succeeded: the step is taken. */
	return 0;
}

/*
 * Tells whether the press that clicks a node made a selection of text there: its document has a range selected, the
 * press was not a plain one inside a range that was there before, and text at the node can be selected.  Returns 0 or an
 * errno.
 */
int
page_selecting_made(
	struct page *page,
	struct dom_node *node,
	int *made)
{
	enum selecting_press what;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	int backward;
	int found;
	int error;

	/* A press inside the selection that stayed there is a plain click. */
	*made = 0;
	if (page->selecting.pending)
		return 0;

	/* Nor does one select where the page, a link or a control keeps text from it. */
	error = selecting_press_on(page, node, &what);
	if (error != 0)
		return error;
	if (what != SELECTING_START)
		return 0;

	/* The selection of the node's document, which the release has not ended yet. */
	start = NULL;
	end = NULL;
	start_offset = 0;
	end_offset = 0;
	found = bind_selection_points(page_input_window(page, node), &start, &start_offset, &end, &end_offset, &backward);

	/* Succeeded: a range is one with two ends. */
	if (found && (start != end || start_offset != end_offset))
		*made = 1;
	return 0;
}

/* Ends the drag, keeping the selection as it is. */
void
page_selecting_forget(
	struct page *page)
{
	/* Nothing is pressed, in the page or in a text control. */
	memset(&page->selecting, 0, sizeof(page->selecting));
	page_text_forget(page);
}

/* The text and HTML of the selection of node's document (page.h). */
int
page_selection_forms(
	struct page *page,
	struct dom_node *node,
	struct bind_clipboard_data *data,
	int *some)
{
	const struct browser_clipboard_item *plain;
	int error;

	/* The forms a copy would give. */
	*some = 0;
	error = bind_clipboard_selection(page_input_window(page, node), data);
	if (error != 0) {
		bind_clipboard_data_release(data);
		return error;
	}

	/* Text too long for the clipboard is none. */
	plain = bind_clipboard_data_find(data, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
	if (plain == NULL || plain->length == 0U) {
		bind_clipboard_data_release(data);
		return 0;
	}

	/* Succeeded: the caller releases them. */
	*some = 1;
	return 0;
}

/* Tells whether a point of the page is in the selection of node's document (page.h). */
int
page_selection_holds(
	struct page *page,
	struct dom_node *node,
	int x,
	int y,
	int *holds)
{
	int answer;
	int error;

	/* The boundary point nearest it, and whether the selection covers it. */
	*holds = 0;
	error = selecting_point(page, node, x, y, BIND_SELECT_HOLDS, &answer);
	if (error != 0)
		return error;
	*holds = answer == BIND_SELECT_KEPT;

	/* Succeeded: the answer is told. */
	return 0;
}

/* Sets where the selected text goes when the pointer drags it out (NULL: it is not dragged). */
void
page_set_drag_text(
	struct page *page,
	int (*drag_text)(void *context, struct page *page, const struct bind_clipboard_data *data),
	void *context)
{
	page->drag_text = drag_text;
	page->drag_context = context;
}

/*
 * Drags the selected text out, for a move of the mouse's main button alone,
 * without Shift, from a press still inside the selection it was in.  *dragged
 * says whether the press became a drag.  The text's forms are those a copy
 * would give, which is not one, so the clipboard stays.  A page that fires
 * the events of its drags starts one (dragstart); the page of a frame of
 * another agent gives the forms to the program and fires none.
 */
static int
selecting_drag_out(
	struct page *page,
	const struct page_pointer *pointer,
	int *dragged)
{
	struct bind_clipboard_data data;
	struct page_pointer press;
	int answer;
	int some;
	int error;

	/* Only a program that takes drags, and only the mouse's main button alone. */
	*dragged = 0;
	if ((page->drag_text == NULL && page->drag_start == NULL) || pointer->contact != 0U)
		return 0;
	if (pointer->buttons != 1U || (pointer->modifiers & BIND_MOD_SHIFT) != 0U)
		return 0;

	/* The press must still be inside the selection, which the page may have changed since. */
	error = selecting_at(page, page->selecting.press_x, page->selecting.press_y, BIND_SELECT_INSIDE, &answer);
	if (error != 0 || page->selecting.node == NULL)
		return error;
	if (answer != BIND_SELECT_KEPT)
		return 0;

	/* Its text and HTML; text too long for the clipboard is none, and then nothing is dragged. */
	error = page_selection_forms(page, page->selecting.node, &data, &some);
	if (error != 0 || !some)
		return error;

	/* A page that fires the events of its drags starts one at the node pressed, from the press. */
	if (page->drag_start != NULL) {
		memset(&press, 0, sizeof(press));
		press.x = page->selecting.press_x;
		press.y = page->selecting.press_y;
		press.client_x = page->selecting.press_client_x;
		press.client_y = page->selecting.press_client_y;
		press.modifiers = pointer->modifiers;
		error = page_drag_start(page, page->selecting.node, &data, &press, pointer, dragged);
		bind_clipboard_data_release(&data);
		if (error != 0)
			return error;
		return 0;
	}

	/* The program takes them. */
	error = page->drag_text(page->drag_context, page, &data);
	bind_clipboard_data_release(&data);
	if (error != 0)
		return error;

	/* Succeeded: the text was given to drag. */
	*dragged = 1;
	return 0;
}

/* Tells what a press on a node may do with the selection. */
static int
selecting_press_on(
	struct page *page,
	struct dom_node *hit,
	enum selecting_press *what)
{
	struct dom_node *walk;
	struct dom_element *element;
	struct vm_string *href;
	int in_document;
	int draggable;
	int pictured;
	int iframe;
	int anchor;
	int edited;
	int link;
	int kind;
	int none;
	int error;

	/* A node taken out of the document is not selected. */
	*what = SELECTING_LEAVE;
	in_document = dom_is_connected(hit);
	if (!in_document)
		return 0;

	/* The node and what holds it: controls, iframes, pictures, and what a press would drag. */
	for (walk = hit; walk != NULL; walk = dom_flat_parent(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;

		/* A text field has its own selection; another control keeps the document's. */
		kind = dom_control_kind(element);
		if (kind == DOM_CONTROL_TEXT || kind == DOM_CONTROL_PASSWORD || kind == DOM_CONTROL_TEXTAREA) {
			*what = SELECTING_EMPTY;
			return 0;
		}
		iframe = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IFRAME);
		if (kind != DOM_CONTROL_NONE || iframe)
			return 0;

		/* A picture, a canvas or a video is what is pressed: the page takes the drag on it as its own. */
		pictured = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IMG);
		if (!pictured)
			pictured = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_CANVAS);
		if (!pictured)
			pictured = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_VIDEO);
		if (pictured)
			return 0;

		/* A link is dragged, except one being edited. */
		link = 0;
		anchor = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_A);
		if (!anchor && element->ns == DOM_NS_SVG)
			anchor = vm_string_equal_ascii(element->local_name, "a");
		if (anchor) {
			href = dom_attribute_ascii(element, "href");
			if (href != NULL)
				link = 1;
		}
		edited = dom_element_edited(element);
		if (link && !edited)
			return 0;

		/* So are draggable elements. */
		draggable = bind_element_draggable(element);
		if (draggable && !link)
			return 0;
	}

	/* Text the page keeps from being selected. */
	error = selecting_none(page, hit, &none);
	if (error != 0)
		return error;
	if (none)
		return 0;

	/* Succeeded: the press selects. */
	*what = SELECTING_START;
	return 0;
}

/* Keeps a press that may select, for its drag and its release. */
static void
selecting_keep(
	struct page *page,
	struct dom_node *hit,
	const struct page_pointer *pointer)
{
	/* The node pressed, and the press's place in the view and in the document. */
	page->selecting.node = hit;
	page->selecting.press_client_x = pointer->client_x;
	page->selecting.press_client_y = pointer->client_y;
	page->selecting.press_x = pointer->x;
	page->selecting.press_y = pointer->y;
	page->selecting.last_x = pointer->x;
	page->selecting.last_y = pointer->y;
	page->selecting.client_x = pointer->client_x;
	page->selecting.client_y = pointer->client_y;
	page->selecting.shift_x = pointer->x - pointer->client_x;
}

/* Tells whether a press on a node is on text kept from being selected: the computed user-select is none, and it is not edited. */
static int
selecting_none(
	struct page *page,
	struct dom_node *hit,
	int *none)
{
	struct dom_element *host;
	struct dom_node *walk;
	struct layout_tree *tree;
	const struct layout_box *box;
	struct css_style *style;
	layout_unit left;
	layout_unit top;
	int found;
	int error;

	/* What is edited is selected, whatever its property says. */
	*none = 0;
	host = page_editing_host_of_node(hit);
	if (host != NULL)
		return 0;

	/* The value of its box, which text takes from its element. */
	box = NULL;
	found = page_frame_tree(page, hit->document, &tree, &left, &top);
	if (found)
		box = layout_box_of(tree, hit);
	if (box != NULL) {
		if (box->style->user_select == CSS_USER_SELECT_NONE)
			*none = 1;
		return 0;
	}

	/* Without a box (display: contents), its element's computed value. */
	for (walk = hit; walk != NULL && walk->type != DOM_ELEMENT; walk = dom_flat_parent(walk))
		continue;
	if (walk == NULL)
		return 0;
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = page_computed_style(page, (struct dom_element *)walk, style);
	if (error == 0 && style->user_select == CSS_USER_SELECT_NONE)
		*none = 1;
	free(style);
	if (error != 0 && error != ENOENT)
		return error;

	/* Succeeded: the value is told. */
	return 0;
}

/* Begins the selection at the press's place (BIND_SELECT_START, with BIND_SELECT_KEEP for a press), or waits when it is inside it. */
static int
selecting_begin(
	struct page *page,
	int how)
{
	int answer;
	int error;

	/* The caret there, after selectstart. */
	error = selecting_at(page, page->selecting.press_x, page->selecting.press_y, how, &answer);
	if (error != 0) {
		page_selecting_forget(page);
		return error;
	}

	/* A refused one, or one whose node the listeners took away, is no drag. */
	if (answer == BIND_SELECT_REFUSED) {
		page_selecting_forget(page);
		return 0;
	}
	page->selecting.pending = 0;
	if (answer == BIND_SELECT_KEPT)
		page->selecting.pending = 1;

	/* Succeeded: the drag may go on. */
	return 0;
}

/* Extends the selection to a place of the document, unless the page put another selection since. */
static int
selecting_extend(
	struct page *page,
	int x,
	int y)
{
	int answer;
	int error;

	/* A PDF's text is selected by its viewer. */
	if (page->selecting.pdf) {
		page_pdf_select_to(page, x, y);
		return 0;
	}

	/* From where it began to here. */
	error = selecting_at(page, x, y, BIND_SELECT_EXTEND, &answer);
	if (error != 0) {
		page_selecting_forget(page);
		return error;
	}

	/* A selection the page made ends the drag. */
	if (answer == BIND_SELECT_REFUSED)
		page_selecting_forget(page);

	/* Succeeded: the selection is extended, or left. */
	return 0;
}

/* Selects (BIND_SELECT_*) at a place of the document, in the pressed node's document (selecting_point). */
static int
selecting_at(
	struct page *page,
	int x,
	int y,
	int how,
	int *answer)
{
	int error;

	/* The node the press landed on. */
	error = selecting_point(page, page->selecting.node, x, y, how, answer);
	if (error != 0)
		return error;

	/* Succeeded: the answer is told. */
	return 0;
}

/*
 * Selects (BIND_SELECT_*) at a place of the document of the node pressed:
 * inside the host pressed when the press was in one.  *answer is what came of
 * it, refused when there is no place there.
 */
static int
selecting_point(
	struct page *page,
	struct dom_node *pressed,
	int x,
	int y,
	int how,
	int *answer)
{
	struct dom_node *node;
	struct dom_element *host;
	const struct dom_node *root;
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	layout_unit point_x;
	layout_unit point_y;
	size_t offset;
	int found;
	int error;

	/* The layout of the document pressed (an iframe's is placed on the page apart), as it is now. */
	*answer = BIND_SELECT_REFUSED;
	found = page_layout_current(page);
	if (!found)
		return 0;
	point_x = (layout_unit)x * LAYOUT_UNIT;
	point_y = (layout_unit)y * LAYOUT_UNIT;
	found = page_frame_tree_at(page, pressed->document, point_x, point_y, &tree, &left, &top);
	if (!found)
		return 0;

	/* The boundary point nearest it, within the host pressed. */
	host = page_editing_host_of_node(pressed);
	root = NULL;
	if (host != NULL)
		root = &host->node;
	node = NULL;
	offset = 0;
	found = page_tree_position_at(tree, root, point_x - left, point_y - top, &node, &offset);
	if (!found && host != NULL) {
		node = &host->node;
		offset = 0;
		found = 1;
	}
	if (!found || offset > 0xffffffffU)
		return 0;

	/* The prelude's selection does the rest. */
	error = bind_selection_point(page_input_window(page, pressed), node, (uint32_t)offset, pressed, how, answer);
	if (error != 0)
		return error;

	/* Succeeded: the answer is told. */
	return 0;
}

/* Tells whether the node pressed is still in a document the page shows. */
static int
selecting_shown(
	struct page *page)
{
	const struct dom_node *node;
	int connected;
	int shown;

	/* In its document, which the page shows. */
	node = page->selecting.node;
	connected = dom_is_connected(node);
	if (!connected)
		return 0;
	(void)page_frame_owner(page, node->document, &shown);
	return shown;
}

/* Gives the pointer's place in the document, moved to the view's edge when the pointer is outside the view. */
static void
selecting_clamp(
	const struct page *page,
	const struct page_pointer *pointer,
	int *x,
	int *y)
{
	int client_x;
	int client_y;
	int width;
	int height;

	/* The view's size, in the pixels of the pointer. */
	width = (int)layout_to_px(page->layout.viewport_width);
	height = (int)layout_to_px(page->layout.viewport_height);

	/* Within the view. */
	client_x = pointer->client_x;
	if (client_x >= width && width > 0)
		client_x = width - 1;
	if (client_x < 0)
		client_x = 0;
	client_y = pointer->client_y;
	if (client_y >= height && height > 0)
		client_y = height - 1;
	if (client_y < 0)
		client_y = 0;

	/* In the document, scrolled as the pointer's place is. */
	*x = pointer->x + (client_x - pointer->client_x);
	*y = pointer->y + (client_y - pointer->client_y);
}

/*
 * Sets the next step of a drag's scroll, once the pointer has moved from the
 * press: a press near an edge alone scrolls nothing, and a step already due
 * is not put off.
 */
static void
selecting_arm(
	struct page *page)
{
	int moved_x;
	int moved_y;

	/* Only a drag under way, with no step waiting. */
	if (page->selecting.node == NULL || page->selecting.pending || page->selecting.scroll_due != 0.0)
		return;

	/* Away from where it was pressed. */
	moved_x = abs(page->selecting.client_x - page->selecting.press_client_x);
	moved_y = abs(page->selecting.client_y - page->selecting.press_client_y);
	if (moved_x <= PAGE_DRAG_SLOP && moved_y <= PAGE_DRAG_SLOP)
		return;
	page->selecting.scroll_due = page->now + PAGE_LIST_SCROLL_MS;
}

/*
 * Reports how far a point at place (from the start of something size long) is
 * past the belt inside its near edge (negative) or its far edge (positive), in
 * pixels; 0 between the belts.
 */
static double
selecting_past(
	double place,
	double size)
{
	double belt;

	if (size <= 0.0)
		return 0.0;

	/* The belts of a small thing are a quarter of it, so that they never meet. */
	belt = SELECTING_BELT;
	if (belt > size / 4.0)
		belt = size / 4.0;
	if (place < belt)
		return place - belt;
	if (place + belt + 1.0 > size)
		return place + belt + 1.0 - size;

	return 0.0;
}

/*
 * Reports how far the pointer is past the belts of a scroller, sideways and
 * down, in pixels: the padding box of an element, or the content box of the
 * iframe that shows a frame's document.  Returns 0 when it cannot be told.
 */
static int
selecting_box_past(
	struct page *page,
	struct dom_node *scroller,
	double *past_x,
	double *past_y)
{
	struct dom_node *node;
	struct dom_element *owner;
	struct layout_tree *tree;
	const struct layout_box *box;
	layout_unit left;
	layout_unit top;
	layout_unit content_x;
	layout_unit content_y;
	layout_unit x;
	layout_unit y;
	layout_unit width;
	layout_unit height;
	int shown;
	int placed;
	int found;

	*past_x = 0.0;
	*past_y = 0.0;

	/* What is seen of a frame's document is its iframe. */
	node = scroller;
	if (scroller->type != DOM_ELEMENT) {
		owner = page_frame_owner(page, scroller->document, &shown);
		if (owner == NULL)
			return 0;
		node = &owner->node;
	}

	/* The pointer's point in the document that holds it. */
	x = (layout_unit)(page->selecting.client_x + page->selecting.shift_x) * LAYOUT_UNIT;
	y = (layout_unit)(page->selecting.client_y + (int)page->scroll_y) * LAYOUT_UNIT;
	placed = page_frame_tree_at(page, node->document, x, y, &tree, &left, &top);
	if (!placed)
		return 0;
	x -= left;
	y -= top;

	/* Its box, and the point as the box is laid out. */
	box = layout_box_of(tree, node);
	if (box == NULL)
		return 0;
	found = page_box_content_origin(tree, box, node, &content_x, &content_y);
	if (!found)
		return 0;
	found = layout_point_into(box, &x, &y);
	if (!found)
		return 0;

	/* The point from the box's start, and the box's size. */
	x -= content_x;
	y -= content_y;
	width = box->width;
	height = box->height;
	if (scroller->type == DOM_ELEMENT) {
		x += box->padding[CSS_LEFT];
		y += box->padding[CSS_TOP];
		width += box->padding[CSS_LEFT] + box->padding[CSS_RIGHT];
		height += box->padding[CSS_TOP] + box->padding[CSS_BOTTOM];
	}

	/* Succeeded: the two distances. */
	*past_x = selecting_past((double)layout_to_px(x), (double)layout_to_px(width));
	*past_y = selecting_past((double)layout_to_px(y), (double)layout_to_px(height));
	return 1;
}

/*
 * Scrolls one way (across 1: sideways; sign -1 or 1) what the pointer is past
 * the edge of: the innermost scroller around the press that can move that way
 * and the pointer is past, else those around it, the page last.  Returns
 * whether one moved.
 */
static int
selecting_scroll_axis(
	struct page *page,
	int across,
	double sign)
{
	struct dom_node *node;
	struct dom_node *scroller;
	struct dom_element *owner;
	double height;
	double past_x;
	double past_y;
	double past;
	int found;
	int shown;
	int moved;

	/* From the node pressed, one scroller further out each time round. */
	node = page->selecting.node;
	while (node != NULL) {
		/* The next scroller that can move this way, out from here. */
		scroller = page_scroll_find(page, node, across ? sign : 0.0, across ? 0.0 : sign, NULL);
		if (scroller == NULL) {
			/* Only the page is left, which the view shows no sideways scroll of. */
			if (across)
				return 0;
			height = (double)(int)layout_to_px(page->layout.viewport_height);
			past = selecting_past(page->selecting.client_y, height);
			if (past * sign <= 0.0)
				return 0;
			moved = page_scroll_own(page, 1, 0.0, past);
			if (!moved)
				return 0;

			/* The view takes the page's scroll from here. */
			page->scroll_requested = 1;
			return 1;
		}

		/* It moves when the pointer is past its edge on that side. */
		found = selecting_box_past(page, scroller, &past_x, &past_y);
		past = 0.0;
		if (found)
			past = across ? past_x : past_y;
		if (past * sign > 0.0) {
			moved = page_scroll_move(page, scroller, across ? past : 0.0, across ? 0.0 : past, NULL);
			return moved;
		}

		/* Out of it: the element around a scroller, or the iframe that shows a frame's document. */
		if (scroller->type == DOM_ELEMENT) {
			node = dom_flat_parent(scroller);
		} else {
			node = NULL;
			owner = page_frame_owner(page, scroller->document, &shown);
			if (owner != NULL)
				node = &owner->node;
		}
	}

	/* Nothing moves that way. */
	return 0;
}
