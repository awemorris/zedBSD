/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Shares completion payloads between native queue operations and WSI acquisition.
 */

#ifndef VULKAN_SYNC_INTERNAL_H
#define VULKAN_SYNC_INTERNAL_H

#include "internal.h"

struct vulkan_external_fence;

/* What signals a fence registered for a display event (VK_EXT_display_control). */
enum vulkan_sync_event {
	VULKAN_SYNC_EVENT_NONE = 0,
	VULKAN_SYNC_EVENT_HOTPLUG,
	VULKAN_SYNC_EVENT_REFRESH,
	/* An output of the device took an overlay picture off by itself (zedBSD's device event). */
	VULKAN_SYNC_EVENT_OVERLAY_LOST,
	/* Signaled once and reset since: it observes nothing again. */
	VULKAN_SYNC_EVENT_SPENT
};

/*
 * One kernel registration of a display-event fence: the display node it
 * lives on (its native identity) and the fence descriptor the kernel
 * returned.  The kernel signals the descriptor at the event (the node's
 * topology change, or the display's refresh boundary), and with an error
 * when the node is withdrawn or fails.
 *
 * An overlay-lost registration (overlay true) is instead an open of the
 * node of its own: POLLPRI makes it ready when the node tells of a lost
 * overlay (or of a topology change, which the observation acknowledges on
 * that open alone and does not count), and nothing is registered with the
 * kernel to withdraw.
 */
struct vulkan_sync_event_fence {
	uint64_t node;
	int fd;
	VkBool32 overlay;
};

/* A device mutex protects the software payload of one ordinary sync object. */
struct vulkan_sync {
	struct vulkan_object object;
	VkBool32 software_signaled;
	uint64_t notification;
	VkExternalFenceHandleTypeFlags export_types;
	struct vulkan_external_fence *external;
	/*
	 * True from the creation of an unsignaled fence until its first
	 * submission is prepared: the native fence was never signaled, so the
	 * preparation needs no native reset.  A shared (exported) fence is also
	 * true again after vkResetFences reset its native fence.
	 */
	VkBool32 native_unsubmitted;
	/*
	 * A fence registered for a display event is signaled by this library
	 * when its observation (vulkan_display_event_signaled) sees that the
	 * kernel signaled one of its registrations (event_fences).  The device
	 * mutex protects event.
	 */
	enum vulkan_sync_event event;
	/*
	 * The kernel registrations of a display-event fence: for a HOTPLUG
	 * fence one for each display node of the renderer that reports topology
	 * events, for a REFRESH fence one on the display's node, for an
	 * OVERLAY_LOST fence an open of each display node of the renderer that
	 * reports display events.  They are
	 * filled before the fence is handed to the application and stay until
	 * the fence is destroyed, so a wait may read them without the device
	 * mutex; a reset withdraws them from the kernel but keeps the
	 * descriptors open while a concurrent wait may still poll them.
	 */
	struct vulkan_sync_event_fence *event_fences;
	uint32_t event_fence_count;
	/*
	 * A timeline semaphore's state (core12.c), NULL for a binary semaphore
	 * or a fence.  Set at creation, freed at destruction.
	 */
	struct vulkan_timeline *timeline;
	/*
	 * A native driver's event, which is the library's (core12.c), NULL
	 * for a Venus host's event or another object.  Set at creation, freed
	 * at destruction.
	 */
	struct vulkan_event *library_event;
};

/* These helpers never acquire a device mutex; their caller already owns it. */
struct vulkan_sync *vulkan_sync_object(uint64_t handle);
VkResult vulkan_sync_device_status_locked(struct VkDevice_T *device);
VkResult vulkan_sync_status_locked(struct VkDevice_T *device, struct vulkan_sync *sync, uint32_t opcode);
void vulkan_sync_device_error(struct VkDevice_T *device, VkResult status);
VkResult vulkan_sync_capacity_query(struct VkQueue_T *queue, uint64_t *sequence);
VkResult vulkan_sync_capacity_wait(struct VkQueue_T *queue, uint64_t sequence);
VkResult vulkan_sync_job_reserve(struct VkQueue_T *queue, struct vulkan_sync *sync, struct vulkan_notification **reserved, uint64_t *capacity_sequence, VkBool32 *prepared);
VkResult vulkan_sync_job_finish(struct VkQueue_T *queue, struct vulkan_sync *sync, struct vulkan_notification *reserved, VkResult native_status, VkBool32 accepted, VkBool32 refused);
VkResult vulkan_sync_job_status(struct vulkan_sync *sync, uint64_t timeout_ns);
VkResult vulkan_sync_ledger_reap(struct vulkan_context *context);
VkResult vulkan_sync_job_retired(struct vulkan_sync *sync);
void vulkan_sync_quiesce(struct vulkan_sync *sync);

/* Display events; the caller owns the fence's device mutex, except for the final release. */
VkBool32 vulkan_display_event_signaled(struct vulkan_sync *sync);
void vulkan_display_event_reset_locked(struct VkDevice_T *device, struct vulkan_sync *sync);
void vulkan_display_event_finish(struct vulkan_sync *sync);

/* Shared reference payloads retain native completion proof and caller-owned synchronization. */
VkResult vulkan_external_fence_create(struct VkDevice_T *device, struct vulkan_sync *sync, const VkFenceCreateInfo *create);
VkResult vulkan_external_fence_status_locked(struct VkDevice_T *device, struct vulkan_sync *sync);
VkResult vulkan_external_fence_wait(struct VkDevice_T *device, struct vulkan_sync *sync, uint64_t timeout_ns);
VkResult vulkan_external_fence_reset_locked(struct VkDevice_T *device, struct vulkan_sync *sync);
VkResult vulkan_external_fence_prepare_locked(struct VkDevice_T *device, struct vulkan_sync *sync, int *fd, uint64_t *generation, VkBool32 prepare_native);
VkResult vulkan_external_fence_acquire_locked(struct VkDevice_T *device, struct vulkan_sync *sync);
int vulkan_external_fence_descriptor(struct vulkan_sync *sync);
void vulkan_external_fence_finish(struct vulkan_sync *sync);

/*
 * Timeline semaphores, which the library makes of binary ones, and a
 * native driver's events, which are the library's; a submission that
 * names either, or goes to a queue with batches held back, goes through
 * the library (core12.c).
 */
VkResult vulkan_timeline_create(struct VkDevice_T *device, struct vulkan_sync *sync, const VkSemaphoreCreateInfo *info);
void vulkan_timeline_destroy(struct vulkan_sync *sync);
VkResult vulkan_event_create(struct vulkan_sync *sync);
void vulkan_event_destroy(struct vulkan_sync *sync);
VkResult vulkan_event_status(struct vulkan_sync *sync);
VkResult vulkan_event_host(struct vulkan_sync *sync, VkBool32 set);
VkBool32 vulkan_library_sync_named(struct VkQueue_T *queue, uint32_t count, const VkSubmitInfo *submits);
VkResult vulkan_library_sync_submit(struct VkQueue_T *queue, uint32_t count, const VkSubmitInfo *submits, VkFence fence);

/* Clock sampling and cooperative pauses are performed without Vulkan locks. */
VkResult vulkan_sync_clock(uint64_t *nanoseconds);
VkResult vulkan_sync_pause(uint64_t nanoseconds);

#endif
