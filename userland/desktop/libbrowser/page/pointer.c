/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pointers of a page: the mouse's presses, moves and releases become
 * pointer events and the mouse events that go with them, the boundary
 * events (over, out, enter, leave) follow the element the pointer is over,
 * and an element can capture a pointer so that its events keep going there.
 *
 * A canceled pointerdown keeps the mouse events (mousedown, mousemove and
 * mouseup) from being fired until the buttons are let go; the click still
 * comes.  A capture an element asks for becomes the pointer's before the
 * next pointer event, with gotpointercapture and lostpointercapture to
 * tell the elements.
 *
 * The press of the main button on a slider has the slider's thumb capture the mouse in the same way, so the moves and
 * the release go to the slider wherever the pointer is.  The thumb is no element of its own here: the capture is the
 * slider's, marked as the thumb's (capture_thumb), which hasPointerCapture does not tell and releasePointerCapture
 * does not end.  The drag and that capture end together.
 *
 * A finger is a pointer of its own: it goes down on the element under it, which captures it from then on (an
 * implicit capture that its listeners can give up), and its events are pointer events only.  The mouse events of a
 * tap follow when the tap itself comes (page_pointer_compat), as a mouse that moved there and pressed; a canceled
 * pointerdown of the finger keeps those from being fired, as it does for the mouse.  A finger that goes down on a
 * slider is the slider's until it is lifted, whatever captures its pointer: its moves along the slider give the value,
 * change follows its pointerup or pointercancel, and its tap has no mouse events.
 */

#include "bind/internal.h"
#include "page/page.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most ancestors a boundary event walks. */
#define POINTER_CHAIN_MAX PAGE_POINTER_CHAIN_MAX

/* The pressure of a pointer with a button held, and the width and height of the mouse's contact. */
#define POINTER_PRESSURE_HELD 0.5
#define POINTER_CONTACT_SIZE 1.0

/* The kinds of event a boundary event is fired as, and which of them a crossing or a leaving fires. */
#define POINTER_KIND_POINTER 0
#define POINTER_KIND_MOUSE 1
#define POINTER_KINDS_BOTH 0
#define POINTER_KINDS_POINTER 1
#define POINTER_KINDS_MOUSE 2

static struct page_pointer_state *pointer_find(struct page *page, int32_t id);
static int pointer_connected(const struct dom_node *node);
static int pointer_shown_document(struct page *page, const struct dom_document *document);
static struct dom_node *pointer_document_root(struct dom_document *document);
static struct dom_document *pointer_down_document(struct page *page, struct page_pointer_state *state);
static int pointer_target(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int make, struct dom_node **target, int *blank);
static double pointer_pressure(unsigned buttons);
static int pointer_held_button(unsigned buttons);
static int pointer_send(struct page *page, const struct page_pointer_state *state, struct dom_node *target, const char *type, unsigned flags, const struct page_pointer *input, int button, unsigned buttons, struct dom_node *related, int *canceled);
static int pointer_mouse_event(struct page *page, const struct page_pointer_state *state, struct dom_node *target, const char *type, unsigned flags, const struct page_pointer *input, int button, unsigned buttons, struct dom_node *related, int press_activated, int *canceled);
static void pointer_track(struct page_pointer_state *state, const struct page_pointer *input);
static int pointer_process_capture(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int button);
static int pointer_release_capture(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int button);
static int pointer_cancel(struct page *page, struct page_pointer_state *state, const struct page_pointer *input);
static size_t pointer_chain(struct dom_node *node, struct dom_node **chain);
static size_t pointer_user_chain(struct page *page, struct dom_node *target, struct dom_element **items);
static size_t pointer_user_labels(struct dom_element **items, size_t count);
static void pointer_user_set(struct page *page, struct page_user_chain *kept, struct dom_element *const *items, size_t count, unsigned state);
static void pointer_user_painted(struct page *page, const struct dom_element *element);
static void pointer_user_sweep(struct page *page, struct page_user_chain *kept, unsigned states);
static int pointer_top_layer(const struct dom_element *element);
static size_t pointer_focus_chain(struct dom_element *element, struct dom_element **items);
static size_t pointer_kept_start(const struct page_pointer_state *state, size_t level);
static size_t pointer_kept_count(const struct page_pointer_state *state, size_t start);
static void pointer_keep_chain(struct page_pointer_state *state, size_t level, struct dom_node **chain, size_t count);
static int pointer_hold(struct page *page, struct dom_node **nodes, size_t count);
static void pointer_let_go(struct page *page, struct dom_node **nodes, size_t count);
static int pointer_drags(struct dom_node *node);
static struct dom_node *pointer_click_target(struct page *page, struct dom_node *down, struct dom_node *up, int captured);
static int pointer_boundary_event(struct page *page, struct page_pointer_state *state, int kind, const char *name, struct dom_node *target, struct dom_node *related, const struct page_pointer *input, int button);
static size_t pointer_frames(struct page *page, struct dom_node *node, struct dom_node **frames);
static size_t pointer_kept_frames(struct page *page, const struct page_pointer_state *state, struct dom_node *node, struct dom_node **frames);
static struct dom_node *pointer_chain_parent(struct dom_node *node);
static struct dom_node *pointer_exited(struct dom_node **chain, size_t count, int *removed);
static int pointer_kept_moved(struct page_pointer_state *state, size_t level, struct dom_node *node);
static int pointer_cross_in(struct page *page, struct page_pointer_state *state, size_t level, struct dom_node *inner, struct dom_node *old, struct dom_node *target, const struct page_pointer *input, int button, int kinds);
static int pointer_cross(struct page *page, struct page_pointer_state *state, struct dom_node *old, struct dom_node *target, const struct page_pointer *input, int button, int kinds);
static int pointer_exit(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int button, int kinds);
static int pointer_move(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int moves, int *canceled);
static int pointer_light_dismiss(struct page *page, struct dom_node *target, const struct page_pointer *input, int released);
static int pointer_press(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int *canceled);
static int pointer_release(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int *canceled);
static int pointer_leave(struct page *page, struct page_pointer_state *state, const struct page_pointer *input);
static struct page_pointer_state *pointer_touch_find(struct page *page, uint32_t contact);
static int pointer_touch_down(struct page *page, uint32_t contact, const struct page_pointer *input);
static int pointer_touch_move(struct page *page, struct page_pointer_state *state, const struct page_pointer *input);
static int pointer_touch_up(struct page *page, struct page_pointer_state *state, const struct page_pointer *input, int cancel);
static void pointer_touch_free(struct page_pointer_state *state);
static int pointer_touch_prevented(const struct page *page, uint32_t contact);
static const struct page_touch_prevent *pointer_touch_lifted(const struct page *page, uint32_t contact);

/*
 * The mouse does a thing (PAGE_POINTER_*) at the place of an input: the
 * pointer events and the mouse events of it are fired.  *canceled says
 * whether a listener canceled the mouse event of a move, a press or a
 * release (mousemove, mousedown, mouseup; a move fires none while a
 * canceled pointerdown keeps them away, which counts as canceled).
 */
int
page_pointer_mouse(
	struct page *page,
	int what,
	const struct page_pointer *pointer,
	int *canceled)
{
	struct page_pointer_state *state;
	int error;

	/* The mouse is the first pointer. */
	*canceled = 0;
	state = &page->pointers[0];
	page_over_absorb(page);
	switch (what) {
	case PAGE_POINTER_MOVE:
		error = pointer_move(page, state, pointer, 1, canceled);
		break;
	case PAGE_POINTER_OVER:
		error = pointer_move(page, state, pointer, 0, canceled);
		break;
	case PAGE_POINTER_PRESS:
		error = pointer_press(page, state, pointer, canceled);
		break;
	case PAGE_POINTER_RELEASE:
		error = pointer_release(page, state, pointer, canceled);
		break;
	case PAGE_POINTER_LEAVE:
		error = pointer_leave(page, state, pointer);
		break;
	case PAGE_POINTER_CANCEL:
		error = pointer_cancel(page, state, pointer);
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0)
		return error;

	/* The page knows what is under the mouse now: the layout the crossing asks for is not looked at again. */
	if ((what == PAGE_POINTER_MOVE || what == PAGE_POINTER_OVER) && state->buttons == 0U)
		page_over_told(page);

	/* Succeeded: the events are dispatched. */
	return 0;
}

/*
 * A script asks for the capture of a pointer by an element (BIND_CAPTURE_SET), to give it up (BIND_CAPTURE_RELEASE) or to
 * know whether it has it (BIND_CAPTURE_HAS, in *answer): ENOENT says the pointer is not active, EINVAL that the element
 * is not in a document.  A capture takes hold with the next pointer event.
 */
int
page_pointer_capture(
	void *context,
	struct dom_element *element,
	int32_t id,
	int op,
	int *answer)
{
	struct page_pointer_state *state;
	struct page *page;

	/* The pointer must be one that is down or moving now. */
	page = page_of_document(context, element->node.document);
	*answer = 0;
	state = pointer_find(page, id);
	if (state == NULL)
		return ENOENT;

	/* Asking whether the element has it. */
	if (op == BIND_CAPTURE_HAS) {
		if (state->pending == element && !state->pending_thumb)
			*answer = 1;
		return 0;
	}

	/* Giving it up is only for the one that has it. */
	if (op == BIND_CAPTURE_RELEASE) {
		if (state->pending == element && !state->pending_thumb)
			state->pending = NULL;
		return 0;
	}

	/* Taking it needs an element in a document, and a mouse with a button held. */
	if (!pointer_connected(&element->node))
		return EINVAL;
	if (state->type == BIND_POINTER_MOUSE && state->buttons == 0U)
		return 0;

	/* The mouse's press belongs to the document it landed in: no element of another one takes it. */
	if (state->type == BIND_POINTER_MOUSE && state->down_root != NULL && state->down_root->document != element->node.document)
		return 0;
	state->pending = element;
	state->pending_thumb = 0;

	/* Succeeded: the element is asked to capture the pointer. */
	return 0;
}

/*
 * The mouse begins to drag a slider: its thumb is asked to capture the mouse, in place of an element the listeners of
 * the press asked for.  NULL ends the drag, and the capture is given up when the thumb still has it.  Either takes
 * hold as a script's does.
 */
void
page_pointer_drag(
	struct page *page,
	struct dom_element *slider)
{
	struct page_pointer_state *state;

	/* The end of a drag leaves the capture of another element alone. */
	state = &page->pointers[0];
	if (slider == NULL && !state->pending_thumb)
		return;

	/* The slider's thumb, or no element. */
	state->pending = slider;
	state->pending_thumb = 0;
	if (slider != NULL)
		state->pending_thumb = 1;
}

/*
 * The mouse is over a node, or over nothing (NULL): the elements around it, through the iframes it is in, get :hover, as do
 * the labeled controls of the labels among them, and the ones that had it and are not among those lose it.
 */
void
page_hover_set(
	struct page *page,
	struct dom_node *target)
{
	struct dom_element *items[PAGE_POINTER_CHAIN_MAX];
	size_t count;

	/* The elements around the node. */
	count = 0;
	if (target != NULL)
		count = pointer_user_chain(page, target, items);

	/* A label's control is hovered with it. */
	count = pointer_user_labels(items, count);

	/* The state moves to them. */
	pointer_user_set(page, &page->hover, items, count, DOM_USER_HOVER);
}

/*
 * The mouse, a tap or Space (only: the element alone) presses a node, or nothing is pressed (NULL): the elements around it, and
 * the labeled controls of the labels among them, get :active in place of the ones that had it.
 */
void
page_active_set(
	struct page *page,
	struct dom_node *target,
	int only)
{
	struct dom_element *items[PAGE_POINTER_CHAIN_MAX];
	size_t count;

	/* The elements around the node, or the element alone. */
	count = 0;
	if (target != NULL && only) {
		items[0] = (struct dom_element *)target;
		count = 1;
	} else if (target != NULL) {
		count = pointer_user_chain(page, target, items);
		count = pointer_user_labels(items, count);
	}

	/* The state moves to them, and ends with the next release. */
	page->active_due = 0.0;
	pointer_user_set(page, &page->active, items, count, DOM_USER_ACTIVE);
}

/*
 * The elements that left the documents the page shows (removed, or in an iframe that was) lose the states of the user's doings
 * and leave the chains.  Nothing is marked for them: they are computed afresh if they come back.
 */
void
page_user_sweep(
	struct page *page)
{
	/* The mouse's chain, the press's, then the focus's. */
	pointer_user_sweep(page, &page->hover, DOM_USER_HOVER);
	pointer_user_sweep(page, &page->active, DOM_USER_ACTIVE);
	pointer_user_sweep(page, &page->focus_within, DOM_USER_FOCUS | DOM_USER_FOCUS_VISIBLE | DOM_USER_FOCUS_WITHIN);
}

/*
 * Gives the states of the focus to the elements around the focused one (NULL: none), and takes them from the ones that had them:
 * :focus-within to all of them, :focus to it and the hosts of the shadow trees it is in (whole; not when it only stands for a part
 * of it), and :focus-visible to it (visible).  While none is focused, the elements around both the one before and the one the
 * focus goes to (coming, NULL: none) keep :focus-within.
 */
void
page_focus_set(
	struct page *page,
	struct dom_element *focused,
	int whole,
	int visible,
	struct dom_element *coming)
{
	struct dom_element *items[PAGE_POINTER_CHAIN_MAX];
	uint8_t wanted[PAGE_POINTER_CHAIN_MAX];
	struct page_user_chain *kept;
	struct dom_element *host;
	unsigned lost;
	size_t count;
	size_t listed;
	size_t at;
	size_t old;

	/* The elements around the focused one, each of which the focus is within. */
	kept = &page->focus_within;
	count = 0;
	if (focused != NULL) {
		count = pointer_focus_chain(focused, items);
		for (at = 0; at < count; at++)
			wanted[at] = DOM_USER_FOCUS_WITHIN;
	}

	/* The focused element itself has the focus, and it alone shows it. */
	if (focused != NULL && whole) {
		wanted[0] |= DOM_USER_FOCUS;
		if (visible)
			wanted[0] |= DOM_USER_FOCUS_VISIBLE;

		/* So do the hosts of the shadow trees it is in, those of them among the elements around it. */
		host = dom_shadow_host(dom_tree_root(&focused->node));
		while (host != NULL) {
			for (at = 0; at < count; at++) {
				if (items[at] == host)
					wanted[at] |= DOM_USER_FOCUS;
			}
			host = dom_shadow_host(dom_tree_root(&host->node));
		}
	}

	/* On the way to another element, the ones around it that the focus is within already stay so. */
	if (focused == NULL && coming != NULL) {
		listed = pointer_focus_chain(coming, items);
		for (at = 0; at < listed; at++) {
			/* Looks for the element among the ones that had the focus within. */
			for (old = 0; old < kept->count; old++) {
				if (kept->items[old] == items[at])
					break;
			}
			if (old == kept->count)
				continue;
			items[count] = items[at];
			wanted[count] = DOM_USER_FOCUS_WITHIN;
			count++;
		}
	}

	/* The old ones lose what they are to have no more, each in one write. */
	for (old = 0; old < kept->count; old++) {
		lost = DOM_USER_FOCUS | DOM_USER_FOCUS_VISIBLE | DOM_USER_FOCUS_WITHIN;
		for (at = 0; at < count; at++) {
			if (items[at] == kept->items[old]) {
				lost &= ~(unsigned)wanted[at];
				break;
			}
		}
		dom_element_set_user_state(kept->items[old], lost, 0);
	}

	/* The new ones get what they are to have, each in one write. */
	for (at = 0; at < count; at++)
		dom_element_set_user_state(items[at], wanted[at], 1);

	/* The chain is the one the page gave the states to. */
	for (at = 0; at < count; at++)
		kept->items[at] = items[at];
	for (at = count; at < kept->count; at++)
		kept->items[at] = NULL;
	kept->count = count;
}

/* Finds the element that has the mouse: the one asked to capture it last, while the page shows it; NULL for none. */
struct dom_node *
page_pointer_holder(
	struct page *page)
{
	struct page_pointer_state *state;
	int shown;

	/* The next pointer event makes the one asked for the pointer's capture. */
	state = &page->pointers[0];
	if (state->pending == NULL)
		return NULL;
	shown = page_pointer_shows(page, &state->pending->node);
	if (!shown)
		return NULL;

	/* Succeeded: the element. */
	return &state->pending->node;
}

/* Finds the pointer of a number, or NULL. */
static struct page_pointer_state *
pointer_find(
	struct page *page,
	int32_t id)
{
	size_t index;

	/* Each pointer in use. */
	for (index = 0; index < PAGE_POINTERS_MAX; index++) {
		if (page->pointers[index].used && page->pointers[index].id == id)
			return &page->pointers[index];
	}

	/* No pointer has the number. */
	return NULL;
}

/* Tells whether a node is in its document's shadow-including tree. */
static int
pointer_connected(
	const struct dom_node *node)
{
	/* A node without a document is in none. */
	if (node->document == NULL)
		return 0;
	return dom_is_connected(node);
}

/* Tells whether the page shows a document: its own, or one shown by an iframe in a document it shows (not one whose iframe left its document). */
static int
pointer_shown_document(
	struct page *page,
	const struct dom_document *document)
{
	int shown;

	(void)page_frame_owner(page, document, &shown);
	return shown;
}

/* Tells whether a node is in its document's tree, and the page still shows that document. */
int
page_pointer_shows(
	struct page *page,
	const struct dom_node *node)
{
	return pointer_connected(node) && pointer_shown_document(page, node->document);
}

/* Finds the root element (documentElement) of a document, or NULL when it has none. */
static struct dom_node *
pointer_document_root(
	struct dom_document *document)
{
	struct dom_node *node;

	/* A missing document has no root element. */
	if (document == NULL)
		return NULL;

	/* Walks the document's children to find its element child. */
	for (node = document->node.first_child; node != NULL; node = node->next) {
		if (node->type == DOM_ELEMENT)
			return node;
	}

	/* Succeeded: the document has no root element. */
	return NULL;
}

/* Returns the pressed document while its root element is still connected and shown by the page, clearing stale state otherwise. */
static struct dom_document *
pointer_down_document(
	struct page *page,
	struct page_pointer_state *state)
{
	int shown;

	/* No document is held when no press recorded one. */
	if (state->down_root == NULL)
		return NULL;

	/* Clears the held document once its iframe is removed, navigated, or replaced via document.open(). */
	shown = page_pointer_shows(page, state->down_root);
	if (!shown) {
		state->down_root = NULL;
		return NULL;
	}

	/* Succeeded: the pressed document is still live and shown. */
	return state->down_root->document;
}

/*
 * Finds the element a pointer's events go to: the one that captures it, or the one under the place.  *blank says the
 * place is in a blank document whose context is not made yet, where nothing listens: the element is its iframe, which
 * the pointer is over (for the boundary events of the iframe's document), and no other event goes to it.  A press
 * (make) makes that context first.  Returns 0, or ENOMEM.
 */
static int
pointer_target(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int make,
	struct dom_node **target,
	int *blank)
{
	struct dom_document *document;
	int shown;

	/* Explicit setPointerCapture takes precedence while the page still shows the capturing element. */
	*blank = 0;
	if (state->capture != NULL) {
		shown = page_pointer_shows(page, &state->capture->node);
		if (shown) {
			*target = &state->capture->node;
			return 0;
		}
	}

	/* While any mouse button is held, events stay within the first button's pressed document. */
	document = pointer_down_document(page, state);
	if (document != NULL) {
		*target = page_input_target_in_document(page, document, input->x, input->y);
		return 0;
	}

	/* The element under the place. */
	return page_input_target_at(page, input->x, input->y, make, target, blank);
}

/* Tells the number of the button held that a movement stands for (the main one first, then the middle and the secondary), or -1 for none. */
static int
pointer_held_button(
	unsigned buttons)
{
	/* The main button, then the auxiliary one, then the secondary one. */
	if ((buttons & 1U) != 0U)
		return 0;
	if ((buttons & 4U) != 0U)
		return 1;
	if ((buttons & 2U) != 0U)
		return 2;

	/* Succeeded: no button is held. */
	return -1;
}

/* Tells the pressure of a pointer with the buttons held. */
static double
pointer_pressure(
	unsigned buttons)
{
	/* A mouse button down presses half way. */
	if (buttons != 0U)
		return POINTER_PRESSURE_HELD;
	return 0.0;
}

/* Takes a move of the pointer: how far it went from the move before (nowhere for the first), and the place the next is measured from. */
static void
pointer_track(
	struct page_pointer_state *state,
	const struct page_pointer *input)
{
	/* The first move has none before it. */
	state->movement_x = 0.0;
	state->movement_y = 0.0;
	if (state->moved) {
		state->movement_x = (double)(input->client_x - state->moved_x);
		state->movement_y = (double)(input->client_y - state->moved_y);
	}

	/* This move is the one the next is measured from. */
	state->moved_x = input->client_x;
	state->moved_y = input->client_y;
	state->moved = 1;
}

/*
 * Fires one pointer event at a target.  A capture that was asked for takes hold before the input's first event
 * (pointer_process_capture); the one that a listener of these events asks for waits for the next input.
 */
static int
pointer_send(
	struct page *page,
	const struct page_pointer_state *state,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	const struct page_pointer *input,
	int button,
	unsigned buttons,
	struct dom_node *related,
	int *canceled)
{
	struct bind_window *window;
	struct bind_pointer pointer;
	struct bind_mouse mouse;
	struct bind_move *moves;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	size_t index;
	int moving;
	int error;

	/* The place, the button and the pointer. */
	memset(&mouse, 0, sizeof(mouse));
	mouse.client_x = (double)input->client_x;
	mouse.client_y = (double)input->client_y;
	mouse.page_x = (double)input->x;
	mouse.page_y = (double)input->y;
	mouse.button = button;
	mouse.buttons = buttons;
	mouse.modifiers = input->modifiers;
	page_input_frame_point(page, target, input->x, input->y, &mouse);

	/* Only the event of a move tells how far the pointer went. */
	moving = strcmp(type, "pointermove");
	if (moving == 0) {
		mouse.movement_x = state->movement_x;
		mouse.movement_y = state->movement_y;
	}
	memset(&pointer, 0, sizeof(pointer));
	pointer.id = state->id;
	pointer.type = state->type;
	pointer.primary = state->primary;
	pointer.width = POINTER_CONTACT_SIZE;
	pointer.height = POINTER_CONTACT_SIZE;
	pointer.pressure = pointer_pressure(buttons);
	window = page_input_window(page, target);

	/* The movements a merged move stands for; without the memory the move stands for itself. */
	moves = NULL;
	if (moving == 0 && input->move_count >= 2U)
		moves = malloc(input->move_count * sizeof(*moves));

	/* Moves them into the node's own document, as the move's place is. */
	if (moves != NULL) {
		/* Shifts each movement as far as the move's place was shifted. */
		for (index = 0; index < input->move_count; index++) {
			moves[index] = input->moves[index];
			moves[index].client_x += mouse.client_x - (double)input->client_x;
			moves[index].client_y += mouse.client_y - (double)input->client_y;
		}
		pointer.moves = moves;
		pointer.move_count = input->move_count;
	}

	/* The realm the event runs in lives through its listeners, as no other C code holds it. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &kept_realm);
	if (window != NULL && window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event is a task of the page: the cells its scripts leave go while they run. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_fire_pointer_event_covered(cover, window, target, type, flags, &mouse, &pointer, related, canceled);
	vm_cover_task_end(page->heap, cover);
	vm_pin_leave(page->heap, mark);
	free(moves);
	if (error != 0)
		return error;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/* Tells the window of a press or a release on a node, so that it closes what one outside it closes (nothing to do costs a test). */
static int
pointer_light_dismiss(
	struct page *page,
	struct dom_node *target,
	const struct page_pointer *input,
	int released)
{
	struct bind_window *window;
	struct bind_mouse mouse;
	unsigned needs;
	int error;

	/* Only a window with a popover or a dialog shown is asked. */
	window = page_input_window(page, target);
	if (window == NULL)
		return 0;
	needs = bind_close_needs(window);
	if ((needs & BIND_CLOSE_PRESS) == 0U)
		return 0;

	/* The place in the viewport of the node's own document. */
	memset(&mouse, 0, sizeof(mouse));
	mouse.client_x = (double)input->client_x;
	mouse.client_y = (double)input->client_y;
	mouse.page_x = (double)input->x;
	mouse.page_y = (double)input->y;
	page_input_frame_point(page, target, input->x, input->y, &mouse);
	error = bind_light_dismiss(window, target, released, mouse.client_x, mouse.client_y);
	if (error != 0)
		return error;

	/* Succeeded: the window was told. */
	return 0;
}

/* Fires a mouse event of the mouse pointer at a target; press_activated tells a mousedown whose pointerdown made the activation. */
static int
pointer_mouse_event(
	struct page *page,
	const struct page_pointer_state *state,
	struct dom_node *target,
	const char *type,
	unsigned flags,
	const struct page_pointer *input,
	int button,
	unsigned buttons,
	struct dom_node *related,
	int press_activated,
	int *canceled)
{
	struct bind_window *window;
	struct bind_mouse mouse;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	int moving;
	int error;

	/* A press or a release at a disabled form control is not dispatched; what the press does (the focus) still happens. */
	if ((strcmp(type, "mousedown") == 0 || strcmp(type, "mouseup") == 0) && page_input_disabled_at(target)) {
		*canceled = 0;
		return 0;
	}

	/* The place, the button and the modifiers. */
	memset(&mouse, 0, sizeof(mouse));
	mouse.client_x = (double)input->client_x;
	mouse.client_y = (double)input->client_y;
	mouse.page_x = (double)input->x;
	mouse.page_y = (double)input->y;
	mouse.button = button;
	mouse.buttons = buttons;
	mouse.modifiers = input->modifiers;
	mouse.press_activated = press_activated;
	page_input_frame_point(page, target, input->x, input->y, &mouse);

	/* Only the event of a move tells how far the pointer went. */
	moving = strcmp(type, "mousemove");
	if (moving == 0) {
		mouse.movement_x = state->movement_x;
		mouse.movement_y = state->movement_y;
	}

	/* A press and a release carry the count of the clicks in a row; the moves and the boundary events carry none. */
	if (strcmp(type, "mousedown") == 0 || strcmp(type, "mouseup") == 0)
		mouse.detail = input->clicks;
	window = page_input_window(page, target);

	/* The realm the event runs in lives through its listeners, as no other C code holds it. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &kept_realm);
	if (window != NULL && window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event is a task of the page: the cells its scripts leave go while they run. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_fire_mouse_event_ex_covered(cover, window, target, type, flags, &mouse, related, canceled);
	vm_cover_task_end(page->heap, cover);
	vm_pin_leave(page->heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Makes the capture a pointer asked for its own: the element that held it is told with lostpointercapture (the
 * document when the element left it), the new one with gotpointercapture; both carry the button of the input that
 * brings them.  Between the two the pointer goes over the new one, and the mouse's own events of that crossing follow.  A
 * slider whose thumb loses the mouse is dragged no more, and fires change.  Each input calls it once, before its events.
 */
static int
pointer_process_capture(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int button)
{
	struct dom_element *old;
	struct dom_element *over;
	struct dom_node *before;
	struct dom_node *target;
	int canceled;
	int held;
	int crossed;
	int shown;
	int thumb;
	int error;

	/* An element the page no longer shows (taken out, or its iframe was) cannot be asked for. */
	if (state->pending != NULL) {
		shown = page_pointer_shows(page, &state->pending->node);
		if (!shown)
			state->pending = NULL;
	}

	/* Nor can the thumb of a slider that can be dragged no more. */
	if (state->pending != NULL && state->pending_thumb) {
		held = page_range_held(page);
		if (!held)
			state->pending = NULL;
	}
	if (state->pending == NULL)
		state->pending_thumb = 0;

	/* Nothing changes. */
	if (state->capture == state->pending && state->capture_thumb == state->pending_thumb)
		return 0;

	/* The new capture is the pointer's from now on. */
	old = state->capture;
	thumb = state->capture_thumb;
	state->capture = state->pending;
	state->capture_thumb = state->pending_thumb;

	/* The one that held it is told, or its document when it left it; a document that is gone with its iframe hears nothing. */
	shown = 0;
	if (old != NULL)
		shown = pointer_shown_document(page, old->node.document);
	if (shown) {
		target = &old->node;
		if (!pointer_connected(target))
			target = &target->document->node;
		error = pointer_send(page, state, target, "lostpointercapture", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, input, button, state->buttons, NULL, &canceled);
		if (error != 0)
			return error;
	}

	/* The drag of a slider whose thumb held it is over. */
	if (thumb) {
		error = page_range_release(page);
		if (error != 0)
			return error;
	}

	/* Its listeners took the new one out: none holds the pointer. */
	if (state->capture != NULL) {
		shown = page_pointer_shows(page, &state->capture->node);
		if (!shown) {
			state->capture = NULL;
			state->pending = NULL;
		}
	}

	/* What the pointer was over stays a root over the listeners of the crossing. */
	over = state->over;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&over);
	if (error != 0)
		return error;
	before = NULL;
	if (over != NULL)
		before = &over->node;

	/* A script's capture takes the pointer over its element before that one is told; the mouse's own events of the crossing come after. */
	crossed = 0;
	if (state->capture != NULL && !state->capture_thumb && over != state->capture) {
		crossed = 1;
		state->over = state->capture;
		error = pointer_cross(page, state, before, &state->capture->node, input, button, POINTER_KINDS_POINTER);
		if (error != 0)
			goto done;
	}

	/* The one that holds it now is told. */
	if (state->capture != NULL) {
		error = pointer_send(page, state, &state->capture->node, "gotpointercapture", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, input, button, state->buttons, NULL, &canceled);
		if (error != 0)
			goto done;
	}

	/* Its listeners took it out: none holds the pointer, and its document is told before the input's own events. */
	shown = 1;
	if (state->capture != NULL)
		shown = page_pointer_shows(page, &state->capture->node);
	if (!shown) {
		target = &state->capture->node.document->node;
		shown = pointer_shown_document(page, state->capture->node.document);
		if (state->pending == state->capture)
			state->pending = NULL;
		state->capture = NULL;
		if (shown) {
			error = pointer_send(page, state, target, "lostpointercapture", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, input, button, state->buttons, NULL, &canceled);
			if (error != 0)
				goto done;
		}
	}

	/* The mouse's own events of the crossing. */
	if (crossed && state->capture != NULL && state->type == BIND_POINTER_MOUSE) {
		error = pointer_cross(page, state, before, &state->capture->node, input, button, POINTER_KINDS_MOUSE);
		if (error != 0)
			goto done;
	}

	/* Succeeded: the capture is the pointer's. */
	error = 0;
done:
	vm_heap_remove_root(page->heap, (struct vm_cell **)&over);
	return error;
}

/* Gives up the capture of a pointer that is up or cancelled, and tells the element at once. */
static int
pointer_release_capture(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int button)
{
	int error;

	/* Nothing is asked for any more. */
	state->pending = NULL;
	error = pointer_process_capture(page, state, input, button);
	if (error != 0)
		return error;

	/* Succeeded: the pointer is free. */
	return 0;
}

/* Lists a node's ancestors in the flat tree that take boundary events, the elements and the document (itself first) up to the root, at most POINTER_CHAIN_MAX of them. */
static size_t
pointer_chain(
	struct dom_node *node,
	struct dom_node **chain)
{
	size_t count;

	/* Each one, from the node outward. */
	count = 0;
	for (; node != NULL && count < POINTER_CHAIN_MAX; node = dom_flat_parent(node)) {
		if (node->type == DOM_ELEMENT || node->type == DOM_DOCUMENT) {
			chain[count] = node;
			count++;
		}
	}

	/* The chain. */
	return count;
}

/*
 * Lists the elements around a node in the flat tree, the node first, going on from a document to the iframe that shows it
 * (in the page's agent); those of a document end at one in the top layer.  At most PAGE_POINTER_CHAIN_MAX of them, the
 * outer ones left out.  Returns their count.
 */
static size_t
pointer_user_chain(
	struct page *page,
	struct dom_node *target,
	struct dom_element **items)
{
	struct dom_node *chain[POINTER_CHAIN_MAX];
	struct dom_element *owner;
	struct dom_node *node;
	size_t listed;
	size_t count;
	size_t at;
	int shown;
	int top;

	/* Each document from the node's up to the page's own. */
	count = 0;
	node = target;
	while (node != NULL && count < PAGE_POINTER_CHAIN_MAX) {
		listed = pointer_chain(node, chain);

		/* Its elements, not the document. */
		for (at = 0; at < listed && count < PAGE_POINTER_CHAIN_MAX; at++) {
			if (chain[at]->type != DOM_ELEMENT)
				continue;
			items[count] = (struct dom_element *)chain[at];
			count++;

			/* One in the top layer is the last of its document. */
			top = pointer_top_layer((const struct dom_element *)chain[at]);
			if (top)
				break;
		}

		/* On to the iframe that shows the document (the page's own has none). */
		node = NULL;
		if (listed != 0 && chain[listed - 1U]->type == DOM_DOCUMENT) {
			owner = page_frame_owner(page, (const struct dom_document *)chain[listed - 1U], &shown);
			if (owner != NULL)
				node = &owner->node;
		}
	}

	/* Succeeded: the elements around the node. */
	return count;
}

/*
 * Lists after the elements of a chain the labeled controls of the labels among them, without what is around a control; one
 * listed already, or another label's, is listed once.  Returns the new count.
 */
static size_t
pointer_user_labels(
	struct dom_element **items,
	size_t count)
{
	struct dom_element *control;
	size_t around;
	size_t index;
	size_t at;
	int is_label;

	/* The labels among the elements. */
	around = count;
	for (index = 0; index < around && count < PAGE_POINTER_CHAIN_MAX; index++) {
		is_label = dom_element_is(&items[index]->node, DOM_NS_HTML, DOM_TAG_LABEL);
		if (!is_label)
			continue;
		control = dom_label_control(items[index]);
		if (control == NULL)
			continue;

		/* Looks for the control among the elements listed. */
		for (at = 0; at < count; at++) {
			if (items[at] == control)
				break;
		}

		/* One not listed goes after them. */
		if (at == count) {
			items[count] = control;
			count++;
		}
	}

	/* The chain and the controls. */
	return count;
}

/*
 * Gives a state to the elements of a chain (innermost first) in place of the ones the page gave it before.  The ends the two
 * share are left alone; of the rest, those not in the new one lose it before the new ones get it.
 */
static void
pointer_user_set(
	struct page *page,
	struct page_user_chain *kept,
	struct dom_element *const *items,
	size_t count,
	unsigned state)
{
	size_t old;
	size_t fresh;
	size_t at;
	size_t other;

	/* The outer elements the two chains share. */
	old = kept->count;
	fresh = count;
	while (old != 0 && fresh != 0 && kept->items[old - 1U] == items[fresh - 1U]) {
		old--;
		fresh--;
	}

	/* The old ones that are not among the new rest lose the state. */
	for (at = 0; at < old; at++) {
		/* Looks for the element among the new rest. */
		for (other = 0; other < fresh; other++) {
			if (items[other] == kept->items[at])
				break;
		}
		if (other == fresh) {
			dom_element_set_user_state(kept->items[at], state, 0);
			pointer_user_painted(page, kept->items[at]);
		}
	}

	/* The new rest gets it. */
	for (at = 0; at < fresh; at++) {
		dom_element_set_user_state(items[at], state, 1);
		pointer_user_painted(page, items[at]);
	}

	/* The chain is the one the page gave the state to. */
	for (at = 0; at < count; at++)
		kept->items[at] = items[at];
	for (at = count; at < kept->count; at++)
		kept->items[at] = NULL;
	kept->count = count;
}

/* Has the page painted again after a state of the pointer's came to or left a control the theme draws, whose colors follow it with no rule of a sheet. */
static void
pointer_user_painted(
	struct page *page,
	const struct dom_element *element)
{
	const struct layout_box *box;
	int kind;
	int disabled;

	/* Only a control that can be used answers the pointer. */
	kind = dom_control_kind(element);
	if (kind == DOM_CONTROL_NONE || kind == DOM_CONTROL_HIDDEN)
		return;
	disabled = dom_element_disabled(element);
	if (disabled)
		return;

	/* A control of the page's own document whose look the page gives does not change; an iframe's is painted again in any case. */
	if (element->node.document == page->document) {
		box = layout_box_of(&page->layout, &element->node);
		if (box == NULL)
			return;
		if (!box->style->native_look && kind != DOM_CONTROL_CHECKBOX && kind != DOM_CONTROL_RADIO && kind != DOM_CONTROL_RANGE)
			return;
	}
	page->focus_generation++;
}

/* Takes the states of a chain from the elements the page no longer shows, and drops them from it. */
static void
pointer_user_sweep(
	struct page *page,
	struct page_user_chain *kept,
	unsigned states)
{
	struct dom_element *element;
	size_t count;
	size_t at;
	int shown;

	/* The elements the page still shows stay, in their order. */
	count = 0;
	for (at = 0; at < kept->count; at++) {
		element = kept->items[at];
		shown = page_pointer_shows(page, &element->node);
		if (!shown) {
			dom_element_set_user_state(element, states, 0);
			continue;
		}
		kept->items[count] = element;
		count++;
	}

	/* The places past them hold nothing. */
	for (at = count; at < kept->count; at++)
		kept->items[at] = NULL;
	kept->count = count;
}

/* Tells whether an element is in the top layer: a shown popover, a modal dialog, or a fullscreen element. */
static int
pointer_top_layer(
	const struct dom_element *element)
{
	if (element->popover_open)
		return 1;
	if (element->dialog_modal)
		return 1;
	if (element->fullscreen == 1)
		return 1;
	return 0;
}

/*
 * Lists the elements around an element in the flat tree of its document, itself first, up to one in the top layer; at most
 * PAGE_POINTER_CHAIN_MAX of them, the outer ones left out.  Returns their count.
 */
static size_t
pointer_focus_chain(
	struct dom_element *element,
	struct dom_element **items)
{
	struct dom_node *node;
	size_t count;
	int top;

	/* Each element from this one outward (not the documents). */
	count = 0;
	for (node = &element->node; node != NULL && count < PAGE_POINTER_CHAIN_MAX; node = dom_flat_parent(node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		items[count] = (struct dom_element *)node;
		count++;

		/* One in the top layer ends the chain: what it is placed in does not contain it for the user. */
		top = pointer_top_layer((const struct dom_element *)node);
		if (top)
			break;
	}

	/* Succeeded: the elements around the element. */
	return count;
}

/* Where the kept chain's level begins (counted from the page's own document), or SIZE_MAX when it keeps fewer levels before it. */
static size_t
pointer_kept_start(
	const struct page_pointer_state *state,
	size_t level)
{
	size_t index;

	/* Past the document that ends each level before it. */
	for (index = 0; level > 0 && index < state->over_count; index++) {
		if (state->over_chain[index]->type == DOM_DOCUMENT)
			level--;
	}
	if (level != 0)
		return SIZE_MAX;
	return index;
}

/* The number of nodes of the kept level that begins at start, up to its document (none when it has no document). */
static size_t
pointer_kept_count(
	const struct page_pointer_state *state,
	size_t start)
{
	size_t index;

	/* Up to the first document. */
	for (index = start; index < state->over_count; index++) {
		if (state->over_chain[index]->type == DOM_DOCUMENT)
			return index + 1U - start;
	}
	return 0;
}

/*
 * Keeps the chain of the element a pointer is over in the document of a level (count nodes ending with the document,
 * none for NULL) in place of the ones it kept from that level in; it keeps none of it, and keeps the levels it has,
 * when it lacks the levels before.
 */
static void
pointer_keep_chain(
	struct page_pointer_state *state,
	size_t level,
	struct dom_node **chain,
	size_t count)
{
	size_t start;
	size_t index;

	/* The new ones after the levels before, then nothing where the old ones were past them (so that they are let go of). */
	start = pointer_kept_start(state, level);
	if (start == SIZE_MAX) {
		start = state->over_count;
	} else if (count != 0 && chain[count - 1U]->type == DOM_DOCUMENT && count <= POINTER_CHAIN_MAX - start) {
		for (index = 0; index < count; index++)
			state->over_chain[start + index] = chain[index];
		start += count;
	}
	for (index = start; index < state->over_count; index++)
		state->over_chain[index] = NULL;
	state->over_count = start;
}

/* Makes nodes roots of the page's heap while listeners run; on a failure none is (ENOMEM). */
static int
pointer_hold(
	struct page *page,
	struct dom_node **nodes,
	size_t count)
{
	size_t index;
	int error;

	/* Each one, in order. */
	for (index = 0; index < count; index++) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&nodes[index]);
		if (error != 0) {
			pointer_let_go(page, nodes, index);
			return error;
		}
	}

	/* Succeeded: the nodes are held. */
	return 0;
}

/* Lets go of the nodes pointer_hold held (the last first, as the heap finds its newest roots first). */
static void
pointer_let_go(
	struct page *page,
	struct dom_node **nodes,
	size_t count)
{
	/* Each one, from the last. */
	while (count > 0) {
		count--;
		vm_heap_remove_root(page->heap, (struct vm_cell **)&nodes[count]);
	}
}

/*
 * Finds the element the click of a release goes to: the element that captured the pointer, or the nearest one around
 * both the element the press landed on and the one the release did, in the flat tree.  There is none (NULL) when the
 * press's element left its document (or the page no longer shows that document), or the two are in different documents.
 */
static struct dom_node *
pointer_click_target(
	struct page *page,
	struct dom_node *down,
	struct dom_node *up,
	int captured)
{
	struct dom_node *node;
	size_t down_depth;
	size_t up_depth;

	/* The press's element must still be in the document the release is in. */
	if (down == NULL || up == NULL || !page_pointer_shows(page, down) || down->document != up->document)
		return NULL;
	if (captured)
		return up;

	/* Both at the same depth, then up together until they meet. */
	down_depth = 0;
	for (node = down; node != NULL; node = dom_flat_parent(node))
		down_depth++;
	up_depth = 0;
	for (node = up; node != NULL; node = dom_flat_parent(node))
		up_depth++;
	for (; down_depth > up_depth; down_depth--)
		down = dom_flat_parent(down);
	for (; up_depth > down_depth; up_depth--)
		up = dom_flat_parent(up);
	while (down != up) {
		down = dom_flat_parent(down);
		up = dom_flat_parent(up);
	}

	/* An element (the document is not one). */
	if (down == NULL || down->type != DOM_ELEMENT)
		return NULL;
	return down;
}

/* Tells whether a press on a node could begin a drag and drop: the node or an element around it, in the flat tree, is draggable. */
static int
pointer_drags(
	struct dom_node *node)
{
	int draggable;

	/* From the node outward; one that is not draggable leaves it to the ones around it. */
	for (; node != NULL; node = dom_flat_parent(node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		draggable = bind_element_draggable((const struct dom_element *)node);
		if (draggable)
			return 1;
	}

	/* None is. */
	return 0;
}

/* Fires one boundary event (over, out, enter or leave) as a pointer event or a mouse event. */
static int
pointer_boundary_event(
	struct page *page,
	struct page_pointer_state *state,
	int kind,
	const char *name,
	struct dom_node *target,
	struct dom_node *related,
	const struct page_pointer *input,
	int button)
{
	char type[24];
	unsigned flags;
	int canceled;
	int error;

	/* Over and out bubble and can be canceled; enter and leave do neither. */
	flags = 0U;
	if (strcmp(name, "over") == 0 || strcmp(name, "out") == 0)
		flags = BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED;

	/* A pointer event has the button of the input that brings it (none: -1); a mouse event's is the number of a button held, or -1 when none is. */
	if (kind == POINTER_KIND_POINTER) {
		snprintf(type, sizeof(type), "pointer%s", name);
		error = pointer_send(page, state, target, type, flags, input, button, state->buttons, related, &canceled);
	} else {
		snprintf(type, sizeof(type), "mouse%s", name);
		error = pointer_mouse_event(page, state, target, type, flags, input, pointer_held_button(state->buttons), state->buttons, related, 0, &canceled);
	}
	if (error != 0)
		return error;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Lists the elements a node is in through the page's iframes of the same agent, outermost first: the iframe in the
 * page's own document, the one in that iframe's document, and so on down to the node.  A node whose document the page
 * no longer shows is alone in the list.
 */
static size_t
pointer_frames(
	struct page *page,
	struct dom_node *node,
	struct dom_node **frames)
{
	struct dom_node *up[PAGE_FRAME_DEPTH + 1];
	struct dom_element *owner;
	size_t count;
	size_t index;
	int shown;

	/* From the node up to the page's own document, each iframe that shows the document of the one before. */
	count = 0;
	up[count++] = node;
	while (node->document != page->document) {
		owner = page_frame_owner(page, node->document, &shown);
		if (owner == NULL || count > PAGE_FRAME_DEPTH) {
			frames[0] = up[0];
			return 1;
		}
		node = &owner->node;
		up[count++] = node;
	}

	/* Outermost first. */
	for (index = 0; index < count; index++)
		frames[index] = up[count - 1U - index];
	return count;
}

/*
 * Lists the elements a node was in through iframes as the pointer kept them, outermost first, when the page no longer
 * shows the node's document: as far as the page still shows their documents (the node alone when it kept none).
 */
static size_t
pointer_kept_frames(
	struct page *page,
	const struct page_pointer_state *state,
	struct dom_node *node,
	struct dom_node **frames)
{
	struct dom_element *owner;
	size_t count;
	size_t start;
	size_t level;
	int shown;

	/* The element each kept level begins with, which ends with the node. */
	count = 0;
	for (start = 0; start < state->over_count && count <= PAGE_FRAME_DEPTH; start += level) {
		level = pointer_kept_count(state, start);
		if (level == 0)
			break;
		frames[count++] = state->over_chain[start];
	}
	if (count == 0 || frames[count - 1U] != node)
		count = 0;

	/* The levels whose documents the page shows through the iframes before them. */
	for (level = 0; level < count; level++) {
		owner = NULL;
		if (level != 0)
			owner = page_frame_owner(page, frames[level]->document, &shown);
		if (level == 0 ? frames[0]->document != page->document : owner == NULL || &owner->node != frames[level - 1U])
			break;
	}
	if (level == 0) {
		frames[0] = node;
		return 1;
	}
	return level;
}

/* The node above one in the flat tree that takes boundary events (an element or the document), or NULL. */
static struct dom_node *
pointer_chain_parent(
	struct dom_node *node)
{
	/* Up the flat tree. */
	for (node = dom_flat_parent(node); node != NULL; node = dom_flat_parent(node)) {
		if (node->type == DOM_ELEMENT || node->type == DOM_DOCUMENT)
			return node;
	}
	return NULL;
}

/*
 * Where the pointer leaves from in a document when its events of one kind begin, from the element it was over and
 * that element's ancestors as they were (chain): the element, or, when listeners took it out of its place, the
 * nearest one around it they left in place (*removed: it gets no out).  NULL when none is left.
 */
static struct dom_node *
pointer_exited(
	struct dom_node **chain,
	size_t count,
	int *removed)
{
	size_t index;

	/* From the root down, as far as each one is still in the document under the one after it. */
	index = count;
	while (index > 0 && pointer_connected(chain[index - 1U]) &&
	    (index == count || pointer_chain_parent(chain[index - 1U]) == chain[index]))
		index--;
	*removed = index != 0;
	if (index == count)
		return NULL;
	return chain[index];
}

/*
 * Whether the chain the pointer kept at a level, which begins with node, is no longer where node is: listeners took
 * node or an element around it out of its place since (the levels that do not begin with node are never moved).
 */
static int
pointer_kept_moved(
	struct page_pointer_state *state,
	size_t level,
	struct dom_node *node)
{
	size_t start;
	int removed;

	/* The kept chain, as far as each one is still in place. */
	start = pointer_kept_start(state, level);
	if (start >= state->over_count || state->over_chain[start] != node)
		return 0;
	(void)pointer_exited(&state->over_chain[start], pointer_kept_count(state, start), &removed);
	return removed;
}

/*
 * The pointer goes from one element (NULL for none) to another (NULL for none) of the same document: out and leave
 * for the ones it leaves, over and enter for the ones it enters, as pointer events and then as mouse events.  The
 * element it was over is where its last boundary events found it (listeners may have taken it out since); each kind
 * starts from where the listeners before it left the elements, and finds the ancestors after its out.  The document
 * is at a level of the page's iframes (0 for the page's own), and inner is the element the whole crossing goes to.
 */
static int
pointer_cross_in(
	struct page *page,
	struct page_pointer_state *state,
	size_t level,
	struct dom_node *inner,
	struct dom_node *old,
	struct dom_node *target,
	const struct page_pointer *input,
	int button,
	int kinds)
{
	struct dom_node *before[POINTER_CHAIN_MAX];
	struct dom_node *old_chain[POINTER_CHAIN_MAX];
	struct dom_node *new_chain[POINTER_CHAIN_MAX];
	struct dom_node *exited;
	size_t before_count;
	size_t old_count;
	size_t new_count;
	size_t left;
	size_t entered;
	size_t index;
	size_t start;
	int removed;
	int kept;
	int kind;
	int error;

	/* The element it was over and the ones around it, as the pointer kept them, or else as they are now. */
	before_count = 0;
	start = pointer_kept_start(state, level);
	kept = old != NULL && start < state->over_count && state->over_chain[start] == old;
	if (kept) {
		before_count = pointer_kept_count(state, start);
		memcpy(before, &state->over_chain[start], before_count * sizeof(before[0]));
	} else if (old != NULL) {
		before_count = pointer_chain(old, before);
	}
	error = pointer_hold(page, before, before_count);
	if (error != 0)
		return error;

	/* The pointer keeps none until it finds the chain of the element it goes to. */
	if (kept)
		pointer_keep_chain(state, level, NULL, 0);

	/* The pointer events, then the mouse events (the ones that kinds asks for). */
	for (kind = POINTER_KIND_POINTER; kind <= POINTER_KIND_MOUSE; kind++) {
		if ((kind == POINTER_KIND_POINTER && kinds == POINTER_KINDS_MOUSE) || (kind == POINTER_KIND_MOUSE && kinds == POINTER_KINDS_POINTER))
			continue;

		/* The element it leaves, unless listeners took it out. */
		exited = pointer_exited(before, before_count, &removed);
		if (exited != NULL && !removed) {
			error = pointer_boundary_event(page, state, kind, "out", exited, target, input, button);
			if (error != 0)
				goto done;
		}

		/* The elements either side as out's listeners left them, and what they share at the root. */
		old_count = 0;
		if (exited != NULL && pointer_connected(exited))
			old_count = pointer_chain(exited, old_chain);
		new_count = 0;
		if (target != NULL && pointer_connected(target))
			new_count = pointer_chain(target, new_chain);
		left = old_count;
		entered = new_count;
		while (left > 0 && entered > 0 && old_chain[left - 1U] == new_chain[entered - 1U]) {
			left--;
			entered--;
		}

		/* The pointer keeps the chain it enters the element it is now over with (none: it entered nothing). */
		if (target != NULL && state->over != NULL && inner == &state->over->node)
			pointer_keep_chain(state, level, new_chain, new_count);
		error = pointer_hold(page, old_chain, left);
		if (error != 0)
			goto done;
		error = pointer_hold(page, new_chain, entered);
		if (error != 0) {
			pointer_let_go(page, old_chain, left);
			goto done;
		}

		/* The ones that hold it no more (innermost first), then the one it enters and the ones that hold it now (outermost first). */
		for (index = 0; index < left && error == 0; index++)
			error = pointer_boundary_event(page, state, kind, "leave", old_chain[index], target, input, button);
		if (error == 0 && new_count != 0)
			error = pointer_boundary_event(page, state, kind, "over", target, exited, input, button);
		for (index = entered; index > 0 && error == 0; index--)
			error = pointer_boundary_event(page, state, kind, "enter", new_chain[index - 1U], exited, input, button);
		pointer_let_go(page, new_chain, entered);
		pointer_let_go(page, old_chain, left);
		if (error != 0)
			goto done;
	}

	/* Succeeded: the crossing is told. */
	error = 0;
done:
	pointer_let_go(page, before, before_count);
	return error;
}

/*
 * The pointer goes from one element (NULL for none) to another (NULL for none), which may be in iframes of the same
 * agent: each document sees the crossing of its own elements, an iframe standing for what is in it, and the document
 * the pointer leaves or enters sees no element on the other side.  The documents it leaves come first (innermost
 * first), then the one both are in, then the ones it enters (outermost first).
 */
static int
pointer_cross(
	struct page *page,
	struct page_pointer_state *state,
	struct dom_node *old,
	struct dom_node *target,
	const struct page_pointer *input,
	int button,
	int kinds)
{
	struct dom_node *old_frames[PAGE_FRAME_DEPTH + 1];
	struct dom_node *new_frames[PAGE_FRAME_DEPTH + 1];
	size_t old_count;
	size_t new_count;
	size_t shared;
	size_t limit;
	size_t level;
	int crossed;
	int error;

	/* The mouse gives :hover to what it goes to before any event tells of it. */
	if (state == &page->pointers[0])
		page_hover_set(page, target);

	/*
	 * The elements either side in each document, and the documents where they are the same: up to the last one the
	 * pointer kept, when the page no longer shows the old element's document and listeners moved that last one (it
	 * crosses into the iframe's new place there).
	 */
	old_count = 0;
	if (old != NULL)
		old_count = pointer_frames(page, old, old_frames);
	limit = old_count;
	if (old_count == 1 && old->document != page->document) {
		old_count = pointer_kept_frames(page, state, old, old_frames);
		limit = old_count;
		if (pointer_kept_moved(state, old_count - 1U, old_frames[old_count - 1U]))
			limit--;
	}
	new_count = 0;
	if (target != NULL)
		new_count = pointer_frames(page, target, new_frames);
	shared = 0;
	while (shared < limit && shared < new_count && old_frames[shared] == new_frames[shared])
		shared++;
	crossed = shared < old_count && shared < new_count && old_frames[shared]->document == new_frames[shared]->document;

	/* Both frame chains (including old and target) stay rooted while boundary listeners run across documents. */
	error = pointer_hold(page, old_frames, old_count);
	if (error != 0)
		return error;
	error = pointer_hold(page, new_frames, new_count);
	if (error != 0) {
		pointer_let_go(page, old_frames, old_count);
		return error;
	}

	/* The documents it leaves, innermost first; then the one where it goes from one element to another. */
	error = 0;
	for (level = old_count; level > shared + (size_t)crossed && error == 0; level--)
		error = pointer_cross_in(page, state, level - 1U, target, old_frames[level - 1U], NULL, input, button, kinds);
	if (error == 0 && crossed) {
		error = pointer_cross_in(page, state, shared, target, old_frames[shared], new_frames[shared], input, button, kinds);
		shared++;
	}

	/* The documents it enters, outermost first. */
	for (level = shared; level < new_count && error == 0; level++)
		error = pointer_cross_in(page, state, level, target, NULL, new_frames[level], input, button, kinds);

	pointer_let_go(page, new_frames, new_count);
	pointer_let_go(page, old_frames, old_count);
	if (error != 0)
		return error;

	/* Succeeded: the crossing is told. */
	return 0;
}

/* The mouse moves: the boundary events of the element it is over, then (moves; not when only the page moved under it) pointermove and mousemove. */
static int
pointer_move(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int moves,
	int *canceled)
{
	struct dom_node *target;
	struct dom_node *old;
	int pointer_canceled;
	int blank;
	int error;

	/* A capture asked for takes hold first, and decides where the events go. */
	state->buttons = input->buttons;
	if (state->buttons == 0U)
		state->down_root = NULL;
	error = pointer_process_capture(page, state, input, -1);
	if (error != 0)
		return error;
	error = pointer_target(page, state, input, 0, &target, &blank);
	if (error != 0 || target == NULL)
		return error;

	/* The target stays rooted across boundary, pointermove, and mousemove listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* The element it is over changed. */
	old = NULL;
	if (state->over != NULL)
		old = &state->over->node;
	if (old != target) {
		state->over = (struct dom_element *)target;
		error = pointer_cross(page, state, old, target, input, -1, POINTER_KINDS_BOTH);
		if (error != 0)
			goto done;
	} else if (state == &page->pointers[0] && (page->hover.count == 0 || page->hover.items[0] != (struct dom_element *)target)) {
		/* The same element, which left the document and came back (or an ancestor did) since: the mouse is over it anew. */
		page_hover_set(page, target);
	}

	/* The mouse's move is measured from the one before, even where no event tells it. */
	if (moves)
		pointer_track(state, input);

	/* The move (none in a blank document, where nothing listens, nor of a mouse that stayed). */
	if (blank || !moves) {
		error = 0;
		goto done;
	}
	error = pointer_send(page, state, target, "pointermove", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, -1, state->buttons, NULL, &pointer_canceled);
	if (error != 0)
		goto done;

	/* Drops the held pressed document if a pointermove handler detached, navigated, or reopened it. */
	if (state->down_root != NULL && !page_pointer_shows(page, state->down_root))
		state->down_root = NULL;

	if (state->prevent_mouse) {
		*canceled = 1;
		error = 0;
		goto done;
	}
	if (!pointer_shown_document(page, target->document)) {
		error = 0;
		goto done;
	}
	error = pointer_mouse_event(page, state, target, "mousemove", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, pointer_held_button(state->buttons), state->buttons, NULL, 0, canceled);

done:
	/* No later event, of a button or of another input, tells this movement. */
	state->movement_x = 0.0;
	state->movement_y = 0.0;
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the move is told. */
	return 0;
}

/* A mouse button goes down: pointerdown for the first, a move with the button's number for the next, and mousedown. */
static int
pointer_press(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int *canceled)
{
	struct dom_node *chain[POINTER_CHAIN_MAX];
	struct dom_node *target;
	struct dom_node *old;
	unsigned before;
	size_t count;
	size_t index;
	int pointer_canceled;
	int press_activated;
	int blank;
	int error;

	/* No press is kept until this one finds its element (an earlier press's node is not used for this one's focus). */
	state->pressed = NULL;
	if (input->button == 0) {
		state->down_drags = 0;
		state->down_x = input->x;
		state->down_y = input->y;
		state->down_client_x = input->client_x;
		state->down_client_y = input->client_y;
		state->down_modifiers = input->modifiers;
		state->down_tried = 0;
		state->given_up = 0;
	}

	/* The buttons held now; a capture asked for takes hold first.  A press goes into a blank document (its context is made). */
	before = state->buttons;
	state->buttons = input->buttons;
	if (before == 0U)
		state->down_root = NULL;
	state->down = NULL;
	state->click = NULL;
	state->link = NULL;
	error = pointer_process_capture(page, state, input, input->button);
	if (error != 0)
		return error;
	error = pointer_target(page, state, input, 1, &target, &blank);
	if (error != 0 || target == NULL)
		return error;

	/* The first button's press binds subsequent moves and releases to its document until all buttons are released. */
	if (before == 0U && !blank)
		state->down_root = pointer_document_root(target->document);

	/* The press moves the focus to the element it landed on (not one the pointer's capture chose), and its click needs it. */
	if (state->capture == NULL && !blank)
		state->pressed = target;
	if (!blank)
		state->down = target;

	/* The first button down presses it (:active), before the page hears of the press. */
	if (before == 0U)
		page_active_set(page, target, 0);

	/* The element and the ones around it, held while the listeners run: mousedown goes to the first of them still in the document. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;
	count = pointer_chain(target, chain);
	error = pointer_hold(page, chain, count);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
		return error;
	}

	/* The element it is over changed (a press with no move before it). */
	old = NULL;
	if (state->over != NULL)
		old = &state->over->node;
	if (old != target) {
		state->over = (struct dom_element *)target;
		error = pointer_cross(page, state, old, target, input, input->button, POINTER_KINDS_BOTH);
		if (error != 0)
			goto done;
	}

	/*
	 * The first button down is the pointer's pointerdown; a canceled one keeps the mouse events away.  It makes the
	 * press's activation, which its mousedown does not make again.
	 */
	press_activated = 0;
	if (before == 0U) {
		press_activated = 1;
		state->prevent_mouse = 0;
		pointer_canceled = 0;
		error = pointer_send(page, state, target, "pointerdown", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, input->button, state->buttons, NULL, &pointer_canceled);
		if (error != 0)
			goto done;
		if (pointer_canceled)
			state->prevent_mouse = 1;

		/* A popover or a dialog outside the press notes it, canceled or not. */
		if (!blank) {
			error = pointer_light_dismiss(page, target, input, 0);
			if (error != 0)
				goto done;
		}
	} else {
		/* A button down with another held is a move that changes the buttons. */
		error = pointer_send(page, state, target, "pointermove", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, input->button, state->buttons, NULL, &pointer_canceled);
		if (error != 0)
			goto done;
	}

	/* A canceled pointerdown cancels what a press does too (the focus), and the mouse events stay away. */
	if (state->prevent_mouse) {
		state->pressed = NULL;
		*canceled = 1;
		goto done;
	}

	/* The mousedown goes where pointerdown went, or to the nearest element around it its listeners left in the document (none when they took out the iframe that showed it). */
	for (index = 0; index < count && !page_pointer_shows(page, chain[index]); index++)
		continue;
	if (index != 0)
		state->pressed = NULL;
	if (index < count)
		error = pointer_mouse_event(page, state, chain[index], "mousedown", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, input->button, state->buttons, NULL, press_activated, canceled);
	if (error != 0)
		goto done;

	/* The main button's press that was not canceled may begin a drag and drop, as the listeners left the elements. */
	if (input->button == 0 && !*canceled)
		state->down_drags = pointer_drags(state->down);

	/* Drops the held pressed document if a press handler detached, navigated, or reopened it. */
	if (state->down_root != NULL && !page_pointer_shows(page, state->down_root))
		state->down_root = NULL;

done:
	pointer_let_go(page, chain, count);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	return error;
}

/* A mouse button goes up: pointerup for the last, a move with the button's number for the others, and mouseup. */
static int
pointer_release(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int *canceled)
{
	struct page_pointer told;
	struct dom_node *target;
	struct dom_node *old;
	int pointer_canceled;
	int captured;
	int ended;
	int held;
	int blank;
	int error;

	/* The buttons held now; a capture asked for takes hold first. */
	state->pressed = NULL;
	state->click = NULL;
	state->click_far = 0;
	state->link = NULL;
	state->buttons = input->buttons;

	/* With the main button or the last one up nothing is pressed, before the page hears of the release. */
	if (state->buttons == 0U || input->button == 0)
		page_active_set(page, NULL, 0);
	error = pointer_process_capture(page, state, input, input->button);
	if (error == 0)
		error = pointer_target(page, state, input, 0, &target, &blank);
	if (error != 0 || target == NULL || blank) {
		state->down = NULL;
		if (state->buttons == 0U)
			state->down_root = NULL;
		if (error != 0 || target == NULL)
			return error;
	}
	captured = state->capture != NULL && target == &state->capture->node;

	/* The element is held while the listeners run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* The element it is over changed (a release with no move before it). */
	old = NULL;
	if (state->over != NULL)
		old = &state->over->node;
	if (old != target) {
		state->over = (struct dom_element *)target;
		error = pointer_cross(page, state, old, target, input, input->button, POINTER_KINDS_BOTH);
		if (error != 0)
			goto done;
	}

	/* The last button up is pointerup; another is a move that changes the buttons (neither in a blank document, where nothing listens). */
	error = 0;
	if (!blank && state->buttons == 0U)
		error = pointer_send(page, state, target, "pointerup", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, input->button, 0U, NULL, &pointer_canceled);
	else if (!blank)
		error = pointer_send(page, state, target, "pointermove", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, input->button, state->buttons, NULL, &pointer_canceled);
	if (error != 0)
		goto done;

	/* The last button up closes what a press and a release outside close, before its click acts. */
	if (!blank && state->buttons == 0U) {
		error = pointer_light_dismiss(page, target, input, 1);
		if (error != 0)
			goto done;
	}

	/* The mouse event, to the element that had the pointer when it went up (none when the listeners took out the iframe that showed its document).  A release whose press another button's release ended counts no click. */
	if (!state->prevent_mouse && !blank && pointer_shown_document(page, target->document)) {
		told = *input;
		if (state->down == NULL)
			told.clicks = 0;
		error = pointer_mouse_event(page, state, target, "mouseup", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &told, input->button, state->buttons, NULL, 0, canceled);
		if (error != 0)
			goto done;
	}

	/* The main button up ends the drag of a slider, which fires change (after a canceled mouseup, the end of the thumb's capture does). */
	ended = 0;
	if (input->button == 0 && state->capture_thumb)
		ended = 1;
	if (ended && !*canceled) {
		error = page_range_release(page);
		if (error != 0)
			goto done;
	}

	/* The click goes to the element both the press and the release were in, as the listeners left them. */
	state->click = pointer_click_target(page, state->down, target, captured);
	state->down = NULL;

	/* The click comes however far from the press the release is (a selection's drag too), but for a main button's press that could have begun a drag and drop. */
	if (state->click != NULL && (input->button != 0 || !state->down_drags))
		state->click_far = 1;

	/* The last button up ends the press: the mouse events come again and the pressed document is released. */
	ended = 0;
	held = 0;
	if (state->buttons == 0U) {
		state->prevent_mouse = 0;
		if (state->down_root != NULL) {
			state->down_root = NULL;
			held = 1;
		}
		ended = 1;
	}

	/* The capture is given up with it, and a slider's thumb's with the drag, even while another button is held. */
	if (state->capture_thumb && state->pending == NULL)
		ended = 1;
	if (ended) {
		if (state->capture != NULL)
			held = 1;
		error = pointer_release_capture(page, state, input, input->button);
		if (error != 0)
			goto done;

		/* The pointer is then over what is under it, which the capture kept from it (a blank document's iframe, for one). */
		if (held) {
			error = page_input_target_at(page, input->x, input->y, 0, &target, &blank);
			if (error != 0)
				goto done;
			old = NULL;
			if (state->over != NULL)
				old = &state->over->node;
			if (target != NULL && old != target) {
				state->over = (struct dom_element *)target;
				error = pointer_cross(page, state, old, target, input, input->button, POINTER_KINDS_BOTH);
				if (error != 0)
					goto done;
			}
		}
	}

done:
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	return error;
}

/* The pointer leaves the page: out and leave for the element it was over (the pointer's captured one is not left). */
static int
pointer_leave(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input)
{
	int error;

	/* The first move after the pointer comes back is measured from none. */
	state->moved = 0;

	/* The view lets the buttons go with the pointer, and nothing is pressed. */
	page_active_set(page, NULL, 0);
	state->buttons = 0U;
	state->prevent_mouse = 0;
	state->down = NULL;
	state->down_root = NULL;

	/* No release will come: what captures the pointer, or asked to, gives it up, and the drag of a slider ends. */
	if (state->capture != NULL || state->pending != NULL) {
		error = pointer_release_capture(page, state, input, -1);
		if (error != 0)
			return error;
	}

	/* Nothing is left that was not entered, and a capture keeps the pointer where it is. */
	if (state->over == NULL || state->capture != NULL)
		return 0;

	/* The element it was over is left. */
	error = pointer_exit(page, state, input, -1, POINTER_KINDS_BOTH);
	if (error != 0)
		return error;

	/* Succeeded: the leaving is told. */
	return 0;
}

/* The pointer is over nothing any more: out and leave for the element it was over and the ones that held it, in its document and the iframes it is in (innermost first). */
static int
pointer_exit(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int button,
	int kinds)
{
	struct dom_node *old;
	int error;

	/* The element it was over, and the iframes it is in. */
	if (state->over == NULL)
		return 0;
	old = &state->over->node;
	state->over = NULL;
	error = pointer_cross(page, state, old, NULL, input, button, kinds);
	if (error != 0)
		return error;

	/* Succeeded: the leaving is told. */
	return 0;
}

/*
 * A finger does a thing (PAGE_TOUCH_*) at the place of an input: the pointer events of it are fired.  A finger that
 * goes down is given the pointer the page keeps for it (contact is the view's number for it) and *actions says what
 * the touch-action of the elements under it leaves to the browser (CSS_TOUCH_ALLOW_*, as the page reads it when the
 * finger goes down).  A finger the page does not know of is ignored.
 */
int
page_pointer_touch(
	struct page *page,
	int what,
	uint32_t contact,
	const struct page_pointer *pointer,
	unsigned *actions)
{
	struct page_pointer_state *state;
	int error;

	/* What the browser may do with the finger is read before any listener runs. */
	*actions = CSS_TOUCH_ALLOW_ALL | PAGE_TOUCH_DOUBLE_TAP;
	if (what == PAGE_TOUCH_DOWN) {
		*actions = page_touch_action(page, pointer->x, pointer->y);
		error = pointer_touch_down(page, contact, pointer);
		if (error != 0)
			return error;

		/* Two fingers on a PDF viewer are its pinch: the second keeps the page from scrolling under them. */
		state = pointer_touch_find(page, contact);
		if (state != NULL && state->over != NULL && page_pdf_finger(page, &state->over->node, what, contact, pointer))
			*actions &= ~CSS_TOUCH_ALLOW_ALL;
		return 0;
	}

	/* The other things are the finger's that is down. */
	state = pointer_touch_find(page, contact);
	if (state == NULL)
		return 0;
	switch (what) {
	case PAGE_TOUCH_MOVE:
		error = pointer_touch_move(page, state, pointer);

		/* The slider it went down on follows it, wherever the pointer's events went. */
		if (error == 0)
			error = page_range_touch_move(page, state, pointer);
		break;
	case PAGE_TOUCH_UP:
		error = pointer_touch_up(page, state, pointer, 0);
		break;
	case PAGE_TOUCH_CANCEL:
		error = pointer_touch_up(page, state, pointer, 1);
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0)
		return error;

	/* A PDF viewer that follows the finger sees it too (the pointer is gone by now when it was lifted). */
	(void)page_pdf_finger(page, NULL, what, contact, pointer);

	/* Succeeded: the events are dispatched. */
	return 0;
}

/*
 * A tap does what a mouse does that moves to the place, presses and lets go (PAGE_POINTER_PRESS, then
 * PAGE_POINTER_RELEASE): the mouse events only, for the mouse the page keeps.  The finger it is of (contact) is
 * the one whose pointerdown may have been canceled, which keeps mousemove, mousedown and mouseup away; the mouse
 * boundary events and the click still come.  *canceled says whether a listener canceled mousedown or mouseup, and
 * is set for a press that was kept away, so that it moves no focus.
 */
int
page_pointer_compat(
	struct page *page,
	int what,
	uint32_t contact,
	const struct page_pointer *pointer,
	int *canceled)
{
	struct page_pointer_state *state;
	struct dom_node *target;
	struct dom_node *old;
	int prevented;
	int ignored;
	int blank;
	int error;

	/* The mouse is where the tap is; a press goes into a blank document (its context is made), and nothing listens in one at a release. */
	*canceled = 0;
	state = &page->pointers[0];
	state->click = NULL;
	state->click_far = 0;
	state->link = NULL;
	prevented = pointer_touch_prevented(page, contact);
	error = page_input_target_at(page, pointer->x, pointer->y, what == PAGE_POINTER_PRESS, &target, &blank);
	if (error != 0 || target == NULL || blank)
		return error;

	/* The target stays rooted across the tap's boundary, move, down, and up listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* The press: the boundary events with no button down, mousemove, then mousedown with the button. */
	if (what == PAGE_POINTER_PRESS) {
		state->down = target;
		page_active_set(page, target, 0);
		state->buttons = 0U;
		old = NULL;
		if (state->over != NULL)
			old = &state->over->node;
		if (old != target) {
			state->over = (struct dom_element *)target;
			error = pointer_cross(page, state, old, target, pointer, 0, POINTER_KINDS_MOUSE);
			if (error != 0)
				goto done;
		}
		if (prevented) {
			*canceled = 1;
			state->buttons = pointer->buttons;
			error = 0;
			goto done;
		}
		error = pointer_mouse_event(page, state, target, "mousemove", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, pointer, -1, 0U, NULL, 0, &ignored);
		if (error != 0)
			goto done;
		state->buttons = pointer->buttons;
		error = pointer_mouse_event(page, state, target, "mousedown", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, pointer, pointer->button, state->buttons, NULL, 0, canceled);
		goto done;
	}

	/*
	 * The release: the click's element as the press's listeners left the page (the one of a mouse is chosen after its
	 * mouseup), then mouseup; what was tapped stays pressed to :active for a moment, to be seen.
	 */
	page->active_due = page->now + PAGE_TAP_ACTIVE_MS;
	state->buttons = pointer->buttons;
	state->click = pointer_click_target(page, state->down, target, 0);
	state->down = NULL;
	error = 0;
	if (!prevented)
		error = pointer_mouse_event(page, state, target, "mouseup", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, pointer, pointer->button, state->buttons, NULL, 0, canceled);

done:
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the tap's mouse events are told. */
	return 0;
}

/* Finds the pointer of a finger that is down, or NULL. */
static struct page_pointer_state *
pointer_touch_find(
	struct page *page,
	uint32_t contact)
{
	size_t index;

	/* Each pointer a finger has. */
	for (index = 1; index < PAGE_POINTERS_MAX; index++) {
		if (page->pointers[index].used && page->pointers[index].type == BIND_POINTER_TOUCH && page->pointers[index].contact == contact)
			return &page->pointers[index];
	}

	/* No finger of the number is down. */
	return NULL;
}

/* A finger goes down: its pointer is made, it is over the element under it, which captures it, and pointerdown. */
static int
pointer_touch_down(
	struct page *page,
	uint32_t contact,
	const struct page_pointer *input)
{
	struct page_pointer_state *state;
	struct dom_node *target;
	int canceled;
	int primary;
	int blank;
	size_t index;
	int error;

	/* A finger that is down already is not made again. */
	if (pointer_touch_find(page, contact) != NULL)
		return 0;

	/* A free pointer; the first finger down is the primary one. */
	state = NULL;
	primary = 1;
	for (index = 1; index < PAGE_POINTERS_MAX; index++) {
		if (!page->pointers[index].used) {
			if (state == NULL)
				state = &page->pointers[index];
		} else if (page->pointers[index].type == BIND_POINTER_TOUCH) {
			primary = 0;
		}
	}
	if (state == NULL)
		return 0;

	/* The element under the finger (a blank document it is in gets its context). */
	error = page_input_target_at(page, input->x, input->y, 1, &target, &blank);
	if (error != 0 || target == NULL)
		return error;

	/* The target stays rooted across crossing and pointerdown listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* The pointer: a finger is down with the main button's bit, and is over the target. */
	state->used = 1;
	state->id = page->next_pointer_id++;
	state->contact = contact;
	state->type = BIND_POINTER_TOUCH;
	state->primary = primary;
	state->buttons = 1U;
	state->prevent_mouse = 0;
	state->over = (struct dom_element *)target;
	state->capture = NULL;
	state->pending = NULL;
	state->slider = NULL;
	error = pointer_cross(page, state, NULL, target, input, 0, POINTER_KINDS_POINTER);
	if (error != 0)
		goto done;

	/* A slider is the finger's too, unless its listeners change that (page_range_touch_down). */
	state->slider = (struct dom_element *)target;

	/* The element captures the finger from the start (its listeners may give it up), which takes hold with the next event. */
	state->pending = (struct dom_element *)target;
	canceled = 0;
	error = pointer_send(page, state, target, "pointerdown", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, 0, 1U, NULL, &canceled);
	if (error != 0)
		goto done;
	if (canceled)
		state->prevent_mouse = 1;

	/* A popover or a dialog outside the finger notes it. */
	if (!blank) {
		error = pointer_light_dismiss(page, target, input, 0);
		if (error != 0)
			return error;
	}

	/* A slider under it takes the value there, even when pointerdown was canceled. */
	error = page_range_touch_down(page, state, input);

done:
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the finger is down. */
	return 0;
}

/* A finger moves: a pointermove, where the capture has it or the element under it; the boundary events when it is over another. */
static int
pointer_touch_move(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input)
{
	struct dom_node *target;
	struct dom_node *old;
	int canceled;
	int blank;
	int error;

	/* A capture asked for takes hold first, and decides where the events go. */
	state->buttons = 1U;
	error = pointer_process_capture(page, state, input, -1);
	if (error != 0)
		return error;
	error = pointer_target(page, state, input, 0, &target, &blank);
	if (error != 0 || target == NULL)
		return error;

	/* The target stays rooted across crossing and pointermove listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* The element it is over changed. */
	old = NULL;
	if (state->over != NULL)
		old = &state->over->node;
	if (old != target) {
		state->over = (struct dom_element *)target;
		error = pointer_cross(page, state, old, target, input, -1, POINTER_KINDS_POINTER);
		if (error != 0)
			goto done;
	}

	/* The finger's move is measured from the one before, even where no event tells it. */
	pointer_track(state, input);

	/* The move (none in a blank document, where nothing listens). */
	error = 0;
	if (!blank)
		error = pointer_send(page, state, target, "pointermove", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, -1, 1U, NULL, &canceled);

done:
	/* No later event of the finger tells this movement. */
	state->movement_x = 0.0;
	state->movement_y = 0.0;
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the move is told. */
	return 0;
}

/* A finger is lifted, or taken away (cancel): pointerup or pointercancel, the capture given up, the finger leaves what it was over, and its pointer goes. */
static int
pointer_touch_up(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input,
	int cancel)
{
	struct dom_node *target;
	struct dom_node *old;
	int button;
	int canceled;
	int blank;
	int error;

	/* The finger holds nothing now; a capture asked for takes hold first, and decides where the event goes. */
	button = 0;
	if (cancel)
		button = -1;
	state->buttons = 0U;
	error = pointer_process_capture(page, state, input, button);
	if (error != 0)
		return error;
	error = pointer_target(page, state, input, 0, &target, &blank);
	if (error != 0)
		return error;
	if (target == NULL) {
		error = page_range_touch_up(page, state);
		if (error != 0)
			return error;
		pointer_touch_free(state);
		return 0;
	}

	/* The target stays rooted across crossing and lift listeners. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* The element it is over changed (an up with no move before it). */
	old = NULL;
	if (state->over != NULL)
		old = &state->over->node;
	if (old != target && !cancel) {
		state->over = (struct dom_element *)target;
		error = pointer_cross(page, state, old, target, input, button, POINTER_KINDS_POINTER);
		if (error != 0)
			goto done;
	}

	/* The event (none in a blank document, where nothing listens): a cancelation cannot be canceled, and the tap that follows an up asks whether pointerdown was. */
	error = 0;
	if (cancel) {
		if (!blank)
			error = pointer_send(page, state, target, "pointercancel", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, input, button, 0U, NULL, &canceled);
	} else {
		if (!blank)
			error = pointer_send(page, state, target, "pointerup", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, input, button, 0U, NULL, &canceled);
		page->touch_prevents[page->touch_prevent_next % PAGE_TOUCH_PREVENTS].contact = state->contact;
		page->touch_prevents[page->touch_prevent_next % PAGE_TOUCH_PREVENTS].id = state->id;
		page->touch_prevents[page->touch_prevent_next % PAGE_TOUCH_PREVENTS].prevent = state->prevent_mouse;
		page->touch_prevents[page->touch_prevent_next % PAGE_TOUCH_PREVENTS].slid = state->slider != NULL;
		page->touch_prevent_next++;
	}
	if (error != 0)
		goto done;

	/* A finger lifted closes what a press and a release outside close; one taken away (a scroll) does not. */
	if (!cancel && !blank) {
		error = pointer_light_dismiss(page, target, input, 1);
		if (error != 0)
			return error;
	}

	/* The capture is given up, and the finger leaves the element it was over. */
	error = pointer_release_capture(page, state, input, button);
	if (error != 0)
		goto done;
	error = pointer_exit(page, state, input, button, POINTER_KINDS_POINTER);
	if (error != 0)
		goto done;

	/* The slider it went down on fires change when the finger moved its value (a finger taken away too: nothing else will tell the page). */
	error = page_range_touch_up(page, state);
	if (error != 0)
		goto done;

	/* The pointer is free for another finger. */
	pointer_touch_free(state);

done:
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the finger is gone. */
	return 0;
}

/* Frees the pointer of a finger that is gone. */
static void
pointer_touch_free(
	struct page_pointer_state *state)
{
	/* The elements are let go of (they are roots of the page's heap). */
	state->used = 0;
	state->contact = 0;
	state->buttons = 0U;
	state->moved = 0;
	state->prevent_mouse = 0;
	state->over = NULL;
	pointer_keep_chain(state, 0, NULL, 0);
	state->capture = NULL;
	state->pending = NULL;
	state->pressed = NULL;
	state->down = NULL;
	state->down_root = NULL;
	state->click = NULL;
	state->link = NULL;
	state->slider = NULL;
}

/*
 * Writes the pointer a click, an auxclick or a contextmenu says it comes from: the mouse (contact 0), or the finger of
 * the number that was lifted last, whose tap it is.  As the click is no movement of the pointer, it is not primary
 * and has a contact of 1 by 1 and no pressure.
 */
void
page_pointer_click(
	const struct page *page,
	uint32_t contact,
	struct bind_pointer *pointer)
{
	unsigned index;
	unsigned count;
	unsigned slot;

	/* The mouse's. */
	memset(pointer, 0, sizeof(*pointer));
	pointer->id = page->pointers[0].id;
	pointer->type = BIND_POINTER_MOUSE;
	pointer->width = 1.0;
	pointer->height = 1.0;
	if (contact == 0U)
		return;

	/* The finger's, the newest first; one the page did not see lifted stays the mouse's. */
	count = page->touch_prevent_next;
	if (count > PAGE_TOUCH_PREVENTS)
		count = PAGE_TOUCH_PREVENTS;
	for (index = 1; index <= count; index++) {
		slot = (page->touch_prevent_next - index) % PAGE_TOUCH_PREVENTS;
		if (page->touch_prevents[slot].contact == contact) {
			pointer->id = page->touch_prevents[slot].id;
			pointer->type = BIND_POINTER_TOUCH;
			return;
		}
	}
}

/* Tells whether the pointerdown of the finger that was lifted last with this number was canceled. */
static int
pointer_touch_prevented(
	const struct page *page,
	uint32_t contact)
{
	const struct page_touch_prevent *lifted;

	/* A finger the page did not see lifted canceled nothing. */
	lifted = pointer_touch_lifted(page, contact);
	if (lifted == NULL)
		return 0;
	return lifted->prevent;
}

/* Tells whether the finger that was lifted last with this number had a slider, whose tap is the slider's alone: no mouse events, focus or click follow it. */
int
page_pointer_slid(
	const struct page *page,
	uint32_t contact)
{
	const struct page_touch_prevent *lifted;

	/* A finger the page did not see lifted had none. */
	lifted = pointer_touch_lifted(page, contact);
	if (lifted == NULL)
		return 0;
	return lifted->slid;
}

/*
 * Lets go of every finger that is down, as the page is put away for going back: the rest of their input goes to the
 * page shown next, so this one would never see them lifted, and would keep them, and the sliders they have, when it is
 * shown again.  No event is fired: the page runs nothing any longer.
 */
void
page_pointer_put_away(
	struct page *page)
{
	size_t index;

	/* Nothing is pressed any longer. */
	page_active_set(page, NULL, 0);

	/* Clears any active mouse press state so a restored page never retains a stale pressed document. */
	page->pointers[0].buttons = 0U;
	page->pointers[0].prevent_mouse = 0;
	page->pointers[0].pressed = NULL;
	page->pointers[0].down = NULL;
	page->pointers[0].down_root = NULL;
	page->pointers[0].down_drags = 0;
	page->pointers[0].down_tried = 0;
	page->pointers[0].given_up = 0;
	page->pointers[0].click = NULL;
	page->pointers[0].click_far = 0;
	page->pointers[0].link = NULL;

	/* Each pointer but the mouse's, which stays. */
	for (index = 1; index < PAGE_POINTERS_MAX; index++)
		pointer_touch_free(&page->pointers[index]);

	/* A drag of the page's goes too. */
	page_drag_forget(page);
}

/* Gives the mouse's press up for a drag: the page hears pointercancel, then nothing more of the press (page.h). */
int
page_pointer_give_up(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct page_pointer_state *state;
	struct dom_node *target;
	int canceled;
	int blank;
	int fired;
	int error;

	/* Where the pointer is: the element that captured it (a capture asked for takes hold first), or the one under it. */
	state = &page->pointers[0];
	state->given_up = 1;
	error = pointer_process_capture(page, state, pointer, 0);
	if (error != 0)
		return error;
	error = pointer_target(page, state, pointer, 0, &target, &blank);
	if (error != 0)
		return error;

	/* pointercancel, which cannot be canceled (none in a blank document, where nothing listens). */
	fired = 0;
	if (target != NULL && !blank)
		fired = pointer_send(page, state, target, "pointercancel", BIND_EVENT_BUBBLES | BIND_EVENT_COMPOSED, pointer, 0, 0U, NULL, &canceled);

	/* The press goes even when the event failed. */
	error = pointer_cancel(page, state, pointer);
	if (fired != 0)
		return fired;
	if (error != 0)
		return error;

	/* Succeeded: the press is given up. */
	return 0;
}

/* Finds what the page keeps of the finger that was lifted last with a number, or NULL. */
static const struct page_touch_prevent *
pointer_touch_lifted(
	const struct page *page,
	uint32_t contact)
{
	unsigned index;
	unsigned count;
	unsigned slot;

	/* The newest first. */
	count = page->touch_prevent_next;
	if (count > PAGE_TOUCH_PREVENTS)
		count = PAGE_TOUCH_PREVENTS;
	for (index = 1; index <= count; index++) {
		slot = (page->touch_prevent_next - index) % PAGE_TOUCH_PREVENTS;
		if (page->touch_prevents[slot].contact == contact)
			return &page->touch_prevents[slot];
	}

	/* A finger the page did not see lifted. */
	return NULL;
}

/*
 * The press of the mouse is given up with no mouseup: the element it went
 * down on gets no click, and a capture it held is given up (the element is
 * told with lostpointercapture, and a slider's drag ends).
 */
static int
pointer_cancel(
	struct page *page,
	struct page_pointer_state *state,
	const struct page_pointer *input)
{
	int error;

	/* No button is held, nothing is pressed, and no click waits for a release. */
	page_active_set(page, NULL, 0);
	state->buttons = 0U;
	state->prevent_mouse = 0;
	state->pressed = NULL;
	state->down = NULL;
	state->down_root = NULL;
	state->down_drags = 0;
	state->down_tried = 0;
	state->click = NULL;
	state->click_far = 0;
	state->link = NULL;

	/* The capture goes, a script's or a slider thumb's. */
	error = pointer_release_capture(page, state, input, -1);
	if (error != 0)
		return error;

	/* Succeeded: the press is given up. */
	return 0;
}
