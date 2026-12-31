/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * texImage2D and texSubImage2D of the page's pictures: an <img>, an <image>
 * of an svg, a <canvas>, a <video>, an OffscreenCanvas, an ImageBitmap or an
 * ImageData.  A picture of another origin throws SecurityError before
 * anything is uploaded, so that a WebGL canvas needs no origin of its own; a
 * picture that is not there records INVALID_VALUE.  The layer (webgl/)
 * checks the rest and writes the pixels in the format and type asked.
 *
 * An ImageData is read through the prelude's own reader, which runs no script
 * of the page's.  From the moment a picture is found to the layer's call
 * nothing runs that could take it.
 */

#include "bind/webgl-internal.h"

#include "bind/canvas-offscreen.h"
#include "js/builtin.h"
#include "js/js.h"

#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int webgl_picture_record(struct vm_realm *realm, const vm_value *value, vm_value *record);
static int webgl_picture_member(struct vm_realm *realm, const vm_value *record, const char *name, vm_value *value);
static int webgl_picture_side(struct vm_realm *realm, const vm_value *record, const char *name, vm_value *value, GLsizei *side);
static int webgl_picture_data(struct webgl_call *call, size_t at, struct webgl_picture *picture, uint32_t **copy);
static void webgl_picture_give(const struct webgl_call *call, const struct webgl_picture *picture, int sub);
static void webgl_picture_none(const struct webgl_call *call, int sub);

/*
 * Tells in *found whether an argument is a picture that texImage2D takes: one
 * that drawImage takes, or an ImageData.
 */
int
bind_webgl_picture_check(
	struct webgl_call *call,
	size_t at,
	int *found)
{
	struct vm_realm *realm;
	vm_value record;
	size_t mark;
	int is_picture;
	int status;

	/* An element, an OffscreenCanvas or an ImageBitmap. */
	*found = 0;
	realm = call->realm;
	is_picture = bind_canvas_is_picture(call->values[at]);
	if (is_picture) {
		*found = 1;
		return 0;
	}

	/* An ImageData, which the prelude tells apart. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &record);
	status = webgl_picture_record(realm, &call->values[at], &record);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	*found = vm_value_is_object(record);

	/* Succeeded: whether it is one. */
	return vm_pin_return(realm->heap, mark, 0);
}

/*
 * Uploads the picture of an argument, to a level (sub 0) or to a rectangle of
 * one.  Throws SecurityError for a picture of another origin.
 */
int
bind_webgl_picture_upload(
	struct webgl_call *call,
	int sub)
{
	struct bind_image_bitmap *image;
	const struct img_bitmap *bitmap;
	struct img_bitmap drawn;
	struct webgl_picture picture;
	uint32_t *copy;
	unsigned flags;
	vm_value value;
	size_t at;
	int is_picture;
	int width;
	int height;
	int ready;
	int lost;
	int status;

	/* A lost context does nothing, and throws nothing either. */
	lost = webgl_context_lost(call->context);
	if (lost)
		return 0;

	/* The source is the last argument of either form. */
	at = 5U;
	if (sub)
		at = 6U;
	value = call->values[at];
	memset(&picture, 0, sizeof(picture));
	copy = NULL;

	/* An ImageBitmap has its colours and rows settled when it was made. */
	image = bind_image_bitmap_of(value);
	if (image != NULL) {
		if (image->detached) {
			webgl_refuse_picture(call->context, call->name);
			return 0;
		}
		if (!image->origin_clean) {
			status = bind_throw_dom(call->realm, "SecurityError", "The ImageBitmap is of another origin.");
			return status;
		}
		if (image->bitmap.pixels == NULL) {
			webgl_refuse_picture(call->context, call->name);
			return 0;
		}
		picture.pixels = image->bitmap.pixels;
		picture.width = image->bitmap.width;
		picture.height = image->bitmap.height;
		picture.settled = 1;
		picture.multiplied = !image->straight;
		webgl_picture_give(call, &picture, sub);
		return 0;
	}

	/* An ImageData's bytes, which are copied as colours. */
	is_picture = bind_canvas_is_picture(value);
	if (!is_picture) {
		status = webgl_picture_data(call, at, &picture, &copy);
		if (status != 0)
			return status;
		if (copy == NULL) {
			webgl_refuse_picture(call->context, call->name);
			return 0;
		}
		webgl_picture_give(call, &picture, sub);
		free(copy);
		return 0;
	}

	/* An element's or an OffscreenCanvas's picture; its origin is judged before whether it is there. */
	memset(&drawn, 0, sizeof(drawn));
	status = bind_canvas_upload_picture(call->realm, value, &drawn, &bitmap, &flags, &width, &height, &ready);
	if (status != 0) {
		img_bitmap_release(&drawn);
		return status;
	}
	if ((flags & BIND_PICTURE_TAINTED) != 0U) {
		img_bitmap_release(&drawn);
		status = bind_throw_dom(call->realm, "SecurityError", "The image source is of another origin.");
		return status;
	}
	if ((flags & BIND_PICTURE_TOO_LARGE) != 0U) {
		img_bitmap_release(&drawn);
		webgl_refuse_picture_size(call->context, call->name);
		return 0;
	}
	if ((flags & BIND_PICTURE_SIZELESS) != 0U) {
		img_bitmap_release(&drawn);
		webgl_picture_none(call, sub);
		return 0;
	}
	if (!ready) {
		img_bitmap_release(&drawn);
		webgl_refuse_picture(call->context, call->name);
		return 0;
	}

	/* Gives the layer the pixels, then lets go of a picture drawn for this upload. */
	if (bitmap != NULL)
		picture.pixels = bitmap->pixels;
	picture.width = width;
	picture.height = height;
	webgl_picture_give(call, &picture, sub);
	img_bitmap_release(&drawn);

	/* Succeeded: the picture was given to the layer. */
	return 0;
}

/*
 * Gives in *record the ImageData's record of a value, or null when the value
 * is no ImageData.  value and record are pinned slots.
 */
static int
webgl_picture_record(
	struct vm_realm *realm,
	const vm_value *value,
	vm_value *record)
{
	struct bind_window *window;
	vm_value helpers;
	vm_value reader;
	vm_value key;
	size_t mark;
	int status;

	/* Without the prelude's helpers there is no ImageData to read. */
	*record = VM_VALUE_NULL;
	window = bind_window_of(realm);
	if (window->clone_prelude == NULL)
		return 0;

	/* The prelude's reader of an ImageData. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &helpers);
	vm_pin_local(realm->heap, &reader);
	helpers = vm_value_cell(window->clone_prelude);
	key = vm_key_from_ascii(realm->heap, "readImageData");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_get(realm, helpers, key, &reader);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The record, or null for another value. */
	status = vm_call(realm, reader, VM_VALUE_UNDEFINED, value, 1U, record);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: what the value is. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads a property of an ImageData's record into a pinned slot; the record's properties are its own data. */
static int
webgl_picture_member(
	struct vm_realm *realm,
	const vm_value *record,
	const char *name,
	vm_value *value)
{
	vm_value key;
	int status;

	/* The key, which never moves. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	status = vm_get(realm, *record, key, value);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* Reads a side of an ImageData's record, which the constructor made a number. */
static int
webgl_picture_side(
	struct vm_realm *realm,
	const vm_value *record,
	const char *name,
	vm_value *value,
	GLsizei *side)
{
	int32_t number;
	int status;

	/* The property, then its number. */
	status = webgl_picture_member(realm, record, name, value);
	if (status != 0)
		return status;
	status = vm_to_int32(realm, *value, &number);
	if (status != 0)
		return status;
	*side = (GLsizei)number;

	/* Succeeded: the side. */
	return 0;
}

/*
 * Copies an ImageData's bytes (red, green, blue, alpha) as colours of the
 * layer's kind, keeping the colour of a transparent pixel.  *copy is NULL for
 * an ImageData whose bytes are gone; the caller frees it.
 */
static int
webgl_picture_data(
	struct webgl_call *call,
	size_t at,
	struct webgl_picture *picture,
	uint32_t **copy)
{
	struct vm_realm *realm;
	vm_value record;
	vm_value member;
	const unsigned char *in;
	unsigned char *bytes;
	uint32_t *colours;
	uint64_t wanted;
	size_t length;
	size_t count;
	size_t index;
	size_t mark;
	int typed;
	int status;

	/* The record and its sides. */
	*copy = NULL;
	realm = call->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &record);
	vm_pin_local(realm->heap, &member);
	status = webgl_picture_record(realm, &call->values[at], &record);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = webgl_picture_side(realm, &record, "width", &member, &picture->width);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = webgl_picture_side(realm, &record, "height", &member, &picture->height);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = webgl_picture_member(realm, &record, "data", &member);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The bytes are taken after the last call that may collect; a detached buffer has none. */
	bytes = NULL;
	length = 0U;
	typed = js_typed_bytes(member, &bytes, &length);
	wanted = (uint64_t)picture->width * (uint64_t)picture->height * 4U;
	if (!typed || length == 0U || (uint64_t)length != wanted)
		return vm_pin_return(realm->heap, mark, 0);
	count = (size_t)picture->width * (size_t)picture->height;
	colours = malloc(count * sizeof(*colours));
	if (colours == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Each pixel, its bytes packed as alpha, red, green and blue. */
	for (index = 0U; index < count; index++) {
		in = bytes + index * 4U;
		colours[index] = ((uint32_t)in[3] << 24) | ((uint32_t)in[0] << 16) | ((uint32_t)in[1] << 8) | (uint32_t)in[2];
	}
	picture->pixels = colours;
	*copy = colours;

	/* Succeeded: the picture is the caller's copy. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Gives a picture to the layer, with the arguments of the form the page called. */
static void
webgl_picture_give(
	const struct webgl_call *call,
	const struct webgl_picture *picture,
	int sub)
{
	const union webgl_argument *argument;

	/* texSubImage2D(target, level, x, y, format, type, source) or texImage2D(target, level, internalformat, format, type, source). */
	argument = call->arguments;
	if (sub) {
		webgl_tex_sub_image_picture(call->context, argument[0].number, argument[1].integer, argument[2].integer, argument[3].integer, argument[4].number, argument[5].number, picture);
		return;
	}
	webgl_tex_image_picture(call->context, argument[0].number, argument[1].integer, argument[2].integer, argument[3].number, argument[4].number, picture);
}

/* Tells the layer the source of the form the page called has no size at all. */
static void
webgl_picture_none(
	const struct webgl_call *call,
	int sub)
{
	const union webgl_argument *argument;

	/* The same arguments as webgl_picture_give takes. */
	argument = call->arguments;
	if (sub) {
		webgl_tex_sub_image_sizeless(call->context, argument[0].number, argument[1].integer);
		return;
	}
	webgl_tex_image_sizeless(call->context, argument[0].number, argument[1].integer, argument[2].integer, argument[3].number, argument[4].number);
}
