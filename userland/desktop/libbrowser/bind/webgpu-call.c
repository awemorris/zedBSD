/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The natives of bind/surface.inc for WebGPU: the operation, the getter or
 * the setter of an interface's member is found by the two names the running
 * function was made for.
 */

#include "bind/webgpu-internal.h"

#include "bind/surface.h"

#include <errno.h>
#include <string.h>

/* One operation, getter or setter and the native that is it; a row without a member is every member of the interface. */
struct gpu_native {
	const char *interface;
	const char *member;
	vm_native run;
};

/* The operations, constant for the life of the program. */
static const struct gpu_native gpu_operations[] = {
	{ "GPU", "getPreferredCanvasFormat", gpu_preferred_format },
	{ "GPU", "requestAdapter", gpu_request_adapter },
	{ "GPUAdapter", "requestDevice", gpu_request_device },
	{ "GPUBuffer", "destroy", gpu_buffer_destroy },
	{ "GPUBuffer", "getMappedRange", gpu_buffer_mapped_range },
	{ "GPUBuffer", "mapAsync", gpu_buffer_map_async },
	{ "GPUBuffer", "unmap", gpu_buffer_unmap },
	{ "GPUCommandEncoder", "beginComputePass", gpu_encoder_begin_compute_pass },
	{ "GPUCommandEncoder", "clearBuffer", gpu_encoder_clear_buffer },
	{ "GPUCommandEncoder", "copyBufferToBuffer", gpu_encoder_copy_buffer },
	{ "GPUCommandEncoder", "finish", gpu_encoder_finish },
	{ "GPUCommandEncoder", "insertDebugMarker", gpu_recorder_debug },
	{ "GPUCommandEncoder", "popDebugGroup", gpu_recorder_debug },
	{ "GPUCommandEncoder", "pushDebugGroup", gpu_recorder_debug },
	{ "GPUComputePassEncoder", "dispatchWorkgroups", gpu_pass_dispatch },
	{ "GPUComputePassEncoder", "dispatchWorkgroupsIndirect", gpu_pass_dispatch_indirect },
	{ "GPUComputePassEncoder", "end", gpu_pass_end },
	{ "GPUComputePassEncoder", "insertDebugMarker", gpu_recorder_debug },
	{ "GPUComputePassEncoder", "popDebugGroup", gpu_recorder_debug },
	{ "GPUComputePassEncoder", "pushDebugGroup", gpu_recorder_debug },
	{ "GPUComputePassEncoder", "setBindGroup", gpu_pass_set_bind_group },
	{ "GPUComputePassEncoder", "setPipeline", gpu_pass_set_pipeline },
	{ "GPUComputePipeline", "getBindGroupLayout", gpu_get_bind_group_layout },
	{ "GPUDevice", "createBindGroup", gpu_create_bind_group },
	{ "GPUDevice", "createBindGroupLayout", gpu_create_bind_group_layout },
	{ "GPUDevice", "createBuffer", gpu_create_buffer },
	{ "GPUDevice", "createCommandEncoder", gpu_create_command_encoder },
	{ "GPUDevice", "createComputePipeline", gpu_create_compute_pipeline },
	{ "GPUDevice", "createComputePipelineAsync", gpu_create_compute_pipeline_async },
	{ "GPUDevice", "createPipelineLayout", gpu_create_pipeline_layout },
	{ "GPUDevice", "createShaderModule", gpu_create_shader_module },
	{ "GPUDevice", "createTexture", gpu_create_texture },
	{ "GPUDevice", "destroy", gpu_device_destroy },
	{ "GPUDevice", "popErrorScope", gpu_pop_error_scope },
	{ "GPUDevice", "pushErrorScope", gpu_push_error_scope },
	{ "GPUQueue", "onSubmittedWorkDone", gpu_queue_work_done },
	{ "GPUQueue", "submit", gpu_queue_submit_call },
	{ "GPUQueue", "writeBuffer", gpu_queue_write_buffer_call },
	{ "GPUShaderModule", "getCompilationInfo", gpu_compilation_info },
	{ "GPUSupportedFeatures", "entries", gpu_setlike_entries },
	{ "GPUSupportedFeatures", "forEach", gpu_setlike_for_each },
	{ "GPUSupportedFeatures", "has", gpu_setlike_has },
	{ "GPUSupportedFeatures", "keys", gpu_setlike_values },
	{ "GPUSupportedFeatures", "values", gpu_setlike_values },
	{ "GPUTexture", "createView", gpu_create_view },
	{ "GPUTexture", "destroy", gpu_texture_destroy },
	{ NULL, NULL, NULL }
};

/* The getters of the attributes, constant for the life of the program. */
static const struct gpu_native gpu_getters[] = {
	{ "GPU", "wgslLanguageFeatures", gpu_language_features },
	{ "GPUAdapter", "features", gpu_adapter_features },
	{ "GPUAdapter", "info", gpu_adapter_info },
	{ "GPUAdapter", "limits", gpu_adapter_limits },
	{ "GPUAdapterInfo", NULL, gpu_info_member },
	{ "GPUBindGroup", "label", gpu_made_label },
	{ "GPUBindGroupLayout", "label", gpu_made_label },
	{ "GPUBuffer", "label", gpu_buffer_label },
	{ "GPUBuffer", NULL, gpu_buffer_member },
	{ "GPUCommandBuffer", "label", gpu_made_label },
	{ "GPUCommandEncoder", "label", gpu_made_label },
	{ "GPUCompilationInfo", "messages", gpu_info_messages },
	{ "GPUCompilationMessage", NULL, gpu_message_member },
	{ "GPUComputePassEncoder", "label", gpu_made_label },
	{ "GPUComputePipeline", "label", gpu_made_label },
	{ "GPUDevice", "adapterInfo", gpu_device_adapter_info },
	{ "GPUDevice", "features", gpu_device_features },
	{ "GPUDevice", "label", gpu_device_label },
	{ "GPUDevice", "limits", gpu_device_limits },
	{ "GPUDevice", "lost", gpu_device_lost },
	{ "GPUDevice", "onuncapturederror", gpu_uncaptured_handler },
	{ "GPUDevice", "queue", gpu_device_queue },
	{ "GPUDeviceLostInfo", NULL, gpu_lost_member },
	{ "GPUError", "message", gpu_error_message },
	{ "GPUPipelineLayout", "label", gpu_made_label },
	{ "GPUQueue", "label", gpu_queue_label },
	{ "GPUShaderModule", "label", gpu_made_label },
	{ "GPUSupportedFeatures", "size", gpu_setlike_size },
	{ "GPUSupportedLimits", NULL, gpu_limit_member },
	{ "GPUTexture", "label", gpu_made_label },
	{ "GPUTexture", NULL, gpu_texture_member },
	{ "GPUTextureView", "label", gpu_made_label },
	{ NULL, NULL, NULL }
};

/* The setters of the attributes, constant for the life of the program. */
static const struct gpu_native gpu_setters[] = {
	{ "GPUBindGroup", "label", gpu_made_label_set },
	{ "GPUBindGroupLayout", "label", gpu_made_label_set },
	{ "GPUBuffer", "label", gpu_buffer_label_set },
	{ "GPUCommandBuffer", "label", gpu_made_label_set },
	{ "GPUCommandEncoder", "label", gpu_made_label_set },
	{ "GPUComputePassEncoder", "label", gpu_made_label_set },
	{ "GPUComputePipeline", "label", gpu_made_label_set },
	{ "GPUDevice", "label", gpu_device_label_set },
	{ "GPUDevice", "onuncapturederror", gpu_uncaptured_handler_set },
	{ "GPUPipelineLayout", "label", gpu_made_label_set },
	{ "GPUQueue", "label", gpu_queue_label_set },
	{ "GPUShaderModule", "label", gpu_made_label_set },
	{ "GPUTexture", "label", gpu_made_label_set },
	{ "GPUTextureView", "label", gpu_made_label_set },
	{ NULL, NULL, NULL }
};

static int gpu_member_run(const struct gpu_native *table, struct vm_realm *realm, vm_value this_value, const vm_value *args, unsigned count, vm_value *result);

/*
 * Runs an operation of an interface of WebGPU.
 */
int
bind_webgpu_call(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The operation the function was made for. */
	status = gpu_member_run(gpu_operations, realm, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the operation ran. */
	return 0;
}

/*
 * Reads an attribute of an interface of WebGPU.
 */
int
bind_webgpu_get(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The attribute the function was made for. */
	status = gpu_member_run(gpu_getters, realm, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is read. */
	return 0;
}

/*
 * Sets an attribute of an interface of WebGPU.
 */
int
bind_webgpu_set(
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	int status;

	/* The attribute the function was made for. */
	status = gpu_member_run(gpu_setters, realm, this_value, args, count, result);
	if (status != 0)
		return status;

	/* Succeeded: the attribute is set. */
	return 0;
}

/* Runs the native of a table that the running function's two names say. */
static int
gpu_member_run(
	const struct gpu_native *table,
	struct vm_realm *realm,
	vm_value this_value,
	const vm_value *args,
	unsigned count,
	vm_value *result)
{
	const struct surface_interface *entry;
	const struct surface_member *member;
	uint32_t number;
	uint32_t index;
	int differs;
	int error;

	/* The interface and the member the function was made for. */
	error = bind_surface_callee(realm, &number, &index);
	if (error != 0)
		return error;
	entry = bind_surface_entry(number);
	if (entry == NULL)
		return EINVAL;
	member = bind_surface_entry_member(entry, index);
	if (member == NULL)
		return EINVAL;

	/* Its row of the table. */
	for (; table->interface != NULL; table++) {
		differs = strcmp(table->interface, entry->name);
		if (differs != 0)
			continue;
		if (table->member != NULL) {
			differs = strcmp(table->member, member->name);
			if (differs != 0)
				continue;
		}
		return table->run(realm, this_value, args, count, result);
	}

	/* A member with no row is not one this file knows. */
	return EINVAL;
}
