/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar's model (model.c): what the view shows of the events and memos
 * the store keeps, as a picture that is never changed once made.  A picture
 * holds every turn of the events over a range of days around what is shown,
 * sorted for each day.
 *
 * A thread of the model reads the files and expands them, so that the window
 * does not wait for them; a change made here (a store call) is shown at once,
 * the next picture taken being made from the store.  The events of accounts,
 * read by whoever gives them, are expanded apart into a part that the days
 * are listed with beside the store's.  Every function but the thread's own
 * work and the making of a part is called from the window thread.
 */

#ifndef CALENDAR_MODEL_H
#define CALENDAR_MODEL_H

#include "date.h"

#include "userland/desktop/calendar/core/alarm.h"
#include "userland/desktop/calendar/core/event.h"

#include <keiland/keiland.h>

#include <stddef.h>
#include <stdint.h>

/* The most calendars, and the most turns a picture holds. */
#define CAL_CALENDARS		192U
#define CAL_TURNS_MAX		50000U

/* Marks of a turn: of a repeating event; of one whose repeats are only partly shown. */
#define CAL_TURN_REPEATS	0x1U
#define CAL_TURN_PARTLY		0x2U

/* Marks of an account's turn: a change of it waits, one could not be made, an invitation not answered. */
#define CAL_TURN_WAITING	0x4U
#define CAL_TURN_REFUSED	0x8U
#define CAL_TURN_ASKED		0x10U

/* The room of a calendar's key: "local/" and the longest name of a folder, or "<account>/<stream>". */
#define CAL_KEY_ROOM		264U

/* A calendar as the sidebar shows it: its key ("local/Work"), name, heading, color and state. */
struct cal_calendar {
	char key[CAL_KEY_ROOM];
	char name[128];
	char heading[321];
	kl_color color;
	int shown;
	int can_write;
	unsigned state;
	int alarm_before;	/* an alert may only be before the start */
	int quiet;		/* no alerts, as the user chose */
	kl_color own;		/* an account's color before the user's */
	unsigned events;	/* an account's: the events held, series counted once */
	char from[9];		/* and the days they are held for, YYYYMMDD; "" no limit */
	char to[9];
};

/*
 * One turn: its title (a memo's words in memo, NULL for an event), its
 * calendar, the number of its event (it stays when the files are read
 * again), the item of it in the store (of this picture), the turn's name,
 * the first and last days it lies on as shown, whether all day, the minute
 * it starts on the first day and ends on the last (1440 for the midnight
 * after), and the moment it starts.  Of an account's turn (calendar
 * CAL_LOCAL_MAX or more), item is the index of its event among those given to
 * cal_part_make, and event is -1.
 */
struct cal_turn {
	const char *title;
	const char *memo;
	unsigned calendar;
	int64_t event;
	long item;
	char name[20];
	struct cal_date first;
	struct cal_date last;
	int all_day;
	int start;
	int end;
	int64_t instant;
	unsigned marks;
};

/* Everything shown. */
struct cal_picture;

/* The days a picture is made for: from, up to but without to, and today. */
struct cal_days {
	struct cal_date from;
	struct cal_date to;
	struct cal_date today;
	unsigned zone;		/* counts the time zones this computer's clock had, so that another one is another set of days */
};

/* An event of an account: its series or event, its calendar (an index into the ones given with it), and WAITING and REFUSED. */
struct cal_joined {
	const struct ce_group *group;
	unsigned calendar;
	unsigned marks;
};

/* The accounts' events over some days; never changed once made but for what cal_model_show, cal_model_color and cal_model_conceal set. */
struct cal_part;

/*
 * Makes a part (any thread; NULL without memory).  Everything is copied, so
 * the calendars, the events and their groups may go away after it.  Of the
 * calendars, those past CAL_CALENDARS less the local ones are left out with
 * their events.
 */
struct cal_part *cal_part_make(const struct cal_days *days, const struct cal_calendar *calendars, size_t calendar_count, const struct cal_joined *events, size_t event_count);
void cal_part_free(struct cal_part *part);

/* Shows a part with the store's events from now on, in place of the one before (freed); the model's.  NULL: none. */
void cal_model_join(struct cal_part *part);

/* Hides a given event of the part from the days, or shows it again. */
void cal_model_conceal(size_t item, int concealed);

/* The days pictures are wanted for now. */
void cal_model_days(struct cal_days *days);

/* Gives a calendar of the part another color. */
void cal_model_color(const char *key, kl_color color);

/* Gives a calendar its own color again, and keeps an account's calendar quiet or not. */
void cal_model_color_own(const char *key);
void cal_model_quiet(const char *key, int quiet);

/*
 * Starts the model's thread on the store's root (the store is open) and asks
 * it to read; notify is called on that thread when there is something new to
 * take.
 */
int cal_model_open(const char *root, void (*notify)(void *context), void *context);
void cal_model_close(void);

/* Asks the thread to read again the files another program changed. */
void cal_model_rescan(void);

/* Reads everything again, as this computer's time zone is another one now (ce_zone_system_again). */
void cal_model_zone(void);

/* The newest picture (NULL without memory); the last one taken stays valid until the next take. */
const struct cal_picture *cal_model_take(void);

/*
 * A day's turns of the calendars shown, in their order: all day, over more
 * days, by their start and title, then the memos.  Returns how many were
 * written; *all is how many the day has.  cal_picture_day_every gives the
 * hidden calendars' too.
 */
size_t cal_picture_day(const struct cal_picture *picture, const struct cal_date *date, struct cal_turn *turns, size_t capacity, size_t *all);
size_t cal_picture_day_every(const struct cal_picture *picture, const struct cal_date *date, struct cal_turn *turns, size_t capacity, size_t *all);

const struct cal_calendar *cal_picture_calendars(const struct cal_picture *picture, size_t *count);
const struct ce_group *cal_picture_group(const struct cal_picture *picture, int64_t event);

/* Tells whether turns were left out for being too many. */
int cal_picture_partial(const struct cal_picture *picture);

/* A day the view shows: the pictures keep a year around what is shown. */
void cal_model_range(const struct cal_date *first, const struct cal_date *last);

/* Shows or hides a calendar. */
void cal_model_show(const char *key, int shown);

/* Makes a new picture from the store now. */
int cal_model_changed(void);

/* Tells whether the store holds what was read from the files. */
int cal_model_loaded(void);

/*
 * The alarms of the kept events whose moment lies after after and up to
 * until, of the calendars not hidden (a bit each), with the item of the
 * store each is of; cal_model_ring_next gives the moment of the first one
 * after until, or INT64_MAX.
 */
int cal_model_rings(int64_t after, int64_t until, uint64_t hidden, int (*each)(void *context, long item, const struct ce_ring *ring), void *context);
int64_t cal_model_ring_next(int64_t until, uint64_t hidden);

/* An event of an account looked at for alarms beside the store's: its group, its calendar's own alarms and the number it is given back with. */
struct cal_alarmed {
	const struct ce_group *group;
	const int *standard;
	size_t standard_count;
	long item;
};

/* The same for those events, the caller's choice of which calendars may remind. */
int cal_model_other_rings(const struct cal_alarmed *events, size_t count, int64_t after, int64_t until, int (*each)(void *context, long item, const struct ce_ring *ring), void *context);
int64_t cal_model_other_ring_next(const struct cal_alarmed *events, size_t count, int64_t until);

#endif
