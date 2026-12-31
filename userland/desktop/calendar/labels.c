/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The names Calendar shows (labels.h), looked up in the translations.
 */

#include "labels.h"

#include <string.h>

/* The days of the week, short, Sunday first. */
static const char *const labels_short[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };

/*
 * Draws a text of the interface.
 */
void
cal_label_draw(
	const struct kl_style *style,
	int x,
	int y,
	const char *text,
	unsigned size,
	int bold,
	kl_color color)
{
	(void)kl_text_draw(style->text, style->canvas, x, y, text, strlen(text), size, bold, color);
}

/*
 * Reports a month's name (1 to 12).
 */
const char *
cal_month_label(
	int month)
{
	return kl_tr(cal_month_name(month));
}

/*
 * Reports a day of the week's name (0 is Sunday).
 */
const char *
cal_weekday_label(
	int weekday)
{
	return kl_tr(cal_weekday_name(weekday));
}

/*
 * Reports a day of the week's short name (0 is Sunday).
 */
const char *
cal_weekday_short(
	int weekday)
{
	if (weekday < 0 || weekday > 6)
		return "";

	return kl_tr(labels_short[weekday]);
}

/*
 * Reports the name of one of the calendars: the four in the user's
 * language, a folder's as it is.
 */
const char *
cal_list_label(
	unsigned list)
{
	if (list >= CAL_LISTS)
		return cal_list_name(list);
	return kl_tr(cal_list_name(list));
}
