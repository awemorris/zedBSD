/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The limits of a WebGPU device: their names, their defaults and how the
 * limits a page asks for are turned into those of its device.
 *
 * A limit is named by its index, in the order of the interface
 * GPUSupportedLimits.  Most are the largest a page may use (a larger value is
 * the better one); the two alignments are the smallest a page may use.
 *
 * Fallible functions return 0 or EINVAL.
 */

#ifndef KEILAND_BROWSER_WEBGPU_LIMITS_H
#define KEILAND_BROWSER_WEBGPU_LIMITS_H

#include <stddef.h>
#include <stdint.h>

/* How many limits there are. */
#define WEBGPU_LIMIT_COUNT	36U

/*
 * The limits of one adapter or device.  The members are in the order of the
 * indices, which webgpu_limit_info names.
 */
struct webgpu_limits {
	uint32_t max_texture_dimension_1d;
	uint32_t max_texture_dimension_2d;
	uint32_t max_texture_dimension_3d;
	uint32_t max_texture_array_layers;
	uint32_t max_bind_groups;
	uint32_t max_bind_groups_plus_vertex_buffers;
	uint32_t max_immediate_size;
	uint32_t max_bindings_per_bind_group;
	uint32_t max_dynamic_uniform_buffers_per_pipeline_layout;
	uint32_t max_dynamic_storage_buffers_per_pipeline_layout;
	uint32_t max_sampled_textures_per_shader_stage;
	uint32_t max_samplers_per_shader_stage;
	uint32_t max_storage_buffers_per_shader_stage;
	uint32_t max_storage_buffers_in_vertex_stage;
	uint32_t max_storage_buffers_in_fragment_stage;
	uint32_t max_storage_textures_per_shader_stage;
	uint32_t max_storage_textures_in_vertex_stage;
	uint32_t max_storage_textures_in_fragment_stage;
	uint32_t max_uniform_buffers_per_shader_stage;
	uint64_t max_uniform_buffer_binding_size;
	uint64_t max_storage_buffer_binding_size;
	uint32_t min_uniform_buffer_offset_alignment;
	uint32_t min_storage_buffer_offset_alignment;
	uint32_t max_vertex_buffers;
	uint64_t max_buffer_size;
	uint32_t max_vertex_attributes;
	uint32_t max_vertex_buffer_array_stride;
	uint32_t max_inter_stage_shader_variables;
	uint32_t max_color_attachments;
	uint32_t max_color_attachment_bytes_per_sample;
	uint32_t max_compute_workgroup_storage_size;
	uint32_t max_compute_invocations_per_workgroup;
	uint32_t max_compute_workgroup_size_x;
	uint32_t max_compute_workgroup_size_y;
	uint32_t max_compute_workgroup_size_z;
	uint32_t max_compute_workgroups_per_dimension;
};

/*
 * One limit: its name, where it is in struct webgpu_limits, and its defaults.
 * The instances are the rows of a constant table.
 */
struct webgpu_limit_info {
	const char *name;		/* as a page writes it: "maxTextureDimension1D" */
	uint16_t place;			/* its offset in struct webgpu_limits */
	uint8_t wide;			/* it is a uint64_t */
	uint8_t alignment;		/* a smaller value is the better one */
	uint64_t core;
	uint64_t compatibility;
};

const struct webgpu_limit_info *webgpu_limit_info(uint32_t index);
void webgpu_limits_default(int compatibility, struct webgpu_limits *limits);
uint64_t webgpu_limit_get(const struct webgpu_limits *limits, uint32_t index);
void webgpu_limit_set(struct webgpu_limits *limits, uint32_t index, uint64_t value);
int webgpu_limit_request(const struct webgpu_limits *adapter, const char *name, size_t length, uint64_t value, struct webgpu_limits *limits, char *text, size_t room);

#endif
