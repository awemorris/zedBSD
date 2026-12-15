/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the compositor's finding of a GPU loss
 * (userland/desktop/wayland/gpu-lost.c) and of the state it follows.
 *
 * It checks that a call naming the loss records it once with its site and
 * wakes the event loop, that a failure the frame fences show to be a loss
 * is one while any other failure is not, that a loss already being
 * answered explains every later failure, and that nothing is asked
 * without a device.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland tests/wayland-gpu-lost-host-test.c -o <out> && <out>
 */

#include "userland/desktop/wayland/gpu-lost.c"

#include <stdlib.h>
#include <string.h>

/* The result the stubbed fences report, and how many times the stubs were reached. */
static VkResult stub_fence_status;
static unsigned stub_status_calls;
static unsigned stub_wakes;
static int stub_wake_descriptor;

/* The case's server and compositor. */
static struct kwl_server *server;
static struct kwl_compose *compose;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static int site_is(const char *name);
static void test_reset(void);
static void case_named_loss(void);
static void case_loss_recorded_once(void);
static void case_fence_confirms(void);
static void case_other_failure(void);
static void case_loss_explains_later_failures(void);
static void case_without_device(void);

/*
 * Reports a stubbed fence's state.
 */
VkResult
vkGetFenceStatus(
	VkDevice device,
	VkFence fence)
{
	(void)device;
	(void)fence;

	/* The count of fences looked at, and what they say. */
	stub_status_calls++;
	return stub_fence_status;
}

/*
 * Counts a wake of the event loop.
 */
void
kwl_thread_wake(
	int descriptor)
{
	/* The descriptor the wake was written to, and one wake more. */
	stub_wake_descriptor = descriptor;
	stub_wakes++;
}

/*
 * Reports a time that moves on with each call.
 */
uint64_t
kwl_milliseconds(
	void)
{
	static uint64_t now;

	/* A clock that moves, so that the loss's time is not zero. */
	now += 10U;
	return now;
}

/*
 * Runs every case and reports the count.
 */
int
main(
	void)
{
	/* The cases, each from a fresh server. */
	case_named_loss();
	case_loss_recorded_once();
	case_fence_confirms();
	case_other_failure();
	case_loss_explains_later_failures();
	case_without_device();

	/* The result. */
	printf("wayland-gpu-lost-host-test: %u checks, %u failures\n", checks, failures);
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
 * Tells whether the loss was recorded with the site given.
 */
static int
site_is(
	const char *name)
{
	/* A loss never recorded has no site. */
	if (server->gpu_lost_site == NULL)
		return 0;

	/* Succeeded: whether the recorded site is the one asked. */
	return strcmp(server->gpu_lost_site, name) == 0;
}

/*
 * Makes a fresh server and compositor with a device and its frame fences.
 */
static void
test_reset(void)
{
	unsigned index;

	/* The previous case's records go; the new ones start empty. */
	free(server);
	free(compose);
	server = calloc(1U, sizeof(*server));
	compose = calloc(1U, sizeof(*compose));
	if (server == NULL || compose == NULL)
		exit(2);

	/* A device and a fence in every slot; the descriptor of the wake pipe's write end. */
	compose->device = (VkDevice)(uintptr_t)0x1000U;
	for (index = 0U; index < KWL_FRAME_SLOTS; index++)
		compose->slots[index].fence = (VkFence)(uintptr_t)(0x2000U + index);
	server->compose = compose;
	server->wake[1] = 7;

	/* The stubs' counts start again, and the fences are healthy. */
	stub_fence_status = VK_SUCCESS;
	stub_status_calls = 0U;
	stub_wakes = 0U;
	stub_wake_descriptor = -1;
}

/*
 * A call that names the loss records it and wakes the event loop.
 */
static void
case_named_loss(void)
{
	int lost;

	/* A fresh server whose call reports VK_ERROR_DEVICE_LOST. */
	test_reset();
	lost = kwl_gpu_lost_check(server, "present", VK_ERROR_DEVICE_LOST);

	/* The loss is told, recorded with its site, and the loop is woken on its pipe. */
	check(lost == 1, "named loss: check reports a loss");
	check(server->gpu_state == KWL_GPU_LOST_PENDING, "named loss: state is lost-pending");
	check(site_is("present"), "named loss: site recorded");
	check(server->gpu_lost_result == (int)VK_ERROR_DEVICE_LOST, "named loss: result recorded");
	check(server->gpu_lost_count == 1U, "named loss: counted once");
	check(server->gpu_lost_ms != 0U, "named loss: time recorded");
	check(stub_wakes == 1U, "named loss: loop woken once");
	check(stub_wake_descriptor == 7, "named loss: woken on the wake pipe");
	check(stub_status_calls == 0U, "named loss: fences not asked");
}

/*
 * A second loss while the first is answered changes nothing.
 */
static void
case_loss_recorded_once(void)
{
	/* The first loss, then a second naming another site. */
	test_reset();
	kwl_gpu_lost(server, "acquire", VK_ERROR_DEVICE_LOST);
	kwl_gpu_lost(server, "submit", VK_ERROR_DEVICE_LOST);

	/* Only the first is kept and only one wake went out. */
	check(site_is("acquire"), "recorded once: first site kept");
	check(server->gpu_lost_count == 1U, "recorded once: counted once");
	check(stub_wakes == 1U, "recorded once: one wake");
}

/*
 * A failure with another result is a loss when a fence names one.
 */
static void
case_fence_confirms(void)
{
	int lost;

	/* A submit that failed with the memory error the library lists, with the fences naming a loss. */
	test_reset();
	stub_fence_status = VK_ERROR_DEVICE_LOST;
	lost = kwl_gpu_lost_check(server, "submit", VK_ERROR_OUT_OF_DEVICE_MEMORY);

	/* The failure was the loss; the result the call gave is what the log keeps. */
	check(lost == 1, "fence confirms: check reports a loss");
	check(server->gpu_state == KWL_GPU_LOST_PENDING, "fence confirms: state is lost-pending");
	check(server->gpu_lost_result == (int)VK_ERROR_OUT_OF_DEVICE_MEMORY, "fence confirms: result kept");
	check(site_is("submit"), "fence confirms: site recorded");
}

/*
 * A failure that no fence calls a loss is the caller's own failure.
 */
static void
case_other_failure(void)
{
	int lost;

	/* A submit that failed with healthy fences. */
	test_reset();
	lost = kwl_gpu_lost_check(server, "submit", VK_ERROR_OUT_OF_DEVICE_MEMORY);

	/* Not a loss: the state is untouched, every slot's fence was asked, and nothing woke the loop. */
	check(lost == 0, "other failure: check reports no loss");
	check(server->gpu_state == KWL_GPU_RUNNING, "other failure: state stays running");
	check(server->gpu_lost_count == 0U, "other failure: nothing counted");
	check(stub_status_calls == KWL_FRAME_SLOTS, "other failure: every slot's fence asked");
	check(stub_wakes == 0U, "other failure: loop not woken");
}

/*
 * After a loss every later failure is a part of it, whatever the result.
 */
static void
case_loss_explains_later_failures(void)
{
	int lost;

	/* A loss found, then an unrelated-looking failure with healthy fences. */
	test_reset();
	kwl_gpu_lost(server, "hotplug", VK_ERROR_DEVICE_LOST);
	stub_status_calls = 0U;
	lost = kwl_gpu_lost_check(server, "task", VK_ERROR_OUT_OF_HOST_MEMORY);

	/* It is explained by the loss, without asking the fences or recording another. */
	check(lost == 1, "later failure: explained by the loss");
	check(stub_status_calls == 0U, "later failure: fences not asked");
	check(server->gpu_lost_count == 1U, "later failure: not counted again");
	check(site_is("hotplug"), "later failure: first site kept");
}

/*
 * Without a compositor or a device nothing is asked and nothing is lost.
 */
static void
case_without_device(void)
{
	int lost;
	int confirmed;

	/* A compositor whose device is gone. */
	test_reset();
	compose->device = VK_NULL_HANDLE;
	stub_fence_status = VK_ERROR_DEVICE_LOST;
	confirmed = kwl_gpu_lost_confirm(compose);
	lost = kwl_gpu_lost_check(server, "task", VK_ERROR_UNKNOWN);

	/* No fence is asked, so no loss is found. */
	check(confirmed == 0, "no device: confirm reports no loss");
	check(lost == 0, "no device: check reports no loss");
	check(stub_status_calls == 0U, "no device: no fence asked");

	/* No compositor at all. */
	confirmed = kwl_gpu_lost_confirm(NULL);
	check(confirmed == 0, "no compositor: confirm reports no loss");

	/* A slot whose fence was never made is skipped. */
	test_reset();
	compose->slots[0].fence = VK_NULL_HANDLE;
	stub_fence_status = VK_SUCCESS;
	confirmed = kwl_gpu_lost_confirm(compose);
	check(confirmed == 0, "unmade fence: confirm reports no loss");
	check(stub_status_calls == KWL_FRAME_SLOTS - 1U, "unmade fence: skipped");
}
