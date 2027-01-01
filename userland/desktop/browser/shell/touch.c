/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The touch screen of the browser's window: the fingers are the page's touch
 * pointers and scroll the page with libkeiland's gestures and scroller
 * (whichever the page's touch-action leaves to them), stretch it past its
 * ends, and tell the page of taps and long presses (touch.h).  The lines
 * starting with "ZBROWSER TOUCH" (on standard output, as the shell's own) are
 * what the tests read.
 */

#include "shell/touch.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

/* How often the scroll is set while fingers are down or the page glides, in milliseconds. */
#define TOUCH_TICK_MS		16

/*
 * How long a round that moved the page waits for the next frame to ask for
 * the next one, in milliseconds.  It is longer than a frame, so that the two
 * do not both set the scroll of one frame, and ends a wait for a frame that
 * is not drawn (the window is hidden, or the scroll moved by less than is
 * drawn).
 */
#define TOUCH_FRAME_MS		50

/* How often the wheel's gesture looks for the view's answer while the page's scroll is placed without it, in milliseconds. */
#define TOUCH_WHEEL_POLL_MS	48

/* The oldest a wl_touch time may be and still be taken (older is another clock), in milliseconds. */
#define TOUCH_TIME_BEHIND	2000U

/* How far the page's scroll may differ from the fingers' before it counts as set elsewhere, in pixels. */
#define TOUCH_SCROLL_SLACK	0.5

/* How small a change of the scroll or the overscroll still counts, in pixels. */
#define TOUCH_CHANGE_MIN	0.01

static uint64_t touch_time(const struct shell_touch_event *event);
static void touch_pad(struct shell_touch *touch, const struct shell_touch_event *event, uint64_t time);
static void touch_pad_stop(struct shell_touch *touch, const struct shell_touch_event *event, uint64_t time);
static int touch_pad_move(struct shell_touch *touch, double dx, double dy, uint64_t time, uint64_t now);
static void touch_guess_across(struct shell_touch *touch);
static void touch_pad_answered(struct shell_touch *touch);
static void touch_bounds(struct shell_touch *touch);
static void touch_own_page(struct shell_touch *touch);
static void touch_press(struct shell_touch *touch, uint64_t now);
static void touch_place(struct shell_touch *touch, double x, double y);
static void touch_ask(struct shell_touch *touch, int pad, float x, float y, double dx, double dy, uint64_t now);
static int touch_target_ready(struct shell_touch *touch, uint64_t now);
static void touch_guess_expire(struct shell_touch *touch, uint64_t now);
static void touch_guess_take_back(struct shell_touch *touch);
static void touch_use_target(struct shell_touch *touch);
static void touch_leave_inner(struct shell_touch *touch);
static int touch_snapping(const struct shell_touch *touch);
static void touch_release_inner(struct shell_touch *touch, uint64_t now, double vx, double vy);
static int touch_pad_throw(struct shell_touch *touch, uint64_t stop_us, uint64_t now, double *vx, double *vy);
static int touch_tick_fingers(struct shell_touch *touch, uint64_t now);
static void touch_wheel_run(struct shell_touch *touch, uint64_t now);
static int touch_wheel_open(const struct shell_touch *touch);
static int touch_wheel_blocked(const struct shell_touch *touch);
static void touch_wheel_begin(struct shell_touch *touch, uint64_t now);
static void touch_wheel_end(struct shell_touch *touch);
static void touch_wheel_let_go(struct shell_touch *touch);
static void touch_wheel_confirm(struct shell_touch *touch);
static void touch_wheel_take_back(struct shell_touch *touch);
static void touch_wheel_flush(struct shell_touch *touch);
static void touch_wheel_answer(struct shell_touch *touch, int kind);
static int touch_waits(const struct shell_touch *touch);
static int touch_wheel_due(const struct shell_touch *touch, uint64_t now);
static void touch_gestures(struct shell_touch *touch, uint64_t now);
static struct shell_touch_finger *touch_finger_find(struct shell_touch *touch, int32_t id);
static struct shell_touch_finger *touch_finger_add(struct shell_touch *touch, int32_t id);
static void touch_page(struct shell_touch *touch, unsigned kind, uint32_t contact, int button, double x, double y);
static void touch_tap(struct shell_touch *touch, int button, double x, double y);
static void touch_begin(struct shell_touch *touch, uint64_t now);
static void touch_judge(struct shell_touch *touch, uint64_t now);
static void touch_to_scroll(struct shell_touch *touch, uint64_t now, unsigned actions);
static void touch_scroll_when_ready(struct shell_touch *touch, uint64_t now, unsigned actions);
static void touch_to_page(struct shell_touch *touch, uint64_t now, unsigned actions);
static unsigned touch_direction(double dx, double dy);
static uint32_t touch_first_contact(const struct shell_touch *touch);
static void touch_cancel_fingers(struct shell_touch *touch);
static void touch_drop_waiting(struct shell_touch *touch);
static void touch_lift_drop(struct shell_touch *touch);
static void touch_lift_carry(struct shell_touch *touch, uint64_t now);
static void touch_question_close(struct shell_touch *touch);
static void touch_pad_hold(struct shell_touch *touch, double dx, double dy, uint64_t time);
static void touch_pad_replay(struct shell_touch *touch, uint64_t now);
static void touch_pad_carry(struct shell_touch *touch, uint64_t now);
static void touch_pad_drop(struct shell_touch *touch);

/*
 * Makes the gestures and the scroller.
 *
 * Returns 0, or ENOMEM.
 */
int
shell_touch_open(
	struct shell_touch *touch)
{
	/* Nothing held yet; the scroller's bounds are set by the first layout. */
	memset(touch, 0, sizeof(*touch));
	touch->bounds_largest = -1.0;

	/* The gestures of the window. */
	touch->gesture = kl_gesture_create();
	if (touch->gesture == NULL)
		return ENOMEM;

	/* The scroller of the page. */
	touch->scroller = kl_scroller_create();
	if (touch->scroller == NULL) {
		kl_gesture_destroy(touch->gesture);
		touch->gesture = NULL;
		return ENOMEM;
	}

	/* Succeeded: fingers can be taken. */
	return 0;
}

/*
 * Frees the gestures and the scroller.
 */
void
shell_touch_close(
	struct shell_touch *touch)
{
	/* Both, when they were made. */
	if (touch->scroller != NULL)
		kl_scroller_destroy(touch->scroller);
	if (touch->gesture != NULL)
		kl_gesture_destroy(touch->gesture);
	memset(touch, 0, sizeof(*touch));
}

/*
 * Takes the page as it is this round: the page's token (another page is
 * another number), its scroll, how far it scrolls and the view's height
 * (pixels).  A scroll other than the one the fingers last set, or another
 * page, is taken over: a glide and a stretch stop there, and a finger down
 * drags on from it.  While a scroll the fingers set has not reached the
 * scroll reported (pending), that one is older than the fingers' own and
 * says nothing of the page: only another page is taken over then.
 */
void
shell_touch_layout(
	struct shell_touch *touch,
	unsigned long token,
	double scroll,
	double largest,
	double height,
	int pending)
{
	double apart;
	int elsewhere;
	int same_page;

	/* Whether the scroll changed without the fingers. */
	elsewhere = 0;
	same_page = token == touch->token;
	apart = fabs(scroll - touch->scroll);
	if (token != touch->token) {
		elsewhere = 1;
	} else if (!pending && apart > TOUCH_SCROLL_SLACK) {
		elsewhere = 1;
	}

	/* A gesture on an inner scroller of another page is over. */
	if (token != touch->token && touch->target == SHELL_TOUCH_TARGET_INNER)
		touch_leave_inner(touch);

	/* While the fingers move an inner scroller, the page's scroll is only noted (the scroller is not the page's once given its range). */
	if (touch->target == SHELL_TOUCH_TARGET_INNER && touch->inner_bounds) {
		touch->token = token;
		touch->largest = largest < 0.0 ? 0.0 : largest;
		touch->height = height;
		touch->scroll = scroll;
		return;
	}

	/* The page's range and the view. */
	touch->token = token;
	touch->largest = largest;
	if (touch->largest < 0.0)
		touch->largest = 0.0;
	touch->height = height;
	if (touch->scroller == NULL)
		return;
	touch_bounds(touch);

	/* The same scroll goes on as the fingers have it. */
	if (!elsewhere)
		return;

	/* A scroll moved for the time being goes back only by what the fingers did: what the page or its scripts moved meanwhile stays (on another page, its scroll stays whole). */
	if (touch->guessed) {
		if (same_page)
			touch->guess_scroll += scroll - touch->scroll;
		else
			touch->guess_scroll = scroll;
	}

	/* The scroller holds the new scroll, with no stretch (which the main loop takes back from the view). */
	touch->scroll = scroll;
	touch->changed = 0;
	if (touch->overscroll != 0.0) {
		touch->overscroll = 0.0;
		touch->changed = 1;
	}

	/* The scroller is there from now on. */
	touch_own_page(touch);

	/* A glide stops. */
	if (touch->moving && !touch->pressed) {
		touch->moving = 0;
		printf("ZBROWSER TOUCH stop scroll=%.0f\n", scroll);
		fflush(stdout);
	}

	/* A finger down drags on from it, pressed again at the next tick's time. */
	if (touch->pressed)
		touch->repress = 1;
}

/*
 * Takes how far the page (token) moved its own scroll since the last round
 * to keep the content it shows in its place (pixels): what the fingers and
 * a glide do goes on from there, as they do not see it move.
 */
void
shell_touch_held(
	struct shell_touch *touch,
	unsigned long token,
	double shift)
{
	/* Another page is taken over whole. */
	if (token != touch->token)
		return;

	/* The page's scroll, and the one a scroll moved for the time being goes back to. */
	touch->scroll += shift;
	if (touch->guessed)
		touch->guess_scroll += shift;

	/* The scroller counts from as much further down, unless it is an inner scroller's now. */
	if (!touch->inner_bounds)
		touch->origin += shift;
}

/*
 * Takes one touch input of the window: the gestures follow every finger,
 * and the first presses the scroller.
 */
void
shell_touch_event(
	struct shell_touch *touch,
	const struct shell_touch_event *event)
{
	struct shell_touch_finger *finger;
	uint64_t time;
	double dx;
	double dy;
	int first;
	int error;

	/* Nothing without the gestures. */
	if (touch->gesture == NULL)
		return;
	first = 0;

	/* The event's time. */
	time = touch_time(event);

	/* Follows the finger by the kind of touch. */
	switch (event->type) {
	case SHELL_TOUCH_DOWN:
		/* The first finger presses the scroller (catching a glide), and its place is a long press's. */
		first = (touch->followed == 0U);
		if (first) {
			if (touch->lifted)
				touch_lift_drop(touch);
			if (touch->pad_lifted)
				touch_pad_drop(touch);
			touch->held = 0;
			touch->press_x = event->x;
			touch->press_y = event->y;
			touch_press(touch, event->arrival);
		}

		/* The gestures follow it. */
		error = kl_gesture_down(touch->gesture, event->id, time, event->arrival, event->x, event->y);
		if (error == 0)
			touch->followed++;

		/* A first finger starts a touch: nobody has decided who scrolls yet. */
		if (error == 0 && first) {
			touch->owner = SHELL_TOUCH_OWNER_UNDECIDED;
			touch->page_uses = touch->uses;
			touch->down_us = event->arrival;
			touch->last_contact = 0U;
		}

		/* The page has the finger (unless the scroller has the touch). */
		if (error == 0 && touch->owner != SHELL_TOUCH_OWNER_SCROLL) {
			finger = touch_finger_add(touch, event->id);
			if (finger != NULL) {
				finger->x = event->x;
				finger->y = event->y;
				touch_page(touch, SHELL_TOUCH_PAGE_DOWN, finger->contact, 0, event->x, event->y);
			}
		}
		break;
	case SHELL_TOUCH_MOTION:
		(void)kl_gesture_motion(touch->gesture, event->id, time, event->arrival, event->x, event->y);

		/* The page's finger moves. */
		finger = touch_finger_find(touch, event->id);
		if (finger != NULL) {
			finger->x = event->x;
			finger->y = event->y;
			touch_page(touch, SHELL_TOUCH_PAGE_MOVE, finger->contact, 0, event->x, event->y);
		}
		break;
	case SHELL_TOUCH_UP:
		/* The last finger of a drag that scrolls: a move that came in the same round as the lift counts too. */
		if (touch->dragging && touch->pressed && touch->followed == 1U) {
			error = kl_gesture_drag_offset(touch->gesture, event->arrival, &dx, &dy);
			if (error == 0)
				kl_scroller_drag(touch->scroller, dx - touch->base_x, dy - touch->base_y);
		}

		/* The last finger of a drag that waits for an answer: where the drag had come to is kept. */
		if (touch->owner == SHELL_TOUCH_OWNER_WAITING && touch->followed == 1U &&
		    kl_gesture_drag_offset(touch->gesture, event->arrival, &touch->lift_x, &touch->lift_y) != 0) {
			touch->lift_x = 0.0;
			touch->lift_y = 0.0;
		}

		/* The gestures hear the lift. */
		error = kl_gesture_up(touch->gesture, event->id, time);
		if (error == 0 && touch->followed > 0U)
			touch->followed--;

		/* The page's finger is lifted where it was last, as a lift has no place of its own (before the tap it may make). */
		finger = touch_finger_find(touch, event->id);
		if (finger != NULL) {
			touch_page(touch, SHELL_TOUCH_PAGE_UP, finger->contact, 0, finger->x, finger->y);
			touch->last_contact = finger->contact;
			if (touch->owner == SHELL_TOUCH_OWNER_WAITING)
				finger->lifted = 1;
			else
				finger->used = 0;
		}

		/* The last finger of a long press that did not move: a click of the secondary button where it pressed. */
		if (touch->followed == 0U && touch->held) {
			touch->held = 0;
			touch_tap(touch, SHELL_TOUCH_SECONDARY, touch->press_x, touch->press_y);
			printf("ZBROWSER TOUCH context x=%.0f y=%.0f\n", (double)touch->press_x, (double)touch->press_y);
			fflush(stdout);
		}

		/* Nothing else. */
		break;
	case SHELL_TOUCH_PAD:
		/* A touch pad's fingers scroll the page. */
		touch_pad(touch, event, time);
		break;
	case SHELL_TOUCH_PAD_STOP:
		/* They lift: the page flies on. */
		touch_pad_stop(touch, event, time);
		break;
	case SHELL_TOUCH_CANCEL:
		/* The compositor took the fingers: whatever they did ends without its lift. */
		kl_gesture_cancel(touch->gesture);
		touch->followed = 0;
		touch->held = 0;
		if (touch->lifted)
			touch_lift_drop(touch);
		touch_drop_waiting(touch);
		touch_cancel_fingers(touch);
		printf("ZBROWSER TOUCH cancel\n");
		fflush(stdout);
		break;
	default:
		break;
	}

	/* What the fingers mean so far. */
	touch_gestures(touch, event->arrival);
}

/*
 * Moves time on for the fingers: finds a long press, moves the scroller
 * with a drag, and places the page where the scroller is at the frame's
 * time.
 *
 * Returns how many milliseconds until the scroll should be set again (-1
 * when it rests and no finger is down).
 */
int
shell_touch_tick(
	struct shell_touch *touch,
	uint64_t now)
{
	int due;
	int wheel;

	/* The time of this tick, for what an answer takes back. */
	touch->tick_us = now;

	/* The wheel's gesture first (it does not need the gestures of the fingers), then the fingers. */
	touch_wheel_run(touch, now);
	due = touch_tick_fingers(touch, now);
	wheel = touch_wheel_due(touch, now);
	if (wheel >= 0 && (due < 0 || wheel < due))
		due = wheel;
	return due;
}

/* The fingers' part of shell_touch_tick: the same result (how many milliseconds until the scroll should be set again, -1 for none). */
static int
touch_tick_fingers(
	struct shell_touch *touch,
	uint64_t now)
{
	double x;
	double y;
	double dx;
	double dy;
	int animating;
	int holding;
	int error;

	/* Nothing without the gestures. */
	if (touch->gesture == NULL)
		return -1;

	/* The gestures found by now (a long press among them). */
	touch_gestures(touch, now);

	/* A drag waiting for the page's answer (or the view's): it came, or it has waited long enough. */
	if (touch->owner == SHELL_TOUCH_OWNER_WAITING)
		touch_judge(touch, now);

	/* A touch pad's question the view did not answer in time: the page's scroll. */
	if (touch->pad_waiting && touch_target_ready(touch, now) && touch->pad_lifted)
		touch_pad_carry(touch, now);

	/* A drag that moved the page for the time being while the view's answer was out: the question closes when the answer is too late or the drag is over. */
	if (touch->guessed)
		touch_guess_expire(touch, now);

	/* A scroll taken over under a finger: the drag goes on from it. */
	if (touch->repress) {
		touch->repress = 0;
		if (touch->pressed)
			touch_press(touch, now);
	}

	/* Nothing to do while nothing is touched or moving. */
	if (!touch->pressed &&
	    !touch->moving &&
	    touch->followed == 0U &&
	    !touch->lifted &&
	    !touch->pad_lifted)
		return -1;

	/* A drag moves the scroller with the fingers, resampled for the frame. */
	if (touch->dragging &&
	    touch->pressed) {
		error = kl_gesture_drag_offset(touch->gesture, now, &dx, &dy);
		if (error == 0)
			kl_scroller_drag(touch->scroller, dx - touch->base_x, dy - touch->base_y);
	}

	/* The page where the scroller is at the frame's time. */
	animating = kl_scroller_step(touch->scroller, now, &x, &y);
	if (touch->moving)
		touch_place(touch, x, y);

	/* The scroll rests once it stops with no finger on it, on the screen or on a touch pad. */
	holding = kl_scroller_axis_holding(touch->scroller);
	if (!animating &&
	    !touch->pressed &&
	    touch->followed == 0U &&
	    !holding &&
	    touch->moving) {
		touch->moving = 0;
		printf("ZBROWSER TOUCH rest scroll=%.0f\n", touch->scroll);
		fflush(stdout);
		if (touch->target == SHELL_TOUCH_TARGET_INNER && !touch->lifted)
			touch_leave_inner(touch);
	}

	/* Fingers down (on the screen or a touch pad) or a glide want the next tick soon. */
	if (animating ||
	    holding ||
	    touch->followed > 0U ||
	    touch->lifted ||
	    touch->pad_lifted ||
	    touch->target == SHELL_TOUCH_TARGET_ASKING)
		return TOUCH_TICK_MS;

	/* Nothing moves: no tick is due. */
	return -1;
}

/*
 * Takes the scroll and the overscroll the fingers set since they were last
 * taken.  Returns 1 with new ones, 0 when there are none.
 */
int
shell_touch_scroll(
	struct shell_touch *touch,
	double *scroll,
	double *overscroll)
{
	/* Nothing new. */
	if (!touch->changed)
		return 0;

	/* Both, taken. */
	*scroll = touch->scroll;
	*overscroll = touch->overscroll;
	touch->changed = 0;

	/* Succeeded: a new scroll. */
	return 1;
}

/*
 * Takes whether the page shown has any touch-action (the main loop gives
 * it each round): where it has none, a drag scrolls without asking the
 * page.
 */
void
shell_touch_page_uses(
	struct shell_touch *touch,
	int uses)
{
	touch->uses = uses;
}

/*
 * Takes the page's answer for the finger that went down as contact: what
 * its touch-action leaves the fingers to do (SHELL_TOUCH_PAN_* and the
 * rest).  An answer for a finger that is not down is dropped.
 */
void
shell_touch_answer(
	struct shell_touch *touch,
	uint32_t contact,
	unsigned actions)
{
	unsigned index;

	/* The finger the answer is for. */
	for (index = 0; index < SHELL_TOUCH_FINGERS; index++) {
		if (!touch->fingers[index].used || touch->fingers[index].contact != contact)
			continue;
		touch->fingers[index].answered = 1;
		touch->fingers[index].actions = actions & SHELL_TOUCH_ACTIONS_ALL;
		return;
	}
}

/*
 * Gives the contacts of the fingers the page was told of whose answer has
 * not come, at most max of them.  Returns how many.
 */
unsigned
shell_touch_unanswered(
	const struct shell_touch *touch,
	uint32_t *contacts,
	unsigned max)
{
	unsigned count;
	unsigned index;

	/* Every finger that is down and has no answer. */
	count = 0U;
	for (index = 0; index < SHELL_TOUCH_FINGERS && count < max; index++) {
		if (!touch->fingers[index].used || touch->fingers[index].answered)
			continue;
		contacts[count] = touch->fingers[index].contact;
		count++;
	}

	/* How many. */
	return count;
}

/*
 * Takes the oldest event the fingers made for the page.  Returns 1 with
 * one, 0 when there is none.
 */
int
shell_touch_take_page(
	struct shell_touch *touch,
	struct shell_touch_page *event)
{
	unsigned index;

	/* None waits. */
	if (touch->page_count == 0U)
		return 0;

	/* The oldest, and the rest move up. */
	*event = touch->pages[0];
	for (index = 1; index < touch->page_count; index++)
		touch->pages[index - 1U] = touch->pages[index];

	/* One fewer waits. */
	touch->page_count--;

	/* Succeeded: one taken. */
	return 1;
}

/*
 * Reports the monotonic clock in microseconds, the clock of the touch
 * events' arrival and of shell_touch_tick.
 */
uint64_t
shell_touch_clock(void)
{
	/* libkeiland's clock, in microseconds. */
	return kl_clock_us();
}

/* Asks for a round at once. */
void
shell_touch_pace_ask(
	struct shell_touch_pace *pace)
{
	/* The next look at the pace finds it due. */
	pace->on = 1;
	pace->asked = 1;
}

/*
 * Sets when the round after this one is: due is what shell_touch_tick
 * reported, and moved whether the round moved the page or an inner scroller.
 * Such a round makes a frame, which asks for the next round itself just before
 * it is drawn, so the clock is only for a frame that does not come.
 */
void
shell_touch_pace_set(
	struct shell_touch_pace *pace,
	const struct shell_touch *touch,
	int due,
	int moved,
	uint64_t now)
{
	int waits;

	/* What was asked for is done; nothing that rests wants another. */
	pace->asked = 0;
	pace->on = 0;
	if (due < 0)
		return;

	/* An answer that is waited for is looked for as before. */
	pace->on = 1;
	waits = touch_waits(touch);
	if (moved && !waits && due == TOUCH_TICK_MS)
		due = TOUCH_FRAME_MS;

	/* The time of the next one. */
	pace->next_us = now + (uint64_t)due * 1000U;
}

/*
 * Reports in how many milliseconds the main loop has to come back for the
 * fingers' next round: 0 for at once, -1 when none is wanted.
 */
int
shell_touch_pace_wait(
	const struct shell_touch_pace *pace,
	uint64_t now)
{
	/* Nothing is touched or moving. */
	if (!pace->on)
		return -1;

	/* One is due already. */
	if (pace->asked || now >= pace->next_us)
		return 0;

	/* The time left, rounded up. */
	return (int)((pace->next_us - now + 999U) / 1000U);
}

/*
 * Tells whether the fingers' round is to run now: one was asked for or its
 * time came, or an answer of the page or the view is waited for, which any
 * wake of the main loop may have brought.
 */
int
shell_touch_pace_ready(
	const struct shell_touch_pace *pace,
	const struct shell_touch *touch,
	uint64_t now)
{
	int waits;

	/* Nothing is touched or moving. */
	if (!pace->on)
		return 0;

	/* Asked for, or its time came. */
	if (pace->asked || now >= pace->next_us)
		return 1;

	/* An answer may have come. */
	waits = touch_waits(touch);
	if (waits)
		return 1;

	/* Neither: the page is where this frame has it. */
	return 0;
}

/* Tells whether the fingers wait for an answer of the page or the view. */
static int
touch_waits(
	const struct shell_touch *touch)
{
	/* A drag, for the page's or the view's word on who has it. */
	if (touch->owner == SHELL_TOUCH_OWNER_WAITING)
		return 1;

	/* A gesture, for the scroller it moves. */
	if (touch->target == SHELL_TOUCH_TARGET_ASKING || touch->pad_waiting)
		return 1;

	/* The wheel's turns, for the same. */
	if (touch->wheel_state == SHELL_TOUCH_WHEEL_ASKING || touch->wheel_asked != 0U)
		return 1;

	/* No question is open. */
	return 0;
}

/*
 * Turns a wl_touch time (the compositor's milliseconds, the low 32 bits)
 * into microseconds of the full clock, by the time the event was read; a
 * time far behind or ahead of that is taken as the reading's time.
 */
static uint64_t
touch_time(
	const struct shell_touch_event *event)
{
	uint64_t arrival_ms;
	uint32_t behind;

	/* How far the event's time is behind its reading, modulo 2^32 milliseconds. */
	arrival_ms = event->arrival / 1000U;
	behind = (uint32_t)arrival_ms - event->time;

	/* Another clock, or a time ahead: the reading's time. */
	if (behind > TOUCH_TIME_BEHIND)
		return event->arrival;

	/* Reports the event's time. */
	return (arrival_ms - behind) * 1000U;
}

/* Gives the scroller the page's range and the view's height (only when they changed). */
static void
touch_bounds(
	struct shell_touch *touch)
{
	double height;

	/* The view's height, at least a pixel. */
	height = touch->height;
	if (height < 1.0)
		height = 1.0;

	/* Unchanged bounds leave the scroller alone. */
	if (touch->largest == touch->bounds_largest &&
	    touch->origin == touch->bounds_origin &&
	    height == touch->bounds_height)
		return;

	/* The new bounds; only down scrolls. */
	(void)kl_scroller_set_bounds(touch->scroller, 0.0, 0.0, -touch->origin, touch->largest - touch->origin, 1.0, height);
	touch->bounds_largest = touch->largest;
	touch->bounds_origin = touch->origin;
	touch->bounds_height = height;
}

/* Puts the scroller, at rest, where the page is, counting from the top of the document again. */
static void
touch_own_page(
	struct shell_touch *touch)
{
	/* Nothing flies any more. */
	touch->pad_flying = 0;

	/* The page's range from its top, then its place in it. */
	touch->origin = 0.0;
	touch_bounds(touch);
	kl_scroller_set_position(touch->scroller, 0.0, touch->scroll);
}

/*
 * Presses the scroller where the page is: it takes the scroll over (from
 * where the page is, when it did not own it), and a press on a glide
 * catches it.
 */
static void
touch_press(
	struct shell_touch *touch,
	uint64_t now)
{
	double dx;
	double dy;
	int caught;
	int error;

	/* The scroll of the page or of the inner scroller, unless the scroller already owns it. */
	if (!touch->moving && touch->inner_bounds)
		kl_scroller_set_position(touch->scroller, touch->inner_x, touch->inner_y);
	else if (!touch->moving)
		touch_own_page(touch);

	/* The press; the first press on a glide catches it. */
	touch->pad_flying = 0;
	caught = kl_scroller_press(touch->scroller, now);
	if (!touch->pressed) {
		touch->caught = caught;
		if (caught) {
			printf("ZBROWSER TOUCH caught scroll=%.0f\n", touch->scroll);
			fflush(stdout);
		}
	}

	/* The scroller owns the scroll from here. */
	touch->pressed = 1;
	touch->moving = 1;

	/* A drag already going on is measured from here. */
	touch->base_x = 0.0;
	touch->base_y = 0.0;
	error = kl_gesture_drag_offset(touch->gesture, now, &dx, &dy);
	if (error == 0) {
		touch->base_x = dx;
		touch->base_y = dy;
	}
}

/*
 * Places the page where the scroller is: the scroll within the document,
 * and the rest past an end as the overscroll (positive when the content is
 * pulled down past the top).
 */
static void
touch_place(
	struct shell_touch *touch,
	double x,
	double y)
{
	double scroll;
	double overscroll;
	double moved;
	double stretched;
	double next_x;
	double next_y;

	/*
	 * An inner scroller moves inside its range by the distance from where
	 * it was put last (no stretch past an end), once the scroller was
	 * given its range; until then (the drag still waits for the page's
	 * answer) the scroller is the page's where the page is.
	 */
	if (touch->target == SHELL_TOUCH_TARGET_INNER && touch->inner_bounds) {
		next_x = x < touch->inner_low_x ? touch->inner_low_x : (x > touch->inner_high_x ? touch->inner_high_x : x);
		next_y = y < touch->inner_low_y ? touch->inner_low_y : (y > touch->inner_high_y ? touch->inner_high_y : y);
		touch->inner_dx += next_x - touch->inner_x;
		touch->inner_dy += next_y - touch->inner_y;
		touch->inner_x = next_x;
		touch->inner_y = next_y;
		return;
	}

	/* The scroll within the document, from where the scroller counts. */
	y += touch->origin;
	scroll = y;
	if (scroll < 0.0)
		scroll = 0.0;
	if (scroll > touch->largest)
		scroll = touch->largest;

	/* The stretch past an end. */
	overscroll = scroll - y;

	/* A change the main loop takes. */
	moved = fabs(scroll - touch->scroll);
	stretched = fabs(overscroll - touch->overscroll);
	if (moved >= TOUCH_CHANGE_MIN)
		touch->changed = 1;
	if (stretched >= TOUCH_CHANGE_MIN)
		touch->changed = 1;

	/* A touch pad's glide is the page's to hear of. */
	if (touch->pad_flying)
		touch->pad_tell += scroll - touch->scroll;
	touch->scroll = scroll;
	touch->overscroll = overscroll;
}

/* Takes the gestures found so far and does what each means. */
static void
touch_gestures(
	struct shell_touch *touch,
	uint64_t now)
{
	struct kl_gesture_event gesture;
	int found;
	int flung;

	/* Each gesture in turn. */
	for (;;) {
		found = kl_gesture_next(touch->gesture, now, &gesture);
		if (!found)
			break;

		/* Does what the gesture means. */
		switch (gesture.kind) {
		case KL_GESTURE_TAP:
			/* A tap of the primary button there, unless the touch caught a glide. */
			if (!touch->caught)
				touch_tap(touch, SHELL_TOUCH_PRIMARY, gesture.x, gesture.y);

			/* The tests' line. */
			printf("ZBROWSER TOUCH tap x=%.0f y=%.0f caught=%d\n", gesture.x, gesture.y, touch->caught);
			fflush(stdout);
			break;
		case KL_GESTURE_LONG_PRESS:
			/* One finger's long press waits for its lift (the secondary button's click). */
			if (!touch->caught && touch->followed == 1U) {
				touch->held = 1;
				touch->press_x = (float)gesture.x;
				touch->press_y = (float)gesture.y;
				printf("ZBROWSER TOUCH long-press x=%.0f y=%.0f\n", gesture.x, gesture.y);
				fflush(stdout);
			}

			/* Nothing else. */
			break;
		case KL_GESTURE_DRAG_BEGIN:
			/* The drag scrolls, or the page keeps the fingers (a long press before it clicks nothing). */
			touch->held = 0;
			printf("ZBROWSER TOUCH drag fingers=%u scroll=%.0f largest=%.0f\n", touch->followed, touch->scroll, touch->largest);
			fflush(stdout);
			touch_begin(touch, now);
			break;
		case KL_GESTURE_DRAG_END:
			/* The page glides on at the fingers' velocity (the view takes an inner scroller that snaps to its rest). */
			if (touch->dragging && touch_snapping(touch)) {
				touch_release_inner(touch, now, -gesture.vx, -gesture.vy);
			} else if (touch->dragging) {
				flung = kl_scroller_release(touch->scroller, now, gesture.vx, gesture.vy);
				printf("ZBROWSER TOUCH release vy=%.0f scroll=%.0f\n", gesture.vy, touch->scroll);
				if (flung)
					printf("ZBROWSER KINETIC fling source=touch vy=%.0f\n", gesture.vy);
				fflush(stdout);
				touch->pressed = 0;
			} else if (touch->owner == SHELL_TOUCH_OWNER_WAITING) {
				touch->lifted = 1;
				touch->lift_vx = gesture.vx;
				touch->lift_vy = gesture.vy;
				printf("ZBROWSER TOUCH lift-wait vy=%.0f dy=%.0f\n", gesture.vy, touch->lift_y);
				fflush(stdout);
			}

			/* The drag is over. */
			touch->dragging = 0;
			break;
		case KL_GESTURE_CANCEL:
			/* No glide (a stretch springs back). */
			if (touch->pressed)
				kl_scroller_cancel(touch->scroller, now);
			touch->pressed = 0;
			touch->dragging = 0;
			break;
		default:
			break;
		}
	}

	/* The last finger lifted without a drag: the scroller is let go still (a stretch springs back). */
	if (touch->followed == 0U &&
	    touch->pressed) {
		kl_scroller_release(touch->scroller, now, 0.0, 0.0);
		touch->pressed = 0;
		touch->dragging = 0;
	}

	/* The touch is over with its last finger. */
	if (touch->followed == 0U && !touch->lifted) {
		touch_drop_waiting(touch);
		touch->owner = SHELL_TOUCH_OWNER_NONE;
		memset(touch->fingers, 0, sizeof(touch->fingers));
	}
}

/* Finds the finger the page was told of by wl_touch's id (NULL when there is none). */
static struct shell_touch_finger *
touch_finger_find(
	struct shell_touch *touch,
	int32_t id)
{
	unsigned index;

	/* The finger of that id. */
	for (index = 0; index < SHELL_TOUCH_FINGERS; index++) {
		if (touch->fingers[index].used && !touch->fingers[index].lifted && touch->fingers[index].id == id)
			return &touch->fingers[index];
	}

	/* None. */
	return NULL;
}

/* Takes a place for a finger the page is told of and numbers it (NULL when all places are taken). */
static struct shell_touch_finger *
touch_finger_add(
	struct shell_touch *touch,
	int32_t id)
{
	struct shell_touch_finger *finger;
	unsigned index;

	/* A finger already down under that id is the same one. */
	finger = touch_finger_find(touch, id);
	if (finger != NULL)
		return NULL;

	/* The first place that is free. */
	for (index = 0; index < SHELL_TOUCH_FINGERS; index++) {
		if (touch->fingers[index].used)
			continue;
		finger = &touch->fingers[index];
		memset(finger, 0, sizeof(*finger));
		finger->used = 1;
		finger->id = id;

		/* The number of the contact: not 0, and a new one each time. */
		touch->next_contact++;
		if (touch->next_contact == 0U)
			touch->next_contact = 1U;
		finger->contact = touch->next_contact;
		return finger;
	}

	/* No place. */
	return NULL;
}

/*
 * Makes an event for the page, for the main loop.  A move replaces the
 * move before it of the same finger; a full queue drops a move, and makes
 * room for another event by dropping the oldest move.
 */
static void
touch_page(
	struct shell_touch *touch,
	unsigned kind,
	uint32_t contact,
	int button,
	double x,
	double y)
{
	struct shell_touch_page *event;
	unsigned index;

	/* A move over the move before it. */
	if (kind == SHELL_TOUCH_PAGE_MOVE &&
	    touch->page_count > 0U) {
		event = &touch->pages[touch->page_count - 1U];
		if (event->kind == SHELL_TOUCH_PAGE_MOVE && event->contact == contact) {
			event->x = (float)x;
			event->y = (float)y;
			return;
		}
	}

	/* Room for it. */
	if (touch->page_count >= SHELL_TOUCH_PAGES) {
		if (kind == SHELL_TOUCH_PAGE_MOVE)
			return;
		for (index = 0; index < touch->page_count; index++) {
			if (touch->pages[index].kind == SHELL_TOUCH_PAGE_MOVE)
				break;
		}
		if (index == touch->page_count)
			return;
		for (; index + 1U < touch->page_count; index++)
			touch->pages[index] = touch->pages[index + 1U];
		touch->page_count--;
	}

	/* The event, after the ones before it. */
	event = &touch->pages[touch->page_count];
	touch->page_count++;
	event->kind = kind;
	event->contact = contact;
	event->button = button;
	event->x = (float)x;
	event->y = (float)y;
}

/* Makes a tap of a button at a place, for the page, by the finger lifted last (a touch that told the page of no finger makes none). */
static void
touch_tap(
	struct shell_touch *touch,
	int button,
	double x,
	double y)
{
	/* The page was told of the finger that tapped. */
	if (touch->last_contact == 0U)
		return;
	touch_page(touch, SHELL_TOUCH_PAGE_TAP, touch->last_contact, button, x, y);
}

/* The contact of the first finger the page was told of (0 when there is none). */
static uint32_t
touch_first_contact(
	const struct shell_touch *touch)
{
	unsigned index;

	/* The first place in use. */
	for (index = 0; index < SHELL_TOUCH_FINGERS; index++) {
		if (touch->fingers[index].used)
			return touch->fingers[index].contact;
	}

	/* None. */
	return 0U;
}

/* Tells the page the fingers it has were taken away, and lets them go. */
static void
touch_cancel_fingers(
	struct shell_touch *touch)
{
	unsigned index;

	/* Each finger the page was told of, in the order of its places. */
	for (index = 0; index < SHELL_TOUCH_FINGERS; index++) {
		if (!touch->fingers[index].used)
			continue;
		if (!touch->fingers[index].lifted) {
			touch_page(touch, SHELL_TOUCH_PAGE_CANCEL, touch->fingers[index].contact, 0, touch->fingers[index].x, touch->fingers[index].y);
			printf("ZBROWSER TOUCH page-cancel contact=%u\n", (unsigned)touch->fingers[index].contact);
			fflush(stdout);
		}
		touch->fingers[index].used = 0;
		touch->fingers[index].lifted = 0;
	}

	/* Nobody has the fingers any more. */
	touch->owner = SHELL_TOUCH_OWNER_NONE;
}

/*
 * The fingers left while their drag waited for an answer (the view's of which
 * scroller it moves, or the page's touch-action): the drag moved nothing, so
 * the view's question for it is closed as the page's scroll.  The view is
 * told the gesture ended once it was asked; a question it was not given yet
 * is dropped.
 */
static void
touch_drop_waiting(
	struct shell_touch *touch)
{
	if (touch->owner != SHELL_TOUCH_OWNER_WAITING || touch->target != SHELL_TOUCH_TARGET_ASKING || touch->guessed)
		return;
	printf("ZBROWSER TOUCH target=page gesture=%u lifted\n", (unsigned)touch->scroll_gesture);
	fflush(stdout);
	touch_question_close(touch);
}

/* Closes the gesture's question as the page's scroll: the view is told it ended once it was asked; a question not given yet is dropped. */
static void
touch_question_close(
	struct shell_touch *touch)
{
	if (touch->asked)
		touch->asked = 0;
	else
		touch->ended = touch->scroll_gesture;
	touch->target = SHELL_TOUCH_TARGET_PAGE;
	touch->scroll_gesture = 0U;
	touch->guessed = 0;
}

/* A drag whose fingers lifted while it waited is given up (another touch began, or the fingers were taken): it moved nothing. */
static void
touch_lift_drop(
	struct shell_touch *touch)
{
	touch->lifted = 0;
	if (touch->target == SHELL_TOUCH_TARGET_INNER)
		touch_leave_inner(touch);
	else
		touch_drop_waiting(touch);
	touch->owner = SHELL_TOUCH_OWNER_NONE;
	memset(touch->fingers, 0, sizeof(touch->fingers));
}

/* A drag whose fingers lifted while it waited has its answer: it moves as far as they had, and the content flies on at their velocity. */
static void
touch_lift_carry(
	struct shell_touch *touch,
	uint64_t now)
{
	int flung;

	touch->lifted = 0;
	kl_scroller_drag(touch->scroller, touch->lift_x - touch->base_x, touch->lift_y - touch->base_y);
	if (touch_snapping(touch)) {
		touch_release_inner(touch, now, -touch->lift_vx, -touch->lift_vy);
	} else {
		flung = kl_scroller_release(touch->scroller, now, touch->lift_vx, touch->lift_vy);
		printf("ZBROWSER TOUCH release vy=%.0f scroll=%.0f lifted\n", touch->lift_vy, touch->scroll);
		if (flung)
			printf("ZBROWSER KINETIC fling source=touch vy=%.0f\n", touch->lift_vy);
		fflush(stdout);
	}
	touch->pressed = 0;
	touch->dragging = 0;
	touch->owner = SHELL_TOUCH_OWNER_NONE;
}

/* Which way the page scrolls for a drag of the fingers by (dx, dy): a bit of SHELL_TOUCH_PAN_* (the fingers up scroll it down). */
static unsigned
touch_direction(
	double dx,
	double dy)
{
	/* The longer way is the one. */
	if (fabs(dy) >= fabs(dx)) {
		if (dy < 0.0)
			return SHELL_TOUCH_PAN_DOWN;
		return SHELL_TOUCH_PAN_UP;
	}
	if (dx < 0.0)
		return SHELL_TOUCH_PAN_RIGHT;
	return SHELL_TOUCH_PAN_LEFT;
}

/*
 * The drag began: notes how far the fingers have moved and decides who
 * scrolls, or waits for the page's answer.
 */
static void
touch_begin(
	struct shell_touch *touch,
	uint64_t now)
{
	int error;

	/* Only a touch that is not decided yet has a drag to decide. */
	if (touch->owner != SHELL_TOUCH_OWNER_UNDECIDED)
		return;

	/* The drag's way so far. */
	touch->wait_page = 0;
	touch->begin_us = now;
	touch->drag_x = 0.0;
	touch->drag_y = 0.0;
	error = kl_gesture_drag_offset(touch->gesture, now, &touch->drag_x, &touch->drag_y);
	if (error != 0) {
		touch->drag_x = 0.0;
		touch->drag_y = 0.0;
	}

	/* The view is asked which scroller the drag moves, from where the first finger went down (the fingers up scroll down). */
	touch_ask(touch, 0, touch->press_x, touch->press_y, -touch->drag_x, -touch->drag_y, now);

	/* Decided, or waiting. */
	touch_judge(touch, now);
}

/*
 * Decides who scrolls from what the page answered for each finger it has:
 * the scroller when the page has no touch-action, when the answers allow
 * the drag's direction, or when they have not come in time; the page when
 * they do not allow it; and waits while an answer is still due.
 */
static void
touch_judge(
	struct shell_touch *touch,
	uint64_t now)
{
	unsigned actions;
	unsigned unanswered;
	unsigned sent;
	unsigned index;
	unsigned way;

	/* A page with no touch-action asks nothing: the scroller scrolls at once. */
	actions = SHELL_TOUCH_ACTIONS_ALL;
	if (!touch->page_uses) {
		touch_scroll_when_ready(touch, now, actions);
		return;
	}

	/* What every finger's answer allows, and how many have none yet. */
	sent = 0U;
	unanswered = 0U;
	for (index = 0; index < SHELL_TOUCH_FINGERS; index++) {
		if (!touch->fingers[index].used)
			continue;
		sent++;
		if (touch->fingers[index].answered)
			actions &= touch->fingers[index].actions;
		else
			unanswered++;
	}

	/* No finger of the page's: nothing it could keep. */
	if (sent == 0U) {
		touch_scroll_when_ready(touch, now, actions);
		return;
	}

	/* An answer is due: waits for it, a while. */
	if (unanswered > 0U) {
		if (now > touch->down_us && now - touch->down_us > SHELL_TOUCH_ANSWER_WAIT_US) {
			touch_scroll_when_ready(touch, now, actions);
			return;
		}
		touch->wait_page = 1;
		touch->owner = SHELL_TOUCH_OWNER_WAITING;
		return;
	}

	/* The drag's direction is allowed: the scroller; else the page. */
	way = touch_direction(touch->drag_x, touch->drag_y);
	if ((actions & way) != 0U)
		touch_scroll_when_ready(touch, now, actions);
	else
		touch_to_page(touch, now, actions);
}

/* The scroller has the fingers once the view has said which scroller they move (or did not in time); until then the drag waits. */
static void
touch_scroll_when_ready(
	struct shell_touch *touch,
	uint64_t now,
	unsigned actions)
{
	if (!touch_target_ready(touch, now)) {
		touch->owner = SHELL_TOUCH_OWNER_WAITING;
		return;
	}
	touch_to_scroll(touch, now, actions);
}

/* The scroller has the fingers: the page is told it lost them, and the drag scrolls. */
static void
touch_to_scroll(
	struct shell_touch *touch,
	uint64_t now,
	unsigned actions)
{
	uint64_t waited;
	double carry_x;
	double carry_y;
	int was_waiting;

	/* How long the drag waited for the page. */
	was_waiting = (touch->owner == SHELL_TOUCH_OWNER_WAITING);
	waited = 0U;
	if (was_waiting && now > touch->begin_us)
		waited = (now - touch->begin_us) / 1000U;
	printf("ZBROWSER TOUCH owner=scroll contact=%u actions=0x%02x waited=%llu\n", (unsigned)touch_first_contact(touch),
	    actions, (unsigned long long)waited);
	fflush(stdout);

	/* The page's fingers are taken away. */
	touch_cancel_fingers(touch);

	/* The drag scrolls its scroller; after a wait, or on another scroller than the one pressed, it goes on from where the fingers are now (nothing jumps). */
	touch->owner = SHELL_TOUCH_OWNER_SCROLL;
	touch->dragging = 1;
	touch_use_target(touch);
	if (was_waiting || touch->target == SHELL_TOUCH_TARGET_INNER) {
		carry_x = touch->base_x;
		carry_y = touch->base_y;
		touch_press(touch, now);

		/* What the fingers moved while only the view's answer was waited for is not lost: the drag is measured from where they went down. */
		if (!touch->wait_page && touch->followed > 0U) {
			touch->base_x = carry_x;
			touch->base_y = carry_y;
		}
	}

	/* A drag that moves the page for the time being takes the answer's scroller from the same offset. */
	if (touch->guessed) {
		touch->guess_base_x = touch->base_x;
		touch->guess_base_y = touch->base_y;
	}

	/* Fingers that lifted while the drag waited: it is carried out now. */
	if (touch->lifted)
		touch_lift_carry(touch, now);
}

/* The page has the fingers: the scroller is let go still and does nothing more with them. */
static void
touch_to_page(
	struct shell_touch *touch,
	uint64_t now,
	unsigned actions)
{
	uint64_t waited;

	/* How long the drag waited for the page. */
	waited = 0U;
	if (touch->owner == SHELL_TOUCH_OWNER_WAITING && now > touch->begin_us)
		waited = (now - touch->begin_us) / 1000U;
	printf("ZBROWSER TOUCH owner=page contact=%u actions=0x%02x waited=%llu\n", (unsigned)touch_first_contact(touch), actions,
	    (unsigned long long)waited);
	fflush(stdout);

	/* The view's answer is not needed. */
	if (touch->target == SHELL_TOUCH_TARGET_ASKING)
		touch_question_close(touch);
	else if (touch->target == SHELL_TOUCH_TARGET_INNER)
		touch_leave_inner(touch);

	/* The scroller rests where the page is. */
	touch->owner = SHELL_TOUCH_OWNER_PAGE;
	if (touch->pressed)
		kl_scroller_release(touch->scroller, now, 0.0, 0.0);
	touch->pressed = 0;
	touch->dragging = 0;

	/* Fingers that lifted while the drag waited: the touch is over. */
	if (touch->lifted) {
		touch->lifted = 0;
		touch->owner = SHELL_TOUCH_OWNER_NONE;
		memset(touch->fingers, 0, sizeof(touch->fingers));
	}
}

/*
 * A touch pad's two fingers move the scroll by the event's x and y (pixels, as
 * a wheel scrolls) at the compositor's time: libkeiland's scroller takes the
 * gesture's scroller at their first move (from where it is, unless it already
 * owns it; a glide is caught) and follows them.  The page's own scroll takes
 * only y: what they move sideways over it goes to the view as a wheel
 * (shell_touch_across).  Fingers on the screen keep the scroller from them.
 */
static void
touch_pad(
	struct shell_touch *touch,
	const struct shell_touch_event *event,
	uint64_t time)
{
	int holding;
	int caught;

	/* Fingers on the screen hold the page. */
	if (touch->followed > 0U || touch->scroller == NULL)
		return;

	/* Fingers that rest stop what the scroller still moves, and begin nothing. */
	if (event->x == 0.0f && event->y == 0.0f) {
		if (!touch->moving)
			return;
		caught = touch_pad_move(touch, 0.0, 0.0, time, event->arrival);
		touch->pad_down = (touch->target == SHELL_TOUCH_TARGET_PAGE || touch->guessed);
		if (caught) {
			printf("ZBROWSER TOUCH caught source=finger scroll=%.0f\n", touch->scroll);
			fflush(stdout);
		}
		return;
	}

	/* A gesture that lifted while it waited moved nothing: this one begins anew. */
	if (touch->pad_lifted)
		touch_pad_drop(touch);

	/*
	 * The first move with nothing gliding begins a gesture: the view is
	 * asked which scroller it moves, and the moves wait for the answer
	 * (they are dropped meanwhile); then the scroller starts from that
	 * one's scroll.
	 */
	holding = kl_scroller_axis_holding(touch->scroller);
	if (!holding && !touch->moving && touch->pad_down && (touch->target == SHELL_TOUCH_TARGET_PAGE || touch->guessed)) {
		/* A scroll taken over under the fingers: the same gesture drags on from it, with nothing asked. */
		touch_own_page(touch);
	} else if (!holding && !touch->moving) {
		if (!touch->pad_waiting) {
			touch_ask(touch, 1, 0.0f, 0.0f, (double)event->x, (double)event->y, event->arrival);
			touch->pad_waiting = 1;
			touch->pad_held = 0U;
			touch_pad_hold(touch, (double)event->x, (double)event->y, time);
			return;
		}
		if (!touch_target_ready(touch, event->arrival)) {
			touch_pad_hold(touch, (double)event->x, (double)event->y, time);
			return;
		}
		touch_pad_answered(touch);
		touch_pad_replay(touch, event->arrival);
	}

	/* The scroller follows the fingers and owns the scroll until it rests. */
	caught = touch_pad_move(touch, (double)event->x, (double)event->y, time, event->arrival);
	touch->pad_down = (touch->target == SHELL_TOUCH_TARGET_PAGE || touch->guessed);
	if (caught) {
		printf("ZBROWSER TOUCH caught source=finger scroll=%.0f\n", touch->scroll);
		fflush(stdout);
	}
}

/*
 * Gives the scroller the touch pad's fingers' move at its time.  Over the
 * page's own scroll the sideways part is not the scroller's: it is kept for
 * the view as a wheel, or, while the page is moved for the time being, until
 * the answer says whose it is.  Returns 1 when the move caught a glide.
 */
static int
touch_pad_move(
	struct shell_touch *touch,
	double dx,
	double dy,
	uint64_t time,
	uint64_t now)
{
	double own;
	int caught;

	/* Fingers on the pad hold what flew. */
	touch->pad_flying = 0;

	/* What the page was given for the time being is what an inner scroller gets, if the answer names one; the page hears of what is its own. */
	own = dx;
	if (touch->guessed) {
		touch->guess_pad_x += dx;
		touch->guess_pad_y += dy;
		own = 0.0;
	} else if (touch->target != SHELL_TOUCH_TARGET_INNER) {
		touch->across += dx;
		touch->pad_tell += dy;
		own = 0.0;
	}

	/* A move only sideways over the page leaves a scroller already held alone (its speed up and down stays). */
	caught = 0;
	if (dx == 0.0 || own != 0.0 || dy != 0.0 || !kl_scroller_axis_holding(touch->scroller))
		caught = kl_scroller_axis(touch->scroller, own, dy, time, now);
	touch->moving = 1;

	/* Succeeded: whether moving content was caught. */
	return caught;
}

/* What was moved for the time being is the page's: it hears of it, and what went sideways goes to the view; a page that does not scroll leaves the view all of it. */
static void
touch_guess_across(
	struct shell_touch *touch)
{
	/* Only a touch pad's. */
	if (!touch->guessed || !touch->question.pad)
		return;

	/* The page moved by it, or nothing did. */
	if (touch->largest > 0.0) {
		touch->across += touch->guess_pad_x;
		touch->pad_tell += touch->guess_pad_y;
	} else {
		touch->pad_turn_x += touch->guess_pad_x;
		touch->pad_turn_y += touch->guess_pad_y;
	}
	touch->guess_pad_x = 0.0;
	touch->guess_pad_y = 0.0;
}

/*
 * Takes the whole pixels the touch pad's fingers moved sideways over the page
 * since the last take (right positive), keeping the fraction; returns 0 when
 * there are none.
 */
int
shell_touch_across(
	struct shell_touch *touch)
{
	int pixels;

	pixels = (int)touch->across;
	touch->across -= (double)pixels;
	return pixels;
}

/*
 * Takes how far a touch pad's gesture moved the page's own scroll (down
 * positive) since the last take, for the page to be told of, with the gesture
 * (0: one the view did not answer in time).  Returns 1, or 0 when there is
 * nothing to tell.
 */
int
shell_touch_pad_told(
	struct shell_touch *touch,
	uint32_t *gesture,
	double *dy)
{
	/* Nothing moved. */
	if (touch->pad_tell == 0.0)
		return 0;

	/* The distance, and whose it is. */
	*dy = touch->pad_tell;
	touch->pad_tell = 0.0;
	*gesture = 0U;
	if (touch->target == SHELL_TOUCH_TARGET_PAGE)
		*gesture = touch->scroll_gesture;

	/* Succeeded: a distance to tell. */
	return 1;
}

/*
 * Takes what a touch pad's fingers moved over a page that does not scroll, for
 * a gesture the view did not answer in time (right and down positive), for
 * the view to turn the wheel by.  Returns 1, or 0 when there is none.
 */
int
shell_touch_pad_turned(
	struct shell_touch *touch,
	double *dx,
	double *dy)
{
	/* None waits. */
	if (touch->pad_turn_x == 0.0 && touch->pad_turn_y == 0.0)
		return 0;

	/* The distances. */
	*dx = touch->pad_turn_x;
	*dy = touch->pad_turn_y;
	touch->pad_turn_x = 0.0;
	touch->pad_turn_y = 0.0;

	/* Succeeded: a turn for the view. */
	return 1;
}

/* Takes how many of the window's pixels a logical one is (the window's scale): the scroller's feel follows it. */
void
shell_touch_scale(
	struct shell_touch *touch,
	unsigned scale)
{
	if (touch->scroller == NULL || scale == 0U)
		return;
	kl_scroller_set_scale(touch->scroller, (double)scale / (double)KL_SCALE_BASE);
}

/* The view's answer for a touch pad's gesture is in: the scroller takes the gesture's scroller and its place. */
static void
touch_pad_answered(
	struct shell_touch *touch)
{
	touch->pad_waiting = 0;
	touch_use_target(touch);
	if (touch->inner_bounds)
		kl_scroller_set_position(touch->scroller, touch->inner_x, touch->inner_y);
	else
		touch_own_page(touch);
}

/* The touch pad's fingers lift: the page flies on at their velocity, as libkeiland's scroller throws it. */
static void
touch_pad_stop(
	struct shell_touch *touch,
	const struct shell_touch_event *event,
	uint64_t time)
{
	double vx;
	double vy;
	int flung;

	/* The fingers are up: a later move begins another gesture. */
	touch->pad_down = 0;

	/* Fingers lifted before the view answered moved nothing: their gesture is over. */
	if (touch->pad_waiting && touch->target == SHELL_TOUCH_TARGET_ASKING && !touch->guessed) {
		touch->pad_lifted = 1;
		touch->pad_stop_us = time;
		printf("ZBROWSER TOUCH pad-lift-wait moves=%u\n", touch->pad_held);
		fflush(stdout);
		return;
	}

	/* The fingers lifted before the answer and the view has answered since: the gesture is carried out now. */
	if (touch->pad_lifted) {
		touch_pad_carry(touch, event->arrival);
		return;
	}

	/* The view answered but the next move did not come: what they moved meanwhile goes to the scroller first. */
	if (touch->pad_waiting) {
		touch_pad_answered(touch);
		touch_pad_replay(touch, event->arrival);
	}

	/* The scroller throws the page the fingers held (the view takes an inner scroller that snaps to its rest instead). */
	flung = touch_pad_throw(touch, time, event->arrival, &vx, &vy);
	if (touch_snapping(touch)) {
		touch_release_inner(touch, event->arrival, vx, vy);
		return;
	}
	if (flung) {
		printf("ZBROWSER KINETIC fling source=finger vy=%.0f\n", vy);
		fflush(stdout);
	}
}

/*
 * Throws the scroller as the touch pad's fingers lift at stop_us, giving the
 * velocity; returns 1 when it flies.  A snapping inner scroller stays where
 * the fingers left it, for the view brings it to rest: its place is read
 * before the throw, whose momentum counts from the fingers' last move.
 */
static int
touch_pad_throw(
	struct shell_touch *touch,
	uint64_t stop_us,
	uint64_t now,
	double *vx,
	double *vy)
{
	double x;
	double y;
	int snapping;
	int flung;

	/* Where the fingers hold a snapping scroller. */
	x = 0.0;
	y = 0.0;
	snapping = touch_snapping(touch);
	if (snapping)
		(void)kl_scroller_step(touch->scroller, now, &x, &y);

	/* The lift. */
	flung = kl_scroller_axis_stop(touch->scroller, stop_us, now, vx, vy);

	/* A snapping one is put back there, at rest. */
	if (snapping)
		kl_scroller_set_position(touch->scroller, x, y);

	/* The page hears of its own scroll's glide. */
	touch->pad_flying = 0;
	if (flung && touch->target != SHELL_TOUCH_TARGET_INNER)
		touch->pad_flying = 1;

	/* Succeeded: whether it flies. */
	return flung;
}

/* Keeps a touch pad's move made while the view is asked, with its time (a full list adds it to the last). */
static void
touch_pad_hold(
	struct shell_touch *touch,
	double dx,
	double dy,
	uint64_t time)
{
	if (touch->pad_held >= SHELL_TOUCH_PAD_HELD) {
		touch->pad_held_dx[SHELL_TOUCH_PAD_HELD - 1U] += dx;
		touch->pad_held_dy[SHELL_TOUCH_PAD_HELD - 1U] += dy;
		touch->pad_held_us[SHELL_TOUCH_PAD_HELD - 1U] = time;
		return;
	}
	touch->pad_held_dx[touch->pad_held] = dx;
	touch->pad_held_dy[touch->pad_held] = dy;
	touch->pad_held_us[touch->pad_held] = time;
	touch->pad_held++;
}

/* Gives the scroller the touch pad's moves kept while the view was asked, each at its time (for the velocity). */
static void
touch_pad_replay(
	struct shell_touch *touch,
	uint64_t now)
{
	unsigned index;

	for (index = 0; index < touch->pad_held; index++) {
		(void)touch_pad_move(touch, touch->pad_held_dx[index], touch->pad_held_dy[index], touch->pad_held_us[index], now);
	}
	touch->pad_held = 0U;
}

/* A touch pad's gesture that lifted while it waited has its answer: its moves go to the scroller, and the content flies on. */
static void
touch_pad_carry(
	struct shell_touch *touch,
	uint64_t now)
{
	double vx;
	double vy;
	int flung;

	touch->pad_lifted = 0;
	touch_pad_answered(touch);
	touch_pad_replay(touch, now);
	touch->pad_down = 0;
	flung = touch_pad_throw(touch, touch->pad_stop_us, now, &vx, &vy);
	printf("ZBROWSER TOUCH pad-carry vy=%.0f\n", vy);
	if (touch_snapping(touch)) {
		touch_release_inner(touch, now, vx, vy);
		return;
	}
	if (flung)
		printf("ZBROWSER KINETIC fling source=finger vy=%.0f\n", vy);
	fflush(stdout);
}

/* A touch pad's gesture that lifted while it waited is given up (another began): it moved nothing. */
static void
touch_pad_drop(
	struct shell_touch *touch)
{
	touch->pad_lifted = 0;
	touch->pad_waiting = 0;
	touch->pad_held = 0U;
	if (touch->target == SHELL_TOUCH_TARGET_INNER)
		touch_leave_inner(touch);
	else if (touch->target == SHELL_TOUCH_TARGET_ASKING && !touch->guessed)
		touch_question_close(touch);
}

/*
 * Takes the question for the view made since it was last taken: which
 * scroller a gesture moves.  Returns 1 with one, 0 when there is none.
 */
int
shell_touch_question(
	struct shell_touch *touch,
	struct shell_touch_question *question)
{
	if (!touch->asked)
		return 0;
	*question = touch->question;
	touch->asked = 0;
	return 1;
}

/* The gesture whose scroller the view is asked for and has not answered (0: none). */
uint32_t
shell_touch_asking(
	const struct shell_touch *touch)
{
	if (touch->target != SHELL_TOUCH_TARGET_ASKING)
		return 0U;
	return touch->scroll_gesture;
}

/*
 * Takes the view's answer for a gesture: the page's scroll, or an inner
 * scroller (inner) where it is, its range and the size it shows (pixels).
 * An answer for a gesture not asked about any more is dropped.
 */
void
shell_touch_target(
	struct shell_touch *touch,
	uint32_t gesture,
	int kind,
	double x,
	double y,
	double low_x,
	double high_x,
	double low_y,
	double high_y,
	double width,
	double height)
{
	int continuing;

	if (touch->target != SHELL_TOUCH_TARGET_ASKING || gesture != touch->scroll_gesture)
		return;

	/* The wheel's question is the one asked: its answer is its own. */
	if (touch->wheel_asked != 0U && gesture == touch->wheel_asked) {
		touch_wheel_answer(touch, kind);
		return;
	}
	if (kind != SHELL_TOUCH_ANSWER_INNER) {
		touch_guess_across(touch);
		touch->target = SHELL_TOUCH_TARGET_PAGE;
		touch->guessed = 0;
		printf("ZBROWSER TOUCH target=page gesture=%u\n", (unsigned)gesture);
		fflush(stdout);
		return;
	}
	/* An inner scroller's answer for a drag that is over: it was moved as the page's, and stays so. */
	if (touch->guessed) {
		if (touch->question.pad)
			continuing = touch->pad_down || touch->pad_waiting;
		else
			continuing = touch->pressed && touch->dragging;
		if (!continuing) {
			touch_guess_across(touch);
			touch->guessed = 0;
			touch->target = SHELL_TOUCH_TARGET_PAGE;
			touch->ended = touch->scroll_gesture;
			touch->scroll_gesture = 0U;
			printf("ZBROWSER TOUCH target=page gesture=%u late\n", (unsigned)gesture);
			fflush(stdout);
			return;
		}
	}
	touch->target = SHELL_TOUCH_TARGET_INNER;
	touch->inner_x = x;
	touch->inner_y = y;
	touch->inner_low_x = low_x;
	touch->inner_high_x = high_x < low_x ? low_x : high_x;
	touch->inner_low_y = low_y;
	touch->inner_high_y = high_y < low_y ? low_y : high_y;
	touch->inner_width = width < 1.0 ? 1.0 : width;
	touch->inner_height = height < 1.0 ? 1.0 : height;
	touch->inner_dx = 0.0;
	touch->inner_dy = 0.0;
	touch->inner_snaps = 0;
	touch->inner_gesture = gesture;
	printf("ZBROWSER TOUCH target=inner gesture=%u y=%.0f range=%.0f..%.0f\n", (unsigned)gesture, y, low_y, high_y);
	fflush(stdout);
	if (touch->guessed)
		touch_guess_take_back(touch);
}

/* Takes that the inner scroller of a gesture's answer (shell_touch_target) snaps: it is released to the view, not glided. */
void
shell_touch_snaps(
	struct shell_touch *touch,
	uint32_t gesture)
{
	if (touch->target != SHELL_TOUCH_TARGET_INNER || gesture != touch->scroll_gesture)
		return;
	touch->inner_snaps = 1;
}

/*
 * Tells whether a gesture that ended (shell_touch_ended) is to be released to
 * the view, and takes the velocity of its scroll (pixels a second, positive
 * scrolls down and right).  Returns 1 with one, 0 when the gesture just ends.
 */
int
shell_touch_released(
	struct shell_touch *touch,
	uint32_t gesture,
	double *vx,
	double *vy)
{
	if (gesture == 0U || touch->released != gesture)
		return 0;
	touch->released = 0U;
	*vx = touch->released_vx;
	*vy = touch->released_vy;

	/* Succeeded: a release. */
	return 1;
}

/* The gesture whose inner scroller glides on with no finger on it (0: none). */
uint32_t
shell_touch_gliding(
	const struct shell_touch *touch)
{
	/* An inner scroller's, in motion. */
	if (touch->target != SHELL_TOUCH_TARGET_INNER || !touch->inner_bounds || !touch->moving)
		return 0U;

	/* Fingers on the screen or a touch pad hold it. */
	if (touch->pressed || touch->followed > 0U || kl_scroller_axis_holding(touch->scroller))
		return 0U;
	return touch->scroll_gesture;
}

/*
 * Takes the range the view gives now for the inner scroller that glides
 * (shell_touch_gliding): one that came to its end there stops, no further
 * back than the glide has already put it.
 */
void
shell_touch_range(
	struct shell_touch *touch,
	double low_x,
	double high_x,
	double low_y,
	double high_y)
{
	/* The range holds the place the glide is at. */
	low_x = fmin(low_x, touch->inner_x);
	high_x = fmax(high_x, touch->inner_x);
	low_y = fmin(low_y, touch->inner_y);
	high_y = fmax(high_y, touch->inner_y);
	if (low_x == touch->inner_low_x && high_x == touch->inner_high_x && low_y == touch->inner_low_y && high_y == touch->inner_high_y)
		return;

	/* The scroller's new bounds. */
	touch->inner_low_x = low_x;
	touch->inner_high_x = high_x;
	touch->inner_low_y = low_y;
	touch->inner_high_y = high_y;
	(void)kl_scroller_set_bounds(touch->scroller, low_x, high_x, low_y, high_y, touch->inner_width, touch->inner_height);
}

/*
 * Takes the distance the fingers moved the inner scroller since it was
 * last taken, with its gesture.  Returns 1 with one, 0 when there is none.
 */
int
shell_touch_inner(
	struct shell_touch *touch,
	uint32_t *gesture,
	double *dx,
	double *dy)
{
	uint32_t inner;

	/* The distance of the gesture's inner scroller, also when the gesture ended since (its last move still goes to the view). */
	inner = touch->inner_gesture;
	if (inner == 0U)
		return 0;
	if (fabs(touch->inner_dx) < TOUCH_CHANGE_MIN && fabs(touch->inner_dy) < TOUCH_CHANGE_MIN) {
		if (touch->target != SHELL_TOUCH_TARGET_INNER) {
			touch->inner_gesture = 0U;
			touch->inner_dx = 0.0;
			touch->inner_dy = 0.0;
		}
		return 0;
	}
	*gesture = inner;
	*dx = touch->inner_dx;
	*dy = touch->inner_dy;
	touch->inner_dx = 0.0;
	touch->inner_dy = 0.0;
	if (touch->target != SHELL_TOUCH_TARGET_INNER)
		touch->inner_gesture = 0U;
	return 1;
}

/* Takes the gesture whose end the view is to be told (0: none). */
uint32_t
shell_touch_ended(
	struct shell_touch *touch)
{
	uint32_t gesture;

	gesture = touch->ended;
	touch->ended = 0U;
	return gesture;
}

/*
 * Begins a gesture: the view is to be asked which scroller it moves (the
 * gesture an inner scroller had is over).
 */
static void
touch_ask(
	struct shell_touch *touch,
	int pad,
	float x,
	float y,
	double dx,
	double dy,
	uint64_t now)
{
	if (touch->lifted)
		touch_lift_drop(touch);
	if (touch->pad_lifted)
		touch_pad_drop(touch);
	touch_guess_across(touch);
	if (touch->target == SHELL_TOUCH_TARGET_INNER)
		touch_leave_inner(touch);
	else if (touch->scroll_gesture != 0U)
		touch->ended = touch->scroll_gesture;
	touch->next_scroll_gesture++;
	if (touch->next_scroll_gesture == 0U)
		touch->next_scroll_gesture = 1U;
	touch->scroll_gesture = touch->next_scroll_gesture;
	touch->target = SHELL_TOUCH_TARGET_ASKING;
	touch->asked = 1;
	touch->guessed = 0;
	touch->pad_waiting = 0;
	touch->pad_down = 0;
	touch->question.gesture = touch->scroll_gesture;
	touch->question.pad = pad;
	touch->question.x = x;
	touch->question.y = y;
	touch->question.dx = dx;
	touch->question.dy = dy;
	touch->ask_us = now;
}

/*
 * Tells whether the drag may go on: the view's answer is in, or it was not
 * given within a short while and the page is moved for the time being (the
 * question stays open for the answer to take that back), or it was waited for
 * long enough and the page's scroll is the one (the question is closed).
 */
static int
touch_target_ready(
	struct shell_touch *touch,
	uint64_t now)
{
	uint64_t waited;
	int still;

	if (touch->target != SHELL_TOUCH_TARGET_ASKING)
		return 1;
	if (touch->guessed)
		return 1;
	waited = 0U;
	if (now > touch->ask_us)
		waited = now - touch->ask_us;

	/* A page that does not scroll has nothing to move meanwhile: a touch pad's question stays open while the fingers are down. */
	still = 0;
	if (touch->question.pad && touch->largest <= 0.0)
		still = 1;
	if (waited > SHELL_TOUCH_ANSWER_WAIT_US && !still) {
		printf("ZBROWSER TOUCH target=page gesture=%u late\n", (unsigned)touch->scroll_gesture);
		fflush(stdout);
		touch->target = SHELL_TOUCH_TARGET_PAGE;
		touch->ended = touch->scroll_gesture;
		touch->scroll_gesture = 0U;
		return 1;
	}
	if (waited > SHELL_TOUCH_ANSWER_GUESS_US) {
		touch->guessed = 1;
		touch->guess_scroll = touch->scroll;
		touch->guess_pad_x = 0.0;
		touch->guess_pad_y = 0.0;
		printf("ZBROWSER TOUCH target=guess gesture=%u\n", (unsigned)touch->scroll_gesture);
		fflush(stdout);
		return 1;
	}
	return 0;
}

/*
 * A drag that moves the page for the time being while the view's answer is
 * out: closes the question as the page's when the answer is too late, or when
 * the drag is over (the answer can take nothing back from a drag that is
 * over; the page glides as it was moved).
 */
static void
touch_guess_expire(
	struct shell_touch *touch,
	uint64_t now)
{
	int over;

	/* The question was closed some other way. */
	if (touch->target != SHELL_TOUCH_TARGET_ASKING) {
		touch->guessed = 0;
		return;
	}

	/* The drag is over: the fingers lifted (the touch pad's fingers lifted, and nothing they moved waits). */
	if (touch->question.pad)
		over = !kl_scroller_axis_holding(touch->scroller) && !touch->pad_waiting;
	else
		over = !touch->pressed;

	/* A page that does not scroll waits for the answer as long as a touch pad's fingers are down. */
	if (!over && touch->question.pad && touch->largest <= 0.0)
		return;

	/* Or the answer is too late. */
	if (!over && !(now > touch->ask_us && now - touch->ask_us > SHELL_TOUCH_ANSWER_WAIT_US))
		return;
	printf("ZBROWSER TOUCH target=page gesture=%u late\n", (unsigned)touch->scroll_gesture);
	fflush(stdout);
	touch_guess_across(touch);
	touch->target = SHELL_TOUCH_TARGET_PAGE;
	touch->ended = touch->scroll_gesture;
	touch->scroll_gesture = 0U;
	touch->guessed = 0;
}

/*
 * The view's answer named an inner scroller while the page was moved for the
 * time being: the page's scroll goes back to where it was, and what the drag
 * moved since goes to the inner scroller (the finger's drag from its start,
 * the touch pad's moves given to the page).
 */
static void
touch_guess_take_back(
	struct shell_touch *touch)
{
	double scroll;
	double back;

	/* The page's scroll as it was, inside the document. */
	touch->guessed = 0;
	scroll = touch->guess_scroll;
	if (scroll < 0.0)
		scroll = 0.0;
	if (scroll > touch->largest)
		scroll = touch->largest;
	back = touch->scroll - scroll;
	touch->scroll = scroll;
	touch->overscroll = 0.0;
	touch->changed = 1;
	printf("ZBROWSER TOUCH guess back=%.0f scroll=%.0f\n", back, scroll);
	fflush(stdout);

	/* The scroller moves the inner one from here: the finger's drag counts from where it began. */
	touch->moving = 0;
	touch_use_target(touch);
	if (touch->question.pad) {
		if (touch->guess_pad_x != 0.0 || touch->guess_pad_y != 0.0) {
			(void)kl_scroller_axis(touch->scroller, touch->guess_pad_x, touch->guess_pad_y, touch->tick_us, touch->tick_us);
			touch->moving = 1;
		}
		touch->pad_down = 0;
		touch->guess_pad_x = 0.0;
		touch->guess_pad_y = 0.0;
		return;
	}
	touch_press(touch, touch->tick_us);
	touch->base_x = touch->guess_base_x;
	touch->base_y = touch->guess_base_y;

	/* The press is made here, so the round's own press does not move the base again. */
	touch->repress = 0;
}

/* Gives the scroller the bounds of the gesture's scroller: an inner one's, or the page's again. */
static void
touch_use_target(
	struct shell_touch *touch)
{
	if (touch->target == SHELL_TOUCH_TARGET_INNER) {
		(void)kl_scroller_set_bounds(touch->scroller, touch->inner_low_x, touch->inner_high_x, touch->inner_low_y, touch->inner_high_y,
		    touch->inner_width, touch->inner_height);
		kl_scroller_set_position(touch->scroller, touch->inner_x, touch->inner_y);
		touch->inner_bounds = 1;
		return;
	}
	if (touch->inner_bounds) {
		touch->inner_bounds = 0;
		touch->bounds_largest = -1.0;
		touch_own_page(touch);
	}
}

/* Tells whether the gesture moves an inner scroller that snaps, which the view brings to rest. */
static int
touch_snapping(
	const struct shell_touch *touch)
{
	return touch->target == SHELL_TOUCH_TARGET_INNER && touch->inner_bounds && touch->inner_snaps;
}

/*
 * The fingers lifted from an inner scroller that snaps at a velocity of its
 * scroll: what they moved it goes to the view with the gesture's end and the
 * velocity, and nothing glides here.
 */
static void
touch_release_inner(
	struct shell_touch *touch,
	uint64_t now,
	double vx,
	double vy)
{
	double x;
	double y;

	/* Where the fingers left it. */
	(void)kl_scroller_step(touch->scroller, now, &x, &y);
	touch_place(touch, x, y);
	kl_scroller_cancel(touch->scroller, now);

	/* The gesture ends here. */
	touch->released = touch->scroll_gesture;
	touch->released_vx = vx;
	touch->released_vy = vy;
	printf("ZBROWSER TOUCH snap-release gesture=%u vy=%.0f\n", (unsigned)touch->scroll_gesture, vy);
	fflush(stdout);
	touch->pressed = 0;
	touch->dragging = 0;
	touch->moving = 0;
	touch_leave_inner(touch);
}

/* The gesture on an inner scroller is over: the view is told, and the scroller is the page's again where the page is. */
static void
touch_leave_inner(
	struct shell_touch *touch)
{
	touch->ended = touch->scroll_gesture;
	touch->scroll_gesture = 0U;
	touch->target = SHELL_TOUCH_TARGET_PAGE;
	touch_use_target(touch);
}

/*
 * A turn of the mouse wheel over a place of the window (the distances in the
 * pixels the page scrolls, down and right positive) at a time: the turns that
 * come before the next round add up.  The wheel's gesture takes them at that
 * round's tick.
 */
void
shell_touch_wheel(
	struct shell_touch *touch,
	double dx,
	double dy,
	float x,
	float y,
	uint64_t now)
{
	touch->wheel_in_dx += dx;
	touch->wheel_in_dy += dy;
	touch->wheel_in_x = x;
	touch->wheel_in_y = y;
	touch->wheel_in_us = now;
	touch->wheel_in = 1;
}

/*
 * Takes what the wheel's gesture made for the page to be told: the place and
 * the distances of the turns it scrolled the page for.  Returns 1 with one, 0
 * when there is none.
 */
int
shell_touch_wheel_notify(
	struct shell_touch *touch,
	float *x,
	float *y,
	double *dx,
	double *dy)
{
	if (!touch->wheel_notify)
		return 0;
	*x = touch->wheel_notify_x;
	*y = touch->wheel_notify_y;
	*dx = touch->wheel_notify_dx;
	*dy = touch->wheel_notify_dy;
	touch->wheel_notify = 0;
	touch->wheel_notify_dx = 0.0;
	touch->wheel_notify_dy = 0.0;
	return 1;
}

/*
 * Takes the turns of the wheel the view is to scroll itself (an inner
 * scroller, or a page its scripts may stop the wheel of), with the place of
 * the last.  Returns 1 with some, 0 when there are none.
 */
int
shell_touch_wheel_engine(
	struct shell_touch *touch,
	float *x,
	float *y,
	double *dx,
	double *dy)
{
	if (!touch->wheel_engine)
		return 0;
	*x = touch->wheel_engine_x;
	*y = touch->wheel_engine_y;
	*dx = touch->wheel_engine_dx;
	*dy = touch->wheel_engine_dy;
	touch->wheel_engine = 0;
	touch->wheel_engine_dx = 0.0;
	touch->wheel_engine_dy = 0.0;
	return 1;
}

/*
 * Ends the wheel's gesture now, before a turn that goes to the view another
 * way (one with a key held, or a sideways one): the turns not handed on yet
 * go where the gesture sends them (the view's, while it still asks), and
 * the turns placed are the page's, so that the view gets them before that
 * turn.
 */
void
shell_touch_wheel_break(
	struct shell_touch *touch)
{
	/* Turns not taken in yet are the view's, in their order with the turn after them (the main loop places nothing before that turn). */
	if (touch->wheel_in) {
		if (touch->wheel_state == SHELL_TOUCH_WHEEL_NONE) {
			touch->wheel_held_dx = 0.0;
			touch->wheel_held_dy = 0.0;
		}
		if (touch->wheel_state != SHELL_TOUCH_WHEEL_ASKING)
			touch->wheel_state = SHELL_TOUCH_WHEEL_ENGINE;
		touch->wheel_held_dx += touch->wheel_in_dx;
		touch->wheel_held_dy += touch->wheel_in_dy;
		touch->wheel_last_x = touch->wheel_in_x;
		touch->wheel_last_y = touch->wheel_in_y;
		touch->wheel_last_us = touch->wheel_in_us;
		touch->wheel_in_dx = 0.0;
		touch->wheel_in_dy = 0.0;
		touch->wheel_in = 0;
	}

	/* The gesture ends with them. */
	if (touch->wheel_state != SHELL_TOUCH_WHEEL_NONE)
		touch_wheel_end(touch);

	/* A question open for turns placed is let go: the page hears of them before that turn too. */
	if (touch->wheel_asked != 0U)
		touch_wheel_let_go(touch);
}

/* Tells whether the wheel's question is still the one the view is asked. */
static int
touch_wheel_open(
	const struct shell_touch *touch)
{
	return touch->wheel_asked != 0U && touch->target == SHELL_TOUCH_TARGET_ASKING && touch->scroll_gesture == touch->wheel_asked;
}

/* Tells whether the fingers (or a question for them) have the scroller, so that the wheel is the view's. */
static int
touch_wheel_blocked(
	const struct shell_touch *touch)
{
	if (touch->scroller == NULL)
		return 1;
	if (touch->followed > 0U || touch->pressed || touch->pad_waiting)
		return 1;
	if (kl_scroller_axis_holding(touch->scroller))
		return 1;
	if ((touch->target != SHELL_TOUCH_TARGET_PAGE && !touch_wheel_open(touch)) || touch->inner_bounds)
		return 1;
	return 0;
}

/*
 * Moves the wheel's gesture on to a round: settles its question (another
 * gesture's took over, the page went, or the view did not answer for too
 * long), ends the gesture when the turn that came (or none, for long enough)
 * is of another gesture, begins one for a turn that came, and hands the
 * turns to where the gesture's state sends them.
 */
static void
touch_wheel_run(
	struct shell_touch *touch,
	uint64_t now)
{
	float moved_x;
	float moved_y;

	/* The question: the page keeps the turns placed for one that is over; those of a page that went are dropped. */
	if (touch->wheel_asked != 0U) {
		if (!touch_wheel_open(touch)) {
			touch->wheel_asked = 0U;
			touch_wheel_confirm(touch);
			if (touch->wheel_state == SHELL_TOUCH_WHEEL_ASKING)
				touch->wheel_state = SHELL_TOUCH_WHEEL_ENGINE;
		} else if (touch->wheel_token != touch->token) {
			touch->wheel_placed_dx = 0.0;
			touch->wheel_placed_dy = 0.0;
			touch->wheel_moved = 0.0;
			touch_wheel_let_go(touch);
		} else if (now > touch->wheel_asked_us && now - touch->wheel_asked_us > SHELL_TOUCH_WHEEL_UNDO_US) {
			printf("ZBROWSER TOUCH wheel unanswered gesture=%u\n", (unsigned)touch->wheel_asked);
			fflush(stdout);
			touch_wheel_let_go(touch);
		}
	}

	/* Nothing in the gesture, and nothing came. */
	if (touch->wheel_state == SHELL_TOUCH_WHEEL_NONE && !touch->wheel_in)
		return;

	/* A turn after a pause, far from the gesture's place or on another page is another gesture's; with no turn, a pause ends it. */
	if (touch->wheel_state != SHELL_TOUCH_WHEEL_NONE) {
		if (touch->wheel_in) {
			moved_x = touch->wheel_in_x - touch->wheel_x;
			moved_y = touch->wheel_in_y - touch->wheel_y;
			if (moved_x < 0.0f)
				moved_x = -moved_x;
			if (moved_y < 0.0f)
				moved_y = -moved_y;
			if (touch->wheel_in_us > touch->wheel_last_us && touch->wheel_in_us - touch->wheel_last_us > SHELL_TOUCH_WHEEL_GAP_US)
				touch_wheel_end(touch);
			else if (moved_x > SHELL_TOUCH_WHEEL_MOVE || moved_y > SHELL_TOUCH_WHEEL_MOVE)
				touch_wheel_end(touch);
			else if (touch->wheel_token != touch->token)
				touch_wheel_end(touch);
		} else if (now > touch->wheel_last_us && now - touch->wheel_last_us > SHELL_TOUCH_WHEEL_GAP_US) {
			touch_wheel_end(touch);
			return;
		}
	}

	/* A new gesture for a turn. */
	if (touch->wheel_state == SHELL_TOUCH_WHEEL_NONE && touch->wheel_in)
		touch_wheel_begin(touch, now);

	/* The turns that came join the gesture's. */
	if (touch->wheel_in) {
		touch->wheel_held_dx += touch->wheel_in_dx;
		touch->wheel_held_dy += touch->wheel_in_dy;
		touch->wheel_last_x = touch->wheel_in_x;
		touch->wheel_last_y = touch->wheel_in_y;
		touch->wheel_last_us = touch->wheel_in_us;
		touch->wheel_in_dx = 0.0;
		touch->wheel_in_dy = 0.0;
		touch->wheel_in = 0;
	}

	/* An answer that did not come in time: the page's scroll is placed (the question stays, and its answer may take the turns back). */
	if (touch->wheel_state == SHELL_TOUCH_WHEEL_ASKING && now > touch->wheel_asked_us && now - touch->wheel_asked_us > touch->wheel_wait_us) {
		printf("ZBROWSER TOUCH wheel late gesture=%u\n", (unsigned)touch->wheel_asked);
		fflush(stdout);
		touch->wheel_state = SHELL_TOUCH_WHEEL_PLACE;
	}

	/* The turns go where the state sends them. */
	touch_wheel_flush(touch);
}

/*
 * Begins the wheel's gesture at the first turn: the view is asked which
 * scroller the wheel moves (the turns wait for the answer, less long when the
 * view said so for the page a moment ago, here), and a wheel the fingers'
 * gesture is in the way of is the view's.
 */
static void
touch_wheel_begin(
	struct shell_touch *touch,
	uint64_t now)
{
	float moved_x;
	float moved_y;
	int adopted;
	int cached;

	/*
	 * An earlier gesture's question still open (on this page, and within
	 * its while: touch_wheel_run lets go of the others), asked near here,
	 * goes on for this gesture: its answer is taken for these turns too,
	 * so that a wheel turned in short bursts over a busy page is taken
	 * back as a whole.  One asked farther away is let go (the page keeps
	 * the turns placed for it): only one question is open at a time, and
	 * the answer there need not be the one here.
	 */
	adopted = 0;
	if (touch->wheel_asked != 0U) {
		moved_x = touch->wheel_in_x - touch->wheel_asked_x;
		moved_y = touch->wheel_in_y - touch->wheel_asked_y;
		if (moved_x < 0.0f)
			moved_x = -moved_x;
		if (moved_y < 0.0f)
			moved_y = -moved_y;
		if (touch_wheel_open(touch) && moved_x <= SHELL_TOUCH_WHEEL_MOVE && moved_y <= SHELL_TOUCH_WHEEL_MOVE)
			adopted = 1;
		else
			touch_wheel_let_go(touch);
	}

	/* Where it began and on what page. */
	touch->wheel_x = touch->wheel_in_x;
	touch->wheel_y = touch->wheel_in_y;
	touch->wheel_last_x = touch->wheel_in_x;
	touch->wheel_last_y = touch->wheel_in_y;
	touch->wheel_last_us = touch->wheel_in_us;
	touch->wheel_token = touch->token;
	touch->wheel_held_dx = 0.0;
	touch->wheel_held_dy = 0.0;

	/* The fingers have the scroller, or the page does not scroll: the view has the turns. */
	if (touch_wheel_blocked(touch) || touch->largest <= 0.0) {
		touch->wheel_state = SHELL_TOUCH_WHEEL_ENGINE;
		return;
	}

	/* The earlier question's turns wait for its answer as long as they would have, and are placed after. */
	if (adopted) {
		touch->wheel_state = SHELL_TOUCH_WHEEL_ASKING;
		if (now > touch->wheel_asked_us && now - touch->wheel_asked_us > touch->wheel_wait_us)
			touch->wheel_state = SHELL_TOUCH_WHEEL_PLACE;
		return;
	}

	/* An answer for the page's scroll a moment ago, near here on this page, shortens the wait. */
	cached = 0;
	if (touch->wheel_cache && touch->wheel_cache_token == touch->token && now >= touch->wheel_cache_us &&
	    now - touch->wheel_cache_us <= SHELL_TOUCH_WHEEL_CACHE_US) {
		moved_x = touch->wheel_in_x - touch->wheel_cache_x;
		moved_y = touch->wheel_in_y - touch->wheel_cache_y;
		if (moved_x < 0.0f)
			moved_x = -moved_x;
		if (moved_y < 0.0f)
			moved_y = -moved_y;
		if (moved_x <= SHELL_TOUCH_WHEEL_MOVE && moved_y <= SHELL_TOUCH_WHEEL_MOVE)
			cached = 1;
	}

	/* The view is asked. */
	touch_ask(touch, 0, touch->wheel_in_x, touch->wheel_in_y, 0.0, touch->wheel_in_dy, now);
	touch->wheel_asked = touch->scroll_gesture;
	touch->wheel_asked_us = now;
	touch->wheel_asked_x = touch->wheel_in_x;
	touch->wheel_asked_y = touch->wheel_in_y;
	touch->wheel_wait_us = cached ? SHELL_TOUCH_WHEEL_CACHE_WAIT_US : SHELL_TOUCH_ANSWER_WAIT_US;
	touch->wheel_state = SHELL_TOUCH_WHEEL_ASKING;
}

/*
 * Ends the wheel's gesture: turns held for the view's answer go to the view
 * (and the question with them); a question for turns placed stays, as its
 * answer may still take them back.
 */
static void
touch_wheel_end(
	struct shell_touch *touch)
{
	if (touch->wheel_state == SHELL_TOUCH_WHEEL_ASKING) {
		touch->wheel_state = SHELL_TOUCH_WHEEL_ENGINE;
		touch_wheel_let_go(touch);
	}
	touch_wheel_flush(touch);
	touch->wheel_state = SHELL_TOUCH_WHEEL_NONE;
}

/* Lets the wheel's question go unanswered: the view is told it is over (when it still is asked), and the page keeps the turns placed for it. */
static void
touch_wheel_let_go(
	struct shell_touch *touch)
{
	if (touch_wheel_open(touch)) {
		touch->target = SHELL_TOUCH_TARGET_PAGE;
		touch->ended = touch->scroll_gesture;
		touch->scroll_gesture = 0U;
	}
	touch->wheel_asked = 0U;
	touch_wheel_confirm(touch);
}

/* The turns placed before the view's answer are the page's: it is told of them. */
static void
touch_wheel_confirm(
	struct shell_touch *touch)
{
	if (touch->wheel_placed_dx != 0.0 || touch->wheel_placed_dy != 0.0) {
		touch->wheel_notify = 1;
		touch->wheel_notify_x = touch->wheel_last_x;
		touch->wheel_notify_y = touch->wheel_last_y;
		touch->wheel_notify_dx += touch->wheel_placed_dx;
		touch->wheel_notify_dy += touch->wheel_placed_dy;
	}
	touch->wheel_placed_dx = 0.0;
	touch->wheel_placed_dy = 0.0;
	touch->wheel_moved = 0.0;
}

/*
 * The turns placed before the view's answer were not the page's scroll's:
 * the page's scroll goes back by what they moved it, and the view has them.
 * While fingers hold the scroller, the page keeps them instead.
 */
static void
touch_wheel_take_back(
	struct shell_touch *touch)
{
	double scroll;

	if (touch->wheel_placed_dx == 0.0 && touch->wheel_placed_dy == 0.0)
		return;
	if (touch->scroller == NULL || touch->followed > 0U || touch->pressed || kl_scroller_axis_holding(touch->scroller) || touch->inner_bounds) {
		touch_wheel_confirm(touch);
		return;
	}

	/* The page's scroll as it was before them, inside the document. */
	scroll = touch->scroll - touch->wheel_moved;
	if (scroll < 0.0)
		scroll = 0.0;
	if (scroll > touch->largest)
		scroll = touch->largest;
	touch->moving = 0;
	touch->scroll = scroll;
	touch->overscroll = 0.0;
	touch->changed = 1;
	touch_own_page(touch);
	printf("ZBROWSER TOUCH wheel back=%.0f scroll=%.0f\n", touch->wheel_moved, scroll);
	fflush(stdout);

	/* The view scrolls by them, or the page stops them. */
	touch->wheel_engine = 1;
	touch->wheel_engine_x = touch->wheel_last_x;
	touch->wheel_engine_y = touch->wheel_last_y;
	touch->wheel_engine_dx += touch->wheel_placed_dx;
	touch->wheel_engine_dy += touch->wheel_placed_dy;
	touch->wheel_placed_dx = 0.0;
	touch->wheel_placed_dy = 0.0;
	touch->wheel_moved = 0.0;
}

/*
 * Hands the turns held to where the gesture's state sends them: the page's
 * scroll (and a notice for the page, once the view's answer says it is the
 * page's), or the view.  Fingers that took the scroller give the rest of the
 * gesture to the view.
 */
static void
touch_wheel_flush(
	struct shell_touch *touch)
{
	double scroll;

	if (touch->wheel_held_dx == 0.0 && touch->wheel_held_dy == 0.0)
		return;
	if (touch->wheel_state == SHELL_TOUCH_WHEEL_PLACE && touch_wheel_blocked(touch))
		touch->wheel_state = SHELL_TOUCH_WHEEL_ENGINE;

	if (touch->wheel_state == SHELL_TOUCH_WHEEL_PLACE) {
		/* The scroller rests where the page is, and the page's scroll moves by the vertical distance, inside the document. */
		scroll = touch->scroll + touch->wheel_held_dy;
		if (scroll < 0.0)
			scroll = 0.0;
		if (scroll > touch->largest)
			scroll = touch->largest;
		touch->moving = 0;
		if (touch_wheel_open(touch))
			touch->wheel_moved += scroll - touch->scroll;
		touch->scroll = scroll;
		touch->overscroll = 0.0;
		touch->changed = 1;
		touch_own_page(touch);

		/* The page is told of the turns afterwards (once the view's answer is in). */
		if (touch_wheel_open(touch)) {
			touch->wheel_placed_dx += touch->wheel_held_dx;
			touch->wheel_placed_dy += touch->wheel_held_dy;
		} else {
			touch->wheel_notify = 1;
			touch->wheel_notify_x = touch->wheel_last_x;
			touch->wheel_notify_y = touch->wheel_last_y;
			touch->wheel_notify_dx += touch->wheel_held_dx;
			touch->wheel_notify_dy += touch->wheel_held_dy;
		}
		touch->wheel_held_dx = 0.0;
		touch->wheel_held_dy = 0.0;
	} else if (touch->wheel_state == SHELL_TOUCH_WHEEL_ENGINE) {
		touch->wheel_engine = 1;
		touch->wheel_engine_x = touch->wheel_last_x;
		touch->wheel_engine_y = touch->wheel_last_y;
		touch->wheel_engine_dx += touch->wheel_held_dx;
		touch->wheel_engine_dy += touch->wheel_held_dy;
		touch->wheel_held_dx = 0.0;
		touch->wheel_held_dy = 0.0;
	}
}

/*
 * The view's answer for the wheel's question: the page's scroll is placed
 * here (the turns placed are the page's, and the answer shortens the wait of
 * the next gesture there), an inner scroller or a page that may stop the
 * wheel is the view's (the turns, those held and those placed too, go to it).
 * The view is told the gesture is over: it needs it for the answer only.
 */
static void
touch_wheel_answer(
	struct shell_touch *touch,
	int kind)
{
	uint32_t gesture;

	gesture = touch->wheel_asked;
	touch->target = SHELL_TOUCH_TARGET_PAGE;
	touch->ended = touch->scroll_gesture;
	touch->scroll_gesture = 0U;
	touch->wheel_asked = 0U;
	if (kind == SHELL_TOUCH_ANSWER_PAGE) {
		touch->wheel_cache = 1;
		touch->wheel_cache_token = touch->wheel_token;
		touch->wheel_cache_x = touch->wheel_x;
		touch->wheel_cache_y = touch->wheel_y;
		touch->wheel_cache_us = shell_touch_clock();
		touch_wheel_confirm(touch);
		if (touch->wheel_state == SHELL_TOUCH_WHEEL_ASKING)
			touch->wheel_state = SHELL_TOUCH_WHEEL_PLACE;
	} else {
		touch->wheel_cache = 0;
		touch_wheel_take_back(touch);
		if (touch->wheel_state != SHELL_TOUCH_WHEEL_NONE)
			touch->wheel_state = SHELL_TOUCH_WHEEL_ENGINE;
	}
	printf("ZBROWSER TOUCH wheel target=%s gesture=%u\n", kind == SHELL_TOUCH_ANSWER_PAGE ? "page" : "view", (unsigned)gesture);
	fflush(stdout);
}

/*
 * Reports in how many milliseconds the wheel's gesture needs a round (the
 * turns' wait for the view's answer, a look for the answer that may take
 * placed turns back, or its pause's end), or -1 when it is not on.
 */
static int
touch_wheel_due(
	const struct shell_touch *touch,
	uint64_t now)
{
	uint64_t end;
	int due;
	int pause;

	if (touch->wheel_state == SHELL_TOUCH_WHEEL_NONE && touch->wheel_asked == 0U)
		return -1;
	if (touch->wheel_state == SHELL_TOUCH_WHEEL_ASKING)
		return TOUCH_TICK_MS;
	due = -1;
	if (touch->wheel_asked != 0U)
		due = TOUCH_WHEEL_POLL_MS;
	if (touch->wheel_state != SHELL_TOUCH_WHEEL_NONE) {
		end = touch->wheel_last_us + SHELL_TOUCH_WHEEL_GAP_US;
		pause = 0;
		if (end > now)
			pause = (int)((end - now) / 1000U) + 1;
		if (due < 0 || pause < due)
			due = pause;
	}
	return due;
}
