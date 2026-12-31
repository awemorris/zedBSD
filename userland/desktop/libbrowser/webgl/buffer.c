/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The buffers a page makes, of vertex data and of indices.  A buffer's first
 * binding settles whether it holds indices.  For one that does, the layer
 * keeps its own copy of the bytes, so that a draw can tell which vertices it
 * reaches without asking OpenGL ES: the page's bytes, which another thread of
 * the page may change, are read once into that copy, and OpenGL ES is given
 * the copy.
 */

#include "webgl/internal.h"

#include <stdlib.h>
#include <string.h>

/* The largest buffer a page may ask for. */
#define BUFFER_MOST_BYTES	(1U << 30)

static struct webgl_object **buffer_binding(struct webgl_context *context, GLenum target);
static struct webgl_buffer *buffer_bound(struct webgl_context *context, GLenum target, const char *function);
static int buffer_usage_valid(const struct webgl_context *context, GLenum usage);
static void buffer_fill(struct webgl_context *context, struct webgl_buffer *buffer, GLenum target, const void *data, size_t bytes, GLenum usage);
static void buffer_write(struct webgl_context *context, struct webgl_buffer *buffer, GLenum target, size_t offset, const void *data, size_t bytes);

/*
 * Makes a buffer for the page, with one hold; a lost context's has no GL name.
 * NULL when there is no memory.
 */
struct webgl_object *
webgl_create_buffer(
	struct webgl_context *context)
{
	struct webgl_object *object;
	struct webgl_buffer *buffer;
	GLuint name;
	int lost;
	int begun;

	/* A lost context gives an object OpenGL ES knows nothing of. */
	lost = webgl_context_lost(context);
	if (lost) {
		object = webgl_context_lost_object(context, WEBGL_BUFFER, sizeof(*buffer));
		return object;
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return NULL;

	/* The name of OpenGL ES's buffer. */
	name = 0U;
	glGenBuffers(1, &name);
	if (name == 0U) {
		webgl_error(context, "createBuffer", GL_OUT_OF_MEMORY, "no memory for a buffer");
		return NULL;
	}

	/* The object the page holds; without memory the name goes back. */
	object = webgl_object_make(context, WEBGL_BUFFER, sizeof(*buffer), name);
	if (object == NULL) {
		glDeleteBuffers(1, &name);
		webgl_error(context, "createBuffer", GL_OUT_OF_MEMORY, "no memory for a buffer");
		return NULL;
	}

	/* A buffer starts empty, undecided and of the usage OpenGL ES starts with. */
	buffer = (struct webgl_buffer *)object;
	buffer->usage = GL_STATIC_DRAW;

	/* Succeeded: a buffer. */
	return object;
}

/*
 * Deletes a buffer: it is unbound from the array target and taken out of the
 * arrays in use, and OpenGL ES's buffer goes at once.  The object stays while
 * it is held.
 */
void
webgl_delete_buffer(
	struct webgl_context *context,
	struct webgl_object *buffer)
{
	struct webgl_buffer *deleted;
	GLuint array;
	int lost;
	int usable;
	int elsewhere;
	int begun;

	/* A lost context does nothing, and neither does deleting nothing or again. */
	lost = webgl_context_lost(context);
	if (lost)
		return;
	if (buffer == NULL)
		return;
	if (buffer->deleted)
		return;
	usable = webgl_object_check(context, buffer, WEBGL_BUFFER, "deleteBuffer");
	if (!usable)
		return;
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* A hold of this call's own keeps the object while its bindings let go. */
	webgl_object_retain(buffer);

	/* The array target lets it go. */
	if (context->bindings.array_buffer == buffer) {
		context->bindings.array_buffer = NULL;
		webgl_object_drop(buffer);
	}

	/* The indices of the arrays in use let it go. */
	if (context->arrays->element_buffer == buffer) {
		context->arrays->element_buffer = NULL;
		glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, 0U);
		webgl_object_drop(buffer);
	}

	/* So do the attributes, after which the page's array buffer is bound again. */
	webgl_arrays_forget(context, buffer);
	array = 0U;
	if (context->bindings.array_buffer != NULL)
		array = context->bindings.array_buffer->name;
	glBindBuffer(GL_ARRAY_BUFFER, array);

	/*
	 * OpenGL ES's buffer goes now, a name of 0 not being deleted again when the
	 * object goes; but vertex arrays that are not in use keep it, and OpenGL ES
	 * would take it from them too, so it goes with their last hold, and what it
	 * counts with it.
	 */
	elsewhere = webgl_arrays_hold_elsewhere(context, buffer);
	if (!elsewhere) {
		glDeleteBuffers(1, &buffer->name);
		buffer->name = 0U;
		deleted = (struct webgl_buffer *)buffer;
		webgl_memory_give(context, deleted->taken);
		deleted->taken = 0U;
	}
	buffer->deleted = 1;
	webgl_object_drop(buffer);
}

/*
 * Tells whether an object is a buffer of this context that was bound once and
 * not deleted.
 */
int
webgl_is_buffer(
	struct webgl_context *context,
	struct webgl_object *buffer)
{
	const struct webgl_buffer *bound;
	int lost;

	/* A lost context has no buffers. */
	lost = webgl_context_lost(context);
	if (lost)
		return 0;

	/* A buffer of this context that is still there. */
	if (buffer == NULL)
		return 0;
	if (buffer->context != context)
		return 0;
	if (buffer->kind != WEBGL_BUFFER)
		return 0;
	if (buffer->deleted)
		return 0;

	/* One that was never bound is not a buffer yet. */
	bound = (const struct webgl_buffer *)buffer;
	if (bound->type == WEBGL_BUFFER_UNDECIDED)
		return 0;

	/* Succeeded: it is one. */
	return 1;
}

/*
 * Binds a buffer (or none) to the array target or the element array target,
 * which settles what a new buffer holds.
 */
void
webgl_bind_buffer(
	struct webgl_context *context,
	GLenum target,
	struct webgl_object *buffer)
{
	struct webgl_object **place;
	struct webgl_buffer *bound;
	enum webgl_buffer_type type;
	GLuint name;
	int lost;
	int usable;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The two targets of WebGL 1. */
	place = buffer_binding(context, target);
	if (place == NULL) {
		webgl_error(context, "bindBuffer", GL_INVALID_ENUM, "target is not a buffer target");
		return;
	}

	/* What the target makes of a buffer that is bound to it first. */
	type = WEBGL_BUFFER_OTHER;
	if (target == GL_ELEMENT_ARRAY_BUFFER)
		type = WEBGL_BUFFER_INDICES;

	/* A buffer of this context, of the target's sort or undecided. */
	bound = NULL;
	if (buffer != NULL) {
		usable = webgl_object_check(context, buffer, WEBGL_BUFFER, "bindBuffer");
		if (!usable)
			return;
		bound = (struct webgl_buffer *)buffer;
		if (bound->type != WEBGL_BUFFER_UNDECIDED && bound->type != type) {
			webgl_error(context, "bindBuffer", GL_INVALID_OPERATION, "a buffer of indices cannot hold other data, nor the other way round");
			return;
		}
	}
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;

	/* The new one is held before the old one is let go, so that binding the same one again keeps it. */
	name = 0U;
	if (bound != NULL) {
		bound->type = type;
		webgl_object_retain(buffer);
		name = buffer->name;
	}
	webgl_object_drop(*place);
	*place = buffer;
	glBindBuffer(target, name);
}

/*
 * Gives the buffer bound to a target a size, its bytes 0.
 */
void
webgl_buffer_data_size(
	struct webgl_context *context,
	GLenum target,
	int64_t size,
	GLenum usage)
{
	struct webgl_buffer *buffer;
	int lost;
	int valid;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target, the buffer bound to it and the usage. */
	buffer = buffer_bound(context, target, "bufferData");
	if (buffer == NULL)
		return;
	valid = buffer_usage_valid(context, usage);
	if (!valid) {
		webgl_error(context, "bufferData", GL_INVALID_ENUM, "usage is not a usage");
		return;
	}

	/* A size that there can be. */
	if (size < 0) {
		webgl_error(context, "bufferData", GL_INVALID_VALUE, "the size is negative");
		return;
	}
	if (size > (int64_t)BUFFER_MOST_BYTES) {
		webgl_error(context, "bufferData", GL_OUT_OF_MEMORY, "the buffer is too large");
		return;
	}

	/* The bytes are given to OpenGL ES. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	buffer_fill(context, buffer, target, NULL, (size_t)size, usage);
}

/*
 * Gives the buffer bound to a target the page's bytes.
 */
void
webgl_buffer_data(
	struct webgl_context *context,
	GLenum target,
	const void *data,
	size_t bytes,
	GLenum usage)
{
	struct webgl_buffer *buffer;
	int lost;
	int valid;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target, the buffer bound to it and the usage. */
	buffer = buffer_bound(context, target, "bufferData");
	if (buffer == NULL)
		return;
	valid = buffer_usage_valid(context, usage);
	if (!valid) {
		webgl_error(context, "bufferData", GL_INVALID_ENUM, "usage is not a usage");
		return;
	}

	/* The page's null, or more bytes than there can be. */
	if (data == NULL) {
		webgl_error(context, "bufferData", GL_INVALID_VALUE, "no data");
		return;
	}
	if (bytes > BUFFER_MOST_BYTES) {
		webgl_error(context, "bufferData", GL_OUT_OF_MEMORY, "the buffer is too large");
		return;
	}

	/* The bytes are given to OpenGL ES. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	buffer_fill(context, buffer, target, data, bytes, usage);
}

/*
 * Replaces a range of the bytes of the buffer bound to a target.
 */
void
webgl_buffer_sub_data(
	struct webgl_context *context,
	GLenum target,
	int64_t offset,
	const void *data,
	size_t bytes)
{
	struct webgl_buffer *buffer;
	uint64_t room;
	int lost;
	int begun;

	/* A lost context does nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target and the buffer bound to it. */
	buffer = buffer_bound(context, target, "bufferSubData");
	if (buffer == NULL)
		return;

	/* A place that starts at or after 0, and bytes of the page's. */
	if (offset < 0) {
		webgl_error(context, "bufferSubData", GL_INVALID_VALUE, "the offset is negative");
		return;
	}
	if (data == NULL) {
		webgl_error(context, "bufferSubData", GL_INVALID_VALUE, "no data");
		return;
	}

	/* The range lies inside the buffer; the room left is taken away, so that no sum can wrap. */
	if ((uint64_t)offset > buffer->size) {
		webgl_error(context, "bufferSubData", GL_INVALID_VALUE, "the range is past the end of the buffer");
		return;
	}
	room = buffer->size - (uint64_t)offset;
	if ((uint64_t)bytes > room) {
		webgl_error(context, "bufferSubData", GL_INVALID_VALUE, "the range is past the end of the buffer");
		return;
	}

	/* Nothing to write. */
	if (bytes == 0U)
		return;

	/* The bytes are given to OpenGL ES. */
	begun = webgl_context_begin(context);
	if (begun != 0)
		return;
	buffer_write(context, buffer, target, (size_t)offset, data, bytes);
}

/*
 * Answers getBufferParameter: BUFFER_SIZE or BUFFER_USAGE of the buffer bound
 * to a target.  A refused question gives nothing.
 */
void
webgl_get_buffer_parameter(
	struct webgl_context *context,
	GLenum target,
	GLenum parameter,
	struct webgl_value *value)
{
	struct webgl_object **place;
	const struct webgl_buffer *buffer;
	int lost;

	/* A refused question gives nothing. */
	memset(value, 0, sizeof(*value));

	/* A lost context gives nothing. */
	lost = webgl_context_lost(context);
	if (lost)
		return;

	/* The target, the question and then the buffer bound. */
	place = buffer_binding(context, target);
	if (place == NULL) {
		webgl_error(context, "getBufferParameter", GL_INVALID_ENUM, "target is not a buffer target");
		return;
	}
	if (parameter != GL_BUFFER_SIZE && parameter != GL_BUFFER_USAGE) {
		webgl_error(context, "getBufferParameter", GL_INVALID_ENUM, "pname is not a buffer parameter");
		return;
	}
	buffer = (const struct webgl_buffer *)*place;
	if (buffer == NULL) {
		webgl_error(context, "getBufferParameter", GL_INVALID_OPERATION, "no buffer is bound");
		return;
	}

	/* The size, which is at most 1 GiB, or the usage. */
	value->count = 1U;
	if (parameter == GL_BUFFER_SIZE) {
		value->kind = WEBGL_VALUE_INT;
		value->as.integers[0] = (int32_t)buffer->size;
	} else {
		value->kind = WEBGL_VALUE_UINT;
		value->as.unsigneds[0] = buffer->usage;
	}
}

/*
 * Frees what a buffer has of its own when its last hold goes.
 */
void
webgl_buffer_end(
	struct webgl_object *object)
{
	struct webgl_buffer *buffer;

	/* The copy of the indices. */
	buffer = (struct webgl_buffer *)object;
	free(buffer->copy);
	buffer->copy = NULL;
}

/* The binding place of a target, or NULL when there is no such target. */
static struct webgl_object **
buffer_binding(
	struct webgl_context *context,
	GLenum target)
{
	/* The two targets; the indices belong to the arrays in use. */
	switch (target) {
	case GL_ARRAY_BUFFER:
		return &context->bindings.array_buffer;
	case GL_ELEMENT_ARRAY_BUFFER:
		return &context->arrays->element_buffer;
	default:
		break;
	}

	/* Not a target. */
	return NULL;
}

/* The buffer bound to a target for a call that writes it; reports why there is none. */
static struct webgl_buffer *
buffer_bound(
	struct webgl_context *context,
	GLenum target,
	const char *function)
{
	struct webgl_object **place;

	/* The target. */
	place = buffer_binding(context, target);
	if (place == NULL) {
		webgl_error(context, function, GL_INVALID_ENUM, "target is not a buffer target");
		return NULL;
	}

	/* The buffer. */
	if (*place == NULL) {
		webgl_error(context, function, GL_INVALID_OPERATION, "no buffer is bound");
		return NULL;
	}

	/* Succeeded: the buffer. */
	return (struct webgl_buffer *)*place;
}

/* Whether a usage is one the context's version has. */
static int
buffer_usage_valid(
	const struct webgl_context *context,
	GLenum usage)
{
	/* The usages of WebGL 1, and those of reading and copying that WebGL 2 adds. */
	switch (usage) {
	case GL_STREAM_DRAW:
	case GL_STATIC_DRAW:
	case GL_DYNAMIC_DRAW:
		return 1;
	case GL_STREAM_READ:
	case GL_STREAM_COPY:
	case GL_STATIC_READ:
	case GL_STATIC_COPY:
	case GL_DYNAMIC_READ:
	case GL_DYNAMIC_COPY:
		if (context->version == 2U)
			return 1;
		break;
	default:
		break;
	}

	/* Not a usage. */
	return 0;
}

/*
 * Gives a buffer new contents: the page's bytes, or zeros when data is NULL.
 * The buffer keeps its old contents when there is no memory.
 */
static void
buffer_fill(
	struct webgl_context *context,
	struct webgl_buffer *buffer,
	GLenum target,
	const void *data,
	size_t bytes,
	GLenum usage)
{
	unsigned char *copy;
	const void *source;
	uint64_t wanted;
	uint64_t grown;
	int error;
	int failed;

	/* A buffer of indices keeps a copy of its own, read from the page once, which OpenGL ES is given. */
	copy = NULL;
	source = data;
	if (buffer->type == WEBGL_BUFFER_INDICES && bytes != 0U) {
		if (data != NULL)
			copy = malloc(bytes);
		else
			copy = calloc(bytes, 1U);
		if (copy == NULL) {
			webgl_memory_refused(context, "bufferData", "no memory for the indices");
			return;
		}
		if (data != NULL)
			memcpy(copy, data, bytes);
		source = copy;
	}

	/* The store and the copy of it, counted before the old ones are let go. */
	wanted = (uint64_t)bytes * 2U;
	grown = 0U;
	if (wanted > buffer->taken)
		grown = wanted - buffer->taken;
	error = webgl_memory_take(context, grown);
	if (error != 0) {
		free(copy);
		webgl_memory_refused(context, "bufferData", "no memory for the buffer");
		return;
	}

	/* OpenGL ES's own errors are kept apart from this call's; a store it cannot make leaves the old one. */
	webgl_error_gather(context);
	glBufferData(target, (GLsizeiptr)bytes, source, usage);
	failed = webgl_gl_failed();
	if (failed) {
		free(copy);
		webgl_memory_give(context, grown);
		webgl_memory_refused(context, "bufferData", "no memory for the buffer");
		return;
	}

	/* What a smaller store does not use is given back. */
	buffer->taken += grown;
	webgl_memory_give(context, buffer->taken - wanted);
	buffer->taken = wanted;

	/* The new contents are the buffer's, and no range read before holds. */
	free(buffer->copy);
	buffer->copy = copy;
	buffer->range_count = 0U;
	buffer->range_next = 0U;
	buffer->size = bytes;
	buffer->usage = usage;

	/* The bytes given to OpenGL ES stay in the recording until a submit. */
	webgl_context_spend(context, bytes, 0U);
}

/* Writes a range of a buffer that holds it; bytes is not 0. */
static void
buffer_write(
	struct webgl_context *context,
	struct webgl_buffer *buffer,
	GLenum target,
	size_t offset,
	const void *data,
	size_t bytes)
{
	unsigned char *once;
	const void *source;
	int failed;

	/* For indices the page's bytes are read once, and both OpenGL ES and the copy are given what was read. */
	once = NULL;
	source = data;
	if (buffer->type == WEBGL_BUFFER_INDICES) {
		once = malloc(bytes);
		if (once == NULL) {
			webgl_error(context, "bufferSubData", GL_OUT_OF_MEMORY, "no memory for the indices");
			return;
		}
		memcpy(once, data, bytes);
		source = once;
	}

	/* OpenGL ES's own errors are kept apart from this call's. */
	webgl_error_gather(context);
	glBufferSubData(target, (GLintptr)offset, (GLsizeiptr)bytes, source);
	failed = webgl_gl_failed();
	if (failed) {
		free(once);
		webgl_error(context, "bufferSubData", GL_OUT_OF_MEMORY, "no memory for the buffer");
		return;
	}

	/* The copy follows what OpenGL ES took, and no range read before holds. */
	if (once != NULL)
		memcpy(buffer->copy + offset, once, bytes);
	buffer->range_count = 0U;
	buffer->range_next = 0U;
	free(once);

	/* The bytes given to OpenGL ES stay in the recording until a submit. */
	webgl_context_spend(context, bytes, 0U);
}
