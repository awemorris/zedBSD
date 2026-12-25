/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Standard Vulkan display discovery and instance-owned surface descriptions.
 */

#include "wsi-internal.h"

#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/*
 * Published display identities belonging to all live Vulkan instances.
 * The WSI mutex protects linkage and mutable output snapshots. Instance
 * teardown removes its identities before their physical devices disappear.
 */
static struct vulkan_display *wsi_displays;

/*
 * Published surfaces retained independently of logical devices.
 * Swapchain references prevent surface retirement while images still use it.
 */
static struct vulkan_surface *wsi_surfaces;

/*
 * Serializes WSI identities and reference counts without holding a wire lock.
 * Allocator callbacks and native queries run outside this mutex.
 */
static pthread_mutex_t wsi_mutex = PTHREAD_MUTEX_INITIALIZER;

static VkResult wsi_discovery_error(VkResult error);
static VkResult wsi_display_get(struct VkPhysicalDevice_T *physical, const struct vulkan_wsi_output *output, struct vulkan_display **result);
static VkResult wsi_mode_get(struct vulkan_display *display, uint64_t generation, const VkDisplayModeParametersKHR *parameters, const VkAllocationCallbacks *allocator, struct vulkan_display_mode **result);
static VkResult wsi_plane_count(struct VkPhysicalDevice_T *physical, uint32_t *count);
static bool wsi_cursor_plane(const struct vulkan_wsi_output *output, uint32_t local_plane);
static bool wsi_overlay_plane(const struct vulkan_wsi_output *output, uint32_t local_plane);
static void wsi_overlay_capabilities(const struct gpu_display_overlay_info *info, const VkDisplayModeParametersKHR *mode, VkDisplayPlaneCapabilitiesKHR *capabilities);
static VkResult wsi_plane_lookup(struct VkPhysicalDevice_T *physical, uint32_t plane, struct vulkan_display **display, uint32_t *local_plane);
static VkBool32 wsi_mode_equal(const VkDisplayModeParametersKHR *first, const VkDisplayModeParametersKHR *second);
static void wsi_surface_unlink(struct vulkan_surface *surface);
static void wsi_surface_free(struct vulkan_surface *surface);
static void wsi_display_free(struct vulkan_display *display);
static VkResult wsi_display_chain(VkPhysicalDevice physical_handle, VkDisplayKHR display_handle, void *chain);

/*
 * Enumerates connected display identities and their current capabilities.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayPropertiesKHR(
	VkPhysicalDevice physical_handle,
	uint32_t *count,
	VkDisplayPropertiesKHR *properties)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_wsi_output output;
	struct vulkan_display *display;
	VkDisplayPropertiesKHR *property;
	VkResult error;
	uint32_t native_count;
	uint32_t observed_count;
	uint32_t capacity;
	uint32_t written;
	uint32_t available;
	uint32_t index;

	/* Resolves the physical device whose native outputs are being enumerated. */
	physical = vulkan_physical_device(physical_handle);
	if (physical == NULL || count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Captures caller capacity without treating count-only input as initialized. */
	capacity = 0U;
	if (properties != NULL)
		capacity = *count;

	/* Gets one bounded native output snapshot before walking its entries. */
	error = vulkan_wsi_display_query(physical, UINT32_MAX, &native_count, NULL);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Publishes only connected outputs, preserving stable handles across queries. */
	written = 0U;
	available = 0U;
	for (index = 0U; index < native_count; index++) {
		/* Rejects topology changes instead of mixing two enumeration snapshots. */
		error = vulkan_wsi_display_query(physical, index, &observed_count, &output);
		if (error != VK_SUCCESS) {
			error = wsi_discovery_error(error);
			return error;
		}

		/* A changed ordinal space must be queried again by the caller. */
		if (observed_count != native_count)
			return VK_ERROR_UNKNOWN;

		/* Disconnected native outputs contribute no available VkDisplayKHR. */
		if ((output.flags & VULKAN_WSI_OUTPUT_CONNECTED) == 0U)
			continue;

		/* Counts displays even after the caller's output array becomes full. */
		available++;
		if (written >= capacity)
			continue;

		/* Reuses the instance-lifetime identity associated with this native output. */
		error = wsi_display_get(physical, &output, &display);
		if (error != VK_SUCCESS) {
			error = wsi_discovery_error(error);
			return error;
		}

		/* Describes only behavior supported by the direct-display adapter. */
		property = &properties[written];
		memset(property, 0, sizeof(*property));
		property->display = (VkDisplayKHR)vulkan_nondispatchable_handle(&display->object);
		property->physicalDimensions = output.physical_dimensions;
		property->physicalResolution = output.preferred_extent;
		property->supportedTransforms = VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR;
		property->planeReorderPossible = VK_FALSE;
		property->persistentContent = VK_FALSE;

		/* An absent native name is represented by the standard NULL value. */
		if (display->name[0] != '\0')
			property->displayName = display->name;

		/* The next slot belongs to the next connected output. */
		written++;
	}

	/* Count-only queries report every available display without writing handles. */
	if (properties == NULL) {
		*count = available;
		return VK_SUCCESS;
	}

	/* A short array reports exactly the number of initialized records. */
	*count = written;
	if (written < available)
		return VK_INCOMPLETE;

	/* Succeeded: every available display has a complete output record. */
	return VK_SUCCESS;
}

/*
 * Enumerates display planes without assuming a fixed number of outputs.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayPlanePropertiesKHR(
	VkPhysicalDevice physical_handle,
	uint32_t *count,
	VkDisplayPlanePropertiesKHR *properties)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_display *display;
	struct vulkan_wsi_output output;
	uint32_t available;
	uint32_t written;
	uint32_t local_plane;
	uint32_t index;
	VkResult error;

	/* Resolves the device before querying its independently counted planes. */
	physical = vulkan_physical_device(physical_handle);
	if (physical == NULL || count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Counts every native plane before observing caller capacity. */
	error = wsi_plane_count(physical, &available);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Count-only queries do not consume the incoming count value. */
	if (properties == NULL) {
		*count = available;
		return VK_SUCCESS;
	}

	/* Limits initialization to the caller's actual array capacity. */
	written = *count;
	if (written > available)
		written = available;

	/* Resolves global plane ordinals to their native display and local plane. */
	for (index = 0U; index < written; index++) {
		error = wsi_plane_lookup(physical, index, &display, &local_plane);
		if (error != VK_SUCCESS) {
			error = wsi_discovery_error(error);
			return error;
		}

		/* Reads a coherent output snapshot without borrowing mutable cache fields. */
		error = vulkan_wsi_display_snapshot(display, &output);
		if (error != VK_SUCCESS) {
			error = wsi_discovery_error(error);
			return error;
		}

		/* Unbound planes are valid planes with no current display association. */
		properties[index].currentDisplay = VK_NULL_HANDLE;
		properties[index].currentStackIndex = local_plane;
		if ((output.flags & VULKAN_WSI_OUTPUT_ACTIVE) != 0U) {
			properties[index].currentDisplay =
			    (VkDisplayKHR)vulkan_nondispatchable_handle(&display->object);
		}
	}

	/* Reports the count of fully initialized plane records. */
	*count = written;
	if (written < available)
		return VK_INCOMPLETE;

	/* Succeeded: every native plane has been described. */
	return VK_SUCCESS;
}

/*
 * Enumerates displays reachable through one physical device's plane.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayPlaneSupportedDisplaysKHR(
	VkPhysicalDevice physical_handle,
	uint32_t plane_index,
	uint32_t *count,
	VkDisplayKHR *displays)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_display *display;
	struct vulkan_wsi_output output;
	uint32_t local_plane;
	uint32_t available;
	VkResult error;

	/* Resolves the selected global plane before examining array capacity. */
	physical = vulkan_physical_device(physical_handle);
	if (physical == NULL || count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Each direct adapter plane belongs to one independently identified output. */
	error = wsi_plane_lookup(physical, plane_index, &display, &local_plane);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Reads connection state without claiming the plane for presentation. */
	error = vulkan_wsi_display_snapshot(display, &output);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* A disconnected output remains a plane but currently supports no display. */
	available = 0U;
	if ((output.flags & VULKAN_WSI_OUTPUT_CONNECTED) != 0U)
		available = 1U;

	/* A count-only query reports the actual number of reachable displays. */
	if (displays == NULL) {
		*count = available;
		return VK_SUCCESS;
	}

	/* Empty output sets need no caller storage. */
	if (available == 0U) {
		*count = 0U;
		return VK_SUCCESS;
	}

	/* A zero-capacity array cannot receive the reachable display handle. */
	if (*count == 0U)
		return VK_INCOMPLETE;

	/* Publishes the stable display identity for this plane. */
	displays[0] = (VkDisplayKHR)vulkan_nondispatchable_handle(&display->object);
	*count = 1U;

	/* Succeeded: the plane's sole supported native output is identified. */
	return VK_SUCCESS;
}

/*
 * Enumerates validated modes while retaining their handles for the instance.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayModePropertiesKHR(
	VkPhysicalDevice physical_handle,
	VkDisplayKHR display_handle,
	uint32_t *count,
	VkDisplayModePropertiesKHR *properties)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_display *display;
	struct vulkan_display_mode *mode;
	struct vulkan_wsi_output output;
	VkDisplayModeParametersKHR parameters;
	uint32_t available;
	uint32_t observed_count;
	uint32_t written;
	uint32_t index;
	VkResult error;
	const VkAllocationCallbacks *allocator;

	/* Refuses a valid display handle belonging to another physical device. */
	physical = vulkan_physical_device(physical_handle);
	display = vulkan_wsi_display(display_handle);
	if (physical == NULL ||
	    display == NULL ||
	    count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Display mode handles cannot cross physical-device ownership boundaries. */
	if (display->physical != physical)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Refreshes connection and generation before native mode enumeration. */
	error = vulkan_wsi_display_refresh(display);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Copies the generation which every native mode query must preserve. */
	error = vulkan_wsi_display_snapshot(display, &output);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Retrieves the native mode count without dereferencing caller storage. */
	error = vulkan_wsi_display_mode_query(physical, &output, UINT32_MAX, &available, NULL);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Count-only mode queries leave every mode object lazily unallocated. */
	if (properties == NULL) {
		*count = available;
		return VK_SUCCESS;
	}

	/* Initializes no more than the capacity supplied by the caller. */
	written = *count;
	if (written > available)
		written = available;

	/* Retains one stable handle for each initialized native mode description. */
	for (index = 0U; index < written; index++) {
		error = vulkan_wsi_display_mode_query(physical, &output, index, &observed_count, &parameters);
		if (error != VK_SUCCESS) {
			error = wsi_discovery_error(error);
			return error;
		}

		/* Refuses an enumeration whose ordinal space changed during the query. */
		if (observed_count != available)
			return VK_ERROR_UNKNOWN;

		/* Uses the instance allocator for modes discovered without a create call. */
		allocator = NULL;
		if (physical->instance->object.allocator.has_callbacks != VK_FALSE)
			allocator = &physical->instance->object.allocator.callbacks;
		error = wsi_mode_get(display, output.generation, &parameters, allocator, &mode);
		if (error != VK_SUCCESS) {
			error = wsi_discovery_error(error);
			return error;
		}

		/* Publishes the standard mode description and its durable local handle. */
		properties[index].displayMode =
		    (VkDisplayModeKHR)vulkan_nondispatchable_handle(&mode->object);
		properties[index].parameters = parameters;
	}

	/* Distinguishes a truncated array from complete mode enumeration. */
	*count = written;
	if (written < available)
		return VK_INCOMPLETE;

	/* Succeeded: every supported mode has been described. */
	return VK_SUCCESS;
}

/*
 * Creates a display mode description without changing the active output.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDisplayModeKHR(
	VkPhysicalDevice physical_handle,
	VkDisplayKHR display_handle,
	const VkDisplayModeCreateInfoKHR *create_info,
	const VkAllocationCallbacks *allocator,
	VkDisplayModeKHR *mode_handle)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_display *display;
	struct vulkan_display_mode *mode;
	struct vulkan_wsi_output output;
	VkResult error;

	/* Checks object ownership before retaining any mode or caller allocator. */
	physical = vulkan_physical_device(physical_handle);
	display = vulkan_wsi_display(display_handle);
	if (physical == NULL ||
	    display == NULL ||
	    create_info == NULL ||
	    mode_handle == NULL) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* A mode can describe only an output belonging to the supplied device. */
	if (display->physical != physical)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Rejects malformed creation metadata before any native query. */
	if (create_info->sType != VK_STRUCTURE_TYPE_DISPLAY_MODE_CREATE_INFO_KHR ||
	    create_info->flags != 0U) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* Zero dimensions or refresh cannot describe a realizable display mode. */
	if (create_info->parameters.visibleRegion.width == 0U ||
	    create_info->parameters.visibleRegion.height == 0U ||
	    create_info->parameters.refreshRate == 0U) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* Resolves the current native generation without applying a modeset. */
	error = vulkan_wsi_display_refresh(display);
	if (error != VK_SUCCESS)
		return error;

	/* Validates the requested parameters against one consistent capability view. */
	error = vulkan_wsi_display_snapshot(display, &output);
	if (error != VK_SUCCESS)
		return error;

	/* The native adapter checks general mode limits, without demo-specific sizes. */
	error = vulkan_wsi_display_mode_validate(physical, &output, &create_info->parameters);
	if (error != VK_SUCCESS)
		return error;

	/* Retains a local mode object only after the native validation succeeds. */
	error = wsi_mode_get(display, output.generation, &create_info->parameters, allocator, &mode);
	if (error != VK_SUCCESS)
		return error;

	/* Publishes the instance-lifetime handle without changing display ownership. */
	*mode_handle = (VkDisplayModeKHR)vulkan_nondispatchable_handle(&mode->object);

	/* Succeeded: the caller may describe a surface using this validated mode. */
	return VK_SUCCESS;
}

/*
 * Reports the direct plane's exact full-image presentation limits.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayPlaneCapabilitiesKHR(
	VkPhysicalDevice physical_handle,
	VkDisplayModeKHR mode_handle,
	uint32_t plane_index,
	VkDisplayPlaneCapabilitiesKHR *capabilities)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_display_mode *mode;
	struct vulkan_display *display;
	struct vulkan_wsi_output output;
	struct gpu_display_overlay_info overlay;
	uint32_t local_plane;
	VkResult error;

	/* Resolves the mode and refuses cross-device handles. */
	physical = vulkan_physical_device(physical_handle);
	mode = vulkan_wsi_display_mode(mode_handle);
	if (physical == NULL ||
	    mode == NULL ||
	    capabilities == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The physical owner is inherited from the mode's instance-owned display. */
	if (mode->display->physical != physical)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Resolves the global plane to its actual output before declaring support. */
	error = wsi_plane_lookup(physical, plane_index, &display, &local_plane);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Independent direct outputs cannot borrow one another's display modes. */
	if (display != mode->display)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* A mode remains a valid handle but can become unusable after topology change. */
	error = vulkan_wsi_display_snapshot(display, &output);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* Revalidates the parameters against the current native output. */
	error = vulkan_wsi_display_mode_validate(physical, &output, &mode->parameters);
	if (error != VK_SUCCESS) {
		error = wsi_discovery_error(error);
		return error;
	}

	/* A cursor plane shows a small premultiplied image anywhere, partly off the output too. */
	memset(capabilities, 0, sizeof(*capabilities));
	if (wsi_cursor_plane(&output, local_plane)) {
		capabilities->supportedAlpha = VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_PREMULTIPLIED_BIT_KHR;
		capabilities->minSrcExtent.width = 1U;
		capabilities->minSrcExtent.height = 1U;
		capabilities->maxSrcExtent.width = GPU_DISPLAY_CURSOR_MAX;
		capabilities->maxSrcExtent.height = GPU_DISPLAY_CURSOR_MAX;
		capabilities->minDstExtent = capabilities->minSrcExtent;
		capabilities->maxDstExtent = capabilities->maxSrcExtent;
		capabilities->minDstPosition.x = 1 - (int32_t)GPU_DISPLAY_CURSOR_MAX;
		capabilities->minDstPosition.y = 1 - (int32_t)GPU_DISPLAY_CURSOR_MAX;
		capabilities->maxDstPosition.x = (int32_t)mode->parameters.visibleRegion.width - 1;
		capabilities->maxDstPosition.y = (int32_t)mode->parameters.visibleRegion.height - 1;
		return VK_SUCCESS;
	}

	/* An overlay plane shows a premultiplied part of its image inside the output, within the kernel's limits. */
	if (wsi_overlay_plane(&output, local_plane)) {
		error = vulkan_wsi_display_overlay_info(physical, &output, local_plane, &overlay);
		if (error != VK_SUCCESS)
			return error;
		wsi_overlay_capabilities(&overlay, &mode->parameters, capabilities);
		return VK_SUCCESS;
	}

	/* Describes only full-image 1:1 opaque presentation, without scaling claims. */
	capabilities->supportedAlpha = VK_DISPLAY_PLANE_ALPHA_OPAQUE_BIT_KHR;
	capabilities->minSrcExtent = mode->parameters.visibleRegion;
	capabilities->maxSrcExtent = mode->parameters.visibleRegion;
	capabilities->minDstExtent = mode->parameters.visibleRegion;
	capabilities->maxDstExtent = mode->parameters.visibleRegion;

	/* Succeeded: each reported rectangle limit matches the direct adapter. */
	return VK_SUCCESS;
}

/*
 * Enumerates the displays as vkGetPhysicalDeviceDisplayPropertiesKHR does,
 * in the extensible records, and fills each record's chained EDID.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayProperties2KHR(
	VkPhysicalDevice physical_handle,
	uint32_t *count,
	VkDisplayProperties2KHR *properties)
{
	VkDisplayPropertiesKHR *plain;
	VkResult listed;
	VkResult error;
	uint32_t index;

	/* A count-only query is the plain one's. */
	if (count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (properties == NULL) {
		listed = vkGetPhysicalDeviceDisplayPropertiesKHR(physical_handle, count, NULL);
		return listed;
	}

	/* Room for the plain records the caller has room for. */
	plain = NULL;
	if (*count != 0U) {
		plain = calloc(*count, sizeof(*plain));
		if (plain == NULL)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* The plain records. */
	listed = vkGetPhysicalDeviceDisplayPropertiesKHR(physical_handle, count, plain);
	if (listed != VK_SUCCESS && listed != VK_INCOMPLETE) {
		free(plain);
		return listed;
	}

	/* Each one in its extensible record, with what its chain asks for. */
	for (index = 0U; index < *count; index++) {
		properties[index].displayProperties = plain[index];
		error = wsi_display_chain(physical_handle, plain[index].display, properties[index].pNext);
		if (error != VK_SUCCESS) {
			free(plain);
			return error;
		}
	}
	free(plain);

	/* Succeeded: the records written, the whole list or a short one. */
	return listed;
}

/*
 * Enumerates the display planes as
 * vkGetPhysicalDeviceDisplayPlanePropertiesKHR does, in the extensible
 * records.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceDisplayPlaneProperties2KHR(
	VkPhysicalDevice physical_handle,
	uint32_t *count,
	VkDisplayPlaneProperties2KHR *properties)
{
	VkDisplayPlanePropertiesKHR *plain;
	VkResult listed;
	uint32_t index;

	/* A count-only query is the plain one's. */
	if (count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (properties == NULL) {
		listed = vkGetPhysicalDeviceDisplayPlanePropertiesKHR(physical_handle, count, NULL);
		return listed;
	}

	/* Room for the plain records the caller has room for. */
	plain = NULL;
	if (*count != 0U) {
		plain = calloc(*count, sizeof(*plain));
		if (plain == NULL)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* The plain records, each in its extensible record. */
	listed = vkGetPhysicalDeviceDisplayPlanePropertiesKHR(physical_handle, count, plain);
	if (listed != VK_SUCCESS && listed != VK_INCOMPLETE) {
		free(plain);
		return listed;
	}
	for (index = 0U; index < *count; index++)
		properties[index].displayPlaneProperties = plain[index];
	free(plain);

	/* Succeeded: the records written, the whole list or a short one. */
	return listed;
}

/*
 * Enumerates a display's modes as vkGetDisplayModePropertiesKHR does, in
 * the extensible records.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayModeProperties2KHR(
	VkPhysicalDevice physical_handle,
	VkDisplayKHR display_handle,
	uint32_t *count,
	VkDisplayModeProperties2KHR *properties)
{
	VkDisplayModePropertiesKHR *plain;
	VkResult listed;
	uint32_t index;

	/* A count-only query is the plain one's. */
	if (count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (properties == NULL) {
		listed = vkGetDisplayModePropertiesKHR(physical_handle, display_handle, count, NULL);
		return listed;
	}

	/* Room for the plain records the caller has room for. */
	plain = NULL;
	if (*count != 0U) {
		plain = calloc(*count, sizeof(*plain));
		if (plain == NULL)
			return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* The plain records, each in its extensible record. */
	listed = vkGetDisplayModePropertiesKHR(physical_handle, display_handle, count, plain);
	if (listed != VK_SUCCESS && listed != VK_INCOMPLETE) {
		free(plain);
		return listed;
	}
	for (index = 0U; index < *count; index++)
		properties[index].displayModeProperties = plain[index];
	free(plain);

	/* Succeeded: the records written, the whole list or a short one. */
	return listed;
}

/*
 * Reports a plane's capabilities at a mode as
 * vkGetDisplayPlaneCapabilitiesKHR does, in the extensible record.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetDisplayPlaneCapabilities2KHR(
	VkPhysicalDevice physical_handle,
	const VkDisplayPlaneInfo2KHR *info,
	VkDisplayPlaneCapabilities2KHR *capabilities)
{
	VkResult error;

	/* A plane and a mode, and a record to fill. */
	if (info == NULL || capabilities == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;
	if (info->sType != VK_STRUCTURE_TYPE_DISPLAY_PLANE_INFO_2_KHR)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The plain capabilities. */
	error = vkGetDisplayPlaneCapabilitiesKHR(physical_handle, info->mode, info->planeIndex, &capabilities->capabilities);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the plane's limits at the mode. */
	return VK_SUCCESS;
}

/*
 * Creates an instance-owned description of one display plane and mode.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateDisplayPlaneSurfaceKHR(
	VkInstance instance_handle,
	const VkDisplaySurfaceCreateInfoKHR *create_info,
	const VkAllocationCallbacks *allocator,
	VkSurfaceKHR *surface_handle)
{
	struct VkInstance_T *instance;
	struct vulkan_display_mode *mode;
	struct vulkan_display *display;
	struct vulkan_surface *surface;
	struct vulkan_object *object;
	VkDisplayPlaneCapabilitiesKHR capabilities;
	struct vulkan_wsi_output output;
	uint32_t local_plane;
	bool cursor;
	bool overlay;
	VkResult error;

	/* Resolves the instance and the mode before allocating a surface. */
	instance = vulkan_instance(instance_handle);
	if (instance == NULL ||
	    create_info == NULL ||
	    surface_handle == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Requires the exact standard display-surface creation structure. */
	if (create_info->sType != VK_STRUCTURE_TYPE_DISPLAY_SURFACE_CREATE_INFO_KHR ||
	    create_info->flags != 0U) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* Mode handles carry their originating instance through the physical device. */
	mode = vulkan_wsi_display_mode(create_info->displayMode);
	if (mode == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* A local mode from another instance cannot describe this instance's surface. */
	if (mode->display->physical->instance != instance)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Verifies that this mode can be presented by the requested global plane. */
	error = vkGetDisplayPlaneCapabilitiesKHR(
		(VkPhysicalDevice)mode->display->physical,
		create_info->displayMode,
		create_info->planeIndex,
		&capabilities);
	if (error != VK_SUCCESS)
		return error;

	/* Retains the native local plane index independently of its public ordinal. */
	error = wsi_plane_lookup(mode->display->physical, create_info->planeIndex, &display, &local_plane);
	if (error != VK_SUCCESS)
		return error;
	error = vulkan_wsi_display_snapshot(display, &output);
	if (error != VK_SUCCESS)
		return error;
	cursor = wsi_cursor_plane(&output, local_plane);
	overlay = wsi_overlay_plane(&output, local_plane);

	/* Exposes the direct adapter's supported transform and the plane's composition behavior. */
	if (create_info->transform != VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR ||
	    create_info->alphaMode != capabilities.supportedAlpha) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* A cursor or overlay image fits the plane's limits; a full plane takes the complete selected mode without scaling. */
	if (cursor || overlay) {
		if (create_info->imageExtent.width < capabilities.minSrcExtent.width ||
		    create_info->imageExtent.width > capabilities.maxSrcExtent.width ||
		    create_info->imageExtent.height < capabilities.minSrcExtent.height ||
		    create_info->imageExtent.height > capabilities.maxSrcExtent.height)
			return VK_ERROR_INITIALIZATION_FAILED;
	} else if (create_info->imageExtent.width != mode->parameters.visibleRegion.width ||
	    create_info->imageExtent.height != mode->parameters.visibleRegion.height) {
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* Plane ordering is fixed by the adapter's reported current stack index. */
	if (create_info->planeStackIndex != local_plane)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Allocates only a local surface description; swapchain creation claims output. */
	error = vulkan_object_alloc(
		sizeof(*surface),
		__alignof__(struct vulkan_surface),
		VULKAN_OBJECT_SURFACE,
		&instance->object,
		mode->object.context,
		allocator,
		VK_SYSTEM_ALLOCATION_SCOPE_OBJECT,
		&object);
	if (error != VK_SUCCESS)
		return error;

	/* Saves creation values without retaining a caller-owned pNext chain. */
	surface = (struct vulkan_surface *)object;
	surface->instance = instance;
	surface->platform = &vulkan_wsi_display_platform;
	surface->display_mode = mode;
	surface->next = NULL;
	surface->active = NULL;
	surface->display_info = *create_info;
	surface->display_info.pNext = NULL;
	surface->native_plane = local_plane;
	surface->cursor = cursor ? VK_TRUE : VK_FALSE;
	surface->overlay = overlay ? VK_TRUE : VK_FALSE;
	surface->swapchain_references = 0U;

	/* Publishes generic ownership before making the surface discoverable to WSI. */
	error = vulkan_object_publish(object);
	if (error != VK_SUCCESS) {
		vulkan_object_free(object);
		return error;
	}

	/* Generic publication also serves window-system surface descriptions. */
	error = vulkan_wsi_surface_publish(surface, surface_handle);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the instance owns the surface's published native description. */
	return VK_SUCCESS;
}

/*
 * Links a completely initialized and published native surface to its instance.
 */
VkResult
vulkan_wsi_surface_publish(
	struct vulkan_surface *surface,
	VkSurfaceKHR *handle)
{
	/* Instance teardown discovers every native platform through the same list. */
	pthread_mutex_lock(&wsi_mutex);

	surface->next = wsi_surfaces;
	wsi_surfaces = surface;

	pthread_mutex_unlock(&wsi_mutex);

	/* The opaque public identity is usable only after its ownership link exists. */
	*handle = (VkSurfaceKHR)vulkan_nondispatchable_handle(&surface->object);

	/* Succeeded: the surface has both its instance owner and public identity. */
	return VK_SUCCESS;
}


/*
 * Releases a surface after its swapchains have relinquished their references.
 */
VKAPI_ATTR void VKAPI_CALL
vkDestroySurfaceKHR(
	VkInstance instance_handle,
	VkSurfaceKHR surface_handle,
	const VkAllocationCallbacks *allocator)
{
	struct VkInstance_T *instance;
	struct vulkan_surface *surface;
	uint32_t references;

	/* Destruction uses the allocator saved at creation, as required by its lifetime. */


	/* Standard null-handle destruction performs no work. */
	if (surface_handle == VK_NULL_HANDLE)
		return;

	/* Refuses internal ownership mistakes without freeing a foreign description. */
	instance = vulkan_instance(instance_handle);
	surface = vulkan_wsi_surface(surface_handle);
	if (instance == NULL || surface == NULL)
		return;

	/* Surfaces remain children of their original instance. */
	if (surface->instance != instance)
		return;

	/* A live swapchain prevents native surface teardown. */
	pthread_mutex_lock(&wsi_mutex);

	references = surface->swapchain_references;

	pthread_mutex_unlock(&wsi_mutex);

	/* Valid Vulkan callers destroy their swapchains before their surface. */
	if (references != 0U)
		return;

	/* Withdraws the identity before freeing platform-specific state. */
	wsi_surface_unlink(surface);
	/* Compatible current callbacks may carry a different destruction user-data pointer. */
	if (allocator != NULL) {
		surface->object.allocator.callbacks = *allocator;
		surface->object.allocator.has_callbacks = VK_TRUE;
	}

	wsi_surface_free(surface);

	/* Succeeded: neither WSI nor the instance retains this surface. */
	return;
}

/*
 * Reports whether a queue family can present to the supplied surface.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceSupportKHR(
	VkPhysicalDevice physical_handle,
	uint32_t queue_family,
	VkSurfaceKHR surface_handle,
	VkBool32 *supported)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_surface *surface;
	VkSurfaceCapabilitiesKHR capabilities;
	VkQueueFlags queue_flags;
	uint32_t format_count;
	VkResult error;

	/* Resolves the surface and initializes the answer only after validating storage. */
	physical = vulkan_physical_device(physical_handle);
	surface = vulkan_wsi_surface(surface_handle);
	if (physical == NULL ||
	    surface == NULL ||
	    supported == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* A queue-family ordinal must name a queue exposed by this physical device. */
	if (queue_family >= physical->queue_family_count)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The direct backend cannot present through a different GPU's display engine. */
	*supported = VK_FALSE;
	if (surface->display_mode != NULL) {
		/* Cross-device surfaces remain valid objects with unsupported presentation. */
		if (surface->display_mode->display->physical != physical)
			return VK_SUCCESS;
	}

	/* A valid surface remains unsupported on GPUs lacking its native sharing operation. */
	if (surface->platform->import_image != NULL && surface->platform->present == NULL &&
	    (physical->object.context->capabilities & GPU_CAP_SHARE) == 0U)
		return VK_SUCCESS;

	/* Presentation readback requires a queue capable of transfer commands. */
	queue_flags = physical->queue_families[queue_family].queueFlags;
	if ((queue_flags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) == 0U)
		return VK_SUCCESS;

	/* Native capabilities distinguish an available target from a lost surface. */
	error = surface->platform->capabilities(surface, physical, &capabilities);
	if (error != VK_SUCCESS)
		return error;

	/*
	 * A display the GPU draws none of the formats of (it lists no
	 * surface format) cannot be presented to by this GPU, though the
	 * surface stays a valid object.
	 */
	if (surface->display_mode != NULL) {
		format_count = 0U;
		error = surface->platform->formats(surface, physical, &format_count, NULL);
		if (error != VK_SUCCESS)
			return error;
		if (format_count == 0U)
			return VK_SUCCESS;
	}

	/* Succeeded: this queue can supply complete images to the native adapter. */
	*supported = VK_TRUE;
	return VK_SUCCESS;
}

/*
 * Retrieves the presentation limits of one surface on one physical device.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
	VkPhysicalDevice physical_handle,
	VkSurfaceKHR surface_handle,
	VkSurfaceCapabilitiesKHR *capabilities)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_surface *surface;
	VkResult error;

	/* Resolves standard handles before entering the selected native backend. */
	physical = vulkan_physical_device(physical_handle);
	surface = vulkan_wsi_surface(surface_handle);
	if (physical == NULL ||
	    surface == NULL ||
	    capabilities == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The platform reports current extent and usage without claiming output. */
	error = surface->platform->capabilities(surface, physical, capabilities);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: capabilities describe the current native surface generation. */
	return VK_SUCCESS;
}

/*
 * Enumerates the format and color-space pairs accepted by a surface.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceFormatsKHR(
	VkPhysicalDevice physical_handle,
	VkSurfaceKHR surface_handle,
	uint32_t *count,
	VkSurfaceFormatKHR *formats)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_surface *surface;
	VkResult error;

	/* Resolves the surface before delegating native format enumeration. */
	physical = vulkan_physical_device(physical_handle);
	surface = vulkan_wsi_surface(surface_handle);
	if (physical == NULL ||
	    surface == NULL ||
	    count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The platform intersects native pixel layouts with actual GPU format support. */
	error = surface->platform->formats(surface, physical, count, formats);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: every reported format can back this surface's swapchain images. */
	return VK_SUCCESS;
}

/*
 * Enumerates the presentation modes actually implemented by a surface.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfacePresentModesKHR(
	VkPhysicalDevice physical_handle,
	VkSurfaceKHR surface_handle,
	uint32_t *count,
	VkPresentModeKHR *modes)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_surface *surface;
	VkResult error;

	/* Resolves standard handles without assuming that all native surfaces are alike. */
	physical = vulkan_physical_device(physical_handle);
	surface = vulkan_wsi_surface(surface_handle);
	if (physical == NULL ||
	    surface == NULL ||
	    count == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The platform must prove FIFO support before advertising a usable swapchain. */
	error = surface->platform->present_modes(surface, physical, count, modes);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the array contains only supported native presentation behavior. */
	return VK_SUCCESS;
}

/*
 * Retrieves a surface's presentation limits through the extensible query.
 *
 * The surface maintenance records are answered too: no surface scales or
 * moves a swapchain's images, and a present mode is compatible only with
 * itself, since a swapchain keeps the mode it was created with.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilities2KHR(
	VkPhysicalDevice physicalDevice,
	const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
	VkSurfaceCapabilities2KHR *pSurfaceCapabilities)
{
	const VkBaseInStructure *input;
	const VkSurfacePresentModeEXT *asked;
	VkBaseOutStructure *output;
	VkSurfacePresentScalingCapabilitiesEXT *scaling;
	VkSurfacePresentModeCompatibilityEXT *compatibility;
	VkSurfaceCapabilitiesKHR *capabilities;
	VkResult error;

	/* Only the extension's own records can carry the question and the answer. */
	if (pSurfaceInfo == NULL ||
	    pSurfaceCapabilities == NULL ||
	    pSurfaceInfo->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR ||
	    pSurfaceCapabilities->sType != VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The ordinary query answers the limits themselves. */
	capabilities = &pSurfaceCapabilities->surfaceCapabilities;
	error = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, pSurfaceInfo->surface, capabilities);
	if (error != VK_SUCCESS)
		return error;

	/* Finds the present mode the question is about, when it names one. */
	asked = NULL;
	for (input = pSurfaceInfo->pNext; input != NULL; input = input->pNext) {
		if (input->sType == VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_EXT)
			asked = (const VkSurfacePresentModeEXT *)input;
	}

	/* Answers each surface maintenance record the caller chained; others are left untouched. */
	for (output = pSurfaceCapabilities->pNext; output != NULL; output = output->pNext) {
		/* No scaling and no gravity: images are shown at their own size, where the surface puts them. */
		if (output->sType == VK_STRUCTURE_TYPE_SURFACE_PRESENT_SCALING_CAPABILITIES_EXT) {
			scaling = (VkSurfacePresentScalingCapabilitiesEXT *)output;
			scaling->supportedPresentScaling = 0U;
			scaling->supportedPresentGravityX = 0U;
			scaling->supportedPresentGravityY = 0U;
			scaling->minScaledImageExtent = capabilities->minImageExtent;
			scaling->maxScaledImageExtent = capabilities->maxImageExtent;
		}

		/* The asked mode is compatible with itself alone; without a mode there is nothing to name. */
		if (output->sType == VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_COMPATIBILITY_EXT) {
			compatibility = (VkSurfacePresentModeCompatibilityEXT *)output;
			if (asked == NULL) {
				compatibility->presentModeCount = 0U;
			} else if (compatibility->pPresentModes == NULL) {
				compatibility->presentModeCount = 1U;
			} else if (compatibility->presentModeCount != 0U) {
				compatibility->pPresentModes[0] = asked->presentMode;
				compatibility->presentModeCount = 1U;
			}
		}
	}

	/* Succeeded: the records describe the current native surface generation. */
	return VK_SUCCESS;
}

/*
 * Enumerates a surface's format and color-space pairs through the extensible query.
 */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceFormats2KHR(
	VkPhysicalDevice physicalDevice,
	const VkPhysicalDeviceSurfaceInfo2KHR *pSurfaceInfo,
	uint32_t *pSurfaceFormatCount,
	VkSurfaceFormat2KHR *pSurfaceFormats)
{
	VkSurfaceFormatKHR *formats;
	uint32_t available;
	uint32_t written;
	uint32_t index;
	VkResult error;

	/* Only the extension's own record can name the surface. */
	if (pSurfaceInfo == NULL ||
	    pSurfaceFormatCount == NULL ||
	    pSurfaceInfo->sType != VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* The number of pairs the ordinary query reports. */
	available = 0U;
	error = vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, pSurfaceInfo->surface, &available, NULL);
	if (error != VK_SUCCESS)
		return error;

	/* A count-only question is answered by that number. */
	if (pSurfaceFormats == NULL) {
		*pSurfaceFormatCount = available;
		return VK_SUCCESS;
	}

	/* A surface with no pair leaves the caller's array as it is. */
	if (available == 0U) {
		*pSurfaceFormatCount = 0U;
		return VK_SUCCESS;
	}

	/* Scratch storage for the ordinary answer, which the extensible records then carry. */
	formats = calloc(available, sizeof(*formats));
	if (formats == NULL)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* The pairs themselves. */
	error = vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, pSurfaceInfo->surface, &available, formats);
	if (error != VK_SUCCESS && error != VK_INCOMPLETE) {
		free(formats);
		return error;
	}

	/* Copies as many pairs as the caller has room for, keeping each record's chain. */
	written = *pSurfaceFormatCount;
	if (written > available)
		written = available;
	for (index = 0U; index < written; index++)
		pSurfaceFormats[index].surfaceFormat = formats[index];
	free(formats);
	*pSurfaceFormatCount = written;

	/* A caller array too small for every pair is told so. */
	if (written < available)
		return VK_INCOMPLETE;

	/* Succeeded: every reported format can back this surface's swapchain images. */
	return VK_SUCCESS;
}

/*
 * Resolves a standard surface handle to its library-owned description.
 */
struct vulkan_surface *
vulkan_wsi_surface(
	VkSurfaceKHR handle)
{
	struct vulkan_object *object;

	/* Converts the opaque representation in the common object implementation. */
	object = vulkan_nondispatchable_object((uint64_t)handle);
	if (object == NULL)
		return NULL;

	/* A different non-dispatchable object cannot become a native surface. */
	if (object->kind != VULKAN_OBJECT_SURFACE)
		return NULL;

	/* Succeeded: the object has the surface-specific representation. */
	return (struct vulkan_surface *)object;
}

/*
 * Resolves a display handle without confusing it with a renderer wire identity.
 */
struct vulkan_display *
vulkan_wsi_display(
	VkDisplayKHR handle)
{
	struct vulkan_object *object;

	/* Local display handles never contain a host renderer object number. */
	object = vulkan_nondispatchable_object((uint64_t)handle);
	if (object == NULL)
		return NULL;

	/* A mode or swapchain object cannot identify an entire output. */
	if (object->kind != VULKAN_OBJECT_DISPLAY)
		return NULL;

	/* Succeeded: the display remains owned by its originating instance. */
	return (struct vulkan_display *)object;
}

/*
 * Resolves a mode handle to its durable native mode description.
 */
struct vulkan_display_mode *
vulkan_wsi_display_mode(
	VkDisplayModeKHR handle)
{
	struct vulkan_object *object;

	/* Uses the common opaque-handle conversion before inspecting private metadata. */
	object = vulkan_nondispatchable_object((uint64_t)handle);
	if (object == NULL)
		return NULL;

	/* Only a display-mode object carries validated mode parameters. */
	if (object->kind != VULKAN_OBJECT_DISPLAY_MODE)
		return NULL;

	/* Succeeded: the mode's display and generation remain available to WSI. */
	return (struct vulkan_display_mode *)object;
}

/*
 * Refreshes one display by stable identity without changing its immutable name.
 */
VkResult
vulkan_wsi_display_refresh(
	struct vulkan_display *display)
{
	struct vulkan_wsi_output output;
	uint64_t identifier;
	uint64_t device_identifier;
	uint32_t count;
	uint32_t observed_count;
	uint32_t index;
	VkResult error;

	/* Resolves the native enumeration belonging to this display's physical device. */
	error = vulkan_wsi_display_query(display->physical, UINT32_MAX, &count, NULL);
	if (error != VK_SUCCESS)
		return error;

	/* Saves the stable identity separately from mutable native snapshot fields. */
	pthread_mutex_lock(&wsi_mutex);

	identifier = display->output.identifier;
	device_identifier = display->output.device_identifier;

	pthread_mutex_unlock(&wsi_mutex);

	/* Native ordinals may change, but an existing display handle keeps its identity. */
	for (index = 0U; index < count; index++) {
		error = vulkan_wsi_display_query(display->physical, index, &observed_count, &output);
		if (error != VK_SUCCESS)
			return error;

		/* A concurrent topology change requires a fresh complete query. */
		if (observed_count != count)
			return VK_ERROR_SURFACE_LOST_KHR;

		/* Other outputs must not overwrite the retained display identity. */
		if (output.identifier != identifier || output.device_identifier != device_identifier)
			continue;

		/* Publishes one coherent capability snapshot while retaining the original name. */
		pthread_mutex_lock(&wsi_mutex);

		display->output = output;

		pthread_mutex_unlock(&wsi_mutex);

		/* A disconnected display keeps its handle but cannot accept presentation. */
		if ((output.flags & VULKAN_WSI_OUTPUT_CONNECTED) == 0U)
			return VK_ERROR_SURFACE_LOST_KHR;

		/* Succeeded: the display now describes the current native generation. */
		return VK_SUCCESS;
	}

	/* Marks an absent output as disconnected without reusing its display handle. */
	pthread_mutex_lock(&wsi_mutex);

	display->output.flags &= ~VULKAN_WSI_OUTPUT_CONNECTED;

	pthread_mutex_unlock(&wsi_mutex);

	/* The native identity disappeared; the caller must rebuild its presentation target. */
	return VK_ERROR_SURFACE_LOST_KHR;
}

/*
 * Retains a surface while a swapchain owns images targeting it.
 */
VkResult
vulkan_wsi_surface_retain(
	struct vulkan_surface *surface)
{
	/* Prevents the surface count from wrapping into apparent unreferenced state. */
	pthread_mutex_lock(&wsi_mutex);

	/* Refuses reference exhaustion before a live surface can lose its retention accounting. */
	if (surface->swapchain_references == UINT32_MAX) {
		pthread_mutex_unlock(&wsi_mutex);
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* A counted swapchain prevents surface retirement until its final release. */
	surface->swapchain_references++;

	pthread_mutex_unlock(&wsi_mutex);

	/* Succeeded: the swapchain owns one surface-lifetime reference. */
	return VK_SUCCESS;
}

/*
 * Releases the surface reference formerly owned by one swapchain.
 */
void
vulkan_wsi_surface_release(
	struct vulkan_surface *surface)
{
	/* Counts only real references, preventing an underflow from hiding ownership bugs. */
	pthread_mutex_lock(&wsi_mutex);

	/* Consumes only a surface reference previously retained by a swapchain. */
	if (surface->swapchain_references != 0U)
		surface->swapchain_references--;

	pthread_mutex_unlock(&wsi_mutex);

	/* Succeeded: the caller no longer retains this surface. */
	return;
}

/*
 * Releases display descriptions after their instance's devices have retired.
 */
void
vulkan_wsi_instance_finish(
	struct VkInstance_T *instance)
{
	struct vulkan_surface *surface;
	struct vulkan_display *display;
	struct vulkan_display **link;

	/* Removes the instance's surfaces without retaining the mutex during callbacks. */
	for (;;) {
		/* Selects one remaining surface belonging to the retiring instance. */
		pthread_mutex_lock(&wsi_mutex);

		surface = wsi_surfaces;
		while (surface != NULL && surface->instance != instance)
			surface = surface->next;

		pthread_mutex_unlock(&wsi_mutex);

		/* No native surface remains after the final matching object is removed. */
		if (surface == NULL)
			break;

		/* Device teardown must retire swapchains before instance teardown begins. */
		wsi_surface_unlink(surface);
		wsi_surface_free(surface);
	}

	/* Detaches each display before invoking its saved allocator outside the mutex. */
	for (;;) {
		/* Finds an instance-owned identity without disturbing another instance. */
		pthread_mutex_lock(&wsi_mutex);

		link = &wsi_displays;
		while (*link != NULL && (*link)->physical->instance != instance)
			link = &(*link)->next;

		/* Removes one identity while its parent physical device is still alive. */
		display = *link;
		if (display != NULL)
			*link = display->next;

		pthread_mutex_unlock(&wsi_mutex);

		/* Every mode belongs to a display which has already been withdrawn. */
		if (display == NULL)
			break;

		/* Frees dependent mode descriptions before their display object. */
		wsi_display_free(display);
	}

	/* Cached native discovery opens retire after every instance-owned display identity. */
	vulkan_wsi_display_nodes_finish(instance);

	/* Succeeded: this instance leaves no WSI-owned native identities behind. */
	return;
}

/*
 * Copies a coherent output snapshot without retaining the WSI mutex.
 */
VkResult
vulkan_wsi_display_snapshot(
	struct vulkan_display *display,
	struct vulkan_wsi_output *output)
{
	/* Mutable native capabilities are copied while their identity remains stable. */
	pthread_mutex_lock(&wsi_mutex);

	*output = display->output;

	pthread_mutex_unlock(&wsi_mutex);

	/* Succeeded: callers may query the native backend after releasing the mutex. */
	return VK_SUCCESS;
}

/* Restricts discovery failures to the standard display-query result set. */
static VkResult
wsi_discovery_error(
	VkResult error)
{
	/* Native topology loss is not a surface result for display inventory queries. */
	if (error == VK_ERROR_OUT_OF_HOST_MEMORY ||
	    error == VK_ERROR_OUT_OF_DEVICE_MEMORY)
		return error;

	/* Other discovery failures require a fresh query without inventing a surface. */
	return VK_ERROR_UNKNOWN;
}

/* Retains one stable display identity for a native output snapshot. */
static VkResult
wsi_display_get(
	struct VkPhysicalDevice_T *physical,
	const struct vulkan_wsi_output *output,
	struct vulkan_display **result)
{
	struct vulkan_display *display;
	struct vulkan_display *candidate;
	struct vulkan_object *object;
	const VkAllocationCallbacks *allocator;
	VkResult error;

	/* Native identifiers must distinguish outputs even when their names are absent. */
	if (output->identifier == 0U)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Uses the instance's saved callbacks for implicitly discovered identities. */
	allocator = NULL;
	if (physical->instance->object.allocator.has_callbacks != VK_FALSE)
		allocator = &physical->instance->object.allocator.callbacks;

	/* Allocates outside WSI serialization so user callbacks cannot deadlock this lock. */
	error = vulkan_object_alloc(
		sizeof(*candidate),
		__alignof__(struct vulkan_display),
		VULKAN_OBJECT_DISPLAY,
		&physical->object,
		physical->object.context,
		allocator,
		VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE,
		&object);
	if (error != VK_SUCCESS)
		return error;

	/* Initializes a candidate without modifying the common object's ownership fields. */
	candidate = (struct vulkan_display *)object;
	candidate->physical = physical;
	candidate->output = *output;
	candidate->next = NULL;
	candidate->modes = NULL;
	memcpy(candidate->name, output->name, sizeof(candidate->name));
	candidate->name[sizeof(candidate->name) - 1U] = '\0';

	/* Reuses a previously published identity even when native ordinals have moved. */
	pthread_mutex_lock(&wsi_mutex);

	display = wsi_displays;
	while (display != NULL) {
		/* Both physical ownership and stable native identity must match. */
		if (display->physical == physical && display->output.identifier == output->identifier &&
		    display->output.device_identifier == output->device_identifier)
			break;

		/* Advances without comparing mutable names or mode dimensions. */
		display = display->next;
	}

	/* A racing query keeps the existing handle and updates only its capability view. */
	if (display != NULL) {
		display->output = *output;
		pthread_mutex_unlock(&wsi_mutex);
		vulkan_object_free(object);
		*result = display;
		return VK_SUCCESS;
	}

	/* Generic publication gives instance teardown the same object ownership model. */
	error = vulkan_object_publish(object);
	if (error != VK_SUCCESS) {
		pthread_mutex_unlock(&wsi_mutex);
		vulkan_object_free(object);
		return error;
	}

	/* The newly published identity becomes the head of the protected display list. */
	candidate->next = wsi_displays;
	wsi_displays = candidate;

	pthread_mutex_unlock(&wsi_mutex);

	/* Publishes the stable identity only after its lifetime links exist. */
	*result = candidate;

	/* Succeeded: this native output has an instance-lifetime display handle. */
	return VK_SUCCESS;
}

/* Retains a mode description for one display generation. */
static VkResult
wsi_mode_get(
	struct vulkan_display *display,
	uint64_t generation,
	const VkDisplayModeParametersKHR *parameters,
	const VkAllocationCallbacks *allocator,
	struct vulkan_display_mode **result)
{
	struct vulkan_display_mode *mode;
	struct vulkan_display_mode *candidate;
	struct vulkan_object *object;
	VkBool32 equal;
	VkResult error;

	/* Allocates a local description without reserving a renderer wire object. */
	error = vulkan_object_alloc(
		sizeof(*candidate),
		__alignof__(struct vulkan_display_mode),
		VULKAN_OBJECT_DISPLAY_MODE,
		&display->object,
		display->object.context,
		allocator,
		VK_SYSTEM_ALLOCATION_SCOPE_INSTANCE,
		&object);
	if (error != VK_SUCCESS)
		return error;

	/* Records the validated geometry while preserving generic object metadata. */
	candidate = (struct vulkan_display_mode *)object;
	candidate->display = display;
	candidate->next = NULL;
	candidate->parameters = *parameters;
	candidate->generation = generation;

	/* A concurrent native-generation change invalidates the just-validated parameters. */
	pthread_mutex_lock(&wsi_mutex);

	/* Rejects a mode validated against a topology snapshot which has since changed. */
	if (display->output.generation != generation) {
		pthread_mutex_unlock(&wsi_mutex);
		vulkan_object_free(object);
		return VK_ERROR_SURFACE_LOST_KHR;
	}

	/* Reuses an identical mode from the same capability generation. */
	mode = display->modes;
	while (mode != NULL) {
		/* Modes from prior generations remain valid identities but are not reused. */
		if (mode->generation == generation) {
			/* Compares parameters without conflating padding bytes with mode identity. */
			equal = wsi_mode_equal(&mode->parameters, parameters);
			if (equal != VK_FALSE)
				break;
		}

		/* Advances through the instance-lifetime mode list. */
		mode = mode->next;
	}

	/* A racing creator retains the existing mode's original allocator and identity. */
	if (mode != NULL) {
		pthread_mutex_unlock(&wsi_mutex);
		vulkan_object_free(object);
		*result = mode;
		return VK_SUCCESS;
	}

	/* Publishes local ownership before exposing the opaque mode handle. */
	error = vulkan_object_publish(object);
	if (error != VK_SUCCESS) {
		pthread_mutex_unlock(&wsi_mutex);
		vulkan_object_free(object);
		return error;
	}

	/* The display retains this mode until the instance destroys every mode. */
	candidate->next = display->modes;
	display->modes = candidate;

	pthread_mutex_unlock(&wsi_mutex);

	/* Publishes the retained description only after both ownership lists agree. */
	*result = candidate;

	/* Succeeded: the caller holds a mode identity for the validated generation. */
	return VK_SUCCESS;
}

/* Counts planes across dynamically enumerated native outputs. */
static VkResult
wsi_plane_count(
	struct VkPhysicalDevice_T *physical,
	uint32_t *count)
{
	struct vulkan_wsi_output output;
	uint32_t native_count;
	uint32_t observed_count;
	uint32_t total;
	uint32_t index;
	VkResult error;

	/* Obtains the number of native output records before traversing their planes. */
	error = vulkan_wsi_display_query(physical, UINT32_MAX, &native_count, NULL);
	if (error != VK_SUCCESS)
		return error;

	/* Sums actual plane counts without imposing a library object-array limit. */
	total = 0U;
	for (index = 0U; index < native_count; index++) {
		error = vulkan_wsi_display_query(physical, index, &observed_count, &output);
		if (error != VK_SUCCESS)
			return error;

		/* Native output insertion or removal requires a fresh snapshot. */
		if (observed_count != native_count)
			return VK_ERROR_SURFACE_LOST_KHR;

		/* Prevents a malformed backend count from wrapping public plane ordinals. */
		if (output.plane_count > UINT32_MAX - total)
			return VK_ERROR_OUT_OF_HOST_MEMORY;

		/* The next output's first global plane follows all preceding native planes. */
		total += output.plane_count;
	}

	/* Publishes a count only after the complete native snapshot was read. */
	*count = total;

	/* Succeeded: count describes every public plane ordinal. */
	return VK_SUCCESS;
}

/* Resolves a global plane ordinal to one native output and local plane. */
static VkResult
wsi_plane_lookup(
	struct VkPhysicalDevice_T *physical,
	uint32_t plane,
	struct vulkan_display **display,
	uint32_t *local_plane)
{
	struct vulkan_wsi_output output;
	uint32_t native_count;
	uint32_t observed_count;
	uint32_t remaining;
	uint32_t index;
	VkResult error;

	/* Retrieves a stable ordinal space before consuming the requested plane index. */
	error = vulkan_wsi_display_query(physical, UINT32_MAX, &native_count, NULL);
	if (error != VK_SUCCESS)
		return error;

	/* Each output contributes its own number of native display planes. */
	remaining = plane;
	for (index = 0U; index < native_count; index++) {
		error = vulkan_wsi_display_query(physical, index, &observed_count, &output);
		if (error != VK_SUCCESS)
			return error;

		/* A mixed topology snapshot cannot safely assign a global plane ordinal. */
		if (observed_count != native_count)
			return VK_ERROR_SURFACE_LOST_KHR;

		/* This output owns the requested ordinal when its local range contains it. */
		if (remaining < output.plane_count) {
			/* Retains a stable identity rather than exposing the current native ordinal. */
			error = wsi_display_get(physical, &output, display);
			if (error != VK_SUCCESS)
				return error;

			/* The adapter receives the native local index when it claims this plane. */
			*local_plane = remaining;
			return VK_SUCCESS;
		}

		/* Removes only a completely preceding output's plane contribution. */
		remaining -= output.plane_count;
	}

	/* No native output contains this plane ordinal. */
	return VK_ERROR_INITIALIZATION_FAILED;
}


/* Compares the actual mode parameters rather than their structure padding. */
static VkBool32
wsi_mode_equal(
	const VkDisplayModeParametersKHR *first,
	const VkDisplayModeParametersKHR *second)
{
	/* Width identifies the horizontal visible pixel extent. */
	if (first->visibleRegion.width != second->visibleRegion.width)
		return VK_FALSE;

	/* Height identifies the vertical visible pixel extent. */
	if (first->visibleRegion.height != second->visibleRegion.height)
		return VK_FALSE;

	/* Refresh is part of mode identity even when dimensions are equal. */
	if (first->refreshRate != second->refreshRate)
		return VK_FALSE;

	/* Succeeded: the two descriptions identify the same display mode. */
	return VK_TRUE;
}

/* Withdraws a surface from instance cleanup before releasing native state. */
static void
wsi_surface_unlink(
	struct vulkan_surface *surface)
{
	struct vulkan_surface **link;

	/* Locates the exact published surface under the WSI lifetime serializer. */
	pthread_mutex_lock(&wsi_mutex);

	link = &wsi_surfaces;
	while (*link != NULL && *link != surface)
		link = &(*link)->next;

	/* Removal affects only the matching object, preserving every other instance. */
	if (*link == surface)
		*link = surface->next;

	pthread_mutex_unlock(&wsi_mutex);

	/* Succeeded: instance cleanup can no longer select this surface. */
	return;
}

/* Releases a withdrawn surface using its original allocation callbacks. */
static void
wsi_surface_free(
	struct vulkan_surface *surface)
{
	/* Some platforms retain native surface objects independently of swapchain leases. */
	if (surface->platform->destroy_surface != NULL)
		surface->platform->destroy_surface(surface);

	/* Generic child ownership ends before the object's saved allocator is invoked. */
	vulkan_object_unpublish(&surface->object);
	vulkan_object_free(&surface->object);

	/* Succeeded: both native and common surface ownership are released. */
	return;
}

/* Releases an instance-owned display after all its mode descriptions retire. */
static void
wsi_display_free(
	struct vulkan_display *display)
{
	struct vulkan_display_mode *mode;
	struct vulkan_display_mode *next;

	/* Modes have no public destroy operation and remain children of this display. */
	mode = display->modes;
	while (mode != NULL) {
		/* Saves traversal state before the mode's allocator releases its storage. */
		next = mode->next;
		vulkan_object_unpublish(&mode->object);
		vulkan_object_free(&mode->object);
		mode = next;
	}

	/* Display names and native identity retire only after the final mode. */
	vulkan_object_unpublish(&display->object);
	vulkan_object_free(&display->object);

	/* Succeeded: the instance no longer retains this native display identity. */
	return;
}

/* Tells whether a local plane is its output's cursor plane (the last one, when the output has it). */
static bool
wsi_cursor_plane(
	const struct vulkan_wsi_output *output,
	uint32_t local_plane)
{
	/* Only an output with a cursor plane has one, after its ordinary planes. */
	if ((output->flags & VULKAN_WSI_OUTPUT_CURSOR) == 0U || output->plane_count == 0U)
		return false;
	return local_plane == output->plane_count - 1U;
}

/* Tells whether a local plane is one of its output's overlay planes (1 to overlay_count). */
static bool
wsi_overlay_plane(
	const struct vulkan_wsi_output *output,
	uint32_t local_plane)
{
	/* Only an output with overlays has them, right after the primary. */
	if ((output->flags & VULKAN_WSI_OUTPUT_OVERLAYS) == 0U)
		return false;
	if (local_plane == 0U || local_plane > output->overlay_count)
		return false;

	/* Succeeded: an overlay plane. */
	return true;
}

/*
 * Describes an overlay plane: per-pixel premultiplied alpha, a source of up
 * to the kernel's limit, shown at any place inside the mode's visible region,
 * at the same size or, as the kernel allows, scaled up and down.
 */
static void
wsi_overlay_capabilities(
	const struct gpu_display_overlay_info *info,
	const VkDisplayModeParametersKHR *mode,
	VkDisplayPlaneCapabilitiesKHR *capabilities)
{
	/* The image's alpha, and the source part of it the plane reads. */
	capabilities->supportedAlpha = VK_DISPLAY_PLANE_ALPHA_PER_PIXEL_PREMULTIPLIED_BIT_KHR;
	capabilities->minSrcPosition.x = 0;
	capabilities->minSrcPosition.y = 0;
	capabilities->maxSrcPosition.x = (int32_t)info->max_src_width - 1;
	capabilities->maxSrcPosition.y = (int32_t)info->max_src_height - 1;
	capabilities->minSrcExtent.width = 1U;
	capabilities->minSrcExtent.height = 1U;
	capabilities->maxSrcExtent.width = info->max_src_width;
	capabilities->maxSrcExtent.height = info->max_src_height;

	/* Anywhere inside the visible region. */
	capabilities->minDstPosition.x = 0;
	capabilities->minDstPosition.y = 0;
	capabilities->maxDstPosition.x = (int32_t)mode->visibleRegion.width - 1;
	capabilities->maxDstPosition.y = (int32_t)mode->visibleRegion.height - 1;
	capabilities->minDstExtent.width = 1U;
	capabilities->minDstExtent.height = 1U;
	capabilities->maxDstExtent.width = info->max_dst_width;
	capabilities->maxDstExtent.height = info->max_dst_height;

	/*
	 * A plane that scales NV12 pictures only does not scale an RGB
	 * swapchain, which then shows no more of its image than the output
	 * holds, at its own size (its source may be larger for NV12).
	 */
	if ((info->flags & GPU_DISPLAY_OVERLAY_SCALE_NV12_ONLY) != 0U) {
		if (capabilities->maxSrcExtent.width > mode->visibleRegion.width)
			capabilities->maxSrcExtent.width = mode->visibleRegion.width;
		if (capabilities->maxSrcExtent.height > mode->visibleRegion.height)
			capabilities->maxSrcExtent.height = mode->visibleRegion.height;
		if (capabilities->maxDstExtent.width > capabilities->maxSrcExtent.width)
			capabilities->maxDstExtent.width = capabilities->maxSrcExtent.width;
		if (capabilities->maxDstExtent.height > capabilities->maxSrcExtent.height)
			capabilities->maxDstExtent.height = capabilities->maxSrcExtent.height;
		return;
	}

	/* Without scaling up, the shown size is at most the largest source. */
	if ((info->flags & GPU_DISPLAY_OVERLAY_SCALE_UP) == 0U) {
		if (capabilities->maxDstExtent.width > info->max_src_width)
			capabilities->maxDstExtent.width = info->max_src_width;
		if (capabilities->maxDstExtent.height > info->max_src_height)
			capabilities->maxDstExtent.height = info->max_src_height;
	}
}

/*
 * Fills what a display record's chain asks for: the EDID
 * (VK_ZEDBSD_display_edid), when the instance enabled it; the records it
 * does not know are left as they are.
 */
static VkResult
wsi_display_chain(
	VkPhysicalDevice physical_handle,
	VkDisplayKHR display_handle,
	void *chain)
{
	struct VkPhysicalDevice_T *physical;
	struct vulkan_display *display;
	struct vulkan_wsi_output output;
	VkDisplayEdidPropertiesZEDBSD *edid;
	VkBaseOutStructure *record;
	VkResult error;

	/* The display, and whether its EDID may be asked for. */
	physical = vulkan_physical_device(physical_handle);
	display = vulkan_wsi_display(display_handle);
	if (physical == NULL || display == NULL)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Each record of the chain. */
	for (record = chain; record != NULL; record = record->pNext) {
		if (record->sType != VK_STRUCTURE_TYPE_DISPLAY_EDID_PROPERTIES_ZEDBSD)
			continue;

		/* No EDID unless the instance enabled the extension. */
		edid = (VkDisplayEdidPropertiesZEDBSD *)record;
		edid->edidSize = 0U;
		if ((physical->instance->enabled_extensions & VULKAN_INSTANCE_DISPLAY_EDID) == 0U)
			continue;

		/* The display's snapshot, whose generation the request names. */
		error = vulkan_wsi_display_snapshot(display, &output);
		if (error != VK_SUCCESS)
			continue;

		/* The bytes the driver keeps (none is not a failure). */
		vulkan_wsi_display_edid(physical, &output, edid->edid, sizeof(edid->edid), &edid->edidSize);
	}

	/* Succeeded: the chain filled. */
	return VK_SUCCESS;
}
