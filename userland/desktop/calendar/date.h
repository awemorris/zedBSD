/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's days (date.c): the day, the Gregorian months, the day of the
 * week, and moving by months and days.  It takes nothing of the window or
 * the drawing, so that the reader of dates in text uses it alone.
 */

#ifndef CALENDAR_DATE_H
#define CALENDAR_DATE_H

/* A day: the year, the month (1 to 12) and the day of the month. */
struct cal_date {
	int year;
	int month;
	int day;
};

/* The days (date.c). */
int cal_days_in_month(int year, int month);
int cal_weekday(const struct cal_date *date);
void cal_add_months(struct cal_date *date, int months);
void cal_add_days(struct cal_date *date, int days);
int cal_same_day(const struct cal_date *a, const struct cal_date *b);
int cal_month_index(const struct cal_date *first, const struct cal_date *date);
const char *cal_month_name(int month);
const char *cal_weekday_name(int weekday);

#endif
