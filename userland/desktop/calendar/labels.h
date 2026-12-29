/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names Calendar shows (labels.c) in the language of the user: the
 * months, the days of the week, the calendars, and the drawing of a text.
 * The logs and the folders keep the English names (date.c, store.c).
 */

#ifndef CALENDAR_LABELS_H
#define CALENDAR_LABELS_H

#include "calendar.h"

void cal_label_draw(const struct kl_style *style, int x, int y, const char *text, unsigned size, int bold, kl_color color);
const char *cal_month_label(int month);
const char *cal_weekday_label(int weekday);
const char *cal_weekday_short(int weekday);
const char *cal_list_label(enum cal_list list);

#endif
