/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of an account's table and waiting changes read for showing
 * (calendar/account-read.[ch]).
 *
 * The test is the daemon (it writes the table and takes changes) and the
 * application that put the changes, and checks what account-read shows.
 *
 *   calendar-account-read-host-test DIRECTORY
 *
 * DIRECTORY must be empty; each case builds its account directory in it.
 */

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/overlay.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/sync.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

/* The range the turns are listed over. */
#define TEST_FROM		1798000000LL
#define TEST_TO			1809000000LL

/* The most turns a case keeps. */
#define TEST_HIT_MAX		32

/* The items of one page, and how many the moving case and the timing use. */
#define TEST_PAGE_MAX		500
#define TEST_MOVES		200
#define TEST_MANY_SERIES	1000
#define TEST_MANY_ITEMS		10000

/* A time of Tokyo as the record writes it. */
#define TOKYO(clock)		"{\"t\":\"" clock "\",\"z\":\"Asia/Tokyo\"}"

/* The words that allow every change. */
#define CAN_ALL			"[\"change\",\"when\",\"notes\",\"delete\",\"alarm\"]"

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

/*
 * One account as the daemon keeps it: the directory, the table and the queue
 * that takes the application's changes.
 */
struct account {
	char path[512];
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_card card;
};

/* The items one sync run hands over, and the mark it ends with. */
struct page_source {
	struct ol_item *items;
	size_t count;
	char done[32];
};

/* The turns a group showed, in order. */
struct test_hits {
	size_t count;
	char name[TEST_HIT_MAX][CE_NAME_ROOM];
	char title[TEST_HIT_MAX][32];
};

/* The thread that keeps putting and taking changes while the view is read. */
struct mover {
	struct account *account;
	struct ce_changes *changes;
	pthread_mutex_t lock;
	int done;
};

/* How many checks failed so far; only the main thread counts. */
static int failures;

static void test_check(int ok, int line, const char *text);
static unsigned account_how(void *context, const struct ol_change *change);
static void account_make(struct account *account, const char *base, const char *name);
static void account_close(struct account *account);
static void account_calendar(struct account *account, const char *id, const char *name, int order, int first, char stream[CE_STREAM_ROOM]);
static void account_record(struct account *account, const char *key, const char *value);
static void account_sync(struct account *account, const char *stream, struct ol_item *items, size_t count);
static void page_fetch(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void item_set(struct ol_item *item, const char *id, const char *text);
static void item_gone(struct ol_item *item, const char *id);
static void items_clear(struct ol_item *items, size_t count);
static struct ca_reader *reader_open(const struct account *account);
static struct ca_view *reader_read(struct ca_reader *reader);
static const struct ca_event *view_event(const struct ca_view *view, const char *key);
static size_t view_events(const struct ca_view *view);
static void turns_of(const struct ce_group *group, struct test_hits *hits);
static int turn_hit(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void change_title(const struct ca_event *event, const char *title, struct ce_changes *changes);
static void change_put(struct account *account, struct ce_changes *changes, char uuid[37]);
static void account_take(struct account *account);
static void key_of(char *key, size_t room, const char *stream, const char *id);
static void case_setup(struct account *account, const char *base, const char *name, char work[CE_STREAM_ROOM], char birthdays[CE_STREAM_ROOM]);
static void incoming_keep(const char *from_directory, const char *to_directory, const char *uuid, int move);
static void test_example(const char *base);
static void test_places(const char *base);
static void *mover_run(void *argument);
static void test_moving(const char *base);
static void test_operations(const char *base);
static void test_again(const char *base);
static void test_broken(const char *base);
static void test_missing(const char *base);
static void test_many(const char *base);
static void test_made(const char *base);
static void change_value(const struct ca_event *event, unsigned reach, const char *name, unsigned field, const char *text, struct ce_changes *changes);
static void change_refuse(struct account *account, struct ce_changes *changes, const char *word);
static void test_refused(const char *base);
static void test_refused_gone(const char *base);

/*
 * Runs every case in its own directory and reports the failures.
 */
int
main(
	int argc,
	char **argv)
{
	/* Refuses a run without the directory to work in. */
	if (argc != 2) {
		fprintf(stderr, "usage: %s DIRECTORY\n", argv[0]);
		return 2;
	}

	test_example(argv[1]);
	test_places(argv[1]);
	test_moving(argv[1]);
	test_operations(argv[1]);
	test_again(argv[1]);
	test_broken(argv[1]);
	test_missing(argv[1]);
	test_many(argv[1]);
	test_made(argv[1]);
	test_refused(argv[1]);
	test_refused_gone(argv[1]);

	if (failures != 0) {
		printf("calendar-account-read: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every case passed. */
	printf("calendar-account-read: PASS\n");
	return 0;
}

/* Counts a failed check and says where it was. */
static void
test_check(
	int ok,
	int line,
	const char *text)
{
	if (ok != 0)
		return;
	failures++;
	if (failures <= 40)
		printf("FAIL line %d: %s\n", line, text);
}

/* Tells the queue that sending again is harmless; nothing is sent. */
static unsigned
account_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;

	return OL_HOW_REPEAT;
}

/* Makes an account directory with its table and queue. */
static void
account_make(
	struct account *account,
	const char *base,
	const char *name)
{
	struct ol_queue_ops operations;
	char table[560];
	int made;
	int error;

	memset(account, 0, sizeof(*account));
	(void)snprintf(account->path, sizeof(account->path), "%s/%s", base, name);
	made = mkdir(account->path, 0700);
	CHECK(made == 0);
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);

	memset(&operations, 0, sizeof(operations));
	operations.how = account_how;
	error = ol_queue_open(account->db, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);

	(void)snprintf(account->card.id, sizeof(account->card.id), "acct-1");
	account->card.service = 1U;
	(void)snprintf(account->card.address, sizeof(account->card.address), "a@example.com");
}

/* Closes the daemon's side. */
static void
account_close(
	struct account *account)
{
	ol_queue_close(account->queue);
	ol_db_close(account->db);
}

/* Writes a calendar's record under its stream. */
static void
account_calendar(
	struct account *account,
	const char *id,
	const char *name,
	int order,
	int first,
	char stream[CE_STREAM_ROOM])
{
	struct ce_calendar calendar;
	char key[64];
	char *text;
	size_t length;
	int error;

	error = ce_stream_of(id, stream);
	CHECK(error == 0);

	memset(&calendar, 0, sizeof(calendar));
	calendar.id = (char *)id;
	calendar.name = (char *)name;
	calendar.order = order;
	calendar.first = first;
	calendar.can_write = 1;
	calendar.selected = 1;
	text = NULL;
	error = ce_calendar_write(&calendar, &text, &length);
	CHECK(error == 0);

	(void)snprintf(key, sizeof(key), "k/cal/%s", stream);
	account_record(account, key, text);
	free(text);
}

/* Commits one value to the table as it is. */
static void
account_record(
	struct account *account,
	const char *key,
	const char *value)
{
	struct ol_batch *batch;
	int error;

	error = ol_batch_new(&batch);
	CHECK(error == 0);
	error = ol_batch_put(batch, key, value, strlen(value));
	CHECK(error == 0);
	error = ol_db_commit(account->db, batch);
	CHECK(error == 0);
	ol_batch_free(batch);
}

/* Applies one page of items to a stream, as the daemon does. */
static void
account_sync(
	struct account *account,
	const char *stream,
	struct ol_item *items,
	size_t count)
{
	static unsigned runs;
	struct page_source source;
	struct ol_outcome outcome;
	int again;
	int error;

	source.items = items;
	source.count = count;
	runs++;
	(void)snprintf(source.done, sizeof(source.done), "d%u", runs);

	memset(&outcome, 0, sizeof(outcome));
	error = ol_sync_run(account->db, account->queue, stream, "all", page_fetch, &source, NULL, &again, &outcome);
	CHECK(error == 0);
	CHECK(outcome.kind == OL_DONE);
}

/* Hands the whole page over in one piece. */
static void
page_fetch(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct page_source *source;

	(void)mark;
	(void)whole;
	source = context;

	page->items = source->items;
	page->count = source->count;
	page->done = source->done;
	outcome->kind = OL_DONE;
}

/* Fills an item with a copy of its record. */
static void
item_set(
	struct ol_item *item,
	const char *id,
	const char *text)
{
	memset(item, 0, sizeof(*item));
	item->id = strdup(id);
	item->value = strdup(text);
	item->length = strlen(text);
}

/* Fills an item that the service removed. */
static void
item_gone(
	struct ol_item *item,
	const char *id)
{
	memset(item, 0, sizeof(*item));
	item->id = strdup(id);
	item->gone = 1;
}

/* Releases what item_set made. */
static void
items_clear(
	struct ol_item *items,
	size_t count)
{
	size_t at;

	for (at = 0; at < count; at++) {
		free(items[at].id);
		free(items[at].value);
	}
}

/* Opens a reader of an account; the case cannot go on without it. */
static struct ca_reader *
reader_open(
	const struct account *account)
{
	struct ca_reader *reader;
	int error;

	error = ca_reader_open(account->path, &account->card, &reader);
	CHECK(error == 0);
	if (error != 0)
		exit(1);

	return reader;
}

/* Reads the view; NULL when nothing changed. */
static struct ca_view *
reader_read(
	struct ca_reader *reader)
{
	struct ca_view *view;
	int error;

	error = ca_reader_read(reader, &view);
	CHECK(error == 0);

	return view;
}

/* Finds an event of the view by its key, or NULL. */
static const struct ca_event *
view_event(
	const struct ca_view *view,
	const char *key)
{
	size_t at;
	size_t event;
	int order;

	for (at = 0; at < view->count; at++) {
		for (event = 0; event < view->calendars[at].count; event++) {
			order = strcmp(view->calendars[at].events[event].key, key);
			if (order == 0)
				return &view->calendars[at].events[event];
		}
	}

	return NULL;
}

/* Counts the events of every calendar. */
static size_t
view_events(
	const struct ca_view *view)
{
	size_t count;
	size_t at;

	count = 0U;
	for (at = 0; at < view->count; at++)
		count += view->calendars[at].count;

	return count;
}

/* Lists the turns of a group over the range. */
static void
turns_of(
	const struct ce_group *group,
	struct test_hits *hits)
{
	unsigned partly;
	int error;

	memset(hits, 0, sizeof(*hits));
	error = ce_group_each(group, TEST_FROM, TEST_TO, ce_zone_utc(), turn_hit, hits, &partly);
	CHECK(error == 0);
}

/* Keeps one turn that the walk gave. */
static int
turn_hit(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct test_hits *hits;

	(void)end;
	hits = context;
	if (hits->count >= TEST_HIT_MAX)
		return 1;

	if (turn != NULL)
		(void)snprintf(hits->name[hits->count], CE_NAME_ROOM, "%s", turn->name);
	(void)snprintf(hits->title[hits->count], sizeof(hits->title[0]), "%s", event->title);
	hits->count++;

	return 0;
}

/* Makes the change that gives an event a new title. */
static void
change_title(
	const struct ca_event *event,
	const char *title,
	struct ce_changes *changes)
{
	struct ce_target target;
	struct ce_edit edit;
	struct ce_event *seen;
	int error;

	error = ce_event_copy(event->group->master, &seen);
	CHECK(error == 0);
	error = ce_event_text(&seen->title, title);
	CHECK(error == 0);

	memset(&target, 0, sizeof(target));
	target.group = event->group;
	target.key = event->key;
	target.etag = event->etag;
	memset(&edit, 0, sizeof(edit));
	edit.event = seen;
	edit.fields = CE_F_TITLE;
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, changes);
	CHECK(error == 0);
	CHECK(changes->count == 1U);
	ce_event_free(seen);
}

/* Puts the change in incoming/ and gives its uuid. */
static void
change_put(
	struct account *account,
	struct ce_changes *changes,
	char uuid[37])
{
	int error;

	uuid[0] = '\0';
	error = ol_incoming_put(account->path, &changes->change[0], -1, uuid);
	CHECK(error == 0);
}

/* Lets the daemon take what waits. */
static void
account_take(
	struct account *account)
{
	unsigned taken;
	int error;

	error = ol_queue_take(account->queue, &taken);
	CHECK(error == 0);
}

/* Names an item's key. */
static void
key_of(
	char *key,
	size_t room,
	const char *stream,
	const char *id)
{
	int error;

	error = ol_key(key, room, stream, id);
	CHECK(error == 0);
}

/* The account of the examples: two calendars, a series and a single event. */
static void
case_setup(
	struct account *account,
	const char *base,
	const char *name,
	char work[CE_STREAM_ROOM],
	char birthdays[CE_STREAM_ROOM])
{
	struct ol_item items[4];
	char series[1024];
	char change[1024];
	char removed[512];
	char key[64];

	account_make(account, base, name);
	account_calendar(account, "C1", "Work", 5, 1, work);
	account_calendar(account, "C2", "Birthdays", 0, 0, birthdays);
	key_of(key, sizeof(key), work, "s");

	(void)snprintf(series, sizeof(series), "{\"v\":1,\"kind\":\"series\",\"id\":\"s\",\"uid\":\"u1\",\"etag\":\"etag-s\",\"title\":\"Standup\",\"can\":%s,"
		       "\"start\":%s,\"end\":%s,\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\"]}",
		       CAN_ALL, TOKYO("20270105T100000"), TOKYO("20270105T110000"));
	(void)snprintf(change, sizeof(change), "{\"v\":1,\"kind\":\"change\",\"id\":\"c\",\"series\":\"%s\",\"original\":\"20270112T100000\",\"title\":\"Retro\",\"can\":%s,"
		       "\"start\":%s,\"end\":%s}",
		       key, CAN_ALL, TOKYO("20270112T150000"), TOKYO("20270112T160000"));
	(void)snprintf(removed, sizeof(removed), "{\"v\":1,\"kind\":\"gone\",\"id\":\"g\",\"series\":\"%s\",\"original\":\"20270119T100000\"}", key);

	item_set(&items[0], "s", series);
	item_set(&items[1], "c", change);
	item_set(&items[2], "g", removed);
	item_set(&items[3], "l", "{\"v\":1,\"kind\":\"one\",\"id\":\"l\",\"etag\":\"etag-l\",\"title\":\"Lunch\",\"can\":" CAN_ALL ","
		 "\"start\":" TOKYO("20270107T120000") ",\"end\":" TOKYO("20270107T130000") "}");
	account_sync(account, work, items, 4U);
	items_clear(items, 4U);
}

/* The example of the two calendars, the series and the renamed lunch. */
static void
test_example(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	struct ca_view *renamed;
	const struct ca_event *standup;
	const struct ca_event *lunch;
	struct ce_changes changes;
	struct test_hits hits;
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char series_key[64];
	char lunch_key[64];
	char uuid[37];
	int order;

	case_setup(&account, base, "example", work, birthdays);
	key_of(series_key, sizeof(series_key), work, "s");
	key_of(lunch_key, sizeof(lunch_key), work, "l");

	reader = reader_open(&account);
	view = reader_read(reader);
	CHECK(view != NULL);
	if (view == NULL)
		return;

	/* Two calendars, the account's main one first. */
	CHECK(view->count == 2U);
	CHECK(view->unreadable == 0U);
	order = strcmp(view->id, "acct-1");
	CHECK(order == 0);
	CHECK(view->service == 1U);
	order = strcmp(view->address, "a@example.com");
	CHECK(order == 0);
	order = strcmp(view->calendars[0].info.name, "Work");
	CHECK(order == 0);
	order = strcmp(view->calendars[1].info.name, "Birthdays");
	CHECK(order == 0);
	CHECK(view->calendars[0].count == 2U);
	CHECK(view->calendars[1].count == 0U);
	CHECK(view->refused_count == 0U && view->refused == NULL);

	/* The series shows its changed turn and leaves out the removed one. */
	standup = view_event(view, series_key);
	lunch = view_event(view, lunch_key);
	CHECK(standup != NULL && lunch != NULL);
	if (standup == NULL || lunch == NULL)
		return;
	turns_of(standup->group, &hits);
	CHECK(hits.count == 3U);
	CHECK(strcmp(hits.title[0], "Standup") == 0);
	CHECK(strcmp(hits.title[1], "Retro") == 0);
	CHECK(strcmp(hits.title[2], "Standup") == 0);
	CHECK(standup->etag != NULL && strcmp(standup->etag, "etag-s") == 0);
	CHECK(standup->marks == 0U);
	CHECK(standup->last[0] == '\0');
	CHECK(lunch->etag != NULL && strcmp(lunch->etag, "etag-l") == 0);

	/* A title change that waits shows at once. */
	change_title(lunch, "Dinner", &changes);
	change_put(&account, &changes, uuid);
	ce_changes_clear(&changes);
	renamed = reader_read(reader);
	CHECK(renamed != NULL);
	if (renamed != NULL) {
		lunch = view_event(renamed, lunch_key);
		CHECK(lunch != NULL);
		if (lunch != NULL) {
			CHECK(strcmp(lunch->group->master->title, "Dinner") == 0);
			CHECK(lunch->marks == CE_WAITING);
			CHECK(strcmp(lunch->last, uuid) == 0);
			CHECK(lunch->etag != NULL && strcmp(lunch->etag, "etag-l") == 0);
		}
		CHECK(view_events(renamed) == 2U);
		ca_view_free(renamed);
	}

	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}

/* Links, or moves, the incoming file of a uuid into another directory. */
static void
incoming_keep(
	const char *from_directory,
	const char *to_directory,
	const char *uuid,
	int move)
{
	DIR *directory;
	struct dirent *entry;
	char from[1024];
	char to[1024];
	int result;
	int found;

	directory = opendir(from_directory);
	CHECK(directory != NULL);
	if (directory == NULL)
		return;
	found = 0;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strstr(entry->d_name, uuid) == NULL)
			continue;
		(void)snprintf(from, sizeof(from), "%s/%s", from_directory, entry->d_name);
		(void)snprintf(to, sizeof(to), "%s/%s", to_directory, entry->d_name);
		if (move != 0)
			result = rename(from, to);
		else
			result = link(from, to);
		CHECK(result == 0);
		found++;
	}
	(void)closedir(directory);
	CHECK(found == 1);
}

/* The same change in incoming/, in q/ or in both is laid once. */
static void
test_places(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	const struct ca_event *lunch;
	struct ce_changes changes;
	struct ol_change queued;
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char key[64];
	char incoming[600];
	char stash[600];
	char uuid[37];
	int pass;
	int result;

	case_setup(&account, base, "places", work, birthdays);
	key_of(key, sizeof(key), work, "l");
	(void)snprintf(incoming, sizeof(incoming), "%s/incoming", account.path);
	(void)snprintf(stash, sizeof(stash), "%s/stash", account.path);
	result = mkdir(stash, 0700);
	CHECK(result == 0);

	reader = reader_open(&account);
	view = reader_read(reader);
	lunch = view_event(view, key);
	change_title(lunch, "Dinner", &changes);
	change_put(&account, &changes, uuid);
	ce_changes_clear(&changes);
	ca_view_free(view);

	/* Keeps a second name of the incoming file for the third pass. */
	incoming_keep(incoming, stash, uuid, 0);

	/* incoming/ only, then q/ only, then both. */
	for (pass = 0; pass < 3; pass++) {
		if (pass == 1)
			account_take(&account);
		if (pass == 2)
			incoming_keep(stash, incoming, uuid, 1);
		ca_reader_close(reader);
		reader = reader_open(&account);
		view = reader_read(reader);
		CHECK(view != NULL);
		lunch = view_event(view, key);
		CHECK(lunch != NULL);
		if (lunch != NULL) {
			CHECK(strcmp(lunch->group->master->title, "Dinner") == 0);
			CHECK(lunch->marks == CE_WAITING);
			CHECK(strcmp(lunch->last, uuid) == 0);
		}
		CHECK(view_events(view) == 2U);
		ca_view_free(view);
	}

	/* A change that is finished is not laid, though its incoming file stays. */
	memset(&queued, 0, sizeof(queued));
	result = ol_queue_next(account.queue, NULL, 0U, &queued);
	CHECK(result == 0);
	result = ol_queue_discard(account.queue, queued.seq);
	CHECK(result == 0);
	ol_change_clear(&queued);
	ca_reader_close(reader);
	reader = reader_open(&account);
	view = reader_read(reader);
	CHECK(view != NULL);
	lunch = view_event(view, key);
	CHECK(lunch != NULL && strcmp(lunch->group->master->title, "Lunch") == 0);
	CHECK(lunch != NULL && lunch->marks == 0U);
	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}

/* Puts and takes the prepared changes one after the other. */
static void *
mover_run(
	void *argument)
{
	struct mover *mover;
	char uuid[37];
	int at;

	mover = argument;
	for (at = 0; at < TEST_MOVES; at++) {
		change_put(mover->account, &mover->changes[at], uuid);
		account_take(mover->account);
	}
	(void)pthread_mutex_lock(&mover->lock);
	mover->done = 1;
	(void)pthread_mutex_unlock(&mover->lock);

	return NULL;
}

/* A title once seen as new is never seen as old while the daemon takes. */
static void
test_moving(
	const char *base)
{
	static struct ce_changes changes[TEST_MOVES];
	static int seen[TEST_MOVES];
	static struct ol_item items[TEST_MOVES];
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	const struct ca_event *event;
	struct mover mover;
	pthread_t thread;
	char stream[CE_STREAM_ROOM];
	char text[1024];
	char id[16];
	char key[64];
	int at;
	int done;
	int order;
	int error;
	int fresh;

	account_make(&account, base, "moving");
	account_calendar(&account, "C1", "Work", 0, 1, stream);
	for (at = 0; at < TEST_MOVES; at++) {
		(void)snprintf(id, sizeof(id), "e%03d", at);
		(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"%s\",\"title\":\"old\",\"can\":%s,\"start\":%s,\"end\":%s}",
			       id, CAN_ALL, TOKYO("20270107T120000"), TOKYO("20270107T130000"));
		item_set(&items[at], id, text);
	}
	account_sync(&account, stream, items, TEST_MOVES);
	items_clear(items, TEST_MOVES);

	/* Makes the changes before the thread starts. */
	reader = reader_open(&account);
	view = reader_read(reader);
	for (at = 0; at < TEST_MOVES; at++) {
		(void)snprintf(id, sizeof(id), "e%03d", at);
		key_of(key, sizeof(key), stream, id);
		event = view_event(view, key);
		CHECK(event != NULL);
		if (event != NULL)
			change_title(event, "new", &changes[at]);
	}
	ca_view_free(view);

	mover.account = &account;
	mover.changes = changes;
	mover.done = 0;
	error = pthread_mutex_init(&mover.lock, NULL);
	CHECK(error == 0);
	error = pthread_create(&thread, NULL, mover_run, &mover);
	CHECK(error == 0);

	/* Reads while the changes move, then once more after. */
	done = 0;
	fresh = 0;
	while (done == 0) {
		(void)pthread_mutex_lock(&mover.lock);
		done = mover.done;
		(void)pthread_mutex_unlock(&mover.lock);

		view = reader_read(reader);
		if (view == NULL)
			continue;
		fresh++;
		for (at = 0; at < TEST_MOVES; at++) {
			(void)snprintf(id, sizeof(id), "e%03d", at);
			key_of(key, sizeof(key), stream, id);
			event = view_event(view, key);
			CHECK(event != NULL);
			if (event == NULL)
				continue;
			order = strcmp(event->group->master->title, "new");
			if (order == 0)
				seen[at] = 1;
			else
				CHECK(seen[at] == 0);
		}
		ca_view_free(view);
	}

	error = pthread_join(thread, NULL);
	CHECK(error == 0);
	(void)pthread_mutex_destroy(&mover.lock);
	CHECK(fresh > 1);
	for (at = 0; at < TEST_MOVES; at++) {
		CHECK(seen[at] == 1);
		ce_changes_clear(&changes[at]);
	}
	ca_reader_close(reader);
	account_close(&account);
}

/* A new event, a removal, a refused removal and a gone item. */
static void
test_operations(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	const struct ca_event *lunch;
	const struct ca_event *made;
	struct ce_changes changes;
	struct ce_target target;
	struct ce_event *event;
	struct ol_item gone[1];
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char key[64];
	char created_key[128];
	char uuid[37];
	char other_uuid[37];
	int error;

	case_setup(&account, base, "operations", work, birthdays);
	key_of(key, sizeof(key), work, "l");
	reader = reader_open(&account);
	view = reader_read(reader);
	lunch = view_event(view, key);

	/* A new event in the other calendar, and one for a calendar not there. */
	error = ce_event_copy(lunch->group->master, &event);
	CHECK(error == 0);
	error = ce_event_text(&event->title, "Party");
	CHECK(error == 0);
	error = ce_change_create(birthdays, event, NULL, NULL, &changes);
	CHECK(error == 0);
	(void)snprintf(created_key, sizeof(created_key), "%s", changes.change[0].object);
	change_put(&account, &changes, uuid);
	ce_changes_clear(&changes);
	error = ce_change_create("ffffffffffffffff", event, NULL, NULL, &changes);
	CHECK(error == 0);
	change_put(&account, &changes, other_uuid);
	ce_changes_clear(&changes);
	ce_event_free(event);
	ca_view_free(view);

	view = reader_read(reader);
	CHECK(view != NULL);
	CHECK(view_events(view) == 3U);
	made = view_event(view, created_key);
	CHECK(made != NULL);
	if (made != NULL) {
		CHECK(strcmp(made->group->master->title, "Party") == 0);
		CHECK(made->marks == CE_WAITING);
		CHECK(strcmp(made->last, uuid) == 0);
		CHECK(made->etag == NULL);
	}

	/* A removal that waits hides the event. */
	lunch = view_event(view, key);
	memset(&target, 0, sizeof(target));
	target.group = lunch->group;
	target.key = lunch->key;
	target.etag = lunch->etag;
	error = ce_change_remove(&target, CE_REACH_ALL, NULL, 0, &changes);
	CHECK(error == 0);
	change_put(&account, &changes, uuid);
	ce_changes_clear(&changes);
	ca_view_free(view);
	view = reader_read(reader);
	CHECK(view != NULL);
	CHECK(view_event(view, key) == NULL);
	ca_view_free(view);

	/* A removal that was refused leaves the event, marked. */
	account_take(&account);
	error = ol_queue_hold(account.queue, "account");
	CHECK(error == 0);
	view = reader_read(reader);
	CHECK(view != NULL);
	lunch = view_event(view, key);
	CHECK(lunch != NULL);
	CHECK(lunch != NULL && lunch->marks == CE_REFUSED);
	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);

	/* An item the service removed, with a change waiting, is not shown. */
	case_setup(&account, base, "removed", work, birthdays);
	key_of(key, sizeof(key), work, "l");
	reader = reader_open(&account);
	view = reader_read(reader);
	lunch = view_event(view, key);
	change_title(lunch, "Dinner", &changes);
	change_put(&account, &changes, uuid);
	ce_changes_clear(&changes);
	ca_view_free(view);
	account_take(&account);
	item_gone(&gone[0], "l");
	account_sync(&account, work, gone, 1U);
	items_clear(gone, 1U);
	view = reader_read(reader);
	CHECK(view != NULL);
	CHECK(view_event(view, key) == NULL);
	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}

/* The same table is told once; a changed item makes a new view. */
static void
test_again(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	const struct ca_event *lunch;
	struct ol_item items[1];
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char key[64];

	case_setup(&account, base, "again", work, birthdays);
	key_of(key, sizeof(key), work, "l");
	reader = reader_open(&account);
	view = reader_read(reader);
	CHECK(view != NULL);
	ca_view_free(view);
	view = reader_read(reader);
	CHECK(view == NULL);

	item_set(&items[0], "l", "{\"v\":1,\"kind\":\"one\",\"id\":\"l\",\"title\":\"Brunch\",\"can\":" CAN_ALL ","
		 "\"start\":" TOKYO("20270107T110000") ",\"end\":" TOKYO("20270107T120000") "}");
	account_sync(&account, work, items, 1U);
	items_clear(items, 1U);
	view = reader_read(reader);
	CHECK(view != NULL);
	if (view != NULL) {
		lunch = view_event(view, key);
		CHECK(lunch != NULL && strcmp(lunch->group->master->title, "Brunch") == 0);
		CHECK(lunch != NULL && lunch->etag == NULL);
	}
	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}

/* Records that cannot be read are counted and do not hide the others. */
static void
test_broken(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	struct ol_item items[3];
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char key[64];

	case_setup(&account, base, "broken", work, birthdays);
	item_set(&items[0], "bad", "{not json");
	item_set(&items[1], "new", "{\"v\":2,\"kind\":\"one\",\"id\":\"new\"}");
	item_set(&items[2], "orphan", "{\"v\":1,\"kind\":\"change\",\"id\":\"orphan\",\"series\":\"i/x/none\",\"original\":\"20270112T100000\",\"title\":\"Lost\","
		 "\"start\":" TOKYO("20270112T150000") ",\"end\":" TOKYO("20270112T160000") "}");
	account_sync(&account, work, items, 3U);
	items_clear(items, 3U);
	account_record(&account, "k/cal/0000000000000000", "{broken");

	reader = reader_open(&account);
	view = reader_read(reader);
	CHECK(view != NULL);
	if (view != NULL) {
		CHECK(view->unreadable == 3U);
		CHECK(view->count == 2U);
		CHECK(view_events(view) == 2U);
		key_of(key, sizeof(key), work, "orphan");
		CHECK(view_event(view, key) == NULL);
	}
	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}

/* An account directory without a table is not there. */
static void
test_missing(
	const char *base)
{
	struct ca_reader *reader;
	struct ol_card card;
	char path[600];
	int made;
	int error;

	(void)snprintf(path, sizeof(path), "%s/empty", base);
	made = mkdir(path, 0700);
	CHECK(made == 0);
	memset(&card, 0, sizeof(card));
	reader = NULL;
	error = ca_reader_open(path, &card, &reader);
	CHECK(error == ENOENT);
	CHECK(reader == NULL);
}

/* Reading a large account is timed; the time is not a pass condition. */
static void
test_many(
	const char *base)
{
	static struct ol_item items[TEST_PAGE_MAX];
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	struct timespec start;
	struct timespec end;
	char stream[CE_STREAM_ROOM];
	char series_key[64];
	char text[1024];
	char id[24];
	double seconds;
	int made;
	int filled;
	int at;

	account_make(&account, base, "many");
	account_calendar(&account, "C1", "Work", 0, 1, stream);

	/* A thousand series with one changed turn each, the rest single events. */
	filled = 0;
	for (made = 0; made < TEST_MANY_ITEMS; made++) {
		(void)snprintf(id, sizeof(id), "m%05d", made);
		if (made < TEST_MANY_SERIES) {
			(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"%s\",\"title\":\"S\",\"start\":%s,\"end\":%s,\"rules\":[\"RRULE:FREQ=WEEKLY;COUNT=4\"]}",
				       id, TOKYO("20270105T100000"), TOKYO("20270105T110000"));
		} else if (made < 2 * TEST_MANY_SERIES) {
			(void)snprintf(series_key, sizeof(series_key), "i/%s/m%05d", stream, made - TEST_MANY_SERIES);
			(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"change\",\"id\":\"%s\",\"series\":\"%s\",\"original\":\"20270112T100000\",\"title\":\"T\",\"start\":%s,\"end\":%s}",
				       id, series_key, TOKYO("20270112T150000"), TOKYO("20270112T160000"));
		} else {
			(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"%s\",\"title\":\"O\",\"start\":%s,\"end\":%s}",
				       id, TOKYO("20270107T120000"), TOKYO("20270107T130000"));
		}
		item_set(&items[filled], id, text);
		filled++;
		if (filled == TEST_PAGE_MAX || made == TEST_MANY_ITEMS - 1) {
			account_sync(&account, stream, items, (size_t)filled);
			items_clear(items, (size_t)filled);
			filled = 0;
		}
	}

	reader = reader_open(&account);
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	view = reader_read(reader);
	(void)clock_gettime(CLOCK_MONOTONIC, &end);
	CHECK(view != NULL);
	if (view != NULL) {
		CHECK(view->unreadable == 0U);
		CHECK(view_events(view) == (size_t)(TEST_MANY_ITEMS - TEST_MANY_SERIES));
	}
	seconds = (double)(end.tv_sec - start.tv_sec) + (double)(end.tv_nsec - start.tv_nsec) / 1e9;
	at = (int)(seconds * 1000.0);
	printf("calendar-account-read: read %d items in %d ms\n", TEST_MANY_ITEMS, at);
	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}

/*
 * A change put while its event was still new is shown on the event the
 * service made of it, and the reader tells the event's key now.
 */
static void
test_made(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	const struct ca_event *lunch;
	struct ca_event held;
	struct ce_changes changes;
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char temporary[128];
	char mapping[160];
	char key[64];
	char now[64];
	char uuid[37];
	char short_room[8];
	int round;
	int error;

	case_setup(&account, base, "made", work, birthdays);
	key_of(key, sizeof(key), work, "l");
	reader = reader_open(&account);
	view = reader_read(reader);
	lunch = view_event(view, key);
	CHECK(lunch != NULL);
	if (lunch == NULL)
		exit(1);

	/* The key the event had before the service made it. */
	(void)snprintf(temporary, sizeof(temporary), "i/%s/new-9a0b1c2d-3e4f-4a5b-8c6d-7e8f9a0b1c2d", work);
	(void)snprintf(mapping, sizeof(mapping), "a/%s", temporary);

	/* A title change made on the temporary key, while the daemon has not taken it. */
	held = *lunch;
	held.key = temporary;
	change_title(&held, "Dinner", &changes);
	change_put(&account, &changes, uuid);
	ce_changes_clear(&changes);
	ca_view_free(view);

	/* The daemon made the event, under the key the item now has. */
	account_record(&account, mapping, key);

	error = ca_reader_key(reader, temporary, now, sizeof(now));
	CHECK(error == 0 && strcmp(now, key) == 0);
	error = ca_reader_key(reader, key, now, sizeof(now));
	CHECK(error == 0 && strcmp(now, key) == 0);
	error = ca_reader_key(reader, temporary, short_room, sizeof(short_room));
	CHECK(error == ERANGE);

	/* Shown once, both while it waits in incoming/ and once it is in q/. */
	for (round = 0; round < 2; round++) {
		if (round == 1)
			account_take(&account);
		view = reader_read(reader);
		CHECK(view != NULL);
		if (view == NULL)
			continue;
		CHECK(view_events(view) == 2U);
		CHECK(view_event(view, temporary) == NULL);
		lunch = view_event(view, key);
		CHECK(lunch != NULL);
		if (lunch != NULL) {
			CHECK(strcmp(lunch->group->master->title, "Dinner") == 0);
			CHECK(lunch->marks == CE_WAITING);
			CHECK(strcmp(lunch->last, uuid) == 0);
		}
		ca_view_free(view);
	}
	ca_reader_close(reader);
	account_close(&account);
}

/* Makes the change of one field of an event, or of one of its turns. */
static void
change_value(
	const struct ca_event *event,
	unsigned reach,
	const char *name,
	unsigned field,
	const char *text,
	struct ce_changes *changes)
{
	struct ce_target target;
	struct ce_edit edit;
	struct ce_event *seen;
	int error;

	error = ce_event_copy(event->group->master, &seen);
	CHECK(error == 0);
	if (name != NULL)
		(void)snprintf(seen->original, sizeof(seen->original), "%s", name);
	if (field == CE_F_TITLE)
		error = ce_event_text(&seen->title, text);
	else
		error = ce_event_text(&seen->place, text);
	CHECK(error == 0);

	memset(&target, 0, sizeof(target));
	target.group = event->group;
	target.key = event->key;
	target.etag = event->etag;
	memset(&edit, 0, sizeof(edit));
	edit.event = seen;
	edit.fields = field;
	error = ce_change_edit(&target, reach, name, &edit, 0, changes);
	CHECK(error == 0);
	if (changes->count != 1U)
		printf("change %s: %zu\n", text, changes->count);
	CHECK(changes->count == 1U);
	ce_event_free(seen);
}

/* Puts a change, has the daemon take it and refuse it with a word. */
static void
change_refuse(
	struct account *account,
	struct ce_changes *changes,
	const char *word)
{
	char uuid[37];
	int error;

	change_put(account, changes, uuid);
	account_take(account);
	error = ol_queue_hold(account->queue, word);
	CHECK(error == 0);
	ce_changes_clear(changes);
}

/* The changes that could not be made are listed with both sides. */
static void
test_refused(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	const struct ca_refused *refused;
	struct ce_changes changes;
	struct ol_item items[1];
	struct test_hits hits;
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char series_key[64];
	char lunch_key[64];
	char path[600];
	FILE *file;

	case_setup(&account, base, "refused", work, birthdays);
	key_of(series_key, sizeof(series_key), work, "s");
	key_of(lunch_key, sizeof(lunch_key), work, "l");
	reader = reader_open(&account);
	view = reader_read(reader);
	CHECK(view != NULL);
	if (view == NULL)
		return;

	/* A place here, a series title, one turn's place, and a file nobody can read. */
	change_value(view_event(view, lunch_key), CE_REACH_ALL, NULL, CE_F_PLACE, "Room B", &changes);
	change_refuse(&account, &changes, "conflict");
	change_value(view_event(view, series_key), CE_REACH_ALL, NULL, CE_F_TITLE, "Review", &changes);
	change_refuse(&account, &changes, "needs");
	change_value(view_event(view, series_key), CE_REACH_ONE, "20270126T100000", CE_F_PLACE, "Room D", &changes);
	change_refuse(&account, &changes, "unknown");
	ca_view_free(view);
	(void)snprintf(path, sizeof(path), "%s/incoming/10000000000000000000-11111111-1111-4111-8111-111111111111.json", account.path);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fputs("{", file);
	fclose(file);
	account_take(&account);

	/* The service's place changed meanwhile. */
	item_set(&items[0], "l", "{\"v\":1,\"kind\":\"one\",\"id\":\"l\",\"etag\":\"etag-l2\",\"title\":\"Lunch\",\"place\":\"Room C\",\"can\":" CAN_ALL ","
		 "\"start\":" TOKYO("20270107T120000") ",\"end\":" TOKYO("20270107T130000") "}");
	account_sync(&account, work, items, 1U);
	items_clear(items, 1U);

	view = reader_read(reader);
	CHECK(view != NULL);
	if (view == NULL)
		return;
	CHECK(view->refused_count == 4U);
	if (view->refused_count != 4U)
		return;
	CHECK(view->refused[0].seq < view->refused[1].seq && view->refused[1].seq < view->refused[2].seq && view->refused[2].seq < view->refused[3].seq);

	/* The example: C on the service, B here. */
	refused = &view->refused[0];
	CHECK(strcmp(refused->error, "conflict") == 0);
	CHECK(refused->op == CE_OP_CHANGE && refused->fields == CE_F_PLACE);
	CHECK(refused->calendar == 0U && refused->gone == 0 && refused->part == 0 && refused->name[0] == '\0');
	CHECK(strcmp(refused->title, "Lunch") == 0);
	CHECK(refused->theirs != NULL && refused->theirs->master->place != NULL && strcmp(refused->theirs->master->place, "Room C") == 0);
	CHECK(refused->mine != NULL && strcmp(refused->mine->master->place, "Room B") == 0);

	/* The series keeps its title on the service; here it has both changes. */
	refused = &view->refused[1];
	CHECK(strcmp(refused->error, "needs") == 0);
	CHECK(refused->fields == CE_F_TITLE && strcmp(refused->title, "Review") == 0);
	CHECK(refused->theirs != NULL && strcmp(refused->theirs->master->title, "Standup") == 0);
	CHECK(refused->mine != NULL && strcmp(refused->mine->master->title, "Review") == 0);
	refused = &view->refused[2];
	CHECK(strcmp(refused->error, "unknown") == 0);
	CHECK(refused->op == CE_OP_CHANGE_ONE && strcmp(refused->name, "20270126T100000") == 0);
	CHECK(refused->fields == CE_F_PLACE && refused->gone == 0);
	CHECK(refused->mine != NULL);
	if (refused->mine != NULL) {
		turns_of(refused->mine, &hits);
		CHECK(hits.count == 3U && strcmp(hits.title[0], "Review") == 0);
	}

	/* What could not be read names nothing. */
	refused = &view->refused[3];
	CHECK(strcmp(refused->error, "unreadable") == 0);
	CHECK(refused->op == 0U && refused->fields == 0U && refused->calendar == SIZE_MAX);
	CHECK(refused->title != NULL && refused->title[0] == '\0' && refused->theirs == NULL && refused->mine == NULL);

	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}

/* What the service removed meanwhile: a whole event, a turn, and one never in the table. */
static void
test_refused_gone(
	const char *base)
{
	struct account account;
	struct ca_reader *reader;
	struct ca_view *view;
	const struct ca_refused *refused;
	struct ce_changes changes;
	struct ol_item items[2];
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char series_key[64];
	char lunch_key[64];
	char never_key[64];
	char turn[512];

	case_setup(&account, base, "taken", work, birthdays);
	key_of(series_key, sizeof(series_key), work, "s");
	key_of(lunch_key, sizeof(lunch_key), work, "l");
	reader = reader_open(&account);
	view = reader_read(reader);
	CHECK(view != NULL);
	if (view == NULL)
		return;
	change_value(view_event(view, lunch_key), CE_REACH_ALL, NULL, CE_F_TITLE, "Dinner", &changes);
	change_refuse(&account, &changes, "conflict");
	change_value(view_event(view, series_key), CE_REACH_ONE, "20270126T100000", CE_F_TITLE, "Planning", &changes);
	change_refuse(&account, &changes, "conflict");

	/* One made of an event the table never had. */
	change_value(view_event(view, lunch_key), CE_REACH_ALL, NULL, CE_F_TITLE, "Lost", &changes);
	key_of(never_key, sizeof(never_key), work, "z");
	free(changes.change[0].object);
	changes.change[0].object = strdup(never_key);
	CHECK(changes.change[0].object != NULL);
	change_refuse(&account, &changes, "conflict");
	ca_view_free(view);

	/* The service removes the lunch and the fourth turn. */
	item_gone(&items[0], "l");
	(void)snprintf(turn, sizeof(turn), "{\"v\":1,\"kind\":\"gone\",\"id\":\"g2\",\"series\":\"%s\",\"original\":\"20270126T100000\"}", series_key);
	item_set(&items[1], "g2", turn);
	account_sync(&account, work, items, 2U);
	items_clear(items, 2U);

	view = reader_read(reader);
	CHECK(view != NULL);
	if (view == NULL)
		return;
	CHECK(view->refused_count == 3U);
	if (view->refused_count != 3U)
		return;

	/* The last value of a removed event is shown with the change. */
	refused = &view->refused[0];
	CHECK(refused->gone == 1 && refused->theirs == NULL);
	CHECK(refused->mine != NULL && strcmp(refused->mine->master->title, "Dinner") == 0);
	CHECK(strcmp(refused->title, "Dinner") == 0);

	/* A removed turn stands alone, on its own day. */
	refused = &view->refused[1];
	CHECK(refused->gone == 1 && refused->theirs != NULL);
	CHECK(refused->mine != NULL && refused->mine->rule_count == 0U);
	CHECK(refused->mine != NULL && strcmp(refused->mine->master->title, "Planning") == 0);
	CHECK(refused->mine != NULL && refused->mine->master->start.clock.day == 26);
	CHECK(refused->mine != NULL && refused->mine->master->start.clock.hour == 10);

	/* Nothing is left of the last. */
	refused = &view->refused[2];
	CHECK(refused->gone == 1 && refused->theirs == NULL && refused->mine == NULL);
	CHECK(strcmp(refused->title, "Lost") == 0);

	ca_view_free(view);
	ca_reader_close(reader);
	account_close(&account);
}
