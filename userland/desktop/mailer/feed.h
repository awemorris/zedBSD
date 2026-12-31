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
 * waits for the resident or the disk.  The window is woken by the ready
 * function, which is called on the feed's thread and only posts to the
 * window.
 *
 * What the user does with a message (ml_feed_change) is saved by the feed's
 * thread as a change waiting in the account's directory, in the order it was
 * asked; the resident sends it.  No form of an account is given while a
 * change of it is still to be saved, so that what the user took away never
 * shows again in between.
 *
 * A message to send (struct ml_letter) is taken in the same order
 * (ml_feed_send): its draft is stored first, then its change is put into the
 * account's incoming/, then the draft is taken away, so that at every point
 * the message is in Drafts or on its way.  When the put fails, the message
 * is looked for: one that is there is on its way, and one that may be there
 * is looked for again before it is put a second time.
 *
 * What is being written (struct ml_kept) is stored as a draft in the same
 * order (ml_feed_keep), and a draft is read back to be written again
 * (ml_feed_draft_open).  The draft of an account that is being removed goes
 * to the local folder Drafts instead.
 *
 * What the user asks of a message of the Outbox (ml_feed_send_ask) is sent to
 * the resident by the number the message has at that moment, and its answer is
 * told as news.
 *
 * A message moved back into Drafts (ML_SEND_TO_DRAFT) is first stored as a
 * draft of its own that names the message (from_change), and only then is the
 * resident asked to discard it, so that at every point the message or its
 * draft is there, never both to be sent.  What a draft still naming its
 * message is to become is looked at again whenever the account changes, when
 * Mail starts, and every few seconds, until the name is taken off.
 */

#ifndef MAILER_FEED_H
#define MAILER_FEED_H

#include "userland/desktop/libonline/control.h"
#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/mailsync/fetch.h"

#include <stddef.h>
#include <stdint.h>

/* What the feed has for the window. */
#define ML_FEED_SHOWN		1U	/* an account as it is now: ml_online_put */
#define ML_FEED_LIST		2U	/* which accounts there are, in order: ml_online_keep */
#define ML_FEED_BODY		3U	/* the body last asked for */
#define ML_FEED_STATUS		4U	/* what the resident says of its work */
#define ML_FEED_FAILED		5U	/* a change could not be saved: news.error, news.key */
#define ML_FEED_DRAFT		7U	/* a draft was kept or not: news.error, key (its uuid), local, serial, kept */
#define ML_FEED_DRAFT_OPENED	8U	/* a draft to be written again: news.id, key, draft, files; or news.error */
#define ML_FEED_SENT		9U	/* a message was sent or not: news.error, id, key (its draft's uuid), local, serial, kept */
#define ML_FEED_SEND_DONE	10U	/* what was asked of a message of the Outbox: news.id, key (its uuid), change, error (the resident's; ENOTCONN: none came) */
#define ML_FEED_MOVED		11U	/* a message moved into Drafts: news.id, key (the draft's uuid), uuid (the message's), change, error */

/* What the user asks of a message of the Outbox (ml_feed_send_ask). */
#define ML_SEND_CHECK		1U	/* tried again: whether it arrived is looked for first */
#define ML_SEND_TWICE		2U	/* sent again though it may arrive twice: only after the user said yes to that */
#define ML_SEND_DISCARD		3U
#define ML_SEND_TO_DRAFT	4U	/* moved into Drafts; answered by ML_FEED_MOVED */

/*
 * How a move ended, news.error of MOVED: 0, it is the draft now; EBUSY, it is
 * being sent; EALREADY, it had been sent; else it could not be made a draft
 * and nothing changed.  news.change is ML_SEND_TO_DRAFT when this window
 * asked for it, and 0 when it ends a move asked before.
 */

/* What the user does with a message (ml_feed_change). */
#define ML_CHANGE_SEEN		1U	/* marked read */
#define ML_CHANGE_MOVE		2U	/* moved to another folder */
#define ML_CHANGE_REMOVE	3U	/* deleted for good, from the trash */

/* Whether a letter may be there already from a put that failed (ml_letter.recheck). */
#define ML_RECHECK_NONE		0U	/* no: it is put */
#define ML_RECHECK_SAME		1U	/* the writing is as it was put then */
#define ML_RECHECK_CHANGED	2U	/* the writing was changed since */

/* Why a changed letter was not put: news.earlier of a SENT with EALREADY. */
#define ML_EARLIER_NONE		0U
#define ML_EARLIER_WAITS	1U	/* the earlier version waits to be sent */
#define ML_EARLIER_SENT		2U	/* the earlier version was sent */

struct ml_attachment;
struct ml_kept;
struct ml_shown;

/* A message to send; the texts and the bytes are owned (ml_letter_free). */
struct ml_letter {
	struct ml_kept *kept;		/* the draft as it is now, every file with its bytes */
	char uuid[37];			/* of the change; the same when it is tried again */
	char *from;
	char *message_id;
	char **to;			/* those of cc too */
	size_t to_count;
	char *raw;
	size_t length;
	uint64_t mark;			/* of the writing it was made from */
	unsigned recheck;		/* ML_RECHECK_*: uuid is looked for before it is put */
	uint64_t unsure_mark;		/* of the version that may be there */
	char unsure_draft[37];		/* the draft that version names */
	int unsure;			/* the feed's: it could not be told whether it is there */
	unsigned earlier;		/* the feed's: ML_EARLIER_* */
};

/*
 * One piece of news.  What a kind carries belongs to the one who takes it:
 * shown (ml_shown_free, or ml_online_put which takes it), ids (free),
 * body (mr_body_clear), draft (mb_draft_clear and free), files (one for each
 * of draft's files: their data and the array, free) and kept (ml_kept_free:
 * one the window let go of that could not be stored, or the draft of a
 * message neither sent nor stored).  A STATUS with running 0 says the resident has been
 * away for a while; a shorter absence is not told.
 */
struct ml_feed_news {
	unsigned kind;			/* ML_FEED_* */
	struct ml_shown *shown;		/* SHOWN */
	char (*ids)[33];		/* LIST */
	size_t count;			/* LIST */
	char key[MB_KEY_ROOM];		/* BODY: the key that was asked for; FAILED: the message's */
	int error;			/* FAILED, DRAFT, DRAFT_OPENED */
	struct mr_body body;		/* BODY */
	struct ol_status status;	/* STATUS */
	char id[33];			/* DRAFT, DRAFT_OPENED: the account */
	int local;			/* DRAFT: stored in the local folder Drafts, its account going */
	int removed;			/* DRAFT: it was taken away */
	unsigned long serial;		/* DRAFT: of the kept one */
	struct ml_kept *kept;		/* DRAFT */
	struct mb_draft *draft;		/* DRAFT_OPENED */
	struct ml_attachment *files;	/* DRAFT_OPENED */
	int unsure;			/* SENT: whether it waits to be sent could not be told */
	char uuid[37];			/* SENT: of the message that may be there; MOVED: of the message moved */
	uint64_t mark;			/* SENT: of the writing that may be there */
	char unsure_draft[37];		/* SENT: the draft that version names */
	unsigned earlier;		/* SENT: ML_EARLIER_*, with error EALREADY */
	unsigned change;		/* SEND_DONE: ML_SEND_*; MOVED: ML_SEND_TO_DRAFT or 0 */
};

struct ml_feed;

int ml_feed_open(const char *directory, int (*ready)(void *context), void *context, struct ml_feed **feed);	/* directory: of the kind mail; ready is called on the feed's thread */
void ml_feed_show(struct ml_feed *feed, const char *id, const char *stream);		/* the folder shown; "": none */
void ml_feed_body(struct ml_feed *feed, const char *id, const char *key);		/* "": no longer wanted */
void ml_feed_front(struct ml_feed *feed, int front);					/* the window is in front */
void ml_feed_sync(struct ml_feed *feed);						/* Get Mail */
int ml_feed_change(struct ml_feed *feed, unsigned change, const char *id, const char *key, const char *from, const char *to);	/* from, to: the streams of a MOVE, else NULL; EINVAL, ENOMEM */
void ml_feed_drop_refused(struct ml_feed *feed, const char *id);			/* the refused changes of an account but the sends */
int ml_feed_keep(struct ml_feed *feed, struct ml_kept *kept);				/* takes it; ENOMEM: it stays the caller's */
int ml_feed_send(struct ml_feed *feed, struct ml_letter *letter);			/* takes it; ENOMEM: it stays the caller's */
int ml_feed_send_ask(struct ml_feed *feed, unsigned what, const char *id, const char *uuid);	/* ML_SEND_*; EINVAL, ENOMEM */
int ml_feed_draft_open(struct ml_feed *feed, const char *id, const char *uuid);		/* ENOMEM */
int ml_feed_busy(struct ml_feed *feed);							/* 1: something asked is still to be done */
int ml_feed_take(struct ml_feed *feed, struct ml_feed_news *news);			/* 1: one taken */
void ml_feed_close(struct ml_feed *feed);

#endif
