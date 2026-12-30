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
 * sent again (docs/architecture/calendar.md).
 */

#include "userland/desktop/calendarsync/graph-internal.h"

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/calendarsync/graph-json.h"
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

/* An address of the service with an id in it. */
#define WRITE_ID_ROOM		(CE_ITEM_ID_MAX * 3U + 1U)

static unsigned write_classify(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static void write_word(struct ol_outcome *outcome);
static const char *write_base(struct ol_worker *worker);
static int write_calendar(struct ol_worker *worker, const char *stream, char **id, int *can_write);
static int write_of_shared(struct ol_worker *worker, struct mj_value *of, int *shared);
static char *write_url(const char *base, const char *format, const char *id, struct ol_outcome *outcome);
static int write_window(struct mj_value *event, char *from, char *to, size_t room);
static void write_look(struct ol_worker *worker, const char *base, const char *url, const char *uuid, char **found, struct ol_outcome *outcome);
static const char *write_match(struct mj_value *root, const char *uuid);
static void write_end(struct ol_outcome *outcome, unsigned kind, const char *word);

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
			write_end(outcome, OL_FAILED, "");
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
		write_end(outcome, OL_BROKEN, "");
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
	int count_rule,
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

	/* Its turns have not come: until they do, the rule shows them. */
	if (error == 0 && count_rule != 0 && item->kind == CE_ITEM_SERIES)
		item->spread = 0;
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
	base = write_base(worker);
	if (stream == NULL || event == NULL || base == NULL) {
		write_end(outcome, OL_REFUSED, "refused");
		return;
	}
	calendar = NULL;
	can_write = 0;
	error = write_calendar(worker, stream, &calendar, &can_write);
	if (error == ENOENT) {
		write_end(outcome, OL_REFUSED, "gone");
		return;
	}
	if (error != 0) {
		write_end(outcome, OL_FAILED, "");
		return;
	}
	if (can_write == 0) {
		free(calendar);
		write_end(outcome, OL_REFUSED, "read_only");
		return;
	}

	/* A copy of a meeting would not invite anybody and would leave the meeting. */
	of = ol_json_object(change->patch, "of");
	shared = 0;
	if (of != NULL) {
		error = write_of_shared(worker, of, &shared);
		if (error != 0) {
			free(calendar);
			write_end(outcome, OL_FAILED, "");
			return;
		}
	}
	if (shared != 0) {
		free(calendar);
		write_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The body, or why there is none. */
	body = NULL;
	word = NULL;
	error = cg_create_body(event, change->uuid, &body, &word);
	if (error != 0) {
		free(calendar);
		if (error == ENOTSUP)
			write_end(outcome, OL_REFUSED, word);
		else if (error == ENOMEM)
			write_end(outcome, OL_FAILED, "");
		else
			write_end(outcome, OL_REFUSED, "refused");
		return;
	}
	url = write_url(base, "%s/me/calendars/%s/events", calendar, outcome);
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
		write_end(outcome, OL_REFUSED, "gone");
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
	cg_settle_event(worker, stream, root, 1, settle, outcome);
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
	base = write_base(worker);
	if (stream == NULL || event == NULL || base == NULL) {
		write_end(outcome, OL_REFUSED, "refused");
		return;
	}
	calendar = NULL;
	can_write = 0;
	error = write_calendar(worker, stream, &calendar, &can_write);
	if (error == ENOENT) {
		settle->gone = 1;
		write_end(outcome, OL_DONE, "");
		return;
	}
	if (error == 0)
		error = write_window(event, from, to, sizeof(from));
	if (error != 0) {
		free(calendar);
		write_end(outcome, error == EINVAL ? OL_REFUSED : OL_FAILED, error == EINVAL ? "refused" : "");
		return;
	}
	(void)snprintf(query, sizeof(query), "?startDateTime=%s&endDateTime=%s&$select=id,seriesMasterId,type,transactionId", from, to);
	url = write_url(base, "%s/me/calendars/%s/calendarView", calendar, outcome);
	free(calendar);
	if (url == NULL)
		return;
	found = malloc(strlen(url) + strlen(query) + 1U);
	if (found == NULL) {
		free(url);
		write_end(outcome, OL_FAILED, "");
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
		write_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE) {
		free(found);
		return;
	}
	url = write_url(base, "%s/me/events/%s", found, outcome);
	free(found);
	if (url == NULL)
		return;

	/* The event itself. */
	root = NULL;
	cg_get(worker, url, 0U, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING) {
		settle->gone = 1;
		write_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE)
		return;
	cg_settle_event(worker, stream, root, 1, settle, outcome);
	mj_free(root);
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

/* The address of the account's service; NULL: none. */
static const char *
write_base(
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

/* An address with a service's id in it, the caller's; NULL sets the outcome. */
static char *
write_url(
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
		write_end(outcome, OL_REFUSED, "refused");
		return NULL;
	}
	length = strlen(base) + strlen(format) + strlen(encoded) + 1U;
	url = malloc(length);
	if (url == NULL) {
		write_end(outcome, OL_FAILED, "");
		return NULL;
	}
	(void)snprintf(url, length, format, base, encoded);

	/* Succeeded: the caller owns the address. */
	return url;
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
	struct ce_time clock;
	int64_t instant;
	char *out;
	int east;
	int side;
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
	for (side = 0; side < 2; side++) {
		ce_zone_clock(ce_zone_utc(), side == 0 ? instant - WRITE_DAY : instant + WRITE_DAY, &clock, &east);
		out = side == 0 ? from : to;
		(void)snprintf(out, room, "%04u-%02u-%02uT%02u:%02u:%02uZ",
			       (unsigned)clock.year % 10000U, (unsigned)clock.month % 100U, (unsigned)clock.day % 100U,
			       (unsigned)clock.hour % 100U, (unsigned)clock.minute % 100U, (unsigned)clock.second % 100U);
	}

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
		write_end(outcome, OL_FAILED, "");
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
				write_end(outcome, OL_FAILED, "");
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
			write_end(outcome, OL_BROKEN, "");
			break;
		}
		free(address);
		address = strdup(next->text);
		mj_free(root);
		if (address == NULL) {
			write_end(outcome, OL_FAILED, "");
			break;
		}
	}
	free(address);
	if (pages == WRITE_PAGES_MAX)
		write_end(outcome, OL_BROKEN, "");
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

/* Gives an outcome that is not a request's own. */
static void
write_end(
	struct ol_outcome *outcome,
	unsigned kind,
	const char *word)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	(void)snprintf(outcome->word, sizeof(outcome->word), "%s", word);
}
