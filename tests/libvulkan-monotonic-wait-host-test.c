/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for libvulkan's monotonic-clock WSI condition variables
 * (userland/desktop/libvulkan/wsi-display.c and wsi-swapchain.c).
 *
 * Verifies that prepare initializes the condition variable with
 * CLOCK_MONOTONIC so a monotonic deadline sleeps for the requested interval
 * before returning ETIMEDOUT, and that a broadcast from another thread wakes
 * the waiter ahead of the deadline.
 */

#if defined(TEST_WSI_SWAPCHAIN)
#include "wsi-swapchain.c"
#define TEST_TARGET_NAME	"wsi-swapchain"
#define TEST_PREPARE()		vulkan_wsi_swapchain_prepare()
#define TEST_MUTEX		swapchain_mutex
#define TEST_CONDITION		swapchain_condition
#else
#include "wsi-display.c"
#define TEST_TARGET_NAME	"wsi-display"
#define TEST_PREPARE()		vulkan_wsi_display_prepare()
#define TEST_MUTEX		display_overlay_mutex
#define TEST_CONDITION		display_overlay_condition
#endif

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

/* Nanoseconds in one second. */
#define TEST_NS_PER_SEC		1000000000ULL

/* Monotonic timeout interval checked by the timeout case (80 ms). */
#define TEST_TIMEOUT_NS		80000000ULL

/* Upper bound on elapsed wait time and deadline for the broadcast wake case (2 s). */
#define TEST_LIMIT_NS		2000000000ULL

/* Delay before the helper thread broadcasts to wake the waiter (20 ms). */
#define TEST_BROADCAST_DELAY_NS	20000000ULL

/* Total assertions evaluated during the run. */
static unsigned checks;

/* Number of assertions that failed during the run. */
static unsigned failures;

/* Set to 1 under TEST_MUTEX by the helper thread before broadcasting. */
static int wake_signaled;

static void check(int condition, const char *name);
static int monotonic_now(uint64_t *nanoseconds);
static void make_deadline(uint64_t nanoseconds, struct timespec *deadline);
static void *broadcast_worker(void *argument);
static void case_timeout(void);
static void case_broadcast(void);

/*
 * Prepares the target condition variable and runs timeout and wake checks.
 */
int
main(
	void)
{
	int error;

	/* Initializes the WSI condition variable with the monotonic clock. */
	error = TEST_PREPARE();
	check(error == 0, "prepare returns 0");

	/* Exercises timeout duration and early broadcast wake only after prepare succeeds. */
	if (error == 0) {
		case_timeout();
		case_broadcast();
	}

	/* Reports the test tally. */
	printf("libvulkan-monotonic-wait-host-test (%s): %u checks, %u failures\n", TEST_TARGET_NAME, checks, failures);
	if (failures != 0U)
		return 1;

	/* Succeeded: all monotonic condition-variable checks held. */
	return 0;
}

/* Records one test assertion and reports any failure immediately. */
static void
check(
	int condition,
	const char *name)
{
	/* Counts every check and logs failing cases. */
	checks++;
	if (!condition) {
		failures++;
		printf("FAIL (%s): %s\n", TEST_TARGET_NAME, name);
	}

	/* Succeeded: check result has been recorded. */
	return;
}

/* Samples CLOCK_MONOTONIC in nanoseconds. */
static int
monotonic_now(
	uint64_t *nanoseconds)
{
	struct timespec now;
	int status;

	/* Reads the process's monotonic clock. */
	status = clock_gettime(CLOCK_MONOTONIC, &now);
	if (status != 0)
		return -1;

	/* Converts seconds and nanoseconds to a single 64-bit value. */
	*nanoseconds = (uint64_t)now.tv_sec * TEST_NS_PER_SEC + (uint64_t)now.tv_nsec;

	/* Succeeded: monotonic timestamp is stored in nanoseconds. */
	return 0;
}

/* Converts an absolute monotonic nanosecond timestamp into a timespec. */
static void
make_deadline(
	uint64_t nanoseconds,
	struct timespec *deadline)
{
	/* Splits total nanoseconds into whole seconds and sub-second remainder. */
	deadline->tv_sec = (time_t)(nanoseconds / TEST_NS_PER_SEC);
	deadline->tv_nsec = (long)(nanoseconds % TEST_NS_PER_SEC);

	/* Succeeded: deadline is ready for pthread_cond_timedwait. */
	return;
}

/* Sleeps briefly, then sets the wake flag and broadcasts the condition variable. */
static void *
broadcast_worker(
	void *argument)
{
	struct timespec request;
	struct timespec remaining;
	int status;

	(void)argument;

	/* Waits long enough for the main thread to enter pthread_cond_timedwait. */
	request.tv_sec = 0;
	request.tv_nsec = (long)TEST_BROADCAST_DELAY_NS;
	for (;;) {
		/* Sleeps for the remaining interval before signaling the waiter. */
		status = nanosleep(&request, &remaining);
		if (status == 0)
			break;

		/* Stops retrying on any failure other than signal interruption. */
		if (errno != EINTR)
			break;

		/* Resumes sleeping for the remaining interval after EINTR. */
		request = remaining;
	}

	/* Publishes the wake flag and wakes the waiting thread. */
	pthread_mutex_lock(&TEST_MUTEX);

	wake_signaled = 1;
	pthread_cond_broadcast(&TEST_CONDITION);

	pthread_mutex_unlock(&TEST_MUTEX);

	/* Succeeded: broadcast has been delivered. */
	return NULL;
}

/* Verifies that a monotonic deadline waits at least 80 ms and ends with ETIMEDOUT. */
static void
case_timeout(
	void)
{
	struct timespec deadline;
	uint64_t start;
	uint64_t end;
	uint64_t elapsed;
	int clock_status;
	int status;

	/* Captures the starting monotonic timestamp. */
	clock_status = monotonic_now(&start);
	check(clock_status == 0, "timeout: read start clock");
	if (clock_status != 0)
		return;

	/* Builds an 80 ms monotonic deadline from the start timestamp. */
	make_deadline(start + TEST_TIMEOUT_NS, &deadline);

	/* Waits on the condition variable until the deadline expires, retrying EINTR and spurious wakes. */
	pthread_mutex_lock(&TEST_MUTEX);

	/* Repeats the timed wait with the same deadline on spurious wakes or EINTR. */
	status = 0;
	while (status == 0 || status == EINTR)
		status = pthread_cond_timedwait(&TEST_CONDITION, &TEST_MUTEX, &deadline);

	pthread_mutex_unlock(&TEST_MUTEX);

	/* Samples the ending monotonic timestamp to measure actual wait duration. */
	clock_status = monotonic_now(&end);
	check(clock_status == 0, "timeout: read end clock");
	if (clock_status != 0)
		return;

	/* Computes elapsed time without underflow. */
	elapsed = 0ULL;
	if (end >= start)
		elapsed = end - start;

	/* Confirms ETIMEDOUT and that the wait lasted between 80 ms and 2 s. */
	check(status == ETIMEDOUT, "timeout: returns ETIMEDOUT");
	check(elapsed >= TEST_TIMEOUT_NS, "timeout: elapsed >= 80 ms");
	check(elapsed < TEST_LIMIT_NS, "timeout: elapsed < 2 s");

	/* Succeeded: timeout checks completed. */
	return;
}

/* Verifies that a broadcast from another thread wakes the waiter before the deadline. */
static void
case_broadcast(
	void)
{
	pthread_t thread;
	struct timespec deadline;
	uint64_t start;
	uint64_t end;
	uint64_t elapsed;
	int clock_status;
	int create_status;
	int status;
	int signaled;

	/* Holds the mutex while spawning the helper so its broadcast cannot precede the wait. */
	pthread_mutex_lock(&TEST_MUTEX);

	/* Resets the shared predicate and starts the helper thread. */
	wake_signaled = 0;
	create_status = pthread_create(&thread, NULL, broadcast_worker, NULL);
	if (create_status != 0) {
		pthread_mutex_unlock(&TEST_MUTEX);
		check(0, "broadcast: pthread_create");
		return;
	}

	/* Captures the starting monotonic timestamp for the 2 s wake deadline. */
	clock_status = monotonic_now(&start);
	if (clock_status != 0) {
		pthread_mutex_unlock(&TEST_MUTEX);
		(void)pthread_join(thread, NULL);
		check(0, "broadcast: read start clock");
		return;
	}

	/* Sets a 2 s monotonic deadline that the helper thread should beat easily. */
	make_deadline(start + TEST_LIMIT_NS, &deadline);

	/* Waits until the helper thread sets wake_signaled or the deadline expires. */
	status = 0;
	while (wake_signaled == 0) {
		/* Sleeps until broadcast or deadline, retrying on EINTR. */
		status = pthread_cond_timedwait(&TEST_CONDITION, &TEST_MUTEX, &deadline);
		if (status != 0 && status != EINTR)
			break;
	}

	/* Snapshots the shared wake flag before releasing the mutex. */
	signaled = wake_signaled;

	pthread_mutex_unlock(&TEST_MUTEX);

	/* Measures the wake time before joining the helper thread. */
	clock_status = monotonic_now(&end);
	(void)pthread_join(thread, NULL);
	check(clock_status == 0, "broadcast: read end clock");
	if (clock_status != 0)
		return;

	/* Computes elapsed time without underflow. */
	elapsed = 0ULL;
	if (end >= start)
		elapsed = end - start;

	/* Confirms an early wake delivered by the broadcast before the deadline. */
	check(status == 0, "broadcast: returns 0");
	check(signaled != 0, "broadcast: wake_signaled observed");
	check(elapsed < TEST_LIMIT_NS, "broadcast: woke before 2 s deadline");

	/* Succeeded: broadcast wake checks completed. */
	return;
}
