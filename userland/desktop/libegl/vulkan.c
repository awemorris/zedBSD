/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Vulkan side of zedBSD's EGL: a display's instance and device, a
 * window surface's Vulkan surface and swapchain, and the frame that
 * eglSwapBuffers submits and presents.
 *
 * A Wayland window's surface comes from its wl_surface; a display-direct
 * window is the first display's first mode on the first plane that can
 * show it (VK_KHR_display).
 *
 * A frame opens at libGLESv2's first command after a swap (or at the swap
 * itself): the image is acquired and one command buffer records the
 * frame.  Its first render pass clears the image; a later one, after a
 * readback left the pass, loads what the earlier ones drew.  Outside a
 * pass the colour image is always ready to present, so a pass, a copy
 * and the present can follow each other in any order.  eglSwapBuffers
 * submits the recording, presents, and waits for the frame before the
 * next one.
 *
 * A pbuffer has one colour image and no Vulkan surface: its frame needs
 * no acquire and its swap no present.  Its image rests as a colour
 * attachment, and a frame's first pass loads what the frame before drew
 * unless it is a whole clear.  Its swap waits for its submission, but a
 * pbuffer made with EGL_UNWAITED_SWAP_ZEDBSD leaves it to run, as a
 * window's present does, and its fences are asked without waiting.
 *
 * A slot also has a prelude, a command buffer submitted just before the
 * frame's: libGLESv2 records into it the texture uploads that what the
 * frame records after them may read, without ending a render pass.
 */

#include "zegl.h"

#include "include/kern/os-name.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* How long one frame may take on the GPU, in nanoseconds. */
#define ZEGL_TIMEOUT		10000000000ULL

static EGLint vulkan_display_surface(struct zegl_surface *surface);
static EGLint vulkan_swapchain(struct zegl_surface *surface);
static void vulkan_swapchain_free(struct zegl_surface *surface, int keep_swapchain);
static EGLint vulkan_depth(struct zegl_surface *surface);
static EGLint vulkan_pbuffer_image(struct zegl_surface *surface);
static void vulkan_pbuffer_layouts(struct zegl_surface *surface);
static EGLint vulkan_frame_objects(struct zegl_surface *surface);
static EGLint vulkan_pass(struct zegl_surface *surface, VkFormat format, VkAttachmentLoadOp load, VkRenderPass *pass);
static EGLint vulkan_submit(struct zegl_surface *surface, int present, int wait);
static EGLint vulkan_resume(struct zegl_surface *surface);
static EGLint vulkan_swap_unwaited(struct zegl_surface *surface, struct zegl_context *context);
static EGLint vulkan_wait(struct zegl_surface *surface);
static void vulkan_poll(struct zegl_surface *surface);
static void vulkan_overdue(struct zegl_surface *surface);
static void vulkan_completed(struct zegl_surface *surface, uint64_t number);
static uint64_t vulkan_now(void);
static void vulkan_slot_use(struct zegl_surface *surface, unsigned slot);
static uint32_t vulkan_memory_type(struct zegl_display *display, uint32_t bits, VkMemoryPropertyFlags flags);
static VkResult vulkan_report(const char *what, VkResult result);
static int vulkan_report_first(const char *what);
static int vulkan_volume_and_array(VkPhysicalDevice physical);
static int vulkan_instance_external(void);
static int vulkan_device_external(VkPhysicalDevice physical);
static int vulkan_external_image(struct zegl_display *display);
static int vulkan_has_extension(const VkExtensionProperties *extensions, uint32_t count, const char *name);
static int vulkan_es31(VkPhysicalDevice physical, const VkQueueFamilyProperties *family, const VkPhysicalDeviceFeatures *features, int volume_and_array);

/*
 * The Vulkan calls whose failure was reported (each once), for the life of
 * the process; vulkan_reported_lock guards it, for the displays of several
 * threads report into it.
 */
static const char *vulkan_reported[16];
static pthread_mutex_t vulkan_reported_lock = PTHREAD_MUTEX_INITIALIZER;

/*
 * Makes a display's Vulkan instance and device.  Returns EGL_SUCCESS, or
 * EGL_NOT_INITIALIZED when no device can be had.
 */
EGLint
zegl_vulkan_open(
	struct zegl_display *display)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkPhysicalDevice devices[8];
	VkQueueFamilyProperties families[16];
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo device;
	VkPhysicalDeviceFeatures available;
	const char *extensions[5];
	const char *device_extensions[3];
	uint32_t extension_count;
	uint32_t device_extension_count;
	float priority;
	uint32_t count;
	uint32_t family_count;
	uint32_t family;
	VkResult result;

	/*
	 * The instance, with the surface extensions of both window platforms
	 * and the swapchain of the device; a surfaceless display shows nothing
	 * and asks for neither.  With them, the extensions through which a
	 * device's memory is shared, when the instance has them.
	 */
	extensions[0] = VK_KHR_SURFACE_EXTENSION_NAME;
	extensions[1] = VK_KHR_WAYLAND_SURFACE_EXTENSION_NAME;
	extensions[2] = VK_KHR_DISPLAY_EXTENSION_NAME;
	extension_count = 3U;
	device_extension_count = 1U;
	if (display->platform == ZEGL_PLATFORM_SURFACELESS) {
		extension_count = 0U;
		device_extension_count = 0U;
	}
	display->external = vulkan_instance_external();
	if (display->external) {
		extensions[extension_count] = VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME;
		extension_count++;
		extensions[extension_count] = VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME;
		extension_count++;
	}
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = ZEDBSD_OS_NAME " EGL";
	application.apiVersion = VK_API_VERSION_1_0;
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	instance.enabledExtensionCount = extension_count;
	instance.ppEnabledExtensionNames = extensions;
	result = vkCreateInstance(&instance, NULL, &display->instance);
	if (result != VK_SUCCESS)
		return EGL_NOT_INITIALIZED;

	/* The first physical device. */
	count = 8U;
	result = vkEnumeratePhysicalDevices(display->instance, &count, devices);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || count == 0U) {
		zegl_vulkan_close(display);
		return EGL_NOT_INITIALIZED;
	}

	/* The first one serves. */
	display->physical = devices[0];

	/* Its first family that draws. */
	family_count = 16U;
	vkGetPhysicalDeviceQueueFamilyProperties(display->physical, &family_count, families);
	for (family = 0U; family < family_count; family++) {
		if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U && families[family].queueCount != 0U)
			break;
	}

	/* A device that cannot draw serves no GLES. */
	if (family == family_count) {
		zegl_vulkan_close(display);
		return EGL_NOT_INITIALIZED;
	}

	/* That family's queue draws every frame, and its timestamps' bits time desktop GL's timer queries. */
	display->family = family;
	display->timestamp_bits = families[family].timestampValidBits;

	/* Whether it has the 3D and array textures of OpenGL ES 3.0 and OpenGL 3.0. */
	display->volume_and_array = vulkan_volume_and_array(display->physical);

	/*
	 * The optional features GL's translation uses, those the device has:
	 * blending that differs between colour attachments, stores from
	 * vertex shaders (transform feedback) and fragment shaders, wide
	 * lines and large points, geometry and tessellation shaders, clip
	 * distances, depth clamping, fill modes, cube map arrays, sample
	 * shading, exact occlusion query counts and doubles in shaders
	 * (desktop GL), blending with a fragment shader's second colour
	 * (desktop GL 3.3), gathers at computed offsets and computed indices
	 * into arrays of samplers and of uniform blocks (GL_ARB_gpu_shader5),
	 * pipeline statistics queries (desktop GL's count of the primitives
	 * generated by geometry and tessellation shaders), and anisotropic
	 * filtering (GL_EXT_texture_filter_anisotropic).
	 */
	memset(&available, 0, sizeof(available));
	vkGetPhysicalDeviceFeatures(display->physical, &available);
	memset(&display->features, 0, sizeof(display->features));
	display->features.independentBlend = available.independentBlend;
	display->features.vertexPipelineStoresAndAtomics = available.vertexPipelineStoresAndAtomics;
	display->features.fragmentStoresAndAtomics = available.fragmentStoresAndAtomics;
	display->features.wideLines = available.wideLines;
	display->features.largePoints = available.largePoints;
	display->features.geometryShader = available.geometryShader;
	display->features.tessellationShader = available.tessellationShader;
	display->features.shaderClipDistance = available.shaderClipDistance;
	display->features.depthClamp = available.depthClamp;
	display->features.fillModeNonSolid = available.fillModeNonSolid;
	display->features.imageCubeArray = available.imageCubeArray;
	display->features.sampleRateShading = available.sampleRateShading;
	display->features.occlusionQueryPrecise = available.occlusionQueryPrecise;
	display->features.dualSrcBlend = available.dualSrcBlend;
	display->features.shaderFloat64 = available.shaderFloat64;
	display->features.shaderImageGatherExtended = available.shaderImageGatherExtended;
	display->features.shaderSampledImageArrayDynamicIndexing = available.shaderSampledImageArrayDynamicIndexing;
	display->features.shaderUniformBufferArrayDynamicIndexing = available.shaderUniformBufferArrayDynamicIndexing;
	display->features.pipelineStatisticsQuery = available.pipelineStatisticsQuery;
	display->features.samplerAnisotropy = available.samplerAnisotropy;

	/* Whether it offers OpenGL ES 3.1 (compute, storage images, and its minimums). */
	display->es31 = vulkan_es31(display->physical, &families[family], &display->features, display->volume_and_array);

	/* Whether it imports another device's memory, for the images GL_EXT_memory_object draws into. */
	if (display->external)
		display->external = vulkan_device_external(display->physical);
	if (display->external)
		display->external = vulkan_external_image(display);

	/* The device with one queue of that family, the extensions it was found to need and those features. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	device_extensions[0] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	if (display->external) {
		device_extensions[device_extension_count] = VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME;
		device_extension_count++;
		device_extensions[device_extension_count] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
		device_extension_count++;
	}
	memset(&device, 0, sizeof(device));
	device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device.queueCreateInfoCount = 1U;
	device.pQueueCreateInfos = &queue;
	device.enabledExtensionCount = device_extension_count;
	device.ppEnabledExtensionNames = device_extensions;
	device.pEnabledFeatures = &display->features;
	result = vkCreateDevice(display->physical, &device, NULL, &display->device);
	if (result != VK_SUCCESS) {
		zegl_vulkan_close(display);
		return EGL_NOT_INITIALIZED;
	}

	/* Succeeded: the display can make surfaces and contexts. */
	vkGetDeviceQueue(display->device, family, 0U, &display->queue);
	return EGL_SUCCESS;
}

/*
 * Tells whether a device makes the 3D and array textures of OpenGL ES
 * 3.0 and OpenGL 3.0: a sampled 3D image and a sampled 2D image of more
 * than one layer, of R8G8B8A8_UNORM (which those versions have as a
 * texture), within the device's limits.  A device may leave either out
 * (a GPU reports the image types it has); the versions are offered by
 * what the device has, and the limits are the device's whatever they are.
 */
static int
vulkan_volume_and_array(
	VkPhysicalDevice physical)
{
	VkPhysicalDeviceProperties properties;
	VkImageFormatProperties image;
	VkImageUsageFlags usage;
	VkResult result;

	/* The limits: some 3D extent and more than one layer. */
	vkGetPhysicalDeviceProperties(physical, &properties);
	if (properties.limits.maxImageDimension3D == 0U)
		return 0;
	if (properties.limits.maxImageArrayLayers < 2U)
		return 0;

	/* A 3D texture of R8G8B8A8_UNORM. */
	usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	result = vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_3D,
	    VK_IMAGE_TILING_OPTIMAL, usage, 0U, &image);
	if (result != VK_SUCCESS)
		return 0;

	/* A 2D array texture of the same format. */
	result = vkGetPhysicalDeviceImageFormatProperties(physical, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_TYPE_2D,
	    VK_IMAGE_TILING_OPTIMAL, usage, 0U, &image);
	if (result != VK_SUCCESS)
		return 0;
	if (image.maxArrayLayers < 2U)
		return 0;

	/* Succeeded: the device has both. */
	return 1;
}

/*
 * Tells whether a physical device and its graphics queue family offer
 * OpenGL ES 3.1: OpenGL ES 3.0, compute on the queue, compute and
 * storage buffer limits, at least four storage image units with a
 * storable format, and at least four samples on a framebuffer with no
 * attachments.
 *
 * Reference: Khronos OpenGL ES 3.1 specification, chapter 20 (minimums
 * of compute workgroups, shared memory, storage buffers, image units
 * and MAX_FRAMEBUFFER_SAMPLES).
 */
static int
vulkan_es31(
	VkPhysicalDevice physical,
	const VkQueueFamilyProperties *family,
	const VkPhysicalDeviceFeatures *features,
	int volume_and_array)
{
	static const VkFormat image_formats[] = {
		VK_FORMAT_R32G32B32A32_SFLOAT,
		VK_FORMAT_R16G16B16A16_SFLOAT,
		VK_FORMAT_R32_SFLOAT,
		VK_FORMAT_R8G8B8A8_UNORM,
		VK_FORMAT_R8G8B8A8_SNORM,
		VK_FORMAT_R32G32B32A32_SINT,
		VK_FORMAT_R16G16B16A16_SINT,
		VK_FORMAT_R8G8B8A8_SINT,
		VK_FORMAT_R32_SINT,
		VK_FORMAT_R32G32B32A32_UINT,
		VK_FORMAT_R16G16B16A16_UINT,
		VK_FORMAT_R8G8B8A8_UINT,
		VK_FORMAT_R32_UINT
	};
	VkPhysicalDeviceProperties properties;
	VkFormatProperties format_properties;
	unsigned index;

	/* OpenGL ES 3.0 and compute on the display's queue family. */
	if (!features->vertexPipelineStoresAndAtomics || !volume_and_array)
		return 0;
	if ((family->queueFlags & VK_QUEUE_COMPUTE_BIT) == 0U)
		return 0;

	/* Compute workgroup, shared memory and storage buffer minimums. */
	vkGetPhysicalDeviceProperties(physical, &properties);
	if (properties.limits.maxComputeWorkGroupInvocations < 128U ||
	    properties.limits.maxComputeWorkGroupSize[0] < 128U ||
	    properties.limits.maxComputeWorkGroupSize[1] < 128U ||
	    properties.limits.maxComputeWorkGroupSize[2] < 64U ||
	    properties.limits.maxComputeWorkGroupCount[0] < 65535U ||
	    properties.limits.maxComputeWorkGroupCount[1] < 65535U ||
	    properties.limits.maxComputeWorkGroupCount[2] < 65535U ||
	    properties.limits.maxComputeSharedMemorySize < 16384U)
		return 0;
	if (properties.limits.maxPerStageDescriptorStorageBuffers < 4U ||
	    properties.limits.maxDescriptorSetStorageBuffers < 4U ||
	    properties.limits.maxStorageBufferRange < (1U << 27))
		return 0;

	/* Image units and attachmentless multisample framebuffers. */
	if (properties.limits.maxPerStageDescriptorStorageImages < 4U ||
	    properties.limits.maxDescriptorSetStorageImages < 4U)
		return 0;
	if ((properties.limits.framebufferNoAttachmentsSampleCounts & (4U | 8U | 16U | 32U | 64U)) == 0U)
		return 0;

	/* At least one image unit format stored in optimal tiling. */
	for (index = 0U; index < sizeof(image_formats) / sizeof(image_formats[0]); index++) {
		vkGetPhysicalDeviceFormatProperties(physical, image_formats[index], &format_properties);
		if ((format_properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) != 0U)
			return 1;
	}

	/* None of the formats can be stored. */
	return 0;
}

/*
 * Releases a display's device and instance.
 */
void
zegl_vulkan_close(
	struct zegl_display *display)
{
	/* The device once it is idle, then the instance. */
	if (display->device != VK_NULL_HANDLE) {
		(void)vkDeviceWaitIdle(display->device);
		vkDestroyDevice(display->device, NULL);
	}

	/* The instance after the device. */
	if (display->instance != VK_NULL_HANDLE)
		vkDestroyInstance(display->instance, NULL);

	/* Nothing is held. */
	display->device = VK_NULL_HANDLE;
	display->instance = VK_NULL_HANDLE;
	display->physical = VK_NULL_HANDLE;
	display->queue = VK_NULL_HANDLE;
	display->es31 = 0;
	display->lost = 0;
}

/*
 * Makes a window surface's Vulkan surface, swapchain and frame objects.
 * Returns EGL_SUCCESS, EGL_BAD_NATIVE_WINDOW when the window cannot be
 * shown, or EGL_BAD_ALLOC.
 */
EGLint
zegl_surface_open(
	struct zegl_surface *surface)
{
	VkWaylandSurfaceCreateInfoKHR wayland;
	struct zegl_display *display;
	VkBool32 supported;
	VkResult result;
	EGLint error;

	/* The Vulkan surface: the Wayland window's wl_surface, or the display's plane. */
	display = surface->display;
	surface->rest_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	if (display->platform == ZEGL_PLATFORM_WAYLAND) {
		memset(&wayland, 0, sizeof(wayland));
		wayland.sType = VK_STRUCTURE_TYPE_WAYLAND_SURFACE_CREATE_INFO_KHR;
		wayland.display = display->native;
		wayland.surface = surface->window->surface;
		result = vkCreateWaylandSurfaceKHR(display->instance, &wayland, NULL, &surface->surface);
		if (result != VK_SUCCESS)
			return EGL_BAD_NATIVE_WINDOW;
		surface->window_generation = surface->window->generation;
	} else {
		error = vulkan_display_surface(surface);
		if (error != EGL_SUCCESS)
			return error;
	}

	/* The queue must present to it. */
	supported = VK_FALSE;
	result = vkGetPhysicalDeviceSurfaceSupportKHR(display->physical, display->family, surface->surface, &supported);
	if (result != VK_SUCCESS || supported == VK_FALSE)
		return EGL_BAD_NATIVE_WINDOW;

	/* The frame's objects, then the swapchain and its framebuffers. */
	error = vulkan_frame_objects(surface);
	if (error != EGL_SUCCESS)
		return error;

	/* The swapchain and its framebuffers. */
	error = vulkan_swapchain(surface);
	if (error != EGL_SUCCESS)
		return error;

	/* Succeeded: the surface can present frames. */
	return EGL_SUCCESS;
}

/*
 * Makes a pbuffer's colour image, depth buffer, pass, framebuffer and
 * frame objects at a size.  Returns EGL_SUCCESS or EGL_BAD_ALLOC.
 */
EGLint
zegl_pbuffer_open(
	struct zegl_surface *surface,
	uint32_t width,
	uint32_t height)
{
	VkFramebufferCreateInfo framebuffer;
	VkImageView attachments[2];
	struct zegl_display *display;
	VkResult result;
	EGLint error;

	/* The size and the layout its image rests in. */
	display = surface->display;
	surface->extent.width = width;
	surface->extent.height = height;
	surface->format = VK_FORMAT_R8G8B8A8_UNORM;
	surface->rest_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	surface->readable = 1;
	surface->writable = 1;

	/* The passes and the frame's objects. */
	error = vulkan_frame_objects(surface);
	if (error != EGL_SUCCESS)
		return error;

	/* The colour image and the depth buffer. */
	error = vulkan_pbuffer_image(surface);
	if (error != EGL_SUCCESS)
		return error;
	error = vulkan_depth(surface);
	if (error != EGL_SUCCESS)
		return error;

	/* The framebuffer over both. */
	attachments[0] = surface->views[0];
	attachments[1] = surface->depth_view;
	memset(&framebuffer, 0, sizeof(framebuffer));
	framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	framebuffer.renderPass = surface->pass;
	framebuffer.attachmentCount = 1U;
	if (surface->depth_format != VK_FORMAT_UNDEFINED)
		framebuffer.attachmentCount = 2U;
	framebuffer.pAttachments = attachments;
	framebuffer.width = width;
	framebuffer.height = height;
	framebuffer.layers = 1U;
	result = vkCreateFramebuffer(display->device, &framebuffer, NULL, &surface->framebuffers[0]);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Succeeded: one image to draw into. */
	surface->image_count = 1U;
	return EGL_SUCCESS;
}

/*
 * Releases a window surface's Vulkan objects, children first.
 */
void
zegl_surface_close(
	struct zegl_surface *surface)
{
	VkDevice device;
	unsigned slot;

	/* Nothing may still run on them. */
	device = surface->display->device;
	if (device != VK_NULL_HANDLE)
		(void)vkDeviceWaitIdle(device);

	/* The swapchain with its framebuffers and views, and a pbuffer's image. */
	vulkan_swapchain_free(surface, 0);
	if (surface->pbuffer_image != VK_NULL_HANDLE)
		vkDestroyImage(device, surface->pbuffer_image, NULL);
	if (surface->pbuffer_memory != VK_NULL_HANDLE)
		vkFreeMemory(device, surface->pbuffer_memory, NULL);

	/* Each slot's objects (its command buffer goes with the pool). */
	for (slot = 0U; slot < ZEGL_SLOTS; slot++) {
		if (surface->renders[slot] != VK_NULL_HANDLE)
			vkDestroySemaphore(device, surface->renders[slot], NULL);
		if (surface->acquires[slot] != VK_NULL_HANDLE)
			vkDestroySemaphore(device, surface->acquires[slot], NULL);
		if (surface->fences[slot] != VK_NULL_HANDLE)
			vkDestroyFence(device, surface->fences[slot], NULL);
	}

	/* The pool with the command buffers, and the passes. */
	if (surface->pool != VK_NULL_HANDLE)
		vkDestroyCommandPool(device, surface->pool, NULL);
	if (surface->pass_load != VK_NULL_HANDLE)
		vkDestroyRenderPass(device, surface->pass_load, NULL);
	if (surface->pass != VK_NULL_HANDLE)
		vkDestroyRenderPass(device, surface->pass, NULL);

	/* The Vulkan surface last. */
	if (surface->surface != VK_NULL_HANDLE)
		vkDestroySurfaceKHR(surface->display->instance, surface->surface, NULL);
}

/*
 * Presents a window surface's frame with a context's state, leaving it to
 * run while the next is recorded (the frame before it is waited for): a
 * frame nothing was drawn into is cleared to the context's clear
 * colour.  A pbuffer's frame is submitted only.  Returns EGL_SUCCESS, or
 * EGL_BAD_SURFACE (or EGL_CONTEXT_LOST) when the frame could not be shown.
 */
EGLint
zegl_surface_present(
	struct zegl_surface *surface,
	struct zegl_context *context)
{
	VkClearValue clear[2];
	float *channels;
	unsigned index;
	EGLint error;

	/* GLES closes what it keeps open in the frame (a framebuffer object's pass) before the frame is submitted. */
	if (context->gles.frame_closing != NULL)
		context->gles.frame_closing(context);

	/* A lost device shows nothing, and what GLES keeps for its frames may still be read by it. */
	if (surface->display->lost)
		return EGL_CONTEXT_LOST;

	/* A pbuffer made to be unwaited leaves what it drew to run. */
	if (surface->unwaited) {
		error = vulkan_swap_unwaited(surface, context);
		return error;
	}

	/*
	 * A pbuffer shows nothing: what it drew is submitted and waited for
	 * (an empty recording, after a readback submitted the rest, is
	 * dropped), and GLES's per-frame resources are free.
	 */
	if (surface->kind == EGL_PBUFFER_BIT) {
		if (surface->frame_open && surface->recorded) {
			error = vulkan_submit(surface, 0, 1);
			if (error != EGL_SUCCESS)
				return error;
		}

		/* The frame is closed either way (an empty recording is ended, not left recording). */
		if (surface->frame_open) {
			zegl_frame_leave_pass(surface);
			(void)vulkan_report("vkEndCommandBuffer (empty)", vkEndCommandBuffer(surface->command));
		}

		/* Closed. */
		surface->frame_open = 0;

		/* The frame's resources, all done. */
		if (context->gles.frame_done != NULL)
			context->gles.frame_done(context, 1);
		surface->frames++;
		return EGL_SUCCESS;
	}

	/* The frame, opened now when GLES drew nothing. */
	error = zegl_frame_begin(surface);
	if (error != EGL_SUCCESS)
		return error;

	/* A frame without a pass is cleared to the clear colour (clamped for the normalized image), which also readies its image for presenting. */
	if (surface->passes == 0U) {
		memset(clear, 0, sizeof(clear));
		channels = clear[0].color.float32;
		for (index = 0U; index < 4U; index++) {
			channels[index] = context->gles.clear_color[index];
			if (!(channels[index] > 0.0f))
				channels[index] = 0.0f;
			if (channels[index] > 1.0f)
				channels[index] = 1.0f;
		}

		/* The depth beside it, and the pass. */
		clear[1].depthStencil.depth = 1.0f;
		zegl_frame_pass(surface, clear);
	}

	/* Submitted and presented; the frame before it is waited for. */
	error = vulkan_submit(surface, 1, 0);
	if (error != EGL_SUCCESS)
		return error;

	/* The size the window's image was attached at. */
	if (surface->window != NULL) {
		surface->window->attached_width = (int)surface->extent.width;
		surface->window->attached_height = (int)surface->extent.height;
	}

	/* GLES's resources of the frames before this one are free again (this one may still run). */
	if (context->gles.frame_done != NULL)
		context->gles.frame_done(context, 0);

	/* Succeeded: the frame is on the window. */
	surface->frames++;
	return EGL_SUCCESS;
}

/*
 * Opens a surface's frame unless it is open: a new swapchain when the
 * window was resized, the next image, and the command buffer recording.
 * Returns EGL_SUCCESS, EGL_BAD_SURFACE when no image can be had, or
 * EGL_CONTEXT_LOST.
 */
EGLint
zegl_frame_begin(
	struct zegl_surface *surface)
{
	VkCommandBufferBeginInfo begin;
	struct zegl_display *display;
	unsigned tries;
	VkResult result;
	EGLint error;

	/* A lost device may still run the command buffer. */
	display = surface->display;
	if (display->lost)
		return EGL_CONTEXT_LOST;

	/* An open frame goes on. */
	if (surface->frame_open)
		return EGL_SUCCESS;

	/* A resized Wayland window gets a new swapchain first. */
	if (surface->window != NULL && surface->window->generation != surface->window_generation)
		surface->stale = 1;

	/* The image to draw into (a pbuffer's one needs no acquire); a swapchain out of date is made again once. */
	surface->image = 0U;
	for (tries = 0U; surface->kind != EGL_PBUFFER_BIT; tries++) {
		/* A stale swapchain is replaced. */
		if (surface->stale) {
			error = vulkan_swapchain(surface);
			if (error != EGL_SUCCESS)
				return error;
		}

		/* The next image the compositor gives back, however long a busy compositor takes (a closed connection ends the wait with an error). */
		result = vkAcquireNextImageKHR(display->device, surface->swapchain, UINT64_MAX, surface->acquired, VK_NULL_HANDLE, &surface->image);
		if (result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR)
			break;

		/* Out of date: once more with a new swapchain. */
		if (result != VK_ERROR_OUT_OF_DATE_KHR || tries >= 1U)
			return EGL_BAD_SURFACE;
		surface->stale = 1;
	}

	/* The command buffer records the frame. */
	(void)vulkan_report("vkResetCommandBuffer", vkResetCommandBuffer(surface->command, 0U));
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vulkan_report("vkBeginCommandBuffer", vkBeginCommandBuffer(surface->command, &begin));
	if (result != VK_SUCCESS)
		return EGL_BAD_SURFACE;

	/* Succeeded: the frame is open, with no pass yet (a pbuffer's has nothing to wait for). */
	surface->frame_open = 1;
	surface->in_pass = 0;
	surface->passes = 0U;
	surface->acquire_waited = 0;
	surface->recorded = 0;
	surface->prelude = 0;
	surface->copies = 0;
	if (surface->kind == EGL_PBUFFER_BIT) {
		surface->acquire_waited = 1;
		vulkan_pbuffer_layouts(surface);
	}

	/* The frame is open. */
	return EGL_SUCCESS;
}

/*
 * Enters a render pass over the frame's image unless one is open.  The
 * frame's first pass clears the colour to clear[0] and the depth and
 * stencil to clear[1] (NULL: black, 1 and 0); later passes load them.
 */
void
zegl_frame_pass(
	struct zegl_surface *surface,
	const VkClearValue *clear)
{
	VkRenderPassBeginInfo pass;
	VkClearValue values[2];
	int first_clears;

	/* An open pass goes on. */
	if (surface->in_pass)
		return;

	/* The clear values of a first pass. */
	memset(values, 0, sizeof(values));
	values[1].depthStencil.depth = 1.0f;
	if (clear != NULL)
		memcpy(values, clear, sizeof(values));

	/* The first pass clears, a later one loads (a pbuffer's first one too, unless it is a whole clear). */
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = surface->pass_load;
	first_clears = 0;
	if (surface->passes == 0U && (surface->kind != EGL_PBUFFER_BIT || clear != NULL))
		first_clears = 1;
	if (first_clears) {
		pass.renderPass = surface->pass;
		pass.clearValueCount = 2U;
		pass.pClearValues = values;
	}

	/* The pass over the image's framebuffer. */
	pass.framebuffer = surface->framebuffers[surface->image];
	pass.renderArea.extent = surface->extent;
	vkCmdBeginRenderPass(surface->command, &pass, VK_SUBPASS_CONTENTS_INLINE);
	surface->in_pass = 1;
	surface->passes++;
	surface->recorded = 1;
}

/*
 * Leaves the frame's render pass, if one is open.
 */
void
zegl_frame_leave_pass(
	struct zegl_surface *surface)
{
	/* Only an open pass ends. */
	if (!surface->in_pass)
		return;

	/* The image is ready to present again. */
	vkCmdEndRenderPass(surface->command);
	surface->in_pass = 0;
}

/*
 * Submits what the frame recorded so far and waits for it, keeping the
 * frame open for more (glReadPixels).  Returns EGL_SUCCESS, or
 * EGL_CONTEXT_LOST.
 */
EGLint
zegl_frame_flush(
	struct zegl_surface *surface)
{
	EGLint error;

	/* The recording so far, done. */
	error = vulkan_submit(surface, 0, 1);
	if (error != EGL_SUCCESS)
		return error;

	/* The command buffer records the rest of the frame. */
	error = vulkan_resume(surface);
	if (error != EGL_SUCCESS)
		return error;

	/* Succeeded: the frame is open again. */
	return EGL_SUCCESS;
}

/*
 * Returns the command buffer that runs before everything the open frame
 * records, begun at its first use in the slot; VK_NULL_HANDLE when there
 * is no open frame or it cannot record.  The frame is submitted then even
 * when nothing else is recorded in it.
 */
VkCommandBuffer
zegl_frame_prelude(
	struct zegl_surface *surface)
{
	VkCommandBufferBeginInfo begin;
	VkCommandBuffer prelude;
	VkResult result;

	/* A frame that records, on a device that still works. */
	if (!surface->frame_open || surface->display->lost)
		return VK_NULL_HANDLE;

	/* The slot's prelude, which the slot's last submission is done with. */
	prelude = surface->preludes[surface->slot];
	if (!surface->prelude) {
		(void)vulkan_report("vkResetCommandBuffer", vkResetCommandBuffer(prelude, 0U));
		memset(&begin, 0, sizeof(begin));
		begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
		begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
		result = vulkan_report("vkBeginCommandBuffer (prelude)", vkBeginCommandBuffer(prelude, &begin));
		if (result != VK_SUCCESS)
			return VK_NULL_HANDLE;
		surface->prelude = 1;
	}

	/* Succeeded: it records, and the frame is to be submitted with it. */
	surface->recorded = 1;
	surface->copies = 1;
	return prelude;
}

/*
 * Submits what an unwaited surface's frame recorded so far without
 * waiting for it, and keeps the frame open in the other slot, whose last
 * submission is waited for: at most one earlier submission still runs.
 * The caller closed its passes and records again what the command buffer
 * kept.  Returns EGL_SUCCESS, or EGL_CONTEXT_LOST.
 */
EGLint
zegl_frame_submit(
	struct zegl_surface *surface)
{
	EGLint error;

	/* The recording so far, left to run. */
	error = vulkan_submit(surface, 0, 0);
	if (error != EGL_SUCCESS)
		return error;

	/* The other slot's command buffer records the rest of the frame. */
	error = vulkan_resume(surface);
	if (error != EGL_SUCCESS)
		return error;

	/*
	 * Succeeded: part of the frame is running, which the next swap is
	 * told.  The change of slot waited for the submission before this one,
	 * so every earlier frame of the surface is done.
	 */
	surface->flushed = 1;
	return EGL_SUCCESS;
}

/*
 * Tells, without waiting, whether a surface's submission of a number is
 * done, asking the pending slots' fences.  Returns 1 when done, 0 when it
 * is not yet (or was not made), and -1 when the device is lost.
 */
int
zegl_submission_done(
	struct zegl_surface *surface,
	uint64_t number)
{
	/* A lost device finishes nothing more. */
	if (surface->display->lost)
		return -1;

	/* Known done already. */
	if (number <= surface->completed)
		return 1;

	/* The fences asked. */
	vulkan_poll(surface);
	if (surface->display->lost)
		return -1;
	if (number <= surface->completed)
		return 1;

	/* Still running, or not submitted yet. */
	return 0;
}

/*
 * Returns the first depth and stencil format the device can attach, and
 * its aspects; VK_FORMAT_UNDEFINED when none.  Window surfaces' depth
 * buffers and libGLESv2's renderbuffers use it.
 */
VkFormat
zegl_depth_format(
	struct zegl_display *display,
	VkImageAspectFlags *aspects)
{
	static const VkFormat formats[] = {
		VK_FORMAT_D24_UNORM_S8_UINT,
		VK_FORMAT_D32_SFLOAT_S8_UINT,
		VK_FORMAT_D16_UNORM_S8_UINT,
		VK_FORMAT_D32_SFLOAT,
		VK_FORMAT_X8_D24_UNORM_PACK32,
		VK_FORMAT_D16_UNORM
	};
	VkFormatProperties properties;
	unsigned index;

	/* The first one with a stencil the device can attach, else one without. */
	for (index = 0U; index < sizeof(formats) / sizeof(formats[0]); index++) {
		vkGetPhysicalDeviceFormatProperties(display->physical, formats[index], &properties);
		if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) == 0U)
			continue;

		/* The first three have a stencil. */
		*aspects = VK_IMAGE_ASPECT_DEPTH_BIT;
		if (index < 3U)
			*aspects |= VK_IMAGE_ASPECT_STENCIL_BIT;
		return formats[index];
	}

	/* The device has none. */
	*aspects = 0U;
	return VK_FORMAT_UNDEFINED;
}

/* Makes a display-direct surface: the first display's first mode on the first plane that can show it. */
static EGLint
vulkan_display_surface(
	struct zegl_surface *surface)
{
	VkDisplayPropertiesKHR displays[4];
	VkDisplayModePropertiesKHR modes[16];
	VkDisplayPlanePropertiesKHR planes[8];
	VkDisplayKHR supported[8];
	VkDisplaySurfaceCreateInfoKHR create;
	struct zegl_display *display;
	uint32_t display_count;
	uint32_t mode_count;
	uint32_t plane_count;
	uint32_t supported_count;
	uint32_t plane;
	uint32_t index;
	VkResult result;

	/* The first display and its first (preferred) mode. */
	display = surface->display;
	display_count = 4U;
	result = vkGetPhysicalDeviceDisplayPropertiesKHR(display->physical, &display_count, displays);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || display_count == 0U)
		return EGL_BAD_NATIVE_WINDOW;

	/* Its first mode, which the display prefers. */
	mode_count = 16U;
	result = vkGetDisplayModePropertiesKHR(display->physical, displays[0].display, &mode_count, modes);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || mode_count == 0U)
		return EGL_BAD_NATIVE_WINDOW;

	/* A plane that can show that display. */
	plane_count = 8U;
	result = vkGetPhysicalDeviceDisplayPlanePropertiesKHR(display->physical, &plane_count, planes);
	if ((result != VK_SUCCESS && result != VK_INCOMPLETE) || plane_count == 0U)
		return EGL_BAD_NATIVE_WINDOW;

	/* The first plane whose supported displays include it. */
	for (plane = 0U; plane < plane_count; plane++) {
		supported_count = 8U;
		result = vkGetDisplayPlaneSupportedDisplaysKHR(display->physical, plane, &supported_count, supported);
		if (result != VK_SUCCESS && result != VK_INCOMPLETE)
			continue;
		for (index = 0U; index < supported_count; index++) {
			if (supported[index] == displays[0].display)
				break;
		}

		/* This plane shows the display. */
		if (index < supported_count)
			break;
	}

	/* No plane shows it. */
	if (plane == plane_count)
		return EGL_BAD_NATIVE_WINDOW;

	/* The whole mode, opaque, unrotated. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR;
	create.displayMode = modes[0].displayMode;
	create.planeIndex = plane;
	create.planeStackIndex = planes[plane].currentStackIndex;
	create.transform = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
	create.globalAlpha = 1.0f;
	create.alphaMode = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
	create.imageExtent = modes[0].parameters.visibleRegion;
	result = vkCreateDisplayPlaneSurfaceKHR(display->instance, &create, NULL, &surface->surface);
	if (result != VK_SUCCESS)
		return EGL_BAD_NATIVE_WINDOW;

	/* Succeeded: the surface covers the display. */
	return EGL_SUCCESS;
}

/* Makes (or makes again) the swapchain at the window's size, and a view and a framebuffer per image. */
static EGLint
vulkan_swapchain(
	struct zegl_surface *surface)
{
	VkSurfaceCapabilitiesKHR capabilities;
	VkSurfaceFormatKHR formats[16];
	VkPresentModeKHR modes[8];
	VkSwapchainCreateInfoKHR create;
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo framebuffer;
	VkImageView attachments[2];
	struct zegl_display *display;
	VkSwapchainKHR old;
	EGLint error;
	VkPresentModeKHR mode;
	uint32_t count;
	uint32_t index;
	VkResult result;

	/* The old framebuffers go; the old swapchain is handed to the new one. */
	display = surface->display;
	(void)vkDeviceWaitIdle(display->device);
	vulkan_swapchain_free(surface, 1);
	old = surface->swapchain;

	/* An 8-bit UNORM format the surface takes. */
	count = 16U;
	result = vkGetPhysicalDeviceSurfaceFormatsKHR(display->physical, surface->surface, &count, formats);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EGL_BAD_NATIVE_WINDOW;
	surface->format = VK_FORMAT_UNDEFINED;
	for (index = 0U; index < count; index++) {
		if (formats[index].format == VK_FORMAT_B8G8R8A8_UNORM || formats[index].format == VK_FORMAT_R8G8B8A8_UNORM) {
			surface->format = formats[index].format;
			break;
		}
	}

	/* Without one the colours cannot be shown as GLES writes them. */
	if (surface->format == VK_FORMAT_UNDEFINED)
		return EGL_BAD_NATIVE_WINDOW;

	/* The size: the Wayland window's, or the surface's own. */
	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(display->physical, surface->surface, &capabilities);
	if (result != VK_SUCCESS)
		return EGL_BAD_NATIVE_WINDOW;
	surface->extent = capabilities.currentExtent;
	if (surface->window != NULL) {
		surface->extent.width = (uint32_t)surface->window->width;
		surface->extent.height = (uint32_t)surface->window->height;
		surface->window_generation = surface->window->generation;
	}

	/* FIFO, or MAILBOX for a swap interval of 0 when the surface has it. */
	mode = VK_PRESENT_MODE_FIFO_KHR;
	count = 8U;
	result = vkGetPhysicalDeviceSurfacePresentModesKHR(display->physical, surface->surface, &count, modes);
	for (index = 0U; surface->interval == 0 && (result == VK_SUCCESS || result == VK_INCOMPLETE) && index < count; index++) {
		if (modes[index] == VK_PRESENT_MODE_MAILBOX_KHR)
			mode = VK_PRESENT_MODE_MAILBOX_KHR;
	}

	/* The swapchain: three images when allowed. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	create.surface = surface->surface;
	create.minImageCount = 3U;
	if (create.minImageCount < capabilities.minImageCount)
		create.minImageCount = capabilities.minImageCount;
	if (capabilities.maxImageCount != 0U && create.minImageCount > capabilities.maxImageCount)
		create.minImageCount = capabilities.maxImageCount;
	create.imageFormat = surface->format;
	create.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	create.imageExtent = surface->extent;
	create.imageArrayLayers = 1U;
	create.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	surface->readable = 0;
	if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0U) {
		create.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		surface->readable = 1;
	}

	/* Copied into by a blit when the surface allows it. */
	surface->writable = 0;
	if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0U) {
		create.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		surface->writable = 1;
	}

	/* One queue family uses the images. */
	create.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.preTransform = capabilities.currentTransform;

	/*
	 * A config with alpha makes a see-through window: the compositor
	 * blends the images by their alpha, which OpenGL ES writes
	 * premultiplied, as a Wayland EGL window's buffers of an alpha config
	 * are (ARGB8888 rather than XRGB8888).  A config without alpha, or a
	 * surface that cannot blend, is opaque.
	 */
	create.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	if (surface->config != NULL &&
	    surface->config->alpha > 0 &&
	    (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0U) {
		create.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
	}

	/* The present mode, and the old swapchain the new one replaces. */
	create.presentMode = mode;
	create.clipped = VK_TRUE;
	create.oldSwapchain = old;
	surface->swapchain = VK_NULL_HANDLE;
	result = vkCreateSwapchainKHR(display->device, &create, NULL, &surface->swapchain);
	if (old != VK_NULL_HANDLE)
		vkDestroySwapchainKHR(display->device, old, NULL);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* The depth buffer at the new size. */
	error = vulkan_depth(surface);
	if (error != EGL_SUCCESS)
		return error;

	/* Its images. */
	surface->image_count = ZEGL_IMAGES;
	result = vkGetSwapchainImagesKHR(display->device, surface->swapchain, &surface->image_count, surface->images);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EGL_BAD_ALLOC;

	/* A view and a framebuffer for each. */
	for (index = 0U; index < surface->image_count; index++) {
		memset(&view, 0, sizeof(view));
		view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view.image = surface->images[index];
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = surface->format;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view.subresourceRange.levelCount = 1U;
		view.subresourceRange.layerCount = 1U;
		result = vkCreateImageView(display->device, &view, NULL, &surface->views[index]);
		if (result != VK_SUCCESS)
			return EGL_BAD_ALLOC;

		/* The framebuffer over the view, and the depth buffer's when there is one. */
		attachments[0] = surface->views[index];
		attachments[1] = surface->depth_view;
		memset(&framebuffer, 0, sizeof(framebuffer));
		framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		framebuffer.renderPass = surface->pass;
		framebuffer.attachmentCount = 1U;
		if (surface->depth_format != VK_FORMAT_UNDEFINED)
			framebuffer.attachmentCount = 2U;
		framebuffer.pAttachments = attachments;
		framebuffer.width = surface->extent.width;
		framebuffer.height = surface->extent.height;
		framebuffer.layers = 1U;
		result = vkCreateFramebuffer(display->device, &framebuffer, NULL, &surface->framebuffers[index]);
		if (result != VK_SUCCESS)
			return EGL_BAD_ALLOC;
	}

	/* Succeeded: the swapchain matches the window. */
	surface->stale = 0;
	return EGL_SUCCESS;
}

/* Releases the framebuffers and views, and the swapchain unless it is kept to hand to the next one. */
static void
vulkan_swapchain_free(
	struct zegl_surface *surface,
	int keep_swapchain)
{
	VkDevice device;
	uint32_t index;

	/* Each image's framebuffer and view. */
	device = surface->display->device;
	for (index = 0U; index < ZEGL_IMAGES; index++) {
		if (surface->framebuffers[index] != VK_NULL_HANDLE)
			vkDestroyFramebuffer(device, surface->framebuffers[index], NULL);
		if (surface->views[index] != VK_NULL_HANDLE)
			vkDestroyImageView(device, surface->views[index], NULL);
		surface->framebuffers[index] = VK_NULL_HANDLE;
		surface->views[index] = VK_NULL_HANDLE;
	}

	/* No images until the next swapchain. */
	surface->image_count = 0U;

	/* The depth buffer goes with the size it had. */
	if (surface->depth_view != VK_NULL_HANDLE)
		vkDestroyImageView(device, surface->depth_view, NULL);
	if (surface->depth_image != VK_NULL_HANDLE)
		vkDestroyImage(device, surface->depth_image, NULL);
	if (surface->depth_memory != VK_NULL_HANDLE)
		vkFreeMemory(device, surface->depth_memory, NULL);
	surface->depth_view = VK_NULL_HANDLE;
	surface->depth_image = VK_NULL_HANDLE;
	surface->depth_memory = VK_NULL_HANDLE;

	/* The swapchain itself, when it is not handed on. */
	if (!keep_swapchain && surface->swapchain != VK_NULL_HANDLE) {
		vkDestroySwapchainKHR(device, surface->swapchain, NULL);
		surface->swapchain = VK_NULL_HANDLE;
	}
}

/* Makes the frame's render pass, command buffer, fence and semaphores. */
static EGLint
vulkan_frame_objects(
	struct zegl_surface *surface)
{
	VkSurfaceFormatKHR formats[16];
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo command;
	VkFenceCreateInfo fence;
	VkSemaphoreCreateInfo semaphore;
	struct zegl_display *display;
	VkFormat format;
	uint32_t count;
	uint32_t index;
	unsigned slot;
	VkResult result;
	EGLint error;

	/* The format the swapchain will have (the pass is made once, before it); a pbuffer's is RGBA. */
	display = surface->display;
	count = 0U;
	result = VK_SUCCESS;
	if (surface->surface != VK_NULL_HANDLE) {
		count = 16U;
		result = vkGetPhysicalDeviceSurfaceFormatsKHR(display->physical, surface->surface, &count, formats);
	}

	/* A surface whose formats cannot be read is not one. */
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EGL_BAD_NATIVE_WINDOW;
	format = VK_FORMAT_UNDEFINED;
	if (surface->surface == VK_NULL_HANDLE)
		format = VK_FORMAT_R8G8B8A8_UNORM;
	for (index = 0U; index < count; index++) {
		if (formats[index].format == VK_FORMAT_B8G8R8A8_UNORM || formats[index].format == VK_FORMAT_R8G8B8A8_UNORM) {
			format = formats[index].format;
			break;
		}
	}

	/* Without an 8-bit UNORM format there is no frame. */
	if (format == VK_FORMAT_UNDEFINED)
		return EGL_BAD_NATIVE_WINDOW;

	/* The depth and stencil format, when the config has either. */
	surface->depth_format = VK_FORMAT_UNDEFINED;
	surface->depth_aspects = 0U;
	if (surface->config != NULL && (surface->config->depth > 0 || surface->config->stencil > 0))
		surface->depth_format = zegl_depth_format(display, &surface->depth_aspects);

	/* The pass that clears, then the one that loads. */
	error = vulkan_pass(surface, format, VK_ATTACHMENT_LOAD_OP_CLEAR, &surface->pass);
	if (error != EGL_SUCCESS)
		return error;
	error = vulkan_pass(surface, format, VK_ATTACHMENT_LOAD_OP_LOAD, &surface->pass_load);
	if (error != EGL_SUCCESS)
		return error;

	/* A pool whose one buffer is recorded again each frame. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = display->family;
	result = vkCreateCommandPool(display->device, &pool, NULL, &surface->pool);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* A command buffer for each slot, and a prelude. */
	memset(&command, 0, sizeof(command));
	command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	command.commandPool = surface->pool;
	command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	command.commandBufferCount = ZEGL_SLOTS;
	result = vkAllocateCommandBuffers(display->device, &command, surface->commands);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;
	result = vkAllocateCommandBuffers(display->device, &command, surface->preludes);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Each slot's fence, the semaphore the acquire signals and the one the present waits for. */
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	for (slot = 0U; slot < ZEGL_SLOTS; slot++) {
		result = vkCreateFence(display->device, &fence, NULL, &surface->fences[slot]);
		if (result != VK_SUCCESS)
			return EGL_BAD_ALLOC;
		result = vkCreateSemaphore(display->device, &semaphore, NULL, &surface->acquires[slot]);
		if (result != VK_SUCCESS)
			return EGL_BAD_ALLOC;
		result = vkCreateSemaphore(display->device, &semaphore, NULL, &surface->renders[slot]);
		if (result != VK_SUCCESS)
			return EGL_BAD_ALLOC;
		surface->pending[slot] = 0;
	}

	/* Succeeded: frames can be recorded, the first in the first slot. */
	vulkan_slot_use(surface, 0U);
	return EGL_SUCCESS;
}

/* Makes the depth buffer at the surface's size, when its config has one. */
static EGLint
vulkan_depth(
	struct zegl_surface *surface)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkImageViewCreateInfo view;
	VkFormatProperties properties;
	struct zegl_display *display;
	VkResult result;

	/* Nothing without a depth format. */
	display = surface->display;
	if (surface->depth_format == VK_FORMAT_UNDEFINED)
		return EGL_SUCCESS;

	/* An attachment, copied from and into when the format's features say it may be (a blit of the depth). */
	memset(&properties, 0, sizeof(properties));
	vkGetPhysicalDeviceFormatProperties(display->physical, surface->depth_format, &properties);
	surface->depth_usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	if ((properties.optimalTilingFeatures & (VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_BLIT_SRC_BIT)) != 0U)
		surface->depth_usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	if ((properties.optimalTilingFeatures & (VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT)) != 0U)
		surface->depth_usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;

	/* The image, the swapchain's size. */
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = surface->depth_format;
	image.extent.width = surface->extent.width;
	image.extent.height = surface->extent.height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = surface->depth_usage;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(display->device, &image, NULL, &surface->depth_image);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Its memory, on the device. */
	vkGetImageMemoryRequirements(display->device, surface->depth_image, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = vulkan_memory_type(display, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	result = vkAllocateMemory(display->device, &allocate, NULL, &surface->depth_memory);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Bound to the image. */
	result = vkBindImageMemory(display->device, surface->depth_image, surface->depth_memory, 0U);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* The view the framebuffers use. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = surface->depth_image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = surface->depth_format;
	view.subresourceRange.aspectMask = surface->depth_aspects;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(display->device, &view, NULL, &surface->depth_view);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Succeeded: the depth buffer. */
	return EGL_SUCCESS;
}

/*
 * Makes a render pass over the colour image (and the depth buffer): one
 * that clears both, or one that loads what an earlier pass left.  Both
 * leave the colour image ready to present and wait for earlier passes and
 * copies.
 */
static EGLint
vulkan_pass(
	struct zegl_surface *surface,
	VkFormat format,
	VkAttachmentLoadOp load,
	VkRenderPass *pass)
{
	VkAttachmentDescription attachments[2];
	VkAttachmentReference colour;
	VkAttachmentReference depth;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo create;
	VkResult result;

	/* The colour image: undefined before a clearing pass, in its resting layout before a loading one and after either. */
	memset(attachments, 0, sizeof(attachments));
	attachments[0].format = format;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = load;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = surface->rest_layout;
	if (load == VK_ATTACHMENT_LOAD_OP_CLEAR)
		attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = surface->rest_layout;
	colour.attachment = 0U;
	colour.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	/* The depth buffer, kept between the passes of a frame. */
	attachments[1].format = surface->depth_format;
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = load;
	attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[1].stencilLoadOp = load;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	if (load == VK_ATTACHMENT_LOAD_OP_CLEAR)
		attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	depth.attachment = 1U;
	depth.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

	/* One subpass drawing into both. */
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &colour;
	if (surface->depth_format != VK_FORMAT_UNDEFINED)
		subpass.pDepthStencilAttachment = &depth;

	/* Earlier passes, copies and the acquire come first. */
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0U;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
	dependency.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT |
		VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;

	/* The pass. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	create.attachmentCount = 1U;
	if (surface->depth_format != VK_FORMAT_UNDEFINED)
		create.attachmentCount = 2U;
	create.pAttachments = attachments;
	create.subpassCount = 1U;
	create.pSubpasses = &subpass;
	create.dependencyCount = 1U;
	create.pDependencies = &dependency;
	result = vkCreateRenderPass(surface->display->device, &create, NULL, pass);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Succeeded: the pass. */
	return EGL_SUCCESS;
}

/*
 * Ends and submits the frame's recording: the first submission of a frame
 * waits for the acquire.  With wait it is waited for.  The present's also
 * signals the semaphore the present waits for and presents.  Without wait
 * the submission is left to run: the frame moves to the other slot, whose
 * last submission is waited for.
 */
static EGLint
vulkan_submit(
	struct zegl_surface *surface,
	int present,
	int wait)
{
	VkSubmitInfo submit;
	VkPresentInfoKHR presenting;
	VkPipelineStageFlags stage;
	VkCommandBuffer buffers[2];
	struct zegl_display *display;
	VkResult presented;
	unsigned slot;
	uint32_t count;
	VkResult result;
	EGLint error;
	int again;

	/* The recording ends outside any pass; nothing is recorded after it yet. */
	display = surface->display;
	zegl_frame_leave_pass(surface);
	result = vulkan_report("vkEndCommandBuffer", vkEndCommandBuffer(surface->command));
	surface->frame_open = 0;
	surface->recorded = 0;

	/* The prelude, when there is one, runs first. */
	count = 0U;
	if (surface->prelude) {
		buffers[count] = surface->preludes[surface->slot];
		count++;
		if (result == VK_SUCCESS)
			result = vulkan_report("vkEndCommandBuffer (prelude)", vkEndCommandBuffer(surface->preludes[surface->slot]));
		surface->prelude = 0;
	}

	/* Then the frame's own recording. */
	buffers[count] = surface->command;
	count++;
	surface->copies = 0;
	if (result != VK_SUCCESS) {
		/* The recorded work is gone, so nothing later may show an image as if it were done. */
		display->lost = 1;
		return EGL_CONTEXT_LOST;
	}

	/* Another surface's submission was lost meanwhile: this one is dropped. */
	if (display->lost)
		return EGL_CONTEXT_LOST;

	/* The fence of this submission. */
	result = vulkan_report("vkResetFences", vkResetFences(display->device, 1U, &surface->fence));
	again = zegl_submit_again(display, result);
	if (again)
		result = vulkan_report("vkResetFences (again)", vkResetFences(display->device, 1U, &surface->fence));
	if (result != VK_SUCCESS) {
		display->lost = 1;
		return EGL_CONTEXT_LOST;
	}

	/* The submission; the frame's first waits for the acquire before anything touches the image. */
	stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	if (!surface->acquire_waited) {
		submit.waitSemaphoreCount = 1U;
		submit.pWaitSemaphores = &surface->acquired;
		submit.pWaitDstStageMask = &stage;
		surface->acquire_waited = 1;
	}

	/* The command buffers, and the semaphore the present waits for when this is the present's submission. */
	submit.commandBufferCount = count;
	submit.pCommandBuffers = buffers;
	if (present) {
		submit.signalSemaphoreCount = 1U;
		submit.pSignalSemaphores = &surface->rendered;
	}

	/* Submitted. */
	result = vulkan_report("vkQueueSubmit", vkQueueSubmit(display->queue, 1U, &submit, surface->fence));
	again = zegl_submit_again(display, result);
	if (again)
		result = vulkan_report("vkQueueSubmit (again)", vkQueueSubmit(display->queue, 1U, &submit, surface->fence));
	if (result != VK_SUCCESS) {
		/* A submission the queue refused twice, or for another reason, is lost work: the device counts as lost. */
		display->lost = 1;
		return EGL_CONTEXT_LOST;
	}

	/* The submission's number and time, which a later question about it names. */
	surface->submits++;
	surface->numbers[surface->slot] = surface->submits;
	surface->made[surface->slot] = vulkan_now();

	/* One waited for: the fence signals after every earlier submission too, so nothing is in flight. */
	if (wait) {
		error = vulkan_wait(surface);
		if (error != EGL_SUCCESS)
			return error;
		for (slot = 0U; slot < ZEGL_SLOTS; slot++)
			surface->pending[slot] = 0;
		return EGL_SUCCESS;
	}

	/* Presented; a swapchain that no longer matches is made again at the next frame. */
	presented = VK_SUCCESS;
	if (present) {
		memset(&presenting, 0, sizeof(presenting));
		presenting.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
		presenting.waitSemaphoreCount = 1U;
		presenting.pWaitSemaphores = &surface->rendered;
		presenting.swapchainCount = 1U;
		presenting.pSwapchains = &surface->swapchain;
		presenting.pImageIndices = &surface->image;
		presented = vkQueuePresentKHR(display->queue, &presenting);
		if (presented == VK_SUBOPTIMAL_KHR || presented == VK_ERROR_OUT_OF_DATE_KHR)
			surface->stale = 1;
	}

	/* The submitted frame runs on (shown or not); the next frame records in the other slot once the frame there is done. */
	surface->pending[surface->slot] = 1;
	slot = (surface->slot + 1U) % ZEGL_SLOTS;
	vulkan_slot_use(surface, slot);
	if (surface->pending[slot]) {
		error = vulkan_wait(surface);
		if (error != EGL_SUCCESS)
			return error;
		surface->pending[slot] = 0;
	}

	/* A present that failed otherwise leaves the frame unshown. */
	if (presented != VK_SUCCESS && presented != VK_SUBOPTIMAL_KHR && presented != VK_ERROR_OUT_OF_DATE_KHR)
		return EGL_BAD_SURFACE;

	/* Succeeded: the submissions before this one are done. */
	return EGL_SUCCESS;
}

/* Starts recording, in the slot the frame records in, the rest of a frame just submitted.  Returns EGL_SUCCESS, or EGL_CONTEXT_LOST. */
static EGLint
vulkan_resume(
	struct zegl_surface *surface)
{
	VkCommandBufferBeginInfo begin;
	VkResult result;

	/* The command buffer records again. */
	(void)vulkan_report("vkResetCommandBuffer", vkResetCommandBuffer(surface->command, 0U));
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vulkan_report("vkBeginCommandBuffer (flush)", vkBeginCommandBuffer(surface->command, &begin));
	if (result != VK_SUCCESS) {
		/* The rest of the frame has nowhere to be recorded. */
		surface->display->lost = 1;
		return EGL_CONTEXT_LOST;
	}

	/* Succeeded: the frame is open again. */
	surface->frame_open = 1;
	return EGL_SUCCESS;
}

/*
 * Swaps an unwaited pbuffer: what it recorded is submitted and left to
 * run, the submission before it having been waited for when the slot
 * changed, and GLES's frames before this one are done.  With nothing
 * recorded nothing is submitted, and GLES's frame moves on only as far as
 * the submissions allow.  A surface may be shared by two contexts: a
 * context's frame before the newest one was submitted before the newest
 * submission, so the slot's wait covers it too.  Returns EGL_SUCCESS, or
 * EGL_CONTEXT_LOST.
 */
static EGLint
vulkan_swap_unwaited(
	struct zegl_surface *surface,
	struct zegl_context *context)
{
	EGLint error;
	int settled;

	/* A recording is submitted without waiting: this frame may still run, the ones before it are done. */
	if (surface->frame_open && surface->recorded) {
		error = vulkan_submit(surface, 0, 0);
		if (error != EGL_SUCCESS)
			return error;
		surface->flushed = 0;
		if (context->gles.frame_done != NULL)
			context->gles.frame_done(context, 0);
		surface->frames++;
		return EGL_SUCCESS;
	}

	/* An empty recording is ended, not left recording. */
	if (surface->frame_open) {
		zegl_frame_leave_pass(surface);
		(void)vulkan_report("vkEndCommandBuffer (empty)", vkEndCommandBuffer(surface->command));
	}

	/* Closed. */
	surface->frame_open = 0;

	/* Whether an earlier submission still runs; a lost device is reported now. */
	settled = zegl_surface_settled(surface);
	if (surface->display->lost)
		return EGL_CONTEXT_LOST;

	/*
	 * All done: GLES's frame is done.  Part of it flushed and still running
	 * (the flush's change of slot waited for the submission before it, so
	 * the earlier frames are done): it is left running.  Otherwise the
	 * frame goes on, or two empty swaps would free what a running
	 * submission reads.
	 */
	if (context->gles.frame_done != NULL) {
		if (settled) {
			context->gles.frame_done(context, 1);
		} else if (surface->flushed) {
			context->gles.frame_done(context, 0);
		}
	}

	/* Succeeded: nothing new runs. */
	surface->flushed = 0;
	surface->frames++;
	return EGL_SUCCESS;
}

/*
 * Waits for the last submission of the slot the frame records in.  One that
 * is not seen to end in time may still run, so the device counts as lost.
 * Returns EGL_SUCCESS, or EGL_CONTEXT_LOST.
 */
static EGLint
vulkan_wait(
	struct zegl_surface *surface)
{
	struct zegl_display *display;
	VkResult result;

	/* The slot's fence. */
	display = surface->display;
	result = vulkan_report("vkWaitForFences", vkWaitForFences(display->device, 1U, &surface->fence, VK_TRUE, ZEGL_TIMEOUT));
	if (result != VK_SUCCESS) {
		display->lost = 1;
		return EGL_CONTEXT_LOST;
	}

	/* Succeeded: the slot's objects are free. */
	vulkan_completed(surface, surface->numbers[surface->slot]);
	return EGL_SUCCESS;
}

/*
 * Makes a slot the one the frame records in: its command buffer, fence
 * and semaphores become the surface's.
 */
static void
vulkan_slot_use(
	struct zegl_surface *surface,
	unsigned slot)
{
	/* The slot's objects. */
	surface->slot = slot;
	surface->command = surface->commands[slot];
	surface->fence = surface->fences[slot];
	surface->acquired = surface->acquires[slot];
	surface->rendered = surface->renders[slot];
}

/*
 * Waits until everything submitted to the display's queue is done, the
 * frames in flight too.  Returns EGL_SUCCESS, or EGL_CONTEXT_LOST.
 */
EGLint
zegl_retire(
	struct zegl_display *display)
{
	VkResult result;

	/* A lost device is not waited for again. */
	if (display->lost)
		return EGL_CONTEXT_LOST;

	/* The queue idle. */
	result = vulkan_report("vkQueueWaitIdle", vkQueueWaitIdle(display->queue));
	if (result != VK_SUCCESS) {
		/* A queue that does not come to rest is a lost device. */
		display->lost = 1;
		return EGL_CONTEXT_LOST;
	}

	/* Succeeded: nothing runs. */
	return EGL_SUCCESS;
}

/*
 * Tells whether a refused vkResetFences or vkQueueSubmit is to be made once
 * more: only when the memory ran short, which leaves what the call took as
 * it was, and the queue then came to rest; a queue that does not is a lost
 * device.  Returns 1 or 0.
 */
int
zegl_submit_again(
	struct zegl_display *display,
	VkResult result)
{
	VkResult idle;

	/* Only a shortage of memory, which changes nothing, is tried again. */
	if (result != VK_ERROR_OUT_OF_HOST_MEMORY && result != VK_ERROR_OUT_OF_DEVICE_MEMORY)
		return 0;

	/* What was submitted before runs to its end and gives its memory back. */
	idle = vulkan_report("vkQueueWaitIdle (again)", vkQueueWaitIdle(display->queue));
	if (idle != VK_SUCCESS) {
		display->lost = 1;
		return 0;
	}

	/* Succeeded: the call is made once more. */
	return 1;
}

/*
 * Reports, without waiting, whether none of a surface's presented frames
 * still runs.  Returns 1 or 0.
 */
int
zegl_surface_settled(
	struct zegl_surface *surface)
{
	unsigned slot;

	/* Each slot whose frame was not waited for, asked. */
	vulkan_poll(surface);
	for (slot = 0U; slot < ZEGL_SLOTS; slot++) {
		if (surface->pending[slot])
			return 0;
	}

	/* Every frame is done. */
	return 1;
}

/*
 * Asks each pending slot's fence, without waiting.  For an unwaited
 * surface a lost device, or a submission that outlasted ZEGL_TIMEOUT,
 * marks the display lost, as a wait would.
 */
static void
vulkan_poll(
	struct zegl_surface *surface)
{
	struct zegl_display *display;
	VkResult status;
	unsigned slot;

	/* Each slot whose submission was not waited for. */
	display = surface->display;
	for (slot = 0U; slot < ZEGL_SLOTS; slot++) {
		if (!surface->pending[slot])
			continue;
		status = vkGetFenceStatus(display->device, surface->fences[slot]);

		/* One seen done frees its slot, and says every earlier one is done. */
		if (status == VK_SUCCESS) {
			surface->pending[slot] = 0;
			vulkan_completed(surface, surface->numbers[slot]);
			continue;
		}

		/* A device reported lost is lost. */
		if (surface->unwaited && status == VK_ERROR_DEVICE_LOST) {
			(void)vulkan_report("vkGetFenceStatus", status);
			display->lost = 1;
			return;
		}
	}

	/* A submission that never ends. */
	if (surface->unwaited)
		vulkan_overdue(surface);
}

/* Marks the display lost when the oldest pending submission outlasted ZEGL_TIMEOUT since it was made and since the one before it was seen done. */
static void
vulkan_overdue(
	struct zegl_surface *surface)
{
	uint64_t oldest;
	uint64_t since;
	uint64_t now;
	unsigned slot;

	/* The oldest pending submission, and when it was made. */
	oldest = 0U;
	since = 0U;
	for (slot = 0U; slot < ZEGL_SLOTS; slot++) {
		if (!surface->pending[slot])
			continue;
		if (oldest != 0U && surface->numbers[slot] >= oldest)
			continue;
		oldest = surface->numbers[slot];
		since = surface->made[slot];
	}

	/* Nothing pending. */
	if (oldest == 0U)
		return;

	/* The device had no other submission to finish since the later of the two. */
	if (surface->advanced > since)
		since = surface->advanced;
	now = vulkan_now();
	if (now - since <= ZEGL_TIMEOUT)
		return;

	/* It will not end: the device is lost. */
	(void)vulkan_report("submission", VK_TIMEOUT);
	surface->display->lost = 1;
}

/* Records that a surface's submission of a number is done, and every one before it. */
static void
vulkan_completed(
	struct zegl_surface *surface,
	uint64_t number)
{
	/* Only forward. */
	if (number <= surface->completed)
		return;

	/* Seen done now. */
	surface->completed = number;
	surface->advanced = vulkan_now();
}

/* Returns the monotonic clock in nanoseconds. */
static uint64_t
vulkan_now(
	void)
{
	struct timespec time;

	/* The clock no change of the date moves. */
	(void)clock_gettime(CLOCK_MONOTONIC, &time);

	/* Succeeded: nanoseconds. */
	return (uint64_t)time.tv_sec * 1000000000U + (uint64_t)time.tv_nsec;
}

/* Returns the first memory type of a set that has the properties asked for (else the set's first). */
static uint32_t
vulkan_memory_type(
	struct zegl_display *display,
	uint32_t bits,
	VkMemoryPropertyFlags flags)
{
	VkPhysicalDeviceMemoryProperties properties;
	uint32_t first;
	uint32_t index;

	/* The device's memory types. */
	vkGetPhysicalDeviceMemoryProperties(display->physical, &properties);

	/* The first allowed type with the properties, remembering the first allowed one. */
	first = 0U;
	for (index = properties.memoryTypeCount; index > 0U; index--) {
		if ((bits & (1U << (index - 1U))) != 0U)
			first = index - 1U;
	}

	/* Then the first with the properties. */
	for (index = 0U; index < properties.memoryTypeCount; index++) {
		if ((bits & (1U << index)) == 0U)
			continue;
		if ((properties.memoryTypes[index].propertyFlags & flags) == flags)
			return index;
	}

	/* None has them: the first allowed type. */
	return first;
}

/* Makes a pbuffer's colour image, its memory and its view. */
static EGLint
vulkan_pbuffer_image(
	struct zegl_surface *surface)
{
	VkImageCreateInfo image;
	VkMemoryRequirements requirements;
	VkMemoryAllocateInfo allocate;
	VkImageViewCreateInfo view;
	struct zegl_display *display;
	VkResult result;

	/* The image: drawn into and copied from. */
	display = surface->display;
	memset(&image, 0, sizeof(image));
	image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image.imageType = VK_IMAGE_TYPE_2D;
	image.format = surface->format;
	image.extent.width = surface->extent.width;
	image.extent.height = surface->extent.height;
	image.extent.depth = 1U;
	image.mipLevels = 1U;
	image.arrayLayers = 1U;
	image.samples = VK_SAMPLE_COUNT_1_BIT;
	image.tiling = VK_IMAGE_TILING_OPTIMAL;
	image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(display->device, &image, NULL, &surface->pbuffer_image);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Its memory, on the device. */
	vkGetImageMemoryRequirements(display->device, surface->pbuffer_image, &requirements);
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = vulkan_memory_type(display, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
	result = vkAllocateMemory(display->device, &allocate, NULL, &surface->pbuffer_memory);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Bound to the image. */
	result = vkBindImageMemory(display->device, surface->pbuffer_image, surface->pbuffer_memory, 0U);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* The view the framebuffer uses, as image 0. */
	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = surface->pbuffer_image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = surface->format;
	view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view.subresourceRange.levelCount = 1U;
	view.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(display->device, &view, NULL, &surface->views[0]);
	if (result != VK_SUCCESS)
		return EGL_BAD_ALLOC;

	/* Succeeded: the image, as the surface's only one. */
	surface->images[0] = surface->pbuffer_image;
	return EGL_SUCCESS;
}

/*
 * Opens, in a pbuffer's first frame, a pass that clears its new images
 * (the colour to black, the depth to 1 and the stencil to 0) and leaves
 * them in the layouts they rest in, so any later pass can load them.  A
 * pass does it rather than vkCmdClear*Image, which not every executor
 * has (i915's has no depth one).
 */
static void
vulkan_pbuffer_layouts(
	struct zegl_surface *surface)
{
	VkClearValue clear[2];

	/* Once per pbuffer (recorded into the frame). */
	if (surface->pbuffer_ready)
		return;
	surface->pbuffer_ready = 1;

	/* The first pass, which clears; what the frame records next goes on in it. */
	memset(clear, 0, sizeof(clear));
	clear[1].depthStencil.depth = 1.0f;
	zegl_frame_pass(surface, clear);
}

/*
 * Writes a failed Vulkan call's result to stderr, once for each call
 * (what is a string constant).  Returns the result.
 */
static VkResult
vulkan_report(
	const char *what,
	VkResult result)
{
	int first;

	/* Success says nothing. */
	if (result == VK_SUCCESS)
		return result;

	/* Each call once. */
	(void)pthread_mutex_lock(&vulkan_reported_lock);

	first = vulkan_report_first(what);

	(void)pthread_mutex_unlock(&vulkan_reported_lock);

	if (first)
		fprintf(stderr, "EGL: %s failed (%d)\n", what, (int)result);

	/* Succeeded: the call's own result, for the caller to act on. */
	return result;
}

/* Remembers a reported call while there is room, with vulkan_reported_lock held; 0 when it was reported already. */
static int
vulkan_report_first(
	const char *what)
{
	unsigned index;

	/* The call among the reported ones. */
	for (index = 0U; index < sizeof(vulkan_reported) / sizeof(vulkan_reported[0]); index++) {
		if (vulkan_reported[index] == what)
			return 0;
		if (vulkan_reported[index] == NULL)
			break;
	}

	/* Remembered while there is room. */
	if (index < sizeof(vulkan_reported) / sizeof(vulkan_reported[0]))
		vulkan_reported[index] = what;

	/* Succeeded: the first report of it. */
	return 1;
}

/* Tells whether the instance has the extensions through which a device's memory is shared with another one. */
static int
vulkan_instance_external(void)
{
	VkExtensionProperties *extensions;
	uint32_t count;
	VkResult result;
	int properties;
	int capabilities;

	/* How many extensions the instance has. */
	count = 0U;
	result = vkEnumerateInstanceExtensionProperties(NULL, &count, NULL);
	if (result != VK_SUCCESS || count == 0U)
		return 0;

	/* Their names. */
	extensions = calloc(count, sizeof(*extensions));
	if (extensions == NULL)
		return 0;
	result = vkEnumerateInstanceExtensionProperties(NULL, &count, extensions);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
		free(extensions);
		return 0;
	}

	/* The two needed: the queries of a device's properties, and of the memory it can share. */
	properties = vulkan_has_extension(extensions, count, VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME);
	capabilities = vulkan_has_extension(extensions, count, VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME);
	free(extensions);

	/* Succeeded: whether both are there. */
	return properties && capabilities;
}

/* Tells whether a physical device has the extensions that import memory through a file descriptor. */
static int
vulkan_device_external(
	VkPhysicalDevice physical)
{
	VkExtensionProperties *extensions;
	uint32_t count;
	VkResult result;
	int memory;
	int descriptor;

	/* How many extensions the device has. */
	count = 0U;
	result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, NULL);
	if (result != VK_SUCCESS || count == 0U)
		return 0;

	/* Their names. */
	extensions = calloc(count, sizeof(*extensions));
	if (extensions == NULL)
		return 0;
	result = vkEnumerateDeviceExtensionProperties(physical, NULL, &count, extensions);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
		free(extensions);
		return 0;
	}

	/* The two needed: external memory, and its file descriptors. */
	memory = vulkan_has_extension(extensions, count, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
	descriptor = vulkan_has_extension(extensions, count, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
	free(extensions);

	/* Succeeded: whether both are there. */
	return memory && descriptor;
}

/*
 * Tells whether the device imports the images GL_EXT_memory_object draws
 * into (RGBA8 of optimal tiling, drawn, sampled and copied, without a
 * dedicated allocation), and reads the device's and driver's identifiers.
 */
static int
vulkan_external_image(
	struct zegl_display *display)
{
	PFN_vkGetPhysicalDeviceImageFormatProperties2KHR format_properties;
	PFN_vkGetPhysicalDeviceProperties2KHR device_properties;
	PFN_vkVoidFunction entry;
	VkPhysicalDeviceExternalImageFormatInfoKHR external;
	VkPhysicalDeviceImageFormatInfo2KHR info;
	VkExternalImageFormatPropertiesKHR shared;
	VkImageFormatProperties2KHR formats;
	VkPhysicalDeviceIDPropertiesKHR identifiers;
	VkPhysicalDeviceProperties2KHR properties;
	VkExternalMemoryFeatureFlags features;
	VkResult result;

	/* The two queries. */
	entry = vkGetInstanceProcAddr(display->instance, "vkGetPhysicalDeviceImageFormatProperties2KHR");
	format_properties = (PFN_vkGetPhysicalDeviceImageFormatProperties2KHR)entry;
	entry = vkGetInstanceProcAddr(display->instance, "vkGetPhysicalDeviceProperties2KHR");
	device_properties = (PFN_vkGetPhysicalDeviceProperties2KHR)entry;
	if (format_properties == NULL || device_properties == NULL)
		return 0;

	/* The image, imported through a file descriptor. */
	memset(&external, 0, sizeof(external));
	external.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO_KHR;
	external.handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_FD_BIT_KHR;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2_KHR;
	info.pNext = &external;
	info.format = VK_FORMAT_R8G8B8A8_UNORM;
	info.type = VK_IMAGE_TYPE_2D;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT |
		     VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	memset(&shared, 0, sizeof(shared));
	shared.sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES_KHR;
	memset(&formats, 0, sizeof(formats));
	formats.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2_KHR;
	formats.pNext = &shared;
	result = format_properties(display->physical, &info, &formats);
	if (result != VK_SUCCESS)
		return 0;

	/* Imported without an allocation of its own. */
	features = shared.externalMemoryProperties.externalMemoryFeatures;
	if ((features & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT_KHR) == 0U)
		return 0;
	if ((features & VK_EXTERNAL_MEMORY_FEATURE_DEDICATED_ONLY_BIT_KHR) != 0U)
		return 0;

	/* The identifiers the exporter names the device and the driver by. */
	memset(&identifiers, 0, sizeof(identifiers));
	identifiers.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES_KHR;
	memset(&properties, 0, sizeof(properties));
	properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2_KHR;
	properties.pNext = &identifiers;
	device_properties(display->physical, &properties);
	memcpy(display->device_uuid, identifiers.deviceUUID, VK_UUID_SIZE);
	memcpy(display->driver_uuid, identifiers.driverUUID, VK_UUID_SIZE);

	/* Succeeded: the images can be shared. */
	return 1;
}

/* Tells whether a list of extensions holds a name. */
static int
vulkan_has_extension(
	const VkExtensionProperties *extensions,
	uint32_t count,
	const char *name)
{
	uint32_t index;
	int differs;

	/* Each extension. */
	for (index = 0U; index < count; index++) {
		differs = strcmp(extensions[index].extensionName, name);
		if (!differs)
			return 1;
	}

	/* Succeeded: not there. */
	return 0;
}
