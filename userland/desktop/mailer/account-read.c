/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What Mail's window shows of one account the resident keeps (account-read.h).
 *
 * The resident writes the account's table and the files of the bodies; the
 * changes the window stored wait in the account's directory until the resident
 * sends them.  A reading lays the waiting changes over the table: a message
 * shows where it will be, as it will be, and the folders' unread numbers move
 * with it.  A change the service refused is not laid over, and a message the
 * service already moved is shown only under its new key.
 *
 * The drafts in drafts/ are given with every view: the ones that are still
 * the user's to write, and the names of those sent meanwhile, which the
 * caller removes.  So are the messages still to be sent, those that wait
 * for the user first; one the service accepted and only waits for its copy
 * in Sent is not among them.
 *
 * Nothing here writes the directory, uses the network or knows the window.
 */

#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/libonline/detail.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* Room of the prefix of a folder's messages: "i/", the stream, "/" and the end. */
#define PREFIX_ROOM		(sizeof("i//") - 1U + MB_STREAM_ROOM)

/* Room of the lines of the service's details of a message not sent. */
#define SEND_DETAIL_ROOM	1024U

/* The largest file of a message to send that is read whole: its attachments in base64, and its words. */
#define SEND_FILE_MAX		((size_t)64 * 1024 * 1024)

/* The word of a body whose file cannot be read as a message. */
#define BODY_DAMAGED		"damaged"

/* A draft as it was when the last view was made. */
struct seen_draft {
	char uuid[37];
	int64_t saved;
};

/*
 * One reader of one account: the table it reads, and what its last view was
 * made of, so that an unchanged account is told apart from a changed one.
 * pending, stream, seen and made are meaningful together.
 */
struct mr_reader {
	char *directory;
	struct ol_card card;
	struct ol_db *db;
	struct ol_pending pending;
	char stream[MB_STREAM_ROOM];
	struct seen_draft *seen;
	size_t seen_count;
	uint64_t sends_mark;		/* of the stages of the sends the last view was made of */
	int made;
};

/*
 * What one making of a view works on.  changes points into the pending
 * changes being read: those that are not sends, by the message they are of
 * and then in their order.  delta is what waits adds to each folder's unread
 * number.  wanted says that the folder asked for is still there.
 */
struct reading {
	struct ol_db *db;
	struct mr_view *view;
	const struct ol_change **changes;
	size_t change_count;
	int64_t *delta;
	size_t line_room;
	int wanted;
};

static int drafts_same(const struct mr_reader *reader, const struct mb_draft *drafts, size_t count);
static int drafts_take(struct mr_reader *reader, const struct ol_pending *pending, struct mr_view *view, struct mb_draft *drafts, size_t count);
static int view_make(struct mr_reader *reader, const struct ol_pending *pending, const char *stream, struct mr_view **view);
static int reading_fill(struct reading *reading, const struct ol_pending *pending);
static int changes_index(struct reading *reading, const struct ol_pending *pending);
static int sends_collect(struct reading *reading, const struct ol_pending *pending);
static int send_take(struct mr_send *send, const struct ol_change *change, int maybe);
static int send_receivers(struct mj_value *patch, char **text);
static int send_detail(const char *json, char **lines);
static size_t send_place(const struct mr_view *view, const struct mr_send *send);
static void send_clear(struct mr_send *send);
static uint64_t sends_stages(struct ol_db *db, const struct ol_pending *pending);
static int send_path(const char *directory, const char *uuid, const char *payload, char *path, size_t room);
static int send_file(const char *path, char **raw, size_t *length);
static int change_order(const void *first, const void *second);
static size_t changes_of(const struct reading *reading, const char *key, size_t *first);
static unsigned changes_marks(const struct reading *reading, size_t first, size_t count);
static int item_load(struct ol_db *db, const char *key, struct mb_item *item, int *present);
static int key_moved(struct ol_db *db, const char *key, int *moved);
static size_t folder_index(const struct mr_view *view, const char *stream);
static int folder_count_unread(struct reading *reading, struct mb_folder *folder);
static int waiting_apply(struct reading *reading);
static int waiting_apply_one(struct reading *reading, size_t first, size_t count);
static void unread_settle(struct reading *reading);
static int folder_read_lines(struct reading *reading);
static int folder_read_one(struct reading *reading, const char *key);
static int line_add(struct reading *reading, const char *key, struct mb_item *item, unsigned marks);
static int line_order(const void *first, const void *second);
static int body_load(const char *path, unsigned what, struct mr_body *body);
static int body_take(const char *bytes, size_t length, unsigned what, struct mr_body *body);

/*
 * Opens a reader of one account's directory.
 *
 * ENOENT means the resident has not made the account's table yet.  The card
 * is copied into every view the reader makes.
 */
int
mr_reader_open(
	const char *directory,
	const struct ol_card *card,
	struct mr_reader **reader)
{
	struct mr_reader *made;
	char path[PATH_MAX];
	unsigned damaged;
	int written;
	int error;

	/* Gives the caller no reader on every failure. */
	if (reader == NULL)
		return EINVAL;
	*reader = NULL;
	if (directory == NULL || directory[0] == '\0' || card == NULL)
		return EINVAL;

	/* Names the account's table. */
	written = snprintf(path, sizeof(path), "%s/data.db", directory);
	if (written < 0 || (size_t)written >= sizeof(path))
		return ENAMETOOLONG;

	/* Takes room for the reader and its copy of the directory. */
	made = calloc(1U, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->directory = strdup(directory);
	if (made->directory == NULL) {
		free(made);
		return ENOMEM;
	}
	made->card = *card;

	/* Opens the table to read; the resident alone writes it. */
	damaged = 0U;
	error = ol_db_open(path, 0U, &made->db, &damaged);
	if (error != 0) {
		free(made->directory);
		free(made);
		return error;
	}

	/* Succeeded: the caller closes the reader. */
	*reader = made;
	return 0;
}

/*
 * Reads the folders of the account and the messages of one of them.
 *
 * stream names the folder ("" or NULL: none).  When neither the table, the
 * waiting changes nor the folder differ from the last view of this reader,
 * *view is NULL.  A failure leaves the reader as it was.
 */
int
mr_reader_read(
	struct mr_reader *reader,
	const char *stream,
	struct mr_view **view)
{
	struct ol_pending pending;
	struct mr_view *made;
	struct mb_draft *drafts;
	const char *wanted;
	uint64_t mark;
	size_t draft_count;
	size_t damaged;
	size_t length;
	int differs;
	int same;
	int error;

	/* Refuses a missing argument and a stream's name too long to be one. */
	if (view == NULL)
		return EINVAL;
	*view = NULL;
	if (reader == NULL)
		return EINVAL;
	wanted = stream;
	if (wanted == NULL)
		wanted = "";
	length = strlen(wanted);
	if (length >= MB_STREAM_ROOM)
		return EINVAL;

	/* Reads the waiting changes, which also takes in what the resident wrote. */
	error = ol_pending_read(reader->db, reader->directory, &pending);
	if (error != 0)
		return error;

	/* The drafts on this computer; a drafts/ that cannot be read gives none. */
	drafts = NULL;
	draft_count = 0U;
	error = mb_drafts_read(reader->directory, &drafts, &draft_count, &damaged);
	if (error == ENOMEM) {
		ol_pending_clear(&pending);
		return error;
	}

	/* How far each message to send has come, which alone may change. */
	mark = sends_stages(reader->db, &pending);

	/* Nothing is made when nothing differs from the last view of this folder. */
	same = 0;
	if (reader->made != 0)
		same = ol_pending_same(&reader->pending, &pending);
	if (same != 0 && mark != reader->sends_mark)
		same = 0;
	if (same != 0)
		same = drafts_same(reader, drafts, draft_count);
	if (same != 0) {
		differs = strcmp(reader->stream, wanted);
		if (differs == 0) {
			mb_drafts_free(drafts, draft_count);
			ol_pending_clear(&pending);
			return 0;
		}
	}

	/* Makes the view of the folder. */
	error = view_make(reader, &pending, wanted, &made);
	if (error != 0) {
		mb_drafts_free(drafts, draft_count);
		ol_pending_clear(&pending);
		return error;
	}

	/* Gives the view the drafts, which it takes, and remembers them. */
	error = drafts_take(reader, &pending, made, drafts, draft_count);
	if (error != 0) {
		mr_view_free(made);
		ol_pending_clear(&pending);
		return error;
	}

	/* Remembers what this view was made of. */
	ol_pending_clear(&reader->pending);
	reader->pending = pending;
	memcpy(reader->stream, wanted, length + 1U);
	reader->sends_mark = mark;
	reader->made = 1;

	/* Succeeded: the caller owns the view. */
	*view = made;
	return 0;
}

/*
 * Reads the body of a message, under the key it has now.
 *
 * The table is read as far as the last mr_reader_read took it in.  A body
 * that is not there, or whose file is gone, is told by its state alone; a
 * file that cannot be read as a message is MB_BODY_FAILED, "damaged".
 */
int
mr_reader_body(
	struct mr_reader *reader,
	const char *key,
	struct mr_body *body)
{
	char now[MB_KEY_ROOM];
	char path[PATH_MAX];
	char word[33];
	int64_t opened;
	unsigned state;
	unsigned what;
	int error;

	/* Gives the caller an empty body until it is read. */
	if (body == NULL)
		return EINVAL;
	memset(body, 0, sizeof(*body));
	if (reader == NULL || key == NULL)
		return EINVAL;

	/* Follows a message that was moved to where it is now. */
	error = mb_moved_follow(reader->db, key, now);
	if (error != 0)
		return error;

	/* Takes how far its body is. */
	error = mb_body_state_read(reader->db, now, &state, word, &opened);
	if (error != 0)
		return error;
	body->state = state;
	memcpy(body->word, word, sizeof(body->word));

	/* Only a body that is there has a file to read. */
	if (state != MB_BODY_THERE && state != MB_BODY_TEXT)
		return 0;
	what = MB_BODY_WHOLE;
	if (state == MB_BODY_TEXT)
		what = MB_BODY_WORDS;

	/* Reads the file into the parsed body. */
	error = mb_body_path(reader->directory, now, what, path, sizeof(path));
	if (error != 0)
		return error;
	error = body_load(path, what, body);
	if (error != 0) {
		mr_body_clear(body);
		return error;
	}

	/* Succeeded: the body tells what there is. */
	return 0;
}

/*
 * Reads the body of a message that is still to be sent, by its uuid in the
 * last view.  The resident may take it from incoming/ into payload/ while it
 * is looked for, so payload/ is looked at once more.  ENOENT when the message
 * is not among them or its file is gone.
 */
int
mr_reader_send_body(
	struct mr_reader *reader,
	const char *uuid,
	struct mr_body *body)
{
	const struct ol_change *change;
	const char *payload;
	char path[PATH_MAX];
	size_t at;
	unsigned look;
	int differs;
	int error;

	/* Gives the caller an empty body until it is read. */
	if (body == NULL)
		return EINVAL;
	memset(body, 0, sizeof(*body));
	if (reader == NULL || uuid == NULL)
		return EINVAL;

	/* Finds the message among those the last view was made of. */
	change = NULL;
	for (at = 0U; at < reader->pending.count && change == NULL; at++) {
		if (reader->pending.changes[at].op != MB_OP_SEND)
			continue;
		differs = strcmp(reader->pending.changes[at].uuid, uuid);
		if (differs == 0)
			change = &reader->pending.changes[at];
	}
	if (change == NULL || change->payload == NULL)
		return ENOENT;

	/* payload/, then incoming/ where it is not taken yet, then payload/ again. */
	for (look = 0U; look < 3U; look++) {
		payload = change->payload;
		if (look == 1U)
			payload = NULL;
		error = send_path(reader->directory, uuid, payload, path, sizeof(path));
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;
		body->state = MB_BODY_THERE;
		error = body_load(path, MB_BODY_WHOLE, body);
		if (error != 0) {
			mr_body_clear(body);
			return error;
		}
		if (body->state != MB_BODY_NOT_ASKED)
			return 0;
	}

	/* The file is nowhere. */
	mr_body_clear(body);
	return ENOENT;
}

/*
 * Reads a message still to be sent as it is sent, from payload/ or, where it
 * is not taken yet, incoming/; payload/ once more, as the resident may take it
 * meanwhile.  payload: the change's.  ENOENT when its file is nowhere.
 */
int
mr_send_raw(
	const char *directory,
	const char *uuid,
	const char *payload,
	char **raw,
	size_t *length)
{
	const char *name;
	char path[PATH_MAX];
	unsigned look;
	int error;

	/* Gives the caller nothing on every failure. */
	if (directory == NULL || uuid == NULL || raw == NULL || length == NULL)
		return EINVAL;
	*raw = NULL;
	*length = 0;

	for (look = 0U; look < 3U; look++) {
		name = payload;
		if (look == 1U)
			name = NULL;
		error = send_path(directory, uuid, name, path, sizeof(path));
		if (error == 0)
			error = send_file(path, raw, length);
		if (error != ENOENT)
			return error;
	}

	return ENOENT;
}

/*
 * Tells what a draft of the account is next to the changes that wait, and
 * marks it unsure when it may have been sent already.
 */
int
mr_reader_draft_state(
	struct mr_reader *reader,
	struct mb_draft *draft,
	unsigned *state)
{
	struct ol_pending pending;
	int unsure;
	int error;

	if (reader == NULL || draft == NULL || state == NULL)
		return EINVAL;

	/* The changes that wait now. */
	error = ol_pending_read(reader->db, reader->directory, &pending);
	if (error != 0)
		return error;
	error = mb_draft_state(reader->db, pending.changes, pending.count, draft, state, &unsure);
	ol_pending_clear(&pending);
	if (error != 0)
		return error;
	if (unsure != 0)
		draft->unsure = 1;

	/* Succeeded: the state is told. */
	return 0;
}

/*
 * Closes a reader and releases what it remembers.
 */
void
mr_reader_close(
	struct mr_reader *reader)
{
	/* Closing no reader is allowed. */
	if (reader == NULL)
		return;

	free(reader->seen);
	ol_pending_clear(&reader->pending);
	ol_db_close(reader->db);
	free(reader->directory);
	free(reader);
}

/*
 * Releases a view from mr_reader_read.
 */
void
mr_view_free(
	struct mr_view *view)
{
	size_t at;

	/* Releasing no view is allowed. */
	if (view == NULL)
		return;

	/* Releases each message of the folder. */
	for (at = 0U; at < view->count; at++) {
		free(view->lines[at].key);
		mb_item_clear(&view->lines[at].item);
	}

	free(view->lines);
	mb_drafts_free(view->drafts, view->draft_count);
	free(view->draft_moving);
	for (at = 0U; at < view->send_count; at++)
		send_clear(&view->sends[at]);
	free(view->sends);
	free(view->going);
	mb_folders_free(view->folders, view->folder_count);
	free(view);
}

/*
 * Releases a body from mr_reader_body and leaves it empty.
 */
void
mr_body_clear(
	struct mr_body *body)
{
	/* Clearing no body is allowed. */
	if (body == NULL)
		return;

	ml_mime_release(&body->parsed);
	memset(body, 0, sizeof(*body));
}

/* Whether the drafts are those of the last view, saved at the same times. */
static int
drafts_same(
	const struct mr_reader *reader,
	const struct mb_draft *drafts,
	size_t count)
{
	size_t index;
	int differs;

	if (count != reader->seen_count)
		return 0;

	for (index = 0U; index < count; index++) {
		differs = strcmp(drafts[index].uuid, reader->seen[index].uuid);
		if (differs != 0 || drafts[index].saved != reader->seen[index].saved)
			return 0;
	}

	return 1;
}

/*
 * Puts the drafts that are the user's into the view, with those still being
 * taken back from a send that waits (marked as moving), and names those that
 * were sent.  Takes drafts, also when it fails.
 */
static int
drafts_take(
	struct mr_reader *reader,
	const struct ol_pending *pending,
	struct mr_view *view,
	struct mb_draft *drafts,
	size_t count)
{
	struct seen_draft *seen;
	size_t index;
	unsigned state;
	int unsure;
	int error;

	/* What this view is made of, and room for both lists. */
	seen = calloc(count + 1U, sizeof(*seen));
	view->going = calloc(count + 1U, sizeof(view->going[0]));
	view->draft_moving = calloc(count + 1U, sizeof(view->draft_moving[0]));
	if (seen == NULL || view->going == NULL || view->draft_moving == NULL) {
		free(seen);
		mb_drafts_free(drafts, count);
		return ENOMEM;
	}

	/* Each draft's state; one that cannot be told is shown. */
	for (index = 0U; index < count; index++) {
		(void)snprintf(seen[index].uuid, sizeof(seen[index].uuid), "%s", drafts[index].uuid);
		seen[index].saved = drafts[index].saved;
		state = MB_DRAFT_MINE;
		unsure = 0;
		error = mb_draft_state(reader->db, pending->changes, pending->count, &drafts[index], &state, &unsure);
		if (error != 0)
			state = MB_DRAFT_MINE;
		if (unsure != 0)
			drafts[index].unsure = 1;

		/* Sent: named for the caller to remove. */
		if (state == MB_DRAFT_GOING) {
			(void)snprintf(view->going[view->going_count], sizeof(view->going[0]), "%s", drafts[index].uuid);
			view->going_count++;
		}

		/* The user's, or becoming so: it stays in the list, moved down over those left out. */
		if (state == MB_DRAFT_MINE || state == MB_DRAFT_MOVING) {
			view->draft_moving[view->draft_count] = state == MB_DRAFT_MOVING;
			drafts[view->draft_count] = drafts[index];
			view->draft_count++;
			if (view->draft_count != index + 1U)
				mb_draft_init(&drafts[index]);
			continue;
		}
		mb_draft_clear(&drafts[index]);
	}
	view->drafts = drafts;

	free(reader->seen);
	reader->seen = seen;
	reader->seen_count = count;

	/* Succeeded: the view has the drafts. */
	return 0;
}

/* Makes a view of one folder from the table and the changes that wait. */
static int
view_make(
	struct mr_reader *reader,
	const struct ol_pending *pending,
	const char *stream,
	struct mr_view **view)
{
	struct reading reading;
	size_t length;
	int error;

	/* Starts an empty view of the account and of the folder asked. */
	*view = NULL;
	memset(&reading, 0, sizeof(reading));
	reading.db = reader->db;
	reading.view = calloc(1U, sizeof(*reading.view));
	if (reading.view == NULL)
		return ENOMEM;
	reading.view->card = reader->card;
	length = strlen(stream);
	memcpy(reading.view->stream, stream, length + 1U);

	/* Fills it; a failure releases everything made so far. */
	error = reading_fill(&reading, pending);
	free(reading.changes);
	free(reading.delta);
	if (error != 0) {
		mr_view_free(reading.view);
		return error;
	}

	/* Succeeded: the caller owns the view. */
	*view = reading.view;
	return 0;
}

/* Fills a view with the folders, the messages asked for and what waits. */
static int
reading_fill(
	struct reading *reading,
	const struct ol_pending *pending)
{
	struct mr_view *view;
	size_t at;
	int error;

	view = reading->view;

	/* Indexes the changes by the message they are of, and takes the messages to send. */
	error = changes_index(reading, pending);
	if (error != 0)
		return error;
	error = sends_collect(reading, pending);
	if (error != 0)
		return error;

	/* Reads the folders and what the service can do. */
	error = mb_folders_read(reading->db, &view->folders, &view->folder_count);
	if (error != 0)
		return error;
	error = mb_can_read(reading->db, &view->can);
	if (error != 0)
		return error;

	/* Finds whether the folder asked for is there at all. */
	if (view->stream[0] != '\0') {
		at = folder_index(view, view->stream);
		if (at < view->folder_count)
			reading->wanted = 1;
	}

	/* Counts by hand the unread of a folder the service gives no number of. */
	for (at = 0U; at < view->folder_count; at++) {
		if (view->folders[at].unread >= 0)
			continue;
		error = folder_count_unread(reading, &view->folders[at]);
		if (error != 0)
			return error;
	}

	/* Lays what waits over the numbers and brings in what moves into the folder. */
	reading->delta = calloc(view->folder_count + 1U, sizeof(*reading->delta));
	if (reading->delta == NULL)
		return ENOMEM;
	error = waiting_apply(reading);
	if (error != 0)
		return error;
	unread_settle(reading);

	/* Reads the messages that are in the folder. */
	if (reading->wanted != 0) {
		error = folder_read_lines(reading);
		if (error != 0)
			return error;
	}

	/* The newest message comes first. */
	if (view->count > 1U)
		qsort(view->lines, view->count, sizeof(*view->lines), line_order);

	/* Succeeded: the view is whole. */
	return 0;
}

/* Lists the changes that are not sends, by message and order, and counts the refused and the messages not sent. */
static int
changes_index(
	struct reading *reading,
	const struct ol_pending *pending)
{
	const struct ol_change *change;
	size_t at;

	/* Takes room for every change, sends included. */
	reading->changes = calloc(pending->count + 1U, sizeof(*reading->changes));
	if (reading->changes == NULL)
		return ENOMEM;

	/* Keeps the changes of reading, moving and removing. */
	for (at = 0U; at < pending->count; at++) {
		change = &pending->changes[at];
		if (change->op == MB_OP_SEND || change->object == NULL)
			continue;
		reading->changes[reading->change_count] = change;
		reading->change_count++;
		if (change->state == OL_CHANGE_BLOCKED)
			reading->view->refused++;
	}

	/* Brings the changes of one message together, in their order. */
	if (reading->change_count > 1U)
		qsort(reading->changes, reading->change_count, sizeof(*reading->changes), change_order);

	/* Succeeded: the index is made. */
	return 0;
}

/* Orders two changes by their message, then by their place in the pending list. */
static int
change_order(
	const void *first,
	const void *second)
{
	const struct ol_change *left;
	const struct ol_change *right;
	int order;

	left = *(const struct ol_change *const *)first;
	right = *(const struct ol_change *const *)second;
	order = strcmp(left->object, right->object);
	if (order != 0)
		return order;

	/* Both stand in the same pending array, so their addresses give their order. */
	if (left < right)
		return -1;
	if (left > right)
		return 1;

	return 0;
}

/*
 * Takes the messages still to be sent, in the Outbox's order: those that wait
 * for the user first, then the others, each the newest put first.  One the
 * service accepted, of which only the copy into Sent is left, is left out.
 */
static int
sends_collect(
	struct reading *reading,
	const struct ol_pending *pending)
{
	const struct ol_change *change;
	struct mail_stage stage;
	struct mr_send made;
	struct mr_view *view;
	size_t place;
	size_t at;
	int maybe;
	int sent;
	int error;

	/* Room for every change. */
	view = reading->view;
	view->sends = calloc(pending->count + 1U, sizeof(*view->sends));
	if (view->sends == NULL)
		return ENOMEM;

	for (at = 0U; at < pending->count; at++) {
		change = &pending->changes[at];
		if (change->op != MB_OP_SEND)
			continue;

		/* How far it came; a record that cannot be read says it may have arrived. */
		error = mail_stage_read(reading->db, change->uuid, &stage);
		if (error == ENOMEM)
			return error;
		maybe = stage.maybe;
		if (error != 0 && error != ENOENT)
			maybe = 1;
		sent = stage.stage == MAIL_STAGE_SENT;
		mail_stage_clear(&stage);
		if (sent)
			continue;

		/* Its words. */
		error = send_take(&made, change, maybe);
		if (error != 0)
			return error;
		if (made.state == MR_SEND_BLOCKED)
			view->unsent++;

		/* In its place among those taken. */
		place = send_place(view, &made);
		memmove(&view->sends[place + 1U], &view->sends[place], (view->send_count - place) * sizeof(*view->sends));
		view->sends[place] = made;
		view->send_count++;
	}

	/* Succeeded: every message still to be sent is there. */
	return 0;
}

/* Makes what the Outbox shows of one change to send; maybe: it may have arrived. */
static int
send_take(
	struct mr_send *send,
	const struct ol_change *change,
	int maybe)
{
	const struct mj_value *member;
	const char *subject;
	int error;

	/* What the change says of itself. */
	memset(send, 0, sizeof(*send));
	send->seq = change->seq;
	(void)snprintf(send->uuid, sizeof(send->uuid), "%s", change->uuid);
	(void)snprintf(send->word, sizeof(send->word), "%s", change->error);
	send->added = change->added;
	if (change->unsure != 0 || maybe != 0)
		send->unsure = 1;

	/* How it stands. */
	send->state = MR_SEND_WAITS;
	if (change->state == OL_CHANGE_SENDING)
		send->state = MR_SEND_AT_WORK;
	if (change->unsure != 0)
		send->state = MR_SEND_CHECKS;
	if (change->state == OL_CHANGE_BLOCKED)
		send->state = MR_SEND_BLOCKED;

	/* Its receivers, its subject and the service's details. */
	error = send_receivers(change->patch, &send->to);
	if (error == 0) {
		subject = "";
		member = NULL;
		if (change->patch != NULL)
			member = mj_get(change->patch, "subject");
		if (member != NULL && member->type == MJ_STRING && member->text != NULL)
			subject = member->text;
		send->subject = strdup(subject);
		if (send->subject == NULL)
			error = ENOMEM;
	}
	if (error == 0)
		error = send_detail(change->detail, &send->detail);
	if (error != 0) {
		send_clear(send);
		return error;
	}

	/* Succeeded: the caller owns the words. */
	return 0;
}

/* Joins the receivers of a send's patch as "a@example.com, b@example.com". */
static int
send_receivers(
	struct mj_value *patch,
	char **text)
{
	const struct mj_value *list;
	const struct mj_value *one;
	const char *between;
	char *made;
	size_t room;
	size_t at;
	int written;

	/* The list of the patch; none gives no words. */
	list = NULL;
	if (patch != NULL)
		list = mj_get(patch, "to");
	one = NULL;
	if (list != NULL && list->type == MJ_ARRAY)
		one = list->child;

	/* The room the words take. */
	room = 1U;
	for (; one != NULL; one = one->next) {
		if (one->type == MJ_STRING && one->text != NULL)
			room += strlen(one->text) + 2U;
	}
	made = malloc(room);
	if (made == NULL)
		return ENOMEM;
	made[0] = '\0';

	/* Each receiver after the one before. */
	at = 0U;
	between = "";
	one = NULL;
	if (list != NULL && list->type == MJ_ARRAY)
		one = list->child;
	for (; one != NULL; one = one->next) {
		if (one->type != MJ_STRING || one->text == NULL)
			continue;
		written = snprintf(made + at, room - at, "%s%s", between, one->text);
		if (written < 0 || (size_t)written >= room - at)
			break;
		at += (size_t)written;
		between = ", ";
	}

	/* Succeeded: the caller owns the words. */
	*text = made;
	return 0;
}

/* Makes the lines of the details a change kept, as they are shown and copied; NULL for none. */
static int
send_detail(
	const char *json,
	char **lines)
{
	struct ol_detail detail;
	char *made;
	int error;

	/* A change without details has none to show. */
	*lines = NULL;
	if (json == NULL)
		return 0;
	error = ol_detail_read(json, &detail);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* The lines; an empty text is none. */
	made = calloc(1U, SEND_DETAIL_ROOM);
	if (made == NULL)
		return ENOMEM;
	(void)ol_detail_lines(&detail, made, SEND_DETAIL_ROOM);
	if (made[0] == '\0') {
		free(made);
		return 0;
	}

	/* Succeeded: the caller owns the lines. */
	*lines = made;
	return 0;
}

/* Finds where a message to send goes among those already in order; one of the same time goes before those taken before it. */
static size_t
send_place(
	const struct mr_view *view,
	const struct mr_send *send)
{
	const struct mr_send *other;
	size_t at;
	int blocked;
	int other_blocked;

	blocked = send->state == MR_SEND_BLOCKED;
	for (at = 0U; at < view->send_count; at++) {
		other = &view->sends[at];
		other_blocked = other->state == MR_SEND_BLOCKED;
		if (blocked && !other_blocked)
			break;
		if (blocked == other_blocked && send->added >= other->added)
			break;
	}

	return at;
}

/* Releases the words of a message to send. */
static void
send_clear(
	struct mr_send *send)
{
	free(send->detail);
	free(send->to);
	free(send->subject);
	send->detail = NULL;
	send->to = NULL;
	send->subject = NULL;
}

/* Mixes how far each message to send has come, which may change while the changes themselves do not. */
static uint64_t
sends_stages(
	struct ol_db *db,
	const struct ol_pending *pending)
{
	const struct ol_change *change;
	struct mail_stage stage;
	uint64_t mark;
	uint64_t value;
	size_t at;
	int error;

	mark = 14695981039346656037ULL;
	for (at = 0U; at < pending->count; at++) {
		change = &pending->changes[at];
		if (change->op != MB_OP_SEND)
			continue;
		error = mail_stage_read(db, change->uuid, &stage);
		value = (uint64_t)stage.stage * 8U;
		if (stage.maybe != 0)
			value += 1U;
		if (change->unsure != 0)
			value += 2U;
		if (error != 0 && error != ENOENT)
			value += 4U;
		mail_stage_clear(&stage);
		mark = (mark ^ value) * 1099511628211ULL;
	}

	return mark;
}

/*
 * Names the file of a message to send: payload/<payload>, or with no payload
 * name the one of incoming/ that ends with "-<uuid>.data".  ENOENT when there
 * is none.
 */
static int
send_path(
	const char *directory,
	const char *uuid,
	const char *payload,
	char *path,
	size_t room)
{
	char incoming[PATH_MAX];
	char end[48];
	struct dirent *entry;
	DIR *opened;
	size_t length;
	size_t tail;
	int written;
	int differs;
	int error;

	/* A taken one is named by the change; only a plain name is followed. */
	if (payload != NULL) {
		if (strchr(payload, '/') != NULL || payload[0] == '.')
			return EINVAL;
		written = snprintf(path, room, "%s/payload/%s", directory, payload);
		if (written < 0 || (size_t)written >= room)
			return ENAMETOOLONG;
		return 0;
	}

	/* One not taken is named by when it was put and by its uuid. */
	written = snprintf(incoming, sizeof(incoming), "%s/incoming", directory);
	if (written < 0 || (size_t)written >= sizeof(incoming))
		return ENAMETOOLONG;
	opened = opendir(incoming);
	if (opened == NULL)
		return errno;
	(void)snprintf(end, sizeof(end), "-%s.data", uuid);
	tail = strlen(end);
	error = ENOENT;
	for (;;) {
		entry = readdir(opened);
		if (entry == NULL)
			break;
		length = strlen(entry->d_name);
		if (length <= tail)
			continue;
		differs = strcmp(entry->d_name + length - tail, end);
		if (differs != 0)
			continue;
		error = 0;
		written = snprintf(path, room, "%s/%s", incoming, entry->d_name);
		if (written < 0 || (size_t)written >= room)
			error = ENAMETOOLONG;
		break;
	}
	(void)closedir(opened);
	return error;
}

/* Reads a whole message's file; an empty one is not there. */
static int
send_file(
	const char *path,
	char **raw,
	size_t *length)
{
	struct stat status;
	char *bytes;
	size_t size;
	size_t done;
	ssize_t got;
	int descriptor;
	int result;
	int error;

	/* Only a regular file, opened without waiting for a writer of a FIFO in its place. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0)
		return errno;
	result = fstat(descriptor, &status);
	error = 0;
	if (result != 0)
		error = errno;
	else if (!S_ISREG(status.st_mode))
		error = EINVAL;
	else if (status.st_size <= 0)
		error = ENOENT;
	else if ((uint64_t)status.st_size > (uint64_t)SEND_FILE_MAX)
		error = EFBIG;
	if (error != 0) {
		(void)close(descriptor);
		return error;
	}
	size = (size_t)status.st_size;
	bytes = malloc(size + 1U);
	if (bytes == NULL) {
		(void)close(descriptor);
		return ENOMEM;
	}

	/* Every byte. */
	for (done = 0; done < size; done += (size_t)got) {
		got = read(descriptor, bytes + done, size - done);
		if (got < 0 && errno == EINTR) {
			got = 0;
			continue;
		}
		if (got <= 0)
			break;
	}
	(void)close(descriptor);
	if (done != size) {
		free(bytes);
		return EIO;
	}
	bytes[size] = '\0';

	/* Succeeded: the message is the caller's. */
	*raw = bytes;
	*length = size;
	return 0;
}

/* Finds the changes of one message; gives how many and where they start. */
static size_t
changes_of(
	const struct reading *reading,
	const char *key,
	size_t *first)
{
	size_t low;
	size_t high;
	size_t middle;
	size_t end;
	int order;

	/* Finds the first change whose message does not come before the key. */
	low = 0U;
	high = reading->change_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = strcmp(reading->changes[middle]->object, key);
		if (order < 0)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Counts those of the same message. */
	for (end = low; end < reading->change_count; end++) {
		order = strcmp(reading->changes[end]->object, key);
		if (order != 0)
			break;
	}

	/* Reports where they start and how many there are. */
	*first = low;
	return end - low;
}

/* Tells what the changes of one message make of it: waiting, refused or both. */
static unsigned
changes_marks(
	const struct reading *reading,
	size_t first,
	size_t count)
{
	unsigned marks;
	size_t at;

	/* Gathers what each of the message's changes is. */
	marks = 0U;
	for (at = first; at < first + count; at++) {
		if (reading->changes[at]->state == OL_CHANGE_BLOCKED)
			marks |= MR_REFUSED;
		else
			marks |= MR_WAITING;
	}

	/* Reports the marks. */
	return marks;
}

/*
 * Reads one message of the table.  A message that is gone, was removed
 * meanwhile or cannot be read is not present, and is passed over.
 */
static int
item_load(
	struct ol_db *db,
	const char *key,
	struct mb_item *item,
	int *present)
{
	void *value;
	size_t length;
	int gone;
	int error;

	*present = 0;
	mb_item_init(item);

	/* Takes the record without the resident's head. */
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error == ENOENT || error == EINVAL)
		return 0;
	if (error != 0)
		return error;
	if (gone != 0) {
		free(value);
		return 0;
	}

	/* Reads it; one broken record hides only itself. */
	error = mb_item_read(value, length, item);
	free(value);
	if (error == EINVAL || error == EMSGSIZE)
		return 0;
	if (error != 0)
		return error;

	/* Succeeded: the caller clears the item. */
	*present = 1;
	return 0;
}

/* Tells whether the service moved a message, so that it stands under a new key. */
static int
key_moved(
	struct ol_db *db,
	const char *key,
	int *moved)
{
	char now[MB_KEY_ROOM];
	int differs;
	int error;

	/* A key of another shape names no message that could have moved. */
	*moved = 0;
	error = mb_moved_follow(db, key, now);
	if (error == EINVAL)
		return 0;
	if (error != 0)
		return error;

	differs = strcmp(now, key);
	if (differs != 0)
		*moved = 1;

	/* Succeeded: moved tells whether the message has a new key. */
	return 0;
}

/* Gives the place of the folder of a stream; folder_count when there is none. */
static size_t
folder_index(
	const struct mr_view *view,
	const char *stream)
{
	size_t at;
	int differs;

	/* Looks for the folder by its stream's name. */
	for (at = 0U; at < view->folder_count; at++) {
		differs = strcmp(view->folders[at].stream, stream);
		if (differs == 0)
			break;
	}

	/* Reports the place, or the count when there is none. */
	return at;
}

/* Counts the unread messages of a folder that are still in it. */
static int
folder_count_unread(
	struct reading *reading,
	struct mb_folder *folder)
{
	char prefix[PREFIX_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	struct mb_item item;
	size_t length;
	int64_t unread;
	int present;
	int moved;
	int error;

	/* Goes through the folder's messages. */
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", folder->stream);
	unread = 0;
	after = NULL;
	for (;;) {
		error = ol_db_next(reading->db, prefix, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		length = strlen(key);
		memcpy(previous, key, length + 1U);
		after = previous;

		/* A message that moved away is counted where it went. */
		error = key_moved(reading->db, key, &moved);
		if (error != 0)
			return error;
		if (moved != 0)
			continue;

		error = item_load(reading->db, key, &item, &present);
		if (error != 0)
			return error;
		if (present == 0)
			continue;
		if (item.read == 0)
			unread++;
		mb_item_clear(&item);
	}
	folder->unread = unread;

	/* Succeeded: the folder has its number. */
	return 0;
}

/* Lays the waiting changes over each message they are of. */
static int
waiting_apply(
	struct reading *reading)
{
	size_t first;
	size_t end;
	int differs;
	int error;

	/* Goes through the index one message at a time. */
	for (first = 0U; first < reading->change_count; first = end) {
		for (end = first + 1U; end < reading->change_count; end++) {
			differs = strcmp(reading->changes[end]->object, reading->changes[first]->object);
			if (differs != 0)
				break;
		}
		error = waiting_apply_one(reading, first, end - first);
		if (error != 0)
			return error;
	}

	/* Succeeded: every waiting change is accounted for. */
	return 0;
}

/*
 * Moves the unread numbers as one message's changes do, and adds it to the
 * folder asked when they move it there from another one.
 */
static int
waiting_apply_one(
	struct reading *reading,
	size_t first,
	size_t count)
{
	const char *key;
	struct mb_item item;
	char stream[MB_STREAM_ROOM];
	char source[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	size_t from;
	size_t to;
	unsigned marks;
	int present;
	int hidden;
	int moved;
	int from_other;
	int not_into;
	int error;

	/* Takes the folder of the message from its key. */
	key = reading->changes[first]->object;
	error = mb_key_split(key, stream, id, sizeof(id));
	if (error != 0)
		return 0;
	memcpy(source, stream, sizeof(source));

	/* A message the service already moved shows where it went, not as it was. */
	error = key_moved(reading->db, key, &moved);
	if (error != 0)
		return error;
	if (moved != 0)
		return 0;

	error = item_load(reading->db, key, &item, &present);
	if (error != 0)
		return error;
	if (present == 0)
		return 0;

	/* An unread message leaves its folder's number. */
	from = folder_index(reading->view, source);
	if (item.read == 0 && from < reading->view->folder_count)
		reading->delta[from]--;

	error = mb_overlay(&item, stream, &hidden, reading->changes + first, count);
	if (error != 0) {
		mb_item_clear(&item);
		return error;
	}

	/* It joins the number of the folder it shows in, if it is still unread. */
	to = folder_index(reading->view, stream);
	if (item.read == 0 && hidden == 0 && to < reading->view->folder_count)
		reading->delta[to]++;

	/* One moved into the folder asked is added here; one still in it is read with the folder. */
	from_other = strcmp(source, reading->view->stream);
	not_into = strcmp(stream, reading->view->stream);
	if (reading->wanted == 0 || hidden != 0 || from_other == 0 || not_into != 0) {
		mb_item_clear(&item);
		return 0;
	}

	marks = changes_marks(reading, first, count);
	error = line_add(reading, key, &item, marks);
	if (error != 0) {
		mb_item_clear(&item);
		return error;
	}

	/* Succeeded: the message shows in its new folder. */
	return 0;
}

/* Adds what waits to each folder's unread number, never below none. */
static void
unread_settle(
	struct reading *reading)
{
	struct mb_folder *folder;
	int64_t unread;
	size_t at;

	/* Moves each folder's number by what waits. */
	for (at = 0U; at < reading->view->folder_count; at++) {
		folder = &reading->view->folders[at];
		unread = folder->unread + reading->delta[at];
		if (unread < 0)
			unread = 0;
		folder->unread = unread;
	}
}

/* Reads the messages of the folder asked, as the waiting changes leave them. */
static int
folder_read_lines(
	struct reading *reading)
{
	char prefix[PREFIX_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	size_t length;
	int error;

	/* Goes through the folder's messages in the order of their keys. */
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", reading->view->stream);
	after = NULL;
	for (;;) {
		error = ol_db_next(reading->db, prefix, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		length = strlen(key);
		memcpy(previous, key, length + 1U);
		after = previous;

		/* A key too long for a message's is none. */
		if (length >= MB_KEY_ROOM)
			continue;
		error = folder_read_one(reading, key);
		if (error != 0)
			return error;
	}

	/* Succeeded: the folder's messages are read. */
	return 0;
}

/* Reads one message of the folder asked and adds it when it stays there. */
static int
folder_read_one(
	struct reading *reading,
	const char *key)
{
	struct mb_item item;
	char stream[MB_STREAM_ROOM];
	size_t first;
	size_t count;
	unsigned marks;
	int present;
	int hidden;
	int moved;
	int differs;
	int error;

	/* A message the service moved away is not in this folder any more. */
	error = key_moved(reading->db, key, &moved);
	if (error != 0)
		return error;
	if (moved != 0)
		return 0;

	error = item_load(reading->db, key, &item, &present);
	if (error != 0)
		return error;
	if (present == 0)
		return 0;

	/* Lays the changes of this message over it, from the folder it is in. */
	memcpy(stream, reading->view->stream, sizeof(stream));
	count = changes_of(reading, key, &first);
	error = mb_overlay(&item, stream, &hidden, reading->changes + first, count);
	if (error != 0) {
		mb_item_clear(&item);
		return error;
	}

	/* One removed or moved away by a waiting change is not shown here. */
	differs = strcmp(stream, reading->view->stream);
	if (hidden != 0 || differs != 0) {
		mb_item_clear(&item);
		return 0;
	}

	marks = changes_marks(reading, first, count);
	error = line_add(reading, key, &item, marks);
	if (error != 0) {
		mb_item_clear(&item);
		return error;
	}

	/* Succeeded: the message is in the view. */
	return 0;
}

/* Adds a message to the view, which takes the item's texts. */
static int
line_add(
	struct reading *reading,
	const char *key,
	struct mb_item *item,
	unsigned marks)
{
	struct mr_view *view;
	struct mr_line *grown;
	struct mr_line *line;
	char *copy;
	size_t room;

	view = reading->view;

	/* Grows the lines by doubling. */
	if (view->count == reading->line_room) {
		room = 64U;
		if (reading->line_room != 0U)
			room = reading->line_room * 2U;
		grown = realloc(view->lines, room * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		view->lines = grown;
		reading->line_room = room;
	}

	copy = strdup(key);
	if (copy == NULL)
		return ENOMEM;

	/* Moves the item into the line and leaves it empty. */
	line = &view->lines[view->count];
	line->key = copy;
	line->item = *item;
	line->marks = marks;
	view->count++;
	mb_item_init(item);

	/* Succeeded: the view holds the message. */
	return 0;
}

/* Orders two messages: the newer date first, then the later key first. */
static int
line_order(
	const void *first,
	const void *second)
{
	const struct mr_line *left;
	const struct mr_line *right;
	int order;

	left = first;
	right = second;
	if (left->item.date > right->item.date)
		return -1;
	if (left->item.date < right->item.date)
		return 1;
	order = strcmp(left->key, right->key);

	/* The keys of one date are in reverse, so that the order never depends on the table. */
	return -order;
}

/*
 * Reads the file of a body.  A file that is not there, or is empty, makes the
 * body one that is to be asked for again.
 */
static int
body_load(
	const char *path,
	unsigned what,
	struct mr_body *body)
{
	struct stat status;
	void *mapped;
	size_t length;
	int descriptor;
	int result;
	int error;

	/* Opens the file without waiting for a writer of a FIFO in its place. */
	descriptor = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (descriptor < 0) {
		error = errno;
		if (error != ENOENT)
			return error;
		body->state = MB_BODY_NOT_ASKED;
		return 0;
	}

	/* Takes its size; only a regular file is a body. */
	result = fstat(descriptor, &status);
	if (result != 0) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	if (!S_ISREG(status.st_mode)) {
		(void)close(descriptor);
		return EINVAL;
	}
	if (status.st_size <= 0) {
		(void)close(descriptor);
		body->state = MB_BODY_NOT_ASKED;
		return 0;
	}
	if ((uint64_t)status.st_size > (uint64_t)(SIZE_MAX - 1U)) {
		(void)close(descriptor);
		return EFBIG;
	}

	/* Maps it, which the file's replacement by the resident does not change. */
	length = (size_t)status.st_size;
	mapped = mmap(NULL, length, PROT_READ, MAP_PRIVATE, descriptor, 0);
	if (mapped == MAP_FAILED) {
		error = errno;
		(void)close(descriptor);
		return error;
	}
	(void)close(descriptor);

	error = body_take(mapped, length, what, body);
	(void)munmap(mapped, length);
	if (error != 0)
		return error;

	/* Succeeded: the body holds what the file says. */
	return 0;
}

/* Takes the bytes of a body's file: a whole message is parsed, words are copied. */
static int
body_take(
	const char *bytes,
	size_t length,
	unsigned what,
	struct mr_body *body)
{
	char *words;
	int error;

	/* The words alone are UTF-8 as the resident wrote them. */
	if (what == MB_BODY_WORDS) {
		words = malloc(length + 1U);
		if (words == NULL)
			return ENOMEM;
		memcpy(words, bytes, length);
		words[length] = '\0';
		body->parsed.body = words;
		return 0;
	}

	/* A whole message is read as Mail reads any. */
	error = ml_mime_parse(bytes, length, &body->parsed);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		ml_mime_release(&body->parsed);
		memset(&body->parsed, 0, sizeof(body->parsed));
		body->state = MB_BODY_FAILED;
		(void)snprintf(body->word, sizeof(body->word), "%s", BODY_DAMAGED);
		return 0;
	}

	/* Succeeded: the message is read. */
	return 0;
}
