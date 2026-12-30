/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bitmaprenderer context (ImageBitmapRenderingContext) of a canvas or an
 * OffscreenCanvas: the picture given to it last, which the canvas shows
 * without copying its pixels.  Only libbrowser's bindings include it.
 */

#ifndef KEILAND_BROWSER_BIND_CANVAS_RENDERER_H
#define KEILAND_BROWSER_BIND_CANVAS_RENDERER_H

#include "bind/canvas-offscreen.h"

/* The bitmaprenderer context of a canvas or an OffscreenCanvas: the picture given to it last. */
struct canvas_renderer;

/* Makes the context of an element or an OffscreenCanvas (one of the two) that has none, and attaches it.  Returns 0, or ENOMEM. */
int bind_canvas_renderer_make(struct vm_realm *realm, struct dom_element *element, struct canvas_offscreen *offscreen, int alpha, struct vm_object **made);

/* The renderer a canvas's context object is; NULL for a 2D context's. */
struct canvas_renderer *bind_canvas_renderer_of(struct vm_object *context);

/* The picture as a script reads it, NULL for none; *origin_clean says whether it may be read. */
const struct img_bitmap *bind_canvas_renderer_picture(const struct canvas_renderer *renderer, int *origin_clean);

/* The picture as the page shows it, of the natural size width by height; NULL for none. */
const struct img_bitmap *bind_canvas_renderer_shown(struct canvas_renderer *renderer, int width, int height);

/* The picture on a transparent one of a size, its top left corner kept (*made holds no pixels when there is no picture); 0, or ENOMEM. */
int bind_canvas_renderer_composed(const struct canvas_renderer *renderer, int width, int height, struct img_bitmap *made);

/* Takes the picture off the renderer, which is empty then: 0, or ENOENT when it has none. */
int bind_canvas_renderer_take(struct vm_heap *heap, struct canvas_renderer *renderer, struct img_bitmap *taken, int *origin_clean);

#endif
