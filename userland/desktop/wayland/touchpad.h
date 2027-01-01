/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The touch pad layer (touchpad.c): turns a touch pad's
 * multitouch reports into a pointer's motion, buttons and scrolling.
 *
 * It knows nothing of the seat: the caller hands it each event of a report
 * and the report's end, and applies the actions it gives back (input.c).
 * So the host tests run it alone.
 */

#ifndef KWL_TOUCHPAD_H
#define KWL_TOUCHPAD_H

#include <stdint.h>

/* The fingers a touch pad's reports address (its slots), and the actions one call may give. */
#define KWL_TOUCHPAD_SLOTS	10U
#define KWL_TOUCHPAD_ACTIONS	16U

/* The fingers' travel of one wheel notch when two fingers scroll (micrometres; the shell turns notches back into travel). */
#define KWL_TOUCHPAD_NOTCH_UM	2500

/* The evdev codes of the left, right and middle buttons (the same on every OS). */
#define KWL_TOUCHPAD_BUTTON_LEFT	0x110U
#define KWL_TOUCHPAD_BUTTON_RIGHT	0x111U
#define KWL_TOUCHPAD_BUTTON_MIDDLE	0x112U

/* What an action asks of the seat. */
enum kwl_touchpad_action_kind {
	KWL_TOUCHPAD_MOTION,
	KWL_TOUCHPAD_BUTTON,
	KWL_TOUCHPAD_SCROLL,
	KWL_TOUCHPAD_GESTURE,
	KWL_TOUCHPAD_EDGE
};

/*
 * The gestures: two fingers from the bottom edge up (App Home in the
 * shell), three fingers up anywhere (Wiseview), two fingers from the left
 * edge to the right and from the right edge to the left (the desktop on
 * that side), and a tap of three fingers (the application switcher).  Two
 * fingers from the top edge down (TOP2: Wiseview; over a fullscreen window
 * either edge's docks it).  An edge's gesture needs one of the two fingers
 * in its band, or both of them in a wider one.  BOTTOM2 and TOP2 need
 * fingers that rested a fifth of a second where they landed: others scroll.
 * SWIPE2 is no gesture of its own: its end says that
 * a touch of two fingers that rested on the pad or scrolled has lifted, so
 * that one swipe can be one step of Wiseview or the switcher and the
 * clients' scrolling ends.  DOWN2, two fingers moving down that are
 * not TOP2, is made only while the shell asks for it
 * (kwl_touchpad_set_down: App Home shows, whose swipe down closes it);
 * otherwise they scroll.
 */
enum kwl_touchpad_gesture {
	KWL_TOUCHPAD_GESTURE_NONE,
	KWL_TOUCHPAD_GESTURE_BOTTOM2,
	KWL_TOUCHPAD_GESTURE_UP3,
	KWL_TOUCHPAD_GESTURE_LEFT2,
	KWL_TOUCHPAD_GESTURE_RIGHT2,
	KWL_TOUCHPAD_GESTURE_TAP3,
	KWL_TOUCHPAD_GESTURE_TOP2,
	KWL_TOUCHPAD_GESTURE_SWIPE2,
	KWL_TOUCHPAD_GESTURE_DOWN2
};

/* A gesture's phases: it begins, follows the fingers, ends with them lifted, or is given up (a finger more). */
enum kwl_touchpad_phase {
	KWL_TOUCHPAD_PHASE_BEGIN,
	KWL_TOUCHPAD_PHASE_UPDATE,
	KWL_TOUCHPAD_PHASE_END,
	KWL_TOUCHPAD_PHASE_CANCEL
};

/*
 * One action: a relative motion in output pixels (dx, dy), a button's
 * press or release (button, pressed), or scrolling: the distance for the
 * clients and the wheel notches for the desktop (vertical positive down,
 * horizontal positive right, as the seat takes them), or the rest of two
 * fingers.  An edge's asks nothing and is only for the log: a touch that
 * went the way of BOTTOM2 or TOP2 was decided.  It lives in the caller's
 * list.
 */
struct kwl_touchpad_action {
	enum kwl_touchpad_action_kind kind;
	int32_t dx;
	int32_t dy;
	uint32_t button;
	uint32_t pressed;
	/* Whether the button is a tap drag's, which presses again where the tap was, and on its release whether the touch was as short as a tap. */
	uint32_t drag;
	uint32_t tapped;
	int32_t vertical;
	int32_t horizontal;
	/* A scroll's distance for the clients: logical pixels in 24.8 fixed point, after the acceleration. */
	int32_t vertical_fixed;
	int32_t horizontal_fixed;
	/* Two fingers came to the pad: a scroll of nothing, which stops what still glides. */
	uint32_t rest;
	/* A gesture: which, its phase, the fingers' travel along its way (micrometres, inward from the edge or up) and their speed (micrometres a second). */
	uint32_t gesture;
	uint32_t phase;
	int32_t travel_um;
	int32_t speed;
	/* An edge's decision (gesture: whose edge; travel_um as it was then): the gesture the touch became, NONE for a scroll, and how long its fingers had rested (ms). */
	uint32_t became;
	uint32_t rest_ms;
};

/* The actions of one call, in order; the caller owns the storage. */
struct kwl_touchpad_actions {
	unsigned count;
	struct kwl_touchpad_action actions[KWL_TOUCHPAD_ACTIONS];
};

/*
 * One finger as the reports left it: its tracking identifier (-1 for no
 * finger), its place, its place at the last report's end, whether it came
 * in this report, and where and when it landed (the edges' gestures judge
 * a touch by where its fingers landed).
 *
 * A palm is a contact that the pad does not take for a finger.  It counts
 * nowhere, and a contact that turns from a palm into a finger lands then
 * (start_*).  Only how long it has rested goes back to where the contact
 * itself came to the pad (contact_*), since some pads take a fingertip
 * resting at an edge for a palm until it moves.  A tap is measured from
 * there too (came_ms), so a palm that lifts as a finger is no tap.
 */
struct kwl_touchpad_finger {
	int32_t tracking;
	int32_t x;
	int32_t y;
	int32_t last_x;
	int32_t last_y;
	uint32_t fresh;
	int32_t start_x;
	int32_t start_y;
	uint64_t start_ms;
	/* Whether the slot holds a palm (kept from contact to contact, as the events tell only changes), and whether it held a finger at the last report's end. */
	uint32_t palm;
	uint32_t counted;
	/* Whether the contact came in this report, where and when it came, and when it left that place (0: it rests there). */
	uint32_t contact_new;
	int32_t contact_x;
	int32_t contact_y;
	uint64_t contact_ms;
	uint64_t left_ms;
	/* When the contact came to the pad, wherever it went since. */
	uint64_t came_ms;
};

/*
 * The states of the tap: none; a tap's click given at its lift, the time a
 * drag may start not yet over (no button held); a finger down within that
 * time, not yet a drag or a second tap (no button held, its motion held
 * back); and a tap drag, whose button is held until the finger lifts.
 */
enum kwl_touchpad_tap {
	KWL_TOUCHPAD_TAP_NONE,
	KWL_TOUCHPAD_TAP_PENDING,
	KWL_TOUCHPAD_TAP_SECOND,
	KWL_TOUCHPAD_TAP_DRAG
};

/*
 * One touch pad's state: its fingers and the slot the reports address, its
 * resolution in units per millimetre, the physical button as the reports
 * say and the button that press was given as, the tap, the touch now on
 * the pad (when it began, the most fingers, how far it went), and the
 * remainders of the motion and the scrolling that did not make a whole
 * pixel, 256th of a pixel or notch; the user's feel: the acceleration's
 * level (KWL_ACCEL_* of pointer-accel.h, which chooses the pointer's
 * gain's curve) and whether the scrolling follows the fingers.
 *
 * It lives in its input device from attach (kwl_touchpad_init) to detach.
 */
/* The latest reports of a gesture whose travel and times its speed is measured over. */
#define KWL_TOUCHPAD_SAMPLES	16U

/* The latest reports a scroll's speed is averaged over. */
#define KWL_TOUCHPAD_SCROLL_SAMPLES	9U

struct kwl_touchpad {
	struct kwl_touchpad_finger fingers[KWL_TOUCHPAD_SLOTS];
	int32_t slot;
	int32_t resolution_x;
	int32_t resolution_y;
	uint32_t button_down;
	uint32_t button_changed;
	uint32_t button_sent;
	uint32_t press_quiet;
	enum kwl_touchpad_tap tap;
	uint64_t tap_deadline_ms;
	/* The pointer's motion (pixels) of a touch after a tap, held back until it is a drag. */
	int64_t tap_held_x;
	int64_t tap_held_y;
	uint64_t touch_start_ms;
	uint32_t touch_fingers;
	uint32_t touch_clicked;
	int64_t touch_travel_um;
	uint32_t fingers_before;
	int64_t motion_remainder_x;
	int64_t motion_remainder_y;
	int64_t scroll_travel_x_um;
	int64_t scroll_travel_y_um;
	/* The scroll not yet told, less than a 256th of a pixel, in 256ths of a pixel. */
	double scroll_remainder_x;
	double scroll_remainder_y;
	/*
	 * The latest scroll reports, which the fingers' speed is averaged over:
	 * how far each went (micrometres), over how long (ms) and when it came;
	 * and the way the last one that moved went, a turn from which starts
	 * the average again.
	 */
	double scroll_sample_um[KWL_TOUCHPAD_SCROLL_SAMPLES];
	uint64_t scroll_sample_ms[KWL_TOUCHPAD_SCROLL_SAMPLES];
	uint64_t scroll_sample_at[KWL_TOUCHPAD_SCROLL_SAMPLES];
	unsigned scroll_sample_next;
	unsigned scroll_sample_count;
	int64_t scroll_way_x_um;
	int64_t scroll_way_y_um;
	/* Whether the touch now on the pad scrolled or two fingers rested on it (their end is told as SWIPE2's). */
	uint32_t scrolled;
	uint32_t rested;
	/* Whether travel is held back while the touch is undecided, and the time of the report before it began. */
	uint32_t gathering;
	uint64_t gather_from_ms;
	uint64_t last_frame_ms;
	/* When the fingers now on the pad came to their count, how long two of them rested at the bottom or the top edge, and whether that was long enough for the edge's gesture. */
	uint64_t rest_from_ms;
	uint32_t rest_ms;
	uint32_t rested_at_edge;
	int32_t natural_scroll;
	int32_t acceleration;
	/* The user's speed of the two fingers' scrolling, a percentage of the distance (25 to 300). */
	int32_t scroll_speed;
	/*
	 * The gestures: the pad's least and largest places in
	 * units (the largest 0 while they are not known: no edge then), the edges a finger of a two-finger touch
	 * started in (EDGE_* bits), whether the touch is decided (a scroll, or
	 * none, or a gesture), the gesture under way and its fingers, the
	 * fingers' mean travel since the decision began (micrometres), the
	 * travel along its way, and its speed; the travel at its latest
	 * reports with their times, which the speed is measured over.
	 */
	int32_t x_min;
	int32_t y_min;
	int32_t x_max;
	int32_t y_max;
	uint32_t edges;
	uint32_t decided;
	uint32_t gesture;
	uint32_t gesture_fingers;
	int64_t gesture_dx_um;
	int64_t gesture_dy_um;
	int64_t gesture_travel_um;
	int64_t gesture_speed;
	uint64_t gesture_sample_ms[KWL_TOUCHPAD_SAMPLES];
	int64_t gesture_sample_um[KWL_TOUCHPAD_SAMPLES];
	unsigned gesture_sample_next;
	unsigned gesture_sample_count;
	/* Whether two fingers moving down are DOWN2 rather than a scroll (the shell asks it while App Home shows). */
	uint32_t down2;
	/* Whether the pad has no edges (the shell asks it while a game has the screen). */
	uint32_t edges_off;
};

void kwl_touchpad_init(struct kwl_touchpad *pad, int32_t resolution_x, int32_t resolution_y);
void kwl_touchpad_set_size(struct kwl_touchpad *pad, int32_t x_max, int32_t y_max);
void kwl_touchpad_set_range(struct kwl_touchpad *pad, int32_t x_min, int32_t x_max, int32_t y_min, int32_t y_max);
void kwl_touchpad_set_feel(struct kwl_touchpad *pad, int32_t acceleration, int32_t natural, int32_t scroll_speed);
void kwl_touchpad_set_down(struct kwl_touchpad *pad, int32_t on);
void kwl_touchpad_set_edges_off(struct kwl_touchpad *pad, int32_t off);
void kwl_touchpad_event(struct kwl_touchpad *pad, uint16_t type, uint16_t code, int32_t value);
void kwl_touchpad_frame(struct kwl_touchpad *pad, uint64_t now_ms, struct kwl_touchpad_actions *actions);
void kwl_touchpad_tick(struct kwl_touchpad *pad, uint64_t now_ms, struct kwl_touchpad_actions *actions);
uint64_t kwl_touchpad_due(const struct kwl_touchpad *pad);
void kwl_touchpad_release_all(struct kwl_touchpad *pad, struct kwl_touchpad_actions *actions);

#endif
