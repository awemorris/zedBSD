/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebGL context of a build without one (the Windows port, and the host
 * tests that link the engine's objects alone): WebGL is never shown, so
 * getContext gives no context, and every call of bind/webgl.h does nothing.
 */

#include "bind/webgl.h"

#include <errno.h>

/*
 * Tells whether WebGL is shown: never.
 */
int
bind_webgl_shown(void)
{
	/* Succeeded: it is not. */
	return 0;
}

/*
 * Tells whether a word of getContext names a WebGL: never.
 */
int
bind_webgl_kind(
	const struct vm_string *kind)
{
	UNUSED_PARAMETER(kind);

	/* Succeeded: none does. */
	return 0;
}

/*
 * Finds the WebGL context a context object is: no object is one.
 */
struct bind_webgl *
bind_webgl_of(
	const struct vm_object *context)
{
	UNUSED_PARAMETER(context);

	/* Succeeded: none. */
	return NULL;
}

/*
 * Makes no context.
 */
int
bind_webgl_make(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value options,
	struct vm_object **made)
{
	UNUSED_PARAMETER(cover);
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(options);

	/* Succeeded: none is made. */
	*made = NULL;
	return 0;
}

/*
 * Makes no context.
 */
int
bind_webgl_offscreen_make(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	vm_value options,
	struct vm_object **made)
{
	UNUSED_PARAMETER(cover);
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(offscreen);
	UNUSED_PARAMETER(options);

	/* Succeeded: none is made. */
	*made = NULL;
	return 0;
}

/*
 * There is no picture to take.
 */
int
bind_webgl_offscreen_taken(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	struct img_bitmap *taken)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(offscreen);
	UNUSED_PARAMETER(taken);

	/* Succeeded: no context has a picture. */
	return EINVAL;
}

/*
 * There is no picture that was given.
 */
void
bind_webgl_offscreen_delivered(
	struct canvas_offscreen *offscreen)
{
	UNUSED_PARAMETER(offscreen);
}

/*
 * Gives no picture.
 */
const struct img_bitmap *
bind_webgl_shown_picture(
	struct bind_webgl *webgl,
	int width,
	int height)
{
	UNUSED_PARAMETER(webgl);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);

	/* Succeeded: none. */
	return NULL;
}

/*
 * Gives no picture of a drawing buffer.
 */
const struct img_bitmap *
bind_webgl_picture(
	struct vm_realm *realm,
	struct bind_webgl *webgl)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(webgl);

	/* Succeeded: none. */
	return NULL;
}

/*
 * There is no context to start again.
 */
void
bind_webgl_reset(
	struct vm_realm *realm,
	struct bind_webgl *webgl)
{
	UNUSED_PARAMETER(realm);
	UNUSED_PARAMETER(webgl);
}

/*
 * There is no picture to give.
 */
int
bind_webgl_deliver(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);

	/* Succeeded: nothing. */
	return 0;
}

/*
 * There is no picture to wait for.
 */
int
bind_webgl_behind(
	const struct bind_window *window)
{
	UNUSED_PARAMETER(window);

	/* Succeeded: no callback waits. */
	return 0;
}

/*
 * No picture ever runs.
 */
int
bind_webgl_busy(
	void *host)
{
	UNUSED_PARAMETER(host);

	/* Succeeded: nothing to wait for. */
	return 0;
}

/*
 * There is no context to close.
 */
void
bind_webgl_process(
	struct vm_heap *heap)
{
	UNUSED_PARAMETER(heap);
}

/*
 * There is no context to close.
 */
void
bind_webgl_forget(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);
}

/*
 * There is no context to close.
 */
void
bind_webgl_leave(
	void *host)
{
	UNUSED_PARAMETER(host);
}

/*
 * No site is refused what none is given.
 */
void
bind_webgl_page_loaded(
	struct bind_window *window)
{
	UNUSED_PARAMETER(window);
}

/*
 * No context is current.
 */
void
bind_webgl_turn_end(
	void)
{
	/* Nothing to leave. */
	return;
}

/*
 * No object has the members of the interface, which is not shown.
 */
int
bind_webgl_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	UNUSED_PARAMETER(this_value);
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Every receiver is another object. */
	*result = VM_VALUE_UNDEFINED;
	status = bind_throw_illegal(realm);

	/* Reports the throw. */
	return status;
}

/*
 * No object has the attributes of the interface, which is not shown.
 */
int
bind_webgl_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* As an operation does. */
	status = bind_webgl_call(realm, this_value, args, count, result);

	/* Reports the throw. */
	return status;
}
