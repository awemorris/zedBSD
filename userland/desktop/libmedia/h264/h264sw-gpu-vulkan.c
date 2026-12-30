/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The images of the software H.264 decoder's pictures the GPU holds
 * (h264sw-gpu.h), from an export-only Vulkan device: no queue is used,
 * only image creation, dedicated memory exported as OPAQUE_FD and BLOB_FD,
 * its mapping and the planes' layouts.
 *
 * The device is made once in the process, on the first set, and kept.  It
 * is taken only on a GPU whose NV12 images the CPU may write through their
 * memory's mapping: Broadcom's V3D (the Raspberry Pi 4's and 5's), whose
 * NV12 images lie in linear rows in memory that is host-visible.  An image
 * is kept only when the kernel's description of its scanout capability
 * says linear rows at the planes' layout: the CPU then writes what the GPU
 * and the display read.  Anywhere else there is no set, and the decoder's
 * pictures are in the CPU's memory.
 */
#define VK_NO_PROTOTYPES
#include "h264sw-gpu.h"
#include "userland/desktop/libmedia/media-private.h"
#include "userland/desktop/libmedia/media-os.h"

#include <vulkan/vulkan_zedbsd.h>

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* Broadcom's PCI vendor ID, which the V3D's Vulkan driver reports. */
#define H264SW_VULKAN_VENDOR 0x14e4U

/* The physical devices and device extensions looked at, at most. */
#define H264SW_VULKAN_DEVICES 16U
#define H264SW_VULKAN_EXTENSIONS 1024U

/* The create flags of an image whose planes a program views in their own formats. */
#define H264SW_VULKAN_PLANE_FLAGS (VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT)

/* The entry points the device uses. */
struct h264sw_vulkan_functions {
	PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
	PFN_vkCreateInstance vkCreateInstance;
	PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices;
	PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties;
	PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties;
	PFN_vkEnumerateDeviceExtensionProperties vkEnumerateDeviceExtensionProperties;
	PFN_vkCreateDevice vkCreateDevice;
	PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr;
	PFN_vkCreateImage vkCreateImage;
	PFN_vkDestroyImage vkDestroyImage;
	PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements;
	PFN_vkGetImageSubresourceLayout vkGetImageSubresourceLayout;
	PFN_vkAllocateMemory vkAllocateMemory;
	PFN_vkFreeMemory vkFreeMemory;
	PFN_vkBindImageMemory vkBindImageMemory;
	PFN_vkMapMemory vkMapMemory;
	PFN_vkUnmapMemory vkUnmapMemory;
	PFN_vkFlushMappedMemoryRanges vkFlushMappedMemoryRanges;
	PFN_vkGetMemoryFdKHR vkGetMemoryFdKHR;
	VkResult (*vkGetMemoryImageDescriptorZEDBSD)(VkDevice, VkDeviceMemory, struct gpu_image_descriptor *);
};

/*
 * The process's export-only device, made once (h264sw_vulkan_once) and
 * then only read: error is 0 when it was made, else why not.
 */
struct h264sw_vulkan_device {
	int error;
	struct media_os_library *library;
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	struct h264sw_vulkan_functions fn;
};

/*
 * One set of images: their number, each image, its dedicated memory and
 * whether it is mapped, and whether the memory needs flushing (not
 * coherent).
 */
struct h264sw_vulkan_set {
	unsigned count;
	VkImage image[MEDIA_GPU_SLOTS];
	VkDeviceMemory memory[MEDIA_GPU_SLOTS];
	int mapped[MEDIA_GPU_SLOTS];
	int flush;
};

/* The process's device; written only by the once's call. */
static struct h264sw_vulkan_device h264sw_vulkan;

/* Makes the device the first time a set is asked for. */
static struct media_os_once h264sw_vulkan_once = MEDIA_OS_ONCE_INIT;

static void h264sw_vulkan_open(void);
static int h264sw_vulkan_instance(struct h264sw_vulkan_device *vulkan);
static int h264sw_vulkan_device(struct h264sw_vulkan_device *vulkan);
static int h264sw_vulkan_extensions(struct h264sw_vulkan_device *vulkan, VkPhysicalDevice physical);
static int h264sw_vulkan_function(struct h264sw_vulkan_device *vulkan, int instance, const char *name, void *slot);
static int h264sw_vulkan_image(struct h264sw_vulkan_device *vulkan, struct h264sw_vulkan_set *set, unsigned index, uint32_t width, uint32_t height, struct h264sw_gpu_images *images);
static int h264sw_vulkan_refused(const char *operation, int result);
static int h264sw_vulkan_scanout(struct h264sw_vulkan_device *vulkan, VkDeviceMemory memory, const struct h264sw_gpu_image *image, uint32_t width, uint32_t height, int *fd, struct gpu_image_descriptor *description);

/* The device extensions the export needs. */
static const char *const h264sw_vulkan_device_extensions[] = {
	VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
	VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
	VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
	VK_KHR_DEDICATED_ALLOCATION_EXTENSION_NAME
};

/*
 * Makes count NV12 images of width by height (even) with exported,
 * mapped memory, and describes them; ENODEV without a device this file
 * takes (said once), or another errno.
 */
int
h264sw_gpu_images_create(
	uint32_t width,
	uint32_t height,
	unsigned count,
	struct h264sw_gpu_images *images,
	void **set)
{
	struct h264sw_vulkan_set *made;
	unsigned index;
	unsigned closed;
	int error;

	/* The device, made once. */
	*set = NULL;
	error = media_os_once(&h264sw_vulkan_once, h264sw_vulkan_open);
	if (error != 0)
		return error;
	if (h264sw_vulkan.error != 0)
		return h264sw_vulkan.error;

	/* A set of a size the record takes. */
	if (count == 0U || count > MEDIA_GPU_SLOTS || width == 0U || height == 0U || ((width | height) & 1U) != 0U)
		return EINVAL;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Each image, its memory and handles. */
	memset(images, 0, sizeof(*images));
	images->width = width;
	images->height = height;
	for (index = 0U; index < count; index++) {
		/* One image; a failure frees the ones made and closes their handles. */
		images->image[index].fd = -1;
		images->image[index].scanout_fd = -1;
		error = h264sw_vulkan_image(&h264sw_vulkan, made, index, width, height, images);
		if (error != 0) {
			for (closed = 0U; closed <= index; closed++) {
				/* The handles of one image made before, or of the one that failed. */
				media_os_close_descriptor(images->image[closed].fd);
				media_os_close_descriptor(images->image[closed].scanout_fd);
			}
			h264sw_gpu_images_destroy(made);
			return error;
		}
	}

	/* Succeeded: the set and its description. */
	made->count = count;
	images->count = count;
	*set = made;
	return 0;
}

/* Makes one image's CPU writes visible to the GPU when its memory is not coherent. */
void
h264sw_gpu_images_flush(
	void *object,
	unsigned index)
{
	struct h264sw_vulkan_set *set;
	VkMappedMemoryRange range;

	/* Coherent memory needs nothing. */
	set = object;
	if (!set->flush)
		return;

	/* The whole memory of the image. */
	memset(&range, 0, sizeof(range));
	range.sType = VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE;
	range.memory = set->memory[index];
	range.size = VK_WHOLE_SIZE;
	(void)h264sw_vulkan.fn.vkFlushMappedMemoryRanges(h264sw_vulkan.device, 1U, &range);
}

/* Frees a set's images and memory (the handles were closed by its record). */
void
h264sw_gpu_images_destroy(
	void *object)
{
	struct h264sw_vulkan_set *set;
	unsigned index;

	/* Each image made, then its memory. */
	set = object;
	if (set == NULL)
		return;
	for (index = 0U; index < MEDIA_GPU_SLOTS; index++) {
		/* An image and memory that were made. */
		if (set->image[index] != VK_NULL_HANDLE)
			h264sw_vulkan.fn.vkDestroyImage(h264sw_vulkan.device, set->image[index], NULL);
		if (set->mapped[index])
			h264sw_vulkan.fn.vkUnmapMemory(h264sw_vulkan.device, set->memory[index]);
		if (set->memory[index] != VK_NULL_HANDLE)
			h264sw_vulkan.fn.vkFreeMemory(h264sw_vulkan.device, set->memory[index], NULL);
	}

	/* The set itself. */
	free(set);
}

/* Makes the process's device, or records why there is none (said once). */
static void
h264sw_vulkan_open(
	void)
{
	int error;

	/* The loader, the instance and a device this file takes. */
	error = media_os_vulkan_open(&h264sw_vulkan.library);
	if (error != 0 || h264sw_vulkan.library == NULL) {
		h264sw_vulkan.error = ENODEV;
		media_log("h264sw: no Vulkan loader for pictures the GPU holds");
		return;
	}
	error = h264sw_vulkan_instance(&h264sw_vulkan);
	if (error == 0)
		error = h264sw_vulkan_device(&h264sw_vulkan);
	if (error != 0) {
		h264sw_vulkan.error = error;
		media_log("h264sw: no GPU for pictures the GPU holds (%d)", error);
	}
}

/* Makes an instance with the export's capability queries, and its entry points. */
static int
h264sw_vulkan_instance(
	struct h264sw_vulkan_device *vulkan)
{
	static const char *const extensions[] = {"VK_KHR_get_physical_device_properties2", "VK_KHR_external_memory_capabilities"};
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	media_os_function symbol;
	VkResult result;
	int error;

	/* The global entry points from the loader. */
	symbol = media_os_library_symbol(vulkan->library, "vkGetInstanceProcAddr");
	if (symbol == NULL || sizeof(symbol) != sizeof(vulkan->fn.vkGetInstanceProcAddr))
		return ENODEV;
	memcpy(&vulkan->fn.vkGetInstanceProcAddr, &symbol, sizeof(symbol));
	error = h264sw_vulkan_function(vulkan, 1, "vkCreateInstance", &vulkan->fn.vkCreateInstance);
	if (error != 0)
		return error;

	/* A version-one instance with the two extensions. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "libmedia";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	info.enabledExtensionCount = 2U;
	info.ppEnabledExtensionNames = extensions;
	result = vulkan->fn.vkCreateInstance(&info, NULL, &vulkan->instance);
	if (result != VK_SUCCESS)
		return ENODEV;

	/* The instance's entry points. */
	error = h264sw_vulkan_function(vulkan, 1, "vkEnumeratePhysicalDevices", &vulkan->fn.vkEnumeratePhysicalDevices);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 1, "vkGetPhysicalDeviceProperties", &vulkan->fn.vkGetPhysicalDeviceProperties);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 1, "vkGetPhysicalDeviceMemoryProperties", &vulkan->fn.vkGetPhysicalDeviceMemoryProperties);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 1, "vkEnumerateDeviceExtensionProperties", &vulkan->fn.vkEnumerateDeviceExtensionProperties);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 1, "vkCreateDevice", &vulkan->fn.vkCreateDevice);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 1, "vkGetDeviceProcAddr", &vulkan->fn.vkGetDeviceProcAddr);
	if (error != 0)
		return error;

	/* Succeeded: the instance can look at its devices. */
	return 0;
}

/*
 * Makes the device on the first Broadcom GPU with the export's extensions:
 * one queue (none is used), the extensions, the entry points, and the
 * memory types.
 */
static int
h264sw_vulkan_device(
	struct h264sw_vulkan_device *vulkan)
{
	VkPhysicalDevice devices[H264SW_VULKAN_DEVICES];
	VkPhysicalDeviceProperties properties;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	media_os_function symbol;
	VkResult result;
	uint32_t count;
	uint32_t index;
	float priority;
	int error;

	/* The physical devices. */
	count = H264SW_VULKAN_DEVICES;
	result = vulkan->fn.vkEnumeratePhysicalDevices(vulkan->instance, &count, devices);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return ENODEV;

	/* The first Broadcom one with the extensions. */
	vulkan->physical = VK_NULL_HANDLE;
	for (index = 0U; index < count; index++) {
		/* Its vendor, then its extensions. */
		vulkan->fn.vkGetPhysicalDeviceProperties(devices[index], &properties);
		if (properties.vendorID != H264SW_VULKAN_VENDOR)
			continue;
		error = h264sw_vulkan_extensions(vulkan, devices[index]);
		if (error != 0)
			continue;
		vulkan->physical = devices[index];
		break;
	}
	if (vulkan->physical == VK_NULL_HANDLE)
		return ENODEV;

	/* The device, with one queue of the first family and the extensions. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = 0U;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1U;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = (uint32_t)(sizeof(h264sw_vulkan_device_extensions) / sizeof(h264sw_vulkan_device_extensions[0]));
	info.ppEnabledExtensionNames = h264sw_vulkan_device_extensions;
	result = vulkan->fn.vkCreateDevice(vulkan->physical, &info, NULL, &vulkan->device);
	if (result != VK_SUCCESS)
		return ENODEV;

	/* The device's entry points. */
	error = h264sw_vulkan_function(vulkan, 0, "vkCreateImage", &vulkan->fn.vkCreateImage);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkDestroyImage", &vulkan->fn.vkDestroyImage);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkGetImageMemoryRequirements", &vulkan->fn.vkGetImageMemoryRequirements);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkGetImageSubresourceLayout", &vulkan->fn.vkGetImageSubresourceLayout);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkAllocateMemory", &vulkan->fn.vkAllocateMemory);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkFreeMemory", &vulkan->fn.vkFreeMemory);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkBindImageMemory", &vulkan->fn.vkBindImageMemory);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkMapMemory", &vulkan->fn.vkMapMemory);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkUnmapMemory", &vulkan->fn.vkUnmapMemory);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkFlushMappedMemoryRanges", &vulkan->fn.vkFlushMappedMemoryRanges);
	if (error == 0)
		error = h264sw_vulkan_function(vulkan, 0, "vkGetMemoryFdKHR", &vulkan->fn.vkGetMemoryFdKHR);
	if (error != 0)
		return error;

	/* The description of a scanout capability, which zedBSD's libvulkan exports by name. */
	symbol = media_os_library_symbol(vulkan->library, "vkGetMemoryImageDescriptorZEDBSD");
	if (symbol == NULL)
		return ENODEV;
	memcpy(&vulkan->fn.vkGetMemoryImageDescriptorZEDBSD, &symbol, sizeof(symbol));

	/* Succeeded: the memory types, for the images' memory. */
	vulkan->fn.vkGetPhysicalDeviceMemoryProperties(vulkan->physical, &vulkan->memory);
	return 0;
}

/* Tells whether a physical device has every extension the export needs: 0 or ENODEV. */
static int
h264sw_vulkan_extensions(
	struct h264sw_vulkan_device *vulkan,
	VkPhysicalDevice physical)
{
	VkExtensionProperties *available;
	VkResult result;
	uint32_t count;
	uint32_t candidate;
	unsigned needed;
	unsigned found;
	int comparison;

	/* The device's extensions. */
	count = 0U;
	result = vulkan->fn.vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL);
	if (result != VK_SUCCESS || count == 0U || count > H264SW_VULKAN_EXTENSIONS)
		return ENODEV;
	available = calloc(count, sizeof(*available));
	if (available == NULL)
		return ENOMEM;
	result = vulkan->fn.vkEnumerateDeviceExtensionProperties(physical, NULL, &count, available);
	if (result != VK_SUCCESS) {
		free(available);
		return ENODEV;
	}

	/* Each needed one among them. */
	found = 0U;
	for (needed = 0U; needed < sizeof(h264sw_vulkan_device_extensions) / sizeof(h264sw_vulkan_device_extensions[0]); needed++) {
		for (candidate = 0U; candidate < count; candidate++) {
			/* The name, compared. */
			comparison = strcmp(available[candidate].extensionName, h264sw_vulkan_device_extensions[needed]);
			if (comparison != 0)
				continue;
			found++;
			break;
		}
	}
	free(available);

	/* Every one, or the device is not taken. */
	if (found != sizeof(h264sw_vulkan_device_extensions) / sizeof(h264sw_vulkan_device_extensions[0]))
		return ENODEV;

	/* Succeeded: the device can export. */
	return 0;
}

/* Looks up an instance (1) or device (0) entry point into its slot: 0 or ENODEV. */
static int
h264sw_vulkan_function(
	struct h264sw_vulkan_device *vulkan,
	int instance,
	const char *name,
	void *slot)
{
	PFN_vkVoidFunction address;

	/* From the instance or the device. */
	if (instance)
		address = vulkan->fn.vkGetInstanceProcAddr(vulkan->instance, name);
	else
		address = vulkan->fn.vkGetDeviceProcAddr(vulkan->device, name);
	if (address == NULL) {
		media_log("h264sw: no %s for pictures the GPU holds", name);
		return ENODEV;
	}

	/* Succeeded: the entry point, kept. */
	memcpy(slot, &address, sizeof(address));
	return 0;
}

/*
 * Makes one image of a set: an NV12 image sampled in its planes' formats,
 * its dedicated memory exported as OPAQUE_FD and BLOB_FD, bound and
 * mapped, its planes' layout, its handles and the kernel's description of
 * the scanout capability, which must be linear rows at that layout.
 * Returns 0 or an errno; the set keeps what was made.
 */
static int
h264sw_vulkan_image(
	struct h264sw_vulkan_device *vulkan,
	struct h264sw_vulkan_set *set,
	unsigned index,
	uint32_t width,
	uint32_t height,
	struct h264sw_gpu_images *images)
{
	VkExternalMemoryImageCreateInfo external;
	VkImageCreateInfo create;
	VkMemoryRequirements requirements;
	VkMemoryDedicatedAllocateInfo dedicated;
	VkExportMemoryAllocateInfo export_info;
	VkMemoryAllocateInfo allocate;
	VkMemoryGetFdInfoKHR get;
	VkImageSubresource subresource;
	VkSubresourceLayout plane0;
	VkSubresourceLayout plane1;
	struct h264sw_gpu_image *image;
	VkResult result;
	uint32_t type;
	uint32_t chosen;
	void *map;
	int error;

	/* The image, exportable, NV12 in optimal tiling (the V3D's linear rows). */
	image = &images->image[index];
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
	external.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT | VK_EXTERNAL_MEMORY_HANDLE_TYPE_BLOB_FD_BIT_ZEDBSD;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	create.pNext = &external;
	create.flags = H264SW_VULKAN_PLANE_FLAGS;
	create.imageType = VK_IMAGE_TYPE_2D;
	create.format = VK_FORMAT_G8_B8R8_2PLANE_420_UNORM;
	create.extent.width = width;
	create.extent.height = height;
	create.extent.depth = 1U;
	create.mipLevels = 1U;
	create.arrayLayers = 1U;
	create.samples = VK_SAMPLE_COUNT_1_BIT;
	create.tiling = VK_IMAGE_TILING_OPTIMAL;
	create.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vulkan->fn.vkCreateImage(vulkan->device, &create, NULL, &set->image[index]);
	if (result != VK_SUCCESS)
		return h264sw_vulkan_refused("vkCreateImage", (int)result);

	/* A memory type the image takes that the CPU can map. */
	vulkan->fn.vkGetImageMemoryRequirements(vulkan->device, set->image[index], &requirements);
	chosen = vulkan->memory.memoryTypeCount;
	for (type = 0U; type < vulkan->memory.memoryTypeCount; type++) {
		/* A type the image takes and the CPU maps. */
		if ((requirements.memoryTypeBits & (1U << type)) == 0U)
			continue;
		if ((vulkan->memory.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) == 0U)
			continue;
		chosen = type;
		break;
	}
	if (chosen == vulkan->memory.memoryTypeCount)
		return h264sw_vulkan_refused("a memory type the CPU maps", (int)requirements.memoryTypeBits);

	/* Its dedicated memory, exportable both ways. */
	memset(&dedicated, 0, sizeof(dedicated));
	dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO;
	dedicated.image = set->image[index];
	memset(&export_info, 0, sizeof(export_info));
	export_info.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
	export_info.pNext = &dedicated;
	export_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT | VK_EXTERNAL_MEMORY_HANDLE_TYPE_BLOB_FD_BIT_ZEDBSD;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &export_info;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = chosen;
	result = vulkan->fn.vkAllocateMemory(vulkan->device, &allocate, NULL, &set->memory[index]);
	if (result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_OUT_OF_DEVICE_MEMORY)
		return ENOMEM;
	if (result != VK_SUCCESS)
		return h264sw_vulkan_refused("vkAllocateMemory", (int)result);

	/* Bound, then mapped whole. */
	result = vulkan->fn.vkBindImageMemory(vulkan->device, set->image[index], set->memory[index], 0U);
	if (result != VK_SUCCESS)
		return h264sw_vulkan_refused("vkBindImageMemory", (int)result);
	map = NULL;
	result = vulkan->fn.vkMapMemory(vulkan->device, set->memory[index], 0U, VK_WHOLE_SIZE, 0U, &map);
	if (result != VK_SUCCESS || map == NULL)
		return h264sw_vulkan_refused("vkMapMemory", (int)result);
	image->map = map;
	set->mapped[index] = 1;
	if ((vulkan->memory.memoryTypes[chosen].propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) == 0U)
		set->flush = 1;

	/* The planes' layout. */
	memset(&plane0, 0, sizeof(plane0));
	memset(&plane1, 0, sizeof(plane1));
	memset(&subresource, 0, sizeof(subresource));
	subresource.aspectMask = VK_IMAGE_ASPECT_PLANE_0_BIT;
	vulkan->fn.vkGetImageSubresourceLayout(vulkan->device, set->image[index], &subresource, &plane0);
	subresource.aspectMask = VK_IMAGE_ASPECT_PLANE_1_BIT;
	vulkan->fn.vkGetImageSubresourceLayout(vulkan->device, set->image[index], &subresource, &plane1);
	image->y_offset = plane0.offset;
	image->uv_offset = plane1.offset;
	image->y_stride = (uint32_t)plane0.rowPitch;
	image->uv_stride = (uint32_t)plane1.rowPitch;
	if (image->y_stride < width ||
	    image->uv_stride < width ||
	    image->y_offset + (uint64_t)image->y_stride * height > requirements.size ||
	    image->uv_offset + (uint64_t)image->uv_stride * (height / 2U) > requirements.size)
		return h264sw_vulkan_refused("the planes' layout", (int)image->y_stride);

	/* The OPAQUE_FD handle, which a program imports to sample the image. */
	memset(&get, 0, sizeof(get));
	get.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	get.memory = set->memory[index];
	get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	image->fd = -1;
	result = vulkan->fn.vkGetMemoryFdKHR(vulkan->device, &get, &image->fd);
	if (result != VK_SUCCESS)
		return h264sw_vulkan_refused("vkGetMemoryFdKHR opaque", (int)result);

	/* The scanout capability, which also confirms the layout the CPU writes. */
	error = h264sw_vulkan_scanout(vulkan, set->memory[index], image, width, height, &image->scanout_fd, &image->scanout_image);
	if (error != 0)
		return error;

	/* Succeeded: the image, the same memory size and type for every one. */
	images->memory_bytes = requirements.size;
	images->memory_type = chosen;
	return 0;
}

/*
 * Exports an image's memory as a scanout capability (BLOB_FD) with the
 * kernel's description of it, which must be an NV12 picture in linear rows
 * at the planes' layout (else the CPU would not write what is read).
 * Returns 0 with the capability and its description, or ENOTSUP.
 */
static int
h264sw_vulkan_scanout(
	struct h264sw_vulkan_device *vulkan,
	VkDeviceMemory memory,
	const struct h264sw_gpu_image *image,
	uint32_t width,
	uint32_t height,
	int *fd,
	struct gpu_image_descriptor *description)
{
	VkMemoryGetFdInfoKHR get;
	VkResult result;
	uint64_t chroma;

	/* The capability. */
	*fd = -1;
	memset(&get, 0, sizeof(get));
	get.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	get.memory = memory;
	get.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_BLOB_FD_BIT_ZEDBSD;
	result = vulkan->fn.vkGetMemoryFdKHR(vulkan->device, &get, fd);
	if (result != VK_SUCCESS) {
		*fd = -1;
		return h264sw_vulkan_refused("vkGetMemoryFdKHR scanout", (int)result);
	}

	/* Its description, as the kernel recorded it. */
	memset(description, 0, sizeof(*description));
	result = vulkan->fn.vkGetMemoryImageDescriptorZEDBSD(vulkan->device, memory, description);
	if (result != VK_SUCCESS)
		return h264sw_vulkan_refused("vkGetMemoryImageDescriptorZEDBSD", (int)result);

	/* An NV12 picture of the image's size in linear rows, at the planes' layout. */
	chroma = (uint64_t)(description->layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK) << GPU_IMAGE_NV12_UV_OFFSET_SHIFT;
	if (chroma == 0U)
		chroma = (uint64_t)description->stride * description->height;
	if (description->format != GPU_PIXEL_NV12 ||
	    description->tiling != GPU_IMAGE_LINEAR ||
	    description->width != width ||
	    description->height != height ||
	    description->stride != image->y_stride ||
	    description->stride != image->uv_stride ||
	    description->offset != image->y_offset ||
	    description->offset + chroma != image->uv_offset) {
		media_log("h264sw: the scanout description (format %u tiling 0x%x %ux%u stride %u offset %llu CbCr %llu) is not the planes' layout (rows %u and %u, at %llu and %llu)",
			  description->format, description->tiling, description->width, description->height, description->stride,
			  (unsigned long long)description->offset, (unsigned long long)chroma, image->y_stride, image->uv_stride,
			  (unsigned long long)image->y_offset, (unsigned long long)image->uv_offset);
		return ENOTSUP;
	}

	/* Succeeded: the capability and the description agree with the layout. */
	return 0;
}

/* Says which step of making an image failed, with its result: ENOTSUP. */
static int
h264sw_vulkan_refused(
	const char *operation,
	int result)
{
	/* The step and its answer. */
	media_log("h264sw: %s failed (%d) for pictures the GPU holds", operation, result);

	/* Succeeded at saying it: the image is not made. */
	return ENOTSUP;
}
