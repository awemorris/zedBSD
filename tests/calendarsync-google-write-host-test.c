/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync creating, changing and removing events at Google
 * Calendar.
 *
 * The daemon reads the fake service's events into the account's table; the
 * changes are made from the view Calendar reads, with ce_change_create,
 * ce_change_edit and ce_change_remove, and put into the incoming directory.
 * The cases are creations that end in every way, what may not be sent,
 * each field alone and all of them, somebody else's change before and between
 * the requests, a series moved and cut, removals, the mails the service
 * sends and an event of somebody else's.  The test reads what the service
 * holds and received, and the account's table.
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
	"{\"id\":\"" MAIN_CAL "\",\"summary\":\"Me\",\"primary\":true,\"accessRole\":\"owner\",\"selected\":true,\"timeZone\":\"Asia/Tokyo\"}," \
	"{\"id\":\"" TEAM_CAL "\",\"summary\":\"Team\",\"accessRole\":\"writer\",\"selected\":true,\"timeZone\":\"Asia/Tokyo\"}," \
	"{\"id\":\"" READ_CAL "\",\"summary\":\"Shared\",\"accessRole\":\"reader\",\"selected\":true,\"timeZone\":\"Asia/Tokyo\"}"

#define TOKYO(t)	"{\"dateTime\":\"" t "+09:00\",\"timeZone\":\"Asia/Tokyo\"}"
#define ORGANIZER_ME	"\"organizer\":{\"email\":\"" MAIN_CAL "\",\"self\":true}"
#define GUESTS \
	"[{\"email\":\"" MAIN_CAL "\",\"self\":true,\"organizer\":true,\"responseStatus\":\"accepted\"}," \
	"{\"email\":\"one@example.com\",\"responseStatus\":\"needsAction\"}," \
	"{\"email\":\"two@example.com\",\"responseStatus\":\"needsAction\"}]"

/* One event with things only the service knows. */
#define SINGLE(extra) \
	"{\"id\":\"s1\",\"status\":\"confirmed\",\"summary\":\"Standup\",\"location\":\"Room 1\",\"description\":\"n1\"," \
	"\"start\":" TOKYO("2027-01-14T09:00:00") ",\"end\":" TOKYO("2027-01-14T10:00:00") "," \
	"\"reminders\":{\"useDefault\":false,\"overrides\":[{\"method\":\"popup\",\"minutes\":15},{\"method\":\"email\",\"minutes\":30}]}," \
	"\"colorId\":\"5\",\"attachments\":[{\"fileUrl\":\"https://example.com/a\",\"title\":\"a\"}]," \
	"\"extendedProperties\":{\"private\":{\"k\":\"v\"}}," ORGANIZER_ME extra "}"

/* A weekly series on Tuesdays, four times from the 12th. */
#define SERIES(lines, extra) \
	"{\"id\":\"w1\",\"status\":\"confirmed\",\"summary\":\"Weekly\",\"location\":\"Hall\"," \
	"\"start\":" TOKYO("2027-01-12T10:00:00") ",\"end\":" TOKYO("2027-01-12T11:00:00") "," \
	"\"recurrence\":[" lines "\"RRULE:FREQ=WEEKLY;BYDAY=TU;COUNT=4\"],\"colorId\":\"3\"," ORGANIZER_ME extra "}"

/* The turn of the 26th, removed. */
#define GONE_26 \
	"{\"id\":\"w1_20270126T010000Z\",\"status\":\"cancelled\",\"recurringEventId\":\"w1\"," \
	"\"originalStartTime\":" TOKYO("2027-01-26T10:00:00") "}"

#define DAY_EVENT \
	"{\"id\":\"d1\",\"status\":\"confirmed\",\"summary\":\"Holiday\",\"start\":{\"date\":\"2027-01-18\"}," \
	"\"end\":{\"date\":\"2027-01-19\"}," ORGANIZER_ME "}"

#define TEAM_EVENT \
	"{\"id\":\"t1\",\"status\":\"confirmed\",\"summary\":\"Sprint\"," \
	"\"start\":" TOKYO("2027-01-15T09:00:00") ",\"end\":" TOKYO("2027-01-15T10:00:00") "," ORGANIZER_ME "}"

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
	const char *place;
	const char *notes;
	const char *start;
	const char *end;
	const char *rule;	/* "" takes the rule away */
	int alarm;		/* minutes; -1000: unchanged */
	int remove;
	unsigned reach;
	const char *name;	/* of the turn, for this and later */
	int tell;
	const char *meanwhile;	/* a change of the service made before it is sent */
};

/* The changes one operation made. */
struct sent {
	char uuid[2][37];
	size_t count;
	char key[OL_DB_KEY_MAX + 1U];
};

/* A new event of the user. */
struct made {
	const char *calendar;
	const char *title;
	const char *start;
	const char *end;
	const char *zone;	/* NULL: Asia/Tokyo; "": floating */
	const char *rule;	/* NULL: once */
	const char *gone[3];	/* removed days of the series */
	const char *dates[2];	/* added days */
	const char *of;		/* the key of the event it was copied from */
	int alarm;		/* -1000: none told */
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
static void load(const char *events, const char *team, const char *options);
static void plan(const char *rules);
static struct mj_value *data_read(void);
static struct mj_value *data_event(struct mj_value *data, const char *calendar, const char *id);
static const char *event_text(const char *id, const char *key);
static int event_has(const char *id, const char *key);
static int reminder_minutes(const char *id, const char *method);
static unsigned write_count(const char *op, int status);
static unsigned mail_count(void);
static struct mj_value *last_body(const char *op);
static int body_keys(struct mj_value *body, const char *keys);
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
static void op_init(struct op *op, const char *on);
static void submit(const char *home, struct ol_watch *watch, const struct op *op, struct sent *sent);
static void made_init(struct made *made, const char *title);
static void create(const char *home, struct ol_watch *watch, const struct made *made, struct sent *sent);
static void new_id(const char *uuid, char *id, size_t room);
static void new_key(const char *calendar, const char *id, char *key, size_t room);
static void key_of(const char *home, const char *title, char *key, size_t room);
static void queued_read(const char *home, const char *uuid, struct queued *queued);
static int recorded_done(const char *home, const char *uuid);
static int wait_done(const char *home, const char *uuid, int timeout_ms);
static int wait_blocked(const char *home, const char *uuid, const char *word, int timeout_ms);
static struct ce_item *item_read(const char *home, const char *key, int *gone);
static void setup(char *home, size_t room, const char *events, const char *options, const char *stop, struct ol_watch **watch, pid_t *accountd, pid_t *daemon);
static void teardown(struct ol_watch *watch, pid_t accountd, pid_t daemon);
static void wait_killed(pid_t daemon);
static void test_create(void);
static void test_create_retries(void);
static void test_create_removed(void);
static void test_create_refused(void);
static void test_fields(void);
static void test_elsewhere(void);
static void test_retries(void);
static void test_series(void);
static void test_later(void);
static void test_delete(void);
static void test_mails(void);
static void test_invited(void);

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

	/* A floating time is read by the system's zone, which the daemon shares. */
	(void)setenv("TZ", "Asia/Tokyo", 1);

	test_create();
	test_create_retries();
	test_create_removed();
	test_create_refused();
	test_fields();
	test_elsewhere();
	test_retries();
	test_series();
	test_later();
	test_delete();
	test_mails();
	test_invited();

	if (failures != 0) {
		printf("calendarsync-google-write-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-google-write-test: PASS\n");
	return 0;
}

/* Gives the fake service the calendars and events, and clears its plan. */
static void
load(
	const char *events,
	const char *team,
	const char *options)
{
	size_t room;
	char *body;

	room = strlen(CALENDARS) + strlen(events) + strlen(team) + strlen(options) + 256U;
	body = malloc(room);
	(void)snprintf(body, room,
		       "{\"op\":\"load\",\"data\":{\"etags\":true,\"calendars\":[%s],\"events\":{\"" MAIN_CAL "\":[%s],\"" TEAM_CAL "\":[%s]}%s}}",
		       CALENDARS, events, team, options);
	ctrl_post("/change", body);
	free(body);
	plan("");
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

/* A text member of an event of the main calendar; "" when there is none. */
static const char *
event_text(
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

/* Whether an event of the main calendar has a member. */
static int
event_has(
	const char *id,
	const char *key)
{
	struct mj_value *data;
	int has;

	data = data_read();
	has = mj_get(data_event(data, MAIN_CAL, id), key) != NULL;
	mj_free(data);
	return has;
}

/* The minutes of the last reminder of a method of an event; -1: none. */
static int
reminder_minutes(
	const char *id,
	const char *method)
{
	struct mj_value *data;
	struct mj_value *rows;
	struct mj_value *row;
	const char *found;
	int64_t minutes;
	int answer;

	data = data_read();
	rows = ol_json_array(ol_json_object(data_event(data, MAIN_CAL, id), "reminders"), "overrides");
	answer = -1;
	for (row = rows != NULL ? rows->child : NULL; row != NULL; row = row->next) {
		found = ol_json_text(row, "method");
		minutes = -1;
		(void)ol_json_integer(row, "minutes", &minutes);
		if (found != NULL && strcmp(found, method) == 0)
			answer = (int)minutes;
	}
	mj_free(data);
	return answer;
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

/* Whether a body holds exactly the members named, "a,b,c". */
static int
body_keys(
	struct mj_value *body,
	const char *keys)
{
	struct mj_value *entry;
	char list[256];
	char name[64];
	size_t count;
	size_t wanted;
	const char *at;

	if (body == NULL)
		return 0;
	(void)snprintf(list, sizeof(list), ",%s,", keys);
	wanted = 1U;
	for (at = keys; *at != '\0'; at++) {
		if (*at == ',')
			wanted++;
	}
	count = 0U;
	for (entry = body->child; entry != NULL; entry = entry->next) {
		(void)snprintf(name, sizeof(name), ",%s,", entry->key);
		if (strstr(list, name) == NULL) {
			printf("  unexpected member %s\n", entry->key);
			return 0;
		}
		count++;
	}
	return count == wanted;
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

/* The default values of a new event: an hour in Tokyo on the 20th. */
static void
made_init(
	struct made *made,
	const char *title)
{
	memset(made, 0, sizeof(*made));
	made->calendar = MAIN_CAL;
	made->title = title;
	made->start = "20270120T150000";
	made->end = "20270120T160000";
	made->alarm = -1000;
}

/* Makes the creation of a new event and puts it into the account's directory. */
static void
create(
	const char *home,
	struct ol_watch *watch,
	const struct made *made,
	struct sent *sent)
{
	struct ce_event event;
	struct ce_changes changes;
	struct mj_value *value;
	struct mj_value *list;
	struct mj_value *entry;
	struct mj_value *of;
	char stream[CE_STREAM_ROOM];
	char directory[512];
	const char *const *names;
	size_t count;
	size_t which;
	size_t at;
	int all_day;

	memset(sent, 0, sizeof(*sent));
	CHECK(ce_stream_of(made->calendar, stream) == 0);
	memset(&event, 0, sizeof(event));
	event.title = (char *)made->title;
	event.place = (char *)"Desk";
	event.notes = (char *)"memo";
	when_make(made->start, &event.start);
	when_make(made->end, &event.end);
	all_day = event.start.all_day;
	if (made->zone != NULL && !all_day) {
		memset(event.start.zone_name, 0, sizeof(event.start.zone_name));
		memset(event.end.zone_name, 0, sizeof(event.end.zone_name));
		(void)snprintf(event.start.zone_name, sizeof(event.start.zone_name), "%s", made->zone);
		(void)snprintf(event.end.zone_name, sizeof(event.end.zone_name), "%s", made->zone);
		event.start.zone = NULL;
		event.end.zone = NULL;
		event.start.instant = ce_zone_instant(ce_zone_system(), &event.start.clock, NULL);
		event.end.instant = ce_zone_instant(ce_zone_system(), &event.end.clock, NULL);
	}
	if (made->alarm != -1000) {
		event.alarms[0] = made->alarm;
		event.alarm_count = 1U;
	}
	CHECK(ce_change_create(stream, &event, made->rule, NULL, &changes) == 0);
	if (changes.count != 1U) {
		CHECK(!"one change creates");
		return;
	}

	/* The days a parted series carries, and the event it was copied from. */
	value = mj_get(changes.change[0].patch, "event");
	for (which = 0U; which < 2U; which++) {
		names = which == 0U ? made->gone : made->dates;
		count = which == 0U ? 3U : 2U;
		if (names[0] == NULL)
			continue;
		list = mj_new(MJ_ARRAY);
		for (at = 0; at < count && names[at] != NULL; at++) {
			entry = mj_new(MJ_STRING);
			entry->text = strdup(names[at]);
			mj_append(list, entry);
		}
		CHECK(mj_attach(value, which == 0U ? "gone" : "dates", list) == 0);
	}
	if (made->of != NULL) {
		of = mj_new(MJ_OBJECT);
		CHECK(ol_json_set_text(of, "key", made->of) == 0);
		CHECK(mj_attach(changes.change[0].patch, "of", of) == 0);
	}
	account_path(home, "", directory, sizeof(directory));
	CHECK(ol_incoming_put(directory, &changes.change[0], -1, sent->uuid[0]) == 0);
	sent->count = 1U;
	ce_changes_clear(&changes);
	CHECK(ol_watch_send(watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
}

/* The id the service gets for a new event: "kl" and the uuid's hex digits. */
static void
new_id(
	const char *uuid,
	char *id,
	size_t room)
{
	size_t used;
	const char *at;

	(void)snprintf(id, room, "kl");
	used = strlen(id);
	for (at = uuid; *at != '\0' && used + 1U < room; at++) {
		if (*at == '-')
			continue;
		id[used] = *at;
		used++;
	}
	id[used] = '\0';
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

/* The key of the event of a title as the view shows it. */
static void
key_of(
	const char *home,
	const char *title,
	char *key,
	size_t room)
{
	struct ca_view *view;
	size_t at;
	size_t event;

	key[0] = '\0';
	view = view_read(home);
	CHECK(view != NULL);
	if (view == NULL)
		return;
	for (at = 0; at < view->count; at++) {
		for (event = 0; event < view->calendars[at].count; event++) {
			if (view->calendars[at].events[event].group->master->title != NULL &&
			    strcmp(view->calendars[at].events[event].group->master->title, title) == 0)
				(void)snprintf(key, room, "%s", view->calendars[at].events[event].key);
		}
	}
	ca_view_free(view);
	CHECK(key[0] != '\0');
}

/* A new home, the service's data, the daemon and its first round. */
static void
setup(
	char *home,
	size_t room,
	const char *events,
	const char *options,
	const char *stop,
	struct ol_watch **watch,
	pid_t *accountd,
	pid_t *daemon)
{
	home_new(home, room);
	load(events, TEAM_EVENT, options);
	*accountd = start_accountd(home);
	*daemon = start_daemon(home, stop);
	*watch = watch_open(home);
	CHECK(wait_account(*watch, "idle", 20000));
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

/* One-shot, series, all-day and floating events are made once each. */
static void
test_create(void)
{
	char home[256];
	char id[40];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct mj_value *body;
	struct mj_value *lines;
	struct ce_item *item;
	struct made made;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_create\n");
	setup(home, sizeof(home), "", "", NULL, &watch, &accountd, &daemon);
	for (at = 0; at < 4U; at++) {
		made_init(&made, at == 0U ? "Once" : at == 1U ? "Series" : at == 2U ? "Wholeday" : "Float");
		if (at == 0U)
			made.alarm = 10;
		if (at == 1U) {
			made.start = "20270120T110000";
			made.end = "20270120T120000";
			made.rule = "FREQ=WEEKLY;BYDAY=WE;COUNT=3";
		}
		if (at == 2U) {
			made.start = "20270121";
			made.end = "20270122";
		}
		if (at == 3U) {
			made.zone = "";
			made.rule = "FREQ=DAILY;UNTIL=20270122T150000";
		}
		create(home, watch, &made, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		new_id(sent.uuid[0], id, sizeof(id));
		new_key(MAIN_CAL, id, key, sizeof(key));
		CHECK(write_count("insert", 200) == at + 1U);
		CHECK(write_count("insert", 0) == at + 1U);
		CHECK(strcmp(event_text(id, "summary"), made.title) == 0);
		item = item_read(home, key, NULL);
		CHECK(item != NULL && strcmp(item->event->title, made.title) == 0);
		ce_item_free(item);
	}

	/* A floating series goes as UTC's: 15:00 in Tokyo is 06:00, the end too. */
	body = last_body("insert");
	CHECK(body != NULL);
	CHECK(strcmp(ol_json_text(mj_get(body, "start"), "dateTime") != NULL ? ol_json_text(mj_get(body, "start"), "dateTime") : "", "2027-01-20T06:00:00+00:00") == 0);
	CHECK(strcmp(ol_json_text(mj_get(body, "start"), "timeZone") != NULL ? ol_json_text(mj_get(body, "start"), "timeZone") : "", "UTC") == 0);
	lines = mj_get(body, "recurrence");
	CHECK(lines != NULL && lines->child != NULL && strcmp(lines->child->text, "RRULE:FREQ=DAILY;UNTIL=20270122T060000Z") == 0);
	mj_free(body);
	lines_check(home, watch, "Once", "01-20T06:00;", __LINE__);
	lines_check(home, watch, "Series", "01-20T02:00;01-27T02:00;02-03T02:00;", __LINE__);
	lines_check(home, watch, "Wholeday", "01-21T00:00;", __LINE__);
	lines_check(home, watch, "Float", "01-20T06:00;01-21T06:00;01-22T06:00;", __LINE__);
	CHECK(write_count("patch", 0) == 0U && write_count("delete", 0) == 0U);
	CHECK(mail_count() == 0U);
	check_writes();
	teardown(watch, accountd, daemon);
}

/* A creation cut, refused for a while or killed at each step makes one event. */
static void
test_create_retries(void)
{
	static const char *const rules[] = {
		"{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_after\":true}}",
		"{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_before\":true}}",
		"{\"when\":{\"method\":\"POST\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"backendError\",\"error_shape\":\"google\"}}",
		"{\"when\":{\"method\":\"POST\"},\"do\":{\"status\":429,\"retry_after\":1,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\"}}",
		NULL,
		NULL,
		NULL
	};
	static const char *const stops[] = {
		NULL, NULL, NULL, NULL,
		"run_after_sending_commit", "run_after_send", "run_before_result_commit"
	};
	char home[256];
	char id[40];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct ce_item *item;
	struct made made;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_create_retries\n");
	for (at = 0; at < sizeof(stops) / sizeof(stops[0]); at++) {
		setup(home, sizeof(home), "", "", stops[at], &watch, &accountd, &daemon);
		made_init(&made, "Once");
		plan(rules[at] != NULL ? rules[at] : "");
		create(home, watch, &made, &sent);
		if (stops[at] != NULL) {
			wait_killed(daemon);
			daemon = start_daemon(home, NULL);
		}
		CHECK(wait_done(home, sent.uuid[0], 30000));
		new_id(sent.uuid[0], id, sizeof(id));
		new_key(MAIN_CAL, id, key, sizeof(key));
		CHECK(write_count("insert", 200) == 1U);
		CHECK(write_count("insert", 0) == 1U + write_count("insert", 409));
		CHECK(strcmp(event_text(id, "summary"), "Once") == 0);
		item = item_read(home, key, NULL);
		CHECK(item != NULL);
		ce_item_free(item);
		lines_check(home, watch, "Once", "01-20T06:00;", __LINE__);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/* An event removed at the service before the creation is sent again stays removed. */
static void
test_create_removed(void)
{
	char home[256];
	char id[40];
	struct ol_watch *watch;
	struct made made;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int64_t start;

	printf("== test_create_removed\n");
	setup(home, sizeof(home), "", "", NULL, &watch, &accountd, &daemon);
	made_init(&made, "Once");
	plan("{\"when\":{\"method\":\"POST\",\"from\":1},\"do\":{\"cut_after\":true}},"
	     "{\"when\":{\"method\":\"POST\",\"from\":2,\"count\":null},\"do\":{\"delay_ms\":2000}}");
	create(home, watch, &made, &sent);
	new_id(sent.uuid[0], id, sizeof(id));
	start = clock_ms();
	while (write_count("insert", 200) == 0U && clock_ms() - start < 20000)
		sleep_ms(20);
	change("{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"%s\"}", id);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	CHECK(write_count("insert", 200) == 1U);
	CHECK(write_count("insert", 0) <= 2U);
	CHECK(strcmp(event_text(id, "status"), "cancelled") == 0);
	lines_check(home, watch, "Once", "", __LINE__);
	check_writes();
	teardown(watch, accountd, daemon);
}

/*
 * A series with removed and added days is made in one request; what may not
 * be sent is refused before any request.
 */
static void
test_create_refused(void)
{
	char home[256];
	char id[40];
	char key[OL_DB_KEY_MAX + 1U];
	char people[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct queued queued;
	struct made made;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	static const struct {
		const char *calendar;
		const char *zone;
		int alarm;
		int of;
		const char *word;
	} cases[] = {
		{ MAIN_CAL, NULL, -1000, 1, "refused" },
		{ MAIN_CAL, "Mars/Olympus", -1000, 0, "refused" },
		{ MAIN_CAL, NULL, -5, 0, "refused" },
		{ "nobody@example.com", NULL, -1000, 0, "gone" },
		{ READ_CAL, NULL, -1000, 0, "read_only" }
	};
	size_t at;

	printf("== test_create_refused\n");

	/* The series with its days: one request, and nothing queued after. */
	setup(home, sizeof(home), SINGLE(",\"attendees\":" GUESTS), "", NULL, &watch, &accountd, &daemon);
	made_init(&made, "Series");
	made.start = "20270120T110000";
	made.end = "20270120T120000";
	made.rule = "FREQ=WEEKLY;BYDAY=WE;COUNT=4";
	made.gone[0] = "20270127T110000";
	made.gone[1] = "20270210T110000";
	made.dates[0] = "20270122T110000";
	create(home, watch, &made, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	new_id(sent.uuid[0], id, sizeof(id));
	new_key(MAIN_CAL, id, key, sizeof(key));
	sleep_ms(1500);
	CHECK(write_count("insert", 0) == 1U && write_count("patch", 0) == 0U && write_count("delete", 0) == 0U);
	lines_check(home, watch, "Series", "01-20T02:00;01-22T02:00;02-03T02:00;", __LINE__);
	queued_read(home, sent.uuid[0], &queued);
	CHECK(queued.there == 0);

	/* What may not be sent is refused before any request. */
	key_of(home, "Standup", people, sizeof(people));
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		made_init(&made, "Refused");
		made.calendar = cases[at].calendar;
		made.zone = cases[at].zone;
		made.alarm = cases[at].alarm;
		made.of = cases[at].of != 0 ? people : NULL;
		create(home, watch, &made, &sent);
		CHECK(wait_blocked(home, sent.uuid[0], cases[at].word, 20000));
	}
	CHECK(write_count("insert", 0) == 1U);
	teardown(watch, accountd, daemon);
}

/* Each field alone and all of them: only the changed ones go. */
static void
test_fields(void)
{
	static const struct {
		const char *on;
		const char *title;
		const char *place;
		const char *notes;
		const char *start;
		const char *end;
		int alarm;
		const char *rule;
		const char *keys;	/* of the body */
		const char *id;
		const char *line;	/* the turns after, NULL: not looked at */
	} cases[] = {
		{ "Standup", "Sync", NULL, NULL, NULL, NULL, -1000, NULL, "summary", "s1", NULL },
		{ "Sync", NULL, "Room 2", NULL, NULL, NULL, -1000, NULL, "location", "s1", NULL },
		{ "Sync", NULL, NULL, "n2", NULL, NULL, -1000, NULL, "description", "s1", NULL },
		{ "Sync", NULL, NULL, NULL, "20270114T130000", "20270114T140000", -1000, NULL, "start,end", "s1", "01-14T04:00;" },
		{ "Sync", NULL, NULL, NULL, NULL, NULL, 5, NULL, "reminders", "s1", NULL },
		{ "Sync", "All", "Room 3", "n3", "20270115T090000", "20270115T100000", 20, NULL, "summary,location,description,start,end,reminders", "s1", "01-15T00:00;" },
		{ "Weekly", "Meet", NULL, NULL, NULL, NULL, -1000, NULL, "summary", "w1", "01-12T01:00;01-19T01:00;01-26T01:00;02-02T01:00;" },
		{ "Meet", NULL, "Attic", "w2", NULL, NULL, 25, NULL, "location,description,reminders", "w1", NULL },
		{ "Holiday", "Rest", "Home", "d", NULL, NULL, 30, NULL, "summary,location,description,reminders", "d1", NULL },
		{ "Rest", NULL, NULL, NULL, "20270120", "20270121", -1000, NULL, "start,end", "d1", "01-20T00:00;" }
	};
	char home[256];
	struct ol_watch *watch;
	struct mj_value *body;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_fields\n");
	setup(home, sizeof(home), SINGLE("") "," SERIES("", "") "," DAY_EVENT, "", NULL, &watch, &accountd, &daemon);
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		op_init(&op, cases[at].on);
		op.title = cases[at].title;
		op.place = cases[at].place;
		op.notes = cases[at].notes;
		op.start = cases[at].start;
		op.end = cases[at].end;
		op.alarm = cases[at].alarm;
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		body = last_body("patch");
		CHECK(body_keys(body, cases[at].keys));
		mj_free(body);
		CHECK(write_count("patch", 200) == at + 1U);
		if (cases[at].title != NULL)
			CHECK(strcmp(event_text(cases[at].id, "summary"), cases[at].title) == 0);
		if (cases[at].line != NULL)
			lines_check(home, watch, cases[at].title != NULL ? cases[at].title : cases[at].on, cases[at].line, __LINE__);
	}
	CHECK(event_has("s1", "attachments") && event_has("s1", "colorId") && event_has("s1", "extendedProperties"));
	CHECK(event_has("w1", "colorId"));

	/* The reminder by mail stays beside the pop-ups. */
	CHECK(reminder_minutes("s1", "email") == 30);
	CHECK(reminder_minutes("s1", "popup") == 20);

	/* A series is given one, and loses it again. */
	op_init(&op, "All");
	op.rule = "FREQ=WEEKLY;COUNT=2";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(event_has("s1", "recurrence"));
	lines_check(home, watch, "All", "01-15T00:00;01-22T00:00;", __LINE__);
	op_init(&op, "All");
	op.rule = "";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(!event_has("s1", "recurrence"));
	lines_check(home, watch, "All", "01-15T00:00;", __LINE__);
	CHECK(mail_count() == 0U);
	check_writes();
	teardown(watch, accountd, daemon);
}

/* Somebody else's change before the sending, and between the reading and it. */
static void
test_elsewhere(void)
{
	char home[256];
	struct ol_watch *watch;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_elsewhere\n");
	setup(home, sizeof(home), SINGLE(""), "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Standup");
	op.title = "Sync";
	op.meanwhile = "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"location\":\"Room 2\"}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(strcmp(event_text("s1", "summary"), "Sync") == 0);
	CHECK(strcmp(event_text("s1", "location"), "Room 2") == 0);
	item = item_read(home, sent.key, NULL);
	CHECK(item != NULL && strcmp(item->event->place, "Room 2") == 0 && strcmp(item->event->title, "Sync") == 0);
	ce_item_free(item);

	/* The same value elsewhere: nothing to send. */
	op_init(&op, "Sync");
	op.title = "Daily";
	op.meanwhile = "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"summary\":\"Daily\"}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(write_count("patch", 0) == 1U);

	/* Another value of the same field: the user is asked. */
	op_init(&op, "Daily");
	op.title = "Mine";
	op.meanwhile = "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"summary\":\"Theirs\"}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "conflict", 20000));
	CHECK(write_count("patch", 0) == 1U);
	CHECK(strcmp(event_text("s1", "summary"), "Theirs") == 0);
	teardown(watch, accountd, daemon);

	/* Changed between the reading and the sending: sent again on the new one. */
	setup(home, sizeof(home), SINGLE(""), "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Standup");
	op.title = "Sync";
	op.meanwhile = "{\"op\":\"set\",\"key\":\"after_get\",\"value\":[{\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"location\":\"Room 2\"}}]}";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(write_count("patch", 412) == 1U && write_count("patch", 200) == 1U);
	CHECK(strcmp(event_text("s1", "summary"), "Sync") == 0);
	CHECK(strcmp(event_text("s1", "location"), "Room 2") == 0);
	teardown(watch, accountd, daemon);

	/* Changed after every reading: the sending stops after a few tries. */
	setup(home, sizeof(home), SINGLE(""), "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Standup");
	op.title = "Sync";
	{
		static char steps[8192];
		size_t used;
		int step;

		used = (size_t)snprintf(steps, sizeof(steps), "{\"op\":\"set\",\"key\":\"after_get\",\"value\":[");
		for (step = 0; step < 40; step++)
			used += (size_t)snprintf(steps + used, sizeof(steps) - used,
						 "%s{\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"location\":\"Room %d\"}}",
						 step != 0 ? "," : "", step + 10);
		(void)snprintf(steps + used, sizeof(steps) - used, "]}");
		op.meanwhile = steps;
		submit(home, watch, &op, &sent);
	}
	CHECK(wait_blocked(home, sent.uuid[0], "conflict", 40000));
	CHECK(write_count("patch", 412) == 5U);
	CHECK(write_count("patch", 200) == 0U);
	check_writes();
	teardown(watch, accountd, daemon);
}

/* Each request cut or refused for a while, and the daemon killed at each step. */
static void
test_retries(void)
{
	static const struct {
		int remove;
		const char *rule;
		const char *stop;
	} cases[] = {
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"cut_after\":true}}", NULL },
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"cut_before\":true}}", NULL },
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"backendError\",\"error_shape\":\"google\"}}", NULL },
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"status\":429,\"retry_after\":1,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\"}}", NULL },
		{ 0, "{\"when\":{\"method\":\"GET\",\"path\":\"/events/s1$\"},\"do\":{\"cut_before\":true}}", NULL },
		{ 0, "{\"when\":{\"method\":\"GET\",\"path\":\"/events/s1$\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"backendError\",\"error_shape\":\"google\"}}", NULL },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"cut_after\":true}}", NULL },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"cut_before\":true}}", NULL },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"backendError\",\"error_shape\":\"google\"}}", NULL },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"status\":429,\"retry_after\":1,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\"}}", NULL },
		{ 0, "", "run_after_sending_commit" },
		{ 0, "", "run_after_send" },
		{ 0, "", "run_before_result_commit" },
		{ 1, "", "run_after_sending_commit" },
		{ 1, "", "run_after_send" },
		{ 1, "", "run_before_result_commit" }
	};
	char home[256];
	struct ol_watch *watch;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_retries\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), SINGLE(""), "", cases[at].stop, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.title = cases[at].remove != 0 ? NULL : "Sync";
		op.remove = cases[at].remove;
		plan(cases[at].rule);
		submit(home, watch, &op, &sent);
		if (cases[at].stop != NULL) {
			wait_killed(daemon);
			daemon = start_daemon(home, NULL);
		}
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(write_count(cases[at].remove != 0 ? "delete" : "patch", cases[at].remove != 0 ? 204 : 200) == 1U);
		if (cases[at].remove != 0)
			CHECK(strcmp(event_text("s1", "status"), "cancelled") == 0);
		else
			CHECK(strcmp(event_text("s1", "summary"), "Sync") == 0);
		item = item_read(home, sent.key, NULL);
		CHECK((item == NULL) == (cases[at].remove != 0));
		ce_item_free(item);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/*
 * A series with removed and added days moved by a day and an hour keeps them
 * removed and added, whether or not the service keeps its removed turns.
 */
static void
test_series(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_series\n");
	for (at = 0; at < 2U; at++) {
		setup(home, sizeof(home),
		      SERIES("\"EXDATE;TZID=Asia/Tokyo:20270119T100000\",\"RDATE;TZID=Asia/Tokyo:20270121T100000\",", "") "," GONE_26,
		      at == 0U ? "" : ",\"move_keeps_gone\":true", NULL, &watch, &accountd, &daemon);
		lines_check(home, watch, "Weekly", "01-12T01:00;01-21T01:00;02-02T01:00;", __LINE__);
		op_init(&op, "Weekly");
		op.start = "20270113T110000";
		op.end = "20270113T120000";
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		lines_check(home, watch, "Weekly", "01-13T02:00;01-22T02:00;02-03T02:00;", __LINE__);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/* "This and later" makes the new series first and then cuts the old one. */
static void
test_later(void)
{
	static const char *const stops[] = { NULL, "run_after_result_commit", "run_after_send" };
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_later\n");
	for (at = 0; at < 3U; at++) {
		setup(home, sizeof(home), SERIES("\"RDATE;TZID=Asia/Tokyo:20270128T100000\",", ""), "", stops[at], &watch, &accountd, &daemon);
		op_init(&op, "Weekly");
		op.title = "Later";
		op.reach = CE_REACH_LATER;
		op.name = "20270119T100000";
		submit(home, watch, &op, &sent);
		CHECK(sent.count == 2U);
		if (stops[at] != NULL) {
			wait_killed(daemon);
			daemon = start_daemon(home, NULL);
		}
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(wait_done(home, sent.uuid[1], 30000));
		CHECK(write_count("insert", 200) == 1U && write_count("patch", 200) == 1U);
		lines_check(home, watch, "Weekly", "01-12T01:00;", __LINE__);
		lines_check(home, watch, "Later", "01-19T01:00;01-26T01:00;01-28T01:00;02-02T01:00;", __LINE__);
		CHECK(mail_count() == 0U);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/* Removals: there, gone, another title or start, only the place changed. */
static void
test_delete(void)
{
	static const struct {
		const char *meanwhile;
		const char *rules;
		unsigned removed;	/* deletes that took */
		unsigned requests;
		const char *word;	/* NULL: done */
	} cases[] = {
		{ NULL, "", 1U, 1U, NULL },
		{ "{\"op\":\"event_remove\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\"}", "", 0U, 0U, NULL },
		{ "{\"op\":\"event_erase\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\"}", "", 0U, 0U, NULL },
		{ "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"summary\":\"Other thing\"}}", "", 0U, 0U, "conflict" },
		{ "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"start\":{\"dateTime\":\"2027-01-14T11:00:00+09:00\"},\"end\":{\"dateTime\":\"2027-01-14T12:00:00+09:00\"}}}", "", 0U, 0U, "conflict" },
		{ "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"location\":\"Room 9\"}}", "", 1U, 1U, NULL },
		{ "{\"op\":\"set\",\"key\":\"after_get\",\"value\":[{\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"location\":\"Room 9\"}}]}", "", 1U, 2U, NULL },
		{ NULL, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"cut_after\":true}}", 1U, 1U, NULL }
	};
	char home[256];
	struct ol_watch *watch;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_delete\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), SINGLE(""), "", NULL, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.remove = 1;
		op.meanwhile = cases[at].meanwhile;
		plan(cases[at].rules);
		submit(home, watch, &op, &sent);
		if (cases[at].word == NULL) {
			CHECK(wait_done(home, sent.uuid[0], 20000));
			item = item_read(home, sent.key, NULL);
			CHECK(item == NULL);
			ce_item_free(item);
		} else {
			CHECK(wait_blocked(home, sent.uuid[0], cases[at].word, 20000));
		}
		CHECK(write_count("delete", 204) == cases[at].removed);
		CHECK(write_count("delete", 0) == cases[at].requests);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/* Whom the service mails: the others only when the user said so. */
static void
test_mails(void)
{
	static const struct {
		const char *extra;	/* of the event */
		const char *meanwhile;
		int remove;
		int alarm;
		int tell;
		unsigned mails;
	} cases[] = {
		{ ",\"attendees\":" GUESTS, NULL, 0, -1000, 1, 2U },
		{ ",\"attendees\":" GUESTS, NULL, 1, -1000, 1, 2U },
		{ ",\"attendees\":" GUESTS, NULL, 0, -1000, 0, 0U },
		{ ",\"attendees\":" GUESTS, NULL, 1, -1000, 0, 0U },
		{ "", "{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"attendees\":" GUESTS "}}", 0, -1000, 0, 0U },
		{ ",\"attendees\":" GUESTS, NULL, 0, 5, 1, 0U }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	char events[2048];
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_mails\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		(void)snprintf(events, sizeof(events), SINGLE("%s"), cases[at].extra);
		setup(home, sizeof(home), events, "", NULL, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.remove = cases[at].remove;
		op.title = cases[at].remove != 0 || cases[at].alarm != -1000 ? NULL : "Sync";
		op.alarm = cases[at].alarm;
		op.tell = cases[at].tell;
		op.meanwhile = cases[at].meanwhile;
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK(write_count(cases[at].remove != 0 ? "delete" : "patch", 0) == 1U);
		CHECK(mail_count() == cases[at].mails);
		check_writes();
		teardown(watch, accountd, daemon);
	}
}

/*
 * An event somebody else runs by the time it is sent is refused and the rest
 * goes on; one whose guests may change it is changed.
 */
static void
test_invited(void)
{
	static const char *const taken[] = {
		"{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"organizer\":{\"email\":\"other@example.com\",\"self\":false}}}",
		"{\"op\":\"event_patch\",\"calendar\":\"" MAIN_CAL "\",\"id\":\"s1\",\"patch\":{\"organizer\":{\"email\":\"other@example.com\",\"self\":false},\"guestsCanModify\":true}}"
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	struct sent other;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_invited\n");
	for (at = 0; at < 2U; at++) {
		setup(home, sizeof(home), SINGLE("") "," DAY_EVENT, "", NULL, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.title = "Sync";
		op.meanwhile = taken[at];
		submit(home, watch, &op, &sent);
		op_init(&op, "Sprint");
		op.title = "Plan";
		submit(home, watch, &op, &other);
		if (at == 0U)
			CHECK(wait_blocked(home, sent.uuid[0], "read_only", 20000));
		else
			CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK(wait_done(home, other.uuid[0], 20000));
		CHECK(write_count("patch", 403) == (at == 0U ? 1U : 0U));
		CHECK(strcmp(event_text("s1", "summary"), at == 0U ? "Standup" : "Sync") == 0);
		check_writes();
		teardown(watch, accountd, daemon);
	}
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


static void
op_init(
	struct op *op,
	const char *on)
{
	memset(op, 0, sizeof(*op));
	op->on = on;
	op->alarm = -1000;
	op->reach = CE_REACH_ALL;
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
	if (op->place != NULL)
		wanted.place = (char *)op->place;
	if (op->notes != NULL)
		wanted.notes = (char *)op->notes;
	if (op->start != NULL) {
		when_make(op->start, &wanted.start);
		when_make(op->end, &wanted.end);
	}
	if (op->alarm != -1000) {
		wanted.alarms[0] = op->alarm;
		wanted.alarm_count = 1U;
		wanted.marks &= ~(CE_ALARM_DEFAULT | CE_ALARM_NONE);
	}
	memset(&edit, 0, sizeof(edit));
	edit.event = &wanted;
	edit.rule = op->rule;
	if (op->title != NULL)
		edit.fields |= CE_F_TITLE;
	if (op->place != NULL)
		edit.fields |= CE_F_PLACE;
	if (op->notes != NULL)
		edit.fields |= CE_F_NOTES;
	if (op->start != NULL)
		edit.fields |= CE_F_WHEN;
	if (op->alarm != -1000)
		edit.fields |= CE_F_ALARMS;
	if (op->rule != NULL)
		edit.fields |= CE_F_RULE;
	if (op->remove != 0)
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
	CHECK(ol_watch_send(watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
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
