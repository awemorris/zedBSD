/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of the edges' swipes with what a touch pad told of two
 * fingers: one that takes a fingertip lying at its top edge for a palm until
 * it moves.  The pad's contacts go through the touch state machine
 * (src/drivers/generic/hid-touch.c) and the touch pad layer
 * (userland/desktop/wayland/touchpad.c) as in the system.
 *
 * A record holds a contact's place where it came, every 0.2 s while it was a
 * palm, where it became a finger and where it lifted; the places between are
 * put on the line.  The pad never took the touches from the bottom edge for
 * palms, so no place of theirs is known but the ends; they are given a rest
 * of 0.6 s from the second finger on.
 */

#include <drivers/generic/hid-touch.h>
#include <uapi/input.h>

#include "userland/desktop/wayland/touchpad.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The time between two reports of the pad, and the rest given to the touches from the bottom edge (ms). */
#define REPORT_MS		7
#define BOTTOM_REST_MS		600

/* The pad's size and its units a millimetre. */
#define PAD_WIDTH		1340
#define PAD_HEIGHT		764
#define PAD_RESOLUTION		12

/* The fingers of a touch. */
#define FINGERS			2U

/* One place of a contact: in which touch, when (ms from the touch's beginning), which finger, whether it touches, whether the pad trusts it, and where. */
struct place {
	unsigned touch;
	int32_t ms;
	unsigned finger;
	int32_t tip;
	int32_t confidence;
	int32_t x;
	int32_t y;
};

/* What a touch has to be: the edge's swipe it begins, or none for a scroll. */
struct touch {
	const char *what;
	uint32_t gesture;
};

/* The touches, in the record's order. */
static const struct touch touches[] = {
	{ "held at the top, 1", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "held at the top, 2", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "held at the top, 3", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "held at the top, 4", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "held at the top, 5", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "held at the top, 6", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "held at the bottom, 1", KWL_TOUCHPAD_GESTURE_BOTTOM2 },
	{ "held at the bottom, 2", KWL_TOUCHPAD_GESTURE_BOTTOM2 },
	{ "a scroll in the middle", KWL_TOUCHPAD_GESTURE_NONE },
	{ "held at the bottom, 3", KWL_TOUCHPAD_GESTURE_BOTTOM2 },
	{ "held at the bottom, 4", KWL_TOUCHPAD_GESTURE_BOTTOM2 },
	{ "moved from the top after a short rest, 1", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "moved from the top after a short rest, 2", KWL_TOUCHPAD_GESTURE_TOP2 },
	{ "moved from the top after a short rest, 3", KWL_TOUCHPAD_GESTURE_TOP2 }
};

/* The places. */
static const struct place places[] = {
	/* Touch 1. */
	{ 0U, 0, 0U, 1, 0, 538, 0 },
	{ 0U, 0, 1U, 1, 0, 711, 0 },
	{ 0U, 200, 0U, 1, 0, 522, 30 },
	{ 0U, 200, 1U, 1, 0, 700, 26 },
	{ 0U, 404, 0U, 1, 0, 522, 31 },
	{ 0U, 404, 1U, 1, 0, 699, 26 },
	{ 0U, 608, 0U, 1, 0, 521, 30 },
	{ 0U, 608, 1U, 1, 0, 698, 20 },
	{ 0U, 812, 0U, 1, 0, 521, 31 },
	{ 0U, 812, 1U, 1, 0, 698, 21 },
	{ 0U, 1016, 0U, 1, 0, 521, 31 },
	{ 0U, 1016, 1U, 1, 0, 698, 22 },
	{ 0U, 1219, 0U, 1, 0, 521, 32 },
	{ 0U, 1219, 1U, 1, 0, 698, 22 },
	{ 0U, 1423, 0U, 1, 0, 521, 35 },
	{ 0U, 1423, 1U, 1, 0, 698, 27 },
	{ 0U, 1473, 0U, 1, 1, 520, 43 },
	{ 0U, 1487, 1U, 1, 1, 698, 43 },
	{ 0U, 3357, 0U, 0, 1, 516, 665 },
	{ 0U, 3363, 1U, 0, 1, 687, 657 },

	/* Touch 2. */
	{ 1U, 0, 0U, 1, 0, 497, 0 },
	{ 1U, 22, 1U, 1, 0, 668, 0 },
	{ 1U, 204, 0U, 1, 0, 498, 24 },
	{ 1U, 226, 1U, 1, 0, 669, 6 },
	{ 1U, 408, 0U, 1, 0, 498, 27 },
	{ 1U, 429, 1U, 1, 0, 669, 13 },
	{ 1U, 612, 0U, 1, 0, 498, 29 },
	{ 1U, 633, 1U, 1, 0, 669, 19 },
	{ 1U, 816, 0U, 1, 0, 498, 31 },
	{ 1U, 837, 1U, 1, 0, 669, 20 },
	{ 1U, 1020, 0U, 1, 0, 498, 31 },
	{ 1U, 1041, 1U, 1, 0, 669, 22 },
	{ 1U, 1224, 0U, 1, 0, 498, 32 },
	{ 1U, 1245, 1U, 1, 0, 670, 24 },
	{ 1U, 1379, 0U, 1, 1, 496, 43 },
	{ 1U, 1400, 1U, 1, 1, 670, 44 },
	{ 1U, 2693, 0U, 0, 1, 438, 568 },
	{ 1U, 2700, 1U, 0, 1, 609, 566 },

	/* Touch 3. */
	{ 2U, 0, 0U, 1, 0, 660, 0 },
	{ 2U, 70, 1U, 1, 0, 490, 18 },
	{ 2U, 204, 0U, 1, 0, 664, 0 },
	{ 2U, 274, 1U, 1, 0, 490, 17 },
	{ 2U, 408, 0U, 1, 0, 665, 11 },
	{ 2U, 478, 1U, 1, 0, 488, 30 },
	{ 2U, 612, 0U, 1, 0, 665, 19 },
	{ 2U, 682, 1U, 1, 0, 488, 34 },
	{ 2U, 815, 0U, 1, 0, 665, 24 },
	{ 2U, 886, 1U, 1, 0, 488, 35 },
	{ 2U, 1019, 0U, 1, 0, 666, 26 },
	{ 2U, 1090, 1U, 1, 0, 488, 36 },
	{ 2U, 1188, 1U, 1, 1, 489, 44 },
	{ 2U, 1209, 0U, 1, 1, 668, 45 },
	{ 2U, 1842, 0U, 0, 1, 654, 397 },
	{ 2U, 1842, 1U, 0, 1, 480, 402 },

	/* Touch 4. */
	{ 3U, 0, 0U, 1, 0, 470, 28 },
	{ 3U, 84, 1U, 1, 0, 641, 16 },
	{ 3U, 204, 0U, 1, 0, 470, 33 },
	{ 3U, 288, 1U, 1, 0, 642, 21 },
	{ 3U, 408, 0U, 1, 0, 469, 33 },
	{ 3U, 492, 1U, 1, 0, 643, 21 },
	{ 3U, 611, 0U, 1, 0, 469, 27 },
	{ 3U, 696, 1U, 1, 0, 643, 13 },
	{ 3U, 815, 0U, 1, 0, 469, 22 },
	{ 3U, 900, 1U, 1, 0, 643, 8 },
	{ 3U, 1019, 0U, 1, 0, 468, 10 },
	{ 3U, 1104, 1U, 1, 0, 641, 0 },
	{ 3U, 1223, 0U, 1, 0, 467, 0 },
	{ 3U, 1307, 1U, 1, 0, 640, 0 },
	{ 3U, 1427, 0U, 1, 0, 467, 0 },
	{ 3U, 1511, 1U, 1, 0, 640, 0 },
	{ 3U, 1631, 0U, 1, 0, 467, 0 },
	{ 3U, 1715, 1U, 1, 0, 640, 0 },
	{ 3U, 1835, 0U, 1, 0, 467, 0 },
	{ 3U, 1919, 1U, 1, 0, 640, 0 },
	{ 3U, 2039, 0U, 1, 0, 467, 0 },
	{ 3U, 2123, 1U, 1, 0, 639, 0 },
	{ 3U, 2242, 0U, 1, 0, 467, 1 },
	{ 3U, 2327, 1U, 1, 0, 639, 0 },
	{ 3U, 2446, 0U, 1, 0, 467, 1 },
	{ 3U, 2531, 1U, 1, 0, 639, 0 },
	{ 3U, 2650, 0U, 1, 0, 467, 2 },
	{ 3U, 2735, 1U, 1, 0, 638, 0 },
	{ 3U, 2854, 0U, 1, 0, 467, 2 },
	{ 3U, 2938, 1U, 1, 0, 638, 0 },
	{ 3U, 3058, 0U, 1, 0, 467, 3 },
	{ 3U, 3142, 1U, 1, 0, 638, 0 },
	{ 3U, 3262, 0U, 1, 0, 467, 6 },
	{ 3U, 3346, 1U, 1, 0, 638, 2 },
	{ 3U, 3466, 0U, 1, 0, 468, 32 },
	{ 3U, 3487, 0U, 1, 1, 468, 43 },
	{ 3U, 3501, 1U, 1, 1, 639, 46 },
	{ 3U, 4400, 0U, 0, 1, 442, 571 },
	{ 3U, 4400, 1U, 0, 1, 611, 562 },

	/* Touch 5. */
	{ 4U, 0, 1U, 1, 0, 470, 0 },
	{ 4U, 57, 0U, 1, 0, 637, 0 },
	{ 4U, 204, 1U, 1, 0, 469, 0 },
	{ 4U, 261, 0U, 1, 0, 639, 0 },
	{ 4U, 408, 1U, 1, 0, 468, 0 },
	{ 4U, 464, 0U, 1, 0, 648, 3 },
	{ 4U, 612, 1U, 1, 0, 467, 13 },
	{ 4U, 668, 0U, 1, 0, 649, 13 },
	{ 4U, 816, 1U, 1, 0, 467, 18 },
	{ 4U, 872, 0U, 1, 0, 649, 15 },
	{ 4U, 1020, 1U, 1, 0, 467, 18 },
	{ 4U, 1076, 0U, 1, 0, 649, 16 },
	{ 4U, 1224, 1U, 1, 0, 467, 21 },
	{ 4U, 1280, 0U, 1, 0, 649, 16 },
	{ 4U, 1428, 1U, 1, 0, 467, 21 },
	{ 4U, 1484, 0U, 1, 0, 649, 16 },
	{ 4U, 1632, 1U, 1, 0, 467, 21 },
	{ 4U, 1688, 0U, 1, 0, 649, 16 },
	{ 4U, 1836, 1U, 1, 0, 467, 21 },
	{ 4U, 1892, 0U, 1, 0, 649, 16 },
	{ 4U, 2039, 1U, 1, 0, 467, 21 },
	{ 4U, 2096, 0U, 1, 0, 649, 16 },
	{ 4U, 2243, 1U, 1, 0, 467, 24 },
	{ 4U, 2299, 0U, 1, 0, 649, 22 },
	{ 4U, 2419, 0U, 1, 1, 644, 42 },
	{ 4U, 2419, 1U, 1, 1, 463, 42 },
	{ 4U, 4092, 1U, 0, 1, 399, 694 },
	{ 4U, 4099, 0U, 0, 1, 570, 681 },

	/* Touch 6. */
	{ 5U, 0, 0U, 1, 0, 513, 0 },
	{ 5U, 14, 1U, 1, 0, 688, 0 },
	{ 5U, 204, 0U, 1, 0, 497, 33 },
	{ 5U, 219, 1U, 1, 0, 672, 26 },
	{ 5U, 408, 0U, 1, 0, 497, 29 },
	{ 5U, 422, 1U, 1, 0, 671, 18 },
	{ 5U, 612, 0U, 1, 0, 497, 30 },
	{ 5U, 626, 1U, 1, 0, 671, 18 },
	{ 5U, 816, 0U, 1, 0, 496, 29 },
	{ 5U, 830, 1U, 1, 0, 669, 17 },
	{ 5U, 1020, 0U, 1, 0, 496, 31 },
	{ 5U, 1034, 1U, 1, 0, 669, 17 },
	{ 5U, 1224, 0U, 1, 0, 496, 31 },
	{ 5U, 1238, 1U, 1, 0, 669, 17 },
	{ 5U, 1428, 0U, 1, 0, 496, 32 },
	{ 5U, 1442, 1U, 1, 0, 669, 18 },
	{ 5U, 1632, 0U, 1, 0, 496, 32 },
	{ 5U, 1646, 1U, 1, 0, 669, 20 },
	{ 5U, 1786, 0U, 1, 1, 495, 43 },
	{ 5U, 1815, 1U, 1, 1, 667, 45 },
	{ 5U, 2637, 1U, 0, 1, 630, 404 },
	{ 5U, 2644, 0U, 0, 1, 459, 416 },

	/* Touch 7. */
	{ 6U, 0, 1U, 1, 1, 660, 764 },
	{ 6U, 760, 0U, 1, 1, 484, 764 },
	{ 6U, 1940, 0U, 0, 1, 510, 17 },
	{ 6U, 1940, 1U, 0, 1, 677, 23 },

	/* Touch 8. */
	{ 7U, 0, 1U, 1, 1, 719, 764 },
	{ 7U, 84, 0U, 1, 1, 555, 764 },
	{ 7U, 3775, 0U, 0, 1, 543, 130 },
	{ 7U, 3775, 1U, 0, 1, 715, 125 },

	/* Touch 9. */
	{ 8U, 0, 0U, 1, 1, 558, 245 },
	{ 8U, 0, 1U, 1, 1, 738, 237 },
	{ 8U, 97, 0U, 0, 1, 571, 394 },
	{ 8U, 97, 1U, 0, 1, 746, 395 },

	/* Touch 10. */
	{ 9U, 0, 0U, 1, 1, 708, 764 },
	{ 9U, 21, 1U, 1, 1, 532, 764 },
	{ 9U, 2606, 0U, 0, 1, 674, 247 },
	{ 9U, 2606, 1U, 0, 1, 506, 248 },

	/* Touch 11. */
	{ 10U, 0, 1U, 1, 1, 610, 764 },
	{ 10U, 22, 0U, 1, 1, 783, 764 },
	{ 10U, 2023, 0U, 0, 1, 665, 147 },
	{ 10U, 2023, 1U, 0, 1, 491, 144 },

	/* Touch 12. */
	{ 11U, 0, 0U, 1, 0, 521, 0 },
	{ 11U, 49, 1U, 1, 0, 690, 0 },
	{ 11U, 204, 0U, 1, 0, 517, 0 },
	{ 11U, 253, 1U, 1, 0, 685, 6 },
	{ 11U, 408, 0U, 1, 0, 512, 20 },
	{ 11U, 457, 1U, 1, 0, 680, 14 },
	{ 11U, 492, 0U, 1, 1, 508, 43 },
	{ 11U, 506, 1U, 1, 1, 674, 45 },
	{ 11U, 703, 0U, 0, 1, 466, 416 },
	{ 11U, 703, 1U, 0, 1, 634, 397 },

	/* Touch 13. */
	{ 12U, 0, 0U, 1, 0, 505, 0 },
	{ 12U, 28, 1U, 1, 0, 674, 0 },
	{ 12U, 204, 0U, 1, 0, 500, 22 },
	{ 12U, 232, 1U, 1, 0, 672, 17 },
	{ 12U, 324, 0U, 1, 1, 494, 43 },
	{ 12U, 338, 1U, 1, 1, 670, 45 },
	{ 12U, 457, 1U, 0, 1, 680, 263 },
	{ 12U, 464, 0U, 0, 1, 521, 391 },

	/* Touch 14. */
	{ 13U, 0, 1U, 1, 0, 513, 0 },
	{ 13U, 21, 0U, 1, 0, 685, 0 },
	{ 13U, 204, 1U, 1, 0, 501, 37 },
	{ 13U, 218, 1U, 1, 1, 498, 45 },
	{ 13U, 225, 0U, 1, 1, 672, 46 },
	{ 13U, 394, 0U, 0, 1, 655, 303 },
	{ 13U, 400, 1U, 0, 1, 481, 335 }
};

/* The layers under test, and a report's values, events and actions. */
static struct hid_touch_state state;
static struct kwl_touchpad pad;
static struct hid_report_input input;
static struct hid_touch_output output;
static struct kwl_touchpad_actions actions;

static int replay(const struct touch *touch, const struct place *first, size_t count, uint64_t base_ms);
static int finger_at(const struct place *first, size_t count, unsigned finger, int32_t ms, struct place *found);
static void add_value(uint16_t code, int32_t value);

/* Replays every touch. */
int
main(
	void)
{
	size_t index;
	size_t next;
	size_t touch;
	unsigned failures;
	int passed;

	/* Each touch runs to the place where the next one begins, by layers that know no touch. */
	failures = 0U;
	index = 0U;
	touch = 0U;
	while (index < sizeof(places) / sizeof(places[0])) {
		next = index + 1U;
		while (next < sizeof(places) / sizeof(places[0]) && places[next].touch == places[index].touch)
			next++;

		/* More touches than are described is a mistake of the tables. */
		if (touch >= sizeof(touches) / sizeof(touches[0])) {
			printf("FAIL: more touches than described\n");
			return 1;
		}

		/* This touch. */
		passed = replay(&touches[touch], &places[index], next - index, 100000U);
		if (!passed)
			failures++;
		index = next;
		touch++;
	}

	/* Every described touch has to be there. */
	if (touch != sizeof(touches) / sizeof(touches[0]))
		failures++;

	/* Tells the outcome. */
	if (failures != 0U) {
		printf("wayland-pad-edge-replay: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every touch became what it has to be. */
	printf("wayland-pad-edge-replay: ok (%u touches)\n", (unsigned)touch);
	return 0;
}

/* Replays one touch and tells whether it became what it has to be, with no pointer motion and no button. */
static int
replay(
	const struct touch *touch,
	const struct place *first,
	size_t count,
	uint64_t base_ms)
{
	struct hid_report_touch_info info;
	struct place at;
	uint32_t gesture;
	int32_t ms;
	int32_t last_ms;
	unsigned begins;
	unsigned early;
	unsigned scrolls;
	unsigned motions;
	unsigned others;
	unsigned finger;
	size_t index;
	int palms;
	int passed;
	int touching;
	int error;

	/* A pad of two fingers, and nobody on it. */
	memset(&info, 0, sizeof(info));
	info.pad = 1U;
	drv_hid_touch_reset(&state, FINGERS);
	drv_hid_touch_set_pad(&state, &info);
	kwl_touchpad_init(&pad, PAD_RESOLUTION, PAD_RESOLUTION);
	kwl_touchpad_set_range(&pad, 0, PAD_WIDTH, 0, PAD_HEIGHT);

	/* When the last finger lifts. */
	last_ms = 0;
	for (index = 0U; index < count; index++) {
		if (first[index].ms > last_ms)
			last_ms = first[index].ms;
	}

	/* One report after another, and two after the last finger went. */
	gesture = KWL_TOUCHPAD_GESTURE_NONE;
	begins = 0U;
	early = 0U;
	scrolls = 0U;
	motions = 0U;
	others = 0U;
	for (ms = 0; ms <= last_ms + 2 * REPORT_MS; ms += REPORT_MS) {
		/* The fingers' places now. */
		input.value_count = 0U;
		palms = 0;
		for (finger = 0U; finger < FINGERS; finger++) {
			touching = finger_at(first, count, finger, ms, &at);
			if (touching && !at.confidence)
				palms++;
			if (touching && at.confidence)
				palms = -(int)FINGERS;
			add_value(HID_TOUCH_CODE(finger, HID_TOUCH_ITEM_TIP), touching);
			add_value(HID_TOUCH_CODE(finger, HID_TOUCH_ITEM_CONFIDENCE), at.confidence);
			add_value(HID_TOUCH_CODE(finger, HID_TOUCH_ITEM_CONTACT_ID), (int32_t)finger);
			add_value(HID_TOUCH_CODE(finger, HID_TOUCH_ITEM_X), at.x);
			add_value(HID_TOUCH_CODE(finger, HID_TOUCH_ITEM_Y), at.y);
		}

		/* The kernel's events of the report go to the compositor's layer. */
		add_value(HID_TOUCH_CONTACT_COUNT_CODE, (int32_t)FINGERS);
		error = drv_hid_touch_translate(&state, &input, &output);
		if (error != 0)
			others++;
		actions.count = 0;
		for (index = 0U; index < output.event_count; index++) {
			if (output.events[index].type == EV_SYN)
				kwl_touchpad_frame(&pad, base_ms + (uint64_t)ms, &actions);
			else
				kwl_touchpad_event(&pad, output.events[index].type, output.events[index].code, output.events[index].value);
		}

		/* What it did: nothing at all while every contact is a palm. */
		for (index = 0U; index < actions.count; index++) {
			if (actions.actions[index].kind == KWL_TOUCHPAD_EDGE)
				continue;
			if (actions.actions[index].kind == KWL_TOUCHPAD_GESTURE) {
				if (actions.actions[index].phase == KWL_TOUCHPAD_PHASE_BEGIN) {
					gesture = actions.actions[index].gesture;
					begins++;
				}
			} else if (actions.actions[index].kind == KWL_TOUCHPAD_SCROLL) {
				if (!actions.actions[index].rest)
					scrolls++;
			} else if (actions.actions[index].kind == KWL_TOUCHPAD_MOTION) {
				motions++;
			} else {
				others++;
			}
			if (palms > 0)
				early++;
		}
	}

	/* A swipe begins once and scrolls nothing; the others only scroll. */
	passed = 1;
	if (touch->gesture == KWL_TOUCHPAD_GESTURE_NONE) {
		if (begins != 0U || scrolls == 0U)
			passed = 0;
	} else {
		if (begins != 1U || gesture != touch->gesture || scrolls != 0U)
			passed = 0;
	}
	if (others != 0U || early != 0U)
		passed = 0;

	/* Tells it. */
	printf("%s: %s: gesture %u begun %u times, scrolls %u, motions %u, others %u, as palms %u\n", passed ? "ok" : "FAIL", touch->what, (unsigned)gesture, begins, scrolls, motions, others, early);
	return passed;
}

/* Finds where a finger is at a time, on the line between the places known; tells whether it touches. */
static int
finger_at(
	const struct place *first,
	size_t count,
	unsigned finger,
	int32_t ms,
	struct place *found)
{
	const struct place *before;
	const struct place *after;
	int32_t from_ms;
	size_t index;

	/* The places known before and after. */
	memset(found, 0, sizeof(*found));
	before = NULL;
	after = NULL;
	for (index = 0U; index < count; index++) {
		if (first[index].finger != finger)
			continue;
		if (first[index].ms <= ms)
			before = &first[index];
		else if (after == NULL)
			after = &first[index];
	}

	/* Not there yet, or gone. */
	if (before == NULL)
		return 0;
	*found = *before;
	if (!before->tip || after == NULL)
		return 0;

	/* A touch from the bottom edge rests first, from when its second finger came. */
	from_ms = before->ms;
	if (before->y == PAD_HEIGHT) {
		for (index = 0U; index < count; index++) {
			if (first[index].tip && first[index].ms > from_ms)
				from_ms = first[index].ms;
		}
		from_ms += BOTTOM_REST_MS;
		if (ms < from_ms)
			return 1;
	}

	/* Succeeded: between the two. */
	found->x = before->x + (after->x - before->x) * (ms - from_ms) / (after->ms - from_ms);
	found->y = before->y + (after->y - before->y) * (ms - from_ms) / (after->ms - from_ms);
	return 1;
}

/* Adds one value to the report. */
static void
add_value(
	uint16_t code,
	int32_t value)
{
	struct hid_report_value *place;

	/* The next place of the list. */
	place = &input.values[input.value_count];
	input.value_count++;
	place->type = HID_REPORT_TYPE_TOUCH;
	place->code = code;
	place->value = value;
}
