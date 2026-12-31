/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What mailsync takes away from an account's table and directory, so that
 * months of mail do not keep growing them: old messages beyond the newest of
 * each folder, later their bodies, and the marks that have served.  Nothing
 * is asked of the service, so what goes can be had from it again.  What a
 * waiting change, a message to send or a draft points at is kept.
 */

#ifndef MAILSYNC_TIDY_H
#define MAILSYNC_TIDY_H

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailsync/fetch.h"

#include <stdint.h>

/* How old and how many the messages of an account may be. */
#define MAIL_KEEP_DAYS		180
#define MAIL_KEEP_NEWEST	50U		/* of each folder, whatever their age */
#ifndef MAIL_KEEP_MOST
#define MAIL_KEEP_MOST		50000U
#endif

struct ol_cancel;

/*
 * Takes away what the account no longer needs, once a day.  fetch holds the
 * account's thread of bodies off what is being removed (NULL: there is
 * none).  0 also when it was not yet due, or was stopped by cancel.
 */
int mail_tidy(struct ol_db *db, struct ol_queue *queue, const char *directory, struct mail_fetch *fetch, int64_t now, struct ol_cancel *cancel);

#ifdef MAIL_TIDY_TEST_HOOKS
/* Given by a test: called between the steps of mail_tidy, so that it can be stopped or met there. */
void mail_tidy_test_point(const char *point);
#endif

#endif
