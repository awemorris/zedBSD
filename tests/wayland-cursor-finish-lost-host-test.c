/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the cursor thread's wait for its copies when it stops
 * (kwl_cursor_thread_finish in userland/desktop/wayland/cursor-thread.c).
 *
 * It checks that fences all signalled leave the plane stopped cleanly, that
 * a fence that times out or fails for another reason keeps the plane's
 * objects (stop_failed), that a lost device ends the waits and counts as
 * finished whatever an earlier fence said, that a thread that failed waits
 * for nothing, that an image without a fence is skipped, and that
 * kwl_cursor_thread_stop returns ETIMEDOUT for a stop that failed and 0
 * otherwise.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -Wall -Wextra -Werror -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    tests/wayland-cursor-finish-lost-host-test.c \
 *    userland/desktop/wayland/secret-log.c -o <out> -pthread && <out>
 */

#include "userland/desktop/wayland/cursor-thread.c"

#include <stdlib.h>

/* The results the stubbed wait reports, one for each call, and the calls made. */
#define TEST_RESULTS	8U
static VkResult stub_results[TEST_RESULTS];
static unsigned stub_calls;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(int condition, const char *name);
static void run_case(const char *name, const VkResult *results, unsigned count, unsigned failed, unsigned fence_mask, unsigned expect_failed, unsigned expect_calls);
static void *thread_end(void *argument);
static void case_stop(const char *name, unsigned stop_failed, int expect);

/*
 * Reports the next result of the case for a wait on a fence.
 */
VkResult
vkWaitForFences(
	VkDevice device,
	uint32_t count,
	const VkFence *fences,
	VkBool32 wait_all,
	uint64_t timeout)
{
	VkResult result;

	(void)device;
	(void)count;
	(void)fences;
	(void)wait_all;
	(void)timeout;

	/* One result for each call; a call past the list is a success. */
	result = VK_SUCCESS;
	if (stub_calls < TEST_RESULTS)
		result = stub_results[stub_calls];
	stub_calls++;
	return result;
}

/*
 * Records one check.
 */
static void
check(
	int condition,
	const char *name)
{
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL: %s\n", name);
	}
}

/*
 * Runs kwl_cursor_thread_finish on a plane of three images whose fences
 * (those in fence_mask; bit 0 is image 0) are fake handles, with the
 * results the stub gives in order; checks stop_failed and the waits made.
 */
static void
run_case(
	const char *name,
	const VkResult *results,
	unsigned count,
	unsigned failed,
	unsigned fence_mask,
	unsigned expect_failed,
	unsigned expect_calls)
{
	static struct kwl_cursor_thread cursor;
	unsigned index;
	char label[96];

	/* A fresh plane of three images. */
	memset(&cursor, 0, sizeof(cursor));
	memset(stub_results, 0, sizeof(stub_results));
	for (index = 0U; index < count && index < TEST_RESULTS; index++)
		stub_results[index] = results[index];
	stub_calls = 0U;
	cursor.output.image_count = 3U;
	cursor.failed = failed;
	for (index = 0U; index < KWL_CURSOR_THREAD_IMAGES; index++) {
		if (fence_mask & (1U << index))
			cursor.fences[index] = (VkFence)(uintptr_t)(0x1000U + index);
	}

	/* The end's wait. */
	kwl_cursor_thread_finish(&cursor);

	(void)snprintf(label, sizeof(label), "%s: stop_failed is %u", name, expect_failed);
	check(cursor.stop_failed == expect_failed, label);
	(void)snprintf(label, sizeof(label), "%s: %u waits", name, expect_calls);
	check(stub_calls == expect_calls, label);
}

/*
 * Ends at once, as a cursor thread that has nothing to do does.
 */
static void *
thread_end(
	void *argument)
{
	(void)argument;
	return NULL;
}

/*
 * Stops a thread that ends at once, with stop_failed as given, and checks
 * what kwl_cursor_thread_stop returns.
 */
static void
case_stop(
	const char *name,
	unsigned stop_failed,
	int expect)
{
	static struct kwl_cursor_box box;
	static struct kwl_cursor_thread cursor;
	int result;
	char label[96];

	/* A box with its lock, and a thread started. */
	memset(&box, 0, sizeof(box));
	memset(&cursor, 0, sizeof(cursor));
	pthread_mutex_init(&box.lock, NULL);
	pthread_cond_init(&box.changed, NULL);
	cursor.box = &box;
	cursor.stop_failed = stop_failed;
	check(pthread_create(&cursor.thread, NULL, thread_end, NULL) == 0, "stop: the thread was made");
	cursor.started = 1U;

	result = kwl_cursor_thread_stop(&cursor);

	(void)snprintf(label, sizeof(label), "%s: the result is %d", name, expect);
	check(result == expect, label);
	check(cursor.started == 0U, "stop: the thread is not started any more");
	check(box.stop == 1U, "stop: the stop was requested");
}

int
main(
	void)
{
	static const VkResult all_success[] = { VK_SUCCESS, VK_SUCCESS, VK_SUCCESS };
	static const VkResult timeout_middle[] = { VK_SUCCESS, VK_TIMEOUT, VK_SUCCESS };
	static const VkResult lost_first[] = { VK_ERROR_DEVICE_LOST, VK_SUCCESS, VK_SUCCESS };
	static const VkResult lost_middle[] = { VK_SUCCESS, VK_ERROR_DEVICE_LOST, VK_SUCCESS };
	static const VkResult timeout_then_lost[] = { VK_TIMEOUT, VK_ERROR_DEVICE_LOST, VK_SUCCESS };
	static const VkResult memory_first[] = { VK_ERROR_OUT_OF_HOST_MEMORY, VK_SUCCESS, VK_SUCCESS };
	static const VkResult lost_then_timeout[] = { VK_ERROR_DEVICE_LOST, VK_TIMEOUT, VK_TIMEOUT };

	/* 1: all signalled. */
	run_case("all signalled", all_success, 3U, 0U, 7U, 0U, 3U);

	/* 2: one fence times out; the others are still waited for. */
	run_case("timeout in the middle", timeout_middle, 3U, 0U, 7U, 1U, 3U);

	/* 3: the loss at the first fence ends the waits. */
	run_case("lost at the first", lost_first, 3U, 0U, 7U, 0U, 1U);

	/* 4: the loss after a success. */
	run_case("lost in the middle", lost_middle, 3U, 0U, 7U, 0U, 2U);

	/* 5: the loss after a timeout clears the failure. */
	run_case("timeout then lost", timeout_then_lost, 3U, 0U, 7U, 0U, 2U);

	/* 6: another error keeps the objects. */
	run_case("out of memory", memory_first, 3U, 0U, 7U, 1U, 3U);

	/* 7: a thread that failed waits for nothing. */
	run_case("failed thread", timeout_middle, 3U, 1U, 7U, 0U, 0U);

	/* 8: an image without a fence is skipped. */
	run_case("no fence on image 1", all_success, 3U, 0U, 5U, 0U, 2U);

	/* The loss ends the waits, so a later timeout is never seen. */
	run_case("lost before a timeout", lost_then_timeout, 3U, 0U, 7U, 0U, 1U);

	/* The stop returns what finish decided. */
	case_stop("failed stop", 1U, ETIMEDOUT);
	case_stop("clean stop", 0U, 0);

	/* The result. */
	printf("wayland-cursor-finish-lost-host-test: %u checks, %u failures\n", checks, failures);
	if (failures != 0U)
		return 1;
	return 0;
}
