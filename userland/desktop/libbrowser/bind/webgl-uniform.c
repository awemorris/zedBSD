/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of WebGLRenderingContext on uniforms: their places, the
 * values a page sets, one by one or as a list, and reads back.  webgl-call.c
 * converts the arguments; the layer (webgl/) checks each value against the
 * table of the program's last link and records the errors.
 */

#include "bind/webgl-internal.h"

#include <errno.h>

/* Set in the operation of a member that takes its numbers one by one; the rest of it is the components or columns. */
#define WEBGL_UNIFORM_ONE	0x10

static int webgl_uniform_place(struct webgl_call *call, vm_value *result);
static int webgl_uniform_read(struct webgl_call *call, vm_value *result);
static int webgl_uniform_float(struct webgl_call *call, vm_value *result);
static int webgl_uniform_integer(struct webgl_call *call, vm_value *result);
static int webgl_uniform_square(struct webgl_call *call, vm_value *result);

/*
 * The operations of the uniforms: the operation of a setter is the components
 * of one element (the columns of a matrix).  The table is constant for the
 * life of the program.
 */
const struct webgl_method webgl_uniform_methods[] = {
	{ "getUniform", "PU", 0, 0, webgl_uniform_read },
	{ "getUniformLocation", "PN", 0, 0, webgl_uniform_place },
	{ "uniform1f", "uf", 0, 1 | WEBGL_UNIFORM_ONE, webgl_uniform_float },
	{ "uniform2f", "uff", 0, 2 | WEBGL_UNIFORM_ONE, webgl_uniform_float },
	{ "uniform3f", "ufff", 0, 3 | WEBGL_UNIFORM_ONE, webgl_uniform_float },
	{ "uniform4f", "uffff", 0, 4 | WEBGL_UNIFORM_ONE, webgl_uniform_float },
	{ "uniform1i", "ui", 0, 1 | WEBGL_UNIFORM_ONE, webgl_uniform_integer },
	{ "uniform2i", "uii", 0, 2 | WEBGL_UNIFORM_ONE, webgl_uniform_integer },
	{ "uniform3i", "uiii", 0, 3 | WEBGL_UNIFORM_ONE, webgl_uniform_integer },
	{ "uniform4i", "uiiii", 0, 4 | WEBGL_UNIFORM_ONE, webgl_uniform_integer },
	{ "uniform1fv", "uF", 0, 1, webgl_uniform_float },
	{ "uniform2fv", "uF", 0, 2, webgl_uniform_float },
	{ "uniform3fv", "uF", 0, 3, webgl_uniform_float },
	{ "uniform4fv", "uF", 0, 4, webgl_uniform_float },
	{ "uniform1iv", "uI", 0, 1, webgl_uniform_integer },
	{ "uniform2iv", "uI", 0, 2, webgl_uniform_integer },
	{ "uniform3iv", "uI", 0, 3, webgl_uniform_integer },
	{ "uniform4iv", "uI", 0, 4, webgl_uniform_integer },
	{ "uniformMatrix2fv", "ubF", 0, 2, webgl_uniform_square },
	{ "uniformMatrix3fv", "ubF", 0, 3, webgl_uniform_square },
	{ "uniformMatrix4fv", "ubF", 0, 4, webgl_uniform_square },
	{ NULL, NULL, 0, 0, NULL }
};

/* getUniformLocation: a new WebGLUniformLocation, or null. */
static int
webgl_uniform_place(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_uniform_location *location;
	int status;

	/* A context the page left has no places. */
	*result = VM_VALUE_NULL;
	if (call->context == NULL)
		return 0;

	/* A C string cannot carry a zero character, so the layer is not asked. */
	if (call->zero_text) {
		webgl_refuse_name(call->context, call->name);
		return 0;
	}
	location = webgl_get_uniform_location(call->context, call->arguments[0].object, wb_buffer_string(&call->text));
	if (location == NULL)
		return 0;

	/* The page's object, which takes the place also when it cannot be made. */
	status = bind_webgl_wrap_location(call->realm, location, result);
	if (status != 0)
		return status;

	/* Succeeded: the place. */
	return 0;
}

/* getUniform: the value at a place, as its type has it, or null. */
static int
webgl_uniform_read(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_value value;
	int status;

	/* A context the page left has no values. */
	*result = VM_VALUE_NULL;
	if (call->context == NULL)
		return 0;

	/* The layer's answer, then the page's value of it. */
	webgl_get_uniform(call->context, call->arguments[0].object, call->arguments[1].location, &value);
	status = bind_webgl_value(call->realm, &value, result);
	if (status != 0)
		return status;

	/* Succeeded: the value. */
	return 0;
}

/* uniform1f to uniform4f and uniform1fv to uniform4fv. */
static int
webgl_uniform_float(
	struct webgl_call *call,
	vm_value *result)
{
	GLfloat numbers[4];
	const GLfloat *values;
	unsigned components;
	unsigned at;
	size_t count;
	int one;

	/* A context the page left does nothing. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* The numbers: those after the place, or a list's. */
	components = (unsigned)(call->operation & ~WEBGL_UNIFORM_ONE);
	one = 0;
	if ((call->operation & WEBGL_UNIFORM_ONE) != 0)
		one = 1;
	if (one) {
		for (at = 0U; at < components; at++)
			numbers[at] = call->arguments[at + 1U].real;
		values = numbers;
		count = components;
	} else {
		values = call->arguments[1].list.data;
		count = call->arguments[1].list.count;
	}
	webgl_uniform_floats(call->context, call->name, call->arguments[0].location, components, one, values, count);

	/* Succeeded: the call ran. */
	return 0;
}

/* uniform1i to uniform4i and uniform1iv to uniform4iv. */
static int
webgl_uniform_integer(
	struct webgl_call *call,
	vm_value *result)
{
	GLint numbers[4];
	const GLint *values;
	unsigned components;
	unsigned at;
	size_t count;
	int one;

	/* A context the page left does nothing. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* The numbers: those after the place, or a list's. */
	components = (unsigned)(call->operation & ~WEBGL_UNIFORM_ONE);
	one = 0;
	if ((call->operation & WEBGL_UNIFORM_ONE) != 0)
		one = 1;
	if (one) {
		for (at = 0U; at < components; at++)
			numbers[at] = call->arguments[at + 1U].integer;
		values = numbers;
		count = components;
	} else {
		values = call->arguments[1].list.data;
		count = call->arguments[1].list.count;
	}
	webgl_uniform_integers(call->context, call->name, call->arguments[0].location, components, one, values, count);

	/* Succeeded: the call ran. */
	return 0;
}

/* uniformMatrix2fv to uniformMatrix4fv. */
static int
webgl_uniform_square(
	struct webgl_call *call,
	vm_value *result)
{
	const struct webgl_list *list;
	unsigned columns;
	int transpose;

	/* A context the page left does nothing. */
	*result = VM_VALUE_UNDEFINED;
	if (call->context == NULL)
		return 0;

	/* The list of whole matrices, which the layer counts. */
	list = &call->arguments[2].list;
	columns = (unsigned)call->operation;
	transpose = 0;
	if (call->arguments[1].flag != GL_FALSE)
		transpose = 1;
	webgl_uniform_matrix(call->context, call->name, call->arguments[0].location, columns, transpose, list->data, list->count);

	/* Succeeded: the call ran. */
	return 0;
}
