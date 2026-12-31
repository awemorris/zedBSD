/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Stands in for the feed of the accounts the resident keeps, for the host
 * tests of Mail's window that are about its accounts by hand: the directory
 * of the resident's mail is unknown and no feed opens, so the window shows
 * only what the test gives it.
 */

#include "userland/desktop/libonline/words.h"
#include "userland/desktop/mailer/feed.h"

#include <errno.h>
#include <string.h>

/*
 * Says that the directory of a kind of data is not known.
 */
int
ol_kind_directory(
	const char *kind,
	char *path,
	size_t size)
{
	(void)kind;
	(void)path;
	(void)size;

	/* There is no resident here. */
	return ENOSYS;
}

/*
 * Opens no feed.
 */
int
ml_feed_open(
	const char *directory,
	int (*ready)(void *context),
	void *context,
	struct ml_feed **feed)
{
	(void)directory;
	(void)ready;
	(void)context;

	/* There is no feed. */
	*feed = NULL;
	return ENOSYS;
}

/*
 * Takes the folder shown; there is no one to tell.
 */
void
ml_feed_show(
	struct ml_feed *feed,
	const char *id,
	const char *stream)
{
	(void)feed;
	(void)id;
	(void)stream;
}

/*
 * Takes the body wanted; there is no one to ask.
 */
void
ml_feed_body(
	struct ml_feed *feed,
	const char *id,
	const char *key)
{
	(void)feed;
	(void)id;
	(void)key;
}

/*
 * Takes whether the window is in front; there is no one to tell.
 */
void
ml_feed_front(
	struct ml_feed *feed,
	int front)
{
	(void)feed;
	(void)front;
}

/*
 * Takes Get Mail; there is no one to ask.
 */
void
ml_feed_sync(
	struct ml_feed *feed)
{
	(void)feed;
}

/*
 * Takes a change of a message; there is no resident's mail to change.
 */
int
ml_feed_change(
	struct ml_feed *feed,
	unsigned change,
	const char *id,
	const char *key,
	const char *from,
	const char *to)
{
	(void)feed;
	(void)change;
	(void)id;
	(void)key;
	(void)from;
	(void)to;
	return EINVAL;
}

/*
 * Takes the refused changes to discard; there are none.
 */
void
ml_feed_drop_refused(
	struct ml_feed *feed,
	const char *id)
{
	(void)feed;
	(void)id;
}

/*
 * Has nowhere to keep a draft; it stays the caller's.
 */
int
ml_feed_keep(
	struct ml_feed *feed,
	struct ml_kept *kept)
{
	(void)feed;
	(void)kept;
	return ENOMEM;
}

/*
 * Sends nothing.
 */
int
ml_feed_send(
	struct ml_feed *feed,
	struct ml_letter *letter)
{
	(void)feed;
	(void)letter;
	return ENOMEM;
}

/*
 * Asks nothing of a message of the Outbox.
 */
int
ml_feed_send_ask(
	struct ml_feed *feed,
	unsigned what,
	const char *id,
	const char *uuid)
{
	(void)feed;
	(void)what;
	(void)id;
	(void)uuid;
	return ENOMEM;
}

/*
 * Has no draft to read back.
 */
int
ml_feed_draft_open(
	struct ml_feed *feed,
	const char *id,
	const char *uuid)
{
	(void)feed;
	(void)id;
	(void)uuid;
	return ENOMEM;
}

/*
 * Has nothing left to do.
 */
int
ml_feed_busy(
	struct ml_feed *feed)
{
	(void)feed;
	return 0;
}

/*
 * Has no news.
 */
int
ml_feed_take(
	struct ml_feed *feed,
	struct ml_feed_news *news)
{
	(void)feed;

	/* Nothing to take. */
	memset(news, 0, sizeof(*news));
	return 0;
}

/*
 * Closes nothing.
 */
void
ml_feed_close(
	struct ml_feed *feed)
{
	(void)feed;
}

/*
 * Leaves a body empty; no body ever arrives here.
 */
void
mr_body_clear(
	struct mr_body *body)
{
	/* No body holds memory. */
	if (body != NULL)
		memset(body, 0, sizeof(*body));
}
