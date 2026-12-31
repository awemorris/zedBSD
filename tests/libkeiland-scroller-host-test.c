/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of libkeiland's scroller (scroll.c and scroll-pad.c, and
 * the scroll of ui/scroll.c over them).
 *
 * A touch screen's fling is checked against the numbers of its model (the
 * speed keeps 0.998 of itself each millisecond, worked out in steps of 1/60 s,
 * and ends at 10 px/s; past an end a spring of rate 10 on the distance that
 * shows): the distances after a release at several speeds, the same whatever
 * the steps' spacing, the ends, the pulls past them, a fling that catches one,
 * and the same with every length multiplied at a scale of 1.5.
 *
 * A touch pad's momentum is checked against the numbers of its model (the
 * finger's speed falls by 0.975 every 8 ms, faster below 15.9 mm/s, worked
 * out in steps of 1/60 s, and the
 * gain curve makes the screen's speed of it): the distances after a lift at
 * several speeds, the same whatever the steps' spacing, the rubber band and
 * the rebound past an end, the fingers that stop a flight, the throwing
 * rules, the scale, and the content that stays under a finger that trembles.
 *
 * Built and run by tests/libkeiland-scroller-host-test.sh.
 */

#include <keiland/keiland.h>

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* The time each scenario begins at (us). */
#define START		1000000000U

/* The content and the viewport of a touch pad's scenarios, and where they begin. */
#define PAD_END		100000.0
#define PAD_VIEW	800.0
#define PAD_FROM	50000.0

/* How far behind a finger on the screen the content stays (px). */
#define TOUCH_STILL	1.5

/* The speeds of the table of a touch pad's distances, and the times after the lift. */
#define PAD_SPEEDS	6U
#define PAD_TIMES	7U

/* The checks that failed. */
static int failures;

/* One cadence of frames. */
struct cadence {
	const unsigned *gaps;
	unsigned count;
};

static void check(int condition, const char *what, double got, double wanted);
static struct kl_scroller *scroller_make(double factor);
static double position_at(struct kl_scroller *scroller, uint64_t now_us);
static struct kl_scroller *pad_start(double factor, double end, double from);
static uint64_t pad_move(struct kl_scroller *scroller, double factor, double speed, uint64_t from);
static double step_to(struct kl_scroller *scroller, const struct cadence *cadence, uint64_t *at, unsigned *frame, uint64_t until);
static void pad_table(double factor);
static void pad_stop(void);
static void pad_throwing(void);
static void pad_rubber(void);
static void pad_inwards(void);
static void pad_end(void);
static void pad_bounds(void);
static void pad_scale(void);
static struct kl_scroller *touch_start(double factor, double max_x, double max_y, double x, double y);
static uint64_t touch_throw(struct kl_scroller *scroller, double vx, double vy, uint64_t from);
static void touch_table(double factor);
static void touch_into_end(double factor);
static void touch_pulled(double factor);
static void touch_again(double factor);
static void touch_diagonal(double factor);
static void touch_slow(void);
static void touch_drag(void);
static void touch_rest(double factor);
static void touch_bounds(void);

/* The speeds a touch pad's fingers are lifted at (px/s). */
static const double pad_speeds[PAD_SPEEDS] = { 100.0, 330.0, 1000.0, 3000.0, 6000.0, 14000.0 };

/* The times after the lift (ms). */
static const unsigned pad_times[PAD_TIMES] = { 16U, 50U, 100U, 200U, 400U, 800U, 2500U };

/* The distances gone by those times (px), one row a speed. */
static const double pad_distances[PAD_SPEEDS][PAD_TIMES] = {
	{ 1.6, 4.8, 9.1, 15.4, 19.1, 19.1, 19.1 },
	{ 5.2, 16.1, 31.4, 55.8, 80.4, 88.5, 88.5 },
	{ 15.9, 50.1, 99.2, 177.3, 251.2, 288.1, 288.9 },
	{ 47.8, 152.3, 300.2, 534.6, 753.7, 856.7, 867.0 },
	{ 94.3, 290.4, 556.2, 976.4, 1416.3, 1620.0, 1645.8 },
	{ 214.3, 623.6, 1130.9, 1932.6, 3014.3, 3674.0, 3762.8 }
};

/* The spacings of the frames that step a flight (ms), each list taken round. */
static const unsigned frames_eight[] = { 8U };
static const unsigned frames_sixteen[] = { 16U };
static const unsigned frames_thirty[] = { 33U };
static const unsigned frames_uneven[] = { 5U, 21U, 9U, 40U };

/* The cadences every flight is stepped at. */
static const struct cadence cadences[] = {
	{ frames_eight, 1U },
	{ frames_sixteen, 1U },
	{ frames_thirty, 1U },
	{ frames_uneven, 4U }
};

#define CADENCES	(sizeof(cadences) / sizeof(cadences[0]))

/* Gives the position down the content at a time. */
static double
position_at(
	struct kl_scroller *scroller,
	uint64_t now_us)
{
	double x;
	double y;

	x = 0.0;
	y = 0.0;
	(void)kl_scroller_step(scroller, now_us, &x, &y);
	return y;
}

/* A scroller over 0..end down with a viewport of 800, at a place, all in units of the factor. */
static struct kl_scroller *
pad_start(
	double factor,
	double end,
	double from)
{
	struct kl_scroller *scroller;

	scroller = scroller_make(factor);
	(void)kl_scroller_set_bounds(scroller, 0.0, 0.0, 0.0, end * factor, 400.0 * factor, PAD_VIEW * factor);
	kl_scroller_set_position(scroller, 0.0, from * factor);
	return scroller;
}

/*
 * Moves a touch pad's fingers down the content at a speed for ten reports,
 * 8 ms apart, from a time; gives the time of the last.
 */
static uint64_t
pad_move(
	struct kl_scroller *scroller,
	double factor,
	double speed,
	uint64_t from)
{
	uint64_t time;
	unsigned index;

	time = from;
	for (index = 0U; index < 10U; index++) {
		time = from + index * 8000U;
		(void)kl_scroller_axis(scroller, 0.0, speed * factor * 0.008, time, time);
	}
	return time;
}

/* Steps a scroller from a time on at a cadence up to the time asked for, and gives the position there. */
static double
step_to(
	struct kl_scroller *scroller,
	const struct cadence *cadence,
	uint64_t *at,
	unsigned *frame,
	uint64_t until)
{
	while (*at + cadence->gaps[*frame % cadence->count] * 1000U < until) {
		*at += cadence->gaps[*frame % cadence->count] * 1000U;
		(*frame)++;
		(void)position_at(scroller, *at);
	}
	return position_at(scroller, until);
}

/* The speeds of the table of a touch screen's distances (px/s), the times after the release and the ends (s). */
#define TOUCH_SPEEDS	6U
#define TOUCH_TIMES	8U

static const double touch_speeds[TOUCH_SPEEDS] = { 120.0, 300.0, 1000.0, 2000.0, 4000.0, 8000.0 };

static const unsigned touch_times[TOUCH_TIMES] = { 16U, 50U, 100U, 200U, 400U, 800U, 1600U, 5000U };

/* The distances gone by those times (px), one row a speed. */
static const double touch_distances[TOUCH_SPEEDS][TOUCH_TIMES] = {
	{ 1.9, 5.7, 10.9, 19.8, 33.0, 47.9, 55.0, 55.0 },
	{ 4.7, 14.3, 27.2, 49.4, 82.6, 119.6, 143.8, 144.9 },
	{ 15.7, 47.6, 90.6, 164.8, 275.2, 398.8, 479.2, 494.7 },
	{ 31.5, 95.2, 181.3, 329.6, 550.5, 797.6, 958.4, 994.0 },
	{ 62.9, 190.3, 362.5, 659.2, 1101.0, 1595.3, 1916.8, 1993.1 },
	{ 125.9, 380.6, 725.0, 1318.5, 2201.9, 3190.5, 3833.6, 3991.1 }
};

/* When each fling ends (s): the step at which the speed is down to 10 px/s. */
static const double touch_ends[TOUCH_SPEEDS] = { 1.250, 1.700, 2.317, 2.650, 3.000, 3.350 };

/* A scroller over 0..max_x by 0..max_y with a 400 by 800 viewport, at (x, y), all in units of the factor. */
static struct kl_scroller *
touch_start(
	double factor,
	double max_x,
	double max_y,
	double x,
	double y)
{
	struct kl_scroller *scroller;

	scroller = scroller_make(factor);
	(void)kl_scroller_set_bounds(scroller, 0.0, max_x * factor, 0.0, max_y * factor, 400.0 * factor, 800.0 * factor);
	kl_scroller_set_position(scroller, x * factor, y * factor);
	return scroller;
}

/* Presses at a time and releases 100 ms later with a velocity of the finger; gives the time of the release. */
static uint64_t
touch_throw(
	struct kl_scroller *scroller,
	double vx,
	double vy,
	uint64_t from)
{
	(void)kl_scroller_press(scroller, from);
	(void)kl_scroller_release(scroller, from + 100000U, vx, vy);
	return from + 100000U;
}

/* The table of distances and the ends, at each cadence, in units of a factor. */
static void
touch_table(
	double factor)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	uint64_t at;
	unsigned frame;
	unsigned speed;
	unsigned cadence;
	unsigned time;
	double gone;
	double first[TOUCH_TIMES];
	double difference;
	double x;
	double y;
	int moving;

	for (speed = 0U; speed < TOUCH_SPEEDS; speed++) {
		for (cadence = 0U; cadence < CADENCES; cadence++) {
			scroller = touch_start(factor, 0.0, PAD_END, 0.0, PAD_FROM);
			lift = touch_throw(scroller, 0.0, -touch_speeds[speed] * factor, START);
			at = lift;
			frame = 0U;
			for (time = 0U; time < TOUCH_TIMES; time++) {
				gone = step_to(scroller, &cadences[cadence], &at, &frame, lift + touch_times[time] * 1000U) - PAD_FROM * factor;
				difference = fabs(gone - touch_distances[speed][time] * factor);
				check(difference <= 0.05 * factor, "touch: distance", gone, touch_distances[speed][time] * factor);

				/* The same place at the same time, however the frames fell. */
				if (cadence == 0U)
					first[time] = gone;
				difference = fabs(gone - first[time]);
				check(difference <= 0.01, "touch: cadence", gone, first[time]);
			}
			kl_scroller_destroy(scroller);
		}

		/* It moves until its end and rests from then on. */
		scroller = touch_start(factor, 0.0, PAD_END, 0.0, PAD_FROM);
		lift = touch_throw(scroller, 0.0, -touch_speeds[speed] * factor, START);
		moving = kl_scroller_step(scroller, lift + (uint64_t)((touch_ends[speed] - 0.002) * 1.0e6), &x, &y);
		check(moving == 1, "touch: moving before the end", moving, 1.0);
		moving = kl_scroller_step(scroller, lift + (uint64_t)((touch_ends[speed] + 0.002) * 1.0e6), &x, &y);
		check(moving == 0, "touch: at rest after the end", moving, 0.0);
		kl_scroller_destroy(scroller);
	}
}

/* A fling of 2000 px/s into the end 40 px on: it goes past it and comes back, whatever the frames. */
static void
touch_into_end(
	double factor)
{
	static const unsigned times[] = { 50U, 100U, 200U, 400U, 800U };
	static const double past[] = { 41.82, 68.31, 56.72, 16.23, 0.61 };
	struct kl_scroller *scroller;
	uint64_t lift;
	uint64_t at;
	unsigned frame;
	unsigned cadence;
	unsigned index;
	unsigned step;
	double end;
	double over;
	double highest;
	double highest_time;
	double x;
	double y;
	int moving;

	end = (5000.0 + 40.0) * factor;
	for (cadence = 0U; cadence < CADENCES; cadence++) {
		scroller = touch_start(factor, 0.0, 5040.0, 0.0, 5000.0);
		lift = touch_throw(scroller, 0.0, -2000.0 * factor, START);
		at = lift;
		frame = 0U;
		for (index = 0U; index < sizeof(times) / sizeof(times[0]); index++) {
			over = step_to(scroller, &cadences[cadence], &at, &frame, lift + times[index] * 1000U) - end;
			check(fabs(over - past[index] * factor) <= 0.1 * factor, "into end: past", over, past[index] * factor);
		}
		moving = kl_scroller_step(scroller, lift + 3000000U, &x, &y);
		check(moving == 0, "into end: at rest", moving, 0.0);
		check(fabs(y - end) <= 0.001, "into end: at the end", y, end);
		kl_scroller_destroy(scroller);
	}

	/* It reaches the end at 20.46 ms. */
	scroller = touch_start(factor, 0.0, 5040.0, 0.0, 5000.0);
	lift = touch_throw(scroller, 0.0, -2000.0 * factor, START);
	over = position_at(scroller, lift + 20400U) - end;
	check(over < 0.0, "into end: not yet there", over, -0.1);
	over = position_at(scroller, lift + 20520U) - end;
	check(over > 0.0, "into end: there", over, 0.1);
	kl_scroller_destroy(scroller);

	/* The most past it, 69.99 px (the speed there is 1902.5 px/s), 100 ms after. */
	scroller = touch_start(factor, 0.0, 5040.0, 0.0, 5000.0);
	lift = touch_throw(scroller, 0.0, -2000.0 * factor, START);
	highest = 0.0;
	highest_time = 0.0;
	for (step = 1U; step <= 1000U; step++) {
		over = position_at(scroller, lift + step * 500U) - end;
		if (over > highest) {
			highest = over;
			highest_time = step * 0.5;
		}
	}
	check(fabs(highest - 69.99 * factor) <= 0.1 * factor, "into end: most past it", highest, 69.99 * factor);
	check(fabs(highest_time - 120.5) <= 1.0, "into end: when (ms)", highest_time, 120.5);
	kl_scroller_destroy(scroller);
}

/* A pull of 100 px past the start: let go still, thrown back in, or let go too slow to fling. */
static void
touch_pulled(
	double factor)
{
	static const unsigned still_times[] = { 50U, 100U, 200U, 400U };
	static const double still_places[] = { -46.82, -37.86, -20.89, -4.71 };
	static const unsigned in_times[] = { 50U, 100U, 200U, 400U, 800U };
	static const double in_places[] = { 52.5, 138.5, 286.6, 507.1, 753.9 };
	struct kl_scroller *scroller;
	uint64_t lift;
	uint64_t at;
	unsigned frame;
	unsigned cadence;
	unsigned index;
	double place;
	double x;
	double y;
	int flung;
	int moving;

	for (cadence = 0U; cadence < CADENCES; cadence++) {
		/* Let go still. */
		scroller = touch_start(factor, 0.0, 1000.0, 0.0, 0.0);
		(void)kl_scroller_press(scroller, START);
		kl_scroller_drag(scroller, 0.0, (100.0 + TOUCH_STILL) * factor);
		place = position_at(scroller, START + 50000U);
		check(fabs(place + 51.46 * factor) <= 0.1 * factor, "pull: shown", place, -51.46 * factor);
		lift = START + 100000U;
		flung = kl_scroller_release(scroller, lift, 0.0, 0.0);
		check(flung == 0, "pull: still throws nothing", flung, 0.0);
		at = lift;
		frame = 0U;
		for (index = 0U; index < sizeof(still_times) / sizeof(still_times[0]); index++) {
			place = step_to(scroller, &cadences[cadence], &at, &frame, lift + still_times[index] * 1000U);
			check(fabs(place - still_places[index] * factor) <= 0.1 * factor, "pull: still", place,
			      still_places[index] * factor);
		}
		moving = kl_scroller_step(scroller, lift + 2500000U, &x, &y);
		check(moving == 0, "pull: at rest", moving, 0.0);
		check(fabs(y) <= 0.001, "pull: at the start", y, 0.0);
		kl_scroller_destroy(scroller);

		/* Thrown back in at 6000 px/s: it crosses the start at 21.67 ms and flies on. */
		scroller = touch_start(factor, 0.0, 1000.0, 0.0, 0.0);
		(void)kl_scroller_press(scroller, START);
		kl_scroller_drag(scroller, 0.0, (100.0 + TOUCH_STILL) * factor);
		lift = START + 100000U;
		flung = kl_scroller_release(scroller, lift, 0.0, -6000.0 * factor);
		check(flung == 1, "pull: thrown in", flung, 1.0);
		at = lift;
		frame = 0U;
		for (index = 0U; index < sizeof(in_times) / sizeof(in_times[0]); index++) {
			place = step_to(scroller, &cadences[cadence], &at, &frame, lift + in_times[index] * 1000U);
			check(fabs(place - in_places[index] * factor) <= 0.1 * factor, "pull: in", place,
			      in_places[index] * factor);
		}
		kl_scroller_destroy(scroller);
	}

	/* When it crosses the start. */
	scroller = touch_start(factor, 0.0, 1000.0, 0.0, 0.0);
	(void)kl_scroller_press(scroller, START);
	kl_scroller_drag(scroller, 0.0, (100.0 + TOUCH_STILL) * factor);
	lift = START + 100000U;
	(void)kl_scroller_release(scroller, lift, 0.0, -6000.0 * factor);
	place = position_at(scroller, lift + 21600U);
	check(place < 0.0, "pull: not yet in", place, -0.1);
	place = position_at(scroller, lift + 21750U);
	check(place > 0.0, "pull: in", place, 0.1);
	kl_scroller_destroy(scroller);

	/* Too slow to fling (90 px/s outwards), v0 = 90 c L^2 / (c d + L)^2 = 43.33: y(100 ms) = -39.46. */
	scroller = touch_start(factor, 0.0, 1000.0, 0.0, 0.0);
	(void)kl_scroller_press(scroller, START);
	kl_scroller_drag(scroller, 0.0, (100.0 + TOUCH_STILL) * factor);
	lift = START + 100000U;
	flung = kl_scroller_release(scroller, lift, 0.0, 90.0 * factor);
	check(flung == 0, "pull: slow throws nothing", flung, 0.0);
	place = position_at(scroller, lift + 100000U);
	check(fabs(place + 39.46 * factor) <= 0.1 * factor, "pull: slow outwards", place, -39.46 * factor);
	kl_scroller_destroy(scroller);
}

/* A fling that catches one 100 ms into its way: at 2000 all the speed caught adds, at 600 only a part. */
static void
touch_again(
	double factor)
{
	static const double firsts[] = { 2000.0, 600.0 };
	static const double seconds[] = { 1500.0, 600.0 };
	static const double gone_200[] = { 512.6, 124.5 };
	struct kl_scroller *scroller;
	uint64_t lift;
	unsigned index;
	double start;
	double gone;
	int caught;

	for (index = 0U; index < 2U; index++) {
		scroller = touch_start(factor, 0.0, PAD_END, 0.0, PAD_FROM);
		lift = touch_throw(scroller, 0.0, -firsts[index] * factor, START);
		caught = kl_scroller_press(scroller, lift + 100000U);
		check(caught == 1, "again: caught", caught, 1.0);
		start = position_at(scroller, lift + 150000U);
		(void)kl_scroller_release(scroller, lift + 150000U, 0.0, -seconds[index] * factor);
		gone = position_at(scroller, lift + 350000U) - start;
		check(fabs(gone - gone_200[index] * factor) <= 0.1 * factor, "again: the speeds", gone, gone_200[index] * factor);
		kl_scroller_destroy(scroller);
	}
}

/* A diagonal fling: each axis goes its share of the way, and both stop on the same step. */
static void
touch_diagonal(
	double factor)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	double x;
	double y;
	double before_x;
	double before_y;
	double after_x;
	double after_y;
	int moving;

	scroller = touch_start(factor, PAD_END, PAD_END, PAD_FROM, PAD_FROM);
	lift = touch_throw(scroller, -1500.0 * factor, -900.0 * factor, START);
	(void)kl_scroller_step(scroller, lift + 200000U, &x, &y);
	check(fabs(x - (PAD_FROM + 247.2) * factor) <= 0.1 * factor, "diagonal: across", x - PAD_FROM * factor, 247.2 * factor);
	check(fabs(y - (PAD_FROM + 148.3) * factor) <= 0.1 * factor, "diagonal: down", y - PAD_FROM * factor, 148.3 * factor);

	/* 1749.3 px/s keeps under 10 from step 155 on (2.5833 s). */
	moving = kl_scroller_step(scroller, lift + 2582000U, &before_x, &before_y);
	check(moving == 1, "diagonal: moving before the end", moving, 1.0);
	moving = kl_scroller_step(scroller, lift + 2585000U, &after_x, &after_y);
	check(moving == 0, "diagonal: at rest after it", moving, 0.0);
	check(after_x > before_x, "diagonal: across to the last step", after_x, before_x);
	check(after_y > before_y, "diagonal: down to the last step", after_y, before_y);
	kl_scroller_destroy(scroller);
}

/* A release slower than 100 px/s does not fling. */
static void
touch_slow(void)
{
	struct kl_scroller *scroller;
	double x;
	double y;
	int flung;
	int moving;

	scroller = touch_start(1.0, 0.0, PAD_END, 0.0, PAD_FROM);
	(void)kl_scroller_press(scroller, START);
	flung = kl_scroller_release(scroller, START + 100000U, 0.0, -90.0);
	check(flung == 0, "slow: 90 px/s", flung, 0.0);
	moving = kl_scroller_step(scroller, START + 600000U, &x, &y);
	check(moving == 0, "slow: at rest", moving, 0.0);
	check(y == PAD_FROM, "slow: where it was", y, PAD_FROM);
	kl_scroller_destroy(scroller);
}

/* A drag under 8 px moves both axes; one near an axis locks the other. */
static void
touch_drag(void)
{
	struct kl_scroller *scroller;
	double x;
	double y;

	scroller = touch_start(1.0, PAD_END, PAD_END, 5000.0, 5000.0);
	(void)kl_scroller_press(scroller, START);
	kl_scroller_drag(scroller, -3.0 - TOUCH_STILL, -5.0 - TOUCH_STILL);
	(void)kl_scroller_step(scroller, START + 1000U, &x, &y);
	check(x == 5003.0, "drag: short, across", x, 5003.0);
	check(y == 5005.0, "drag: short, down", y, 5005.0);
	kl_scroller_destroy(scroller);

	scroller = touch_start(1.0, PAD_END, PAD_END, 5000.0, 5000.0);
	(void)kl_scroller_press(scroller, START);
	kl_scroller_drag(scroller, -3.0, -100.0 - TOUCH_STILL);
	(void)kl_scroller_release(scroller, START + 100000U, -100.0, -2000.0);
	(void)kl_scroller_step(scroller, START + 300000U, &x, &y);
	check(x == 5000.0, "lock: across stays", x, 5000.0);
	check(fabs(y - (5100.0 + 329.6)) <= 0.05, "lock: down flies", y, 5429.6);
	kl_scroller_destroy(scroller);
}

/*
 * A finger that scrolled and rests trembles by TOUCH_STILL either way: the
 * content stays.  It goes on without a jump as the finger does, both ways,
 * and is let go where it was; a touch pad's smallest move is followed.
 */
static void
touch_rest(
	double factor)
{
	static const double trembles[] = { 0.9, -1.4, 0.3, 1.5, -1.5, 0.0, 1.5, -0.6 };
	struct kl_scroller *scroller;
	double still;
	double held;
	double place;
	double before;
	double way;
	unsigned index;

	/* It scrolled up by 100 px and rests: the finger comes to its middle, and trembles about it. */
	still = TOUCH_STILL * factor;
	scroller = touch_start(factor, 0.0, 10000.0, 0.0, 5000.0);
	(void)kl_scroller_press(scroller, START);
	kl_scroller_drag(scroller, 0.0, -100.0 * factor - still);
	held = position_at(scroller, START + 1000U);
	check(fabs(held - 5100.0 * factor) <= 0.000001, "rest: scrolled", held, 5100.0 * factor);
	for (index = 0U; index < sizeof(trembles) / sizeof(trembles[0]); index++) {
		kl_scroller_drag(scroller, 0.0, (trembles[index] - 100.0) * factor);
		place = position_at(scroller, START + 2000U);
		check(fabs(place - held) <= 0.000001, "rest: stays", place, held);
	}

	/* It goes on a tenth of a pixel at a time: the content starts without a jump and then goes as far as the finger. */
	before = held;
	for (way = 0.0; way < 20.05; way += 0.1) {
		kl_scroller_drag(scroller, 0.0, (-100.0 - way) * factor);
		place = position_at(scroller, START + 3000U);
		check(place >= before - 0.000001 && place - before <= 0.1 * factor + 0.000001, "rest: on, no jump", place, before);
		before = place;
	}
	check(fabs(place - (held + 20.0 * factor - still)) <= 0.000001, "rest: on", place, held + 20.0 * factor - still);

	/* It turns back: the content follows once the slack is used up. */
	kl_scroller_drag(scroller, 0.0, -110.0 * factor);
	place = position_at(scroller, START + 4000U);
	check(fabs(place - (5110.0 * factor + still)) <= 0.000001, "rest: back", place, 5110.0 * factor + still);

	/* Let go still, it stays there. */
	(void)kl_scroller_release(scroller, START + 5000U, 0.0, 0.0);
	before = position_at(scroller, START + 500000U);
	check(fabs(before - place) <= 0.000001, "rest: let go", before, place);
	kl_scroller_destroy(scroller);

	/* A touch pad's fingers. */
	scroller = touch_start(factor, 0.0, 10000.0, 0.0, 5000.0);
	(void)kl_scroller_axis(scroller, 0.0, 0.25 * factor, START, START);
	place = position_at(scroller, START);
	check(fabs(place - (5000.25 * factor)) <= 0.000001, "rest: a pad's move", place, 5000.25 * factor);
	kl_scroller_destroy(scroller);
}

/* The end moves back past a fling: it comes back from where it shows, without a jump. */
static void
touch_bounds(void)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	double before;
	double after;
	double x;
	double y;
	int moving;

	scroller = touch_start(1.0, 0.0, PAD_END, 0.0, PAD_FROM);
	lift = touch_throw(scroller, 0.0, -2000.0, START);
	before = position_at(scroller, lift + 200000U);
	(void)kl_scroller_set_bounds(scroller, 0.0, 0.0, 0.0, before - 50.0, 400.0, PAD_VIEW);
	after = position_at(scroller, lift + 200000U);
	check(fabs(after - before) <= 0.5, "touch shrink: no jump", after, before);
	moving = kl_scroller_step(scroller, lift + 3000000U, &x, &y);
	check(moving == 0, "touch shrink: at rest", moving, 0.0);
	check(fabs(y - (before - 50.0)) <= 0.001, "touch shrink: at the new end", y, before - 50.0);
	kl_scroller_destroy(scroller);
}

/* The table of distances, at each cadence, in units of a factor. */
static void
pad_table(
	double factor)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	uint64_t at;
	unsigned frame;
	unsigned speed;
	unsigned cadence;
	unsigned time;
	double start;
	double gone;
	double first[PAD_TIMES];
	double difference;
	int flung;

	for (speed = 0U; speed < PAD_SPEEDS; speed++) {
		for (cadence = 0U; cadence < CADENCES; cadence++) {
			scroller = pad_start(factor, PAD_END, PAD_FROM);
			lift = pad_move(scroller, factor, pad_speeds[speed], START);
			start = position_at(scroller, lift);
			flung = kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
			check(flung == 1, "table: the lift throws", flung, 1.0);

			at = lift;
			frame = 0U;
			for (time = 0U; time < PAD_TIMES; time++) {
				gone = step_to(scroller, &cadences[cadence], &at, &frame, lift + pad_times[time] * 1000U) - start;
				difference = fabs(gone - pad_distances[speed][time] * factor);
				check(difference <= 0.5 * factor, "table: distance", gone, pad_distances[speed][time] * factor);

				/* The same place at the same time, however the frames fell. */
				if (cadence == 0U)
					first[time] = gone;
				difference = fabs(gone - first[time]);
				check(difference <= 0.01, "table: cadence", gone, first[time]);
			}
			kl_scroller_destroy(scroller);
		}
	}
}

/* The fingers come back: (0, 0) stops the content, and lifting without a move leaves it there. */
static void
pad_stop(void)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	uint64_t touch;
	double held;
	double later;
	double x;
	double y;
	int caught;
	int flung;
	int moving;

	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 3000.0, START);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	touch = lift + 100000U;
	caught = kl_scroller_axis(scroller, 0.0, 0.0, touch, touch);
	check(caught == 1, "stop: the flight is caught", caught, 1.0);
	held = position_at(scroller, touch);
	check(held > PAD_FROM + 240.0 + 250.0, "stop: it had flown", held - PAD_FROM - 240.0, 300.2);
	flung = kl_scroller_axis_stop(scroller, touch + 10000U, touch + 10000U, NULL, NULL);
	check(flung == 0, "stop: nothing thrown", flung, 0.0);
	moving = kl_scroller_step(scroller, touch + 500000U, &x, &y);
	check(moving == 0, "stop: at rest", moving, 0.0);
	later = y;
	check(fabs(later - held) <= 0.001, "stop: in its place", later, held);
	kl_scroller_destroy(scroller);
}

/* A lift that rested throws nothing, a slow one neither, and a lift a moment after the last move counts that moment. */
static void
pad_throwing(void)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	double start;
	double gone;
	int flung;

	/* Fingers that rested 40 ms before lifting. */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 1000.0, START);
	flung = kl_scroller_axis_stop(scroller, lift + 40000U, lift + 40000U, NULL, NULL);
	check(flung == 0, "rest: 40 ms throws nothing", flung, 0.0);
	kl_scroller_destroy(scroller);

	/* 39 ms is not yet rest. */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 1000.0, START);
	flung = kl_scroller_axis_stop(scroller, lift + 39000U, lift + 39000U, NULL, NULL);
	check(flung == 1, "rest: 39 ms throws", flung, 1.0);
	kl_scroller_destroy(scroller);

	/* Below 14 px/s nothing flies; from it on, it does. */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 13.0, START);
	start = position_at(scroller, lift);
	flung = kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	check(flung == 0, "threshold: 13 px/s", flung, 0.0);
	gone = position_at(scroller, lift + 500000U) - start;
	check(fabs(gone) <= 0.001, "threshold: 13 px/s stays", gone, 0.0);
	kl_scroller_destroy(scroller);

	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 15.0, START);
	flung = kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	check(flung == 1, "threshold: 15 px/s", flung, 1.0);
	kl_scroller_destroy(scroller);

	/* The momentum began at the last move: 15 ms later it is 15 ms on. */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 1000.0, START);
	start = position_at(scroller, lift);
	(void)kl_scroller_axis_stop(scroller, lift + 15000U, lift + 15000U, NULL, NULL);
	gone = position_at(scroller, lift + 50000U) - start;
	check(fabs(gone - 50.1) <= 0.5, "lag: 15 ms", gone, 50.1);
	kl_scroller_destroy(scroller);

	/* No more than 20 ms of it is made up. */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 1000.0, START);
	start = position_at(scroller, lift);
	(void)kl_scroller_axis_stop(scroller, lift + 30000U, lift + 30000U, NULL, NULL);
	gone = position_at(scroller, lift + 60000U) - start;
	check(fabs(gone - 50.1) <= 0.5, "lag: at most 20 ms", gone, 50.1);
	kl_scroller_destroy(scroller);

	/* No faster than 20000 px/s. */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 30000.0, START);
	start = position_at(scroller, lift);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	gone = position_at(scroller, lift + 100000U) - start;
	check(fabs(gone - 1563.36) <= 0.5, "cap: 20000 px/s", gone, 1563.36);
	kl_scroller_destroy(scroller);

	/* A second flick that catches the first adds the speed it caught (936.96 px/s at 100 ms). */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 1000.0, START);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	lift = pad_move(scroller, 1.0, 1000.0, lift + 100000U);
	start = position_at(scroller, lift);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	gone = position_at(scroller, lift + 200000U) - start;
	check(fabs(gone - 351.10) <= 0.5, "again: the speeds add", gone, 351.10);
	kl_scroller_destroy(scroller);
}

/* Past an end the pull is the pad's rubber band (0.26), the finger's staying 0.55. */
static void
pad_rubber(void)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	double shown;

	/* A pad's fingers pulling 100 px past the start. */
	scroller = pad_start(1.0, PAD_END, 0.0);
	(void)kl_scroller_axis(scroller, 0.0, -100.0, START, START);
	shown = position_at(scroller, START);
	check(fabs(shown + 25.18) <= 0.1, "rubber: pad", shown, -25.18);

	/* A finger on the screen catching it keeps what shows. */
	(void)kl_scroller_press(scroller, START + 1000U);
	shown = position_at(scroller, START + 1000U);
	check(fabs(shown + 25.18) <= 0.1, "rubber: a finger takes over where it shows", shown, -25.18);
	kl_scroller_destroy(scroller);

	/* A finger pulling 100 px past the start. */
	scroller = pad_start(1.0, PAD_END, 0.0);
	(void)kl_scroller_press(scroller, START);
	kl_scroller_drag(scroller, 0.0, 100.0 + TOUCH_STILL);
	shown = position_at(scroller, START);
	check(fabs(shown + 51.46) <= 0.1, "rubber: finger", shown, -51.46);

	/* A pad's fingers taking over keep what shows. */
	(void)kl_scroller_axis(scroller, 0.0, 0.0, START + 1000U, START + 1000U);
	shown = position_at(scroller, START + 1000U);
	check(fabs(shown + 51.46) <= 0.1, "rubber: the pad takes over where it shows", shown, -51.46);
	kl_scroller_destroy(scroller);

	/* A scroll that rests past the start goes back as d0 e^(-12.5 t), and is done in 0.37 s. */
	scroller = pad_start(1.0, PAD_END, 0.0);
	(void)kl_scroller_axis(scroller, 0.0, -100.0, START, START);
	lift = START + 50000U;
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	shown = position_at(scroller, lift + 80000U);
	check(fabs(shown + 9.264) <= 0.05, "back: at 80 ms", shown, -9.264);
	shown = position_at(scroller, lift + 200000U);
	check(fabs(shown + 2.067) <= 0.05, "back: at 200 ms", shown, -2.067);
	shown = position_at(scroller, lift + 390000U);
	check(fabs(shown) <= 0.001, "back: home", shown, 0.0);
	kl_scroller_destroy(scroller);
}

/*
 * Thrown back inwards past an end: the rebound carries it to the end, and
 * from there it flies on at v0 e^(-12.5 t).
 */
static void
pad_inwards(void)
{
	static const unsigned times[] = { 20U, 100U, 200U, 400U, 800U, 2500U };
	static const double places[] = { -14.78, 6.69, 40.61, 80.44, 98.25, 98.25 };
	struct kl_scroller *scroller;
	uint64_t time;
	unsigned index;
	double shown;
	double highest;

	/* 100 px past the start at the lift, moving inwards at 1000 px/s. */
	scroller = pad_start(1.0, PAD_END, 0.0);
	(void)kl_scroller_axis(scroller, 0.0, -180.0, START, START);
	time = START;
	for (index = 1U; index <= 10U; index++) {
		time = START + index * 8000U;
		(void)kl_scroller_axis(scroller, 0.0, 8.0, time, time);
	}
	(void)kl_scroller_axis_stop(scroller, time, time, NULL, NULL);
	for (index = 0U; index < sizeof(times) / sizeof(times[0]); index++) {
		shown = position_at(scroller, time + times[index] * 1000U);
		check(fabs(shown - places[index]) <= 0.5, "inwards", shown, places[index]);
	}
	kl_scroller_destroy(scroller);

	/* Too slow at the end to fly on (200 px/s): it stops at the end and never goes in. */
	scroller = pad_start(1.0, PAD_END, 0.0);
	(void)kl_scroller_axis(scroller, 0.0, -116.0, START, START);
	for (index = 1U; index <= 10U; index++) {
		time = START + index * 8000U;
		(void)kl_scroller_axis(scroller, 0.0, 1.6, time, time);
	}
	(void)kl_scroller_axis_stop(scroller, time, time, NULL, NULL);
	highest = 0.0;
	for (index = 1U; index <= 300U; index++) {
		shown = position_at(scroller, time + index * 8000U);
		if (shown > highest)
			highest = shown;
	}
	check(highest <= 0.25, "inwards: too slow to go in", highest, 0.0);
	check(fabs(shown) <= 0.001, "inwards: stopped at the end", shown, 0.0);
	kl_scroller_destroy(scroller);
}

/*
 * A flight that reaches the end 10 px on (at 2964 px/s) goes 0.31 v t
 * e^(-12.5 t) past it, at most 27.04 px 80 ms after, and stops at the end,
 * whatever the frames.
 */
static void
pad_end(void)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	uint64_t at;
	unsigned frame;
	unsigned cadence;
	unsigned step;
	double end;
	double over;
	double highest;
	double highest_time;
	double probe;
	double first;
	double x;
	double y;
	int moving;

	/* The ten moves go 240 px; the end is 10 px past where they leave it. */
	end = PAD_FROM + 240.0 + 10.0;
	scroller = pad_start(1.0, end, PAD_FROM);
	lift = pad_move(scroller, 1.0, 3000.0, START);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	highest = 0.0;
	highest_time = 0.0;
	for (step = 1U; step <= 800U; step++) {
		over = position_at(scroller, lift + step * 500U) - end;
		if (over > highest) {
			highest = over;
			highest_time = step * 0.5;
		}
	}
	check(fabs(highest - 27.04) <= 1.0, "end: most past it", highest, 27.04);
	check(fabs(highest_time - 83.4) <= 2.0, "end: when (ms)", highest_time, 83.4);
	moving = kl_scroller_step(scroller, lift + 2500000U, &x, &y);
	check(moving == 0, "end: at rest", moving, 0.0);
	check(fabs(y - end) <= 0.001, "end: at the end", y, end);
	kl_scroller_destroy(scroller);

	/* The rebound starts when the end is reached, not at the frame that sees it. */
	first = 0.0;
	for (cadence = 0U; cadence < CADENCES; cadence++) {
		scroller = pad_start(1.0, end, PAD_FROM);
		lift = pad_move(scroller, 1.0, 3000.0, START);
		(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
		at = lift;
		frame = 0U;
		probe = step_to(scroller, &cadences[cadence], &at, &frame, lift + 120000U);
		if (cadence == 0U)
			first = probe;
		check(fabs(probe - first) <= 0.01, "end: cadence", probe, first);
		kl_scroller_destroy(scroller);
	}
}

/* Content that changes size under a flight or a rebound does not jump. */
static void
pad_bounds(void)
{
	struct kl_scroller *scroller;
	uint64_t lift;
	double before;
	double after;
	double end;
	double x;
	double y;
	int moving;

	/* The end moves back past a flight: it rebounds from where it shows. */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 3000.0, START);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	before = position_at(scroller, lift + 50000U);
	(void)kl_scroller_set_bounds(scroller, 0.0, 0.0, 0.0, before - 50.0, 400.0, PAD_VIEW);
	after = position_at(scroller, lift + 50000U);
	check(fabs(after - before) <= 0.5, "shrink: no jump", after, before);
	moving = kl_scroller_step(scroller, lift + 3000000U, &x, &y);
	check(moving == 0, "shrink: at rest", moving, 0.0);
	check(fabs(y - (before - 50.0)) <= 0.001, "shrink: at the new end", y, before - 50.0);
	kl_scroller_destroy(scroller);

	/* The content grows while the end bounces. */
	end = PAD_FROM + 250.0;
	scroller = pad_start(1.0, end, PAD_FROM);
	lift = pad_move(scroller, 1.0, 3000.0, START);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	before = position_at(scroller, lift + 80000U);
	(void)kl_scroller_set_bounds(scroller, 0.0, 0.0, 0.0, end + 1000.0, 400.0, PAD_VIEW);
	after = position_at(scroller, lift + 80000U);
	check(fabs(after - before) <= 0.5, "grow: no jump", after, before);
	kl_scroller_destroy(scroller);
}

/* The scale: refused when not above zero, and a motion under way keeps the one it began with. */
static void
pad_scale(void)
{
	struct kl_scroller *scroller;
	struct kl_scroll scroll;
	uint64_t lift;
	uint64_t time;
	unsigned index;
	double start;
	double gone;
	int error;

	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	error = kl_scroller_set_scale(NULL, 1.0);
	check(error == EINVAL, "scale: no scroller", error, EINVAL);
	error = kl_scroller_set_scale(scroller, 0.0);
	check(error == EINVAL, "scale: zero", error, EINVAL);
	error = kl_scroller_set_scale(scroller, -1.0);
	check(error == EINVAL, "scale: below zero", error, EINVAL);
	error = kl_scroller_set_scale(scroller, NAN);
	check(error == EINVAL, "scale: not a number", error, EINVAL);

	lift = pad_move(scroller, 1.0, 1000.0, START);
	start = position_at(scroller, lift);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	error = kl_scroller_set_scale(scroller, 3.0);
	check(error == 0, "scale: set", error, 0.0);
	gone = position_at(scroller, lift + 200000U) - start;
	check(fabs(gone - 177.3) <= 0.5, "scale: a flight keeps the old one", gone, 177.3);
	kl_scroller_destroy(scroller);

	/* The scroll of a part of a window takes the scale to its scroller. */
	error = kl_scroll_init(&scroll, KL_SCROLL_Y);
	check(error == 0, "scroll: made", error, 0.0);
	error = kl_scroll_set_scale(&scroll, 0.0);
	check(error == EINVAL, "scroll: zero", error, EINVAL);
	error = kl_scroll_set_scale(&scroll, 1.5);
	check(error == 0, "scroll: set", error, 0.0);
	kl_scroll_set_size(&scroll, 100.0, 150000.0, 100.0, 1200.0);
	kl_scroll_move_to(&scroll, 0.0, 75000.0, 0, START);
	time = START;
	for (index = 0U; index < 10U; index++) {
		time = START + index * 8000U;
		(void)kl_scroll_axis_at(&scroll, 0.0, 1500.0 * 0.008, KL_AXIS_SOURCE_FINGER, time, time);
	}
	(void)kl_scroll_step(&scroll, time);
	start = scroll.y;
	(void)kl_scroll_axis_stop_at(&scroll, time, time, NULL, NULL);
	(void)kl_scroll_step(&scroll, time + 200000U);
	gone = scroll.y - start;
	check(fabs(gone - 177.3 * 1.5) <= 0.75, "scroll: the distance scales", gone, 177.3 * 1.5);
	kl_scroll_release(&scroll);
}

int
main(void)
{
	touch_table(1.0);
	touch_table(1.5);
	touch_into_end(1.0);
	touch_into_end(1.5);
	touch_pulled(1.0);
	touch_pulled(1.5);
	touch_again(1.0);
	touch_again(1.5);
	touch_diagonal(1.0);
	touch_diagonal(1.5);
	touch_slow();
	touch_drag();
	touch_rest(1.0);
	touch_rest(1.5);
	touch_rest(2.0);
	touch_bounds();
	pad_table(1.0);
	pad_table(1.5);
	pad_stop();
	pad_throwing();
	pad_rubber();
	pad_inwards();
	pad_end();
	pad_bounds();
	pad_scale();
	if (failures != 0) {
		printf("libkeiland-scroller-host-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("libkeiland-scroller-host-test: PASS\n");
	return 0;
}

/* Counts and reports a check that does not hold. */
static void
check(
	int condition,
	const char *what,
	double got,
	double wanted)
{
	if (condition)
		return;
	failures++;
	if (failures <= 40)
		fprintf(stderr, "FAIL %s: got %.6f, wanted %.6f\n", what, got, wanted);
}

/* A scroller of a scale (1 is left unset). */
static struct kl_scroller *
scroller_make(
	double factor)
{
	struct kl_scroller *scroller;

	scroller = kl_scroller_create();
	if (factor != 1.0)
		(void)kl_scroller_set_scale(scroller, factor);
	return scroller;
}
