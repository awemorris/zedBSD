/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The events of one calendar kept by Microsoft Graph, page by page.
 *
 * A calendar's events are asked for as a calendar view over three years, from
 * the first of the same month a year before: the service spreads each series
 * into its turns there.  The first round reads the whole view as a delta and
 * the later ones only what changed, with the link the service gave.  A turn
 * has its time only, so the master of its series is asked for and put into the
 * same page as the turn, once a calendar a round.  A master in a page is asked
 * for in the same way, because only that reply names its removed turns, and so
 * is the master of a removed turn that the table knows.  Where the service has
 * no delta for a calendar, the calendar is marked to be read whole now and then.
 *
 * A page is given whole or not at all: a request for a master that fails
 * fails the page, which is then asked for again.  A page too large to take is
 * asked for again with fewer items.
 */

#include "userland/desktop/calendarsync/graph.h"

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/libonline/link.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The mark of a calendar read whole: no request answers it. */
#define CG_MARK_POLL		"poll"

/* The version of the scope's text. */
#define CG_SCOPE_VERSION	"v1"

/* How long the view is: a year behind and two ahead. */
#define CG_YEARS_BEHIND		1
#define CG_YEARS_AHEAD		2

/* The items one page is asked to hold, and fewer when it is too large. */
#define CG_SIZE_COUNT		3U

/* A master the round has seen: its start, or that the service has none. */
struct cg_master {
	char *id;
	struct ce_when start;
	int gone;
};

/* What one round of one calendar remembers, by the master's id. */
struct cg_seen {
	struct cg_master *masters;
	size_t count;
	size_t room;
	size_t size_at;		/* the page size the round has come down to */
	char *mark;		/* the mark of the page asked for last, or NULL */
};

/* The page being built: one slot for each element, then the masters fetched. */
struct cg_build {
	struct cs_stream *stream;
	struct cg_seen *seen;
	const char *address;
	struct ol_item *items;
	size_t count;
	size_t room;
	unsigned skipped;
};

static const unsigned cg_sizes[CG_SIZE_COUNT] = { 100U, 25U, 5U };

static struct cg_seen *seen_of(struct cs_stream *stream);
static int seen_page(struct cg_seen *seen, const char *mark);
static void seen_forget(struct cg_seen *seen);
static struct cg_master *seen_find(struct cg_seen *seen, const char *id, size_t *place);
static int seen_add(struct cg_seen *seen, const char *id, const struct ce_when *start);
static unsigned first_delta_classify(const struct ol_call *call, const struct ol_reply *reply, const char *word, unsigned kind);
static int view_url(const struct cs_stream *stream, int delta, unsigned most, char **url);
static void page_request(struct cs_stream *stream, struct cg_seen *seen, const char *mark, char **url, int *poll_now, struct mj_value **root, struct ol_outcome *outcome);
static int page_marks(struct mj_value *root, const char *url, const char *base, struct ol_page *page);
static void page_elements(struct cg_build *build, struct mj_value *value, struct ol_outcome *outcome);
static int element_first(struct cg_build *build, struct mj_value *element, size_t at);
static void element_rest(struct cg_build *build, struct mj_value *element, size_t at, struct ol_outcome *outcome);
static void removed_turn(struct cg_build *build, const char *id, struct ol_outcome *outcome);
static int table_item(struct cg_build *build, const char *key, struct ce_item **item);
static void master_fetch(struct cg_build *build, const char *id, struct ol_outcome *outcome);
static int master_read(struct cg_build *build, struct mj_value *json, const char *id);
static int master_gone(struct cg_build *build, const char *id);
static int build_item(struct cg_build *build, struct mj_value *json, const struct ce_when *series_start, size_t at, struct ce_item **made);
static int build_gone(struct cg_build *build, const char *id, size_t at);
static int build_room(struct cg_build *build, size_t at);
static void build_compact(struct cg_build *build);
static void build_clear(struct cg_build *build);
static int mode_poll_extra(struct cs_stream *stream, struct ol_batch **extra);
static void outcome_end(struct ol_outcome *outcome, unsigned kind, int error);

/*
 * Gives the text that names the days a calendar is read for now, and those
 * days.
 *
 * now is in seconds; from and to are YYYYMMDD, to being the last day.
 */
int
cg_scope(
	const struct ce_calendar *calendar,
	int64_t now,
	char *text,
	size_t room,
	char from[9],
	char to[9])
{
	struct tm clock;
	struct tm last;
	time_t seconds;
	time_t end;
	int written;

	(void)calendar;

	/* The month of now, in UTC. */
	seconds = (time_t)now;
	memset(&clock, 0, sizeof(clock));
	(void)gmtime_r(&seconds, &clock);

	/* From the first of this month a year behind to the day before it two years ahead. */
	(void)snprintf(from, 9U, "%04u%02u01", (unsigned)(clock.tm_year + 1900 - CG_YEARS_BEHIND) % 10000U,
		       (unsigned)(clock.tm_mon + 1) % 100U);
	memset(&last, 0, sizeof(last));
	last.tm_year = clock.tm_year + CG_YEARS_AHEAD;
	last.tm_mon = clock.tm_mon;
	last.tm_mday = 1;
	end = timegm(&last) - 1;
	(void)gmtime_r(&end, &last);
	(void)snprintf(to, 9U, "%04u%02u%02u", (unsigned)(last.tm_year + 1900) % 10000U,
		       (unsigned)(last.tm_mon + 1) % 100U, (unsigned)last.tm_mday % 100U);

	/* The scope changes with the month, and the calendar is then read whole. */
	written = snprintf(text, room, "%s;%s;%s", CG_SCOPE_VERSION, from, to);
	if (written < 0 || (size_t)written >= room)
		return EMSGSIZE;

	/* Succeeded: the text and the days. */
	return 0;
}

/*
 * Fetches one page of a calendar's events (ol_page_fn).
 *
 * The context is the struct cs_stream of the calendar.  The caller releases
 * the page's items, marks and extra commit.
 */
void
cg_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct cs_stream *stream;
	struct cg_seen *seen;
	struct cg_build build;
	struct mj_value *root;
	struct mj_value *value;
	const struct ol_account *account;
	char *url;
	int poll_now;
	int same;
	int error;

	(void)whole;

	/* Nothing is given until the page is whole. */
	memset(page, 0, sizeof(*page));
	stream = context;
	root = NULL;
	url = NULL;
	poll_now = 0;

	/* A calendar read whole has nothing to ask for between its rounds. */
	same = 1;
	if (mark != NULL)
		same = strcmp(mark, CG_MARK_POLL);
	if (mark != NULL && same == 0) {
		page->done = strdup(CG_MARK_POLL);
		if (page->done == NULL) {
			outcome_end(outcome, OL_FAILED, ENOMEM);
			return;
		}
		outcome_end(outcome, OL_DONE, 0);
		return;
	}

	/* The page as the service gives it. */
	seen = seen_of(stream);
	if (seen == NULL) {
		outcome_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	error = seen_page(seen, mark);
	if (error != 0) {
		outcome_end(outcome, OL_FAILED, error);
		return;
	}
	page_request(stream, seen, mark, &url, &poll_now, &root, outcome);
	if (outcome->kind != OL_DONE)
		goto out;

	/* The next page or the link for later changes. */
	error = page_marks(root, url, stream->base, page);
	if (error == ENOMEM) {
		outcome_end(outcome, OL_FAILED, error);
		goto out;
	}
	if (error != 0) {
		outcome_end(outcome, OL_BROKEN, error);
		goto out;
	}

	/* The elements as items, with the masters their turns need. */
	value = mj_get(root, "value");
	if (value == NULL || value->type != MJ_ARRAY) {
		outcome_end(outcome, OL_BROKEN, EINVAL);
		goto out;
	}
	account = ol_worker_account(stream->worker);
	memset(&build, 0, sizeof(build));
	build.stream = stream;
	build.seen = seen;
	build.address = account->address;
	page_elements(&build, value, outcome);
	if (outcome->kind != OL_DONE) {
		build_clear(&build);
		goto out;
	}

	/* A calendar found without a delta is marked in the same commit. */
	if (poll_now) {
		error = mode_poll_extra(stream, &page->extra);
		if (error != 0) {
			build_clear(&build);
			outcome_end(outcome, OL_FAILED, error);
			goto out;
		}
	}
	/* Only the filled slots are given, in their order. */
	build_compact(&build);
	page->items = build.items;
	page->count = build.count;
	page->skipped = build.skipped;

out:
	mj_free(root);
	free(url);

	/* A page that failed gives nothing, so it is asked for again. */
	if (outcome->kind != OL_DONE) {
		free(page->next);
		free(page->done);
		ol_batch_free(page->extra);
		memset(page, 0, sizeof(*page));
	}
}

/*
 * Releases what the pages of one round of a calendar remembered.
 */
void
cg_page_end(
	struct cs_stream *stream)
{
	struct cg_seen *seen;

	/* A round without pages remembered nothing. */
	seen = stream->seen;
	if (seen == NULL)
		return;

	/* The masters, the mark and the list. */
	seen_forget(seen);
	free(seen->masters);
	free(seen->mark);
	free(seen);
	stream->seen = NULL;
}

/* Gives what the round remembers, made at its first page. */
static struct cg_seen *
seen_of(
	struct cs_stream *stream)
{
	/* Made once a round. */
	if (stream->seen == NULL)
		stream->seen = calloc(1U, sizeof(struct cg_seen));

	/* Succeeded: NULL only without memory. */
	return stream->seen;
}

/*
 * Notes the mark of the page asked for.  A page asked for again, or a round
 * that starts again from the beginning, forgets the masters: theirs are not in
 * the table with the pages to come, so they are asked for again.
 */
static int
seen_page(
	struct cg_seen *seen,
	const char *mark)
{
	int different;

	/* Forgets for a start from the beginning or the same page again. */
	different = 1;
	if (mark != NULL && seen->mark != NULL)
		different = strcmp(seen->mark, mark);
	if (mark == NULL || different == 0)
		seen_forget(seen);

	/* The mark asked for now. */
	free(seen->mark);
	seen->mark = NULL;
	if (mark != NULL) {
		seen->mark = strdup(mark);
		if (seen->mark == NULL)
			return ENOMEM;
	}

	/* Succeeded: the masters stand for the pages before this one. */
	return 0;
}

/* Forgets every master. */
static void
seen_forget(
	struct cg_seen *seen)
{
	size_t at;

	/* Their ids; the list keeps its room. */
	for (at = 0; at < seen->count; at++)
		free(seen->masters[at].id);
	seen->count = 0U;
}

/* Finds a master by its id; *place is where it is or would go. */
static struct cg_master *
seen_find(
	struct cg_seen *seen,
	const char *id,
	size_t *place)
{
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Halves the ordered list. */
	low = 0U;
	high = seen->count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		order = strcmp(seen->masters[middle].id, id);
		if (order == 0) {
			*place = middle;
			return &seen->masters[middle];
		}
		if (order < 0)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Succeeded: not seen, and where it would go. */
	*place = low;
	return NULL;
}

/* Remembers a master's start, or that the service has none (start NULL). */
static int
seen_add(
	struct cg_seen *seen,
	const char *id,
	const struct ce_when *start)
{
	struct cg_master *masters;
	struct cg_master *master;
	size_t place;
	size_t room;
	char *copy;

	/* One already there takes the newer word. */
	master = seen_find(seen, id, &place);
	if (master == NULL) {
		if (seen->count == seen->room) {
			room = seen->room * 2U + 16U;
			masters = realloc(seen->masters, room * sizeof(*masters));
			if (masters == NULL)
				return ENOMEM;
			seen->masters = masters;
			seen->room = room;
		}
		copy = strdup(id);
		if (copy == NULL)
			return ENOMEM;
		memmove(&seen->masters[place + 1U], &seen->masters[place], (seen->count - place) * sizeof(*masters));
		seen->count++;
		master = &seen->masters[place];
		memset(master, 0, sizeof(*master));
		master->id = copy;
	}
	master->gone = 1;
	if (start != NULL) {
		master->start = *start;
		master->gone = 0;
	}

	/* Succeeded: it is remembered. */
	return 0;
}

/* Says that the first delta's address may not exist for a calendar. */
static unsigned
first_delta_classify(
	const struct ol_call *call,
	const struct ol_reply *reply,
	const char *word,
	unsigned kind)
{
	(void)call;
	(void)word;

	/* A refusal of the address is not the service's failure. */
	if (reply->status == 400 || reply->status == 404 || reply->status == 405 || reply->status == 501)
		return OL_REFUSED;

	/* Succeeded: as the session saw it. */
	return kind;
}

/* Makes the first address of a calendar's view, as a delta or whole. */
static int
view_url(
	const struct cs_stream *stream,
	int delta,
	unsigned most,
	char **url)
{
	const struct ce_calendar *calendar;
	char calendar_path[CE_CALENDAR_ID_MAX * 3U + 32U];
	char encoded[CE_CALENDAR_ID_MAX * 3U + 1U];
	char scope[32];
	char from[9];
	char to[9];
	char top[32];
	struct tm end;
	time_t seconds;
	const char *suffix;
	size_t length;
	char *made;
	int written;
	int error;

	/* The days, and the day after the last. */
	calendar = stream->calendar;
	error = cg_scope(calendar, stream->now, scope, sizeof(scope), from, to);
	if (error != 0)
		return error;
	memset(&end, 0, sizeof(end));
	end.tm_year = ((to[0] - '0') * 1000 + (to[1] - '0') * 100 + (to[2] - '0') * 10 + (to[3] - '0')) - 1900;
	end.tm_mon = (to[4] - '0') * 10 + (to[5] - '0') - 1;
	end.tm_mday = (to[6] - '0') * 10 + (to[7] - '0') + 1;
	seconds = timegm(&end);
	(void)gmtime_r(&seconds, &end);

	/* The main calendar has its own address; another is named by its id. */
	(void)snprintf(calendar_path, sizeof(calendar_path), "%s", "/me");
	if (!calendar->first) {
		error = ol_link_encode(calendar->id, encoded, sizeof(encoded));
		if (error != 0)
			return error;
		(void)snprintf(calendar_path, sizeof(calendar_path), "/me/calendars/%s", encoded);
	}

	/* A whole view tells its page size in the address too. */
	suffix = "/delta";
	top[0] = '\0';
	if (!delta) {
		suffix = "";
		(void)snprintf(top, sizeof(top), "&$top=%u", most);
	}

	/* The window of the view. */
	length = strlen(stream->base) + strlen(calendar_path) + 128U;
	made = malloc(length);
	if (made == NULL)
		return ENOMEM;
	written = snprintf(made, length, "%s%s/calendarView%s?startDateTime=%.4s-%.2s-%.2sT00:00:00Z&endDateTime=%04d-%02d-%02dT00:00:00Z%s",
			   stream->base, calendar_path, suffix, from, from + 4, from + 6,
			   end.tm_year + 1900, end.tm_mon + 1, end.tm_mday, top);
	if (written < 0 || (size_t)written >= length) {
		free(made);
		return EMSGSIZE;
	}

	/* Succeeded: the caller owns the address. */
	*url = made;
	return 0;
}

/*
 * Asks for one page: the mark's link, or the first address.  A calendar whose
 * delta address is refused is read whole (*poll_now), and a page too large is
 * asked for with fewer items.
 */
static void
page_request(
	struct cs_stream *stream,
	struct cg_seen *seen,
	const char *mark,
	char **url,
	int *poll_now,
	struct mj_value **root,
	struct ol_outcome *outcome)
{
	cg_classify_fn *classify;
	const struct ce_calendar *calendar;
	unsigned flags;
	unsigned most;
	int delta;
	int error;

	/* Which address: the link given before, or the first of this calendar. */
	calendar = stream->calendar;
	delta = calendar->mode == CE_MODE_DELTA;
	for (;;) {
		most = cg_sizes[seen->size_at];
		flags = 0U;
		classify = NULL;
		free(*url);
		*url = NULL;
		if (mark != NULL) {
			flags = OL_CALL_MARK;
			*url = strdup(mark);
			error = 0;
			if (*url == NULL)
				error = ENOMEM;
		} else {
			error = view_url(stream, delta, most, url);
			if (delta && !calendar->first)
				classify = first_delta_classify;
		}
		if (error != 0) {
			outcome_end(outcome, OL_FAILED, error);
			return;
		}
		cg_get_classified(stream->worker, *url, flags, most, classify, root, outcome);

		/* A calendar without a delta address is read whole instead. */
		if (classify != NULL && outcome->kind == OL_REFUSED &&
		    (outcome->status == 400 || outcome->status == 404 || outcome->status == 405 || outcome->status == 501)) {
			delta = 0;
			*poll_now = 1;
			continue;
		}

		/* A reply too large or cut short is asked for again, smaller. */
		if (outcome->kind == OL_BROKEN && outcome->status >= 200 && outcome->status <= 299 &&
		    seen->size_at + 1U < CG_SIZE_COUNT) {
			seen->size_at++;
			continue;
		}

		/* Succeeded or failed: the outcome says. */
		return;
	}
}

/* Takes the page's mark: the next page's link, the later changes' link, or "poll". */
static int
page_marks(
	struct mj_value *root,
	const char *url,
	const char *base,
	struct ol_page *page)
{
	struct mj_value *link;
	const char *delta;
	char **mark;
	int same;

	/* The next page first; the last page gives the link of changes. */
	mark = &page->next;
	link = mj_get(root, "@odata.nextLink");
	if (link == NULL) {
		mark = &page->done;
		link = mj_get(root, "@odata.deltaLink");
	}

	/* A view read whole ends without a link; a delta cannot. */
	if (link == NULL) {
		delta = strstr(url, "/calendarView/delta");
		if (delta != NULL)
			return EINVAL;
		page->done = strdup(CG_MARK_POLL);
		if (page->done == NULL)
			return ENOMEM;
		return 0;
	}

	/* A link to another server is not followed. */
	if (link->type != MJ_STRING || link->text == NULL)
		return EINVAL;
	same = ol_link_same_server(link->text, base);
	if (!same)
		return EINVAL;
	*mark = strdup(link->text);
	if (*mark == NULL)
		return ENOMEM;

	/* Succeeded: the link is kept as it is. */
	return 0;
}

/* Reads a page's elements: the removed first, then the rest with their masters. */
static void
page_elements(
	struct cg_build *build,
	struct mj_value *value,
	struct ol_outcome *outcome)
{
	struct mj_value *element;
	size_t at;
	int error;

	/* One slot for each element, in the page's order, so the later of two wins. */
	at = 0U;
	for (element = value->child; element != NULL; element = element->next) {
		error = element_first(build, element, at);
		if (error != 0) {
			outcome_end(outcome, OL_FAILED, error);
			return;
		}
		at++;
	}

	/* The turns and the single events, with their masters. */
	at = 0U;
	for (element = value->child; element != NULL; element = element->next) {
		element_rest(build, element, at, outcome);
		if (outcome->kind != OL_DONE)
			return;
		at++;
	}
}

/* Takes a removed element; a removed master of a series is remembered as gone. */
static int
element_first(
	struct cg_build *build,
	struct mj_value *element,
	size_t at)
{
	struct cg_head head;
	struct ce_item *item;
	char key[CE_ITEM_SERIES_MAX + 1U];
	char item_id[CE_ITEM_ID_ROOM];
	unsigned kind;
	int error;

	/* Keeps the slot even when nothing comes into it. */
	error = build_room(build, at);
	if (error != 0)
		return error;

	/* An element without a usable id is left out. */
	error = cg_event_head(element, &head);
	if (error != 0) {
		build->skipped++;
		return 0;
	}

	/* Only the removed are taken now; the rest need their masters. */
	if (!head.removed)
		return 0;
	error = build_gone(build, head.id, at);
	if (error != 0)
		return error;

	/* A master the table knows is not asked for, however many turns go with it. */
	kind = 0U;
	error = ce_item_id(head.id, item_id);
	if (error == 0)
		error = ol_key(key, sizeof(key), build->stream->calendar->stream, item_id);
	if (error != 0)
		return 0;
	item = NULL;
	error = table_item(build, key, &item);
	if (item != NULL)
		kind = item->kind;
	ce_item_free(item);
	if (error == 0 && kind == CE_ITEM_SERIES)
		error = seen_add(build->seen, head.id, NULL);

	/* Succeeded or out of memory. */
	return error;
}

/* Takes a single event or a turn, asking for its master when it was not seen. */
static void
element_rest(
	struct cg_build *build,
	struct mj_value *element,
	size_t at,
	struct ol_outcome *outcome)
{
	struct cg_master *master;
	struct cg_head head;
	struct ce_item *item;
	const struct ce_when *start;
	size_t place;
	int error;

	/* An unreadable head was counted. */
	error = cg_event_head(element, &head);
	if (error != 0)
		return;

	/* A turn taken out of a series changes its master's removed turns. */
	if (head.removed) {
		removed_turn(build, head.id, outcome);
		return;
	}

	/* A master as a page tells it has no removed turns: it is asked for. */
	if (head.series) {
		master = seen_find(build->seen, head.id, &place);
		if (master == NULL)
			master_fetch(build, head.id, outcome);
		return;
	}

	/* A turn needs its series. */
	start = NULL;
	if (head.master != NULL) {
		master = seen_find(build->seen, head.master, &place);
		if (master == NULL) {
			master_fetch(build, head.master, outcome);
			if (outcome->kind != OL_DONE)
				return;
			master = seen_find(build->seen, head.master, &place);
		}

		/* A turn of a series the service does not have goes with it. */
		if (master == NULL || master->gone) {
			error = build_gone(build, head.id, at);
			if (error != 0)
				outcome_end(outcome, OL_FAILED, error);
			return;
		}
		start = &master->start;
	}

	/* The event itself. */
	item = NULL;
	error = build_item(build, element, start, at, &item);
	ce_item_free(item);
	if (error != 0)
		outcome_end(outcome, OL_FAILED, error);
}

/*
 * Asks for the master of the series a removed element belonged to, when the
 * table's record of it names one.
 */
static void
removed_turn(
	struct cg_build *build,
	const char *id,
	struct ol_outcome *outcome)
{
	struct cg_master *master;
	struct ce_item *turn;
	struct ce_item *series;
	const char *master_id;
	char key[CE_ITEM_SERIES_MAX + 1U];
	char item_id[CE_ITEM_ID_ROOM];
	size_t place;
	int error;

	/* The record of the element, and of the series it names. */
	error = ce_item_id(id, item_id);
	if (error == 0)
		error = ol_key(key, sizeof(key), build->stream->calendar->stream, item_id);
	if (error != 0)
		return;
	turn = NULL;
	series = NULL;
	error = table_item(build, key, &turn);
	if (error == 0 && turn != NULL && turn->series != NULL)
		error = table_item(build, turn->series, &series);
	ce_item_free(turn);
	if (error != 0) {
		outcome_end(outcome, OL_FAILED, error);
		return;
	}

	/* A master not asked for yet this round, nor known to be gone. */
	master_id = NULL;
	if (series != NULL && series->kind == CE_ITEM_SERIES)
		master_id = series->event->id;
	if (master_id != NULL && master_id[0] != '\0') {
		master = seen_find(build->seen, master_id, &place);
		if (master == NULL)
			master_fetch(build, master_id, outcome);
	}
	ce_item_free(series);
}

/*
 * The table's record under a key; *item is NULL when there is none that can be
 * read.  ENOMEM.
 */
static int
table_item(
	struct cg_build *build,
	const char *key,
	struct ce_item **item)
{
	struct ol_db *db;
	void *value;
	size_t length;
	int gone;
	int error;

	*item = NULL;
	db = ol_worker_db(build->stream->worker);
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(db, key, &value, &length, &gone);
	if (error == 0)
		error = ce_item_read(value, length, item);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;

	/* Succeeded: the record, or none. */
	return 0;
}

/* Asks for the master of a series and puts it into the page. */
static void
master_fetch(
	struct cg_build *build,
	const char *id,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	char *url;
	char encoded[CE_ITEM_ID_MAX * 3U + 1U];
	size_t length;
	int error;

	/* The id as it stands in an address; one too long is treated as missing. */
	error = ol_link_encode(id, encoded, sizeof(encoded));
	if (error != 0) {
		error = master_gone(build, id);
		build->skipped++;
		if (error != 0)
			outcome_end(outcome, OL_FAILED, error);
		return;
	}
	length = strlen(build->stream->base) + strlen(encoded) + sizeof(CG_EVENT_ADDRESS);
	url = malloc(length);
	if (url == NULL) {
		outcome_end(outcome, OL_FAILED, ENOMEM);
		return;
	}
	(void)snprintf(url, length, CG_EVENT_ADDRESS, build->stream->base, encoded);

	/* One request; a master the service no longer has leaves with its turns. */
	root = NULL;
	cg_get(build->stream->worker, url, 0U, cg_sizes[build->seen->size_at], &root, outcome);
	free(url);
	if (outcome->kind == OL_MISSING || outcome->status == 404 || outcome->status == 410) {
		mj_free(root);
		error = master_gone(build, id);
		if (error != 0) {
			outcome_end(outcome, OL_FAILED, error);
			return;
		}
		outcome_end(outcome, OL_DONE, 0);
		return;
	}
	if (outcome->kind != OL_DONE) {
		mj_free(root);
		return;
	}

	/* The master as an item of the page. */
	error = master_read(build, root, id);
	mj_free(root);
	if (error != 0)
		outcome_end(outcome, OL_FAILED, error);
}

/* Takes a fetched master; one that cannot be read is treated as missing. */
static int
master_read(
	struct cg_build *build,
	struct mj_value *json,
	const char *id)
{
	struct ce_item *item;
	size_t at;
	int error;

	/* A new slot after those of the page's elements. */
	at = build->count;
	error = build_room(build, at);
	if (error != 0)
		return error;
	item = NULL;
	error = build_item(build, json, NULL, at, &item);
	if (error != 0)
		return error;
	if (item == NULL) {
		error = master_gone(build, id);
		return error;
	}
	error = seen_add(build->seen, id, &item->event->start);
	ce_item_free(item);

	/* Succeeded or out of memory. */
	return error;
}

/* Remembers a missing master and puts it into the page as gone. */
static int
master_gone(
	struct cg_build *build,
	const char *id)
{
	size_t at;
	int error;

	/* Remembered, so it is not asked for again this round. */
	error = seen_add(build->seen, id, NULL);
	if (error != 0)
		return error;
	at = build->count;
	error = build_room(build, at);
	if (error != 0)
		return error;
	error = build_gone(build, id, at);

	/* Succeeded or out of memory. */
	return error;
}

/*
 * Reads one element into a slot.  An element that cannot be kept is counted and
 * leaves the slot empty; *made is the item read, which the caller frees.
 */
static int
build_item(
	struct cg_build *build,
	struct mj_value *json,
	const struct ce_when *series_start,
	size_t at,
	struct ce_item **made)
{
	struct cg_where where;
	struct cg_head head;
	struct ce_item *item;
	char id[CE_ITEM_ID_ROOM];
	char *text;
	char *copy;
	size_t length;
	int error;

	/* Nothing is made unless the element is kept. */
	*made = NULL;
	where.stream = build->stream->calendar->stream;
	where.address = build->address;
	where.series_start = series_start;
	error = cg_event_head(json, &head);
	if (error == 0)
		error = ce_item_id(head.id, id);
	item = NULL;
	if (error == 0)
		error = cg_event_read(json, &where, &item);
	text = NULL;
	length = 0U;
	if (error == 0)
		error = ce_item_write(item, &text, &length);
	if (error != 0) {
		ce_item_free(item);
		if (error == ENOMEM)
			return ENOMEM;
		build->skipped++;
		return 0;
	}

	/* The slot takes the id and the text. */
	copy = strdup(id);
	if (copy == NULL) {
		free(text);
		ce_item_free(item);
		return ENOMEM;
	}
	build->items[at].id = copy;
	build->items[at].value = text;
	build->items[at].length = length;
	*made = item;

	/* Succeeded: the slot is filled. */
	return 0;
}

/* Puts an item the service has no more into a slot. */
static int
build_gone(
	struct cg_build *build,
	const char *id,
	size_t at)
{
	char short_id[CE_ITEM_ID_ROOM];
	char *copy;
	int error;

	/* The name it has in the table. */
	error = ce_item_id(id, short_id);
	if (error != 0) {
		build->skipped++;
		return 0;
	}
	copy = strdup(short_id);
	if (copy == NULL)
		return ENOMEM;
	build->items[at].id = copy;
	build->items[at].gone = 1;

	/* Succeeded: the slot says it is gone. */
	return 0;
}

/* Makes slot at exist and be the last one at most. */
static int
build_room(
	struct cg_build *build,
	size_t at)
{
	struct ol_item *items;
	size_t room;

	/* Slots are taken in order. */
	if (at < build->count)
		return 0;
	if (at >= build->room) {
		room = build->room * 2U + 128U;
		items = realloc(build->items, room * sizeof(*items));
		if (items == NULL)
			return ENOMEM;
		build->items = items;
		build->room = room;
	}
	memset(&build->items[at], 0, sizeof(build->items[at]));
	build->count = at + 1U;

	/* Succeeded: the slot is there, empty. */
	return 0;
}

/* Moves the filled slots down over the empty ones. */
static void
build_compact(
	struct cg_build *build)
{
	size_t at;
	size_t kept;

	/* An element left out has no id in its slot. */
	kept = 0U;
	for (at = 0; at < build->count; at++) {
		if (build->items[at].id == NULL)
			continue;
		build->items[kept] = build->items[at];
		kept++;
	}
	build->count = kept;
}

/* Releases a page not given. */
static void
build_clear(
	struct cg_build *build)
{
	size_t at;

	/* Each slot's id and text, then the slots. */
	for (at = 0; at < build->count; at++) {
		free(build->items[at].id);
		free(build->items[at].value);
	}
	free(build->items);
	build->items = NULL;
	build->count = 0U;
}

/* Makes the commit that marks a calendar as read whole. */
static int
mode_poll_extra(
	struct cs_stream *stream,
	struct ol_batch **extra)
{
	struct ce_calendar record;
	struct ol_db *db;
	struct ol_batch *batch;
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	char *text;
	size_t text_length;
	int error;

	/* The record as the table has it now. */
	db = ol_worker_db(stream->worker);
	(void)snprintf(key, sizeof(key), "k/cal/%s", stream->calendar->stream);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	error = ce_calendar_read(value, length, &record);
	free(value);
	if (error == ENOMEM)
		return ENOMEM;
	if (error != 0)
		return 0;

	/* The same record with the other mode. */
	record.mode = CE_MODE_POLL;
	text = NULL;
	text_length = 0U;
	error = ce_calendar_write(&record, &text, &text_length);
	ce_calendar_clear(&record);
	if (error != 0)
		return error;
	batch = NULL;
	error = ol_batch_new(&batch);
	if (error == 0)
		error = ol_batch_put(batch, key, text, text_length);
	free(text);
	if (error != 0) {
		ol_batch_free(batch);
		return error;
	}

	/* Succeeded: the page's commit takes it. */
	*extra = batch;
	return 0;
}

/* Gives an outcome that is not a request's own, with errno for a failure here. */
static void
outcome_end(
	struct ol_outcome *outcome,
	unsigned kind,
	int error)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	if (kind == OL_FAILED)
		errno = error;
}
