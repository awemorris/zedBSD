/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * createComputePipeline, createComputePipelineAsync and getBindGroupLayout.
 *
 * The workgroup limits are checked against what the translation counted, after
 * the page's constants are applied, and before the backend sees anything: the
 * constants can set the workgroup size and the length of workgroup arrays.
 */

#include "webgpu/pipeline.h"

#include "webgpu/backend.h"
#include "webgpu/session.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int webgpu_compute_pipeline_make(struct webgpu_device *device, struct webgpu_compute_pipeline *pipeline, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *descriptor, char *text, size_t room, const char **why);
static int webgpu_compute_pipeline_check(struct webgpu_device *device, struct webgpu_compute_pipeline *pipeline, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *descriptor, char *text, size_t room);
static int webgpu_compute_limits_check(const struct webgpu_device *device, const struct wgsl_emitted *emitted, char *text, size_t room);
static int webgpu_compute_requirements(struct webgpu_compute_pipeline *pipeline);
static void webgpu_compute_pipeline_finish(struct webgpu_compute_pipeline *pipeline, int error, const char *text, const char *why, uint64_t promise);

/*
 * createComputePipeline: checks the stage, translates it and has the backend
 * make it.  With promise 0 an error goes to the device's error scopes;
 * otherwise (createComputePipelineAsync) it goes into the PIPELINE reply that
 * answers the promise.
 */
void
webgpu_compute_pipeline_create(
	struct webgpu_device *device,
	struct webgpu_compute_pipeline *pipeline,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *stage,
	const char *label,
	uint64_t promise)
{
	char text[WEBGPU_ERROR_ROOM];
	const char *why;
	int error;

	assert(pipeline->object.kind == WEBGPU_KIND_COMPUTE_PIPELINE);

	/* The pipeline holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&pipeline->object, device, label);

	/* A lost device makes only invalid objects. */
	error = 0;
	why = "";
	text[0] = '\0';
	if (device->lost != 0) {
		pipeline->object.invalid = 1;
	} else {
		error = webgpu_compute_pipeline_make(device, pipeline, layout, stage, text, sizeof(text), &why);
	}

	/* The error, if any, goes to the scopes or the promise. */
	webgpu_compute_pipeline_finish(pipeline, error, text, why, promise);
}

/*
 * Releases what a compute pipeline owns at its last hold.
 */
void
webgpu_compute_pipeline_free(
	struct webgpu_object *object)
{
	struct webgpu_compute_pipeline *pipeline;

	/* The object is the first member of its pipeline. */
	pipeline = (struct webgpu_compute_pipeline *)object;
	free(pipeline->requirements);
	if (pipeline->form != NULL)
		webgpu_form_drop(object->device, pipeline->form);
	webgpu_stage_release(&pipeline->stage);
	if (pipeline->layout != NULL)
		webgpu_object_release(&pipeline->layout->object);
}

/*
 * getBindGroupLayout: fills the page's zeroed group layout with a copy of the
 * pipeline's one at index, or an empty one where it has none.
 */
void
webgpu_pipeline_group_layout(
	struct webgpu_object *pipeline,
	uint32_t index,
	struct webgpu_group_layout *layout)
{
	struct webgpu_compute_pipeline *compute;
	struct webgpu_device *device;
	const struct webgpu_group_layout *source;
	const struct webgpu_layout_entry *entries;
	char text[WEBGPU_ERROR_ROOM];
	char name[WEBGPU_NAME_ROOM];
	uint64_t exclusive;
	uint32_t count;
	int usable;
	int error;

	assert(pipeline->kind == WEBGPU_KIND_COMPUTE_PIPELINE);
	compute = (struct webgpu_compute_pipeline *)pipeline;
	device = pipeline->device;

	/* The pipeline must be valid and the index a group the device has. */
	usable = webgpu_object_usable(pipeline, device);
	if (usable == 0 || index >= device->limits.max_bind_groups) {
		webgpu_object_begin(&layout->object, device, NULL);
		layout->object.invalid = 1;
		webgpu_object_name(pipeline, name, sizeof(name));
		webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s: there is no bind group layout %u: the pipeline is invalid or the index is not below maxBindGroups", name, (unsigned int)index);
		return;
	}

	/* The layout of the group, or an empty one of the same owner. */
	source = NULL;
	if (index < compute->layout->count)
		source = compute->layout->groups[index];

	entries = NULL;
	count = 0;
	exclusive = 0;
	if (compute->automatic != 0)
		exclusive = pipeline->id;

	if (source != NULL) {
		entries = source->entries;
		count = source->count;
		exclusive = source->exclusive;
	}

	/* A copy, which is group-equivalent to the one the pipeline uses. */
	error = webgpu_group_layout_make(device, layout, entries, count, exclusive, text, sizeof(text));
	if (error == ENOMEM) {
		webgpu_report_failure(device, ENOMEM, "out of memory");
	} else if (error != 0) {
		webgpu_report(device, WEBGPU_ERROR_VALIDATION, "%s", text);
	}
}

/* The stages of creation: the checks, the translation, the limits and the backend. */
static int
webgpu_compute_pipeline_make(
	struct webgpu_device *device,
	struct webgpu_compute_pipeline *pipeline,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *descriptor,
	char *text,
	size_t room,
	const char **why)
{
	struct webgpu_session *session;
	int error;

	session = device->session;

	/* The layout and the stage. */
	error = webgpu_compute_pipeline_check(device, pipeline, layout, descriptor, text, room);
	if (error != 0)
		return error;

	/* The shape of its descriptors, which numbers the stage's bindings. */
	error = webgpu_form_make(device, pipeline->layout, &pipeline->stage, 1U, &pipeline->form);
	if (error != 0)
		return error;

	/* The SPIR-V of the entry point with the page's constants. */
	error = webgpu_stage_translate(&pipeline->stage, 0, why);
	if (error == EINVAL)
		snprintf(text, room, "%s", *why);

	if (error != 0)
		return error;

	/* The workgroup limits, by what the translation counted. */
	error = webgpu_compute_limits_check(device, &pipeline->stage.emitted, text, room);
	if (error != 0)
		return error;

	/* What a dispatch must check of its buffer bindings. */
	error = webgpu_compute_requirements(pipeline);
	if (error != 0)
		return error;

	/* What the GPU needs of it. */
	error = session->backend->make(session->native, &pipeline->object, why);
	if (error != 0)
		return error;

	/* The words are not needed again, and the module may go. */
	free(pipeline->stage.emitted.words);
	pipeline->stage.emitted.words = NULL;
	pipeline->stage.emitted.count = 0;
	wb_vector_release(&pipeline->stage.settings);
	pipeline->stage.entry = NULL;
	pipeline->stage.validated = NULL;

	/* Succeeded: the pipeline can be used. */
	return 0;
}

/* The layout of the page or the default one, and the stage against it. */
static int
webgpu_compute_pipeline_check(
	struct webgpu_device *device,
	struct webgpu_compute_pipeline *pipeline,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *descriptor,
	char *text,
	size_t room)
{
	const uint32_t visibility = WEBGPU_STAGE_COMPUTE;
	struct webgpu_pipeline_layout *made;
	int usable;
	int error;

	/* A layout of the page must be usable. */
	if (layout != NULL) {
		usable = webgpu_object_usable(&layout->object, device);
		if (usable == 0) {
			snprintf(text, room, "the pipeline layout is invalid or of another device");
			return EINVAL;
		}
	}

	/* The compute stage. */
	error = webgpu_stage_check(device, WEBGPU_STAGE_COMPUTE, descriptor, layout, &pipeline->stage, text, room);
	if (error != 0)
		return error;

	/* The page's layout is kept with a hold of the pipeline's. */
	if (layout != NULL) {
		webgpu_object_hold(&layout->object);
		pipeline->layout = layout;
		return 0;
	}

	/* "auto": the default layout of the stage, which the stage is then checked against. */
	error = webgpu_layout_default(device, pipeline->object.id, &pipeline->stage, &visibility, 1, &made, text, room);
	if (error != 0)
		return error;

	pipeline->layout = made;
	pipeline->automatic = 1;
	error = webgpu_stage_layout_check(&pipeline->stage, WEBGPU_STAGE_COMPUTE, made, text, room);
	if (error != 0)
		return error;

	/* Succeeded: the layout serves the stage. */
	return 0;
}

/* Lists the buffer bindings the shader uses whose layout sets no minimum size: 0, or ENOMEM. */
static int
webgpu_compute_requirements(
	struct webgpu_compute_pipeline *pipeline)
{
	const struct webgpu_group_layout *group;
	const struct webgpu_layout_entry *entry;
	const struct webgpu_need *need;
	struct webgpu_requirement *requirements;
	uint32_t count;
	size_t index;

	/* The needs are never more than the list could hold. */
	if (pipeline->stage.needs.count == 0)
		return 0;

	requirements = calloc(pipeline->stage.needs.count, sizeof(*requirements));
	if (requirements == NULL)
		return ENOMEM;

	/* The needs are by group and binding, as the entries of a layout are. */
	count = 0;
	for (index = 0; index < pipeline->stage.needs.count; index++) {
		need = wb_vector_at(&pipeline->stage.needs, index);
		group = pipeline->layout->groups[need->group];
		entry = webgpu_layout_find(group, need->binding);
		if ((entry->kind != WEBGPU_BINDING_UNIFORM &&
		     entry->kind != WEBGPU_BINDING_STORAGE &&
		     entry->kind != WEBGPU_BINDING_STORAGE_READ) || entry->least != 0)
			continue;

		requirements[count].group = need->group;
		requirements[count].place = (uint32_t)(entry - group->entries);
		requirements[count].least = need->least;
		count++;
	}

	pipeline->requirements = requirements;
	pipeline->requirement_count = count;

	/* Succeeded: the list is the pipeline's. */
	return 0;
}

/* The workgroup's memory, its sizes and its invocations against the device's limits. */
static int
webgpu_compute_limits_check(
	const struct webgpu_device *device,
	const struct wgsl_emitted *emitted,
	char *text,
	size_t room)
{
	uint32_t most[3];
	uint64_t invocations;
	uint32_t axis;

	/* The memory the workgroup variables take. */
	if (emitted->shared > device->limits.max_compute_workgroup_storage_size) {
		snprintf(text, room, "the workgroup variables take more than maxComputeWorkgroupStorageSize");
		return EINVAL;
	}

	/* Each side first: the sides of a page can be large enough for their product to overflow. */
	most[0] = device->limits.max_compute_workgroup_size_x;
	most[1] = device->limits.max_compute_workgroup_size_y;
	most[2] = device->limits.max_compute_workgroup_size_z;
	for (axis = 0; axis < 3U; axis++) {
		if (emitted->size[axis] > most[axis]) {
			snprintf(text, room, "the workgroup size is larger than maxComputeWorkgroupSize%c allows", (int)"XYZ"[axis]);
			return EINVAL;
		}
	}

	/* The sides are within the limits, so the product of 64 bits cannot overflow. */
	invocations = (uint64_t)emitted->size[0] * emitted->size[1] * emitted->size[2];
	if (invocations > device->limits.max_compute_invocations_per_workgroup) {
		snprintf(text, room, "the workgroup has more than maxComputeInvocationsPerWorkgroup invocations");
		return EINVAL;
	}

	/* Succeeded: the workgroup fits the device. */
	return 0;
}

/* Gives the error of a creation to the scopes or the promise, and marks a failed pipeline invalid. */
static void
webgpu_compute_pipeline_finish(
	struct webgpu_compute_pipeline *pipeline,
	int error,
	const char *text,
	const char *why,
	uint64_t promise)
{
	struct webgpu_device *device;
	struct webgpu_reply reply;
	enum webgpu_error type;
	const char *message;
	char name[WEBGPU_NAME_ROOM];
	char full[WEBGPU_ERROR_ROOM + WEBGPU_NAME_ROOM];

	device = pipeline->object.device;

	/* A GPU that is gone loses the session, after which there is no error to tell. */
	if (error != 0)
		pipeline->object.invalid = 1;

	if (error != 0 && error != EINVAL && error != ENOTSUP && error != ENOMEM) {
		webgpu_session_lose(device->session, "the GPU was lost");
		error = 0;
	}

	/* A page's mistake is a validation error, what cannot be done an internal one. */
	type = WEBGPU_ERROR_NONE;
	message = "";
	if (error == EINVAL) {
		type = WEBGPU_ERROR_VALIDATION;
		message = text;
	} else if (error == ENOTSUP) {
		type = WEBGPU_ERROR_INTERNAL;
		message = why;
	} else if (error == ENOMEM) {
		type = WEBGPU_ERROR_INTERNAL;
		message = "out of memory";
	}

	full[0] = '\0';
	if (type != WEBGPU_ERROR_NONE) {
		webgpu_object_name(&pipeline->object, name, sizeof(name));
		snprintf(full, sizeof(full), "%s: %s", name, message);
	}

	/* createComputePipeline tells the device. */
	if (promise == 0) {
		if (type != WEBGPU_ERROR_NONE)
			webgpu_report(device, type, "%s", full);

		return;
	}

	/* createComputePipelineAsync answers its promise; a lost device rejects nothing. */
	if (device->lost != 0)
		type = WEBGPU_ERROR_NONE;

	memset(&reply, 0, sizeof(reply));
	reply.kind = WEBGPU_REPLY_PIPELINE;
	reply.error = type;
	reply.token = promise;
	if (type != WEBGPU_ERROR_NONE)
		reply.text = webgpu_text_copy(full, WEBGPU_ERROR_ROOM - 1U);

	webgpu_session_reply(device->session, &reply);
}
