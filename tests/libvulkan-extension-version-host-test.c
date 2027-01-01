/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * libvulkan extension dependencies, host test
 */

/*
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks which extensions vkCreateInstance and vkCreateDevice take without
 * the extensions they depend on.
 *
 * A dependency that became core in Vulkan 1.1 is met by an instance or a
 * device of that version; one that never did is asked for at every version.
 *
 * Built twice, with device.c (TEST_DEVICE) and with instance.c, whose
 * checks are static functions.
 */

#include <stdio.h>
#include <string.h>

#ifdef TEST_DEVICE
#include "userland/desktop/libvulkan/device.c"
#else
#include "userland/desktop/libvulkan/instance.c"
#endif

/* One request: the versions, what the instance enabled, the names asked for, and the answer. */
struct request_case {
	const char *name;
	uint32_t application;
	uint32_t physical;
	uint64_t instance_bits;
	const char *extensions[3];
	uint32_t count;
	VkResult expected;
};

static int cases_run(const struct request_case *cases, uint32_t count);
static VkResult case_result(const struct request_case *request);

#ifdef TEST_DEVICE
/* The device requests. */
static const struct request_case request_cases[] = {
	{ "fence fd alone, application 1.0", VK_API_VERSION_1_0, VK_API_VERSION_1_2, 0, { VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "fence fd alone, application 0", 0, VK_API_VERSION_1_2, 0, { VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "fence fd alone, device 1.0", VK_API_VERSION_1_1, VK_API_VERSION_1_0, 0, { VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "fence fd alone, 1.1", VK_API_VERSION_1_1, VK_API_VERSION_1_2, 0, { VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "fence fd alone, application 1.3", VK_MAKE_VERSION(1, 3, 5), VK_API_VERSION_1_1, 0, { VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "memory fd alone, 1.0", VK_API_VERSION_1_0, VK_API_VERSION_1_0, 0, { VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "memory fd alone, 1.1", VK_API_VERSION_1_1, VK_API_VERSION_1_1, 0, { VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "fence without the instance's, 1.0", VK_API_VERSION_1_0, VK_API_VERSION_1_0, 0, { VK_KHR_EXTERNAL_FENCE_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "fence with the instance's, 1.0", VK_API_VERSION_1_0, VK_API_VERSION_1_0, VULKAN_INSTANCE_EXTERNAL_FENCE, { VK_KHR_EXTERNAL_FENCE_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "fence without the instance's, 1.1", VK_API_VERSION_1_1, VK_API_VERSION_1_1, 0, { VK_KHR_EXTERNAL_FENCE_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "dedicated allocation alone, 1.0", VK_API_VERSION_1_0, VK_API_VERSION_1_0, 0, { VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "dedicated allocation alone, 1.1", VK_API_VERSION_1_1, VK_API_VERSION_1_1, 0, { VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "synchronization2 alone, 1.0", VK_API_VERSION_1_0, VK_API_VERSION_1_0, 0, { VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "synchronization2 alone, 1.1", VK_API_VERSION_1_1, VK_API_VERSION_1_1, 0, { VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "video queue without synchronization2, 1.2", VK_API_VERSION_1_2, VK_API_VERSION_1_2, 0, { VK_KHR_VIDEO_QUEUE_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "swapchain without the surface, 1.2", VK_API_VERSION_1_2, VK_API_VERSION_1_2, 0, { VK_KHR_SWAPCHAIN_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "maintenance without the surface's, 1.2", VK_API_VERSION_1_2, VK_API_VERSION_1_2, VULKAN_INSTANCE_SURFACE, { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME }, 2, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "maintenance without properties2, 1.0", VK_API_VERSION_1_0, VK_API_VERSION_1_0, VULKAN_INSTANCE_SURFACE | VULKAN_INSTANCE_SURFACE_MAINTENANCE1, { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME }, 2, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "maintenance without properties2, 1.1", VK_API_VERSION_1_1, VK_API_VERSION_1_1, VULKAN_INSTANCE_SURFACE | VULKAN_INSTANCE_SURFACE_MAINTENANCE1, { VK_KHR_SWAPCHAIN_EXTENSION_NAME, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME }, 2, VK_SUCCESS }
};

/* The device tells whether its context can complete work; this one can. */
VkBool32
vulkan_context_jobs_usable(
	const struct vulkan_context *context)
{
	(void)context;
	return VK_TRUE;
}
#else
/* The instance requests. */
static const struct request_case request_cases[] = {
	{ "fence capabilities alone, 1.0", VK_API_VERSION_1_0, 0, 0, { VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "fence capabilities alone, 1.1", VK_API_VERSION_1_1, 0, 0, { VK_KHR_EXTERNAL_FENCE_CAPABILITIES_EXTENSION_NAME }, 1, VK_SUCCESS },
	{ "memory capabilities alone, 1.0", VK_API_VERSION_1_0, 0, 0, { VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT },
	{ "memory capabilities with properties2, 1.0", VK_API_VERSION_1_0, 0, 0, { VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME }, 2, VK_SUCCESS },
	{ "display without the surface, 1.2", VK_API_VERSION_1_2, 0, 0, { VK_KHR_DISPLAY_EXTENSION_NAME }, 1, VK_ERROR_EXTENSION_NOT_PRESENT }
};
#endif

/* Runs every case; fails when one answers otherwise. */
int
main(void)
{
	int failures;

	failures = cases_run(request_cases, (uint32_t)(sizeof(request_cases) / sizeof(request_cases[0])));
	if (failures != 0) {
		printf("libvulkan-extension-version-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("libvulkan-extension-version-host-test: PASS\n");
	return 0;
}

/* Asks each case and prints the ones answered otherwise; returns how many. */
static int
cases_run(
	const struct request_case *cases,
	uint32_t count)
{
	VkResult answer;
	uint32_t index;
	int failures;

	failures = 0;
	for (index = 0; index < count; index++) {
		answer = case_result(&cases[index]);
		if (answer == cases[index].expected)
			continue;
		printf("FAIL %s: %d, not %d\n", cases[index].name, (int)answer, (int)cases[index].expected);
		failures++;
	}
	return failures;
}

#ifdef TEST_DEVICE
/* Asks a device for the case's extensions. */
static VkResult
case_result(
	const struct request_case *request)
{
	static struct VkInstance_T instance;
	static struct VkPhysicalDevice_T physical;
	VkDeviceCreateInfo info;
	VkDeviceQueueCreateInfo queue;
	VkQueueFamilyProperties family;
	uint64_t extensions;
	uint32_t queues;
	float priority;

	/* A device that offers every extension and one queue. */
	memset(&instance, 0, sizeof(instance));
	memset(&physical, 0, sizeof(physical));
	memset(&family, 0, sizeof(family));
	family.queueCount = 1;
	instance.api_version = request->application;
	instance.enabled_extensions = request->instance_bits;
	physical.instance = &instance;
	physical.properties.apiVersion = request->physical;
	physical.supported_extensions = ~(uint64_t)0;
	physical.queue_family_count = 1;
	physical.queue_families = &family;

	/* One queue and the case's names. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueCount = 1;
	queue.pQueuePriorities = &priority;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = request->count;
	info.ppEnabledExtensionNames = request->extensions;
	return device_validate(&physical, &info, &extensions, &queues);
}
#else
/* Asks an instance for the case's extensions. */
static VkResult
case_result(
	const struct request_case *request)
{
	VkInstanceCreateInfo info;
	uint64_t enabled;

	/* The check alone: an accepted vkCreateInstance goes on to open a GPU. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.enabledExtensionCount = request->count;
	info.ppEnabledExtensionNames = request->extensions;
	return instance_extensions(&info, request->application, &enabled);
}
#endif
