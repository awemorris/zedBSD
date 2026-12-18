/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The bridge between the GPU the compositor draws on and the GPU whose
 * display shows the picture (see bridge.h).
 */

#include "bridge.h"
#include "compose.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vulkan/vulkan.h>

/* Marks an argument a stub does not use yet. */
#define UNUSED_PARAMETER(name)	((void)(name))

/* The longest display name the log keeps (with its end). */
#define BRIDGE_DISPLAY_NAME	64U

/*
 * The state of an open bridge.
 *
 * The compositor's main thread makes it in kwl_bridge_open and frees it in
 * kwl_bridge_close; compose->bridge points to it in between.
 */
struct kwl_bridge {
	/* The scanout device, its graphics queue family, and the one queue the bridge uses. */
	VkPhysicalDevice physical;
	uint32_t family;
	VkDevice device;
	VkQueue queue;
	/* The display that shows the picture, its name for the log, and its native size. */
	VkDisplayKHR display;
	char display_name[BRIDGE_DISPLAY_NAME];
	uint32_t native_width;
	uint32_t native_height;
	/* The display's modes, as the rules pick among them. */
	struct kwl_bridge_mode *modes;
	unsigned mode_count;
	/* The mode the picture is shown in, how the picture reaches it, and where it sits there. */
	unsigned mode_index;
	unsigned path;
	struct kwl_bridge_rect rect;
	uint32_t scale;
	/* The picture's size (the compositor's output size). */
	uint32_t width;
	uint32_t height;
	/* Whether the device blits the swapchain's formats, which decides the scaled path. */
	int can_blit;
	/* The arrow laid over the picture (0xAARRGGBB) and its size. */
	uint32_t *arrow;
	uint32_t arrow_width;
	uint32_t arrow_height;
};

static int bridge_device_create(struct kwl_bridge *bridge);
static int bridge_display_choose(struct kwl_bridge *bridge);
static int bridge_modes_read(struct kwl_bridge *bridge);
static int bridge_blit_check(VkPhysicalDevice physical);
static const char *bridge_path_name(unsigned path);
static void bridge_destroy(struct kwl_bridge *bridge);

/*
 * Makes what the bridge needs on the scanout device.
 */
int
kwl_bridge_open(
	struct kwl_server *server)
{
	struct kwl_compose *compose;
	struct kwl_bridge *bridge;
	uint32_t want_width;
	uint32_t want_height;
	int error;

	/* The compositor must have chosen the scanout device. */
	compose = server->compose;
	if (compose == NULL || compose->scanout_physical == VK_NULL_HANDLE)
		return ENODEV;

	/* The state lives until the bridge is closed. */
	bridge = calloc(1U, sizeof(*bridge));
	if (bridge == NULL)
		return ENOMEM;
	bridge->physical = compose->scanout_physical;
	bridge->family = compose->scanout_family;
	bridge->width = compose->output.width;
	bridge->height = compose->output.height;
	want_width = bridge->width;
	want_height = bridge->height;

	/* The scanout device's own VkDevice, with a queue for the bridge's thread. */
	error = bridge_device_create(bridge);
	if (error != 0) {
		printf("KWL BRIDGE failed site=device errno=%d\n", error);
		bridge_destroy(bridge);
		return error;
	}

	/* The display that shows the picture, and its modes. */
	error = bridge_display_choose(bridge);
	if (error != 0) {
		printf("KWL BRIDGE failed site=display errno=%d\n", error);
		bridge_destroy(bridge);
		return error;
	}
	error = bridge_modes_read(bridge);
	if (error != 0) {
		printf("KWL BRIDGE failed site=modes errno=%d\n", error);
		bridge_destroy(bridge);
		return error;
	}

	/* Whether the device can enlarge the picture by a blit. */
	bridge->can_blit = bridge_blit_check(bridge->physical);

	/* The mode the picture is shown in. */
	error = kwl_bridge_mode_pick(bridge->modes, bridge->mode_count, want_width, want_height, bridge->native_width, bridge->native_height,
	    server->scanout_exact != 0U, bridge->can_blit, &bridge->mode_index, &bridge->path);
	if (error != 0) {
		printf("KWL BRIDGE failed site=mode errno=%d\n", error);
		bridge_destroy(bridge);
		return error;
	}

	/* Where the picture sits in that mode: exactly filling it, in whole-number steps, or unscaled in the middle. */
	bridge->rect.x = 0;
	bridge->rect.y = 0;
	bridge->rect.width = want_width;
	bridge->rect.height = want_height;
	bridge->scale = 1U;
	if (bridge->path != KWL_BRIDGE_PATH_EXACT) {
		error = kwl_bridge_fit(want_width, want_height, bridge->modes[bridge->mode_index].width, bridge->modes[bridge->mode_index].height,
		    bridge->path == KWL_BRIDGE_PATH_SCALED, &bridge->rect, &bridge->scale);
		if (error != 0) {
			printf("KWL BRIDGE failed site=fit errno=%d\n", error);
			bridge_destroy(bridge);
			return error;
		}
	}

	/* The arrow the bridge lays over the picture, at the cursor's scale. */
	bridge->arrow = malloc((size_t)KWL_BRIDGE_CURSOR_MAX * (size_t)KWL_BRIDGE_CURSOR_MAX * sizeof(*bridge->arrow));
	if (bridge->arrow == NULL) {
		bridge_destroy(bridge);
		return ENOMEM;
	}
	error = kwl_arrow_pixels(server->cursor_scale120, bridge->arrow, KWL_BRIDGE_CURSOR_MAX * KWL_BRIDGE_CURSOR_MAX, &bridge->arrow_width,
	    &bridge->arrow_height);
	if (error != 0) {
		printf("KWL BRIDGE failed site=arrow errno=%d\n", error);
		bridge_destroy(bridge);
		return ENOTSUP;
	}
	if (bridge->arrow_width > KWL_BRIDGE_CURSOR_MAX || bridge->arrow_height > KWL_BRIDGE_CURSOR_MAX) {
		printf("KWL BRIDGE failed site=arrow errno=%d\n", ENOTSUP);
		bridge_destroy(bridge);
		return ENOTSUP;
	}

	/* The choice, for the log (the swapchain's format and image count are not known until it is made). */
	printf("KWL BRIDGE mode display=\"%s\" native=%ux%u want=%ux%u chosen=%ux%u@%u path=%s scale=%u rect=%d,%d,%u,%u format=none images=0\n",
	    bridge->display_name, (unsigned)bridge->native_width, (unsigned)bridge->native_height, (unsigned)want_width, (unsigned)want_height,
	    (unsigned)bridge->modes[bridge->mode_index].width, (unsigned)bridge->modes[bridge->mode_index].height,
	    (unsigned)bridge->modes[bridge->mode_index].refresh_mhz, bridge_path_name(bridge->path), (unsigned)bridge->scale, (int)bridge->rect.x,
	    (int)bridge->rect.y, (unsigned)bridge->rect.width, (unsigned)bridge->rect.height);

	/* Succeeded: the compositor owns the bridge until kwl_bridge_close. */
	compose->bridge = bridge;
	return 0;
}

/*
 * Starts the bridge's thread (not made yet: nothing to start).
 */
int
kwl_bridge_start(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* There is no thread yet. */
	return 0;
}

/*
 * Receives a drawn picture (nothing shows it yet).
 */
void
kwl_bridge_frame(
	struct kwl_bridge *bridge,
	const void *pixels,
	uint32_t width,
	uint32_t height)
{
	UNUSED_PARAMETER(bridge);
	UNUSED_PARAMETER(pixels);
	UNUSED_PARAMETER(width);
	UNUSED_PARAMETER(height);
}

/*
 * The event loop's turn (nothing to pass on yet).
 */
void
kwl_bridge_tick(
	struct kwl_server *server)
{
	UNUSED_PARAMETER(server);
}

/*
 * Tells whether the bridge lays the cursor itself (not yet: 0).
 */
int
kwl_bridge_cursor_takes(
	const struct kwl_server *server)
{
	UNUSED_PARAMETER(server);

	/* The compositor keeps drawing the cursor. */
	return 0;
}

/*
 * Releases everything the bridge made.
 */
void
kwl_bridge_close(
	struct kwl_server *server)
{
	struct kwl_compose *compose;
	struct kwl_bridge *bridge;

	/* Nothing was opened, or it is closed already. */
	compose = server->compose;
	if (compose == NULL)
		return;
	bridge = compose->bridge;
	if (bridge == NULL)
		return;

	/* The record goes first so that a second call finds nothing. */
	compose->bridge = NULL;
	bridge_destroy(bridge);
}

/*
 * Tells that no picture was shown yet (nothing shows one).
 */
int
kwl_bridge_snapshot(
	struct kwl_server *server,
	void *pixels,
	size_t size,
	struct kwl_bridge_shot *info)
{
	UNUSED_PARAMETER(server);
	UNUSED_PARAMETER(pixels);
	UNUSED_PARAMETER(size);
	UNUSED_PARAMETER(info);

	/* Nothing was shown. */
	return ENOENT;
}

/*
 * Creates the scanout device's VkDevice with one queue of the graphics
 * family and VK_KHR_swapchain.
 */
static int
bridge_device_create(
	struct kwl_bridge *bridge)
{
	static const char *const extensions[1] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
	VkExtensionProperties available[256];
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo device;
	float priority;
	uint32_t found;
	uint32_t index;
	int has_swapchain;
	int match;
	VkResult result;

	/* The device must offer the swapchain, which the picture is presented through. */
	found = 256U;
	result = vkEnumerateDeviceExtensionProperties(bridge->physical, NULL, &found, available);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EIO;
	has_swapchain = 0;
	for (index = 0U;
	     index < found;
	     index++) {
		match = strcmp(available[index].extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME);
		if (match == 0)
			has_swapchain = 1;
	}
	if (!has_swapchain)
		return ENOTSUP;

	/* One queue of the graphics family. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = bridge->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;

	/* The device with the swapchain extension. */
	memset(&device, 0, sizeof(device));
	device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device.queueCreateInfoCount = 1U;
	device.pQueueCreateInfos = &queue;
	device.enabledExtensionCount = 1U;
	device.ppEnabledExtensionNames = extensions;
	result = vkCreateDevice(bridge->physical, &device, NULL, &bridge->device);
	if (result != VK_SUCCESS)
		return EIO;

	/* The queue. */
	vkGetDeviceQueue(bridge->device, bridge->family, 0U, &bridge->queue);
	return 0;
}

/*
 * Picks the first display of the scanout device that shows an image
 * unrotated, as the compositor's own window mode does, with its name and
 * native size.
 */
static int
bridge_display_choose(
	struct kwl_bridge *bridge)
{
	VkDisplayPropertiesKHR *properties;
	uint32_t count;
	uint32_t index;
	VkResult result;

	/* How many displays there are. */
	count = 0U;
	result = vkGetPhysicalDeviceDisplayPropertiesKHR(bridge->physical, &count, NULL);
	if (result != VK_SUCCESS)
		return EIO;
	if (count == 0U)
		return ENODEV;

	/* Their properties. */
	properties = calloc(count, sizeof(*properties));
	if (properties == NULL)
		return ENOMEM;
	result = vkGetPhysicalDeviceDisplayPropertiesKHR(bridge->physical, &count, properties);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
		free(properties);
		return EIO;
	}

	/* The first display that takes an unrotated image. */
	bridge->display = VK_NULL_HANDLE;
	for (index = 0U;
	     index < count;
	     index++) {
		if ((properties[index].supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) == 0U)
			continue;
		bridge->display = properties[index].display;
		bridge->native_width = properties[index].physicalResolution.width;
		bridge->native_height = properties[index].physicalResolution.height;
		bridge->display_name[0] = '\0';
		if (properties[index].displayName != NULL)
			(void)snprintf(bridge->display_name, sizeof(bridge->display_name), "%s", properties[index].displayName);
		break;
	}
	free(properties);

	/* No display shows an unrotated image. */
	if (bridge->display == VK_NULL_HANDLE)
		return ENODEV;
	return 0;
}

/* Reads the display's list of modes into the form the rules pick among. */
static int
bridge_modes_read(
	struct kwl_bridge *bridge)
{
	VkDisplayModePropertiesKHR *properties;
	uint32_t count;
	uint32_t index;
	VkResult result;

	/* How many modes there are. */
	count = 0U;
	result = vkGetDisplayModePropertiesKHR(bridge->physical, bridge->display, &count, NULL);
	if (result != VK_SUCCESS)
		return EIO;
	if (count == 0U)
		return ENODEV;

	/* Their parameters. */
	properties = calloc(count, sizeof(*properties));
	if (properties == NULL)
		return ENOMEM;
	result = vkGetDisplayModePropertiesKHR(bridge->physical, bridge->display, &count, properties);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE) {
		free(properties);
		return EIO;
	}

	/* The list the rules take: size and refresh (millihertz, as Vulkan gives it). */
	bridge->modes = calloc(count, sizeof(*bridge->modes));
	if (bridge->modes == NULL) {
		free(properties);
		return ENOMEM;
	}
	for (index = 0U;
	     index < count;
	     index++) {
		bridge->modes[index].width = properties[index].parameters.visibleRegion.width;
		bridge->modes[index].height = properties[index].parameters.visibleRegion.height;
		bridge->modes[index].refresh_mhz = properties[index].parameters.refreshRate;
	}
	bridge->mode_count = count;
	free(properties);
	return 0;
}

/*
 * Tells whether the device blits the formats a display's swapchain takes:
 * every one of R8G8B8A8_UNORM and B8G8R8A8_UNORM that it draws must also be
 * a blit's source and destination, and at least one must be drawn.
 */
static int
bridge_blit_check(
	VkPhysicalDevice physical)
{
	static const VkFormat candidates[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM };
	static const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
	VkFormatProperties properties;
	unsigned index;
	int drawn;

	/* Looks at each candidate format the device draws. */
	drawn = 0;
	for (index = 0U;
	     index < 2U;
	     index++) {
		vkGetPhysicalDeviceFormatProperties(physical, candidates[index], &properties);
		if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) == 0U)
			continue;
		drawn = 1;
		if ((properties.optimalTilingFeatures & blit) != blit)
			return 0;
	}

	/* A device that draws neither cannot show the picture at all. */
	return drawn;
}

/* Returns the name of a path for the log. */
static const char *
bridge_path_name(
	unsigned path)
{
	if (path == KWL_BRIDGE_PATH_EXACT)
		return "exact";
	if (path == KWL_BRIDGE_PATH_SCALED)
		return "scaled";
	return "center";
}

/* Destroys what a bridge holds, whatever part of it was made, and frees it. */
static void
bridge_destroy(
	struct kwl_bridge *bridge)
{
	/* The device goes after its work is done. */
	if (bridge->device != VK_NULL_HANDLE) {
		(void)vkDeviceWaitIdle(bridge->device);
		vkDestroyDevice(bridge->device, NULL);
		bridge->device = VK_NULL_HANDLE;
	}
	free(bridge->modes);
	free(bridge->arrow);
	free(bridge);
}
