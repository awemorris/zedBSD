/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The records Mail's resident writes into an account's table and Mail's window
 * reads, and the keys they stand under.  Neither the network nor a window is
 * used here.
 */

#ifndef MAILSYNC_MAILBOX_H
#define MAILSYNC_MAILBOX_H

#include "userland/desktop/libonline/db.h"

#include <stddef.h>
#include <stdint.h>

/* The version of the records written here. */
#define MB_RECORD_VERSION	1

/* Limits of a record, in bytes and in things. */
#define MB_NAME_MAX		255U
#define MB_ADDRESS_MAX		320U
#define MB_SUBJECT_MAX		1000U
#define MB_PREVIEW_MAX		1020U
#define MB_MESSAGE_ID_MAX	998U
#define MB_THREAD_MAX		128U
#define MB_LABEL_MAX		255U
#define MB_LABELS_MAX		100U
#define MB_PEOPLE_MAX		50U
#define MB_FOLDER_ID_MAX	1024U
#define MB_FOLDERS_MAX		2000U

/* Room of a stream's name and of an item's key, with their end. */
#define MB_STREAM_ROOM		17
#define MB_KEY_ROOM		481

/* The files of a body. */
#define MB_BODY_WHOLE		0U	/* the message as it came (.eml) */
#define MB_BODY_WORDS		1U	/* its words alone (.txt) */

/* What the service can do with a message. */
#define MB_CAN_REMOVE		1U	/* delete for good, from the trash */
#define MB_CAN_MOVE		2U
#define MB_CAN_SEARCH		4U

/* The part a folder plays; NONE for the user's own folders. */
enum mb_role {
	MB_ROLE_NONE,
	MB_ROLE_INBOX,
	MB_ROLE_SENT,
	MB_ROLE_DRAFTS,
	MB_ROLE_ARCHIVE,
	MB_ROLE_TRASH,
	MB_ROLE_JUNK
};

/*
 * One person of a message.  Both texts are owned; NULL when empty.
 */
struct mb_person {
	char *name;
	char *address;
};

/*
 * One message of an account, as the table holds it under i/<stream>/<id>.
 *
 * Every text is owned and NULL when there is none; mb_item_clear releases
 * them.
 */
struct mb_item {
	struct mb_person from;
	struct mb_person *to;
	struct mb_person *cc;
	size_t to_count;
	size_t cc_count;
	int64_t more;			/* receivers that were left out */
	char *subject;
	char *message_id;
	char *preview;
	char *thread;			/* the service's name of the conversation */
	char **labels;			/* the folders it is in, where one message is in several */
	size_t label_count;
	int64_t date;			/* seconds; 0: not known */
	int64_t size;			/* bytes; -1: not known */
	int read;
	int draft;
	int file;			/* it carries a file */
};

/*
 * One folder of an account, as the table holds it under k/folder/<stream>.
 */
struct mb_folder {
	char stream[MB_STREAM_ROOM];	/* from id; not written */
	char *id;
	char *name;
	char parent[MB_STREAM_ROOM];	/* the stream of the folder it is in; "": none */
	enum mb_role role;
	int64_t unread;			/* -1: not told */
};

/* Text of a service, made fit for a record: valid UTF-8 without controls, at most most bytes. */
int mb_text_clean(const char *bytes, size_t length, size_t most, char **text);

/* Names in the table's keys, and the files of a body. */
int mb_stream(const char *folder_id, char stream[MB_STREAM_ROOM]);
int mb_key(const char *stream, const char *id, char key[MB_KEY_ROOM]);			/* EMSGSIZE: the id is too long for a key */
int mb_key_split(const char *key, char stream[MB_STREAM_ROOM], char *id, size_t room);
int mb_body_path(const char *directory, const char *key, unsigned what, char *path, size_t room);

/*
 * Messages.
 *
 * mb_item_read does not release what the item held before: the caller passes
 * an item that is initialized or cleared.  On failure the item is left as
 * mb_item_init leaves it.  The value is the record itself, without the head
 * the resident's sync puts before an item (ol_item_get takes it off).
 */
void mb_item_init(struct mb_item *item);
void mb_item_clear(struct mb_item *item);
int mb_item_read(const void *value, size_t length, struct mb_item *item);		/* ENOTSUP: a newer version's; EINVAL, EMSGSIZE, ENOMEM */
int mb_item_write(const struct mb_item *item, char **value, size_t *length);		/* the value is the caller's */

/*
 * Folders: those of a role first, in the order of enum mb_role, then the
 * others by name.
 *
 * mb_folders_put only fills the batch; the caller commits it, with other
 * records if it likes.  The mail of a folder that is gone is forgotten by the
 * caller too (ol_sync_forget), before it commits the removal of the folder's
 * record.
 */
int mb_folders_read(struct ol_db *db, struct mb_folder **folders, size_t *count);
int mb_folders_put(struct ol_db *db, struct ol_batch *batch, const struct mb_folder *folders, size_t count);
void mb_folders_free(struct mb_folder *folders, size_t count);

/* What the service can do; 0 when nothing is told yet. */
int mb_can_read(struct ol_db *db, unsigned *can);
int mb_can_put(struct ol_batch *batch, unsigned can);

#endif
