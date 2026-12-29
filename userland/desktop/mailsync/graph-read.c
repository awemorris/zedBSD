/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages of one folder kept by Microsoft Graph, a page at a time, for
 * ol_sync_run.
 *
 * The first listing asks for the messages of the last ninety days; after it
 * the service tells only what changed among them.  The boundary of those
 * days is kept in the table, under k/older/<stream>, so that later rounds
 * mean the same messages.  Older messages are followed by asking for the
 * newest fifty of the folder, after the first listing and then every half
 * hour.
 */

#include "userland/desktop/mailsync/graph.h"

#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailsync/graph-internal.h"
#include "userland/desktop/mailsync/graph-json.h"
#include "userland/desktop/mailsync/mailbox.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The record of a folder's boundary and when the old ones were last looked at. */
#define MG_OLDER_PREFIX		"k/older/"
#define MG_OLDER_VERSION	1

/* How far back the first listing goes. */
#define MG_FIRST_AGE		(90LL * 24LL * 3600LL)

/* How long a look at the old ones serves, and how many of the newest it asks for. */
#define MG_CHECK_AGE		1800LL
#define MG_OLDER_TOP		50U

/* What one page holds while it is put together. */
struct mg_reading {
	struct mail_line *line;
	const struct mb_folder *folder;
	struct ol_item *items;	/* one for each id */
	size_t count;
	size_t room;
	unsigned skipped;
	int64_t now;
};

static void page_end(struct ol_outcome *outcome, unsigned kind);
static int older_load(struct ol_db *db, const char *stream, int64_t *before, int64_t *at);
static int older_save(struct ol_batch *batch, const char *stream, int64_t before, int64_t at);
static int first_url(const struct mail_line *line, const char *folder_id, int64_t before, char *url, size_t room);
static struct ol_item *reading_find(const struct mg_reading *reading, const char *id);
static struct ol_item *reading_append(struct mg_reading *reading, const char *id);
static void reading_clear(struct mg_reading *reading);
static int element_base(struct mg_reading *reading, const char *key, const struct ol_item *entry, struct mb_item *item, int *have);
static int element_fetch(struct mg_reading *reading, const char *id, struct mb_item *item, struct ol_outcome *outcome);
static int element_take(struct mg_reading *reading, struct mj_value *element, int keep, struct ol_outcome *outcome);
static int listing_has(const struct mj_value *value, const char *id);
static int older_gone(struct mg_reading *reading, const struct mj_value *listing, int64_t before, size_t total, int64_t oldest);
static int older_check(struct mg_reading *reading, int64_t before, int compare_table, struct ol_outcome *outcome);
static void reading_cut(struct mg_reading *reading, size_t count);

/*
 * Fetches one page of a folder's messages (struct mail_remote's page, as
 * ol_page_fn).
 *
 * mark is the link the last page or round gave, or NULL to start.  Only on
 * OL_DONE is page filled; what it holds is then the caller's.
 */
void
mg_page(
	struct mail_line *line,
	const struct mb_folder *folder,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	const struct mg_state *state;
	struct mg_reading reading;
	struct ol_batch *batch;
	struct mj_value *root;
	struct mj_value *value;
	struct mj_value *element;
	const char *address;
	char *next;
	char *delta;
	int64_t before;
	int64_t checked;
	int64_t looked;
	size_t listed;
	unsigned flags;
	unsigned kind;
	unsigned skipped;
	int first;
	int compare_table;
	int save;
	int status;
	int error;

	/* Nothing is held yet. */
	memset(page, 0, sizeof(*page));
	memset(outcome, 0, sizeof(*outcome));
	memset(&reading, 0, sizeof(reading));
	reading.line = line;
	reading.folder = folder;
	reading.now = mail_line_now(line);
	state = line->state;
	root = NULL;
	next = NULL;
	delta = NULL;
	batch = NULL;

	/* The boundary the folder has been read with. */
	before = 0;
	checked = 0;
	error = older_load(line->db, folder->stream, &before, &checked);
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return;
	}

	/* A link goes on as the service gave it; else the first listing starts. */
	first = 0;
	if (mark == NULL || mark[0] == '\0')
		first = 1;
	address = mark;
	flags = OL_CALL_MARK;
	if (first) {
		before = reading.now - MG_FIRST_AGE;
		checked = 0;
		flags = 0U;
		error = first_url(line, folder->id, before, url, sizeof(url));
		if (error != 0) {
			page_end(outcome, OL_FAILED);
			return;
		}
		address = url;
	}

	mg_get(line, address, flags, &root, outcome);
	if (outcome->kind != OL_DONE)
		return;

	/* A page has its elements and one link to go on with. */
	value = ol_json_array(root, "value");
	if (value == NULL) {
		page_end(outcome, OL_BROKEN);
		goto failed;
	}
	error = mg_links(root, state->base, &next, &delta);
	if (error != 0) {
		kind = OL_FAILED;
		if (error == EBADMSG)
			kind = OL_BROKEN;
		page_end(outcome, kind);
		goto failed;
	}
	if (next == NULL && delta == NULL) {
		page_end(outcome, OL_BROKEN);
		goto failed;
	}

	/* Each element becomes an item of the page. */
	for (element = value->child; element != NULL; element = element->next) {
		status = element_take(&reading, element, 0, outcome);
		if (status != 0)
			goto failed;
	}

	/*
	 * The round's last page also looks at the old ones: after a whole
	 * reading, and else when the last look is half an hour old.  A look
	 * that fails in a round of changes waits for the next one.
	 */
	save = first;
	looked = ol_time_read(checked, reading.now);
	if (delta != NULL && (whole || reading.now - looked >= MG_CHECK_AGE)) {
		listed = reading.count;
		skipped = reading.skipped;
		compare_table = !first && !whole;
		status = older_check(&reading, before, compare_table, outcome);
		if (status == 0) {
			checked = reading.now;
			save = 1;
		} else if (whole || first || outcome->kind == OL_FAILED) {
			goto failed;
		} else {
			reading_cut(&reading, listed);
			reading.skipped = skipped;
		}
	}

	/* The boundary goes into the same commit as the page's items. */
	if (save) {
		error = ol_batch_new(&batch);
		if (error == 0)
			error = older_save(batch, folder->stream, before, checked);
		if (error != 0) {
			page_end(outcome, OL_FAILED);
			goto failed;
		}
	}

	/* The page and its link become the caller's. */
	mj_free(root);
	page->items = reading.items;
	page->count = reading.count;
	page->next = next;
	page->done = delta;
	page->skipped = reading.skipped;
	page->extra = batch;
	page_end(outcome, OL_DONE);
	return;

failed:
	mj_free(root);
	free(next);
	free(delta);
	ol_batch_free(batch);
	reading_clear(&reading);
}

/* Gives an outcome that is not a request's own. */
static void
page_end(
	struct ol_outcome *outcome,
	unsigned kind)
{
	/* The reply was released where it was read. */
	ol_reply_clear(&outcome->reply);
	outcome->kind = kind;
	outcome->word[0] = '\0';
}

/* Reads a folder's boundary; both are 0 when there is no record that serves. */
static int
older_load(
	struct ol_db *db,
	const char *stream,
	int64_t *before,
	int64_t *at)
{
	char key[sizeof(MG_OLDER_PREFIX) + MB_STREAM_ROOM];
	struct mj_value *root;
	void *value;
	size_t length;
	int64_t version;
	int64_t boundary;
	int64_t looked;
	int error;

	*before = 0;
	*at = 0;

	/* No record means the folder was never read. */
	(void)snprintf(key, sizeof(key), MG_OLDER_PREFIX "%s", stream);
	value = NULL;
	length = 0U;
	error = ol_db_get(db, key, &value, &length);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* A broken record says nothing. */
	root = NULL;
	error = ol_json_parse(value, length, &root);
	free(value);
	if (error == ENOMEM)
		return error;
	if (error != 0)
		return 0;

	/* Both numbers or neither. */
	version = 0;
	boundary = 0;
	looked = 0;
	error = ol_json_integer(root, "v", &version);
	if (error == 0 && version != MG_OLDER_VERSION)
		error = EINVAL;
	if (error == 0)
		error = ol_json_integer(root, "before", &boundary);
	if (error == 0)
		error = ol_json_integer(root, "at", &looked);
	mj_free(root);
	if (error != 0)
		return 0;

	/* Succeeded: the record serves. */
	*before = boundary;
	*at = looked;
	return 0;
}

/* Puts a folder's boundary into the batch. */
static int
older_save(
	struct ol_batch *batch,
	const char *stream,
	int64_t before,
	int64_t at)
{
	char key[sizeof(MG_OLDER_PREFIX) + MB_STREAM_ROOM];
	struct mj_value *root;
	char *value;
	size_t length;
	int error;

	/* Writes the record. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	value = NULL;
	length = 0U;
	error = ol_json_set_integer(root, "v", MG_OLDER_VERSION);
	if (error == 0)
		error = ol_json_set_integer(root, "before", before);
	if (error == 0)
		error = ol_json_set_integer(root, "at", at);
	if (error == 0)
		error = ol_json_write(root, &value, &length);
	mj_free(root);
	if (error != 0)
		return error;

	/* Puts it under the folder's key. */
	(void)snprintf(key, sizeof(key), MG_OLDER_PREFIX "%s", stream);
	error = ol_batch_put(batch, key, value, length);
	free(value);
	return error;
}

/* Makes the URL of a folder's first listing, of the messages from before on. */
static int
first_url(
	const struct mail_line *line,
	const char *folder_id,
	int64_t before,
	char *url,
	size_t room)
{
	char id[MG_ID_MAX * 3U + 1U];
	char moment[32];
	struct tm parts;
	struct tm *broken;
	time_t seconds;
	size_t written;
	int error;

	/* The boundary as the service takes it. */
	seconds = (time_t)before;
	broken = gmtime_r(&seconds, &parts);
	if (broken == NULL)
		return EINVAL;
	written = strftime(moment, sizeof(moment), "%Y-%m-%dT%H:%M:%SZ", &parts);
	if (written == 0U)
		return EINVAL;

	error = mg_encode(folder_id, id, sizeof(id));
	if (error != 0)
		return error;
	error = mg_url(line, url, room,
		       "/me/mailFolders/%s/messages/delta?%s&$filter=receivedDateTime%%20ge%%20%s&$orderby=receivedDateTime%%20desc",
		       id, MG_SELECT, moment);
	return error;
}

/* Finds the page's item of an id. */
static struct ol_item *
reading_find(
	const struct mg_reading *reading,
	const char *id)
{
	size_t at;
	int compare;

	for (at = 0U; at < reading->count; at++) {
		compare = strcmp(reading->items[at].id, id);
		if (compare == 0)
			return &reading->items[at];
	}

	/* Succeeded: the page has none. */
	return NULL;
}

/* Adds an item of an id, gone until a value is given. */
static struct ol_item *
reading_append(
	struct mg_reading *reading,
	const char *id)
{
	struct ol_item *items;
	struct ol_item *entry;
	char *copy;
	size_t room;

	/* Makes room. */
	if (reading->count == reading->room) {
		room = reading->room * 2U + 64U;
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

/* Releases the items of a page that is not given. */
static void
reading_clear(
	struct mg_reading *reading)
{
	reading_cut(reading, 0U);
	free(reading->items);
	reading->items = NULL;
	reading->room = 0U;
}

/* Releases the items added after the first count. */
static void
reading_cut(
	struct mg_reading *reading,
	size_t count)
{
	while (reading->count > count) {
		reading->count--;
		free(reading->items[reading->count].id);
		free(reading->items[reading->count].value);
	}
}

/*
 * Gives the record an element is laid over: the page's own item of the id, or
 * the table's.  item is initialized; it stays empty, with have 0, when there
 * is no record or it cannot be read.
 */
static int
element_base(
	struct mg_reading *reading,
	const char *key,
	const struct ol_item *entry,
	struct mb_item *item,
	int *have)
{
	void *value;
	size_t length;
	int gone;
	int error;

	*have = 0;

	/* What the page has of this id is newer than the table's. */
	if (entry != NULL) {
		if (entry->gone)
			return 0;
		error = mb_item_read(entry->value, entry->length, item);
	} else {
		value = NULL;
		length = 0U;
		gone = 0;
		error = ol_item_get(reading->line->db, key, &value, &length, &gone);
		if (error == ENOENT)
			return 0;
		if (error != 0)
			return error;
		if (gone) {
			free(value);
			return 0;
		}
		error = mb_item_read(value, length, item);
		free(value);
	}
	if (error == ENOMEM)
		return error;
	if (error == 0)
		*have = 1;

	/* Succeeded: item is the base, empty when there is none. */
	return 0;
}

/*
 * Asks for one whole message.  0: item has it; 1: it is passed over; -1: the
 * request failed and outcome tells how.
 */
static int
element_fetch(
	struct mg_reading *reading,
	const char *id,
	struct mb_item *item,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[MG_ID_MAX * 3U + 1U];
	struct mj_value *root;
	char *folder;
	int whole;
	int error;

	error = mg_encode(id, encoded, sizeof(encoded));
	if (error == 0)
		error = mg_url(reading->line, url, sizeof(url), "/me/messages/%s?%s", encoded, MG_SELECT);
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return -1;
	}

	/* A message gone since it changed is passed over. */
	root = NULL;
	mg_get(reading->line, url, 0U, &root, outcome);
	if (outcome->kind == OL_MISSING)
		return 1;
	if (outcome->kind != OL_DONE)
		return -1;

	folder = NULL;
	whole = 0;
	error = mg_message_read(root, item, &whole, &folder);
	mj_free(root);
	free(folder);
	if (error == EINVAL) {
		reading->skipped++;
		return 1;
	}
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return -1;
	}

	/* Succeeded: the item is whole. */
	return 0;
}

/*
 * Takes one element of a page into the page's items; keep leaves an item the
 * page has already.  0: go on, whether it was taken or passed over; -1: the
 * page fails and outcome tells how.
 */
static int
element_take(
	struct mg_reading *reading,
	struct mj_value *element,
	int keep,
	struct ol_outcome *outcome)
{
	char key[MB_KEY_ROOM];
	struct mb_item item;
	struct ol_item *entry;
	const char *id;
	char *folder;
	char *value;
	size_t length;
	int removed;
	int have;
	int whole;
	int status;
	int error;

	/* An element without a usable id is passed over, and so is one whose key is too long. */
	error = mg_message_id(element, &id, &removed);
	if (error != 0) {
		reading->skipped++;
		return 0;
	}
	error = mb_key(reading->folder->stream, id, key);
	if (error == EMSGSIZE) {
		reading->skipped++;
		return 0;
	}
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return -1;
	}

	/* An element of the newest leaves what the page holds already. */
	entry = reading_find(reading, id);
	if (keep && entry != NULL)
		return 0;

	/* A removed message leaves the folder. */
	if (removed) {
		if (entry == NULL)
			entry = reading_append(reading, id);
		if (entry == NULL) {
			page_end(outcome, OL_FAILED);
			return -1;
		}
		free(entry->value);
		entry->value = NULL;
		entry->length = 0U;
		entry->gone = 1;
		return 0;
	}

	/* The fields it has are laid over what is known. */
	mb_item_init(&item);
	have = 0;
	error = element_base(reading, key, entry, &item, &have);
	if (error != 0)
		goto failed;
	folder = NULL;
	whole = 0;
	error = mg_message_read(element, &item, &whole, &folder);
	free(folder);
	if (error == EINVAL) {
		reading->skipped++;
		goto done;
	}
	if (error != 0)
		goto failed;

	/* A message not known yet, told in part, is asked for whole. */
	if (!have && !whole) {
		status = element_fetch(reading, id, &item, outcome);
		if (status > 0)
			goto done;
		if (status < 0) {
			mb_item_clear(&item);
			return -1;
		}
	}

	/* A draft may have no date. */
	if (item.date == 0)
		item.date = reading->now;

	value = NULL;
	length = 0U;
	error = mb_item_write(&item, &value, &length);
	if (error == EINVAL || error == EMSGSIZE) {
		reading->skipped++;
		goto done;
	}
	if (error != 0)
		goto failed;
	if (entry == NULL)
		entry = reading_append(reading, id);
	if (entry == NULL) {
		free(value);
		goto failed;
	}
	free(entry->value);
	entry->value = value;
	entry->length = length;
	entry->gone = 0;

done:
	mb_item_clear(&item);
	return 0;

failed:
	mb_item_clear(&item);
	page_end(outcome, OL_FAILED);
	return -1;
}

/* Tells whether a listing names the message of an id. */
static int
listing_has(
	const struct mj_value *value,
	const char *id)
{
	struct mj_value *element;
	const char *listed;
	int removed;
	int compare;
	int error;

	for (element = value->child; element != NULL; element = element->next) {
		error = mg_message_id(element, &listed, &removed);
		if (error != 0)
			continue;
		compare = strcmp(listed, id);
		if (compare == 0)
			return 1;
	}

	/* Succeeded: it is not there. */
	return 0;
}

/*
 * Marks gone the table's old messages that a listing of the newest does not
 * name.  A message older than the oldest of a full listing was only pushed
 * out of it, and stays.
 */
static int
older_gone(
	struct mg_reading *reading,
	const struct mj_value *listing,
	int64_t before,
	size_t total,
	int64_t oldest)
{
	char prefix[MB_STREAM_ROOM + 3];
	char key[OL_DB_KEY_MAX + 1U];
	char previous[OL_DB_KEY_MAX + 1U];
	char stream[MB_STREAM_ROOM];
	char id[MB_KEY_ROOM];
	const char *after;
	struct mb_item item;
	const struct ol_item *held;
	struct ol_item *entry;
	int64_t date;
	int listed;
	int have;
	int error;

	/* Walks the folder's items in the order of their keys. */
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", reading->folder->stream);
	after = NULL;
	for (;;) {
		error = ol_db_next(reading->line->db, prefix, after, key, sizeof(key));
		if (error == ENOENT)
			break;
		if (error != 0)
			return error;
		(void)snprintf(previous, sizeof(previous), "%s", key);
		after = previous;

		/* What the listing or the page names is left alone. */
		error = mb_key_split(key, stream, id, sizeof(id));
		if (error != 0)
			continue;
		listed = listing_has(listing, id);
		held = reading_find(reading, id);
		if (listed || held != NULL)
			continue;

		/* Only an old message that the listing would have to name is gone. */
		mb_item_init(&item);
		have = 0;
		error = element_base(reading, key, NULL, &item, &have);
		date = item.date;
		mb_item_clear(&item);
		if (error != 0)
			return error;
		if (!have || date >= before)
			continue;
		if (total >= MG_OLDER_TOP && date < oldest)
			continue;
		entry = reading_append(reading, id);
		if (entry == NULL)
			return ENOMEM;
	}

	/* Succeeded: the page holds every message that is gone. */
	return 0;
}

/*
 * Asks for the newest messages of the folder and takes those older than
 * before; compare_table also marks the old ones that are gone.  0, or -1 with
 * outcome telling how it failed.
 */
static int
older_check(
	struct mg_reading *reading,
	int64_t before,
	int compare_table,
	struct ol_outcome *outcome)
{
	char url[OL_HTTP_URL_MAX + 1U];
	char encoded[MG_ID_MAX * 3U + 1U];
	struct mj_value *root;
	struct mj_value *value;
	struct mj_value *element;
	const char *text;
	size_t total;
	int64_t oldest;
	int64_t date;
	int nanoseconds;
	int status;
	int error;

	error = mg_encode(reading->folder->id, encoded, sizeof(encoded));
	if (error == 0)
		error = mg_url(reading->line, url, sizeof(url),
			       "/me/mailFolders/%s/messages?$top=%u&$orderby=receivedDateTime%%20desc&%s",
			       encoded, MG_OLDER_TOP, MG_SELECT);
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return -1;
	}

	root = NULL;
	mg_get(reading->line, url, 0U, &root, outcome);
	if (outcome->kind != OL_DONE)
		return -1;
	value = ol_json_array(root, "value");
	if (value == NULL) {
		mj_free(root);
		page_end(outcome, OL_BROKEN);
		return -1;
	}

	/* The messages before the boundary are not told by the changes. */
	total = 0U;
	oldest = INT64_MAX;
	for (element = value->child; element != NULL; element = element->next) {
		total++;
		text = ol_json_text(element, "receivedDateTime");
		if (text == NULL)
			continue;
		error = ol_json_time(text, &date, &nanoseconds);
		if (error != 0)
			continue;
		if (date < oldest)
			oldest = date;
		if (date >= before)
			continue;
		status = element_take(reading, element, 1, outcome);
		if (status != 0) {
			mj_free(root);
			return -1;
		}
	}

	error = 0;
	if (compare_table)
		error = older_gone(reading, value, before, total, oldest);
	mj_free(root);
	if (error != 0) {
		page_end(outcome, OL_FAILED);
		return -1;
	}

	/* Succeeded: the old ones are in the page. */
	return 0;
}
