/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing side of Google Calendar (google-write.c, google-turn.c): the
 * requests that write, the record of an event the service answered, the turns
 * of a series and the calls of the service's row.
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

/* What gc_turn_find found. */
#define GC_TURN_FOUND	0U
#define GC_TURN_REMOVED	1U	/* the service says so, or the series is gone */
#define GC_TURN_UNKNOWN	2U

/* A calendar as the writing needs it.  The texts are owned. */
struct gc_calendar {
	char *id;
	char *zone;		/* NULL: none told */
	int can_write;
};

/*
 * Makes one request that writes.  url has no query; tell becomes sendUpdates.
 * match is the If-Match value or NULL, body the object sent or NULL.  With
 * root NULL the answer is not read; else *root is the caller's object on
 * OL_DONE and NULL otherwise.
 */
void gc_call(struct ol_worker *worker, const char *method, const char *url, unsigned tell, const char *match, struct mj_value *body, struct mj_value **root, struct ol_outcome *outcome);
void gc_settle_event(struct ol_worker *worker, const char *stream, struct mj_value *event, struct ol_settle *settle, struct ol_outcome *outcome);

/* What the writing of a whole event and of one turn share (google-write.c). */
void gc_end(struct ol_outcome *outcome, unsigned kind, const char *word);
void gc_word(struct ol_outcome *outcome);
const char *gc_base(struct ol_worker *worker);
int gc_calendar_of(struct ol_worker *worker, const char *stream, struct gc_calendar *calendar);	/* ENOENT: no such calendar */
void gc_calendar_drop(struct gc_calendar *calendar);
char *gc_url(const char *base, const char *calendar, const char *event, struct ol_outcome *outcome);
int gc_key_parts(const char *key, char *stream, char *id, size_t room);				/* EINVAL */

/* One turn of a series (google-turn.c); what they tell is read only when the outcome is OL_DONE. */
void gc_series_read(struct ol_worker *worker, const char *key, struct ce_item **record, struct ol_outcome *outcome);	/* *record NULL: no such event */
unsigned gc_turn_find(struct ol_worker *worker, const struct ce_item *series, const char *original, struct cs_there *there, struct ol_outcome *outcome);

/* The calls of the row, as struct cs_service says. */
void gc_create(struct ol_worker *worker, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_created(struct ol_worker *worker, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_fetch(struct ol_worker *worker, const struct ol_change *change, const void *item, size_t length, struct cs_there *there, struct ol_outcome *outcome);
void gc_change(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct mj_value *left, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_remove(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_others(struct ol_worker *worker, const struct cs_there *there, int *others, struct ol_outcome *outcome);	/* never any: nobody is told unless it is asked for */
void gc_answer(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, unsigned answer, struct ol_settle *settle, struct ol_outcome *outcome);
void gc_cancelled(struct ol_worker *worker, const char *key, const char *from, struct mj_value *names, struct ol_outcome *outcome);

#endif
