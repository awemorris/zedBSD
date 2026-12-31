/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages being written for an account, in drafts/ of its directory:
 * <uuid>.json holds the text and names the attached files, whose bytes are
 * in <uuid>.<number>.  A draft is stored so that stopping at any point leaves
 * the one before or the new one, never one with other bytes attached.  Mail's
 * window writes them and mailsync reads them, so both tell what a draft is by
 * the same rules.
 *
 * Functions return 0 or an errno value; EINVAL for a missing argument or a
 * uuid or number of a wrong shape.
 */

#ifndef MAILSYNC_DRAFT_H
#define MAILSYNC_DRAFT_H

#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"

#include <stddef.h>
#include <stdint.h>

/* One file attached to a draft; its bytes are in drafts/<uuid>.<number>. */
struct mb_draft_file {
	unsigned number;
	char *name;
	char *type;
	int64_t size;
};

/* A message being written.  The texts are owned, NULL when empty. */
struct mb_draft {
	char uuid[37];		/* "": not stored yet */
	char *to;		/* as written, not yet looked at */
	char *cc;
	char *subject;
	char *body;
	char *reply_id;		/* the Message-ID it answers */
	char *reply_key;	/* and that message's key */
	struct mb_draft_file *files;
	size_t file_count;
	unsigned next_number;	/* of the next file, from 1; not written: read takes it from the files */
	int64_t saved;
	int unsure;		/* it may have been sent already */
	char from_change[37];	/* the send it is being taken back from, or "" */
	char send_uuid[37];	/* a send of it that may be there already, or "" */
	uint64_t send_mark;	/* what was written in that one, as the window marks it */
	char send_draft[37];	/* the draft that one names */
};

/* What a draft is, next to the changes that wait. */
#define MB_DRAFT_MINE	0U
#define MB_DRAFT_MOVING	1U	/* still the send's */
#define MB_DRAFT_GOING	2U	/* sent, or being sent: may be taken away */

/* directory: the account's. */
void mb_draft_init(struct mb_draft *draft);
void mb_draft_clear(struct mb_draft *draft);
int mb_draft_new_file(struct mb_draft *draft, const char *name, const char *type, size_t length, unsigned *number);	/* in memory only; gives a uuid when there is none; EMSGSIZE: too many, or too much */
int mb_draft_put_file(const char *directory, const char *uuid, unsigned number, const void *bytes, size_t length);	/* its bytes, before the draft that tells of it is stored */
int mb_draft_store(const char *directory, struct mb_draft *draft);	/* gives a uuid when there is none; ENOENT: the account is gone */
int mb_draft_read(const char *directory, const char *uuid, struct mb_draft *draft);	/* EIO: damaged, ENOTSUP: a newer version's */
int mb_draft_parse(const void *bytes, size_t length, const char *uuid, struct mb_draft *draft);	/* a draft file's text already read; its files are not looked at */
int mb_draft_file_bytes(const char *directory, const struct mb_draft *draft, size_t index, unsigned char **bytes, size_t *length);
int mb_draft_remove(const char *directory, const char *uuid);
int mb_drafts_read(const char *directory, struct mb_draft **drafts, size_t *count, size_t *damaged);	/* the newest first */
void mb_drafts_free(struct mb_draft *drafts, size_t count);
void mb_drafts_sweep(const char *directory);

int mb_draft_state(struct ol_db *db, const struct ol_change *changes, size_t count, const struct mb_draft *draft, unsigned *state, int *unsure);	/* changes: all that wait */

/*
 * What all drafts of an account look like: a SHA-256 in hex over the name,
 * size and SHA-256 of every file of drafts/ in the order of their names.
 * One who has read the files gathers the same from what was read.
 */
struct mb_prints;
int mb_drafts_mark(const char *directory, char mark[65]);
int mb_prints_new(struct mb_prints **prints);
int mb_prints_add(struct mb_prints *prints, const char *name, const void *bytes, size_t length);
int mb_prints_mark(struct mb_prints *prints, char mark[65]);
void mb_prints_free(struct mb_prints *prints);

#endif
