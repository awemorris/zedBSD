/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The placeholder of a canvas whose drawing went to an OffscreenCanvas
 * (HTML Standard, "transferControlToOffscreen" and the placeholder canvas
 * element).
 *
 * The canvas element holds the placeholder where a context would be, and the
 * OffscreenCanvas holds it too.  Drawing on the OffscreenCanvas only notes
 * it in its window; the window's next rendering update, after the animation
 * frame callbacks, holds the picture's pixels once more (without copying
 * them), gives them to the placeholder and writes the canvas's width and
 * height attributes to the picture's size.  The page shows the picture
 * stretched over the box the attributes give, while drawImage takes it at
 * its own size.
 *
 * The page shows a second bitmap of the picture, whose natural size the
 * layout takes; its record stays at one address while the placeholder lives,
 * which the layout keeps.
 *
 * For an OffscreenCanvas in another agent (a Worker), a delivery calls the
 * message prelude's hook, which sends the picture over the port the canvas
 * came with and answers whether it could; one busy is noted again when the
 * page has taken the last picture.
 */

#include "bind/canvas-placeholder.h"

#include "bind/bind.h"
#include "bind/webgl.h"
#include "js/builtin.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * The state of a placeholder.  The cell lives as long as its object, and
 * keeps its canvas element alive.
 */
struct canvas_placeholder {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	/* The canvas element it shows on. */
	struct dom_element *element;
	/* The picture that came last (has is 0 without one), and the bitmap the page shows of it. */
	struct img_bitmap picture;
	int has;
	struct img_bitmap shown;
	int origin_clean;
	/* The bytes of the picture the heap was told of (bind_external_tell). */
	size_t told;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct canvas_placeholder, cell) == offsetof(struct vm_native, cell),
	       "canvas_placeholder cell matches vm_native");
_Static_assert(offsetof(struct canvas_placeholder, native_object) == offsetof(struct vm_native, object),
	       "canvas_placeholder native_object matches vm_native");
#endif

static void canvas_placeholder_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void canvas_placeholder_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t canvas_placeholder_external(const struct vm_native *native);
#else
static void canvas_placeholder_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int canvas_placeholder_deliver_one(struct vm_realm *realm, struct canvas_offscreen *offscreen);
static int canvas_placeholder_send(struct vm_realm *realm, struct canvas_offscreen *offscreen);
static int canvas_placeholder_attribute(struct vm_realm *realm, struct dom_element *element, const char *name, int size);
static void canvas_placeholder_empty(struct vm_heap *heap, struct canvas_placeholder *placeholder);

#if VM_HEAP_NEW
/*
 * The shared native body class of a placeholder: its cell traces its canvas,
 * lets go of its picture at its end, reports the picture's bytes, and never
 * moves (the layout holds the address of the shown bitmap).
 */
static const struct vm_native_class canvas_placeholder_class = {
	{ "canvas-placeholder", canvas_placeholder_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	canvas_placeholder_finalize_native,
	canvas_placeholder_external,
	0U
};
#else
/*
 * The state of a placeholder: its cell traces its canvas, lets go of its
 * picture at its end, and never moves (the layout holds the address of the
 * shown bitmap).
 */
static const struct vm_cell_type canvas_placeholder_type = { "canvas-placeholder", canvas_placeholder_trace, canvas_placeholder_finalize, VM_CELL_PRETENURE };
#endif

/*
 * Makes a canvas element that has no context a placeholder with no picture,
 * and gives the OffscreenCanvas of the size it draws through.  Returns 0, or
 * ENOMEM.
 */
int
bind_canvas_placeholder_make(
	struct vm_realm *realm,
	struct dom_element *element,
	int width,
	int height,
	vm_value *result)
{
	struct canvas_placeholder *placeholder;
	struct canvas_offscreen *offscreen;
	vm_value object;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* The OffscreenCanvas. */
	status = bind_canvas_offscreen_make(realm, (uint64_t)width, (uint64_t)height, result);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	vm_pin_argument(realm->heap, result);

	/* The placeholder's state, with no picture. */
#if VM_HEAP_NEW
	placeholder = (struct canvas_placeholder *)(void *)vm_native_new(realm->heap, &canvas_placeholder_class, sizeof(*placeholder));
#else
	placeholder = vm_heap_alloc(realm->heap, &canvas_placeholder_type, sizeof(*placeholder));
#endif
	if (placeholder == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	placeholder->element = element;
	placeholder->has = 0;
	memset(&placeholder->picture, 0, sizeof(placeholder->picture));
	memset(&placeholder->shown, 0, sizeof(placeholder->shown));
	placeholder->origin_clean = 1;
	placeholder->told = 0;

	/* Its object, which a script never sees. */
	object = vm_value_cell(vm_object_create(realm->heap, NULL));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_object_of(object)->kind = VM_KIND_PLATFORM;
	vm_object_of(object)->internal = vm_value_cell(placeholder);

	/* The element keeps it as its context, and the OffscreenCanvas draws to it. */
	element->canvas_context = vm_object_of(object);
	dom_node_barrier(&element->node, vm_object_of(object));
	offscreen = bind_canvas_offscreen_of(*result);
	offscreen->placeholder = &placeholder->cell;
	vm_heap_barrier(realm->heap, &offscreen->cell, &placeholder->cell);

	/* Succeeded: the OffscreenCanvas. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds the placeholder a canvas's context object is; NULL for a context of a
 * drawing kind.
 */
struct canvas_placeholder *
bind_canvas_placeholder_of(
	const struct vm_object *context)
{
	struct vm_cell *cell;

	/* The cell behind the object, which says its kind by its type. */
	cell = vm_value_as_cell(vm_object_now((struct vm_object *)context)->internal);
#if VM_HEAP_NEW
	if (cell->type != &canvas_placeholder_class.cell)
		return NULL;
#else
	if (cell->type != &canvas_placeholder_type)
		return NULL;
#endif

	/* Succeeded: the placeholder. */
	return (struct canvas_placeholder *)cell;
}

/*
 * Gives the picture that came last as a script reads it, NULL for none;
 * *origin_clean says whether it may be read.
 */
const struct img_bitmap *
bind_canvas_placeholder_picture(
	const struct canvas_placeholder *placeholder,
	int *origin_clean)
{
	/* None before the first delivery, or after a transparent one. */
	*origin_clean = placeholder->origin_clean;
	if (!placeholder->has)
		return NULL;

	/* Succeeded: the picture at its own size. */
	return &placeholder->picture;
}

/*
 * Gives the picture as the page shows it, stretched to the natural size width
 * by height; NULL for none.
 */
const struct img_bitmap *
bind_canvas_placeholder_shown(
	struct canvas_placeholder *placeholder,
	int width,
	int height)
{
	/* None before the first delivery, or after a transparent one. */
	if (!placeholder->has)
		return NULL;

	/* Laid out at the canvas's size, its pixels untouched. */
	placeholder->shown.has_natural = 1;
	placeholder->shown.natural_width = width;
	placeholder->shown.natural_height = height;

	/* Succeeded: the bitmap the page shows. */
	return &placeholder->shown;
}

/*
 * Gives a placeholder a new picture, which it takes over (NULL: a transparent
 * one), and the size of its canvas from now on: the width and height
 * attributes follow, and the page is told.  Returns 0, or ENOMEM.
 */
int
bind_canvas_placeholder_put(
	struct vm_realm *realm,
	struct canvas_placeholder *placeholder,
	struct img_bitmap *taken,
	int width,
	int height,
	int origin_clean)
{
	struct bind_window *window;
	int old_width;
	int old_height;
	int had;
	int resized;
	int status;

	/* The size the attributes give now. */
	bind_canvas_size(placeholder->element, &old_width, &old_height);

	/* The old picture goes, the new one comes. */
	had = placeholder->has;
	canvas_placeholder_empty(realm->heap, placeholder);
	if (taken != NULL) {
		placeholder->picture = *taken;
		placeholder->shown = *taken;
		placeholder->shown.hold = img_hold_retain(taken);
		placeholder->has = 1;
		memset(taken, 0, sizeof(*taken));
	}
	placeholder->origin_clean = origin_clean;
	bind_external_tell(realm->heap, &placeholder->told, (size_t)placeholder->picture.width * (size_t)placeholder->picture.height * sizeof(uint32_t));

	/* The attributes follow the size. */
	resized = width != old_width || height != old_height;
	if (width != old_width) {
		status = canvas_placeholder_attribute(realm, placeholder->element, "width", width);
		if (status != 0)
			return status;
	}
	if (height != old_height) {
		status = canvas_placeholder_attribute(realm, placeholder->element, "height", height);
		if (status != 0)
			return status;
	}

	/* The page draws it; its box is laid out again when its size changed or a picture came or went. */
	window = bind_window_of(realm);
	if (window->host.canvas_changed != NULL)
		window->host.canvas_changed(window->host.context, placeholder->element, resized || had != placeholder->has);

	/* Succeeded: the canvas shows it. */
	return 0;
}

/*
 * Notes that an OffscreenCanvas with a placeholder was drawn on or resized:
 * the next rendering update of the window delivers its picture.
 */
void
bind_canvas_placeholder_note(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen)
{
	struct bind_window *window;
	int status;

	/* Only a canvas with a placeholder, here or away, and a context has a picture to deliver. */
	if ((offscreen->placeholder == NULL && !offscreen->away) || offscreen->context == NULL)
		return;
	offscreen->fresh = 1;
	if (offscreen->noted)
		return;
	window = bind_window_of(realm);
	if (window->detached)
		return;

	/* At the head of the window's list, which a root keeps. */
	offscreen->noted = 1;
	offscreen->noted_next = NULL;
	if (window->canvas_noted != NULL) {
		offscreen->noted_next = (struct canvas_offscreen *)window->canvas_noted;
		vm_heap_barrier(realm->heap, &offscreen->cell, window->canvas_noted);
	}
	window->canvas_noted = &offscreen->cell;

	/* The update that delivers it; when it cannot be asked for, the next one that runs delivers it. */
	status = bind_rendering_request(window);
	if (status != 0)
		return;
}

/*
 * Delivers the pictures of the OffscreenCanvases noted in a window.  Returns
 * 0, or ENOMEM.
 */
int
bind_canvas_placeholders_deliver(
	struct bind_window *window)
{
	struct vm_realm *realm;
	struct canvas_offscreen *offscreen;
	vm_value holding;
	size_t mark;
	int status;

	/* Keeps in a slot what is read after a call that may collect. */
	realm = window->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &holding);

	/* Each one, taken off the list first, so that one drawn on again is noted again. */
	while (window->canvas_noted != NULL && !window->detached) {
		offscreen = (struct canvas_offscreen *)window->canvas_noted;
		holding = vm_value_cell(&offscreen->cell);
		window->canvas_noted = NULL;
		if (offscreen->noted_next != NULL)
			window->canvas_noted = &offscreen->noted_next->cell;
		offscreen->noted_next = NULL;
		offscreen->noted = 0;

		/* Drawn on since it was last delivered or taken. */
		status = canvas_placeholder_deliver_one(realm, offscreen);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* Succeeded: the list is delivered. */
	window->canvas_noted = NULL;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Delivers one OffscreenCanvas's picture to its placeholder.  Returns 0, or ENOMEM. */
static int
canvas_placeholder_deliver_one(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen)
{
	struct canvas_placeholder *placeholder;
	struct img_bitmap picture;
	int width;
	int height;
	int origin_clean;
	int drawn;
	int status;

	/* A canvas whose picture was taken, or that was transferred, keeps what it shows. */
	if (!offscreen->fresh || (offscreen->placeholder == NULL && !offscreen->away) || offscreen->context == NULL || offscreen->detached)
		return 0;
	offscreen->fresh = 0;

	/* One away is sent by the message prelude. */
	if (offscreen->away) {
		status = canvas_placeholder_send(realm, offscreen);
		if (status != 0)
			return status;
		return 0;
	}

	/* The picture, none when it is transparent, and the canvas's size with it. */
	status = bind_canvas_offscreen_snapshot(realm, offscreen, &picture, &width, &height, &origin_clean);
	if (status != 0)
		return status;

	/* Given to the placeholder, which takes it. */
	placeholder = (struct canvas_placeholder *)offscreen->placeholder;
	drawn = picture.pixels != NULL;
	status = bind_canvas_placeholder_put(realm, placeholder, drawn ? &picture : NULL, width, height, origin_clean);
	if (status != 0)
		return status;

	/* A WebGL drawing buffer that was read goes back to its first values unless it is preserved. */
	if (drawn && offscreen->mode == CANVAS_OFFSCREEN_WEBGL)
		bind_webgl_offscreen_delivered(offscreen);

	/* Succeeded: the canvas has it. */
	return 0;
}

/*
 * Calls the message prelude's hook for an OffscreenCanvas whose placeholder is
 * away; one the hook did not send stays to be sent.  An exception of the hook
 * is reported like a callback's.  Returns 0, ENOMEM or VM_TERMINATED.
 */
static int
canvas_placeholder_send(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen)
{
	struct bind_window *window;
	vm_value object;
	vm_value sent;
	size_t mark;
	int status;

	/* No hook, no way to send. */
	window = bind_window_of(realm);
	if (window->canvas_hook == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &sent);
	object = vm_value_cell(offscreen->object);
	vm_pin_argument(realm->heap, &object);

	/* The hook, with the canvas. */
	status = vm_call(realm, vm_value_cell(window->canvas_hook), VM_VALUE_UNDEFINED, &object, 1, &sent);
	status = bind_callback_status(window, status, "a canvas picture");
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* One busy is sent once the page answers. */
	if (sent == VM_VALUE_FALSE)
		offscreen->fresh = 1;

	/* Succeeded: sent, or kept. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* canvasPlaced(offscreen): 0 for one with no placeholder, 1 for one of this heap, 2 for one away. */
int
bind_canvas_placed(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	int kind;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* The canvas's kind. */
	kind = 0;
	offscreen = bind_canvas_offscreen_of(js_argument(args, count, 0));
	if (offscreen != NULL && offscreen->placeholder != NULL)
		kind = 1;
	if (offscreen != NULL && offscreen->away)
		kind = 2;

	/* Succeeded: the kind. */
	*result = vm_value_int32(kind);
	return 0;
}

/* canvasElement(offscreen): the canvas element of its placeholder in this heap, or null. */
int
bind_canvas_element(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	struct canvas_placeholder *placeholder;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The placeholder's element. */
	*result = VM_VALUE_NULL;
	offscreen = bind_canvas_offscreen_of(js_argument(args, count, 0));
	if (offscreen == NULL || offscreen->placeholder == NULL)
		return 0;
	placeholder = (struct canvas_placeholder *)offscreen->placeholder;
	status = bind_wrap(bind_window_of(realm), &placeholder->element->node, result);
	if (status != 0)
		return status;

	/* Succeeded: the element. */
	return 0;
}

/* canvasAway(offscreen): its placeholder is in another agent. */
int
bind_canvas_away(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* Its pictures go over a port from now on. */
	*result = VM_VALUE_UNDEFINED;
	offscreen = bind_canvas_offscreen_of(js_argument(args, count, 0));
	if (offscreen == NULL)
		return 0;
	offscreen->away = 1;
	offscreen->placeholder = NULL;

	/* Succeeded: it is away. */
	return 0;
}

/* canvasPicture(offscreen): [width, height, the picture as an ImageBitmap or null, whether it may be read]. */
int
bind_canvas_away_picture(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	struct img_bitmap taken;
	vm_value items[4];
	size_t mark;
	int width;
	int height;
	int origin_clean;
	int status;

	UNUSED_PARAMETER(this_value);

	/* A canvas with a context has a picture. */
	*result = VM_VALUE_NULL;
	offscreen = bind_canvas_offscreen_of(js_argument(args, count, 0));
	if (offscreen == NULL || offscreen->context == NULL)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	items[0] = VM_VALUE_UNDEFINED;
	items[1] = VM_VALUE_UNDEFINED;
	items[2] = VM_VALUE_NULL;
	items[3] = VM_VALUE_UNDEFINED;
	vm_pin_local_values(realm->heap, items, 4U);

	/* The picture held once more, as an ImageBitmap of the page's own origin, its taint told apart. */
	status = bind_canvas_offscreen_snapshot(realm, offscreen, &taken, &width, &height, &origin_clean);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (taken.pixels != NULL) {
		status = bind_image_bitmap_make(realm, &taken, 1, &items[2]);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);

		/* A WebGL drawing buffer that is sent goes back to its first values unless it is preserved. */
		if (offscreen->mode == CANVAS_OFFSCREEN_WEBGL)
			bind_webgl_offscreen_delivered(offscreen);
	}
	items[0] = vm_value_int32(width);
	items[1] = vm_value_int32(height);
	items[3] = origin_clean ? VM_VALUE_TRUE : VM_VALUE_FALSE;

	/* Succeeded: the list of them. */
	status = js_builtin_array(realm, items, 4U, result);
	return vm_pin_return(realm->heap, mark, status);
}

/* canvasPut(canvas, bitmap or null, width, height, clean): a picture from another agent goes to a placeholder. */
int
bind_canvas_put(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_image_bitmap *image;
	struct canvas_placeholder *placeholder;
	struct dom_element *element;
	struct dom_node *node;
	struct img_bitmap picture;
	double width;
	double height;
	int clean;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The canvas and its placeholder. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	if (element->canvas_context == NULL)
		return 0;
	placeholder = bind_canvas_placeholder_of(element->canvas_context);
	if (placeholder == NULL)
		return 0;

	/* The size. */
	status = vm_to_number(realm, js_argument(args, count, 2), &width);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 3), &height);
	if (status != 0)
		return status;
	if (!(width >= 0.0 && width <= 2147483647.0 && height >= 0.0 && height <= 2147483647.0))
		return 0;
	clean = vm_to_boolean(js_argument(args, count, 4));

	/* A transparent one. */
	image = bind_image_bitmap_of(js_argument(args, count, 1));
	if (image == NULL || image->detached) {
		status = bind_canvas_placeholder_put(realm, placeholder, NULL, (int)width, (int)height, clean);
		if (status != 0)
			return status;
		return 0;
	}

	/* The picture held once more, which the placeholder takes. */
	status = bind_image_bitmap_picture(realm, image, &picture);
	if (status != 0)
		return status;
	status = bind_canvas_placeholder_put(realm, placeholder, &picture, (int)width, (int)height, clean);
	img_bitmap_release(&picture);
	if (status != 0)
		return status;

	/* Succeeded: the canvas shows it. */
	return 0;
}

/* canvasNote(offscreen): notes it again, after a delivery that was busy. */
int
bind_canvas_note(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	int fresh;

	UNUSED_PARAMETER(this_value);

	/* Only one still to be sent. */
	*result = VM_VALUE_UNDEFINED;
	offscreen = bind_canvas_offscreen_of(js_argument(args, count, 0));
	if (offscreen == NULL || !offscreen->fresh)
		return 0;
	fresh = offscreen->fresh;
	bind_canvas_placeholder_note(realm, offscreen);
	offscreen->fresh = fresh;

	/* Succeeded: the next update sends it. */
	return 0;
}

/* setCanvasHook(f): the function a delivery calls for an OffscreenCanvas whose placeholder is away. */
int
bind_canvas_set_hook(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	vm_value hook;

	UNUSED_PARAMETER(this_value);

	/* A function. */
	*result = VM_VALUE_UNDEFINED;
	hook = js_argument(args, count, 0);
	if (!vm_value_is_callable(hook))
		return vm_throw_type_error(realm, "setCanvasHook: parameter 1 is not a function.");

	/* The window keeps it (and marks it). */
	window = bind_window_of(realm);
	window->canvas_hook = vm_value_as_cell(hook);
	return 0;
}

/* canvasTake(to, from): the placeholder of one of this heap goes to the one that is read from its message. */
int
bind_canvas_take(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *to;
	struct canvas_offscreen *from;

	UNUSED_PARAMETER(this_value);

	/* Both, and a placeholder to move. */
	*result = VM_VALUE_UNDEFINED;
	to = bind_canvas_offscreen_of(js_argument(args, count, 0));
	from = bind_canvas_offscreen_of(js_argument(args, count, 1));
	if (to == NULL || from == NULL || from->placeholder == NULL)
		return 0;
	to->placeholder = from->placeholder;
	vm_heap_barrier(realm->heap, &to->cell, to->placeholder);
	from->placeholder = NULL;

	/* Succeeded: the new one has it. */
	return 0;
}

/* Writes a canvas's width or height attribute to a size.  Returns 0, or ENOMEM. */
static int
canvas_placeholder_attribute(
	struct vm_realm *realm,
	struct dom_element *element,
	const char *name,
	int size)
{
	struct vm_string *atom;
	struct vm_string *string;
	vm_value value;
	size_t mark;
	char text[16];
	int status;

	/* Keeps in a slot what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);

	/* The name and the number as text. */
	atom = vm_atom_from_ascii(realm->heap, name);
	if (atom == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	snprintf(text, sizeof(text), "%d", size);
	status = bind_string(realm, text, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = bind_to_string(realm, value, &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded when the attribute takes it. */
	status = dom_element_set_attribute(element, atom, string);
	return vm_pin_return(realm->heap, mark, status);
}

/* Lets go of the placeholder's picture, which shows nothing then. */
static void
canvas_placeholder_empty(
	struct vm_heap *heap,
	struct canvas_placeholder *placeholder)
{
	/* The records are kept, cleared, for the layout that holds the shown one's address. */
	img_bitmap_release(&placeholder->picture);
	img_bitmap_release(&placeholder->shown);
	placeholder->has = 0;
	bind_external_tell(heap, &placeholder->told, 0U);
}

/* Marks the canvas element the placeholder shows on. */
static void
canvas_placeholder_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct canvas_placeholder *placeholder;

	/* The element's cell. */
	placeholder = (struct canvas_placeholder *)cell;
	vm_visit_fixed(visitor, &placeholder->element->node.cell);
}

#if VM_HEAP_NEW
/* Lets go of a placeholder native body's picture. */
static void
canvas_placeholder_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct canvas_placeholder *placeholder;

	/* The picture goes (a frame still holding it keeps its own), and the heap no longer counts it. */
	placeholder = (struct canvas_placeholder *)(void *)native;
	canvas_placeholder_empty(heap, placeholder);
}

/* Reports the external picture bytes currently accounted for by a placeholder body. */
static size_t
canvas_placeholder_external(
	const struct vm_native *native)
{
	const struct canvas_placeholder *placeholder;

	/* Reads the byte count told to the heap without modifying heap state. */
	placeholder = (const struct canvas_placeholder *)(const void *)native;
	return placeholder->told;
}
#else
/* Lets go of a placeholder's picture. */
static void
canvas_placeholder_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct canvas_placeholder *placeholder;

	/* The picture goes (a frame still holding it keeps its own), and the heap no longer counts it. */
	placeholder = (struct canvas_placeholder *)cell;
	canvas_placeholder_empty(heap, placeholder);
}
#endif
