/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Mail's window reads of one account the resident keeps: the folders
 * and the messages of one of them as they are to be shown, with the changes
 * that still wait laid over them, the body of a message, the drafts on this
 * computer and the messages that are still to be sent.
 *
 * Nothing here writes the account's directory, uses the network or a window.
 * A reader is used by one thread; what it gives belongs to the caller and
 * holds no part of the reader.
 */

#ifndef MAILER_ACCOUNT_READ_H
#define MAILER_ACCOUNT_READ_H

#include "userland/desktop/libonline/pending.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/stage.h"
#include "userland/desktop/mailsync/waiting.h"
#include "userland/desktop/mailer/mail.h"

#include <stddef.h>

/* What waits for a message. */
#define MR_WAITING		1U	/* a change that is not sent yet is laid over it */
#define MR_REFUSED		2U	/* a change of it was refused; it is as the service has it */
#define MR_DRAFT		8U	/* a draft on this computer: its key is "d/<uuid>" */
#define MR_SENDING		16U	/* a message still to be sent: its key is "s/<uuid>"; with MR_REFUSED, not sent unless the user says so */
#define MR_MOVING		32U	/* a draft made of a message of the Outbox, not yet to be opened */

/* The stream of the drafts of an account that has no folder of them (not a folder's 16 hex digits). */
#define MR_LOCAL_DRAFTS		"drafts-here"

/* The stream of the messages that are still to be sent (not a folder's 16 hex digits). */
#define MR_OUTBOX		"outbox"

/* How a message that is still to be sent stands. */
#define MR_SEND_WAITS		0U	/* it waits to be sent */
#define MR_SEND_AT_WORK		1U	/* it is being sent now */
#define MR_SEND_CHECKS		2U	/* whether it was sent is being looked for */
#define MR_SEND_BLOCKED		3U	/* it is not sent unless the user says so */

/*
 * One message that is not at the service yet, as the Outbox shows it.  The
 * texts are owned; detail is what Details and its Copy show, or NULL.
 */
struct mr_send {
	uint64_t seq;			/* 0: the resident has not taken it yet */
	char uuid[37];
	unsigned state;			/* MR_SEND_* */
	int unsure;			/* it may have arrived already */
	char word[17];			/* why it was not sent; "" for none */
	char *detail;
	char *to;			/* "a@example.com, b@example.com" */
	char *subject;
	int64_t added;			/* when it was put to be sent */
};

/*
 * One message as it is to be shown.  The key is the one the table has it
 * under (i/<stream>/<id>), also when a waiting change shows it in another
 * folder: a new change names it, and its body's file is named after it.
 */
struct mr_line {
	char *key;
	struct mb_item item;
	unsigned marks;		/* MR_* */
};

/*
 * An account as it is to be shown, with the messages of one folder.  It is
 * never changed once made; a new one is made when something changed.
 */
struct mr_view {
	struct ol_card card;
	unsigned can;			/* MB_CAN_* */
	struct mb_folder *folders;	/* unread: with what waits */
	size_t folder_count;
	char stream[MB_STREAM_ROOM];	/* whose messages these are; "": none asked */
	struct mr_line *lines;		/* the newest first */
	size_t count;
	size_t refused;			/* changes of reading, moving and removing that were refused */
	size_t unsent;			/* messages that are not sent unless the user says so */
	struct mr_send *sends;		/* to be sent, in the Outbox's order */
	size_t send_count;
	struct mb_draft *drafts;	/* on this computer, the newest saved first */
	unsigned char *draft_moving;	/* one for each of drafts: 1 while the message it was made of is still being taken out of the Outbox */
	size_t draft_count;
	char (*going)[37];		/* drafts that were sent: they are to be removed */
	size_t going_count;
};

/*
 * The body of a message.  parsed holds something only for MB_BODY_THERE and
 * MB_BODY_TEXT, and is released by mr_body_clear.
 */
struct mr_body {
	unsigned state;			/* MB_BODY_* */
	char word[33];			/* why it failed; "" for none */
	struct ml_parsed parsed;
};

struct mr_reader;			/* one thread's */

int mr_reader_open(const char *directory, const struct ol_card *card, struct mr_reader **reader);	/* directory: the account's; ENOENT, ENOTSUP, ENOMEM and errors of the table */
int mr_reader_read(struct mr_reader *reader, const char *stream, struct mr_view **view);		/* the caller's; NULL: nothing changed since the last one of this stream */
int mr_reader_body(struct mr_reader *reader, const char *key, struct mr_body *body);			/* follows a message that was moved */
int mr_reader_send_body(struct mr_reader *reader, const char *uuid, struct mr_body *body);		/* a message still to be sent, of the last view; ENOENT: it is gone */
int mr_reader_draft_state(struct mr_reader *reader, struct mb_draft *draft, unsigned *state);		/* MB_DRAFT_*; marks it unsure when it may have been sent */
int mr_send_raw(const char *directory, const char *uuid, const char *payload, char **raw, size_t *length);	/* a message still to be sent, as it is sent; the caller's; ENOENT: nowhere */
void mr_reader_close(struct mr_reader *reader);
void mr_view_free(struct mr_view *view);
void mr_body_clear(struct mr_body *body);

#endif
