/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vertex attributes: each one's array (its buffer, format and divisor),
 * whether it is on and the value it has while it is off.  The layer keeps all
 * of them itself, for a draw to check what it reaches and for getVertexAttrib,
 * and gives OpenGL ES only what passed its checks.
 */

#include "webgl/internal.h"

#include <string.h>

/* The largest stride WebGL allows. */
#define ATTRIBUTE_MOST_STRIDE	255

/*
 * A type of vertex data: since which version of WebGL there is, the bytes of
 * one number (of the whole element for a packed type) and whether the four
 * numbers of an element are packed into one.
 */
struct attribute_type {
	GLenum type;
	unsigned version;
	uint32_t bytes;
	int packed;
};

/* The types a vertex array may have, which the checks and the sizes both read; FIXED is none of them. */
static const struct attribute_type attribute_types[] = {
	{ GL_BYTE, 1U, 1U, 0 },
	{ GL_UNSIGNED_BYTE, 1U, 1U, 0 },
	{ GL_SHORT, 1U, 2U, 0 },
	{ GL_UNSIGNED_SHORT, 1U, 2U, 0 },
	{ GL_FLOAT, 1U, 4U, 0 },
	{ GL_HALF_FLOAT, 2U, 2U, 0 },
	{ GL_INT, 2U, 4U, 0 },
	{ GL_UNSIGNED_INT, 2U, 4U, 0 },
	{ GL_INT_2_10_10_10_REV, 2U, 4U, 1 },
	{ GL_UNSIGNED_INT_2_10_10_10_REV, 2U, 4U, 1 }
};

/* The count of the types. */
#define ATTRIBUTE_TYPES		(sizeof(attribute_types) / sizeof(attribute_types[0]))

static int attribute_ready(struct webgl_context *context, GLuint index, const char *function);
static const struct attribute_type *attribute_type_find(unsigned version, GLenum type);
static void attribute_set_enabled(struct webgl_context *context, GLuint index, int on, const char *function);
static void attribute_answer_bool(struct webgl_value *value, int on);
static void attribute_answer_int(struct webgl_value *value, GLint number);

/*
 * Makes an attribute read its array.
 */
void
webgl_enable_vertex_attrib_array(
	struct webgl_context *context,
	GLuint index)
{
	attribute_set_enabled(context, index, 1, "enableVertexAttribArray");
}

/*
 * Makes an attribute take its current value instead of its array.
 */
void
webgl_disable_vertex_attrib_array(
	struct webgl_context *context,
	GLuint index)
{
	attribute_set_enabled(context, index, 0, "disableVertexAttribArray");
}

/*
 * Gives an attribute its array: the buffer bound to the array target now,
 * which the attribute holds from then on, and how to read it.
 */
void
webgl_vertex_attrib_pointer(
	struct webgl_context *context,
	GLuint index,
	GLint size,
	GLenum type,
	GLboolean normalized,
	GLsizei stride,
	int64_t offset)
{
	const struct attribute_type *found;
	struct webgl_vertex_attribute *attribute;
	struct webgl_object *buffer;
	int ready;
	int begun;

	/* The context and the number. */
	ready = attribute_ready(context, index, "vertexAttribPointer");
	if (!ready)
		return;

	/* One to four numbers of a type the version has, four for a packed one. */
	if (size < 1 || size > 4) {
		webgl_error(context, "vertexAttribPointer", GL_INVALID_VALUE, "the size is not 1 to 4");
		return;
	}
	found = attribute_type_find(context->version, type);
	if (found == NULL) {
		webgl_error(context, "vertexAttribPointer", GL_INVALID_ENUM, "type is not a vertex type");
		return;
	}
	if (found->packed && size != 4) {
		webgl_error(context, "vertexAttribPointer", GL_INVALID_OPERATION, "a packed type has four components");
		return;
	}

	/* A stride and an offset that WebGL allows. */
	if (stride < 0 || stride > ATTRIBUTE_MOST_STRIDE) {
		webgl_error(context, "vertexAttribPointer", GL_INVALID_VALUE, "the stride is not 0 to 255");
		return;
	}
	if (offset < 0) {
		webgl_error(context, "vertexAttribPointer", GL_INVALID_VALUE, "the offset is negative");
		return;
	}
	if ((uint32_t)stride % found->bytes != 0U || (uint64_t)offset % found->bytes != 0U) {
		webgl_error(context, "vertexAttribPointer", GL_INVALID_OPERATION, "the stride and the offset must be multiples of the type's size");
		return;
	}

	/* Without a buffer there is no array, and so no place in one. */
	buffer = context->bindings.array_buffer;
	if (buffer == NULL && offset != 0) {
		webgl_error(context, "vertexAttribPointer", GL_INVALID_OPERATION, "no array buffer is bound");
		return;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The format as the page gave it. */
	attribute = &context->arrays->attributes[index];
	attribute->size = size;
	attribute->type = type;
	attribute->normalized = GL_FALSE;
	if (normalized != GL_FALSE)
		attribute->normalized = GL_TRUE;
	attribute->stride = stride;
	attribute->offset = (uint64_t)offset;
	attribute->base = GL_FLOAT;

	/* The bytes of one element, and those from one element to the next: a stride of 0 is packed close. */
	attribute->bytes = found->bytes;
	if (!found->packed)
		attribute->bytes = (uint32_t)size * found->bytes;
	attribute->step = (uint32_t)stride;
	if (stride == 0)
		attribute->step = attribute->bytes;

	/* The attribute holds the buffer bound now and lets the old one go. */
	if (buffer != NULL)
		webgl_object_retain(buffer);
	webgl_object_drop(attribute->buffer);
	attribute->buffer = buffer;

	/* Without a buffer the offset is 0, so OpenGL ES is given no address. */
	glVertexAttribPointer(index, size, type, attribute->normalized, stride, (const void *)(uintptr_t)offset);
}

/*
 * Makes an attribute's array advance once every divisor instances (0: every
 * vertex).
 */
void
webgl_vertex_attrib_divisor(
	struct webgl_context *context,
	GLuint index,
	GLuint divisor)
{
	int ready;
	int begun;

	/* The context and the number. */
	ready = attribute_ready(context, index, "vertexAttribDivisor");
	if (!ready)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* Kept and given to OpenGL ES. */
	context->arrays->attributes[index].divisor = divisor;
	glVertexAttribDivisor(index, divisor);
}

/*
 * Sets an attribute's current value from the floats of vertexAttrib1f to
 * vertexAttrib4fv: the numbers not given are 0, 0 and 1 of y, z and w.
 */
void
webgl_vertex_attrib_floats(
	struct webgl_context *context,
	const char *function,
	GLuint index,
	unsigned components,
	const GLfloat *values,
	size_t count)
{
	GLfloat value[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
	unsigned component;
	int ready;
	int begun;

	/* The context and the number. */
	ready = attribute_ready(context, index, function);
	if (!ready)
		return;

	/* An array of fewer numbers than the call takes is refused. */
	if (values == NULL || count < components) {
		webgl_error(context, function, GL_INVALID_VALUE, "too few values");
		return;
	}

	/* The numbers given, read once. */
	for (component = 0U; component < components && component < 4U; component++)
		value[component] = values[component];
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* Kept and given to OpenGL ES. */
	memcpy(context->current[index], value, sizeof(value));
	context->current_base[index] = GL_FLOAT;
	glVertexAttrib4fv(index, value);
}

/*
 * Answers getVertexAttrib from what the layer keeps.  A refused question
 * gives nothing, as does a lost context without an error.
 */
void
webgl_get_vertex_attrib(
	struct webgl_context *context,
	GLuint index,
	GLenum parameter,
	struct webgl_value *value)
{
	const struct webgl_vertex_attribute *attribute;
	int ready;

	/* A refused question gives nothing. */
	memset(value, 0, sizeof(*value));

	/* The context and the number. */
	ready = attribute_ready(context, index, "getVertexAttrib");
	if (!ready)
		return;

	/* The attribute's array, or its current value. */
	attribute = &context->arrays->attributes[index];
	switch (parameter) {
	case GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING:
		/* No buffer is nothing. */
		if (attribute->buffer != NULL) {
			value->kind = WEBGL_VALUE_OBJECT;
			value->count = 1U;
			value->as.object = attribute->buffer;
		}
		return;
	case GL_VERTEX_ATTRIB_ARRAY_ENABLED:
		attribute_answer_bool(value, attribute->enabled);
		return;
	case GL_VERTEX_ATTRIB_ARRAY_NORMALIZED:
		attribute_answer_bool(value, attribute->normalized);
		return;
	case GL_VERTEX_ATTRIB_ARRAY_SIZE:
		attribute_answer_int(value, attribute->size);
		return;
	case GL_VERTEX_ATTRIB_ARRAY_STRIDE:
		attribute_answer_int(value, attribute->stride);
		return;
	case GL_VERTEX_ATTRIB_ARRAY_TYPE:
		value->kind = WEBGL_VALUE_UINT;
		value->count = 1U;
		value->as.unsigneds[0] = attribute->type;
		return;
	case GL_CURRENT_VERTEX_ATTRIB:
		value->kind = WEBGL_VALUE_FLOATS;
		value->count = 4U;
		memcpy(value->as.floats, context->current[index], sizeof(context->current[index]));
		return;
	case WEBGL_VERTEX_ATTRIB_ARRAY_DIVISOR:
		/* WebGL 1 has divisors only with the extension of instanced arrays. */
		if (context->version != 2U && !context->instanced_arrays)
			break;
		attribute_answer_int(value, (GLint)attribute->divisor);
		return;
	default:
		break;
	}

	/* Any other is an error. */
	webgl_error(context, "getVertexAttrib", GL_INVALID_ENUM, "pname is not a vertex attribute parameter");
}

/*
 * Answers getVertexAttribOffset: where in its buffer an attribute's array
 * starts.  0 when refused or lost.
 */
int64_t
webgl_get_vertex_attrib_offset(
	struct webgl_context *context,
	GLuint index,
	GLenum parameter)
{
	int64_t offset;
	int ready;

	/* The context and the number. */
	ready = attribute_ready(context, index, "getVertexAttribOffset");
	if (!ready)
		return 0;

	/* The one name there is. */
	if (parameter != GL_VERTEX_ATTRIB_ARRAY_POINTER) {
		webgl_error(context, "getVertexAttribOffset", GL_INVALID_ENUM, "pname is not VERTEX_ATTRIB_ARRAY_POINTER");
		return 0;
	}
	offset = (int64_t)context->arrays->attributes[index].offset;

	/* Succeeded: the offset. */
	return offset;
}

/*
 * Gives a new context the arrays and the current values OpenGL ES starts
 * with, the default arrays in use.
 */
void
webgl_arrays_init(
	struct webgl_context *context)
{
	unsigned index;

	webgl_arrays_default(&context->default_arrays);
	context->arrays = &context->default_arrays;

	/* A current value of 0, 0, 0, 1 for each attribute. */
	for (index = 0U; index < WEBGL_UNITS; index++) {
		context->current[index][0] = 0.0f;
		context->current[index][1] = 0.0f;
		context->current[index][2] = 0.0f;
		context->current[index][3] = 1.0f;
		context->current_base[index] = GL_FLOAT;
	}
}

/*
 * Gives a set of arrays the values a new vertex array of OpenGL ES has: four
 * floats packed close, each attribute off and reading no buffer.
 */
void
webgl_arrays_default(
	struct webgl_vertex_array *arrays)
{
	struct webgl_vertex_attribute *attribute;
	unsigned index;

	memset(arrays, 0, sizeof(*arrays));
	for (index = 0U; index < WEBGL_UNITS; index++) {
		attribute = &arrays->attributes[index];
		attribute->size = 4;
		attribute->type = GL_FLOAT;
		attribute->bytes = 4U * (uint32_t)sizeof(GLfloat);
		attribute->step = attribute->bytes;
		attribute->base = GL_FLOAT;
	}
}

/*
 * Lets every buffer a set of arrays holds go.
 */
void
webgl_arrays_release(
	struct webgl_vertex_array *arrays)
{
	unsigned index;

	/* The indices. */
	webgl_object_drop(arrays->element_buffer);
	arrays->element_buffer = NULL;

	/* Each attribute's buffer. */
	for (index = 0U; index < WEBGL_UNITS; index++) {
		webgl_object_drop(arrays->attributes[index].buffer);
		arrays->attributes[index].buffer = NULL;
	}
}

/*
 * Takes a buffer that is being deleted out of the attributes in use, in the
 * layer and in OpenGL ES.  It leaves OpenGL ES's array target unbound, for
 * the caller to bind again.  The context is current, and the caller holds the
 * buffer.
 */
void
webgl_arrays_forget(
	struct webgl_context *context,
	const struct webgl_object *buffer)
{
	struct webgl_vertex_attribute *attribute;
	unsigned index;

	/* Each attribute that reads it. */
	for (index = 0U; index < WEBGL_UNITS; index++) {
		attribute = &context->arrays->attributes[index];
		if (attribute->buffer != buffer)
			continue;

		/* The offset would be an address in the page's memory without a buffer, so OpenGL ES is given none. */
		glBindBuffer(GL_ARRAY_BUFFER, 0U);
		glVertexAttribPointer(index, attribute->size, attribute->type, attribute->normalized, attribute->stride, NULL);
		attribute->offset = 0U;
		webgl_object_drop(attribute->buffer);
		attribute->buffer = NULL;
	}
}

/* Whether a call on an attribute goes on: the context is not lost and the number is one of an attribute. */
static int
attribute_ready(
	struct webgl_context *context,
	GLuint index,
	const char *function)
{
	int lost;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* One of the attributes the page is told of. */
	if (index >= (GLuint)context->limits.vertex_attributes) {
		webgl_error(context, function, GL_INVALID_VALUE, "the index is not below MAX_VERTEX_ATTRIBS");
		return 0;
	}

	/* Succeeded: it goes on. */
	return 1;
}

/* The type of vertex data a version has, or NULL. */
static const struct attribute_type *
attribute_type_find(
	unsigned version,
	GLenum type)
{
	unsigned index;

	/* Each type the version has. */
	for (index = 0U; index < ATTRIBUTE_TYPES; index++) {
		if (attribute_types[index].type != type)
			continue;
		if (version < attribute_types[index].version)
			break;
		return &attribute_types[index];
	}

	/* None. */
	return NULL;
}

/* Turns an attribute's array on or off. */
static void
attribute_set_enabled(
	struct webgl_context *context,
	GLuint index,
	int on,
	const char *function)
{
	int ready;
	int begun;

	/* The context and the number. */
	ready = attribute_ready(context, index, function);
	if (!ready)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* Kept and given to OpenGL ES. */
	context->arrays->attributes[index].enabled = on;
	if (on)
		glEnableVertexAttribArray(index);
	else
		glDisableVertexAttribArray(index);
}

/* A single boolean. */
static void
attribute_answer_bool(
	struct webgl_value *value,
	int on)
{
	value->kind = WEBGL_VALUE_BOOL;
	value->count = 1U;
	value->as.integers[0] = 0;
	if (on)
		value->as.integers[0] = 1;
}

/* A single integer. */
static void
attribute_answer_int(
	struct webgl_value *value,
	GLint number)
{
	value->kind = WEBGL_VALUE_INT;
	value->count = 1U;
	value->as.integers[0] = number;
}
