/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One element of Google Calendar's events or calendar list as a record of
 * Calendar's table (google-event.c).  Neither the network, the table nor the
 * clock is used here.
 */

#ifndef CALENDARSYNC_GOOGLE_EVENT_H
#define CALENDARSYNC_GOOGLE_EVENT_H

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/mediastorage/json.h"

/* What one element of a page is, before it is read.  The texts are the JSON's. */
struct gc_head {
	const char *id;
	const char *master;	/* the id of its series; NULL: it is no turn */
	int removed;		/* the service has it no more; nothing else is told */
	int series;		/* it is the master of a series */
};

/* Where an element lies. */
struct gc_where {
	const char *stream;
	const char *zone;			/* the calendar's, or NULL */
	const struct ce_when *series_start;	/* of the master, for a turn; NULL: not known */
};

int gc_event_head(struct mj_value *json, struct gc_head *head);					/* EINVAL: no id that can be used */
int gc_event_read(struct mj_value *json, const struct gc_where *where, struct ce_item **item);	/* EINVAL, ENOMEM; the caller's */
int gc_calendar_read(struct mj_value *json, int order, struct ce_calendar *calendar);		/* EINVAL; ENOTSUP: not to be shown; ENOMEM; calendar is empty unless 0 */

#endif
