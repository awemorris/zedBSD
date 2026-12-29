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
 * Owns the Vulkan instance, surface (or off-screen render target), device,
 * swapchain, frame synchronization slots, and the retirement list.  Drawing
 * commands are delegated to the registered rendering layers without knowing
 * pipelines, shaders, or textures.
 */

#include "vkrender-private.h"

#include <errno.h>
#include <stdlib.h>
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

/* Initial capacity of the retired Vulkan handle list. */
#define VKRENDER_RETIRED_INIT	64U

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

/*
 * Per-in-flight frame synchronization and command recording resources.
 *
 * Two slots alternate so the CPU records frame N+1 while the GPU finishes
 * frame N; submit_serial links retired resources to this slot's fence.
 */
struct vkrender_slot {
	VkCommandPool pool;
	VkCommandBuffer command;
	VkSemaphore acquired;
	VkFence fence;
	int submitted;
	uint64_t submit_serial;
};

/*
 * One retired Vulkan handle tuple waiting for its submit serial to finish.
 */
struct vkrender_retired {
	uint64_t serial;
	vkrender_retire_fn free_fn;
	uint64_t h1;
	uint64_t h2;
	uint64_t h3;
};

/*
 * The process-wide Vulkan renderer state.
 */
struct vkrender {
	struct vkrender_ctx ctx;
	void *host_context;
	int (*create_surface)(void *context, VkInstance instance, VkSurfaceKHR *surface);
	VkSurfaceKHR surface;
	VkSwapchainKHR swapchain;
	struct vkrender_target targets[VKRENDER_IMAGES_MAX];
	uint32_t target_count;

	/* Off-screen render target and host-visible readback buffer. */
	VkImage offscreen_image;
	VkDeviceMemory offscreen_memory;
	VkImageView offscreen_view;
	VkFramebuffer offscreen_framebuffer;
	VkBuffer readback_buffer;
	VkDeviceMemory readback_memory;
	void *readback_map;
	int offscreen_drawn;

	/* Two in-flight frame slots. */
	struct vkrender_slot slots[VKRENDER_FRAMES];

	/* Deferred handle destruction list ordered only by serial check. */
	struct vkrender_retired *retired;
	size_t retired_count;
	size_t retired_cap;

	/* Set when the swapchain or off-screen target must be made again. */
	int stale;

	/* Set once a suboptimal swapchain has been made again. */
	int suboptimal_done;

	/* Number of device/surface recoveries attempted in this init lifetime. */
	int recovery_count;

	/* Set when a fence wait timed out so cleanup leaves Vulkan handles intact. */
	int hung;

	/* Snapshot metadata for skipping identical frames when all layers agree. */
	int last_shown_valid;
	int last_screen_w;
	int last_screen_h;
	uint32_t last_extent_w;
	uint32_t last_extent_h;
	int last_view_x;
	int last_view_y;
	int last_view_w;
	int last_view_h;

	/* What became of the last frame. */
	struct vkrender_frame frame;
};

/* The ordered list of rendering layers driven by vkrender.c. */
static const struct vkrender_layer *const render_layers[] = {
	&vkdraw_layer
};

#define VKRENDER_LAYER_COUNT	(sizeof(render_layers) / sizeof(render_layers[0]))

/*
 * Monotonic device epoch across vulkan_init() cycles so cached texture
 * context IDs from a destroyed renderer never match a new one.
 */
static int render_context_epoch;

/* The one renderer of the process. */
static struct vkrender render;

/* Optional Vulkan call overrides installed by host tests. */
static struct vkrender_ops render_ops;

static int create_instance(const struct vkrender_host *host);
static int choose_device(void);
static int create_device(void);
static int choose_format(void);
static int create_pass(void);
static int create_commands(void);
static int create_swapchain(void);
static int create_targets(void);
static void destroy_targets(void);
static int create_offscreen(void);
static void destroy_offscreen(void);
static int wait_slot_result(struct vkrender_slot *slot, VkResult *result_out);
static int wait_all_slots_result(VkResult *result_out);
static int wait_all_slots(void);
static void poll_other_slots(void);
static int is_device_lost(void);
static int recover_device(void);
static int all_layers_same(void);
static void remember_shown_frame(void);
static void destroy_device_objects(void);
static int record_frame(struct vkrender_slot *slot, VkFramebuffer framebuffer);
static int submit_surface_frame(struct vkrender_slot *slot, uint32_t image);
static int submit_offscreen_frame(struct vkrender_slot *slot);
static int present_frame(uint32_t image, int *lost_out);
static int create_layers(void);
static void destroy_layers(void);
static uint64_t clock_us(void);
static VkResult call_create_instance(const VkInstanceCreateInfo *info, VkInstance *out);
static VkResult call_create_device(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, VkDevice *out);
static VkResult call_wait_for_fences(VkDevice device, uint32_t count, const VkFence *fences, VkBool32 wait_all, uint64_t timeout);
static VkResult call_acquire_next_image(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t *image);
static VkResult call_queue_submit(VkQueue queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);
static VkResult call_queue_present(VkQueue queue, const VkPresentInfoKHR *info);
static VkResult call_queue_wait_idle(VkQueue queue);
static VkResult call_device_wait_idle(VkDevice device);

/*
 * Makes the Vulkan objects for the caller's surface or an off-screen target.
 *
 * When host->create_surface is NULL, renders into an off-screen image so
 * tests can inspect pixels via vulkan_read_pixels().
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

	/* Rejects missing host parameters or non-positive logical dimensions. */
	if (host == NULL || screen_w <= 0 || screen_h <= 0)
		return EINVAL;

	/* Nothing is owned yet; advance the device epoch across re-inits. */
	memset(&render, 0, sizeof(render));
	render_context_epoch++;
	if (render_context_epoch <= 0)
		render_context_epoch = 1;
	render.ctx.context_id = render_context_epoch;
	render.host_context = host->context;
	render.create_surface = host->create_surface;

	/* Records logical and physical sizes; viewport fills the target by default. */
	render.ctx.screen_w = screen_w;
	render.ctx.screen_h = screen_h;
	render.ctx.pixel_w = pixel_w;
	render.ctx.pixel_h = pixel_h;
	render.ctx.view_w = pixel_w;
	render.ctx.view_h = pixel_h;

	/* Selects off-screen mode when the caller gives no surface factory. */
	if (host->create_surface == NULL)
		render.ctx.offscreen = 1;

	/* Creates the Vulkan instance with the surface extensions the host needs. */
	error = create_instance(host);
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* Creates the window surface when rendering on-screen. */
	if (render.ctx.offscreen == 0) {
		error = host->create_surface(host->context, render.ctx.instance, &render.surface);
		if (error != 0) {
			vulkan_cleanup();
			return error;
		}
	}

	/* Selects a capable device and creates its logical device and queue. */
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

	/* Picks the color format and creates the render pass. */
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

	/* Creates the two in-flight frame synchronization and command slots. */
	error = create_commands();
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* Creates either the swapchain or the off-screen render target. */
	if (render.ctx.offscreen == 0) {
		error = create_swapchain();
	} else {
		error = create_offscreen();
	}
	if (error != 0) {
		vulkan_cleanup();
		return error;
	}

	/* Initializes each rendering layer against the ready device and pass. */
	error = create_layers();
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
	VkResult wait_res;
	int error;

	/* Leaves Vulkan objects untouched after a GPU hang so exit reclaims them. */
	if (render.hung != 0)
		return;

	/* Releases device-owned resources once no submitted frame remains in flight. */
	if (render.ctx.device != VK_NULL_HANDLE) {
		/* A hung GPU keeps its objects so the kernel reclaims them on exit. */
		wait_res = VK_SUCCESS;
		error = wait_all_slots_result(&wait_res);
		if (error != 0 && wait_res == VK_TIMEOUT) {
			render.hung = 1;
			return;
		}

		/* Waits for any pending presentation unless the device is already lost. */
		if (error == 0)
			(void)call_device_wait_idle(render.ctx.device);

		/* Reaps every retired resource now that the GPU is idle or lost. */
		render.ctx.done_serial = UINT64_MAX;
		vkrender_reap();
		free(render.retired);
		render.retired = NULL;
		render.retired_count = 0U;
		render.retired_cap = 0U;

		/* Tears down rendering layers and device objects. */
		destroy_device_objects();
	} else {
		/* Frees CPU-side retirement array if cleanup ran after a partial init. */
		free(render.retired);
		render.retired = NULL;
	}

	/* Releases the surface and the instance. */
	if (render.surface != VK_NULL_HANDLE)
		vkDestroySurfaceKHR(render.ctx.instance, render.surface, NULL);
	if (render.ctx.instance != VK_NULL_HANDLE)
		vkDestroyInstance(render.ctx.instance, NULL);

	/* Nothing is owned any more. */
	memset(&render, 0, sizeof(render));
}

/*
 * Takes a new size of the surface or off-screen target.
 */
int
vulkan_resize(
	int pixel_w,
	int pixel_h)
{
	/* The next vulkan_begin() rebuilds the target at the new size. */
	render.ctx.pixel_w = pixel_w;
	render.ctx.pixel_h = pixel_h;
	render.stale = 1;
	render.suboptimal_done = 0;
	render.last_shown_valid = 0;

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
	/* Invalidates the remembered frame only when the viewport rectangle changes. */
	if (x != render.ctx.view_x ||
	    y != render.ctx.view_y ||
	    w != render.ctx.view_w ||
	    h != render.ctx.view_h)
		render.last_shown_valid = 0;

	render.ctx.view_x = x;
	render.ctx.view_y = y;
	render.ctx.view_w = w;
	render.ctx.view_h = h;
}

/*
 * Starts a frame, waiting on the current slot's fence and reaping retired objects.
 */
int
vulkan_begin(void)
{
	struct vkrender_slot *slot;
	VkResult wait_res;
	size_t i;
	int error;

	/* Refuses to draw without a device or after a GPU hang. */
	if (render.ctx.device == VK_NULL_HANDLE || render.hung != 0)
		return render.hung != 0 ? EIO : EINVAL;

	/* Waits for the previous submission on this slot before reusing its buffers. */
	slot = &render.slots[render.ctx.frame_index];
	wait_res = VK_SUCCESS;
	error = wait_slot_result(slot, &wait_res);
	if (error != 0) {
		render.last_shown_valid = 0;
		if (wait_res == VK_TIMEOUT) {
			render.hung = 1;
			return EIO;
		}
		if (wait_res == VK_ERROR_DEVICE_LOST || is_device_lost() != 0) {
			error = recover_device();
			if (error != 0)
				return error;
		} else {
			return EIO;
		}
	}

	/* Checks whether the other slot has finished without blocking on it. */
	poll_other_slots();

	/* Frees any retired Vulkan resources whose frame fence has completed. */
	vkrender_reap();

	/* Recreates the swapchain or off-screen target after a resize or out-of-date. */
	if (render.stale != 0) {
		render.last_shown_valid = 0;
		wait_res = VK_SUCCESS;
		error = wait_all_slots_result(&wait_res);
		if (error != 0) {
			if (wait_res == VK_TIMEOUT) {
				render.hung = 1;
				return EIO;
			}
			if (wait_res == VK_ERROR_DEVICE_LOST || is_device_lost() != 0) {
				error = recover_device();
				if (error != 0)
					return error;
			} else {
				return EIO;
			}
		} else {
			vkrender_reap();

			render.stale = 0;
			if (render.ctx.offscreen == 0) {
				error = create_swapchain();
			} else {
				error = create_offscreen();
			}
			if (error != 0) {
				if (is_device_lost() != 0) {
					error = recover_device();
					if (error != 0)
						return error;
				} else {
					return error;
				}
			} else {
				/* Notifies each layer of the new target dimensions. */
				for (i = 0U; i < VKRENDER_LAYER_COUNT; i++) {
					if (render_layers[i]->resize != NULL) {
						error = render_layers[i]->resize(&render.ctx,
										 render.ctx.extent.width,
										 render.ctx.extent.height);
						if (error != 0)
							return error;
					}
				}
			}
		}
	}

	/* Advances the monotonic frame serial and resets each layer for this frame. */
	render.ctx.frame_serial++;
	render.ctx.in_frame = 1;
	for (i = 0U; i < VKRENDER_LAYER_COUNT; i++) {
		if (render_layers[i]->begin != NULL) {
			error = render_layers[i]->begin(&render.ctx);
			if (error != 0)
				return error;
		}
	}

	/* Succeeded: the frame may be drawn. */
	return 0;
}

/*
 * Records, submits, and presents the current frame.
 */
int
vulkan_end(void)
{
	struct vkrender_slot *slot;
	VkFramebuffer framebuffer;
	VkResult result;
	uint64_t before;
	uint32_t image;
	size_t i;
	int lost;
	int error;

	/* Marks the end of draw collection and defaults the report to dropped. */
	render.ctx.in_frame = 0;
	memset(&render.frame, 0, sizeof(render.frame));
	render.frame.outcome = VKRENDER_DROPPED;

	/* Refuses to proceed after a GPU hang. */
	if (render.hung != 0 || render.ctx.device == VK_NULL_HANDLE)
		return EIO;

	/* A zero-sized target has nothing to render into. */
	if (render.ctx.offscreen == 0 && render.swapchain == VK_NULL_HANDLE) {
		render.last_shown_valid = 0;
		return 0;
	}
	if (render.ctx.offscreen != 0 && render.offscreen_image == VK_NULL_HANDLE) {
		render.last_shown_valid = 0;
		return 0;
	}

	/* Skips GPU work when all layers match the last cleanly presented frame. */
	if (render.last_shown_valid != 0 &&
	    render.stale == 0 &&
	    render.ctx.screen_w == render.last_screen_w &&
	    render.ctx.screen_h == render.last_screen_h &&
	    render.ctx.extent.width == render.last_extent_w &&
	    render.ctx.extent.height == render.last_extent_h &&
	    render.ctx.view_x == render.last_view_x &&
	    render.ctx.view_y == render.last_view_y &&
	    render.ctx.view_w == render.last_view_w &&
	    render.ctx.view_h == render.last_view_h &&
	    all_layers_same() != 0) {
		render.frame.outcome = VKRENDER_SKIPPED;
		return 0;
	}

	slot = &render.slots[render.ctx.frame_index];
	image = 0U;

	/* Acquires the next swapchain image when drawing on-screen. */
	if (render.ctx.offscreen == 0) {
		before = clock_us();
		result = call_acquire_next_image(render.ctx.device,
						 render.swapchain,
						 VKRENDER_ACQUIRE_TIMEOUT,
						 slot->acquired,
						 VK_NULL_HANDLE,
						 &image);
		render.frame.acquire_us = (uint32_t)(clock_us() - before);
		if (result == VK_TIMEOUT || result == VK_NOT_READY) {
			render.frame.timed_out = true;
			render.last_shown_valid = 0;
			return 0;
		}

		/* A stale swapchain is rebuilt at the next vulkan_begin(). */
		if (result == VK_ERROR_OUT_OF_DATE_KHR) {
			render.stale = 1;
			render.last_shown_valid = 0;
			return 0;
		}

		if (result != VK_SUCCESS && result != VK_SUBOPTIMAL_KHR) {
			render.last_shown_valid = 0;
			if (result == VK_ERROR_DEVICE_LOST ||
			    result == VK_ERROR_SURFACE_LOST_KHR ||
			    is_device_lost() != 0)
				return recover_device();
			return EIO;
		}

		framebuffer = render.targets[image].framebuffer;
	} else {
		framebuffer = render.offscreen_framebuffer;
	}

	/* Records texture copies and all layer draws into the slot's command buffer. */
	error = record_frame(slot, framebuffer);
	if (error != 0) {
		render.last_shown_valid = 0;
		if (is_device_lost() != 0)
			return recover_device();
		return error;
	}

	/* Submits the recorded frame to the graphics queue. */
	if (render.ctx.offscreen == 0) {
		error = submit_surface_frame(slot, image);
	} else {
		error = submit_offscreen_frame(slot);
	}

	/* Notifies layers whether submission succeeded so uploads are cleared only on success. */
	for (i = 0U; i < VKRENDER_LAYER_COUNT; i++) {
		if (render_layers[i]->commit != NULL)
			render_layers[i]->commit(&render.ctx, error == 0);
	}

	/* Any submission failure enters recovery because the fence and semaphore state is broken. */
	if (error != 0) {
		render.last_shown_valid = 0;
		return recover_device();
	}

	/* Off-screen frames are complete as soon as the submission is accepted. */
	if (render.ctx.offscreen != 0) {
		render.frame.outcome = VKRENDER_SHOWN;
		render.offscreen_drawn = 1;
		remember_shown_frame();
		return 0;
	}

	/* Presents the swapchain image to the compositor. */
	lost = 0;
	error = present_frame(image, &lost);
	if (error != 0) {
		render.last_shown_valid = 0;
		if (lost != 0)
			return recover_device();
		return error;
	}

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
 * Reads the off-screen rendered pixels back into the caller's buffer.
 *
 * Returns ENOTSUP when initialized with a surface, or EINVAL when no
 * off-screen frame has been drawn yet.
 */
int
vulkan_read_pixels(
	uint32_t *rgba)
{
	struct vkrender_slot *slot;
	VkCommandBufferBeginInfo begin;
	VkBufferImageCopy region;
	VkSubmitInfo submit;
	VkResult result;
	size_t bytes;
	int error;

	/* Rejects uninitialized renderer, hung state, or surface mode. */
	if (render.hung != 0)
		return EIO;
	if (render.ctx.device == VK_NULL_HANDLE)
		return EINVAL;
	if (render.ctx.offscreen == 0)
		return ENOTSUP;
	if (rgba == NULL || render.offscreen_drawn == 0 || render.offscreen_image == VK_NULL_HANDLE)
		return EINVAL;

	/* Waits until all submitted drawing frames finish writing the image. */
	error = wait_all_slots();
	if (error != 0)
		return error;
	vkrender_reap();

	/* Records a one-time copy from the off-screen image to the host buffer. */
	slot = &render.slots[render.ctx.frame_index];
	result = vkResetCommandBuffer(slot->command, 0U);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(slot->command, &begin);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&region, 0, sizeof(region));
	region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	region.imageSubresource.layerCount = 1U;
	region.imageExtent.width = render.ctx.extent.width;
	region.imageExtent.height = render.ctx.extent.height;
	region.imageExtent.depth = 1U;
	vkCmdCopyImageToBuffer(slot->command,
			       render.offscreen_image,
			       VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
			       render.readback_buffer,
			       1U,
			       &region);

	result = vkEndCommandBuffer(slot->command);
	if (result != VK_SUCCESS)
		return EIO;

	/* Submits the copy and waits for the host-coherent mapping to settle. */
	result = vkResetFences(render.ctx.device, 1U, &slot->fence);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &slot->command;
	result = call_queue_submit(render.ctx.queue, 1U, &submit, slot->fence);
	if (result != VK_SUCCESS)
		return EIO;

	result = call_wait_for_fences(render.ctx.device, 1U, &slot->fence, VK_TRUE, VKRENDER_FENCE_TIMEOUT);
	if (result != VK_SUCCESS)
		return EIO;

	/* Copies the tightly packed pixel rows into the caller's array. */
	bytes = (size_t)render.ctx.extent.width * (size_t)render.ctx.extent.height * 4U;
	memcpy(rgba, render.readback_map, bytes);

	/* Succeeded: pixels reflect the last off-screen frame. */
	return 0;
}

/*
 * Installs replaceable Vulkan entry points for host fault-injection tests.
 *
 * Passing NULL clears all overrides back to the real Vulkan functions.
 */
void
vkrender_set_ops(
	const struct vkrender_ops *ops)
{
	if (ops == NULL) {
		memset(&render_ops, 0, sizeof(render_ops));
		return;
	}

	render_ops = *ops;
}

/*
 * Returns the process's shared renderer context for rendering layers.
 */
struct vkrender_ctx *
vkrender_context(void)
{
	return &render.ctx;
}

/*
 * Finds a memory type index supporting type_bits and all wanted flags.
 */
int
vkrender_find_memory_type(
	uint32_t type_bits,
	VkMemoryPropertyFlags wanted,
	uint32_t *index_out)
{
	uint32_t i;

	/* Scans device memory types in order for the first matching slot. */
	for (i = 0U; i < render.ctx.mem_props.memoryTypeCount; i++) {
		if ((type_bits & (1U << i)) != 0U &&
		    (render.ctx.mem_props.memoryTypes[i].propertyFlags & wanted) == wanted) {
			*index_out = i;
			return 0;
		}
	}

	/* No matching memory type exists on this device. */
	return ENODEV;
}

/*
 * Schedules Vulkan handles to be released once submit_serial has completed.
 */
int
vkrender_retire(
	uint64_t serial,
	vkrender_retire_fn fn,
	uint64_t h1,
	uint64_t h2,
	uint64_t h3)
{
	struct vkrender_retired *grown;
	size_t new_cap;

	/* Nothing to destroy when no device or callback is present. */
	if (fn == NULL || render.ctx.device == VK_NULL_HANDLE)
		return 0;

	/* Releases immediately when the GPU has already passed that serial. */
	if (serial <= render.ctx.done_serial) {
		fn(render.ctx.device, h1, h2, h3);
		return 0;
	}

	/* Grows the retirement queue when full; falls back to synchronous wait on OOM. */
	if (render.retired_count == render.retired_cap) {
		new_cap = render.retired_cap == 0U ? VKRENDER_RETIRED_INIT : render.retired_cap * 2U;
		grown = realloc(render.retired, new_cap * sizeof(*grown));
		if (grown == NULL) {
			(void)wait_all_slots();
			vkrender_reap();
			fn(render.ctx.device, h1, h2, h3);
			return 0;
		}
		render.retired = grown;
		render.retired_cap = new_cap;
	}

	/* Appends the retired entry for future reaping. */
	render.retired[render.retired_count].serial = serial;
	render.retired[render.retired_count].free_fn = fn;
	render.retired[render.retired_count].h1 = h1;
	render.retired[render.retired_count].h2 = h2;
	render.retired[render.retired_count].h3 = h3;
	render.retired_count++;

	/* Succeeded: handles will be freed after their submit completes. */
	return 0;
}

/*
 * Destroys all retired entries whose submit serial has completed.
 */
void
vkrender_reap(void)
{
	size_t i;
	size_t kept;

	/* Without a device no retired handles can be freed. */
	if (render.ctx.device == VK_NULL_HANDLE)
		return;

	/* Reaps completed entries and compacts the remaining ones in place. */
	kept = 0U;
	for (i = 0U; i < render.retired_count; i++) {
		if (render.retired[i].serial <= render.ctx.done_serial) {
			render.retired[i].free_fn(render.ctx.device,
						  render.retired[i].h1,
						  render.retired[i].h2,
						  render.retired[i].h3);
			continue;
		}

		render.retired[kept] = render.retired[i];
		kept++;
	}

	render.retired_count = kept;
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
	result = call_create_instance(&info, &render.ctx.instance);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the instance is made. */
	return 0;
}

/* Picks the first device with a graphics queue (and surface support when on-screen). */
static int
choose_device(void)
{
	VkPhysicalDevice devices[VKRENDER_DEVICES_MAX];
	VkQueueFamilyProperties families[VKRENDER_FAMILIES_MAX];
	VkPhysicalDeviceProperties props;
	uint32_t device_count;
	uint32_t family_count;
	uint32_t i;
	uint32_t family;
	VkBool32 supported;
	VkResult result;

	/* Enumerates up to VKRENDER_DEVICES_MAX physical devices. */
	device_count = VKRENDER_DEVICES_MAX;
	result = vkEnumeratePhysicalDevices(render.ctx.instance, &device_count, devices);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EIO;

	/* Looks at each device's queue families in turn. */
	for (i = 0U; i < device_count; i++) {
		family_count = VKRENDER_FAMILIES_MAX;
		vkGetPhysicalDeviceQueueFamilyProperties(devices[i], &family_count, families);

		/* Picks the first graphics family (supporting presentation when on-screen). */
		for (family = 0U; family < family_count; family++) {
			if ((families[family].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0U)
				continue;

			if (render.ctx.offscreen == 0) {
				supported = VK_FALSE;
				result = vkGetPhysicalDeviceSurfaceSupportKHR(devices[i],
									     family,
									     render.surface,
									     &supported);
				if (result != VK_SUCCESS || supported == VK_FALSE)
					continue;
			}

			render.ctx.physical = devices[i];
			render.ctx.family = family;
			vkGetPhysicalDeviceProperties(devices[i], &props);
			render.ctx.max_image_dim = props.limits.maxImageDimension2D;
			vkGetPhysicalDeviceMemoryProperties(devices[i], &render.ctx.mem_props);
			return 0;
		}
	}

	/* No device can render for this mode. */
	return ENODEV;
}

/* Makes the logical device and retrieves its queue. */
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
	queue.queueFamilyIndex = render.ctx.family;
	queue.queueCount = 1U;
	queue.pQueuePriorities = &priority;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
	info.queueCreateInfoCount = 1U;
	info.pQueueCreateInfos = &queue;
	if (render.ctx.offscreen == 0) {
		info.enabledExtensionCount = 1U;
		info.ppEnabledExtensionNames = extensions;
	}
	result = call_create_device(render.ctx.physical, &info, &render.ctx.device);
	if (result != VK_SUCCESS)
		return EIO;

	vkGetDeviceQueue(render.ctx.device, render.ctx.family, 0U, &render.ctx.queue);

	/* Succeeded: the device and its queue are ready. */
	return 0;
}

/* Picks an 8-bit UNORM format matching the surface or off-screen pixel order. */
static int
choose_format(void)
{
	VkSurfaceFormatKHR formats[VKRENDER_FORMATS_MAX];
	uint32_t count;
	uint32_t i;
	uint16_t endian_probe;
	int order_rgba;
	int big_endian;
	VkResult result;

	/* Off-screen mode uses the same format as StratoHAL pixel memory. */
	if (render.ctx.offscreen != 0) {
		endian_probe = 1U;
		order_rgba = (hal_make_pixel(0U, 255U, 0U, 0U) == 255U) ? 1 : 0;
		big_endian = (*((const uint8_t *)&endian_probe) == 0U) ? 1 : 0;
		render.ctx.color_format = vkrender_choose_texture_format(order_rgba, big_endian);
		if (render.ctx.color_format == VK_FORMAT_UNDEFINED)
			return ENOTSUP;

		return 0;
	}

	count = VKRENDER_FORMATS_MAX;
	result = vkGetPhysicalDeviceSurfaceFormatsKHR(render.ctx.physical, render.surface, &count, formats);
	if (result != VK_SUCCESS && result != VK_INCOMPLETE)
		return EIO;
	if (count == 0U)
		return EIO;

	/* Looks for one of the two 8-bit UNORM byte orders. */
	for (i = 0U; i < count; i++) {
		if (formats[i].format == VK_FORMAT_B8G8R8A8_UNORM ||
		    formats[i].format == VK_FORMAT_R8G8B8A8_UNORM) {
			render.ctx.color_format = formats[i].format;
			return 0;
		}
	}

	/* A surface that leaves the format open takes BGRA. */
	render.ctx.color_format = formats[0].format;
	if (formats[0].format == VK_FORMAT_UNDEFINED)
		render.ctx.color_format = VK_FORMAT_B8G8R8A8_UNORM;

	/* Succeeded: the format is chosen. */
	return 0;
}

/* Makes the render pass that clears the target and leaves it ready to present or copy. */
static int
create_pass(void)
{
	VkAttachmentDescription attachment;
	VkAttachmentReference reference;
	VkSubpassDescription subpass;
	VkSubpassDependency dependencies[2];
	VkRenderPassCreateInfo info;
	uint32_t dep_count;
	VkResult result;

	memset(&attachment, 0, sizeof(attachment));
	attachment.format = render.ctx.color_format;
	attachment.samples = VK_SAMPLE_COUNT_1_BIT;
	attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (render.ctx.offscreen != 0) {
		attachment.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	} else {
		attachment.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
	}

	memset(&reference, 0, sizeof(reference));
	reference.attachment = 0U;
	reference.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;

	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1U;
	subpass.pColorAttachments = &reference;

	/* Ensures color attachment writes wait for prior color output / acquire. */
	memset(dependencies, 0, sizeof(dependencies));
	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].dstSubpass = 0U;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dep_count = 1U;

	/* Off-screen targets synchronize color writes before readback transfer. */
	if (render.ctx.offscreen != 0) {
		dependencies[1].srcSubpass = 0U;
		dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
		dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		dependencies[1].dstStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
		dependencies[1].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
		dep_count = 2U;
	}

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	info.attachmentCount = 1U;
	info.pAttachments = &attachment;
	info.subpassCount = 1U;
	info.pSubpasses = &subpass;
	info.dependencyCount = dep_count;
	info.pDependencies = dependencies;
	result = vkCreateRenderPass(render.ctx.device, &info, NULL, &render.ctx.pass);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the pass is made. */
	return 0;
}

/* Makes the command pools, command buffers, acquire semaphores, and fences for both slots. */
static int
create_commands(void)
{
	VkCommandPoolCreateInfo pool;
	VkCommandBufferAllocateInfo allocate;
	VkSemaphoreCreateInfo semaphore;
	VkFenceCreateInfo fence;
	VkResult result;
	uint32_t i;

	/* Allocates independent per-slot synchronization and command pools. */
	for (i = 0U; i < VKRENDER_FRAMES; i++) {
		memset(&pool, 0, sizeof(pool));
		pool.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
		pool.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
		pool.queueFamilyIndex = render.ctx.family;
		result = vkCreateCommandPool(render.ctx.device, &pool, NULL, &render.slots[i].pool);
		if (result != VK_SUCCESS)
			return EIO;

		memset(&allocate, 0, sizeof(allocate));
		allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
		allocate.commandPool = render.slots[i].pool;
		allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
		allocate.commandBufferCount = 1U;
		result = vkAllocateCommandBuffers(render.ctx.device, &allocate, &render.slots[i].command);
		if (result != VK_SUCCESS)
			return EIO;

		memset(&semaphore, 0, sizeof(semaphore));
		semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		result = vkCreateSemaphore(render.ctx.device, &semaphore, NULL, &render.slots[i].acquired);
		if (result != VK_SUCCESS)
			return EIO;

		memset(&fence, 0, sizeof(fence));
		fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
		result = vkCreateFence(render.ctx.device, &fence, NULL, &render.slots[i].fence);
		if (result != VK_SUCCESS)
			return EIO;
	}

	/* Succeeded: frames can be recorded. */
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

	result = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(render.ctx.physical, render.surface, &capabilities);
	if (result != VK_SUCCESS)
		return EIO;

	/* A surface that leaves its size open takes the caller's, within its limits. */
	extent = capabilities.currentExtent;
	if (extent.width == 0xffffffffU) {
		extent.width = render.ctx.pixel_w > 0 ? (uint32_t)render.ctx.pixel_w : 0U;
		extent.height = render.ctx.pixel_h > 0 ? (uint32_t)render.ctx.pixel_h : 0U;
		if (extent.width > capabilities.maxImageExtent.width)
			extent.width = capabilities.maxImageExtent.width;
		if (extent.height > capabilities.maxImageExtent.height)
			extent.height = capabilities.maxImageExtent.height;
	}

	/*
	 * The frame fences guarantee drawing is done, while a present may still
	 * read an image's semaphore.  Ensure the queue is idle before destroying
	 * swapchain targets.
	 */
	if (render.target_count != 0U) {
		result = call_queue_wait_idle(render.ctx.queue);
		if (result != VK_SUCCESS)
			return EIO;
	}

	/* Releases the old targets and hands the old chain to the replacement. */
	destroy_targets();
	old = render.swapchain;
	render.swapchain = VK_NULL_HANDLE;

	/* A surface of no size has no chain until its size changes. */
	if (extent.width == 0U || extent.height == 0U) {
		render.ctx.extent.width = 0U;
		render.ctx.extent.height = 0U;
		if (old != VK_NULL_HANDLE)
			vkDestroySwapchainKHR(render.ctx.device, old, NULL);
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
	info.imageFormat = render.ctx.color_format;
	info.imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
	info.imageExtent = extent;
	info.imageArrayLayers = 1U;
	info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
	info.preTransform = capabilities.currentTransform;
	info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
	if ((capabilities.supportedCompositeAlpha & VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR) == 0U)
		info.compositeAlpha = VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR;
	info.presentMode = VK_PRESENT_MODE_FIFO_KHR;
	info.clipped = VK_TRUE;
	info.oldSwapchain = old;
	result = vkCreateSwapchainKHR(render.ctx.device, &info, NULL, &render.swapchain);

	/* The old chain goes whether or not the new one was made. */
	if (old != VK_NULL_HANDLE)
		vkDestroySwapchainKHR(render.ctx.device, old, NULL);
	if (result != VK_SUCCESS) {
		render.swapchain = VK_NULL_HANDLE;
		return EIO;
	}

	render.ctx.extent = extent;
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
	result = vkGetSwapchainImagesKHR(render.ctx.device, render.swapchain, &count, images);
	if (result != VK_SUCCESS)
		return EIO;

	/* Creates per-image views, framebuffers, and presentation semaphores. */
	for (i = 0U; i < count; i++) {
		render.target_count = i + 1U;

		memset(&view, 0, sizeof(view));
		view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
		view.image = images[i];
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.format = render.ctx.color_format;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		view.subresourceRange.levelCount = 1U;
		view.subresourceRange.layerCount = 1U;
		result = vkCreateImageView(render.ctx.device, &view, NULL, &render.targets[i].view);
		if (result != VK_SUCCESS)
			return EIO;

		memset(&framebuffer, 0, sizeof(framebuffer));
		framebuffer.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
		framebuffer.renderPass = render.ctx.pass;
		framebuffer.attachmentCount = 1U;
		framebuffer.pAttachments = &render.targets[i].view;
		framebuffer.width = render.ctx.extent.width;
		framebuffer.height = render.ctx.extent.height;
		framebuffer.layers = 1U;
		result = vkCreateFramebuffer(render.ctx.device, &framebuffer, NULL, &render.targets[i].framebuffer);
		if (result != VK_SUCCESS)
			return EIO;

		memset(&semaphore, 0, sizeof(semaphore));
		semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
		result = vkCreateSemaphore(render.ctx.device, &semaphore, NULL, &render.targets[i].rendered);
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
	for (i = 0U; i < render.target_count; i++) {
		if (render.targets[i].rendered != VK_NULL_HANDLE)
			vkDestroySemaphore(render.ctx.device, render.targets[i].rendered, NULL);
		if (render.targets[i].framebuffer != VK_NULL_HANDLE)
			vkDestroyFramebuffer(render.ctx.device, render.targets[i].framebuffer, NULL);
		if (render.targets[i].view != VK_NULL_HANDLE)
			vkDestroyImageView(render.ctx.device, render.targets[i].view, NULL);
		memset(&render.targets[i], 0, sizeof(render.targets[i]));
	}

	render.target_count = 0U;
}

/* Creates the off-screen render target image, framebuffer, and host readback buffer. */
static int
create_offscreen(void)
{
	VkImageCreateInfo image_info;
	VkImageViewCreateInfo view_info;
	VkFramebufferCreateInfo fb_info;
	VkBufferCreateInfo buf_info;
	VkMemoryRequirements req;
	VkMemoryAllocateInfo alloc;
	uint32_t mem_index;
	VkResult result;
	int error;

	/* Replaces any existing off-screen objects. */
	destroy_offscreen();

	/* Zero-sized target draws nothing until resized to positive dimensions. */
	if (render.ctx.pixel_w <= 0 || render.ctx.pixel_h <= 0) {
		render.ctx.extent.width = 0U;
		render.ctx.extent.height = 0U;
		return 0;
	}

	render.ctx.extent.width = (uint32_t)render.ctx.pixel_w;
	render.ctx.extent.height = (uint32_t)render.ctx.pixel_h;

	/* Creates the optimal off-screen color image. */
	memset(&image_info, 0, sizeof(image_info));
	image_info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	image_info.imageType = VK_IMAGE_TYPE_2D;
	image_info.format = render.ctx.color_format;
	image_info.extent.width = render.ctx.extent.width;
	image_info.extent.height = render.ctx.extent.height;
	image_info.extent.depth = 1U;
	image_info.mipLevels = 1U;
	image_info.arrayLayers = 1U;
	image_info.samples = VK_SAMPLE_COUNT_1_BIT;
	image_info.tiling = VK_IMAGE_TILING_OPTIMAL;
	image_info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	image_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	image_info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vkCreateImage(render.ctx.device, &image_info, NULL, &render.offscreen_image);
	if (result != VK_SUCCESS)
		return EIO;

	vkGetImageMemoryRequirements(render.ctx.device, render.offscreen_image, &req);
	error = vkrender_find_memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &mem_index);
	if (error != 0)
		error = vkrender_find_memory_type(req.memoryTypeBits, 0U, &mem_index);
	if (error != 0)
		return error;

	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = mem_index;
	result = vkAllocateMemory(render.ctx.device, &alloc, NULL, &render.offscreen_memory);
	if (result != VK_SUCCESS)
		return EIO;

	result = vkBindImageMemory(render.ctx.device, render.offscreen_image, render.offscreen_memory, 0U);
	if (result != VK_SUCCESS)
		return EIO;

	/* Creates its image view and framebuffer. */
	memset(&view_info, 0, sizeof(view_info));
	view_info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view_info.image = render.offscreen_image;
	view_info.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view_info.format = render.ctx.color_format;
	view_info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view_info.subresourceRange.levelCount = 1U;
	view_info.subresourceRange.layerCount = 1U;
	result = vkCreateImageView(render.ctx.device, &view_info, NULL, &render.offscreen_view);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&fb_info, 0, sizeof(fb_info));
	fb_info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	fb_info.renderPass = render.ctx.pass;
	fb_info.attachmentCount = 1U;
	fb_info.pAttachments = &render.offscreen_view;
	fb_info.width = render.ctx.extent.width;
	fb_info.height = render.ctx.extent.height;
	fb_info.layers = 1U;
	result = vkCreateFramebuffer(render.ctx.device, &fb_info, NULL, &render.offscreen_framebuffer);
	if (result != VK_SUCCESS)
		return EIO;

	/* Creates and maps the host-visible readback buffer. */
	memset(&buf_info, 0, sizeof(buf_info));
	buf_info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	buf_info.size = (VkDeviceSize)render.ctx.extent.width * (VkDeviceSize)render.ctx.extent.height * 4U;
	buf_info.usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
	buf_info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
	result = vkCreateBuffer(render.ctx.device, &buf_info, NULL, &render.readback_buffer);
	if (result != VK_SUCCESS)
		return EIO;

	vkGetBufferMemoryRequirements(render.ctx.device, render.readback_buffer, &req);
	error = vkrender_find_memory_type(req.memoryTypeBits,
					  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
					  &mem_index);
	if (error != 0)
		return error;

	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = req.size;
	alloc.memoryTypeIndex = mem_index;
	result = vkAllocateMemory(render.ctx.device, &alloc, NULL, &render.readback_memory);
	if (result != VK_SUCCESS)
		return EIO;

	result = vkBindBufferMemory(render.ctx.device, render.readback_buffer, render.readback_memory, 0U);
	if (result != VK_SUCCESS)
		return EIO;

	result = vkMapMemory(render.ctx.device, render.readback_memory, 0U, VK_WHOLE_SIZE, 0U, &render.readback_map);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: off-screen target and readback buffer are ready. */
	return 0;
}

/* Releases the off-screen target image, framebuffer, and readback buffer. */
static void
destroy_offscreen(void)
{
	if (render.readback_map != NULL) {
		vkUnmapMemory(render.ctx.device, render.readback_memory);
		render.readback_map = NULL;
	}
	if (render.readback_buffer != VK_NULL_HANDLE) {
		vkDestroyBuffer(render.ctx.device, render.readback_buffer, NULL);
		render.readback_buffer = VK_NULL_HANDLE;
	}
	if (render.readback_memory != VK_NULL_HANDLE) {
		vkFreeMemory(render.ctx.device, render.readback_memory, NULL);
		render.readback_memory = VK_NULL_HANDLE;
	}
	if (render.offscreen_framebuffer != VK_NULL_HANDLE) {
		vkDestroyFramebuffer(render.ctx.device, render.offscreen_framebuffer, NULL);
		render.offscreen_framebuffer = VK_NULL_HANDLE;
	}
	if (render.offscreen_view != VK_NULL_HANDLE) {
		vkDestroyImageView(render.ctx.device, render.offscreen_view, NULL);
		render.offscreen_view = VK_NULL_HANDLE;
	}
	if (render.offscreen_image != VK_NULL_HANDLE) {
		vkDestroyImage(render.ctx.device, render.offscreen_image, NULL);
		render.offscreen_image = VK_NULL_HANDLE;
	}
	if (render.offscreen_memory != VK_NULL_HANDLE) {
		vkFreeMemory(render.ctx.device, render.offscreen_memory, NULL);
		render.offscreen_memory = VK_NULL_HANDLE;
	}
	render.offscreen_drawn = 0;
}

/* Waits up to the timeout until the given slot's submitted frame completes, reporting the VkResult. */
static int
wait_slot_result(
	struct vkrender_slot *slot,
	VkResult *result_out)
{
	VkResult result;

	*result_out = VK_SUCCESS;

	/* Nothing was submitted on this slot since it was last waited. */
	if (slot->submitted == 0)
		return 0;

	result = call_wait_for_fences(render.ctx.device, 1U, &slot->fence, VK_TRUE, VKRENDER_FENCE_TIMEOUT);
	*result_out = result;
	if (result != VK_SUCCESS)
		return EIO;

	slot->submitted = 0;
	if (slot->submit_serial > render.ctx.done_serial)
		render.ctx.done_serial = slot->submit_serial;

	/* Succeeded: the slot's resources are free for reuse. */
	return 0;
}

/* Waits for all submitted slots across the ring and records the failing VkResult if any. */
static int
wait_all_slots_result(
	VkResult *result_out)
{
	uint32_t i;
	int error;

	*result_out = VK_SUCCESS;
	for (i = 0U; i < VKRENDER_FRAMES; i++) {
		error = wait_slot_result(&render.slots[i], result_out);
		if (error != 0)
			return error;
	}

	return 0;
}

/* Waits for all submitted slots across the ring. */
static int
wait_all_slots(void)
{
	VkResult wait_res;

	return wait_all_slots_result(&wait_res);
}

/* Checks whether the device has been lost by waiting on the queue. */
static int
is_device_lost(void)
{
	VkResult result;

	if (render.ctx.device == VK_NULL_HANDLE || render.ctx.queue == VK_NULL_HANDLE)
		return 0;

	result = call_queue_wait_idle(render.ctx.queue);
	if (result == VK_ERROR_DEVICE_LOST)
		return 1;

	return 0;
}

/* Tears down device-owned objects while keeping the instance and CPU retirement array. */
static void
destroy_device_objects(void)
{
	uint32_t i;

	destroy_layers();

	destroy_targets();
	if (render.swapchain != VK_NULL_HANDLE) {
		vkDestroySwapchainKHR(render.ctx.device, render.swapchain, NULL);
		render.swapchain = VK_NULL_HANDLE;
	}
	destroy_offscreen();

	for (i = 0U; i < VKRENDER_FRAMES; i++) {
		if (render.slots[i].acquired != VK_NULL_HANDLE)
			vkDestroySemaphore(render.ctx.device, render.slots[i].acquired, NULL);
		if (render.slots[i].fence != VK_NULL_HANDLE)
			vkDestroyFence(render.ctx.device, render.slots[i].fence, NULL);
		if (render.slots[i].pool != VK_NULL_HANDLE)
			vkDestroyCommandPool(render.ctx.device, render.slots[i].pool, NULL);
		memset(&render.slots[i], 0, sizeof(render.slots[i]));
	}

	if (render.ctx.pass != VK_NULL_HANDLE) {
		vkDestroyRenderPass(render.ctx.device, render.ctx.pass, NULL);
		render.ctx.pass = VK_NULL_HANDLE;
	}

	vkDestroyDevice(render.ctx.device, NULL);
	render.ctx.device = VK_NULL_HANDLE;
	render.ctx.physical = VK_NULL_HANDLE;
	render.ctx.queue = VK_NULL_HANDLE;
}

/*
 * Rebuilds surface and device after a lost device/surface or failed submit.
 *
 * Allowed once per renderer init lifetime; a second failure returns EIO.
 */
static int
recover_device(void)
{
	VkResult wait_res;
	uint64_t saved_frame_serial;
	size_t i;
	int error;

	render.last_shown_valid = 0;

	/* Gives up permanently once one recovery has already been used. */
	if (render.recovery_count >= 1)
		return EIO;

	render.recovery_count++;
	saved_frame_serial = render.ctx.frame_serial;

	/* Drains any other in-flight slot before destroying the old device. */
	if (render.ctx.device != VK_NULL_HANDLE) {
		wait_res = VK_SUCCESS;
		error = wait_all_slots_result(&wait_res);
		if (error != 0 && wait_res == VK_TIMEOUT) {
			render.hung = 1;
			return EIO;
		}
		if (is_device_lost() == 0)
			(void)call_device_wait_idle(render.ctx.device);

		/* Reaps all retired handles tied to the dying device. */
		render.ctx.done_serial = UINT64_MAX;
		vkrender_reap();

		/* Notifies layers of device loss before tearing down the device. */
		for (i = VKRENDER_LAYER_COUNT; i > 0U; i--) {
			if (render_layers[i - 1U]->lost != NULL)
				render_layers[i - 1U]->lost(&render.ctx);
		}

		destroy_device_objects();
	}

	/* Drops the old surface so recovery rebuilds cleanly from the surface up. */
	if (render.surface != VK_NULL_HANDLE) {
		vkDestroySurfaceKHR(render.ctx.instance, render.surface, NULL);
		render.surface = VK_NULL_HANDLE;
	}

	/* Advances the context epoch so all cached textures re-upload on the new device. */
	render_context_epoch++;
	if (render_context_epoch <= 0)
		render_context_epoch = 1;
	render.ctx.context_id = render_context_epoch;
	render.ctx.frame_index = 0U;
	render.ctx.frame_serial = saved_frame_serial;
	render.ctx.submit_serial = 0U;
	render.ctx.done_serial = 0U;
	render.stale = 0;
	render.suboptimal_done = 0;

	/* Re-creates the surface when rendering on-screen. */
	if (render.ctx.offscreen == 0) {
		if (render.create_surface == NULL) {
			vulkan_cleanup();
			return EIO;
		}
		error = render.create_surface(render.host_context, render.ctx.instance, &render.surface);
		if (error != 0) {
			vulkan_cleanup();
			return EIO;
		}
	}

	/* Re-selects the physical device and creates a fresh logical device and targets. */
	error = choose_device();
	if (error != 0) {
		vulkan_cleanup();
		return EIO;
	}

	error = create_device();
	if (error != 0) {
		vulkan_cleanup();
		return EIO;
	}

	error = choose_format();
	if (error != 0) {
		vulkan_cleanup();
		return EIO;
	}

	error = create_pass();
	if (error != 0) {
		vulkan_cleanup();
		return EIO;
	}

	error = create_commands();
	if (error != 0) {
		vulkan_cleanup();
		return EIO;
	}

	if (render.ctx.offscreen == 0) {
		error = create_swapchain();
	} else {
		error = create_offscreen();
	}
	if (error != 0) {
		vulkan_cleanup();
		return EIO;
	}

	error = create_layers();
	if (error != 0) {
		vulkan_cleanup();
		return EIO;
	}

	/* Succeeded: the frame that failed was dropped and the next frame can draw. */
	return 0;
}

/* Returns non-zero only when every layer reports the current frame matches the previous shown frame. */
static int
all_layers_same(void)
{
	size_t i;

	for (i = 0U; i < VKRENDER_LAYER_COUNT; i++) {
		if (render_layers[i]->same == NULL)
			return 0;
		if (render_layers[i]->same(&render.ctx) == 0)
			return 0;
	}

	return 1;
}

/* Saves viewport and size metadata after a frame is cleanly presented or drawn off-screen. */
static void
remember_shown_frame(void)
{
	render.last_shown_valid = 1;
	render.last_screen_w = render.ctx.screen_w;
	render.last_screen_h = render.ctx.screen_h;
	render.last_extent_w = render.ctx.extent.width;
	render.last_extent_h = render.ctx.extent.height;
	render.last_view_x = render.ctx.view_x;
	render.last_view_y = render.ctx.view_y;
	render.last_view_w = render.ctx.view_w;
	render.last_view_h = render.ctx.view_h;
}

/* Checks non-current slots without waiting so completed retirements are reaped promptly. */
static void
poll_other_slots(void)
{
	uint32_t i;
	VkResult result;

	for (i = 0U; i < VKRENDER_FRAMES; i++) {
		if (i == render.ctx.frame_index || render.slots[i].submitted == 0)
			continue;

		result = vkGetFenceStatus(render.ctx.device, render.slots[i].fence);
		if (result == VK_SUCCESS) {
			render.slots[i].submitted = 0;
			if (render.slots[i].submit_serial > render.ctx.done_serial)
				render.ctx.done_serial = render.slots[i].submit_serial;
		}
	}
}

/* Records texture copies, clears the target to opaque black, and records all layer draws. */
static int
record_frame(
	struct vkrender_slot *slot,
	VkFramebuffer framebuffer)
{
	VkCommandBufferBeginInfo begin;
	VkRenderPassBeginInfo pass;
	VkClearValue clear;
	VkResult result;
	size_t i;
	int error;

	result = vkResetCommandBuffer(slot->command, 0U);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
	begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
	result = vkBeginCommandBuffer(slot->command, &begin);
	if (result != VK_SUCCESS)
		return EIO;

	/* Copies uploaded textures into GPU images before the render pass begins. */
	for (i = 0U; i < VKRENDER_LAYER_COUNT; i++) {
		if (render_layers[i]->prepare_copy != NULL) {
			error = render_layers[i]->prepare_copy(&render.ctx, slot->command);
			if (error != 0)
				return error;
		}
	}

	memset(&clear, 0, sizeof(clear));
	clear.color.float32[3] = 1.0f;
	memset(&pass, 0, sizeof(pass));
	pass.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	pass.renderPass = render.ctx.pass;
	pass.framebuffer = framebuffer;
	pass.renderArea.extent = render.ctx.extent;
	pass.clearValueCount = 1U;
	pass.pClearValues = &clear;
	vkCmdBeginRenderPass(slot->command, &pass, VK_SUBPASS_CONTENTS_INLINE);

	/* Records each layer's draw commands inside the render pass. */
	for (i = 0U; i < VKRENDER_LAYER_COUNT; i++) {
		if (render_layers[i]->record != NULL)
			render_layers[i]->record(&render.ctx, slot->command);
	}

	vkCmdEndRenderPass(slot->command);

	result = vkEndCommandBuffer(slot->command);
	if (result != VK_SUCCESS)
		return EIO;

	/* Succeeded: the frame's commands are recorded. */
	return 0;
}

/* Submits an acquired swapchain frame to the queue and advances the slot on success. */
static int
submit_surface_frame(
	struct vkrender_slot *slot,
	uint32_t image)
{
	VkSubmitInfo submit;
	VkPipelineStageFlags stage;
	VkResult result;

	result = vkResetFences(render.ctx.device, 1U, &slot->fence);
	if (result != VK_SUCCESS)
		return EIO;

	stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.waitSemaphoreCount = 1U;
	submit.pWaitSemaphores = &slot->acquired;
	submit.pWaitDstStageMask = &stage;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &slot->command;
	submit.signalSemaphoreCount = 1U;
	submit.pSignalSemaphores = &render.targets[image].rendered;
	result = call_queue_submit(render.ctx.queue, 1U, &submit, slot->fence);
	if (result != VK_SUCCESS)
		return EIO;

	render.ctx.submit_serial++;
	slot->submit_serial = render.ctx.submit_serial;
	slot->submitted = 1;
	render.ctx.frame_index = (render.ctx.frame_index + 1U) % VKRENDER_FRAMES;

	/* Succeeded: the GPU has the frame. */
	return 0;
}

/* Submits an off-screen frame to the queue without swapchain semaphores. */
static int
submit_offscreen_frame(
	struct vkrender_slot *slot)
{
	VkSubmitInfo submit;
	VkResult result;

	result = vkResetFences(render.ctx.device, 1U, &slot->fence);
	if (result != VK_SUCCESS)
		return EIO;

	memset(&submit, 0, sizeof(submit));
	submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
	submit.commandBufferCount = 1U;
	submit.pCommandBuffers = &slot->command;
	result = call_queue_submit(render.ctx.queue, 1U, &submit, slot->fence);
	if (result != VK_SUCCESS)
		return EIO;

	render.ctx.submit_serial++;
	slot->submit_serial = render.ctx.submit_serial;
	slot->submitted = 1;
	render.ctx.frame_index = (render.ctx.frame_index + 1U) % VKRENDER_FRAMES;

	/* Succeeded: the GPU has the off-screen frame. */
	return 0;
}

/* Presents the image once it is drawn. */
static int
present_frame(
	uint32_t image,
	int *lost_out)
{
	VkPresentInfoKHR info;
	VkResult result;
	uint64_t before;

	*lost_out = 0;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
	info.waitSemaphoreCount = 1U;
	info.pWaitSemaphores = &render.targets[image].rendered;
	info.swapchainCount = 1U;
	info.pSwapchains = &render.swapchain;
	info.pImageIndices = &image;
	before = clock_us();
	result = call_queue_present(render.ctx.queue, &info);
	render.frame.present_us = (uint32_t)(clock_us() - before);

	/* A chain the surface has moved past is made again before the next frame. */
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		render.stale = 1;
		render.last_shown_valid = 0;
		return 0;
	}

	/* A suboptimal chain is made again once; the image was shown and invalidates frame skip. */
	if (result == VK_SUBOPTIMAL_KHR) {
		render.frame.outcome = VKRENDER_SHOWN;
		render.last_shown_valid = 0;
		if (render.suboptimal_done == 0) {
			render.suboptimal_done = 1;
			render.stale = 1;
		}
		return 0;
	}

	if (result != VK_SUCCESS) {
		render.last_shown_valid = 0;
		if (result == VK_ERROR_DEVICE_LOST ||
		    result == VK_ERROR_SURFACE_LOST_KHR ||
		    is_device_lost() != 0)
			*lost_out = 1;
		return EIO;
	}

	render.frame.outcome = VKRENDER_SHOWN;
	remember_shown_frame();

	/* Succeeded: the image is on its way to the screen. */
	return 0;
}

/* Initializes every registered rendering layer. */
static int
create_layers(void)
{
	size_t i;
	int error;

	for (i = 0U; i < VKRENDER_LAYER_COUNT; i++) {
		if (render_layers[i]->create != NULL) {
			error = render_layers[i]->create(&render.ctx);
			if (error != 0)
				return error;
		}
	}

	return 0;
}

/* Tears down every registered rendering layer. */
static void
destroy_layers(void)
{
	size_t i;

	for (i = VKRENDER_LAYER_COUNT; i > 0U; i--) {
		if (render_layers[i - 1U]->destroy != NULL)
			render_layers[i - 1U]->destroy(&render.ctx);
	}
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

/* Calls vkCreateInstance or the installed test override. */
static VkResult
call_create_instance(
	const VkInstanceCreateInfo *info,
	VkInstance *out)
{
	if (render_ops.create_instance != NULL)
		return render_ops.create_instance(info, NULL, out);

	return vkCreateInstance(info, NULL, out);
}

/* Calls vkCreateDevice or the installed test override. */
static VkResult
call_create_device(
	VkPhysicalDevice physical,
	const VkDeviceCreateInfo *info,
	VkDevice *out)
{
	if (render_ops.create_device != NULL)
		return render_ops.create_device(physical, info, NULL, out);

	return vkCreateDevice(physical, info, NULL, out);
}

/* Calls vkWaitForFences or the installed test override. */
static VkResult
call_wait_for_fences(
	VkDevice device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 wait_all,
	uint64_t timeout)
{
	if (render_ops.wait_for_fences != NULL)
		return render_ops.wait_for_fences(device, count, fences, wait_all, timeout);

	return vkWaitForFences(device, count, fences, wait_all, timeout);
}

/* Calls vkAcquireNextImageKHR or the installed test override. */
static VkResult
call_acquire_next_image(
	VkDevice device,
	VkSwapchainKHR swapchain,
	uint64_t timeout,
	VkSemaphore semaphore,
	VkFence fence,
	uint32_t *image)
{
	if (render_ops.acquire_next_image != NULL)
		return render_ops.acquire_next_image(device, swapchain, timeout, semaphore, fence, image);

	return vkAcquireNextImageKHR(device, swapchain, timeout, semaphore, fence, image);
}

/* Calls vkQueueSubmit or the installed test override. */
static VkResult
call_queue_submit(
	VkQueue queue,
	uint32_t count,
	const VkSubmitInfo *submits,
	VkFence fence)
{
	if (render_ops.queue_submit != NULL)
		return render_ops.queue_submit(queue, count, submits, fence);

	return vkQueueSubmit(queue, count, submits, fence);
}

/* Calls vkQueuePresentKHR or the installed test override. */
static VkResult
call_queue_present(
	VkQueue queue,
	const VkPresentInfoKHR *info)
{
	if (render_ops.queue_present != NULL)
		return render_ops.queue_present(queue, info);

	return vkQueuePresentKHR(queue, info);
}

/* Calls vkQueueWaitIdle or the installed test override. */
static VkResult
call_queue_wait_idle(
	VkQueue queue)
{
	if (render_ops.queue_wait_idle != NULL)
		return render_ops.queue_wait_idle(queue);

	return vkQueueWaitIdle(queue);
}

/* Calls vkDeviceWaitIdle or the installed test override. */
static VkResult
call_device_wait_idle(
	VkDevice device)
{
	if (render_ops.device_wait_idle != NULL)
		return render_ops.device_wait_idle(device);

	return vkDeviceWaitIdle(device);
}
