/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The thread that follows the accounts the resident keeps, for Mail's window
 * (feed.c): it reads which accounts there are and their tables, hands the
 * window what changed as news, asks the resident for the body of the message
 * opened and tells it which folder is in front.
 *
 * The window only asks and takes: nothing it calls here reads a table or
 * waits for the resident.  The window is woken by the ready function, which
 * is called on the feed's thread and only posts to the window.
 */

#ifndef MAILER_FEED_H
#define MAILER_FEED_H

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/mailer/account-read.h"

#include <stddef.h>

/* What the feed has for the window. */
#define ML_FEED_SHOWN		1U	/* an account as it is now: ml_online_put */
#define ML_FEED_LIST		2U	/* which accounts there are, in order: ml_online_keep */
#define ML_FEED_BODY		3U	/* the body last asked for */
#define ML_FEED_STATUS		4U	/* what the resident says of its work */

/* What the window asks the resident of one account beside its round (OL_OP_KIND_BASE and on). */
#define MB_ASK_BODY		256U
#define MB_ASK_SEARCH		257U

struct ml_shown;

/*
 * One piece of news.  What a kind carries belongs to the one who takes it:
 * shown (ml_shown_free, or ml_online_put which takes it), ids (free) and
 * body (mr_body_clear).  A STATUS with running 0 says the resident has been
 * away for a while; a shorter absence is not told.
 */
struct ml_feed_news {
	unsigned kind;			/* ML_FEED_* */
	struct ml_shown *shown;		/* SHOWN */
	char (*ids)[33];		/* LIST */
	size_t count;			/* LIST */
	char key[MB_KEY_ROOM];		/* BODY: the key that was asked for */
	struct mr_body body;		/* BODY */
	struct ol_status status;	/* STATUS */
};

struct ml_feed;

int ml_feed_open(const char *directory, int (*ready)(void *context), void *context, struct ml_feed **feed);	/* directory: of the kind mail; ready is called on the feed's thread */
void ml_feed_show(struct ml_feed *feed, const char *id, const char *stream);		/* the folder shown; "": none */
void ml_feed_body(struct ml_feed *feed, const char *id, const char *key);		/* "": no longer wanted */
void ml_feed_front(struct ml_feed *feed, int front);					/* the window is in front */
void ml_feed_sync(struct ml_feed *feed);						/* Get Mail */
int ml_feed_take(struct ml_feed *feed, struct ml_feed_news *news);			/* 1: one taken */
void ml_feed_close(struct ml_feed *feed);

#endif
