/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One turn of a series at Google Calendar (google-internal.h).
 *
 * A turn is asked for by its original start, on the clock of its series:
 * instances?originalStart= finds it whether it still stands there, was moved
 * or was removed, with one request (showDeleted=true).  An original start the
 * series has no turn at is not the same as a removed one.
 */

#include "userland/desktop/calendarsync/google-internal.h"

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/calendarsync/google-event.h"
#include "userland/desktop/calendarsync/google-json.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/link.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The room of the original start of a turn as the service is asked about it. */
#define TURN_ORIGINAL_ROOM	32U

/* The most pages of the events of one uid that are read. */
#define TURN_PAGES		40U

static char *turn_instances_url(const char *base, const char *calendar, const char *series, const char *original, struct ol_outcome *outcome);
static unsigned turn_take(const struct ce_item *series, const char *stream, const char *zone, const char *original, struct mj_value *element, struct cs_there *there, struct ol_outcome *outcome);
static char *turn_listing_url(const char *base, const char *calendar, const char *uid, const char *token, struct ol_outcome *outcome);
static int turn_cancelled(const struct ce_item *series, const char *stream, const char *zone, const char *from, struct mj_value *element, struct mj_value *names);
static int turn_excluded(const struct ce_item *master, const char *from, struct mj_value *names);
static int turn_name_add(struct mj_value *names, const char *name, const char *from);
static int turn_copy(const struct mj_value *element, struct mj_value **copy);

/*
 * The record of the event a turn's series is under key: the table's when it
 * holds the series, else the service's.
 *
 * *record is the caller's; it is NULL when the service has no such event.  An
 * event that no longer repeats is told with its record all the same.  The
 * record is told only when the outcome is OL_DONE.
 */
void
gc_series_read(
	struct ol_worker *worker,
	const char *key,
	struct ce_item **record,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct gc_where where;
	struct ce_item *kept;
	struct mj_value *root;
	struct ol_db *db;
	const char *base;
	const char *wanted;
	const char *status;
	char stream[OL_DB_KEY_MAX + 1U];
	char id[OL_DB_KEY_MAX + 1U];
	void *value;
	char *url;
	size_t length;
	int cancelled;
	int order;
	int gone;
	int error;

	/* The table's record. */
	*record = NULL;
	db = ol_worker_db(worker);
	value = NULL;
	length = 0U;
	gone = 0;
	kept = NULL;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error == 0)
		error = ce_item_read(value, length, &kept);
	free(value);
	if (error == ENOMEM) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	if (error == 0 && gone == 0 && kept->kind == CE_ITEM_SERIES) {
		*record = kept;
		gc_end(outcome, OL_DONE, "");
		return;
	}

	/* The service's, by the record's id or the key's. */
	base = gc_base(worker);
	error = gc_key_parts(key, stream, id, sizeof(stream));
	wanted = id;
	if (kept != NULL && kept->event->id != NULL && kept->event->id[0] != '\0')
		wanted = kept->event->id;
	if (base == NULL || error != 0 || wanted[0] == '#') {
		ce_item_free(kept);
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error != 0) {
		ce_item_free(kept);
		if (error == ENOENT)
			gc_end(outcome, OL_REFUSED, "gone");
		else
			gc_end(outcome, OL_FAILED, "");
		return;
	}
	url = gc_url(base, calendar.id, wanted, outcome);
	ce_item_free(kept);
	if (url == NULL) {
		gc_calendar_drop(&calendar);
		return;
	}

	/* The event itself; one removed there is told as missing or as cancelled. */
	root = NULL;
	gc_get(worker, url, 0U, &root, outcome);
	gc_word(outcome);
	free(url);
	if (outcome->kind == OL_MISSING || outcome->status == 410) {
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_DONE, "");
		return;
	}
	if (outcome->kind != OL_DONE) {
		gc_calendar_drop(&calendar);
		return;
	}
	status = ol_json_text(root, "status");
	cancelled = 0;
	if (status != NULL) {
		order = strcmp(status, "cancelled");
		cancelled = order == 0;
	}
	if (cancelled != 0) {
		mj_free(root);
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_DONE, "");
		return;
	}
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.zone = calendar.zone;
	error = gc_event_read(root, &where, record);
	mj_free(root);
	gc_calendar_drop(&calendar);
	if (error == ENOMEM) {
		gc_end(outcome, OL_FAILED, "");
		return;
	}
	if (error != 0) {
		gc_end(outcome, OL_BROKEN, "");
		return;
	}
	gc_end(outcome, OL_DONE, "");
}

/*
 * Finds a turn of a series by the clock its start had.
 *
 * series carries its key.  GC_TURN_FOUND fills there with the turn as the
 * service has it, its key and the service's words of it.  GC_TURN_REMOVED
 * says the service removed it or the whole series.  GC_TURN_UNKNOWN says the
 * series has no turn at that time.  The result is read only when the outcome
 * is OL_DONE.
 */
unsigned
gc_turn_find(
	struct ol_worker *worker,
	const struct ce_item *series,
	const char *original,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	const char *base;
	const char *series_id;
	char stream[OL_DB_KEY_MAX + 1U];
	char unused[OL_DB_KEY_MAX + 1U];
	char text[TURN_ORIGINAL_ROOM];
	char *url;
	unsigned found;
	int error;

	/* The series, its stream and the time the turn's name says. */
	base = gc_base(worker);
	series_id = series->event->id;
	error = EINVAL;
	if (series->key != NULL && base != NULL)
		error = gc_key_parts(series->key, stream, unused, sizeof(stream));
	if (error == 0)
		error = gc_original_text(original, &series->event->start, text, sizeof(text));
	if (error != 0 || series_id == NULL || series_id[0] == '\0' || series_id[0] == '#') {
		gc_end(outcome, OL_REFUSED, "refused");
		return GC_TURN_UNKNOWN;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error != 0) {
		if (error == ENOENT)
			gc_end(outcome, OL_REFUSED, "gone");
		else
			gc_end(outcome, OL_FAILED, "");
		return GC_TURN_UNKNOWN;
	}
	url = turn_instances_url(base, calendar.id, series_id, text, outcome);
	if (url == NULL) {
		gc_calendar_drop(&calendar);
		return GC_TURN_UNKNOWN;
	}

	/* The turns at that original start, removed ones among them. */
	root = NULL;
	gc_get(worker, url, 0U, &root, outcome);
	gc_word(outcome);
	free(url);
	if (outcome->kind == OL_MISSING || outcome->status == 410) {
		gc_calendar_drop(&calendar);
		gc_end(outcome, OL_DONE, "");
		return GC_TURN_REMOVED;
	}
	if (outcome->kind != OL_DONE) {
		gc_calendar_drop(&calendar);
		return GC_TURN_UNKNOWN;
	}

	/* The one whose original start is the name's. */
	found = GC_TURN_UNKNOWN;
	list = ol_json_array(root, "items");
	for (element = list != NULL ? list->child : NULL; element != NULL; element = element->next) {
		found = turn_take(series, stream, calendar.zone, original, element, there, outcome);
		if (found != GC_TURN_UNKNOWN || outcome->kind != OL_DONE)
			break;
	}
	mj_free(root);
	gc_calendar_drop(&calendar);

	/* Succeeded: found, removed, or no turn there. */
	return found;
}

/*
 * Adds to names, an array of texts, the original names from "from" on of the
 * turns of the series under key that the service removed.
 *
 * The events of the series' uid are read with their cancelled ones; the turns
 * excluded by the series' own rules count too.  A series the service has no
 * more, one that repeats no more and one without a uid add none.  The names
 * are read only when the outcome is OL_DONE.
 */
void
gc_cancelled(
	struct ol_worker *worker,
	const char *key,
	const char *from,
	struct mj_value *names,
	struct ol_outcome *outcome)
{
	struct gc_calendar calendar;
	struct ce_item *series;
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	const char *base;
	const char *next;
	char stream[OL_DB_KEY_MAX + 1U];
	char unused[OL_DB_KEY_MAX + 1U];
	char *token;
	char *url;
	unsigned page;
	int error;

	/* The series; one that does not repeat has no removed turns. */
	series = NULL;
	gc_series_read(worker, key, &series, outcome);
	if (outcome->kind != OL_DONE || series == NULL)
		return;
	if (series->kind != CE_ITEM_SERIES || series->event->uid == NULL || series->event->uid[0] == '\0') {
		ce_item_free(series);
		return;
	}
	base = gc_base(worker);
	error = gc_key_parts(key, stream, unused, sizeof(stream));
	if (base == NULL || error != 0 || series->event->id == NULL) {
		ce_item_free(series);
		gc_end(outcome, OL_REFUSED, "refused");
		return;
	}
	memset(&calendar, 0, sizeof(calendar));
	error = gc_calendar_of(worker, stream, &calendar);
	if (error != 0) {
		ce_item_free(series);
		if (error == ENOENT)
			gc_end(outcome, OL_REFUSED, "gone");
		else
			gc_end(outcome, OL_FAILED, "");
		return;
	}

	/* The events of the uid, page after page. */
	token = NULL;
	for (page = 0U; page < TURN_PAGES; page++) {
		url = turn_listing_url(base, calendar.id, series->event->uid, token, outcome);
		free(token);
		token = NULL;
		if (url == NULL)
			break;
		root = NULL;
		gc_get(worker, url, 0U, &root, outcome);
		gc_word(outcome);
		free(url);
		if (outcome->kind == OL_MISSING || outcome->status == 410) {
			gc_end(outcome, OL_DONE, "");
			break;
		}
		if (outcome->kind != OL_DONE)
			break;

		/* The removed turns the page tells. */
		error = 0;
		list = ol_json_array(root, "items");
		for (element = list != NULL ? list->child : NULL; element != NULL && error == 0; element = element->next)
			error = turn_cancelled(series, stream, calendar.zone, from, element, names);
		next = ol_json_text(root, "nextPageToken");
		if (error == 0 && next != NULL && next[0] != '\0') {
			token = strdup(next);
			if (token == NULL)
				error = ENOMEM;
		}
		mj_free(root);
		if (error != 0) {
			gc_end(outcome, OL_FAILED, "");
			break;
		}
		if (token == NULL)
			break;
	}

	/* More pages than are read: the names are not all there, so nothing may be made from them. */
	if (token != NULL)
		gc_end(outcome, OL_FAILED, "");
	free(token);
	gc_calendar_drop(&calendar);
	ce_item_free(series);
}

/* The address of the turns of a series at one original start, removed ones with them; NULL sets the outcome. */
static char *
turn_instances_url(
	const char *base,
	const char *calendar,
	const char *series,
	const char *original,
	struct ol_outcome *outcome)
{
	char wanted[TURN_ORIGINAL_ROOM * 3U];
	char *event_url;
	char *url;
	size_t room;
	int error;

	/* The series' address, and the original start made fit to stand in it. */
	error = ol_link_encode(original, wanted, sizeof(wanted));
	if (error != 0) {
		gc_end(outcome, OL_REFUSED, "refused");
		return NULL;
	}
	event_url = gc_url(base, calendar, series, outcome);
	if (event_url == NULL)
		return NULL;
	room = strlen(event_url) + strlen(wanted) + 64U;
	url = malloc(room);
	if (url == NULL) {
		free(event_url);
		gc_end(outcome, OL_FAILED, "");
		return NULL;
	}
	(void)snprintf(url, room, "%s/instances?showDeleted=true&maxResults=10&originalStart=%s", event_url, wanted);
	free(event_url);

	/* Succeeded: the caller owns the address. */
	return url;
}

/*
 * Takes an element of the answer when it is the turn of the name: found into
 * there, or removed.  GC_TURN_UNKNOWN is another turn, or a failure the
 * outcome tells.
 */
static unsigned
turn_take(
	const struct ce_item *series,
	const char *stream,
	const char *zone,
	const char *original,
	struct mj_value *element,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct gc_where where;
	struct gc_head head;
	struct ce_item *item;
	struct mj_value *raw;
	char id[CE_ITEM_ID_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char *copy;
	int order;
	int error;

	/* The element as the reading side reads it, named on the series' clock. */
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.zone = zone;
	where.series_start = &series->event->start;
	item = NULL;
	error = gc_event_read(element, &where, &item);
	if (error == ENOMEM) {
		gc_end(outcome, OL_FAILED, "");
		return GC_TURN_UNKNOWN;
	}
	if (error != 0)
		return GC_TURN_UNKNOWN;
	order = strcmp(item->event->original, original);
	if (order != 0) {
		ce_item_free(item);
		return GC_TURN_UNKNOWN;
	}
	if (item->kind == CE_ITEM_GONE) {
		ce_item_free(item);
		return GC_TURN_REMOVED;
	}

	/* The turn's key and the service's words of it. */
	raw = NULL;
	copy = NULL;
	error = gc_event_head(element, &head);
	if (error == 0)
		error = ce_item_id(head.id, id);
	if (error == 0)
		error = ol_key(key, sizeof(key), stream, id);
	if (error == 0)
		error = turn_copy(element, &raw);
	if (error == 0) {
		copy = strdup(key);
		if (copy == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		ce_item_free(item);
		mj_free(raw);
		if (error == ENOMEM)
			gc_end(outcome, OL_FAILED, "");
		else
			gc_end(outcome, OL_BROKEN, "");
		return GC_TURN_UNKNOWN;
	}
	there->key = copy;
	there->item = item;
	there->raw = raw;

	/* Succeeded: there holds the turn. */
	return GC_TURN_FOUND;
}

/* The address of a page of the events of a uid, the cancelled ones with them; NULL sets the outcome. */
static char *
turn_listing_url(
	const char *base,
	const char *calendar,
	const char *uid,
	const char *token,
	struct ol_outcome *outcome)
{
	char *events_url;
	char *uid_text;
	char *token_text;
	char *url;
	size_t uid_room;
	size_t token_room;
	size_t room;
	int error;

	/* The uid and the page token made fit to stand in an address. */
	uid_room = strlen(uid) * 3U + 1U;
	token_room = 1U;
	if (token != NULL)
		token_room = strlen(token) * 3U + 1U;
	uid_text = malloc(uid_room);
	token_text = malloc(token_room);
	if (uid_text == NULL || token_text == NULL) {
		free(uid_text);
		free(token_text);
		gc_end(outcome, OL_FAILED, "");
		return NULL;
	}
	token_text[0] = '\0';
	error = ol_link_encode(uid, uid_text, uid_room);
	if (error == 0 && token != NULL)
		error = ol_link_encode(token, token_text, token_room);
	if (error != 0) {
		free(uid_text);
		free(token_text);
		gc_end(outcome, OL_REFUSED, "refused");
		return NULL;
	}

	/* The address itself. */
	events_url = gc_url(base, calendar, NULL, outcome);
	if (events_url == NULL) {
		free(uid_text);
		free(token_text);
		return NULL;
	}
	room = strlen(events_url) + uid_room + token_room + 96U;
	url = malloc(room);
	if (url == NULL) {
		free(events_url);
		free(uid_text);
		free(token_text);
		gc_end(outcome, OL_FAILED, "");
		return NULL;
	}
	if (token == NULL)
		(void)snprintf(url, room, "%s?iCalUID=%s&singleEvents=false&showDeleted=true&maxResults=250", events_url, uid_text);
	else
		(void)snprintf(url, room, "%s?iCalUID=%s&singleEvents=false&showDeleted=true&maxResults=250&pageToken=%s", events_url, uid_text, token_text);
	free(events_url);
	free(uid_text);
	free(token_text);

	/* Succeeded: the caller owns the address. */
	return url;
}

/*
 * The names one element of the uid's events takes away from the series: a
 * cancelled turn of it, or the excluded times of the series itself.  Another
 * series of the uid tells nothing.  ENOMEM is the only failure.
 */
static int
turn_cancelled(
	const struct ce_item *series,
	const char *stream,
	const char *zone,
	const char *from,
	struct mj_value *element,
	struct mj_value *names)
{
	struct gc_where where;
	struct gc_head head;
	struct ce_item *item;
	int own_turn;
	int own_master;
	int order;
	int error;

	/* Only a turn of the series or the series itself. */
	error = gc_event_head(element, &head);
	if (error != 0 || head.removed != 0)
		return 0;
	own_turn = 0;
	own_master = 0;
	if (head.master != NULL) {
		order = strcmp(head.master, series->event->id);
		own_turn = order == 0;
	} else {
		order = strcmp(head.id, series->event->id);
		own_master = order == 0;
	}
	if (own_turn == 0 && own_master == 0)
		return 0;

	/* The element as the reading side reads it, named on the series' clock. */
	memset(&where, 0, sizeof(where));
	where.stream = stream;
	where.zone = zone;
	if (own_turn != 0)
		where.series_start = &series->event->start;
	item = NULL;
	error = gc_event_read(element, &where, &item);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* A cancelled turn is the name itself; the series names its excluded ones. */
	error = 0;
	if (own_turn != 0 && item->kind == CE_ITEM_GONE)
		error = turn_name_add(names, item->event->original, from);
	else if (own_master != 0 && item->kind == CE_ITEM_SERIES)
		error = turn_excluded(item, from, names);
	ce_item_free(item);

	/* Succeeded: the names are added. */
	return error;
}

/* Adds the turns the series' own rules exclude, from "from" on; ENOMEM. */
static int
turn_excluded(
	const struct ce_item *master,
	const char *from,
	struct mj_value *names)
{
	const struct ce_item *items[1];
	struct ce_group *group;
	size_t at;
	int error;

	/* The series as a group, its excluded times named on its clock. */
	items[0] = master;
	group = NULL;
	error = ce_items_group(items, 1U, &group);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* Each one from "from" on. */
	error = 0;
	for (at = 0U; at < group->gone_count && error == 0; at++)
		error = turn_name_add(names, group->gone[at], from);
	ce_group_free(group);

	/* Succeeded: the names are added. */
	return error;
}

/* Adds one name, when it is from "from" on; ENOMEM. */
static int
turn_name_add(
	struct mj_value *names,
	const char *name,
	const char *from)
{
	struct mj_value *value;
	int order;

	/* A turn before "from" stays with the old series. */
	order = strcmp(name, from);
	if (order < 0)
		return 0;

	/* A text of its own in the array. */
	value = mj_new(MJ_STRING);
	if (value == NULL)
		return ENOMEM;
	value->text = strdup(name);
	if (value->text == NULL) {
		mj_free(value);
		return ENOMEM;
	}
	mj_append(names, value);

	/* Succeeded: the name is in the array. */
	return 0;
}

/* A copy of an element of an answer that outlives it; the caller's. */
static int
turn_copy(
	const struct mj_value *element,
	struct mj_value **copy)
{
	char *text;
	size_t length;
	int error;

	/* Written and read again, which the reader of JSON makes a tree of its own. */
	*copy = NULL;
	text = NULL;
	length = 0U;
	error = ol_json_write(element, &text, &length);
	if (error != 0)
		return error;
	error = ol_json_parse(text, length, copy);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the copy is the caller's. */
	return 0;
}
