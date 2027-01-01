/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The presenter: the window's swapchain and the synchronization of its
 * frames, with standard Vulkan WSI on the window's surface (libkeiland's).
 * The view draws the page: the presenter lends it the device, and each frame
 * it acquires an image, has the view record the drawing of its latest
 * committed frame into the frame's command buffer (browser_view_render),
 * submits it and presents the image.
 *
 * The window's thread makes the objects (the surface is libkeiland's,
 * made on the window's thread) and destroys them; in between only the
 * drawing thread (render.c) uses them: the device, its queue and the
 * swapchain are never shared between threads.
 *
 * The same way of opening the device and the swapchain as files' presenter,
 * but where the file manager copies a CPU canvas onto the image, the browser
 * draws its display list there.
 */

#include "shell/internal.h"
#include "../../libbrowser/base/os-error.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* How long the last frame's work may take on the GPU, in nanoseconds. */
#define PRESENT_TIMEOUT		10000000000ULL

/* How long an acquire waits for the compositor to give an image back before the drawing thread looks at its stop again, in nanoseconds. */
#define PRESENT_ACQUIRE_TIMEOUT	100000000ULL

/* The most swapchain images the presenter takes. */
#define PRESENT_IMAGES_MAX	8U

/* The most instance extensions the presenter names: the window's, the three of the present fences and the two of shared images. */
#define PRESENT_EXTENSIONS_MAX	32U


static void present_fail_parse(struct shell_present *present);
static VkResult present_view_error(struct shell_present *present, struct browser_view *view, int status, const char *operation);
static VkResult present_device(struct shell_present *present);
static VkResult present_swapchain(struct shell_present *present, uint32_t width, uint32_t height, VkSwapchainKHR old);
static VkResult present_targets(struct shell_present *present);
static void present_targets_free(struct shell_present *present);
static VkResult present_commands(struct shell_present *present);
static VkResult present_wait(struct shell_present *present);
static void present_copy_between(struct shell_present *present);
static VkResult present_pictures(struct shell_present *present, const struct shell_overlay *strip, const struct shell_overlay *bar,
    const struct shell_overlay *overlay, VkImage image);
static VkResult present_copy_fill(struct shell_present *present, struct shell_present_copy *copy, const struct shell_overlay *picture,
    const struct kl_rect *place);
static void present_copy_record(struct shell_present *present, const struct shell_present_copy *copy, const struct kl_rect *place, VkImage image);
static VkResult present_copy_fit(struct shell_present *present, struct shell_present_copy *copy, VkDeviceSize size);
static void present_copy_free(struct shell_present *present, struct shell_present_copy *copy);
static int present_instance_extensions(const char *const *base, uint32_t base_count, const char **names, uint32_t *count);
static int present_device_fences(struct shell_present *present);
static int present_share_extensions(const char *const *base, uint32_t base_count, const char **names, uint32_t *count);
static int present_device_share(struct shell_present *present);
static void present_fences_free(struct shell_present *present);
static void present_fences_clear(struct shell_present *present);

/*
 * Makes the Vulkan objects of the window: the instance and surface, the
 * device (lent to the view, which draws with it), the swapchain, and the
 * frame's command buffer.
 */
VkResult
shell_present_open(
	struct shell_present *present,
	struct shell_window *window,
	struct browser_view *view,
	int fences)
{
	VkApplicationInfo application;
	VkInstanceCreateInfo instance;
	VkSemaphoreCreateInfo semaphore;
	struct browser_gpu gpu;
	const char *const *extensions;
	const char *names[PRESENT_EXTENSIONS_MAX];
	uint32_t extension_count;
	uint32_t name_count;
	const char *asked;
	VkResult error;
	int failed;
	int named;
	int status;

	/* Nothing is owned yet. */
	memset(present, 0, sizeof(*present));
	present_fail_parse(present);

	/* The measuring of each frame's wait, when asked for. */
	asked = getenv("BROWSER_GPU_PROFILE");
	if (asked != NULL && asked[0] != '\0')
		present->profile = 1;

	/* The instance, with the surface extensions the window needs. */
	failed = kl_window_vulkan_extensions(&extensions, &extension_count);
	if (failed != 0) {
		present->operation = "kl_window_vulkan_extensions";
		return VK_ERROR_INITIALIZATION_FAILED;
	}
	memset(&application, 0, sizeof(application));
	application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
	application.pApplicationName = SHELL_PRODUCT_NAME;
	application.apiVersion = VK_API_VERSION_1_0;

	/* The extensions of the present fences are named too when the program wants them and the instance has all three. */
	name_count = 0U;
	if (fences && present_instance_extensions(extensions, extension_count, names, &name_count)) {
		extensions = names;
		extension_count = name_count;
		present->fences_ok = 1;
	}

	/* The extensions that read images of other devices are named too where the instance has them. */
	named = present_share_extensions(extensions, extension_count, names, &name_count);
	if (named) {
		extensions = names;
		extension_count = name_count;
		present->share_instance = 1;
	}
	memset(&instance, 0, sizeof(instance));
	instance.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
	instance.pApplicationInfo = &application;
	instance.enabledExtensionCount = extension_count;
	instance.ppEnabledExtensionNames = extensions;
	present->operation = "vkCreateInstance";
	error = vkCreateInstance(&instance, NULL, &present->instance);
	if (error != VK_SUCCESS)
		return error;

	/* The window's surface (libkeiland's). */
	present->operation = "kl_window_vulkan_surface";
	failed = kl_window_vulkan_surface(window->kui, present->instance, &present->surface);
	if (failed != 0)
		return VK_ERROR_INITIALIZATION_FAILED;

	/* A device with a queue that draws and presents to the surface. */
	error = present_device(present);
	if (error != VK_SUCCESS)
		return error;

	/* The swapchain at the window's size. */
	error = present_swapchain(present, window->width, window->height, VK_NULL_HANDLE);
	if (error != VK_SUCCESS)
		return error;

	/* A view and a present semaphore for each swapchain image. */
	error = present_targets(present);
	if (error != VK_SUCCESS)
		return error;

	/* The command buffer each frame is recorded into, and its fence. */
	error = present_commands(present);
	if (error != VK_SUCCESS)
		return error;

	/* The semaphore the acquire signals. */
	memset(&semaphore, 0, sizeof(semaphore));
	semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
	present->operation = "vkCreateSemaphore";
	error = vkCreateSemaphore(present->device, &semaphore, NULL, &present->acquired);
	if (error != VK_SUCCESS)
		return error;

	/* The view draws with the device from now on. */
	gpu.instance = present->instance;
	gpu.physical = present->physical;
	gpu.device = present->device;
	gpu.queue_family = present->family;
	gpu.flags = 0U;
	if (present->shared_images)
		gpu.flags |= BROWSER_GPU_SHARED_IMAGES;
	browser_view_set_gpu(view, &gpu);

	/* The view's renderer for the swapchain's images, made before the first frame (a GPU that cannot draw is known now, and the window is drawn with the CPU instead). */
	status = browser_view_prepare_gpu(view, present->format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	if (status != 0) {
		error = present_view_error(present, view, status, "browser_view_prepare_gpu");
		return error;
	}

	/* Succeeded: pages can be shown. */
	return VK_SUCCESS;
}

/*
 * Takes the device back from a view that is no longer shown (its drawing
 * thread stopped): once nothing runs, the view's framebuffers over the
 * swapchain's images and its renderer go.  The swapchain stays for the view
 * shown next.
 */
void
shell_present_detach(
	struct shell_present *present,
	struct browser_view *view)
{
	/* A presenter that never got a device lent nothing. */
	if (present->device == VK_NULL_HANDLE)
		return;

	/* Nothing may still use what the view made. */
	(void)vkDeviceWaitIdle(present->device);
	present->in_flight = 0;

	/* The view's framebuffers and renderer. */
	browser_view_release_targets(view);
	browser_view_set_gpu(view, NULL);
}

/*
 * Lends the device to a view that is shown from now on, and makes its
 * renderer for the swapchain's images (as shell_present_open does for the
 * first).
 */
VkResult
shell_present_attach(
	struct shell_present *present,
	struct browser_view *view)
{
	struct browser_gpu gpu;
	VkResult error;
	int status;

	/* The view draws with the device from now on. */
	gpu.instance = present->instance;
	gpu.physical = present->physical;
	gpu.device = present->device;
	gpu.queue_family = present->family;
	gpu.flags = 0U;
	if (present->shared_images)
		gpu.flags |= BROWSER_GPU_SHARED_IMAGES;
	browser_view_set_gpu(view, &gpu);

	/* Its renderer, made before the first frame. */
	status = browser_view_prepare_gpu(view, present->format, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
	if (status != 0) {
		error = present_view_error(present, view, status, "browser_view_prepare_gpu");
		return error;
	}

	/* Succeeded: the view can be drawn. */
	return VK_SUCCESS;
}

/*
 * Whether a result says the memory ran out (the device's, the host's or
 * the pool's): a swapchain that could not be made for that is made again
 * later, once memory is back, and the window is not given up for it.
 */
int
shell_present_memory_error(
	VkResult result)
{
	/* The memory kinds of failure. */
	if (result == VK_ERROR_OUT_OF_DEVICE_MEMORY || result == VK_ERROR_OUT_OF_HOST_MEMORY || result == VK_ERROR_FRAGMENTED_POOL)
		return 1;

	/* Any other failure is not one that waiting mends. */
	return 0;
}

/*
 * Replaces the swapchain with one of a new size (the view forgets the
 * framebuffers it made over the old images).  A failure leaves no
 * swapchain (swapchain NULL, extent 0 by 0, no targets) and the next call
 * makes one without an old chain.
 */
VkResult
shell_present_resize(
	struct shell_present *present,
	struct browser_view *view,
	uint32_t width,
	uint32_t height)
{
	VkSwapchainKHR old;
	VkSemaphoreCreateInfo semaphore;
	VkResult error;

	/* Nothing may still use the old images. */
	present->operation = "vkDeviceWaitIdle";
	error = vkDeviceWaitIdle(present->device);
	if (error != VK_SUCCESS)
		return error;
	present->in_flight = 0;

	/* A frame that failed after its acquire left the semaphore signaled: a new one replaces it. */
	if (present->acquire_stale) {
		if (present->acquired != VK_NULL_HANDLE)
			vkDestroySemaphore(present->device, present->acquired, NULL);
		present->acquired = VK_NULL_HANDLE;
		memset(&semaphore, 0, sizeof(semaphore));
		semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		present->operation = "vkCreateSemaphore";
		error = vkCreateSemaphore(present->device, &semaphore, NULL, &present->acquired);
		if (error != VK_SUCCESS) {
			shell_present_drop(present, view);
			return error;
		}
		present->acquire_stale = 0;
	}

	/* The view's framebuffers over the old images go, then the images' views, and the new chain replaces the old one. */
	browser_view_release_targets(view);
	present_targets_free(present);
	old = present->swapchain;
	present->swapchain = VK_NULL_HANDLE;
	error = present_swapchain(present, width, height, old);
	vkDestroySwapchainKHR(present->device, old, NULL);

	/* The old chain's presents have signaled their fences by now, or were never made: the fences are free. */
	present_fences_clear(present);

	/* Views and semaphores for the new images. */
	if (error == VK_SUCCESS)
		error = present_targets(present);

	/* A failure leaves no swapchain, with the call that failed still named. */
	if (error != VK_SUCCESS) {
		shell_present_drop(present, view);
		return error;
	}

	/* Succeeded: the next frame is shown at the new size. */
	return VK_SUCCESS;
}

/*
 * Lets the swapchain go, with its images' objects, and leaves the state
 * of no swapchain (swapchain NULL, extent 0 by 0): the memory of its images
 * is given back, and the next shell_present_resize makes one.
 */
void
shell_present_drop(
	struct shell_present *present,
	struct browser_view *view)
{
	/* Nothing may still use the images. */
	(void)vkDeviceWaitIdle(present->device);
	present->in_flight = 0;

	/* The view's framebuffers, the images' objects and the chain. */
	browser_view_release_targets(view);
	present_targets_free(present);
	if (present->swapchain != VK_NULL_HANDLE)
		vkDestroySwapchainKHR(present->device, present->swapchain, NULL);
	present->swapchain = VK_NULL_HANDLE;
	present_fences_clear(present);

	/* No extent: the next round makes a swapchain, whatever the window's size. */
	present->extent.width = 0U;
	present->extent.height = 0U;
}

/*
 * Shows the view's latest committed frame in the next swapchain image:
 * once the last frame has finished, the image is acquired, the view
 * records its drawing into the frame's command buffer, and the buffer is
 * submitted and the image presented; *serial is the number of the frame
 * drawn (for browser_view_presented).
 *
 * The row of tabs (strip) goes along the image's top, the view drawing
 * below it, the bar at its right edge below the row, and the card (overlay)
 * in its middle, over both.
 *
 * Returns VK_ERROR_OUT_OF_DATE_KHR when the swapchain no longer matches
 * the window (the caller resizes and draws again), and VK_TIMEOUT or
 * VK_NOT_READY when the compositor gave no image back in a tenth of a
 * second (nothing was drawn: the caller looks at its stop and tries again).
 */
VkResult
shell_present_frame(
	struct shell_present *present,
	struct browser_view *view,
	const struct shell_overlay *strip,
	const struct shell_overlay *bar,
	const struct shell_overlay *overlay,
	struct shell_video *video,
	uint64_t *serial)
{
	VkCommandBufferBeginInfo begin;
	struct browser_target target;
	VkSwapchainPresentFenceInfoEXT fences;
	VkPipelineStageFlags stage;
	VkPresentInfoKHR info;
	VkSubmitInfo submit;
	VkFence fence;
	uint32_t image;
	VkResult error;
	uint64_t acquire_begin;
	uint64_t acquire_waited;
	double drawn;
	int scrolled;
	int carried;
	int slot;
	int status;

	/* The last frame's work, which used the view's instances and atlas and this command buffer, has finished. */
	error = present_wait(present);
	if (error != VK_SUCCESS)
		return error;

	/* The image to draw into, once the compositor has given one back (a tenth of a second at most, so that the drawing thread can be stopped). */
	*serial = 0;
	present->operation = "vkAcquireNextImageKHR";
	acquire_begin = kl_clock_us();
	error = vkAcquireNextImageKHR(present->device, present->swapchain, PRESENT_ACQUIRE_TIMEOUT, present->acquired, VK_NULL_HANDLE, &image);

	/* How long it took, counted whether or not an image came (the statistics add it up). */
	acquire_waited = kl_clock_us() - acquire_begin;
	present->acquire_wait_us += acquire_waited;
	if (acquire_waited > present->acquire_wait_max_us)
		present->acquire_wait_max_us = acquire_waited;
	if (error != VK_SUCCESS && error != VK_SUBOPTIMAL_KHR)
		return error;

	/* The semaphore is signaled until the submission below waits for it. */
	present->acquire_stale = 1;

	/* The scroll the fingers or a glide have now: this frame is drawn at it. */
	if (present->render != NULL)
		shell_render_scroll_ask(present->render);

	/* The frame's command buffer, started over. */
	present->operation = "vkResetCommandBuffer";
	error = vkResetCommandBuffer(present->command, 0U);
	if (error != VK_SUCCESS)
		return error;
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	present->operation = "vkBeginCommandBuffer";
	error = vkBeginCommandBuffer(present->command, &begin);
	if (error != VK_SUCCESS)
		return error;

	/* The view's drawing of its latest committed frame into the image, left ready to present. */
	target.image = present->targets[image].image;
	target.view = present->targets[image].view;
	target.format = present->format;
	target.new_layout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	target.width = present->extent.width;
	target.height = present->extent.height;
	target.offset_y = 0U;
	if (strip != NULL && strip->width != 0U && present->copy && strip->height < present->extent.height)
		target.offset_y = strip->height;

	/* The images are drawn into, and copied into where the row is. */
	target.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	if (present->copy)
		target.usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
	if (present->copy_source)
		target.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	status = browser_view_render(view, &target, present->command, serial);
	if (status != 0) {
		error = present_view_error(present, view, status, "browser_view_render");
		return error;
	}

	/* Whether this drawing's scroll differs from the one of the frame submitted last. */
	drawn = browser_view_drawn_scroll_y(view);
	scrolled = 0;
	if (present->has_drawn && drawn != present->drawn_y)
		scrolled = 1;

	/* The row of tabs, when the page was drawn below it, the bar and the picture over the page (the question's card), copied into the image. */
	error = present_pictures(present, target.offset_y != 0U ? strip : NULL, bar, overlay, target.image);
	if (error != VK_SUCCESS) {
		browser_view_submitted(view, 0);
		return error;
	}

	/* The recording ends. */
	present->operation = "vkEndCommandBuffer";
	error = vkEndCommandBuffer(present->command);
	if (error != VK_SUCCESS) {
		browser_view_submitted(view, 0);
		return error;
	}

	/* Submitted after the acquire, signalling the image's present semaphore and the frame's fence. */
	present->operation = "vkResetFences";
	error = vkResetFences(present->device, 1U, &present->fence);
	if (error != VK_SUCCESS) {
		browser_view_submitted(view, 0);
		return error;
	}
	stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1U;
	submit.pWaitSemaphores = &present->acquired;
	submit.pWaitDstStageMask = &stage;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &present->command;
	submit.signalSemaphoreCount = 1U;
	submit.pSignalSemaphores = &present->targets[image].rendered;
	present->operation = "vkQueueSubmit";
	error = vkQueueSubmit(present->queue, 1U, &submit, present->fence);

	/* The view keeps the pictures it drew for this frame only when the frame was submitted. */
	browser_view_submitted(view, error == VK_SUCCESS);
	if (error != VK_SUCCESS)
		return error;

	/* The frame runs; the next one waits for its fence first, and the acquire semaphore is its to wait for. */
	present->in_flight = 1;
	present->acquire_stale = 0;

	/* What the wait for it is counted by. */
	present->has_drawn = 1;
	present->drawn_y = drawn;
	present->flight_scrolled = scrolled;
	present->submit_us = kl_clock_us();

	/*
	 * The video under the window, placed before the present whose commit
	 * shows the hole it fills.  A new place waits for the commit of the
	 * present before this one (video.c), which the GPU's work does not wait
	 * for: it was submitted above.  The fence tells when this present's
	 * commit was sent.
	 */
	slot = -1;
	if (video != NULL) {
		video->top = (int)target.offset_y;
		carried = shell_video_gpu_layers(video);
		if (carried)
			slot = shell_present_fence_take(present);
	}

	/* Presents the image to the window. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	info.waitSemaphoreCount = 1U;
	info.pWaitSemaphores = &present->targets[image].rendered;
	info.swapchainCount = 1U;
	info.pSwapchains = &present->swapchain;
	info.pImageIndices = &image;

	/* The fence the present signals once its commit was sent, when one was taken. */
	if (slot >= 0) {
		fence = present->video_fence[slot];
		memset(&fences, 0, sizeof(fences));
		fences.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_EXT;
		fences.swapchainCount = 1U;
		fences.pFences = &fence;
		info.pNext = &fences;
	}
	present->operation = "vkQueuePresentKHR";
	error = vkQueuePresentKHR(present->queue, &info);

	/* The commit the next present's video waits for is this one's, when it has a fence. */
	present->fence_last = slot;

	/* A present that failed signals its fence too, so the fence stays out of use until it is seen done; the video does not wait for it. */
	if (slot >= 0)
		shell_video_gpu_sent(video, slot, error == VK_SUCCESS || error == VK_SUBOPTIMAL_KHR);
	if (error != VK_SUCCESS && error != VK_SUBOPTIMAL_KHR)
		return error;

	/* The whole image, four bytes a pixel, is what the present copies. */
	present->copy_bytes += (uint64_t)present->extent.width * (uint64_t)present->extent.height * 4U;

	/* Succeeded: the frame is in the window. */
	return VK_SUCCESS;
}

/*
 * Releases every Vulkan object, children before their parents: the view
 * lets the device go first.
 */
void
shell_present_close(
	struct shell_present *present,
	struct browser_view *view)
{
	/* The device's objects, once nothing runs. */
	if (present->device != VK_NULL_HANDLE) {
		(void)vkDeviceWaitIdle(present->device);

		/* The view's renderer and framebuffers on the device, then the images' views. */
		browser_view_set_gpu(view, NULL);
		present_targets_free(present);

		/* The pictures' memory. */
		present_copy_free(present, &present->card);
		present_copy_free(present, &present->row);
		present_copy_free(present, &present->bar);

		/* The frame's commands and fence. */
		if (present->pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(present->device, present->pool, NULL);
		if (present->fence != VK_NULL_HANDLE)
			vkDestroyFence(present->device, present->fence, NULL);

		/* The acquire semaphore, the swapchain and the device itself. */
		if (present->acquired != VK_NULL_HANDLE)
			vkDestroySemaphore(present->device, present->acquired, NULL);
		if (present->swapchain != VK_NULL_HANDLE)
			vkDestroySwapchainKHR(present->device, present->swapchain, NULL);

		/* The fences of the presents, once the chain they were made on is gone. */
		present_fences_free(present);
		vkDestroyDevice(present->device, NULL);
	}

	/* The surface and the instance. */
	if (present->surface != VK_NULL_HANDLE)
		vkDestroySurfaceKHR(present->instance, present->surface, NULL);
	if (present->instance != VK_NULL_HANDLE)
		vkDestroyInstance(present->instance, NULL);

	/* Nothing is owned any more. */
	memset(present, 0, sizeof(*present));
}

/*
 * Turns the error a call into the view gave (status, nonzero) into the
 * presenter's result, and names what failed: the Vulkan call the view kept
 * for EIO, the view's own call for the rest.  The host's memory running out
 * is told as Vulkan tells it, so that the callers wait for memory; any other
 * error is said here, since a result cannot tell it.
 */
static VkResult
present_view_error(
	struct shell_present *present,
	struct browser_view *view,
	int status,
	const char *operation)
{
	struct browser_gpu_failure failure;

	/* A Vulkan call failed: the one the view kept. */
	present->operation = operation;
	if (status == EIO) {
		browser_view_gpu_failure(view, &failure);
		if (failure.operation != NULL)
			present->operation = failure.operation;
		return failure.result;
	}

	/* The host's memory ran out. */
	if (status == ENOMEM)
		return VK_ERROR_OUT_OF_HOST_MEMORY;

	/* Anything else, with its reason. */
	fprintf(stderr, "browser: %s: %s\n", operation, wb_os_error_text(status));
	return VK_ERROR_INITIALIZATION_FAILED;
}

/*
 * Reads BROWSER_FAIL_SWAPCHAIN (a diagnostic): "N" makes the Nth creation of
 * a swapchain (the first is the window's own) fail as if the device's memory
 * ran out, "N:K" makes K creations from the Nth fail.
 */
static void
present_fail_parse(
	struct shell_present *present)
{
	const char *asked;
	char *end;
	unsigned long at;
	unsigned long count;

	/* Nothing fails unless asked for. */
	asked = getenv("BROWSER_FAIL_SWAPCHAIN");
	if (asked == NULL || asked[0] == '\0')
		return;
	at = strtoul(asked, &end, 10);
	if (at == 0UL)
		return;
	count = 1UL;
	if (*end == ':')
		count = strtoul(end + 1, NULL, 10);
	if (count == 0UL)
		return;

	/* The creations that fail. */
	present->fail_at = (unsigned)at;
	present->fail_count = (unsigned)count;
}

/* Chooses a physical device and a queue family that draws and presents to the surface, and makes the device. */
static VkResult
present_device(
	struct shell_present *present)
{
	VkPhysicalDevice devices[8];
	VkQueueFamilyProperties families[16];
	VkDeviceQueueCreateInfo queue;
	VkDeviceCreateInfo create;
	VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance;
	const char *extensions[4];
	float priority;
	uint32_t count;
	uint32_t family_count;
	uint32_t index;
	uint32_t family;
	VkBool32 supported;
	VkResult error;

	/* The physical devices (the first eight are enough). */
	count = 8U;
	present->operation = "vkEnumeratePhysicalDevices";
	error = vkEnumeratePhysicalDevices(present->instance, &count, devices);
	if (error != VK_SUCCESS && error != VK_INCOMPLETE)
		return error;

	/* The first family of any device that draws and presents to this surface. */
	for (index = 0U; index < count && present->physical == VK_NULL_HANDLE; index++) {
		family_count = 16U;
		vkGetPhysicalDeviceQueueFamilyProperties(devices[index], &family_count, families);
		for (family = 0U; family < family_count; family++) {
			/* A family must draw and have a queue. */
			if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0U)
				continue;
			if (families[family].queueCount == 0U)
				continue;

			/* And present to this very surface. */
			supported = VK_FALSE;
			error = vkGetPhysicalDeviceSurfaceSupportKHR(devices[index], family, present->surface, &supported);
			if (error != VK_SUCCESS)
				continue;
			if (supported == VK_FALSE)
				continue;

			/* This family of this device draws the window. */
			present->physical = devices[index];
			present->family = family;
			break;
		}
	}

	/* No device can draw this window. */
	if (present->physical == VK_NULL_HANDLE) {
		present->operation = "finding a device that presents to the window";
		return VK_ERROR_INITIALIZATION_FAILED;
	}

	/* One queue of that family, the swapchain extension, the present fences where the device has them, and the reading of other devices' images. */
	priority = 1.0f;
	memset(&queue, 0, sizeof(queue));
	queue.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
	queue.queueFamilyIndex = present->family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;
	extensions[0] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
	memset(&maintenance, 0, sizeof(maintenance));
	maintenance.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
	maintenance.swapchainMaintenance1 = VK_TRUE;
	if (present->fences_ok && !present_device_fences(present))
		present->fences_ok = 0;
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	create.queueCreateInfoCount = 1U;
	create.pQueueCreateInfos = &queue;
	create.enabledExtensionCount = 1U;
	if (present->fences_ok) {
		create.pNext = &maintenance;
		extensions[create.enabledExtensionCount] = VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME;
		create.enabledExtensionCount++;
	}

	/* The external memory extensions, only where the instance and the device have all that reading needs. */
	present->shared_images = 0;
	if (present->share_instance)
		present->shared_images = present_device_share(present);
	if (present->shared_images) {
		extensions[create.enabledExtensionCount] = VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME;
		extensions[create.enabledExtensionCount + 1U] = VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME;
		create.enabledExtensionCount += 2U;
	}
	create.ppEnabledExtensionNames = extensions;
	present->operation = "vkCreateDevice";
	error = vkCreateDevice(present->physical, &create, NULL, &present->device);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the device and its queue. */
	vkGetDeviceQueue(present->device, present->family, 0U, &present->queue);
	return VK_SUCCESS;
}

/* Makes the swapchain at a size, in an 8-bit UNORM format, presenting in FIFO order. */
static VkResult
present_swapchain(
	struct shell_present *present,
	uint32_t width,
	uint32_t height,
	VkSwapchainKHR old)
{
	VkSurfaceCapabilitiesKHR capabilities;
	VkSurfaceFormatKHR formats[16];
	VkSwapchainCreateInfoKHR create;
	VkFormat format;
	uint32_t count;
	uint32_t index;
	VkResult error;

	/* The formats the surface offers. */
	count = 16U;
	present->operation = "vkGetPhysicalDeviceSurfaceFormatsKHR";
	error = vkGetPhysicalDeviceSurfaceFormatsKHR(present->physical, present->surface, &count, formats);
	if (error != VK_SUCCESS && error != VK_INCOMPLETE)
		return error;

	/* The first of those formats that is 8-bit UNORM (not sRGB: the renderers blend the stored values). */
	format = VK_FORMAT_UNDEFINED;
	for (index = 0U; index < count; index++) {
		/* Blue first, as the compositor offers. */
		if (formats[index].format == VK_FORMAT_B8G8R8A8_UNORM) {
			format = formats[index].format;
			break;
		}

		/* Or red first. */
		if (formats[index].format == VK_FORMAT_R8G8B8A8_UNORM) {
			format = formats[index].format;
			break;
		}
	}

	/* A surface without one cannot show the colors as they are. */
	if (format == VK_FORMAT_UNDEFINED) {
		present->operation = "finding an 8-bit UNORM surface format";
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}

	/* A new chain keeps the format the renderer's pass was made for. */
	if (present->format != VK_FORMAT_UNDEFINED && format != present->format) {
		present->operation = "keeping the surface format";
		return VK_ERROR_FORMAT_NOT_SUPPORTED;
	}

	/* The chain's format. */
	present->format = format;

	/* The surface's limits. */
	present->operation = "vkGetPhysicalDeviceSurfaceCapabilitiesKHR";
	error = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(present->physical, present->surface, &capabilities);
	if (error != VK_SUCCESS)
		return error;

	/* The window's size, clamped to the surface's range. */
	if (width < capabilities.minImageExtent.width)
		width = capabilities.minImageExtent.width;
	if (height < capabilities.minImageExtent.height)
		height = capabilities.minImageExtent.height;
	if (width > capabilities.maxImageExtent.width)
		width = capabilities.maxImageExtent.width;
	if (height > capabilities.maxImageExtent.height)
		height = capabilities.maxImageExtent.height;
	present->extent.width = width;
	present->extent.height = height;

	/* Three images when the surface allows, replacing the old chain. */
	memset(&create, 0, sizeof(create));
	create.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
	create.surface = present->surface;
	create.minImageCount = 3U;
	if (create.minImageCount < capabilities.minImageCount)
		create.minImageCount = capabilities.minImageCount;
	if (capabilities.maxImageCount != 0U && create.minImageCount > capabilities.maxImageCount)
		create.minImageCount = capabilities.maxImageCount;
	create.imageFormat = present->format;
	create.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	create.imageExtent = present->extent;
	create.imageArrayLayers = 1U;
	create.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;

	/* Copies into the images too where the surface allows (the question's card over the page). */
	present->copy = 0;
	if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0U) {
		create.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
		present->copy = 1;
	}

	/* And out of them, for a backdrop-filter. */
	present->copy_source = 0;
	if ((capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0U) {
		create.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		present->copy_source = 1;
	}
	create.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	create.preTransform = capabilities.currentTransform;
	create.presentMode = VK_PRESENT_MODE_FIFO_KHR;
	create.clipped = VK_TRUE;
	create.oldSwapchain = old;

	/* Opaque when the surface takes it (the page is opaque, so premultiplied alpha shows the same), premultiplied while a video is shown under the window. */
	present->premultiply_ok = (capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR) != 0U;
	create.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	if ((capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0U)
		create.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
	if (present->premultiplied) {
		if (!present->premultiply_ok) {
			present->operation = "finding premultiplied alpha";
			return VK_ERROR_FEATURE_NOT_PRESENT;
		}
		create.compositeAlpha = VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR;
	}

	/* The chain (a diagnostic failure takes the place of a creation it is asked for). */
	present->operation = "vkCreateSwapchainKHR";
	present->creations++;
	if (present->fail_count != 0U && present->creations >= present->fail_at && present->creations - present->fail_at < present->fail_count) {
		error = VK_ERROR_OUT_OF_DEVICE_MEMORY;
	} else {
		error = vkCreateSwapchainKHR(present->device, &create, NULL, &present->swapchain);
	}
	if (error != VK_SUCCESS) {
		present->swapchain = VK_NULL_HANDLE;
		return error;
	}

	/* Succeeded: the chain at the window's size. */
	return VK_SUCCESS;
}

/* Makes a view and a present semaphore for each swapchain image (the view makes its framebuffers over them). */
static VkResult
present_targets(
	struct shell_present *present)
{
	VkImage images[PRESENT_IMAGES_MAX];
	VkImageViewCreateInfo view;
	VkSemaphoreCreateInfo semaphore;
	uint32_t index;
	VkResult error;

	/* The swapchain's images. */
	present->count = PRESENT_IMAGES_MAX;
	present->operation = "vkGetSwapchainImagesKHR";
	error = vkGetSwapchainImagesKHR(present->device, present->swapchain, &present->count, images);
	if (error != VK_SUCCESS && error != VK_INCOMPLETE)
		return error;

	/* A zeroed table, so that a failure part-way leaves only made objects to release. */
	present->targets = calloc(present->count, sizeof(present->targets[0]));
	if (present->targets == NULL) {
		present->operation = "allocating the swapchain's targets";
		return VK_ERROR_OUT_OF_HOST_MEMORY;
	}

	/* Each image's objects. */
	for (index = 0U; index < present->count; index++) {
		/* The view of the image. */
		present->targets[index].image = images[index];
		memset(&view, 0, sizeof(view));
		view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view.image = images[index];
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = present->format;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view.subresourceRange.levelCount = 1U;
		view.subresourceRange.layerCount = 1U;
		present->operation = "vkCreateImageView";
		error = vkCreateImageView(present->device, &view, NULL, &present->targets[index].view);
		if (error != VK_SUCCESS)
			return error;

		/* The semaphore its present waits for. */
		memset(&semaphore, 0, sizeof(semaphore));
		semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		present->operation = "vkCreateSemaphore";
		error = vkCreateSemaphore(present->device, &semaphore, NULL, &present->targets[index].rendered);
		if (error != VK_SUCCESS)
			return error;
	}

	/* Succeeded: every image can be drawn into. */
	return VK_SUCCESS;
}

/* Releases the objects of the swapchain's images (not the images, which are the swapchain's). */
static void
present_targets_free(
	struct shell_present *present)
{
	uint32_t index;

	/* Each image's semaphore and view, where made. */
	for (index = 0U; present->targets != NULL && index < present->count; index++) {
		if (present->targets[index].rendered != VK_NULL_HANDLE)
			vkDestroySemaphore(present->device, present->targets[index].rendered, NULL);
		if (present->targets[index].view != VK_NULL_HANDLE)
			vkDestroyImageView(present->device, present->targets[index].view, NULL);
	}

	/* The table itself. */
	free(present->targets);
	present->targets = NULL;
	present->count = 0U;
}

/* Makes the command pool and the one buffer each frame is recorded into, and the fence its submission signals. */
static VkResult
present_commands(
	struct shell_present *present)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo command;
	VkFenceCreateInfo fence;
	unsigned index;
	VkResult error;

	/* A pool whose one buffer is reset every frame. */
	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
	pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
	pool.queueFamilyIndex = present->family;
	present->operation = "vkCreateCommandPool";
	error = vkCreateCommandPool(present->device, &pool, NULL, &present->pool);
	if (error != VK_SUCCESS)
		return error;

	/* The buffer. */
	memset(&command, 0, sizeof(command));
	command.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
	command.commandPool = present->pool;
	command.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
	command.commandBufferCount = 1U;
	present->operation = "vkAllocateCommandBuffers";
	error = vkAllocateCommandBuffers(present->device, &command, &present->command);
	if (error != VK_SUCCESS)
		return error;

	/* The fence the frame's submission signals. */
	memset(&fence, 0, sizeof(fence));
	fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
	present->operation = "vkCreateFence";
	error = vkCreateFence(present->device, &fence, NULL, &present->fence);
	if (error != VK_SUCCESS)
		return error;

	/* The fences the presents signal while the window has a video (unsignaled until one is attached). */
	present->fence_last = -1;
	for (index = 0U; present->fences_ok && index < SHELL_PRESENT_FENCES; index++) {
		present->operation = "vkCreateFence";
		error = vkCreateFence(present->device, &fence, NULL, &present->video_fence[index]);
		if (error != VK_SUCCESS)
			return error;
	}

	/* Succeeded: frames can be recorded. */
	return VK_SUCCESS;
}

/* Waits for the frame submitted last, if one may still run. */
static VkResult
present_wait(
	struct shell_present *present)
{
	uint64_t begin;
	uint64_t waited;
	uint64_t since;
	VkResult error;

	/* No frame runs. */
	if (!present->in_flight)
		return VK_SUCCESS;

	/* Its fence, and how long the wait for it took (the statistics add it up). */
	present->operation = "vkWaitForFences";
	begin = kl_clock_us();
	error = vkWaitForFences(present->device, 1U, &present->fence, VK_TRUE, PRESENT_TIMEOUT);
	waited = kl_clock_us() - begin;
	present->fence_wait_us += waited;
	if (error != VK_SUCCESS)
		return error;

	/* The wait, apart for a frame that changed the scroll. */
	if (present->flight_scrolled) {
		present->fence_scroll_us += waited;
		present->fence_scroll_count++;
	} else {
		present->fence_still_us += waited;
		present->fence_still_count++;
	}

	/* A line for each wait when measuring, with how long after the submission it began (a wait of nothing means the frame finished within that). */
	if (present->profile) {
		since = begin - present->submit_us;
		fprintf(stderr, "ZBROWSER FENCE scroll=%d us=%llu after_us=%llu\n", present->flight_scrolled,
			(unsigned long long)waited, (unsigned long long)since);
	}

	/* Succeeded: the frame has finished. */
	present->in_flight = 0;
	return VK_SUCCESS;
}

/* Records a barrier that ends the copy recorded before, so that the next one, which may cover part of it, comes over it. */
static void
present_copy_between(
	struct shell_present *present)
{
	VkMemoryBarrier between;

	memset(&between, 0, sizeof(between));
	between.sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
	between.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	between.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	vkCmdPipelineBarrier(present->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 1U, &between,
	    0U, NULL, 0U, NULL);
}

/*
 * Records the copies of the row of tabs along the top, of the bar at the
 * right below it and of a picture into the middle of an image the view drew
 * (left ready to present, and left so):
 * the pictures in host memory, the image made a copy's destination, the
 * copies, and the image ready to present again.  Nothing without a picture,
 * or where the images take no copies (the pictures then do not show).  For
 * the drawing thread, the last frame's work finished.
 */
static VkResult
present_pictures(
	struct shell_present *present,
	const struct shell_overlay *strip,
	const struct shell_overlay *bar,
	const struct shell_overlay *overlay,
	VkImage image)
{
	VkImageMemoryBarrier barrier;
	struct kl_rect row_place;
	struct kl_rect bar_place;
	struct kl_rect place;
	int written;
	VkResult error;

	/* Images that take no copies. */
	if (!present->copy)
		return VK_SUCCESS;

	/* Where the row goes: along the top, cut to the image. */
	memset(&row_place, 0, sizeof(row_place));
	if (strip != NULL && strip->width != 0U) {
		row_place.width = (int)strip->width;
		if (row_place.width > (int)present->extent.width)
			row_place.width = (int)present->extent.width;

		/* Its rows, no more than the window's. */
		row_place.height = (int)strip->height;
		if (row_place.height > (int)present->extent.height)
			row_place.height = (int)present->extent.height;
	}

	/* Where the bar goes: at the right, below the row. */
	memset(&bar_place, 0, sizeof(bar_place));
	if (bar != NULL && bar->width != 0U)
		shell_render_place_overlay(bar, present->extent.width, present->extent.height, &bar_place);

	/* Where the card goes: in the middle. */
	memset(&place, 0, sizeof(place));
	if (overlay != NULL && overlay->width != 0U)
		shell_render_place_overlay(overlay, present->extent.width, present->extent.height, &place);

	/* A place without room is none. */
	if (place.width <= 0 || place.height <= 0)
		place.width = 0;

	/* The bar's likewise. */
	if (bar_place.width <= 0 || bar_place.height <= 0)
		bar_place.width = 0;

	/* The row's likewise. */
	if (row_place.width <= 0 || row_place.height <= 0)
		row_place.width = 0;

	/* Nothing to copy. */
	if (row_place.width == 0 && bar_place.width == 0 && place.width == 0)
		return VK_SUCCESS;

	/* Each one's words in its host memory. */
	if (row_place.width != 0) {
		error = present_copy_fill(present, &present->row, strip, &row_place);
		if (error != VK_SUCCESS)
			return error;
	}

	/* The bar's. */
	if (bar_place.width != 0) {
		error = present_copy_fill(present, &present->bar, bar, &bar_place);
		if (error != VK_SUCCESS)
			return error;
	}

	/* The card's. */
	if (place.width != 0) {
		error = present_copy_fill(present, &present->card, overlay, &place);
		if (error != VK_SUCCESS)
			return error;
	}

	/* The image, from ready to present to a copy's destination, after the view's drawing. */
	memset(&barrier, 0, sizeof(barrier));
	barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	barrier.subresourceRange.levelCount = 1U;
	barrier.subresourceRange.layerCount = 1U;
	vkCmdPipelineBarrier(present->command, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0U, 0U, NULL,
	    0U, NULL, 1U, &barrier);

	/* The row, the bar over it and the card over both, each ending before the next (which may cover a part of it). */
	written = 0;
	if (row_place.width != 0) {
		present_copy_record(present, &present->row, &row_place, image);
		written = 1;
	}

	/* The bar. */
	if (bar_place.width != 0) {
		if (written)
			present_copy_between(present);
		present_copy_record(present, &present->bar, &bar_place, image);
		written = 1;
	}

	/* The card. */
	if (place.width != 0) {
		if (written)
			present_copy_between(present);
		present_copy_record(present, &present->card, &place, image);
	}

	/* The image ready to present again. */
	barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	barrier.dstAccessMask = 0U;
	barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	vkCmdPipelineBarrier(present->command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0U, 0U, NULL, 0U, NULL,
	    1U, &barrier);

	/* Succeeded: the copies are recorded. */
	return VK_SUCCESS;
}

/*
 * Writes the part of a picture that goes to a place into a host memory, in
 * the image's order of bytes (blue first as the words are, or red first),
 * and opaque (neither is a hole under which a video shows).
 */
static VkResult
present_copy_fill(
	struct shell_present *present,
	struct shell_present_copy *copy,
	const struct shell_overlay *picture,
	const struct kl_rect *place)
{
	uint32_t *words;
	uint32_t pixel;
	VkResult error;
	size_t count;
	size_t index;
	int row;
	int column;

	/* Host memory for the part that fits. */
	count = (size_t)place->width * (size_t)place->height;
	error = present_copy_fit(present, copy, (VkDeviceSize)(count * sizeof(uint32_t)));
	if (error != VK_SUCCESS)
		return error;

	/* Each row of the part. */
	words = copy->mapped;
	for (row = 0; row < place->height; row++) {
		for (column = 0; column < place->width; column++) {
			pixel = picture->pixels[(size_t)row * picture->width + (size_t)column] | 0xff000000U;
			index = (size_t)row * (size_t)place->width + (size_t)column;
			if (present->format == VK_FORMAT_R8G8B8A8_UNORM) {
				words[index] = (pixel & 0xff00ff00U) | ((pixel >> 16) & 0xffU) | ((pixel & 0xffU) << 16);
			} else {
				words[index] = pixel;
			}
		}
	}

	/* Succeeded: the words are in the memory. */
	return VK_SUCCESS;
}

/* Records the copy of a host memory's words to a place of the image, a copy's destination now. */
static void
present_copy_record(
	struct shell_present *present,
	const struct shell_present_copy *copy,
	const struct kl_rect *place,
	VkImage image)
{
	VkBufferImageCopy region;

	/* The place, its rows as wide as the copy. */
	memset(&region, 0, sizeof(region));
	region.bufferRowLength = (uint32_t)place->width;
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1U;
	region.imageOffset.x = place->x;
	region.imageOffset.y = place->y;
	region.imageExtent.width = (uint32_t)place->width;
	region.imageExtent.height = (uint32_t)place->height;
	region.imageExtent.depth = 1U;
	vkCmdCopyBufferToImage(present->command, copy->buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1U, &region);
}

/* Makes a picture's host memory hold a size (nothing runs that reads it). */
static VkResult
present_copy_fit(
	struct shell_present *present,
	struct shell_present_copy *copy,
	VkDeviceSize size)
{
	VkPhysicalDeviceMemoryProperties properties;
	VkMemoryRequirements requirements;
	VkBufferCreateInfo buffer;
	VkMemoryAllocateInfo allocate;
	VkMemoryPropertyFlags wanted;
	uint32_t type;
	VkResult error;

	/* Room enough already. */
	if (copy->buffer != VK_NULL_HANDLE && copy->size >= size)
		return VK_SUCCESS;

	/* A smaller one goes first. */
	present_copy_free(present, copy);

	/* The buffer the copies read. */
	memset(&buffer, 0, sizeof(buffer));
	buffer.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buffer.size = size;
	buffer.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	buffer.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	present->operation = "vkCreateBuffer";
	error = vkCreateBuffer(present->device, &buffer, NULL, &copy->buffer);
	if (error != VK_SUCCESS)
		return error;

	/* Host memory the CPU writes and the GPU sees without flushes. */
	vkGetBufferMemoryRequirements(present->device, copy->buffer, &requirements);
	vkGetPhysicalDeviceMemoryProperties(present->physical, &properties);
	wanted = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
	for (type = 0U; type < properties.memoryTypeCount; type++) {
		if ((requirements.memoryTypeBits & (1U << type)) != 0U && (properties.memoryTypes[type].propertyFlags & wanted) == wanted)
			break;
	}
	if (type == properties.memoryTypeCount) {
		present->operation = "finding host memory for the picture";
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	}

	/* The memory, bound and mapped. */
	memset(&allocate, 0, sizeof(allocate));
	allocate.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	allocate.allocationSize = requirements.size;
	allocate.memoryTypeIndex = type;
	present->operation = "vkAllocateMemory";
	error = vkAllocateMemory(present->device, &allocate, NULL, &copy->memory);
	if (error != VK_SUCCESS)
		return error;
	present->operation = "vkBindBufferMemory";
	error = vkBindBufferMemory(present->device, copy->buffer, copy->memory, 0U);
	if (error != VK_SUCCESS)
		return error;
	present->operation = "vkMapMemory";
	error = vkMapMemory(present->device, copy->memory, 0U, VK_WHOLE_SIZE, 0U, &copy->mapped);
	if (error != VK_SUCCESS)
		return error;

	/* Succeeded: the memory holds the size. */
	copy->size = size;
	return VK_SUCCESS;
}

/* Releases a picture's host memory (nothing runs that reads it). */
static void
present_copy_free(
	struct shell_present *present,
	struct shell_present_copy *copy)
{
	/* The buffer and its memory, where made (unmapped with it). */
	if (copy->buffer != VK_NULL_HANDLE)
		vkDestroyBuffer(present->device, copy->buffer, NULL);

	/* The memory, where allocated. */
	if (copy->memory != VK_NULL_HANDLE)
		vkFreeMemory(present->device, copy->memory, NULL);

	/* Nothing is held now. */
	copy->buffer = VK_NULL_HANDLE;
	copy->memory = VK_NULL_HANDLE;
	copy->mapped = NULL;
	copy->size = 0U;
}

/*
 * Takes a fence for a present of a window that has a video: one not
 * attached to a present that was not seen done (a fence seen signaled is
 * reset first).  Returns its index, or -1 when all of them wait (the
 * present then goes without, and the video stays in step with the window's
 * commits).
 */
int
shell_present_fence_take(
	struct shell_present *present)
{
	VkResult status;
	int step;
	int index;

	/* A device without present fences has none. */
	if (!present->fences_ok)
		return -1;

	/* Looks at them in turn from the one after the last taken, so that the one the video waits for is used again as late as can be. */
	for (step = 0; step < SHELL_PRESENT_FENCES; step++) {
		index = (present->fence_next + step) % SHELL_PRESENT_FENCES;

		/* One attached to a present is free again once that is done. */
		if (present->video_busy[index]) {
			status = vkGetFenceStatus(present->device, present->video_fence[index]);
			if (status != VK_SUCCESS)
				continue;

			/* Unsignaled, for the present that takes it now. */
			(void)vkResetFences(present->device, 1U, &present->video_fence[index]);
		}

		/* The present's from now on. */
		present->video_busy[index] = 1;
		present->fence_next = (index + 1) % SHELL_PRESENT_FENCES;
		return index;
	}

	/* All wait. */
	return -1;
}

/*
 * Whether the present a fence was attached to is done, without waiting:
 * 1 when it is, 0 while it is not, and -1 when the fence was given up (the
 * swapchain its present was made on went) and tells nothing.
 */
int
shell_present_fence_signaled(
	struct shell_present *present,
	int index)
{
	/* A fence that is not named, or was given up. */
	if (index < 0 || index >= SHELL_PRESENT_FENCES || !present->video_busy[index])
		return -1;
	if (vkGetFenceStatus(present->device, present->video_fence[index]) == VK_SUCCESS)
		return 1;
	return 0;
}

/*
 * Waits for the present a fence was attached to, up to some time in
 * nanoseconds; the answer is the same as shell_present_fence_signaled's.
 */
int
shell_present_fence_wait(
	struct shell_present *present,
	int index,
	uint64_t nanoseconds)
{
	/* A fence that is not named, or was given up. */
	if (index < 0 || index >= SHELL_PRESENT_FENCES || !present->video_busy[index])
		return -1;
	if (vkWaitForFences(present->device, 1U, &present->video_fence[index], VK_TRUE, nanoseconds) == VK_SUCCESS)
		return 1;
	return 0;
}

/*
 * Waits until the commit of the present made last was sent, up to some time
 * in nanoseconds (not at all when that present has no fence).  What the
 * window's video is told after that goes with the commit of the next present:
 * told earlier, it would go with the one before, whose frame has its hole in
 * another place.
 */
void
shell_present_commit_wait(
	struct shell_present *present,
	uint64_t nanoseconds)
{
	/* No present yet on this swapchain, or one without a fence. */
	if (present->fence_last < 0)
		return;

	/* A commit that does not come in time is not waited for any longer. */
	(void)shell_present_fence_wait(present, present->fence_last, nanoseconds);
}

/*
 * Makes the swapchain again with premultiplied alpha (on) or opaque, at the
 * size it has: the compositor then reads the frame's alpha, where the video
 * shows through a hole of it, or ignores it.  The next frame is drawn into
 * the new chain, so the caller draws one at once.
 */
VkResult
shell_present_premultiply(
	struct shell_present *present,
	struct browser_view *view,
	int on)
{
	VkResult error;

	/* Nothing changes. */
	if ((present->premultiplied != 0) == (on != 0))
		return VK_SUCCESS;

	/* A surface that takes none cannot show a hole. */
	if (on && !present->premultiply_ok) {
		present->operation = "finding premultiplied alpha";
		return VK_ERROR_FEATURE_NOT_PRESENT;
	}

	/* No chain now: the one made next takes it. */
	if (present->swapchain == VK_NULL_HANDLE) {
		present->premultiplied = on != 0;
		return VK_SUCCESS;
	}

	/* The chain made again at its size; a failure leaves the way it was. */
	present->premultiplied = on != 0;
	error = shell_present_resize(present, view, present->extent.width, present->extent.height);
	if (error != VK_SUCCESS && present->swapchain != VK_NULL_HANDLE)
		present->premultiplied = !present->premultiplied;
	return error;
}

/*
 * Frees the fences once the swapchain their presents were made on is
 * destroyed: a present of it has signaled its fence by then, or was never
 * made (its fence is unsignaled and no longer waited for).
 */
static void
present_fences_clear(
	struct shell_present *present)
{
	int index;

	/* No present of the next swapchain was made yet. */
	present->fence_last = -1;

	/* Each fence in use, reset when it signaled. */
	for (index = 0; index < SHELL_PRESENT_FENCES; index++) {
		if (!present->video_busy[index] || present->video_fence[index] == VK_NULL_HANDLE)
			continue;
		if (vkGetFenceStatus(present->device, present->video_fence[index]) == VK_SUCCESS)
			(void)vkResetFences(present->device, 1U, &present->video_fence[index]);
		present->video_busy[index] = 0;
	}
}

/* Releases the fences of the presents. */
static void
present_fences_free(
	struct shell_present *present)
{
	int index;

	/* Each fence made. */
	for (index = 0; index < SHELL_PRESENT_FENCES; index++) {
		if (present->video_fence[index] != VK_NULL_HANDLE)
			vkDestroyFence(present->device, present->video_fence[index], NULL);
		present->video_fence[index] = VK_NULL_HANDLE;
		present->video_busy[index] = 0;
	}
}

/*
 * Whether the device has the present fences of swapchain maintenance:
 * the extension, and the feature it names.  The instance has the queries.
 */
static int
present_device_fences(
	struct shell_present *present)
{
	VkExtensionProperties *properties;
	VkPhysicalDeviceSwapchainMaintenance1FeaturesEXT maintenance;
	VkPhysicalDeviceFeatures2 features;
	PFN_vkGetPhysicalDeviceFeatures2KHR query;
	uint32_t count;
	uint32_t index;
	int found;

	/* The extensions of the device. */
	count = 0U;
	if (vkEnumerateDeviceExtensionProperties(present->physical, NULL, &count, NULL) != VK_SUCCESS || count == 0U)
		return 0;
	properties = calloc(count, sizeof(properties[0]));
	if (properties == NULL)
		return 0;
	found = 0;
	if (vkEnumerateDeviceExtensionProperties(present->physical, NULL, &count, properties) == VK_SUCCESS) {
		for (index = 0U; index < count; index++) {
			if (strcmp(properties[index].extensionName, VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME) == 0)
				found = 1;
		}
	}
	free(properties);
	if (!found)
		return 0;

	/* The feature, asked through the instance's extensible query. */
	query = (PFN_vkGetPhysicalDeviceFeatures2KHR)vkGetInstanceProcAddr(present->instance, "vkGetPhysicalDeviceFeatures2KHR");
	if (query == NULL)
		return 0;
	memset(&maintenance, 0, sizeof(maintenance));
	maintenance.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_EXT;
	memset(&features, 0, sizeof(features));
	features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
	features.pNext = &maintenance;
	query(present->physical, &features);
	return maintenance.swapchainMaintenance1 == VK_TRUE;
}

/*
 * Names the instance extensions the window needs and the three of the
 * present fences (surface capabilities 2, surface maintenance and the
 * physical device properties 2) in names, when the instance has all three
 * (those the window names already are not named twice).  Returns nonzero
 * with the count in *count; zero leaves names alone.
 */
static int
present_instance_extensions(
	const char *const *base,
	uint32_t base_count,
	const char **names,
	uint32_t *count)
{
	static const char *const wanted[3] = {
		VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME,
		VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME,
		VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME
	};
	VkExtensionProperties *properties;
	uint32_t available;
	uint32_t total;
	uint32_t index;
	uint32_t other;
	int has;
	int ok;

	/* The window's own names come first. */
	if (base_count + 3U > PRESENT_EXTENSIONS_MAX)
		return 0;

	/* The extensions the instance has. */
	available = 0U;
	if (vkEnumerateInstanceExtensionProperties(NULL, &available, NULL) != VK_SUCCESS || available == 0U)
		return 0;
	properties = calloc(available, sizeof(properties[0]));
	if (properties == NULL)
		return 0;
	if (vkEnumerateInstanceExtensionProperties(NULL, &available, properties) != VK_SUCCESS) {
		free(properties);
		return 0;
	}

	/* Each of the three, there or not. */
	ok = 1;
	for (index = 0U; index < 3U; index++) {
		has = 0;
		for (other = 0U; other < available; other++) {
			if (strcmp(properties[other].extensionName, wanted[index]) == 0)
				has = 1;
		}
		if (!has)
			ok = 0;
	}
	free(properties);
	if (!ok)
		return 0;

	/* The window's names, and the three that are not among them. */
	for (total = 0U; total < base_count; total++)
		names[total] = base[total];
	for (index = 0U; index < 3U; index++) {
		has = 0;
		for (other = 0U; other < base_count; other++) {
			if (strcmp(base[other], wanted[index]) == 0)
				has = 1;
		}
		if (!has)
			names[total++] = wanted[index];
	}
	*count = total;
	return 1;
}

/*
 * Adds the two instance extensions that reading images of other devices needs
 * (the physical device properties 2 and the external memory capabilities) to
 * the names of base, when the instance has both (those named already are not
 * named twice).  Returns nonzero with the names in names and their count in
 * *count, which may be base itself; zero leaves names alone.
 */
static int
present_share_extensions(
	const char *const *base,
	uint32_t base_count,
	const char **names,
	uint32_t *count)
{
	static const char *const wanted[2] = {
		VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
		VK_KHR_EXTERNAL_MEMORY_CAPABILITIES_EXTENSION_NAME
	};
	VkExtensionProperties *properties;
	uint32_t available;
	uint32_t total;
	uint32_t index;
	uint32_t other;
	uint32_t found;
	VkResult result;
	int differs;
	int named;

	/* The window's own names come first. */
	if (base_count + 2U > PRESENT_EXTENSIONS_MAX)
		return 0;

	/* The extensions the instance has. */
	available = 0U;
	result = vkEnumerateInstanceExtensionProperties(NULL, &available, NULL);
	if (result != VK_SUCCESS || available == 0U)
		return 0;
	properties = calloc(available, sizeof(properties[0]));
	if (properties == NULL)
		return 0;
	result = vkEnumerateInstanceExtensionProperties(NULL, &available, properties);
	if (result != VK_SUCCESS) {
		free(properties);
		return 0;
	}

	/* Each of the two, among them. */
	found = 0U;
	for (index = 0U; index < 2U; index++) {
		for (other = 0U; other < available; other++) {
			differs = strcmp(properties[other].extensionName, wanted[index]);
			if (differs == 0) {
				found++;
				break;
			}
		}
	}
	free(properties);
	if (found != 2U)
		return 0;

	/* The names there are, then those of the two that are not among them. */
	for (total = 0U; total < base_count; total++)
		names[total] = base[total];
	for (index = 0U; index < 2U; index++) {
		named = 0;
		for (other = 0U; other < total; other++) {
			differs = strcmp(names[other], wanted[index]);
			if (differs == 0)
				named = 1;
		}
		if (named)
			continue;
		names[total] = wanted[index];
		total++;
	}

	/* Succeeded: the names hold both. */
	*count = total;
	return 1;
}

/* Whether the device has both extensions that read images made on another device. */
static int
present_device_share(
	struct shell_present *present)
{
	VkExtensionProperties *properties;
	uint32_t count;
	uint32_t index;
	uint32_t found;
	VkResult result;
	int memory;
	int descriptors;

	/* The extensions of the device. */
	count = 0U;
	result = vkEnumerateDeviceExtensionProperties(present->physical, NULL, &count, NULL);
	if (result != VK_SUCCESS || count == 0U)
		return 0;
	properties = calloc(count, sizeof(properties[0]));
	if (properties == NULL)
		return 0;
	result = vkEnumerateDeviceExtensionProperties(present->physical, NULL, &count, properties);
	if (result != VK_SUCCESS) {
		free(properties);
		return 0;
	}

	/* Both of them. */
	found = 0U;
	for (index = 0U; index < count; index++) {
		memory = strcmp(properties[index].extensionName, VK_KHR_EXTERNAL_MEMORY_EXTENSION_NAME);
		descriptors = strcmp(properties[index].extensionName, VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME);
		if (memory == 0 || descriptors == 0)
			found++;
	}
	free(properties);
	if (found != 2U)
		return 0;

	/* Succeeded: the device can read such images. */
	return 1;
}
