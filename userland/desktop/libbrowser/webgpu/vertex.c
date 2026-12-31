/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The vertex formats, and the checks of a render pipeline's vertex buffers by
 * the rules of WebGPU's "validating GPUVertexState": the strides, the places of
 * the attributes, their locations, and an attribute of a fitting type for each
 * input of the vertex shader.
 */

#include "webgpu/vertex.h"

#include "webgpu/format.h"
#include "wgsl/type.h"
#include "wgsl/validate.h"

#include <errno.h>
#include <stdio.h>

/* The formats in the order of enum webgpu_vertex_format.  The table is constant. */
static const struct webgpu_vertex_format_info webgpu_vertex_formats[WEBGPU_VERTEX_FORMAT_COUNT] = {
	{"uint8", 1, 1, WEBGPU_VERTEX_KIND_UINT},
	{"uint8x2", 2, 2, WEBGPU_VERTEX_KIND_UINT},
	{"uint8x4", 4, 4, WEBGPU_VERTEX_KIND_UINT},
	{"sint8", 1, 1, WEBGPU_VERTEX_KIND_SINT},
	{"sint8x2", 2, 2, WEBGPU_VERTEX_KIND_SINT},
	{"sint8x4", 4, 4, WEBGPU_VERTEX_KIND_SINT},
	{"unorm8", 1, 1, WEBGPU_VERTEX_KIND_FLOAT},
	{"unorm8x2", 2, 2, WEBGPU_VERTEX_KIND_FLOAT},
	{"unorm8x4", 4, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"snorm8", 1, 1, WEBGPU_VERTEX_KIND_FLOAT},
	{"snorm8x2", 2, 2, WEBGPU_VERTEX_KIND_FLOAT},
	{"snorm8x4", 4, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"uint16", 2, 1, WEBGPU_VERTEX_KIND_UINT},
	{"uint16x2", 4, 2, WEBGPU_VERTEX_KIND_UINT},
	{"uint16x4", 8, 4, WEBGPU_VERTEX_KIND_UINT},
	{"sint16", 2, 1, WEBGPU_VERTEX_KIND_SINT},
	{"sint16x2", 4, 2, WEBGPU_VERTEX_KIND_SINT},
	{"sint16x4", 8, 4, WEBGPU_VERTEX_KIND_SINT},
	{"unorm16", 2, 1, WEBGPU_VERTEX_KIND_FLOAT},
	{"unorm16x2", 4, 2, WEBGPU_VERTEX_KIND_FLOAT},
	{"unorm16x4", 8, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"snorm16", 2, 1, WEBGPU_VERTEX_KIND_FLOAT},
	{"snorm16x2", 4, 2, WEBGPU_VERTEX_KIND_FLOAT},
	{"snorm16x4", 8, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"float16", 2, 1, WEBGPU_VERTEX_KIND_FLOAT},
	{"float16x2", 4, 2, WEBGPU_VERTEX_KIND_FLOAT},
	{"float16x4", 8, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"float32", 4, 1, WEBGPU_VERTEX_KIND_FLOAT},
	{"float32x2", 8, 2, WEBGPU_VERTEX_KIND_FLOAT},
	{"float32x3", 12, 3, WEBGPU_VERTEX_KIND_FLOAT},
	{"float32x4", 16, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"uint32", 4, 1, WEBGPU_VERTEX_KIND_UINT},
	{"uint32x2", 8, 2, WEBGPU_VERTEX_KIND_UINT},
	{"uint32x3", 12, 3, WEBGPU_VERTEX_KIND_UINT},
	{"uint32x4", 16, 4, WEBGPU_VERTEX_KIND_UINT},
	{"sint32", 4, 1, WEBGPU_VERTEX_KIND_SINT},
	{"sint32x2", 8, 2, WEBGPU_VERTEX_KIND_SINT},
	{"sint32x3", 12, 3, WEBGPU_VERTEX_KIND_SINT},
	{"sint32x4", 16, 4, WEBGPU_VERTEX_KIND_SINT},
	{"unorm10-10-10-2", 4, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"unorm8x4-bgra", 4, 4, WEBGPU_VERTEX_KIND_FLOAT},
	{"snorm10-10-10-2", 4, 4, WEBGPU_VERTEX_KIND_FLOAT}
};

static int webgpu_vertex_count_check(const struct webgpu_device *device, const struct webgpu_vertex_buffer *buffers, uint32_t count, const struct wb_vector *inputs, char *text, size_t room);
static int webgpu_vertex_buffer_check(const struct webgpu_device *device, const struct webgpu_vertex_buffer *buffer, const struct webgpu_vertex_attribute *attributes, uint32_t slot, char *text, size_t room);
static int webgpu_vertex_unique_check(const struct webgpu_vertex_buffer *buffers, uint32_t count, const struct webgpu_vertex_attribute *attributes, char *text, size_t room);
static int webgpu_vertex_inputs_check(const struct webgpu_vertex_buffer *buffers, uint32_t count, const struct webgpu_vertex_attribute *attributes, const struct webgpu_stage *stage, const struct wb_vector *inputs, char *text, size_t room);
static const struct webgpu_vertex_attribute *webgpu_vertex_find(const struct webgpu_vertex_buffer *buffers, uint32_t count, const struct webgpu_vertex_attribute *attributes, uint32_t location);

/*
 * The properties of a vertex format, or NULL for a number that is none.
 */
const struct webgpu_vertex_format_info *
webgpu_vertex_format_info(
	uint32_t format)
{
	if (format >= (uint32_t)WEBGPU_VERTEX_FORMAT_COUNT)
		return NULL;

	/* The format is the row's index. */
	return &webgpu_vertex_formats[format];
}

/*
 * The number of vertex buffers a pipeline uses: one more than the place of the
 * last buffer that is not null, or 0.
 */
uint32_t
webgpu_vertex_buffer_count(
	const struct webgpu_vertex_buffer *buffers,
	uint32_t count)
{
	uint32_t used;

	/* The nulls at the end are not counted. */
	for (used = count; used > 0U; used--) {
		if (buffers[used - 1U].used != 0U)
			break;
	}

	/* The count without them. */
	return used;
}

/*
 * Checks the vertex buffers of a pipeline and that they serve every input of
 * the vertex stage, which passed webgpu_stage_check: 0, EINVAL with a sentence
 * in text, or ENOMEM.
 */
int
webgpu_vertex_check(
	const struct webgpu_device *device,
	const struct webgpu_vertex_buffer *buffers,
	uint32_t count,
	const struct webgpu_vertex_attribute *attributes,
	const struct webgpu_stage *stage,
	char *text,
	size_t room)
{
	struct wb_vector inputs;
	uint32_t slot;
	int error;

	/* The number of the buffers first: it bounds every walk below. */
	if (count > device->limits.max_vertex_buffers) {
		snprintf(text, room, "there are more vertex buffers than maxVertexBuffers");
		return EINVAL;
	}

	/* What the vertex shader takes. */
	wb_vector_init(&inputs, sizeof(struct wgsl_io));
	error = wgsl_entry_io(stage->validated, stage->entry, 0, &inputs);

	/* The number of the attributes, which bounds the walks over them. */
	if (error == 0)
		error = webgpu_vertex_count_check(device, buffers, count, &inputs, text, room);

	/* Each buffer and its attributes. */
	for (slot = 0; slot < count && error == 0; slot++) {
		if (buffers[slot].used == 0U)
			continue;

		error = webgpu_vertex_buffer_check(device, &buffers[slot], attributes, slot, text, room);
	}

	/* No location twice, and an attribute for every input. */
	if (error == 0)
		error = webgpu_vertex_unique_check(buffers, count, attributes, text, room);

	if (error == 0)
		error = webgpu_vertex_inputs_check(buffers, count, attributes, stage, &inputs, text, room);

	wb_vector_release(&inputs);

	/* The status of the checks. */
	return error;
}

/*
 * The attributes of all buffers against maxVertexAttributes, to which a
 * compatibility device adds the vertex_index and instance_index inputs.
 */
static int
webgpu_vertex_count_check(
	const struct webgpu_device *device,
	const struct webgpu_vertex_buffer *buffers,
	uint32_t count,
	const struct wb_vector *inputs,
	char *text,
	size_t room)
{
	const struct wgsl_io *input;
	uint64_t total;
	uint32_t slot;
	size_t index;

	/* The attributes of the buffers that are not null. */
	total = 0;
	for (slot = 0; slot < count; slot++) {
		if (buffers[slot].used != 0U)
			total += buffers[slot].count;
	}

	/* A compatibility device spends an attribute on each of these built-in values. */
	if ((device->features & WEBGPU_FEATURE_CORE) == 0U) {
		for (index = 0; index < inputs->count; index++) {
			input = wb_vector_at(inputs, index);
			if (input->builtin == WGSL_IO_VERTEX_INDEX || input->builtin == WGSL_IO_INSTANCE_INDEX)
				total++;
		}
	}

	if (total > device->limits.max_vertex_attributes) {
		snprintf(text, room, "there are more vertex attributes than maxVertexAttributes");
		return EINVAL;
	}

	/* Succeeded: the attributes are few enough. */
	return 0;
}

/* One vertex buffer: its stride and the places of its attributes within it. */
static int
webgpu_vertex_buffer_check(
	const struct webgpu_device *device,
	const struct webgpu_vertex_buffer *buffer,
	const struct webgpu_vertex_attribute *attributes,
	uint32_t slot,
	char *text,
	size_t room)
{
	const struct webgpu_vertex_format_info *info;
	const struct webgpu_vertex_attribute *attribute;
	uint64_t end;
	uint32_t alignment;
	uint32_t index;

	/* The stride is bounded and a multiple of 4. */
	if (buffer->stride > device->limits.max_vertex_buffer_array_stride || buffer->stride % 4U != 0U) {
		snprintf(text, room, "the arrayStride of vertex buffer %u is larger than maxVertexBufferArrayStride or not a multiple of 4", (unsigned int)slot);
		return EINVAL;
	}

	/* A stride of 0 lets an attribute reach as far as the limit. */
	end = buffer->stride;
	if (end == 0U)
		end = device->limits.max_vertex_buffer_array_stride;

	/* Each attribute of the buffer. */
	for (index = 0; index < buffer->count; index++) {
		attribute = &attributes[buffer->first + index];
		info = webgpu_vertex_format_info(attribute->format);
		if (info == NULL) {
			snprintf(text, room, "vertex buffer %u has an attribute of an unknown format", (unsigned int)slot);
			return EINVAL;
		}

		/* Compared without a sum, which could overflow. */
		if (info->bytes > end || attribute->offset > end - info->bytes) {
			snprintf(text, room, "an attribute of vertex buffer %u ends past its arrayStride or maxVertexBufferArrayStride", (unsigned int)slot);
			return EINVAL;
		}

		alignment = info->bytes;
		if (alignment > 4U)
			alignment = 4U;

		if (attribute->offset % alignment != 0U) {
			snprintf(text, room, "the offset of an attribute of vertex buffer %u is not aligned for its format", (unsigned int)slot);
			return EINVAL;
		}

		if (attribute->location >= device->limits.max_vertex_attributes) {
			snprintf(text, room, "a shaderLocation is not below maxVertexAttributes");
			return EINVAL;
		}
	}

	/* Succeeded: the buffer is laid out well. */
	return 0;
}

/* Every shaderLocation is named by one attribute only. */
static int
webgpu_vertex_unique_check(
	const struct webgpu_vertex_buffer *buffers,
	uint32_t count,
	const struct webgpu_vertex_attribute *attributes,
	char *text,
	size_t room)
{
	const struct webgpu_vertex_attribute *attribute;
	const struct webgpu_vertex_attribute *first;
	uint32_t slot;
	uint32_t index;

	/* The attributes are no more than maxVertexAttributes, so looking through them for each is cheap. */
	for (slot = 0; slot < count; slot++) {
		if (buffers[slot].used == 0U)
			continue;

		for (index = 0; index < buffers[slot].count; index++) {
			attribute = &attributes[buffers[slot].first + index];
			first = webgpu_vertex_find(buffers, count, attributes, attribute->location);
			if (first != attribute) {
				snprintf(text, room, "shaderLocation %u is used twice", (unsigned int)attribute->location);
				return EINVAL;
			}
		}
	}

	/* Succeeded: the locations are distinct. */
	return 0;
}

/* Every input of the vertex shader with a location has an attribute of a type that fits it. */
static int
webgpu_vertex_inputs_check(
	const struct webgpu_vertex_buffer *buffers,
	uint32_t count,
	const struct webgpu_vertex_attribute *attributes,
	const struct webgpu_stage *stage,
	const struct wb_vector *inputs,
	char *text,
	size_t room)
{
	const struct wgsl_io *input;
	const struct webgpu_vertex_attribute *attribute;
	const struct webgpu_vertex_format_info *info;
	uint32_t scalar;
	uint32_t components;
	uint32_t wanted;
	size_t index;

	/* Each input of the shader at a location; the built-in values need no attribute. */
	for (index = 0; index < inputs->count; index++) {
		input = wb_vector_at(inputs, index);
		if (input->location == WGSL_NO_LOCATION)
			continue;

		attribute = webgpu_vertex_find(buffers, count, attributes, input->location);
		if (attribute == NULL) {
			snprintf(text, room, "no vertex attribute has the shaderLocation %u that the vertex shader reads", (unsigned int)input->location);
			return EINVAL;
		}

		/* A scalar or a vector of the format's kind; the numbers of components may differ. */
		info = webgpu_vertex_format_info(attribute->format);
		wanted = WGSL_TYPE_F32;
		if (info->kind == WEBGPU_VERTEX_KIND_UINT)
			wanted = WGSL_TYPE_U32;
		else if (info->kind == WEBGPU_VERTEX_KIND_SINT)
			wanted = WGSL_TYPE_I32;

		webgpu_stage_value_shape(stage->validated, input->type, &scalar, &components);
		if (scalar != wanted) {
			snprintf(text, room, "the vertex format %s does not fit the type of the shader's input at location %u", info->name, (unsigned int)input->location);
			return EINVAL;
		}
	}

	/* Succeeded: the attributes serve the inputs. */
	return 0;
}

/* The first attribute of the buffers with a shaderLocation, or NULL. */
static const struct webgpu_vertex_attribute *
webgpu_vertex_find(
	const struct webgpu_vertex_buffer *buffers,
	uint32_t count,
	const struct webgpu_vertex_attribute *attributes,
	uint32_t location)
{
	uint32_t slot;
	uint32_t index;

	/* The buffers that are not null, in their order. */
	for (slot = 0; slot < count; slot++) {
		if (buffers[slot].used == 0U)
			continue;

		for (index = 0; index < buffers[slot].count; index++) {
			if (attributes[buffers[slot].first + index].location == location)
				return &attributes[buffers[slot].first + index];
		}
	}

	/* No attribute has the location. */
	return NULL;
}
