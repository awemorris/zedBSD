/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * createRenderPipeline and createRenderPipelineAsync, by the rules of WebGPU's
 * "validating GPURenderPipelineDescriptor": the state of the primitives and
 * the multisampling, the two stages, the vertex buffers (vertex.c), the
 * attachments (target.c), the values passed from the vertex to the fragment
 * stage, and the layout; then the translation and the backend.
 */

#include "webgpu/pipeline.h"

#include "webgpu/backend.h"
#include "webgpu/format.h"
#include "webgpu/session.h"
#include "wgsl/type.h"
#include "wgsl/validate.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The copy of a descriptor a pipeline keeps, its attributes after its buffers. */
struct webgpu_render_kept {
	struct webgpu_render_descriptor descriptor;
	struct webgpu_vertex_buffer buffers[];
};

static int webgpu_render_make(struct webgpu_device *device, struct webgpu_render_pipeline *pipeline, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *vertex, const struct webgpu_stage_descriptor *fragment, const struct webgpu_render_descriptor *descriptor, char *text, size_t room, const char **why);
static int webgpu_render_check(struct webgpu_device *device, struct webgpu_render_pipeline *pipeline, struct webgpu_pipeline_layout *layout, const struct webgpu_stage_descriptor *vertex, const struct webgpu_stage_descriptor *fragment, const struct webgpu_render_descriptor *descriptor, char *text, size_t room);
static int webgpu_render_state_check(const struct webgpu_render_descriptor *descriptor, char *text, size_t room);
static int webgpu_render_outputs_check(const struct webgpu_device *device, const struct webgpu_render_pipeline *pipeline, const struct webgpu_render_descriptor *descriptor, char *text, size_t room);
static int webgpu_render_coverage_check(const struct webgpu_device *device, const struct webgpu_render_descriptor *descriptor, char *text, size_t room);
static int webgpu_render_stages_check(const struct webgpu_device *device, const struct webgpu_render_pipeline *pipeline, const struct webgpu_render_descriptor *descriptor, char *text, size_t room);
static int webgpu_render_between_check(const struct webgpu_device *device, const struct webgpu_render_pipeline *pipeline, const struct webgpu_render_descriptor *descriptor, const struct wb_vector *outputs, const struct wb_vector *inputs, char *text, size_t room);
static int webgpu_render_input_match(const struct webgpu_render_pipeline *pipeline, const struct wgsl_io *input, const struct wb_vector *outputs, char *text, size_t room);
static int webgpu_render_interpolation_check(const struct webgpu_device *device, const struct wgsl_io *value, char *text, size_t room);
static int webgpu_render_layout(struct webgpu_device *device, struct webgpu_render_pipeline *pipeline, struct webgpu_pipeline_layout *layout, uint32_t stages, char *text, size_t room);
static int webgpu_render_translate(struct webgpu_render_pipeline *pipeline, const struct webgpu_render_descriptor *descriptor, char *text, size_t room, const char **why);
static void webgpu_render_writes(struct webgpu_render_pipeline *pipeline, const struct webgpu_render_descriptor *descriptor);
static int webgpu_render_face_writes(const struct webgpu_stencil_face *face);
static int webgpu_render_keep(struct webgpu_render_pipeline *pipeline, const struct webgpu_render_descriptor *descriptor);

/*
 * createRenderPipeline: checks the descriptor, translates its stages and has
 * the backend make it; fragment is NULL without a fragment stage.  With
 * promise 0 an error goes to the device's error scopes; otherwise
 * (createRenderPipelineAsync) it goes into the PIPELINE reply that answers the
 * promise.
 */
void
webgpu_render_pipeline_create(
	struct webgpu_device *device,
	struct webgpu_render_pipeline *pipeline,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *vertex,
	const struct webgpu_stage_descriptor *fragment,
	const struct webgpu_render_descriptor *descriptor,
	const char *label,
	uint64_t promise)
{
	char text[WEBGPU_ERROR_ROOM];
	const char *why;
	int error;

	assert(pipeline->object.kind == WEBGPU_KIND_RENDER_PIPELINE);
	assert((fragment != NULL) == (descriptor->fragment_given != 0U));

	/* The pipeline holds its device and has its number, even when it is refused. */
	webgpu_object_begin(&pipeline->object, device, label);

	/* A lost device makes only invalid objects. */
	error = 0;
	why = "";
	text[0] = '\0';
	if (device->lost != 0) {
		pipeline->object.invalid = 1;
	} else {
		error = webgpu_render_make(device, pipeline, layout, vertex, fragment, descriptor, text, sizeof(text), &why);
	}

	/* The error, if any, goes to the scopes or the promise. */
	webgpu_pipeline_finish(&pipeline->object, error, text, why, promise);
}

/*
 * Releases what a render pipeline owns at its last hold.
 */
void
webgpu_render_pipeline_free(
	struct webgpu_object *object)
{
	struct webgpu_render_pipeline *pipeline;

	/* The object is the first member of its pipeline, the descriptor the first of its copy. */
	pipeline = (struct webgpu_render_pipeline *)object;
	free(pipeline->requirements);
	free(pipeline->descriptor);
	if (pipeline->form != NULL)
		webgpu_form_drop(object->device, pipeline->form);
	webgpu_stage_release(&pipeline->stages[0]);
	webgpu_stage_release(&pipeline->stages[1]);
	if (pipeline->layout != NULL)
		webgpu_object_release(&pipeline->layout->object);
}

/* The stages of creation: the checks, the translation, what a draw needs and the backend. */
static int
webgpu_render_make(
	struct webgpu_device *device,
	struct webgpu_render_pipeline *pipeline,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *vertex,
	const struct webgpu_stage_descriptor *fragment,
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room,
	const char **why)
{
	struct webgpu_session *session;
	uint32_t stages;
	uint32_t index;
	int error;

	session = device->session;
	stages = 1;
	if (fragment != NULL)
		stages = 2;

	/* The descriptor, the stages and the layout. */
	error = webgpu_render_check(device, pipeline, layout, vertex, fragment, descriptor, text, room);
	if (error != 0)
		return error;

	/* The shape of its descriptors, which numbers the bindings of the stages. */
	error = webgpu_form_make(device, pipeline->layout, pipeline->stages, stages, &pipeline->form);
	if (error != 0)
		return error;

	/* The SPIR-V of the entry points with the page's constants. */
	error = webgpu_render_translate(pipeline, descriptor, text, room, why);
	if (error != 0)
		return error;

	/* What a draw must check of its buffer bindings. */
	error = webgpu_stage_requirements(pipeline->layout, pipeline->stages, stages, &pipeline->requirements, &pipeline->requirement_count);
	if (error != 0)
		return error;

	/* What a pass must have and what the pipeline writes of it. */
	webgpu_target_layout_make(descriptor, &pipeline->targets);
	webgpu_render_writes(pipeline, descriptor);
	error = webgpu_render_keep(pipeline, descriptor);
	if (error != 0)
		return error;

	/* What the GPU needs of it. */
	error = session->backend->make(session->native, &pipeline->object, why);
	if (error != 0)
		return error;

	/* The words are not needed again, and the modules may go. */
	for (index = 0; index < stages; index++) {
		free(pipeline->stages[index].emitted.words);
		pipeline->stages[index].emitted.words = NULL;
		pipeline->stages[index].emitted.count = 0;
		wb_vector_release(&pipeline->stages[index].settings);
		pipeline->stages[index].entry = NULL;
		pipeline->stages[index].validated = NULL;
	}

	/* Succeeded: the pipeline can be used. */
	return 0;
}

/* Every rule of the descriptor, in the order of the specification's steps. */
static int
webgpu_render_check(
	struct webgpu_device *device,
	struct webgpu_render_pipeline *pipeline,
	struct webgpu_pipeline_layout *layout,
	const struct webgpu_stage_descriptor *vertex,
	const struct webgpu_stage_descriptor *fragment,
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room)
{
	const struct webgpu_stage *made;
	uint32_t stages;
	uint32_t buffers;
	int usable;
	int error;

	/* The state that no shader is needed for. */
	error = webgpu_render_state_check(descriptor, text, room);
	if (error != 0)
		return error;

	/* A layout of the page must be usable. */
	if (layout != NULL) {
		usable = webgpu_object_usable(&layout->object, device);
		if (usable == 0) {
			snprintf(text, room, "the pipeline layout is invalid or of another device");
			return EINVAL;
		}
	}

	/* The vertex stage, and its buffers. */
	error = webgpu_stage_check(device, WEBGPU_STAGE_VERTEX, vertex, layout, &pipeline->stages[0], text, room);
	if (error != 0)
		return error;

	error = webgpu_vertex_check(device, descriptor->buffers, descriptor->buffer_count, descriptor->attributes, &pipeline->stages[0], text, room);
	if (error != 0)
		return error;

	/* The fragment stage, and what it draws into. */
	stages = 1;
	made = NULL;
	if (fragment != NULL) {
		error = webgpu_stage_check(device, WEBGPU_STAGE_FRAGMENT, fragment, layout, &pipeline->stages[1], text, room);
		if (error != 0)
			return error;

		stages = 2;
		made = &pipeline->stages[1];
	}

	error = webgpu_target_check(device, descriptor, made, text, room);
	if (error != 0)
		return error;

	error = webgpu_depth_check(device, descriptor, text, room);
	if (error != 0)
		return error;

	/* What the fragment stage gives against the state, and the values passed between the stages. */
	error = webgpu_render_outputs_check(device, pipeline, descriptor, text, room);
	if (error != 0)
		return error;

	error = webgpu_render_coverage_check(device, descriptor, text, room);
	if (error != 0)
		return error;

	error = webgpu_render_stages_check(device, pipeline, descriptor, text, room);
	if (error != 0)
		return error;

	/* The layout, and with it the number of the groups and vertex buffers together. */
	error = webgpu_render_layout(device, pipeline, layout, stages, text, room);
	if (error != 0)
		return error;

	buffers = webgpu_vertex_buffer_count(descriptor->buffers, descriptor->buffer_count);
	if ((uint64_t)pipeline->layout->count + buffers > device->limits.max_bind_groups_plus_vertex_buffers) {
		snprintf(text, room, "the bind groups and the vertex buffers are more than maxBindGroupsPlusVertexBuffers");
		return EINVAL;
	}

	/* Succeeded: the descriptor is valid. */
	return 0;
}

/* The primitives, the multisampling and that there is something to draw into. */
static int
webgpu_render_state_check(
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room)
{
	uint32_t index;
	int attached;

	/* An index format only for strips. */
	if (descriptor->strip_index != WEBGPU_INDEX_NONE &&
	    descriptor->topology != WEBGPU_TOPOLOGY_LINE_STRIP &&
	    descriptor->topology != WEBGPU_TOPOLOGY_TRIANGLE_STRIP) {
		snprintf(text, room, "stripIndexFormat is only for the strip topologies");
		return EINVAL;
	}

	if (descriptor->unclipped_depth != 0U) {
		snprintf(text, room, "unclippedDepth needs the depth-clip-control feature");
		return EINVAL;
	}

	if (descriptor->sample_count != 1U && descriptor->sample_count != 4U) {
		snprintf(text, room, "the multisample count is neither 1 nor 4");
		return EINVAL;
	}

	if (descriptor->alpha_to_coverage != 0U && descriptor->sample_count <= 1U) {
		snprintf(text, room, "alphaToCoverageEnabled needs a multisample count above 1");
		return EINVAL;
	}

	/* A color target that is not null, or depth and stencil. */
	attached = 0;
	if (descriptor->depth.format != WEBGPU_FORMAT_NONE)
		attached = 1;

	if (descriptor->fragment_given != 0U) {
		for (index = 0; index < descriptor->target_count && index < WEBGPU_COLOR_TARGETS_MOST; index++) {
			if (descriptor->targets[index].format != WEBGPU_FORMAT_NONE)
				attached = 1;
		}
	}

	if (attached == 0) {
		snprintf(text, room, "the pipeline has neither a color target nor depthStencil");
		return EINVAL;
	}

	/* Succeeded: the state is allowed. */
	return 0;
}

/* A fragment stage that writes frag_depth needs a depth; one that writes sample_mask has no alpha to coverage. */
static int
webgpu_render_outputs_check(
	const struct webgpu_device *device,
	const struct webgpu_render_pipeline *pipeline,
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	const struct wgsl_io *value;
	struct wb_vector values;
	uint32_t depth;
	size_t index;
	int compatibility;
	int error;

	/* Without a fragment stage nothing is written by one. */
	if (descriptor->fragment_given == 0U)
		return 0;

	/* What the state has: a compatibility device, a depth aspect. */
	compatibility = (device->features & WEBGPU_FEATURE_CORE) == 0U;
	depth = 0;
	if (descriptor->depth.format != WEBGPU_FORMAT_NONE) {
		info = webgpu_format_info((enum webgpu_format)descriptor->depth.format);
		depth = info->aspects & WEBGPU_ASPECT_DEPTH;
	}

	/* The outputs. */
	wb_vector_init(&values, sizeof(struct wgsl_io));
	error = wgsl_entry_io(pipeline->stages[1].validated, pipeline->stages[1].entry, 1, &values);
	for (index = 0; index < values.count && error == 0; index++) {
		value = wb_vector_at(&values, index);
		if (value->builtin == WGSL_IO_FRAG_DEPTH && depth == 0U) {
			snprintf(text, room, "the fragment shader writes frag_depth but there is no depth attachment");
			error = EINVAL;
		} else if (value->builtin == WGSL_IO_SAMPLE_MASK && descriptor->alpha_to_coverage != 0U) {
			snprintf(text, room, "the fragment shader writes sample_mask with alphaToCoverageEnabled");
			error = EINVAL;
		} else if (value->builtin == WGSL_IO_SAMPLE_MASK && compatibility != 0) {
			snprintf(text, room, "sample_mask is not allowed on this device");
			error = EINVAL;
		}
	}

	/* A compatibility device does not read the sample_mask or the sample_index either. */
	wb_vector_clear(&values);
	if (error == 0 && compatibility != 0)
		error = wgsl_entry_io(pipeline->stages[1].validated, pipeline->stages[1].entry, 0, &values);

	for (index = 0; index < values.count && error == 0; index++) {
		value = wb_vector_at(&values, index);
		if (value->builtin == WGSL_IO_SAMPLE_MASK || value->builtin == WGSL_IO_SAMPLE_INDEX) {
			snprintf(text, room, "sample_mask and sample_index are not allowed on this device");
			error = EINVAL;
		}
	}

	wb_vector_release(&values);

	/* The status of the checks. */
	return error;
}

/* alphaToCoverage needs a first target whose format blends and has an alpha. */
static int
webgpu_render_coverage_check(
	const struct webgpu_device *device,
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room)
{
	const struct webgpu_format_info *info;
	uint32_t abilities;
	uint32_t format;

	/* The rule is of alphaToCoverage alone. */
	if (descriptor->alpha_to_coverage == 0U)
		return 0;

	/* The targets passed their checks, so the format of one that is not null is known. */
	format = WEBGPU_FORMAT_NONE;
	if (descriptor->fragment_given != 0U && descriptor->target_count != 0U)
		format = descriptor->targets[0].format;

	if (format == WEBGPU_FORMAT_NONE) {
		snprintf(text, room, "alphaToCoverageEnabled needs a first color target");
		return EINVAL;
	}

	info = webgpu_format_info((enum webgpu_format)format);
	abilities = webgpu_format_abilities((enum webgpu_format)format, device->features);
	if ((abilities & WEBGPU_CAN_BLEND) == 0U || info->components != 4U) {
		snprintf(text, room, "alphaToCoverageEnabled needs a first target that blends and has an alpha, which %s has not", info->name);
		return EINVAL;
	}

	/* Succeeded: the alpha can make the coverage. */
	return 0;
}

/* Lists the outputs of the vertex stage and the inputs of the fragment stage, and checks them. */
static int
webgpu_render_stages_check(
	const struct webgpu_device *device,
	const struct webgpu_render_pipeline *pipeline,
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room)
{
	struct wb_vector outputs;
	struct wb_vector inputs;
	int error;

	wb_vector_init(&outputs, sizeof(struct wgsl_io));
	wb_vector_init(&inputs, sizeof(struct wgsl_io));
	error = wgsl_entry_io(pipeline->stages[0].validated, pipeline->stages[0].entry, 1, &outputs);
	if (error == 0 && descriptor->fragment_given != 0U)
		error = wgsl_entry_io(pipeline->stages[1].validated, pipeline->stages[1].entry, 0, &inputs);

	if (error == 0)
		error = webgpu_render_between_check(device, pipeline, descriptor, &outputs, &inputs, text, room);

	wb_vector_release(&outputs);
	wb_vector_release(&inputs);

	/* The status of the checks. */
	return error;
}

/*
 * The values passed between the stages ("validating inter-stage interfaces"):
 * their number and locations, each fragment input given by the vertex stage
 * with its type and interpolation, and what a compatibility device refuses.
 */
static int
webgpu_render_between_check(
	const struct webgpu_device *device,
	const struct webgpu_render_pipeline *pipeline,
	const struct webgpu_render_descriptor *descriptor,
	const struct wb_vector *outputs,
	const struct wb_vector *inputs,
	char *text,
	size_t room)
{
	const struct wgsl_io *value;
	uint32_t limit;
	uint32_t most;
	uint32_t count;
	uint32_t builtins;
	size_t index;
	int error;

	/* Points take one of the variables for their size. */
	limit = device->limits.max_inter_stage_shader_variables;
	most = limit;
	if (descriptor->topology == WEBGPU_TOPOLOGY_POINT_LIST && most > 0U)
		most--;

	/* What the vertex stage gives. */
	count = 0;
	for (index = 0; index < outputs->count; index++) {
		value = wb_vector_at(outputs, index);
		if (value->location == WGSL_NO_LOCATION)
			continue;

		count++;
		if (value->location >= limit) {
			snprintf(text, room, "the vertex shader's output location %u is not below maxInterStageShaderVariables", (unsigned int)value->location);
			return EINVAL;
		}

		error = webgpu_render_interpolation_check(device, value, text, room);
		if (error != 0)
			return error;
	}

	if (count > most) {
		snprintf(text, room, "the vertex shader gives more values than maxInterStageShaderVariables allows");
		return EINVAL;
	}

	/* The built-in inputs of the fragment stage take variables too. */
	builtins = 0;
	for (index = 0; index < inputs->count; index++) {
		value = wb_vector_at(inputs, index);
		if (value->builtin == WGSL_IO_FRONT_FACING || value->builtin == WGSL_IO_SAMPLE_INDEX || value->builtin == WGSL_IO_SAMPLE_MASK)
			builtins++;
	}

	most = 0;
	if (limit > builtins)
		most = limit - builtins;

	/* Each input of the fragment stage is given by the vertex stage. */
	count = 0;
	for (index = 0; index < inputs->count; index++) {
		value = wb_vector_at(inputs, index);
		if (value->location == WGSL_NO_LOCATION)
			continue;

		count++;
		error = webgpu_render_input_match(pipeline, value, outputs, text, room);
		if (error == 0)
			error = webgpu_render_interpolation_check(device, value, text, room);

		if (error != 0)
			return error;
	}

	if (count > most) {
		snprintf(text, room, "the fragment shader takes more values than maxInterStageShaderVariables allows");
		return EINVAL;
	}

	/* Succeeded: the stages fit each other. */
	return 0;
}

/* A fragment input has a vertex output of its location with the same type and interpolation. */
static int
webgpu_render_input_match(
	const struct webgpu_render_pipeline *pipeline,
	const struct wgsl_io *input,
	const struct wb_vector *outputs,
	char *text,
	size_t room)
{
	const struct wgsl_io *output;
	const struct wgsl_io *found;
	uint32_t scalar;
	uint32_t components;
	uint32_t given;
	uint32_t given_components;
	size_t index;

	found = NULL;
	for (index = 0; index < outputs->count; index++) {
		output = wb_vector_at(outputs, index);
		if (output->location == input->location)
			found = output;
	}

	if (found == NULL) {
		snprintf(text, room, "the fragment shader reads location %u, which the vertex shader does not write", (unsigned int)input->location);
		return EINVAL;
	}

	/* The types are of two modules, so their shapes are compared. */
	webgpu_stage_value_shape(pipeline->stages[1].validated, input->type, &scalar, &components);
	webgpu_stage_value_shape(pipeline->stages[0].validated, found->type, &given, &given_components);
	if (scalar != given || components != given_components) {
		snprintf(text, room, "the types of location %u differ between the vertex and the fragment shader", (unsigned int)input->location);
		return EINVAL;
	}

	if (input->interpolation != found->interpolation || input->sampling != found->sampling) {
		snprintf(text, room, "the interpolation of location %u differs between the vertex and the fragment shader", (unsigned int)input->location);
		return EINVAL;
	}

	/* Succeeded: the input is given. */
	return 0;
}

/* A compatibility device interpolates neither linearly nor per sample, and flat only with "either". */
static int
webgpu_render_interpolation_check(
	const struct webgpu_device *device,
	const struct wgsl_io *value,
	char *text,
	size_t room)
{
	if ((device->features & WEBGPU_FEATURE_CORE) != 0U)
		return 0;

	if (value->interpolation == WGSL_INTERPOLATION_LINEAR ||
	    value->sampling == WGSL_SAMPLING_SAMPLE ||
	    (value->interpolation == WGSL_INTERPOLATION_FLAT && value->sampling != WGSL_SAMPLING_EITHER)) {
		snprintf(text, room, "this device does not allow the interpolation of location %u", (unsigned int)value->location);
		return EINVAL;
	}

	/* Succeeded: the interpolation is allowed. */
	return 0;
}

/* The page's layout, or the default one of the stages ("auto"), which they are then checked against. */
static int
webgpu_render_layout(
	struct webgpu_device *device,
	struct webgpu_render_pipeline *pipeline,
	struct webgpu_pipeline_layout *layout,
	uint32_t stages,
	char *text,
	size_t room)
{
	static const uint32_t visibilities[2] = {WEBGPU_STAGE_VERTEX, WEBGPU_STAGE_FRAGMENT};
	struct webgpu_pipeline_layout *made;
	uint32_t index;
	int error;

	/* The page's layout is kept with a hold of the pipeline's; the stages were checked against it. */
	if (layout != NULL) {
		webgpu_object_hold(&layout->object);
		pipeline->layout = layout;
		return 0;
	}

	error = webgpu_layout_default(device, pipeline->object.id, pipeline->stages, visibilities, stages, &made, text, room);
	if (error != 0)
		return error;

	pipeline->layout = made;
	pipeline->automatic = 1;
	for (index = 0; index < stages; index++) {
		error = webgpu_stage_layout_check(&pipeline->stages[index], visibilities[index], made, text, room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the layout serves the stages. */
	return 0;
}

/* Translates the stages; the vertex shader of points writes their size. */
static int
webgpu_render_translate(
	struct webgpu_render_pipeline *pipeline,
	const struct webgpu_render_descriptor *descriptor,
	char *text,
	size_t room,
	const char **why)
{
	uint32_t flags;
	int error;

	flags = 0;
	if (descriptor->topology == WEBGPU_TOPOLOGY_POINT_LIST)
		flags = WGSL_EMIT_POINTS;

	error = webgpu_stage_translate(&pipeline->stages[0], flags, why);
	if (error == 0 && descriptor->fragment_given != 0U)
		error = webgpu_stage_translate(&pipeline->stages[1], 0, why);

	if (error == EINVAL)
		snprintf(text, room, "%s", *why);

	/* The status of the translations. */
	return error;
}

/* writesDepth and writesStencil: what the pipeline writes of the depth-stencil attachment. */
static void
webgpu_render_writes(
	struct webgpu_render_pipeline *pipeline,
	const struct webgpu_render_descriptor *descriptor)
{
	const struct webgpu_depth_stencil *depth;
	int front;
	int back;

	/* A pipeline without depthStencil writes neither. */
	depth = &descriptor->depth;
	if (depth->format == WEBGPU_FORMAT_NONE)
		return;

	/* depthWriteEnabled writes depth; a stencil mask of 0 writes no stencil. */
	if (depth->write_given != 0U)
		pipeline->writes_depth = depth->write;

	if (depth->write_mask == 0U)
		return;

	/* A face that is culled writes nothing. */
	front = webgpu_render_face_writes(&depth->front);
	back = webgpu_render_face_writes(&depth->back);
	if ((descriptor->cull_mode != WEBGPU_CULL_FRONT && front != 0) ||
	    (descriptor->cull_mode != WEBGPU_CULL_BACK && back != 0))
		pipeline->writes_stencil = 1;
}

/* Whether a stencil face has an operation that changes the stencil. */
static int
webgpu_render_face_writes(
	const struct webgpu_stencil_face *face)
{
	if (face->pass != WEBGPU_STENCIL_KEEP || face->depth_fail != WEBGPU_STENCIL_KEEP || face->fail != WEBGPU_STENCIL_KEEP)
		return 1;

	/* It keeps. */
	return 0;
}

/* Keeps a copy of the descriptor with its buffers and attributes: 0, or ENOMEM. */
static int
webgpu_render_keep(
	struct webgpu_render_pipeline *pipeline,
	const struct webgpu_render_descriptor *descriptor)
{
	struct webgpu_render_kept *kept;
	struct webgpu_vertex_attribute *attributes;
	size_t buffers_size;
	size_t attributes_size;

	/* The buffers and attributes passed their checks, so they are no more than the device's limits. */
	buffers_size = descriptor->buffer_count * sizeof(struct webgpu_vertex_buffer);
	attributes_size = descriptor->attribute_count * sizeof(struct webgpu_vertex_attribute);
	kept = calloc(1U, sizeof(*kept) + buffers_size + attributes_size);
	if (kept == NULL)
		return ENOMEM;

	/* Both types hold a 64 bit number, so the attributes are aligned after the buffers. */
	attributes = (struct webgpu_vertex_attribute *)(void *)(kept->buffers + descriptor->buffer_count);
	if (buffers_size != 0)
		memcpy(kept->buffers, descriptor->buffers, buffers_size);

	if (attributes_size != 0)
		memcpy(attributes, descriptor->attributes, attributes_size);

	kept->descriptor = *descriptor;
	kept->descriptor.buffers = kept->buffers;
	kept->descriptor.attributes = attributes;
	pipeline->descriptor = &kept->descriptor;

	/* Succeeded: the pipeline has its own copy. */
	return 0;
}
