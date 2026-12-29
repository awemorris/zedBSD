/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Microsoft Graph's JSON of mail as the records of an account's table: one
 * message and its changes, one folder, the links a page goes on with, and
 * text made fit for a URL.  Neither the network nor a file is used here.
 */

#ifndef MAILSYNC_GRAPH_JSON_H
#define MAILSYNC_GRAPH_JSON_H

#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mediastorage/json.h"

/* The longest id of a message or a folder that is used. */
#define MG_ID_MAX 1024U

/* One element of a page of messages. */
int mg_message_id(struct mj_value *json, const char **id, int *removed);	/* EINVAL: none that can be used; id is json's */

/*
 * Lays the fields json has over item; the others stay.  whole tells that the
 * element says enough for a message not known yet: it has a date or a subject.
 * folder is the id of the folder it is in, the caller's, or NULL.
 */
int mg_message_read(struct mj_value *json, struct mb_item *item, int *whole, char **folder);	/* EINVAL: item is as it was; ENOMEM */

/* One element of a list of folders.  parent_id is json's, or NULL; children: how many it has inside. */
int mg_folder_read(struct mj_value *json, struct mb_folder *folder, const char **parent_id, int64_t *children);	/* EINVAL, ENOMEM */

/* Where a page goes on, or the mark for the next time.  Both are the caller's; at most one is set. */
int mg_links(struct mj_value *page, const char *base, char **next, char **delta);	/* EBADMSG: a link to somewhere else */

/* Text of a user or a service, made fit for a URL. */
int mg_encode(const char *text, char *encoded, size_t room);			/* all but A-Z a-z 0-9 - . _ ~ as %XX; EMSGSIZE */
int mg_search_words(const char *text, char *encoded, size_t room);		/* "text" in quotes, encoded; EINVAL: nothing to look for */

#endif
