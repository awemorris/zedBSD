/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The overlay probe's direct run: the program owns the display through
 * VK_KHR_display (no compositor) and drives libvulkan's overlay paths with
 * real presents.
 *
 * The desktop is a slate frame of the panel's own size (the first display's
 * physical resolution: the primary must cover the whole output, so no size
 * is assumed) with a transparent 1280x720 hole at its center, a white
 * 4-pixel frame around it and a 50% white band in its lower part
 * (premultiplied BGRA), copied into each swapchain image.  The
 * cases: overlay states scheduled with a present (a commit naming the new
 * primary image), presents of the desktop alone that keep the overlay,
 * commits of the overlay alone, below and over the desktop, a picture
 * enlarged, a decoded picture in the layout the GPU gave it, hiding, a
 * shrink the output refuses (reported once, VK_ERROR_OUT_OF_DATE_KHR), and
 * an overlay the output takes off by itself (the device's overlay-lost
 * event signaled, reported once with VK_SUBOPTIMAL_KHR).  The output takes
 * the overlay off in a kernel built for the test when the backlight is
 * set to 1%.  Each case holds the screen for hold_ms.
 */

#include "probe.h"

#include "userland/tests/vkdemo/display.h"
#include "include/libc/vulkan/vulkan_zedbsd.h"

#include <uapi/gpu-display.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The hole the desktop leaves for the video, and where it lies. */
#define DIRECT_HOLE_W		1280U
#define DIRECT_HOLE_H		720U

/* How long an acquire and a fence wait at most, in nanoseconds. */
#define DIRECT_WAIT_NS		2000000000ULL

/* How often and how long a state the output cannot take at once is asked again, in milliseconds. */
#define DIRECT_RETRY_MS		2U
#define DIRECT_RETRY_LIMIT_MS	1000U

/* The longest the panel's power off may take with an overlay shown, in milliseconds (the overlay's frame wait alone is a second). */
#define DIRECT_POWER_OFF_MS	500LL

/* The backlight percentage at which a kernel built for the test takes the overlay off. */
#define DIRECT_LOST_PERCENT	1U

/*
 * The run's Vulkan objects: the instance and device, the queue, the
 * display's swapchain, one command buffer with its fence and semaphores,
 * and the host buffer holding the desktop frame.
 */
struct direct_state {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	struct vkdemo_display display;
	VkCommandPool pool;
	VkCommandBuffer command;
	VkFence fence;
	VkSemaphore acquired;
	VkSemaphore rendered;
	VkBuffer desktop;
	VkDeviceMemory desktop_memory;
	uint32_t hole_x;
	uint32_t hole_y;
	PFN_vkRegisterDeviceEventEXT register_event;
	PFN_vkDisplayPowerControlEXT power_control;
	VkDisplayKHR target;
};

static VkResult direct_open(struct direct_state *state);
static VkResult direct_desktop(struct direct_state *state);
static void direct_accepted(struct direct_state *state, const char *what);
static VkResult direct_commit(struct direct_state *state, const VkOverlayPresentZEDBSD *overlay);
static VkResult direct_panel(struct direct_state *state, VkDisplayKHR *target, uint32_t *width, uint32_t *height);
static void direct_close(struct direct_state *state);
static VkResult direct_present(struct direct_state *state, const VkOverlayPresentZEDBSD *overlay, VkResult *scheduled);
static void direct_state_of(struct direct_state *state, VkOverlayPresentZEDBSD *overlay, uint64_t handle, const struct gpu_image_descriptor *image, uint32_t src_w, uint32_t src_h, uint32_t dst_w, uint32_t dst_h, int below);
static uint64_t direct_import(struct direct_state *state, const struct probe_picture *picture, const char *what);
static void direct_cases(struct direct_state *state, uint64_t linear, uint64_t small, const struct probe_video *video, const uint64_t *decoded, unsigned hold_ms);
static void direct_lost(struct direct_state *state, uint64_t first, uint64_t second, const struct gpu_image_descriptor *image, unsigned hold_ms);
static void direct_power(struct direct_state *state, uint64_t handle, unsigned hold_ms);
static VkResult direct_power_set(struct direct_state *state, VkDisplayPowerStateEXT power_state, long long *milliseconds);

/*
 * Runs the direct cases on the first display.  video_path names a video
 * file whose first and tenth pictures the decoder gives (NULL: the
 * program's own pictures only).  Returns 0 when every check held.
 */
int
probe_direct_run(
	const char *video_path,
	unsigned hold_ms)
{
	struct direct_state state;
	struct probe_picture linear;
	struct probe_picture small;
	struct probe_video video;
	VkOverlayCapsZEDBSD caps;
	uint64_t linear_handle;
	uint64_t small_handle;
	uint64_t decoded[PROBE_DECODED_MAX];
	unsigned index;
	VkResult status;
	int error;

	/* The device and the display. */
	memset(&video, 0, sizeof(video));
	memset(decoded, 0, sizeof(decoded));
	status = direct_open(&state);
	probe_check(status == VK_SUCCESS, "direct: device, display and swapchain", (long long)status, (long long)state.display.image_count);
	if (status != VK_SUCCESS)
		return 1;

	/* The output's overlay. */
	memset(&caps, 0, sizeof(caps));
	status = vkQueryOverlayCapsZEDBSD(state.display.swapchain, &caps);
	probe_check(status == VK_SUCCESS && caps.supported != 0U && (caps.formats & GPU_DISPLAY_FORMAT_NV12) != 0U, "caps: an NV12 overlay", (long long)caps.supported, (long long)caps.formats);
	probe_check(caps.belowPrimary == VK_TRUE, "caps: below the primary", (long long)caps.belowPrimary, (long long)caps.maxDstWidth);

	/* The program's own pictures, imported for the overlay. */
	error = probe_linear_picture(DIRECT_HOLE_W, DIRECT_HOLE_H, &linear);
	probe_check(error == 0 && linear.image.tiling == GPU_IMAGE_LINEAR, "picture: linear 1280x720 exported", error, (long long)linear.image.tiling);
	error = probe_linear_picture(DIRECT_HOLE_W / 2U, DIRECT_HOLE_H / 2U, &small);
	probe_check(error == 0, "picture: linear 640x360 exported", error, (long long)small.image.stride);
	linear_handle = direct_import(&state, &linear, "import: linear 1280x720");
	small_handle = direct_import(&state, &small, "import: linear 640x360");

	/* The decoder's pictures, in the layout the GPU gave them. */
	if (video_path != NULL) {
		error = probe_video_open(video_path, PROBE_DECODED_MAX, &video);
		probe_check(error == 0, "decoder: two pictures with scanout capabilities", error, (long long)video.count);
		for (index = 0U; index < video.count; index++) {
			printf("OVERLAY decoded %u: %ux%u tiling 0x%x stride %u offset %llu CbCr %u x 64 parameter 0x%x usage 0x%x\n",
			       index,
			       video.pictures[index].image.width,
			       video.pictures[index].image.height,
			       video.pictures[index].image.tiling,
			       video.pictures[index].image.stride,
			       (unsigned long long)video.pictures[index].image.offset,
			       video.pictures[index].image.layout_parameter & GPU_IMAGE_NV12_UV_OFFSET_MASK,
			       video.pictures[index].image.layout_parameter,
			       video.pictures[index].image.usage);
			decoded[index] = direct_import(&state, &video.pictures[index], "import: decoded picture");
		}
	}

	/* The cases. */
	direct_cases(&state, linear_handle, small_handle, &video, decoded, hold_ms);

	/* The imports and pictures go, then the display. */
	vkDestroyOverlayBufferZEDBSD(state.display.swapchain, linear_handle);
	vkDestroyOverlayBufferZEDBSD(state.display.swapchain, small_handle);
	for (index = 0U; index < video.count; index++)
		vkDestroyOverlayBufferZEDBSD(state.display.swapchain, decoded[index]);
	probe_video_close(&video);
	probe_linear_free(&linear);
	probe_linear_free(&small);
	direct_close(&state);

	/* Reports the run. */
	if (probe_failures() != 0)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/*
 * Runs the cases: each shows a state and holds it, so that a kernel built
 * with the survey reads the planes.
 */
static void
direct_cases(
	struct direct_state *state,
	uint64_t linear,
	uint64_t small,
	const struct probe_video *video,
	const uint64_t *decoded,
	unsigned hold_ms)
{
	VkOverlayPresentZEDBSD overlay;
	VkResult scheduled;
	VkResult status;
	unsigned frame;
	int kept;

	/* The desktop alone, three frames. */
	for (frame = 0U; frame < 3U; frame++) {
		status = direct_present(state, NULL, &scheduled);
		probe_check(status == VK_SUCCESS, "present: the desktop alone", (long long)status, frame);
	}

	/* Below the desktop, 1:1 in the hole, with a present naming the new primary image. */
	direct_state_of(state, &overlay, linear, NULL, DIRECT_HOLE_W, DIRECT_HOLE_H, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "schedule: linear below, with the primary", (long long)status, (long long)scheduled);
	direct_accepted(state, "schedule: linear below, accepted by the present");
	probe_sleep_ms(hold_ms);

	/* Sixty presents of the desktop alone keep it. */
	kept = 1;
	for (frame = 0U; frame < 60U; frame++) {
		status = direct_present(state, NULL, &scheduled);
		if (status != VK_SUCCESS)
			kept = 0;
	}
	probe_check(kept, "present: sixty primaries alone keep the overlay", (long long)status, 60);
	probe_sleep_ms(hold_ms);

	/* Over the desktop, the overlay alone. */
	direct_state_of(state, &overlay, linear, NULL, DIRECT_HOLE_W, DIRECT_HOLE_H, DIRECT_HOLE_W, DIRECT_HOLE_H, 0);
	status = direct_commit(state, &overlay);
	probe_check(status == VK_SUCCESS, "commit: linear over, alone", (long long)status, 0);
	probe_sleep_ms(hold_ms);

	/* Below, enlarged twice, the overlay alone. */
	direct_state_of(state, &overlay, small, NULL, DIRECT_HOLE_W / 2U, DIRECT_HOLE_H / 2U, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	status = direct_commit(state, &overlay);
	probe_check(status == VK_SUCCESS, "commit: 640x360 below, enlarged", (long long)status, 0);
	probe_sleep_ms(hold_ms);

	/* The decoder's pictures: the first below with the primary, the tenth over it alone. */
	if (video->count == PROBE_DECODED_MAX) {
		direct_state_of(state, &overlay, decoded[0], &video->pictures[0].image, 0U, 0U, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
		status = direct_present(state, &overlay, &scheduled);
		probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "schedule: decoded below, with the primary", (long long)status, (long long)scheduled);
		direct_accepted(state, "schedule: decoded below, accepted by the present");
		probe_sleep_ms(hold_ms);
		direct_state_of(state, &overlay, decoded[1], &video->pictures[1].image, 0U, 0U, DIRECT_HOLE_W, DIRECT_HOLE_H, 0);
		status = direct_commit(state, &overlay);
		probe_check(status == VK_SUCCESS, "commit: decoded over, alone", (long long)status, 0);
		probe_sleep_ms(hold_ms);
	}

	/* Hidden, with a present. */
	memset(&overlay, 0, sizeof(overlay));
	overlay.shown = VK_FALSE;
	overlay.acquireFenceFd = -1;
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "schedule: hidden", (long long)status, (long long)scheduled);
	probe_sleep_ms(hold_ms);

	/* A shrink the output cannot carry: the present goes, the next shown state hears the refusal once. */
	direct_state_of(state, &overlay, linear, NULL, DIRECT_HOLE_W, DIRECT_HOLE_H, 428U, 242U, 1);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "schedule: a shrink, the primary goes", (long long)status, (long long)scheduled);
	direct_state_of(state, &overlay, linear, NULL, DIRECT_HOLE_W, DIRECT_HOLE_H, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_ERROR_OUT_OF_DATE_KHR, "schedule: the refusal reported (out of date)", (long long)status, (long long)scheduled);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "schedule: once, then shown again", (long long)status, (long long)scheduled);
	probe_sleep_ms(hold_ms);

	/* The panel's power off and on with the overlay shown after the shrink. */
	direct_power(state, linear, hold_ms);

	/* The output takes the overlay off by itself. */
	if (video->count == PROBE_DECODED_MAX)
		direct_lost(state, decoded[0], decoded[1], &video->pictures[0].image, hold_ms);
	else
		direct_lost(state, linear, small, NULL, hold_ms);

	/* Hidden at the end. */
	memset(&overlay, 0, sizeof(overlay));
	overlay.shown = VK_FALSE;
	overlay.acquireFenceFd = -1;
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS, "schedule: hidden at the end", (long long)status, (long long)scheduled);
}

/*
 * Powers the display off and on again with the overlay shown: the off must
 * not wait out the overlay's frame wait (a second), and after the on the
 * overlay is shown again.
 */
static void
direct_power(
	struct direct_state *state,
	uint64_t handle,
	unsigned hold_ms)
{
	VkOverlayPresentZEDBSD overlay;
	VkResult scheduled;
	VkResult status;
	long long milliseconds;

	/* The overlay shown. */
	direct_state_of(state, &overlay, handle, NULL, DIRECT_HOLE_W, DIRECT_HOLE_H, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "power: the overlay shown", (long long)status, (long long)scheduled);

	/* The power off, timed. */
	milliseconds = 0;
	status = direct_power_set(state, VK_DISPLAY_POWER_STATE_OFF_EXT, &milliseconds);
	probe_check(status == VK_SUCCESS, "power: off", (long long)status, milliseconds);
	probe_check(milliseconds < DIRECT_POWER_OFF_MS, "power: off within the bound", milliseconds, DIRECT_POWER_OFF_MS);
	probe_sleep_ms(hold_ms);

	/* The power on. */
	status = direct_power_set(state, VK_DISPLAY_POWER_STATE_ON_EXT, &milliseconds);
	probe_check(status == VK_SUCCESS, "power: on", (long long)status, milliseconds);
	probe_sleep_ms(hold_ms);

	/* The overlay shown again (a refusal the power off left is reported once). */
	status = direct_present(state, &overlay, &scheduled);
	if (status == VK_SUCCESS && scheduled != VK_SUCCESS)
		status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "power: the overlay shown again", (long long)status, (long long)scheduled);
	probe_sleep_ms(hold_ms);
}

/*
 * Sets the display's power and gives how long the call took.
 */
static VkResult
direct_power_set(
	struct direct_state *state,
	VkDisplayPowerStateEXT power_state,
	long long *milliseconds)
{
	VkDisplayPowerInfoEXT power;
	struct timespec begin;
	struct timespec end;
	VkResult status;

	/* Without the entry point there is nothing to power. */
	if (state->power_control == NULL)
		return VK_ERROR_EXTENSION_NOT_PRESENT;

	/* The request, timed. */
	memset(&power, 0, sizeof(power));
	power.sType = VK_STRUCTURE_TYPE_DISPLAY_POWER_INFO_EXT;
	power.powerState = power_state;
	(void)clock_gettime(CLOCK_MONOTONIC, &begin);
	status = state->power_control(state->device, state->target, &power);
	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	*milliseconds = ((long long)end.tv_sec - (long long)begin.tv_sec) * 1000LL + ((long long)end.tv_nsec - (long long)begin.tv_nsec) / 1000000LL;
	return status;
}

/*
 * The overlay the output takes off by itself: the device's overlay-lost
 * event is signaled, and the next state is taken and reports the loss
 * once (VK_SUBOPTIMAL_KHR), showing the overlay again.
 */
static void
direct_lost(
	struct direct_state *state,
	uint64_t first,
	uint64_t second,
	const struct gpu_image_descriptor *image,
	unsigned hold_ms)
{
	VkDeviceEventInfoEXT event;
	VkOverlayPresentZEDBSD overlay;
	VkFence lost;
	VkResult scheduled;
	VkResult status;
	VkResult waited;
	unsigned previous;
	int error;

	/* The overlay shown, and the event registered. */
	direct_state_of(state, &overlay, first, image, 0U, 0U, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	if (image == NULL)
		direct_state_of(state, &overlay, first, NULL, DIRECT_HOLE_W, DIRECT_HOLE_H, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "lost: the overlay shown", (long long)status, (long long)scheduled);
	memset(&event, 0, sizeof(event));
	event.sType = VK_STRUCTURE_TYPE_DEVICE_EVENT_INFO_EXT;
	event.deviceEvent = VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD;
	lost = VK_NULL_HANDLE;
	status = VK_ERROR_EXTENSION_NOT_PRESENT;
	if (state->register_event != NULL)
		status = state->register_event(state->device, &event, NULL, &lost);
	probe_check(status == VK_SUCCESS, "lost: the overlay-lost event registered", (long long)status, 0);
	if (status != VK_SUCCESS)
		return;
	waited = vkGetFenceStatus(state->device, lost);
	probe_check(waited == VK_NOT_READY, "lost: not signaled before", (long long)waited, 0);

	/* The test kernel takes the overlay off at 1% of backlight; the light comes back after. */
	previous = 0U;
	error = probe_backlight(DIRECT_LOST_PERCENT, &previous);
	probe_check(error == 0, "lost: backlight set to 1%", error, previous);
	waited = vkWaitForFences(state->device, 1U, &lost, VK_TRUE, DIRECT_WAIT_NS);
	probe_check(waited == VK_SUCCESS, "lost: the event signaled", (long long)waited, 0);
	if (error == 0)
		(void)probe_backlight(previous, &previous);
	probe_sleep_ms(hold_ms);

	/* The next state is taken and reports the loss once. */
	direct_state_of(state, &overlay, second, image, 0U, 0U, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	if (image == NULL)
		direct_state_of(state, &overlay, second, NULL, DIRECT_HOLE_W / 2U, DIRECT_HOLE_H / 2U, DIRECT_HOLE_W, DIRECT_HOLE_H, 1);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUBOPTIMAL_KHR, "lost: reported to the next schedule (suboptimal)", (long long)status, (long long)scheduled);
	status = direct_present(state, &overlay, &scheduled);
	probe_check(status == VK_SUCCESS && scheduled == VK_SUCCESS, "lost: once", (long long)status, (long long)scheduled);
	probe_sleep_ms(hold_ms);
	vkDestroyFence(state->device, lost, NULL);
}

/*
 * Fills an overlay state: a picture's src (its whole extent when src_w is
 * 0) shown at dst_w x dst_h in the hole's place, below the desktop or
 * over it.
 */
static void
direct_state_of(
	struct direct_state *state,
	VkOverlayPresentZEDBSD *overlay,
	uint64_t handle,
	const struct gpu_image_descriptor *image,
	uint32_t src_w,
	uint32_t src_h,
	uint32_t dst_w,
	uint32_t dst_h,
	int below)
{
	/* The picture's whole extent, unless a part was named. */
	if (src_w == 0U && image != NULL) {
		src_w = image->width & ~1U;
		src_h = image->height & ~1U;
	}

	/* The state. */
	memset(overlay, 0, sizeof(*overlay));
	overlay->bufferHandle = handle;
	overlay->shown = VK_TRUE;
	overlay->srcWidth = src_w;
	overlay->srcHeight = src_h;
	overlay->dstX = state->hole_x;
	overlay->dstY = state->hole_y;
	overlay->dstWidth = dst_w;
	overlay->dstHeight = dst_h;
	overlay->acquireFenceFd = -1;
	overlay->belowPrimary = VK_FALSE;
	if (below)
		overlay->belowPrimary = VK_TRUE;
}

/* Imports a picture's scanout capability for the overlay; 0 when refused. */
static uint64_t
direct_import(
	struct direct_state *state,
	const struct probe_picture *picture,
	const char *what)
{
	struct gpu_image_descriptor image;
	uint64_t handle;
	VkResult status;

	/* The description the kernel recorded. */
	handle = 0U;
	image = picture->image;
	status = VK_ERROR_INITIALIZATION_FAILED;
	if (picture->fd >= 0)
		status = vkImportOverlayBufferZEDBSD(state->device, state->display.swapchain, picture->fd, &image, &handle);
	probe_check(status == VK_SUCCESS && handle != 0U, what, (long long)status, (long long)image.tiling);

	/* Succeeded: the handle, or 0. */
	return handle;
}

/*
 * Presents the desktop frame: acquires an image, copies the frame into it
 * and presents it, with an overlay state scheduled right before the
 * present when one is given (scheduled gets its result).
 */
static VkResult
direct_present(
	struct direct_state *state,
	const VkOverlayPresentZEDBSD *overlay,
	VkResult *scheduled)
{
	VkCommandBufferBeginInfo begin;
	VkImageMemoryBarrier barrier;
	VkBufferImageCopy region;
	VkSubmitInfo submit;
	VkPresentInfoKHR present;
	VkPipelineStageFlags stage;
	uint32_t index;
	VkResult status;

	/* An image to draw. */
	*scheduled = VK_SUCCESS;
	status = vkAcquireNextImageKHR(state->device, state->display.swapchain, DIRECT_WAIT_NS, state->acquired, VK_NULL_HANDLE, &index);
	if (status != VK_SUCCESS && status != VK_SUBOPTIMAL_KHR)
		return status;

	/* The frame copied into it, then made presentable. */
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	status = vkBeginCommandBuffer(state->command, &begin);
	if (status != VK_SUCCESS)
		return status;
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = 0U;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = state->display.images[index];
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(state->command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	memset(&region, 0, sizeof(region));
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1U;
	region.imageExtent.width = state->display.width;
	region.imageExtent.height = state->display.height;
	region.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(state->command, state->desktop, state->display.images[index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &region);
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	vkCmdPipelineBarrier(state->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0U, 0U, NULL, 0U, NULL, 1U, &barrier);
	status = vkEndCommandBuffer(state->command);
	if (status != VK_SUCCESS)
		return status;

	/* Submitted after the acquire, signalling the present's semaphore, and waited for. */
	stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1U;
	submit.pWaitSemaphores = &state->acquired;
	submit.pWaitDstStageMask = &stage;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &state->command;
	submit.signalSemaphoreCount = 1U;
	submit.pSignalSemaphores = &state->rendered;
	status = vkQueueSubmit(state->queue, 1U, &submit, state->fence);
	if (status != VK_SUCCESS)
		return status;
	status = vkWaitForFences(state->device, 1U, &state->fence, VK_TRUE, DIRECT_WAIT_NS);
	if (status != VK_SUCCESS)
		return status;
	status = vkResetFences(state->device, 1U, &state->fence);
	if (status != VK_SUCCESS)
		return status;

	/* The overlay state goes with this present. */
	if (overlay != NULL)
		*scheduled = vkScheduleOverlayZEDBSD(state->display.swapchain, overlay);

	/* The present. */
	memset(&present, 0, sizeof(present));
	present.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	present.waitSemaphoreCount = 1U;
	present.pWaitSemaphores = &state->rendered;
	present.swapchainCount = 1U;
	present.pSwapchains = &state->display.swapchain;
	present.pImageIndices = &index;
	status = vkQueuePresentKHR(state->queue, &present);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: the frame is presented. */
	return VK_SUCCESS;
}

/*
 * Opens the instance, the first physical device's graphics queue, the
 * first display at its physical resolution and its swapchain (copied into, presented),
 * the command buffer, its fence and semaphores, and the desktop frame.
 */
static VkResult
direct_open(
	struct direct_state *state)
{
	static const char *const instance_names[] = {
		VK_KHR_SURFACE_EXTENSION_NAME,
		VK_KHR_DISPLAY_EXTENSION_NAME,
		VK_EXT_DISPLAY_SURFACE_COUNTER_EXTENSION_NAME
	};
	static const char *const device_names[] = {
		VK_KHR_SWAPCHAIN_EXTENSION_NAME,
		VK_EXT_DISPLAY_CONTROL_EXTENSION_NAME
	};
	VkExtensionProperties extensions[64];
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo device;
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkFenceCreateInfo fence;
	VkSemaphoreCreateInfo semaphore;
	VkQueueFamilyProperties families[8];
	PFN_vkVoidFunction address;
	VkDisplayKHR target;
	float priority;
	uint32_t panel_width;
	uint32_t panel_height;
	uint32_t count;
	uint32_t index;
	uint32_t instance_count;
	uint32_t device_count;
	int match;
	VkResult status;

	/* The surface counters the display control depends on, when offered. */
	memset(state, 0, sizeof(*state));
	instance_count = 2U;
	count = sizeof(extensions) / sizeof(extensions[0]);
	status = vkEnumerateInstanceExtensionProperties(NULL, &count, extensions);
	if (status != VK_SUCCESS && status != VK_INCOMPLETE)
		return status;
	for (index = 0U; index < count; index++) {
		match = strcmp(extensions[index].extensionName, VK_EXT_DISPLAY_SURFACE_COUNTER_EXTENSION_NAME);
		if (match == 0)
			instance_count = 3U;
	}

	/* The instance with direct displays. */
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = "overlay-probe";
	application.apiVersion = VK_API_VERSION_1_1;
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	instance.enabledExtensionCount = instance_count;
	instance.ppEnabledExtensionNames = instance_names;
	status = vkCreateInstance(&instance, NULL, &state->instance);
	if (status != VK_SUCCESS)
		return status;

	/* The first physical device. */
	count = 1U;
	status = vkEnumeratePhysicalDevices(state->instance, &count, &state->physical);
	if (status != VK_SUCCESS && status != VK_INCOMPLETE)
		return status;
	if (count == 0U)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Its first graphics queue family. */
	count = 8U;
	vkGetPhysicalDeviceQueueFamilyProperties(state->physical, &count, families);
	for (index = 0U; index < count; index++) {
		if ((families[index].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0U)
			break;
	}
	if (index == count)
		return VK_ERROR_INITIALIZATION_FAILED;
	state->family = index;

	/* The display control, when offered with the surface counters. */
	device_count = 1U;
	count = sizeof(extensions) / sizeof(extensions[0]);
	status = vkEnumerateDeviceExtensionProperties(state->physical, NULL, &count, extensions);
	if (status != VK_SUCCESS && status != VK_INCOMPLETE)
		return status;
	for (index = 0U; index < count; index++) {
		match = strcmp(extensions[index].extensionName, VK_EXT_DISPLAY_CONTROL_EXTENSION_NAME);
		if (match == 0 && instance_count == 3U)
			device_count = 2U;
	}
	printf("OVERLAY extensions surface-counter=%u display-control=%u\n", instance_count - 2U, device_count - 1U);

	/* The device with the swapchain and the display control. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = state->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	memset(&device, 0, sizeof(device));
	device.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	device.queueCreateInfoCount = 1U;
	device.pQueueCreateInfos = &queue;
	device.enabledExtensionCount = device_count;
	device.ppEnabledExtensionNames = device_names;
	status = vkCreateDevice(state->physical, &device, NULL, &state->device);
	if (status != VK_SUCCESS)
		return status;
	vkGetDeviceQueue(state->device, state->family, 0U, &state->queue);
	address = vkGetDeviceProcAddr(state->device, "vkRegisterDeviceEventEXT");
	memcpy(&state->register_event, &address, sizeof(address));
	address = vkGetDeviceProcAddr(state->device, "vkDisplayPowerControlEXT");
	memcpy(&state->power_control, &address, sizeof(address));

	/* The display and its swapchain, copied into. */
	status = direct_panel(state, &target, &panel_width, &panel_height);
	if (status != VK_SUCCESS)
		return status;
	state->target = target;
	status = vkdemo_display_open_on(state->instance, state->physical, target, panel_width, panel_height, &state->display);
	if (status != VK_SUCCESS)
		return status;
	status = vkdemo_display_create_swapchain_usage(state->physical, state->device, state->family, &state->display, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
	if (status != VK_SUCCESS)
		return status;
	state->hole_x = (state->display.width - DIRECT_HOLE_W) / 2U;
	state->hole_y = (state->display.height - DIRECT_HOLE_H) / 2U;

	/* The command buffer, its fence and the two semaphores. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = state->family;
	status = vkCreateCommandPool(state->device, &pool, NULL, &state->pool);
	if (status != VK_SUCCESS)
		return status;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	allocate.commandPool = state->pool;
	allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	allocate.commandBufferCount = 1U;
	status = vkAllocateCommandBuffers(state->device, &allocate, &state->command);
	if (status != VK_SUCCESS)
		return status;
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	status = vkCreateFence(state->device, &fence, NULL, &state->fence);
	if (status != VK_SUCCESS)
		return status;
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	status = vkCreateSemaphore(state->device, &semaphore, NULL, &state->acquired);
	if (status != VK_SUCCESS)
		return status;
	status = vkCreateSemaphore(state->device, &semaphore, NULL, &state->rendered);
	if (status != VK_SUCCESS)
		return status;

	/* The desktop frame. */
	status = direct_desktop(state);
	if (status != VK_SUCCESS)
		return status;

	/* Succeeded: everything a present needs. */
	return VK_SUCCESS;
}

/*
 * Finds the display the run owns and the size the output shows: the first
 * display that takes an unrotated plane, at its physical resolution (the
 * panel's own size).  The primary must cover the whole output, so the
 * swapchain's size is the panel's and never an assumed one.  Fails when
 * the panel cannot hold the video's hole.
 */
static VkResult
direct_panel(
	struct direct_state *state,
	VkDisplayKHR *target,
	uint32_t *width,
	uint32_t *height)
{
	VkDisplayPropertiesKHR properties[8];
	uint32_t count;
	uint32_t index;
	VkResult status;

	/* The advertised displays (a longer list than the array is not an error). */
	count = sizeof(properties) / sizeof(properties[0]);
	status = vkGetPhysicalDeviceDisplayPropertiesKHR(state->physical, &count, properties);
	if (status != VK_SUCCESS && status != VK_INCOMPLETE)
		return status;

	/* The first display that shows an unrotated image. */
	for (index = 0U; index < count; index++) {
		if ((properties[index].supportedTransforms & VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR) != 0U)
			break;
	}
	if (index == count)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Its size, which must hold the hole. */
	*target = properties[index].display;
	*width = properties[index].physicalResolution.width;
	*height = properties[index].physicalResolution.height;
	printf("OVERLAY panel %ux%u\n", *width, *height);
	if (*width < DIRECT_HOLE_W || *height < DIRECT_HOLE_H)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* Succeeded: the display and its size. */
	return VK_SUCCESS;
}

/*
 * Asks what the output decided about the state the last present carried,
 * again while it is not decided yet.  Expects VK_SUCCESS, so that a refusal
 * is an NG of this case rather than the next one's.
 */
static void
direct_accepted(
	struct direct_state *state,
	const char *what)
{
	VkOverlayCapsZEDBSD caps;
	unsigned waited;
	VkResult status;

	/* The capability query reports the decision. */
	waited = 0U;
	for (;;) {
		memset(&caps, 0, sizeof(caps));
		status = vkQueryOverlayCapsZEDBSD(state->display.swapchain, &caps);
		if (status != VK_NOT_READY || waited >= DIRECT_RETRY_LIMIT_MS)
			break;
		probe_sleep_ms(DIRECT_RETRY_MS);
		waited += DIRECT_RETRY_MS;
	}
	probe_check(status == VK_SUCCESS, what, (long long)status, waited);
}

/*
 * Commits an overlay state alone, again while the output cannot take it at
 * once (an earlier state not presented or not on the screen yet).
 */
static VkResult
direct_commit(
	struct direct_state *state,
	const VkOverlayPresentZEDBSD *overlay)
{
	unsigned waited;
	VkResult status;

	/* The same state until the output takes or refuses it. */
	waited = 0U;
	for (;;) {
		status = vkCommitOverlayZEDBSD(state->display.swapchain, overlay);
		if (status != VK_NOT_READY || waited >= DIRECT_RETRY_LIMIT_MS)
			break;
		probe_sleep_ms(DIRECT_RETRY_MS);
		waited += DIRECT_RETRY_MS;
	}

	/* Gives the last answer. */
	return status;
}

/*
 * Makes the desktop frame in a host-visible buffer: the slate, the hole
 * (transparent), its white frame and its 50% band, premultiplied BGRA.
 */
static VkResult
direct_desktop(
	struct direct_state *state)
{
	VkBufferCreateInfo create;
	VkMemoryRequirements requirements;
	VkPhysicalDeviceMemoryProperties memory;
	VkMemoryAllocateInfo allocate;
	VkMemoryPropertyFlags wanted;
	uint32_t *pixels;
	void *mapped;
	uint32_t width;
	uint32_t height;
	uint32_t x;
	uint32_t y;
	uint32_t type;
	uint32_t value;
	int in_hole;
	int in_frame;
	VkResult status;

	/* The buffer of one frame. */
	width = state->display.width;
	height = state->display.height;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	create.size = (VkDeviceSize)width * height * 4U;
	create.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	create.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	status = vkCreateBuffer(state->device, &create, NULL, &state->desktop);
	if (status != VK_SUCCESS)
		return status;

	/* Host-visible, coherent memory for it. */
	vkGetBufferMemoryRequirements(state->device, state->desktop, &requirements);
	vkGetPhysicalDeviceMemoryProperties(state->physical, &memory);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (type = 0U; type < memory.memoryTypeCount; type++) {
		if ((requirements.memoryTypeBits & (1U << type)) != 0U &&
		    (memory.memoryTypes[type].propertyFlags & wanted) == wanted)
			break;
	}
	if (type == memory.memoryTypeCount)
		return VK_ERROR_FEATURE_NOT_PRESENT;
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	status = vkAllocateMemory(state->device, &allocate, NULL, &state->desktop_memory);
	if (status != VK_SUCCESS)
		return status;
	status = vkBindBufferMemory(state->device, state->desktop, state->desktop_memory, 0U);
	if (status != VK_SUCCESS)
		return status;
	status = vkMapMemory(state->device, state->desktop_memory, 0U, VK_WHOLE_SIZE, 0U, &mapped);
	if (status != VK_SUCCESS)
		return status;

	/* The frame, row by row. */
	pixels = mapped;
	for (y = 0U; y < height; y++) {
		for (x = 0U; x < width; x++) {
			in_hole = 0;
			if (x >= state->hole_x && x < state->hole_x + DIRECT_HOLE_W && y >= state->hole_y && y < state->hole_y + DIRECT_HOLE_H)
				in_hole = 1;
			in_frame = 0;
			if (x + 4U >= state->hole_x && x < state->hole_x + DIRECT_HOLE_W + 4U && y + 4U >= state->hole_y && y < state->hole_y + DIRECT_HOLE_H + 4U)
				in_frame = 1;
			value = 0xff303848U;
			if (in_frame)
				value = 0xffffffffU;
			if (in_hole) {
				value = 0x00000000U;
				if (y >= state->hole_y + 600U && y < state->hole_y + 640U)
					value = 0x80808080U;
			}
			pixels[(size_t)y * width + x] = value;
		}
	}
	vkUnmapMemory(state->device, state->desktop_memory);

	/* Succeeded: the frame the presents copy. */
	return VK_SUCCESS;
}

/* Lets every object of the run go, after the device is idle. */
static void
direct_close(
	struct direct_state *state)
{
	/* Nothing runs any more. */
	if (state->device == VK_NULL_HANDLE)
		return;
	(void)vkDeviceWaitIdle(state->device);

	/* The objects, then the display, the device and the instance. */
	vkDestroyBuffer(state->device, state->desktop, NULL);
	vkFreeMemory(state->device, state->desktop_memory, NULL);
	vkDestroySemaphore(state->device, state->acquired, NULL);
	vkDestroySemaphore(state->device, state->rendered, NULL);
	vkDestroyFence(state->device, state->fence, NULL);
	vkDestroyCommandPool(state->device, state->pool, NULL);
	vkdemo_display_close(state->instance, state->device, &state->display);
	vkDestroyDevice(state->device, NULL);
	vkDestroyInstance(state->instance, NULL);
}
