/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL context creation, lifetime management, and device-loss latching.
 */

#include "ocl-internal.h"

#include <stdlib.h>
#include <string.h>

/* Reports whether the context has been marked lost after a GPU failure. */
int
ocl_context_is_lost(
	cl_context context)
{
	int lost;

	pthread_mutex_lock(&context->lock);
	lost = context->lost;
	pthread_mutex_unlock(&context->lock);
	return lost;
}

/* Marks the context lost so all future commands return CL_OUT_OF_RESOURCES. */
void
ocl_context_mark_lost(
	cl_context context)
{
	pthread_mutex_lock(&context->lock);
	context->lost = 1;
	pthread_mutex_unlock(&context->lock);
}

CL_API_ENTRY cl_context CL_API_CALL
clCreateContext(
	const cl_context_properties *properties,
	cl_uint num_devices,
	const cl_device_id *devices,
	void (CL_CALLBACK *pfn_notify)(const char *, const void *, size_t, void *),
	void *user_data,
	cl_int *errcode_ret)
{
	cl_platform_id plat;
	cl_device_id dev;
	cl_context ctx;
	VkDeviceQueueCreateInfo qci;
	VkDeviceCreateInfo dci;
	const char *ext_name;
	float priority;
	VkResult res;
	size_t idx;
	size_t prop_count;
	int seen_platform;

	(void)pfn_notify;
	(void)user_data;

	if (devices == NULL || num_devices == 0U) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}
	if (num_devices != 1U) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_DEVICE;
		return NULL;
	}

	plat = ocl_platform_get();
	prop_count = 0U;
	seen_platform = 0;
	if (properties != NULL) {
		idx = 0U;
		while (properties[idx] != 0) {
			if (properties[idx] == (cl_context_properties)CL_CONTEXT_PLATFORM) {
				if (seen_platform != 0) {
					if (errcode_ret != NULL)
						*errcode_ret = CL_INVALID_PROPERTY;
					return NULL;
				}
				if ((cl_platform_id)(uintptr_t)properties[idx + 1U] != plat) {
					if (errcode_ret != NULL)
						*errcode_ret = CL_INVALID_PLATFORM;
					return NULL;
				}
				seen_platform = 1;
				idx += 2U;
			} else {
				if (errcode_ret != NULL)
					*errcode_ret = CL_INVALID_PROPERTY;
				return NULL;
			}
		}
		prop_count = idx + 1U;
	}

	dev = devices[0];
	if (dev == NULL || dev->magic != OCL_MAGIC_DEVICE) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_DEVICE;
		return NULL;
	}

	ctx = calloc(1U, sizeof(*ctx));
	if (ctx == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_HOST_MEMORY;
		return NULL;
	}
	if (prop_count != 0U) {
		ctx->properties = malloc(prop_count * sizeof(*ctx->properties));
		if (ctx->properties == NULL) {
			free(ctx);
			if (errcode_ret != NULL)
				*errcode_ret = CL_OUT_OF_HOST_MEMORY;
			return NULL;
		}
		memcpy(ctx->properties, properties, prop_count * sizeof(*ctx->properties));
		ctx->properties_count = prop_count;
	}
	ctx->magic = OCL_MAGIC_CONTEXT;
	ctx->refcount = 1U;
	ctx->device = dev;
	pthread_mutex_init(&ctx->lock, NULL);

	priority = 1.0f;
	memset(&qci, 0, sizeof(qci));
	qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	qci.queueFamilyIndex = dev->compute_family;
	qci.queueCount = 1U;
	qci.pQueuePriorities = &priority;

	ext_name = VK_ZEDBSD_NATIVE_COMPUTE_EXTENSION_NAME;
	memset(&dci, 0, sizeof(dci));
	dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	dci.queueCreateInfoCount = 1U;
	dci.pQueueCreateInfos = &qci;
	dci.enabledExtensionCount = 1U;
	dci.ppEnabledExtensionNames = &ext_name;

	res = vkCreateDevice(dev->phys, &dci, NULL, &ctx->vk_device);
	if (res != VK_SUCCESS || ctx->vk_device == VK_NULL_HANDLE) {
		pthread_mutex_destroy(&ctx->lock);
		free(ctx->properties);
		free(ctx);
		if (errcode_ret != NULL)
			*errcode_ret = (res == VK_ERROR_OUT_OF_HOST_MEMORY) ? CL_OUT_OF_HOST_MEMORY : CL_OUT_OF_RESOURCES;
		return NULL;
	}

	vkGetDeviceQueue(ctx->vk_device, dev->compute_family, 0U, &ctx->vk_queue);
	ctx->fn_create_pipeline = (PFN_vkCreateNativePipelineZEDBSD)
	    vkGetDeviceProcAddr(ctx->vk_device, "vkCreateNativePipelineZEDBSD");
	ctx->fn_get_buffer_addr = (PFN_vkGetBufferNativeAddressZEDBSD)
	    vkGetDeviceProcAddr(ctx->vk_device, "vkGetBufferNativeAddressZEDBSD");
	ctx->fn_cmd_dispatch_native = (PFN_vkCmdDispatchNativeZEDBSD)
	    vkGetDeviceProcAddr(ctx->vk_device, "vkCmdDispatchNativeZEDBSD");
	if (ctx->fn_create_pipeline == NULL ||
	    ctx->fn_get_buffer_addr == NULL ||
	    ctx->fn_cmd_dispatch_native == NULL) {
		vkDestroyDevice(ctx->vk_device, NULL);
		pthread_mutex_destroy(&ctx->lock);
		free(ctx->properties);
		free(ctx);
		if (errcode_ret != NULL)
			*errcode_ret = CL_DEVICE_NOT_AVAILABLE;
		return NULL;
	}

	if (errcode_ret != NULL)
		*errcode_ret = CL_SUCCESS;
	return ctx;
}

CL_API_ENTRY cl_int CL_API_CALL
clGetContextInfo(
	cl_context context,
	cl_context_info param_name,
	size_t param_value_size,
	void *param_value,
	size_t *param_value_size_ret)
{
	cl_uint u32;

	if (context == NULL || context->magic != OCL_MAGIC_CONTEXT)
		return CL_INVALID_CONTEXT;

	switch (param_name) {
	case CL_CONTEXT_REFERENCE_COUNT:
		pthread_mutex_lock(&context->lock);
		u32 = context->refcount;
		pthread_mutex_unlock(&context->lock);
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_CONTEXT_NUM_DEVICES:
		u32 = 1U;
		return ocl_copy_info(&u32, sizeof(u32), param_value_size, param_value, param_value_size_ret);
	case CL_CONTEXT_DEVICES:
		return ocl_copy_info(&context->device, sizeof(context->device), param_value_size, param_value, param_value_size_ret);
	case CL_CONTEXT_PROPERTIES:
		if (context->properties == NULL || context->properties_count == 0U)
			return ocl_copy_info(NULL, 0U, param_value_size, param_value, param_value_size_ret);
		return ocl_copy_info(context->properties,
		    context->properties_count * sizeof(*context->properties),
		    param_value_size, param_value, param_value_size_ret);
	default:
		return CL_INVALID_VALUE;
	}
}

CL_API_ENTRY cl_int CL_API_CALL
clRetainContext(
	cl_context context)
{
	if (context == NULL || context->magic != OCL_MAGIC_CONTEXT)
		return CL_INVALID_CONTEXT;

	pthread_mutex_lock(&context->lock);
	context->refcount++;
	pthread_mutex_unlock(&context->lock);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clReleaseContext(
	cl_context context)
{
	uint32_t remaining;

	if (context == NULL || context->magic != OCL_MAGIC_CONTEXT)
		return CL_INVALID_CONTEXT;

	pthread_mutex_lock(&context->lock);
	if (context->refcount > 0U)
		context->refcount--;
	remaining = context->refcount;
	pthread_mutex_unlock(&context->lock);

	if (remaining == 0U) {
		context->magic = 0U;
		if (context->vk_device != VK_NULL_HANDLE)
			vkDestroyDevice(context->vk_device, NULL);
		pthread_mutex_destroy(&context->lock);
		free(context->properties);
		free(context);
	}
	return CL_SUCCESS;
}
