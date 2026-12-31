/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the OffscreenCanvas interface (offscreen.c), createImageBitmap
 * (image-bitmap.c) and the 2D context's binding (canvas.c) share: the cell
 * of an OffscreenCanvas, how it gets its context and gives its picture, and
 * how the picture of a source is found.  Only libbrowser's bindings include
 * it.
 */

#ifndef KEILAND_BROWSER_BIND_CANVAS_OFFSCREEN_H
#define KEILAND_BROWSER_BIND_CANVAS_OFFSCREEN_H

#include "bind/internal.h"

#include <stdint.h>

/* The kind of context an OffscreenCanvas has: none yet, the 2D one, a bitmaprenderer or a WebGL one. */
enum canvas_offscreen_mode {
	CANVAS_OFFSCREEN_NONE,
	CANVAS_OFFSCREEN_2D,
	CANVAS_OFFSCREEN_RENDERER,
	CANVAS_OFFSCREEN_WEBGL
};

/*
 * An OffscreenCanvas: its size, its context and its object.  The object's
 * listeners keep the cell (bind_listeners.payload), and the cell keeps the
 * object, so a context can give its canvas back.
 */
struct canvas_offscreen {
	struct vm_cell cell;
	struct vm_object *object;
	struct vm_object *context;
	enum canvas_offscreen_mode mode;
	uint64_t width;
	uint64_t height;
	/* Set once the canvas was transferred: it has no size and no context any more. */
	int detached;
	/* The placeholder its picture goes to (transferControlToOffscreen), or NULL. */
	struct vm_cell *placeholder;
	/* Set when the placeholder is in another agent: its picture goes over a message port (prelude/messaging.js). */
	int away;
	/* Set while it is in its window's list to deliver, and since its picture was drawn after the last delivery or taking. */
	int noted;
	int fresh;
	struct canvas_offscreen *noted_next;
};

/* The OffscreenCanvas a script value stands for; NULL for any other value (offscreen.c). */
struct canvas_offscreen *bind_canvas_offscreen_of(vm_value value);

/* The 2D context of an OffscreenCanvas that has none, made and attached to it (canvas.c). */
int bind_canvas_offscreen_context(struct vm_realm *realm, struct canvas_offscreen *offscreen, int alpha, int frequently, struct vm_object **made);

/* The canvas's width or height was set: its context starts again at the new size (canvas.c). */
void bind_canvas_offscreen_resized(struct vm_realm *realm, struct canvas_offscreen *offscreen);

/* The picture of an OffscreenCanvas with a context, taken off it, and whether it may be read (canvas.c). */
int bind_canvas_offscreen_take(struct vm_heap *heap, struct canvas_offscreen *offscreen, struct img_bitmap *taken, int *origin_clean);

/* A new OffscreenCanvas of the same size, and the old one left without a size (structuredClone's transfer; offscreen.c). */
int bind_canvas_offscreen_clone(struct vm_realm *realm, const struct canvas_offscreen *offscreen, vm_value *result);
void bind_canvas_offscreen_detach(struct canvas_offscreen *offscreen);

/* Whether a value is an <img>, <video> or <canvas> element, an OffscreenCanvas or an ImageBitmap (canvas.c). */
int bind_canvas_is_picture(vm_value value);

/* The picture createImageBitmap takes from an element or an OffscreenCanvas: NULL is a transparent one of the size; *sizeless says that a vector picture has no natural size (canvas.c). */
int bind_canvas_picture(struct vm_realm *realm, vm_value value, const char *call, const struct img_bitmap **bitmap, unsigned *flags, int *width, int *height, int *sizeless);

/*
 * The picture WebGL uploads from an element or an OffscreenCanvas, as
 * bind_canvas_picture finds it, but one that is not there (not loaded,
 * broken, without area, without a frame) gives *ready 0 and throws nothing
 * (canvas.c).  An <img>'s vector picture drawn again at another size is put
 * in *drawn, which the caller starts empty and releases when done with
 * *bitmap; one too large to draw adds BIND_PICTURE_TOO_LARGE to *flags, and
 * one with no size at all BIND_PICTURE_SIZELESS.
 */
int bind_canvas_upload_picture(struct vm_realm *realm, vm_value value, struct img_bitmap *drawn, const struct img_bitmap **bitmap, unsigned *flags, int *width, int *height, int *ready);

/* The width and height a canvas element's attributes give (canvas.c). */
void bind_canvas_size(const struct dom_element *element, int *width, int *height);

/* The width and height of an OffscreenCanvas as a picture's, which hold no more than an int (canvas.c). */
void bind_canvas_offscreen_size(const struct canvas_offscreen *offscreen, int *width, int *height);

/* The picture an OffscreenCanvas with a context shows, held once more (no pixels when transparent), with the size its canvas takes (canvas.c). */
int bind_canvas_offscreen_snapshot(struct vm_realm *realm, struct canvas_offscreen *offscreen, struct img_bitmap *made, int *width, int *height, int *origin_clean);

#endif
