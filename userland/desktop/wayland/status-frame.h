/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The view of the system indicator's popup, shared by the frame's three parts.
 * Private to them.
 *
 * status-panel.c holds the view, opens and closes the popup, lays it out and
 * takes the button's presses, drags and releases.
 * status-input.c takes the wheel, a touch pad and the keys, and has what
 * scrolls the panes, turns the pages and moves the keyboard's focus.
 * status-frame.c draws the popup and only reads the view.
 *
 * The view is written by status-panel.c and status-input.c alone.
 */

#ifndef KWL_STATUS_FRAME_H
#define KWL_STATUS_FRAME_H

#include "status-page.h"

/* In a head: the gap after back to the title, and before a control; around a word's letters. */
#define KWL_STATUS_HEAD_TITLE_GAP	12
#define KWL_STATUS_HEAD_CONTROL_GAP	12
#define KWL_STATUS_WORD_PADDING		12

/* The most places of the head and the foot: the battery, the three titles and Settings, or the head's four. */
#define KWL_STATUS_PLACES		5U

/* What a place that takes a press is: a pane's item, or one of the head's or the foot's. */
enum kwl_status_place_kind {
	KWL_STATUS_PLACE_ITEM,
	KWL_STATUS_PLACE_TAB,
	KWL_STATUS_PLACE_BATTERY,
	KWL_STATUS_PLACE_SETTINGS,
	KWL_STATUS_PLACE_BACK,
	KWL_STATUS_PLACE_HEAD,
	KWL_STATUS_PLACE_HEAD_SLIDER
};

/*
 * One place that takes a press, on the plane: its kind, the name the log
 * gives it, and for a pane's item its pane, what it does and to which thing
 * (a foot's title has its page as index).  A press and its release are on
 * the same place when all of these agree.
 */
struct kwl_status_place {
	enum kwl_status_place_kind kind;
	unsigned pane;
	unsigned action;
	unsigned index;
	const char *name;
	struct kwl_status_rect rect;
};

/*
 * A press held on the popup: whether one is, whether it is a slider being
 * dragged, whether it is on a place, that place and the pane's item as it was
 * pressed (which the slider's page follows), where it began, what its moves
 * made of it, and whether it is on a pane, which one (a stacked page's is the
 * first) and that pane's scroll when it began.
 */
struct kwl_status_press {
	unsigned active;
	unsigned sliding;
	unsigned on_place;
	struct kwl_status_place place;
	struct kwl_status_item item;
	int32_t x;
	int32_t y;
	enum kwl_status_drag drag;
	unsigned scrolls;
	unsigned pane;
	int32_t scroll;
};

/*
 * The popup's view: whether it is open, on which output's bar, the page
 * shown, the top page the back button leads to, how far the panes are
 * scrolled, where everything stands, the panes' places as their page listed
 * them, the head's and the foot's places, the head's control as it was laid
 * out, the foot's gap between its titles, the press held, the part of a unit
 * a touch pad has still to scroll in each pane, its sideways way, the
 * keyboard's focus (while focused, its ring is drawn), a key of the places
 * last logged, and the pill's place on each output's bar (its left, its
 * bar's top, its width, and the right edge the popup lines up with, the clock
 * pill's), filled as the bars draw it.  The places are laid out before each
 * drawing and each press, never while a press is held, so that a slider does
 * not move under the pointer.  Only the event loop's thread touches it.
 */
struct kwl_status_view {
	unsigned open;
	unsigned output;
	enum kwl_status_page page;
	enum kwl_status_page from;
	int32_t scroll[2];
	struct kwl_status_frame frame;
	struct kwl_status_list lists[2];
	struct kwl_status_place places[KWL_STATUS_PLACES];
	unsigned place_count;
	struct kwl_status_head head;
	int32_t tab_gap;
	struct kwl_status_press press;
	int32_t rest[2];
	struct kwl_status_pad pad;
	unsigned focused;
	struct kwl_status_place focus;
	unsigned layout_key;
	struct kwl_plane_places islands;
	int32_t island_width[KWL_PLANE_SLOTS];
	int32_t island_right[KWL_PLANE_SLOTS];
};

/* status-panel.c: a page's functions as it shows now (the second page is the notifications alone without cloud storage). */
const struct kwl_status_page_ops *kwl_status_panel_page_ops(struct kwl_server *server, enum kwl_status_page page);

/* status-panel.c: the one view of the popup. */
extern struct kwl_status_view kwl_status_panel_view;

/* status-panel.c: what the ways in ask of the frame. */
void kwl_status_layout(struct kwl_server *server);
int kwl_status_place_at(int32_t x, int32_t y, struct kwl_status_place *place, struct kwl_status_item *item);
void kwl_status_move(struct kwl_server *server, enum kwl_status_page page, const char *via);
void kwl_status_close(struct kwl_server *server, const char *via);
int kwl_status_place_usable(struct kwl_server *server, const struct kwl_status_place *place);
void kwl_status_item_place(const struct kwl_status_area *area, const struct kwl_status_item *item, struct kwl_status_rect *rect);
void kwl_status_fill_place(struct kwl_status_place *place, unsigned pane, const struct kwl_status_item *listed, const struct kwl_status_rect *rect);
int kwl_status_same_place(const struct kwl_status_place *first, const struct kwl_status_place *second);
void kwl_status_act(struct kwl_server *server, const struct kwl_status_place *place, const struct kwl_status_item *item, int32_t x);
int kwl_status_pane_on(int32_t x, int32_t y, unsigned *pane);

/* status-input.c: what the frame asks of the ways in. */
void kwl_status_scroll_to(struct kwl_server *server, unsigned pane, int32_t value);
void kwl_status_go_step(struct kwl_server *server, int step, const char *via);
unsigned kwl_status_focus_number(void);

/* status-frame.c: draws the open popup as its view lays it out. */
void kwl_status_frame_draw(struct kwl_server *server, struct kwl_list *command, const struct kwl_status_view *view);

#endif
