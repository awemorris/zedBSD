/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The touch screen of the browser's window (ws081-p006,
 * plan/ws081/design.md section 5).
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

/*
 * A touch pad's two fingers (ws090-p019): a move of the scroll (y as a
 * wheel scrolls, surface pixels) and their lift, which libkeiland's
 * scroller turns into the same flight as a finger's on the screen.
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

/* How many fingers the page is told of at once, and how many events for it wait for the main loop, at most. */
#define SHELL_TOUCH_FINGERS	10U
#define SHELL_TOUCH_PAGES	64U

/* How long the page's answer is waited for after the finger went down, in microseconds. */
#define SHELL_TOUCH_ANSWER_WAIT_US	150000ULL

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
 */
struct shell_touch_finger {
	int used;
	int32_t id;
	uint32_t contact;
	int answered;
	unsigned actions;
	float x;
	float y;
};

/*
 * The fingers and the page's scroll they move.
 *
 * token is the page the scroll belongs to (another page is taken over as a
 * scroll set elsewhere), largest how far it scrolls and height the view's
 * (bounds_* as the scroller last got them).  scroll is where the fingers
 * last put the page (pixels, within the document) and overscroll how far
 * past an end they stretch it (pixels, positive down: the content moved
 * down past the top); changed says the main loop has not taken them.
 *
 * pressed says the scroller holds the touch, moving that it owns the
 * scroll (from a touch until it rests), dragging that the drag scrolls,
 * held that a long press waits for its lift, and caught that the touch
 * caught a glide; followed is how many fingers the gestures follow,
 * base_* the drag's offset when the scroller was last pressed, and
 * repress that the scroll was taken over under a finger and the next tick
 * presses the scroller again.
 *
 * owner says who has the fingers (SHELL_TOUCH_OWNER_*).  uses is whether
 * the page shown has any touch-action (as the main loop last said) and
 * page_uses its value when the first finger went down; down_us is when
 * that was and begin_us when the drag began (microseconds), drag_x and
 * drag_y how far the fingers had moved then.  fingers are the ones the
 * page was told of; last_contact is the one lifted last.  pages are the
 * events for the page not yet taken, oldest first.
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
	struct shell_touch_finger fingers[SHELL_TOUCH_FINGERS];

	/* The events for the page made and not yet taken, oldest first. */
	struct shell_touch_page pages[SHELL_TOUCH_PAGES];
	unsigned page_count;
};

/* The touch screen (touch.c). */
int shell_touch_open(struct shell_touch *touch);
void shell_touch_close(struct shell_touch *touch);
void shell_touch_layout(struct shell_touch *touch, unsigned long token, double scroll, double largest, double height, int pending);
void shell_touch_event(struct shell_touch *touch, const struct shell_touch_event *event);
int shell_touch_tick(struct shell_touch *touch, uint64_t now);
int shell_touch_scroll(struct shell_touch *touch, double *scroll, double *overscroll);
void shell_touch_page_uses(struct shell_touch *touch, int uses);
void shell_touch_answer(struct shell_touch *touch, uint32_t contact, unsigned actions);
unsigned shell_touch_unanswered(const struct shell_touch *touch, uint32_t *contacts, unsigned max);
int shell_touch_take_page(struct shell_touch *touch, struct shell_touch_page *event);
uint64_t shell_touch_clock(void);

#endif
