/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rules of sending a message (send.h), the same for every service.
 *
 * Sending again sends a second copy, and a request whose answer was cut may
 * have been taken or not, so these rules hold:
 *
 * 1. Right before the last request the stage SEND is committed to the table;
 *    when that commit fails, the request is not made.
 * 2. What stopped at the stage SEND, or carries the mark maybe, may have
 *    arrived.  maybe is never cleared once set, and nothing is sent again by
 *    itself: a proof of arrival settles it, else the user is asked.
 * 3. Only 401 and 429 are surely before the message was looked at, and only
 *    the codes a service names are surely a refusal.  Everything else,
 *    404 too, is not known.
 * 4. A record that cannot be read, and a change taken from a damaged table,
 *    are not known either.
 * 5. After the stage SENT nothing says the message was not sent: the copy
 *    into Sent is tried three times, and then it is done without it.
 * 6. The user's "try again" asks first; only the choice made knowing it may
 *    arrive twice sends again.
 * 7. A draft at the service is taken away only when maybe is not set.
 */

#include "userland/desktop/mailsync/send.h"
#include "userland/desktop/mailsync/waiting.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>
#include <time.h>

/* The version of the records written here. */
#define STAGE_VERSION		1

/* The key of a send's record. */
#define SEND_PREFIX		"k/send/"

/* Room of that key: the prefix and a uuid. */
#define SEND_KEY_ROOM		(sizeof(SEND_PREFIX) + 36U)

/* Room of the path of a message's file. */
#define PAYLOAD_PATH_ROOM	4096U

/* The tries of the copy into Sent, and the queue's tries of an unknown result. */
#define COPIES_MAX		3U
#define QUEUE_UNKNOWN_MAX	5U

/* How long after SEND was written a proof may still come, in seconds. */
#define PROOF_WAIT_SECONDS	600

/* The pause of sending when its record cannot be saved, in milliseconds. */
#define STORE_PAUSE_MS		300000

#ifdef MAIL_SEND_TEST_HOOKS
extern void mail_send_test_stop(const char *tag);
#define MAIL_STOP(tag)		mail_send_test_stop(tag)
#else
#define MAIL_STOP(tag)		((void)0)
#endif

/*
 * The words the stages are written with, indexed by MAIL_STAGE_*.
 * MAIL_STAGE_NONE is not written, so its place is empty.  Constant.
 */
static const char *const stage_words[] = {
	NULL,
	"draft",
	"send",
	"sent"
};

static void send_steps(struct mail_sending *sending, const struct ol_change *change, struct mail_stage *stage, struct ol_outcome *outcome);
static void send_last(struct mail_sending *sending, const struct ol_change *change, const char *payload, struct mail_stage *stage, struct ol_outcome *outcome);
static void send_copy(struct mail_sending *sending, const struct ol_change *change, struct mail_stage *stage, struct ol_outcome *outcome);
static void send_trouble(const struct mail_sending *sending, struct ol_outcome *outcome, int delivering);
static void send_drop(struct mail_sending *sending, const struct ol_change *change, struct mail_stage *stage);
static void send_keep(struct mail_sending *sending, const struct ol_change *change, const struct mail_stage *stage);
static int stage_load(struct mail_sending *sending, const struct ol_change *change, struct mail_stage *stage, struct ol_outcome *outcome);
static int stage_parse(struct mj_value *root, struct mail_stage *stage);
static int stage_number(struct mj_value *root, const char *name, int64_t lowest, int64_t highest, int64_t *number);
static int stage_record(const struct mail_stage *stage, char **text, size_t *length);
static int stage_key(const char *uuid, char key[SEND_KEY_ROOM]);
static int uuid_shaped(const char *text);
static int payload_path(const struct mail_sending *sending, const struct ol_change *change, char path[PAYLOAD_PATH_ROOM]);
static void outcome_reset(struct ol_outcome *outcome);
static int64_t send_clock(const struct mail_sending *sending);

/*
 * Sends one message as far as it can go: prepares it, makes the last request
 * and puts the copy into Sent.  The outcome is what the queue does with the
 * change.
 */
void
mail_send(
	struct mail_sending *sending,
	const struct ol_change *change,
	struct ol_outcome *outcome)
{
	struct mail_stage stage;
	int error;

	/* Takes how far the message came before. */
	outcome_reset(outcome);
	error = stage_load(sending, change, &stage, outcome);
	if (error != 0)
		return;

	/* Goes on from there, with the stage at hand for the service. */
	sending->change = change;
	sending->stage = &stage;
	sending->commit_error = 0;
	sending->committed = 0;
	send_steps(sending, change, &stage, outcome);
	sending->change = NULL;
	sending->stage = NULL;
	mail_stage_clear(&stage);
}

/*
 * Tells whether a send whose result is unknown was done: OL_PROBE_NOT_DONE
 * only when nothing was ever asked that could deliver it, else by a proof of
 * arrival.
 */
unsigned
mail_send_probe(
	struct mail_sending *sending,
	const struct ol_change *change,
	struct ol_outcome *outcome)
{
	struct mail_stage stage;
	struct timespec clock;
	unsigned answer;
	int64_t now;
	int damaged_change;
	int error;

	/* Takes how far the message came. */
	outcome_reset(outcome);
	error = stage_load(sending, change, &stage, outcome);
	if (error != 0)
		return OL_PROBE_LATER;

	/* An accepted one is only to be copied. */
	if (stage.stage == MAIL_STAGE_SENT) {
		mail_stage_clear(&stage);
		return OL_PROBE_NOT_DONE;
	}

	/* Nothing that delivers was asked: it can be sent. */
	damaged_change = 0;
	if (change->unsure != 0 && change->first_sent == 0)
		damaged_change = 1;
	if (stage.stage != MAIL_STAGE_SEND && stage.maybe == 0 && damaged_change == 0) {
		mail_stage_clear(&stage);
		return OL_PROBE_NOT_DONE;
	}

	/* It may have arrived, from now on for good. */
	stage.maybe = 1;
	error = mail_stage_store(sending, change, &stage);
	if (error != 0) {
		syslog(LOG_ERR, "mail send: stage not saved, errno=%d", error);
		mail_stage_clear(&stage);
		outcome->kind = OL_WAIT;
		outcome->apart = 1;
		(void)clock_gettime(CLOCK_MONOTONIC, &clock);
		outcome->retry_at = (int64_t)clock.tv_sec * 1000 + clock.tv_nsec / 1000000 + STORE_PAUSE_MS;
		return OL_PROBE_LATER;
	}

	/* Asks the service whether it arrived. */
	answer = sending->sender->arrived(sending->context, change, &stage, outcome);
	now = send_clock(sending);
	if (outcome->kind != OL_DONE) {
		mail_stage_clear(&stage);
		return OL_PROBE_LATER;
	}
	if (answer == MAIL_ARRIVED) {
		mail_stage_clear(&stage);
		return OL_PROBE_DONE;
	}

	/* No proof: one may still come for a while after the request. */
	answer = OL_PROBE_CANNOT_TELL;
	if (change->restart == 0 && stage.since >= now - PROOF_WAIT_SECONDS && stage.since <= now)
		answer = OL_PROBE_LATER;
	mail_stage_clear(&stage);

	/* Succeeded: what can be told about the send. */
	return answer;
}

/*
 * Tells what the service has of a message to send, before the queue sends it
 * again.  An accepted one is not asked about: only its copy is left.
 */
unsigned
mail_send_now(
	struct mail_sending *sending,
	const struct ol_change *change,
	struct ol_outcome *outcome)
{
	struct mail_stage stage;
	unsigned answer;
	int error;

	/* Takes how far the message came. */
	outcome_reset(outcome);
	error = stage_load(sending, change, &stage, outcome);
	if (error != 0)
		return MAIL_NO_PROOF;

	/* Asks, unless the answer is known. */
	answer = MAIL_NO_PROOF;
	if (stage.stage != MAIL_STAGE_SENT)
		answer = sending->sender->arrived(sending->context, change, &stage, outcome);
	mail_stage_clear(&stage);

	/* Succeeded: whether there is a proof. */
	return answer;
}

/*
 * Commits the stage SEND, which a service calls right before its last
 * request.  When it fails, the request must not be made.
 */
int
mail_send_commit(
	struct mail_sending *sending)
{
	int error;

	/* Only a send at work has a stage. */
	if (sending == NULL || sending->change == NULL || sending->stage == NULL)
		return EINVAL;

	/* Writes SEND before anything leaves. */
	sending->stage->stage = MAIL_STAGE_SEND;
	sending->stage->since = send_clock(sending);
	error = mail_stage_store(sending, sending->change, sending->stage);
	if (error != 0) {
		sending->commit_error = error;
		return error;
	}

	/* Succeeded: the request may be made. */
	sending->committed = 1;
	return 0;
}

/*
 * Sorts the answer to a last request over HTTP.  A code of the table given
 * with a 4xx status is a refusal, and outcome->word becomes our word for it.
 */
unsigned
mail_deliver_of(
	struct ol_outcome *outcome,
	const char *const *refused)
{
	const char *const *pair;
	int status;
	int compare;

	/* A success is taken; a request that never left was not asked. */
	status = outcome->status;
	if (status >= 200 && status <= 299)
		return MAIL_DELIVER_ACCEPTED;
	if (status == 0 && outcome->reply.sent == 0)
		return MAIL_DELIVER_NOT_ASKED;

	/* These two are turned away before the message is looked at. */
	if (status == 401 || status == 429)
		return MAIL_DELIVER_BEFORE;

	/* A code the service is known to refuse with. */
	for (pair = refused; pair != NULL && pair[0] != NULL && status >= 400 && status <= 499; pair += 2) {
		compare = strcmp(pair[0], outcome->word);
		if (compare == 0) {
			(void)snprintf(outcome->word, sizeof(outcome->word), "%s", pair[1]);
			return MAIL_DELIVER_REFUSED;
		}
	}

	/* Succeeded: everything else is not known. */
	return MAIL_DELIVER_UNSURE;
}

/*
 * Releases what a stage owns and leaves it empty.
 */
void
mail_stage_clear(
	struct mail_stage *stage)
{
	/* Only the draft's id is owned. */
	if (stage == NULL)
		return;
	free(stage->draft);
	memset(stage, 0, sizeof(*stage));
}

/*
 * Reads the record of a send.  ENOENT when there is none; EINVAL or ENOTSUP
 * when it is there but cannot be read.  The stage is empty on failure.
 */
int
mail_stage_read(
	struct ol_db *db,
	const char *uuid,
	struct mail_stage *stage)
{
	struct mj_value *root;
	char key[SEND_KEY_ROOM];
	void *value;
	size_t length;
	int error;

	/* Leaves the stage empty until it is read. */
	if (stage == NULL)
		return EINVAL;
	memset(stage, 0, sizeof(*stage));
	if (db == NULL)
		return EINVAL;
	error = stage_key(uuid, key);
	if (error != 0)
		return error;

	/* Takes the record. */
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error != 0)
		return error;

	/* Parses it; one that cannot be parsed is damaged. */
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error == EMSGSIZE)
		error = EINVAL;
	if (error != 0)
		return error;

	/* Reads its fields. */
	error = stage_parse(root, stage);
	mj_free(root);
	if (error != 0) {
		mail_stage_clear(stage);
		return error;
	}

	/* Succeeded: the caller owns the draft's id. */
	return 0;
}

/*
 * Commits the record of a send, and with it the mark of which change sent the
 * draft written in Mail.  maybe stays 1 once the table has it, also over a
 * record that cannot be read.
 */
int
mail_stage_store(
	struct mail_sending *sending,
	const struct ol_change *change,
	const struct mail_stage *stage)
{
	struct mail_stage kept;
	struct mail_stage old;
	struct ol_batch *batch;
	const char *draft;
	char key[SEND_KEY_ROOM];
	char *text;
	size_t length;
	int shaped;
	int error;

	/* Refuses nothing to write. */
	if (sending == NULL || change == NULL || stage == NULL)
		return EINVAL;
	error = stage_key(change->uuid, key);
	if (error != 0)
		return error;

	/* Keeps maybe from the table. */
	kept = *stage;
	error = mail_stage_read(sending->db, change->uuid, &old);
	if (error == 0 && old.maybe != 0)
		kept.maybe = 1;
	if (error == EINVAL || error == ENOTSUP)
		kept.maybe = 1;
	else if (error != 0 && error != ENOENT)
		return error;
	mail_stage_clear(&old);

	/* Writes the record. */
	text = NULL;
	length = 0U;
	error = stage_record(&kept, &text, &length);
	if (error != 0)
		return error;
	error = ol_batch_new(&batch);
	if (error != 0) {
		free(text);
		return error;
	}
	error = ol_batch_put(batch, key, text, length);
	free(text);

	/* Adds the mark of the draft this message was written in. */
	draft = NULL;
	if (change->patch != NULL && change->patch->type == MJ_OBJECT)
		draft = ol_json_text(change->patch, "draft");
	shaped = uuid_shaped(draft);
	if (error == 0 && shaped != 0)
		error = mb_sent_draft_put(batch, draft, change->uuid, send_clock(sending));

	/* Commits both at once. */
	if (error == 0) {
		MAIL_STOP("send_before_commit");
		error = ol_db_commit(sending->db, batch);
		MAIL_STOP("send_after_commit");
	}
	ol_batch_free(batch);
	if (error != 0)
		return error;

	/* Succeeded: the table holds the stage. */
	return 0;
}

/* Goes through the steps of a send from the stage it came to. */
static void
send_steps(
	struct mail_sending *sending,
	const struct ol_change *change,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	char payload[PAYLOAD_PATH_ROOM];
	int already;
	int error;

	/* Accepted before: only the copy is left. */
	if (stage->stage == MAIL_STAGE_SENT) {
		send_copy(sending, change, stage, outcome);
		return;
	}

	/* It may have arrived: nothing is sent unless the user chose to. */
	if ((stage->stage == MAIL_STAGE_SEND || stage->maybe != 0) && change->twice == 0) {
		stage->maybe = 1;
		send_keep(sending, change, stage);
		outcome->kind = OL_UNKNOWN;
		return;
	}

	/* A new try by the user drops the draft that never was sent. */
	if (change->restart != 0 && stage->stage == MAIL_STAGE_DRAFT && stage->maybe == 0)
		send_drop(sending, change, stage);

	/* The message's file must be there. */
	error = payload_path(sending, change, payload);
	if (error != 0) {
		outcome->kind = OL_REFUSED;
		(void)snprintf(outcome->word, sizeof(outcome->word), "unreadable");
		return;
	}

	/* Does everything before the last request. */
	if (sending->sender->prepare != NULL) {
		already = sending->sender->prepare(sending->context, sending, change, payload, stage, outcome);
		if (already == 1) {
			outcome_reset(outcome);
			return;
		}
		if (outcome->kind != OL_DONE) {
			send_trouble(sending, outcome, 0);
			return;
		}
	}

	/* Makes the last request. */
	send_last(sending, change, payload, stage, outcome);
}

/* Makes the last request and keeps what became of it. */
static void
send_last(
	struct mail_sending *sending,
	const struct ol_change *change,
	const char *payload,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	unsigned before;
	unsigned answer;

	/* Asks the service to deliver. */
	before = stage->stage;
	sending->commit_error = 0;
	sending->committed = 0;
	outcome_reset(outcome);
	MAIL_STOP("send_before_deliver");
	answer = sending->sender->deliver(sending->context, sending, change, payload, stage, outcome);
	MAIL_STOP("send_after_deliver");
	syslog(LOG_INFO, "mail send: stage=%u answer=%u status=%d", stage->stage, answer, outcome->status);

	/* The stage could not be saved, so nothing was asked. */
	if (sending->commit_error != 0) {
		outcome_reset(outcome);
		outcome->kind = OL_FAILED;
		if (sending->commit_error == ENOSPC)
			(void)snprintf(outcome->word, sizeof(outcome->word), "disk");
		return;
	}

	switch (answer) {
	case MAIL_DELIVER_ACCEPTED:
		/* Without a copy to make, the message is done. */
		if (sending->sender->copy == NULL) {
			outcome_reset(outcome);
			return;
		}
		stage->stage = MAIL_STAGE_SENT;
		send_keep(sending, change, stage);
		send_copy(sending, change, stage, outcome);
		return;
	case MAIL_DELIVER_NOT_ASKED:
	case MAIL_DELIVER_BEFORE:
		/* Nothing was taken: the stage is what it was. */
		stage->stage = before;
		if (sending->committed != 0)
			send_keep(sending, change, stage);
		if (outcome->kind == OL_DONE)
			outcome->kind = OL_FAILED;
		send_trouble(sending, outcome, 1);
		return;
	case MAIL_DELIVER_REFUSED:
		/* A sure refusal, unless an earlier try may have arrived. */
		if (stage->maybe == 0) {
			send_drop(sending, change, stage);
			outcome->kind = OL_REFUSED;
			return;
		}
		break;
	default:
		break;
	}

	/* Not known: it may have arrived. */
	stage->maybe = 1;
	send_keep(sending, change, stage);
	outcome->kind = OL_UNKNOWN;
}

/*
 * Puts the copy of an accepted message into Sent.  It never says that the
 * message was not sent.
 */
static void
send_copy(
	struct mail_sending *sending,
	const struct ol_change *change,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	char payload[PAYLOAD_PATH_ROOM];
	int error;

	/* Some services make the copy themselves; without the file there is none to make. */
	outcome_reset(outcome);
	if (sending->sender->copy == NULL)
		return;
	error = payload_path(sending, change, payload);
	if (error != 0)
		return;

	/* Copies it. */
	MAIL_STOP("send_before_copy");
	sending->sender->copy(sending->context, change, payload, outcome);
	MAIL_STOP("send_after_copy");

	/* A service that is away or waiting is tried again later. */
	switch (outcome->kind) {
	case OL_DONE:
	case OL_OFFLINE:
	case OL_WAIT:
	case OL_SERVER:
	case OL_SIGN_IN:
	case OL_CANCELLED:
		outcome->apart = 0;
		return;
	default:
		break;
	}

	/*
	 * Another failure is counted.  The queue blocks a change at its fifth
	 * unknown result, so the copy is given up before that too.
	 */
	stage->copies++;
	send_keep(sending, change, stage);
	outcome_reset(outcome);
	if (stage->copies >= COPIES_MAX || change->attempts + 1U >= QUEUE_UNKNOWN_MAX) {
		syslog(LOG_WARNING, "mail send: copy into Sent given up, tries=%u", stage->copies);
		return;
	}
	outcome->kind = OL_UNKNOWN;
}

/*
 * Holds back only the sends for a trouble that is not the account's: that of
 * a server of its own, or a wait the last request got.
 */
static void
send_trouble(
	const struct mail_sending *sending,
	struct ol_outcome *outcome,
	int delivering)
{
	/* Only a trouble the queue would otherwise hold everything for. */
	switch (outcome->kind) {
	case OL_OFFLINE:
	case OL_WAIT:
	case OL_SERVER:
	case OL_SIGN_IN:
	case OL_DENIED:
		if (sending->sender->own_outbox != 0 || (delivering != 0 && outcome->kind == OL_WAIT))
			outcome->apart = 1;
		break;
	default:
		break;
	}
}

/* Takes the draft away and forgets it; only what the user was told stays. */
static void
send_drop(
	struct mail_sending *sending,
	const struct ol_change *change,
	struct mail_stage *stage)
{
	int told;

	/* Removes the service's draft. */
	if (sending->sender->drop != NULL) {
		MAIL_STOP("send_before_drop");
		sending->sender->drop(sending->context, stage);
		MAIL_STOP("send_after_drop");
	}

	/* Forgets the stage. */
	told = stage->told;
	mail_stage_clear(stage);
	stage->told = told;
	send_keep(sending, change, stage);
}

/*
 * Stores a stage whose failure only leaves the table at an earlier one, which
 * errs toward asking the user and never toward sending again.
 */
static void
send_keep(
	struct mail_sending *sending,
	const struct ol_change *change,
	const struct mail_stage *stage)
{
	int error;

	/* A failure is only logged. */
	error = mail_stage_store(sending, change, stage);
	if (error != 0)
		syslog(LOG_ERR, "mail send: stage=%u not saved, errno=%d", stage->stage, error);
}

/*
 * Reads the stage of a send for one of its operations.  A record that cannot
 * be read may stand for a message that arrived; another failure is the
 * outcome, and the stage is then empty.
 */
static int
stage_load(
	struct mail_sending *sending,
	const struct ol_change *change,
	struct mail_stage *stage,
	struct ol_outcome *outcome)
{
	int error;

	/* Takes the record; none is the start. */
	error = mail_stage_read(sending->db, change->uuid, stage);
	if (error == ENOENT)
		return 0;
	if (error == EINVAL || error == ENOTSUP) {
		stage->stage = MAIL_STAGE_SEND;
		stage->maybe = 1;
		return 0;
	}
	if (error != 0) {
		syslog(LOG_ERR, "mail send: stage not read, errno=%d", error);
		outcome->kind = OL_FAILED;
		outcome->reply.sent = 0;
		return error;
	}

	/* Succeeded: the stage of the record. */
	return 0;
}

/* Reads the fields of a send's record; EINVAL or ENOTSUP for what is not one. */
static int
stage_parse(
	struct mj_value *root,
	struct mail_stage *stage)
{
	struct mj_value *member;
	int64_t number;
	unsigned at;
	int compare;
	int error;

	/* Checks the shape and the version. */
	if (root->type != MJ_OBJECT)
		return EINVAL;
	number = 0;
	error = stage_number(root, "v", 1, INT64_MAX, &number);
	if (error != 0 || number == 0)
		return EINVAL;
	if (number > STAGE_VERSION)
		return ENOTSUP;

	/* The stage is one of the words, or not there. */
	member = mj_get(root, "stage");
	if (member != NULL) {
		if (member->type != MJ_STRING)
			return EINVAL;
		for (at = MAIL_STAGE_DRAFT; at <= MAIL_STAGE_SENT; at++) {
			compare = strcmp(member->text, stage_words[at]);
			if (compare == 0)
				stage->stage = at;
		}
		if (stage->stage == MAIL_STAGE_NONE)
			return EINVAL;
	}

	/* The draft's id. */
	member = mj_get(root, "draft");
	if (member != NULL) {
		if (member->type != MJ_STRING)
			return EINVAL;
		stage->draft = strdup(member->text);
		if (stage->draft == NULL)
			return ENOMEM;
	}

	/* The numbers, each 0 when absent. */
	number = 0;
	error = stage_number(root, "attached", 0, UINT32_MAX, &number);
	if (error != 0)
		return error;
	stage->attached = (unsigned)number;
	number = 0;
	error = stage_number(root, "since", INT64_MIN, INT64_MAX, &number);
	if (error != 0)
		return error;
	stage->since = number;
	number = 0;
	error = stage_number(root, "maybe", 0, 1, &number);
	if (error != 0)
		return error;
	stage->maybe = (int)number;
	number = 0;
	error = stage_number(root, "told", 0, 1, &number);
	if (error != 0)
		return error;
	stage->told = (int)number;
	number = 0;
	error = stage_number(root, "copies", 0, UINT32_MAX, &number);
	if (error != 0)
		return error;
	stage->copies = (unsigned)number;

	/* Succeeded: the stage is read. */
	return 0;
}

/* Reads a number within its limits; *number is left as it was when absent. */
static int
stage_number(
	struct mj_value *root,
	const char *name,
	int64_t lowest,
	int64_t highest,
	int64_t *number)
{
	struct mj_value *member;
	int64_t told;
	int error;

	/* An absent member leaves the number. */
	member = mj_get(root, name);
	if (member == NULL)
		return 0;

	/* It must be a number within its limits. */
	if (member->type != MJ_NUMBER)
		return EINVAL;
	error = ol_json_integer(root, name, &told);
	if (error != 0 || told < lowest || told > highest)
		return EINVAL;

	/* Succeeded: the number. */
	*number = told;
	return 0;
}

/* Writes a send's record; what is 0 or absent is not written. */
static int
stage_record(
	const struct mail_stage *stage,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	int error;

	/* Refuses a stage that is none. */
	if (stage->stage > MAIL_STAGE_SENT)
		return EINVAL;
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;

	/* Adds the fields in their order. */
	error = ol_json_set_integer(root, "v", STAGE_VERSION);
	if (error == 0 && stage->stage != MAIL_STAGE_NONE)
		error = ol_json_set_text(root, "stage", stage_words[stage->stage]);
	if (error == 0 && stage->draft != NULL && stage->draft[0] != '\0')
		error = ol_json_set_text(root, "draft", stage->draft);
	if (error == 0 && stage->attached != 0U)
		error = ol_json_set_integer(root, "attached", stage->attached);
	if (error == 0 && stage->since != 0)
		error = ol_json_set_integer(root, "since", stage->since);
	if (error == 0 && stage->maybe != 0)
		error = ol_json_set_integer(root, "maybe", 1);
	if (error == 0 && stage->told != 0)
		error = ol_json_set_integer(root, "told", 1);
	if (error == 0 && stage->copies != 0U)
		error = ol_json_set_integer(root, "copies", stage->copies);

	/* Writes it. */
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/* Makes the key of a send's record. */
static int
stage_key(
	const char *uuid,
	char key[SEND_KEY_ROOM])
{
	int shaped;

	shaped = uuid_shaped(uuid);
	if (shaped == 0)
		return EINVAL;
	(void)snprintf(key, SEND_KEY_ROOM, SEND_PREFIX "%s", uuid);

	/* Succeeded: the key. */
	return 0;
}

/* Tells whether a text has the shape of a uuid. */
static int
uuid_shaped(
	const char *text)
{
	size_t length;
	size_t span;

	/* 36 letters of a uuid and nothing else. */
	if (text == NULL)
		return 0;
	length = strlen(text);
	if (length != 36U)
		return 0;
	span = strspn(text, "0123456789abcdefABCDEF-");
	if (span != length)
		return 0;

	/* Succeeded: shaped like one. */
	return 1;
}

/* Gives the path of the message's file. */
static int
payload_path(
	const struct mail_sending *sending,
	const struct ol_change *change,
	char path[PAYLOAD_PATH_ROOM])
{
	int written;

	/* A message without its file cannot be sent. */
	if (change->payload == NULL || change->payload[0] == '\0')
		return EINVAL;
	written = snprintf(path, PAYLOAD_PATH_ROOM, "%s/payload/%s", sending->directory, change->payload);
	if (written < 0 || (size_t)written >= PAYLOAD_PATH_ROOM)
		return ENAMETOOLONG;

	/* Succeeded: the path. */
	return 0;
}

/* Empties an outcome for the next call, as the queue hands one in. */
static void
outcome_reset(
	struct ol_outcome *outcome)
{
	ol_outcome_clear(outcome);
	outcome->kind = OL_DONE;
	outcome->reply.content_start = -1;
	outcome->reply.content_total = -1;
}

/* Gives the seconds since 1970. */
static int64_t
send_clock(
	const struct mail_sending *sending)
{
	time_t now;

	/* The test's clock, when there is one. */
	if (sending->now != NULL)
		return sending->now();
	now = time(NULL);

	/* Succeeded: the time. */
	return (int64_t)now;
}
