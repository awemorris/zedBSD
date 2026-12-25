/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vulkan renderer
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not be
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

/*
 * Only the frame is made so far: an instance, the surface, a device, the
 * swapchain and one frame in flight that clears the surface to black.  The
 * drawing calls draw nothing yet, and no image is uploaded.
 *
 * A lost device is not recovered from: the failure is returned and the
 * caller ends.
 */

#include "vkrender.h"

#include <errno.h>
#include <string.h>
#include <time.h>

/* The images asked of a swapchain, and the most it may have. */
#define VKRENDER_IMAGES		3U
#define VKRENDER_IMAGES_MAX	8U

/* The physical devices and the queue families looked at. */
#define VKRENDER_DEVICES_MAX	8U
#define VKRENDER_FAMILIES_MAX	16U

/* The surface formats looked at. */
#define VKRENDER_FORMATS_MAX	64U

/* How long a frame may take on the GPU, in nanoseconds (15 s). */
#define VKRENDER_FENCE_TIMEOUT		((uint64_t)15000 * (uint64_t)1000000)

/* How long an image of the swapchain is waited for, in nanoseconds (100 ms). */
#define VKRENDER_ACQUIRE_TIMEOUT	((uint64_t)100 * (uint64_t)1000000)

/* One image of the swapchain. */
struct vkrender_target {
	VkImageView view;
	VkFramebuffer framebuffer;

	/* Signalled when the frame drawn into the image is ready to be shown. */
	VkSemaphore rendered;
};

/* The renderer's objects and the sizes the caller gave. */
struct vkrender {
	VkInstance instance;
	VkSurfaceKHR surface;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkSurfaceFormatKHR format;
	VkRenderPass pass;
	VkSwapchainKHR swapchain;
	VkExtent2D extent;
	struct vkrender_target targets[VKRENDER_IMAGES_MAX];
	uint32_t target_count;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkSemaphore acquired;
	VkFence fence;

	/* Set while the fence waits for a submitted frame. */
	int submitted;

	/* The size the program draws at, and the surface's in pixels. */
	int screen_w;
	int screen_h;
	int pixel_w;
	int pixel_h;

	/* The rectangle of the surface the screen is drawn in. */
	int view_x;
	int view_y;
	int view_w;
	int view_h;

	/* Set when the swapchain must be made again before the next frame. */
	int stale;

	/* Set once a suboptimal swapchain has been made again. */
	int suboptimal_done;

	/* What became of the last frame. */
	struct vkrender_frame frame;
};

/* The one renderer of the process. */
static struct vkrender render;

static int create_instance(const struct vkrender_host *host);
static int choose_device(void);
static int create_device(void);
static int choose_format(void);
static int create_pass(void);
static int create_commands(void);
static int create_swapchain(void);
static int create_targets(void);
static void destroy_targets(void);
static int wait_frame(void);
static int record_clear(uint32_t image);
static int submit_frame(uint32_t image);
static int present_frame(uint32_t image);
static uint64_t clock_us(void);

/*
 * Makes the Vulkan objects for the caller's surface.
 */
int
vulkan_init(
	const struct vkrender_host *host,
	int screen_w,
	int screen_h,
	int pixel_w,
	int pixel_h)
{
	int error;

	/* Nothing is owned yet. */
	memset(&render, 0, sizeof(render));

	/* The sizes; the screen fills the surface until the caller says otherwise. */
	render.screen_w = screen_w;
	render.screen_h = screen_h;
	render.pixel_w = pixel_w;
	render.pixel_h = pixel_h;
	render.view_w = pixel_w;
	render.view_h = pixel_h;

	/* Drawing into an off-screen image is not made yet. */
	if (host == NULL || host->create_surface == NULL)
		return ENOTSUP;

	/* The instance with the surface's extensions. */
	error = create_instance(host);
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* The caller's surface. */
	error = host->create_surface(host->context, render.instance, &render.surface);
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* A device with a queue that draws and presents to the surface. */
	error = choose_device();
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	error = create_device();
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* The format the surface is drawn in, and the pass that draws it. */
	error = choose_format();
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	error = create_pass();
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* The command buffer and the frame's synchronization. */
	error = create_commands();
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* The swapchain at the surface's size. */
	error = create_swapchain();
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* Succeeded: frames can be drawn. */
	return 0;
}

/*
 * Releases every Vulkan object, children before their parents.
 */
void
vulkan_cleanup(void)
{
	int error;

	/* The device's objects, once nothing of ours runs on it. */
	if (render.device != VK_NULL_HANDLE) {
		/* A frame that never finishes keeps its objects; the kernel takes them with the process. */
		error = wait_frame();
		if (error != 0)
			return;

		/* This also waits for the presents that still use the images' semaphores. */
		(void)vkDeviceWaitIdle(render.device);
		destroy_targets();
		if (render.swapchain != VK_NULL_HANDLE)
			vkDestroySwapchainKHR(render.device, render.swapchain, NULL);
		if (render.acquired != VK_NULL_HANDLE)
			vkDestroySemaphore(render.device, render.acquired, NULL);
		if (render.fence != VK_NULL_HANDLE)
			vkDestroyFence(render.device, render.fence, NULL);
		if (render.pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(render.device, render.pool, NULL);
		if (render.pass != VK_NULL_HANDLE)
			vkDestroyRenderPass(render.device, render.pass, NULL);
		vkDestroyDevice(render.device, NULL);
	}

	/* The surface and the instance. */
	if (render.surface != VK_NULL_HANDLE)
		vkDestroySurfaceKHR(render.instance, render.surface, NULL);
	if (render.instance != VK_NULL_HANDLE)
		vkDestroyInstance(render.instance, NULL);

	/* Nothing is owned any more. */
	memset(&render, 0, sizeof(render));
}

/*
 * Takes a new size of the surface.
 */
int
vulkan_resize(
	int pixel_w,
	int pixel_h)
{
	/* The next vulkan_begin() makes the swapchain again. */
	render.pixel_w = pixel_w;
	render.pixel_h = pixel_h;
	render.stale = 1;
	render.suboptimal_done = 0;

	/* Succeeded: the size is taken. */
	return 0;
}

/*
 * Names the rectangle of the surface the screen is drawn in.
 */
void
vulkan_set_viewport(
	int x,
	int y,
	int w,
	int h)
{
	render.view_x = x;
	render.view_y = y;
	render.view_w = w;
	render.view_h = h;
}

/*
 * Starts a frame.
 */
int
vulkan_begin(void)
{
	int error;

	/* Nothing is drawn without a device. */
	if (render.device == VK_NULL_HANDLE)
		return EINVAL;

	/* The frame before must be finished before its objects are used again. */
	error = wait_frame();
	if (error != 0)
		return error;

	/* A new swapchain for a new size. */
	if (render.stale != 0) {
		render.stale = 0;
		error = create_swapchain();
		if (error != 0)
			return error;
	}

	/* Succeeded: the frame may be drawn. */
	return 0;
}

/*
 * Draws and shows the frame.
 */
int
vulkan_end(void)
{
	VkResult result;
	uint64_t before;
	uint32_t image;
	int error;

	/* The frame is dropped until it is presented. */
	memset(&render.frame, 0, sizeof(render.frame));
	render.frame.outcome = VKRENDER_DROPPED;

	/* A surface of no size has no swapchain and shows nothing. */
	if (render.swapchain == VK_NULL_HANDLE)
		return 0;

	/* The image to draw into; a frame the compositor has no image for is dropped. */
	before = clock_us();
	result = vkAcquireNextImageKHR(render.device, render.swapchain, VKRENDER_ACQUIRE_TIMEOUT, render.acquired, VK_NULL_HANDLE, &image);
	render.frame.acquire_us = (uint32_t)(clock_us() - before);
	if (result == VK_TIMEOUT || result == VK_NOT_READY) {
		render.frame.timed_out = true;
		return 0;
	}

	/* A swapchain the surface has moved past is made again before the next frame. */
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		render.stale = 1;
		return 0;
	}

	if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR)
		return EIO;

	/* Clears the image. */
	error = record_clear(image);
	if (error != 0)
		return error;

	error = submit_frame(image);
	if (error != 0)
		return error;

	/* Shows it. */
	error = present_frame(image);
	if (error != 0)
		return error;

	/* Succeeded: the frame is on its way to the screen. */
	return 0;
}

/*
 * Tells what became of the frame the last vulkan_end() ended.
 */
void
vulkan_frame_report(
	struct vkrender_frame *report)
{
	*report = render.frame;
}

/*
 * Reads the off-screen image back.
 */
int
vulkan_read_pixels(
	uint32_t *rgba)
{
	UNUSED_PARAMETER(rgba);

	/* No off-screen image is made yet. */
	return ENOTSUP;
}

/*
 * Tells the renderer that an image's pixels changed.
 */
void
vulkan_notify_image_update(
	struct hal_image *img)
{
	/* No texture is made yet, so nothing is to be uploaded again. */
	UNUSED_PARAMETER(img);
}

/*
 * Tells the renderer that an image is going away.
 */
void
vulkan_notify_image_free(
	struct hal_image *img)
{
	/* No texture is made yet, so nothing is to be released. */
	UNUSED_PARAMETER(img);
}

/*
 * Draws an image blended by its alpha (not drawn yet).
 */
void
vulkan_render_image_normal(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(dst_left);
	UNUSED_PARAMETER(dst_top);
	UNUSED_PARAMETER(dst_width);
	UNUSED_PARAMETER(dst_height);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws an image added to the screen (not drawn yet).
 */
void
vulkan_render_image_add(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(dst_left);
	UNUSED_PARAMETER(dst_top);
	UNUSED_PARAMETER(dst_width);
	UNUSED_PARAMETER(dst_height);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws an image subtracted from the screen (not drawn yet).
 */
void
vulkan_render_image_sub(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(dst_left);
	UNUSED_PARAMETER(dst_top);
	UNUSED_PARAMETER(dst_width);
	UNUSED_PARAMETER(dst_height);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws an image dimmed (not drawn yet).
 */
void
vulkan_render_image_dim(
	int dst_left,
	int dst_top,
	int dst_width,
	int dst_height,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(dst_left);
	UNUSED_PARAMETER(dst_top);
	UNUSED_PARAMETER(dst_width);
	UNUSED_PARAMETER(dst_height);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws a rule transition (not drawn yet).
 */
void
vulkan_render_image_rule(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int threshold)
{
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(rule_image);
	UNUSED_PARAMETER(threshold);
}

/*
 * Draws a melting transition (not drawn yet).
 */
void
vulkan_render_image_melt(
	struct hal_image *src_image,
	struct hal_image *rule_image,
	int progress)
{
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(rule_image);
	UNUSED_PARAMETER(progress);
}

/*
 * Draws a cross fade of two images (not drawn yet).
 */
void
vulkan_render_image_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	int src1_left,
	int src1_top,
	int src2_left,
	int src2_top,
	int alpha)
{
	UNUSED_PARAMETER(src1_image);
	UNUSED_PARAMETER(src2_image);
	UNUSED_PARAMETER(src1_left);
	UNUSED_PARAMETER(src1_top);
	UNUSED_PARAMETER(src2_left);
	UNUSED_PARAMETER(src2_top);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws an image blended by its alpha on four corners (not drawn yet).
 */
void
vulkan_render_image_3d_normal(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(x1);
	UNUSED_PARAMETER(y1);
	UNUSED_PARAMETER(x2);
	UNUSED_PARAMETER(y2);
	UNUSED_PARAMETER(x3);
	UNUSED_PARAMETER(y3);
	UNUSED_PARAMETER(x4);
	UNUSED_PARAMETER(y4);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws an image added to the screen on four corners (not drawn yet).
 */
void
vulkan_render_image_3d_add(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(x1);
	UNUSED_PARAMETER(y1);
	UNUSED_PARAMETER(x2);
	UNUSED_PARAMETER(y2);
	UNUSED_PARAMETER(x3);
	UNUSED_PARAMETER(y3);
	UNUSED_PARAMETER(x4);
	UNUSED_PARAMETER(y4);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws an image subtracted from the screen on four corners (not drawn yet).
 */
void
vulkan_render_image_3d_sub(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(x1);
	UNUSED_PARAMETER(y1);
	UNUSED_PARAMETER(x2);
	UNUSED_PARAMETER(y2);
	UNUSED_PARAMETER(x3);
	UNUSED_PARAMETER(y3);
	UNUSED_PARAMETER(x4);
	UNUSED_PARAMETER(y4);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws an image dimmed on four corners (not drawn yet).
 */
void
vulkan_render_image_3d_dim(
	float x1,
	float y1,
	float x2,
	float y2,
	float x3,
	float y3,
	float x4,
	float y4,
	struct hal_image *src_image,
	int src_left,
	int src_top,
	int src_width,
	int src_height,
	int alpha)
{
	UNUSED_PARAMETER(x1);
	UNUSED_PARAMETER(y1);
	UNUSED_PARAMETER(x2);
	UNUSED_PARAMETER(y2);
	UNUSED_PARAMETER(x3);
	UNUSED_PARAMETER(y3);
	UNUSED_PARAMETER(x4);
	UNUSED_PARAMETER(y4);
	UNUSED_PARAMETER(src_image);
	UNUSED_PARAMETER(src_left);
	UNUSED_PARAMETER(src_top);
	UNUSED_PARAMETER(src_width);
	UNUSED_PARAMETER(src_height);
	UNUSED_PARAMETER(alpha);
}

/*
 * Draws a cross fade of two images on four corners (not drawn yet).
 */
void
vulkan_render_image_3d_cross(
	struct hal_image *src1_image,
	struct hal_image *src2_image,
	float src1_x1,
	float src1_y1,
	float src1_x2,
	float src1_y2,
	float src1_x3,
	float src1_y3,
	float src1_x4,
	float src1_y4,
	float src2_x1,
	float src2_y1,
	float src2_x2,
	float src2_y2,
	float src2_x3,
	float src2_y3,
	float src2_x4,
	float src2_y4,
	int alpha)
{
	UNUSED_PARAMETER(src1_image);
	UNUSED_PARAMETER(src2_image);
	UNUSED_PARAMETER(src1_x1);
	UNUSED_PARAMETER(src1_y1);
	UNUSED_PARAMETER(src1_x2);
	UNUSED_PARAMETER(src1_y2);
	UNUSED_PARAMETER(src1_x3);
	UNUSED_PARAMETER(src1_y3);
	UNUSED_PARAMETER(src1_x4);
	UNUSED_PARAMETER(src1_y4);
	UNUSED_PARAMETER(src2_x1);
	UNUSED_PARAMETER(src2_y1);
	UNUSED_PARAMETER(src2_x2);
	UNUSED_PARAMETER(src2_y2);
	UNUSED_PARAMETER(src2_x3);
	UNUSED_PARAMETER(src2_y3);
	UNUSED_PARAMETER(src2_x4);
	UNUSED_PARAMETER(src2_y4);
	UNUSED_PARAMETER(alpha);
}

/* Makes the instance with the surface's extensions. */
static int
create_instance(
	const struct vkrender_host *host)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo info;
	VkResult result;

	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "libstrato";
	application.apiVersion = VK_API_VERSION_1_0;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	info.pApplicationInfo = &application;
	info.enabledExtensionCount = host->extension_count;
	info.ppEnabledExtensionNames = host->extensions;
	result = vkCreateInstance(&info, NULL, &render.instance);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the instance is made. */
	return 0;
}

/* Picks the first device with a queue family that draws and presents to the surface. */
static int
choose_device(void)
{
	VkPhysicalDevice devices[VKRENDER_DEVICES_MAX];
	VkQueueFamilyProperties families[VKRENDER_FAMILIES_MAX];
	uint32_t device_count;
	uint32_t family_count;
	uint32_t i;
	uint32_t family;
	VkBool32 supported;
	VkResult result;

	/* The devices; more than the array holds are not looked at. */
	device_count = VKRENDER_DEVICES_MAX;
	result = vkEnumeratePhysicalDevices(render.instance, &device_count, devices);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EIO;

	/* Looks at each device's queue families in turn. */
	for (i = 0; i < device_count; i++) {
		family_count = VKRENDER_FAMILIES_MAX;
		vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &family_count, families);

		/* Takes the first family that draws and presents. */
		for (family = 0; family < family_count; family++) {
			if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0)
				continue;

			supported = VK_FALSE;
			result = vkGetPhysicalDeviceSurfaceSupportKHR(devices[i], family, render.surface, &supported);
			if (result != VK_SUCCESS || supported == VK_FALSE)
				continue;

			render.physical = devices[i];
			render.family = family;
			return 0;
		}
	}

	/* No device can show the surface. */
	return ENODEV;
}

/* Makes the device with the swapchain extension, and takes its queue. */
static int
create_device(void)
{
	static const char *const extensions[1] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo info;
	float priority;
	VkResult result;

	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = render.family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1U;
	info.pQueueCreateInfos = &queue;
	info.enabledExtensionCount = 1U;
	info.ppEnabledExtensionNames = extensions;
	result = vkCreateDevice(render.physical, &info, NULL, &render.device);
	if (result != VK_SUCCESS)
		return EIO;

	vkGetDeviceQueue(render.device, render.family, 0U, &render.queue);

	/* Succeeded: the device and its queue are ready. */
	return 0;
}

/* Picks an 8-bit UNORM format of the surface. */
static int
choose_format(void)
{
	VkSurfaceFormatKHR formats[VKRENDER_FORMATS_MAX];
	uint32_t count;
	uint32_t i;
	VkResult result;

	count = VKRENDER_FORMATS_MAX;
	result = vkGetPhysicalDeviceSurfaceFormatsKHR(render.physical, render.surface, &count, formats);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EIO;
	if (count == 0U)
		return EIO;

	/* Looks for one of the two byte orders. */
	for (i = 0; i < count; i++) {
		if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM || formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
			render.format = formats[i];
			return 0;
		}
	}

	/* A surface that leaves the format open takes BGRA. */
	render.format = formats[0];
	if (formats[0].format == VK_FORMAT_UNDEFINED)
		render.format.format = VK_FORMAT_B8G8R8A8_UNORM;

	/* Succeeded: the format is chosen. */
	return 0;
}

/* Makes the pass that clears an image and leaves it ready to be shown. */
static int
create_pass(void)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependency;
	VkRenderPassCreateInfo info;
	VkResult result;

	memset(&attachment, 0, sizeof(attachment));
	attachment.format = render.format.format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

	memset(&reference, 0, sizeof(reference));
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;

	/* The pass starts only after the acquire's wait at the color output. */
	memset(&dependency, 0, sizeof(dependency));
	dependency.srcSubpass = VK_SUBPASS_EXTERNAL;
	dependency.dstSubpass = 0U;
	dependency.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependency.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	info.attachmentCount = 1U;
	info.pAttachments = &attachment;
	info.subpassCount = 1U;
	info.pSubpasses = &subpass;
	info.dependencyCount = 1U;
	info.pDependencies = &dependency;
	result = vkCreateRenderPass(render.device, &info, NULL, &render.pass);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the pass is made. */
	return 0;
}

/* Makes the command buffer, the acquire semaphore and the frame's fence. */
static int
create_commands(void)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkSemaphoreCreateInfo semaphore;
	VkFenceCreateInfo fence;
	VkResult result;

	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = render.family;
	result = vkCreateCommandPool(render.device, &pool, NULL, &render.pool);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = render.pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	result = vkAllocateCommandBuffers(render.device, &allocate, &render.command);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	result = vkCreateSemaphore(render.device, &semaphore, NULL, &render.acquired);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	result = vkCreateFence(render.device, &fence, NULL, &render.fence);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: a frame can be recorded. */
	return 0;
}

/* Makes a swapchain at the surface's size, replacing the one before. */
static int
create_swapchain(void)
{
	VkSurfaceCapabilitiesKHR capabilities;
	VkSwapchainCreateInfoKHR info;
	VkSwapchainKHR old;
	VkExtent2D extent;
	uint32_t count;
	VkResult result;
	int error;

	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(render.physical, render.surface, &capabilities);
	if (result != VK_SUCCESS)
		return EIO;

	/* A surface that leaves its size open (Wayland) takes the caller's, within its limits. */
	extent = capabilities.currentExtent;
	if (extent.width == 0xffffffffU) {
		extent.width = render.pixel_w > 0 ? (uint32_t)render.pixel_w : 0U;
		extent.height = render.pixel_h > 0 ? (uint32_t)render.pixel_h : 0U;
		if (extent.width > capabilities.maxImageExtent.width)
			extent.width = capabilities.maxImageExtent.width;
		if (extent.height > capabilities.maxImageExtent.height)
			extent.height = capabilities.maxImageExtent.height;
	}

	/*
	 * The frame's fence tells only that the drawing is done: a present may
	 * still wait on an image's semaphore.  The queue is idle before the
	 * semaphores go.  The drawing has finished already, so this does not
	 * wait on a frame that may never end.
	 */
	if (render.target_count != 0U) {
		result = vkQueueWaitIdle(render.queue);
		if (result != VK_SUCCESS)
			return EIO;
	}

	/* The old targets go; the old chain is handed to the new one. */
	destroy_targets();
	old = render.swapchain;
	render.swapchain = VK_NULL_HANDLE;

	/* A surface of no size has no chain until its size changes. */
	if (extent.width == 0U || extent.height == 0U) {
		if (old != VK_NULL_HANDLE)
			vkDestroySwapchainKHR(render.device, old, NULL);
		return 0;
	}

	/* Three images, within what the surface allows. */
	count = VKRENDER_IMAGES;
	if (count < capabilities.minImageCount)
		count = capabilities.minImageCount;
	if (capabilities.maxImageCount != 0U && count > capabilities.maxImageCount)
		count = capabilities.maxImageCount;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	info.surface = render.surface;
	info.minImageCount = count;
	info.imageFormat = render.format.format;
	info.imageColorSpace = render.format.colorSpace;
	info.imageExtent = extent;
	info.imageArrayLayers = 1U;
	info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.preTransform = capabilities.currentTransform;
	info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	if ((capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0)
		info.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
	info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
	info.clipped = VK_TRUE;
	info.oldSwapchain = old;
	result = vkCreateSwapchainKHR(render.device, &info, NULL, &render.swapchain);

	/* The old chain goes whether or not the new one was made. */
	if (old != VK_NULL_HANDLE)
		vkDestroySwapchainKHR(render.device, old, NULL);
	if (result != VK_SUCCESS) {
		render.swapchain = VK_NULL_HANDLE;
		return EIO;
	}

	render.extent = extent;
	error = create_targets();
	if (error != 0)
		return error;

	/* Succeeded: frames go to the new chain. */
	return 0;
}

/* Makes a view, a framebuffer and a semaphore for each image of the swapchain. */
static int
create_targets(void)
{
	VkImage images[VKRENDER_IMAGES_MAX];
	VkImageViewCreateInfo view;
	VkFramebufferCreateInfo framebuffer;
	VkSemaphoreCreateInfo semaphore;
	uint32_t count;
	uint32_t i;
	VkResult result;

	count = VKRENDER_IMAGES_MAX;
	result = vkGetSwapchainImagesKHR(render.device, render.swapchain, &count, images);
	if (result != VK_SUCCESS)
		return EIO;

	/* Each image's objects; the count grows as they are made, so that a failure releases them. */
	for (i = 0; i < count; i++) {
		render.target_count = i + 1U;

		memset(&view, 0, sizeof(view));
		view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view.image = images[i];
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = render.format.format;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view.subresourceRange.levelCount = 1U;
		view.subresourceRange.layerCount = 1U;
		result = vkCreateImageView(render.device, &view, NULL, &render.targets[i].view);
		if (result != VK_SUCCESS)
			return EIO;

		memset(&framebuffer, 0, sizeof(framebuffer));
		framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		framebuffer.renderPass = render.pass;
		framebuffer.attachmentCount = 1U;
		framebuffer.pAttachments = &render.targets[i].view;
		framebuffer.width = render.extent.width;
		framebuffer.height = render.extent.height;
		framebuffer.layers = 1U;
		result = vkCreateFramebuffer(render.device, &framebuffer, NULL, &render.targets[i].framebuffer);
		if (result != VK_SUCCESS)
			return EIO;

		memset(&semaphore, 0, sizeof(semaphore));
		semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		result = vkCreateSemaphore(render.device, &semaphore, NULL, &render.targets[i].rendered);
		if (result != VK_SUCCESS)
			return EIO;
	}

	/* Succeeded: every image can be drawn into. */
	return 0;
}

/* Releases the objects of the swapchain's images. */
static void
destroy_targets(void)
{
	uint32_t i;

	/* Releases each image's objects. */
	for (i = 0; i < render.target_count; i++) {
		if (render.targets[i].rendered != VK_NULL_HANDLE)
			vkDestroySemaphore(render.device, render.targets[i].rendered, NULL);
		if (render.targets[i].framebuffer != VK_NULL_HANDLE)
			vkDestroyFramebuffer(render.device, render.targets[i].framebuffer, NULL);
		if (render.targets[i].view != VK_NULL_HANDLE)
			vkDestroyImageView(render.device, render.targets[i].view, NULL);
		memset(&render.targets[i], 0, sizeof(render.targets[i]));
	}

	render.target_count = 0U;
}

/* Waits, for at most the timeout, until the submitted frame is finished. */
static int
wait_frame(void)
{
	VkResult result;

	/* Nothing was submitted since the last wait. */
	if (render.submitted == 0)
		return 0;

	result = vkWaitForFences(render.device, 1U, &render.fence, VK_TRUE, VKRENDER_FENCE_TIMEOUT);
	if (result != VK_SUCCESS)
		return EIO;

	render.submitted = 0;

	/* Succeeded: the frame's objects are free. */
	return 0;
}

/* Records a pass that clears the image to opaque black. */
static int
record_clear(
	uint32_t image)
{
	VkCommandBufferBeginInfo begin;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkResult result;

	result = vkResetCommandBuffer(render.command, 0U);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(render.command, &begin);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&clear, 0, sizeof(clear));
	clear.color.float32[3] = 1.0f;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = render.pass;
	pass.framebuffer = render.targets[image].framebuffer;
	pass.renderArea.extent = render.extent;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	vkCmdBeginRenderPass(render.command, &pass, VK_SUBPASS_CONTENTS_INLINE);
	vkCmdEndRenderPass(render.command);

	result = vkEndCommandBuffer(render.command);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the frame's commands are recorded. */
	return 0;
}

/* Submits the frame after the acquire. */
static int
submit_frame(
	uint32_t image)
{
	VkSubmitInfo submit;
	VkPipelineStageFlags stage;
	VkResult result;

	result = vkResetFences(render.device, 1U, &render.fence);
	if (result != VK_SUCCESS)
		return EIO;

	stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1U;
	submit.pWaitSemaphores = &render.acquired;
	submit.pWaitDstStageMask = &stage;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &render.command;
	submit.signalSemaphoreCount = 1U;
	submit.pSignalSemaphores = &render.targets[image].rendered;
	result = vkQueueSubmit(render.queue, 1U, &submit, render.fence);
	if (result != VK_SUCCESS)
		return EIO;

	render.submitted = 1;

	/* Succeeded: the GPU has the frame. */
	return 0;
}

/* Presents the image once it is drawn. */
static int
present_frame(
	uint32_t image)
{
	VkPresentInfoKHR info;
	VkResult result;
	uint64_t before;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	info.waitSemaphoreCount = 1U;
	info.pWaitSemaphores = &render.targets[image].rendered;
	info.swapchainCount = 1U;
	info.pSwapchains = &render.swapchain;
	info.pImageIndices = &image;
	before = clock_us();
	result = vkQueuePresentKHR(render.queue, &info);
	render.frame.present_us = (uint32_t)(clock_us() - before);

	/* A chain the surface has moved past is made again before the next frame. */
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		render.stale = 1;
		return 0;
	}

	/* A suboptimal chain is made again once; the image was shown. */
	if (result == VK_SUBOPTIMAL_KHR) {
		render.frame.outcome = VKRENDER_SHOWN;
		if (render.suboptimal_done == 0) {
			render.suboptimal_done = 1;
			render.stale = 1;
		}
		return 0;
	}

	if (result != VK_SUCCESS)
		return EIO;

	render.frame.outcome = VKRENDER_SHOWN;

	/* Succeeded: the image is on its way to the screen. */
	return 0;
}

/* Returns the monotonic clock in microseconds. */
static uint64_t
clock_us(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);

	/* The time in microseconds. */
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)(now.tv_nsec / 1000);
}
