/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The message being written for an account the resident keeps, so that it
 * is not lost: what it looks like, when it is to be kept, and the copy that
 * is handed to the feed's thread (struct ml_kept) to be stored as a draft;
 * and the message made of it to be sent (struct ml_letter).
 *
 * A message being written for an account by hand is not kept.  Nothing here
 * reads or writes the disk.
 */

#include "mailer.h"
#include "mime-internal.h"

#include "userland/desktop/mailer/feed.h"
#include "userland/desktop/mailsync/draft.h"
#include "userland/desktop/mailsync/waiting.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The most receivers of one message, and the most bytes of one named in a notice. */
#define WRITING_RECEIVERS	50U
#define WRITING_SHOWN		64U

/* How long after the first change what is written is kept. */
#define WRITING_AFTER_US	((uint64_t)2000000)

/* FNV-1a of 64 bits: its start and its step. */
#define WRITING_SEED		UINT64_C(14695981039346656037)
#define WRITING_PRIME		UINT64_C(1099511628211)

static uint64_t writing_mark(const struct ml_view *view);
static uint64_t writing_mix(uint64_t mark, const void *bytes, size_t length);
static int writing_empty(const struct ml_view *view);
static struct ml_kept *writing_make(struct ml_view *view, int last);
static struct ml_kept *writing_removal(struct ml_view *view);
static int writing_diverge(struct ml_view *view);
static int writing_copy_draft(const struct ml_view *view, struct mb_draft *draft);
static int writing_text(const char *text, char **copy);
static void writing_queue(struct ml_view *view, struct ml_kept *kept);
static void writing_reset(struct ml_view *view);
static void writing_fill(struct ml_view *view);
static void writing_recall(struct ml_view *view);
static int writing_receivers(const struct ml_view *view, struct ml_letter *letter, char *notice, size_t room);
static int writing_address_check(const char *address, char *notice, size_t room);
static int writing_message_id(const char *raw, size_t length, char **message_id);

/*
 * Starts keeping the message now in the fields: for the account shown (by
 * hand: not kept), answering the message key (NULL for none).  The fields
 * are as they are to be at the start, so that opening and closing keeps
 * nothing.
 */
void
ml_view_writing_start(
	struct ml_view *view,
	const char *key)
{
	writing_reset(view);

	/* Only a message of the resident's account is kept. */
	if (view->online[0] == '\0')
		return;
	(void)snprintf(view->writing.id, sizeof(view->writing.id), "%s", view->online);

	/* The draft's name, which the window knows from the start (tried again when it is kept). */
	(void)mb_uuid_new(view->writing.draft.uuid);

	/* The message it answers; without memory the draft only forgets which. */
	if (key != NULL && key[0] != '\0')
		view->writing.draft.reply_key = strdup(key);
	view->writing.mark = writing_mark(view);
}

/*
 * Ends the writing: what is not yet kept is handed on as the last of it, or,
 * when everything was emptied, the draft is taken away.  Returns 1 when a
 * draft of this writing stands (it was kept at least once).
 */
int
ml_view_writing_leave(
	struct ml_view *view)
{
	struct ml_kept *kept;
	uint64_t mark;
	int empty;
	int stands;
	int error;

	/* Nothing is being written. */
	if (!view->composing)
		return 0;

	/* By hand, as before: the writing only closes. */
	if (view->writing.id[0] == '\0') {
		view->composing = 0;
		return 0;
	}

	/* One being sent has its draft stored by the thread already; keeping it again could bring back a sent one. */
	if (view->writing.sending) {
		ml_view_writing_sent(view);
		return 0;
	}

	/* One edited while an earlier version may wait to be sent is kept as another draft; without that it stays open. */
	empty = writing_empty(view);
	if (!empty) {
		error = writing_diverge(view);
		if (error != 0)
			return 0;
	}

	/* Emptied, or changed (or not yet known to be on the disk) since it was last kept. */
	kept = NULL;
	mark = writing_mark(view);
	if (empty) {
		if (view->writing.stored || view->writing.serial != 0U) {
			kept = writing_removal(view);
			if (kept == NULL)
				return 0;
		}
	} else if (mark != view->writing.mark || view->writing.serial > view->writing.done) {
		/* Without memory the writing stays open, so that nothing is lost. */
		kept = writing_make(view, 1);
		if (kept == NULL)
			return 0;
	}
	if (kept != NULL)
		writing_queue(view, kept);

	/* Whether there is a draft of it now. */
	stands = 0;
	if (!empty && view->writing.serial != 0U)
		stands = 1;

	/* The writing is let go. */
	view->composing = 0;
	writing_reset(view);
	kl_field_set(&view->to, "");
	kl_field_set(&view->cc, "");
	kl_field_set(&view->subject, "");
	kl_text_area_set(&view->body, "");
	view->reply_id[0] = '\0';
	ml_view_attach_clear(view);

	/* Succeeded: what is to be kept waits to be taken. */
	return stands;
}

/*
 * Makes what is to be kept of the writing once 2 seconds passed since the
 * first change that is not kept.  now makes the whole of it at once, with
 * every file's bytes, as if the window let go of it, changed or not.
 * Returns 1 when one was made.
 */
int
ml_view_writing_due(
	struct ml_view *view,
	uint64_t now_us,
	int now)
{
	struct ml_kept *kept;
	uint64_t mark;
	int empty;
	int error;

	/* Only a message of the resident's account that is being written, not one on its way. */
	if (!view->composing || view->writing.id[0] == '\0' || view->writing.sending)
		return 0;

	/* One whose account is gone is kept again only when it closes. */
	if (view->writing.gone && !now)
		return 0;

	/* One edited while an earlier version may wait to be sent is kept as another draft. */
	empty = writing_empty(view);
	if (!empty) {
		error = writing_diverge(view);
		if (error != 0)
			return 0;
	}

	/* Unchanged since it was last kept: the clock stops. */
	mark = writing_mark(view);
	if (mark == view->writing.mark && !now) {
		view->writing.changed_us = 0U;
		return 0;
	}

	/* The clock runs from the first change. */
	if (view->writing.changed_us == 0U)
		view->writing.changed_us = now_us;
	if (!now && now_us - view->writing.changed_us < WRITING_AFTER_US)
		return 0;

	/* Emptied: the draft goes, when there may be one.  Without memory it is tried again. */
	kept = NULL;
	if (!empty) {
		kept = writing_make(view, now);
		if (kept == NULL)
			return 0;
	} else if (view->writing.stored || view->writing.serial != 0U) {
		kept = writing_removal(view);
		if (kept == NULL)
			return 0;
		view->writing.stored = 0;
	}
	view->writing.mark = mark;
	view->writing.changed_us = 0U;
	if (kept == NULL)
		return 0;

	writing_queue(view, kept);

	/* Succeeded: one waits to be taken. */
	return 1;
}

/*
 * Reports how long from now until the writing is to be kept (ms), or -1
 * when nothing waits for the time.
 */
int
ml_view_writing_wait(
	const struct ml_view *view,
	uint64_t now_us)
{
	uint64_t due;

	if (!view->composing || view->writing.id[0] == '\0' || view->writing.gone || view->writing.sending || view->writing.changed_us == 0U)
		return -1;

	/* The time left, rounded up. */
	due = view->writing.changed_us + WRITING_AFTER_US;
	if (due <= now_us)
		return 0;

	/* Succeeded: the milliseconds. */
	return (int)((due - now_us) / 1000U) + 1;
}

/*
 * Takes the draft of the writing away, as the user asked (Delete Draft), and
 * closes the writing without keeping it.
 */
void
ml_view_writing_delete(
	struct ml_view *view)
{
	struct ml_kept *kept;

	if (!view->composing || view->writing.id[0] == '\0' || view->writing.sending)
		return;

	/* The draft to be taken away; without memory nothing changes and the user asks again. */
	kept = writing_removal(view);
	if (kept == NULL)
		return;
	writing_queue(view, kept);

	view->composing = 0;
	writing_reset(view);
	ml_view_attach_clear(view);
}

/*
 * A draft of the account id to be written again: it takes the draft and the
 * files (their bytes), which are left empty.  What was written before is
 * kept first.
 */
void
ml_view_write_draft(
	struct ml_view *view,
	const char *id,
	struct mb_draft *draft,
	struct ml_attachment *files)
{
	size_t index;

	/* What was being written is kept first. */
	(void)ml_view_writing_leave(view);
	writing_reset(view);
	ml_view_attach_clear(view);

	/* The draft, and its files as the attachments. */
	(void)snprintf(view->writing.id, sizeof(view->writing.id), "%s", id);
	view->writing.draft = *draft;
	mb_draft_init(draft);
	for (index = 0U; index < view->writing.draft.file_count && index < ML_ATTACH_MAX; index++) {
		view->attachments[index] = files[index];
		files[index].data = NULL;
		view->attachment_bytes += view->attachments[index].length;
		view->writing.given |= 1U << index;
	}
	view->attachment_count = index;
	writing_recall(view);

	/* The fields, and the draft as the one on the disk. */
	writing_fill(view);
	view->writing.stored = 1;
	view->writing.mark = writing_mark(view);
	view->composing = 1;
	view->opened = 1;
	view->adding = 0;
	ml_log("COMPOSE kind=draft");
}

/*
 * Brings back a writing that could not be kept as the window let go of it:
 * takes kept and its bytes.  Returns 0 when something else is being written
 * or the form of an account shows; kept is then still the caller's.
 */
int
ml_view_writing_restore(
	struct ml_view *view,
	struct ml_kept *kept,
	uint64_t now_us)
{
	const struct mb_draft_file *file;
	struct ml_attachment *attachment;
	size_t index;

	if (view->composing || view->adding)
		return 0;

	/* The draft and its files. */
	writing_reset(view);
	ml_view_attach_clear(view);
	(void)snprintf(view->writing.id, sizeof(view->writing.id), "%s", kept->id);
	view->writing.draft = kept->draft;
	mb_draft_init(&kept->draft);
	for (index = 0U; index < view->writing.draft.file_count && index < ML_ATTACH_MAX; index++) {
		file = &view->writing.draft.files[index];
		attachment = &view->attachments[index];
		(void)snprintf(attachment->name, sizeof(attachment->name), "%s", file->name);
		(void)snprintf(attachment->type, sizeof(attachment->type), "%s", file->type);
		attachment->data = kept->files[index].bytes;
		attachment->length = kept->files[index].length;
		kept->files[index].bytes = NULL;
		view->attachment_bytes += attachment->length;
	}
	view->attachment_count = index;
	writing_recall(view);

	/* Written again, and kept again in a while: nothing of it is known to be on the disk. */
	writing_fill(view);
	view->writing.stored = kept->stored;
	view->writing.serial = kept->serial;
	view->writing.mark = ~writing_mark(view);
	view->writing.changed_us = now_us;
	view->composing = 1;
	view->opened = 1;
	ml_kept_free(kept);

	/* Succeeded: the writing is back. */
	return 1;
}

/*
 * A draft of the writing could not be kept: it is kept again, with every
 * file, 2 seconds from now.
 */
void
ml_view_writing_failed(
	struct ml_view *view,
	uint64_t now_us)
{
	if (!view->composing || view->writing.id[0] == '\0')
		return;

	view->writing.given = 0U;
	view->writing.mark = ~writing_mark(view);
	view->writing.changed_us = now_us;
}

/*
 * Makes the message being written for an account of the resident into one to
 * send from address: its receivers checked, the message composed as it is
 * now, and a copy of the writing with every file's bytes to be stored as its
 * draft first.  The writing stays as it is.  The change keeps one uuid while
 * the writing is open, so that pressing Send again after a failure that may
 * have stored it cannot send it twice.  Returns 0 with *letter the caller's
 * (ml_letter_free), or EINVAL or ENOMEM with notice saying why.
 */
int
ml_view_letter(
	struct ml_view *view,
	const char *address,
	time_t now,
	struct ml_letter **letter,
	char *notice,
	size_t room)
{
	struct ml_account_config config;
	struct ml_letter *made;
	uint64_t mark;
	unsigned given;
	int error;

	/* Only a message of the resident's account being written. */
	*letter = NULL;
	(void)snprintf(notice, room, "The message could not be sent.");
	if (!view->composing || view->writing.id[0] == '\0')
		return EINVAL;

	/* The receivers, those of Cc too. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	error = writing_receivers(view, made, notice, room);
	if (error != 0) {
		ml_letter_free(made);
		return error;
	}

	/* The message, from the account's address, with its new Message-ID. */
	memset(&config, 0, sizeof(config));
	(void)snprintf(config.address, sizeof(config.address), "%s", address);
	error = ml_compose_with(&config, view->to.text, view->cc.text, view->subject.text, view->body.text, view->reply_id,
	    view->attachments, view->attachment_count, now, &made->raw, &made->length);
	if (error == 0)
		error = writing_message_id(made->raw, made->length, &made->message_id);
	if (error == 0)
		error = writing_text(address, &made->from);

	/* A version that may wait to be sent is looked for before this one is put. */
	mark = writing_mark(view);
	made->mark = mark;
	if (view->writing.send_unsure) {
		made->recheck = ML_RECHECK_SAME;
		if (mark != view->writing.send_mark)
			made->recheck = ML_RECHECK_CHANGED;
		made->unsure = 1;
		made->unsure_mark = view->writing.send_mark;
		memcpy(made->unsure_draft, view->writing.send_draft, sizeof(made->unsure_draft));
	}
	if (error == 0)
		error = writing_diverge(view);

	/* The uuid of the change, made once for this writing. */
	if (error == 0 && view->writing.send_uuid[0] == '\0')
		error = mb_uuid_new(view->writing.send_uuid);
	if (error != 0) {
		ml_letter_free(made);
		return error;
	}
	memcpy(made->uuid, view->writing.send_uuid, sizeof(made->uuid));

	/* The draft as it is now, with every file's bytes copied: the writing keeps its own. */
	given = view->writing.given;
	view->writing.given = 0U;
	made->kept = writing_make(view, 0);
	if (made->kept == NULL) {
		view->writing.given = given;
		ml_letter_free(made);
		return ENOMEM;
	}
	made->kept->last = 1;

	/* The draft stored before the send holds the writing as it is now. */
	view->writing.mark = mark;

	/* Succeeded: the caller's. */
	*letter = made;
	notice[0] = '\0';
	return 0;
}

/*
 * Frees a message to send (NULL is allowed).
 */
void
ml_letter_free(
	struct ml_letter *letter)
{
	size_t index;

	if (letter == NULL)
		return;

	/* The draft, the texts and the receivers. */
	ml_kept_free(letter->kept);
	for (index = 0U; index < letter->to_count; index++)
		free(letter->to[index]);
	free(letter->to);
	free(letter->from);
	free(letter->message_id);
	free(letter->raw);
	free(letter);
}

/*
 * The message being sent is on its way: the writing closes without being
 * kept, as the thread stored its draft and takes it away.
 */
void
ml_view_writing_sent(
	struct ml_view *view)
{
	view->composing = 0;
	writing_reset(view);
	kl_field_set(&view->to, "");
	kl_field_set(&view->cc, "");
	kl_field_set(&view->subject, "");
	kl_text_area_set(&view->body, "");
	view->reply_id[0] = '\0';
	ml_view_attach_clear(view);
}

/*
 * The message being written was not sent.  stored: its draft is on the disk
 * as the thread got it (serial), in the account or, when local, on this
 * computer; else it is kept again 2 seconds from now_us.
 */
void
ml_view_writing_unsent(
	struct ml_view *view,
	uint64_t now_us,
	unsigned long serial,
	int stored,
	int local)
{
	view->writing.sending = 0;
	if (!stored) {
		ml_view_writing_failed(view, now_us);
		return;
	}

	/* What is on the disk is the writing as it was sent. */
	view->writing.done = serial;
	view->writing.stored = 1;
	view->writing.changed_us = 0U;
	if (local) {
		view->writing.stored = 0;
		view->writing.gone = 1;
	}
}

/*
 * Takes whether a version of the writing may wait to be sent, as a send that
 * did not succeed told it.  When none does, as when an earlier version was
 * already sent, the next Send takes a new uuid, and the draft is kept again
 * 2 seconds from now_us without the send it noted.
 */
void
ml_view_writing_send_state(
	struct ml_view *view,
	const struct ml_feed_news *news,
	uint64_t now_us)
{
	view->writing.send_unsure = news->unsure;
	if (!news->unsure) {
		view->writing.send_uuid[0] = '\0';
		view->writing.send_draft[0] = '\0';
		view->writing.send_mark = 0U;
		view->writing.mark = ~writing_mark(view);
		view->writing.changed_us = now_us;
		return;
	}

	memcpy(view->writing.send_uuid, news->uuid, sizeof(view->writing.send_uuid));
	memcpy(view->writing.send_draft, news->unsure_draft, sizeof(view->writing.send_draft));
	view->writing.send_mark = news->mark;
}

/*
 * Takes the oldest of what is to be kept; NULL when nothing waits.  It is the
 * caller's (ml_kept_free).
 */
struct ml_kept *
ml_view_take_kept(
	struct ml_view *view)
{
	struct ml_kept *kept;

	kept = view->kept;
	if (kept == NULL)
		return NULL;

	view->kept = kept->next;
	kept->next = NULL;

	/* Succeeded: the caller owns it. */
	return kept;
}

/*
 * Puts back, as the oldest, what could not be handed on.
 */
void
ml_view_return_kept(
	struct ml_view *view,
	struct ml_kept *kept)
{
	kept->next = view->kept;
	view->kept = kept;
}

/*
 * Frees what is to be kept (NULL is allowed).
 */
void
ml_kept_free(
	struct ml_kept *kept)
{
	size_t index;

	if (kept == NULL)
		return;

	/* The bytes of its files. */
	if (kept->files != NULL) {
		for (index = 0U; index < kept->draft.file_count; index++)
			free(kept->files[index].bytes);
	}
	free(kept->files);
	mb_draft_clear(&kept->draft);
	free(kept);
}

/* What the writing looks like: a mark over its texts and its files. */
static uint64_t
writing_mark(
	const struct ml_view *view)
{
	const struct mb_draft_file *file;
	uint64_t mark;
	size_t index;

	mark = WRITING_SEED;
	mark = writing_mix(mark, view->to.text, view->to.length);
	mark = writing_mix(mark, view->cc.text, view->cc.length);
	mark = writing_mix(mark, view->subject.text, view->subject.length);
	mark = writing_mix(mark, view->body.text, view->body.length);

	/* Each file by its number, which no other file of the draft has. */
	for (index = 0U; index < view->writing.draft.file_count; index++) {
		file = &view->writing.draft.files[index];
		mark = writing_mix(mark, &file->number, sizeof(file->number));
	}

	return mark;
}

/* Adds bytes to a mark, their length first so that no two lists of texts give the same. */
static uint64_t
writing_mix(
	uint64_t mark,
	const void *bytes,
	size_t length)
{
	const unsigned char *at;
	size_t index;
	uint64_t count;

	/* The length. */
	count = (uint64_t)length;
	at = (const unsigned char *)&count;
	for (index = 0U; index < sizeof(count); index++)
		mark = (mark ^ at[index]) * WRITING_PRIME;

	/* The bytes. */
	at = bytes;
	for (index = 0U; index < length; index++)
		mark = (mark ^ at[index]) * WRITING_PRIME;

	return mark;
}

/* Whether nothing is written and nothing attached. */
static int
writing_empty(
	const struct ml_view *view)
{
	if (view->to.length != 0U || view->cc.length != 0U || view->subject.length != 0U)
		return 0;
	if (view->body.length != 0U || view->attachment_count != 0U)
		return 0;

	return 1;
}

/*
 * Makes the copy of the writing to be kept.  When last, the files' bytes
 * move out of the writing; else the bytes not yet given are copied.  NULL
 * without memory, and then nothing changes.
 */
static struct ml_kept *
writing_make(
	struct ml_view *view,
	int last)
{
	struct ml_kept *kept;
	struct ml_kept_file *file;
	size_t count;
	size_t index;
	unsigned bit;
	int error;

	/* A draft has a name before it is handed on. */
	if (view->writing.draft.uuid[0] == '\0') {
		error = mb_uuid_new(view->writing.draft.uuid);
		if (error != 0)
			return NULL;
	}

	/* The draft as it is now. */
	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL)
		return NULL;
	(void)snprintf(kept->id, sizeof(kept->id), "%s", view->writing.id);
	error = writing_copy_draft(view, &kept->draft);
	if (error != 0) {
		ml_kept_free(kept);
		return NULL;
	}

	/* One place for each file. */
	count = kept->draft.file_count;
	kept->files = calloc(count + 1U, sizeof(kept->files[0]));
	if (kept->files == NULL) {
		ml_kept_free(kept);
		return NULL;
	}

	/* The bytes: all of them when the window lets go, else those not given. */
	for (index = 0U; index < count && index < view->attachment_count; index++) {
		file = &kept->files[index];
		file->number = kept->draft.files[index].number;
		file->length = view->attachments[index].length;
		bit = 1U << index;
		if (last || (view->writing.given & bit) != 0U)
			continue;
		file->bytes = malloc(file->length + 1U);
		if (file->bytes == NULL) {
			ml_kept_free(kept);
			return NULL;
		}
		if (file->length != 0U)
			memcpy(file->bytes, view->attachments[index].data, file->length);
	}

	/* Nothing can fail from here: the bytes move when the window lets go. */
	for (index = 0U; last && index < count && index < view->attachment_count; index++) {
		kept->files[index].bytes = view->attachments[index].data;
		view->attachments[index].data = NULL;
	}
	for (index = 0U; index < count; index++)
		view->writing.given |= 1U << index;
	kept->last = last;
	kept->stored = view->writing.stored;
	view->writing.serial++;
	kept->serial = view->writing.serial;

	/* Succeeded: the caller's. */
	return kept;
}

/*
 * Gives an edited writing another draft name while a version of it may wait
 * to be sent: the draft that version names is taken away once the resident
 * has the version, and the edit must not go with it.
 */
static int
writing_diverge(
	struct ml_view *view)
{
	char uuid[37];
	uint64_t mark;
	int differs;
	int error;

	/* Only an edited one, still under the name the version has. */
	if (!view->writing.send_unsure)
		return 0;
	mark = writing_mark(view);
	if (mark == view->writing.send_mark)
		return 0;
	differs = strcmp(view->writing.draft.uuid, view->writing.send_draft);
	if (differs != 0)
		return 0;

	/* The new draft has nothing on the disk yet: every file is given again. */
	error = mb_uuid_new(uuid);
	if (error != 0)
		return error;
	memcpy(view->writing.draft.uuid, uuid, sizeof(view->writing.draft.uuid));
	view->writing.stored = 0;
	view->writing.given = 0U;
	view->writing.mark = ~mark;

	/* Succeeded: it is kept under its own name. */
	return 0;
}

/* Makes the request to take the draft of the writing away; NULL without memory. */
static struct ml_kept *
writing_removal(
	struct ml_view *view)
{
	struct ml_kept *kept;

	kept = calloc(1U, sizeof(*kept));
	if (kept == NULL)
		return NULL;

	/* The draft's name is all it needs. */
	(void)snprintf(kept->id, sizeof(kept->id), "%s", view->writing.id);
	mb_draft_init(&kept->draft);
	(void)snprintf(kept->draft.uuid, sizeof(kept->draft.uuid), "%s", view->writing.draft.uuid);
	kept->remove = 1;
	kept->last = 1;
	view->writing.serial++;
	kept->serial = view->writing.serial;

	/* Succeeded: the caller's. */
	return kept;
}

/* Copies the writing into a draft: its name, its texts and its files' names. */
static int
writing_copy_draft(
	const struct ml_view *view,
	struct mb_draft *draft)
{
	const struct mb_draft *kept;
	struct mb_draft_file *files;
	size_t count;
	size_t index;
	int error;

	kept = &view->writing.draft;
	mb_draft_init(draft);
	(void)snprintf(draft->uuid, sizeof(draft->uuid), "%s", kept->uuid);
	(void)snprintf(draft->from_change, sizeof(draft->from_change), "%s", kept->from_change);
	draft->next_number = kept->next_number;
	draft->unsure = kept->unsure;

	/* The send that may be there already: the writing's own, not the one of the draft as it was read. */
	if (view->writing.send_unsure) {
		memcpy(draft->send_uuid, view->writing.send_uuid, sizeof(draft->send_uuid));
		memcpy(draft->send_draft, view->writing.send_draft, sizeof(draft->send_draft));
		draft->send_mark = view->writing.send_mark;
	}

	/* The texts. */
	error = writing_text(view->to.text, &draft->to);
	if (error == 0)
		error = writing_text(view->cc.text, &draft->cc);
	if (error == 0)
		error = writing_text(view->subject.text, &draft->subject);
	if (error == 0)
		error = writing_text(view->body.text, &draft->body);
	if (error == 0)
		error = writing_text(view->reply_id, &draft->reply_id);
	if (error == 0)
		error = writing_text(kept->reply_key, &draft->reply_key);
	if (error != 0)
		return error;

	/* The files. */
	count = kept->file_count;
	if (count == 0U)
		return 0;
	files = calloc(count, sizeof(files[0]));
	if (files == NULL)
		return ENOMEM;
	draft->files = files;
	for (index = 0U; index < count; index++) {
		files[index].number = kept->files[index].number;
		files[index].size = kept->files[index].size;
		draft->file_count = index + 1U;
		files[index].name = strdup(kept->files[index].name);
		files[index].type = strdup(kept->files[index].type);
		if (files[index].name == NULL || files[index].type == NULL)
			return ENOMEM;
	}

	/* Succeeded: the draft is the writing. */
	return 0;
}

/* Copies a text; NULL for none, as a draft has it. */
static int
writing_text(
	const char *text,
	char **copy)
{
	*copy = NULL;
	if (text == NULL || text[0] == '\0')
		return 0;

	*copy = strdup(text);
	if (*copy == NULL)
		return ENOMEM;

	/* Succeeded. */
	return 0;
}

/* Puts what is to be kept after the others that wait to be taken. */
static void
writing_queue(
	struct ml_view *view,
	struct ml_kept *kept)
{
	struct ml_kept **link;

	for (link = &view->kept; *link != NULL; link = &(*link)->next) {
		/* Walks to the end. */
	}
	*link = kept;
	ml_log("DRAFT kept last=%d remove=%d", kept->last, kept->remove);
}

/* Forgets which draft is being written (its draft is freed). */
static void
writing_reset(
	struct ml_view *view)
{
	mb_draft_clear(&view->writing.draft);
	memset(&view->writing, 0, sizeof(view->writing));
	mb_draft_init(&view->writing.draft);
}

/*
 * Takes the receivers of To and Cc into the letter, each once: at least one,
 * at most 50, each with an @ and no space.  Returns EINVAL or ENOMEM with
 * notice saying why.
 */
static int
writing_receivers(
	const struct ml_view *view,
	struct ml_letter *letter,
	char *notice,
	size_t room)
{
	const char *lists[2];
	char (*addresses)[ML_TEXT_MAX];
	char **to;
	size_t list;
	size_t count;
	size_t index;
	size_t other;
	int found;
	int differs;
	int error;

	/* Room for one past the most, so that too many are seen. */
	to = calloc(WRITING_RECEIVERS + 1U, sizeof(*to));
	if (to == NULL)
		return ENOMEM;
	letter->to = to;
	addresses = calloc(WRITING_RECEIVERS + 1U, sizeof(*addresses));
	if (addresses == NULL)
		return ENOMEM;

	/* To, then Cc; one written twice counts once. */
	lists[0] = view->to.text;
	lists[1] = view->cc.text;
	error = 0;
	for (list = 0U; list < 2U && error == 0; list++) {
		count = 0U;
		error = ml_mime_address_list(lists[list], addresses, WRITING_RECEIVERS + 1U, &count);
		for (index = 0U; index < count && error == 0; index++) {
			found = 0;
			for (other = 0U; other < letter->to_count && !found; other++) {
				differs = strcasecmp(to[other], addresses[index]);
				found = differs == 0;
			}
			if (found)
				continue;
			error = writing_address_check(addresses[index], notice, room);
			if (error == 0 && letter->to_count >= WRITING_RECEIVERS)
				error = ENOSPC;
			if (error != 0)
				break;
			to[letter->to_count] = strdup(addresses[index]);
			if (to[letter->to_count] == NULL)
				error = ENOMEM;
			else
				letter->to_count++;
		}
	}
	free(addresses);

	/* Too many, or none. */
	if (error == ENOSPC) {
		(void)snprintf(notice, room, "A message can go to at most 50 people.");
		return EINVAL;
	}
	if (error != 0)
		return error;
	if (letter->to_count == 0U) {
		(void)snprintf(notice, room, "Write whom the message is to.");
		return EINVAL;
	}

	/* Succeeded: the receivers are the letter's. */
	return 0;
}

/* Whether an address has an @ and no space; EINVAL with a notice naming it (at most 64 bytes, whole characters). */
static int
writing_address_check(
	const char *address,
	char *notice,
	size_t room)
{
	const char *at;
	const char *space;
	char shown[WRITING_SHOWN + 1];
	size_t length;

	at = strchr(address, '@');
	space = strpbrk(address, " \t\r\n");
	if (at != NULL && space == NULL)
		return 0;

	length = strlen(address);
	if (length > WRITING_SHOWN) {
		length = WRITING_SHOWN;
		while (length > 0U && ((unsigned char)address[length] & 0xc0U) == 0x80U)
			length--;
	}
	memcpy(shown, address, length);
	shown[length] = '\0';
	(void)kl_tr_format(notice, room, kl_tr("\"{1}\" is not an address."), shown, (const char *)NULL);

	/* Not one to send to. */
	return EINVAL;
}

/* Gives the Message-ID written in the head of a composed message; ENOMEM. */
static int
writing_message_id(
	const char *raw,
	size_t length,
	char **message_id)
{
	const char *end;
	char value[ML_TEXT_MAX];
	size_t head;
	int found;

	/* The head ends at the first empty line. */
	end = strstr(raw, "\r\n\r\n");
	head = length;
	if (end != NULL)
		head = (size_t)(end - raw) + 2U;
	found = ml_mime_field(raw, head, "Message-ID", value, sizeof(value));
	if (!found)
		return EINVAL;

	*message_id = strdup(value);
	if (*message_id == NULL)
		return ENOMEM;

	/* Succeeded: the Message-ID of the message. */
	return 0;
}

/* Takes the send the draft notes, which the next Send is to look for first. */
static void
writing_recall(
	struct ml_view *view)
{
	const struct mb_draft *draft;

	draft = &view->writing.draft;
	if (draft->send_uuid[0] == '\0')
		return;

	view->writing.send_unsure = 1;
	view->writing.send_mark = draft->send_mark;
	memcpy(view->writing.send_uuid, draft->send_uuid, sizeof(view->writing.send_uuid));
	memcpy(view->writing.send_draft, draft->send_draft, sizeof(view->writing.send_draft));
}

/* Puts the draft's texts in the fields. */
static void
writing_fill(
	struct ml_view *view)
{
	const struct mb_draft *draft;
	const char *to;
	const char *cc;
	const char *subject;
	const char *body;

	/* An absent text is an empty one. */
	draft = &view->writing.draft;
	to = "";
	if (draft->to != NULL)
		to = draft->to;
	cc = "";
	if (draft->cc != NULL)
		cc = draft->cc;
	subject = "";
	if (draft->subject != NULL)
		subject = draft->subject;
	body = "";
	if (draft->body != NULL)
		body = draft->body;

	kl_field_set(&view->to, to);
	kl_field_set(&view->cc, cc);
	kl_field_set(&view->subject, subject);
	kl_text_area_set(&view->body, body);
	view->reply_id[0] = '\0';
	if (draft->reply_id != NULL)
		(void)snprintf(view->reply_id, sizeof(view->reply_id), "%s", draft->reply_id);
}
