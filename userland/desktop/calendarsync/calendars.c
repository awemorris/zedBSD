/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table's list of an account's calendars (k/cal/<stream>), made to follow
 * the list the service gives.
 *
 * A calendar a list leaves out is not removed at once, because a service in
 * trouble can give an empty or a short list for a while.  It is removed only
 * when at least two lists in a row were without it and ten minutes have
 * passed since the first of them; a list that has it again starts the count
 * over.  Removing forgets its events.  An event with a change that still waits
 * to be sent stays, and then so does the calendar, to be looked at only.
 *
 * A record that cannot be read is written again when the list has its
 * calendar and is left otherwise; one written by a newer version is never
 * touched.  A list that did not change writes nothing.
 */

#include "userland/desktop/calendarsync/calendarsync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The records' keys. */
#define CS_KEY_PREFIX		"k/cal/"

/* When a calendar left out of the lists goes. */
#define CS_ABSENT_LISTS		2U
#define CS_ABSENT_SECONDS	600

/* The count stops here, far past any real number of lists. */
#define CS_ABSENT_MAX		1000000U

/* One record of the table, as it was read. */
struct cs_record {
	char key[OL_DB_KEY_MAX + 1U];
	char *text;		/* the stored bytes */
	size_t length;
	int state;		/* 0: read; ENOTSUP: a newer version's; else broken */
	struct ce_calendar calendar;
	int listed;		/* the service's list has it */
};

/* The records of the table. */
struct cs_records {
	struct cs_record *entries;
	size_t count;
	size_t room;
};

static int records_load(struct ol_db *db, struct cs_records *records);
static void records_clear(struct cs_records *records);
static struct cs_record *records_find(struct cs_records *records, const char *key);
static int stream_needs_forget(struct ol_db *db, const char *stream);
static int records_forget(struct ol_db *db, struct cs_records *records, int64_t now);
static int record_put_listed(struct ol_batch *batch, const struct ce_calendar *found, struct cs_record *old, int writes, size_t *changes);
static int record_put_absent(struct ol_db *db, struct ol_batch *batch, struct cs_record *old, int64_t now, size_t *changes);
static int record_put(struct ol_batch *batch, const char *key, const struct ce_calendar *calendar, const struct cs_record *old, size_t *changes);
static int record_compare(const void *left, const void *right);

/*
 * Makes the table's calendars those found.
 *
 * writes is 0 for a service whose calendars are only looked at.  now is in
 * seconds.  found is not changed.
 */
int
cs_calendars_put(
	struct ol_db *db,
	const struct cs_found *found,
	int writes,
	int64_t now)
{
	struct cs_records records;
	struct cs_record *old;
	struct ol_batch *batch;
	char key[OL_DB_KEY_MAX + 1U];
	size_t changes;
	size_t at;
	int error;

	/* Nothing is held yet. */
	memset(&records, 0, sizeof(records));
	batch = NULL;
	changes = 0U;

	/* The table as it is. */
	error = records_load(db, &records);
	if (error != 0)
		goto out;

	/* Marks the records whose calendar the list has. */
	for (at = 0; at < found->count; at++) {
		(void)snprintf(key, sizeof(key), "%s%s", CS_KEY_PREFIX, found->calendars[at].stream);
		old = records_find(&records, key);
		if (old != NULL)
			old->listed = 1;
	}

	/* The events of the calendars about to go are forgotten first, so a stop here is taken up again. */
	error = records_forget(db, &records, now);
	if (error != 0)
		goto out;
	error = ol_batch_new(&batch);
	if (error != 0)
		goto out;

	/* The calendars of the list. */
	for (at = 0; at < found->count; at++) {
		(void)snprintf(key, sizeof(key), "%s%s", CS_KEY_PREFIX, found->calendars[at].stream);
		old = records_find(&records, key);
		error = record_put_listed(batch, &found->calendars[at], old, writes, &changes);
		if (error != 0)
			goto out;
	}

	/* The records the list left out. */
	for (at = 0; at < records.count; at++) {
		if (records.entries[at].listed)
			continue;
		error = record_put_absent(db, batch, &records.entries[at], now, &changes);
		if (error != 0)
			goto out;
	}

	/* One commit, none when nothing changed. */
	if (changes > 0U)
		error = ol_db_commit(db, batch);

out:
	ol_batch_free(batch);
	records_clear(&records);
	return error;
}

/*
 * Gives the calendars of the table that can be read, in their order.
 *
 * The caller releases them with cs_calendars_free.
 */
int
cs_calendars_read(
	struct ol_db *db,
	struct ce_calendar **calendars,
	size_t *count)
{
	struct cs_records records;
	struct ce_calendar *list;
	size_t at;
	size_t kept;
	int error;

	/* Nothing is given unless it all succeeds. */
	*calendars = NULL;
	*count = 0U;

	/* The table as it is. */
	memset(&records, 0, sizeof(records));
	error = records_load(db, &records);
	if (error != 0) {
		records_clear(&records);
		return error;
	}
	list = calloc(records.count + 1U, sizeof(*list));
	if (list == NULL) {
		records_clear(&records);
		return ENOMEM;
	}

	/* Takes the readable ones, which then belong to the list. */
	kept = 0U;
	for (at = 0; at < records.count; at++) {
		if (records.entries[at].state != 0)
			continue;
		list[kept] = records.entries[at].calendar;
		memset(&records.entries[at].calendar, 0, sizeof(records.entries[at].calendar));
		kept++;
	}
	records_clear(&records);

	/* The service's order. */
	qsort(list, kept, sizeof(*list), record_compare);

	/* Succeeded: the caller owns the list. */
	*calendars = list;
	*count = kept;
	return 0;
}

/*
 * Releases calendars and the array that holds them.
 */
void
cs_calendars_free(
	struct ce_calendar *calendars,
	size_t count)
{
	size_t at;

	/* Nothing was given. */
	if (calendars == NULL)
		return;

	/* Releases each one's texts and then the array. */
	for (at = 0; at < count; at++)
		ce_calendar_clear(&calendars[at]);
	free(calendars);
}

/* Reads every record of the table. */
static int
records_load(
	struct ol_db *db,
	struct cs_records *records)
{
	struct cs_record *entries;
	struct cs_record *entry;
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	size_t room;
	const char *previous;
	int error;

	/* Walks the keys of the records in order. */
	previous = NULL;
	for (;;) {
		error = ol_db_next(db, CS_KEY_PREFIX, previous, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(after, sizeof(after), "%s", key);
		previous = after;

		/* A record that went since the key was seen is not there. */
		value = NULL;
		length = 0U;
		error = ol_db_get(db, key, &value, &length);
		if (error == ENOENT)
			continue;
		if (error != 0)
			return error;

		/* Makes room for it. */
		if (records->count == records->room) {
			room = records->room * 2U + 16U;
			entries = realloc(records->entries, room * sizeof(*entries));
			if (entries == NULL) {
				free(value);
				return ENOMEM;
			}
			records->entries = entries;
			records->room = room;
		}

		/* Keeps the stored bytes and what they say. */
		entry = &records->entries[records->count];
		memset(entry, 0, sizeof(*entry));
		(void)snprintf(entry->key, sizeof(entry->key), "%s", key);
		entry->text = value;
		entry->length = length;
		records->count++;
		entry->state = ce_calendar_read(value, length, &entry->calendar);
		if (entry->state == ENOMEM)
			return ENOMEM;
	}

	/* Succeeded: every record is held. */
	return 0;
}

/* Releases the records. */
static void
records_clear(
	struct cs_records *records)
{
	size_t at;

	/* Each record's bytes and calendar, then the array. */
	for (at = 0; at < records->count; at++) {
		free(records->entries[at].text);
		ce_calendar_clear(&records->entries[at].calendar);
	}
	free(records->entries);
	memset(records, 0, sizeof(*records));
}

/* Gives the record of a key, or NULL. */
static struct cs_record *
records_find(
	struct cs_records *records,
	const char *key)
{
	size_t at;
	int different;

	/* A list has at most a few hundred calendars. */
	for (at = 0; at < records->count; at++) {
		different = strcmp(records->entries[at].key, key);
		if (different == 0)
			return &records->entries[at];
	}

	/* Succeeded: there is none. */
	return NULL;
}

/* Tells whether forgetting a stream would still change the table. */
static int
stream_needs_forget(
	struct ol_db *db,
	const char *stream)
{
	char key[OL_DB_KEY_MAX + 1U];
	char prefix[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	const char *previous;
	void *value;
	size_t length;
	size_t waiting;
	int live;
	int error;

	/* The mark of the stream is still there. */
	(void)snprintf(key, sizeof(key), "m/%s", stream);
	value = NULL;
	error = ol_db_get(db, key, &value, &length);
	free(value);
	if (error == 0)
		return 1;

	/* Without waiting changes no item can be held back. */
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	waiting = ol_db_count(db, "q/");
	if (waiting == 0U) {
		length = ol_db_count(db, prefix);
		return length != 0U;
	}

	/* An item not yet marked as deleted is still to be forgotten. */
	previous = NULL;
	for (;;) {
		error = ol_db_next(db, prefix, previous, key, sizeof(key));
		if (error != 0)
			break;
		(void)snprintf(after, sizeof(after), "%s", key);
		previous = after;
		value = NULL;
		error = ol_db_get(db, key, &value, &length);
		if (error != 0)
			continue;
		live = length == 0U || ((const char *)value)[0] != 'X';
		free(value);
		if (live)
			return 1;
	}

	/* Succeeded: only items held back by changes are left. */
	return 0;
}

/* Forgets the events of the calendars whose time has come. */
static int
records_forget(
	struct ol_db *db,
	struct cs_records *records,
	int64_t now)
{
	struct cs_record *entry;
	int64_t since;
	const char *stream;
	size_t at;
	int needed;
	int error;

	/* Only a readable record left out can go. */
	for (at = 0; at < records->count; at++) {
		entry = &records->entries[at];
		if (entry->listed || entry->state != 0 || entry->calendar.absent == 0U)
			continue;
		since = ol_time_read(entry->calendar.absent_since, now);
		if (now - since < CS_ABSENT_SECONDS)
			continue;
		stream = entry->key + strlen(CS_KEY_PREFIX);
		needed = stream_needs_forget(db, stream);
		if (!needed)
			continue;
		error = ol_sync_forget(db, stream);
		if (error != 0)
			return error;
	}

	/* Succeeded: their events are gone. */
	return 0;
}

/* Puts the record of one calendar of the list, keeping what the table's side knows. */
static int
record_put_listed(
	struct ol_batch *batch,
	const struct ce_calendar *found,
	struct cs_record *old,
	int writes,
	size_t *changes)
{
	struct ce_calendar calendar;
	char key[OL_DB_KEY_MAX + 1U];
	int error;

	/* A newer version's record stays as it is. */
	if (old != NULL && old->state == ENOTSUP)
		return 0;

	/* The service's calendar, with what only the table knows. */
	calendar = *found;
	calendar.absent = 0U;
	calendar.absent_since = 0;
	if (!writes)
		calendar.can_write = 0;
	if (old != NULL && old->state == 0) {
		calendar.mode = old->calendar.mode;
		calendar.selected = old->calendar.selected;
		(void)snprintf(calendar.from, sizeof(calendar.from), "%s", old->calendar.from);
		(void)snprintf(calendar.to, sizeof(calendar.to), "%s", old->calendar.to);
		(void)snprintf(calendar.month, sizeof(calendar.month), "%s", old->calendar.month);
	}

	/* The record's key. */
	(void)snprintf(key, sizeof(key), "%s%s", CS_KEY_PREFIX, found->stream);
	error = record_put(batch, key, &calendar, old, changes);

	/* A calendar that cannot be written as a record is left out, the old record stays. */
	if (error == EINVAL || error == EMSGSIZE)
		return 0;

	/* Succeeded or out of memory. */
	return error;
}

/* Counts a list without a calendar, and removes the record when its time has come. */
static int
record_put_absent(
	struct ol_db *db,
	struct ol_batch *batch,
	struct cs_record *old,
	int64_t now,
	size_t *changes)
{
	struct ce_calendar calendar;
	char prefix[OL_DB_KEY_MAX + 1U];
	int64_t since;
	size_t held;
	int error;

	/* A record that cannot be read is kept. */
	if (old->state != 0)
		return 0;

	/* The first list without it starts the count. */
	calendar = old->calendar;
	if (calendar.absent == 0U) {
		calendar.absent = 1U;
		calendar.absent_since = now;
		error = record_put(batch, old->key, &calendar, old, changes);
		return error;
	}

	/* A later one counts on; a time ahead of the clock starts now. */
	since = ol_time_read(calendar.absent_since, now);
	calendar.absent_since = since;
	if (calendar.absent + 1U < CS_ABSENT_LISTS || now - since < CS_ABSENT_SECONDS) {
		if (calendar.absent < CS_ABSENT_MAX)
			calendar.absent++;
		error = record_put(batch, old->key, &calendar, old, changes);
		return error;
	}

	/* Its events were forgotten; those with a change that waits keep it, to be looked at only. */
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", old->key + strlen(CS_KEY_PREFIX));
	held = ol_db_count(db, prefix);
	if (held != 0U) {
		calendar.can_write = 0;
		error = record_put(batch, old->key, &calendar, old, changes);
		return error;
	}

	/* Nothing of it is left. */
	error = ol_batch_delete(batch, old->key);
	if (error != 0)
		return error;
	(*changes)++;

	/* Succeeded: the record goes with the commit. */
	return 0;
}

/* Puts a record when its bytes differ from the stored ones. */
static int
record_put(
	struct ol_batch *batch,
	const char *key,
	const struct ce_calendar *calendar,
	const struct cs_record *old,
	size_t *changes)
{
	char *text;
	size_t length;
	int same;
	int error;

	/* The record's text. */
	error = ce_calendar_write(calendar, &text, &length);
	if (error != 0)
		return error;

	/* The same bytes are not written again. */
	same = old != NULL && old->length == length && memcmp(old->text, text, length) == 0;
	if (same) {
		free(text);
		return 0;
	}

	/* Puts it into the commit. */
	error = ol_batch_put(batch, key, text, length);
	free(text);
	if (error != 0)
		return error;
	(*changes)++;

	/* Succeeded: the record is in the batch. */
	return 0;
}

/* Orders calendars as the service listed them, by stream when equal. */
static int
record_compare(
	const void *left,
	const void *right)
{
	const struct ce_calendar *first;
	const struct ce_calendar *second;
	int order;

	/* The service's order, then the stream's name. */
	first = left;
	second = right;
	if (first->order < second->order)
		return -1;
	if (first->order > second->order)
		return 1;
	order = strcmp(first->stream, second->stream);

	/* Succeeded: the order of the two. */
	return order;
}
