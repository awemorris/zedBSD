/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/* The calendars in the sidebar (side.c). */

#ifndef CALENDAR_SIDE_H
#define CALENDAR_SIDE_H

#include "calendar.h"

/* The ids of the sidebar's input, among the view's. */
#define CAL_ID_SIDE		5U
#define CAL_ID_LIST		8U
#define CAL_ID_ADD_LIST		9U
#define CAL_ID_ACCOUNT		21U

/*
 * Draws the calendars of the sidebar in the room under the places, and takes
 * their input.
 */
void cal_side_calendars(struct cal_view *view, struct kl_ui *ui, const struct kl_style *style, const struct kl_rect *region, uint64_t now_us);

#endif
