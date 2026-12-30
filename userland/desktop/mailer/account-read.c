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
 * caller removes.
 *
 * Nothing here writes the directory, uses the network or knows the window.
 */

#include "userland/desktop/mailer/account-read.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* Room of the prefix of a folder's messages: "i/", the stream, "/" and the end. */
#define PREFIX_ROOM		(sizeof("i//") - 1U + MB_STREAM_ROOM)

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

	/* Nothing is made when nothing differs from the last view of this folder. */
	same = 0;
	if (reader->made != 0)
		same = ol_pending_same(&reader->pending, &pending);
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
 * Puts the drafts that are the user's into the view and names those that were
 * sent; a draft taken back from a send that still waits shows nowhere.  Takes
 * drafts, also when it fails.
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
	if (seen == NULL || view->going == NULL) {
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

		/* The user's: it stays in the list, moved down over those left out. */
		if (state == MB_DRAFT_MINE) {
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

	/* Indexes the changes by the message they are of. */
	error = changes_index(reading, pending);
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
		if (change->op == MB_OP_SEND && change->state == OL_CHANGE_BLOCKED)
			reading->view->unsent++;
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
