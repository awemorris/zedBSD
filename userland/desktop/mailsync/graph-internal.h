/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the Microsoft Graph adapter share: its state and how a
 * request is made.
 */

#ifndef MAILSYNC_GRAPH_INTERNAL_H
#define MAILSYNC_GRAPH_INTERNAL_H

#include "userland/desktop/mailsync/remote.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mediastorage/json.h"

#include <stddef.h>

/* The fields of a message that are asked for. */
#define MG_SELECT	"$select=id,subject,from,sender,toRecipients,ccRecipients,receivedDateTime,isRead,isDraft,hasAttachments,internetMessageId,bodyPreview,parentFolderId"

/* The largest message one request takes: its base64 and the rest stay under Graph's 4 MB. */
#define MG_SEND_MIME_MAX	2900000U

/* The most bytes of an answer that is read and thrown away. */
#define MG_DISCARD_MAX	(64ULL * 1024ULL * 1024ULL)

/* What the adapter keeps for one account. */
struct mg_state {
	char *base;	/* the service's address, without a slash at the end */
};

/* The service's address and the rest of a URL. */
int mg_url(const struct mail_line *line, char *url, size_t room, const char *format, ...);	/* EMSGSIZE */

/* A GET with the head every request of Graph needs; url stays the caller's while the call lasts. */
void mg_call_begin(const struct mail_line *line, struct ol_call *call, const char *url, unsigned flags);

/* What a body is. */
#define MG_BODY_JSON	0U
#define MG_BODY_MIME	1U	/* text/plain: a message in base64 */

/* Makes the call one that writes; after mg_call_begin.  The bytes are the caller's until the call ends. */
void mg_call_write(struct ol_call *call, const char *method, unsigned type, const void *body, size_t length);

/* struct mail_remote's read, move, remove and where (graph-write.c). */
void mg_read(struct mail_line *line, const char *stream, const char *id, int read, struct ol_outcome *outcome);
void mg_move(struct mail_line *line, const char *stream, const char *id, const struct mb_folder *to, char **new_id, struct ol_outcome *outcome);
void mg_remove(struct mail_line *line, const char *stream, const char *id, struct ol_outcome *outcome);
void mg_where(struct mail_line *line, const char *stream, const char *id, char now[MB_STREAM_ROOM], struct ol_outcome *outcome);

/* struct mail_remote's sender (graph-send.c). */
extern const struct mail_sender mg_sender;

/* The address of a request about one message: tail follows its id. */
int mg_message_url(const struct mail_line *line, const char *id, const char *tail, char *url, size_t room);

/* The message without its attachments; not 0: refused with no request (graph-attach.c). */
int mg_attach_rest(const char *raw, size_t length, char **rest, size_t *rest_length, struct ol_outcome *outcome);

/* Adds the attachments to the stage's draft; 1: the draft must be made again (graph-attach.c). */
int mg_attach(struct mail_line *line, struct mail_sending *sending, const struct ol_change *change, const char *raw, size_t length, int fresh, struct mail_stage *stage, struct ol_outcome *outcome);

/* One GET.  *root is the caller's JSON object on OL_DONE, else NULL; the reply's body is released here. */
void mg_get(struct mail_line *line, const char *url, unsigned flags, struct mj_value **root, struct ol_outcome *outcome);

/* struct mail_remote's page: one page of a folder's messages (graph-read.c). */
void mg_page(struct mail_line *line, const struct mb_folder *folder, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);

/* struct mail_remote's body (graph-fetch.c). */
void mg_body(struct mail_line *line, const char *id, int output, struct ol_outcome *outcome);

/* struct mail_remote's search (graph-fetch.c). */
void mg_search(struct mail_line *line, const char *text, int64_t serial, struct ol_batch *batch, int *more, struct ol_outcome *outcome);

#endif
