/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of Mail that wait for the service, how they lie over a message,
 * and the marks the resident leaves in an account's table: where a message
 * moved, how far its body is, and the last search.  Mail's window and
 * mailsync both use these.
 *
 * A missing argument or a key of a wrong shape gives EINVAL, and on failure
 * the outputs are empty.
 */

#ifndef MAILSYNC_WAITING_H
#define MAILSYNC_WAITING_H

#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/mailsync/mailbox.h"

#include <stddef.h>
#include <stdint.h>

/* What a waiting change does (ol_change.op). */
#define MB_OP_READ 1U
#define MB_OP_MOVE 2U
#define MB_OP_REMOVE 3U		/* for good: only what is in the trash */
#define MB_OP_SEND 4U

/* How far the body of a message is. */
#define MB_BODY_NOT_ASKED 0U
#define MB_BODY_ASKED 1U
#define MB_BODY_THERE 2U
#define MB_BODY_TEXT 3U		/* its words only; the rest is on its way */
#define MB_BODY_FAILED 4U

/* A message to send.  The texts are the caller's. */
struct mb_letter {
	const char *message_id;
	const char *from;
	const char *const *to;		/* every receiver's address, those of cc too */
	size_t to_count;
	const char *subject;
	const char *reply_key;		/* the message it answers, or NULL */
	const char *draft;		/* the uuid of the draft it was written in, or NULL */
};

/* The last search asked of the service. */
struct mb_found {
	int64_t serial;			/* its results are under k/found/<serial>/ */
	char *text;
	char *word;			/* why it failed, or NULL */
	int done;
	int more;			/* the service has more than is here */
};

/* A new random uuid (version 4), in lower case. */
int mb_uuid_new(char uuid[37]);

/*
 * The changes the window stores.  The change is filled from empty (what it
 * held before is not released), and is the caller's: ol_change_clear.
 */
int mb_change_read(const char *key, int read, struct ol_change *change);
int mb_change_move(const char *key, const char *from_stream, const char *to_stream, struct ol_change *change);
int mb_change_remove(const char *key, struct ol_change *change);
int mb_change_send(const struct mb_letter *letter, struct ol_change *change);	/* EMSGSIZE: too many receivers */
int mb_change_join(struct ol_change *earlier, const struct ol_change *later);	/* 1: earlier holds both; 0: earlier is as it was */
int mb_change_move_to(const struct ol_change *change, char to[MB_STREAM_ROOM]);	/* EINVAL: no move */

/*
 * Lays the changes that wait for one message over it, in their order.  stream
 * is the folder the message is in, and becomes the one it is moved to; hidden
 * tells that it is being removed.
 */
int mb_overlay(struct mb_item *item, char stream[MB_STREAM_ROOM], int *hidden, const struct ol_change *const *changes, size_t count);

/* Where a message went: its new key, or the same one when it did not move. */
int mb_moved_follow(struct ol_db *db, const char *key, char now[MB_KEY_ROOM]);
int mb_moved_put(struct ol_batch *batch, const char *key, const char *now);

/* Its body.  word is why it failed, "" for none; opened: when the user last asked for it. */
int mb_body_state_read(struct ol_db *db, const char *key, unsigned *state, char word[33], int64_t *opened);
int mb_body_state_put(struct ol_batch *batch, const char *key, unsigned state, const char *word, int64_t opened);

/* The last search and its results. */
int mb_found_read(struct ol_db *db, struct mb_found *found);
int mb_found_put(struct ol_batch *batch, const struct mb_found *found);
void mb_found_clear(struct mb_found *found);
int mb_found_key(int64_t serial, const char *key, char *found_key, size_t room);	/* k/found/<serial>/<key>; its value is a message's record */
int mb_found_forget(struct ol_db *db, struct ol_batch *batch, int64_t serial);	/* the results of all other serials */

/* Which change sent a draft: k/sent-draft/<the draft's uuid>. */
int mb_sent_draft_put(struct ol_batch *batch, const char *draft, const char *uuid, int64_t at);
int mb_sent_draft_read(struct ol_db *db, const char *draft, char uuid[37], int64_t *at);	/* ENOENT */

#endif
