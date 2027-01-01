/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ImageBitmap interface (HTML Standard, "ImageBitmap"): a picture that
 * cannot change, with its size and close().  A context draws it, and
 * structuredClone copies or transfers it.
 *
 * createImageBitmap is the prelude's (prelude/image-bitmap.js), which checks
 * and converts the arguments and makes the promise, over two natives of this
 * file:
 *
 * - bitmapIsSource(value): whether the value is an <img>, <video> or
 *   <canvas> element, an OffscreenCanvas or an ImageBitmap.
 * - bitmapMake(source, bytes, width, height, cropped, sx, sy, sw, sh,
 *   outWidth, outHeight, quality, flip, straight): the ImageBitmap of a picture.  The
 *   picture is the source's (an element, an OffscreenCanvas or an
 *   ImageBitmap) when bytes is undefined; else the bytes are RGBA pixels of
 *   width by height (an ImageData), or, when width is 0, an image file (a
 *   Blob's), which is decoded.  When cropped is true the rectangle (sx, sy,
 *   sw, sh) of it is taken, a negative width or height naming the same
 *   rectangle; else all of it.  outWidth and outHeight are the size asked
 *   for, 0 for one not asked (the other side then keeps the ratio; a vector
 *   picture with no natural size needs both asked).
 *   quality is 0 (pixelated) to 3 (high), and flip turns the picture upside
 *   down.  straight says premultiplyAlpha was 'none': the colour of a
 *   transparent pixel is then kept (at the source's size; a resized one is
 *   drawn).  A picture that cannot be had throws InvalidStateError.
 *
 * An ImageBitmap's pixels are held, not copied, when the whole picture is
 * taken at its size: whoever draws into the source again takes new pixels
 * first (img_bitmap_writable and canvas-surface.c's canvas_own).
 */

#include "bind/canvas-offscreen.h"
#include "canvas/canvas.h"
#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The arguments of the bitmapMake native. */
#define IMAGE_BITMAP_MAKE_ARGUMENTS 14U

/* A picture bitmapMake takes its ImageBitmap from, of width by height; pixels NULL is a transparent one. */
struct image_bitmap_source {
	const struct img_bitmap *pixels;
	/* The picture decoded or made from bytes, which the source owns. */
	struct img_bitmap own;
	int width;
	int height;
	int origin_clean;
	/* A vector picture with no natural size, which is taken only at a size asked. */
	int sizeless;
};

/* The rectangle of the source taken, the size asked for and how it is drawn. */
struct image_bitmap_shape {
	int cropped;
	double sx;
	double sy;
	double sw;
	double sh;
	double out_width;
	double out_height;
	int quality;
	int flip;
	int straight;
};

#if VM_HEAP_NEW
_Static_assert(offsetof(struct bind_image_bitmap, cell) == offsetof(struct vm_native, cell),
	       "bind_image_bitmap cell matches vm_native");
_Static_assert(offsetof(struct bind_image_bitmap, native_object) == offsetof(struct vm_native, object),
	       "bind_image_bitmap native_object matches vm_native");
#endif

static void image_bitmap_hold(struct vm_heap *heap, struct bind_image_bitmap *image, struct img_bitmap *taken);
static void image_bitmap_drop(struct vm_heap *heap, struct bind_image_bitmap *image);
#if VM_HEAP_NEW
static void image_bitmap_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t image_bitmap_external(const struct vm_native *native);
#else
static void image_bitmap_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static int image_bitmap_this(struct vm_realm *realm, vm_value this_value, struct bind_image_bitmap **image);
static int image_bitmap_width_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_bitmap_height_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_bitmap_close_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_bitmap_native_is_source(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_bitmap_native_make(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int image_bitmap_read_shape(struct vm_realm *realm, const vm_value *args, unsigned count, struct image_bitmap_shape *shape);
static int image_bitmap_read_source(struct vm_realm *realm, const vm_value *args, unsigned count, int straight, struct image_bitmap_source *source);
static int image_bitmap_read_bytes(struct vm_realm *realm, const vm_value *args, unsigned count, int straight, struct image_bitmap_source *source);
static int image_bitmap_from_rgba(struct bind_canvas_reclaim *record, const unsigned char *rgba, int width, int height, int straight, struct img_bitmap *bitmap);
static int image_bitmap_copy_straight(struct bind_canvas_reclaim *record, const struct img_bitmap *source, const struct image_bitmap_shape *shape, int width, int height, struct img_bitmap *made);
static int image_bitmap_render(struct vm_realm *realm, const struct image_bitmap_source *source, const struct image_bitmap_shape *shape, struct img_bitmap *made);
static int image_bitmap_share(struct bind_canvas_reclaim *record, const struct img_bitmap *source, struct img_bitmap *copy);
static int image_bitmap_draw(struct bind_canvas_reclaim *record, const struct img_bitmap *source, const struct image_bitmap_shape *shape, int width, int height, struct img_bitmap *made);
static int image_bitmap_refuse(struct vm_realm *realm, const char *why);

#if VM_HEAP_NEW
/*
 * The shared native body class of an ImageBitmap: it refers to no cell, lets go
 * of its picture at its end, reports its external bytes, and never moves (a
 * picture source keeps its address while drawing).
 */
static const struct vm_native_class image_bitmap_class = {
	{ "image-bitmap", NULL, NULL, VM_CELL_NATIVE | VM_CELL_LEAF, NULL, NULL, NULL },
	NULL,
	image_bitmap_finalize_native,
	image_bitmap_external,
	0U
};
#else
/*
 * The state of an ImageBitmap: it refers to no cell, lets go of its picture at
 * its end, and never moves (a picture source keeps its address while drawing).
 */
static const struct vm_cell_type image_bitmap_type = { "image-bitmap", NULL, image_bitmap_finalize, VM_CELL_PRETENURE | VM_CELL_LEAF };
#endif

/* The attributes of ImageBitmap.  The table is constant for the life of the program. */
static const struct bind_attribute image_bitmap_attributes[] = {
	{ "width", image_bitmap_width_get, NULL },
	{ "height", image_bitmap_height_get, NULL },
	{ NULL, NULL, NULL }
};

/* The operations of ImageBitmap.  The table is constant for the life of the program. */
static const struct bind_operation image_bitmap_operations[] = {
	{ "close", 0, image_bitmap_close_method },
	{ NULL, 0, NULL }
};

/* The ImageBitmap interface: it cannot be constructed, createImageBitmap and transferToImageBitmap give one. */
const struct bind_interface bind_image_bitmap_interface = {
	"ImageBitmap", BIND_NO_PARENT, 0, NULL, image_bitmap_attributes, image_bitmap_operations, NULL
};

/*
 * Finds the ImageBitmap a script value stands for; NULL for any other value.
 */
struct bind_image_bitmap *
bind_image_bitmap_of(
	vm_value value)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;

	/* A platform object whose cell is an ImageBitmap's. */
	is_object = vm_value_is_object(value);
	if (!is_object)
		return NULL;
	object = vm_object_of(value);
	is_cell = vm_value_is_cell(object->internal);
	if (object->kind != VM_KIND_PLATFORM || !is_cell)
		return NULL;
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &image_bitmap_class.cell)
		return NULL;
#else
	if (cell->type != &image_bitmap_type)
		return NULL;
#endif

	/* Succeeded: the ImageBitmap. */
	return (struct bind_image_bitmap *)cell;
}

/*
 * Makes an ImageBitmap of a picture, which it takes over (*taken is emptied),
 * whether the picture may be read being origin_clean.  Returns 0, or ENOMEM
 * (the picture is released).
 */
int
bind_image_bitmap_make(
	struct vm_realm *realm,
	struct img_bitmap *taken,
	int origin_clean,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_image_bitmap *image;
	struct vm_object *object;

	/* The cell, which owns the picture from here on. */
	window = bind_window_of(realm);
#if VM_HEAP_NEW
	image = (struct bind_image_bitmap *)(void *)vm_native_new(realm->heap, &image_bitmap_class, sizeof(*image));
#else
	image = vm_heap_alloc(realm->heap, &image_bitmap_type, sizeof(*image));
#endif
	if (image == NULL) {
		img_bitmap_release(taken);
		return ENOMEM;
	}
	image->told = 0;
	image_bitmap_hold(realm->heap, image, taken);
	image->origin_clean = origin_clean;
	image->straight = 0;
	image->detached = 0;

	/* Its object. */
	object = vm_object_create(realm->heap, window->prototypes[BIND_IMAGE_BITMAP]);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(image);
	vm_heap_barrier(realm->heap, &object->cell, image);

	/* Succeeded: the ImageBitmap. */
	*result = vm_value_cell(object);
	return 0;
}

/*
 * Makes another ImageBitmap of an ImageBitmap's picture (structuredClone).
 * Returns 0, or ENOMEM.
 */
int
bind_image_bitmap_clone(
	struct vm_realm *realm,
	const struct bind_image_bitmap *image,
	vm_value *result)
{
	struct bind_window *window;
	struct bind_image_bitmap *made;
	struct img_bitmap copy;
	int status;

	/* The picture held once more, in an ImageBitmap of its own. */
	window = bind_window_of(realm);
	status = image_bitmap_share(window->host.canvas_reclaim, &image->bitmap, &copy);
	if (status != 0)
		return status;
	status = bind_image_bitmap_make(realm, &copy, image->origin_clean, result);
	if (status != 0)
		return status;
	made = bind_image_bitmap_of(*result);
	made->straight = image->straight;

	/* Succeeded: the copy. */
	return 0;
}

/*
 * Holds an ImageBitmap's picture once more, for a message that another heap
 * reads.  Returns 0, or ENOMEM.
 */
int
bind_image_bitmap_picture(
	struct vm_realm *realm,
	const struct bind_image_bitmap *image,
	struct img_bitmap *copy)
{
	struct bind_window *window;
	int status;

	/* The same pixels, held once more where they can be. */
	window = bind_window_of(realm);
	status = image_bitmap_share(window->host.canvas_reclaim, &image->bitmap, copy);
	if (status != 0)
		return status;

	/* Succeeded: the picture. */
	return 0;
}

/*
 * Lets go of an ImageBitmap's picture (close, or a transfer); it has no size
 * afterwards.  A second time does nothing.
 */
void
bind_image_bitmap_detach(
	struct vm_heap *heap,
	struct bind_image_bitmap *image)
{
	/* The pixels go at once, not at the collector's next pass. */
	if (image->detached)
		return;
	image_bitmap_drop(heap, image);
	image->detached = 1;
}

/*
 * Adds the natives of createImageBitmap to the prelude's natives.
 *
 * Returns 0, or the error of making one of them.
 */
int
bind_image_bitmap_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	vm_value natives_value;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	natives_value = vm_value_cell(natives);
	vm_pin_argument(realm->heap, &natives_value);

	/* Whether a value is a picture source. */
	status = js_builtin_function(realm, "bitmapIsSource", 1, image_bitmap_native_is_source, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "bitmapIsSource", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The ImageBitmap of one. */
	status = js_builtin_function(realm, "bitmapMake", IMAGE_BITMAP_MAKE_ARGUMENTS, image_bitmap_native_make, NULL, &function);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = js_builtin_value(realm, vm_object_of(natives_value), "bitmapMake", vm_value_cell(function), JS_BUILTIN_METHOD);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the prelude has the natives. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Gives an ImageBitmap its picture, which it takes over (*taken is emptied).
 * Every picture an ImageBitmap holds comes through here and goes through
 * image_bitmap_drop.
 */
static void
image_bitmap_hold(
	struct vm_heap *heap,
	struct bind_image_bitmap *image,
	struct img_bitmap *taken)
{
	size_t bytes;

	/* The pixels move to the ImageBitmap. */
	image->bitmap = *taken;
	memset(taken, 0, sizeof(*taken));

	/* The heap counts them. */
	bytes = canvas_picture_bytes(&image->bitmap);
	bind_external_tell(heap, &image->told, bytes);
}

/* Lets go of an ImageBitmap's picture, leaving it empty (an empty one is left as it is). */
static void
image_bitmap_drop(
	struct vm_heap *heap,
	struct bind_image_bitmap *image)
{
	/* The pixels, or one hold on them; the heap counts them no more. */
	bind_external_tell(heap, &image->told, 0);
	img_bitmap_release(&image->bitmap);
}

#if VM_HEAP_NEW
/* Lets go of the picture of a dead ImageBitmap native body. */
static void
image_bitmap_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	struct bind_image_bitmap *image;

	/* A closed one has let go already. */
	image = (struct bind_image_bitmap *)(void *)native;
	image_bitmap_drop(heap, image);
}

/* Reports the external picture bytes currently accounted for by an ImageBitmap body. */
static size_t
image_bitmap_external(
	const struct vm_native *native)
{
	const struct bind_image_bitmap *image;

	/* Reads the byte count told to the heap without modifying heap state. */
	image = (const struct bind_image_bitmap *)(const void *)native;
	return image->told;
}
#else
/* Lets go of the picture of a dead ImageBitmap. */
static void
image_bitmap_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct bind_image_bitmap *image;

	/* A closed one has let go already. */
	image = (struct bind_image_bitmap *)cell;
	image_bitmap_drop(heap, image);
}
#endif

/* Finds the ImageBitmap a method's this value stands for, throwing a TypeError otherwise. */
static int
image_bitmap_this(
	struct vm_realm *realm,
	vm_value this_value,
	struct bind_image_bitmap **image)
{
	int status;

	/* The ImageBitmap, or the error of a member on the wrong object. */
	*image = bind_image_bitmap_of(this_value);
	if (*image == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: it is found. */
	return 0;
}

/* Reports the picture's width, 0 once closed (width). */
static int
image_bitmap_width_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_image_bitmap *image;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The ImageBitmap. */
	status = image_bitmap_this(realm, this_value, &image);
	if (status != 0)
		return status;

	/* Succeeded: the width (a released picture has none). */
	*result = vm_value_int32(image->bitmap.width);
	return 0;
}

/* Reports the picture's height, 0 once closed (height). */
static int
image_bitmap_height_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_image_bitmap *image;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The ImageBitmap. */
	status = image_bitmap_this(realm, this_value, &image);
	if (status != 0)
		return status;

	/* Succeeded: the height (a released picture has none). */
	*result = vm_value_int32(image->bitmap.height);
	return 0;
}

/* Lets go of the picture (close). */
static int
image_bitmap_close_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_image_bitmap *image;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The ImageBitmap. */
	status = image_bitmap_this(realm, this_value, &image);
	if (status != 0)
		return status;

	/* Succeeded: it has no picture any more. */
	bind_image_bitmap_detach(realm->heap, image);
	*result = VM_VALUE_UNDEFINED;
	return 0;
}

/* Tells whether a value is a picture createImageBitmap takes from the page (bitmapIsSource). */
static int
image_bitmap_native_is_source(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int source;

	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(this_value);

	/* An element, an OffscreenCanvas or an ImageBitmap. */
	source = bind_canvas_is_picture(js_argument(args, count, 0));

	/* Succeeded: yes or no. */
	*result = VM_VALUE_FALSE;
	if (source)
		*result = VM_VALUE_TRUE;
	return 0;
}

/* Makes the ImageBitmap of a picture, as the head of this file says (bitmapMake). */
static int
image_bitmap_native_make(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct image_bitmap_shape shape;
	struct image_bitmap_source source;
	struct bind_image_bitmap *image;
	struct img_bitmap made;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The numbers first, so that no conversion runs while the picture is held. */
	*result = VM_VALUE_UNDEFINED;
	status = image_bitmap_read_shape(realm, args, count, &shape);
	if (status != 0)
		return status;

	/* The picture. */
	memset(&source, 0, sizeof(source));
	source.origin_clean = 1;
	status = image_bitmap_read_source(realm, args, count, shape.straight, &source);
	if (status != 0)
		return status;

	/* A vector picture with no natural size is taken only at a size asked (an element's, so nothing of its own to release). */
	if (source.sizeless && (shape.out_width == 0.0 || shape.out_height == 0.0)) {
		status = image_bitmap_refuse(realm, "The image source has no natural size.");
		return status;
	}

	/* The rectangle of it, at the size asked. */
	status = image_bitmap_render(realm, &source, &shape, &made);
	img_bitmap_release(&source.own);
	if (status != 0)
		return status;

	/* Succeeded: its ImageBitmap. */
	status = bind_image_bitmap_make(realm, &made, source.origin_clean, result);
	if (status != 0)
		return status;
	image = bind_image_bitmap_of(*result);
	image->straight = shape.straight;
	return 0;
}

/* Reads bitmapMake's numbers and flags, which the prelude has already converted. */
static int
image_bitmap_read_shape(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	struct image_bitmap_shape *shape)
{
	double numbers[7];
	unsigned index;
	int status;

	/* The rectangle, the size asked and the quality: arguments 5 to 11. */
	for (index = 0; index < 7U; index++) {
		status = vm_to_number(realm, js_argument(args, count, index + 5U), &numbers[index]);
		if (status != 0)
			return status;
	}
	shape->cropped = vm_to_boolean(js_argument(args, count, 4));
	shape->sx = numbers[0];
	shape->sy = numbers[1];
	shape->sw = numbers[2];
	shape->sh = numbers[3];
	shape->out_width = numbers[4];
	shape->out_height = numbers[5];
	shape->quality = (int)numbers[6];
	shape->flip = vm_to_boolean(js_argument(args, count, 12));
	shape->straight = vm_to_boolean(js_argument(args, count, 13));

	/* Succeeded: they are read. */
	return 0;
}

/*
 * Finds the picture bitmapMake takes its ImageBitmap from: the bytes it is
 * given, an ImageBitmap's, or the element's or OffscreenCanvas's.
 */
static int
image_bitmap_read_source(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int straight,
	struct image_bitmap_source *source)
{
	struct bind_image_bitmap *image;
	unsigned flags;
	vm_value value;
	int status;

	/* Pixels or an image file. */
	if (js_argument(args, count, 1) != VM_VALUE_UNDEFINED) {
		status = image_bitmap_read_bytes(realm, args, count, straight, source);
		if (status != 0)
			return status;
		return 0;
	}

	/* Another ImageBitmap, which may have been closed. */
	value = js_argument(args, count, 0);
	image = bind_image_bitmap_of(value);
	if (image != NULL) {
		if (image->detached) {
			status = image_bitmap_refuse(realm, "The image source is detached.");
			return status;
		}
		source->pixels = &image->bitmap;
		source->width = image->bitmap.width;
		source->height = image->bitmap.height;
		source->origin_clean = image->origin_clean;
		return 0;
	}

	/* An element or an OffscreenCanvas. */
	flags = 0;
	status = bind_canvas_picture(realm, value, "'createImageBitmap' on 'Window'", &source->pixels, &flags, &source->width, &source->height, &source->sizeless);
	if (status != 0)
		return status;
	if ((flags & BIND_PICTURE_TAINTED) != 0U)
		source->origin_clean = 0;

	/* Succeeded: the source's picture. */
	return 0;
}

/*
 * Makes the picture of the bytes bitmapMake was given: RGBA pixels of the
 * size given, or an image file decoded when the width is 0.
 */
static int
image_bitmap_read_bytes(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	int straight,
	struct image_bitmap_source *source)
{
	struct bind_window *window;
	unsigned char *bytes;
	size_t length;
	double width;
	double height;
	int typed;
	int status;

	/* The size, then the bytes (converting the numbers first: they do not run script for the prelude's numbers). */
	status = vm_to_number(realm, js_argument(args, count, 2), &width);
	if (status != 0)
		return status;
	status = vm_to_number(realm, js_argument(args, count, 3), &height);
	if (status != 0)
		return status;
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 1), &bytes, &length);
	if (!typed) {
		status = image_bitmap_refuse(realm, "The source data could not be read.");
		return status;
	}

	/* An image file. */
	if (width == 0.0) {
		status = img_decode(bytes, length, &source->own);
		if (status == ENOMEM)
			return status;
		if (status == 0 && source->own.partial) {
			img_bitmap_release(&source->own);
			status = EINVAL;
		}
		if (status != 0) {
			status = image_bitmap_refuse(realm, "The source image could not be decoded.");
			return status;
		}
	} else {
		/* An ImageData's pixels, which a detached buffer no longer has. */
		if (width * height * 4.0 > (double)length) {
			status = image_bitmap_refuse(realm, "The source data has been detached.");
			return status;
		}
		window = bind_window_of(realm);
		status = image_bitmap_from_rgba(window->host.canvas_reclaim, bytes, (int)width, (int)height, straight, &source->own);
		if (status == ENOMEM)
			return status;
		if (status != 0) {
			status = image_bitmap_refuse(realm, "The source image is too large.");
			return status;
		}
	}

	/* Succeeded: the picture is the source's own. */
	source->pixels = &source->own;
	source->width = source->own.width;
	source->height = source->own.height;
	return 0;
}

/* Makes a bitmap of RGBA bytes of straight alpha, a transparent pixel being transparent black unless straight keeps its colour.  Returns 0, EINVAL or ENOMEM. */
static int
image_bitmap_from_rgba(
	struct bind_canvas_reclaim *record,
	const unsigned char *rgba,
	int width,
	int height,
	int straight,
	struct img_bitmap *bitmap)
{
	const unsigned char *in;
	uint32_t alpha;
	size_t index;
	size_t count;
	int status;
	int retry;

	/* The bitmap, cleared. */
	status = img_bitmap_create(bitmap, width, height);
	retry = bind_reclaim_retry(record, status);
	if (retry) {
		status = img_bitmap_create(bitmap, width, height);
		bind_reclaim_retried(record, status);
	}
	if (status != 0)
		return status;

	/* Each pixel, its bytes packed as alpha, red, green and blue. */
	count = (size_t)width * (size_t)height;
	for (index = 0; index < count; index++) {
		in = rgba + index * 4U;
		alpha = in[3];
		if (alpha != 0U || straight)
			bitmap->pixels[index] = (alpha << 24) | ((uint32_t)in[0] << 16) | ((uint32_t)in[1] << 8) | (uint32_t)in[2];
	}

	/* Succeeded: the bitmap holds the pixels. */
	return 0;
}

/*
 * Makes the picture of an ImageBitmap from a source: the rectangle asked (or
 * the whole), at the size asked, turned over when asked.  Parts of the
 * rectangle outside the source are transparent.
 */
static int
image_bitmap_render(
	struct vm_realm *realm,
	const struct image_bitmap_source *source,
	const struct image_bitmap_shape *shape,
	struct img_bitmap *made)
{
	struct bind_window *window;
	struct image_bitmap_shape asked;
	double width;
	double height;
	int whole;
	int filled;
	int status;

	/* The rectangle: the whole picture, or the one given with its sides made positive. */
	asked = *shape;
	if (!asked.cropped) {
		asked.sx = 0.0;
		asked.sy = 0.0;
		asked.sw = (double)source->width;
		asked.sh = (double)source->height;
	}
	if (asked.sw < 0.0) {
		asked.sx += asked.sw;
		asked.sw = -asked.sw;
	}
	if (asked.sh < 0.0) {
		asked.sy += asked.sh;
		asked.sh = -asked.sh;
	}
	if (asked.sw <= 0.0 || asked.sh <= 0.0) {
		status = image_bitmap_refuse(realm, "The source image has no area.");
		return status;
	}

	/* The size: the rectangle's, or the one asked, a side not asked keeping the ratio. */
	width = asked.out_width;
	height = asked.out_height;
	if (width == 0.0 && height == 0.0) {
		width = asked.sw;
		height = asked.sh;
	} else if (height == 0.0) {
		height = ceil(asked.sh * width / asked.sw);
	} else if (width == 0.0) {
		width = ceil(asked.sw * height / asked.sh);
	}
	if (width > (double)CANVAS_SIDE_MAX || height > (double)CANVAS_SIDE_MAX || width * height > (double)IMG_PIXELS_MAX) {
		status = image_bitmap_refuse(realm, "The ImageBitmap would be too large.");
		return status;
	}

	/* A picture with no pixels of its own (a video a layer shows) cannot be taken. */
	if (source->pixels != NULL && source->pixels->pixels == NULL) {
		status = image_bitmap_refuse(realm, "The source image has no pixels.");
		return status;
	}

	/* Where the pixels below are collected for when they cannot be had. */
	window = bind_window_of(realm);

	/* The whole picture as it is, at its size: its pixels held once more (a bitmaprenderer's may not fill its canvas, and is drawn). */
	whole = asked.sx == 0.0 && asked.sy == 0.0 && asked.sw == (double)source->width && asked.sh == (double)source->height;
	filled = source->pixels != NULL && source->pixels->width == source->width && source->pixels->height == source->height;
	if (filled && whole && width == asked.sw && height == asked.sh && !asked.flip) {
		status = image_bitmap_share(window->host.canvas_reclaim, source->pixels, made);
		if (status != 0)
			return status;
		return 0;
	}

	/* A straight picture at its rectangle's size is copied, so that the colour of a transparent pixel stays. */
	if (asked.straight && source->pixels != NULL && filled && width == asked.sw && height == asked.sh) {
		status = image_bitmap_copy_straight(window->host.canvas_reclaim, source->pixels, &asked, (int)width, (int)height, made);
		if (status != 0)
			return status;
		return 0;
	}

	/* Otherwise drawn. */
	status = image_bitmap_draw(window->host.canvas_reclaim, source->pixels, &asked, (int)width, (int)height, made);
	if (status != 0)
		return status;

	/* Succeeded: the picture. */
	return 0;
}

/*
 * Makes *copy another bitmap of the same picture: the pixels held once more,
 * or copied when the source has no hold on them (an arena's) or is a cover's
 * picture, whose rows mean something else.  Returns 0, or ENOMEM.
 */
static int
image_bitmap_share(
	struct bind_canvas_reclaim *record,
	const struct img_bitmap *source,
	struct img_bitmap *copy)
{
	size_t count;
	int status;
	int retry;

	/* Held pixels: one hold more on them, and the same serial, so that a GPU keeps its picture. */
	if (source->hold != NULL && source->front_row == 0) {
		memset(copy, 0, sizeof(*copy));
		copy->pixels = source->pixels;
		copy->width = source->width;
		copy->height = source->height;
		copy->serial = source->serial;
		copy->hold = img_hold_retain(source);
		return 0;
	}

	/* Else the pixels copied. */
	status = img_bitmap_create(copy, source->width, source->height);
	retry = bind_reclaim_retry(record, status);
	if (retry) {
		status = img_bitmap_create(copy, source->width, source->height);
		bind_reclaim_retried(record, status);
	}
	if (status != 0)
		return status;
	count = (size_t)source->width * (size_t)source->height;
	memcpy(copy->pixels, source->pixels, count * sizeof(uint32_t));

	/* Succeeded: a picture of its own. */
	return 0;
}

/*
 * Copies the rectangle of a source into a new picture of its size, upside
 * down when flip asks; what lies outside the source is transparent black.
 * Returns 0 or ENOMEM.
 */
static int
image_bitmap_copy_straight(
	struct bind_canvas_reclaim *record,
	const struct img_bitmap *source,
	const struct image_bitmap_shape *shape,
	int width,
	int height,
	struct img_bitmap *made)
{
	int64_t left;
	int64_t top;
	int64_t line;
	int64_t column;
	int64_t from;
	int64_t across;
	int status;
	int retry;

	/* The picture, cleared. */
	status = img_bitmap_create(made, width, height);
	retry = bind_reclaim_retry(record, status);
	if (retry) {
		status = img_bitmap_create(made, width, height);
		bind_reclaim_retried(record, status);
	}
	if (status != 0)
		return status;

	/* Each pixel of the rectangle that the source has. */
	left = (int64_t)shape->sx;
	top = (int64_t)shape->sy;
	for (line = 0; line < height; line++) {
		from = top + line;
		if (shape->flip)
			from = top + height - 1 - line;
		if (from < 0 || from >= source->height)
			continue;
		for (column = 0; column < width; column++) {
			across = left + column;
			if (across < 0 || across >= source->width)
				continue;
			made->pixels[line * width + column] = source->pixels[from * source->width + across];
		}
	}

	/* Succeeded: the picture is the caller's. */
	return 0;
}

/*
 * Draws the rectangle of a source (NULL draws nothing) onto a transparent
 * picture of width by height, with the smoothing the quality asks, upside down
 * when flip asks, and gives the picture.  Returns 0 or ENOMEM.
 */
static int
image_bitmap_draw(
	struct bind_canvas_reclaim *record,
	const struct img_bitmap *source,
	const struct image_bitmap_shape *shape,
	int width,
	int height,
	struct img_bitmap *made)
{
	struct canvas_surface surface;
	int note;
	int status;

	/* A surface of its own, which keeps pixels rather than a record. */
	canvas_surface_init(&surface, 0);
	surface.will_read = 1;
	surface.reclaim = bind_reclaim;
	surface.retried = bind_reclaim_retried;
	surface.reclaim_context = record;
	(void)canvas_surface_reset(&surface, width, height);

	/* The pixels first: a drawing with none would be dropped, and the picture given blank once they could be had. */
	status = canvas_touch(&surface, 0, 0, width, height, 0, &note);
	if (status != 0) {
		canvas_surface_release(&surface);
		return ENOMEM;
	}

	/* Pixelated is no smoothing; low, medium and high are the context's qualities. */
	surface.state.smoothing = shape->quality != 0;
	surface.state.smoothing_quality = 0;
	if (shape->quality > 1)
		surface.state.smoothing_quality = shape->quality - 1;

	/* Upside down: the rows from the bottom up. */
	if (shape->flip) {
		surface.state.matrix.d = -1.0f;
		surface.state.matrix.f = (float)height;
	}

	/* The drawing, then the picture taken off the surface. */
	note = CANVAS_NOTE_NONE;
	if (source != NULL)
		canvas_draw_image(&surface, source, shape->sx, shape->sy, shape->sw, shape->sh, 0.0, 0.0, (double)width, (double)height, &note);
	status = canvas_surface_take(&surface, made);
	canvas_surface_release(&surface);
	if (status != 0)
		return status;

	/* Succeeded: the picture. */
	return 0;
}

/* Throws the InvalidStateError of a createImageBitmap that has no picture to give. */
static int
image_bitmap_refuse(
	struct vm_realm *realm,
	const char *why)
{
	char message[160];
	int status;

	/* The method's name, then why. */
	snprintf(message, sizeof(message), "Failed to execute 'createImageBitmap' on 'Window': %s", why);
	status = bind_throw_dom(realm, "InvalidStateError", message);
	return status;
}
