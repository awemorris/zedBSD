/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * How far one message to send has come, as the account's table holds it under
 * k/send/<uuid>.  mailsync writes it while it sends (send.h); Mail reads it
 * to say in the Outbox what became of a message.
 */

#ifndef MAILSYNC_STAGE_H
#define MAILSYNC_STAGE_H

#include "userland/desktop/libonline/db.h"

#include <stdint.h>

/* The stages of a send. */
#define MAIL_STAGE_NONE		0U
#define MAIL_STAGE_DRAFT	1U	/* the service has a draft of it */
#define MAIL_STAGE_SEND		2U	/* the last request was made, or is about to be */
#define MAIL_STAGE_SENT		3U	/* it was accepted; only the copy into Sent is left */

/* The version of the records. */
#define MAIL_STAGE_VERSION	1

/* Room of a record's key: "k/send/" and a uuid. */
#define MAIL_STAGE_KEY_ROOM	(sizeof("k/send/") + 36U)

struct mail_stage {
	unsigned stage;
	char *draft;		/* the service's id of the draft, or NULL; owned */
	unsigned attached;	/* how many files the draft has got */
	int64_t since;		/* when SEND was last written */
	int maybe;		/* it may have arrived: once 1, always 1 */
	int told;		/* the user was told that it could not be sent */
	unsigned copies;	/* the tries of the copy that failed */
};

/* The record. */
void mail_stage_clear(struct mail_stage *stage);
int mail_stage_read(struct ol_db *db, const char *uuid, struct mail_stage *stage);	/* ENOENT; EINVAL, ENOTSUP: there, but not to be read */

/* For the writer of the record. */
int mail_stage_key(const char *uuid, char key[MAIL_STAGE_KEY_ROOM]);	/* EINVAL: not a uuid */
const char *mail_stage_word(unsigned stage);				/* NULL: not written */
int mail_stage_uuid_shaped(const char *text);

#endif
