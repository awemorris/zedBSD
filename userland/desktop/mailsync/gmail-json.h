/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Gmail's JSON of one message as the record of an account's table, and which
 * of the account's folders the message is in.  A label is a folder; a message
 * with no label of the service's own places is in the archive.  Neither the
 * network nor a file nor a clock is used here.
 */

#ifndef MAILSYNC_GMAIL_JSON_H
#define MAILSYNC_GMAIL_JSON_H

#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mediastorage/json.h"

#include <stddef.h>
#include <stdint.h>

/* The longest id of a message or a label that is used. */
#define GM_ID_MAX	256U

/* The folder of the messages that are in none of the service's own places. */
#define GM_ARCHIVE	"archive"

/* One message as the service tells it. */
struct gm_message {
	char *id;
	char **labels;		/* the ids of its labels */
	size_t label_count;
	int64_t history;	/* the last change it had; 0: not told */
	struct mb_item item;
};

int gm_message_read(struct mj_value *json, struct gm_message *message);	/* EINVAL: no id that can be used; ENOMEM; the caller clears it on 0 */
void gm_message_clear(struct gm_message *message);
int gm_message_copy(const struct gm_message *from, struct gm_message *to);	/* ENOMEM: to holds nothing */
int gm_message_has(const struct gm_message *message, const char *label);
int gm_message_in(const struct gm_message *message, const char *folder_id);

/* Whether a text can be the name of a message, a label or a page in a URL as it is. */
int gm_id_good(const char *id);

/* A list of people as a header has it; both are the caller's. */
int gm_people_read(const char *text, struct mb_person **people, size_t *count);

#endif
