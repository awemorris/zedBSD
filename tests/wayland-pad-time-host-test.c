/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the time a touch pad's reports are judged by
 * (input-thread.c): a tap's length, a scroll's speed and the time a drag may
 * follow a tap come from when the reports were made, not from when the
 * thread read them.  The clock and the device are the test's own, so a
 * thread that reads late is made without waiting.
 *
 * tests/wayland-pad-time-host-test.sh builds and runs it.
 */

#include "kwl.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The evdev codes of a touch pad's fingers. */
#define TEST_MT_SLOT		0x2fU
#define TEST_MT_X		0x35U
#define TEST_MT_Y		0x36U
#define TEST_MT_ID		0x39U

/* The pad: a tenth of a millimetre a unit, 110 by 60 millimetres. */
#define TEST_RESOLUTION		10
#define TEST_WIDTH		1100
#define TEST_HEIGHT		600

/* When the first report is made (milliseconds). */
#define TEST_START_MS		100000U

/* The most events a case's device holds. */
#define TEST_EVENTS		256U

/* The test's clock, and the events the device holds and has given. */
static uint64_t test_now_ms;
static struct input_event test_events[TEST_EVENTS];
static unsigned test_count;
static unsigned test_given;

/* The input thread and its box, and the descriptor that is always ready. */
static struct kwl_cursor_box test_box;
static struct kwl_input_thread test_input;
static int test_ready[2];
static int test_wakes[2];

/* What a case's actions came to. */
static unsigned test_presses;
static unsigned test_releases;
static int64_t test_scrolled;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

static ssize_t test_read(int descriptor, struct input_event *events, size_t capacity);
static void test_event(uint64_t at_ms, unsigned type, unsigned code, int value);
static void test_land(uint64_t at_ms, int slot, int id, int x, int y);
static void test_move(uint64_t at_ms, int slot, int x, int y);
static void test_lift(uint64_t at_ms, int slot);
static void test_report(uint64_t at_ms);
static void test_open(void);
static void test_give_up(const char *what, int error);
static void test_step(uint64_t now_ms);
static void test_actions(const struct kwl_touchpad_actions *actions);
static void test_check(int passed, const char *what, long long got, long long wanted);
static void case_late_tap(void);
static void case_long_press(void);
static int64_t scroll_read_every(unsigned reports);
static void case_scroll(void);
static void case_drag_time(uint64_t gap_ms, unsigned presses);

/*
 * Reads the compositor's clock in milliseconds, which here is the test's.
 */
uint64_t
kwl_milliseconds(
	void)
{
	/* The time the case is at. */
	return test_now_ms;
}

/*
 * Reads the same clock in microseconds.
 */
uint64_t
kwl_microseconds(
	void)
{
	/* The time the case is at. */
	return test_now_ms * 1000U;
}

/*
 * Runs the cases and reports how many of their checks failed.
 */
int
main(
	void)
{
	ssize_t written;
	int error;

	/* The pipe that stands for the pad's descriptor. */
	error = pipe(test_ready);
	if (error != 0) {
		perror("pipe");
		return 1;
	}

	/* The main thread's wake pipe, whose writer never waits. */
	error = pipe(test_wakes);
	if (error != 0) {
		perror("pipe");
		return 1;
	}

	/* A byte never read keeps the pad's descriptor ready for every poll. */
	(void)fcntl(test_wakes[1], F_SETFL, O_NONBLOCK);
	written = write(test_ready[1], "x", 1U);
	if (written != 1) {
		perror("write");
		return 1;
	}

	/* Each case starts its own thread state and its own clock. */
	case_late_tap();
	case_long_press();
	case_scroll();
	case_drag_time(290U, 2U);
	case_drag_time(310U, 1U);

	/* The result. */
	printf("pad time host test: %u checks, %u failures\n", test_checks, test_failures);
	if (test_failures != 0U)
		return 1;

	/* Succeeded: every check passed. */
	return 0;
}

/* The device's read: the events not given yet, then nothing ready. */
static ssize_t
test_read(
	int descriptor,
	struct input_event *events,
	size_t capacity)
{
	size_t count;

	/* The descriptor only says that the pad is ready; the events are the test's. */
	(void)descriptor;

	/* Nothing is left: the thread polls again. */
	count = test_count - test_given;
	if (count == 0U) {
		errno = EAGAIN;
		return -1;
	}

	/* No more than the reader's buffer holds. */
	if (count > capacity)
		count = capacity;

	/* Gives them in their order. */
	memcpy(events, &test_events[test_given], count * sizeof(events[0]));
	test_given += (unsigned)count;

	/* Succeeded: the events are read. */
	return (ssize_t)count;
}

/* Gives the device an event made at a time. */
static void
test_event(
	uint64_t at_ms,
	unsigned type,
	unsigned code,
	int value)
{
	struct input_event *event;

	/* The device holds every event of a case. */
	if (test_count == TEST_EVENTS) {
		fprintf(stderr, "too many events\n");
		exit(1);
	}

	/* The event, stamped as the kernel stamps it. */
	event = &test_events[test_count];
	test_count++;
	memset(event, 0, sizeof(*event));
	event->time.tv_sec = (time_t)(at_ms / 1000U);
	event->time.tv_usec = (long)(at_ms % 1000U) * 1000;
	event->type = (uint16_t)type;
	event->code = (uint16_t)code;
	event->value = value;
}

/* A finger lands in a slot, with an identity of its own. */
static void
test_land(
	uint64_t at_ms,
	int slot,
	int id,
	int x,
	int y)
{
	test_event(at_ms, EV_ABS, TEST_MT_SLOT, slot);
	test_event(at_ms, EV_ABS, TEST_MT_ID, id);
	test_event(at_ms, EV_ABS, TEST_MT_X, x);
	test_event(at_ms, EV_ABS, TEST_MT_Y, y);
}

/* The finger of a slot moves to a place. */
static void
test_move(
	uint64_t at_ms,
	int slot,
	int x,
	int y)
{
	test_event(at_ms, EV_ABS, TEST_MT_SLOT, slot);
	test_event(at_ms, EV_ABS, TEST_MT_X, x);
	test_event(at_ms, EV_ABS, TEST_MT_Y, y);
}

/* The finger of a slot lifts. */
static void
test_lift(
	uint64_t at_ms,
	int slot)
{
	test_event(at_ms, EV_ABS, TEST_MT_SLOT, slot);
	test_event(at_ms, EV_ABS, TEST_MT_ID, -1);
}

/* Ends a report. */
static void
test_report(
	uint64_t at_ms)
{
	test_event(at_ms, EV_SYN, SYN_REPORT, 0);
}

/* Starts a case: an input thread (its steps are taken here) with one touch pad. */
static void
test_open(
	void)
{
	struct kwl_input_settings settings;
	struct kwl_input_attach device;
	int error;

	/* No event and no action yet. */
	test_now_ms = TEST_START_MS;
	test_count = 0U;
	test_given = 0U;
	test_presses = 0U;
	test_releases = 0U;
	test_scrolled = 0;

	/* The settings: every speed plain. */
	memset(&test_box, 0, sizeof(test_box));
	memset(&test_input, 0, sizeof(test_input));
	memset(&settings, 0, sizeof(settings));
	settings.touchpad_speed = 100;
	settings.touchpad_scroll_speed = 100;

	/* The box the pointer moves in. */
	error = kwl_cursor_box_init(&test_box, 10, 10, 640U, 480U);
	if (error != 0)
		test_give_up("the cursor box", error);

	/* The thread's state, without the thread. */
	error = kwl_input_thread_init(&test_input, &test_box, test_wakes[1], test_read, &settings);
	if (error != 0)
		test_give_up("the input thread", error);

	/* The pad, read from the first step on. */
	memset(&device, 0, sizeof(device));
	device.fd = test_ready[0];
	device.pointer = 1U;
	device.touchpad = 1U;
	device.resolution_x = TEST_RESOLUTION;
	device.resolution_y = TEST_RESOLUTION;
	device.pad_x_maximum = TEST_WIDTH;
	device.pad_y_maximum = TEST_HEIGHT;
	error = kwl_input_thread_attach(&test_input, &device);
	if (error != 0)
		test_give_up("the pad", error);
}

/* Ends the test when a case cannot be set up. */
static void
test_give_up(
	const char *what,
	int error)
{
	/* No check can run without it. */
	fprintf(stderr, "%s could not be made: %d\n", what, error);
	exit(1);
}

/* Runs one pass of the thread at a time, and adds up what the pad's actions say. */
static void
test_step(
	uint64_t now_ms)
{
	struct kwl_input_event *event;
	struct kwl_input_event *next;
	int going;

	/* The pass, which waits for nothing. */
	test_now_ms = now_ms;
	going = kwl_input_thread_step(&test_input, 0);
	test_check(going == 1, "the thread goes on", going, 1);

	/* Takes each event the pass left for the main thread. */
	for (event = kwl_input_thread_take(&test_input); event != NULL; event = next) {
		next = event->next;
		if (event->kind == KWL_INPUT_EVENT_TOUCHPAD)
			test_actions(&event->u.pad.actions);

		/* The event is the taker's to free. */
		free(event);
	}
}

/* Adds up the presses, the releases and the distance scrolled of a pad's actions. */
static void
test_actions(
	const struct kwl_touchpad_actions *actions)
{
	const struct kwl_touchpad_action *action;
	unsigned index;

	/* Counts each action by its kind. */
	for (index = 0U; index < actions->count; index++) {
		action = &actions->actions[index];
		if (action->kind == KWL_TOUCHPAD_SCROLL) {
			test_scrolled += action->vertical_fixed;
		} else if (action->kind == KWL_TOUCHPAD_BUTTON && action->pressed != 0U) {
			test_presses++;
		} else if (action->kind == KWL_TOUCHPAD_BUTTON) {
			test_releases++;
		}
	}
}

/* Counts a check, and says what failed. */
static void
test_check(
	int passed,
	const char *what,
	long long got,
	long long wanted)
{
	/* A check that holds says nothing. */
	test_checks++;
	if (passed)
		return;

	/* One that does not says what came instead. */
	test_failures++;
	fprintf(stderr, "FAIL %s: %lld, wanted %lld\n", what, got, wanted);
}

/* A tap of 100 ms whose lift is read 400 ms late is still a click. */
static void
case_late_tap(
	void)
{
	/* The finger lands, and its report is read at once. */
	test_open();
	test_land(TEST_START_MS, 0, 1, 500, 300);
	test_report(TEST_START_MS);
	test_step(TEST_START_MS);

	/* It lifts 100 ms later, and the thread reads that only 400 ms after. */
	test_lift(TEST_START_MS + 100U, 0);
	test_report(TEST_START_MS + 100U);
	test_step(TEST_START_MS + 500U);
	test_check(test_presses == 1U, "a tap read late: presses", test_presses, 1);
	test_check(test_releases == 1U, "a tap read late: releases", test_releases, 1);
}

/* A finger that lay 600 ms is no tap, also when its landing and its lift are read together. */
static void
case_long_press(
	void)
{
	/* Both reports wait until the finger has lifted. */
	test_open();
	test_land(TEST_START_MS, 0, 1, 500, 300);
	test_report(TEST_START_MS);
	test_lift(TEST_START_MS + 600U, 0);
	test_report(TEST_START_MS + 600U);
	test_step(TEST_START_MS + 601U);
	test_check(test_presses == 0U, "a long touch read at once: presses", test_presses, 0);
}

/* Scrolls two fingers 20 mm in 160 ms, the reports read a number at a time, and gives the distance. */
static int64_t
scroll_read_every(
	unsigned reports)
{
	uint64_t at_ms;
	unsigned index;

	/* Both fingers land in the middle of the pad. */
	test_open();
	at_ms = TEST_START_MS;
	test_land(at_ms, 0, 1, 500, 200);
	test_land(at_ms, 1, 2, 700, 200);
	test_report(at_ms);
	test_step(at_ms);

	/* A millimetre every 8 ms, read after every so many reports. */
	for (index = 1U; index <= 20U; index++) {
		at_ms = TEST_START_MS + 8U * index;
		test_move(at_ms, 0, 500, 200 + 10 * (int)index);
		test_move(at_ms, 1, 700, 200 + 10 * (int)index);
		test_report(at_ms);
		if (index % reports == 0U)
			test_step(at_ms);
	}

	/* Succeeded: the distance in 256ths of a pixel. */
	return test_scrolled;
}

/* The same fingers scroll the same distance however their reports are read. */
static void
case_scroll(
	void)
{
	int64_t each;
	int64_t bunched;

	/* The reports read one by one, and four at a time. */
	each = scroll_read_every(1U);
	bunched = scroll_read_every(4U);

	/* The distance is the same, and not nothing. */
	test_check(each != 0, "a scroll moves", each, 1);
	test_check(each == bunched, "a scroll read four reports at a time", bunched, each);
	printf("scroll: each=%lld bunched=%lld\n", (long long)each, (long long)bunched);
}

/* A second tap a while after the first one's lift, which was read 100 ms late; the drag time is counted from the lift. */
static void
case_drag_time(
	uint64_t gap_ms,
	unsigned presses)
{
	uint64_t lift_ms;
	uint64_t due_ms;

	/* The first tap, its lift read late. */
	test_open();
	test_land(TEST_START_MS, 0, 1, 500, 300);
	test_report(TEST_START_MS);
	test_step(TEST_START_MS);
	lift_ms = TEST_START_MS + 50U;
	test_lift(lift_ms, 0);
	test_report(lift_ms);
	test_step(lift_ms + 100U);

	/* The thread's own timer ends the drag time 300 ms after the lift. */
	due_ms = kwl_touchpad_due(&test_input.readers[0].pad);
	test_check(due_ms == lift_ms + 300U, "the end of the drag time", (long long)due_ms, (long long)(lift_ms + 300U));

	/* A finger lands after the gap. */
	test_land(lift_ms + gap_ms, 0, 2, 500, 300);
	test_report(lift_ms + gap_ms);
	test_step(lift_ms + gap_ms);

	/* It moves 5 mm: a drag's press within the time, a plain motion after it. */
	test_move(lift_ms + gap_ms + 8U, 0, 550, 300);
	test_report(lift_ms + gap_ms + 8U);
	test_step(lift_ms + gap_ms + 8U);
	test_check(test_presses == presses, "presses after the gap", test_presses, presses);
}
