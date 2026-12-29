/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenCL buffer objects backed by Vulkan storage buffers with native addresses.
 */

#include "ocl-internal.h"

#include <stdlib.h>
#include <string.h>

/* Flushes or invalidates non-coherent host-visible memory around CPU accesses. */
cl_int
ocl_mem_sync_host(
	cl_context ctx,
	cl_mem mem,
	int is_flush)
{
	VkMappedMemoryRange range;
	VkResult res;

	if (ctx->device->host_mem_coherent != 0)
		return CL_SUCCESS;

	memset(&range, 0, sizeof(range));
	range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
	range.memory = mem->memory;
	range.offset = 0U;
	range.size = VK_WHOLE_SIZE;

	pthread_mutex_lock(&ctx->lock);
	if (ctx->lost != 0) {
		pthread_mutex_unlock(&ctx->lock);
		return CL_OUT_OF_RESOURCES;
	}
	if (is_flush != 0)
		res = vkFlushMappedMemoryRanges(ctx->vk_device, 1U, &range);
	else
		res = vkInvalidateMappedMemoryRanges(ctx->vk_device, 1U, &range);
	pthread_mutex_unlock(&ctx->lock);

	if (res == VK_ERROR_DEVICE_LOST) {
		ocl_context_mark_lost(ctx);
		return CL_OUT_OF_RESOURCES;
	}
	if (res != VK_SUCCESS)
		return CL_OUT_OF_RESOURCES;
	return CL_SUCCESS;
}

CL_API_ENTRY cl_mem CL_API_CALL
clCreateBuffer(
	cl_context context,
	cl_mem_flags flags,
	size_t size,
	void *host_ptr,
	cl_int *errcode_ret)
{
	cl_mem mem;
	VkBufferCreateInfo bci;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo mai;
	VkResult res;
	cl_mem_flags allowed;
	cl_mem_flags rw_mask;
	cl_mem_flags host_access;
	cl_mem_flags host_mask;
	cl_int err;

	if (context == NULL || context->magic != OCL_MAGIC_CONTEXT) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_CONTEXT;
		return NULL;
	}
	if (ocl_context_is_lost(context)) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_RESOURCES;
		return NULL;
	}
	if (size == 0U || size > (size_t)context->device->global_mem_bytes) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_BUFFER_SIZE;
		return NULL;
	}

	allowed = CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_READ_ONLY |
	    CL_MEM_USE_HOST_PTR | CL_MEM_ALLOC_HOST_PTR | CL_MEM_COPY_HOST_PTR |
	    CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS;
	if ((flags & ~allowed) != 0ULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}
	rw_mask = flags & (CL_MEM_READ_WRITE | CL_MEM_WRITE_ONLY | CL_MEM_READ_ONLY);
	if (rw_mask != 0ULL && rw_mask != CL_MEM_READ_WRITE &&
	    rw_mask != CL_MEM_WRITE_ONLY && rw_mask != CL_MEM_READ_ONLY) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}
	host_access = flags & (CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS);
	if (host_access != 0ULL && host_access != CL_MEM_HOST_WRITE_ONLY &&
	    host_access != CL_MEM_HOST_READ_ONLY && host_access != CL_MEM_HOST_NO_ACCESS) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}
	if ((flags & CL_MEM_USE_HOST_PTR) != 0ULL &&
	    (flags & (CL_MEM_ALLOC_HOST_PTR | CL_MEM_COPY_HOST_PTR)) != 0ULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_VALUE;
		return NULL;
	}
	host_mask = flags & (CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR);
	if (host_mask != 0ULL && host_ptr == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_HOST_PTR;
		return NULL;
	}
	if (host_mask == 0ULL && host_ptr != NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_INVALID_HOST_PTR;
		return NULL;
	}

	mem = calloc(1U, sizeof(*mem));
	if (mem == NULL) {
		if (errcode_ret != NULL)
			*errcode_ret = CL_OUT_OF_HOST_MEMORY;
		return NULL;
	}
	mem->magic = OCL_MAGIC_MEM;
	mem->refcount = 1U;
	mem->context = context;
	mem->flags = flags;
	mem->size = size;
	pthread_mutex_init(&mem->lock, NULL);

	memset(&bci, 0, sizeof(bci));
	bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	bci.size = (VkDeviceSize)size;
	bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
	    VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
	    VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	pthread_mutex_lock(&context->lock);
	if (context->lost != 0) {
		pthread_mutex_unlock(&context->lock);
		err = CL_OUT_OF_RESOURCES;
		goto fail;
	}

	res = vkCreateBuffer(context->vk_device, &bci, NULL, &mem->buffer);
	if (res != VK_SUCCESS) {
		pthread_mutex_unlock(&context->lock);
		if (res == VK_ERROR_DEVICE_LOST) {
			ocl_context_mark_lost(context);
			err = CL_OUT_OF_RESOURCES;
		} else {
			err = (res == VK_ERROR_OUT_OF_HOST_MEMORY) ? CL_OUT_OF_HOST_MEMORY : CL_MEM_OBJECT_ALLOCATION_FAILURE;
		}
		goto fail;
	}

	memset(&req, 0, sizeof(req));
	vkGetBufferMemoryRequirements(context->vk_device, mem->buffer, &req);
	if (req.size < (VkDeviceSize)size)
		req.size = (VkDeviceSize)size;

	memset(&mai, 0, sizeof(mai));
	mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	mai.allocationSize = req.size;
	mai.memoryTypeIndex = context->device->host_mem_type;

	res = vkAllocateMemory(context->vk_device, &mai, NULL, &mem->memory);
	if (res != VK_SUCCESS) {
		vkDestroyBuffer(context->vk_device, mem->buffer, NULL);
		pthread_mutex_unlock(&context->lock);
		if (res == VK_ERROR_DEVICE_LOST) {
			ocl_context_mark_lost(context);
			err = CL_OUT_OF_RESOURCES;
		} else {
			err = (res == VK_ERROR_OUT_OF_HOST_MEMORY) ? CL_OUT_OF_HOST_MEMORY : CL_MEM_OBJECT_ALLOCATION_FAILURE;
		}
		goto fail;
	}

	res = vkBindBufferMemory(context->vk_device, mem->buffer, mem->memory, 0U);
	if (res != VK_SUCCESS) {
		vkFreeMemory(context->vk_device, mem->memory, NULL);
		vkDestroyBuffer(context->vk_device, mem->buffer, NULL);
		pthread_mutex_unlock(&context->lock);
		if (res == VK_ERROR_DEVICE_LOST) {
			ocl_context_mark_lost(context);
			err = CL_OUT_OF_RESOURCES;
		} else {
			err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
		}
		goto fail;
	}

	res = context->fn_get_buffer_addr(context->vk_device, mem->buffer, &mem->gpu_addr);
	if (res != VK_SUCCESS || mem->gpu_addr == 0ULL) {
		vkFreeMemory(context->vk_device, mem->memory, NULL);
		vkDestroyBuffer(context->vk_device, mem->buffer, NULL);
		pthread_mutex_unlock(&context->lock);
		if (res == VK_ERROR_DEVICE_LOST) {
			ocl_context_mark_lost(context);
			err = CL_OUT_OF_RESOURCES;
		} else {
			err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
		}
		goto fail;
	}

	res = vkMapMemory(context->vk_device, mem->memory, 0U, req.size, 0U, &mem->mapped);
	if (res != VK_SUCCESS || mem->mapped == NULL) {
		vkFreeMemory(context->vk_device, mem->memory, NULL);
		vkDestroyBuffer(context->vk_device, mem->buffer, NULL);
		pthread_mutex_unlock(&context->lock);
		if (res == VK_ERROR_DEVICE_LOST) {
			ocl_context_mark_lost(context);
			err = CL_OUT_OF_RESOURCES;
		} else {
			err = CL_MEM_OBJECT_ALLOCATION_FAILURE;
		}
		goto fail;
	}
	pthread_mutex_unlock(&context->lock);

	if ((flags & (CL_MEM_COPY_HOST_PTR | CL_MEM_USE_HOST_PTR)) != 0ULL && host_ptr != NULL) {
		memcpy(mem->mapped, host_ptr, size);
		err = ocl_mem_sync_host(context, mem, 1);
		if (err != CL_SUCCESS) {
			pthread_mutex_lock(&context->lock);
			vkUnmapMemory(context->vk_device, mem->memory);
			vkFreeMemory(context->vk_device, mem->memory, NULL);
			vkDestroyBuffer(context->vk_device, mem->buffer, NULL);
			pthread_mutex_unlock(&context->lock);
			goto fail;
		}
	}

	(void)clRetainContext(context);
	if (errcode_ret != NULL)
		*errcode_ret = CL_SUCCESS;
	return mem;

fail:
	pthread_mutex_destroy(&mem->lock);
	free(mem);
	if (errcode_ret != NULL)
		*errcode_ret = err;
	return NULL;
}

CL_API_ENTRY cl_int CL_API_CALL
clRetainMemObject(
	cl_mem memobj)
{
	if (memobj == NULL || memobj->magic != OCL_MAGIC_MEM)
		return CL_INVALID_MEM_OBJECT;

	pthread_mutex_lock(&memobj->lock);
	memobj->refcount++;
	pthread_mutex_unlock(&memobj->lock);
	return CL_SUCCESS;
}

CL_API_ENTRY cl_int CL_API_CALL
clReleaseMemObject(
	cl_mem memobj)
{
	uint32_t remaining;
	cl_context ctx;

	if (memobj == NULL || memobj->magic != OCL_MAGIC_MEM)
		return CL_INVALID_MEM_OBJECT;

	pthread_mutex_lock(&memobj->lock);
	if (memobj->refcount > 0U)
		memobj->refcount--;
	remaining = memobj->refcount;
	pthread_mutex_unlock(&memobj->lock);

	if (remaining == 0U) {
		ctx = memobj->context;
		memobj->magic = 0U;
		pthread_mutex_lock(&ctx->lock);
		if (memobj->mapped != NULL)
			vkUnmapMemory(ctx->vk_device, memobj->memory);
		if (memobj->buffer != VK_NULL_HANDLE)
			vkDestroyBuffer(ctx->vk_device, memobj->buffer, NULL);
		if (memobj->memory != VK_NULL_HANDLE)
			vkFreeMemory(ctx->vk_device, memobj->memory, NULL);
		pthread_mutex_unlock(&ctx->lock);
		pthread_mutex_destroy(&memobj->lock);
		free(memobj);
		(void)clReleaseContext(ctx);
	}
	return CL_SUCCESS;
}
