/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shader modules, layouts, bind groups and compute pipelines of WebGPU as
 * a page sees them: a device's create operations, getCompilationInfo,
 * getBindGroupLayout and the labels of what they make.
 *
 * Each create operation reads its descriptor first, which runs the page's
 * getters, and only then takes the handles of the objects the descriptor
 * names; from there to the command nothing runs script or collects, so what is
 * taken is what is sent.  An object of another run is a TypeError; one whose
 * window went makes an object with no handle, which does nothing.  The layer
 * checks everything else.
 */

#include "bind/webgpu-internal.h"

#include "bind/surface.h"
#include "webgpu/module.h"

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/* GPUShaderModuleCompilationHint, whose values are read and not used. */
struct gpu_hint_request {
	struct gpu_text entry;
	uint32_t layout;		/* the number of the kept layout, 0 for "auto" */
};

/* GPUShaderModuleDescriptor. */
struct gpu_module_request {
	struct gpu_object_descriptor object;	/* first, as GPUObjectDescriptorBase */
	struct gpu_text code;
	struct gpu_sequence hints;		/* struct gpu_hint_request */
};

/* GPUBufferBindingLayout. */
struct gpu_buffer_layout {
	uint8_t dynamic;
	uint64_t least;
	uint32_t type;			/* enum webgpu_binding_kind */
};

/* GPUSamplerBindingLayout. */
struct gpu_sampler_layout {
	uint32_t type;			/* enum webgpu_sampler_binding */
};

/* GPUTextureBindingLayout. */
struct gpu_texture_layout {
	uint8_t multisampled;
	uint32_t sample;		/* enum webgpu_sample_type */
	uint32_t dimension;		/* enum webgpu_view_dimension */
};

/* GPUStorageTextureBindingLayout. */
struct gpu_storage_layout {
	uint32_t access;		/* enum webgpu_store_access */
	uint32_t format;		/* enum webgpu_format */
	uint32_t dimension;		/* enum webgpu_view_dimension */
};

/* GPUExternalTextureBindingLayout, which has no members. */
struct gpu_external_layout {
	uint8_t unused;
};

/* GPUBindGroupLayoutEntry, with a flag for each of its five kinds. */
struct gpu_layout_request {
	uint32_t binding;
	uint32_t visibility;
	uint8_t has_buffer;
	uint8_t has_external;
	uint8_t has_sampler;
	uint8_t has_storage;
	uint8_t has_texture;
	struct gpu_buffer_layout buffer;
	struct gpu_external_layout external;
	struct gpu_sampler_layout sampler;
	struct gpu_storage_layout storage;
	struct gpu_texture_layout texture;
};

/* GPUBindGroupLayoutDescriptor. */
struct gpu_layouts_request {
	struct gpu_object_descriptor object;	/* first */
	struct gpu_sequence entries;		/* struct gpu_layout_request */
};

/* GPUPipelineLayoutDescriptor. */
struct gpu_pipeline_layout_request {
	struct gpu_object_descriptor object;	/* first */
	struct gpu_sequence layouts;		/* uint32_t: the number of each kept layout, 0 for null */
	uint32_t immediate;
};

/* GPUBindingResource: a buffer, or a GPUBufferBinding. */
struct gpu_resource_request {
	uint32_t buffer;		/* the number of the kept buffer */
	uint8_t sized;			/* size was given */
	uint64_t offset;
	uint64_t size;
};

/* GPUBindGroupEntry. */
struct gpu_entry_request {
	uint32_t binding;
	struct gpu_resource_request resource;
};

/* GPUBindGroupDescriptor. */
struct gpu_group_request {
	struct gpu_object_descriptor object;	/* first */
	struct gpu_sequence entries;		/* struct gpu_entry_request */
	uint32_t layout;			/* the number of the kept layout */
};

/* GPUProgrammableStage. */
struct gpu_stage_request {
	struct gpu_sequence constants;		/* struct gpu_entry of double */
	uint8_t entry_given;
	struct gpu_text entry;
	uint32_t module;			/* the number of the kept module */
};

/* GPUPipelineDescriptorBase. */
struct gpu_pipeline_request {
	struct gpu_object_descriptor object;	/* first */
	uint32_t layout;			/* the number of the kept layout, 0 for "auto" */
};

/* GPUComputePipelineDescriptor. */
struct gpu_compute_request {
	struct gpu_pipeline_request base;	/* first, as GPUPipelineDescriptorBase */
	struct gpu_stage_request compute;
};

/* One GPUCompilationMessage, from malloc; its text is the body's. */
struct gpu_compilation_message {
	enum webgpu_message_type type;
	uint32_t line;
	uint32_t column;
	uint32_t offset;
	uint32_t length;
};

/* Makes the object a create operation reads a descriptor for. */
typedef int gpu_make_function(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);

static int gpu_read_layout(struct gpu_reading *reading, vm_value value, void *place);
static int gpu_read_group_layout(struct gpu_reading *reading, vm_value value, void *place);
static int gpu_read_buffer(struct gpu_reading *reading, vm_value value, void *place);
static int gpu_read_module(struct gpu_reading *reading, vm_value value, void *place);
static int gpu_read_resource(struct gpu_reading *reading, vm_value value, void *place);
static int gpu_read_format(struct gpu_reading *reading, vm_value value, void *place);

/* GPUBufferBindingType. */
static const struct gpu_name gpu_buffer_types[] = {
	{ "uniform", WEBGPU_BINDING_UNIFORM },
	{ "storage", WEBGPU_BINDING_STORAGE },
	{ "read-only-storage", WEBGPU_BINDING_STORAGE_READ },
	{ NULL, 0U }
};

/* GPUSamplerBindingType. */
static const struct gpu_name gpu_sampler_types[] = {
	{ "filtering", WEBGPU_SAMPLER_BINDING_FILTERING },
	{ "non-filtering", WEBGPU_SAMPLER_BINDING_NON_FILTERING },
	{ "comparison", WEBGPU_SAMPLER_BINDING_COMPARISON },
	{ NULL, 0U }
};

/* GPUTextureSampleType. */
static const struct gpu_name gpu_sample_types[] = {
	{ "float", WEBGPU_SAMPLE_FLOAT },
	{ "unfilterable-float", WEBGPU_SAMPLE_UNFILTERABLE_FLOAT },
	{ "depth", WEBGPU_SAMPLE_DEPTH },
	{ "sint", WEBGPU_SAMPLE_SINT },
	{ "uint", WEBGPU_SAMPLE_UINT },
	{ NULL, 0U }
};

/* GPUTextureViewDimension. */
static const struct gpu_name gpu_view_dimensions[] = {
	{ "1d", WEBGPU_VIEW_1D },
	{ "2d", WEBGPU_VIEW_2D },
	{ "2d-array", WEBGPU_VIEW_2D_ARRAY },
	{ "cube", WEBGPU_VIEW_CUBE },
	{ "cube-array", WEBGPU_VIEW_CUBE_ARRAY },
	{ "3d", WEBGPU_VIEW_3D },
	{ NULL, 0U }
};

/* GPUStorageTextureAccess. */
static const struct gpu_name gpu_store_accesses[] = {
	{ "write-only", WEBGPU_ACCESS_WRITE_ONLY },
	{ "read-only", WEBGPU_ACCESS_READ_ONLY },
	{ "read-write", WEBGPU_ACCESS_READ_WRITE },
	{ NULL, 0U }
};

/* The members of a dictionary that has none of its own. */
static const struct gpu_member gpu_empty_members[] = {
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* The size of an element of a sequence that keeps the number of an object. */
static const struct gpu_dictionary gpu_kept_size = { "GPUBindGroupLayout", gpu_empty_members, sizeof(uint32_t), NULL };

/* The members of GPUShaderModuleCompilationHint, in the order they are read. */
static const struct gpu_member gpu_hint_members[] = {
	{ "entryPoint", GPU_MEMBER_TEXT, 1, 0, offsetof(struct gpu_hint_request, entry), 0, 0U, NULL, NULL, NULL, NULL },
	{ "layout", GPU_MEMBER_CUSTOM, 0, 0, offsetof(struct gpu_hint_request, layout), 0, 0U, NULL, NULL, NULL, gpu_read_layout },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUShaderModuleCompilationHint. */
static const struct gpu_dictionary gpu_hint_dictionary = { "GPUShaderModuleCompilationHint", gpu_hint_members, sizeof(struct gpu_hint_request), NULL };

/* One element of compilationHints. */
static const struct gpu_member gpu_hint_element = { NULL, GPU_MEMBER_DICTIONARY, 0, 0, 0, 0, 0U, NULL, &gpu_hint_dictionary, NULL, NULL };

/* The members of GPUShaderModuleDescriptor, in the order they are read. */
static const struct gpu_member gpu_module_members[] = {
	{ "code", GPU_MEMBER_TEXT, 1, 0, offsetof(struct gpu_module_request, code), 0, 0U, NULL, NULL, NULL, NULL },
	{ "compilationHints", GPU_MEMBER_SEQUENCE, 0, 0, offsetof(struct gpu_module_request, hints), 0, 0U, NULL, NULL, &gpu_hint_element, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUShaderModuleDescriptor. */
static const struct gpu_dictionary gpu_module_dictionary = { "GPUShaderModuleDescriptor", gpu_module_members, sizeof(struct gpu_module_request), &gpu_object_dictionary };

/* The members of GPUBufferBindingLayout. */
static const struct gpu_member gpu_buffer_layout_members[] = {
	{ "hasDynamicOffset", GPU_MEMBER_BOOLEAN, 0, 0, offsetof(struct gpu_buffer_layout, dynamic), 0, 0U, NULL, NULL, NULL, NULL },
	{ "minBindingSize", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_buffer_layout, least), 0, 0U, NULL, NULL, NULL, NULL },
	{ "type", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_buffer_layout, type), 0, WEBGPU_BINDING_UNIFORM, gpu_buffer_types, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUBufferBindingLayout. */
static const struct gpu_dictionary gpu_buffer_layout_dictionary = { "GPUBufferBindingLayout", gpu_buffer_layout_members, sizeof(struct gpu_buffer_layout), NULL };

/* The members of GPUSamplerBindingLayout. */
static const struct gpu_member gpu_sampler_layout_members[] = {
	{ "type", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_sampler_layout, type), 0, WEBGPU_SAMPLER_BINDING_FILTERING, gpu_sampler_types, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUSamplerBindingLayout. */
static const struct gpu_dictionary gpu_sampler_layout_dictionary = { "GPUSamplerBindingLayout", gpu_sampler_layout_members, sizeof(struct gpu_sampler_layout), NULL };

/* The members of GPUTextureBindingLayout. */
static const struct gpu_member gpu_texture_layout_members[] = {
	{ "multisampled", GPU_MEMBER_BOOLEAN, 0, 0, offsetof(struct gpu_texture_layout, multisampled), 0, 0U, NULL, NULL, NULL, NULL },
	{ "sampleType", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_texture_layout, sample), 0, WEBGPU_SAMPLE_FLOAT, gpu_sample_types, NULL, NULL, NULL },
	{ "viewDimension", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_texture_layout, dimension), 0, WEBGPU_VIEW_2D, gpu_view_dimensions, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUTextureBindingLayout. */
static const struct gpu_dictionary gpu_texture_layout_dictionary = { "GPUTextureBindingLayout", gpu_texture_layout_members, sizeof(struct gpu_texture_layout), NULL };

/* The members of GPUStorageTextureBindingLayout. */
static const struct gpu_member gpu_storage_layout_members[] = {
	{ "access", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_storage_layout, access), 0, WEBGPU_ACCESS_WRITE_ONLY, gpu_store_accesses, NULL, NULL, NULL },
	{ "format", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_storage_layout, format), 0, 0U, NULL, NULL, NULL, gpu_read_format },
	{ "viewDimension", GPU_MEMBER_ENUM, 0, 0, offsetof(struct gpu_storage_layout, dimension), 0, WEBGPU_VIEW_2D, gpu_view_dimensions, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUStorageTextureBindingLayout. */
static const struct gpu_dictionary gpu_storage_layout_dictionary = { "GPUStorageTextureBindingLayout", gpu_storage_layout_members, sizeof(struct gpu_storage_layout), NULL };

/* GPUExternalTextureBindingLayout. */
static const struct gpu_dictionary gpu_external_layout_dictionary = { "GPUExternalTextureBindingLayout", gpu_empty_members, sizeof(struct gpu_external_layout), NULL };

/* The members of GPUBindGroupLayoutEntry, in the order they are read. */
static const struct gpu_member gpu_layout_entry_members[] = {
	{ "binding", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_layout_request, binding), 0, 0U, NULL, NULL, NULL, NULL },
	{ "buffer", GPU_MEMBER_DICTIONARY, 0, 0, offsetof(struct gpu_layout_request, buffer), offsetof(struct gpu_layout_request, has_buffer), 0U, NULL, &gpu_buffer_layout_dictionary, NULL, NULL },
	{ "externalTexture", GPU_MEMBER_DICTIONARY, 0, 0, offsetof(struct gpu_layout_request, external), offsetof(struct gpu_layout_request, has_external), 0U, NULL, &gpu_external_layout_dictionary, NULL, NULL },
	{ "sampler", GPU_MEMBER_DICTIONARY, 0, 0, offsetof(struct gpu_layout_request, sampler), offsetof(struct gpu_layout_request, has_sampler), 0U, NULL, &gpu_sampler_layout_dictionary, NULL, NULL },
	{ "storageTexture", GPU_MEMBER_DICTIONARY, 0, 0, offsetof(struct gpu_layout_request, storage), offsetof(struct gpu_layout_request, has_storage), 0U, NULL, &gpu_storage_layout_dictionary, NULL, NULL },
	{ "texture", GPU_MEMBER_DICTIONARY, 0, 0, offsetof(struct gpu_layout_request, texture), offsetof(struct gpu_layout_request, has_texture), 0U, NULL, &gpu_texture_layout_dictionary, NULL, NULL },
	{ "visibility", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_layout_request, visibility), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUBindGroupLayoutEntry. */
static const struct gpu_dictionary gpu_layout_entry_dictionary = { "GPUBindGroupLayoutEntry", gpu_layout_entry_members, sizeof(struct gpu_layout_request), NULL };

/* One element of the entries of a bind group layout. */
static const struct gpu_member gpu_layout_element = { NULL, GPU_MEMBER_DICTIONARY, 0, 0, 0, 0, 0U, NULL, &gpu_layout_entry_dictionary, NULL, NULL };

/* The members of GPUBindGroupLayoutDescriptor. */
static const struct gpu_member gpu_layouts_members[] = {
	{ "entries", GPU_MEMBER_SEQUENCE, 1, 0, offsetof(struct gpu_layouts_request, entries), 0, 0U, NULL, NULL, &gpu_layout_element, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUBindGroupLayoutDescriptor. */
static const struct gpu_dictionary gpu_layouts_dictionary = { "GPUBindGroupLayoutDescriptor", gpu_layouts_members, sizeof(struct gpu_layouts_request), &gpu_object_dictionary };

/* One element of bindGroupLayouts, (GPUBindGroupLayout or null). */
static const struct gpu_member gpu_group_layout_element = { NULL, GPU_MEMBER_CUSTOM, 0, 1, 0, 0, 0U, NULL, &gpu_kept_size, NULL, gpu_read_group_layout };

/* The members of GPUPipelineLayoutDescriptor. */
static const struct gpu_member gpu_pipeline_layout_members[] = {
	{ "bindGroupLayouts", GPU_MEMBER_SEQUENCE, 1, 0, offsetof(struct gpu_pipeline_layout_request, layouts), 0, 0U, NULL, NULL, &gpu_group_layout_element, NULL },
	{ "immediateSize", GPU_MEMBER_U32, 0, 0, offsetof(struct gpu_pipeline_layout_request, immediate), 0, 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUPipelineLayoutDescriptor. */
static const struct gpu_dictionary gpu_pipeline_layout_dictionary = { "GPUPipelineLayoutDescriptor", gpu_pipeline_layout_members, sizeof(struct gpu_pipeline_layout_request), &gpu_object_dictionary };

/* The members of GPUBufferBinding, the union's dictionary. */
static const struct gpu_member gpu_binding_members[] = {
	{ "buffer", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_resource_request, buffer), 0, 0U, NULL, NULL, NULL, gpu_read_buffer },
	{ "offset", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_resource_request, offset), 0, 0U, NULL, NULL, NULL, NULL },
	{ "size", GPU_MEMBER_U64, 0, 0, offsetof(struct gpu_resource_request, size), offsetof(struct gpu_resource_request, sized), 0U, NULL, NULL, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUBufferBinding. */
static const struct gpu_dictionary gpu_binding_dictionary = { "GPUBufferBinding", gpu_binding_members, sizeof(struct gpu_resource_request), NULL };

/* The members of GPUBindGroupEntry. */
static const struct gpu_member gpu_group_entry_members[] = {
	{ "binding", GPU_MEMBER_U32, 1, 0, offsetof(struct gpu_entry_request, binding), 0, 0U, NULL, NULL, NULL, NULL },
	{ "resource", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_entry_request, resource), 0, 0U, NULL, NULL, NULL, gpu_read_resource },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUBindGroupEntry. */
static const struct gpu_dictionary gpu_group_entry_dictionary = { "GPUBindGroupEntry", gpu_group_entry_members, sizeof(struct gpu_entry_request), NULL };

/* One element of the entries of a bind group. */
static const struct gpu_member gpu_group_element = { NULL, GPU_MEMBER_DICTIONARY, 0, 0, 0, 0, 0U, NULL, &gpu_group_entry_dictionary, NULL, NULL };

/* The members of GPUBindGroupDescriptor. */
static const struct gpu_member gpu_group_members[] = {
	{ "entries", GPU_MEMBER_SEQUENCE, 1, 0, offsetof(struct gpu_group_request, entries), 0, 0U, NULL, NULL, &gpu_group_element, NULL },
	{ "layout", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_group_request, layout), 0, 0U, NULL, NULL, NULL, gpu_read_group_layout },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUBindGroupDescriptor. */
static const struct gpu_dictionary gpu_group_dictionary = { "GPUBindGroupDescriptor", gpu_group_members, sizeof(struct gpu_group_request), &gpu_object_dictionary };

/* The value of a constant, a GPUPipelineConstantValue. */
static const struct gpu_member gpu_constant_element = { NULL, GPU_MEMBER_DOUBLE, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL };

/* The members of GPUProgrammableStage, in the order they are read. */
static const struct gpu_member gpu_stage_members[] = {
	{ "constants", GPU_MEMBER_RECORD, 0, 0, offsetof(struct gpu_stage_request, constants), 0, 0U, NULL, NULL, &gpu_constant_element, NULL },
	{ "entryPoint", GPU_MEMBER_TEXT, 0, 0, offsetof(struct gpu_stage_request, entry), offsetof(struct gpu_stage_request, entry_given), 0U, NULL, NULL, NULL, NULL },
	{ "module", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_stage_request, module), 0, 0U, NULL, NULL, NULL, gpu_read_module },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUProgrammableStage. */
static const struct gpu_dictionary gpu_stage_dictionary = { "GPUProgrammableStage", gpu_stage_members, sizeof(struct gpu_stage_request), NULL };

/* The members of GPUPipelineDescriptorBase. */
static const struct gpu_member gpu_pipeline_members[] = {
	{ "layout", GPU_MEMBER_CUSTOM, 1, 0, offsetof(struct gpu_pipeline_request, layout), 0, 0U, NULL, NULL, NULL, gpu_read_layout },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUPipelineDescriptorBase, which inherits the label. */
static const struct gpu_dictionary gpu_pipeline_dictionary = { "GPUPipelineDescriptorBase", gpu_pipeline_members, sizeof(struct gpu_pipeline_request), &gpu_object_dictionary };

/* The members of GPUComputePipelineDescriptor. */
static const struct gpu_member gpu_compute_members[] = {
	{ "compute", GPU_MEMBER_DICTIONARY, 1, 0, offsetof(struct gpu_compute_request, compute), 0, 0U, NULL, &gpu_stage_dictionary, NULL, NULL },
	{ NULL, GPU_MEMBER_BOOLEAN, 0, 0, 0, 0, 0U, NULL, NULL, NULL, NULL }
};

/* GPUComputePipelineDescriptor. */
static const struct gpu_dictionary gpu_compute_dictionary = { "GPUComputePipelineDescriptor", gpu_compute_members, sizeof(struct gpu_compute_request), &gpu_pipeline_dictionary };

/* The index of getBindGroupLayout. */
static const struct gpu_member gpu_layout_index = { "index", GPU_MEMBER_U32, 1, 0, 0, 0, 0U, NULL, NULL, NULL, NULL };

/* The interfaces whose label this file reads and sets, by their names. */
static const struct {
	const char *interface;
	enum gpu_object_kind kind;
} gpu_labelled[] = {
	{ "GPUBindGroup", GPU_OBJECT_GROUP },
	{ "GPUBindGroupLayout", GPU_OBJECT_GROUP_LAYOUT },
	{ "GPUComputePipeline", GPU_OBJECT_COMPUTE_PIPELINE },
	{ "GPUPipelineLayout", GPU_OBJECT_PIPELINE_LAYOUT },
	{ "GPUShaderModule", GPU_OBJECT_SHADER_MODULE },
	{ NULL, GPU_OBJECT_KINDS }
};

/* The names of GPUCompilationMessageType, by enum webgpu_message_type. */
static const char *const gpu_message_types[] = {
	"error",
	"warning",
	"info"
};

static int gpu_create(struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, const char *function, const struct gpu_dictionary *dictionary, void *request, gpu_make_function *make, vm_value *result);
static int gpu_module_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_layouts_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_pipeline_layout_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_group_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_compute_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_compute_make_async(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const void *request, vm_value *result);
static int gpu_pipeline_make(struct vm_realm *realm, struct gpu_reading *reading, vm_value device, const struct gpu_compute_request *request, int async, vm_value *result);
static int gpu_group_put(struct gpu_reading *reading, const struct gpu_body *device, const struct gpu_group_request *request, struct webgpu_object **made, int *husk);
static int gpu_stage_make(struct gpu_reading *reading, const struct gpu_stage_request *request, struct webgpu_stage_descriptor *stage);
static struct gpu_body *gpu_live_device(vm_value device);
static int gpu_taken(struct gpu_reading *reading, uint32_t number, enum gpu_object_kind kind, const struct gpu_body *device, struct webgpu_object **handle, int *husk);
static int gpu_keep_object(struct gpu_reading *reading, vm_value value, enum gpu_object_kind kind, const char *problem, void *place);
static int gpu_info_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_message_object(struct vm_realm *realm, const unsigned char *data, size_t size, uint32_t index, vm_value *result);
static int gpu_pipeline_settle(struct vm_realm *realm, struct webgpu_event *event, vm_value subject, vm_value promise);
static int gpu_callee_kind(struct vm_realm *realm, enum gpu_object_kind *kind);

/*
 * GPUDevice.createShaderModule().  A source with errors makes an object too,
 * whose errors getCompilationInfo tells.
 */
int
gpu_create_shader_module(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_module_request request;
	int status;

	/* The descriptor, then the module. */
	status = gpu_create(realm, this_value, args, count, "Failed to execute 'createShaderModule' on 'GPUDevice'", &gpu_module_dictionary, &request, gpu_module_make, result);
	if (status != 0)
		return status;

	/* Succeeded: the module. */
	return 0;
}

/*
 * GPUDevice.createBindGroupLayout().
 */
int
gpu_create_bind_group_layout(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_layouts_request request;
	int status;

	/* The descriptor, then the layout. */
	status = gpu_create(realm, this_value, args, count, "Failed to execute 'createBindGroupLayout' on 'GPUDevice'", &gpu_layouts_dictionary, &request, gpu_layouts_make, result);
	if (status != 0)
		return status;

	/* Succeeded: the layout. */
	return 0;
}

/*
 * GPUDevice.createPipelineLayout().
 */
int
gpu_create_pipeline_layout(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_pipeline_layout_request request;
	int status;

	/* The descriptor, then the layout. */
	status = gpu_create(realm, this_value, args, count, "Failed to execute 'createPipelineLayout' on 'GPUDevice'", &gpu_pipeline_layout_dictionary, &request, gpu_pipeline_layout_make, result);
	if (status != 0)
		return status;

	/* Succeeded: the layout. */
	return 0;
}

/*
 * GPUDevice.createBindGroup().
 */
int
gpu_create_bind_group(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_group_request request;
	int status;

	/* The descriptor, then the group. */
	status = gpu_create(realm, this_value, args, count, "Failed to execute 'createBindGroup' on 'GPUDevice'", &gpu_group_dictionary, &request, gpu_group_make, result);
	if (status != 0)
		return status;

	/* Succeeded: the group. */
	return 0;
}

/*
 * GPUDevice.createComputePipeline().  An error of the pipeline goes to the
 * device's scopes, and the page has the object all the same.
 */
int
gpu_create_compute_pipeline(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_compute_request request;
	int status;

	/* The descriptor, then the pipeline. */
	status = gpu_create(realm, this_value, args, count, "Failed to execute 'createComputePipeline' on 'GPUDevice'", &gpu_compute_dictionary, &request, gpu_compute_make, result);
	if (status != 0)
		return status;

	/* Succeeded: the pipeline. */
	return 0;
}

/*
 * GPUDevice.createComputePipelineAsync(): a promise of the pipeline, rejected
 * with a GPUPipelineError when it cannot be made.
 */
int
gpu_create_compute_pipeline_async(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_compute_request request;
	int status;

	/* The descriptor, then the promise; what is thrown rejects it. */
	status = gpu_create(realm, this_value, args, count, "Failed to execute 'createComputePipelineAsync' on 'GPUDevice'", &gpu_compute_dictionary, &request, gpu_compute_make_async, result);
	if (status != 0)
		status = gpu_rejected_thrown(realm, status, result);

	/* Reports whether the promise waits or was rejected. */
	return status;
}

/*
 * GPUShaderModule.getCompilationInfo(): a promise of the messages of the
 * module's compilation.
 */
int
gpu_compilation_info(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	struct gpu_record *record;
	struct bind_window *window;
	struct gpu_window *held;
	uint64_t number;
	vm_value self;
	size_t mark;
	int full;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* A this that is no module rejects. */
	body = gpu_body_of(this_value, GPU_OBJECT_SHADER_MODULE);
	if (body == NULL) {
		status = bind_throw_illegal(realm);
		return gpu_rejected_thrown(realm, status, result);
	}

	/* A husk has no compilation to tell of. */
	record = body->record;
	window = body->window;
	if (record == NULL || body->handle == NULL || window == NULL || window->detached) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'getCompilationInfo' on 'GPUShaderModule': The module's window is gone.");
		return gpu_rejected_thrown(realm, status, result);
	}

	/* A window waits for so many promises and no more. */
	held = window->webgpu;
	full = 0;
	if (held != NULL)
		full = gpu_wait_full(held);
	if (full) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'getCompilationInfo' on 'GPUShaderModule': Too many promises are pending.");
		return gpu_rejected_thrown(realm, status, result);
	}

	/* The device's thread answers once the source is read. */
	status = webgpu_client_module_info(record->client, (struct webgpu_module *)(void *)body->handle, &number);
	if (status != 0)
		return status;
	gpu_queued(record);

	/* The promise, in the module's realm. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	status = gpu_wait_add(window->realm, record, number, self, gpu_info_settle, result);
	if (status != 0)
		webgpu_client_settle(record->client, number);

	/* Reports whether the promise waits. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * GPUCompilationInfo.messages: the frozen array, the same each time.
 */
int
gpu_info_messages(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a GPUCompilationInfo has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_COMPILATION_INFO);
	if (body == NULL)
		return bind_throw_illegal(realm);
	*result = body->parts[GPU_OBJECT_COMPILATION_INFO];

	/* Succeeded: the messages. */
	return 0;
}

/*
 * The attributes message, type, lineNum, linePos, offset and length of a
 * GPUCompilationMessage; the numbers count in UTF-16 units.
 */
int
gpu_message_member(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct gpu_body *body;
	const struct gpu_compilation_message *message;
	const char *name;
	const char *type;
	uint32_t value;
	size_t length;
	int differs;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* Only a GPUCompilationMessage has them. */
	body = gpu_body_of(this_value, GPU_OBJECT_COMPILATION_MESSAGE);
	if (body == NULL)
		return bind_throw_illegal(realm);
	message = body->own;
	status = gpu_callee_member(realm, &name);
	if (status != 0)
		return status;

	/* The text the body keeps. */
	differs = strcmp(name, "message");
	if (differs == 0) {
		*result = body->parts[GPU_OBJECT_COMPILATION_MESSAGE];
		return 0;
	}

	/* The kind of the message. */
	differs = strcmp(name, "type");
	if (differs == 0) {
		type = gpu_message_types[message->type];
		length = strlen(type);
		status = gpu_text_string(realm, type, length, result);
		if (status != 0)
			return status;
		return 0;
	}

	/* Where it is in the source. */
	value = message->line;
	differs = strcmp(name, "linePos");
	if (differs == 0)
		value = message->column;
	differs = strcmp(name, "offset");
	if (differs == 0)
		value = message->offset;
	differs = strcmp(name, "length");
	if (differs == 0)
		value = message->length;
	*result = vm_value_number((double)value);

	/* Succeeded: the number. */
	return 0;
}

/*
 * GPUComputePipeline.getBindGroupLayout(): a new object of the layout of a
 * group each time.  An index the device has no group for is the layer's error.
 */
int
gpu_get_bind_group_layout(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	struct gpu_reading reading;
	const struct gpu_body *body;
	struct gpu_body *device;
	struct gpu_body *made;
	struct webgpu_object *handle;
	uint32_t index;
	vm_value self;
	vm_value asked;
	size_t mark;
	int status;

	/* Only a pipeline has it. */
	body = gpu_body_of(this_value, GPU_OBJECT_COMPUTE_PIPELINE);
	if (body == NULL)
		return bind_throw_illegal(realm);
	if (count < 1U)
		return vm_throw_type_error(realm, "Failed to execute 'getBindGroupLayout' on 'GPUComputePipeline': 1 argument required, but only 0 present.");

	/* Keeps the pipeline over the index's conversion. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	asked = args[0];
	vm_pin_argument(realm->heap, &self);
	vm_pin_argument(realm->heap, &asked);
	index = 0U;
	gpu_reading_begin(&reading, realm, "Failed to execute 'getBindGroupLayout' on 'GPUComputePipeline'");
	status = gpu_reading_value(&reading, &gpu_layout_index, asked, &index);
	gpu_reading_end(&reading);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The device's thread fills the page's new handle. */
	body = gpu_body_of(self, GPU_OBJECT_COMPUTE_PIPELINE);
	device = gpu_live_device(body->device);
	handle = NULL;
	if (device != NULL && body->record != NULL && body->handle != NULL) {
		handle = webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
		if (handle == NULL) {
			webgpu_client_fail(device->record->client);
		} else {
			(void)webgpu_client_pipeline_group_layout(device->record->client, body->handle, index, (struct webgpu_group_layout *)(void *)handle);
			gpu_queued(device->record);
		}
	}

	/* The object, of the pipeline's device, with the empty label. */
	status = gpu_child_make(realm, body->device, GPU_OBJECT_GROUP_LAYOUT, handle, VM_VALUE_UNDEFINED, &made, result);

	/* Reports the layout or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * The label of a shader module, a layout, a bind group or a compute pipeline.
 */
int
gpu_made_label(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	enum gpu_object_kind kind;
	int status;

	UNUSED_PARAMETER(args);
	UNUSED_PARAMETER(count);

	/* The kind of the interface the getter is of. */
	status = gpu_callee_kind(realm, &kind);
	if (status != 0)
		return status;
	status = gpu_label_of(realm, this_value, kind, result);
	if (status != 0)
		return status;

	/* Succeeded: the label. */
	return 0;
}

/*
 * Sets the label of a shader module, a layout, a bind group or a compute
 * pipeline.
 */
int
gpu_made_label_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	enum gpu_object_kind kind;
	int status;

	/* The kind of the interface the setter is of. */
	status = gpu_callee_kind(realm, &kind);
	if (status != 0)
		return status;
	*result = VM_VALUE_UNDEFINED;
	status = gpu_label_set(realm, this_value, args, count, kind);
	if (status != 0)
		return status;

	/* Succeeded: the label is set. */
	return 0;
}

/* Reads the descriptor of a create operation of a device, and makes its object. */
static int
gpu_create(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	const char *function,
	const struct gpu_dictionary *dictionary,
	void *request,
	gpu_make_function *make,
	vm_value *result)
{
	struct gpu_reading reading;
	const struct gpu_body *body;
	vm_value asked;
	vm_value self;
	size_t mark;
	int status;

	/* Only a device has them. */
	body = gpu_body_of(this_value, GPU_OBJECT_DEVICE);
	if (body == NULL)
		return bind_throw_illegal(realm);

	/* Keeps the device over the descriptor's getters. */
	mark = vm_pin_enter(realm->heap);
	self = this_value;
	vm_pin_argument(realm->heap, &self);
	asked = VM_VALUE_UNDEFINED;
	if (count != 0U)
		asked = args[0];

	/* The descriptor, converted before anything of the GPU is looked at, then the object. */
	gpu_reading_begin(&reading, realm, function);
	status = gpu_reading_dictionary(&reading, dictionary, asked, request);
	if (status == 0)
		status = make(realm, &reading, self, request, result);
	gpu_reading_end(&reading);

	/* Reports the object or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a shader module: the device's thread takes a copy of the source. */
static int
gpu_module_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	const struct gpu_module_request *module;
	struct gpu_body *live;
	struct gpu_body *made;
	struct webgpu_object *handle;
	char *source;
	size_t length;
	vm_value label;
	size_t mark;
	int status;

	UNUSED_PARAMETER(reading);
	module = request;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &device);
	label = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	status = gpu_text_string(realm, module->object.label.bytes, module->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* A source longer than a module takes is copied only as far as the layer needs to refuse it. */
	live = gpu_live_device(device);
	handle = NULL;
	if (live != NULL) {
		length = module->code.length;
		if (length > (size_t)WEBGPU_MODULE_SOURCE_MOST + 1U)
			length = (size_t)WEBGPU_MODULE_SOURCE_MOST + 1U;
		source = NULL;
		if (length != 0U) {
			source = malloc(length);
			if (source == NULL)
				return vm_pin_return(realm->heap, mark, ENOMEM);
			memcpy(source, module->code.bytes, length);
		}

		/* The client takes the source over, also when it fails. */
		handle = webgpu_object_make(WEBGPU_KIND_MODULE);
		if (handle == NULL) {
			free(source);
			webgpu_client_fail(live->record->client);
		} else {
			(void)webgpu_client_module_create(live->record->client, (struct webgpu_module *)(void *)handle, (struct webgpu_device *)(void *)live->handle, source, length, module->object.label.bytes);
			gpu_queued(live->record);
		}
	}

	/* The object, of the device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_SHADER_MODULE, handle, label, &made, result);

	/* Reports the module or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a bind group layout of the entries read. */
static int
gpu_layouts_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	const struct gpu_layouts_request *layouts;
	const struct gpu_layout_request *asked;
	struct webgpu_command_group_layout command;
	struct webgpu_layout_entry *entries;
	struct webgpu_tail tails[2];
	struct gpu_body *live;
	struct gpu_body *made;
	struct webgpu_object *handle;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	uint32_t index;
	uint32_t named;
	vm_value label;
	size_t mark;
	int status;

	layouts = request;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &device);
	label = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	status = gpu_text_string(realm, layouts->object.label.bytes, layouts->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The layer's entries: a kind is the last member given, and named counts them for the layer to refuse. */
	entries = NULL;
	if (layouts->entries.count != 0U) {
		entries = gpu_reading_memory(reading, (size_t)layouts->entries.count * sizeof(*entries));
		if (entries == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	asked = layouts->entries.items;
	for (index = 0U; index < layouts->entries.count; index++) {
		entries[index].binding = asked[index].binding;
		entries[index].visibility = asked[index].visibility;
		named = 0U;
		if (asked[index].has_buffer) {
			entries[index].kind = (uint8_t)asked[index].buffer.type;
			entries[index].dynamic = asked[index].buffer.dynamic;
			entries[index].least = asked[index].buffer.least;
			named++;
		}
		if (asked[index].has_external) {
			entries[index].kind = WEBGPU_BINDING_EXTERNAL;
			named++;
		}
		if (asked[index].has_sampler) {
			entries[index].kind = WEBGPU_BINDING_SAMPLER;
			entries[index].sampler = (uint8_t)asked[index].sampler.type;
			named++;
		}
		if (asked[index].has_storage) {
			entries[index].kind = WEBGPU_BINDING_STORAGE_TEXTURE;
			entries[index].access = (uint8_t)asked[index].storage.access;
			entries[index].format = asked[index].storage.format;
			entries[index].dimension = (uint8_t)asked[index].storage.dimension;
			named++;
		}
		if (asked[index].has_texture) {
			entries[index].kind = WEBGPU_BINDING_TEXTURE;
			entries[index].sample = (uint8_t)asked[index].texture.sample;
			entries[index].dimension = (uint8_t)asked[index].texture.dimension;
			entries[index].multisampled = asked[index].texture.multisampled;
			named++;
		}
		entries[index].named = (uint8_t)named;
	}

	/* The command, with the entries and the label as its tails. */
	live = gpu_live_device(device);
	handle = NULL;
	if (live != NULL) {
		handle = webgpu_object_make(WEBGPU_KIND_GROUP_LAYOUT);
		if (handle == NULL)
			webgpu_client_fail(live->record->client);
	}
	if (handle != NULL) {
		memset(&command, 0, sizeof(command));
		command.device = (struct webgpu_device *)(void *)live->handle;
		command.layout = (struct webgpu_group_layout *)(void *)handle;
		command.descriptor.count = layouts->entries.count;
		tails[0].bytes = entries;
		tails[0].size = (size_t)layouts->entries.count * sizeof(*entries);
		tails[0].place = (uint32_t)offsetof(struct webgpu_command_group_layout, descriptor.entries);
		webgpu_client_label_tail(&tails[1], layouts->object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_group_layout, descriptor.label));
		webgpu_client_put(live->record->client, WEBGPU_OP_GROUP_LAYOUT, &command, sizeof(command), tails, 2U);
		gpu_queued(live->record);
	}

	/* The object, of the device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_GROUP_LAYOUT, handle, label, &made, result);

	/* Reports the layout or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a pipeline layout of the bind group layouts read. */
static int
gpu_pipeline_layout_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	const struct gpu_pipeline_layout_request *layout;
	struct webgpu_command_pipeline_layout command;
	struct webgpu_group_layout **groups;
	struct webgpu_tail tails[2];
	struct webgpu_object *taken;
	struct gpu_body *live;
	struct gpu_body *made;
	struct webgpu_object *handle;
	const unsigned char *items;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	uint32_t number;
	uint32_t index;
	int husk;
	vm_value label;
	size_t mark;
	int status;

	layout = request;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &device);
	label = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	status = gpu_text_string(realm, layout->object.label.bytes, layout->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The handles of the layouts, NULL for a null element. */
	live = gpu_live_device(device);
	husk = live == NULL;
	groups = NULL;
	if (live != NULL && layout->layouts.count != 0U) {
		groups = gpu_reading_memory(reading, (size_t)layout->layouts.count * sizeof(*groups));
		if (groups == NULL)
			return vm_pin_return(realm->heap, mark, ENOMEM);
	}
	items = layout->layouts.items;
	for (index = 0U; live != NULL && index < layout->layouts.count; index++) {
		memcpy(&number, items + (size_t)index * sizeof(number), sizeof(number));
		if (number == 0U)
			continue;
		taken = NULL;
		status = gpu_taken(reading, number, GPU_OBJECT_GROUP_LAYOUT, live, &taken, &husk);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		groups[index] = (struct webgpu_group_layout *)(void *)taken;
	}

	/* The command, with the layouts and the label as its tails. */
	handle = NULL;
	if (!husk) {
		handle = webgpu_object_make(WEBGPU_KIND_PIPELINE_LAYOUT);
		if (handle == NULL)
			webgpu_client_fail(live->record->client);
	}
	if (handle != NULL) {
		memset(&command, 0, sizeof(command));
		command.device = (struct webgpu_device *)(void *)live->handle;
		command.layout = (struct webgpu_pipeline_layout *)(void *)handle;
		command.descriptor.count = layout->layouts.count;
		command.descriptor.immediate_size = layout->immediate;
		tails[0].bytes = groups;
		tails[0].size = (size_t)layout->layouts.count * sizeof(*groups);
		tails[0].place = (uint32_t)offsetof(struct webgpu_command_pipeline_layout, descriptor.groups);
		webgpu_client_label_tail(&tails[1], layout->object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_pipeline_layout, descriptor.label));
		webgpu_client_put(live->record->client, WEBGPU_OP_PIPELINE_LAYOUT, &command, sizeof(command), tails, 2U);
		gpu_queued(live->record);
	}

	/* The object, of the device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_PIPELINE_LAYOUT, handle, label, &made, result);

	/* Reports the layout or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes a bind group of a layout and the resources read. */
static int
gpu_group_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	const struct gpu_group_request *group;
	struct gpu_body *live;
	struct gpu_body *made;
	struct webgpu_object *handle;
	int husk;
	vm_value label;
	size_t mark;
	int status;

	group = request;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &device);
	label = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	status = gpu_text_string(realm, group->object.label.bytes, group->object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The command, when the device and everything named live. */
	live = gpu_live_device(device);
	handle = NULL;
	husk = live == NULL;
	if (live != NULL) {
		status = gpu_group_put(reading, live, group, &handle, &husk);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The object, of the device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_GROUP, handle, label, &made, result);

	/* Reports the group or why there is none. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Takes the handles a bind group names and queues its command; *made is its new handle, NULL when something is a husk. */
static int
gpu_group_put(
	struct gpu_reading *reading,
	const struct gpu_body *device,
	const struct gpu_group_request *request,
	struct webgpu_object **made,
	int *husk)
{
	const struct gpu_entry_request *asked;
	struct webgpu_command_group command;
	struct webgpu_binding_value *values;
	struct webgpu_tail tails[2];
	struct webgpu_object *layout;
	struct webgpu_object *handle;
	char copy[WEBGPU_CLIENT_LABEL_ROOM];
	uint32_t index;
	int status;

	/* The layout first. */
	layout = NULL;
	status = gpu_taken(reading, request->layout, GPU_OBJECT_GROUP_LAYOUT, device, &layout, husk);
	if (status != 0)
		return status;

	/* Then each buffer; the layer checks the ranges. */
	values = NULL;
	if (request->entries.count != 0U) {
		values = gpu_reading_memory(reading, (size_t)request->entries.count * sizeof(*values));
		if (values == NULL)
			return ENOMEM;
	}
	asked = request->entries.items;
	for (index = 0U; index < request->entries.count; index++) {
		values[index].binding = asked[index].binding;
		status = gpu_taken(reading, asked[index].resource.buffer, GPU_OBJECT_BUFFER, device, &values[index].resource, husk);
		if (status != 0)
			return status;
		values[index].offset = asked[index].resource.offset;
		values[index].size = UINT64_MAX;
		if (asked[index].resource.sized)
			values[index].size = asked[index].resource.size;
	}
	if (*husk)
		return 0;

	/* The new handle and the command. */
	handle = webgpu_object_make(WEBGPU_KIND_GROUP);
	if (handle == NULL) {
		webgpu_client_fail(device->record->client);
		return 0;
	}
	memset(&command, 0, sizeof(command));
	command.device = (struct webgpu_device *)(void *)device->handle;
	command.group = (struct webgpu_group *)(void *)handle;
	command.layout = (struct webgpu_group_layout *)(void *)layout;
	command.count = request->entries.count;
	tails[0].bytes = values;
	tails[0].size = (size_t)request->entries.count * sizeof(*values);
	tails[0].place = (uint32_t)offsetof(struct webgpu_command_group, values);
	webgpu_client_label_tail(&tails[1], request->object.label.bytes, copy, (uint32_t)offsetof(struct webgpu_command_group, label));
	webgpu_client_put(device->record->client, WEBGPU_OP_GROUP, &command, sizeof(command), tails, 2U);
	gpu_queued(device->record);

	/* Succeeded: the group is queued. */
	*made = handle;
	return 0;
}

/* Makes a compute pipeline whose errors go to the device's scopes. */
static int
gpu_compute_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	int status;

	status = gpu_pipeline_make(realm, reading, device, request, 0, result);

	/* Reports the pipeline or why there is none. */
	return status;
}

/* Makes a compute pipeline and the promise that answers with it. */
static int
gpu_compute_make_async(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const void *request,
	vm_value *result)
{
	int status;

	status = gpu_pipeline_make(realm, reading, device, request, 1, result);

	/* Reports the promise or why there is none. */
	return status;
}

/*
 * Makes a compute pipeline of the request, and gives it, or with async the
 * promise of it.  A husk's async request is rejected.
 */
static int
gpu_pipeline_make(
	struct vm_realm *realm,
	struct gpu_reading *reading,
	vm_value device,
	const struct gpu_compute_request *request,
	int async,
	vm_value *result)
{
	struct webgpu_stage_descriptor stage;
	struct webgpu_object *layout;
	struct webgpu_object *module;
	struct webgpu_object *handle;
	struct gpu_body *live;
	struct gpu_body *made;
	struct bind_window *window;
	struct gpu_window *held;
	uint64_t number;
	vm_value label;
	vm_value pipeline;
	int husk;
	int full;
	int error;
	size_t mark;
	int status;

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	vm_pin_argument(realm->heap, &device);
	label = VM_VALUE_UNDEFINED;
	pipeline = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &label);
	vm_pin_local(realm->heap, &pipeline);
	status = gpu_text_string(realm, request->base.object.label.bytes, request->base.object.label.length, &label);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The handles of the layout and of the module. */
	live = gpu_live_device(device);
	husk = live == NULL;
	layout = NULL;
	module = NULL;
	if (live != NULL && request->base.layout != 0U) {
		status = gpu_taken(reading, request->base.layout, GPU_OBJECT_PIPELINE_LAYOUT, live, &layout, &husk);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}
	if (live != NULL) {
		status = gpu_taken(reading, request->compute.module, GPU_OBJECT_SHADER_MODULE, live, &module, &husk);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* A promise needs a window to wait in, and room among its waits. */
	window = live == NULL ? NULL : live->window;
	if (async && (husk || window == NULL || window->detached)) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'createComputePipelineAsync' on 'GPUDevice': The device's window is gone.");
		return vm_pin_return(realm->heap, mark, status);
	}
	held = window == NULL ? NULL : window->webgpu;
	full = 0;
	if (async && held != NULL)
		full = gpu_wait_full(held);
	if (full) {
		status = bind_throw_dom(realm, "OperationError", "Failed to execute 'createComputePipelineAsync' on 'GPUDevice': Too many promises are pending.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The stage as the layer takes it, then the command. */
	handle = NULL;
	number = 0U;
	if (!husk) {
		memset(&stage, 0, sizeof(stage));
		stage.module = (struct webgpu_module *)(void *)module;
		status = gpu_stage_make(reading, &request->compute, &stage);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		handle = webgpu_object_make(WEBGPU_KIND_COMPUTE_PIPELINE);
		if (handle == NULL) {
			webgpu_client_fail(live->record->client);
			if (async)
				return vm_pin_return(realm->heap, mark, ENOMEM);
		}
	}
	if (handle != NULL) {
		error = webgpu_client_compute_pipeline_create(live->record->client, (struct webgpu_compute_pipeline *)(void *)handle,
		    (struct webgpu_device *)(void *)live->handle, (struct webgpu_pipeline_layout *)(void *)layout, &stage,
		    request->base.object.label.bytes, async ? &number : NULL);
		if (error != 0 && async && number == 0U) {
			webgpu_object_release(handle);
			return vm_pin_return(realm->heap, mark, ENOMEM);
		}
		gpu_queued(live->record);
	}

	/* The object, of the device. */
	status = gpu_child_make(realm, device, GPU_OBJECT_COMPUTE_PIPELINE, handle, label, &made, &pipeline);
	if (status != 0) {
		if (number != 0U)
			webgpu_client_settle(live->record->client, number);
		return vm_pin_return(realm->heap, mark, status);
	}

	/* Without a promise the object is the answer. */
	if (!async) {
		*result = pipeline;
		return vm_pin_return(realm->heap, mark, 0);
	}

	/* The promise, which keeps the pipeline until the device's thread answers. */
	status = gpu_wait_add(window->realm, live->record, number, pipeline, gpu_pipeline_settle, result);
	if (status != 0)
		webgpu_client_settle(live->record->client, number);

	/* Reports whether the promise waits. */
	return vm_pin_return(realm->heap, mark, status);
}

/*
 * Fills the layer's stage from the request.  The entry point's name and the
 * constants' names are in one text, which starts at offset 1 so that even an
 * empty name has a place.
 */
static int
gpu_stage_make(
	struct gpu_reading *reading,
	const struct gpu_stage_request *request,
	struct webgpu_stage_descriptor *stage)
{
	const struct gpu_entry *asked;
	struct webgpu_constant *constants;
	char *text;
	size_t total;
	size_t at;
	uint32_t index;
	int status;

	/* The room of the text; names longer together than a whole shader source are refused. */
	asked = request->constants.items;
	total = 1U + request->entry.length;
	for (index = 0U; index < request->constants.count && total <= WEBGPU_MODULE_SOURCE_MOST; index++)
		total += asked[index].key.length;
	if (total > WEBGPU_MODULE_SOURCE_MOST) {
		status = gpu_reading_refuse(reading, "has names that are too long");
		return status;
	}
	text = gpu_reading_memory(reading, total + 1U);
	if (text == NULL)
		return ENOMEM;
	constants = NULL;
	if (request->constants.count != 0U) {
		constants = gpu_reading_memory(reading, (size_t)request->constants.count * sizeof(*constants));
		if (constants == NULL)
			return ENOMEM;
	}

	/* The entry point's name, when the page gave one. */
	at = 1U;
	stage->entry = 0U;
	stage->entry_length = 0U;
	stage->entry_given = request->entry_given;
	if (request->entry_given) {
		stage->entry = (uint32_t)at;
		stage->entry_length = (uint32_t)request->entry.length;
		if (request->entry.length != 0U)
			memcpy(text + at, request->entry.bytes, request->entry.length);
		at += request->entry.length;
	}

	/* Each constant's name and value. */
	for (index = 0U; index < request->constants.count; index++) {
		constants[index].name = (uint32_t)at;
		constants[index].length = (uint32_t)asked[index].key.length;
		constants[index].value = *(const double *)asked[index].value;
		if (asked[index].key.length != 0U)
			memcpy(text + at, asked[index].key.bytes, asked[index].key.length);
		at += asked[index].key.length;
	}
	stage->text = text;
	stage->constants = constants;
	stage->constant_count = request->constants.count;

	/* Succeeded: the stage is filled. */
	return 0;
}

/* The device's body when commands of it may be queued; NULL for a husk. */
static struct gpu_body *
gpu_live_device(
	vm_value device)
{
	struct gpu_body *body;

	/* A device of a record that has a run. */
	body = gpu_body_of(device, GPU_OBJECT_DEVICE);
	if (body == NULL || body->record == NULL || body->handle == NULL || body->record->run == NULL)
		return NULL;

	/* Succeeded: the live device. */
	return body;
}

/*
 * Gives the handle of an object a reading kept, for a command of the device's
 * run; *husk is set for one whose window went.  A TypeError for one of another
 * run.
 */
static int
gpu_taken(
	struct gpu_reading *reading,
	uint32_t number,
	enum gpu_object_kind kind,
	const struct gpu_body *device,
	struct webgpu_object **handle,
	int *husk)
{
	const struct gpu_body *body;
	vm_value value;
	int status;

	/* The body of the kept value, whose kind the reading checked. */
	value = gpu_reading_kept(reading, number);
	body = gpu_body_of(value, kind);
	if (body == NULL) {
		*husk = 1;
		return 0;
	}

	/* A name of another run cannot go into this one. */
	if (body->record_number != 0U && body->record_number != device->record_number) {
		status = gpu_reading_refuse(reading, "is of another GPU");
		return status;
	}

	/* A husk has no handle to give. */
	if (body->record == NULL || body->handle == NULL) {
		*husk = 1;
		return 0;
	}
	*handle = body->handle;

	/* Succeeded: the handle. */
	return 0;
}

/* Keeps an object of a kind of a reading and writes its number. */
static int
gpu_keep_object(
	struct gpu_reading *reading,
	vm_value value,
	enum gpu_object_kind kind,
	const char *problem,
	void *place)
{
	const struct gpu_body *body;
	uint32_t number;
	int status;

	/* Only an object of the kind will do. */
	body = gpu_body_of(value, kind);
	if (body == NULL) {
		status = gpu_reading_refuse(reading, problem);
		return status;
	}
	status = gpu_reading_keep(reading, value, &number);
	if (status != 0)
		return status;
	memcpy(place, &number, sizeof(number));

	/* Succeeded: the number is in its place. */
	return 0;
}

/* (GPUPipelineLayout or GPUAutoLayoutMode): the number of the kept layout, or 0 for "auto". */
static int
gpu_read_layout(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	const struct gpu_body *body;
	struct vm_string *string;
	size_t mark;
	int automatic;
	int status;

	/* A pipeline layout is kept. */
	body = gpu_body_of(value, GPU_OBJECT_PIPELINE_LAYOUT);
	if (body != NULL) {
		status = gpu_keep_object(reading, value, GPU_OBJECT_PIPELINE_LAYOUT, "is not a GPUPipelineLayout", place);
		return status;
	}

	/* Anything else is a string, of which "auto" alone is a value. */
	mark = vm_pin_enter(reading->realm->heap);
	vm_pin_argument(reading->realm->heap, &value);
	status = vm_to_string(reading->realm, value, &string);
	if (status != 0)
		return vm_pin_return(reading->realm->heap, mark, status);
	automatic = vm_string_equal_ascii(string, "auto");
	if (!automatic) {
		status = gpu_reading_refuse(reading, "is not a GPUPipelineLayout or \"auto\"");
		return vm_pin_return(reading->realm->heap, mark, status);
	}
	memset(place, 0, sizeof(uint32_t));

	/* Succeeded: the layout is automatic. */
	return vm_pin_return(reading->realm->heap, mark, 0);
}

/* A GPUBindGroupLayout. */
static int
gpu_read_group_layout(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	int status;

	status = gpu_keep_object(reading, value, GPU_OBJECT_GROUP_LAYOUT, "is not a GPUBindGroupLayout", place);

	/* Reports what keeping it did. */
	return status;
}

/* A GPUBuffer. */
static int
gpu_read_buffer(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	int status;

	status = gpu_keep_object(reading, value, GPU_OBJECT_BUFFER, "is not a GPUBuffer", place);

	/* Reports what keeping it did. */
	return status;
}

/* A GPUShaderModule. */
static int
gpu_read_module(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	int status;

	status = gpu_keep_object(reading, value, GPU_OBJECT_SHADER_MODULE, "is not a GPUShaderModule", place);

	/* Reports what keeping it did. */
	return status;
}

/*
 * GPUBindingResource: a buffer, or else a GPUBufferBinding.  Further kinds of
 * resources are told apart here.
 */
static int
gpu_read_resource(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct gpu_resource_request *resource;
	const struct gpu_body *body;
	int status;

	/* A buffer is the whole of itself. */
	resource = place;
	body = gpu_body_of(value, GPU_OBJECT_BUFFER);
	if (body != NULL) {
		status = gpu_keep_object(reading, value, GPU_OBJECT_BUFFER, "is not a GPUBuffer", &resource->buffer);
		return status;
	}

	/* Anything else converts as the dictionary of a buffer's range. */
	status = gpu_reading_dictionary(reading, &gpu_binding_dictionary, value, resource);
	if (status != 0)
		return status;

	/* Succeeded: the range is read. */
	return 0;
}

/*
 * A GPUTextureFormat by the layer's names.  A name the layer does not know is
 * of a feature no device here has, which is a TypeError as an unknown one is.
 */
static int
gpu_read_format(
	struct gpu_reading *reading,
	vm_value value,
	void *place)
{
	struct vm_string *string;
	struct wb_buffer bytes;
	enum webgpu_format format;
	uint32_t number;
	size_t mark;
	int status;

	/* The string, as UTF-8. */
	mark = vm_pin_enter(reading->realm->heap);
	vm_pin_argument(reading->realm->heap, &value);
	status = vm_to_string(reading->realm, value, &string);
	if (status != 0)
		return vm_pin_return(reading->realm->heap, mark, status);
	wb_buffer_init(&bytes);
	status = vm_string_to_utf8(string, &bytes);
	if (status != 0) {
		wb_buffer_release(&bytes);
		return vm_pin_return(reading->realm->heap, mark, status);
	}

	/* The format of the name. */
	format = webgpu_format_find((const char *)bytes.data, bytes.length);
	wb_buffer_release(&bytes);
	if (format == WEBGPU_FORMAT_NONE) {
		status = gpu_reading_refuse(reading, "is not a texture format this device has");
		return vm_pin_return(reading->realm->heap, mark, status);
	}
	number = (uint32_t)format;
	memcpy(place, &number, sizeof(number));

	/* Succeeded: the format. */
	return vm_pin_return(reading->realm->heap, mark, 0);
}

/* The task of getCompilationInfo's answer: a GPUCompilationInfo of the messages. */
static int
gpu_info_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	struct gpu_body *info;
	struct vm_object *array;
	vm_value object;
	vm_value list;
	vm_value message;
	vm_value key;
	vm_value kept;
	uint32_t count;
	uint32_t index;
	size_t mark;
	int done;
	int status;

	UNUSED_PARAMETER(subject);

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	kept = promise;
	object = VM_VALUE_UNDEFINED;
	list = VM_VALUE_UNDEFINED;
	message = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_local(realm->heap, &object);
	vm_pin_local(realm->heap, &list);
	vm_pin_local(realm->heap, &message);

	/* The messages could not be copied. */
	if (event == NULL || event->error != WEBGPU_ERROR_NONE) {
		status = gpu_reject_dom(realm, kept, "OperationError", "Failed to execute 'getCompilationInfo' on 'GPUShaderModule': The messages could not be read.");
		return vm_pin_return(realm->heap, mark, status);
	}

	/* The info, its array of the messages, and no more messages than the data holds. */
	status = gpu_body_make(realm, GPU_OBJECT_COMPILATION_INFO, NULL, NULL, &info, &object);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	list = vm_value_cell(vm_array_create(realm->heap, realm->array_prototype));
	if (list == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	vm_write(realm->heap, &info->cell, &info->parts[GPU_OBJECT_COMPILATION_INFO], list);
	count = event->state;
	if (event->data == NULL || count > event->size / sizeof(struct webgpu_message))
		count = 0U;

	/* Each message, which the array cannot change. */
	for (index = 0U; index < count; index++) {
		status = gpu_message_object(realm, event->data, event->size, index, &message);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
		array = vm_object_of(list);
		status = vm_object_define(realm->heap, array, vm_value_int32((int32_t)index), message, VM_PROPERTY_ENUMERABLE);
		if (status != 0)
			return vm_pin_return(realm->heap, mark, status);
	}

	/* The array is frozen: its length cannot change and nothing is added. */
	key = vm_key_from_ascii(realm->heap, "length");
	if (key == VM_VALUE_EMPTY)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	status = vm_object_define(realm->heap, vm_object_of(list), key, vm_value_int32((int32_t)count), 0U);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_object_prevent_extensions(vm_object_of(list), &done);
	if (status == 0 && !done)
		status = EINVAL;
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_promise_resolve(realm, kept, object);

	/* Reports the settling. */
	return vm_pin_return(realm->heap, mark, status);
}

/* Makes the GPUCompilationMessage of the message at index of an INFORMATION reply's data. */
static int
gpu_message_object(
	struct vm_realm *realm,
	const unsigned char *data,
	size_t size,
	uint32_t index,
	vm_value *result)
{
	struct gpu_compilation_message *own;
	struct webgpu_message message;
	struct gpu_body *body;
	const char *text;
	const char *end;
	size_t length;
	vm_value string;
	vm_value object;
	size_t mark;
	int status;

	/* The message's fields, and its text within the data. */
	memcpy(&message, data + (size_t)index * sizeof(message), sizeof(message));
	text = "";
	length = 0U;
	if (message.text < size) {
		text = (const char *)data + message.text;
		end = memchr(text, '\0', size - message.text);
		length = end == NULL ? size - message.text : (size_t)(end - text);
	}

	/* Keeps in slots what is read after a call that may collect. */
	mark = vm_pin_enter(realm->heap);
	string = VM_VALUE_UNDEFINED;
	object = VM_VALUE_UNDEFINED;
	vm_pin_local(realm->heap, &string);
	vm_pin_local(realm->heap, &object);
	status = gpu_text_string(realm, text, length, &string);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);

	/* The object, whose body keeps the numbers and the string. */
	own = calloc(1U, sizeof(*own));
	if (own == NULL)
		return vm_pin_return(realm->heap, mark, ENOMEM);
	own->type = message.type;
	if ((unsigned)own->type > (unsigned)WEBGPU_MESSAGE_INFO)
		own->type = WEBGPU_MESSAGE_ERROR;
	own->line = message.line;
	own->column = message.column;
	own->offset = message.offset;
	own->length = message.length;
	status = gpu_body_make(realm, GPU_OBJECT_COMPILATION_MESSAGE, NULL, NULL, &body, &object);
	if (status != 0) {
		free(own);
		return vm_pin_return(realm->heap, mark, status);
	}
	body->own = own;
	vm_write(realm->heap, &body->cell, &body->parts[GPU_OBJECT_COMPILATION_MESSAGE], string);

	/* Succeeded: the message. */
	*result = object;
	return vm_pin_return(realm->heap, mark, 0);
}

/* The task of createComputePipelineAsync's answer. */
static int
gpu_pipeline_settle(
	struct vm_realm *realm,
	struct webgpu_event *event,
	vm_value subject,
	vm_value promise)
{
	const char *text;
	vm_value reason;
	vm_value kept;
	int internal;
	size_t mark;
	int status;

	/* A pipeline that was made, and what a lost device answers too. */
	if (event == NULL || event->error == WEBGPU_ERROR_NONE) {
		status = vm_promise_resolve(realm, promise, subject);
		return status;
	}

	/* The GPUPipelineError of why it was not made. */
	mark = vm_pin_enter(realm->heap);
	kept = promise;
	reason = VM_VALUE_UNDEFINED;
	vm_pin_argument(realm->heap, &kept);
	vm_pin_local(realm->heap, &reason);
	internal = event->error != WEBGPU_ERROR_VALIDATION;
	text = event->text == NULL ? "" : event->text;
	status = bind_gpu_pipeline_error(bind_window_of(realm), internal, text, &reason);
	if (status != 0)
		return vm_pin_return(realm->heap, mark, status);
	status = vm_promise_reject(realm, kept, reason);

	/* Reports the settling. */
	return vm_pin_return(realm->heap, mark, status);
}

/* The kind of the interface the running label accessor was made for. */
static int
gpu_callee_kind(
	struct vm_realm *realm,
	enum gpu_object_kind *kind)
{
	const struct surface_interface *entry;
	uint32_t number;
	uint32_t index;
	size_t row;
	int differs;
	int error;

	/* The interface of the function. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;

	/* Its row of the table. */
	for (row = 0; gpu_labelled[row].interface != NULL; row++) {
		differs = strcmp(gpu_labelled[row].interface, entry->name);
		if (differs == 0) {
			*kind = gpu_labelled[row].kind;
			return 0;
		}
	}

	/* An interface with no row has no label here. */
	return EINVAL;
}
