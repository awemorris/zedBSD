/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the user chose for the calendars, on this machine only: whether a
 * calendar is shown, its color, whether its alarms are silent, and where a
 * new event goes.  Nothing here is sent to a service, and the table of an
 * account may be built again without losing any of it.
 *
 * A calendar is named by "<account id>/<stream>", a local one by
 * "local/<name>".  The file keeps every member it does not know, so that a
 * later version's choices survive an earlier one.
 */

#ifndef CALENDAR_CHOICES_H
#define CALENDAR_CHOICES_H

#include <stdint.h>

/* What the user chose for the calendars: ~/.config/keiland/calendar.json. */
struct cal_choices;	/* the window thread's */

/* path NULL: the user's file. An unreadable file gives an empty state; ENOMEM, or ENAMETOOLONG. */
int cal_choices_open(const char *path, struct cal_choices **choices);
void cal_choices_close(struct cal_choices *choices);

int cal_choices_shown(const struct cal_choices *choices, const char *key, int otherwise);
int cal_choices_color(const struct cal_choices *choices, const char *key, uint32_t *color);	/* 1: chosen, 0xRRGGBB */
int cal_choices_quiet(const struct cal_choices *choices, const char *key);			/* 1: no alarms */
const char *cal_choices_first(const struct cal_choices *choices);				/* where a new event goes; NULL: not chosen */

/* Each changes the state at once and writes the file; an error is of the writing. */
int cal_choices_show(struct cal_choices *choices, const char *key, int shown);
int cal_choices_set_color(struct cal_choices *choices, const char *key, const uint32_t *color);	/* NULL: the calendar's own again */
int cal_choices_set_quiet(struct cal_choices *choices, const char *key, int quiet);
int cal_choices_set_first(struct cal_choices *choices, const char *key);
int cal_choices_rename(struct cal_choices *choices, const char *from, const char *to);	/* the whole entry, and "first" */
int cal_choices_forget(struct cal_choices *choices, const char *key);			/* a removed calendar's entry, and "first" if it is that */

/* The folders there were seen once (also 1 when the file cannot be read or is a later version's), and keeping that. */
int cal_choices_looked(const struct cal_choices *choices);
int cal_choices_set_looked(struct cal_choices *choices);

/* Reads the file again if another program wrote it; 1: something changed. */
int cal_choices_refresh(struct cal_choices *choices);

#endif
