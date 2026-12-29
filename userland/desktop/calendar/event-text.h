/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What an event takes from a piece of text (event-text.c): the text to
 * keep, its title, and the day and the times written in it.  The functions
 * work on their arguments alone: they read no file, clock or environment
 * and set no locale.
 */

#ifndef CALENDAR_EVENT_TEXT_H
#define CALENDAR_EVENT_TEXT_H

#include "date.h"

#include <stddef.h>

/* The most text an event keeps and is read for a date, with its NUL (kl_text_area's room). */
#define CAL_TEXT_MAX		8192U

/*
 * The day and the times read in a text: whether it has a day and which,
 * whether it has a time, and its start and end (minutes of the day, 0 to
 * 1439, start <= end).
 */
struct cal_text_when {
	int has_date;
	struct cal_date date;
	int has_time;
	int start;
	int end;
};

/* The text (event-text.c). */
size_t cal_text_clean(char *clean, size_t size, const char *text, size_t length, int *cut);
void cal_text_title(char *title, size_t size, const char *clean);
int cal_text_when(const char *clean, const struct cal_date *today, int day_first, struct cal_text_when *when);
int cal_text_day_first(const char *date_format, const char *locale);

#endif
