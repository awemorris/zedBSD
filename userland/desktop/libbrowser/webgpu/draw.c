/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing commands of a render pass and a render bundle encoder of
 * WebGPU's device layer: setPipeline, setIndexBuffer, setVertexBuffer,
 * setBindGroup, draw, drawIndexed, drawIndirect and drawIndexedIndirect.
 *
 * A direct draw's vertex and index ranges are checked here.  The values of the
 * indices are read by the GPU only, so a vertex past a vertex buffer's end is
 * left to the robustness of the driver, which the step's size of the part
 * bounds.  The counts of an indirect draw are read by the GPU too.
 */

#include "webgpu/draw.h"

#include "webgpu/device.h"
#include "webgpu/render-pass.h"
#include "webgpu/vertex.h"

#include <assert.h>
#include <errno.h>
#include <string.h>

/* The bytes an indirect draw and an indirect indexed draw read. */
#define DRAW_INDIRECT_SIZE		16U
#define DRAW_INDEXED_INDIRECT_SIZE	20U

static int webgpu_draw_ready(struct webgpu_drawer *drawer, const char *command);
static int webgpu_draw_indexed_ready(struct webgpu_drawer *drawer, const char *command);
static int webgpu_draw_vertices_fit(struct webgpu_drawer *drawer, uint64_t vertices, uint64_t instances, int indexed, const char *command);
static uint64_t webgpu_draw_last_stride(const struct webgpu_render_descriptor *descriptor, const struct webgpu_vertex_buffer *buffer);
static void webgpu_draw_indirect_record(struct webgpu_drawer *drawer, struct webgpu_buffer *indirect, uint64_t offset, int indexed, const char *command);
static int webgpu_draw_use(struct webgpu_drawer *drawer, struct webgpu_buffer *buffer, uint16_t use, const char *command);
static int webgpu_draw_group_same(const struct webgpu_drawer *drawer, uint32_t index, const struct webgpu_group *group, const uint32_t *offsets, uint32_t count);
static void webgpu_draw_record(struct webgpu_drawer *drawer, const struct webgpu_step *step, const char *command);

/*
 * Sets up the drawer of a pass or a bundle encoder with nothing set; the
 * scope and the read-only marks are the caller's to fill.
 */
void
webgpu_drawer_init(
	struct webgpu_drawer *drawer,
	struct webgpu_recorder *recorder,
	struct webgpu_steps *steps,
	const struct webgpu_target_layout *targets)
{
	/* Nothing is bound and nothing is drawn yet. */
	memset(drawer, 0, sizeof(*drawer));
	drawer->recorder = recorder;
	drawer->steps = steps;
	drawer->targets = targets;
}

/*
 * The drawer of the recorder that a drawing command of the stream names: a
 * render pass or a render bundle encoder.
 */
struct webgpu_drawer *
webgpu_drawer_of(
	struct webgpu_recorder *recorder)
{
	struct webgpu_render_pass *pass;
	struct webgpu_bundle_encoder *encoder;

	/* The recorder is the first member of either. */
	if (recorder->object.kind == WEBGPU_KIND_RENDER_PASS) {
		pass = (struct webgpu_render_pass *)recorder;
		return &pass->drawer;
	}

	/* A bundle encoder otherwise. */
	assert(recorder->object.kind == WEBGPU_KIND_BUNDLE_ENCODER);
	encoder = (struct webgpu_bundle_encoder *)recorder;
	return &encoder->drawer;
}

/*
 * Forgets the pipeline, the groups and the buffers set, as after
 * executeBundles.
 */
void
webgpu_drawer_clear(
	struct webgpu_drawer *drawer)
{
	/* The binding state is as before the first command. */
	memset(&drawer->binder, 0, sizeof(drawer->binder));
	memset(drawer->vertices, 0, sizeof(drawer->vertices));
	memset(&drawer->indices, 0, sizeof(drawer->indices));
	drawer->pipeline = NULL;
	drawer->index_wide = 0;
}

/*
 * setPipeline: the pipeline the next draws run, which must draw into what the
 * pass or the bundle has.
 */
void
webgpu_draw_set_pipeline(
	struct webgpu_drawer *drawer,
	struct webgpu_render_pipeline *pipeline)
{
	struct webgpu_step step;
	int open;
	int usable;
	int equal;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* The pipeline must be a good one of this device. */
	usable = webgpu_object_usable(&pipeline->object, drawer->recorder->object.device);
	if (usable == 0) {
		webgpu_recorder_fail(drawer->recorder, "setPipeline: the pipeline is invalid or of another device");
		return;
	}

	/* It draws into the same formats and the same number of samples. */
	equal = webgpu_target_layout_equal(&pipeline->targets, drawer->targets);
	if (equal == 0) {
		webgpu_recorder_fail(drawer->recorder, "setPipeline: the pipeline's targets are not the formats and the sample count of the pass");
		return;
	}

	/* A read-only aspect is not written. */
	if (pipeline->writes_depth != 0U && drawer->depth_read_only != 0U) {
		webgpu_recorder_fail(drawer->recorder, "setPipeline: the pipeline writes the depth, which is read-only");
		return;
	}

	/* Nor the stencil. */
	if (pipeline->writes_stencil != 0U && drawer->stencil_read_only != 0U) {
		webgpu_recorder_fail(drawer->recorder, "setPipeline: the pipeline writes the stencil, which is read-only");
		return;
	}

	/* The pipeline set already is not recorded again. */
	if (drawer->pipeline == pipeline)
		return;

	/* The list keeps it for as long as the draws that run it. */
	error = webgpu_steps_use(drawer->steps, &pipeline->object);
	if (error != 0) {
		webgpu_recorder_fail(drawer->recorder, "setPipeline: out of memory");
		return;
	}

	/* The next draws run it. */
	drawer->pipeline = pipeline;
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_PIPELINE;
	step.u.pipeline = pipeline;
	webgpu_draw_record(drawer, &step, "setPipeline");
}

/*
 * setIndexBuffer: the part of a buffer that drawIndexed reads indices from;
 * without a size, the rest of the buffer.
 */
void
webgpu_draw_set_index_buffer(
	struct webgpu_drawer *drawer,
	struct webgpu_buffer *buffer,
	enum webgpu_index_format format,
	uint64_t offset,
	int has_size,
	uint64_t size)
{
	struct webgpu_step step;
	uint64_t bytes;
	uint8_t wide;
	int open;
	int usable;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* The buffer must be a good one of this device; a destroyed one is refused at submit. */
	usable = webgpu_object_usable(&buffer->object, drawer->recorder->object.device);
	if (usable == 0) {
		webgpu_recorder_fail(drawer->recorder, "setIndexBuffer: the buffer is invalid or of another device");
		return;
	}

	/* It may hold indices. */
	if ((buffer->usage & WEBGPU_BUFFER_INDEX) == 0U) {
		webgpu_recorder_fail(drawer->recorder, "setIndexBuffer: the buffer has no INDEX usage");
		return;
	}

	/* The size of an index. */
	assert(format == WEBGPU_INDEX_UINT16 || format == WEBGPU_INDEX_UINT32);
	bytes = 2U;
	wide = 0;
	if (format == WEBGPU_INDEX_UINT32) {
		bytes = 4U;
		wide = 1;
	}

	/* The range starts at an index and ends inside the buffer. */
	if (offset % bytes != 0U) {
		webgpu_recorder_fail(drawer->recorder, "setIndexBuffer: the offset is not a multiple of the size of an index");
		return;
	}

	/* A size left out is the rest of the buffer. */
	if (has_size == 0) {
		size = 0;
		if (offset < buffer->size)
			size = buffer->size - offset;
	}

	/* The part ends inside the buffer. */
	if (offset > buffer->size || size > buffer->size - offset) {
		webgpu_recorder_fail(drawer->recorder, "setIndexBuffer: the range ends past the buffer");
		return;
	}

	/* The whole pass or bundle reads it. */
	error = webgpu_draw_use(drawer, buffer, WEBGPU_USE_INDEX, "setIndexBuffer");
	if (error != 0)
		return;

	/* The same part set already is not recorded again. */
	if (drawer->indices.buffer == buffer && drawer->indices.offset == offset && drawer->indices.size == size && drawer->index_wide == wide)
		return;

	/* The next indexed draws read it. */
	drawer->indices.buffer = buffer;
	drawer->indices.offset = offset;
	drawer->indices.size = size;
	drawer->index_wide = wide;
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_INDEX;
	step.u.part.buffer = buffer;
	step.u.part.offset = offset;
	step.u.part.size = size;
	step.u.part.wide = wide;
	webgpu_draw_record(drawer, &step, "setIndexBuffer");
}

/*
 * setVertexBuffer: the part of a buffer that a slot's vertices or instances
 * are read from, or nothing for a NULL buffer; without a size, the rest of the
 * buffer.
 */
void
webgpu_draw_set_vertex_buffer(
	struct webgpu_drawer *drawer,
	uint32_t slot,
	struct webgpu_buffer *buffer,
	uint64_t offset,
	int has_size,
	uint64_t size)
{
	struct webgpu_buffer_part *part;
	struct webgpu_step step;
	uint64_t whole;
	uint32_t most;
	int open;
	int usable;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* A slot the device has. */
	most = drawer->recorder->object.device->limits.max_vertex_buffers;
	if (slot >= most || slot >= WEBGPU_VERTEX_SLOTS_MOST) {
		webgpu_recorder_fail(drawer->recorder, "setVertexBuffer: slot %u is not below maxVertexBuffers", (unsigned int)slot);
		return;
	}

	/* The range is aligned and inside the buffer; nothing is inside a NULL one. */
	if (offset % 4U != 0U) {
		webgpu_recorder_fail(drawer->recorder, "setVertexBuffer: the offset is not a multiple of 4");
		return;
	}

	/* The bytes of the buffer, or none. */
	whole = 0;
	if (buffer != NULL)
		whole = buffer->size;

	/* A size left out is the rest of the buffer. */
	if (has_size == 0) {
		size = 0;
		if (offset < whole)
			size = whole - offset;
	}

	/* The part ends inside the buffer. */
	if (offset > whole || size > whole - offset) {
		webgpu_recorder_fail(drawer->recorder, "setVertexBuffer: the range ends past the buffer");
		return;
	}

	/* A buffer must be a good one of this device that may hold vertices. */
	if (buffer != NULL) {
		usable = webgpu_object_usable(&buffer->object, drawer->recorder->object.device);
		if (usable == 0) {
			webgpu_recorder_fail(drawer->recorder, "setVertexBuffer: the buffer is invalid or of another device");
			return;
		}

		/* It may hold vertices. */
		if ((buffer->usage & WEBGPU_BUFFER_VERTEX) == 0U) {
			webgpu_recorder_fail(drawer->recorder, "setVertexBuffer: the buffer has no VERTEX usage");
			return;
		}

		/* The whole pass or bundle reads it. */
		error = webgpu_draw_use(drawer, buffer, WEBGPU_USE_VERTEX, "setVertexBuffer");
		if (error != 0)
			return;
	}

	/* The same part set already is not recorded again. */
	part = &drawer->vertices[slot];
	if (part->buffer == buffer && part->offset == offset && part->size == size)
		return;

	/* The next draws read it. */
	part->buffer = buffer;
	part->offset = offset;
	part->size = size;
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_VERTEX;
	step.u.part.buffer = buffer;
	step.u.part.offset = offset;
	step.u.part.size = size;
	step.u.part.slot = slot;
	webgpu_draw_record(drawer, &step, "setVertexBuffer");
}

/*
 * setBindGroup of a pass or a bundle.  Unlike a dispatch's, the group's
 * resources are used by the whole pass from here on.
 */
void
webgpu_draw_set_bind_group(
	struct webgpu_drawer *drawer,
	uint32_t index,
	struct webgpu_group *group,
	const uint32_t *offsets,
	uint32_t count)
{
	struct webgpu_conflict conflict;
	struct webgpu_step step;
	int open;
	int same;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* The group set already, with the same offsets, changes nothing. */
	same = webgpu_draw_group_same(drawer, index, group, offsets, count);
	if (same != 0)
		return;

	/* The rules of setBindGroup; the offsets go to the end of the list's words. */
	error = webgpu_binder_set(&drawer->binder, drawer->recorder, drawer->steps, index, group, offsets, count);
	if (error != 0)
		return;

	/* What the group uses is used by the whole pass; a conflict marks the scope, which end or finish reports. */
	if (group != NULL) {
		error = webgpu_group_uses(group, drawer->scope, &conflict);
		if (error == ENOMEM) {
			webgpu_recorder_fail(drawer->recorder, "setBindGroup: out of memory");
			return;
		}
	}

	/* The step names the group and where its offsets are. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_SET_GROUP;
	step.u.group.group = group;
	step.u.group.index = index;
	step.u.group.offsets = (uint32_t)(drawer->steps->words.count - count);
	step.u.group.count = count;
	webgpu_draw_record(drawer, &step, "setBindGroup");
}

/*
 * draw: vertex_count vertices from first_vertex, instance_count times.
 */
void
webgpu_draw(
	struct webgpu_drawer *drawer,
	uint32_t vertex_count,
	uint32_t instance_count,
	uint32_t first_vertex,
	uint32_t first_instance)
{
	struct webgpu_step step;
	int open;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* The pipeline, its groups and its slots. */
	error = webgpu_draw_ready(drawer, "draw");
	if (error != 0)
		return;

	/* The vertex and the instance buffers hold what is read. */
	error = webgpu_draw_vertices_fit(drawer, (uint64_t)first_vertex + vertex_count, (uint64_t)first_instance + instance_count, 0, "draw");
	if (error != 0)
		return;

	/* The draw counts, and one of nothing records nothing. */
	drawer->draws++;
	if (vertex_count == 0 || instance_count == 0)
		return;

	/* Its step. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_DRAW;
	step.u.draw.count = vertex_count;
	step.u.draw.instances = instance_count;
	step.u.draw.first = first_vertex;
	step.u.draw.first_instance = first_instance;
	webgpu_draw_record(drawer, &step, "draw");
}

/*
 * drawIndexed: index_count indices from first_index, each added to
 * base_vertex, instance_count times.
 */
void
webgpu_draw_indexed(
	struct webgpu_drawer *drawer,
	uint32_t index_count,
	uint32_t instance_count,
	uint32_t first_index,
	int32_t base_vertex,
	uint32_t first_instance)
{
	struct webgpu_step step;
	uint64_t indices;
	int open;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* The pipeline, its groups, its slots and the index buffer. */
	error = webgpu_draw_indexed_ready(drawer, "drawIndexed");
	if (error != 0)
		return;

	/* The indices drawn are inside the part set. */
	indices = drawer->indices.size / 2U;
	if (drawer->index_wide != 0U)
		indices = drawer->indices.size / 4U;
	if ((uint64_t)first_index + index_count > indices) {
		webgpu_recorder_fail(drawer->recorder, "drawIndexed: the indices end past the index buffer's part");
		return;
	}

	/* Only the instance buffers are checked: the indices are read by the GPU. */
	error = webgpu_draw_vertices_fit(drawer, 0, (uint64_t)first_instance + instance_count, 1, "drawIndexed");
	if (error != 0)
		return;

	/* The draw counts, and one of nothing records nothing. */
	drawer->draws++;
	if (index_count == 0 || instance_count == 0)
		return;

	/* Its step. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_DRAW_INDEXED;
	step.u.draw.count = index_count;
	step.u.draw.instances = instance_count;
	step.u.draw.first = first_index;
	step.u.draw.base_vertex = base_vertex;
	step.u.draw.first_instance = first_instance;
	webgpu_draw_record(drawer, &step, "drawIndexed");
}

/*
 * drawIndirect: a draw whose four counts the GPU reads from a buffer at offset.
 */
void
webgpu_draw_indirect(
	struct webgpu_drawer *drawer,
	struct webgpu_buffer *indirect,
	uint64_t offset)
{
	int open;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* The pipeline, its groups and its slots. */
	error = webgpu_draw_ready(drawer, "drawIndirect");
	if (error != 0)
		return;

	/* The buffer and its step. */
	webgpu_draw_indirect_record(drawer, indirect, offset, 0, "drawIndirect");
}

/*
 * drawIndexedIndirect: an indexed draw whose five values the GPU reads from a
 * buffer at offset.
 */
void
webgpu_draw_indexed_indirect(
	struct webgpu_drawer *drawer,
	struct webgpu_buffer *indirect,
	uint64_t offset)
{
	int open;
	int error;

	/* The state of the recorder decides first. */
	open = webgpu_recorder_open(drawer->recorder);
	if (open == 0)
		return;

	/* The pipeline, its groups, its slots and the index buffer. */
	error = webgpu_draw_indexed_ready(drawer, "drawIndexedIndirect");
	if (error != 0)
		return;

	/* The buffer and its step. */
	webgpu_draw_indirect_record(drawer, indirect, offset, 1, "drawIndexedIndirect");
}

/*
 * The rules of every draw: a pipeline, groups that fit it, a buffer in each
 * slot it reads, and slots and groups within their shared limit.  0, or an
 * error after which the recorder is broken.
 */
static int
webgpu_draw_ready(
	struct webgpu_drawer *drawer,
	const char *command)
{
	const struct webgpu_render_descriptor *descriptor;
	struct webgpu_render_pipeline *pipeline;
	uint32_t groups;
	uint32_t slots;
	uint32_t most;
	uint32_t index;
	int error;

	/* There is nothing to draw with without a pipeline. */
	pipeline = drawer->pipeline;
	if (pipeline == NULL) {
		webgpu_recorder_fail(drawer->recorder, "%s: no pipeline is set", command);
		return EINVAL;
	}

	/* The groups fit the pipeline. */
	error = webgpu_binder_check(&drawer->binder, drawer->recorder, drawer->steps, pipeline->layout, pipeline->requirements, pipeline->requirement_count, pipeline->object.id);
	if (error != 0)
		return error;

	/* A buffer is set in each slot the pipeline reads. */
	descriptor = pipeline->descriptor;
	for (index = 0; index < descriptor->buffer_count; index++) {
		if (descriptor->buffers[index].used != 0U && drawer->vertices[index].buffer == NULL) {
			webgpu_recorder_fail(drawer->recorder, "%s: no vertex buffer is set in slot %u", command, (unsigned int)index);
			return EINVAL;
		}
	}

	/* The highest group and the highest slot set, each counted from 1. */
	groups = 0;
	for (index = 0; index < WEBGPU_BIND_GROUPS_MOST; index++) {
		if (drawer->binder.groups[index] != NULL)
			groups = index + 1U;
	}

	/* The slots likewise. */
	slots = 0;
	for (index = 0; index < WEBGPU_VERTEX_SLOTS_MOST; index++) {
		if (drawer->vertices[index].buffer != NULL)
			slots = index + 1U;
	}

	/* Together they are within their limit. */
	most = drawer->recorder->object.device->limits.max_bind_groups_plus_vertex_buffers;
	if (groups + slots > most) {
		webgpu_recorder_fail(drawer->recorder, "%s: the bind groups and vertex buffers set are more than maxBindGroupsPlusVertexBuffers", command);
		return EINVAL;
	}

	/* Succeeded: the draw may run. */
	return 0;
}

/* The rules of every indexed draw: those of a draw, an index buffer, and the strip format of a strip topology. */
static int
webgpu_draw_indexed_ready(
	struct webgpu_drawer *drawer,
	const char *command)
{
	const struct webgpu_render_descriptor *descriptor;
	enum webgpu_index_format format;
	int error;

	/* The rules of every draw. */
	error = webgpu_draw_ready(drawer, command);
	if (error != 0)
		return error;

	/* There must be indices. */
	if (drawer->indices.buffer == NULL) {
		webgpu_recorder_fail(drawer->recorder, "%s: no index buffer is set", command);
		return EINVAL;
	}

	/* A strip restarts at the index of its format, which must be the one set. */
	descriptor = drawer->pipeline->descriptor;
	format = WEBGPU_INDEX_UINT16;
	if (drawer->index_wide != 0U)
		format = WEBGPU_INDEX_UINT32;
	if ((descriptor->topology == WEBGPU_TOPOLOGY_LINE_STRIP || descriptor->topology == WEBGPU_TOPOLOGY_TRIANGLE_STRIP) && descriptor->strip_index != format) {
		webgpu_recorder_fail(drawer->recorder, "%s: the format of the index buffer is not the pipeline's stripIndexFormat", command);
		return EINVAL;
	}

	/* Succeeded: the indices may be drawn. */
	return 0;
}

/*
 * The vertex and instance buffers of a direct draw hold what it reads: the
 * last element of a slot ends inside its part.  An indexed draw's vertex
 * slots are not checked.
 */
static int
webgpu_draw_vertices_fit(
	struct webgpu_drawer *drawer,
	uint64_t vertices,
	uint64_t instances,
	int indexed,
	const char *command)
{
	const struct webgpu_render_descriptor *descriptor;
	const struct webgpu_vertex_buffer *buffer;
	uint64_t count;
	uint64_t last;
	uint64_t end;
	uint32_t index;

	/* Each slot the pipeline reads. */
	descriptor = drawer->pipeline->descriptor;
	for (index = 0; index < descriptor->buffer_count; index++) {
		buffer = &descriptor->buffers[index];
		if (buffer->used == 0U)
			continue;

		/* The elements the slot's step mode reads. */
		count = vertices;
		if (buffer->step != 0U) {
			count = instances;
		} else if (indexed != 0) {
			continue;
		}

		/* A slot that reads none is not looked at. */
		if (count == 0)
			continue;

		/* The counts stay below 2^33 and the strides at most 2048, so this fits. */
		last = webgpu_draw_last_stride(descriptor, buffer);
		end = (count - 1U) * buffer->stride + last;
		if (end > drawer->vertices[index].size) {
			webgpu_recorder_fail(drawer->recorder, "%s: the vertex buffer in slot %u is too small for the draw", command, (unsigned int)index);
			return EINVAL;
		}
	}

	/* Succeeded: every slot is large enough. */
	return 0;
}

/* The bytes from the start of an element to the end of its last attribute; 0 without attributes. */
static uint64_t
webgpu_draw_last_stride(
	const struct webgpu_render_descriptor *descriptor,
	const struct webgpu_vertex_buffer *buffer)
{
	const struct webgpu_vertex_format_info *info;
	const struct webgpu_vertex_attribute *attribute;
	uint64_t last;
	uint32_t index;

	/* The furthest end of the slot's attributes. */
	last = 0;
	for (index = 0; index < buffer->count; index++) {
		attribute = &descriptor->attributes[buffer->first + index];
		info = webgpu_vertex_format_info(attribute->format);
		if (attribute->offset + info->bytes > last)
			last = attribute->offset + info->bytes;
	}

	/* Reports it. */
	return last;
}

/* The buffer of an indirect draw: checked, used by the pass and recorded with its step. */
static void
webgpu_draw_indirect_record(
	struct webgpu_drawer *drawer,
	struct webgpu_buffer *indirect,
	uint64_t offset,
	int indexed,
	const char *command)
{
	struct webgpu_step step;
	uint64_t size;
	int usable;
	int error;

	/* The buffer must be a good one of this device; a destroyed one is refused at submit. */
	usable = webgpu_object_usable(&indirect->object, drawer->recorder->object.device);
	if (usable == 0) {
		webgpu_recorder_fail(drawer->recorder, "%s: the buffer is invalid or of another device", command);
		return;
	}

	/* It may hold the counts of a draw. */
	if ((indirect->usage & WEBGPU_BUFFER_INDIRECT) == 0U) {
		webgpu_recorder_fail(drawer->recorder, "%s: the buffer has no INDIRECT usage", command);
		return;
	}

	/* The values end inside the buffer. */
	size = DRAW_INDIRECT_SIZE;
	if (indexed != 0)
		size = DRAW_INDEXED_INDIRECT_SIZE;
	if (indirect->size < size || offset > indirect->size - size) {
		webgpu_recorder_fail(drawer->recorder, "%s: the values end past the buffer", command);
		return;
	}

	/* They start at a multiple of 4. */
	if (offset % 4U != 0U) {
		webgpu_recorder_fail(drawer->recorder, "%s: the offset is not a multiple of 4", command);
		return;
	}

	/* The whole pass or bundle reads it. */
	error = webgpu_draw_use(drawer, indirect, WEBGPU_USE_INDIRECT, command);
	if (error != 0)
		return;

	/* The draw counts. */
	drawer->draws++;

	/* Its step, whose values the backend takes from the buffer. */
	memset(&step, 0, sizeof(step));
	step.kind = WEBGPU_STEP_DRAW_INDIRECT;
	if (indexed != 0)
		step.kind = WEBGPU_STEP_DRAW_INDEXED_INDIRECT;
	step.u.indirect.buffer = indirect;
	step.u.indirect.offset = offset;
	webgpu_draw_record(drawer, &step, command);
}

/*
 * Adds a whole buffer to the scope and to the list's holds.  0, or ENOMEM,
 * after which the recorder is broken; a use that cannot be together with
 * another marks the scope, which end or finish reports.
 */
static int
webgpu_draw_use(
	struct webgpu_drawer *drawer,
	struct webgpu_buffer *buffer,
	uint16_t use,
	const char *command)
{
	struct webgpu_conflict conflict;
	struct webgpu_range range;
	int error;

	/* The buffer is one part. */
	memset(&range, 0, sizeof(range));
	range.levels = 1;
	range.layers = 1;
	range.aspects = 1;
	error = webgpu_scope_add(drawer->scope, buffer, &buffer->track.shape, &range, use, &conflict);
	if (error == ENOMEM) {
		webgpu_recorder_fail(drawer->recorder, "%s: out of memory", command);
		return error;
	}

	/* The list keeps it for as long as the commands that read it. */
	error = webgpu_steps_use(drawer->steps, &buffer->object);
	if (error != 0) {
		webgpu_recorder_fail(drawer->recorder, "%s: out of memory", command);
		return error;
	}

	/* Succeeded: the buffer is used. */
	return 0;
}

/* Tells whether setBindGroup would set what is set already: the same group with the same offsets. */
static int
webgpu_draw_group_same(
	const struct webgpu_drawer *drawer,
	uint32_t index,
	const struct webgpu_group *group,
	const uint32_t *offsets,
	uint32_t count)
{
	const uint32_t *kept;
	uint32_t place;

	/* Only an index that a slot holds, set with the same group. */
	if (index >= WEBGPU_BIND_GROUPS_MOST || drawer->binder.groups[index] != group)
		return 0;

	/* Clearing an empty slot takes no offsets. */
	if (group == NULL)
		return count == 0;

	/* The offsets given are one for each dynamic binding, each as before. */
	if (count != group->layout->dynamic_count)
		return 0;

	/* Each offset is the one the list keeps. */
	for (place = 0; place < count; place++) {
		kept = wb_vector_at(&drawer->steps->words, (size_t)drawer->binder.offsets[index] + place);
		if (*kept != offsets[place])
			return 0;
	}

	/* Nothing would change. */
	return 1;
}

/* Appends a step of a draw to the list. */
static void
webgpu_draw_record(
	struct webgpu_drawer *drawer,
	const struct webgpu_step *step,
	const char *command)
{
	int error;

	/* Without room the recorder is broken. */
	error = webgpu_steps_add(drawer->steps, step);
	if (error != 0)
		webgpu_recorder_fail(drawer->recorder, "%s: out of memory", command);
}
