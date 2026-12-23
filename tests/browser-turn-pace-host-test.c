/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of the time between the steps of the animations that only
 * turn (userland/desktop/libbrowser/css/turn-pace.c).  The expected times are
 * worked out from the rule (an update may take a quarter of the time between
 * two steps, which is one, two or three frames of 60 Hz or 80 ms), not read
 * from the code's output.
 */

#include "css/turn-pace.h"

#include <math.h>
#include <stdio.h>

/* A time may differ from the expected one by this much (seconds). */
#define SLACK 1e-9

/* The milliseconds from a step of every frame to when the next one is due: at the next chance, however soon. */
#define EVERY 0.1

/* The checks that failed so far. */
static int failures;

static void check_step(const struct css_turn_pace *pace, double expected, const char *what);
static double feed(struct css_turn_pace *pace, double now, double cost, int count);
static double feed_shared(struct css_turn_pace *pace, double now, double cost, double seconds);
static void test_start(void);
static void test_machines(void);
static void test_outliers(void);
static void test_margin(void);
static void test_slowed(void);
static void test_grid(void);
static int steps_at(double rate, double uneven);
static void test_displays(void);
static void run_chances(struct css_turn_pace *pace, const double *times, int count, double cost, double seconds);
static void test_chances(void);
static void test_rate(void);
static void test_over(void);
static void test_to_and_fro(void);
static void test_shared_heavy(void);
static void test_shared_light(void);
static void test_hold(void);
static void test_late(void);
static void test_unsure(void);
static void test_due(void);

/*
 * Runs every check and prints PASS or FAIL.
 */
int
main(void)
{
	/* The checks, each with a pace of its own. */
	test_start();
	test_machines();
	test_outliers();
	test_margin();
	test_slowed();
	test_grid();
	test_displays();
	test_chances();
	test_rate();
	test_over();
	test_to_and_fro();
	test_shared_heavy();
	test_shared_light();
	test_hold();
	test_late();
	test_unsure();
	test_due();

	/* Tells how many failed. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("PASS\n");
	return 0;
}

/* Checks the time from a step taken when it was due to the next one, in milliseconds. */
static void
check_step(
	const struct css_turn_pace *pace,
	double expected,
	const char *what)
{
	struct css_turn_pace looked;
	double next;

	/* A step at 100 s, on time, of a copy (the pace itself takes none). */
	looked = *pace;
	next = css_turn_pace_next(&looked, 100.0, 100.0, 1);
	if (fabs((next - 100.0) * 1000.0 - expected) > SLACK * 1000.0) {
		printf("%s: the next step after %.3f ms, not %.3f\n", what, (next - 100.0) * 1000.0, expected);
		failures++;
	}
}

/* Notes count updates of a cost (milliseconds), a tenth of a second apart from now; gives the time after them. */
static double
feed(
	struct css_turn_pace *pace,
	double now,
	double cost,
	int count)
{
	int index;

	/* Each update. */
	for (index = 0; index < count; index++) {
		css_turn_pace_note(pace, now, cost / 1000.0, 1);
		now += 0.1;
	}

	return now;
}

/* Notes updates that had other work in them, of a cost (milliseconds), 20 ms apart for some seconds from now; gives the time after them. */
static double
feed_shared(
	struct css_turn_pace *pace,
	double now,
	double cost,
	double seconds)
{
	double end;

	/* Each update. */
	end = now + seconds;
	while (now < end) {
		css_turn_pace_note(pace, now, cost / 1000.0, 0);
		now += 0.02;
	}

	return now;
}

/* A pace starts at 80 ms, and stays there until enough updates were seen. */
static void
test_start(void)
{
	struct css_turn_pace pace;

	css_turn_pace_start(&pace);
	check_step(&pace, 80.0, "start");
	(void)feed(&pace, 1.0, 1.0, CSS_TURN_COSTS - 1);
	check_step(&pace, 80.0, "too few updates");
}

/* The time each machine comes to. */
static void
test_machines(void)
{
	static const struct {
		double cost;
		double step;
		int every;
	} machines[] = {
		/* Every frame. */
		{ 1.0, EVERY, 1 },
		{ 4.1, EVERY, 1 },
		/* Two frames. */
		{ 4.3, 100.0 / 3.0, 0 },
		{ 7.4, 100.0 / 3.0, 0 },
		/* Three frames. */
		{ 8.5, 50.0, 0 },
		{ 12.4, 50.0, 0 },
		/* The longest. */
		{ 12.6, 80.0, 0 },
		{ 20.0, 80.0, 0 },
		{ 48.0, 80.0, 0 },
		{ 500.0, 80.0, 0 }
	};
	struct css_turn_pace pace;
	size_t index;
	int every;

	/* Each machine's updates, for a while. */
	for (index = 0; index < sizeof(machines) / sizeof(machines[0]); index++) {
		css_turn_pace_start(&pace);
		(void)feed(&pace, 1.0, machines[index].cost, 40);
		check_step(&pace, machines[index].step, "machine");
		every = css_turn_pace_every_frame(&pace);
		if (every != machines[index].every) {
			printf("machine of %.1f ms: every frame %d\n", machines[index].cost, every);
			failures++;
		}
	}
}

/* One or two updates that stand out change nothing, on a fast machine and on a slow one. */
static void
test_outliers(void)
{
	struct css_turn_pace pace;
	double now;
	int round;

	/* A fast machine with a long update now and then. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 7.4, 10);
	for (round = 0; round < 20; round++) {
		now = feed(&pace, now, 200.0, 1);
		check_step(&pace, 100.0 / 3.0, "a long update");
		now = feed(&pace, now, 7.4, 4);
		check_step(&pace, 100.0 / 3.0, "after a long update");
	}

	/* Two in a row. */
	now = feed(&pace, now, 200.0, 2);
	check_step(&pace, 100.0 / 3.0, "two long updates");

	/* A slow machine with a short one now and then. */
	css_turn_pace_start(&pace);
	now = 1.0;
	for (round = 0; round < 20; round++) {
		now = feed(&pace, now, 1.0, 2);
		now = feed(&pace, now, 48.0, 3);
		check_step(&pace, 80.0, "short updates of a slow machine");
	}
}

/* A cost that wavers about the most a time takes does not move it to and fro. */
static void
test_margin(void)
{
	struct css_turn_pace pace;
	double now;
	int round;
	int changes;
	int level;

	/* Taken at 8.2 ms (a quarter of 33.3 is 8.33), it stays up to 10 ms (three tenths). */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 8.2, 10);
	check_step(&pace, 100.0 / 3.0, "taken");
	changes = 0;
	for (round = 0; round < 100; round++) {
		level = pace.level;
		now = feed(&pace, now, round % 2 == 0 ? 8.1 : 9.9, 5);
		if (pace.level != level)
			changes++;
	}

	/* No change in the whole time. */
	if (changes != 0) {
		printf("margin: %d changes\n", changes);
		failures++;
	}

	/* Past the margin it is given up, after a second. */
	(void)feed(&pace, now, 10.2, 15);
	check_step(&pace, 50.0, "given up");
}

/* A machine that becomes slow goes back to 80 ms, a time at each few updates, and to the short time only after a while. */
static void
test_slowed(void)
{
	struct css_turn_pace pace;
	double now;

	/* Fast, then slow: three of the last five updates tell it, then five at each time. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 2.0, 10);
	check_step(&pace, EVERY, "fast");
	now = feed(&pace, now, 48.0, 3);
	check_step(&pace, 100.0 / 3.0, "slowed once");
	now = feed(&pace, now, 48.0, CSS_TURN_COSTS);
	check_step(&pace, 50.0, "slowed twice");
	now = feed(&pace, now, 48.0, CSS_TURN_COSTS);
	check_step(&pace, 80.0, "slowed");

	/* Fast again: not for five seconds (an update each 0.1 s, the last slow one 0.1 s ago). */
	now = feed(&pace, now, 2.0, 40);
	check_step(&pace, 80.0, "held");
	now = feed(&pace, now, 2.0, 15);
	check_step(&pace, EVERY, "quick again");

	/* Three slow ones alone take one time away. */
	now = feed(&pace, now, 48.0, 3);
	(void)feed(&pace, now, 2.0, 40);
	check_step(&pace, 100.0 / 3.0, "a busy moment");
}

/* The steps of a rest follow the time they were due at, but for one that came too late or from no known time. */
static void
test_grid(void)
{
	struct css_turn_pace pace;
	double next;
	double step;

	/* Two frames. */
	step = 2.0 / 60.0;
	css_turn_pace_start(&pace);
	(void)feed(&pace, 1.0, 7.4, 10);

	/* A little late: as if it had come on time. */
	next = css_turn_pace_next(&pace, 100.0, 100.003, 1);
	if (fabs(next - (100.0 + step)) > SLACK) {
		printf("grid: %.6f\n", next);
		failures++;
	}

	/* Very late: anew. */
	next = css_turn_pace_next(&pace, 100.0, 100.4, 1);
	if (fabs(next - (100.4 + step)) > SLACK) {
		printf("grid, late: %.6f\n", next);
		failures++;
	}

	/* The longest time is counted from the step that came. */
	css_turn_pace_start(&pace);
	next = css_turn_pace_next(&pace, 100.0, 100.003, 1);
	if (fabs(next - 100.083) > SLACK) {
		printf("grid, longest: %.6f\n", next);
		failures++;
	}
}

/* Counts the steps of ten seconds of a fast machine's frames, on a display of a rate whose frames come early and late in turn. */
static int
steps_at(
	double rate,
	double uneven)
{
	struct css_turn_pace pace;
	double due;
	double now;
	int frame;
	int steps;

	/* A pace at every frame. */
	css_turn_pace_start(&pace);
	(void)feed(&pace, 1.0, 1.0, 10);

	/* Each frame takes a step when one is due. */
	due = 100.0;
	steps = 0;
	for (frame = 0; frame < (int)(rate * 10.0); frame++) {
		now = 100.0 + frame / rate;
		if (frame % 2 != 0)
			now += uneven;
		if (now < due)
			continue;
		due = css_turn_pace_next(&pace, due, now, 1);
		steps++;
	}

	return steps;
}

/* A pace of every frame takes each frame of a display, however uneven: one passed over would not be presented, nor bring the next. */
static void
test_displays(void)
{
	static const struct {
		double rate;
		double uneven;
		int least;
		int most;
	} displays[] = {
		{ 37.0, 0.0, 369, 370 },
		{ 37.0, -0.018, 369, 370 },
		{ 60.0, 0.0, 599, 600 },
		{ 60.0, 0.006, 599, 600 },
		{ 60.0, -0.006, 599, 600 },
		{ 60.0, -0.016, 599, 600 },
		{ 120.0, 0.0, 1199, 1200 },
		{ 144.0, 0.0, 1439, 1440 }
	};
	size_t index;
	int steps;

	/* Each display. */
	for (index = 0; index < sizeof(displays) / sizeof(displays[0]); index++) {
		steps = steps_at(displays[index].rate, displays[index].uneven);
		if (steps < displays[index].least || steps > displays[index].most) {
			printf("display of %.0f Hz, uneven by %.3f: %d steps\n", displays[index].rate, displays[index].uneven, steps);
			failures++;
		}
	}
}

/* Runs a pace for some seconds whose chances come after the times given (milliseconds), one after the other and over again: a step is taken when one is due, and its update takes a cost (milliseconds). */
static void
run_chances(
	struct css_turn_pace *pace,
	const double *times,
	int count,
	double cost,
	double seconds)
{
	double due;
	double now;
	int due_now;
	int chance;

	/* Each chance. */
	due = 100.0;
	now = 100.0;
	for (chance = 0; now < 100.0 + seconds; chance++) {
		due_now = css_turn_pace_due(due, now);
		if (due_now) {
			due = css_turn_pace_next(pace, due, now, 1);
			css_turn_pace_note(pace, now, cost / 1000.0, 1);
		}
		now += times[chance % count] / 1000.0;
	}
}

/* The chances of a display of 60 Hz that waver keep a step at every frame, and those that really come late give it up. */
static void
test_chances(void)
{
	static const struct {
		const char *what;
		double times[6];
		int count;
		double expected;
	} rows[] = {
		/* A display of 60 Hz, as the compositor takes its frames. */
		{ "even", { 16.7 }, 1, EVERY },
		{ "a little uneven", { 12.0, 21.3, 17.0, 16.4 }, 4, EVERY },
		{ "early and late in turn", { 2.0, 31.3 }, 2, EVERY },
		{ "a frame lost now and then", { 16.7, 16.7, 33.4, 16.7, 16.7, 50.0 }, 6, EVERY },
		/* Two frames for each drawing, and more. */
		{ "a drawing of two frames", { 34.0 }, 1, 100.0 / 3.0 },
		{ "a drawing of 60 to 70 ms", { 60.0, 70.0 }, 2, 80.0 }
	};
	struct css_turn_pace pace;
	size_t index;

	/* Each from a pace at every frame, for four seconds (a pace given up is not tried again so soon). */
	for (index = 0; index < sizeof(rows) / sizeof(rows[0]); index++) {
		css_turn_pace_start(&pace);
		(void)feed(&pace, 1.0, 2.0, 10);
		run_chances(&pace, rows[index].times, rows[index].count, 2.0, 4.0);
		check_step(&pace, rows[index].expected, rows[index].what);
	}
}

/* An update may take a part of the time the display's frames have, not of a frame of 60 Hz: 3 ms are too dear at 120 Hz, and are not tried again. */
static void
test_rate(void)
{
	static const double fast[] = { 25.0 / 3.0 };
	static const double usual[] = { 50.0 / 3.0 };
	struct css_turn_pace pace;

	/* Two fifths of a frame, and a sixth. */
	css_turn_pace_start(&pace);
	(void)feed(&pace, 1.0, 1.0, 10);
	run_chances(&pace, fast, 1, 3.0, 60.0);
	check_step(&pace, 100.0 / 3.0, "3 ms at 120 Hz");
	css_turn_pace_start(&pace);
	(void)feed(&pace, 1.0, 1.0, 10);
	run_chances(&pace, fast, 1, 1.4, 60.0);
	check_step(&pace, EVERY, "1.4 ms at 120 Hz");

	/* The same cost at 60 Hz. */
	css_turn_pace_start(&pace);
	(void)feed(&pace, 1.0, 1.0, 10);
	run_chances(&pace, usual, 1, 3.0, 60.0);
	check_step(&pace, EVERY, "3 ms at 60 Hz");
}

/* A little too much for less than a second is borne, for longer it is not, and twice as much not at all; nor do the first quick chances of every frame count. */
static void
test_over(void)
{
	static const double usual[] = { 50.0 / 3.0 };
	static const double first[] = { 10.0, 9.0, 11.0, 8.0, 10.0, 15.0 };
	struct css_turn_pace pace;
	double now;
	int round;

	/* 6 ms of 16.7: nine tenths of a second at most, over and over. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 3.5, 10);
	for (round = 0; round < 20; round++) {
		now = feed(&pace, now, 6.0, 9);
		check_step(&pace, EVERY, "a little too much for a while");
		now = feed(&pace, now, 3.5, 5);
	}

	/* For longer. */
	(void)feed(&pace, now, 6.0, 14);
	check_step(&pace, 100.0 / 3.0, "a little too much for longer");

	/* 11 ms: three of the last five tell it. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 3.5, 10);
	(void)feed(&pace, now, 11.0, 3);
	check_step(&pace, 100.0 / 3.0, "twice too much");

	/* 4.8 ms are borne at 60 Hz, though the first chances come as fast as the compositor takes frames. */
	css_turn_pace_start(&pace);
	(void)feed(&pace, 1.0, 3.5, CSS_TURN_COSTS);
	run_chances(&pace, first, 6, 4.8, 0.06);
	run_chances(&pace, usual, 1, 4.8, 30.0);
	check_step(&pace, EVERY, "the first chances");
}

/* A page whose updates fit the longer time but never the shorter one goes to and fro ever more seldom: four times in the first minute, and at most once in one from the third on. */
static void
test_to_and_fro(void)
{
	struct css_turn_pace pace;
	double due;
	double now;
	double cost;
	int minute;
	int slowed[5];
	int level;

	/* Five minutes of a display of 60 Hz: 7 ms at every frame, 4 ms at every second one. */
	for (minute = 0; minute < 5; minute++)
		slowed[minute] = 0;
	css_turn_pace_start(&pace);
	due = 100.0;
	for (now = 100.0; now < 399.9; now += 1.0 / 60.0) {
		if (!css_turn_pace_due(due, now))
			continue;
		due = css_turn_pace_next(&pace, due, now, 1);
		level = pace.level;
		cost = 0.004;
		if (level == 0)
			cost = 0.007;
		css_turn_pace_note(&pace, now, cost, 1);
		if (pace.level > level)
			slowed[(int)((now - 100.0) / 60.0)]++;
	}

	/* The first minute, and the last three. */
	if (slowed[0] < 1 || slowed[0] > 4 || slowed[2] > 1 || slowed[3] > 1 || slowed[4] > 1) {
		printf("to and fro: slowed %d %d %d %d %d times a minute\n", slowed[0], slowed[1], slowed[2], slowed[3], slowed[4]);
		failures++;
	}
}

/* After a short time was learned, nothing but dear updates with other work in them bring it back to 80 ms, a time each second. */
static void
test_shared_heavy(void)
{
	struct css_turn_pace pace;
	double now;
	int index;

	/* A second takes one time away, and less than one none. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 2.0, 10);
	now = feed_shared(&pace, now, 30.0, 0.9);
	check_step(&pace, EVERY, "dear for less than a second");
	now = feed_shared(&pace, now, 30.0, 0.2);
	check_step(&pace, 100.0 / 3.0, "dear for a second");
	now = feed_shared(&pace, now, 30.0, 2.2);
	check_step(&pace, 80.0, "dear for three seconds");

	/* It stays there, and updates of the step alone bring the short time back without a hold. */
	now = feed_shared(&pace, now, 30.0, 5.0);
	check_step(&pace, 80.0, "dear on");
	now = feed_shared(&pace, now, 1.0, 5.0);
	check_step(&pace, 80.0, "cheap ones of other work tell of no shorter time");
	(void)feed(&pace, now, 2.0, CSS_TURN_COSTS);
	check_step(&pace, EVERY, "alone again");

	/* Dear ones with long times between them are no run. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 2.0, 10);
	now = feed_shared(&pace, now, 30.0, 0.8);
	(void)feed_shared(&pace, now + 10.0, 30.0, 0.8);
	check_step(&pace, EVERY, "dear, far apart");

	/* Ones so dear that each comes later than the last tells anything for are a run all the same. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 2.0, 10);
	for (index = 0; index < 8; index++) {
		now += 0.61;
		css_turn_pace_note(&pace, now, 0.6, 0);
	}

	/* Two of them take each of the three times away. */
	check_step(&pace, 80.0, "updates of 600 ms");
}

/* After a short time was learned, updates with other work in them that fit it keep it, dear ones among them or not. */
static void
test_shared_light(void)
{
	struct css_turn_pace pace;
	double now;
	int round;

	/* Three tenths of 16.7 ms is 5 ms. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 2.0, 10);
	now = feed_shared(&pace, now, 4.9, 60.0);
	check_step(&pace, EVERY, "cheap for a minute");

	/* A cheap one at each half a second. */
	for (round = 0; round < 60; round++) {
		now = feed_shared(&pace, now, 30.0, 0.5);
		now = feed_shared(&pace, now, 3.0, 0.02);
	}

	check_step(&pace, EVERY, "cheap ones among dear ones");
}

/* A load that comes and goes moves the pace less and less often. */
static void
test_hold(void)
{
	struct css_turn_pace pace;
	double now;
	int changes;
	int level;
	int step;

	/* Five minutes of 3 ms with a second of 12 ms at each 6.5 seconds, an update at each 50 ms. */
	css_turn_pace_start(&pace);
	changes = 0;
	for (step = 0; step < 6000; step++) {
		now = 1.0 + step * 0.05;
		level = pace.level;
		css_turn_pace_note(&pace, now, step % 130 < 20 ? 0.012 : 0.003, 1);
		if (step >= 3600 && pace.level != level)
			changes++;
	}

	/* The hold is a minute by the third minute: at most three rounds of a quickening and its two or three slowings in the last two. */
	if (changes > 12) {
		printf("hold: %d changes in two minutes\n", changes);
		failures++;
	}
}

/* Steps that come a frame or more after their time, one after the other, slow the pace however cheap the updates are. */
static void
test_late(void)
{
	struct css_turn_pace pace;
	double due;
	double now;
	int step;

	/* A drawing of 60 ms: no frame comes sooner, and each update takes 2 ms. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 2.0, 10);
	due = now;
	for (step = 0; step < 40; step++) {
		due = css_turn_pace_next(&pace, due, now, 1);
		css_turn_pace_note(&pace, now, 0.002, 1);
		now += 0.06;
		if (now < due)
			now = due;
	}

	/* It falls behind the steps of 50 ms too. */
	check_step(&pace, 80.0, "a slow drawing");

	/* One late step changes nothing. */
	css_turn_pace_start(&pace);
	now = feed(&pace, 1.0, 2.0, 10);
	due = css_turn_pace_next(&pace, now, now + 0.2, 1);
	css_turn_pace_note(&pace, now + 0.2, 0.002, 1);
	(void)css_turn_pace_next(&pace, due, due, 1);
	(void)feed(&pace, now + 0.3, 2.0, 10);
	check_step(&pace, EVERY, "one late step");
}

/* Nothing known to be in sight takes the longest time on any machine. */
static void
test_unsure(void)
{
	struct css_turn_pace pace;
	double next;

	css_turn_pace_start(&pace);
	(void)feed(&pace, 1.0, 2.0, 10);
	next = css_turn_pace_next(&pace, 100.0, 100.0, 0);
	if (fabs(next - 100.08) > SLACK) {
		printf("unsure: %.6f\n", next);
		failures++;
	}
}

/* A step is due at its time, and at once when a clock set back left it far ahead. */
static void
test_due(void)
{
	/* Before, at, and far before its time. */
	if (css_turn_pace_due(100.0, 99.93) != 0 || css_turn_pace_due(100.0, 100.0) != 1 || css_turn_pace_due(100.0, 40.0) != 1) {
		printf("due\n");
		failures++;
	}
}
