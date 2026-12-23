/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane on zedBSD (libkeiland-backend's GPU buffers,
 * keiland-backend-gpu.h).
 *
 * The compositor routes an unoccluded video to the display controller's
 * overlay plane next to the primary swapchain.  The plane is zedBSD's own
 * Vulkan extension (VK_ZEDBSD_display_overlay, vulkan_zedbsd.h) and its
 * buffers are described by the kernel's struct gpu_image_descriptor; both
 * are read only here, so that the compositor's source is the same on every
 * operating system and names neither.  Linux and FreeBSD answer the same
 * calls with "no overlay" (backend/unsupported/overlay-unsupported.c).
 *
 * Each call wraps the extension's call of the same meaning and changes
 * nothing else: the compositor's log lines and its handling of the
 * extension's results are the compositor's own.
 */

#include "userland/desktop/wayland/backend/zedbsd/gpu-zedbsd.h"

#include <uapi/gpu.h>
#include <uapi/gpu-display.h>

#include <errno.h>
#include <string.h>

_Static_assert(KL_BACKEND_GPU_OVERLAY_FORMAT_NV12 == GPU_DISPLAY_FORMAT_NV12, "the overlay's NV12 bit is the display's");
_Static_assert(sizeof(struct gpu_image_descriptor) <= KL_BACKEND_GPU_SCANOUT_MAX, "a description fits the compositor's scanout record");

static void overlay_present_make(const struct kl_backend_gpu_overlay_state *state, VkOverlayPresentZEDBSD *present);

/*
 * Tells whether a buffer's description is one the overlay can show.
 *
 * It is when the description has the kernel's size and names NV12, the
 * only picture format the overlay takes.
 */
int
kwl_overlay_scanout_nv12(
	const unsigned char *bytes,
	size_t size)
{
	struct gpu_image_descriptor description;

	/* A description of another size is not the kernel's. */
	if (bytes == NULL || size != sizeof(description))
		return 0;

	/* The bytes are not aligned for the structure; read a copy. */
	memcpy(&description, bytes, sizeof(description));
	if (description.format != GPU_PIXEL_NV12)
		return 0;

	/* An NV12 picture. */
	return 1;
}

/*
 * Names a picture's layout and colour: its tiling and the layout's
 * parameter (NV12's chroma offset, colour space and range).  0 for a
 * description that is not the kernel's.
 */
uint64_t
kl_backend_gpu_overlay_layout(
	const unsigned char *description,
	size_t size)
{
	struct gpu_image_descriptor image;

	/* A description of another size is not the kernel's. */
	if (description == NULL || size != sizeof(image))
		return 0U;

	/* The bytes are not aligned for the structure; read a copy. */
	memcpy(&image, description, sizeof(image));

	/* Succeeded: the layout. */
	return ((uint64_t)image.tiling << 32) | (uint64_t)image.layout_parameter;
}

/*
 * Tells whether the plane shows a picture's colour as the compositor's
 * shader does: BT.709 limited, which is also what a picture that names no
 * colour space is shown as.
 */
int
kl_backend_gpu_overlay_colour(
	const unsigned char *description,
	size_t size)
{
	struct gpu_image_descriptor image;
	uint32_t colorspace;

	/* A description of another size is not the kernel's. */
	if (description == NULL || size != sizeof(image))
		return 0;

	/* The bytes are not aligned for the structure; read a copy. */
	memcpy(&image, description, sizeof(image));
	if ((image.layout_parameter & GPU_IMAGE_NV12_FULL_RANGE) != 0U)
		return 0;

	/* 0 names no colour space in the description (and BT.601 in the kernel's numbers), shown as BT.709. */
	colorspace = (image.layout_parameter & GPU_IMAGE_NV12_COLORSPACE_MASK) >> GPU_IMAGE_NV12_COLORSPACE_SHIFT;
	if (colorspace != 0U && colorspace != GPU_IMAGE_NV12_BT709)
		return 0;

	/* Succeeded: the same colour. */
	return 1;
}

/*
 * Reports what the swapchain's output can show on its overlay plane.
 */
VkResult
kl_backend_gpu_overlay_query(
	VkSwapchainKHR swapchain,
	struct kl_backend_gpu_overlay_caps *caps)
{
	VkOverlayCapsZEDBSD found;
	VkResult result;

	/* Nothing is shown until the extension says so. */
	memset(caps, 0, sizeof(*caps));
	memset(&found, 0, sizeof(found));
	result = vkQueryOverlayCapsZEDBSD(swapchain, &found);
	if (result != VK_SUCCESS)
		return result;

	/* An output without an overlay plane shows no format. */
	if (found.supported == 0U)
		return VK_SUCCESS;

	/* What the plane takes. */
	caps->formats = found.formats;
	if (found.belowPrimary != VK_FALSE)
		caps->flags |= KL_BACKEND_GPU_OVERLAY_BELOW;
	caps->max_src_width = found.maxSrcWidth;
	caps->max_src_height = found.maxSrcHeight;
	caps->max_dst_width = found.maxDstWidth;
	caps->max_dst_height = found.maxDstHeight;

	/* Succeeded. */
	return VK_SUCCESS;
}

/*
 * Tells whether the states scheduled so far were taken or refused.
 */
VkResult
kl_backend_gpu_overlay_answer(
	VkSwapchainKHR swapchain)
{
	VkOverlayCapsZEDBSD found;
	VkResult result;

	/* The capability query reports the decisions; what it found is not needed. */
	memset(&found, 0, sizeof(found));
	result = vkQueryOverlayCapsZEDBSD(swapchain, &found);
	if (result != VK_SUCCESS)
		return result;

	/* Succeeded: every scheduled state was taken. */
	return VK_SUCCESS;
}

/*
 * Imports a buffer's descriptor and its kernel description for the plane.
 */
VkResult
kl_backend_gpu_overlay_import(
	VkDevice device,
	VkSwapchainKHR swapchain,
	int fd,
	const unsigned char *description,
	size_t size,
	uint64_t *handle)
{
	struct gpu_image_descriptor aligned;

	/* Only the kernel's own description is imported. */
	if (description == NULL || size != sizeof(aligned))
		return VK_ERROR_FORMAT_NOT_SUPPORTED;

	/* The bytes are not aligned for the structure; hand over a copy. */
	memcpy(&aligned, description, sizeof(aligned));
	return vkImportOverlayBufferZEDBSD(device, swapchain, fd, &aligned, handle);
}

/*
 * Lets go of an imported buffer.
 */
void
kl_backend_gpu_overlay_destroy(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	/* The extension frees the handle. */
	vkDestroyOverlayBufferZEDBSD(swapchain, handle);
}

/*
 * Takes an overlay state to be shown with the next present.
 */
VkResult
kl_backend_gpu_overlay_schedule(
	VkSwapchainKHR swapchain,
	const struct kl_backend_gpu_overlay_state *state)
{
	VkOverlayPresentZEDBSD present;

	/* The state in the extension's own form. */
	overlay_present_make(state, &present);
	return vkScheduleOverlayZEDBSD(swapchain, &present);
}

/*
 * Shows an overlay state at once.
 */
VkResult
kl_backend_gpu_overlay_commit(
	VkSwapchainKHR swapchain,
	const struct kl_backend_gpu_overlay_state *state)
{
	VkOverlayPresentZEDBSD present;

	/* The state in the extension's own form. */
	overlay_present_make(state, &present);
	return vkCommitOverlayZEDBSD(swapchain, &present);
}

/*
 * Tells whether the plane still reads an imported buffer.
 */
int
kl_backend_gpu_overlay_in_use(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	/* Still read. */
	if (vkOverlayBufferInUseZEDBSD(swapchain, handle) != VK_FALSE)
		return 1;

	/* Free to go. */
	return 0;
}

/*
 * Gives the device event of an overlay the output took off by itself.
 */
int
kl_backend_gpu_overlay_lost_event(
	VkDeviceEventTypeEXT *event)
{
	/* The event needs somewhere to go. */
	if (event == NULL)
		return EINVAL;

	/* zedBSD's own event of VK_EXT_display_control. */
	*event = VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD;
	return 0;
}

/* Copies an overlay state into the extension's structure, field by field. */
static void
overlay_present_make(
	const struct kl_backend_gpu_overlay_state *state,
	VkOverlayPresentZEDBSD *present)
{
	memset(present, 0, sizeof(*present));

	/* The buffer shown, and whether it is shown at all. */
	present->bufferHandle = state->handle;
	present->shown = (state->shown != 0U) ? VK_TRUE : VK_FALSE;

	/* The part of the picture taken. */
	present->srcX = state->src_x;
	present->srcY = state->src_y;
	present->srcWidth = state->src_width;
	present->srcHeight = state->src_height;

	/* Where it goes on the output. */
	present->dstX = state->dst_x;
	present->dstY = state->dst_y;
	present->dstWidth = state->dst_width;
	present->dstHeight = state->dst_height;

	/* The fence of the picture's writes, and the stacking. */
	present->acquireFenceFd = state->acquire_fence_fd;
	present->belowPrimary = (state->below_primary != 0U) ? VK_TRUE : VK_FALSE;
}
