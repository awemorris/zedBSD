/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the scrolling of a text area (kl_text_area): a finger's drag
 * and flight, the rubber band past the top, a touch that catches a flight,
 * the wheel, the caret brought back into sight by typing, a tap after a
 * scroll, a text that fits, a scroll the program writes, a long press that
 * goes on to drag and a long press on flying content.  The real
 * ui.c, text-area.c and the scroller; the expected places are worked out
 * from the lines' height (20), the margins (8) and the area's height (100).
 *
 *   sh tests/libkeiland-text-area-scroll-host-test.sh
 */

#include <keiland/keiland.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CANVAS_WIDTH	640
#define CANVAS_HEIGHT	480

/* A line "line NN" and its newline, and the number of lines of the long text. */
#define LINE_BYTES	8
#define LONG_LINES	40

/* The keys typed (Linux key codes). */
#define KEY_X		45U
#define KEY_ENTER	28U

/* The areas' ids and the id of the part behind them. */
#define ID_AREA		5U
#define ID_SHORT	6U
#define ID_BEHIND	1U

static struct kl_canvas canvas;
static struct kl_text font;
static struct kl_style style;
static struct kl_ui *ui;
static uint32_t pixels[CANVAS_WIDTH * CANVAS_HEIGHT];
static uint64_t now_us = 1000000U;

/* Whether the last frame wants another. */
static int moving;

/* The part behind the areas, which scrolls when an area does not take the fingers. */
static struct kl_scroll behind;
static struct kl_rect behind_rect = { 0, 0, 500, 400 };

static struct kl_text_area area;
static struct kl_text_area short_area;
static struct kl_rect area_rect = { 10, 10, 300, 100 };

/* The checks done and failed. */
static unsigned checks;
static unsigned failures;

static void check(int holds, const char *what);
static void frame(void);
static void frames(unsigned count);
static void rest(void);
static void fill(struct kl_text_area *target, int lines);
static void touch_down(double x, double y);
static void touch_move(double x, double y);
static void touch_up(void);
static void flick_up(void);
static void start(void);
static void case_flick(void);
static void case_pull(void);
static void case_catch(void);
static void case_wheel(void);
static void case_type(void);
static void case_tap(void);
static void case_short(void);
static void case_program(void);
static void case_grow(void);
static void case_press_drag(void);
static void case_press_flying(void);

/* Which area a frame draws. */
static int draws_short;

/* Runs the cases. */
int
main(void)
{
	kl_text_companions("userland/desktop/fonts/mahora/Mahora-Bold.ttf", "userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf");
	if (kl_text_open(&font, "userland/desktop/fonts/mahora/Mahora-Regular.ttf", "userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf") != 0)
		return 2;
	if (kl_canvas_init(&canvas, pixels, CANVAS_WIDTH, CANVAS_WIDTH, CANVAS_HEIGHT) != 0)
		return 2;
	style.canvas = &canvas;
	style.text = &font;
	style.theme = kl_theme_default();
	ui = kl_ui_create();
	if (ui == NULL || kl_scroll_init(&behind, KL_SCROLL_Y) != 0)
		return 2;
	kl_scroll_set_size(&behind, 500.0, 4000.0, 500.0, 400.0);

	case_flick();
	case_pull();
	case_catch();
	case_wheel();
	case_type();
	case_tap();
	case_short();
	case_program();
	case_grow();
	case_press_drag();
	case_press_flying();

	printf("libkeiland-text-area-scroll-host-test: %u checks, %u failed\n", checks, failures);
	kl_scroll_release(&behind);
	kl_ui_destroy(ui);
	if (failures != 0U)
		return 1;
	return 0;
}

/* Counts one check and prints it when it fails. */
static void
check(
	int holds,
	const char *what)
{
	checks++;
	if (holds)
		return;
	failures++;
	printf("FAIL: %s (scroll=%d caret=%zu behind=%.1f)\n", what, draws_short ? short_area.scroll : area.scroll, draws_short ? short_area.caret : area.caret, behind.y);
}

/* Draws one frame, 16 ms after the last: the part behind, then an area. */
static void
frame(void)
{
	now_us += 16000U;
	kl_canvas_clear(&canvas);
	kl_ui_begin(ui, now_us);
	kl_ui_scroll_region(ui, ID_BEHIND, &behind_rect, &behind);
	if (draws_short)
		(void)kl_text_area(ui, &style, ID_SHORT, &area_rect, &short_area, NULL);
	else
		(void)kl_text_area(ui, &style, ID_AREA, &area_rect, &area, NULL);
	moving = kl_ui_end(ui, now_us);
}

/* Draws frames. */
static void
frames(
	unsigned count)
{
	while (count > 0U) {
		frame();
		count--;
	}
}

/* Lets everything come to rest, long enough past any double tap. */
static void
rest(void)
{
	frames(200U);
}

/* A text of numbered lines, with the caret at its start and the area at its top. */
static void
fill(
	struct kl_text_area *target,
	int lines)
{
	char text[KL_TEXT_AREA_MAX];
	size_t used;
	int line;

	used = 0;
	for (line = 0; line < lines; line++)
		used += (size_t)snprintf(text + used, sizeof(text) - used, "%sline %02d", line == 0 ? "" : "\n", line);
	kl_text_area_set(target, text);
	target->caret = 0;
	target->anchor = 0;
}

/* The finger comes down. */
static void
touch_down(
	double x,
	double y)
{
	now_us += 8000U;
	(void)kl_ui_touch_down(ui, 1, now_us, now_us, x, y);
}

/* The finger moves, 8 ms after its last place. */
static void
touch_move(
	double x,
	double y)
{
	now_us += 8000U;
	(void)kl_ui_touch_motion(ui, 1, now_us, now_us, x, y);
}

/* The finger lifts. */
static void
touch_up(void)
{
	now_us += 8000U;
	(void)kl_ui_touch_up(ui, 1, now_us, now_us);
}

/* A finger flicks up over the area: ten moves of 16 px, 8 ms apart (2000 px/s), and the lift. */
static void
flick_up(void)
{
	int step;

	touch_down(100.0, 90.0);
	for (step = 1; step <= 10; step++) {
		touch_move(100.0, 90.0 - 16.0 * step);
		if (step % 2 == 0)
			frame();
	}
	touch_up();
}

/* A new long text in the area, drawn and at rest, the part behind at its top. */
static void
start(void)
{
	draws_short = 0;
	rest();
	fill(&area, LONG_LINES);
	kl_scroll_move_to(&behind, 0.0, 0.0, 0, now_us);
	area.scroll = 0;
	rest();
}

/* A flick scrolls the content on after the lift, and it stops; the caret stays. */
static void
case_flick(void)
{
	int lifted;
	int flown;
	int rested;

	start();
	flick_up();
	frame();
	lifted = area.scroll;
	frames(6U);
	flown = area.scroll;
	check(lifted > 0, "a flick moves the content");
	check(flown > lifted + 20, "it flies on after the lift");
	rest();
	rested = area.scroll;
	frames(20U);
	check(area.scroll == rested, "it comes to rest");
	check(area.scroll > flown, "and stays where it came to rest");
	check(area.caret == 0U, "the caret does not move");
	check(behind.y == 0.0, "the part behind does not move");
}

/* A pull down at the top stretches the band, and it springs back. */
static void
case_pull(void)
{
	int step;
	int pulled;

	start();
	touch_down(100.0, 30.0);
	for (step = 1; step <= 10; step++) {
		touch_move(100.0, 30.0 + 8.0 * step);
		frame();
	}
	frame();
	pulled = area.scroll;
	check(pulled < -10, "a pull at the top goes past it");
	frames(10U);
	touch_up();
	rest();
	check(area.scroll == 0, "it springs back to the top");
	check(area.caret == 0U, "a pull leaves the caret");
}

/* A finger that touches flying content stops it, and neither scrolls nor moves the caret. */
static void
case_catch(void)
{
	int caught;
	int flying;

	start();
	flick_up();
	frames(2U);
	flying = area.scroll;
	frames(2U);
	check(area.scroll > flying, "the content flies");
	touch_down(100.0, 60.0);
	frame();
	caught = area.scroll;
	touch_up();
	rest();
	check(area.scroll == caught, "a touch stops the flight");
	check(area.caret == 0U, "the touch that stops it does not tap");
}

/* The wheel scrolls the area, and the next frames do not bring the caret back. */
static void
case_wheel(void)
{
	start();
	(void)kl_ui_pointer_motion(ui, 100.0, 60.0);
	(void)kl_ui_wheel(ui, 0.0, 60.0, now_us);
	rest();
	check(area.scroll == 60, "the wheel moves the content");
	frames(20U);
	check(area.scroll == 60, "it stays there");
	check(area.caret == 0U, "the wheel leaves the caret");
	check(behind.y == 0.0, "the part behind does not move");
}

/* A character typed after scrolling brings the caret's line into sight. */
static void
case_type(void)
{
	start();
	kl_ui_set_focus(ui, ID_AREA, 0U);
	frame();
	(void)kl_ui_pointer_motion(ui, 100.0, 60.0);
	(void)kl_ui_wheel(ui, 0.0, 200.0, now_us);
	rest();
	(void)kl_ui_key(ui, KEY_X, 1, 0U);
	frames(3U);
	check(area.text[0] == 'x', "the key is typed at the caret");
	check(area.scroll == 0, "typing brings the caret's line into sight");
}

/* A tap after a scroll puts the caret on the line shown under the finger. */
static void
case_tap(void)
{
	start();
	(void)kl_ui_pointer_motion(ui, 100.0, 60.0);
	(void)kl_ui_wheel(ui, 0.0, 200.0, now_us);
	rest();

	/* The first line stands at 10 + 8 - 200 = -182; y 68 is the line (68 + 182) / 20 = 12. */
	touch_down(100.0, 68.0);
	touch_up();
	frames(3U);
	check(area.caret / LINE_BYTES == 12U, "a tap puts the caret on the line under the finger");
	check(area.scroll == 200, "a tap does not scroll");
}

/* A text that fits does not take the fingers: the part behind scrolls. */
static void
case_short(void)
{
	rest();
	draws_short = 1;
	fill(&short_area, 3);
	kl_scroll_move_to(&behind, 0.0, 0.0, 0, now_us);
	rest();
	flick_up();
	rest();
	check(short_area.scroll == 0, "a text that fits does not move");
	check(behind.y > 0.0, "the part behind scrolls");
	draws_short = 0;
}

/* A scroll the program writes is followed. */
static void
case_program(void)
{
	start();
	area.scroll = 40;
	frames(2U);
	check(area.scroll == 40, "the program's scroll is followed");
	frames(20U);
	check(area.scroll == 40, "and kept");
}

/* A line typed at the end of a long text stays in sight in the next frames. */
static void
case_grow(void)
{
	start();
	area.caret = area.length;
	area.anchor = area.length;
	kl_ui_set_focus(ui, ID_AREA, 0U);
	rest();

	/* 41 lines: the last one's foot is 41 * 20 + 16 = 836, seen from 836 - 100 = 736. */
	(void)kl_ui_key(ui, KEY_ENTER, 1, 0U);
	frame();
	check(area.scroll == 736, "a new last line is shown");
	frames(5U);
	check(area.scroll == 736, "and stays shown");
}

/* A finger that goes on after a long press on a word drags the selection's end; the part behind is let go. */
static void
case_press_drag(void)
{
	size_t pressed;
	int step;

	/* A text that fits: the part behind takes the finger's drag, and must be let go when the press becomes the selection's. */
	rest();
	draws_short = 1;
	fill(&short_area, 3);
	kl_scroll_move_to(&behind, 0.0, 0.0, 0, now_us);
	rest();

	/* "line" of the first line stands from x 18 (10 + the margin), its line from y 18. */
	touch_down(30.0, 28.0);
	frames(38U);
	pressed = short_area.caret;
	check(short_area.anchor == 0U && pressed > 0U, "a long press selects a word");
	for (step = 1; step <= 6; step++) {
		touch_move(30.0 + 10.0 * step, 28.0);
		if (step % 2 == 0)
			frame();
	}
	frames(2U);
	check(short_area.caret > pressed, "the finger that goes on moves the end");
	check(short_area.anchor == 0U, "the start stays");
	check(behind.y == 0.0, "the part behind does not move");
	touch_up();
	frames(3U);
	check(short_area.caret > pressed, "the lift keeps the selection");
	rest();
	check(moving == 0 && behind.touched == 0, "nothing is left held");
	draws_short = 0;

	/* The same on the long text, which scrolls on its own. */
	start();
	touch_down(30.0, 28.0);
	frames(38U);
	pressed = area.caret;
	check(area.anchor == 0U && pressed > 0U, "a long press selects a word of a long text");
	for (step = 1; step <= 6; step++) {
		touch_move(30.0 + 10.0 * step, 28.0);
		if (step % 2 == 0)
			frame();
	}
	touch_up();
	frames(3U);
	check(area.caret > pressed, "the end moves on a long text");
	check(area.scroll == 0 && behind.y == 0.0, "neither the text nor the part behind scrolls");

	/* A tap off the area ends the selection for the cases after. */
	rest();
	touch_down(400.0, 300.0);
	touch_up();
	frames(3U);
}

/* A long press on flying content stops it and selects nothing. */
static void
case_press_flying(void)
{
	int flying;
	int caught;

	start();
	flick_up();
	frames(2U);
	flying = area.scroll;
	frames(2U);
	check(area.scroll > flying, "the content flies under the press");
	touch_down(100.0, 60.0);
	frames(38U);
	caught = area.scroll;
	touch_up();
	rest();
	check(area.scroll == caught, "a held touch stops the flight");
	check(area.caret == 0U && area.anchor == 0U, "a long press on flying content selects nothing");
}
