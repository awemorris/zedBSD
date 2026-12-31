/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The maker of shared images and their import (share.h).  The maker is an
 * instance and a device of its own, which creates and exports memory and
 * submits nothing.  The device it opens is the one the pages are drawn with,
 * told by its identity and not by its place in the list or its name.
 */

#include "gpu/share.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most physical devices the maker looks at. */
#define SHARE_DEVICES		8U

/* The usage of a shared image: drawn into, sampled, and copied to and from. */
#define SHARE_USAGE		(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT)

/*
 * What tells one physical device from another: the UUIDs of the device and
 * its driver when the instance can ask for them, and always the vendor, the
 * device and the pipeline cache UUID of its properties.
 */
struct gpu_share_identity {
	int has_uuid;
	uint8_t device_uuid[VK_UUID_SIZE];
	uint8_t driver_uuid[VK_UUID_SIZE];
	uint32_t vendor;
	uint32_t device;
	uint8_t cache_uuid[VK_UUID_SIZE];
};

/*
 * The maker of shared images: its own instance and device, the memory types
 * of the physical device, the largest image it takes and the call that
 * exports.  It submits no work, so no drawer's shader can lose it.
 */
struct gpu_share {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkPhysicalDeviceMemoryProperties memory;
	VkExtent3D largest;
	PFN_vkGetMemoryFdKHR get_memory_fd;

	/* What tells the maker's physical device apart, for a user of an image to be matched with it. */
	struct gpu_share_identity identity;
};

const char *const gpu_share_extensions[GPU_SHARE_EXTENSIONS] = {
	VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME,
	VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME
};

const char *const gpu_share_instance_extensions[GPU_SHARE_INSTANCE_EXTENSIONS] = {
	VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
	VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME
};

static int share_error(VkResult error);
static int share_device_offers(VkPhysicalDevice physical);
static void share_identify(VkInstance instance, VkPhysicalDevice physical, struct gpu_share_identity *identity);
static int share_same(const struct gpu_share_identity *first, const struct gpu_share_identity *second);
static int share_supported(VkInstance instance, VkPhysicalDevice physical, VkExtent3D *largest);
static void share_image_info(uint32_t width, uint32_t height, VkExternalMemoryImageCreateInfo *external, VkImageCreateInfo *image);
static uint32_t share_memory_type(const VkPhysicalDeviceMemoryProperties *memory, uint32_t types);
static int share_instance(VkInstance *instance);
static int share_physical(struct gpu_share *share, const struct gpu_share_identity *wanted);
static int share_device(struct gpu_share *share);

/*
 * Opens the maker of shared images on the physical device a page is drawn
 * with: an instance and a device of its own on the physical device of the
 * same identity.
 */
int
gpu_share_open(
	VkInstance instance,
	VkPhysicalDevice physical,
	struct gpu_share **share)
{
	struct gpu_share_identity *wanted;
	int error;

	*share = NULL;

	/* The identity of the device the pages are drawn with. */
	wanted = gpu_share_identity_make(instance, physical);
	if (wanted == NULL)
		return ENOMEM;

	/* The maker on the device of that identity; the identity has done its work then. */
	error = gpu_share_open_identity(wanted, share);
	free(wanted);
	if (error != 0)
		return error;

	/* Succeeded: images can be made. */
	return 0;
}

/*
 * Takes what tells a physical device apart, through an instance that may be
 * destroyed afterwards.  NULL without memory; free frees it.
 */
struct gpu_share_identity *
gpu_share_identity_make(
	VkInstance instance,
	VkPhysicalDevice physical)
{
	struct gpu_share_identity *identity;

	/* The record the caller keeps. */
	identity = calloc(1U, sizeof(*identity));
	if (identity == NULL)
		return NULL;

	/* Asked of the device while its instance lives. */
	share_identify(instance, physical, identity);

	/* Succeeded: the identity is the caller's. */
	return identity;
}

/*
 * Opens the maker of shared images on the physical device of an identity
 * taken before; the instance it was taken through may be gone by now.
 */
int
gpu_share_open_identity(
	const struct gpu_share_identity *identity,
	struct gpu_share **share)
{
	struct gpu_share *made;
	int offered;
	int error;

	*share = NULL;

	/* The maker's instance names the two extensions it asks with. */
	offered = gpu_share_instance_offered();
	if (!offered)
		return ENOTSUP;
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* The maker's own instance, the physical device of that identity, and its device. */
	error = share_instance(&made->instance);
	if (error == 0)
		error = share_physical(made, identity);
	if (error == 0)
		error = share_device(made);
	if (error != 0) {
		gpu_share_close(made);
		return error;
	}

	/* Succeeded: images can be made. */
	*share = made;
	return 0;
}

/*
 * Closes the maker.  The images it made live on while a descriptor or an
 * importing device holds them.
 */
void
gpu_share_close(
	struct gpu_share *share)
{
	/* No maker. */
	if (share == NULL)
		return;

	/* The device before the instance it was made from. */
	if (share->device != VK_NULL_HANDLE)
		vkDestroyDevice(share->device, NULL);
	if (share->instance != VK_NULL_HANDLE)
		vkDestroyInstance(share->instance, NULL);
	free(share);
}

/*
 * Makes the memory of a shared image of a size and gives its layout and a
 * descriptor of it.
 */
int
gpu_share_make(
	struct gpu_share *share,
	uint32_t width,
	uint32_t height,
	struct gpu_share_layout *layout,
	int *descriptor)
{
	VkExternalMemoryImageCreateInfo external;
	VkImageCreateInfo image_info;
	VkExportMemoryAllocateInfo export_info;
	VkMemoryAllocateInfo allocate;
	VkMemoryGetFdInfoKHR get_fd;
	VkMemoryRequirements requirements;
	VkDeviceMemory memory;
	VkImage image;
	uint32_t type;
	int fd;
	VkResult result;

	*descriptor = -1;

	/* A size that is empty or past what the device takes. */
	if (width == 0U || height == 0U || width > share->largest.width || height > share->largest.height)
		return EINVAL;

	/* An image of the shared shape, only to learn what its memory must be. */
	share_image_info(width, height, &external, &image_info);
	result = vkCreateImage(share->device, &image_info, NULL, &image);
	if (result != VK_SUCCESS)
		return share_error(result);
	vkGetImageMemoryRequirements(share->device, image, &requirements);
	vkDestroyImage(share->device, image, NULL);
	type = share_memory_type(&share->memory, requirements.memoryTypeBits);
	if (type >= share->memory.memoryTypeCount)
		return ENOTSUP;

	/* The allocation that can be exported. */
	memset(&export_info, 0, sizeof(export_info));
	export_info.sType = VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO;
	export_info.handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &export_info;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	result = vkAllocateMemory(share->device, &allocate, NULL, &memory);
	if (result != VK_SUCCESS)
		return share_error(result);

	/* Its descriptor, which keeps the memory; the maker's own handle goes. */
	memset(&get_fd, 0, sizeof(get_fd));
	get_fd.sType = VK_STRUCTURE_TYPE_MEMORY_GET_FD_INFO_KHR;
	get_fd.memory = memory;
	get_fd.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	fd = -1;
	result = share->get_memory_fd(share->device, &get_fd, &fd);
	vkFreeMemory(share->device, memory, NULL);
	if (result != VK_SUCCESS)
		return share_error(result);

	/* Succeeded: the caller owns the descriptor. */
	layout->width = width;
	layout->height = height;
	layout->bytes = (uint64_t)requirements.size;
	layout->type = type;
	*descriptor = fd;
	return 0;
}

/*
 * The bytes of the largest heap of the maker's device.
 */
uint64_t
gpu_share_heap_bytes(
	const struct gpu_share *share)
{
	uint64_t largest;
	uint32_t index;

	/* The largest of the heaps the device tells of. */
	largest = 0U;
	for (index = 0U; index < share->memory.memoryHeapCount; index++) {
		if (share->memory.memoryHeaps[index].size > largest)
			largest = share->memory.memoryHeaps[index].size;
	}

	/* Succeeded: its bytes. */
	return largest;
}

/*
 * Tells whether the maker is on the physical device and driver of two UUIDs,
 * as another interface (OpenGL ES) reports them.
 */
int
gpu_share_same_device(
	const struct gpu_share *share,
	const uint8_t *device,
	const uint8_t *driver)
{
	int differs;

	/* A maker that does not know its own UUIDs matches nothing. */
	if (!share->identity.has_uuid)
		return 0;

	/* The device's and the driver's. */
	differs = memcmp(share->identity.device_uuid, device, VK_UUID_SIZE);
	if (differs != 0)
		return 0;
	differs = memcmp(share->identity.driver_uuid, driver, VK_UUID_SIZE);
	if (differs != 0)
		return 0;

	/* Succeeded: the same. */
	return 1;
}

/*
 * Tells whether the system's Vulkan offers both instance extensions that
 * sharing needs.
 */
int
gpu_share_instance_offered(
	void)
{
	VkExtensionProperties *properties;
	uint32_t count;
	uint32_t index;
	uint32_t other;
	uint32_t found;
	VkResult result;
	int differs;

	/* The extensions an instance may have. */
	count = 0U;
	result = vkEnumerateInstanceExtensionProperties(NULL, &count, NULL);
	if (result != VK_SUCCESS || count == 0U)
		return 0;
	properties = calloc(count, sizeof(properties[0]));
	if (properties == NULL)
		return 0;
	result = vkEnumerateInstanceExtensionProperties(NULL, &count, properties);
	if (result != VK_SUCCESS) {
		free(properties);
		return 0;
	}

	/* Each of the two, among them. */
	found = 0U;
	for (index = 0U; index < GPU_SHARE_INSTANCE_EXTENSIONS; index++) {
		for (other = 0U; other < count; other++) {
			differs = strcmp(properties[other].extensionName, gpu_share_instance_extensions[index]);
			if (differs == 0) {
				found++;
				break;
			}
		}
	}
	free(properties);
	if (found != GPU_SHARE_INSTANCE_EXTENSIONS)
		return 0;

	/* Succeeded: both are there. */
	return 1;
}

/*
 * Tells whether a device made on a physical device with the extensions
 * gpu_share_extensions names could import a shared image: the instance must
 * have the two instance extensions (it could not otherwise be asked).
 */
int
gpu_share_usable(
	VkInstance instance,
	VkPhysicalDevice physical)
{
	VkExtent3D largest;
	int offers;
	int supported;

	/* The device's extensions. */
	offers = share_device_offers(physical);
	if (!offers)
		return 0;

	/* The shared image's own format, which must be exportable and importable. */
	supported = share_supported(instance, physical, &largest);
	if (!supported)
		return 0;

	/* Succeeded: such a device can import. */
	return 1;
}

/*
 * Imports a shared image into a device made with the extensions of
 * gpu_share_extensions: an image of the shared shape bound to the imported
 * memory.  The descriptor stays the caller's.
 */
int
gpu_share_import(
	VkPhysicalDevice physical,
	VkDevice device,
	const struct gpu_share_layout *layout,
	int descriptor,
	VkImage *image,
	VkDeviceMemory *memory)
{
	VkExternalMemoryImageCreateInfo external;
	VkImageCreateInfo image_info;
	VkImportMemoryFdInfoKHR import;
	VkMemoryAllocateInfo allocate;
	VkMemoryRequirements requirements;
	VkPhysicalDeviceMemoryProperties types;
	PFN_vkVoidFunction offered;
	uint32_t bit;
	int duplicate;
	int error;
	VkResult result;

	*image = VK_NULL_HANDLE;
	*memory = VK_NULL_HANDLE;

	/* A device made without the extensions offers none of their calls. */
	offered = vkGetDeviceProcAddr(device, "vkGetMemoryFdKHR");
	if (offered == NULL)
		return ENOTSUP;

	/* A layout that names no image, or a memory type the device does not have. */
	vkGetPhysicalDeviceMemoryProperties(physical, &types);
	if (layout->width == 0U || layout->height == 0U || layout->bytes == 0U || layout->type >= types.memoryTypeCount)
		return EINVAL;
	if (descriptor < 0)
		return EINVAL;

	/* The image of the shared shape, whose memory must be what was made. */
	share_image_info(layout->width, layout->height, &external, &image_info);
	result = vkCreateImage(device, &image_info, NULL, image);
	if (result != VK_SUCCESS) {
		*image = VK_NULL_HANDLE;
		return share_error(result);
	}
	vkGetImageMemoryRequirements(device, *image, &requirements);
	bit = 1U << layout->type;
	if ((uint64_t)requirements.size != layout->bytes || (requirements.memoryTypeBits & bit) == 0U) {
		vkDestroyImage(device, *image, NULL);
		*image = VK_NULL_HANDLE;
		return EINVAL;
	}

	/* A copy of the descriptor for the import, which takes it when it succeeds. */
	error = gpu_share_duplicate(descriptor, &duplicate);
	if (error != 0) {
		vkDestroyImage(device, *image, NULL);
		*image = VK_NULL_HANDLE;
		return error;
	}
	memset(&import, 0, sizeof(import));
	import.sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR;
	import.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	import.fd = duplicate;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.pNext = &import;
	allocate.allocationSize = layout->bytes;
	allocate.memoryTypeIndex = layout->type;
	result = vkAllocateMemory(device, &allocate, NULL, memory);
	if (result != VK_SUCCESS) {
		gpu_share_discard(duplicate);
		vkDestroyImage(device, *image, NULL);
		*image = VK_NULL_HANDLE;
		*memory = VK_NULL_HANDLE;
		return share_error(result);
	}

	/* The image bound to the imported memory. */
	result = vkBindImageMemory(device, *image, *memory, 0U);
	if (result != VK_SUCCESS) {
		vkFreeMemory(device, *memory, NULL);
		vkDestroyImage(device, *image, NULL);
		*image = VK_NULL_HANDLE;
		*memory = VK_NULL_HANDLE;
		return share_error(result);
	}

	/* Succeeded: the image reads and writes the shared memory. */
	return 0;
}

/* The errno value of a Vulkan failure. */
static int
share_error(
	VkResult error)
{
	/* The host's or the device's memory ran short. */
	if (error == VK_ERROR_OUT_OF_HOST_MEMORY || error == VK_ERROR_OUT_OF_DEVICE_MEMORY)
		return ENOMEM;

	/* Something the device does not do. */
	if (error == VK_ERROR_FEATURE_NOT_PRESENT ||
	    error == VK_ERROR_FORMAT_NOT_SUPPORTED ||
	    error == VK_ERROR_EXTENSION_NOT_PRESENT)
		return ENOTSUP;

	/* Succeeded in naming it: any other failure of the device. */
	return EIO;
}

/* Tells whether a physical device has both device extensions of sharing. */
static int
share_device_offers(
	VkPhysicalDevice physical)
{
	VkExtensionProperties *properties;
	uint32_t count;
	uint32_t index;
	uint32_t other;
	uint32_t found;
	VkResult result;
	int differs;

	/* The extensions of the device. */
	count = 0U;
	result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL);
	if (result != VK_SUCCESS || count == 0U)
		return 0;
	properties = calloc(count, sizeof(properties[0]));
	if (properties == NULL)
		return 0;
	result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, properties);
	if (result != VK_SUCCESS) {
		free(properties);
		return 0;
	}

	/* Each of the two, among them. */
	found = 0U;
	for (index = 0U; index < GPU_SHARE_EXTENSIONS; index++) {
		for (other = 0U; other < count; other++) {
			differs = strcmp(properties[other].extensionName, gpu_share_extensions[index]);
			if (differs == 0) {
				found++;
				break;
			}
		}
	}
	free(properties);
	if (found != GPU_SHARE_EXTENSIONS)
		return 0;

	/* Succeeded: both are there. */
	return 1;
}

/*
 * Asks what tells a physical device apart, through an instance.  The UUIDs
 * are there only when the instance was made with the properties query
 * extension; an instance without it, or one that answers none, leaves them
 * out.
 */
static void
share_identify(
	VkInstance instance,
	VkPhysicalDevice physical,
	struct gpu_share_identity *identity)
{
	static const uint8_t none[VK_UUID_SIZE];
	PFN_vkGetPhysicalDeviceProperties2KHR query;
	VkPhysicalDeviceProperties properties;
	VkPhysicalDeviceProperties2 properties2;
	VkPhysicalDeviceIDProperties ids;
	int differs;

	/* The properties every instance has. */
	memset(identity, 0, sizeof(*identity));
	vkGetPhysicalDeviceProperties(physical, &properties);
	identity->vendor = properties.vendorID;
	identity->device = properties.deviceID;
	memcpy(identity->cache_uuid, properties.pipelineCacheUUID, VK_UUID_SIZE);

	/* The UUIDs, when the instance can be asked for them. */
	query = (PFN_vkGetPhysicalDeviceProperties2KHR)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties2KHR");
	if (query == NULL)
		return;
	memset(&ids, 0, sizeof(ids));
	ids.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES;
	memset(&properties2, 0, sizeof(properties2));
	properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
	properties2.pNext = &ids;
	query(physical, &properties2);

	/* An answer of all zeros says nothing. */
	differs = memcmp(ids.deviceUUID, none, VK_UUID_SIZE);
	if (differs == 0)
		return;
	memcpy(identity->device_uuid, ids.deviceUUID, VK_UUID_SIZE);
	memcpy(identity->driver_uuid, ids.driverUUID, VK_UUID_SIZE);
	identity->has_uuid = 1;
}

/* Tells whether two identities are of the same device and driver: by the UUIDs when both have them, else by the properties. */
static int
share_same(
	const struct gpu_share_identity *first,
	const struct gpu_share_identity *second)
{
	int differs;

	/* Both know their UUIDs. */
	if (first->has_uuid && second->has_uuid) {
		differs = memcmp(first->device_uuid, second->device_uuid, VK_UUID_SIZE);
		if (differs != 0)
			return 0;
		differs = memcmp(first->driver_uuid, second->driver_uuid, VK_UUID_SIZE);
		if (differs != 0)
			return 0;
		return 1;
	}

	/* Without them, the vendor, the device and the pipeline cache UUID (which names the driver's build). */
	if (first->vendor != second->vendor || first->device != second->device)
		return 0;
	differs = memcmp(first->cache_uuid, second->cache_uuid, VK_UUID_SIZE);
	if (differs != 0)
		return 0;

	/* Succeeded: the same. */
	return 1;
}

/*
 * Tells whether the shared image's format, tiling and usage can be exported
 * and imported as an opaque descriptor without a dedicated allocation, and
 * gives the largest such image.
 */
static int
share_supported(
	VkInstance instance,
	VkPhysicalDevice physical,
	VkExtent3D *largest)
{
	PFN_vkGetPhysicalDeviceImageFormatProperties2KHR query;
	VkPhysicalDeviceExternalImageFormatInfo external;
	VkPhysicalDeviceImageFormatInfo2 format;
	VkExternalImageFormatProperties external_properties;
	VkImageFormatProperties2 properties;
	VkExternalMemoryFeatureFlags features;
	VkExternalMemoryFeatureFlags wanted;
	VkResult result;

	/* An instance without the extension cannot be asked. */
	query = (PFN_vkGetPhysicalDeviceImageFormatProperties2KHR)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceImageFormatProperties2KHR");
	if (query == NULL)
		return 0;

	/* The question, with the descriptor's kind. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO;
	external.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(&format, 0, sizeof(format));
	format.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2;
	format.pNext = &external;
	format.format = VK_FORMAT_R8G8B8A8_UNORM;
	format.type = VK_IMAGE_TYPE_2D;
	format.tiling = VK_IMAGE_TILING_OPTIMAL;
	format.usage = SHARE_USAGE;
	memset(&external_properties, 0, sizeof(external_properties));
	external_properties.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2;
	properties.pNext = &external_properties;
	result = query(physical, &format, &properties);
	if (result != VK_SUCCESS)
		return 0;

	/* Both ways, and no allocation of its own for the image. */
	features = external_properties.externalMemoryProperties.externalMemoryFeatures;
	wanted = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
	if ((features & wanted) != wanted)
		return 0;
	if ((features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT) != 0U)
		return 0;

	/* Succeeded: images can be shared, up to this size. */
	*largest = properties.imageFormatProperties.maxExtent;
	return 1;
}

/* Fills the description of an image of the shared shape, with the external memory it is bound to. */
static void
share_image_info(
	uint32_t width,
	uint32_t height,
	VkExternalMemoryImageCreateInfo *external,
	VkImageCreateInfo *image)
{
	memset(external, 0, sizeof(*external));
	external->sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO;
	external->handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT;
	memset(image, 0, sizeof(*image));
	image->sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image->pNext = external;
	image->imageType = VK_IMAGE_TYPE_2D;
	image->format = VK_FORMAT_R8G8B8A8_UNORM;
	image->extent.width = width;
	image->extent.height = height;
	image->extent.depth = 1U;
	image->mipLevels = 1U;
	image->arrayLayers = 1U;
	image->samples = VK_SAMPLE_COUNT_1_BIT;
	image->tiling = VK_IMAGE_TILING_OPTIMAL;
	image->usage = SHARE_USAGE;
	image->sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image->initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
}

/*
 * The memory type of a shared image, the same one every user finds: the
 * lowest device-local type the image takes, else the lowest one it takes.
 * The count of types when it takes none.
 */
static uint32_t
share_memory_type(
	const VkPhysicalDeviceMemoryProperties *memory,
	uint32_t types)
{
	uint32_t index;
	uint32_t bit;

	/* The lowest device-local one. */
	for (index = 0U; index < memory->memoryTypeCount; index++) {
		bit = 1U << index;
		if ((types & bit) == 0U)
			continue;
		if ((memory->memoryTypes[index].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0U)
			return index;
	}

	/* The lowest one. */
	for (index = 0U; index < memory->memoryTypeCount; index++) {
		bit = 1U << index;
		if ((types & bit) != 0U)
			return index;
	}

	/* Succeeded in looking: none. */
	return memory->memoryTypeCount;
}

/* Makes the maker's own instance, which names the two extensions sharing needs. */
static int
share_instance(
	VkInstance *instance)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo create;
	VkResult result;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "browser shared images";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	create.pApplicationInfo = &application;
	create.enabledExtensionCount = GPU_SHARE_INSTANCE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_instance_extensions;
	result = vkCreateInstance(&create, NULL, instance);
	if (result != VK_SUCCESS) {
		*instance = VK_NULL_HANDLE;
		return share_error(result);
	}

	/* Succeeded: the instance is the maker's. */
	return 0;
}

/* Finds the physical device of the wanted identity on the maker's instance, which can share images; ENOTSUP when there is none. */
static int
share_physical(
	struct gpu_share *share,
	const struct gpu_share_identity *wanted)
{
	VkPhysicalDevice devices[SHARE_DEVICES];
	struct gpu_share_identity identity;
	uint32_t count;
	uint32_t index;
	VkResult result;
	int same;
	int offers;
	int supported;

	/* The physical devices (the first eight are enough). */
	count = SHARE_DEVICES;
	result = vkEnumeratePhysicalDevices(share->instance, &count, devices);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return share_error(result);

	/* The one of the same identity, which has to share images. */
	for (index = 0U; index < count; index++) {
		share_identify(share->instance, devices[index], &identity);
		same = share_same(wanted, &identity);
		if (!same)
			continue;
		offers = share_device_offers(devices[index]);
		if (!offers)
			return ENOTSUP;
		supported = share_supported(share->instance, devices[index], &share->largest);
		if (!supported)
			return ENOTSUP;

		/* Succeeded: this is the device the images are made on. */
		share->physical = devices[index];
		share->identity = identity;
		vkGetPhysicalDeviceMemoryProperties(devices[index], &share->memory);
		return 0;
	}

	/* The device the pages are drawn with is not among the maker's. */
	return ENOTSUP;
}

/* Makes the maker's device, with one queue it never uses, and finds the call that exports. */
static int
share_device(
	struct gpu_share *share)
{
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo create;
	float priority;
	VkResult result;

	/* A queue of the first family: a device cannot be made without one. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = 0U;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	create.queueCreateInfoCount = 1U;
	create.pQueueCreateInfos = &queue;
	create.enabledExtensionCount = GPU_SHARE_EXTENSIONS;
	create.ppEnabledExtensionNames = gpu_share_extensions;
	result = vkCreateDevice(share->physical, &create, NULL, &share->device);
	if (result != VK_SUCCESS) {
		share->device = VK_NULL_HANDLE;
		return share_error(result);
	}

	/* The export is a call of the extension. */
	share->get_memory_fd = (PFN_vkGetMemoryFdKHR)vkGetDeviceProcAddr(share->device, "vkGetMemoryFdKHR");
	if (share->get_memory_fd == NULL)
		return ENOTSUP;

	/* Succeeded: the maker's device is ready. */
	return 0;
}
