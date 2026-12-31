/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the window asks mailsync for beside the round: the body of a message
 * and a search of the mailbox.  Each account has a thread of its own for
 * them; the answers are records of its table and files under its body/.
 */

#ifndef MAILSYNC_FETCH_H
#define MAILSYNC_FETCH_H

#include <stdint.h>

/* The ops of the control socket (OL_OP_KIND_BASE and on). */
#define MB_ASK_BODY	256U
#define MB_ASK_SEARCH	257U

struct mail_fetch;	/* one account's, with a thread of its own */
struct mail_remote;
struct ol_worker;

/* The account's thread starts and ends it; NULL in *fetch: the account asks nothing. */
int mail_fetch_open(struct ol_worker *worker, const struct mail_remote *remote, void *state, struct mail_fetch **fetch);
void mail_fetch_close(struct mail_fetch *fetch);	/* stops what it is doing and joins the thread */

/* Asks, from any thread; they only queue. */
int mail_fetch_body(struct mail_fetch *fetch, const char *key);			/* EINVAL: no message's key */
int mail_fetch_search(struct mail_fetch *fetch, const char *text, int64_t *serial);	/* EINVAL: too long; ENOTSUP: the service cannot */

/* The round's outcome (enum ol_kind): after OL_DONE what waited goes on, and reading ahead may start. */
void mail_fetch_round_done(struct mail_fetch *fetch, unsigned kind);

/*
 * Holds the account's thread off the records and files of its bodies, so that
 * the caller may remove some of them; fetch NULL: there is no thread.  freed:
 * the bytes of body files the caller removed.
 */
void mail_fetch_bodies_hold(struct mail_fetch *fetch);
void mail_fetch_bodies_release(struct mail_fetch *fetch, uint64_t freed);

/* The machine's power and network, for all accounts. */
void mail_fetch_mains(int on);
void mail_fetch_network(int connected);

#endif
