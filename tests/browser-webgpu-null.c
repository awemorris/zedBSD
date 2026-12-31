/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The backend of the WebGPU device layer that touches no GPU (see
 * browser-webgpu-null.h).
 */

#include "browser-webgpu-null.h"

#include "webgpu/object.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* What is kept for one object: the contents written into it, as far as they go. */
struct null_native {
	unsigned char *data;
	uint64_t size;
};

static int null_make(void *native, struct webgpu_object *object, const char **why);
static void null_release(void *native, struct webgpu_object *object);
static int null_write(void *native, struct webgpu_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
static int null_write_texture(void *native, const struct webgpu_texture_write *write, const void *bytes);
static int null_submit(void *native, struct webgpu_commands *const *commands, uint32_t count);
static uint64_t null_serial(void *native);
static int null_read(void *native, struct webgpu_buffer *buffer, uint64_t offset, uint64_t size, void *bytes);
static int null_store(void *native, struct webgpu_buffer *buffer, uint64_t offset, uint64_t size, const void *bytes);
static int null_failing(struct null_state *null, enum null_operation operation);
static int null_put(struct webgpu_buffer *buffer, uint64_t offset, uint64_t size, const void *bytes);

/* The functions of the backend. */
const struct webgpu_backend null_backend = {
	null_make,
	null_release,
	null_write,
	null_write_texture,
	null_submit,
	null_serial,
	null_read,
	null_store
};

/*
 * Prepares the state of a backend with nothing made and nothing failing.
 */
void
null_init(
	struct null_state *null)
{
	/* Every count and every countdown starts at zero. */
	memset(null, 0, sizeof(*null));
}

/*
 * Notes that the work up to a serial has finished.
 */
void
null_complete(
	struct null_state *null,
	uint64_t serial)
{
	/* The serial only moves on. */
	if (serial > null->completed)
		null->completed = serial;
}

/*
 * Makes the nth call from now of an operation fail with an error.
 */
void
null_fail(
	struct null_state *null,
	enum null_operation operation,
	uint32_t nth,
	int error)
{
	/* The call that reaches zero fails. */
	null->countdown[operation] = nth;
	null->error[operation] = error;
}

/* Makes what is kept for an object. */
static int
null_make(
	void *native,
	struct webgpu_object *object,
	const char **why)
{
	struct null_state *null;
	struct null_native *kept;
	int failed;

	null = native;

	/* Fails when the test asked for it. */
	failed = null_failing(null, NULL_MAKE);
	if (failed != 0) {
		*why = "made to fail";
		return failed;
	}

	/* Keeps a record with no contents yet. */
	kept = calloc(1, sizeof(*kept));
	if (kept == NULL)
		return ENOMEM;

	object->native = kept;
	null->alive++;

	/* Succeeded. */
	return 0;
}

/* Frees what was kept for an object, if anything. */
static void
null_release(
	void *native,
	struct webgpu_object *object)
{
	struct null_state *null;
	struct null_native *kept;

	null = native;
	null->releases++;

	/* Nothing was kept, or it went at an earlier call. */
	kept = object->native;
	if (kept == NULL)
		return;

	free(kept->data);
	free(kept);
	object->native = NULL;
	null->alive--;
}

/* Writes into a buffer. */
static int
null_write(
	void *native,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	const void *bytes,
	uint64_t size)
{
	int error;

	/* Fails when the test asked for it. */
	error = null_failing(native, NULL_WRITE);
	if (error != 0)
		return error;

	error = null_put(buffer, offset, size, bytes);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Takes a write to a texture and keeps nothing. */
static int
null_write_texture(
	void *native,
	const struct webgpu_texture_write *write,
	const void *bytes)
{
	int error;

	(void)write;
	(void)bytes;

	/* Fails when the test asked for it. */
	error = null_failing(native, NULL_WRITE_TEXTURE);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Moves the serial on by one. */
static int
null_submit(
	void *native,
	struct webgpu_commands *const *commands,
	uint32_t count)
{
	struct null_state *null;
	int error;

	(void)commands;
	(void)count;
	null = native;

	/* Fails when the test asked for it. */
	error = null_failing(null, NULL_SUBMIT);
	if (error != 0)
		return error;

	null->serial++;

	/* Succeeded. */
	return 0;
}

/* Reports the serial of the last submit. */
static uint64_t
null_serial(
	void *native)
{
	struct null_state *null;

	null = native;

	/* The work so far finishes with it. */
	return null->serial;
}

/* Copies a buffer out; bytes never written are zero. */
static int
null_read(
	void *native,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	void *bytes)
{
	struct webgpu_object *object;
	struct null_native *kept;
	uint64_t held;
	int error;

	/* Fails when the test asked for it. */
	error = null_failing(native, NULL_READ);
	if (error != 0)
		return error;

	object = (struct webgpu_object *)buffer;
	kept = object->native;
	if (kept == NULL)
		return ENOTSUP;

	/* What was written, then zero for the rest. */
	held = 0;
	if (offset < kept->size)
		held = kept->size - offset;
	if (held > size)
		held = size;
	if (held != 0)
		memcpy(bytes, kept->data + offset, (size_t)held);
	memset((unsigned char *)bytes + held, 0, (size_t)(size - held));

	/* Succeeded. */
	return 0;
}

/* Copies bytes back into a buffer. */
static int
null_store(
	void *native,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	const void *bytes)
{
	int error;

	/* Fails when the test asked for it. */
	error = null_failing(native, NULL_STORE);
	if (error != 0)
		return error;

	error = null_put(buffer, offset, size, bytes);
	if (error != 0)
		return error;

	/* Succeeded. */
	return 0;
}

/* Counts a call of an operation down and reports the error when it is the chosen one. */
static int
null_failing(
	struct null_state *null,
	enum null_operation operation)
{
	/* No failure is waiting. */
	if (null->countdown[operation] == 0)
		return 0;

	null->countdown[operation]--;
	if (null->countdown[operation] != 0)
		return 0;

	/* This is the call to fail. */
	return null->error[operation];
}

/* Puts bytes into the contents of a buffer, growing them with zeros. */
static int
null_put(
	struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	const void *bytes)
{
	struct webgpu_object *object;
	struct null_native *kept;
	unsigned char *data;

	/* A write to nothing that was made is a mistake of the test. */
	object = (struct webgpu_object *)buffer;
	kept = object->native;
	if (kept == NULL)
		return ENOTSUP;

	/* Grows the contents to where the write ends. */
	if (offset + size > kept->size) {
		data = realloc(kept->data, (size_t)(offset + size));
		if (data == NULL)
			return ENOMEM;

		memset(data + kept->size, 0, (size_t)(offset + size - kept->size));
		kept->data = data;
		kept->size = offset + size;
	}

	if (size != 0)
		memcpy(kept->data + offset, bytes, (size_t)size);

	/* Succeeded. */
	return 0;
}
