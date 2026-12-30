/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the Gmail adapter share: its state and how a request is
 * made.
 */

#ifndef MAILSYNC_GMAIL_INTERNAL_H
#define MAILSYNC_GMAIL_INTERNAL_H

#include "userland/desktop/mailsync/remote.h"
#include "userland/desktop/mediastorage/json.h"

#include <stddef.h>

/* Where the requests of a mailbox start, after the address. */
#define GM_USER		"/gmail/v1/users/me"

/* What the service counts for a request, out of what one account may ask for in a minute. */
#define GM_COST_SMALL	1U	/* labels, the profile */
#define GM_COST_HISTORY	2U
#define GM_COST_LIST	5U	/* a list of messages or drafts, a change of labels */
#define GM_COST_GET	20U	/* one message without its body; into the bin; a draft */
#define GM_COST_BODY	60U
#define GM_COST_SEND	100U

/* What the adapter keeps for one account. */
struct gm_state {
	char *base;	/* the service's address, without a slash at the end */
};

int gm_url(const struct mail_line *line, char *url, size_t room, const char *format, ...);	/* the address and the rest; EMSGSIZE */
void gm_call_begin(const struct mail_line *line, struct ol_call *call, const char *url, unsigned flags, unsigned cost);	/* a GET */
void gm_get(struct mail_line *line, const char *url, unsigned flags, unsigned cost, struct mj_value **root, struct ol_outcome *outcome);	/* *root: the caller's object on OL_DONE, else NULL */
void gm_outcome_end(struct ol_outcome *outcome, unsigned kind, const char *word);
int gm_encode(const char *text, char *encoded, size_t room);	/* all but A-Z a-z 0-9 - . _ ~ as %XX; EMSGSIZE */

#endif
