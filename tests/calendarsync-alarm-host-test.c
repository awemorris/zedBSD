/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the alarms calendarsync tells while no window of Calendar
 * looks (userland/desktop/calendarsync/alarms.[ch]).
 *
 * The test is the daemon's main thread: it takes what the alarms thread
 * offers and answers it.  The thread reads the clock from a variable the
 * test moves.  Each case has a home of its own, with this computer's
 * calendars under Documents/Calendar and the accounts under the calendar
 * kind's directory.
 *
 *   calendarsync-alarm-host-test DIRECTORY
 *
 * DIRECTORY must be empty.
 */

#include "userland/desktop/calendarsync/alarms.h"

#include "userland/desktop/calendar/choices.h"
#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"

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

/* 2027-01-15 08:00:00 UTC, a Friday. */
#define NOON		1800000000LL

/* What the test answers to what is offered. */
#define ANSWER_TAKE	0
#define ANSWER_REFUSE	1
#define ANSWER_SILENT	2	/* taken, never answered */

/* The most notifications a case keeps. */
#define SAID_MAX	32U

/* The words that allow every change. */
#define CAN_ALL		"[\"change\",\"when\",\"notes\",\"delete\",\"alarm\"]"

#define CHECK(condition) test_check((condition) != 0, __LINE__, #condition)

/* One account as the daemon keeps it. */
struct account {
	char path[1024];
	struct ol_db *db;
	struct ol_queue *queue;
};

/* The items one sync run hands over. */
struct page_source {
	struct ol_item *items;
	size_t count;
	char done[32];
};

/* One case: its home, the alarms thread and what was said. */
struct home {
	char path[512];
	char kind[768];
	char root[768];
	char choices[768];
	struct cs_alarms *alarms;
	unsigned changes;
	struct ce_say said[SAID_MAX];
	size_t said_count;
};

static int failures;

static const struct ce_words test_words = {
	"{1}-{2}", "{1}-{2} at {3}", "Started at {1}", "All day", "{1} at {2}", "{1} events", "You have an event", "Open Calendar"
};

static void test_check(int ok, int line, const char *text);
static void home_make(struct home *home, const char *base, const char *name, int looked);
static void home_start(struct home *home);
static void home_look(struct home *home, int answer);
static void home_event(struct home *home, const char *folder, const char *file, const char *uid, const char *title, int64_t start);
static void home_remove(struct home *home, const char *folder, const char *file);
static void home_choice(struct home *home, const char *key, int shown, int quiet);
static void stamp_of(int64_t when, char *text, size_t room);
static unsigned account_how(void *context, const struct ol_change *change);
static void account_make(struct account *account, const struct home *home, const char *id);
static void account_close(struct account *account);
static void account_record(struct account *account, const char *key, const char *value);
static void account_calendar(struct account *account, const char *id, const char *name, int alarm, char stream[CE_STREAM_ROOM]);
static void account_sync(struct account *account, const char *stream, struct ol_item *items, size_t count);
static void page_fetch(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void item_one(struct ol_item *item, const char *id, const char *title, int64_t start, const char *extra);
static void item_weekly(struct ol_item *item, const char *id, const char *title, int64_t start);
static void items_clear(struct ol_item *items, size_t count);
static void account_remove(struct account *account, const char *key, unsigned reach, const char *name);
static void account_move(struct account *account, const char *key, int64_t start);
static struct ca_view *account_view(const struct account *account);
static const struct ca_event *view_event(const struct ca_view *view, const char *key);
static int said_has(const struct home *home, const char *title);
static void test_local(const char *base);
static void test_two(const char *base);
static void test_files(const char *base);
static void test_folders(const char *base);
static void test_refused(const char *base);
static void test_long_stop(const char *base);
static void test_accounts(const char *base);
static void test_synced(const char *base);
static void test_nothing(const char *base);
static void test_counts(const char *base);
static void counted_account(struct account *account, const struct home *home, const char *id, const char *word);

/*
 * Runs every case in a directory of its own.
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
	(void)setenv("TZ", "UTC", 1);
	tzset();

	test_local(argv[1]);
	test_two(argv[1]);
	test_files(argv[1]);
	test_folders(argv[1]);
	test_refused(argv[1]);
	test_long_stop(argv[1]);
	test_accounts(argv[1]);
	test_synced(argv[1]);
	test_nothing(argv[1]);
	test_counts(argv[1]);

	if (failures != 0) {
		printf("calendarsync-alarm: FAIL (%d)\n", failures);
		return 1;
	}

	/* Succeeded: every case passed. */
	printf("calendarsync-alarm: PASS\n");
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

/* Makes a case's home with its four calendars; looked: the folders of the user's own were seen once. */
static void
home_make(
	struct home *home,
	const char *base,
	const char *name,
	int looked)
{
	static const char *const folders[] = { "Documents", "Documents/Calendar", "Documents/Calendar/Work", "Documents/Calendar/Personal",
					       ".local", ".local/share", ".local/share/keiland", ".local/share/keiland/calendar" };
	struct cal_choices *choices;
	char path[1024];
	size_t at;
	int error;

	memset(home, 0, sizeof(*home));
	(void)snprintf(home->path, sizeof(home->path), "%s/%s", base, name);
	error = mkdir(home->path, 0700);
	CHECK(error == 0);
	for (at = 0; at < sizeof(folders) / sizeof(folders[0]); at++) {
		(void)snprintf(path, sizeof(path), "%s/%s", home->path, folders[at]);
		error = mkdir(path, 0700);
		CHECK(error == 0);
	}
	(void)snprintf(home->kind, sizeof(home->kind), "%s/.local/share/keiland/calendar", home->path);
	(void)snprintf(home->root, sizeof(home->root), "%s/Documents/Calendar", home->path);
	(void)snprintf(home->choices, sizeof(home->choices), "%s/.config/keiland/calendar.json", home->path);
	(void)setenv("HOME", home->path, 1);
	if (!looked)
		return;
	error = cal_choices_open(home->choices, &choices);
	CHECK(error == 0);
	error = cal_choices_set_looked(choices);
	CHECK(error == 0);
	cal_choices_close(choices);
}

/* Starts the alarms thread of a case, as the daemon's tick does. */
static void
home_start(
	struct home *home)
{
	int error;

	(void)setenv("HOME", home->path, 1);
	error = cs_alarms_open(home->kind, home->root, &home->alarms);
	CHECK(error == 0);
	cs_alarms_words(home->alarms, &test_words);
	home_look(home, ANSWER_TAKE);
}

/* Has the thread look at what there is now, taking and answering what it offers. */
static void
home_look(
	struct home *home,
	int answer)
{
	struct ce_say says[CE_SAY_MAX];
	struct timespec pause;
	size_t count;
	size_t at;
	unsigned seen;
	int round;
	int taken;

	/* One change, then until the thread has looked at it. */
	home->changes++;
	cs_alarms_changed(home->alarms);
	pause.tv_sec = 0;
	pause.tv_nsec = 1000000;
	for (round = 0; round < 20000; round++) {
		taken = cs_alarms_take(home->alarms, says, &count);
		if (taken) {
			for (at = 0; at < count && home->said_count < SAID_MAX; at++)
				home->said[home->said_count++] = says[at];
			if (answer == ANSWER_TAKE)
				cs_alarms_answer(home->alarms, 0);
			if (answer == ANSWER_REFUSE)
				cs_alarms_answer(home->alarms, 1);
		}
		seen = cs_alarms_test_seen(home->alarms);
		if (seen >= home->changes)
			return;
		(void)nanosleep(&pause, NULL);
	}
	CHECK(!"the thread looked");
}

/* Writes an event of this computer's, ringing at its start. */
static void
home_event(
	struct home *home,
	const char *folder,
	const char *file,
	const char *uid,
	const char *title,
	int64_t start)
{
	char path[1024];
	char from[24];
	char to[24];
	FILE *out;

	stamp_of(start, from, sizeof(from));
	stamp_of(start + 3600, to, sizeof(to));
	(void)snprintf(path, sizeof(path), "%s/%s/%s", home->root, folder, file);
	out = fopen(path, "w");
	CHECK(out != NULL);
	if (out == NULL)
		return;
	fprintf(out, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nPRODID:-//test//EN\r\nBEGIN:VEVENT\r\nUID:%s\r\nDTSTAMP:20260101T000000Z\r\n"
		     "SUMMARY:%s\r\nDTSTART:%s\r\nDTEND:%s\r\nEND:VEVENT\r\nEND:VCALENDAR\r\n", uid, title, from, to);
	(void)fclose(out);
}

/* Removes an event's file. */
static void
home_remove(
	struct home *home,
	const char *folder,
	const char *file)
{
	char path[1024];
	int status;

	(void)snprintf(path, sizeof(path), "%s/%s/%s", home->root, folder, file);
	status = unlink(path);
	CHECK(status == 0);
}

/* Keeps a choice of the user's for a calendar, as the window does. */
static void
home_choice(
	struct home *home,
	const char *key,
	int shown,
	int quiet)
{
	struct cal_choices *choices;
	int error;

	error = cal_choices_open(home->choices, &choices);
	CHECK(error == 0);
	error = cal_choices_show(choices, key, shown);
	CHECK(error == 0);
	error = cal_choices_set_quiet(choices, key, quiet);
	CHECK(error == 0);
	cal_choices_close(choices);
}

/* A moment of UTC as iCalendar writes it. */
static void
stamp_of(
	int64_t when,
	char *text,
	size_t room)
{
	struct ce_time clock;
	int east;

	ce_zone_clock(ce_zone_utc(), when, &clock, &east);
	(void)snprintf(text, room, "%04d%02d%02dT%02d%02d%02dZ", clock.year, clock.month, clock.day, clock.hour, clock.minute, clock.second);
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

/* Makes an account directory with its card, table and queue. */
static void
account_make(
	struct account *account,
	const struct home *home,
	const char *id)
{
	struct ol_queue_ops operations;
	char path[1200];
	FILE *card;
	int status;
	int error;

	memset(account, 0, sizeof(*account));
	(void)snprintf(account->path, sizeof(account->path), "%s/%s", home->kind, id);
	status = mkdir(account->path, 0700);
	CHECK(status == 0);
	(void)snprintf(path, sizeof(path), "%s/account.json", account->path);
	card = fopen(path, "w");
	CHECK(card != NULL);
	if (card == NULL)
		return;
	fprintf(card, "{\"id\":\"%s\",\"service\":1,\"address\":\"a@example.com\"}", id);
	(void)fclose(card);
	(void)snprintf(path, sizeof(path), "%s/data.db", account->path);
	error = ol_db_open(path, OL_DB_WRITE, &account->db, NULL);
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

/* Writes a calendar's record, with its own alarm of minutes before the start (-1: none). */
static void
account_calendar(
	struct account *account,
	const char *id,
	const char *name,
	int alarm,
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
	calendar.can_write = 1;
	calendar.selected = 1;
	if (alarm >= 0) {
		calendar.alarms[0] = alarm;
		calendar.alarm_count = 1;
	}
	text = NULL;
	error = ce_calendar_write(&calendar, &text, &length);
	CHECK(error == 0);
	(void)snprintf(key, sizeof(key), "k/cal/%s", stream);
	account_record(account, key, text);
	free(text);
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

/* One event of an account, an hour long, extra members after its times. */
static void
item_one(
	struct ol_item *item,
	const char *id,
	const char *title,
	int64_t start,
	const char *extra)
{
	char value[1024];
	char from[24];
	char to[24];

	stamp_of(start, from, sizeof(from));
	stamp_of(start + 3600, to, sizeof(to));
	from[15] = '\0';
	to[15] = '\0';
	(void)snprintf(value, sizeof(value), "{\"v\":1,\"kind\":\"one\",\"id\":\"%s\",\"etag\":\"etag-%s\",\"title\":\"%s\",\"can\":" CAN_ALL ","
		       "\"start\":{\"t\":\"%s\",\"z\":\"UTC\"},\"end\":{\"t\":\"%s\",\"z\":\"UTC\"}%s}", id, id, title, from, to, extra);
	memset(item, 0, sizeof(*item));
	item->id = strdup(id);
	item->value = strdup(value);
	item->length = strlen(value);
}

/* A weekly series of three turns, an hour long, alarms ten minutes before. */
static void
item_weekly(
	struct ol_item *item,
	const char *id,
	const char *title,
	int64_t start)
{
	char value[1024];
	char from[24];
	char to[24];

	stamp_of(start, from, sizeof(from));
	stamp_of(start + 3600, to, sizeof(to));
	from[15] = '\0';
	to[15] = '\0';
	(void)snprintf(value, sizeof(value), "{\"v\":1,\"kind\":\"series\",\"id\":\"%s\",\"uid\":\"%s\",\"etag\":\"etag-%s\",\"title\":\"%s\",\"can\":" CAN_ALL ","
		       "\"start\":{\"t\":\"%s\",\"z\":\"UTC\"},\"end\":{\"t\":\"%s\",\"z\":\"UTC\"},\"alarms\":[10],"
		       "\"rules\":[\"RRULE:FREQ=WEEKLY;COUNT=3\"]}", id, id, id, title, from, to);
	memset(item, 0, sizeof(*item));
	item->id = strdup(id);
	item->value = strdup(value);
	item->length = strlen(value);
}

/* Lets the items go. */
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

/* Reads the account as Calendar shows it; the caller frees the view. */
static struct ca_view *
account_view(
	const struct account *account)
{
	struct ol_card card;
	struct ca_reader *reader;
	struct ca_view *view;
	const char *name;
	int error;

	memset(&card, 0, sizeof(card));
	name = strrchr(account->path, '/');
	(void)snprintf(card.id, sizeof(card.id), "%s", name + 1);
	card.service = 1U;
	error = ca_reader_open(account->path, &card, &reader);
	CHECK(error == 0);
	view = NULL;
	error = ca_reader_read(reader, &view);
	CHECK(error == 0);
	ca_reader_close(reader);

	return view;
}

/* Finds an event of a view by its key. */
static const struct ca_event *
view_event(
	const struct ca_view *view,
	const char *key)
{
	size_t calendar;
	size_t at;
	int order;

	for (calendar = 0; view != NULL && calendar < view->count; calendar++) {
		for (at = 0; at < view->calendars[calendar].count; at++) {
			order = strcmp(view->calendars[calendar].events[at].key, key);
			if (order == 0)
				return &view->calendars[calendar].events[at];
		}
	}

	return NULL;
}

/* Puts a change that waits, removing an event or one turn of a series. */
static void
account_remove(
	struct account *account,
	const char *key,
	unsigned reach,
	const char *name)
{
	struct ca_view *view;
	const struct ca_event *event;
	struct ce_target target;
	struct ce_changes changes;
	char uuid[37];
	unsigned taken;
	int error;

	view = account_view(account);
	event = view_event(view, key);
	CHECK(event != NULL);
	if (event == NULL)
		return;
	memset(&target, 0, sizeof(target));
	target.group = event->group;
	target.key = event->key;
	target.etag = event->etag;
	memset(&changes, 0, sizeof(changes));
	error = ce_change_remove(&target, reach, name, 0, &changes);
	CHECK(error == 0);
	error = ol_incoming_put(account->path, &changes.change[0], -1, uuid);
	CHECK(error == 0);
	error = ol_queue_take(account->queue, &taken);
	CHECK(error == 0);
	ce_changes_clear(&changes);
	ca_view_free(view);
}

/* Puts a change that waits, moving an event to another start. */
static void
account_move(
	struct account *account,
	const char *key,
	int64_t start)
{
	struct ca_view *view;
	const struct ca_event *event;
	struct ce_target target;
	struct ce_changes changes;
	struct ce_edit edit;
	struct ce_event *moved;
	char uuid[37];
	unsigned taken;
	int east;
	int error;

	view = account_view(account);
	event = view_event(view, key);
	CHECK(event != NULL);
	if (event == NULL)
		return;
	moved = NULL;
	error = ce_event_copy(event->group->master, &moved);
	CHECK(error == 0);
	ce_zone_clock(ce_zone_utc(), start, &moved->start.clock, &east);
	ce_zone_clock(ce_zone_utc(), start + 3600, &moved->end.clock, &east);
	memset(&target, 0, sizeof(target));
	target.group = event->group;
	target.key = event->key;
	target.etag = event->etag;
	memset(&edit, 0, sizeof(edit));
	edit.event = moved;
	edit.fields = CE_F_WHEN;
	memset(&changes, 0, sizeof(changes));
	error = ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes);
	CHECK(error == 0);
	error = ol_incoming_put(account->path, &changes.change[0], -1, uuid);
	CHECK(error == 0);
	error = ol_queue_take(account->queue, &taken);
	CHECK(error == 0);
	ce_changes_clear(&changes);
	ce_event_free(moved);
	ca_view_free(view);
}

/* Tells whether a notification of that title was said. */
static int
said_has(
	const struct home *home,
	const char *title)
{
	size_t at;
	int order;

	for (at = 0; at < home->said_count; at++) {
		order = strcmp(home->said[at].title, title);
		if (order == 0)
			return 1;
	}

	return 0;
}

/* One event of this computer's, told once at its start. */
static void
test_local(
	const char *base)
{
	struct home home;
	int order;

	home_make(&home, base, "local", 1);
	home_event(&home, "Work", "a.ics", "a", "Meeting", NOON + 600);
	cs_alarms_test_clock = NOON;
	home_start(&home);

	/* Not before its time. */
	CHECK(home.said_count == 0U);
	CHECK(cs_alarms_next(home.alarms) == NOON + 600);

	/* At its time, once. */
	cs_alarms_test_clock = NOON + 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	CHECK(said_has(&home, "Meeting"));
	order = strcmp(home.said[0].show, "2027-01-15");
	CHECK(order == 0);
	cs_alarms_test_clock = NOON + 700;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
}

/* Two daemons looking at the same home together tell each alarm once. */
static void
test_two(
	const char *base)
{
	struct home home;
	int pipes[2][2];
	pid_t child[2];
	size_t total;
	size_t count;
	ssize_t got;
	int status;
	int side;
	int round;

	home_make(&home, base, "two", 1);
	home_event(&home, "Work", "a.ics", "a", "First", NOON + 600);
	home_event(&home, "Work", "b.ics", "b", "Second", NOON + 600);
	home_event(&home, "Personal", "c.ics", "c", "Third", NOON + 660);

	/* What was told is begun before both, so that neither is the first ever. */
	cs_alarms_test_clock = NOON;
	{
		struct ce_told told;
		int error;

		error = ce_told_begin(home.kind, NOON, 1000U, &told);
		CHECK(error == 0);
		error = ce_told_end(&told, NOON);
		CHECK(error == 0);
	}
	cs_alarms_test_clock = NOON + 660;

	for (side = 0; side < 2; side++) {
		status = pipe(pipes[side]);
		CHECK(status == 0);
		(void)fflush(stdout);
		child[side] = fork();
		CHECK(child[side] >= 0);
		if (child[side] == 0) {
			(void)close(pipes[side][0]);
			home_start(&home);
			for (round = 0; round < 100; round++)
				home_look(&home, ANSWER_TAKE);
			count = home.said_count;
			(void)write(pipes[side][1], &count, sizeof(count));
			_exit(failures != 0);
		}
		(void)close(pipes[side][1]);
	}
	total = 0;
	for (side = 0; side < 2; side++) {
		count = 0;
		got = read(pipes[side][0], &count, sizeof(count));
		CHECK(got == (ssize_t)sizeof(count));
		total += count;
		(void)close(pipes[side][0]);
		(void)waitpid(child[side], &status, 0);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}
	CHECK(total == 3U);
}

/* Files added, changed and removed by another program are followed. */
static void
test_files(
	const char *base)
{
	struct home home;
	unsigned reads;
	unsigned now_read;

	home_make(&home, base, "files", 1);
	home_event(&home, "Work", "a.ics", "a", "Kept", NOON + 7200);
	home_event(&home, "Work", "b.ics", "b", "Moved", NOON + 7200);
	home_event(&home, "Work", "c.ics", "c", "Removed", NOON + 1000);
	cs_alarms_test_clock = NOON;
	home_start(&home);
	reads = cs_alarms_test_reads(home.alarms);
	CHECK(reads == 3U);

	/* Nothing changed: a full look reads no file again. */
	cs_alarms_test_clock = NOON + 310;
	home_look(&home, ANSWER_TAKE);
	now_read = cs_alarms_test_reads(home.alarms);
	CHECK(now_read == reads);

	/* A file added and one removed are seen within a minute; one rewritten in place within five. */
	home_event(&home, "Work", "d.ics", "d", "Added", NOON + 1000);
	home_remove(&home, "Work", "c.ics");
	cs_alarms_test_clock = NOON + 380;
	home_look(&home, ANSWER_TAKE);
	now_read = cs_alarms_test_reads(home.alarms);
	CHECK(now_read == reads + 1U);
	home_event(&home, "Work", "b.ics", "b", "Moved earlier", NOON + 1000);
	cs_alarms_test_clock = NOON + 700;
	home_look(&home, ANSWER_TAKE);
	now_read = cs_alarms_test_reads(home.alarms);
	CHECK(now_read == reads + 2U);
	cs_alarms_test_clock = NOON + 1000;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 2U);
	CHECK(said_has(&home, "Added"));
	CHECK(said_has(&home, "Moved earlier"));
}

/* A new folder is read within a minute; the four's and the seen ones ring, a folder never seen by the window does not. */
static void
test_folders(
	const char *base)
{
	struct home home;
	char path[1024];
	int status;

	home_make(&home, base, "folders", 1);
	cs_alarms_test_clock = NOON;
	home_start(&home);
	(void)snprintf(path, sizeof(path), "%s/Music", home.root);
	status = mkdir(path, 0700);
	CHECK(status == 0);
	home_event(&home, "Music", "a.ics", "a", "Rehearsal", NOON + 600);
	(void)snprintf(path, sizeof(path), "%s/Memos", home.root);
	status = mkdir(path, 0700);
	CHECK(status == 0);
	home_event(&home, "Memos", "m.ics", "m", "Memo", NOON + 600);
	cs_alarms_test_clock = NOON + 61;
	home_look(&home, ANSWER_TAKE);
	cs_alarms_test_clock = NOON + 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	CHECK(said_has(&home, "Rehearsal"));

	/* Folders never looked at by the window stay silent. */
	home_make(&home, base, "unseen", 0);
	(void)snprintf(path, sizeof(path), "%s/Copies", home.root);
	status = mkdir(path, 0700);
	CHECK(status == 0);
	home_event(&home, "Copies", "a.ics", "a", "Old copy", NOON + 600);
	home_event(&home, "Work", "b.ics", "b", "Work one", NOON + 600);
	cs_alarms_test_clock = NOON;
	home_start(&home);
	cs_alarms_test_clock = NOON + 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	CHECK(said_has(&home, "Work one"));

	/* One hidden or quiet says nothing. */
	home_make(&home, base, "quiet", 1);
	home_event(&home, "Work", "a.ics", "a", "Hidden", NOON + 600);
	home_event(&home, "Personal", "b.ics", "b", "Quiet", NOON + 600);
	home_choice(&home, "local/Work", 0, 0);
	home_choice(&home, "local/Personal", 1, 1);
	cs_alarms_test_clock = NOON;
	home_start(&home);
	cs_alarms_test_clock = NOON + 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 0U);
}

/* An alarm the desktop refused, or never answered, is not marked and is said again. */
static void
test_refused(
	const char *base)
{
	struct home home;

	home_make(&home, base, "refused", 1);
	home_event(&home, "Work", "a.ics", "a", "Again", NOON + 600);
	cs_alarms_test_clock = NOON;
	home_start(&home);
	cs_alarms_test_clock = NOON + 600;
	home_look(&home, ANSWER_REFUSE);
	CHECK(home.said_count == 1U);
	CHECK(cs_alarms_next(home.alarms) == NOON + 660);
	cs_alarms_test_clock = NOON + 660;
	home_look(&home, ANSWER_SILENT);
	CHECK(home.said_count == 2U);
	cs_alarms_test_clock = NOON + 720;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 3U);
	cs_alarms_test_clock = NOON + 780;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 3U);
}

/* After a day's stop the old alarms are dropped and many are summed into one. */
static void
test_long_stop(
	const char *base)
{
	struct home home;
	char file[32];
	char uid[16];
	int at;

	home_make(&home, base, "long", 1);
	home_event(&home, "Work", "old.ics", "old", "Old", NOON + 600);
	for (at = 0; at < 8; at++) {
		(void)snprintf(file, sizeof(file), "e%d.ics", at);
		(void)snprintf(uid, sizeof(uid), "e%d", at);
		home_event(&home, "Work", file, uid, uid, NOON + 25 * 3600 - 1800 + at * 60);
	}
	cs_alarms_test_clock = NOON;
	home_start(&home);
	cs_alarms_test_clock = NOON + 25 * 3600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	CHECK(said_has(&home, "8 events"));
	CHECK(!said_has(&home, "Old"));
}

/* The alarms of accounts' events, as the user chose and as changes that wait show them. */
static void
test_accounts(
	const char *base)
{
	struct home home;
	struct account account;
	struct ol_item items[7];
	char work[CE_STREAM_ROOM];
	char other[CE_STREAM_ROOM];
	char silent[CE_STREAM_ROOM];
	char key[96];
	char choice[128];
	int order;

	home_make(&home, base, "accounts", 1);
	account_make(&account, &home, "acct-1");
	account_calendar(&account, "C1", "Work", 10, work);
	account_calendar(&account, "C2", "Other", -1, other);
	account_calendar(&account, "C3", "Silent", -1, silent);
	(void)snprintf(choice, sizeof(choice), "acct-1/%s", other);
	home_choice(&home, choice, 0, 0);
	(void)snprintf(choice, sizeof(choice), "acct-1/%s", silent);
	home_choice(&home, choice, 1, 1);

	/* Shown: one of the calendar's alarm, one declined, one removed, one moved away, and a series with one turn removed. */
	item_one(&items[0], "a", "Standard", NOON + 1200, ",\"alarm_default\":1");
	item_one(&items[1], "b", "Declined", NOON + 1200, ",\"alarms\":[10],\"answer\":\"no\"");
	item_one(&items[2], "c", "Removed", NOON + 1200, ",\"alarms\":[10]");
	item_one(&items[3], "d", "Moved", NOON + 1200, ",\"alarms\":[10]");
	item_weekly(&items[4], "e", "Series", NOON + 1200);
	account_sync(&account, work, items, 5U);
	items_clear(items, 5U);
	item_one(&items[0], "f", "Hidden", NOON + 1200, ",\"alarms\":[10]");
	account_sync(&account, other, items, 1U);
	items_clear(items, 1U);
	item_one(&items[0], "g", "Quiet", NOON + 1200, ",\"alarms\":[10]");
	account_sync(&account, silent, items, 1U);
	items_clear(items, 1U);

	(void)ol_key(key, sizeof(key), work, "c");
	account_remove(&account, key, CE_REACH_ALL, NULL);
	(void)ol_key(key, sizeof(key), work, "d");
	account_move(&account, key, NOON + 7200);
	(void)ol_key(key, sizeof(key), work, "e");
	account_remove(&account, key, CE_REACH_ONE, "20270115T082000");

	cs_alarms_test_clock = NOON;
	home_start(&home);
	cs_alarms_test_clock = NOON + 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	CHECK(said_has(&home, "Standard"));

	/* The series' next turn, and the moved event at its new time. */
	cs_alarms_test_clock = NOON + 7200 - 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 2U);
	CHECK(said_has(&home, "Moved"));
	cs_alarms_test_clock = NOON + 7 * 86400 + 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 3U);
	CHECK(said_has(&home, "Series"));

	/* The one removed with all its turns says nothing at its time either. */
	CHECK(!said_has(&home, "Removed"));
	order = strcmp(home.said[0].show, "2027-01-15");
	CHECK(order == 0);
	account_close(&account);
}

/* An event a synchronization brought, whose alarm is at once, is told when the daemon says the table changed. */
static void
test_synced(
	const char *base)
{
	struct home home;
	struct account account;
	struct ol_item items[1];
	char work[CE_STREAM_ROOM];

	home_make(&home, base, "synced", 1);
	account_make(&account, &home, "acct-1");
	account_calendar(&account, "C1", "Work", -1, work);
	cs_alarms_test_clock = NOON;
	home_start(&home);
	CHECK(home.said_count == 0U);
	cs_alarms_test_clock = NOON + 30;
	item_one(&items[0], "a", "Soon", NOON + 630, ",\"alarms\":[10]");
	account_sync(&account, work, items, 1U);
	items_clear(items, 1U);
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	CHECK(said_has(&home, "Soon"));
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	account_close(&account);
}

/* That nothing is to come any more is told once each time it becomes so. */
static void
test_nothing(
	const char *base)
{
	struct home home;
	int nothing;

	home_make(&home, base, "nothing", 1);
	cs_alarms_test_clock = NOON;
	home_start(&home);
	nothing = cs_alarms_nothing(home.alarms);
	CHECK(nothing == 1);
	nothing = cs_alarms_nothing(home.alarms);
	CHECK(nothing == 0);

	/* An event to come: not nothing. */
	home_event(&home, "Work", "a.ics", "a", "Later", NOON + 600);
	cs_alarms_test_clock = NOON + 61;
	home_look(&home, ANSWER_TAKE);
	nothing = cs_alarms_nothing(home.alarms);
	CHECK(nothing == 0);

	/* Told at its time, and then nothing again, once. */
	cs_alarms_test_clock = NOON + 600;
	home_look(&home, ANSWER_TAKE);
	CHECK(home.said_count == 1U);
	nothing = cs_alarms_nothing(home.alarms);
	CHECK(nothing == 1);
	cs_alarms_test_clock = NOON + 700;
	home_look(&home, ANSWER_TAKE);
	nothing = cs_alarms_nothing(home.alarms);
	CHECK(nothing == 0);

	/* An event months ahead is one to come. */
	home_event(&home, "Work", "b.ics", "b", "Months ahead", NOON + 200 * 86400);
	cs_alarms_test_clock = NOON + 761;
	home_look(&home, ANSWER_TAKE);
	nothing = cs_alarms_nothing(home.alarms);
	CHECK(nothing == 0);
	CHECK(cs_alarms_next(home.alarms) == NOON + 200 * 86400);
}

/* An account with one change of a moved event, blocked with a word. */
static void
counted_account(
	struct account *account,
	const struct home *home,
	const char *id,
	const char *word)
{
	struct ol_item items[1];
	char work[CE_STREAM_ROOM];
	char key[64];
	int error;

	account_make(account, home, id);
	account_calendar(account, "C1", "Work", -1, work);
	item_one(&items[0], "a", "Meeting", NOON + 86400, "");
	account_sync(account, work, items, 1U);
	items_clear(items, 1U);
	(void)ol_key(key, sizeof(key), work, "a");
	account_move(account, key, NOON + 90000);
	error = ol_queue_hold(account->queue, word);
	CHECK(error == 0);
}

/* The changes that wait for the user are counted, the ones tried again by themselves are not. */
static void
test_counts(
	const char *base)
{
	static struct cs_trouble_seen seen[CS_ALARMS_ACCOUNTS];
	struct home home;
	struct account choose;
	struct account retried;
	size_t count;
	size_t at;
	int order;
	int taken;

	home_make(&home, base, "counts", 1);
	counted_account(&choose, &home, "acct-1", "name");
	counted_account(&retried, &home, "acct-2", "busy");

	/* Not at the start, when the accounts had no chance to synchronize. */
	cs_alarms_test_clock = NOON;
	home_start(&home);
	taken = cs_alarms_seen(home.alarms, seen, &count);
	CHECK(taken == 0);

	/* A minute after a table changed. */
	cs_alarms_test_clock = NOON + 61;
	home_look(&home, ANSWER_TAKE);
	cs_alarms_test_clock = NOON + 130;
	home_look(&home, ANSWER_TAKE);
	taken = cs_alarms_seen(home.alarms, seen, &count);
	CHECK(taken == 1);
	CHECK(count == 2U);
	for (at = 0; taken == 1 && at < count; at++) {
		order = strcmp(seen[at].address, "a@example.com");
		CHECK(order == 0);
		order = strcmp(seen[at].id, "acct-1");
		if (order == 0)
			CHECK(seen[at].choices == 1U);
		else
			CHECK(seen[at].choices == 0U);
	}

	/* A jump of the time, as after a sleep, puts it off again. */
	cs_alarms_test_clock = NOON + 7200;
	home_look(&home, ANSWER_TAKE);
	taken = cs_alarms_seen(home.alarms, seen, &count);
	CHECK(taken == 0);
	account_close(&choose);
	account_close(&retried);
}
