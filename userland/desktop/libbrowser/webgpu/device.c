/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Opening a WebGPU device from the adapter of a session, with the features and
 * limits the page asks for, and losing it.
 */

#include "webgpu/device.h"

#include "webgpu/buffer.h"
#include "webgpu/format.h"
#include "webgpu/sampler.h"
#include "webgpu/session.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int webgpu_device_limits(const struct webgpu_session *session, const struct webgpu_device_descriptor *descriptor, struct webgpu_limits *limits, char *text, size_t room);
static int webgpu_device_alignment_too_wide(const char *name, size_t length, uint64_t value);
static void webgpu_device_stages(struct webgpu_limits *limits, uint32_t features);
static void webgpu_device_refuse(struct webgpu_session *session, uint64_t promise, enum webgpu_error error, const char *text);
static uint32_t webgpu_device_larger(uint32_t first, uint32_t second);
static void webgpu_device_destroy_resources(struct webgpu_device *device);

/*
 * Opens the device of a handle the page made, and answers its promise with a
 * DEVICE reply.
 *
 * The reply has an error of VALIDATION when a feature is not the adapter's, of
 * INTERNAL when a limit cannot be given, and of MEMORY when the session has too
 * many devices or there is no memory.  A refused handle keeps no number, is
 * lost from the start and only has to be released.  A device opened on a lost
 * session is answered and then lost at once.
 */
void
webgpu_device_open(
	struct webgpu_session *session,
	struct webgpu_device *device,
	uint64_t token,
	uint64_t promise,
	const struct webgpu_device_descriptor *descriptor)
{
	struct webgpu_capabilities *capabilities;
	struct webgpu_limits limits;
	struct webgpu_reply reply;
	char text[WEBGPU_ERROR_ROOM];
	uint32_t features;
	int error;

	assert(device->object.kind == WEBGPU_KIND_DEVICE);

	/* The handle is this session's, and lost until everything below has succeeded. */
	device->session = session;
	device->token = token;
	device->lost = 1;
	device->object.invalid = 1;
	wb_vector_init(&device->scopes, sizeof(struct webgpu_error_scope));
	wb_vector_init(&device->forms, sizeof(struct webgpu_form *));

	/* The adapter must have every feature that is asked for. */
	if ((descriptor->features & ~session->features) != 0) {
		webgpu_device_refuse(session, promise, WEBGPU_ERROR_VALIDATION, "a required feature is not supported by the adapter");
		return;
	}

	/* A core adapter's devices have the core features without asking. */
	features = descriptor->features;
	if (descriptor->compatibility == 0)
		features |= WEBGPU_FEATURE_CORE;

	/* The limits start from the defaults and take each request that is better. */
	error = webgpu_device_limits(session, descriptor, &limits, text, sizeof(text));
	if (error != 0) {
		webgpu_device_refuse(session, promise, WEBGPU_ERROR_INTERNAL, text);
		return;
	}

	/* The stage limits have to agree with each other. */
	webgpu_device_stages(&limits, features);

	/* A session holds only so many devices; a lost session takes none. */
	if (session->lost == 0 && session->devices.count >= WEBGPU_DEVICES_MOST) {
		webgpu_device_refuse(session, promise, WEBGPU_ERROR_MEMORY, "too many devices are open");
		return;
	}

	/* What the reply tells the page about the device. */
	capabilities = malloc(sizeof(*capabilities));
	if (capabilities == NULL) {
		webgpu_device_refuse(session, promise, WEBGPU_ERROR_MEMORY, "out of memory");
		return;
	}

	capabilities->features = features;
	capabilities->limits = limits;

	/* Lists the device, so that the loss of the session reaches it. */
	if (session->lost == 0) {
		error = wb_vector_push(&session->devices, &device);
		if (error != 0) {
			free(capabilities);
			webgpu_device_refuse(session, promise, WEBGPU_ERROR_MEMORY, "out of memory");
			return;
		}
	}

	/* The device is open. */
	session->next_id++;
	device->object.id = session->next_id;
	device->object.invalid = 0;
	device->lost = 0;
	device->features = features;
	device->limits = limits;
	webgpu_object_label(&device->object, descriptor->label);

	/* Answers the promise with what the device can do. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_DEVICE;
	reply.token = promise;
	reply.data = capabilities;
	reply.size = sizeof(*capabilities);
	webgpu_session_reply(session, &reply);

	/* A lost session cannot give a device that works. */
	if (session->lost != 0)
		webgpu_device_lose(device, 0, "the GPU was lost");
}

/*
 * Loses a device: it is invalid from now on, its scopes go, and the page is
 * told once.  destroyed tells a destroy() of the page from any other loss, and
 * then the device's buffers, textures and query sets are destroyed too, so
 * that their GPU memory comes back before the page lets them go.
 */
void
webgpu_device_lose(
	struct webgpu_device *device,
	int destroyed,
	const char *text)
{
	struct webgpu_session *session;
	struct webgpu_reply reply;

	/* The session no longer loses it with the others. */
	session = device->session;
	webgpu_session_forget(session, device);

	/* A device is lost once; a destroy() of one lost before still gives its memory back. */
	if (device->lost != 0) {
		if (destroyed != 0)
			webgpu_device_destroy_resources(device);
		return;
	}

	device->lost = 1;
	device->object.invalid = 1;
	if (destroyed != 0)
		device->object.destroyed = 1;

	/* No error can be observed any more. */
	webgpu_errors_release(device);

	/* Tells the page; a message that cannot be copied is left out. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_LOST;
	reply.token = device->token;
	if (destroyed != 0)
		reply.state = 1;
	reply.text = webgpu_text_copy(text, WEBGPU_ERROR_ROOM - 1U);
	webgpu_session_reply(session, &reply);

	/*
	 * What waited for the device is over, which may give up its last hold,
	 * so it is held here.  The waits are answered first: destroying a
	 * buffer drops its pending map without an answer.
	 */
	webgpu_object_hold(&device->object);
	webgpu_session_waits_lost(session, device);
	if (destroyed != 0)
		webgpu_device_destroy_resources(device);
	webgpu_object_release(&device->object);
}

/*
 * Releases what a device owns at its last hold.
 */
void
webgpu_device_free(
	struct webgpu_object *object)
{
	struct webgpu_device *device;

	/* The object is the first member of its device. */
	device = (struct webgpu_device *)object;

	/* A handle that was never opened has no session and no scopes. */
	if (device->session == NULL)
		return;

	/* A released device is no longer lost with its session. */
	webgpu_session_forget(device->session, device);

	/* The scopes still pushed. */
	webgpu_errors_release(device);
	wb_vector_release(&device->scopes);

	/* Every pipeline is gone, and with it its shape. */
	wb_vector_release(&device->forms);
}

/* Destroys every buffer, texture and query set of a device, as the destroy() of each would. */
static void
webgpu_device_destroy_resources(
	struct webgpu_device *device)
{
	struct webgpu_object *object;

	/* Destroying one gives up no hold, so none leaves the list meanwhile. */
	for (object = device->resources; object != NULL; object = object->resource_next) {
		/* By the kind of the object. */
		switch (object->kind) {
		case WEBGPU_KIND_BUFFER:
			webgpu_buffer_destroy((struct webgpu_buffer *)object);
			break;
		case WEBGPU_KIND_TEXTURE:
			webgpu_texture_destroy((struct webgpu_texture *)object);
			break;
		case WEBGPU_KIND_QUERY_SET:
			webgpu_query_set_destroy((struct webgpu_query_set *)object);
			break;
		default:
			break;
		}
	}
}

/* Makes the limits of the device from the defaults and the requests; EINVAL with a text when one cannot be given. */
static int
webgpu_device_limits(
	const struct webgpu_session *session,
	const struct webgpu_device_descriptor *descriptor,
	struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	const struct webgpu_limit_request *request;
	const char *name;
	uint32_t index;
	int too_wide;
	int error;

	/* The defaults of the adapter's level. */
	webgpu_limits_default(descriptor->compatibility, limits);

	/* Applies the requests one by one. */
	for (index = 0; index < descriptor->limit_count; index++) {
		request = &descriptor->limits[index];
		name = descriptor->text + request->name;

		/* An alignment is a 32-bit number. */
		too_wide = webgpu_device_alignment_too_wide(name, request->length, request->value);
		if (too_wide != 0) {
			snprintf(text, room, "an alignment limit must be smaller than 2^32");
			return EINVAL;
		}

		/* Takes the request if it is one the adapter can give. */
		error = webgpu_limit_request(&session->limits, name, request->length, request->value, limits, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the limits are those of the device. */
	return 0;
}

/* Tells whether a request is for an alignment and does not fit in 32 bits. */
static int
webgpu_device_alignment_too_wide(
	const char *name,
	size_t length,
	uint64_t value)
{
	const struct webgpu_limit_info *info;
	size_t expected;
	uint32_t index;
	int differs;

	/* A value that fits is judged with the other rules. */
	if (value <= UINT32_MAX)
		return 0;

	/* Looks for an alignment limit of the name. */
	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++) {
		info = webgpu_limit_info(index);
		if (info->alignment == 0)
			continue;

		expected = strlen(info->name);
		if (expected != length)
			continue;

		differs = memcmp(info->name, name, length);
		if (differs == 0)
			return 1;
	}

	/* The request is for another limit. */
	return 0;
}

/* Makes the limits of storage resources per stage agree, as a new device has them. */
static void
webgpu_device_stages(
	struct webgpu_limits *limits,
	uint32_t features)
{
	uint32_t buffers;
	uint32_t textures;

	/* The limit for any stage is no smaller than that of either stage. */
	buffers = webgpu_device_larger(limits->max_storage_buffers_per_shader_stage, limits->max_storage_buffers_in_vertex_stage);
	buffers = webgpu_device_larger(buffers, limits->max_storage_buffers_in_fragment_stage);
	limits->max_storage_buffers_per_shader_stage = buffers;

	textures = webgpu_device_larger(limits->max_storage_textures_per_shader_stage, limits->max_storage_textures_in_vertex_stage);
	textures = webgpu_device_larger(textures, limits->max_storage_textures_in_fragment_stage);
	limits->max_storage_textures_per_shader_stage = textures;

	/* A core device has the same limit in every stage. */
	if ((features & WEBGPU_FEATURE_CORE) != 0) {
		limits->max_storage_buffers_in_vertex_stage = buffers;
		limits->max_storage_buffers_in_fragment_stage = buffers;
		limits->max_storage_textures_in_vertex_stage = textures;
		limits->max_storage_textures_in_fragment_stage = textures;
	}
}

/* Answers a requestDevice with an error. */
static void
webgpu_device_refuse(
	struct webgpu_session *session,
	uint64_t promise,
	enum webgpu_error error,
	const char *text)
{
	struct webgpu_reply reply;

	/* A message that cannot be copied is left out. */
	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_DEVICE;
	reply.error = error;
	reply.token = promise;
	reply.text = webgpu_text_copy(text, WEBGPU_ERROR_ROOM - 1U);
	webgpu_session_reply(session, &reply);
}

/* Reports the larger of two numbers. */
static uint32_t
webgpu_device_larger(
	uint32_t first,
	uint32_t second)
{
	/* The first is at least as large. */
	if (first >= second)
		return first;

	/* The second is larger. */
	return second;
}
