/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of two fingers' scrolling on a touch pad: the real touch
 * pad layer (touchpad.c), its speed's gain (pointer-accel.c) and the real
 * carrying out of its actions (input.c), with the seat faked.
 *
 * A scroll's distance is the fingers' travel times a gain that grows with
 * their speed, times the user's scroll speed; two fingers coming to the pad are told as a scroll of
 * nothing, which stops what still glides, and their lifting is told even
 * when they never scrolled.  The expected distances are worked out from
 * the curve's formulas.
 *
 * Two fingers from the bottom or the top edge are that edge's gesture only
 * when they rested a fifth of a second where they landed; others scroll, by the
 * travel held back too.  Contacts that the pad takes for palms do nothing,
 * but the time one rested at the edge counts once it becomes a finger.
 *
 * While the shell wants no edges (a game has the screen) two fingers from an
 * edge scroll as from the middle, whatever they rested.
 *
 * Run by tests/wayland-pad-scroll-host-test.sh.
 */

#include "userland/desktop/wayland/input.c"
#include "userland/desktop/wayland/pointer-accel.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The pad's units a millimetre, its size for the cases with edges, and the time between reports (ms). */
#define TEST_RESOLUTION		10
#define TEST_WIDTH		1000
#define TEST_HEIGHT		600
#define TEST_REPORT_MS		8U

/* The compositor, the pad, the clock and the tracking identifiers. */
static struct kwl_server test_server;
static struct kwl_touchpad test_pad;
static uint64_t test_now = 1000U;
static int32_t test_tracking;

/* Whether a system dialog holds the input. */
static int test_dialog;

/* What the reports of one case gave: the scroll's sums (24.8 and notches), and the actions' counts. */
static long long test_fixed_x;
static long long test_fixed_y;
static long long test_notches_x;
static long long test_notches_y;
static unsigned test_scrolls;
static unsigned test_rests;
static unsigned test_ends;

/* The gesture the last case began, and how many it began; how many edges' decisions were told, and how long the last one rested (ms). */
static uint32_t test_gesture;
static unsigned test_begins;
static unsigned test_edges;
static unsigned test_edge_rest;

/* The pointer's motions and the buttons' changes of the last case, and the last button. */
static unsigned test_motions;
static long long test_motion_x;
static long long test_motion_y;
static unsigned test_buttons;
static uint32_t test_button;

/* The place of each finger, in the pad's units (the third is only for a finger more). */
static int32_t test_x[3];
static int32_t test_y[3];

/* What the seat heard: rests, scrolls, their ends and the switcher's swipes. */
static unsigned test_seat_rests;
static unsigned test_seat_scrolls;
static unsigned test_seat_stops;
static unsigned test_glass_scrolls;
static long long test_seat_fixed_y;

/* Whether the pad of edge_swipe has no edges. */
static int32_t test_edges_off;

/* The checks done and failed. */
static unsigned test_checks;
static unsigned test_failures;

/* The fakes of the compositor's parts the actions reach. */
int kwl_log_frames(struct kwl_server *server) { (void)server; return 0; }
int kwl_system_dialog_holds(struct kwl_server *server) { (void)server; return test_dialog; }
void kwl_seat_frame(struct kwl_server *server) { (void)server; }
unsigned kwl_bar_popups_open(void) { return 0U; }
int kwl_menu_is_open(void) { return 0; }
int kwl_keyboard_at(int32_t x, int32_t y) { (void)x; (void)y; return 0; }
void kwl_seat_button(struct kwl_server *server, uint32_t time, uint32_t button, uint32_t state) { (void)server; (void)time; (void)button; (void)state; }
void kwl_greeter_pad_scroll(struct kwl_server *server, int64_t down_um) { (void)server; (void)down_um; }
void kwl_greeter_pad_end(struct kwl_server *server, int64_t gesture_up_um) { (void)server; (void)gesture_up_um; }
void kwl_glass_gesture(struct kwl_server *server, uint32_t gesture, uint32_t phase, int32_t travel_um, int32_t speed) { (void)server; (void)gesture; (void)phase; (void)travel_um; (void)speed; }
void kwl_seat_axis_rest(struct kwl_server *server, uint32_t time) { (void)server; (void)time; test_seat_rests++; }
void kwl_seat_axis_stop(struct kwl_server *server, uint32_t time) { (void)server; (void)time; test_seat_stops++; }

/* The switcher's taking of a scroll: it takes none. */
int
kwl_glass_pad_scroll(
	struct kwl_server *server,
	int32_t vertical,
	int32_t horizontal,
	int natural)
{
	(void)server;
	(void)vertical;
	(void)horizontal;
	(void)natural;
	test_glass_scrolls++;
	return 0;
}

/* The seat's scrolling of the fingers. */
void
kwl_seat_axis_finger(
	struct kwl_server *server,
	uint32_t time,
	int32_t vertical,
	int32_t horizontal,
	int32_t vertical_fixed,
	int32_t horizontal_fixed)
{
	(void)server;
	(void)time;
	(void)vertical;
	(void)horizontal;
	(void)horizontal_fixed;
	test_seat_scrolls++;
	test_seat_fixed_y += vertical_fixed;
}

/* Counts a check, and says which failed. */
static void
check(
	int passed,
	const char *what,
	double got)
{
	test_checks++;
	if (!passed) {
		test_failures++;
		fprintf(stderr, "FAIL %s (got %.3f)\n", what, got);
	}
}

/* Checks a sum in 24.8 fixed point against an expected distance in pixels, within a tolerance. */
static void
check_pixels(
	const char *what,
	long long fixed,
	double expected,
	double tolerance)
{
	double pixels;

	pixels = (double)fixed / 256.0;
	check(fabs(pixels - expected) <= tolerance, what, pixels);
}

/* Ends a report: counts what it gave and carries it out on the faked seat. */
static void
report(void)
{
	struct kwl_input_pad pad;
	struct kwl_touchpad_actions actions;
	const struct kwl_touchpad_action *action;
	unsigned index;

	kwl_touchpad_frame(&test_pad, test_now, &actions);
	for (index = 0U; index < actions.count; index++) {
		action = &actions.actions[index];
		if (action->kind == KWL_TOUCHPAD_SCROLL && action->rest != 0U) {
			test_rests++;
		} else if (action->kind == KWL_TOUCHPAD_SCROLL) {
			test_scrolls++;
			test_fixed_x += action->horizontal_fixed;
			test_fixed_y += action->vertical_fixed;
			test_notches_x += action->horizontal;
			test_notches_y += action->vertical;
		}
		if (action->kind == KWL_TOUCHPAD_GESTURE &&
		    action->gesture == KWL_TOUCHPAD_GESTURE_SWIPE2)
			test_ends++;
		if (action->kind == KWL_TOUCHPAD_GESTURE &&
		    action->phase == KWL_TOUCHPAD_PHASE_BEGIN) {
			test_gesture = action->gesture;
			test_begins++;
		}
		if (action->kind == KWL_TOUCHPAD_MOTION) {
			test_motions++;
			test_motion_x += action->dx;
			test_motion_y += action->dy;
		}
		if (action->kind == KWL_TOUCHPAD_BUTTON) {
			test_buttons++;
			test_button = action->button;
		}
		if (action->kind == KWL_TOUCHPAD_EDGE) {
			test_edges++;
			test_edge_rest = action->rest_ms;
		}
	}
	memset(&pad, 0, sizeof(pad));
	pad.actions = actions;
	pad.natural_scroll = 1;
	apply_touchpad_actions(&test_server, &pad, 0U);
	test_now += TEST_REPORT_MS;
}

/* Sets one finger down at a place, its own slot. */
static void
finger_down(
	int slot,
	int32_t x,
	int32_t y)
{
	test_x[slot] = x;
	test_y[slot] = y;
	kwl_touchpad_event(&test_pad, 3U, 0x2fU, slot);
	kwl_touchpad_event(&test_pad, 3U, 0x39U, ++test_tracking);
	kwl_touchpad_event(&test_pad, 3U, 0x35U, x);
	kwl_touchpad_event(&test_pad, 3U, 0x36U, y);
}

/* Sets one palm down at a place, its own slot. */
static void
palm_down(
	int slot,
	int32_t x,
	int32_t y)
{
	finger_down(slot, x, y);
	kwl_touchpad_event(&test_pad, 3U, 0x37U, 2);
}

/* Makes a palm a finger (0) or a finger a palm (2) at a place. */
static void
retool(
	int slot,
	int32_t tool,
	int32_t x,
	int32_t y)
{
	test_x[slot] = x;
	test_y[slot] = y;
	kwl_touchpad_event(&test_pad, 3U, 0x2fU, slot);
	kwl_touchpad_event(&test_pad, 3U, 0x37U, tool);
	kwl_touchpad_event(&test_pad, 3U, 0x35U, x);
	kwl_touchpad_event(&test_pad, 3U, 0x36U, y);
}

/* Lifts one finger. */
static void
finger_up(
	int slot)
{
	kwl_touchpad_event(&test_pad, 3U, 0x2fU, slot);
	kwl_touchpad_event(&test_pad, 3U, 0x39U, -1);
}

/* Moves both fingers alike by so many units, and ends the report. */
static void
move_both(
	int32_t dx,
	int32_t dy)
{
	int slot;

	for (slot = 0; slot < 2; slot++) {
		test_x[slot] += dx;
		test_y[slot] += dy;
		kwl_touchpad_event(&test_pad, 3U, 0x2fU, slot);
		kwl_touchpad_event(&test_pad, 3U, 0x35U, test_x[slot]);
		kwl_touchpad_event(&test_pad, 3U, 0x36U, test_y[slot]);
	}
	report();
}

/* Clears what was counted. */
static void
counts_clear(void)
{
	test_fixed_x = 0;
	test_fixed_y = 0;
	test_notches_x = 0;
	test_notches_y = 0;
	test_scrolls = 0U;
	test_rests = 0U;
	test_ends = 0U;
	test_gesture = KWL_TOUCHPAD_GESTURE_NONE;
	test_begins = 0U;
	test_edges = 0U;
	test_edge_rest = 0U;
	test_motions = 0U;
	test_motion_x = 0;
	test_motion_y = 0;
	test_buttons = 0U;
	test_button = 0U;
	test_seat_rests = 0U;
	test_seat_scrolls = 0U;
	test_seat_stops = 0U;
	test_glass_scrolls = 0U;
	test_seat_fixed_y = 0;
}

/* Starts a case: a fresh pad, with the edges when the pad's size is given. */
static void
begin(
	int sized)
{
	kwl_touchpad_init(&test_pad, TEST_RESOLUTION, TEST_RESOLUTION);
	if (sized)
		kwl_touchpad_set_size(&test_pad, TEST_WIDTH, TEST_HEIGHT);
	test_now += 5000U;
	counts_clear();
}

/* Puts two fingers in the middle of the pad in one report, and counts afresh. */
static void
begin_two(void)
{
	begin(0);
	finger_down(0, 300, 300);
	finger_down(1, 400, 300);
	report();
	counts_clear();
}

/* Lifts both fingers in one report. */
static void
lift_two(void)
{
	finger_up(0);
	finger_up(1);
	report();
}

/* The curve itself at the places its pieces meet, and at rest. */
static void
test_curve(void)
{
	check(fabs(kwl_scroll_gain(0.0) - 3.5) < 1e-9, "gain at rest", kwl_scroll_gain(0.0));
	check(fabs(kwl_scroll_gain(215.0) * 215.0 - 3627.695) < 0.001, "gain at 215 mm/s", kwl_scroll_gain(215.0) * 215.0);
	check(fabs(kwl_scroll_gain(215.001) * 215.001 - 3627.7) < 0.1, "gain just past 215 mm/s", kwl_scroll_gain(215.001) * 215.001);
	check(fabs(kwl_scroll_gain(410.0) * 410.0 - 9525.665) < 0.001, "gain at 410 mm/s", kwl_scroll_gain(410.0) * 410.0);
	check(fabs(kwl_scroll_gain(410.001) * 410.001 - 9525.7) < 0.1, "gain just past 410 mm/s", kwl_scroll_gain(410.001) * 410.001);
}

/* Twenty reports of the same move, at five speeds: the distances of the curve, and the notches unchanged. */
static void
test_speeds(void)
{
	static const int32_t units[5] = { 1, 4, 16, 24, 48 };
	static const double pixels[5] = { 8.56, 52.88, 510.08, 991.8, 2264.0 };
	char name[64];
	unsigned index;
	int step;
	long long notches;

	for (index = 0U; index < 5U; index++) {
		/* Down with the fingers: the natural direction gives a negative scroll. */
		begin_two();
		for (step = 0; step < 20; step++)
			move_both(0, units[index]);
		snprintf(name, sizeof(name), "%d units a report", (int)units[index]);
		check_pixels(name, -test_fixed_y, pixels[index], 1.0);
		check(test_fixed_x == 0, "no sideways scroll", (double)test_fixed_x);

		/* The notches are the travel's, one for every 2.5 mm, whatever the speed. */
		notches = 20LL * units[index] * 100LL / 2500LL;
		check(-test_notches_y == notches, "notches of the travel", (double)-test_notches_y);
		check(test_notches_x == 0, "no sideways notch", (double)test_notches_x);
		lift_two();
	}
}

/*
 * The user's scroll speed, a percentage of the plain distance (52.88 pixels
 * for twenty reports of 4 units), kept from 25 to 300; the notches stay the
 * travel's.
 */
static void
test_scroll_speed(void)
{
	static const int32_t percent[4] = { 200, 50, 0, 1000 };
	static const double pixels[4] = { 105.76, 26.44, 13.22, 158.64 };
	char name[64];
	unsigned index;
	int step;

	for (index = 0U; index < 4U; index++) {
		begin_two();
		kwl_touchpad_set_feel(&test_pad, KWL_ACCEL_MEDIUM, 1, percent[index]);
		for (step = 0; step < 20; step++)
			move_both(0, 4);
		snprintf(name, sizeof(name), "scroll speed %d%%", (int)percent[index]);
		check_pixels(name, -test_fixed_y, pixels[index], 1.0);
		check(-test_notches_y == 3, "notches of the travel at a scroll speed", (double)-test_notches_y);
		lift_two();
	}
}

/* A diagonal move: one gain from the length of the move, on both axes. */
static void
test_diagonal(void)
{
	int step;

	begin_two();
	for (step = 0; step < 20; step++)
		move_both(3, 4);
	check_pixels("diagonal across", -test_fixed_x, 44.325, 0.1);
	check_pixels("diagonal down", -test_fixed_y, 59.1, 0.1);
}

/* A reversal, a pause and a change of the fingers' count each count the speed afresh. */
static void
test_afresh(void)
{
	int step;

	/* Fast down, then slow up: the first report up is gained at its own speed alone. */
	begin_two();
	for (step = 0; step < 5; step++)
		move_both(0, 48);
	counts_clear();
	move_both(0, -4);
	check_pixels("reversal", test_fixed_y, 2.644, 0.01);

	/* A pause of 200 ms: the report after it counts 150 ms of its own. */
	begin_two();
	for (step = 0; step < 5; step++)
		move_both(0, 48);
	test_now += 200U;
	counts_clear();
	move_both(0, 4);
	check_pixels("after a pause", -test_fixed_y, 1.46635, 0.01);

	/* One finger lifts and comes back: the speed counts from the fingers together again, not from the still report that brought it. */
	begin_two();
	for (step = 0; step < 5; step++)
		move_both(0, 48);
	finger_up(1);
	report();
	finger_down(1, 400, test_y[0]);
	report();
	counts_clear();
	move_both(0, 4);
	check_pixels("after a finger lifts and returns", -test_fixed_y, 2.644, 0.01);
}

/* A movement held back while the touch was undecided scrolls over the time it was gathered in. */
static void
test_held_back(void)
{
	int step;

	/* Both beside the left edge, moving up: no gesture, decided at 4 mm; 4 mm over 32 ms is 125 mm/s. */
	begin(1);
	finger_down(0, 30, 400);
	finger_down(1, 40, 400);
	report();
	counts_clear();
	for (step = 0; step < 3; step++)
		move_both(0, -10);
	check(test_scrolls == 0U, "held back while undecided", (double)test_scrolls);
	move_both(0, -10);
	check(test_scrolls == 1U, "scrolls once decided", (double)test_scrolls);
	check_pixels("the held travel", test_fixed_y, 45.1, 0.01);

	/* The next report's speed is 125 mm/s too, over the held report and itself. */
	counts_clear();
	move_both(0, -10);
	check_pixels("the report after the held travel", test_fixed_y, 11.275, 0.01);
}

/* Two fingers coming to the pad are told once, and their lifting even without a scroll. */
static void
test_rest(void)
{
	int step;

	/* Down and up together. */
	begin(0);
	finger_down(0, 300, 300);
	finger_down(1, 400, 300);
	report();
	lift_two();
	check(test_rests == 1U, "two fingers rest once", (double)test_rests);
	check(test_scrolls == 0U, "a rest scrolls nothing", (double)test_scrolls);
	check(test_ends == 1U, "the rest ends once", (double)test_ends);
	check(test_seat_rests == 1U && test_seat_stops == 1U, "the seat hears the rest and the end", (double)test_seat_rests);
	check(test_glass_scrolls == 0U && test_seat_scrolls == 0U, "the switcher and the scroll hear no rest", (double)test_glass_scrolls);

	/* One after the other, then one lifts after the other. */
	begin(0);
	finger_down(0, 300, 300);
	report();
	check(test_rests == 0U, "one finger does not rest", (double)test_rests);
	finger_down(1, 400, 300);
	report();
	check(test_rests == 1U, "the second finger rests", (double)test_rests);
	finger_up(1);
	report();
	check(test_ends == 1U, "one finger lifting ends the rest", (double)test_ends);
	finger_up(0);
	report();
	check(test_rests == 1U && test_ends == 1U, "nothing more", (double)test_ends);

	/* A system dialog and the lock screen hear no rest. */
	test_dialog = 1;
	begin(0);
	finger_down(0, 300, 300);
	finger_down(1, 400, 300);
	report();
	lift_two();
	check(test_rests == 1U && test_seat_rests == 0U && test_seat_stops == 0U, "a dialog hears nothing", (double)test_seat_rests);
	test_dialog = 0;
	test_server.locked = 1;
	begin(0);
	finger_down(0, 300, 300);
	finger_down(1, 400, 300);
	report();
	lift_two();
	check(test_seat_rests == 0U, "the lock screen hears no rest", (double)test_seat_rests);
	test_server.locked = 0;

	/* A gesture from the bottom edge: a rest, then one end; a finger more during it rests no more. */
	begin(1);
	finger_down(0, 400, 599);
	finger_down(1, 500, 599);
	report();
	test_now += 600U;
	for (step = 0; step < 16; step++)
		move_both(0, -3);
	finger_down(2, 600, 300);
	report();
	finger_up(2);
	report();
	finger_up(0);
	finger_up(1);
	report();
	check(test_rests == 1U, "a gesture's two fingers rest once", (double)test_rests);
	check(test_ends == 1U, "and end once", (double)test_ends);
	check(test_scrolls == 0U, "without a scroll", (double)test_scrolls);
}

/* A scroll reaches the seat in 24.8 fixed point, the switcher asked first. */
static void
test_seat(void)
{
	begin_two();
	move_both(0, 4);
	move_both(0, 4);
	check(test_seat_scrolls == 2U && test_glass_scrolls == 2U, "the scrolls reach the seat", (double)test_seat_scrolls);
	check(test_seat_fixed_y == test_fixed_y && test_fixed_y < 0, "with the fixed distance", (double)test_seat_fixed_y);
}

/* The edges and what two fingers from them do: the bottom edge moving up, the top edge moving down. */
struct edge_case {
	const char *name;
	int32_t start;
	int32_t way;
	uint32_t gesture;
};

/* The two edges; places in a tenth of a millimetre. */
static const struct edge_case edge_cases[2] = {
	{ "bottom", 600, -1, KWL_TOUCHPAD_GESTURE_BOTTOM2 },
	{ "top", 0, 1, KWL_TOUCHPAD_GESTURE_TOP2 }
};

/*
 * One touch of two fingers from an edge: they rest there for rest_ms, speed
 * up evenly to a speed (mm/s) in rise_ms, keep it to 20 mm and lift; the
 * pad reports every report_ms, resting or not.  down says whether App Home
 * shows.
 */
static void
edge_swipe(
	const struct edge_case *edge,
	double speed,
	double rise_ms,
	unsigned rest_ms,
	unsigned report_ms,
	int down)
{
	double travel;
	double moved_ms;
	int32_t place;
	int32_t next;
	unsigned at;

	/* The pad's place is told in hundredths of a millimetre here, so that a slow move is even. */
	kwl_touchpad_init(&test_pad, 100, 100);
	kwl_touchpad_set_size(&test_pad, 11000, 6000);
	kwl_touchpad_set_down(&test_pad, down);
	kwl_touchpad_set_edges_off(&test_pad, test_edges_off);
	test_now += 5000U;
	counts_clear();
	place = edge->start * 10;
	finger_down(0, 4000, place);
	finger_down(1, 5500, place);
	report();

	/* Each report: how far the fingers have come. */
	travel = 0.0;
	for (at = report_ms; travel < 20.0; at += report_ms) {
		moved_ms = 0.0;
		if (at > rest_ms)
			moved_ms = (double)(at - rest_ms);
		travel = speed * (moved_ms - rise_ms / 2.0) / 1000.0;
		if (moved_ms < rise_ms)
			travel = speed * moved_ms * moved_ms / (2.0 * rise_ms) / 1000.0;
		next = edge->start * 10 + edge->way * (int32_t)(travel * 100.0);
		test_now = test_now + report_ms - TEST_REPORT_MS;
		move_both(0, next - place);
		place = next;
	}
	lift_two();
}

/* Checks what an edge's touch became: the gesture, or a scroll of all its travel (20 mm, and what the last report adds). */
static void
check_edge(
	const struct edge_case *edge,
	const char *what,
	uint32_t gesture)
{
	char name[128];

	/* One gesture and no scroll, or the other way round. */
	snprintf(name, sizeof(name), "%s edge, %s", edge->name, what);
	if (gesture != KWL_TOUCHPAD_GESTURE_NONE) {
		check(test_begins == 1U && test_gesture == gesture, name, (double)test_edge_rest);
		check(test_scrolls == 0U, name, (double)test_scrolls);
	} else {
		check(test_begins == 0U, name, (double)test_edge_rest);
		check(-test_notches_y * edge->way >= 8 && -test_notches_y * edge->way <= 10, name, (double)test_notches_y);
		check(test_ends == 1U, name, (double)test_ends);
	}

	/* The decision was told once. */
	check(test_edges == 1U, name, (double)test_edges);
}

/* Fingers that rested a fifth of a second at the bottom or the top edge swipe at any speed; others scroll at any speed. */
static void
test_edge_rests(void)
{
	static const unsigned reports[4] = { 7U, 8U, 9U, 12U };
	static const double speeds[4] = { 30.0, 62.0, 250.0, 600.0 };
	const struct edge_case *edge;
	unsigned index;
	unsigned quick;
	unsigned side;
	unsigned ms;

	for (side = 0U; side < 2U; side++) {
		edge = &edge_cases[side];
		for (index = 0U; index < 4U; index++) {
			ms = reports[index];
			for (quick = 0U; quick < 4U; quick++) {
				/* At once, after 0.1 s, and after 0.3 s. */
				edge_swipe(edge, speeds[quick], 0.0, 0U, ms, 0);
				check_edge(edge, "moved at once", KWL_TOUCHPAD_GESTURE_NONE);
				check(test_edge_rest < 100U, "the rest told is short", (double)test_edge_rest);
				edge_swipe(edge, speeds[quick], 0.0, 100U, ms, 0);
				check_edge(edge, "rested 0.1 s", KWL_TOUCHPAD_GESTURE_NONE);
				check(test_edge_rest >= 90U && test_edge_rest < 200U, "the rest told is under 0.2 s", (double)test_edge_rest);
				edge_swipe(edge, speeds[quick], 0.0, 300U, ms, 0);
				check_edge(edge, "rested 0.3 s", edge->gesture);
				check(test_edge_rest >= 200U && test_edge_rest <= 320U, "the rest told is at least 0.2 s", (double)test_edge_rest);
			}

			/* Speeding up evenly after the rest. */
			edge_swipe(edge, 200.0, 200.0, 300U, ms, 0);
			check_edge(edge, "rested 0.3 s, then to 200 mm/s", edge->gesture);
		}
	}
}

/* The least rest: 199 ms is a scroll, 200 ms a swipe. */
static void
test_edge_least_rest(void)
{
	static const unsigned rests[2] = { 199U, 200U };
	const struct edge_case *edge;
	unsigned index;
	unsigned side;
	unsigned step;

	for (side = 0U; side < 2U; side++) {
		edge = &edge_cases[side];
		for (index = 0U; index < 2U; index++) {
			/* Nothing is reported while the fingers rest; the first report after it is a move of 3 mm. */
			begin(1);
			finger_down(0, 400, edge->start);
			finger_down(1, 500, edge->start);
			report();
			test_now += rests[index] - TEST_REPORT_MS;
			for (step = 0U; step < 5U; step++)
				move_both(0, edge->way * 30);
			lift_two();
			if (rests[index] < 200U)
				check(test_begins == 0U && test_scrolls > 0U, "rested 199 ms: a scroll", (double)test_begins);
			else
				check(test_begins == 1U && test_gesture == edge->gesture && test_scrolls == 0U, "rested 200 ms: the swipe", (double)test_begins);
		}
	}
}

/* A pad with no edges scrolls two fingers from an edge as from the middle, whatever they rested and however quickly they move. */
static void
test_edges_none(void)
{
	static const unsigned rests[3] = { 0U, 104U, 304U };
	static const double speeds[4] = { 30.0, 62.0, 250.0, 600.0 };
	struct edge_case middle;
	const struct edge_case *edge;
	unsigned scrolls;
	long long notches;
	unsigned quick;
	unsigned side;
	unsigned rest;

	test_edges_off = 1;
	for (side = 0U; side < 2U; side++) {
		edge = &edge_cases[side];

		/* Fingers 30 mm down the pad that move the same way are no edge's. */
		middle = *edge;
		middle.name = "middle";
		middle.start = 300;
		for (rest = 0U; rest < 3U; rest++) {
			for (quick = 0U; quick < 4U; quick++) {
				edge_swipe(&middle, speeds[quick], 0.0, rests[rest], 8U, 0);
				scrolls = test_scrolls;
				notches = test_notches_y;

				/* The same touch from the edge. */
				edge_swipe(edge, speeds[quick], 0.0, rests[rest], 8U, 0);
				check(test_begins == 0U && test_edges == 0U, "no edges: no gesture and no edge told", (double)test_begins);
				check(test_scrolls == scrolls && test_notches_y == notches, "no edges: the scroll of the middle", (double)test_scrolls);
			}
		}
	}
	test_edges_off = 0;
}

/* A touch once decided stays so, and what counts is where and how the fingers landed. */
static void
test_edge_stays(void)
{
	unsigned step;

	/* A scroll that begins at the edge, stops there for a second and goes on: a scroll to its end. */
	begin(1);
	finger_down(0, 400, 0);
	finger_down(1, 500, 0);
	report();
	for (step = 0U; step < 3U; step++)
		move_both(0, 20);
	test_now += 1000U;
	for (step = 0U; step < 40U; step++)
		move_both(0, 2);
	lift_two();
	check(test_begins == 0U && test_scrolls > 30U, "a scroll that stops: the scroll", (double)test_scrolls);

	/* A scroll that comes to the bottom edge from above, stops there for a second and turns up. */
	begin(1);
	finger_down(0, 400, 300);
	finger_down(1, 500, 300);
	report();
	for (step = 0U; step < 15U; step++)
		move_both(0, 20);
	test_now += 1000U;
	for (step = 0U; step < 10U; step++)
		move_both(0, -20);
	lift_two();
	check(test_begins == 0U && test_edges == 0U && test_scrolls >= 24U, "into the edge from elsewhere: the scroll", (double)test_scrolls);

	/* Fingers that shake a millimetre while they rest, then swipe; the pad reports nothing between. */
	begin(1);
	finger_down(0, 400, 600);
	finger_down(1, 500, 600);
	report();
	move_both(6, 0);
	move_both(0, -8);
	test_now += 600U;
	for (step = 0U; step < 5U; step++)
		move_both(0, -20);
	lift_two();
	check(test_begins == 1U && test_gesture == KWL_TOUCHPAD_GESTURE_BOTTOM2 && test_scrolls == 0U, "a shaking rest: the gesture", (double)test_scrolls);

	/* The rest is counted from the second finger: the first one alone for 0.4 s, both for 0.1 s. */
	begin(1);
	finger_down(0, 400, 600);
	report();
	test_now += 400U;
	finger_down(1, 500, 600);
	report();
	test_now += 100U;
	for (step = 0U; step < 5U; step++)
		move_both(0, -20);
	lift_two();
	check(test_begins == 0U && test_scrolls == 4U && test_notches_y == 4, "rested since the second finger", (double)test_scrolls);

	/* A rest and then along the edge: a scroll. */
	begin(1);
	finger_down(0, 400, 0);
	finger_down(1, 500, 0);
	report();
	test_now += 600U;
	for (step = 0U; step < 5U; step++)
		move_both(20, 0);
	lift_two();
	check(test_begins == 0U && test_scrolls > 0U, "rested, then along the edge: a scroll", (double)test_scrolls);
	check(test_fixed_y == 0, "along the edge only", (double)test_fixed_y);
}

/* How far in from the edge two fingers land (tenths of a millimetre), and whether they are at it. */
struct edge_place {
	const char *name;
	int32_t first;
	int32_t second;
	int at_edge;
};

/* Both fingers within 10 mm of the edge, or one within 6 mm, are at it. */
static const struct edge_place edge_places[8] = {
	{ "both 1 mm in", 10, 10, 1 },
	{ "3 and 5 mm in", 31, 50, 1 },
	{ "both 9 mm in", 90, 90, 1 },
	{ "both 10 mm in", 100, 100, 1 },
	{ "5 and 20 mm in", 50, 200, 1 },
	{ "9 and 12 mm in", 90, 120, 0 },
	{ "both 11 mm in", 110, 110, 0 },
	{ "both 25 mm in", 250, 250, 0 }
};

/* One touch of two fingers landed at a place by an edge: they rest there for rest_ms, move 20 mm inward in ten reports and lift. */
static void
edge_place_touch(
	const struct edge_case *edge,
	const struct edge_place *place,
	unsigned rest_ms)
{
	unsigned step;

	begin(1);
	finger_down(0, 400, edge->start + edge->way * place->first);
	finger_down(1, 500, edge->start + edge->way * place->second);
	report();
	test_now += rest_ms;
	for (step = 0U; step < 10U; step++)
		move_both(0, edge->way * 20);
	lift_two();
}

/* Where the fingers landed says whether their rest makes the edge's swipe; without a rest they scroll by all their travel wherever they landed. */
static void
test_edge_places(void)
{
	const struct edge_place *place;
	const struct edge_case *edge;
	char name[128];
	unsigned index;
	unsigned side;

	for (side = 0U; side < 2U; side++) {
		edge = &edge_cases[side];
		for (index = 0U; index < 8U; index++) {
			place = &edge_places[index];

			/* After a rest of 0.6 s. */
			edge_place_touch(edge, place, 600U);
			snprintf(name, sizeof(name), "%s edge, %s, rested", edge->name, place->name);
			if (place->at_edge) {
				check(test_begins == 1U && test_gesture == edge->gesture, name, (double)test_gesture);
				check(test_scrolls == 0U, name, (double)test_scrolls);
			} else {
				check(test_begins == 0U, name, (double)test_gesture);
				check(test_notches_y * edge->way == -8, name, (double)test_notches_y);
			}

			/* At once. */
			edge_place_touch(edge, place, 0U);
			snprintf(name, sizeof(name), "%s edge, %s, at once", edge->name, place->name);
			check(test_begins == 0U, name, (double)test_gesture);
			check(test_notches_y * edge->way == -8, name, (double)test_notches_y);
		}
	}
}

/* While App Home shows a swipe down from the top edge without a rest is its swipe down, as from anywhere on the pad; one up scrolls. */
static void
test_edge_home(void)
{
	edge_swipe(&edge_cases[1], 250.0, 0.0, 600U, 8U, 1);
	check_edge(&edge_cases[1], "Home, rested", KWL_TOUCHPAD_GESTURE_TOP2);
	edge_swipe(&edge_cases[1], 250.0, 0.0, 0U, 8U, 1);
	check_edge(&edge_cases[1], "Home, at once", KWL_TOUCHPAD_GESTURE_DOWN2);
	edge_swipe(&edge_cases[0], 250.0, 0.0, 600U, 8U, 1);
	check_edge(&edge_cases[0], "Home, rested", KWL_TOUCHPAD_GESTURE_BOTTOM2);
	edge_swipe(&edge_cases[0], 250.0, 0.0, 0U, 8U, 1);
	check_edge(&edge_cases[0], "Home, at once", KWL_TOUCHPAD_GESTURE_NONE);
}

/* The left and the right edges' gestures are made at any speed and without a rest. */
static void
test_edge_sides(void)
{
	static const int32_t units[2] = { 3, 30 };
	unsigned index;
	unsigned step;

	for (index = 0U; index < 2U; index++) {
		begin(1);
		finger_down(0, 20, 300);
		finger_down(1, 30, 400);
		report();
		for (step = 0U; step < 20U; step++)
			move_both(units[index], 0);
		lift_two();
		check(test_begins == 1U && test_gesture == KWL_TOUCHPAD_GESTURE_LEFT2 && test_edges == 0U, "the left edge at any speed", (double)units[index]);
		begin(1);
		finger_down(0, 980, 300);
		finger_down(1, 970, 400);
		report();
		for (step = 0U; step < 20U; step++)
			move_both(-units[index], 0);
		lift_two();
		check(test_begins == 1U && test_gesture == KWL_TOUCHPAD_GESTURE_RIGHT2 && test_edges == 0U, "the right edge at any speed", (double)units[index]);
	}
}

/* Two palms that landed first_ms apart at a place by an edge, rested, and became fingers 2 mm further in, late_ms apart; then 20 mm inward and the lift. */
static void
palm_swipe(
	const struct edge_case *edge,
	int32_t in,
	unsigned first_ms,
	unsigned rest_ms,
	unsigned finger_ms,
	unsigned late_ms)
{
	int32_t place;
	unsigned step;

	/* The palms, which do nothing. */
	begin(1);
	place = edge->start + edge->way * in;
	palm_down(0, 400, place);
	report();
	test_now += first_ms;
	palm_down(1, 500, place);
	report();
	test_now += rest_ms;
	check(test_rests == 0U && test_motions == 0U && test_begins == 0U, "palms that rest do nothing", (double)test_motions);

	/* They become fingers and may rest on as such. */
	place += edge->way * 20;
	retool(0, 0, 400, place);
	report();
	test_now += late_ms;
	retool(1, 0, 500, place);
	report();
	test_now += finger_ms;
	for (step = 0U; step < 10U; step++)
		move_both(0, edge->way * 20);
	lift_two();
}

/* Palms' rest counts at the edges once they are fingers, and palms do nothing else. */
static void
test_palms(void)
{
	const struct edge_case *edge;
	unsigned side;
	unsigned step;

	for (side = 0U; side < 2U; side++) {
		edge = &edge_cases[side];

		/* Rested 0.6 s as palms; 0.1 s; 0.1 s as palms and 0.15 s as fingers. */
		palm_swipe(edge, 10, 0U, 600U, 0U, 0U);
		check_edge(edge, "palms for 0.6 s", edge->gesture);
		check(test_edge_rest >= 600U && test_edge_rest < 650U, "the rest told is the palms'", (double)test_edge_rest);
		palm_swipe(edge, 10, 0U, 100U, 0U, 0U);
		check_edge(edge, "palms for 0.1 s", KWL_TOUCHPAD_GESTURE_NONE);
		palm_swipe(edge, 10, 0U, 100U, 150U, 0U);
		check_edge(edge, "palms for 0.1 s and fingers for 0.15 s", edge->gesture);

		/* The rest is counted from the second palm, and one may become a finger later than the other. */
		palm_swipe(edge, 10, 400U, 100U, 0U, 0U);
		check_edge(edge, "the second palm for 0.1 s", KWL_TOUCHPAD_GESTURE_NONE);
		palm_swipe(edge, 10, 0U, 300U, 0U, 400U);
		check_edge(edge, "one a finger 0.4 s before the other", edge->gesture);

		/* One is a finger from the start and moves off while the other is still a palm. */
		begin(1);
		finger_down(0, 400, edge->start + edge->way * 35);
		palm_down(1, 500, edge->start + edge->way * 10);
		report();
		test_now += 700U;
		for (step = 0U; step < 2U; step++) {
			kwl_touchpad_event(&test_pad, 3U, 0x2fU, 0);
			test_y[0] += edge->way * 12;
			kwl_touchpad_event(&test_pad, 3U, 0x36U, test_y[0]);
			report();
		}
		retool(1, 0, 500, edge->start + edge->way * 36);
		report();
		for (step = 0U; step < 10U; step++)
			move_both(0, edge->way * 20);
		lift_two();
		check(test_begins == 1U && test_gesture == edge->gesture && test_scrolls == 0U, "a finger and a palm that follows: the gesture", (double)test_begins);

		/* Palms that came far from where they became fingers did not rest there. */
		begin(1);
		palm_down(0, 400, edge->start + edge->way * 200);
		palm_down(1, 500, edge->start + edge->way * 200);
		report();
		test_now += 700U;
		retool(0, 0, 400, edge->start + edge->way * 30);
		retool(1, 0, 500, edge->start + edge->way * 30);
		report();
		for (step = 0U; step < 10U; step++)
			move_both(0, edge->way * 20);
		lift_two();
		check(test_begins == 0U && test_scrolls > 0U, "palms from elsewhere: a scroll", (double)test_begins);
	}

	/* A palm that moves and lifts does nothing at all. */
	begin(1);
	palm_down(0, 400, 20);
	report();
	retool(0, 2, 450, 300);
	report();
	finger_up(0);
	report();
	check(test_motions == 0U && test_buttons == 0U && test_scrolls == 0U && test_rests == 0U && test_ends == 0U, "a palm alone", (double)test_motions);

	/* A finger beside a resting palm moves the pointer, and its tap is one finger's. */
	begin(1);
	palm_down(0, 100, 20);
	report();
	finger_down(1, 500, 300);
	kwl_touchpad_event(&test_pad, 3U, 0x37U, 0);
	report();
	for (step = 0U; step < 5U; step++) {
		kwl_touchpad_event(&test_pad, 3U, 0x35U, 520 + (int32_t)step * 20);
		report();
	}
	finger_up(1);
	report();
	check(test_motions == 5U && test_scrolls == 0U && test_rests == 0U && test_buttons == 0U, "a finger beside a palm moves the pointer", (double)test_motions);
	test_now += 1000U;
	finger_down(1, 500, 300);
	report();
	finger_up(1);
	report();
	check(test_buttons == 2U && test_button == KWL_TOUCHPAD_BUTTON_LEFT, "and taps as one finger", (double)test_button);

	/* The slot keeps its tool for the next contact, as evdev tells only changes. */
	finger_up(0);
	report();
	counts_clear();
	finger_down(0, 300, 300);
	report();
	finger_up(0);
	report();
	check(test_buttons == 0U, "the next contact of a palm's slot is a palm until told", (double)test_buttons);
}

/* Ends a report in which the pad is pressed or let go. */
static void
press(
	int down)
{
	kwl_touchpad_event(&test_pad, 1U, 0x110U, down);
	report();
}

/* A palm that becomes a finger starts where it is: the pointer stays, nothing clicks, and only its motion from there counts. */
static void
test_palm_turns(void)
{
	unsigned step;

	/* Alone, 30 mm from where it came; then 1 mm of motion, one report. */
	begin(1);
	palm_down(0, 100, 20);
	report();
	test_now += 600U;
	retool(0, 0, 300, 300);
	report();
	check(test_motions == 0U && test_buttons == 0U, "a palm that becomes a finger moves no pointer", (double)test_motions);
	kwl_touchpad_event(&test_pad, 3U, 0x35U, 310);
	report();
	check(test_motions == 1U, "its own motion does", (double)test_motions);
	check(test_motion_x > 0 && test_motion_x <= 20 && test_motion_y == 0, "by no more than it moved", (double)test_motion_x);

	/* Beside a finger that rests: neither the pointer nor the page moves. */
	begin(1);
	palm_down(0, 100, 20);
	finger_down(1, 500, 300);
	kwl_touchpad_event(&test_pad, 3U, 0x37U, 0);
	report();
	test_now += 600U;
	retool(0, 0, 300, 400);
	report();
	check(test_motions == 0U && test_scrolls == 0U && test_buttons == 0U, "a palm that becomes the second finger moves nothing", (double)test_motions);

	/* Back and forth in one place: still nothing. */
	for (step = 0U; step < 6U; step++) {
		retool(0, step % 2U == 0U ? 2 : 0, 300, 400);
		report();
	}
	check(test_motions == 0U && test_scrolls == 0U && test_buttons == 0U, "a contact that turns to and fro moves nothing", (double)test_motions);

	/* A palm that lay for 0.6 s and lifts as a finger soon after is no tap; near and far from where it came. */
	for (step = 0U; step < 2U; step++) {
		begin(1);
		palm_down(0, 400, 20);
		report();
		test_now += 600U;
		retool(0, 0, 400, 20 + (int32_t)step * 200);
		report();
		test_now += 40U;
		finger_up(0);
		report();
		check(test_buttons == 0U && test_motions == 0U, "a palm that lifts as a finger clicks nothing", (double)test_buttons);
	}

	/* Two of them are no right click. */
	begin(1);
	palm_down(0, 400, 20);
	palm_down(1, 500, 20);
	report();
	test_now += 600U;
	retool(0, 0, 400, 20);
	retool(1, 0, 500, 20);
	report();
	finger_up(0);
	finger_up(1);
	report();
	check(test_buttons == 0U, "nor do two", (double)test_buttons);

	/* A whole touch as short as a tap is one, though it began as a palm. */
	begin(1);
	palm_down(0, 400, 300);
	report();
	retool(0, 0, 400, 300);
	report();
	finger_up(0);
	report();
	check(test_buttons == 2U && test_button == KWL_TOUCHPAD_BUTTON_LEFT, "a tap that began as a palm clicks", (double)test_buttons);

	/* A palm from before a tap that becomes a finger right after it drags nothing. */
	begin(1);
	palm_down(0, 100, 300);
	report();
	test_now += 600U;
	finger_down(1, 500, 300);
	kwl_touchpad_event(&test_pad, 3U, 0x37U, 0);
	report();
	finger_up(1);
	report();
	check(test_buttons == 2U, "the tap beside a palm", (double)test_buttons);
	retool(0, 0, 100, 300);
	report();
	for (step = 1U; step < 5U; step++) {
		kwl_touchpad_event(&test_pad, 3U, 0x35U, 100 + (int32_t)step * 20);
		report();
	}
	finger_up(0);
	report();
	check(test_buttons == 2U, "the palm after the tap is no drag", (double)test_buttons);
	check(test_motions == 4U, "it moves the pointer", (double)test_motions);

	/* Pressing the pad with a finger beside a palm is the left button. */
	begin(1);
	palm_down(0, 100, 300);
	finger_down(1, 500, 300);
	kwl_touchpad_event(&test_pad, 3U, 0x37U, 0);
	report();
	press(1);
	check(test_buttons == 1U && test_button == KWL_TOUCHPAD_BUTTON_LEFT, "a press beside a palm is the left button", (double)test_button);
	press(0);
}

/* One touch of two fingers: where they land, how long they rest, and their way in ten reports. */
struct beside_case {
	const char *name;
	int32_t x;
	int32_t y;
	unsigned rest_ms;
	int32_t dx;
	int32_t dy;
	uint32_t gesture;
};

/* The left, the right and the bottom edges, and scrolls. */
static const struct beside_case beside_cases[6] = {
	{ "the left edge", 10, 300, 0U, 20, 0, KWL_TOUCHPAD_GESTURE_LEFT2 },
	{ "the right edge", 990, 300, 0U, -20, 0, KWL_TOUCHPAD_GESTURE_RIGHT2 },
	{ "the bottom edge, rested", 400, 600, 600U, 0, -20, KWL_TOUCHPAD_GESTURE_BOTTOM2 },
	{ "the bottom edge, at once", 400, 600, 0U, 0, -20, KWL_TOUCHPAD_GESTURE_NONE },
	{ "a scroll down", 400, 200, 0U, 0, 20, KWL_TOUCHPAD_GESTURE_NONE },
	{ "a scroll across", 400, 200, 0U, 20, 0, KWL_TOUCHPAD_GESTURE_NONE }
};

/* Edges and scrolls are the same with a palm resting beside the fingers as without one. */
static void
test_beside_palm(void)
{
	const struct beside_case *one;
	long long fixed_x;
	long long fixed_y;
	unsigned scrolls;
	unsigned index;
	unsigned palm;
	unsigned step;

	for (index = 0U; index < 6U; index++) {
		one = &beside_cases[index];
		fixed_x = 0;
		fixed_y = 0;
		scrolls = 0U;
		for (palm = 0U; palm < 2U; palm++) {
			/* The palm first, then the touch. */
			begin(1);
			if (palm != 0U) {
				palm_down(2, 700, 20);
				report();
				test_now += 300U;
			}
			finger_down(0, one->x, one->y);
			kwl_touchpad_event(&test_pad, 3U, 0x37U, 0);
			finger_down(1, one->x, one->y - 100);
			kwl_touchpad_event(&test_pad, 3U, 0x37U, 0);
			report();
			test_now += one->rest_ms;
			for (step = 0U; step < 10U; step++)
				move_both(one->dx, one->dy);
			lift_two();

			/* What it is, and that the palm changed nothing. */
			check(test_gesture == one->gesture && test_motions == 0U && test_buttons == 0U, one->name, (double)test_gesture);
			if (one->gesture == KWL_TOUCHPAD_GESTURE_NONE)
				check(test_scrolls > 0U, one->name, (double)test_scrolls);
			if (palm != 0U)
				check(test_scrolls == scrolls && test_fixed_x == fixed_x && test_fixed_y == fixed_y, one->name, (double)test_scrolls);
			scrolls = test_scrolls;
			fixed_x = test_fixed_x;
			fixed_y = test_fixed_y;
		}
	}
}

int
main(void)
{
	test_curve();
	test_speeds();
	test_scroll_speed();
	test_diagonal();
	test_afresh();
	test_held_back();
	test_rest();
	test_seat();
	test_edge_rests();
	test_edge_least_rest();
	test_edge_stays();
	test_edge_places();
	test_edge_home();
	test_edge_sides();
	test_palms();
	test_palm_turns();
	test_beside_palm();
	test_edges_none();

	/* The result. */
	printf("wayland-pad-scroll: %u checks, %u failures\n", test_checks, test_failures);
	return test_failures != 0U;
}
