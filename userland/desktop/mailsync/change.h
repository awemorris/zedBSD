/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How the changes the user made in Mail (read, move, remove, send) reach the
 * service: the operations of libonline's queue for one account.  The order
 * and the conflicts are the same for every service and are handled here; a
 * service only makes one request at a time (remote.h).
 */

#ifndef MAILSYNC_CHANGE_H
#define MAILSYNC_CHANGE_H

#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/remote.h"

#include <stddef.h>

/* What the changes of one account work with: its thread's own. */
struct mail_change {
	struct mail_line line;
	const struct mail_remote *remote;
	void (*touched)(void *context, const char *stream);	/* a folder to be asked for again soon; "": the list of folders.  NULL: none */
	void *context;
	char asked[37];			/* the change mail_change_now looked for; change.c's */
	unsigned answer;		/* and what it found of a send; likewise */
	char found[MB_STREAM_ROOM];	/* and where it found the message; likewise */
};

/* The operations of libonline's queue; context is the struct mail_change *.  how and join look at their arguments only. */
unsigned mail_change_how(void *context, const struct ol_change *change);
void mail_change_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
unsigned mail_change_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
void mail_change_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
int mail_change_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
unsigned mail_change_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
int mail_change_join(void *context, struct ol_change *earlier, const struct ol_change *later);

/* Before a round: what came back with an account that had been removed. */
int mail_change_tidy(struct ol_db *db, struct ol_queue *queue);

#endif
