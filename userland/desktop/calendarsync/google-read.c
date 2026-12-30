/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The events of one Google calendar, page after page (ol_page_fn): first all
 * of them that did not end before the first day, then the changes since the
 * sync token that reading ended with.  A sync token cannot be asked with a
 * first day, so the changes are asked without one and an event that happens
 * once and ended before the first day is kept out here.
 *
 * A series comes as its master, its changed and removed turns as elements of
 * their own; they are kept as items of the series (a removed turn too, as the
 * service need not tell it again).  When the service says an event is gone,
 * the items of its series that the table or the page holds go with it, but
 * for its removed turns while a change waits for it: the user may make the
 * series anew without them.
 *
 * The mark is "S;<sync token>" at the end of a reading, and in the middle of
 * one "P;<first day>;;<page token>" for the first reading or
 * "P;;<sync token>;<page token>" for the changes.  The tokens are kept as
 * they stand in the address.
 */

#include "userland/desktop/calendarsync/google.h"
#include "userland/desktop/calendarsync/google-event.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/link.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The sizes of a page: the usual one, and the one asked when it is too large. */
#define GC_EVENTS_PAGE		250U
#define GC_EVENTS_SMALL		50U

/* The scope of the mark: nothing in it changes with time. */
#define GC_SCOPE		"v1"

/* The characters a token kept in a mark may have. */
#define GC_TOKEN_CHARS		"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~%"

/* One element of a page, and the item of a master read ahead of the others. */
struct gc_element {
	struct mj_value *json;	/* NULL: left out */
	struct gc_head head;
	struct ce_item *item;
};

/* What a mark says. */
struct gc_mark {
	char from[9];		/* the first day of a first reading's following page, or "" */
	char *sync;		/* the sync token, or NULL */
	char *page;		/* the page token, or NULL */
};

/* One page being built. */
struct gc_reading {
	struct cs_stream *stream;
	struct ol_page *page;
	size_t room;
	char **series;		/* the series of each item of the page, or NULL */
	char **removed;		/* the keys of the events the service says are gone */
	size_t removed_count;
	int64_t least;		/* the start of the first day, in seconds */
};

static int first_day(const struct ce_calendar *calendar, int64_t now, char from[9]);
static int day_start(const char from[9], char *text, size_t room, int64_t *seconds);
static int mark_read(const char *text, struct gc_mark *mark);
static int token_copy(const char *start, size_t length, char **copy);
static void mark_clear(struct gc_mark *mark);
static int events_url(const struct cs_stream *stream, const struct gc_mark *mark, const char *first, unsigned size, char **url);
static void page_fetch(struct cs_stream *stream, const struct gc_mark *mark, const char *first, struct mj_value **root, struct ol_outcome *outcome);
static int page_marks(struct mj_value *root, const struct gc_mark *mark, const char *from, struct ol_page *page);
static int page_items(struct gc_reading *reading, struct mj_value *items);
static int elements_heads(struct gc_reading *reading, struct gc_element *elements, size_t count);
static int element_put(struct gc_reading *reading, struct gc_element *elements, size_t count, struct gc_element *element);
static int master_start(struct gc_reading *reading, const struct gc_element *elements, size_t count, const char *master, struct ce_when *held, const struct ce_when **start);
static int removed_add(struct gc_reading *reading, const char *id);
static int removed_has(const struct gc_reading *reading, const char *series);
static int series_drop(struct gc_reading *reading);
static int table_key(const struct gc_reading *reading, const char *id, char *key, size_t room);
static int page_add(struct gc_reading *reading, const char *id, void *value, size_t length, int gone, const char *series);
static int page_find(const struct gc_reading *reading, const char *id, size_t *at);
static void reading_clear(struct gc_reading *reading);
static void page_clear(struct ol_page *page);
static void outcome_end(struct ol_outcome *outcome, unsigned kind, int error);

/*
 * Gives one page of a calendar's events.
 */
void
gc_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct cs_stream *stream;
	struct gc_reading reading;
	struct gc_mark at;
	struct mj_value *root;
	struct mj_value *items;
	char from[9];
	char first[24];
	int error;

	(void)whole;

	/* Nothing is given unless it all succeeds. */
	memset(page, 0, sizeof(*page));
	stream = context;
	root = NULL;
	memset(&reading, 0, sizeof(reading));
	reading.stream = stream;
	reading.page = page;

	/* Where the reading stands. */
	error = mark_read(mark, &at);
	if (error == EINVAL) {
		outcome_end(outcome, OL_MARK_GONE, 0);
		return;
	}
	if (error != 0) {
		outcome_end(outcome, OL_FAILED, error);
		return;
	}

	/* The first day, of the mark, of the record, or a year ago. */
	error = 0;
	if (at.from[0] != '\0')
		memcpy(from, at.from, sizeof(from));
	else
		error = first_day(stream->calendar, stream->now, from);
	if (error == 0)
		error = day_start(from, first, sizeof(first), &reading.least);
	if (error != 0) {
		outcome_end(outcome, OL_FAILED, error);
		mark_clear(&at);
		return;
	}

	/* The answer of the service. */
	page_fetch(stream, &at, first, &root, outcome);
	if (outcome->kind != OL_DONE) {
		mark_clear(&at);
		return;
	}

	/* The page needs its list and a way on. */
	items = mj_get(root, "items");
	error = EINVAL;
	if (items != NULL && items->type == MJ_ARRAY)
		error = page_marks(root, &at, from, page);

	/* The items themselves. */
	if (error == 0)
		error = page_items(&reading, items);
	mj_free(root);
	mark_clear(&at);
	reading_clear(&reading);
	if (error == EINVAL) {
		page_clear(page);
		outcome_end(outcome, OL_BROKEN, 0);
		return;
	}
	if (error != 0) {
		page_clear(page);
		outcome_end(outcome, OL_FAILED, error);
		return;
	}

	/* Succeeded: the caller owns the page. */
	outcome_end(outcome, OL_DONE, 0);
}

/*
 * Gives the scope of a calendar's mark and the days a reading holds: from the
 * first day on, with no end.
 */
int
gc_scope(
	const struct ce_calendar *calendar,
	int64_t now,
	char *text,
	size_t room,
	char from[9],
	char to[9])
{
	int length;
	int error;

	/* The first day, and no last one. */
	error = first_day(calendar, now, from);
	if (error != 0)
		return error;
	to[0] = '\0';

	/* The mark stays good from month to month. */
	length = snprintf(text, room, "%s", GC_SCOPE);
	if (length < 0 || (size_t)length >= room)
		return EMSGSIZE;

	/* Succeeded: the scope is named. */
	return 0;
}

/* Gives the first day of a calendar: the record's, or the first of this month a year ago. */
static int
first_day(
	const struct ce_calendar *calendar,
	int64_t now,
	char from[9])
{
	struct tm clock;
	struct tm *broken;
	time_t seconds;
	size_t length;

	/* The day the record keeps, which does not move. */
	length = strlen(calendar->from);
	if (length == 8U) {
		memcpy(from, calendar->from, 9U);
		return 0;
	}

	/* A new calendar: a year back from this month. */
	seconds = (time_t)now;
	memset(&clock, 0, sizeof(clock));
	broken = gmtime_r(&seconds, &clock);
	if (broken == NULL)
		return EINVAL;
	(void)snprintf(from, 9U, "%04u%02u01", (unsigned)(clock.tm_year + 1899) % 10000U,
		       (unsigned)(clock.tm_mon + 1) % 100U);

	/* Succeeded: the day is told. */
	return 0;
}

/* Gives the start of a day in the words of a request and in seconds. */
static int
day_start(
	const char from[9],
	char *text,
	size_t room,
	int64_t *seconds)
{
	int length;
	int nanoseconds;
	int error;

	/* The day in the form of the request. */
	length = snprintf(text, room, "%.4s-%.2s-%.2sT00:00:00Z", from, from + 4, from + 6);
	if (length < 0 || (size_t)length >= room)
		return EINVAL;

	/* And in seconds, which the events are compared with. */
	error = ol_json_time(text, seconds, &nanoseconds);
	if (error != 0)
		return EINVAL;

	/* Succeeded: both are told. */
	return 0;
}

/* Reads a mark; NULL or "" is the start of a first reading.  EINVAL: not a mark of ours. */
static int
mark_read(
	const char *text,
	struct gc_mark *mark)
{
	const char *day_end;
	const char *sync_start;
	const char *sync_end;
	const char *page;
	size_t day_length;
	size_t sync_length;
	size_t digits;
	size_t length;
	int differ;
	int error;

	/* The start of a reading. */
	memset(mark, 0, sizeof(*mark));
	if (text == NULL || text[0] == '\0')
		return 0;

	/* The end of one: only the sync token. */
	differ = strncmp(text, "S;", 2U);
	if (differ == 0) {
		length = strlen(text + 2);
		error = token_copy(text + 2, length, &mark->sync);
		return error;
	}

	/* The middle of one: the first day, the sync token and the page token. */
	differ = strncmp(text, "P;", 2U);
	if (differ != 0)
		return EINVAL;
	day_end = strchr(text + 2, ';');
	if (day_end == NULL)
		return EINVAL;
	day_length = (size_t)(day_end - (text + 2));
	sync_start = day_end + 1;
	sync_end = strchr(sync_start, ';');
	if (sync_end == NULL)
		return EINVAL;
	sync_length = (size_t)(sync_end - sync_start);
	page = sync_end + 1;

	/* A first reading has its first day, the changes their sync token. */
	if (day_length == 8U && sync_length == 0U) {
		digits = strspn(text + 2, "0123456789");
		if (digits != 8U)
			return EINVAL;
		memcpy(mark->from, text + 2, 8U);
	} else if (day_length == 0U && sync_length > 0U) {
		error = token_copy(sync_start, sync_length, &mark->sync);
		if (error != 0)
			return error;
	} else {
		return EINVAL;
	}

	/* The page to go on with. */
	length = strlen(page);
	error = token_copy(page, length, &mark->page);
	if (error != 0) {
		mark_clear(mark);
		return error;
	}

	/* Succeeded: the mark is read. */
	return 0;
}

/* Takes a token of a mark. */
static int
token_copy(
	const char *start,
	size_t length,
	char **copy)
{
	size_t good;

	/* A token is not empty and holds only what an address takes. */
	*copy = NULL;
	if (length == 0U)
		return EINVAL;
	good = strspn(start, GC_TOKEN_CHARS);
	if (good < length)
		return EINVAL;
	*copy = strndup(start, length);
	if (*copy == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the token. */
	return 0;
}

/* Releases the tokens of a mark. */
static void
mark_clear(
	struct gc_mark *mark)
{
	/* The tokens. */
	free(mark->sync);
	free(mark->page);
	mark->sync = NULL;
	mark->page = NULL;
}

/* Makes the address of a page of a calendar's events. */
static int
events_url(
	const struct cs_stream *stream,
	const struct gc_mark *mark,
	const char *first,
	unsigned size,
	char **url)
{
	const char *id;
	const char *since;
	const char *since_value;
	const char *next;
	const char *next_value;
	char *encoded;
	size_t encoded_room;
	size_t room;
	int error;

	/* The calendar's id made fit to stand in the address: it may hold '#'. */
	*url = NULL;
	id = stream->calendar->id;
	encoded_room = strlen(id) * 3U + 1U;
	encoded = malloc(encoded_room);
	if (encoded == NULL)
		return ENOMEM;
	error = ol_link_encode(id, encoded, encoded_room);
	if (error != 0) {
		free(encoded);
		return error;
	}

	/* The changes since the sync token, or everything from the first day. */
	since = "&syncToken=";
	since_value = mark->sync;
	if (mark->sync == NULL) {
		since = "&timeMin=";
		since_value = first;
	}

	/* A following page. */
	next = "";
	next_value = "";
	if (mark->page != NULL) {
		next = "&pageToken=";
		next_value = mark->page;
	}

	/* The address itself. */
	room = strlen(stream->base) + encoded_room + strlen(since_value) + strlen(next_value) + 160U;
	*url = malloc(room);
	if (*url == NULL) {
		free(encoded);
		return ENOMEM;
	}
	(void)snprintf(*url, room, "%s/calendars/%s/events?singleEvents=false&showDeleted=true&maxResults=%u%s%s%s%s",
		       stream->base, encoded, size, since, since_value, next, next_value);
	free(encoded);

	/* Succeeded: the caller owns the address. */
	return 0;
}

/* Asks for one page, and asks for less when it is too large to take. */
static void
page_fetch(
	struct cs_stream *stream,
	const struct gc_mark *mark,
	const char *first,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	char *url;
	unsigned flags;
	unsigned size;
	int error;

	/* A request with a sync token may find it gone. */
	flags = 0U;
	if (mark->sync != NULL)
		flags = OL_CALL_MARK;

	/* The usual size first, and once again with a smaller one. */
	for (size = GC_EVENTS_PAGE; ; size = GC_EVENTS_SMALL) {
		error = events_url(stream, mark, first, size, &url);
		if (error != 0) {
			outcome_end(outcome, OL_FAILED, error);
			return;
		}
		gc_get(stream->worker, url, flags, root, outcome);
		free(url);
		if (size == GC_EVENTS_SMALL)
			break;
		if (outcome->kind != OL_BROKEN || outcome->status < 200 || outcome->status > 299)
			break;
	}
}

/* Writes the mark that follows the page.  EINVAL: the service gave no way on. */
static int
page_marks(
	struct mj_value *root,
	const struct gc_mark *mark,
	const char *from,
	struct ol_page *page)
{
	const char *next;
	const char *sync;
	const char *token;
	const char *held;
	char *encoded;
	char *text;
	size_t encoded_room;
	size_t room;
	int last;
	int error;

	/* A page has a following one or ends with a sync token. */
	next = ol_json_text(root, "nextPageToken");
	sync = ol_json_text(root, "nextSyncToken");
	token = sync;
	last = 1;
	if (next != NULL && next[0] != '\0') {
		token = next;
		last = 0;
	}
	if (token == NULL || token[0] == '\0')
		return EINVAL;

	/* The token as it stands in an address. */
	encoded_room = strlen(token) * 3U + 1U;
	encoded = malloc(encoded_room);
	if (encoded == NULL)
		return ENOMEM;
	error = ol_link_encode(token, encoded, encoded_room);
	if (error != 0) {
		free(encoded);
		return error;
	}

	/* The mark's text. */
	held = "";
	if (mark->sync != NULL)
		held = mark->sync;
	room = encoded_room + strlen(held) + 16U;
	text = malloc(room);
	if (text == NULL) {
		free(encoded);
		return ENOMEM;
	}
	if (last) {
		(void)snprintf(text, room, "S;%s", encoded);
		page->done = text;
	} else if (mark->sync == NULL) {
		(void)snprintf(text, room, "P;%s;;%s", from, encoded);
		page->next = text;
	} else {
		(void)snprintf(text, room, "P;;%s;%s", held, encoded);
		page->next = text;
	}
	free(encoded);

	/* Succeeded: the page has its mark. */
	return 0;
}

/* Puts the elements of a page into it, and what goes with the events that are gone. */
static int
page_items(
	struct gc_reading *reading,
	struct mj_value *items)
{
	struct gc_element *elements;
	struct mj_value *json;
	size_t count;
	size_t at;
	int error;

	/* The elements of the page. */
	count = 0U;
	for (json = items->child; json != NULL; json = json->next)
		count++;
	elements = calloc(count + 1U, sizeof(*elements));
	if (elements == NULL)
		return ENOMEM;
	at = 0U;
	for (json = items->child; json != NULL; json = json->next) {
		elements[at].json = json;
		at++;
	}

	/* The heads, and the masters, whose start names their turns. */
	error = elements_heads(reading, elements, count);

	/* Every element in its order, so that the later of two wins. */
	for (at = 0; error == 0 && at < count; at++)
		error = element_put(reading, elements, count, &elements[at]);

	/* The series of the events that are gone. */
	if (error == 0 && reading->removed_count > 0U)
		error = series_drop(reading);

	/* The masters read ahead. */
	for (at = 0; at < count; at++)
		ce_item_free(elements[at].item);
	free(elements);
	return error;
}

/* Reads the head of each element, and each master whole. */
static int
elements_heads(
	struct gc_reading *reading,
	struct gc_element *elements,
	size_t count)
{
	struct gc_element *element;
	struct gc_where where;
	size_t at;
	int error;

	/* A master needs no other to be read. */
	where.stream = reading->stream->calendar->stream;
	where.zone = reading->stream->calendar->zone;
	where.series_start = NULL;
	for (at = 0; at < count; at++) {
		element = &elements[at];
		error = gc_event_head(element->json, &element->head);
		if (error == 0 && element->head.series)
			error = gc_event_read(element->json, &where, &element->item);
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0) {
			element->json = NULL;
			reading->page->skipped++;
		}
	}

	/* Succeeded: the heads are read. */
	return 0;
}

/* Puts one element into the page: the item, or that it is gone. */
static int
element_put(
	struct gc_reading *reading,
	struct gc_element *elements,
	size_t count,
	struct gc_element *element)
{
	struct gc_where where;
	struct ce_when held;
	struct ce_item *item;
	char id[CE_ITEM_ID_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char *text;
	void *value;
	size_t length;
	size_t at;
	int64_t end;
	int known;
	int error;

	/* One left out. */
	if (element->json == NULL)
		return 0;
	error = ce_item_id(element->head.id, id);
	if (error != 0)
		return error;

	/* One the service has no more, and its series with it. */
	if (element->head.removed) {
		error = removed_add(reading, id);
		if (error == 0)
			error = page_add(reading, id, NULL, 0U, 1, NULL);
		return error;
	}

	/* The item, read now unless it is a master already read. */
	item = element->item;
	element->item = NULL;
	if (item == NULL) {
		where.stream = reading->stream->calendar->stream;
		where.zone = reading->stream->calendar->zone;
		where.series_start = NULL;
		if (element->head.master != NULL) {
			error = master_start(reading, elements, count, element->head.master, &held, &where.series_start);
			if (error != 0)
				return error;
		}
		error = gc_event_read(element->json, &where, &item);
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0) {
			reading->page->skipped++;
			return 0;
		}
	}

	/* An event that happens once and ended before the first day is not kept. */
	end = 0;
	if (item->kind == CE_ITEM_ONE)
		end = ce_when_instant(&item->event->end, ce_zone_utc());
	if (item->kind == CE_ITEM_ONE && end <= reading->least) {
		ce_item_free(item);
		known = page_find(reading, id, &at);
		error = table_key(reading, id, key, sizeof(key));
		if (error != 0)
			return error;
		value = NULL;
		error = ol_db_get(ol_worker_db(reading->stream->worker), key, &value, &length);
		free(value);
		if (error != 0 && error != ENOENT)
			return error;
		if (error == ENOENT && !known)
			return 0;
		error = page_add(reading, id, NULL, 0U, 1, NULL);
		return error;
	}

	/* The record of the item. */
	text = NULL;
	length = 0U;
	error = ce_item_write(item, &text, &length);
	if (error == ENOMEM) {
		ce_item_free(item);
		return ENOMEM;
	}
	if (error != 0) {
		ce_item_free(item);
		reading->page->skipped++;
		return 0;
	}
	error = page_add(reading, id, text, length, 0, item->series);
	ce_item_free(item);
	return error;
}

/*
 * Gives the start of a turn's master, of this page or else of the table; *start
 * stays NULL when the master is not known or cannot be read.
 */
static int
master_start(
	struct gc_reading *reading,
	const struct gc_element *elements,
	size_t count,
	const char *master,
	struct ce_when *held,
	const struct ce_when **start)
{
	struct ce_item *item;
	char id[CE_ITEM_ID_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	size_t at;
	int gone;
	int differ;
	int error;

	/* A master of this page. */
	*start = NULL;
	for (at = 0; at < count; at++) {
		if (elements[at].item == NULL)
			continue;
		differ = strcmp(elements[at].head.id, master);
		if (differ == 0) {
			*start = &elements[at].item->event->start;
			return 0;
		}
	}

	/* The master the table holds. */
	error = ce_item_id(master, id);
	if (error != 0)
		return 0;
	error = table_key(reading, id, key, sizeof(key));
	if (error != 0)
		return 0;
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(ol_worker_db(reading->stream->worker), key, &value, &length, &gone);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	item = NULL;
	error = ce_item_read(value, length, &item);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;
	*held = item->event->start;
	*start = held;
	ce_item_free(item);

	/* Succeeded: the start of the table's master. */
	return 0;
}

/* Keeps the key of an event that is gone, for its series. */
static int
removed_add(
	struct gc_reading *reading,
	const char *id)
{
	char key[OL_DB_KEY_MAX + 1U];
	char **removed;
	char *copy;
	int error;

	/* The key its turns would name it by. */
	error = table_key(reading, id, key, sizeof(key));
	if (error != 0)
		return error;
	copy = strdup(key);
	if (copy == NULL)
		return ENOMEM;
	removed = realloc(reading->removed, (reading->removed_count + 1U) * sizeof(*removed));
	if (removed == NULL) {
		free(copy);
		return ENOMEM;
	}
	reading->removed = removed;
	reading->removed[reading->removed_count] = copy;
	reading->removed_count++;

	/* Succeeded: it is kept. */
	return 0;
}

/* Tells whether a series is one of an event that is gone. */
static int
removed_has(
	const struct gc_reading *reading,
	const char *series)
{
	size_t at;
	int differ;

	/* An event of its own has none. */
	if (series == NULL)
		return 0;
	for (at = 0; at < reading->removed_count; at++) {
		differ = strcmp(reading->removed[at], series);
		if (differ == 0)
			return 1;
	}

	/* Succeeded: its series stays. */
	return 0;
}

/*
 * Marks as gone every item of the series of an event that is gone, those of
 * the page and those of the table, which is walked once.  A removed turn of
 * the table stays as it is while a change waits for its series.
 */
static int
series_drop(
	struct gc_reading *reading)
{
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_change change;
	struct ce_item *item;
	char prefix[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	char id[CE_ITEM_ID_ROOM];
	const char *previous;
	char *text;
	void *value;
	size_t length;
	size_t at;
	int gone;
	int found;
	int error;

	/* The items of the page. */
	for (at = 0; at < reading->page->count; at++) {
		found = removed_has(reading, reading->series[at]);
		if (!found)
			continue;
		free(reading->page->items[at].value);
		reading->page->items[at].value = NULL;
		reading->page->items[at].length = 0U;
		reading->page->items[at].gone = 1;
	}

	/* The items of the table. */
	db = ol_worker_db(reading->stream->worker);
	queue = ol_worker_queue(reading->stream->worker);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", reading->stream->calendar->stream);
	previous = NULL;
	for (;;) {
		error = ol_db_next(db, prefix, previous, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(after, sizeof(after), "%s", key);
		previous = after;

		/* An item that went or cannot be read is left as it is. */
		value = NULL;
		length = 0U;
		gone = 0;
		error = ol_item_get(db, key, &value, &length, &gone);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;
		item = NULL;
		error = ce_item_read(value, length, &item);
		free(value);
		if (error == ENOMEM)
			return ENOMEM;
		if (item == NULL)
			continue;

		/* One of a series that is gone. */
		found = removed_has(reading, item->series);
		if (!found || item->event->id == NULL) {
			ce_item_free(item);
			continue;
		}
		error = ce_item_id(item->event->id, id);
		if (error != 0) {
			ce_item_free(item);
			continue;
		}

		/* A removed turn is put as it is when a change waits. */
		text = NULL;
		length = 0U;
		error = ENOENT;
		if (item->kind == CE_ITEM_GONE)
			error = ol_queue_next(queue, item->series, 0U, &change);
		if (error == 0) {
			ol_change_clear(&change);
			error = ce_item_write(item, &text, &length);
		}
		ce_item_free(item);
		if (error == ENOMEM || error == EIO)
			return error;
		error = page_add(reading, id, text, length, text == NULL, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: the series went. */
	return 0;
}

/* Gives the table's key of an item of the stream. */
static int
table_key(
	const struct gc_reading *reading,
	const char *id,
	char *key,
	size_t room)
{
	int error;

	/* The stream's items are under "i/<stream>/". */
	error = ol_key(key, room, reading->stream->calendar->stream, id);
	if (error != 0)
		return error;

	/* Succeeded: the key is made. */
	return 0;
}

/*
 * Puts an item into the page, in place of an earlier one of the same id.  The
 * page takes value, which is freed on failure; series is copied.
 */
static int
page_add(
	struct gc_reading *reading,
	const char *id,
	void *value,
	size_t length,
	int gone,
	const char *series)
{
	struct ol_page *page;
	struct ol_item *items;
	char **names;
	char *series_copy;
	char *id_copy;
	size_t room;
	size_t at;
	int found;

	/* The series it belongs to. */
	series_copy = NULL;
	if (series != NULL) {
		series_copy = strdup(series);
		if (series_copy == NULL) {
			free(value);
			return ENOMEM;
		}
	}

	/* An earlier element of the same id gives way. */
	page = reading->page;
	found = page_find(reading, id, &at);
	if (found) {
		free(page->items[at].value);
		free(reading->series[at]);
		page->items[at].value = value;
		page->items[at].length = length;
		page->items[at].gone = gone;
		reading->series[at] = series_copy;
		return 0;
	}

	/* Makes room for it. */
	if (page->count == reading->room) {
		room = reading->room * 2U + 64U;
		items = realloc(page->items, room * sizeof(*items));
		if (items != NULL)
			page->items = items;
		names = realloc(reading->series, room * sizeof(*names));
		if (names != NULL)
			reading->series = names;
		if (items == NULL || names == NULL) {
			free(value);
			free(series_copy);
			return ENOMEM;
		}
		reading->room = room;
	}
	id_copy = strdup(id);
	if (id_copy == NULL) {
		free(value);
		free(series_copy);
		return ENOMEM;
	}

	/* The new one. */
	page->items[page->count].id = id_copy;
	page->items[page->count].value = value;
	page->items[page->count].length = length;
	page->items[page->count].gone = gone;
	reading->series[page->count] = series_copy;
	page->count++;

	/* Succeeded: the page holds it. */
	return 0;
}

/* Finds an item of the page by its id; 1 and *at, or 0. */
static int
page_find(
	const struct gc_reading *reading,
	const char *id,
	size_t *at)
{
	size_t index;
	int differ;

	/* A page has a few hundred items. */
	for (index = 0; index < reading->page->count; index++) {
		differ = strcmp(reading->page->items[index].id, id);
		if (differ == 0) {
			*at = index;
			return 1;
		}
	}

	/* Succeeded: it is not there. */
	return 0;
}

/* Releases what was kept while a page was built. */
static void
reading_clear(
	struct gc_reading *reading)
{
	size_t at;

	/* The series of the page's items and the keys of what is gone. */
	for (at = 0; reading->series != NULL && at < reading->page->count; at++)
		free(reading->series[at]);
	free(reading->series);
	for (at = 0; at < reading->removed_count; at++)
		free(reading->removed[at]);
	free(reading->removed);
	reading->series = NULL;
	reading->removed = NULL;
	reading->removed_count = 0U;
	reading->room = 0U;
}

/* Releases what a page holds. */
static void
page_clear(
	struct ol_page *page)
{
	size_t at;

	/* Each item, then the list and the marks. */
	for (at = 0; at < page->count; at++) {
		free(page->items[at].id);
		free(page->items[at].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	memset(page, 0, sizeof(*page));
}

/* Gives an outcome; error is errno for OL_FAILED, which the daemon reads. */
static void
outcome_end(
	struct ol_outcome *outcome,
	unsigned kind,
	int error)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	outcome->word[0] = '\0';
	if (kind == OL_FAILED)
		errno = error;
}
