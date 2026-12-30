/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How a message is sent, the same for every service, so that the same message
 * never reaches its receivers twice and one that did not arrive is never
 * silently lost.  How far a send has come is kept in the account's table; a
 * service only says how its own requests are made.
 *
 * The rules are in send.c.
 */

#ifndef MAILSYNC_SEND_H
#define MAILSYNC_SEND_H

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailsync/stage.h"

#include <stdint.h>

/* What became of the last request.  0 is the one that never sends again. */
#define MAIL_DELIVER_UNSURE	0U	/* everything not known to be one of the others */
#define MAIL_DELIVER_ACCEPTED	1U
#define MAIL_DELIVER_NOT_ASKED	2U	/* the request was not made */
#define MAIL_DELIVER_BEFORE	3U	/* turned away before it was looked at: 401, 429 */
#define MAIL_DELIVER_REFUSED	4U	/* a refusal the service is known to give; outcome->word says why */

/* Whether a message arrived. */
#define MAIL_NO_PROOF		0U	/* nothing says so; never "it did not" */
#define MAIL_ARRIVED		1U

struct mail_sending;

/*
 * What a service does for sending.  context is the sending's.  Each sets
 * outcome->kind; payload is the path of the message's file.
 */
struct mail_sender {
	int (*prepare)(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, struct mail_stage *stage, struct ol_outcome *outcome);	/* all before the last request, each step kept with mail_stage_store; 1: it had been sent already.  NULL: nothing to prepare */
	unsigned (*deliver)(void *context, struct mail_sending *sending, const struct ol_change *change, const char *payload, const struct mail_stage *stage, struct ol_outcome *outcome);	/* MAIL_DELIVER_*; calls mail_send_commit right before the last request, and makes no request when that fails */
	unsigned (*arrived)(void *context, const struct ol_change *change, const struct mail_stage *stage, struct ol_outcome *outcome);	/* MAIL_ARRIVED, MAIL_NO_PROOF */
	void (*copy)(void *context, const struct ol_change *change, const char *payload, struct ol_outcome *outcome);	/* into the Sent folder, unless it is there; NULL: the service does it */
	void (*drop)(void *context, const struct mail_stage *stage);	/* takes the service's draft away, after seeing that it still is one; NULL: there are none */
	int own_outbox;		/* 1: sending talks to a server of its own, whose troubles are not the account's */
};

/* What sending works with: the thread's own. */
struct mail_sending {
	struct ol_db *db;
	const char *directory;		/* the account's */
	const struct mail_sender *sender;
	void *context;
	int64_t (*now)(void);		/* seconds since 1970; NULL: the clock */
	const struct ol_change *change;	/* the send at work; send.c's */
	struct mail_stage *stage;	/* likewise */
	int commit_error;		/* likewise */
	int committed;			/* likewise */
};

/* The operations of a change of MB_OP_SEND, for the queue's table. */
void mail_send(struct mail_sending *sending, const struct ol_change *change, struct ol_outcome *outcome);
unsigned mail_send_probe(struct mail_sending *sending, const struct ol_change *change, struct ol_outcome *outcome);	/* OL_PROBE_* */
unsigned mail_send_now(struct mail_sending *sending, const struct ol_change *change, struct ol_outcome *outcome);	/* MAIL_ARRIVED, MAIL_NO_PROOF */

/* For the services: the stage SEND goes to the table; not 0: the request must not be made. */
int mail_send_commit(struct mail_sending *sending);

/* For the services: the answer to a last request over HTTP.  refused: pairs of a service's code and our word, ended by NULL. */
unsigned mail_deliver_of(struct ol_outcome *outcome, const char *const *refused);

/* Keeps the record of a send (stage.h), with the mark of the draft it came from. */
int mail_stage_store(struct mail_sending *sending, const struct ol_change *change, const struct mail_stage *stage);

#endif
