/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device's side of a WebGPU buffer: createBuffer, mapAsync, unmap, destroy
 * and writeBuffer, by the rules of WebGPU.
 *
 * A mapping is the page's promise not to let the GPU use the buffer while the
 * page reads or writes it.  So a buffer is unavailable from the moment a map is
 * asked until it is unmapped, and the contents a map gives are copied out only
 * when the work that uses the buffer is over.  The memory the page reads and
 * writes is on the page's side; here there is only the state.
 *
 * Only the thread that runs the device timeline touches a buffer.
 */

#ifndef KEILAND_BROWSER_WEBGPU_BUFFER_H
#define KEILAND_BROWSER_WEBGPU_BUFFER_H

#include "webgpu/device.h"
#include "webgpu/object.h"
#include "webgpu/usage.h"

#include <stdint.h>

/* The uses a buffer is made for: GPUBufferUsage. */
#define WEBGPU_BUFFER_MAP_READ		0x0001U
#define WEBGPU_BUFFER_MAP_WRITE		0x0002U
#define WEBGPU_BUFFER_COPY_SRC		0x0004U
#define WEBGPU_BUFFER_COPY_DST		0x0008U
#define WEBGPU_BUFFER_INDEX		0x0010U
#define WEBGPU_BUFFER_VERTEX		0x0020U
#define WEBGPU_BUFFER_UNIFORM		0x0040U
#define WEBGPU_BUFFER_STORAGE		0x0080U
#define WEBGPU_BUFFER_INDIRECT		0x0100U
#define WEBGPU_BUFFER_QUERY_RESOLVE	0x0200U

/* Every use a device allows. */
#define WEBGPU_BUFFER_USAGES		0x03ffU

/* What a mapping is for: GPUMapMode. */
#define WEBGPU_MAP_READ			0x0001U
#define WEBGPU_MAP_WRITE		0x0002U

/* Whether a buffer can be used by the GPU: it cannot while a map is asked or made, nor after destroy. */
enum webgpu_buffer_state {
	WEBGPU_BUFFER_AVAILABLE,
	WEBGPU_BUFFER_PENDING,
	WEBGPU_BUFFER_MAPPED,
	WEBGPU_BUFFER_DESTROYED
};

/* What a page asks of createBuffer. */
struct webgpu_buffer_descriptor {
	uint64_t size;
	uint32_t usage;
	uint8_t mapped;			/* mappedAtCreation */
	const char *label;
};

/*
 * A buffer.  Its state says who may use it; while it is pending or mapped, the
 * range and the kind of the map are those of that one map.
 */
struct webgpu_buffer {
	struct webgpu_object object;
	uint64_t size;
	uint32_t usage;
	enum webgpu_buffer_state state;
	uint8_t writes;			/* the map is for writing, or from its creation */
	uint8_t created_mapped;		/* the map is the one mappedAtCreation made */
	uint64_t map_offset, map_size;	/* the range of the map */
	struct webgpu_track track;	/* the backend's: how the GPU last used it */
};

/* Making and ending a buffer (buffer.c). */
void webgpu_buffer_create(struct webgpu_device *device, struct webgpu_buffer *buffer, const struct webgpu_buffer_descriptor *descriptor);
void webgpu_buffer_destroy(struct webgpu_buffer *buffer);
void webgpu_buffer_free(struct webgpu_object *object);

/* Mapping a buffer (buffer.c): the page's calls, and what a wait ends with. */
void webgpu_buffer_map(struct webgpu_buffer *buffer, uint32_t mode, uint64_t offset, uint64_t size, uint64_t promise);
void webgpu_buffer_unmap(struct webgpu_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
void webgpu_buffer_map_complete(struct webgpu_buffer *buffer, uint64_t promise);
void webgpu_buffer_map_lost(struct webgpu_buffer *buffer, uint64_t promise);

/* The queue's write into a buffer, and whether a submit may use one (buffer.c). */
void webgpu_queue_write_buffer(struct webgpu_device *device, struct webgpu_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);
int webgpu_buffer_free_to_use(const struct webgpu_buffer *buffer);

#endif
