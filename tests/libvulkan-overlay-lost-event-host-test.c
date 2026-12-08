/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the overlay-lost device event of libvulkan
 * (VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD,
 * userland/desktop/libvulkan/wsi-display-control.c) against a simulated
 * display node open.
 *
 * It checks that vkRegisterDeviceEventEXT takes the event and holds the
 * node opens the inventory gives it; that the fence's observation is
 * signaled by a lost overlay (also one only the acknowledgement's reply
 * tells) and by a failed node, and not by a topology change alone, which
 * it acknowledges on its open so that the open is not ready again; that a
 * reset or a destroy withdraws no kernel registration for such an open;
 * and that the hotplug event is unchanged.
 *
 * mkdir -p <dir>/vulkan-include && ln -s $PWD/include/libc/vulkan <dir>/vulkan-include/vulkan
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I<dir>/vulkan-include -Iinclude -I. \
 *    -Iuserland/desktop/libvulkan tests/libvulkan-overlay-lost-event-host-test.c -pthread -o <out> && <out>
 */

#include "userland/desktop/libvulkan/wsi-display-control.c"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

/*
 * The simulated open of the node.
 *
 * topology and acknowledged are its topology sequence and the one it
 * acknowledged, lost the losses not told yet, lost_on_ack makes only an
 * acknowledgement's reply tell them, failed makes the open report an
 * error.  queries, acks and cancels count the requests.
 */
struct test_open {
	uint64_t topology;
	uint64_t acknowledged;
	unsigned lost;
	int lost_on_ack;
	int failed;
	unsigned queries;
	unsigned acks;
	unsigned cancels;
};

/* The open; one case at a time on the test's thread. */
static struct test_open node;

/* The descriptor the simulated open has, and the one of a hotplug registration. */
#define TEST_OPEN_FD		41
#define TEST_HOTPLUG_FD		42

/* The case's device, physical device and fence. */
static struct VkDevice_T test_device;
static struct VkPhysicalDevice_T test_physical;
static struct vulkan_sync test_sync;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void test_reset(void);
static VkResult test_register(VkDeviceEventTypeEXT type, VkFence *fence);
static void case_register(void);
static void case_topology_alone(void);
static void case_lost(void);
static void case_lost_on_ack(void);
static void case_failed(void);
static void case_reset_and_finish(void);
static void case_hotplug_unchanged(void);

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases, each from a fresh open. */
	case_register();
	case_topology_alone();
	case_lost();
	case_lost_on_ack();
	case_failed();
	case_reset_and_finish();
	case_hotplug_unchanged();

	/* Reports the tally. */
	printf("libvulkan-overlay-lost-event-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

/* The event is taken, and the fence holds the node's open. */
static void
case_register(
	void)
{
	VkFence fence;
	VkResult result;

	/* The overlay-lost event. */
	test_reset();
	result = test_register(VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD, &fence);
	check(result == VK_SUCCESS, "register: taken");
	check(test_sync.event == VULKAN_SYNC_EVENT_OVERLAY_LOST, "register: an overlay-lost fence");
	check(test_sync.event_fence_count == 1U && test_sync.event_fences[0].overlay == VK_TRUE, "register: the node's open");
	check(test_sync.event_fences[0].fd == TEST_OPEN_FD, "register: its descriptor");

	/* Another event type is still refused. */
	result = test_register((VkDeviceEventTypeEXT)0x7a650101, &fence);
	check(result == VK_ERROR_UNKNOWN, "register: an unknown event refused");
}

/* A topology change alone is acknowledged on the open and signals nothing. */
static void
case_topology_alone(
	void)
{
	VkFence fence;
	VkBool32 signaled;
	VkResult result;

	/* A fence and a topology change. */
	test_reset();
	result = test_register(VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD, &fence);
	check(result == VK_SUCCESS, "topology: registered");
	signaled = vulkan_display_event_signaled(&test_sync);
	check(signaled == VK_FALSE && node.queries == 0U, "topology: nothing ready, nothing asked");
	node.topology = 3U;
	signaled = vulkan_display_event_signaled(&test_sync);
	check(signaled == VK_FALSE, "topology: not signaled");
	check(node.acks == 1U && node.acknowledged == 3U, "topology: acknowledged on the fence's open");

	/* The open is not ready again for it. */
	signaled = vulkan_display_event_signaled(&test_sync);
	check(signaled == VK_FALSE && node.queries == 1U, "topology: not asked again");
}

/* A lost overlay signals the fence, once read. */
static void
case_lost(
	void)
{
	VkFence fence;
	VkBool32 signaled;
	VkResult result;

	/* A fence and a lost overlay. */
	test_reset();
	result = test_register(VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD, &fence);
	check(result == VK_SUCCESS, "lost: registered");
	node.lost = 1U;
	signaled = vulkan_display_event_signaled(&test_sync);
	check(signaled == VK_TRUE, "lost: signaled");
	check(node.lost == 0U && node.acks == 0U, "lost: read with the query alone");
}

/* A loss only the acknowledgement's reply tells signals the fence. */
static void
case_lost_on_ack(
	void)
{
	VkFence fence;
	VkBool32 signaled;
	VkResult result;

	/* A topology change, and a loss that comes between the two replies. */
	test_reset();
	result = test_register(VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD, &fence);
	check(result == VK_SUCCESS, "ack: registered");
	node.topology = 2U;
	node.lost = 1U;
	node.lost_on_ack = 1;
	signaled = vulkan_display_event_signaled(&test_sync);
	check(signaled == VK_TRUE, "ack: signaled by the acknowledgement's reply");
	check(node.lost == 0U && node.acks == 1U, "ack: told once");
}

/* A failed open ends the wait. */
static void
case_failed(
	void)
{
	VkFence fence;
	VkBool32 signaled;
	VkResult result;

	/* The node fails. */
	test_reset();
	result = test_register(VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD, &fence);
	check(result == VK_SUCCESS, "failed: registered");
	node.failed = 1;
	signaled = vulkan_display_event_signaled(&test_sync);
	check(signaled == VK_TRUE, "failed: signaled");
}

/* A reset and a destroy withdraw no kernel registration for the open. */
static void
case_reset_and_finish(
	void)
{
	VkFence fence;
	VkResult result;

	/* A fired fence is reset, then destroyed. */
	test_reset();
	result = test_register(VK_DEVICE_EVENT_TYPE_DISPLAY_OVERLAY_LOST_ZEDBSD, &fence);
	check(result == VK_SUCCESS, "reset: registered");
	node.lost = 1U;
	vulkan_display_event_reset_locked(&test_device, &test_sync);
	check(test_sync.event == VULKAN_SYNC_EVENT_SPENT, "reset: spent");
	check(node.cancels == 0U, "reset: nothing withdrawn");
	vulkan_display_event_finish(&test_sync);
	check(node.cancels == 0U && test_sync.event_fences == NULL, "finish: closed, nothing withdrawn");
}

/* The hotplug event keeps its kernel registrations. */
static void
case_hotplug_unchanged(
	void)
{
	VkFence fence;
	VkResult result;

	/* A hotplug fence. */
	test_reset();
	result = test_register(VK_DEVICE_EVENT_TYPE_DISPLAY_HOTPLUG_EXT, &fence);
	check(result == VK_SUCCESS, "hotplug: registered");
	check(test_sync.event == VULKAN_SYNC_EVENT_HOTPLUG, "hotplug: a hotplug fence");
	check(test_sync.event_fences[0].overlay == VK_FALSE && test_sync.event_fences[0].fd == TEST_HOTPLUG_FD, "hotplug: a kernel registration");
	vulkan_display_event_finish(&test_sync);
	check(node.cancels == 1U, "hotplug: withdrawn at the destroy");
}

/* Counts one check and prints a failed one. */
static void
check(
	int condition,
	const char *name)
{
	/* Every check counts toward the summary. */
	checks++;

	/* A failure is printed and counted. */
	if (!condition) {
		printf("FAIL %s\n", name);
		failures++;
	}
}

/* Starts a fresh open with nothing to tell. */
static void
test_reset(
	void)
{
	/* The open, the device and the fence. */
	memset(&node, 0, sizeof(node));
	memset(&test_device, 0, sizeof(test_device));
	memset(&test_physical, 0, sizeof(test_physical));
	memset(&test_sync, 0, sizeof(test_sync));
	test_device.physical = &test_physical;
	test_sync.object.parent = &test_device.object;
}

/* Registers a device event on the case's device. */
static VkResult
test_register(
	VkDeviceEventTypeEXT type,
	VkFence *fence)
{
	VkDeviceEventInfoEXT info;
	VkResult result;

	/* The event asked for. */
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DEVICE_EVENT_INFO_EXT;
	info.deviceEvent = type;
	result = vkRegisterDeviceEventEXT((VkDevice)&test_device, &info, NULL, fence);

	/* Reports the library's answer. */
	return result;
}

/* The case's device. */
struct VkDevice_T *
vulkan_device(
	VkDevice device)
{
	/* The handle is the record. */
	return (struct VkDevice_T *)device;
}

/* The case's fence. */
struct vulkan_sync *
vulkan_sync_object(
	uint64_t handle)
{
	(void)handle;

	/* The one fence. */
	return &test_sync;
}

/* A fence is the case's. */
VKAPI_ATTR VkResult VKAPI_CALL
vkCreateFence(
	VkDevice device,
	const VkFenceCreateInfo *pCreateInfo,
	const VkAllocationCallbacks *pAllocator,
	VkFence *pFence)
{
	(void)device;
	(void)pCreateInfo;
	(void)pAllocator;

	/* The record, fresh. */
	memset(&test_sync, 0, sizeof(test_sync));
	test_sync.object.parent = &test_device.object;
	*pFence = (VkFence)(uintptr_t)&test_sync;
	return VK_SUCCESS;
}

/* A destroyed fence lets its registrations go. */
VKAPI_ATTR void VKAPI_CALL
vkDestroyFence(
	VkDevice device,
	VkFence fence,
	const VkAllocationCallbacks *pAllocator)
{
	(void)device;
	(void)fence;
	(void)pAllocator;

	/* As the library's destroy does. */
	vulkan_display_event_finish(&test_sync);
}

/* One display node. */
VkResult
vulkan_wsi_display_node_count(
	struct VkPhysicalDevice_T *physical,
	uint32_t *count)
{
	(void)physical;

	/* The one node. */
	*count = 1U;
	return VK_SUCCESS;
}

/* A kernel registration on the node. */
VkResult
vulkan_wsi_display_node_hotplug(
	struct VkPhysicalDevice_T *physical,
	uint32_t capacity,
	struct vulkan_sync_event_fence *entries,
	uint32_t *count)
{
	(void)physical;
	(void)capacity;

	/* The registration. */
	entries[0].node = 1U;
	entries[0].fd = TEST_HOTPLUG_FD;
	entries[0].overlay = VK_FALSE;
	*count = 1U;
	return VK_SUCCESS;
}

/* An open of the node of the fence's own, its topology acknowledged. */
VkResult
vulkan_wsi_display_node_overlay_lost(
	struct VkPhysicalDevice_T *physical,
	uint32_t capacity,
	struct vulkan_sync_event_fence *entries,
	uint32_t *count)
{
	(void)physical;
	(void)capacity;

	/* The open. */
	entries[0].node = 1U;
	entries[0].fd = TEST_OPEN_FD;
	entries[0].overlay = VK_TRUE;
	*count = 1U;
	return VK_SUCCESS;
}

/* A withdrawal is counted. */
void
vulkan_wsi_display_node_fence_cancel(
	struct VkPhysicalDevice_T *physical,
	uint64_t node_identity,
	int fd)
{
	(void)physical;
	(void)node_identity;
	(void)fd;

	/* One more. */
	node.cancels++;
}

/* The open's readiness: POLLPRI while something is to tell, an error when it failed. */
int
poll(
	struct pollfd *descriptors,
	nfds_t count,
	int timeout)
{
	nfds_t index;
	int ready;

	(void)timeout;

	/* Each descriptor asked about. */
	ready = 0;
	for (index = 0U; index < count; index++) {
		descriptors[index].revents = 0;
		if (descriptors[index].fd != TEST_OPEN_FD)
			continue;
		if (node.failed) {
			descriptors[index].revents = POLLERR;
			ready++;
		} else if (node.topology > node.acknowledged || node.lost != 0U) {
			descriptors[index].revents = (short)(descriptors[index].events & POLLPRI);
			if (descriptors[index].revents != 0)
				ready++;
		}
	}

	/* The ready ones. */
	return ready;
}

/* The display events of the open. */
int
ioctl(
	int fd,
	unsigned long request,
	...)
{
	struct gpu_display_events *events;
	va_list arguments;
	void *argument;

	va_start(arguments, request);
	argument = va_arg(arguments, void *);
	va_end(arguments);

	/* Only the open's display events. */
	if (fd != TEST_OPEN_FD || request != GPU_DISPLAY_EVENTS) {
		errno = ENOTTY;
		return -1;
	}

	/* A query tells, an acknowledgement records and tells. */
	events = argument;
	events->events = 0U;
	events->sequence = node.topology;
	if (events->flags == GPU_DISPLAY_EVENT_ACK) {
		node.acks++;
		if (events->ack_sequence > node.acknowledged)
			node.acknowledged = events->ack_sequence;
	} else {
		node.queries++;
	}
	if (node.topology > node.acknowledged)
		events->events |= GPU_DISPLAY_EVENT_CHANGE;
	if (node.lost != 0U && (node.lost_on_ack == 0 || events->flags == GPU_DISPLAY_EVENT_ACK)) {
		events->events |= GPU_DISPLAY_EVENT_OVERLAY_LOST;
		node.lost = 0U;
	}
	return 0;
}

/* The library's allocations come from the host. */
void *
vulkan_allocate(
	const struct vulkan_allocator *allocator,
	size_t size,
	size_t alignment,
	VkSystemAllocationScope scope)
{
	(void)allocator;
	(void)alignment;
	(void)scope;

	/* The host's. */
	return calloc(1U, size);
}

/* Frees with the host. */
void
vulkan_free(
	const struct vulkan_allocator *allocator,
	void *pointer)
{
	(void)allocator;

	/* The host's. */
	free(pointer);
}

/* Not reached by the cases. */
VKAPI_ATTR VkResult VKAPI_CALL
vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
	VkPhysicalDevice physicalDevice,
	VkSurfaceKHR surface,
	VkSurfaceCapabilitiesKHR *pSurfaceCapabilities)
{
	(void)physicalDevice;
	(void)surface;
	(void)pSurfaceCapabilities;

	/* No surface. */
	return VK_ERROR_SURFACE_LOST_KHR;
}

/* Not reached by the cases. */
struct vulkan_display *
vulkan_wsi_display(
	VkDisplayKHR display)
{
	(void)display;

	/* No display. */
	return NULL;
}

/* Not reached by the cases. */
VkResult
vulkan_wsi_display_power(
	struct VkDevice_T *device,
	struct vulkan_display *display,
	uint32_t state)
{
	(void)device;
	(void)display;
	(void)state;

	/* No display. */
	return VK_ERROR_UNKNOWN;
}

/* Not reached by the cases. */
VkResult
vulkan_wsi_display_snapshot(
	struct vulkan_display *display,
	struct vulkan_wsi_output *output)
{
	(void)display;
	(void)output;

	/* No display. */
	return VK_ERROR_SURFACE_LOST_KHR;
}

/* Not reached by the cases. */
VkResult
vulkan_wsi_display_refresh(
	struct vulkan_display *display)
{
	(void)display;

	/* No display. */
	return VK_ERROR_SURFACE_LOST_KHR;
}

/* Not reached by the cases. */
int
vulkan_wsi_display_node_ioctl(
	struct VkPhysicalDevice_T *physical,
	const struct vulkan_wsi_output *output,
	unsigned long request,
	void *argument)
{
	(void)physical;
	(void)output;
	(void)request;
	(void)argument;

	/* Refused. */
	errno = ENODEV;
	return -1;
}
