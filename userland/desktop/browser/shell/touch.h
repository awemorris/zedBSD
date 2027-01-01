/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The touch screen of the browser's window.
 *
 * A finger (or two, by their centroid) drags the page, and a flick glides
 * on (libkeiland's scroller): past either end of the document the content
 * stretches and springs back (the view's overscroll); a touch catches a
 * glide.  A tap is a click of the primary button (two quick taps are two
 * clicks, which the page reads as a double click); a long press lifted
 * without moving is a click of the secondary button.  A scroll placed
 * otherwise (the wheel, a key, a link, another page) is taken over: a
 * glide stops there, and a finger down drags on from it.
 *
 * The page has the fingers as touch pointers (pointerdown, pointermove,
 * pointerup).  Who they scroll is decided when a drag begins: where no
 * element of the page has a touch-action, the scroller, at once; else by
 * what the page answers for the finger (its touch-action allows the scroll
 * in the direction of the drag or not: if not, the page keeps the fingers
 * and the scroller does nothing; if the scroller has them, the page is
 * told pointercancel).  An answer that has not come within a short while
 * is the scroller's.
 *
 * The view's answer of which scroller a drag moves (shell_touch_target) may
 * be slow, as the page's scripts are busy.  The drag waits for it only a
 * short while (SHELL_TOUCH_ANSWER_GUESS_US), then moves the page for the time
 * being and keeps the question open; if within SHELL_TOUCH_ANSWER_WAIT_US the
 * answer names an inner scroller, the page's scroll goes back to where it was
 * and what the drag moved since goes to the inner scroller.  An answer after
 * that, or after the drag is over, leaves the page as it was moved.
 *
 * An inner scroller that snaps is not glided here: when the fingers lift, its
 * gesture ends at once and the velocity of the scroll then is given to the
 * view (shell_touch_released), which takes the scroller to where it comes to
 * rest.
 *
 * A mouse wheel scrolls the page the same way when the view says the page
 * itself takes it and its scripts cannot stop it (the wheel's gesture:
 * shell_touch_wheel): the page's scroll is placed at once and the page is
 * told of the wheel afterwards; over an inner scroller, or where a script may
 * stop the wheel, the wheel goes to the view as it was turned.  Turns placed
 * before the view answered (it was slow, or it said so for the page there a
 * moment ago) are taken back and given to the view when its answer, within
 * a while, is not the page's scroll.
 *
 * Nothing here speaks Wayland or the view: the window queues the wl_touch
 * events, the main loop hands them here with the page's scroll and range
 * each round, and takes the scroll, the overscroll and the events for the
 * page made here.
 */

#ifndef KEILAND_BROWSER_SHELL_TOUCH_H
#define KEILAND_BROWSER_SHELL_TOUCH_H

#include <stdint.h>

#include <keiland/keiland.h>

/* The kinds of touch input the window queues. */
#define SHELL_TOUCH_DOWN	0U
#define SHELL_TOUCH_MOTION	1U
#define SHELL_TOUCH_UP		2U
#define SHELL_TOUCH_CANCEL	3U

/* What the view answers for a gesture's scroller (<browser/browser.h>'s BROWSER_SCROLL_TARGET_*). */
#define SHELL_TOUCH_ANSWER_PAGE		0
#define SHELL_TOUCH_ANSWER_INNER	1
#define SHELL_TOUCH_ANSWER_HELD		2

/*
 * The state of the wheel's gesture: none, the view asked which scroller the
 * wheel moves (the turns wait), the page's scroll placed here, or the view
 * given the turns as they come (an inner scroller, or a page that may stop
 * them).
 */
#define SHELL_TOUCH_WHEEL_NONE		0
#define SHELL_TOUCH_WHEEL_ASKING	1
#define SHELL_TOUCH_WHEEL_PLACE		2
#define SHELL_TOUCH_WHEEL_ENGINE	3

/* How long without a turn ends the wheel's gesture (microseconds), how far the pointer may move in one (pixels), and how long an answer for the page's scroll holds for the next gesture there (microseconds). */
#define SHELL_TOUCH_WHEEL_GAP_US	300000ULL
#define SHELL_TOUCH_WHEEL_MOVE		8.0f
#define SHELL_TOUCH_WHEEL_CACHE_US	5000000ULL

/*
 * How long the turns wait for the view's answer when it said a moment ago
 * that the page there scrolls (SHELL_TOUCH_ANSWER_WAIT_US otherwise), and
 * how long after the question its answer may still take back the turns
 * placed before it (microseconds; a later one is not waited for).
 *
 * Past that while the page keeps the turns and hears of them as a wheel it
 * cannot cancel.  Other browsers wait for a page's listener that may cancel
 * the wheel however long its script is busy, and let it cancel every turn:
 * over a page busy for more than the while (a task of over 2 s), a listener
 * that cancels the wheel does not stop the scroll here where it would there.
 * The bound keeps a wheel that a busy page will not cancel from jumping back
 * long after it was turned.
 */
#define SHELL_TOUCH_WHEEL_CACHE_WAIT_US	80000ULL
#define SHELL_TOUCH_WHEEL_UNDO_US	2000000ULL

/*
 * A touch pad's two fingers: a move of the scroll (x and y as a wheel
 * scrolls, surface pixels; neither: the fingers rest) and their lift, which
 * libkeiland's scroller turns into the same flight as a finger's on the
 * screen.
 */
#define SHELL_TOUCH_PAD		4U
#define SHELL_TOUCH_PAD_STOP	5U

/* The buttons a tap presses (the DOM's numbers, <browser/browser.h>'s BROWSER_BUTTON_PRIMARY and _SECONDARY). */
#define SHELL_TOUCH_PRIMARY	0
#define SHELL_TOUCH_SECONDARY	2

/*
 * Who has the fingers: nobody (none is down), the fingers before the drag
 * began (the page has their events and a tap is still possible), the drag
 * waiting for the page's answer (the scroller does nothing yet), the
 * scroller (the page was told pointercancel), or the page (the scroller
 * does nothing).
 */
#define SHELL_TOUCH_OWNER_NONE		0
#define SHELL_TOUCH_OWNER_UNDECIDED	1
#define SHELL_TOUCH_OWNER_WAITING	2
#define SHELL_TOUCH_OWNER_SCROLL	3
#define SHELL_TOUCH_OWNER_PAGE		4

/* One event the fingers make for the page (SHELL_TOUCH_PAGE_*), in order. */
#define SHELL_TOUCH_PAGE_DOWN	0U
#define SHELL_TOUCH_PAGE_MOVE	1U
#define SHELL_TOUCH_PAGE_UP	2U
#define SHELL_TOUCH_PAGE_CANCEL	3U
#define SHELL_TOUCH_PAGE_TAP	4U

/*
 * Which scroller the fingers' gesture moves: the page's own scroll (placed
 * by the main loop with the view's scroll and overscroll), none yet while the
 * view is asked which one (shell_touch_question, shell_touch_target), or an
 * inner one the view keeps for the gesture (an element or a frame's
 * document), moved by distances (shell_touch_inner).
 */
#define SHELL_TOUCH_TARGET_PAGE		0
#define SHELL_TOUCH_TARGET_ASKING	1
#define SHELL_TOUCH_TARGET_INNER	2

/*
 * A question for the view: which scroller gesture moves, from a place
 * (surface pixels; for a touch pad's, pad is 1 and the main loop gives the
 * pointer's place) toward a distance (dx, dy: positive scrolls down and
 * right).
 */
struct shell_touch_question {
	uint32_t gesture;
	int pad;
	float x;
	float y;
	double dx;
	double dy;
};

/* How many fingers the page is told of at once, and how many events for it wait for the main loop, at most. */
#define SHELL_TOUCH_FINGERS	10U
#define SHELL_TOUCH_PAGES	64U

/* How many touch pad moves are kept, at most, while the view is asked which scroller they move. */
#define SHELL_TOUCH_PAD_HELD	16U

/*
 * How long the page's answer is waited for after the finger went down, in
 * microseconds (for the wheel, and for the touch-action's answer); for the
 * view's answer of which scroller a drag moves, how long after the question
 * the page's scroll that was moved meanwhile may still be taken back, and how
 * long the question stays open.
 */
#define SHELL_TOUCH_ANSWER_WAIT_US	150000ULL

/* How long a drag (a finger's or a touch pad's) waits for the view's answer of which scroller it moves before it moves the page for the time being, in microseconds. */
#define SHELL_TOUCH_ANSWER_GUESS_US	48000ULL

/* What a finger may do besides the page's events when the page has not told it (everything, the touch-action auto). */
#define SHELL_TOUCH_ACTIONS_ALL	0x3FU

/* The directions of the scroll the fingers' drag makes, as the page's answer names them (<browser/browser.h>'s BROWSER_TOUCH_PAN_*). */
#define SHELL_TOUCH_PAN_LEFT	0x01U
#define SHELL_TOUCH_PAN_RIGHT	0x02U
#define SHELL_TOUCH_PAN_UP	0x04U
#define SHELL_TOUCH_PAN_DOWN	0x08U

/*
 * One touch input: its kind (SHELL_TOUCH_*), the finger (wl_touch's id),
 * where in the window (surface pixels; not for UP and CANCEL), the
 * compositor's time (milliseconds of CLOCK_MONOTONIC, the low 32 bits; not
 * for CANCEL), and when the window read it (microseconds of the same
 * clock, shell_touch_clock).
 */
struct shell_touch_event {
	unsigned type;
	int32_t id;
	float x;
	float y;
	uint32_t time;
	uint64_t arrival;
};

/*
 * One event the fingers make for the page: its kind (SHELL_TOUCH_PAGE_*),
 * the finger's contact number, the button of a tap (SHELL_TOUCH_PRIMARY or
 * _SECONDARY) and where (surface pixels).
 */
struct shell_touch_page {
	unsigned kind;
	uint32_t contact;
	int button;
	float x;
	float y;
};

/*
 * A finger the page was told of: wl_touch's id, the contact number it got
 * (not 0, and not used again soon: wl_touch's ids are), and the page's
 * answer for it (what its touch-action allows, SHELL_TOUCH_PAN_* and the
 * rest) once there is one, and where it was last (surface pixels).
 * lifted says the finger has lifted (the page was told) and is kept until the
 * drag it was in has its answer.
 */
struct shell_touch_finger {
	int used;
	int32_t id;
	uint32_t contact;
	int answered;
	unsigned actions;
	float x;
	float y;
	int lifted;
};

/*
 * When the fingers' next round is (the main loop's, one for a window).
 *
 * on says the fingers or a glide want rounds, asked that one is wanted at
 * once (an input, an answer, a frame about to be drawn), and next_us when one
 * is due without that (microseconds of shell_touch_clock).  The main loop
 * wakes far more often than that (each frame the page commits wakes it), and
 * a round that moves the page makes it commit a frame: the rounds in between
 * are left out.
 */
struct shell_touch_pace {
	int on;
	int asked;
	uint64_t next_us;
};

/*
 * The fingers and the page's scroll they move.
 *
 * token is the page the scroll belongs to (another page is taken over as a
 * scroll set elsewhere), largest how far it scrolls and height the view's
 * (bounds_* as the scroller last got them).  origin is the scroll the
 * scroller counts from (0, until the page moves its scroll with the content
 * while the scroller owns it, shell_touch_held).  scroll is where the fingers
 * last put the page (pixels, within the document) and overscroll how far past
 * an end they stretch it (pixels, positive down: the content moved down past
 * the top); changed says the main loop has not taken them.
 *
 * pressed says the scroller holds the touch, moving that it owns the
 * scroll (from a touch until it rests), dragging that the drag scrolls,
 * held that a long press waits for its lift, and caught that the touch
 * caught a glide; followed is how many fingers the gestures follow,
 * base_* the drag's offset when the scroller was last pressed, and
 * repress that the scroll was taken over under a finger and the next tick
 * presses the scroller again.
 *
 * owner says who has the fingers (SHELL_TOUCH_OWNER_*).  uses is whether the
 * page shown has any touch-action (as the main loop last said) and page_uses
 * its value when the first finger went down, wait_page that the drag waited
 * for the page's answer; down_us is when that was and begin_us when the drag
 * began (microseconds), drag_x and drag_y how far the fingers had moved then.
 * fingers are the ones the page was told of; last_contact is the one lifted
 * last.  pages are the events for the page not yet taken, oldest first.
 */
struct shell_touch {
	struct kl_gesture *gesture;
	struct kl_scroller *scroller;

	/* The page as the main loop last gave it. */
	unsigned long token;
	double largest;
	double height;
	double bounds_largest;
	double bounds_height;
	double bounds_origin;
	double origin;

	/* What the fingers set, not yet taken. */
	double scroll;
	double overscroll;
	int changed;

	/* The fingers' touch and drag. */
	unsigned followed;
	int pressed;
	int moving;
	int dragging;
	int held;
	int caught;
	float press_x;
	float press_y;
	double base_x;
	double base_y;
	int repress;

	/* Who has the fingers, and what the page said it would do. */
	int owner;
	int uses;
	int page_uses;
	uint64_t down_us;
	uint64_t begin_us;
	double drag_x;
	double drag_y;
	uint32_t next_contact;
	uint32_t last_contact;
	int wait_page;
	struct shell_touch_finger fingers[SHELL_TOUCH_FINGERS];
	int lifted;
	double lift_x;
	double lift_y;
	double lift_vx;
	double lift_vy;

	/*
	 * The scroller the gesture moves (SHELL_TOUCH_TARGET_*) and its
	 * number (scroll_gesture, 0: none), the question for the view not yet
	 * taken (asked) and when it was made, the gesture whose end the view
	 * is not told yet (ended, 0: none), and an inner scroller's range and
	 * place (its pixels) as the fingers last put it, with the distance
	 * the main loop has not taken.  inner_bounds says the scroller holds
	 * the inner one's bounds, and inner_gesture is the gesture of the
	 * inner scroller whose distance is not taken yet (it stays after the
	 * gesture is over, until the view gets it).  pad_held moves of the
	 * touch pad (pad_held_dx, pad_held_dy and the time of each,
	 * pad_held_us) are kept while the view is asked, to go to the
	 * scroller after the answer.  pad_lifted says the pad's fingers
	 * lifted (at pad_stop_us) before the answer: the gesture is carried
	 * out when it comes.  lifted says the same of a finger drag that
	 * waited (lift_x and lift_y are how far it had moved, lift_vx and
	 * lift_vy its velocity); its fingers stay (lifted) until then.
	 * pad_down says the touch pad's fingers move the page's scroll and
	 * have not lifted (a scroll taken over under them is the same
	 * gesture).
	 */
	int target;
	uint32_t scroll_gesture;
	uint32_t next_scroll_gesture;
	int asked;
	int pad_waiting;
	int pad_down;
	int pad_lifted;
	uint64_t pad_stop_us;
	unsigned pad_held;
	double pad_held_dx[SHELL_TOUCH_PAD_HELD];
	double pad_held_dy[SHELL_TOUCH_PAD_HELD];
	uint64_t pad_held_us[SHELL_TOUCH_PAD_HELD];
	struct shell_touch_question question;

	/*
	 * guessed says the question is still open while the page is moved for
	 * the time being: guess_scroll is the page's scroll when it began,
	 * guess_base_x and guess_base_y the offset the finger's drag was
	 * measured from, guess_pad_x and guess_pad_y the touch pad's moves
	 * given to the page since.  An answer within the while that names an
	 * inner scroller takes them back and gives them to it.  tick_us is
	 * the time of the last tick.
	 */
	int guessed;
	double guess_scroll;
	double guess_base_x;
	double guess_base_y;
	double guess_pad_x;
	double guess_pad_y;

	/* How far the touch pad's fingers moved sideways over the page, not taken by the main loop yet (pixels). */
	double across;

	/* How far they, or the glide after them (pad_flying), moved the page's own scroll down, which the page is not told of yet. */
	double pad_tell;
	int pad_flying;

	/* What they moved over a page that does not scroll, for a gesture the view did not answer in time: the view gets it as turns of the wheel. */
	double pad_turn_x;
	double pad_turn_y;
	uint64_t tick_us;
	uint64_t ask_us;
	uint32_t ended;
	int inner_bounds;
	int inner_snaps;
	uint32_t inner_gesture;
	double inner_x;
	double inner_y;
	double inner_low_x;
	double inner_high_x;
	double inner_low_y;
	double inner_high_y;
	double inner_width;
	double inner_height;
	double inner_dx;
	double inner_dy;

	/* The gesture that ended with its fingers lifting from a scroller that snaps (0: none), and the velocity of the scroll then. */
	uint32_t released;
	double released_vx;
	double released_vy;

	/*
	 * The mouse wheel's gesture (SHELL_TOUCH_WHEEL_*), where it began (x,
	 * y) and its page, and where and when the last turn came.  The
	 * question for the view it made and has no answer for (asked: its
	 * number, 0 for none; asked_us: when; asked_x, asked_y: where;
	 * wait_us: how long the turns wait for it), which may outlast the
	 * gesture and go on for the next one there; the turns placed before
	 * that answer (placed_*), which the page is not told of yet, and how
	 * far they moved the page's scroll (moved).  A turn not yet taken in
	 * (in_*: its distances, its place and its time) waits for the next
	 * round; the turns held while the view is asked add up in held_*.
	 * What the gesture made for the view and the main loop has not taken:
	 * the notice of the turns it scrolled for (notify_*) and the turns
	 * for the view to scroll (engine_*), each at the latest place.  The
	 * view's last answer that the page scrolls (cache_*: its page, place
	 * and time) lets the next gesture there wait less.
	 */
	int wheel_state;
	uint32_t wheel_asked;
	uint64_t wheel_asked_us;
	float wheel_asked_x;
	float wheel_asked_y;
	uint64_t wheel_wait_us;
	double wheel_placed_dx;
	double wheel_placed_dy;
	double wheel_moved;
	unsigned long wheel_token;
	float wheel_x;
	float wheel_y;
	float wheel_last_x;
	float wheel_last_y;
	uint64_t wheel_last_us;
	int wheel_in;
	float wheel_in_x;
	float wheel_in_y;
	uint64_t wheel_in_us;
	double wheel_in_dx;
	double wheel_in_dy;
	double wheel_held_dx;
	double wheel_held_dy;
	int wheel_notify;
	float wheel_notify_x;
	float wheel_notify_y;
	double wheel_notify_dx;
	double wheel_notify_dy;
	int wheel_engine;
	float wheel_engine_x;
	float wheel_engine_y;
	double wheel_engine_dx;
	double wheel_engine_dy;
	int wheel_cache;
	unsigned long wheel_cache_token;
	float wheel_cache_x;
	float wheel_cache_y;
	uint64_t wheel_cache_us;

	/* The events for the page made and not yet taken, oldest first. */
	struct shell_touch_page pages[SHELL_TOUCH_PAGES];
	unsigned page_count;
};

/* The touch screen (touch.c). */
int shell_touch_open(struct shell_touch *touch);
void shell_touch_close(struct shell_touch *touch);
void shell_touch_held(struct shell_touch *touch, unsigned long token, double shift);
void shell_touch_layout(struct shell_touch *touch, unsigned long token, double scroll, double largest, double height, int pending);
void shell_touch_scale(struct shell_touch *touch, unsigned scale);
int shell_touch_across(struct shell_touch *touch);
void shell_touch_event(struct shell_touch *touch, const struct shell_touch_event *event);
int shell_touch_tick(struct shell_touch *touch, uint64_t now);
int shell_touch_scroll(struct shell_touch *touch, double *scroll, double *overscroll);
void shell_touch_page_uses(struct shell_touch *touch, int uses);
void shell_touch_answer(struct shell_touch *touch, uint32_t contact, unsigned actions);
unsigned shell_touch_unanswered(const struct shell_touch *touch, uint32_t *contacts, unsigned max);
int shell_touch_take_page(struct shell_touch *touch, struct shell_touch_page *event);
uint64_t shell_touch_clock(void);
void shell_touch_pace_ask(struct shell_touch_pace *pace);
void shell_touch_pace_set(struct shell_touch_pace *pace, const struct shell_touch *touch, int due, int moved, uint64_t now);
int shell_touch_pace_wait(const struct shell_touch_pace *pace, uint64_t now);
int shell_touch_pace_ready(const struct shell_touch_pace *pace, const struct shell_touch *touch, uint64_t now);
int shell_touch_question(struct shell_touch *touch, struct shell_touch_question *question);
uint32_t shell_touch_asking(const struct shell_touch *touch);
uint32_t shell_touch_gliding(const struct shell_touch *touch);
void shell_touch_range(struct shell_touch *touch, double low_x, double high_x, double low_y, double high_y);
void shell_touch_target(struct shell_touch *touch, uint32_t gesture, int kind, double x, double y, double low_x, double high_x,
    double low_y, double high_y, double width, double height);
void shell_touch_snaps(struct shell_touch *touch, uint32_t gesture);
int shell_touch_released(struct shell_touch *touch, uint32_t gesture, double *vx, double *vy);
int shell_touch_inner(struct shell_touch *touch, uint32_t *gesture, double *dx, double *dy);
int shell_touch_pad_told(struct shell_touch *touch, uint32_t *gesture, double *dy);
int shell_touch_pad_turned(struct shell_touch *touch, double *dx, double *dy);
uint32_t shell_touch_ended(struct shell_touch *touch);
void shell_touch_wheel(struct shell_touch *touch, double dx, double dy, float x, float y, uint64_t now);
int shell_touch_wheel_notify(struct shell_touch *touch, float *x, float *y, double *dx, double *dy);
int shell_touch_wheel_engine(struct shell_touch *touch, float *x, float *y, double *dx, double *dy);
void shell_touch_wheel_break(struct shell_touch *touch);

#endif
