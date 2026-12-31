/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of Mail on their way to the service (change.h).
 *
 * A change names a message by the key it had when the user made it; the marks
 * of the moves lead to the key it has now.  A message is never removed for
 * good unless the service says it is in the trash just before, and a move
 * whose answer was cut is settled by asking where the message is.  When a
 * message gets a new key, its body goes there before the old files go, so
 * that stopping at any step loses neither the message nor its body.
 */

#include "userland/desktop/mailsync/change.h"
#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailsync/waiting.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <syslog.h>
#include <unistd.h>

/* Room of the path of a body's file. */
#define BODY_PATH_ROOM		4096U

/* The flag of a change that does not set one. */
#define FLAG_NONE		(-1)

#ifdef MAIL_CHANGE_TEST_HOOKS
extern void mail_change_test_stop(const char *tag);
#define CHANGE_STOP(tag)	mail_change_test_stop(tag)
#else
#define CHANGE_STOP(tag)	((void)0)
#endif

/* A message a change is about, as the table has it now. */
struct change_place {
	char key[MB_KEY_ROOM];
	char stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
};

static void change_message(struct mail_change *state, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void change_read_flag(struct mail_change *state, const struct change_place *place, int flag, struct ol_settle *settle, struct ol_outcome *outcome);
static void change_move(struct mail_change *state, const struct change_place *place, const char *to, struct ol_settle *settle, struct ol_outcome *outcome);
static void change_remove(struct mail_change *state, const struct change_place *place, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned change_probe_move(struct mail_change *state, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int change_check(const struct mail_change *state, const struct ol_change *change, int *flag, char to[MB_STREAM_ROOM], struct ol_outcome *outcome);
static int change_place(struct mail_change *state, const struct ol_change *change, struct change_place *place, struct ol_outcome *outcome);
static void change_item(struct mail_change *state, const char *from_key, const char *key, int flag, struct ol_settle *settle, struct ol_outcome *outcome);
static int item_with_flag(struct ol_settle *settle, int flag);
static void change_moved(struct mail_change *state, const char *old_key, const char *new_key);
static int body_link(const struct mail_change *state, const char *old_key, const char *new_key, unsigned what);
static void body_forget(const struct mail_change *state, const char *old_key, unsigned what);
static void body_parents(char *path);
static int folder_find(struct mail_change *state, const char *stream, struct mb_folder **folders, size_t *count, const struct mb_folder **folder);
static int stream_is_trash(struct mail_change *state, const char *stream, int *trash);
static void sending_fill(struct mail_change *state, struct mail_sending *sending);
static void touched(const struct mail_change *state, const char *stream);
static void touched_sent(struct mail_change *state);
static void outcome_reset(struct ol_outcome *outcome);
static void outcome_refuse(struct ol_outcome *outcome, const char *word);

/*
 * Tells how a change may be sent again: a read and a removal give the same
 * result when repeated, a move and a send are asked about first.
 */
unsigned
mail_change_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;

	/* Only the two that cannot be sent again as they are. */
	if (change->op == MB_OP_MOVE || change->op == MB_OP_SEND)
		return OL_HOW_PROBE;

	/* Succeeded: the rest can be repeated. */
	return OL_HOW_REPEAT;
}

/*
 * Makes the request of one change.  On success the settle holds what the
 * table takes in the same commit that drops the change.
 */
void
mail_change_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state = context;
	struct mail_sending sending;

	/* The item handed in is that of the old key; the place now is read. */
	(void)item;
	(void)length;

	/* A change of a message. */
	if (change->op != MB_OP_SEND) {
		change_message(state, change, settle, outcome);
		return;
	}

	/* A message to send, by the rules of sending. */
	if (state->remote->sender == NULL) {
		outcome_refuse(outcome, "refused");
		return;
	}
	sending_fill(state, &sending);
	mail_send(&sending, change, outcome);
	if (outcome->kind == OL_DONE)
		touched_sent(state);
}

/*
 * Tells whether a change whose answer was lost was made.
 */
unsigned
mail_change_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state = context;
	struct mail_sending sending;
	unsigned answer;

	/* A send is told by its stage. */
	outcome_reset(outcome);
	if (change->op == MB_OP_SEND) {
		if (state->remote->sender == NULL) {
			outcome_refuse(outcome, "refused");
			return OL_PROBE_LATER;
		}
		sending_fill(state, &sending);
		answer = mail_send_probe(&sending, change, outcome);
		if (outcome->kind == OL_DONE && answer == OL_PROBE_DONE)
			touched_sent(state);
		return answer;
	}

	/* A move is told by where the message is. */
	if (change->op == MB_OP_MOVE)
		return change_probe_move(state, change, settle, outcome);

	/* Succeeded: the others can be made again. */
	return OL_PROBE_NOT_DONE;
}

/*
 * Asks the service what it has of the message a change is about, before the
 * change is made again or after it conflicted.
 */
void
mail_change_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state = context;
	struct mail_sending sending;
	struct change_place place;
	char now[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	int error;

	/* Forgets what an earlier question found. */
	outcome_reset(outcome);
	(void)snprintf(state->asked, sizeof(state->asked), "%s", change->uuid);
	state->answer = MAIL_NO_PROOF;
	state->found[0] = '\0';

	/* A send is asked of its proof. */
	if (change->op == MB_OP_SEND) {
		if (state->remote->sender == NULL) {
			outcome_refuse(outcome, "refused");
			return;
		}
		sending_fill(state, &sending);
		state->answer = mail_send_now(&sending, change, outcome);
		return;
	}

	/* A message is asked of the folder it is in. */
	if (state->remote->where == NULL) {
		outcome_refuse(outcome, "refused");
		return;
	}
	error = change_place(state, change, &place, outcome);
	if (error != 0)
		return;
	now[0] = '\0';
	state->remote->where(&state->line, place.stream, place.id, now, outcome);
	if (outcome->kind == OL_MISSING) {
		outcome_reset(outcome);
		settle->key = strdup(place.key);
		if (settle->key == NULL)
			outcome->kind = OL_FAILED;
		settle->gone = 1;
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* The item as it stands, under the folder it is in now. */
	(void)snprintf(state->found, sizeof(state->found), "%s", now);
	error = mb_key(now, place.id, key);
	if (error != 0)
		return;
	change_item(state, place.key, key, FLAG_NONE, settle, outcome);
}

/*
 * Tells whether the message is already as the change wants it, from what
 * mail_change_now found.
 */
int
mail_change_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	struct mail_change *state = context;
	struct change_place place;
	struct ol_outcome outcome;
	char to[MB_STREAM_ROOM];
	int compare;
	int error;

	/* Only what was asked about this change counts. */
	compare = strcmp(state->asked, change->uuid);
	if (compare != 0)
		return 0;

	/* A send by its proof, a removal by the message being gone. */
	if (change->op == MB_OP_SEND)
		return state->answer == MAIL_ARRIVED;
	if (change->op == MB_OP_REMOVE)
		return settle->gone;
	if (change->op != MB_OP_MOVE || settle->gone != 0)
		return 0;

	/* A move by the folder the message is in. */
	error = mb_change_move_to(change, to);
	if (error != 0)
		return 0;
	compare = strcmp(state->found, to);
	if (compare != 0)
		return 0;

	/* The body and the mark follow it to its new key. */
	memset(&outcome, 0, sizeof(outcome));
	error = change_place(state, change, &place, &outcome);
	if (error == 0 && settle->key != NULL)
		change_moved(state, place.key, settle->key);
	touched(state, place.stream);
	touched(state, to);
	touched(state, "");

	/* Succeeded: it is moved. */
	return 1;
}

/*
 * Settles a change the service answered with a conflict or with a message it
 * does not have.
 */
unsigned
mail_change_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mail_change *state = context;
	struct change_place place;
	struct ol_outcome scratch;
	int compare;
	int trash;
	int error;

	/* A send never is one to be decided here. */
	if (change->op == MB_OP_SEND)
		return OL_CONFLICT_BLOCK;

	/* A message that is gone needs nothing more. */
	if (settle->gone != 0) {
		touched(state, "");
		return OL_CONFLICT_DONE;
	}

	/*
	 * A removal of a message that left the trash is given up: it is kept,
	 * where it is now.
	 */
	compare = strcmp(state->asked, change->uuid);
	if (change->op != MB_OP_REMOVE || compare != 0 || state->found[0] == '\0')
		return OL_CONFLICT_AGAIN;
	error = stream_is_trash(state, state->found, &trash);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return OL_CONFLICT_AGAIN;
	}
	if (trash != 0)
		return OL_CONFLICT_AGAIN;
	memset(&scratch, 0, sizeof(scratch));
	error = change_place(state, change, &place, &scratch);
	if (error == 0 && settle->key != NULL)
		change_moved(state, place.key, settle->key);
	touched(state, state->found);
	touched(state, "");

	/* Succeeded: the message stays. */
	return OL_CONFLICT_DONE;
}

/*
 * Joins a later change of a message into an earlier one not sent yet.
 */
int
mail_change_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	int joined;

	(void)context;

	/* The rules of the records decide. */
	joined = mb_change_join(earlier, later);

	/* Succeeded: whether earlier holds both. */
	return joined;
}

/*
 * Clears the changes held because their account had been removed: those of
 * messages are dropped, as the table was made again; a send waits for the
 * user, except one already accepted, which only still needs its copy.
 */
int
mail_change_tidy(
	struct ol_db *db,
	struct ol_queue *queue)
{
	struct ol_change change;
	struct mail_stage stage;
	uint64_t after;
	uint64_t seq;
	int returned;
	int compare;
	int error;

	/* Goes through the changes in their order. */
	after = 0U;
	for (;;) {
		error = ol_queue_next(queue, NULL, after, &change);
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		seq = change.seq;
		after = seq;

		/* Only those held for having returned. */
		compare = strcmp(change.error, "returned");
		returned = change.state == OL_CHANGE_BLOCKED && compare == 0;
		error = 0;
		if (returned != 0 && (change.op == MB_OP_READ || change.op == MB_OP_MOVE || change.op == MB_OP_REMOVE)) {
			error = ol_queue_discard(queue, seq);
		} else if (returned != 0 && change.op == MB_OP_SEND) {
			error = mail_stage_read(db, change.uuid, &stage);
			if (error == 0 && stage.stage == MAIL_STAGE_SENT) {
				mail_stage_clear(&stage);
				error = ol_queue_retry(queue, seq, 0);
			} else {
				mail_stage_clear(&stage);
				error = 0;
			}
		}
		ol_change_clear(&change);

		/* One being worked on is left for the next time. */
		if (error != 0 && error != EBUSY)
			return error;
	}

	/* Succeeded: nothing returned is left that the user need not see. */
	return 0;
}

/* Makes the request of a change of a message. */
static void
change_message(
	struct mail_change *state,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct change_place place;
	char to[MB_STREAM_ROOM];
	int flag;
	int error;

	/* Checks the change and the service. */
	outcome_reset(outcome);
	error = change_check(state, change, &flag, to, outcome);
	if (error != 0)
		return;

	/* Finds the message where it is now. */
	error = change_place(state, change, &place, outcome);
	if (error != 0)
		return;

	/* Makes the request of its kind. */
	switch (change->op) {
	case MB_OP_READ:
		change_read_flag(state, &place, flag, settle, outcome);
		break;
	case MB_OP_MOVE:
		change_move(state, &place, to, settle, outcome);
		break;
	default:
		change_remove(state, &place, settle, outcome);
		break;
	}
}

/* Marks a message read or unread. */
static void
change_read_flag(
	struct mail_change *state,
	const struct change_place *place,
	int flag,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	/* One request. */
	state->remote->read(&state->line, place->stream, place->id, flag, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* The flag goes onto the item of the table. */
	change_item(state, place->key, place->key, flag, settle, outcome);
	touched(state, place->stream);
	touched(state, "");
}

/* Moves a message to another folder. */
static void
change_move(
	struct mail_change *state,
	const struct change_place *place,
	const char *to,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mb_folder *folders;
	const struct mb_folder *folder;
	char key[MB_KEY_ROOM];
	char *new_id;
	size_t count;
	int error;

	/* The folder it goes to must be in the table. */
	error = folder_find(state, to, &folders, &count, &folder);
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}
	if (folder == NULL) {
		mb_folders_free(folders, count);
		outcome_refuse(outcome, "gone");
		return;
	}

	/* One request. */
	new_id = NULL;
	CHANGE_STOP("change_before_move");
	state->remote->move(&state->line, place->stream, place->id, folder, &new_id, outcome);
	CHANGE_STOP("change_after_move");
	mb_folders_free(folders, count);
	if (outcome->kind != OL_DONE) {
		free(new_id);
		return;
	}

	/* The message has a new key in its new folder. */
	if (new_id != NULL)
		error = mb_key(to, new_id, key);
	else
		error = mb_key(to, place->id, key);
	free(new_id);
	if (error != 0)
		return;
	change_item(state, place->key, key, FLAG_NONE, settle, outcome);
	if (outcome->kind == OL_DONE)
		change_moved(state, place->key, key);
	touched(state, place->stream);
	touched(state, to);
	touched(state, "");
}

/* Removes a message for good, only while the service has it in the trash. */
static void
change_remove(
	struct mail_change *state,
	const struct change_place *place,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	char now[MB_STREAM_ROOM];
	int trash;
	int error;

	/* Asks first where it is: a message taken back out is kept. */
	now[0] = '\0';
	state->remote->where(&state->line, place->stream, place->id, now, outcome);
	if (outcome->kind == OL_DONE) {
		error = stream_is_trash(state, now, &trash);
		if (error != 0) {
			outcome->kind = OL_FAILED;
			return;
		}
		if (trash == 0) {
			outcome->kind = OL_CONFLICT;
			return;
		}

		/* Removes it; one already gone is removed. */
		outcome_reset(outcome);
		state->remote->remove(&state->line, place->stream, place->id, outcome);
	}
	if (outcome->kind != OL_DONE && outcome->kind != OL_MISSING)
		return;
	outcome_reset(outcome);

	/* The item goes. */
	settle->key = strdup(place->key);
	if (settle->key == NULL) {
		outcome->kind = OL_FAILED;
		return;
	}
	settle->gone = 1;
	touched(state, place->stream);
	touched(state, "");
}

/*
 * Settles a move whose answer was lost by where the message is: there, or in
 * another folder, or nowhere, it is done; where it was, it is made again.
 */
static unsigned
change_probe_move(
	struct mail_change *state,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct change_place place;
	char now[MB_STREAM_ROOM];
	char to[MB_STREAM_ROOM];
	char key[MB_KEY_ROOM];
	int flag;
	int compare_to;
	int compare_from;
	int error;

	/* Checks the change and finds the message as the table has it. */
	error = change_check(state, change, &flag, to, outcome);
	if (error != 0)
		return OL_PROBE_LATER;
	error = change_place(state, change, &place, outcome);
	if (error != 0)
		return OL_PROBE_LATER;

	/* Asks where it is. */
	now[0] = '\0';
	state->remote->where(&state->line, place.stream, place.id, now, outcome);
	if (outcome->kind == OL_MISSING) {
		outcome_reset(outcome);
		settle->key = strdup(place.key);
		if (settle->key == NULL) {
			outcome->kind = OL_FAILED;
			return OL_PROBE_LATER;
		}
		settle->gone = 1;
		touched(state, "");
		return OL_PROBE_DONE;
	}
	if (outcome->kind != OL_DONE)
		return OL_PROBE_LATER;

	/* Still where it was: the move is made again. */
	compare_to = strcmp(now, to);
	compare_from = strcmp(now, place.stream);
	if (compare_to != 0 && compare_from == 0)
		return OL_PROBE_NOT_DONE;

	/* Moved, there or elsewhere: it takes that folder's key. */
	error = mb_key(now, place.id, key);
	if (error != 0)
		return OL_PROBE_DONE;
	change_item(state, place.key, key, FLAG_NONE, settle, outcome);
	if (outcome->kind != OL_DONE)
		return OL_PROBE_LATER;
	change_moved(state, place.key, key);
	touched(state, place.stream);
	touched(state, now);
	touched(state, "");

	/* Succeeded: the move is settled. */
	return OL_PROBE_DONE;
}

/*
 * Checks that the service can make the change and reads its patch.  Not 0:
 * the outcome says why it cannot.
 */
static int
change_check(
	const struct mail_change *state,
	const struct ol_change *change,
	int *flag,
	char to[MB_STREAM_ROOM],
	struct ol_outcome *outcome)
{
	const struct mail_remote *remote;
	int64_t version;
	int64_t read;
	int error;

	/* The service must have the requests of the operation. */
	remote = state->remote;
	*flag = FLAG_NONE;
	to[0] = '\0';
	if ((change->op == MB_OP_READ && remote->read == NULL) ||
	    (change->op == MB_OP_MOVE && (remote->move == NULL || remote->where == NULL)) ||
	    (change->op == MB_OP_REMOVE && (remote->remove == NULL || remote->where == NULL))) {
		outcome_refuse(outcome, "refused");
		return EINVAL;
	}

	/* The operation must be one known, with its patch. */
	version = 0;
	error = EINVAL;
	if (change->patch != NULL && change->patch->type == MJ_OBJECT)
		error = ol_json_integer(change->patch, "v", &version);
	if (error == 0 && version != 1)
		error = EINVAL;
	switch (change->op) {
	case MB_OP_READ:
		read = 0;
		if (error == 0)
			error = ol_json_integer(change->patch, "read", &read);
		if (error == 0)
			*flag = read != 0;
		break;
	case MB_OP_MOVE:
		if (error == 0)
			error = mb_change_move_to(change, to);
		break;
	case MB_OP_REMOVE:
		break;
	default:
		error = EINVAL;
		break;
	}
	if (error != 0) {
		outcome_refuse(outcome, "unreadable");
		return error;
	}

	/* Succeeded: the change can be made. */
	return 0;
}

/* Finds the key a change's message has now, and its parts. */
static int
change_place(
	struct mail_change *state,
	const struct ol_change *change,
	struct change_place *place,
	struct ol_outcome *outcome)
{
	int error;

	/* Follows the marks of its moves. */
	memset(place, 0, sizeof(*place));
	error = EINVAL;
	if (change->object != NULL)
		error = mb_moved_follow(state->line.db, change->object, place->key);
	if (error == 0)
		error = mb_key_split(place->key, place->stream, place->id, sizeof(place->id));
	if (error == EINVAL || error == EMSGSIZE) {
		outcome_refuse(outcome, "unreadable");
		return error;
	}
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return error;
	}

	/* Succeeded: the message's place. */
	return 0;
}

/*
 * Puts into the settle the item of from_key, to be kept under key, with the
 * flag set unless it is FLAG_NONE.  Without an item the table is left as it is.
 */
static void
change_item(
	struct mail_change *state,
	const char *from_key,
	const char *key,
	int flag,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	void *value;
	size_t length;
	int gone;
	int error;

	/* Takes the item as it stands. */
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(state->line.db, from_key, &value, &length, &gone);
	if (error == ENOENT)
		return;
	if (error != 0) {
		outcome->kind = OL_FAILED;
		return;
	}

	/* A read of a message the sync already dropped leaves it dropped. */
	if (flag != FLAG_NONE && gone != 0) {
		free(value);
		return;
	}
	settle->value = value;
	settle->length = length;
	if (flag != FLAG_NONE) {
		error = item_with_flag(settle, flag);
		if (error != 0) {
			free(settle->value);
			settle->value = NULL;
			settle->length = 0U;
			return;
		}
	}

	/* Names the key it goes under. */
	settle->key = strdup(key);
	if (settle->key == NULL) {
		free(settle->value);
		settle->value = NULL;
		settle->length = 0U;
		outcome->kind = OL_FAILED;
	}
}

/* Writes the settle's message again with the read flag set. */
static int
item_with_flag(
	struct ol_settle *settle,
	int flag)
{
	struct mb_item item;
	char *value;
	size_t length;
	int error;

	/* Reads the record. */
	mb_item_init(&item);
	error = mb_item_read(settle->value, settle->length, &item);
	if (error != 0)
		return error;

	/* Writes it with the flag. */
	item.read = flag;
	value = NULL;
	length = 0U;
	error = mb_item_write(&item, &value, &length);
	mb_item_clear(&item);
	if (error != 0)
		return error;
	free(settle->value);
	settle->value = value;
	settle->length = length;

	/* Succeeded: the record has the flag. */
	return 0;
}

/*
 * Gives a moved message its body under its new key and marks where it went.
 * Stopped anywhere and done again, it gives the same; the old files go only
 * once the new ones are told by the table.
 */
static void
change_moved(
	struct mail_change *state,
	const char *old_key,
	const char *new_key)
{
	struct ol_batch *batch;
	unsigned body;
	char word[33];
	int64_t opened;
	int whole;
	int words;
	int compare;
	int error;

	/* A message that kept its key has nothing to take along. */
	compare = strcmp(old_key, new_key);
	if (compare == 0)
		return;

	/* The files get their new names beside the old ones. */
	CHANGE_STOP("change_before_link");
	whole = body_link(state, old_key, new_key, MB_BODY_WHOLE);
	CHANGE_STOP("change_between_links");
	words = body_link(state, old_key, new_key, MB_BODY_WORDS);
	CHANGE_STOP("change_after_link");

	/* The mark and the body's state go into one commit. */
	body = MB_BODY_NOT_ASKED;
	word[0] = '\0';
	opened = 0;
	(void)mb_body_state_read(state->line.db, old_key, &body, word, &opened);
	error = ol_batch_new(&batch);
	if (error != 0)
		return;
	error = mb_moved_put(batch, old_key, new_key);
	if (error == 0 && body != MB_BODY_NOT_ASKED && whole == 0 && words == 0)
		error = mb_body_state_put(batch, new_key, body, word, opened);
	if (error == 0)
		error = mb_body_state_put(batch, old_key, MB_BODY_NOT_ASKED, NULL, 0);
	if (error == 0) {
		CHANGE_STOP("change_before_mark");
		error = ol_db_commit(state->line.db, batch);
		CHANGE_STOP("change_after_mark");
	}
	ol_batch_free(batch);
	if (error != 0) {
		syslog(LOG_WARNING, "mail change: mark of a move not saved, errno=%d", error);
		return;
	}

	/* The old files go. */
	if (whole == 0)
		body_forget(state, old_key, MB_BODY_WHOLE);
	CHANGE_STOP("change_between_unlinks");
	if (words == 0)
		body_forget(state, old_key, MB_BODY_WORDS);
	CHANGE_STOP("change_after_unlink");
}

/* Links one body file under the new key; 0 also when there is none to link. */
static int
body_link(
	const struct mail_change *state,
	const char *old_key,
	const char *new_key,
	unsigned what)
{
	char old_path[BODY_PATH_ROOM];
	char new_path[BODY_PATH_ROOM];
	int result;
	int error;

	/* Names both files. */
	error = mb_body_path(state->line.directory, old_key, what, old_path, sizeof(old_path));
	if (error != 0)
		return error;
	error = mb_body_path(state->line.directory, new_key, what, new_path, sizeof(new_path));
	if (error != 0)
		return error;

	/* Gives the file its second name; an earlier try may have. */
	body_parents(new_path);
	result = link(old_path, new_path);
	if (result != 0 && errno != EEXIST && errno != ENOENT)
		return errno;

	/* Succeeded: the new name is there, or there was no file. */
	return 0;
}

/* Removes the old name of a body file; a failure leaves it for later cleaning. */
static void
body_forget(
	const struct mail_change *state,
	const char *old_key,
	unsigned what)
{
	char path[BODY_PATH_ROOM];
	int error;

	/* Names it and removes it. */
	error = mb_body_path(state->line.directory, old_key, what, path, sizeof(path));
	if (error == 0)
		(void)unlink(path);
}

/* Makes the two directories above a body file, leaving the path as it was. */
static void
body_parents(
	char *path)
{
	char *last;
	char *before;

	/* The file's directory, and the one above it. */
	last = strrchr(path, '/');
	if (last == NULL)
		return;
	*last = '\0';
	before = strrchr(path, '/');
	if (before != NULL) {
		*before = '\0';
		(void)mkdir(path, 0700);
		*before = '/';
	}
	(void)mkdir(path, 0700);
	*last = '/';
}

/*
 * Reads the table's folders and finds the one of a stream; folder is NULL when
 * there is none.  The caller frees the folders.
 */
static int
folder_find(
	struct mail_change *state,
	const char *stream,
	struct mb_folder **folders,
	size_t *count,
	const struct mb_folder **folder)
{
	size_t at;
	int compare;
	int error;

	/* Reads them all. */
	*folders = NULL;
	*count = 0U;
	*folder = NULL;
	error = mb_folders_read(state->line.db, folders, count);
	if (error != 0)
		return error;

	/* Finds the stream. */
	for (at = 0U; at < *count; at++) {
		compare = strcmp((*folders)[at].stream, stream);
		if (compare == 0)
			*folder = &(*folders)[at];
	}

	/* Succeeded: the folder, when the table has it. */
	return 0;
}

/* Tells whether a stream is the trash's. */
static int
stream_is_trash(
	struct mail_change *state,
	const char *stream,
	int *trash)
{
	struct mb_folder *folders;
	const struct mb_folder *folder;
	size_t count;
	int error;

	/* Finds the folder of the stream. */
	*trash = 0;
	error = folder_find(state, stream, &folders, &count, &folder);
	if (error != 0)
		return error;
	if (folder != NULL && folder->role == MB_ROLE_TRASH)
		*trash = 1;
	mb_folders_free(folders, count);

	/* Succeeded: whether it is. */
	return 0;
}

/* Fills what sending works with from the account's line. */
static void
sending_fill(
	struct mail_change *state,
	struct mail_sending *sending)
{
	/* The line is the service's context. */
	memset(sending, 0, sizeof(*sending));
	sending->db = state->line.db;
	sending->directory = state->line.directory;
	sending->sender = state->remote->sender;
	sending->context = &state->line;
	sending->now = state->line.now;
}

/* Tells that a folder, or with "" the list of folders, has changed. */
static void
touched(
	const struct mail_change *state,
	const char *stream)
{
	if (state->touched != NULL)
		state->touched(state->context, stream);
}

/* Tells that the folder of sent messages has changed. */
static void
touched_sent(
	struct mail_change *state)
{
	struct mb_folder *folders;
	size_t count;
	size_t at;
	int error;

	/* Finds it by its part. */
	folders = NULL;
	count = 0U;
	error = mb_folders_read(state->line.db, &folders, &count);
	if (error != 0)
		return;
	for (at = 0U; at < count; at++) {
		if (folders[at].role == MB_ROLE_SENT)
			touched(state, folders[at].stream);
	}
	mb_folders_free(folders, count);
}

/* Empties an outcome for the next call. */
static void
outcome_reset(
	struct ol_outcome *outcome)
{
	ol_outcome_clear(outcome);
	outcome->kind = OL_DONE;
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;
}

/* Says that a change cannot be made, with the word the user is told. */
static void
outcome_refuse(
	struct ol_outcome *outcome,
	const char *word)
{
	outcome_reset(outcome);
	outcome->kind = OL_REFUSED;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}
