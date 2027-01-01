/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the compositor's open when there is no physical device
 * (kwl_compose_open in userland/desktop/wayland/compose.c).
 *
 * It checks that an instance that lists no physical device (a GPU that
 * failed and is in use, or no GPU) ends the open with ENODEV and leaves
 * nothing behind (the instance is destroyed once and server->compose is
 * NULL), so that the start may ask again; and that every other failure
 * (a device that cannot show the desktop, an instance that cannot be made)
 * still ends with EIO and leaves the compositor for kwl_compose_close.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-compose-none-host-test.c \
 *    userland/desktop/wayland/secret-log.c -o <out> -pthread && <out>
 */

#include "userland/desktop/wayland/compose.c"

#include <stdlib.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* What the stubbed Vulkan reports: the instance's result and the devices listed. */
static VkResult stub_instance_result;
static uint32_t stub_devices;
static unsigned stub_destroyed;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void case_none(void);
static void case_no_queue(void);
static void case_no_instance(void);

/*
 * Stubs of the Vulkan calls the open's first step makes.
 */
VkResult
vkEnumerateInstanceExtensionProperties(
	const char *layer,
	uint32_t *count,
	VkExtensionProperties *properties)
{
	(void)layer;
	(void)properties;
	*count = 0U;
	return VK_SUCCESS;
}

uint32_t
kl_backend_gpu_instance_extensions(
	const char **names,
	uint32_t room)
{
	(void)names;
	(void)room;
	return 0U;
}

VkResult
vkCreateInstance(
	const VkInstanceCreateInfo *info,
	const VkAllocationCallbacks *allocator,
	VkInstance *instance)
{
	(void)info;
	(void)allocator;
	*instance = (VkInstance)(uintptr_t)0x3000U;
	return stub_instance_result;
}

VkResult
vkEnumeratePhysicalDevices(
	VkInstance instance,
	uint32_t *count,
	VkPhysicalDevice *devices)
{
	uint32_t index;

	(void)instance;
	*count = stub_devices;
	for (index = 0U; index < stub_devices; index++)
		devices[index] = (VkPhysicalDevice)(uintptr_t)(0x4000U + index);
	return VK_SUCCESS;
}

void
vkDestroyInstance(
	VkInstance instance,
	const VkAllocationCallbacks *allocator)
{
	(void)instance;
	(void)allocator;
	stub_destroyed++;
}

void
vkGetPhysicalDeviceQueueFamilyProperties(
	VkPhysicalDevice physical,
	uint32_t *count,
	VkQueueFamilyProperties *properties)
{
	(void)physical;
	(void)properties;
	*count = 0U;
}

void
vkGetPhysicalDeviceProperties(
	VkPhysicalDevice physical,
	VkPhysicalDeviceProperties *properties)
{
	(void)physical;
	memset(properties, 0, sizeof(*properties));
	(void)snprintf(properties->deviceName, sizeof(properties->deviceName), "stub");
}

uint64_t
kwl_milliseconds(
	void)
{
	return 1000U;
}

/* The presses' log is not under test: the option alone decides a frame's line. */
int
kwl_log_frames(
	struct kwl_server *server)
{
	return server->log_frames != 0U;
}

/* Nothing secret is on the screen here. */
int
kwl_pointer_hidden(
	struct kwl_server *server)
{
	(void)server;
	return 0;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases. */
	case_none();
	case_no_queue();
	case_no_instance();

	/* The result. */
	printf("wayland-compose-none-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}

/*
 * Counts a check and reports a failed one.
 */
static void
check(
	int condition,
	const char *name)
{
	/* One check more. */
	checks++;

	/* A failed one is told by its name. */
	if (!condition) {
		failures++;
		printf("FAIL %s\n", name);
	}
}

/*
 * No physical device: ENODEV, the instance destroyed once, nothing kept.
 */
static void
case_none(void)
{
	struct kwl_server server;
	int error;

	memset(&server, 0, sizeof(server));
	stub_instance_result = VK_SUCCESS;
	stub_devices = 0U;
	stub_destroyed = 0U;
	error = kwl_compose_open(&server);
	check(error == ENODEV, "none: ENODEV");
	check(server.compose == NULL, "none: no compositor is left");
	check(stub_destroyed == 1U, "none: the instance is destroyed once");
}

/*
 * A device without a graphics queue: EIO, the compositor is left.
 */
static void
case_no_queue(void)
{
	struct kwl_server server;
	int error;

	memset(&server, 0, sizeof(server));
	stub_instance_result = VK_SUCCESS;
	stub_devices = 1U;
	stub_destroyed = 0U;
	error = kwl_compose_open(&server);
	check(error == EIO, "no queue: EIO");
	check(server.compose != NULL, "no queue: the compositor is left for the close");
	check(stub_destroyed == 0U, "no queue: the instance is not destroyed here");
	free(server.compose);
}

/*
 * An instance that cannot be made: EIO, the compositor is left.
 */
static void
case_no_instance(void)
{
	struct kwl_server server;
	int error;

	memset(&server, 0, sizeof(server));
	stub_instance_result = VK_ERROR_INITIALIZATION_FAILED;
	stub_devices = 0U;
	stub_destroyed = 0U;
	error = kwl_compose_open(&server);
	check(error == EIO, "no instance: EIO");
	check(server.compose != NULL, "no instance: the compositor is left for the close");
	free(server.compose);
}
