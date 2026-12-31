/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages of one folder of Gmail, a page at a time, for ol_sync_run.
 *
 * The first reading takes the mailbox's history number, then the newest
 * messages of the folder whatever their age (stage A), then those of the last
 * ninety days (stage B).  After it the history of the whole mailbox, from that
 * number on, tells which messages changed, and each is looked at as it is now:
 * in the folder, or gone from it.  The service lists only ids, so each message
 * is asked for by itself; what was taken lately is kept (gmail-known.c).
 *
 * The marks, with the token of the service last as it may hold any byte (an
 * empty one of stage B asks for its first page):
 *
 *	1;B;<H>;<edge>.<pages>;<token>	stage B goes on
 *	1;H;<number>			the next changes start there
 *	1;D;<number>;<end>;<token>	the changes go on
 *
 * H and end are the history numbers the next changes start from once the
 * pages are through; edge is the time (seconds) stage B reaches back to.
 */

#include "userland/desktop/mailsync/gmail-internal.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The messages of one list page and the records of one history page. */
#define GM_LIST_PAGE		25U
#define GM_HISTORY_PAGE		50U

/* How far back stage B reaches, and the pages it has at most (10,000 messages). */
#define GM_FIRST_AGE		(90LL * 24LL * 3600LL)
#define GM_PAGES_MAX		400LL

/* The header fields of a message that are asked for. */
#define GM_METADATA		"format=metadata&metadataHeaders=From&metadataHeaders=To&metadataHeaders=Cc" \
				"&metadataHeaders=Subject&metadataHeaders=Message-ID&metadataHeaders=Content-Type" \
				"&metadataHeaders=Date"

/* The archive's search: what is in none of the service's places. */
#define GM_ARCHIVE_QUERY	"-in:inbox -in:sent -in:drafts -in:trash -in:spam -in:chats"

/* The room of a query and of a token written into a URL. */
#define GM_QUERY_ROOM		512U

/* What one page holds while it is put together. */
struct gm_reading {
	struct mail_line *line;
	const struct mb_folder *folder;
	struct ol_item *items;	/* one for each id */
	size_t count;
	size_t room;
	unsigned skipped;
};

/* One id of a page of changes and the newest record that names it. */
struct gm_changed {
	const char *id;		/* the reply's */
	int64_t record;
};

/* The ids of a page of changes, in the order they were first named. */
struct gm_changes {
	struct gm_changed *entries;
	size_t count;
	size_t room;
};

/* The parts of a mark. */
struct gm_mark {
	char kind;		/* 'B', 'H' or 'D'; 0: none, start over */
	int64_t history;	/* H of B; the start of H and D */
	int64_t end;		/* D */
	int64_t edge;		/* B */
	int64_t pages;		/* B */
	const char *token;	/* B and D; within the mark */
};

static void page_end(struct ol_outcome *outcome, unsigned kind);
static int mark_parse(const char *mark, struct gm_mark *parts);
static int number_take(const char **at, char after, int64_t *number);
static void first_page(struct gm_reading *reading, struct ol_page *page, struct ol_outcome *outcome);
static void more_page(struct gm_reading *reading, const struct gm_mark *parts, struct ol_page *page, struct ol_outcome *outcome);
static void history_page(struct gm_reading *reading, const struct gm_mark *parts, struct ol_page *page, struct ol_outcome *outcome);
static int list_url(struct gm_reading *reading, int64_t edge, const char *token, char *url, size_t room);
static void list_take(struct gm_reading *reading, const char *url, int64_t at_least, char **token, struct ol_outcome *outcome);
static void list_apply(struct gm_reading *reading, const char *id, int64_t at_least, struct ol_outcome *outcome);
static void profile_ask(struct gm_reading *reading, int64_t *history, struct ol_outcome *outcome);
static int changes_take(struct gm_changes *changes, struct mj_value *records);
static int change_add(struct gm_changes *changes, struct mj_value *message, int64_t record);
static void change_apply(struct gm_reading *reading, const struct gm_changed *changed, struct ol_outcome *outcome);
static struct ol_item *reading_find(const struct gm_reading *reading, const char *id);
static struct ol_item *reading_append(struct gm_reading *reading, const char *id);
static int reading_put(struct gm_reading *reading, const char *id, struct gm_message *message);
static int reading_gone(struct gm_reading *reading, const char *id);
static void reading_clear(struct gm_reading *reading);
static int mark_make(char **mark, const char *format, ...);

/*
 * One message as of the history number at_least or later: what is known, or
 * what the service tells.  On OL_DONE the caller clears message.  OL_MISSING
 * when the service has it no more; OL_BROKEN with the word GM_UNREADABLE when
 * what it tells of it cannot be read.
 */
void
gm_message_get(
	struct mail_line *line,
	const char *id,
	int64_t at_least,
	struct gm_message *message,
	struct ol_outcome *outcome)
{
	struct gm_state *state;
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	int64_t as_of;
	int error;

	/* What was taken lately serves when it is new enough. */
	memset(outcome, 0, sizeof(*outcome));
	state = line->state;
	error = gm_known_take(state->known, id, at_least, message);
	if (error == 0) {
		gm_outcome_end(outcome, OL_DONE, "");
		return;
	}
	if (error != ENOENT) {
		gm_outcome_end(outcome, OL_FAILED, "");
		return;
	}

	/* Else the service is asked for the fields the record holds. */
	error = gm_url(line, url, sizeof(url), GM_USER "/messages/%s?" GM_METADATA, id);
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		return;
	}
	root = NULL;
	gm_get(line, url, 0U, GM_COST_GET, &root, outcome);
	if (outcome->kind != OL_DONE)
		return;
	error = gm_message_read(root, message);
	mj_free(root);
	if (error == EINVAL) {
		gm_outcome_end(outcome, OL_BROKEN, GM_UNREADABLE);
		return;
	}
	if (error != 0) {
		gm_outcome_end(outcome, OL_FAILED, "");
		return;
	}

	/* It is kept with the changes it surely has. */
	as_of = at_least;
	if (message->history > as_of)
		as_of = message->history;
	gm_known_put(state->known, message, as_of);
}

/*
 * Fetches one page of a folder's messages (struct mail_remote's page, as
 * ol_page_fn).  Only on OL_DONE is page filled; what it holds is then the
 * caller's.
 */
void
gm_page(
	struct mail_line *line,
	const struct mb_folder *folder,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct gm_reading reading;
	struct gm_mark parts;
	int error;

	/* Nothing is held yet; a mark tells where to go on, so whole changes nothing. */
	(void)whole;
	memset(page, 0, sizeof(*page));
	memset(outcome, 0, sizeof(*outcome));
	memset(&reading, 0, sizeof(reading));
	reading.line = line;
	reading.folder = folder;

	/* A mark that cannot be read makes everything be read again. */
	error = mark_parse(mark, &parts);
	if (error != 0) {
		page_end(outcome, OL_MARK_GONE);
		return;
	}

	/* The page of this kind of mark. */
	switch (parts.kind) {
	case 'B':
		more_page(&reading, &parts, page, outcome);
		break;
	case 'H':
	case 'D':
		history_page(&reading, &parts, page, outcome);
		break;
	default:
		first_page(&reading, page, outcome);
		break;
	}

	/* A page that fails gives nothing. */
	if (outcome->kind != OL_DONE) {
		reading_clear(&reading);
		return;
	}
	page->items = reading.items;
	page->count = reading.count;
	page->skipped = reading.skipped;
}

/* Gives an outcome that is not a request's own. */
static void
page_end(
	struct ol_outcome *outcome,
	unsigned kind)
{
	gm_outcome_end(outcome, kind, "");
}

/* Reads a mark; no mark is kind 0.  EINVAL for one this version does not make. */
static int
mark_parse(
	const char *mark,
	struct gm_mark *parts)
{
	const char *at;
	int error;

	/* No mark starts over. */
	memset(parts, 0, sizeof(*parts));
	if (mark == NULL || mark[0] == '\0')
		return 0;

	/* The version and the kind. */
	if (mark[0] != '1' || mark[1] != ';' || mark[2] == '\0' || mark[3] != ';')
		return EINVAL;
	parts->kind = mark[2];
	at = mark + 4;

	/* The numbers of each kind, and the token. */
	switch (parts->kind) {
	case 'H':
		error = number_take(&at, '\0', &parts->history);
		break;
	case 'B':
		error = number_take(&at, ';', &parts->history);
		if (error == 0)
			error = number_take(&at, '.', &parts->edge);
		if (error == 0)
			error = number_take(&at, ';', &parts->pages);
		parts->token = at;
		break;
	case 'D':
		error = number_take(&at, ';', &parts->history);
		if (error == 0)
			error = number_take(&at, ';', &parts->end);
		parts->token = at;
		if (error == 0 && at[0] == '\0')
			error = EINVAL;
		break;
	default:
		error = EINVAL;
		break;
	}
	return error;
}

/* Reads a number of decimal digits and the byte after it, which must be after. */
static int
number_take(
	const char **at,
	char after,
	int64_t *number)
{
	const char *digit;
	int64_t value;

	/* At least one digit, not past what a number holds. */
	digit = *at;
	value = 0;
	if (*digit < '0' || *digit > '9')
		return EINVAL;
	while (*digit >= '0' && *digit <= '9') {
		if (value > (INT64_MAX - 9) / 10)
			return EINVAL;
		value = value * 10 + (*digit - '0');
		digit++;
	}

	/* The byte that ends it. */
	if (*digit != after)
		return EINVAL;
	if (after != '\0')
		digit++;
	*at = digit;
	*number = value;

	/* Succeeded: the number is read. */
	return 0;
}

/* The profile's history number, then the newest of the folder whatever their age (stage A). */
static void
first_page(
	struct gm_reading *reading,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char *token;
	int64_t history;
	int64_t edge;
	int error;

	/* The number the changes after this reading start from, asked before it. */
	history = 0;
	profile_ask(reading, &history, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* The newest messages of the folder. */
	error = list_url(reading, 0, "", url, sizeof(url));
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return;
	}
	token = NULL;
	list_take(reading, url, history, &token, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* More of them: stage B reads the last ninety days; else the folder is read. */
	if (token != NULL) {
		edge = mail_line_now(reading->line) - GM_FIRST_AGE;
		if (edge < 0)
			edge = 0;
		error = mark_make(&page->next, "1;B;%lld;%lld.0;", (long long)history, (long long)edge);
	} else {
		error = mark_make(&page->done, "1;H;%lld", (long long)history);
	}
	free(token);
	if (error != 0)
		page_end(outcome, OL_FAILED);
}

/* One page of stage B; an empty token asks for its first. */
static void
more_page(
	struct gm_reading *reading,
	const struct gm_mark *parts,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char *token;
	int error;

	/* The messages of the last ninety days, from where the mark says. */
	error = list_url(reading, parts->edge, parts->token, url, sizeof(url));
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return;
	}
	token = NULL;
	list_take(reading, url, parts->history, &token, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* The next page, or the folder is read. */
	if (token != NULL && parts->pages + 1 < GM_PAGES_MAX) {
		error = mark_make(&page->next, "1;B;%lld;%lld.%lld;%s", (long long)parts->history,
				  (long long)parts->edge, (long long)(parts->pages + 1), token);
	} else {
		error = mark_make(&page->done, "1;H;%lld", (long long)parts->history);
	}
	free(token);
	if (error != 0)
		page_end(outcome, OL_FAILED);
}

/* One page of the mailbox's history, and each message it names as it is now. */
static void
history_page(
	struct gm_reading *reading,
	const struct gm_mark *parts,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[GM_QUERY_ROOM];
	struct gm_changes changes;
	struct mj_value *root;
	struct mj_value *records;
	const char *name;
	const char *token;
	int64_t end;
	size_t at;
	int error;

	/* The records after the mark's number, from the mark's page. */
	encoded[0] = '\0';
	name = "";
	if (parts->kind == 'D') {
		name = "&pageToken=";
		error = gm_encode(parts->token, encoded, sizeof(encoded));
		if (error != 0) {
			page_end(outcome, OL_MARK_GONE);
			return;
		}
	}
	error = gm_url(reading->line, url, sizeof(url), GM_USER "/history?startHistoryId=%lld&maxResults=%u%s%s",
		       (long long)parts->history, GM_HISTORY_PAGE, name, encoded);
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return;
	}
	root = NULL;
	gm_get(reading->line, url, OL_CALL_MARK, GM_COST_HISTORY, &root, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* The changes end at the number the first page told. */
	end = parts->end;
	if (parts->kind == 'H') {
		error = ol_json_integer(root, "historyId", &end);
		if (error != 0 || end < 0) {
			mj_free(root);
			page_end(outcome, OL_BROKEN);
			return;
		}
	}

	/* Each message the records name, once. */
	memset(&changes, 0, sizeof(changes));
	records = ol_json_array(root, "history");
	error = changes_take(&changes, records);
	if (error != 0)
		page_end(outcome, OL_FAILED);
	for (at = 0U; at < changes.count && outcome->kind == OL_DONE; at++)
		change_apply(reading, &changes.entries[at], outcome);
	free(changes.entries);

	/* The next page, or the next changes' start. */
	if (outcome->kind == OL_DONE) {
		token = ol_json_text(root, "nextPageToken");
		if (token != NULL && token[0] != '\0')
			error = mark_make(&page->next, "1;D;%lld;%lld;%s", (long long)parts->history, (long long)end, token);
		else
			error = mark_make(&page->done, "1;H;%lld", (long long)end);
		if (error != 0)
			page_end(outcome, OL_FAILED);
	}
	mj_free(root);
}

/*
 * The URL of a list of the folder's messages: all of them, or with an edge,
 * those after it.
 */
static int
list_url(
	struct gm_reading *reading,
	int64_t edge,
	const char *token,
	char *url,
	size_t room)
{
	char query[GM_QUERY_ROOM];
	char search[GM_QUERY_ROOM];
	char label[GM_QUERY_ROOM];
	char encoded_token[GM_QUERY_ROOM];
	const char *folder_id;
	const char *label_name;
	const char *spam;
	const char *search_name;
	const char *token_name;
	int archive;
	int differs;
	int written;
	int error;

	/* The archive is a search; any other folder is a label. */
	folder_id = reading->folder->id;
	differs = strcmp(folder_id, GM_ARCHIVE);
	archive = differs == 0;
	label[0] = '\0';
	label_name = "";
	spam = "";
	if (!archive) {
		label_name = "&labelIds=";
		error = gm_encode(folder_id, label, sizeof(label));
		if (error != 0)
			return error;
		differs = strcmp(folder_id, "TRASH");
		if (differs != 0)
			differs = strcmp(folder_id, "SPAM");
		if (differs == 0)
			spam = "&includeSpamTrash=true";
	}

	/* The search: the archive's, the edge, or both. */
	query[0] = '\0';
	written = 0;
	if (archive && edge > 0)
		written = snprintf(query, sizeof(query), "%s after:%lld", GM_ARCHIVE_QUERY, (long long)edge);
	else if (archive)
		written = snprintf(query, sizeof(query), "%s", GM_ARCHIVE_QUERY);
	else if (edge > 0)
		written = snprintf(query, sizeof(query), "after:%lld", (long long)edge);
	if (written < 0 || (size_t)written >= sizeof(query))
		return EMSGSIZE;
	search_name = "";
	if (query[0] != '\0')
		search_name = "&q=";
	error = gm_encode(query, search, sizeof(search));
	if (error != 0)
		return error;

	/* The page's token. */
	token_name = "";
	encoded_token[0] = '\0';
	if (token[0] != '\0') {
		token_name = "&pageToken=";
		error = gm_encode(token, encoded_token, sizeof(encoded_token));
		if (error != 0)
			return error;
	}

	/* The parts together. */
	error = gm_url(reading->line, url, room, GM_USER "/messages?maxResults=%u%s%s%s%s%s%s%s",
		       GM_LIST_PAGE, label_name, label, spam, search_name, search, token_name, encoded_token);
	return error;
}

/*
 * Reads one list page and puts each message that is in the folder into the
 * page.  *token is the next page's, the caller's, or NULL.  A label that is
 * gone makes OL_MISSING.
 */
static void
list_take(
	struct gm_reading *reading,
	const char *url,
	int64_t at_least,
	char **token,
	struct ol_outcome *outcome)
{
	struct mj_value *root;
	struct mj_value *list;
	struct mj_value *element;
	const char *id;
	const char *next;
	int good;

	/* The ids. */
	*token = NULL;
	root = NULL;
	gm_get(reading->line, url, 0U, GM_COST_LIST, &root, outcome);
	if (outcome->kind == OL_REFUSED && outcome->status == 400 && reading->folder->role == MB_ROLE_NONE) {
		page_end(outcome, OL_MISSING);
		return;
	}
	if (outcome->kind != OL_DONE)
		return;

	/* Each message as it is at least as of the history number; an empty folder has no list. */
	list = ol_json_array(root, "messages");
	element = NULL;
	if (list != NULL)
		element = list->child;
	for (; element != NULL && outcome->kind == OL_DONE; element = element->next) {
		id = ol_json_text(element, "id");
		good = gm_id_good(id);
		if (good)
			list_apply(reading, id, at_least, outcome);
		else
			reading->skipped++;
	}

	/* Where the list goes on. */
	next = ol_json_text(root, "nextPageToken");
	if (outcome->kind == OL_DONE && next != NULL && next[0] != '\0') {
		*token = strdup(next);
		if (*token == NULL)
			page_end(outcome, OL_FAILED);
	}
	mj_free(root);
}

/*
 * A listed message: an item when it is in the folder.  One gone meanwhile is
 * left out; one that cannot be read is passed over.  outcome stays OL_DONE
 * unless the page fails.
 */
static void
list_apply(
	struct gm_reading *reading,
	const char *id,
	int64_t at_least,
	struct ol_outcome *outcome)
{
	struct gm_message message;
	struct ol_item *listed;
	int unreadable;
	int in;
	int error;

	/* Each id once. */
	listed = reading_find(reading, id);
	if (listed != NULL)
		return;

	gm_message_get(reading->line, id, at_least, &message, outcome);
	if (outcome->kind == OL_MISSING) {
		page_end(outcome, OL_DONE);
		return;
	}
	if (outcome->kind == OL_BROKEN) {
		unreadable = strcmp(outcome->word, GM_UNREADABLE) == 0;
		if (unreadable) {
			reading->skipped++;
			page_end(outcome, OL_DONE);
		}
		return;
	}
	if (outcome->kind != OL_DONE)
		return;
	in = gm_message_in(&message, reading->folder->id);
	error = 0;
	if (in)
		error = reading_put(reading, id, &message);
	gm_message_clear(&message);
	if (error != 0)
		page_end(outcome, OL_FAILED);
}

/* The history number of the mailbox now. */
static void
profile_ask(
	struct gm_reading *reading,
	int64_t *history,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	struct mj_value *root;
	int error;

	error = gm_url(reading->line, url, sizeof(url), GM_USER "/profile");
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return;
	}
	root = NULL;
	gm_get(reading->line, url, 0U, GM_COST_SMALL, &root, outcome);
	if (outcome->kind != OL_DONE)
		return;
	error = ol_json_integer(root, "historyId", history);
	mj_free(root);
	if (error != 0 || *history < 0)
		page_end(outcome, OL_BROKEN);
}

/* Collects the ids every kind of record names, with the newest record of each. */
static int
changes_take(
	struct gm_changes *changes,
	struct mj_value *records)
{
	static const char *const kinds[] = { "messagesAdded", "messagesDeleted", "labelsAdded", "labelsRemoved" };
	struct mj_value *record;
	struct mj_value *list;
	struct mj_value *element;
	struct mj_value *message;
	int64_t number;
	size_t kind;
	int error;

	/* No record, no change. */
	if (records == NULL)
		return 0;

	/* Each record, then each of its lists. */
	for (record = records->child; record != NULL; record = record->next) {
		number = 0;
		(void)ol_json_integer(record, "id", &number);
		list = ol_json_array(record, "messages");
		element = NULL;
		if (list != NULL)
			element = list->child;
		for (; element != NULL; element = element->next) {
			error = change_add(changes, element, number);
			if (error != 0)
				return error;
		}
		for (kind = 0U; kind < sizeof(kinds) / sizeof(kinds[0]); kind++) {
			list = ol_json_array(record, kinds[kind]);
			element = NULL;
			if (list != NULL)
				element = list->child;
			for (; element != NULL; element = element->next) {
				message = ol_json_object(element, "message");
				error = change_add(changes, message, number);
				if (error != 0)
					return error;
			}
		}
	}

	/* Succeeded: each id is there once. */
	return 0;
}

/* Adds a message's id, or makes its record number newer. */
static int
change_add(
	struct gm_changes *changes,
	struct mj_value *message,
	int64_t record)
{
	struct gm_changed *entries;
	const char *id;
	size_t room;
	size_t at;
	int good;
	int differs;

	/* A message with an id that can be used. */
	id = ol_json_text(message, "id");
	good = gm_id_good(id);
	if (!good)
		return 0;
	for (at = 0U; at < changes->count; at++) {
		differs = strcmp(changes->entries[at].id, id);
		if (differs != 0)
			continue;
		if (record > changes->entries[at].record)
			changes->entries[at].record = record;
		return 0;
	}

	/* A new one. */
	if (changes->count == changes->room) {
		room = changes->room * 2U + 64U;
		entries = realloc(changes->entries, room * sizeof(*entries));
		if (entries == NULL)
			return ENOMEM;
		changes->entries = entries;
		changes->room = room;
	}
	changes->entries[changes->count].id = id;
	changes->entries[changes->count].record = record;
	changes->count++;

	/* Succeeded: the id is listed. */
	return 0;
}

/*
 * A changed message: in the folder, it is an item; else it is gone from it
 * when the table has it there.  outcome stays OL_DONE unless the page fails.
 */
static void
change_apply(
	struct gm_reading *reading,
	const struct gm_changed *changed,
	struct ol_outcome *outcome)
{
	struct gm_message message;
	int unreadable;
	int found;
	int in;
	int error;

	gm_message_get(reading->line, changed->id, changed->record, &message, outcome);

	/* One that cannot be read is passed over, and what the table has stays. */
	if (outcome->kind == OL_BROKEN) {
		unreadable = strcmp(outcome->word, GM_UNREADABLE) == 0;
		if (unreadable) {
			reading->skipped++;
			page_end(outcome, OL_DONE);
		}
		return;
	}
	if (outcome->kind != OL_DONE && outcome->kind != OL_MISSING)
		return;

	/* In the folder now, or gone from it. */
	found = outcome->kind == OL_DONE;
	in = 0;
	if (found)
		in = gm_message_in(&message, reading->folder->id);
	if (in)
		error = reading_put(reading, changed->id, &message);
	else
		error = reading_gone(reading, changed->id);
	if (found)
		gm_message_clear(&message);
	page_end(outcome, OL_DONE);
	if (error != 0)
		page_end(outcome, OL_FAILED);
}

/* Finds the page's item of an id. */
static struct ol_item *
reading_find(
	const struct gm_reading *reading,
	const char *id)
{
	size_t at;
	int differs;

	for (at = 0U; at < reading->count; at++) {
		differs = strcmp(reading->items[at].id, id);
		if (differs == 0)
			return &reading->items[at];
	}

	/* The page has none. */
	return NULL;
}

/* Adds an item of an id, gone until a value is given. */
static struct ol_item *
reading_append(
	struct gm_reading *reading,
	const char *id)
{
	struct ol_item *items;
	struct ol_item *entry;
	char *copy;
	size_t room;

	/* Makes room. */
	if (reading->count == reading->room) {
		room = reading->room * 2U + 32U;
		items = realloc(reading->items, room * sizeof(*items));
		if (items == NULL)
			return NULL;
		reading->items = items;
		reading->room = room;
	}

	copy = strdup(id);
	if (copy == NULL)
		return NULL;
	entry = &reading->items[reading->count];
	memset(entry, 0, sizeof(*entry));
	entry->id = copy;
	entry->gone = 1;
	reading->count++;

	/* Succeeded: the caller fills it. */
	return entry;
}

/* A message in the folder: its record; one without a date is given now. */
static int
reading_put(
	struct gm_reading *reading,
	const char *id,
	struct gm_message *message)
{
	struct ol_item *entry;
	char key[MB_KEY_ROOM];
	char *value;
	size_t length;
	int error;

	/* An id too long for a key is passed over. */
	error = mb_key(reading->folder->stream, id, key);
	if (error == EMSGSIZE) {
		reading->skipped++;
		return 0;
	}
	if (error != 0)
		return error;

	/* The record. */
	if (message->item.date == 0)
		message->item.date = mail_line_now(reading->line);
	value = NULL;
	length = 0U;
	error = mb_item_write(&message->item, &value, &length);
	if (error != 0)
		return error;
	entry = reading_append(reading, id);
	if (entry == NULL) {
		free(value);
		return ENOMEM;
	}
	entry->gone = 0;
	entry->value = value;
	entry->length = length;

	/* Succeeded: the page holds it. */
	return 0;
}

/* A message not in the folder: gone, when the table has it there. */
static int
reading_gone(
	struct gm_reading *reading,
	const char *id)
{
	struct ol_item *entry;
	char key[MB_KEY_ROOM];
	void *value;
	size_t length;
	int gone;
	int error;

	/* One whose id makes no key was never there. */
	error = mb_key(reading->folder->stream, id, key);
	if (error == EMSGSIZE)
		return 0;
	if (error != 0)
		return error;

	/* One the table has not is left alone. */
	value = NULL;
	length = 0U;
	gone = 0;
	error = ol_item_get(reading->line->db, key, &value, &length, &gone);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;
	free(value);
	entry = reading_append(reading, id);
	if (entry == NULL)
		return ENOMEM;

	/* Succeeded: the page tells it gone. */
	return 0;
}

/* Releases the items of a page that is not given. */
static void
reading_clear(
	struct gm_reading *reading)
{
	while (reading->count > 0U) {
		reading->count--;
		free(reading->items[reading->count].id);
		free(reading->items[reading->count].value);
	}
	free(reading->items);
	reading->items = NULL;
	reading->room = 0U;
}

/* Makes a mark's text. */
static int
mark_make(
	char **mark,
	const char *format,
	...)
{
	va_list arguments;
	char *made;
	int length;

	/* How long it is, then the text. */
	va_start(arguments, format);
	length = vsnprintf(NULL, 0U, format, arguments);
	va_end(arguments);
	if (length < 0)
		return EINVAL;
	made = malloc((size_t)length + 1U);
	if (made == NULL)
		return ENOMEM;
	va_start(arguments, format);
	(void)vsnprintf(made, (size_t)length + 1U, format, arguments);
	va_end(arguments);

	/* Succeeded: the caller owns it. */
	*mark = made;
	return 0;
}
