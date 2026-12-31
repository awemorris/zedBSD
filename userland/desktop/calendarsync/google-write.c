/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Waiting changes sent to Google Calendar (google-internal.h).
 *
 * A new event is made with an id worked out from the change's uuid, so that a
 * creation sent twice makes one event: the second is refused as used, and the
 * event is then read.  One that was removed in the meantime counts as made.
 *
 * A changed or removed event is read first, and only the fields that changed
 * are sent, with If-Match for the version read.  Each request that writes says
 * whether the other people are told (sendUpdates); left out, the service
 * would mail them.  The body of a request is made in google-json.c.
 *
 * One turn of a series is found by its original start (google-turn.c) and is
 * then changed, removed or answered by its own id.  An answer to an
 * invitation names only one's own row of the people, which leaves the others.
 */

#include "userland/desktop/calendarsync/google-internal.h"

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendarsync/google-event.h"
#include "userland/desktop/calendarsync/google-json.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/link.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The most bytes of an answer. */
#define WRITE_OUTPUT_MAX	(16U * 1024U * 1024U)

/* The room of an id the service gave a new event: "kl" and the hex digits of a uuid. */
#define WRITE_NEW_ID_ROOM	35U

static void write_settle(struct ol_worker *worker, const char *stream, struct mj_value *event, const char *original, struct ol_settle *settle, struct ol_outcome *outcome);
static void write_fetch_turn(struct ol_worker *worker, const struct ol_change *change, struct cs_there *there, struct ol_outcome *outcome);
static const char *write_own_address(struct mj_value *raw);
static int write_organizes(struct mj_value *raw);
static void write_read(struct ol_worker *worker, const char *base, const char *calendar, const char *id, struct mj_value **root, struct ol_outcome *outcome);
static int write_cancelled(struct mj_value *root);
static void write_existing(struct ol_worker *worker, const char *stream, const char *base, const char *calendar, const char *id, struct ol_settle *settle, struct ol_outcome *outcome);
static int write_of_shared(struct ol_worker *worker, struct mj_value *of, int *shared);
static int write_decode(const char *from, size_t length, char *out, size_t room);
static int write_record(struct ol_db *db, const char *key, const void *item, size_t length, struct ce_item **record);
static int write_removed_turns(struct ol_worker *worker, const char *stream, const char *series, struct ce_item ***items, size_t *count);
static void write_items_free(struct ce_item **items, size_t count);
static void write_settle_there(const struct cs_there *there, struct ol_settle *settle, struct ol_outcome *outcome);

/*
 * Makes one request that writes.
 *
 * An answer of success that is not read is done whatever its body is like:
 * the service did what was asked.  A refusal is told by Calendar's word.
 */
void
gc_call(
	struct ol_worker *worker,
	const char *method,
	const char *url,
	unsigned tell,
	const char *match,
	struct mj_value *body,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	struct ol_session *session;
	struct ol_http *http;
	struct ol_header headers[2];
	struct ol_call call;
	struct mj_value *parsed;
	const char *updates;
	char *address;
	char *text;
	size_t length;
	size_t room;
	size_t count;
	int succeeded;
	int error;

	/* Nothing is read yet. */
	if (root != NULL)
		*root = NULL;

	/* The address says who is told. */
	updates = "none";
	if (tell == GC_TELL_ALL)
		updates = "all";
	room = strlen(url) + 32U;
	address = malloc(room);
	if (address == NULL) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	(void)snprintf(address, room, "%s?sendUpdates=%s", url, updates);

	/* The body as it goes out. */
	text = NULL;
	length = 0U;
	if (body != NULL) {
		error = ol_json_write(body, &text, &length);
		if (error != 0) {
			free(address);
			gc_end(outcome, OL_FAILED, "");
			return;
		}
	}

	/* The headers: the body's kind and the version it is for. */
	count = 0U;
	if (text != NULL) {
		headers[count].name = "Content-Type";
		headers[count].value = "application/json";
		count++;
	}
	if (match != NULL) {
		headers[count].name = "If-Match";
		headers[count].value = match;
		count++;
	}

	/* The request: the token comes from the session. */
	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = method;
	call.request.url = address;
	call.request.headers = headers;
	call.request.header_count = count;
	call.request.body = text;
	call.request.body_length = length;
	call.request.output_max = WRITE_OUTPUT_MAX;
	call.request.cancel = ol_worker_cancel(worker);
	call.flags = OL_CALL_WRITE;
	call.cost = 1U;
	call.classify = gc_classify;
	session = ol_worker_session(worker);
	http = ol_worker_http(worker);
	ol_session_call(session, http, &call, outcome);
	free(text);
	free(address);

	/* A success that is not read counts whatever came of its body. */
	succeeded = outcome->status >= 200 && outcome->status <= 299;
	if (root == NULL && succeeded != 0 && (outcome->kind == OL_BROKEN || outcome->kind == OL_UNKNOWN))
		outcome->kind = OL_DONE;
	gc_word(outcome);
	if (outcome->kind != OL_DONE || root == NULL) {
		ol_reply_clear(&outcome->reply);
		return;
	}

	/* The answer is a JSON object; one that cannot be read leaves it unknown. */
	parsed = NULL;
	error = EINVAL;
	if (outcome->reply.body != NULL)
		error = ol_json_parse(outcome->reply.body, outcome->reply.length, &parsed);
	ol_reply_clear(&outcome->reply);
	if (error != 0 || parsed == NULL || parsed->type != MJ_OBJECT) {
		mj_free(parsed);
		gc_end(outcome, OL_BROKEN, "");
		return;
	}

	/* Succeeded: the caller owns the object. */
	*root = parsed;
}

/*
 * Makes the record of an event the service answered, for the table.
 *
 * On failure the outcome becomes OL_BROKEN beside the reply's success, which
 * the queue takes as not knowing what happened.
 */
void
gc_settle_event(
	struct ol_worker *worker,
	const char *stream,
	struct mj_value *event,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	/* A turn read back names itself by its original start as the service tells it. */
	write_settle(worker, stream, event, NULL, settle, outcome);
}

/*
 * Creates the event of a waiting change.
 *
 * What the service cannot hold, a calendar that may not be written and an
 * event copied from one with other people or an online meeting are refused
 * before anything is sent.  Nobody is told of a new event: none with people
 * is made here.
 */
void
gc_create(
	struct ol_worker *worker,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct mj_value *event;
	struct mj_value *of;
	struct mj_value *body;
	struct mj_value *root;
	struct mj_value *rules;
	const char *stream;
	const char *base;
	const char *word;
	char id[WRITE_NEW_ID_ROOM];
	char *url;
	int shared;
	int series;
	int error;

	/* The calendar the event goes into. */
	stream = ol_json_text(change->patch, "stream");
	event = ol_json_object(change->patch, "event");
	base = gc_base(worker);
	if (stream == NULL || event == NULL || base == NULL) {
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error == ENOENT) {
		gc_end(outcome, OL_REFUSED, "gone");
		return;
	}
	if (error != 0) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	if (calendar.can_write == 0) {
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_REFUSED, "read_only");
		return;
	}

	/* A copy of a meeting would not invite anybody and would leave the meeting. */
	of = ol_json_object(change->patch, "of");
	shared = 0;
	error = 0;
	if (of != NULL)
		error = write_of_shared(worker, of, &shared);
	if (error != 0) {
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	if (shared != 0) {
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The body, or why there is none. */
	body = NULL;
	word = NULL;
	error = gc_create_body(event, change->uuid, &body, &word);
	if (error == 0)
		error = gc_event_id(change->uuid, id);
	if (error != 0) {
		mj_free(body);
		gc_calendar_drop(&calendar);
		if (error == ENOTSUP)
			gc_end(outcome, OL_REFUSED, word);
		else if (error == ENOMEM)
			gc_end(outcome, OL_FAILED, "");
		else
			gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	url = gc_url(base, calendar.id, NULL, outcome);
	if (url == NULL) {
		mj_free(body);
		gc_calendar_drop(&calendar);
		return;
	}

	/* The one request that creates it. */
	root = NULL;
	gc_call(worker, "POST", url, GC_TELL_NONE, NULL, body, &root, outcome);
	free(url);
	mj_free(body);

	/* The calendar went away at the service, or the id is used already. */
	if (outcome->kind == OL_MISSING)
		gc_end(outcome, OL_REFUSED, "gone");
	if (outcome->kind == OL_CONFLICT && outcome->status == 409)
		write_existing(worker, stream, base, calendar.id, id, settle, outcome);
	gc_calendar_drop(&calendar);
	if (root == NULL)
		return;

	/* The record; a series is read again at once for its turns. */
	rules = ol_json_array(root, "recurrence");
	series = rules != NULL && rules->child != NULL;
	gc_settle_event(worker, stream, root, settle, outcome);
	mj_free(root);
	if (outcome->kind == OL_DONE && series != 0)
		ol_worker_wake(worker, stream);
}

/*
 * Looks for the event a change made, by the id it was made with.
 *
 * OL_DONE with settle->gone says it is not there, or was removed since.
 */
void
gc_created(
	struct ol_worker *worker,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct mj_value *root;
	const char *stream;
	const char *base;
	char id[WRITE_NEW_ID_ROOM];
	int cancelled;
	int error;

	/* The calendar and the id the change's event has. */
	stream = ol_json_text(change->patch, "stream");
	base = gc_base(worker);
	error = gc_event_id(change->uuid, id);
	if (stream == NULL || base == NULL || error != 0) {
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error == ENOENT) {
		settle->gone = 1;
		gc_end(outcome, OL_DONE, "");
		return;
	}
	if (error != 0) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}

	/* The event itself. */
	root = NULL;
	write_read(worker, base, calendar.id, id, &root, outcome);
	gc_calendar_drop(&calendar);
	cancelled = write_cancelled(root);
	if (outcome->kind == OL_MISSING || cancelled != 0) {
		mj_free(root);
		settle->gone = 1;
		gc_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;
	gc_settle_event(worker, stream, root, settle, outcome);
	mj_free(root);
}

/*
 * The event of a change as the service has it now: its record, and the
 * service's own words of it.
 *
 * The service is asked by the id of the record in the table, or of the key.
 * A change or a removal of one turn, and an answer to one, ask for the turn by
 * its original start.  OL_DONE with no item says the service has it no more.
 */
void
gc_fetch(
	struct ol_worker *worker,
	const struct ol_change *change,
	const void *item,
	size_t length,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct gc_where where;
	struct ce_item *record;
	struct mj_value *root;
	struct ol_db *db;
	const char *base;
	const char *wanted;
	const char *original;
	char stream[OL_DB_KEY_MAX + 1U];
	char id[OL_DB_KEY_MAX + 1U];
	int cancelled;
	int error;

	/* A change or an answer of one turn finds the turn of its series. */
	original = NULL;
	if (change->op == CE_OP_ANSWER)
		original = ol_json_text(change->patch, "original");
	if (change->op == CE_OP_CHANGE_ONE || change->op == CE_OP_DELETE_ONE || original != NULL) {
		write_fetch_turn(worker, change, there, outcome);
		return;
	}

	/* The key of the object as it is now: a new one has its real key. */
	db = ol_worker_db(worker);
	there->key = ol_queue_resolve_object(db, change->object);
	if (there->key == NULL) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	base = gc_base(worker);
	error = gc_key_parts(there->key, stream, id, sizeof(stream));
	if (base == NULL || error != 0) {
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The service's id: the record's, else the key's when it is not a digest. */
	record = NULL;
	error = write_record(db, there->key, item, length, &record);
	if (error != 0) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	wanted = id;
	if (record != NULL && record->event->id != NULL && record->event->id[0] != '\0')
		wanted = record->event->id;
	if (wanted[0] == '#') {
		ce_item_free(record);
		gc_end(outcome, OL_REFUSED, "unreadable");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error != 0) {
		ce_item_free(record);
		if (error == ENOENT)
			gc_end(outcome, OL_REFUSED, "gone");
		else
			gc_end(outcome, OL_FAILED, "");
		return;
	}

	/* The event at the service; one removed there is told as cancelled. */
	root = NULL;
	write_read(worker, base, calendar.id, wanted, &root, outcome);
	ce_item_free(record);
	cancelled = write_cancelled(root);
	if (outcome->kind == OL_MISSING || cancelled != 0) {
		mj_free(root);
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE) {
		gc_calendar_drop(&calendar);
		return;
	}
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.zone = calendar.zone;
	error = gc_event_read(root, &where, &there->item);
	gc_calendar_drop(&calendar);
	if (error != 0) {
		mj_free(root);
		if (error == ENOMEM)
			gc_end(outcome, OL_FAILED, "");
		else
			gc_end(outcome, OL_BROKEN, "");
		return;
	}
	there->raw = root;
	gc_end(outcome, OL_DONE, "");
}

/*
 * Sends the fields of a change that are left to send.
 *
 * A series whose times move is sent with its removed turns, those the table
 * holds among them.  A change that answers with success but not the event is
 * done, and the next round brings what the service made of it.
 */
void
gc_change(
	struct ol_worker *worker,
	const struct ol_change *change,
	const struct cs_there *there,
	struct mj_value *left,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct gc_edit edit;
	struct ce_item **turns;
	const struct ce_item **items;
	struct mj_value *set;
	struct mj_value *body;
	struct mj_value *root;
	struct mj_value *when;
	struct mj_value *rules;
	const char *base;
	const char *word;
	const char *event_id;
	const char *etag;
	const char *original;
	char stream[OL_DB_KEY_MAX + 1U];
	char unused[OL_DB_KEY_MAX + 1U];
	char *url;
	size_t turn_count;
	size_t at;
	int64_t wanted;
	unsigned tell;
	int quiet;
	int series;
	int moved;
	int answered;
	int error;

	/* What is to be sent, and where. */
	base = gc_base(worker);
	set = ol_json_object(left, "set");
	event_id = ol_json_text(there->raw, "id");
	error = gc_key_parts(there->key, stream, unused, sizeof(stream));
	if (base == NULL || set == NULL || event_id == NULL || error != 0) {
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error != 0) {
		if (error == ENOENT)
			gc_end(outcome, OL_REFUSED, "gone");
		else
			gc_end(outcome, OL_FAILED, "");
		return;
	}

	/* A moved series takes the removed turns the table holds with it. */
	when = mj_get(set, "when");
	rules = mj_get(set, "rules");
	series = there->item->kind == CE_ITEM_SERIES;
	turns = NULL;
	turn_count = 0U;
	error = 0;
	if (when != NULL && series != 0)
		error = write_removed_turns(worker, stream, there->key, &turns, &turn_count);
	items = NULL;
	if (error == 0) {
		items = malloc((turn_count + 1U) * sizeof(*items));
		if (items == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		write_items_free(turns, turn_count);
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	items[0] = there->item;
	for (at = 0U; at < turn_count; at++)
		items[at + 1U] = turns[at];

	/* The body of the fields left, or why there is none. */
	memset(&edit, 0, sizeof(edit));
	edit.items = items;
	edit.count = turn_count + 1U;
	edit.raw = there->raw;
	edit.set = set;
	edit.cut = ol_json_text(change->patch, "cut");
	body = NULL;
	word = NULL;
	quiet = 0;
	error = gc_edit_body(&edit, &body, &quiet, &word);
	free(items);
	write_items_free(turns, turn_count);
	if (error != 0) {
		gc_calendar_drop(&calendar);
		if (error == ENOTSUP)
			gc_end(outcome, OL_REFUSED, word);
		else if (error == ENOMEM)
			gc_end(outcome, OL_FAILED, "");
		else
			gc_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* Nothing the service holds changed: the table takes what it has. */
	if (body->child == NULL) {
		mj_free(body);
		gc_calendar_drop(&calendar);
		write_settle_there(there, settle, outcome);
		return;
	}
	url = gc_url(base, calendar.id, event_id, outcome);
	gc_calendar_drop(&calendar);
	if (url == NULL) {
		mj_free(body);
		return;
	}

	/* The others are told when the user agreed and they see something of it. */
	wanted = 0;
	error = ol_json_integer(change->patch, "tell", &wanted);
	tell = GC_TELL_NONE;
	if (error == 0 && wanted != 0 && quiet == 0)
		tell = GC_TELL_ALL;

	/* The change itself, on the version that was compared. */
	etag = ol_json_text(there->raw, "etag");
	root = NULL;
	gc_call(worker, "PATCH", url, tell, etag, body, &root, outcome);
	free(url);
	mj_free(body);
	moved = when != NULL || rules != NULL || edit.cut != NULL;

	/* The record of the answer; a success that does not tell it is done all the same. */
	answered = outcome->status >= 200 && outcome->status <= 299;
	original = NULL;
	if (there->item->kind == CE_ITEM_CHANGE)
		original = there->item->event->original;
	if (outcome->kind == OL_DONE) {
		write_settle(worker, stream, root, original, settle, outcome);
		mj_free(root);
	}
	if (answered != 0 && (outcome->kind == OL_BROKEN || outcome->kind == OL_UNKNOWN)) {
		gc_end(outcome, OL_DONE, "");
		ol_worker_wake(worker, stream);
		return;
	}

	/* The new turns of a moved series come with the next reading. */
	if (outcome->kind == OL_DONE && series != 0 && moved != 0)
		ol_worker_wake(worker, stream);
}

/* Removes an event, on the version that was looked at. */
void
gc_remove(
	struct ol_worker *worker,
	const struct ol_change *change,
	const struct cs_there *there,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	const char *base;
	const char *event_id;
	const char *etag;
	char stream[OL_DB_KEY_MAX + 1U];
	char unused[OL_DB_KEY_MAX + 1U];
	char *url;
	int64_t wanted;
	unsigned tell;
	int error;

	(void)settle;

	/* The event, in the calendar of its key. */
	base = gc_base(worker);
	event_id = ol_json_text(there->raw, "id");
	error = gc_key_parts(there->key, stream, unused, sizeof(stream));
	if (base == NULL || event_id == NULL || error != 0) {
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error != 0) {
		if (error == ENOENT)
			gc_end(outcome, OL_REFUSED, "gone");
		else
			gc_end(outcome, OL_FAILED, "");
		return;
	}
	url = gc_url(base, calendar.id, event_id, outcome);
	gc_calendar_drop(&calendar);
	if (url == NULL)
		return;

	/* The others are told when the user agreed. */
	wanted = 0;
	error = ol_json_integer(change->patch, "tell", &wanted);
	tell = GC_TELL_NONE;
	if (error == 0 && wanted != 0)
		tell = GC_TELL_ALL;
	etag = ol_json_text(there->raw, "etag");
	gc_call(worker, "DELETE", url, tell, etag, NULL, NULL, outcome);
	free(url);
}

/*
 * Sends the account's answer to an invitation, of the whole event or of one
 * turn: only one's own row of the people.
 *
 * The organizer's own event, and an invitation of a group the account has no
 * row in, are refused as not invited.  The others are told when the user
 * agreed.
 */
void
gc_answer(
	struct ol_worker *worker,
	const struct ol_change *change,
	const struct cs_there *there,
	unsigned answer,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct mj_value *body;
	struct mj_value *root;
	const char *base;
	const char *event_id;
	const char *etag;
	const char *mail;
	const char *original;
	char stream[OL_DB_KEY_MAX + 1U];
	char unused[OL_DB_KEY_MAX + 1U];
	char *url;
	int64_t wanted;
	unsigned tell;
	int organizes;
	int answered;
	int error;

	/* The event, in the calendar of its key. */
	base = gc_base(worker);
	event_id = ol_json_text(there->raw, "id");
	error = gc_key_parts(there->key, stream, unused, sizeof(stream));
	if (base == NULL || event_id == NULL || error != 0) {
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* One's own event, or one without a row of one's own, has nothing to answer. */
	organizes = write_organizes(there->raw);
	mail = write_own_address(there->raw);
	if (organizes != 0 || mail == NULL) {
		gc_end(outcome, OL_REFUSED, "not_invited");
		return;
	}
	body = NULL;
	error = gc_answer_body(mail, answer, &body);
	if (error != 0) {
		if (error == ENOMEM)
			gc_end(outcome, OL_FAILED, "");
		else
			gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error != 0) {
		mj_free(body);
		if (error == ENOENT)
			gc_end(outcome, OL_REFUSED, "gone");
		else
			gc_end(outcome, OL_FAILED, "");
		return;
	}
	url = gc_url(base, calendar.id, event_id, outcome);
	gc_calendar_drop(&calendar);
	if (url == NULL) {
		mj_free(body);
		return;
	}

	/* The organizer is told, unless the user said not to. */
	wanted = 0;
	error = ol_json_integer(change->patch, "tell", &wanted);
	tell = GC_TELL_NONE;
	if (error == 0 && wanted != 0)
		tell = GC_TELL_ALL;

	/* The answer, on the version that was looked at. */
	etag = ol_json_text(there->raw, "etag");
	root = NULL;
	gc_call(worker, "PATCH", url, tell, etag, body, &root, outcome);
	free(url);
	mj_free(body);

	/* The record of the answer; a success that does not tell it is done all the same. */
	answered = outcome->status >= 200 && outcome->status <= 299;
	original = NULL;
	if (there->item->kind == CE_ITEM_CHANGE)
		original = there->item->event->original;
	if (outcome->kind == OL_DONE) {
		write_settle(worker, stream, root, original, settle, outcome);
		mj_free(root);
	}
	if (answered != 0 && (outcome->kind == OL_BROKEN || outcome->kind == OL_UNKNOWN)) {
		gc_end(outcome, OL_DONE, "");
		ol_worker_wake(worker, stream);
	}
}

/*
 * Says nobody else is in an event: a change sent without telling reaches
 * nobody, whoever came into it, so there is nothing to stop for.
 */
void
gc_others(
	struct ol_worker *worker,
	const struct cs_there *there,
	int *others,
	struct ol_outcome *outcome)
{
	(void)worker;
	(void)there;

	/* Nobody is told unless the change asks for it. */
	*others = 0;
	gc_end(outcome, OL_DONE, "");
}

/*
 * Gives an outcome that is not a request's own, releasing a reply still held.
 */
void
gc_end(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	/* Releases a reply still held, then says what came of it. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/*
 * Tells a refusal of the service by Calendar's word instead of the service's
 * reason; an outcome that is no refusal is left as it is.
 */
void
gc_word(
	struct ol_outcome *outcome)
{
	const char *word;
	int order;

	/* Only a refusal carries a word of the service. */
	if (outcome->kind != OL_REFUSED)
		return;

	/* The two reasons of an event the account may not write. */
	word = "refused";
	order = strcasecmp(outcome->word, "forbiddenForNonOrganizer");
	if (order == 0)
		word = "read_only";
	order = strcasecmp(outcome->word, "forbidden");
	if (order == 0)
		word = "read_only";
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/*
 * The address of the account's service; NULL: none is known.
 */
const char *
gc_base(
	struct ol_worker *worker)
{
	const struct ol_account *account;
	const struct ol_service *table;
	size_t count;
	size_t at;

	/* The row of the account's service. */
	account = ol_worker_account(worker);
	table = cs_services(&count);
	for (at = 0; at < count; at++) {
		if (table[at].service == account->service)
			return table[at].base;
	}

	/* Succeeded: no address is known for it. */
	return NULL;
}

/*
 * The service's id, zone and write permission of the calendar of a stream, from
 * the table.
 *
 * ENOENT: the table has no such calendar.  The caller releases it with
 * gc_calendar_drop.
 */
int
gc_calendar_of(
	struct ol_worker *worker,
	const char *stream,
	struct gc_calendar *calendar)
{
	struct ce_calendar *calendars;
	struct ol_db *db;
	size_t count;
	size_t at;
	int order;
	int error;

	/* The calendars of the table. */
	memset(calendar, 0, sizeof(*calendar));
	db = ol_worker_db(worker);
	calendars = NULL;
	count = 0U;
	error = cs_calendars_read(db, &calendars, &count);
	if (error != 0)
		return error;

	/* The one with the stream. */
	error = ENOENT;
	for (at = 0; at < count; at++) {
		order = strcmp(calendars[at].stream, stream);
		if (order != 0 || calendars[at].id == NULL)
			continue;
		error = 0;
		calendar->can_write = calendars[at].can_write;
		calendar->id = strdup(calendars[at].id);
		if (calendar->id == NULL)
			error = ENOMEM;
		if (error == 0 && calendars[at].zone != NULL) {
			calendar->zone = strdup(calendars[at].zone);
			if (calendar->zone == NULL)
				error = ENOMEM;
		}
		break;
	}
	cs_calendars_free(calendars, count);
	if (error != 0) {
		gc_calendar_drop(calendar);
		return error;
	}

	/* Succeeded: the calendar is told. */
	return 0;
}

/*
 * Releases what a calendar holds.
 */
void
gc_calendar_drop(
	struct gc_calendar *calendar)
{
	/* Its texts. */
	free(calendar->id);
	free(calendar->zone);
	memset(calendar, 0, sizeof(*calendar));
}

/*
 * The address of the events of a calendar, or of one of them when event is not
 * NULL.
 *
 * The caller frees it.  NULL sets the outcome.
 */
char *
gc_url(
	const char *base,
	const char *calendar,
	const char *event,
	struct ol_outcome *outcome)
{
	char *calendar_text;
	char *event_text;
	char *url;
	size_t calendar_room;
	size_t event_room;
	size_t room;
	int error;

	/* The ids made fit to stand in an address. */
	calendar_room = strlen(calendar) * 3U + 1U;
	event_room = 1U;
	if (event != NULL)
		event_room = strlen(event) * 3U + 1U;
	calendar_text = malloc(calendar_room);
	event_text = malloc(event_room);
	if (calendar_text == NULL || event_text == NULL) {
		free(calendar_text);
		free(event_text);
		gc_end(outcome, OL_FAILED, "");
		return NULL;
	}
	event_text[0] = '\0';
	error = ol_link_encode(calendar, calendar_text, calendar_room);
	if (error == 0 && event != NULL)
		error = ol_link_encode(event, event_text, event_room);
	if (error != 0) {
		free(calendar_text);
		free(event_text);
		gc_end(outcome, OL_REFUSED, "refused");
		return NULL;
	}

	/* The address itself. */
	room = strlen(base) + calendar_room + event_room + 32U;
	url = malloc(room);
	if (url == NULL) {
		free(calendar_text);
		free(event_text);
		gc_end(outcome, OL_FAILED, "");
		return NULL;
	}
	if (event == NULL)
		(void)snprintf(url, room, "%s/calendars/%s/events", base, calendar_text);
	else
		(void)snprintf(url, room, "%s/calendars/%s/events/%s", base, calendar_text, event_text);
	free(calendar_text);
	free(event_text);

	/* Succeeded: the caller owns the address. */
	return url;
}

/*
 * The stream and the id of an item key "i/<stream>/<id>", each with room bytes.
 *
 * EINVAL: not such a key.
 */
int
gc_key_parts(
	const char *key,
	char *stream,
	char *id,
	size_t room)
{
	const char *slash;
	size_t length;
	int order;
	int error;

	/* A key of an item. */
	order = strncmp(key, "i/", 2U);
	slash = strrchr(key, '/');
	if (order != 0 || slash == NULL || slash <= key + 1)
		return EINVAL;

	/* Its two parts. */
	length = (size_t)(slash - (key + 2));
	error = write_decode(key + 2, length, stream, room);
	if (error != 0)
		return error;
	length = strlen(slash + 1);
	error = write_decode(slash + 1, length, id, room);
	if (error != 0)
		return error;

	/* Succeeded: both are told. */
	return 0;
}

/* Puts the record of an event the service answered into the settling; a turn keeps the name it was found by. */
static void
write_settle(
	struct ol_worker *worker,
	const char *stream,
	struct mj_value *event,
	const char *original,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct gc_where where;
	struct gc_head head;
	struct ce_item *item;
	char id[CE_ITEM_ID_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char *text;
	char *copy;
	size_t length;
	int error;

	/* The calendar's zone stands for a time told without one. */
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error == ENOENT)
		error = 0;
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.zone = calendar.zone;

	/* The event as the reading side reads it. */
	item = NULL;
	text = NULL;
	copy = NULL;
	length = 0U;
	if (error == 0)
		error = gc_event_head(event, &head);
	if (error == 0)
		error = ce_item_id(head.id, id);
	if (error == 0)
		error = ol_key(key, sizeof(key), stream, id);
	if (error == 0)
		error = gc_event_read(event, &where, &item);
	if (error == 0 && original != NULL)
		(void)snprintf(item->event->original, sizeof(item->event->original), "%s", original);
	if (error == 0)
		error = ce_item_write(item, &text, &length);
	ce_item_free(item);
	gc_calendar_drop(&calendar);
	if (error == 0) {
		copy = strdup(key);
		if (copy == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		free(text);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* Succeeded: the queue owns the key and the record. */
	free(settle->key);
	free(settle->value);
	settle->key = copy;
	settle->value = text;
	settle->length = length;
	settle->gone = 0;
	outcome->kind = OL_DONE;
}

/* Finds the turn a change or an answer of one turn is for, through the record of its series. */
static void
write_fetch_turn(
	struct ol_worker *worker,
	const struct ol_change *change,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct ce_item *series;
	struct ol_db *db;
	const char *original;
	char *key;
	unsigned found;

	/* The series of the turn, under its key as it is now. */
	original = ol_json_text(change->patch, "original");
	db = ol_worker_db(worker);
	key = ol_queue_resolve_object(db, change->object);
	if (key == NULL) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	if (original == NULL) {
		free(key);
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	series = NULL;
	gc_series_read(worker, key, &series, outcome);
	if (outcome->kind != OL_DONE || series == NULL) {
		free(key);
		return;
	}

	/* An event that no longer repeats has no turns. */
	if (series->kind != CE_ITEM_SERIES) {
		free(key);
		ce_item_free(series);
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The record takes the key; a turn the series does not have cannot be done. */
	free(series->key);
	series->key = key;
	found = gc_turn_find(worker, series, original, there, outcome);
	ce_item_free(series);
	if (outcome->kind == OL_DONE && found == GC_TURN_UNKNOWN)
		gc_end(outcome, OL_REFUSED, "refused");
}

/* The address of the account's own row of the people; NULL: none. */
static const char *
write_own_address(
	struct mj_value *raw)
{
	struct mj_value *rows;
	struct mj_value *row;
	const char *address;
	int own;
	int error;

	/* The row marked as the account's. */
	rows = ol_json_array(raw, "attendees");
	address = NULL;
	for (row = rows != NULL ? rows->child : NULL; row != NULL; row = row->next) {
		own = 0;
		error = ol_json_boolean(row, "self", &own);
		if (error != 0 || own == 0)
			continue;
		address = ol_json_text(row, "email");
		break;
	}

	/* Succeeded: the address, or none. */
	return address;
}

/* Whether the account runs the event. */
static int
write_organizes(
	struct mj_value *raw)
{
	struct mj_value *organizer;
	int own;
	int error;

	/* The organizer marked as the account. */
	organizer = ol_json_object(raw, "organizer");
	own = 0;
	error = ol_json_boolean(organizer, "self", &own);
	if (error != 0)
		return 0;

	/* Succeeded: whether it is. */
	return own != 0;
}

/* Reads one event of the service, a refusal of it told by Calendar's word. */
static void
write_read(
	struct ol_worker *worker,
	const char *base,
	const char *calendar,
	const char *id,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	char *url;

	/* The event's address. */
	*root = NULL;
	url = gc_url(base, calendar, id, outcome);
	if (url == NULL)
		return;

	/* The request. */
	gc_get(worker, url, 0U, root, outcome);
	free(url);
	gc_word(outcome);
}

/* Tells whether the service says an event was removed. */
static int
write_cancelled(
	struct mj_value *root)
{
	const char *status;
	int order;

	/* No event, no word of it. */
	status = ol_json_text(root, "status");
	if (status == NULL)
		return 0;
	order = strcmp(status, "cancelled");

	/* Succeeded: whether it was. */
	return order == 0;
}

/*
 * A creation refused because the id is used: the event made with it before is
 * read, and one removed since counts as made.  One that cannot be found leaves
 * the conflict, and the same request goes again.
 */
static void
write_existing(
	struct ol_worker *worker,
	const char *stream,
	const char *base,
	const char *calendar,
	const char *id,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	int cancelled;

	/* The event with that id. */
	root = NULL;
	write_read(worker, base, calendar, id, &root, outcome);
	if (outcome->kind == OL_MISSING) {
		gc_end(outcome, OL_CONFLICT, "");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* Made and then removed: done, and nothing for the table. */
	cancelled = write_cancelled(root);
	if (cancelled != 0) {
		mj_free(root);
		settle->gone = 1;
		gc_end(outcome, OL_DONE, "");
		return;
	}
	gc_settle_event(worker, stream, root, settle, outcome);
	mj_free(root);
}

/*
 * Tells whether the event a copy was made from is a meeting with other people
 * or an online one.  One no longer in the table is not.
 */
static int
write_of_shared(
	struct ol_worker *worker,
	struct mj_value *of,
	int *shared)
{
	struct ol_db *db;
	struct ce_item *item;
	const struct ce_event *event;
	const char *key;
	char *object;
	void *value;
	size_t length;
	size_t at;
	int gone;
	int error;

	/* A copy that names nothing is of no meeting. */
	*shared = 0;
	key = ol_json_text(of, "key");
	if (key == NULL || key[0] == '\0')
		return 0;

	/* The record under the key as it is now. */
	db = ol_worker_db(worker);
	object = ol_queue_resolve_object(db, key);
	if (object == NULL)
		return ENOMEM;
	value = NULL;
	length = 0U;
	error = ol_item_get(db, object, &value, &length, &gone);
	free(object);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	item = NULL;
	error = ce_item_read(value, length, &item);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;

	/* A record that cannot be read may hold anybody. */
	if (error != 0) {
		*shared = 1;
		return 0;
	}

	/* Anybody who is not the account itself, or people beyond those kept. */
	event = item->event;
	if ((event->more & CE_MORE_ONLINE) != 0U || event->people_all > event->person_count)
		*shared = 1;
	for (at = 0; at < event->person_count; at++) {
		if (event->people[at].self == 0)
			*shared = 1;
	}
	ce_item_free(item);

	/* Succeeded: shared says whether others are in it. */
	return 0;
}

/* Undoes the %XX of one part of a key. */
static int
write_decode(
	const char *from,
	size_t length,
	char *out,
	size_t room)
{
	unsigned value;
	size_t used;
	size_t at;
	char two[3];
	char *end;

	/* Byte after byte. */
	used = 0U;
	for (at = 0U; at < length; at++) {
		if (used + 1U >= room)
			return EINVAL;
		if (from[at] != '%') {
			out[used] = from[at];
			used++;
			continue;
		}

		/* Two hex digits of a byte that is not the end of a text. */
		if (at + 2U >= length)
			return EINVAL;
		two[0] = from[at + 1U];
		two[1] = from[at + 2U];
		two[2] = '\0';
		value = (unsigned)strtoul(two, &end, 16);
		if (end != two + 2 || value == 0U)
			return EINVAL;
		out[used] = (char)value;
		used++;
		at += 2U;
	}
	if (used == 0U)
		return EINVAL;
	out[used] = '\0';

	/* Succeeded: the part is whole. */
	return 0;
}

/*
 * The record of an object in the table, from the bytes given or read by its
 * key; NULL when there is none or it cannot be read.
 */
static int
write_record(
	struct ol_db *db,
	const char *key,
	const void *item,
	size_t length,
	struct ce_item **record)
{
	void *value;
	size_t value_length;
	int gone;
	int error;

	/* The bytes, from the table when none were given. */
	*record = NULL;
	value = NULL;
	if (item == NULL) {
		error = ol_item_get(db, key, &value, &value_length, &gone);
		if (error == ENOENT)
			return 0;
		if (error != 0)
			return error;
		item = value;
		length = value_length;
	}
	error = ce_item_read(item, length, record);
	free(value);
	if (error == ENOMEM)
		return error;

	/* Succeeded: a record that cannot be read tells nothing. */
	return 0;
}

/*
 * The removed turns of a series that the table holds, the caller's.  One the
 * service has no more is left out.
 */
static int
write_removed_turns(
	struct ol_worker *worker,
	const char *stream,
	const char *series,
	struct ce_item ***items,
	size_t *count)
{
	struct ce_item **made;
	struct ce_item **grown;
	struct ce_item *item;
	struct ol_db *db;
	char prefix[OL_DB_KEY_MAX + 4U];
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	const char *previous;
	void *value;
	size_t length;
	size_t used;
	int gone;
	int order;
	int error;

	/* The items of the calendar, one after another. */
	*items = NULL;
	*count = 0U;
	made = NULL;
	used = 0U;
	db = ol_worker_db(worker);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	previous = NULL;
	for (;;) {
		error = ol_db_next(db, prefix, previous, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			goto fail;
		(void)snprintf(after, sizeof(after), "%s", key);
		previous = after;

		/* A record that went or cannot be read says nothing. */
		value = NULL;
		length = 0U;
		gone = 0;
		error = ol_item_get(db, key, &value, &length, &gone);
		if (error == ENOENT)
			continue;
		if (error != 0)
			goto fail;
		item = NULL;
		error = ce_item_read(value, length, &item);
		free(value);
		if (error == ENOMEM)
			goto fail;
		if (item == NULL)
			continue;

		/* A removed turn of this series. */
		order = 1;
		if (item->series != NULL)
			order = strcmp(item->series, series);
		if (gone != 0 || item->kind != CE_ITEM_GONE || order != 0) {
			ce_item_free(item);
			continue;
		}
		grown = realloc(made, (used + 1U) * sizeof(*made));
		if (grown == NULL) {
			ce_item_free(item);
			error = ENOMEM;
			goto fail;
		}
		made = grown;
		made[used] = item;
		used++;
	}
	*items = made;
	*count = used;

	/* Succeeded: the caller owns the turns. */
	return 0;

fail:
	write_items_free(made, used);
	return error;
}

/* Releases a list of items. */
static void
write_items_free(
	struct ce_item **items,
	size_t count)
{
	size_t at;

	/* Each, then the list. */
	for (at = 0U; at < count; at++)
		ce_item_free(items[at]);
	free(items);
}

/* The object as the table holds it: what the service has now. */
static void
write_settle_there(
	const struct cs_there *there,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	char *text;
	char *key;
	size_t length;
	int error;

	/* The record and its key. */
	text = NULL;
	length = 0U;
	key = NULL;
	error = ce_item_write(there->item, &text, &length);
	if (error == 0) {
		key = strdup(there->key);
		if (key == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		free(text);
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	free(settle->key);
	free(settle->value);
	settle->key = key;
	settle->value = text;
	settle->length = length;
	settle->gone = 0;
	gc_end(outcome, OL_DONE, "");
}
