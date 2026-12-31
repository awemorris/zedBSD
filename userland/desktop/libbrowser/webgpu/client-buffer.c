/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's side of a WebGPU buffer: createBuffer, mapAsync, getMappedRange,
 * unmap and destroy, by the content timeline of WebGPU.  The memory of a
 * mapping lives here; the device's thread has only its state.
 */

#include "webgpu/client.h"
#include "webgpu/limits.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void webgpu_client_buffer_link(struct webgpu_client *client, struct webgpu_client_buffer *buffer);
static void webgpu_client_buffer_unlink(struct webgpu_client *client, struct webgpu_client_buffer *buffer);
static void webgpu_client_buffer_name(struct webgpu_client *client, struct webgpu_client_buffer *buffer, enum webgpu_op op);
static void webgpu_client_buffer_give(struct webgpu_client *client, struct webgpu_client_buffer *buffer, void *bytes, uint64_t offset, uint64_t size);
static int webgpu_client_overlaps(const struct webgpu_client_view *view, uint64_t offset, uint64_t size);
static void *webgpu_client_address(const struct webgpu_client_buffer *buffer, uint64_t offset);

/*
 * createBuffer for a handle the page made, of the device of token.
 *
 * 0, or ERANGE for a mappedAtCreation buffer whose size is not a multiple of 4,
 * is past maxBufferSize or whose mapping cannot be allocated: the buffer is then not set up and the
 * caller only releases the handle.  A mapping of a buffer the device refuses
 * can still be written and read until it is unmapped.
 */
int
webgpu_client_buffer_create(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer,
	struct webgpu_buffer *handle,
	struct webgpu_device *device,
	uint64_t token,
	const struct webgpu_buffer_descriptor *descriptor)
{
	struct webgpu_command_buffer command;
	struct webgpu_tail tail;
	struct webgpu_limits limits;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	size_t length;
	size_t room;

	/* What the page's side knows of it. */
	memset(buffer, 0, sizeof(*buffer));
	buffer->handle = handle;
	buffer->token = token;
	buffer->size = descriptor->size;
	buffer->usage = descriptor->usage;
	wb_vector_init(&buffer->views, sizeof(struct webgpu_client_view));

	/* A mappedAtCreation buffer begins mapped for writing, whole and zero. */
	if (descriptor->mapped != 0) {
		/* A mapping is in words. */
		if (descriptor->size % 4U != 0)
			return ERANGE;

		/* No device offers a buffer past the default maxBufferSize, so no mapping is made for one. */
		webgpu_limits_default(0, &limits);
		if (descriptor->size > limits.max_buffer_size)
			return ERANGE;

		/* A size larger than memory can address. */
		length = (size_t)descriptor->size;
		if (length != descriptor->size)
			return ERANGE;

		/* An empty mapping still has memory of its own. */
		room = length;
		if (room == 0)
			room = 1;

		/* The mapping's memory, all zero. */
		buffer->data = calloc(1, room);
		if (buffer->data == NULL)
			return ERANGE;

		buffer->mapped = 1;
		buffer->writes = 1;
		buffer->map_size = descriptor->size;
	}

	/* The client keeps track of it from now on. */
	webgpu_client_buffer_link(client, buffer);

	/* The device makes it and checks it, with its label. */
	memset(&command, 0, sizeof(command));
	command.device = device;
	command.buffer = handle;
	command.descriptor = *descriptor;
	webgpu_client_label_tail(&tail, descriptor->label, copy, (uint32_t)(offsetof(struct webgpu_command_buffer, descriptor) + offsetof(struct webgpu_buffer_descriptor, label)));
	webgpu_client_put(client, WEBGPU_OP_BUFFER, &command, sizeof(command), &tail, 1);

	/* Succeeded: the page has the buffer. */
	return 0;
}

/*
 * The mapState of a buffer.
 */
enum webgpu_client_state
webgpu_client_buffer_state(
	const struct webgpu_client_buffer *buffer)
{
	/* A mapping the page can use. */
	if (buffer->mapped != 0)
		return WEBGPU_CLIENT_MAPPED;

	/* A map that is still waiting. */
	if (buffer->promise != 0)
		return WEBGPU_CLIENT_PENDING;

	/* Neither. */
	return WEBGPU_CLIENT_UNMAPPED;
}

/*
 * mapAsync; size is the rest of the buffer when has_size is 0.
 *
 * 0 with *promise the number of the promise; EINVAL when the buffer is mapped
 * or waiting for a map, when the caller rejects with an OperationError (the
 * device still gets its validation error); ENOMEM.
 */
int
webgpu_client_buffer_map(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer,
	uint32_t mode,
	uint64_t offset,
	uint64_t size,
	int has_size,
	uint64_t *promise)
{
	struct webgpu_command_buffer_map command;
	struct webgpu_client_promise *entry;
	uint64_t number;
	uint64_t length;
	int state;

	/* One map at a time, refused at once. */
	state = webgpu_client_buffer_state(buffer);
	if (state != WEBGPU_CLIENT_UNMAPPED) {
		webgpu_client_buffer_name(client, buffer, WEBGPU_OP_BUFFER_MAP_REFUSE);
		return EINVAL;
	}

	/* A range left out goes to the end of the buffer. */
	length = size;
	if (has_size == 0) {
		length = 0;
		if (offset < buffer->size)
			length = buffer->size - offset;
	}

	/* The promise, which knows the buffer. */
	number = webgpu_client_promise(client, WEBGPU_REPLY_MAPPED);
	if (number == 0)
		return ENOMEM;

	/* A new promise is in the list. */
	entry = webgpu_client_waiting(client, number);
	entry->buffer = buffer;

	/* The page's side of the pending map. */
	buffer->promise = number;
	buffer->map_offset = offset;
	buffer->map_size = length;
	buffer->writes = 0;
	if (mode == WEBGPU_MAP_WRITE)
		buffer->writes = 1;

	/* The device checks the range and answers. */
	memset(&command, 0, sizeof(command));
	command.buffer = buffer->handle;
	command.mode = mode;
	command.offset = offset;
	command.size = length;
	command.promise = number;
	webgpu_client_put(client, WEBGPU_OP_BUFFER_MAP, &command, sizeof(command), NULL, 0);
	*promise = number;

	/* Succeeded: the promise waits. */
	return 0;
}

/*
 * getMappedRange: the place of a range of the mapping, which stays good until
 * the range is detached by an unmap.  size is the rest of the buffer when
 * has_size is 0.
 *
 * 0 with *address (NULL for a range of an empty mapping) and *length; EINVAL
 * when the range is not of the mapping or overlaps one given before, when the
 * caller throws an OperationError; ENOMEM.
 */
int
webgpu_client_buffer_range(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer,
	uint64_t offset,
	uint64_t size,
	int has_size,
	void **address,
	uint64_t *length)
{
	struct webgpu_client_view *views;
	struct webgpu_client_view view;
	uint64_t wanted;
	uint64_t end;
	size_t index;
	int overlap;
	int error;

	/* There must be a mapping. */
	if (buffer->mapped == 0)
		return EINVAL;

	/* A size left out goes to the end of the buffer. */
	wanted = size;
	if (has_size == 0) {
		wanted = 0;
		if (offset < buffer->size)
			wanted = buffer->size - offset;
	}

	/* The alignment of a range. */
	if (offset % 8U != 0 || wanted % 4U != 0)
		return EINVAL;

	/* Inside the mapped range; no sum can wrap. */
	end = buffer->map_offset + buffer->map_size;
	if (offset < buffer->map_offset || offset > end || wanted > end - offset)
		return EINVAL;

	/* Finds where the range goes among those given out. */
	views = buffer->views.items;
	for (index = 0; index < buffer->views.count; index++) {
		if (views[index].offset > offset)
			break;
		if (views[index].offset == offset && views[index].size > wanted)
			break;
	}

	/* They do not overlap each other, so only the neighbours can overlap this one. */
	if (index > 0) {
		overlap = webgpu_client_overlaps(&views[index - 1U], offset, wanted);
		if (overlap != 0)
			return EINVAL;
	}

	/* The one that comes after it. */
	if (index < buffer->views.count) {
		overlap = webgpu_client_overlaps(&views[index], offset, wanted);
		if (overlap != 0)
			return EINVAL;
	}

	/* Keeps the range, empty ones too. */
	error = wb_vector_reserve(&buffer->views, 1U);
	if (error != 0) {
		webgpu_client_fail(client);
		return ENOMEM;
	}

	/* Puts it in its place, so that the list stays in order. */
	views = buffer->views.items;
	memmove(&views[index + 1U], &views[index], (buffer->views.count - index) * sizeof(views[0]));
	view.offset = offset;
	view.size = wanted;
	views[index] = view;
	buffer->views.count++;

	/* What the caller makes its ArrayBuffer of. */
	*address = webgpu_client_address(buffer, offset);
	*length = wanted;

	/* Succeeded: the caller has the range. */
	return 0;
}

/*
 * unmap: cancels a pending map, or detaches what was given out and hands the
 * memory of a mapping for writing to the device.  A buffer that is not mapped
 * does nothing.
 */
void
webgpu_client_buffer_unmap(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer,
	const struct webgpu_client_unmapping *unmapping)
{
	struct webgpu_client_view *views;
	uint64_t number;
	void *address;
	void *bytes;
	size_t index;

	/* A pending map is aborted; its late reply is dropped. */
	number = buffer->promise;
	if (number != 0) {
		buffer->promise = 0;
		webgpu_client_settle(client, number);
		unmapping->abort(unmapping->context, number);
		webgpu_client_buffer_give(client, buffer, NULL, 0, 0);
		return;
	}

	/* There is no mapping. */
	if (buffer->mapped == 0)
		return;

	/* Detaches every range before the memory goes anywhere. */
	views = buffer->views.items;
	for (index = 0; index < buffer->views.count; index++) {
		address = webgpu_client_address(buffer, views[index].offset);
		unmapping->detach(unmapping->context, buffer, views[index].offset, views[index].size, address);
	}

	/* The mapping leaves the buffer. */
	wb_vector_clear(&buffer->views);
	bytes = buffer->data;
	buffer->data = NULL;
	buffer->mapped = 0;

	/* What was written goes to the device with the command; what was read is thrown away. */
	if (buffer->writes != 0) {
		webgpu_client_buffer_give(client, buffer, bytes, buffer->map_offset, buffer->map_size);
	} else {
		free(bytes);
		webgpu_client_buffer_give(client, buffer, NULL, 0, 0);
	}
}

/*
 * destroy: unmaps the buffer and queues its end.
 */
void
webgpu_client_buffer_destroy(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer,
	const struct webgpu_client_unmapping *unmapping)
{
	/* The mapping goes first. */
	webgpu_client_buffer_unmap(client, buffer, unmapping);
	webgpu_client_buffer_name(client, buffer, WEBGPU_OP_BUFFER_DESTROY);
}

/*
 * Ends the page's side of a buffer and releases its handle.  The caller has no
 * range of it left alive.  A map still pending is answered later with an
 * AbortError.
 */
void
webgpu_client_buffer_release(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer)
{
	struct webgpu_client_promise *entry;

	/* The promise no longer knows the buffer. */
	if (buffer->promise != 0) {
		entry = webgpu_client_waiting(client, buffer->promise);
		if (entry != NULL)
			entry->buffer = NULL;
		buffer->promise = 0;
	}

	/* Frees what the page's side has of it, then lets the handle go. */
	webgpu_client_buffer_unlink(client, buffer);
	free(buffer->data);
	buffer->data = NULL;
	buffer->mapped = 0;
	wb_vector_release(&buffer->views);
	webgpu_client_release_object(client, (struct webgpu_object *)buffer->handle);
}

/*
 * Takes the reply of a pending map of the buffer: the contents become its
 * mapping.  webgpu_client_take calls it before giving the event.
 */
void
webgpu_client_buffer_mapped(
	struct webgpu_client_buffer *buffer,
	struct webgpu_reply *reply)
{
	buffer->promise = 0;

	/* A map that failed leaves the buffer unmapped. */
	if (reply->error != WEBGPU_ERROR_NONE)
		return;

	/* The data of the reply is the mapping's memory. */
	buffer->data = reply->data;
	buffer->mapped = 1;
	reply->data = NULL;
	reply->size = 0;
}

/* Adds a buffer to the list of the client. */
static void
webgpu_client_buffer_link(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer)
{
	/* At the front. */
	buffer->previous = NULL;
	buffer->next = client->buffers;

	/* The one that was first comes after it. */
	if (client->buffers != NULL)
		client->buffers->previous = buffer;
	client->buffers = buffer;
}

/* Takes a buffer off the list; one that was never on it is left alone. */
static void
webgpu_client_buffer_unlink(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer)
{
	/* A buffer on the list is the first or has one before it. */
	if (client->buffers != buffer && buffer->previous == NULL)
		return;

	/* Joins what is before it to what is after. */
	if (buffer->previous != NULL) {
		buffer->previous->next = buffer->next;
	} else {
		client->buffers = buffer->next;
	}

	/* And back. */
	if (buffer->next != NULL)
		buffer->next->previous = buffer->previous;
	buffer->next = NULL;
	buffer->previous = NULL;
}

/* Queues a command that only names a buffer. */
static void
webgpu_client_buffer_name(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer,
	enum webgpu_op op)
{
	struct webgpu_command_buffer_name command;

	/* The handle is all it needs. */
	memset(&command, 0, sizeof(command));
	command.buffer = buffer->handle;
	webgpu_client_put(client, op, &command, sizeof(command), NULL, 0);
}

/* Queues the end of a mapping with the bytes of a block, which the command takes over. */
static void
webgpu_client_buffer_give(
	struct webgpu_client *client,
	struct webgpu_client_buffer *buffer,
	void *bytes,
	uint64_t offset,
	uint64_t size)
{
	struct webgpu_command_buffer_unmap command;

	/* A put that fails frees the block. */
	memset(&command, 0, sizeof(command));
	command.buffer = buffer->handle;
	command.offset = offset;
	command.data.bytes = bytes;
	command.data.size = size;
	webgpu_client_put(client, WEBGPU_OP_BUFFER_UNMAP, &command, sizeof(command), NULL, 0);
}

/* Tells whether a range given out overlaps another one; an empty range inside one overlaps it. */
static int
webgpu_client_overlaps(
	const struct webgpu_client_view *view,
	uint64_t offset,
	uint64_t size)
{
	/* Each starts before the other ends. */
	if (offset < view->offset + view->size && view->offset < offset + size)
		return 1;

	/* They are apart. */
	return 0;
}

/* Finds the place of an offset of the buffer in the mapping; NULL in an empty one that has no memory. */
static void *
webgpu_client_address(
	const struct webgpu_client_buffer *buffer,
	uint64_t offset)
{
	/* A map of an empty range has no memory. */
	if (buffer->data == NULL)
		return NULL;

	/* The mapping begins at the offset of the map. */
	return buffer->data + (offset - buffer->map_offset);
}
