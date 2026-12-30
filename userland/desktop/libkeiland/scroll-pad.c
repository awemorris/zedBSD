/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A touch pad's momentum, for the scroller (scroll.c).
 *
 * The momentum is worked out on the finger's speed, how fast the fingers
 * moved on the pad (mm/s), and the pad's gain curve makes the screen's speed
 * (logical px/s) of it.  Every 8 ms the finger's speed keeps 0.975 of
 * itself, less below 15.9 mm/s (down to 0.91 at rest), and the flight ends at
 * 1.9 mm/s.  It is worked out in steps of 1/60 s: a step keeps what its
 * 2.083 parts of 8 ms keep, and its way is taken at the speed of the middle
 * of those parts.  Each step's gain is taken at the speed times a factor that
 * grows from 1 to 2.3 over the first 120 ms, and divided by that factor again.
 * So the screen's speed falls fastest where it is fast, and the flight is
 * short.
 *
 * The values come from Apple's published scroll acceleration tables and the
 * decay that published source shows.
 */

#include "scroll-pad.h"

#include <math.h>

/*
 * The gain curve, the screen's px/s for a finger of s mm/s: 3.5 s + 0.0622 s^2
 * up to 215 mm/s, its tangent up to 410 mm/s, and a root beyond that meets
 * the line there with the same value and slope.
 */
#define PAD_GAIN_LINEAR		3.5
#define PAD_GAIN_SQUARE		0.0622
#define PAD_GAIN_LINE		215.0
#define PAD_GAIN_ROOT		410.0

/* The line: its slope and the screen's speed it would give a finger at rest. */
#define PAD_LINE_SLOPE		(PAD_GAIN_LINEAR + 2.0 * PAD_GAIN_SQUARE * PAD_GAIN_LINE)
#define PAD_LINE_PLACE		(PAD_GAIN_LINEAR * PAD_GAIN_LINE + PAD_GAIN_SQUARE * PAD_GAIN_LINE * PAD_GAIN_LINE - PAD_LINE_SLOPE * PAD_GAIN_LINE)

/* The root, sqrt(q1 s + q0), and the screen's speed where it begins. */
#define PAD_ROOT_SCREEN		(PAD_LINE_SLOPE * PAD_GAIN_ROOT + PAD_LINE_PLACE)
#define PAD_ROOT_Q1		(2.0 * PAD_ROOT_SCREEN * PAD_LINE_SLOPE)
#define PAD_ROOT_Q0		(PAD_ROOT_SCREEN * PAD_ROOT_SCREEN - PAD_ROOT_Q1 * PAD_GAIN_ROOT)

/*
 * The steps of a second and a step of the flight (s); how much of the finger's
 * speed 8 ms keep, PAD_KEEP at PAD_SLOW mm/s and above and down to
 * PAD_KEEP_LOW towards rest; and the finger's speed (mm/s) at which the
 * flight ends.  A step is PAD_SPEED_PARTS times 8 ms: it keeps that power of
 * a part's share of the speed, and its way is at the speed PAD_WAY_PARTS parts
 * on, (PAD_SPEED_PARTS + 1) / 2, the middle of the parts' ends.
 */
#define PAD_STEPS		60.0
#define PAD_STEP		(1.0 / PAD_STEPS)
#define PAD_SPEED_PARTS		((1.0 / 60.0) / 0.008)
#define PAD_WAY_PARTS		((PAD_SPEED_PARTS + 1.0) / 2.0)
#define PAD_KEEP		0.975
#define PAD_KEEP_LOW		0.91
#define PAD_SLOW		15.9
#define PAD_STOP		1.9

/* The factor the gain is taken at grows by PAD_WIND_MORE over the first PAD_WIND_TIME seconds. */
#define PAD_WIND_MORE		1.3
#define PAD_WIND_TIME		0.12

static double pad_screen(double finger);
static double pad_finger(double screen);
static void pad_restart(struct pad_flight *flight);
static void pad_step(struct pad_flight *flight);

/*
 * Starts a flight at a speed of the screen (logical px/s, not below 0).
 *
 * The flight stands at its start; pad_flight_at moves it on.
 */
void
pad_flight_start(
	struct pad_flight *flight,
	double speed)
{
	/* The finger's speed that gives the screen's. */
	flight->thrown = pad_finger(speed);

	/* No way gone yet. */
	pad_restart(flight);
}

/*
 * Gives the way gone (px) and the speed (px/s) a number of seconds after the
 * start; between the steps the way is a line.
 *
 * Returns 1 while the flight moves, 0 from its end on (the way stays at the
 * end, the speed is 0).  A time before the last step taken starts the flight
 * again from its beginning.
 */
int
pad_flight_at(
	struct pad_flight *flight,
	double seconds,
	double *way,
	double *speed)
{
	double place;

	/*
	 * The time counted in steps (a time before the start is the start).  Times
	 * the steps of a second, so that a time on a step's edge counts whole.
	 */
	place = seconds * PAD_STEPS;
	if (place < 0.0)
		place = 0.0;

	/* A time before the last step's: the flight from its start again. */
	if (flight->steps > 0U && place < (double)flight->steps - 1.0)
		pad_restart(flight);

	/* The steps on to the one that holds the time, while it moves. */
	while ((double)flight->steps <= place && flight->finger > PAD_STOP)
		pad_step(flight);

	/* Past the last step of a flight that has ended: at its end. */
	if (flight->finger <= PAD_STOP && place >= (double)flight->steps) {
		*way = flight->way;
		*speed = 0.0;
		return 0;
	}

	/* Succeeded: the place within the step, on its line. */
	*way = flight->way - flight->last * ((double)flight->steps - place);
	*speed = flight->last * PAD_STEPS;
	return 1;
}

/*
 * Gives the seconds after the start at which a way (px) is reached, or a
 * number below 0 when the flight ends short of it.
 */
double
pad_flight_when(
	const struct pad_flight *flight,
	double way)
{
	struct pad_flight again;

	/* A way of nothing is at the start. */
	if (way <= 0.0)
		return 0.0;

	/* The same flight from its start, up to the step that reaches the way. */
	again = *flight;
	pad_restart(&again);
	while (again.way < way && again.finger > PAD_STOP)
		pad_step(&again);

	/* It ends short of it. */
	if (again.way < way)
		return -1.0;

	/* Succeeded: the time within that step, on its line. */
	return ((double)again.steps - (again.way - way) / again.last) * PAD_STEP;
}

/* Gives the screen's speed (px/s) for a finger's (mm/s). */
static double
pad_screen(
	double finger)
{
	/* The curve: linear and square. */
	if (finger <= PAD_GAIN_LINE)
		return PAD_GAIN_LINEAR * finger + PAD_GAIN_SQUARE * finger * finger;

	/* Its tangent. */
	if (finger <= PAD_GAIN_ROOT)
		return PAD_LINE_SLOPE * finger + PAD_LINE_PLACE;

	/* Succeeded: the root. */
	return sqrt(PAD_ROOT_Q1 * finger + PAD_ROOT_Q0);
}

/* Gives the finger's speed (mm/s) that the gain curve turns into a screen's speed (px/s). */
static double
pad_finger(
	double screen)
{
	/* The curve's part, solved for the finger. */
	if (screen <= PAD_GAIN_LINEAR * PAD_GAIN_LINE + PAD_GAIN_SQUARE * PAD_GAIN_LINE * PAD_GAIN_LINE)
		return (-PAD_GAIN_LINEAR + sqrt(PAD_GAIN_LINEAR * PAD_GAIN_LINEAR + 4.0 * PAD_GAIN_SQUARE * screen)) / (2.0 * PAD_GAIN_SQUARE);

	/* The tangent's part. */
	if (screen <= PAD_ROOT_SCREEN)
		return (screen - PAD_LINE_PLACE) / PAD_LINE_SLOPE;

	/* Succeeded: the root's part. */
	return (screen * screen - PAD_ROOT_Q0) / PAD_ROOT_Q1;
}

/* Puts a flight back at its start. */
static void
pad_restart(
	struct pad_flight *flight)
{
	/* The speed it was thrown with, and no way gone. */
	flight->finger = flight->thrown;
	flight->way = 0.0;
	flight->last = 0.0;
	flight->steps = 0U;
}

/* Moves a flight on by one step. */
static void
pad_step(
	struct pad_flight *flight)
{
	double keep;
	double way_speed;
	double wound;
	double factor;

	/* Keep less of a slow finger's speed. */
	keep = PAD_KEEP;
	if (flight->finger < PAD_SLOW)
		keep = PAD_KEEP - (PAD_KEEP - PAD_KEEP_LOW) * (PAD_SLOW - flight->finger) / PAD_SLOW;
	way_speed = flight->finger * pow(keep, PAD_WAY_PARTS);
	flight->finger *= pow(keep, PAD_SPEED_PARTS);

	/* How far the gain's factor has wound up by the step's middle. */
	wound = ((double)flight->steps + 0.5) * PAD_STEP / PAD_WIND_TIME;
	if (wound > 1.0)
		wound = 1.0;
	factor = 1.0 + PAD_WIND_MORE * wound;

	/* The step's way at that gain. */
	flight->last = pad_screen(way_speed * factor) / factor * PAD_STEP;
	flight->way += flight->last;
	flight->steps++;
}
