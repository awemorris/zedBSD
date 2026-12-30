/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What mailsync tells the user of through the compositor while no window of
 * Mail is open: the new unread messages of the inbox, the sign-in code of
 * one that has just come, and a message that could not be sent.  A round
 * notes the new messages of each page before it is committed (the table does
 * not have them yet) and tells of them once the folder is committed.
 */

#ifndef MAILSYNC_ARRIVE_H
#define MAILSYNC_ARRIVE_H

#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailsync/remote.h"

#include <stddef.h>
#include <stdint.h>

/* The new messages of one round, until they are told. */
#define MAIL_ARRIVED_MOST	64U

struct mail_arrivals {
	char *keys[MAIL_ARRIVED_MOST];
	size_t count;
	size_t more;			/* those there was no room for */
};

void mail_arrive_page(struct mail_arrivals *arrivals, struct ol_db *db, const char *stream, const struct ol_page *page, int64_t now);	/* before the page is committed; not for a first or a whole reading */
void mail_arrive_tell(struct mail_arrivals *arrivals, struct ol_worker *worker, const struct mail_remote *remote, struct mail_line *line, int64_t now);	/* empties it */
void mail_arrive_drop(struct mail_arrivals *arrivals);
void mail_arrive_unsent(struct ol_worker *worker, int64_t now);

#endif
