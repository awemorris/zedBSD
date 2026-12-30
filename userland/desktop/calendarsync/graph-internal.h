/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writing side of Microsoft Graph, among its own parts (graph-write.c
 * and graph-turn.c).
 */

#ifndef CALENDARSYNC_GRAPH_INTERNAL_H
#define CALENDARSYNC_GRAPH_INTERNAL_H

#include "userland/desktop/calendarsync/graph.h"
#include "userland/desktop/libonline/queue.h"

/*
 * Makes one request that writes.  match is the If-Match value or NULL, body
 * the object sent or NULL.  With root NULL the answer is not read; else *root
 * is the caller's object on OL_DONE and NULL otherwise.
 */
void cg_call(struct ol_worker *worker, const char *method, const char *url, const char *match, struct mj_value *body, struct mj_value **root, struct ol_outcome *outcome);

/*
 * The record of an event the service answered, for the table.  spread says for
 * a series whether its turns come from the service (1) or are counted from the
 * rule until they do (0).
 */
void cg_settle_event(struct ol_worker *worker, const char *stream, struct mj_value *event, int spread, struct ol_settle *settle, struct ol_outcome *outcome);

void cg_create(struct ol_worker *worker, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
void cg_created(struct ol_worker *worker, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);	/* OL_DONE with settle->gone when the service has no event of the change */

/* The writing of events the service has; as struct cs_service says. */
void cg_fetch(struct ol_worker *worker, const struct ol_change *change, const void *item, size_t length, struct cs_there *there, struct ol_outcome *outcome);
void cg_change(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct mj_value *left, struct ol_settle *settle, struct ol_outcome *outcome);
void cg_remove(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, struct ol_settle *settle, struct ol_outcome *outcome);
void cg_others(struct ol_worker *worker, const struct cs_there *there, int *others, struct ol_outcome *outcome);
int cg_as_told(const struct ce_item *item, struct mj_value *patch);
void cg_answer(struct ol_worker *worker, const struct ol_change *change, const struct cs_there *there, unsigned answer, struct ol_settle *settle, struct ol_outcome *outcome);
void cg_cancelled(struct ol_worker *worker, const char *key, const char *from, struct mj_value *names, struct ol_outcome *outcome);

/* What the writing parts share (graph-write.c). */
const char *cg_base(struct ol_worker *worker);		/* the service's address; NULL: none */
char *cg_url(const char *base, const char *format, const char *id, struct ol_outcome *outcome);	/* format: two %s, base then id; NULL sets the outcome */
void cg_read(struct ol_worker *worker, const char *url, unsigned most, struct mj_value **root, struct ol_outcome *outcome);	/* a GET whose refusal is told by Calendar's word */
void cg_end(struct ol_outcome *outcome, unsigned kind, const char *word);
int cg_key_parts(const char *key, char *stream, char *id, size_t room);	/* of "i/<stream>/<id>"; EINVAL */
void cg_moment(int64_t instant, char *out, size_t room);		/* "YYYY-MM-DDTHH:MM:SSZ" */
void cg_series(struct ol_worker *worker, const char *key, struct ce_item **series, struct ol_outcome *outcome);	/* the table's record, else the service's; OL_DONE with none: the service has no series */

/* One turn of a series (graph-turn.c). */
#define CG_TURN_FOUND	0U
#define CG_TURN_REMOVED	1U	/* the service says so, or the series is gone */
#define CG_TURN_UNKNOWN	2U

/* Finds a turn of a series by the clock its start had.  there is filled when it is found. */
unsigned cg_turn_find(struct ol_worker *worker, const struct ce_item *series, const char *original, struct cs_there *there, struct ol_outcome *outcome);	/* read only when outcome is OL_DONE */

#endif
