/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of an input device whose read finds no memory
 * (input-thread.c): the device is kept, rests about 20 ms without being
 * polled (the thread does not spin on its readiness), and its events arrive
 * once a read succeeds; the refusals counted match those injected.
 *
 * cc -std=gnu11 -D_GNU_SOURCE -U_FORTIFY_SOURCE -Wall -Wextra -Werror -g -I. \
 *    -Iuserland/desktop/wayland -no-pie -Wl,--unresolved-symbols=ignore-all \
 *    -fsanitize=address,undefined tests/wayland-memory-input-host-test.c \
 *    userland/desktop/wayland/input-thread.c userland/desktop/wayland/cursor-box.c \
 *    userland/desktop/wayland/pointer-accel.c -o <out> -pthread -lm && ASAN_OPTIONS=detect_leaks=0 <out>
 */

#include "kwl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* How many reads the device still refuses, with what, and the reads made. */
static unsigned test_refusals;
static int test_errno;
static unsigned test_reads;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The clocks of the compositor. */
uint64_t
kwl_microseconds(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000U + (uint64_t)now.tv_nsec / 1000U;
}

uint64_t
kwl_milliseconds(void)
{
	return kwl_microseconds() / 1000U;
}

/* A device that refuses reads with no memory while told to; its events stay in its pipe. */
static ssize_t
test_read(
	int descriptor,
	struct input_event *events,
	size_t capacity)
{
	ssize_t got;

	test_reads++;
	if (test_refusals != 0U) {
		test_refusals--;
		errno = test_errno;
		return -1;
	}
	got = read(descriptor, events, capacity * sizeof(*events));
	if (got <= 0)
		return got;
	return got / (ssize_t)sizeof(*events);
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s\n", what);
	}
}

/* A device whose reads are refused with one of the errnos is rested and kept. */
static void
case_rest(
	int refusal)
{
	static struct kwl_cursor_box box;
	static struct kwl_input_thread input;
	struct kwl_input_settings settings;
	struct kwl_input_attach device;
	struct kwl_input_event *event;
	struct kwl_input_event *next;
	struct input_event events[2];
	uint32_t counted;
	uint64_t before;
	uint64_t took;
	unsigned reports;
	unsigned step;
	int pipes[2];
	int wakes[2];

	/* The thread's state, without the thread: the steps are taken here. */
	memset(&box, 0, sizeof(box));
	memset(&input, 0, sizeof(input));
	test_errno = refusal;
	test_reads = 0U;
	memset(&settings, 0, sizeof(settings));
	check(kwl_cursor_box_init(&box, 10, 10, 640U, 480U) == 0, "cursor box");
	check(pipe(wakes) == 0 && pipe(pipes) == 0, "pipes");
	(void)fcntl(pipes[0], F_SETFL, O_NONBLOCK);
	(void)fcntl(wakes[1], F_SETFL, O_NONBLOCK);
	check(kwl_input_thread_init(&input, &box, wakes[1], test_read, &settings) == 0, "input thread");
	counted = 0U;
	input.short_count = &counted;

	/* A keyboard with a key press waiting. */
	memset(&device, 0, sizeof(device));
	device.slot = 0U;
	device.fd = pipes[0];
	device.keyboard = 1U;
	check(kwl_input_thread_attach(&input, &device) == 0, "attach");
	memset(events, 0, sizeof(events));
	events[0].type = EV_KEY;
	events[0].code = KEY_A;
	events[0].value = 1;
	events[1].type = EV_SYN;
	events[1].code = SYN_REPORT;
	check(write(pipes[1], events, sizeof(events)) == (ssize_t)sizeof(events), "events written");

	/* Three reads refused: each rests the device, so a step waits about 20 ms instead of reading again. */
	test_refusals = 3U;
	reports = 0U;
	for (step = 0U; step < 12U && reports == 0U; step++) {
		before = kwl_microseconds();
		check(kwl_input_thread_step(&input, 1000) == 1, "step");
		took = kwl_microseconds() - before;
		if (test_refusals != 0U && step % 2U == 1U)
			check(took >= 10000U && took < 500000U, "a resting device waits its time, not the whole timeout");
		for (event = kwl_input_thread_take(&input); event != NULL; event = next) {
			next = event->next;
			if (event->kind == KWL_INPUT_EVENT_FRAME)
				reports++;
			free(event);
		}
	}

	check(reports == 1U, "the key press arrived once the read succeeded");
	check(counted == 3U, "three refusals counted");
	check(test_reads == 5U, "one read a rest, then the events and the end of them");
	check(input.readers[0].active == 1U, "the device is kept");
}

int
main(void)
{
	case_rest(ENOMEM);
	case_rest(ENOBUFS);

	printf("memory input host test: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
