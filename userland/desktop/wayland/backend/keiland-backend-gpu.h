/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GPU buffers between the Keiland compositor and its operating system.
 *
 * libkeiland-backend owns the protocol of the clients' GPU buffers: the
 * global's name and version, the requests' decoding, the checks of a
 * buffer's description, its import into the compositor's Vulkan device,
 * and on Linux and FreeBSD the dma-buf modifiers and the export of the
 * implicit acquire fence.  The compositor keeps the wire objects, the
 * wl_buffer's lifetime, the images it draws and the surfaces' acquire
 * fences; it lends them to the backend through struct
 * kl_backend_protocol_host, whose resources are the compositor's wire
 * objects as opaque handles.  This header names Vulkan types and is
 * included only where Vulkan is.
 */

#ifndef KL_BACKEND_GPU_H
#define KL_BACKEND_GPU_H

#include <stddef.h>
#include <stdint.h>
#include <vulkan/vulkan.h>

/* One of the compositor's wire objects, as the backend sees it. */
struct kl_backend_resource;

/* What a resource is (the compositor's kind of wire object). */
#define KL_BACKEND_ROLE_OTHER		0U
#define KL_BACKEND_ROLE_FACTORY		1U
#define KL_BACKEND_ROLE_GPU_OBJECT	2U
#define KL_BACKEND_ROLE_BUFFER		3U
#define KL_BACKEND_ROLE_SURFACE		4U

/*
 * The compositor's Vulkan device as the imports use it, and what it can
 * take: the largest image side and the number of memory types.  Valid from
 * the device's creation to its destruction.
 */
struct kl_backend_gpu_device {
	VkInstance instance;
	VkPhysicalDevice physical;
	VkDevice device;
	uint32_t max_dimension;
	uint32_t memory_type_count;
};

/*
 * What the compositor lends the backend for the GPU buffers' protocol.
 *
 * Every function is called on the compositor's event loop's thread, within
 * a kl_backend_gpu_* call.  A resource stays valid until resource_destroy
 * or until the compositor frees it (kl_backend_gpu_resource_free first).
 *
 *   resource_create / resource_create_server   a new wire object of the
 *       client of parent (a client's new_id, or one the server numbers)
 *   resource_find   the client's object of an id, NULL unless it has the
 *       role (a buffer of shared memory is not a GPU buffer)
 *   resource_destroy, resource_role, resource_id, resource_version,
 *   client_number, resource_private (the backend's own record, NULL at
 *       first, freed by the backend in kl_backend_gpu_resource_free)
 *   emit, post_error (a protocol error that ends the client: code, or the
 *       generic invalid-request error when code is UINT32_MAX)
 *   take_fd   the next fd the client sent, or -1 when it has not arrived
 *   buffer_adopt   gives a buffer its imported image (the compositor owns
 *       the image and the memory from then on, and frees them on failure)
 *   buffer_set_alpha   opaque (0) or premultiplied alpha (1); the next
 *       frame is drawn again
 *   buffer_scanout   gives a buffer the description of its scanout (size
 *       of at most KL_BACKEND_GPU_SCANOUT_MAX) and a descriptor, which the
 *       compositor duplicates, for the overlay's import; called after
 *       buffer_adopt, only for a buffer the overlay can show
 *   surface_fence   joins a fence to the surface's next commit; ENOSPC
 *       when the surface has as many as it takes (the fd is the caller's
 *       then), 0 when the surface owns it
 *   surface_fence_full   whether no more fences can join
 *   device   the Vulkan device of any resource's compositor, NULL before it
 *       is made
 *   log_frames   whether the per-frame log lines were asked for
 */
struct kl_backend_protocol_host {
	struct kl_backend_resource *(*resource_create)(struct kl_backend_resource *parent, uint32_t id, unsigned role, uint32_t version);
	struct kl_backend_resource *(*resource_create_server)(struct kl_backend_resource *parent, unsigned role, uint32_t version);
	struct kl_backend_resource *(*resource_find)(struct kl_backend_resource *any, uint32_t id, unsigned role);
	void (*resource_destroy)(struct kl_backend_resource *resource);
	unsigned (*resource_role)(const struct kl_backend_resource *resource);
	uint32_t (*resource_id)(const struct kl_backend_resource *resource);
	uint32_t (*resource_version)(const struct kl_backend_resource *resource);
	uint64_t (*client_number)(const struct kl_backend_resource *resource);
	void **(*resource_private)(struct kl_backend_resource *resource);
	int (*emit)(struct kl_backend_resource *resource, uint32_t opcode, const void *payload, size_t size);
	int (*post_error)(struct kl_backend_resource *resource, uint32_t code, const char *reason);
	int (*take_fd)(struct kl_backend_resource *resource);
	VkResult (*buffer_adopt)(struct kl_backend_resource *buffer, VkImage image, VkDeviceMemory memory, uint32_t width, uint32_t height, VkFormat format);
	void (*buffer_set_alpha)(struct kl_backend_resource *buffer, uint32_t alpha);
	int (*surface_fence)(struct kl_backend_resource *surface, int fd, uint64_t generation);
	int (*surface_fence_full)(const struct kl_backend_resource *surface);
	const struct kl_backend_gpu_device *(*device)(const struct kl_backend_resource *any);
	int (*log_frames)(const struct kl_backend_resource *any);
	void (*buffer_scanout)(struct kl_backend_resource *buffer, int fd, const unsigned char *description, size_t size);
};

/* The generic protocol error a post_error with this code sends. */
#define KL_BACKEND_ERROR_INVALID	UINT32_MAX

/* Names the operating system's Wayland global for GPU buffers. */
const char *kl_backend_gpu_global_interface(void);

/* Reports the version offered for that global. */
uint32_t kl_backend_gpu_global_version(void);

/* Tells a newly bound factory what it needs first (the dma-buf formats). */
int kl_backend_gpu_bind(const struct kl_backend_protocol_host *host, struct kl_backend_resource *factory);

/*
 * What the compositor's output can show on its overlay plane, as a client
 * that places video on a subsurface needs to know before it cuts a hole
 * for the video: the display formats (KL_BACKEND_GPU_OVERLAY_FORMAT_* bits,
 * none when there is no overlay), KL_BACKEND_GPU_OVERLAY_BELOW when the
 * plane can be stacked below the primary, and the largest source and
 * destination.
 */
struct kl_backend_gpu_overlay_caps {
	uint32_t formats;
	uint32_t flags;
	uint32_t max_src_width;
	uint32_t max_src_height;
	uint32_t max_dst_width;
	uint32_t max_dst_height;
};

/* The overlay plane can be stacked below the primary (an underlay). */
#define KL_BACKEND_GPU_OVERLAY_BELOW	1U

/* The overlay shows NV12 pictures (the same bit as the wire's overlay_caps). */
#define KL_BACKEND_GPU_OVERLAY_FORMAT_NV12	4U

/* The most bytes of a buffer's scanout description the compositor keeps for the overlay's import. */
#define KL_BACKEND_GPU_SCANOUT_MAX	64U

/*
 * One overlay state: the buffer shown (its handle from
 * kl_backend_gpu_overlay_import), the part of it taken (source) and where
 * it goes on the output (destination), both in pixels.  acquire_fence_fd is
 * -1, or a fence fd that becomes readable when the buffer's writes are
 * done; the calls only look at it (VK_NOT_READY while it is not readable)
 * and never close it, so the caller keeps it and asks again.  below_primary
 * asks for the overlay below the primary, which blends the primary's
 * premultiplied alpha over it.
 */
struct kl_backend_gpu_overlay_state {
	uint64_t handle;
	uint32_t shown;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_width;
	uint32_t src_height;
	uint32_t dst_x;
	uint32_t dst_y;
	uint32_t dst_width;
	uint32_t dst_height;
	int acquire_fence_fd;
	uint32_t below_primary;
};

/* Carries out a request of the factory or of a GPU object: 0, EAGAIN for a fd still on its way, or an errno that ends the client. */
int kl_backend_gpu_request(const struct kl_backend_protocol_host *host, struct kl_backend_resource *resource, uint32_t opcode, const unsigned char *bytes, size_t size);

/* Takes a buffer's own acquire fence before a surface's commit moves its fences (Linux and FreeBSD). */
void kl_backend_gpu_commit(const struct kl_backend_protocol_host *host, struct kl_backend_resource *surface, struct kl_backend_resource *buffer);

/*
 * Tells a factory what the overlay can show now (all zeros: nothing): 0,
 * or an errno that ends the client.  A factory bound at a version without
 * the event, and a protocol without it, are told nothing: their clients
 * know no overlay.
 */
int kl_backend_gpu_overlay_caps(const struct kl_backend_protocol_host *host, struct kl_backend_resource *factory, const struct kl_backend_gpu_overlay_caps *caps);

/*
 * The overlay plane of the compositor's output.  Each call wraps the
 * system's own interface to the plane and may be made from any thread;
 * schedule is made from the render thread.  A system without an overlay
 * plane answers VK_ERROR_FEATURE_NOT_PRESENT (or nothing at all), so that
 * the compositor composes the video itself.
 *
 *   query   what the output's plane can show (formats 0: none);
 *       VK_NOT_READY and VK_ERROR_OUT_OF_DATE_KHR as answer gives them
 *   answer   whether the states scheduled so far were decided: VK_SUCCESS
 *       all taken, VK_ERROR_OUT_OF_DATE_KHR one refused (said once),
 *       VK_NOT_READY one not decided yet
 *   import   makes a buffer showable from its descriptor and the
 *       description buffer_scanout was given; the handle is non-zero
 *   destroy   lets go of an imported buffer
 *   schedule   takes a state to be shown with the next present
 *   commit   shows a state at once; VK_NOT_READY while the fence is not
 *       readable, VK_SUBOPTIMAL_KHR when the output had taken the overlay
 *       off by itself (the state is taken)
 *   in_use   whether the plane still reads the buffer (1) or not (0)
 *   lost_event   the device event of an overlay the output took off by
 *       itself: 0 with the event, ENOTSUP where the system has none
 */
VkResult kl_backend_gpu_overlay_query(VkSwapchainKHR swapchain, struct kl_backend_gpu_overlay_caps *caps);
VkResult kl_backend_gpu_overlay_answer(VkSwapchainKHR swapchain);
VkResult kl_backend_gpu_overlay_import(VkDevice device, VkSwapchainKHR swapchain, int fd, const unsigned char *description, size_t size, uint64_t *handle);
void kl_backend_gpu_overlay_destroy(VkSwapchainKHR swapchain, uint64_t handle);
VkResult kl_backend_gpu_overlay_schedule(VkSwapchainKHR swapchain, const struct kl_backend_gpu_overlay_state *state);
VkResult kl_backend_gpu_overlay_commit(VkSwapchainKHR swapchain, const struct kl_backend_gpu_overlay_state *state);
int kl_backend_gpu_overlay_in_use(VkSwapchainKHR swapchain, uint64_t handle);
int kl_backend_gpu_overlay_lost_event(VkDeviceEventTypeEXT *event);

/*
 * What a buffer's description says of the picture for the plane: a number
 * that differs for a layout or a colour the plane reads differently, and
 * whether the plane shows its colour as the compositor's shader does.
 */
uint64_t kl_backend_gpu_overlay_layout(const unsigned char *description, size_t size);
int kl_backend_gpu_overlay_colour(const unsigned char *description, size_t size);

/* Lets go of the backend's record of a resource the compositor frees. */
void kl_backend_gpu_resource_free(const struct kl_backend_protocol_host *host, struct kl_backend_resource *resource);

/* Copies up to capacity extension names; returns how many are needed (the device fails when more than capacity). */
uint32_t kl_backend_gpu_instance_extensions(const char **names, uint32_t capacity);
uint32_t kl_backend_gpu_device_extensions(VkPhysicalDevice physical, const char **names, uint32_t capacity);

/* Reports the frame fence's exported handle type, or 0 for status polling. */
VkExternalFenceHandleTypeFlagBits kl_backend_gpu_frame_fence_type(void);

/*
 * Explains, in one sentence for the person who started the compositor,
 * why the system offers it no usable GPU (text holds at most size bytes
 * with the NUL): 0 with the sentence, ENOENT when the system knows no
 * reason, EINVAL for a missing buffer.
 */
int kl_backend_gpu_unavailable_reason(char *text, size_t size);

/* Reports whether vkQueuePresentKHR on a queue another thread uses serializes itself (1), or needs the queue's lock held (0). */
int kl_backend_gpu_present_serialized(void);

#endif
