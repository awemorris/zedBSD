/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of how libkeiland's presenter tells that its device was
 * lost (keiui_present_lost in userland/desktop/libkeiland/ui/present.c):
 * the queue's wait reports VK_ERROR_DEVICE_LOST for a lost device, any
 * other result is not a loss, and nothing is asked without a device.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/libkeiland/ui -Iuserland/desktop/include \
 *    tests/libkeiland-present-lost-host-test.c \
 *    -Wl,--unresolved-symbols=ignore-all -o <out> && <out>
 *
 * (Symbols of libraries that are not linked are never reached by the cases.)
 */

#include "userland/desktop/libkeiland/ui/present.c"

#include <stdlib.h>
#include <string.h>

/* What the stubbed queue wait reports, and how often it was asked. */
static VkResult stub_queue_wait;
static unsigned stub_queue_waits;

/* The checks made and the checks that failed. */
static unsigned checks;
static unsigned failures;

static void check(int condition, const char *name);

/*
 * Reports a stubbed queue's wait.
 */
VkResult
vkQueueWaitIdle(
	VkQueue queue)
{
	(void)queue;
	stub_queue_waits++;
	return stub_queue_wait;
}

/*
 * Runs the cases and reports the count.
 */
int
main(
	void)
{
	struct keiui_present present;

	/* A device that answers is not lost. */
	memset(&present, 0, sizeof(present));
	present.device = (VkDevice)(uintptr_t)0x20U;
	present.queue = (VkQueue)(uintptr_t)0x30U;
	stub_queue_wait = VK_SUCCESS;
	check(keiui_present_lost(&present) == 0, "healthy is not lost");
	check(stub_queue_waits == 1U, "the queue was asked");

	/* The wait fails with the loss. */
	stub_queue_wait = VK_ERROR_DEVICE_LOST;
	check(keiui_present_lost(&present) == 1, "DEVICE_LOST is lost");

	/* Another failure is not a loss. */
	stub_queue_wait = VK_ERROR_OUT_OF_HOST_MEMORY;
	check(keiui_present_lost(&present) == 0, "another failure is not lost");

	/* Without a device nothing is asked. */
	memset(&present, 0, sizeof(present));
	stub_queue_wait = VK_ERROR_DEVICE_LOST;
	stub_queue_waits = 0U;
	check(keiui_present_lost(&present) == 0, "no device is not lost");
	check(stub_queue_waits == 0U, "no device asks nothing");

	/* The result. */
	printf("libkeiland-present-lost-host-test: %u checks, %u failures\n", checks, failures);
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
