/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One element of Microsoft Graph's events or calendars as a record of
 * Calendar's table (graph-event.c).  Neither the network, the table nor the
 * clock is used here.
 */

#ifndef CALENDARSYNC_GRAPH_EVENT_H
#define CALENDARSYNC_GRAPH_EVENT_H

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/mediastorage/json.h"

/* What one element of a page is, before it is read.  The texts are the JSON's. */
struct cg_head {
	const char *id;
	const char *master;	/* the id of its series; NULL: it is no turn */
	int removed;		/* the service has it no more; nothing else is told */
	int series;		/* it is the master of a series */
};

/* Where an element lies. */
struct cg_where {
	const char *stream;
	const char *address;			/* the account's own */
	const struct ce_when *series_start;	/* of the master, for a turn; NULL: the turn's own zone names it */
};

/* The turn an entry of a master's "cancelledOccurrences" takes away, on the clock of the series; EINVAL. */
int cg_cancelled_name(const struct mj_value *entry, const struct ce_when *start, char name[CE_NAME_ROOM]);
int cg_event_head(struct mj_value *json, struct cg_head *head);					/* EINVAL: no id that can be used */
int cg_event_read(struct mj_value *json, const struct cg_where *where, struct ce_item **item);	/* EINVAL, ENOMEM; the caller's */
int cg_calendar_read(struct mj_value *json, int order, struct ce_calendar *calendar);		/* EINVAL, ENOMEM; calendar is empty unless 0 */

#endif
