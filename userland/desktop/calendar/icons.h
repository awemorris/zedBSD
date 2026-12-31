/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line pictures of the kinds of event: a briefcase (Work), a heart
 * (Personal), an open book (Study) and two people (Family), in the stroke
 * of the desktop's other line icons and in their calendar's color.
 */

#ifndef CALENDAR_ICONS_H
#define CALENDAR_ICONS_H

#include "calendar.h"

/*
 * Reports the color a kind's picture is drawn in for its calendar's color:
 * the color itself, deeper when it would be too pale on a light card.
 */
kl_color cal_kind_icon_color(kl_color color);

/*
 * Draws the picture of the kind of a calendar in a square box of a size at
 * (x, y).
 */
void cal_kind_icon_draw(struct kl_canvas *canvas, enum cal_list list, float x, float y, float size, kl_color color);

#endif
