/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of Mail that wait, and the marks of its account table
 * (waiting.h).  A change is a small JSON patch for the queue of libonline; a
 * mark is a record of its own under k/, written by the resident and read by
 * the window.
 */

#include "userland/desktop/mailsync/waiting.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>

/* The version of the patches and marks written here. */
#define PATCH_VERSION		1

/* The keys of the marks. */
#define MOVED_PREFIX		"k/moved/"
#define BODY_PREFIX		"k/body/"
#define FOUND_KEY		"k/found"
#define FOUND_PREFIX		"k/found/"
#define SENT_DRAFT_PREFIX	"k/sent-draft/"

/* Room of a mark's key: a prefix and a message's key. */
#define MARK_ROOM		(sizeof(MOVED_PREFIX) - 1U + MB_KEY_ROOM)

/* Room of a sent draft's key: the prefix and a uuid. */
#define SENT_DRAFT_ROOM		(sizeof(SENT_DRAFT_PREFIX) + 36U)

/* The longest chain of moves followed. */
#define MOVED_STEPS_MAX		8U

/* The length of a stream's name. */
#define STREAM_LENGTH		(MB_STREAM_ROOM - 1U)

/*
 * The words the states of a body are written with, indexed by MB_BODY_*.
 * MB_BODY_NOT_ASKED is no record, so its place is empty.  Constant.
 */
static const char *const body_words[] = {
	NULL,
	"asked",
	"there",
	"words",
	"failed"
};

static int stream_valid(const char *stream);
static int uuid_valid(const char *uuid);
static int key_valid(const char *key);
static int patch_new(struct mj_value **patch);
static int patch_version_ok(struct mj_value *patch);
static int patch_read_flag(struct mj_value *patch, int *flag);
static int patch_read_move(struct mj_value *patch, char from[MB_STREAM_ROOM], char to[MB_STREAM_ROOM]);
static int patch_make_move(const char *from, const char *to, struct mj_value **patch);
static int change_new(const char *object, unsigned op, struct mj_value *patch, struct ol_change *change);
static int text_unchanged(const char *text);
static int letter_check(const struct mb_letter *letter);
static int letter_add_receivers(struct mj_value *patch, const struct mb_letter *letter);
static int letter_patch(const struct mb_letter *letter, struct mj_value **patch);
static int join_read(struct ol_change *earlier, const struct ol_change *later);
static int join_move(struct ol_change *earlier, const struct ol_change *later);
static int record_read(struct ol_db *db, const char *key, struct mj_value **root);
static int record_put(struct ol_batch *batch, const char *key, const struct mj_value *root);
static int record_text(struct mj_value *root, const char *name, const char **text);
static int record_number(struct mj_value *root, const char *name, int64_t fallback, int64_t lowest, int64_t highest, int64_t *number);
static int moved_next(struct ol_db *db, const char *key, char next[MB_KEY_ROOM], int *found);
static int found_read_fields(struct mj_value *root, struct mb_found *found);

/*
 * Makes a new random uuid (version 4) in lower case.
 */
int
mb_uuid_new(
	char uuid[37])
{
	unsigned char random_bytes[16];
	size_t done;
	ssize_t got;

	/* Leaves the text empty until the bytes are all here. */
	if (uuid == NULL)
		return EINVAL;
	uuid[0] = '\0';

	/* Reads sixteen random bytes, over signals and short reads. */
	done = 0U;
	while (done < sizeof(random_bytes)) {
		got = getrandom(random_bytes + done, sizeof(random_bytes) - done, 0U);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return errno;
		}
		if (got == 0)
			return EIO;
		done += (size_t)got;
	}

	/* Marks the version and the variant. */
	random_bytes[6] = (unsigned char)((random_bytes[6] & 0x0fU) | 0x40U);
	random_bytes[8] = (unsigned char)((random_bytes[8] & 0x3fU) | 0x80U);

	/* Writes them in the uuid's five groups. */
	snprintf(uuid, 37U, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		 random_bytes[0], random_bytes[1], random_bytes[2], random_bytes[3], random_bytes[4], random_bytes[5],
		 random_bytes[6], random_bytes[7], random_bytes[8], random_bytes[9], random_bytes[10], random_bytes[11],
		 random_bytes[12], random_bytes[13], random_bytes[14], random_bytes[15]);

	/* Succeeded: the uuid is filled. */
	return 0;
}

/*
 * Makes the change that marks a message read or unread.
 */
int
mb_change_read(
	const char *key,
	int read,
	struct ol_change *change)
{
	struct mj_value *patch;
	int flag;
	int error;

	/* Leaves the change empty until it is whole. */
	if (change == NULL)
		return EINVAL;
	memset(change, 0, sizeof(*change));
	error = key_valid(key);
	if (error != 0)
		return error;

	/* Builds the patch with the flag. */
	error = patch_new(&patch);
	if (error != 0)
		return error;
	flag = 0;
	if (read != 0)
		flag = 1;
	error = ol_json_set_integer(patch, "read", flag);
	if (error != 0) {
		mj_free(patch);
		return error;
	}

	/* Makes the change of the message. */
	error = change_new(key, MB_OP_READ, patch, change);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the change. */
	return 0;
}

/*
 * Makes the change that moves a message from the folder the user saw it in to
 * another.
 */
int
mb_change_move(
	const char *key,
	const char *from_stream,
	const char *to_stream,
	struct ol_change *change)
{
	struct mj_value *patch;
	int from_ok;
	int to_ok;
	int error;

	/* Leaves the change empty until it is whole. */
	if (change == NULL)
		return EINVAL;
	memset(change, 0, sizeof(*change));
	error = key_valid(key);
	if (error != 0)
		return error;
	from_ok = stream_valid(from_stream);
	to_ok = stream_valid(to_stream);
	if (from_ok == 0 || to_ok == 0)
		return EINVAL;

	/* Builds the patch with both folders. */
	error = patch_make_move(from_stream, to_stream, &patch);
	if (error != 0)
		return error;

	/* Makes the change of the message. */
	error = change_new(key, MB_OP_MOVE, patch, change);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the change. */
	return 0;
}

/*
 * Makes the change that removes a message for good.
 */
int
mb_change_remove(
	const char *key,
	struct ol_change *change)
{
	struct mj_value *patch;
	int error;

	/* Leaves the change empty until it is whole. */
	if (change == NULL)
		return EINVAL;
	memset(change, 0, sizeof(*change));
	error = key_valid(key);
	if (error != 0)
		return error;

	/* A removal has nothing to tell but itself. */
	error = patch_new(&patch);
	if (error != 0)
		return error;

	/* Makes the change of the message. */
	error = change_new(key, MB_OP_REMOVE, patch, change);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the change. */
	return 0;
}

/*
 * Makes the change that sends a message.
 *
 * It has a uuid of its own and no message's key.  Addresses and the
 * Message-ID must be as they are: one that would have to be made fit is
 * refused.  A patch too long for the queue gives EMSGSIZE.
 */
int
mb_change_send(
	const struct mb_letter *letter,
	struct ol_change *change)
{
	struct mj_value *patch;
	char uuid[37];
	char object[41];
	char *text;
	size_t length;
	int error;

	/* Leaves the change empty until it is whole. */
	if (change == NULL)
		return EINVAL;
	memset(change, 0, sizeof(*change));
	error = letter_check(letter);
	if (error != 0)
		return error;

	/* Names the letter before it has a key. */
	error = mb_uuid_new(uuid);
	if (error != 0)
		return error;
	snprintf(object, sizeof(object), "new-%s", uuid);

	/* Builds the patch. */
	error = letter_patch(letter, &patch);
	if (error != 0)
		return error;

	/* Refuses one the queue could not hold. */
	text = NULL;
	length = 0U;
	error = ol_json_write(patch, &text, &length);
	free(text);
	if (error == 0 && length > OL_QUEUE_PATCH_MAX)
		error = EMSGSIZE;
	if (error != 0) {
		mj_free(patch);
		return error;
	}

	/* Makes the change and gives it the letter's uuid. */
	error = change_new(object, MB_OP_SEND, patch, change);
	if (error != 0)
		return error;
	memcpy(change->uuid, uuid, sizeof(change->uuid));

	/* Succeeded: the caller owns the change. */
	return 0;
}

/*
 * Joins a later change of a message into an earlier one not sent yet.
 *
 * A second read replaces the first; a move that starts where the earlier one
 * ended becomes one move from the first folder to the last.  Nothing else is
 * joined, and then the earlier change is as it was.
 */
int
mb_change_join(
	struct ol_change *earlier,
	const struct ol_change *later)
{
	int compare;
	int joined;

	/* Only changes of one operation on one message, never sent, are joined. */
	if (earlier == NULL || later == NULL)
		return 0;
	if (earlier->unsure != 0 || earlier->op != later->op)
		return 0;
	if (earlier->object == NULL || later->object == NULL)
		return 0;
	compare = strcmp(earlier->object, later->object);
	if (compare != 0)
		return 0;

	/* Joins by the operation. */
	switch (earlier->op) {
	case MB_OP_READ:
		joined = join_read(earlier, later);
		break;
	case MB_OP_MOVE:
		joined = join_move(earlier, later);
		break;
	default:
		joined = 0;
		break;
	}

	/* Reports whether the earlier change now holds both. */
	return joined;
}

/*
 * Gives the folder a move goes to.
 */
int
mb_change_move_to(
	const struct ol_change *change,
	char to[MB_STREAM_ROOM])
{
	char from[MB_STREAM_ROOM];
	char target[MB_STREAM_ROOM];
	int readable;

	/* Leaves the folder empty unless the change is a move. */
	if (change == NULL || to == NULL)
		return EINVAL;
	to[0] = '\0';
	if (change->op != MB_OP_MOVE)
		return EINVAL;

	/* Reads the patch's folders. */
	readable = patch_read_move(change->patch, from, target);
	if (readable == 0)
		return EINVAL;

	/* Succeeded: the folder it goes to. */
	memcpy(to, target, sizeof(target));
	return 0;
}

/*
 * Lays the waiting changes of one message over it, in their order.
 *
 * A change the service refused (blocked) is not laid over, so the message
 * shows as the service has it; neither is one that cannot be read, a send or
 * an operation nobody knows.
 */
int
mb_overlay(
	struct mb_item *item,
	char stream[MB_STREAM_ROOM],
	int *hidden,
	const struct ol_change *const *changes,
	size_t count)
{
	const struct ol_change *change;
	char from[MB_STREAM_ROOM];
	char to[MB_STREAM_ROOM];
	size_t at;
	int readable;
	int flag;

	/* Refuses a missing argument before anything is laid over. */
	if (item == NULL || stream == NULL || hidden == NULL)
		return EINVAL;
	*hidden = 0;
	if (changes == NULL && count != 0U)
		return EINVAL;
	for (at = 0U; at < count; at++) {
		if (changes[at] == NULL)
			return EINVAL;
	}

	/* Applies one change after another. */
	for (at = 0U; at < count; at++) {
		change = changes[at];

		/* A refused change shows the message as the service has it. */
		if (change->state == OL_CHANGE_BLOCKED)
			continue;

		/* Applies what the change does, when its patch can be read. */
		switch (change->op) {
		case MB_OP_READ:
			readable = patch_read_flag(change->patch, &flag);
			if (readable != 0)
				item->read = flag;
			break;
		case MB_OP_MOVE:
			readable = patch_read_move(change->patch, from, to);
			if (readable != 0)
				memcpy(stream, to, sizeof(to));
			break;
		case MB_OP_REMOVE:
			readable = patch_version_ok(change->patch);
			if (readable != 0)
				*hidden = 1;
			break;
		default:
			break;
		}
	}

	/* Succeeded: the message shows as it will be. */
	return 0;
}

/*
 * Gives the key a message has now, following the marks of its moves.
 *
 * A mark is followed only when the message is there under the new key, so
 * there is no moment in which it is nowhere.  At most eight steps are taken.
 * A mark that cannot be read ends the way.
 */
int
mb_moved_follow(
	struct ol_db *db,
	const char *key,
	char now[MB_KEY_ROOM])
{
	char next[MB_KEY_ROOM];
	size_t length;
	unsigned step;
	int found;
	int error;

	/* Leaves the key empty until the start is known to be good. */
	if (now == NULL)
		return EINVAL;
	now[0] = '\0';
	if (db == NULL)
		return EINVAL;
	error = key_valid(key);
	if (error != 0)
		return error;

	/* Starts where the caller is and takes one mark after another. */
	length = strlen(key);
	memcpy(now, key, length + 1U);
	for (step = 0U; step < MOVED_STEPS_MAX; step++) {
		error = moved_next(db, now, next, &found);
		if (error != 0) {
			now[0] = '\0';
			return error;
		}
		if (found == 0)
			break;
		length = strlen(next);
		memcpy(now, next, length + 1U);
	}

	/* Succeeded: the key the message has now. */
	return 0;
}

/*
 * Puts the mark of a move from key to now into a batch, and removes a mark
 * that would lead back from now.
 */
int
mb_moved_put(
	struct ol_batch *batch,
	const char *key,
	const char *now)
{
	struct mj_value *root;
	char mark[MARK_ROOM];
	int compare;
	int error;

	/* Refuses keys of wrong shapes. */
	if (batch == NULL)
		return EINVAL;
	error = key_valid(key);
	if (error != 0)
		return error;
	error = key_valid(now);
	if (error != 0)
		return error;

	/* Writes the mark, unless the message is where it was. */
	compare = strcmp(key, now);
	if (compare != 0) {
		error = patch_new(&root);
		if (error != 0)
			return error;
		error = ol_json_set_text(root, "to", now);
		snprintf(mark, sizeof(mark), MOVED_PREFIX "%s", key);
		if (error == 0)
			error = record_put(batch, mark, root);
		mj_free(root);
		if (error != 0)
			return error;
	}

	/* A message that is back where it was has no mark of leaving it. */
	snprintf(mark, sizeof(mark), MOVED_PREFIX "%s", now);
	error = ol_batch_delete(batch, mark);
	if (error != 0)
		return error;

	/* Succeeded: the batch holds the move. */
	return 0;
}

/*
 * Reads how far the body of a message is; MB_BODY_NOT_ASKED when nothing is
 * told or the word is not known.
 */
int
mb_body_state_read(
	struct ol_db *db,
	const char *key,
	unsigned *state,
	char word[33],
	int64_t *opened)
{
	struct mj_value *root;
	char mark[MARK_ROOM];
	const char *state_word;
	const char *error_word;
	unsigned known;
	unsigned at;
	int64_t when;
	size_t length;
	int compare;
	int error;

	/* Leaves the outputs empty until the record is read. */
	if (state == NULL || word == NULL || opened == NULL)
		return EINVAL;
	*state = MB_BODY_NOT_ASKED;
	word[0] = '\0';
	*opened = 0;
	if (db == NULL)
		return EINVAL;
	error = key_valid(key);
	if (error != 0)
		return error;

	/* Takes the record; without one nothing was asked. */
	snprintf(mark, sizeof(mark), BODY_PREFIX "%s", key);
	error = record_read(db, mark, &root);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Reads its fields. */
	state_word = NULL;
	error_word = NULL;
	when = 0;
	length = 0U;
	error = record_text(root, "state", &state_word);
	if (error == 0)
		error = record_text(root, "error", &error_word);
	if (error == 0)
		error = record_number(root, "opened", 0, INT64_MIN, INT64_MAX, &when);
	if (error == 0 && error_word != NULL)
		length = strlen(error_word);
	if (error == 0 && length > 32U)
		error = EINVAL;
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Finds the state by its word. */
	known = MB_BODY_NOT_ASKED;
	for (at = MB_BODY_ASKED; state_word != NULL && at <= MB_BODY_FAILED; at++) {
		compare = strcmp(state_word, body_words[at]);
		if (compare == 0)
			known = at;
	}

	/* Succeeded: fills the outputs before the tree goes. */
	*state = known;
	if (error_word != NULL)
		memcpy(word, error_word, length + 1U);
	*opened = when;
	mj_free(root);
	return 0;
}

/*
 * Puts how far the body of a message is into a batch; MB_BODY_NOT_ASKED takes
 * the record away.
 */
int
mb_body_state_put(
	struct ol_batch *batch,
	const char *key,
	unsigned state,
	const char *word,
	int64_t opened)
{
	struct mj_value *root;
	char mark[MARK_ROOM];
	size_t length;
	int error;

	/* Refuses a state that is none and a word too long. */
	if (batch == NULL || state > MB_BODY_FAILED)
		return EINVAL;
	error = key_valid(key);
	if (error != 0)
		return error;
	if (word == NULL)
		word = "";
	length = strlen(word);
	if (length > 32U)
		return EINVAL;
	snprintf(mark, sizeof(mark), BODY_PREFIX "%s", key);

	/* Nothing asked is no record. */
	if (state == MB_BODY_NOT_ASKED) {
		error = ol_batch_delete(batch, mark);
		if (error != 0)
			return error;
		return 0;
	}

	/* Writes the record in its order. */
	error = patch_new(&root);
	if (error != 0)
		return error;
	error = ol_json_set_text(root, "state", body_words[state]);
	if (error == 0)
		error = ol_json_set_text(root, "error", word);
	if (error == 0)
		error = ol_json_set_integer(root, "opened", opened);
	if (error == 0)
		error = record_put(batch, mark, root);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded: the batch holds the state. */
	return 0;
}

/*
 * Reads the last search; all empty when none was asked.
 */
int
mb_found_read(
	struct ol_db *db,
	struct mb_found *found)
{
	struct mj_value *root;
	int error;

	/* Leaves the search empty until it is read. */
	if (found == NULL)
		return EINVAL;
	memset(found, 0, sizeof(*found));
	if (db == NULL)
		return EINVAL;

	/* Takes the record; without one there was no search. */
	error = record_read(db, FOUND_KEY, &root);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* Reads its fields. */
	error = found_read_fields(root, found);
	mj_free(root);
	if (error != 0) {
		mb_found_clear(found);
		return error;
	}

	/* Succeeded: the caller owns the texts. */
	return 0;
}

/*
 * Puts the last search into a batch.
 */
int
mb_found_put(
	struct ol_batch *batch,
	const struct mb_found *found)
{
	struct mj_value *root;
	const char *word;
	int done;
	int more;
	int error;

	/* A search has its words and a serial. */
	if (batch == NULL || found == NULL || found->text == NULL || found->serial < 0)
		return EINVAL;
	word = found->word;
	if (word == NULL)
		word = "";
	done = 0;
	if (found->done != 0)
		done = 1;
	more = 0;
	if (found->more != 0)
		more = 1;

	/* Writes the record in its order. */
	error = patch_new(&root);
	if (error != 0)
		return error;
	error = ol_json_set_integer(root, "serial", found->serial);
	if (error == 0)
		error = ol_json_set_text(root, "text", found->text);
	if (error == 0)
		error = ol_json_set_integer(root, "done", done);
	if (error == 0)
		error = ol_json_set_integer(root, "more", more);
	if (error == 0)
		error = ol_json_set_text(root, "error", word);
	if (error == 0)
		error = record_put(batch, FOUND_KEY, root);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded: the batch holds the search. */
	return 0;
}

/*
 * Releases the texts of a search and makes it empty.
 */
void
mb_found_clear(
	struct mb_found *found)
{
	/* Clearing nothing is allowed. */
	if (found == NULL)
		return;

	/* Releases the two texts and forgets them. */
	free(found->text);
	free(found->word);
	memset(found, 0, sizeof(*found));
}

/*
 * Gives the key of a result of a search: k/found/<serial>/<message's key>.
 */
int
mb_found_key(
	int64_t serial,
	const char *key,
	char *found_key,
	size_t room)
{
	int written;
	int error;

	/* Refuses a missing output and a key of a wrong shape. */
	if (found_key == NULL)
		return EINVAL;
	if (room != 0U)
		found_key[0] = '\0';
	if (serial < 0)
		return EINVAL;
	error = key_valid(key);
	if (error != 0)
		return error;

	/* Forms the key. */
	written = snprintf(found_key, room, FOUND_PREFIX "%lld/%s", (long long)serial, key);
	if (written < 0)
		return EINVAL;

	/* A cut key would name another result, and the table takes no longer one. */
	if ((size_t)written >= room || (size_t)written > OL_DB_KEY_MAX) {
		if (room != 0U)
			found_key[0] = '\0';
		return EMSGSIZE;
	}

	/* Succeeded: the key is filled. */
	return 0;
}

/*
 * Deletes, in a batch, the results of every search but the one of serial.
 */
int
mb_found_forget(
	struct ol_db *db,
	struct ol_batch *batch,
	int64_t serial)
{
	char keep[64];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	const char *after;
	size_t keep_length;
	size_t key_length;
	int compare;
	int error;

	/* Takes the start of the keys to keep, up to and with the serial's slash. */
	if (db == NULL || batch == NULL || serial < 0)
		return EINVAL;
	snprintf(keep, sizeof(keep), FOUND_PREFIX "%lld/", (long long)serial);
	keep_length = strlen(keep);

	/* Goes through the results and deletes those of other searches. */
	after = NULL;
	for (;;) {
		/* Finds the next result. */
		error = ol_db_next(db, FOUND_PREFIX, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		key_length = strlen(key);
		memcpy(previous, key, key_length + 1U);
		after = previous;

		/* Keeps the ones of this search. */
		compare = strncmp(key, keep, keep_length);
		if (compare == 0)
			continue;

		/* Deletes the other. */
		error = ol_batch_delete(batch, key);
		if (error != 0)
			return error;
	}

	/* Succeeded: the batch holds the deletions. */
	return 0;
}

/*
 * Puts the mark of which change sent a draft written in Mail, so that the
 * window can tell it later, also after the change is done.
 */
int
mb_sent_draft_put(
	struct ol_batch *batch,
	const char *draft,
	const char *uuid,
	int64_t at)
{
	struct mj_value *root;
	char mark[SENT_DRAFT_ROOM];
	int draft_ok;
	int uuid_ok;
	int error;

	/* Refuses names that are no uuids. */
	if (batch == NULL)
		return EINVAL;
	draft_ok = uuid_valid(draft);
	uuid_ok = uuid_valid(uuid);
	if (draft_ok == 0 || uuid_ok == 0)
		return EINVAL;
	snprintf(mark, sizeof(mark), SENT_DRAFT_PREFIX "%s", draft);

	/* Writes the change and when. */
	error = patch_new(&root);
	if (error != 0)
		return error;
	error = ol_json_set_text(root, "change", uuid);
	if (error == 0)
		error = ol_json_set_integer(root, "at", at);
	if (error == 0)
		error = record_put(batch, mark, root);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded: the batch holds the mark. */
	return 0;
}

/*
 * Reads which change sent a draft; ENOENT when none did.
 */
int
mb_sent_draft_read(
	struct ol_db *db,
	const char *draft,
	char uuid[37],
	int64_t *at)
{
	struct mj_value *root;
	char mark[SENT_DRAFT_ROOM];
	const char *change;
	int64_t when;
	int shaped;
	int error;

	/* Leaves the outputs empty until the mark is read. */
	if (uuid == NULL || at == NULL)
		return EINVAL;
	uuid[0] = '\0';
	*at = 0;
	if (db == NULL)
		return EINVAL;
	shaped = uuid_valid(draft);
	if (shaped == 0)
		return EINVAL;
	snprintf(mark, sizeof(mark), SENT_DRAFT_PREFIX "%s", draft);

	/* Takes the record. */
	error = record_read(db, mark, &root);
	if (error != 0)
		return error;

	/* Reads the change it names. */
	change = NULL;
	when = 0;
	error = record_text(root, "change", &change);
	if (error == 0)
		error = record_number(root, "at", 0, INT64_MIN, INT64_MAX, &when);
	if (error == 0) {
		shaped = uuid_valid(change);
		if (shaped == 0)
			error = EINVAL;
	}
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Succeeded: fills the outputs before the tree goes. */
	memcpy(uuid, change, 37U);
	*at = when;
	mj_free(root);
	return 0;
}

/* Tells whether a text is a stream's name: sixteen lower-case hex digits. */
static int
stream_valid(
	const char *stream)
{
	size_t at;
	char byte;

	/* An absent stream is none. */
	if (stream == NULL)
		return 0;

	/* Each of the sixteen is a digit or a to f. */
	for (at = 0U; at < STREAM_LENGTH; at++) {
		byte = stream[at];
		if ((byte < '0' || byte > '9') && (byte < 'a' || byte > 'f'))
			return 0;
	}

	/* And there is nothing after them. */
	if (stream[STREAM_LENGTH] != '\0')
		return 0;

	/* Succeeded: a stream's name. */
	return 1;
}

/* Tells whether a text is a uuid: 36 hex digits and dashes. */
static int
uuid_valid(
	const char *uuid)
{
	size_t length;
	size_t span;

	/* An absent one is none. */
	if (uuid == NULL)
		return 0;
	length = strlen(uuid);
	if (length != 36U)
		return 0;

	/* Only the letters of a uuid. */
	span = strspn(uuid, "0123456789abcdefABCDEF-");
	if (span != length)
		return 0;

	/* Succeeded: shaped like a uuid. */
	return 1;
}

/* Checks that a text is a message's key, i/<stream>/<id>. */
static int
key_valid(
	const char *key)
{
	char stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	size_t length;
	int is_stream;
	int error;

	/* A key has at most 480 bytes. */
	if (key == NULL)
		return EINVAL;
	length = strlen(key);
	if (length >= MB_KEY_ROOM)
		return EINVAL;

	/* It splits into a whole stream's name and an id. */
	error = mb_key_split(key, stream, id, sizeof(id));
	if (error != 0)
		return EINVAL;
	is_stream = stream_valid(stream);
	if (is_stream == 0)
		return EINVAL;

	/* Succeeded: a message's key. */
	return 0;
}

/* Makes an object holding the version, which every patch and mark starts with. */
static int
patch_new(
	struct mj_value **patch)
{
	struct mj_value *root;
	int error;

	/* Makes the object. */
	*patch = NULL;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	/* Writes the version first. */
	error = ol_json_set_integer(root, "v", PATCH_VERSION);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Succeeded: the caller owns the object. */
	*patch = root;
	return 0;
}

/* Tells whether a patch is an object of the version written here. */
static int
patch_version_ok(
	struct mj_value *patch)
{
	int64_t version;
	int error;

	/* Reads the version of an object. */
	if (patch == NULL || patch->type != MJ_OBJECT)
		return 0;
	error = record_number(patch, "v", 0, PATCH_VERSION, PATCH_VERSION, &version);
	if (error != 0 || version != PATCH_VERSION)
		return 0;

	/* Succeeded: a patch this code reads. */
	return 1;
}

/* Reads the flag of a read patch; 0 when it cannot be read. */
static int
patch_read_flag(
	struct mj_value *patch,
	int *flag)
{
	struct mj_value *member;
	int64_t number;
	int readable;
	int error;

	/* Only a patch of this version is read. */
	readable = patch_version_ok(patch);
	if (readable == 0)
		return 0;

	/* The flag must be there, as 0 or 1. */
	member = mj_get(patch, "read");
	if (member == NULL)
		return 0;
	error = record_number(patch, "read", 0, 0, 1, &number);
	if (error != 0)
		return 0;

	/* Succeeded: the flag. */
	*flag = (int)number;
	return 1;
}

/* Reads the folders of a move patch; 0 when it cannot be read. */
static int
patch_read_move(
	struct mj_value *patch,
	char from[MB_STREAM_ROOM],
	char to[MB_STREAM_ROOM])
{
	const char *from_text;
	const char *to_text;
	int readable;
	int from_ok;
	int to_ok;

	/* Only a patch of this version is read. */
	readable = patch_version_ok(patch);
	if (readable == 0)
		return 0;

	/* Both folders must be stream names. */
	from_text = ol_json_text(patch, "from");
	to_text = ol_json_text(patch, "to");
	from_ok = stream_valid(from_text);
	to_ok = stream_valid(to_text);
	if (from_ok == 0 || to_ok == 0)
		return 0;

	/* Succeeded: both names. */
	memcpy(from, from_text, MB_STREAM_ROOM);
	memcpy(to, to_text, MB_STREAM_ROOM);
	return 1;
}

/* Makes the patch of a move. */
static int
patch_make_move(
	const char *from,
	const char *to,
	struct mj_value **patch)
{
	struct mj_value *root;
	int error;

	/* Starts with the version. */
	error = patch_new(&root);
	if (error != 0)
		return error;

	/* Adds both folders. */
	error = ol_json_set_text(root, "from", from);
	if (error == 0)
		error = ol_json_set_text(root, "to", to);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Succeeded: the caller owns the patch. */
	*patch = root;
	return 0;
}

/* Gives a change its object, operation and patch; the patch is taken over even on failure. */
static int
change_new(
	const char *object,
	unsigned op,
	struct mj_value *patch,
	struct ol_change *change)
{
	char *copy;

	/* The change owns its copy of the object. */
	copy = strdup(object);
	if (copy == NULL) {
		mj_free(patch);
		return ENOMEM;
	}

	/* Fills the change; the queue gives the rest. */
	change->object = copy;
	change->op = op;
	change->patch = patch;
	change->state = OL_CHANGE_WAITING;

	/* Succeeded: the change is whole. */
	return 0;
}

/* Checks that a text is there and stays as it is when made fit for a record. */
static int
text_unchanged(
	const char *text)
{
	char *clean;
	size_t length;
	int compare;
	int error;

	/* An absent or empty text is refused. */
	if (text == NULL || text[0] == '\0')
		return EINVAL;

	/* Cleans it, without room to grow. */
	length = strlen(text);
	error = mb_text_clean(text, length, length, &clean);
	if (error != 0)
		return error;

	/* A control or a broken byte would have changed it. */
	compare = strcmp(clean, text);
	free(clean);
	if (compare != 0)
		return EINVAL;

	/* Succeeded: the text is fit as it is. */
	return 0;
}

/* Checks that a letter can be sent. */
static int
letter_check(
	const struct mb_letter *letter)
{
	size_t at;
	int error;

	/* A letter names its Message-ID, its sender and at least one receiver. */
	if (letter == NULL || letter->to == NULL || letter->to_count == 0U)
		return EINVAL;
	error = text_unchanged(letter->message_id);
	if (error != 0)
		return error;
	error = text_unchanged(letter->from);
	if (error != 0)
		return error;

	/* Every receiver is an address as it is. */
	for (at = 0U; at < letter->to_count; at++) {
		error = text_unchanged(letter->to[at]);
		if (error != 0)
			return error;
	}

	/* The message it answers, when told, is a message's key. */
	if (letter->reply_key != NULL) {
		error = key_valid(letter->reply_key);
		if (error != 0)
			return error;
	}

	/* Succeeded: the letter can be sent. */
	return 0;
}

/* Adds every receiver of a letter, none left out. */
static int
letter_add_receivers(
	struct mj_value *patch,
	const struct mb_letter *letter)
{
	struct mj_value *array;
	struct mj_value *node;
	size_t at;
	int error;

	/* Makes the list and hands it to the patch at once. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	error = mj_attach(patch, "to", array);
	if (error != 0) {
		mj_free(array);
		return error;
	}

	/* Adds a string for each address. */
	for (at = 0U; at < letter->to_count; at++) {
		node = mj_new(MJ_STRING);
		if (node == NULL)
			return ENOMEM;
		mj_append(array, node);
		node->text = strdup(letter->to[at]);
		if (node->text == NULL)
			return ENOMEM;
	}

	/* Succeeded: the patch holds every receiver. */
	return 0;
}

/* Makes the patch of a letter that was checked. */
static int
letter_patch(
	const struct mb_letter *letter,
	struct mj_value **patch)
{
	struct mj_value *root;
	const char *subject;
	char *clean;
	size_t length;
	int error;

	/* Cuts the subject to what a record holds. */
	*patch = NULL;
	subject = letter->subject;
	if (subject == NULL)
		subject = "";
	length = strlen(subject);
	error = mb_text_clean(subject, length, MB_SUBJECT_MAX, &clean);
	if (error != 0)
		return error;

	/* Builds the patch in its order. */
	error = patch_new(&root);
	if (error != 0) {
		free(clean);
		return error;
	}
	error = ol_json_set_text(root, "mid", letter->message_id);
	if (error == 0)
		error = ol_json_set_text(root, "from", letter->from);
	if (error == 0)
		error = letter_add_receivers(root, letter);
	if (error == 0)
		error = ol_json_set_text(root, "subject", clean);
	free(clean);
	if (error == 0 && letter->reply_key != NULL)
		error = ol_json_set_text(root, "reply", letter->reply_key);
	if (error == 0 && letter->draft != NULL && letter->draft[0] != '\0')
		error = ol_json_set_text(root, "draft", letter->draft);
	if (error != 0) {
		mj_free(root);
		return error;
	}

	/* Succeeded: the caller owns the patch. */
	*patch = root;
	return 0;
}

/* Replaces an earlier read patch with the later flag. */
static int
join_read(
	struct ol_change *earlier,
	const struct ol_change *later)
{
	struct mj_value *patch;
	int earlier_flag;
	int later_flag;
	int readable;
	int error;

	/* Both patches must be read. */
	readable = patch_read_flag(earlier->patch, &earlier_flag);
	if (readable == 0)
		return 0;
	readable = patch_read_flag(later->patch, &later_flag);
	if (readable == 0)
		return 0;

	/* Builds the whole new patch before the old one goes. */
	error = patch_new(&patch);
	if (error != 0)
		return 0;
	error = ol_json_set_integer(patch, "read", later_flag);
	if (error != 0) {
		mj_free(patch);
		return 0;
	}

	/* Succeeded: the earlier change now says the later flag. */
	mj_free(earlier->patch);
	earlier->patch = patch;
	return 1;
}

/* Makes one move of two that follow each other. */
static int
join_move(
	struct ol_change *earlier,
	const struct ol_change *later)
{
	struct mj_value *patch;
	char from[MB_STREAM_ROOM];
	char middle[MB_STREAM_ROOM];
	char later_from[MB_STREAM_ROOM];
	char to[MB_STREAM_ROOM];
	int readable;
	int compare;
	int error;

	/* Both patches must be read. */
	readable = patch_read_move(earlier->patch, from, middle);
	if (readable == 0)
		return 0;
	readable = patch_read_move(later->patch, later_from, to);
	if (readable == 0)
		return 0;

	/* The later move starts where the earlier one ends. */
	compare = strcmp(middle, later_from);
	if (compare != 0)
		return 0;

	/* Builds the whole new patch before the old one goes. */
	error = patch_make_move(from, to, &patch);
	if (error != 0)
		return 0;

	/* Succeeded: the earlier change now moves from the first folder to the last. */
	mj_free(earlier->patch);
	earlier->patch = patch;
	return 1;
}

/* Takes and parses the record of a mark; ENOENT when there is none. */
static int
record_read(
	struct ol_db *db,
	const char *key,
	struct mj_value **root)
{
	struct mj_value *parsed;
	void *value;
	size_t length;
	int64_t version;
	int error;

	/* Takes the bytes. */
	*root = NULL;
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error != 0)
		return error;

	/* Parses them. */
	parsed = NULL;
	error = ol_json_parse(value, length, &parsed);
	free(value);
	if (error != 0)
		return error;

	/* Checks the shape and the version. */
	version = 0;
	if (parsed->type != MJ_OBJECT)
		error = EINVAL;
	if (error == 0)
		error = record_number(parsed, "v", 0, 1, INT64_MAX, &version);
	if (error == 0 && version == 0)
		error = EINVAL;
	if (error == 0 && version > PATCH_VERSION)
		error = ENOTSUP;
	if (error != 0) {
		mj_free(parsed);
		return error;
	}

	/* Succeeded: the caller owns the tree. */
	*root = parsed;
	return 0;
}

/* Writes a mark and puts it into a batch. */
static int
record_put(
	struct ol_batch *batch,
	const char *key,
	const struct mj_value *root)
{
	char *value;
	size_t length;
	int error;

	/* Writes the record. */
	value = NULL;
	length = 0U;
	error = ol_json_write(root, &value, &length);
	if (error != 0)
		return error;

	/* Puts it under its key. */
	error = ol_batch_put(batch, key, value, length);
	free(value);
	if (error != 0)
		return error;

	/* Succeeded: the batch holds the record. */
	return 0;
}

/* Gives a text of a record, borrowed from the tree; NULL when absent. */
static int
record_text(
	struct mj_value *root,
	const char *name,
	const char **text)
{
	struct mj_value *member;

	/* An absent member reads as no text. */
	*text = NULL;
	member = mj_get(root, name);
	if (member == NULL)
		return 0;

	/* It must be a string. */
	if (member->type != MJ_STRING)
		return EINVAL;

	/* Succeeded: the tree's text. */
	*text = member->text;
	return 0;
}

/* Reads a whole number of a record within its limits; fallback when it is absent. */
static int
record_number(
	struct mj_value *root,
	const char *name,
	int64_t fallback,
	int64_t lowest,
	int64_t highest,
	int64_t *number)
{
	struct mj_value *member;
	int64_t told;
	int error;

	/* An absent member reads as the fallback. */
	*number = fallback;
	member = mj_get(root, name);
	if (member == NULL)
		return 0;

	/* It must be a number, not a string of digits. */
	if (member->type != MJ_NUMBER)
		return EINVAL;
	error = ol_json_integer(root, name, &told);
	if (error != 0)
		return EINVAL;

	/* It must be within its limits. */
	if (told < lowest || told > highest)
		return EINVAL;

	/* Succeeded: the number. */
	*number = told;
	return 0;
}

/* Takes the next step of a move; found is 0 when the way ends here. */
static int
moved_next(
	struct ol_db *db,
	const char *key,
	char next[MB_KEY_ROOM],
	int *found)
{
	struct mj_value *root;
	char mark[MARK_ROOM];
	const char *to;
	void *value;
	size_t length;
	int gone;
	int error;

	/* Takes the mark; none, or one that cannot be read, ends the way. */
	*found = 0;
	snprintf(mark, sizeof(mark), MOVED_PREFIX "%s", key);
	error = record_read(db, mark, &root);
	if (error == ENOENT || error == EINVAL || error == EMSGSIZE)
		return 0;
	if (error != 0)
		return error;

	/* The mark names a message's key. */
	to = ol_json_text(root, "to");
	error = key_valid(to);
	if (error != 0) {
		mj_free(root);
		return 0;
	}
	length = strlen(to);
	memcpy(next, to, length + 1U);
	mj_free(root);

	/* The step is taken only when the message is there. */
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(db, next, &value, &length, &gone);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	free(value);
	if (gone == 0)
		*found = 1;

	/* Succeeded: found tells whether next is the message's key. */
	return 0;
}

/* Reads the fields of the record of a search. */
static int
found_read_fields(
	struct mj_value *root,
	struct mb_found *found)
{
	const char *text;
	const char *word;
	int64_t serial;
	int64_t done;
	int64_t more;
	int error;

	/* Reads each field; the serial and the words are always there. */
	text = NULL;
	word = NULL;
	serial = -1;
	error = record_number(root, "serial", -1, 0, INT64_MAX, &serial);
	if (error == 0 && serial < 0)
		error = EINVAL;
	if (error == 0)
		error = record_text(root, "text", &text);
	if (error == 0 && text == NULL)
		error = EINVAL;
	if (error == 0)
		error = record_number(root, "done", 0, 0, 1, &done);
	if (error == 0)
		error = record_number(root, "more", 0, 0, 1, &more);
	if (error == 0)
		error = record_text(root, "error", &word);
	if (error != 0)
		return error;

	/* Copies the searched words. */
	found->serial = serial;
	found->done = (int)done;
	found->more = (int)more;
	found->text = strdup(text);
	if (found->text == NULL)
		return ENOMEM;

	/* Copies why it failed, when it did. */
	if (word != NULL && word[0] != '\0') {
		found->word = strdup(word);
		if (found->word == NULL)
			return ENOMEM;
	}

	/* Succeeded: the search holds the record. */
	return 0;
}
