/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync changing and removing one turn of a series at
 * Google Calendar, answering invitations there and parting a series whose
 * turns the service removed.
 *
 * The daemon reads the fake service's events into the account's table; the
 * changes are made from the view Calendar reads, with ce_change_edit,
 * ce_change_remove and ce_change_answer, and put into the incoming
 * directory.  The cases are turns found where they are, where they were moved
 * to and where they were removed, turns across a clock change, requests that
 * fail, answers to a whole event and to one turn, and "this and later" after
 * the service removed a turn.  The test reads what the service holds and
 * received, and the account's table.
 */

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/pending.h"
#include "userland/desktop/libonline/queue.h"
#include "userland/desktop/libonline/sync.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ID_A		"33333333333333333333333333333333"
#define LINE_A		ID_A "\t3\t2\t0\tuser@example.com\tUser\ttoken-g\t3600\n"

/* The day the daemon is told it is: 2027-01-10. */
#define NOW_JAN		1799539200LL

/* All the days of the window. */
#define WIDE_FROM	1735689600LL		/* 2025-01-01 */
#define WIDE_TO		1893456000LL		/* 2030-01-01 */

#define MAIN_CAL	"user@example.com"
#define TEAM_CAL	"team@group.calendar.google.com"
#define READ_CAL	"ro@example.com"

#define CALENDARS \
	"{\"id\":\"" MAIN_CAL "\",\"summary\":\"Me\",\"primary\":true,\"accessRole\":\"owner\",\"selected\":true,\"timeZone\":\"Asia/Tokyo\"}"

#define TOKYO(t)	"{\"dateTime\":\"" t "+09:00\",\"timeZone\":\"Asia/Tokyo\"}"
#define ORGANIZER_ME	"\"organizer\":{\"email\":\"" MAIN_CAL "\",\"self\":true}"
#define ORGANIZER_OTHER	"\"organizer\":{\"email\":\"host@example.com\"}"
#define GUESTS \
	"[{\"email\":\"" MAIN_CAL "\",\"self\":true,\"organizer\":true,\"responseStatus\":\"accepted\"}," \
	"{\"email\":\"one@example.com\",\"responseStatus\":\"needsAction\"}," \
	"{\"email\":\"two@example.com\",\"responseStatus\":\"needsAction\"}]"
#define INVITED \
	"[{\"email\":\"host@example.com\",\"organizer\":true,\"responseStatus\":\"accepted\"}," \
	"{\"email\":\"" MAIN_CAL "\",\"self\":true,\"responseStatus\":\"needsAction\"}," \
	"{\"email\":\"other@example.com\",\"responseStatus\":\"needsAction\"}]"

/* A series of an id, weekly from a day at ten in Tokyo, with its repetition. */
#define WEEKLY(id, title, first, rules, extra) \
	"{\"id\":\"" id "\",\"status\":\"confirmed\",\"summary\":\"" title "\",\"iCalUID\":\"" id "@google.com\"," \
	"\"start\":" TOKYO(first "T10:00:00") ",\"end\":" TOKYO(first "T11:00:00") "," \
	"\"recurrence\":[" rules "]," extra "}"

/* A turn of a series changed or moved on its own. */
#define TURN(series, suffix, title, original, start, end) \
	"{\"id\":\"" series "_" suffix "\",\"status\":\"confirmed\",\"summary\":\"" title "\",\"iCalUID\":\"" series "@google.com\"," \
	"\"recurringEventId\":\"" series "\",\"originalStartTime\":" TOKYO(original) "," \
	"\"start\":" TOKYO(start) ",\"end\":" TOKYO(end) "," ORGANIZER_ME "}"

#define FOUR	"\"RRULE:FREQ=WEEKLY;COUNT=4\""
#define SIX	"\"RRULE:FREQ=WEEKLY;COUNT=6\""

#define SERIES_W	WEEKLY("w1", "Weekly", "2027-01-12", FOUR, ORGANIZER_ME)
#define SERIES_DAYS \
	"{\"id\":\"ad\",\"status\":\"confirmed\",\"summary\":\"Allday\",\"iCalUID\":\"ad@google.com\"," \
	"\"start\":{\"date\":\"2027-01-18\"},\"end\":{\"date\":\"2027-01-19\"}," \
	"\"recurrence\":[\"RRULE:FREQ=WEEKLY;COUNT=3\"]," ORGANIZER_ME "}"
#define SERIES_NY \
	"{\"id\":\"n1\",\"status\":\"confirmed\",\"summary\":\"NY\",\"iCalUID\":\"n1@google.com\"," \
	"\"start\":{\"dateTime\":\"2027-03-07T09:00:00-05:00\",\"timeZone\":\"America/New_York\"}," \
	"\"end\":{\"dateTime\":\"2027-03-07T10:00:00-05:00\",\"timeZone\":\"America/New_York\"}," \
	"\"recurrence\":[\"RRULE:FREQ=DAILY;COUNT=10\"]," ORGANIZER_ME "}"
#define SERIES_EARLY \
	"{\"id\":\"m1\",\"status\":\"confirmed\",\"summary\":\"Morning\",\"iCalUID\":\"m1@google.com\"," \
	"\"start\":" TOKYO("2027-01-19T08:00:00") ",\"end\":" TOKYO("2027-01-19T08:30:00") "," \
	"\"recurrence\":[\"RRULE:FREQ=WEEKLY;COUNT=3\"]," ORGANIZER_ME "}"

/* A changed turn of 19 January and moved turns. */
#define CHANGED_19	TURN("w1", "20270119T010000Z", "Weekly changed", "2027-01-19T10:00:00", "2027-01-19T13:00:00", "2027-01-19T14:00:00")
#define MOVED_19	TURN("w1", "20270119T010000Z", "Weekly", "2027-01-19T10:00:00", "2027-01-22T10:00:00", "2027-01-22T11:00:00")
#define MOVED_26	TURN("w1", "20270126T010000Z", "Weekly", "2027-01-26T10:00:00", "2027-01-29T10:00:00", "2027-01-29T11:00:00")

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* The record the queue holds of one change, when it still does. */
struct queued {
	int there;
	unsigned state;
	int unsure;
	char error[17];
	char object[OL_DB_KEY_MAX + 1U];
	uint64_t seq;
};

/* One operation of the user on the event of a title. */
struct op {
	const char *on;		/* its title */
	const char *title;
	const char *start;
	const char *end;
	int remove;
	unsigned answer;	/* CE_ANSWER_*: an answer, not an edit */
	unsigned reach;
	const char *name;	/* of the turn, for one turn and for this and later */
	int tell;
	const char *meanwhile;	/* a change of the service made before it is sent */
	int stopped;		/* the daemon is not running: nothing to tell */
};

/* The changes one operation made. */
struct sent {
	char uuid[2][37];
	size_t count;
	char key[OL_DB_KEY_MAX + 1U];
};

/* The lines of a view. */
struct lines {
	char text[4096];
};

static int failures;
static const char *daemon_path;
static const char *accountd_path;
static const char *work_path;
static unsigned server_port;
static unsigned control_port;
static const char *ca_path;
static unsigned homes;

static void do_check(int cond, int line, const char *text);
static void sleep_ms(int ms);
static int64_t clock_ms(void);
static int ctrl_request(const char *method, const char *path, const char *body, char *out, size_t room);
static void ctrl_post(const char *path, const char *body);
static void change(const char *format, ...);
static void load(const char *events);
static void plan(const char *rules);
static struct mj_value *data_read(void);
static struct mj_value *data_event(struct mj_value *data, const char *calendar, const char *id);
static unsigned write_count(const char *op, int status);
static unsigned mail_count(void);
static unsigned lookups(void);
static struct mj_value *last_body(const char *op);
static void last_id(const char *op, char *id, size_t room);
static const char *stored_text(const char *id, const char *key);
static const char *attendee_word(const char *id, const char *address);
static unsigned attendee_count(const char *id);
static void check_writes(void);
static void write_text(const char *path, const char *text);
static void make_directory(const char *path);
static pid_t start_accountd(const char *home);
static pid_t start_daemon(const char *home, const char *stop);
static void stop_daemon(pid_t pid);
static void stop_process(pid_t pid);
static void home_new(char *home, size_t room);
static void account_path(const char *home, const char *name, char *path, size_t room);
static struct ol_watch *watch_open(const char *home);
static void watch_notify(void *context);
static int wait_account(struct ol_watch *watch, const char *phase, int timeout_ms);
static void when_make(const char *text, struct ce_when *when);
static struct ca_view *view_read(const char *home);
static void lines_read(const char *home, struct lines *lines);
static int line_add(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void lines_sort(struct lines *lines);
static int line_compare(const void *a, const void *b);
static void lines_check(const char *home, struct ol_watch *watch, const char *title, const char *expected, int line);
static int lines_has(const struct lines *lines, const char *line);
static void op_init(struct op *op, const char *on);
static void submit(const char *home, struct ol_watch *watch, const struct op *op, struct sent *sent);
static void take(struct ol_watch *watch);
static void new_key(const char *calendar, const char *id, char *key, size_t room);
static void queued_read(const char *home, const char *uuid, struct queued *queued);
static int recorded_done(const char *home, const char *uuid);
static int wait_done(const char *home, const char *uuid, int timeout_ms);
static int wait_blocked(const char *home, const char *uuid, const char *word, int timeout_ms);
static struct ce_item *item_read(const char *home, const char *key, int *gone);
static void setup(char *home, size_t room, const char *events, const char *stop, struct ol_watch **watch, pid_t *accountd, pid_t *daemon);
static void teardown(struct ol_watch *watch, pid_t accountd, pid_t daemon);
static void wait_killed(pid_t daemon);
static void test_turns(void);
static void test_moved(void);
static void test_shown(void);
static void test_outside(void);
static void test_zones(void);
static void test_faults(void);
static void test_answers(void);
static void test_answer_lost(void);
static void test_declined(void);
static void test_parted(void);
static void test_parted_long(void);

int
main(
	int argc,
	char **argv)
{
	if (argc != 7) {
		fprintf(stderr, "usage: %s DAEMON ACCT_FAKE WORK PORT CTRL CA\n", argv[0]);
		return 2;
	}
	daemon_path = argv[1];
	accountd_path = argv[2];
	work_path = argv[3];
	server_port = (unsigned)atoi(argv[4]);
	control_port = (unsigned)atoi(argv[5]);
	ca_path = argv[6];
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	(void)setenv("TZ", "Asia/Tokyo", 1);

	test_turns();
	test_moved();
	test_shown();
	test_outside();
	test_zones();
	test_faults();
	test_answers();
	test_answer_lost();
	test_declined();
	test_parted();
	test_parted_long();

	if (failures != 0) {
		printf("calendarsync-google-turn-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-google-turn-test: PASS\n");
	return 0;
}

/* Gives the fake service the calendar and its events, and clears its plan. */
static void
load(
	const char *events)
{
	size_t room;
	char *body;

	room = strlen(CALENDARS) + strlen(events) + 256U;
	body = malloc(room);
	(void)snprintf(body, room,
		       "{\"op\":\"load\",\"data\":{\"etags\":true,\"calendars\":[%s],\"events\":{\"" MAIN_CAL "\":[%s]}}}",
		       CALENDARS, events);
	ctrl_post("/change", body);
	free(body);
	plan("");
}

/* How many times the service was asked for the turns of a series. */
static unsigned
lookups(void)
{
	struct mj_value *data;
	struct mj_value *entry;
	struct mj_value *list;
	const char *kind;
	unsigned count;

	data = data_read();
	list = mj_get(data, "requests");
	count = 0U;
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next) {
		kind = ol_json_text(entry, "kind");
		if (kind != NULL && strcmp(kind, "instances") == 0)
			count++;
	}
	mj_free(data);
	return count;
}

/* The id the last write of a kind was for. */
static void
last_id(
	const char *op,
	char *id,
	size_t room)
{
	struct mj_value *data;
	struct mj_value *entry;
	struct mj_value *list;
	const char *kind;
	const char *found;

	data = data_read();
	list = mj_get(data, "writes");
	id[0] = '\0';
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next) {
		kind = ol_json_text(entry, "op");
		found = ol_json_text(entry, "id");
		if (kind != NULL && found != NULL && strcmp(kind, op) == 0)
			(void)snprintf(id, room, "%s", found);
	}
	mj_free(data);
}

/* A text member of a stored event of the main calendar; "" when there is none. */
static const char *
stored_text(
	const char *id,
	const char *key)
{
	static char text[512];
	struct mj_value *data;
	const char *found;

	data = data_read();
	found = ol_json_text(data_event(data, MAIN_CAL, id), key);
	(void)snprintf(text, sizeof(text), "%s", found != NULL ? found : "");
	mj_free(data);
	return text;
}

/* The answer of one attendee of a stored event; "" when there is none. */
static const char *
attendee_word(
	const char *id,
	const char *address)
{
	static char text[64];
	struct mj_value *data;
	struct mj_value *row;
	struct mj_value *rows;
	const char *mail;
	const char *word;

	data = data_read();
	rows = ol_json_array(data_event(data, MAIN_CAL, id), "attendees");
	text[0] = '\0';
	for (row = rows != NULL ? rows->child : NULL; row != NULL; row = row->next) {
		mail = ol_json_text(row, "email");
		word = ol_json_text(row, "responseStatus");
		if (mail != NULL && word != NULL && strcmp(mail, address) == 0)
			(void)snprintf(text, sizeof(text), "%s", word);
	}
	mj_free(data);
	return text;
}

static unsigned
attendee_count(
	const char *id)
{
	struct mj_value *data;
	struct mj_value *row;
	struct mj_value *rows;
	unsigned count;

	data = data_read();
	rows = ol_json_array(data_event(data, MAIN_CAL, id), "attendees");
	count = 0U;
	for (row = rows != NULL ? rows->child : NULL; row != NULL; row = row->next)
		count++;
	mj_free(data);
	return count;
}

/* Whether the lines hold one. */
static int
lines_has(
	const struct lines *lines,
	const char *line)
{
	return strstr(lines->text, line) != NULL;
}

/* The default operation: the whole event of a title. */
static void
op_init(
	struct op *op,
	const char *on)
{
	memset(op, 0, sizeof(*op));
	op->on = on;
	op->reach = CE_REACH_ALL;
}

/* Tells a running daemon to take the changes put. */
static void
take(
	struct ol_watch *watch)
{
	CHECK(ol_watch_send(watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
}

/*
 * Makes the changes of one operation on the event of a title, as Calendar
 * does from its view, lets the service change meanwhile, and puts them into
 * the account's directory.
 */
static void
submit(
	const char *home,
	struct ol_watch *watch,
	const struct op *op,
	struct sent *sent)
{
	struct ca_view *view;
	struct ca_event *found;
	struct ce_event wanted;
	struct ce_target target;
	struct ce_edit edit;
	struct ce_changes changes;
	char directory[512];
	size_t at;
	size_t event;
	int error;

	memset(sent, 0, sizeof(*sent));
	view = view_read(home);
	CHECK(view != NULL);
	if (view == NULL)
		return;
	found = NULL;
	for (at = 0; at < view->count; at++) {
		for (event = 0; event < view->calendars[at].count; event++) {
			if (view->calendars[at].events[event].group->master->title != NULL &&
			    strcmp(view->calendars[at].events[event].group->master->title, op->on) == 0)
				found = &view->calendars[at].events[event];
		}
	}
	CHECK(found != NULL);
	if (found == NULL) {
		printf("  no %s\n", op->on);
		ca_view_free(view);
		return;
	}
	(void)snprintf(sent->key, sizeof(sent->key), "%s", found->key);
	memset(&target, 0, sizeof(target));
	target.group = found->group;
	target.key = found->key;
	target.etag = found->etag;
	target.last = found->last[0] != '\0' ? found->last : NULL;

	/* The values of the edit over those of the event, or of the turn named. */
	wanted = *found->group->master;
	if (op->name != NULL)
		when_make(op->name, &wanted.start);
	if (op->title != NULL)
		wanted.title = (char *)op->title;
	if (op->start != NULL) {
		when_make(op->start, &wanted.start);
		when_make(op->end, &wanted.end);
	}
	memset(&edit, 0, sizeof(edit));
	edit.event = &wanted;
	if (op->title != NULL)
		edit.fields |= CE_F_TITLE;
	if (op->start != NULL)
		edit.fields |= CE_F_WHEN;
	if (op->answer != CE_ANSWER_NONE)
		error = ce_change_answer(&target, op->name, op->answer, op->tell, &changes);
	else if (op->remove != 0)
		error = ce_change_remove(&target, op->reach, op->name, op->tell, &changes);
	else
		error = ce_change_edit(&target, op->reach, op->name, &edit, op->tell, &changes);
	if (error != 0)
		printf("  change refused by the application: %d\n", error);
	CHECK(error == 0 && changes.count >= 1U);
	ca_view_free(view);

	/* Somebody else, before the daemon hears of it. */
	if (op->meanwhile != NULL)
		ctrl_post("/change", op->meanwhile);
	account_path(home, "", directory, sizeof(directory));
	for (at = 0; at < changes.count; at++) {
		CHECK(ol_incoming_put(directory, &changes.change[at], -1, sent->uuid[at]) == 0);
		sent->count++;
	}
	ce_changes_clear(&changes);
	if (op->stopped == 0)
		take(watch);
}

/* A new home, the service's data, the daemon and its first round. */
static void
setup(
	char *home,
	size_t room,
	const char *events,
	const char *stop,
	struct ol_watch **watch,
	pid_t *accountd,
	pid_t *daemon)
{
	home_new(home, room);
	load(events);
	*accountd = start_accountd(home);
	*daemon = start_daemon(home, stop);
	*watch = watch_open(home);
	CHECK(wait_account(*watch, "idle", 20000));
}

/* Ordinary, changed and all-day turns take a new title and time of their own. */
static void
test_turns(void)
{
	static const struct {
		const char *on;
		const char *name;
		const char *title;
		const char *start;
		const char *end;
		const char *id;
		const char *line;
		const char *series;	/* the id of the series */
	} cases[] = {
		{ "Weekly", "20270126T100000", "One26", "20270126T140000", "20270126T150000", "w1_20270126T010000Z", "01-26T05:00;", "w1" },
		{ "Weekly", "20270119T100000", "One19", "20270119T150000", "20270119T160000", "w1_20270119T010000Z", "01-19T06:00;", "w1" },
		{ "Allday", "20270125", "Day25", "20270127", "20270128", "ad_20270125", "01-27T00:00;", "ad" }
	};
	char home[256];
	char id[64];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct mj_value *body;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_turns\n");
	setup(home, sizeof(home), SERIES_W "," CHANGED_19 "," SERIES_DAYS, NULL, &watch, &accountd, &daemon);
	lines_check(home, watch, "Weekly", "01-12T01:00;01-26T01:00;02-02T01:00;", __LINE__);
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		op_init(&op, cases[at].on);
		op.reach = CE_REACH_ONE;
		op.name = cases[at].name;
		op.title = cases[at].title;
		op.start = cases[at].start;
		op.end = cases[at].end;
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK(write_count("patch", 200) == at + 1U);
		CHECK(write_count("patch", 0) == at + 1U);
		last_id("patch", id, sizeof(id));
		CHECK(strcmp(id, cases[at].id) == 0);
		body = last_body("patch");
		CHECK(body != NULL && mj_get(body, "recurrence") == NULL);
		mj_free(body);
		new_key(MAIN_CAL, cases[at].id, key, sizeof(key));
		item = item_read(home, key, NULL);
		CHECK(item != NULL && item->kind == CE_ITEM_CHANGE && strcmp(item->event->title, cases[at].title) == 0);
		ce_item_free(item);
		lines_check(home, watch, cases[at].title, cases[at].line, __LINE__);
		CHECK(strcmp(stored_text(cases[at].series, "summary"), cases[at].on) == 0);
	}
	CHECK(lookups() >= 3U);
	lines_check(home, watch, "Weekly", "01-12T01:00;02-02T01:00;", __LINE__);
	lines_check(home, watch, "Allday", "01-18T00:00;02-01T00:00;", __LINE__);
	CHECK(mail_count() == 0U);
	check_writes();
	teardown(watch, accountd, daemon);
}

/* A turn moved by three days is removed and changed by its original start. */
static void
test_moved(void)
{
	char home[256];
	char id[64];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_moved\n");
	setup(home, sizeof(home), SERIES_W "," MOVED_19 "," MOVED_26, NULL, &watch, &accountd, &daemon);
	op_init(&op, "Weekly");
	op.reach = CE_REACH_ONE;
	op.name = "20270119T100000";
	op.remove = 1;
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	last_id("delete", id, sizeof(id));
	CHECK(strcmp(id, "w1_20270119T010000Z") == 0);
	op_init(&op, "Weekly");
	op.reach = CE_REACH_ONE;
	op.name = "20270126T100000";
	op.title = "Moved26";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	last_id("patch", id, sizeof(id));
	CHECK(strcmp(id, "w1_20270126T010000Z") == 0);
	CHECK(write_count("delete", 204) == 1U && write_count("patch", 200) == 1U);
	lines_check(home, watch, "Weekly", "01-12T01:00;02-02T01:00;", __LINE__);
	lines_check(home, watch, "Moved26", "01-29T01:00;", __LINE__);
	check_writes();
	teardown(watch, accountd, daemon);
}

/* A removed turn leaves the lines at once, before the next changes are read, and stays out. */
static void
test_shown(void)
{
	char home[256];
	char key[OL_DB_KEY_MAX + 1U];
	char series[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct lines lines;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_shown\n");
	setup(home, sizeof(home), SERIES_W, NULL, &watch, &accountd, &daemon);
	plan("{\"when\":{\"method\":\"GET\",\"path\":\"/events$\",\"count\":-1},\"do\":{\"delay_ms\":4000}}");
	op_init(&op, "Weekly");
	op.reach = CE_REACH_ONE;
	op.name = "20270126T100000";
	op.remove = 1;
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	lines_read(home, &lines);
	CHECK(!lines_has(&lines, "01-26T01:00"));
	CHECK(lines_has(&lines, "01-12T01:00") && lines_has(&lines, "01-19T01:00") && lines_has(&lines, "02-02T01:00"));
	new_key(MAIN_CAL, "w1_20270126T010000Z", key, sizeof(key));
	new_key(MAIN_CAL, "w1", series, sizeof(series));
	item = item_read(home, key, NULL);
	CHECK(item != NULL && item->kind == CE_ITEM_GONE);
	CHECK(item != NULL && item->series != NULL && strcmp(item->series, series) == 0);
	CHECK(item != NULL && strcmp(item->event->original, "20270126T100000") == 0);
	CHECK(item != NULL && item->event->etag != NULL && item->event->id != NULL);
	ce_item_free(item);
	plan("");
	lines_check(home, watch, "Weekly", "01-12T01:00;01-19T01:00;02-02T01:00;", __LINE__);
	check_writes();
	teardown(watch, accountd, daemon);
}

/* A turn removed elsewhere, a series removed whole and a turn the series has no more. */
static void
test_outside(void)
{
	static const struct {
		const char *meanwhile;
		int remove;
		const char *word;	/* NULL: done */
	} cases[] = {
		{ "{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w1_20270126T010000Z\"}", 1, NULL },
		{ "{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w1_20270126T010000Z\"}", 0, "conflict" },
		{ "{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w1\"}", 1, NULL },
		{ "{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w1\"}", 0, "conflict" },
		{ "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w1\",\"patch\":{\"recurrence\":[\"RRULE:FREQ=WEEKLY;COUNT=2\"]}}", 1, "refused" },
		{ "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w1\",\"patch\":{\"recurrence\":[\"RRULE:FREQ=WEEKLY;COUNT=2\"]}}", 0, "refused" }
	};
	char home[256];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct lines lines;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_outside\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), SERIES_W, NULL, &watch, &accountd, &daemon);
		op_init(&op, "Weekly");
		op.reach = CE_REACH_ONE;
		op.name = "20270126T100000";
		op.remove = cases[at].remove;
		op.title = cases[at].remove != 0 ? NULL : "One";
		op.meanwhile = cases[at].meanwhile;
		submit(home, watch, &op, &sent);
		if (cases[at].word == NULL)
			CHECK(wait_done(home, sent.uuid[0], 30000));
		else
			CHECK(wait_blocked(home, sent.uuid[0], cases[at].word, 30000));
		CHECK(write_count("patch", 0) == 0U && write_count("delete", 0) == 0U);
		if (at == 0U) {
			(void)wait_account(watch, "idle", 10000);
			sleep_ms(1500);
			new_key(MAIN_CAL, "w1_20270126T010000Z", key, sizeof(key));
			item = item_read(home, key, NULL);
			CHECK(item != NULL && item->kind == CE_ITEM_GONE);
			ce_item_free(item);
			lines_check(home, watch, "Weekly", "01-12T01:00;01-19T01:00;02-02T01:00;", __LINE__);
		}
		if (cases[at].word != NULL && strcmp(cases[at].word, "refused") == 0) {
			lines_read(home, &lines);
			CHECK(lines_has(&lines, "01-19T01:00"));
		}
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/* Turns on both sides of a clock change and of a morning that is the day before in UTC. */
static void
test_zones(void)
{
	static const struct {
		const char *on;
		const char *name;
		const char *title;
		const char *id;
		const char *line;
	} cases[] = {
		{ "NY", "20270313T090000", "NY13", "n1_20270313T140000Z", "03-13T14:00;" },
		{ "NY", "20270314T090000", "NY14", "n1_20270314T130000Z", "03-14T13:00;" },
		{ "Morning", "20270126T080000", "Early", "m1_20270125T230000Z", "01-25T23:00;" }
	};
	char home[256];
	char id[64];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_zones\n");
	setup(home, sizeof(home), SERIES_NY "," SERIES_EARLY, NULL, &watch, &accountd, &daemon);
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		op_init(&op, cases[at].on);
		op.reach = CE_REACH_ONE;
		op.name = cases[at].name;
		op.title = cases[at].title;
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		last_id("patch", id, sizeof(id));
		CHECK(strcmp(id, cases[at].id) == 0);
		lines_check(home, watch, cases[at].title, cases[at].line, __LINE__);
	}
	CHECK(write_count("patch", 200) == 3U && write_count("patch", 0) == 3U);
	check_writes();
	teardown(watch, accountd, daemon);
}

/* The lookup and the write cut, refused for a while or killed at each step. */
static void
test_faults(void)
{
	static const char *const faults[] = {
		"{\"cut_after\":true}", "{\"cut_before\":true}",
		"{\"status\":503,\"retry_after\":1,\"reason\":\"backendError\",\"error_shape\":\"google\"}",
		"{\"status\":429,\"retry_after\":1,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\"}"
	};
	static const char *const stops[] = { "run_after_sending_commit", "run_after_send", "run_before_result_commit" };
	char home[256];
	char rule[256];
	char events[2048];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	const char *stop;
	pid_t accountd;
	pid_t daemon;
	unsigned tell;
	size_t at;
	int lookup;
	int remove;

	printf("== test_faults\n");
	(void)snprintf(events, sizeof(events), WEEKLY("w1", "Weekly", "2027-01-12", FOUR, ORGANIZER_ME ",\"attendees\":" GUESTS));
	for (at = 0; at < 14U; at++) {
		remove = (int)(at % 2U);
		lookup = at >= 4U && at < 8U;
		stop = at >= 8U ? stops[(at - 8U) / 2U % 3U] : NULL;
		tell = (at % 3U) == 0U ? 0U : 1U;
		setup(home, sizeof(home), events, stop, &watch, &accountd, &daemon);
		op_init(&op, "Weekly");
		op.reach = CE_REACH_ONE;
		op.name = "20270126T100000";
		op.remove = remove;
		op.title = remove != 0 ? NULL : "One";
		op.tell = (int)tell;
		rule[0] = '\0';
		if (at < 8U)
			(void)snprintf(rule, sizeof(rule), "{\"when\":{\"method\":\"%s\",\"path\":\"%s\"},\"do\":%s}",
				       lookup ? "GET" : remove != 0 ? "DELETE" : "PATCH",
				       lookup ? "/instances$" : "/events/", faults[at % 4U]);
		plan(rule);
		submit(home, watch, &op, &sent);
		if (stop != NULL) {
			wait_killed(daemon);
			daemon = start_daemon(home, NULL);
		}
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(write_count(remove != 0 ? "delete" : "patch", remove != 0 ? 204 : 200) == 1U);
		CHECK(mail_count() == (tell != 0U ? 2U : 0U));
		if (remove != 0)
			lines_check(home, watch, "Weekly", "01-12T01:00;01-19T01:00;02-02T01:00;", __LINE__);
		else
			lines_check(home, watch, "One", "01-26T01:00;", __LINE__);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/* The answers, to the whole invitation and to one turn, and who may not answer. */
static void
test_answers(void)
{
	static const struct {
		unsigned answer;
		const char *word;
	} answers[] = {
		{ CE_ANSWER_YES, "accepted" }, { CE_ANSWER_MAYBE, "tentative" }, { CE_ANSWER_NO, "declined" }
	};
	char home[256];
	char events[2048];
	char id[64];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct mj_value *body;
	struct mj_value *rows;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;
	int one;

	printf("== test_answers\n");
	(void)snprintf(events, sizeof(events), WEEKLY("p1", "Party", "2027-01-12", FOUR, ORGANIZER_OTHER ",\"attendees\":" INVITED));
	for (at = 0; at < 3U; at++) {
		for (one = 0; one < 2; one++) {
			setup(home, sizeof(home), events, NULL, &watch, &accountd, &daemon);
			op_init(&op, "Party");
			op.answer = answers[at].answer;
			op.name = one != 0 ? "20270119T100000" : NULL;
			op.tell = 1;
			submit(home, watch, &op, &sent);
			CHECK(wait_done(home, sent.uuid[0], 30000));
			CHECK(write_count("patch", 200) == 1U && write_count("patch", 0) == 1U);
			last_id("patch", id, sizeof(id));
			CHECK(strcmp(id, one != 0 ? "p1_20270119T010000Z" : "p1") == 0);
			body = last_body("patch");
			rows = body != NULL ? mj_get(body, "attendees") : NULL;
			CHECK(body != NULL && mj_get(body, "attendeesOmitted") != NULL);
			CHECK(rows != NULL && rows->child != NULL && rows->child->next == NULL);
			mj_free(body);
			CHECK(strcmp(attendee_word(id, MAIN_CAL), answers[at].word) == 0);
			CHECK(attendee_count(id) == 3U);
			new_key(MAIN_CAL, id, key, sizeof(key));
			item = item_read(home, key, NULL);
			CHECK(item != NULL && item->event->answer == answers[at].answer);
			ce_item_free(item);
			CHECK(mail_count() == 1U);
			check_writes();
			teardown(watch, accountd, daemon);
		}
	}

	/* The same answer given elsewhere is not sent. */
	setup(home, sizeof(home), events, NULL, &watch, &accountd, &daemon);
	op_init(&op, "Party");
	op.answer = CE_ANSWER_YES;
	op.meanwhile = "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"p1\",\"patch\":{\"attendees\":["
		"{\"email\":\"" MAIN_CAL "\",\"self\":true,\"responseStatus\":\"accepted\"}]}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	CHECK(write_count("patch", 0) == 0U);
	teardown(watch, accountd, daemon);

	/* The account runs it by now, or has no row of its own. */
	setup(home, sizeof(home), events, NULL, &watch, &accountd, &daemon);
	op_init(&op, "Party");
	op.answer = CE_ANSWER_NO;
	op.meanwhile = "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"p1\",\"patch\":{\"organizer\":{\"email\":\"" MAIN_CAL "\",\"self\":true}}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "not_invited", 30000));
	CHECK(write_count("patch", 0) == 0U);
	teardown(watch, accountd, daemon);
	setup(home, sizeof(home), events, NULL, &watch, &accountd, &daemon);
	op_init(&op, "Party");
	op.answer = CE_ANSWER_NO;
	op.meanwhile = "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"p1\",\"patch\":{\"attendees\":[{\"email\":\"team@example.com\",\"responseStatus\":\"needsAction\"}]}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "not_invited", 30000));
	CHECK(write_count("patch", 0) == 0U);
	teardown(watch, accountd, daemon);
}

/* An answer whose reply is lost is sent once. */
static void
test_answer_lost(void)
{
	char home[256];
	char events[2048];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int one;

	printf("== test_answer_lost\n");
	(void)snprintf(events, sizeof(events), WEEKLY("p1", "Party", "2027-01-12", FOUR, ORGANIZER_OTHER ",\"attendees\":" INVITED));
	for (one = 0; one < 2; one++) {
		setup(home, sizeof(home), events, NULL, &watch, &accountd, &daemon);
		plan("{\"when\":{\"method\":\"PATCH\"},\"do\":{\"cut_after\":true}}");
		op_init(&op, "Party");
		op.answer = CE_ANSWER_YES;
		op.name = one != 0 ? "20270119T100000" : NULL;
		op.tell = 1;
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 60000));
		CHECK(write_count("patch", 0) == 1U);
		CHECK(mail_count() == 1U);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/* A declined invitation stays; one that is gone is declined, not accepted. */
static void
test_declined(void)
{
	char home[256];
	char events[2048];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int remove;

	printf("== test_declined\n");
	(void)snprintf(events, sizeof(events), WEEKLY("p1", "Party", "2027-01-12", FOUR, ORGANIZER_OTHER ",\"attendees\":" INVITED));
	setup(home, sizeof(home), events, NULL, &watch, &accountd, &daemon);
	op_init(&op, "Party");
	op.answer = CE_ANSWER_NO;
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	CHECK(strcmp(stored_text("p1", "status"), "cancelled") != 0);
	new_key(MAIN_CAL, "p1", key, sizeof(key));
	item = item_read(home, key, NULL);
	CHECK(item != NULL && item->event->answer == CE_ANSWER_NO);
	ce_item_free(item);
	teardown(watch, accountd, daemon);

	for (remove = 0; remove < 2; remove++) {
		setup(home, sizeof(home), events, NULL, &watch, &accountd, &daemon);
		op_init(&op, "Party");
		op.answer = remove != 0 ? CE_ANSWER_YES : CE_ANSWER_NO;
		op.meanwhile = "{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"p1\"}";
		submit(home, watch, &op, &sent);
		if (remove == 0)
			CHECK(wait_done(home, sent.uuid[0], 30000));
		else
			CHECK(wait_blocked(home, sent.uuid[0], "conflict", 30000));
		CHECK(write_count("patch", 0) == 0U);
		teardown(watch, accountd, daemon);
	}
}

/*
 * "This and later" after the service removed a turn: the new series has it
 * removed too, whether the removal was read before or not, and nobody is
 * mailed.
 */
static void
test_parted(void)
{
	static const struct {
		int stopped;		/* the daemon does not run while the turns go */
		int before;		/* the turn before the cut is removed too */
		int moved;		/* the new series starts a day later */
		const char *old_lines;
		const char *new_lines;
		const char *excluded;
	} cases[] = {
		{ 0, 0, 0, "01-12T01:00;01-19T01:00;", "01-26T01:00;02-02T01:00;02-16T01:00;", "20270209T100000" },
		{ 1, 0, 0, "01-12T01:00;01-19T01:00;", "01-26T01:00;02-02T01:00;02-16T01:00;", "20270209T100000" },
		{ 0, 1, 0, "01-12T01:00;", "01-26T01:00;02-02T01:00;02-16T01:00;", "20270209T100000" },
		{ 0, 0, 1, "01-12T01:00;01-19T01:00;", "01-27T01:00;02-03T01:00;02-17T01:00;", "20270210T100000" }
	};
	char home[256];
	char rule[128];
	struct ol_watch *watch;
	struct mj_value *body;
	struct mj_value *lines;
	struct mj_value *entry;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;
	int found;

	printf("== test_parted\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), WEEKLY("w2", "Weekly", "2027-01-12", SIX, ORGANIZER_ME), NULL, &watch, &accountd, &daemon);
		if (cases[at].stopped != 0)
			stop_daemon(daemon);
		change("{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w2_20270209T010000Z\"}");
		if (cases[at].before != 0)
			change("{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w2_20270119T010000Z\"}");
		if (cases[at].stopped == 0)
			lines_check(home, watch, "Weekly",
				    cases[at].before != 0 ? "01-12T01:00;01-26T01:00;02-02T01:00;02-16T01:00;" :
				    "01-12T01:00;01-19T01:00;01-26T01:00;02-02T01:00;02-16T01:00;", __LINE__);
		op_init(&op, "Weekly");
		op.reach = CE_REACH_LATER;
		op.name = "20270126T100000";
		op.title = "Later";
		if (cases[at].moved != 0) {
			op.start = "20270127T100000";
			op.end = "20270127T110000";
		}
		op.stopped = cases[at].stopped;
		submit(home, watch, &op, &sent);
		if (cases[at].stopped != 0)
			daemon = start_daemon(home, NULL);
		CHECK(sent.count == 2U);
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(wait_done(home, sent.uuid[1], 30000));
		body = last_body("insert");
		lines = body != NULL ? mj_get(body, "recurrence") : NULL;
		(void)snprintf(rule, sizeof(rule), "EXDATE;TZID=Asia/Tokyo:%s", cases[at].excluded);
		found = 0;
		for (entry = lines != NULL ? lines->child : NULL; entry != NULL; entry = entry->next) {
			if (entry->text != NULL && strcmp(entry->text, rule) == 0)
				found = 1;
		}
		CHECK(found == 1);
		mj_free(body);
		lines_check(home, watch, "Weekly", cases[at].old_lines, __LINE__);
		lines_check(home, watch, "Later", cases[at].new_lines, __LINE__);
		CHECK(mail_count() == 0U);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/*
 * A series with more removed turns than the pages read at once: nothing is
 * written while the service's list cannot be read to its end, and the new
 * series has every removed turn once it can.
 */
static void
test_parted_long(void)
{
	char home[256];
	char id[128];
	struct ol_watch *watch;
	struct mj_value *body;
	struct mj_value *lines;
	struct mj_value *entry;
	struct op op;
	struct sent sent;
	struct tm day;
	pid_t accountd;
	pid_t daemon;
	unsigned at;
	int found;

	printf("== test_parted_long\n");
	setup(home, sizeof(home), WEEKLY("w3", "Weekly", "2027-01-12", "\"RRULE:FREQ=WEEKLY;COUNT=60\"", ORGANIZER_ME), NULL, &watch, &accountd, &daemon);
	stop_daemon(daemon);

	/* The turns of 2027-02-02 to 2027-11-23 go, and the service lists one event a page. */
	for (at = 3U; at <= 45U; at++) {
		memset(&day, 0, sizeof(day));
		day.tm_year = 127;
		day.tm_mday = 12 + (int)at * 7;
		day.tm_isdst = -1;
		(void)timegm(&day);
		(void)snprintf(id, sizeof(id), "{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"w3_%04d%02d%02dT010000Z\"}",
			       day.tm_year + 1900, day.tm_mon + 1, day.tm_mday);
		change(id);
	}
	change("{\"op\":\"set\",\"key\":\"page\",\"value\":1}");
	op_init(&op, "Weekly");
	op.reach = CE_REACH_LATER;
	op.name = "20270126T100000";
	op.title = "Later";
	op.stopped = 1;
	submit(home, watch, &op, &sent);
	daemon = start_daemon(home, NULL);
	CHECK(sent.count == 2U);
	sleep_ms(8000);
	CHECK(write_count("insert", 200) == 0U);

	/* The list can be read whole. */
	change("{\"op\":\"set\",\"key\":\"page\",\"value\":250}");
	CHECK(wait_done(home, sent.uuid[0], 60000));
	CHECK(wait_done(home, sent.uuid[1], 60000));
	CHECK(write_count("insert", 200) == 1U);
	body = last_body("insert");
	lines = body != NULL ? mj_get(body, "recurrence") : NULL;
	found = 0;
	for (entry = lines != NULL ? lines->child : NULL; entry != NULL; entry = entry->next) {
		if (entry->text == NULL || strncmp(entry->text, "EXDATE", 6U) != 0)
			continue;
		if (strstr(entry->text, "20270202T100000") != NULL)
			found++;
		if (strstr(entry->text, "20271123T100000") != NULL)
			found++;
	}
	CHECK(found == 2);
	mj_free(body);
	check_writes();
	teardown(watch, accountd, daemon);
}

static void
do_check(
	int cond,
	int line,
	const char *text)
{
	if (cond == 0) {
		failures++;
		printf("FAIL line %d: %s\n", line, text);
	}
}

static void
sleep_ms(
	int ms)
{
	struct timespec time;

	time.tv_sec = ms / 1000;
	time.tv_nsec = (long)(ms % 1000) * 1000000L;
	(void)nanosleep(&time, NULL);
}

static int64_t
clock_ms(void)
{
	struct timespec time;

	(void)clock_gettime(CLOCK_MONOTONIC, &time);
	return (int64_t)time.tv_sec * 1000LL + (int64_t)(time.tv_nsec / 1000000L);
}

/* Sends one request to the control port of the fake server. */
static int
ctrl_request(
	const char *method,
	const char *path,
	const char *body,
	char *out,
	size_t room)
{
	static char answer[1U << 20];
	struct sockaddr_in address;
	char head[512];
	const char *start;
	size_t length;
	size_t sent;
	size_t used;
	ssize_t got;
	int fd;

	fd = socket(AF_INET, SOCK_STREAM, 0);
	if (fd < 0)
		return -1;
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons((uint16_t)control_port);
	if (connect(fd, (const struct sockaddr *)&address, sizeof(address)) != 0) {
		(void)close(fd);
		return -1;
	}
	length = strlen(body);
	(void)snprintf(head, sizeof(head),
		       "%s %s HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
		       method, path, length);
	if (write(fd, head, strlen(head)) < 0) {
		(void)close(fd);
		return -1;
	}
	for (sent = 0U; sent < length; sent += (size_t)got) {
		got = write(fd, body + sent, length - sent);
		if (got <= 0) {
			(void)close(fd);
			return -1;
		}
	}
	used = 0;
	for (;;) {
		got = read(fd, answer + used, sizeof(answer) - 1U - used);
		if (got <= 0)
			break;
		used += (size_t)got;
	}
	answer[used] = '\0';
	(void)close(fd);
	if (out != NULL) {
		start = strstr(answer, "\r\n\r\n");
		(void)snprintf(out, room, "%s", start != NULL ? start + 4 : "");
	}
	return 0;
}

static void
ctrl_post(
	const char *path,
	const char *body)
{
	CHECK(ctrl_request("POST", path, body, NULL, 0U) == 0);
}

/* Makes one change of the fake calendar service. */
static void
change(
	const char *format,
	...)
{
	char body[4096];
	va_list arguments;

	va_start(arguments, format);
	(void)vsnprintf(body, sizeof(body), format, arguments);
	va_end(arguments);
	ctrl_post("/change", body);
}

/* Sets the server's rules, counted from now. */
static void
plan(
	const char *rules)
{
	char body[1024];

	(void)snprintf(body, sizeof(body), "{\"rules\":[%s]}", rules);
	ctrl_post("/plan", body);
	ctrl_post("/reset", "{}");
}

/* Everything the service holds and received. */
static struct mj_value *
data_read(void)
{
	static char data[1U << 20];
	struct mj_value *root;

	CHECK(ctrl_request("GET", "/data", "", data, sizeof(data)) == 0);
	root = NULL;
	CHECK(ol_json_parse(data, strlen(data), &root) == 0);
	return root;
}

/* One event of the service's data, or NULL. */
static struct mj_value *
data_event(
	struct mj_value *data,
	const char *calendar,
	const char *id)
{
	return mj_get(mj_get(mj_get(data, "events"), calendar), id);
}

/* How many writes of a kind the service answered with a status. */
static unsigned
write_count(
	const char *op,
	int status)
{
	struct mj_value *data;
	struct mj_value *entry;
	struct mj_value *list;
	const char *kind;
	int64_t answered;
	unsigned count;

	data = data_read();
	list = mj_get(data, "writes");
	count = 0U;
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next) {
		kind = ol_json_text(entry, "op");
		answered = 0;
		(void)ol_json_integer(entry, "status", &answered);
		if (kind != NULL && strcmp(kind, op) == 0 && (status == 0 || answered == status))
			count++;
	}
	mj_free(data);
	return count;
}

/* The mails the service sent to other people. */
static unsigned
mail_count(void)
{
	struct mj_value *data;
	struct mj_value *entry;
	struct mj_value *list;
	unsigned total;

	data = data_read();
	list = mj_get(data, "mails");
	total = 0U;
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next)
		total += (unsigned)atoi(entry->text);
	mj_free(data);
	return total;
}

/* The body of the last write of a kind, the caller's; NULL: none. */
static struct mj_value *
last_body(
	const char *op)
{
	struct mj_value *data;
	struct mj_value *entry;
	struct mj_value *found;
	struct mj_value *list;
	struct mj_value *body;
	const char *kind;
	char *text;
	size_t length;

	data = data_read();
	list = mj_get(data, "writes");
	found = NULL;
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next) {
		kind = ol_json_text(entry, "op");
		if (kind != NULL && strcmp(kind, op) == 0)
			found = entry;
	}
	body = NULL;
	text = NULL;
	if (found != NULL && ol_json_write(mj_get(found, "body"), &text, &length) == 0)
		CHECK(ol_json_parse(text, length, &body) == 0);
	free(text);
	mj_free(data);
	return body;
}

/* Every write said whom to tell, and none was found wrong. */
static void
check_writes(void)
{
	struct mj_value *data;
	struct mj_value *entry;
	struct mj_value *list;
	const char *updates;
	int64_t status;

	data = data_read();
	list = mj_get(data, "writes");
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next) {
		updates = ol_json_text(entry, "updates");
		status = 0;
		(void)ol_json_integer(entry, "status", &status);
		CHECK(updates != NULL && (strcmp(updates, "none") == 0 || strcmp(updates, "all") == 0));
		CHECK(status != 400);
	}
	mj_free(data);
}

static void
write_text(
	const char *path,
	const char *text)
{
	FILE *file;

	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file != NULL) {
		(void)fputs(text, file);
		(void)fclose(file);
	}
}

/* Makes a directory and those above it. */
static void
make_directory(
	const char *path)
{
	char copy[512];
	char *slash;

	(void)snprintf(copy, sizeof(copy), "%s", path);
	for (slash = strchr(copy + 1, '/'); slash != NULL; slash = strchr(slash + 1, '/')) {
		*slash = '\0';
		(void)mkdir(copy, 0700);
		*slash = '/';
	}
	(void)mkdir(copy, 0700);
}

static pid_t
start_accountd(
	const char *home)
{
	char socket_path[512];
	char file_path[512];
	struct stat status;
	pid_t pid;
	int tries;

	(void)snprintf(socket_path, sizeof(socket_path), "%s/acct.sock", home);
	(void)snprintf(file_path, sizeof(file_path), "%s/accounts.txt", home);
	write_text(file_path, LINE_A);
	(void)unlink(socket_path);
	pid = fork();
	if (pid == 0) {
		execl(accountd_path, accountd_path, "-s", socket_path, "-f", file_path, (char *)NULL);
		_exit(127);
	}
	for (tries = 0; tries < 200; tries++) {
		if (stat(socket_path, &status) == 0)
			break;
		sleep_ms(10);
	}
	return pid;
}

/* Starts the daemon; stop names a stop point it is killed at once, or NULL. */
static pid_t
start_daemon(
	const char *home,
	const char *stop)
{
	char socket_path[512];
	char log_path[512];
	char mark_path[512];
	char base[128];
	char host[64];
	char when[32];
	pid_t pid;
	int log;

	(void)snprintf(socket_path, sizeof(socket_path), "%s/acct.sock", home);
	(void)snprintf(log_path, sizeof(log_path), "%s/daemon.log", home);
	(void)snprintf(mark_path, sizeof(mark_path), "%s/stopped", home);
	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/calendar/v3", server_port);
	(void)snprintf(host, sizeof(host), "127.0.0.1:%u", server_port);
	(void)snprintf(when, sizeof(when), "%lld", NOW_JAN);
	pid = fork();
	if (pid == 0) {
		log = open(log_path, O_WRONLY | O_CREAT | O_APPEND, 0600);
		if (log >= 0) {
			(void)dup2(log, 1);
			(void)dup2(log, 2);
		}
		(void)setenv("HOME", home, 1);
		(void)setenv("KL_ACCOUNTD_SOCKET", socket_path, 1);
		(void)setenv("CALENDARSYNC_GOOGLE_BASE", base, 1);
		(void)setenv("CALENDARSYNC_HOST", host, 1);
		(void)setenv("CALENDARSYNC_CA", ca_path, 1);
		(void)setenv("CALENDARSYNC_NOW", when, 1);
		if (stop != NULL) {
			(void)setenv("CALENDARSYNC_STOP", stop, 1);
			(void)setenv("CALENDARSYNC_STOPPED", mark_path, 1);
		}
		(void)unsetenv("WAYLAND_DISPLAY");
		execl(daemon_path, daemon_path, (char *)NULL);
		_exit(127);
	}
	return pid;
}

/* Ends the daemon the way the session does. */
static void
stop_daemon(
	pid_t pid)
{
	int64_t start;
	int status;

	if (pid <= 0)
		return;
	start = clock_ms();
	(void)kill(pid, SIGTERM);
	while (waitpid(pid, &status, WNOHANG) != pid) {
		if (clock_ms() - start > 5000) {
			CHECK(!"the daemon did not stop");
			(void)kill(pid, SIGKILL);
			(void)waitpid(pid, &status, 0);
			return;
		}
		sleep_ms(10);
	}
}

static void
stop_process(
	pid_t pid)
{
	int status;

	if (pid <= 0)
		return;
	(void)kill(pid, SIGTERM);
	(void)waitpid(pid, &status, 0);
}

static void
home_new(
	char *home,
	size_t room)
{
	homes++;
	(void)snprintf(home, room, "%s/%u", work_path, homes);
	make_directory(home);
}

static void
account_path(
	const char *home,
	const char *name,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/.local/share/keiland/calendar/%s%s", home, ID_A, name);
}

static struct ol_watch *
watch_open(
	const char *home)
{
	static const char *const kinds[1] = { "calendar" };
	struct ol_watch *watch;

	(void)setenv("HOME", home, 1);
	watch = NULL;
	CHECK(ol_watch_open(kinds, 1U, "test", watch_notify, NULL, &watch) == 0);
	return watch;
}

static void
watch_notify(
	void *context)
{
	(void)context;
}

static int
wait_account(
	struct ol_watch *watch,
	const char *phase,
	int timeout_ms)
{
	struct ol_status status;
	int64_t start;
	size_t at;

	start = clock_ms();
	for (;;) {
		(void)ol_watch_get(watch, 0U, &status);
		if (status.running != 0) {
			for (at = 0; at < status.count; at++) {
				if (strcmp(status.accounts[at].id, ID_A) == 0 && strcmp(status.accounts[at].phase, phase) == 0)
					return 1;
			}
		}
		if (clock_ms() - start > timeout_ms)
			return 0;
		sleep_ms(20);
	}
}

static void
when_make(
	const char *text,
	struct ce_when *when)
{
	int all_day;

	memset(when, 0, sizeof(*when));
	CHECK(ce_name_read(text, &when->clock, &all_day) == 0);
	when->all_day = all_day;
	when->instant = CE_NO_INSTANT;
	if (all_day)
		return;
	(void)snprintf(when->zone_name, sizeof(when->zone_name), "%s", "Asia/Tokyo");
	when->zone = ce_zone_named("Asia/Tokyo");
	when->instant = ce_zone_instant(when->zone, &when->clock, NULL);
}

/* The account's view as Calendar reads it; NULL while there is no table. */
static struct ca_view *
view_read(
	const char *home)
{
	struct ol_card card;
	struct ca_reader *reader;
	struct ca_view *view;
	char directory[512];

	memset(&card, 0, sizeof(card));
	(void)snprintf(card.id, sizeof(card.id), "%s", ID_A);
	card.service = 3U;
	(void)snprintf(card.address, sizeof(card.address), "%s", "user@example.com");
	account_path(home, "", directory, sizeof(directory));
	reader = NULL;
	if (ca_reader_open(directory, &card, &reader) != 0)
		return NULL;
	view = NULL;
	if (ca_reader_read(reader, &view) != 0)
		view = NULL;
	ca_reader_close(reader);
	return view;
}

/* Every turn the view shows, "title|start in UTC", by start. */
static void
lines_read(
	const char *home,
	struct lines *lines)
{
	struct ca_view *view;
	struct ca_calendar *calendar;
	unsigned partly;
	size_t at;
	size_t event;

	memset(lines, 0, sizeof(*lines));
	view = view_read(home);
	if (view == NULL)
		return;
	for (at = 0; at < view->count; at++) {
		calendar = &view->calendars[at];
		for (event = 0; event < calendar->count; event++) {
			partly = 0U;
			CHECK(ce_group_each(calendar->events[event].group, WIDE_FROM, WIDE_TO, ce_zone_utc(), line_add, lines, &partly) == 0);
		}
	}
	ca_view_free(view);
	lines_sort(lines);
}

static int
line_add(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct lines *lines;
	struct tm clock;
	char start[32];
	size_t used;
	time_t seconds;

	(void)end;
	lines = context;
	seconds = (time_t)turn->instant;
	(void)gmtime_r(&seconds, &clock);
	(void)strftime(start, sizeof(start), "%m-%dT%H:%M", &clock);
	used = strlen(lines->text);
	(void)snprintf(lines->text + used, sizeof(lines->text) - used, "%s|%s;", event->title != NULL ? event->title : "", start);
	return 0;
}

/* Puts the "title|start;" lines in the order of their starts. */
static void
lines_sort(
	struct lines *lines)
{
	char copy[4096];
	char *parts[128];
	char *at;
	char *end;
	size_t count;
	size_t part;
	size_t used;

	(void)snprintf(copy, sizeof(copy), "%s", lines->text);
	count = 0U;
	for (at = copy; count < 128U; at = end + 1) {
		end = strchr(at, ';');
		if (end == NULL)
			break;
		*end = '\0';
		parts[count] = at;
		count++;
	}
	qsort(parts, count, sizeof(*parts), line_compare);
	lines->text[0] = '\0';
	for (part = 0U; part < count; part++) {
		used = strlen(lines->text);
		(void)snprintf(lines->text + used, sizeof(lines->text) - used, "%s;", parts[part]);
	}
}

static int
line_compare(
	const void *a,
	const void *b)
{
	const char *x;
	const char *y;

	x = *(const char *const *)a;
	y = *(const char *const *)b;
	return strcmp(strchr(x, '|'), strchr(y, '|'));
}

/*
 * Waits for the turns of a title, "start;start;" by start, to be as expected,
 * after the next round has read the service.
 */
static void
lines_check(
	const char *home,
	struct ol_watch *watch,
	const char *title,
	const char *expected,
	int line)
{
	struct lines lines;
	char found[1024];
	char copy[4096];
	char *at;
	char *end;
	size_t used;
	size_t length;
	int64_t start;

	start = clock_ms();
	length = strlen(title);
	for (;;) {
		sleep_ms(300);
		(void)wait_account(watch, "idle", 10000);
		lines_read(home, &lines);
		found[0] = '\0';
		(void)snprintf(copy, sizeof(copy), "%s", lines.text);
		for (at = copy; (end = strchr(at, ';')) != NULL; at = end + 1) {
			*end = '\0';
			if (strncmp(at, title, length) != 0 || at[length] != '|')
				continue;
			used = strlen(found);
			(void)snprintf(found + used, sizeof(found) - used, "%s;", at + length + 1U);
		}
		if (strcmp(found, expected) == 0 || clock_ms() - start > 8000)
			break;
	}
	if (strcmp(found, expected) != 0) {
		printf("  lines of %s: %s\n", title, found);
		do_check(0, line, "the turns are as expected");
	}
}

static void
queued_read(
	const char *home,
	const char *uuid,
	struct queued *queued)
{
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_change entry;
	char directory[512];
	char path[512];
	uint64_t after;
	unsigned damaged;

	memset(queued, 0, sizeof(*queued));
	account_path(home, "", directory, sizeof(directory));
	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	if (ol_db_open(path, 0U, &db, &damaged) != 0)
		return;
	queue = NULL;
	if (ol_queue_open(db, directory, 0U, NULL, NULL, &queue) == 0) {
		after = 0U;
		memset(&entry, 0, sizeof(entry));
		while (ol_queue_next(queue, NULL, after, &entry) == 0) {
			after = entry.seq;
			if (strcmp(entry.uuid, uuid) == 0) {
				queued->there = 1;
				queued->state = entry.state;
				queued->unsure = entry.unsure;
				queued->seq = entry.seq;
				(void)snprintf(queued->error, sizeof(queued->error), "%s", entry.error);
				(void)snprintf(queued->object, sizeof(queued->object), "%s", entry.object);
			}
			ol_change_clear(&entry);
		}
		ol_queue_close(queue);
	}
	ol_db_close(db);
}

/* 1: the table says the change is done. */
static int
recorded_done(
	const char *home,
	const char *uuid)
{
	struct ol_db *db;
	char path[512];
	char key[64];
	void *value;
	size_t length;
	unsigned damaged;
	int done;

	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	if (ol_db_open(path, 0U, &db, &damaged) != 0)
		return 0;
	(void)snprintf(key, sizeof(key), "u/%s", uuid);
	value = NULL;
	done = 0;
	if (ol_db_get(db, key, &value, &length) == 0)
		done = strstr(value, "done") != NULL;
	free(value);
	ol_db_close(db);
	return done;
}

static int
wait_done(
	const char *home,
	const char *uuid,
	int timeout_ms)
{
	struct queued queued;
	int64_t start;

	start = clock_ms();
	for (;;) {
		if (recorded_done(home, uuid))
			return 1;
		if (clock_ms() - start > timeout_ms) {
			queued_read(home, uuid, &queued);
			printf("  not done: there %d state %u unsure %d word %s\n", queued.there, queued.state, queued.unsure, queued.error);
			return 0;
		}
		sleep_ms(100);
	}
}

static int
wait_blocked(
	const char *home,
	const char *uuid,
	const char *word,
	int timeout_ms)
{
	struct queued queued;
	int64_t start;

	start = clock_ms();
	for (;;) {
		queued_read(home, uuid, &queued);
		if (queued.there && queued.state == OL_CHANGE_BLOCKED && strcmp(queued.error, word) == 0)
			return 1;
		if (clock_ms() - start > timeout_ms) {
			printf("  not blocked %s: there %d state %u word %s\n", word, queued.there, queued.state, queued.error);
			return 0;
		}
		sleep_ms(100);
	}
}

/* The record under a key as the table holds it, and whether it is marked gone. */
static struct ce_item *
item_read(
	const char *home,
	const char *key,
	int *gone)
{
	struct ol_db *db;
	struct ce_item *item;
	char path[512];
	void *value;
	size_t length;
	unsigned damaged;
	int marked;

	if (gone != NULL)
		*gone = 0;
	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	if (ol_db_open(path, 0U, &db, &damaged) != 0)
		return NULL;
	value = NULL;
	length = 0U;
	item = NULL;
	marked = 0;
	if (ol_item_get(db, key, &value, &length, &marked) == 0)
		(void)ce_item_read(value, length, &item);
	free(value);
	ol_db_close(db);
	if (gone != NULL)
		*gone = marked;
	return item;
}

static void
teardown(
	struct ol_watch *watch,
	pid_t accountd,
	pid_t daemon)
{
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* Waits until the daemon is killed at its stop point. */
static void
wait_killed(
	pid_t daemon)
{
	int64_t start;
	int status;

	status = 0;
	start = clock_ms();
	while (waitpid(daemon, &status, WNOHANG) != daemon && clock_ms() - start < 20000)
		sleep_ms(20);
	CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

/* The key of an event of a calendar in the table. */
static void
new_key(
	const char *calendar,
	const char *id,
	char *key,
	size_t room)
{
	char stream[CE_STREAM_ROOM];

	CHECK(ce_stream_of(calendar, stream) == 0);
	(void)snprintf(key, room, "i/%s/%s", stream, id);
}
