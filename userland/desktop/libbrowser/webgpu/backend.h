/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the device layer asks of the thing that does the work on a GPU: a table
 * of functions, so that the rules of WebGPU are checked once, above it.
 *
 * The device layer only calls the backend with what has passed its checks, on
 * the thread that runs the device timeline.  The functions that can fail
 * return 0, ENOMEM (an out-of-memory error), ENOTSUP (an internal error, with
 * *why a constant string) or EIO (the session is lost).
 */

#ifndef KEILAND_BROWSER_WEBGPU_BACKEND_H
#define KEILAND_BROWSER_WEBGPU_BACKEND_H

#include <stdint.h>

struct webgpu_object;
struct webgpu_buffer;
struct webgpu_commands;
struct webgpu_texture_write;

/* The functions of one backend; the table is constant and lives as long as the program. */
struct webgpu_backend {
	/* Makes what the object needs, and keeps it in object->native. */
	int (*make)(void *native, struct webgpu_object *object, const char **why);

	/* Frees what make kept; it may be called twice (at destroy, then at the last hold) and for an object with nothing. */
	void (*release)(void *native, struct webgpu_object *object);

	/* Writes into a buffer or a texture, in the order of the queue. */
	int (*write)(void *native, struct webgpu_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
	int (*write_texture)(void *native, const struct webgpu_texture_write *write, const void *bytes);

	/* Records and sends command buffers. */
	int (*submit)(void *native, struct webgpu_commands *const *commands, uint32_t count);

	/* The number the work recorded up to now will finish with; sends it if it waits to be sent. */
	uint64_t (*serial)(void *native);

	/* Copies a buffer out and back in; only when its work is over. */
	int (*read)(void *native, struct webgpu_buffer *buffer, uint64_t offset, uint64_t size, void *bytes);
	int (*store)(void *native, struct webgpu_buffer *buffer, uint64_t offset, uint64_t size, const void *bytes);
};

#endif
