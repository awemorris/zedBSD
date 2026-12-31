/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The scroller: content a finger drags, flings and pulls past its bounds.
 *
 * Each axis keeps its raw position: where the finger put it, past a bound
 * too.  What is drawn past a bound is the rubber band of the raw distance,
 * f(d) = L c d / (c |d| + L), which resists more the further it goes and
 * never reaches the viewport's size L.
 *
 * A finger's fling on the screen loses 0.002 of its speed each millisecond,
 * the deceleration rate that UIKit publishes (0.998), worked out in steps of
 * 1/60 s: after n steps it keeps K^n of its speed and has gone
 * v T (1 - K^n), K = 0.998^(1000/60) and T = -1 / (1000 ln 0.998), a line
 * between the steps.  It ends at the first step at which the speed of both
 * axes together is 10 px/s or less, so both stop together and the direction
 * holds.  An axis that passes a bound hands its speed (5000 px/s at most) to
 * a spring on the distance that shows, d(t) = (d0 + (v0 + w d0) t) e^(-w t),
 * w 10/s, and a spring that crosses the bound inwards hands its speed back to
 * a fling.  A finger that lets go past a bound starts the spring at its speed
 * as the rubber band shows it, v c L^2 / (c d + L)^2.  The position is a
 * function of the time within each phase, so frames may come unevenly.  The
 * rubber band comes from public measurements of UIScrollView; the spring and
 * the adding of a caught fling's speed follow public implementations that
 * behave as iOS does.
 *
 * It is the one inertia of every program: a touch screen's finger drags and
 * flings it (kl_scroller_press, _drag, _release); a touch pad's two fingers
 * drag it too, and their velocity, worked out from their last moves at the
 * compositor's times (the track below, kl_axis_track), throws it when they
 * lift (kl_scroller_axis, _axis_stop).
 *
 * A finger that rests on the screen still trembles, by up to about three
 * pixels, and the content must not.  The content therefore follows the
 * finger on a slack string (axis_follow): it stays while the finger moves
 * within SCROLL_STILL of it and goes exactly as the finger beyond that, so
 * nothing jumps as it starts and it is never further behind than that, at any
 * speed.
 * It takes no time into account and does not touch the speed at the lift.
 * A touch pad's moves are not a place that trembles and are followed whole.
 *
 * What the touch screen's finger does is described above.  A touch pad's
 * throw feels as macOS does: the content goes on with the momentum of
 * scroll-pad.c, from the time of the fingers' last move (20 ms back at most);
 * both axes slow as one and keep their direction.  Past an end the pull is
 * stiffer (c 0.26), and a throw or a lift past an end comes back as
 * d(t) = (d0 + 0.31 v0 t) e^(-12.5 t) of the distance that shows, d0 and v0
 * its distance and speed when it reached the end; one that comes back inside
 * the ends flies on from there at v0 e^(-12.5 t).  The rebound's values are
 * those of Chromium's macOS overscroll.
 *
 * The positions are a program's own units, of which one logical pixel is the
 * scale (kl_scroller_set_scale): every speed and distance named here is in
 * logical pixels.
 */

#include <keiland/keiland.h>

#include "scroll-pad.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/*
 * A finger's fling on the screen, worked out in SCROLL_STEPS steps a second:
 * a step keeps SCROLL_KEEP of the speed (0.998 of it each millisecond), and a
 * whole fling goes SCROLL_GLIDE seconds times its speed
 * (-1 / (1000 ln 0.998)).  It ends at the step that brings the speed down to
 * SCROLL_FLING_END (px/s).
 */
#define SCROLL_STEPS			60.0
#define SCROLL_KEEP			0.9671838174
#define SCROLL_GLIDE			0.4994998332
#define SCROLL_FLING_END		10.0

/* The fastest fling (px/s). */
#define SCROLL_SPEED_MAX		20000.0

/* The rubber band's stiffness under a finger on the screen and under a touch pad's. */
#define SCROLL_RUBBER			0.55
#define SCROLL_PAD_RUBBER		0.26

/*
 * A finger's return from past an end, d(t) = (d0 + (v0 + r d0) t) e^(-r t)
 * of the distance that shows, at the rate r (1/s); a fling takes no more than
 * SCROLL_INTO_END_MAX (px/s) past the end.
 */
#define SCROLL_SPRING_RATE		10.0
#define SCROLL_INTO_END_MAX		5000.0

/* The most of the viewport's size a pull shows when its stiffness changes under it. */
#define SCROLL_RUBBER_MOST		0.95

/* A touch pad's rebound, (d0 + SCROLL_REBOUND_SPEED v0 t) e^(-SCROLL_REBOUND_RATE t). */
#define SCROLL_REBOUND_SPEED		0.31
#define SCROLL_REBOUND_RATE		12.5

/* The fastest throw of a touch pad's fingers (px/s), and how far back from their lift its momentum starts at most (us). */
#define SCROLL_PAD_SPEED_MAX		20000.0
#define SCROLL_PAD_LAG_MOST		20000U

/* How many times an axis passes from flying to coming back and back again within one step at most. */
#define SCROLL_PHASES			4U

/* The rounding allowed in the time a flight reaches an end, against the time it was last inside (s). */
#define SCROLL_TIME_SLACK		0.001

/* A spring rests when it is this close (px) and this slow (px/s), or after this long (s). */
#define SCROLL_SPRING_CLOSE		0.25
#define SCROLL_SPRING_SLOW		5.0
#define SCROLL_SPRING_LONGEST		2.0

/* A drag decides its axis lock after this much movement (px), within this angle (degrees) of an axis. */
#define SCROLL_LOCK_DISTANCE		8.0
#define SCROLL_LOCK_ANGLE		22.5

/*
 * How far a finger on the screen moves back or on before the content moves
 * with it (logical px, on each axis): half of the most a resting finger
 * trembles from end to end, taken as three pixels.
 */
#define SCROLL_STILL			1.5

/* A fling adds the speed it caught when it comes this soon (us) after the catch, within this angle (degrees). */
#define SCROLL_ACCELERATE_WITHIN	400000U
#define SCROLL_ACCELERATE_ANGLE		30.0

/*
 * A finger's fling adds of a caught speed c (logical px/s) no more than
 * SCROLL_ADD_SCALE c^SCROLL_ADD_POWER, so that a slow glide caught adds
 * little and one from about 1550 px/s all of itself.
 */
#define SCROLL_ADD_SCALE		0.000816
#define SCROLL_ADD_POWER		1.967

/* Moving content slower than this (px/s) is not caught (a press on it may tap). */
#define SCROLL_CATCH_SPEED		50.0

/* The degrees of a half turn. */
#define SCROLL_HALF_TURN		180.0

/* What one axis is doing. */
enum scroll_mode {
	SCROLL_REST,
	SCROLL_DRAG,
	SCROLL_FLING,
	SCROLL_SPRING,

	/* A touch pad's: its momentum, and its rebound from past an end. */
	SCROLL_MOMENTUM,
	SCROLL_REBOUND
};

/*
 * One axis: its bounds and viewport, the raw position, what it is doing,
 * and the phase's start: its time, and for a fling the start position,
 * velocity and the step it ends at.  spring_pending asks the next
 * step to start a spring at rest (the bounds shrank under it).
 * press_position is where a drag started and followed how far of the finger's
 * way since then the content has gone; locked says the drag's lock holds this
 * axis still.  unit is the scale of the motion under way, and
 * stiffness the rubber band's, which the finger or the touch pad that last
 * took the content chose.
 *
 * A momentum starts at start_position and goes its share (-1..1) of the way
 * of its flight; seen is how far into a fling or a momentum the last step was,
 * inside the ends.  A spring or a rebound starts at bound with overshoot as
 * the distance that shows (d0) and start_velocity (v0).
 */
struct scroll_axis {
	double minimum;
	double maximum;
	double viewport;
	double position;
	enum scroll_mode mode;
	uint64_t start_us;
	double start_position;
	double start_velocity;
	unsigned end_step;
	double bound;
	double overshoot;
	int spring_pending;
	double press_position;
	double followed;
	int locked;
	double unit;
	double stiffness;
	double share;
	struct pad_flight flight;
	double seen;
};

/*
 * A scroller: its two axes, whether the drag has decided its lock, and the
 * velocity and time of the motion a press last caught (for a fling that
 * follows it).  scale is how much of the positions one logical pixel is.
 */
struct kl_scroller {
	struct scroll_axis axes[2];
	double scale;
	int lock_decided;
	int caught;
	double caught_vx;
	double caught_vy;
	uint64_t caught_us;

	/*
	 * A touch pad's fingers that hold the content (kl_scroller_axis): the
	 * moves since they took it (a wheel's way), and their track for the
	 * velocity when they lift.  A press, a release, a cancel or a new
	 * position lets go of them.
	 */
	int axis_holding;
	double axis_total_x;
	double axis_total_y;
	struct kl_axis_track axis_track;
};

static int axis_scrolls(const struct scroll_axis *axis);
static int axis_outside(const struct scroll_axis *axis, double position);
static double axis_nearest_bound(const struct scroll_axis *axis, double position);
static double axis_shown(const struct scroll_axis *axis);
static double rubber(double distance, double viewport, double stiffness);
static double rubber_pull(double shown, double viewport, double stiffness);
static int scroller_press(struct kl_scroller *scroller, uint64_t now_us, double stiffness);
static int scroller_release(struct kl_scroller *scroller, uint64_t now_us, double vx, double vy, int pad, uint64_t momentum_us);
static double axis_follow(double followed, double moved, double still);
static void axis_stiffen(struct scroll_axis *axis, double stiffness);
static void axis_fling(struct scroll_axis *axis, uint64_t now_us, double velocity, double speed);
static void axis_return(struct scroll_axis *axis, enum scroll_mode mode, uint64_t start_us, double bound, double distance, double velocity);
static void axis_settle(struct scroll_axis *axis, uint64_t now_us, double velocity, int pad);
static void axis_momentum(struct scroll_axis *axis, uint64_t start_us, double velocity, double speed);
static int axis_advance(struct scroll_axis *axis, uint64_t now_us, double *velocity);
static int fling_advance(struct scroll_axis *axis, uint64_t now_us, double *velocity);
static int momentum_at(struct scroll_axis *axis, uint64_t now_us, double *velocity);
static int return_at(struct scroll_axis *axis, uint64_t now_us, double *velocity);
static int fling_at(const struct scroll_axis *axis, double t, double *position, double *velocity);
static double fling_way(const struct scroll_axis *axis, unsigned steps);
static double fling_when(const struct scroll_axis *axis, double way, double *velocity);
static double seconds_since(uint64_t now_us, uint64_t start_us);
static double angle_between(double ax, double ay, double bx, double by);
static unsigned axis_track_slot(const struct kl_axis_track *track, unsigned age);

/*
 * Creates a scroller at 0 that scrolls nowhere yet.
 */
struct kl_scroller *
kl_scroller_create(void)
{
	struct kl_scroller *scroller;
	int index;

	/* Everything at zero: at rest at 0, bounds 0..0. */
	scroller = calloc(1, sizeof(*scroller));
	if (scroller == NULL)
		return NULL;

	/* A position is a logical pixel until another scale is set. */
	scroller->scale = 1.0;

	/*
	 * A viewport of one pixel until the bounds are set, so the rubber band
	 * never divides by zero, and the finger's rubber band.
	 */
	for (index = 0; index < 2; index++) {
		scroller->axes[index].viewport = 1.0;
		scroller->axes[index].unit = 1.0;
		scroller->axes[index].stiffness = SCROLL_RUBBER;
	}

	/* Succeeded: the new scroller. */
	return scroller;
}

/*
 * Destroys a scroller.
 */
void
kl_scroller_destroy(
	struct kl_scroller *scroller)
{
	/* The scroller owns nothing else. */
	free(scroller);
}

/*
 * Sets the bounds and the viewport of both axes.
 */
int
kl_scroller_set_bounds(
	struct kl_scroller *scroller,
	double minimum_x,
	double maximum_x,
	double minimum_y,
	double maximum_y,
	double viewport_width,
	double viewport_height)
{
	struct scroll_axis *axis;
	int scrolls;
	int outside;
	int index;

	/* Refuses a missing scroller, bounds the wrong way round and an empty viewport. */
	if (scroller == NULL)
		return EINVAL;
	if (maximum_x < minimum_x)
		return EINVAL;
	if (maximum_y < minimum_y)
		return EINVAL;
	if (viewport_width <= 0.0)
		return EINVAL;
	if (viewport_height <= 0.0)
		return EINVAL;

	/* The new bounds and viewports. */
	scroller->axes[0].minimum = minimum_x;
	scroller->axes[0].maximum = maximum_x;
	scroller->axes[0].viewport = viewport_width;
	scroller->axes[1].minimum = minimum_y;
	scroller->axes[1].maximum = maximum_y;
	scroller->axes[1].viewport = viewport_height;

	/* An axis that no longer scrolls sits at its bound; one left outside at rest springs back. */
	for (index = 0; index < 2; index++) {
		axis = &scroller->axes[index];
		scrolls = axis_scrolls(axis);
		outside = axis_outside(axis, axis->position);
		if (!scrolls) {
			axis->position = axis->minimum;
			axis->mode = SCROLL_REST;
		} else if (axis->mode == SCROLL_REST && outside) {
			axis->unit = scroller->scale;
			axis->spring_pending = 1;
		}
	}

	/* Succeeded: the bounds hold from now on. */
	return 0;
}

/*
 * Moves the position at once, within the bounds, stopping any motion.
 */
void
kl_scroller_set_position(
	struct kl_scroller *scroller,
	double x,
	double y)
{
	struct scroll_axis *axis;
	double wanted[2];
	int index;

	/* Nothing to move. */
	if (scroller == NULL)
		return;

	/* Fingers on a touch pad let go of it. */
	scroller->axis_holding = 0;

	/* Each axis at its place, clamped, at rest. */
	wanted[0] = x;
	wanted[1] = y;
	for (index = 0; index < 2; index++) {
		axis = &scroller->axes[index];
		axis->position = wanted[index];
		if (axis->position < axis->minimum)
			axis->position = axis->minimum;
		if (axis->position > axis->maximum)
			axis->position = axis->maximum;
		axis->mode = SCROLL_REST;
		axis->spring_pending = 0;
	}
}

/*
 * A finger touches: catches moving content and starts a drag.
 */
int
kl_scroller_press(
	struct kl_scroller *scroller,
	uint64_t now_us)
{
	int caught;

	/* Nothing to press. */
	if (scroller == NULL)
		return 0;

	/* A finger on the screen takes it, with the screen's rubber band. */
	caught = scroller_press(scroller, now_us, SCROLL_RUBBER);
	if (caught == 0)
		return 0;

	/* Succeeded: moving content was caught. */
	return 1;
}

/*
 * The finger has moved by dx, dy since the press.
 */
void
kl_scroller_drag(
	struct kl_scroller *scroller,
	double dx,
	double dy)
{
	struct scroll_axis *axis;
	double moved[2];
	double distance;
	double angle;
	double still;
	int scrolls_x;
	int scrolls_y;
	int scrolls;
	int index;

	/* Nothing to drag. */
	if (scroller == NULL)
		return;

	/* The first 8 px decide the lock, on a scroller that scrolls both ways. */
	distance = sqrt(dx * dx + dy * dy);
	scrolls_x = axis_scrolls(&scroller->axes[0]);
	scrolls_y = axis_scrolls(&scroller->axes[1]);
	if (!scroller->lock_decided && distance >= SCROLL_LOCK_DISTANCE * scroller->scale) {
		scroller->lock_decided = 1;
		angle = atan2(fabs(dy), fabs(dx)) * SCROLL_HALF_TURN / M_PI;
		if (scrolls_x && scrolls_y) {
			if (angle <= SCROLL_LOCK_ANGLE) {
				scroller->axes[1].locked = 1;
			} else if (angle >= 90.0 - SCROLL_LOCK_ANGLE) {
				scroller->axes[0].locked = 1;
			}
		}
	}

	/* A finger's trembling is not followed; a touch pad's moves all are. */
	still = SCROLL_STILL * scroller->scale;
	if (scroller->axis_holding)
		still = 0.0;

	/* Each dragged axis moves against the finger (the content follows it), past the bounds too. */
	moved[0] = dx;
	moved[1] = dy;
	for (index = 0; index < 2; index++) {
		axis = &scroller->axes[index];
		if (axis->mode != SCROLL_DRAG)
			continue;
		if (axis->locked)
			continue;
		scrolls = axis_scrolls(axis);
		if (!scrolls)
			continue;
		axis->followed = axis_follow(axis->followed, moved[index], still);
		axis->position = axis->press_position - axis->followed;
	}
}

/*
 * The finger lifts with a velocity: a fling when fast enough, otherwise the
 * content settles (springs back from past a bound).
 */
int
kl_scroller_release(
	struct kl_scroller *scroller,
	uint64_t now_us,
	double vx,
	double vy)
{
	int flung;

	/* Nothing to release. */
	if (scroller == NULL)
		return 0;

	/* A finger on the screen throws it, with the screen's inertia. */
	flung = scroller_release(scroller, now_us, vx, vy, 0, now_us);
	if (flung == 0)
		return 0;

	/* Succeeded: a fling. */
	return 1;
}

/*
 * Says how much of the position one logical pixel is: 1 until it is set.  A
 * motion under way keeps its old one.
 *
 * Returns 0, or EINVAL for no scroller or a value not above zero.
 */
int
kl_scroller_set_scale(
	struct kl_scroller *scroller,
	double scale)
{
	/* A scroller, and a pixel of some size. */
	if (scroller == NULL)
		return EINVAL;
	if (!(scale > 0.0))
		return EINVAL;

	/* The motions from now on use it. */
	scroller->scale = scale;

	/* Succeeded: the scale holds. */
	return 0;
}

/*
 * A touch pad's two fingers move the content by dx, dy (pixels, as a wheel
 * scrolls: down and right positive) at the compositor's time event_us:
 * their first move presses the scroller at now_us (the time its steps
 * use), catching moving content, and each move drags it on and is kept for
 * their velocity.  Returns 1 when the first move caught moving content.
 */
int
kl_scroller_axis(
	struct kl_scroller *scroller,
	double dx,
	double dy,
	uint64_t event_us,
	uint64_t now_us)
{
	int caught;

	/* Nothing to move. */
	if (scroller == NULL)
		return 0;

	/* The fingers' first move takes the content (stopping a flight, also with no way yet) and starts their track. */
	caught = 0;
	if (!scroller->axis_holding) {
		caught = scroller_press(scroller, now_us, SCROLL_PAD_RUBBER);
		scroller->axis_holding = 1;
		scroller->axis_total_x = 0.0;
		scroller->axis_total_y = 0.0;
		kl_axis_track_reset(&scroller->axis_track);
	}

	/* The move, kept for the velocity, and the content dragged the wheel's way (a finger's drag goes the other way). */
	scroller->axis_total_x += dx;
	scroller->axis_total_y += dy;
	kl_axis_track_add(&scroller->axis_track, dx, dy, event_us);
	kl_scroller_drag(scroller, -scroller->axis_total_x, -scroller->axis_total_y);

	/* Succeeded: whether moving content was caught. */
	return caught;
}

/*
 * A touch pad's fingers lift (the compositor's axis stop at event_us): the
 * content goes on with a touch pad's momentum at their velocity (none when
 * they rested before lifting), or settles.  Gives the velocity (a wheel's
 * way, px/s; may be NULL) and returns 1 for a fling, 0 when it settles or no
 * fingers held it.
 */
int
kl_scroller_axis_stop(
	struct kl_scroller *scroller,
	uint64_t event_us,
	uint64_t now_us,
	double *vx,
	double *vy)
{
	double velocity_x;
	double velocity_y;
	uint64_t newest_us;
	uint64_t momentum_us;
	uint64_t lag_us;
	unsigned slot;
	int flung;

	/* None thrown yet. */
	if (vx != NULL)
		*vx = 0.0;
	if (vy != NULL)
		*vy = 0.0;

	/* Only content the fingers hold. */
	if (scroller == NULL || !scroller->axis_holding)
		return 0;

	/* Their velocity the wheel's way, thrown the finger's way. */
	kl_axis_track_velocity(&scroller->axis_track, event_us, &velocity_x, &velocity_y);
	if (vx != NULL)
		*vx = velocity_x;
	if (vy != NULL)
		*vy = velocity_y;

	/* How long before their lift they last moved, which the momentum makes up (20 ms at most). */
	lag_us = 0U;

	/* The time of their last move, if they made one before the lift. */
	if (scroller->axis_track.count != 0U) {
		slot = axis_track_slot(&scroller->axis_track, 0U);
		newest_us = scroller->axis_track.us[slot];
		if (event_us > newest_us)
			lag_us = event_us - newest_us;
	}

	/* Only so much is made up. */
	if (lag_us > SCROLL_PAD_LAG_MOST)
		lag_us = SCROLL_PAD_LAG_MOST;

	/* The momentum's start, not before the clock's. */
	momentum_us = 0U;
	if (now_us > lag_us)
		momentum_us = now_us - lag_us;

	/* The content goes on. */
	flung = scroller_release(scroller, now_us, -velocity_x, -velocity_y, 1, momentum_us);
	if (flung == 0)
		return 0;

	/* Succeeded: the content flies. */
	return 1;
}

/*
 * Tells whether a touch pad's fingers hold the content (kl_scroller_axis
 * since their last stop).
 */
int
kl_scroller_axis_holding(
	const struct kl_scroller *scroller)
{
	/* No scroller, no fingers. */
	if (scroller == NULL)
		return 0;

	/* Succeeded: whether they hold it. */
	return scroller->axis_holding;
}

/*
 * Empties a track of a touch pad's scrolling.
 */
void
kl_axis_track_reset(
	struct kl_axis_track *track)
{
	/* No moves. */
	memset(track, 0, sizeof(*track));
}

/*
 * Adds one move of the fingers (pixels, as a wheel scrolls) at a time to
 * the track; the oldest goes when it is full.
 */
void
kl_axis_track_add(
	struct kl_axis_track *track,
	double dx,
	double dy,
	uint64_t now_us)
{
	/* The move in the next slot. */
	track->dx[track->next] = dx;
	track->dy[track->next] = dy;
	track->us[track->next] = now_us;
	track->next = (track->next + 1U) % KL_AXIS_TRACK_SAMPLES;

	/* One more, up to the slots. */
	if (track->count < KL_AXIS_TRACK_SAMPLES)
		track->count++;
}

/*
 * Works out the fingers' velocity (pixels a second, as a wheel scrolls) at
 * a time: the moves of the last KL_AXIS_TRACK_WINDOW_US after the oldest
 * of them, over the time since it.  Fingers that rested
 * KL_AXIS_TRACK_REST_US or longer, or a single move, give none.
 */
void
kl_axis_track_velocity(
	const struct kl_axis_track *track,
	uint64_t now_us,
	double *vx,
	double *vy)
{
	unsigned age;
	unsigned slot;
	unsigned newer;
	unsigned used;
	uint64_t newest_us;
	uint64_t oldest_us;
	double sum_x;
	double sum_y;
	double seconds;

	/* None until there is something to go by. */
	*vx = 0.0;
	*vy = 0.0;
	if (track->count < 2U)
		return;

	/* Fingers that rested before lifting throw nothing. */
	slot = axis_track_slot(track, 0U);
	newest_us = track->us[slot];
	if (now_us > newest_us && now_us - newest_us >= KL_AXIS_TRACK_REST_US)
		return;

	/* The moves within the window, newest first; the oldest of them starts the time and is not counted. */
	sum_x = 0.0;
	sum_y = 0.0;
	used = 0U;
	oldest_us = newest_us;
	for (age = 0U; age < track->count; age++) {
		slot = axis_track_slot(track, age);
		if (newest_us - track->us[slot] > KL_AXIS_TRACK_WINDOW_US)
			break;
		if (age != 0U) {
			newer = axis_track_slot(track, age - 1U);
			sum_x += track->dx[newer];
			sum_y += track->dy[newer];
			used++;
		}
		oldest_us = track->us[slot];
	}

	/* The distance after the oldest move counted, over the time since it. */
	if (used == 0U || newest_us <= oldest_us)
		return;
	seconds = (double)(newest_us - oldest_us) / 1000000.0;
	*vx = sum_x / seconds;
	*vy = sum_y / seconds;
}

/*
 * The touch was taken away: no fling; content past a bound springs back.
 */
void
kl_scroller_cancel(
	struct kl_scroller *scroller,
	uint64_t now_us)
{
	int index;

	/* Nothing to cancel. */
	if (scroller == NULL)
		return;

	/* A touch pad's fingers holding it let go, and every axis settles where the finger left it. */
	scroller->axis_holding = 0;
	for (index = 0; index < 2; index++) {
		scroller->axes[index].unit = scroller->scale;
		axis_settle(&scroller->axes[index], now_us, 0.0, 0);
	}
	scroller->caught = 0;
}

/*
 * Gives the position to draw at a time; reports whether the content moves
 * by itself.
 */
int
kl_scroller_step(
	struct kl_scroller *scroller,
	uint64_t now_us,
	double *x,
	double *y)
{
	double velocity;
	int moving;
	int animating;
	int index;

	/* Nothing to step. */
	if (scroller == NULL)
		return 0;

	/* Each axis on to the time. */
	animating = 0;
	for (index = 0; index < 2; index++) {
		moving = axis_advance(&scroller->axes[index], now_us, &velocity);
		if (moving)
			animating = 1;
	}

	/* The positions as they are shown (the rubber band past a bound). */
	if (x != NULL)
		*x = axis_shown(&scroller->axes[0]);
	if (y != NULL)
		*y = axis_shown(&scroller->axes[1]);

	/* Succeeded: whether to keep drawing frames. */
	return animating;
}

/* Tells whether an axis scrolls at all. */
static int
axis_scrolls(
	const struct scroll_axis *axis)
{
	/* An axis whose bounds meet does not. */
	if (axis->maximum > axis->minimum)
		return 1;
	return 0;
}

/* Tells whether a raw position lies past a bound of an axis that scrolls. */
static int
axis_outside(
	const struct scroll_axis *axis,
	double position)
{
	int scrolls;

	/* A fixed axis has nothing to be past. */
	scrolls = axis_scrolls(axis);
	if (!scrolls)
		return 0;

	/* Below the minimum or above the maximum. */
	if (position < axis->minimum)
		return 1;
	if (position > axis->maximum)
		return 1;
	return 0;
}

/* Gives the bound nearest a raw position past the bounds (the one it passed). */
static double
axis_nearest_bound(
	const struct scroll_axis *axis,
	double position)
{
	/* Above the maximum is nearest the maximum; anything else, the minimum. */
	if (position > axis->maximum)
		return axis->maximum;
	return axis->minimum;
}

/* Gives where an axis is drawn: its position, or past a bound the rubber band of the distance. */
static double
axis_shown(
	const struct scroll_axis *axis)
{
	double bound;
	int outside;

	/* Within the bounds the position is drawn as it is. */
	outside = axis_outside(axis, axis->position);
	if (!outside)
		return axis->position;

	/* Past a bound, the bound and the rubber band of how far past. */
	bound = axis_nearest_bound(axis, axis->position);
	return bound + rubber(axis->position - bound, axis->viewport, axis->stiffness);
}

/* Gives the rubber band of a raw distance past a bound: L c d / (c |d| + L). */
static double
rubber(
	double distance,
	double viewport,
	double stiffness)
{
	double shown;

	/* Grows with the distance, ever more slowly, never to the viewport's size. */
	shown = viewport * stiffness * fabs(distance) / (stiffness * fabs(distance) + viewport);

	/* The direction of the distance. */
	if (distance < 0.0)
		return -shown;
	return shown;
}

/* Gives the raw distance past a bound that the rubber band shows as a distance: L f / (c (L - f)). */
static double
rubber_pull(
	double shown,
	double viewport,
	double stiffness)
{
	double far;
	double pull;

	/* No more than the rubber band can show. */
	far = fabs(shown);
	if (far > SCROLL_RUBBER_MOST * viewport)
		far = SCROLL_RUBBER_MOST * viewport;

	/* The distance that shows as that. */
	pull = viewport * far / (stiffness * (viewport - far));

	/* The direction of the distance. */
	if (shown < 0.0)
		return -pull;
	return pull;
}

/* Gives how far the content follows a way moved: as far as it had, unless that is further than still from it. */
static double
axis_follow(
	double followed,
	double moved,
	double still)
{
	/* The finger went on past the slack: the content is pulled behind it. */
	if (followed < moved - still)
		return moved - still;

	/* It came back past the slack: the content is pushed before it. */
	if (followed > moved + still)
		return moved + still;

	/* Within the slack the content stays. */
	return followed;
}

/* Takes every axis at a time for a finger or a touch pad's fingers (the rubber band's stiffness says which). */
static int
scroller_press(
	struct kl_scroller *scroller,
	uint64_t now_us,
	double stiffness)
{
	struct scroll_axis *axis;
	double velocity[2];
	double speed;
	int index;

	/* Each axis where it is now, with how fast it moved, showing the same under the new rubber band. */
	for (index = 0; index < 2; index++) {
		axis = &scroller->axes[index];
		velocity[index] = 0.0;
		(void)axis_advance(axis, now_us, &velocity[index]);
		axis_stiffen(axis, stiffness);
	}

	/* Content moving fast enough is caught: remembered for a fling that follows. */
	speed = sqrt(velocity[0] * velocity[0] + velocity[1] * velocity[1]);
	scroller->caught = 0;
	if (speed >= SCROLL_CATCH_SPEED * scroller->scale) {
		scroller->caught = 1;
		scroller->caught_vx = velocity[0];
		scroller->caught_vy = velocity[1];
		scroller->caught_us = now_us;
	}

	/* Every axis follows the finger from here. */
	for (index = 0; index < 2; index++) {
		axis = &scroller->axes[index];
		axis->mode = SCROLL_DRAG;
		axis->spring_pending = 0;
		axis->press_position = axis->position;
		axis->followed = 0.0;
		axis->locked = 0;
	}

	/* The drag decides its lock afresh; a touch pad's fingers holding it let go. */
	scroller->lock_decided = 0;
	scroller->axis_holding = 0;

	/* Succeeded: whether moving content was caught. */
	return scroller->caught;
}

/*
 * Throws the content (or lets it settle) as a finger lifts with a velocity:
 * with a finger's fling, or with a touch pad's momentum from momentum_us.
 * Returns 1 when it flies.
 */
static int
scroller_release(
	struct kl_scroller *scroller,
	uint64_t now_us,
	double vx,
	double vy,
	int pad,
	uint64_t momentum_us)
{
	struct scroll_axis *axis;
	double velocity[2];
	double caught_speed;
	double added;
	double part;
	double speed;
	double slowest;
	double fastest;
	double scale;
	double angle;
	int scrolls;
	int outside;
	int index;

	/* A touch pad's fingers holding it let go. */
	scroller->axis_holding = 0;

	/* The content's velocity is against the finger's; a locked or fixed axis has none. */
	velocity[0] = -vx;
	velocity[1] = -vy;
	for (index = 0; index < 2; index++) {
		axis = &scroller->axes[index];
		scrolls = axis_scrolls(axis);
		if (axis->locked || !scrolls)
			velocity[index] = 0.0;

		/* The motion that starts now is measured in today's pixels. */
		axis->unit = scroller->scale;
	}

	/* Its speed. */
	speed = sqrt(velocity[0] * velocity[0] + velocity[1] * velocity[1]);

	/* The slowest and the fastest throw of the finger or of the touch pad. */
	slowest = KL_SCROLLER_FLING_MIN;
	fastest = SCROLL_SPEED_MAX;
	if (pad) {
		slowest = KL_SCROLLER_PAD_FLING_MIN;
		fastest = SCROLL_PAD_SPEED_MAX;
	}
	slowest *= scroller->scale;
	fastest *= scroller->scale;

	/* Too slow to fling: every axis settles. */
	if (speed < slowest) {
		for (index = 0; index < 2; index++)
			axis_settle(&scroller->axes[index], now_us, velocity[index], pad);
		scroller->caught = 0;
		return 0;
	}

	/* A fling soon after a catch, the same way, adds the caught speed. */
	if (scroller->caught && now_us - scroller->caught_us <= SCROLL_ACCELERATE_WITHIN) {
		angle = angle_between(velocity[0], velocity[1], scroller->caught_vx, scroller->caught_vy);
		if (angle <= SCROLL_ACCELERATE_ANGLE) {
			caught_speed = sqrt(scroller->caught_vx * scroller->caught_vx + scroller->caught_vy * scroller->caught_vy);

			/* A touch pad's adds all of it; a finger's on the screen only a part of a slow one. */
			added = caught_speed;
			if (!pad) {
				part = SCROLL_ADD_SCALE * pow(caught_speed / scroller->scale, SCROLL_ADD_POWER) * scroller->scale;
				if (part < added)
					added = part;
			}
			scale = (speed + added) / speed;
			velocity[0] *= scale;
			velocity[1] *= scale;
			speed += added;
		}
	}

	/* The catch is used up. */
	scroller->caught = 0;

	/* No faster than the fastest fling. */
	if (speed > fastest) {
		scale = fastest / speed;
		velocity[0] *= scale;
		velocity[1] *= scale;
		speed = fastest;
	}

	/*
	 * Each axis flies with its share of the speed (both stop together and
	 * the direction holds): a finger's fling, which ends where the whole
	 * speed has slowed enough, or a touch pad's momentum; an axis past a
	 * bound comes back.
	 */
	for (index = 0; index < 2; index++) {
		axis = &scroller->axes[index];
		outside = axis_outside(axis, axis->position);
		if (outside) {
			axis_settle(axis, now_us, velocity[index], pad);
		} else if (velocity[index] == 0.0) {
			axis->mode = SCROLL_REST;
		} else if (pad) {
			axis_momentum(axis, momentum_us, velocity[index], speed);
		} else {
			axis_fling(axis, now_us, velocity[index], speed);
		}
	}

	/* Succeeded: a fling. */
	return 1;
}

/* Puts an axis under another rubber band, keeping what shows of a pull past a bound. */
static void
axis_stiffen(
	struct scroll_axis *axis,
	double stiffness)
{
	double bound;
	double shown;
	int outside;

	/* The same band: the position stays as it is. */
	if (axis->stiffness == stiffness)
		return;

	/* Past a bound, the pull that shows the same under the new one. */
	outside = axis_outside(axis, axis->position);
	if (outside) {
		bound = axis_nearest_bound(axis, axis->position);
		shown = rubber(axis->position - bound, axis->viewport, axis->stiffness);
		axis->position = bound + rubber_pull(shown, axis->viewport, stiffness);
	}
	axis->stiffness = stiffness;
}

/*
 * Starts a fling on an axis from its position, with its velocity; speed is the
 * whole throw's (both axes'), whose slowing ends the fling of each.
 */
static void
axis_fling(
	struct scroll_axis *axis,
	uint64_t now_us,
	double velocity,
	double speed)
{
	double slow;
	double left;
	unsigned steps;

	/* A fling with no velocity, or too slow already, does not move. */
	slow = SCROLL_FLING_END * axis->unit;
	if (velocity == 0.0 || speed <= slow) {
		axis->mode = SCROLL_REST;
		return;
	}

	/* The first step at which the speed is down to the end's. */
	steps = 0U;
	left = speed;
	while (left > slow) {
		steps++;
		left = speed * pow(SCROLL_KEEP, (double)steps);
	}

	/* Its start, and where it ends. */
	axis->mode = SCROLL_FLING;
	axis->start_us = now_us;
	axis->start_position = axis->position;
	axis->start_velocity = velocity;
	axis->end_step = steps;
	axis->seen = 0.0;
	axis->spring_pending = 0;
}

/*
 * Starts the return to a bound, a finger's spring or a touch pad's rebound:
 * the distance that shows past it, and the velocity.
 */
static void
axis_return(
	struct scroll_axis *axis,
	enum scroll_mode mode,
	uint64_t start_us,
	double bound,
	double distance,
	double velocity)
{
	/* Where it comes back to, from how far, how fast. */
	axis->mode = mode;
	axis->start_us = start_us;
	axis->bound = bound;
	axis->overshoot = distance;
	axis->start_velocity = velocity;
	axis->spring_pending = 0;
}

/*
 * Lets an axis settle: past a bound it comes back from the distance that
 * shows (a touch pad's with its rebound, a finger's with its spring, at the
 * finger's speed as the rubber band shows it), otherwise it rests.
 */
static void
axis_settle(
	struct scroll_axis *axis,
	uint64_t now_us,
	double velocity,
	int pad)
{
	double bound;
	double shown;
	double pulled;
	double stretched;
	double slope;
	int outside;

	/* Within the bounds it stays. */
	outside = axis_outside(axis, axis->position);
	if (!outside) {
		axis->mode = SCROLL_REST;
		axis->spring_pending = 0;
		return;
	}

	/* The bound it is past, and how far past it shows. */
	bound = axis_nearest_bound(axis, axis->position);
	shown = axis_shown(axis);
	if (pad) {
		axis_return(axis, SCROLL_REBOUND, now_us, bound, shown - bound, velocity);
		return;
	}

	/* A finger's speed shows as the rubber band's slope there, c L^2 / (c d + L)^2, lets it. */
	pulled = fabs(axis->position - bound);
	stretched = axis->stiffness * pulled + axis->viewport;
	slope = axis->stiffness * axis->viewport * axis->viewport / (stretched * stretched);
	axis_return(axis, SCROLL_SPRING, now_us, bound, shown - bound, velocity * slope);
}

/*
 * Moves an axis on to a time: a fling or a momentum that passes a bound hands
 * on to a spring or a rebound, one of those that crosses the bound inwards to
 * a fling or a momentum, and each comes to rest, through as many of these as
 * the time passes.  Gives the axis's velocity then and reports whether it
 * still moves by itself.
 */
static int
axis_advance(
	struct scroll_axis *axis,
	uint64_t now_us,
	double *velocity)
{
	enum scroll_mode mode;
	double bound;
	double shown;
	unsigned phase;
	int moving;

	/* Waiting to spring (the bounds shrank under it): the spring starts now, with the screen's rubber band. */
	*velocity = 0.0;
	if (axis->spring_pending) {
		axis->stiffness = SCROLL_RUBBER;
		bound = axis_nearest_bound(axis, axis->position);
		shown = axis_shown(axis);
		axis_return(axis, SCROLL_SPRING, now_us, bound, shown - bound, 0.0);
		return 1;
	}

	/* At rest or dragged: no velocity of its own. */
	if (axis->mode == SCROLL_REST || axis->mode == SCROLL_DRAG)
		return 0;

	/* The phase the axis is in, and those it passes into by the time. */
	moving = 0;
	for (phase = 0U; phase < SCROLL_PHASES; phase++) {
		mode = axis->mode;

		/* On in that phase to the time. */
		if (mode == SCROLL_FLING) {
			moving = fling_advance(axis, now_us, velocity);
		} else if (mode == SCROLL_MOMENTUM) {
			moving = momentum_at(axis, now_us, velocity);
		} else {
			moving = return_at(axis, now_us, velocity);
		}

		/* The same phase still, or at rest: that is where it is. */
		if (axis->mode == mode)
			break;

		/* A phase that ended it. */
		if (axis->mode == SCROLL_REST)
			break;
	}

	/* Succeeded: whether it moves on. */
	if (moving == 0)
		return 0;
	return 1;
}

/*
 * Puts a finger's fling where it is at a time; past a bound its spring takes
 * over from when it reached it, with the speed of that step.
 */
static int
fling_advance(
	struct scroll_axis *axis,
	uint64_t now_us,
	double *velocity)
{
	double t;
	double position;
	double bound;
	double reach;
	double reached;
	double into;
	double most;
	int moving;
	int outside;

	/* Where its steps put it by the time. */
	t = seconds_since(now_us, axis->start_us);
	moving = fling_at(axis, t, &position, velocity);

	/* Within the ends it goes on, or rests where it ended. */
	outside = axis_outside(axis, position);
	if (!outside) {
		axis->position = position;
		axis->seen = t;
		if (moving == 0) {
			axis->mode = SCROLL_REST;
			return 0;
		}
		return 1;
	}

	/* The time it reached the bound, within its step, and its speed there. */
	bound = axis_nearest_bound(axis, position);
	reach = bound - axis->start_position;
	reached = -1.0;
	into = *velocity;
	if (reach * axis->start_velocity >= 0.0)
		reached = fling_when(axis, fabs(reach), &into);

	/* No more than the spring takes. */
	most = SCROLL_INTO_END_MAX * axis->unit;
	if (into > most)
		into = most;
	if (into < -most)
		into = -most;

	/* From that time, the spring. */
	if (reached >= 0.0 && reached + SCROLL_TIME_SLACK >= axis->seen) {
		*velocity = into;
		axis->position = bound;
		axis_return(axis, SCROLL_SPRING, axis->start_us + (uint64_t)(reached * 1.0e6), bound, 0.0, into);
		return 1;
	}

	/* The end moved back past the content: it comes back from where it shows. */
	if (*velocity > most)
		*velocity = most;
	if (*velocity < -most)
		*velocity = -most;
	axis->position = position;
	axis_return(axis, SCROLL_SPRING, now_us, bound, position - bound, *velocity);
	return 1;
}

/* Starts a touch pad's momentum on an axis from its position: its velocity, its part of the whole throw's speed. */
static void
axis_momentum(
	struct scroll_axis *axis,
	uint64_t start_us,
	double velocity,
	double speed)
{
	/* Where and when it starts, and its part of the way. */
	axis->mode = SCROLL_MOMENTUM;
	axis->start_us = start_us;
	axis->start_position = axis->position;
	axis->share = velocity / speed;
	axis->seen = 0.0;
	axis->spring_pending = 0;

	/* The flight, in logical pixels. */
	pad_flight_start(&axis->flight, speed / axis->unit);
}

/* Puts a momentum where it is at a time; past a bound its rebound takes over from when it reached it. */
static int
momentum_at(
	struct scroll_axis *axis,
	uint64_t now_us,
	double *velocity)
{
	struct pad_flight again;
	double t;
	double way;
	double speed;
	double position;
	double bound;
	double reach;
	double reached;
	int moving;
	int outside;

	/* The way the flight has gone by the time. */
	t = seconds_since(now_us, axis->start_us);
	moving = pad_flight_at(&axis->flight, t, &way, &speed);
	position = axis->start_position + axis->share * way * axis->unit;
	*velocity = axis->share * speed * axis->unit;

	/* Within the ends it goes on, or rests where it ended. */
	outside = axis_outside(axis, position);
	if (!outside) {
		axis->position = position;
		axis->seen = t;
		if (moving == 0) {
			axis->mode = SCROLL_REST;
			*velocity = 0.0;
			return 0;
		}
		return 1;
	}

	/* The time it reached the bound, within its step. */
	bound = axis_nearest_bound(axis, position);
	reached = -1.0;
	if (axis->share != 0.0) {
		reach = (bound - axis->start_position) / (axis->share * axis->unit);
		if (reach >= 0.0)
			reached = pad_flight_when(&axis->flight, reach);
	}

	/* From that time, the rebound, with the speed it had there. */
	if (reached >= 0.0 && reached + SCROLL_TIME_SLACK >= axis->seen) {
		again = axis->flight;
		(void)pad_flight_at(&again, reached, &way, &speed);
		*velocity = axis->share * speed * axis->unit;
		axis->position = bound;
		axis_return(axis, SCROLL_REBOUND, axis->start_us + (uint64_t)(reached * 1.0e6), bound, 0.0, *velocity);
		return 1;
	}

	/* The end moved back past the content: it comes back from where it shows. */
	axis->position = position;
	axis_return(axis, SCROLL_REBOUND, now_us, bound, position - bound, *velocity);
	return 1;
}

/*
 * Puts a spring or a rebound where it is at a time: d(t) = (d0 + lead t)
 * e^(-r t) of the distance that shows.  One that comes back inside the ends
 * flies on from there (a finger's with a fling, a touch pad's with its
 * momentum), and one close and slow enough rests at its bound.
 */
static int
return_at(
	struct scroll_axis *axis,
	uint64_t now_us,
	double *velocity)
{
	enum scroll_mode mode;
	double t;
	double side;
	double rate;
	double lead;
	double crossed;
	double speed;
	double onward;
	double decay;
	double distance;
	double target;
	double bound;
	double position;
	uint64_t crossed_us;
	int outside;
	int resting;

	/* The side of the end it is on. */
	mode = axis->mode;
	t = seconds_since(now_us, axis->start_us);
	side = 1.0;
	if (axis->overshoot < 0.0)
		side = -1.0;
	if (axis->overshoot == 0.0 && axis->start_velocity < 0.0)
		side = -1.0;

	/* Its rate, and the part of the start that pushes it: a finger's spring has v0 + r d0, a touch pad's rebound 0.31 v0. */
	if (mode == SCROLL_REBOUND) {
		rate = SCROLL_REBOUND_RATE;
		lead = SCROLL_REBOUND_SPEED * axis->start_velocity;
	} else {
		rate = SCROLL_SPRING_RATE;
		lead = axis->start_velocity + rate * axis->overshoot;
	}

	/* Pushed back inside: from when it crosses the bound it flies on, if that is fast enough. */
	if (lead * side < 0.0) {
		crossed = -axis->overshoot / lead;
		if (crossed <= t && crossed <= SCROLL_SPRING_LONGEST) {
			decay = exp(-rate * crossed);
			crossed_us = axis->start_us + (uint64_t)(crossed * 1.0e6);
			axis->position = axis->bound;

			/* A finger's flies on at the spring's speed there, and rests when that is too slow. */
			if (mode == SCROLL_SPRING) {
				onward = lead * decay;
				speed = fabs(onward);
				axis_fling(axis, crossed_us, onward, speed);
				*velocity = 0.0;
				if (axis->mode == SCROLL_REST)
					return 0;
				*velocity = onward;
				return 1;
			}

			/* A touch pad's at v0 e^(-r t). */
			onward = axis->start_velocity * decay;
			speed = fabs(onward);
			if (speed < KL_SCROLLER_PAD_FLING_MIN * axis->unit) {
				axis->mode = SCROLL_REST;
				*velocity = 0.0;
				return 0;
			}

			/* The flight from the bound, the way v0 goes. */
			*velocity = onward;
			axis_momentum(axis, crossed_us, onward, speed);
			return 1;
		}
	}

	/* The distance and its speed. */
	decay = exp(-rate * t);
	distance = (axis->overshoot + lead * t) * decay;
	*velocity = (lead - rate * (axis->overshoot + lead * t)) * decay;

	/* An end that moved back past the return's: it goes on from where it shows to the new end. */
	outside = axis_outside(axis, axis->bound);
	if (outside) {
		target = axis->bound + distance;
		bound = axis_nearest_bound(axis, axis->bound);
		distance = target - bound;
		axis_return(axis, mode, now_us, bound, distance, *velocity);
		t = 0.0;
	}

	/* Close and slow enough, or long enough: at the bound, at rest. */
	resting = 0;
	if (distance < SCROLL_SPRING_CLOSE * axis->unit && distance > -SCROLL_SPRING_CLOSE * axis->unit &&
	    *velocity < SCROLL_SPRING_SLOW * axis->unit && *velocity > -SCROLL_SPRING_SLOW * axis->unit)
		resting = 1;
	if (t >= SCROLL_SPRING_LONGEST)
		resting = 1;
	if (resting) {
		axis->position = axis->bound;
		axis->mode = SCROLL_REST;
		*velocity = 0.0;
		return 0;
	}

	/* Past an end the position is the pull that shows the distance; within the ends (they grew), the distance itself. */
	position = axis->bound + distance;
	outside = axis_outside(axis, position);
	if (outside)
		position = axis->bound + rubber_pull(distance, axis->viewport, axis->stiffness);
	axis->position = position;

	/* Succeeded: it comes back on. */
	return 1;
}

/*
 * Gives a fling's position and velocity t seconds after it started, between
 * its steps on a line.  Returns 1 while it moves, 0 from its last step on (it
 * stays there, at no velocity).
 */
static int
fling_at(
	const struct scroll_axis *axis,
	double t,
	double *position,
	double *velocity)
{
	double place;
	double before;
	double after;
	unsigned step;

	/*
	 * The time counted in steps (a time before the start is the start).  Times
	 * the steps of a second, so that a time on a step's edge counts whole.
	 */
	place = t * SCROLL_STEPS;
	if (place < 0.0)
		place = 0.0;

	/* Past the last step: at the end, at rest. */
	if (place >= (double)axis->end_step) {
		*position = axis->start_position + fling_way(axis, axis->end_step);
		*velocity = 0.0;
		return 0;
	}

	/* The ways at the edges of the step that holds the time. */
	step = (unsigned)place;
	before = fling_way(axis, step);
	after = fling_way(axis, step + 1U);

	/* Succeeded: the place within the step, on its line. */
	*position = axis->start_position + before + (after - before) * (place - (double)step);
	*velocity = (after - before) * SCROLL_STEPS;
	return 1;
}

/* Gives the way a fling has gone after a number of steps, signed as its velocity. */
static double
fling_way(
	const struct scroll_axis *axis,
	unsigned steps)
{
	double left;
	double way;

	/* What the steps keep of the speed, and the way the lost speed made. */
	left = pow(SCROLL_KEEP, (double)steps);
	way = axis->start_velocity * SCROLL_GLIDE * (1.0 - left);

	/* Succeeded: the way. */
	return way;
}

/*
 * Gives the seconds after the start at which a fling has gone a way (px, not
 * signed) and its velocity in that step, or a number below 0 when it ends
 * short of the way.
 */
static double
fling_when(
	const struct scroll_axis *axis,
	double way,
	double *velocity)
{
	double before;
	double after;
	double part;
	double seconds;
	unsigned step;

	/* The steps in turn, up to the one that reaches the way. */
	for (step = 0U; step < axis->end_step; step++) {
		before = fabs(fling_way(axis, step));
		after = fabs(fling_way(axis, step + 1U));
		if (after >= way) {
			*velocity = (fling_way(axis, step + 1U) - fling_way(axis, step)) * SCROLL_STEPS;
			part = (way - before) / (after - before);
			seconds = ((double)step + part) / SCROLL_STEPS;
			return seconds;
		}
	}

	/* It ends short of it. */
	return -1.0;
}

/* Gives the seconds from a start to now (zero when now is earlier). */
static double
seconds_since(
	uint64_t now_us,
	uint64_t start_us)
{
	/* A time before the start counts as the start. */
	if (now_us <= start_us)
		return 0.0;

	/* Succeeded: the seconds between. */
	return (double)(now_us - start_us) / 1.0e6;
}

/* Gives the angle between two directions in degrees (180 when either is zero). */
static double
angle_between(
	double ax,
	double ay,
	double bx,
	double by)
{
	double lengths;
	double cosine;
	double angle;

	/* A direction of no length is as far from any as can be. */
	lengths = sqrt(ax * ax + ay * ay) * sqrt(bx * bx + by * by);
	if (lengths <= 0.0)
		return SCROLL_HALF_TURN;

	/* The cosine, kept within its range against rounding. */
	cosine = (ax * bx + ay * by) / lengths;
	if (cosine > 1.0)
		cosine = 1.0;
	if (cosine < -1.0)
		cosine = -1.0;

	/* Succeeded: the angle. */
	angle = acos(cosine) * SCROLL_HALF_TURN / M_PI;
	return angle;
}

/* Finds the slot of a track's move of an age (0 the newest). */
static unsigned
axis_track_slot(
	const struct kl_axis_track *track,
	unsigned age)
{
	unsigned slot;

	/* Back from the next free slot. */
	slot = (track->next + KL_AXIS_TRACK_SAMPLES - 1U - age) % KL_AXIS_TRACK_SAMPLES;

	/* Reports the slot. */
	return slot;
}
