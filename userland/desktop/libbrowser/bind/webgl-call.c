/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations and attributes of WebGLRenderingContext: the natives of
 * bind/surface.inc, which convert a page's arguments and call the layer.
 *
 * One native serves every operation and one every attribute.  The number of
 * the member that runs finds its entry in a table made once from the
 * context's members, so the context's members compare no name at a call.
 * This file holds the
 * dispatch, the conversions and the members about the context itself; the
 * state's operations are in webgl-state.c, those of buffers, attributes and
 * draws in webgl-buffer.c, those of textures, readPixels and copies in
 * webgl-texture.c, those of framebuffers and renderbuffers in
 * webgl-framebuffer.c, those of shaders and programs in webgl-program.c and
 * those of uniforms in webgl-uniform.c.
 *
 * A call converts its arguments in order, which may run script and collect,
 * and only then takes the addresses of the bytes and lists it was given; from
 * there to the layer's calls nothing runs that could move or take them.
 */

#include "bind/webgl-internal.h"

#include "base/thread.h"
#include "bind/canvas-offscreen.h"
#include "bind/surface.h"
#include "js/builtin.h"
#include "js/js.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most members of the interface, its prototype's and its constants. */
#define WEBGL_MEMBERS		1024U

/* The most numbers an iterable may give a list, and the room a list starts with. */
#define WEBGL_LIST_MOST		(1U << 28)
#define WEBGL_LIST_FIRST	16U

/* 2^64 and 2^63, the range of WebIDL's long long. */
#define WEBGL_TWO_64		18446744073709551616.0
#define WEBGL_TWO_63		9223372036854775808.0

/* One number of an iterated list, a GLfloat's or a GLint's four bytes. */
union webgl_number {
	GLfloat real;
	GLint integer;
};

/* What a source of no bytes is read from, for the layer takes NULL for the page's null alone. */
static const unsigned char webgl_no_bytes = 0U;

static void webgl_methods_fill(void *argument);
static int webgl_dispatch(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);
static int webgl_signature_pick(struct vm_realm *realm, const struct webgl_method *method, unsigned count, struct webgl_call *call, size_t *needed);
static int webgl_arguments_form(struct vm_realm *realm, const char *name, unsigned count);
static int webgl_call_run(struct webgl_call *call, const struct webgl_method *method, size_t needed, vm_value *result);
static void webgl_call_release(struct webgl_call *call);
static int webgl_argument_read(struct webgl_call *call, char letter, size_t at);
static void webgl_argument_reach(struct webgl_call *call, char letter, size_t at);
static int webgl_call_again(struct webgl_call *call, const struct webgl_method *method, size_t needed, vm_value *result);
static int webgl_object_read(struct webgl_call *call, size_t at, enum webgl_kind kind, int nullable);
static int webgl_location_read(struct webgl_call *call, size_t at, int nullable);
static int webgl_numbers_read(struct webgl_call *call, size_t at, int integers);
static int webgl_list_read(struct webgl_call *call, size_t at, int integers);
static int webgl_list_append(struct webgl_call *call, size_t at, size_t count, size_t *room, union webgl_number number);
static int webgl_name_read(struct webgl_call *call, size_t at);
static int webgl_source_read(struct webgl_call *call, size_t at);
static int webgl_data_read(struct webgl_call *call, size_t at);
static int webgl_view_read(struct webgl_call *call, size_t at, int nullable);
static int webgl_picture_read(struct webgl_call *call, size_t at);
static void webgl_view_reach(struct webgl_call *call, size_t at);
static int64_t webgl_offset(double number);
static int webgl_argument_type(struct webgl_call *call, size_t at, const char *type);
static int webgl_arguments_short(struct vm_realm *realm, const char *name, unsigned needed, unsigned count);
static vm_value webgl_boolean(int flag);
static int webgl_member_set(struct vm_realm *realm, const vm_value *object, const char *name, const vm_value *value);
static int webgl_get_error_run(struct webgl_call *call, vm_value *result);
static int webgl_context_attributes_run(struct webgl_call *call, vm_value *result);
static int webgl_context_lost_run(struct webgl_call *call, vm_value *result);
static int webgl_canvas_run(struct webgl_call *call, vm_value *result);
static int webgl_width_run(struct webgl_call *call, vm_value *result);
static int webgl_height_run(struct webgl_call *call, vm_value *result);

/* The operations and attributes about the context itself.  The table is constant for the life of the program. */
static const struct webgl_method webgl_context_methods[] = {
	{ "canvas", "", 0, 0, webgl_canvas_run },
	{ "drawingBufferWidth", "", 0, 0, webgl_width_run },
	{ "drawingBufferHeight", "", 0, 0, webgl_height_run },
	{ "getContextAttributes", "", 0, 0, webgl_context_attributes_run },
	{ "isContextLost", "", 0, 0, webgl_context_lost_run },
	{ "getSupportedExtensions", "", 0, 0, bind_webgl_extension_names },
	{ "getExtension", "N", 0, 0, bind_webgl_extension_get },
	{ "getError", "", 0, 0, webgl_get_error_run },
	{ NULL, NULL, 0, 0, NULL }
};

/* Every file's table of members, which the table by index is made from; the list ends with NULL. */
static const struct webgl_method *const webgl_tables[] = {
	webgl_context_methods,
	webgl_state_methods,
	webgl_buffer_methods,
	webgl_texture_methods,
	webgl_framebuffer_methods,
	webgl_program_methods,
	webgl_uniform_methods,
	NULL
};

/*
 * The entry of each member of the interface by its index, NULL for one with
 * none.  Made once in the process, under webgl_methods_once, and never
 * changed.
 */
static struct wb_once webgl_methods_once = WB_ONCE_INIT;
static const struct webgl_method *webgl_methods[WEBGL_MEMBERS];

/*
 * Runs an operation of the context.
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

	/* The member's entry, which the arguments are converted for. */
	status = webgl_dispatch(realm, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the operation ran. */
	return 0;
}

/*
 * Reads an attribute of the context.
 */
int
bind_webgl_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int answered;
	int status;

	/* WebGLActiveInfo's and WebGLShaderPrecisionFormat's attributes are read from their own objects. */
	status = bind_webgl_info_get(realm, this_value, &answered, result);
	if (status != 0)
		return status;
	if (answered)
		return 0;

	/* An attribute of the context takes no arguments; its entry answers. */
	status = webgl_dispatch(realm, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* Makes the table of the members' entries from the interface's members. */
static void
webgl_methods_fill(
	void *argument)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	const struct webgl_method *method;
	uint32_t number;
	uint32_t index;
	size_t table;
	int error;
	int same;

	UNUSED_PARAMETER(argument);

	/* The interface's members, by the index its functions carry. */
	error = bind_surface_number("WebGLRenderingContext", &number);
	if (error != 0)
		return;
	entry = bind_surface_entry(number);
	for (index = 0; index < WEBGL_MEMBERS; index++) {
		member = bind_surface_entry_member(entry, index);
		if (member == NULL)
			break;

		/* The entry of the member's name, of whichever file. */
		for (table = 0; webgl_tables[table] != NULL; table++) {
			for (method = webgl_tables[table]; method->name != NULL; method++) {
				same = strcmp(method->name, member->name);
				if (same == 0)
					webgl_methods[index] = method;
			}
		}
	}
}

/*
 * Converts the arguments of the member that runs and runs it.  The context is
 * given as NULL once the page left it, which an operation answers with
 * nothing.
 */
static int
webgl_dispatch(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct webgl_method *method;
	struct vm_object *object;
	struct bind_webgl *webgl;
	uint32_t number;
	uint32_t index;
	int is_object;
	int error;
	int status;

	/* A context's object. */
	*result = VM_VALUE_UNDEFINED;
	webgl = NULL;
	is_object = vm_value_is_object(this_value);
	if (is_object) {
		object = vm_object_of(this_value);
		if (object->kind == VM_KIND_PLATFORM)
			webgl = bind_webgl_of(object);
	}
	if (webgl == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The entry of the member whose function runs. */
	error = bind_surface_callee(realm, &number, &index);
	method = NULL;
	if (error == 0 && index < WEBGL_MEMBERS) {
		wb_once_run(&webgl_methods_once, webgl_methods_fill, NULL);
		method = webgl_methods[index];
	}
	if (method == NULL) {
		status = bind_throw_illegal(realm);
		return status;
	}

	/* The member on the context. */
	status = bind_webgl_method_run(realm, webgl, method, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the member ran. */
	return 0;
}

/*
 * Runs one method on a context for the arguments a script gave: converts
 * them as its signature says and runs it.
 */
int
bind_webgl_method_run(
	struct vm_realm *realm,
	struct bind_webgl *webgl,
	const struct webgl_method *method,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct webgl_call call;
	vm_value body;
	vm_value made;
	size_t needed;
	size_t mark;
	size_t at;
	int status;

	/* The form the number of arguments picks, and the arguments it names; more are ignored. */
	*result = VM_VALUE_UNDEFINED;
	memset(&call, 0, sizeof(call));
	status = webgl_signature_pick(realm, method, count, &call, &needed);
	if (status != 0)
		return status;
	wb_units_init(&call.source);
	wb_buffer_init(&call.text);
	call.realm = realm;
	call.webgl = webgl;
	call.name = method->name;
	call.operation = method->operation;
	call.count = count;

	/* Keeps the context, the arguments and the answer in slots over the conversions, which may collect. */
	mark = vm_pin_enter(realm->heap);
	body = vm_value_cell(&webgl->cell);
	made = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &body);
	for (at = 0; at < needed; at++)
		call.values[at] = args[at];
	vm_pin_local_values(realm->heap, call.values, needed);
	vm_pin_local(realm->heap, &made);

	/* The conversions and the member itself; the list copies go whatever it reports. */
	status = webgl_call_run(&call, method, needed, &made);
	webgl_call_release(&call);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the member's answer. */
	*result = made;
	return vm_pin_return(realm->heap, mark, 0);
}

/* Picks the form of a signature that a number of arguments calls, and how many letters it has; too few, or between the forms, throws. */
static int
webgl_signature_pick(
	struct vm_realm *realm,
	const struct webgl_method *method,
	unsigned count,
	struct webgl_call *call,
	size_t *needed)
{
	const char *bar;
	const char *longer;
	size_t shortest;
	size_t longest;
	int status;

	/* One form, or two with '|' between them, the shorter first. */
	bar = strchr(method->signature, '|');
	longer = method->signature;
	shortest = strlen(method->signature);
	longest = shortest;
	if (bar != NULL) {
		longer = bar + 1;
		shortest = (size_t)(bar - method->signature);
		longest = strlen(longer);
	}

	/* Fewer than the shorter form takes. */
	if (count < shortest) {
		status = webgl_arguments_short(realm, method->name, (unsigned)shortest, count);
		return status;
	}

	/* The longer form takes its own number and more; the shorter one takes its own number alone. */
	call->signature = method->signature;
	call->form = 0U;
	*needed = shortest;
	if (bar != NULL && count >= longest) {
		call->signature = longer;
		call->form = 1U;
		*needed = longest;
	} else if (bar != NULL && count != shortest) {
		status = webgl_arguments_form(realm, method->name, count);
		return status;
	}

	/* Succeeded: the form. */
	return 0;
}

/* Converts the arguments, finds the context and runs the member. */
static int
webgl_call_run(
	struct webgl_call *call,
	const struct webgl_method *method,
	size_t needed,
	vm_value *result)
{
	size_t at;
	int status;
	int refused;

	/* Left to right; the first that throws ends the call, the state of the context untouched. */
	for (at = 0; at < needed; at++) {
		status = webgl_argument_read(call, call->signature[at], at);
		if (status != 0)
			return status;
	}

	/* Converting may have run script that left the page, so the context is looked for now. */
	if (call->webgl->record != NULL)
		call->context = call->webgl->record->context;

	/* A draw and a read go to a buffer of the canvas's size. */
	if (method->draws != 0 && call->context != NULL)
		webgl_size_fit(call->webgl);

	/* The addresses of the bytes and lists, taken now that no script or collection comes before the layer. */
	for (at = 0; at < needed; at++)
		webgl_argument_reach(call, call->signature[at], at);

	/* A call refused for memory before it changed anything is not reported until it was run once more. */
	if (call->context != NULL) {
		webgl_context_defer_short(call->context, 1);
		(void)webgl_context_short(call->context);
	}

	/* The member, what the layer refused of it on the console, and the picture it drew. */
	status = method->run(call, result);
	if (call->context != NULL) {
		webgl_context_defer_short(call->context, 0);
		refused = webgl_context_short(call->context);
		if (status == 0 && refused)
			status = webgl_call_again(call, method, needed, result);
	}
	if (call->context != NULL) {
		webgl_said_flush(call->webgl);
		bind_webgl_loss_notice(call->webgl);
	}
	if (method->draws == WEBGL_DRAWS && call->context != NULL)
		webgl_drawn_note(call->webgl);
	if (status != 0)
		return status;

	/* Succeeded: the member ran. */
	return 0;
}

/*
 * Runs a member refused for memory once more, after a collection gave back
 * what the dead contexts and objects held; a second refusal is reported.
 */
static int
webgl_call_again(
	struct webgl_call *call,
	const struct webgl_method *method,
	size_t needed,
	vm_value *result)
{
	struct bind_canvas_reclaim *reclaim;
	struct webgl_record *record;
	size_t at;
	int status;
	int retry;
	int refused;
	int error;

	/* The collection, unless a failed one rests it, then what it let go. */
	record = call->webgl->record;
	reclaim = record->window->host.canvas_reclaim;
	retry = bind_reclaim_retry(reclaim, ENOMEM);
	webgl_reclaimed(record->heap);

	/* A collection may move the typed arrays' bytes, so their addresses are taken again. */
	for (at = 0; at < needed; at++)
		webgl_argument_reach(call, call->signature[at], at);

	status = method->run(call, result);
	refused = webgl_context_short(call->context);

	/* How the try went, which rests the collection when it did not help. */
	if (retry) {
		error = 0;
		if (refused)
			error = ENOMEM;
		bind_reclaim_retried(reclaim, error);
	}

	/* Succeeded or thrown: what the member gave. */
	return status;
}

/* Frees the copies of the lists, the source and the name a call was given. */
static void
webgl_call_release(
	struct webgl_call *call)
{
	size_t at;

	/* One place each argument, NULL where there was none. */
	for (at = 0; at < WEBGL_ARGUMENTS; at++)
		free(call->lists[at]);

	/* The strings' copies, empty when there was none. */
	wb_units_release(&call->source);
	wb_buffer_release(&call->text);
}

/* Converts one argument as its letter says (WebIDL's conversions), which may run script. */
static int
webgl_argument_read(
	struct webgl_call *call,
	char letter,
	size_t at)
{
	struct vm_realm *realm;
	union webgl_argument *argument;
	struct vm_string *string;
	uint32_t natural;
	int32_t integer;
	double number;
	int status;

	/* Each letter of struct webgl_method. */
	realm = call->realm;
	argument = &call->arguments[at];
	status = 0;
	switch (letter) {
	case 'e':
		status = vm_to_uint32(realm, call->values[at], &natural);
		if (status == 0)
			argument->number = (GLenum)natural;
		break;
	case 'i':
		status = vm_to_int32(realm, call->values[at], &integer);
		if (status == 0)
			argument->integer = (GLint)integer;
		break;
	case 'f':
		status = vm_to_number(realm, call->values[at], &number);
		if (status == 0)
			argument->real = (GLfloat)number;
		break;
	case 'l':
		status = vm_to_number(realm, call->values[at], &number);
		if (status == 0)
			argument->offset = webgl_offset(number);
		break;
	case 'b':
		argument->flag = (GLboolean)vm_to_boolean(call->values[at]);
		break;
	case 'B':
		status = webgl_object_read(call, at, WEBGL_BUFFER, 1);
		break;
	case 'K':
		status = webgl_object_read(call, at, WEBGL_BUFFER, 0);
		break;
	case 'S':
		status = webgl_object_read(call, at, WEBGL_SHADER, 0);
		break;
	case 's':
		status = webgl_object_read(call, at, WEBGL_SHADER, 1);
		break;
	case 'P':
		status = webgl_object_read(call, at, WEBGL_PROGRAM, 0);
		break;
	case 'p':
		status = webgl_object_read(call, at, WEBGL_PROGRAM, 1);
		break;
	case 'U':
		status = webgl_location_read(call, at, 0);
		break;
	case 'u':
		status = webgl_location_read(call, at, 1);
		break;
	case 'C':
		status = webgl_object_read(call, at, WEBGL_TEXTURE, 1);
		break;
	case 'A':
		status = webgl_object_read(call, at, WEBGL_FRAMEBUFFER, 1);
		break;
	case 'R':
		status = webgl_object_read(call, at, WEBGL_RENDERBUFFER, 1);
		break;
	case 'O':
		status = webgl_object_read(call, at, WEBGL_VERTEX_ARRAY, 1);
		break;
	case 'V':
		status = webgl_view_read(call, at, 0);
		break;
	case 'v':
		status = webgl_view_read(call, at, 1);
		break;
	case 'M':
		status = webgl_picture_read(call, at);
		break;
	case 'F':
		status = webgl_numbers_read(call, at, 0);
		break;
	case 'I':
		status = webgl_numbers_read(call, at, 1);
		break;
	case 'Y':
		status = webgl_source_read(call, at);
		break;
	case 'D':
		status = webgl_data_read(call, at);
		break;
	case 'N':
		status = webgl_name_read(call, at);
		break;
	case 'T':
		status = bind_value_to_units(realm, call->values[at], &call->source);
		break;
	default:
		status = bind_to_string(realm, call->values[at], &string);
		break;
	}
	if (status != 0)
		return status;

	/* Succeeded: the argument. */
	return 0;
}

/*
 * Takes the address and length of a typed array, a buffer source or a list
 * copy, after every conversion: what a script detached meanwhile has nothing.
 */
static void
webgl_argument_reach(
	struct webgl_call *call,
	char letter,
	size_t at)
{
	struct webgl_list *list;
	const void *elements;
	enum js_typed_element type;
	unsigned char *bytes;
	size_t length;

	/* A view has its own place for what it holds. */
	if (letter == 'V' || letter == 'v') {
		webgl_view_reach(call, at);
		return;
	}

	/* Where this argument's address and count go. */
	list = &call->arguments[at].list;

	/* A list copy is where it was made. */
	if (call->forms[at] == WEBGL_FORM_LIST) {
		list->data = call->lists[at];
		return;
	}

	/* The others have nothing to take. */
	if (call->forms[at] != WEBGL_FORM_VIEW)
		return;

	/* A Float32Array's floats or an Int32Array's integers. */
	if (letter == 'F' || letter == 'I') {
		type = JS_TYPED_FLOAT32;
		if (letter == 'I')
			type = JS_TYPED_INT32;
		(void)js_typed_elements(call->values[at], type, &elements, &length);
		list->data = elements;
		list->count = length;
		return;
	}

	/* A buffer source's bytes, from a place that is not NULL when there are none. */
	bytes = NULL;
	length = 0U;
	(void)js_typed_bytes(call->values[at], &bytes, &length);
	list->data = &webgl_no_bytes;
	if (length != 0U)
		list->data = bytes;
	list->count = length;
}

/* Takes the address, length and element type of a view, after every conversion: a detached one has no bytes. */
static void
webgl_view_reach(
	struct webgl_call *call,
	size_t at)
{
	struct webgl_bytes *view;
	enum js_typed_view kind;
	unsigned char *bytes;
	size_t length;

	/* The page's null has no bytes. */
	view = &call->arguments[at].bytes;
	if (call->forms[at] != WEBGL_FORM_VIEW)
		return;

	/* The bytes, from a place that is not NULL when there are none. */
	bytes = NULL;
	length = 0U;
	(void)js_typed_bytes(call->values[at], &bytes, &length);
	view->data = &webgl_no_bytes;
	if (length != 0U)
		view->data = bytes;
	view->count = length;

	/* What it holds, as OpenGL ES names it; 0 for any other. */
	kind = js_typed_view_kind(call->values[at]);
	view->element = 0U;
	if (kind == JS_VIEW_UINT8 || kind == JS_VIEW_UINT8_CLAMPED)
		view->element = GL_UNSIGNED_BYTE;
	else if (kind == JS_VIEW_UINT16)
		view->element = GL_UNSIGNED_SHORT;
	else if (kind == JS_VIEW_FLOAT32)
		view->element = GL_FLOAT;
}

/* Reads a WebGL object of a kind, or null where the operation takes it. */
static int
webgl_object_read(
	struct webgl_call *call,
	size_t at,
	enum webgl_kind kind,
	int nullable)
{
	static const char *const names[] = { "", "WebGLBuffer", "WebGLShader", "WebGLProgram", "WebGLTexture", "WebGLFramebuffer", "WebGLRenderbuffer", "WebGLVertexArrayObjectOES" };
	struct webgl_object *object;
	int found;
	int status;

	/* Null and undefined are no object. */
	call->arguments[at].object = NULL;
	if (nullable && (call->values[at] == VM_VALUE_NULL || call->values[at] == VM_VALUE_UNDEFINED))
		return 0;

	/* One of the page's objects of the kind, of any context: the layer refuses one of another. */
	found = bind_webgl_unwrap(call->values[at], kind, &object);
	if (!found) {
		status = webgl_argument_type(call, at, names[kind]);
		return status;
	}
	call->arguments[at].object = object;

	/* Succeeded: the object, which the pinned argument keeps. */
	return 0;
}

/* Reads a WebGLUniformLocation, or null where the operation takes it. */
static int
webgl_location_read(
	struct webgl_call *call,
	size_t at,
	int nullable)
{
	struct webgl_uniform_location *location;
	int found;
	int status;

	/* Null and undefined are no place. */
	call->arguments[at].location = NULL;
	if (nullable && (call->values[at] == VM_VALUE_NULL || call->values[at] == VM_VALUE_UNDEFINED))
		return 0;

	/* A page's location, of any context: the layer refuses one of another. */
	found = bind_webgl_unwrap_location(call->values[at], &location);
	if (!found) {
		status = webgl_argument_type(call, at, "WebGLUniformLocation");
		return status;
	}
	call->arguments[at].location = location;

	/* Succeeded: the place, which the pinned argument keeps. */
	return 0;
}

/*
 * Reads a Float32List or an Int32List: the typed array of that type itself, or
 * else the numbers another object's iterator gives.
 */
static int
webgl_numbers_read(
	struct webgl_call *call,
	size_t at,
	int integers)
{
	const void *elements;
	const char *name;
	enum js_typed_element type;
	size_t count;
	int is_typed;
	int is_object;
	int status;

	/* The typed array is read after the conversions. */
	type = JS_TYPED_FLOAT32;
	name = "Float32List";
	if (integers) {
		type = JS_TYPED_INT32;
		name = "Int32List";
	}
	is_typed = js_typed_elements(call->values[at], type, &elements, &count);
	if (is_typed) {
		call->forms[at] = WEBGL_FORM_VIEW;
		return 0;
	}

	/* Anything else must be an object with an iterator. */
	is_object = vm_value_is_object(call->values[at]);
	if (!is_object) {
		status = webgl_argument_type(call, at, name);
		return status;
	}
	status = webgl_list_read(call, at, integers);
	if (status != 0)
		return status;

	/* Succeeded: the list's copy. */
	return 0;
}

/* Copies the numbers an iterable gives; a throw of ours or of a conversion closes the iteration. */
static int
webgl_list_read(
	struct webgl_call *call,
	size_t at,
	int integers)
{
	struct vm_realm *realm;
	union webgl_number number;
	vm_value iterator;
	vm_value item;
	int32_t integer;
	double real;
	size_t count;
	size_t room;
	size_t mark;
	int done;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	realm = call->realm;
	mark = vm_pin_enter(realm->heap);
	vm_pin_local(realm->heap, &iterator);
	vm_pin_local(realm->heap, &item);

	/* The iterator of the value. */
	status = vm_iter_start(realm, call->values[at], &iterator);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Each number in turn, converted as the list's numbers are. */
	count = 0U;
	room = 0U;
	for (;;) {
		item = VM_VALUE_UNDEFINED;
		status = vm_iter_next(realm, iterator, &item, &done);
		if (status != 0 || done)
			break;
		if (integers) {
			status = vm_to_int32(realm, item, &integer);
			if (status == 0)
				number.integer = (GLint)integer;
		} else {
			status = vm_to_number(realm, item, &real);
			if (status == 0)
				number.real = (GLfloat)real;
		}
		if (status == 0)
			status = webgl_list_append(call, at, count, &room, number);
		if (status != 0) {
			if (status == VM_THROWN)
				(void)vm_iter_close(realm, iterator, 1);
			break;
		}
		count++;
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	call->arguments[at].list.count = count;
	call->forms[at] = WEBGL_FORM_LIST;

	/* Succeeded: every number. */
	return vm_pin_return(realm->heap, mark, 0);
}

/* Puts a number at the end of a list's copy, which grows to twice its room. */
static int
webgl_list_append(
	struct webgl_call *call,
	size_t at,
	size_t count,
	size_t *room,
	union webgl_number number)
{
	union webgl_number *numbers;
	union webgl_number *grown;
	size_t wanted;
	int status;

	/* A list longer than any a page may mean. */
	if (count >= WEBGL_LIST_MOST) {
		status = vm_throw_range_error(call->realm, "Invalid array length");
		return status;
	}

	/* More room when it is full. */
	if (count == *room) {
		wanted = *room * 2U;
		if (wanted == 0U)
			wanted = WEBGL_LIST_FIRST;
		grown = realloc(call->lists[at], wanted * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		call->lists[at] = grown;
		*room = wanted;
	}
	numbers = call->lists[at];
	numbers[count] = number;

	/* Succeeded: the number. */
	return 0;
}

/*
 * Reads a name: its UTF-8, and whether it has a zero character, which a C
 * string cannot carry.  A surrogate without its pair becomes U+FFFD, which the
 * layer refuses as a character GLSL has not.
 */
static int
webgl_name_read(
	struct webgl_call *call,
	size_t at)
{
	struct wb_units units;
	size_t index;
	int status;

	/* The characters of the string the value gives. */
	wb_units_init(&units);
	status = bind_value_to_units(call->realm, call->values[at], &units);
	if (status == 0) {
		/* A zero character would end the C string early. */
		for (index = 0U; index < units.length; index++) {
			if (units.data[index] == 0U)
				call->zero_text = 1;
		}
		status = wb_units_to_utf8(units.data, units.length, &call->text);
	}
	wb_units_release(&units);
	if (status != 0)
		return status;

	/* Succeeded: the name. */
	return 0;
}

/* Reads a buffer source, which bufferSubData demands. */
static int
webgl_source_read(
	struct webgl_call *call,
	size_t at)
{
	unsigned char *bytes;
	size_t length;
	int is_source;
	int status;

	/* An ArrayBuffer, a typed array or a DataView; its bytes are taken after the conversions. */
	is_source = js_typed_bytes(call->values[at], &bytes, &length);
	if (!is_source) {
		status = webgl_argument_type(call, at, "(ArrayBuffer or ArrayBufferView)");
		return status;
	}
	call->forms[at] = WEBGL_FORM_VIEW;

	/* Succeeded: a source. */
	return 0;
}

/* Reads the second argument of bufferData: null, a buffer source, or else a size. */
static int
webgl_data_read(
	struct webgl_call *call,
	size_t at)
{
	unsigned char *bytes;
	double number;
	size_t length;
	int is_source;
	int status;

	/* The page's null has no bytes. */
	call->forms[at] = WEBGL_FORM_NULL;
	call->arguments[at].list.data = NULL;
	call->arguments[at].list.count = 0U;
	if (call->values[at] == VM_VALUE_NULL || call->values[at] == VM_VALUE_UNDEFINED)
		return 0;

	/* A buffer source's bytes are taken after the conversions. */
	is_source = js_typed_bytes(call->values[at], &bytes, &length);
	if (is_source) {
		call->forms[at] = WEBGL_FORM_VIEW;
		return 0;
	}

	/* Anything else, an object too, is a size. */
	status = vm_to_number(call->realm, call->values[at], &number);
	if (status != 0)
		return status;
	call->arguments[at].offset = webgl_offset(number);
	call->forms[at] = WEBGL_FORM_SIZE;

	/* Succeeded: a size. */
	return 0;
}

/* Reads an ArrayBufferView, or null where the operation takes it; its bytes are taken after the conversions. */
static int
webgl_view_read(
	struct webgl_call *call,
	size_t at,
	int nullable)
{
	struct webgl_bytes *view;
	enum js_typed_view kind;
	int status;

	/* Null and undefined are no view. */
	view = &call->arguments[at].bytes;
	view->data = NULL;
	view->count = 0U;
	view->element = 0U;
	call->forms[at] = WEBGL_FORM_NULL;
	if (nullable && (call->values[at] == VM_VALUE_NULL || call->values[at] == VM_VALUE_UNDEFINED))
		return 0;

	/* A typed array or a DataView; an ArrayBuffer is none. */
	kind = js_typed_view_kind(call->values[at]);
	if (kind == JS_VIEW_NONE) {
		status = webgl_argument_type(call, at, "ArrayBufferView");
		return status;
	}
	call->forms[at] = WEBGL_FORM_VIEW;

	/* Succeeded: a view. */
	return 0;
}

/* Checks that an argument is a picture, which is read once every conversion is done. */
static int
webgl_picture_read(
	struct webgl_call *call,
	size_t at)
{
	int found;
	int status;

	/* A picture of the page's, or a TypeError. */
	status = bind_webgl_picture_check(call, at, &found);
	if (status != 0)
		return status;
	if (!found) {
		status = webgl_argument_type(call, at, "TexImageSource");
		return status;
	}

	/* Succeeded: a picture. */
	return 0;
}

/* A number as WebIDL's long long takes it: NaN and infinity are 0, else cut toward 0 and reduced modulo 2^64. */
static int64_t
webgl_offset(
	double number)
{
	double whole;
	int finite;

	/* Neither NaN nor an infinity is a number of bytes. */
	finite = isfinite(number);
	if (!finite)
		return 0;

	/* The remainder, moved into the signed range by exact steps. */
	whole = fmod(trunc(number), WEBGL_TWO_64);
	if (whole >= WEBGL_TWO_63)
		whole -= WEBGL_TWO_64;
	if (whole < -WEBGL_TWO_63)
		whole += WEBGL_TWO_64;

	/* Succeeded: the number in the range. */
	return (int64_t)whole;
}

/* Throws the TypeError of an argument of another type. */
static int
webgl_argument_type(
	struct webgl_call *call,
	size_t at,
	const char *type)
{
	char message[192];
	int status;

	/* The words browsers use; parameters are counted from 1. */
	(void)snprintf(message, sizeof(message), "Failed to execute '%s' on 'WebGLRenderingContext': parameter %u is not of type '%s'.", call->name, (unsigned)at + 1U, type);
	status = vm_throw_type_error(call->realm, message);

	/* Reports the throw. */
	return status;
}

/* Throws the TypeError of an operation given too few arguments. */
static int
webgl_arguments_short(
	struct vm_realm *realm,
	const char *name,
	unsigned needed,
	unsigned count)
{
	const char *plural;
	char message[192];
	int status;

	/* The words browsers use. */
	plural = "s";
	if (needed == 1U)
		plural = "";
	(void)snprintf(message, sizeof(message), "Failed to execute '%s' on 'WebGLRenderingContext': %u argument%s required, but only %u present.", name, needed, plural, count);
	status = vm_throw_type_error(realm, message);

	/* Reports the throw. */
	return status;
}

/* Throws the TypeError of a number of arguments that no form of the operation takes. */
static int
webgl_arguments_form(
	struct vm_realm *realm,
	const char *name,
	unsigned count)
{
	char message[192];
	int status;

	/* The words of the other TypeErrors of an argument. */
	(void)snprintf(message, sizeof(message), "Failed to execute '%s' on 'WebGLRenderingContext': no form of it takes %u arguments.", name, count);
	status = vm_throw_type_error(realm, message);

	/* Reports the throw. */
	return status;
}

/* The script's true or false. */
static vm_value
webgl_boolean(
	int flag)
{
	if (flag)
		return VM_VALUE_TRUE;

	/* Succeeded: false. */
	return VM_VALUE_FALSE;
}

/* Puts a data property on an object held in a pinned slot, its value held in another. */
static int
webgl_member_set(
	struct vm_realm *realm,
	const vm_value *object,
	const char *name,
	const vm_value *value)
{
	vm_value key;
	int error;

	/* The key, which never moves, before the object and the value are read. */
	key = vm_key_from_ascii(realm->heap, name);
	if (key == VM_VALUE_EMPTY)
		return ENOMEM;
	error = vm_object_define(realm->heap, vm_object_of(*object), key, *value, VM_PROPERTY_DEFAULT);
	if (error != 0)
		return error;

	/* Succeeded: the member. */
	return 0;
}

/* getError(): 0 once the page left the context. */
static int
webgl_get_error_run(
	struct webgl_call *call,
	vm_value *result)
{
	GLenum error;

	error = GL_NO_ERROR;
	if (call->context != NULL)
		error = webgl_get_error(call->context);

	/* A loseContext or a restoreContext refused is told once, after what the layer holds. */
	if (error == GL_NO_ERROR && call->context != NULL && call->webgl->lost_operation) {
		call->webgl->lost_operation = 0;
		error = GL_INVALID_OPERATION;
	}

	/* Succeeded: the error's number. */
	*result = vm_value_int32((int32_t)error);
	return 0;
}

/* getContextAttributes(): what was given and what was asked, or null once lost. */
static int
webgl_context_attributes_run(
	struct webgl_call *call,
	vm_value *result)
{
	static const char *const powers[] = { "default", "low-power", "high-performance" };
	struct webgl_attributes given;
	struct vm_realm *realm;
	struct bind_webgl *webgl;
	vm_value object;
	vm_value value;
	size_t mark;
	int lost;
	int status;

	/* Null once the context is lost or left. */
	*result = VM_VALUE_NULL;
	if (call->context == NULL)
		return 0;
	lost = webgl_context_lost(call->context);
	if (lost)
		return 0;
	webgl_context_attributes(call->context, &given);
	realm = call->realm;
	webgl = call->webgl;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	object = VM_VALUE_UNDEFINED;
	value = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &value);
	object = vm_value_cell(vm_object_create(realm->heap, realm->object_prototype));
	if (object == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);

	/* Each member, in the order of the names. */
	value = webgl_boolean(given.alpha);
	status = webgl_member_set(realm, &object, "alpha", &value);
	if (status == 0) {
		value = webgl_boolean(given.antialias);
		status = webgl_member_set(realm, &object, "antialias", &value);
	}
	if (status == 0) {
		value = webgl_boolean(given.depth);
		status = webgl_member_set(realm, &object, "depth", &value);
	}
	if (status == 0) {
		value = webgl_boolean(webgl->desynchronized);
		status = webgl_member_set(realm, &object, "desynchronized", &value);
	}
	if (status == 0) {
		value = webgl_boolean(webgl->fail_if_major_performance_caveat);
		status = webgl_member_set(realm, &object, "failIfMajorPerformanceCaveat", &value);
	}
	if (status == 0)
		status = bind_string(realm, powers[webgl->power_preference], &value);
	if (status == 0)
		status = webgl_member_set(realm, &object, "powerPreference", &value);
	if (status == 0) {
		value = webgl_boolean(given.premultiplied_alpha);
		status = webgl_member_set(realm, &object, "premultipliedAlpha", &value);
	}
	if (status == 0) {
		value = webgl_boolean(given.preserve_drawing_buffer);
		status = webgl_member_set(realm, &object, "preserveDrawingBuffer", &value);
	}
	if (status == 0) {
		value = webgl_boolean(given.stencil);
		status = webgl_member_set(realm, &object, "stencil", &value);
	}
	if (status == 0) {
		value = webgl_boolean(webgl->xr_compatible);
		status = webgl_member_set(realm, &object, "xrCompatible", &value);
	}
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* Succeeded: the new object. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/* isContextLost(). */
static int
webgl_context_lost_run(
	struct webgl_call *call,
	vm_value *result)
{
	int lost;

	lost = 1;
	if (call->context != NULL)
		lost = webgl_context_lost(call->context);

	/* Succeeded: whether it is. */
	*result = webgl_boolean(lost);
	return 0;
}

/* The canvas attribute: the element or the OffscreenCanvas the context belongs to. */
static int
webgl_canvas_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct bind_window *window;
	int status;

	/* An OffscreenCanvas is its own object. */
	if (call->webgl->offscreen != NULL) {
		*result = vm_value_cell(call->webgl->offscreen->object);
		return 0;
	}

	/* An element is wrapped. */
	window = bind_window_of(call->realm);
	status = bind_wrap(window, &call->webgl->element->node, result);
	if (status != 0)
		return status;

	/* Succeeded: the canvas. */
	return 0;
}

/* drawingBufferWidth: the buffer's, 0 once the page left the context. */
static int
webgl_width_run(
	struct webgl_call *call,
	vm_value *result)
{
	uint32_t width;
	uint32_t height;

	width = 0U;
	if (call->context != NULL) {
		webgl_size_fit(call->webgl);
		webgl_context_size(call->context, &width, &height);
	}

	/* Succeeded: the width. */
	*result = vm_value_int32((int32_t)width);
	return 0;
}

/* drawingBufferHeight: the buffer's, 0 once the page left the context. */
static int
webgl_height_run(
	struct webgl_call *call,
	vm_value *result)
{
	uint32_t width;
	uint32_t height;

	height = 0U;
	if (call->context != NULL) {
		webgl_size_fit(call->webgl);
		webgl_context_size(call->context, &width, &height);
	}

	/* Succeeded: the height. */
	*result = vm_value_int32((int32_t)height);
	return 0;
}
