/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the OffscreenCanvas interface (offscreen.c) and the 2D context's
 * binding (canvas.c) share: the cell of an OffscreenCanvas, how the one
 * makes the other its context, and how a value is told to be an
 * OffscreenCanvas.  Only libbrowser's bindings include it.
 */

#ifndef KEILAND_BROWSER_BIND_CANVAS_OFFSCREEN_H
#define KEILAND_BROWSER_BIND_CANVAS_OFFSCREEN_H

#include "bind/internal.h"

#include <stdint.h>

/* The kind of context an OffscreenCanvas has: none yet, or the 2D one. */
enum canvas_offscreen_mode {
	CANVAS_OFFSCREEN_NONE,
	CANVAS_OFFSCREEN_2D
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
};

/* The OffscreenCanvas a script value stands for; NULL for any other value (offscreen.c). */
struct canvas_offscreen *bind_canvas_offscreen_of(vm_value value);

/* The 2D context of an OffscreenCanvas that has none, made and attached to it (canvas.c). */
int bind_canvas_offscreen_context(struct vm_realm *realm, struct canvas_offscreen *offscreen, int alpha, int frequently, struct vm_object **made);

/* The canvas's width or height was set: its context starts again at the new size (canvas.c). */
void bind_canvas_offscreen_resized(struct vm_realm *realm, struct canvas_offscreen *offscreen);

#endif
