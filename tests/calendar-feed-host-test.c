/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the thread that reads the accounts' tables for Calendar
 * (calendar/feed.[ch]).
 *
 * The test is the daemon (it writes the tables and, in the watch case,
 * serves the control socket) and the application that takes the snapshots.
 *
 *   calendar-feed-host-test DIRECTORY [watch]
 *
 * DIRECTORY must be empty; each case builds its home in it.  Without
 * `watch` the cases that look by time run (the build shortens the times to
 * look); with it the case of the control socket runs (the build lengthens
 * them).
 */

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/calendar.h"
#include "userland/desktop/calendar/core/copy.h"
#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/overlay.h"
#include "userland/desktop/calendar/feed.h"
#include "userland/desktop/calendar/model.h"
#include "userland/desktop/calendar/wish.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/sync.h"

#include <errno.h>
#include <poll.h>
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* The items of one page, and how many the timing uses. */
#define TEST_PAGE_MAX		500
#define TEST_MANY_SERIES	1000
#define TEST_MANY_ITEMS		10000

/* The longest wait for something that must come, in milliseconds. */
#define TEST_WAIT_MS		10000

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
	char path[600];
	char id[33];
	struct ol_db *db;
	struct ol_queue *queue;
};

/* The items one sync run hands over, and the mark it ends with. */
struct page_source {
	struct ol_item *items;
	size_t count;
	char done[32];
};

/* The daemon's control socket, served on a thread of the test. */
struct daemon {
	pthread_t thread;
	pthread_mutex_t lock;
	char path[800];
	char told[33];
	int stop;
	int ready;
	unsigned fronts;
	unsigned syncs;

	/* What a discard or retry is answered, and what was last asked. */
	int silent;
	int reply_error;
	unsigned asked_op;
	unsigned asks;
	char asked[256];
	char account[600];		/* where incoming/ is counted at a discard; "" for none */
	unsigned incoming_then;
};

/* The calendars of the examples, by their streams. */
struct streams {
	char work[CE_STREAM_ROOM];
	char birthdays[CE_STREAM_ROOM];
	char home[CE_STREAM_ROOM];
};

/* The changes that wait in an account's incoming/, in the order they were put. */
struct spool {
	size_t count;
	struct {
		char uuid[37];
		char after[37];
		char object[128];
		unsigned op;
		char base[64];
		char *patch;		/* its JSON text */
	} change[8];
};

/* What the test's daemon answers when it sends a change. */
struct sent {
	const char *key;
	const char *value;
};

/*
 * What the wrapped ol_incoming_put does to the next changes the feed puts:
 * the call that ends the process (before it, 1 or 2; after the second, 3)
 * or that fails (2); 0: nothing.
 */
static unsigned put_end;
static unsigned put_fail;
static unsigned put_calls;

/* Set while a copy's writing is to find no room left. */
static int disk_full;

/* How many checks failed so far; only the main thread counts. */
static int failures;

/* How many times the feed called ready. */
static pthread_mutex_t ready_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned ready_count;

static void test_check(int ok, int line, const char *text);
static void test_ready(void *context);
static unsigned test_ready_count(void);
static void test_sleep(unsigned milliseconds);
static double test_ms(const struct timespec *from);
static void home_make(const char *base, const char *name, char *kind, size_t room);
static unsigned account_how(void *context, const struct ol_change *change);
static void account_card(const char *kind, const char *id, const char *address);
static void account_make(struct account *account, const char *kind, const char *id, const char *address);
static void account_close(struct account *account);
static void account_calendar(struct account *account, const char *id, const char *name, int order, int first, char stream[CE_STREAM_ROOM]);
static void account_record(struct account *account, const char *key, const char *value);
static void account_sync(struct account *account, const char *stream, struct ol_item *items, size_t count);
static void page_fetch(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void item_set(struct ol_item *item, const char *id, const char *text);
static void items_clear(struct ol_item *items, size_t count);
static void lunch_put(struct account *account, const char *stream, const char *title);
static void dinner_put(struct account *account, const char *stream, const char *title);
static void examples_make(const char *kind, struct account *a, struct account *b, struct streams *streams);
static struct cal_days days_of(int year);
static struct cf_snapshot *snapshot_wait(struct cf_feed *feed);
static struct cf_snapshot *snapshot_join(struct cf_feed *feed, struct cf_snapshot *held);
static const struct cf_account *account_of(const struct cf_snapshot *snapshot, const char *id);
static const struct ca_event *event_of(const struct cf_snapshot *snapshot, const char *stream, const char *id);
static int turn_of(const struct cf_snapshot *snapshot, int year, int month, int day, const char *title, struct cal_turn *turn);
static void test_accounts(const char *base);
static void test_many(const char *base);
static void *daemon_run(void *argument);
static int64_t daemon_now(void);
static unsigned daemon_count(struct daemon *daemon, unsigned *count);
static void test_watch(const char *base);
static void daemon_start(struct daemon *daemon, const char *kind);
static void daemon_stop(struct daemon *daemon);
static void daemon_note(struct daemon *daemon, const struct ol_control_request *request);
static void running_wait(struct cf_feed *feed);
static int asked_is(const char *json, uint64_t seq, int twice);
static uint64_t refuse(struct cf_feed *feed, struct account *account, struct cf_snapshot **held, const char *stream, const char *title);
static uint64_t refuse_item(struct cf_feed *feed, struct account *account, struct cf_snapshot **held, const char *stream, const char *id, const char *title);
static int settle(struct cf_feed *feed, uint64_t seq, unsigned how, struct cf_snapshot **held, int *error, int *half);
static int settle_wait(struct cf_feed *feed, struct cf_snapshot **held, int *error, int *half);
static void test_settle(const char *base);
static void test_remake_days(const char *base, const char *name, int apart);
static int turn_starts(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void test_create(const char *base);
static void test_reach(const char *base);
static void test_changed(const char *base);
static void test_rules_cut(const char *base);
static void test_answer(const char *base);
static void test_stopped(const char *base);
static void test_gone(const char *base);
static void test_copy(const char *base);
static int copy_put(struct cf_feed *feed, struct cal_wish *wish, struct cf_snapshot **held, int *error, unsigned *lacks, struct cal_date span[2]);
static struct cal_wish *copy_wish(const struct cf_snapshot *snapshot, const char *account, const char *stream, const char *id, const char *folder, const char *to);
static struct cal_wish *copy_local(const char *text, const char *to);
static size_t folder_files(const char *folder, char *name, size_t room);
static struct ce_group *file_group(const char *folder, char *text, size_t room);
int __real_fsync(int fd);
int __wrap_fsync(int fd);
static struct cf_snapshot *feed_open_on(const char *kind, struct cf_feed **feed);
static struct cal_wish *wish_on(const struct cf_snapshot *snapshot, const char *account, const char *stream, const char *id, unsigned kind, unsigned reach, const char *name, const char *title);
static unsigned count_turns(struct cf_snapshot *snapshot, const char *first, const char *second);
static void daemon_send(struct account *account, const char *key, const char *value);
static void send_answer(void *context, struct ol_change *change, const void *item, size_t length, struct ol_settle *settle, struct ol_outcome *outcome);
static unsigned send_probe(void *context, struct ol_change *change, struct ol_settle *settle, struct ol_outcome *outcome);
int __real_ol_incoming_put(const char *directory, const struct ol_change *change, int payload, char uuid[37]);
int __wrap_ol_incoming_put(const char *directory, const struct ol_change *change, int payload, char uuid[37]);
static struct cal_wish *wish_new_event(const char *account, const char *stream, const char *title, int day, int all_day, const char *rule);
static int wish_put(struct cf_feed *feed, struct cal_wish *wish, struct cf_snapshot **held, int *error, int *half);
static void spool_read(const struct account *account, struct spool *spool);
static int spool_each(void *context, const struct ol_change *change);
static void spool_clear(struct spool *spool);
static const char *patch_text(const char *patch, const char *first, const char *second, const char *third, const char *fourth, char *text, size_t room);

/*
 * Runs the cases asked for, each in its own home, and reports the failures.
 */
int
main(
	int argc,
	char **argv)
{
	char store[600];
	int error;
	int watch;

	/* Refuses a run without the directory to work in. */
	if (argc != 2 && argc != 3) {
		fprintf(stderr, "usage: %s DIRECTORY [watch]\n", argv[0]);
		return 2;
	}
	watch = argc == 3;

	/* The store of the local calendars is empty; the model is used without its thread. */
	(void)setenv("TZ", "Asia/Tokyo", 1);
	tzset();
	(void)snprintf(store, sizeof(store), "%s/store", argv[1]);
	error = cal_store_begin(store);
	CHECK(error == 0);

	if (watch) {
		test_watch(argv[1]);
		test_settle(argv[1]);
		test_remake_days(argv[1], "s3", 0);
		test_remake_days(argv[1], "s4", 1);
	} else {
		test_accounts(argv[1]);
		test_create(argv[1]);
		test_reach(argv[1]);
		test_changed(argv[1]);
		test_rules_cut(argv[1]);
		test_stopped(argv[1]);
		test_gone(argv[1]);
		test_answer(argv[1]);
		test_copy(argv[1]);
		test_many(argv[1]);
	}

	cal_model_close();
	cal_store_close();
	if (failures != 0) {
		printf("calendar-feed: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every case passed. */
	printf("calendar-feed: PASS\n");
	return 0;
}

/* The log the store asks for: nothing is written, so nothing of an account is shown. */
void
cal_log(
	const char *format,
	...)
{
	(void)format;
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

/* Counts the calls of ready (on the feed's thread). */
static void
test_ready(
	void *context)
{
	(void)context;

	(void)pthread_mutex_lock(&ready_lock);
	ready_count++;
	(void)pthread_mutex_unlock(&ready_lock);
}

/* Reads the count of ready's calls. */
static unsigned
test_ready_count(void)
{
	unsigned count;

	(void)pthread_mutex_lock(&ready_lock);
	count = ready_count;
	(void)pthread_mutex_unlock(&ready_lock);

	return count;
}

/* Waits. */
static void
test_sleep(
	unsigned milliseconds)
{
	(void)usleep((useconds_t)milliseconds * 1000U);
}

/* The milliseconds since a time of the monotonic clock. */
static double
test_ms(
	const struct timespec *from)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	return (double)(now.tv_sec - from->tv_sec) * 1000.0 + (double)(now.tv_nsec - from->tv_nsec) / 1000000.0;
}

/* Makes a home of its own for a case, and gives its directory of the kind calendar. */
static void
home_make(
	const char *base,
	const char *name,
	char *kind,
	size_t room)
{
	char home[600];
	int made;
	int error;

	(void)snprintf(home, sizeof(home), "%s/%s", base, name);
	made = mkdir(home, 0700);
	CHECK(made == 0);
	(void)setenv("HOME", home, 1);
	error = ol_kind_directory("calendar", kind, room);
	CHECK(error == 0);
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

/* Makes an account's directory with the card the daemon writes. */
static void
account_card(
	const char *kind,
	const char *id,
	const char *address)
{
	char path[700];
	FILE *file;
	int made;

	(void)snprintf(path, sizeof(path), "%s/%s", kind, id);
	made = mkdir(path, 0700);
	CHECK(made == 0);
	(void)snprintf(path, sizeof(path), "%s/%s/account.json", kind, id);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fprintf(file, "{\"id\":\"%s\",\"service\":1,\"address\":\"%s\"}\n", id, address);
	(void)fclose(file);
}

/* Makes an account with its card, table and queue. */
static void
account_make(
	struct account *account,
	const char *kind,
	const char *id,
	const char *address)
{
	struct ol_queue_ops operations;
	char table[700];
	int error;

	account_card(kind, id, address);
	memset(account, 0, sizeof(*account));
	(void)snprintf(account->id, sizeof(account->id), "%s", id);
	(void)snprintf(account->path, sizeof(account->path), "%s/%s", kind, id);
	(void)snprintf(table, sizeof(table), "%s/data.db", account->path);
	error = ol_db_open(table, OL_DB_WRITE, &account->db, NULL);
	CHECK(error == 0);

	memset(&operations, 0, sizeof(operations));
	operations.how = account_how;
	error = ol_queue_open(account->db, account->path, 0U, &operations, NULL, &account->queue);
	CHECK(error == 0);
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

/* Writes the single event of the Work calendar. */
static void
lunch_put(
	struct account *account,
	const char *stream,
	const char *title)
{
	struct ol_item item;
	char text[1024];

	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"l\",\"etag\":\"etag-%s\",\"title\":\"%s\",\"can\":" CAN_ALL ","
		       "\"start\":" TOKYO("20270107T120000") ",\"end\":" TOKYO("20270107T130000") "}", title, title);
	item_set(&item, "l", text);
	account_sync(account, stream, &item, 1U);
	items_clear(&item, 1U);
}

/* Writes the single event of the Home calendar. */
static void
dinner_put(
	struct account *account,
	const char *stream,
	const char *title)
{
	struct ol_item item;
	char text[1024];

	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"h\",\"etag\":\"etag-%s\",\"title\":\"%s\",\"can\":" CAN_ALL ","
		       "\"start\":" TOKYO("20270107T190000") ",\"end\":" TOKYO("20270107T200000") "}", title, title);
	item_set(&item, "h", text);
	account_sync(account, stream, &item, 1U);
	items_clear(&item, 1U);
}

/* Two accounts: Work and Birthdays with a series, a single and a yearly event; Home with a single one. */
static void
examples_make(
	const char *kind,
	struct account *a,
	struct account *b,
	struct streams *streams)
{
	struct ol_item item;
	char text[1024];

	account_make(a, kind, "acct-a", "a@example.com");
	account_calendar(a, "C1", "Work", 0, 1, streams->work);
	account_calendar(a, "C2", "Birthdays", 1, 0, streams->birthdays);
	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"s\",\"etag\":\"etag-s\",\"title\":\"Standup\",\"can\":%s,"
		       "\"start\":%s,\"end\":%s,\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\"]}",
		       CAN_ALL, TOKYO("20270105T100000"), TOKYO("20270105T110000"));
	item_set(&item, "s", text);
	account_sync(a, streams->work, &item, 1U);
	items_clear(&item, 1U);
	lunch_put(a, streams->work, "Lunch");
	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"y\",\"etag\":\"etag-y\",\"title\":\"Yearly\",\"can\":%s,"
		       "\"start\":%s,\"end\":%s,\"rules\":[\"RRULE:FREQ=YEARLY\"]}",
		       CAN_ALL, TOKYO("20270109T090000"), TOKYO("20270109T100000"));
	item_set(&item, "y", text);
	account_sync(a, streams->birthdays, &item, 1U);
	items_clear(&item, 1U);

	account_make(b, kind, "acct-b", "b@example.com");
	account_calendar(b, "C9", "Home", 0, 1, streams->home);
	dinner_put(b, streams->home, "Dinner");
}

/* The days around January of a year, today at the end of 2026. */
static struct cal_days
days_of(
	int year)
{
	struct cal_days days;

	memset(&days, 0, sizeof(days));
	days.from.year = year - 1;
	days.from.month = 12;
	days.from.day = 1;
	days.to.year = year;
	days.to.month = 3;
	days.to.day = 1;
	days.today.year = 2026;
	days.today.month = 12;
	days.today.day = 30;

	return days;
}

/* Waits for a snapshot that was not taken; NULL when none came. */
static struct cf_snapshot *
snapshot_wait(
	struct cf_feed *feed)
{
	struct cf_snapshot *snapshot;
	struct timespec start;
	double spent;
	int taken;

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		taken = cf_take(feed, &snapshot);
		if (taken)
			return snapshot;
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			return NULL;
		test_sleep(5U);
	}
}

/* Waits for a snapshot and shows it; the one held is freed after it is shown. */
static struct cf_snapshot *
snapshot_join(
	struct cf_feed *feed,
	struct cf_snapshot *held)
{
	struct cf_snapshot *snapshot;

	snapshot = snapshot_wait(feed);
	CHECK(snapshot != NULL);
	if (snapshot == NULL)
		return held;
	CHECK(snapshot->part != NULL);
	cal_model_join(snapshot->part);
	snapshot->part = NULL;
	cf_snapshot_free(held);

	return snapshot;
}

/* Finds an account of a snapshot by its id, or NULL. */
static const struct cf_account *
account_of(
	const struct cf_snapshot *snapshot,
	const char *id)
{
	size_t at;
	int order;

	if (snapshot == NULL)
		return NULL;
	for (at = 0; at < snapshot->account_count; at++) {
		order = strcmp(snapshot->accounts[at].id, id);
		if (order == 0)
			return &snapshot->accounts[at];
	}

	return NULL;
}

/* Finds an event of a snapshot by its stream and id, or NULL. */
static const struct ca_event *
event_of(
	const struct cf_snapshot *snapshot,
	const char *stream,
	const char *id)
{
	char key[64];
	size_t at;
	int order;
	int error;

	if (snapshot == NULL)
		return NULL;
	error = ol_key(key, sizeof(key), stream, id);
	CHECK(error == 0);
	for (at = 0; at < snapshot->event_count; at++) {
		order = strcmp(snapshot->events[at]->key, key);
		if (order == 0)
			return snapshot->events[at];
	}

	return NULL;
}

/* Finds a day's turn by its title in the model's picture: 1 with the turn. */
static int
turn_of(
	const struct cf_snapshot *snapshot,
	int year,
	int month,
	int day,
	const char *title,
	struct cal_turn *turn)
{
	const struct cal_picture *picture;
	struct cal_turn turns[32];
	struct cal_date date;
	size_t count;
	size_t at;
	int order;

	memset(turn, 0, sizeof(*turn));
	if (snapshot == NULL)
		return 0;
	date.year = year;
	date.month = month;
	date.day = day;
	picture = cal_model_take();
	count = cal_picture_day(picture, &date, turns, 32, NULL);
	for (at = 0; at < count; at++) {
		order = strcmp(turns[at].title, title);
		if (order == 0) {
			*turn = turns[at];
			return 1;
		}
	}

	return 0;
}

/* F1 to F5: what the accounts hold, changes that wait, accounts coming and going, a broken table, and no work when nothing changes. */
static void
test_accounts(
	const char *base)
{
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cf_snapshot *extra;
	const struct cf_account *entry;
	const struct ca_event *event;
	struct ce_changes *changes;
	struct ce_target target;
	struct ce_edit edit;
	struct ce_event *seen;
	struct cal_turn turn;
	struct cal_days days;
	char kind[700];
	char from[800];
	char to[800];
	char key[64];
	char uuid[37];
	unsigned char header[64];
	unsigned before;
	unsigned after;
	FILE *file;
	size_t index;
	size_t written;
	int error;
	int found;
	int order;

	home_make(base, "f", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);

	/* F1: two accounts, three calendars, a series and single events. */
	feed = NULL;
	error = cf_open(kind, test_ready, NULL, &feed);
	CHECK(error == 0);
	if (error != 0)
		return;
	days = days_of(2027);
	cf_days(feed, &days);
	held = snapshot_join(feed, NULL);
	CHECK(held != NULL);
	if (held == NULL) {
		cf_close(feed);
		return;
	}
	CHECK(test_ready_count() >= 1U);
	CHECK(held->account_count == 2U);
	CHECK(held->calendar_count == 3U);
	entry = account_of(held, "acct-a");
	CHECK(entry != NULL && entry->first == 0U && entry->count == 2U && entry->service == 1U);
	CHECK(entry != NULL && strcmp(entry->address, "a@example.com") == 0);
	entry = account_of(held, "acct-b");
	CHECK(entry != NULL && entry->first == 2U && entry->count == 1U);
	for (index = 0; index < held->calendar_count; index++) {
		(void)snprintf(key, sizeof(key), "%s/%s", index < 2U ? "acct-a" : "acct-b", held->sources[index]->info.stream);
		CHECK(strcmp(held->calendars[index].key, key) == 0);
		CHECK(strcmp(held->calendars[index].name, held->sources[index]->info.name) == 0);
		CHECK(held->calendars[index].shown == 1);
		CHECK(held->calendars[index].can_write == 1);
		CHECK(held->calendars[index].color != 0U);
	}
	found = turn_of(held, 2027, 1, 7, "Lunch", &turn);
	CHECK(found);
	if (found) {
		CHECK(turn.item >= 0 && (size_t)turn.item < held->event_count);
		(void)ol_key(key, sizeof(key), streams.work, "l");
		if (turn.item >= 0 && (size_t)turn.item < held->event_count) {
			order = strcmp(held->events[turn.item]->key, key);
			CHECK(order == 0);
		}
		CHECK((turn.marks & CAL_TURN_WAITING) == 0U);
	}
	found = turn_of(held, 2027, 1, 7, "Dinner", &turn);
	CHECK(found);
	found = turn_of(held, 2027, 1, 12, "Standup", &turn);
	CHECK(found);

	/* F2: a change put into incoming/ is shown at the next look, waiting. */
	event = event_of(held, streams.work, "l");
	CHECK(event != NULL);
	if (event != NULL) {
		changes = calloc(1U, sizeof(*changes));
		CHECK(changes != NULL);
		error = ce_event_copy(event->group->master, &seen);
		CHECK(error == 0);
		error = ce_event_text(&seen->title, "Brunch");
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
		uuid[0] = '\0';
		error = ol_incoming_put(a.path, &changes->change[0], -1, uuid);
		CHECK(error == 0);
		ce_event_free(seen);
		ce_changes_clear(changes);
		free(changes);
	}
	cf_look(feed);
	held = snapshot_join(feed, held);
	found = turn_of(held, 2027, 1, 7, "Brunch", &turn);
	CHECK(found);
	CHECK((turn.marks & CAL_TURN_WAITING) != 0U);

	/* F3: a new account without a table, and one gone. */
	account_card(kind, "acct-c", "c@example.com");
	cf_look(feed);
	held = snapshot_join(feed, held);
	CHECK(held->account_count == 3U);
	entry = account_of(held, "acct-c");
	CHECK(entry != NULL && entry->count == 0U);
	(void)snprintf(from, sizeof(from), "%s/acct-c", kind);
	(void)snprintf(to, sizeof(to), "%s/gone-acct-c", kind);
	error = rename(from, to);
	CHECK(error == 0);
	cf_look(feed);
	held = snapshot_join(feed, held);
	CHECK(held->account_count == 2U);
	CHECK(account_of(held, "acct-c") == NULL);

	/* F4: a table the reader refuses keeps what was shown; the other account goes on. */
	account_close(&a);
	memset(header, 0, sizeof(header));
	memcpy(header, "OLDB0002", 8U);
	memcpy(header + 16, "OLDB0002", 8U);
	(void)snprintf(from, sizeof(from), "%s/acct-a/data.other", kind);
	(void)snprintf(to, sizeof(to), "%s/acct-a/data.db", kind);
	file = fopen(from, "w");
	CHECK(file != NULL);
	written = file == NULL ? 0U : fwrite(header, 1U, sizeof(header), file);
	CHECK(written == sizeof(header));
	if (file != NULL)
		(void)fclose(file);
	error = rename(from, to);
	CHECK(error == 0);
	dinner_put(&b, streams.home, "Supper");
	cf_look(feed);
	held = snapshot_join(feed, held);
	found = turn_of(held, 2027, 1, 7, "Supper", &turn);
	CHECK(found);
	found = turn_of(held, 2027, 1, 7, "Brunch", &turn);
	CHECK(found);
	test_sleep(500U);
	extra = NULL;
	error = cf_take(feed, &extra);
	CHECK(error == 0);
	cf_snapshot_free(extra);

	/* F5: twenty looks without a change call nothing; a range three years on shows that year's turns. */
	before = test_ready_count();
	for (index = 0; index < 20U; index++) {
		cf_look(feed);
		test_sleep(30U);
	}
	test_sleep(500U);
	after = test_ready_count();
	CHECK(after == before);
	cf_days(feed, &days);
	test_sleep(200U);
	CHECK(test_ready_count() == before);
	days = days_of(2030);
	cf_days(feed, &days);
	held = snapshot_join(feed, held);
	cal_model_range(&days.from, &days.to);
	found = turn_of(held, 2030, 1, 9, "Yearly", &turn);
	CHECK(found);
	found = turn_of(held, 2027, 1, 7, "Supper", &turn);
	CHECK(!found);

	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	account_close(&b);
}

/* F7: how long a large table takes from the start to ready; the time is not a pass condition. */
static void
test_many(
	const char *base)
{
	static struct ol_item items[TEST_PAGE_MAX];
	struct account account;
	struct cf_feed *feed;
	struct cf_snapshot *snapshot;
	struct cal_days days;
	struct timespec start;
	char kind[700];
	char stream[CE_STREAM_ROOM];
	char series_key[64];
	char text[1024];
	char id[24];
	double spent;
	unsigned before;
	int made;
	int filled;
	int error;

	home_make(base, "m", kind, sizeof(kind));
	account_make(&account, kind, "acct-a", "a@example.com");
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
		if (filled == TEST_PAGE_MAX) {
			account_sync(&account, stream, items, (size_t)filled);
			items_clear(items, (size_t)filled);
			filled = 0;
		}
	}
	if (filled != 0) {
		account_sync(&account, stream, items, (size_t)filled);
		items_clear(items, (size_t)filled);
	}

	before = test_ready_count();
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	feed = NULL;
	error = cf_open(kind, test_ready, NULL, &feed);
	CHECK(error == 0);
	if (error != 0)
		return;
	days = days_of(2027);
	cf_days(feed, &days);
	while (test_ready_count() == before) {
		spent = test_ms(&start);
		if (spent > 120000.0)
			break;
		test_sleep(2U);
	}
	spent = test_ms(&start);
	printf("calendar-feed: F7 %d items, %.0f ms to ready\n", TEST_MANY_ITEMS, spent);
	snapshot = snapshot_wait(feed);
	CHECK(snapshot != NULL);
	CHECK(snapshot != NULL && snapshot->event_count == TEST_MANY_ITEMS - TEST_MANY_SERIES);

	cf_close(feed);
	cf_snapshot_free(snapshot);
	account_close(&account);
}

/* Serves the control socket, counting what asks to come to the front or to sync, and telling a store that changed. */
static void *
daemon_run(
	void *argument)
{
	struct daemon *daemon;
	struct ol_control_server *server;
	struct ol_control_request request;
	struct pollfd descriptors[32];
	char *status;
	char told[33];
	size_t length;
	size_t count;
	uint64_t serial;
	int silent;
	int reply;
	int stop;
	int error;

	daemon = argument;
	server = NULL;
	status = NULL;
	length = 0U;
	serial = 0U;
	error = ol_control_server_open(daemon->path, "calendar", &server);
	if (error != 0)
		return NULL;
	error = ol_status_to_json("calendar", NULL, 0U, &status, &length);
	if (error != 0) {
		ol_control_server_close(server);
		return NULL;
	}

	(void)pthread_mutex_lock(&daemon->lock);
	daemon->ready = 1;
	(void)pthread_mutex_unlock(&daemon->lock);

	for (;;) {
		(void)pthread_mutex_lock(&daemon->lock);
		stop = daemon->stop;
		(void)snprintf(told, sizeof(told), "%s", daemon->told);
		daemon->told[0] = '\0';
		(void)pthread_mutex_unlock(&daemon->lock);
		if (stop)
			break;
		if (told[0] != '\0') {
			serial++;
			ol_control_server_notify_store(server, told, serial);
		}

		count = ol_control_server_fill_poll(server, descriptors, 32U);
		(void)poll(descriptors, (nfds_t)count, 20);
		(void)ol_control_server_step(server, descriptors, count, daemon_now(), status, length);
		for (;;) {
			error = ol_control_server_take(server, &request);
			if (error == 0)
				break;
			(void)pthread_mutex_lock(&daemon->lock);
			if (request.op == OL_OP_FRONT)
				daemon->fronts++;
			if (request.op == OL_OP_SYNC)
				daemon->syncs++;
			(void)pthread_mutex_unlock(&daemon->lock);
			silent = 0;
			reply = 0;
			if (request.op == OL_OP_RETRY || request.op == OL_OP_DISCARD) {
				daemon_note(daemon, &request);
				(void)pthread_mutex_lock(&daemon->lock);
				silent = daemon->silent;
				reply = daemon->reply_error;
				(void)pthread_mutex_unlock(&daemon->lock);
			}
			if (!silent)
				(void)ol_control_server_reply_error(server, request.client_id, request.request, reply);
			free(request.json);
		}
		(void)ol_control_server_flush_watches(server, daemon_now(), status, length);
	}

	free(status);
	ol_control_server_close(server);
	return NULL;
}

/* The daemon's clock in milliseconds. */
static int64_t
daemon_now(void)
{
	struct timespec now;

	(void)clock_gettime(CLOCK_MONOTONIC, &now);

	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/* Reads and clears one of the daemon's counts. */
static unsigned
daemon_count(
	struct daemon *daemon,
	unsigned *count)
{
	unsigned value;

	(void)pthread_mutex_lock(&daemon->lock);
	value = *count;
	*count = 0U;
	(void)pthread_mutex_unlock(&daemon->lock);

	return value;
}

/* F6: a store the daemon says changed is read long before the next look, and the window in front says so. */
static void
test_watch(
	const char *base)
{
	static struct daemon daemon;
	struct account account;
	struct account other;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct ol_status status;
	struct cal_turn turn;
	struct cal_days days;
	struct timespec start;
	char kind[700];
	double spent;
	unsigned total;
	int changed;
	int found;
	int ready;
	int error;

	home_make(base, "w", kind, sizeof(kind));
	examples_make(kind, &account, &other, &streams);
	(void)pthread_mutex_init(&daemon.lock, NULL);
	(void)snprintf(daemon.path, sizeof(daemon.path), "%s/control.sock", kind);
	error = pthread_create(&daemon.thread, NULL, daemon_run, &daemon);
	CHECK(error == 0);
	ready = 0;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (!ready) {
		(void)pthread_mutex_lock(&daemon.lock);
		ready = daemon.ready;
		(void)pthread_mutex_unlock(&daemon.lock);
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			break;
		test_sleep(5U);
	}
	CHECK(ready);

	feed = NULL;
	error = cf_open(kind, test_ready, NULL, &feed);
	CHECK(error == 0);
	if (error != 0)
		return;
	days = days_of(2027);
	cf_days(feed, &days);
	held = snapshot_join(feed, NULL);

	/* The daemon is followed once its state arrives. */
	changed = 0;
	memset(&status, 0, sizeof(status));
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (!changed || !status.running) {
		changed = cf_status(feed, &status);
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			break;
		test_sleep(10U);
	}
	CHECK(status.running);
	test_sleep(300U);

	/* A store changed is read at once, not at the next look. */
	lunch_put(&account, streams.work, "Moved");
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	(void)pthread_mutex_lock(&daemon.lock);
	(void)snprintf(daemon.told, sizeof(daemon.told), "%s", "acct-a");
	(void)pthread_mutex_unlock(&daemon.lock);
	held = snapshot_join(feed, held);
	spent = test_ms(&start);
	CHECK(spent < 5000.0);
	found = turn_of(held, 2027, 1, 7, "Moved", &turn);
	CHECK(found);

	/* In front, the daemon hears so at once and again; behind, no more. */
	(void)daemon_count(&daemon, &daemon.fronts);
	cf_front(feed, 1);
	total = 0U;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (total < 2U) {
		total += daemon_count(&daemon, &daemon.fronts);
		spent = test_ms(&start);
		if (spent > 3000.0)
			break;
		test_sleep(10U);
	}
	CHECK(total >= 2U);
	cf_sync(feed);
	total = 0U;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (total < 1U) {
		total += daemon_count(&daemon, &daemon.syncs);
		spent = test_ms(&start);
		if (spent > 3000.0)
			break;
		test_sleep(10U);
	}
	CHECK(total == 1U);
	cf_front(feed, 0);
	test_sleep(400U);
	(void)daemon_count(&daemon, &daemon.fronts);
	test_sleep(1000U);
	total = daemon_count(&daemon, &daemon.fronts);
	CHECK(total == 0U);

	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	(void)pthread_mutex_lock(&daemon.lock);
	daemon.stop = 1;
	(void)pthread_mutex_unlock(&daemon.lock);
	(void)pthread_join(daemon.thread, NULL);
	(void)pthread_mutex_destroy(&daemon.lock);
	account_close(&account);
	account_close(&other);
}

/* P1: a new event, a new series and a new all-day one, each put into incoming/ and shown waiting. */
static void
test_create(
	const char *base)
{
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	struct cal_turn turn;
	struct cal_days days;
	struct spool spool;
	char kind[700];
	char text[128];
	const char *zone;
	const char *value;
	int result;
	int found;
	int error;
	int half;

	home_make(base, "p", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	feed = NULL;
	error = cf_open(kind, test_ready, NULL, &feed);
	CHECK(error == 0);
	if (error != 0)
		return;
	days = days_of(2027);
	cf_days(feed, &days);
	held = snapshot_join(feed, NULL);
	zone = ce_zone_name(ce_zone_system());
	CHECK(strcmp(zone, "Asia/Tokyo") == 0);

	/* A single event: one create, its times in the zone of the system. */
	wish = wish_new_event("acct-a", streams.work, "Review", 8, 0, "");
	result = wish_put(feed, wish, &held, &error, &half);
	CHECK(result == 1 && error == 0 && half == 0);
	found = turn_of(held, 2027, 1, 8, "Review", &turn);
	CHECK(found);
	CHECK((turn.marks & CAL_TURN_WAITING) != 0U);
	spool_read(&a, &spool);
	CHECK(spool.count == 1U);
	CHECK(spool.change[0].op == CE_OP_CREATE);
	value = patch_text(spool.change[0].patch, "event", "when", "start", "z", text, sizeof(text));
	CHECK(value != NULL && strcmp(value, zone) == 0);
	spool_clear(&spool);

	/* A repeating one: its turns a week later are shown. */
	wish = wish_new_event("acct-a", streams.work, "Weekly", 11, 0, "FREQ=WEEKLY;COUNT=3");
	result = wish_put(feed, wish, &held, &error, &half);
	CHECK(result == 1 && error == 0 && half == 0);
	found = turn_of(held, 2027, 1, 18, "Weekly", &turn);
	CHECK(found);
	spool_read(&a, &spool);
	CHECK(spool.count == 2U);
	spool_clear(&spool);

	/* A whole day has no zone. */
	wish = wish_new_event("acct-b", streams.home, "Holiday", 9, 1, "");
	result = wish_put(feed, wish, &held, &error, &half);
	CHECK(result == 1 && error == 0 && half == 0);
	found = turn_of(held, 2027, 1, 9, "Holiday", &turn);
	CHECK(found);
	spool_read(&b, &spool);
	CHECK(spool.count == 1U);
	value = patch_text(spool.change[0].patch, "event", "when", "start", "z", text, sizeof(text));
	CHECK(value == NULL);
	spool_clear(&spool);

	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	account_close(&a);
	account_close(&b);
}

/* A wish for a new event of a day of January 2027, 10 to 11 or the whole day. */
static struct cal_wish *
wish_new_event(
	const char *account,
	const char *stream,
	const char *title,
	int day,
	int all_day,
	const char *rule)
{
	struct cal_wish *wish;
	struct ce_event *event;
	int error;

	wish = cal_wish_new();
	event = ce_event_new();
	CHECK(wish != NULL && event != NULL);
	if (wish == NULL || event == NULL) {
		cal_wish_free(wish);
		ce_event_free(event);
		return NULL;
	}
	error = ce_event_text(&event->title, title);
	CHECK(error == 0);
	event->start.clock.year = 2027;
	event->start.clock.month = 1;
	event->start.clock.day = day;
	event->start.all_day = all_day;
	event->start.instant = CE_NO_INSTANT;
	event->end = event->start;
	if (all_day) {
		event->end.clock.day = day + 1;
	} else {
		event->start.clock.hour = 10;
		event->end.clock.hour = 11;
		event->start.zone = ce_zone_system();
		(void)snprintf(event->start.zone_name, sizeof(event->start.zone_name), "%s", ce_zone_name(event->start.zone));
		event->end.zone = event->start.zone;
		memcpy(event->end.zone_name, event->start.zone_name, sizeof(event->end.zone_name));
	}

	wish->kind = CAL_WISH_CREATE;
	(void)snprintf(wish->calendar, sizeof(wish->calendar), "%s/%s", account, stream);
	wish->event = event;
	(void)snprintf(wish->rule, sizeof(wish->rule), "%s", rule);

	return wish;
}

/* Hands a wish to the feed and waits for its answer, showing what comes before it: 1 when it came. */
static int
wish_put(
	struct cf_feed *feed,
	struct cal_wish *wish,
	struct cf_snapshot **held,
	int *error,
	int *half)
{
	struct cf_snapshot *snapshot;
	struct timespec start;
	double spent;
	int result;
	int taken;
	int done;

	*error = -1;
	*half = -1;
	result = cf_put(feed, wish);
	CHECK(result == 0);
	if (result != 0)
		return 0;

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		taken = cf_take(feed, &snapshot);
		if (taken) {
			cal_model_join(snapshot->part);
			snapshot->part = NULL;
			cf_snapshot_free(*held);
			*held = snapshot;
		}
		done = cf_put_done(feed, error, half, NULL, NULL);
		if (done)
			return 1;
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			return 0;
		test_sleep(5U);
	}
}

/* Reads what waits in an account's incoming/. */
static void
spool_read(
	const struct account *account,
	struct spool *spool)
{
	int error;

	memset(spool, 0, sizeof(*spool));
	error = ol_incoming_each(account->path, spool_each, spool);
	CHECK(error == 0);
}

/* Keeps one waiting change. */
static int
spool_each(
	void *context,
	const struct ol_change *change)
{
	struct spool *spool;
	size_t at;
	size_t length;
	int error;

	spool = context;
	at = spool->count;
	CHECK(at < sizeof(spool->change) / sizeof(spool->change[0]));
	if (at >= sizeof(spool->change) / sizeof(spool->change[0]))
		return 0;
	(void)snprintf(spool->change[at].uuid, sizeof(spool->change[at].uuid), "%s", change->uuid);
	(void)snprintf(spool->change[at].after, sizeof(spool->change[at].after), "%s", change->after[0]);
	(void)snprintf(spool->change[at].object, sizeof(spool->change[at].object), "%s", change->object);
	spool->change[at].op = change->op;
	(void)snprintf(spool->change[at].base, sizeof(spool->change[at].base), "%s", change->base == NULL ? "" : change->base);
	error = ol_json_write(change->patch, &spool->change[at].patch, &length);
	CHECK(error == 0);
	spool->count++;

	return 0;
}

/* Releases what spool_read kept. */
static void
spool_clear(
	struct spool *spool)
{
	size_t at;

	for (at = 0; at < spool->count; at++)
		free(spool->change[at].patch);
	spool->count = 0;
}

/* The text at a path of up to four keys of a patch, copied into text; NULL when there is none. */
static const char *
patch_text(
	const char *patch,
	const char *first,
	const char *second,
	const char *third,
	const char *fourth,
	char *text,
	size_t room)
{
	const char *keys[4];
	struct mj_value *root;
	struct mj_value *at;
	const char *found;
	size_t index;
	int error;

	keys[0] = first;
	keys[1] = second;
	keys[2] = third;
	keys[3] = fourth;
	root = NULL;
	error = ol_json_parse(patch, strlen(patch), &root);
	CHECK(error == 0);
	if (error != 0)
		return NULL;
	at = root;
	found = NULL;
	for (index = 0; index < 4U && at != NULL && keys[index] != NULL; index++) {
		if (index + 1U < 4U && keys[index + 1U] != NULL)
			at = mj_get(at, keys[index]);
		else
			found = ol_json_text(at, keys[index]);
	}
	if (found != NULL)
		(void)snprintf(text, room, "%s", found);
	mj_free(root);
	if (found == NULL)
		return NULL;

	return text;
}

/*
 * A copy of one event: to a folder of this computer or to an account's
 * calendar, asked again when it lacks something, and nothing written when it
 * cannot be.
 */
static void
test_copy(
	const char *base)
{
	static const char local[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:own-1\r\nDTSTART;TZID=Asia/Tokyo:20270112T090000\r\n"
		"DTEND;TZID=Asia/Tokyo:20270112T100000\r\nSUMMARY:Own walk\r\nRRULE:FREQ=WEEKLY;COUNT=3\r\n"
		"EXDATE;TZID=Asia/Tokyo:20270119T090000\r\nX-FOO:kept\r\nCATEGORIES:Work\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char twice[] =
		"BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VEVENT\r\nUID:own-2\r\nDTSTART;TZID=Asia/Tokyo:20270112T090000\r\n"
		"SUMMARY:Two rules\r\nRRULE:FREQ=WEEKLY;COUNT=3\r\nRRULE:FREQ=MONTHLY;COUNT=2\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n";
	static const char raw_item[] =
		"{\"v\":1,\"kind\":\"one\",\"id\":\"r\",\"etag\":\"etag-r\",\"title\":\"Raw\",\"can\":" CAN_ALL ","
		"\"start\":" TOKYO("20270112T090000") ",\"end\":" TOKYO("20270112T100000") ","
		"\"raw\":\"BEGIN:VCALENDAR\\r\\nVERSION:2.0\\r\\nBEGIN:VEVENT\\r\\nUID:r\\r\\nDTSTART;TZID=Asia/Tokyo:20270112T090000\\r\\n"
		"DTEND;TZID=Asia/Tokyo:20270112T100000\\r\\nSUMMARY:Raw\\r\\nX-FOO:from-service\\r\\nATTENDEE:mailto:x@example.com\\r\\n"
		"END:VEVENT\\r\\nEND:VCALENDAR\\r\\n\"}";
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	struct cal_date span[2];
	struct spool spool;
	struct ce_group *group;
	struct ol_item item;
	const char *value;
	char kind[700];
	char folder[800];
	char name[300];
	char word[128];
	static char text[8192];
	uint64_t seq;
	unsigned lacks;
	size_t files;
	int result;
	int error;

	home_make(base, "copy", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	item_set(&item, "r", raw_item);
	account_sync(&a, streams.work, &item, 1U);
	items_clear(&item, 1U);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;

	/* An account's series to a folder: one file that reads back as the same turns, under the folder's name. */
	(void)snprintf(folder, sizeof(folder), "%s/copy-dest", base);
	CHECK(mkdir(folder, 0700) == 0);
	wish = copy_wish(held, "acct-a", streams.work, "s", folder, "");
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	CHECK(result == 1 && error == 0);
	files = folder_files(folder, name, sizeof(name));
	CHECK(files == 1U);
	group = file_group(folder, text, sizeof(text));
	CHECK(group != NULL && group->rule_count == 1U && strcmp(group->master->title, "Standup") == 0);
	CHECK(group != NULL && group->master->start.clock.day == 5 && group->master->start.clock.hour == 10);
	CHECK(strstr(text, "CATEGORIES:copy-dest\r\n") != NULL);
	ce_group_free(group);
	spool_read(&a, &spool);
	CHECK(spool.count == 0U);
	spool_clear(&spool);
	CHECK(event_of(held, streams.work, "s") != NULL);

	/* The service's own iCalendar: its other lines stay; the others in it are left out, said first. */
	(void)snprintf(folder, sizeof(folder), "%s/copy-raw", base);
	CHECK(mkdir(folder, 0700) == 0);
	wish = copy_wish(held, "acct-a", streams.work, "r", folder, "");
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	CHECK(result == 1 && error == EAGAIN && lacks == CE_COPY_PEOPLE);
	CHECK(folder_files(folder, name, sizeof(name)) == 0U);
	wish = copy_wish(held, "acct-a", streams.work, "r", folder, "");
	wish->agreed = (int)lacks;
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	CHECK(result == 1 && error == 0);
	CHECK(folder_files(folder, name, sizeof(name)) == 1U);
	group = file_group(folder, text, sizeof(text));
	CHECK(group != NULL && group->master->person_count == 0U);
	CHECK(strstr(text, "X-FOO:from-service") != NULL && strstr(text, "ATTENDEE") == NULL);
	ce_group_free(group);

	/* To an account: a line it does not carry is said, then one new event of the copy, nobody in it. */
	wish = copy_local(local, "acct-b");
	(void)snprintf(wish->calendar, sizeof(wish->calendar), "acct-b/%s", streams.home);
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	CHECK(result == 1 && error == EAGAIN && lacks == CAL_COPY_OTHER);
	spool_read(&b, &spool);
	CHECK(spool.count == 0U);
	spool_clear(&spool);
	wish = copy_local(local, "acct-b");
	(void)snprintf(wish->calendar, sizeof(wish->calendar), "acct-b/%s", streams.home);
	wish->agreed = (int)lacks;
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	CHECK(result == 1 && error == 0);
	spool_read(&b, &spool);
	CHECK(spool.count == 1U);
	CHECK(spool.count == 1U && spool.change[0].op == CE_OP_CREATE);
	value = patch_text(spool.change[0].patch, "from", NULL, NULL, NULL, word, sizeof(word));
	CHECK(value != NULL && strcmp(value, "copy") == 0);
	value = patch_text(spool.change[0].patch, "event", "title", NULL, NULL, word, sizeof(word));
	CHECK(value != NULL && strcmp(value, "Own walk") == 0);
	CHECK(spool.count == 1U && strstr(spool.change[0].patch, "\"gone\"") != NULL && strstr(spool.change[0].patch, "\"20270119T090000\"") != NULL);
	CHECK(spool.count == 1U && strstr(spool.change[0].patch, "people") == NULL);
	spool_clear(&spool);

	/* A series of two rules stays on this computer. */
	wish = copy_local(twice, "acct-b");
	(void)snprintf(wish->calendar, sizeof(wish->calendar), "acct-b/%s", streams.home);
	wish->agreed = 0x7fff;
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	CHECK(result == 1 && error == EDOM);

	/* No room: nothing of the copy stays, not even a part of it. */
	(void)snprintf(folder, sizeof(folder), "%s/copy-full", base);
	CHECK(mkdir(folder, 0700) == 0);
	wish = copy_local(local, folder);
	disk_full = 1;
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	disk_full = 0;
	CHECK(result == 1 && error == ENOSPC);
	CHECK(folder_files(folder, name, sizeof(name)) == 0U);

	/* A refused change kept as a copy holds what the user meant, and stays refused. */
	seq = refuse(feed, &a, &held, streams.work, "Lunch of mine");
	(void)snprintf(folder, sizeof(folder), "%s/copy-mine", base);
	CHECK(mkdir(folder, 0700) == 0);
	wish = cal_wish_new();
	CHECK(wish != NULL);
	wish->kind = CAL_WISH_COPY;
	(void)snprintf(wish->source, sizeof(wish->source), "acct-a/%s", streams.work);
	wish->seq = seq;
	(void)snprintf(wish->folder, sizeof(wish->folder), "%s", folder);
	result = copy_put(feed, wish, &held, &error, &lacks, span);
	CHECK(result == 1 && error == 0);
	group = file_group(folder, text, sizeof(text));
	CHECK(group != NULL && strcmp(group->master->title, "Lunch of mine") == 0);
	ce_group_free(group);
	CHECK(held->refused_count == 1U);

	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	account_close(&a);
	account_close(&b);
}

/* Hands a copy to the feed and waits for its answer. */
static int
copy_put(
	struct cf_feed *feed,
	struct cal_wish *wish,
	struct cf_snapshot **held,
	int *error,
	unsigned *lacks,
	struct cal_date span[2])
{
	struct cf_snapshot *snapshot;
	struct timespec start;
	double spent;
	int result;
	int taken;
	int half;
	int done;

	*error = -1;
	*lacks = 0U;
	result = cf_put(feed, wish);
	CHECK(result == 0);
	if (result != 0)
		return 0;

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		taken = cf_take(feed, &snapshot);
		if (taken) {
			cal_model_join(snapshot->part);
			snapshot->part = NULL;
			cf_snapshot_free(*held);
			*held = snapshot;
		}
		done = cf_put_done(feed, error, &half, lacks, span);
		if (done)
			return 1;
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			return 0;
		test_sleep(5U);
	}
}

/* A copy of an account's event, to a folder or (to "account/stream") an account's calendar. */
static struct cal_wish *
copy_wish(
	const struct cf_snapshot *snapshot,
	const char *account,
	const char *stream,
	const char *id,
	const char *folder,
	const char *to)
{
	const struct ca_event *event;
	struct cal_wish *wish;

	event = event_of(snapshot, stream, id);
	CHECK(event != NULL);
	wish = cal_wish_new();
	CHECK(wish != NULL);
	if (event == NULL || wish == NULL) {
		cal_wish_free(wish);
		return NULL;
	}
	wish->kind = CAL_WISH_COPY;
	(void)snprintf(wish->source, sizeof(wish->source), "%s/%s", account, stream);
	wish->key = strdup(event->key);
	(void)snprintf(wish->folder, sizeof(wish->folder), "%s", folder);
	(void)snprintf(wish->calendar, sizeof(wish->calendar), "%s", to);

	return wish;
}

/* A copy of an event of this computer's, given by its file's text, to a folder (to starting with "/") or an account. */
static struct cal_wish *
copy_local(
	const char *text,
	const char *to)
{
	struct cal_wish *wish;
	struct ce_group **groups;
	struct ce_ics *ics;
	size_t count;
	int error;

	wish = cal_wish_new();
	CHECK(wish != NULL);
	if (wish == NULL)
		return NULL;
	wish->kind = CAL_WISH_COPY;
	ics = NULL;
	error = ce_ics_read(text, strlen(text), &ics);
	CHECK(error == 0);
	groups = NULL;
	count = 0U;
	error = ce_ics_groups(ics, &groups, &count);
	CHECK(error == 0 && count == 1U);
	if (error == 0 && count == 1U) {
		wish->group = groups[0];
		groups[0] = NULL;
	}
	ce_groups_free(groups, count);
	ce_ics_free(ics);
	wish->raw = strdup(text);
	if (to[0] == '/')
		(void)snprintf(wish->folder, sizeof(wish->folder), "%s", to);

	return wish;
}

/* Counts the files of a folder, every name of them, and gives the last. */
static size_t
folder_files(
	const char *folder,
	char *name,
	size_t room)
{
	struct dirent *entry;
	DIR *directory;
	size_t count;

	name[0] = '\0';
	directory = opendir(folder);
	CHECK(directory != NULL);
	if (directory == NULL)
		return 0U;
	count = 0U;
	for (;;) {
		entry = readdir(directory);
		if (entry == NULL)
			break;
		if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
			continue;
		(void)snprintf(name, room, "%s", entry->d_name);
		count++;
	}
	(void)closedir(directory);

	return count;
}

/* Reads the one file of a folder, its text and its event. */
static struct ce_group *
file_group(
	const char *folder,
	char *text,
	size_t room)
{
	struct ce_group **groups;
	struct ce_group *group;
	struct ce_ics *ics;
	char name[300];
	char path[1200];
	size_t length;
	size_t count;
	FILE *file;
	int error;

	text[0] = '\0';
	(void)folder_files(folder, name, sizeof(name));
	CHECK(strlen(name) > 4U && strcmp(name + strlen(name) - 4U, ".ics") == 0);
	(void)snprintf(path, sizeof(path), "%s/%s", folder, name);
	file = fopen(path, "r");
	CHECK(file != NULL);
	if (file == NULL)
		return NULL;
	length = fread(text, 1U, room - 1U, file);
	(void)fclose(file);
	text[length] = '\0';
	ics = NULL;
	error = ce_ics_read(text, length, &ics);
	CHECK(error == 0);
	if (error != 0)
		return NULL;
	groups = NULL;
	count = 0U;
	error = ce_ics_groups(ics, &groups, &count);
	ce_ics_free(ics);
	CHECK(error == 0 && count == 1U);
	group = NULL;
	if (error == 0 && count == 1U) {
		group = groups[0];
		groups[0] = NULL;
	}
	ce_groups_free(groups, count);

	return group;
}

/* Finds no room while the test asks for that; else writes to the disk. */
int
__wrap_fsync(
	int fd)
{
	if (disk_full) {
		errno = ENOSPC;
		return -1;
	}

	return __real_fsync(fd);
}

/* Ends the process or fails at the call asked for; else puts the change. */
int
__wrap_ol_incoming_put(
	const char *directory,
	const struct ol_change *change,
	int payload,
	char uuid[37])
{
	int error;

	put_calls++;
	if ((put_end == 1U && put_calls == 1U) || (put_end == 2U && put_calls == 2U))
		_exit(42);
	if (put_fail == put_calls)
		return ENOSPC;
	error = __real_ol_incoming_put(directory, change, payload, uuid);
	if (put_end == 3U && put_calls == 2U)
		_exit(42);

	return error;
}

/* P2: each reach of an edit and of a removal of the weekly series, put and shown. */
static void
test_reach(
	const char *base)
{
	static const struct {
		unsigned kind;
		unsigned reach;
		const char *name;
		size_t changes;
		unsigned op;
		unsigned turns;		/* of Standup and Moved on the four Tuesdays */
		unsigned moved;		/* of those named Moved */
	} cases[] = {
		{ CAL_WISH_EDIT, CE_REACH_ONE, "20270112T100000", 1U, CE_OP_CHANGE_ONE, 4U, 1U },
		{ CAL_WISH_EDIT, CE_REACH_LATER, "20270119T100000", 2U, CE_OP_CREATE, 4U, 2U },
		{ CAL_WISH_EDIT, CE_REACH_ALL, "20270112T100000", 1U, CE_OP_CHANGE, 4U, 4U },
		{ CAL_WISH_REMOVE, CE_REACH_ONE, "20270112T100000", 1U, CE_OP_DELETE_ONE, 3U, 0U },
		{ CAL_WISH_REMOVE, CE_REACH_LATER, "20270119T100000", 1U, CE_OP_CHANGE, 2U, 0U },
		{ CAL_WISH_REMOVE, CE_REACH_ALL, "20270112T100000", 1U, CE_OP_DELETE, 0U, 0U }
	};
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	struct spool spool;
	char kind[700];
	char name[16];
	size_t at;
	int result;
	int error;
	int half;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		(void)snprintf(name, sizeof(name), "r%u", (unsigned)at);
		home_make(base, name, kind, sizeof(kind));
		examples_make(kind, &a, &b, &streams);
		held = feed_open_on(kind, &feed);
		if (held == NULL)
			return;
		wish = wish_on(held, "acct-a", streams.work, "s", cases[at].kind, cases[at].reach, cases[at].name, "Moved");
		result = wish_put(feed, wish, &held, &error, &half);
		CHECK(result == 1 && error == 0 && half == 0);
		spool_read(&a, &spool);
		CHECK(spool.count == cases[at].changes);
		CHECK(spool.change[0].op == cases[at].op);
		if (cases[at].changes == 2U) {
			CHECK(spool.change[1].op == CE_OP_CHANGE);
			CHECK(strcmp(spool.change[1].after, spool.change[0].uuid) == 0);
		}
		spool_clear(&spool);
		CHECK(count_turns(held, "Standup", "Moved") == cases[at].turns);
		CHECK(count_turns(held, "Moved", NULL) == cases[at].moved);
		cf_close(feed);
		cal_model_join(NULL);
		cf_snapshot_free(held);
		account_close(&a);
		account_close(&b);
	}
}

/* P3: what changed after the event was opened, and a new event the service named meanwhile. */
static void
test_changed(
	const char *base)
{
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	struct cal_wish *opened;
	struct ol_item item;
	struct spool spool;
	const struct ca_event *event;
	char kind[700];
	char text[1024];
	char patch[128];
	char real[64];
	char temporary[128];
	const char *value;
	size_t at;
	int result;
	int error;
	int half;
	int found;

	/* Another field changed: the edit is made on the event as it is now. */
	home_make(base, "c0", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;
	wish = wish_on(held, "acct-a", streams.work, "l", CAL_WISH_EDIT, CE_REACH_ALL, "", "Mine");
	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"l\",\"etag\":\"etag-new\",\"title\":\"Lunch\",\"place\":\"Room\",\"can\":" CAN_ALL ","
		       "\"start\":" TOKYO("20270107T120000") ",\"end\":" TOKYO("20270107T130000") "}");
	item_set(&item, "l", text);
	account_sync(&a, streams.work, &item, 1U);
	items_clear(&item, 1U);
	result = wish_put(feed, wish, &held, &error, &half);
	CHECK(result == 1 && error == 0);
	spool_read(&a, &spool);
	CHECK(spool.count == 1U);
	CHECK(strcmp(spool.change[0].base, "etag-new") == 0);
	value = patch_text(spool.change[0].patch, "was", "title", NULL, NULL, patch, sizeof(patch));
	CHECK(value != NULL && strcmp(value, "Lunch") == 0);
	spool_clear(&spool);
	event = event_of(held, streams.work, "l");
	CHECK(event != NULL && event->group->master->place != NULL && strcmp(event->group->master->place, "Room") == 0);
	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	account_close(&a);
	account_close(&b);

	/* The same field changed, or someone came: nothing is put. */
	for (at = 0; at < 2U; at++) {
		(void)snprintf(real, sizeof(real), "c%u", (unsigned)at + 1U);
		home_make(base, real, kind, sizeof(kind));
		examples_make(kind, &a, &b, &streams);
		held = feed_open_on(kind, &feed);
		if (held == NULL)
			return;
		wish = wish_on(held, "acct-a", streams.work, "l", CAL_WISH_EDIT, CE_REACH_ALL, "", "Mine");
		if (at == 0U) {
			lunch_put(&a, streams.work, "Renamed");
		} else {
			(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"l\",\"etag\":\"etag-people\",\"title\":\"Lunch\",\"can\":" CAN_ALL ","
				       "\"start\":" TOKYO("20270107T120000") ",\"end\":" TOKYO("20270107T130000") ",\"people\":[{\"name\":\"X\",\"mail\":\"x@example.com\"}]}");
			item_set(&item, "l", text);
			account_sync(&a, streams.work, &item, 1U);
			items_clear(&item, 1U);
		}
		result = wish_put(feed, wish, &held, &error, &half);
		CHECK(result == 1 && error == ESTALE);
		spool_read(&a, &spool);
		CHECK(spool.count == 0U);
		spool_clear(&spool);
		cf_close(feed);
		cal_model_join(NULL);
		cf_snapshot_free(held);
		account_close(&a);
		account_close(&b);
	}

	/* A new event opened under its temporary name, made by the service before it is saved. */
	home_make(base, "c3", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;
	wish = wish_new_event("acct-a", streams.work, "Made", 8, 0, "");
	result = wish_put(feed, wish, &held, &error, &half);
	CHECK(result == 1 && error == 0);
	spool_read(&a, &spool);
	CHECK(spool.count == 1U);
	(void)snprintf(temporary, sizeof(temporary), "%s", spool.change[0].object);
	spool_clear(&spool);
	found = 0;
	opened = NULL;
	for (at = 0; held != NULL && at < held->event_count; at++) {
		if (strcmp(held->events[at]->key, temporary) != 0)
			continue;
		found = 1;
		opened = cal_wish_new();
		opened->kind = CAL_WISH_EDIT;
		(void)snprintf(opened->calendar, sizeof(opened->calendar), "acct-a/%s", streams.work);
		opened->key = strdup(temporary);
		error = ce_group_copy(held->events[at]->group, &opened->group);
		CHECK(error == 0);
		error = ce_event_copy(held->events[at]->group->master, &opened->event);
		CHECK(error == 0);
		error = ce_event_text(&opened->event->title, "Kept");
		CHECK(error == 0);
		opened->fields = CE_F_TITLE;
		opened->reach = CE_REACH_ALL;
	}
	CHECK(found);
	error = ol_key(real, sizeof(real), streams.work, "real1");
	CHECK(error == 0);
	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"real1\",\"etag\":\"etag-real\",\"title\":\"Made\",\"can\":" CAN_ALL ","
		       "\"start\":" TOKYO("20270108T100000") ",\"end\":" TOKYO("20270108T110000") "}");
	daemon_send(&a, real, text);
	result = wish_put(feed, opened, &held, &error, &half);
	CHECK(result == 1 && error == 0);
	spool_read(&a, &spool);
	CHECK(spool.count == 1U);
	CHECK(spool.change[0].op == CE_OP_CHANGE);
	CHECK(strcmp(spool.change[0].object, real) == 0);
	CHECK(strcmp(spool.change[0].base, "etag-real") == 0);
	spool_clear(&spool);
	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	account_close(&a);
	account_close(&b);
}

/*
 * A series of more rules than are kept: its rules are compared only as far
 * as they are kept, so a removal after it changed at all is refused.
 */
static void
test_rules_cut(
	const char *base)
{
	static const char *const counts[2] = { "1", "2" };
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	struct ol_item item;
	struct spool spool;
	char kind[700];
	char home[64];
	char text[1024];
	size_t at;
	int result;
	int error;
	int half;

	/* Unchanged since it was opened: removed.  Its fifth rule changed: refused. */
	for (at = 0U; at < 2U; at++) {
		(void)snprintf(home, sizeof(home), "cut%u", (unsigned)at);
		home_make(base, home, kind, sizeof(kind));
		examples_make(kind, &a, &b, &streams);
		(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"r\",\"etag\":\"etag-r1\",\"title\":\"Many\",\"can\":" CAN_ALL ","
			       "\"start\":" TOKYO("20270105T140000") ",\"end\":" TOKYO("20270105T150000") ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\","
			       "\"RRULE:FREQ=WEEKLY;BYDAY=WE;COUNT=1\",\"RRULE:FREQ=WEEKLY;BYDAY=TH;COUNT=1\",\"RRULE:FREQ=WEEKLY;BYDAY=FR;COUNT=1\",\"RRULE:FREQ=WEEKLY;BYDAY=SA;COUNT=1\"]}");
		item_set(&item, "r", text);
		account_sync(&a, streams.work, &item, 1U);
		items_clear(&item, 1U);
		held = feed_open_on(kind, &feed);
		if (held == NULL)
			return;
		wish = wish_on(held, "acct-a", streams.work, "r", CAL_WISH_REMOVE, CE_REACH_ALL, "", "");
		if (at == 1U) {
			(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"r\",\"etag\":\"etag-r2\",\"title\":\"Many\",\"can\":" CAN_ALL ","
				       "\"start\":" TOKYO("20270105T140000") ",\"end\":" TOKYO("20270105T150000") ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\","
				       "\"RRULE:FREQ=WEEKLY;BYDAY=WE;COUNT=1\",\"RRULE:FREQ=WEEKLY;BYDAY=TH;COUNT=1\",\"RRULE:FREQ=WEEKLY;BYDAY=FR;COUNT=1\",\"RRULE:FREQ=WEEKLY;BYDAY=SA;COUNT=%s\"]}", counts[at]);
			item_set(&item, "r", text);
			account_sync(&a, streams.work, &item, 1U);
			items_clear(&item, 1U);
		}
		result = wish_put(feed, wish, &held, &error, &half);
		spool_read(&a, &spool);
		if (at == 0U)
			CHECK(result == 1 && error == 0 && spool.count == 1U);
		else
			CHECK(result == 1 && error == ESTALE && spool.count == 0U);
		spool_clear(&spool);
		cf_close(feed);
		cal_model_join(NULL);
		cf_snapshot_free(held);
		account_close(&a);
		account_close(&b);
	}
}

/* P4: a process ended around the two puts of a parted series, and a second put that fails. */
static void
test_stopped(
	const char *base)
{
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	char kind[700];
	char name[16];
	unsigned at;
	unsigned turns;
	pid_t child;
	pid_t waited;
	int status;
	int result;
	int error;
	int half;

	for (at = 1U; at <= 4U; at++) {
		(void)snprintf(name, sizeof(name), "s%u", at);
		home_make(base, name, kind, sizeof(kind));
		examples_make(kind, &a, &b, &streams);
		if (at == 4U) {
			held = feed_open_on(kind, &feed);
			if (held == NULL)
				return;
			wish = wish_on(held, "acct-a", streams.work, "s", CAL_WISH_EDIT, CE_REACH_LATER, "20270119T100000", "Moved");
			put_calls = 0U;
			put_fail = 2U;
			result = wish_put(feed, wish, &held, &error, &half);
			put_fail = 0U;
			CHECK(result == 1 && error == 0 && half == 1);
		} else {
			(void)fflush(stdout);
			child = fork();
			CHECK(child >= 0);
			if (child == 0) {
				held = feed_open_on(kind, &feed);
				if (held == NULL)
					_exit(1);
				wish = wish_on(held, "acct-a", streams.work, "s", CAL_WISH_EDIT, CE_REACH_LATER, "20270119T100000", "Moved");
				put_calls = 0U;
				put_end = at;
				(void)cf_put(feed, wish);
				test_sleep(TEST_WAIT_MS);
				_exit(1);
			}
			status = 0;
			waited = waitpid(child, &status, 0);
			CHECK(waited == child && WIFEXITED(status) && WEXITSTATUS(status) == 42);
			held = feed_open_on(kind, &feed);
			if (held == NULL)
				return;
		}

		/* Never fewer turns than before; between the two, the new series beside the old. */
		turns = count_turns(held, "Standup", "Moved");
		CHECK(turns >= 4U);
		CHECK(turns == (at == 2U || at == 4U ? 6U : 4U));
		cf_close(feed);
		cal_model_join(NULL);
		cf_snapshot_free(held);
		account_close(&a);
		account_close(&b);
	}
}

/*
 * An answer is put as one change whatever else of the event changed, for a
 * turn or the series; an event gone or no longer answerable is refused.
 */
static void
test_answer(
	const char *base)
{
	static const char *const turns[2] = { "20270112T100000", "" };
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	struct ol_item item;
	struct spool spool;
	char kind[700];
	char home[64];
	char text[1024];
	char patch[64];
	const char *value;
	size_t at;
	int result;
	int error;
	int half;

	/* One turn and the series, after the title changed at the service. */
	for (at = 0; at < 2U; at++) {
		(void)snprintf(home, sizeof(home), "answer%u", (unsigned)at);
		home_make(base, home, kind, sizeof(kind));
		examples_make(kind, &a, &b, &streams);
		(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"s\",\"etag\":\"etag-s\",\"title\":\"Standup\",\"can\":[\"answer\"],"
			       "\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000") ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\"]}");
		item_set(&item, "s", text);
		account_sync(&a, streams.work, &item, 1U);
		items_clear(&item, 1U);
		held = feed_open_on(kind, &feed);
		if (held == NULL)
			return;
		wish = wish_on(held, "acct-a", streams.work, "s", CAL_WISH_ANSWER, at == 0U ? CE_REACH_ONE : CE_REACH_ALL, turns[at], "Standup");
		wish->answer = CE_ANSWER_MAYBE;
		(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"s\",\"etag\":\"etag-new\",\"title\":\"Renamed\",\"can\":[\"answer\"],"
			       "\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000") ",\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\"]}");
		item_set(&item, "s", text);
		account_sync(&a, streams.work, &item, 1U);
		items_clear(&item, 1U);
		result = wish_put(feed, wish, &held, &error, &half);
		CHECK(result == 1 && error == 0);
		spool_read(&a, &spool);
		CHECK(spool.count == 1U);
		CHECK(spool.change[0].op == CE_OP_ANSWER);
		CHECK(strcmp(spool.change[0].base, "etag-new") == 0);
		value = patch_text(spool.change[0].patch, "answer", NULL, NULL, NULL, patch, sizeof(patch));
		CHECK(value != NULL && strcmp(value, "maybe") == 0);
		value = patch_text(spool.change[0].patch, "original", NULL, NULL, NULL, patch, sizeof(patch));
		if (at == 0U)
			CHECK(value != NULL && strcmp(value, "20270112T100000") == 0);
		else
			CHECK(value == NULL);
		spool_clear(&spool);
		cf_close(feed);
		cal_model_join(NULL);
		cf_snapshot_free(held);
		account_close(&a);
		account_close(&b);
	}

	/* No longer answerable, then gone: nothing is put. */
	for (at = 0; at < 2U; at++) {
		(void)snprintf(home, sizeof(home), "answer-gone%u", (unsigned)at);
		home_make(base, home, kind, sizeof(kind));
		examples_make(kind, &a, &b, &streams);
		held = feed_open_on(kind, &feed);
		if (held == NULL)
			return;
		wish = wish_on(held, "acct-a", streams.work, "l", CAL_WISH_ANSWER, CE_REACH_ALL, "", "Lunch");
		wish->answer = CE_ANSWER_YES;
		if (at == 0U) {
			lunch_put(&a, streams.work, "Lunch");
		} else {
			item_set(&item, "l", "");
			item.gone = 1;
			account_sync(&a, streams.work, &item, 1U);
			items_clear(&item, 1U);
		}
		result = wish_put(feed, wish, &held, &error, &half);
		CHECK(result == 1 && error == ESTALE);
		spool_read(&a, &spool);
		CHECK(spool.count == 0U);
		spool_clear(&spool);
		cf_close(feed);
		cal_model_join(NULL);
		cf_snapshot_free(held);
		account_close(&a);
		account_close(&b);
	}
}

/* P5: an account removed, an incoming/ that cannot be written; none has a daemon. */
static void
test_gone(
	const char *base)
{
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct cal_wish *wish;
	char kind[700];
	char from[800];
	char to[800];
	int result;
	int error;
	int half;

	home_make(base, "g", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;

	(void)snprintf(from, sizeof(from), "%s/incoming", b.path);
	error = chmod(from, 0500);
	CHECK(error == 0);
	wish = wish_new_event("acct-b", streams.home, "Late", 9, 0, "");
	result = wish_put(feed, wish, &held, &error, &half);
	CHECK(result == 1 && error == EACCES);
	error = chmod(from, 0700);
	CHECK(error == 0);

	account_close(&a);
	(void)snprintf(from, sizeof(from), "%s/acct-a", kind);
	(void)snprintf(to, sizeof(to), "%s/gone-acct-a", kind);
	error = rename(from, to);
	CHECK(error == 0);
	wish = wish_new_event("acct-a", streams.work, "Lost", 9, 0, "");
	result = wish_put(feed, wish, &held, &error, &half);
	CHECK(result == 1 && error == ENOENT);

	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	account_close(&b);
}

/* Starts a feed on a kind directory and gives its first snapshot of 2027, or NULL. */
static struct cf_snapshot *
feed_open_on(
	const char *kind,
	struct cf_feed **feed)
{
	struct cal_days days;
	int error;

	*feed = NULL;
	error = cf_open(kind, test_ready, NULL, feed);
	CHECK(error == 0);
	if (error != 0)
		return NULL;
	days = days_of(2027);
	cf_days(*feed, &days);

	return snapshot_join(*feed, NULL);
}

/* A wish of an event of a snapshot as the editor makes it: a removal, or an edit of the title. */
static struct cal_wish *
wish_on(
	const struct cf_snapshot *snapshot,
	const char *account,
	const char *stream,
	const char *id,
	unsigned kind,
	unsigned reach,
	const char *name,
	const char *title)
{
	const struct ca_event *event;
	struct cal_wish *wish;
	int error;

	event = event_of(snapshot, stream, id);
	CHECK(event != NULL);
	wish = cal_wish_new();
	CHECK(wish != NULL);
	if (event == NULL || wish == NULL) {
		cal_wish_free(wish);
		return NULL;
	}
	wish->kind = kind;
	(void)snprintf(wish->calendar, sizeof(wish->calendar), "%s/%s", account, stream);
	wish->key = strdup(event->key);
	if (event->etag != NULL)
		wish->etag = strdup(event->etag);
	error = ce_group_copy(event->group, &wish->group);
	CHECK(error == 0);
	wish->reach = reach;
	(void)snprintf(wish->name, sizeof(wish->name), "%s", name);
	if (kind == CAL_WISH_REMOVE)
		return wish;
	error = ce_event_copy(event->group->master, &wish->event);
	CHECK(error == 0);
	error = ce_event_text(&wish->event->title, title);
	CHECK(error == 0);
	wish->fields = CE_F_TITLE;

	return wish;
}

/* How many turns of the four Tuesdays of January 2027 have either title. */
static unsigned
count_turns(
	struct cf_snapshot *snapshot,
	const char *first,
	const char *second)
{
	const struct cal_picture *picture;
	struct cal_turn turns[32];
	struct cal_date date;
	size_t count;
	size_t at;
	unsigned found;
	int day;

	if (snapshot == NULL)
		return 0U;
	found = 0U;
	date.year = 2027;
	date.month = 1;
	picture = cal_model_take();
	for (day = 5; day <= 26; day += 7) {
		date.day = day;
		count = cal_picture_day(picture, &date, turns, 32, NULL);
		for (at = 0; at < count; at++) {
			if (strcmp(turns[at].title, first) == 0)
				found++;
			else if (second != NULL && strcmp(turns[at].title, second) == 0)
				found++;
		}
	}

	return found;
}

/* The daemon takes what waits and sends it, the service answering with an item. */
static void
daemon_send(
	struct account *account,
	const char *key,
	const char *value)
{
	struct ol_queue_ops operations;
	struct ol_queue *queue;
	struct sent sent;
	int64_t next;
	unsigned taken;
	int again;
	int error;

	ol_queue_close(account->queue);
	account->queue = NULL;
	sent.key = key;
	sent.value = value;
	memset(&operations, 0, sizeof(operations));
	operations.how = account_how;
	operations.send = send_answer;
	operations.probe = send_probe;
	queue = NULL;
	error = ol_queue_open(account->db, account->path, 0U, &operations, &sent, &queue);
	CHECK(error == 0);
	if (error != 0)
		return;
	error = ol_queue_take(queue, &taken);
	CHECK(error == 0);
	again = 0;
	next = 0;
	error = ol_queue_run(queue, NULL, &next, &again);
	CHECK(error == 0);
	ol_queue_close(queue);
}

/* Answers a send with the item the case gives. */
static void
send_answer(
	void *context,
	struct ol_change *change,
	const void *item,
	size_t length,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	const struct sent *sent;

	(void)change;
	(void)item;
	(void)length;
	sent = context;
	settle->key = strdup(sent->key);
	settle->value = strdup(sent->value);
	settle->length = strlen(sent->value);
	outcome->kind = OL_DONE;
}

/* A probe the queue asks for is never done. */
static unsigned
send_probe(
	void *context,
	struct ol_change *change,
	struct ol_settle *settle,
	struct ol_outcome *outcome)
{
	(void)context;
	(void)change;
	(void)settle;
	outcome->kind = OL_DONE;

	return OL_PROBE_NOT_DONE;
}

/* Serves the control socket of a kind on a thread, ready when it returns. */
static void
daemon_start(
	struct daemon *daemon,
	const char *kind)
{
	struct timespec start;
	double spent;
	int ready;
	int error;

	memset(daemon, 0, sizeof(*daemon));
	(void)pthread_mutex_init(&daemon->lock, NULL);
	(void)snprintf(daemon->path, sizeof(daemon->path), "%s/control.sock", kind);
	error = pthread_create(&daemon->thread, NULL, daemon_run, daemon);
	CHECK(error == 0);
	ready = 0;
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (!ready) {
		(void)pthread_mutex_lock(&daemon->lock);
		ready = daemon->ready;
		(void)pthread_mutex_unlock(&daemon->lock);
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			break;
		test_sleep(5U);
	}
	CHECK(ready);
}

/* Stops the daemon. */
static void
daemon_stop(
	struct daemon *daemon)
{
	(void)pthread_mutex_lock(&daemon->lock);
	daemon->stop = 1;
	(void)pthread_mutex_unlock(&daemon->lock);
	(void)pthread_join(daemon->thread, NULL);
	(void)pthread_mutex_destroy(&daemon->lock);
}

/* Keeps what a discard or retry asked, and counts incoming/ as it was then. */
static void
daemon_note(
	struct daemon *daemon,
	const struct ol_control_request *request)
{
	struct spool spool;
	struct account account;

	(void)pthread_mutex_lock(&daemon->lock);
	daemon->asked_op = request->op;
	daemon->asks++;
	(void)snprintf(daemon->asked, sizeof(daemon->asked), "%.*s", (int)request->length, request->json);
	if (request->op == OL_OP_DISCARD && daemon->account[0] != '\0') {
		memset(&account, 0, sizeof(account));
		(void)snprintf(account.path, sizeof(account.path), "%s", daemon->account);
		memset(&spool, 0, sizeof(spool));
		(void)ol_incoming_each(account.path, spool_each, &spool);
		daemon->incoming_then = (unsigned)spool.count;
		spool_clear(&spool);
	}
	(void)pthread_mutex_unlock(&daemon->lock);
}

/* Tells whether what was asked names the account and change, and twice or not. */
static int
asked_is(
	const char *json,
	uint64_t seq,
	int twice)
{
	struct mj_value *root;
	const char *account;
	int64_t number;
	int64_t again;
	int good;
	int error;

	root = NULL;
	error = ol_json_parse(json, strlen(json), &root);
	if (error != 0)
		return 0;
	account = ol_json_text(root, "account");
	good = account != NULL && strcmp(account, "acct-a") == 0;
	number = 0;
	error = ol_json_integer(root, "seq", &number);
	good = good && error == 0 && (uint64_t)number == seq;
	again = 0;
	error = ol_json_integer(root, "twice", &again);
	good = good && again == twice;
	mj_free(root);

	return good;
}

/* Waits until the feed hears that the daemon answers. */
static void
running_wait(
	struct cf_feed *feed)
{
	struct ol_status status;
	struct timespec start;
	double spent;
	int changed;

	changed = 0;
	memset(&status, 0, sizeof(status));
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	while (!changed || !status.running) {
		changed = cf_status(feed, &status);
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			break;
		test_sleep(10U);
	}
	CHECK(status.running);
}

/*
 * Renames the lunch through the feed, has the daemon take the change and
 * refuse it as a conflict, and gives its number once the feed shows it.
 */
static uint64_t
refuse(
	struct cf_feed *feed,
	struct account *account,
	struct cf_snapshot **held,
	const char *stream,
	const char *title)
{
	/* The single event of the calendar. */
	return refuse_item(feed, account, held, stream, "l", title);
}

/* Has one item's new title refused, and gives the number of the refused change. */
static uint64_t
refuse_item(
	struct cf_feed *feed,
	struct account *account,
	struct cf_snapshot **held,
	const char *stream,
	const char *id,
	const char *title)
{
	struct cal_wish *wish;
	struct cf_snapshot *snapshot;
	struct timespec start;
	double spent;
	unsigned taken;
	int result;
	int error;
	int half;

	wish = wish_on(*held, "acct-a", stream, id, CAL_WISH_EDIT, CE_REACH_ALL, "", title);
	result = wish_put(feed, wish, held, &error, &half);
	CHECK(result == 1 && error == 0);
	error = ol_queue_take(account->queue, &taken);
	CHECK(error == 0);
	error = ol_queue_hold(account->queue, "conflict");
	CHECK(error == 0);
	cf_look(feed);
	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		if ((*held)->refused_count != 0U)
			return (*held)->refused[(*held)->refused_count - 1U]->seq;
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			break;
		snapshot = NULL;
		result = cf_take(feed, &snapshot);
		if (result) {
			cal_model_join(snapshot->part);
			snapshot->part = NULL;
			cf_snapshot_free(*held);
			*held = snapshot;
		} else {
			test_sleep(5U);
		}
	}
	CHECK(0);

	return 0U;
}

/* Asks the feed for a choice and waits for its answer, taking the snapshots. */
static int
settle(
	struct cf_feed *feed,
	uint64_t seq,
	unsigned how,
	struct cf_snapshot **held,
	int *error,
	int *half)
{
	int result;
	int done;

	*error = -1;
	*half = -1;
	result = cf_settle(feed, "acct-a", seq, how, 0);
	CHECK(result == 0);
	if (result != 0)
		return 0;

	done = settle_wait(feed, held, error, half);

	return done;
}

/* Takes the snapshots until the choice is answered. */
static int
settle_wait(
	struct cf_feed *feed,
	struct cf_snapshot **held,
	int *error,
	int *half)
{
	struct cf_snapshot *snapshot;
	struct timespec start;
	double spent;
	int taken;
	int done;

	(void)clock_gettime(CLOCK_MONOTONIC, &start);
	for (;;) {
		taken = cf_take(feed, &snapshot);
		if (taken) {
			cal_model_join(snapshot->part);
			snapshot->part = NULL;
			cf_snapshot_free(*held);
			*held = snapshot;
		}
		done = cf_settle_done(feed, error, half);
		if (done)
			return 1;
		spent = test_ms(&start);
		if (spent > (double)TEST_WAIT_MS)
			return 0;
		test_sleep(5U);
	}
}

/*
 * A series removed by the service is made anew with its removed day kept out:
 * a day its own lines name, or with apart one kept as an item of its own.  A
 * turn changed on its own comes back as the series has it.
 */
static void
test_remake_days(
	const char *base,
	const char *name,
	int apart)
{
	static struct daemon daemon;
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct spool spool;
	struct ol_change change;
	const struct ol_change *list[1];
	struct ce_group *shown;
	struct mj_value *patch;
	struct mj_value *gone;
	struct mj_value *event;
	struct ol_item item;
	struct ol_item turns[2];
	const struct ce_zone *zone;
	const char *lines;
	char kind[700];
	char text[1024];
	int days[32];
	uint64_t seq;
	unsigned marks;
	unsigned partly;
	int result;
	int error;
	int half;

	/* A weekly series of 5, 12, 19 and 26 January with the 19th removed. */
	lines = ",\"EXDATE;TZID=Asia/Tokyo:20270119T100000\"";
	if (apart)
		lines = "";
	home_make(base, name, kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"series\",\"id\":\"s\",\"etag\":\"etag-s2\",\"title\":\"Standup\",\"can\":" CAN_ALL ","
		       "\"start\":" TOKYO("20270105T100000") ",\"end\":" TOKYO("20270105T110000") ","
		       "\"rules\":[\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\"%s]}", lines);
	item_set(&item, "s", text);
	account_sync(&a, streams.work, &item, 1U);
	items_clear(&item, 1U);
	if (apart) {
		(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"gone\",\"id\":\"s_19\",\"etag\":\"etag-g\",\"series\":\"i/%s/s\","
			       "\"original\":\"20270119T100000\"}", streams.work);
		item_set(&turns[0], "s_19", text);
		(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"change\",\"id\":\"s_12\",\"etag\":\"etag-c\",\"series\":\"i/%s/s\","
			       "\"original\":\"20270112T100000\",\"title\":\"Moved\",\"can\":" CAN_ALL ","
			       "\"start\":" TOKYO("20270113T100000") ",\"end\":" TOKYO("20270113T110000") "}", streams.work);
		item_set(&turns[1], "s_12", text);
		account_sync(&a, streams.work, turns, 2U);
		items_clear(turns, 2U);
	}
	daemon_start(&daemon, kind);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;
	running_wait(feed);
	seq = refuse_item(feed, &a, &held, streams.work, "s", "Mine");

	/* The service removes the series, and the user makes it anew. */
	memset(&item, 0, sizeof(item));
	item.id = strdup("s");
	item.gone = 1;
	account_sync(&a, streams.work, &item, 1U);
	items_clear(&item, 1U);
	result = settle(feed, seq, CF_SETTLE_REMAKE, &held, &error, &half);
	CHECK(result == 1 && error == 0 && half == 0);
	spool_read(&a, &spool);
	CHECK(spool.count == 1U && spool.change[0].op == CE_OP_CREATE);
	patch = NULL;
	if (spool.count == 1U) {
		error = ol_json_parse(spool.change[0].patch, strlen(spool.change[0].patch), &patch);
		CHECK(error == 0);
	}
	event = NULL;
	gone = NULL;
	if (patch != NULL)
		event = mj_get(patch, "event");
	if (event != NULL)
		gone = mj_get(event, "gone");
	CHECK(gone != NULL && gone->type == MJ_ARRAY && gone->child != NULL && gone->child->next == NULL);
	if (gone != NULL && gone->child != NULL)
		CHECK(strcmp(gone->child->text, "20270119T100000") == 0);

	/* The series the new change makes has no turn on the 19th. */
	shown = NULL;
	marks = 0U;
	memset(days, 0, sizeof(days));
	if (patch != NULL) {
		memset(&change, 0, sizeof(change));
		change.op = CE_OP_CREATE;
		change.patch = patch;
		list[0] = &change;
		error = ce_overlay(NULL, list, 1U, &shown, &marks);
		CHECK(error == 0 && shown != NULL);
	}
	if (shown != NULL) {
		zone = ce_zone_named("Asia/Tokyo");
		partly = 0U;
		error = ce_group_each(shown, 1798729200, 1801407600, zone, turn_starts, days, &partly);
		CHECK(error == 0 && partly == 0U);
	}
	CHECK(days[5] == 1 && days[12] == 1 && days[19] == 0 && days[26] == 1);
	ce_group_free(shown);
	mj_free(patch);
	spool_clear(&spool);
	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	daemon_stop(&daemon);
	account_close(&a);
	account_close(&b);
}

/* Counts the turns of each day of the month. */
static int
turn_starts(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	int *days;

	(void)event;
	(void)end;
	days = context;
	days[turn->clock.day]++;

	return 0;
}

/* What the user chooses for a refused change: the daemon asked, and its answer. */
static void
test_settle(
	const char *base)
{
	static struct daemon daemon;
	struct account a;
	struct account b;
	struct streams streams;
	struct cf_feed *feed;
	struct cf_snapshot *held;
	struct spool spool;
	struct mj_value *patch;
	struct mj_value *event;
	struct ol_item item;
	char kind[700];
	char text[1024];
	uint64_t seq;
	int result;
	int error;
	int half;

	/* Without the daemon nothing is put. */
	home_make(base, "s0", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;
	seq = refuse(feed, &a, &held, streams.work, "Mine");
	CHECK(held->refused_count == 1U && held->refused_accounts[0] == 0U);
	CHECK(held->accounts[0].refused == 1U);
	result = settle(feed, seq, CF_SETTLE_MINE, &held, &error, &half);
	CHECK(result == 1 && error == ENOTCONN && half == 0);
	spool_read(&a, &spool);
	CHECK(spool.count == 0U);
	spool_clear(&spool);
	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	account_close(&a);
	account_close(&b);

	/* With it: the new change waits before the old one is discarded. */
	home_make(base, "s1", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	daemon_start(&daemon, kind);
	(void)snprintf(daemon.account, sizeof(daemon.account), "%s", a.path);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;
	running_wait(feed);
	seq = refuse(feed, &a, &held, streams.work, "Mine");

	/* The service changed the place meanwhile: the new change is made on that. */
	(void)snprintf(text, sizeof(text), "{\"v\":1,\"kind\":\"one\",\"id\":\"l\",\"etag\":\"etag-new\",\"title\":\"Lunch\",\"place\":\"Room\",\"can\":" CAN_ALL ","
		       "\"start\":" TOKYO("20270107T120000") ",\"end\":" TOKYO("20270107T130000") "}");
	item_set(&item, "l", text);
	account_sync(&a, streams.work, &item, 1U);
	items_clear(&item, 1U);

	result = cf_settle(feed, "acct-a", 0U, CF_SETTLE_DROP, 0);
	CHECK(result == EINVAL);
	result = settle(feed, seq + 100U, CF_SETTLE_DROP, &held, &error, &half);
	CHECK(result == 1 && error == ENOENT);
	result = settle(feed, seq, CF_SETTLE_MINE, &held, &error, &half);
	CHECK(result == 1 && error == 0 && half == 0);
	CHECK(daemon.asked_op == OL_OP_DISCARD && daemon.incoming_then == 1U);
	CHECK(asked_is(daemon.asked, seq, 0));
	spool_read(&a, &spool);
	CHECK(spool.count == 1U && spool.change[0].op == CE_OP_CHANGE && strcmp(spool.change[0].base, "etag-new") == 0);
	spool_clear(&spool);

	/* Sending again, and knowing it may arrive twice. */
	result = settle(feed, seq, CF_SETTLE_AGAIN, &held, &error, &half);
	CHECK(result == 1 && error == 0 && daemon.asked_op == OL_OP_RETRY);
	CHECK(asked_is(daemon.asked, seq, 0));
	result = settle(feed, seq, CF_SETTLE_TWICE, &held, &error, &half);
	CHECK(result == 1 && error == 0 && asked_is(daemon.asked, seq, 1));

	/* The daemon at work on it: the new change stays, and that is said. */
	(void)pthread_mutex_lock(&daemon.lock);
	daemon.reply_error = EBUSY;
	(void)pthread_mutex_unlock(&daemon.lock);
	result = settle(feed, seq, CF_SETTLE_MINE, &held, &error, &half);
	CHECK(result == 1 && error == EBUSY && half == 1);
	result = settle(feed, seq, CF_SETTLE_DROP, &held, &error, &half);
	CHECK(result == 1 && error == EBUSY && half == 0);

	/* No answer: said so after its time, and the next goes through. */
	(void)pthread_mutex_lock(&daemon.lock);
	daemon.reply_error = 0;
	daemon.silent = 1;
	(void)pthread_mutex_unlock(&daemon.lock);
	result = cf_settle(feed, "acct-a", seq, CF_SETTLE_DROP, 0);
	CHECK(result == 0);
	result = cf_settle(feed, "acct-a", seq, CF_SETTLE_DROP, 0);
	CHECK(result == EBUSY);
	result = settle_wait(feed, &held, &error, &half);
	CHECK(result == 1 && error == ETIMEDOUT && half == 0);
	(void)pthread_mutex_lock(&daemon.lock);
	daemon.silent = 0;
	(void)pthread_mutex_unlock(&daemon.lock);
	result = settle(feed, seq, CF_SETTLE_DROP, &held, &error, &half);
	CHECK(result == 1 && error == 0);
	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	daemon_stop(&daemon);
	account_close(&a);
	account_close(&b);

	/* Removed by the service: made anew, without the people. */
	home_make(base, "s2", kind, sizeof(kind));
	examples_make(kind, &a, &b, &streams);
	daemon_start(&daemon, kind);
	held = feed_open_on(kind, &feed);
	if (held == NULL)
		return;
	running_wait(feed);
	seq = refuse(feed, &a, &held, streams.work, "Mine");
	result = settle(feed, seq, CF_SETTLE_REMAKE, &held, &error, &half);
	CHECK(result == 1 && error == ENOENT);
	memset(&item, 0, sizeof(item));
	item.id = strdup("l");
	item.gone = 1;
	account_sync(&a, streams.work, &item, 1U);
	items_clear(&item, 1U);
	result = settle(feed, seq, CF_SETTLE_MINE, &held, &error, &half);
	CHECK(result == 1 && error == ENOENT);
	result = settle(feed, seq, CF_SETTLE_REMAKE, &held, &error, &half);
	CHECK(result == 1 && error == 0 && daemon.asked_op == OL_OP_DISCARD);
	spool_read(&a, &spool);
	CHECK(spool.count == 1U && spool.change[0].op == CE_OP_CREATE);
	patch = NULL;
	if (spool.count == 1U) {
		error = ol_json_parse(spool.change[0].patch, strlen(spool.change[0].patch), &patch);
		CHECK(error == 0);
	}
	event = NULL;
	if (patch != NULL)
		event = mj_get(patch, "event");
	CHECK(event != NULL && mj_get(event, "people") == NULL);
	CHECK(event != NULL && ol_json_text(event, "title") != NULL && strcmp(ol_json_text(event, "title"), "Mine") == 0);
	mj_free(patch);
	spool_clear(&spool);
	cf_close(feed);
	cal_model_join(NULL);
	cf_snapshot_free(held);
	daemon_stop(&daemon);
	account_close(&a);
	account_close(&b);
}
