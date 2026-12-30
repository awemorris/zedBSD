/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing side of Google Calendar (google-write.c): the requests that
 * write, the record of an event the service answered, and the calls of the
 * service's row.
 *
 * Every request that writes says whether the other people are told
 * (sendUpdates); left out, the service would mail them.
 */

#ifndef CALENDARSYNC_GOOGLE_INTERNAL_H
#define CALENDARSYNC_GOOGLE_INTERNAL_H

#include "userland/desktop/calendarsync/google.h"
#include "userland/desktop/libonline/queue.h"

/* Who is told of a change: nobody, or everybody in the event. */
#define GC_TELL_NONE	0U
#define GC_TELL_ALL	1U

/*
 * Makes one request that writes.  url has no query; tell becomes sendUpdates.
 * match is the If-Match value or NULL, body the object sent or NULL.  With
 * root NULL the answer is not read; else *root is the caller's object on
 * OL_DONE and NULL otherwise.
 */
void gc_call(struct ol_worker *worker, const char *method, const char *url, unsigned tell, const char *match, struct mj_value *body, struct mj_value **root, struct ol_outcome *outcome);
void gc_settle_event(struct ol_worker *worker, const char *stream, struct mj_value *event, struct ol_settle *settle, struct ol_outcome *outcome);

/* The calls of the row, as struct cs_service says. */
void gc_create(struct ol_worker *worker, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_created(struct ol_worker *worker, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_fetch(struct ol_worker *worker, const struct ol_change *change, const void *item, size_t length, struct cs_there *there, struct ol_outcome *outcome);
void gc_change(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct mj_value *left, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_remove(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_others(struct ol_worker *worker, const struct cs_there *there, int *others, struct ol_outcome *outcome);	/* never any: nobody is told unless it is asked for */

#endif
