/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The objects a page makes: who holds each, what a call may do with it, and
 * how the GL name of one that went is deleted.  An object may go while another
 * context is current (the page's garbage collector), so nothing here calls EGL:
 * the name waits until the context is next used.  A context that ends cuts
 * its objects loose, which then live as long as their holds.
 */

#include "webgl/internal.h"

#include <stdlib.h>
#include <string.h>

/* The room the list of dead names starts with. */
#define OBJECT_DEAD_FIRST	16U

/* What a kind of object does when its last hold goes, before the structure is freed. */
typedef void object_end(struct webgl_object *object);

/*
 * What each kind does when it goes, indexed by kind (none, buffer, shader,
 * program, texture, framebuffer, renderbuffer, vertex array): a kind that holds other
 * objects or memory of its own lets them go here, and a name OpenGL ES let
 * go already is set to 0, so that it is not deleted again.
 */
static object_end *const object_ends[WEBGL_VERTEX_ARRAY + 1] = {
	NULL,
	webgl_buffer_end,
	webgl_shader_end,
	webgl_program_end,
	NULL,
	webgl_framebuffer_end,
	NULL,
	webgl_vertex_array_end
};

static void object_unlink(struct webgl_object *object);
static void object_queue(struct webgl_context *context, enum webgl_kind kind, GLuint name, uint64_t bytes);
static uint64_t object_taken_clear(struct webgl_object *object);
static void object_delete_name(enum webgl_kind kind, GLuint name);
static void object_drop_bindings(struct webgl_context *context);

/*
 * Takes one more hold of an object.
 */
void
webgl_object_retain(
	struct webgl_object *object)
{
	object->holds++;
}

/*
 * Lets one hold go.  The last one lets the object go: its GL name waits for
 * the context to be used again.
 */
void
webgl_object_drop(
	struct webgl_object *object)
{
	object_end *end;
	struct webgl_context *context;
	uint64_t bytes;

	/* No object. */
	if (object == NULL)
		return;

	object->holds--;
	if (object->holds != 0U)
		return;

	/* What was counted for it goes with its GL name. */
	bytes = object_taken_clear(object);

	/* What the kind holds goes with it. */
	end = object_ends[object->kind];
	if (end != NULL)
		end(object);

	/* A context that is still there forgets it and keeps its name to delete. */
	context = object->context;
	if (context != NULL) {
		object_unlink(object);
		if (object->name != 0U)
			object_queue(context, object->kind, object->name, bytes);
		else
			webgl_memory_give(context, bytes);
	}
	free(object);
}

/*
 * About how many bytes an object keeps outside the page's heap: OpenGL ES's
 * memory while the object's context has it, and the layer's copy of a buffer
 * of indices.  0 for the other kinds and for one that keeps none any more.
 */
uint64_t
webgl_object_bytes(
	const struct webgl_object *object)
{
	const struct webgl_buffer *buffer;
	const struct webgl_texture *texture;
	const struct webgl_renderbuffer *renderbuffer;
	uint64_t bytes;

	/* The memory of the kind. */
	bytes = 0U;
	switch (object->kind) {
	case WEBGL_BUFFER:
		buffer = (const struct webgl_buffer *)object;

		/* OpenGL ES's buffer is there while the name is, deleted or not. */
		if (object->context != NULL && object->name != 0U)
			bytes = buffer->size;
		if (buffer->copy != NULL)
			bytes += buffer->size;
		break;
	case WEBGL_TEXTURE:
		texture = (const struct webgl_texture *)object;
		if (object->context != NULL)
			bytes = texture->bytes;
		break;
	case WEBGL_RENDERBUFFER:
		renderbuffer = (const struct webgl_renderbuffer *)object;
		if (object->context != NULL)
			bytes = renderbuffer->bytes;
		break;
	default:
		break;
	}

	/* Succeeded: the count. */
	return bytes;
}

/*
 * Gives back the GL name of an object that the page deleted and a framebuffer
 * kept.  It waits for the context to be used again, so that no call of OpenGL
 * ES is made here.
 */
void
webgl_object_name_queue(
	struct webgl_object *object)
{
	uint64_t bytes;

	/* A context that is still there deletes it later; one that went already did. */
	bytes = object_taken_clear(object);
	if (object->context != NULL && object->name != 0U)
		object_queue(object->context, object->kind, object->name, bytes);
	object->name = 0U;
}

/*
 * Makes an object with one hold, listed in its context.
 */
struct webgl_object *
webgl_object_make(
	struct webgl_context *context,
	enum webgl_kind kind,
	size_t bytes,
	GLuint name)
{
	struct webgl_object *object;

	/* The structure that starts with the object. */
	object = calloc(1U, bytes);
	if (object == NULL)
		return NULL;
	object->kind = kind;
	object->name = name;
	object->holds = 1U;
	object->context = context;

	/* First in its context's list. */
	object->next = context->objects;
	if (context->objects != NULL)
		context->objects->previous = object;
	context->objects = object;

	/* Succeeded: an object. */
	return object;
}

/*
 * Tells whether a call may use an object as one of a kind.
 */
int
webgl_object_check(
	struct webgl_context *context,
	const struct webgl_object *object,
	enum webgl_kind kind,
	const char *function)
{
	/* No object. */
	if (object == NULL) {
		webgl_error(context, function, GL_INVALID_OPERATION, "no object");
		return 0;
	}

	/* One of another context, or of one that went. */
	if (object->context != context) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the object is not of this context");
		return 0;
	}

	/* One of another kind. */
	if (object->kind != kind) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the object is of another kind");
		return 0;
	}

	/* One the page deleted. */
	if (object->deleted) {
		webgl_error(context, function, GL_INVALID_OPERATION, "the object was deleted");
		return 0;
	}

	/* Succeeded: it may be used. */
	return 1;
}

/*
 * Deletes the GL names of the objects that went.  The context is current.
 */
void
webgl_object_collect(
	struct webgl_context *context)
{
	size_t index;

	/* Each name that waits, with what was counted for it. */
	for (index = 0U; index < context->dead_count; index++) {
		object_delete_name(context->dead[index].kind, context->dead[index].name);
		webgl_memory_give(context, context->dead[index].bytes);
	}
	context->dead_count = 0U;
}

/*
 * Gives back the bytes counted for every object of a context, those of the
 * names still waiting and those of names that could not be kept: their memory
 * goes with the OpenGL ES context.
 */
void
webgl_object_memory_give(
	struct webgl_context *context)
{
	struct webgl_object *object;
	uint64_t bytes;
	size_t index;

	/* The objects that are left. */
	for (object = context->objects; object != NULL; object = object->next) {
		bytes = object_taken_clear(object);
		webgl_memory_give(context, bytes);
	}

	/* The names that waited to be deleted. */
	for (index = 0U; index < context->dead_count; index++) {
		webgl_memory_give(context, context->dead[index].bytes);
		context->dead[index].bytes = 0U;
	}

	/* Those that could not be kept. */
	webgl_memory_give(context, context->orphaned);
	context->orphaned = 0U;
}

/*
 * Lets the bindings go and cuts every object loose from a context that ends;
 * the GL names go with the OpenGL ES context.
 */
void
webgl_object_forget(
	struct webgl_context *context)
{
	struct webgl_object *object;

	object_drop_bindings(context);

	/* What was counted for the objects goes with the context. */
	webgl_object_memory_give(context);

	/* Every object that is left lives on without a context, deleted: a delete of it does nothing. */
	while (context->objects != NULL) {
		object = context->objects;
		object_unlink(object);
		object->context = NULL;
		object->deleted = 1;
	}

	free(context->dead);
	context->dead = NULL;
	context->dead_count = 0U;
	context->dead_capacity = 0U;
}

/* Takes an object out of its context's list. */
static void
object_unlink(
	struct webgl_object *object)
{
	struct webgl_context *context;

	context = object->context;
	if (object->previous != NULL)
		object->previous->next = object->next;
	else
		context->objects = object->next;
	if (object->next != NULL)
		object->next->previous = object->previous;
	object->next = NULL;
	object->previous = NULL;
}

/* Keeps a name to delete; without memory it stays until the context ends, and so does its count. */
static void
object_queue(
	struct webgl_context *context,
	enum webgl_kind kind,
	GLuint name,
	uint64_t bytes)
{
	struct webgl_dead *grown;
	size_t capacity;

	/* A list that is full grows to twice its room. */
	if (context->dead_count == context->dead_capacity) {
		capacity = context->dead_capacity * 2U;
		if (capacity == 0U)
			capacity = OBJECT_DEAD_FIRST;
		grown = realloc(context->dead, capacity * sizeof(*grown));
		if (grown == NULL) {
			context->orphaned += bytes;
			return;
		}
		context->dead = grown;
		context->dead_capacity = capacity;
	}

	context->dead[context->dead_count].kind = kind;
	context->dead[context->dead_count].name = name;
	context->dead[context->dead_count].bytes = bytes;
	context->dead_count++;
}

/* Takes the bytes counted for an object's memory off it and gives them; 0 for a kind that has none. */
static uint64_t
object_taken_clear(
	struct webgl_object *object)
{
	uint64_t *taken;
	uint64_t bytes;

	/* The kinds that have memory of OpenGL ES's. */
	taken = NULL;
	switch (object->kind) {
	case WEBGL_BUFFER:
		taken = &((struct webgl_buffer *)object)->taken;
		break;
	case WEBGL_TEXTURE:
		taken = &((struct webgl_texture *)object)->taken;
		break;
	case WEBGL_RENDERBUFFER:
		taken = &((struct webgl_renderbuffer *)object)->taken;
		break;
	default:
		break;
	}
	if (taken == NULL)
		return 0U;

	/* Succeeded: the count moves to the caller. */
	bytes = *taken;
	*taken = 0U;
	return bytes;
}

/* Deletes one GL name of the kind. */
static void
object_delete_name(
	enum webgl_kind kind,
	GLuint name)
{
	/* The delete call of the kind. */
	switch (kind) {
	case WEBGL_BUFFER:
		glDeleteBuffers(1, &name);
		break;
	case WEBGL_SHADER:
		glDeleteShader(name);
		break;
	case WEBGL_PROGRAM:
		glDeleteProgram(name);
		break;
	case WEBGL_TEXTURE:
		glDeleteTextures(1, &name);
		break;
	case WEBGL_FRAMEBUFFER:
		glDeleteFramebuffers(1, &name);
		break;
	case WEBGL_RENDERBUFFER:
		glDeleteRenderbuffers(1, &name);
		break;
	case WEBGL_VERTEX_ARRAY:
		glDeleteVertexArrays(1, &name);
		break;
	}
}

/* Lets the hold of each binding go, so that what only the bindings held goes too. */
static void
object_drop_bindings(
	struct webgl_context *context)
{
	struct webgl_bindings *bindings;
	unsigned unit;

	bindings = &context->bindings;
	webgl_object_drop(bindings->array_buffer);
	webgl_object_drop(bindings->program);
	webgl_object_drop(bindings->framebuffer);
	webgl_object_drop(bindings->renderbuffer);

	/* The textures of each unit. */
	for (unit = 0U; unit < WEBGL_UNITS; unit++) {
		webgl_object_drop(bindings->texture_2d[unit]);
		webgl_object_drop(bindings->texture_cube[unit]);
	}

	/* The page's vertex array gives way to the default arrays. */
	context->arrays = &context->default_arrays;
	webgl_object_drop(bindings->vertex_array);

	memset(bindings, 0, sizeof(*bindings));

	/* The buffers the arrays of the page hold. */
	webgl_arrays_release(&context->default_arrays);
}
