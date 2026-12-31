/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws Calendar's view (userland/desktop/calendar/view.c) on the host and
 * checks the colors of the pictures of the kinds of event: each card of the
 * panel shows its calendar's color (the pale yellow and green deepened on a
 * light card, as they are on a dark one), a calendar given another color
 * gives its picture that color, the picture following a drag has it too, and
 * the day chosen shows its number in a circle of the accent.
 *
 *     calendar-kind-icon-host-test FONT FALLBACK FOLDER
 *
 * Today is fixed at 2026-10-05.  Prints "PASS name" or "FAIL name ..." for
 * each check; the last line is "calendar-kind-icon-host-test: PASS" or "...
 * FAIL (n)".
 */

#include "userland/desktop/calendar/calendar.h"
#include "userland/desktop/calendar/model.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* libkeiland's theme made the appearance's (internal to it). */
void keiui_theme_set(unsigned appearance, unsigned accent);

/* The window's size. */
#define TEST_WIDTH		1280
#define TEST_HEIGHT		800

/* The middle of a card's picture under the card's top, and half the side of the square looked at round it. */
#define TEST_ICON_MIDDLE	34
#define TEST_ICON_HALF		20

/* The fewest pixels of a color that make a picture. */
#define TEST_ICON_LEAST		30

/* A color told by the range of each of its channels. */
struct test_range {
	unsigned red_least;
	unsigned red_most;
	unsigned green_least;
	unsigned green_most;
	unsigned blue_least;
	unsigned blue_most;
};

/*
 * The colors the pictures are to have, from the calendars' own colors: the
 * blue of Work and the red of Personal as they are, the yellow of Study and
 * the green of Family deeper (so not their own), and on a dark card the
 * yellow as it is.
 */
static const struct test_range test_work = { 0x3b, 0x3b, 0x82, 0x82, 0xf6, 0xf6 };
static const struct test_range test_personal = { 0xef, 0xef, 0x44, 0x44, 0x44, 0x44 };
static const struct test_range test_study = { 195, 230, 140, 170, 0, 45 };
static const struct test_range test_family = { 20, 45, 150, 180, 65, 100 };
static const struct test_range test_study_dark = { 0xf5, 0xf5, 0xb8, 0xb8, 0x2e, 0x2e };
static const struct test_range test_violet = { 0x8b, 0x8b, 0x5c, 0x5c, 0xf6, 0xf6 };

/* The checks that failed. */
static unsigned test_failures;

/* The frame's time. */
static uint64_t test_now = 1000000000U;

/* The appearance libkeiland is told. */
static unsigned test_appearance = KL_APPEARANCE_LIGHT;

/* What the view draws into. */
static struct kl_canvas test_canvas;
static struct kl_style test_style;
static struct kl_text test_text;
static struct kl_ui *test_ui;
static struct cal_view test_view;
static uint32_t *test_pixels;

int main(int argc, char **argv);
static void test_frame(void);
static unsigned test_count(int left, int top, int width, int height, const struct test_range *range);
static void test_expect(const char *name, int ok);
static void test_card(const char *name, int kind, const struct test_range *range, int there);

/*
 * Draws the view and checks the colors of its pictures.
 */
int
main(
	int argc,
	char **argv)
{
	const struct cal_drag_source *source;
	struct cal_date today;
	unsigned count;
	int left;
	int top;
	int error;

	/* The fonts and the folder. */
	if (argc != 4) {
		fprintf(stderr, "usage: calendar-kind-icon-host-test FONT FALLBACK FOLDER\n");
		return 2;
	}

	/* The fonts. */
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	error = kl_text_open(&test_text, argv[1], argv[2]);
	if (error != 0)
		return 2;

	/* The canvas, the input and the style. */
	test_pixels = calloc((size_t)TEST_WIDTH * TEST_HEIGHT, sizeof(test_pixels[0]));
	if (test_pixels == NULL)
		return 2;
	error = kl_canvas_init(&test_canvas, test_pixels, TEST_WIDTH, TEST_WIDTH, TEST_HEIGHT);
	if (error != 0)
		return 2;
	test_ui = kl_ui_create();
	if (test_ui == NULL)
		return 2;
	test_style.canvas = &test_canvas;
	test_style.text = &test_text;
	test_style.theme = kl_theme_default();
	test_style.glass = 0;

	/* A fresh store and the view on Monday 5 October 2026. */
	error = cal_store_open(argv[3]);
	if (error != 0)
		return 2;
	today.year = 2026;
	today.month = 10;
	today.day = 5;
	error = cal_view_init(&test_view, &today, test_now);
	if (error != 0)
		return 2;
	test_frame();
	test_frame();

	/* Each card's picture in its calendar's color; the swapped colors are not there. */
	test_card("work-blue", 0, &test_work, 1);
	test_card("personal-red", 1, &test_personal, 1);
	test_card("study-yellow", 2, &test_study, 1);
	test_card("family-green", 3, &test_family, 1);
	test_card("study-not-green", 2, &test_family, 0);
	test_card("family-not-yellow", 3, &test_study, 0);

	/* The day chosen: a circle of the accent at the left of its card. */
	left = test_view.day_card.x + 42 - 20;
	top = test_view.day_card.y + 50;
	count = 0U;
	if (test_view.day_card.width > 0 && test_pixels[(size_t)top * TEST_WIDTH + (size_t)left] == test_style.theme->accent)
		count = 1U;
	test_expect("day-circle", count == 1U);

	/* A drag of the Family card over the months: the picture follows in the same color. */
	source = &test_view.drag_sources[3];
	test_now += 2000000U;
	(void)kl_ui_pointer_motion(test_ui, (double)source->rect.x + 40.0, (double)source->rect.y + 40.0);
	(void)kl_ui_pointer_button(test_ui, 1, test_now);
	test_frame();
	(void)kl_ui_pointer_motion(test_ui, 600.0, 400.0);
	test_frame();
	test_frame();
	count = test_count(580, 380, 44, 44, &test_family);
	test_expect("drag-picture", count >= TEST_ICON_LEAST);
	(void)kl_ui_pointer_button(test_ui, 0, test_now + 20000U);
	(void)kl_ui_pointer_motion(test_ui, 5.0, 5.0);
	test_frame();
	test_frame();

	/* The editor of the drop's event goes; the panel shows the cards again. */
	cal_view_key(&test_view, KL_KEY_ESC, 0U, test_now);
	test_view.editing = 0;
	test_frame();
	test_frame();

	/* Calendars given other colors: their pictures follow. */
	cal_model_color("local/Work", KL_RGB(0x8b5cf6));
	cal_model_color("local/Family", KL_RGB(0x3b82f6));
	test_frame();
	test_card("work-violet", 0, &test_violet, 1);
	test_card("work-not-blue", 0, &test_work, 0);
	test_card("family-blue", 3, &test_work, 1);

	/* The dark appearance: the yellow is as it is. */
	test_appearance = KL_APPEARANCE_DARK;
	keiui_theme_set(KL_APPEARANCE_DARK, 0);
	test_style.theme = kl_theme_default();
	test_frame();
	test_frame();
	test_card("study-dark", 2, &test_study_dark, 1);

	/* Everything goes. */
	cal_view_release(&test_view);
	cal_store_close();
	kl_ui_destroy(test_ui);
	kl_canvas_release(&test_canvas);
	free(test_pixels);
	kl_text_close(&test_text);

	/* The result. */
	if (test_failures != 0U) {
		printf("calendar-kind-icon-host-test: FAIL (%u)\n", test_failures);
		return 1;
	}

	/* Succeeded. */
	printf("calendar-kind-icon-host-test: PASS\n");
	return 0;
}

/* The view's log, which the checks do not read. */
void
cal_log(
	const char *format,
	...)
{
	va_list arguments;

	/* The line to the output, to tell a failure. */
	va_start(arguments, format);
	(void)vprintf(format, arguments);
	va_end(arguments);
	(void)putchar('\n');
}

/* The appearance the test asks for: the host test has no compositor to ask. */
unsigned
kl_appearance_get(
	const struct kl_appearance *appearance)
{
	(void)appearance;

	/* The test's appearance. */
	return test_appearance;
}

/* Draws one frame of the view as the window does. */
static void
test_frame(void)
{
	struct kl_event event;
	int taken;
	int turns;

	/* The frame, and one more when what was drawn is old. */
	for (turns = 0; turns < 3; turns++) {
		test_view.again = 0;
		kl_ui_begin(test_ui, test_now);
		cal_view_draw(&test_view, test_ui, &test_style, TEST_WIDTH, TEST_HEIGHT, test_now);
		(void)kl_ui_end(test_ui, test_now);
		if (!test_view.again)
			break;
	}

	/* The input no widget took is left behind. */
	for (;;) {
		taken = kl_ui_take(test_ui, &event);
		if (!taken)
			break;
	}
	test_now += 16000U;
}

/* Counts the pixels of a part of the frame whose color is within a range. */
static unsigned
test_count(
	int left,
	int top,
	int width,
	int height,
	const struct test_range *range)
{
	uint32_t pixel;
	unsigned red;
	unsigned green;
	unsigned blue;
	unsigned count;
	int x;
	int y;

	/* Each pixel of the part. */
	count = 0U;
	for (y = top; y < top + height; y++) {
		for (x = left; x < left + width; x++) {
			pixel = test_pixels[(size_t)y * TEST_WIDTH + (size_t)x];
			red = (pixel >> 16) & 0xffU;
			green = (pixel >> 8) & 0xffU;
			blue = pixel & 0xffU;
			if (red < range->red_least || red > range->red_most)
				continue;
			if (green < range->green_least || green > range->green_most)
				continue;
			if (blue < range->blue_least || blue > range->blue_most)
				continue;
			count++;
		}
	}

	/* Succeeded: how many. */
	return count;
}

/* Counts and names a check that does not hold. */
static void
test_expect(
	const char *name,
	int ok)
{
	if (ok) {
		printf("PASS %s\n", name);
		return;
	}
	printf("FAIL %s\n", name);
	test_failures++;
}

/* Checks whether the picture of a kind's card (its middle part) has a color (there 1) or none of it (there 0). */
static void
test_card(
	const char *name,
	int kind,
	const struct test_range *range,
	int there)
{
	const struct kl_rect *card;
	unsigned count;

	/* The card of the kind, as the frame recorded it for a drag. */
	if ((size_t)kind >= test_view.drag_source_count) {
		test_expect(name, 0);
		return;
	}
	card = &test_view.drag_sources[kind].rect;

	/* The pixels of the color in the square round the picture's middle. */
	count = test_count(card->x + card->width / 2 - TEST_ICON_HALF, card->y + TEST_ICON_MIDDLE - TEST_ICON_HALF, 2 * TEST_ICON_HALF, 2 * TEST_ICON_HALF, range);
	if (there)
		test_expect(name, count >= TEST_ICON_LEAST);
	else
		test_expect(name, count == 0U);
}
