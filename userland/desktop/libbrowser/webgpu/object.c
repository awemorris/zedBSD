/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The life of the objects of WebGPU's device timeline: the table of the kinds,
 * the holds, the labels, and whether an object can be used with a device.
 */

#include "webgpu/object.h"

#include "webgpu/backend.h"
#include "webgpu/binder.h"
#include "webgpu/buffer.h"
#include "webgpu/device.h"
#include "webgpu/draw.h"
#include "webgpu/encoder.h"
#include "webgpu/group.h"
#include "webgpu/layout-object.h"
#include "webgpu/module.h"
#include "webgpu/pipeline.h"
#include "webgpu/render-pass.h"
#include "webgpu/sampler.h"
#include "webgpu/session.h"
#include "webgpu/texture-object.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * One kind of object: how large its struct is, what releases the holds it has
 * on other objects when its last hold goes, and what a message calls it.  The
 * instances are the rows of a constant table.
 */
struct webgpu_object_kind {
	size_t size;			/* 0 while the kind has no struct */
	void (*free)(struct webgpu_object *object);
	const char *name;
};

/*
 * The kinds in the order of enum webgpu_kind.  The table is constant; a row
 * with no size is a kind that cannot be made.
 */
static const struct webgpu_object_kind webgpu_object_kinds[WEBGPU_KIND_COUNT] = {
	{sizeof(struct webgpu_device), webgpu_device_free, "Device"},
	{sizeof(struct webgpu_buffer), webgpu_buffer_free, "Buffer"},
	{sizeof(struct webgpu_texture), webgpu_texture_free, "Texture"},
	{sizeof(struct webgpu_view), webgpu_view_free, "TextureView"},
	{sizeof(struct webgpu_sampler), NULL, "Sampler"},
	{sizeof(struct webgpu_query_set), NULL, "QuerySet"},
	{sizeof(struct webgpu_group_layout), webgpu_group_layout_free, "BindGroupLayout"},
	{sizeof(struct webgpu_pipeline_layout), webgpu_pipeline_layout_free, "PipelineLayout"},
	{sizeof(struct webgpu_group), webgpu_group_free, "BindGroup"},
	{sizeof(struct webgpu_module), webgpu_module_free, "ShaderModule"},
	{sizeof(struct webgpu_compute_pipeline), webgpu_compute_pipeline_free, "ComputePipeline"},
	{sizeof(struct webgpu_render_pipeline), webgpu_render_pipeline_free, "RenderPipeline"},
	{sizeof(struct webgpu_encoder), webgpu_encoder_free, "CommandEncoder"},
	{sizeof(struct webgpu_compute_pass), webgpu_compute_pass_free, "ComputePassEncoder"},
	{sizeof(struct webgpu_render_pass), webgpu_render_pass_free, "RenderPassEncoder"},
	{sizeof(struct webgpu_commands), webgpu_commands_free, "CommandBuffer"},
	{sizeof(struct webgpu_bundle_encoder), webgpu_bundle_encoder_free, "RenderBundleEncoder"},
	{sizeof(struct webgpu_bundle), webgpu_bundle_free, "RenderBundle"}
};

static struct webgpu_session *webgpu_object_session(struct webgpu_object *object);
static int webgpu_object_resource(const struct webgpu_object *object);
static void webgpu_object_list(struct webgpu_object *object);
static void webgpu_object_unlist(struct webgpu_object *object);

/*
 * Makes a zeroed object of a kind with one hold, the page's; NULL without
 * memory or for a kind that has no struct.  Any thread may call it.
 */
struct webgpu_object *
webgpu_object_make(
	enum webgpu_kind kind)
{
	struct webgpu_object *object;
	size_t size;

	/* Refuses a kind that cannot be made. */
	if (kind >= WEBGPU_KIND_COUNT)
		return NULL;

	size = webgpu_object_kinds[kind].size;
	if (size == 0)
		return NULL;

	/* Allocates the whole struct of the kind, zeroed. */
	object = calloc(1, size);
	if (object == NULL)
		return NULL;

	object->kind = kind;
	object->holds = 1;

	/* Succeeded: the caller has the one hold. */
	return object;
}

/*
 * Sets up an object a device makes: it holds the device, takes the next number
 * of the session and keeps a copy of the label.  A device is set up by
 * webgpu_device_open instead, since it cannot hold itself.
 */
void
webgpu_object_begin(
	struct webgpu_object *object,
	struct webgpu_device *device,
	const char *label)
{
	assert(object != NULL);
	assert(device != NULL);
	assert(device->session != NULL);

	/* The object keeps its device alive until it is freed. */
	object->device = device;
	webgpu_object_hold(&device->object);

	/* A number no other object of the session has had. */
	device->session->next_id++;
	object->id = device->session->next_id;

	/* The label the page gave. */
	webgpu_object_label(object, label);

	/* destroy() of the device finds what has memory on the GPU by this list. */
	webgpu_object_list(object);
}

/*
 * Takes one more hold of an object.
 */
void
webgpu_object_hold(
	struct webgpu_object *object)
{
	assert(object->holds > 0);

	/* The holder keeps the object until it releases it. */
	object->holds++;
}

/*
 * Gives up one hold.  The last one releases the holds the object has, lets the
 * backend free what it made for it, and frees the object.
 */
void
webgpu_object_release(
	struct webgpu_object *object)
{
	const struct webgpu_object_kind *kind;
	struct webgpu_session *session;
	struct webgpu_device *device;

	assert(object->holds > 0);

	/* Other holders remain. */
	object->holds--;
	if (object->holds != 0)
		return;

	/* An object that goes is no longer one of its device's. */
	webgpu_object_unlist(object);

	/* The holds the object has on others, as its kind has them. */
	kind = &webgpu_object_kinds[object->kind];
	if (kind->free != NULL)
		kind->free(object);

	/* What the backend made for it; a handle that was never set up has no session. */
	session = webgpu_object_session(object);
	if (session != NULL)
		session->backend->release(session->native, object);

	/* The device goes last, since the release above needed its session. */
	device = object->device;
	free(object->label);
	free(object);

	/* Gives up the hold on the device. */
	if (device != NULL)
		webgpu_object_release(&device->object);
}

/*
 * Tells whether an object a device made can be used with a device: it is valid,
 * it belongs to that device and the device is not lost.  A destroyed object is
 * still usable in this sense; what refuses it is the state of its own kind.
 */
int
webgpu_object_usable(
	const struct webgpu_object *object,
	const struct webgpu_device *device)
{
	/* An invalid object never becomes valid again. */
	if (object->invalid != 0)
		return 0;

	/* An object of another device cannot be used here. */
	if (object->device != device)
		return 0;

	/* Losing a device makes every object of it unusable. */
	if (device->lost != 0)
		return 0;

	/* Succeeded: the object can be used. */
	return 1;
}

/*
 * Replaces the label of an object with a copy of at most WEBGPU_LABEL_MOST
 * bytes, cut between characters.  Without memory the object has no label.
 */
void
webgpu_object_label(
	struct webgpu_object *object,
	const char *label)
{
	/* Drops the old label. */
	free(object->label);
	object->label = NULL;

	/* An object with no label or an empty one keeps none. */
	if (label == NULL || label[0] == '\0')
		return;

	/* Keeps a copy; a failure only leaves the object without a label. */
	object->label = webgpu_text_copy(label, WEBGPU_LABEL_MOST);
}

/*
 * Writes what a message calls an object: its kind, with its label if it has one.
 */
void
webgpu_object_name(
	const struct webgpu_object *object,
	char *text,
	size_t room)
{
	const char *kind;

	/* The name of the kind, from its row. */
	kind = webgpu_object_kinds[object->kind].name;

	/* An object with no label is only its kind. */
	if (object->label == NULL) {
		snprintf(text, room, "[%s]", kind);
		return;
	}

	/* A labelled one shows its label too. */
	snprintf(text, room, "[%s \"%s\"]", kind, object->label);
}

/*
 * Copies at most most bytes of a UTF-8 string into new memory, ending before a
 * character that does not fit whole; NULL without memory.
 */
char *
webgpu_text_copy(
	const char *text,
	size_t most)
{
	char *copy;
	size_t length;

	/* How much of the string is kept. */
	length = strlen(text);
	if (length > most) {
		length = most;

		/* A continuation byte at the cut belongs to a character that began before it. */
		while (length > 0 && ((unsigned char)text[length] & 0xc0U) == 0x80U)
			length--;
	}

	/* Makes the copy and ends it. */
	copy = malloc(length + 1U);
	if (copy == NULL)
		return NULL;

	memcpy(copy, text, length);
	copy[length] = '\0';

	/* Succeeded: the caller owns the copy. */
	return copy;
}

/* Tells whether an object of a kind has memory of its own on the GPU, which destroy() gives back. */
static int
webgpu_object_resource(
	const struct webgpu_object *object)
{
	/* The kinds that destroy() ends. */
	if (object->kind == WEBGPU_KIND_BUFFER)
		return 1;
	if (object->kind == WEBGPU_KIND_TEXTURE)
		return 1;
	if (object->kind == WEBGPU_KIND_QUERY_SET)
		return 1;

	/* The rest hold none of their own. */
	return 0;
}

/* Puts a buffer, texture or query set that a device has set up first on the device's list. */
static void
webgpu_object_list(
	struct webgpu_object *object)
{
	struct webgpu_device *device;
	int resource;

	/* Only what destroy() ends is listed. */
	resource = webgpu_object_resource(object);
	if (!resource)
		return;

	/* First on the list. */
	device = object->device;
	object->resource_next = device->resources;
	object->resource_previous = NULL;
	if (device->resources != NULL)
		device->resources->resource_previous = object;
	device->resources = object;
}

/* Takes an object off its device's list; one that was never listed does nothing. */
static void
webgpu_object_unlist(
	struct webgpu_object *object)
{
	int resource;

	/* A handle never set up has no device and is on no list. */
	resource = webgpu_object_resource(object);
	if (!resource || object->device == NULL)
		return;

	/* Its neighbors, or the device, close over it. */
	if (object->resource_previous != NULL) {
		object->resource_previous->resource_next = object->resource_next;
	} else {
		object->device->resources = object->resource_next;
	}
	if (object->resource_next != NULL)
		object->resource_next->resource_previous = object->resource_previous;
}

/* Finds the session of an object: a device has its own, the rest their device's; NULL for a handle never set up. */
static struct webgpu_session *
webgpu_object_session(
	struct webgpu_object *object)
{
	struct webgpu_device *device;

	/* A device knows its session itself. */
	if (object->kind == WEBGPU_KIND_DEVICE) {
		device = (struct webgpu_device *)object;
		return device->session;
	}

	/* An object that was never set up has no device. */
	if (object->device == NULL)
		return NULL;

	/* The session of the device that made it. */
	return object->device->session;
}
