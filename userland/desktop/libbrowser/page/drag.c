/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Dragging over a page and dropping into it.  The page's own drags of its
 * selected text go through the program: it drags them out of its window and
 * gives back what comes over the view (browser_view_drag_*), so that a drag
 * may as well leave the page.
 *
 * A drop goes into a text control that takes typing or into an editing host,
 * where the pointer is; not inside the selection dragged.  What is dragged
 * out of an editing host is moved (Ctrl copies it), and anything else is
 * copied.  A move takes the selection out of its host (deleteByDrag, which
 * can be canceled, and the drop then copies), and the drop puts the text in
 * (insertFromDrop) and selects it.
 */

#include "page/page.h"

#include <errno.h>
#include <string.h>

/* What a drop at a point would go into. */
enum drag_into {
	DRAG_INTO_NOTHING,
	DRAG_INTO_CONTROL,
	DRAG_INTO_HOST
};

/* The target of a drop at a point: what it goes into, the control or the editing host, and the action. */
struct drag_target {
	enum drag_into into;
	struct dom_element *element;
	unsigned action;
};

static int drag_target_at(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, struct drag_target *target);
static int drag_outside_selection(struct page *page, const struct page_pointer *pointer, struct dom_element *host, int *outside);
static int drag_into_control(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, const struct drag_target *target);
static int drag_into_host(struct page *page, const struct bind_clipboard_data *forms, const struct drag_target *target);
static int drag_move_out(struct page *page, unsigned action);

/* Begins the page's own drag of its selection, taken from the editing host given (NULL: from none of this page's). */
void
page_drag_begin(
	struct page *page,
	struct dom_element *source)
{
	/* A drag under way is over. */
	page_drag_end(page);
	page->drag.active = 1;
	page->drag.source = source;
}

/*
 * Tells what a drop of the drag over the page would do at the pointer
 * (*action, a BROWSER_DRAG_*): nothing where nothing takes the text, and for
 * a drag that is not the view's own or once it ended.
 */
int
page_drag_over(
	struct page *page,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms,
	int own,
	unsigned *action)
{
	struct drag_target target;
	int error;

	/* Only the view's own drag under way. */
	*action = BROWSER_DRAG_NONE;
	if (!own || !page->drag.active)
		return 0;

	/* What is at the pointer. */
	error = drag_target_at(page, pointer, forms, &target);
	if (error != 0)
		return error;
	*action = target.action;

	/* Succeeded: the action is told. */
	return 0;
}

/* The drag left the page (or the program's view of it); the drag goes on. */
void
page_drag_leave(
	struct page *page)
{
	/* Nothing of the page's waits for the pointer yet. */
	UNUSED_PARAMETER(page);
}

/*
 * Drops the drag at the pointer, and tells in *action what was done with it
 * (BROWSER_DRAG_NONE: nothing took it).  The page may have changed since the
 * last move over it, so the target is found again.
 */
int
page_drag_drop(
	struct page *page,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms,
	int own,
	unsigned *action)
{
	struct drag_target target;
	int error;

	/* Only the view's own drag under way. */
	*action = BROWSER_DRAG_NONE;
	if (!own || !page->drag.active)
		return 0;

	/* What is at the pointer now. */
	error = drag_target_at(page, pointer, forms, &target);
	if (error != 0 || target.into == DRAG_INTO_NOTHING)
		return error;
	*action = target.action;

	/* The target is kept alive across the listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target.element);
	if (error != 0)
		return error;
	if (target.into == DRAG_INTO_CONTROL)
		error = drag_into_control(page, pointer, forms, &target);
	else
		error = drag_into_host(page, forms, &target);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target.element);
	if (error != 0)
		return error;

	/* Succeeded: the drop is carried out. */
	return 0;
}

/* Ends the drag. */
void
page_drag_end(
	struct page *page)
{
	/* Nothing is dragged. */
	memset(&page->drag, 0, sizeof(page->drag));
}

/*
 * Finds what a drop at the pointer would go into, and the action: a text
 * control that takes typing, or the editing host under the pointer when the
 * point is outside the selection dragged.  For a host, the point is kept as
 * where the drop lands (BIND_SELECT_DRAG_POINT).
 */
static int
drag_target_at(
	struct page *page,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms,
	struct drag_target *target)
{
	const struct browser_clipboard_item *plain;
	const struct browser_clipboard_item *markup;
	struct dom_node *node;
	struct dom_element *element;
	struct dom_element *host;
	int blank;
	int found;
	int drops;
	int kind;
	int rich;
	int outside;
	int error;

	/* Nothing until something takes it. */
	target->into = DRAG_INTO_NOTHING;
	target->element = NULL;
	target->action = BROWSER_DRAG_NONE;

	/* The element under the pointer, in the page as it is now. */
	found = page_layout_current(page);
	if (!found)
		return 0;
	error = page_input_target_at(page, pointer->x, pointer->y, 0, &node, &blank);
	if (error != 0)
		return error;
	if (blank || node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;

	/* The forms a drop would put in. */
	plain = bind_clipboard_data_find(forms, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
	markup = bind_clipboard_data_find(forms, bind_clipboard_types[BIND_CLIPBOARD_HTML]);

	/* A control takes plain text, when it takes typing; one that does not takes nothing, in an editing host too. */
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_NONE) {
		drops = page_control_drops(element);
		if (!drops || plain == NULL)
			return 0;
		target->into = DRAG_INTO_CONTROL;
		target->element = element;
	} else {
		/* An editing host takes its HTML too, unless it is of plain text. */
		host = page_editing_host_of_node(node);
		if (host == NULL)
			return 0;
		rich = !dom_element_editing_plain(host);
		if (plain == NULL && (!rich || markup == NULL))
			return 0;

		/* Not into the selection dragged. */
		error = drag_outside_selection(page, pointer, host, &outside);
		if (error != 0 || !outside)
			return error;
		target->into = DRAG_INTO_HOST;
		target->element = host;
	}

	/* A selection of an editing host is moved, unless Ctrl copies it. */
	target->action = BROWSER_DRAG_COPY;
	if (page->drag.source != NULL && (pointer->modifiers & BIND_MOD_CTRL) == 0U)
		target->action = BROWSER_DRAG_MOVE;

	/* Succeeded: the target is told. */
	return 0;
}

/*
 * Finds the boundary point of an editing host nearest the pointer and keeps
 * it as where a drop would land; *outside says it is not inside the selection.
 */
static int
drag_outside_selection(
	struct page *page,
	const struct page_pointer *pointer,
	struct dom_element *host,
	int *outside)
{
	struct dom_node *node;
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	layout_unit point_x;
	layout_unit point_y;
	size_t offset;
	int found;
	int answer;
	int error;

	/* The layout of the host's document (an iframe's is placed on the page apart). */
	*outside = 0;
	point_x = (layout_unit)pointer->x * LAYOUT_UNIT;
	point_y = (layout_unit)pointer->y * LAYOUT_UNIT;
	found = page_frame_tree_at(page, host->node.document, point_x, point_y, &tree, &left, &top);
	if (!found)
		return 0;

	/* The boundary point in the host, its start where the pointer is on no text of it. */
	node = NULL;
	offset = 0;
	found = layout_position_at(tree, &host->node, point_x - left, point_y - top, &node, &offset);
	if (!found) {
		node = &host->node;
		offset = 0;
	}
	if (offset > 0xffffffffU)
		return 0;

	/* The prelude keeps it, and tells whether it is in the selection. */
	error = bind_selection_point(page_input_window(page, node), node, (uint32_t)offset, node, BIND_SELECT_DRAG_POINT, &answer);
	if (error != 0)
		return error;
	*outside = answer == BIND_SELECT_DONE;

	/* Succeeded: the point is kept. */
	return 0;
}

/* Drops into a text control at the boundary under the pointer: the focus, the move's deletion, then the text. */
static int
drag_into_control(
	struct page *page,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms,
	const struct drag_target *target)
{
	const struct browser_clipboard_item *plain;
	struct wb_units text;
	size_t offset;
	int found;
	int error;

	/* Where the drop lands, found before the page's listeners can move the control. */
	error = page_control_place(page, target->element, pointer->x, pointer->y, &offset, &found);
	if (error != 0 || !found)
		return error;

	/* The text. */
	plain = bind_clipboard_data_find(forms, bind_clipboard_types[BIND_CLIPBOARD_PLAIN]);
	wb_units_init(&text);
	error = wb_utf8_to_units(plain->data, plain->length, &text);

	/* The focus, then a move's deletion, then the text into the control when it still has the focus. */
	if (error == 0)
		error = page_focus_drag(page, target->element);
	if (error == 0)
		error = drag_move_out(page, target->action);
	if (error == 0)
		error = page_control_drop(page, target->element, offset, &text);
	wb_units_release(&text);
	if (error != 0)
		return error;

	/* Succeeded: the control has the text, or refused it. */
	return 0;
}

/* Drops into an editing host at the point kept: the move's deletion, the focus, then the text. */
static int
drag_into_host(
	struct page *page,
	const struct bind_clipboard_data *forms,
	const struct drag_target *target)
{
	struct dom_element *host;
	struct bind_window *window;
	int connected;
	int answer;
	int error;

	/* A move's deletion first: the point kept moves with it. */
	error = drag_move_out(page, target->action);
	if (error != 0)
		return error;

	/* The host must still be there and edited after the listeners. */
	host = target->element;
	connected = dom_is_connected(&host->node);
	if (!connected || dom_editing_host_of(host) != host)
		return 0;

	/* The focus, which its listeners may move on. */
	error = page_focus_drag(page, host);
	if (error != 0)
		return error;
	if (page_editing_host(page) != host)
		return 0;

	/* The caret at the point kept, and the text there. */
	window = page_input_window(page, &host->node);
	error = bind_selection_point(window, &host->node, 0, &host->node, BIND_SELECT_DRAG_PUT, &answer);
	if (error != 0 || answer != BIND_SELECT_DONE)
		return error;
	error = page_editing_drop(page, host, forms);
	if (error != 0)
		return error;

	/* What went in is selected; where it cannot be told, the caret stays. */
	if (page_editing_host(page) != host)
		return 0;
	error = bind_selection_point(window, &host->node, 0, &host->node, BIND_SELECT_DRAG_SPAN, &answer);
	if (error != 0)
		return error;

	/* Succeeded: the host has the text, or refused it. */
	return 0;
}

/* Takes the dragged selection out of its editing host, for a move. */
static int
drag_move_out(
	struct page *page,
	unsigned action)
{
	int error;

	/* Only a move out of a host. */
	if (action != BROWSER_DRAG_MOVE || page->drag.source == NULL)
		return 0;
	error = page_editing_drag_out(page, page->drag.source);
	if (error != 0)
		return error;

	/* Succeeded: the selection is moved out, or a listener kept it. */
	return 0;
}
