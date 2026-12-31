/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * An account's events as they are to be shown (account-read.h).
 *
 * The waiting changes are read first (libonline/pending.h), which takes in
 * what the daemon wrote; the calendars and items are then read from the same
 * state of the table, so that a change and the item it became are never both
 * missed.  Items are put together into series, and each series gets the
 * changes that wait for it.  A view is made anew whenever anything changed.
 * A change that could not be made is listed as well, with the event as the
 * service has it and as the user meant it.
 */

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/overlay.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Room for "i/<stream>/". */
#define READER_PREFIX_ROOM	(CE_STREAM_ROOM + 4U)

/*
 * One account being read by one thread: its table, and the waiting changes
 * the last view was made with, to tell when nothing moved.
 */
struct ca_reader {
	char directory[PATH_MAX];
	char id[33];
	unsigned service;
	char address[321];
	struct ol_db *db;
	struct ol_pending pending;
	int made;
};

/* One item of a calendar, with the key its series is grouped by. */
struct reader_item {
	struct ce_item *item;
	const char *group;	/* the series key, or the item's own; borrowed */
};

/* One waiting change, sorted by the item it is for, then by queue order. */
struct reader_change {
	const char *object;
	size_t at;		/* in the pending changes */
	int used;		/* laid over a series already */
};

/* The view being made and what it is made from. */
struct reader_build {
	struct ca_reader *reader;
	const struct ol_pending *pending;
	struct ca_view *view;
	size_t *rooms;				/* of each calendar's events */
	struct reader_change *changes;		/* sorted */
	const struct ol_change **lay;		/* one key's changes, in queue order */
	const struct reader_item *turns;	/* of the series being added, when its master is not there */
	size_t turn_count;
	size_t refused_room;
};

static int reader_build_view(struct reader_build *build);
static int reader_order(struct reader_build *build);
static int reader_order_compare(const void *a, const void *b);
static int reader_calendars(struct reader_build *build);
static int reader_calendar_read(struct reader_build *build, const char *key, struct ce_calendar *info, int *taken);
static int reader_calendar_compare(const void *a, const void *b);
static int reader_series(struct reader_build *build, size_t calendar);
static int reader_item_read(struct reader_build *build, const char *key, struct ce_item **item);
static int reader_item_compare(const void *a, const void *b);
static int reader_group(struct reader_build *build, size_t calendar, const struct reader_item *run, size_t count);
static int reader_new(struct reader_build *build);
static int reader_calendar_of(const struct ca_view *view, const char *object, size_t *calendar);
static void reader_find(const struct reader_build *build, const char *key, size_t *low, size_t *high);
static int reader_event(struct reader_build *build, size_t calendar, const char *key, struct ce_group *base, const char *etag);
static int reader_add(struct reader_build *build, size_t calendar, const struct ca_event *event);
static int reader_event_compare(const void *a, const void *b);
static int reader_leftover(struct reader_build *build);
static int reader_refused(struct reader_build *build, size_t calendar, const char *key, const struct ce_group *base, const char *etag, size_t low, size_t high);
static int reader_gone(struct reader_build *build, const char *key, struct ce_group **last, int *gone);
static int reader_mine(const struct reader_build *build, const struct ce_group *base, size_t low, size_t high, struct ce_group **mine);
static int reader_refused_add(struct reader_build *build, size_t calendar, const struct ol_change *change, const struct ce_group *base, const char *etag, const struct ce_group *mine, int gone);
static int reader_turn(const struct ce_group *group, const char *name, struct ce_group **turned, const struct ce_event **turn);
static int reader_once(const struct ce_group *theirs, const struct ol_change *change, const char *name, struct ce_group **once);
static unsigned reader_fields(struct mj_value *patch);
static int reader_title(const struct ol_change *change, const struct ca_refused *entry, char **title);
static const char *reader_title_of(const struct ce_group *group, const char *name);
static int reader_refused_compare(const void *a, const void *b);
static void reader_refused_clear(struct ca_refused *entry);

/*
 * Opens an account's table for showing.
 */
int
ca_reader_open(
	const char *directory,
	const struct ol_card *card,
	struct ca_reader **reader)
{
	struct ca_reader *opened;
	char table[PATH_MAX];
	int written;
	int error;

	/* Gives the caller nothing on every failure. */
	if (reader == NULL)
		return EINVAL;
	*reader = NULL;
	if (directory == NULL || card == NULL)
		return EINVAL;

	opened = calloc(1U, sizeof(*opened));
	if (opened == NULL)
		return ENOMEM;

	/* Names the directory and its table. */
	written = snprintf(opened->directory, sizeof(opened->directory), "%s", directory);
	if (written < 0 || (size_t)written >= sizeof(opened->directory)) {
		free(opened);
		return ENAMETOOLONG;
	}
	written = snprintf(table, sizeof(table), "%s/data.db", directory);
	if (written < 0 || (size_t)written >= sizeof(table)) {
		free(opened);
		return ENAMETOOLONG;
	}

	/* A reader's handle never writes the table. */
	error = ol_db_open(table, 0U, &opened->db, NULL);
	if (error != 0) {
		free(opened);
		return error;
	}

	/* Keeps what the card says of the account. */
	(void)snprintf(opened->id, sizeof(opened->id), "%s", card->id);
	opened->service = card->service;
	(void)snprintf(opened->address, sizeof(opened->address), "%s", card->address);

	*reader = opened;

	/* Succeeded: the caller owns the reader. */
	return 0;
}

/*
 * Makes the view of the account, or NULL when nothing changed since the last.
 */
int
ca_reader_read(
	struct ca_reader *reader,
	struct ca_view **view)
{
	struct reader_build build;
	struct ol_pending pending;
	int same;
	int error;

	/* Gives the caller no view on every failure. */
	if (view == NULL)
		return EINVAL;
	*view = NULL;
	if (reader == NULL)
		return EINVAL;

	/* Reads the waiting changes and takes in what the daemon wrote. */
	error = ol_pending_read(reader->db, reader->directory, &pending);
	if (error != 0)
		return error;

	/* The same table and changes make the same view. */
	if (reader->made != 0) {
		same = ol_pending_same(&pending, &reader->pending);
		if (same != 0) {
			ol_pending_clear(&pending);
			return 0;
		}
	}

	/* Makes the view from this state of the table. */
	memset(&build, 0, sizeof(build));
	build.reader = reader;
	build.pending = &pending;
	error = reader_build_view(&build);

	free(build.rooms);
	free(build.changes);
	free(build.lay);
	if (error != 0) {
		ca_view_free(build.view);
		ol_pending_clear(&pending);
		return error;
	}

	/* Remembers what this view was made with. */
	ol_pending_clear(&reader->pending);
	reader->pending = pending;
	reader->made = 1;
	*view = build.view;

	/* Succeeded: the caller owns the view. */
	return 0;
}

/*
 * Tells the key an event has now.
 *
 * An event made by the user has a temporary key until the service has made
 * it; after that the view shows it by the service's key, and one who held the
 * temporary key asks here for the new one.  A key that did not change is
 * copied as it is.
 */
int
ca_reader_key(
	struct ca_reader *reader,
	const char *key,
	char *now,
	size_t room)
{
	char *resolved;
	int written;
	int error;

	/* Gives the caller nothing on every failure. */
	if (now != NULL && room != 0U)
		now[0] = '\0';
	if (reader == NULL || key == NULL || now == NULL || room == 0U)
		return EINVAL;

	/* Takes in what the daemon wrote since the last read. */
	error = ol_db_refresh(reader->db, NULL);
	if (error != 0)
		return error;

	resolved = ol_queue_resolve_object(reader->db, key);
	if (resolved == NULL)
		return ENOMEM;
	written = snprintf(now, room, "%s", resolved);
	free(resolved);
	if (written < 0 || (size_t)written >= room) {
		now[0] = '\0';
		return ERANGE;
	}

	/* Succeeded: now holds the key. */
	return 0;
}

/*
 * Gives a waiting change of the last view made, NULL when none has the number.
 */
const struct ol_change *
ca_reader_change(
	const struct ca_reader *reader,
	uint64_t seq)
{
	size_t at;

	if (reader == NULL || reader->made == 0)
		return NULL;

	for (at = 0U; at < reader->pending.count; at++) {
		if (reader->pending.changes[at].seq == seq)
			return &reader->pending.changes[at];
	}

	/* None of them has it. */
	return NULL;
}

/*
 * Gives the service's own iCalendar of the item of a key, as it is kept: the
 * caller's; NULL when the item has none or is not there.  Returns 0 or an
 * errno value.
 */
int
ca_reader_raw(
	struct ca_reader *reader,
	const char *key,
	char **raw)
{
	struct ce_item *item;
	char *resolved;
	void *value;
	size_t length;
	int gone;
	int error;

	/* Gives the caller nothing on every failure. */
	if (raw == NULL)
		return EINVAL;
	*raw = NULL;
	if (reader == NULL || key == NULL)
		return EINVAL;

	/* The item under the name it has now. */
	error = ol_db_refresh(reader->db, NULL);
	if (error != 0)
		return error;
	resolved = ol_queue_resolve_object(reader->db, key);
	if (resolved == NULL)
		return ENOMEM;
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(reader->db, resolved, &value, &length, &gone);
	free(resolved);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	item = NULL;
	error = ce_item_read(value, length, &item);
	free(value);
	if (error != 0)
		return error;
	*raw = item->raw;
	item->raw = NULL;
	ce_item_free(item);

	/* Succeeded: raw holds what there is. */
	return 0;
}

/*
 * Closes the reader; views it made stay the caller's.
 */
void
ca_reader_close(
	struct ca_reader *reader)
{
	/* Nothing was opened. */
	if (reader == NULL)
		return;

	ol_pending_clear(&reader->pending);
	ol_db_close(reader->db);
	free(reader);
}

/*
 * Releases a view with its calendars and events.
 */
void
ca_view_free(
	struct ca_view *view)
{
	struct ca_calendar *calendar;
	size_t at;
	size_t event;

	/* Nothing was made. */
	if (view == NULL)
		return;

	/* Releases each calendar's events, then the calendar. */
	for (at = 0; at < view->count; at++) {
		calendar = &view->calendars[at];
		for (event = 0; event < calendar->count; event++) {
			free(calendar->events[event].key);
			ce_group_free(calendar->events[event].group);
			free(calendar->events[event].etag);
		}

		free(calendar->events);
		ce_calendar_clear(&calendar->info);
	}

	free(view->calendars);
	for (at = 0; at < view->refused_count; at++)
		reader_refused_clear(&view->refused[at]);
	free(view->refused);
	free(view);
}

/* Makes the view: calendars, their series, then what is only waiting. */
static int
reader_build_view(
	struct reader_build *build)
{
	struct ca_view *view;
	size_t at;
	int error;

	view = calloc(1U, sizeof(*view));
	if (view == NULL)
		return ENOMEM;
	build->view = view;

	(void)snprintf(view->id, sizeof(view->id), "%s", build->reader->id);
	view->service = build->reader->service;
	(void)snprintf(view->address, sizeof(view->address), "%s", build->reader->address);

	error = reader_order(build);
	if (error != 0)
		return error;

	error = reader_calendars(build);
	if (error != 0)
		return error;

	/* Puts each calendar's items together. */
	for (at = 0; at < view->count; at++) {
		error = reader_series(build, at);
		if (error != 0)
			return error;
	}

	/* What waits for no item makes events of its own. */
	error = reader_new(build);
	if (error != 0)
		return error;

	/* What could not be made of an event no calendar shows is listed too. */
	error = reader_leftover(build);
	if (error != 0)
		return error;
	if (view->refused_count > 1U)
		qsort(view->refused, view->refused_count, sizeof(*view->refused), reader_refused_compare);

	/* Events are told by key. */
	for (at = 0; at < view->count; at++) {
		if (view->calendars[at].count > 1U)
			qsort(view->calendars[at].events, view->calendars[at].count, sizeof(struct ca_event), reader_event_compare);
	}

	/* Succeeded: the view is whole. */
	return 0;
}

/* Sorts the waiting changes by the item they are for. */
static int
reader_order(
	struct reader_build *build)
{
	const struct ol_change *change;
	size_t count;
	size_t at;

	count = build->pending->count;
	if (count == 0U)
		return 0;

	build->changes = calloc(count, sizeof(*build->changes));
	if (build->changes == NULL)
		return ENOMEM;
	build->lay = calloc(count, sizeof(*build->lay));
	if (build->lay == NULL)
		return ENOMEM;

	/* Each change keeps its place, so that one item's stay in order. */
	for (at = 0; at < count; at++) {
		change = &build->pending->changes[at];
		build->changes[at].object = "";
		if (change->object != NULL)
			build->changes[at].object = change->object;
		build->changes[at].at = at;
	}
	qsort(build->changes, count, sizeof(*build->changes), reader_order_compare);

	/* Succeeded: the changes can be searched by key. */
	return 0;
}

/* Orders changes by object, then by their place in the queue. */
static int
reader_order_compare(
	const void *a,
	const void *b)
{
	const struct reader_change *left;
	const struct reader_change *right;
	int order;

	left = a;
	right = b;
	order = strcmp(left->object, right->object);
	if (order != 0)
		return order;
	if (left->at < right->at)
		return -1;
	if (left->at > right->at)
		return 1;

	/* The same change. */
	return 0;
}

/* Reads every calendar's record and orders them. */
static int
reader_calendars(
	struct reader_build *build)
{
	struct ca_view *view;
	struct ca_calendar *grown;
	struct ce_calendar info;
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	const char *cursor;
	size_t room;
	size_t wanted;
	int taken;
	int error;

	view = build->view;
	room = 0U;
	cursor = NULL;
	for (;;) {
		error = ol_db_next(build->reader->db, "k/cal/", cursor, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(after, sizeof(after), "%s", key);
		cursor = after;

		error = reader_calendar_read(build, key, &info, &taken);
		if (error != 0)
			return error;
		if (taken == 0)
			continue;

		/* Keeps the calendar. */
		if (view->count == room) {
			wanted = 8U;
			if (room != 0U)
				wanted = room * 2U;

			grown = realloc(view->calendars, wanted * sizeof(*grown));
			if (grown == NULL) {
				ce_calendar_clear(&info);
				return ENOMEM;
			}
			view->calendars = grown;
			room = wanted;
		}
		memset(&view->calendars[view->count], 0, sizeof(view->calendars[view->count]));
		view->calendars[view->count].info = info;
		view->count++;
	}

	if (view->count == 0U)
		return 0;

	qsort(view->calendars, view->count, sizeof(*view->calendars), reader_calendar_compare);
	build->rooms = calloc(view->count, sizeof(*build->rooms));
	if (build->rooms == NULL)
		return ENOMEM;

	/* Succeeded: every readable calendar is in order. */
	return 0;
}

/* Reads one calendar; one that cannot be read is counted and left out. */
static int
reader_calendar_read(
	struct reader_build *build,
	const char *key,
	struct ce_calendar *info,
	int *taken)
{
	void *value;
	size_t length;
	int error;

	*taken = 0;
	value = NULL;
	length = 0U;
	error = ol_db_get(build->reader->db, key, &value, &length);
	if (error == ENOMEM || error == EIO)
		return error;
	if (error != 0) {
		build->view->unreadable++;
		return 0;
	}

	error = ce_calendar_read(value, length, info);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		build->view->unreadable++;
		return 0;
	}

	*taken = 1;

	/* Succeeded: info holds the calendar. */
	return 0;
}

/* The account's main calendar first, then by order and by name. */
static int
reader_calendar_compare(
	const void *a,
	const void *b)
{
	const struct ca_calendar *left;
	const struct ca_calendar *right;
	const char *left_name;
	const char *right_name;
	int order;

	left = a;
	right = b;
	if (left->info.first != right->info.first)
		return right->info.first - left->info.first;
	if (left->info.order < right->info.order)
		return -1;
	if (left->info.order > right->info.order)
		return 1;

	left_name = "";
	if (left->info.name != NULL)
		left_name = left->info.name;
	right_name = "";
	if (right->info.name != NULL)
		right_name = right->info.name;
	order = strcmp(left_name, right_name);
	if (order != 0)
		return order;

	/* Two of one name keep the order of their streams. */
	order = strcmp(left->info.stream, right->info.stream);
	return order;
}

/* Reads a calendar's items and puts each series together. */
static int
reader_series(
	struct reader_build *build,
	size_t calendar)
{
	struct reader_item *items;
	struct reader_item *grown;
	struct ce_item *item;
	char prefix[READER_PREFIX_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	const char *cursor;
	size_t count;
	size_t room;
	size_t wanted;
	size_t start;
	size_t end;
	size_t at;
	int different;
	int error;

	(void)snprintf(prefix, sizeof(prefix), "i/%s/", build->view->calendars[calendar].info.stream);

	/* Collects the items that are there. */
	items = NULL;
	count = 0U;
	room = 0U;
	cursor = NULL;
	for (;;) {
		error = ol_db_next(build->reader->db, prefix, cursor, key, sizeof(key));
		if (error == ENOENT) {
			error = 0;
			break;
		}
		if (error != 0)
			break;
		(void)snprintf(after, sizeof(after), "%s", key);
		cursor = after;

		error = reader_item_read(build, key, &item);
		if (error != 0)
			break;
		if (item == NULL)
			continue;

		if (count == room) {
			wanted = 64U;
			if (room != 0U)
				wanted = room * 2U;

			grown = realloc(items, wanted * sizeof(*grown));
			if (grown == NULL) {
				ce_item_free(item);
				error = ENOMEM;
				break;
			}
			items = grown;
			room = wanted;
		}
		items[count].item = item;
		items[count].group = item->key;
		if (item->series != NULL)
			items[count].group = item->series;
		count++;
	}

	/* Each run of one series key is one event. */
	if (error == 0 && count > 1U)
		qsort(items, count, sizeof(*items), reader_item_compare);
	for (start = 0U; error == 0 && start < count; start = end) {
		for (end = start + 1U; end < count; end++) {
			different = strcmp(items[end].group, items[start].group);
			if (different != 0)
				break;
		}
		error = reader_group(build, calendar, &items[start], end - start);
	}

	for (at = 0; at < count; at++)
		ce_item_free(items[at].item);
	free(items);
	if (error != 0)
		return error;

	/* Succeeded: the calendar has its events. */
	return 0;
}

/* Reads one item; one removed or unreadable gives NULL. */
static int
reader_item_read(
	struct reader_build *build,
	const char *key,
	struct ce_item **item)
{
	struct ce_item *read;
	void *value;
	size_t length;
	int gone;
	int error;

	*item = NULL;
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(build->reader->db, key, &value, &length, &gone);
	if (error == ENOMEM || error == EIO)
		return error;
	if (error != 0) {
		build->view->unreadable++;
		return 0;
	}

	/* What the service removed is kept only for a change that waits. */
	if (gone != 0) {
		free(value);
		return 0;
	}

	read = NULL;
	error = ce_item_read(value, length, &read);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0) {
		build->view->unreadable++;
		return 0;
	}

	read->key = strdup(key);
	if (read->key == NULL) {
		ce_item_free(read);
		return ENOMEM;
	}
	*item = read;

	/* Succeeded: the caller owns the item. */
	return 0;
}

/* Orders items by their series key, then by their own. */
static int
reader_item_compare(
	const void *a,
	const void *b)
{
	const struct reader_item *left;
	const struct reader_item *right;
	int order;

	left = a;
	right = b;
	order = strcmp(left->group, right->group);
	if (order != 0)
		return order;

	order = strcmp(left->item->key, right->item->key);
	return order;
}

/* Puts one series together and adds it, with its waiting changes. */
static int
reader_group(
	struct reader_build *build,
	size_t calendar,
	const struct reader_item *run,
	size_t count)
{
	const struct ce_item **items;
	const struct ce_item *head;
	struct ce_group *group;
	size_t at;
	int error;

	/* Finds the master. */
	head = NULL;
	for (at = 0; at < count && head == NULL; at++) {
		if (run[at].item->kind == CE_ITEM_ONE || run[at].item->kind == CE_ITEM_SERIES)
			head = run[at].item;
	}

	/* Without it a series waits for the next page, or the service removed it and changes wait. */
	if (head == NULL) {
		build->turns = run;
		build->turn_count = count;
		error = reader_event(build, calendar, run[0].group, NULL, NULL);
		build->turns = NULL;
		build->turn_count = 0U;
		return error;
	}

	items = calloc(count, sizeof(*items));
	if (items == NULL)
		return ENOMEM;
	for (at = 0; at < count; at++)
		items[at] = run[at].item;

	group = NULL;
	error = ce_items_group(items, count, &group);
	free(items);
	if (error == ENOMEM)
		return ENOMEM;
	if (error == ENOENT)
		return 0;
	if (error != 0) {
		build->view->unreadable++;
		return 0;
	}

	error = reader_event(build, calendar, run[0].group, group, head->event->etag);
	if (error != 0)
		return error;

	/* Succeeded: the series is in the view if it shows. */
	return 0;
}

/* Adds what waits for keys that no item of the table has. */
static int
reader_new(
	struct reader_build *build)
{
	const char *object;
	size_t count;
	size_t start;
	size_t end;
	size_t calendar;
	int different;
	int found;
	int error;

	count = build->pending->count;
	for (start = 0U; start < count; start = end) {
		object = build->changes[start].object;
		for (end = start + 1U; end < count; end++) {
			different = strcmp(build->changes[end].object, object);
			if (different != 0)
				break;
		}

		/* A key's changes are used together. */
		if (build->changes[start].used != 0)
			continue;

		/* A calendar the account has not is not shown. */
		found = reader_calendar_of(build->view, object, &calendar);
		if (found == 0)
			continue;

		error = reader_event(build, calendar, object, NULL, NULL);
		if (error != 0)
			return error;
	}

	/* Succeeded: the new events are in the view. */
	return 0;
}

/* Finds the calendar whose stream an object's key names. */
static int
reader_calendar_of(
	const struct ca_view *view,
	const char *object,
	size_t *calendar)
{
	const char *stream;
	const char *slash;
	size_t length;
	size_t at;
	size_t stream_length;
	int different;

	different = strncmp(object, "i/", 2U);
	if (different != 0)
		return 0;
	stream = object + 2;
	slash = strchr(stream, '/');
	if (slash == NULL)
		return 0;
	length = (size_t)(slash - stream);

	for (at = 0; at < view->count; at++) {
		stream_length = strlen(view->calendars[at].info.stream);
		if (stream_length != length)
			continue;
		different = strncmp(view->calendars[at].info.stream, stream, length);
		if (different == 0) {
			*calendar = at;
			return 1;
		}
	}

	/* No calendar has this stream. */
	return 0;
}

/* Gives the range of the sorted changes for a key. */
static void
reader_find(
	const struct reader_build *build,
	const char *key,
	size_t *low,
	size_t *high)
{
	size_t first;
	size_t last;
	size_t middle;
	size_t count;
	int order;

	count = build->pending->count;

	/* The first change whose object is not before the key. */
	first = 0U;
	last = count;
	while (first < last) {
		middle = first + (last - first) / 2U;
		order = strcmp(build->changes[middle].object, key);
		if (order < 0)
			first = middle + 1U;
		else
			last = middle;
	}
	*low = first;

	/* The ones of the key follow it. */
	while (first < count) {
		order = strcmp(build->changes[first].object, key);
		if (order != 0)
			break;
		first++;
	}
	*high = first;
}

/* Lays a key's changes over its series and adds what shows; takes base. */
static int
reader_event(
	struct reader_build *build,
	size_t calendar,
	const char *key,
	struct ce_group *base,
	const char *etag)
{
	struct ca_event event;
	struct ce_group *shown;
	const struct ol_change *change;
	size_t low;
	size_t high;
	size_t count;
	size_t at;
	unsigned marks;
	int error;

	reader_find(build, key, &low, &high);
	count = high - low;

	/* What could not be made is listed with the event as the service has it. */
	error = reader_refused(build, calendar, key, base, etag, low, high);
	if (error != 0) {
		ce_group_free(base);
		return error;
	}
	for (at = 0; at < count; at++) {
		change = &build->pending->changes[build->changes[low + at].at];
		build->lay[at] = change;
		build->changes[low + at].used = 1;
	}

	/* Without a change the series is shown as it is. */
	shown = base;
	marks = 0U;
	if (count != 0U) {
		error = ce_overlay(base, build->lay, count, &shown, &marks);
		ce_group_free(base);
		if (error != 0)
			return error;
	}
	if (shown == NULL)
		return 0;

	memset(&event, 0, sizeof(event));
	event.group = shown;
	event.marks = marks;
	if (count != 0U)
		(void)snprintf(event.last, sizeof(event.last), "%s", build->lay[count - 1U]->uuid);
	event.key = strdup(key);
	if (event.key == NULL) {
		ce_group_free(shown);
		return ENOMEM;
	}
	if (etag != NULL) {
		event.etag = strdup(etag);
		if (event.etag == NULL) {
			free(event.key);
			ce_group_free(shown);
			return ENOMEM;
		}
	}

	error = reader_add(build, calendar, &event);
	if (error != 0) {
		free(event.key);
		free(event.etag);
		ce_group_free(shown);
		return error;
	}

	/* Succeeded: the calendar owns the event. */
	return 0;
}

/* Appends an event to a calendar. */
static int
reader_add(
	struct reader_build *build,
	size_t calendar,
	const struct ca_event *event)
{
	struct ca_calendar *target;
	struct ca_event *grown;
	size_t wanted;

	target = &build->view->calendars[calendar];
	if (target->count == build->rooms[calendar]) {
		wanted = 16U;
		if (build->rooms[calendar] != 0U)
			wanted = build->rooms[calendar] * 2U;

		grown = realloc(target->events, wanted * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		target->events = grown;
		build->rooms[calendar] = wanted;
	}
	target->events[target->count] = *event;
	target->count++;

	/* Succeeded: the event is in the calendar. */
	return 0;
}

/* Orders a calendar's events by their keys. */
static int
reader_event_compare(
	const void *a,
	const void *b)
{
	const struct ca_event *left;
	const struct ca_event *right;
	int order;

	left = a;
	right = b;
	order = strcmp(left->key, right->key);

	/* qsort takes the sign of the difference. */
	return order;
}

/* Lists what could not be made of the keys no calendar's events used. */
static int
reader_leftover(
	struct reader_build *build)
{
	const char *object;
	size_t count;
	size_t start;
	size_t end;
	size_t calendar;
	int different;
	int found;
	int error;

	count = build->pending->count;
	for (start = 0U; start < count; start = end) {
		object = build->changes[start].object;
		for (end = start + 1U; end < count; end++) {
			different = strcmp(build->changes[end].object, object);
			if (different != 0)
				break;
		}
		if (build->changes[start].used != 0)
			continue;

		/* A change of a calendar the account has not has no calendar. */
		calendar = SIZE_MAX;
		found = reader_calendar_of(build->view, object, &calendar);
		if (found == 0)
			calendar = SIZE_MAX;
		error = reader_refused(build, calendar, object, NULL, NULL, start, end);
		if (error != 0)
			return error;
	}

	/* Succeeded: every refused change is listed. */
	return 0;
}

/*
 * Lists each refused change among one key's, the sorted range low to high,
 * with the event as the service has it (base, NULL when the table holds
 * none) and as it would be with all of the key's changes.
 */
static int
reader_refused(
	struct reader_build *build,
	size_t calendar,
	const char *key,
	const struct ce_group *base,
	const char *etag,
	size_t low,
	size_t high)
{
	const struct ol_change *change;
	const struct ce_group *from;
	struct ce_group *last;
	struct ce_group *mine;
	size_t at;
	int blocked;
	int gone;
	int error;

	/* Most keys have nothing refused. */
	blocked = 0;
	for (at = low; at < high; at++) {
		change = &build->pending->changes[build->changes[at].at];
		if (change->state == OL_CHANGE_BLOCKED)
			blocked = 1;
	}
	if (blocked == 0)
		return 0;

	/* An event the table holds no series of may be one the service has no more. */
	last = NULL;
	gone = 0;
	if (base == NULL && key[0] != '\0') {
		error = reader_gone(build, key, &last, &gone);
		if (error != 0)
			return error;
	}
	from = base;
	if (from == NULL)
		from = last;

	/* The event as the user meant it, then an entry for each refused change. */
	mine = NULL;
	error = reader_mine(build, from, low, high, &mine);
	for (at = low; error == 0 && at < high; at++) {
		change = &build->pending->changes[build->changes[at].at];
		if (change->state == OL_CHANGE_BLOCKED)
			error = reader_refused_add(build, calendar, change, base, etag, mine, gone);
	}
	ce_group_free(mine);
	ce_group_free(last);
	if (error != 0)
		return error;

	/* Succeeded: the key's refused changes are listed. */
	return 0;
}

/*
 * Tells whether the service has an event no more, and gives the last value
 * of it that the table keeps, when that can be read.
 */
static int
reader_gone(
	struct reader_build *build,
	const char *key,
	struct ce_group **last,
	int *gone)
{
	const struct ce_item **items;
	struct ce_item *item;
	void *value;
	size_t length;
	size_t count;
	size_t at;
	int removed;
	int made;
	int error;

	*last = NULL;
	*gone = 0;

	/* One the user made and the service has not yet is not gone. */
	made = ol_object_is_new(key);
	value = NULL;
	length = 0U;
	removed = 0;
	error = ol_item_get(build->reader->db, key, &value, &length, &removed);
	if (error == ENOMEM || error == EIO)
		return error;
	if (error == ENOENT && made == 0)
		*gone = 1;
	if (error != 0)
		return 0;
	if (removed == 0) {
		free(value);
		return 0;
	}
	*gone = 1;

	/* The last value, where one is kept. */
	item = NULL;
	error = ce_item_read(value, length, &item);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* The turns removed from it are items of their own; a changed one comes back as the series has it. */
	items = calloc(build->turn_count + 1U, sizeof(*items));
	if (items == NULL) {
		ce_item_free(item);
		return ENOMEM;
	}
	items[0] = item;
	count = 1U;
	for (at = 0U; at < build->turn_count; at++) {
		if (build->turns[at].item->kind == CE_ITEM_GONE)
			items[count++] = build->turns[at].item;
	}
	error = ce_items_group(items, count, last);
	free(items);
	ce_item_free(item);
	if (error == ENOMEM)
		return ENOMEM;

	/* Succeeded: the last value, or nothing that can be shown. */
	return 0;
}

/*
 * Lays every change of a key over its event, the refused ones as if they
 * could be made: what the user meant.
 */
static int
reader_mine(
	const struct reader_build *build,
	const struct ce_group *base,
	size_t low,
	size_t high,
	struct ce_group **mine)
{
	struct ol_change *copies;
	const struct ol_change **list;
	unsigned marks;
	size_t count;
	size_t at;
	int error;

	/* Copies share what they hold with the pending changes. */
	count = high - low;
	copies = calloc(count, sizeof(*copies));
	list = calloc(count, sizeof(*list));
	if (copies == NULL || list == NULL) {
		free(copies);
		free(list);
		return ENOMEM;
	}
	for (at = 0U; at < count; at++) {
		copies[at] = build->pending->changes[build->changes[low + at].at];
		copies[at].state = OL_CHANGE_WAITING;
		list[at] = &copies[at];
	}

	marks = 0U;
	error = ce_overlay(base, list, count, mine, &marks);
	free(copies);
	free(list);
	if (error != 0)
		return error;

	/* Succeeded: the event as meant, or nothing to be seen. */
	return 0;
}

/* Adds the entry of one refused change to the view. */
static int
reader_refused_add(
	struct reader_build *build,
	size_t calendar,
	const struct ol_change *change,
	const struct ce_group *base,
	const char *etag,
	const struct ce_group *mine,
	int gone)
{
	struct ca_refused entry;
	struct ca_refused *grown;
	struct ce_group *turned;
	const struct ce_event *turn;
	struct mj_value *cut;
	struct mj_value *part;
	const char *original;
	size_t wanted;
	int order;
	int error;

	memset(&entry, 0, sizeof(entry));
	entry.seq = change->seq;
	entry.op = change->op;
	entry.fields = reader_fields(change->patch);
	entry.calendar = calendar;
	entry.gone = gone;
	(void)snprintf(entry.error, sizeof(entry.error), "%s", change->error);

	/* The turn it is of, and whether it cuts a series short for a new one. */
	if (change->patch != NULL && (change->op == CE_OP_CHANGE_ONE || change->op == CE_OP_DELETE_ONE || change->op == CE_OP_ANSWER)) {
		original = ol_json_text(change->patch, "original");
		if (original != NULL)
			(void)snprintf(entry.name, sizeof(entry.name), "%s", original);
	}
	if (change->patch != NULL && change->op == CE_OP_CHANGE) {
		cut = mj_get(change->patch, "cut");
		part = mj_get(change->patch, "part");
		if (cut != NULL && part != NULL && part->text != NULL) {
			order = strcmp(part->text, "1");
			entry.part = order == 0;
		}
	}

	/* The two sides, each a copy of its own. */
	error = 0;
	if (change->detail != NULL) {
		entry.detail = strdup(change->detail);
		if (entry.detail == NULL)
			error = ENOMEM;
	}
	if (error == 0 && etag != NULL) {
		entry.etag = strdup(etag);
		if (entry.etag == NULL)
			error = ENOMEM;
	}
	if (error == 0 && base != NULL)
		error = ce_group_copy(base, &entry.theirs);
	if (error == 0 && mine != NULL)
		error = ce_group_copy(mine, &entry.mine);

	/* A turn the service has no more stands alone, as the user meant it. */
	if (error == 0 && entry.theirs != NULL && entry.name[0] != '\0') {
		turned = NULL;
		error = reader_turn(entry.theirs, entry.name, &turned, &turn);
		ce_group_free(turned);
		if (error == ENOENT) {
			entry.gone = 1;
			ce_group_free(entry.mine);
			entry.mine = NULL;
			error = 0;
			if (change->op != CE_OP_DELETE_ONE)
				error = reader_once(entry.theirs, change, entry.name, &entry.mine);
		}
	}
	if (error == 0)
		error = reader_title(change, &entry, &entry.title);

	/* Room in the view. */
	if (error == 0 && build->view->refused_count == build->refused_room) {
		wanted = 4U;
		if (build->refused_room != 0U)
			wanted = build->refused_room * 2U;

		grown = realloc(build->view->refused, wanted * sizeof(*grown));
		if (grown == NULL) {
			error = ENOMEM;
		} else {
			build->view->refused = grown;
			build->refused_room = wanted;
		}
	}
	if (error != 0) {
		reader_refused_clear(&entry);
		return error;
	}
	build->view->refused[build->view->refused_count] = entry;
	build->view->refused_count++;

	/* Succeeded: the view owns the entry. */
	return 0;
}

/*
 * Makes a series in which the named turn is one of its own, and points at
 * it.  ENOENT: the series has no such turn.
 */
static int
reader_turn(
	const struct ce_group *group,
	const char *name,
	struct ce_group **turned,
	const struct ce_event **turn)
{
	struct ce_group *kept;
	struct ce_group *made;
	struct ce_edit edit;
	size_t at;
	int order;
	int error;

	/* An edit of no field makes the turn without changing any value. */
	edit.event = group->master;
	edit.fields = 0U;
	edit.rule = NULL;
	kept = NULL;
	made = NULL;
	error = ce_group_change(group, CE_REACH_ONE, name, &edit, NULL, &kept, &made);
	if (error != 0)
		return error;
	ce_group_free(made);

	for (at = 0U; at < kept->change_count; at++) {
		order = strcmp(kept->changes[at]->original, name);
		if (order == 0) {
			*turned = kept;
			*turn = kept->changes[at];
			return 0;
		}
	}

	/* An event that happens once has no turns. */
	ce_group_free(kept);
	return ENOENT;
}

/*
 * Makes an event that happens once of a turn the service removed from its
 * series, with the change's new values; NULL when the turn is not among the
 * removed ones, so that nothing tells what it was.
 */
static int
reader_once(
	const struct ce_group *theirs,
	const struct ol_change *change,
	const char *name,
	struct ce_group **once)
{
	struct ce_group *copy;
	struct ce_group *turned;
	struct ce_group *made;
	struct ce_group *shown;
	const struct ce_event *turn;
	const struct ol_change *list[1];
	struct ol_change whole;
	unsigned marks;
	size_t at;
	int order;
	int error;

	*once = NULL;

	/* The turn comes back where it is only removed. */
	error = ce_group_copy(theirs, &copy);
	if (error != 0)
		return error;
	order = 1;
	for (at = 0U; at < copy->gone_count; at++) {
		order = strcmp(copy->gone[at], name);
		if (order == 0)
			break;
	}
	if (order != 0) {
		ce_group_free(copy);
		return 0;
	}
	memmove(&copy->gone[at], &copy->gone[at + 1U], (copy->gone_count - at - 1U) * sizeof(copy->gone[0]));
	memmove(&copy->gone_source[at], &copy->gone_source[at + 1U], (copy->gone_count - at - 1U) * sizeof(copy->gone_source[0]));
	copy->gone_count--;

	turned = NULL;
	error = reader_turn(copy, name, &turned, &turn);
	ce_group_free(copy);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* The turn alone; its times may be in a zone the series defines. */
	made = ce_group_new();
	if (made == NULL) {
		ce_group_free(turned);
		return ENOMEM;
	}
	ce_event_free(made->master);
	made->master = NULL;
	error = ce_event_copy(turn, &made->master);
	if (error == 0 && turned->zones != NULL) {
		made->zones = turned->zones;
		made->zones->holders++;
	}
	ce_group_free(turned);
	if (error != 0) {
		ce_group_free(made);
		return error;
	}
	made->master->original[0] = '\0';

	/* The new values go onto it as onto a whole event. */
	if (change->op == CE_OP_CHANGE_ONE) {
		whole = *change;
		whole.op = CE_OP_CHANGE;
		whole.state = OL_CHANGE_WAITING;
		list[0] = &whole;
		shown = NULL;
		marks = 0U;
		error = ce_overlay(made, list, 1U, &shown, &marks);
		ce_group_free(made);
		if (error != 0)
			return error;
		made = shown;
	}
	*once = made;

	/* Succeeded: the caller owns the event. */
	return 0;
}

/* Tells the fields a change gives new values. */
static unsigned
reader_fields(
	struct mj_value *patch)
{
	static const struct {
		const char *name;
		unsigned field;
	} names[] = {
		{ "title", CE_F_TITLE }, { "place", CE_F_PLACE }, { "notes", CE_F_NOTES },
		{ "when", CE_F_WHEN }, { "rules", CE_F_RULE }, { "alarms", CE_F_ALARMS },
	};
	struct mj_value *values;
	struct mj_value *value;
	unsigned fields;
	size_t at;
	int order;

	if (patch == NULL)
		return 0U;

	/* A change has them in "set", a creation in "event". */
	values = mj_get(patch, "set");
	if (values == NULL)
		values = mj_get(patch, "event");
	if (values == NULL || values->type != MJ_OBJECT)
		return 0U;

	fields = 0U;
	for (value = values->child; value != NULL; value = value->next) {
		for (at = 0U; at < sizeof(names) / sizeof(names[0]); at++) {
			order = strcmp(value->key, names[at].name);
			if (order == 0)
				fields |= names[at].field;
		}
	}

	/* Succeeded: the fields named. */
	return fields;
}

/* Gives the entry's title from the sides it has, or from the change. */
static int
reader_title(
	const struct ol_change *change,
	const struct ca_refused *entry,
	char **title)
{
	static const char *const members[] = { "set", "event", "was" };
	struct mj_value *values;
	const char *text;
	size_t at;

	/* The user's side first, then the service's. */
	text = reader_title_of(entry->mine, entry->name);
	if (text == NULL)
		text = reader_title_of(entry->theirs, entry->name);

	/* Neither is there: the change may say it. */
	for (at = 0U; text == NULL && change->patch != NULL && at < sizeof(members) / sizeof(members[0]); at++) {
		values = mj_get(change->patch, members[at]);
		if (values != NULL)
			text = ol_json_text(values, "title");
	}
	if (text == NULL)
		text = "";

	*title = strdup(text);
	if (*title == NULL)
		return ENOMEM;

	/* Succeeded: the title is the caller's. */
	return 0;
}

/* Gives the title of a side's turn or event, NULL when it has none. */
static const char *
reader_title_of(
	const struct ce_group *group,
	const char *name)
{
	const struct ce_event *event;
	size_t at;
	int order;

	if (group == NULL || group->master == NULL)
		return NULL;

	/* A changed turn says its own. */
	event = group->master;
	for (at = 0U; name[0] != '\0' && at < group->change_count; at++) {
		order = strcmp(group->changes[at]->original, name);
		if (order == 0)
			event = group->changes[at];
	}
	if (event->title == NULL || event->title[0] == '\0')
		return NULL;

	/* Succeeded: the side's title. */
	return event->title;
}

/* Orders refused changes by their place in the queue. */
static int
reader_refused_compare(
	const void *a,
	const void *b)
{
	const struct ca_refused *left;
	const struct ca_refused *right;

	left = a;
	right = b;
	if (left->seq < right->seq)
		return -1;
	if (left->seq > right->seq)
		return 1;

	/* The same change. */
	return 0;
}

/* Releases what an entry holds. */
static void
reader_refused_clear(
	struct ca_refused *entry)
{
	free(entry->detail);
	free(entry->title);
	free(entry->etag);
	ce_group_free(entry->theirs);
	ce_group_free(entry->mine);
}
