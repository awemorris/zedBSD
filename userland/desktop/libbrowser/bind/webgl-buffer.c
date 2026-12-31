/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The operations of WebGLRenderingContext on buffers and vertex attributes,
 * and the draws.  webgl-call.c converts the arguments and takes the addresses
 * of the bytes and lists; the layer (webgl/) checks them, records the errors
 * and keeps the copies it needs.
 */

#include "bind/webgl-internal.h"

#include <errno.h>

/* Which operation of this file a member is. */
enum webgl_buffer_operation {
	WEBGL_OP_BIND_BUFFER,
	WEBGL_OP_BUFFER_DATA,
	WEBGL_OP_BUFFER_SUB_DATA,
	WEBGL_OP_CREATE_BUFFER,
	WEBGL_OP_DELETE_BUFFER,
	WEBGL_OP_DISABLE_ARRAY,
	WEBGL_OP_DRAW_ARRAYS,
	WEBGL_OP_DRAW_ELEMENTS,
	WEBGL_OP_ENABLE_ARRAY,
	WEBGL_OP_GET_BUFFER_PARAMETER,
	WEBGL_OP_GET_ATTRIB,
	WEBGL_OP_GET_ATTRIB_OFFSET,
	WEBGL_OP_IS_BUFFER,
	WEBGL_OP_ATTRIB_1F,
	WEBGL_OP_ATTRIB_2F,
	WEBGL_OP_ATTRIB_3F,
	WEBGL_OP_ATTRIB_4F,
	WEBGL_OP_ATTRIB_1FV,
	WEBGL_OP_ATTRIB_2FV,
	WEBGL_OP_ATTRIB_3FV,
	WEBGL_OP_ATTRIB_4FV,
	WEBGL_OP_ATTRIB_POINTER
};

static int webgl_buffer_run(struct webgl_call *call, vm_value *result);
static void webgl_buffer_left(int operation, vm_value *result);
static int webgl_buffer_answer(struct webgl_call *call, vm_value *result);
static void webgl_data_give(struct webgl_call *call);
static void webgl_data_weigh(const struct webgl_call *call);
static void webgl_attribute_numbers(struct webgl_call *call, unsigned components);
static void webgl_attribute_list(struct webgl_call *call, unsigned components);

/* The operations of the buffers, the attributes and the draws.  The table is constant for the life of the program. */
const struct webgl_method webgl_buffer_methods[] = {
	{ "bindBuffer", "eB", 0, WEBGL_OP_BIND_BUFFER, webgl_buffer_run },
	{ "bufferData", "eDe", 0, WEBGL_OP_BUFFER_DATA, webgl_buffer_run },
	{ "bufferSubData", "elY", 0, WEBGL_OP_BUFFER_SUB_DATA, webgl_buffer_run },
	{ "createBuffer", "", 0, WEBGL_OP_CREATE_BUFFER, webgl_buffer_run },
	{ "deleteBuffer", "B", 0, WEBGL_OP_DELETE_BUFFER, webgl_buffer_run },
	{ "disableVertexAttribArray", "e", 0, WEBGL_OP_DISABLE_ARRAY, webgl_buffer_run },
	{ "drawArrays", "eii", 1, WEBGL_OP_DRAW_ARRAYS, webgl_buffer_run },
	{ "drawElements", "eiel", 1, WEBGL_OP_DRAW_ELEMENTS, webgl_buffer_run },
	{ "enableVertexAttribArray", "e", 0, WEBGL_OP_ENABLE_ARRAY, webgl_buffer_run },
	{ "getBufferParameter", "ee", 0, WEBGL_OP_GET_BUFFER_PARAMETER, webgl_buffer_run },
	{ "getVertexAttrib", "ee", 0, WEBGL_OP_GET_ATTRIB, webgl_buffer_run },
	{ "getVertexAttribOffset", "ee", 0, WEBGL_OP_GET_ATTRIB_OFFSET, webgl_buffer_run },
	{ "isBuffer", "B", 0, WEBGL_OP_IS_BUFFER, webgl_buffer_run },
	{ "vertexAttrib1f", "ef", 0, WEBGL_OP_ATTRIB_1F, webgl_buffer_run },
	{ "vertexAttrib2f", "eff", 0, WEBGL_OP_ATTRIB_2F, webgl_buffer_run },
	{ "vertexAttrib3f", "efff", 0, WEBGL_OP_ATTRIB_3F, webgl_buffer_run },
	{ "vertexAttrib4f", "effff", 0, WEBGL_OP_ATTRIB_4F, webgl_buffer_run },
	{ "vertexAttrib1fv", "eF", 0, WEBGL_OP_ATTRIB_1FV, webgl_buffer_run },
	{ "vertexAttrib2fv", "eF", 0, WEBGL_OP_ATTRIB_2FV, webgl_buffer_run },
	{ "vertexAttrib3fv", "eF", 0, WEBGL_OP_ATTRIB_3FV, webgl_buffer_run },
	{ "vertexAttrib4fv", "eF", 0, WEBGL_OP_ATTRIB_4FV, webgl_buffer_run },
	{ "vertexAttribPointer", "eiebil", 0, WEBGL_OP_ATTRIB_POINTER, webgl_buffer_run },
	{ NULL, NULL, 0, 0, NULL }
};

/* Runs one operation of the buffers, the attributes or the draws. */
static int
webgl_buffer_run(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_context *context;
	const union webgl_argument *argument;
	int64_t offset;
	uint64_t bytes;
	int status;
	int is_buffer;

	/* A context the page left does nothing, and answers as WebGL says of a lost one. */
	*result = VM_VALUE_UNDEFINED;
	context = call->context;
	argument = call->arguments;
	if (context == NULL) {
		webgl_buffer_left(call->operation, result);
		return 0;
	}

	/* One operation of the layer each; those that answer make the page's value after the layer is done. */
	switch (call->operation) {
	case WEBGL_OP_BIND_BUFFER:
		webgl_bind_buffer(context, argument[0].number, argument[1].object);
		break;
	case WEBGL_OP_BUFFER_DATA:
		webgl_data_give(call);
		webgl_data_weigh(call);
		break;
	case WEBGL_OP_BUFFER_SUB_DATA:
		webgl_buffer_sub_data(context, argument[0].number, argument[1].offset, argument[2].list.data, argument[2].list.count);
		break;
	case WEBGL_OP_CREATE_BUFFER:
	case WEBGL_OP_GET_BUFFER_PARAMETER:
	case WEBGL_OP_GET_ATTRIB:
		status = webgl_buffer_answer(call, result);
		if (status != 0)
			return status;
		break;
	case WEBGL_OP_DELETE_BUFFER:
		webgl_delete_buffer(context, argument[0].object);

		/* What is left of it, if something keeps it, is what the heap is told of. */
		if (argument[0].object != NULL) {
			bytes = webgl_object_bytes(argument[0].object);
			bind_webgl_weigh(call->realm->heap, argument[0].object, (size_t)bytes);
		}
		break;
	case WEBGL_OP_DISABLE_ARRAY:
		webgl_disable_vertex_attrib_array(context, argument[0].number);
		break;
	case WEBGL_OP_DRAW_ARRAYS:
		webgl_draw_arrays(context, argument[0].number, argument[1].integer, argument[2].integer);
		break;
	case WEBGL_OP_DRAW_ELEMENTS:
		webgl_draw_elements(context, argument[0].number, argument[1].integer, argument[2].number, argument[3].offset);
		break;
	case WEBGL_OP_ENABLE_ARRAY:
		webgl_enable_vertex_attrib_array(context, argument[0].number);
		break;
	case WEBGL_OP_GET_ATTRIB_OFFSET:
		offset = webgl_get_vertex_attrib_offset(context, argument[0].number, argument[1].number);
		*result = vm_value_number((double)offset);
		break;
	case WEBGL_OP_IS_BUFFER:
		is_buffer = webgl_is_buffer(context, argument[0].object);
		*result = VM_VALUE_FALSE;
		if (is_buffer)
			*result = VM_VALUE_TRUE;
		break;
	case WEBGL_OP_ATTRIB_1F:
		webgl_attribute_numbers(call, 1U);
		break;
	case WEBGL_OP_ATTRIB_2F:
		webgl_attribute_numbers(call, 2U);
		break;
	case WEBGL_OP_ATTRIB_3F:
		webgl_attribute_numbers(call, 3U);
		break;
	case WEBGL_OP_ATTRIB_4F:
		webgl_attribute_numbers(call, 4U);
		break;
	case WEBGL_OP_ATTRIB_1FV:
		webgl_attribute_list(call, 1U);
		break;
	case WEBGL_OP_ATTRIB_2FV:
		webgl_attribute_list(call, 2U);
		break;
	case WEBGL_OP_ATTRIB_3FV:
		webgl_attribute_list(call, 3U);
		break;
	case WEBGL_OP_ATTRIB_4FV:
		webgl_attribute_list(call, 4U);
		break;
	case WEBGL_OP_ATTRIB_POINTER:
		webgl_vertex_attrib_pointer(context, argument[0].number, argument[1].integer, argument[2].number, argument[3].flag, argument[4].integer, argument[5].offset);
		break;
	default:
		break;
	}

	/* Succeeded: the operation ran. */
	return 0;
}

/* What the members that answer give once the page left the context: null, false or 0. */
static void
webgl_buffer_left(
	int operation,
	vm_value *result)
{
	/* The kind of answer of each member that has one. */
	switch (operation) {
	case WEBGL_OP_CREATE_BUFFER:
	case WEBGL_OP_GET_BUFFER_PARAMETER:
	case WEBGL_OP_GET_ATTRIB:
		*result = VM_VALUE_NULL;
		break;
	case WEBGL_OP_IS_BUFFER:
		*result = VM_VALUE_FALSE;
		break;
	case WEBGL_OP_GET_ATTRIB_OFFSET:
		*result = vm_value_int32(0);
		break;
	default:
		break;
	}
}

/* createBuffer, getBufferParameter and getVertexAttrib: the layer is done before the page's value is made. */
static int
webgl_buffer_answer(
	struct webgl_call *call,
	vm_value *result)
{
	struct webgl_object *buffer;
	struct webgl_value value;
	int status;

	/* A new buffer, or null when the layer gives none; the wrapper takes its hold. */
	if (call->operation == WEBGL_OP_CREATE_BUFFER) {
		buffer = webgl_create_buffer(call->context);
		status = bind_webgl_wrap(call->realm, buffer, 1, result);
		return status;
	}

	/* The answer of a query. */
	if (call->operation == WEBGL_OP_GET_ATTRIB)
		webgl_get_vertex_attrib(call->context, call->arguments[0].number, call->arguments[1].number, &value);
	else
		webgl_get_buffer_parameter(call->context, call->arguments[0].number, call->arguments[1].number, &value);
	status = bind_webgl_value(call->realm, &value, result);

	/* Reports the value made, or why not. */
	return status;
}

/* bufferData: a size, or the bytes (NULL for the page's null). */
static void
webgl_data_give(
	struct webgl_call *call)
{
	const union webgl_argument *argument;

	/* The second argument's form says which of the layer's two calls it is. */
	argument = call->arguments;
	if (call->forms[1] == WEBGL_FORM_SIZE) {
		webgl_buffer_data_size(call->context, argument[0].number, argument[1].offset, argument[2].number);
		return;
	}
	webgl_buffer_data(call->context, argument[0].number, argument[1].list.data, argument[1].list.count, argument[2].number);
}

/*
 * Tells the heap the bytes the bound buffer takes after bufferData, the old
 * ones when the layer refused the call.  The query of a binding records no
 * error.
 */
static void
webgl_data_weigh(
	const struct webgl_call *call)
{
	struct webgl_value value;
	struct webgl_object *object;
	uint64_t bytes;
	GLenum target;
	GLenum binding;

	/* The binding of the target; another target has no buffer. */
	target = call->arguments[0].number;
	if (target == GL_ARRAY_BUFFER)
		binding = GL_ARRAY_BUFFER_BINDING;
	else if (target == GL_ELEMENT_ARRAY_BUFFER)
		binding = GL_ELEMENT_ARRAY_BUFFER_BINDING;
	else
		return;

	/* The buffer bound, when the context has one. */
	webgl_get_parameter(call->context, binding, &value);
	if (value.kind != WEBGL_VALUE_OBJECT)
		return;
	object = value.as.object;

	/* What it takes: the store and the layer's copy of an element array. */
	bytes = webgl_object_bytes(object);
	bind_webgl_weigh(call->realm->heap, object, (size_t)bytes);
}

/* vertexAttrib1f to vertexAttrib4f: the numbers given one by one. */
static void
webgl_attribute_numbers(
	struct webgl_call *call,
	unsigned components)
{
	GLfloat numbers[4];
	unsigned at;

	/* Those after the index. */
	for (at = 0U; at < components; at++)
		numbers[at] = call->arguments[at + 1U].real;
	webgl_vertex_attrib_floats(call->context, call->name, call->arguments[0].number, components, numbers, components);
}

/* vertexAttrib1fv to vertexAttrib4fv: the numbers of a Float32List. */
static void
webgl_attribute_list(
	struct webgl_call *call,
	unsigned components)
{
	const struct webgl_list *list;

	/* The second argument's numbers, which the layer counts. */
	list = &call->arguments[1].list;
	webgl_vertex_attrib_floats(call->context, call->name, call->arguments[0].number, components, list->data, list->count);
}
