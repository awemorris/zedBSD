/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The calendars in the sidebar, their menu and name field (side.c). */

#ifndef CALENDAR_SIDE_H
#define CALENDAR_SIDE_H

#include "calendar.h"

/* The ids of the sidebar's input, among the view's; a row's "…" is CAL_ID_ROW_MORE and on by the calendar's number. */
#define CAL_ID_SIDE		5U
#define CAL_ID_LIST		8U
#define CAL_ID_ADD_LIST		9U
#define CAL_ID_ACCOUNT		21U
#define CAL_ID_ADD_CALENDAR	60U
#define CAL_ID_MENU		61U	/* 0 the window under it, 1 the card, 2 and on its items */
#define CAL_ID_NAME		62U
#define CAL_ID_ASK_DELETE	63U
#define CAL_ID_ROW_MORE		0x300U
#define CAL_ID_ALL		64U	/* the copy of a calendar: 0 its dialogs, 1 the card while it runs, 2 its "Stop" */

/*
 * Draws the calendars of the sidebar in the room under the places, and takes
 * their input.
 */
void cal_side_calendars(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, uint64_t now_us);

/*
 * Draws the sidebar's menu and question over the window of a size, after the
 * rest of the frame, and takes their input.
 */
void cal_side_menu(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, int width, int height, uint64_t now_us);

/*
 * Draws the card of a copy of a whole calendar: its questions over the window,
 * and while it runs a small card at the foot of the panel (width 0: of the
 * window).
 */
void cal_side_all(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *panel, int width, int height);

/*
 * Takes a key no widget took while the menu or the question is over the
 * window (1); 0 when the key is the view's.
 */
int cal_side_key(struct cal_view *view, uint32_t key);

/*
 * Takes a right click or a long press at a point: the menu of the row there
 * opens at the next frame.
 */
void cal_side_context(struct cal_view *view, double x, double y);

/*
 * Readies a calendar of this computer just made: shown, its alerts told and
 * its own color.
 */
void cal_side_made(struct cal_view *view, unsigned list);

/*
 * Clears what was chosen for a calendar of this computer whose folder is gone.
 */
void cal_side_gone(struct cal_view *view, unsigned list);

#endif
