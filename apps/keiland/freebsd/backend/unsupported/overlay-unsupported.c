/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay plane where the backend offers none: Linux and FreeBSD.
 *
 * The compositor asks what the output's overlay plane can show and finds
 * no format, so it composes every video itself and never imports a buffer
 * for the plane.  The calls that follow the query answer that the feature
 * is not present, and the device has no event of a lost overlay.
 */

#include "userland/desktop/wayland/backend/keiland-backend-gpu.h"

#include <errno.h>
#include <string.h>

/*
 * Names no layout: there is no plane to read a picture.
 */
uint64_t
kl_backend_gpu_overlay_layout(
	const unsigned char *description,
	size_t size)
{
	/* No description is read. */
	(void)description;
	(void)size;
	return 0U;
}

/*
 * Reports that no colour is shown on a plane.
 */
int
kl_backend_gpu_overlay_colour(
	const unsigned char *description,
	size_t size)
{
	/* No description is read. */
	(void)description;
	(void)size;
	return 0;
}

/*
 * Reports an output that shows nothing on an overlay plane.
 */
VkResult
kl_backend_gpu_overlay_query(
	VkSwapchainKHR swapchain,
	struct kl_backend_gpu_overlay_caps *caps)
{
	/* No format, no stacking, no size. */
	(void)swapchain;
	memset(caps, 0, sizeof(*caps));

	/* There is no plane to ask. */
	return VK_ERROR_FEATURE_NOT_PRESENT;
}

/*
 * Reports that nothing was refused: no state is ever scheduled.
 */
VkResult
kl_backend_gpu_overlay_answer(
	VkSwapchainKHR swapchain)
{
	/* No state waits for a decision. */
	(void)swapchain;
	return VK_SUCCESS;
}

/*
 * Imports nothing: there is no plane to show a buffer on.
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
	/* Nothing is imported and nothing is kept. */
	(void)device;
	(void)swapchain;
	(void)fd;
	(void)description;
	(void)size;
	if (handle != NULL)
		*handle = 0U;
	return VK_ERROR_FEATURE_NOT_PRESENT;
}

/*
 * Lets go of nothing: no buffer was imported.
 */
void
kl_backend_gpu_overlay_destroy(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	/* No handle was ever given out. */
	(void)swapchain;
	(void)handle;
}

/*
 * Takes no state: there is no plane to show it on.
 */
VkResult
kl_backend_gpu_overlay_schedule(
	VkSwapchainKHR swapchain,
	const struct kl_backend_gpu_overlay_state *state)
{
	/* Nothing is taken. */
	(void)swapchain;
	(void)state;
	return VK_ERROR_FEATURE_NOT_PRESENT;
}

/*
 * Shows no state: there is no plane to show it on.
 */
VkResult
kl_backend_gpu_overlay_commit(
	VkSwapchainKHR swapchain,
	const struct kl_backend_gpu_overlay_state *state)
{
	/* Nothing is shown. */
	(void)swapchain;
	(void)state;
	return VK_ERROR_FEATURE_NOT_PRESENT;
}

/*
 * Says that no buffer is read by a plane.
 */
int
kl_backend_gpu_overlay_in_use(
	VkSwapchainKHR swapchain,
	uint64_t handle)
{
	/* No plane reads anything. */
	(void)swapchain;
	(void)handle;
	return 0;
}

/*
 * Gives no event: the device has none of a lost overlay.
 */
int
kl_backend_gpu_overlay_lost_event(
	VkDeviceEventTypeEXT *event)
{
	/* No event to register. */
	(void)event;
	return ENOTSUP;
}
