/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bitmaprenderer context of a canvas or an OffscreenCanvas
 * (ImageBitmapRenderingContext).
 *
 * transferFromImageBitmap moves an ImageBitmap's picture to the context,
 * which holds its pixels without copying them and leaves the ImageBitmap
 * empty.  The canvas keeps its own size: the page shows the picture
 * stretched over the box the width and height attributes give (the picture's
 * natural size is theirs), while drawImage and createPattern take the
 * picture at its own size, and the canvas read whole (createImageBitmap,
 * toDataURL) is that size with nothing past the picture.  A context made
 * with alpha false shows its picture over black, and the pixels a script
 * reads keep their alpha.
 *
 * The page shows a second bitmap of the picture, whose natural size the
 * layout takes: the same pixels held once more, or, for a picture with
 * translucent pixels under alpha false, a copy of them over black.  Its
 * record stays at one address while the context lives, which the layout
 * keeps.
 */

#include "bind/canvas-renderer.h"

#include "canvas/canvas.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * The state of a bitmaprenderer context.  The cell lives as long as its
 * object; it keeps its canvas alive.  Exactly one of element and offscreen is
 * set.
 */
struct canvas_renderer {
	struct vm_cell cell;
#if VM_HEAP_NEW
	vm_value native_object;
#endif
	/* The canvas element it shows on, or NULL for an OffscreenCanvas's. */
	struct dom_element *element;
	/* The OffscreenCanvas it belongs to, or NULL for an element's. */
	struct canvas_offscreen *offscreen;
	int opaque;
	/* The picture given last (has is 0 without one), and the bitmap the page shows of it. */
	struct img_bitmap picture;
	int has;
	struct img_bitmap shown;
	int origin_clean;
	/* The bytes of the pictures the heap was told of (bind_external_tell). */
	size_t told;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct canvas_renderer, cell) == offsetof(struct vm_native, cell),
	       "canvas_renderer cell matches vm_native");
_Static_assert(offsetof(struct canvas_renderer, native_object) == offsetof(struct vm_native, object),
	       "canvas_renderer native_object matches vm_native");
#endif

static void canvas_renderer_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void canvas_renderer_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t canvas_renderer_external(const struct vm_native *native);
#else
static void canvas_renderer_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int canvas_renderer_this(struct vm_realm *realm, vm_value this_value, struct canvas_renderer **renderer);
static int canvas_renderer_canvas_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_renderer_transfer(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_renderer_over_black(struct vm_realm *realm, const struct img_bitmap *picture, struct img_bitmap *shown);
static int canvas_renderer_translucent(const struct img_bitmap *picture);
static void canvas_renderer_empty(struct vm_heap *heap, struct canvas_renderer *renderer);
static void canvas_renderer_told(struct vm_heap *heap, struct canvas_renderer *renderer);
static void canvas_renderer_changed(struct vm_realm *realm, const struct canvas_renderer *renderer);

#if VM_HEAP_NEW
/*
 * The shared native body class of a bitmaprenderer context: its cell traces
 * the canvas it belongs to, lets go of its pictures at its end, reports their
 * bytes, and never moves (the layout holds the address of the shown bitmap).
 */
static const struct vm_native_class canvas_renderer_class = {
	{ "canvas-renderer", canvas_renderer_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	canvas_renderer_finalize_native,
	canvas_renderer_external,
	0U
};
#else
/*
 * The state of a bitmaprenderer context: its cell traces the canvas it
 * belongs to, lets go of its pictures at its end, and never moves (the layout
 * holds the address of the shown bitmap).
 */
static const struct vm_cell_type canvas_renderer_type = { "canvas-renderer", canvas_renderer_trace, canvas_renderer_finalize, VM_CELL_PRETENURE };
#endif

/* The attributes of ImageBitmapRenderingContext.  The table is constant for the life of the program. */
static const struct bind_attribute canvas_renderer_attributes[] = {
	{ "canvas", canvas_renderer_canvas_get, NULL },
	{ NULL, NULL, NULL }
};

/* The operations of ImageBitmapRenderingContext.  The table is constant for the life of the program. */
static const struct bind_operation canvas_renderer_operations[] = {
	{ "transferFromImageBitmap", 1, canvas_renderer_transfer },
	{ NULL, 0, NULL }
};

/* The ImageBitmapRenderingContext interface: it cannot be constructed, a canvas gives one. */
const struct bind_interface bind_image_bitmap_rendering_context_interface = {
	"ImageBitmapRenderingContext", BIND_NO_PARENT, 0, NULL, canvas_renderer_attributes, canvas_renderer_operations, NULL
};

/*
 * Makes the bitmaprenderer context of an element or an OffscreenCanvas (one of
 * the two) that has no context, with no picture, and attaches it.  Returns 0,
 * or ENOMEM.
 */
int
bind_canvas_renderer_make(
	struct vm_realm *realm,
	struct dom_element *element,
	struct canvas_offscreen *offscreen,
	int alpha,
	struct vm_object **made)
{
	struct bind_window *window;
	struct canvas_renderer *renderer;
	vm_value object;
	size_t mark;

	/* The context's state, with no picture. */
	window = bind_window_of(realm);
#if VM_HEAP_NEW
	renderer = (struct canvas_renderer *)(void *)vm_native_new(realm->heap, &canvas_renderer_class, sizeof(*renderer));
#else
	renderer = vm_heap_alloc(realm->heap, &canvas_renderer_type, sizeof(*renderer));
#endif
	if (renderer == NULL)
		return ENOMEM;
	renderer->element = element;
	renderer->offscreen = offscreen;
	renderer->opaque = !alpha;
	renderer->has = 0;
	memset(&renderer->picture, 0, sizeof(renderer->picture));
	memset(&renderer->shown, 0, sizeof(renderer->shown));
	renderer->origin_clean = 1;
	renderer->told = 0;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &object);

	/* Its object, with the prototype of its interface. */
	object = vm_value_cell(vm_object_create(realm->heap, window->prototypes[BIND_IMAGE_BITMAP_RENDERING_CONTEXT]));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_object_of(object)->kind = VM_KIND_PLATFORM;
	vm_object_of(object)->internal = vm_value_cell(renderer);

	/* The canvas keeps it. */
	if (element != NULL) {
		element->canvas_context = vm_object_of(object);
		dom_node_barrier(&element->node, vm_object_of(object));
	} else {
		offscreen->context = vm_object_of(object);
		offscreen->mode = CANVAS_OFFSCREEN_RENDERER;
		vm_heap_barrier(realm->heap, &offscreen->cell, vm_object_of(object));
	}

	/* Succeeded: the context. */
	*made = vm_object_of(object);
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Finds the bitmaprenderer context a canvas's context object is; NULL for a
 * context of another kind.
 */
struct canvas_renderer *
bind_canvas_renderer_of(
	struct vm_object *context)
{
	struct vm_cell *cell;

	/* The cell behind the object, which says its kind by its type. */
	cell = vm_value_as_cell(vm_object_now(context)->internal);
#if VM_HEAP_NEW
	if (cell->type != &canvas_renderer_class.cell)
		return NULL;
#else
	if (cell->type != &canvas_renderer_type)
		return NULL;
#endif

	/* Succeeded: the renderer. */
	return (struct canvas_renderer *)cell;
}

/*
 * Gives the picture as a script reads it (drawImage, createPattern), NULL for
 * none; *origin_clean says whether it may be read.
 */
const struct img_bitmap *
bind_canvas_renderer_picture(
	const struct canvas_renderer *renderer,
	int *origin_clean)
{
	/* None before the first one, or after null. */
	*origin_clean = renderer->origin_clean;
	if (!renderer->has)
		return NULL;

	/* Succeeded: the picture at its own size. */
	return &renderer->picture;
}

/*
 * Gives the picture as the page shows it, stretched to the natural size width
 * by height; NULL for none.
 */
const struct img_bitmap *
bind_canvas_renderer_shown(
	struct canvas_renderer *renderer,
	int width,
	int height)
{
	/* None before the first one, or after null. */
	if (!renderer->has)
		return NULL;

	/* Laid out at the canvas's size, its pixels untouched. */
	renderer->shown.has_natural = 1;
	renderer->shown.natural_width = width;
	renderer->shown.natural_height = height;

	/* Succeeded: the bitmap the page shows. */
	return &renderer->shown;
}

/*
 * Draws the picture on a transparent one of width by height, its top left
 * corner kept, as the canvas read whole; *made holds no pixels when there is
 * no picture.  Returns 0, or ENOMEM.
 */
int
bind_canvas_renderer_composed(
	const struct canvas_renderer *renderer,
	int width,
	int height,
	struct img_bitmap *made)
{
	const struct img_bitmap *picture;
	int columns;
	int row;
	int error;

	/* Nothing to draw. */
	memset(made, 0, sizeof(*made));
	if (!renderer->has)
		return 0;

	/* The transparent picture of the canvas's size. */
	error = img_bitmap_create(made, width, height);
	if (error != 0)
		return ENOMEM;

	/* The rows and columns both have. */
	picture = &renderer->picture;
	columns = picture->width;
	if (columns > width)
		columns = width;
	for (row = 0; row < picture->height && row < height; row++)
		memcpy(made->pixels + (size_t)row * (size_t)width, picture->pixels + (size_t)row * (size_t)picture->width, (size_t)columns * sizeof(*made->pixels));

	/* Succeeded: the canvas's picture. */
	return 0;
}

/*
 * Takes the picture off the renderer (transferToImageBitmap), which is empty
 * then; *origin_clean says whether it may be read.  Returns 0, or ENOENT when
 * it has none.
 */
int
bind_canvas_renderer_take(
	struct vm_heap *heap,
	struct canvas_renderer *renderer,
	struct img_bitmap *taken,
	int *origin_clean)
{
	/* Nothing to take. */
	if (!renderer->has)
		return ENOENT;

	/* The picture moves to the caller; the rest goes. */
	*origin_clean = renderer->origin_clean;
	*taken = renderer->picture;
	memset(&renderer->picture, 0, sizeof(renderer->picture));
	canvas_renderer_empty(heap, renderer);

	/* Succeeded: the picture is the caller's. */
	return 0;
}

/* Marks the canvas the context belongs to. */
static void
canvas_renderer_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct canvas_renderer *renderer;

	/* The canvas's cell: the element's, or the OffscreenCanvas's. */
	renderer = (struct canvas_renderer *)cell;
	if (renderer->element != NULL)
		vm_visit_fixed(visitor, &renderer->element->node.cell);
	if (renderer->offscreen != NULL)
		vm_visit_fixed(visitor, &renderer->offscreen->cell);
}

#if VM_HEAP_NEW
/* Lets go of a renderer native body's pictures. */
static void
canvas_renderer_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct canvas_renderer *renderer;

	/* The pictures go (a frame still holding one keeps its own), and the heap no longer counts them. */
	renderer = (struct canvas_renderer *)(void *)native;
	canvas_renderer_empty(heap, renderer);
}

/* Reports the external picture bytes currently accounted for by a renderer body. */
static size_t
canvas_renderer_external(
	const struct vm_native *native)
{
	const struct canvas_renderer *renderer;

	/* Reads the byte count told to the heap without modifying heap state. */
	renderer = (const struct canvas_renderer *)(const void *)native;
	return renderer->told;
}
#else
/* Lets go of a renderer's pictures. */
static void
canvas_renderer_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct canvas_renderer *renderer;

	/* The pictures go (a frame still holding one keeps its own), and the heap no longer counts them. */
	renderer = (struct canvas_renderer *)cell;
	canvas_renderer_empty(heap, renderer);
}
#endif

/* Finds the renderer a method was called on; another value throws a TypeError. */
static int
canvas_renderer_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct canvas_renderer **renderer)
{
	struct vm_object *object;
	int is_object;
	int is_cell;
	int status;

	/* A platform object whose cell is a renderer's. */
	*renderer = NULL;
	is_object = vm_value_is_object(this_value);
	if (is_object) {
		object = vm_object_of(this_value);
		is_cell = vm_value_is_cell(object->internal);
		if (object->kind == VM_KIND_PLATFORM && is_cell)
			*renderer = bind_canvas_renderer_of(object);
	}
	if (*renderer == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the renderer. */
	return 0;
}

/* The canvas attribute: the element or the OffscreenCanvas the context belongs to. */
static int
canvas_renderer_canvas_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_renderer *renderer;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The context. */
	status = canvas_renderer_this(realm, this_value, &renderer);
	if (status != 0)
		return status;

	/* An OffscreenCanvas's object. */
	if (renderer->offscreen != NULL) {
		*result = vm_value_cell(renderer->offscreen->object);
		return 0;
	}

	/* Succeeded: the element's object. */
	status = bind_wrap(bind_window_of(realm), &renderer->element->node, result);
	if (status != 0)
		return status;
	return 0;
}

/*
 * transferFromImageBitmap(bitmap): the ImageBitmap's picture moves to the
 * context, which shows it, and the ImageBitmap is left empty; null leaves the
 * canvas transparent.
 */
static int
canvas_renderer_transfer(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_renderer *renderer;
	struct bind_image_bitmap *image;
	struct img_bitmap picture;
	struct img_bitmap shown;
	int translucent;
	int status;

	/* The context, and the argument, which there has to be. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_renderer_this(realm, this_value, &renderer);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'transferFromImageBitmap' on 'ImageBitmapRenderingContext': 1 argument required, but only 0 present.");
		return status;
	}

	/* Null or undefined leaves the canvas transparent. */
	if (args[0] == VM_VALUE_NULL || args[0] == VM_VALUE_UNDEFINED) {
		canvas_renderer_empty(realm->heap, renderer);
		canvas_renderer_changed(realm, renderer);
		return 0;
	}

	/* An ImageBitmap that still has its picture. */
	image = bind_image_bitmap_of(args[0]);
	if (image == NULL) {
		status = vm_throw_type_error(realm, "Failed to execute 'transferFromImageBitmap' on 'ImageBitmapRenderingContext': parameter 1 is not of type 'ImageBitmap'.");
		return status;
	}
	if (image->detached) {
		status = bind_throw_dom(realm, "InvalidStateError", "Failed to execute 'transferFromImageBitmap' on 'ImageBitmapRenderingContext': The input ImageBitmap has been detached.");
		return status;
	}

	/* The picture held once more, and the bitmap the page shows of it. */
	status = bind_image_bitmap_picture(realm, image, &picture);
	if (status != 0)
		return status;
	translucent = 0;
	if (renderer->opaque)
		translucent = canvas_renderer_translucent(&picture);
	if (translucent) {
		status = canvas_renderer_over_black(realm, &picture, &shown);
		if (status != 0) {
			img_bitmap_release(&picture);
			return status;
		}
	} else {
		shown = picture;
		shown.hold = img_hold_retain(&picture);
	}

	/* The old pictures go, the new ones come, and the ImageBitmap is emptied. */
	canvas_renderer_empty(realm->heap, renderer);
	renderer->picture = picture;
	renderer->shown = shown;
	renderer->has = 1;
	renderer->origin_clean = image->origin_clean;
	bind_image_bitmap_detach(realm->heap, image);
	canvas_renderer_told(realm->heap, renderer);

	/* Succeeded: the page shows it. */
	canvas_renderer_changed(realm, renderer);
	return 0;
}

/* Makes *shown the picture laid over black, opaque, with a new serial.  Returns 0, or ENOMEM. */
static int
canvas_renderer_over_black(
	struct vm_realm *realm,
	const struct img_bitmap *picture,
	struct img_bitmap *shown)
{
	struct bind_window *window;
	uint32_t pixel;
	uint32_t alpha;
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	size_t index;
	size_t count;
	int status;
	int retry;

	/* The copy, tried once more after a collection when memory is short. */
	window = bind_window_of(realm);
	status = img_bitmap_create(shown, picture->width, picture->height);
	retry = bind_reclaim_retry(window->host.canvas_reclaim, status);
	if (retry) {
		status = img_bitmap_create(shown, picture->width, picture->height);
		bind_reclaim_retried(window->host.canvas_reclaim, status);
	}
	if (status != 0)
		return ENOMEM;

	/* Each pixel's color scaled by its alpha, opaque. */
	count = (size_t)picture->width * (size_t)picture->height;
	for (index = 0; index < count; index++) {
		pixel = picture->pixels[index];
		alpha = pixel >> 24;
		red = (((pixel >> 16) & 0xffU) * alpha + 127U) / 255U;
		green = (((pixel >> 8) & 0xffU) * alpha + 127U) / 255U;
		blue = ((pixel & 0xffU) * alpha + 127U) / 255U;
		shown->pixels[index] = 0xff000000U | (red << 16) | (green << 8) | blue;
	}

	/* Succeeded: the copy. */
	return 0;
}

/* Tells whether a picture has a pixel that is not opaque. */
static int
canvas_renderer_translucent(
	const struct img_bitmap *picture)
{
	size_t index;
	size_t count;

	/* The first translucent pixel tells. */
	count = (size_t)picture->width * (size_t)picture->height;
	for (index = 0; index < count; index++) {
		if ((picture->pixels[index] >> 24) != 0xffU)
			return 1;
	}

	/* Succeeded: every pixel is opaque. */
	return 0;
}

/* Lets go of the renderer's pictures, which shows nothing then. */
static void
canvas_renderer_empty(
	struct vm_heap *heap,
	struct canvas_renderer *renderer)
{
	/* The records are kept, cleared, for the layout that holds the shown one's address. */
	img_bitmap_release(&renderer->picture);
	img_bitmap_release(&renderer->shown);
	renderer->has = 0;
	renderer->origin_clean = 1;
	canvas_renderer_told(heap, renderer);
}

/* Tells the heap the bytes the renderer's pictures take. */
static void
canvas_renderer_told(
	struct vm_heap *heap,
	struct canvas_renderer *renderer)
{
	size_t bytes;

	/* The picture, and the copy over black where the page shows one. */
	bytes = (size_t)renderer->picture.width * (size_t)renderer->picture.height * sizeof(uint32_t);
	if (renderer->shown.pixels != renderer->picture.pixels)
		bytes += (size_t)renderer->shown.width * (size_t)renderer->shown.height * sizeof(uint32_t);
	bind_external_tell(heap, &renderer->told, bytes);
}

/* Tells the page an element's picture changed, its box to be laid out again. */
static void
canvas_renderer_changed(
	struct vm_realm *realm,
	const struct canvas_renderer *renderer)
{
	struct bind_window *window;

	/* Only an element is shown, and only where the host listens. */
	if (renderer->element == NULL)
		return;
	window = bind_window_of(realm);
	if (window->host.canvas_changed == NULL)
		return;

	/* Another picture, perhaps of another size. */
	window->host.canvas_changed(window->host.context, renderer->element, 1);
}
