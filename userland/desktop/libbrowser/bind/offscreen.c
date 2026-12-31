/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The OffscreenCanvas interface (HTML Standard, "The OffscreenCanvas
 * interface"): a canvas that is no element, with its size, the context it
 * gives (the 2D one, a bitmaprenderer, or WebGL on a window),
 * transferToImageBitmap, and the values its constructor and its setters take.
 * Its picture and its 2D context's drawing are the canvas element's
 * (canvas.c), its bitmaprenderer canvas-renderer.c's, its WebGL context
 * webgl.c's;
 * convertToBlob and the event handler attributes are the prelude's
 * (prelude/canvas.js).
 *
 * An OffscreenCanvas is an event target: its object's internal slot is the
 * cell of its listeners, whose payload is the canvas's own cell
 * (struct canvas_offscreen).
 */

#include "bind/canvas-offscreen.h"
#include "bind/canvas-renderer.h"
#include "bind/webgl.h"
#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>

/* The largest whole number a script's number holds exactly, which an [EnforceRange] unsigned long long may not pass. */
#define OFFSCREEN_SIZE_MAX	9007199254740991.0

static void offscreen_trace(struct vm_visitor *visitor, struct vm_cell *cell);
static int offscreen_this(struct vm_realm *realm, vm_value this_value, struct canvas_offscreen **offscreen);
static int offscreen_size(struct vm_realm *realm, vm_value value, const char *method, uint64_t *size);
static int offscreen_construct(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int offscreen_width_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int offscreen_width_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int offscreen_height_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int offscreen_height_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int offscreen_get_context(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static void offscreen_context_again(const struct canvas_offscreen *offscreen, enum canvas_offscreen_mode asked, vm_value *result);
static int offscreen_webgl_context(struct vm_cover cover, struct vm_realm *realm, struct canvas_offscreen *offscreen, vm_value options, vm_value *result);
static int offscreen_context_options(struct vm_realm *realm, vm_value options, int renderer, int *alpha, int *frequently);
static int offscreen_transfer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int offscreen_make(struct vm_realm *realm, struct vm_object *prototype, uint64_t width, uint64_t height, vm_value *result);

/*
 * The state of an OffscreenCanvas: its cell traces its object and its
 * context, and never moves (its listeners and its context keep its
 * address).
 */
static const struct vm_cell_type offscreen_type = { "offscreen-canvas", offscreen_trace, NULL, VM_CELL_PRETENURE };

/* The attributes of OffscreenCanvas.  The table is constant for the life of the program. */
static const struct bind_attribute offscreen_attributes[] = {
	{ "width", offscreen_width_get, offscreen_width_set },
	{ "height", offscreen_height_get, offscreen_height_set },
	{ NULL, NULL, NULL }
};

/* The operations of OffscreenCanvas (convertToBlob is the prelude's).  The table is constant for the life of the program. */
static const struct bind_operation offscreen_operations[] = {
	{ "getContext", 1, offscreen_get_context },
	{ "transferToImageBitmap", 0, offscreen_transfer },
	{ NULL, 0, NULL }
};

/* The OffscreenCanvas interface: an event target a script makes with its two sizes. */
const struct bind_interface bind_offscreen_canvas_interface = {
	"OffscreenCanvas", BIND_EVENT_TARGET, 2, offscreen_construct, offscreen_attributes, offscreen_operations, NULL
};

/*
 * Finds the OffscreenCanvas a script value stands for; NULL for any other
 * value.
 */
struct canvas_offscreen *
bind_canvas_offscreen_of(
	vm_value value)
{
	struct vm_cell *cell;

	/* The cell its listeners keep, when it is an OffscreenCanvas's. */
	cell = bind_event_target_payload(value, &offscreen_type);

	/* Succeeded: the canvas, or NULL. */
	return (struct canvas_offscreen *)cell;
}

/*
 * Makes a new OffscreenCanvas of the size of another (a transfer of one that
 * has no context), which draws to the other's placeholder.  Returns 0, or
 * ENOMEM.
 */
int
bind_canvas_offscreen_clone(
	struct vm_realm *realm,
	const struct canvas_offscreen *offscreen,
	vm_value *result)
{
	struct canvas_offscreen *made;
	int status;

	/* One of the same size. */
	status = bind_canvas_offscreen_make(realm, offscreen->width, offscreen->height, result);
	if (status != 0)
		return status;

	/* The placeholder goes with it. */
	if (offscreen->placeholder != NULL) {
		made = bind_canvas_offscreen_of(*result);
		made->placeholder = offscreen->placeholder;
		vm_heap_barrier(realm->heap, &made->cell, offscreen->placeholder);
	}

	/* Succeeded: the new canvas. */
	return 0;
}

/* Makes an OffscreenCanvas of a size, without a context.  Returns 0, or ENOMEM. */
int
bind_canvas_offscreen_make(
	struct vm_realm *realm,
	uint64_t width,
	uint64_t height,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	/* Of the interface's own prototype. */
	window = bind_window_of(realm);
	status = offscreen_make(realm, window->prototypes[BIND_OFFSCREEN_CANVAS], width, height, result);
	if (status != 0)
		return status;

	/* Succeeded: the canvas. */
	return 0;
}

/* Leaves a transferred OffscreenCanvas without a size; it has no context. */
void
bind_canvas_offscreen_detach(
	struct canvas_offscreen *offscreen)
{
	/* Its size is gone and it gives no context any more. */
	offscreen->detached = 1;
	offscreen->width = 0;
	offscreen->height = 0;
	offscreen->placeholder = NULL;
	offscreen->away = 0;
}

/* Marks the object of an OffscreenCanvas and the context it has. */
static void
offscreen_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct canvas_offscreen *offscreen;

	/* The canvas's own object, and its context's. */
	offscreen = (struct canvas_offscreen *)cell;
	VM_HEAP_TRACE_FIELD(visitor->heap, offscreen->object);
	VM_HEAP_TRACE_FIELD(visitor->heap, offscreen->context);

	/* The placeholder it draws to, and the next of its window's list to deliver. */
	VM_HEAP_TRACE_FIELD(visitor->heap, offscreen->placeholder);
	VM_HEAP_TRACE_FIELD(visitor->heap, offscreen->noted_next);
}

/* Finds the OffscreenCanvas a method's this value stands for, throwing a TypeError otherwise. */
static int
offscreen_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct canvas_offscreen **offscreen)
{
	int status;

	/* The canvas, or the error of a member on the wrong object. */
	*offscreen = bind_canvas_offscreen_of(this_value);
	if (*offscreen == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the canvas is found. */
	return 0;
}

/*
 * Converts a value to an [EnforceRange] unsigned long long (Web IDL): a
 * number that is finite and, once truncated, from 0 to 2^53 - 1, else a
 * TypeError naming the method.
 */
static int
offscreen_size(
	struct vm_realm *realm,
	vm_value value,
	const char *method,
	uint64_t *size)
{
	char message[160];
	double number;
	int status;

	/* The number; asking for it may run script. */
	status = vm_to_number(realm, value, &number);
	if (status != 0)
		return status;

	/* Refuses a number that is not finite, and one outside the range after truncation. */
	number = trunc(number);
	if (!isfinite(number) || number < 0.0 || number > OFFSCREEN_SIZE_MAX) {
		snprintf(message, sizeof(message), "Failed to %s on 'OffscreenCanvas': Value is outside the range of an unsigned long long.", method);
		status = vm_throw_type_error(realm, message);
		return status;
	}

	/* Succeeded: the size. */
	*size = (uint64_t)number;
	return 0;
}

/* Makes an OffscreenCanvas of a size (new OffscreenCanvas(width, height)). */
static int
offscreen_construct(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct vm_object *prototype;
	uint64_t width;
	uint64_t height;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The two sizes are converted before the object is made. */
	*result = VM_VALUE_UNDEFINED;
	if (count < 2U) {
		status = vm_throw_type_error(realm, "Failed to construct 'OffscreenCanvas': 2 arguments required.");
		return status;
	}
	status = offscreen_size(realm, args[0], "construct", &width);
	if (status != 0)
		return status;
	status = offscreen_size(realm, args[1], "construct", &height);
	if (status != 0)
		return status;

	/* The object, of the prototype the construction asks for. */
	window = bind_window_of(realm);
	status = vm_construct_prototype(realm, realm->new_target, window->prototypes[BIND_OFFSCREEN_CANVAS], &prototype);
	if (status != 0)
		return status;
	status = offscreen_make(realm, prototype, width, height, result);
	if (status != 0)
		return status;

	/* Succeeded: the new canvas. */
	return 0;
}

/* Makes an OffscreenCanvas object of a prototype and a size, its listeners keeping its cell. */
static int
offscreen_make(
	struct vm_realm *realm,
	struct vm_object *prototype,
	uint64_t width,
	uint64_t height,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	struct bind_listeners *listeners;
	struct vm_object *object;
	struct vm_cell *root;
	int status;

	/* The object, which is rooted while its two cells, whose allocations may collect, are made. */
	object = vm_object_create(realm->heap, prototype);
	if (object == NULL)
		return ENOMEM;
	root = &object->cell;
	status = vm_heap_add_root(realm->heap, &root);
	if (status != 0)
		return status;
	offscreen = NULL;
	status = bind_event_target_init(realm, object);
	if (status == 0) {
		offscreen = vm_heap_alloc(realm->heap, &offscreen_type, sizeof(*offscreen));
		if (offscreen == NULL)
			status = ENOMEM;
	}
	vm_heap_remove_root(realm->heap, &root);
	if (status != 0)
		return status;

	/* The canvas's cell. */
	offscreen->object = object;
	offscreen->context = NULL;
	offscreen->mode = CANVAS_OFFSCREEN_NONE;
	offscreen->width = width;
	offscreen->height = height;
	offscreen->detached = 0;
	offscreen->placeholder = NULL;
	offscreen->away = 0;
	offscreen->noted = 0;
	offscreen->fresh = 0;
	offscreen->noted_next = NULL;
	vm_heap_barrier(realm->heap, &offscreen->cell, object);

	/* The listeners keep it. */
	listeners = (struct bind_listeners *)vm_value_as_cell(object->internal);
	listeners->payload = &offscreen->cell;
	vm_heap_barrier(realm->heap, &listeners->cell, offscreen);

	/* Succeeded: the new canvas. */
	*result = vm_value_cell(object);
	return 0;
}

/* Reports the canvas's width, 0 once it was transferred (width). */
static int
offscreen_width_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The canvas. */
	status = offscreen_this(realm, this_value, &offscreen);
	if (status != 0)
		return status;

	/* Succeeded: the width. */
	*result = vm_value_number(offscreen->detached ? 0.0 : (double)offscreen->width);
	return 0;
}

/* Sets the canvas's width; its context starts again, even for the same number (width). */
static int
offscreen_width_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	uint64_t width;
	int status;

	/* The canvas, and the value. */
	*result = VM_VALUE_UNDEFINED;
	status = offscreen_this(realm, this_value, &offscreen);
	if (status != 0)
		return status;
	status = offscreen_size(realm, js_argument(args, count, 0), "set the 'width' property", &width);
	if (status != 0)
		return status;

	/* The new size, and the context at it. */
	offscreen->width = width;
	bind_canvas_offscreen_resized(realm, offscreen);
	return 0;
}

/* Reports the canvas's height, 0 once it was transferred (height). */
static int
offscreen_height_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The canvas. */
	status = offscreen_this(realm, this_value, &offscreen);
	if (status != 0)
		return status;

	/* Succeeded: the height. */
	*result = vm_value_number(offscreen->detached ? 0.0 : (double)offscreen->height);
	return 0;
}

/* Sets the canvas's height; its context starts again, even for the same number (height). */
static int
offscreen_height_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	uint64_t height;
	int status;

	/* The canvas, and the value. */
	*result = VM_VALUE_UNDEFINED;
	status = offscreen_this(realm, this_value, &offscreen);
	if (status != 0)
		return status;
	status = offscreen_size(realm, js_argument(args, count, 0), "set the 'height' property", &height);
	if (status != 0)
		return status;

	/* The new size, and the context at it. */
	offscreen->height = height;
	bind_canvas_offscreen_resized(realm, offscreen);
	return 0;
}

/*
 * Gives the canvas's context (getContext): the 2D context, the
 * bitmaprenderer or, on a window that shows WebGL, a WebGL context, made the
 * first time and the same object after; null for a kind of context this
 * engine does not have.
 */
static int
offscreen_get_context(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	static const char *const kinds[] = { "2d", "bitmaprenderer", "webgl", "webgl2", "webgpu", NULL };
	struct canvas_offscreen *offscreen;
	struct bind_window *window;
	enum canvas_offscreen_mode asked;
	struct vm_string *kind;
	struct vm_object *object;
	struct vm_cover cover;
	int alpha;
	int frequently;
	int renderer;
	int webgl;
	int known;
	int same;
	int index;
	int status;

	/* The word, asked as this native begins, that what it uses later is kept through a collection. */
	cover = vm_cover_native(realm, offscreen_get_context);

	/* The canvas, and the kind of context asked for, one of the enumeration's. */
	*result = VM_VALUE_UNDEFINED;
	status = offscreen_this(realm, this_value, &offscreen);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'getContext' on 'OffscreenCanvas': 1 argument required, but only 0 present.");
		return status;
	}
	status = bind_to_string(realm, args[0], &kind);
	if (status != 0)
		return status;
	known = 0;
	for (index = 0; kinds[index] != NULL && !known; index++) {
		same = vm_string_equal_ascii(kind, kinds[index]);
		if (same)
			known = 1;
	}
	if (!known) {
		status = vm_throw_type_error(realm, "Failed to execute 'getContext' on 'OffscreenCanvas': The provided value is not a valid enum value of type OffscreenRenderingContextId.");
		return status;
	}

	/* A transferred canvas gives no context. */
	if (offscreen->detached) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'getContext' on 'OffscreenCanvas': The OffscreenCanvas was transferred.");
		return status;
	}

	/* WebGL 1 is given on a window that shows it; a worker's thread has no context of it. */
	*result = VM_VALUE_NULL;
	window = bind_window_of(realm);
	webgl = vm_string_equal_ascii(kind, "webgl");
	if (webgl)
		webgl = bind_webgl_shown();
	if (window->worker)
		webgl = 0;

	/* The 2D context, the bitmaprenderer and that WebGL exist; any other kind is not available. */
	renderer = vm_string_equal_ascii(kind, "bitmaprenderer");
	same = vm_string_equal_ascii(kind, "2d");
	if (!same && !renderer && !webgl)
		return 0;
	asked = CANVAS_OFFSCREEN_2D;
	if (renderer)
		asked = CANVAS_OFFSCREEN_RENDERER;
	if (webgl)
		asked = CANVAS_OFFSCREEN_WEBGL;

	/* A canvas that has its context gives it again, for its own kind only. */
	if (offscreen->context != NULL) {
		offscreen_context_again(offscreen, asked, result);
		return 0;
	}

	/* A WebGL context reads its own attributes, and is null when it cannot be made. */
	if (webgl) {
		status = offscreen_webgl_context(cover, realm, offscreen, js_argument(args, count, 1), result);
		if (status != 0)
			return status;
		return 0;
	}

	/* What the script chose. */
	status = offscreen_context_options(realm, js_argument(args, count, 1), renderer, &alpha, &frequently);
	if (status != 0)
		return status;

	/* Reading the options ran script, which may have made the context or transferred the canvas. */
	if (offscreen->context != NULL) {
		offscreen_context_again(offscreen, asked, result);
		return 0;
	}
	if (offscreen->detached) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'getContext' on 'OffscreenCanvas': The OffscreenCanvas was transferred.");
		return status;
	}

	/* The context of the kind asked for. */
	if (renderer)
		status = bind_canvas_renderer_make(realm, NULL, offscreen, alpha, &object);
	else
		status = bind_canvas_offscreen_context(realm, offscreen, alpha, frequently, &object);
	if (status != 0)
		return status;

	/* Succeeded: the context. */
	*result = vm_value_cell(object);
	return 0;
}

/*
 * Gives the canvas's picture as an ImageBitmap (transferToImageBitmap); a 2D
 * context goes on with a cleared one, and keeps its state, path and clip, a
 * bitmaprenderer is left without a picture, and a WebGL context's drawing
 * buffer goes back to its first values.
 */
static int
offscreen_transfer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_offscreen *offscreen;
	struct canvas_renderer *renderer;
	struct img_bitmap taken;
	int origin_clean;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The canvas, which has to have a context and a picture. */
	*result = VM_VALUE_UNDEFINED;
	status = offscreen_this(realm, this_value, &offscreen);
	if (status != 0)
		return status;
	if (offscreen->detached) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'transferToImageBitmap' on 'OffscreenCanvas': The OffscreenCanvas was transferred.");
		return status;
	}
	if (offscreen->context == NULL) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'transferToImageBitmap' on 'OffscreenCanvas': Cannot transfer an ImageBitmap from an OffscreenCanvas with no context.");
		return status;
	}
	if (offscreen->width == 0U || offscreen->height == 0U) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'transferToImageBitmap' on 'OffscreenCanvas': The size of the canvas is zero.");
		return status;
	}

	/* The picture off the context; a size too large for pixels has none. */
	if (offscreen->mode == CANVAS_OFFSCREEN_RENDERER) {
		renderer = bind_canvas_renderer_of(offscreen->context);
		status = bind_canvas_renderer_take(realm->heap, renderer, &taken, &origin_clean);

		/* A bitmaprenderer without a picture gives a transparent one of the canvas's size. */
		if (status == ENOENT) {
			origin_clean = 1;
			status = EINVAL;
			if (offscreen->width <= (uint64_t)IMG_PIXELS_MAX && offscreen->height <= (uint64_t)IMG_PIXELS_MAX)
				status = img_bitmap_create(&taken, (int)offscreen->width, (int)offscreen->height);
		}
	} else if (offscreen->mode == CANVAS_OFFSCREEN_WEBGL) {
		/* A WebGL context's picture is its drawing buffer, which holds nothing of another origin. */
		origin_clean = 1;
		status = bind_webgl_offscreen_taken(realm, offscreen, &taken);
	} else {
		status = bind_canvas_offscreen_take(realm->heap, offscreen, &taken, &origin_clean);
	}
	if (status == ENOMEM)
		return status;
	if (status != 0) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'transferToImageBitmap' on 'OffscreenCanvas': The canvas is too large.");
		return status;
	}

	/* A placeholder keeps the picture it shows until the canvas is drawn on again. */
	offscreen->fresh = 0;

	/* Succeeded: the ImageBitmap of it. */
	status = bind_image_bitmap_make(realm, &taken, origin_clean, result);
	if (status != 0)
		return status;
	return 0;
}

/* Gives the canvas's context again when it is of the kind asked for; *result keeps null otherwise. */
static void
offscreen_context_again(
	const struct canvas_offscreen *offscreen,
	enum canvas_offscreen_mode asked,
	vm_value *result)
{
	/* Succeeded: the context, when it is of that kind. */
	if (offscreen->mode == asked)
		*result = vm_value_cell(offscreen->context);
}

/*
 * Gives the canvas its WebGL context, which reads the attributes: *result
 * keeps null when none can be made.  A script that ran meanwhile may have made
 * a context or transferred the canvas.  0, ENOMEM or VM_THROWN.
 */
static int
offscreen_webgl_context(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	vm_value options,
	vm_value *result)
{
	struct vm_object *object;
	int status;

	/* The context of the canvas. */
	status = bind_webgl_offscreen_make(cover, realm, offscreen, options, &object);
	if (status != 0)
		return status;
	if (object != NULL) {
		*result = vm_value_cell(object);
		return 0;
	}

	/* None was made: a context a script made meanwhile is given for its own kind. */
	if (offscreen->context != NULL) {
		offscreen_context_again(offscreen, CANVAS_OFFSCREEN_WEBGL, result);
		return 0;
	}
	if (offscreen->detached) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'getContext' on 'OffscreenCanvas': The OffscreenCanvas was transferred.");
		return status;
	}

	/* Succeeded: null, the context cannot be had. */
	return 0;
}

/*
 * Reads the CanvasRenderingContext2DSettings of getContext, its members in
 * the order of their names: alpha, colorSpace, desynchronized and
 * willReadFrequently.  A colorSpace of the enumeration is kept as sRGB, and
 * desynchronized is a hint this engine does not follow.  A bitmaprenderer's
 * settings have alpha alone.
 */
static int
offscreen_context_options(
	struct vm_realm *realm,
	vm_value options,
	int renderer,
	int *alpha,
	int *frequently)
{
	struct vm_string *space;
	vm_value option;
	int is_object;
	int present;
	int same;
	size_t mark;
	int status;

	/* The defaults: the picture keeps alpha, and is not read often. */
	*alpha = 1;
	*frequently = 0;

	/* Options that are no object, absent ones among them, are taken as none. */
	is_object = vm_value_is_object(options);
	if (!is_object)
		return 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &option);
	vm_pin_argument(realm->heap, &options);

	/* Whether the picture keeps alpha. */
	status = bind_get_option(realm, options, "alpha", &present, &option);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		*alpha = vm_to_boolean(option);
	if (renderer)
		return vm_pin_return(realm->heap, mark, 0);

	/* The color space, which has to be one of the enumeration's. */
	status = bind_get_option(realm, options, "colorSpace", &present, &option);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present) {
		status = bind_to_string(realm, option, &space);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		same = vm_string_equal_ascii(space, "srgb");
		if (!same)
			same = vm_string_equal_ascii(space, "display-p3");
		if (!same) {
			status = vm_throw_type_error(realm, "Failed to execute 'getContext' on 'OffscreenCanvas': The provided value is not a valid enum value of type PredefinedColorSpace.");
			return vm_pin_return(realm->heap, mark, status);
		}
	}

	/* A hint that is read and not followed. */
	status = bind_get_option(realm, options, "desynchronized", &present, &option);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Whether the picture is read often. */
	status = bind_get_option(realm, options, "willReadFrequently", &present, &option);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		*frequently = vm_to_boolean(option);

	/* Succeeded: the settings are read. */
	return vm_pin_return(realm->heap, mark, 0);
}
