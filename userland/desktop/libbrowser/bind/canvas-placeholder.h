/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The placeholder a canvas element becomes once its drawing went to an
 * OffscreenCanvas (transferControlToOffscreen): it shows the picture that
 * came last from it.  Only libbrowser's bindings include it.
 */

#ifndef KEILAND_BROWSER_BIND_CANVAS_PLACEHOLDER_H
#define KEILAND_BROWSER_BIND_CANVAS_PLACEHOLDER_H

#include "bind/canvas-offscreen.h"

/* The placeholder a canvas becomes once its drawing went to an OffscreenCanvas: the picture that came last. */
struct canvas_placeholder;

/* Makes a canvas element with no context a placeholder, and gives the OffscreenCanvas of its size.  Returns 0, or ENOMEM. */
int bind_canvas_placeholder_make(struct vm_realm *realm, struct dom_element *element, int width, int height, vm_value *result);

/* The placeholder a canvas's context object is; NULL for another. */
struct canvas_placeholder *bind_canvas_placeholder_of(const struct vm_object *context);

/* The picture that came last, NULL for none; *origin_clean says whether it may be read. */
const struct img_bitmap *bind_canvas_placeholder_picture(const struct canvas_placeholder *placeholder, int *origin_clean);

/* The picture as the page shows it, of the natural size width by height; NULL for none. */
const struct img_bitmap *bind_canvas_placeholder_shown(struct canvas_placeholder *placeholder, int width, int height);

/*
 * Gives a placeholder a new picture, which it takes over (NULL: a transparent one) with the size its canvas has from now on.
 * The attributes of the canvas follow, and the page is told.  Returns 0, or ENOMEM.
 */
int bind_canvas_placeholder_put(struct vm_realm *realm, struct canvas_placeholder *placeholder, struct img_bitmap *taken, int width, int height, int origin_clean);

/* Notes that an OffscreenCanvas with a placeholder was drawn on or resized: the window's next rendering update delivers it. */
void bind_canvas_placeholder_note(struct vm_realm *realm, struct canvas_offscreen *offscreen);

/* Delivers what was noted in a window (its rendering update, after the animation frame callbacks).  Returns 0, or ENOMEM. */
int bind_canvas_placeholders_deliver(struct bind_window *window);

#endif
