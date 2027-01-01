/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU memory WebGL holds.  A context counts what its objects and its
 * drawing buffer take before it is allocated, against the bound that all the
 * GPU sessions of the process share (gpu/session.h), and gives it back when
 * the object, the buffer or the context goes.  A call refused here has
 * changed nothing yet, so that the bindings may collect the heap and run it
 * once more.
 *
 * BROWSER_WEBGL_MEMORY (a number of MiB), a knob for the tests, puts a ceiling
 * of WebGL's own under that bound; without it there is none.
 */

#include "webgl/internal.h"

#include "base/thread.h"
#include "gpu/session.h"

#include <errno.h>
#include <stdlib.h>

/* Guards the count of WebGL's bytes; the lock of the GPU sessions is taken under it. */
static struct wb_static_mutex memory_lock = WB_STATIC_MUTEX_INIT;

/* The bytes every context of the process holds together. */
static uint64_t memory_total;

/* The tests' ceiling, read once; 0 is none. */
static struct wb_once memory_ceiling_once = WB_ONCE_INIT;
static uint64_t memory_ceiling;

static void memory_ceiling_read(void *argument);

/*
 * Counts bytes a context is about to have allocated.  0, or ENOMEM when they
 * do not fit, which leaves the mark webgl_context_short reads and counts
 * nothing.
 */
int
webgl_memory_take(
	struct webgl_context *context,
	uint64_t bytes)
{
	int error;

	/* The ceiling of the environment, read once in the process. */
	wb_once_run(&memory_ceiling_once, memory_ceiling_read, NULL);

	error = wb_static_mutex_lock(&memory_lock);
	if (error != 0) {
		context->memory_short = 1;
		return ENOMEM;
	}

	/* The tests' ceiling first, then the bound every GPU session shares. */
	if (memory_ceiling != 0U &&
	    (bytes > memory_ceiling || memory_total > memory_ceiling - bytes))
		error = ENOMEM;
	if (error == 0)
		error = gpu_memory_charge(bytes);
	if (error == 0)
		memory_total += bytes;

	wb_static_mutex_unlock(&memory_lock);

	if (error != 0) {
		context->memory_short = 1;
		return ENOMEM;
	}

	/* Succeeded: the context holds them. */
	context->held += bytes;
	return 0;
}

/*
 * Gives back bytes a context took.
 */
void
webgl_memory_give(
	struct webgl_context *context,
	uint64_t bytes)
{
	int error;

	/* Nothing to give. */
	if (bytes == 0U)
		return;

	error = wb_static_mutex_lock(&memory_lock);
	if (error != 0)
		return;

	memory_total -= bytes;
	gpu_memory_credit(bytes);

	wb_static_mutex_unlock(&memory_lock);

	/* Succeeded: the context holds that much less. */
	context->held -= bytes;
}

/*
 * The bytes every context of the process holds together.
 */
uint64_t
webgl_memory_held(void)
{
	uint64_t held;
	int error;

	error = wb_static_mutex_lock(&memory_lock);
	if (error != 0)
		return 0U;

	held = memory_total;

	wb_static_mutex_unlock(&memory_lock);

	/* Succeeded: the count. */
	return held;
}

/*
 * Gives what an image counts for the bytes of its texels: the device gives
 * memory in pieces, and OpenGL ES keeps a record of each image, so that many
 * small ones take far more than their texels.
 */
uint64_t
webgl_memory_image(
	uint64_t bytes)
{
	/* Without texels there is no image. */
	if (bytes == 0U)
		return 0U;

	/* A small one takes the least an image does. */
	if (bytes < WEBGL_IMAGE_LEAST)
		return WEBGL_IMAGE_LEAST;

	/* Succeeded: the texels are most of it. */
	return bytes;
}

/*
 * Notes that a call was refused for memory before it changed anything, and
 * records OUT_OF_MEMORY unless the caller runs the call again (defer).
 */
void
webgl_memory_refused(
	struct webgl_context *context,
	const char *function,
	const char *message)
{
	/* The mark of webgl_context_short. */
	context->memory_short = 1;

	/* The error of the last try. */
	if (context->defer_short)
		return;
	webgl_error(context, function, GL_OUT_OF_MEMORY, message);
}

/*
 * Tells whether a call was refused for memory before it changed anything since
 * this was last asked, and forgets it.
 */
int
webgl_context_short(
	struct webgl_context *context)
{
	int refused;

	/* The mark is read once. */
	refused = context->memory_short;
	context->memory_short = 0;

	/* Succeeded: what it said. */
	return refused;
}

/*
 * With defer nonzero, a call refused for memory records no error: its caller
 * runs it again and then records it.
 */
void
webgl_context_defer_short(
	struct webgl_context *context,
	int defer)
{
	context->defer_short = defer;
}

/*
 * The bytes of a context's drawing buffer and of the images it is shown by.
 */
size_t
webgl_context_bytes(
	const struct webgl_context *context)
{
	/* A context without a buffer has none. */
	return (size_t)context->drawbuffer.taken;
}

/* Reads the tests' ceiling of the environment. */
static void
memory_ceiling_read(
	void *argument)
{
	const char *value;
	unsigned long mebibytes;

	(void)argument;

	/* A number of MiB; anything else gives none. */
	value = getenv("BROWSER_WEBGL_MEMORY");
	if (value == NULL)
		return;
	mebibytes = strtoul(value, NULL, 10);
	memory_ceiling = (uint64_t)mebibytes << 20;
}
