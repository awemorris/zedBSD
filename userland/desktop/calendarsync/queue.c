/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * calendarsync's part of the waiting changes: how each kind of change is
 * delivered, and the account's service asked for it (cs_queue_ops).
 *
 * A change of an event is compared, field by field, with what the service has
 * just before it is sent: what is there already is not sent again, only the
 * fields that still hold the old value are sent, and anything somebody else
 * changed stops the change for the user.  A change the user was not asked
 * about also stops when somebody else is in any part of the event, or for a
 * change of one turn, in that turn.
 *
 * An answer to an invitation is not sent when the service already tells it.
 * One whose sending is not known is sent once more if the service does not
 * tell it, then left for the user.
 *
 * A new series whose turns were removed is created first; the removals of
 * those turns then wait in the queue as changes of their own, each with a mark
 * made from the creation's, so that adding them twice adds one.
 *
 * A change the service cannot carry out yet is refused and stays blocked.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/calendar/core/join.h"
#include "userland/desktop/libonline/json.h"

#include <errno.h>
#include <sha2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <syslog.h>

static unsigned queue_how(void *context, const struct ol_change *change);
static void queue_send(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned queue_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static void queue_now(void *context, const struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_same(void *context, const struct ol_change *change, const struct ol_settle *settle);
static unsigned queue_conflict(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_join(void *context, struct ol_change *earlier, const struct ol_change *later);
static const struct cs_service *queue_service(struct ol_worker *worker);
static int queue_writes(const struct cs_service *service);
static void queue_answer(struct ol_worker *worker, const struct cs_service *service, const struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned queue_answer_of(struct mj_value *patch);
static int queue_of_event(unsigned op);
static int queue_removal(unsigned op);
static void queue_gone(struct ol_worker *worker, const struct ol_change *change, const struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_gone_one(struct ol_queue *queue, const char *uuid, const char *key, const char *name);
static void queue_change(struct ol_worker *worker, const struct cs_service *service, const struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static void queue_delete(struct ol_worker *worker, const struct cs_service *service, const struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_compare(const struct cs_service *service, const struct ce_item *item, struct mj_value *patch, unsigned *answer, struct mj_value **left);
static void queue_shown(struct ce_item *item, struct mj_value *patch);
static void queue_settle_there(const struct cs_there *there, struct ol_settle *settle, struct ol_outcome *outcome);
static void queue_settle_gone(const struct cs_there *there, struct ol_settle *settle, struct ol_outcome *outcome);
static int queue_meant(struct mj_value *patch, const struct ce_item *item, int *meant);
static int queue_start_value(struct mj_value *start, struct mj_value **value);
static int queue_tell(struct mj_value *patch);
static void queue_others(struct ol_worker *worker, const struct cs_service *service, const struct ol_change *change, int *others, struct ol_outcome *outcome);
static int queue_next_patch(struct mj_value *patch, struct mj_value *left, struct mj_value **next);
static int queue_copy_member(struct mj_value *to, struct mj_value *from, const char *key);
static void queue_fail(struct ol_outcome *outcome, int error);
static void queue_end(struct ol_outcome *outcome, unsigned kind);
static void queue_refuse(struct ol_outcome *outcome);

/* How the changes of a calendar are sent. */
const struct ol_queue_ops cs_queue_ops = {
	queue_how,
	queue_send,
	queue_probe,
	queue_now,
	queue_same,
	queue_conflict,
	queue_join,
	NULL
};

/* Releases what a fetch gave. */
void
cs_there_clear(
	struct cs_there *there)
{
	ce_item_free(there->item);
	free(there->key);
	mj_free(there->raw);
	memset(there, 0, sizeof(*there));
}

/* Copies a tree of JSON; the caller's. */
int
cs_json_copy(
	const struct mj_value *from,
	struct mj_value **copy)
{
	char *text;
	size_t length;
	int error;

	*copy = NULL;
	if (from == NULL)
		return EINVAL;
	text = NULL;
	length = 0U;
	error = ol_json_write(from, &text, &length);
	if (error != 0)
		return error;
	error = ol_json_parse(text, length, copy);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the copy is the caller's. */
	return 0;
}

/*
 * A new event carries a mark the service keeps; an answer to an invitation
 * tells people, so it is asked about first; the others may be sent again.
 */
static unsigned
queue_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;

	if (change->op == CE_OP_CREATE)
		return OL_HOW_KEYED;
	if (change->op == CE_OP_ANSWER)
		return OL_HOW_PROBE;

	/* Succeeded: the same request gives the same result. */
	return OL_HOW_REPEAT;
}

/* Sends one change. */
static void
queue_send(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct cs_service *service;
	int writes;
	int removal;
	int of_event;

	service = queue_service(context);
	writes = queue_writes(service);
	of_event = queue_of_event(change->op);
	removal = queue_removal(change->op);
	if (change->op == CE_OP_CREATE && service != NULL && service->writes != 0 && service->create != NULL) {
		service->create(context, change, settle, outcome);
		if (outcome->kind == OL_DONE)
			queue_gone(context, change, settle, outcome);
	} else if (change->op == CE_OP_ANSWER && writes != 0 && service->answer != NULL) {
		queue_answer(context, service, change, item, length, settle, outcome);
	} else if (of_event != 0 && writes != 0 && removal != 0) {
		queue_delete(context, service, change, item, length, settle, outcome);
	} else if (of_event != 0 && writes != 0) {
		queue_change(context, service, change, item, length, settle, outcome);
	} else {
		queue_refuse(outcome);
		return;
	}

	/* Neither the event nor the calendar is named in the log. */
	syslog(LOG_INFO, "calendarsync: change op=%u result=%u status=%d", change->op, outcome->kind, outcome->status);
}

/*
 * Tells whether a change that may have arrived did.  A new event that is not
 * found may only not be listed yet, so it is never said to be absent; a
 * change or a removal is compared with what the service has.  An answer the
 * service does not tell is sent once more only, since each one reaches the
 * organizer and the service may be slow to tell it.
 */
static unsigned
queue_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct cs_service *service;
	int of_event;
	int same;

	service = queue_service(context);
	of_event = queue_of_event(change->op);
	if (change->op == CE_OP_ANSWER) {
		queue_now(context, change, settle, outcome);
		if (outcome->kind != OL_DONE)
			return OL_PROBE_LATER;
		same = queue_same(context, change, settle);
		if (same != 0)
			return OL_PROBE_DONE;
		if (change->attempts <= 1U)
			return OL_PROBE_NOT_DONE;
		return OL_PROBE_LATER;
	}
	if (of_event != 0) {
		queue_now(context, change, settle, outcome);
		if (outcome->kind != OL_DONE)
			return OL_PROBE_LATER;
		same = queue_same(context, change, settle);
		if (same != 0)
			return OL_PROBE_DONE;
		return OL_PROBE_NOT_DONE;
	}
	if (change->op != CE_OP_CREATE || service == NULL || service->created == NULL) {
		queue_refuse(outcome);
		return OL_PROBE_LATER;
	}
	service->created(context, change, settle, outcome);
	if (outcome->kind == OL_DONE && settle->gone == 0 && settle->key != NULL) {
		queue_gone(context, change, settle, outcome);
		return OL_PROBE_DONE;
	}

	/* Succeeded: not seen so far. */
	return OL_PROBE_LATER;
}

/*
 * The object of a change as the service has it now.
 *
 * A changed event the service no longer has gets no key, so that the table
 * keeps its record; the next round marks it as gone while the change waits.
 */
static void
queue_now(
	void *context,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct cs_service *service;
	struct cs_there there;
	struct mj_value *left;
	unsigned answer;
	unsigned wanted;
	int of_event;
	int removal;
	int writes;
	int error;

	/* A creation found is followed by its removed turns. */
	service = queue_service(context);
	if (change->op == CE_OP_CREATE && service != NULL && service->created != NULL) {
		service->created(context, change, settle, outcome);
		if (outcome->kind == OL_DONE && settle->gone == 0 && settle->key != NULL)
			queue_gone(context, change, settle, outcome);
		return;
	}
	writes = queue_writes(service);
	of_event = queue_of_event(change->op);
	if ((of_event == 0 && change->op != CE_OP_ANSWER) || writes == 0) {
		queue_refuse(outcome);
		return;
	}

	memset(&there, 0, sizeof(there));
	service->fetch(context, change, NULL, 0U, &there, outcome);
	if (outcome->kind != OL_DONE) {
		cs_there_clear(&there);
		return;
	}
	removal = queue_removal(change->op);
	if (there.item == NULL) {
		settle->gone = 1;
		wanted = CE_ANSWER_NONE;
		if (change->op == CE_OP_ANSWER)
			wanted = queue_answer_of(change->patch);
		if (change->op != CE_OP_CHANGE && (change->op != CE_OP_ANSWER || wanted == CE_ANSWER_NO))
			queue_settle_gone(&there, settle, outcome);
		if (removal == 0)
			ol_worker_wake(context, NULL);
		cs_there_clear(&there);
		return;
	}

	/* A change that is all there is shown the way it is meant. */
	if (removal == 0 && change->op != CE_OP_ANSWER) {
		left = NULL;
		answer = CE_CLASH;
		error = queue_compare(service, there.item, change->patch, &answer, &left);
		mj_free(left);
		if (error == 0 && answer == CE_DONE)
			queue_shown(there.item, change->patch);
	}
	queue_settle_there(&there, settle, outcome);
	cs_there_clear(&there);
}

/* Whether a change is in the object as it is now. */
static int
queue_same(
	void *context,
	const struct ol_change *change,
	const struct ol_settle *settle)
{
	const struct cs_service *service;
	struct ce_item *item;
	struct mj_value *left;
	unsigned answer;
	unsigned wanted;
	int of_event;
	int removal;
	int same;
	int error;

	if (change->op == CE_OP_CREATE)
		return settle->gone == 0 && settle->key != NULL;

	/* An answer is there when the service tells it; a declined event may go. */
	if (change->op == CE_OP_ANSWER) {
		wanted = queue_answer_of(change->patch);
		if (settle->gone != 0)
			return wanted == CE_ANSWER_NO;
		item = NULL;
		if (settle->value == NULL)
			return 0;
		error = ce_item_read(settle->value, settle->length, &item);
		if (error != 0)
			return 0;
		same = item->event->answer == wanted;
		ce_item_free(item);
		if (same != 0)
			ol_worker_wake(context, NULL);
		return same;
	}
	removal = queue_removal(change->op);
	if (removal != 0)
		return settle->gone != 0;
	service = queue_service(context);
	of_event = queue_of_event(change->op);
	if (of_event == 0 || service == NULL || settle->gone != 0 || settle->value == NULL)
		return 0;

	/* Every field of the change has its new value. */
	item = NULL;
	error = ce_item_read(settle->value, settle->length, &item);
	if (error != 0)
		return 0;
	left = NULL;
	answer = CE_CLASH;
	error = queue_compare(service, item, change->patch, &answer, &left);
	mj_free(left);
	ce_item_free(item);
	if (error != 0 || answer != CE_DONE)
		return 0;
	ol_worker_wake(context, NULL);

	/* Succeeded: there is nothing left to send. */
	return 1;
}

/*
 * The service refused a change because the object is not as it was.  A new
 * event with the same mark is sent again, and the queue stops after a few
 * times.  A change of an event keeps only the fields that still hold the old
 * value and goes again with the new version, unless somebody else changed the
 * same thing, the event is gone, or other people are in it now.
 */
static unsigned
queue_conflict(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct cs_service *service;
	struct ce_item *item;
	struct mj_value *left;
	struct mj_value *next;
	unsigned answer;
	char *base;
	int of_event;
	int removal;
	int writes;
	int others;
	int meant;
	int tell;
	int error;

	/* A new event goes again as it is. */
	if (change->op == CE_OP_CREATE)
		return OL_CONFLICT_AGAIN;
	service = queue_service(context);
	writes = queue_writes(service);
	of_event = queue_of_event(change->op);
	removal = queue_removal(change->op);

	/* An answer goes again; a declined event that is gone is answered. */
	if (change->op == CE_OP_ANSWER && writes != 0) {
		if (settle->gone == 0)
			return OL_CONFLICT_AGAIN;
		answer = queue_answer_of(change->patch);
		if (answer == CE_ANSWER_NO)
			return OL_CONFLICT_DONE;
		return OL_CONFLICT_BLOCK;
	}
	if (of_event == 0 || writes == 0) {
		queue_refuse(outcome);
		return OL_CONFLICT_BLOCK;
	}
	if (settle->gone != 0) {
		if (removal != 0)
			return OL_CONFLICT_DONE;
		return OL_CONFLICT_BLOCK;
	}
	item = NULL;
	error = ce_item_read(settle->value, settle->length, &item);
	if (error != 0) {
		queue_fail(outcome, error);
		return OL_CONFLICT_BLOCK;
	}

	/* What the change is to the object now. */
	next = NULL;
	left = NULL;
	answer = CE_CLASH;
	meant = 0;
	error = 0;
	if (removal == 0) {
		error = queue_compare(service, item, change->patch, &answer, &left);
		if (error == 0 && answer == CE_DONE) {
			ce_item_free(item);
			return OL_CONFLICT_DONE;
		}
		if (error == 0 && answer == CE_FREE)
			meant = 1;
	} else if (change->op == CE_OP_DELETE) {
		error = queue_meant(change->patch, item, &meant);
	} else {
		/* A turn is found by its name; there is no old value to compare. */
		meant = 1;
	}
	if (error != 0 || meant == 0) {
		mj_free(left);
		ce_item_free(item);
		if (error != 0)
			queue_fail(outcome, error);
		return OL_CONFLICT_BLOCK;
	}

	/* People who came in since the user was asked are not told. */
	tell = queue_tell(change->patch);
	if (tell == 0) {
		others = 0;
		queue_others(context, service, change, &others, outcome);
		if (outcome->kind != OL_DONE || others != 0) {
			mj_free(left);
			ce_item_free(item);
			return OL_CONFLICT_BLOCK;
		}
	}

	/* The change holds what is left, on the version of now. */
	if (removal == 0) {
		error = queue_next_patch(change->patch, left, &next);
		mj_free(left);
		if (error != 0) {
			ce_item_free(item);
			queue_fail(outcome, error);
			return OL_CONFLICT_BLOCK;
		}
	}
	base = NULL;
	if (item->event->etag != NULL) {
		base = strdup(item->event->etag);
		if (base == NULL) {
			mj_free(next);
			ce_item_free(item);
			queue_fail(outcome, ENOMEM);
			return OL_CONFLICT_BLOCK;
		}
	}
	ce_item_free(item);
	if (next != NULL) {
		mj_free(change->patch);
		change->patch = next;
	}
	free(change->base);
	change->base = base;

	/* Succeeded: sent once more. */
	return OL_CONFLICT_AGAIN;
}

/* Two changes of one object made into one, as Calendar's rules say. */
static int
queue_join(
	void *context,
	struct ol_change *earlier,
	const struct ol_change *later)
{
	int joined;

	(void)context;

	joined = ce_change_join(earlier, later);

	/* Succeeded: whether earlier holds both now. */
	return joined;
}

/* The service of the worker's account; NULL: none. */
static const struct cs_service *
queue_service(
	struct ol_worker *worker)
{
	const struct ol_account *account;
	const struct cs_service *service;

	account = ol_worker_account(worker);
	service = cs_service_of(account->service);

	/* Succeeded: the row of the account's service. */
	return service;
}

/*
 * Whether a service can change and remove events.  A build whose calendars
 * are only looked at sends nothing that still waits.
 */
static int
queue_writes(
	const struct cs_service *service)
{
	if (service == NULL || service->writes == 0 || service->fetch == NULL || service->change == NULL)
		return 0;

	/* Succeeded: it has the whole writing side. */
	return service->remove != NULL && service->others != NULL;
}

/*
 * Answers an invitation, unless the service already tells the answer.  An
 * event that is gone can only be declined.
 */
static void
queue_answer(
	struct ol_worker *worker,
	const struct cs_service *service,
	const struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct cs_there there;
	unsigned wanted;

	wanted = queue_answer_of(change->patch);
	if (wanted == CE_ANSWER_NONE) {
		queue_refuse(outcome);
		return;
	}
	memset(&there, 0, sizeof(there));
	service->fetch(worker, change, item, length, &there, outcome);
	if (outcome->kind != OL_DONE) {
		cs_there_clear(&there);
		return;
	}
	if (there.item == NULL && wanted == CE_ANSWER_NO)
		queue_settle_gone(&there, settle, outcome);
	else if (there.item == NULL)
		queue_end(outcome, OL_CONFLICT);
	else if (there.item->event->answer == wanted)
		queue_settle_there(&there, settle, outcome);
	else
		service->answer(worker, change, &there, wanted, settle, outcome);
	cs_there_clear(&there);
	if (outcome->kind == OL_DONE)
		ol_worker_wake(worker, NULL);
}

/* The answer a change gives; CE_ANSWER_NONE: none. */
static unsigned
queue_answer_of(
	struct mj_value *patch)
{
	static const char *const words[] = { "yes", "maybe", "no" };
	static const unsigned answers[] = { CE_ANSWER_YES, CE_ANSWER_MAYBE, CE_ANSWER_NO };
	const char *word;
	size_t at;
	int order;

	word = ol_json_text(patch, "answer");
	if (word == NULL)
		return CE_ANSWER_NONE;
	for (at = 0U; at < sizeof(words) / sizeof(words[0]); at++) {
		order = strcmp(word, words[at]);
		if (order == 0)
			return answers[at];
	}

	/* Succeeded: not a word of an answer. */
	return CE_ANSWER_NONE;
}

/* Whether a change is of an event or a turn the service has. */
static int
queue_of_event(
	unsigned op)
{
	if (op == CE_OP_CHANGE || op == CE_OP_CHANGE_ONE)
		return 1;

	/* Succeeded: whether it removes one. */
	return op == CE_OP_DELETE || op == CE_OP_DELETE_ONE;
}

/* Whether a change removes an event or a turn. */
static int
queue_removal(
	unsigned op)
{
	/* Succeeded: whether it is one of the two removals. */
	return op == CE_OP_DELETE || op == CE_OP_DELETE_ONE;
}

/*
 * Adds, after a creation, the removal of each turn its event names as removed.
 * The creation is done only once they all wait; a failure sends it again.
 */
static void
queue_gone(
	struct ol_worker *worker,
	const struct ol_change *change,
	const struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct ol_queue *queue;
	struct mj_value *event;
	struct mj_value *list;
	struct mj_value *entry;
	int error;

	event = mj_get(change->patch, "event");
	list = mj_get(event, "gone");
	if (list == NULL || list->type != MJ_ARRAY || settle->key == NULL)
		return;
	queue = ol_worker_queue(worker);
	for (entry = list->child; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_STRING || entry->text == NULL)
			continue;
		error = queue_gone_one(queue, change->uuid, settle->key, entry->text);
		if (error != 0) {
			queue_end(outcome, OL_FAILED);
			return;
		}
	}
}

/* Adds the removal of one turn of a new series, without telling anybody. */
static int
queue_gone_one(
	struct ol_queue *queue,
	const char *uuid,
	const char *key,
	const char *name)
{
	struct ol_change change;
	struct mj_value *patch;
	char digest[SHA256_DIGEST_STRING_LENGTH];
	char text[160];
	char *object;
	size_t length;
	int error;

	/* The mark: the first half of the digest of the creation's and the name. */
	(void)snprintf(text, sizeof(text), "%s/%s", uuid, name);
	length = strlen(text);
	(void)SHA256Data((const uint8_t *)text, length, digest);
	memset(&change, 0, sizeof(change));
	(void)snprintf(change.uuid, sizeof(change.uuid), "%.8s-%.4s-%.4s-%.4s-%.12s",
		       digest, digest + 8, digest + 12, digest + 16, digest + 20);

	/* The removal of the named turn of the new series. */
	patch = mj_new(MJ_OBJECT);
	if (patch == NULL)
		return ENOMEM;
	error = ol_json_set_integer(patch, "v", 1);
	if (error == 0)
		error = ol_json_set_text(patch, "original", name);
	if (error == 0)
		error = ol_json_set_integer(patch, "tell", 0);
	object = NULL;
	if (error == 0) {
		object = strdup(key);
		if (object == NULL)
			error = ENOMEM;
	}
	if (error == 0) {
		change.object = object;
		change.op = CE_OP_DELETE_ONE;
		change.patch = patch;
		error = ol_queue_add(queue, &change, NULL);
	}
	free(object);
	mj_free(patch);
	if (error != 0)
		return error;

	/* Succeeded: the removal waits. */
	return 0;
}

/* Sends the fields of a change that the service does not have yet. */
static void
queue_change(
	struct ol_worker *worker,
	const struct cs_service *service,
	const struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct cs_there there;
	struct mj_value *left;
	unsigned answer;
	int others;
	int tell;
	int error;

	/* What the service has now. */
	memset(&there, 0, sizeof(there));
	service->fetch(worker, change, item, length, &there, outcome);
	if (outcome->kind == OL_DONE && there.item == NULL)
		queue_end(outcome, OL_MISSING);
	if (outcome->kind != OL_DONE) {
		cs_there_clear(&there);
		return;
	}
	left = NULL;
	answer = CE_CLASH;
	error = queue_compare(service, there.item, change->patch, &answer, &left);
	if (error != 0) {
		queue_fail(outcome, error);
		cs_there_clear(&there);
		return;
	}

	/* All there: the table takes it; somebody else's: the user is asked. */
	if (answer == CE_DONE) {
		queue_shown(there.item, change->patch);
		queue_settle_there(&there, settle, outcome);
	} else if (answer == CE_CLASH) {
		queue_end(outcome, OL_CONFLICT);
	} else {
		others = 0;
		tell = queue_tell(change->patch);
		if (tell == 0)
			service->others(worker, &there, &others, outcome);
		if (outcome->kind == OL_DONE && others != 0)
			queue_end(outcome, OL_CONFLICT);
		if (outcome->kind == OL_DONE)
			service->change(worker, change, &there, left, settle, outcome);
	}
	mj_free(left);
	cs_there_clear(&there);

	/* The rounds bring what the service made of it. */
	if (outcome->kind == OL_DONE)
		ol_worker_wake(worker, NULL);
}

/* Removes an event that is still the one that was meant. */
static void
queue_delete(
	struct ol_worker *worker,
	const struct cs_service *service,
	const struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct cs_there there;
	int others;
	int meant;
	int tell;
	int error;

	/* What the service has now; an event already gone is removed. */
	memset(&there, 0, sizeof(there));
	service->fetch(worker, change, item, length, &there, outcome);
	if (outcome->kind != OL_DONE) {
		cs_there_clear(&there);
		return;
	}
	if (there.item == NULL) {
		queue_settle_gone(&there, settle, outcome);
		cs_there_clear(&there);
		ol_worker_wake(worker, NULL);
		return;
	}

	/* Another title or start is another event, and is not removed. */
	meant = 1;
	error = 0;
	if (change->op == CE_OP_DELETE)
		error = queue_meant(change->patch, there.item, &meant);
	if (error != 0) {
		queue_fail(outcome, error);
		cs_there_clear(&there);
		return;
	}
	others = 0;
	tell = queue_tell(change->patch);
	if (meant != 0 && tell == 0)
		service->others(worker, &there, &others, outcome);
	if (outcome->kind == OL_DONE && (meant == 0 || others != 0))
		queue_end(outcome, OL_CONFLICT);
	if (outcome->kind == OL_DONE) {
		service->remove(worker, change, &there, settle, outcome);
		if (outcome->kind == OL_MISSING)
			queue_end(outcome, OL_DONE);
		if (outcome->kind == OL_DONE)
			queue_settle_gone(&there, settle, outcome);
	}
	cs_there_clear(&there);
	if (outcome->kind == OL_DONE)
		ol_worker_wake(worker, NULL);
}

/*
 * Compares a change with the object, the change's new values read the way the
 * service tells values back.
 */
static int
queue_compare(
	const struct cs_service *service,
	const struct ce_item *item,
	struct mj_value *patch,
	unsigned *answer,
	struct mj_value **left)
{
	struct mj_value *copy;
	struct mj_value *fields;
	int error;

	*left = NULL;
	copy = NULL;
	error = cs_json_copy(patch, &copy);
	if (error != 0)
		return error;
	if (service->as_told != NULL)
		error = service->as_told(item, copy);
	fields = NULL;
	if (error == 0)
		error = ce_compare(item, copy, answer, left, &fields);
	mj_free(fields);
	mj_free(copy);
	if (error != 0)
		return error;

	/* Succeeded: the change is answered. */
	return 0;
}

/*
 * A series whose times or repetition were changed is shown from its rule
 * until the service's turns of it come.
 */
static void
queue_shown(
	struct ce_item *item,
	struct mj_value *patch)
{
	struct mj_value *set;
	struct mj_value *when;
	struct mj_value *rules;

	set = mj_get(patch, "set");
	when = mj_get(set, "when");
	rules = mj_get(set, "rules");
	if (item->kind == CE_ITEM_SERIES && (when != NULL || rules != NULL))
		item->spread = 0;
}

/* The object as the table holds it. */
static void
queue_settle_there(
	const struct cs_there *there,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	char *text;
	char *key;
	size_t length;
	int error;

	text = NULL;
	length = 0U;
	error = ce_item_write(there->item, &text, &length);
	if (error != 0) {
		queue_fail(outcome, error);
		return;
	}
	key = strdup(there->key);
	if (key == NULL) {
		free(text);
		queue_fail(outcome, ENOMEM);
		return;
	}
	free(settle->key);
	free(settle->value);
	settle->key = key;
	settle->value = text;
	settle->length = length;
	settle->gone = 0;
	queue_end(outcome, OL_DONE);
}

/*
 * The object is no more; the table drops its record.  A removed turn that was
 * never in the table has none.
 */
static void
queue_settle_gone(
	const struct cs_there *there,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	char *key;

	key = NULL;
	if (there->key != NULL) {
		key = strdup(there->key);
		if (key == NULL) {
			queue_fail(outcome, ENOMEM);
			return;
		}
	}
	free(settle->key);
	settle->key = key;
	settle->gone = 1;
	queue_end(outcome, OL_DONE);
}

/* Whether an event still has the title and the start of the one meant. */
static int
queue_meant(
	struct mj_value *patch,
	const struct ce_item *item,
	int *meant)
{
	struct mj_value *was;
	struct mj_value *start;
	struct mj_value *now;
	struct mj_value *old_value;
	struct mj_value *now_value;
	const char *title;
	const char *now_title;
	int same;
	int order;
	int error;

	*meant = 0;
	was = mj_get(patch, "was");
	title = ol_json_text(was, "title");
	start = mj_get(was, "start");
	if (title == NULL || start == NULL)
		return EINVAL;
	now_title = item->event->title;
	if (now_title == NULL)
		now_title = "";
	order = strcmp(title, now_title);
	if (order != 0)
		return 0;

	/* The starts are compared as the times of an event are. */
	now = NULL;
	error = ce_when_to_json(&item->event->start, &now);
	if (error != 0)
		return error;
	old_value = NULL;
	now_value = NULL;
	error = queue_start_value(start, &old_value);
	if (error == 0)
		error = queue_start_value(now, &now_value);
	same = 0;
	if (error == 0)
		error = ce_field_same("when", old_value, NULL, now_value, NULL, &same);
	mj_free(now);
	mj_free(old_value);
	mj_free(now_value);
	if (error != 0)
		return error;
	*meant = same;

	/* Succeeded: meant says whether it is the same event. */
	return 0;
}

/* A "when" whose start and end are both the given start. */
static int
queue_start_value(
	struct mj_value *start,
	struct mj_value **value)
{
	struct mj_value *object;
	struct mj_value *copy;
	const char *key;
	int side;
	int error;

	*value = NULL;
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	for (side = 0; side < 2; side++) {
		key = "start";
		if (side != 0)
			key = "end";
		copy = NULL;
		error = cs_json_copy(start, &copy);
		if (error == 0)
			error = mj_attach(object, key, copy);
		if (error != 0) {
			mj_free(copy);
			mj_free(object);
			return error;
		}
	}
	*value = object;

	/* Succeeded: the value is the caller's. */
	return 0;
}

/* Whether the user agreed that other people are told. */
static int
queue_tell(
	struct mj_value *patch)
{
	int64_t tell;
	int error;

	tell = 0;
	error = ol_json_integer(patch, "tell", &tell);
	if (error != 0)
		return 0;

	/* Succeeded: whether they agreed. */
	return tell != 0;
}

/* Whether somebody else is in the object as the service has it now. */
static void
queue_others(
	struct ol_worker *worker,
	const struct cs_service *service,
	const struct ol_change *change,
	int *others,
	struct ol_outcome *outcome)
{
	struct cs_there there;

	*others = 0;
	memset(&there, 0, sizeof(there));
	service->fetch(worker, change, NULL, 0U, &there, outcome);
	if (outcome->kind == OL_DONE && there.item != NULL)
		service->others(worker, &there, others, outcome);
	cs_there_clear(&there);
}

/*
 * The patch of a change sent once more: what is left to send, with all the
 * patch says about the change beside its values.
 */
static int
queue_next_patch(
	struct mj_value *patch,
	struct mj_value *left,
	struct mj_value **next)
{
	static const char *const before[] = { "v", "original", "part", "cut" };
	struct mj_value *object;
	size_t at;
	int error;

	*next = NULL;
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;

	/* The members in the order the form names them. */
	error = 0;
	for (at = 0U; error == 0 && at < sizeof(before) / sizeof(before[0]); at++)
		error = queue_copy_member(object, patch, before[at]);
	if (error == 0)
		error = queue_copy_member(object, left, "set");
	if (error == 0)
		error = queue_copy_member(object, left, "was");
	if (error == 0)
		error = queue_copy_member(object, patch, "tell");
	if (error != 0) {
		mj_free(object);
		return error;
	}
	*next = object;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/* Copies one member of an object into another, when it is there. */
static int
queue_copy_member(
	struct mj_value *to,
	struct mj_value *from,
	const char *key)
{
	struct mj_value *member;
	struct mj_value *copy;
	int error;

	member = mj_get(from, key);
	if (member == NULL)
		return 0;
	copy = NULL;
	error = cs_json_copy(member, &copy);
	if (error != 0)
		return error;
	error = mj_attach(to, key, copy);
	if (error != 0) {
		mj_free(copy);
		return error;
	}

	/* Succeeded: the object owns the copy. */
	return 0;
}

/* The outcome of a failure of the daemon's own. */
static void
queue_fail(
	struct ol_outcome *outcome,
	int error)
{
	if (error == ENOMEM) {
		queue_end(outcome, OL_FAILED);
		return;
	}
	queue_refuse(outcome);
}

/* Gives an outcome that is not a request's own. */
static void
queue_end(
	struct ol_outcome *outcome,
	unsigned kind)
{
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	outcome->word[0] = '\0';
}

/* The change stays in the queue, blocked, for the user to see. */
static void
queue_refuse(
	struct ol_outcome *outcome)
{
	outcome->kind = OL_REFUSED;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "refused");
}
