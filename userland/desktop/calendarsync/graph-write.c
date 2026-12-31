/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Waiting changes sent to Microsoft Graph (graph-internal.h).
 *
 * A new event carries the change's uuid as its transactionId.  The service
 * keeps one event of two requests with the same one for a while; when that
 * while may be over, the event is looked for by the mark before anything is
 * sent again.
 *
 * An invitation is answered at the event's accept, tentativelyAccept or
 * decline, which tell the organizer.
 *
 * A changed or removed event is read first, and only the fields that changed
 * are sent, with If-Match for the version read.  A series cut short keeps the
 * service's pattern as it is, so that nothing only the service knows of it is
 * lost; only the range is made anew (docs/architecture/calendar.md).
 */

#include "userland/desktop/calendarsync/graph-internal.h"

#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/calendarsync/graph-json.h"
#include "userland/desktop/calendarsync/graph-rule.h"
#include "userland/desktop/libonline/link.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* The most bytes of an answer. */
#define WRITE_OUTPUT_MAX	(16U * 1024U * 1024U)

/* The pages looked through for an event of a change, and their size. */
#define WRITE_PAGES_MAX		1000U
#define WRITE_PAGE		100U

/* Seconds of a day; the look for an event goes this far either way. */
#define WRITE_DAY		86400LL

/* A repetition line the service's rule reads back as. */
#define WRITE_RULE_ROOM		512U

/* An address of the service with an id in it. */
#define WRITE_ID_ROOM		(CE_ITEM_ID_MAX * 3U + 1U)

static unsigned write_classify(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static void write_word(struct ol_outcome *outcome);
static void write_fetch_turn(struct ol_worker *worker, const struct ol_change *change, struct cs_there *there, struct ol_outcome *outcome);
static void write_settle(struct ol_worker *worker, const char *stream, struct mj_value *event, int spread, const char *original, struct ol_settle *settle, struct ol_outcome *outcome);
static void write_changed_series(struct ol_worker *worker, const char *id, const char *stream, struct mj_value *reply, int spread, struct ol_settle *settle, struct ol_outcome *outcome);
static int write_calendar(struct ol_worker *worker, const char *stream, char **id, int *can_write);
static int write_of_shared(struct ol_worker *worker, struct mj_value *of, int *shared);
static int write_window(struct mj_value *event, char *from, char *to, size_t room);
static void write_look(struct ol_worker *worker, const char *base, const char *url, const char *uuid, char **found, struct ol_outcome *outcome);
static const char *write_match(struct mj_value *root, const char *uuid);
static int write_decode(const char *from, size_t length, char *out, size_t room);
static int write_record(struct ol_db *db, const char *key, const void *item, size_t length, struct ce_item **record);
static int write_body(struct mj_value *set, const struct ce_item *item, struct mj_value *body, const char **word, int *timed);
static int write_cut_body(struct mj_value *set, const struct cs_there *there, struct mj_value *body, const char **word);
static int write_add_field(struct mj_value *set, const struct ce_item *item, const char *field);
static int write_form_of_item(const struct ce_item *item, struct ce_time *clock, struct cg_form *form, const char **word);
static int write_element_others(struct mj_value *element, const char *address);
static int write_told_rule(const struct ce_item *item, struct mj_value *set);
static int write_told_alarms(const struct ce_item *item, struct mj_value *set);
static void write_replace(struct mj_value *node, struct mj_value *value);

/*
 * Makes one request that writes.
 *
 * An answer of success that is not read is done whatever its body is like:
 * the service did what was asked.
 */
void
cg_call(
	struct ol_worker *worker,
	const char *method,
	const char *url,
	const char *match,
	struct mj_value *body,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	struct ol_session *session;
	struct ol_http *http;
	struct ol_header headers[3];
	struct ol_call call;
	struct mj_value *parsed;
	char *text;
	size_t length;
	size_t count;
	int succeeded;
	int error;

	if (root != NULL)
		*root = NULL;

	/* The body as it goes out. */
	text = NULL;
	length = 0U;
	if (body != NULL) {
		error = ol_json_write(body, &text, &length);
		if (error != 0) {
			cg_end(outcome, OL_FAILED, "");
			return;
		}
	}

	/* The headers: lasting ids, the body's kind and the version it is for. */
	headers[0].name = "Prefer";
	headers[0].value = "IdType=\"ImmutableId\"";
	count = 1U;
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

	memset(&call, 0, sizeof(call));
	ol_request_init(&call.request);
	call.request.method = method;
	call.request.url = url;
	call.request.headers = headers;
	call.request.header_count = count;
	call.request.body = text;
	call.request.body_length = length;
	call.request.output_max = WRITE_OUTPUT_MAX;
	call.request.cancel = ol_worker_cancel(worker);
	call.flags = OL_CALL_WRITE;
	call.cost = 1U;
	call.classify = write_classify;
	session = ol_worker_session(worker);
	http = ol_worker_http(worker);
	ol_session_call(session, http, &call, outcome);
	free(text);

	/* A success that is not read counts whatever came of its body. */
	succeeded = outcome->status >= 200 && outcome->status <= 299;
	if (root == NULL && succeeded != 0 && (outcome->kind == OL_BROKEN || outcome->kind == OL_UNKNOWN))
		outcome->kind = OL_DONE;
	write_word(outcome);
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
	if (error != 0 || parsed->type != MJ_OBJECT) {
		mj_free(parsed);
		cg_end(outcome, OL_BROKEN, "");
		return;
	}

	/* Succeeded: the caller owns the object. */
	*root = parsed;
}

/*
 * Makes the record of an event the service answered.
 *
 * On failure the outcome becomes OL_BROKEN beside the reply's success, which
 * the queue takes as not knowing what happened.
 */
void
cg_settle_event(
	struct ol_worker *worker,
	const char *stream,
	struct mj_value *event,
	int spread,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	/* A turn is named by the zone the service gives it. */
	write_settle(worker, stream, event, spread, NULL, settle, outcome);
}

/*
 * Creates the event of a waiting change.
 *
 * What the service cannot hold, a calendar that may not be written and an
 * event copied from one with other people are refused before anything is sent.
 */
void
cg_create(
	struct ol_worker *worker,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mj_value *event;
	struct mj_value *of;
	struct mj_value *body;
	struct mj_value *root;
	const char *stream;
	const char *base;
	const char *word;
	const char *type;
	char *calendar;
	char *url;
	int can_write;
	int shared;
	int series;
	int order;
	int error;

	/* The calendar the event goes into. */
	stream = ol_json_text(change->patch, "stream");
	event = ol_json_object(change->patch, "event");
	base = cg_base(worker);
	if (stream == NULL || event == NULL || base == NULL) {
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	calendar = NULL;
	can_write = 0;
	error = write_calendar(worker, stream, &calendar, &can_write);
	if (error == ENOENT) {
		cg_end(outcome, OL_REFUSED, "gone");
		return;
	}
	if (error != 0) {
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	if (can_write == 0) {
		free(calendar);
		cg_end(outcome, OL_REFUSED, "read_only");
		return;
	}

	/* A copy of a meeting would not invite anybody and would leave the meeting. */
	of = ol_json_object(change->patch, "of");
	shared = 0;
	if (of != NULL) {
		error = write_of_shared(worker, of, &shared);
		if (error != 0) {
			free(calendar);
			cg_end(outcome, OL_FAILED, "");
			return;
		}
	}
	if (shared != 0) {
		free(calendar);
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The body, or why there is none. */
	body = NULL;
	word = NULL;
	error = cg_create_body(event, change->uuid, &body, &word);
	if (error != 0) {
		free(calendar);
		if (error == ENOTSUP)
			cg_end(outcome, OL_REFUSED, word);
		else if (error == ENOMEM)
			cg_end(outcome, OL_FAILED, "");
		else
			cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	url = cg_url(base, "%s/me/calendars/%s/events", calendar, outcome);
	free(calendar);
	if (url == NULL) {
		mj_free(body);
		return;
	}

	/* The one request that creates it. */
	root = NULL;
	cg_call(worker, "POST", url, NULL, body, &root, outcome);
	free(url);
	mj_free(body);

	/* The calendar went away at the service. */
	if (outcome->kind == OL_MISSING) {
		cg_end(outcome, OL_REFUSED, "gone");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* The record; a series is read again at once for its turns. */
	series = 0;
	type = ol_json_text(root, "type");
	if (type != NULL) {
		order = strcmp(type, "seriesMaster");
		series = order == 0;
	}
	cg_settle_event(worker, stream, root, 0, settle, outcome);
	mj_free(root);
	if (outcome->kind == OL_DONE && series != 0)
		ol_worker_wake(worker, stream);
}

/*
 * Looks for the event a change made, by the mark it carries, among the events
 * of the calendar around its start.
 *
 * OL_DONE with settle->gone says it is not there, which may also mean that the
 * service does not list it yet.
 */
void
cg_created(
	struct ol_worker *worker,
	const struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mj_value *event;
	struct mj_value *root;
	const char *stream;
	const char *base;
	char from[32];
	char to[32];
	char query[192];
	char *calendar;
	char *found;
	char *url;
	int can_write;
	int error;

	/* The calendar and the days to look in. */
	stream = ol_json_text(change->patch, "stream");
	event = ol_json_object(change->patch, "event");
	base = cg_base(worker);
	if (stream == NULL || event == NULL || base == NULL) {
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	calendar = NULL;
	can_write = 0;
	error = write_calendar(worker, stream, &calendar, &can_write);
	if (error == ENOENT) {
		settle->gone = 1;
		cg_end(outcome, OL_DONE, "");
		return;
	}
	if (error == 0)
		error = write_window(event, from, to, sizeof(from));
	if (error != 0) {
		free(calendar);
		cg_end(outcome, error == EINVAL ? OL_REFUSED : OL_FAILED, error == EINVAL ? "refused" : "");
		return;
	}
	(void)snprintf(query, sizeof(query), "?startDateTime=%s&endDateTime=%s&$select=id,seriesMasterId,type,transactionId", from, to);
	url = cg_url(base, "%s/me/calendars/%s/calendarView", calendar, outcome);
	free(calendar);
	if (url == NULL)
		return;
	found = malloc(strlen(url) + strlen(query) + 1U);
	if (found == NULL) {
		free(url);
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	(void)strcpy(found, url);
	(void)strcat(found, query);
	free(url);
	url = found;

	/* The id of the event with the mark: of the series when it is a turn. */
	found = NULL;
	write_look(worker, base, url, change->uuid, &found, outcome);
	free(url);
	if (outcome->kind == OL_MISSING || (outcome->kind == OL_DONE && found == NULL)) {
		settle->gone = 1;
		cg_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE) {
		free(found);
		return;
	}
	url = cg_url(base, CG_EVENT_ADDRESS, found, outcome);
	free(found);
	if (url == NULL)
		return;

	/* The event itself. */
	root = NULL;
	cg_get(worker, url, 0U, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING) {
		settle->gone = 1;
		cg_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;
	cg_settle_event(worker, stream, root, 0, settle, outcome);
	mj_free(root);
}

/*
 * The event of a change as the service has it now: its record, and the
 * service's own words of it.
 *
 * The service is asked by the id of the record in the table, or of the key.
 * OL_DONE with no item says the service has it no more.  A series keeps the
 * table's way of showing its turns.
 */
void
cg_fetch(
	struct ol_worker *worker,
	const struct ol_change *change,
	const void *item,
	size_t length,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	const struct ol_account *account;
	struct cg_where where;
	struct ce_item *record;
	struct mj_value *root;
	struct ol_db *db;
	const char *base;
	const char *wanted;
	const char *original;
	char stream[OL_DB_KEY_MAX + 1U];
	char id[OL_DB_KEY_MAX + 1U];
	char *url;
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
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	base = cg_base(worker);
	error = cg_key_parts(there->key, stream, id, sizeof(stream));
	if (base == NULL || error != 0) {
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The service's id: the record's, else the key's when it is not a digest. */
	record = NULL;
	error = write_record(db, there->key, item, length, &record);
	if (error != 0) {
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	wanted = id;
	if (record != NULL && record->event->id != NULL && record->event->id[0] != '\0')
		wanted = record->event->id;
	if (wanted[0] == '#') {
		ce_item_free(record);
		cg_end(outcome, OL_REFUSED, "unreadable");
		return;
	}
	url = cg_url(base, CG_EVENT_ADDRESS, wanted, outcome);
	if (url == NULL) {
		ce_item_free(record);
		return;
	}

	/* The event at the service. */
	root = NULL;
	cg_read(worker, url, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING) {
		ce_item_free(record);
		cg_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE) {
		ce_item_free(record);
		return;
	}
	account = ol_worker_account(worker);
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.address = account->address;
	error = cg_event_read(root, &where, &there->item);
	if (error != 0) {
		ce_item_free(record);
		mj_free(root);
		if (error == ENOMEM)
			cg_end(outcome, OL_FAILED, "");
		else
			cg_end(outcome, OL_BROKEN, "");
		return;
	}
	if (record != NULL && there->item->kind == CE_ITEM_SERIES)
		there->item->spread = record->spread;
	ce_item_free(record);
	there->raw = root;
	cg_end(outcome, OL_DONE, "");
}

/*
 * Sends the fields of a change that are left to send.
 *
 * A change of an online meeting's notes would lose what the service wrote
 * into them, and is refused.  A success that does not tell the event is read
 * back, and so is a changed series, whose reply does not name its removed
 * turns; when that fails too, the next round brings it.
 */
void
cg_change(
	struct ol_worker *worker,
	const struct ol_change *change,
	const struct cs_there *there,
	struct mj_value *left,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mj_value *set;
	struct mj_value *notes;
	struct mj_value *body;
	struct mj_value *root;
	const char *base;
	const char *cut;
	const char *word;
	const char *id;
	const char *etag;
	const char *original;
	char stream[OL_DB_KEY_MAX + 1U];
	char unused[OL_DB_KEY_MAX + 1U];
	char *url;
	char *text;
	size_t length;
	int spread;
	int timed;
	int series;
	int answered;
	int error;

	base = cg_base(worker);
	set = ol_json_object(left, "set");
	id = ol_json_text(there->raw, "id");
	error = cg_key_parts(there->key, stream, unused, sizeof(stream));
	if (base == NULL || set == NULL || id == NULL || error != 0) {
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	notes = mj_get(set, "notes");
	if (notes != NULL && (there->item->event->more & CE_MORE_ONLINE) != 0U) {
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The body: the fields left, or for a series cut short its repetition. */
	body = mj_new(MJ_OBJECT);
	if (body == NULL) {
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	word = NULL;
	timed = 1;
	cut = ol_json_text(change->patch, "cut");
	if (cut != NULL)
		error = write_cut_body(set, there, body, &word);
	else
		error = write_body(set, there->item, body, &word, &timed);
	if (error != 0) {
		mj_free(body);
		if (error == ENOTSUP)
			cg_end(outcome, OL_REFUSED, word);
		else if (error == ENOMEM)
			cg_end(outcome, OL_FAILED, "");
		else
			cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	spread = there->item->spread;
	if (timed != 0)
		spread = 0;

	/* Nothing the service holds changed: the table takes what it has. */
	if (body->child == NULL) {
		mj_free(body);
		text = NULL;
		length = 0U;
		error = ce_item_write(there->item, &text, &length);
		if (error == 0)
			settle->key = strdup(there->key);
		if (error != 0 || settle->key == NULL) {
			free(text);
			cg_end(outcome, OL_FAILED, "");
			return;
		}
		settle->value = text;
		settle->length = length;
		cg_end(outcome, OL_DONE, "");
		return;
	}
	url = cg_url(base, "%s/me/events/%s", id, outcome);
	if (url == NULL) {
		mj_free(body);
		return;
	}

	/* The change itself, on the version that was compared. */
	etag = ol_json_text(there->raw, "@odata.etag");
	root = NULL;
	cg_call(worker, "PATCH", url, etag, body, &root, outcome);
	mj_free(body);
	original = NULL;
	if (change->op == CE_OP_CHANGE_ONE)
		original = there->item->event->original;

	/* A series the service took is read again, its reply kept in case. */
	answered = outcome->status >= 200 && outcome->status <= 299;
	series = there->item->kind == CE_ITEM_SERIES;
	if (series != 0 && answered != 0 && (outcome->kind == OL_DONE || outcome->kind == OL_BROKEN)) {
		free(url);
		write_changed_series(worker, id, stream, root, spread, settle, outcome);
		mj_free(root);
		return;
	}
	if (outcome->kind == OL_DONE) {
		write_settle(worker, stream, root, spread, original, settle, outcome);
		mj_free(root);
	}
	if (outcome->kind != OL_BROKEN || answered == 0) {
		free(url);
		return;
	}

	/* Done but not told: asked for, and left to the next round otherwise. */
	free(url);
	url = cg_url(base, CG_EVENT_ADDRESS, id, outcome);
	if (url == NULL) {
		cg_end(outcome, OL_DONE, "");
		return;
	}
	root = NULL;
	cg_read(worker, url, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_DONE) {
		write_settle(worker, stream, root, spread, original, settle, outcome);
		mj_free(root);
	}
	if (outcome->kind != OL_DONE)
		cg_end(outcome, OL_DONE, "");
}

/* Removes an event, on the version that was looked at. */
void
cg_remove(
	struct ol_worker *worker,
	const struct ol_change *change,
	const struct cs_there *there,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const char *base;
	const char *id;
	const char *etag;
	char *url;

	(void)change;
	(void)settle;

	base = cg_base(worker);
	id = ol_json_text(there->raw, "id");
	if (base == NULL || id == NULL) {
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	url = cg_url(base, "%s/me/events/%s", id, outcome);
	if (url == NULL)
		return;
	etag = ol_json_text(there->raw, "@odata.etag");
	cg_call(worker, "DELETE", url, etag, NULL, NULL, outcome);
	free(url);
}

/*
 * Answers an invitation, unless the account organizes the event.
 *
 * The answer is done once the service takes it: the event is read back for
 * the table, and when that fails the next round brings it.  A declined event
 * the service takes away leaves the table.
 */
void
cg_answer(
	struct ol_worker *worker,
	const struct ol_change *change,
	const struct cs_there *there,
	unsigned answer,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mj_value *body;
	struct mj_value *root;
	const char *base;
	const char *id;
	const char *original;
	const char *format;
	char stream[OL_DB_KEY_MAX + 1U];
	char unused[OL_DB_KEY_MAX + 1U];
	char *url;
	char *read_url;
	char *key;
	int64_t tell;
	int organizer;
	int error;

	base = cg_base(worker);
	id = ol_json_text(there->raw, "id");
	error = EINVAL;
	if (there->key != NULL)
		error = cg_key_parts(there->key, stream, unused, sizeof(stream));
	if (base == NULL || id == NULL || error != 0) {
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The organizer's own event has no invitation to answer. */
	organizer = 0;
	error = ol_json_boolean(there->raw, "isOrganizer", &organizer);
	if (error == 0 && organizer != 0) {
		cg_end(outcome, OL_REFUSED, "not_invited");
		return;
	}

	/* The organizer is told, unless the user said not to. */
	tell = 0;
	error = ol_json_integer(change->patch, "tell", &tell);
	if (error != 0)
		tell = 0;
	body = mj_new(MJ_OBJECT);
	if (body == NULL) {
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	error = ol_json_set_boolean(body, "sendResponse", tell != 0);
	if (error != 0) {
		mj_free(body);
		cg_end(outcome, OL_FAILED, "");
		return;
	}

	/* Both addresses first: nothing may fail between the answer and its end. */
	format = "%s/me/events/%s/decline";
	if (answer == CE_ANSWER_YES)
		format = "%s/me/events/%s/accept";
	else if (answer == CE_ANSWER_MAYBE)
		format = "%s/me/events/%s/tentativelyAccept";
	url = cg_url(base, format, id, outcome);
	if (url == NULL) {
		mj_free(body);
		return;
	}
	read_url = cg_url(base, CG_EVENT_ADDRESS, id, outcome);
	if (read_url == NULL) {
		mj_free(body);
		free(url);
		return;
	}
	cg_call(worker, "POST", url, NULL, body, NULL, outcome);
	mj_free(body);
	free(url);
	if (outcome->kind != OL_DONE) {
		free(read_url);
		return;
	}

	/* The event as it is now, for the table. */
	root = NULL;
	cg_read(worker, read_url, 1U, &root, outcome);
	free(read_url);
	if (outcome->kind == OL_MISSING && answer == CE_ANSWER_NO) {
		key = strdup(there->key);
		if (key != NULL) {
			free(settle->key);
			settle->key = key;
			settle->gone = 1;
		}
	}
	if (outcome->kind == OL_DONE) {
		original = NULL;
		if (ol_json_text(change->patch, "original") != NULL)
			original = there->item->event->original;
		write_settle(worker, stream, root, there->item->spread, original, settle, outcome);
		mj_free(root);
	}
	cg_end(outcome, OL_DONE, "");
}

/*
 * Tells whether somebody else than the account is in any part of an event:
 * the event itself, and for a series the turns changed on their own, which may
 * have guests of their own.  What cannot be told counts as somebody.
 */
void
cg_others(
	struct ol_worker *worker,
	const struct cs_there *there,
	int *others,
	struct ol_outcome *outcome)
{
	const struct ol_account *account;
	const struct ce_event *event;
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	const char *base;
	const char *id;
	char *url;
	size_t at;
	int found;

	*others = 0;
	account = ol_worker_account(worker);
	event = there->item->event;

	/* The people of the record, and those of the event as it was said. */
	found = event->people_all > event->person_count;
	for (at = 0; at < event->person_count; at++) {
		if (event->people[at].self == 0)
			found = 1;
	}
	if (found == 0)
		found = write_element_others(there->raw, account->address);
	if (found != 0 || there->item->kind != CE_ITEM_SERIES) {
		*others = found;
		cg_end(outcome, OL_DONE, "");
		return;
	}

	/* The turns changed on their own. */
	base = cg_base(worker);
	id = ol_json_text(there->raw, "id");
	if (base == NULL || id == NULL) {
		*others = 1;
		cg_end(outcome, OL_DONE, "");
		return;
	}
	url = cg_url(base, "%s/me/events/%s?$select=id,exceptionOccurrences&$expand=exceptionOccurrences", id, outcome);
	if (url == NULL)
		return;
	root = NULL;
	cg_read(worker, url, 1U, &root, outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return;
	list = mj_get(root, "exceptionOccurrences");
	element = mj_get(root, "exceptionOccurrences@odata.nextLink");
	if (list == NULL || list->type != MJ_ARRAY || element != NULL)
		found = 1;
	if (found == 0) {
		for (element = list->child; element != NULL && found == 0; element = element->next)
			found = write_element_others(element, account->address);
	}
	mj_free(root);
	*others = found;
	cg_end(outcome, OL_DONE, "");
}

/*
 * Rewrites the new values of a change as the service tells them back, so that
 * a change that arrived is not taken for somebody else's: the service keeps a
 * rule's end as a day, one reminder only, and no "default" reminders.
 */
int
cg_as_told(
	const struct ce_item *item,
	struct mj_value *patch)
{
	struct mj_value *set;
	int error;

	set = ol_json_object(patch, "set");
	if (set == NULL)
		return 0;
	error = write_told_rule(item, set);
	if (error != 0)
		return error;
	error = write_told_alarms(item, set);
	if (error != 0)
		return error;

	/* Succeeded: the values are as they will come back. */
	return 0;
}

/*
 * The address of the account's service; NULL: none.
 */
const char *
cg_base(
	struct ol_worker *worker)
{
	const struct ol_account *account;
	const struct ol_service *table;
	size_t count;
	size_t at;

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
 * An address with a service's id in it, the caller's; NULL sets the outcome.
 */
char *
cg_url(
	const char *base,
	const char *format,
	const char *id,
	struct ol_outcome *outcome)
{
	char encoded[WRITE_ID_ROOM];
	char *url;
	size_t length;
	int error;

	error = ol_link_encode(id, encoded, sizeof(encoded));
	if (error != 0) {
		cg_end(outcome, OL_REFUSED, "refused");
		return NULL;
	}
	length = strlen(base) + strlen(format) + strlen(encoded) + 1U;
	url = malloc(length);
	if (url == NULL) {
		cg_end(outcome, OL_FAILED, "");
		return NULL;
	}
	(void)snprintf(url, length, format, base, encoded);

	/* Succeeded: the caller owns the address. */
	return url;
}

/*
 * Reads one object of the service, a refusal of it told by Calendar's word.
 */
void
cg_read(
	struct ol_worker *worker,
	const char *url,
	unsigned most,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	cg_get_classified(worker, url, 0U, most, write_classify, root, outcome);
	write_word(outcome);
}

/*
 * Gives an outcome that is not a request's own.
 */
void
cg_end(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/*
 * The stream and the id of a key "i/<stream>/<id>".
 */
int
cg_key_parts(
	const char *key,
	char *stream,
	char *id,
	size_t room)
{
	const char *slash;
	size_t length;
	int order;
	int error;

	order = strncmp(key, "i/", 2U);
	slash = strrchr(key, '/');
	if (order != 0 || slash == NULL || slash <= key + 1)
		return EINVAL;
	error = write_decode(key + 2, (size_t)(slash - (key + 2)), stream, room);
	if (error != 0)
		return error;
	length = strlen(slash + 1);
	error = write_decode(slash + 1, length, id, room);
	if (error != 0)
		return error;

	/* Succeeded: both are told. */
	return 0;
}

/*
 * Writes a moment as a UTC time of the service's addresses.
 */
void
cg_moment(
	int64_t instant,
	char *out,
	size_t room)
{
	struct ce_time clock;
	int east;

	ce_zone_clock(ce_zone_utc(), instant, &clock, &east);
	(void)snprintf(out, room, "%04u-%02u-%02uT%02u:%02u:%02uZ",
		       (unsigned)clock.year % 10000U, (unsigned)clock.month % 100U, (unsigned)clock.day % 100U,
		       (unsigned)clock.hour % 100U, (unsigned)clock.minute % 100U, (unsigned)clock.second % 100U);
}

/*
 * The record of a series: the table's, unless the service took it away, else
 * the service's.  OL_DONE with none says the service has no series.
 */
void
cg_series(
	struct ol_worker *worker,
	const char *key,
	struct ce_item **series,
	struct ol_outcome *outcome)
{
	const struct ol_account *account;
	struct cg_where where;
	struct ce_item *record;
	struct mj_value *root;
	struct ol_db *db;
	const char *base;
	const char *wanted;
	void *value;
	char stream[OL_DB_KEY_MAX + 1U];
	char id[OL_DB_KEY_MAX + 1U];
	char *url;
	size_t length;
	int gone;
	int error;

	/* The table's record. */
	*series = NULL;
	db = ol_worker_db(worker);
	value = NULL;
	length = 0U;
	gone = 0;
	record = NULL;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error == 0)
		error = ce_item_read(value, length, &record);
	free(value);
	if (error == ENOMEM) {
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	if (error == 0 && gone == 0 && record->kind == CE_ITEM_SERIES) {
		*series = record;
		cg_end(outcome, OL_DONE, "");
		return;
	}

	/* The service's, by the record's id or the key's. */
	base = cg_base(worker);
	error = cg_key_parts(key, stream, id, sizeof(stream));
	wanted = id;
	if (record != NULL && record->event->id != NULL && record->event->id[0] != '\0')
		wanted = record->event->id;
	if (base == NULL || error != 0 || wanted[0] == '#') {
		ce_item_free(record);
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	url = cg_url(base, CG_EVENT_ADDRESS, wanted, outcome);
	ce_item_free(record);
	if (url == NULL)
		return;
	root = NULL;
	cg_read(worker, url, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING) {
		cg_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;
	account = ol_worker_account(worker);
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.address = account->address;
	record = NULL;
	error = cg_event_read(root, &where, &record);
	mj_free(root);
	if (error != 0) {
		cg_end(outcome, OL_BROKEN, "");
		if (error == ENOMEM)
			cg_end(outcome, OL_FAILED, "");
		return;
	}

	/* One that no longer repeats has no turns to find. */
	if (record->kind != CE_ITEM_SERIES) {
		ce_item_free(record);
		cg_end(outcome, OL_REFUSED, "TurnNotFound");
		return;
	}
	*series = record;
	cg_end(outcome, OL_DONE, "");
}

/* A refusal of one shared calendar stops that change, not the account. */
static unsigned
write_classify(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	int order;

	(void)call;

	if (reply->status != 403)
		return kind;
	order = strcmp(word, "ErrorAccessDenied");
	if (order != 0)
		return kind;

	/* Succeeded: refused for this request alone. */
	return OL_REFUSED;
}

/* A refusal is told by Calendar's word, not the service's code. */
static void
write_word(
	struct ol_outcome *outcome)
{
	const char *word;
	int order;

	if (outcome->kind != OL_REFUSED)
		return;
	word = "refused";
	order = strcmp(outcome->word, "ErrorOccurrenceCrossingBoundary");
	if (order == 0)
		word = "crossing";
	order = strcmp(outcome->word, "ErrorAccessDenied");
	if (order == 0)
		word = "read_only";
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}

/*
 * The turn a change of one turn names, as the service has it now: there->item
 * is NULL when the service removed it.  A turn that cannot be found refuses
 * the change, with the code TurnNotFound.
 */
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
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	if (original == NULL) {
		free(key);
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}
	series = NULL;
	cg_series(worker, key, &series, outcome);
	if (outcome->kind != OL_DONE || series == NULL) {
		free(key);
		return;
	}

	/* The record takes the key. */
	free(series->key);
	series->key = key;
	found = cg_turn_find(worker, series, original, there, outcome);
	ce_item_free(series);
	if (outcome->kind == OL_DONE && found == CG_TURN_UNKNOWN)
		cg_end(outcome, OL_REFUSED, "TurnNotFound");
}

/*
 * The record of an answered event; original: the name a changed turn keeps,
 * or NULL.
 */
static void
write_settle(
	struct ol_worker *worker,
	const char *stream,
	struct mj_value *event,
	int spread,
	const char *original,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct ol_account *account;
	struct cg_where where;
	struct cg_head head;
	struct ce_item *item;
	char id[CE_ITEM_ID_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char *text;
	size_t length;
	int error;

	/* The event as the reading side reads it. */
	account = ol_worker_account(worker);
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.address = account->address;
	item = NULL;
	text = NULL;
	length = 0U;
	error = cg_event_head(event, &head);
	if (error == 0)
		error = ce_item_id(head.id, id);
	if (error == 0)
		error = ol_key(key, sizeof(key), stream, id);
	if (error == 0)
		error = cg_event_read(event, &where, &item);

	/* Whether the turns come from the service or are counted from the rule. */
	if (error == 0 && item->kind == CE_ITEM_SERIES)
		item->spread = spread;

	/* A turn that was changed keeps the name it was found by. */
	if (error == 0 && original != NULL && (item->kind == CE_ITEM_CHANGE || item->kind == CE_ITEM_TURN))
		(void)snprintf(item->event->original, sizeof(item->event->original), "%s", original);
	if (error == 0)
		error = ce_item_write(item, &text, &length);
	ce_item_free(item);
	if (error == 0) {
		settle->key = strdup(key);
		if (settle->key == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		free(text);
		outcome->kind = OL_BROKEN;
		return;
	}

	/* Succeeded: the queue owns the key and the record. */
	settle->value = text;
	settle->length = length;
	settle->gone = 0;
	outcome->kind = OL_DONE;
}

/*
 * The record of a changed series: read again, because the reply to the change
 * does not name its removed turns.  When that fails the reply is taken, if it
 * told the series, and a round is asked for to bring the rest.  The change is
 * done either way.
 */
static void
write_changed_series(
	struct ol_worker *worker,
	const char *id,
	const char *stream,
	struct mj_value *reply,
	int spread,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	const char *base;
	char *url;

	base = cg_base(worker);
	url = cg_url(base, CG_EVENT_ADDRESS, id, outcome);
	if (url != NULL) {
		root = NULL;
		cg_read(worker, url, 1U, &root, outcome);
		free(url);
		if (outcome->kind == OL_DONE) {
			write_settle(worker, stream, root, spread, NULL, settle, outcome);
			mj_free(root);
			if (outcome->kind == OL_DONE)
				return;
		}
	}

	/* The reply stands for it until the next round. */
	if (reply != NULL)
		write_settle(worker, stream, reply, spread, NULL, settle, outcome);
	ol_worker_wake(worker, stream);
	cg_end(outcome, OL_DONE, "");
}

/* The service's id and write permission of the calendar of a stream. */
static int
write_calendar(
	struct ol_worker *worker,
	const char *stream,
	char **id,
	int *can_write)
{
	struct ce_calendar *calendars;
	struct ol_db *db;
	size_t count;
	size_t at;
	int order;
	int error;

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
		*id = strdup(calendars[at].id);
		*can_write = calendars[at].can_write;
		error = 0;
		if (*id == NULL)
			error = ENOMEM;
		break;
	}
	cs_calendars_free(calendars, count);
	if (error != 0)
		return error;

	/* Succeeded: the calendar is told. */
	return 0;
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

/* A day either side of the change's start, as moments of UTC. */
static int
write_window(
	struct mj_value *event,
	char *from,
	char *to,
	size_t room)
{
	struct mj_value *when;
	struct mj_value *node;
	struct ce_when start;
	int64_t instant;
	int error;

	/* The start as a moment: a day at its midnight of UTC. */
	when = ol_json_object(event, "when");
	if (when == NULL)
		return EINVAL;
	node = mj_get(when, "start");
	error = ce_when_from_json(node, &start);
	if (error != 0)
		return error;
	if (start.all_day != 0)
		instant = ce_zone_instant(ce_zone_utc(), &start.clock, NULL);
	else if (start.instant != CE_NO_INSTANT)
		instant = start.instant;
	else
		instant = ce_zone_instant(ce_zone_system(), &start.clock, NULL);

	/* The two ends of the window. */
	cg_moment(instant - WRITE_DAY, from, room);
	cg_moment(instant + WRITE_DAY, to, room);

	/* Succeeded: the window is written. */
	return 0;
}

/* Reads the pages of a view until an element carries the mark. */
static void
write_look(
	struct ol_worker *worker,
	const char *base,
	const char *url,
	const char *uuid,
	char **found,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	struct mj_value *next;
	const char *id;
	char *address;
	unsigned pages;
	int same;

	address = strdup(url);
	if (address == NULL) {
		cg_end(outcome, OL_FAILED, "");
		return;
	}
	for (pages = 0U; pages < WRITE_PAGES_MAX; pages++) {
		root = NULL;
		cg_get(worker, address, 0U, WRITE_PAGE, &root, outcome);
		if (outcome->kind != OL_DONE)
			break;
		id = write_match(root, uuid);
		if (id != NULL) {
			*found = strdup(id);
			mj_free(root);
			if (*found == NULL)
				cg_end(outcome, OL_FAILED, "");
			break;
		}

		/* The next page, on the same server. */
		next = mj_get(root, "@odata.nextLink");
		if (next == NULL) {
			mj_free(root);
			break;
		}
		same = 0;
		if (next->type == MJ_STRING && next->text != NULL)
			same = ol_link_same_server(next->text, base);
		if (same == 0) {
			mj_free(root);
			cg_end(outcome, OL_BROKEN, "");
			break;
		}
		free(address);
		address = strdup(next->text);
		mj_free(root);
		if (address == NULL) {
			cg_end(outcome, OL_FAILED, "");
			break;
		}
	}
	free(address);
	if (pages == WRITE_PAGES_MAX)
		cg_end(outcome, OL_BROKEN, "");
}

/* The id that stands for the event of the mark on a page; NULL: none. */
static const char *
write_match(
	struct mj_value *root,
	const char *uuid)
{
	struct mj_value *value;
	struct mj_value *element;
	const char *mark;
	const char *id;
	int order;

	value = mj_get(root, "value");
	if (value == NULL || value->type != MJ_ARRAY)
		return NULL;
	for (element = value->child; element != NULL; element = element->next) {
		mark = ol_json_text(element, "transactionId");
		if (mark == NULL)
			continue;
		order = strcasecmp(mark, uuid);
		if (order != 0)
			continue;
		id = ol_json_text(element, "seriesMasterId");
		if (id == NULL)
			id = ol_json_text(element, "id");
		if (id != NULL && id[0] != '\0')
			return id;
	}

	/* Succeeded: no element of the page carries it. */
	return NULL;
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

	used = 0U;
	for (at = 0U; at < length; at++) {
		if (used + 1U >= room)
			return EINVAL;
		if (from[at] != '%') {
			out[used] = from[at];
			used++;
			continue;
		}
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
 * The body of the fields left to send.  The service reads the times and the
 * repetition against each other, so a change of either sends both; *timed
 * says whether they were sent.
 */
static int
write_body(
	struct mj_value *set,
	const struct ce_item *item,
	struct mj_value *body,
	const char **word,
	int *timed)
{
	struct mj_value *combined;
	struct mj_value *when;
	struct mj_value *rules;
	struct cg_form form;
	struct ce_time clock;
	int together;
	int series;
	int error;

	combined = NULL;
	error = cs_json_copy(set, &combined);
	if (error != 0)
		return error;
	when = mj_get(set, "when");
	rules = mj_get(set, "rules");
	series = item->kind == CE_ITEM_SERIES;
	together = (when != NULL || rules != NULL) && (series != 0 || rules != NULL);
	*timed = together;
	memset(&form, 0, sizeof(form));

	/* A rule the table cannot tell would be replaced by a lesser one. */
	if (together != 0 && rules == NULL && item->partly != 0) {
		mj_free(combined);
		*word = "rule";
		return ENOTSUP;
	}
	if (together != 0 && rules == NULL)
		error = write_add_field(combined, item, "rules");
	if (error == 0 && together != 0 && when == NULL)
		error = write_add_field(combined, item, "when");
	if (error == 0 && together != 0) {
		when = mj_get(combined, "when");
		error = cg_form_of(when, &clock, &form, word);
		form.remove_rule = rules != NULL;
	}
	if (error == 0)
		error = cg_put_fields(combined, &form, body, word);
	mj_free(combined);
	if (error != 0)
		return error;

	/* Succeeded: the body holds what changed. */
	return 0;
}

/*
 * The body that ends a series earlier: the service's own pattern as it is,
 * with the range of the rule that is left.
 */
static int
write_cut_body(
	struct mj_value *set,
	const struct cs_there *there,
	struct mj_value *body,
	const char **word)
{
	struct mj_value *rules;
	struct mj_value *recurrence;
	struct mj_value *pattern;
	struct mj_value *kept;
	struct mj_value *copy;
	struct cg_form form;
	struct ce_time clock;
	int error;

	rules = mj_get(set, "rules");
	recurrence = ol_json_object(there->raw, "recurrence");
	kept = ol_json_object(recurrence, "pattern");
	if (rules == NULL || rules->type != MJ_ARRAY || rules->child == NULL || kept == NULL) {
		*word = "rule";
		return ENOTSUP;
	}

	/* The range of the rule left, then the pattern as it was. */
	error = write_form_of_item(there->item, &clock, &form, word);
	if (error != 0)
		return error;
	error = cg_put_fields(set, &form, body, word);
	if (error != 0)
		return error;
	recurrence = ol_json_object(body, "recurrence");
	pattern = ol_json_object(recurrence, "pattern");
	if (pattern == NULL) {
		*word = "rule";
		return ENOTSUP;
	}
	copy = NULL;
	error = cs_json_copy(kept, &copy);
	if (error != 0)
		return error;
	write_replace(pattern, copy);

	/* Succeeded: only the range is new. */
	return 0;
}

/* Adds the value of one field as the event has it now. */
static int
write_add_field(
	struct mj_value *set,
	const struct ce_item *item,
	const char *field)
{
	struct mj_value *value;
	int error;

	value = NULL;
	error = ce_field_value(item->event, (const char *const *)item->rules, item->rule_count, field, &value);
	if (error != 0)
		return error;
	error = mj_attach(set, field, value);
	if (error != 0) {
		mj_free(value);
		return error;
	}

	/* Succeeded: the set holds it. */
	return 0;
}

/* The form a rule of the event is written in: its own start. */
static int
write_form_of_item(
	const struct ce_item *item,
	struct ce_time *clock,
	struct cg_form *form,
	const char **word)
{
	struct mj_value *when;
	int error;

	when = NULL;
	error = ce_field_value(item->event, NULL, 0U, "when", &when);
	if (error != 0)
		return error;
	error = cg_form_of(when, clock, form, word);
	mj_free(when);
	if (error != 0)
		return error;

	/* Succeeded: the rule counts from the event's start. */
	return 0;
}

/*
 * Whether one element of the service names anybody but the account, or does
 * not say who is in it.
 */
static int
write_element_others(
	struct mj_value *element,
	const char *address)
{
	struct mj_value *list;
	struct mj_value *entry;
	struct mj_value *who;
	const char *mail;
	int organizer_is_self;
	int order;
	int error;

	list = mj_get(element, "attendees");
	if (list == NULL || list->type != MJ_ARRAY)
		return 1;
	for (entry = list->child; entry != NULL; entry = entry->next) {
		who = ol_json_object(entry, "emailAddress");
		mail = ol_json_text(who, "address");
		if (mail == NULL)
			return 1;
		order = strcasecmp(mail, address);
		if (order != 0)
			return 1;
	}

	/* The organizer is the account, by the service's word or the address. */
	organizer_is_self = 0;
	error = ol_json_boolean(element, "isOrganizer", &organizer_is_self);
	if (error == 0 && organizer_is_self != 0)
		return 0;
	who = ol_json_object(ol_json_object(element, "organizer"), "emailAddress");
	mail = ol_json_text(who, "address");
	if (mail == NULL)
		return 1;
	order = strcasecmp(mail, address);

	/* Succeeded: whether somebody else organizes it. */
	return order != 0;
}

/* Writes the one rule of set the way the service reads it back. */
static int
write_told_rule(
	const struct ce_item *item,
	struct mj_value *set)
{
	struct mj_value *rules;
	struct mj_value *when;
	struct mj_value *recurrence;
	struct cg_form form;
	struct ce_time clock;
	struct ce_rule rule;
	const char *value;
	const char *word;
	const char *zone_name;
	char told[WRITE_RULE_ROOM];
	char *text;
	int error;

	rules = mj_get(set, "rules");
	if (rules == NULL || rules->type != MJ_ARRAY || rules->child == NULL || rules->child->next != NULL)
		return 0;
	if (rules->child->type != MJ_STRING || rules->child->text == NULL)
		return 0;
	value = strchr(rules->child->text, ':');
	if (value == NULL)
		return 0;

	/* The start the rule counts from: the change's, else the event's. */
	word = NULL;
	when = mj_get(set, "when");
	if (when != NULL)
		error = cg_form_of(when, &clock, &form, &word);
	else
		error = write_form_of_item(item, &clock, &form, &word);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;
	error = ce_rule_read(value + 1, &clock, form.all_day, &rule);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* What cannot be sent is left as it is; sending it is refused. */
	zone_name = cg_form_zone_name(&form);
	recurrence = NULL;
	error = cg_rule_write(&rule, &clock, form.all_day, form.zone, zone_name, &recurrence);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;
	error = cg_rule_read(recurrence, form.zone, form.all_day, told, sizeof(told));
	mj_free(recurrence);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;
	text = strdup(told);
	if (text == NULL)
		return ENOMEM;
	free(rules->child->text);
	rules->child->text = text;

	/* Succeeded: the rule reads as it will come back. */
	return 0;
}

/*
 * The service keeps one reminder, the closest before the start, and cannot be
 * given the calendar's own ones.
 */
static int
write_told_alarms(
	const struct ce_item *item,
	struct mj_value *set)
{
	struct mj_value *alarms;
	struct mj_value *entry;
	struct mj_value *value;
	char *end;
	char digits[24];
	long long minutes;
	long long nearest;
	size_t count;
	int order;
	int error;

	alarms = mj_get(set, "alarms");
	if (alarms == NULL)
		return 0;

	/* "default" is not sent: what the event has now stands. */
	if (alarms->type == MJ_STRING) {
		order = strcmp(alarms->text, "default");
		if (order != 0)
			return 0;
		value = NULL;
		error = ce_field_value(item->event, NULL, 0U, "alarms", &value);
		if (error != 0)
			return error;
		write_replace(alarms, value);
		return 0;
	}
	if (alarms->type != MJ_ARRAY)
		return 0;

	/* The one the service keeps; nothing to do with none or one. */
	count = 0U;
	nearest = -1;
	for (entry = alarms->child; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_NUMBER || entry->text == NULL)
			return 0;
		minutes = strtoll(entry->text, &end, 10);
		if (*end != '\0')
			return 0;
		count++;
		if (minutes >= 0 && (nearest < 0 || minutes < nearest))
			nearest = minutes;
	}
	if (count < 2U || nearest < 0)
		return 0;
	value = mj_new(MJ_ARRAY);
	if (value == NULL)
		return ENOMEM;
	entry = mj_new(MJ_NUMBER);
	if (entry == NULL) {
		mj_free(value);
		return ENOMEM;
	}
	(void)snprintf(digits, sizeof(digits), "%lld", nearest);
	entry->text = strdup(digits);
	mj_append(value, entry);
	if (entry->text == NULL) {
		mj_free(value);
		return ENOMEM;
	}
	write_replace(alarms, value);

	/* Succeeded: one reminder is left. */
	return 0;
}

/* Gives a node of a tree the contents of another, which is released. */
static void
write_replace(
	struct mj_value *node,
	struct mj_value *value)
{
	mj_free(node->child);
	free(node->text);
	node->type = value->type;
	node->text = value->text;
	node->child = value->child;
	node->tail = value->tail;
	value->text = NULL;
	value->child = NULL;
	mj_free(value);
}
