/* -*- tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Private Vulkan renderer interface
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

#ifndef STRATOHAL_VKRENDER_PRIVATE_H
#define STRATOHAL_VKRENDER_PRIVATE_H

#include "vkrender.h"

/* Two frame slots are kept in flight so the CPU and GPU overlap cleanly. */
#define VKRENDER_FRAMES		2U

/*
 * Callback that releases retired Vulkan handles once the GPU finishes the
 * submit serial they were last used in.
 */
typedef void (*vkrender_retire_fn)(VkDevice device, uint64_t h1, uint64_t h2, uint64_t h3);

/*
 * Renderer state shared with drawing layers.
 *
 * Owned by vkrender.c for the lifetime of the Vulkan device; frame_serial
 * increases on every vulkan_begin(), submit_serial increases on every
 * successful vkQueueSubmit(), and done_serial tracks the highest submit whose
 * fence has been observed signalled.
 */
struct vkrender_ctx {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	VkQueue queue;
	uint32_t family;
	VkFormat color_format;
	VkRenderPass pass;
	VkExtent2D extent;

	/* Logical screen size, physical surface size, and viewport rectangle. */
	int screen_w;
	int screen_h;
	int pixel_w;
	int pixel_h;
	int view_x;
	int view_y;
	int view_w;
	int view_h;

	/* Non-zero when rendering into an off-screen image instead of a surface. */
	int offscreen;

	/* Frame slot index (0 or 1), monotonic frame/submit serials, and device epoch. */
	uint32_t frame_index;
	uint64_t frame_serial;
	uint64_t submit_serial;
	uint64_t done_serial;
	int context_id;
	int in_frame;

	/* Physical device limits and memory properties queried at device selection. */
	uint32_t max_image_dim;
	VkPhysicalDeviceMemoryProperties mem_props;
};

/*
 * Function table implemented by each rendering layer (2D sprites, etc.).
 *
 * vkrender.c drives device, swapchain, frame synchronization and retirement,
 * calling each registered layer through this table without knowing pipeline
 * or shader details.
 */
struct vkrender_layer {
	int (*create)(struct vkrender_ctx *ctx);
	int (*resize)(struct vkrender_ctx *ctx, uint32_t width, uint32_t height);
	int (*begin)(struct vkrender_ctx *ctx);
	int (*prepare_copy)(struct vkrender_ctx *ctx, VkCommandBuffer cmd);
	void (*record)(struct vkrender_ctx *ctx, VkCommandBuffer cmd);
	void (*commit)(struct vkrender_ctx *ctx, int succeeded);
	void (*lost)(struct vkrender_ctx *ctx);
	void (*destroy)(struct vkrender_ctx *ctx);
	int (*same)(const struct vkrender_ctx *ctx);
};

/* Returns the process's renderer context (NULL-device when uninitialized). */
struct vkrender_ctx *vkrender_context(void);

/* Finds a device memory type matching type_bits and wanted property flags. */
int vkrender_find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags wanted, uint32_t *index_out);

/* Schedules Vulkan handles for destruction after submit_serial completes. */
int vkrender_retire(uint64_t serial, vkrender_retire_fn fn, uint64_t h1, uint64_t h2, uint64_t h3);

/* Destroys all retired entries whose submit serial has completed. */
void vkrender_reap(void);

/* Chooses the VkFormat matching a pixel byte order and host endianness. */
VkFormat vkrender_choose_texture_format(int order_rgba, int big_endian);

/*
 * Cumulative counters for texture copies and VkImage creations, used by tests.
 */
struct vkdraw_stats {
	uint64_t copy_count;
	uint64_t image_create_count;
};

/* Returns cumulative texture upload and image creation statistics. */
void vkdraw_get_stats(struct vkdraw_stats *stats);

/*
 * Replaceable Vulkan entry points used by vkrender.c for host fault-injection
 * tests.  NULL entries fall through to the real Vulkan functions.
 */
struct vkrender_ops {
	VkResult (*acquire_next_image)(VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t *image_index);
	VkResult (*queue_present)(VkQueue queue, const VkPresentInfoKHR *present_info);
	VkResult (*queue_submit)(VkQueue queue, uint32_t submit_count, const VkSubmitInfo *submits, VkFence fence);
	VkResult (*wait_for_fences)(VkDevice device, uint32_t fence_count, const VkFence *fences, VkBool32 wait_all, uint64_t timeout);
	VkResult (*queue_wait_idle)(VkQueue queue);
	VkResult (*device_wait_idle)(VkDevice device);
	VkResult (*create_instance)(const VkInstanceCreateInfo *info, const VkAllocationCallbacks *alloc, VkInstance *instance);
	VkResult (*create_device)(VkPhysicalDevice physical, const VkDeviceCreateInfo *info, const VkAllocationCallbacks *alloc, VkDevice *device);
};

/* Installs test overrides for Vulkan calls; NULL restores defaults. */
void vkrender_set_ops(const struct vkrender_ops *ops);

/* The 2D sprite rendering layer implemented in vkdraw.c. */
extern const struct vkrender_layer vkdraw_layer;

#endif
