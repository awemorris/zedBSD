/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The events of one calendar kept by a CalDAV service, page by page.
 *
 * A calendar holds objects, each the whole text of an iCalendar file.  Where
 * the service has sync-collection (RFC 6578) the addresses and versions of the
 * objects changed since a token are asked for; where it has not, the addresses
 * and versions of all of them are listed and compared with the table, when the
 * collection's getctag changed.  The objects of a page are then read with one
 * calendar-multiget.
 *
 * The list of what changed is made once for a reading and held in memory,
 * ordered by address; a page takes the next addresses after the one the mark
 * names, so a reading that stopped is taken up where it was, and after the
 * daemon started again the list is made anew from the mark's first token.  The
 * token written at the end is the one of the first list: what changed while the
 * pages were read is then read again, never missed.
 *
 * The marks: "S;<token>" and "C;<ctag>" for a calendar that is whole,
 * "P;<first token>;<token>;<address>" and "Q;<ctag>;<address>" half way.
 */

#include "userland/desktop/calendarsync/caldav-internal.h"

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendarsync/caldav-item.h"
#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/link.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The version of the scope's text. */
#define CD_SCOPE_VERSION	"v1"

/* The objects of one page, and those of a smaller request after one too large. */
#define CD_PAGE_SIZE		50U
#define CD_PART_SIZE		10U

/*
 * The most bytes of records one page puts into the table, under what one
 * commit of the table takes; the objects past it go to the next page.
 */
#define CD_PAGE_BYTES		(12U * 1024U * 1024U)

/* The most objects one list holds. */
#ifndef CD_ENTRIES_MAX
#define CD_ENTRIES_MAX		50000U
#endif

/* The most parts of one truncated sync-collection answer. */
#define CD_SYNC_ROUNDS		100U

/*
 * The most objects of one page left out because their answer alone was too
 * large; past it the answers are failing, not the objects.
 */
#define CD_OVERSIZED_MAX	3U

/* One object of the list: its address as the service writes it. */
struct cd_entry {
	char *path;
	char *etag;		/* NULL: not told */
	int gone;
	size_t arrival;		/* the later of two words of one address wins */
};

/* The list of one reading of one calendar, kept until its pages are done. */
struct cd_seen {
	struct cd_entry *entries;
	size_t count;
	size_t room;
	size_t arrivals;
	int crowded;		/* more objects than a list holds */
	unsigned oversized;	/* objects of this page left out as too large */
	char *start;		/* the token or ctag the list was made from */
	char *token;		/* the token or ctag it leads to */
	struct cd_home home;
};

/* A mark as read: its kind and its decoded fields. */
struct cd_mark {
	char kind;		/* 'S', 'P', 'C', 'Q'; 0: no mark */
	char *fields[3];
};

static void cd_seen_drop(struct cs_stream *stream);
static void cd_seen_make(struct cs_stream *stream, int whole, const char *start, struct ol_outcome *outcome);
static void cd_list_sync(struct cs_stream *stream, struct cd_seen *seen, const char *url, const char *token, struct ol_outcome *outcome);
static void cd_list_all(struct cs_stream *stream, struct cd_seen *seen, const char *url, struct ol_outcome *outcome);
static int cd_list_compare(struct cs_stream *stream, struct cd_seen *seen);
static int cd_list_gone(struct cs_stream *stream, struct cd_seen *seen, const char *const *segments, size_t count);
static int cd_list_changed(struct cs_stream *stream, struct cd_seen *seen);
static int cd_entries_take(struct cd_seen *seen, const struct cs_xml *xml, const char *url, int *truncated);
static int cd_response_take(struct cd_seen *seen, const struct cs_xml *xml, size_t response, const char *url, const char *collection, int code);
static int cd_entry_add(struct cd_seen *seen, const char *path, const char *etag, int gone);
static void cd_entries_order(struct cd_seen *seen);
static void cd_page_fill(struct cs_stream *stream, struct cd_seen *seen, size_t first, size_t count, struct ol_page *page, size_t *taken, struct ol_outcome *outcome);
static void cd_objects_read(struct cs_stream *stream, struct cd_seen *seen, const char *url, struct cd_entry *const *wanted, size_t count, size_t size, struct ol_item **slots, struct ol_outcome *outcome);
static void cd_part_read(struct cs_stream *stream, struct cd_seen *seen, const char *url, struct cd_entry *const *wanted, size_t count, struct ol_item **slots, struct ol_outcome *outcome);
static int cd_multiget_body(struct cd_entry *const *wanted, size_t count, char **body);
static int cd_answer_take(struct cs_stream *stream, struct cd_seen *seen, const struct cs_xml *xml, const char *url, struct cd_entry *const *wanted, size_t count, struct ol_item **slots);
static int cd_object_take(struct cs_stream *stream, struct cd_seen *seen, const struct cs_xml *xml, size_t response, const struct cd_entry *entry, struct ol_item *slot);
static int cd_slot_gone(struct cs_stream *stream, const struct cd_entry *entry, struct ol_item *slot);
static int cd_slot_id(struct cs_stream *stream, const struct cd_entry *entry, char **id);
static int cd_href_path(const struct cs_xml *xml, size_t response, const char *url, char **path);
static int cd_property_text(const struct cs_xml *xml, size_t response, const char *space, const char *name, char **text);
static const char *cd_segment(const char *path);
static int cd_name(const char *path, char **name);
static int cd_path_compare(const char *left, const char *right);
static int cd_path_byte(const char **at);
static int cd_hex_digit(char digit);
static int cd_entry_compare(const void *left, const void *right);
static int cd_segment_compare(const void *left, const void *right);
static int cd_mark_read(const char *text, struct cd_mark *mark);
static void cd_mark_clear(struct cd_mark *mark);
static int cd_mark_write(char **text, char kind, const char *first, const char *second, const char *third);
static int cd_decode(const char *text, size_t length, char **decoded);
static void cd_page_clear(struct ol_page *page);
static void cd_read_end(struct ol_outcome *outcome, unsigned kind, int error);

/*
 * Gives the text that names what a calendar is read for: all of it, so the
 * same at any time, and no days.
 */
int
cd_scope(
	const struct ce_calendar *calendar,
	int64_t now,
	char *text,
	size_t room,
	char from[9],
	char to[9])
{
	int written;

	(void)calendar;
	(void)now;

	/* Every object is held, whatever its days. */
	from[0] = '\0';
	to[0] = '\0';
	written = snprintf(text, room, "%s", CD_SCOPE_VERSION);
	if (written < 0 || (size_t)written >= room)
		return EMSGSIZE;

	/* Succeeded: the text. */
	return 0;
}

/*
 * Gives the address of a calendar's collection: its path at the host of the
 * calendar home.
 */
int
cd_collection(
	const struct cd_home *home,
	const char *calendar_id,
	char **url)
{
	int error;

	/* The id is a path from the root of the home's host. */
	error = cd_resolve(home->url, calendar_id, url);

	/* Succeeded or why there is no address. */
	return error;
}

/*
 * Fetches one page of a calendar's events (ol_page_fn).
 *
 * The context is the struct cs_stream of the calendar.  The caller releases
 * the page's items and marks.  A page that fails gives nothing.
 */
void
cd_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct cs_stream *stream;
	const struct ce_calendar *calendar;
	struct cd_seen *seen;
	struct cd_mark read;
	const char *start;
	const char *after;
	const char *token;
	size_t first;
	size_t count;
	size_t taken;
	int synced;
	int same;
	int untold;
	int order;
	int again;
	int error;

	/* Nothing is given until the page is whole. */
	memset(page, 0, sizeof(*page));
	stream = context;
	calendar = stream->calendar;
	synced = calendar->etag == NULL;

	/* A mark that cannot be read, or of the other kind of list, starts over. */
	memset(&read, 0, sizeof(read));
	if (mark != NULL) {
		error = cd_mark_read(mark, &read);
		if (error == ENOMEM) {
			cd_read_end(outcome, OL_FAILED, error);
			return;
		}
		if (error != 0 ||
		    (synced && (read.kind == 'C' || read.kind == 'Q')) ||
		    (!synced && (read.kind == 'S' || read.kind == 'P'))) {
			cd_mark_clear(&read);
			cd_read_end(outcome, OL_MARK_GONE, 0);
			return;
		}
	}

	/* A collection whose tag did not move has nothing to ask for. */
	if (read.kind == 'C' && !whole) {
		same = strcmp(read.fields[0], calendar->etag);
		untold = strcmp(calendar->etag, "-");
		if (same == 0 && untold != 0) {
			cd_mark_clear(&read);
			page->done = strdup(mark);
			if (page->done == NULL) {
				cd_read_end(outcome, OL_FAILED, ENOMEM);
				return;
			}
			cd_read_end(outcome, OL_DONE, 0);
			return;
		}
	}

	/* What the list starts from, and where in it this page begins. */
	start = "";
	after = NULL;
	if (read.kind == 'S' || read.kind == 'P')
		start = read.fields[0];
	if (!synced)
		start = calendar->etag;
	if (read.kind == 'Q')
		start = read.fields[0];
	if (read.kind == 'P')
		after = read.fields[2];
	if (read.kind == 'Q')
		after = read.fields[1];

	/* The list held, or made again for a new reading and after a restart. */
	seen = stream->seen;
	again = 1;
	if (seen != NULL && after != NULL) {
		same = strcmp(seen->start, start);
		again = same != 0;
	}
	if (again) {
		cd_seen_drop(stream);
		cd_seen_make(stream, whole, start, outcome);
		if (outcome->kind != OL_DONE)
			goto out;
		seen = stream->seen;
	}

	/* The next addresses after the last one of the page before. */
	first = 0U;
	if (after != NULL) {
		while (first < seen->count) {
			order = cd_path_compare(seen->entries[first].path, after);
			if (order > 0)
				break;
			first++;
		}
	}
	count = seen->count - first;
	if (count > CD_PAGE_SIZE)
		count = CD_PAGE_SIZE;
	cd_page_fill(stream, seen, first, count, page, &taken, outcome);
	if (outcome->kind != OL_DONE)
		goto out;

	/* More pages keep the first list's token; the last one gives it. */
	token = seen->token;
	if (read.kind == 'P')
		token = read.fields[1];
	if (read.kind == 'Q')
		token = read.fields[0];
	if (first + taken < seen->count) {
		if (synced)
			error = cd_mark_write(&page->next, 'P', start, token, seen->entries[first + taken - 1U].path);
		else
			error = cd_mark_write(&page->next, 'Q', token, seen->entries[first + taken - 1U].path, NULL);
	} else {
		if (synced)
			error = cd_mark_write(&page->done, 'S', token, NULL, NULL);
		else
			error = cd_mark_write(&page->done, 'C', token, NULL, NULL);
	}
	if (error != 0) {
		cd_read_end(outcome, OL_FAILED, error);
		goto out;
	}
	if (seen->crowded)
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "crowded");

out:
	cd_mark_clear(&read);

	/* A page that failed gives nothing, so it is asked for again. */
	if (outcome->kind != OL_DONE)
		cd_page_clear(page);
}

/*
 * Releases the list one reading of a calendar held.
 */
void
cd_page_end(
	struct cs_stream *stream)
{
	/* The list and what it was made with. */
	cd_seen_drop(stream);
}

/* Releases the list of a stream. */
static void
cd_seen_drop(
	struct cs_stream *stream)
{
	struct cd_seen *seen;
	size_t at;

	/* A reading without a list held nothing. */
	seen = stream->seen;
	if (seen == NULL)
		return;
	for (at = 0; at < seen->count; at++) {
		free(seen->entries[at].path);
		free(seen->entries[at].etag);
	}
	free(seen->entries);
	free(seen->start);
	free(seen->token);
	cd_home_clear(&seen->home);
	free(seen);
	stream->seen = NULL;
}

/* Makes the list of what changed since start; whole: of everything. */
static void
cd_seen_make(
	struct cs_stream *stream,
	int whole,
	const char *start,
	struct ol_outcome *outcome)
{
	struct cd_seen *seen;
	struct ol_db *db;
	char *url;
	int64_t at;
	int synced;
	int error;

	/* Where the account's calendars are. */
	seen = calloc(1U, sizeof(*seen));
	if (seen == NULL) {
		cd_read_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	stream->seen = seen;
	db = ol_worker_db(stream->worker);
	error = cd_home_read(db, &seen->home, &at);
	if (error == ENOMEM) {
		cd_read_end(outcome, OL_FAILED, error);
		return;
	}

	/* Without it the list of calendars is read again, which finds it. */
	if (error != 0) {
		cd_read_end(outcome, OL_MISSING, 0);
		return;
	}

	/* The collection and what the list starts from. */
	url = NULL;
	seen->start = strdup(start);
	if (seen->start == NULL) {
		cd_read_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	error = cd_collection(&seen->home, stream->calendar->id, &url);
	if (error == ENOMEM) {
		cd_read_end(outcome, OL_FAILED, error);
		return;
	}
	if (error != 0) {
		cd_read_end(outcome, OL_BROKEN, 0);
		return;
	}

	/* By sync-collection, or all of the collection. */
	synced = stream->calendar->etag == NULL;
	if (synced)
		cd_list_sync(stream, seen, url, start, outcome);
	else
		cd_list_all(stream, seen, url, outcome);
	free(url);
	if (outcome->kind != OL_DONE)
		return;

	/* Without sync-collection only what differs from the table is taken. */
	if (!synced) {
		if (!whole) {
			error = cd_list_compare(stream, seen);
			if (error != 0) {
				cd_read_end(outcome, OL_FAILED, error);
				return;
			}
		}
		seen->token = strdup(stream->calendar->etag);
		if (seen->token == NULL) {
			cd_read_end(outcome, OL_FAILED, ENOMEM);
			return;
		}
	}

	/* Succeeded: the list stands in the order of its addresses. */
	cd_entries_order(seen);
}

/*
 * Asks sync-collection for what changed since a token ("" for all), again with
 * the token it gives while the answer is truncated.
 */
static void
cd_list_sync(
	struct cs_stream *stream,
	struct cd_seen *seen,
	const char *url,
	const char *token,
	struct ol_outcome *outcome)
{
	static const char head[] =
		"<?xml version=\"1.0\" encoding=\"utf-8\"?><D:sync-collection xmlns:D=\"DAV:\"><D:sync-token>";
	static const char tail[] =
		"</D:sync-token><D:sync-level>1</D:sync-level><D:prop><D:getetag/></D:prop></D:sync-collection>";
	struct cs_xml *xml;
	char *current;
	char *escaped;
	char *body;
	char *asked;
	size_t length;
	size_t round;
	size_t root;
	size_t element;
	int truncated;
	int error;

	/* Each part of the answer, from the token of the part before. */
	current = strdup(token);
	if (current == NULL) {
		cd_read_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	for (round = 0U; round < CD_SYNC_ROUNDS; round++) {
		escaped = NULL;
		error = cs_xml_escape(current, &escaped);
		if (error != 0) {
			cd_read_end(outcome, error == ENOMEM ? OL_FAILED : OL_MARK_GONE, error);
			break;
		}
		length = sizeof(head) + sizeof(tail) + strlen(escaped);
		body = malloc(length);
		asked = strdup(url);
		if (body == NULL || asked == NULL) {
			free(escaped);
			free(body);
			free(asked);
			cd_read_end(outcome, OL_FAILED, ENOMEM);
			break;
		}
		(void)snprintf(body, length, "%s%s%s", head, escaped, tail);
		free(escaped);
		xml = NULL;
		cd_ask(stream->worker, "REPORT", &asked, "0", body, &xml, outcome);
		free(body);
		if (outcome->kind != OL_DONE) {
			free(asked);
			break;
		}

		/* The entries, and the token the next question starts from. */
		truncated = 0;
		error = cd_entries_take(seen, xml, asked, &truncated);
		free(asked);
		root = cs_xml_next(xml, 0U, NULL, NULL, 0U);
		element = cs_xml_next(xml, root, CD_DAV, "sync-token", 0U);
		free(current);
		current = NULL;
		if (error == 0 && element != 0U) {
			current = strdup(cs_xml_text(xml, element));
			if (current == NULL)
				error = ENOMEM;
		}
		cs_xml_free(xml);
		if (error == ENOMEM) {
			cd_read_end(outcome, OL_FAILED, error);
			break;
		}
		if (error != 0 || current == NULL || current[0] == '\0') {
			cd_read_end(outcome, OL_BROKEN, 0);
			break;
		}
		if (!truncated) {
			seen->token = current;
			return;
		}
	}
	if (outcome->kind == OL_DONE)
		cd_read_end(outcome, OL_BROKEN, 0);
	free(current);
}

/* Lists every object of a collection with its version. */
static void
cd_list_all(
	struct cs_stream *stream,
	struct cd_seen *seen,
	const char *url,
	struct ol_outcome *outcome)
{
	static const char body[] =
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<D:propfind xmlns:D=\"DAV:\"><D:prop><D:getetag/></D:prop></D:propfind>";
	struct cs_xml *xml;
	char *asked;
	int truncated;
	int error;

	/* One request of depth 1. */
	asked = strdup(url);
	if (asked == NULL) {
		cd_read_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	xml = NULL;
	cd_ask(stream->worker, "PROPFIND", &asked, "1", body, &xml, outcome);
	if (outcome->kind != OL_DONE) {
		free(asked);
		return;
	}
	truncated = 0;
	error = cd_entries_take(seen, xml, asked, &truncated);
	cs_xml_free(xml);
	free(asked);
	if (error == ENOMEM) {
		cd_read_end(outcome, OL_FAILED, error);
		return;
	}
	if (error != 0 || truncated)
		cd_read_end(outcome, OL_BROKEN, 0);
}

/*
 * Keeps of a whole list only the objects whose version the table does not
 * have, and adds as gone those the table has and the list has not.  Nothing is
 * taken as gone when the list was cut.
 */
static int
cd_list_compare(
	struct cs_stream *stream,
	struct cd_seen *seen)
{
	const char **segments;
	size_t count;
	size_t at;
	int error;

	/* The names the service listed, ordered for looking up. */
	count = seen->count;
	segments = malloc((count + 1U) * sizeof(*segments));
	if (segments == NULL)
		return ENOMEM;
	for (at = 0; at < count; at++)
		segments[at] = cd_segment(seen->entries[at].path);
	qsort(segments, count, sizeof(*segments), cd_segment_compare);

	/* Those that went first, while the names are all held; then the unchanged are dropped. */
	error = 0;
	if (!seen->crowded)
		error = cd_list_gone(stream, seen, segments, count);
	free(segments);
	if (error == 0)
		error = cd_list_changed(stream, seen);

	/* Succeeded or why not. */
	return error;
}

/* Adds as gone every object of the table that no listed name stands for. */
static int
cd_list_gone(
	struct cs_stream *stream,
	struct cd_seen *seen,
	const char *const *segments,
	size_t count)
{
	struct ol_db *db;
	struct ce_item *item;
	char prefix[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	const char *previous;
	const char *id;
	const char *found;
	void *value;
	char *path;
	size_t length;
	size_t room;
	int gone;
	int error;

	/* Walks the calendar's items; segments is ordered and names no longer move. */
	db = ol_worker_db(stream->worker);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream->calendar->stream);
	previous = NULL;
	for (;;) {
		error = ol_db_next(db, prefix, previous, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(after, sizeof(after), "%s", key);
		previous = after;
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
		if (error != 0)
			continue;

		/* An item the list still names stays. */
		id = item->event->id;
		if (id == NULL || id[0] == '\0') {
			ce_item_free(item);
			continue;
		}
		found = bsearch(&id, segments, count, sizeof(*segments), cd_segment_compare);
		if (found != NULL) {
			ce_item_free(item);
			continue;
		}

		/* Its address is its name in the collection. */
		room = strlen(stream->calendar->id) + strlen(id) + 2U;
		path = malloc(room);
		if (path == NULL) {
			ce_item_free(item);
			return ENOMEM;
		}
		(void)snprintf(path, room, "%s%s", stream->calendar->id, id);
		ce_item_free(item);
		error = cd_entry_add(seen, path, NULL, 1);
		free(path);
		if (error != 0)
			return error;
	}

	/* Succeeded: those that went are listed. */
	return 0;
}

/* Drops the listed objects whose version the table has already. */
static int
cd_list_changed(
	struct cs_stream *stream,
	struct cd_seen *seen)
{
	struct ol_db *db;
	struct ce_item *item;
	struct cd_entry *entry;
	const char *etag;
	char key[OL_DB_KEY_MAX + 1U];
	char id[CE_ITEM_ID_ROOM];
	char *name;
	void *value;
	size_t length;
	size_t kept;
	size_t at;
	int gone;
	int same;
	int differs;
	int error;

	/* Each listed object against the table's item of its name. */
	db = ol_worker_db(stream->worker);
	kept = 0U;
	for (at = 0; at < seen->count; at++) {
		entry = &seen->entries[at];
		same = 0;
		item = NULL;
		value = NULL;
		name = NULL;
		error = cd_name(entry->path, &name);
		if (error == ENOMEM)
			return ENOMEM;
		error = ce_item_id(name, id);
		free(name);
		if (error == 0)
			error = ol_key(key, sizeof(key), stream->calendar->stream, id);
		if (error == 0)
			error = ol_item_get(db, key, &value, &length, &gone);
		if (error == 0)
			error = ce_item_read(value, length, &item);
		free(value);
		if (error == ENOMEM)
			return ENOMEM;
		if (error == 0 && entry->etag != NULL) {
			etag = item->event->etag;
			if (etag != NULL) {
				differs = strcmp(etag, entry->etag);
				same = differs == 0;
			}
		}
		ce_item_free(item);

		/* The ones to read move down. */
		if (same) {
			free(entry->path);
			free(entry->etag);
			continue;
		}
		seen->entries[kept] = *entry;
		kept++;
	}
	seen->count = kept;

	/* Succeeded: only what changed is left. */
	return 0;
}

/*
 * Adds the objects of a multistatus; *truncated is set when the service says
 * there is more (507 for the collection itself).
 */
static int
cd_entries_take(
	struct cd_seen *seen,
	const struct cs_xml *xml,
	const char *url,
	int *truncated)
{
	const char *text;
	const char *start;
	char *collection;
	size_t root;
	size_t response;
	size_t status;
	size_t length;
	int code;
	int error;

	/* The collection's own path, which is not one of its objects. */
	start = strchr(url + 8, '/');
	if (start == NULL)
		start = "/";
	collection = strdup(start);
	if (collection == NULL)
		return ENOMEM;
	length = strlen(collection);
	if (length > 1U && collection[length - 1U] == '/')
		collection[length - 1U] = '\0';

	/* Each response of the answer. */
	error = 0;
	root = cs_xml_next(xml, 0U, NULL, NULL, 0U);
	response = 0U;
	for (;;) {
		response = cs_xml_next(xml, root, CD_DAV, "response", response);
		if (response == 0U)
			break;
		code = 200;
		status = cs_xml_next(xml, response, CD_DAV, "status", 0U);
		if (status != 0U) {
			text = cs_xml_text(xml, status);
			code = cd_status(text);
		}
		if (code == 507) {
			*truncated = 1;
			continue;
		}
		error = cd_response_take(seen, xml, response, url, collection, code);
		if (error != 0)
			break;
	}
	free(collection);

	/* Succeeded or why not: the answer is in the list. */
	return error;
}

/* Adds the object one response of a list names, when it is one. */
static int
cd_response_take(
	struct cd_seen *seen,
	const struct cs_xml *xml,
	size_t response,
	const char *url,
	const char *collection,
	int code)
{
	char *path;
	char *etag;
	size_t length;
	int order;
	int error;

	/* A response without an address says nothing. */
	path = NULL;
	error = cd_href_path(xml, response, url, &path);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* The collection itself and collections in it are no objects. */
	length = strlen(path);
	order = cd_path_compare(path, collection);
	if (path[length - 1U] == '/' || order == 0) {
		free(path);
		return 0;
	}

	/* Its version, unless it went. */
	etag = NULL;
	if (code != 404) {
		error = cd_property_text(xml, response, CD_DAV, "getetag", &etag);
		if (error == ENOMEM) {
			free(path);
			return ENOMEM;
		}
	}
	error = cd_entry_add(seen, path, etag, code == 404);
	free(path);
	free(etag);

	/* Succeeded or why not: it is listed. */
	return error;
}

/* Adds one object to the list, unless it is full. */
static int
cd_entry_add(
	struct cd_seen *seen,
	const char *path,
	const char *etag,
	int gone)
{
	struct cd_entry *entries;
	struct cd_entry *entry;
	size_t room;

	/* A list at its limit leaves the rest out and says so. */
	if (seen->count >= CD_ENTRIES_MAX) {
		seen->crowded = 1;
		return 0;
	}
	if (seen->count == seen->room) {
		room = seen->room * 2U + 64U;
		entries = realloc(seen->entries, room * sizeof(*entries));
		if (entries == NULL)
			return ENOMEM;
		seen->entries = entries;
		seen->room = room;
	}

	/* Copies of its address and version. */
	entry = &seen->entries[seen->count];
	memset(entry, 0, sizeof(*entry));
	entry->path = strdup(path);
	if (entry->path == NULL)
		return ENOMEM;
	if (etag != NULL) {
		entry->etag = strdup(etag);
		if (entry->etag == NULL) {
			free(entry->path);
			return ENOMEM;
		}
	}
	entry->gone = gone;
	entry->arrival = seen->arrivals;
	seen->arrivals++;
	seen->count++;

	/* Succeeded: it is listed. */
	return 0;
}

/* Orders the list by address and keeps the last word of each. */
static void
cd_entries_order(
	struct cd_seen *seen)
{
	size_t at;
	size_t kept;
	int same;

	/* By the bytes of the addresses, the later word of one behind. */
	if (seen->count == 0U)
		return;
	qsort(seen->entries, seen->count, sizeof(*seen->entries), cd_entry_compare);

	/* One entry an address. */
	kept = 0U;
	for (at = 0; at < seen->count; at++) {
		if (at + 1U < seen->count) {
			same = cd_path_compare(seen->entries[at].path, seen->entries[at + 1U].path);
			if (same == 0) {
				free(seen->entries[at].path);
				free(seen->entries[at].etag);
				continue;
			}
		}
		seen->entries[kept] = seen->entries[at];
		kept++;
	}
	seen->count = kept;
}

/*
 * Puts the items of the entries first to first + count into the page; *taken
 * is how many of them it holds, fewer when their records are too large for
 * one commit.
 */
static void
cd_page_fill(
	struct cs_stream *stream,
	struct cd_seen *seen,
	size_t first,
	size_t count,
	struct ol_page *page,
	size_t *taken,
	struct ol_outcome *outcome)
{
	struct cd_entry *wanted[CD_PAGE_SIZE];
	struct ol_item *slots[CD_PAGE_SIZE];
	char *url;
	size_t wanted_count;
	size_t at;
	size_t kept;
	size_t bytes;
	int error;

	/* One slot an entry, in the list's order. */
	seen->oversized = 0U;
	cd_read_end(outcome, OL_DONE, 0);
	*taken = count;
	if (count == 0U)
		return;
	page->items = calloc(count, sizeof(*page->items));
	if (page->items == NULL) {
		cd_read_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	page->count = count;

	/* Those gone are said at once; the others are read together. */
	wanted_count = 0U;
	for (at = 0; at < count; at++) {
		if (seen->entries[first + at].gone) {
			error = cd_slot_gone(stream, &seen->entries[first + at], &page->items[at]);
			if (error != 0) {
				cd_read_end(outcome, OL_FAILED, error);
				return;
			}
			continue;
		}
		wanted[wanted_count] = &seen->entries[first + at];
		slots[wanted_count] = &page->items[at];
		wanted_count++;
	}
	if (wanted_count != 0U) {
		url = NULL;
		error = cd_collection(&seen->home, stream->calendar->id, &url);
		if (error != 0) {
			cd_read_end(outcome, error == ENOMEM ? OL_FAILED : OL_BROKEN, error);
			return;
		}
		cd_objects_read(stream, seen, url, wanted, wanted_count, CD_PAGE_SIZE, slots, outcome);
		free(url);
		if (outcome->kind != OL_DONE)
			return;
	}

	/* What one commit takes; at least one, so the reading always moves on. */
	bytes = 0U;
	for (at = 0; at < count; at++) {
		if (at != 0U && bytes + page->items[at].length > CD_PAGE_BYTES)
			break;
		bytes += page->items[at].length;
	}
	*taken = at;
	for (; at < count; at++) {
		free(page->items[at].id);
		free(page->items[at].value);
		memset(&page->items[at], 0, sizeof(page->items[at]));
	}

	/* Only the slots that were filled are given; the others were left out. */
	kept = 0U;
	for (at = 0; at < *taken; at++) {
		if (page->items[at].id == NULL) {
			page->skipped++;
			continue;
		}
		page->items[kept] = page->items[at];
		kept++;
	}
	page->count = kept;
}

/*
 * Reads objects in requests of at most size; an answer too large to take is
 * asked for again in smaller ones, down to one object, which is left out.
 */
static void
cd_objects_read(
	struct cs_stream *stream,
	struct cd_seen *seen,
	const char *url,
	struct cd_entry *const *wanted,
	size_t count,
	size_t size,
	struct ol_item **slots,
	struct ol_outcome *outcome)
{
	size_t first;
	size_t part;
	int large;

	/* Each part of at most size. */
	for (first = 0U; first < count; first += part) {
		part = count - first;
		if (part > size)
			part = size;
		cd_part_read(stream, seen, url, wanted + first, part, slots + first, outcome);
		large = outcome->kind == OL_BROKEN && outcome->status >= 200 && outcome->status <= 299 &&
			outcome->word[0] == '\0';
		if (large && part > CD_PART_SIZE) {
			cd_objects_read(stream, seen, url, wanted + first, part, CD_PART_SIZE, slots + first, outcome);
		} else if (large && part > 1U) {
			cd_objects_read(stream, seen, url, wanted + first, part, 1U, slots + first, outcome);
		} else if (large) {
			/* A single one is asked once more, for a connection cut short, and then left out. */
			cd_part_read(stream, seen, url, wanted + first, part, slots + first, outcome);
			large = outcome->kind == OL_BROKEN && outcome->status >= 200 && outcome->status <= 299 &&
				outcome->word[0] == '\0';
			if (large && seen->oversized < CD_OVERSIZED_MAX) {
				seen->oversized++;
				cd_read_end(outcome, OL_DONE, 0);
			}
		}
		if (outcome->kind != OL_DONE)
			return;
	}
}

/* Reads objects with one calendar-multiget and fills their slots. */
static void
cd_part_read(
	struct cs_stream *stream,
	struct cd_seen *seen,
	const char *url,
	struct cd_entry *const *wanted,
	size_t count,
	struct ol_item **slots,
	struct ol_outcome *outcome)
{
	struct cs_xml *xml;
	char *body;
	char *asked;
	int error;

	/* The request names each address as the service wrote it. */
	body = NULL;
	error = cd_multiget_body(wanted, count, &body);
	if (error != 0) {
		cd_read_end(outcome, error == ENOMEM ? OL_FAILED : OL_BROKEN, error);
		return;
	}
	asked = strdup(url);
	if (asked == NULL) {
		free(body);
		cd_read_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	xml = NULL;
	cd_ask(stream->worker, "REPORT", &asked, NULL, body, &xml, outcome);
	free(body);
	if (outcome->kind != OL_DONE) {
		free(asked);
		return;
	}

	/* The objects of the answer. */
	error = cd_answer_take(stream, seen, xml, asked, wanted, count, slots);
	cs_xml_free(xml);
	free(asked);
	if (error == ENOMEM)
		cd_read_end(outcome, OL_FAILED, error);
	else if (error != 0)
		cd_read_end(outcome, OL_BROKEN, 0);
	if (outcome->kind == OL_BROKEN)
		(void)snprintf(outcome->word, sizeof(outcome->word), "%s", "xml");
}

/* Makes the body of a calendar-multiget for some addresses. */
static int
cd_multiget_body(
	struct cd_entry *const *wanted,
	size_t count,
	char **body)
{
	static const char head[] =
		"<?xml version=\"1.0\" encoding=\"utf-8\"?>"
		"<C:calendar-multiget xmlns:D=\"DAV:\" xmlns:C=\"urn:ietf:params:xml:ns:caldav\">"
		"<D:prop><D:getetag/><C:calendar-data/></D:prop>";
	static const char tail[] = "</C:calendar-multiget>";
	char *escaped;
	char *made;
	char *grown;
	size_t length;
	size_t need;
	size_t used;
	size_t at;
	int error;

	/* The head. */
	length = sizeof(head) + sizeof(tail) + 64U;
	made = malloc(length);
	if (made == NULL)
		return ENOMEM;
	used = (size_t)snprintf(made, length, "%s", head);

	/* One href an address. */
	for (at = 0; at < count; at++) {
		escaped = NULL;
		error = cs_xml_escape(wanted[at]->path, &escaped);
		if (error != 0) {
			free(made);
			return error;
		}
		need = used + strlen(escaped) + sizeof(tail) + 32U;
		if (need > length) {
			length = need * 2U;
			grown = realloc(made, length);
			if (grown == NULL) {
				free(escaped);
				free(made);
				return ENOMEM;
			}
			made = grown;
		}
		used += (size_t)snprintf(made + used, length - used, "<D:href>%s</D:href>", escaped);
		free(escaped);
	}
	(void)snprintf(made + used, length - used, "%s", tail);

	/* Succeeded: the caller owns the body. */
	*body = made;
	return 0;
}

/*
 * Fills the slots of the wanted objects from the answer of a multiget.  One
 * the answer does not name is gone.  EINVAL: the answer gives an object none
 * of the addresses asked for stands for, so nothing can be believed.
 */
static int
cd_answer_take(
	struct cs_stream *stream,
	struct cd_seen *seen,
	const struct cs_xml *xml,
	const char *url,
	struct cd_entry *const *wanted,
	size_t count,
	struct ol_item **slots)
{
	int answered[CD_PAGE_SIZE];
	char *path;
	size_t root;
	size_t response;
	size_t data;
	size_t at;
	int order;
	int error;

	/* Each response goes into the slot of its address. */
	memset(answered, 0, sizeof(answered));
	root = cs_xml_next(xml, 0U, NULL, NULL, 0U);
	response = 0U;
	for (;;) {
		response = cs_xml_next(xml, root, CD_DAV, "response", response);
		if (response == 0U)
			break;
		path = NULL;
		error = cd_href_path(xml, response, url, &path);
		if (error == ENOMEM)
			return ENOMEM;
		if (error != 0)
			continue;
		for (at = 0; at < count; at++) {
			order = cd_path_compare(wanted[at]->path, path);
			if (order == 0)
				break;
		}
		free(path);
		data = cd_property(xml, response, CD_CALDAV, "calendar-data");
		if (at == count) {
			if (data != 0U)
				return EINVAL;
			continue;
		}
		if (answered[at])
			continue;
		answered[at] = 1;
		error = cd_object_take(stream, seen, xml, response, wanted[at], slots[at]);
		if (error != 0)
			return error;
	}

	/* What the answer left out is not there. */
	for (at = 0; at < count; at++) {
		if (answered[at])
			continue;
		error = cd_slot_gone(stream, wanted[at], slots[at]);
		if (error != 0)
			return error;
	}

	/* Succeeded: every slot is decided. */
	return 0;
}

/* Fills the slot of one object from its response. */
static int
cd_object_take(
	struct cs_stream *stream,
	struct cd_seen *seen,
	const struct cs_xml *xml,
	size_t response,
	const struct cd_entry *entry,
	struct ol_item *slot)
{
	struct cd_self self;
	struct ce_item *item;
	const char *text;
	char *id;
	char *name;
	char *etag;
	char *value;
	size_t status;
	size_t data;
	size_t length;
	int code;
	int error;

	/* An object that went away says so. */
	status = cs_xml_next(xml, response, CD_DAV, "status", 0U);
	if (status != 0U) {
		text = cs_xml_text(xml, status);
		code = cd_status(text);
		if (code == 404) {
			error = cd_slot_gone(stream, entry, slot);
			return error;
		}
	}

	/* Without its text it cannot be read, and is left as it was. */
	data = cd_property(xml, response, CD_CALDAV, "calendar-data");
	if (data == 0U)
		return 0;
	text = cs_xml_text(xml, data);
	etag = NULL;
	error = cd_property_text(xml, response, CD_DAV, "getetag", &etag);
	if (error == ENOMEM)
		return ENOMEM;

	/* The record of the object, named by the last part of its address. */
	self.mails = (const char *const *)seen->home.mails;
	self.count = seen->home.mail_count;
	self.scheduling = seen->home.scheduling;
	item = NULL;
	name = NULL;
	error = cd_name(entry->path, &name);
	if (error == 0)
		error = cd_item_read(text, strlen(text), name, etag, &self, &item);
	free(name);
	free(etag);
	if (error == ENOENT) {
		error = cd_slot_gone(stream, entry, slot);
		return error;
	}
	value = NULL;
	length = 0U;
	if (error == 0)
		error = ce_item_write(item, &value, &length);
	ce_item_free(item);
	if (error == ENOMEM)
		return ENOMEM;
	id = NULL;
	if (error == 0)
		error = cd_slot_id(stream, entry, &id);
	if (error == ENOMEM) {
		free(value);
		return ENOMEM;
	}
	if (error != 0) {
		free(value);
		return 0;
	}
	slot->id = id;
	slot->value = value;
	slot->length = length;

	/* Succeeded: the slot is filled. */
	return 0;
}

/* Fills a slot with an object that is not there any more; a slot left empty is left out. */
static int
cd_slot_gone(
	struct cs_stream *stream,
	const struct cd_entry *entry,
	struct ol_item *slot)
{
	int error;

	/* One whose name cannot be kept was never in the table. */
	error = cd_slot_id(stream, entry, &slot->id);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;
	slot->gone = 1;

	/* Succeeded: the slot says it is gone. */
	return 0;
}

/* Gives the id of an object in the table; EINVAL, EMSGSIZE: it cannot be a key. */
static int
cd_slot_id(
	struct cs_stream *stream,
	const struct cd_entry *entry,
	char **id)
{
	char key[OL_DB_KEY_MAX + 1U];
	char short_id[CE_ITEM_ID_ROOM];
	char *name;
	int error;

	/* The last part of the address, which must fit in a key. */
	*id = NULL;
	name = NULL;
	error = cd_name(entry->path, &name);
	if (error != 0)
		return error;
	error = ce_item_id(name, short_id);
	free(name);
	if (error == 0)
		error = ol_key(key, sizeof(key), stream->calendar->stream, short_id);
	if (error != 0)
		return error;
	*id = strdup(short_id);
	if (*id == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the id. */
	return 0;
}

/* Gives the path of a response's href, as the service writes it. */
static int
cd_href_path(
	const struct cs_xml *xml,
	size_t response,
	const char *url,
	char **path)
{
	const char *text;
	const char *start;
	char *href;
	char *whole;
	size_t element;
	size_t length;
	int error;

	/* The href without the space around it. */
	*path = NULL;
	element = cs_xml_next(xml, response, CD_DAV, "href", 0U);
	if (element == 0U)
		return ENOENT;
	text = cs_xml_text(xml, element);
	while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n')
		text++;
	length = strcspn(text, " \t\r\n");
	href = strndup(text, length);
	if (href == NULL)
		return ENOMEM;

	/* The part after the host of the address it names. */
	whole = NULL;
	error = cd_resolve(url, href, &whole);
	free(href);
	if (error != 0)
		return error;
	start = strchr(whole + 8, '/');
	if (start == NULL) {
		free(whole);
		return ENOENT;
	}
	*path = strdup(start);
	free(whole);
	if (*path == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the path. */
	return 0;
}

/* Gives a property's text as it came; ENOENT: there is none. */
static int
cd_property_text(
	const struct cs_xml *xml,
	size_t response,
	const char *space,
	const char *name,
	char **text)
{
	const char *value;
	size_t element;

	/* The property's own text. */
	*text = NULL;
	element = cd_property(xml, response, space, name);
	if (element == 0U)
		return ENOENT;
	value = cs_xml_text(xml, element);
	if (value[0] == '\0')
		return ENOENT;
	*text = strdup(value);
	if (*text == NULL)
		return ENOMEM;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/* The last part of a path. */
static const char *
cd_segment(
	const char *path)
{
	const char *slash;

	/* After the last slash, or the whole text without one. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return path;

	/* Succeeded: it stands in the path. */
	return slash + 1;
}

/*
 * Gives the last part of a path in one spelling (RFC 3986 6.2.2): an escape of
 * a byte that needs none is undone, and other escapes are written in upper
 * case, so one object keeps one id however the service writes its address.
 */
static int
cd_name(
	const char *path,
	char **name)
{
	static const char digits[] = "0123456789ABCDEF";
	static const char plain[] = "-._~";
	const char *segment;
	const char *found;
	char *made;
	size_t used;
	size_t at;
	size_t length;
	int high;
	int low;
	int byte;
	int unreserved;

	/* The result is never longer than the part. */
	segment = cd_segment(path);
	length = strlen(segment);
	made = malloc(length + 1U);
	if (made == NULL)
		return ENOMEM;
	used = 0U;
	for (at = 0U; at < length; at++) {
		high = -1;
		low = -1;
		if (segment[at] == '%' && at + 2U < length) {
			high = cd_hex_digit(segment[at + 1U]);
			low = cd_hex_digit(segment[at + 2U]);
		}
		if (high < 0 || low < 0) {
			made[used] = segment[at];
			used++;
			continue;
		}

		/* The byte itself where it may stand, else its escape. */
		byte = high * 16 + low;
		found = NULL;
		if (byte != 0)
			found = strchr(plain, byte);
		unreserved = (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
			(byte >= '0' && byte <= '9') || found != NULL;
		if (unreserved) {
			made[used] = (char)byte;
			used++;
		} else {
			made[used] = '%';
			made[used + 1U] = digits[high];
			made[used + 2U] = digits[low];
			used += 3U;
		}
		at += 2U;
	}
	made[used] = '\0';

	/* Succeeded: the caller owns the name. */
	*name = made;
	return 0;
}

/* Compares two addresses by the bytes they stand for, "%XX" undone. */
static int
cd_path_compare(
	const char *left,
	const char *right)
{
	int first;
	int second;

	/* One byte after another. */
	for (;;) {
		if (*left == '\0' || *right == '\0')
			break;
		first = cd_path_byte(&left);
		second = cd_path_byte(&right);
		if (first < second)
			return -1;
		if (first > second)
			return 1;
	}
	if (*left != '\0')
		return 1;
	if (*right != '\0')
		return -1;

	/* Succeeded: they stand for the same bytes. */
	return 0;
}

/* Takes one byte of an address, written as itself or as "%XX". */
static int
cd_path_byte(
	const char **at)
{
	const char *text;
	int high;
	int low;

	/* An escape that is whole. */
	text = *at;
	if (text[0] == '%') {
		high = cd_hex_digit(text[1]);
		low = -1;
		if (high >= 0)
			low = cd_hex_digit(text[2]);
		if (low >= 0) {
			*at = text + 3;
			return high * 16 + low;
		}
	}
	*at = text + 1;

	/* Succeeded: the byte itself. */
	return (unsigned char)text[0];
}

/* The value of a hexadecimal digit, -1 for another character. */
static int
cd_hex_digit(
	char digit)
{
	/* The three runs of digits. */
	if (digit >= '0' && digit <= '9')
		return digit - '0';
	if (digit >= 'a' && digit <= 'f')
		return digit - 'a' + 10;
	if (digit >= 'A' && digit <= 'F')
		return digit - 'A' + 10;

	/* Succeeded: it is none. */
	return -1;
}

/* Orders entries by address, the earlier word first. */
static int
cd_entry_compare(
	const void *left,
	const void *right)
{
	const struct cd_entry *first;
	const struct cd_entry *second;
	int order;

	/* The address, then the order they came in. */
	first = left;
	second = right;
	order = cd_path_compare(first->path, second->path);
	if (order != 0)
		return order;
	if (first->arrival < second->arrival)
		return -1;
	if (first->arrival > second->arrival)
		return 1;

	/* Succeeded: the same entry. */
	return 0;
}

/* Orders names by the bytes they stand for. */
static int
cd_segment_compare(
	const void *left,
	const void *right)
{
	const char *const *first;
	const char *const *second;
	int order;

	/* Each element is a pointer to a name. */
	first = left;
	second = right;
	order = cd_path_compare(*first, *second);

	/* Succeeded: their order. */
	return order;
}

/* Reads a mark; EINVAL when it is not one of ours. */
static int
cd_mark_read(
	const char *text,
	struct cd_mark *mark)
{
	const char *start;
	const char *end;
	size_t wanted;
	size_t at;
	int error;

	/* The kind and how many fields it has. */
	memset(mark, 0, sizeof(*mark));
	if (text[0] == '\0' || text[1] != ';')
		return EINVAL;
	wanted = 0U;
	if (text[0] == 'S' || text[0] == 'C')
		wanted = 1U;
	if (text[0] == 'Q')
		wanted = 2U;
	if (text[0] == 'P')
		wanted = 3U;
	if (wanted == 0U)
		return EINVAL;

	/* Each field, "%XX" undone. */
	start = text + 2;
	for (at = 0; at < wanted; at++) {
		end = strchr(start, ';');
		if ((at + 1U == wanted) != (end == NULL)) {
			cd_mark_clear(mark);
			return EINVAL;
		}
		if (end == NULL)
			end = start + strlen(start);
		error = cd_decode(start, (size_t)(end - start), &mark->fields[at]);
		if (error != 0) {
			cd_mark_clear(mark);
			return error;
		}
		start = end + 1;
	}
	mark->kind = text[0];

	/* Succeeded: the caller releases the fields. */
	return 0;
}

/* Releases the fields of a mark. */
static void
cd_mark_clear(
	struct cd_mark *mark)
{
	/* Each field and then the whole. */
	free(mark->fields[0]);
	free(mark->fields[1]);
	free(mark->fields[2]);
	memset(mark, 0, sizeof(*mark));
}

/* Makes the text of a mark with one to three fields. */
static int
cd_mark_write(
	char **text,
	char kind,
	const char *first,
	const char *second,
	const char *third)
{
	const char *fields[3];
	char *made;
	size_t length;
	size_t used;
	size_t at;
	int error;

	/* Room for every byte written as three. */
	fields[0] = first;
	fields[1] = second;
	fields[2] = third;
	length = 8U;
	for (at = 0; at < 3U; at++) {
		if (fields[at] != NULL)
			length += strlen(fields[at]) * 3U + 1U;
	}
	made = malloc(length);
	if (made == NULL)
		return ENOMEM;
	made[0] = kind;
	used = 1U;
	for (at = 0; at < 3U; at++) {
		if (fields[at] == NULL)
			continue;
		made[used] = ';';
		used++;
		error = ol_link_encode(fields[at], made + used, length - used);
		if (error != 0) {
			free(made);
			return error;
		}
		used += strlen(made + used);
	}
	made[used] = '\0';

	/* Succeeded: the caller owns the text. */
	*text = made;
	return 0;
}

/* Undoes "%XX" in a field of a mark; EINVAL for a broken one. */
static int
cd_decode(
	const char *text,
	size_t length,
	char **decoded)
{
	char *made;
	size_t used;
	size_t at;
	int high;
	int low;

	/* The result is never longer than the field. */
	made = malloc(length + 1U);
	if (made == NULL)
		return ENOMEM;
	used = 0U;
	for (at = 0; at < length; at++) {
		if (text[at] != '%') {
			made[used] = text[at];
			used++;
			continue;
		}
		if (at + 2U >= length) {
			free(made);
			return EINVAL;
		}
		high = cd_hex_digit(text[at + 1U]);
		low = cd_hex_digit(text[at + 2U]);
		if (high < 0 || low < 0 || (high == 0 && low == 0)) {
			free(made);
			return EINVAL;
		}
		made[used] = (char)(high * 16 + low);
		used++;
		at += 2U;
	}
	made[used] = '\0';

	/* Succeeded: the caller owns the text. */
	*decoded = made;
	return 0;
}

/* Releases a page that is not given. */
static void
cd_page_clear(
	struct ol_page *page)
{
	size_t at;

	/* Each item, the list and the marks. */
	for (at = 0; at < page->count; at++) {
		free(page->items[at].id);
		free(page->items[at].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	memset(page, 0, sizeof(*page));
}

/* Gives an outcome that is not a request's own, with errno for a failure here. */
static void
cd_read_end(
	struct ol_outcome *outcome,
	unsigned kind,
	int error)
{
	/* Whatever the last reply held is released. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	outcome->word[0] = '\0';
	if (kind == OL_FAILED)
		errno = error;
}
