/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The user's input as the page's DOM events, and the focus (ws074-p056).
 *
 * A pointer event goes to the element under the point (the root element
 * where there is none); a key event to the focused element, or the body
 * when nothing is focused.  The view (view/view.c) does the default
 * actions of the events the page's scripts leave uncanceled; the page
 * keeps what they need: the focused element, moved in the sequential
 * focus order by Tab (the elements with a tabindex of 1 or more in its
 * order, then the others that can be focused in the document's order) or
 * to the element a press lands on, and the element an Enter activates.
 *
 * The focused element's ring is drawn while it shows the focus (:focus-visible:
 * the keyboard moved it there, or it takes text) and the view has its program's
 * focus: page_paint adds it on top of the display list, so the CPU and the GPU
 * renderers draw it alike.
 *
 * The page also tracks the sequential focus navigation starting point
 * (tab_from): focusing an element or pressing a non-focusable node places it
 * there, and removing that node or an ancestor turns it into a gap in the
 * parent's child list so Tab and Shift+Tab continue from the same tree
 * position after focus is lost.  Crossing either end of the focus order clears
 * the starting point so the next Tab begins from that end.
 */

#include "base/os-time.h"
#include "bind/internal.h"
#include "page/page.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The deepest element nesting walked (the parser caps nesting too). */
#define INPUT_DEPTH		512

/* The deepest iframes the sequential focus order goes into (the hit test's). */
#define INPUT_DEPTH_FRAMES	16

/* The most elements the sequential focus order holds (the rest cannot be reached with Tab). */
#define INPUT_FOCUS_MAX		4096U

/* The focus ring: its color (0xAARRGGBB), its thickness and its gap from the element, in pixels. */
#define INPUT_RING_COLOR	0xFF1A73E8U
#define INPUT_RING_WIDTH	2
#define INPUT_RING_GAP		1

/* The place of a scroller the person moved, shown over it (as the overlay scroll bar of the desktop's toolkit): the thickness and the gap from the edge in pixels, the shortest length, and the color (0xAARRGGBB). */
#define INPUT_SCROLL_SHOWN_THIN	6
#define INPUT_SCROLL_SHOWN_GAP	2
#define INPUT_SCROLL_SHOWN_MIN	28
#define INPUT_SCROLL_SHOWN_COLOR	0x6E303030U

/* How far a key scrolls, in pixels: a line, what a page keeps of what was shown and the least of the size shown it moves by, and an end (further than any document is long). */
#define INPUT_SCROLL_LINE	40.0
#define INPUT_SCROLL_OVERLAP	40.0
#define INPUT_SCROLL_PAGE_LEAST	0.875
#define INPUT_SCROLL_END	10000000.0

/*
 * Turns of the wheel go on with the scroller the first of them moved: until none came for so long (nanoseconds), or the
 * pointer is so far from where it was (CSS pixels).
 */
#define INPUT_WHEEL_GOES_ON_NS	UINT64_C(500000000)
#define INPUT_WHEEL_SLOP	10.0

/* What an element's tabindex says of it: no tabindex (or one that is not a number), or a number. */
#define INPUT_TABINDEX_NONE	0
#define INPUT_TABINDEX_SET	1

/*
 * One element of the sequential focus order: the element and its place in
 * the order (its tabindex when that is 1 or more, else 0), with its place
 * in the document to keep ties in the document's order; for an iframe that
 * stands for the document it shows (which has no order of its own), that
 * document (NULL otherwise).
 */
struct input_stop {
	struct dom_element *element;
	struct dom_document *document;
	long order;
	size_t position;
	unsigned kind;
};

/*
 * The groups of radio buttons a move of Tab has met, each with the button it
 * stops at (NULL: none), so that a group is looked through once, not once for
 * each of its buttons the move passes by.
 */
#define INPUT_RADIO_GROUPS	16U
struct input_radio_group {
	struct dom_element *member;
	const struct dom_element *stop;
};
struct input_radio_groups {
	struct input_radio_group met[INPUT_RADIO_GROUPS];
	size_t count;
};

#define INPUT_STOP_FOCUS	0x1U
#define INPUT_STOP_SCOPE	0x2U
#define INPUT_STOP_MARK		0x4U
#define INPUT_STOP_POPOVER	0x8U
#define INPUT_DEPTH_SCOPES	128
#define INPUT_SCOPE_ROOM	16U

/*
 * The popovers of a document that Tab's order takes from their places: each was shown by an element that is still
 * in the document and outside the popover, its invoker, and the order puts it after that element.  One per invoker.
 * Gathered for one move of the focus; a popover past the room stays in its place.
 */
#define INPUT_POPOVERS		16U
struct input_popovers {
	struct dom_element *shown[INPUT_POPOVERS];
	size_t count;
};

/* The keys that scroll, by the DOM's names (Space is told apart by Shift and by what is focused). */
struct input_scroll_key {
	const char *name;
	int step;
};

static const struct input_scroll_key input_scroll_keys[] = {
	{ "ArrowUp", PAGE_SCROLL_LINE_UP },
	{ "ArrowDown", PAGE_SCROLL_LINE_DOWN },
	{ "ArrowLeft", PAGE_SCROLL_LINE_LEFT },
	{ "ArrowRight", PAGE_SCROLL_LINE_RIGHT },
	{ "PageUp", PAGE_SCROLL_PAGE_UP },
	{ "PageDown", PAGE_SCROLL_PAGE_DOWN },
	{ "Home", PAGE_SCROLL_TOP },
	{ "End", PAGE_SCROLL_BOTTOM }
};

static double input_pad_rest(double *told, double move);
static void input_wheel_begin(struct page *page, const struct page_pointer *pointer);
static int input_wheel_scroll(struct page *page, struct dom_node *target, const struct page_pointer *pointer);
static struct dom_node *input_key_target(struct page *page);
static struct dom_node *input_scroll_start(struct page *page);
static struct dom_element *input_focused(struct page *page);
static int input_node_in_subtree(const struct dom_node *descendant, const struct dom_node *ancestor);
static int input_ring_always(const struct dom_element *element);
static int input_key_chord(const struct bind_key *key);
static struct dom_element *input_focus_held(struct page *page);
static void input_focus_states(struct page *page);
static struct dom_document *input_focus_document(struct page *page);
static int input_focus_window(struct page *page, struct dom_document *document);
static int input_frame_shown(struct page *page, struct dom_element *element);
static int input_shown(struct page *page, const struct dom_node *node);
static int input_set_focus(struct page *page, struct dom_element *element, int visible);
static int input_set_focus_in(struct page *page, struct dom_document *document, struct dom_element *element, int visible);
static int input_set_focus_as(struct page *page, struct dom_document *document, struct dom_element *element, int visible, int quiet, int tabbed);
static int input_move_focus(struct page *page, struct dom_document *document, struct dom_element *element, int visible, int quiet, int tabbed);
static int input_shows_remote(const struct dom_element *element);
static int input_window_focus_event(struct page *page, struct dom_document *document, const char *type);
static int input_focus_dropped(struct page *page);
static int input_paint_ring(struct page *page, struct paint_list *list, const struct layout_tree *tree, const struct dom_document *document);
static int input_focusable(struct page *page, const struct dom_element *element, long *order);
static int input_focus_fragment(struct page *page, void *context, struct dom_element *element);
static int input_focusable_kind(struct page *page, const struct dom_element *element, long *order);
static void input_autofocus_inserted(void *context, struct dom_node *node);
static struct dom_node *input_next_including(const struct dom_node *node, const struct dom_node *root);
static void input_autofocus_add(struct page *page, struct dom_element *element);
static void input_autofocus_take(struct page *page, size_t index);
static void input_autofocus_settle(struct page *page);
static void input_reveal(struct page *page);
static int input_takes_focus(struct page *page, struct dom_element *element, int laid_out);
static struct dom_element *input_delegate(struct page *page, struct dom_element *root, int how, int laid_out);
static int input_delegates_focus(const struct dom_element *element);
static struct dom_element *input_area(struct page *page, struct dom_element *element, int laid_out, int nesting);
static struct dom_element *input_focus_delegate(struct page *page, struct dom_element *host, int laid_out, int nesting);
static int input_svg_link(struct page *page, const struct dom_element *element, struct dom_attribute **attribute);
static int input_details_summary(const struct dom_element *element);
static int input_made_summary(const struct dom_element *element);
static int input_made_summary_only(struct page *page, const struct dom_element *element);
static struct dom_element *input_summary_of(struct dom_node *node);
static int input_activate_summary(struct page *page, struct dom_element *summary);
static const struct dom_node *input_box_node(const struct dom_element *element);
static int input_tabindex(struct page *page, const struct dom_element *element, long *value);
static int input_has_attribute(struct page *page, const struct dom_element *element, const char *name, struct dom_attribute **attribute);
static int input_equal_folded(const struct vm_string *string, const char *ascii);
static int input_picker(const struct dom_element *element);
static int input_has_token(const struct vm_string *string, const char *token);
static int input_shown_document(struct page *page, const struct dom_document *document, const struct dom_element *element);
static int input_canvas_rendered(struct page *page, const struct layout_tree *tree, const struct dom_node *node);
static int input_rendered(struct page *page, const struct layout_tree *tree, const struct dom_node *node);
static struct dom_node *input_next(const struct dom_node *node, const struct dom_node *root);
static int input_link_of(struct page *page, const struct dom_node *node, struct wb_buffer *href, int *found);
static int input_is_button(const struct dom_node *node);
static int input_is_link(struct page *page, const struct dom_element *element);
static int input_link_by_window(struct page *page, const struct dom_node *node, const char *href);
static int input_link_downloads(struct page *page, const struct dom_node *node);
static int input_compare_stops(const struct input_stop *left, const struct input_stop *right);
static int input_order(struct page *page, struct dom_document *document, struct input_stop *stops, size_t *count, int depth);
static struct dom_node *input_scope_after(const struct dom_node *node, const struct dom_node *root);
static int input_scope_order(struct page *page, struct layout_tree *tree, const struct input_popovers *popovers, const struct dom_element *opening, struct dom_node *scope, struct input_stop *stops, size_t *count, int depth, int nesting);
static void input_popovers_collect(struct dom_document *document, struct dom_node *root, unsigned depth, struct input_popovers *popovers, int *found);
static void input_popovers_add(struct dom_document *document, struct dom_element *popover, struct input_popovers *popovers);
static struct dom_element *input_popover_of(const struct input_popovers *popovers, const struct dom_element *invoker);
static int input_popover_away(const struct input_popovers *popovers, const struct dom_node *node);
static struct dom_node *input_gap_next(struct dom_node *parent, struct dom_node *previous);
static void input_space_disarm(struct page *page);
static int input_activate_control(struct page *page, struct dom_element *element, int space, struct wb_buffer *href, int *found);
static int input_press_control(struct page *page, struct dom_element *element, int *canceled, int *changed);
static int input_radio_stops(struct input_radio_groups *groups, const struct input_stop *stops, size_t count, const struct dom_element *current, struct dom_element *element);
static const struct dom_element *input_radio_group_stop(const struct input_stop *stops, size_t count, const struct dom_element *current, struct dom_element *element);
static struct dom_element *input_radio_next(struct page *page, struct dom_element *element, int backward);
static int input_activate_link(struct page *page, struct dom_element *element, struct wb_buffer *href, int *found);
static int input_click_carry(struct page *page, const struct page_pointer *pointer, struct wb_buffer *href, int *follow);
static int input_click_user(const struct page *page);
static int input_click_activate(struct page *page, struct dom_element *element, struct wb_buffer *href, int *found, int *activated);
static int input_element_at(struct page *page, int x, int y, int deep, int make, struct dom_node **target, int *blank);
static int input_mouse_event_at(struct page *page, struct dom_node *target, const char *type, const struct page_pointer *pointer, int activate, int *canceled);
static int input_double_click(struct page *page, struct dom_node *target, const struct page_pointer *pointer);
static void input_mouse_place(struct page *page, struct dom_node *target, const struct page_pointer *pointer, struct bind_mouse *mouse);
static int input_in_document(const struct dom_node *node);
static struct dom_node *input_anchor_of(struct dom_node *node);
static int input_link_edited(struct dom_node *node);

/*
 * Fires a mouse event of a type (click, auxclick, contextmenu) at the
 * element under a point of the page; *canceled says whether a listener
 * canceled its default action.
 */
int
page_mouse_event(
	struct page *page,
	const char *type,
	const struct page_pointer *pointer,
	int *canceled)
{
	struct dom_node *target;

	/* The element under the point, or the document's root element. */
	*canceled = 0;
	target = page_input_element_at(page, pointer->x, pointer->y, 1);
	if (target == NULL)
		return 0;
	return input_mouse_event_at(page, target, type, pointer, 0, canceled);
}

/*
 * Fires the click of the main button's release: the mouse's goes to the element its release chose (page_pointer_mouse;
 * none when the element its press landed on left the document), a tap's to the element under it (page_mouse_event).
 * *canceled says a listener canceled it, or that there was nothing to click.  The click of a double click is followed by
 * dblclick at the same element: here when the click was canceled, else after what the click does (page_click_activate).
 */
int
page_mouse_click(
	struct page *page,
	const struct page_pointer *pointer,
	int *canceled)
{
	struct dom_node *target;

	/* A tap's, at the element under it. */
	page->pointers[0].activated = 0;
	if (pointer->contact != 0U) {
		*canceled = 0;
		target = page_input_element_at(page, pointer->x, pointer->y, 1);
		if (target == NULL)
			return 0;
		return input_mouse_event_at(page, target, "click", pointer, 1, canceled);
	}

	/* The mouse's, while the element is in its document and the page shows that document; the link around it is found now, as the listeners may move the element out of it. */
	*canceled = 1;
	page->pointers[0].link = NULL;
	target = page->pointers[0].click;
	if (target == NULL || !input_in_document(target) || !input_shown_document(page, target->document, NULL))
		return 0;
	page->pointers[0].link = input_anchor_of(target);
	*canceled = 0;
	return input_mouse_event_at(page, target, "click", pointer, 1, canceled);
}

/* The place of a pointer's mouse event at an element (in its document's frame), with the button and the modifiers. */
static void
input_mouse_place(
	struct page *page,
	struct dom_node *target,
	const struct page_pointer *pointer,
	struct bind_mouse *mouse)
{
	memset(mouse, 0, sizeof(*mouse));
	mouse->client_x = (double)pointer->client_x;
	mouse->client_y = (double)pointer->client_y;
	mouse->page_x = (double)pointer->x;
	mouse->page_y = (double)pointer->y;
	mouse->button = pointer->button;
	mouse->buttons = pointer->buttons;
	mouse->modifiers = pointer->modifiers;
	page_input_frame_point(page, target, pointer->x, pointer->y, mouse);
}

/* Fires a mouse event of a type (click, auxclick, contextmenu) at an element, as page_mouse_event says. */
static int
input_mouse_event_at(
	struct page *page,
	struct dom_node *target,
	const char *type,
	const struct page_pointer *pointer,
	int activate,
	int *canceled)
{
	struct bind_click_state state;
	struct bind_window *window;
	struct dom_element *control;
	struct bind_pointer from;
	struct bind_mouse mouse;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	int disabled;
	int error;
	int ended;

	/* A click at a disabled form control is not dispatched (nor its dblclick), and it activates nothing. */
	disabled = strcmp(type, "click") == 0 && page_input_disabled_around(target);
	if (disabled && page_input_disabled_at(target)) {
		*canceled = 1;
		return 0;
	}

	/* The event, with the pointer's place, the button and the modifiers. */
	input_mouse_place(page, target, pointer, &mouse);

	/* A click carries the count of the clicks in a row; contextmenu carries none. */
	if (strcmp(type, "contextmenu") != 0)
		mouse.detail = pointer->clicks;

	/* The element stays while the listeners of the click run, for the dblclick after it. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;
	memset(&state, 0, sizeof(state));
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&state.element);
	if (error == 0) {
		error = vm_heap_add_root(page->heap, (struct vm_cell **)&state.previous);
		if (error != 0)
			vm_heap_remove_root(page->heap, (struct vm_cell **)&state.element);
	}
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
		return error;
	}

	/* The user's click of a checkbox or a radio button changes it before the listeners, and back when one cancels the click; otherwise it fires input and change, which is all it does. */
	if (activate && !disabled && strcmp(type, "click") == 0) {
		control = bind_click_activator(target);
		if (control != NULL)
			error = bind_click_pre_activate(&state, control);
		if (state.element != NULL)
			page->focus_generation++;
	}
	page_pointer_click(page, pointer->contact, &from);
	if (error == 0) {
		window = page_input_window(page, target);

		/* The realm the event runs in lives through its listeners, as no other C code holds it. */
		mark = vm_pin_enter(page->heap);
		vm_pin_local(page->heap, &kept_realm);
		if (window != NULL && window->realm->managed)
			vm_keep(&kept_realm, window->realm);

		/* The event is a task of the page: the cells its scripts leave go while they run. */
		cover = vm_cover_task_begin(page->heap);
		error = bind_fire_pointer_event_covered(cover, window, target, type, BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &mouse, &from, NULL, canceled);
		vm_cover_task_end(page->heap, cover);
		vm_pin_leave(page->heap, mark);
	}

	/* What is in a disabled form control hears the click, but the click activates nothing. */
	if (disabled)
		*canceled = 1;
	if (state.element != NULL) {
		ended = bind_click_post_activate(page_input_window(page, &state.element->node), &state, error != 0 || *canceled);
		if (error == 0)
			error = ended;
		if (error == 0 && !*canceled)
			page->pointers[0].activated = 1;
		page->focus_generation++;
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&state.previous);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&state.element);

	/* A canceled click does nothing more, so its dblclick comes now. */
	if (error == 0 && *canceled && strcmp(type, "click") == 0)
		error = input_double_click(page, target, pointer);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/* Fires dblclick at an element after the second click in a row (the third is no double click); its cancel changes nothing. */
static int
input_double_click(
	struct page *page,
	struct dom_node *target,
	const struct page_pointer *pointer)
{
	struct bind_window *window;
	struct bind_mouse mouse;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	int ignored;
	int error;

	/* Only the second click, at an element of a document the page still shows. */
	if (pointer->clicks != 2 || !input_shown_document(page, target->document, NULL))
		return 0;
	input_mouse_place(page, target, pointer, &mouse);
	mouse.detail = pointer->clicks;
	window = page_input_window(page, target);

	/* The realm the event runs in lives through its listeners, as no other C code holds it. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &kept_realm);
	if (window != NULL && window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event is a task of the page: the cells its scripts leave go while they run. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_fire_mouse_event_covered(cover, window, target, "dblclick", &mouse, &ignored);
	vm_cover_task_end(page->heap, cover);
	vm_pin_leave(page->heap, mark);
	return error;
}

/* Fires a wheel event at an element, with the pointer's place, the modifiers and the distances (cancelable as page_wheel_event says). */
static int
input_fire_wheel(
	struct page *page,
	struct dom_node *target,
	const struct page_pointer *pointer,
	int cancelable,
	int *canceled)
{
	struct bind_window *window;
	struct bind_mouse mouse;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	int error;

	/* The event, with the pointer's place, the modifiers and the distances. */
	memset(&mouse, 0, sizeof(mouse));
	mouse.client_x = (double)pointer->client_x;
	mouse.client_y = (double)pointer->client_y;
	mouse.page_x = (double)pointer->x;
	mouse.page_y = (double)pointer->y;
	mouse.buttons = pointer->buttons;
	mouse.modifiers = pointer->modifiers;
	mouse.delta_x = pointer->delta_x;
	mouse.delta_y = pointer->delta_y;
	page_input_frame_point(page, target, pointer->x, pointer->y, &mouse);
	window = page_input_window(page, target);

	/* The realm the event runs in lives through its listeners, as no other C code holds it. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &kept_realm);
	if (window != NULL && window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event is a task of the page: the cells its scripts leave go while they run. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_fire_wheel_event_covered(cover, window, target, &mouse, cancelable, canceled);
	vm_cover_task_end(page->heap, cover);
	vm_pin_leave(page->heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Fires a wheel event at the element under a point of the page; *canceled
 * says whether a listener canceled the scroll (an event that is not
 * cancelable is only told of the wheel, as the page has scrolled already).
 */
int
page_wheel_event(
	struct page *page,
	const struct page_pointer *pointer,
	int cancelable,
	int *canceled)
{
	struct dom_node *target;
	int error;

	/* The element under the point, or the document's root element. */
	*canceled = 0;
	target = page_input_element_at(page, pointer->x, pointer->y, 1);
	if (target == NULL)
		return 0;
	error = input_fire_wheel(page, target, pointer, cancelable, canceled);
	if (error != 0)
		return error;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * A touch pad's scroll gesture begins at a place of the page with its first
 * move: the page hears of it as a turn of the wheel it may stop
 * (page->pad_turns is 1 then), unless a frame there was told.
 */
int
page_pad_begin(
	struct page *page,
	uint32_t gesture,
	const struct page_pointer *pointer,
	int tells)
{
	int canceled;
	int error;

	/* The gesture, its place, and its first move as told already. */
	page->pad_gesture = gesture;
	page->pad_x = pointer->x;
	page->pad_y = pointer->y;
	page->pad_client_x = pointer->client_x;
	page->pad_client_y = pointer->client_y;
	page->pad_told_x = pointer->delta_x;
	page->pad_told_y = pointer->delta_y;
	page->pad_turns = 0;
	page->pad_still = 0;

	/* Its moves may be turns of the wheel, which go on with none from before it. */
	page->wheel_latch = NULL;
	if (!tells)
		return 0;

	/* The page's wheel event, which may stop the gesture's scroll. */
	error = page_wheel_event(page, pointer, 1, &canceled);
	if (error != 0)
		return error;
	if (canceled)
		page->pad_turns = 1;

	/* Succeeded: the page was told. */
	return 0;
}

/*
 * Makes a move of the touch pad's scroll gesture a turn of the wheel at the
 * gesture's place, less what the page has heard of already.  Returns 1, or 0
 * when nothing is left of the move.
 */
int
page_pad_move(
	struct page *page,
	double delta_x,
	double delta_y,
	struct page_pointer *turn)
{
	/* The place where the gesture began. */
	memset(turn, 0, sizeof(*turn));
	turn->x = page->pad_x;
	turn->y = page->pad_y;
	turn->client_x = page->pad_client_x;
	turn->client_y = page->pad_client_y;

	/* What the page has not heard of. */
	turn->delta_x = input_pad_rest(&page->pad_told_x, delta_x);
	turn->delta_y = input_pad_rest(&page->pad_told_y, delta_y);
	if (turn->delta_x == 0.0 && turn->delta_y == 0.0)
		return 0;

	/* Succeeded: a turn for the page. */
	return 1;
}

/* Takes what the page was told of along an axis (told, which keeps the rest of it) off a move, and gives what is left; a move the other way ends it. */
static double
input_pad_rest(
	double *told,
	double move)
{
	double left;

	/* Nothing was told, or nothing moves. */
	if (*told == 0.0 || move == 0.0)
		return move;

	/* The other way. */
	if ((*told > 0.0) != (move > 0.0)) {
		*told = 0.0;
		return move;
	}

	/* The whole move was told. */
	if (fabs(move) <= fabs(*told)) {
		*told -= move;
		return 0.0;
	}

	/* A part of it. */
	left = move - *told;
	*told = 0.0;
	return left;
}

/*
 * Turns the wheel at a point of the page: the wheel event goes to the element under it, and unless a listener cancels
 * it the innermost scroller around that element that can move takes the distance, or the one that took the turns before
 * it while they go on, at its end too (*scrolled says one did; otherwise the view scrolls the page).  The element is
 * looked for once; one the listeners took out of the document is looked for again, on the page as it is now.  With
 * zooms, Control with the wheel (neither Alt nor Meta) that neither a listener nor a PDF viewer took scrolls nothing and
 * sets *zoomed, for the view's page to be made larger or smaller.
 */
int
page_wheel_turn(
	struct page *page,
	const struct page_pointer *pointer,
	int zooms,
	int *canceled,
	int *scrolled,
	int *zoomed)
{
	struct dom_node *target;
	int blank;
	int error;

	/* Whether the turns before this one go on with it. */
	input_wheel_begin(page, pointer);

	/* The element under the point, held while the listeners run. */
	*canceled = 0;
	*scrolled = 0;
	*zoomed = 0;
	error = input_element_at(page, pointer->x, pointer->y, 1, 0, &target, &blank);
	if (error != 0)
		return error;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Nothing listens in a blank document. */
	if (target != NULL && !blank)
		error = input_fire_wheel(page, target, pointer, 1, canceled);
	/* Control with the wheel over a PDF viewer zooms it; nothing scrolls then. */
	if (error == 0 && !*canceled && (pointer->modifiers & BIND_MOD_CTRL) != 0U && page_pdf_wheel(page, target, pointer))
		*scrolled = 1;

	/* Over anything else, Control with the wheel is the view's zoom, when it has one. */
	if (error == 0 && !*canceled && !*scrolled && zooms &&
	    (pointer->modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) == BIND_MOD_CTRL)
		*zoomed = 1;
	if (error == 0 && !*canceled && !*scrolled && !*zoomed) {
		/* The scrollers are those of the page as the listeners left it. */
		(void)page_layout_current(page);
		*scrolled = input_wheel_scroll(page, target, pointer);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);

	/* The turns that go on with this one are those that come soon after its work is done. */
	page->wheel_latch_ns = wb_os_monotonic_ns();
	if (error != 0)
		return error;

	/* Succeeded: the wheel is carried out. */
	return 0;
}

/* Lets go of the scroller the turns of the wheel before this one moved, unless this one goes on with them. */
static void
input_wheel_begin(
	struct page *page,
	const struct page_pointer *pointer)
{
	double slop;
	double moved_x;
	double moved_y;
	uint64_t now;

	/* Too long after the last of them. */
	now = wb_os_monotonic_ns();
	if (now - page->wheel_latch_ns >= INPUT_WHEEL_GOES_ON_NS)
		page->wheel_latch = NULL;

	/* Too far from the first. */
	slop = INPUT_WHEEL_SLOP * page->device_scale;
	moved_x = fabs((double)(pointer->client_x - page->wheel_latch_x));
	moved_y = fabs((double)(pointer->client_y - page->wheel_latch_y));
	if (moved_x > slop || moved_y > slop)
		page->wheel_latch = NULL;

	/* While nothing has moved, this turn is the first. */
	if (page->wheel_latch == NULL) {
		page->wheel_latch_x = pointer->client_x;
		page->wheel_latch_y = pointer->client_y;
	}
}

/*
 * Scrolls for a turn of the wheel: the scroller the turns before it moved, also one at its end or no longer shown (nothing
 * moves then), or the innermost one around an element that can move, which the turns after it stay with.  Returns 1 when the
 * turn is the scroller's, or one keeps the scroll to itself, 0 when the page's own scroll is to move.
 */
static int
input_wheel_scroll(
	struct page *page,
	struct dom_node *target,
	const struct page_pointer *pointer)
{
	struct page_scroll_state state;
	struct dom_node *scroller;
	struct dom_node *node;
	int offset_x;
	int offset_y;
	int connected;
	int area;
	int moved;

	/* The turns before it moved the page itself. */
	if (page->wheel_latch == &page->document->node)
		return 0;

	/* They moved a scroller. */
	if (page->wheel_latch != NULL) {
		(void)page_scroll_move(page, page->wheel_latch, pointer->delta_x, pointer->delta_y, NULL);
		return 1;
	}

	/* The element; one that left the document, or the area of an image map (its map may be outside the img's ancestors), says nothing of the place. */
	node = target;
	if (target != NULL) {
		connected = dom_is_connected(target);
		area = dom_element_is(target, DOM_NS_HTML, DOM_TAG_AREA);
		if (target->document == NULL || !connected || area)
			node = NULL;
	}

	/* What is under the point now is looked for instead. */
	if (node == NULL)
		node = page_hit_node(page, pointer->x, pointer->y, &offset_x, &offset_y);
	if (node == NULL)
		return 0;

	/* The innermost that can move, which the turns after this one go on with. */
	scroller = page_scroll_find(page, node, pointer->delta_x, pointer->delta_y, &state);
	if (scroller == NULL)
		return state.kept;
	moved = page_scroll_move(page, scroller, pointer->delta_x, pointer->delta_y, NULL);
	if (moved)
		page->wheel_latch = scroller;

	/* Reports whether it moved. */
	return moved;
}

/*
 * Fires a key event of a type (keydown, keyup, keypress) at the focused
 * element, or the body; *canceled says whether a listener canceled its
 * default action.  Enter at a focused link gets no keypress: the key
 * only follows the link (an element inside a link gets one).
 */
int
page_key_event(
	struct page *page,
	const char *type,
	const struct bind_key *key,
	int *canceled)
{
	struct dom_node *target;
	struct dom_element *focused;
	struct dom_element *editing;
	struct bind_window *window;
	struct bind_key told;
	struct vm_cover cover;
	vm_value kept_realm;
	size_t mark;
	int chord;
	int differs;
	int error;

	/* The default action of a key pressed can tell a key held down from a new press. */
	*canceled = 0;
	differs = strcmp(type, "keydown");
	if (differs == 0)
		page->key_repeated = key->repeat;

	/*
	 * A key pressed takes the focus back from the mouse, and the focused element shows it, before the listeners hear of
	 * the key; a shortcut of Control, Alt or Meta does neither.
	 */
	chord = input_key_chord(key);
	if (differs == 0 && !chord) {
		page->focus_from_mouse = 0;
		focused = input_focused(page);
		if (focused != NULL && !page->focus_visible && !page->focus_ring_off) {
			page->focus_visible = 1;
			page->focus_generation++;
			input_focus_states(page);
		}
	}

	/* The focused element, or the body, or the root element. */
	target = input_key_target(page);
	if (target == NULL)
		return 0;

	/* No keypress for Enter at a link (the target itself, not an element in one, and no summary nearer than the link). */
	if (strcmp(type, "keypress") == 0 && strcmp(key->key, "Enter") == 0 &&
	    target->type == DOM_ELEMENT && input_is_link(page, (const struct dom_element *)target) &&
	    input_summary_of(target) == NULL)
		return 0;

	/* Whether the key comes while an input method composes in the focused control or an editing host. */
	told = *key;
	focused = input_focused(page);
	if (focused != NULL && focused->control != NULL)
		told.composing = focused->control->composing;
	if (page->editing.composing) {
		/* Only while the host composed in is still the one that takes the text. */
		editing = page_editing_host(page);
		if (editing == page->editing.host)
			told.composing = 1;
	}

	/* The event, in the window of the target's document. */
	window = page_input_window(page, target);

	/* The realm the event runs in lives through its listeners, as no other C code holds it. */
	mark = vm_pin_enter(page->heap);
	vm_pin_local(page->heap, &kept_realm);
	if (window != NULL && window->realm->managed)
		vm_keep(&kept_realm, window->realm);

	/* The event is a task of the page: the cells its scripts leave go while they run. */
	cover = vm_cover_task_begin(page->heap);
	error = bind_fire_key_event_covered(cover, window, target, type, &told, canceled);
	vm_cover_task_end(page->heap, cover);
	vm_pin_leave(page->heap, mark);
	if (error != 0)
		return error;

	/* Succeeded: the event is dispatched. */
	return 0;
}

/*
 * Moves the focus to a node a press at a point of the page landed on (the default action of a mousedown): the nearest
 * element around it that can be focused, with a ring only where it takes text or is a select, or nothing when there is none.
 */
static int
input_focus_node(
	struct page *page,
	struct dom_node *node,
	const struct page_pointer *pointer)
{
	struct dom_document *document;
	struct dom_document *shown;
	struct dom_element *area;
	struct dom_element *focused;
	struct dom_element *host;
	struct bind_window *window;
	struct bind_origin pressed;
	struct dom_node *pressed_node;
	struct dom_node *start;
	struct dom_node *end;
	uint32_t start_offset;
	uint32_t end_offset;
	long order;
	int backward;
	int connected;
	int delegated;
	int depth;
	int focusable;
	int editing;
	int extending;
	int fixed;
	int visible;
	int selected;
	int error;

	/* Saves the originally hit node for the Tab starting point when nothing takes focus. */
	pressed_node = node;

	/* The node's document (the iframe's when it is in one, the page's own when there is no node). */
	document = page->document;
	if (node != NULL)
		document = node->document;

	/* The keys scroll from here while nothing has the focus. */
	page->scroll_from = node;

	/* Whether the press is on something that is not edited (its element decides). */
	fixed = 0;
	if (node != NULL && node->type == DOM_ELEMENT)
		fixed = !dom_element_edited((const struct dom_element *)node);
	else if (node != NULL && node->parent != NULL && node->parent->type == DOM_ELEMENT)
		fixed = !dom_element_edited((const struct dom_element *)node->parent);

	/* Then its ancestors in that document. */
	delegated = 0;
	for (depth = 0; node != NULL && depth < INPUT_DEPTH; depth++) {
		/* The first element that can be focused takes the focus. */
		if (node->type == DOM_ELEMENT) {
			focusable = input_focusable(page, (struct dom_element *)node, &order);
			if (focusable && input_made_summary_only(page, (struct dom_element *)node))
				focusable = page_hit_made_summary(page, pointer->x, pointer->y) == node;
			if (focusable)
				break;

			/* A shadow host that delegates the focus gives it to its shadow tree, or nothing has it. */
			if (input_delegates_focus((struct dom_element *)node)) {
				area = input_area(page, (struct dom_element *)node, page_layout_current(page), 0);
				node = area != NULL ? &area->node : NULL;
				delegated = 1;
				break;
			}
		}

		/* Otherwise its parent in the flat tree. */
		node = dom_flat_parent(node);
	}

	/* An element was found, or nothing in the document takes the focus (the document itself has it). */
	if (depth == INPUT_DEPTH)
		node = NULL;

	/* An iframe that shows a document of the page's agent gives the focus to its document. */
	shown = NULL;
	if (node != NULL && node->type == DOM_ELEMENT && page_frame_holds((const struct dom_element *)node))
		shown = page_frame_document(page, (const struct dom_element *)node);
	if (shown != NULL) {
		document = shown;
		node = NULL;
	}

	/*
	 * A press that moves the focus decides what a later script focus() shows: a press that gives an element the focus is
	 * the mouse's doing, and one that leaves nothing focused goes by how the last element got the focus.
	 */
	focused = input_focused(page);
	if (node != (focused != NULL ? &focused->node : NULL)) {
		if (node != NULL)
			page->focus_by_mouse = 1;
		page->focus_from_mouse = page->focus_by_mouse;
	}

	/* The focus moves, and its listeners may move it on: the origin of the document the person pressed is noted before. */
	pressed = *page_document_origin(page, document);
	visible = 0;
	if (node != NULL)
		visible = input_ring_always((const struct dom_element *)node);

	/* A mouse press with shift on an editing host extends the selection: the host's focus must not put the caret first. */
	extending = 0;
	if (node != NULL && pointer->contact == 0U && (pointer->modifiers & BIND_MOD_SHIFT) != 0U) {
		host = page_editing_host_of_node(node);
		extending = host != NULL && &host->node == node;
	}

	page->press_extending = extending ? node : NULL;
	error = input_set_focus_in(page, document, (struct dom_element *)node, visible);
	page->press_extending = NULL;
	if (error != 0)
		return error;
	page->press_fixed = fixed;

	/* Records the pressed node as the Tab starting point when no focusable element took focus. */
	if (node == NULL && shown == NULL && page->focused == NULL) {
		connected = 0;
		if (pressed_node != NULL)
			connected = dom_is_connected(pressed_node);

		/* Keeps the hit node only if listeners left it connected. */
		if (connected)
			page->tab_from = pressed_node;
		else
			page->tab_from = NULL;

		/* Places the starting point directly at that node rather than in a gap. */
		page->tab_from_prev = NULL;
		page->tab_from_gap = 0;
	}

	/* Whether the focus is where the person pressed, as far as origins tell apart. */
	document = input_focus_document(page);
	page->focus_landed = bind_origin_same(&pressed, page_document_origin(page, document));

	/* What takes text shows its caret anew. */
	editing = page_is_editing(page);
	if (editing)
		page->focus_generation++;

	/* The selection begins where the press landed, after the focus moved. */
	error = page_selecting_press(page, pointer, (const struct dom_element *)node);
	if (error != 0)
		return error;

	/*
	 * A control that takes text takes the press where the focus stayed on what was pressed (the listeners may have
	 * moved it on, so the node is only compared with).
	 */
	focused = input_focused(page);
	if (!delegated && node != NULL && focused != NULL && &focused->node == node) {
		error = page_text_press(page, focused, pointer);
		if (error != 0)
			return error;
	}

	/* A press with shift that found no selection to extend leaves the caret at the start of the host it focused. */
	if (extending && focused != NULL && &focused->node == node) {
		window = page_input_window(page, &focused->node);
		selected = bind_selection_points(window, &start, &start_offset, &end, &end_offset, &backward);
		if (!selected) {
			error = bind_selection_place(window, &focused->node, 0);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the focus is where the press landed. */
	return 0;
}

/*
 * Moves the focus to what a press at a point of the page lands on (the default action of a mousedown): the nearest
 * element around it that can be focused, with a ring only where it takes text or is a select, or nothing when there is none.
 */
int
page_focus_at(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_node *node;
	int offset_x;
	int offset_y;

	/* The node under the point, in the document of the iframe it is in. */
	page->focus_landed = 0;
	node = page_hit_node(page, pointer->x, pointer->y, &offset_x, &offset_y);
	return input_focus_node(page, node, pointer);
}

/*
 * Moves the focus to what the mouse's press landed on, as its pointer events found it; when the listeners took that
 * node out of the document (or hid the document that showed it), the focus clears instead of moving to another element
 * that shifted under the point.  A press the page did not keep is looked for at the point (page_focus_at).
 */
int
page_focus_pressed(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_node *node;

	/* The node the press landed on, taken only once. */
	page->focus_landed = 0;
	node = page->pointers[0].pressed;
	page->pointers[0].pressed = NULL;
	if (node == NULL)
		return page_focus_at(page, pointer);
	if (node->document == NULL || !dom_is_connected(node) || !input_shown_document(page, node->document, NULL))
		return input_focus_node(page, NULL, pointer);
	return input_focus_node(page, node, pointer);
}

/*
 * Moves the focus to the next element of the sequential focus order, or
 * the previous one (Tab and Shift+Tab), with its ring.  The order goes
 * into the documents the page's iframes of its agent show, in the iframe's
 * place: their own order, or the document itself when it has none.  An
 * iframe that shows a frame of another agent is one stop: the focus goes into
 * that frame (focus_enter).  Past either end nothing is focused (*left is
 * set, for a frame that hands the focus back to its parent), and the next move
 * starts again from that end.  The radio buttons of a group are one stop: the
 * others are passed by (input_radio_stops).  From a focused element with a
 * negative tabindex the move goes on from where it stands, in the tree's
 * order; forward with no stop after it, it goes round to the first one.
 */
int
page_focus_move(
	struct page *page,
	int backward,
	int *left)
{
	struct input_radio_groups groups;
	struct input_stop *stops;
	struct dom_document *focus_document;
	struct dom_element *current;
	const struct dom_element *skip;
	struct dom_node *mark_node;
	struct input_stop *chosen;
	size_t count;
	size_t index;
	size_t kept;
	size_t place;
	size_t mark_place;
	size_t next;
	long order;
	int connected;
	int from_outside;
	int has_mark;
	int mark_before;
	int mark_end;
	int mark_tree;
	int mark_wrap;
	int moved;
	int remote;
	int set;
	int stops_here;
	int use_mark;
	int wrap;
	int error;

	/* Tab goes through the fields of a date input before it leaves it. */
	*left = 0;
	error = page_datetime_tab(page, backward, &moved);
	if (error != 0 || moved)
		return error;

	/* The room for the order's elements. */
	stops = calloc(INPUT_FOCUS_MAX, sizeof(*stops));
	if (stops == NULL)
		return ENOMEM;

	/* Inspects the current focus and resolves any sequential starting point when nothing is focused. */
	current = input_focused(page);
	focus_document = input_focus_document(page);
	use_mark = 0;
	mark_end = 0;
	mark_wrap = 0;
	mark_node = NULL;
	mark_before = 0;
	mark_tree = 0;
	if (current == NULL &&
	    page->tab_from != NULL &&
	    page->tab_from->document == focus_document) {
		connected = dom_is_connected(page->tab_from);

		/* Resolves a connected anchor either to the node itself or to the node after its gap. */
		if (connected) {
			if (page->tab_from_gap == 0) {
				mark_node = page->tab_from;
				mark_before = 0;
				mark_wrap = 1;
				use_mark = 1;

				/* Negative tabindex disables sorting so Tab continues in tree order. */
				if (mark_node->type == DOM_ELEMENT) {
					set = input_tabindex(page, (const struct dom_element *)mark_node, &order);
					if (set == INPUT_TABINDEX_SET && order < 0)
						mark_tree = 1;
				}
			} else {
				mark_node = input_gap_next(page->tab_from, page->tab_from_prev);
				mark_before = 1;
				use_mark = 1;

				/* A gap with no following node stands at the end of the document. */
				if (mark_node == NULL)
					mark_end = 1;
			}
		}
	}

	/* The order, with the iframes' documents in their places and any starting-point mark inserted. */
	count = 0;
	if (use_mark && !mark_end) {
		page->tab_mark = mark_node;
		page->tab_mark_before = mark_before;
		page->tab_mark_tree = mark_tree;
	}

	/* Gathers the sequential focus order and clears the temporary mark state. */
	error = input_order(page, page->document, stops, &count, 0);
	page->tab_mark = NULL;
	page->tab_mark_before = 0;
	page->tab_mark_tree = 0;
	if (error != 0) {
		free(stops);
		return error;
	}

	/* Extracts any starting-point mark from stops before inspecting element pointers. */
	has_mark = 0;
	mark_place = count;
	if (use_mark && !mark_end) {
		/* Compacts stops while recording the index of the first mark encountered. */
		kept = 0;
		for (index = 0; index < count; index++) {
			if ((stops[index].kind & INPUT_STOP_MARK) != 0) {
				if (!has_mark) {
					mark_place = kept;
					has_mark = 1;
				}
				continue;
			}

			/* Preserves every non-mark stop in its original relative order. */
			if (kept != index)
				stops[kept] = stops[index];

			/* Advances the compacted output length. */
			kept++;
		}

		/* Shrinks count to the remaining real stops. */
		count = kept;
	} else if (use_mark && mark_end) {
		/* A gap past the end of the focused document stands after its stops. */
		has_mark = 1;
		mark_place = count;
		if (focus_document != page->document) {
			/* Finds the position just after the last stop belonging to the focused frame. */
			for (index = count; index > 0; index--) {
				if (stops[index - 1U].document == focus_document ||
				    (stops[index - 1U].document == NULL &&
				     stops[index - 1U].element->node.document == focus_document)) {
					mark_place = index;
					break;
				}
			}
		}
	}

	/*
	 * Where the focus is in the order: its element; for a document that
	 * has the focus without one, its own stop, or else the place of its
	 * first stop (count when it is in none).
	 */
	place = count;
	for (index = 0; index < count; index++) {
		if (current != NULL && stops[index].document == NULL && stops[index].element == current)
			break;
		if (current == NULL && stops[index].document == focus_document)
			break;
		if (current == NULL && focus_document != page->document && stops[index].element->node.document == focus_document && place == count)
			place = index;
	}

	/*
	 * A focused element with a negative tabindex is no stop, nor is one under a
	 * host or a slot with one: the order again, with it in its place in the tree.
	 */
	from_outside = current != NULL && index == count && input_focusable(page, current, &order);
	if (from_outside) {
		page->tab_start = current;
		count = 0;
		error = input_order(page, page->document, stops, &count, 0);
		page->tab_start = NULL;
		if (error != 0) {
			free(stops);
			return error;
		}
		for (index = 0; index < count; index++) {
			if (stops[index].document == NULL && stops[index].element == current)
				break;
		}
		place = count;
	}

	/* A starting point at an element itself skips that element when moving forward or backward. */
	skip = current;
	if (skip == NULL &&
	    has_mark &&
	    !mark_before &&
	    mark_node != NULL &&
	    mark_node->type == DOM_ELEMENT)
		skip = (const struct dom_element *)mark_node;

	/*
	 * The next stop: from a starting-point mark, the stop at or before it; from
	 * nothing, the first (or the last going back); past an end, nothing.  Past
	 * the start the index wraps to SIZE_MAX, which is past the end too.
	 */
	if (has_mark) {
		if (!backward)
			next = mark_place;
		else
			next = mark_place - 1U;
	} else if (index == count && place != count) {
		/* A document without its own stop: forward its first, back the one before it. */
		if (!backward)
			next = place;
		else
			next = place - 1U;
	} else if (index == count) {
		if (backward)
			next = count - 1U;
		else
			next = 0;
	} else if (!backward) {
		next = index + 1U;
	} else {
		next = index - 1U;
	}

	/* Radio buttons of a group that are not its stop are passed by; from a negative tabindex or an in-tree starting point, forward goes round once. */
	wrap = 0;
	if (!backward &&
	    count > 0 &&
	    (from_outside || (has_mark && mark_wrap)))
		wrap = 1;
	chosen = NULL;
	memset(&groups, 0, sizeof(groups));
	while (next < count || wrap) {
		if (next >= count) {
			wrap = 0;
			next = 0;
			continue;
		}
		stops_here = 1;
		if (stops[next].document == NULL)
			stops_here = stops[next].element != skip && input_radio_stops(&groups, stops, count, current, stops[next].element);
		if (stops_here) {
			chosen = &stops[next];
			break;
		}
		if (backward)
			next--;
		else
			next++;
	}

	/* The keyboard gives the focus now: a press that later leaves nothing focused does not make it the mouse's. */
	page->focus_by_mouse = 0;

	/* The focus moves there, with its ring: an element, an iframe's document, a frame of another agent, or past the end the page's document. */
	if (chosen == NULL) {
		*left = 1;
		page->tab_from = NULL;
		page->tab_from_prev = NULL;
		page->tab_from_gap = 0;
		error = input_set_focus_in(page, page->document, NULL, 1);
	} else if (chosen->document != NULL) {
		error = input_set_focus_in(page, chosen->document, NULL, 1);
	} else {
		/* A frame of another agent gets it quietly, and without a ring (input_set_focus_in). */
		remote = input_shows_remote(chosen->element);
		error = input_set_focus_as(page, chosen->element->node.document, chosen->element, !remote, remote, 1);
		if (error == 0 && remote && input_focused(page) == chosen->element)
			page->focus_enter = backward ? -1 : 1;
	}
	free(stops);
	if (error != 0)
		return error;

	/* Shift+Tab comes into a date input at its last field. */
	if (backward)
		page_datetime_enter(page, input_focused(page), 1);

	/* The element reached in view. */
	input_reveal(page);

	/* Succeeded: the focus moved. */
	return 0;
}

/* Tells whether the page, laid out as it is now, has anything Tab stops at (1 too when that cannot be told). */
int
page_focus_any(
	struct page *page)
{
	struct input_stop *stops;
	size_t count;
	int error;

	/* The order, as page_focus_move finds it. */
	stops = calloc(INPUT_FOCUS_MAX, sizeof(*stops));
	if (stops == NULL)
		return 1;
	count = 0;
	error = input_order(page, page->document, stops, &count, 0);
	free(stops);
	return error != 0 || count != 0;
}

/*
 * Adds a document's sequential focus order to stops (count of them so
 * far): its elements that can be focused with a tabindex that is not
 * negative and are drawn, tabindex 1 and up first, in their order, then
 * the others, ties in the document's order.  An iframe that shows a
 * document of the page's agent stands for that document's own order, or
 * for the document itself (a stop whose document is set) when it has
 * none; one that shows another agent's is a stop itself, and one that shows
 * none yet is left out.
 * It is the document's scope, with the scopes of its shadow hosts, slots and
 * shown popovers in their places (input_scope_order).
 */
static int
input_order(
	struct page *page,
	struct dom_document *document,
	struct input_stop *stops,
	size_t *count,
	int depth)
{
	struct layout_tree *tree;
	struct input_popovers popovers;
	layout_unit left;
	layout_unit top;
	int found;
	int invoked;
	int error;

	/* A document not laid out (an iframe's not painted yet) has no order. */
	found = page_frame_tree(page, document, &tree, &left, &top);
	if (!found)
		return 0;

	/* The popovers shown by an element of the document, which go after it; none once no popover keeps one. */
	popovers.count = 0;
	if (document->popover_invoked != 0) {
		invoked = 0;
		input_popovers_collect(document, &document->node, 0U, &popovers, &invoked);
		document->popover_invoked = invoked;
	}

	/* The document's scope. */
	error = input_scope_order(page, tree, &popovers, NULL, &document->node, stops, count, depth, 0);
	if (error != 0)
		return error;

	/* Succeeded: the document's order is added. */
	return 0;
}

/*
 * Gathers the popovers of a tree of the document, shadow trees included, that were shown by an element; found is 1
 * when any popover keeps one, whether or not it can be put after it.
 */
static void
input_popovers_collect(
	struct dom_document *document,
	struct dom_node *root,
	unsigned depth,
	struct input_popovers *popovers,
	int *found)
{
	struct dom_element *element;
	struct dom_node *node;

	/* Each element below the root, in tree order. */
	for (node = root; node != NULL; node = input_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;

		/* A popover shown by an element. */
		if (element->popover_invoker != NULL) {
			*found = 1;
			input_popovers_add(document, element, popovers);
		}

		/* The popovers of its shadow tree, whose depth is bounded. */
		if (element->shadow_root != NULL && depth < INPUT_DEPTH_SCOPES)
			input_popovers_collect(document, element->shadow_root, depth + 1U, popovers, found);
	}
}

/*
 * Adds a popover to those to put after their invokers.  One whose invoker has left the document, or is in the
 * popover itself, stays in its place; of two shown by one element the one shown later (the higher in the top
 * layer) is added, and the other stays in its place.
 */
static void
input_popovers_add(
	struct dom_document *document,
	struct dom_element *popover,
	struct input_popovers *popovers)
{
	const struct dom_node *walk;
	size_t index;

	/* Up from the invoker, by the slots and the hosts it is shown in, to the document without passing the popover. */
	walk = &popover->popover_invoker->node;
	while (walk != NULL && walk != &document->node) {
		if (walk == &popover->node)
			return;
		walk = dom_event_parent(walk, walk, 1);
	}
	if (walk == NULL)
		return;

	/* The one already added for the same invoker gives way when this one was shown later. */
	for (index = 0; index < popovers->count; index++) {
		if (popovers->shown[index]->popover_invoker != popover->popover_invoker)
			continue;
		if (popover->top_place > popovers->shown[index]->top_place)
			popovers->shown[index] = popover;
		return;
	}

	/* A new one, while there is room. */
	if (popovers->count < INPUT_POPOVERS) {
		popovers->shown[popovers->count] = popover;
		popovers->count++;
	}
}

/* Reports the popover an element shows, which Tab's order puts after it, or NULL. */
static struct dom_element *
input_popover_of(
	const struct input_popovers *popovers,
	const struct dom_element *invoker)
{
	size_t index;

	/* The popovers are few. */
	for (index = 0; index < popovers->count; index++) {
		if (popovers->shown[index]->popover_invoker == invoker)
			return popovers->shown[index];
	}

	/* The element shows none. */
	return NULL;
}

/* Tells whether a node is a popover whose place in Tab's order is after its invoker. */
static int
input_popover_away(
	const struct input_popovers *popovers,
	const struct dom_node *node)
{
	size_t index;

	/* The popovers are few. */
	for (index = 0; index < popovers->count; index++) {
		if (&popovers->shown[index]->node == node)
			return 1;
	}

	/* The node stays where it is. */
	return 0;
}

/* Tells whether an element owns a focus navigation scope of its own: a shadow host, or a slot. */
static int
input_scope_owner(
	const struct dom_element *element)
{
	if (element->shadow_root != NULL)
		return 1;
	return dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SLOT);
}

/* Tells whether the element that Tab's order is gathered again for is in the scope an element owns, or in one inside it. */
static int
input_scope_holds_start(
	const struct page *page,
	const struct dom_element *owner)
{
	const struct dom_node *node;

	/* Only while the order is gathered for one. */
	if (page->tab_start == NULL)
		return 0;

	/* Up from the element, by the slots and the hosts it is shown in. */
	node = dom_event_parent(&page->tab_start->node, &page->tab_start->node, 1);
	while (node != NULL) {
		if (node == &owner->node)
			return 1;
		node = dom_event_parent(node, node, 1);
	}
	return 0;
}

/* Finds the node after another in a scope's tree order, within a root: the subtrees of the scopes it owns are left out. */
static struct dom_node *
input_scope_next(
	const struct dom_node *node,
	const struct dom_node *root)
{
	if (node->first_child != NULL && (node->type != DOM_ELEMENT || !input_scope_owner((const struct dom_element *)node)))
		return node->first_child;
	return input_scope_after(node, root);
}

/* Finds the node after a node's subtree in a scope's tree order, within a root, or NULL at its end. */
static struct dom_node *
input_scope_after(
	const struct dom_node *node,
	const struct dom_node *root)
{
	while (node != NULL && node != root) {
		if (node->next != NULL)
			return node->next;
		node = node->parent;
	}
	return NULL;
}

/* Resolves a removed starting-point gap to the next node in tree order, or NULL at the document end. */
static struct dom_node *
input_gap_next(
	struct dom_node *parent,
	struct dom_node *previous)
{
	struct dom_node *next;
	struct dom_node *walk;
	struct dom_element *host;

	/* Uses the sibling after the anchor when it still sits in parent, else parent's first child. */
	if (previous != NULL && previous->parent == parent)
		next = previous->next;
	else
		next = parent->first_child;

	/* Returns the immediate child following the gap when one exists. */
	if (next != NULL)
		return next;

	/* Climbs ancestors (crossing shadow roots to their hosts) to find the first following sibling. */
	walk = parent;
	while (walk != NULL) {
		/* Stops at the first ancestor that has a following sibling. */
		if (walk->next != NULL)
			return walk->next;

		/* Steps up to the ordinary parent, or from a shadow root to its host. */
		if (walk->parent != NULL) {
			walk = walk->parent;
		} else {
			host = dom_shadow_host(walk);
			walk = host != NULL ? &host->node : NULL;
		}
	}

	/* Reached the end of the document with no following node. */
	return NULL;
}

/*
 * Adds the members of a subtree of a scope (from top, top included) to own (own_room of them fit; it grows).  A
 * popover that goes after its invoker is left out, but for opening, the popover whose scope is gathered (NULL: none).
 */
static int
input_scope_gather(
	struct page *page,
	struct layout_tree *tree,
	const struct input_popovers *popovers,
	const struct dom_element *opening,
	struct dom_node *top,
	struct input_stop **own,
	size_t *own_count,
	size_t *own_room,
	size_t *position)
{
	struct input_stop *grown;
	struct dom_element *element;
	struct dom_element *popover;
	size_t room;
	struct dom_node *node;
	struct dom_node *following;
	long mark_order;
	long order;
	long value;
	int focusable;
	int owner;
	int set;
	int stop;
	int away;
	int held;

	for (node = top; node != NULL && *own_count < INPUT_FOCUS_MAX; node = following) {
		/* A popover shown by an element is not in its place here, nor is what it holds: it goes after that element. */
		away = 0;
		if (popovers->count != 0 && (opening == NULL || node != &opening->node))
			away = input_popover_away(popovers, node);
		if (away) {
			following = input_scope_after(node, top);
			continue;
		}

		/* The node after this one, and this one's place in the scope's order. */
		following = input_scope_next(node, top);
		(*position)++;

		/* Inserts a starting-point mark ahead of the node itself (including non-element nodes). */
		if (node == page->tab_mark) {
			/* Inherits tabindex order when the mark stands at an element itself. */
			mark_order = 0;
			if (!page->tab_mark_before && node->type == DOM_ELEMENT) {
				set = input_tabindex(page, (const struct dom_element *)node, &value);
				if (set == INPUT_TABINDEX_SET)
					mark_order = value;
			}

			/* Grows the scope array when full so the mark can be appended. */
			if (*own_count == *own_room) {
				room = *own_room * 2U;
				if (room > INPUT_FOCUS_MAX)
					room = INPUT_FOCUS_MAX;

				grown = realloc(*own, room * sizeof(*grown));
				if (grown == NULL)
					return ENOMEM;

				*own = grown;
				*own_room = room;
			}

			/* Appends the mark stop at the current tree position. */
			(*own)[*own_count].element = NULL;
			(*own)[*own_count].document = NULL;
			(*own)[*own_count].order = mark_order;
			(*own)[*own_count].position = *position;
			(*own)[*own_count].kind = INPUT_STOP_MARK;
			(*own_count)++;

			/* Stops gathering once the focus-order cap is reached. */
			if (*own_count >= INPUT_FOCUS_MAX)
				break;
		}

		/* Skips non-element nodes after checking for the starting-point mark. */
		if (node->type != DOM_ELEMENT)
			continue;

		/* A stop: an element that can be focused with a tabindex that is not negative, and is drawn. */
		element = (struct dom_element *)node;
		focusable = input_focusable(page, element, &order);
		stop = focusable && order >= 0 && input_rendered(page, tree, node);
		if (element == page->tab_start)
			stop = 1;
		owner = input_scope_owner(element);
		popover = NULL;
		if (popovers->count != 0)
			popover = input_popover_of(popovers, element);

		/*
		 * An owner of a scope, or the invoker of a shown popover, takes its tabindex's place, or the first when it has none.
		 * A negative one leaves its scope and its popover out too, unless the order starts in it: the move goes on from there.
		 */
		if (owner || popover != NULL) {
			set = input_tabindex(page, element, &value);
			if (set == INPUT_TABINDEX_SET && value < 0) {
				if (owner)
					owner = input_scope_holds_start(page, element);
				if (popover != NULL && popover != page->tab_start) {
					held = input_scope_holds_start(page, popover);
					if (!held)
						popover = NULL;
				}
				if (!owner && popover == NULL && !stop)
					continue;
			}
			if (!focusable)
				order = set == INPUT_TABINDEX_SET ? value : 0;
		}
		if (!stop && !owner && popover == NULL)
			continue;

		/* The room doubles when it is full. */
		if (*own_count == *own_room) {
			room = *own_room * 2U;
			if (room > INPUT_FOCUS_MAX)
				room = INPUT_FOCUS_MAX;
			grown = realloc(*own, room * sizeof(*grown));
			if (grown == NULL)
				return ENOMEM;
			*own = grown;
			*own_room = room;
		}

		/* The element in the scope's room. */
		(*own)[*own_count].element = element;
		(*own)[*own_count].document = NULL;
		(*own)[*own_count].order = order;
		(*own)[*own_count].position = *position;
		(*own)[*own_count].kind = (stop ? INPUT_STOP_FOCUS : 0) | (owner ? INPUT_STOP_SCOPE : 0) | (popover != NULL ? INPUT_STOP_POPOVER : 0);
		(*own_count)++;
	}
	return 0;
}

/*
 * Adds the sequential focus order of a focus navigation scope (the document, the
 * shadow tree of a host, the nodes assigned to a slot, its own children when
 * none, or a shown popover, opening, with what it holds) to stops: the same
 * order as input_order within the scope, with a host's and a slot's own scope
 * after it, and the popover an element shows after that element.
 */
static int
input_scope_order(
	struct page *page,
	struct layout_tree *tree,
	const struct input_popovers *popovers,
	const struct dom_element *opening,
	struct dom_node *scope,
	struct input_stop *stops,
	size_t *count,
	int depth,
	int nesting)
{
	struct input_stop *own;
	struct input_stop stop;
	struct dom_document *child;
	struct dom_element *element;
	struct dom_element *host;
	struct dom_element *popover;
	struct dom_node *node;
	size_t own_count;
	size_t own_room;
	size_t index;
	size_t moved;
	size_t position;
	size_t before;
	size_t fixed;
	int comparison;
	int assigned;
	int error;

	/* Scopes inside each other go only so deep. */
	if (nesting >= INPUT_DEPTH_SCOPES)
		return 0;

	/* The room for the scope's own elements. */
	own_room = INPUT_SCOPE_ROOM;
	own = calloc(own_room, sizeof(*own));
	if (own == NULL)
		return ENOMEM;

	/* The scope's members, in its tree order. */
	error = 0;
	own_count = 0;
	position = 0;
	if (opening != NULL) {
		/* A popover: itself and what it holds. */
		error = input_scope_gather(page, tree, popovers, opening, scope, &own, &own_count, &own_room, &position);
	} else if (scope->type == DOM_ELEMENT && ((struct dom_element *)scope)->shadow_root != NULL) {
		node = ((struct dom_element *)scope)->shadow_root;
		for (node = node->first_child; node != NULL && error == 0; node = node->next)
			error = input_scope_gather(page, tree, popovers, NULL, node, &own, &own_count, &own_room, &position);
	} else if (scope->type == DOM_ELEMENT) {
		/* A slot: the host's children that ask for its name when it is the first with that name, otherwise its own. */
		assigned = 0;
		host = dom_shadow_host(dom_tree_root(scope));
		if (host != NULL && dom_shadow_of(host->shadow_root)->slot_manual) {
			/* Assigned by hand: the nodes in the slot's order. */
			for (node = dom_slot_next_assigned((const struct dom_element *)scope, NULL); node != NULL && error == 0;
			    node = dom_slot_next_assigned((const struct dom_element *)scope, node)) {
				assigned = 1;
				error = input_scope_gather(page, tree, popovers, NULL, node, &own, &own_count, &own_room, &position);
			}
		} else if (host != NULL && dom_slot_is_first((const struct dom_element *)scope)) {
			for (node = host->node.first_child; node != NULL && error == 0; node = node->next) {
				if (!dom_slot_assignable((const struct dom_element *)scope, node))
					continue;
				assigned = 1;
				error = input_scope_gather(page, tree, popovers, NULL, node, &own, &own_count, &own_room, &position);
			}
		}
		if (!assigned) {
			for (node = scope->first_child; node != NULL && error == 0; node = node->next)
				error = input_scope_gather(page, tree, popovers, NULL, node, &own, &own_count, &own_room, &position);
		}
	} else {
		for (node = scope->first_child; node != NULL && error == 0; node = node->next)
			error = input_scope_gather(page, tree, popovers, NULL, node, &own, &own_count, &own_room, &position);
	}
	if (error != 0) {
		free(own);
		return error;
	}

	/* A popover comes first in its own scope, whatever the tabindex of what it holds (a starting-point mark may stand before it). */
	fixed = 0;
	for (index = 0; opening != NULL && index < own_count && index < 2U; index++) {
		if (own[index].element == opening)
			fixed = index + 1U;
	}

	/* The order: tabindex 1 and up first, in their order, then the others; ties in the scope's order. */
	for (index = fixed + 1U; index < own_count && page->tab_start == NULL && !page->tab_mark_tree; index++) {
		stop = own[index];

		/* The element moves back past every one that goes after it. */
		moved = index;
		while (moved > fixed) {
			comparison = input_compare_stops(&stop, &own[moved - 1U]);
			if (comparison >= 0)
				break;
			own[moved] = own[moved - 1U];
			moved--;
		}

		/* It goes in the place left. */
		own[moved] = stop;
	}

	/* Into the order, each iframe's document, each shown popover and each owned scope in its place. */
	error = 0;
	for (index = 0; index < own_count && *count < INPUT_FOCUS_MAX && error == 0; index++) {
		/* Copies a starting-point mark straight into stops without frame or scope expansion. */
		if ((own[index].kind & INPUT_STOP_MARK) != 0) {
			stops[*count] = own[index];
			(*count)++;
			continue;
		}

		element = own[index].element;

		/* An element that is not an iframe is a stop, and so is an iframe of another agent's document; an iframe's document of the page's agent stands for its own order, or for itself when that is empty. */
		if ((own[index].kind & INPUT_STOP_FOCUS) != 0) {
			child = NULL;
			if (page_frame_holds(element))
				child = page_frame_document(page, element);
			if (child == NULL) {
				if (!page_frame_holds(element) || input_shows_remote(element)) {
					stops[*count] = own[index];
					(*count)++;
				}
			} else {
				before = *count;
				if (depth < INPUT_DEPTH_FRAMES)
					error = input_order(page, child, stops, count, depth + 1);
				if (error == 0 && *count == before && *count < INPUT_FOCUS_MAX) {
					stops[*count] = own[index];
					stops[*count].document = child;
					(*count)++;
				}
			}
		}

		/* The popover an element shows goes right after the element. */
		if (error == 0 && (own[index].kind & INPUT_STOP_POPOVER) != 0) {
			popover = input_popover_of(popovers, element);
			error = input_scope_order(page, tree, popovers, popover, &popover->node, stops, count, depth, nesting + 1);
		}

		/* A host's shadow tree or a slot goes after the element itself. */
		if (error == 0 && (own[index].kind & INPUT_STOP_SCOPE) != 0)
			error = input_scope_order(page, tree, popovers, NULL, &element->node, stops, count, depth, nesting + 1);
	}

	/* The scope's own elements are not needed any more. */
	free(own);
	return error;
}

/*
 * Moves the focus, with its ring, to the first control in the document's
 * order that takes text (a text field, a password field or a textarea),
 * can be focused, is drawn, and whose autocomplete attribute holds a
 * token (ASCII, in any case; "one-time-code").  Reports 1 when one took
 * the focus, 0 when there is none (the focus stays), or a negative errno
 * value when its listeners failed.
 */
int
page_focus_field(
	struct page *page,
	const char *token)
{
	struct dom_attribute *attribute;
	struct dom_element *element;
	struct dom_node *node;
	long order;
	int focusable;
	int rendered;
	int found;
	int kind;
	int held;
	int error;

	/* Each element in the document's order. */
	for (node = page->document->node.first_child;
	     node != NULL;
	     node = input_next(node, &page->document->node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)node;

		/* A control that takes text. */
		kind = dom_control_kind(element);
		if (kind != DOM_CONTROL_TEXT && kind != DOM_CONTROL_PASSWORD && kind != DOM_CONTROL_TEXTAREA)
			continue;

		/* With the token in its autocomplete attribute. */
		found = input_has_attribute(page, element, "autocomplete", &attribute);
		if (!found)
			continue;
		held = input_has_token(attribute->value, token);
		if (!held)
			continue;

		/* One that can be focused and is drawn. */
		focusable = input_focusable(page, element, &order);
		if (!focusable)
			continue;
		rendered = page->laid_out && input_rendered(page, &page->layout, node);
		if (rendered)
			break;
	}

	/* None. */
	if (node == NULL)
		return 0;

	/* The focus moves there, with its ring, and typing goes after its text. */
	error = input_set_focus(page, element, 1);
	if (error != 0)
		return -error;
	error = page_caret_to_end(page);
	if (error != 0)
		return -error;

	/* Succeeded: the control has the focus. */
	return 1;
}

/*
 * Moves the focus to what a drag is dropped into (a text control or an
 * editing host), as a press there would but without beginning a selection.
 */
int
page_focus_drag(
	struct page *page,
	struct dom_element *element)
{
	int visible;
	int error;

	/* A drop is the mouse's doing. */
	page->focus_by_mouse = 1;
	page->focus_from_mouse = 1;
	visible = input_ring_always(element);
	error = input_set_focus_in(page, element->node.document, element, visible);
	if (error != 0)
		return error;

	/* What takes text shows its caret anew. */
	page->focus_generation++;
	return 0;
}

/*
 * Moves the focus to a control of the page, with its ring.
 */
int
page_focus_control(
	struct page *page,
	struct dom_element *element)
{
	int error;

	/* As a script's focus() would, shown. */
	error = input_set_focus(page, element, 1);
	return error;
}

/*
 * Tells the page whether its view has its program's focus: the focused
 * element gets blur and focusout when it goes (change first, when the user
 * edited it), and then the window of the document that has the page's focus
 * gets blur; when it comes back that window gets focus, and then the element
 * focus and focusin.  The ring is drawn only while it is there.
 */
int
page_window_focus(
	struct page *page,
	int focused)
{
	struct bind_window *window;
	struct dom_document *document;
	struct dom_element *element;
	int error;

	/* No change is nothing to do. */
	if (page->window_focused == focused)
		return 0;

	/* The one that lost the focus with a frame hears of it while the view still has the focus. */
	error = input_focus_dropped(page);
	if (error != 0)
		return error;

	/* What an input method was composing goes into the value while the view still has the focus; a listener may move the focus in the page meanwhile. */
	if (!focused) {
		element = input_focused(page);
		error = page_compose_commit(page, element);
		if (error != 0)
			return error;

		/* So does a number being typed into a date input. */
		element = input_focused(page);
		error = page_datetime_finish(page, element);
		if (error != 0)
			return error;
	}

	/* The view has the focus, or not, from now on. */
	page->window_focused = focused;
	page->focus_generation++;

	/* An open select picker closes with the window's focus. */
	if (!focused)
		(void)page_picker_close(page, 0);
	input_focus_states(page);

	/* The document that has the page's focus hears of it (the frame of another agent an iframe shows hears of it itself). */
	document = input_focus_document(page);
	element = input_focused(page);
	if (input_shows_remote(element))
		return 0;

	/* Losing the focus with no element focused: the window's blur alone. */
	if (!focused && element == NULL)
		return input_window_focus_event(page, document, "blur");

	/* Losing the focus: blur, then focusout unless a listener took the focus from the element, then the window's blur. */
	window = page_input_window(page, &document->node);
	if (!focused) {
		error = page_edit_commit(page, element);
		if (error != 0)
			return error;
		error = bind_fire_focus_event(window, &element->node, "blur", 0, NULL);
		if (error != 0)
			return error;
		if (input_focused(page) == element)
			error = bind_fire_focus_event(window, &element->node, "focusout", 1, NULL);
		if (error != 0)
			return error;
		return input_window_focus_event(page, document, "blur");
	}

	/* Having it again: the window's focus, then focus and focusin of the element of the document that has it after that. */
	error = input_window_focus_event(page, document, "focus");
	if (error != 0)
		return error;
	element = input_focused(page);
	if (element == NULL || element->node.document != document || input_shows_remote(element))
		return 0;
	error = bind_selection_focused(window, &element->node);
	if (error != 0)
		return error;
	error = bind_fire_focus_event(window, &element->node, "focus", 0, NULL);
	if (error != 0)
		return error;
	error = bind_fire_focus_event(window, &element->node, "focusin", 1, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the window and the element heard of it. */
	return 0;
}

/*
 * The frame of another agent an iframe of the page's documents shows took the
 * focus (a press in it, its script): the iframe has the focus, without events
 * of its own; what had it hears that it lost it.
 */
int
page_focus_frame(
	struct page *page,
	struct dom_element *element)
{
	/* Only an iframe the page still shows, with its frame. */
	if (!input_shows_remote(element) || !input_shown_document(page, element->node.document, element))
		return 0;
	return input_set_focus_in(page, element->node.document, element, 0);
}

/*
 * Tab went past an end of the frame of another agent an iframe shows, which
 * has the focus: the focus goes on after the iframe (or before it, going
 * back).  The page is laid out as it is now.  Nothing moves when the focus
 * has gone elsewhere since.  *left is set when the move went past an end of
 * the page (page_focus_move).
 */
int
page_focus_leave_frame(
	struct page *page,
	struct dom_element *element,
	int backward,
	int *left)
{
	int error;

	/* The iframe still has the focus. */
	*left = 0;
	(void)page_layout_current(page);
	if (input_focused(page) != element)
		return 0;

	/* The focus goes on from the iframe, or past an end of the page. */
	error = page_focus_move(page, backward, left);
	if (error != 0)
		return error;

	/* Succeeded: the focus has moved on. */
	return 0;
}

/*
 * The iframe shows no longer the frame of another agent that had the focus, or
 * shows another agent's: the focus is the iframe's document's again, without
 * events.
 */
void
page_focus_frame_gone(
	struct page *page,
	const struct dom_element *element)
{
	/* Nothing when the focus is elsewhere. */
	if (page->focused != element)
		return;
	page->focused = NULL;
	page->focus_visible = 0;
	page->focus_enter = 0;
	page->focus_generation++;
	page->document->compose_session++;
	input_focus_states(page);
}

/*
 * The person pressed in a frame of another agent that went before it said
 * whether the press took the focus: nothing has the focus from now on, so that
 * what is typed next is in no field the person left.  The iframe may be on its
 * way out of the document, so the element that had the focus hears that it
 * lost it later (input_focus_dropped).
 */
void
page_focus_drop(
	struct page *page)
{
	struct dom_element *element;

	/* An iframe hears nothing: its frame does. */
	element = input_focused(page);
	if (element == NULL)
		return;
	if (!input_shows_remote(element))
		page->focus_dropped = element;
	input_space_disarm(page);
	page_focus_frame_gone(page, element);
}

/*
 * The element page_focus_drop took the focus from hears of it, before the
 * focus moves again or with the rendering update: what an input method was
 * composing in it goes into its value, then change for what the user typed,
 * blur and focusout.  One no longer shown, or while the view has not its
 * program's focus, hears nothing.
 */
static int
input_focus_dropped(
	struct page *page)
{
	struct dom_element *element;
	int error;

	/* Once. */
	element = page->focus_dropped;
	if (element == NULL)
		return 0;
	page->focus_dropped = NULL;
	if (!page->window_focused || !input_shown_document(page, element->node.document, element)) {
		page_compose_end(page, element);
		return 0;
	}

	/* As when the focus leaves it for nothing. */
	error = page_compose_commit(page, element);
	if (error != 0)
		return error;
	error = page_datetime_leave(page, element);
	if (error != 0)
		return error;
	error = page_edit_commit(page, element);
	if (error != 0)
		return error;
	error = bind_fire_focus_event(page_input_window(page, &element->node), &element->node, "blur", 0, NULL);
	if (error != 0)
		return error;
	return bind_fire_focus_event(page_input_window(page, &element->node), &element->node, "focusout", 1, NULL);
}

/*
 * Tells the page of a frame of another agent whether the frame has the focus
 * of the view's page (held), and whether the view has its program's then
 * (focused).  The window of the page's document that has the focus hears focus
 * before its element does, and blur after it; a frame without the focus
 * forgets its focused element, and its own document would have the focus next.
 */
int
page_frame_focus(
	struct page *page,
	int held,
	int focused)
{
	int before;
	int error;

	/* The focus came: the window, then the focused element. */
	before = page->window_focused;
	if (held && focused && !before)
		return page_window_focus(page, 1);

	/* The focus left for another frame: the element loses it while the page still hears of it. */
	if (!held) {
		error = input_set_focus(page, NULL, 0);
		if (error != 0)
			return error;
	}

	/* The program lost its focus, or the frame the page's: the element, then the window. */
	if ((!held || !focused) && before) {
		error = page_window_focus(page, 0);
		if (error != 0)
			return error;
	}

	/* The frame's own document is the one a later focus is in. */
	if (!held && page->focused == NULL && page->focus_document != NULL) {
		page->focus_document = NULL;
		page->focus_generation++;
	}

	/* Succeeded: the page has heard of it. */
	return 0;
}

/*
 * Before the styles are looked at: the states of the focus follow what left the page or moved in it since they were given
 * (an element taken out of the focused document, an iframe that was removed, a focused element's ancestor moved).
 */
void
page_focus_settle(
	struct page *page)
{
	struct dom_document *told;
	struct dom_element *held;

	/* Nothing has the states and nothing is to have them. */
	if (page->focused == NULL && page->focus_within.count == 0)
		return;

	/* The focus and the focused element's document are the ones the states were made of. */
	told = page->document;
	if (page->focused != NULL)
		told = page->focused->node.document;
	held = input_focus_held(page);
	if (page->focus_told == page->focus_generation && page->focus_told_tree == told->generation && held == page->focused)
		return;

	/* The states are made again. */
	input_focus_states(page);
}

/*
 * Resets focus and composition state without events when a connected subtree
 * is about to be removed from its parent (HTML focus fixup rule).
 *
 * Called during dom_remove() before the subtree is unlinked; must not run
 * scripts or mutate the DOM tree.
 */
void
page_focus_node_removed(
	struct page *page,
	struct dom_node *node)
{
	int in_removed;
	int lost;
	int shown;

	/* Ignores calls without a page or removed node. */
	if (page == NULL || node == NULL)
		return;

	/*
	 * Forgets a Tab starting point in a document no frame shows any more:
	 * Tab does not go by it, and it would keep the whole frame.  The iframe
	 * that is removed has let its document go by now.
	 */
	if (page->tab_from != NULL) {
		(void)page_frame_owner(page, page->tab_from->document, &shown);
		if (!shown) {
			page->tab_from = NULL;
			page->tab_from_prev = NULL;
			page->tab_from_gap = 0;
		}
	}

	/* Preserves the Tab starting point as a gap in the parent when it or its anchor leaves the tree. */
	if (page->tab_from != NULL) {
		in_removed = input_node_in_subtree(page->tab_from, node);
		if (in_removed) {
			if (node->parent != NULL) {
				page->tab_from = node->parent;
				page->tab_from_prev = node->previous;
				page->tab_from_gap = 1;
			} else {
				page->tab_from = NULL;
				page->tab_from_prev = NULL;
				page->tab_from_gap = 0;
			}
		} else if (page->tab_from_gap != 0 && page->tab_from_prev == node) {
			page->tab_from_prev = node->previous;
		}
	}

	/* Drops a pending focus target that lives inside the removed subtree. */
	if (page->focus_coming != NULL && input_node_in_subtree(&page->focus_coming->node, node))
		page->focus_coming = NULL;

	/* Ends an active editing-host composition if its host is leaving the tree. */
	if (page->editing.host != NULL && input_node_in_subtree(&page->editing.host->node, node))
		(void)page_editing_end(page, PAGE_EDITING_DROP);

	/* Checks whether the currently focused element or its frame is leaving the tree. */
	if (page->focused == NULL)
		return;
	lost = input_node_in_subtree(&page->focused->node, node);
	if (!lost && page->focus_document != NULL && page->focus_document != page->document) {
		shown = 0;
		(void)page_frame_owner(page, page->focus_document, &shown);
		if (!shown) {
			lost = 1;
			page->focus_document = NULL;
		}
	}
	if (!lost)
		return;

	/* Clears control composition, resets focus to body, and updates :focus / :focus-within. */
	page_compose_end(page, page->focused);
	page->focused = NULL;
	page->focus_visible = 0;
	page->space_armed = 0;
	page->focus_generation++;
	input_focus_states(page);
}

/*
 * The focus fixup of the rendering update: the focused element that can no
 * longer be focused (disabled, its href or contenteditable taken away, no
 * longer drawn) loses the focus to nothing, with blur and focusout (one
 * taken out of the document lost it already, without events,
 * input_focused).  Whether it is drawn is asked only of a layout that is
 * up to date.  *moved says whether the focus moved.
 */
int
page_focus_fixup(
	struct page *page,
	int *moved)
{
	struct dom_element *element;
	long order;
	int focusable;
	int error;

	/* The one that lost the focus with a frame hears of it, and may move the focus. */
	*moved = 0;
	if (page->focus_dropped != NULL) {
		*moved = 1;
		error = input_focus_dropped(page);
		if (error != 0)
			return error;
	}

	/*
	 * A composition that cannot go on ends, which may move the focus; one
	 * in a body's editing host is there with nothing focused too.
	 */
	error = page_compose_settle(page);
	if (error != 0)
		return error;

	/* Nothing focused stays so. */
	element = input_focused(page);
	if (element == NULL)
		return 0;

	/* An element that can still be focused keeps the focus. */
	focusable = input_focusable(page, element, &order);

	/* And is drawn, asked of a layout that is up to date. */
	if (focusable && page->laid_out && !page_needs_layout(page))
		focusable = input_shown(page, &element->node) != 0;
	if (focusable)
		return 0;

	/* Otherwise nothing has it. */
	*moved = 1;
	error = input_set_focus(page, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the focus left the element. */
	return 0;
}

/*
 * Whether a press with shift is moving the focus to a node (bind_host.press_extends): the focus of an editing host
 * then leaves the selection where it starts.
 */
int
page_press_extends(
	void *context,
	const struct dom_node *node)
{
	struct page *page;

	/* The node belongs to the page of its document, which keeps the press. */
	page = page_of_document(context, node->document);
	return node == page->press_extending;
}

/*
 * The active element of a document the page shows (bind_host.focused): the
 * focused element when the document has the focus (as it is: one in a shadow
 * tree is not retargeted here, the caller does that against the document or
 * the shadow root it is asked about), the iframe the focus is in when it is
 * in a document one of its iframes shows, or NULL (the body stands for it).
 */
struct dom_element *
page_focused_host(
	void *context,
	struct dom_document *document)
{
	struct page *page;
	struct dom_document *walk;
	struct dom_element *active;
	struct dom_element *owner;
	int shown;
	int depth;

	/* From the focused element and its document up the iframes, to the document asked about. */
	page = page_of_document(context, document);
	active = input_focused(page);
	walk = input_focus_document(page);
	for (depth = 0; walk != document && depth < INPUT_DEPTH; depth++) {
		/* The page's own document is the end: the document asked about does not have the focus. */
		if (walk == page->document)
			return NULL;
		owner = page_frame_owner(page, walk, &shown);
		if (owner == NULL)
			return NULL;
		active = owner;
		walk = owner->node.document;
	}

	/* The document's active element. */
	if (walk != document)
		return NULL;
	return active;
}

/* The focused element (NULL for none), in the page's document or one its iframes of the same agent show. */
struct dom_element *
page_focused_element(
	struct page *page)
{
	return input_focused(page);
}

/* The document whose window has the focus: the page's own, or one its iframes of the same agent show. */
struct dom_document *
page_focused_document(
	struct page *page)
{
	return input_focus_document(page);
}

/* Finds a document's body element: the body child of its root element (NULL when it has none). */
struct dom_element *
page_document_body(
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

/* The origin of a document of the page: its window's, or the page's own before it has one. */
const struct bind_origin *
page_document_origin(
	const struct page *page,
	const struct dom_document *document)
{
	/* The window's. */
	if (document->view != NULL)
		return bind_window_origin(document->view);

	/* The page's. */
	return &page->origin;
}

/*
 * The input method's session of the page: it changes when the focus moves
 * or a script ends what was composed, in the page's document or the
 * focused one.  It counts the changes seen since the last call: the
 * documents' own counts would not do, as the focused document's goes away
 * with the focus and a sum of the two could be what it was before.  A move
 * of the focus always grows the count of the page's document, so nothing
 * that happens between two calls is missed.
 */
uint32_t
page_compose_session(
	struct page *page)
{
	const struct dom_document *document;
	uint32_t page_count;
	uint32_t document_count;

	/* What the session is made of now (finding the focused document may end a composition, so it comes first). */
	document = input_focus_document(page);
	page_count = page->document->compose_session;
	document_count = document->compose_session;

	/* As it was. */
	if (document == page->compose_document && page_count == page->compose_page_count &&
	    document_count == page->compose_document_count)
		return page->compose_changes;

	/* Another one. */
	page->compose_document = document;
	page->compose_page_count = page_count;
	page->compose_document_count = document_count;
	page->compose_changes++;
	return page->compose_changes;
}

/*
 * Moves the focus to where a fragment navigation of the document that has
 * the focus went: to the element when it can be focused; else no element
 * has the focus, and the next Tab starts from the element.
 */
static int
input_focus_fragment(
	struct page *page,
	void *context,
	struct dom_element *element)
{
	long order;
	int focusable;
	int connected;
	int error;

	/* A document that has not the focus takes it from no other. */
	if (input_focus_document(page) != element->node.document)
		return 0;

	/* An element that can be focused. */
	focusable = input_focusable(page, element, &order);
	if (focusable && !input_made_summary_only(page, element))
		return page_focus_host(context, element, BIND_FOCUS_SCRIPT | BIND_FOCUS_KEEP_SCROLL);

	/* Another only marks the place, unless a listener moved the focus or took the element away. */
	error = input_set_focus(page, NULL, 0);
	if (error != 0)
		return error;
	connected = dom_is_connected(&element->node);
	if (page->focused != NULL || !connected || input_focus_document(page) != element->node.document)
		return 0;
	page->tab_from = &element->node;
	page->tab_from_prev = NULL;
	page->tab_from_gap = 0;
	return 0;
}

/*
 * Does what an element's focus() or blur() asks (bind_host.focus): blur()
 * takes the focus from the element when it has it; focus() moves it to an
 * element of the document that can be focused and is drawn (the page is
 * laid out to tell, as Chromium does; a page that cannot be laid out yet is
 * taken as drawing it), without moving a text control's caret.  The ring
 * shows as asked; unasked, it shows for an element that takes text or is a
 * select, and for another one unless the focus last came from the mouse.
 */
int
page_focus_host(
	void *context,
	struct dom_element *element,
	int how)
{
	struct dom_element *control;
	struct dom_document *document;
	struct page *page;
	long order;
	int connected;
	int focusable;
	int laid_out;
	int rendered;
	int visible;
	int always;
	int shown;
	int keep;
	int error;

	/* Whether the scroll stays (preventScroll), apart from what is asked. */
	page = page_of_document(context, element->node.document);
	keep = (how & BIND_FOCUS_KEEP_SCROLL) != 0;
	how &= ~BIND_FOCUS_KEEP_SCROLL;

	/* One about to leave its document: what is composed in it stays, the page not told that it is over (as in Chromium), and then as blur(). */
	if (how == BIND_FOCUS_LEAVE) {
		page_compose_end(page, element);
		how = BIND_FOCUS_BLUR;
	}

	/* blur(): only the focused element loses the focus, or the host of the shadow tree it is in, seen from the element's tree. */
	if (how == BIND_FOCUS_BLUR) {
		control = input_focused(page);
		if (control == NULL || control->node.document != element->node.document)
			return 0;
		if (dom_retarget(&control->node, dom_tree_root(&element->node)) != &element->node)
			return 0;
		return input_set_focus(page, NULL, 0);
	}

	/* focus(): an element in the document, or one the page's iframes of its agent show. */
	(void)page_frame_owner(page, element->node.document, &shown);
	if (!shown)
		return 0;
	connected = dom_is_connected(&element->node);
	if (!connected)
		return 0;

	/* Where a text a URL names is: Tab goes on from there, and nothing takes or loses the focus. */
	if (how == BIND_FOCUS_START) {
		page->tab_from = &element->node;
		page->tab_from_prev = NULL;
		page->tab_from_gap = 0;
		return 0;
	}

	/* Where a fragment navigation went. */
	if (how == BIND_FOCUS_FRAGMENT)
		return input_focus_fragment(page, context, element);

	/* A window's focus(): its document, drawn or not. */
	if (how == BIND_FOCUS_WINDOW)
		return input_focus_window(page, element->node.document);

	/*
	 * A dialog or a popover that was just shown: the element of it that
	 * takes the focus (input_delegate).  The dialog's, or a popover's that
	 * found one, settles the document's autofocus.
	 */
	if (how == BIND_FOCUS_DIALOG || how == BIND_FOCUS_POPOVER) {
		laid_out = page_layout_current(page);
		control = input_delegate(page, element, how, laid_out);
		if (element->node.document == page->document && (how == BIND_FOCUS_DIALOG || control != NULL))
			input_autofocus_settle(page);
		if (control == NULL)
			return 0;
		element = control;
		how = BIND_FOCUS_SCRIPT;
	}

	/* A shadow host that delegates the focus: the element of its shadow tree that takes it (input_area). */
	if (input_delegates_focus(element)) {
		laid_out = page_layout_current(page);
		control = input_area(page, element, laid_out, 0);
		if (control == NULL)
			return 0;
		element = control;
	}

	/* That can be focused (not a details only for the summary it shows, which is no element), and is drawn (a document without a layout yet is taken as drawing it). */
	focusable = input_focusable(page, element, &order);
	if (!focusable && (element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U) {
		/* A form-associated custom element disabled while it had the focus loses it here (Chromium drops it at this focus()). */
		control = input_focused(page);
		if (control == element) {
			error = input_set_focus(page, NULL, 0);
			return error;
		}
	}
	if (!focusable || input_made_summary_only(page, element))
		return 0;
	laid_out = page_layout_current(page);
	if (laid_out) {
		/* Checks the page's layout for its own document, or lays out an iframe's document. */
		if (element->node.document == page->document)
			rendered = input_shown(page, &element->node);
		else
			rendered = input_frame_shown(page, element);

		/* Refuses an element that is not drawn. */
		if (rendered == 0)
			return 0;
	}

	/* An iframe that shows a document of the page's agent gives the focus to its document. */
	document = NULL;
	if (page_frame_holds(element))
		document = page_frame_document(page, element);
	if (document != NULL) {
		if (input_focused(page) == NULL && input_focus_document(page) == document)
			return 0;
		return input_set_focus_in(page, document, NULL, 0);
	}

	/* The focused element keeps it, without events. */
	if (input_focused(page) == element)
		return 0;

	/* An iframe that shows a frame of another agent takes the focus with its own events, and the frame has the keys. */
	if (input_shows_remote(element)) {
		error = input_set_focus_as(page, element->node.document, element, 0, 0, 0);
		if (error == 0 && !keep && input_focused(page) == element)
			input_reveal(page);
		return error;
	}

	/* The ring: as focusVisible asked, else none for a label's click and after a press of the mouse; a control that takes text or a select shows it anyway. */
	if (how == BIND_FOCUS_MOUSE) {
		page->focus_by_mouse = 1;
		page->focus_from_mouse = 1;
	}
	visible = !page->focus_from_mouse;
	if (how == BIND_FOCUS_SHOWN)
		visible = 1;
	else if (how == BIND_FOCUS_HIDDEN)
		visible = 0;
	if (how != BIND_FOCUS_HIDDEN) {
		always = input_ring_always(element);
		if (always)
			visible = 1;
	}
	error = input_set_focus(page, element, visible);
	if (error != 0)
		return error;

	/* focusVisible false holds until the focus leaves: a key shows no ring either. */
	if (how == BIND_FOCUS_HIDDEN && input_focused(page) == element)
		page->focus_ring_off = 1;

	/* The element in view, unless the scroll stays or a listener moved the focus on. */
	if (!keep && input_focused(page) == element)
		input_reveal(page);

	/* Succeeded: the focus is where the script asked. */
	return 0;
}

/*
 * Starts the page's autofocus, with no candidate yet (page_trace keeps them
 * alive): the document tells of each node inserted into it
 * (input_autofocus_inserted).
 */
void
page_autofocus_init(
	struct page *page)
{
	/* The insertions. */
	page->document->inserted = input_autofocus_inserted;
	page->document->inserted_context = page;
}

/* Ends the page's autofocus: the document no longer tells the page of its insertions. */
void
page_autofocus_release(
	struct page *page)
{
	if (page->document == NULL)
		return;
	page->document->inserted = NULL;
	page->document->inserted_context = NULL;
}

/* Tells a page that its document is a frame's, not the top-level one: its autofocus is never applied. */
void
page_set_nested(
	struct page *page)
{
	input_autofocus_settle(page);
}

/*
 * The autofocus of the rendering update (HTML's flush autofocus
 * candidates): the first candidate that can be focused and is drawn takes
 * the focus with its ring, and the document's autofocus is settled; the
 * ones before it are dropped.  A focus that came first (a script's, a
 * press's) or the target the URL's fragment named drops them all, and a
 * style sheet that blocks the scripts makes them wait for the next update.
 * *moved says whether the focus moved.
 */
int
page_autofocus_flush(
	struct page *page,
	int *moved)
{
	struct dom_element *element;
	struct dom_element *target;
	int connected;
	int laid_out;
	int error;

	/* Nothing to do once settled, or without candidates. */
	*moved = 0;
	if (page->autofocus_done || page->autofocus_count == 0)
		return 0;

	/* A focus or a target that came first. */
	if (input_focused(page) != NULL || input_focus_document(page) != page->document || page->document->target != NULL) {
		input_autofocus_settle(page);
		return 0;
	}

	/* The sheets the scripts wait for. */
	if (page_sheets_blocking(page))
		return 0;

	/* The candidates in their order; one out of the document, or that cannot take the focus, is dropped. */
	laid_out = page_layout_current(page);
	while (page->autofocus_count != 0) {
		element = page->autofocus[0];
		input_autofocus_take(page, 0);
		connected = element->node.document == page->document && dom_is_connected(&element->node);
		if (!connected)
			continue;
		target = input_area(page, element, laid_out, 0);
		if (target == NULL)
			continue;

		/* The first that can: the autofocus is settled, and it has the focus. */
		input_autofocus_settle(page);
		error = page_focus_host(page, target, BIND_FOCUS_SHOWN);
		if (error != 0)
			return error;
		*moved = 1;
		return 0;
	}

	/* None could. */
	return 0;
}

/*
 * Activates the focused element (the default action of Enter): a link or
 * a button gets a click; unless a listener cancels it, a link's href is
 * written and *found set, for the view to follow.
 */
int
page_activate_focused(
	struct page *page,
	int space,
	struct wb_buffer *href,
	int *found)
{
	struct bind_window *window;
	struct dom_element *element;
	struct dom_element *summary;
	struct bind_mouse mouse;
	int is_button;
	int canceled;
	int kind;
	int error;

	/* Nothing focused activates nothing. */
	*found = 0;
	element = input_focused(page);
	if (element == NULL)
		return 0;

	/* A form control is activated as a control (a field submits its form, a button is clicked). */
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_NONE) {
		error = input_activate_control(page, element, space, href, found);

		/* The view navigates the page only: a form's submission is done by its own window's script side (page_activate_control). */
		if (element->node.document != page->document)
			*found = 0;
		return error;
	}

	/* A summary (or an element in one, with no link or control nearer), or a details for the summary it shows in place of one it lacks, opens or closes its details, and follows no link. */
	summary = input_summary_of(&element->node);
	if (input_made_summary(element))
		summary = element;
	if (summary != NULL) {
		error = input_activate_summary(page, summary);
		return error;
	}

	/* Only a link (the focused element itself: an element inside one is not activated) or a button is activated by Enter. */
	is_button = input_is_button(&element->node);
	if (!is_button && !input_is_link(page, element))
		return 0;

	/* The link it is, or the one a button is in. */
	error = input_link_of(page, &element->node, href, found);
	if (error != 0)
		return error;

	/* The click, from the keyboard: no place and the main button. */
	memset(&mouse, 0, sizeof(mouse));
	window = page_input_window(page, &element->node);
	error = bind_fire_pointer_event(window, &element->node, "click", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &mouse, NULL, NULL, &canceled);
	if (error != 0)
		return error;

	/* A canceled click follows no link; another follows the link as its listeners left it. */
	if (canceled) {
		*found = 0;
		return 0;
	}
	if (*found) {
		error = input_activate_link(page, element, href, found);
		if (error != 0)
			return error;
	}

	/* Succeeded: the element is activated. */
	return 0;
}

/*
 * Follows the link an element activated from the keyboard is in (the
 * element or an ancestor), once its click was not canceled: href is
 * written and *found set for the view to follow it, or, for a link in an
 * iframe's document, one that names a browsing context to open in, or one
 * the page's window follows, its document's window follows it (as a click
 * there does) and *found stays 0.
 */
static int
input_activate_link(
	struct page *page,
	struct dom_element *element,
	struct wb_buffer *href,
	int *found)
{
	int error;

	/* The link around the element, if there is one. */
	wb_buffer_clear(href);
	error = input_link_of(page, &element->node, href, found);
	if (error != 0 || !*found)
		return error;

	/* Followed by the element's window, or left to the view. */
	if (element->node.document != page->document || bind_click_targeted(element) ||
	    input_link_by_window(page, &element->node, wb_buffer_string(href))) {
		*found = 0;
		error = bind_click_follow(page_input_window(page, &element->node), element, BIND_CLICK_USER);
		if (error != 0)
			return error;
	}

	/* Succeeded: the link is followed, or left to the view. */
	return 0;
}

/*
 * Carries out the activation of the form control a click landed on (the
 * click itself was fired and not canceled): a checkbox or radio button
 * changes, a submit button submits its form (the form's window does it
 * through its script side, so *found stays 0 and href is not used).
 * *activated says the control took the click's activation, which then
 * follows no link around it.
 */
static int
input_click_control(
	struct page *page,
	struct dom_node *node,
	int x,
	int y,
	struct wb_buffer *href,
	int *found,
	int *activated)
{
	int handled;
	int error;

	/* The element. */
	*found = 0;
	*activated = 0;
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;

	/* A media element with controls plays, pauses, seeks or absorbs clicks on its UI. */
	handled = page_media_click(page, (struct dom_element *)node, x, y);
	if (handled) {
		*activated = 1;
		return 0;
	}

	/* Its activation as a control, or that of the button it is in (nothing for another element). */
	error = input_click_activate(page, (struct dom_element *)node, href, found, activated);
	if (error != 0)
		return error;

	/* Succeeded: the control is activated. */
	return 0;
}

/*
 * Carries out the activation of the form control a click on an element
 * takes (page_activate_control): the element's own when it is a control,
 * or else that of the nearest button or input around it in the path of
 * the click, unless a link is nearer.  The control is held while the
 * listeners of its activation run.
 */
static int
input_click_activate(
	struct page *page,
	struct dom_element *element,
	struct wb_buffer *href,
	int *found,
	int *activated)
{
	struct dom_element *control;
	int error;

	/* The element, or the control around it that the click activates (a link is not a control). */
	control = element;
	if (dom_control_kind(element) == DOM_CONTROL_NONE) {
		control = bind_click_activator(&element->node);
		if (control == NULL || dom_control_kind(control) == DOM_CONTROL_NONE)
			control = element;
	}

	/* Its activation, and the suggestions of the input clicked. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&control);
	if (error != 0)
		return error;
	error = page_activate_control(page, control, 0, href, found, activated);
	if (error == 0)
		error = page_suggest_click(page, control);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&control);
	if (error != 0)
		return error;

	/* Succeeded: the control is activated. */
	return 0;
}

/* Follows the link a click landed in (the one around anchor, NULL for none) by the activation of its own window. */
static int
input_click_follow(
	struct page *page,
	struct dom_node *target,
	struct dom_node *anchor,
	int frames_only,
	int x,
	int y,
	int *handled)
{
	struct wb_buffer href;
	int media_handled;
	int activated;
	int found;
	int error;

	*handled = 0;
	if (target == NULL || target->type != DOM_ELEMENT)
		return 0;
	if (frames_only && target->document == page->document)
		return 0;
	*handled = 1;

	/* A media element or form control in an iframe's document does what it does there. */
	if (target->document != page->document) {
		media_handled = page_media_click(page, (struct dom_element *)target, x, y);
		if (media_handled)
			return 0;
		wb_buffer_init(&href);
		error = input_click_activate(page, (struct dom_element *)target, &href, &found, &activated);
		wb_buffer_release(&href);
		if (error != 0 || activated)
			return error;
	}
	if (anchor == NULL || anchor->type != DOM_ELEMENT)
		return 0;
	return bind_click_follow(page_input_window(page, anchor), (struct dom_element *)anchor, input_click_user(page));
}

/*
 * Follows a link of the page's own document by the activation of the
 * page's window when the window navigates it: one that names a browsing
 * context to open in, or one the window follows (input_link_by_window),
 * which fires its navigate event first.  A click that asks for the link in a
 * window behind the page hands the window any link, whatever it names.
 */
static int
input_click_follow_targeted(
	struct page *page,
	struct dom_node *target,
	int *handled)
{
	struct wb_buffer href;
	int inside;
	int found;
	int error;

	*handled = 0;
	if (target == NULL || target->type != DOM_ELEMENT)
		return 0;
	if (page->click_apart) {
		/* The window asks for a new window of the link, which the view does not follow in place of the page. */
		wb_buffer_init(&href);
		error = page_link_of(page, target, &href, &found);
		wb_buffer_release(&href);
		if (error != 0 || !found)
			return error;
	} else if (!bind_click_targeted((struct dom_element *)target)) {
		wb_buffer_init(&href);
		error = input_link_of(page, target, &href, &found);
		inside = error == 0 && found && input_link_by_window(page, target, wb_buffer_string(&href));
		wb_buffer_release(&href);
		if (error != 0)
			return error;
		if (!inside)
			return 0;
	}
	*handled = 1;
	return bind_click_follow(page->window, (struct dom_element *)target, input_click_user(page));
}

/* What a click does after its element is found, in the order of its checks (page_click_activate); the link followed is the one around anchor. */
static int
input_click_run(
	struct page *page,
	struct dom_node *target,
	struct dom_node *anchor,
	int blank,
	int x,
	int y,
	struct wb_buffer *href,
	int *follow)
{
	int activated;
	int found;
	int error;

	/* A click in an iframe's document is that document's. */
	error = input_click_follow(page, blank ? NULL : target, anchor, 1, x, y, &found);
	if (error != 0 || found)
		return error;

	/* A form control under the click does what it does (a submit button's form goes where it submits). */
	error = input_click_control(page, target, x, y, href, &found, &activated);
	if (error != 0)
		return error;
	if (found) {
		*follow = 1;
		return 0;
	}

	/* A control that took the click's activation (a checkbox that changed, a form submitted) follows no link around it. */
	if (activated)
		return 0;

	/* A link that names a browsing context to open in, or one the page's window follows, is followed by the page's script. */
	error = input_click_follow_targeted(page, anchor, &found);
	if (error != 0 || found)
		return error;

	/* The link around the element, that the view follows itself (a download or a local file the page may not open, or any when the window's scripts were stopped). */
	if (!page->laid_out)
		return 0;
	error = page_link_of(page, anchor, href, &found);
	if (error != 0)
		return error;
	*follow = found;

	/* Succeeded: the click was carried out. */
	return 0;
}

/*
 * Carries out what a click that was not canceled does at a point of the page, on the element under it (found once):
 * the activation of a link in an iframe's document, of a form control, of a link the page's window follows, and the
 * link whose href the view follows itself (*follow, with href).  The element is held while the activations run, and the dblclick of a double click follows them.
 */
int
page_click_activate(
	struct page *page,
	const struct page_pointer *pointer,
	struct wb_buffer *href,
	int *follow)
{
	struct dom_node *clicked;
	int error;

	/* The element of the mouse's click, held for the dblclick after what the click does (a tap makes none). */
	clicked = NULL;
	if (pointer->contact == 0U)
		clicked = page->pointers[0].click;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&clicked);
	if (error != 0)
		return error;

	/* Control held alone asks for the link clicked in a window behind the page. */
	page->click_apart = (pointer->modifiers & (BIND_MOD_SHIFT | BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) == BIND_MOD_CTRL;
	error = input_click_carry(page, pointer, href, follow);
	page->click_apart = 0;
	if (error == 0 && clicked != NULL)
		error = input_double_click(page, clicked, pointer);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&clicked);
	return error;
}

/* How the link the click being carried out landed on is followed (bind_click_follow). */
static int
input_click_user(
	const struct page *page)
{
	/* In a window behind the page when the click asked for it. */
	if (page->click_apart)
		return BIND_CLICK_USER | BIND_CLICK_APART;

	/* Where the link says. */
	return BIND_CLICK_USER;
}

/*
 * Opens the link under the middle button's click, which no listener canceled, in a window behind the page: the link's own
 * window follows it, apart from the page that asked.  Nothing happens where there is no link.
 */
int
page_link_click_apart(
	struct page *page,
	const struct page_pointer *pointer)
{
	struct dom_node *target;
	struct wb_buffer href;
	int blank;
	int found;
	int error;

	/* The element under the point on the page as the click's listeners left it. */
	(void)page_layout_current(page);
	error = input_element_at(page, pointer->x, pointer->y, 1, 0, &target, &blank);
	if (error != 0)
		return error;
	if (blank || target == NULL || target->type != DOM_ELEMENT)
		return 0;

	/* The element, held while its link is followed. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* The link around it, if there is one the person does not edit, which its window follows apart from the page. */
	wb_buffer_init(&href);
	found = 0;
	if (!input_link_edited(target))
		error = page_link_of(page, target, &href, &found);
	wb_buffer_release(&href);
	if (error == 0 && found)
		error = bind_click_follow(page_input_window(page, target), (struct dom_element *)target, BIND_CLICK_USER | BIND_CLICK_APART);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the link, if any, is asked for. */
	return 0;
}

/* Does what the click does, for page_click_activate. */
static int
input_click_carry(
	struct page *page,
	const struct page_pointer *pointer,
	struct wb_buffer *href,
	int *follow)
{
	struct bind_mouse mouse;
	struct dom_node *target;
	struct dom_node *anchor;
	struct dom_node *link;
	int handled;
	int blank;
	int taken;
	int error;

	/*
	 * The mouse's click is the element its release chose, taken once, with the link that was around it when the click
	 * was fired (when the listeners took it out of the document, only that link is followed); a tap's is the element
	 * under it.
	 */
	*follow = 0;
	blank = 0;
	if (page->pointers[0].activated) {
		page->pointers[0].activated = 0;
		page->pointers[0].click = NULL;
		page->pointers[0].link = NULL;
		return 0;
	}
	if (pointer->contact == 0U) {
		target = page->pointers[0].click;
		link = page->pointers[0].link;
		page->pointers[0].click = NULL;
		page->pointers[0].link = NULL;
		if (target == NULL)
			return 0;

		/* Out of the document, the element still follows the link that was around it (an <a> may be followed when it is not in the document); a control or an area does nothing then. */
		if (!input_in_document(target)) {
			if (link == NULL || !dom_element_is(link, DOM_NS_HTML, DOM_TAG_A))
				return 0;
			target = link;
		}

		/* The listeners may have moved it to another link, or out of its link: the click follows the link it was fired in, or none. */
		anchor = target;
		if (input_anchor_of(target) != link)
			anchor = link;
	} else {
		error = input_element_at(page, pointer->x, pointer->y, 1, 0, &target, &blank);
		if (error != 0)
			return error;
		anchor = target;
	}

	/* A link the person edits is not followed: the click places the caret in it. */
	if (input_link_edited(anchor))
		anchor = NULL;

	/* The element and the node of its link, held while the activations run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&anchor);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
		return error;
	}

	/* A label or a summary around it takes the click (the label clicks its control, the summary opens or closes its details), which then does nothing else. */
	handled = 0;
	if (!blank && target != NULL && target->type == DOM_ELEMENT) {
		input_mouse_place(page, target, pointer, &mouse);

		/* The click a label gives its control counts the clicks in a row as this one does. */
		mouse.detail = pointer->clicks;
		if (page_hit_made_summary(page, pointer->x, pointer->y) == target) {
			/* The summary a details shows in place of one it lacks, nearer than any label or link around it, opens or closes it. */
			handled = 1;
			error = bind_click_made_summary(page_input_window(page, target), (struct dom_element *)target);
		} else {
			error = bind_click_activate(page_input_window(page, target), (struct dom_element *)target, &mouse, &handled);
		}
	}

	/* A link of a PDF viewer's pages takes the click, which then does nothing else. */
	if (error == 0 && !handled && !blank && target != NULL) {
		error = page_pdf_click(page, target, pointer, href, follow, &taken);
		if (error == 0 && taken)
			handled = 1;
	}
	if (error == 0 && !handled)
		error = input_click_run(page, target, anchor, blank, pointer->x, pointer->y, href, follow);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&anchor);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&target);
	if (error != 0)
		return error;

	/* Succeeded: the click is carried out. */
	return 0;
}

/* Tells whether the link around a node is in what the person edits (contenteditable, or a document in designMode). */
static int
input_link_edited(
	struct dom_node *node)
{
	struct dom_node *link;

	/* The link, when there is one. */
	link = input_anchor_of(node);
	if (link == NULL)
		return 0;
	return dom_element_edited((const struct dom_element *)link);
}

/*
 * Finds the nearest element among a node's inclusive ancestors in the flat tree that is a link when it has an href:
 * an HTML <a> or <area>, or an SVG <a> (NULL for none).  Its href is read when the link is followed, as the listeners
 * of the click may give it one.
 */
static struct dom_node *
input_anchor_of(
	struct dom_node *node)
{
	int depth;

	/* The node, then its ancestors. */
	for (depth = 0; node != NULL && depth < INPUT_DEPTH; depth++) {
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_A) || dom_element_is(node, DOM_NS_HTML, DOM_TAG_AREA))
			return node;
		if (node->type == DOM_ELEMENT && ((const struct dom_element *)node)->ns == DOM_NS_SVG &&
		    vm_string_equal_ascii(((const struct dom_element *)node)->local_name, "a"))
			return node;
		node = dom_flat_parent(node);
	}

	/* No link around it. */
	return NULL;
}

/* Tells whether a node is in its document's tree. */
static int
input_in_document(
	const struct dom_node *node)
{
	return node->document != NULL && dom_is_connected(node);
}

/*
 * Tells whether the focused element is pressed by Space: a button, a
 * checkbox, a radio button, a color or a file input or the summary of a
 * details (Space scrolls the page otherwise).
 */
int
page_focus_pressable(
	struct page *page)
{
	struct dom_element *element;
	int kind;

	/* Nothing focused presses nothing. */
	element = input_focused(page);
	if (element == NULL)
		return 0;

	/* The kinds Space presses. */
	kind = dom_control_kind(element);
	switch (kind) {
	case DOM_CONTROL_SUBMIT:
	case DOM_CONTROL_BUTTON:
	case DOM_CONTROL_RESET:
	case DOM_CONTROL_CHECKBOX:
	case DOM_CONTROL_RADIO:
		return 1;
	default:
		break;
	}

	/* A color or a file input is pressed to show its picker. */
	if (input_picker(element))
		return 1;

	/* A summary, or an element in one, opens or closes its details; so does a details for the summary it shows in place of one it lacks. */
	if (kind == DOM_CONTROL_NONE && (input_summary_of(&element->node) != NULL || input_made_summary(element)))
		return 1;

	/* Anything else is not pressed. */
	return 0;
}

/*
 * Space is pressed at the focused element (its keydown was not canceled):
 * one that Space presses is armed, for the release to press it.  Returns
 * whether it was armed.
 */
int
page_space_press(
	struct page *page)
{
	page->space_armed = page_focus_pressable(page);

	/* The element looks pressed (:active) while Space is down. */
	if (page->space_armed)
		page_active_set(page, &input_focused(page)->node, 1);
	return page->space_armed;
}

/*
 * Space is let go: tells whether its press armed the focused element and
 * the focus has not left it since (one Space still presses), and disarms.
 */
int
page_space_release(
	struct page *page)
{
	int armed;

	armed = page->space_armed;
	input_space_disarm(page);
	if (!armed)
		return 0;
	return page_focus_pressable(page);
}

/* Space no longer presses the focused element, which looks pressed no more. */
static void
input_space_disarm(
	struct page *page)
{
	if (page->space_armed)
		page_active_set(page, NULL, 0);
	page->space_armed = 0;
}

/*
 * Finds the rectangle of the focused element on the laid out page, in
 * layout units; returns whether there is a focused element with a box.
 */
int
page_focus_rect(
	struct page *page,
	struct layout_rect *rect)
{
	struct layout_tree *tree;
	struct dom_element *element;
	layout_unit left;
	layout_unit top;
	int found;

	/* Nothing focused, or a page not laid out, has no rectangle. */
	element = input_focused(page);
	if (element == NULL)
		return 0;
	if (!page->laid_out)
		return 0;

	/* The layout of its document, and where that document is on the page. */
	found = page_frame_tree(page, element->node.document, &tree, &left, &top);
	if (!found)
		return 0;

	/* The element's boxes (an SVG element's are its outermost svg's). */
	found = layout_node_bounds(tree, input_box_node(element), rect);
	rect->x += left;
	rect->y += top;

	/* Reports whether it has any. */
	return found;
}

/*
 * Tells whether the page must be painted again: it has no display list, or
 * since the list was made the focus changed (the ring moved, came or went),
 * a video, a video's picture, a canvas, a picture's pixels or a face whose
 * text hides moved on.
 */
int
page_needs_paint(
	const struct page *page)
{
	/* A page not painted needs it, as does one whose frames' documents changed since, or whose boxes changed. */
	if (!page->painted || page->paint_frames_stale || page_paint_moves(page) || page->paint_pixels_dropped)
		return 1;

	/* A change of the focus since. */
	if (page->painted_focus != page->focus_generation)
		return 1;

	/* A picture of a video that came since (ws121-p004). */
	if (page->painted_media != page->media_generation)
		return 1;
	if (page->painted_media_picture != page->media_picture_generation)
		return 1;

	/* A canvas drawn on since. */
	if (page->painted_canvas != page->canvas_generation)
		return 1;

	/* Pixels that came to a picture whose size the layout has since. */
	if (page->painted_images_pixels != page->images_pixels_generation)
		return 1;

	/* A face whose text started or stopped hiding since. */
	if (page->painted_fonts_hidden != page->fonts_hidden_generation)
		return 1;

	/* A PDF viewer that needs other items since. */
	if (page->painted_pdf != page->pdf_generation)
		return 1;

	/* The display list is up to date. */
	return 0;
}

/*
 * Tells whether the only change since the display list was made is in the
 * pixels of the canvases drawn on, of the videos' pictures and of the
 * pictures that got the pixels of the size they had, the list having gone
 * into a scene: the scene is renewed (paint_scene_renew,
 * page_paint_pixels_taken) in place of painting the list again.
 */
int
page_paint_pixels_only(
	const struct page *page)
{
	/* Only a list painted and taken into a scene, whose frames and boxes stand, and whose PDF items serve. */
	if (!page->painted || !page->paint_taken || page->paint_frames_stale || page_paint_moves(page) || page->painted_pdf != page->pdf_generation ||
	    page->paint_pixels_dropped)
		return 0;

	/* Nothing else moved since. */
	if (page->painted_focus != page->focus_generation || page->painted_media != page->media_generation ||
	    page->painted_fonts_hidden != page->fonts_hidden_generation)
		return 0;

	/* A canvas drawn on, a video's picture, or a picture's pixels. */
	return page->painted_canvas != page->canvas_generation || page->painted_media_picture != page->media_picture_generation ||
	    page->painted_images_pixels != page->images_pixels_generation;
}

/*
 * Tells whether the only change since the display list was made is in the
 * pixels of the canvases drawn on and of the pictures that got the pixels
 * of the size they had, the list not having gone into a scene yet: its
 * items point at the records the pixels went into, and the scene made of
 * it copies them as they are then, so the list stands
 * (page_paint_pixels_same).  The items of the frames painted in are the
 * list's own and point at the records the same way.
 */
int
page_paint_pixels_follow(
	const struct page *page)
{
	/* Only a list painted and not taken into a scene, whose PDF items serve. */
	if (!page->painted || page->paint_taken || page->painted_pdf != page->pdf_generation || page->paint_pixels_dropped)
		return 0;

	/* Nothing else moved since (a video's picture may change the item that shows it). */
	if (page->painted_focus != page->focus_generation || page->painted_media != page->media_generation ||
	    page->painted_media_picture != page->media_picture_generation || page->painted_fonts_hidden != page->fonts_hidden_generation)
		return 0;

	/* A canvas drawn on, or a picture's pixels. */
	return page->painted_canvas != page->canvas_generation || page->painted_images_pixels != page->images_pixels_generation;
}

/*
 * Tells whether the only change since the display list was made, the list
 * having gone into a scene, is in the documents of the frames painted into
 * it, or in the boxes the page noted (page_paint_moved_note): the scene is
 * made again with the frames painted anew, the maps of the groups of the
 * boxes that turned and the runs around the others (page_paint_reframe) in
 * place of painting the list again.
 */
int
page_paint_reframable(
	const struct page *page)
{
	/* Only a list painted and taken into a scene, whose frames or boxes moved on, and whose PDF items serve. */
	if (!page->painted || !page->paint_taken || (!page->paint_frames_stale && !page_paint_moves(page)) || page->painted_pdf != page->pdf_generation ||
	    page->paint_pixels_dropped)
		return 0;

	/* Nothing else moved since but the pixels of canvases and pictures, which the scene made again takes as they are now. */
	return page->painted_focus == page->focus_generation && page->painted_media == page->media_generation &&
	    page->painted_media_picture == page->media_picture_generation && page->painted_fonts_hidden == page->fonts_hidden_generation;
}

/*
 * Tells whether the display list the page has is still the one of its
 * layout, which the last page_layout left standing (the gate): the page
 * need not be painted again after it, unless the focus, a video or a
 * canvas moved since.  The list may have gone into a scene
 * (page->paint_taken), which the caller knows whether it still holds.
 */
int
page_paint_kept(
	const struct page *page)
{
	/* A layout that was made again has a new list to make. */
	if (!page->layout_gated)
		return 0;

	/* A list that is not the layout's own, or that the page's state moved on from. */
	if (page_needs_paint(page))
		return 0;

	/* The list stands. */
	return 1;
}

/*
 * Adds the focus ring to the display list just made (page_paint), when the
 * keyboard put the focus on an element with a box and the view has its
 * program's focus.
 */
int
page_paint_focus(
	struct page *page)
{
	/* The list shows the focus as it is now. */
	page->painted_focus = page->focus_generation;

	/* The ring of an element of the page's own document (an iframe's document draws its own, page_paint_frame_focus). */
	return input_paint_ring(page, &page->paint, &page->layout, page->document);
}

/*
 * Adds the focus ring and the caret to the display list just made of the
 * document an iframe shows (frame-load.c), when the focused element is of
 * that document: they are clipped and placed with the frame's items.
 */
int
page_paint_frame_focus(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct dom_document *document)
{
	int error;

	/* The ring. */
	error = input_paint_ring(page, list, tree, document);
	if (error != 0)
		return error;

	/* The caret. */
	error = page_paint_caret_in(page, list, tree, document);
	if (error != 0)
		return error;

	/* The selection's highlight, or an editing host's caret. */
	error = page_paint_editing(page, list, tree, document);
	if (error != 0)
		return error;

	/* The place of the scroller moved last. */
	error = page_paint_scroll_shown(page, list, tree, document);
	if (error != 0)
		return error;

	/* Succeeded: the frame's list shows the focus. */
	return 0;
}

/*
 * Marks a scroller (an element or a frame's document) as changed so that the
 * display list that shows its place is made again.
 */
static void
input_scroll_shown_touch(
	struct page *page,
	struct dom_node *node)
{
	/* The view draws the page's own place, apart from the list: nothing is painted again for it. */
	if (node == &page->document->node) {
		page->scroll_mark_ended = 1;
		return;
	}

	/* An element that left the document has no list to change. */
	if (node->type == DOM_ELEMENT && !dom_is_connected(node))
		return;

	/* The change is the one a scroll makes. */
	dom_note_change(node, DOM_CHANGE_SCROLL, NULL, NULL);
}

/*
 * Finds where a key's scroll starts: the focused element, or the node the person pressed last in the document that has
 * the focus while it is still drawn there, or else what has the keys (as Chromium does).
 */
static struct dom_node *
input_scroll_start(
	struct page *page)
{
	struct dom_document *document;
	struct dom_element *focused;
	struct dom_node *pressed;

	/* What is focused goes before a press. */
	focused = input_focused(page);
	if (focused != NULL)
		return &focused->node;

	/* The press, unless it was in another document or its node left this one. */
	document = input_focus_document(page);
	pressed = page->scroll_from;
	if (pressed == NULL || pressed->document != document || !dom_is_connected(pressed))
		return input_key_target(page);

	/* One that is not drawn any more is around nothing that scrolls. */
	if (input_shown(page, pressed) == 0)
		return input_key_target(page);

	/* Succeeded: the scrollers around what was pressed take the key. */
	return pressed;
}

/*
 * Tells whether a key edits what has the keys (contenteditable, or a document
 * in designMode), so that it does not scroll: not where the person pressed
 * something in it that is not edited, and not Page Up or Page Down, which
 * scroll where the caret has no page to go by.
 */
int
page_key_edits(
	struct page *page,
	const char *key,
	int shift)
{
	struct dom_node *target;

	/* A page up or down, but for the selection. */
	if (!shift && (strcmp(key, "PageUp") == 0 || strcmp(key, "PageDown") == 0))
		return 0;

	/* What has the keys: the focused element, or the body. */
	target = input_key_target(page);
	if (target == NULL || page->press_fixed)
		return 0;
	return dom_element_edited((const struct dom_element *)target);
}

/* Names what a key scrolls by, nothing where the keys edit; Space goes up with Shift, and presses a focused button instead. */
int
page_scroll_key_step(
	struct page *page,
	const char *key,
	int shift)
{
	size_t index;
	int differs;
	int step;

	/* The keys are the editing's. */
	step = PAGE_SCROLL_NONE;
	if (page_key_edits(page, key, shift))
		return step;

	/* The table's names. */
	for (index = 0; index < sizeof(input_scroll_keys) / sizeof(input_scroll_keys[0]); index++) {
		differs = strcmp(key, input_scroll_keys[index].name);
		if (differs == 0) {
			step = input_scroll_keys[index].step;
			break;
		}
	}

	/* Space. */
	differs = strcmp(key, " ");
	if (differs == 0 && !page_focus_pressable(page)) {
		step = PAGE_SCROLL_PAGE_DOWN;
		if (shift)
			step = PAGE_SCROLL_PAGE_UP;
	}

	/* What the key scrolls by. */
	return step;
}

/* Finds how far a key's step goes in a scroller of a height, in pixels (down and right positive). */
void
page_scroll_step_distance(
	int step,
	double height,
	double *delta_x,
	double *delta_y)
{
	double whole;

	/* A page keeps a little of what was shown in view, and most of it moves in a low scroller too. */
	whole = height - INPUT_SCROLL_OVERLAP;
	if (whole < height * INPUT_SCROLL_PAGE_LEAST)
		whole = height * INPUT_SCROLL_PAGE_LEAST;
	if (whole < 1.0)
		whole = 1.0;

	/* The step's distance. */
	*delta_x = 0.0;
	*delta_y = 0.0;
	switch (step) {
	case PAGE_SCROLL_LINE_UP:
		*delta_y = -INPUT_SCROLL_LINE;
		break;
	case PAGE_SCROLL_LINE_DOWN:
		*delta_y = INPUT_SCROLL_LINE;
		break;
	case PAGE_SCROLL_LINE_LEFT:
		*delta_x = -INPUT_SCROLL_LINE;
		break;
	case PAGE_SCROLL_LINE_RIGHT:
		*delta_x = INPUT_SCROLL_LINE;
		break;
	case PAGE_SCROLL_PAGE_UP:
		*delta_y = -whole;
		break;
	case PAGE_SCROLL_PAGE_DOWN:
		*delta_y = whole;
		break;
	case PAGE_SCROLL_TOP:
		*delta_y = -INPUT_SCROLL_END;
		break;
	case PAGE_SCROLL_BOTTOM:
		*delta_y = INPUT_SCROLL_END;
		break;
	default:
		break;
	}
}

/* Scrolls the innermost scroller around a node (NULL: what has the keys) that can move by a key's step; returns whether one moved, or one keeps the scroll to itself. */
int
page_scroll_step(
	struct page *page,
	struct dom_node *node,
	int step)
{
	struct page_scroll_state state;
	struct dom_node *scroller;
	double delta_x;
	double delta_y;
	int moved;
	int way;

	/* Without a node, what the keys scroll from: the focused element, a form control too, or what was pressed last. */
	if (node == NULL)
		node = input_scroll_start(page);
	if (node == NULL)
		return 0;

	/* The scroller that can move that way, then the step in the size it shows. */
	page_scroll_step_distance(step, 0.0, &delta_x, &delta_y);
	scroller = page_scroll_find(page, node, delta_x, delta_y, &state);
	if (scroller == NULL)
		return state.kept;
	page_scroll_step_distance(step, state.height, &delta_x, &delta_y);

	/* A scroller that snaps goes to the next position, or for an End or Home past every one. */
	way = LAYOUT_SNAP_AHEAD;
	if (step == PAGE_SCROLL_TOP || step == PAGE_SCROLL_BOTTOM)
		way = LAYOUT_SNAP_END;
	if (scroller->type == DOM_ELEMENT) {
		moved = page_snap_key(page, scroller, delta_x, delta_y, way);
		if (moved)
			return 1;
	}
	moved = page_scroll_move(page, scroller, delta_x, delta_y, NULL);
	return moved;
}

/*
 * Notes the scroller the person moved: its place is shown over it for a
 * while from now, and the one shown before stops showing it.
 */
void
page_scroll_shown_note(
	struct page *page,
	struct dom_node *scroller)
{
	/* Another scroller than the one shown: the list that held the old place is made again. */
	if (page->scroll_shown != NULL && page->scroll_shown != scroller)
		input_scroll_shown_touch(page, page->scroll_shown);
	page->scroll_shown = scroller;
	page->scroll_shown_due = page->now + PAGE_SCROLL_SHOWN_MS;
}

/*
 * Ends the time the place of the scroller moved last is shown: the display
 * list of its document is made again without it.
 */
void
page_scroll_shown_expire(
	struct page *page)
{
	struct dom_node *node;

	/* Nothing is shown any more. */
	node = page->scroll_shown;
	page->scroll_shown = NULL;
	page->scroll_shown_due = 0.0;
	if (node != NULL)
		input_scroll_shown_touch(page, node);
}

/*
 * Finds the length of the thumb that shows a scroller's place along one axis
 * and where it starts from the track's start (the track, the size shown, where
 * it is scrolled and its range from the scroll origin).  Returns 0 when the
 * axis has no room for one.
 */
static int
input_scroll_thumb(
	layout_unit track,
	double view,
	double position,
	double low,
	double high,
	layout_unit *at,
	layout_unit *length)
{
	layout_unit least;
	double size;
	double along;

	/* The track must hold the shortest thumb, and the axis must have a range. */
	least = INPUT_SCROLL_SHOWN_MIN * LAYOUT_UNIT;
	if (track < least || view <= 0.0 || high <= low)
		return 0;

	/* The thumb is as long as the track as much as the view is of the whole. */
	size = (double)track * view / (view + (high - low));
	if (size < (double)least)
		size = (double)least;
	if (size > (double)track)
		size = (double)track;
	*length = (layout_unit)size;

	/* Where it is scrolled in the range, 0 at the start of the range. */
	along = (position - low) / (high - low);
	if (along < 0.0)
		along = 0.0;
	if (along > 1.0)
		along = 1.0;
	*at = (layout_unit)((double)(track - *length) * along);

	/* Succeeded: the thumb has its place. */
	return 1;
}

/*
 * Tells whether the view draws the place of the page's own document over the
 * page (PAGE_SCROLL_MARK_*), as the page is laid out now.
 */
int
page_scroll_mark_state(
	const struct page *page)
{
	const struct layout_box *root;
	int user_x;
	int user_y;

	/* A page whose overflow keeps the person from scrolling it has no place to show. */
	page_viewport_user_axes(&page->layout, &user_x, &user_y);
	if (!user_y)
		return PAGE_SCROLL_MARK_NEVER;

	/* Nor has one whose root element asks for no scrollbar. */
	root = page->layout.root;
	if (root != NULL && root->style != NULL && root->style->scrollbar_width == CSS_SCROLLBAR_NONE)
		return PAGE_SCROLL_MARK_NEVER;

	/* It shows for a while after the person moved the page. */
	if (page->scroll_shown == &page->document->node)
		return PAGE_SCROLL_MARK_SHOWN;
	return PAGE_SCROLL_MARK_HIDDEN;
}

/*
 * Makes the thumb that shows the place of a document of a height, scrolled by
 * scroll_y, in a view of a size: the rectangle to draw over the view, from the
 * view's top left.  It is the thumb an element's place has.  Returns 0 when
 * the document fits the view, or the view has no room for a thumb.
 */
int
page_scroll_mark_place(
	layout_unit width,
	layout_unit height,
	layout_unit document_height,
	layout_unit scroll_y,
	struct paint_item *mark)
{
	layout_unit gap;
	layout_unit thin;
	layout_unit at;
	layout_unit length;
	double largest;
	int corner;
	int shown;

	/* The thumb on a track along the whole height. */
	gap = INPUT_SCROLL_SHOWN_GAP * LAYOUT_UNIT;
	thin = INPUT_SCROLL_SHOWN_THIN * LAYOUT_UNIT;
	largest = (double)document_height - (double)height;
	shown = input_scroll_thumb(height - 2 * gap, (double)height, (double)scroll_y, 0.0, largest, &at, &length);
	if (!shown)
		return 0;

	/* The rectangle at the right edge, its ends round. */
	memset(mark, 0, sizeof(*mark));
	mark->kind = PAINT_RECT;
	mark->x = width - gap - thin;
	mark->y = gap + at;
	mark->width = thin;
	mark->height = length;
	mark->color = INPUT_SCROLL_SHOWN_COLOR;
	mark->rounded = 1;
	for (corner = 0; corner < 4; corner++) {
		mark->radius[corner][0] = thin / 2;
		mark->radius[corner][1] = thin / 2;
	}

	/* Succeeded: the thumb has its rectangle. */
	return 1;
}

/*
 * Adds the place of the scroller the person moved last over a display list,
 * as a thumb along each axis it scrolls on, at the edges of its padding box
 * (an element) or of the viewport (an iframe's document), when the scroller
 * is of the list's document.  The page's own document has none here: the view
 * scrolls it without painting it again, and draws its thumb over the list
 * (page_scroll_mark_place).
 */
int
page_paint_scroll_shown(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct dom_document *document)
{
	struct page_scroll_state state;
	const struct layout_box *box;
	struct dom_node *node;
	layout_unit left;
	layout_unit top;
	layout_unit width;
	layout_unit height;
	layout_unit track;
	layout_unit gap;
	layout_unit thin;
	layout_unit at;
	layout_unit length;
	size_t first;
	uint32_t pin;
	int user_x;
	int user_y;
	struct paint_around around;
	int seen;
	int across;
	int down;
	int error;

	/* A scroller of this document. */
	node = page->scroll_shown;
	if (node == NULL || node->document != document)
		return 0;

	/* One with scrollbar-width none shows no thumb: the element's own value, or for a frame's document its root element's. */
	box = node->type == DOM_ELEMENT ? layout_box_of(tree, node) : tree->root;
	if (box != NULL && box->style != NULL && box->style->scrollbar_width == CSS_SCROLLBAR_NONE)
		return 0;

	/* A list box has a scroll bar of its own. */
	if (node->type == DOM_ELEMENT && box != NULL && box->control == DOM_CONTROL_SELECT)
		return 0;
	box = NULL;
	pin = 0;
	if (node->type == DOM_ELEMENT) {
		/* An element with a box that the person still scrolls: its padding box. */
		if (!dom_is_connected(node) || !page_user_scroll_range(tree, (const struct dom_element *)node, &state))
			return 0;
		box = layout_box_of(tree, node);
		if (box == NULL)
			return 0;

		/* The thumbs are a part of the box: one that is not seen shows none. */
		seen = page_box_seen(box);
		if (!seen)
			return 0;
		left = box->x + box->border[CSS_LEFT];
		top = box->y + box->border[CSS_TOP];
		width = layout_from_px((float)state.width);
		height = layout_from_px((float)state.height);
		pin = layout_pin_of(tree, box);
	} else if (node == &document->node && document != page->document) {
		/* An iframe's document: the viewport, in the document's coordinates the frame's list is in. */
		memset(&state, 0, sizeof(state));
		state.width = layout_to_px(tree->viewport_width);
		state.height = layout_to_px(tree->viewport_height);
		page_scroll_limits(tree, state.width, state.height, &state.low_x, &state.high_x, &state.low_y, &state.high_y);
		state.x = layout_to_px(tree->scroll_x);
		state.y = layout_to_px(tree->scroll_y);
		/* An axis the person may not scroll (hidden or clip) has no range to show, as frame_scroller_move keeps it. */
		page_viewport_user_axes(tree, &user_x, &user_y);
		if (!user_x)
			state.low_x = state.high_x = state.x;
		if (!user_y)
			state.low_y = state.high_y = state.y;
		left = tree->scroll_x;
		top = tree->scroll_y;
		width = tree->viewport_width;
		height = tree->viewport_height;
	} else {
		return 0;
	}

	/* An element's thumbs are cut, turned, filtered and faded as its content is: by the boxes around it and its own padding box. */
	error = paint_around_begin(list, tree, box, 1, &around);
	if (error != 0)
		return error;

	/* Along each axis it scrolls on, a thumb next to the end of the other axis's. */
	gap = INPUT_SCROLL_SHOWN_GAP * LAYOUT_UNIT;
	thin = INPUT_SCROLL_SHOWN_THIN * LAYOUT_UNIT;
	across = state.high_x > state.low_x;
	down = state.high_y > state.low_y;
	first = list->items.count;
	error = 0;
	if (down) {
		track = height - 2 * gap - (across ? thin + gap : 0);
		if (input_scroll_thumb(track, state.height, state.y, state.low_y, state.high_y, &at, &length))
			error = paint_add_round_rect(list, left + width - gap - thin, top + gap + at, thin, length, thin / 2, INPUT_SCROLL_SHOWN_COLOR);
	}
	if (error == 0 && across) {
		track = width - 2 * gap - (down ? thin + gap : 0);
		if (input_scroll_thumb(track, state.width, state.x, state.low_x, state.high_x, &at, &length))
			error = paint_add_round_rect(list, left + gap + at, top + height - gap - thin, length, thin, thin / 2, INPUT_SCROLL_SHOWN_COLOR);
	}

	/* The thumbs move as the box of the scroller does, and the clips end. */
	paint_pin_items(list, first, pin);
	if (error == 0)
		error = paint_around_end(list, &around, pin);
	if (error != 0)
		return error;

	/* Succeeded: the place is drawn over the document. */
	return 0;
}

/*
 * Adds the focus ring to a display list of a document laid out in a tree,
 * when the keyboard put the focus on an element of that document with a
 * box and the view has its program's focus.
 */
static int
input_paint_ring(
	struct page *page,
	struct paint_list *list,
	const struct layout_tree *tree,
	const struct dom_document *document)
{
	struct layout_rect rect;
	struct dom_element *element;
	const struct layout_box *box;
	layout_unit gap;
	size_t first;
	uint32_t pin;
	int found;
	int seen;
	struct paint_around around;
	int error;

	/* A ring only for a focus the keyboard moved, while the view has the focus. */
	if (!page->focus_visible)
		return 0;
	if (!page->window_focused)
		return 0;

	/* The focused element, of this document, and its rectangle there (an SVG element's are its outermost svg's). */
	element = input_focused(page);
	if (element == NULL || element->node.document != document)
		return 0;
	found = layout_node_bounds(tree, input_box_node(element), &rect);
	if (!found)
		return 0;

	/* An element whose outline the author styled shows that outline, not the ring (outline: none hides it). */
	box = layout_box_of(tree, input_box_node(element));
	if (box != NULL && box->node == &element->node && box->style->outline_style_declared)
		return 0;

	/* A control made invisible over what stands for it shows none. */
	seen = 1;
	if (box != NULL)
		seen = page_box_seen(box);
	if (!seen)
		return 0;

	/* Cut and faded as the element is by the boxes around it (not cut by its own clip, which the ring is outside of). */
	error = paint_around_begin(list, tree, box, 0, &around);
	if (error != 0)
		return error;

	/* The ring, a little outside it. */
	first = list->items.count;
	gap = INPUT_RING_GAP * LAYOUT_UNIT;
	error = paint_add_ring(
		list,
		rect.x - gap,
		rect.y - gap,
		rect.width + 2 * gap,
		rect.height + 2 * gap,
		INPUT_RING_WIDTH * LAYOUT_UNIT,
		INPUT_RING_COLOR);
	if (error != 0)
		return error;

	/* The ring moves as the box of the focused element does (a fixed header's button keeps its ring with it). */
	pin = 0;
	if (box != NULL)
		pin = layout_pin_of(tree, box);
	paint_pin_items(list, first, pin);

	/* The clips end. */
	error = paint_around_end(list, &around, pin);
	if (error != 0)
		return error;

	/* Succeeded: the ring is drawn over the document. */
	return 0;
}

/*
 * Activates a focused form control from the keyboard: a text field submits
 * its form (implicit submission); a button, a checkbox or a radio button
 * gets a click and, unless it is canceled, does what it does, and a button
 * that takes no activation of its own follows the link it is in.
 */
static int
input_activate_control(
	struct page *page,
	struct dom_element *element,
	int space,
	struct wb_buffer *href,
	int *found)
{
	int handled;
	int canceled;
	int pressable;
	int picker;
	int kind;
	int error;

	/* A field submits its form as Enter in it does; so does Enter on a checkbox or a radio button, which does not change it. */
	*found = 0;
	kind = dom_control_kind(element);
	picker = input_picker(element);
	if (((kind == DOM_CONTROL_TEXT || kind == DOM_CONTROL_PASSWORD) && !picker) ||
	    (!space && (kind == DOM_CONTROL_CHECKBOX || kind == DOM_CONTROL_RADIO || kind == DOM_CONTROL_RANGE))) {
		/* Enter commits what was typed first, whether there is a form or not. */
		error = page_edit_commit(page, element);
		if (error != 0)
			return error;
		error = page_activate_control(page, element, 1, href, found, &handled);
		return error;
	}

	/* Only the pressable controls are activated by the keyboard (a color or a file input is one); a textarea or a select is not. */
	pressable = page_focus_pressable(page);
	if (!pressable)
		return 0;

	/* A disabled control gets no click, and a checked radio button is not pressed again. */
	if (page_input_disabled_around(&element->node))
		return 0;
	if (kind == DOM_CONTROL_RADIO && dom_control_checked(element))
		return 0;

	/* The click, from the keyboard. */
	canceled = 0;
	error = input_press_control(page, element, &canceled, &handled);
	if (error != 0)
		return error;
	if (canceled)
		return 0;

	/* A checkbox or a radio button changed, and told of it, around its click. */
	if (handled)
		return 0;

	/* What the control does; a color input shows its suggestions. */
	error = page_activate_control(page, element, 0, href, found, &handled);
	if (error == 0 && picker)
		error = page_suggest_click(page, element);
	if (error != 0)
		return error;

	/* A submit or reset button with a form owner, or a picker, took the click's activation; another button leaves it to the link it is in. */
	if (handled || picker || ((kind == DOM_CONTROL_SUBMIT || kind == DOM_CONTROL_RESET) && dom_form_owner(element) != NULL))
		return 0;
	error = input_activate_link(page, element, href, found);
	if (error != 0)
		return error;

	/* Succeeded: the control is activated. */
	return 0;
}

/*
 * Clicks a control from the keyboard, with no place and the main button: a checkbox or a radio button changes before
 * the listeners of the click, and back when one cancels it.  *changed says one did (it then heard input and change).
 */
static int
input_press_control(
	struct page *page,
	struct dom_element *element,
	int *canceled,
	int *changed)
{
	struct bind_click_state state;
	struct bind_mouse mouse;
	int error;
	int ended;

	/* What a checkbox or a radio button changes before the click stays while the listeners run. */
	memset(&state, 0, sizeof(state));
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&state.element);
	if (error != 0)
		return error;
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&state.previous);
	if (error != 0) {
		vm_heap_remove_root(page->heap, (struct vm_cell **)&state.element);
		return error;
	}

	/* The click, around which a checkbox or a radio button changes. */
	*canceled = 0;
	error = bind_click_pre_activate(&state, element);
	if (state.element != NULL)
		page->focus_generation++;
	memset(&mouse, 0, sizeof(mouse));
	if (error == 0)
		error = bind_fire_pointer_event(page_input_window(page, &element->node), &element->node, "click", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &mouse, NULL, NULL, canceled);
	if (state.element != NULL) {
		ended = bind_click_post_activate(page_input_window(page, &state.element->node), &state, error != 0 || *canceled);
		if (error == 0)
			error = ended;
		page->focus_generation++;
	}
	*changed = state.element != NULL;
	vm_heap_remove_root(page->heap, (struct vm_cell **)&state.previous);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&state.element);
	if (error != 0)
		return error;

	/* Succeeded: the click is dispatched. */
	return 0;
}

/*
 * Tells whether Tab stops at an element of the order (stops).  A radio button with a name is one stop for its group
 * (input_radio_group_stop); groups keeps the stops of the groups already met in this move.
 */
static int
input_radio_stops(
	struct input_radio_groups *groups,
	const struct input_stop *stops,
	size_t count,
	const struct dom_element *current,
	struct dom_element *element)
{
	const struct vm_string *name;
	struct input_radio_group *group;
	size_t kept;
	size_t index;
	int radio;
	int same;

	/* Every other element, and a radio button without a name, is a stop of its own. */
	radio = dom_input_is_radio(element);
	if (!radio)
		return 1;
	name = dom_attribute_ascii(element, "name");
	if (name == NULL || name->length == 0)
		return 1;

	/* A group met before has its stop already. */
	kept = groups->count < INPUT_RADIO_GROUPS ? groups->count : INPUT_RADIO_GROUPS;
	for (index = 0; index < kept; index++) {
		same = dom_input_same_radio_group(groups->met[index].member, element);
		if (same)
			return groups->met[index].stop == element;
	}

	/* A new group: its stop is found and kept, in place of the oldest when there are many groups. */
	group = &groups->met[groups->count % INPUT_RADIO_GROUPS];
	group->member = element;
	group->stop = input_radio_group_stop(stops, count, current, element);
	groups->count++;
	return group->stop == element;
}

/*
 * The button of element's group that Tab stops at (NULL: none): the checked one, else none while the focus is in the
 * group, else the one of the group that had the focus last, else element, the one the move meets first.
 */
static const struct dom_element *
input_radio_group_stop(
	const struct input_stop *stops,
	size_t count,
	const struct dom_element *current,
	struct dom_element *element)
{
	const struct dom_control *control;
	const struct dom_element *entered;
	uint64_t latest;
	size_t index;
	int radio;
	int same;
	int checked;

	/* The group's buttons in the order: a checked one is the stop, else the one focused last is noted. */
	entered = NULL;
	latest = 0;
	for (index = 0; index < count; index++) {
		if (stops[index].document != NULL)
			continue;
		radio = dom_input_is_radio(stops[index].element);
		if (!radio)
			continue;
		same = dom_input_same_radio_group(element, stops[index].element);
		if (!same)
			continue;
		checked = dom_control_checked(stops[index].element);
		if (checked)
			return stops[index].element;
		control = stops[index].element->control;
		if (control != NULL && control->radio_entered > latest) {
			latest = control->radio_entered;
			entered = stops[index].element;
		}
	}

	/* With the focus in the group, its other buttons are passed by. */
	if (current != NULL) {
		same = dom_input_same_radio_group(element, (struct dom_element *)current);
		if (same)
			return NULL;
	}
	if (entered != NULL)
		return entered;

	/* Nothing to go by: the first one met. */
	return element;
}

/*
 * Finds the radio button the arrows move to from element: the group's next (backward: previous) one in tree order that
 * can take the focus, round the ends (NULL: there is no other).
 */
static struct dom_element *
input_radio_next(
	struct page *page,
	struct dom_element *element,
	int backward)
{
	struct dom_element *other;
	struct dom_element *first;
	struct dom_element *last;
	struct dom_element *before;
	struct dom_element *after;
	struct dom_node *root;
	struct dom_node *node;
	int passed;
	int same;
	int takes;

	/* The group's other buttons in the tree: the ends of them, and those just around the element. */
	first = NULL;
	last = NULL;
	before = NULL;
	after = NULL;
	passed = 0;
	root = dom_tree_root(&element->node);
	for (node = root; node != NULL; node = input_next(node, root)) {
		if (node->type != DOM_ELEMENT)
			continue;
		other = (struct dom_element *)node;
		if (other == element) {
			passed = 1;
			continue;
		}
		same = dom_input_same_radio_group(element, other);
		if (!same)
			continue;
		takes = input_takes_focus(page, other, 1);
		if (!takes)
			continue;
		if (first == NULL)
			first = other;
		last = other;
		if (!passed)
			before = other;
		else if (after == NULL)
			after = other;
	}

	/* The neighbour, else the other end. */
	if (backward) {
		if (before != NULL)
			return before;
		return last;
	}
	if (after != NULL)
		return after;
	return first;
}

/*
 * A close request: Escape, with no Ctrl, Alt or Meta, closes what the focused
 * document's window has to close (a popover, a dialog, a CloseWatcher) rather
 * than doing its other actions.  *handled says whether there was something,
 * even when a listener kept it open.  A composition of an input method keeps
 * the key.
 */
int
page_close_key(
	struct page *page,
	const char *key,
	unsigned modifiers,
	int *handled)
{
	struct dom_document *document;
	struct dom_element *focused;
	struct bind_window *window;
	int differs;
	int error;

	/* Only a plain Escape asks. */
	*handled = 0;
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;
	differs = strcmp(key, "Escape");
	if (differs != 0)
		return 0;

	/* Escape ends what an input method composes, not what is open. */
	focused = input_focused(page);
	if (focused != NULL && focused->control != NULL && focused->control->composing)
		return 0;
	if (page->editing.composing)
		return 0;

	/* The window of the document that has the focus answers. */
	document = input_focus_document(page);
	window = page_input_window(page, &document->node);
	if (window == NULL)
		return 0;
	error = bind_close_request(window, handled);
	if (error != 0)
		return error;

	/* Succeeded: the request is answered. */
	return 0;
}

/*
 * What a key does to the radio button that has the focus: the arrows move the focus to the group's next or previous
 * button, round its ends (Left and Right turn about in right-to-left text), and click it.  A key with Ctrl, Alt or
 * Meta is left to the program.  *handled says whether the key was the button's: not when the group has no other one to
 * go to (the page then scrolls).
 */
int
page_radio_key(
	struct page *page,
	const char *key,
	unsigned modifiers,
	int *handled)
{
	struct dom_element *element;
	struct dom_element *next;
	struct css_style *style;
	int canceled;
	int changed;
	int backward;
	int sideways;
	int radio;
	int disabled;
	int shown;
	int error;

	/* A key held with Ctrl, Alt or Meta is a command. */
	*handled = 0;
	if ((modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 0;

	/* Only the four arrows move in a group. */
	sideways = 0;
	if (strcmp(key, "ArrowUp") == 0) {
		backward = 1;
	} else if (strcmp(key, "ArrowDown") == 0) {
		backward = 0;
	} else if (strcmp(key, "ArrowLeft") == 0) {
		backward = 1;
		sideways = 1;
	} else if (strcmp(key, "ArrowRight") == 0) {
		backward = 0;
		sideways = 1;
	} else {
		return 0;
	}

	/* Only an enabled radio button with the focus takes them. */
	element = page_focused_element(page);
	if (element == NULL)
		return 0;
	radio = dom_input_is_radio(element);
	if (!radio)
		return 0;
	disabled = page_input_disabled_around(&element->node);
	if (disabled)
		return 0;

	/* In right-to-left text Left goes on and Right goes back. */
	(void)page_layout_current(page);
	if (sideways) {
		style = malloc(sizeof(*style));
		if (style == NULL)
			return ENOMEM;
		error = page_computed_style(page, element, style);
		if (error == 0 && style->direction == CSS_DIRECTION_RTL)
			backward = !backward;
		free(style);
		if (error != 0 && error != ENOENT)
			return error;
	}

	/* The button to go to; none leaves the key to the page. */
	next = input_radio_next(page, element, backward);
	if (next == NULL)
		return 0;
	*handled = 1;

	/* The listeners of blur and focus may take it out, so it stays a root while they run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&next);
	if (error != 0)
		return error;

	/* The focus, with its ring, and the button in view. */
	page->focus_by_mouse = 0;
	error = input_set_focus_in(page, next->node.document, next, 1);
	if (error == 0) {
		input_reveal(page);

		/*
		 * The click, which checks it, even when a listener of the focus moved the focus on; not once a listener
		 * took the button, or its whole iframe, out of what the page shows.
		 */
		shown = input_shown_document(page, next->node.document, next);
		disabled = page_input_disabled_around(&next->node);
		if (shown && !disabled)
			error = input_press_control(page, next, &canceled, &changed);
	}
	vm_heap_remove_root(page->heap, (struct vm_cell **)&next);
	if (error != 0)
		return error;

	/* Succeeded: the key was the radio button's. */
	return 0;
}

/* Tells the window a node's events are fired in: its document's (an iframe's), or the page's. */
struct bind_window *
page_input_window(
	struct page *page,
	const struct dom_node *node)
{
	if (node != NULL && node->document != page->document && node->document != NULL && node->document->view != NULL)
		return node->document->view;
	return page->window;
}

/* Finds the small Latin letter a key stands for: its own, or for a key of a layout of other letters the one of its place (0: none). */
int
page_key_letter(
	const char *key,
	const char *code)
{
	unsigned char first;
	int same;

	/* A Latin letter, small or large. */
	first = (unsigned char)key[0];
	if (first < 0x80U) {
		if (first == '\0' || key[1] != '\0')
			return 0;
		if (first >= 'A' && first <= 'Z')
			return first - 'A' + 'a';
		return first;
	}

	/* The place, KeyA to KeyZ. */
	if (code == NULL)
		return 0;
	same = strncmp(code, "Key", 3);
	if (same != 0)
		return 0;
	if (code[3] < 'A' || code[3] > 'Z' || code[4] != '\0')
		return 0;

	/* Succeeded: the letter of the key's place. */
	return code[3] - 'A' + 'a';
}

/*
 * For a target in an iframe's document: the point's place in that document, measured from where the page shows that
 * document, the transforms on the iframe undone, so a point outside its iframe (the pointer leaving it, or captured by an
 * element in it) is placed there too.
 */
void
page_input_frame_point(
	struct page *page,
	const struct dom_node *target,
	int x,
	int y,
	struct bind_mouse *mouse)
{
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	int offset_x;
	int offset_y;
	int found;

	if (target == NULL || target->document == NULL || target->document == page->document)
		return;
	found = page_frame_tree_at(page, target->document, (layout_unit)x * LAYOUT_UNIT, (layout_unit)y * LAYOUT_UNIT, &tree, &left, &top);
	if (!found)
		return;
	offset_x = (int)layout_to_px(left);
	offset_y = (int)layout_to_px(top);
	mouse->page_x = (double)(x - offset_x);
	mouse->page_y = (double)(y - offset_y);
	mouse->client_x = mouse->page_x - layout_to_px(tree->scroll_x);
	mouse->client_y = mouse->page_y - layout_to_px(tree->scroll_y);
}

/*
 * Tells whether a node is a disabled form control or in one, in the flat tree.  A disabled fieldset is not one of
 * them: what is in it outside a control still gets the user's clicks.
 */
int
page_input_disabled_around(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* The node, then the ones around it, the host of a shadow tree and the slot of a slotted node included. */
	for (; node != NULL; node = dom_flat_parent(node)) {
		if (node->type != DOM_ELEMENT)
			continue;
		element = (const struct dom_element *)node;
		if (element->tag != DOM_TAG_FIELDSET && dom_element_disabled(element))
			return 1;
	}

	/* Succeeded: no disabled control is around it. */
	return 0;
}

/*
 * Tells whether a mouse event at a node is one at a disabled form control itself, which hears no press, release or
 * click.  An element in the control does: the event then ends below the control (the event's path stops there).
 */
int
page_input_disabled_at(
	const struct dom_node *node)
{
	const struct dom_element *element;

	/* The element, or the one a text is in. */
	while (node != NULL && node->type != DOM_ELEMENT)
		node = dom_flat_parent(node);
	if (node == NULL)
		return 0;
	element = (const struct dom_element *)node;
	if (element->tag == DOM_TAG_FIELDSET)
		return 0;

	/* Succeeded: whether that element is disabled. */
	return dom_element_disabled(element);
}

/*
 * Finds the element under a point of the document, or the root element when no box is there (deep: in the document of
 * the iframe the point is in).  *blank says the point is in the document of a blank iframe whose browsing context is
 * not made yet: nothing in it listens, and the element is the iframe, which stands for that document in its own.  A
 * press (make) makes that context first.  Returns 0, or why making it failed (ENOMEM).
 */
static int
input_element_at(
	struct page *page,
	int x,
	int y,
	int deep,
	int make,
	struct dom_node **target,
	int *blank)
{
	struct dom_node *node;
	int error;

	/* The deepest box under the point, which may be text (in an iframe's document when the point is in one); on an image map's img, the area. */
	*target = NULL;
	*blank = 0;
	node = NULL;
	if (page->laid_out && deep) {
		error = page_hit_target(page, x, y, make, &node, blank);
		if (error != 0)
			return error;
	} else if (page->laid_out) {
		node = page_hit_svg(&page->layout, layout_hit_node(&page->layout, (layout_unit)x * LAYOUT_UNIT, (layout_unit)y * LAYOUT_UNIT),
		    (layout_unit)x * LAYOUT_UNIT, (layout_unit)y * LAYOUT_UNIT);
		node = page_hit_list_box(&page->layout, node, (layout_unit)x * LAYOUT_UNIT, (layout_unit)y * LAYOUT_UNIT);
		node = page_hit_image_map(&page->layout, node, (layout_unit)x * LAYOUT_UNIT, (layout_unit)y * LAYOUT_UNIT);
	}

	/* Text's element is its parent in the flat tree. */
	while (node != NULL && node->type != DOM_ELEMENT)
		node = dom_flat_parent(node);

	/* Nothing under the point is the root element. */
	if (node == NULL) {
		for (node = page->document->node.first_child; node != NULL; node = node->next) {
			if (node->type == DOM_ELEMENT)
				break;
		}
	}

	/* The element. */
	*target = node;
	return 0;
}

/* Finds the element under a point of the document, or the root element when no box is there; NULL in a blank document whose context is not made yet (input_element_at, which makes no context). */
struct dom_node *
page_input_element_at(
	struct page *page,
	int x,
	int y,
	int deep)
{
	struct dom_node *node;
	int blank;

	(void)input_element_at(page, x, y, deep, 0, &node, &blank);
	if (blank)
		return NULL;
	return node;
}

/* Finds the element under a point of the document, in the document of the iframe it is in, as input_element_at does (make: a press, which makes a blank document's context). */
int
page_input_target_at(
	struct page *page,
	int x,
	int y,
	int make,
	struct dom_node **target,
	int *blank)
{
	return input_element_at(page, x, y, 1, make, target, blank);
}

/*
 * Finds the element under a point within one shown document without entering
 * its child iframes.
 *
 * When the point lies outside an iframe's viewport box, or no box covers it,
 * the document's root element is returned instead.
 */
struct dom_node *
page_input_target_in_document(
	struct page *page,
	struct dom_document *document,
	int x,
	int y)
{
	struct layout_tree *tree;
	struct dom_node *node;
	layout_unit px;
	layout_unit py;
	layout_unit left;
	layout_unit top;
	layout_unit doc_x;
	layout_unit doc_y;
	layout_unit client_x;
	layout_unit client_y;
	int found;
	int inside;

	/* A missing document has no target element. */
	if (document == NULL)
		return NULL;

	/* Resolves the document's layout tree and maps the point into its coordinates. */
	node = NULL;
	px = (layout_unit)x * LAYOUT_UNIT;
	py = (layout_unit)y * LAYOUT_UNIT;
	found = page_frame_tree_at(page, document, px, py, &tree, &left, &top);
	if (found) {
		doc_x = px - left;
		doc_y = py - top;
		inside = 1;

		/* Outside an iframe's viewport box, scrolled overflow content is not hit. */
		if (document != page->document) {
			client_x = doc_x - tree->scroll_x;
			client_y = doc_y - tree->scroll_y;
			if (client_x < 0 ||
			    client_y < 0 ||
			    client_x >= tree->viewport_width ||
			    client_y >= tree->viewport_height)
				inside = 0;
		}

		/* Hit-tests within this document's layout without descending into child iframes. */
		if (inside) {
			node = layout_hit_node(tree, doc_x, doc_y);
			node = page_hit_svg(tree, node, doc_x, doc_y);
			node = page_hit_list_box(tree, node, doc_x, doc_y);
			node = page_hit_image_map(tree, node, doc_x, doc_y);
		}
	}

	/* Text nodes target their enclosing element in the flat tree. */
	while (node != NULL && node->type != DOM_ELEMENT)
		node = dom_flat_parent(node);

	/* Outside the document's box or over no box, falls back to the root element. */
	if (node == NULL) {
		for (node = document->node.first_child; node != NULL; node = node->next) {
			if (node->type == DOM_ELEMENT)
				break;
		}
	}

	/* Succeeded: reports the target element in the document. */
	return node;
}

/*
 * Tells whether a key belongs to a shortcut: it is pressed with Control, Alt
 * or Meta held, or it is one of those keys itself (the seat tells the
 * modifiers after the key, so its own press comes without them).
 */
static int
input_key_chord(
	const struct bind_key *key)
{
	static const char *const names[] = { "Control", "Alt", "Meta", NULL };
	size_t at;
	int differs;

	/* One of the modifiers held. */
	if ((key->modifiers & (BIND_MOD_CTRL | BIND_MOD_ALT | BIND_MOD_META)) != 0U)
		return 1;

	/* One of the modifier keys itself. */
	for (at = 0; names[at] != NULL; at++) {
		differs = strcmp(key->key, names[at]);
		if (differs == 0)
			return 1;
	}

	/* Succeeded: a key of its own. */
	return 0;
}

/* Finds where the keys go: the focused element, or the body, or the root element. */
static struct dom_node *
input_key_target(
	struct page *page)
{
	struct dom_document *document;
	struct dom_element *focused;
	struct dom_element *body;
	struct dom_node *root;

	/* The focused element. */
	focused = input_focused(page);
	if (focused != NULL)
		return &focused->node;

	/* The body of the document that has the focus. */
	document = input_focus_document(page);
	body = page_document_body(document);
	if (body != NULL)
		return &body->node;

	/* A document without a body: the root element. */
	for (root = document->node.first_child; root != NULL; root = root->next) {
		if (root->type == DOM_ELEMENT)
			return root;
	}

	/* A document without one has nothing to take the keys. */
	return NULL;
}

/*
 * Tells whether an element shows its ring whatever moved the focus there: a select, an editing host, or a control that
 * takes text (a text field of any type, a textarea; not a color or a file picker).
 */
static int
input_ring_always(
	const struct dom_element *element)
{
	int kind;
	int picker;
	int host;
	int select;

	/* A select, its list box too. */
	select = dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_SELECT);
	if (select)
		return 1;

	/* An element made editable. */
	host = dom_element_editing_host(element);
	if (host)
		return 1;

	/* A control that takes text. */
	kind = dom_control_kind(element);
	if (kind != DOM_CONTROL_TEXT && kind != DOM_CONTROL_PASSWORD && kind != DOM_CONTROL_TEXTAREA)
		return 0;
	picker = input_picker(element);
	if (picker)
		return 0;

	/* Succeeded: it takes text. */
	return 1;
}

/* Reports whether descendant is ancestor or lies inside ancestor across shadow boundaries. */
static int
input_node_in_subtree(
	const struct dom_node *descendant,
	const struct dom_node *ancestor)
{
	const struct dom_node *walk;
	struct dom_element *host;

	/* Walks parent links and shadow-root hosts up to the root. */
	walk = descendant;
	while (walk != NULL) {
		if (walk == ancestor)
			return 1;
		if (walk->parent != NULL) {
			walk = walk->parent;
		} else {
			host = dom_shadow_host((struct dom_node *)walk);
			walk = host != NULL ? &host->node : NULL;
		}
	}

	/* Reports that descendant is outside ancestor's subtree. */
	return 0;
}

/*
 * Reports the focused element, forgetting one that a script took out of
 * the document (it can no longer have the focus).
 */
static struct dom_element *
input_focused(
	struct page *page)
{
	struct dom_document *document;
	int connected;

	/* The document that has the focus (the page's own when the one that had it is no longer shown). */
	document = input_focus_document(page);

	/* Nothing focused. */
	if (page->focused == NULL)
		return NULL;

	/* An element out of that document loses the focus without events. */
	connected = page->focused->node.document == document && dom_is_connected(&page->focused->node);
	if (!connected) {
		page_compose_end(page, page->focused);
		page->focused = NULL;
		page->focus_visible = 0;
		page->space_armed = 0;
		page->focus_generation++;
		return NULL;
	}

	/* The element. */
	return page->focused;
}

/* The focused element while the page still shows it, NULL otherwise; changes nothing. */
static struct dom_element *
input_focus_held(
	struct page *page)
{
	struct dom_document *document;
	int shown;

	/* Nothing focused. */
	if (page->focused == NULL)
		return NULL;

	/* An element of the document that has the focus, which the page shows and it is still in. */
	document = page->focus_document;
	if (document == NULL)
		document = page->document;
	if (page->focused->node.document != document)
		return NULL;
	shown = input_shown_document(page, document, page->focused);
	if (!shown)
		return NULL;

	/* Succeeded: the element the focus is at. */
	return page->focused;
}

/* Gives the elements the states of the focus as it is now (page_focus_set). */
static void
input_focus_states(
	struct page *page)
{
	struct dom_element *focused;
	struct dom_element *coming;
	struct dom_document *told;
	int connected;
	int remote;
	int summary;
	int whole;
	int visible;

	/* The focused element, while the view has its program's focus. */
	focused = NULL;
	if (page->window_focused)
		focused = input_focus_held(page);

	/* While none has it, the one the focus is on its way to. */
	coming = NULL;
	if (page->window_focused && focused == NULL && page->focus_coming != NULL) {
		connected = dom_is_connected(&page->focus_coming->node);
		if (connected)
			coming = page->focus_coming;
	}

	/* The element has the focus, and shows it where its ring shows. */
	whole = 0;
	visible = 0;
	if (focused != NULL) {
		whole = 1;
		visible = page->focus_visible;
	}

	/* An iframe of another agent is only around the focus, and not even that when the frame took it itself. */
	remote = input_shows_remote(focused);
	if (remote) {
		whole = 0;
		visible = 0;
		if (page->focus_quiet)
			focused = NULL;
	}

	/* A details focused for the summary it shows in place of one is only around the focus too. */
	if (focused != NULL) {
		summary = input_made_summary_only(page, focused);
		if (summary) {
			whole = 0;
			visible = 0;
		}
	}
	page_focus_set(page, focused, whole, visible, coming);

	/* What the states were made of, noted after they were written (an iframe's document counts them in its generation). */
	page->focus_told = page->focus_generation;
	told = page->document;
	if (page->focused != NULL)
		told = page->focused->node.document;
	page->focus_told_tree = told->generation;
}

/*
 * Finds the document whose window has the focus: the page's own, or the one
 * of its iframes of the same agent that has it while the page still shows
 * it (one no longer shown gives the focus back to the page's own document,
 * without events, and its focused element loses it).
 */
static struct dom_document *
input_focus_document(
	struct page *page)
{
	int shown;

	/* The page's own document. */
	if (page->focus_document == NULL || page->focus_document == page->document)
		return page->document;

	/* A document the page still shows. */
	(void)page_frame_owner(page, page->focus_document, &shown);
	if (shown)
		return page->focus_document;

	/* One that is gone takes its focused element with it. */
	if (page->focused != NULL) {
		page_compose_end(page, page->focused);
		page->focused = NULL;
		page->focus_visible = 0;
		page->space_armed = 0;
	}
	page->focus_document = NULL;
	page->focus_generation++;
	return page->document;
}

/*
 * Does what a window's focus() asks: the window's document, which the page
 * shows, has the focus, and the element focused in it already keeps it.
 */
static int
input_focus_window(
	struct page *page,
	struct dom_document *document)
{
	struct dom_element *focused;
	int error;

	/* A frame of another agent takes the focus from the other frames first (nothing when it has it). */
	if (page->focus_claim != NULL)
		page->focus_claim(page->focus_claim_context);

	/* The document that has the focus keeps it, unless it is in the frame of another agent one of its iframes shows. */
	focused = input_focused(page);
	if (input_focus_document(page) == document && !input_shows_remote(focused))
		return 0;

	/* The document gets it, with no element of it. */
	error = input_set_focus_in(page, document, NULL, 0);
	if (error != 0)
		return error;

	/* Succeeded: the keys go to the document. */
	return 0;
}

/*
 * Moves the focus to an element (NULL for none) of the document that has
 * it, or the element's own (input_set_focus_in).
 */
static int
input_set_focus(
	struct page *page,
	struct dom_element *element,
	int visible)
{
	struct dom_document *document;

	/* The element's document, or the one that has the focus. */
	document = input_focus_document(page);
	if (element != NULL)
		document = element->node.document;
	return input_set_focus_in(page, document, element, visible);
}

/*
 * Moves the focus to an element of a document the page shows, or to the
 * document itself (element NULL; its body gets the keys), with its ring
 * when visible says so (the rules of :focus-visible): the old element gets blur and
 * focusout (change first, when the user edited it), the new one focus and focusin, each in its own document's
 * window (relatedTarget only within one document).  An iframe that shows a
 * frame of another agent gets it quietly (input_set_focus_as).
 */
static int
input_set_focus_in(
	struct page *page,
	struct dom_document *document,
	struct dom_element *element,
	int visible)
{
	/* The frame's focus is not the iframe's own. */
	if (input_shows_remote(element))
		return input_set_focus_as(page, document, element, 0, 1, 0);
	return input_set_focus_as(page, document, element, visible, 0, 0);
}

/* Tells whether an element (NULL: none) is an iframe that shows a frame of another agent. */
static int
input_shows_remote(
	const struct dom_element *element)
{
	return element != NULL && element->frame_remote != NULL && dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_IFRAME);
}

/*
 * Moves the focus as input_set_focus_in does; quiet: to an iframe whose frame
 * of another agent has the focus, which hears neither that it got it nor,
 * later, that it lost it.  The window of a document whose iframe's frame has
 * the focus has lost it, and gets it back when the focus leaves the iframe.
 * tabbed: Tab reached the new element, whose text is selected before it
 * hears of the focus (page_text_enter), so what its listeners do stays.
 */
static int
input_set_focus_as(
	struct page *page,
	struct dom_document *document,
	struct dom_element *element,
	int visible,
	int quiet,
	int tabbed)
{
	int error;

	/* The move, which may stop at several places. */
	error = input_move_focus(page, document, element, visible, quiet, tabbed);

	/* Wherever it stopped, the states of the focus are the ones of where the focus is. */
	page->focus_coming = NULL;
	input_focus_states(page);
	if (error != 0)
		return error;

	/* Succeeded: the focus moved as far as it could. */
	return 0;
}

/* The move of input_set_focus_as, which gives the states of the focus on the way. */
static int
input_move_focus(
	struct page *page,
	struct dom_document *document,
	struct dom_element *element,
	int visible,
	int quiet,
	int tabbed)
{
	struct dom_document *old_document;
	struct dom_element *old;
	struct dom_node *related;
	int away;
	int remote;
	int hushed;
	int blocked;
	int radio;
	struct dom_control *control;
	long order;
	int error;

	/* The one that lost the focus with a frame hears of it first, and may take the new one away. */
	if (page->focus_dropped != NULL) {
		error = input_focus_dropped(page);
		if (error != 0)
			return error;
		if (!input_shown_document(page, document, element))
			return 0;
	}

	/* The same element of the same document keeps the focus; its ring may come, but once it shows it stays. */
	old = input_focused(page);
	old_document = input_focus_document(page);
	if (old == element && old_document == document) {
		/* The ring's change is painted with the next generation. */
		if (element != NULL && visible && !page->focus_visible) {
			page->focus_visible = 1;
			page->focus_generation++;
		}

		/* The focus stays where it was. */
		return 0;
	}

	/* Suggestions are for the input that has the focus. */
	page_suggest_forget(page, old);

	/* An open picker closes when its select or input loses the focus; a calendar's change may move the focus. */
	if (old != NULL && old == page->picker.owner) {
		(void)page_picker_close(page, 0);
		old = input_focused(page);
		old_document = input_focus_document(page);
		if (old == element && old_document == document)
			return 0;
	}

	/* The last press was elsewhere. */
	page->press_fixed = 0;

	/* In a frame of another agent, the frame takes the focus first (its window hears of it), unless it has it. */
	if (page->focus_claim != NULL && (element != NULL || document != old_document)) {
		page->focus_claim(page->focus_claim_context);
		old = input_focused(page);
	}

	/*
	 * What an input method was composing in the old element goes into its
	 * value before the focus leaves it, as a click in it would put it (the
	 * page hears of the edit).  A listener may move the focus itself: it is
	 * the element that has it then that loses it, and a move to where the
	 * focus is already is over.
	 */
	error = page_compose_commit(page, old);
	if (error != 0)
		return error;
	old = input_focused(page);
	old_document = input_focus_document(page);
	if (old == element && old_document == document)
		return 0;

	/* So does what was typed into the fields of a date input. */
	error = page_datetime_leave(page, old);
	if (error != 0)
		return error;
	old = input_focused(page);
	old_document = input_focus_document(page);
	if (old == element && old_document == document)
		return 0;

	/*
	 * Nothing has the focus while the old element hears that it lost it (a
	 * listener that asks finds the body, as in Chromium); the generation
	 * paints the ring where it now is, and the session's change starts the
	 * program's input method again for the new element.
	 */
	away = input_shows_remote(old);
	remote = input_shows_remote(element);
	hushed = away && page->focus_quiet;
	page->focused = NULL;
	page->focus_visible = 0;
	page->focus_ring_off = 0;
	page->focus_enter = 0;
	input_space_disarm(page);
	page->focus_generation++;
	page->document->compose_session++;

	/* Closes any open undo step so edits after returning focus do not join earlier ones. */
	if (old != NULL && old->control != NULL)
		old->control->undo_open = 0;

	/* What was typed at a select is not carried to the next one. */
	page->select_typed_length = 0;

	/* The old element is no longer focused while it hears of it; the elements around it and the new one stay within the focus. */
	page->focus_coming = element;
	input_focus_states(page);

	/* The focus comes back from a frame of another agent: the window has it again before the elements hear of it. */
	if (away && !remote && page->window_focused) {
		error = input_window_focus_event(page, document, "focus");
		if (error != 0)
			return error;
		if (page->focused != NULL || input_focus_document(page) != old_document || !input_shown_document(page, document, element))
			return 0;
	}

	/* The old element: change for what the user typed, blur, then focusout, while the view has its program's focus (page_window_focus told it otherwise). */
	if (old != NULL && !hushed && page->window_focused) {
		related = NULL;
		if (element != NULL && !quiet && element->node.document == old->node.document)
			related = &element->node;
		error = page_edit_commit(page, old);
		if (error != 0)
			return error;
		error = bind_fire_focus_event(page_input_window(page, &old->node), &old->node, "blur", 0, related);
		if (error != 0)
			return error;

		/* A listener of change or blur that moved the focus itself, or took the new element or its document away or made it unfocusable, ends this move (focusout then tells of no new element). */
		blocked = page->focused != NULL || input_focus_document(page) != old_document;
		if (!input_shown_document(page, document, element))
			blocked = 1;
		else if (element != NULL && !remote && !input_focusable(page, element, &order))
			blocked = 1;
		error = bind_fire_focus_event(page_input_window(page, &old->node), &old->node, "focusout", 1, blocked ? NULL : related);
		if (error != 0)
			return error;
		if (blocked || page->focused != NULL || input_focus_document(page) != old_document)
			return 0;
		if (!input_shown_document(page, document, element))
			return 0;
		if (element != NULL && !remote && !input_focusable(page, element, &order))
			return 0;
	}

	/* The content the element is in is shown, if it was skipped. */
	if (element != NULL)
		page_auto_reveal(page, &element->node);

	/* The document has the focus now (its body gets the keys while no element of it does). */
	if (document != old_document) {
		page->focus_document = document == page->document ? NULL : document;
		page->focus_generation++;
	}

	/* An iframe whose frame of another agent gets the focus is its document's active element from now, which a listener of the window's blur finds. */
	if (remote) {
		page->focused = element;
		page->tab_from = &element->node;
		page->tab_from_prev = NULL;
		page->tab_from_gap = 0;
		page->focus_quiet = quiet;
		page->focus_generation++;
		input_focus_states(page);
	}

	/*
	 * The old document's window loses the focus (unless a frame of another agent had it), then the new one's gains it (unless
	 * one gets it, or gave it back above); a listener that moved the focus, or took the document or element away, ends the move.
	 */
	if (page->window_focused && !away && (document != old_document || remote)) {
		error = input_window_focus_event(page, old_document, "blur");
		if (error != 0)
			return error;
		if (page->focused != (remote ? element : NULL) || input_focus_document(page) != document || !input_shown_document(page, document, element))
			return 0;
		if (!remote) {
			error = input_window_focus_event(page, document, "focus");
			if (error != 0)
				return error;
			if (page->focused != NULL || input_focus_document(page) != document || !input_shown_document(page, document, element))
				return 0;
		}
	}

	/* No new element hears nothing more. */
	if (element == NULL)
		return 0;

	/* A radio button keeps the number of the last time it had the focus (input_radio_stops). */
	radio = dom_input_is_radio(element);
	if (radio) {
		control = dom_control_of(element);
		if (control != NULL) {
			page->radio_entered++;
			control->radio_entered = page->radio_entered;
		}
	}

	/* The new element has the focus and becomes the sequential navigation starting point. */
	page->focused = element;
	page->tab_from = &element->node;
	page->tab_from_prev = NULL;
	page->tab_from_gap = 0;
	page->focus_visible = visible;
	page->focus_quiet = quiet;
	page->focus_generation++;
	page->focus_coming = NULL;
	input_focus_states(page);

	/* A date input starts at its first field. */
	page_datetime_enter(page, element, 0);

	/* A text field reached with Tab has its text selected; a textarea keeps its own selection.  No listener runs here. */
	if (tabbed) {
		error = page_text_enter(page);
		if (error != 0)
			return error;
	}

	/* The new one: focus, then focusin. */
	if (page->window_focused && !quiet) {
		related = NULL;
		if (old != NULL && !hushed && old->node.document == element->node.document)
			related = &old->node;
		error = bind_selection_focused(page_input_window(page, &element->node), &element->node);
		if (error != 0)
			return error;
		error = bind_fire_focus_event(page_input_window(page, &element->node), &element->node, "focus", 0, related);
		if (error != 0)
			return error;
		error = bind_fire_focus_event(page_input_window(page, &element->node), &element->node, "focusin", 1, related);
		if (error != 0)
			return error;
	}

	/* Succeeded: the focus moved. */
	return 0;
}

/*
 * Fires blur or focus (a plain Event that does not bubble, as Chromium's) at
 * the window of a document the page shows, when the document that has the
 * focus changes.
 */
static int
input_window_focus_event(
	struct page *page,
	struct dom_document *document,
	const char *type)
{
	struct bind_window *window;
	int canceled;

	/* A document no longer shown (its window gone) hears nothing; the page's own window, or the frame's, does (a page just made has none yet). */
	window = page_input_window(page, &document->node);
	if (window == NULL || !input_shown_document(page, document, NULL))
		return 0;
	return bind_fire_event(window, NULL, type, 0, &canceled);
}

/* Tells whether an element can be focused (input_focusable_kind) and is not inert, and its place in the focus order (*order). */
static int
input_focusable(
	struct page *page,
	const struct dom_element *element,
	long *order)
{
	int focusable;
	int inert;

	/* What its kind allows (asked first: most elements are no candidate, and the walk up is not made for them). */
	focusable = input_focusable_kind(page, element, order);
	if (!focusable)
		return 0;

	/* An inert element, by its attribute or by what blocks the document, has no focus. */
	inert = dom_element_inert(element);
	if (inert)
		return 0;

	/* Succeeded: it can be focused. */
	return 1;
}

/*
 * Tells whether an element can be focused, and its place in the sequential
 * focus order (*order: its tabindex, or 0 without one; negative keeps it
 * out of the order).  A disabled button, input, select or textarea (by itself
 * or a fieldset) never is.  A tabindex makes any other element focusable; without one,
 * an HTML link or area with an href, an iframe, a details element's
 * summary (or the details, for the summary it shows when it has none),
 * a button, a select, a textarea and an input that is not hidden,
 * an editing host, a dialog
 * (out of the order), and an SVG link with an href or an xlink:href can be.
 * Whether it is drawn is asked apart (input_rendered), and whether it is
 * inert in input_focusable.
 */
static int
input_focusable_kind(
	struct page *page,
	const struct dom_element *element,
	long *order)
{
	struct dom_attribute *attribute;
	long value;
	int tabindex;
	int present;
	int hidden;

	/* A shadow host that delegates the focus never has it itself (input_area finds what takes it). */
	*order = 0;
	if (input_delegates_focus(element))
		return 0;

	/* A disabled form-associated custom element takes no focus, whatever its tabindex says. */
	if ((element->node.flags & DOM_NODE_FORM_CUSTOM) != 0U) {
		present = bind_element_disabled((struct dom_element *)element);
		if (present)
			return 0;
	}

	/* A disabled form control (by itself or a fieldset) takes no focus, whatever its tabindex says. */
	if (element->ns == DOM_NS_HTML &&
	    (element->tag == DOM_TAG_BUTTON ||
	     element->tag == DOM_TAG_INPUT ||
	     element->tag == DOM_TAG_SELECT ||
	     element->tag == DOM_TAG_TEXTAREA)) {
		present = bind_element_disabled((struct dom_element *)element);
		if (present)
			return 0;
	}

	/* A tabindex that is a number decides. */
	tabindex = input_tabindex(page, element, &value);
	if (tabindex == INPUT_TABINDEX_SET) {
		*order = value;
		return 1;
	}

	/* An SVG link with its target. */
	if (element->ns == DOM_NS_SVG) {
		present = input_svg_link(page, element, &attribute);
		return present;
	}

	/* Otherwise only HTML elements are focusable by their kind. */
	if (element->ns != DOM_NS_HTML)
		return 0;

	/* A link or an image map's area with an href. */
	if (element->tag == DOM_TAG_A || element->tag == DOM_TAG_AREA) {
		present = input_has_attribute(page, element, "href", &attribute);
		return present;
	}

	/* An <audio> or <video> with controls is focusable in the sequential focus order. */
	if (element->tag == DOM_TAG_AUDIO || element->tag == DOM_TAG_VIDEO) {
		present = input_has_attribute(page, element, "controls", &attribute);
		return present;
	}

	/* An iframe or a PDF's viewer (page_focus_move goes into its document), and the summary that opens its details. */
	if (page_frame_holds(element))
		return 1;
	if (element->tag == DOM_TAG_SUMMARY)
		return input_details_summary(element);

	/* A details without a summary child, for the summary it shows in its place (a press elsewhere in it does not focus it). */
	if (element->tag == DOM_TAG_DETAILS && input_made_summary(element))
		return 1;

	/* A dialog, out of the sequential order (focus(), a press, and the focus a dialog takes when shown; a closed one is not drawn). */
	if (element->tag == DOM_TAG_DIALOG) {
		*order = -1;
		return 1;
	}

	/* An element that is not a form control can be focused as an editing host. */
	if (element->tag != DOM_TAG_BUTTON &&
	    element->tag != DOM_TAG_INPUT &&
	    element->tag != DOM_TAG_SELECT &&
	    element->tag != DOM_TAG_TEXTAREA)
		return dom_element_editing_host(element);

	/* An input of the hidden type is never focused. */
	if (element->tag == DOM_TAG_INPUT) {
		present = input_has_attribute(page, element, "type", &attribute);
		if (present) {
			hidden = input_equal_folded(attribute->value, "hidden");
			if (hidden)
				return 0;
		}
	}

	/* The control can be focused. */
	return 1;
}

/* Tells whether an element is an SVG a with a target (href, or else xlink:href), and finds the attribute. */
static int
input_svg_link(
	struct page *page,
	const struct dom_element *element,
	struct dom_attribute **attribute)
{
	struct vm_string *atom;
	int present;

	/* Only SVG's a element. */
	*attribute = NULL;
	if (element->ns != DOM_NS_SVG || !vm_string_equal_ascii(element->local_name, "a"))
		return 0;

	/* SVG 2's href first. */
	present = input_has_attribute(page, element, "href", attribute);
	if (present)
		return 1;

	/* Then the XLink one; without memory, none is found. */
	atom = vm_atom_from_ascii(page->heap, "href");
	if (atom == NULL)
		return 0;
	*attribute = dom_element_find_attribute(element, DOM_NS_XLINK, atom);
	if (*attribute == NULL)
		return 0;

	/* The link has its target. */
	return 1;
}

/* Tells whether an element is the summary of its details: the first HTML summary child of an HTML details. */
static int
input_details_summary(
	const struct dom_element *element)
{
	const struct dom_node *parent;
	const struct dom_node *child;
	int is_details;
	int is_summary;

	/* An HTML details parent. */
	parent = element->node.parent;
	is_details = parent != NULL && dom_element_is(parent, DOM_NS_HTML, DOM_TAG_DETAILS);
	if (!is_details)
		return 0;

	/* Its first summary child. */
	for (child = parent->first_child; child != NULL; child = child->next) {
		is_summary = dom_element_is(child, DOM_NS_HTML, DOM_TAG_SUMMARY);
		if (is_summary)
			return child == &element->node;
	}

	/* None (not reached: the element is one). */
	return 0;
}

/* Tells whether an element is an HTML details with no HTML summary child, which shows a summary of its own in its place. */
static int
input_made_summary(
	const struct dom_element *element)
{
	const struct dom_node *child;

	if (!dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_DETAILS))
		return 0;
	for (child = element->node.first_child; child != NULL; child = child->next) {
		if (dom_element_is(child, DOM_NS_HTML, DOM_TAG_SUMMARY))
			return 0;
	}
	return 1;
}

/*
 * Tells whether an element can be focused only for the summary a details shows in place of one it lacks (it has no
 * tabindex): Tab and a press on that summary focus it, focus() and a press elsewhere in it do not.
 */
static int
input_made_summary_only(
	struct page *page,
	const struct dom_element *element)
{
	long value;

	if (!input_made_summary(element))
		return 0;
	return input_tabindex(page, element, &value) != INPUT_TABINDEX_SET;
}

/*
 * Finds the summary a key at a node opens or closes its details with: the
 * nearest element around the node with an activation of its own, when it
 * is the summary of a details.  NULL for none.
 */
static struct dom_element *
input_summary_of(
	struct dom_node *node)
{
	struct dom_element *activator;

	activator = bind_click_activator(node);
	if (activator == NULL || !dom_element_is(&activator->node, DOM_NS_HTML, DOM_TAG_SUMMARY))
		return NULL;
	return activator;
}

/*
 * Activates a summary from the keyboard: it gets a click with no place
 * and, unless the click is canceled, opens or closes its details.  A
 * details for the summary it shows in place of one it lacks gets the
 * click itself, and opens or closes unless the listeners gave it a summary.
 */
static int
input_activate_summary(
	struct page *page,
	struct dom_element *summary)
{
	struct bind_mouse mouse;
	int canceled;
	int handled;
	int error;

	/* The summary, held while the click's listeners run. */
	error = vm_heap_add_root(page->heap, (struct vm_cell **)&summary);
	if (error != 0)
		return error;

	/* The click, from the keyboard; then the details opens or closes (when the summary is still its details' first). */
	memset(&mouse, 0, sizeof(mouse));
	error = bind_fire_pointer_event(page_input_window(page, &summary->node), &summary->node, "click", BIND_EVENT_BUBBLES | BIND_EVENT_CANCELABLE | BIND_EVENT_COMPOSED, &mouse, NULL, NULL, &canceled);
	if (error == 0 && !canceled && dom_element_is(&summary->node, DOM_NS_HTML, DOM_TAG_DETAILS))
		error = bind_click_made_summary(page_input_window(page, &summary->node), summary);
	else if (error == 0 && !canceled)
		error = bind_click_activate(page_input_window(page, &summary->node), summary, &mouse, &handled);
	vm_heap_remove_root(page->heap, (struct vm_cell **)&summary);
	return error;
}

/*
 * Reads an element's tabindex as the HTML standard parses an integer:
 * spaces, an optional sign and digits, whatever follows them.  Returns
 * INPUT_TABINDEX_SET with the value, or INPUT_TABINDEX_NONE for no
 * tabindex, one that is not a number, or one out of a long's range (as
 * WebIDL's long: -2147483648 to 2147483647).
 */
static int
input_tabindex(
	struct page *page,
	const struct dom_element *element,
	long *value)
{
	struct dom_attribute *attribute;
	const struct vm_string *text;
	uint16_t character;
	size_t index;
	int64_t number;
	int negative;
	int digits;
	int present;

	/* The attribute. */
	*value = 0;
	present = input_has_attribute(page, element, "tabindex", &attribute);
	if (!present)
		return INPUT_TABINDEX_NONE;
	text = attribute->value;

	/* The leading spaces (the standard's ASCII whitespace). */
	for (index = 0; index < text->length; index++) {
		character = vm_string_at(text, index);
		if (character != ' ' && character != '\t' && character != '\n' && character != '\f' && character != '\r')
			break;
	}

	/* The sign. */
	negative = 0;
	if (index < text->length && vm_string_at(text, index) == '-') {
		negative = 1;
		index++;
	} else if (index < text->length && vm_string_at(text, index) == '+') {
		index++;
	}

	/* The digits, as far as they go (past the range the value stops growing, and is refused below). */
	number = 0;
	digits = 0;
	for (; index < text->length; index++) {
		character = vm_string_at(text, index);
		if (character < '0' || character > '9')
			break;
		if (number <= INT64_C(2147483648))
			number = number * 10 + (int64_t)(character - '0');
		digits++;
	}

	/* No digit is no number, and one out of the range is none either. */
	if (digits == 0)
		return INPUT_TABINDEX_NONE;
	if (number > INT64_C(2147483648) || (!negative && number > INT64_C(2147483647)))
		return INPUT_TABINDEX_NONE;

	/* Succeeded: the number, with its sign. */
	*value = (long)(negative ? -number : number);
	return INPUT_TABINDEX_SET;
}

/* Tells whether an element has an attribute (by its name in lower case), and finds it. */
static int
input_has_attribute(
	struct page *page,
	const struct dom_element *element,
	const char *name,
	struct dom_attribute **attribute)
{
	struct vm_string *atom;

	/* The name as the atom the elements keep; without memory, no attribute is found. */
	*attribute = NULL;
	atom = vm_atom_from_ascii(page->heap, name);
	if (atom == NULL)
		return 0;

	/* The attribute. */
	*attribute = dom_element_find_attribute(element, DOM_NS_NONE, atom);
	if (*attribute == NULL)
		return 0;

	/* The element has it. */
	return 1;
}

/* Tells whether a string is an ASCII word in any case (the word is in lower case). */
static int
input_equal_folded(
	const struct vm_string *string,
	const char *ascii)
{
	const unsigned char *latin1;
	unsigned char character;
	size_t length;
	size_t index;

	/* The lengths must agree, and the word is never of wide characters. */
	length = strlen(ascii);
	if (string->length != length)
		return 0;
	if ((string->flags & VM_STRING_WIDE) != 0U)
		return 0;

	/* Each character, folded to lower case. */
	latin1 = vm_string_latin1(string);
	for (index = 0; index < length; index++) {
		character = latin1[index];
		if (character >= 'A' && character <= 'Z')
			character = (unsigned char)(character - 'A' + 'a');
		if (character != (unsigned char)ascii[index])
			return 0;
	}

	/* The same word. */
	return 1;
}

/* Tells whether an element is a color or a file input, whose activation is to show a picker (Enter does not submit from one). */
static int
input_picker(
	const struct dom_element *element)
{
	struct vm_string *type;

	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_INPUT)
		return 0;
	type = dom_attribute_ascii(element, "type");
	if (type == NULL)
		return 0;
	return input_equal_folded(type, "color") || input_equal_folded(type, "file");
}

/* Tells whether a string's tokens (between ASCII spaces) hold a word, in any ASCII case (the word is in lower case). */
static int
input_has_token(
	const struct vm_string *string,
	const char *token)
{
	const unsigned char *latin1;
	unsigned char character;
	size_t length;
	size_t start;
	size_t index;
	size_t end;

	/* Tokens are ASCII; a string of wide characters is not read. */
	if ((string->flags & VM_STRING_WIDE) != 0U)
		return 0;
	latin1 = vm_string_latin1(string);
	length = strlen(token);

	/* Each token. */
	start = 0;
	while (start < string->length) {
		/* Its spaces before it. */
		if (latin1[start] == ' ' || latin1[start] == '\t' || latin1[start] == '\n' || latin1[start] == '\f' || latin1[start] == '\r') {
			start++;
			continue;
		}

		/* Its end. */
		end = start;
		while (end < string->length && latin1[end] != ' ' && latin1[end] != '\t' && latin1[end] != '\n' && latin1[end] != '\f' && latin1[end] != '\r')
			end++;

		/* The word, compared folded. */
		if (end - start == length) {
			for (index = 0; index < length; index++) {
				character = latin1[start + index];
				if (character >= 'A' && character <= 'Z')
					character = (unsigned char)(character - 'A' + 'a');
				if (character != (unsigned char)token[index])
					break;
			}

			/* The whole word. */
			if (index == length)
				return 1;
		}

		/* The next token. */
		start = end;
	}

	/* Not held. */
	return 0;
}

/*
 * Tells whether a document is still one the page shows, and an element (if
 * any) still in it: what a move of the focus there needs.
 */
static int
input_shown_document(
	struct page *page,
	const struct dom_document *document,
	const struct dom_element *element)
{
	int shown;

	/* The document, shown by the page. */
	(void)page_frame_owner(page, document, &shown);
	if (!shown)
		return 0;

	/* The element in it. */
	if (element != NULL && (element->node.document != document || !dom_is_connected(&element->node)))
		return 0;
	return 1;
}

/*
 * Tells whether a node of the page's document, or of one its iframes show,
 * is drawn (input_rendered, in the layout its document was last laid out
 * in): 1 or 0, or -1 when its document has no layout (an iframe's not
 * painted yet), which cannot tell.
 */
static int
input_shown(
	struct page *page,
	const struct dom_node *node)
{
	struct layout_tree *tree;
	layout_unit left;
	layout_unit top;
	int found;

	/* The layout of the node's document. */
	found = page_frame_tree(page, node->document, &tree, &left, &top);
	if (!found)
		return -1;
	return input_rendered(page, tree, node);
}

/*
 * Tells whether an element in an iframe's document is drawn in that document's
 * current layout, laying out the frame rather than reading its last painted tree.
 */
static int
input_frame_shown(
	struct page *page,
	struct dom_element *element)
{
	struct page_child_tree *record;
	const struct layout_box *layout_box;
	const struct dom_node *drawn;
	struct bind_box box;
	int found;

	/* Lays out the frame's document and checks whether the element generates a box. */
	drawn = input_box_node(element);
	found = page_node_box(page, (struct dom_node *)drawn, &box);
	if (!found)
		return 0;

	/* Finds the frame layout just updated to inspect the box's visibility. */
	record = page_child_tree_find(page, element->node.document);
	if (record == NULL || !record->on)
		return 1;

	/* Rejects elements hidden by visibility: hidden or collapse. */
	layout_box = layout_box_of(&record->tree, drawn);
	if (layout_box != NULL && layout_box->style->visibility != 0)
		return 0;

	/* Succeeded: the element has a visible box in the frame's current layout. */
	return 1;
}

/*
 * Tells whether an element is drawn on the laid out page: it has a box
 * that visibility does not hide (an SVG element is drawn with the picture
 * of its outermost svg, an area with its img, input_box_node).  One in the
 * content that content-visibility auto skips now is drawn when it would be
 * with that content shown (page_auto_shown), and one inside a drawn canvas,
 * which stands for what the canvas shows, when it would have a box.
 */
static int
input_rendered(
	struct page *page,
	const struct layout_tree *tree,
	const struct dom_node *node)
{
	const struct layout_box *box;
	const struct dom_node *drawn;
	int shown;

	/* The node whose boxes stand for the element's. */
	drawn = node;
	if (node->type == DOM_ELEMENT)
		drawn = input_box_node((const struct dom_element *)node);

	/* Its first box (the search ends there). */
	box = layout_box_of(tree, drawn);
	if (box == NULL) {
		/* The content of a canvas has no boxes. */
		shown = input_canvas_rendered(page, tree, node);
		if (shown)
			return 1;

		/* One without a box is not drawn, unless content-visibility auto skips it (the focus shows it), as it does in the page's own document only. */
		if (tree != &page->layout)
			return 0;

		/* Tells whether it is in content skipped so, and drawn when that is shown. */
		shown = page_auto_shown(page, drawn);
		return shown;
	}

	/* visibility: hidden (or collapse) draws a box that cannot be focused. */
	if (box->style->visibility != 0)
		return 0;

	/* The element is drawn. */
	return 1;
}

/*
 * Tells whether an element without a box is in the content of a canvas that is
 * drawn, and would be drawn itself: nothing from it up to the canvas has no
 * display, and visibility does not hide it.
 */
static int
input_canvas_rendered(
	struct page *page,
	const struct layout_tree *tree,
	const struct dom_node *node)
{
	const struct dom_node *canvas;
	const struct dom_node *walk;
	const struct layout_box *box;
	struct css_style *style;
	int found;
	int shown;
	int error;

	/* The nearest canvas around an element. */
	if (node->type != DOM_ELEMENT)
		return 0;
	canvas = dom_flat_parent(node);
	found = 0;
	while (canvas != NULL && !found) {
		found = dom_element_is(canvas, DOM_NS_HTML, DOM_TAG_CANVAS);
		if (!found)
			canvas = dom_flat_parent(canvas);
	}
	if (!found)
		return 0;

	/* The canvas has a box. */
	box = layout_box_of(tree, canvas);
	if (box == NULL)
		return 0;

	/* The styles of the element and of what is between the two, which the layout made no boxes of. */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return 0;
	shown = 1;
	for (walk = node; walk != canvas && shown; walk = dom_flat_parent(walk)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		error = page_computed_style(page, (struct dom_element *)walk, style);
		if (error != 0 || style->display == CSS_DISPLAY_NONE || (walk == node && style->visibility != 0))
			shown = 0;
	}
	free(style);

	/* Reports whether it would be drawn. */
	return shown;
}

/*
 * Finds the node whose boxes stand for an element's: the element itself,
 * for an image map's area the img that uses its map (the area itself, with
 * no boxes, when none does), or for an element inside an inline svg, which
 * is drawn as one picture, the outermost svg.
 */
static const struct dom_node *
input_box_node(
	const struct dom_element *element)
{
	const struct dom_element *image;
	const struct dom_node *node;
	int depth;

	/* An area is drawn with its img. */
	node = &element->node;
	if (element->ns == DOM_NS_HTML && element->tag == DOM_TAG_AREA) {
		image = page_area_image(element);
		if (image != NULL)
			return &image->node;
		return node;
	}

	/* An element outside SVG has boxes of its own. */
	if (element->ns != DOM_NS_SVG)
		return node;

	/* The SVG ancestors up to the outermost. */
	for (depth = 0;
	     depth < INPUT_DEPTH && node->parent != NULL && node->parent->type == DOM_ELEMENT &&
	     ((const struct dom_element *)node->parent)->ns == DOM_NS_SVG;
	     depth++)
		node = node->parent;

	/* The outermost SVG element. */
	return node;
}

/* Finds the node after another in the document's order, within a root (NULL at the end). */
static struct dom_node *
input_next(
	const struct dom_node *node,
	const struct dom_node *root)
{
	/* The first child, when there is one. */
	if (node->first_child != NULL)
		return node->first_child;

	/* Otherwise the next sibling of the node or of the nearest ancestor that has one. */
	while (node != NULL && node != root) {
		if (node->next != NULL)
			return node->next;
		node = node->parent;
	}

	/* The end of the root. */
	return NULL;
}

/*
 * Finds the node after another in shadow-including tree order, within a root (NULL at the end): an element's shadow
 * tree comes after it and before its children.
 */
static struct dom_node *
input_next_including(
	const struct dom_node *node,
	const struct dom_node *root)
{
	const struct dom_element *element;
	struct dom_shadow_root *shadow;

	/* The first node of an element's shadow tree, then the first child. */
	if (node->type == DOM_ELEMENT) {
		element = (const struct dom_element *)node;
		if (element->shadow_root != NULL && element->shadow_root->first_child != NULL)
			return element->shadow_root->first_child;
	}
	if (node->first_child != NULL)
		return node->first_child;

	/* Otherwise the next sibling of the node or of the nearest ancestor that has one; past a shadow tree, its host's children. */
	while (node != NULL && node != root) {
		if (node->next != NULL)
			return node->next;
		if (node->parent != NULL) {
			node = node->parent;
			continue;
		}
		shadow = dom_shadow_of(node);
		if (shadow == NULL)
			return NULL;
		node = &shadow->host->node;
		if (node->first_child != NULL)
			return node->first_child;
	}

	/* The end of the root. */
	return NULL;
}

/* Finds the link a node is in (the node itself or an ancestor: an HTML <a href> or <area href>, or an SVG <a>) and writes its target. */
static int
input_link_of(
	struct page *page,
	const struct dom_node *node,
	struct wb_buffer *href,
	int *found)
{
	struct dom_attribute *attribute;
	struct wb_buffer absolute;
	int is_link;
	int present;
	int depth;
	int error;

	/* The node, then its ancestors. */
	*found = 0;
	for (depth = 0; node != NULL && depth < INPUT_DEPTH; depth++) {
		/* An HTML <a> or <area> with an href is the link. */
		is_link = dom_element_is(node, DOM_NS_HTML, DOM_TAG_A) || dom_element_is(node, DOM_NS_HTML, DOM_TAG_AREA);
		if (is_link) {
			present = input_has_attribute(page, (const struct dom_element *)node, "href", &attribute);
			if (present)
				break;
		}

		/* So is an SVG <a> with its target. */
		if (node->type == DOM_ELEMENT) {
			present = input_svg_link(page, (const struct dom_element *)node, &attribute);
			if (present)
				break;
		}

		/* Otherwise its parent in an event's path. */
		node = dom_event_parent(node, node, 1);
	}

	/* No link around the node. */
	if (node == NULL || depth == INPUT_DEPTH)
		return 0;

	/* The href's value. */
	error = vm_string_to_utf8(attribute->value, href);
	if (error != 0)
		return error;

	/* Made absolute against the document's base URL, when the page's own document holds the link. */
	if (node->document == page->document) {
		wb_buffer_init(&absolute);
		error = page_resolve_href_url(page, wb_buffer_string(href), &absolute);
		if (error == 0) {
			wb_buffer_clear(href);
			error = wb_buffer_append(href, wb_buffer_string(&absolute), absolute.length);
		} else if (error == EINVAL) {
			error = 0;
		}
		wb_buffer_release(&absolute);
		if (error != 0)
			return error;
	}

	/* Succeeded: the link is found. */
	*found = 1;
	return 0;
}

/*
 * Tells whether the page's window follows a link of its own document (at
 * node, with its absolute URL), as a script's click does: its navigate
 * event fires, then a fragment of the document is navigated to there
 * without a load, and another document is asked of the program.  The view
 * follows the link itself when the window's scripts were stopped (nothing
 * would navigate), and for a download and a local file the page may not
 * open (it says so in the console).  A javascript: URL runs in the window.
 */
static int
input_link_by_window(
	struct page *page,
	const struct dom_node *node,
	const char *href)
{
	struct net_url current;
	struct net_url target;
	struct wb_buffer left;
	struct wb_buffer right;
	int downloading;
	int saves;
	int followed;
	int error;

	/* Only a window whose scripts run navigates. */
	if (page->window == NULL || bind_window_was_terminated(page->window))
		return 0;

	/* The page's URL, and the link's against it. */
	error = page_url(page, &current);
	if (error != 0)
		return 0;
	error = net_url_parse(href, strlen(href), &current, &target);
	if (error != 0) {
		net_url_release(&current);
		return 0;
	}

	/*
	 * A download link is the window's where files are saved (its follower saves it, or follows a link of another
	 * origin); elsewhere the window leaves it.  A javascript: URL runs in the window even for a download link.
	 */
	downloading = strcmp(target.scheme, "javascript") != 0 && input_link_downloads(page, node);
	if (downloading) {
		saves = page_downloads(page);
		net_url_release(&current);
		net_url_release(&target);
		return saves;
	}

	/* A fragment of the document (the same URL without the fragments), a javascript: URL, or another document the page may open. */
	wb_buffer_init(&left);
	wb_buffer_init(&right);
	followed = 0;
	if (net_url_serialize(&current, 1, &left) == 0 && net_url_serialize(&target, 1, &right) == 0) {
		if (target.fragment != NULL && strcmp(wb_buffer_string(&left), wb_buffer_string(&right)) == 0)
			followed = 1;
		else
			followed = strcmp(target.scheme, "javascript") == 0 || page_may_open(wb_buffer_string(&left), href);
	}
	wb_buffer_release(&left);
	wb_buffer_release(&right);
	net_url_release(&current);
	net_url_release(&target);
	return followed;
}

/* Tells whether the HTML link that is a node or its nearest ancestor downloads its target (it has a download attribute). */
static int
input_link_downloads(
	struct page *page,
	const struct dom_node *node)
{
	struct dom_attribute *attribute;
	int depth;

	/* The node, then its ancestors, to the first link. */
	for (depth = 0; node != NULL && depth < INPUT_DEPTH; depth++) {
		if (dom_element_is(node, DOM_NS_HTML, DOM_TAG_A) && input_has_attribute(page, (const struct dom_element *)node, "href", &attribute))
			return input_has_attribute(page, (const struct dom_element *)node, "download", &attribute);
		if (node->type == DOM_ELEMENT && input_svg_link(page, (const struct dom_element *)node, &attribute))
			return 0;
		node = dom_event_parent(node, node, 1);
	}

	/* No link. */
	return 0;
}

/* Tells whether a node is a button (a <button>, or an input of a button's type). */
static int
input_is_button(
	const struct dom_node *node)
{
	int is_button;

	/* A <button>. */
	is_button = dom_element_is(node, DOM_NS_HTML, DOM_TAG_BUTTON);
	if (is_button)
		return 1;

	/* The form controls are activated as controls (page_activate_control) before this is asked. */
	return 0;
}

/* Tells whether an element is itself a link: an HTML <a href> or <area href>, or an SVG <a> with its target. */
static int
input_is_link(
	struct page *page,
	const struct dom_element *element)
{
	struct dom_attribute *attribute;
	int present;

	/* An HTML <a> or <area> with an href. */
	if (dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_A) || dom_element_is(&element->node, DOM_NS_HTML, DOM_TAG_AREA)) {
		present = input_has_attribute(page, element, "href", &attribute);
		if (present)
			return 1;
	}

	/* An SVG <a> with its target. */
	present = input_svg_link(page, element, &attribute);
	return present;
}

/*
 * Orders two elements of the sequential focus order: a positive tabindex
 * before none, smaller positive ones first, and otherwise the document's
 * order.  Negative when left goes first.
 */
static int
input_compare_stops(
	const struct input_stop *left,
	const struct input_stop *right)
{
	/* A positive tabindex goes before a zero one. */
	if (left->order > 0 && right->order == 0)
		return -1;
	if (left->order == 0 && right->order > 0)
		return 1;

	/* Two positive ones by their value. */
	if (left->order < right->order)
		return -1;
	if (left->order > right->order)
		return 1;

	/* Otherwise the document's order. */
	if (left->position < right->position)
		return -1;
	if (left->position > right->position)
		return 1;

	/* The same element. */
	return 0;
}

/*
 * Told of a node inserted into a tree of the document (its inserted hook:
 * no allocation, no script): the elements with autofocus it brings into
 * the document become candidates, in tree order, while the document's
 * autofocus is not settled.  A candidate taken out again stays until the
 * flush, which passes over it.
 */
static void
input_autofocus_inserted(
	void *context,
	struct dom_node *node)
{
	struct dom_element *element;
	struct dom_node *walk;
	struct page *page;
	int connected;

	/* A settled document takes no more. */
	page = context;
	if (page->autofocus_done)
		return;

	/*
	 * A node that brings others is looked through only when it comes into
	 * the document: a tree put together outside it from its leaves up would
	 * be gone through again at every step.
	 */
	connected = -1;
	if (node->first_child != NULL) {
		connected = node->document == page->document && dom_is_connected(node);
		if (!connected)
			return;
	}

	/* The HTML, SVG and MathML elements with autofocus; whether a lone node is in the document is asked once it has it. */
	for (walk = node; walk != NULL; walk = input_next_including(walk, node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		if (element->ns != DOM_NS_HTML && element->ns != DOM_NS_SVG && element->ns != DOM_NS_MATHML)
			continue;
		if (dom_attribute_ascii(element, "autofocus") == NULL)
			continue;
		if (connected < 0)
			connected = node->document == page->document && dom_is_connected(node);
		if (!connected)
			return;
		input_autofocus_add(page, element);
	}
}

/* Appends a candidate (one inserted again goes to the end); past the most, it is not taken. */
static void
input_autofocus_add(
	struct page *page,
	struct dom_element *element)
{
	size_t index;

	/* The place it had. */
	for (index = 0; index < page->autofocus_count; index++) {
		if (page->autofocus[index] == element) {
			input_autofocus_take(page, index);
			break;
		}
	}

	/* The end. */
	if (page->autofocus_count == PAGE_AUTOFOCUS_MAX)
		return;
	page->autofocus[page->autofocus_count] = element;
	page->autofocus_count++;
}

/* Takes a candidate out of the list; the ones after it move up. */
static void
input_autofocus_take(
	struct page *page,
	size_t index)
{
	size_t next;

	for (next = index + 1; next < page->autofocus_count; next++)
		page->autofocus[next - 1] = page->autofocus[next];
	page->autofocus_count--;
	page->autofocus[page->autofocus_count] = NULL;
}

/* Settles the document's autofocus: the candidates are dropped and no more are taken. */
static void
input_autofocus_settle(
	struct page *page)
{
	while (page->autofocus_count != 0)
		input_autofocus_take(page, page->autofocus_count - 1);
	page->autofocus_done = 1;
}

/* Tells whether an element can take the focus: focusable, and drawn when the layout can tell (laid_out). */
static int
input_takes_focus(
	struct page *page,
	struct dom_element *element,
	int laid_out)
{
	long order;
	int focusable;

	focusable = input_focusable(page, element, &order);
	if (!focusable)
		return 0;
	if (laid_out)
		return input_shown(page, &element->node) != 0;
	return 1;
}

/*
 * Finds the element of a dialog or a popover that takes the focus when it
 * is shown, as Chromium does.  A dialog's: itself when it has autofocus and
 * can take the focus, else the first element in it with autofocus that can,
 * else the first that can, else the dialog itself.  A popover's: itself when it has autofocus and can take
 * the focus, else the first element in it with autofocus that can, else
 * none.
 */
static struct dom_element *
input_delegate(
	struct page *page,
	struct dom_element *root,
	int how,
	int laid_out)
{
	struct dom_element *element;
	struct dom_element *first;
	struct dom_element *area;
	struct dom_node *walk;
	int autofocus;
	int takes;

	/* Its own autofocus (one that delegates the focus gives it to its shadow tree). */
	if ((how == BIND_FOCUS_POPOVER || how == BIND_FOCUS_DIALOG) && dom_attribute_ascii(root, "autofocus") != NULL) {
		area = input_area(page, root, laid_out, 0);
		if (area != NULL)
			return area;
	}

	/* The elements in it, in tree order: what takes the focus asked of each (input_area). */
	first = NULL;
	for (walk = input_next(&root->node, &root->node); walk != NULL; walk = input_next(walk, &root->node)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;
		autofocus = dom_attribute_ascii(element, "autofocus") != NULL;
		if (!autofocus && first != NULL)
			continue;
		area = input_area(page, element, laid_out, 0);
		if (area == NULL)
			continue;
		if (autofocus)
			return area;
		first = area;
	}

	/* A popover takes only an autofocus; a dialog the first element, or itself. */
	if (how == BIND_FOCUS_POPOVER)
		return NULL;
	if (first != NULL)
		return first;
	takes = input_takes_focus(page, root, laid_out);
	if (takes)
		return root;
	return NULL;
}

/* Tells whether an element is a shadow host whose focus goes to an element of its shadow tree (delegatesFocus). */
static int
input_delegates_focus(
	const struct dom_element *element)
{
	struct dom_shadow_root *shadow;

	if (element->shadow_root == NULL)
		return 0;
	shadow = dom_shadow_of(element->shadow_root);
	return shadow != NULL && shadow->delegates_focus;
}

/*
 * Finds the element that takes a focus asked of an element (HTML's
 * focusable area of it): the element itself when it takes the focus
 * (input_takes_focus); for a shadow host that delegates the focus, the
 * element of the host's document that has the focus when that is in the
 * host or its shadow tree, else the element of the shadow tree the focus
 * goes to (input_focus_delegate); otherwise none.
 */
static struct dom_element *
input_area(
	struct page *page,
	struct dom_element *element,
	int laid_out,
	int nesting)
{
	struct dom_element *active;
	int delegates;
	int takes;
	int inside;

	/* The element itself. */
	takes = input_takes_focus(page, element, laid_out);
	if (takes)
		return element;
	delegates = input_delegates_focus(element);
	if (!delegates || nesting >= INPUT_DEPTH_SCOPES)
		return NULL;

	/* The focus already in the host stays where it is. */
	active = page_focused_host(page, element->node.document);
	if (active != NULL) {
		inside = dom_shadow_including_ancestor(&element->node, &active->node);
		if (inside)
			return active;
	}

	/* Otherwise the shadow tree's element. */
	return input_focus_delegate(page, element, laid_out, nesting + 1);
}

/*
 * Finds the element of a shadow host's shadow tree that a focus asked of
 * the host goes to (HTML's focus delegate): what takes it for the first
 * element of the tree with autofocus (input_area), else for the first
 * element of the tree, in tree order, or none.  The host's children that
 * slots show are not of the tree.
 */
static struct dom_element *
input_focus_delegate(
	struct page *page,
	struct dom_element *host,
	int laid_out,
	int nesting)
{
	struct dom_element *element;
	struct dom_element *first;
	struct dom_element *area;
	struct dom_node *root;
	struct dom_node *walk;
	int autofocus;

	/* The elements of the tree, in tree order. */
	root = host->shadow_root;
	first = NULL;
	for (walk = input_next(root, root); walk != NULL; walk = input_next(walk, root)) {
		if (walk->type != DOM_ELEMENT)
			continue;
		element = (struct dom_element *)walk;

		/* After the first that takes it, only one with autofocus. */
		autofocus = dom_attribute_ascii(element, "autofocus") != NULL;
		if (!autofocus && first != NULL)
			continue;
		area = input_area(page, element, laid_out, nesting);
		if (area == NULL)
			continue;
		if (autofocus)
			return area;
		first = area;
	}

	/* The first, or none. */
	return first;
}

/*
 * Brings the focused element into view, as focus() and Tab do: its scroll
 * containers, its document and the iframes it is in (an SVG element's
 * outermost svg, which has the box).  Nothing focused moves nothing.
 */
static void
input_reveal(
	struct page *page)
{
	struct dom_element *element;
	const struct dom_node *node;
	struct bind_window *window;

	/* The focused element and its document's window. */
	element = input_focused(page);
	if (element == NULL)
		return;
	window = element->node.document->view;
	if (window == NULL)
		return;

	/* The element with the box. */
	node = input_box_node(element);
	if (node->type != DOM_ELEMENT)
		return;
	bind_scroll_focus_into_view(window, (struct dom_element *)node);
	page_textarea_reveal(page, element);
}
