/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The copy of all that is held of an account's calendar into a new calendar
 * of this computer (copy-all.c), by a thread of its own.  The events are
 * written into a hidden folder under the store's root, which takes the new
 * calendar's name once all of them are there; a copy that ends before that
 * leaves no calendar.
 */

#ifndef CALENDAR_COPY_ALL_H
#define CALENDAR_COPY_ALL_H

#include <stddef.h>
#include <stdint.h>

struct ca_calendar;
struct ca_all;

/* How far a copy of a whole calendar is. */
struct ca_all_state {
	size_t done;		/* events looked at */
	size_t count;		/* events to look at */
	size_t left_out;	/* could not be copied */
	size_t lacking;		/* copied without some of their contents */
	int finished;
	int error;		/* 0, ECANCELED when stopped, or why the whole ended */
	char name[256];		/* of the calendar made */
};

int ca_all_start(const char *root, const struct ca_calendar *calendar, void (*notify)(void *context), void *context, struct ca_all **all);	/* calendar stays as it is until ca_all_close */
void ca_all_get(struct ca_all *all, struct ca_all_state *state);
void ca_all_stop(struct ca_all *all);			/* asks; the end is told by notify */
void ca_all_close(struct ca_all *all);			/* stops, waits, frees */
void ca_all_sweep(const char *root, int64_t now);	/* clears what copies ended long ago left */

#endif
