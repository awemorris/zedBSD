/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The placing of the title bar's controls that the layer for a plain
 * Wayland compositor draws (apps/libkeiland/linux/titlebar-place.c): the
 * browser's controls at several widths with and without the window's
 * buttons, the order the right controls give way in, and for every width
 * that no two places overlap or leave the bar.  The places expected are
 * worked out from the sizes: 8 at each end, 4 between, squares of 30, a
 * label plus 24, a box of 120 to 800 and 48 of bare bar after it.
 */

#include "apps/libkeiland/linux/titlebar-place.h"

#include <stdio.h>
#include <string.h>

/* The window's buttons take this much of the right end: three of 32 with 4 between. */
#define TEST_BUTTONS		104

/* The most controls of one of the sets. */
#define TEST_MOST		8

/* The widest bar the every-width check goes to. */
#define TEST_WIDEST		2000

/* The label width of "Downloads", which makes a button of 94. */
#define TEST_DOWNLOADS		70

/* A control of a set: role, priority and label width. */
struct test_control {
	unsigned role;
	unsigned priority;
	int label_width;
};

/* A place expected: shown, its start and its width (both 0 when hidden). */
struct test_place {
	int shown;
	int x;
	int width;
};

/* One placing expected: the set, the bar's width, the buttons' room and each control's place. */
struct test_case {
	const char *name;
	const struct test_control *controls;
	unsigned count;
	int width;
	int buttons;
	struct test_place places[TEST_MOST];
};

/* The browser's controls, with its downloads' button. */
static const struct test_control browser_controls[] = {
	{ KL_CONTROL_BACK, KL_PRIORITY_PRIMARY, 0 },
	{ KL_CONTROL_FORWARD, KL_PRIORITY_PRIMARY, 0 },
	{ KL_CONTROL_RELOAD, KL_PRIORITY_NORMAL, 0 },
	{ KL_CONTROL_BREADCRUMB, KL_PRIORITY_NORMAL, 0 },
	{ KL_CONTROL_GENERIC, KL_PRIORITY_NORMAL, TEST_DOWNLOADS }
};

/* A box with a secondary button listed before a normal one. */
static const struct test_control order_controls[] = {
	{ KL_CONTROL_BREADCRUMB, KL_PRIORITY_NORMAL, 0 },
	{ KL_CONTROL_GENERIC, KL_PRIORITY_SECONDARY, 26 },
	{ KL_CONTROL_GENERIC, KL_PRIORITY_NORMAL, 26 }
};

/* A box with a primary button. */
static const struct test_control primary_controls[] = {
	{ KL_CONTROL_BREADCRUMB, KL_PRIORITY_NORMAL, 0 },
	{ KL_CONTROL_GENERIC, KL_PRIORITY_PRIMARY, 26 }
};

/* Two boxes: only the first stretches. */
static const struct test_control boxes_controls[] = {
	{ KL_CONTROL_BREADCRUMB, KL_PRIORITY_NORMAL, 0 },
	{ KL_CONTROL_SEARCH, KL_PRIORITY_NORMAL, 0 }
};

/* No box: the right button still goes to the right end. */
static const struct test_control plain_controls[] = {
	{ KL_CONTROL_BACK, KL_PRIORITY_PRIMARY, 0 },
	{ KL_CONTROL_GENERIC, KL_PRIORITY_NORMAL, 26 }
};

/* The placings expected. */
static const struct test_case cases[] = {
	{ "browser 1600", browser_controls, 5, 1600, TEST_BUTTONS,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 800 }, { 1, 1386, 94 } } },
	{ "browser 1600 framed", browser_controls, 5, 1600, 0,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 800 }, { 1, 1498, 94 } } },
	{ "browser 1024", browser_controls, 5, 1024, TEST_BUTTONS,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 652 }, { 1, 810, 94 } } },
	{ "browser 1024 framed", browser_controls, 5, 1024, 0,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 764 }, { 1, 922, 94 } } },
	{ "browser 600", browser_controls, 5, 600, TEST_BUTTONS,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 228 }, { 1, 386, 94 } } },
	{ "browser 600 framed", browser_controls, 5, 600, 0,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 340 }, { 1, 498, 94 } } },
	{ "browser 360", browser_controls, 5, 360, TEST_BUTTONS,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 120 }, { 0, 0, 0 } } },
	{ "browser 360 framed", browser_controls, 5, 360, 0,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 1, 110, 194 }, { 0, 0, 0 } } },
	{ "browser 200", browser_controls, 5, 200, TEST_BUTTONS,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } } },
	{ "browser 200 framed", browser_controls, 5, 200, 0,
		{ { 1, 8, 30 }, { 1, 42, 30 }, { 1, 76, 30 }, { 0, 0, 0 }, { 0, 0, 0 } } },
	{ "order 288", order_controls, 3, 288, 0,
		{ { 1, 8, 120 }, { 1, 176, 50 }, { 1, 230, 50 } } },
	{ "order 280", order_controls, 3, 280, 0,
		{ { 1, 8, 166 }, { 0, 0, 0 }, { 1, 222, 50 } } },
	{ "order 232", order_controls, 3, 232, 0,
		{ { 1, 8, 168 }, { 0, 0, 0 }, { 0, 0, 0 } } },
	{ "primary 200", primary_controls, 2, 200, 0,
		{ { 1, 8, 120 }, { 1, 142, 50 } } },
	{ "two boxes 1000", boxes_controls, 2, 1000, 0,
		{ { 1, 8, 800 }, { 1, 872, 120 } } },
	{ "no box 600", plain_controls, 2, 600, TEST_BUTTONS,
		{ { 1, 8, 30 }, { 1, 430, 50 } } }
};

/* The failures found. */
static int failures;

static void run(const struct test_control *controls, unsigned count, int width, int buttons, struct keiui_titlebar_item *items);
static void check_case(const struct test_case *expected);
static void check_width(const char *name, const struct test_control *controls, unsigned count, int width, int buttons);
static void fail(const char *name, int width, int buttons, const char *what);

/* Places every case and every width of every set, and reports. */
int
main(void)
{
	size_t index;
	int width;
	int buttons;

	/* The places expected. */
	for (index = 0; index < sizeof(cases) / sizeof(cases[0]); index++)
		check_case(&cases[index]);

	/* Every width, with and without the window's buttons. */
	for (buttons = 0; buttons <= TEST_BUTTONS; buttons += TEST_BUTTONS) {
		for (width = 0; width <= TEST_WIDEST; width++) {
			check_width("browser", browser_controls, 5, width, buttons);
			check_width("order", order_controls, 3, width, buttons);
			check_width("primary", primary_controls, 2, width, buttons);
			check_width("two boxes", boxes_controls, 2, width, buttons);
			check_width("no box", plain_controls, 2, width, buttons);
		}
	}

	/* A bar without controls places nothing. */
	keiui_titlebar_place(NULL, 0U, 600, TEST_BUTTONS);

	/* The verdict. */
	if (failures != 0) {
		printf("keiland-titlebar-place-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded. */
	printf("keiland-titlebar-place-host-test: PASS\n");
	return 0;
}

/* Places one set on a bar. */
static void
run(
	const struct test_control *controls,
	unsigned count,
	int width,
	int buttons,
	struct keiui_titlebar_item *items)
{
	unsigned index;

	/* The items of the set. */
	memset(items, 0, sizeof(items[0]) * TEST_MOST);
	for (index = 0U; index < count; index++) {
		items[index].role = controls[index].role;
		items[index].priority = controls[index].priority;
		items[index].label_width = controls[index].label_width;
	}

	keiui_titlebar_place(items, count, width, buttons);
}

/* Compares one placing with the one expected. */
static void
check_case(
	const struct test_case *expected)
{
	struct keiui_titlebar_item items[TEST_MOST];
	const struct test_place *place;
	unsigned index;

	/* Each control's place. */
	run(expected->controls, expected->count, expected->width, expected->buttons, items);
	for (index = 0U; index < expected->count; index++) {
		place = &expected->places[index];
		if (items[index].shown != place->shown) {
			printf("%s: control %u shown %d, expected %d\n", expected->name, index, items[index].shown, place->shown);
			failures++;
			continue;
		}

		/* A hidden one has no width. */
		if (!place->shown && items[index].place.width != 0) {
			printf("%s: control %u hidden with width %d\n", expected->name, index, items[index].place.width);
			failures++;
		}

		/* A shown one's start, width, and the height in the middle of the bar. */
		if (place->shown &&
		    (items[index].place.x != place->x ||
		     items[index].place.width != place->width ||
		     items[index].place.y != 5 ||
		     items[index].place.height != 30)) {
			printf("%s: control %u at %d,%d %dx%d, expected %d,5 %dx30\n", expected->name, index, items[index].place.x, items[index].place.y,
			       items[index].place.width, items[index].place.height, place->x, place->width);
			failures++;
		}
	}
}

/* Checks one width: nothing leaves the bar or overlaps, the box keeps its bounds and the drag room. */
static void
check_width(
	const char *name,
	const struct test_control *controls,
	unsigned count,
	int width,
	int buttons)
{
	struct keiui_titlebar_item items[TEST_MOST];
	const struct kl_rect *one;
	const struct kl_rect *other;
	unsigned index;
	unsigned next;
	int right;
	int after;
	int box_end;

	/* The right end the controls may reach. */
	run(controls, count, width, buttons, items);
	right = width - 8;
	if (buttons > 0)
		right -= buttons + 8;

	/* Each shown control within the bar and apart from the others. */
	box_end = -1;
	for (index = 0U; index < count; index++) {
		if (!items[index].shown)
			continue;
		one = &items[index].place;
		if (one->x < 8 || one->x + one->width > right)
			fail(name, width, buttons, "leaves the bar");
		for (next = index + 1U; next < count; next++) {
			if (!items[next].shown)
				continue;
			other = &items[next].place;
			if (one->x < other->x + other->width + 4 && other->x < one->x + one->width + 4)
				fail(name, width, buttons, "two controls overlap or touch");
		}

		/* The box's bounds. */
		if (items[index].side == KEIUI_TITLEBAR_BOX) {
			if (one->width < 120 || one->width > 800)
				fail(name, width, buttons, "the box's width");
			box_end = one->x + one->width;
		}
	}

	/* A box wider than its least leaves room to drag by before what follows it. */
	after = right;
	for (index = 0U; index < count; index++) {
		if (items[index].shown && items[index].side == KEIUI_TITLEBAR_RIGHT && items[index].place.x < after)
			after = items[index].place.x;
	}
	for (index = 0U; index < count; index++) {
		if (items[index].shown &&
		    items[index].side == KEIUI_TITLEBAR_BOX &&
		    items[index].place.width > 120 &&
		    after - box_end < 48)
			fail(name, width, buttons, "no room to drag by");
	}
}

/* Reports one failure of a width's check. */
static void
fail(
	const char *name,
	int width,
	int buttons,
	const char *what)
{
	/* The first few are enough. */
	if (failures < 20)
		printf("%s width %d buttons %d: %s\n", name, width, buttons, what);
	failures++;
}
