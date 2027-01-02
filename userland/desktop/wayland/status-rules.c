/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of the system indicator's popup (see status-rules.h): its place
 * and panes, the scrolling, the tiles, the sliders, the drags and the focus.
 * No state is kept here and nothing is drawn.
 */

#include "status-rules.h"

#include <stddef.h>
#include <string.h>

/* The most tiles that stand side by side. */
#define STATUS_TILES_MOST	4U

/* The value of a slider at its full end. */
#define STATUS_SLIDER_MOST	100

/* One unit of the plane in a touch pad's 24.8 fixed point. */
#define STATUS_FIXED_ONE	256

static int32_t status_pane_width(int32_t width, unsigned split, unsigned pane);
static int32_t status_stacked_height(const struct kwl_status_shape *shape, unsigned pane_count, int32_t inset);
static void status_place_panes(struct kwl_status_frame *frame, const struct kwl_status_shape *shape);

/*
 * Tells the popup's width on an output.
 */
int32_t
kwl_status_width(
	int32_t output_width)
{
	int32_t width;

	/* Takes the output's width less a margin on each side. */
	width = output_width - 2 * KWL_STATUS_MARGIN;

	/* Keeps it as designed at the most. */
	if (width > KWL_STATUS_WIDTH)
		width = KWL_STATUS_WIDTH;

	/* Keeps it a width on the narrowest output. */
	if (width < 1)
		width = 1;

	/* Reports the popup's width. */
	return width;
}

/*
 * Tells the width of a pane's contents.
 */
int32_t
kwl_status_contents_width(
	int32_t width,
	unsigned split,
	unsigned cards,
	unsigned pane)
{
	int32_t contents;

	/* Takes the pane's width. */
	contents = status_pane_width(width, split, pane);

	/* Takes the card's inset off on both sides. */
	if (cards != 0U)
		contents -= 2 * KWL_STATUS_PANE_INSET;

	/* Keeps it a width. */
	if (contents < 1)
		contents = 1;

	/* Reports the contents' width. */
	return contents;
}

/*
 * Lays the popup out.
 */
void
kwl_status_place(
	struct kwl_status_frame *frame,
	const struct kwl_status_shape *shape)
{
	int32_t width;
	int32_t edge;
	int32_t right;
	int32_t x;
	int32_t y;
	int32_t inner;
	int32_t body;
	int32_t contents;
	int32_t below;
	int32_t room;

	/* Starts with nothing placed, so a part the page lacks has no size. */
	memset(frame, 0, sizeof(*frame));

	/* How the panes stand: two of them are stacked on a narrow popup. */
	width = kwl_status_width(shape->output.width);
	frame->pane_count = 1U;
	if (shape->split != KWL_STATUS_ONE)
		frame->pane_count = 2U;

	/* Only two panes are ever stacked. */
	if (frame->pane_count == 2U && width < KWL_STATUS_NARROW)
		frame->stacked = 1U;

	/* A card is inset from its pane. */
	if (shape->cards != 0U)
		frame->inset = KWL_STATUS_PANE_INSET;

	/* The right edge lines up with the caller's, within the output's margin. */
	edge = shape->output.x + shape->output.width - KWL_STATUS_MARGIN;
	right = shape->right;
	if (right > edge) {
		right = edge;
	} else if (right <= 0) {
		right = edge;
	}

	/* The left edge keeps the margin too, and the popup hangs below the bar. */
	frame->box.x = right - width;
	if (frame->box.x < shape->output.x + KWL_STATUS_MARGIN)
		frame->box.x = shape->output.x + KWL_STATUS_MARGIN;
	frame->box.y = shape->top + KWL_STATUS_DROP;
	frame->box.width = width;

	/* The parts stand inside the padding, one below the other. */
	x = frame->box.x + KWL_STATUS_PADDING;
	y = frame->box.y + KWL_STATUS_PADDING;
	inner = width - 2 * KWL_STATUS_PADDING;

	/* The recording mark comes first, while there is one. */
	if (shape->mark != 0U) {
		frame->mark.x = x;
		frame->mark.y = y;
		frame->mark.width = inner;
		frame->mark.height = KWL_STATUS_MARK_HEIGHT;
		y += KWL_STATUS_MARK_HEIGHT + KWL_STATUS_MARK_GAP;
	}

	/* A lower page has its head; a top page has its foot below the view. */
	body = KWL_STATUS_TOP_BODY;
	below = KWL_STATUS_FOOT_GAP + KWL_STATUS_FOOT_HEIGHT + KWL_STATUS_PADDING;
	if (shape->top_page == 0U) {
		frame->head.x = x;
		frame->head.y = y;
		frame->head.width = inner;
		frame->head.height = KWL_STATUS_HEAD_HEIGHT;
		y += KWL_STATUS_HEAD_HEIGHT + KWL_STATUS_HEAD_GAP;
		body = KWL_STATUS_PAGE_BODY;
		below = KWL_STATUS_PADDING;
	}

	/* A narrow popup grows with its contents. */
	if (width < KWL_STATUS_NARROW) {
		contents = status_stacked_height(shape, frame->pane_count, (int32_t)frame->inset);
		if (contents > body)
			body = contents;
	}

	/* A low output takes the height from the view alone. */
	room = shape->output.y + shape->output.height - KWL_STATUS_MARGIN - y - below;
	if (body > room)
		body = room;
	if (body < KWL_STATUS_LEAST_BODY)
		body = KWL_STATUS_LEAST_BODY;

	/* The view the panes are seen through. */
	frame->view.x = x;
	frame->view.y = y;
	frame->view.width = inner;
	frame->view.height = body;
	y += body;

	/* The foot of a top page. */
	if (shape->top_page != 0U) {
		y += KWL_STATUS_FOOT_GAP;
		frame->foot.x = x;
		frame->foot.y = y;
		frame->foot.width = inner;
		frame->foot.height = KWL_STATUS_FOOT_HEIGHT;
		y += KWL_STATUS_FOOT_HEIGHT;
	}

	/* The box ends after its padding. */
	frame->box.height = y + KWL_STATUS_PADDING - frame->box.y;

	/* The panes in the view, and how far each scrolls. */
	status_place_panes(frame, shape);
}

/*
 * Tells where a pane's contents are drawn and which part of them is seen.
 */
void
kwl_status_area_of(
	const struct kwl_status_frame *frame,
	const int32_t *scroll,
	unsigned pane,
	struct kwl_status_area *area)
{
	const struct kwl_status_rect *card;
	int32_t inset;
	int32_t moved;
	int32_t shifted;
	int32_t top;
	int32_t bottom;
	int32_t view_bottom;

	/* The pane's card and its inset. */
	card = &frame->panes[pane];
	inset = (int32_t)frame->inset;

	/* A stacked page's cards move with the first scroll; others stay and only their contents move. */
	if (frame->stacked != 0U) {
		moved = scroll[0];
		shifted = card->y - moved;
	} else {
		moved = scroll[pane];
		shifted = card->y;
	}

	/* The contents' origin, scrolled. */
	area->x = card->x + inset;
	area->y = card->y + inset - moved;
	area->width = card->width - 2 * inset;

	/* The seen part is the card's inside, cut to the view. */
	top = shifted + inset;
	bottom = shifted + card->height - inset;
	if (top < frame->view.y)
		top = frame->view.y;

	/* The bottom is cut by the view's. */
	view_bottom = frame->view.y + frame->view.height;
	if (bottom > view_bottom)
		bottom = view_bottom;

	/* A card out of the view shows nothing. */
	area->top = top;
	area->height = bottom - top;
	if (area->height < 0)
		area->height = 0;
}

/*
 * Keeps a scroll within 0 and its limit.
 */
int32_t
kwl_status_scroll_clamp(
	int32_t value,
	int32_t limit)
{
	/* Nothing scrolls before the start, nor with no room to scroll. */
	if (value < 0)
		return 0;
	if (limit < 0)
		return 0;

	/* Stops at the end. */
	if (value > limit)
		return limit;

	/* Reports a scroll already within. */
	return value;
}

/*
 * Tells the nearest scroll that shows a place of the contents.
 */
int32_t
kwl_status_scroll_reveal(
	int32_t scroll,
	int32_t limit,
	int32_t seen,
	int32_t y,
	int32_t height)
{
	int32_t next;
	int32_t clamped;

	/* Moves to the place's top when it does not fit or is above, else just far enough to show its bottom. */
	next = scroll;
	if (height > seen) {
		next = y;
	} else if (y < scroll) {
		next = y;
	} else if (y + height > scroll + seen) {
		next = y + height - seen;
	}

	/* Keeps it within the scroll's range. */
	clamped = kwl_status_scroll_clamp(next, limit);

	/* Reports the scroll. */
	return clamped;
}

/*
 * Tells how many tiles stand side by side.
 */
unsigned
kwl_status_tiles_across(
	int32_t width,
	unsigned count)
{
	/* No tile takes no column. */
	if (count == 0U)
		return 0U;

	/* The contents of a popup that is not narrow hold up to four. */
	if (width >= KWL_STATUS_NARROW - 2 * KWL_STATUS_PADDING) {
		if (count > STATUS_TILES_MOST)
			return STATUS_TILES_MOST;

		/* All of them in one row. */
		return count;
	}

	/* A narrow one holds two, or the only one. */
	if (count == 1U)
		return 1U;

	/* Reports two columns. */
	return 2U;
}

/*
 * Tells the height of the tiles.
 */
int32_t
kwl_status_tiles_height(
	int32_t width,
	unsigned count)
{
	unsigned across;
	int32_t rows;

	/* No tile has no height. */
	across = kwl_status_tiles_across(width, count);
	if (across == 0U)
		return 0;

	/* The rows the tiles need, the last maybe part filled. */
	rows = (int32_t)((count + across - 1U) / across);

	/* Reports the rows and the gaps between them. */
	return rows * KWL_STATUS_TILE_HEIGHT + (rows - 1) * KWL_STATUS_TILE_GAP;
}

/*
 * Places one tile.
 */
void
kwl_status_tile_place(
	int32_t width,
	unsigned count,
	unsigned index,
	struct kwl_status_rect *rect)
{
	unsigned across;
	unsigned column;
	unsigned row;
	int32_t tile;

	/* A tile past the last has no place. */
	memset(rect, 0, sizeof(*rect));
	if (index >= count)
		return;

	/* The column and row, and the width of a column between the gaps. */
	across = kwl_status_tiles_across(width, count);
	column = index % across;
	row = index / across;
	tile = (width - (int32_t)(across - 1U) * KWL_STATUS_TILE_GAP) / (int32_t)across;

	/* Places it in the grid. */
	rect->x = (int32_t)column * (tile + KWL_STATUS_TILE_GAP);
	rect->y = (int32_t)row * (KWL_STATUS_TILE_HEIGHT + KWL_STATUS_TILE_GAP);
	rect->width = tile;
	rect->height = KWL_STATUS_TILE_HEIGHT;

	/* The last column also takes what the division left. */
	if (column == across - 1U)
		rect->width = width - rect->x;
}

/*
 * Tells the value of a slider at a point.
 */
unsigned
kwl_status_slider_value(
	const struct kwl_status_rect *track,
	int32_t x)
{
	int32_t value;

	/* A track no wider than its knob has no way to move. */
	if (track->width <= KWL_STATUS_KNOB)
		return 0U;

	/* The knob's middle goes from half a knob in to half a knob short of the end. */
	value = (x - track->x - KWL_STATUS_KNOB / 2) * STATUS_SLIDER_MOST / (track->width - KWL_STATUS_KNOB);
	if (value < 0)
		value = 0;
	if (value > STATUS_SLIDER_MOST)
		value = STATUS_SLIDER_MOST;

	/* Reports the value. */
	return (unsigned)value;
}

/*
 * Tells where the knob of a slider at a value stands.
 */
int32_t
kwl_status_slider_knob(
	const struct kwl_status_rect *track,
	unsigned value)
{
	int32_t share;

	/* A value past the full end is the full end. */
	share = STATUS_SLIDER_MOST;
	if (value < (unsigned)STATUS_SLIDER_MOST)
		share = (int32_t)value;

	/* Reports the knob's left edge along its way. */
	return track->x + (track->width - KWL_STATUS_KNOB) * share / STATUS_SLIDER_MOST;
}

/*
 * Tells what a moved press has become.
 */
enum kwl_status_drag
kwl_status_drag_kind(
	int32_t dx,
	int32_t dy)
{
	int32_t across;
	int32_t down;

	/* How far it went each way, either direction. */
	across = dx;
	if (across < 0)
		across = -across;
	down = dy;
	if (down < 0)
		down = -down;

	/* A small move is still a press. */
	if (across < KWL_STATUS_DRAG_START && down < KWL_STATUS_DRAG_START)
		return KWL_STATUS_DRAG_PRESS;

	/* More sideways than down turns the page. */
	if (across > down)
		return KWL_STATUS_DRAG_SWIPE;

	/* Reports a scroll, an even slant included. */
	return KWL_STATUS_DRAG_SCROLL;
}

/*
 * Tells the page a swipe goes to.
 */
int
kwl_status_swipe_step(
	int32_t dx)
{
	/* A long enough swipe to the left goes on. */
	if (dx <= -KWL_STATUS_SWIPE)
		return 1;

	/* One to the right goes back. */
	if (dx >= KWL_STATUS_SWIPE)
		return -1;

	/* Reports a swipe too short to count. */
	return 0;
}

/*
 * Gathers a touch pad's sideways move into one page step a gesture.
 */
int
kwl_status_pad_step(
	struct kwl_status_pad *pad,
	int32_t horizontal_fixed,
	uint64_t now_ms)
{
	int64_t sum;

	/* A rest ends the gesture, and what it gathered. */
	if (now_ms - pad->last_ms >= KWL_STATUS_PAD_IDLE_MS) {
		pad->across = 0;
		pad->spent = 0U;
	}
	pad->last_ms = now_ms;

	/* A gesture turns one page only. */
	if (pad->spent != 0U)
		return 0;

	/* Adds the move, held within 32 bits. */
	sum = (int64_t)pad->across + horizontal_fixed;
	if (sum > INT32_MAX)
		sum = INT32_MAX;
	if (sum < INT32_MIN)
		sum = INT32_MIN;
	pad->across = (int32_t)sum;

	/* Far enough to one side turns the page that way. */
	if (pad->across >= KWL_STATUS_SWIPE * STATUS_FIXED_ONE) {
		pad->spent = 1U;
		return 1;
	}
	if (pad->across <= -KWL_STATUS_SWIPE * STATUS_FIXED_ONE) {
		pad->spent = 1U;
		return -1;
	}

	/* Reports a gesture not far enough yet. */
	return 0;
}

/*
 * Moves the keyboard's focus one place.
 */
unsigned
kwl_status_focus_step(
	unsigned count,
	unsigned focus,
	unsigned back)
{
	/* Nothing takes the focus. */
	if (count == 0U)
		return 0U;

	/* A place that has gone is no focus. */
	if (focus > count)
		focus = 0U;

	/* Backwards from none or the first goes to the last. */
	if (back != 0U) {
		if (focus <= 1U)
			return count;

		/* The place before. */
		return focus - 1U;
	}

	/* Forwards from the last goes to the first. */
	if (focus == count)
		return 1U;

	/* Reports the next place. */
	return focus + 1U;
}

/* The width of a pane (its card) in a popup of width: the inside one, or its share of two side by side. */
static int32_t
status_pane_width(
	int32_t width,
	unsigned split,
	unsigned pane)
{
	int32_t inner;
	int32_t left;

	/* A single pane, and each of stacked ones, takes the whole inside. */
	inner = width - 2 * KWL_STATUS_PADDING;
	if (split == KWL_STATUS_ONE)
		return inner;
	if (width < KWL_STATUS_NARROW)
		return inner;

	/* The left one of two is narrow, or half of what the gap leaves. */
	left = KWL_STATUS_SIDE_WIDTH;
	if (split == KWL_STATUS_HALF)
		left = (inner - KWL_STATUS_PANE_GAP) / 2;
	if (pane == 0U)
		return left;

	/* Reports the right one's: the rest. */
	return inner - left - KWL_STATUS_PANE_GAP;
}

/* The height of the panes' cards one above the other (one pane: its card's). */
static int32_t
status_stacked_height(
	const struct kwl_status_shape *shape,
	unsigned pane_count,
	int32_t inset)
{
	int32_t height;

	/* The first card. */
	height = shape->heights[0] + 2 * inset;

	/* The second below it, after the gap. */
	if (pane_count == 2U)
		height += KWL_STATUS_PANE_GAP + shape->heights[1] + 2 * inset;

	/* Reports the whole height. */
	return height;
}

/* Places the panes in the frame's view and works out how far each scrolls. */
static void
status_place_panes(
	struct kwl_status_frame *frame,
	const struct kwl_status_shape *shape)
{
	struct kwl_status_rect *card;
	unsigned pane;
	int32_t inset;
	int32_t x;
	int32_t whole;

	/* Stacked cards are each as tall as their contents and scroll as one. */
	inset = (int32_t)frame->inset;
	if (frame->stacked != 0U) {
		frame->panes[0] = frame->view;
		frame->panes[0].height = shape->heights[0] + 2 * inset;
		frame->panes[1] = frame->view;
		frame->panes[1].y = frame->panes[0].y + frame->panes[0].height + KWL_STATUS_PANE_GAP;
		frame->panes[1].height = shape->heights[1] + 2 * inset;

		/* The first scroll goes as far as both cards reach below the view. */
		whole = status_stacked_height(shape, frame->pane_count, inset);
		if (whole > frame->view.height)
			frame->limits[0] = whole - frame->view.height;

		/* Stacked cards are placed. */
		return;
	}

	/* Cards side by side fill the view's height, and each scrolls by itself. */
	x = frame->view.x;
	for (pane = 0U; pane < frame->pane_count; pane++) {
		card = &frame->panes[pane];
		card->x = x;
		card->y = frame->view.y;
		card->width = status_pane_width(frame->box.width, shape->split, pane);
		card->height = frame->view.height;
		x += card->width + KWL_STATUS_PANE_GAP;

		/* Contents taller than the card scroll by the difference. */
		whole = shape->heights[pane] + 2 * inset;
		if (whole > card->height)
			frame->limits[pane] = whole - card->height;
	}
}
