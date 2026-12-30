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
 * A touch screen's drags, flings and pulls past the ends must be what they
 * were: the table below holds the positions they gave, and they are compared
 * with a scale of 1 and, every length multiplied, with a scale of 1.5.
 *
 * A touch pad's momentum is checked against the numbers of its model (the
 * finger's speed falls by 0.975 every 8 ms, faster below 15.9 mm/s, and the
 * gain curve makes the screen's speed of it): the distances after a lift at
 * several speeds, the same whatever the steps' spacing, the rubber band and
 * the rebound past an end, the fingers that stop a flight, the throwing
 * rules and the scale.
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
static void touch_sample(struct kl_scroller *scroller, uint64_t from, double *values, unsigned *count, int both);
static struct kl_scroller *touch_start(double factor, double max_x, double max_y, double x, double y);
static unsigned touch_scenarios(double factor, double *values);
static void touch_unchanged(double factor);

/* The times after a release at which a touch screen's motion is sampled (ms). */
static const unsigned touch_times[] = { 0U, 16U, 50U, 100U, 200U, 400U, 800U, 2500U };

#define TOUCH_TIMES	(sizeof(touch_times) / sizeof(touch_times[0]))

/* The room for every number the touch screen's scenarios give. */
#define TOUCH_VALUES	160U

/* What the touch screen's scenarios gave before the touch pad had a momentum of its own. */
static const double touch_expected[] = {
	1.000000, 5120.000000, 5151.399845, 5214.283126, 5297.941540, 5437.735942,
	5631.773867, 5810.370457, 5852.272461, 1.000000, 960.000000, 991.399845,
	1028.781600, 1043.575619, 1021.881515, 1001.987562, 1000.000000, 1000.000000,
	-51.461988, 0.000000, -51.461988, -50.126887, -42.140375, -27.865562,
	-9.306530, -0.675683, 0.000000, 0.000000, 1.000000, 1.000000,
	1.000000, 5297.941540, 5346.232509, 5443.076005, 5572.238195, 5789.187741,
	6094.477041, 6390.142639, 6489.006406, 1.000000, 5100.000000, 5060.000000,
	5123.545805, 5074.127483, 5170.673487, 5102.404092, 5233.306224, 5139.983735,
	5337.742809, 5202.645686, 5481.871334, 5289.122800, 5611.595112, 5366.957067,
	5637.682132, 5382.609279, 0.000000, 5030.000000, 5030.000000, 5030.000000,
	5030.000000, 5030.000000, 5030.000000, 5030.000000, 5030.000000, 1.000000,
	5000.000000, 5100.000000, 5000.000000, 5131.399845, 5000.000000, 5194.283126,
	5000.000000, 5277.941540, 5000.000000, 5417.735942, 5000.000000, 5611.773867,
	5000.000000, 5790.370457, 5000.000000, 5832.272461, 1.000000, 1046.615656,
	1048.417136, 1043.689669, 1030.340216, 1010.574730, 1000.790618, 1000.000000,
	1000.000000, 1.000000, 1096.703297, 1061.038888, 1014.558025, 1000.000000,
	973.877187, 943.744348, 933.938291, 933.938291,
};

/* Takes the positions of a scroller at the sample times after a time. */
static void
touch_sample(
	struct kl_scroller *scroller,
	uint64_t from,
	double *values,
	unsigned *count,
	int both)
{
	unsigned index;
	double x;
	double y;

	for (index = 0; index < TOUCH_TIMES; index++) {
		x = 0.0;
		y = 0.0;
		(void)kl_scroller_step(scroller, from + touch_times[index] * 1000U, &x, &y);
		if (both)
			values[(*count)++] = x;
		values[(*count)++] = y;
	}
}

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

/*
 * A touch screen's drags, flings and pulls past the ends, with every length
 * and speed multiplied by a factor; gives their positions and returns how many.
 */
static unsigned
touch_scenarios(
	double factor,
	double *values)
{
	struct kl_scroller *s;
	unsigned count;
	double x;
	double y;

	count = 0U;

	/* A fling in the middle. */
	s = touch_start(factor, 0.0, 100000.0, 0.0, 5000.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, 0.0, -50.0 * factor);
	kl_scroller_drag(s, 0.0, -120.0 * factor);
	values[count++] = kl_scroller_release(s, START + 100000U, 0.0, -2000.0 * factor);
	touch_sample(s, START + 100000U, values, &count, 0);
	kl_scroller_destroy(s);

	/* A fling into the end, which springs back. */
	s = touch_start(factor, 0.0, 1000.0, 0.0, 900.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, 0.0, -60.0 * factor);
	values[count++] = kl_scroller_release(s, START + 100000U, 0.0, -2000.0 * factor);
	touch_sample(s, START + 100000U, values, &count, 0);
	kl_scroller_destroy(s);

	/* A pull past the start, let go still. */
	s = touch_start(factor, 0.0, 1000.0, 0.0, 0.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, 0.0, 100.0 * factor);
	(void)kl_scroller_step(s, START + 50000U, &x, &y);
	values[count++] = y;
	values[count++] = kl_scroller_release(s, START + 100000U, 0.0, 0.0);
	touch_sample(s, START + 100000U, values, &count, 0);
	kl_scroller_destroy(s);

	/* A second fling that catches the first and adds its speed. */
	s = touch_start(factor, 0.0, 100000.0, 0.0, 5000.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, 0.0, -80.0 * factor);
	values[count++] = kl_scroller_release(s, START + 50000U, 0.0, -2000.0 * factor);
	values[count++] = kl_scroller_press(s, START + 150000U);
	kl_scroller_drag(s, 0.0, -40.0 * factor);
	values[count++] = kl_scroller_release(s, START + 200000U, 0.0, -1500.0 * factor);
	touch_sample(s, START + 200000U, values, &count, 0);
	kl_scroller_destroy(s);

	/* A diagonal fling on both axes. */
	s = touch_start(factor, 100000.0, 100000.0, 5000.0, 5000.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, -100.0 * factor, -60.0 * factor);
	values[count++] = kl_scroller_release(s, START + 100000U, -1500.0 * factor, -900.0 * factor);
	touch_sample(s, START + 100000U, values, &count, 1);
	kl_scroller_destroy(s);

	/* A release too slow to fling. */
	s = touch_start(factor, 0.0, 100000.0, 0.0, 5000.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, 0.0, -30.0 * factor);
	values[count++] = kl_scroller_release(s, START + 100000U, 0.0, -200.0 * factor);
	touch_sample(s, START + 100000U, values, &count, 0);
	kl_scroller_destroy(s);

	/* A drag near one axis, which locks the other. */
	s = touch_start(factor, 100000.0, 100000.0, 5000.0, 5000.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, -3.0 * factor, -100.0 * factor);
	values[count++] = kl_scroller_release(s, START + 100000U, -100.0 * factor, -2000.0 * factor);
	touch_sample(s, START + 100000U, values, &count, 1);
	kl_scroller_destroy(s);

	/* A release past the end going on outwards. */
	s = touch_start(factor, 0.0, 1000.0, 0.0, 990.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, 0.0, -100.0 * factor);
	values[count++] = kl_scroller_release(s, START + 100000U, 0.0, -500.0 * factor);
	touch_sample(s, START + 100000U, values, &count, 0);
	kl_scroller_destroy(s);

	/* A release past the end thrown back inwards. */
	s = touch_start(factor, 0.0, 1000.0, 0.0, 1000.0);
	(void)kl_scroller_press(s, START);
	kl_scroller_drag(s, 0.0, -200.0 * factor);
	values[count++] = kl_scroller_release(s, START + 100000U, 0.0, 6000.0 * factor);
	touch_sample(s, START + 100000U, values, &count, 0);
	kl_scroller_destroy(s);

	return count;
}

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

	/* A second flick that catches the first adds the speed it caught (950.77 px/s at 100 ms). */
	scroller = pad_start(1.0, PAD_END, PAD_FROM);
	lift = pad_move(scroller, 1.0, 1000.0, START);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	lift = pad_move(scroller, 1.0, 1000.0, lift + 100000U);
	start = position_at(scroller, lift);
	(void)kl_scroller_axis_stop(scroller, lift, lift, NULL, NULL);
	gone = position_at(scroller, lift + 200000U) - start;
	check(fabs(gone - 353.57) <= 0.5, "again: the speeds add", gone, 353.57);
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
	kl_scroller_drag(scroller, 0.0, 100.0);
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

/* The touch screen's motion, as it was: at a scale of 1, and every length multiplied at 1.5. */
static void
touch_unchanged(
	double factor)
{
	double values[TOUCH_VALUES];
	unsigned count;
	unsigned index;

	count = touch_scenarios(factor, values);
	check(count == sizeof(touch_expected) / sizeof(touch_expected[0]), "touch: count", count,
	      sizeof(touch_expected) / sizeof(touch_expected[0]));
	for (index = 0U; index < count && index < sizeof(touch_expected) / sizeof(touch_expected[0]); index++) {
		/* The flags (a fling, a catch) are not lengths; every other number here is past 1. */
		if (touch_expected[index] == 0.0 || touch_expected[index] == 1.0) {
			check(values[index] == touch_expected[index], "touch: flag", values[index], touch_expected[index]);
			continue;
		}
		check(fabs(values[index] - touch_expected[index] * factor) <= 0.001 * factor, "touch: position",
		      values[index], touch_expected[index] * factor);
	}
}

int
main(void)
{
	touch_unchanged(1.0);
	touch_unchanged(1.5);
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
