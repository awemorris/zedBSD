/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What mailsync does for one account: its start, one round that keeps the
 * table new, and its end, in the form struct ol_daemon_kind asks for.
 */

#ifndef MAILSYNC_ROUND_H
#define MAILSYNC_ROUND_H

#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/mailsync/change.h"
#include "userland/desktop/mailsync/remote.h"

#include <stddef.h>
#include <stdint.h>

/* The tables mailsync serves: those of the services, or of a test. */
const struct ol_service *mail_services(size_t *count);
const struct mail_remote *mail_remote_of(unsigned service);	/* NULL: not served */

/* An account's start, one round of it, and its end (struct ol_daemon_kind). */
int mail_begin(struct ol_worker *worker);
void mail_round(struct ol_worker *worker, unsigned why, struct ol_outcome *outcome);
void mail_end(struct ol_worker *worker);

/* What this program keeps of a worker's account, from mail_begin to mail_end. */
struct mail_account;
struct mail_account *mail_account_of(const struct ol_worker *worker);
const struct mail_remote *mail_account_remote(const struct mail_account *account);
void *mail_account_state(const struct mail_account *account);	/* what the service's open made */
struct mail_change *mail_account_change(struct mail_account *account);	/* what its changes work with, on its thread */
struct mail_fetch;
struct mail_fetch *mail_account_fetch(const struct mail_account *account);	/* NULL: it asks nothing */

/* The window's asks, from any thread.  EAGAIN: the account has not begun. */
int mail_ask_body(const struct ol_worker *worker, const char *key);
int mail_ask_search(const struct ol_worker *worker, const char *text, int64_t *serial);

#endif
