/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebGL context of a canvas element or an OffscreenCanvas
 * (WebGLRenderingContext), over the layer of webgl/webgl.h: getContext, the
 * picture the page shows, the picture a script takes of the canvas and the
 * closing.
 *
 * The context's object has a body that never moves, which keeps its canvas
 * and the picture the page shows of it.  What the layer gave (the context,
 * whose calls are made on one thread at a time) is kept apart in a record on
 * a list of the process, for a finalizer cannot close a context: it only
 * parts the record from its body, and the thread that runs the heap's scripts
 * closes it at its next break (bind_webgl_process, or the next context it
 * makes).  A window or a page that goes closes its records at once.  A
 * context that drew gives the page its picture at the next rendering update,
 * as a shared image the canvas shows without its pixels passing through the
 * processor.
 *
 * An OffscreenCanvas is not composited: its drawing buffer goes on as it is,
 * and only one with a placeholder gives it away at a rendering update
 * (canvas-placeholder.c).
 *
 * A script that takes the canvas as a picture (toDataURL, drawImage and the
 * like) is given the drawing buffer read back into pixels, which the body
 * keeps until the next such call or the next change of the canvas.
 */

#include "bind/webgl.h"
#include "bind/webgl-internal.h"

#include "base/os-error.h"
#include "base/thread.h"
#include "bind/canvas-offscreen.h"
#include "bind/canvas-placeholder.h"
#include "bind/surface.h"
#include "gpu/share.h"
#include "image/image.h"
#include "paint/shared-image.h"

#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most contexts of one heap that draw at once; one more loses the one used longest ago. */
#define WEBGL_CONTEXTS_MOST	16U

/*
 * Every context's record of the process, from its making until it is closed,
 * and the count of the calls of bind_webgl_deliver, both under this lock.  No
 * EGL is called and nothing is allocated in a heap under it.
 */
static struct wb_static_mutex webgl_lock = WB_STATIC_MUTEX_INIT;
static struct webgl_record *webgl_records;
static uint32_t webgl_round;

/*
 * Whether the environment asks for WebGL (BROWSER_WEBGL=1 or 2).  Read once
 * in the process, under webgl_environment_once, and never changed.
 */
static struct wb_once webgl_environment_once = WB_ONCE_INIT;
static int webgl_environment;

#if VM_HEAP_NEW
_Static_assert(offsetof(struct bind_webgl, cell) == offsetof(struct vm_native, cell),
	       "bind_webgl cell matches vm_native");
_Static_assert(offsetof(struct bind_webgl, native_object) == offsetof(struct vm_native, object),
	       "bind_webgl native_object matches vm_native");
#endif

static void webgl_environment_read(void *argument);
static int webgl_asked_read(struct vm_realm *realm, vm_value options, struct webgl_asked *asked);
static int webgl_flag_read(struct vm_realm *realm, vm_value options, const char *name, int *flag);
static int webgl_power_read(struct vm_realm *realm, vm_value options, enum webgl_power *power);
static int webgl_context_make(struct vm_cover cover, struct vm_realm *realm, struct dom_element *element, struct canvas_offscreen *offscreen, vm_value options, struct vm_object **made);
static void webgl_owner_size(const struct dom_element *element, const struct canvas_offscreen *offscreen, int *width, int *height);
static int webgl_record_make(struct vm_cover cover, struct bind_window *window, int width, int height, const struct webgl_asked *asked, struct webgl_record **made);
static int webgl_context_open(struct vm_cover cover, struct bind_window *window, struct gpu_share *share, const struct webgl_attributes *asked, uint32_t width, uint32_t height, struct webgl_context **context);
static void webgl_room_make(struct vm_cover cover, struct bind_window *window);
static size_t webgl_drawing_list(const struct vm_heap *heap, struct webgl_record **list, size_t capacity, struct webgl_record **oldest);
static int webgl_refusal_tell(struct vm_realm *realm, struct dom_element *element, struct canvas_offscreen *offscreen, const char *line);
static void webgl_refusal_line(char *line, size_t capacity, const char *refused, int error);
static int webgl_object_make(struct vm_realm *realm, struct dom_element *element, struct canvas_offscreen *offscreen, const struct webgl_asked *asked, struct webgl_record *record, struct vm_object **made);
static void webgl_trace(struct vm_visitor *visitor, struct vm_cell *cell);
#if VM_HEAP_NEW
static void webgl_finalize_native(struct vm_heap *heap, struct vm_native *native);
static size_t webgl_external(const struct vm_native *native);
#else
static void webgl_finalize(struct vm_heap *heap, struct vm_cell *cell);
#endif
static void webgl_part(struct bind_webgl *webgl);
static void webgl_record_close(struct webgl_record *record);
static void webgl_close_dead(const struct vm_heap *heap);
static void webgl_close_matching(const struct bind_window *window, const void *host);
static void webgl_report_call(void *owner, const char *function, GLenum error, const char *message);
static const char *webgl_error_name(GLenum error);
static void webgl_size_apply(struct bind_webgl *webgl, uint32_t width, uint32_t height);
static void webgl_picture_drop(struct bind_webgl *webgl);
static void webgl_readback_drop(struct bind_webgl *webgl);
static void webgl_readback_convert(const unsigned char *rgba, uint32_t width, uint32_t height, int premultiplied, struct img_bitmap *picture);
static uint32_t webgl_unmultiply(uint32_t colour, uint32_t alpha);
static void webgl_changed(struct bind_window *window, struct bind_webgl *webgl, int resized);
static int webgl_picture_deliver(struct webgl_record *record, int noted);
static int webgl_picture_begin(struct webgl_record *record);
static int webgl_picture_take(struct webgl_record *record);

#if VM_HEAP_NEW
/*
 * The shared native body class of a WebGL context: its cell traces its
 * canvas, lets go of the pictures and parts the record at its end, reports the
 * bytes of the picture read back, and never moves (the layout holds the
 * address of the shown bitmap).
 */
static const struct vm_native_class webgl_class = {
	{ "webgl", webgl_trace, NULL, VM_CELL_NATIVE, NULL, NULL, NULL },
	NULL,
	webgl_finalize_native,
	webgl_external,
	0U
};
#else
/*
 * The state of a WebGL context: its cell traces its canvas, lets go of the
 * picture and parts the record at its end, and never moves (the layout holds
 * the address of the shown bitmap).
 */
static const struct vm_cell_type webgl_type = { "webgl", webgl_trace, webgl_finalize, VM_CELL_PRETENURE };
#endif

/*
 * Tells whether BROWSER_WEBGL asks for WebGL.
 */
int
bind_webgl_shown(void)
{
	/* The environment, read once. */
	wb_once_run(&webgl_environment_once, webgl_environment_read, NULL);

	/* Succeeded: its answer. */
	return webgl_environment;
}

/*
 * Tells whether a word of getContext names a WebGL this build gives.
 */
int
bind_webgl_kind(
	const struct vm_string *kind)
{
	int shown;
	int first;
	int experimental;

	/* None while WebGL is hidden. */
	shown = bind_webgl_shown();
	if (!shown)
		return 0;

	/* WebGL 1, by its two names. */
	first = vm_string_equal_ascii(kind, "webgl");
	experimental = vm_string_equal_ascii(kind, "experimental-webgl");
	if (first || experimental)
		return 1;

	/* Succeeded: another word. */
	return 0;
}

/*
 * Finds the WebGL context a context object is; NULL for another kind.
 */
struct bind_webgl *
bind_webgl_of(
	const struct vm_object *context)
{
	const struct vm_object *object;
	struct vm_cell *cell;
	int is_cell;

	/* The cell behind the object, which says its kind by its type. */
	object = vm_const_object_now(context);
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell)
		return NULL;
	cell = vm_value_as_cell(object->internal);
#if VM_HEAP_NEW
	if (cell->type != &webgl_class.cell)
		return NULL;
#else
	if (cell->type != &webgl_type)
		return NULL;
#endif

	/* Succeeded: the context's body. */
	return (struct bind_webgl *)cell;
}

/*
 * Makes the context of a canvas element that has none.  *made is NULL when
 * it cannot be made and when a script made a context while the attributes
 * were read.  0, ENOMEM or VM_THROWN.
 */
int
bind_webgl_make(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct dom_element *element,
	vm_value options,
	struct vm_object **made)
{
	int status;

	/* The context of an element. */
	status = webgl_context_make(cover, realm, element, NULL, options, made);
	if (status != 0)
		return status;

	/* Succeeded: the context, or none. */
	return 0;
}

/*
 * Makes the context of an OffscreenCanvas that has none.
 */
int
bind_webgl_offscreen_make(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	vm_value options,
	struct vm_object **made)
{
	int status;

	/* The context of an OffscreenCanvas. */
	status = webgl_context_make(cover, realm, NULL, offscreen, options, made);
	if (status != 0)
		return status;

	/* Succeeded: the context, or none. */
	return 0;
}

/*
 * Takes the picture off an OffscreenCanvas's WebGL context.
 */
int
bind_webgl_offscreen_taken(
	struct vm_realm *realm,
	struct canvas_offscreen *offscreen,
	struct img_bitmap *taken)
{
	struct bind_webgl *webgl;
	const struct img_bitmap *picture;
	int width;
	int height;
	int error;

	/* The canvas's context. */
	memset(taken, 0, sizeof(*taken));
	webgl = bind_webgl_of(offscreen->context);
	if (webgl == NULL)
		return EINVAL;

	/* The drawing buffer read back moves to the caller; one that cannot be read is transparent. */
	picture = bind_webgl_picture(realm, webgl);
	if (picture != NULL) {
		*taken = webgl->picture;
		memset(&webgl->picture, 0, sizeof(webgl->picture));
		bind_external_tell(webgl->heap, &webgl->told, 0U);
	} else {
		bind_canvas_offscreen_size(offscreen, &width, &height);
		error = img_bitmap_create(taken, width, height);
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0)
			return EINVAL;
	}

	/* The drawing buffer goes back to its first values. */
	if (webgl->record != NULL)
		webgl_context_taken(webgl->record->context);

	/* Succeeded: the picture is the caller's. */
	return 0;
}

/*
 * The picture of an OffscreenCanvas's WebGL context went to its placeholder.
 */
void
bind_webgl_offscreen_delivered(
	struct canvas_offscreen *offscreen)
{
	struct bind_webgl *webgl;

	/* The canvas's context, still open. */
	webgl = bind_webgl_of(offscreen->context);
	if (webgl == NULL || webgl->record == NULL)
		return;

	/* The layer keeps a preserved buffer and clears another before its next use; the copy read back goes. */
	webgl_context_shown(webgl->record->context);
	webgl_readback_drop(webgl);
}

/*
 * Gives the picture as the page shows it, of the natural size width by
 * height; NULL for none.
 */
const struct img_bitmap *
bind_webgl_shown_picture(
	struct bind_webgl *webgl,
	int width,
	int height)
{
	/* None before the first presented picture, or after a resize. */
	if (!webgl->has)
		return NULL;

	/* Laid out at the canvas's size. */
	webgl->shown.has_natural = 1;
	webgl->shown.natural_width = width;
	webgl->shown.natural_height = height;

	/* Succeeded: the bitmap the page shows. */
	return &webgl->shown;
}

/*
 * Reads the drawing buffer back as it is now and gives it as a picture of the
 * canvas's size, with straight alpha; NULL for none.
 */
const struct img_bitmap *
bind_webgl_picture(
	struct vm_realm *realm,
	struct bind_webgl *webgl)
{
	struct webgl_record *record;
	struct webgl_attributes attributes;
	unsigned char *rgba;
	uint32_t width;
	uint32_t height;
	size_t bytes;
	int canvas_width;
	int canvas_height;
	int error;

	UNUSED_PARAMETER(realm);

	/* The picture given before goes; a closed context has none. */
	webgl_readback_drop(webgl);
	record = webgl->record;
	if (record == NULL)
		return NULL;

	/* A canvas resized by its attributes has a buffer of the new size first, as at a draw. */
	webgl_size_fit(webgl);

	/* The picture at the canvas's size; one of no area, or too large for pixels, is none. */
	webgl_owner_size(webgl->element, webgl->offscreen, &canvas_width, &canvas_height);
	error = img_bitmap_create(&webgl->picture, canvas_width, canvas_height);
	if (error != 0)
		return NULL;

	/* Room for the drawing buffer's pixels, which may be fewer than the canvas's. */
	webgl_context_size(record->context, &width, &height);
	bytes = (size_t)width * (size_t)height * 4U;
	rgba = malloc(bytes);
	if (rgba == NULL) {
		img_bitmap_release(&webgl->picture);
		return NULL;
	}

	/* Read back from the GPU; a lost context has nothing. */
	error = webgl_read_picture(record->context, rgba, bytes);
	if (error != 0) {
		free(rgba);
		img_bitmap_release(&webgl->picture);
		return NULL;
	}

	/* As a picture: the top row first, with straight alpha. */
	webgl_context_attributes(record->context, &attributes);
	webgl_readback_convert(rgba, width, height, attributes.premultiplied_alpha, &webgl->picture);
	free(rgba);

	/* The heap counts the pixels until they are dropped. */
	bytes = (size_t)canvas_width * (size_t)canvas_height * sizeof(*webgl->picture.pixels);
	bind_external_tell(webgl->heap, &webgl->told, bytes);

	/* Succeeded: the picture. */
	return &webgl->picture;
}

/*
 * The canvas's width or height was set: at a new size the drawing buffer is
 * made again at that size and the picture is transparent; at the same size
 * nothing changes, neither the picture nor the context's state.
 */
void
bind_webgl_reset(
	struct vm_realm *realm,
	struct bind_webgl *webgl)
{
	struct bind_window *window;
	int width;
	int height;

	/* The buffer of a context still open, when the size is another one. */
	if (webgl->record != NULL) {
		webgl_owner_size(webgl->element, webgl->offscreen, &width, &height);
		if ((uint32_t)width == webgl->record->width && (uint32_t)height == webgl->record->height)
			return;
		webgl_size_apply(webgl, (uint32_t)width, (uint32_t)height);
	}

	/* The picture goes, and the page lays the canvas out again. */
	webgl_picture_drop(webgl);
	window = bind_window_of(realm);
	webgl_changed(window, webgl, 1);
}

/*
 * The rendering update: each context of the window gives the page the picture
 * it submitted before, once the device finished it, and submits the one drawn
 * since.  Nothing waits for the device.  A canvas outside the document is not
 * composited: it keeps what it drew, and stays noted until an update finds it
 * inside.  0, or ENOMEM.
 */
int
bind_webgl_deliver(
	struct bind_window *window)
{
	struct webgl_record *record;
	uint32_t round;
	int connected;
	int noted;
	int waiting;
	int asked;
	int status;
	int error;
	int result;

	/* The marks go first: a context that draws from here on waits for the next update. */
	window->webgl_noted = 0;
	window->webgl_behind = 0;
	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return 0;
	webgl_round++;
	round = webgl_round;

	/* One record with a drawing or a picture running after another; the lock is let go while the layer works. */
	result = 0;
	for (;;) {
		for (record = webgl_records; record != NULL; record = record->next) {
			if (record->window != window || (!record->noted && !record->flying))
				continue;
			if (record->round == round || record->body == NULL)
				continue;
			break;
		}
		if (record == NULL)
			break;
		record->round = round;

		/* A canvas outside the document keeps its note, its drawing and its picture. */
		connected = dom_is_connected(&record->body->element->node);
		if (!connected)
			continue;
		noted = record->noted;
		record->noted = 0;
		wb_static_mutex_unlock(&webgl_lock);

		status = webgl_picture_deliver(record, noted);
		if (status != 0)
			result = status;

		(void)wb_static_mutex_lock(&webgl_lock);
	}

	/* What is left: a later update takes what runs and submits what was drawn, and a window behind the device says so. */
	waiting = 0;
	asked = 0;
	for (record = webgl_records; record != NULL; record = record->next) {
		if (record->window != window || record->body == NULL)
			continue;
		if (!record->noted && !record->flying)
			continue;
		connected = dom_is_connected(&record->body->element->node);
		if (!connected) {
			waiting = 1;
			continue;
		}
		asked = 1;
		if (record->noted && record->flying)
			window->webgl_behind = 1;
	}
	wb_static_mutex_unlock(&webgl_lock);

	/* A canvas outside the document is looked at again by a later update, and asks for none of its own. */
	if (waiting || asked)
		window->webgl_noted = 1;
	if (asked)
		(void)bind_rendering_request(window);

	/* Succeeded: every picture that could be given was. */
	return result;
}

/*
 * Tells whether the window's animation callbacks wait for the device: a canvas
 * was drawn again while its picture still ran.
 */
int
bind_webgl_behind(
	const struct bind_window *window)
{
	return window->webgl_behind;
}

/*
 * Tells whether a picture of a canvas in the page's document was submitted and
 * not yet given to the page.  A canvas outside it is given nothing and counts
 * for nothing.
 */
int
bind_webgl_busy(
	void *host)
{
	struct webgl_record *record;
	int connected;
	int busy;
	int error;

	/* Looks at each of the page's. */
	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return 0;
	busy = 0;
	for (record = webgl_records; record != NULL && !busy; record = record->next) {
		if (record->host != host || !record->flying || record->body == NULL)
			continue;
		connected = dom_is_connected(&record->body->element->node);
		if (connected)
			busy = 1;
	}
	wb_static_mutex_unlock(&webgl_lock);

	/* Succeeded: whether there is a picture to wait for. */
	return busy;
}

/*
 * Closes the contexts of a heap that the collector let go, on the thread that
 * runs the heap's scripts.
 */
void
bind_webgl_process(
	struct vm_heap *heap)
{
	/* Every one of the heap's, of whichever page or frame. */
	webgl_close_dead(heap);
}

/*
 * After a collection made for memory: closes the heap's contexts it let go and
 * gives back the memory of the objects it let go in the contexts that live.
 */
void
webgl_reclaimed(
	struct vm_heap *heap)
{
	struct webgl_record *list[WEBGL_CONTEXTS_MOST];
	struct webgl_record *oldest;
	size_t count;
	size_t index;

	webgl_close_dead(heap);
	count = webgl_drawing_list(heap, list, WEBGL_CONTEXTS_MOST, &oldest);
	for (index = 0U; index < count; index++)
		webgl_context_collect(list[index]->context);
}

/*
 * Closes the contexts of a window that is detached.
 */
void
bind_webgl_forget(
	struct bind_window *window)
{
	webgl_close_matching(window, NULL);
}

/*
 * Closes the contexts of a page that goes.
 */
void
bind_webgl_leave(
	void *host)
{
	webgl_close_matching(NULL, host);
}

/*
 * Ends the calling thread's turn with its agent, whose next thread may draw
 * with any of the contexts, or close it.
 */
void
bind_webgl_turn_end(
	void)
{
	webgl_thread_leave();
}

/*
 * Makes the drawing buffer the canvas's size, when its attributes changed it
 * since the buffer was made.
 */
void
webgl_size_fit(
	struct bind_webgl *webgl)
{
	struct webgl_record *record;
	int width;
	int height;

	/* Nothing of a closed context. */
	record = webgl->record;
	if (record == NULL)
		return;

	/* The same size as before. */
	webgl_owner_size(webgl->element, webgl->offscreen, &width, &height);
	if ((uint32_t)width == record->width && (uint32_t)height == record->height)
		return;

	/* A new buffer, and no picture of the old size. */
	webgl_size_apply(webgl, (uint32_t)width, (uint32_t)height);
	webgl_picture_drop(webgl);
	webgl_changed(record->window, webgl, 1);
}

/*
 * Tells the heap the bytes of the drawing buffer and of the images that show
 * it, which are outside it; a closed context has none.
 */
void
webgl_drawing_weigh(
	struct bind_webgl *webgl)
{
	size_t bytes;

	/* What the context has now. */
	bytes = 0U;
	if (webgl->record != NULL)
		bytes = webgl_context_bytes(webgl->record->context);
	bind_external_tell(webgl->heap, &webgl->drawing_told, bytes);
}

/*
 * Notes that the context drew: the next rendering update gives the page its
 * picture.
 */
void
webgl_drawn_note(
	struct bind_webgl *webgl)
{
	struct webgl_record *record;
	int drawn;
	int error;

	/* Nothing of a closed context. */
	record = webgl->record;
	if (record == NULL)
		return;

	/* An OffscreenCanvas is not composited: its placeholder, when it has one, is given the picture. */
	if (webgl->offscreen != NULL) {
		drawn = webgl_context_pending(record->context);
		if (drawn)
			bind_canvas_placeholder_note(record->window->realm, webgl->offscreen);
		return;
	}

	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return;
	record->noted = 1;
	wb_static_mutex_unlock(&webgl_lock);

	/* The window looks for it at its update. */
	record->window->webgl_noted = 1;
	(void)bind_rendering_request(record->window);
}

/*
 * Writes on the console the refused calls the layer told of since the last
 * time.
 */
void
webgl_said_flush(
	struct bind_webgl *webgl)
{
	struct webgl_record *record;
	const char *line;
	size_t at;
	size_t length;

	/* Nothing of a closed context. */
	record = webgl->record;
	if (record == NULL)
		return;

	/* Each line ends with a zero byte. */
	for (at = 0; at < record->said.length; at += length + 1U) {
		line = (const char *)record->said.data + at;
		length = strlen(line);
		bind_console(record->window, BIND_CONSOLE_WARN, line);
	}
	wb_buffer_clear(&record->said);
}

/*
 * Makes the context of a canvas that has none: an element's, or an
 * OffscreenCanvas's (exactly one of the two is given).  *made stays NULL when
 * it cannot be made and when a script made a context while the attributes
 * were read.  0, ENOMEM or VM_THROWN.
 */
static int
webgl_context_make(
	struct vm_cover cover,
	struct vm_realm *realm,
	struct dom_element *element,
	struct canvas_offscreen *offscreen,
	vm_value options,
	struct vm_object **made)
{
	struct bind_window *window;
	struct webgl_record *record;
	struct webgl_asked asked;
	const char *reason;
	char line[256];
	int width;
	int height;
	int error;
	int status;

	/* What the page asks; reading it may run script. */
	*made = NULL;
	status = webgl_asked_read(realm, options, &asked);
	if (status != 0)
		return status;

	/* A script that ran meanwhile may have made the canvas's context, transferred it, or taken the window. */
	if (element != NULL && element->canvas_context != NULL)
		return 0;
	if (offscreen != NULL && offscreen->context != NULL)
		return 0;
	if (offscreen != NULL && offscreen->detached)
		return 0;
	window = bind_window_of(realm);
	if (window->detached)
		return 0;

	/* The contexts the collector let go are closed first, which frees their sessions. */
	webgl_close_dead(realm->heap);

	/* A page or a site whose work lost the device is given none. */
	reason = bind_webgl_refused(window);
	if (reason != NULL) {
		status = webgl_refusal_tell(realm, element, offscreen, reason);
		return status;
	}

	/* The layer's context and its record, at the size the canvas has. */
	webgl_owner_size(element, offscreen, &width, &height);
	error = webgl_record_make(cover, window, width, height, &asked, &record);
	if (error != 0) {
		webgl_refusal_line(line, sizeof(line), "made", error);
		status = webgl_refusal_tell(realm, element, offscreen, line);
		return status;
	}

	/* The object and its body, which the canvas keeps. */
	status = webgl_object_make(realm, element, offscreen, &asked, record, made);
	if (status != 0) {
		webgl_record_close(record);
		return status;
	}

	/* Succeeded: the context. */
	return 0;
}

/* The size of the canvas a context draws for: an element's attributes, or an OffscreenCanvas's sizes. */
static void
webgl_owner_size(
	const struct dom_element *element,
	const struct canvas_offscreen *offscreen,
	int *width,
	int *height)
{
	/* The element's, when there is one. */
	if (element != NULL) {
		bind_canvas_size(element, width, height);
		return;
	}

	/* The OffscreenCanvas's. */
	bind_canvas_offscreen_size(offscreen, width, height);
}

/* Reads once whether BROWSER_WEBGL asks for WebGL. */
static void
webgl_environment_read(
	void *argument)
{
	const char *value;

	UNUSED_PARAMETER(argument);

	/* 1 and 2 show it. */
	value = getenv("BROWSER_WEBGL");
	if (value == NULL)
		return;
	if (value[0] == '1' || value[0] == '2')
		webgl_environment = 1;
}

/* Reads the attributes of getContext's second argument, in the order of their names. */
static int
webgl_asked_read(
	struct vm_realm *realm,
	vm_value options,
	struct webgl_asked *asked)
{
	size_t mark;
	int status;

	/* The defaults. */
	memset(asked, 0, sizeof(*asked));
	asked->drawing.alpha = 1;
	asked->drawing.depth = 1;
	asked->drawing.antialias = 1;
	asked->drawing.premultiplied_alpha = 1;
	asked->power_preference = WEBGL_POWER_DEFAULT;

	/* The dictionary is read over scripts that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &options);

	status = webgl_flag_read(realm, options, "alpha", &asked->drawing.alpha);
	if (status == 0)
		status = webgl_flag_read(realm, options, "antialias", &asked->drawing.antialias);
	if (status == 0)
		status = webgl_flag_read(realm, options, "depth", &asked->drawing.depth);
	if (status == 0)
		status = webgl_flag_read(realm, options, "desynchronized", &asked->desynchronized);
	if (status == 0)
		status = webgl_flag_read(realm, options, "failIfMajorPerformanceCaveat", &asked->fail_if_major_performance_caveat);
	if (status == 0)
		status = webgl_power_read(realm, options, &asked->power_preference);
	if (status == 0)
		status = webgl_flag_read(realm, options, "premultipliedAlpha", &asked->drawing.premultiplied_alpha);
	if (status == 0)
		status = webgl_flag_read(realm, options, "preserveDrawingBuffer", &asked->drawing.preserve_drawing_buffer);
	if (status == 0)
		status = webgl_flag_read(realm, options, "stencil", &asked->drawing.stencil);
	if (status == 0)
		status = webgl_flag_read(realm, options, "xrCompatible", &asked->xr_compatible);

	/* Succeeded or thrown: what was read. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Reads one boolean attribute; an absent one keeps its default. */
static int
webgl_flag_read(
	struct vm_realm *realm,
	vm_value options,
	const char *name,
	int *flag)
{
	vm_value value;
	size_t mark;
	int present;
	int status;

	/* The member, when the dictionary has it, kept in a slot: its getter may collect after it gave it. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	status = bind_get_option(realm, options, name, &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (present)
		*flag = vm_to_boolean(value);

	/* Succeeded: the flag. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Reads powerPreference, whose word is one of three. */
static int
webgl_power_read(
	struct vm_realm *realm,
	vm_value options,
	enum webgl_power *power)
{
	struct vm_string *word;
	vm_value value;
	size_t mark;
	int present;
	int status;
	int is_default;
	int is_low;
	int is_high;

	/* The member, when the dictionary has it, kept in a slot: its getter may collect after it gave it. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &value);
	status = bind_get_option(realm, options, "powerPreference", &present, &value);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	if (!present)
		return vm_pin_return(realm->heap, mark, 0);

	/* Its word, compared before anything else runs. */
	status = bind_to_string(realm, value, &word);
	vm_pin_leave(realm->heap, mark);
	if (status != 0)
		return status;
	is_default = vm_string_equal_ascii(word, "default");
	is_low = vm_string_equal_ascii(word, "low-power");
	is_high = vm_string_equal_ascii(word, "high-performance");
	if (!is_default && !is_low && !is_high) {
		status = vm_throw_type_error(realm, "Failed to execute 'getContext' on 'HTMLCanvasElement': Failed to read the 'powerPreference' property from 'WebGLContextAttributes': The provided value is not a valid enum value of type WebGLPowerPreference.");
		return status;
	}
	if (is_low)
		*power = WEBGL_POWER_LOW;
	if (is_high)
		*power = WEBGL_POWER_HIGH;

	/* Succeeded: the preference. */
	return 0;
}

/*
 * Writes the origin a window's GPU session is kept for: its tuple, or
 * "null#<id>" for another (WebGL and WebGPU).
 */
void
bind_gpu_origin_write(
	const struct bind_window *window,
	char *text,
	size_t capacity)
{
	const struct bind_origin *origin;

	/* Origins of one tuple share a session; opaque ones are each their own. */
	origin = bind_window_origin(window);
	if (origin->kind == BIND_ORIGIN_TUPLE)
		(void)snprintf(text, capacity, "%s", origin->text);
	else
		(void)snprintf(text, capacity, "null#%llu", (unsigned long long)origin->id);
}

/* Opens a session of the window's origin and a context of the canvas's size, and makes its record. */
static int
webgl_record_make(
	struct vm_cover cover,
	struct bind_window *window,
	int width,
	int height,
	const struct webgl_asked *asked,
	struct webgl_record **made)
{
	struct webgl_record *record;
	struct webgl_context *context;
	struct gpu_share *share;
	int error;

	/* The process's maker of shared images; it may wait a moment for the view's device. */
	*made = NULL;
	error = gpu_share_process(&share);
	if (error != 0)
		return error;

	/* The context, at the canvas's size (the layer makes 0 into 1). */
	error = webgl_context_open(cover, window, share, &asked->drawing, (uint32_t)width, (uint32_t)height, &context);
	if (error != 0)
		return error;

	record = calloc(1U, sizeof(*record));
	if (record == NULL) {
		webgl_context_destroy(context);
		return ENOMEM;
	}
	record->context = context;
	record->heap = window->realm->heap;
	record->host = window->host.context;
	record->window = window;
	record->width = (uint32_t)width;
	record->height = (uint32_t)height;
	record->lineage = img_serial_next();
	record->asked = asked->drawing;
	wb_buffer_init(&record->said);
	webgl_context_report(context, webgl_report_call, record);

	/* Succeeded: a context no list holds yet. */
	*made = record;
	return 0;
}

/*
 * Makes a context in a session of the window's origin, which the context then
 * keeps; memory short is tried once more after a collection, once the contexts
 * it let go are closed.  Before one more than a heap may have is made, the one
 * used longest ago is lost.
 */
static int
webgl_context_open(
	struct vm_cover cover,
	struct bind_window *window,
	struct gpu_share *share,
	const struct webgl_attributes *asked,
	uint32_t width,
	uint32_t height,
	struct webgl_context **context)
{
	struct webgl_session *session;
	char origin[WEBGL_ORIGIN_TEXT];
	int error;
	int retry;
	int shortage;

	/* The session of the origin for the agent, which its heap stands for; sessions taken are freed by a collection too. */
	bind_gpu_origin_write(window, origin, sizeof(origin));
	error = webgl_session_open(share, window->realm->heap, origin, &session);
	shortage = error;
	if (error == EBUSY)
		shortage = ENOMEM;
	retry = bind_reclaim_retry(window->host.canvas_reclaim, shortage);
	if (retry) {
		webgl_reclaimed(window->realm->heap);
		error = webgl_session_open(share, window->realm->heap, origin, &session);
		shortage = error;
		if (error == EBUSY)
			shortage = ENOMEM;
		bind_reclaim_retried(window->host.canvas_reclaim, shortage);
	}
	if (error != 0)
		return error;

	/* Room among the heap's contexts, made only once the session is there. */
	webgl_room_make(cover, window);

	/* A context of WebGL 1. */
	error = webgl_context_create(session, 1U, asked, width, height, context);
	retry = bind_reclaim_retry(window->host.canvas_reclaim, error);
	if (retry) {
		webgl_reclaimed(window->realm->heap);
		error = webgl_context_create(session, 1U, asked, width, height, context);
		bind_reclaim_retried(window->host.canvas_reclaim, error);
	}

	/* The context keeps the session; without one it ends here. */
	webgl_session_close(session);
	return error;
}

/*
 * Loses the context of a heap used longest ago when the heap already has as
 * many drawing as it may: the contexts it let go are closed first, collecting
 * with the cover of getContext when it is given, so that none of them counts.
 * The one lost is not given back to the page.
 */
static void
webgl_room_make(
	struct vm_cover cover,
	struct bind_window *window)
{
	struct webgl_record *list[WEBGL_CONTEXTS_MOST];
	struct webgl_record *oldest;
	size_t count;

	webgl_close_dead(window->realm->heap);

	/* The contexts of the heap that draw, and the one used longest ago. */
	count = webgl_drawing_list(window->realm->heap, list, WEBGL_CONTEXTS_MOST, &oldest);
	if (count < WEBGL_CONTEXTS_MOST)
		return;

	/*
	 * The one collection not made through bind_reclaim_retry: only the cover of getContext lets a collection free the cells of contexts, which never move.
	 * Without it a context the page let go in this very callback would still count, and a live one would be lost in its place.
	 */
	if (cover.segment != 0U) {
		vm_heap_collect_covered(window->realm->heap, cover);
		webgl_reclaimed(window->realm->heap);
		count = webgl_drawing_list(window->realm->heap, list, WEBGL_CONTEXTS_MOST, &oldest);
		if (count < WEBGL_CONTEXTS_MOST)
			return;
	}

	/* A loss of the browser's own, which the page cannot ask back. */
	webgl_context_lose(oldest->context);
	oldest->by_page = 0;
	oldest->restorable = 0;
	oldest->restore_due = 0;
	if (oldest->body != NULL)
		webgl_drawing_weigh(oldest->body);
	bind_console(oldest->window, BIND_CONSOLE_WARN, "WebGL: too many contexts, the oldest one was lost.");
	bind_webgl_loss_look(oldest->window);
}

/*
 * Lists the records of a heap whose contexts draw (at most capacity, which is
 * the most there are) and gives the one used longest ago; only this heap's
 * thread closes or changes them after.
 */
static size_t
webgl_drawing_list(
	const struct vm_heap *heap,
	struct webgl_record **list,
	size_t capacity,
	struct webgl_record **oldest)
{
	struct webgl_record *record;
	uint64_t used;
	uint64_t oldest_used;
	size_t count;
	int lost;
	int error;

	*oldest = NULL;
	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return 0U;

	count = 0U;
	oldest_used = 0U;
	for (record = webgl_records; record != NULL && count < capacity; record = record->next) {
		if (record->heap != heap)
			continue;
		lost = webgl_context_lost(record->context);
		if (lost)
			continue;
		list[count] = record;
		count++;
		used = webgl_context_used(record->context);
		if (*oldest == NULL || used < oldest_used) {
			*oldest = record;
			oldest_used = used;
		}
	}

	wb_static_mutex_unlock(&webgl_lock);

	/* Succeeded: how many there are. */
	return count;
}

/* Says why getContext gives no context: on the console and by webglcontextcreationerror.  0, ENOMEM or VM_THROWN. */
static int
webgl_refusal_tell(
	struct vm_realm *realm,
	struct dom_element *element,
	struct canvas_offscreen *offscreen,
	const char *line)
{
	struct bind_window *window;
	int status;

	/* The console, then the canvas's listeners, which may run script. */
	window = bind_window_of(realm);
	bind_console(window, BIND_CONSOLE_WARN, line);
	status = bind_webgl_creation_error(realm, element, offscreen, line);

	/* Succeeded or thrown: the page was told. */
	return status;
}

/* Writes the line that says why a context cannot be made or restored. */
static void
webgl_refusal_line(
	char *line,
	size_t capacity,
	const char *refused,
	int error)
{
	const char *reason;

	/* Sessions taken by other sites (or agents) are told as such. */
	if (error == EBUSY) {
		(void)snprintf(line, capacity, "Too many sites use WebGL.");
		return;
	}

	/* One line. */
	reason = wb_os_error_text(error);
	(void)snprintf(line, capacity, "WebGL: the context cannot be %s (%s)", refused, reason);
}

/*
 * Makes the context's object and body, puts the record on the list and gives
 * the object to the canvas.  0, ENOMEM or VM_THROWN.
 */
static int
webgl_object_make(
	struct vm_realm *realm,
	struct dom_element *element,
	struct canvas_offscreen *offscreen,
	const struct webgl_asked *asked,
	struct webgl_record *record,
	struct vm_object **made)
{
	struct bind_webgl *webgl;
	struct vm_object *prototype;
	struct vm_object *carrier;
	vm_value object;
	uint32_t number;
	size_t mark;
	size_t at;
	int status;
	int error;

	/* The prototype of the interface. */
	status = bind_surface_number("WebGLRenderingContext", &number);
	if (status != 0)
		return status;
	status = bind_surface_prototype(record->window, number, &prototype);
	if (status != 0)
		return status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	object = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &object);

	/* Its object. */
	object = vm_value_cell(vm_object_create(realm->heap, prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* The body; nothing collects between its making and the object holding it. */
#if VM_HEAP_NEW
	webgl = (struct bind_webgl *)(void *)vm_native_new(realm->heap, &webgl_class, sizeof(*webgl));
#else
	webgl = vm_heap_alloc(realm->heap, &webgl_type, sizeof(*webgl));
#endif
	if (webgl == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	webgl->element = element;
	webgl->offscreen = offscreen;
	webgl->record = NULL;
	memset(&webgl->shown, 0, sizeof(webgl->shown));
	webgl->has = 0;
	webgl->heap = realm->heap;
	memset(&webgl->picture, 0, sizeof(webgl->picture));
	webgl->told = 0;
	webgl->drawing_told = 0;
	webgl->desynchronized = asked->desynchronized;
	webgl->fail_if_major_performance_caveat = asked->fail_if_major_performance_caveat;
	webgl->power_preference = asked->power_preference;
	webgl->xr_compatible = asked->xr_compatible;
	for (at = 0U; at < WEBGL_EXTENSIONS; at++)
		webgl->extensions[at] = VM_VALUE_UNDEFINED;
	webgl->loss_task = VM_VALUE_UNDEFINED;
	webgl->lost_operation = 0;
	webgl->generation = 0U;
	webgl->vertex_array_prototype = VM_VALUE_UNDEFINED;
	carrier = vm_object_of(object);
	carrier->kind = VM_KIND_PLATFORM;
#if VM_HEAP_NEW
	vm_write(realm->heap, carrier, &carrier->internal, vm_value_cell(webgl));
#else
	carrier->internal = vm_value_cell(webgl);
	vm_heap_barrier(realm->heap, &carrier->cell, webgl);
#endif

	/* The function a loss is told by, made now so that noticing a loss makes nothing. */
	status = bind_webgl_loss_task_make(record->window->realm, webgl);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* On the list, with its body, where the window's end finds it. */
	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	record->body = webgl;
	record->next = webgl_records;
	webgl_records = record;
	webgl->record = record;
	wb_static_mutex_unlock(&webgl_lock);

	/* The heap weighs the drawing buffer and its images. */
	webgl_drawing_weigh(webgl);

	/* The canvas keeps the object. */
	if (element != NULL) {
		element->canvas_context = vm_object_of(object);
		dom_node_barrier(&element->node, vm_object_of(object));
	} else {
		offscreen->context = vm_object_of(object);
		offscreen->mode = CANVAS_OFFSCREEN_WEBGL;
		vm_heap_barrier(realm->heap, &offscreen->cell, vm_object_of(object));
	}

	/* Succeeded: the context. */
	*made = vm_object_of(object);
	return vm_pin_return(realm->heap, mark, 0);
}

/* Marks the canvas the context belongs to, its extensions' objects and its task. */
static void
webgl_trace(
	struct vm_visitor *visitor,
	struct vm_cell *cell)
{
	struct bind_webgl *webgl;

	/* The canvas's cell: the element's, or the OffscreenCanvas's. */
	webgl = (struct bind_webgl *)cell;
	if (webgl->element != NULL)
		vm_visit_fixed(visitor, &webgl->element->node.cell);
	if (webgl->offscreen != NULL)
		vm_visit_fixed(visitor, &webgl->offscreen->cell);

	/* The values it keeps. */
	vm_visit_values(visitor, webgl->extensions, WEBGL_EXTENSIONS);
	vm_visit_value(visitor, &webgl->loss_task);
	vm_visit_value(visitor, &webgl->vertex_array_prototype);
}

#if VM_HEAP_NEW
/* Lets go of a collected context's body. */
static void
webgl_finalize_native(
	struct vm_heap *heap,
	struct vm_native *native)
{
	UNUSED_PARAMETER(heap);

	/* The body's picture and record. */
	webgl_part((struct bind_webgl *)(void *)native);
}

/* Tells the bytes a body keeps outside the heap. */
static size_t
webgl_external(
	const struct vm_native *native)
{
	const struct bind_webgl *webgl;

	/* The picture read back and the drawing buffer, as the heap was told. */
	webgl = (const struct bind_webgl *)(const void *)native;

	/* Succeeded: its bytes. */
	return webgl->told + webgl->drawing_told;
}
#else
/* Lets go of a collected context's body. */
static void
webgl_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	UNUSED_PARAMETER(heap);

	/* The body's picture and record. */
	webgl_part((struct bind_webgl *)cell);
}
#endif

/* Parts a body from its record, which is closed later, and lets its pictures go. */
static void
webgl_part(
	struct bind_webgl *webgl)
{
	int error;

	/* No EGL here: the record only forgets the body. */
	error = wb_static_mutex_lock(&webgl_lock);
	if (error == 0) {
		if (webgl->record != NULL)
			webgl->record->body = NULL;
		wb_static_mutex_unlock(&webgl_lock);
	}
	webgl->record = NULL;
	webgl_drawing_weigh(webgl);
	webgl_picture_drop(webgl);
}

/* Closes a record that is off the list, on the thread that runs its heap's scripts. */
static void
webgl_record_close(
	struct webgl_record *record)
{
	/* The session ends with its last context. */
	webgl_context_destroy(record->context);
	wb_buffer_release(&record->said);
	free(record);
}

/*
 * Gives the next record of a heap whose context went and whose loss no task
 * was given, marking it due and told; *queued says that another record of its
 * window is due, so its window has a task queued already.
 */
struct webgl_record *
webgl_record_lost_take(
	const struct vm_heap *heap,
	int *queued)
{
	struct webgl_record *record;
	struct webgl_record *other;
	int lost;
	int error;

	/* The first lost one with a body, not told of yet. */
	*queued = 0;
	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return NULL;
	for (record = webgl_records; record != NULL; record = record->next) {
		if (record->heap != heap || record->body == NULL || record->loss_told)
			continue;
		lost = webgl_context_lost(record->context);
		if (lost)
			break;
	}

	/* Due, and whether its window's task is queued already. */
	if (record != NULL) {
		for (other = webgl_records; other != NULL; other = other->next) {
			if (other->window == record->window && other->loss_due && other->body != NULL)
				*queued = 1;
		}
		record->loss_due = 1;
		record->loss_told = 1;
	}
	wb_static_mutex_unlock(&webgl_lock);

	/* Succeeded: the record, or NULL when none is left. */
	return record;
}

/*
 * Gives the next context of a window whose loss is due, which is due no
 * longer; NULL when there is none.
 */
struct bind_webgl *
webgl_record_due_take(
	const struct bind_window *window)
{
	struct webgl_record *record;
	struct bind_webgl *body;
	int error;

	/* The first due one of the window that keeps its body. */
	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return NULL;
	body = NULL;
	for (record = webgl_records; record != NULL; record = record->next) {
		if (record->window != window || !record->loss_due || record->body == NULL)
			continue;
		record->loss_due = 0;
		body = record->body;
		break;
	}
	wb_static_mutex_unlock(&webgl_lock);

	/* Succeeded: the context, or NULL when none is left. */
	return body;
}

/*
 * Gives the next record of a window whose restore is due, which is due no
 * longer; a restore asked while webglcontextlost is delivered waits for its
 * end.  NULL when there is none.
 */
struct webgl_record *
webgl_record_restore_take(
	const struct bind_window *window)
{
	struct webgl_record *record;
	int error;

	/* The first due one of the window that keeps its body. */
	error = wb_static_mutex_lock(&webgl_lock);
	if (error != 0)
		return NULL;
	for (record = webgl_records; record != NULL; record = record->next) {
		if (record->window != window || !record->restore_due || record->telling || record->body == NULL)
			continue;
		record->restore_due = 0;
		break;
	}
	wb_static_mutex_unlock(&webgl_lock);

	/* Succeeded: the record, or NULL when none is left. */
	return record;
}

/*
 * Makes the context of a record anew for the canvas's size now: the old one,
 * which lost its drawing buffer and its objects' memory, ends, and the
 * page's objects of it stay invalid.  The canvas shows nothing until it is
 * drawn again.  On failure the old context stays, lost, and the console and
 * line say why; 0 or why.
 */
int
webgl_record_restore(
	struct webgl_record *record,
	char *line,
	size_t capacity)
{
	struct bind_webgl *webgl;
	struct webgl_context *context;
	struct gpu_share *share;
	size_t at;
	int width;
	int height;
	int error;

	/* A new context in a session of the window's origin. */
	webgl = record->body;
	webgl_owner_size(webgl->element, webgl->offscreen, &width, &height);
	context = NULL;
	error = gpu_share_process(&share);
	if (error == 0)
		error = webgl_context_open(VM_COVER_NONE, record->window, share, &record->asked, (uint32_t)width, (uint32_t)height, &context);
	if (error != 0) {
		webgl_refusal_line(line, capacity, "restored", error);
		bind_console(record->window, BIND_CONSOLE_WARN, line);
		return error;
	}

	/* It takes the place of the lost one, which cuts the page's objects from the context. */
	webgl_context_destroy(record->context);
	record->context = context;
	record->flying = 0;
	record->width = (uint32_t)width;
	record->height = (uint32_t)height;
	record->loss_due = 0;
	record->loss_told = 0;
	record->by_page = 0;
	record->restorable = 0;
	wb_buffer_clear(&record->said);
	webgl_context_report(context, webgl_report_call, record);

	/* Every extension but WEBGL_lose_context is asked for anew, and the objects of before stop working. */
	webgl->generation++;
	for (at = 0U; at < WEBGL_EXTENSIONS; at++) {
		if (at == WEBGL_EXT_LOSE)
			continue;
		vm_write(webgl->heap, &webgl->cell, &webgl->extensions[at], VM_VALUE_UNDEFINED);
	}

	/* The heap weighs the new buffer. */
	webgl_drawing_weigh(webgl);

	/* The pictures of the lost context go, and the page lays the canvas out again. */
	webgl_picture_drop(webgl);
	webgl_changed(record->window, webgl, 1);

	/* Succeeded: the context is as when it was made. */
	return 0;
}

/* Closes a heap's records whose bodies the collector let go. */
static void
webgl_close_dead(
	const struct vm_heap *heap)
{
	struct webgl_record **link;
	struct webgl_record *record;
	int error;

	/* One at a time, each closed with the lock let go. */
	for (;;) {
		error = wb_static_mutex_lock(&webgl_lock);
		if (error != 0)
			return;
		for (link = &webgl_records; *link != NULL; link = &(*link)->next) {
			if ((*link)->body == NULL && (*link)->heap == heap)
				break;
		}
		record = *link;
		if (record != NULL)
			*link = record->next;
		wb_static_mutex_unlock(&webgl_lock);

		if (record == NULL)
			return;
		webgl_record_close(record);
	}
}

/* Closes the records of a window, or of a page, that goes. */
static void
webgl_close_matching(
	const struct bind_window *window,
	const void *host)
{
	struct webgl_record **link;
	struct webgl_record *record;
	struct bind_webgl *body;
	int error;

	/* One at a time, each closed with the lock let go. */
	for (;;) {
		error = wb_static_mutex_lock(&webgl_lock);
		if (error != 0)
			return;
		for (link = &webgl_records; *link != NULL; link = &(*link)->next) {
			if (window != NULL && (*link)->window == window)
				break;
			if (host != NULL && (*link)->host == host)
				break;
		}
		record = *link;
		body = NULL;
		if (record != NULL) {
			*link = record->next;
			body = record->body;
			if (body != NULL)
				body->record = NULL;
		}
		wb_static_mutex_unlock(&webgl_lock);

		if (record == NULL)
			return;

		/* A context that ends keeps no picture read back, and its buffer weighs nothing. */
		if (body != NULL) {
			webgl_drawing_weigh(body);
			webgl_readback_drop(body);
		}
		webgl_record_close(record);
	}
}

/* Keeps a refused call for the console; it comes in the middle of a call of the layer. */
static void
webgl_report_call(
	void *owner,
	const char *function,
	GLenum error,
	const char *message)
{
	struct webgl_record *record;
	const char *name;
	size_t before;
	int status;

	/* One line and its zero byte, or nothing when memory is short. */
	record = owner;
	name = webgl_error_name(error);
	before = record->said.length;
	status = wb_buffer_printf(&record->said, "WebGL: %s: %s: %s", name, function, message);
	if (status == 0)
		status = wb_buffer_append_byte(&record->said, 0U);
	if (status != 0)
		record->said.length = before;
}

/* The name of an error. */
static const char *
webgl_error_name(
	GLenum error)
{
	/* The errors the layer records. */
	switch (error) {
	case GL_INVALID_ENUM:
		return "INVALID_ENUM";
	case GL_INVALID_VALUE:
		return "INVALID_VALUE";
	case GL_INVALID_OPERATION:
		return "INVALID_OPERATION";
	case GL_OUT_OF_MEMORY:
		return "OUT_OF_MEMORY";
	case GL_INVALID_FRAMEBUFFER_OPERATION:
		return "INVALID_FRAMEBUFFER_OPERATION";
	default:
		break;
	}

	/* Succeeded: another one. */
	return "ERROR";
}

/* Gives the drawing buffer a size; without memory the old one stays. */
static void
webgl_size_apply(
	struct bind_webgl *webgl,
	uint32_t width,
	uint32_t height)
{
	struct webgl_record *record;
	int error;
	int retry;

	/* The size asked, so that a size that cannot be had is not tried at every call. */
	record = webgl->record;
	record->width = width;
	record->height = height;

	error = webgl_context_resize(record->context, width, height);
	retry = bind_reclaim_retry(record->window->host.canvas_reclaim, error);
	if (retry) {
		webgl_reclaimed(record->heap);
		error = webgl_context_resize(record->context, width, height);
		bind_reclaim_retried(record->window->host.canvas_reclaim, error);
	}

	/* The heap weighs the buffer the context has now. */
	webgl_drawing_weigh(webgl);

	/* A buffer refused because the context went is a loss to tell. */
	if (error == EIO)
		bind_webgl_loss_notice(webgl);
}

/* Lets the pictures go, which leaves the canvas transparent. */
static void
webgl_picture_drop(
	struct bind_webgl *webgl)
{
	/* The record is kept, cleared, for the layout that holds its address. */
	img_bitmap_release(&webgl->shown);
	webgl->has = 0;

	/* What a script read back is of the drawing before. */
	webgl_readback_drop(webgl);
}

/* Lets the picture read back go; a drawing that holds its pixels keeps them. */
static void
webgl_readback_drop(
	struct bind_webgl *webgl)
{
	/* The heap counts them no more. */
	bind_external_tell(webgl->heap, &webgl->told, 0U);
	img_bitmap_release(&webgl->picture);
}

/*
 * Writes the drawing buffer's pixels, whose rows run bottom to top, into a
 * picture whose rows run top to bottom, stretched to its size, with straight
 * alpha.
 */
static void
webgl_readback_convert(
	const unsigned char *rgba,
	uint32_t width,
	uint32_t height,
	int premultiplied,
	struct img_bitmap *picture)
{
	const unsigned char *line;
	const unsigned char *texel;
	uint32_t *row;
	uint32_t source_x;
	uint32_t source_y;
	uint32_t red;
	uint32_t green;
	uint32_t blue;
	uint32_t alpha;
	int x;
	int y;

	/* Every pixel of the picture, from the nearest one of the buffer. */
	for (y = 0; y < picture->height; y++) {
		/* The buffer's row for this row of the picture, counted from the top. */
		source_y = (uint32_t)((uint64_t)y * height / (uint64_t)picture->height);
		line = rgba + (size_t)(height - 1U - source_y) * (size_t)width * 4U;
		row = picture->pixels + (size_t)y * (size_t)picture->width;

		/* Each pixel of the row, its colours divided by alpha when the buffer holds them multiplied. */
		for (x = 0; x < picture->width; x++) {
			source_x = (uint32_t)((uint64_t)x * width / (uint64_t)picture->width);
			texel = line + (size_t)source_x * 4U;
			red = texel[0];
			green = texel[1];
			blue = texel[2];
			alpha = texel[3];
			if (premultiplied) {
				red = webgl_unmultiply(red, alpha);
				green = webgl_unmultiply(green, alpha);
				blue = webgl_unmultiply(blue, alpha);
			}
			row[x] = (alpha << 24) | (red << 16) | (green << 8) | blue;
		}
	}
}

/* A colour multiplied by alpha, as the straight colour (0 where alpha is 0, at most 255). */
static uint32_t
webgl_unmultiply(
	uint32_t colour,
	uint32_t alpha)
{
	uint32_t straight;

	/* Nothing is seen through no alpha. */
	if (alpha == 0U)
		return 0U;

	/* Divided, to the nearest; a colour above its alpha is full. */
	straight = (colour * 255U + alpha / 2U) / alpha;
	if (straight > 255U)
		straight = 255U;

	/* Succeeded: the straight colour. */
	return straight;
}

/* Tells the page a canvas's picture changed. */
static void
webgl_changed(
	struct bind_window *window,
	struct bind_webgl *webgl,
	int resized)
{
	/* An OffscreenCanvas's picture goes to its placeholder at the next rendering update. */
	if (webgl->offscreen != NULL) {
		bind_canvas_placeholder_note(window->realm, webgl->offscreen);
		return;
	}

	/* A host that shows nothing is told nothing. */
	if (window->host.canvas_changed == NULL)
		return;

	window->host.canvas_changed(window->host.context, webgl->element, resized);
}

/* One context's update: the picture that ran is given when done, then the one drawn since is submitted.  0, or ENOMEM. */
static int
webgl_picture_deliver(
	struct webgl_record *record,
	int noted)
{
	int status;
	int result;

	/* The earlier picture first, so that its image and the device are free for the next. */
	result = 0;
	if (record->flying)
		result = webgl_picture_take(record);

	/* The drawing since. */
	if (noted) {
		status = webgl_picture_begin(record);
		if (status != 0)
			result = status;
	}

	/* Succeeded unless memory ran short. */
	return result;
}

/* Submits the picture of what a context drew since the last one, keeping it noted while it cannot go.  0, or ENOMEM. */
static int
webgl_picture_begin(
	struct webgl_record *record)
{
	struct bind_webgl *webgl;
	int error;

	/* The body the take may have let go. */
	webgl = record->body;
	if (webgl == NULL)
		return 0;

	/* A canvas resized by its attributes is transparent until drawn again. */
	webgl_size_fit(webgl);

	/* What a script read back does not outlast the turn that drew. */
	webgl_readback_drop(webgl);

	/* Copied and left to run. */
	error = webgl_context_present_begin(record->context);
	webgl_said_flush(webgl);
	if (error == 0) {
		record->flying = 1;
		return 0;
	}

	/* One still runs, or the page holds every image: the drawing stays noted for a later update. */
	if (error == EBUSY || error == EAGAIN) {
		(void)wb_static_mutex_lock(&webgl_lock);
		record->noted = 1;
		wb_static_mutex_unlock(&webgl_lock);
		return 0;
	}

	/* Memory ran short, or the context was lost; nothing drawn is nothing to do. */
	if (error == ENOMEM)
		return ENOMEM;
	if (error == EIO)
		bind_webgl_loss_notice(webgl);
	return 0;
}

/* Gives the page a context's picture that runs, when the device finished it.  0, or ENOMEM. */
static int
webgl_picture_take(
	struct webgl_record *record)
{
	struct bind_webgl *webgl;
	struct paint_shared_image *image;
	struct img_bitmap picture;
	int resized;
	int error;

	/* A canvas resized by its attributes lets the running picture go. */
	webgl = record->body;
	webgl_size_fit(webgl);

	/* Asked without waiting. */
	error = webgl_context_present_take(record->context, &image);
	webgl_said_flush(webgl);
	if (error == EBUSY)
		return 0;

	/* Given, gone with the drawing buffer, or lost. */
	record->flying = 0;
	if (error == EIO)
		bind_webgl_loss_notice(webgl);
	if (error != 0)
		return 0;

	/* A bitmap of the image, which keeps it. */
	memset(&picture, 0, sizeof(picture));
	error = paint_shared_image_bitmap(image, record->lineage, &picture);
	paint_shared_image_drop(image);
	if (error != 0)
		return error;

	/* The page's picture, laid out again when it came or changed size. */
	resized = 1;
	if (webgl->has && webgl->shown.width == picture.width && webgl->shown.height == picture.height)
		resized = 0;
	picture.has_natural = webgl->shown.has_natural;
	picture.natural_width = webgl->shown.natural_width;
	picture.natural_height = webgl->shown.natural_height;
	img_bitmap_release(&webgl->shown);
	webgl->shown = picture;
	webgl->has = 1;
	webgl_changed(record->window, webgl, resized);

	/* Succeeded: the page shows it. */
	return 0;
}
