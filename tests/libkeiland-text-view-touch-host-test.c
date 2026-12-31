/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the fingers on a view of editable text (kl_ui_text_region and
 * kl_text_touch): one finger's drag scrolls and flies, a long press selects
 * a word and goes on to drag its end, the handles move the ends, and taps.
 * The real ui.c, text-touch.c and the scroller.
 *
 * The text the expected places are worked out from: a character is 10 wide
 * and a line 20 tall, a line has 30 characters, there are 100 lines, the
 * position is line * 31 + column, and the words are 5 characters and a
 * blank (columns 0 to 5, 6 to 11, and so on).  The view is 300 by 200 at
 * (50, 40) of a content of 300 by 2000.  A finger reports every 8 ms and a
 * frame is drawn every 16 ms.
 *
 *   sh tests/libkeiland-text-view-touch-host-test.sh
 */

#include <keiland/keiland.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The view's place and size, and the content's. */
#define VIEW_X		50
#define VIEW_Y		40
#define VIEW_WIDTH	300
#define VIEW_HEIGHT	200
#define CONTENT_HEIGHT	2000

/* The text: a character, a line, the positions of a line (with its newline) and the lines. */
#define CELL_WIDTH	10
#define CELL_HEIGHT	20
#define LINE_CHARS	30
#define LINE_POSITIONS	31
#define LINES		100
#define WORD_CELLS	6

/* The region's id and the time the cases start at. */
#define ID_TEXT		7U
#define START_US	1000000U

static struct kl_ui *ui;
static struct kl_scroll scroll;
static struct kl_text_touch touch;
static struct kl_rect view_rect = { VIEW_X, VIEW_Y, VIEW_WIDTH, VIEW_HEIGHT };
static uint64_t now_us = START_US;

/* What the frames since the last start told (KL_TEXT_TOUCH_*), and whether the last one wants another. */
static unsigned changes;
static int moving;

/* The checks done and failed. */
static unsigned checks;
static unsigned failures;

static size_t text_position(void *data, double x, double y);
static void text_caret(void *data, size_t position, struct kl_rect *rect);
static void text_word(void *data, size_t position, size_t *start, size_t *end);
static void check(int holds, const char *what);
static void frame(void);
static void frames(unsigned count);
static void touch_down(int32_t id, double x, double y);
static void touch_move(int32_t id, double x, double y);
static void touch_up(int32_t id);
static void tap(double x, double y);
static void hold(double x, double y);
static void drag_to(double x, double y, double to_x, double to_y, unsigned steps);
static void flick_from(double x, double y);
static void start(void);
static void selected(size_t anchor, size_t caret);
static void case_flick(void);
static void case_pull(void);
static void case_catch(void);
static void case_taps(void);
static void case_long_press(void);
static void case_long_press_drag(void);
static void case_scroll_keeps_selection(void);
static void case_end_handle(void);
static void case_start_handle(void);
static void case_near_handle(void);
static void case_handle_taps(void);
static void case_tap_inside(void);
static void case_tap_outside(void);
static void case_hidden_knob(void);
static void case_edge(void);
static void case_two_fingers(void);
static void case_scale(void);
static void case_same_flight(void);
static void case_pad(void);

static const struct kl_text_view text_view = { text_position, text_caret, text_word };

/* Runs the cases. */
int
main(void)
{
	ui = kl_ui_create();
	if (ui == NULL || kl_scroll_init(&scroll, KL_SCROLL_Y) != 0)
		return 2;
	kl_scroll_set_size(&scroll, VIEW_WIDTH, CONTENT_HEIGHT, VIEW_WIDTH, VIEW_HEIGHT);
	kl_text_touch_init(&touch, &text_view, NULL);

	case_flick();
	case_pull();
	case_catch();
	case_taps();
	case_long_press();
	case_long_press_drag();
	case_scroll_keeps_selection();
	case_end_handle();
	case_start_handle();
	case_near_handle();
	case_handle_taps();
	case_tap_inside();
	case_tap_outside();
	case_hidden_knob();
	case_edge();
	case_two_fingers();
	case_scale();
	case_same_flight();
	case_pad();

	printf("libkeiland-text-view-touch-host-test: %u checks, %u failed\n", checks, failures);
	kl_scroll_release(&scroll);
	kl_ui_destroy(ui);
	if (failures != 0U)
		return 1;
	return 0;
}

/* The position nearest a point of the content. */
static size_t
text_position(
	void *data,
	double x,
	double y)
{
	long line;
	long column;

	(void)data;
	line = (long)floor(y / CELL_HEIGHT);
	if (line < 0)
		line = 0;
	if (line > LINES - 1)
		line = LINES - 1;
	column = (long)floor((x + CELL_WIDTH / 2) / CELL_WIDTH);
	if (column < 0)
		column = 0;
	if (column > LINE_CHARS)
		column = LINE_CHARS;
	return (size_t)(line * LINE_POSITIONS + column);
}

/* The caret's rectangle at a position. */
static void
text_caret(
	void *data,
	size_t position,
	struct kl_rect *rect)
{
	(void)data;
	rect->x = (int)(position % LINE_POSITIONS) * CELL_WIDTH;
	rect->y = (int)(position / LINE_POSITIONS) * CELL_HEIGHT;
	rect->width = 2;
	rect->height = CELL_HEIGHT;
}

/* The word around a position. */
static void
text_word(
	void *data,
	size_t position,
	size_t *start,
	size_t *end)
{
	size_t line;
	size_t column;

	(void)data;
	line = position / LINE_POSITIONS;
	column = position % LINE_POSITIONS / WORD_CELLS * WORD_CELLS;
	*start = line * LINE_POSITIONS + column;
	*end = *start + WORD_CELLS - 1;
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
	printf("FAIL: %s (y=%.1f anchor=%zu caret=%zu handles=%d bar=%d changes=%u)\n", what, scroll.y, touch.anchor, touch.caret, touch.handles, touch.bar, changes);
}

/* Draws one frame, 16 ms after the last: the text view alone. */
static void
frame(void)
{
	now_us += 16000U;
	kl_ui_begin(ui, now_us);
	kl_ui_text_region(ui, ID_TEXT, &view_rect, &scroll, &touch);
	moving = kl_ui_end(ui, now_us);
	changes |= kl_text_touch_take(&touch);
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

/* A finger comes down. */
static void
touch_down(
	int32_t id,
	double x,
	double y)
{
	now_us += 8000U;
	(void)kl_ui_touch_down(ui, id, now_us, now_us, x, y);
}

/* A finger moves. */
static void
touch_move(
	int32_t id,
	double x,
	double y)
{
	now_us += 8000U;
	(void)kl_ui_touch_motion(ui, id, now_us, now_us, x, y);
}

/* A finger lifts. */
static void
touch_up(
	int32_t id)
{
	now_us += 8000U;
	(void)kl_ui_touch_up(ui, id, now_us, now_us);
}

/* A finger taps a point. */
static void
tap(
	double x,
	double y)
{
	touch_down(1, x, y);
	touch_up(1);
	frames(3U);
}

/* A finger held still for 600 ms, a long press; it stays down. */
static void
hold(
	double x,
	double y)
{
	touch_down(1, x, y);
	frames(38U);
}

/* The finger down at a point moves to another in equal steps, a frame every two, and stays. */
static void
drag_to(
	double x,
	double y,
	double to_x,
	double to_y,
	unsigned steps)
{
	unsigned step;

	for (step = 1U; step <= steps; step++) {
		touch_move(1, x + (to_x - x) * step / steps, y + (to_y - y) * step / steps);
		if (step % 2U == 0U)
			frame();
	}
	frames(2U);
}

/* A finger flicks up from a point: ten moves of 16 px, 8 ms apart (2000 px/s), and the lift. */
static void
flick_from(
	double x,
	double y)
{
	int step;

	touch_down(1, x, y);
	for (step = 1; step <= 10; step++) {
		touch_move(1, x, y - 16.0 * step);
		if (step % 2 == 0)
			frame();
	}
	touch_up(1);
}

/* A fresh view at its top and at rest, with nothing selected, long enough past any double tap. */
static void
start(void)
{
	frames(200U);
	kl_ui_set_scale(ui, KL_SCALE_BASE);
	kl_text_touch_init(&touch, &text_view, NULL);
	kl_scroll_move_to(&scroll, 0.0, 0.0, 0, now_us);
	frames(2U);
	changes = 0U;
}

/* A fresh view with a selection the fingers made, its handles drawn. */
static void
selected(
	size_t anchor,
	size_t caret)
{
	start();
	kl_text_touch_select(&touch, anchor, caret);
	frames(3U);
	changes = 0U;
}

/* A flick scrolls the content on after the lift and it comes to rest; the text is left alone. */
static void
case_flick(void)
{
	double lifted;
	double flown;
	double rested;

	start();
	flick_from(200.0, 200.0);
	frame();
	lifted = scroll.y;
	frames(6U);
	flown = scroll.y;
	check(lifted > 0.0, "1: a flick moves the content");
	check(flown > lifted + 20.0, "1: it flies on after the lift");
	frames(200U);
	rested = scroll.y;
	frames(20U);
	check(scroll.y == rested && rested > flown, "1: it comes to rest");
	check(touch.anchor == 0U && touch.caret == 0U && changes == 0U, "1: the caret and the selection do not change");
}

/* A pull down at the top goes past it and springs back. */
static void
case_pull(void)
{
	start();
	touch_down(1, 200.0, 60.0);
	drag_to(200.0, 60.0, 200.0, 140.0, 10U);
	check(scroll.y < -10.0, "2: a pull at the top goes past it");
	touch_up(1);
	frames(200U);
	check(scroll.y == 0.0, "2: it springs back");
	check(touch.anchor == 0U && touch.caret == 0U && changes == 0U, "2: a pull leaves the text alone");
}

/* A finger that touches flying content stops it; a tap or a long press there does nothing. */
static void
case_catch(void)
{
	double caught;
	double flying;

	start();
	flick_from(200.0, 200.0);
	frames(3U);
	flying = scroll.y;
	frames(2U);
	check(scroll.y > flying, "3: the content flies");
	touch_down(1, 200.0, 150.0);
	frame();
	caught = scroll.y;
	touch_up(1);
	frames(200U);
	check(scroll.y == caught, "3: a touch stops the flight");
	check(touch.anchor == 0U && touch.caret == 0U && touch.handles == 0 && changes == 0U, "3: the touch that stops it does not tap");

	start();
	flick_from(200.0, 200.0);
	frames(3U);
	flying = scroll.y;
	frames(2U);
	check(scroll.y > flying, "3: the content flies again");
	hold(200.0, 150.0);
	caught = scroll.y;
	touch_up(1);
	frames(200U);
	check(scroll.y == caught, "3: a held touch stops the flight");
	check(touch.anchor == 0U && touch.caret == 0U && touch.handles == 0 && changes == 0U, "3: a long press on flying content selects nothing");
}

/* A tap puts the caret, a double tap selects the word. */
static void
case_taps(void)
{
	start();
	tap(122.0, 110.0);
	check(touch.anchor == 100U && touch.caret == 100U && touch.handles == 0, "4: a tap puts the caret");
	start();
	touch_down(1, 122.0, 110.0);
	touch_up(1);
	frames(2U);
	touch_down(1, 122.0, 110.0);
	touch_up(1);
	frames(3U);
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1, "4: a double tap selects the word");
}

/* A long press on text selects the word with its handles and the bar. */
static void
case_long_press(void)
{
	start();
	hold(122.0, 110.0);
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1 && touch.bar == 1, "5: a long press selects the word");
	touch_up(1);
	frames(3U);
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1 && touch.bar == 1, "5: the lift keeps it");
}

/* A finger that goes on after the long press drags the selection's end; nothing is left held. */
static void
case_long_press_drag(void)
{
	start();
	hold(122.0, 110.0);
	drag_to(122.0, 110.0, 182.0, 110.0, 6U);
	touch_up(1);
	frames(3U);
	check(touch.anchor == 99U && touch.caret == 110U, "6: the drag moves the end");
	check(scroll.y == 0.0, "6: the content does not scroll");
	check(touch.handles == 1 && touch.bar == 1, "6: the lift shows the bar");
	frames(63U);
	check(moving == 0 && scroll.touched == 0, "6b: nothing is left moving");
}

/* A finger off the selection scrolls and leaves the selection. */
static void
case_scroll_keeps_selection(void)
{
	selected(99U, 104U);
	flick_from(300.0, 200.0);
	frames(200U);
	check(scroll.y > 0.0, "7: a drag off the selection scrolls");
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1, "7: the selection and its handles stay");
}

/* The end's knob drags the end. */
static void
case_end_handle(void)
{
	selected(99U, 104U);
	touch_down(1, 160.0, 126.0);
	drag_to(160.0, 126.0, 220.0, 126.0, 6U);
	touch_up(1);
	frames(3U);
	check(touch.anchor == 99U && touch.caret == 110U && scroll.y == 0.0, "8: the end's handle moves the end");
}

/* A finger left of the view, within the start's knob, drags the start. */
static void
case_start_handle(void)
{
	selected(93U, 98U);
	touch_down(1, 40.0, 126.0);
	drag_to(40.0, 126.0, 40.0, 166.0, 8U);
	touch_up(1);
	frames(3U);
	check(touch.anchor == 98U && touch.caret == 155U, "9: the start's handle moves the start from outside the view");
}

/* Where both knobs are within reach, the nearer one is held. */
static void
case_near_handle(void)
{
	selected(99U, 100U);
	touch_down(1, 105.0, 126.0);
	drag_to(105.0, 126.0, 75.0, 126.0, 6U);
	touch_up(1);
	frames(3U);
	check(touch.anchor == 100U && touch.caret == 96U, "10: the nearer handle is held");
}

/* A tap or a long press on a knob does nothing. */
static void
case_handle_taps(void)
{
	selected(99U, 104U);
	tap(160.0, 126.0);
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1 && changes == 0U, "11: a tap on a handle keeps the selection");

	selected(99U, 104U);
	hold(160.0, 126.0);
	touch_up(1);
	frames(3U);
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1 && changes == 0U, "11: a long press on a handle does nothing");
}

/* A tap inside the selection hides the bar and shows it again. */
static void
case_tap_inside(void)
{
	selected(99U, 104U);
	tap(135.0, 104.0);
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1 && touch.bar == 0, "12: a tap inside the selection hides the bar");
	frames(25U);
	tap(135.0, 104.0);
	check(touch.anchor == 99U && touch.caret == 104U && touch.handles == 1 && touch.bar == 1, "12: the next one shows it");
}

/* A tap outside the selection puts the caret. */
static void
case_tap_outside(void)
{
	selected(99U, 104U);
	tap(250.0, 170.0);
	check(touch.anchor == 206U && touch.caret == 206U && touch.handles == 0, "13: a tap outside puts the caret without handles");
}

/* A knob that does not show is not held: the finger scrolls. */
static void
case_hidden_knob(void)
{
	double before;

	selected(99U, 104U);
	kl_scroll_move_to(&scroll, 0.0, 100.0, 0, now_us);
	frames(3U);
	changes = 0U;
	before = scroll.y;
	touch_down(1, 160.0, 44.0);
	drag_to(160.0, 44.0, 160.0, 124.0, 8U);
	check(scroll.y < before - 40.0, "14: a finger by a hidden knob scrolls");
	touch_up(1);
	frames(200U);
	check(touch.anchor == 99U && touch.caret == 104U, "14: the selection does not change");
}

/* A handle held near the view's edge scrolls the content and takes the end with it. */
static void
case_edge(void)
{
	double y;
	size_t caret;

	selected(99U, 104U);
	touch_down(1, 160.0, 126.0);
	drag_to(160.0, 126.0, 160.0, 238.0, 8U);
	y = scroll.y;
	caret = touch.caret;
	frames(30U);
	check(scroll.y > y + 50.0 && touch.caret > caret, "15: the content scrolls by itself at the edge");
	touch_up(1);
	frames(3U);
	check(touch.anchor == 99U && touch.handles == 1, "15: the selection stays");
}

/* Two fingers scroll, on a handle too. */
static void
case_two_fingers(void)
{
	int step;

	selected(99U, 104U);
	touch_down(1, 150.0, 200.0);
	touch_down(2, 200.0, 200.0);
	for (step = 1; step <= 8; step++) {
		touch_move(1, 150.0, 200.0 - 16.0 * step);
		touch_move(2, 200.0, 200.0 - 16.0 * step);
		if (step % 2 == 0)
			frame();
	}
	touch_up(1);
	touch_up(2);
	frames(200U);
	check(scroll.y > 0.0 && touch.anchor == 99U && touch.caret == 104U, "16: two fingers scroll");

	selected(99U, 104U);
	touch_down(1, 160.0, 126.0);
	touch_down(2, 220.0, 190.0);
	for (step = 1; step <= 8; step++) {
		touch_move(1, 160.0, 126.0 - 16.0 * step);
		touch_move(2, 220.0, 190.0 - 16.0 * step);
		if (step % 2 == 0)
			frame();
	}
	touch_up(1);
	touch_up(2);
	frames(200U);
	check(scroll.y > 0.0 && touch.anchor == 99U && touch.caret == 104U, "16: two fingers on a handle scroll");
}

/* At 150 % the knob is 9 below the caret and reached from 33. */
static void
case_scale(void)
{
	selected(99U, 104U);
	kl_ui_set_scale(ui, 144U);
	frames(3U);
	changes = 0U;
	touch_down(1, 190.0, 129.0);
	drag_to(190.0, 129.0, 250.0, 129.0, 6U);
	touch_up(1);
	frames(3U);
	check(touch.anchor == 99U && touch.caret == 110U && scroll.y == 0.0, "17: the handle's reach follows the scale");
	kl_ui_set_scale(ui, KL_SCALE_BASE);
}

/* The same flick ends at the same place with and without handles up. */
static void
case_same_flight(void)
{
	double bare;
	double held;

	start();
	flick_from(300.0, 200.0);
	frames(200U);
	bare = scroll.y;
	selected(99U, 104U);
	flick_from(300.0, 200.0);
	frames(200U);
	held = scroll.y;
	check(bare > 0.0 && fabs(bare - held) < 0.5, "18: the flight does not depend on the handles");
}

/* A touch pad's two fingers move the content and it glides on; the selection stays. */
static void
case_pad(void)
{
	struct kl_window_event event;
	double lifted;
	int index;

	selected(99U, 104U);
	(void)kl_ui_pointer_motion(ui, 200.0, 150.0);
	memset(&event, 0, sizeof(event));
	event.kind = KL_WINDOW_AXIS;
	event.axis_source = KL_AXIS_SOURCE_FINGER;
	event.dy = 20.0;
	for (index = 0; index < 10; index++) {
		now_us += 8000U;
		event.time_us = now_us;
		event.arrival_us = now_us;
		(void)kl_ui_axis(ui, &event);
	}
	event.kind = KL_WINDOW_AXIS_STOP;
	event.dy = 0.0;
	now_us += 8000U;
	event.time_us = now_us;
	event.arrival_us = now_us;
	(void)kl_ui_axis(ui, &event);
	frame();
	lifted = scroll.y;
	frames(200U);
	check(lifted > 0.0 && scroll.y > lifted, "19: a touch pad's fingers scroll and it glides on");
	check(touch.anchor == 99U && touch.caret == 104U, "19: the selection does not change");
}
