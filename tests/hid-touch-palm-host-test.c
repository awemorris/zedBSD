/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host test of contacts that a touch device does not take for fingers:
 * a touch pad tells them as palms, which count as no finger, and a touch
 * screen does not tell them.
 */

#include <drivers/generic/hid-touch.h>
#include <uapi/input.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The longest list of events as text. */
#define TEXT_SIZE	1024U

/* The fingers and the number of the reports that compare a pad that tells its palms with one that hides them. */
#define READERS_FINGERS	5U
#define READERS_REPORTS	50000U

/* One finger of a report: whether it touches, whether the device trusts it, and its place. */
struct finger {
	int32_t tip;
	int32_t confidence;
	int32_t x;
	int32_t y;
};

/* The state machine under test, its report and its events; the failures so far. */
static struct hid_touch_state touch;
static struct hid_report_input input;
static struct hid_touch_output output;
static unsigned failures;

/* One state machine with what its readers know: the events that are not of a slot, and each slot's contact. */
struct side {
	struct hid_touch_state state;
	struct hid_touch_output output;
	struct hid_touch_event plain[HID_TOUCH_EVENT_MAX];
	size_t plain_count;
	int32_t slot;
	int32_t tracking[HID_TOUCH_SLOTS_MAX];
	int32_t tool[HID_TOUCH_SLOTS_MAX];
	int32_t x[HID_TOUCH_SLOTS_MAX];
	int32_t y[HID_TOUCH_SLOTS_MAX];
	unsigned fingers;
};

/* The fingers of the compared reports, the two sides, and the pseudorandom numbers' state. */
static struct finger crowd[READERS_FINGERS];
static struct side told;
static struct side hidden;
static uint32_t drawn = 1U;

static void start(int pad);
static void report(const struct finger *fingers, unsigned count, const char *wanted, const char *what);
static void add_value(uint16_t code, int32_t value);
static int declares(const struct hid_touch_description *description, uint16_t code);
static void test_description(void);
static void test_pad(void);
static void test_pad_pointer(void);
static void test_screen(void);
static void test_readers(void);
static void side_start(struct side *side);
static void side_report(struct side *side, int lifts);
static int side_has(const struct side *side, int32_t x, int32_t y);
static int32_t draw(int32_t limit);

/* Runs the checks. */
int
main(
	void)
{
	/* Each part starts the state machine afresh. */
	test_description();
	test_pad();
	test_pad_pointer();
	test_screen();
	test_readers();

	/* Tells the outcome. */
	if (failures != 0U) {
		printf("hid-touch-palm: %u failures\n", failures);
		return 1;
	}

	/* Succeeded: every event was as expected. */
	printf("hid-touch-palm: ok\n");
	return 0;
}

/* A pad declares the tool of a slot, and a screen does not. */
static void
test_description(
	void)
{
	struct hid_report_touch_info info;
	struct hid_touch_description description;
	int declared;
	int error;

	/* A device of two fingers with a count and one button. */
	memset(&info, 0, sizeof(info));
	info.contacts = 2U;
	info.count_present = 1U;
	info.x.maximum = 1340;
	info.y.maximum = 764;
	info.buttons = 1U;

	/* As a screen. */
	error = drv_hid_touch_describe(&info, &description);
	declared = declares(&description, ABS_MT_TOOL_TYPE);
	if (error != 0 || declared) {
		failures++;
		printf("FAIL: a screen declares a tool\n");
	}

	/* As a pad. */
	info.pad = 1U;
	error = drv_hid_touch_describe(&info, &description);
	declared = declares(&description, ABS_MT_TOOL_TYPE);
	if (error != 0 || !declared) {
		failures++;
		printf("FAIL: a pad does not declare the tool\n");
	}
}

/* A pad's contact is a palm, a finger, a palm again, and lifts. */
static void
test_pad(
	void)
{
	static const struct finger landed = { 1, 0, 500, 20 };
	static const struct finger shaken = { 1, 0, 503, 24 };
	static const struct finger trusted = { 1, 1, 501, 44 };
	static const struct finger moved = { 1, 1, 501, 60 };
	static const struct finger doubted = { 1, 0, 505, 70 };
	static const struct finger lifted = { 0, 0, 505, 70 };

	/* The palm has a slot and a place, and no finger is on the pad. */
	start(1);
	report(&landed, 1U, "3/47=0 3/57=0 3/55=2 3/53=500 3/54=20 0/0=0 ", "a palm lands");
	report(&shaken, 1U, "", "a palm's motion is not written");

	/* As a finger it gives its whole place, and touches. */
	report(&trusted, 1U, "3/55=0 3/53=501 3/54=44 1/330=1 3/0=501 3/1=44 1/325=1 0/0=0 ", "the palm becomes a finger");
	report(&moved, 1U, "3/54=60 3/1=60 0/0=0 ", "the finger moves");

	/* As a palm again it touches no more; then the contact goes. */
	report(&doubted, 1U, "3/55=2 1/330=0 1/325=0 0/0=0 ", "the finger becomes a palm");
	report(&lifted, 1U, "3/57=-1 0/0=0 ", "the palm lifts");
}

/* A palm beside a finger neither counts nor takes the pointer, also when it becomes a finger. */
static void
test_pad_pointer(
	void)
{
	static const struct finger first[2] = { { 1, 0, 100, 700 }, { 0, 0, 0, 0 } };
	static const struct finger second[2] = { { 1, 0, 100, 700 }, { 1, 1, 600, 300 } };
	static const struct finger third[2] = { { 1, 1, 110, 690 }, { 1, 1, 600, 300 } };

	/* The older contact is a palm: the pointer is the younger one's. */
	start(1);
	report(first, 1U, "3/47=0 3/57=0 3/55=2 3/53=100 3/54=700 0/0=0 ", "the palm lands first");
	report(second, 2U, "3/47=1 3/57=1 3/55=0 3/53=600 3/54=300 1/330=1 3/0=600 3/1=300 1/325=1 0/0=0 ", "one finger beside a palm");

	/* The palm becomes the second finger, and the pointer stays. */
	report(third, 2U, "3/47=0 3/55=0 3/53=110 3/54=690 1/325=0 1/333=1 0/0=0 ", "the palm becomes the second finger");
}

/* A screen's palm is not told, and a finger that becomes one lifts. */
static void
test_screen(
	void)
{
	static const struct finger palm = { 1, 0, 500, 20 };
	static const struct finger finger = { 1, 1, 501, 44 };

	/* As before palms were told at all. */
	start(0);
	report(&palm, 1U, "", "a screen's palm");
	report(&finger, 1U, "3/47=0 3/57=0 3/53=501 3/54=44 1/330=1 3/0=501 3/1=44 0/0=0 ", "a screen's finger");
	report(&palm, 1U, "3/57=-1 1/330=0 0/0=0 ", "the finger becomes a palm");
}

/*
 * What a reader sees of a pad that tells its palms is what it would see if
 * the palms did not touch: to one that reads no slots every event is the
 * same, and to one that leaves out the slots of palms so are the fingers.
 */
static void
test_readers(
	void)
{
	unsigned count;
	unsigned index;
	unsigned at;
	int same;
	int found;

	/* Two pads, and no finger yet. */
	side_start(&told);
	side_start(&hidden);
	memset(crowd, 0, sizeof(crowd));
	for (count = 0U; count < READERS_REPORTS; count++) {
		/* One finger lands, lifts, becomes a palm or the other way round; all move. */
		at = (unsigned)draw((int32_t)READERS_FINGERS);
		if (draw(4) == 0)
			crowd[at].tip = !crowd[at].tip;
		if (draw(4) == 0)
			crowd[at].confidence = !crowd[at].confidence;
		for (index = 0U; index < READERS_FINGERS; index++) {
			if (draw(2) == 0)
				continue;
			crowd[index].x = draw(1341);
			crowd[index].y = draw(765);
		}

		/* The same report to both, its palms lifted for the second. */
		side_report(&told, 0);
		side_report(&hidden, 1);

		/* The events outside the slots, and the number of fingers. */
		same = told.plain_count == hidden.plain_count && told.fingers == hidden.fingers;
		for (index = 0U; same && index < told.plain_count; index++) {
			if (told.plain[index].type != hidden.plain[index].type ||
			    told.plain[index].code != hidden.plain[index].code ||
			    told.plain[index].value != hidden.plain[index].value)
				same = 0;
		}

		/* Every finger of the report is in a slot of both, at its place. */
		for (index = 0U; same && index < READERS_FINGERS; index++) {
			if (!crowd[index].tip || !crowd[index].confidence)
				continue;
			found = side_has(&told, crowd[index].x, crowd[index].y);
			if (!found)
				same = 0;
			found = side_has(&hidden, crowd[index].x, crowd[index].y);
			if (!found)
				same = 0;
		}

		/* The first difference is enough. */
		if (!same) {
			failures++;
			printf("FAIL: readers see palms in report %u (fingers %u and %u, events %zu and %zu)\n", count, told.fingers, hidden.fingers, told.plain_count, hidden.plain_count);
			return;
		}
	}
}

/* Starts one side: a pad of ten slots, and a reader that knows of no contact. */
static void
side_start(
	struct side *side)
{
	struct hid_report_touch_info info;
	unsigned index;

	/* The pad. */
	memset(&info, 0, sizeof(info));
	info.pad = 1U;
	memset(side, 0, sizeof(*side));
	drv_hid_touch_reset(&side->state, HID_TOUCH_SLOTS_MAX);
	drv_hid_touch_set_pad(&side->state, &info);

	/* The reader. */
	for (index = 0U; index < HID_TOUCH_SLOTS_MAX; index++)
		side->tracking[index] = -1;
}

/* Sends the fingers to one side, with its palms as lifted fingers when asked, and reads the events. */
static void
side_report(
	struct side *side,
	int lifts)
{
	const struct hid_touch_event *event;
	size_t at;
	unsigned place;
	int32_t tip;
	int error;

	/* The report. */
	input.value_count = 0U;
	for (place = 0U; place < READERS_FINGERS; place++) {
		tip = crowd[place].tip;
		if (lifts && !crowd[place].confidence)
			tip = 0;
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_TIP), tip);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_CONFIDENCE), crowd[place].confidence);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_CONTACT_ID), (int32_t)place);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_X), crowd[place].x);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_Y), crowd[place].y);
	}
	add_value(HID_TOUCH_CONTACT_COUNT_CODE, (int32_t)READERS_FINGERS);
	error = drv_hid_touch_translate(&side->state, &input, &side->output);
	if (error != 0) {
		failures++;
		printf("FAIL: a report is refused (error %d)\n", error);
	}

	/* The events: a slot's are kept with the slot, the others but the report's end in their order. */
	side->plain_count = 0U;
	for (at = 0U; at < side->output.event_count; at++) {
		event = &side->output.events[at];
		if (event->type == EV_SYN)
			continue;
		if (event->type == EV_ABS && event->code == ABS_MT_SLOT) {
			side->slot = event->value;
		} else if (event->type == EV_ABS && event->code == ABS_MT_TRACKING_ID) {
			side->tracking[side->slot] = event->value;
		} else if (event->type == EV_ABS && event->code == ABS_MT_TOOL_TYPE) {
			side->tool[side->slot] = event->value;
		} else if (event->type == EV_ABS && event->code == ABS_MT_POSITION_X) {
			side->x[side->slot] = event->value;
		} else if (event->type == EV_ABS && event->code == ABS_MT_POSITION_Y) {
			side->y[side->slot] = event->value;
		} else {
			side->plain[side->plain_count] = *event;
			side->plain_count++;
		}
	}

	/* The fingers the reader now knows. */
	side->fingers = 0U;
	for (place = 0U; place < HID_TOUCH_SLOTS_MAX; place++) {
		if (side->tracking[place] >= 0 && side->tool[place] != MT_TOOL_PALM)
			side->fingers++;
	}
}

/* Tells whether a side's reader knows a finger at a place. */
static int
side_has(
	const struct side *side,
	int32_t x,
	int32_t y)
{
	unsigned index;

	/* Every slot with a contact that is no palm. */
	for (index = 0U; index < HID_TOUCH_SLOTS_MAX; index++) {
		if (side->tracking[index] < 0 || side->tool[index] == MT_TOOL_PALM)
			continue;
		if (side->x[index] == x && side->y[index] == y)
			return 1;
	}

	/* None is there. */
	return 0;
}

/* Draws a pseudorandom number below a limit, the same ones in every run. */
static int32_t
draw(
	int32_t limit)
{
	/* A linear congruential step; its upper half is the better one. */
	drawn = drawn * 1103515245U + 12345U;

	/* Succeeded: the number. */
	return (int32_t)((drawn >> 16) % (uint32_t)limit);
}

/* Starts the state machine for a pad or a screen of ten slots. */
static void
start(
	int pad)
{
	struct hid_report_touch_info info;

	/* Only what the state machine asks. */
	memset(&info, 0, sizeof(info));
	if (pad)
		info.pad = 1U;
	drv_hid_touch_reset(&touch, 10U);
	drv_hid_touch_set_pad(&touch, &info);
}

/* Sends one report and compares its events, each as type/code=value. */
static void
report(
	const struct finger *fingers,
	unsigned count,
	const char *wanted,
	const char *what)
{
	char text[TEXT_SIZE];
	size_t length;
	size_t index;
	unsigned place;
	int error;

	/* The fingers, each with its place as its identifier, and their count. */
	input.value_count = 0U;
	for (place = 0U; place < count; place++) {
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_TIP), fingers[place].tip);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_CONFIDENCE), fingers[place].confidence);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_CONTACT_ID), (int32_t)place);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_X), fingers[place].x);
		add_value(HID_TOUCH_CODE(place, HID_TOUCH_ITEM_Y), fingers[place].y);
	}

	/* The report's own fields. */
	add_value(HID_TOUCH_CONTACT_COUNT_CODE, (int32_t)count);
	error = drv_hid_touch_translate(&touch, &input, &output);

	/* The events as text. */
	text[0] = '\0';
	length = 0U;
	for (index = 0U; index < output.event_count; index++) {
		length += (size_t)snprintf(text + length, sizeof(text) - length, "%u/%u=%d ", (unsigned)output.events[index].type, (unsigned)output.events[index].code, (int)output.events[index].value);
	}

	/* Shows both when they differ. */
	if (error != 0 || strcmp(text, wanted) != 0) {
		failures++;
		printf("FAIL: %s (error %d)\n  wanted %s\n  found  %s\n", what, error, wanted, text);
	}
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

/* Tells whether a description has an absolute axis both as a capability and with a range. */
static int
declares(
	const struct hid_touch_description *description,
	uint16_t code)
{
	size_t index;
	int capable;
	int ranged;

	/* The capability. */
	capable = 0;
	for (index = 0U; index < description->capability_count; index++) {
		if (description->capabilities[index].type == EV_ABS && description->capabilities[index].code == code)
			capable = 1;
	}

	/* The range. */
	ranged = 0;
	for (index = 0U; index < description->axis_count; index++) {
		if (description->axes[index].code == code)
			ranged = 1;
	}

	/* Both, or neither as far as a reader is concerned. */
	if (!capable || !ranged)
		return 0;

	/* Succeeded: the axis is declared. */
	return 1;
}
