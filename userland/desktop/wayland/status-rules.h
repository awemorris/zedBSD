/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the system indicator's popup: how large it is and where it
 * stands, where its panes are and how far they scroll, where its tiles and
 * slider knobs go, what a press that moved became, and the order of the
 * keyboard's focus.  Nothing here draws, keeps state or touches the
 * compositor, so a host test can run every rule.
 *
 * All lengths are in units of the plane.  The popup has a fixed width, less
 * on a small output; narrower than KWL_STATUS_NARROW, it stacks the panes of
 * a page with two and scrolls them as one.
 *
 * The arguments are the caller's own (the popup's frame): none is checked
 * for NULL.  The sums stay far inside 32 bits for outputs of the sizes a
 * screen has (up to 65535).
 */

#ifndef KWL_STATUS_RULES_H
#define KWL_STATUS_RULES_H

#include <stdint.h>

/* The popup's measures, in units of the plane. */
#define KWL_STATUS_WIDTH		600
#define KWL_STATUS_NARROW		480
#define KWL_STATUS_MARGIN		8
#define KWL_STATUS_DROP			6
#define KWL_STATUS_PADDING		16
#define KWL_STATUS_RADIUS		20
#define KWL_STATUS_CARD_RADIUS		14
#define KWL_STATUS_MARK_HEIGHT		30
#define KWL_STATUS_MARK_GAP		8
#define KWL_STATUS_HEAD_HEIGHT		38
#define KWL_STATUS_HEAD_GAP		8
#define KWL_STATUS_FOOT_HEIGHT		34
#define KWL_STATUS_FOOT_GAP		16
#define KWL_STATUS_TOP_BODY		210
#define KWL_STATUS_PAGE_BODY		214
#define KWL_STATUS_LEAST_BODY		60
#define KWL_STATUS_SIDE_WIDTH		236
#define KWL_STATUS_PANE_GAP		12
#define KWL_STATUS_PANE_INSET		6
#define KWL_STATUS_TILE_GAP		10
#define KWL_STATUS_TILE_HEIGHT		106
#define KWL_STATUS_SLIDER_HEIGHT	94
#define KWL_STATUS_ROW			36
#define KWL_STATUS_HEADING		28
#define KWL_STATUS_KNOB			28
#define KWL_STATUS_DRAG_START		10
#define KWL_STATUS_SWIPE		60
#define KWL_STATUS_PAD_IDLE_MS		200U

/* How a page's panes stand: one, a narrow left one and the rest, or two halves. */
enum kwl_status_split {
	KWL_STATUS_ONE,
	KWL_STATUS_SIDE,
	KWL_STATUS_HALF
};

/* What a press that moved became. */
enum kwl_status_drag {
	KWL_STATUS_DRAG_PRESS,
	KWL_STATUS_DRAG_SCROLL,
	KWL_STATUS_DRAG_SWIPE
};

/* A rectangle on the plane. */
struct kwl_status_rect {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
};

/* What the popup's place is worked out from: the output, the bar's bottom and the edge it lines up with, and the page's panes. */
struct kwl_status_shape {
	struct kwl_status_rect output;
	int32_t top;
	int32_t right;
	unsigned top_page;
	unsigned mark;
	unsigned split;
	unsigned cards;
	int32_t heights[2];
};

/*
 * Where everything stands.  mark, head and foot have no height when the
 * page has none.  panes are the cards before any scrolling; of a stacked
 * page both move with the first scroll and may reach past view.
 */
struct kwl_status_frame {
	struct kwl_status_rect box;
	struct kwl_status_rect mark;
	struct kwl_status_rect head;
	struct kwl_status_rect view;
	struct kwl_status_rect foot;
	struct kwl_status_rect panes[2];
	unsigned pane_count;
	unsigned stacked;
	unsigned inset;
	int32_t limits[2];
};

/* Where a pane's contents are drawn: their scrolled origin and width, and the part of them that is seen. */
struct kwl_status_area {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t top;
	int32_t height;
};

/* A touch pad's sideways way across the popup; all zero to begin with. */
struct kwl_status_pad {
	int32_t across;
	uint64_t last_ms;
	unsigned spent;
};

/* The popup's width on an output: KWL_STATUS_WIDTH, or the output's less both margins, never less than 1. */
int32_t kwl_status_width(int32_t output_width);

/*
 * The width of a pane's contents in a popup of width: split as split says
 * (the whole inside width below KWL_STATUS_NARROW), less the card's inset on
 * both sides when cards, never less than 1.
 */
int32_t kwl_status_contents_width(int32_t width, unsigned split, unsigned cards, unsigned pane);

/*
 * Lays the popup out for a page of the shape's heights: under the bar, its
 * right edge at shape->right kept on the output.  The view gives way on a
 * low output, down to KWL_STATUS_LEAST_BODY; below KWL_STATUS_NARROW it is
 * as tall as the contents, and two panes are stacked.
 */
void kwl_status_place(struct kwl_status_frame *frame, const struct kwl_status_shape *shape);

/*
 * Where a pane's contents are drawn once scrolled by scroll[] (a stacked
 * page scrolls by scroll[0]), and the part of them that is seen.
 */
void kwl_status_area_of(const struct kwl_status_frame *frame, const int32_t *scroll, unsigned pane, struct kwl_status_area *area);

/* Keeps a scroll within 0 and limit (a negative limit is 0). */
int32_t kwl_status_scroll_clamp(int32_t value, int32_t limit);

/*
 * The scroll nearest to scroll that shows the contents' y to y + height in a
 * window of seen (the top of it when it is taller than seen), within limit.
 */
int32_t kwl_status_scroll_reveal(int32_t scroll, int32_t limit, int32_t seen, int32_t y, int32_t height);

/* How many of count tiles stand side by side in width: up to 4, 2 on a narrow one, 0 for no tile. */
unsigned kwl_status_tiles_across(int32_t width, unsigned count);

/* The height of count tiles in width, the gaps between the rows included. */
int32_t kwl_status_tiles_height(int32_t width, unsigned count);

/* The place of tile index of count from the tiles' origin; all zero for an index past the last. */
void kwl_status_tile_place(int32_t width, unsigned count, unsigned index, struct kwl_status_rect *rect);

/* The value 0 to 100 of a slider's track at x (in the track's coordinates), the knob's middle staying inside the track. */
unsigned kwl_status_slider_value(const struct kwl_status_rect *track, int32_t x);

/* The left edge of the knob of a slider at value (at most 100). */
int32_t kwl_status_slider_knob(const struct kwl_status_rect *track, unsigned value);

/* What a press that moved by dx and dy is now: still a press, a scroll or a swipe. */
enum kwl_status_drag kwl_status_drag_kind(int32_t dx, int32_t dy);

/* The page a swipe of dx takes: 1 the next (leftwards), -1 the one before or back, 0 none. */
int kwl_status_swipe_step(int32_t dx);

/*
 * Adds a touch pad's sideways move (24.8 fixed point) at now_ms.  Returns 1
 * or -1 once a gesture has moved far enough, else 0; KWL_STATUS_PAD_IDLE_MS
 * of rest starts the next gesture.
 */
int kwl_status_pad_step(struct kwl_status_pad *pad, int32_t horizontal_fixed, uint64_t now_ms);

/*
 * The place the keyboard's focus goes to from focus (0 none, 1 to count),
 * forward or back, going round at the ends; 0 when there is none.
 */
unsigned kwl_status_focus_step(unsigned count, unsigned focus, unsigned back);

#endif
