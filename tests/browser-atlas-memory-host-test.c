/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stands in front of the Vulkan library and refuses an allocation as large as the texture atlas of the next size
 * (browser-atlas-memory-host-test.sh).
 */

#define _GNU_SOURCE

#include <vulkan/vulkan.h>

#include <dlfcn.h>
#include <stdio.h>

/* The bytes of an atlas of 4096 by 4096 texels, which is the one refused. */
#define REFUSED_BYTES	((VkDeviceSize)4096U * 4096U * 4U)

/*
 * Allocates memory of the device, unless it is as much as the larger atlas takes.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkAllocateMemory(
	VkDevice device,
	const VkMemoryAllocateInfo *info,
	const VkAllocationCallbacks *callbacks,
	VkDeviceMemory *memory)
{
	PFN_vkAllocateMemory next;
	VkResult error;

	/* The larger atlas finds no memory. */
	if (info->allocationSize >= REFUSED_BYTES) {
		fprintf(stderr, "refused %llu\n", (unsigned long long)info->allocationSize);
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	/* The library's own. */
	next = (PFN_vkAllocateMemory)dlsym(RTLD_NEXT, "vkAllocateMemory");
	error = next(device, info, callbacks, memory);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the memory is the caller's. */
	return VK_SUCCESS;
}
