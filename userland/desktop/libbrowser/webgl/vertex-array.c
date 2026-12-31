/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vertex array objects of OES_vertex_array_object.  Each keeps the arrays,
 * divisors and element buffer of the attributes while the page has it bound,
 * one vertex array object of OpenGL ES each; the context's default arrays are
 * OpenGL ES's vertex array 0.  The current values of the attributes belong to
 * the context, not to a vertex array.
 */

#include "webgl/internal.h"

#include <stdlib.h>

static int vertex_array_holds(const struct webgl_vertex_array *arrays, const struct webgl_object *buffer);

/*
 * Makes a vertex array object.  A lost context gives one OpenGL ES knows
 * nothing of; NULL without memory.
 */
struct webgl_object *
webgl_create_vertex_array(
	struct webgl_context *context)
{
	struct webgl_vertex_array_object *made;
	struct webgl_object *object;
	GLuint name;
	int lost;
	int begun;

	/* A lost context gives an object that no call takes. */
	lost = webgl_context_lost(context);
	if (lost) {
		object = webgl_context_lost_object(context, WEBGL_VERTEX_ARRAY, sizeof(*made));
		return object;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* The name of OpenGL ES's vertex array. */
	name = 0U;
	glGenVertexArrays(1, &name);
	if (name == 0U) {
		webgl_error(context, "createVertexArrayOES", GL_OUT_OF_MEMORY, "no memory for a vertex array");
		return NULL;
	}

	/* The object the page holds; without memory the name goes back. */
	object = webgl_object_make(context, WEBGL_VERTEX_ARRAY, sizeof(*made), name);
	if (object == NULL) {
		glDeleteVertexArrays(1, &name);
		webgl_error(context, "createVertexArrayOES", GL_OUT_OF_MEMORY, "no memory for a vertex array");
		return NULL;
	}

	/* Its arrays start as OpenGL ES's do. */
	made = (struct webgl_vertex_array_object *)object;
	webgl_arrays_default(&made->arrays);

	/* Succeeded: the vertex array. */
	return object;
}

/*
 * Makes the object a createVertexArrayOES of before a restore gives: one that
 * no call takes, with the refusal the call records.
 */
struct webgl_object *
webgl_expired_vertex_array(
	struct webgl_context *context)
{
	struct webgl_object *object;

	webgl_extension_expired(context, "createVertexArrayOES");
	object = webgl_context_lost_object(context, WEBGL_VERTEX_ARRAY, sizeof(struct webgl_vertex_array_object));

	/* Succeeded: the object, or NULL without memory. */
	return object;
}

/*
 * Deletes a vertex array; the one bound gives way to the default arrays first,
 * and its holds of buffers go.
 */
void
webgl_delete_vertex_array(
	struct webgl_context *context,
	struct webgl_object *array)
{
	struct webgl_vertex_array_object *deleted;
	int lost;
	int usable;
	int begun;

	/* A lost context, null and one deleted already are nothing to do; but another context's is refused, deleted or not. */
	lost = webgl_context_lost(context);
	if (lost)
		return;
	if (array == NULL)
		return;
	if (array->deleted && (array->context == context || array->context == NULL))
		return;
	usable = webgl_object_check(context, array, WEBGL_VERTEX_ARRAY, "deleteVertexArrayOES");
	if (!usable)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A hold of this call's own keeps the object while its binding lets go. */
	webgl_object_retain(array);
	if (context->bindings.vertex_array == array)
		webgl_bind_vertex_array(context, NULL);

	/* Its buffers are let go, then OpenGL ES's vertex array; a name of 0 is not deleted again when the object goes. */
	deleted = (struct webgl_vertex_array_object *)array;
	webgl_arrays_release(&deleted->arrays);
	glDeleteVertexArrays(1, &array->name);
	array->name = 0U;
	array->deleted = 1;
	webgl_object_drop(array);
}

/*
 * Tells whether an object is a vertex array of this context that was bound
 * once and not deleted.
 */
int
webgl_is_vertex_array(
	struct webgl_context *context,
	struct webgl_object *array)
{
	const struct webgl_vertex_array_object *bound;
	int lost;

	/* A lost context has none. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* A vertex array of this context that is still there. */
	if (array == NULL)
		return 0;
	if (array->context != context)
		return 0;
	if (array->kind != WEBGL_VERTEX_ARRAY)
		return 0;
	if (array->deleted)
		return 0;

	/* One that was never bound is not a vertex array yet. */
	bound = (const struct webgl_vertex_array_object *)array;

	/* Succeeded: whether it is one. */
	return bound->bound;
}

/*
 * Binds a vertex array, or with none the default arrays, for the calls on
 * attributes, element buffers and draws.
 */
void
webgl_bind_vertex_array(
	struct webgl_context *context,
	struct webgl_object *array)
{
	struct webgl_vertex_array_object *bound;
	GLuint name;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* One of this context that is still there, or none. */
	if (array != NULL) {
		usable = webgl_object_check(context, array, WEBGL_VERTEX_ARRAY, "bindVertexArrayOES");
		if (!usable)
			return;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The binding holds the new one and lets the old one go. */
	name = 0U;
	context->arrays = &context->default_arrays;
	if (array != NULL) {
		webgl_object_retain(array);
		bound = (struct webgl_vertex_array_object *)array;
		bound->bound = 1;
		context->arrays = &bound->arrays;
		name = array->name;
	}
	webgl_object_drop(context->bindings.vertex_array);
	context->bindings.vertex_array = array;
	glBindVertexArray(name);
}

/*
 * The name of the OpenGL ES vertex array of the page's arrays in use, which
 * the layer binds again after its own drawing.
 */
GLuint
webgl_vertex_array_name(
	const struct webgl_context *context)
{
	/* The default arrays are vertex array 0. */
	if (context->bindings.vertex_array == NULL)
		return 0U;

	/* Succeeded: the bound one's. */
	return context->bindings.vertex_array->name;
}

/*
 * Tells whether a buffer is held by arrays that are not in use: deleting it
 * leaves it with them, and its OpenGL ES buffer goes only with the last hold.
 */
int
webgl_arrays_hold_elsewhere(
	const struct webgl_context *context,
	const struct webgl_object *buffer)
{
	const struct webgl_vertex_array_object *array;
	const struct webgl_object *object;
	int holds;

	/* The default arrays while a vertex array is bound. */
	if (context->arrays != &context->default_arrays) {
		holds = vertex_array_holds(&context->default_arrays, buffer);
		if (holds)
			return 1;
	}

	/* Every vertex array but the one in use. */
	for (object = context->objects; object != NULL; object = object->next) {
		if (object->kind != WEBGL_VERTEX_ARRAY)
			continue;
		array = (const struct webgl_vertex_array_object *)object;
		if (&array->arrays == context->arrays)
			continue;
		holds = vertex_array_holds(&array->arrays, buffer);
		if (holds)
			return 1;
	}

	/* Succeeded: no other arrays hold it. */
	return 0;
}

/* Lets go of what a vertex array that goes holds. */
void
webgl_vertex_array_end(
	struct webgl_object *object)
{
	struct webgl_vertex_array_object *array;

	array = (struct webgl_vertex_array_object *)object;
	webgl_arrays_release(&array->arrays);
}

/* Whether a set of arrays holds a buffer. */
static int
vertex_array_holds(
	const struct webgl_vertex_array *arrays,
	const struct webgl_object *buffer)
{
	unsigned index;

	/* The indices. */
	if (arrays->element_buffer == buffer)
		return 1;

	/* Each attribute. */
	for (index = 0U; index < WEBGL_UNITS; index++) {
		if (arrays->attributes[index].buffer == buffer)
			return 1;
	}

	/* Succeeded: it does not. */
	return 0;
}
