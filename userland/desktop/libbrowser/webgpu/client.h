/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's side of WebGPU: it queues commands for the device's thread
 * without waiting, and keeps what only the page's thread knows -- the promises
 * that wait for an answer, the devices that are open, the state of each
 * buffer's mapping and its memory.
 *
 * Only the page's thread calls these functions.  A command goes into a chunk of
 * the stream; the chunks are handed to the flush function when the page waits
 * for an answer, when enough have piled up, and at the end of the page's turn
 * (webgpu_client_flush).  The replies come back through
 * webgpu_client_receive and are taken one by one with webgpu_client_take,
 * which also changes the state it keeps.
 *
 * Without memory the client fails: every later command is dropped, the flush
 * function is told so (it loses the session), and webgpu_client_take settles
 * every promise that still waits and tells the loss of every open device.  A
 * session that is broken does the same through webgpu_client_break.
 */

#ifndef KEILAND_BROWSER_WEBGPU_CLIENT_H
#define KEILAND_BROWSER_WEBGPU_CLIENT_H

#include "base/base.h"
#include "webgpu/command.h"

#include <stddef.h>
#include <stdint.h>

/* The most items of one array of a command, and the most bytes of a text (the source of a shader apart). */
#define WEBGPU_CLIENT_ITEMS_MOST	65536U

/* The chunks, and the bytes with the blocks they own, that may wait before they are handed on. */
#define WEBGPU_CLIENT_CHUNKS		4U
#define WEBGPU_CLIENT_WEIGHT		((uint64_t)1024U * 1024U)

/* The room of the copy of a label that goes with a command; the device keeps less. */
#define WEBGPU_CLIENT_LABEL_ROOM	(WEBGPU_LABEL_MOST + 8U)

struct webgpu_client;
struct webgpu_client_buffer;

/* Takes the chunks the client hands on, and owns them; failed means the client has failed. */
typedef void webgpu_client_flush_function(void *context, struct webgpu_chunk *chunks, int failed);

/* What a buffer's mapping is to the page: GPUBufferMapState. */
enum webgpu_client_state {
	WEBGPU_CLIENT_UNMAPPED,
	WEBGPU_CLIENT_PENDING,
	WEBGPU_CLIENT_MAPPED
};

/*
 * One answer for the page, as webgpu_client_take gives it.  The caller owns
 * text and data.  A MAPPED event carries no data: the client keeps the
 * contents as the buffer's mapping.
 */
struct webgpu_event {
	enum webgpu_reply_kind kind;
	enum webgpu_error error;
	uint32_t state;
	uint64_t token;
	char *text;
	void *data;
	size_t size;
};

/* One range a getMappedRange has given out. */
struct webgpu_client_view {
	uint64_t offset;
	uint64_t size;
};

/*
 * What an unmap tells its caller, before the memory of the mapping leaves the
 * client: the pending map it cancels, whose promise the caller rejects with an
 * AbortError, and each range that was given out, which the caller detaches from
 * its ArrayBuffer.  The order matters: the memory goes to the device's thread
 * only after every range is detached.  Neither function may call the client.
 */
struct webgpu_client_unmapping {
	void (*abort)(void *context, uint64_t promise);
	void (*detach)(void *context, struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, void *address);
	void *context;
};

/*
 * The page's side of one buffer.  The caller has it (with its handle) as long
 * as the page's object lives, and as long as any range given out is alive.
 * While a map is pending, promise is its number; while mapped, data holds the
 * contents of the mapped range.
 */
struct webgpu_client_buffer {
	struct webgpu_buffer *handle;
	struct webgpu_client_buffer *next, *previous;	/* the buffers of the client */
	uint64_t token;				/* of its device */
	uint64_t size;
	uint32_t usage;
	uint64_t promise;			/* of the pending map, or 0 */
	uint64_t map_offset, map_size;		/* the range of the map that is pending or made */
	uint8_t writes;				/* the map is for writing */
	uint8_t mapped;
	unsigned char *data;			/* owned; NULL for an empty range */
	struct wb_vector views;			/* struct webgpu_client_view, by offset and then size */
};

/* One promise that waits; settled ones leave the front of the list. */
struct webgpu_client_promise {
	uint64_t number;
	enum webgpu_reply_kind kind;
	struct webgpu_client_buffer *buffer;	/* of a map; NULL once the buffer is gone */
	uint8_t settled;
};

/* One device the page asked for, until it is told to be lost or refused. */
struct webgpu_client_device {
	uint64_t token;
	uint64_t promise;
	uint8_t open;				/* its DEVICE reply has been taken */
	uint8_t destroyed;
};

/* The client of one run; it is made with webgpu_client_init and ended with webgpu_client_finish. */
struct webgpu_client {
	webgpu_client_flush_function *flush;
	void *context;
	struct webgpu_stream stream;
	struct wb_vector promises;		/* struct webgpu_client_promise, in the order of the numbers */
	struct wb_vector devices;		/* struct webgpu_client_device */
	struct wb_vector replies;		/* struct webgpu_reply: received and not taken yet */
	size_t taken;				/* the replies before this one are gone */
	struct webgpu_client_buffer *buffers;
	struct webgpu_object *orphans;		/* handles whose release could not be sent */
	uint64_t next_promise;
	uint8_t failed;				/* out of memory: nothing more is sent */
	uint8_t broken;				/* what waits is settled by the client itself */
};

/* The client (client.c). */
void webgpu_client_init(struct webgpu_client *client, webgpu_client_flush_function *flush, void *context);
void webgpu_client_finish(struct webgpu_client *client);

/* Queuing commands (client.c). */
int webgpu_client_put(struct webgpu_client *client, enum webgpu_op op, const void *command, size_t size, const struct webgpu_tail *tails, uint32_t count);
void webgpu_client_flush(struct webgpu_client *client);
void webgpu_client_label_tail(struct webgpu_tail *tail, const char *label, char *copy, uint32_t place);
void webgpu_client_label(struct webgpu_client *client, struct webgpu_object *object, const char *label);
void webgpu_client_release_object(struct webgpu_client *client, struct webgpu_object *object);
struct webgpu_object *webgpu_client_orphans(struct webgpu_client *client);
int webgpu_client_request_device(struct webgpu_client *client, struct webgpu_device *device, uint64_t token, const struct webgpu_device_descriptor *descriptor, uint64_t *promise);
void webgpu_client_device_destroy(struct webgpu_client *client, struct webgpu_device *device, uint64_t token, const struct webgpu_client_unmapping *unmapping);
int webgpu_client_module_create(struct webgpu_client *client, struct webgpu_module *module, struct webgpu_device *device, char *source, size_t length, const char *label);
int webgpu_client_module_info(struct webgpu_client *client, struct webgpu_module *module, uint64_t *promise);
int webgpu_client_compute_pipeline_create(struct webgpu_client *client, struct webgpu_compute_pipeline *pipeline, struct webgpu_device *device, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *stage, const char *label, uint64_t *promise);
int webgpu_client_render_pipeline_create(struct webgpu_client *client, struct webgpu_render_pipeline *pipeline, struct webgpu_device *device, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *vertex, const struct webgpu_stage_descriptor *fragment, const struct webgpu_render_descriptor *descriptor, const char *label, uint64_t *promise);
int webgpu_client_pipeline_group_layout(struct webgpu_client *client, struct webgpu_object *pipeline, uint32_t index, struct webgpu_group_layout *layout);

/* Promises and replies (client.c). */
uint64_t webgpu_client_promise(struct webgpu_client *client, enum webgpu_reply_kind kind);
void webgpu_client_settle(struct webgpu_client *client, uint64_t number);
struct webgpu_client_promise *webgpu_client_waiting(const struct webgpu_client *client, uint64_t number);
int webgpu_client_receive(void *context, const struct webgpu_reply *reply);
int webgpu_client_take(struct webgpu_client *client, struct webgpu_event *event);
void webgpu_client_fail(struct webgpu_client *client);
void webgpu_client_break(struct webgpu_client *client);

/* The page's side of buffers (client-buffer.c). */
int webgpu_client_buffer_create(struct webgpu_client *client, struct webgpu_client_buffer *buffer, struct webgpu_buffer *handle, struct webgpu_device *device, uint64_t token, const struct webgpu_buffer_descriptor *descriptor);
enum webgpu_client_state webgpu_client_buffer_state(const struct webgpu_client_buffer *buffer);
int webgpu_client_buffer_map(struct webgpu_client *client, struct webgpu_client_buffer *buffer, uint32_t mode, uint64_t offset, uint64_t size, int has_size, uint64_t *promise);
int webgpu_client_buffer_range(struct webgpu_client *client, struct webgpu_client_buffer *buffer, uint64_t offset, uint64_t size, int has_size, void **address, uint64_t *length);
void webgpu_client_buffer_unmap(struct webgpu_client *client, struct webgpu_client_buffer *buffer, const struct webgpu_client_unmapping *unmapping);
void webgpu_client_buffer_destroy(struct webgpu_client *client, struct webgpu_client_buffer *buffer, const struct webgpu_client_unmapping *unmapping);
void webgpu_client_buffer_release(struct webgpu_client *client, struct webgpu_client_buffer *buffer);
void webgpu_client_buffer_mapped(struct webgpu_client_buffer *buffer, struct webgpu_reply *reply);

#endif
