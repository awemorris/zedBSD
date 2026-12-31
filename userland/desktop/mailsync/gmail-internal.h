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

#include "userland/desktop/mailsync/gmail-json.h"
#include "userland/desktop/mailsync/remote.h"
#include "userland/desktop/mailsync/send.h"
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

/* How many messages taken lately are kept for an account. */
#define GM_KNOWN_MAX	1000U

/* The word of the outcome of a message whose JSON cannot be read. */
#define GM_UNREADABLE	"unreadable"

struct gm_known;	/* the messages taken lately, shared by an account's threads */

/* What the adapter keeps for one account. */
struct gm_state {
	char *base;		/* the service's address, without a slash at the end */
	struct gm_known *known;
};

int gm_url(const struct mail_line *line, char *url, size_t room, const char *format, ...);	/* the address and the rest; EMSGSIZE */
void gm_call_begin(const struct mail_line *line, struct ol_call *call, const char *url, unsigned flags, unsigned cost);	/* a GET */
void gm_call_write(struct ol_call *call, const char *method, const char *body, size_t length);	/* JSON; after gm_call_begin; the bytes are the caller's until the call ends */
void gm_get(struct mail_line *line, const char *url, unsigned flags, unsigned cost, struct mj_value **root, struct ol_outcome *outcome);	/* *root: the caller's object on OL_DONE, else NULL */
void gm_outcome_end(struct ol_outcome *outcome, unsigned kind, const char *word);
int gm_encode(const char *text, char *encoded, size_t room);	/* all but A-Z a-z 0-9 - . _ ~ as %XX; EMSGSIZE */


int gm_known_new(struct gm_known **known);
void gm_known_free(struct gm_known *known);
int gm_known_take(struct gm_known *known, const char *id, int64_t at_least, struct gm_message *message);	/* a copy, the caller's; ENOENT: none as new as that; ENOMEM */
void gm_known_put(struct gm_known *known, const struct gm_message *message, int64_t as_of);	/* no memory: not kept */

/* One message as of the history number at_least or later, from what is known or from the service.  OL_MISSING: it is gone. */
void gm_message_get(struct mail_line *line, const char *id, int64_t at_least, struct gm_message *message, struct ol_outcome *outcome);

/* The message inside a reply of format=raw, from the file json of length bytes into the file output; EBADMSG: not such a reply, or the error of a file. */
int gm_raw_decode(int json, uint64_t length, int output, uint64_t *written);

/* struct mail_remote's body and search (gmail-fetch.c). */
void gm_body(struct mail_line *line, const char *id, int output, struct ol_outcome *outcome);
void gm_search(struct mail_line *line, const char *text, int64_t serial, struct ol_batch *batch, int *more, struct ol_outcome *outcome);

/* struct mail_remote's read, move and where (gmail-write.c). */
void gm_read(struct mail_line *line, const char *stream, const char *id, int read, struct ol_outcome *outcome);
void gm_move(struct mail_line *line, const char *stream, const char *id, const struct mb_folder *to, char **new_id, struct ol_outcome *outcome);
void gm_where(struct mail_line *line, const char *stream, const char *id, char now[MB_STREAM_ROOM], struct ol_outcome *outcome);

/* struct mail_remote's sender (gmail-send.c). */
extern const struct mail_sender gm_sender;

/* struct mail_remote's page (gmail-read.c). */
void gm_page(struct mail_line *line, const struct mb_folder *folder, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);

#endif
