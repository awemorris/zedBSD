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
 * may as well leave the page.  A drag from outside the page is told of first
 * (page_drag_offer_types, then page_drag_offer_items or page_drag_offer_files
 * at its drop); it has no source node, so no drag or dragend is fired, allows
 * every operation, and is over with its drop or when it leaves the view.
 *
 * A drag that offers URLs may bring files: it shows "Files" while over the
 * page, though they are read only once dropped.  A drop of files waits for
 * them to be read (page_drag_process), and until then nothing else reaches the
 * drag; only a listener that canceled dragover, or a file input, takes them.
 * The drop then reads the Files, and a file input the drop did not cancel
 * takes them.
 *
 * A drag is a session of the page: the node it starts at hears dragstart,
 * whose listeners may cancel it or replace its data, the mouse's press is
 * given up with pointercancel, the program drags the data, and dragend tells
 * the node the operation done.  The data is kept apart from the page
 * (bind_drag_begin) and each event has its own view of it.
 *
 * It starts at the selected text (selecting.c) or, for a program that takes
 * elements, at the element with draggable="true" or the image showing a
 * picture the press is on: the first one outward from the node pressed.  An
 * image starts with its URL as the data, and the program is given its picture.
 * A link with no attribute on the way drags nothing of the page's, a field's
 * press is the field's, and a selection under the pointer wins over an element,
 * an image or a link.
 *
 * Each move of the drag over the page fires drag at the source, dragenter and
 * dragleave as the element under the pointer changes, and dragover at it,
 * whose listeners take the drop by canceling it; dropping fires drop, and the
 * drag's end fires dragleave when nothing took it.  Every step can run the
 * page's scripts, so it goes on only while the session is still the same.
 *
 * A drop dragover did not take goes into a text control that takes typing or
 * into an editing host, where the pointer is; not inside the selection dragged
 * (kept as a range at the start, so that scripts changing the selection change
 * neither).  What is dragged
 * out of an editing host is moved (Ctrl copies it), and anything else is
 * copied.  A move takes the selection out of its host (deleteByDrag, which
 * can be canceled, and the drop then copies), and the drop puts the text in
 * (insertFromDrop) and selects it.
 */

#include "page/page.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What a drop at a point would go into. */
enum drag_into {
	DRAG_INTO_NOTHING,
	DRAG_INTO_CONTROL,
	DRAG_INTO_HOST,
	DRAG_INTO_FILES
};

/* The target of a drop at a point: what it goes into, the control or the editing host, and the action. */
struct drag_target {
	enum drag_into into;
	struct dom_element *element;
	unsigned action;
};

static int drag_drop(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, int own, unsigned *action);
static int drag_files_drop(struct page *page, const struct bind_file *files, size_t count);
static int drag_file_input(struct dom_node *node);
static int drag_offer_add(struct page *page, const struct browser_clipboard_item *item);
static int drag_step(const struct page *page, uint32_t began);
static int drag_image_forms(struct page *page, struct dom_node *node, struct bind_clipboard_data *forms);
static int drag_enter(struct page *page, struct dom_node *found, const struct page_pointer *pointer, const struct bind_clipboard_data *forms);
static int drag_default(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, unsigned *effect);
static unsigned drag_insert_action(const struct page *page, unsigned action);
static int drag_target_at(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, struct drag_target *target);
static int drag_outside_selection(struct page *page, const struct page_pointer *pointer, struct dom_element *host, int *outside);
static int drag_into_control(struct page *page, const struct page_pointer *pointer, const struct bind_clipboard_data *forms, const struct drag_target *target);
static int drag_into_host(struct page *page, const struct bind_clipboard_data *forms, const struct drag_target *target);
static int drag_move_out(struct page *page, unsigned action);
static int drag_fire(struct page *page, struct dom_node *target, const char *type, int mode, unsigned effect, int over, struct dom_node *related, const struct page_pointer *pointer, unsigned buttons, unsigned *left, int *canceled);
static void drag_place(struct page *page, const struct page_pointer *pointer);
static void drag_last(const struct page *page, struct page_pointer *pointer);

/* Sets where the drags of a page that fires their events go (page.h). */
void
page_set_drag_start(
	struct page *page,
	int (*drag_start)(void *context, struct page *page, const struct bind_clipboard_data *data, unsigned allowed),
	int elements,
	void *context)
{
	page->drag_start = drag_start;
	page->drag_elements = elements;
	page->drag_start_context = context;
}

/* Starts a drag from a node at the press, with the pointer where it is now (page.h). */
int
page_drag_start(
	struct page *page,
	struct dom_node *node,
	const struct bind_clipboard_data *forms,
	const struct page_pointer *press,
	const struct page_pointer *pointer,
	int *started)
{
	struct bind_clipboard_data given;
	struct bind_clipboard_data image_forms;
	const struct bind_clipboard_data *first;
	struct bind_window *window;
	struct dom_element *source;
	uint32_t began;
	unsigned left;
	int connected;
	int canceled;
	int answer;
	int error;

	/* Only a program that takes drags, and one drag at a time. */
	*started = 0;
	if (page->drag_start == NULL || page->drag.active)
		return 0;

	/* The session: its source, and the place of the press.  A move is only out of the editing host of a selection. */
	source = NULL;
	if (forms != NULL)
		source = page_editing_host_of_node(node);
	page_drag_forget(page);
	page->drag.node = node;
	page->drag.source = source;
	page->drag.allowed = BROWSER_DRAG_COPY | BROWSER_DRAG_MOVE | BROWSER_DRAG_LINK;
	drag_place(page, press);
	began = page->drag.generation;

	/* An image dragged by itself starts its data with its URL; another element's starts with none. */
	bind_clipboard_data_init(&image_forms);
	first = forms;
	if (forms == NULL) {
		error = drag_image_forms(page, node, &image_forms);
		if (error != 0) {
			page_drag_forget(page);
			return error;
		}
		if (image_forms.count != 0U)
			first = &image_forms;
	}

	/* The data, with the selection's or the image's forms; a window without the prelude's hook has none, and drags nothing. */
	error = bind_drag_begin(page_input_window(page, node), first, &page->drag.store);
	bind_clipboard_data_release(&image_forms);
	if (error != 0 || page->drag.store == NULL) {
		page_drag_forget(page);
		return error;
	}

	/* A selection dragged is kept as a range, for a move to take out and a drop not to land in. */
	if (forms != NULL) {
		window = page_input_window(page, node);
		error = bind_selection_point(window, node, 0, node, BIND_SELECT_DRAG_KEEP, &answer);
		if (error != 0) {
			page_drag_forget(page);
			return error;
		}
		page->drag.kept = answer == BIND_SELECT_DONE;
	}

	/* dragstart, whose listeners may write the data. */
	canceled = 0;
	error = drag_fire(page, node, "dragstart", BIND_DRAG_WRITE, BROWSER_DRAG_NONE, 0, NULL, press, 1U, &left, &canceled);

	/* A listener may have canceled it, ended the session or taken the source out: then there is no drag. */
	connected = 0;
	if (error == 0 && !canceled && page->drag.generation == began)
		connected = dom_is_connected(page->drag.node);
	window = NULL;
	if (connected)
		window = page_input_window(page, page->drag.node);
	if (window == NULL) {
		if (page->drag.generation == began)
			page_drag_forget(page);
		return error;
	}

	/* What the program is given, as the listeners left it. */
	error = bind_drag_forms(window, page->drag.store, &given);
	if (error != 0) {
		bind_clipboard_data_release(&given);
		page_drag_forget(page);
		return error;
	}

	/* The press is a drag from here: the page lets go of it, and of the selection's drag. */
	*started = 1;
	error = page_pointer_give_up(page, pointer);
	page_selecting_forget(page);
	if (error != 0 || page->drag.generation != began) {
		bind_clipboard_data_release(&given);
		if (page->drag.generation == began)
			page_drag_forget(page);
		return error;
	}

	/* The program's drag; one with no data is none, but for a program that takes any (drag_start). */
	page->drag.active = 1;
	drag_place(page, pointer);
	if (given.count == 0U && !page->drag_elements)
		error = ENOENT;
	else
		error = page->drag_start(page->drag_start_context, page, &given, page->drag.allowed);
	bind_clipboard_data_release(&given);

	/* A drag the program did not take is over at once. */
	if (error != 0) {
		error = page_drag_end(page, BROWSER_DRAG_NONE);
		return error;
	}

	/* Succeeded: the drag is under way. */
	return 0;
}

/* The move of a press on a draggable element or an image drags it (page.h). */
int
page_drag_press(
	struct page *page,
	const struct page_pointer *pointer,
	int *taken)
{
	struct bind_clipboard_data data;
	struct page_pointer_state *state;
	const struct bind_clipboard_data *forms;
	const struct img_bitmap *bitmap;
	struct wb_buffer source;
	struct dom_element *element;
	struct dom_element *found;
	struct dom_node *walk;
	struct dom_node *node;
	struct page_pointer press;
	int offset_x;
	int offset_y;
	int started;
	int current;
	int connected;
	int draggable;
	int image;
	int link;
	int holds;
	int some;
	int moved_x;
	int moved_y;
	int held;
	int error;

	/* Only the mouse's main button alone, after a press on something that may be dragged, once. */
	*taken = 0;
	if (page->drag_start == NULL || !page->drag_elements)
		return 0;
	state = &page->pointers[0];
	if (!state->down_drags || state->down_tried || state->down == NULL)
		return 0;
	if (state->prevent_mouse || pointer->contact != 0U || pointer->buttons != 1U)
		return 0;

	/* A press a selection, a field, a list box or a slider has is theirs. */
	held = page_range_held(page);
	if (page->selecting.node != NULL || page->text_drag.element != NULL || page->list_pressed != NULL || held)
		return 0;

	/* The pointer has moved from the press. */
	moved_x = abs(pointer->client_x - state->down_client_x);
	moved_y = abs(pointer->client_y - state->down_client_y);
	if (moved_x <= PAGE_DRAG_SLOP && moved_y <= PAGE_DRAG_SLOP)
		return 0;
	state->down_tried = 1;
	current = page_layout_current(page);
	connected = dom_is_connected(state->down);
	if (!current || !connected)
		return 0;

	/* The source: the first element outward that says it is dragged. */
	found = NULL;
	link = 0;
	for (walk = state->down; walk != NULL; walk = dom_flat_parent(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		draggable = bind_element_draggable_set(element);
		if (draggable == 1) {
			found = element;
			break;
		}
		if (draggable == 0)
			continue;

		/* An image that shows a picture is dragged by its own nature, the innermost thing that is; one with none drags nothing. */
		image = dom_element_is(walk, DOM_NS_HTML, DOM_TAG_IMG);
		if (image) {
			wb_buffer_init(&source);
			error = page_node_image(page, walk, &bitmap, &source);
			wb_buffer_release(&source);
			if (error == ENOMEM)
				return error;
			if (error != 0)
				return 0;
			found = element;
			break;
		}

		/* A link with no attribute is dragged by its own nature too, which the page does not do yet. */
		draggable = bind_element_draggable(element);
		if (draggable) {
			link = 1;
			break;
		}
	}
	if (found == NULL && !link)
		return 0;

	/* A selection under the press wins: its text is what is dragged. */
	error = page_selection_holds(page, state->down, state->down_x, state->down_y, &holds);
	if (error != 0)
		return error;
	some = 0;
	if (holds) {
		error = page_selection_forms(page, state->down, &data, &some);
		if (error != 0)
			return error;
	}

	/* The node the drag starts at and its forms (NULL: an element's or an image's). */
	forms = NULL;
	if (some) {
		node = page_hit_node(page, state->down_x, state->down_y, &offset_x, &offset_y);
		if (node == NULL)
			node = state->down;
		forms = &data;
	} else if (found != NULL) {
		node = &found->node;
	} else {
		return 0;
	}

	/* The drag, from the press. */
	memset(&press, 0, sizeof(press));
	press.x = state->down_x;
	press.y = state->down_y;
	press.client_x = state->down_client_x;
	press.client_y = state->down_client_y;
	press.modifiers = state->down_modifiers;
	error = page_drag_start(page, node, forms, &press, pointer, &started);
	if (some)
		bind_clipboard_data_release(&data);
	if (error != 0)
		return error;

	/* A drag that did not begin leaves an ordinary press: a release far from it is a click. */
	if (!started) {
		state->down_drags = 0;
		return 0;
	}

	/* Succeeded: the press became a drag. */
	*taken = 1;
	return 0;
}

/* Keeps the data of the selection a frame of another agent drags out, as a drag of this page's that fires no event (page.h). */
int
page_drag_take(
	struct page *page,
	const struct bind_clipboard_data *forms)
{
	struct bind_window *window;
	int error;

	/* A session of no node of this page's, which only copies. */
	page_drag_forget(page);
	page->drag.active = 1;
	page->drag.allowed = BROWSER_DRAG_COPY;
	if (page->document == NULL)
		return 0;

	/* Its data, for the events over the page. */
	window = page_input_window(page, &page->document->node);
	error = bind_drag_begin(window, forms, &page->drag.store);
	if (error != 0) {
		page_drag_forget(page);
		return error;
	}

	/* Succeeded: the drag is under way. */
	return 0;
}

/* Lets the session of a drag go without an event. */
void
page_drag_forget(
	struct page *page)
{
	uint32_t generation;

	/* The files being read for its drop are wanted no more. */
	if (page->drag.job != NULL)
		page_file_job_drop(page->drag.job);

	/* The next session is told from this one by its number. */
	generation = page->drag.generation;
	memset(&page->drag, 0, sizeof(page->drag));
	page->drag.generation = generation + 1U;
}

/*
 * Moves the drag over the page: drag at the source, dragenter and dragleave as
 * the element under the pointer changes, then dragover.  *action is what a
 * drop there would do (a BROWSER_DRAG_*): nothing where nothing takes it, for
 * a call that is not of the drag under way (own) and once it ended (page.h).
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
	struct dom_node *node;
	uint32_t began;
	unsigned effect;
	unsigned left;
	int connected;
	int canceled;
	int current;
	int blank;
	int step;
	int error;

	/* Only the drag under way, the view's own or one from outside; another's is off the page. */
	*action = BROWSER_DRAG_NONE;
	if (!page->drag.active || page->drag.waiting)
		return 0;
	if (own != !page->drag.outside) {
		error = page_drag_leave(page);
		return error;
	}
	began = page->drag.generation;
	page->drag.moved = 1;
	drag_place(page, pointer);
	page->drag.action = BROWSER_DRAG_NONE;
	page->drag.claimed = 0;

	/* drag at the source, which can cancel this move. */
	connected = 0;
	if (page->drag.node != NULL)
		connected = dom_is_connected(page->drag.node);
	if (connected) {
		error = drag_fire(page, page->drag.node, "drag", BIND_DRAG_PROTECTED, BROWSER_DRAG_NONE, 0, NULL, pointer, 1U, &left, &canceled);
		if (error != 0)
			return error;
		step = drag_step(page, began);
		if (!step || canceled)
			return 0;
	}

	/* The element under the pointer, in the page as it is now. */
	current = page_layout_current(page);
	if (!current)
		return 0;
	error = page_input_target_at(page, pointer->x, pointer->y, 0, &node, &blank);
	if (error != 0)
		return error;
	if (blank || node == NULL || node->type != DOM_ELEMENT) {
		error = page_drag_leave(page);
		return error;
	}

	/* A new one is entered. */
	if (node != page->drag.target) {
		error = drag_enter(page, node, pointer, forms);
		if (error != 0)
			return error;
		step = drag_step(page, began);
		if (!step || page->drag.target == NULL)
			return 0;
	}

	/* dragover, starting with what a drop would do by itself. */
	error = drag_default(page, pointer, forms, &effect);
	if (error != 0)
		return error;
	step = drag_step(page, began);
	if (!step || page->drag.target == NULL)
		return 0;
	error = drag_fire(page, page->drag.target, "dragover", BIND_DRAG_PROTECTED, effect, 1, NULL, pointer, 1U, &left, &canceled);
	if (error != 0)
		return error;
	step = drag_step(page, began);
	if (!step)
		return 0;

	/* A listener that took the target out leaves nothing this time; the next move enters anew. */
	connected = dom_is_connected(page->drag.target);
	if (!connected) {
		page->drag.target = NULL;
		return 0;
	}

	/* A canceled dragover takes the operation it left; otherwise the text goes where it may. */
	page->drag.claimed = canceled;
	if (canceled) {
		*action = left & page->drag.allowed;
	} else {
		error = drag_target_at(page, pointer, forms, &target);
		if (error != 0)
			return error;
		step = drag_step(page, began);
		if (!step)
			return 0;
		*action = drag_insert_action(page, target.action);
	}
	page->drag.action = *action;

	/* Succeeded: the action is told. */
	return 0;
}

/* The drag left the page (or the program's view of it): what it was over hears dragleave; the drag goes on (page.h). */
int
page_drag_leave(
	struct page *page)
{
	struct page_pointer last;
	struct dom_node *gone;
	unsigned left;
	int connected;
	int canceled;
	int error;

	/* Only over something; a drop waiting for its files is not left. */
	if (!page->drag.active || page->drag.target == NULL || page->drag.waiting)
		return 0;

	/* The node left is kept alive while it hears it; the drag is over nothing. */
	gone = page->drag.target;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&gone);
	if (error != 0)
		return error;
	page->drag.target = NULL;
	page->drag.action = BROWSER_DRAG_NONE;
	connected = dom_is_connected(gone);
	if (connected) {
		drag_last(page, &last);
		error = drag_fire(page, gone, "dragleave", BIND_DRAG_PROTECTED, BROWSER_DRAG_NONE, 1, NULL, &last, 1U, &left, &canceled);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&gone);
	if (error != 0)
		return error;

	/* Succeeded: the page knows the drag left. */
	return 0;
}

/*
 * Drops the drag at the pointer, and tells in *action what was done with it
 * (BROWSER_DRAG_NONE: nothing took it).  A drop where the last move was not
 * moves there first, so that the page answers for this place.  A drag from
 * outside is over with it (page.h).
 */
int
page_drag_drop(
	struct page *page,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms,
	int own,
	unsigned *action)
{
	uint32_t began;
	int outside;
	int error;

	/* The drop. */
	outside = page->drag.active && page->drag.outside;
	began = page->drag.generation;
	error = drag_drop(page, pointer, forms, own, action);

	/* A drag from outside is over with its drop, whatever it did, but one still waiting for its files. */
	if (outside && page->drag.generation == began && !page->drag.waiting)
		page_drag_forget(page);
	if (error != 0)
		return error;

	/* Succeeded: the drop is carried out. */
	return 0;
}

/*
 * Starts a drag from outside with the types it offers, in place of one there.
 * *taken says the page can be given one of them; else there is no drag (page.h).
 */
int
page_drag_offer_types(
	struct page *page,
	const char *const *types,
	size_t count,
	int *taken)
{
	struct bind_window *window;
	const char *type;
	uint32_t began;
	size_t index;
	size_t known;
	int differs;
	int files;
	int error;

	/* A drag there before ends: one from outside leaves, the page's own ends with nothing done. */
	*taken = 0;
	if (page->drag.active) {
		began = page->drag.generation;
		if (page->drag.outside) {
			/* One waiting for its files hears of no drop, but that it left. */
			page->drag.waiting = 0;
			error = page_drag_leave(page);
			if (page->drag.generation == began)
				page_drag_forget(page);
		} else {
			error = page_drag_end(page, BROWSER_DRAG_NONE);
		}
		if (error != 0)
			return error;

		/* A listener may have begun another. */
		if (page->drag.active)
			return 0;
	}

	/* Only a drag with a type the page is given, over a document. */
	known = 0U;
	for (index = 0; index < count; index++) {
		type = page_drag_type(types[index]);
		if (type != NULL)
			known++;
	}
	if (known == 0U || page->document == NULL)
		return 0;

	/* The session, which allows every operation. */
	page_drag_forget(page);
	page->drag.active = 1;
	page->drag.outside = 1;
	page->drag.allowed = BROWSER_DRAG_COPY | BROWSER_DRAG_MOVE | BROWSER_DRAG_LINK;
	window = page_input_window(page, &page->document->node);
	error = bind_drag_begin(window, NULL, &page->drag.store);
	if (error != 0) {
		page_drag_forget(page);
		return error;
	}

	/* The types with nothing in them yet; the program's own data tells its types only once read. */
	files = 0;
	for (index = 0; index < count; index++) {
		type = page_drag_type(types[index]);
		if (type == NULL)
			continue;
		differs = strcmp(type, "text/uri-list");
		if (!differs)
			files = 1;
		differs = strcmp(type, bind_clipboard_types[BIND_CLIPBOARD_WEB]);
		if (!differs)
			continue;
		error = bind_drag_add(window, page->drag.store, type, "", 0U);
		if (error != 0) {
			page_drag_forget(page);
			return error;
		}
	}

	/* URLs may be files: "Files" shows, with nothing in it until the drop. */
	if (files) {
		error = bind_drag_add_file(window, page->drag.store, NULL);
		if (error != 0) {
			page_drag_forget(page);
			return error;
		}
		page->drag.has_files = 1;
	}

	/* Succeeded: the drag is under way. */
	*taken = 1;
	return 0;
}

/* Gives the drag from outside under way what was dropped: a new data of the same drag (page.h). */
int
page_drag_offer_items(
	struct page *page,
	const struct browser_clipboard_item *items,
	size_t count)
{
	struct bind_window *window;
	const char *type;
	size_t index;
	int differs;
	int web;
	int error;

	/* Only a drag from outside under way, not one waiting for its files. */
	if (!page->drag.active || !page->drag.outside || page->drag.waiting || page->document == NULL)
		return 0;

	/* What was dropped is no file: what shows "Files" goes with the data before. */
	if (page->drag.job != NULL)
		page_file_job_drop(page->drag.job);
	page->drag.job = NULL;
	page->drag.has_files = 0;

	/* A data of its own, kept by the page before it is filled. */
	window = page_input_window(page, &page->document->node);
	error = bind_drag_begin(window, NULL, &page->drag.store);
	if (error != 0)
		return error;

	/* The program's own data last, so that it gives none of the types the drag already has. */
	for (web = 0; web < 2; web++) {
		for (index = 0; index < count; index++) {
			type = page_drag_type(items[index].type);
			if (type == NULL)
				continue;
			differs = strcmp(type, bind_clipboard_types[BIND_CLIPBOARD_WEB]);
			if ((differs == 0) != web)
				continue;
			error = drag_offer_add(page, &items[index]);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the data can be read at the drop. */
	return 0;
}

/* Starts reading the files dropped by the drag from outside under way; its drop waits for them (page.h). */
int
page_drag_offer_files(
	struct page *page,
	const char *const *paths,
	size_t count)
{
	int error;

	/* Only a drag from outside under way, not one whose files are waited for. */
	if (!page->drag.active || !page->drag.outside || page->drag.waiting || page->document == NULL)
		return 0;

	/* In place of what was told before. */
	if (page->drag.job != NULL)
		page_file_job_drop(page->drag.job);
	page->drag.job = NULL;

	/* The paths are read off the page's thread. */
	error = page_file_job_start(page, paths, count, 0, &page->drag.job);
	if (error != 0)
		return error;

	/* Succeeded: the files are read or being read. */
	return 0;
}

/* Tells whether a drop of files waits for page_drag_process, its files read (page.h). */
int
page_drag_ready(
	const struct page *page)
{
	int done;

	/* Only a drop waiting. */
	if (!page->drag.waiting)
		return 0;

	/* Succeeded: whether the reading is done. */
	done = page_file_job_done(page->drag.job);
	return done;
}

/*
 * Carries out the drop of files whose reading is done: the page hears drop, or
 * that the drag left when they could not be read, and the drag is over (page.h).
 */
int
page_drag_process(
	struct page *page)
{
	const struct bind_file *files;
	struct page_file_job *job;
	uint32_t began;
	size_t count;
	int ready;
	int failure;
	int error;

	/* Only a drop waiting whose files are read. */
	ready = page_drag_ready(page);
	if (!ready)
		return 0;

	/* The job is the drop's now: the session may go while the listeners run. */
	page->drag.waiting = 0;
	job = page->drag.job;
	page->drag.job = NULL;
	began = page->drag.generation;

	/* The files, or the drag leaving when one of them could not be read. */
	failure = page_file_job_files(job, &files, &count);
	if (failure != 0)
		error = page_drag_leave(page);
	else
		error = drag_files_drop(page, files, count);

	/* The files are copied into the page; the drag is over. */
	page_file_job_drop(job);
	if (page->drag.generation == began)
		page_drag_forget(page);
	if (error != 0)
		return error;

	/* Succeeded: the drop is carried out. */
	return 0;
}

/* The page's type of a type a program offers, or NULL for one it is not given (page.h). */
const char *
page_drag_type(
	const char *name)
{
	static const char *const plain[] = {
		"text/plain", "text/plain;charset=utf-8", "UTF8_STRING", "STRING", "TEXT"
	};
	static const char *const same[] = {
		"text/html", "text/uri-list", "application/x-keiland-web-data"
	};
	size_t index;
	int differs;

	/* The names of plain text are one type. */
	for (index = 0; index < sizeof(plain) / sizeof(plain[0]); index++) {
		differs = strcmp(name, plain[index]);
		if (!differs)
			return "text/plain";
	}

	/* The others the page is given under their own names. */
	for (index = 0; index < sizeof(same) / sizeof(same[0]); index++) {
		differs = strcmp(name, same[index]);
		if (!differs)
			return same[index];
	}

	/* Not a type the page is given. */
	return NULL;
}

/*
 * Gives what an image dragged by itself starts its data with: its URL as a
 * list of URLs, in the web data.  Nothing for another node, a picture with no
 * URL, or a URL too long to carry.  Returns 0 or ENOMEM.
 */
static int
drag_image_forms(
	struct page *page,
	struct dom_node *node,
	struct bind_clipboard_data *forms)
{
	const struct img_bitmap *bitmap;
	struct wb_buffer source;
	struct wb_buffer web;
	const char *url;
	const char *at;
	unsigned char byte;
	int error;

	/* The URL of the picture the node shows; a node that shows none starts with nothing. */
	wb_buffer_init(&source);
	error = page_node_image(page, node, &bitmap, &source);
	if (error != 0 || source.length == 0U) {
		wb_buffer_release(&source);
		if (error == ENOMEM)
			return error;
		return 0;
	}

	/* The web data up to the URL. */
	wb_buffer_init(&web);
	error = wb_buffer_append_string(&web, "{\"event\":{\"text/uri-list\":\"");

	/* The URL as a JSON string: a quote and a backslash escaped, a control byte by its number. */
	url = wb_buffer_string(&source);
	for (at = url;
	     error == 0 && *at != '\0';
	     at++) {
		byte = (unsigned char)*at;

		/* A control byte is written by its number. */
		if (byte < 0x20U) {
			error = wb_buffer_printf(&web, "\\u%04x", (unsigned)byte);
			continue;
		}

		/* A quote and a backslash have a backslash before them. */
		if (byte == '"' || byte == '\\')
			error = wb_buffer_append_byte(&web, '\\');
		if (error == 0)
			error = wb_buffer_append_byte(&web, byte);
	}

	/* The end of the web data. */
	if (error == 0)
		error = wb_buffer_append_string(&web, "\"}}");

	/* The form, which a URL over the limit leaves out. */
	if (error == 0)
		error = bind_clipboard_data_add(forms, bind_clipboard_types[BIND_CLIPBOARD_WEB], wb_buffer_string(&web), web.length);
	wb_buffer_release(&web);
	wb_buffer_release(&source);
	if (error == EFBIG)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the image's data starts with its URL. */
	return 0;
}

/* Carries out the drop of the drag under way. */
static int
drag_drop(
	struct page *page,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms,
	int own,
	unsigned *action)
{
	struct drag_target target;
	uint32_t began;
	unsigned ignored;
	unsigned done;
	unsigned left;
	int connected;
	int canceled;
	int moved;
	int files;
	int step;
	int error;

	/* Only the drag under way; one from outside that never moved over the page drops nothing. */
	*action = BROWSER_DRAG_NONE;
	if (!page->drag.active || page->drag.waiting || own != !page->drag.outside)
		return 0;
	if (page->drag.outside && !page->drag.moved)
		return 0;
	began = page->drag.generation;

	/* The page answers for the place of the drop. */
	moved = pointer->x != page->drag.x || pointer->y != page->drag.y || pointer->client_x != page->drag.client_x ||
	    pointer->client_y != page->drag.client_y || pointer->modifiers != page->drag.modifiers;
	if (page->drag.target == NULL || moved) {
		error = page_drag_over(page, pointer, forms, own, &ignored);
		if (error != 0)
			return error;
		step = drag_step(page, began);
		if (!step)
			return 0;
	}

	/* Where nothing took it, the drag leaves. */
	connected = 0;
	if (page->drag.target != NULL)
		connected = dom_is_connected(page->drag.target);
	if (page->drag.action == BROWSER_DRAG_NONE || !connected) {
		error = page_drag_leave(page);
		return error;
	}

	/* A drop of files waits for them: only a listener that took the drag or a file input has a use for them. */
	if (page->drag.job != NULL) {
		files = drag_file_input(page->drag.target);
		if (!page->drag.claimed && !files) {
			error = page_drag_leave(page);
			return error;
		}
		page->drag.waiting = 1;
		return 0;
	}

	/* drop, which reads the data. */
	done = page->drag.action;
	error = drag_fire(page, page->drag.target, "drop", BIND_DRAG_READ, done, 0, NULL, pointer, 1U, &left, &canceled);
	if (error != 0)
		return error;
	step = drag_step(page, began);
	if (!step)
		return 0;
	*action = done;

	/* A drop the page did not take puts the text in where it may. */
	target.into = DRAG_INTO_NOTHING;
	if (!canceled) {
		error = drag_target_at(page, pointer, forms, &target);
		if (error != 0)
			return error;
		step = drag_step(page, began);
		if (!step)
			return 0;
	}
	if (target.into == DRAG_INTO_CONTROL || target.into == DRAG_INTO_HOST) {
		/* The target is kept alive across the listeners. */
		target.action = done;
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
	}

	/* The drag is over nothing now. */
	step = drag_step(page, began);
	if (step)
		page->drag.target = NULL;

	/* Succeeded: the drop is carried out. */
	return 0;
}

/* Ends the drag with the operation done, and tells the node it started at (page.h). */
int
page_drag_end(
	struct page *page,
	unsigned action)
{
	struct page_pointer last;
	uint32_t began;
	unsigned left;
	int connected;
	int canceled;
	int error;

	/* The drag is over before the listeners hear of it, so that they cannot end it again; a drop waiting for its files ends by itself. */
	if (!page->drag.active || page->drag.waiting)
		return 0;
	page->drag.active = 0;
	began = page->drag.generation;

	/* dragend, at a source still in its document. */
	error = 0;
	connected = 0;
	if (page->drag.node != NULL && page->drag.store != NULL)
		connected = dom_is_connected(page->drag.node);
	if (connected) {
		drag_last(page, &last);
		error = drag_fire(page, page->drag.node, "dragend", BIND_DRAG_PROTECTED, action, 0, NULL, &last, 0U, &left, &canceled);
	}

	/* The session goes, unless a listener began another. */
	if (page->drag.generation == began)
		page_drag_forget(page);
	if (error != 0)
		return error;

	/* Succeeded: nothing is dragged. */
	return 0;
}

/*
 * Drops the files read at the place and on the target of the release: the data
 * is the files alone, and a file input takes them unless a listener canceled
 * the drop.
 */
static int
drag_files_drop(
	struct page *page,
	const struct bind_file *files,
	size_t count)
{
	struct page_pointer pointer;
	struct dom_element *element;
	struct bind_window *window;
	uint32_t began;
	unsigned left;
	size_t index;
	int connected;
	int canceled;
	int input;
	int step;
	int error;

	/* A target taken out of its document meanwhile hears no drop. */
	connected = 0;
	if (page->drag.target != NULL)
		connected = dom_is_connected(page->drag.target);
	if (!connected)
		return 0;

	/* A data of the files alone. */
	window = page_input_window(page, &page->document->node);
	error = bind_drag_begin(window, NULL, &page->drag.store);
	for (index = 0; error == 0 && index < count; index++)
		error = bind_drag_add_file(window, page->drag.store, &files[index]);
	if (error != 0)
		return error;

	/* drop, which reads them. */
	began = page->drag.generation;
	drag_last(page, &pointer);
	error = drag_fire(page, page->drag.target, "drop", BIND_DRAG_READ, page->drag.action, 0, NULL, &pointer, 1U, &left, &canceled);
	if (error != 0 || canceled)
		return error;
	step = drag_step(page, began);
	if (!step)
		return 0;

	/* A file input takes them; it is kept alive across its listeners. */
	input = drag_file_input(page->drag.target);
	if (!input)
		return 0;
	element = (struct dom_element *)page->drag.target;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;
	error = page_file_put(page, element, files, count);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&element);
	if (error != 0)
		return error;

	/* Succeeded: the input has them. */
	return 0;
}

/* Tells whether a node is a file input the person may use. */
static int
drag_file_input(
	struct dom_node *node)
{
	struct dom_element *element;
	int input;
	int type;
	int disabled;

	/* An input of the file type. */
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	input = dom_element_is(node, DOM_NS_HTML, DOM_TAG_INPUT);
	if (!input)
		return 0;
	element = (struct dom_element *)node;
	type = dom_input_type(element);
	if (type != DOM_INPUT_FILE)
		return 0;

	/* Succeeded: unless it is disabled. */
	disabled = bind_element_disabled(element);
	return !disabled;
}

/*
 * Fires one event of the drag at a node: the place of the pointer in the
 * node's frame, the operation its dropEffect starts with, and whether it goes
 * to what the pointer is over; *left is the dropEffect the listeners left.
 * The operations the source allows are kept from an event that writes.
 */
static int
drag_fire(
	struct page *page,
	struct dom_node *target,
	const char *type,
	int mode,
	unsigned effect,
	int over,
	struct dom_node *related,
	const struct page_pointer *pointer,
	unsigned buttons,
	unsigned *left,
	int *canceled)
{
	struct bind_drag_event event;
	struct bind_mouse mouse;
	unsigned allowed;
	int error;

	/* The pointer, as the other events of the mouse place it. */
	memset(&mouse, 0, sizeof(mouse));
	mouse.client_x = (double)pointer->client_x;
	mouse.client_y = (double)pointer->client_y;
	mouse.page_x = (double)pointer->x;
	mouse.page_y = (double)pointer->y;
	mouse.button = 0;
	mouse.buttons = buttons;
	mouse.modifiers = pointer->modifiers;
	page_input_frame_point(page, target, pointer->x, pointer->y, &mouse);

	/* The event. */
	event.type = type;
	event.mode = mode;
	event.effect = effect;
	event.over = over || page->drag.outside;
	event.mouse = &mouse;
	event.related = related;
	error = bind_drag_fire(page_input_window(page, target), target, &event, page->drag.store, left, &allowed, canceled);
	if (error != 0)
		return error;
	if (mode == BIND_DRAG_WRITE)
		page->drag.allowed = allowed;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/* Gives the drag's data one form of what was dropped. */
static int
drag_offer_add(
	struct page *page,
	const struct browser_clipboard_item *item)
{
	struct bind_window *window;
	const char *type;
	int error;

	/* Under the page's type. */
	type = page_drag_type(item->type);
	window = page_input_window(page, &page->document->node);
	error = bind_drag_add(window, page->drag.store, type, item->data, item->length);
	if (error != 0)
		return error;

	/* Succeeded: the data has it. */
	return 0;
}

/* Keeps the place of the pointer the drag saw. */
static void
drag_place(
	struct page *page,
	const struct page_pointer *pointer)
{
	page->drag.x = pointer->x;
	page->drag.y = pointer->y;
	page->drag.client_x = pointer->client_x;
	page->drag.client_y = pointer->client_y;
	page->drag.modifiers = pointer->modifiers;
}

/* Gives the pointer at the place the drag saw last. */
static void
drag_last(
	const struct page *page,
	struct page_pointer *pointer)
{
	memset(pointer, 0, sizeof(*pointer));
	pointer->x = page->drag.x;
	pointer->y = page->drag.y;
	pointer->client_x = page->drag.client_x;
	pointer->client_y = page->drag.client_y;
	pointer->modifiers = page->drag.modifiers;
}

/* Tells whether the session a step of the drag began with still goes on: a listener may have ended it or begun another. */
static int
drag_step(
	const struct page *page,
	uint32_t began)
{
	/* The same session, still under way. */
	return page->drag.generation == began && page->drag.active;
}

/* The pointer comes over another element: dragenter there, then dragleave at the one before. */
static int
drag_enter(
	struct page *page,
	struct dom_node *found,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms)
{
	struct dom_node *old;
	struct dom_node *related;
	uint32_t began;
	unsigned effect;
	unsigned left;
	int connected;
	int canceled;
	int step;
	int error;

	/* The element before is kept alive while the one entered takes its place. */
	old = page->drag.target;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&old);
	if (error != 0)
		return error;
	page->drag.target = found;
	began = page->drag.generation;

	/* dragenter, towards the one left when it is of the same document. */
	error = drag_default(page, pointer, forms, &effect);
	if (error != 0)
		goto done;
	step = drag_step(page, began);
	if (!step)
		goto done;
	connected = 0;
	if (old != NULL)
		connected = dom_is_connected(old);
	related = NULL;
	if (connected && old->document == page->drag.target->document)
		related = old;
	error = drag_fire(page, page->drag.target, "dragenter", BIND_DRAG_PROTECTED, effect, 1, related, pointer, 1U, &left, &canceled);
	if (error != 0)
		goto done;
	step = drag_step(page, began);
	if (!step)
		goto done;

	/* dragleave at the one left, towards the one entered. */
	connected = 0;
	if (old != NULL)
		connected = dom_is_connected(old);
	if (connected) {
		related = NULL;
		if (old->document == page->drag.target->document)
			related = page->drag.target;
		error = drag_fire(page, old, "dragleave", BIND_DRAG_PROTECTED, BROWSER_DRAG_NONE, 1, related, pointer, 1U, &left, &canceled);
		if (error != 0)
			goto done;
		step = drag_step(page, began);
		if (!step)
			goto done;
	}

	/* A listener may have taken the element entered out. */
	connected = dom_is_connected(page->drag.target);
	if (!connected)
		page->drag.target = NULL;

done:
	vm_heap_remove_root(page->heap, (struct vm_cell **)&old);
	return error;
}

/*
 * The operation a drop at the pointer would carry out by itself, which the
 * events' dropEffect starts with: what the modifiers ask for, else what a
 * drop of text there does, else the first of copy, move and link allowed.
 */
static int
drag_default(
	struct page *page,
	const struct page_pointer *pointer,
	const struct bind_clipboard_data *forms,
	unsigned *effect)
{
	struct drag_target target;
	unsigned allowed;
	unsigned asked;
	int control;
	int shift;
	int error;

	/* Ctrl and Shift link, Ctrl copies, Shift moves, where the source allows it. */
	allowed = page->drag.allowed;
	control = (pointer->modifiers & BIND_MOD_CTRL) != 0U;
	shift = (pointer->modifiers & BIND_MOD_SHIFT) != 0U;
	asked = BROWSER_DRAG_NONE;
	if (control && shift)
		asked = BROWSER_DRAG_LINK;
	else if (control)
		asked = BROWSER_DRAG_COPY;
	else if (shift)
		asked = BROWSER_DRAG_MOVE;
	*effect = asked & allowed;
	if (*effect != BROWSER_DRAG_NONE)
		return 0;

	/* Where text goes in, what a drop there does. */
	error = drag_target_at(page, pointer, forms, &target);
	if (error != 0)
		return error;
	*effect = drag_insert_action(page, target.action);
	if (*effect != BROWSER_DRAG_NONE)
		return 0;

	/* The first operation the source allows. */
	if ((allowed & BROWSER_DRAG_COPY) != 0U)
		*effect = BROWSER_DRAG_COPY;
	else if ((allowed & BROWSER_DRAG_MOVE) != 0U)
		*effect = BROWSER_DRAG_MOVE;
	else if ((allowed & BROWSER_DRAG_LINK) != 0U)
		*effect = BROWSER_DRAG_LINK;

	/* Succeeded: the operation, or none. */
	return 0;
}

/* The operation a drop of text takes among those the source allows: its own, else copy, else move, else none. */
static unsigned
drag_insert_action(
	const struct page *page,
	unsigned action)
{
	unsigned allowed;

	/* Nothing to put in, or the operation allowed. */
	allowed = page->drag.allowed;
	if (action == BROWSER_DRAG_NONE || (action & allowed) != 0U)
		return action;

	/* Another that puts text in. */
	if ((allowed & BROWSER_DRAG_COPY) != 0U)
		return BROWSER_DRAG_COPY;
	if ((allowed & BROWSER_DRAG_MOVE) != 0U)
		return BROWSER_DRAG_MOVE;

	/* Succeeded: none of them is allowed. */
	return BROWSER_DRAG_NONE;
}

/*
 * Finds what a drop at the pointer would go into, and the action: a text
 * control that takes typing, or the editing host under the pointer when the
 * point is outside what is dragged.  For a host, the point is kept as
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
	int files;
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

	/* A file input takes the files a drag may bring. */
	files = drag_file_input(node);
	if (files && page->drag.has_files) {
		target->into = DRAG_INTO_FILES;
		target->element = element;
		target->action = BROWSER_DRAG_COPY;
		return 0;
	}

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

		/* Not into what is dragged. */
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
 * it as where a drop would land; *outside says it is not inside what is
 * dragged.
 */
static int
drag_outside_selection(
	struct page *page,
	const struct page_pointer *pointer,
	struct dom_element *host,
	int *outside)
{
	struct bind_window *window;
	struct bind_window *dragging;
	struct dom_node *node;
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	layout_unit point_x;
	layout_unit point_y;
	size_t offset;
	int found;
	int answer;
	int how;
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

	/* What was dragged out of the point's window is not dropped into. */
	window = page_input_window(page, node);
	how = BIND_SELECT_DRAG_POINT;
	if (page->drag.kept && page->drag.node != NULL) {
		dragging = page_input_window(page, page->drag.node);
		if (dragging == window)
			how |= BIND_SELECT_DRAG_OWN;
	}

	/* The prelude keeps the point, and tells whether it is in what is dragged. */
	error = bind_selection_point(window, node, (uint32_t)offset, node, how, &answer);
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
	struct bind_window *window;
	int answer;
	int error;

	/* Only a move out of a host, of the selection kept at the start. */
	if (action != BROWSER_DRAG_MOVE || page->drag.source == NULL || !page->drag.kept)
		return 0;

	/* What was dragged is selected again; nothing of it left takes nothing out. */
	window = page_input_window(page, &page->drag.source->node);
	error = bind_selection_point(window, &page->drag.source->node, 0, &page->drag.source->node, BIND_SELECT_DRAG_TAKE, &answer);
	if (error != 0 || answer != BIND_SELECT_DONE)
		return error;
	error = page_editing_drag_out(page, page->drag.source);
	if (error != 0)
		return error;

	/* Succeeded: the selection is moved out, or a listener kept it. */
	return 0;
}
