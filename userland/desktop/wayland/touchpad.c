/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The touch pad layer: a touch pad's fingers made into a pointer.
 *
 * The kernel reports a touch pad as a multitouch device of protocol B with
 * BTN_LEFT for the pad pressed (a click pad), and makes no gesture of the
 * fingers.  This file makes them:
 *
 *   - one finger moving moves the pointer, faster the faster it moves;
 *   - a short touch that hardly moves is a tap: one finger the left
 *     button, two the right one, three the middle one;
 *   - a finger that touches again within TAP_DRAG_MS of a tap and moves
 *     drags with the left button held until it lifts, the press made where
 *     the tap was; one that lifts again at once makes the second click of
 *     a double click;
 *   - the pad pressed is the left button (the right one with two fingers on
 *     the pad), and moving while it is pressed drags; the finger's first
 *     millimetre after the press is not motion, so the press itself does
 *     not move the pointer;
 *   - two fingers moving together scroll, in the natural direction (the
 *     content follows the fingers) unless that is turned off.
 *
 * A scroll's distance for the clients is the fingers' travel times a gain
 * that grows with their speed (pointer-accel.c, kwl_scroll_gain), times the
 * user's scroll speed, in 24.8 fixed point; the speed is the travel of the latest reports over their
 * time, counted afresh when the fingers' number changes, after a pause or
 * when they turn by more than a right angle.  The wheel notches for the
 * desktop's own uses stay the plain travel.  When two fingers come to the
 * pad a scroll of nothing is given (their rest, which stops what still
 * glides), and their lifting is told even if they never scrolled.
 *
 * The gestures:
 *
 *   - two fingers of which one (or both) touches within EDGE_UM of the
 *     bottom edge and that move up, of the left edge and move right, or of
 *     the right edge and move left, are a gesture (BOTTOM2, LEFT2, RIGHT2)
 *     rather than a scroll (one finger in the band is enough):
 *     the first DECIDE_UM of their mean travel decides, and is held back
 *     meanwhile (a touch that turns out to be a scroll scrolls by it then);
 *   - the band is judged where each finger landed, measured from the
 *     axes' least and largest places alike, and fingers that land up to
 *     STAGGER_MS apart are one landing even if the first one has moved
 *     meanwhile (fingers seldom land at once);
 *   - both fingers a little further in, but beside the same edge (within
 *     EDGE_BOTH_UM of it), started there too: some pads tell a fingertip
 *     laid on the edge as several millimetres in.  One finger that far in
 *     is not enough, so an ordinary scroll keeps scrolling;
 *   - two fingers from the top edge, judged by the same bands, that move
 *     down are TOP2 (Wiseview in the shell, BOTTOM2 being App Home);
 *   - BOTTOM2 and TOP2 are made only by fingers that rested first: both on
 *     the pad for EDGE_REST_MS, counted from the second one's landing, with
 *     a mean travel of at most EDGE_REST_UM.  Then they swipe at any speed.
 *     Fingers that move further before are no swipe of these edges until
 *     they lift: they scroll at once, by what was held back too (or are
 *     another gesture, below).  A scroll that happens to begin at one of
 *     these edges goes the same way as the swipe, and only the rest tells
 *     them apart.  Fingers that came to the edge from elsewhere, or stop
 *     there while they scroll, did not land in the band.  The other
 *     gestures ask no rest;
 *   - some pads take a fingertip resting at the top edge for a palm until it
 *     moves.  A palm moves, taps and scrolls nothing, but the time it lay
 *     there counts as the finger's rest once it becomes a finger within
 *     EDGE_PALM_UM of where it came;
 *   - while the shell asks for it (kwl_touchpad_set_down: App Home shows,
 *     whose swipe down closes it), two fingers that move down, mostly down, and are not
 *     TOP2 are DOWN2 wherever they landed, also from the top edge without a rest; such a touch away from the edges
 *     is then decided by its first DECIDE_UM too, and scrolls by what was
 *     held back when it goes otherwise (App Home's pages turn by it);
 *   - the end of a touch of two fingers that rested or scrolled (all of them
 *     lifted, or one of them) is told as SWIPE2's end, after its scrolling,
 *     so that the shell can make one swipe one step;
 *   - three fingers that move up (DECIDE3_UM, mostly up) are UP3; three
 *     fingers moving otherwise do nothing (they move no pointer);
 *   - a tap of three fingers is TAP3 (the switcher), not the middle button,
 *     which pressing the pad with three fingers still gives.
 *
 * A gesture follows the fingers: it begins, reports their travel along its
 * way (inward from its edge, or up) with every report, and ends when they
 * lift (with their speed) or is given up when a finger more comes.  The
 * pad's size (kwl_touchpad_set_size) is needed for the edges; without it
 * only UP3 and TAP3 are made.
 *
 * A tap's click, its press and its release, is given when the finger lifts
 * (only then is it a tap), so the click completes at once.  A touch within TAP_DRAG_MS after it holds no button and
 * moves no pointer until it is a drag (it moved DRAG_START_UM: the press
 * comes then, before the motion held back) or a second tap (the second
 * click).  The file knows nothing of the seat; input.c applies the
 * actions.  The evdev codes are written here as numbers: they are the same
 * on every operating system.
 */

#include "touchpad.h"
#include "pointer-accel.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

/* The evdev event types and codes a touch pad's reports use. */
#define TOUCHPAD_EV_KEY			0x01U
#define TOUCHPAD_EV_ABS			0x03U
#define TOUCHPAD_ABS_MT_SLOT		0x2fU
#define TOUCHPAD_ABS_MT_POSITION_X	0x35U
#define TOUCHPAD_ABS_MT_POSITION_Y	0x36U
#define TOUCHPAD_ABS_MT_TOOL_TYPE	0x37U
#define TOUCHPAD_ABS_MT_TRACKING_ID	0x39U

/* The tool of a contact that the pad does not take for a finger. */
#define TOUCHPAD_MT_TOOL_PALM		0x02

/* A tap: at most this long (of one finger, and of more) and this far (micrometres), and the time a drag may start after it. */
#define TAP_ONE_MS			250U
#define TAP_MORE_MS			180U
#define TAP_TRAVEL_UM			3000
#define TAP_DRAG_MS			300U

/* The travel that makes a touch after a tap a drag, and the press's quiet travel (micrometres). */
#define DRAG_START_UM			1000
#define PRESS_QUIET_UM			1000

/* The finger travel of one wheel notch when two fingers scroll (micrometres). */
#define SCROLL_NOTCH_UM			KWL_TOUCHPAD_NOTCH_UM

/*
 * A scroll's speed: a report is taken as this long at least and at most
 * (ms), the reports older than SCROLL_WINDOW_MS count no more, and a gap of
 * SCROLL_PAUSE_MS counts afresh.
 */
#define SCROLL_FRAME_MS_LEAST		1U
#define SCROLL_FRAME_MS_MOST		150U
#define SCROLL_WINDOW_MS		150U
#define SCROLL_PAUSE_MS			150U

/* The 256ths of a pixel in one (the clients' scroll is in 24.8 fixed point). */
#define SCROLL_FIXED_ONE		256.0

/* The user's scrolling speed, in percent: its least, its most and the plain distance. */
#define SCROLL_SPEED_MIN		25
#define SCROLL_SPEED_MAX		300
#define SCROLL_SPEED_PLAIN		100

/* The band beside each edge that counts when one finger of the two is in it (micrometres). */
#define EDGE_UM				6000

/* The wider band beside each edge that counts when both fingers are in the same one (micrometres). */
#define EDGE_BOTH_UM			10000

/* The travel that decides a two-finger and a three-finger gesture (micrometres). */
#define DECIDE_UM			4000
#define DECIDE3_UM			8000

/* Two fingers that land at most this far apart in time landed together: the edges are judged where they landed. */
#define STAGGER_MS			150U

/* The edges a finger of a two-finger touch started in. */
#define EDGE_BOTTOM			0x1U
#define EDGE_LEFT			0x2U
#define EDGE_RIGHT			0x4U
#define EDGE_TOP			0x8U

/* Whether a touch of two or three fingers is decided: not yet, as no gesture (a scroll, or nothing), or as a gesture. */
#define DECIDED_NOT			0U
#define DECIDED_OTHER			1U
#define DECIDED_GESTURE			2U
#define DECIDED_SPENT			3U

/*
 * A gesture's speed is its travel over about the last SPEED_WINDOW_MS,
 * never divided by less than SPEED_SPAN_MS: reports read in a burst (the
 * compositor late, the reports bunched) then give no false flick (T1-126).
 */
#define SPEED_WINDOW_MS			100U
#define SPEED_SPAN_MS			50U

/*
 * How long two fingers rest at the bottom or the top edge before their swipe
 * is that edge's gesture, and how far (micrometres) resting fingers may
 * shake.
 */
#define EDGE_REST_MS			200U
#define EDGE_REST_UM			2000

/*
 * How far from where it came a palm may become a finger and have rested
 * until then (micrometres).  A contact that comes over the edge is first told
 * on the edge itself: as the fingertip lies down its place shifts in by 4 mm
 * and sideways by up to 2 mm without the finger moving.
 */
#define EDGE_PALM_UM			8000

/*
 * The pointer's gain in pixels per millimetre, in 1/256: the level's slow
 * gain up to SPEED_SLOW millimetres per second, rising to its fast gain at
 * SPEED_FAST and above.  None keeps one gain at every speed.
 */
#define SPEED_SLOW			20
#define SPEED_FAST			150
#define ACCELERATION_LEVELS		4

/* Each level's slow and fast gains (none, mild, medium, strong), in 1/256 pixels per millimetre. */
static const int64_t gain_slow[ACCELERATION_LEVELS] = { 8 * 256, 6 * 256, 5 * 256, 4 * 256 };
static const int64_t gain_fast[ACCELERATION_LEVELS] = { 8 * 256, 11 * 256, 15 * 256, 20 * 256 };

/* The time between reports the speed is measured over, at least and at most (milliseconds). */
#define FRAME_MS_LEAST			1U
#define FRAME_MS_MOST			50U

static int finger_present(const struct kwl_touchpad_finger *finger);
static void finger_follow(const struct kwl_touchpad *pad, struct kwl_touchpad_finger *finger, uint64_t now_ms);
static int64_t finger_distance_um(const struct kwl_touchpad *pad, const struct kwl_touchpad_finger *finger, int32_t from_x, int32_t from_y);
static unsigned active_fingers(const struct kwl_touchpad *pad);
static void take_button(struct kwl_touchpad *pad, unsigned fingers, struct kwl_touchpad_actions *actions);
static void touch_begin(struct kwl_touchpad *pad, uint64_t now_ms, unsigned fingers, struct kwl_touchpad_actions *actions);
static void take_motion(struct kwl_touchpad *pad, uint64_t now_ms, unsigned fingers, struct kwl_touchpad_actions *actions);
static void touch_end(struct kwl_touchpad *pad, uint64_t now_ms, struct kwl_touchpad_actions *actions);
static void pointer_motion(struct kwl_touchpad *pad, uint64_t now_ms, int64_t dx_um, int64_t dy_um, struct kwl_touchpad_actions *actions);
static void scroll(struct kwl_touchpad *pad, uint64_t now_ms, uint64_t since_ms, int64_t dx_um, int64_t dy_um, struct kwl_touchpad_actions *actions);
static double scroll_speed_gain(struct kwl_touchpad *pad, uint64_t now_ms, uint64_t since_ms, int64_t dx_um, int64_t dy_um);
static void scroll_forget(struct kwl_touchpad *pad);
static void tap_finish(struct kwl_touchpad *pad);
static void tap_drag_begin(struct kwl_touchpad *pad, struct kwl_touchpad_actions *actions);
static void swipe_finish(struct kwl_touchpad *pad, struct kwl_touchpad_actions *actions);
static void fingers_changed(struct kwl_touchpad *pad, uint64_t now_ms, unsigned fingers, struct kwl_touchpad_actions *actions);
static uint32_t edges_of_fingers(const struct kwl_touchpad *pad);
static int fingers_landed_together(const struct kwl_touchpad *pad);
static void gesture_motion(struct kwl_touchpad *pad, uint64_t now_ms, unsigned fingers, int64_t dx_um, int64_t dy_um, struct kwl_touchpad_actions *actions);
static void gesture_begin(struct kwl_touchpad *pad, uint64_t now_ms, uint32_t gesture, unsigned fingers, struct kwl_touchpad_actions *actions);
static void gesture_end(struct kwl_touchpad *pad, uint32_t phase, uint64_t now_ms, struct kwl_touchpad_actions *actions);
static void gesture_sample(struct kwl_touchpad *pad, uint64_t now_ms);
static int64_t gesture_speed_at(const struct kwl_touchpad *pad, uint64_t now_ms);
static int64_t gesture_along(uint32_t gesture, int64_t dx_um, int64_t dy_um);
static void push_gesture(struct kwl_touchpad_actions *actions, uint32_t gesture, uint32_t phase, int64_t travel_um, int64_t speed);
static uint64_t fingers_came_ms(const struct kwl_touchpad *pad, uint64_t now_ms);
static void rest_take(struct kwl_touchpad *pad, uint64_t now_ms);
static void edge_rest(struct kwl_touchpad *pad, uint64_t now_ms, struct kwl_touchpad_actions *actions);
static void push_edge(struct kwl_touchpad_actions *actions, uint32_t edge, uint32_t became, int64_t travel_um, uint32_t rest_ms);
static void push_button(struct kwl_touchpad_actions *actions, uint32_t button, uint32_t pressed);
static void push_motion(struct kwl_touchpad_actions *actions, int32_t dx, int32_t dy);
static void push_scroll(struct kwl_touchpad_actions *actions, int32_t vertical, int32_t horizontal, int32_t vertical_fixed, int32_t horizontal_fixed);
static void push_rest(struct kwl_touchpad *pad, struct kwl_touchpad_actions *actions);
static int64_t magnitude(int64_t value);

/*
 * Starts a touch pad with no finger on it, of a resolution in units per
 * millimetre (a resolution below one is taken as one).
 */
void
kwl_touchpad_init(
	struct kwl_touchpad *pad,
	int32_t resolution_x,
	int32_t resolution_y)
{
	unsigned index;

	/* Nothing is known yet. */
	memset(pad, 0, sizeof(*pad));

	/* No slot holds a finger. */
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++)
		pad->fingers[index].tracking = -1;

	/* The units, at least one per millimetre. */
	pad->resolution_x = resolution_x;
	if (pad->resolution_x < 1)
		pad->resolution_x = 1;
	pad->resolution_y = resolution_y;
	if (pad->resolution_y < 1)
		pad->resolution_y = 1;

	/* Scrolling follows the fingers unless the user turns it off, at its plain speed; the medium curve. */
	pad->natural_scroll = 1;
	pad->acceleration = KWL_ACCEL_MEDIUM;
	pad->scroll_speed = SCROLL_SPEED_PLAIN;
	pad->tap = KWL_TOUCHPAD_TAP_NONE;
}

/*
 * Gives the pad's size, its largest place across and down in its units
 * (the axes' maxima, the least places being zero), which the edges'
 * gestures need.
 */
void
kwl_touchpad_set_size(
	struct kwl_touchpad *pad,
	int32_t x_max,
	int32_t y_max)
{
	/* Axes that start at zero. */
	kwl_touchpad_set_range(pad, 0, x_max, 0, y_max);
}

/*
 * Gives the pad's least and largest places across and down in its units
 * (the axes' minima and maxima), which the edges' gestures are measured
 * from: each edge from its own end of the axis.
 */
void
kwl_touchpad_set_range(
	struct kwl_touchpad *pad,
	int32_t x_min,
	int32_t x_max,
	int32_t y_min,
	int32_t y_max)
{
	/* A range of nothing is not known: no edge then. */
	pad->x_min = 0;
	pad->y_min = 0;
	pad->x_max = 0;
	pad->y_max = 0;
	if (x_max > x_min && y_max > y_min) {
		pad->x_min = x_min;
		pad->y_min = y_min;
		pad->x_max = x_max;
		pad->y_max = y_max;
	}
}

/*
 * Takes the user's feel: the acceleration's level, whether the scrolling
 * follows the fingers, and the scrolling's speed in percent (a level or a
 * speed out of range: the nearest).
 */
void
kwl_touchpad_set_feel(
	struct kwl_touchpad *pad,
	int32_t acceleration,
	int32_t natural,
	int32_t scroll_speed)
{
	/* The level, kept in the table. */
	if (acceleration < 0)
		acceleration = 0;
	if (acceleration >= (int32_t)ACCELERATION_LEVELS)
		acceleration = (int32_t)ACCELERATION_LEVELS - 1;
	pad->acceleration = acceleration;

	/* The scrolling's direction. */
	pad->natural_scroll = natural != 0;

	/* The scrolling's speed, kept in its range. */
	if (scroll_speed < SCROLL_SPEED_MIN)
		scroll_speed = SCROLL_SPEED_MIN;
	if (scroll_speed > SCROLL_SPEED_MAX)
		scroll_speed = SCROLL_SPEED_MAX;
	pad->scroll_speed = scroll_speed;
}

/*
 * Takes whether two fingers moving down are DOWN2 (the shell asks it while
 * App Home shows) rather than a scroll; a touch already decided
 * keeps its decision.
 */
void
kwl_touchpad_set_down(
	struct kwl_touchpad *pad,
	int32_t on)
{
	/* From the next decision on. */
	pad->down2 = on != 0;
}

/*
 * Takes whether the pad has no edges (the shell asks it while a game has the
 * screen): two fingers then scroll at once wherever they landed, without the
 * rest.  A touch on the pad keeps the edges it landed at.
 */
void
kwl_touchpad_set_edges_off(
	struct kwl_touchpad *pad,
	int32_t off)
{
	/* From the next landing on. */
	pad->edges_off = off != 0;
}

/*
 * Takes one event of a report: a slot chosen, a finger's tracking
 * identifier or place, or the pad's button.
 */
void
kwl_touchpad_event(
	struct kwl_touchpad *pad,
	uint16_t type,
	uint16_t code,
	int32_t value)
{
	struct kwl_touchpad_finger *finger;

	/* The pad pressed or let go. */
	if (type == TOUCHPAD_EV_KEY && code == KWL_TOUCHPAD_BUTTON_LEFT) {
		pad->button_down = 0;
		if (value != 0)
			pad->button_down = 1;
		pad->button_changed = 1;
		return;
	}

	/* Every other event of a finger is an absolute one. */
	if (type != TOUCHPAD_EV_ABS)
		return;

	/* The slot the next events address. */
	if (code == TOUCHPAD_ABS_MT_SLOT) {
		pad->slot = value;
		return;
	}

	/* The finger of the slot addressed; a slot past the table is set aside. */
	if (pad->slot < 0 || (uint32_t)pad->slot >= KWL_TOUCHPAD_SLOTS)
		return;
	finger = &pad->fingers[pad->slot];

	/* A finger comes (a new identifier) or goes (-1). */
	if (code == TOUCHPAD_ABS_MT_TRACKING_ID) {
		finger->tracking = value;
		finger->fresh = 0;
		finger->contact_new = 0;
		if (value >= 0) {
			finger->fresh = 1;
			finger->contact_new = 1;
		}

		/* The finger's place follows. */
		return;
	}

	/* A finger, or a contact the pad does not take for one. */
	if (code == TOUCHPAD_ABS_MT_TOOL_TYPE) {
		finger->palm = 0;
		if (value == TOUCHPAD_MT_TOOL_PALM)
			finger->palm = 1;
		return;
	}

	/* Its place across; a new finger starts where it is. */
	if (code == TOUCHPAD_ABS_MT_POSITION_X) {
		finger->x = value;
		if (finger->fresh)
			finger->last_x = value;
		return;
	}

	/* Its place down. */
	if (code == TOUCHPAD_ABS_MT_POSITION_Y) {
		finger->y = value;
		if (finger->fresh)
			finger->last_y = value;
	}
}

/*
 * Ends a report: the button, the touch's beginning, the motion or the
 * scrolling, and the touch's end (a tap) become actions.
 */
void
kwl_touchpad_frame(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	struct kwl_touchpad_actions *actions)
{
	uint64_t came_ms;
	unsigned fingers;
	unsigned index;
	int present;

	/* Nothing to do yet; the fingers now on the pad. */
	actions->count = 0;
	fingers = active_fingers(pad);

	/* Each contact's landing, and how long it rests there. */
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++)
		finger_follow(pad, &pad->fingers[index], now_ms);

	/* The pad pressed or let go. */
	if (pad->button_changed)
		take_button(pad, fingers, actions);

	/* A touch begins when the first finger comes. */
	if (pad->fingers_before == 0U && fingers != 0U)
		touch_begin(pad, now_ms, fingers, actions);

	/* The most fingers the touch had. */
	if (fingers > pad->touch_fingers)
		pad->touch_fingers = fingers;

	/* The touch is as old as its oldest contact, which may have been a palm until now. */
	came_ms = fingers_came_ms(pad, now_ms);
	if (came_ms < pad->touch_start_ms)
		pad->touch_start_ms = came_ms;

	/* A finger came or went during the touch: a gesture under way ends or is given up, a new count starts deciding. */
	if (fingers != 0U &&
	    fingers != pad->fingers_before &&
	    pad->fingers_before != 0U)
		fingers_changed(pad, now_ms, fingers, actions);

	/* The fingers' motion moves the pointer or scrolls. */
	if (fingers != 0U)
		take_motion(pad, now_ms, fingers, actions);

	/* A touch ends when the last finger goes: perhaps a tap. */
	if (pad->fingers_before != 0U && fingers == 0U)
		touch_end(pad, now_ms, actions);

	/* The places at this report's end are where the next report's motion is measured from. */
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++) {
		pad->fingers[index].last_x = pad->fingers[index].x;
		pad->fingers[index].last_y = pad->fingers[index].y;
		pad->fingers[index].fresh = 0;
		pad->fingers[index].contact_new = 0;

		/* Whether the next report finds a finger here already. */
		present = finger_present(&pad->fingers[index]);
		pad->fingers[index].counted = 0;
		if (present)
			pad->fingers[index].counted = 1;
	}

	/* Succeeded: the next report starts from these fingers. */
	pad->fingers_before = fingers;
	pad->last_frame_ms = now_ms;
}

/*
 * Lets time pass: a tap whose drag did not come in time stops waiting for
 * it (its click was given at its lift, so no button moves).
 */
void
kwl_touchpad_tick(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	struct kwl_touchpad_actions *actions)
{
	/* Nothing to do yet. */
	actions->count = 0;

	/* A tap waiting for a drag that did not come waits no more. */
	if (pad->tap == KWL_TOUCHPAD_TAP_PENDING && now_ms >= pad->tap_deadline_ms)
		tap_finish(pad);
}

/*
 * Tells when kwl_touchpad_tick has work next (kwl_milliseconds' clock): the
 * end of a tap's drag time, or UINT64_MAX when nothing waits for time.
 */
uint64_t
kwl_touchpad_due(
	const struct kwl_touchpad *pad)
{
	/* Only a tap waiting for its drag waits for time. */
	if (pad->tap == KWL_TOUCHPAD_TAP_PENDING)
		return pad->tap_deadline_ms;

	/* Nothing waits. */
	return UINT64_MAX;
}

/*
 * Lets every button the pad holds go and gives up a gesture under way (the
 * device is going away).
 */
void
kwl_touchpad_release_all(
	struct kwl_touchpad *pad,
	struct kwl_touchpad_actions *actions)
{
	/* Nothing to do yet. */
	actions->count = 0;

	/* A tap drag's left button; a tap's click is complete and holds none. */
	if (pad->tap == KWL_TOUCHPAD_TAP_DRAG) {
		push_button(actions, KWL_TOUCHPAD_BUTTON_LEFT, 0U);
		actions->actions[0].drag = 1U;
	}

	/* Forgets the tap and the motion held back for it. */
	pad->tap = KWL_TOUCHPAD_TAP_NONE;
	pad->tap_held_x = 0;
	pad->tap_held_y = 0;

	/* The pad's own press. */
	if (pad->button_sent != 0U)
		push_button(actions, pad->button_sent, 0U);
	pad->button_sent = 0;

	/* A gesture under way is given up. */
	if (pad->gesture != KWL_TOUCHPAD_GESTURE_NONE) {
		gesture_end(pad, KWL_TOUCHPAD_PHASE_CANCEL, pad->last_frame_ms, actions);
		pad->decided = DECIDED_SPENT;
	}

	/* A touch that scrolled has gone with the device. */
	swipe_finish(pad, actions);
}

/* Tells whether a slot holds a finger: a contact that is no palm. */
static int
finger_present(
	const struct kwl_touchpad_finger *finger)
{
	/* No contact at all. */
	if (finger->tracking < 0)
		return 0;

	/* One that the pad does not take for a finger. */
	if (finger->palm)
		return 0;

	/* Succeeded: it is a finger. */
	return 1;
}

/*
 * Follows one slot at a report's end: where and when its contact came, where
 * and when its finger landed (a palm that became a finger lands now), and
 * when the contact left the place it came to.
 */
static void
finger_follow(
	const struct kwl_touchpad *pad,
	struct kwl_touchpad_finger *finger,
	uint64_t now_ms)
{
	int64_t away_um;
	int present;

	/* A slot without a contact has nothing to follow. */
	if (finger->tracking < 0)
		return;

	/* A contact that came in this report rests where it came. */
	if (finger->contact_new) {
		finger->contact_x = finger->x;
		finger->contact_y = finger->y;
		finger->contact_ms = now_ms;
		finger->left_ms = 0;
		finger->came_ms = now_ms;
	}

	/* A palm is not followed further. */
	present = finger_present(finger);
	if (!present)
		return;

	/* A palm that became a finger has no motion yet; far from where it came, it has not rested. */
	if (!finger->counted && !finger->contact_new) {
		finger->fresh = 1;
		finger->last_x = finger->x;
		finger->last_y = finger->y;
		away_um = finger_distance_um(pad, finger, finger->contact_x, finger->contact_y);
		if (away_um > EDGE_PALM_UM) {
			finger->contact_x = finger->x;
			finger->contact_y = finger->y;
			finger->contact_ms = now_ms;
			finger->left_ms = 0;
		}
	}

	/* A finger that came in this report landed here and now. */
	if (finger->fresh) {
		finger->start_x = finger->x;
		finger->start_y = finger->y;
		finger->start_ms = now_ms;
		return;
	}

	/* One that has gone further than a resting finger shakes has left. */
	away_um = finger_distance_um(pad, finger, finger->start_x, finger->start_y);
	if (finger->left_ms == 0U && away_um > EDGE_REST_UM)
		finger->left_ms = now_ms;
}

/* Measures how far a finger is from a place, across and down together (micrometres). */
static int64_t
finger_distance_um(
	const struct kwl_touchpad *pad,
	const struct kwl_touchpad_finger *finger,
	int32_t from_x,
	int32_t from_y)
{
	int64_t across;
	int64_t down;

	/* Each way in micrometres. */
	across = magnitude((int64_t)(finger->x - from_x) * 1000 / pad->resolution_x);
	down = magnitude((int64_t)(finger->y - from_y) * 1000 / pad->resolution_y);

	/* Succeeded: both together. */
	return across + down;
}

/* Counts the fingers on the pad. */
static unsigned
active_fingers(
	const struct kwl_touchpad *pad)
{
	unsigned count;
	unsigned index;
	int present;

	/* Every slot with a contact that is no palm holds a finger. */
	count = 0;
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++) {
		present = finger_present(&pad->fingers[index]);
		if (present)
			count++;
	}

	/* Succeeded: the number of fingers. */
	return count;
}

/*
 * Takes the pad pressed (the left button, the right one with two fingers
 * on the pad, the middle one with three) or let go (the button the press
 * was given as).
 */
static void
take_button(
	struct kwl_touchpad *pad,
	unsigned fingers,
	struct kwl_touchpad_actions *actions)
{
	uint32_t button;

	/* The change is taken. */
	pad->button_changed = 0;

	/* A press: a tap waiting for its drag waits no more. */
	if (pad->button_down && pad->button_sent == 0U) {
		tap_finish(pad);

		/* A touch after a tap that presses the pad is a press, not the tap's drag or second click; its held motion goes. */
		if (pad->tap == KWL_TOUCHPAD_TAP_SECOND) {
			pad->tap = KWL_TOUCHPAD_TAP_NONE;
			pad->tap_held_x = 0;
			pad->tap_held_y = 0;
		}

		/* A gesture under way is given up, and the touch makes no other. */
		if (pad->gesture != KWL_TOUCHPAD_GESTURE_NONE) {
			gesture_end(pad, KWL_TOUCHPAD_PHASE_CANCEL, pad->last_frame_ms, actions);
			pad->decided = DECIDED_SPENT;
		}

		/* The button of the fingers on the pad. */
		button = KWL_TOUCHPAD_BUTTON_LEFT;
		if (fingers == 2U) {
			button = KWL_TOUCHPAD_BUTTON_RIGHT;
		} else if (fingers >= 3U) {
			button = KWL_TOUCHPAD_BUTTON_MIDDLE;
		}

		/* Presses it; this touch is no tap, and the press's own jolt is no motion. */
		push_button(actions, button, 1U);
		pad->button_sent = button;
		pad->touch_clicked = 1;
		pad->press_quiet = 1;
		pad->touch_travel_um = 0;
		return;
	}

	/* A release lets the pressed button go. */
	if (!pad->button_down && pad->button_sent != 0U) {
		push_button(actions, pad->button_sent, 0U);
		pad->button_sent = 0;
		pad->press_quiet = 0;
	}
}

/*
 * Begins a touch: its time and fingers; a touch within a tap's drag time
 * may become a drag or the second tap of a double click, and two fingers
 * at once rest on the pad.
 */
static void
touch_begin(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	unsigned fingers,
	struct kwl_touchpad_actions *actions)
{
	uint64_t came_ms;

	/* A tap whose time ran out waits no more before this touch counts. */
	if (pad->tap == KWL_TOUCHPAD_TAP_PENDING && now_ms >= pad->tap_deadline_ms)
		tap_finish(pad);

	/* One finger within the time may be the tap's drag or second tap, unless it lay there as a palm before the tap: its motion is held back until it shows which. */
	came_ms = fingers_came_ms(pad, now_ms);
	if (pad->tap == KWL_TOUCHPAD_TAP_PENDING) {
		if (fingers == 1U && came_ms + TAP_DRAG_MS >= pad->tap_deadline_ms) {
			pad->tap = KWL_TOUCHPAD_TAP_SECOND;
			pad->tap_held_x = 0;
			pad->tap_held_y = 0;
		} else {
			tap_finish(pad);
		}
	}

	/* The touch: when it began, its fingers, no travel yet, and whether the pad is pressed. */
	pad->touch_start_ms = now_ms;
	pad->touch_fingers = fingers;
	pad->touch_travel_um = 0;
	pad->touch_clicked = 0;
	if (pad->button_sent != 0U)
		pad->touch_clicked = 1;
	pad->scroll_travel_x_um = 0;
	pad->scroll_travel_y_um = 0;
	pad->scroll_remainder_x = 0.0;
	pad->scroll_remainder_y = 0.0;
	pad->scrolled = 0U;
	pad->rested = 0U;
	scroll_forget(pad);

	/* No gesture yet; two fingers that came at once start deciding, with the edges they touched. */
	pad->gesture = KWL_TOUCHPAD_GESTURE_NONE;
	pad->decided = DECIDED_NOT;
	pad->edges = 0;
	pad->gesture_dx_um = 0;
	pad->gesture_dy_um = 0;
	pad->gathering = 0U;
	pad->rest_from_ms = now_ms;
	pad->rest_ms = 0U;
	pad->rested_at_edge = 0U;
	if (fingers == 2U) {
		pad->edges = edges_of_fingers(pad);
		rest_take(pad, now_ms);
		push_rest(pad, actions);
	}
}

/*
 * Takes the fingers' motion since the last report: with one finger, the
 * pad pressed or a tap drag, the finger that moved most moves the pointer;
 * with two fingers and nothing pressed, they scroll.
 */
static void
take_motion(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	unsigned fingers,
	struct kwl_touchpad_actions *actions)
{
	const struct kwl_touchpad_finger *finger;
	int64_t dx_um;
	int64_t dy_um;
	int64_t best_dx_um;
	int64_t best_dy_um;
	int64_t sum_dx_um;
	int64_t sum_dy_um;
	int64_t best;
	int64_t size;
	unsigned moving;
	unsigned index;
	int present;

	/* Measures each finger that was on the pad at the last report too. */
	best_dx_um = 0;
	best_dy_um = 0;
	best = 0;
	sum_dx_um = 0;
	sum_dy_um = 0;
	moving = 0;
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++) {
		/* A slot without a finger, or with one that came in this report, has no motion. */
		finger = &pad->fingers[index];
		present = finger_present(finger);
		if (!present || finger->fresh)
			continue;

		/* Its motion in micrometres. */
		dx_um = (int64_t)(finger->x - finger->last_x) * 1000 / pad->resolution_x;
		dy_um = (int64_t)(finger->y - finger->last_y) * 1000 / pad->resolution_y;
		sum_dx_um += dx_um;
		sum_dy_um += dy_um;
		moving++;

		/* The finger that moved most. */
		size = magnitude(dx_um) + magnitude(dy_um);
		if (size > best) {
			best = size;
			best_dx_um = dx_um;
			best_dy_um = dy_um;
		}
	}

	/* No finger to measure (every one came in this report). */
	if (moving == 0U)
		return;

	/* The touch's travel, which decides a tap and a drag. */
	pad->touch_travel_um += best;

	/* The fingers left after a gesture move nothing. */
	if (pad->decided == DECIDED_SPENT)
		return;

	/* A touch after a tap that moves far enough is a drag: the press, where the tap was, then the motion held back. */
	if (pad->tap == KWL_TOUCHPAD_TAP_SECOND && pad->touch_travel_um >= DRAG_START_UM)
		tap_drag_begin(pad, actions);

	/* Two or three fingers with nothing pressed: a gesture, a scroll (two), or nothing (three). */
	if (fingers >= 2U &&
	    pad->button_sent == 0U &&
	    pad->tap == KWL_TOUCHPAD_TAP_NONE) {
		gesture_motion(pad, now_ms, fingers, sum_dx_um / (int64_t)moving, sum_dy_um / (int64_t)moving, actions);
		return;
	}

	/* The press's first millimetre is not motion. */
	if (pad->press_quiet) {
		if (pad->touch_travel_um < PRESS_QUIET_UM)
			return;
		pad->press_quiet = 0;
	}

	/* Otherwise the finger that moved most moves the pointer. */
	pointer_motion(pad, now_ms, best_dx_um, best_dy_um, actions);
}

/*
 * Ends a touch: a tap drag lets its button go; a second quick tap makes
 * the second click of a double click; a tap of one finger clicks the left
 * button and waits the drag time for a drag; a tap of two fingers clicks
 * the right button, of three it is TAP3.
 */
static void
touch_end(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	struct kwl_touchpad_actions *actions)
{
	uint64_t duration;
	uint64_t longest;
	unsigned tapped;

	/* One finger may take longer: nothing waits for a tap's end, and a finger laid down that long and lifted where it was asks for a click. */
	longest = TAP_MORE_MS;
	if (pad->touch_fingers == 1U)
		longest = TAP_ONE_MS;

	/* Whether the touch was a tap: short, hardly moving, the pad not pressed. */
	duration = now_ms - pad->touch_start_ms;
	tapped = 0;
	if (duration <= longest && pad->touch_travel_um < TAP_TRAVEL_UM && !pad->touch_clicked)
		tapped = 1;

	/* The scrolling's remainder goes with the touch, and a touch that scrolled or rested says it has lifted. */
	pad->scroll_travel_x_um = 0;
	pad->scroll_travel_y_um = 0;
	pad->scroll_remainder_x = 0.0;
	pad->scroll_remainder_y = 0.0;
	swipe_finish(pad, actions);

	/* A gesture ends with its fingers. */
	if (pad->gesture != KWL_TOUCHPAD_GESTURE_NONE) {
		gesture_end(pad, KWL_TOUCHPAD_PHASE_END, now_ms, actions);
		return;
	}

	/* A tap drag ends with its finger. */
	if (pad->tap == KWL_TOUCHPAD_TAP_DRAG) {
		push_button(actions, KWL_TOUCHPAD_BUTTON_LEFT, 0U);
		actions->actions[actions->count - 1U].drag = 1U;
		actions->actions[actions->count - 1U].tapped = tapped;
		pad->tap = KWL_TOUCHPAD_TAP_NONE;
		return;
	}

	/*
	 * A touch after a tap that never became a drag: the first click was
	 * complete already, and the motion held back goes (the pointer stays
	 * where the clicks were).
	 */
	if (pad->tap == KWL_TOUCHPAD_TAP_SECOND) {
		/* Forgets the tap and the motion held back for it. */
		pad->tap = KWL_TOUCHPAD_TAP_NONE;
		pad->tap_held_x = 0;
		pad->tap_held_y = 0;

		/* A quick second touch is the second click of a double click; a long still one adds nothing. */
		if (tapped) {
			push_button(actions, KWL_TOUCHPAD_BUTTON_LEFT, 1U);
			push_button(actions, KWL_TOUCHPAD_BUTTON_LEFT, 0U);
		}

		/* The touch after the tap is done. */
		return;
	}

	/* A touch that was no tap ends here. */
	if (!tapped)
		return;

	/* A tap of one finger: the left click at once, and a drag or a second tap may follow within the drag time. */
	if (pad->touch_fingers == 1U) {
		push_button(actions, KWL_TOUCHPAD_BUTTON_LEFT, 1U);
		push_button(actions, KWL_TOUCHPAD_BUTTON_LEFT, 0U);
		pad->tap = KWL_TOUCHPAD_TAP_PENDING;
		pad->tap_deadline_ms = now_ms + TAP_DRAG_MS;
		return;
	}

	/* A tap of two fingers clicks the right button; of three or more it is the switcher's gesture (D1). */
	if (pad->touch_fingers == 2U) {
		push_button(actions, KWL_TOUCHPAD_BUTTON_RIGHT, 1U);
		push_button(actions, KWL_TOUCHPAD_BUTTON_RIGHT, 0U);
	} else {
		push_gesture(actions, KWL_TOUCHPAD_GESTURE_TAP3, KWL_TOUCHPAD_PHASE_END, 0, 0);
	}
}

/*
 * Moves the pointer by a finger's motion: micrometres to pixels at a gain
 * that grows with the finger's speed, the fractions kept for the next
 * report.
 */
static void
pointer_motion(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	int64_t dx_um,
	int64_t dy_um,
	struct kwl_touchpad_actions *actions)
{
	uint64_t elapsed;
	int64_t speed;
	int64_t gain;
	int64_t slow;
	int64_t fast;
	int64_t x;
	int64_t y;

	/* The time since the last report, within reason. */
	elapsed = now_ms - pad->last_frame_ms;
	if (elapsed < FRAME_MS_LEAST)
		elapsed = FRAME_MS_LEAST;
	if (elapsed > FRAME_MS_MOST)
		elapsed = FRAME_MS_MOST;

	/* The finger's speed in millimetres per second (micrometres per millisecond). */
	speed = (magnitude(dx_um) + magnitude(dy_um)) / (int64_t)elapsed;

	/* The gain of the user's level: slow, fast, or between them in proportion. */
	slow = gain_slow[pad->acceleration];
	fast = gain_fast[pad->acceleration];
	gain = slow;
	if (speed >= SPEED_FAST) {
		gain = fast;
	} else if (speed > SPEED_SLOW) {
		gain = slow + (fast - slow) * (speed - SPEED_SLOW) / (SPEED_FAST - SPEED_SLOW);
	}

	/* The motion in 1/256 pixels, with what the last reports left over. */
	x = dx_um * gain / 1000 + pad->motion_remainder_x;
	y = dy_um * gain / 1000 + pad->motion_remainder_y;

	/* Whole pixels move the pointer; the fractions wait. */
	pad->motion_remainder_x = x % 256;
	pad->motion_remainder_y = y % 256;
	x /= 256;
	y /= 256;

	/* A touch after a tap holds its motion back until it is a drag, so the drag's press is where the tap was. */
	if (pad->tap == KWL_TOUCHPAD_TAP_SECOND) {
		pad->tap_held_x += x;
		pad->tap_held_y += y;
		return;
	}

	/* The motion, when there is any. */
	if (x != 0 || y != 0)
		push_motion(actions, (int32_t)x, (int32_t)y);
}

/*
 * Scrolls by two fingers' motion over the time since since_ms: the travel
 * times the gain at their speed, in 24.8 fixed point, for the clients, and
 * one notch for every SCROLL_NOTCH_UM of the plain travel for the desktop's
 * own uses of the wheel (App Home's pages, the volume, the tabs); the
 * content follows the fingers when the scrolling is natural.
 */
static void
scroll(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	uint64_t since_ms,
	int64_t dx_um,
	int64_t dy_um,
	struct kwl_touchpad_actions *actions)
{
	int64_t vertical;
	int64_t horizontal;
	int32_t vertical_fixed;
	int32_t horizontal_fixed;
	double gain;
	double fixed_x;
	double fixed_y;

	/* The fingers' travel, with what earlier reports left over; the touch has scrolled. */
	pad->scroll_travel_x_um += dx_um;
	pad->scroll_travel_y_um += dy_um;
	pad->scrolled = 1U;

	/* Whole notches; the rest waits. */
	vertical = pad->scroll_travel_y_um / SCROLL_NOTCH_UM;
	horizontal = pad->scroll_travel_x_um / SCROLL_NOTCH_UM;
	pad->scroll_travel_y_um -= vertical * SCROLL_NOTCH_UM;
	pad->scroll_travel_x_um -= horizontal * SCROLL_NOTCH_UM;

	/*
	 * The distance in 256ths of a pixel, one gain for both axes (a gain for
	 * each would bend a slanting way), what is less than a 256th waiting
	 * for the next report.
	 */
	gain = scroll_speed_gain(pad, now_ms, since_ms, dx_um, dy_um);

	/* The user's scroll speed scales the distance, not how the fingers' speed is measured. */
	gain = gain * (double)pad->scroll_speed / (double)SCROLL_SPEED_PLAIN;
	fixed_x = (double)dx_um / 1000.0 * gain * SCROLL_FIXED_ONE + pad->scroll_remainder_x;
	fixed_y = (double)dy_um / 1000.0 * gain * SCROLL_FIXED_ONE + pad->scroll_remainder_y;
	horizontal_fixed = (int32_t)fixed_x;
	vertical_fixed = (int32_t)fixed_y;
	pad->scroll_remainder_x = fixed_x - (double)horizontal_fixed;
	pad->scroll_remainder_y = fixed_y - (double)vertical_fixed;

	/* Natural scrolling moves the content with the fingers: the other way from the fingers' direction. */
	if (pad->natural_scroll) {
		vertical = -vertical;
		horizontal = -horizontal;
		vertical_fixed = -vertical_fixed;
		horizontal_fixed = -horizontal_fixed;
	}

	/* The scrolling, when there is any. */
	if (vertical_fixed != 0 ||
	    horizontal_fixed != 0 ||
	    vertical != 0 ||
	    horizontal != 0)
		push_scroll(actions, (int32_t)vertical, (int32_t)horizontal, vertical_fixed, horizontal_fixed);
}

/*
 * Takes a report of scrolling into the speed's history and gives the gain
 * at the fingers' speed: the travel of the latest reports over their time,
 * this one among them.  The history starts again after a pause and when
 * the fingers turn by more than a right angle.
 */
static double
scroll_speed_gain(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	uint64_t since_ms,
	int64_t dx_um,
	int64_t dy_um)
{
	uint64_t elapsed;
	uint64_t total_ms;
	double total_um;
	unsigned age;
	unsigned slot;

	/* How long this report's travel took, within reason. */
	elapsed = now_ms - since_ms;
	if (elapsed < SCROLL_FRAME_MS_LEAST)
		elapsed = SCROLL_FRAME_MS_LEAST;
	if (elapsed > SCROLL_FRAME_MS_MOST)
		elapsed = SCROLL_FRAME_MS_MOST;

	/* A pause, or a turn back (a negative inner product with the last way), counts afresh. */
	if (now_ms - pad->last_frame_ms >= SCROLL_PAUSE_MS) {
		scroll_forget(pad);
	} else if (dx_um * pad->scroll_way_x_um + dy_um * pad->scroll_way_y_um < 0) {
		scroll_forget(pad);
	}

	/* A still report before the fingers' first move is no part of their speed: it may be the one that brought a finger. */
	if (dx_um == 0 && dy_um == 0 && pad->scroll_sample_count == 0U)
		return kwl_scroll_gain(0.0);

	/* The way this report went, when it moved. */
	if (dx_um != 0 || dy_um != 0) {
		pad->scroll_way_x_um = dx_um;
		pad->scroll_way_y_um = dy_um;
	}

	/* This report in the history, the oldest giving way. */
	pad->scroll_sample_um[pad->scroll_sample_next] = sqrt((double)dx_um * (double)dx_um + (double)dy_um * (double)dy_um);
	pad->scroll_sample_ms[pad->scroll_sample_next] = elapsed;
	pad->scroll_sample_at[pad->scroll_sample_next] = now_ms;
	pad->scroll_sample_next = (pad->scroll_sample_next + 1U) % KWL_TOUCHPAD_SCROLL_SAMPLES;
	if (pad->scroll_sample_count < KWL_TOUCHPAD_SCROLL_SAMPLES)
		pad->scroll_sample_count++;

	/* The travel and the time of the latest reports, from this one back, none older than the window. */
	total_um = 0.0;
	total_ms = 0;
	for (age = 1; age <= pad->scroll_sample_count; age++) {
		slot = (pad->scroll_sample_next + KWL_TOUCHPAD_SCROLL_SAMPLES - age) % KWL_TOUCHPAD_SCROLL_SAMPLES;
		if (now_ms - pad->scroll_sample_at[slot] >= SCROLL_WINDOW_MS)
			break;
		total_um += pad->scroll_sample_um[slot];
		total_ms += pad->scroll_sample_ms[slot];
	}

	/* Succeeded: micrometres over milliseconds are millimetres a second. */
	return kwl_scroll_gain(total_um / (double)total_ms);
}

/* Forgets the reports a scroll's speed is averaged over. */
static void
scroll_forget(
	struct kwl_touchpad *pad)
{
	/* No report and no way. */
	pad->scroll_sample_next = 0;
	pad->scroll_sample_count = 0;
	pad->scroll_way_x_um = 0;
	pad->scroll_way_y_um = 0;
}

/*
 * A finger came or went while the pad is touched: a gesture under way
 * ends (fingers lifting one after the other) or is given up (a finger
 * more), and the rest of the touch does nothing; otherwise the new count
 * starts deciding afresh (fingers seldom land in the same report).  Two
 * fingers keep the edges they landed in while the touch has hardly moved,
 * or when they landed within STAGGER_MS of each other however far the
 * first one moved meanwhile.  Two fingers that are now on the pad rest.
 */
static void
fingers_changed(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	unsigned fingers,
	struct kwl_touchpad_actions *actions)
{
	int together;

	/* A gesture under way. */
	if (pad->gesture != KWL_TOUCHPAD_GESTURE_NONE) {
		if (fingers > pad->gesture_fingers) {
			gesture_end(pad, KWL_TOUCHPAD_PHASE_CANCEL, now_ms, actions);
		} else {
			gesture_end(pad, KWL_TOUCHPAD_PHASE_END, now_ms, actions);
		}

		/* The rest of the touch neither scrolls nor makes another gesture. */
		pad->decided = DECIDED_SPENT;
		return;
	}

	/* A spent touch stays so. */
	if (pad->decided == DECIDED_SPENT)
		return;

	/* A touch that scrolled or rested says it has lifted (a finger of the two went). */
	swipe_finish(pad, actions);

	/* A new count decides afresh, and its speed is counted afresh. */
	pad->decided = DECIDED_NOT;
	pad->edges = 0;
	pad->gesture_dx_um = 0;
	pad->gesture_dy_um = 0;
	pad->gathering = 0U;
	pad->rest_from_ms = now_ms;
	pad->rest_ms = 0U;
	pad->rested_at_edge = 0U;
	scroll_forget(pad);

	/* Only two fingers have edges to keep. */
	if (fingers != 2U)
		return;

	/* Two fingers that landed together, or a touch that has hardly moved, keep their edges. */
	together = fingers_landed_together(pad);
	if (together || pad->touch_travel_um < TAP_TRAVEL_UM)
		pad->edges = edges_of_fingers(pad);

	/* A second finger may have rested as a palm until now; a finger that went leaves two that start to rest. */
	if (pad->fingers_before < 2U)
		rest_take(pad, now_ms);

	/* Two fingers have come to the pad. */
	push_rest(pad, actions);
}

/*
 * Tells the edges the fingers on the pad landed in (EDGE_* bits; none
 * while the pad's size is not known or the shell wants none).  One finger of the two in an edge's
 * band is enough (fingers seldom land side by side along an edge), and a
 * wider band beside each edge counts when both fingers are in it.  Each
 * band is measured inward from its own end of the axis, the least place
 * for the left and the top edges and the largest for the right and the
 * bottom ones, and a finger is judged where it landed, not where it has
 * moved since.
 */
static uint32_t
edges_of_fingers(
	const struct kwl_touchpad *pad)
{
	const struct kwl_touchpad_finger *finger;
	int32_t band_x;
	int32_t band_y;
	int32_t both_x;
	int32_t both_y;
	uint32_t edges;
	unsigned left;
	unsigned right;
	unsigned top;
	unsigned bottom;
	unsigned index;
	int present;

	/* The shell wants none now. */
	if (pad->edges_off != 0U)
		return 0;

	/* Without the size there is no edge. */
	if (pad->x_max <= 0 || pad->y_max <= 0)
		return 0;

	/* The band in units, and no edge until a finger is inside its band. */
	band_x = (int32_t)((int64_t)EDGE_UM * pad->resolution_x / 1000);
	band_y = (int32_t)((int64_t)EDGE_UM * pad->resolution_y / 1000);
	both_x = (int32_t)((int64_t)EDGE_BOTH_UM * pad->resolution_x / 1000);
	both_y = (int32_t)((int64_t)EDGE_BOTH_UM * pad->resolution_y / 1000);
	edges = 0;
	left = 0;
	right = 0;
	top = 0;
	bottom = 0;
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++) {
		/* Each finger. */
		finger = &pad->fingers[index];
		present = finger_present(finger);
		if (!present)
			continue;

		/* An edge it landed near is the touch's. */
		if (finger->start_y >= pad->y_max - band_y)
			edges |= EDGE_BOTTOM;
		if (finger->start_x <= pad->x_min + band_x)
			edges |= EDGE_LEFT;
		if (finger->start_x >= pad->x_max - band_x)
			edges |= EDGE_RIGHT;
		if (finger->start_y <= pad->y_min + band_y)
			edges |= EDGE_TOP;

		/* The wider bands count their fingers. */
		if (finger->start_x <= pad->x_min + both_x)
			left++;
		if (finger->start_x >= pad->x_max - both_x)
			right++;
		if (finger->start_y <= pad->y_min + both_y)
			top++;
		if (finger->start_y >= pad->y_max - both_y)
			bottom++;
	}

	/* Both fingers beside the same edge started there. */
	if (left >= 2U)
		edges |= EDGE_LEFT;
	if (right >= 2U)
		edges |= EDGE_RIGHT;
	if (top >= 2U)
		edges |= EDGE_TOP;
	if (bottom >= 2U)
		edges |= EDGE_BOTTOM;

	/* Succeeded: the edges. */
	return edges;
}

/*
 * Tells whether the fingers on the pad landed together: the last of them
 * at most STAGGER_MS after the first.  One that was a palm landed when its
 * contact came.
 */
static int
fingers_landed_together(
	const struct kwl_touchpad *pad)
{
	const struct kwl_touchpad_finger *finger;
	uint64_t earliest;
	uint64_t latest;
	unsigned found;
	unsigned index;
	int present;

	/* The first and the last landing among the fingers on the pad. */
	earliest = 0;
	latest = 0;
	found = 0;
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++) {
		/* Each finger. */
		finger = &pad->fingers[index];
		present = finger_present(finger);
		if (!present)
			continue;

		/* The first finger seen sets both ends; the others widen them. */
		if (!found) {
			earliest = finger->contact_ms;
			latest = finger->contact_ms;
			found = 1;
		} else if (finger->contact_ms < earliest) {
			earliest = finger->contact_ms;
		} else if (finger->contact_ms > latest) {
			latest = finger->contact_ms;
		}
	}

	/* No finger landed at all. */
	if (!found)
		return 0;

	/* Landings further apart than STAGGER_MS are two touches' worth. */
	if (latest - earliest > STAGGER_MS)
		return 0;

	/* Succeeded: the fingers landed together. */
	return 1;
}

/*
 * Takes two or three fingers' mean motion with nothing pressed: a gesture
 * under way follows it; an undecided touch gathers it until it decides;
 * a touch decided as no gesture scrolls (two fingers) or does nothing.
 */
static void
gesture_motion(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	unsigned fingers,
	int64_t dx_um,
	int64_t dy_um,
	struct kwl_touchpad_actions *actions)
{
	int64_t delta;
	int64_t across;
	int64_t down;
	uint32_t gesture;

	/* A gesture under way: its travel and speed. */
	if (pad->gesture != KWL_TOUCHPAD_GESTURE_NONE) {
		delta = gesture_along(pad->gesture, dx_um, dy_um);
		pad->gesture_travel_um += delta;
		gesture_sample(pad, now_ms);
		pad->gesture_speed = gesture_speed_at(pad, now_ms);
		push_gesture(actions, pad->gesture, KWL_TOUCHPAD_PHASE_UPDATE, pad->gesture_travel_um, pad->gesture_speed);
		return;
	}

	/* A spent touch does nothing. */
	if (pad->decided == DECIDED_SPENT)
		return;

	/* Decided as no gesture: two fingers scroll, three do nothing. */
	if (pad->decided == DECIDED_OTHER) {
		if (fingers == 2U)
			scroll(pad, now_ms, pad->last_frame_ms, dx_um, dy_um, actions);
		return;
	}

	/* Two fingers that touch no edge scroll at once, unless a swipe down is a gesture now. */
	if (fingers == 2U && pad->edges == 0U && !pad->down2) {
		pad->decided = DECIDED_OTHER;
		scroll(pad, now_ms, pad->last_frame_ms, dx_um, dy_um, actions);
		return;
	}

	/* Two fingers that have rested long enough where they landed swipe from here: what they shook meanwhile is no travel. */
	if (fingers == 2U &&
	    (pad->edges & (EDGE_BOTTOM | EDGE_TOP)) != 0U &&
	    !pad->rested_at_edge &&
	    now_ms - pad->rest_from_ms >= EDGE_REST_MS) {
		pad->rested_at_edge = 1U;
		pad->rest_ms = (uint32_t)(now_ms - pad->rest_from_ms);
		pad->gathering = 0U;
		pad->gesture_dx_um = 0;
		pad->gesture_dy_um = 0;
	}

	/* Undecided: the travel gathers until it decides, from the report before the first of it. */
	if (!pad->gathering) {
		pad->gathering = 1U;
		pad->gather_from_ms = pad->last_frame_ms;
	}
	pad->gesture_dx_um += dx_um;
	pad->gesture_dy_um += dy_um;

	/* Fingers that moved before they had rested leave the bottom and the top edges, and scroll at once when nothing else is asked. */
	if (fingers == 2U && (pad->edges & (EDGE_BOTTOM | EDGE_TOP)) != 0U && !pad->rested_at_edge) {
		edge_rest(pad, now_ms, actions);
		if (pad->edges == 0U && !pad->down2) {
			pad->decided = DECIDED_OTHER;
			scroll(pad, now_ms, pad->gather_from_ms, pad->gesture_dx_um, pad->gesture_dy_um, actions);
			return;
		}
	}

	/* Not far enough yet decides nothing. */
	across = magnitude(pad->gesture_dx_um);
	down = magnitude(pad->gesture_dy_um);
	if (fingers == 2U && across + down < DECIDE_UM)
		return;
	if (fingers >= 3U && across + down < DECIDE3_UM)
		return;

	/* Two fingers: inward from an edge they touch, mostly along it. */
	gesture = KWL_TOUCHPAD_GESTURE_NONE;
	if (fingers == 2U) {
		if ((pad->edges & EDGE_BOTTOM) != 0U &&
		    pad->gesture_dy_um < 0 &&
		    down >= 2 * across)
			gesture = KWL_TOUCHPAD_GESTURE_BOTTOM2;
		if ((pad->edges & EDGE_LEFT) != 0U &&
		    pad->gesture_dx_um > 0 &&
		    across >= 2 * down)
			gesture = KWL_TOUCHPAD_GESTURE_LEFT2;
		if ((pad->edges & EDGE_RIGHT) != 0U &&
		    pad->gesture_dx_um < 0 &&
		    across >= 2 * down)
			gesture = KWL_TOUCHPAD_GESTURE_RIGHT2;
		if ((pad->edges & EDGE_TOP) != 0U &&
		    pad->gesture_dy_um > 0 &&
		    down >= 2 * across)
			gesture = KWL_TOUCHPAD_GESTURE_TOP2;

		/* The bottom and the top edges' swipe is told, for the log. */
		if (gesture == KWL_TOUCHPAD_GESTURE_BOTTOM2 || gesture == KWL_TOUCHPAD_GESTURE_TOP2)
			push_edge(actions, gesture, gesture, down, pad->rest_ms);

		/* Down from anywhere else, or from the top edge without a rest, while the shell asks for it. */
		if (gesture == KWL_TOUCHPAD_GESTURE_NONE &&
		    pad->down2 &&
		    pad->gesture_dy_um > 0 &&
		    down >= 2 * across)
			gesture = KWL_TOUCHPAD_GESTURE_DOWN2;
	}

	/* Three fingers: up, mostly up. */
	if (fingers >= 3U &&
	    pad->gesture_dy_um < 0 &&
	    down >= 2 * across)
		gesture = KWL_TOUCHPAD_GESTURE_UP3;

	/* No gesture: two fingers scroll by what was held back, over the time it gathered in. */
	if (gesture == KWL_TOUCHPAD_GESTURE_NONE) {
		pad->decided = DECIDED_OTHER;
		if (fingers == 2U)
			scroll(pad, now_ms, pad->gather_from_ms, pad->gesture_dx_um, pad->gesture_dy_um, actions);
		return;
	}

	/* The gesture begins with the travel so far. */
	gesture_begin(pad, now_ms, gesture, fingers, actions);
}

/* Tells when the oldest contact among the fingers on the pad came (now when there is none). */
static uint64_t
fingers_came_ms(
	const struct kwl_touchpad *pad,
	uint64_t now_ms)
{
	uint64_t earliest;
	unsigned index;
	int present;

	/* The first coming of them all. */
	earliest = now_ms;
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++) {
		present = finger_present(&pad->fingers[index]);
		if (present && pad->fingers[index].came_ms < earliest)
			earliest = pad->fingers[index].came_ms;
	}

	/* Succeeded: when it came. */
	return earliest;
}

/*
 * Takes how long the two fingers now on the pad have rested already, which
 * is more than nothing only when a contact was a palm before: from the later
 * contact's coming until the first of them left its place, or still.
 */
static void
rest_take(
	struct kwl_touchpad *pad,
	uint64_t now_ms)
{
	const struct kwl_touchpad_finger *finger;
	uint64_t from_ms;
	uint64_t until_ms;
	unsigned index;
	unsigned left;
	int present;

	/* The later coming, and the first leaving. */
	from_ms = 0;
	until_ms = now_ms;
	left = 0;
	for (index = 0; index < KWL_TOUCHPAD_SLOTS; index++) {
		/* Each finger. */
		finger = &pad->fingers[index];
		present = finger_present(finger);
		if (!present)
			continue;

		/* The rest begins with the later one and ends with the first to go. */
		if (finger->contact_ms > from_ms)
			from_ms = finger->contact_ms;
		if (finger->left_ms != 0U) {
			left = 1;
			if (finger->left_ms < until_ms)
				until_ms = finger->left_ms;
		}
	}

	/* Both still rest: the rest goes on from when it began. */
	if (!left) {
		pad->rest_from_ms = from_ms;
		return;
	}

	/* One has gone: a rest that was long enough before counts, a shorter one does not. */
	if (until_ms < from_ms + EDGE_REST_MS)
		return;
	pad->rest_ms = (uint32_t)(until_ms - from_ms);
	pad->rested_at_edge = 1U;
}

/*
 * Follows two fingers that landed at the bottom or the top edge and have not
 * rested long enough: while they hardly move their rest goes on; once they
 * move further the touch is no longer from those edges.
 */
static void
edge_rest(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	struct kwl_touchpad_actions *actions)
{
	int64_t across;
	int64_t down;

	/* Still resting. */
	across = magnitude(pad->gesture_dx_um);
	down = magnitude(pad->gesture_dy_um);
	if (across + down <= EDGE_REST_UM) {
		pad->rest_ms = (uint32_t)(now_ms - pad->rest_from_ms);
		return;
	}

	/* One that went the swipe's way is told, for the log. */
	if ((pad->edges & EDGE_BOTTOM) != 0U && pad->gesture_dy_um < 0 && down >= 2 * across)
		push_edge(actions, KWL_TOUCHPAD_GESTURE_BOTTOM2, KWL_TOUCHPAD_GESTURE_NONE, down, pad->rest_ms);
	if ((pad->edges & EDGE_TOP) != 0U && pad->gesture_dy_um > 0 && down >= 2 * across)
		push_edge(actions, KWL_TOUCHPAD_GESTURE_TOP2, KWL_TOUCHPAD_GESTURE_NONE, down, pad->rest_ms);

	/* The left and the right edges, which ask no rest, stay the touch's. */
	pad->edges &= ~(EDGE_BOTTOM | EDGE_TOP);
}

/* Begins a gesture with the fingers' travel so far. */
static void
gesture_begin(
	struct kwl_touchpad *pad,
	uint64_t now_ms,
	uint32_t gesture,
	unsigned fingers,
	struct kwl_touchpad_actions *actions)
{
	/* Under way, from the travel that decided it; this touch is no tap. */
	pad->gesture = gesture;
	pad->gesture_fingers = fingers;
	pad->decided = DECIDED_GESTURE;
	pad->gesture_travel_um = gesture_along(gesture, pad->gesture_dx_um, pad->gesture_dy_um);
	pad->gesture_speed = 0;
	pad->gesture_sample_next = 0;
	pad->gesture_sample_count = 0;
	gesture_sample(pad, now_ms);
	pad->touch_travel_um += TAP_TRAVEL_UM;
	push_gesture(actions, gesture, KWL_TOUCHPAD_PHASE_BEGIN, pad->gesture_travel_um, 0);
}

/* Ends a gesture (its fingers lifted) or gives it up (a finger more), with its speed at that time. */
static void
gesture_end(
	struct kwl_touchpad *pad,
	uint32_t phase,
	uint64_t now_ms,
	struct kwl_touchpad_actions *actions)
{
	/* The end, with the travel and the speed (fingers that stopped before they lifted are slow). */
	pad->gesture_speed = gesture_speed_at(pad, now_ms);
	push_gesture(actions, pad->gesture, phase, pad->gesture_travel_um, pad->gesture_speed);
	pad->gesture = KWL_TOUCHPAD_GESTURE_NONE;
	pad->gesture_travel_um = 0;
	pad->gesture_speed = 0;
}

/* Keeps the gesture's travel at a report, the oldest kept one giving way. */
static void
gesture_sample(
	struct kwl_touchpad *pad,
	uint64_t now_ms)
{
	/* In the ring. */
	pad->gesture_sample_ms[pad->gesture_sample_next] = now_ms;
	pad->gesture_sample_um[pad->gesture_sample_next] = pad->gesture_travel_um;
	pad->gesture_sample_next = (pad->gesture_sample_next + 1U) % KWL_TOUCHPAD_SAMPLES;
	if (pad->gesture_sample_count < KWL_TOUCHPAD_SAMPLES)
		pad->gesture_sample_count++;
}

/*
 * Measures a gesture's speed at a time (micrometres a second): its travel
 * since the newest kept report at least SPEED_WINDOW_MS old (or the oldest
 * kept), over that time but never less than SPEED_SPAN_MS.
 */
static int64_t
gesture_speed_at(
	const struct kwl_touchpad *pad,
	uint64_t now_ms)
{
	uint64_t base_ms;
	uint64_t span;
	int64_t base_um;
	unsigned found;
	unsigned age;
	unsigned slot;

	/* No report kept: no speed. */
	if (pad->gesture_sample_count == 0U)
		return 0;

	/* From the newest back, the first old enough; else the oldest. */
	base_ms = 0;
	base_um = 0;
	found = 0;
	for (age = 1; age <= pad->gesture_sample_count && !found; age++) {
		slot = (pad->gesture_sample_next + KWL_TOUCHPAD_SAMPLES - age) % KWL_TOUCHPAD_SAMPLES;
		base_ms = pad->gesture_sample_ms[slot];
		base_um = pad->gesture_sample_um[slot];
		if (now_ms >= base_ms && now_ms - base_ms >= SPEED_WINDOW_MS)
			found = 1;
	}

	/* The travel since over the time since, at least SPEED_SPAN_MS. */
	span = SPEED_SPAN_MS;
	if (now_ms >= base_ms && now_ms - base_ms > span)
		span = now_ms - base_ms;

	/* Succeeded: the speed. */
	return (pad->gesture_travel_um - base_um) * 1000 / (int64_t)span;
}

/* Gives a motion along a gesture's way: up for BOTTOM2 and UP3, right for LEFT2, left for RIGHT2, down for TOP2 and DOWN2. */
static int64_t
gesture_along(
	uint32_t gesture,
	int64_t dx_um,
	int64_t dy_um)
{
	/* Each gesture's way. */
	switch (gesture) {
	case KWL_TOUCHPAD_GESTURE_LEFT2:
		return dx_um;
	case KWL_TOUCHPAD_GESTURE_RIGHT2:
		return -dx_um;
	case KWL_TOUCHPAD_GESTURE_TOP2:
	case KWL_TOUCHPAD_GESTURE_DOWN2:
		return dy_um;
	default:
		return -dy_um;
	}
}

/* Ends a tap's wait for its drag (its click is complete already, so no button moves). */
static void
tap_finish(
	struct kwl_touchpad *pad)
{
	/* Only a tap waiting for its drag is ended here. */
	if (pad->tap != KWL_TOUCHPAD_TAP_PENDING)
		return;

	/* No drag may follow the tap any more. */
	pad->tap = KWL_TOUCHPAD_TAP_NONE;
}

/*
 * Begins a tap drag: the left button pressed where the tap was, then the
 * motion the touch made before it was a drag.
 */
static void
tap_drag_begin(
	struct kwl_touchpad *pad,
	struct kwl_touchpad_actions *actions)
{
	/* The press, held until the finger lifts (touch_end). */
	push_button(actions, KWL_TOUCHPAD_BUTTON_LEFT, 1U);
	actions->actions[actions->count - 1U].drag = 1U;
	pad->tap = KWL_TOUCHPAD_TAP_DRAG;

	/* The motion held back, now the drag's. */
	if (pad->tap_held_x != 0 || pad->tap_held_y != 0)
		push_motion(actions, (int32_t)pad->tap_held_x, (int32_t)pad->tap_held_y);

	/* The motion is given, so nothing stays held back. */
	pad->tap_held_x = 0;
	pad->tap_held_y = 0;
}

/* Adds a button's press or release to the actions (a full list keeps the first ones). */
static void
push_button(
	struct kwl_touchpad_actions *actions,
	uint32_t button,
	uint32_t pressed)
{
	struct kwl_touchpad_action *action;

	/* A full list takes no more. */
	if (actions->count >= KWL_TOUCHPAD_ACTIONS)
		return;

	/* The button. */
	action = &actions->actions[actions->count];
	memset(action, 0, sizeof(*action));
	action->kind = KWL_TOUCHPAD_BUTTON;
	action->button = button;
	action->pressed = pressed;
	actions->count++;
}

/* Adds a motion to the actions. */
static void
push_motion(
	struct kwl_touchpad_actions *actions,
	int32_t dx,
	int32_t dy)
{
	struct kwl_touchpad_action *action;

	/* A full list takes no more. */
	if (actions->count >= KWL_TOUCHPAD_ACTIONS)
		return;

	/* The motion. */
	action = &actions->actions[actions->count];
	memset(action, 0, sizeof(*action));
	action->kind = KWL_TOUCHPAD_MOTION;
	action->dx = dx;
	action->dy = dy;
	actions->count++;
}

/* Adds scrolling to the actions. */
static void
push_scroll(
	struct kwl_touchpad_actions *actions,
	int32_t vertical,
	int32_t horizontal,
	int32_t vertical_fixed,
	int32_t horizontal_fixed)
{
	struct kwl_touchpad_action *action;

	/* A full list takes no more. */
	if (actions->count >= KWL_TOUCHPAD_ACTIONS)
		return;

	/* The scrolling. */
	action = &actions->actions[actions->count];
	memset(action, 0, sizeof(*action));
	action->kind = KWL_TOUCHPAD_SCROLL;
	action->vertical = vertical;
	action->horizontal = horizontal;
	action->vertical_fixed = vertical_fixed;
	action->horizontal_fixed = horizontal_fixed;
	actions->count++;
}

/* Adds the rest of two fingers come to the pad, a scroll of nothing, to the actions. */
static void
push_rest(
	struct kwl_touchpad *pad,
	struct kwl_touchpad_actions *actions)
{
	struct kwl_touchpad_action *action;

	/* A full list takes no more. */
	if (actions->count >= KWL_TOUCHPAD_ACTIONS)
		return;

	/* The rest; the fingers' lifting is told after it. */
	action = &actions->actions[actions->count];
	memset(action, 0, sizeof(*action));
	action->kind = KWL_TOUCHPAD_SCROLL;
	action->rest = 1U;
	actions->count++;
	pad->rested = 1U;
}

/* Tells, once, that a touch that scrolled or rested has lifted: SWIPE2's end, after its scrolling. */
static void
swipe_finish(
	struct kwl_touchpad *pad,
	struct kwl_touchpad_actions *actions)
{
	/* A touch that never scrolled or rested says nothing. */
	if (!pad->scrolled && !pad->rested)
		return;

	/* The swipe ends; the next scroll of this touch (fingers landing again) is another. */
	pad->scrolled = 0U;
	pad->rested = 0U;
	push_gesture(actions, KWL_TOUCHPAD_GESTURE_SWIPE2, KWL_TOUCHPAD_PHASE_END, 0, 0);
}

/* Adds a gesture's phase to the actions. */
static void
push_gesture(
	struct kwl_touchpad_actions *actions,
	uint32_t gesture,
	uint32_t phase,
	int64_t travel_um,
	int64_t speed)
{
	struct kwl_touchpad_action *action;

	/* A full list takes no more. */
	if (actions->count >= KWL_TOUCHPAD_ACTIONS)
		return;

	/* The gesture. */
	action = &actions->actions[actions->count];
	memset(action, 0, sizeof(*action));
	action->kind = KWL_TOUCHPAD_GESTURE;
	action->gesture = gesture;
	action->phase = phase;
	action->travel_um = (int32_t)travel_um;
	action->speed = (int32_t)speed;
	actions->count++;
}

/* Adds what a touch that went the bottom or the top edge's way became, a gesture or a scroll (NONE), to the actions. */
static void
push_edge(
	struct kwl_touchpad_actions *actions,
	uint32_t edge,
	uint32_t became,
	int64_t travel_um,
	uint32_t rest_ms)
{
	struct kwl_touchpad_action *action;

	/* A full list takes no more. */
	if (actions->count >= KWL_TOUCHPAD_ACTIONS)
		return;

	/* The edge and the decision. */
	action = &actions->actions[actions->count];
	memset(action, 0, sizeof(*action));
	action->kind = KWL_TOUCHPAD_EDGE;
	action->gesture = edge;
	action->became = became;
	action->travel_um = (int32_t)travel_um;
	action->rest_ms = rest_ms;
	actions->count++;
}

/* Gives a value without its sign. */
static int64_t
magnitude(
	int64_t value)
{
	/* A negative value turned round. */
	if (value < 0)
		return -value;

	/* Succeeded: the value is not negative. */
	return value;
}
