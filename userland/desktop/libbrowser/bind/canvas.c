/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * HTMLCanvasElement's getContext and the 2D context (CanvasRenderingContext2D)
 * a canvas gives: its state (fillStyle, strokeStyle) and its rectangles
 * (fillRect, clearRect, strokeRect).  The picture and the drawing are the
 * canvas module's (canvas/); this file turns a script's values into its
 * arguments and tells the page when the picture changed.
 *
 * The context is a platform object whose cell owns the picture (struct
 * canvas_surface).  The canvas element keeps the context object
 * (dom_element.canvas_context) so that getContext gives the same one each
 * time and the page can reach the bitmap to show.
 *
 * The prelude (prelude/canvas.js) makes what is easier to say in script:
 * ImageData, getImageData, putImageData, createImageData and
 * getContextAttributes, over the natives this file adds:
 *
 * - canvasReset(canvas): the canvas's width or height was set; the context
 *   it has starts again at the attributes' size.
 * - canvasRead(context, x, y, width, height, bytes): the rectangle's RGBA
 *   bytes into the typed array.
 * - canvasWrite(context, bytes, imageWidth, imageHeight, x, y, dirtyX,
 *   dirtyY, dirtyWidth, dirtyHeight): the dirty rectangle of the RGBA
 *   bytes onto the picture.
 * - canvasAttributes(context): 1 when the context keeps alpha, plus 2 when
 *   it was made with willReadFrequently.
 */

#include "bind/internal.h"
#include "canvas/canvas.h"
#include "css/css.h"
#include "js/builtin.h"

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The size a canvas has when its attribute is absent or not a number. */
#define CANVAS_DEFAULT_WIDTH 300
#define CANVAS_DEFAULT_HEIGHT 150

/*
 * A canvas's 2D context: the picture and what the script chose when it
 * made the context.  The cell lives as long as its object; it keeps its
 * element alive.
 */
struct canvas_context {
	struct vm_cell cell;
	struct dom_element *element;
	struct canvas_surface surface;
	int will_read_frequently;
};

/* The native a table of this file's lists: its name, the arguments it takes and its function. */
struct canvas_native {
	const char *name;
	unsigned length;
	int (*function)(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
};

/* Which rectangle operation a native does. */
enum canvas_rect_kind {
	CANVAS_RECT_FILL,
	CANVAS_RECT_CLEAR,
	CANVAS_RECT_STROKE
};

static void canvas_context_trace(struct vm_heap *heap, struct vm_cell *cell);
static void canvas_context_finalize(struct vm_heap *heap, struct vm_cell *cell);
static int canvas_get_context(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_context_canvas_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_fill_style_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_fill_style_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_stroke_style_get(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_stroke_style_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_fill_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_clear_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_stroke_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_reset(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_read(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_write(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_native_attributes(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int canvas_context_of(struct vm_realm *realm, vm_value value, struct canvas_context **context);
static int canvas_style_get(struct vm_realm *realm, vm_value this_value, int stroke, vm_value *result);
static int canvas_style_set(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, int stroke);
static int canvas_rect_method(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, enum canvas_rect_kind kind, const char *name);
static int canvas_current_color(struct vm_realm *realm, struct dom_element *element, uint32_t *color);
static int canvas_dimension(const struct dom_element *element, const char *name, int fallback);
static void canvas_sync_size(struct canvas_context *context, int force, int *note);
static void canvas_notify(struct vm_realm *realm, struct canvas_context *context, int note);
static int canvas_integer_argument(struct vm_realm *realm, const vm_value *args, unsigned count, unsigned index, int64_t *value);

/* The state of a context: its cell traces the element it belongs to, and lets go of its pixels at its end. */
static const struct vm_cell_type canvas_context_type = { "canvas-context", canvas_context_trace, canvas_context_finalize };

/*
 * The natives of the prelude that this file adds.  The table is constant
 * and lives as long as the program.
 */
static const struct canvas_native canvas_natives[] = {
	{ "canvasReset", 1, canvas_native_reset },
	{ "canvasRead", 6, canvas_native_read },
	{ "canvasWrite", 10, canvas_native_write },
	{ "canvasAttributes", 1, canvas_native_attributes }
};

/*
 * The operations of HTMLCanvasElement's prototype (its width and height
 * are the prelude's).  The table is constant for the life of the program.
 */
static const struct bind_operation canvas_element_operations[] = {
	{ "getContext", 1, canvas_get_context },
	{ NULL, 0, NULL }
};

/* A canvas element has its own interface and inherits all HTMLElement members. */
const struct bind_interface bind_html_canvas_element_interface = {
	"HTMLCanvasElement", BIND_HTML_ELEMENT, 0, NULL, NULL, canvas_element_operations, NULL
};

/* The attributes of CanvasRenderingContext2D.  The table is constant for the life of the program. */
static const struct bind_attribute canvas_context_attributes[] = {
	{ "canvas", canvas_context_canvas_get, NULL },
	{ "fillStyle", canvas_fill_style_get, canvas_fill_style_set },
	{ "strokeStyle", canvas_stroke_style_get, canvas_stroke_style_set },
	{ NULL, NULL, NULL }
};

/* The operations of CanvasRenderingContext2D.  The table is constant for the life of the program. */
static const struct bind_operation canvas_context_operations[] = {
	{ "fillRect", 4, canvas_fill_rect_method },
	{ "clearRect", 4, canvas_clear_rect_method },
	{ "strokeRect", 4, canvas_stroke_rect_method },
	{ NULL, 0, NULL }
};

/* The CanvasRenderingContext2D interface: it cannot be constructed, a canvas gives one. */
const struct bind_interface bind_canvas_rendering_context_2d_interface = {
	"CanvasRenderingContext2D", BIND_NO_PARENT, 0, NULL, canvas_context_attributes, canvas_context_operations, NULL
};

/*
 * Adds the natives of the canvas to the prelude's natives.
 *
 * Returns 0, or the error of making one of them.
 */
int
bind_canvas_natives(
	struct vm_realm *realm,
	struct vm_object *natives)
{
	struct vm_function *function;
	size_t index;
	int status;

	/* Each native, made and put on the prelude's object by its name. */
	status = 0;
	for (index = 0; status == 0 && index < sizeof(canvas_natives) / sizeof(canvas_natives[0]); index++) {
		status = js_builtin_function(realm, canvas_natives[index].name, canvas_natives[index].length, canvas_natives[index].function, NULL, &function);
		if (status == 0)
			status = js_builtin_value(realm, natives, canvas_natives[index].name, vm_value_cell(function), JS_BUILTIN_METHOD);
	}
	if (status != 0)
		return status;

	/* Succeeded: the prelude has the natives. */
	return 0;
}

/*
 * Finds the picture a canvas element shows: its context's bitmap, when it
 * has pixels of the size the element's attributes give now (otherwise the
 * element has none to show: the layout uses its attributes' size).  Only
 * reads.
 */
const struct img_bitmap *
bind_canvas_bitmap(
	const struct dom_element *element)
{
	const struct canvas_context *context;
	int width;
	int height;

	/* A canvas without a context has nothing drawn. */
	if (element->canvas_context == NULL)
		return NULL;
	context = (const struct canvas_context *)vm_value_as_cell(element->canvas_context->internal);

	/* A context nobody drew on has no pixels. */
	if (context->surface.bitmap.pixels == NULL)
		return NULL;

	/* Pixels of another size than the attributes ask are the old picture of a canvas that was resized by its attributes. */
	width = canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH);
	height = canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT);
	if (context->surface.bitmap.width != width || context->surface.bitmap.height != height)
		return NULL;

	/* Succeeded: the picture. */
	return &context->surface.bitmap;
}

/* Marks the element a context belongs to. */
static void
canvas_context_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct canvas_context *context;

	/* The element's cell. */
	context = (struct canvas_context *)cell;
	if (context->element != NULL)
		vm_heap_mark(heap, &context->element->node.cell);
}

/* Lets go of a context's pixels. */
static void
canvas_context_finalize(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct canvas_context *context;

	UNUSED_PARAMETER(heap);

	/* The picture goes (a frame still holding it keeps its own). */
	context = (struct canvas_context *)cell;
	canvas_surface_release(&context->surface);
}

/*
 * Gives a canvas's context (getContext): the 2D context, made the first
 * time and the same object after, or null for a kind of context this
 * engine does not have.
 */
static int
canvas_get_context(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct bind_window *window;
	struct dom_node *node;
	struct dom_element *element;
	struct canvas_context *context;
	struct vm_object *object;
	struct vm_string *kind;
	vm_value option;
	int present;
	int alpha;
	int frequently;
	int note;
	int is_2d;
	int status;

	/* The canvas, and the kind of context asked for. */
	status = bind_this_node(realm, this_value, &node);
	if (status != 0)
		return status;
	if (node->type != DOM_ELEMENT) {
		status = bind_throw_illegal(realm);
		return status;
	}
	element = (struct dom_element *)node;
	if (element->ns != DOM_NS_HTML || element->tag != DOM_TAG_CANVAS) {
		status = bind_throw_illegal(realm);
		return status;
	}
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to execute 'getContext' on 'HTMLCanvasElement': 1 argument required, but only 0 present.");
		return status;
	}
	status = bind_to_string(realm, args[0], &kind);
	if (status != 0)
		return status;

	/* Only the 2D context exists; any other kind is not available. */
	*result = VM_VALUE_NULL;
	is_2d = vm_string_equal_ascii(kind, "2d");
	if (!is_2d)
		return 0;

	/* A canvas that has its context gives it again. */
	if (element->canvas_context != NULL) {
		*result = vm_value_cell(element->canvas_context);
		return 0;
	}

	/* What the script chose: whether the picture keeps alpha (it does by default), and whether it will be read often (a hint). */
	alpha = 1;
	frequently = 0;
	status = bind_get_option(realm, js_argument(args, count, 1), "alpha", &present, &option);
	if (status != 0)
		return status;
	if (present)
		alpha = vm_to_boolean(option);
	status = bind_get_option(realm, js_argument(args, count, 1), "willReadFrequently", &present, &option);
	if (status != 0)
		return status;
	if (present)
		frequently = vm_to_boolean(option);

	/* Reading the options ran script, which may have made the context. */
	if (element->canvas_context != NULL) {
		*result = vm_value_cell(element->canvas_context);
		return 0;
	}

	/* The context's state, at the canvas's size. */
	window = bind_window_of(realm);
	context = vm_heap_alloc(realm->heap, &canvas_context_type, sizeof(*context));
	if (context == NULL)
		return ENOMEM;
	context->element = element;
	context->will_read_frequently = frequently;
	canvas_surface_init(&context->surface, !alpha);

	/* Its object, with CanvasRenderingContext2D's prototype. */
	object = vm_object_create(realm->heap, window->prototypes[BIND_CANVAS_RENDERING_CONTEXT_2D]);
	if (object == NULL)
		return ENOMEM;
	object->kind = VM_KIND_PLATFORM;
	object->internal = vm_value_cell(context);
	element->canvas_context = object;

	/* Its picture at the attributes' size (an opaque one is black at once), and the page told. */
	note = canvas_surface_reset(&context->surface, canvas_dimension(element, "width", CANVAS_DEFAULT_WIDTH), canvas_dimension(element, "height", CANVAS_DEFAULT_HEIGHT));
	canvas_notify(realm, context, note);

	/* Succeeded: the context. */
	*result = vm_value_cell(object);
	return 0;
}

/* Reports the canvas a context draws on (canvas). */
static int
canvas_context_canvas_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The context. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;

	/* Succeeded: the element's object. */
	status = bind_wrap(bind_window_of(realm), &context->element->node, result);
	if (status != 0)
		return status;
	return 0;
}

/* Reports the fill color as its serialization (fillStyle). */
static int
canvas_fill_style_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The fill's. */
	return canvas_style_get(realm, this_value, 0, result);
}

/* Sets the fill color; a value that is not a color changes nothing (fillStyle). */
static int
canvas_fill_style_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The fill's. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_style_set(realm, this_value, args, count, 0);
}

/* Reports the stroke color as its serialization (strokeStyle). */
static int
canvas_stroke_style_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The stroke's. */
	return canvas_style_get(realm, this_value, 1, result);
}

/* Sets the stroke color; a value that is not a color changes nothing (strokeStyle). */
static int
canvas_stroke_style_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The stroke's. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_style_set(realm, this_value, args, count, 1);
}

/*
 * Reports a paint's color as a string: "#rrggbb" for an opaque one,
 * otherwise "rgba(r, g, b, a)" with the shortest alpha (up to three
 * decimals) that gives the same 8-bit alpha back.
 */
static int
canvas_style_get(
	struct vm_realm *realm,
	vm_value this_value,
	int stroke,
	vm_value *result)
{
	struct canvas_context *context;
	char text[64];
	uint32_t color;
	unsigned alpha;
	double scale;
	double value;
	int digits;
	int note;
	int status;

	/* The context's paint. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);
	color = context->surface.state.fill.color;
	if (stroke)
		color = context->surface.state.stroke.color;
	alpha = color >> 24;

	/* An opaque color is hexadecimal. */
	if (alpha == 255U) {
		snprintf(text, sizeof(text), "#%06x", (unsigned)(color & 0x00ffffffU));
		status = bind_string(realm, text, result);
		return status;
	}

	/* Otherwise the alpha, with as few decimals as give the same 8-bit value back. */
	scale = 1.0;
	value = 0.0;
	for (digits = 0; digits <= 3; digits++) {
		value = floor((double)alpha / 255.0 * scale + 0.5) / scale;
		if ((unsigned)floor(value * 255.0 + 0.5) == alpha)
			break;
		if (digits == 3)
			break;
		scale *= 10.0;
	}
	snprintf(text, sizeof(text), "rgba(%u, %u, %u, %.*f)", (unsigned)((color >> 16) & 0xffU), (unsigned)((color >> 8) & 0xffU), (unsigned)(color & 0xffU), digits, value);
	status = bind_string(realm, text, result);
	return status;
}

/*
 * Sets a paint from a script's value, converted to a string and parsed as
 * a CSS color; a string that is not one leaves the paint as it was.
 * currentcolor is the canvas's own color now.
 */
static int
canvas_style_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	int stroke)
{
	struct canvas_context *context;
	struct vm_string *string;
	struct wb_units units;
	uint32_t color;
	int current;
	int note;
	int status;

	/* The context, and the value as a string. */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 1U) {
		status = vm_throw_type_error(realm, "Failed to set the style property on 'CanvasRenderingContext2D': 1 argument required, but only 0 present.");
		return status;
	}
	status = bind_to_string(realm, args[0], &string);
	if (status != 0)
		return status;

	/* The string's units, parsed as a color. */
	wb_units_init(&units);
	status = vm_string_append_units(string, &units);
	if (status != 0) {
		wb_units_release(&units);
		return status;
	}
	status = css_canvas_color(units.data, units.length, &color, &current);
	wb_units_release(&units);
	if (status == ENOMEM)
		return status;

	/* Not a color: nothing changes. */
	if (status != 0)
		return 0;

	/* currentcolor: the canvas's color at this moment. */
	if (current) {
		status = canvas_current_color(realm, context->element, &color);
		if (status != 0)
			return status;
	}

	/* A canvas whose attributes changed starts again first, so the new paint is the new picture's. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* Succeeded: the paint. */
	if (stroke)
		context->surface.state.stroke.color = color;
	else
		context->surface.state.fill.color = color;
	return 0;
}

/* Fills a rectangle (fillRect). */
static int
canvas_fill_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The rectangle. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_rect_method(realm, this_value, args, count, CANVAS_RECT_FILL, "fillRect");
}

/* Clears a rectangle (clearRect). */
static int
canvas_clear_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The rectangle. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_rect_method(realm, this_value, args, count, CANVAS_RECT_CLEAR, "clearRect");
}

/* Strokes a rectangle's outline (strokeRect). */
static int
canvas_stroke_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	/* The rectangle. */
	*result = VM_VALUE_UNDEFINED;
	return canvas_rect_method(realm, this_value, args, count, CANVAS_RECT_STROKE, "strokeRect");
}

/*
 * Draws a rectangle of four numbers (x, y, width, height) the way a kind
 * says.  A value that is not finite draws nothing but is not an error.
 */
static int
canvas_rect_method(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	enum canvas_rect_kind kind,
	const char *name)
{
	struct canvas_context *context;
	char message[160];
	double numbers[4];
	unsigned index;
	int note;
	int resize_note;
	int status;

	/* The context, and the four numbers (all converted before any is used). */
	status = canvas_context_of(realm, this_value, &context);
	if (status != 0)
		return status;
	if (count < 4U) {
		snprintf(message, sizeof(message), "Failed to execute '%s' on 'CanvasRenderingContext2D': 4 arguments required, but only %u present.", name, count);
		status = vm_throw_type_error(realm, message);
		return status;
	}
	for (index = 0; index < 4U; index++) {
		status = vm_to_number(realm, args[index], &numbers[index]);
		if (status != 0)
			return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &resize_note);
	canvas_notify(realm, context, resize_note);

	/* The drawing. */
	note = CANVAS_NOTE_NONE;
	if (kind == CANVAS_RECT_FILL)
		canvas_fill_rect(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], &note);
	else if (kind == CANVAS_RECT_CLEAR)
		canvas_clear_rect(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], &note);
	else
		canvas_stroke_rect(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], &note);

	/* The page, told what changed. */
	canvas_notify(realm, context, note);
	return 0;
}

/*
 * The canvas's width or height was set (canvasReset): a context it has
 * starts again at the attributes' size, even when the size is the same.
 */
static int
canvas_native_reset(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct dom_node *node;
	struct dom_element *element;
	struct canvas_context *context;
	int note;

	UNUSED_PARAMETER(this_value);

	/* The canvas, and its context when it has one. */
	*result = VM_VALUE_UNDEFINED;
	node = bind_node_of(js_argument(args, count, 0));
	if (node == NULL || node->type != DOM_ELEMENT)
		return 0;
	element = (struct dom_element *)node;
	if (element->canvas_context == NULL)
		return 0;
	context = (struct canvas_context *)vm_value_as_cell(element->canvas_context->internal);

	/* Starts again at the size the attributes give. */
	canvas_sync_size(context, 1, &note);
	canvas_notify(realm, context, note);
	return 0;
}

/* Reads a rectangle of the picture as RGBA bytes into a typed array (canvasRead). */
static int
canvas_native_read(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	unsigned char *bytes;
	size_t length;
	int64_t numbers[4];
	unsigned index;
	int note;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context, the rectangle and the array. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	for (index = 0; index < 4U; index++) {
		status = canvas_integer_argument(realm, args, count, index + 1U, &numbers[index]);
		if (status != 0)
			return status;
	}
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 5), &bytes, &length);
	if (!typed || numbers[2] < 0 || numbers[3] < 0 || (uint64_t)numbers[2] * (uint64_t)numbers[3] * 4U > (uint64_t)length) {
		status = vm_throw_type_error(realm, "The pixel array does not fit the rectangle.");
		return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &note);
	canvas_notify(realm, context, note);

	/* The pixels. */
	canvas_read(&context->surface, numbers[0], numbers[1], numbers[2], numbers[3], bytes);
	return 0;
}

/* Writes the dirty rectangle of RGBA bytes onto the picture (canvasWrite). */
static int
canvas_native_write(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	unsigned char *bytes;
	size_t length;
	int64_t numbers[8];
	unsigned index;
	int note;
	int resize_note;
	int typed;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context, the bytes, and the image's size, the place and the dirty rectangle. */
	*result = VM_VALUE_UNDEFINED;
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;
	for (index = 0; index < 8U; index++) {
		status = canvas_integer_argument(realm, args, count, index + 2U, &numbers[index]);
		if (status != 0)
			return status;
	}
	bytes = NULL;
	length = 0;
	typed = js_typed_bytes(js_argument(args, count, 1), &bytes, &length);
	if (!typed || numbers[0] < 0 || numbers[1] < 0 || (uint64_t)numbers[0] * (uint64_t)numbers[1] * 4U > (uint64_t)length) {
		status = vm_throw_type_error(realm, "The pixel array does not fit the image.");
		return status;
	}

	/* A canvas whose attributes changed starts again first. */
	canvas_sync_size(context, 0, &resize_note);
	canvas_notify(realm, context, resize_note);

	/* The pixels. */
	note = CANVAS_NOTE_NONE;
	canvas_write(&context->surface, bytes, numbers[0], numbers[1], numbers[2], numbers[3], numbers[4], numbers[5], numbers[6], numbers[7], &note);
	canvas_notify(realm, context, note);
	return 0;
}

/* Reports what the context was made with: 1 for alpha, 2 for willReadFrequently (canvasAttributes). */
static int
canvas_native_attributes(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct canvas_context *context;
	int bits;
	int status;

	UNUSED_PARAMETER(this_value);

	/* The context. */
	status = canvas_context_of(realm, js_argument(args, count, 0), &context);
	if (status != 0)
		return status;

	/* The choices as bits. */
	bits = 0;
	if (!context->surface.opaque)
		bits |= 1;
	if (context->will_read_frequently)
		bits |= 2;
	*result = vm_value_int32(bits);
	return 0;
}

/* Finds the context a script value stands for, throwing a TypeError when it stands for none. */
static int
canvas_context_of(
	struct vm_realm *realm,
	vm_value value,
	struct canvas_context **context)
{
	struct vm_object *object;
	struct vm_cell *cell;
	int is_object;
	int is_cell;
	int status;

	/* A platform object. */
	is_object = vm_value_is_object(value);
	if (!is_object) {
		status = bind_throw_illegal(realm);
		return status;
	}
	object = (struct vm_object *)vm_value_as_cell(value);
	if (object->kind != VM_KIND_PLATFORM) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Whose cell is a context's. */
	is_cell = vm_value_is_cell(object->internal);
	if (!is_cell) {
		status = bind_throw_illegal(realm);
		return status;
	}
	cell = vm_value_as_cell(object->internal);
	if (cell->type != &canvas_context_type) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* Succeeded: the context. */
	*context = (struct canvas_context *)cell;
	return 0;
}

/*
 * Finds the color the canvas has as an element (the color property), black
 * when the element has no style (it is not in the document).
 */
static int
canvas_current_color(
	struct vm_realm *realm,
	struct dom_element *element,
	uint32_t *color)
{
	struct bind_window *window;
	struct css_style *style;
	int error;

	/* Black unless the host gives a style. */
	*color = 0xff000000U;
	window = bind_window_of(realm);
	if (window->host.computed_style == NULL || element->node.document != window->document)
		return 0;

	/* The element's computed style (large, so on the heap). */
	style = malloc(sizeof(*style));
	if (style == NULL)
		return ENOMEM;
	error = window->host.computed_style(window->host.context, element, style);
	if (error == 0)
		*color = style->color;
	free(style);

	/* Succeeded: the color, or black. */
	return 0;
}

/*
 * Reads a canvas's width or height attribute as the HTML rules for a
 * non-negative integer do: white space, an optional sign, digits; the
 * fallback for an absent, unparsable, negative or too large value.
 */
static int
canvas_dimension(
	const struct dom_element *element,
	const char *name,
	int fallback)
{
	const struct vm_string *text;
	size_t index;
	uint16_t unit;
	int negative;
	int64_t value;
	int digits;

	/* An absent attribute. */
	text = dom_attribute_ascii(element, name);
	if (text == NULL)
		return fallback;

	/* Leading white space, then a sign. */
	index = 0;
	while (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit != ' ' && unit != '\t' && unit != '\n' && unit != '\f' && unit != '\r')
			break;
		index++;
	}
	negative = 0;
	if (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit == '-' || unit == '+') {
			negative = unit == '-';
			index++;
		}
	}

	/* The digits; the number ends at anything else. */
	value = 0;
	digits = 0;
	while (index < text->length) {
		unit = vm_string_at(text, index);
		if (unit < '0' || unit > '9')
			break;
		value = value * 10 + (int64_t)(unit - '0');
		digits++;
		if (value > 2147483647)
			return fallback;
		index++;
	}

	/* No digits, or below zero (but -0): the fallback. */
	if (digits == 0)
		return fallback;
	if (negative && value != 0)
		return fallback;
	return (int)value;
}

/*
 * Makes the context's picture the size the canvas's attributes give now,
 * clearing it when they differ from the size it has (or always with force,
 * for a size that was set to the same number).  *note says what the page
 * must be told.
 */
static void
canvas_sync_size(
	struct canvas_context *context,
	int force,
	int *note)
{
	int width;
	int height;

	/* The attributes' size against the picture's. */
	*note = CANVAS_NOTE_NONE;
	width = canvas_dimension(context->element, "width", CANVAS_DEFAULT_WIDTH);
	height = canvas_dimension(context->element, "height", CANVAS_DEFAULT_HEIGHT);
	if (!force && width == context->surface.width && height == context->surface.height)
		return;

	/* Another size starts the picture again. */
	*note = canvas_surface_reset(&context->surface, width, height);
}

/* Tells the page its canvas changed: laid out again for a bitmap that came, went or changed size, painted again otherwise. */
static void
canvas_notify(
	struct vm_realm *realm,
	struct canvas_context *context,
	int note)
{
	struct bind_window *window;

	/* Nothing changed, or nobody to tell. */
	if (note == CANVAS_NOTE_NONE)
		return;
	window = bind_window_of(realm);
	if (window->host.canvas_changed == NULL)
		return;

	/* The host's own note. */
	window->host.canvas_changed(window->host.context, context->element, note == CANVAS_NOTE_LAYOUT);
}

/*
 * Reads an argument the prelude already made a whole number of: as 64 bits
 * (those of a 32-bit value fit).
 */
static int
canvas_integer_argument(
	struct vm_realm *realm,
	const vm_value *args,
	unsigned count,
	unsigned index,
	int64_t *value)
{
	double number;
	int status;

	/* The number; one that is not finite or too large is 0. */
	status = vm_to_number(realm, js_argument(args, count, index), &number);
	if (status != 0)
		return status;
	*value = 0;
	if (number > -9007199254740992.0 && number < 9007199254740992.0)
		*value = (int64_t)number;
	return 0;
}
