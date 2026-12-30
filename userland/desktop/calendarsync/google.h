/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Google Calendar, the reading side: the requests and the list of an
 * account's calendars (google.c) and the events of one calendar, whole from a
 * start day or as the changes since a sync token (google-read.c).
 */

#ifndef CALENDARSYNC_GOOGLE_H
#define CALENDARSYNC_GOOGLE_H

#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/mediastorage/json.h"

const struct cs_service *gc_service(void);

void gc_get(struct ol_worker *worker, const char *url, unsigned flags, struct mj_value **root, struct ol_outcome *outcome);	/* *root: the caller's object on OL_DONE, else NULL */
unsigned gc_classify(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);	/* the last word on every reply of the service */

void gc_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);	/* ol_page_fn; context: struct cs_stream */
int gc_scope(const struct ce_calendar *calendar, int64_t now, char *text, size_t room, char from[9], char to[9]);

#endif
