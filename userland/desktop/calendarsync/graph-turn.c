/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Finding one turn of a series at Microsoft Graph (graph-internal.h).
 *
 * A change of one turn names it by the clock its start had, while the service
 * gives every turn an id of its own.  The id is looked for in the table first,
 * then among the series' turns around that time, then among the turns the
 * series' master says were changed or removed.  A turn is matched by the name
 * its original start gives (graph-event.h), so that a moved turn is found by
 * where it was.  A turn that cannot be found and that the service does not say
 * was removed is unknown: it is never taken as removed.
 *
 * The days the master says were removed are also listed for a series parted at
 * a turn, whose new half the queue asks to remove them from (queue.c).
 */

#include "userland/desktop/calendarsync/graph-internal.h"

#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/libonline/link.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The days around the original start the turns are listed for. */
#define TURN_DAYS		40LL
#define TURN_DAYS_YEARLY	366LL
#define TURN_DAY		86400LL

/* The pages of turns looked through, and their size. */
#define TURN_PAGES_MAX		20U
#define TURN_PAGE		100U

/* A step found nothing; the next one looks. */
#define TURN_NEXT		3U

/* The longest format of the list of a series' turns. */
#define TURN_FORMAT_ROOM	160U

/* One turn being looked for. */
struct turn_search {
	struct ol_worker *worker;
	const struct ce_item *series;
	const char *original;
	const char *base;
	const char *series_id;		/* the service's id of the master */
	char stream[OL_DB_KEY_MAX + 1U];
	struct ce_time clock;
	int all_day;
};

static unsigned turn_table(struct turn_search *search, struct cs_there *there, struct ol_outcome *outcome);
static int turn_record(struct turn_search *search, struct ol_db *db, const char *key, char **id);
static unsigned turn_instances(struct turn_search *search, struct cs_there *there, struct ol_outcome *outcome);
static unsigned turn_master(struct turn_search *search, struct cs_there *there, struct ol_outcome *outcome);
static unsigned turn_get(struct turn_search *search, const char *id, struct cs_there *there, struct ol_outcome *outcome);
static int turn_read(struct turn_search *search, struct mj_value *element, struct ce_item **item);
static int turn_named(struct turn_search *search, struct mj_value *element, int *named);
static unsigned turn_take(struct turn_search *search, struct mj_value *element, struct cs_there *there, struct ol_outcome *outcome);
static int turn_date_removed(const struct turn_search *search, const struct mj_value *list);
static int turn_cancelled_name(const struct mj_value *entry, const struct ce_item *series, char name[CE_NAME_ROOM]);
static int turn_yearly(const struct ce_item *series);

/*
 * Finds a turn of a series by the clock its start had.
 *
 * series carries its key.  CG_TURN_FOUND fills there with the turn as the
 * service has it.  CG_TURN_REMOVED says the service removed it or the whole
 * series; there->key is then the turn's record in the table when the turn
 * alone is known gone, so that it can go too.  CG_TURN_UNKNOWN says it could
 * not be found.  The result is read only when the outcome is OL_DONE.
 */
unsigned
cg_turn_find(
	struct ol_worker *worker,
	const struct ce_item *series,
	const char *original,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct turn_search search;
	char unused[OL_DB_KEY_MAX + 1U];
	unsigned found;
	int error;

	/* The series, its stream and the clock the turn's name says. */
	memset(&search, 0, sizeof(search));
	search.worker = worker;
	search.series = series;
	search.original = original;
	search.base = cg_base(worker);
	search.series_id = series->event->id;
	error = EINVAL;
	if (series->key != NULL && search.base != NULL)
		error = cg_key_parts(series->key, search.stream, unused, sizeof(search.stream));
	if (error == 0)
		error = ce_name_read(original, &search.clock, &search.all_day);
	if (error != 0 || search.series_id == NULL || search.series_id[0] == '\0' || search.series_id[0] == '#') {
		cg_end(outcome, OL_REFUSED, "refused");
		return CG_TURN_UNKNOWN;
	}
	cg_end(outcome, OL_DONE, "");

	/* The table's record of it, the turns around it, then the master. */
	found = turn_table(&search, there, outcome);
	if (outcome->kind != OL_DONE || found != TURN_NEXT)
		return found;
	found = turn_instances(&search, there, outcome);
	if (outcome->kind != OL_DONE || found != TURN_NEXT)
		return found;
	found = turn_master(&search, there, outcome);

	/* Succeeded: the master has the last word. */
	return found;
}

/*
 * Adds to names, an array of texts, the original names from "from" on that the
 * master of the series under key says were removed.
 *
 * A series the service has no more, or that repeats no more, adds none.  The
 * days are read on the clock of the series, which the service does not promise,
 * so each one is only to be looked at: cg_fetch says whether its turn is gone.
 * The names are read only when the outcome is OL_DONE.
 */
void
cg_cancelled(
	struct ol_worker *worker,
	const char *key,
	const char *from,
	struct mj_value *names,
	struct ol_outcome *outcome)
{
	struct ce_item *series;
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *entry;
	struct mj_value *value;
	const char *base;
	const char *id;
	char name[CE_NAME_ROOM];
	char *url;
	int order;
	int error;

	/* The series; one that is not a series any more has no removed turns. */
	series = NULL;
	cg_series(worker, key, &series, outcome);
	if (outcome->kind == OL_REFUSED) {
		order = strcmp(outcome->word, "TurnNotFound");
		if (order == 0)
			cg_end(outcome, OL_DONE, "");
	}
	if (outcome->kind != OL_DONE || series == NULL)
		return;
	base = cg_base(worker);
	id = series->event->id;
	if (base == NULL || id == NULL || id[0] == '\0' || id[0] == '#') {
		ce_item_free(series);
		cg_end(outcome, OL_REFUSED, "refused");
		return;
	}

	/* The days the master says were removed. */
	url = cg_url(base, "%s/me/events/%s?$select=id,cancelledOccurrences", id, outcome);
	if (url == NULL) {
		ce_item_free(series);
		return;
	}
	root = NULL;
	cg_read(worker, url, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING)
		cg_end(outcome, OL_DONE, "");
	if (outcome->kind != OL_DONE || root == NULL) {
		ce_item_free(series);
		return;
	}

	/* Each day as the name its turn has on the series' clock. */
	list = mj_get(root, "cancelledOccurrences");
	entry = NULL;
	if (list != NULL && list->type == MJ_ARRAY)
		entry = list->child;
	error = 0;
	for (; entry != NULL && error == 0; entry = entry->next) {
		error = turn_cancelled_name(entry, series, name);
		if (error == EINVAL) {
			error = 0;
			continue;
		}
		if (error != 0)
			break;
		order = strcmp(name, from);
		if (order < 0)
			continue;
		value = mj_new(MJ_STRING);
		if (value == NULL) {
			error = ENOMEM;
			break;
		}
		value->text = strdup(name);
		if (value->text == NULL) {
			mj_free(value);
			error = ENOMEM;
			break;
		}
		mj_append(names, value);
	}
	mj_free(root);
	ce_item_free(series);

	/* Succeeded: the names, or nothing but memory failed. */
	if (error != 0)
		cg_end(outcome, OL_FAILED, "");
}

/*
 * Asks for the turn by the id of the table's record of it.  there->key keeps
 * the record's key, for a turn that turns out to be removed.
 */
static unsigned
turn_table(
	struct turn_search *search,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct ol_db *db;
	const char *slash;
	const char *after;
	char prefix[OL_DB_KEY_MAX + 1U];
	char last[OL_DB_KEY_MAX + 1U];
	char key[OL_DB_KEY_MAX + 1U];
	char *id;
	size_t length;
	unsigned found;
	int error;

	/* The records of the series' calendar stand beside it. */
	db = ol_worker_db(search->worker);
	slash = strrchr(search->series->key, '/');
	if (slash == NULL)
		return TURN_NEXT;
	length = (size_t)(slash - search->series->key) + 1U;
	memcpy(prefix, search->series->key, length);
	prefix[length] = '\0';

	/* The record that names this turn of this series. */
	id = NULL;
	after = NULL;
	for (;;) {
		error = ol_db_next(db, prefix, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error == 0)
			error = turn_record(search, db, key, &id);
		if (error != 0) {
			cg_end(outcome, OL_FAILED, "");
			return CG_TURN_UNKNOWN;
		}
		if (id != NULL)
			break;
		(void)snprintf(last, sizeof(last), "%s", key);
		after = last;
	}
	if (id == NULL)
		return TURN_NEXT;
	there->key = strdup(key);
	if (there->key == NULL) {
		free(id);
		cg_end(outcome, OL_FAILED, "");
		return CG_TURN_UNKNOWN;
	}
	found = turn_get(search, id, there, outcome);
	free(id);

	/* Succeeded: found, or left to the next step. */
	return found;
}

/* The service's id of a record, when it is this turn's; NULL otherwise. */
static int
turn_record(
	struct turn_search *search,
	struct ol_db *db,
	const char *key,
	char **id)
{
	struct ce_item *item;
	void *value;
	size_t length;
	int gone;
	int order;
	int error;

	*id = NULL;
	value = NULL;
	length = 0U;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	item = NULL;
	error = ce_item_read(value, length, &item);
	free(value);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* A changed or spread turn of the series, with the name. */
	order = 1;
	if ((item->kind == CE_ITEM_CHANGE || item->kind == CE_ITEM_TURN) && item->series != NULL)
		order = strcmp(item->series, search->series->key);
	if (order == 0)
		order = strcmp(item->event->original, search->original);
	error = 0;
	if (order == 0 && item->event->id != NULL && item->event->id[0] != '\0' && item->event->id[0] != '#') {
		*id = strdup(item->event->id);
		if (*id == NULL)
			error = ENOMEM;
	}
	ce_item_free(item);

	/* Succeeded or out of memory. */
	return error;
}

/*
 * Looks among the series' turns of a span around the original start.  The
 * service lists a turn by where it is now, so the span is wide enough for a
 * moved one.  Two turns of one name are refused.
 */
static unsigned
turn_instances(
	struct turn_search *search,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	const struct ce_zone *zone;
	struct mj_value *root;
	struct mj_value *value;
	struct mj_value *element;
	struct mj_value *next;
	struct mj_value *kept;
	char format[TURN_FORMAT_ROOM];
	char from[32];
	char to[32];
	char *url;
	int64_t instant;
	int64_t days;
	unsigned matches;
	unsigned pages;
	unsigned found;
	int yearly;
	int named;
	int same;
	int error;

	/* The span, in moments. */
	zone = search->series->event->start.zone;
	if (zone == NULL || search->all_day != 0)
		zone = ce_zone_utc();
	instant = ce_zone_instant(zone, &search->clock, NULL);
	days = TURN_DAYS;
	yearly = turn_yearly(search->series);
	if (yearly != 0)
		days = TURN_DAYS_YEARLY;
	cg_moment(instant - days * TURN_DAY, from, sizeof(from));
	cg_moment(instant + days * TURN_DAY, to, sizeof(to));
	(void)snprintf(format, sizeof(format), "%%s/me/events/%%s/instances?startDateTime=%s&endDateTime=%s", from, to);
	url = cg_url(search->base, format, search->series_id, outcome);
	if (url == NULL)
		return CG_TURN_UNKNOWN;

	/* Every page of the list; the matching turn is kept aside. */
	kept = NULL;
	matches = 0U;
	for (pages = 0U; url != NULL && pages < TURN_PAGES_MAX; pages++) {
		root = NULL;
		cg_read(search->worker, url, TURN_PAGE, &root, outcome);
		free(url);
		url = NULL;
		if (outcome->kind == OL_MISSING) {
			mj_free(kept);
			cg_end(outcome, OL_DONE, "");
			return TURN_NEXT;
		}
		if (outcome->kind != OL_DONE) {
			mj_free(kept);
			return CG_TURN_UNKNOWN;
		}
		value = mj_get(root, "value");
		element = NULL;
		if (value != NULL && value->type == MJ_ARRAY)
			element = value->child;
		for (; element != NULL; element = element->next) {
			error = turn_named(search, element, &named);
			if (error == 0 && named != 0 && matches == 0U)
				error = cs_json_copy(element, &kept);
			if (error != 0) {
				mj_free(root);
				mj_free(kept);
				cg_end(outcome, OL_FAILED, "");
				return CG_TURN_UNKNOWN;
			}
			if (named != 0)
				matches++;
		}

		/* The next page, on the same server. */
		next = mj_get(root, "@odata.nextLink");
		if (next != NULL) {
			same = 0;
			if (next->type == MJ_STRING && next->text != NULL)
				same = ol_link_same_server(next->text, search->base);
			if (same == 0) {
				mj_free(root);
				mj_free(kept);
				cg_end(outcome, OL_BROKEN, "");
				return CG_TURN_UNKNOWN;
			}
			url = strdup(next->text);
			if (url == NULL) {
				mj_free(root);
				mj_free(kept);
				cg_end(outcome, OL_FAILED, "");
				return CG_TURN_UNKNOWN;
			}
		}
		mj_free(root);
	}

	/* A list without end, or one with two turns of the name, tells nothing. */
	if (url != NULL || matches > 1U) {
		free(url);
		mj_free(kept);
		return CG_TURN_UNKNOWN;
	}
	if (matches == 0U)
		return TURN_NEXT;
	found = turn_take(search, kept, there, outcome);
	mj_free(kept);

	/* Succeeded: the turn of the list. */
	return found;
}

/*
 * Asks the master which turns were changed or removed.  A master the service
 * has no more took every turn with it.
 */
static unsigned
turn_master(
	struct turn_search *search,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	const char *id;
	char *url;
	unsigned found;
	int removed;
	int named;
	int error;

	url = cg_url(search->base, "%s/me/events/%s?$select=id,cancelledOccurrences,exceptionOccurrences&$expand=exceptionOccurrences",
		     search->series_id, outcome);
	if (url == NULL)
		return CG_TURN_UNKNOWN;
	root = NULL;
	cg_read(search->worker, url, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING) {
		free(there->key);
		there->key = NULL;
		cg_end(outcome, OL_DONE, "");
		return CG_TURN_REMOVED;
	}
	if (outcome->kind != OL_DONE)
		return CG_TURN_UNKNOWN;

	/* A changed turn of the name, asked for by its id. */
	list = mj_get(root, "exceptionOccurrences");
	element = NULL;
	if (list != NULL && list->type == MJ_ARRAY)
		element = list->child;
	for (; element != NULL; element = element->next) {
		error = turn_named(search, element, &named);
		if (error != 0) {
			mj_free(root);
			cg_end(outcome, OL_FAILED, "");
			return CG_TURN_UNKNOWN;
		}
		id = ol_json_text(element, "id");
		if (named == 0 || id == NULL)
			continue;
		found = turn_get(search, id, there, outcome);
		if (outcome->kind != OL_DONE || found != TURN_NEXT) {
			mj_free(root);
			return found;
		}
	}

	/* The days removed, on the series' clock. */
	removed = turn_date_removed(search, mj_get(root, "cancelledOccurrences"));
	mj_free(root);
	if (removed != 0)
		return CG_TURN_REMOVED;

	/* Succeeded: nobody knows the turn. */
	return CG_TURN_UNKNOWN;
}

/* Asks for one turn by its id and takes it when it has the name. */
static unsigned
turn_get(
	struct turn_search *search,
	const char *id,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	char *url;
	unsigned found;

	url = cg_url(search->base, "%s/me/events/%s", id, outcome);
	if (url == NULL)
		return CG_TURN_UNKNOWN;
	root = NULL;
	cg_read(search->worker, url, 1U, &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING) {
		cg_end(outcome, OL_DONE, "");
		return TURN_NEXT;
	}
	if (outcome->kind != OL_DONE)
		return CG_TURN_UNKNOWN;
	found = turn_take(search, root, there, outcome);
	mj_free(root);

	/* Succeeded: found, or not this turn. */
	return found;
}

/*
 * The record of one element of the series.  An unchanged turn is read as a
 * changed one, so that it keeps its texts for a change to be compared with,
 * and then stays an unchanged one.
 */
static int
turn_read(
	struct turn_search *search,
	struct mj_value *element,
	struct ce_item **item)
{
	const struct ol_account *account;
	struct cg_where where;
	struct mj_value *copy;
	struct mj_value *type;
	char *word;
	int plain;
	int order;
	int error;

	*item = NULL;
	copy = NULL;
	error = cs_json_copy(element, &copy);
	if (error != 0)
		return error;
	plain = 0;
	type = mj_get(copy, "type");
	if (type != NULL && type->type == MJ_STRING && type->text != NULL) {
		order = strcmp(type->text, "occurrence");
		plain = order == 0;
	}
	if (plain != 0) {
		word = strdup("exception");
		if (word == NULL) {
			mj_free(copy);
			return ENOMEM;
		}
		free(type->text);
		type->text = word;
	}

	/* The turn's name is on the clock of the series. */
	account = ol_worker_account(search->worker);
	memset(&where, 0, sizeof(where));
	where.stream = search->stream;
	where.address = account->address;
	where.series_start = &search->series->event->start;
	error = cg_event_read(copy, &where, item);
	mj_free(copy);
	if (error != 0)
		return error;
	if (plain != 0)
		(*item)->kind = CE_ITEM_TURN;

	/* Succeeded: the caller owns the item. */
	return 0;
}

/* Whether an element is the turn looked for.  One that cannot be read is not. */
static int
turn_named(
	struct turn_search *search,
	struct mj_value *element,
	int *named)
{
	struct ce_item *item;
	int order;
	int error;

	*named = 0;
	item = NULL;
	error = turn_read(search, element, &item);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;
	order = 1;
	if (item->kind == CE_ITEM_CHANGE || item->kind == CE_ITEM_TURN)
		order = strcmp(item->event->original, search->original);
	*named = order == 0;
	ce_item_free(item);

	/* Succeeded: named says whether it is. */
	return 0;
}

/* Fills there with an element that is the turn; TURN_NEXT when it is not. */
static unsigned
turn_take(
	struct turn_search *search,
	struct mj_value *element,
	struct cs_there *there,
	struct ol_outcome *outcome)
{
	struct cg_head head;
	struct ce_item *item;
	struct mj_value *raw;
	char id[CE_ITEM_ID_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char *text;
	int named;
	int error;

	error = turn_named(search, element, &named);
	if (error != 0) {
		cg_end(outcome, OL_FAILED, "");
		return CG_TURN_UNKNOWN;
	}
	if (named == 0)
		return TURN_NEXT;

	/* The turn's record and key, and the service's words of it. */
	item = NULL;
	raw = NULL;
	text = NULL;
	error = cg_event_head(element, &head);
	if (error == 0)
		error = ce_item_id(head.id, id);
	if (error == 0)
		error = ol_key(key, sizeof(key), search->stream, id);
	if (error == 0)
		error = turn_read(search, element, &item);
	if (error == 0)
		error = cs_json_copy(element, &raw);
	if (error == 0) {
		text = strdup(key);
		if (text == NULL)
			error = ENOMEM;
	}
	if (error != 0) {
		ce_item_free(item);
		mj_free(raw);
		cg_end(outcome, OL_BROKEN, "");
		if (error == ENOMEM)
			cg_end(outcome, OL_FAILED, "");
		return CG_TURN_UNKNOWN;
	}
	free(there->key);
	there->key = text;
	there->item = item;
	there->raw = raw;

	/* Succeeded: there holds the turn. */
	return CG_TURN_FOUND;
}

/*
 * Whether the master names the turn's day as removed: "OID.<id>.<date>",
 * where the date is the turn's day on the series' clock.
 */
static int
turn_date_removed(
	const struct turn_search *search,
	const struct mj_value *list)
{
	const struct mj_value *entry;
	const char *dot;
	char date[16];
	size_t length;
	int order;

	if (list == NULL || list->type != MJ_ARRAY)
		return 0;
	(void)snprintf(date, sizeof(date), "%04u-%02u-%02u", (unsigned)search->clock.year % 10000U,
		       (unsigned)search->clock.month % 100U, (unsigned)search->clock.day % 100U);
	for (entry = list->child; entry != NULL; entry = entry->next) {
		if (entry->type != MJ_STRING || entry->text == NULL)
			continue;
		dot = strrchr(entry->text, '.');
		if (dot == NULL)
			continue;
		length = strlen(dot + 1);
		if (length != 10U)
			continue;
		order = strcmp(dot + 1, date);
		if (order == 0)
			return 1;
	}

	/* Succeeded: the day is not named. */
	return 0;
}

/*
 * The name of the turn an entry "OID.<id>.<YYYY-MM-DD>" removes, on the clock
 * of its series; EINVAL for an entry of another shape.
 */
static int
turn_cancelled_name(
	const struct mj_value *entry,
	const struct ce_item *series,
	char name[CE_NAME_ROOM])
{
	struct ce_time clock;
	const char *dot;
	char date[CE_NAME_ROOM];
	size_t length;
	int all_day;
	int error;

	/* The date after the last dot: ten characters, two of them dashes. */
	if (entry->type != MJ_STRING || entry->text == NULL)
		return EINVAL;
	dot = strrchr(entry->text, '.');
	if (dot == NULL)
		return EINVAL;
	length = strlen(dot + 1);
	if (length != 10U || dot[5] != '-' || dot[8] != '-')
		return EINVAL;
	(void)snprintf(date, sizeof(date), "%.4s%.2s%.2s", dot + 1, dot + 6, dot + 9);
	error = ce_name_read(date, &clock, &all_day);
	if (error != 0)
		return EINVAL;

	/* Its turn starts at the time the series does. */
	if (series->event->start.all_day == 0) {
		clock.hour = series->event->start.clock.hour;
		clock.minute = series->event->start.clock.minute;
		clock.second = series->event->start.clock.second;
	}
	error = ce_name_of(&clock, series->event->start.all_day, name);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the name is written. */
	return 0;
}

/* Whether a series repeats by the year, or in a way the table cannot tell. */
static int
turn_yearly(
	const struct ce_item *series)
{
	const char *found;
	size_t at;

	if (series->partly != 0)
		return 1;
	for (at = 0; at < series->rule_count; at++) {
		found = strstr(series->rules[at], "FREQ=YEARLY");
		if (found != NULL)
			return 1;
	}

	/* Succeeded: it repeats more often. */
	return 0;
}
