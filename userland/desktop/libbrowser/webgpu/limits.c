/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the limits and the turning of the limits a page asks for into
 * those of its device.
 */

#include "webgpu/limits.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The most of a name from a page that the text of a refusal repeats. */
#define WEBGPU_NAME_SHOWN	64U

/*
 * The limits in the order of GPUSupportedLimits, which is the order of the
 * indices and of the members of struct webgpu_limits: the name, the place,
 * whether it is 64 bits wide, whether it is an alignment, and the defaults of
 * a core and of a compatibility device.  The table is constant.
 */
static const struct webgpu_limit_info webgpu_limit_table[WEBGPU_LIMIT_COUNT] = {
	{"maxTextureDimension1D", offsetof(struct webgpu_limits, max_texture_dimension_1d), 0, 0, 8192, 4096},
	{"maxTextureDimension2D", offsetof(struct webgpu_limits, max_texture_dimension_2d), 0, 0, 8192, 4096},
	{"maxTextureDimension3D", offsetof(struct webgpu_limits, max_texture_dimension_3d), 0, 0, 2048, 2048},
	{"maxTextureArrayLayers", offsetof(struct webgpu_limits, max_texture_array_layers), 0, 0, 256, 256},
	{"maxBindGroups", offsetof(struct webgpu_limits, max_bind_groups), 0, 0, 4, 4},
	{"maxBindGroupsPlusVertexBuffers", offsetof(struct webgpu_limits, max_bind_groups_plus_vertex_buffers), 0, 0, 24, 24},
	{"maxImmediateSize", offsetof(struct webgpu_limits, max_immediate_size), 0, 0, 64, 64},
	{"maxBindingsPerBindGroup", offsetof(struct webgpu_limits, max_bindings_per_bind_group), 0, 0, 1000, 1000},
	{"maxDynamicUniformBuffersPerPipelineLayout", offsetof(struct webgpu_limits, max_dynamic_uniform_buffers_per_pipeline_layout), 0, 0, 8, 8},
	{"maxDynamicStorageBuffersPerPipelineLayout", offsetof(struct webgpu_limits, max_dynamic_storage_buffers_per_pipeline_layout), 0, 0, 4, 4},
	{"maxSampledTexturesPerShaderStage", offsetof(struct webgpu_limits, max_sampled_textures_per_shader_stage), 0, 0, 16, 16},
	{"maxSamplersPerShaderStage", offsetof(struct webgpu_limits, max_samplers_per_shader_stage), 0, 0, 16, 16},
	{"maxStorageBuffersPerShaderStage", offsetof(struct webgpu_limits, max_storage_buffers_per_shader_stage), 0, 0, 8, 8},
	{"maxStorageBuffersInVertexStage", offsetof(struct webgpu_limits, max_storage_buffers_in_vertex_stage), 0, 0, 8, 0},
	{"maxStorageBuffersInFragmentStage", offsetof(struct webgpu_limits, max_storage_buffers_in_fragment_stage), 0, 0, 8, 4},
	{"maxStorageTexturesPerShaderStage", offsetof(struct webgpu_limits, max_storage_textures_per_shader_stage), 0, 0, 4, 4},
	{"maxStorageTexturesInVertexStage", offsetof(struct webgpu_limits, max_storage_textures_in_vertex_stage), 0, 0, 4, 0},
	{"maxStorageTexturesInFragmentStage", offsetof(struct webgpu_limits, max_storage_textures_in_fragment_stage), 0, 0, 4, 4},
	{"maxUniformBuffersPerShaderStage", offsetof(struct webgpu_limits, max_uniform_buffers_per_shader_stage), 0, 0, 12, 12},
	{"maxUniformBufferBindingSize", offsetof(struct webgpu_limits, max_uniform_buffer_binding_size), 1, 0, 65536, 16384},
	{"maxStorageBufferBindingSize", offsetof(struct webgpu_limits, max_storage_buffer_binding_size), 1, 0, 134217728, 134217728},
	{"minUniformBufferOffsetAlignment", offsetof(struct webgpu_limits, min_uniform_buffer_offset_alignment), 0, 1, 256, 256},
	{"minStorageBufferOffsetAlignment", offsetof(struct webgpu_limits, min_storage_buffer_offset_alignment), 0, 1, 256, 256},
	{"maxVertexBuffers", offsetof(struct webgpu_limits, max_vertex_buffers), 0, 0, 8, 8},
	{"maxBufferSize", offsetof(struct webgpu_limits, max_buffer_size), 1, 0, 268435456, 268435456},
	{"maxVertexAttributes", offsetof(struct webgpu_limits, max_vertex_attributes), 0, 0, 16, 16},
	{"maxVertexBufferArrayStride", offsetof(struct webgpu_limits, max_vertex_buffer_array_stride), 0, 0, 2048, 2048},
	{"maxInterStageShaderVariables", offsetof(struct webgpu_limits, max_inter_stage_shader_variables), 0, 0, 16, 15},
	{"maxColorAttachments", offsetof(struct webgpu_limits, max_color_attachments), 0, 0, 8, 4},
	{"maxColorAttachmentBytesPerSample", offsetof(struct webgpu_limits, max_color_attachment_bytes_per_sample), 0, 0, 32, 32},
	{"maxComputeWorkgroupStorageSize", offsetof(struct webgpu_limits, max_compute_workgroup_storage_size), 0, 0, 16384, 16384},
	{"maxComputeInvocationsPerWorkgroup", offsetof(struct webgpu_limits, max_compute_invocations_per_workgroup), 0, 0, 256, 128},
	{"maxComputeWorkgroupSizeX", offsetof(struct webgpu_limits, max_compute_workgroup_size_x), 0, 0, 256, 128},
	{"maxComputeWorkgroupSizeY", offsetof(struct webgpu_limits, max_compute_workgroup_size_y), 0, 0, 256, 128},
	{"maxComputeWorkgroupSizeZ", offsetof(struct webgpu_limits, max_compute_workgroup_size_z), 0, 0, 64, 64},
	{"maxComputeWorkgroupsPerDimension", offsetof(struct webgpu_limits, max_compute_workgroups_per_dimension), 0, 0, 65535, 65535}
};

static uint32_t webgpu_limit_find(const char *name, size_t length);

/*
 * Reports the row of the limit of an index, or NULL past the last one.
 */
const struct webgpu_limit_info *
webgpu_limit_info(
	uint32_t index)
{
	/* No limit has an index past the table. */
	if (index >= WEBGPU_LIMIT_COUNT)
		return NULL;

	/* The row is at the index. */
	return &webgpu_limit_table[index];
}

/*
 * Fills the limits with the defaults of a core device, or of a compatibility
 * device when compatibility is not 0.
 */
void
webgpu_limits_default(
	int compatibility,
	struct webgpu_limits *limits)
{
	uint64_t value;
	uint32_t index;

	/* Gives each limit the default of the kind of device. */
	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++) {
		value = webgpu_limit_table[index].core;
		if (compatibility != 0)
			value = webgpu_limit_table[index].compatibility;
		webgpu_limit_set(limits, index, value);
	}
}

/*
 * Reads the limit of an index; 0 for an index that is no limit.
 */
uint64_t
webgpu_limit_get(
	const struct webgpu_limits *limits,
	uint32_t index)
{
	const struct webgpu_limit_info *info;
	const unsigned char *place;
	uint32_t narrow;
	uint64_t wide;

	/* Finds where the limit is. */
	info = webgpu_limit_info(index);
	if (info == NULL)
		return 0;

	/* The member at the place the row names. */
	place = (const unsigned char *)limits + info->place;

	/* A wide limit is read whole, a narrow one is 32 bits. */
	if (info->wide != 0) {
		memcpy(&wide, place, sizeof(wide));
		return wide;
	}

	memcpy(&narrow, place, sizeof(narrow));

	/* The value of the narrow limit. */
	return narrow;
}

/*
 * Writes the limit of an index; a narrow limit takes at most 32 bits, and an
 * index that is no limit does nothing.
 */
void
webgpu_limit_set(
	struct webgpu_limits *limits,
	uint32_t index,
	uint64_t value)
{
	const struct webgpu_limit_info *info;
	unsigned char *place;
	uint32_t narrow;

	/* Finds where the limit is. */
	info = webgpu_limit_info(index);
	if (info == NULL)
		return;

	/* The member at the place the row names. */
	place = (unsigned char *)limits + info->place;

	/* A wide limit is written whole. */
	if (info->wide != 0) {
		memcpy(place, &value, sizeof(value));
		return;
	}

	/* A narrow one holds the largest it can of a larger value. */
	narrow = UINT32_MAX;
	if (value < UINT32_MAX)
		narrow = (uint32_t)value;
	memcpy(place, &narrow, sizeof(narrow));
}

/*
 * Applies one limit a page asks for to the limits of its device.
 *
 * limits holds the defaults of the device, or what earlier requests made of
 * them; a value better than the one there takes its place, and a worse one
 * leaves it.  A name that is no limit, or a value the adapter cannot give,
 * is refused and leaves limits as they were.
 */
int
webgpu_limit_request(
	const struct webgpu_limits *adapter,
	const char *name,
	size_t length,
	uint64_t value,
	struct webgpu_limits *limits,
	char *text,
	size_t room)
{
	const struct webgpu_limit_info *info;
	uint64_t offered;
	uint64_t current;
	uint32_t index;
	uint32_t shown;

	/* Finds the limit of the name; only a part of a long name is repeated. */
	index = webgpu_limit_find(name, length);
	if (index == WEBGPU_LIMIT_COUNT) {
		shown = WEBGPU_NAME_SHOWN;
		if (length < WEBGPU_NAME_SHOWN)
			shown = (uint32_t)length;
		snprintf(text, room, "unknown limit (%.*s)", (int)shown, name);
		return EINVAL;
	}

	/* What the adapter gives and what the device has so far. */
	info = &webgpu_limit_table[index];
	offered = webgpu_limit_get(adapter, index);
	current = webgpu_limit_get(limits, index);

	/* An alignment: the smaller the better, and a power of two. */
	if (info->alignment != 0) {
		if (value < offered) {
			snprintf(text, room, "%s (%llu) is smaller than the adapter's %llu", info->name,
				 (unsigned long long)value, (unsigned long long)offered);
			return EINVAL;
		}

		if (value == 0 || (value & (value - 1U)) != 0) {
			snprintf(text, room, "%s (%llu) is not a power of two", info->name, (unsigned long long)value);
			return EINVAL;
		}

		if (value < current)
			webgpu_limit_set(limits, index, value);

		/* Succeeded. */
		return 0;
	}

	/* A maximum: the larger the better, up to the adapter's. */
	if (value > offered) {
		snprintf(text, room, "%s (%llu) is larger than the adapter's %llu", info->name,
			 (unsigned long long)value, (unsigned long long)offered);
		return EINVAL;
	}

	if (value > current)
		webgpu_limit_set(limits, index, value);

	/* Succeeded. */
	return 0;
}

/* Finds the index of the limit of a name; WEBGPU_LIMIT_COUNT when there is none. */
static uint32_t
webgpu_limit_find(
	const char *name,
	size_t length)
{
	size_t expected;
	uint32_t index;
	int differs;

	/* Compares the name with each row's in turn. */
	for (index = 0; index < WEBGPU_LIMIT_COUNT; index++) {
		expected = strlen(webgpu_limit_table[index].name);
		if (expected != length)
			continue;

		differs = memcmp(webgpu_limit_table[index].name, name, length);
		if (differs == 0)
			return index;
	}

	/* No row has the name. */
	return WEBGPU_LIMIT_COUNT;
}
