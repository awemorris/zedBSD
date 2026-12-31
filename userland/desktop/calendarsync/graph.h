/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendars kept by Microsoft Graph: how a request is made and the list of an
 * account's calendars (graph.c), and the events of one calendar
 * (graph-read.c).
 */

#ifndef CALENDARSYNC_GRAPH_H
#define CALENDARSYNC_GRAPH_H

#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"

/*
 * The address of one event with every member that is read, the removed turns of
 * a series with them; for cg_url.  Without $select the service leaves the
 * removed turns out.
 */
#define CG_EVENT_ADDRESS	"%s/me/events/%s?$select=" \
	"id,type,seriesMasterId,originalStart,originalStartTimeZone,originalEndTimeZone," \
	"start,end,isAllDay,isCancelled,iCalUId,attendees,organizer,isOrganizer," \
	"responseStatus,isOnlineMeeting,onlineMeeting,body,subject,location,webLink," \
	"isReminderOn,reminderMinutesBeforeStart,showAs,hasAttachments,categories," \
	"sensitivity,recurrence,cancelledOccurrences"

/* The last word on a reply's classification (struct ol_call). */
typedef unsigned cg_classify_fn(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);

const struct cs_service *cg_service(void);	/* for accounts of a company or a school and for personal ones */
void cg_get(struct ol_worker *worker, const char *url, unsigned flags, unsigned most, struct mj_value **root, struct ol_outcome *outcome);	/* most: items of one page */
void cg_get_classified(struct ol_worker *worker, const char *url, unsigned flags, unsigned most, cg_classify_fn *classify, struct mj_value **root, struct ol_outcome *outcome);	/* classify may be NULL */

void cg_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);	/* ol_page_fn; context: struct cs_stream; page is empty unless OL_DONE */
void cg_page_end(struct cs_stream *stream);		/* lets go of seen */
int cg_scope(const struct ce_calendar *calendar, int64_t now, char *text, size_t room, char from[9], char to[9]);	/* EMSGSIZE */

#endif
