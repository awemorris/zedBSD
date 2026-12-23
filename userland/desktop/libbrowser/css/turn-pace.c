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
 * something else does not bring a fast one down to the longest time.  Updates
 * that take a little too much are borne for a second first, as a short run of
 * them passes; those that take twice as much, or steps that come late, are not.
 *
 * At the shortest time a step is taken at every chance the page's frames
 * have, as by the animations that ask for frames: a chance let go by changes
 * nothing, the picture is then not presented again, and the next chance, which
 * follows a present, comes by a clock instead.  On a display of a higher rate
 * the steps are that much more, so that the part an update may take is one of
 * the time its frames really have.
 *
 * An update that has other work in it (another animation, a script, a load)
 * tells only that the step took no more than it.  While such updates are
 * cheap the time stays; when nothing but dear ones come for a second, the
 * next longer time is taken, so that a time learned on a light page is not
 * kept on one that became heavy.
 */

#include "css/turn-pace.h"

/* The length of a frame of a display of 60 Hz, which the times between steps are made of. */
#define TURN_FRAME (1.0 / 60.0)

/* How long the values stay at most: a slow machine's time between two steps, and the one every page begins with. */
#define TURN_LONGEST 0.08

/* The part of the time between two steps an update may take for that time to be taken, and the part at which it is given up. */
#define TURN_SHARE_TAKEN 0.25
#define TURN_SHARE_LEFT 0.3

/* The part at which it is given up at once, and how long (seconds) the updates must have taken less than it but too much, to be given up. */
#define TURN_SHARE_FAR 0.6
#define TURN_OVER_LONG 1.0

/*
 * How long the pace stays slowed before it may be made quicker again: at first, and at most.  The time doubles each time a pace
 * made quicker is slowed again, so that a load that comes and goes does not move the pace with it; it starts over when the pace
 * was not slowed for a longer while.
 */
#define TURN_HOLD_FIRST 5.0
#define TURN_HOLD_LONGEST 60.0
#define TURN_HOLD_FORGET 180.0

/* How long nothing but dear updates with other work in them must come for the time between steps to be given up. */
#define TURN_HEAVY_LONG 1.0

/* A time without such an update after which the ones before it tell nothing any more. */
#define TURN_SHARED_GAP 0.5

/* How long after a step of every frame the next one is due, in seconds: only so long that no step is taken twice in one frame. */
#define TURN_FRAME_NEXT 0.0001

/*
 * How much of a new time between two chances goes into the length of a frame, and how many steps of every frame go by before any
 * does: the chances come unevenly, the first ones at once while the compositor has room for more frames, and a few short ones must
 * not pass for a display of a higher rate.
 */
#define TURN_FRAME_PART (1.0 / 32.0)
#define TURN_FRAME_FIRST 8

/* The times between two steps, the shortest first (at most: turn_length); a level of the pace is an index of it. */
static const double turn_steps[] = { TURN_FRAME, 2.0 * TURN_FRAME, 3.0 * TURN_FRAME, TURN_LONGEST };

/* The level of the longest time. */
#define TURN_LEVEL_LAST ((int)(sizeof(turn_steps) / sizeof(turn_steps[0])) - 1)

static double turn_middle(const struct css_turn_pace *pace);
static void turn_frame_learn(struct css_turn_pace *pace, double now);
static double turn_length(const struct css_turn_pace *pace, int level);
static int turn_level_fitting(const struct css_turn_pace *pace, double cost);
static void turn_note_alone(struct css_turn_pace *pace, double now, double cost);
static void turn_note_shared(struct css_turn_pace *pace, double now, double cost);
static void turn_level_set(struct css_turn_pace *pace, int level);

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
	pace->hold = 0.0;
	pace->heavy = 0;
	pace->heavy_since = 0.0;
	pace->shared_at = 0.0;
	pace->late = 0;
	pace->over = 0;
	pace->over_since = 0.0;
	pace->steps = 0;
	pace->stepped_at = 0.0;
	pace->frame = TURN_FRAME;

	/* Clears the updates. */
	for (index = 0; index < CSS_TURN_COSTS; index++)
		pace->costs[index] = 0.0;
}

/*
 * Notes what the update of one step took, at the time now, and changes the time between steps when the last updates ask for it.
 *
 * An update of the step alone (alone 1) is judged with the ones before it.  One that had other work in it (0) took at least what
 * the step did: it can keep the time there is, or give it up, but never tells that a shorter one fits.
 */
void
css_turn_pace_note(
	struct css_turn_pace *pace,
	double now,
	double cost,
	int alone)
{
	/* A step that came late counts as one that took the whole time: what is behind (the drawing) is not in the cost. */
	if (pace->late && cost < turn_steps[pace->level])
		cost = turn_steps[pace->level];

	/* An update with other work in it. */
	if (!alone) {
		turn_note_shared(pace, now, cost);
		return;
	}

	/* One of the step alone, which ends a run of dear ones that were not. */
	pace->heavy = 0;
	turn_note_alone(pace, now, cost);
}

/*
 * Tells when the next step is due, after the one that was due at a time and is taken now.
 *
 * A step of every frame is due again at once, for the next chance.  The steps of two and three frames follow the time they were
 * due at, not the time they came, so that they do not fall behind the frames of the display; one that came late by half a step or
 * more starts anew.  When nothing that turns is known to be in sight (sure 0), the longest time is taken whatever the machine.
 */
double
css_turn_pace_next(
	struct css_turn_pace *pace,
	double due,
	double now,
	int sure)
{
	double step;
	double next;
	double behind;

	/* Whether it came a frame late or more: one of every frame, due since the last step, comes in time within a frame of it. */
	behind = TURN_FRAME;
	if (pace->level == 0)
		behind = 2.0 * TURN_FRAME;
	pace->late = 0;
	if (now - due >= behind)
		pace->late = 1;

	/* How long a frame of the display is, from the steps of every frame. */
	turn_frame_learn(pace, now);
	pace->stepped_at = now;

	/* What may be out of sight takes the longest time. */
	if (!sure)
		return now + TURN_LONGEST;

	/* Every frame: the next chance. */
	if (pace->level == 0)
		return now + TURN_FRAME_NEXT;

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
 * Tells whether a step that is due at a time is to be taken now (1), or later (0).
 */
int
css_turn_pace_due(
	double due,
	double now)
{
	/* Its time came. */
	if (now >= due)
		return 1;

	/* No step is ever due that far ahead: the clock was set back, and the step would not come. */
	if (due - now > TURN_LONGEST * 1.5)
		return 1;

	/* It is still to come. */
	return 0;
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

/* Learns the length of the display's frames from a step taken now, when the one before it was taken a chance ago. */
static void
turn_frame_learn(
	struct css_turn_pace *pace,
	double now)
{
	double since;

	/* Only the steps of every frame come at every chance. */
	if (pace->level != 0)
		return;

	/* The first ones tell of the room the compositor had. */
	if (pace->steps < TURN_FRAME_FIRST) {
		pace->steps++;
		return;
	}

	/* A long wait tells no more than one of two frames, and one of a clock set back nothing. */
	since = now - pace->stepped_at;
	if (since < 0.0)
		return;
	if (since > 2.0 * TURN_FRAME)
		since = 2.0 * TURN_FRAME;

	/* A little nearer to it, and never longer than the time the level stands for. */
	pace->frame += (since - pace->frame) * TURN_FRAME_PART;
	if (pace->frame > TURN_FRAME)
		pace->frame = TURN_FRAME;
}

/* Gives the time between two steps at a level: that of a frame is the display's own when it is a shorter one. */
static double
turn_length(
	const struct css_turn_pace *pace,
	int level)
{
	/* Every frame, as long as the frames are. */
	if (level == 0)
		return pace->frame;

	/* The others are times of the clock. */
	return turn_steps[level];
}

/* Finds the level of the shortest time between steps of which an update of a cost takes no more than its part. */
static int
turn_level_fitting(
	const struct css_turn_pace *pace,
	double cost)
{
	double length;
	int level;

	/* The shortest first; the longest takes any cost. */
	for (level = 0; level < TURN_LEVEL_LAST; level++) {
		length = turn_length(pace, level);
		if (cost <= length * TURN_SHARE_TAKEN)
			break;
	}

	return level;
}

/* Judges an update of a step alone with those before it. */
static void
turn_note_alone(
	struct css_turn_pace *pace,
	double now,
	double cost)
{
	double middle;
	double since;
	double length;
	int fitting;

	/* Keeps the cost in place of the oldest. */
	pace->costs[pace->place] = cost;
	pace->place = (pace->place + 1) % CSS_TURN_COSTS;
	if (pace->count < CSS_TURN_COSTS)
		pace->count++;

	/* Too few at this level tell nothing yet. */
	if (pace->count < CSS_TURN_COSTS)
		return;

	/* How long ago the pace was slowed (a clock set back counts from now). */
	if (now < pace->slowed_at)
		pace->slowed_at = now;
	since = now - pace->slowed_at;

	/* The time between steps the updates fit. */
	middle = turn_middle(pace);
	fitting = turn_level_fitting(pace, middle);

	/* Since when the updates take more of the time there is than lets it stay (a clock set back counts from now). */
	length = turn_length(pace, pace->level);
	if (middle <= length * TURN_SHARE_LEFT) {
		pace->over = 0;
	} else if (!pace->over || now < pace->over_since) {
		pace->over = 1;
		pace->over_since = now;
	}

	if (fitting > pace->level) {
		/* The updates no longer fit the time there is, but may still take a little more of it than one newly taken lets them. */
		if (!pace->over)
			return;

		/* A little too much for a short while passes. */
		if (middle <= length * TURN_SHARE_FAR && now - pace->over_since < TURN_OVER_LONG)
			return;

		/* The first slowing holds for the first time, and one after the pace was made quicker again twice as long as the one before. */
		if (pace->hold <= 0.0 || since > TURN_HOLD_FORGET)
			pace->hold = TURN_HOLD_FIRST;
		else if (!pace->slowed)
			pace->hold *= 2.0;
		if (pace->hold > TURN_HOLD_LONGEST)
			pace->hold = TURN_HOLD_LONGEST;

		/* The next longer time. */
		pace->slowed = 1;
		pace->slowed_at = now;
		turn_level_set(pace, pace->level + 1);
	} else if (fitting < pace->level) {
		/* A pace slowed a moment ago stays, so that it does not go to and fro. */
		if (pace->slowed && since < pace->hold)
			return;

		/* The time that fits. */
		pace->slowed = 0;
		turn_level_set(pace, fitting);
	}
}

/* Judges an update that had other work in it. */
static void
turn_note_shared(
	struct css_turn_pace *pace,
	double now,
	double cost)
{
	double gap;
	double length;

	/* The ones of long ago (or of a clock set back since) tell nothing; the time this one itself took is no gap. */
	gap = now - pace->shared_at;
	pace->shared_at = now;
	if (gap < 0.0 || gap > TURN_SHARED_GAP + cost)
		pace->heavy = 0;

	/* Even with the other work in it, it fits the time there is. */
	length = turn_length(pace, pace->level);
	if (cost <= length * TURN_SHARE_LEFT) {
		pace->heavy = 0;
		return;
	}

	/* The first dear one of a run. */
	if (!pace->heavy) {
		pace->heavy = 1;
		pace->heavy_since = now;
		return;
	}

	/* A short run is a passing thing (a transition), and the longest time takes any. */
	if (now - pace->heavy_since < TURN_HEAVY_LONG || pace->level == TURN_LEVEL_LAST)
		return;

	/* The next longer time, which a run of its own is to end. */
	pace->heavy_since = now;
	turn_level_set(pace, pace->level + 1);
}

/* Takes a time between steps, which is judged by its own updates. */
static void
turn_level_set(
	struct css_turn_pace *pace,
	int level)
{
	/* The level, with none of the updates of the one before. */
	pace->level = level;
	pace->count = 0;
	pace->place = 0;
	pace->over = 0;
	pace->steps = 0;
}
