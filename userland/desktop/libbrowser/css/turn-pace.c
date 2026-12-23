/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The time between the steps of the animations whose values only turn.
 *
 * The times are a few whole numbers of frames and the longest one, not a
 * number computed from the cost: a spinner then moves evenly on the screen,
 * and a cost that wavers does not move the time.  An update may take a
 * quarter of the time between two steps.  A shorter time is taken when the
 * updates fit it so, and given up only when they take three tenths of it;
 * between the two the time stays.  It is given up for the next longer one, and
 * that one is judged anew: a moment in which the machine was busy with
 * something else does not bring a fast one down to the longest time.
 */

#include "css/turn-pace.h"

/* The length of a frame of a display of 60 Hz, the least time between two steps. */
#define TURN_FRAME (1.0 / 60.0)

/* How long the values stay at most: a slow machine's time between two steps, and the one every page begins with. */
#define TURN_LONGEST 0.08

/* The part of the time between two steps an update may take for that time to be taken, and the part at which it is given up. */
#define TURN_SHARE_TAKEN 0.25
#define TURN_SHARE_LEFT 0.3

/* How long the pace stays slowed before it may be made quicker again. */
#define TURN_SLOWED_HOLD 5.0

/*
 * How long before the time of its step a frame may take it, when every frame is to: the chances of a page's frames come unevenly
 * (as soon as the last frame went to the compositor), and one passed over would leave the display a frame behind.  The times
 * themselves stay a frame apart, so that a display of a higher rate does not take a step at each of its frames.
 */
#define TURN_FRAME_EARLY (TURN_FRAME * 0.75)

/* The times between two steps, the shortest first; a level of the pace is an index of it. */
static const double turn_steps[] = { TURN_FRAME, 2.0 * TURN_FRAME, 3.0 * TURN_FRAME, TURN_LONGEST };

/* The level of the longest time. */
#define TURN_LEVEL_LAST ((int)(sizeof(turn_steps) / sizeof(turn_steps[0])) - 1)

static double turn_middle(const struct css_turn_pace *pace);
static int turn_level_fitting(double cost);

/*
 * Starts a pace at the longest time between steps, as nothing is known of the machine yet.
 */
void
css_turn_pace_start(
	struct css_turn_pace *pace)
{
	int index;

	/* The longest time, and no update seen. */
	pace->level = TURN_LEVEL_LAST;
	pace->count = 0;
	pace->place = 0;
	pace->slowed = 0;
	pace->slowed_at = 0.0;

	/* Clears the updates. */
	for (index = 0; index < CSS_TURN_COSTS; index++)
		pace->costs[index] = 0.0;
}

/*
 * Notes what the update of one step took, at the time now, and changes the time between steps when the last updates ask for it.
 */
void
css_turn_pace_note(
	struct css_turn_pace *pace,
	double now,
	double cost)
{
	double middle;
	int fitting;

	/* Keeps the cost in place of the oldest. */
	pace->costs[pace->place] = cost;
	pace->place = (pace->place + 1) % CSS_TURN_COSTS;
	if (pace->count < CSS_TURN_COSTS)
		pace->count++;

	/* Too few at this level tell nothing yet. */
	if (pace->count < CSS_TURN_COSTS)
		return;

	/* The time between steps the updates fit. */
	middle = turn_middle(pace);
	fitting = turn_level_fitting(middle);

	if (fitting > pace->level) {
		/* The updates no longer fit the time there is, but may still take a little more of it than one newly taken lets them. */
		if (middle <= turn_steps[pace->level] * TURN_SHARE_LEFT)
			return;
		fitting = pace->level + 1;
		pace->slowed = 1;
		pace->slowed_at = now;
	} else if (fitting < pace->level) {
		/* A pace slowed a moment ago stays, so that it does not go to and fro. */
		if (pace->slowed && now - pace->slowed_at < TURN_SLOWED_HOLD)
			return;
		pace->slowed = 0;
	} else {
		/* The time there is fits. */
		return;
	}

	/* The new time is judged by its own updates. */
	pace->level = fitting;
	pace->count = 0;
	pace->place = 0;
}

/*
 * Tells when the next step is due, after the one that was due at a time and is taken now.
 *
 * The steps of two and three frames follow the time they were due at, not the time they came, so that they do not fall behind
 * the frames of the display; one that came late by half a step or more starts anew.
 */
double
css_turn_pace_next(
	const struct css_turn_pace *pace,
	double due,
	double now)
{
	double step;
	double next;
	double ideal;

	/* Every frame: a frame after the time of this step, or after now when that went by. */
	if (pace->level == 0) {
		ideal = due + TURN_FRAME_EARLY;
		if (ideal < now)
			ideal = now;
		return ideal + TURN_FRAME - TURN_FRAME_EARLY;
	}

	/* The longest time is a rest of its whole length. */
	step = turn_steps[pace->level];
	if (pace->level == TURN_LEVEL_LAST)
		return now + step;

	/* A step that came too late, or at no known time, starts anew. */
	next = due + step;
	if (next < now + step * 0.5 || next > now + step)
		return now + step;

	/* Succeeded: the step after the one that was due. */
	return next;
}

/*
 * Tells whether a step is taken at every frame (1), so that frames are asked for one after the other, or after a rest (0).
 */
int
css_turn_pace_every_frame(
	const struct css_turn_pace *pace)
{
	/* The shortest time is that of a frame. */
	if (pace->level == 0)
		return 1;

	/* Any other is a rest. */
	return 0;
}

/* Gives the middle one of the costs a full ring keeps. */
static double
turn_middle(
	const struct css_turn_pace *pace)
{
	double sorted[CSS_TURN_COSTS];
	double cost;
	int index;
	int place;

	/* Puts each cost in its place among those before it. */
	for (index = 0; index < CSS_TURN_COSTS; index++) {
		cost = pace->costs[index];
		for (place = index; place > 0 && sorted[place - 1] > cost; place--)
			sorted[place] = sorted[place - 1];

		sorted[place] = cost;
	}

	/* The one with as many below as above. */
	return sorted[CSS_TURN_COSTS / 2];
}

/* Finds the level of the shortest time between steps of which an update of a cost takes no more than its part. */
static int
turn_level_fitting(
	double cost)
{
	int level;

	/* The shortest first; the longest takes any cost. */
	for (level = 0; level < TURN_LEVEL_LAST; level++) {
		if (cost <= turn_steps[level] * TURN_SHARE_TAKEN)
			break;
	}

	return level;
}
