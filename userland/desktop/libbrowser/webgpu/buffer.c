/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The device's side of a WebGPU buffer: the checks of createBuffer, mapAsync
 * and writeBuffer, the state of a mapping, and unmap and destroy.
 *
 * A map is answered with a MAPPED reply: the contents of the range when it
 * succeeds, an error of VALIDATION for an OperationError and of INTERNAL for an
 * AbortError.
 */

#include "webgpu/buffer.h"

#include "webgpu/backend.h"
#include "webgpu/session.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static const char *webgpu_buffer_refusal(const struct webgpu_device *device, const struct webgpu_buffer_descriptor *descriptor);
static const char *webgpu_buffer_map_refusal(const struct webgpu_buffer *buffer, uint32_t mode, uint64_t offset, uint64_t size);
static const char *webgpu_buffer_write_refusal(const struct webgpu_device *device, const struct webgpu_buffer *buffer, uint64_t offset, uint64_t size);
static int webgpu_buffer_outside(const struct webgpu_buffer *buffer, uint64_t offset, uint64_t size);
static void webgpu_buffer_report(struct webgpu_device *device, const struct webgpu_buffer *buffer, const char *refusal);
static void webgpu_buffer_mapped(struct webgpu_session *session, uint64_t promise, enum webgpu_error error, void *data, size_t size);
static void webgpu_buffer_give_back(struct webgpu_buffer *buffer, uint64_t offset, const void *bytes, uint64_t size);

/*
 * Makes the buffer of a handle the page made.
 *
 * A buffer that fails a check or has no memory is invalid, and an error of the
 * device says why.  The state of a mappedAtCreation buffer is mapped even when
 * it is invalid, as the page sees it.
 */
void
webgpu_buffer_create(
	struct webgpu_device *device,
	struct webgpu_buffer *buffer,
	const struct webgpu_buffer_descriptor *descriptor)
{
	struct webgpu_session *session;
	struct webgpu_shape shape;
	const char *refusal;
	const char *why;
	int error;

	assert(buffer->object.kind == WEBGPU_KIND_BUFFER);

	/* The buffer holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&buffer->object, device, descriptor->label);

	/* What the page's side knows of it. */
	buffer->size = descriptor->size;
	buffer->usage = descriptor->usage;
	buffer->state = WEBGPU_BUFFER_AVAILABLE;

	/* A mappedAtCreation buffer begins mapped for writing, whole. */
	if (descriptor->mapped != 0) {
		buffer->state = WEBGPU_BUFFER_MAPPED;
		buffer->writes = 1;
		buffer->created_mapped = 1;
		buffer->map_offset = 0;
		buffer->map_size = descriptor->size;
	}

	/* The record of how the GPU uses it: a buffer is one part. */
	memset(&shape, 0, sizeof(shape));
	shape.levels = 1;
	shape.layers = 1;
	shape.aspects = 1;
	webgpu_track_init(&buffer->track, &shape);

	/* A lost device makes only invalid objects, and raises nothing. */
	if (device->lost != 0) {
		buffer->object.invalid = 1;
		return;
	}

	/* The rules of createBuffer. */
	refusal = webgpu_buffer_refusal(device, descriptor);
	if (refusal != NULL) {
		buffer->object.invalid = 1;
		webgpu_buffer_report(device, buffer, refusal);
		return;
	}

	/* The memory on the GPU, filled with zeros. */
	session = device->session;
	why = "the buffer cannot be made";
	error = session->backend->make(session->native, &buffer->object, &why);
	if (error != 0) {
		buffer->object.invalid = 1;
		webgpu_report_failure(device, error, why);
	}
}

/*
 * Destroys a buffer: a pending map is dropped without a reply, the GPU memory
 * goes, and the buffer can never be used again.  It may be called any number
 * of times.
 */
void
webgpu_buffer_destroy(
	struct webgpu_buffer *buffer)
{
	struct webgpu_session *session;

	/* The page has already rejected the promise of a pending map. */
	session = buffer->object.device->session;
	webgpu_session_unwait(session, buffer);

	/* The buffer is over, whatever its state was. */
	buffer->state = WEBGPU_BUFFER_DESTROYED;
	buffer->object.destroyed = 1;

	/* Frees what the backend made for it; a second call finds nothing. */
	session->backend->release(session->native, &buffer->object);
}

/*
 * Releases what a buffer owns at its last hold.
 */
void
webgpu_buffer_free(
	struct webgpu_object *object)
{
	struct webgpu_buffer *buffer;

	/* The object is the first member of its buffer. */
	buffer = (struct webgpu_buffer *)object;

	/* The record of how it was used; a handle never set up has none. */
	webgpu_track_release(&buffer->track);
}

/*
 * Asks for a mapping of a range of a buffer and answers the promise with a
 * MAPPED reply, at once if nothing uses the buffer and otherwise when the work
 * that does is over.
 */
void
webgpu_buffer_map(
	struct webgpu_buffer *buffer,
	uint32_t mode,
	uint64_t offset,
	uint64_t size,
	uint64_t promise)
{
	struct webgpu_device *device;
	struct webgpu_session *session;
	struct webgpu_wait wait;
	const char *refusal;
	uint64_t serial;
	int error;

	/* The device and the session of the buffer. */
	device = buffer->object.device;
	session = device->session;

	/* A lost device cannot give the contents, and raises nothing. */
	if (device->lost != 0) {
		webgpu_buffer_mapped(session, promise, WEBGPU_ERROR_INTERNAL, NULL, 0);
		return;
	}

	/* The rules of mapAsync: the promise is refused and the device has an error. */
	refusal = webgpu_buffer_map_refusal(buffer, mode, offset, size);
	if (refusal != NULL) {
		webgpu_buffer_mapped(session, promise, WEBGPU_ERROR_VALIDATION, NULL, 0);
		webgpu_buffer_report(device, buffer, refusal);
		return;
	}

	/* The GPU may not use the buffer from now on, until it is unmapped. */
	buffer->state = WEBGPU_BUFFER_PENDING;
	buffer->writes = 0;
	if (mode == WEBGPU_MAP_WRITE)
		buffer->writes = 1;
	buffer->created_mapped = 0;
	buffer->map_offset = offset;
	buffer->map_size = size;

	/* The work recorded so far is what may still use it. */
	serial = session->backend->serial(session->native);

	/* Nothing is in flight, so the contents are ready now. */
	if (serial <= session->completed) {
		webgpu_buffer_map_complete(buffer, promise);
		return;
	}

	/* Waits for the serial. */
	memset(&wait, 0, sizeof(wait));
	wait.serial = serial;
	wait.kind = WEBGPU_WAIT_MAP;
	wait.promise = promise;
	wait.device = device;
	wait.buffer = buffer;
	error = webgpu_session_wait(session, &wait);
	if (error != 0) {
		buffer->state = WEBGPU_BUFFER_AVAILABLE;
		webgpu_buffer_mapped(session, promise, WEBGPU_ERROR_VALIDATION, NULL, 0);
		webgpu_report(device, WEBGPU_ERROR_MEMORY, "out of memory");
	}
}

/*
 * Gives a mapping back.  A pending map is dropped without a reply.  The bytes
 * of the mapping go into the buffer if the map was for writing; offset and size
 * are of the mapped range.  A buffer that is not mapped does nothing.
 */
void
webgpu_buffer_unmap(
	struct webgpu_buffer *buffer,
	uint64_t offset,
	const void *bytes,
	uint64_t size)
{
	struct webgpu_session *session;

	/* The session of the buffer. */
	session = buffer->object.device->session;

	/* The page has already rejected the promise of a pending map. */
	if (buffer->state == WEBGPU_BUFFER_PENDING) {
		webgpu_session_unwait(session, buffer);
		buffer->state = WEBGPU_BUFFER_AVAILABLE;
		return;
	}

	/* There is no mapping to give back. */
	if (buffer->state != WEBGPU_BUFFER_MAPPED)
		return;

	/* What the page wrote goes into the buffer. */
	webgpu_buffer_give_back(buffer, offset, bytes, size);

	/* The GPU may use the buffer again. */
	buffer->state = WEBGPU_BUFFER_AVAILABLE;
	buffer->writes = 0;
	buffer->created_mapped = 0;
}

/*
 * Ends a pending map whose work is over: copies the range out and answers the
 * promise with it.  A copy that cannot be made leaves the buffer available and
 * the device with an error.
 */
void
webgpu_buffer_map_complete(
	struct webgpu_buffer *buffer,
	uint64_t promise)
{
	struct webgpu_device *device;
	struct webgpu_session *session;
	enum webgpu_error refused;
	void *data;
	size_t length;
	int error;

	assert(buffer->state == WEBGPU_BUFFER_PENDING);

	/* The device and the session of the buffer. */
	device = buffer->object.device;
	session = device->session;

	/* The copy the reply carries; an empty range needs none. */
	data = NULL;
	length = (size_t)buffer->map_size;
	if (buffer->map_size != 0) {
		/* A range larger than memory can address cannot be copied. */
		if (length == buffer->map_size)
			data = malloc(length);

		if (data == NULL) {
			buffer->state = WEBGPU_BUFFER_AVAILABLE;
			webgpu_buffer_mapped(session, promise, WEBGPU_ERROR_VALIDATION, NULL, 0);
			webgpu_report(device, WEBGPU_ERROR_MEMORY, "out of memory");
			return;
		}

		error = session->backend->read(session->native, buffer, buffer->map_offset, buffer->map_size, data);
		if (error != 0) {
			free(data);
			buffer->state = WEBGPU_BUFFER_AVAILABLE;

			/* A read that loses the session rejects with an AbortError, any other failure with an OperationError. */
			refused = WEBGPU_ERROR_INTERNAL;
			if (error == ENOMEM || error == ENOTSUP)
				refused = WEBGPU_ERROR_VALIDATION;

			/* The promise is settled before a loss ends the waits asked after it. */
			webgpu_buffer_mapped(session, promise, refused, NULL, 0);
			webgpu_report_failure(device, error, "the buffer cannot be read");
			return;
		}
	}

	/* The page has the contents. */
	buffer->state = WEBGPU_BUFFER_MAPPED;
	webgpu_buffer_mapped(session, promise, WEBGPU_ERROR_NONE, data, length);
}

/*
 * Ends a pending map of a lost device: the promise is rejected with an
 * AbortError.
 */
void
webgpu_buffer_map_lost(
	struct webgpu_buffer *buffer,
	uint64_t promise)
{
	struct webgpu_session *session;

	/* No contents can be given any more. */
	session = buffer->object.device->session;
	buffer->state = WEBGPU_BUFFER_AVAILABLE;
	webgpu_buffer_mapped(session, promise, WEBGPU_ERROR_INTERNAL, NULL, 0);
}

/*
 * Writes into a buffer in the order of the queue, as writeBuffer does.
 */
void
webgpu_queue_write_buffer(
	struct webgpu_device *device,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	const void *bytes,
	uint64_t size)
{
	struct webgpu_session *session;
	const char *refusal;
	int error;

	/* The rules of writeBuffer; a lost device refuses without raising anything. */
	refusal = webgpu_buffer_write_refusal(device, buffer, offset, size);
	if (refusal != NULL) {
		webgpu_buffer_report(device, buffer, refusal);
		return;
	}

	/* There is nothing to write. */
	if (size == 0)
		return;

	/* Records the write. */
	session = device->session;
	error = session->backend->write(session->native, buffer, offset, bytes, size);
	if (error != 0)
		webgpu_report_failure(device, error, "the buffer cannot be written");
}

/*
 * Tells whether a submit may use a buffer: it is neither mapped, waiting for a
 * map, nor destroyed.
 */
int
webgpu_buffer_free_to_use(
	const struct webgpu_buffer *buffer)
{
	/* A destroyed buffer has no memory left. */
	if (buffer->object.destroyed != 0)
		return 0;

	/* The page has it, or is about to. */
	if (buffer->state != WEBGPU_BUFFER_AVAILABLE)
		return 0;

	/* The GPU may use it. */
	return 1;
}

/* Tells why a createBuffer is refused; NULL when it is not. */
static const char *
webgpu_buffer_refusal(
	const struct webgpu_device *device,
	const struct webgpu_buffer_descriptor *descriptor)
{
	uint32_t usage;
	uint32_t others;

	usage = descriptor->usage;

	/* A buffer must be for something. */
	if (usage == 0)
		return "usage is 0";

	/* Only the uses the device knows. */
	others = usage & ~WEBGPU_BUFFER_USAGES;
	if (others != 0)
		return "usage has a flag that is not allowed";

	/* A buffer mapped for reading is only copied into. */
	others = usage & ~(WEBGPU_BUFFER_MAP_READ | WEBGPU_BUFFER_COPY_DST);
	if ((usage & WEBGPU_BUFFER_MAP_READ) != 0 && others != 0)
		return "MAP_READ can only be combined with COPY_DST";

	/* A buffer mapped for writing is only copied from. */
	others = usage & ~(WEBGPU_BUFFER_MAP_WRITE | WEBGPU_BUFFER_COPY_SRC);
	if ((usage & WEBGPU_BUFFER_MAP_WRITE) != 0 && others != 0)
		return "MAP_WRITE can only be combined with COPY_SRC";

	/* The device's largest buffer. */
	if (descriptor->size > device->limits.max_buffer_size)
		return "size is larger than maxBufferSize";

	/* A mapping is in words. */
	if (descriptor->mapped != 0 && (descriptor->size % 4U) != 0)
		return "size of a mappedAtCreation buffer is not a multiple of 4";

	/* The buffer can be made. */
	return NULL;
}

/* Tells why a mapAsync is refused; NULL when it is not.  The device is not lost. */
static const char *
webgpu_buffer_map_refusal(
	const struct webgpu_buffer *buffer,
	uint32_t mode,
	uint64_t offset,
	uint64_t size)
{
	uint32_t others;
	int usable;
	int outside;

	/* An invalid buffer has no memory to map. */
	usable = webgpu_object_usable(&buffer->object, buffer->object.device);
	if (usable == 0)
		return "the buffer is invalid";

	/* One map at a time, and none after destroy. */
	if (buffer->state != WEBGPU_BUFFER_AVAILABLE)
		return "the buffer is mapped, waiting for a map, or destroyed";

	/* The alignment of a mapping. */
	if ((offset % 8U) != 0)
		return "offset is not a multiple of 8";
	if ((size % 4U) != 0)
		return "size is not a multiple of 4";

	/* The range is inside the buffer. */
	outside = webgpu_buffer_outside(buffer, offset, size);
	if (outside != 0)
		return "the range is outside the buffer";

	/* Only the modes there are. */
	others = mode & ~(WEBGPU_MAP_READ | WEBGPU_MAP_WRITE);
	if (others != 0)
		return "mode has a flag that is not allowed";

	/* Exactly one of them. */
	if (mode != WEBGPU_MAP_READ && mode != WEBGPU_MAP_WRITE)
		return "mode must be exactly READ or WRITE";

	/* The buffer must have been made for the mode. */
	if (mode == WEBGPU_MAP_READ && (buffer->usage & WEBGPU_BUFFER_MAP_READ) == 0)
		return "the buffer has no MAP_READ usage";
	if (mode == WEBGPU_MAP_WRITE && (buffer->usage & WEBGPU_BUFFER_MAP_WRITE) == 0)
		return "the buffer has no MAP_WRITE usage";

	/* The map can be made. */
	return NULL;
}

/* Tells why a writeBuffer is refused; NULL when it is not. */
static const char *
webgpu_buffer_write_refusal(
	const struct webgpu_device *device,
	const struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size)
{
	int usable;
	int outside;

	/* A valid buffer of this device. */
	usable = webgpu_object_usable(&buffer->object, device);
	if (usable == 0)
		return "the buffer cannot be used with this device";

	/* The GPU may use it. */
	if (buffer->state != WEBGPU_BUFFER_AVAILABLE)
		return "the buffer is mapped, waiting for a map, or destroyed";

	/* Made to be written into. */
	if ((buffer->usage & WEBGPU_BUFFER_COPY_DST) == 0)
		return "the buffer has no COPY_DST usage";

	/* The alignment of a copy. */
	if ((offset % 4U) != 0)
		return "bufferOffset is not a multiple of 4";
	if ((size % 4U) != 0)
		return "size is not a multiple of 4";

	/* The range is inside the buffer. */
	outside = webgpu_buffer_outside(buffer, offset, size);
	if (outside != 0)
		return "the write is outside the buffer";

	/* The write can be made. */
	return NULL;
}

/* Tells whether a range goes past the end of a buffer; no addition can overflow. */
static int
webgpu_buffer_outside(
	const struct webgpu_buffer *buffer,
	uint64_t offset,
	uint64_t size)
{
	/* The start is past the end. */
	if (offset > buffer->size)
		return 1;

	/* The rest of the buffer is too short. */
	if (size > buffer->size - offset)
		return 1;

	/* The range is inside. */
	return 0;
}

/* Raises a validation error that names the buffer. */
static void
webgpu_buffer_report(
	struct webgpu_device *device,
	const struct webgpu_buffer *buffer,
	const char *refusal)
{
	char name[WEBGPU_NAME_ROOM];

	/* The name, then what was wrong. */
	webgpu_object_name(&buffer->object, name, sizeof(name));
	webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: %s", name, refusal);
}

/* Answers a map's promise; the reply takes the data over. */
static void
webgpu_buffer_mapped(
	struct webgpu_session *session,
	uint64_t promise,
	enum webgpu_error error,
	void *data,
	size_t size)
{
	struct webgpu_reply reply;

	/* A MAPPED reply for the promise. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_MAPPED;
	reply.error = error;
	reply.token = promise;
	reply.data = data;
	reply.size = size;
	webgpu_session_reply(session, &reply);
}

/* Puts the bytes of a mapping for writing into the buffer. */
static void
webgpu_buffer_give_back(
	struct webgpu_buffer *buffer,
	uint64_t offset,
	const void *bytes,
	uint64_t size)
{
	struct webgpu_device *device;
	struct webgpu_session *session;
	uint64_t start;
	int usable;
	int error;

	/* What was read is thrown away, and so is a mapping with nothing written back. */
	if (buffer->writes == 0 || bytes == NULL || size == 0)
		return;

	/* An invalid buffer, or one of a lost device, has nowhere to put it. */
	device = buffer->object.device;
	usable = webgpu_object_usable(&buffer->object, device);
	if (usable == 0)
		return;

	/* The bytes are of the mapped range. */
	if (offset < buffer->map_offset)
		return;

	start = offset - buffer->map_offset;
	if (start > buffer->map_size || size > buffer->map_size - start)
		return;

	/* A mappedAtCreation buffer has never been used; a mapped one is written where its work is over. */
	session = device->session;
	if (buffer->created_mapped != 0) {
		error = session->backend->write(session->native, buffer, offset, bytes, size);
	} else {
		error = session->backend->store(session->native, buffer, offset, size, bytes);
	}

	if (error != 0)
		webgpu_report_failure(device, error, "the buffer cannot be written");
}
