/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Owns logical devices and cached queues independently of application scenes.
 */

#include <stdlib.h>
#include <string.h>
#include "internal.h"
#include <uapi/gpu-job.h>

static VkResult device_validate(struct VkPhysicalDevice_T *physical, const VkDeviceCreateInfo *info, uint64_t *extensions, uint32_t *queues);
static VkResult device_create_remote(struct VkDevice_T *device, const VkDeviceCreateInfo *info);
static VkResult device_queue_remote(struct VkQueue_T *queue);
static void device_destroy_remote(struct VkDevice_T *device);
static void device_finish(struct VkDevice_T *device);
static VkResult queue_timeline_reserve(struct vulkan_context *context, uint32_t *timeline);
static void queue_timeline_release(struct vulkan_context *context, uint32_t timeline);

/*
 * Creates a standard logical device with exactly the requested features and queues.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDevice(
	VkPhysicalDevice physicalDevice,
	const VkDeviceCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkDevice *pDevice)
{
	struct VkPhysicalDevice_T *physical;
	struct VkDevice_T *device;
	struct VkQueue_T *queue;
	struct vulkan_object *object;
	const VkDeviceQueueCreateInfo *queue_info;
	const VkPhysicalDeviceFeatures *features;
	uint64_t extensions;
	uint32_t count;
	uint32_t family;
	uint32_t index;
	uint32_t created;
	size_t bytes;
	VkResult status;
	VkResult lost;
	int mutex_status;

	/* Validates supported capability and native family selection before remote side effects. */
	physical = vulkan_physical_device(physicalDevice);
	status = device_validate(physical, pCreateInfo, &extensions, &count);
	if (status != VK_SUCCESS)
		return status;

	/* The Vulkan 1.1 and 1.2 records chained to the creation, and the core features VkPhysicalDeviceFeatures2 carries. */
	status = vulkan_core11_device_check(physical, pCreateInfo, &features);
	if (status != VK_SUCCESS)
		return status;
	status = vulkan_core12_device_check(physical, pCreateInfo);
	if (status != VK_SUCCESS)
		return status;

	/*
	 * A device asked for after its namespace's session was lost is made on
	 * a new session (vulkan_instance_recover), so the loss of one device
	 * does not stay with every later one.
	 */
	lost = __atomic_load_n(&physical->object.context->error, __ATOMIC_ACQUIRE);
	if (lost != VK_SUCCESS) {
		status = vulkan_instance_recover(physical);
		if (status != VK_SUCCESS)
			return status;
	}

	/* Uses the logical device's allocator, with the instance policy as its fallback. */
	status = vulkan_object_alloc(sizeof(*device), __alignof__(struct VkDevice_T), VULKAN_OBJECT_DEVICE, &physical->object, physical->object.context, pAllocator, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &object);
	if (status != VK_SUCCESS)
		return status;

	/* Initializes device state before any queue object may reference its lifetime. */
	device = (struct VkDevice_T *)object;
	device->physical = physical;
	device->enabled_extensions = extensions;
	if (pCreateInfo->pEnabledFeatures != NULL)
		device->enabled_features = *pCreateInfo->pEnabledFeatures;
	if (features != NULL)
		device->enabled_features = *features;

	/* A failed private mutex allocation cannot leave an exposed device handle. */
	mutex_status = pthread_mutex_init(&device->mutex, NULL);
	if (mutex_status != 0) {
		vulkan_object_free(object);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* Reserves the device identity before encoding its output handle. */
	status = vulkan_object_reserve_id(object);
	if (status != VK_SUCCESS) {
		device_finish(device);
		return status;
	}

	/* Checks the dynamically sized queue pointer array on the active user ABI. */
	bytes = (size_t)count * sizeof(*device->queues);
	if (bytes / sizeof(*device->queues) != count) {
		device_finish(device);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* Allocates all queue ownership slots before creating a native logical device. */
	device->queues = vulkan_allocate(&device->object.allocator, bytes, __alignof__(void *), VK_SYSTEM_ALLOCATION_SCOPE_DEVICE);
	if (device->queues == NULL) {
		device_finish(device);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* Zeroed slots ensure a failed queue allocation has only one local cleanup path. */
	memset(device->queues, 0, bytes);
	created = 0;
	status = VK_SUCCESS;
	for (family = 0; family < pCreateInfo->queueCreateInfoCount; family++) {
		queue_info = &pCreateInfo->pQueueCreateInfos[family];

		/* Preallocates every requested queue and its protocol-specific timeline slot. */
		for (index = 0; index < queue_info->queueCount; index++) {
			status = vulkan_object_alloc(sizeof(*queue), __alignof__(struct VkQueue_T), VULKAN_OBJECT_QUEUE, &device->object, device->object.context, NULL, VK_SYSTEM_ALLOCATION_SCOPE_DEVICE, &object);
			if (status != VK_SUCCESS)
				break;

			/* Initializes the queue's private submission serialization before ownership transfer. */
			queue = (struct VkQueue_T *)object;
			queue->device = device;
			queue->family = queue_info->queueFamilyIndex;
			queue->index = index;
			mutex_status = pthread_mutex_init(&queue->mutex, NULL);
			if (mutex_status != 0) {
				vulkan_object_free(object);
				status = VK_ERROR_OUT_OF_HOST_MEMORY;
				break;
			}

			/* Transfers the fully initialized local queue into the device's rollback array. */
			device->queues[created++] = queue;
			device->queue_count = created;
			status = vulkan_object_reserve_id(object);
			if (status != VK_SUCCESS)
				break;

			/* Keeps timeline identities unique across logical devices sharing this GPU session. */
			status = queue_timeline_reserve(device->object.context, &queue->timeline_index);
			if (status != VK_SUCCESS)
				break;
		}

		/* Stops before reading additional create records after a resource shortage. */
		if (status != VK_SUCCESS)
			break;
	}

	/* No renderer device exists when local resource reservation fails. */
	if (status != VK_SUCCESS) {
		device_finish(device);
		return status;
	}

	/* Creates native queues using the caller's actual family counts and priorities. */
	status = device_create_remote(device, pCreateInfo);
	if (status != VK_SUCCESS) {
		device_finish(device);
		return status;
	}

	/* Retrieves each native queue exactly once as required by the pinned Venus protocol. */
	for (index = 0; index < device->queue_count; index++) {
		status = device_queue_remote(device->queues[index]);
		if (status != VK_SUCCESS)
			break;
	}

	/* Destroys the native device before releasing any reserved queue timeline on failure. */
	if (status != VK_SUCCESS) {
		device_destroy_remote(device);
		device_finish(device);
		return status;
	}

	/* Publishes the device only after every standard queue handle is locally cached. */
	status = vulkan_object_publish(&device->object);
	if (status != VK_SUCCESS) {
		device_destroy_remote(device);
		device_finish(device);
		return status;
	}

	/* Queue publication now gives ordinary device teardown a complete child list. */
	for (index = 0; index < device->queue_count; index++) {
		status = vulkan_object_publish(&device->queues[index]->object);
		if (status != VK_SUCCESS) {
			device_destroy_remote(device);
			device_finish(device);
			return status;
		}
	}

	/* The session counts the device, so a replaced session is shut only after its last one. */
	vulkan_context_device_add(device->object.context);

	/* The caller sees no partially created logical-device handle. */
	*pDevice = (VkDevice)device;

	/* Succeeded: every enabled feature and requested queue has a real native implementation. */
	return VK_SUCCESS;
}

/*
 * Destroys an externally synchronized logical device and its cached queue identities.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroyDevice(
	VkDevice device,
	const VkAllocationCallbacks *pAllocator)
{
	struct VkDevice_T *owner;
	struct vulkan_context *context;
	uint32_t index;

	/* Null device destruction has no local or remote lifetime to consume. */
	owner = vulkan_device(device);
	if (owner == NULL)
		return;
	context = owner->object.context;

	/* Uses this command's compatible allocation callbacks for device-scoped cleanup. */
	if (pAllocator != NULL) {
		owner->object.allocator.callbacks = *pAllocator;
		owner->object.allocator.has_callbacks = VK_TRUE;
	}

	/* Releases internal WSI resources while the native device can still service their destruction. */
	vulkan_wsi_device_finish(owner);

	/* Retires hidden native submission fences while their device can still destroy them. */
	for (index = 0; index < owner->queue_count; index++)
		vulkan_queue_finish(owner->queues[index]);

	/* Consumes the native device only after every private completion reference has retired. */
	device_destroy_remote(owner);
	device_finish(owner);

	/* The session has one device fewer; a replaced one is shut after its last. */
	vulkan_context_device_remove(context);

	/* Succeeded: the device and every implicitly owned queue have been consumed. */
	return;
}

/*
 * Returns the stable queue identity cached during successful logical-device creation.
 */
VKAPI_ATTR void VKAPI_CALL
vkGetDeviceQueue(
	VkDevice device,
	uint32_t queueFamilyIndex,
	uint32_t queueIndex,
	VkQueue *pQueue)
{
	struct VkDevice_T *owner;
	struct VkQueue_T *queue;
	uint32_t index;

	/* A repeated public lookup must never reinitialize a renderer queue's object ID. */
	owner = vulkan_device(device);
	for (index = 0; index < owner->queue_count; index++) {
		queue = owner->queues[index];

		/* Returns exactly the queue selected by the standard family and local index. */
		if (queue->family == queueFamilyIndex && queue->index == queueIndex) {
			*pQueue = (VkQueue)queue;
			return;
		}
	}

	/* A nonexistent queue violates valid usage and is never replaced by another family. */
	*pQueue = VK_NULL_HANDLE;

	/* Succeeded: the output cannot accidentally alias an unrelated valid queue. */
	return;
}

/* Validates feature support, selected local extensions, and queue-family capacities. */
static VkResult
device_validate(
	struct VkPhysicalDevice_T *physical,
	const VkDeviceCreateInfo *info,
	uint64_t *extensions,
	uint32_t *queues)
{
	VkBool32 requested[sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32)];
	VkBool32 available[sizeof(VkPhysicalDeviceFeatures) / sizeof(VkBool32)];
	const VkDeviceQueueCreateInfo *queue;
	const VkBaseInStructure *chain;
	const VkPhysicalDeviceVideoDecodeVP9FeaturesKHR *vp9;
	uint64_t bits;
	uint64_t met_bits;
	uint64_t instance_bits;
	uint32_t version;
	uint32_t total;
	uint32_t index;
	uint32_t earlier;
	int match;

	/* Refuses native device creation when the node and host give accepted work no kernel completion at all. */
	if (vulkan_context_jobs_usable(physical->object.context) == VK_FALSE)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* No unavailable legacy device layer can be silently enabled. */
	if (info->enabledLayerCount != 0)
		return VK_ERROR_LAYER_NOT_PRESENT;

	/* Copies scalar feature fields without aliasing the public structure through another type. */
	memset(requested, 0, sizeof(requested));
	if (info->pEnabledFeatures != NULL)
		memcpy(requested, info->pEnabledFeatures, sizeof(requested));

	/* Or those of a VkPhysicalDeviceFeatures2 chained instead (core11.c checks there is one place only). */
	for (chain = info->pNext; chain != NULL; chain = chain->pNext) {
		if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
			memcpy(requested, &((const VkPhysicalDeviceFeatures2 *)chain)->features, sizeof(requested));
	}

	/* Compares requested bits against this device snapshot, preserving caller storage. */
	memcpy(available, &physical->features, sizeof(available));

	/* Every requested feature must be exposed by this physical-device snapshot. */
	for (index = 0; index < sizeof(requested) / sizeof(requested[0]); index++) {
		/* Rejects enabling functionality that this same physical device did not advertise. */
		if (requested[index] && !available[index])
			return VK_ERROR_FEATURE_NOT_PRESENT;
	}

	/* Recognizes only local device extensions with complete implementation support. */
	bits = 0;
	for (index = 0; index < info->enabledExtensionCount; index++) {
		/* Recognizes the ordinary swapchain API before checking its local dependencies. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_SWAPCHAIN_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_SWAPCHAIN;
			continue;
		}

		/* Shared display swapchains remain a separately selected capability. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_DISPLAY_SWAPCHAIN_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_DISPLAY_SWAPCHAIN;
			continue;
		}

		/* Selects typed external allocation and fence handles without host fd leakage. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_EXTERNAL_MEMORY;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_EXTERNAL_MEMORY_FD;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_EXTERNAL_FENCE_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_EXTERNAL_FENCE;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_EXTERNAL_FENCE_FD;
			continue;
		}

		/* Selects the extensible memory requirement queries and the dedicated allocation. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_MEMORY_REQUIREMENTS2;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_DEDICATED_ALLOCATION;
			continue;
		}

		/* Selects the translated synchronization2 commands and the video decode chain. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_SYNCHRONIZATION2;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_QUEUE_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_VIDEO_QUEUE;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_DECODE_QUEUE_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_VIDEO_DECODE_QUEUE;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_DECODE_H264_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_VIDEO_DECODE_H264;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_DECODE_H265_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_VIDEO_DECODE_H265;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_DECODE_VP9_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_VIDEO_DECODE_VP9;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_ENCODE_QUEUE_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_VIDEO_ENCODE_QUEUE;
			continue;
		}
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_VIDEO_ENCODE_H264_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_VIDEO_ENCODE_H264;
			continue;
		}

		/* Selects the changed rectangles a present may name (the Wayland commit's damage, BUG-221). */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_KHR_INCREMENTAL_PRESENT_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_INCREMENTAL_PRESENT;
			continue;
		}

		/* Selects present fences, present modes, scaling and image release. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_SWAPCHAIN_MAINTENANCE1;
			continue;
		}

		/* Selects display power, hotplug and refresh events. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_EXT_DISPLAY_CONTROL_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_DISPLAY_CONTROL;
			continue;
		}

		/* Selects kernels built for the device's instruction set. */
		match = strcmp(info->ppEnabledExtensionNames[index], VK_ZEDBSD_NATIVE_COMPUTE_EXTENSION_NAME);
		if (match == 0) {
			bits |= VULKAN_DEVICE_NATIVE_COMPUTE;
			continue;
		}

		/* Does not forward renderer-private extensions as guest capabilities. */
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	}

	/* Enforces device support and instance-level WSI dependencies together. */
	if ((bits & physical->supported_extensions) != bits)
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* The VP9 decode feature cannot be asked of a device that does not decode VP9. */
	for (chain = info->pNext; chain != NULL; chain = chain->pNext) {
		/* The other feature records are checked above or by the renderer. */
		if (chain->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VIDEO_DECODE_VP9_FEATURES_KHR)
			continue;
		vp9 = (const VkPhysicalDeviceVideoDecodeVP9FeaturesKHR *)chain;
		if (vp9->videoDecodeVP9 && (physical->supported_extensions & VULKAN_DEVICE_VIDEO_DECODE_VP9) == 0)
			return VK_ERROR_FEATURE_NOT_PRESENT;
	}

	/* A device swapchain cannot outlive an absent instance surface capability. */
	if ((bits & VULKAN_DEVICE_SWAPCHAIN) && !(physical->instance->enabled_extensions & VULKAN_INSTANCE_SURFACE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* Shared direct-display swapchains need both the device and instance prerequisites. */
	if ((bits & VULKAN_DEVICE_DISPLAY_SWAPCHAIN) &&
	    (!(bits & VULKAN_DEVICE_SWAPCHAIN) ||
	     !(physical->instance->enabled_extensions & VULKAN_INSTANCE_DISPLAY)))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* Present regions describe swapchain presents only. */
	if ((bits & VULKAN_DEVICE_INCREMENTAL_PRESENT) && !(bits & VULKAN_DEVICE_SWAPCHAIN))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/*
	 * A dependency that became core in Vulkan 1.1 is met by a device of
	 * that version, so its extensions count as enabled there.  The
	 * device's own record keeps only what the application named.
	 *
	 * Rule referenced: the Vulkan specification, "Extension
	 * Dependencies" (a dependency promoted to a core version is met by
	 * that version).
	 */
	met_bits = bits;
	instance_bits = physical->instance->enabled_extensions;
	version = vulkan_physical_version(physical);
	if (version >= VK_MAKE_VERSION(1, 1, 0)) {
		instance_bits |= VULKAN_INSTANCE_PROPERTIES2 | VULKAN_INSTANCE_EXTERNAL_MEMORY | VULKAN_INSTANCE_EXTERNAL_FENCE;
		met_bits |= VULKAN_DEVICE_EXTERNAL_MEMORY | VULKAN_DEVICE_EXTERNAL_FENCE | VULKAN_DEVICE_MEMORY_REQUIREMENTS2;
	}

	/*
	 * Swapchain maintenance depends on the swapchain, on the instance's
	 * surface maintenance and on its extensible physical-device queries.
	 */
	if ((bits & VULKAN_DEVICE_SWAPCHAIN_MAINTENANCE1) &&
	    (!(bits & VULKAN_DEVICE_SWAPCHAIN) ||
	     !(instance_bits & VULKAN_INSTANCE_SURFACE_MAINTENANCE1) ||
	     !(instance_bits & VULKAN_INSTANCE_PROPERTIES2)))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* Display control depends on the swapchain and on the instance's surface counters. */
	if ((bits & VULKAN_DEVICE_DISPLAY_CONTROL) &&
	    (!(bits & VULKAN_DEVICE_SWAPCHAIN) ||
	     !(physical->instance->enabled_extensions & VULKAN_INSTANCE_SURFACE_COUNTER)))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* The external fd extensions have both device and instance dependencies. */
	if ((bits & VULKAN_DEVICE_EXTERNAL_MEMORY_FD) && !(met_bits & VULKAN_DEVICE_EXTERNAL_MEMORY))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_EXTERNAL_FENCE_FD) && !(met_bits & VULKAN_DEVICE_EXTERNAL_FENCE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_EXTERNAL_MEMORY) && !(instance_bits & VULKAN_INSTANCE_EXTERNAL_MEMORY))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_EXTERNAL_FENCE) && !(instance_bits & VULKAN_INSTANCE_EXTERNAL_FENCE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* A dedicated allocation reports its preference through the extensible requirement queries. */
	if ((bits & VULKAN_DEVICE_DEDICATED_ALLOCATION) && !(met_bits & VULKAN_DEVICE_MEMORY_REQUIREMENTS2))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/*
	 * Synchronization2 on a Vulkan 1.0 device depends on the instance's
	 * extensible physical-device queries, and each video extension on the
	 * one below it: decode H.264, H.265 or VP9, decode queue, video queue,
	 * then synchronization2.
	 */
	if ((bits & VULKAN_DEVICE_SYNCHRONIZATION2) && !(instance_bits & VULKAN_INSTANCE_PROPERTIES2))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_VIDEO_QUEUE) && !(bits & VULKAN_DEVICE_SYNCHRONIZATION2))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_VIDEO_DECODE_QUEUE) && !(bits & VULKAN_DEVICE_VIDEO_QUEUE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_VIDEO_DECODE_H264) && !(bits & VULKAN_DEVICE_VIDEO_DECODE_QUEUE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_VIDEO_DECODE_H265) && !(bits & VULKAN_DEVICE_VIDEO_DECODE_QUEUE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_VIDEO_DECODE_VP9) && !(bits & VULKAN_DEVICE_VIDEO_DECODE_QUEUE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_VIDEO_ENCODE_QUEUE) && !(bits & VULKAN_DEVICE_VIDEO_QUEUE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;
	if ((bits & VULKAN_DEVICE_VIDEO_ENCODE_H264) && !(bits & VULKAN_DEVICE_VIDEO_ENCODE_QUEUE))
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* Counts actual requested queues without imposing a library object-array ceiling. */
	total = 0;
	for (index = 0; index < info->queueCreateInfoCount; index++) {
		queue = &info->pQueueCreateInfos[index];

		/* A queue family must exist and contain every queue requested from it. */
		if (queue->queueFamilyIndex >= physical->queue_family_count || queue->queueCount == 0)
			return VK_ERROR_INITIALIZATION_FAILED;

		/* Keeps this family reservation within the stable reported native capacity. */
		if (queue->queueCount > physical->queue_families[queue->queueFamilyIndex].queueCount)
			return VK_ERROR_INITIALIZATION_FAILED;

		/* Core 1.0 permits one creation record for each selected queue family. */
		for (earlier = 0; earlier < index; earlier++) {
			if (info->pQueueCreateInfos[earlier].queueFamilyIndex == queue->queueFamilyIndex)
				return VK_ERROR_INITIALIZATION_FAILED;
		}

		/* Keeps total count arithmetic independent of the host pointer width. */
		if (queue->queueCount > UINT32_MAX - total)
			return VK_ERROR_OUT_OF_HOST_MEMORY;

		/* Reserves one local pointer and one renderer timeline for every requested queue. */
		total += queue->queueCount;
	}

	/* A logical device must request at least one actual native queue. */
	if (total == 0)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Publishes capability validation only after every request record passed. */
	*extensions = bits;
	*queues = total;

	/* Succeeded: local reservation and native creation may now proceed. */
	return VK_SUCCESS;
}

/* Creates one native logical device with renderer-independent local WSI extension selection. */
static VkResult
device_create_remote(
	struct VkDevice_T *device,
	const VkDeviceCreateInfo *info)
{
	VkDeviceCreateInfo create;
	struct vulkan_device_chain records;
	const VkBaseInStructure *chain;
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	VkBool32 present;
	uint64_t identity;

	/* Local presentation is implemented by this library rather than a native host surface. */
	create = *info;
	create.enabledLayerCount = 0;
	create.ppEnabledLayerNames = NULL;
	create.enabledExtensionCount = 0;
	create.ppEnabledExtensionNames = NULL;

	/*
	 * The core features go as pEnabledFeatures even when the caller chained
	 * them in VkPhysicalDeviceFeatures2; the chain is the library's own: the
	 * Vulkan 1.1 feature structures asked for and the renderer's part of the
	 * Vulkan 1.2 features, which the encoder forwards to a renderer that
	 * reads them.
	 */
	for (chain = info->pNext; chain != NULL; chain = chain->pNext) {
		if (chain->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2)
			create.pEnabledFeatures = &((const VkPhysicalDeviceFeatures2 *)chain)->features;
	}
	create.pNext = vulkan_core12_device_chain(device->physical, info, &records);

	/* Preserves real caller feature bits, queue priorities, and family indices. */
	vulkan_writer_init_for_object(&writer, &device->object);
	vulkan_command_begin(&writer, GPU_OP_CREATE_DEVICE);
	vulkan_write_u64(&writer, device->physical->object.wire_id);
	vulkan_write_u64(&writer, 1);
	vulkan_encode_VkDeviceCreateInfo(&writer, &create);
	vulkan_write_u64(&writer, 0);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u64(&writer, device->object.wire_id);
	status = vulkan_command_execute(device->object.context, &writer, 24, &reader, VK_TRUE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(device->object.context, &reader, status);
		return status;
	}

	/* Requires exactly the reserved logical-device identity in the successful reply. */
	present = vulkan_reply_pointer(&reader);
	identity = vulkan_read_u64(&reader);
	if (!present || identity != device->object.wire_id)
		reader.error = VK_ERROR_DEVICE_LOST;

	/* Rejects incomplete framing before completing native object creation. */
	status = vulkan_reply_finish(device->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: all native queues exist and await their single ID-assignment lookup. */
	return VK_SUCCESS;
}

/* Binds one cached queue identity to its reserved renderer timeline exactly once. */
static VkResult
device_queue_remote(
	struct VkQueue_T *queue)
{
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;
	VkBool32 present;
	uint64_t identity;

	/* Uses the required private GetDeviceQueue2 path while the public API remains 1.0. */
	vulkan_writer_init_for_object(&writer, &queue->object);
	vulkan_command_begin(&writer, GPU_OP_GET_DEVICE_QUEUE2);
	vulkan_write_u64(&writer, queue->device->object.wire_id);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u32(&writer, 1000145003U);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u32(&writer, GPU_OP_RECORD_QUEUE_TIMELINE);
	vulkan_write_u64(&writer, 0);
	vulkan_write_u32(&writer, queue->timeline_index);
	vulkan_write_u32(&writer, 0);
	vulkan_write_u32(&writer, queue->family);
	vulkan_write_u32(&writer, queue->index);
	vulkan_write_u64(&writer, 1);
	vulkan_write_u64(&writer, queue->object.wire_id);
	status = vulkan_command_execute(queue->object.context, &writer, 20, &reader, VK_FALSE);
	vulkan_writer_finish(&writer);
	if (status != VK_SUCCESS) {
		status = vulkan_reply_finish(queue->object.context, &reader, status);
		return status;
	}

	/* Verifies the output pointer and exact identity before caching a public queue. */
	present = vulkan_reply_pointer(&reader);
	identity = vulkan_read_u64(&reader);
	if (!present || identity != queue->object.wire_id)
		reader.error = VK_ERROR_DEVICE_LOST;

	/* Rejects incomplete framing before completing native object creation. */
	status = vulkan_reply_finish(queue->object.context, &reader, VK_SUCCESS);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: repeated public lookups can return the local queue without another wire call. */
	return VK_SUCCESS;
}

/* Consumes the native logical device before releasing timeline IDs for reuse. */
static void
device_destroy_remote(
	struct VkDevice_T *device)
{
	struct vulkan_writer writer;
	struct vulkan_reader reader;
	VkResult status;

	/* Device destruction has one identity and one deliberately null native allocator. */
	vulkan_writer_init_for_object(&writer, &device->object);
	vulkan_command_begin(&writer, GPU_OP_DESTROY_DEVICE);
	vulkan_write_u64(&writer, device->object.wire_id);
	vulkan_write_u64(&writer, 0);
	status = vulkan_command_execute(device->object.context, &writer, 4, &reader, VK_FALSE);
	vulkan_writer_finish(&writer);
	status = vulkan_reply_finish(device->object.context, &reader, status);

	/* Never reuse queue timelines while an unconsumed native device could still own them. */
	if (status != VK_SUCCESS)
		vulkan_context_error(device->object.context, VK_ERROR_DEVICE_LOST);

	/* Succeeded: the native device was consumed or the whole session is terminally lost. */
	return;
}

/* Releases initialized local queues and the device's own effective host allocations. */
static void
device_finish(
	struct VkDevice_T *device)
{
	struct VkQueue_T *queue;
	uint32_t index;
	int status;

	/* Every stored queue owns an initialized mutex, even during creation rollback. */
	for (index = 0; index < device->queue_count; index++) {
		queue = device->queues[index];
		queue_timeline_release(device->object.context, queue->timeline_index);
		status = pthread_mutex_destroy(&queue->mutex);
		if (status != 0)
			abort();

		/* Implicit queues use the current compatible device destruction allocator. */
		queue->object.allocator = device->object.allocator;
		vulkan_object_free(&queue->object);
	}

	/* Returns the dynamically allocated queue array after all queue references are gone. */
	vulkan_free(&device->object.allocator, device->queues);
	status = pthread_mutex_destroy(&device->mutex);
	if (status != 0)
		abort();

	/* Withdraws physical-device parent ownership before releasing the logical device. */
	vulkan_object_free(&device->object);

	/* Succeeded: the local device owns no remaining queue or allocation. */
	return;
}

/* Reserves one protocol-required unique queue timeline without an arbitrary object limit. */
static VkResult
queue_timeline_reserve(
	struct vulkan_context *context,
	uint32_t *timeline)
{
	uint64_t observed;
	uint64_t desired;
	uint64_t mask;
	uint32_t index;
	VkBool32 changed;

	/* Atomically competes with other logical-device creations on the same GPU session. */
	observed = __atomic_load_n(&context->queue_timelines, __ATOMIC_ACQUIRE);
	while (1) {
		/* Zero is reserved by the pinned renderer for its non-device command timeline. */
		for (index = 1; index < VULKAN_QUEUE_TIMELINE_COUNT; index++) {
			mask = UINT64_C(1) << index;
			if (!(observed & mask))
				break;
		}

		/* Exhaustion is a real renderer resource shortage, without modifying existing devices. */
		if (index == VULKAN_QUEUE_TIMELINE_COUNT)
			return VK_ERROR_OUT_OF_DEVICE_MEMORY;

		/* Publishes this reservation only if no concurrent creator consumed the same slot. */
		desired = observed | mask;
		changed = __atomic_compare_exchange_n(&context->queue_timelines, &observed, desired, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
		if (changed)
			break;
	}

	/* The caller releases this slot only after native device destruction or local rollback. */
	*timeline = index;

	/* Succeeded: this native queue owns a distinct usable renderer timeline. */
	return VK_SUCCESS;
}

/* Returns a consumed native timeline reservation without affecting other live queues. */
static void
queue_timeline_release(
	struct vulkan_context *context,
	uint32_t timeline)
{
	uint64_t mask;

	/* Partial creation may stop before a queue acquired any native timeline slot. */
	if (timeline == 0)
		return;

	/* Clears only the exact protocol slot associated with this consumed queue. */
	mask = UINT64_C(1) << timeline;
	__atomic_fetch_and(&context->queue_timelines, ~mask, __ATOMIC_ACQ_REL);

	/* Succeeded: later logical devices may reserve the now-unused renderer timeline. */
	return;
}
