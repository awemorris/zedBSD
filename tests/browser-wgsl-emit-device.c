/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Running a SPIR-V module on the host's lavapipe (see
 * browser-wgsl-emit-device.h).  One instance and device serve the whole test;
 * each run makes its own objects and destroys them.
 */

#include "browser-wgsl-emit-device.h"

#include <vulkan/vulkan.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most descriptor sets, resources and vertex inputs one run has. */
#define DEVICE_SETS		4U
#define DEVICE_RESOURCES	16U
#define DEVICE_INPUTS		8U

/* The most mip levels a picture of a run has. */
#define DEVICE_LEVELS		16U

/* The picture's width and height. */
#define DEVICE_PICTURE		16U

/* How long one submit is waited for: ten seconds. */
#define DEVICE_WAIT_NS		10000000000ULL

/* The validation layer's name. */
#define DEVICE_LAYER		"VK_LAYER_KHRONOS_validation"

/* A host-visible buffer and its mapping. */
struct device_buffer {
	VkBuffer buffer;
	VkDeviceMemory memory;
	void *mapped;
	size_t size;
};

/* A picture with its view, sampler and the buffer it is copied from and to. */
struct device_image {
	VkImage image;
	VkDeviceMemory memory;
	VkImageView view;
	VkSampler sampler;
	struct device_buffer staging;
	VkImageAspectFlags aspect;
};

/* Every object one run makes; destroyed together. */
struct device_run {
	struct device_buffer buffers[DEVICE_RESOURCES];
	struct device_image images[DEVICE_RESOURCES];
	struct device_buffer inputs[DEVICE_INPUTS];
	struct device_image color;
	struct device_image resolve;
	struct device_buffer readback;
	VkDescriptorSetLayout layouts[DEVICE_SETS];
	VkDescriptorSet sets[DEVICE_SETS];
	uint32_t set_count;
	VkDescriptorPool descriptors;
	VkPipelineLayout layout;
	VkShaderModule modules[2];
	VkPipeline pipeline;
	VkRenderPass pass;
	VkFramebuffer framebuffer;
	VkCommandBuffer command;
	VkFence fence;
};

/* The one instance and device; all zero until emit_device_open succeeds. */
static struct {
	VkInstance instance;
	VkDebugUtilsMessengerEXT messenger;
	VkPhysicalDevice physical;
	VkPhysicalDeviceMemoryProperties memory;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkCommandPool pool;
	int validating;
	int complaints;
} device;

static VKAPI_ATTR VkBool32 VKAPI_CALL device_complain(VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data, void *user);
static int device_instance(void);
static int device_pick(void);
static int device_create(void);
static int device_failed(const char *what, VkResult result);
static uint32_t device_memory_type(uint32_t bits, VkMemoryPropertyFlags flags);
static int device_buffer_create(struct device_buffer *buffer, size_t size, VkBufferUsageFlags usage, const void *data);
static void device_buffer_destroy(struct device_buffer *buffer);
static size_t device_texel_bytes(uint32_t format);
static int device_image_create(struct device_image *image, uint32_t format, uint32_t width, uint32_t height, uint32_t layers, uint32_t levels, uint32_t samples, VkImageUsageFlags usage, uint32_t shape);
static void device_image_destroy(struct device_image *image);
static int device_resources(struct device_run *run, struct emit_resource *resources, uint32_t count, VkShaderStageFlags stages);
static int device_picture_resource(struct device_run *run, uint32_t index, const struct emit_resource *resource);
static int device_descriptors(struct device_run *run, const struct emit_resource *resources, uint32_t count, VkShaderStageFlags stages);
static VkDescriptorType device_descriptor_type(const struct emit_resource *resource);
static int device_module(struct device_run *run, unsigned slot, const uint32_t *words, size_t count);
static int device_begin(struct device_run *run);
static void device_upload(struct device_run *run, const struct emit_resource *resources, uint32_t count);
static void device_download(struct device_run *run, const struct emit_resource *resources, uint32_t count);
static size_t device_level_bytes(const struct emit_resource *resource, uint32_t level);
static int device_submit(struct device_run *run);
static void device_copy_back(struct device_run *run, struct emit_resource *resources, uint32_t count);
static void device_barrier(VkCommandBuffer command, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to);
static void device_destroy_run(struct device_run *run);
static int device_dispatch(struct device_run *run, const uint32_t *words, size_t count, struct emit_resource *resources, uint32_t resource_count, const uint32_t groups[3]);
static int device_render(struct device_run *run, struct emit_picture *picture);
static int device_render_pass(struct device_run *run, uint32_t samples, VkFormat format);
static int device_graphics_pipeline(struct device_run *run, const struct emit_picture *picture);

/*
 * Makes the instance and the device on lavapipe; 1 when it is there, 0 when
 * the host has no such device.
 */
int
emit_device_open(void)
{
	int made;

	/* The instance, with the validation layer where the host has it. */
	made = device_instance();
	if (!made)
		return 0;

	/* The software device. */
	made = device_pick();
	if (!made) {
		emit_device_close();
		return 0;
	}

	/* The logical device, its queue and its command pool. */
	made = device_create();
	if (!made) {
		emit_device_close();
		return 0;
	}

	/* Succeeded: runs can be made. */
	return 1;
}

/*
 * Destroys the device and the instance.
 */
void
emit_device_close(void)
{
	PFN_vkDestroyDebugUtilsMessengerEXT destroy;

	/* The device and its pool. */
	if (device.pool != VK_NULL_HANDLE)
		vkDestroyCommandPool(device.device, device.pool, NULL);
	if (device.device != VK_NULL_HANDLE)
		vkDestroyDevice(device.device, NULL);

	/* The messenger, found through the instance. */
	if (device.messenger != VK_NULL_HANDLE) {
		destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(device.instance, "vkDestroyDebugUtilsMessengerEXT");
		if (destroy != NULL)
			destroy(device.instance, device.messenger, NULL);
	}

	/* The instance. */
	if (device.instance != VK_NULL_HANDLE)
		vkDestroyInstance(device.instance, NULL);
	memset(&device, 0, sizeof(device));
}

/*
 * Tells whether the validation layer watches the runs.
 */
int
emit_device_validating(void)
{
	/* Set when the instance was made. */
	return device.validating;
}

/*
 * Counts the messages the validation layer gave so far.
 */
int
emit_device_complaints(void)
{
	/* Counted by the messenger's callback. */
	return device.complaints;
}

/*
 * Runs a compute module once over its resources, writing the storage ones back.
 */
int
emit_device_compute(
	const uint32_t *words,
	size_t count,
	struct emit_resource *resources,
	uint32_t resource_count,
	const uint32_t groups[3])
{
	struct device_run run;
	int status;

	/* One run's objects, then all of them destroyed. */
	memset(&run, 0, sizeof(run));
	status = device_dispatch(&run, words, count, resources, resource_count, groups);
	device_destroy_run(&run);

	/* Reports why nothing ran. */
	if (status != 0)
		return -1;

	/* Succeeded: the results are in the resources. */
	return 0;
}

/*
 * Draws a picture of 16 by 16 with a vertex and a fragment module.
 */
int
emit_device_draw(
	struct emit_picture *picture)
{
	struct device_run run;
	int status;

	/* One run's objects, then all of them destroyed. */
	memset(&run, 0, sizeof(run));
	status = device_render(&run, picture);
	device_destroy_run(&run);

	/* Reports why nothing was drawn. */
	if (status != 0)
		return -1;

	/* Succeeded: the pixels are filled. */
	return 0;
}

/* Counts one message of the validation layer and prints it. */
static VKAPI_ATTR VkBool32 VKAPI_CALL
device_complain(
	VkDebugUtilsMessageSeverityFlagBitsEXT severity,
	VkDebugUtilsMessageTypeFlagsEXT types,
	const VkDebugUtilsMessengerCallbackDataEXT *data,
	void *user)
{
	(void)severity;
	(void)types;
	(void)user;

	/* Every warning and error counts. */
	device.complaints++;
	fprintf(stderr, "validation: %s\n", data->pMessage);

	/* Succeeded: the call that raised it goes on. */
	return VK_FALSE;
}

/* Makes the instance; 1 when made. */
static int
device_instance(void)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkDebugUtilsMessengerCreateInfoEXT messenger;
	VkLayerProperties layers[64];
	PFN_vkCreateDebugUtilsMessengerEXT create;
	const char *layer;
	const char *extension;
	uint32_t count;
	uint32_t index;
	VkResult result;
	int differs;

	/* Looks for the validation layer. */
	count = 64U;
	result = vkEnumerateInstanceLayerProperties(&count, layers);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		count = 0U;
	for (index = 0U; index < count; index++) {
		differs = strcmp(layers[index].layerName, DEVICE_LAYER);
		if (differs == 0)
			device.validating = 1;
	}

	/* A Vulkan 1.0 application, with the layer and the messenger's extension when the layer is there. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	layer = DEVICE_LAYER;
	extension = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
	if (device.validating) {
		info.enabledLayerCount = 1U;
		info.ppEnabledLayerNames = &layer;
		info.enabledExtensionCount = 1U;
		info.ppEnabledExtensionNames = &extension;
	}
	result = vkCreateInstance(&info, NULL, &device.instance);
	if (result != VK_SUCCESS)
		return 0;

	/* The messenger that counts the layer's messages. */
	if (device.validating) {
		memset(&messenger, 0, sizeof(messenger));
		messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
		messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
		messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT;
		messenger.pfnUserCallback = device_complain;
		create = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(device.instance, "vkCreateDebugUtilsMessengerEXT");
		if (create != NULL)
			(void)create(device.instance, &messenger, NULL, &device.messenger);
	}

	/* Succeeded: the instance. */
	return 1;
}

/* Chooses the first software device and its queue family; 1 when found. */
static int
device_pick(void)
{
	VkPhysicalDevice physical[8];
	VkPhysicalDeviceProperties properties;
	VkQueueFamilyProperties families[8];
	uint32_t count;
	uint32_t index;
	uint32_t family_count;
	uint32_t family;
	VkResult result;

	/* The host's devices. */
	count = 8U;
	result = vkEnumeratePhysicalDevices(device.instance, &count, physical);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return 0;

	/* The first one that runs on the processor (lavapipe). */
	for (index = 0U; index < count; index++) {
		vkGetPhysicalDeviceProperties(physical[index], &properties);
		if (properties.deviceType != VK_PHYSICAL_DEVICE_TYPE_CPU)
			continue;

		/* A family with both graphics and compute. */
		family_count = 8U;
		vkGetPhysicalDeviceQueueFamilyProperties(physical[index], &family_count, families);
		for (family = 0U; family < family_count; family++) {
			if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0U)
				continue;
			if ((families[family].queueFlags & VK_QUEUE_COMPUTE_BIT) == 0U)
				continue;
			device.physical = physical[index];
			device.family = family;
			vkGetPhysicalDeviceMemoryProperties(device.physical, &device.memory);
			return 1;
		}
	}

	/* No software device. */
	return 0;
}

/* Makes the logical device with every feature but robust buffer access, its queue and pool; 1 when made. */
static int
device_create(void)
{
	VkPhysicalDeviceFeatures features;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	VkCommandPoolCreateInfo pool;
	float priority;
	VkResult result;

	/* Everything the device has, but robust access, so that a module out of bounds is not forgiven. */
	vkGetPhysicalDeviceFeatures(device.physical, &features);
	features.robustBufferAccess = VK_FALSE;

	/* One queue. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = device.family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;

	/* The device. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1U;
	info.pQueueCreateInfos = &queue;
	info.pEnabledFeatures = &features;
	result = vkCreateDevice(device.physical, &info, NULL, &device.device);
	if (result != VK_SUCCESS)
		return 0;
	vkGetDeviceQueue(device.device, device.family, 0U, &device.queue);

	/* The pool the command buffers come from. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.queueFamilyIndex = device.family;
	result = vkCreateCommandPool(device.device, &pool, NULL, &device.pool);
	if (result != VK_SUCCESS)
		return 0;

	/* Succeeded: the device. */
	return 1;
}

/* Prints which call failed and returns -1. */
static int
device_failed(
	const char *what,
	VkResult result)
{
	fprintf(stderr, "emit device: %s failed (%d)\n", what, (int)result);

	/* The run fails. */
	return -1;
}

/* The first memory type of the bits with the flags. */
static uint32_t
device_memory_type(
	uint32_t bits,
	VkMemoryPropertyFlags flags)
{
	uint32_t index;

	/* Lavapipe has a type for every combination asked here. */
	for (index = 0U; index < device.memory.memoryTypeCount; index++) {
		if ((bits & (1U << index)) == 0U)
			continue;
		if ((device.memory.memoryTypes[index].propertyFlags & flags) != flags)
			continue;
		return index;
	}

	/* The first type, which a failed allocation then reports. */
	return 0U;
}

/* Makes a mapped host-visible buffer holding `data` (zeros when NULL). */
static int
device_buffer_create(
	struct device_buffer *buffer,
	size_t size,
	VkBufferUsageFlags usage,
	const void *data)
{
	VkBufferCreateInfo info;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkResult result;

	/* A buffer of no bytes is not allowed. */
	buffer->size = size;
	if (size == 0U)
		size = 4U;

	/* The buffer. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(device.device, &info, NULL, &buffer->buffer);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateBuffer", result);

	/* Its memory. */
	vkGetBufferMemoryRequirements(device.device, buffer->buffer, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = device_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
	result = vkAllocateMemory(device.device, &allocate, NULL, &buffer->memory);
	if (result != VK_SUCCESS)
		return device_failed("vkAllocateMemory", result);
	result = vkBindBufferMemory(device.device, buffer->buffer, buffer->memory, 0U);
	if (result != VK_SUCCESS)
		return device_failed("vkBindBufferMemory", result);

	/* Mapped, and filled. */
	result = vkMapMemory(device.device, buffer->memory, 0U, VK_WHOLE_SIZE, 0U, &buffer->mapped);
	if (result != VK_SUCCESS)
		return device_failed("vkMapMemory", result);
	memset(buffer->mapped, 0, size);
	if (data != NULL && buffer->size != 0U)
		memcpy(buffer->mapped, data, buffer->size);

	/* Succeeded: the buffer. */
	return 0;
}

/* Destroys a buffer; a zeroed one is left alone. */
static void
device_buffer_destroy(
	struct device_buffer *buffer)
{
	/* The buffer, then its memory, which unmaps with it. */
	if (buffer->buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(device.device, buffer->buffer, NULL);
	if (buffer->memory != VK_NULL_HANDLE)
		vkFreeMemory(device.device, buffer->memory, NULL);
	memset(buffer, 0, sizeof(*buffer));
}

/* The bytes of one texel of the formats the tests use; 0 for another. */
static size_t
device_texel_bytes(
	uint32_t format)
{
	/* The formats of one, two and four words. */
	switch (format) {
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_R8G8B8A8_SNORM:
	case VK_FORMAT_R8G8B8A8_UINT:
	case VK_FORMAT_R8G8B8A8_SINT:
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R32_UINT:
	case VK_FORMAT_R32_SINT:
	case VK_FORMAT_D32_SFLOAT:
		return 4U;
	case VK_FORMAT_R16G16B16A16_SFLOAT:
	case VK_FORMAT_R16G16B16A16_UINT:
	case VK_FORMAT_R16G16B16A16_SINT:
	case VK_FORMAT_R32G32_SFLOAT:
	case VK_FORMAT_R32G32_UINT:
	case VK_FORMAT_R32G32_SINT:
		return 8U;
	case VK_FORMAT_R32G32B32A32_SFLOAT:
	case VK_FORMAT_R32G32B32A32_UINT:
	case VK_FORMAT_R32G32B32A32_SINT:
		return 16U;
	default:
		return 0U;
	}
}

/* Makes a picture in device memory, its view over every level and layer. */
static int
device_image_create(
	struct device_image *image,
	uint32_t format,
	uint32_t width,
	uint32_t height,
	uint32_t layers,
	uint32_t levels,
	uint32_t samples,
	VkImageUsageFlags usage,
	uint32_t shape)
{
	VkImageCreateInfo info;
	VkImageViewCreateInfo view;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkResult result;

	/* A depth format is viewed by its depth. */
	image->aspect = VK_IMAGE_ASPECT_COLOR_BIT;
	if (format == VK_FORMAT_D32_SFLOAT)
		image->aspect = VK_IMAGE_ASPECT_DEPTH_BIT;

	/* The image. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = (VkFormat)format;
	info.extent.width = width;
	info.extent.height = height;
	info.extent.depth = 1U;
	info.mipLevels = levels;
	info.arrayLayers = layers;
	if (shape == EMIT_SHAPE_1D)
		info.imageType = VK_IMAGE_TYPE_1D;
	if (shape == EMIT_SHAPE_3D) {
		info.imageType = VK_IMAGE_TYPE_3D;
		info.extent.depth = layers;
		info.arrayLayers = 1U;
	}
	if (shape == EMIT_SHAPE_CUBE || shape == EMIT_SHAPE_CUBE_ARRAY)
		info.flags = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
	info.samples = (VkSampleCountFlagBits)samples;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(device.device, &info, NULL, &image->image);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateImage", result);

	/* Its memory. */
	vkGetImageMemoryRequirements(device.device, image->image, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = device_memory_type(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	result = vkAllocateMemory(device.device, &allocate, NULL, &image->memory);
	if (result != VK_SUCCESS)
		return device_failed("vkAllocateMemory", result);
	result = vkBindImageMemory(device.device, image->image, image->memory, 0U);
	if (result != VK_SUCCESS)
		return device_failed("vkBindImageMemory", result);

	/* The view: an array when there is more than one layer. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = image->image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	if (layers > 1U || shape == EMIT_SHAPE_ARRAY)
		view.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
	if (shape == EMIT_SHAPE_1D)
		view.viewType = VK_IMAGE_VIEW_TYPE_1D;
	if (shape == EMIT_SHAPE_3D)
		view.viewType = VK_IMAGE_VIEW_TYPE_3D;
	if (shape == EMIT_SHAPE_CUBE)
		view.viewType = VK_IMAGE_VIEW_TYPE_CUBE;
	if (shape == EMIT_SHAPE_CUBE_ARRAY)
		view.viewType = VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
	view.format = (VkFormat)format;
	view.subresourceRange.aspectMask = image->aspect;
	view.subresourceRange.levelCount = levels;
	view.subresourceRange.layerCount = info.arrayLayers;
	result = vkCreateImageView(device.device, &view, NULL, &image->view);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateImageView", result);

	/* Succeeded: the picture. */
	return 0;
}

/* Destroys a picture; a zeroed one is left alone. */
static void
device_image_destroy(
	struct device_image *image)
{
	/* The sampler, the view, the image and its memory, and the staging buffer. */
	if (image->sampler != VK_NULL_HANDLE)
		vkDestroySampler(device.device, image->sampler, NULL);
	if (image->view != VK_NULL_HANDLE)
		vkDestroyImageView(device.device, image->view, NULL);
	if (image->image != VK_NULL_HANDLE)
		vkDestroyImage(device.device, image->image, NULL);
	if (image->memory != VK_NULL_HANDLE)
		vkFreeMemory(device.device, image->memory, NULL);
	device_buffer_destroy(&image->staging);
	memset(image, 0, sizeof(*image));
}

/* Makes the buffers and pictures of the resources, then their descriptor sets. */
static int
device_resources(
	struct device_run *run,
	struct emit_resource *resources,
	uint32_t count,
	VkShaderStageFlags stages)
{
	const struct emit_resource *resource;
	VkBufferUsageFlags usage;
	uint32_t index;
	int status;

	/* The fixed room of a run. */
	if (count > DEVICE_RESOURCES)
		return device_failed("too many resources", VK_ERROR_TOO_MANY_OBJECTS);

	/* A buffer or a picture for each. */
	for (index = 0U; index < count; index++) {
		resource = &resources[index];
		if (resource->kind == EMIT_UNIFORM || resource->kind == EMIT_STORAGE) {
			usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
			if (resource->kind == EMIT_UNIFORM)
				usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
			status = device_buffer_create(&run->buffers[index], resource->size, usage, resource->data);
		} else {
			status = device_picture_resource(run, index, resource);
		}
		if (status != 0)
			return -1;
	}

	/* The sets that bind them. */
	status = device_descriptors(run, resources, count, stages);
	if (status != 0)
		return -1;

	/* Succeeded: the resources are bound. */
	return 0;
}

/* Makes one picture of a resource: the image, its staging buffer and, for a texture, its sampler. */
static int
device_picture_resource(
	struct device_run *run,
	uint32_t index,
	const struct emit_resource *resource)
{
	struct device_image *image;
	VkSamplerCreateInfo sampler;
	VkImageUsageFlags usage;
	VkResult result;
	size_t texel;
	int status;

	/* A format the tests know the size of, and a level count that fits. */
	image = &run->images[index];
	texel = device_texel_bytes(resource->format);
	if (texel == 0U || resource->levels > DEVICE_LEVELS)
		return device_failed("unknown picture", VK_ERROR_FORMAT_NOT_SUPPORTED);

	/* A storage picture is written by the shader and read back. */
	usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if (resource->kind == EMIT_STORAGE_TEXTURE)
		usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	status = device_image_create(image, resource->format, resource->width, resource->height, resource->layers, resource->levels, resource->samples, usage, resource->shape);
	if (status != 0)
		return -1;

	/* The bytes it is filled from and read into. */
	status = device_buffer_create(&image->staging, resource->size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, resource->data);
	if (status != 0)
		return -1;

	/* A storage picture has no sampler. */
	if (resource->kind != EMIT_TEXTURE)
		return 0;

	/* A nearest sampler, clamping or repeating; a comparing one when asked. */
	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.magFilter = VK_FILTER_NEAREST;
	sampler.minFilter = VK_FILTER_NEAREST;
	sampler.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	if (resource->repeat != 0U) {
		sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
		sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
	}
	sampler.maxLod = (float)resource->levels;
	if (resource->compare != 0U) {
		sampler.compareEnable = VK_TRUE;
		sampler.compareOp = (VkCompareOp)(resource->compare - 1U);
	}
	result = vkCreateSampler(device.device, &sampler, NULL, &image->sampler);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateSampler", result);

	/* Succeeded: the picture. */
	return 0;
}

/* Makes the set layouts, the sets and the pipeline layout for the resources. */
static int
device_descriptors(
	struct device_run *run,
	const struct emit_resource *resources,
	uint32_t count,
	VkShaderStageFlags stages)
{
	VkDescriptorSetLayoutBinding bindings[DEVICE_RESOURCES];
	VkDescriptorSetLayoutCreateInfo layout;
	VkDescriptorPoolSize sizes[4];
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetAllocateInfo allocate;
	VkDescriptorBufferInfo buffer;
	VkDescriptorImageInfo image;
	VkWriteDescriptorSet write;
	VkPipelineLayoutCreateInfo pipeline;
	const struct emit_resource *resource;
	uint32_t set;
	uint32_t index;
	uint32_t used;
	VkResult result;

	/* As many sets as the highest set number asks, at least one. */
	run->set_count = 1U;
	for (index = 0U; index < count; index++) {
		if (resources[index].set >= DEVICE_SETS)
			return device_failed("set number too high", VK_ERROR_TOO_MANY_OBJECTS);
		if (resources[index].set + 1U > run->set_count)
			run->set_count = resources[index].set + 1U;
	}

	/* One layout per set, holding that set's bindings. */
	for (set = 0U; set < run->set_count; set++) {
		used = 0U;
		for (index = 0U; index < count; index++) {
			if (resources[index].set != set)
				continue;
			memset(&bindings[used], 0, sizeof(bindings[used]));
			bindings[used].binding = resources[index].binding;
			bindings[used].descriptorType = device_descriptor_type(&resources[index]);
			bindings[used].descriptorCount = 1U;
			bindings[used].stageFlags = stages;
			used++;
		}
		memset(&layout, 0, sizeof(layout));
		layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
		layout.bindingCount = used;
		layout.pBindings = bindings;
		result = vkCreateDescriptorSetLayout(device.device, &layout, NULL, &run->layouts[set]);
		if (result != VK_SUCCESS)
			return device_failed("vkCreateDescriptorSetLayout", result);
	}

	/* A pool with room for every kind, and the sets from it. */
	sizes[0].type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	sizes[1].type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	sizes[2].type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	sizes[3].type = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	for (index = 0U; index < 4U; index++)
		sizes[index].descriptorCount = DEVICE_RESOURCES;
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = DEVICE_SETS;
	pool.poolSizeCount = 4U;
	pool.pPoolSizes = sizes;
	result = vkCreateDescriptorPool(device.device, &pool, NULL, &run->descriptors);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateDescriptorPool", result);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	allocate.descriptorPool = run->descriptors;
	allocate.descriptorSetCount = run->set_count;
	allocate.pSetLayouts = run->layouts;
	result = vkAllocateDescriptorSets(device.device, &allocate, run->sets);
	if (result != VK_SUCCESS)
		return device_failed("vkAllocateDescriptorSets", result);

	/* Each resource written into its binding. */
	for (index = 0U; index < count; index++) {
		resource = &resources[index];
		memset(&write, 0, sizeof(write));
		write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		write.dstSet = run->sets[resource->set];
		write.dstBinding = resource->binding;
		write.descriptorCount = 1U;
		write.descriptorType = device_descriptor_type(resource);
		if (resource->kind == EMIT_UNIFORM || resource->kind == EMIT_STORAGE) {
			buffer.buffer = run->buffers[index].buffer;
			buffer.offset = 0U;
			buffer.range = VK_WHOLE_SIZE;
			write.pBufferInfo = &buffer;
		} else {
			image.sampler = run->images[index].sampler;
			image.imageView = run->images[index].view;
			image.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			if (resource->kind == EMIT_STORAGE_TEXTURE)
				image.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
			write.pImageInfo = &image;
		}
		vkUpdateDescriptorSets(device.device, 1U, &write, 0U, NULL);
	}

	/* The pipeline layout over every set. */
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	pipeline.setLayoutCount = run->set_count;
	pipeline.pSetLayouts = run->layouts;
	result = vkCreatePipelineLayout(device.device, &pipeline, NULL, &run->layout);
	if (result != VK_SUCCESS)
		return device_failed("vkCreatePipelineLayout", result);

	/* Succeeded: the sets are ready. */
	return 0;
}

/* The descriptor type of a resource. */
static VkDescriptorType
device_descriptor_type(
	const struct emit_resource *resource)
{
	/* One type for each kind. */
	switch (resource->kind) {
	case EMIT_UNIFORM:
		return VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
	case EMIT_STORAGE:
		return VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
	case EMIT_TEXTURE:
		return VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
	default:
		return VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
	}
}

/* Makes the shader module of a slot from the words. */
static int
device_module(
	struct device_run *run,
	unsigned slot,
	const uint32_t *words,
	size_t count)
{
	VkShaderModuleCreateInfo info;
	VkResult result;

	/* The module. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = count * sizeof(uint32_t);
	info.pCode = words;
	result = vkCreateShaderModule(device.device, &info, NULL, &run->modules[slot]);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateShaderModule", result);

	/* Succeeded: the module. */
	return 0;
}

/* Makes the command buffer and fence and starts recording. */
static int
device_begin(
	struct device_run *run)
{
	VkCommandBufferAllocateInfo allocate;
	VkCommandBufferBeginInfo begin;
	VkFenceCreateInfo fence;
	VkResult result;

	/* The command buffer. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = device.pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(device.device, &allocate, &run->command);
	if (result != VK_SUCCESS)
		return device_failed("vkAllocateCommandBuffers", result);

	/* The fence its end is waited by. */
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(device.device, &fence, NULL, &run->fence);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateFence", result);

	/* Recording. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(run->command, &begin);
	if (result != VK_SUCCESS)
		return device_failed("vkBeginCommandBuffer", result);

	/* Succeeded: commands can be recorded. */
	return 0;
}

/* The bytes of one mip level of a resource's picture, over all its layers. */
static size_t
device_level_bytes(
	const struct emit_resource *resource,
	uint32_t level)
{
	uint32_t width;
	uint32_t height;
	uint32_t slices;

	/* Each level halves, down to one texel; a 3D picture's slices halve too. */
	width = resource->width >> level;
	height = resource->height >> level;
	slices = resource->layers;
	if (resource->shape == EMIT_SHAPE_3D)
		slices = resource->layers >> level;
	if (width == 0U)
		width = 1U;
	if (height == 0U)
		height = 1U;
	if (slices == 0U)
		slices = 1U;

	/* Succeeded: the bytes. */
	return (size_t)width * height * slices * device_texel_bytes(resource->format);
}

/* Records the filling of every picture and its move to the layout the shader uses. */
static void
device_upload(
	struct device_run *run,
	const struct emit_resource *resources,
	uint32_t count)
{
	const struct emit_resource *resource;
	struct device_image *image;
	VkBufferImageCopy copy;
	VkImageSubresourceRange range;
	VkClearColorValue color;
	VkClearDepthStencilValue depth;
	VkImageLayout used;
	uint32_t index;
	uint32_t level;
	size_t offset;
	size_t bytes;

	/* Each picture resource. */
	for (index = 0U; index < count; index++) {
		resource = &resources[index];
		if (resource->kind != EMIT_TEXTURE && resource->kind != EMIT_STORAGE_TEXTURE)
			continue;
		image = &run->images[index];
		device_barrier(run->command, image->image, image->aspect, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);

		/* One sample: the levels copied from the staging buffer. */
		if (resource->samples <= 1U) {
			offset = 0U;
			for (level = 0U; level < resource->levels; level++) {
				memset(&copy, 0, sizeof(copy));
				copy.bufferOffset = offset;
				copy.imageSubresource.aspectMask = image->aspect;
				copy.imageSubresource.mipLevel = level;
				copy.imageSubresource.layerCount = resource->layers;
				copy.imageExtent.width = resource->width >> level;
				copy.imageExtent.height = resource->height >> level;
				copy.imageExtent.depth = 1U;
				if (copy.imageExtent.width == 0U)
					copy.imageExtent.width = 1U;
				if (copy.imageExtent.height == 0U)
					copy.imageExtent.height = 1U;
				if (resource->shape == EMIT_SHAPE_3D) {
					copy.imageSubresource.layerCount = 1U;
					copy.imageExtent.depth = resource->layers >> level;
					if (copy.imageExtent.depth == 0U)
						copy.imageExtent.depth = 1U;
				}
				bytes = device_level_bytes(resource, level);
				if (offset + bytes <= resource->size)
					vkCmdCopyBufferToImage(run->command, image->staging.buffer, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &copy);
				offset += bytes;
			}
		} else {
			/* More than one sample cannot be copied into: cleared to the data's first words. */
			memset(&range, 0, sizeof(range));
			range.aspectMask = image->aspect;
			range.levelCount = resource->levels;
			range.layerCount = resource->layers;
			if (resource->shape == EMIT_SHAPE_3D)
				range.layerCount = 1U;
			memset(&color, 0, sizeof(color));
			if (resource->size >= sizeof(color))
				memcpy(&color, resource->data, sizeof(color));
			if (image->aspect == VK_IMAGE_ASPECT_DEPTH_BIT) {
				memset(&depth, 0, sizeof(depth));
				depth.depth = color.float32[0];
				vkCmdClearDepthStencilImage(run->command, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &depth, 1U, &range);
			} else {
				vkCmdClearColorImage(run->command, image->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1U, &range);
			}
		}

		/* The layout the shader reads or writes it in. */
		used = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
		if (resource->kind == EMIT_STORAGE_TEXTURE)
			used = VK_IMAGE_LAYOUT_GENERAL;
		device_barrier(run->command, image->image, image->aspect, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, used);
	}
}

/* Records the copy of every storage picture back into its buffer, and shows the writes to the host. */
static void
device_download(
	struct device_run *run,
	const struct emit_resource *resources,
	uint32_t count)
{
	const struct emit_resource *resource;
	struct device_image *image;
	VkBufferImageCopy copy;
	VkMemoryBarrier barrier;
	uint32_t index;

	/* Each storage picture, level 0. */
	for (index = 0U; index < count; index++) {
		resource = &resources[index];
		if (resource->kind != EMIT_STORAGE_TEXTURE || resource->samples > 1U)
			continue;
		image = &run->images[index];
		device_barrier(run->command, image->image, image->aspect, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		memset(&copy, 0, sizeof(copy));
		copy.imageSubresource.aspectMask = image->aspect;
		copy.imageSubresource.layerCount = resource->layers;
		copy.imageExtent.width = resource->width;
		copy.imageExtent.height = resource->height;
		copy.imageExtent.depth = 1U;
		if (resource->shape == EMIT_SHAPE_3D) {
			copy.imageSubresource.layerCount = 1U;
			copy.imageExtent.depth = resource->layers;
		}
		vkCmdCopyImageToBuffer(run->command, image->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image->staging.buffer, 1U, &copy);
	}

	/* Every write made visible to the host. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
	vkCmdPipelineBarrier(run->command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0U, 1U, &barrier, 0U, NULL, 0U, NULL);
}

/* Ends the recording, submits it and waits. */
static int
device_submit(
	struct device_run *run)
{
	VkSubmitInfo submit;
	VkResult result;

	/* The end of the commands. */
	result = vkEndCommandBuffer(run->command);
	if (result != VK_SUCCESS)
		return device_failed("vkEndCommandBuffer", result);

	/* One submit, waited for. */
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &run->command;
	result = vkQueueSubmit(device.queue, 1U, &submit, run->fence);
	if (result != VK_SUCCESS)
		return device_failed("vkQueueSubmit", result);
	result = vkWaitForFences(device.device, 1U, &run->fence, VK_TRUE, DEVICE_WAIT_NS);
	if (result != VK_SUCCESS)
		return device_failed("vkWaitForFences", result);

	/* Succeeded: the commands ran. */
	return 0;
}

/* Copies what the shaders wrote back into the storage resources. */
static void
device_copy_back(
	struct device_run *run,
	struct emit_resource *resources,
	uint32_t count)
{
	uint32_t index;

	/* Storage buffers and storage pictures. */
	for (index = 0U; index < count; index++) {
		if (resources[index].kind == EMIT_STORAGE)
			memcpy(resources[index].data, run->buffers[index].mapped, resources[index].size);
		if (resources[index].kind == EMIT_STORAGE_TEXTURE)
			memcpy(resources[index].data, run->images[index].staging.mapped, resources[index].size);
	}
}

/* Records a picture's move from one layout to another, over everything. */
static void
device_barrier(
	VkCommandBuffer command,
	VkImage image,
	VkImageAspectFlags aspect,
	VkImageLayout from,
	VkImageLayout to)
{
	VkImageMemoryBarrier barrier;

	/* Every level and layer, after everything before and before everything after. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = aspect;
	barrier.subresourceRange.levelCount = VK_REMAINING_MIP_LEVELS;
	barrier.subresourceRange.layerCount = VK_REMAINING_ARRAY_LAYERS;
	vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
}

/* Destroys every object of a run. */
static void
device_destroy_run(
	struct device_run *run)
{
	uint32_t index;

	/* The command buffer and fence. */
	if (run->command != VK_NULL_HANDLE)
		vkFreeCommandBuffers(device.device, device.pool, 1U, &run->command);
	if (run->fence != VK_NULL_HANDLE)
		vkDestroyFence(device.device, run->fence, NULL);

	/* The pipeline and what it was made from. */
	if (run->pipeline != VK_NULL_HANDLE)
		vkDestroyPipeline(device.device, run->pipeline, NULL);
	for (index = 0U; index < 2U; index++) {
		if (run->modules[index] != VK_NULL_HANDLE)
			vkDestroyShaderModule(device.device, run->modules[index], NULL);
	}
	if (run->framebuffer != VK_NULL_HANDLE)
		vkDestroyFramebuffer(device.device, run->framebuffer, NULL);
	if (run->pass != VK_NULL_HANDLE)
		vkDestroyRenderPass(device.device, run->pass, NULL);

	/* The layouts and the pool. */
	if (run->layout != VK_NULL_HANDLE)
		vkDestroyPipelineLayout(device.device, run->layout, NULL);
	if (run->descriptors != VK_NULL_HANDLE)
		vkDestroyDescriptorPool(device.device, run->descriptors, NULL);
	for (index = 0U; index < DEVICE_SETS; index++) {
		if (run->layouts[index] != VK_NULL_HANDLE)
			vkDestroyDescriptorSetLayout(device.device, run->layouts[index], NULL);
	}

	/* The buffers and pictures. */
	for (index = 0U; index < DEVICE_RESOURCES; index++) {
		device_buffer_destroy(&run->buffers[index]);
		device_image_destroy(&run->images[index]);
	}
	for (index = 0U; index < DEVICE_INPUTS; index++)
		device_buffer_destroy(&run->inputs[index]);
	device_image_destroy(&run->color);
	device_image_destroy(&run->resolve);
	device_buffer_destroy(&run->readback);
}

/* Runs the compute pipeline once. */
static int
device_dispatch(
	struct device_run *run,
	const uint32_t *words,
	size_t count,
	struct emit_resource *resources,
	uint32_t resource_count,
	const uint32_t groups[3])
{
	VkComputePipelineCreateInfo info;
	VkResult result;
	int complaints;
	int status;

	/* The resources and the module. */
	status = device_resources(run, resources, resource_count, VK_SHADER_STAGE_COMPUTE_BIT);
	if (status != 0)
		return -1;
	status = device_module(run, 0U, words, count);
	if (status != 0)
		return -1;

	/* The pipeline; a module the layer complains of is not run. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	info.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	info.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	info.stage.module = run->modules[0];
	info.stage.pName = "main";
	info.layout = run->layout;
	complaints = device.complaints;
	result = vkCreateComputePipelines(device.device, VK_NULL_HANDLE, 1U, &info, NULL, &run->pipeline);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateComputePipelines", result);
	if (device.complaints != complaints)
		return -1;

	/* The commands: fill the pictures, dispatch, and copy back. */
	status = device_begin(run);
	if (status != 0)
		return -1;
	device_upload(run, resources, resource_count);
	vkCmdBindPipeline(run->command, VK_PIPELINE_BIND_POINT_COMPUTE, run->pipeline);
	vkCmdBindDescriptorSets(run->command, VK_PIPELINE_BIND_POINT_COMPUTE, run->layout, 0U, run->set_count, run->sets, 0U, NULL);
	vkCmdDispatch(run->command, groups[0], groups[1], groups[2]);
	device_download(run, resources, resource_count);
	status = device_submit(run);
	if (status != 0)
		return -1;

	/* The results. */
	device_copy_back(run, resources, resource_count);

	/* Succeeded: the dispatch ran. */
	return 0;
}

/* Draws the picture. */
static int
device_render(
	struct device_run *run,
	struct emit_picture *picture)
{
	VkImageView views[2];
	VkFramebufferCreateInfo framebuffer;
	VkRenderPassBeginInfo begin;
	VkClearValue clear[2];
	VkBufferImageCopy copy;
	VkBuffer vertex;
	VkDeviceSize zero;
	uint32_t samples;
	uint32_t index;
	uint32_t view_count;
	uint32_t format;
	size_t bytes;
	VkResult result;
	int complaints;
	int status;

	/* The fixed room of a run, and one sample when none is asked. */
	if (picture->input_count > DEVICE_INPUTS)
		return device_failed("too many inputs", VK_ERROR_TOO_MANY_OBJECTS);
	samples = picture->samples;
	if (samples == 0U)
		samples = 1U;

	/* RGBA8 when the picture names no format, and the bytes its pixels take. */
	format = picture->format;
	if (format == 0U)
		format = VK_FORMAT_R8G8B8A8_UNORM;
	bytes = (size_t)DEVICE_PICTURE * DEVICE_PICTURE * device_texel_bytes(format);
	if (bytes == 0U || bytes > sizeof(picture->pixels))
		return device_failed("unknown colour format", VK_ERROR_FORMAT_NOT_SUPPORTED);

	/* The resources, the modules and the vertex buffers. */
	status = device_resources(run, picture->resources, picture->resource_count, VK_SHADER_STAGE_ALL_GRAPHICS);
	if (status != 0)
		return -1;
	status = device_module(run, 0U, picture->vertex, picture->vertex_count);
	if (status != 0)
		return -1;
	status = device_module(run, 1U, picture->fragment, picture->fragment_count);
	if (status != 0)
		return -1;
	for (index = 0U; index < picture->input_count; index++) {
		status = device_buffer_create(&run->inputs[index], (size_t)picture->inputs[index].stride * picture->vertices, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, picture->inputs[index].data);
		if (status != 0)
			return -1;
	}

	/* The colour picture, the one it resolves to, and the buffer it is read into. */
	status = device_image_create(&run->color, format, DEVICE_PICTURE, DEVICE_PICTURE, 1U, 1U, samples, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, EMIT_SHAPE_FLAT);
	if (status != 0)
		return -1;
	view_count = 1U;
	views[0] = run->color.view;
	if (samples > 1U) {
		status = device_image_create(&run->resolve, format, DEVICE_PICTURE, DEVICE_PICTURE, 1U, 1U, 1U, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, EMIT_SHAPE_FLAT);
		if (status != 0)
			return -1;
		views[1] = run->resolve.view;
		view_count = 2U;
	}
	status = device_buffer_create(&run->readback, bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, NULL);
	if (status != 0)
		return -1;

	/* The render pass, its framebuffer and the pipeline; a module the layer complains of is not run. */
	status = device_render_pass(run, samples, (VkFormat)format);
	if (status != 0)
		return -1;
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = run->pass;
	framebuffer.attachmentCount = view_count;
	framebuffer.pAttachments = views;
	framebuffer.width = DEVICE_PICTURE;
	framebuffer.height = DEVICE_PICTURE;
	framebuffer.layers = 1U;
	result = vkCreateFramebuffer(device.device, &framebuffer, NULL, &run->framebuffer);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateFramebuffer", result);
	complaints = device.complaints;
	status = device_graphics_pipeline(run, picture);
	if (status != 0)
		return -1;
	if (device.complaints != complaints)
		return -1;

	/* The commands: fill the pictures, draw from cleared, and copy the picture out. */
	status = device_begin(run);
	if (status != 0)
		return -1;
	device_upload(run, picture->resources, picture->resource_count);
	memset(clear, 0, sizeof(clear));
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	begin.renderPass = run->pass;
	begin.framebuffer = run->framebuffer;
	begin.renderArea.extent.width = DEVICE_PICTURE;
	begin.renderArea.extent.height = DEVICE_PICTURE;
	begin.clearValueCount = view_count;
	begin.pClearValues = clear;
	vkCmdBeginRenderPass(run->command, &begin, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdBindPipeline(run->command, VK_PIPELINE_BIND_POINT_GRAPHICS, run->pipeline);
	vkCmdBindDescriptorSets(run->command, VK_PIPELINE_BIND_POINT_GRAPHICS, run->layout, 0U, run->set_count, run->sets, 0U, NULL);
	zero = 0U;
	for (index = 0U; index < picture->input_count; index++) {
		vertex = run->inputs[index].buffer;
		vkCmdBindVertexBuffers(run->command, index, 1U, &vertex, &zero);
	}
	vkCmdDraw(run->command, picture->vertices, 1U, 0U, 0U);
	vkCmdEndRenderPass(run->command);
	memset(&copy, 0, sizeof(copy));
	copy.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	copy.imageSubresource.layerCount = 1U;
	copy.imageExtent.width = DEVICE_PICTURE;
	copy.imageExtent.height = DEVICE_PICTURE;
	copy.imageExtent.depth = 1U;
	if (samples > 1U)
		vkCmdCopyImageToBuffer(run->command, run->resolve.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, run->readback.buffer, 1U, &copy);
	else
		vkCmdCopyImageToBuffer(run->command, run->color.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, run->readback.buffer, 1U, &copy);
	device_download(run, picture->resources, picture->resource_count);
	status = device_submit(run);
	if (status != 0)
		return -1;

	/* The pixels and the storage results. */
	memcpy(picture->pixels, run->readback.mapped, bytes);
	device_copy_back(run, picture->resources, picture->resource_count);

	/* Succeeded: the picture is drawn. */
	return 0;
}

/* Makes a render pass of one colour picture, resolved when it has more than one sample. */
static int
device_render_pass(
	struct device_run *run,
	uint32_t samples,
	VkFormat format)
{
	VkAttachmentDescription attachments[2];
	VkAttachmentReference color;
	VkAttachmentReference resolve;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo info;
	VkResult result;

	/* The colour attachment, cleared and left ready to copy out. */
	memset(attachments, 0, sizeof(attachments));
	attachments[0].format = format;
	attachments[0].samples = (VkSampleCountFlagBits)samples;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;

	/* The picture the samples resolve to. */
	attachments[1] = attachments[0];
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;

	/* One subpass, and the copy waits for it. */
	color.attachment = 0U;
	color.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	resolve.attachment = 1U;
	resolve.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &color;
	if (samples > 1U)
		subpass.pResolveAttachments = &resolve;
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = 0U;
	dependency.dstSubpass = VK_SUBPASS_EXTERNAL;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependency.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	info.attachmentCount = 1U;
	if (samples > 1U)
		info.attachmentCount = 2U;
	info.pAttachments = attachments;
	info.subpassCount = 1U;
	info.pSubpasses = &subpass;
	info.dependencyCount = 1U;
	info.pDependencies = &dependency;
	result = vkCreateRenderPass(device.device, &info, NULL, &run->pass);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateRenderPass", result);

	/* Succeeded: the pass. */
	return 0;
}

/* Makes the graphics pipeline of the picture: no culling, a viewport not turned over. */
static int
device_graphics_pipeline(
	struct device_run *run,
	const struct emit_picture *picture)
{
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription bindings[DEVICE_INPUTS];
	VkVertexInputAttributeDescription attributes[DEVICE_INPUTS];
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkViewport viewport;
	VkRect2D scissor;
	VkPipelineViewportStateCreateInfo view;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo multisample;
	VkPipelineColorBlendAttachmentState blend_attachment;
	VkPipelineColorBlendStateCreateInfo blend;
	VkGraphicsPipelineCreateInfo info;
	uint32_t index;
	VkResult result;

	/* The two stages. */
	memset(stages, 0, sizeof(stages));
	for (index = 0U; index < 2U; index++) {
		stages[index].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[index].module = run->modules[index];
		stages[index].pName = "main";
	}
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;

	/* One buffer and one attribute for each input. */
	for (index = 0U; index < picture->input_count; index++) {
		bindings[index].binding = index;
		bindings[index].stride = picture->inputs[index].stride;
		bindings[index].inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
		attributes[index].location = picture->inputs[index].location;
		attributes[index].binding = index;
		attributes[index].format = (VkFormat)picture->inputs[index].format;
		attributes[index].offset = 0U;
	}
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = picture->input_count;
	input.pVertexBindingDescriptions = bindings;
	input.vertexAttributeDescriptionCount = picture->input_count;
	input.pVertexAttributeDescriptions = attributes;

	/* Triangles, or points when the picture says so. */
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
	if (picture->points)
		assembly.topology = VK_PRIMITIVE_TOPOLOGY_POINT_LIST;

	/* The whole picture, y downwards as Vulkan's is. */
	memset(&viewport, 0, sizeof(viewport));
	viewport.width = (float)DEVICE_PICTURE;
	viewport.height = (float)DEVICE_PICTURE;
	viewport.maxDepth = 1.0f;
	memset(&scissor, 0, sizeof(scissor));
	scissor.extent.width = DEVICE_PICTURE;
	scissor.extent.height = DEVICE_PICTURE;
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	view.viewportCount = 1U;
	view.pViewports = &viewport;
	view.scissorCount = 1U;
	view.pScissors = &scissor;

	/* Filled triangles, nothing culled. */
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = VK_CULL_MODE_NONE;
	raster.lineWidth = 1.0f;
	memset(&multisample, 0, sizeof(multisample));
	multisample.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	if (picture->samples > 1U)
		multisample.rasterizationSamples = (VkSampleCountFlagBits)picture->samples;

	/* The colour written as it is. */
	memset(&blend_attachment, 0, sizeof(blend_attachment));
	blend_attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1U;
	blend.pAttachments = &blend_attachment;

	/* The pipeline. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.stageCount = 2U;
	info.pStages = stages;
	info.pVertexInputState = &input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &view;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pColorBlendState = &blend;
	info.layout = run->layout;
	info.renderPass = run->pass;
	result = vkCreateGraphicsPipelines(device.device, VK_NULL_HANDLE, 1U, &info, NULL, &run->pipeline);
	if (result != VK_SUCCESS)
		return device_failed("vkCreateGraphicsPipelines", result);

	/* Succeeded: the pipeline. */
	return 0;
}
