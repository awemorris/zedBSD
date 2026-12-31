/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebGL context (WebGLRenderingContext) of a canvas element or an
 * OffscreenCanvas, as the rest of libbrowser's bindings see it.  webgl.c is
 * the context, webgl-call.c the conversion of a page's arguments,
 * webgl-state.c, webgl-buffer.c, webgl-texture.c, webgl-framebuffer.c,
 * webgl-program.c and webgl-uniform.c its operations and webgl-object.c the
 * page's objects; webgl-none.c answers every call of this header in a build
 * that has no WebGL (the Windows port and the host tests that link the
 * engine's objects alone).  This header names no EGL or OpenGL ES.
 */

#ifndef KEILAND_BROWSER_BIND_WEBGL_H
#define KEILAND_BROWSER_BIND_WEBGL_H

#include "bind/internal.h"
#include "vm/gc.h"

/* The state behind a WebGLRenderingContext: a body that never moves. */
struct bind_webgl;

/* An OffscreenCanvas (bind/canvas-offscreen.h). */
struct canvas_offscreen;

/* Tells whether BROWSER_WEBGL asks for WebGL; the environment is read once in the process. */
int bind_webgl_shown(void);

/* Tells whether a word of getContext names a WebGL this build gives. */
int bind_webgl_kind(const struct vm_string *kind);

/* The WebGL context a canvas's context object is; NULL for another kind of context's object. */
struct bind_webgl *bind_webgl_of(const struct vm_object *context);

/*
 * Makes the context of a canvas element that has none, and attaches it.  *made
 * is NULL when it cannot be made (the reason goes to the console) and when a
 * script made one while the attributes were read; the element's context tells
 * which.  cover is that of the native getContext: at the most contexts a heap
 * may have, a collection with it frees those the page let go.  May run script.
 * 0, ENOMEM or VM_THROWN.
 */
int bind_webgl_make(struct vm_cover cover, struct vm_realm *realm, struct dom_element *element, vm_value options, struct vm_object **made);

/*
 * Makes the context of an OffscreenCanvas that has none, and attaches it, as
 * bind_webgl_make does.  *made stays NULL also when a script made a context
 * or transferred the canvas while the attributes were read; the canvas tells
 * which.  May run script.  0, ENOMEM or VM_THROWN.
 */
int bind_webgl_offscreen_make(struct vm_cover cover, struct vm_realm *realm, struct canvas_offscreen *offscreen, vm_value options, struct vm_object **made);

/*
 * Takes the picture of an OffscreenCanvas's WebGL context
 * (transferToImageBitmap): taken is the drawing buffer as a picture of the
 * canvas's size, transparent when it cannot be read, and every attachment is
 * cleared before the next use, whatever the attributes say.  0, EINVAL for a
 * size that has no picture, or ENOMEM.
 */
int bind_webgl_offscreen_taken(struct vm_realm *realm, struct canvas_offscreen *offscreen, struct img_bitmap *taken);

/*
 * The picture of an OffscreenCanvas's WebGL context was given to its
 * placeholder: a drawing buffer that is not preserved is cleared before the
 * next use, and nothing waits to be delivered.
 */
void bind_webgl_offscreen_delivered(struct canvas_offscreen *offscreen);

/* The picture as the page shows it, of the natural size width by height; NULL for none. */
const struct img_bitmap *bind_webgl_shown_picture(struct bind_webgl *webgl, int width, int height);

/*
 * The picture of the drawing buffer as it is now, with its colours not
 * multiplied by alpha and at the canvas's size, read back from the GPU; NULL
 * when there is none (a lost context, one the page left, or no memory), which
 * is transparent.  It is the canvas's own and stays until the next call, the
 * next picture the page is given or a change of the canvas.  The canvas's
 * context is left current: a caller with a context of its own begins it
 * again.
 */
const struct img_bitmap *bind_webgl_picture(struct vm_realm *realm, struct bind_webgl *webgl);

/* The canvas's width or height was set: at a new size the context starts again, its picture transparent. */
void bind_webgl_reset(struct vm_realm *realm, struct bind_webgl *webgl);

/* The rendering update: gives the page what the window's contexts drew.  0, or ENOMEM. */
int bind_webgl_deliver(struct bind_window *window);

/* Closes the contexts of a heap the collector let go; the caller runs the heap's scripts. */
void bind_webgl_process(struct vm_heap *heap);

/*
 * A top-level page of the window's origin was loaded: a site refused a WebGL
 * context after one loss of the device is given one again.
 */
void bind_webgl_page_loaded(struct bind_window *window);

/* Closes the contexts of a window that is detached. */
void bind_webgl_forget(struct bind_window *window);

/*
 * Tells whether a picture a page is to be given still runs on the device: a
 * caller that stands in for the display waits for it (page/script.c).
 */
int bind_webgl_busy(void *host);

/* Closes the contexts of a page that goes. */
void bind_webgl_leave(void *host);

/* Ends the calling thread's turn with its agent: no context stays current on it. */
void bind_webgl_turn_end(void);

/* The natives of bind/surface.inc: an operation, and an attribute's getter. */
int bind_webgl_call(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
int bind_webgl_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

#endif
