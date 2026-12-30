/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What of an account is not at the service yet, for when the account is
 * removed or its use for mail is turned off: the messages waiting to be sent
 * and the drafts are counted, saved as drafts below ~/Documents/Mail when
 * the user asks, and checked unchanged before the account's copy goes
 * (struct ol_daemon_kind: unsent, keep and forget).
 *
 * All three run on the account's thread while it is held.  Functions return 0
 * or an errno value.
 */

#ifndef MAILSYNC_KEEP_H
#define MAILSYNC_KEEP_H

#include "userland/desktop/libonline/daemon.h"

#include <stddef.h>

/* What is not at the service yet, for the common loop (struct ol_daemon_kind). */
int mail_unsent(struct ol_worker *worker, struct ol_unsent *unsent);
int mail_keep(struct ol_worker *worker, char *parent, size_t parent_room, char *name, size_t name_room);	/* name "": nothing to keep; EAGAIN: a draft changed meanwhile */
int mail_forget(struct ol_worker *worker);	/* EAGAIN: the drafts are not those last counted */

#ifdef MAIL_KEEP_TEST_HOOKS
/* Given by a test: called between the steps of mail_keep, so that it can be stopped there. */
void mail_keep_test_point(const char *point);
#endif

#endif
