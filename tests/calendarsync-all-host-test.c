/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The whole road of Microsoft's and Google's calendars on the host: Calendar's
 * changes go into the account's directory as the application puts them,
 * calendarsync sends them to a fake service and reads the answers back.  The
 * service is named by the last argument; the answers, a declined invitation
 * and the thousand changes are Microsoft's (Google's answers are in
 * tests/calendarsync-google-turn-host-test.c).
 *
 * - The three answers to an invitation, to an event and to one turn.
 * - An answer whose end is not known is sent twice at most.
 * - A declined invitation, taken away by the service or not.
 * - Many operations made while the account is not reached, then sent.
 * - The same with the daemon killed again and again.
 * - The same with a service that fails every third request.
 * - The same beside changes made elsewhere; only those asked for are mailed.
 * - A thousand changes.
 * - A table of a build that only looked at the calendars, then this one, then
 *   that one again with changes waiting.
 *
 * Run by tests/calendarsync-all-host-test.sh.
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
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ID_A		"11111111111111111111111111111111"
#define LINE_A		ID_A "\t1\t2\t0\tuser@example.com\tUser\ttoken-a\t3600\n"
#define LINE_GOOGLE	ID_A "\t3\t2\t0\tuser@example.com\tUser\ttoken-g\t3600\n"

/* The day the daemon is told it is: 2027-01-10. */
#define NOW_JAN		1799539200LL

/* All the days of the window, and those whose events are compared. */
#define WIDE_FROM	1735689600LL		/* 2025-01-01 */
#define WIDE_TO		1893456000LL		/* 2030-01-01 */
#define SHOWN_FROM	1798761600LL		/* 2027-01-01 */
#define SHOWN_TO	1806537600LL		/* 2027-04-01 */

#define MAIN_CALENDAR \
	"{\"id\":\"AAMkMain\",\"name\":\"Calendar\",\"canEdit\":true,\"isDefaultCalendar\":true}"
#define HOLIDAY_CALENDAR \
	"{\"id\":\"AAMkHoliday\",\"name\":\"Holidays\",\"canEdit\":false,\"isDefaultCalendar\":false}"

#define GUEST(address) \
	"{\"type\":\"required\",\"status\":{\"response\":\"none\"}," \
	"\"emailAddress\":{\"name\":\"Other\",\"address\":\"" address "\"}}"

/* The fields of an invitation of somebody else's to the account. */
#define INVITED \
	"\"isOrganizer\":false,\"organizer\":{\"emailAddress\":{\"name\":\"Host\",\"address\":\"host@example.com\"}}," \
	"\"attendees\":[" GUEST("user@example.com") "]," \
	"\"responseStatus\":{\"response\":\"notResponded\",\"time\":\"2027-01-01T00:00:00Z\"}"

#define SINGLE(id, subject, day, hour, extra) \
	"{\"id\":\"" id "\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"" subject "\",\"location\":\"\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"" day "T" hour ":00:00\",\"end\":\"" day "T" hour ":30:00\"," \
	"\"fields\":{\"body\":{\"contentType\":\"text\",\"content\":\"\"}" extra "}}"

#define SERIES(id, subject, type, first, start, end, count, extra) \
	"{\"id\":\"" id "\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"" subject "\",\"location\":\"\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"" first "T" start "\",\"end\":\"" first "T" end "\"," \
	"\"rule\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"" type "\"],\"firstDayOfWeek\":\"sunday\"}," \
	"\"range\":{\"type\":\"numbered\",\"startDate\":\"" first "\",\"numberOfOccurrences\":" count "}}," \
	"\"fields\":{\"body\":{\"contentType\":\"text\",\"content\":\"\"}" extra "}}"

/* The events of the road: an invitation, one with a guest, series and singles. */
#define ROAD_EVENTS \
	SERIES("w2", "Sixfold", "tuesday", "2027-01-12", "10:00:00", "11:00:00", "6", "") "," \
	SERIES("m1", "Run", "tuesday", "2027-01-12", "08:00:00", "08:30:00", "3", "") "," \
	"{\"id\":\"a1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Chores\",\"location\":\"\"," \
	"\"zone\":\"UTC\",\"start\":\"2027-01-18T00:00:00\",\"end\":\"2027-01-19T00:00:00\",\"all_day\":true," \
	"\"rule\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"monday\"],\"firstDayOfWeek\":\"sunday\"}," \
	"\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-18\",\"numberOfOccurrences\":3}}}," \
	SINGLE("s1", "Dentist", "2027-01-22", "15", "") "," \
	SINGLE("s2", "Review", "2027-01-25", "11", ",\"attendees\":[" GUEST("other@example.com") "]") "," \
	SINGLE("i1", "Party", "2027-01-23", "18", "," INVITED)

/* The same calendars and events at Google. */
#define GOOGLE_MAIN_CALENDAR \
	"{\"id\":\"user@example.com\",\"summary\":\"Calendar\",\"primary\":true,\"accessRole\":\"owner\",\"selected\":true,\"timeZone\":\"Asia/Tokyo\"}"
#define GOOGLE_HOLIDAY_CALENDAR \
	"{\"id\":\"holiday@group.v.calendar.google.com\",\"summary\":\"Holidays\",\"accessRole\":\"reader\",\"selected\":true,\"timeZone\":\"Asia/Tokyo\"}"
#define GOOGLE_TOKYO(t)	"{\"dateTime\":\"" t "+09:00\",\"timeZone\":\"Asia/Tokyo\"}"
#define GOOGLE_MINE	"\"organizer\":{\"email\":\"user@example.com\",\"self\":true}"

#define GOOGLE_SINGLE(id, subject, day, hour, extra) \
	"{\"id\":\"" id "\",\"status\":\"confirmed\",\"summary\":\"" subject "\",\"iCalUID\":\"" id "@google.com\"," \
	"\"start\":" GOOGLE_TOKYO(day "T" hour ":00:00") ",\"end\":" GOOGLE_TOKYO(day "T" hour ":30:00") "," extra "}"

#define GOOGLE_SERIES(id, subject, byday, first, start, end, count) \
	"{\"id\":\"" id "\",\"status\":\"confirmed\",\"summary\":\"" subject "\",\"iCalUID\":\"" id "@google.com\"," \
	"\"start\":" GOOGLE_TOKYO(first "T" start) ",\"end\":" GOOGLE_TOKYO(first "T" end) "," \
	"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=" byday ";COUNT=" count "\"]," GOOGLE_MINE "}"

#define GOOGLE_ROAD_EVENTS \
	GOOGLE_SERIES("w2", "Sixfold", "TU", "2027-01-12", "10:00:00", "11:00:00", "6") "," \
	GOOGLE_SERIES("m1", "Run", "TU", "2027-01-12", "08:00:00", "08:30:00", "3") "," \
	"{\"id\":\"a1\",\"status\":\"confirmed\",\"summary\":\"Chores\",\"iCalUID\":\"a1@google.com\"," \
	"\"start\":{\"date\":\"2027-01-18\"},\"end\":{\"date\":\"2027-01-19\"}," \
	"\"recurrence\":[\"RRULE:FREQ=WEEKLY;BYDAY=MO;COUNT=3\"]," GOOGLE_MINE "}," \
	GOOGLE_SINGLE("s1", "Dentist", "2027-01-22", "15", GOOGLE_MINE) "," \
	GOOGLE_SINGLE("s2", "Review", "2027-01-25", "11", GOOGLE_MINE ",\"attendees\":[" \
		"{\"email\":\"user@example.com\",\"self\":true,\"organizer\":true,\"responseStatus\":\"accepted\"}," \
		"{\"email\":\"other@example.com\",\"responseStatus\":\"needsAction\"}]") "," \
	GOOGLE_SINGLE("i1", "Party", "2027-01-23", "18", "\"organizer\":{\"email\":\"host@example.com\"},\"attendees\":[" \
		"{\"email\":\"host@example.com\",\"organizer\":true,\"responseStatus\":\"accepted\"}," \
		"{\"email\":\"user@example.com\",\"self\":true,\"responseStatus\":\"needsAction\"}]")

/* What the events show after every operation of the road, worked out by hand. */
static const char *const road_lines[] = {
	"Run|01-11T22:00", "Sixfold|01-12T01:00", "Chores|01-18T00:00", "Run|01-18T22:00",
	"Sixfold|01-19T01:00", "Standup|01-20T00:30", "Lunch2|01-21T03:00", "Party|01-23T09:00",
	"Review2|01-25T02:00", "Run|01-25T22:00", "Later|01-26T01:00", "Standup2|01-27T00:30",
	"Chores|02-01T00:00", "Later|02-02T01:00", "Standup|02-03T00:30", "Latest|02-09T01:00",
	"Latest|02-16T01:00"
};

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* The record the queue holds of one change, when it still does. */
struct queued {
	int there;
	unsigned state;
	int unsure;
	char error[17];
	char detail[256];
	uint64_t seq;
};

/* The changes operations made. */
struct sent {
	char uuid[32][37];
	size_t count;
};

/* Lines "title|MM-DDTHH:MM", sorted by time and title. */
struct lines {
	char text[64][64];
	size_t count;
};

static int failures;
static const char *daemon_path;
static const char *old_daemon_path;
static const char *accountd_path;
static const char *work_path;
static unsigned server_port;
static unsigned control_port;
static const char *ca_path;
static unsigned homes;
static int google;		/* the service tested is Google's */

static void do_check(int cond, int line, const char *text);
static void sleep_ms(int ms);
static int64_t clock_ms(void);
static int ctrl_request(const char *method, const char *path, const char *body, char *out, size_t room);
static void ctrl_post(const char *path, const char *body);
static void load(const char *calendars, const char *events, const char *options);
static void plan(const char *rules);
static void write_text(const char *path, const char *text);
static void make_directory(const char *path);
static pid_t start_accountd(const char *home);
static pid_t start_daemon(const char *home, const char *program);
static void stop_daemon(pid_t pid);
static void stop_process(pid_t pid);
static void home_new(char *home, size_t room);
static void account_path(const char *home, const char *name, char *path, size_t room);
static struct ol_watch *watch_open(const char *home);
static void watch_notify(void *context);
static int wait_account(struct ol_watch *watch, const char *phase, int timeout_ms);
static void when_make(const char *text, struct ce_when *when);
static void queued_read(const char *home, const char *uuid, struct queued *queued);
static int recorded_done(const char *home, const char *uuid);
static int wait_done(const char *home, const char *uuid, int timeout_ms);
static int wait_blocked(const char *home, const char *uuid, const char *word, int timeout_ms);
static unsigned queue_count(const char *home);
static void setup(char *home, size_t room, const char *events, const char *options, struct ol_watch **watch, pid_t *accountd, pid_t *daemon);
static void teardown(struct ol_watch *watch, pid_t accountd, pid_t daemon);
static struct mj_value *data_read(void);
static unsigned data_count(const char *list);
static unsigned write_count(const char *op, const char *list);
static const char *main_calendar(void);
static const char *road_events(void);
static unsigned mail_total(void);
static struct ce_item *item_read(const char *home, const char *id);
static struct ca_view *view_read(const char *home);
static struct ca_event *view_find(struct ca_view *view, const char *title);
static void target_of(const struct ca_event *found, struct ce_target *target);
static void changes_put(const char *home, struct ce_changes *changes, struct sent *sent);
static void take(struct ol_watch *watch);
static void app_edit(const char *home, const char *on, unsigned reach, const char *name, const char *title, const char *start, const char *end, int tell, struct sent *sent);
static void app_remove(const char *home, const char *on, unsigned reach, const char *name, struct sent *sent);
static void app_create(const char *home, const char *title, const char *start, const char *end, const char *rule, struct sent *sent);
static void app_answer(const char *home, const char *on, const char *name, unsigned answer, struct sent *sent);
static void app_lines(const char *home, struct lines *lines);
static int line_add(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void service_lines(struct lines *lines);
static void lines_sort(struct lines *lines);
static int line_compare(const void *a, const void *b);
static int lines_are(const struct lines *lines, const char *const *want, size_t count);
static void lines_print(const char *what, const struct lines *lines);
static int wait_road(const char *home, const struct sent *sent, const char *const *want, size_t count, int timeout_ms);
static void road_operations(const char *home, struct sent *sent);
static void road_check(const char *home, const struct sent *sent, const char *const *want, size_t count);
static void answer_case(unsigned answer, const char *name, const char *how, const char *turn_id);
static void test_answers(void);
static void test_unknown(void);
static void test_declined(void);
static void test_road(void);
static void test_killed(void);
static void test_flaky(void);
static void test_elsewhere(void);
static void test_thousand(void);
static void test_writes(void);
static unsigned long memory_peak(pid_t pid);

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
	if (google != 0)
		write_text(file_path, LINE_GOOGLE);
	else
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
				if (entry.detail != NULL)
					(void)snprintf(queued->detail, sizeof(queued->detail), "%s", entry.detail);
			}
			ol_change_clear(&entry);
		}
		ol_queue_close(queue);
	}
	ol_db_close(db);
}

/* 1: the table says the change is done, or joined into another that is. */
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
		done = strstr(value, "done") != NULL || strstr(value, "joined") != NULL;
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

/* How many PATCHes or removals the service applied. */
static unsigned
data_count(
	const char *list)
{
	struct mj_value *data;
	struct mj_value *entry;
	unsigned count;

	data = data_read();
	count = 0U;
	for (entry = mj_get(data, list) != NULL ? mj_get(data, list)->child : NULL; entry != NULL; entry = entry->next)
		count++;
	mj_free(data);
	return count;
}

/* How many changes of a kind the service applied: Google's writes of an op, or a list of Microsoft's. */
static unsigned
write_count(
	const char *op,
	const char *list)
{
	struct mj_value *data;
	struct mj_value *entry;
	const char *kind;
	int64_t status;
	unsigned count;

	if (google == 0)
		return data_count(list);
	data = data_read();
	count = 0U;
	for (entry = mj_get(data, "writes") != NULL ? mj_get(data, "writes")->child : NULL; entry != NULL; entry = entry->next) {
		kind = ol_json_text(entry, "op");
		status = 0;
		(void)ol_json_integer(entry, "status", &status);
		if (kind != NULL && strcmp(kind, op) == 0 && status >= 200 && status <= 299)
			count++;
	}
	mj_free(data);
	return count;
}

static const char *
main_calendar(void)
{
	if (google != 0)
		return GOOGLE_MAIN_CALENDAR;
	return MAIN_CALENDAR;
}

static const char *
road_events(void)
{
	if (google != 0)
		return GOOGLE_ROAD_EVENTS;
	return ROAD_EVENTS;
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
	card.service = 1U;
	if (google != 0)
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

/* Gives the fake service the calendars and events, and clears its plan. */
static void
load(
	const char *calendars,
	const char *events,
	const char *options)
{
	size_t room;
	char *body;

	room = strlen(calendars) + strlen(events) + strlen(options) + 128U;
	body = malloc(room);
	if (google != 0)
		(void)snprintf(body, room, "{\"op\":\"load\",\"data\":{\"etags\":true,\"calendars\":[%s],\"events\":{\"user@example.com\":[%s]}%s}}", calendars, events, options);
	else
		(void)snprintf(body, room, "{\"op\":\"load\",\"data\":{\"calendars\":[%s],\"events\":[%s]%s}}", calendars, events, options);
	ctrl_post("/change", body);
	free(body);
	plan("");
}

/* Sets the server's rules, counted from now. */
static void
plan(
	const char *rules)
{
	size_t room;
	char *body;

	room = strlen(rules) + 32U;
	body = malloc(room);
	(void)snprintf(body, room, "{\"rules\":[%s]}", rules);
	ctrl_post("/plan", body);
	ctrl_post("/reset", "{}");
	free(body);
}

/* Starts one build of the daemon on a home. */
static pid_t
start_daemon(
	const char *home,
	const char *program)
{
	char socket_path[512];
	char log_path[512];
	char base[128];
	char host[64];
	char when[32];
	pid_t pid;
	int log;

	(void)snprintf(socket_path, sizeof(socket_path), "%s/acct.sock", home);
	(void)snprintf(log_path, sizeof(log_path), "%s/daemon.log", home);
	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", server_port);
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
		(void)setenv("CALENDARSYNC_BASE", base, 1);
		(void)setenv("CALENDARSYNC_HOST", host, 1);
		if (google != 0) {
			(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/calendar/v3", server_port);
			(void)setenv("CALENDARSYNC_GOOGLE_BASE", base, 1);
		}
		(void)setenv("CALENDARSYNC_CA", ca_path, 1);
		(void)setenv("CALENDARSYNC_NOW", when, 1);
		(void)unsetenv("WAYLAND_DISPLAY");
		execl(program, program, (char *)NULL);
		_exit(127);
	}
	return pid;
}

/* The number of changes that still wait. */
static unsigned
queue_count(
	const char *home)
{
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_change entry;
	char directory[512];
	char path[512];
	uint64_t after;
	unsigned damaged;
	unsigned count;

	account_path(home, "", directory, sizeof(directory));
	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	if (ol_db_open(path, 0U, &db, &damaged) != 0)
		return 0U;
	queue = NULL;
	count = 0U;
	if (ol_queue_open(db, directory, 0U, NULL, NULL, &queue) == 0) {
		after = 0U;
		memset(&entry, 0, sizeof(entry));
		while (ol_queue_next(queue, NULL, after, &entry) == 0) {
			after = entry.seq;
			count++;
			ol_change_clear(&entry);
		}
		ol_queue_close(queue);
	}
	ol_db_close(db);
	return count;
}

/* A new home, the service's data, the daemon and its first round. */
static void
setup(
	char *home,
	size_t room,
	const char *events,
	const char *options,
	struct ol_watch **watch,
	pid_t *accountd,
	pid_t *daemon)
{
	home_new(home, room);
	load(main_calendar(), events, options);
	*accountd = start_accountd(home);
	*daemon = start_daemon(home, daemon_path);
	*watch = watch_open(home);
	CHECK(wait_account(*watch, "idle", 20000));
}

/* The mails the service sent to other people. */
static unsigned
mail_total(void)
{
	struct mj_value *data;
	struct mj_value *entry;
	int64_t number;
	unsigned total;

	data = data_read();
	total = 0U;
	for (entry = mj_get(data, "mails") != NULL ? mj_get(data, "mails")->child : NULL; entry != NULL; entry = entry->next) {
		number = 0;
		if (google != 0 && entry->text != NULL)
			number = atoll(entry->text);
		else
			CHECK(ol_json_integer(mj_get(data, "mails"), entry->key, &number) == 0);
		total += (unsigned)number;
	}
	mj_free(data);
	return total;
}

/* The record of an event of the main calendar by the service's id. */
static struct ce_item *
item_read(
	const char *home,
	const char *id)
{
	struct ol_db *db;
	struct ce_item *item;
	char stream[CE_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	char path[512];
	void *value;
	size_t length;
	unsigned damaged;
	int marked;

	CHECK(ce_stream_of("AAMkMain", stream) == 0);
	CHECK(ol_key(key, sizeof(key), stream, id) == 0);
	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	if (ol_db_open(path, 0U, &db, &damaged) != 0)
		return NULL;
	value = NULL;
	length = 0U;
	item = NULL;
	marked = 0;
	if (ol_item_get(db, key, &value, &length, &marked) == 0 && marked == 0)
		(void)ce_item_read(value, length, &item);
	free(value);
	ol_db_close(db);
	return item;
}

/* The event of the view whose title is given; the last one found. */
static struct ca_event *
view_find(
	struct ca_view *view,
	const char *title)
{
	struct ca_event *found;
	struct ce_group *group;
	size_t at;
	size_t event;

	found = NULL;
	for (at = 0; view != NULL && at < view->count; at++) {
		for (event = 0; event < view->calendars[at].count; event++) {
			group = view->calendars[at].events[event].group;
			if (group->master->title != NULL && strcmp(group->master->title, title) == 0)
				found = &view->calendars[at].events[event];
		}
	}
	return found;
}

static void
target_of(
	const struct ca_event *found,
	struct ce_target *target)
{
	memset(target, 0, sizeof(*target));
	target->group = found->group;
	target->key = found->key;
	target->etag = found->etag;
	target->last = found->last[0] != '\0' ? found->last : NULL;
}

/* Puts the changes of one operation into the account's directory. */
static void
changes_put(
	const char *home,
	struct ce_changes *changes,
	struct sent *sent)
{
	char directory[512];
	size_t at;

	account_path(home, "", directory, sizeof(directory));
	for (at = 0; at < changes->count; at++) {
		CHECK(sent->count < 32U);
		CHECK(ol_incoming_put(directory, &changes->change[at], -1, sent->uuid[sent->count]) == 0);
		sent->count++;
	}
	ce_changes_clear(changes);
}

/* Tells a running daemon to take the changes put. */
static void
take(
	struct ol_watch *watch)
{
	CHECK(ol_watch_send(watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
}

/* A new title, or new times, of an event or of its turns. */
static void
app_edit(
	const char *home,
	const char *on,
	unsigned reach,
	const char *name,
	const char *title,
	const char *start,
	const char *end,
	int tell,
	struct sent *sent)
{
	struct ca_view *view;
	struct ca_event *found;
	struct ce_event wanted;
	struct ce_target target;
	struct ce_edit edit;
	struct ce_changes changes;
	int error;

	view = view_read(home);
	found = view_find(view, on);
	CHECK(found != NULL);
	if (found == NULL) {
		printf("  no %s\n", on);
		ca_view_free(view);
		return;
	}
	target_of(found, &target);
	wanted = *found->group->master;
	if (name != NULL)
		when_make(name, &wanted.start);
	memset(&edit, 0, sizeof(edit));
	edit.event = &wanted;
	if (title != NULL) {
		wanted.title = (char *)title;
		edit.fields |= CE_F_TITLE;
	}
	if (start != NULL) {
		when_make(start, &wanted.start);
		when_make(end, &wanted.end);
		edit.fields |= CE_F_WHEN;
	}
	error = ce_change_edit(&target, reach, name, &edit, tell, &changes);
	if (error != 0 || changes.count == 0U)
		printf("  edit of %s refused by the application: %d\n", on, error);
	CHECK(error == 0 && changes.count >= 1U);
	ca_view_free(view);
	changes_put(home, &changes, sent);
}

static void
app_remove(
	const char *home,
	const char *on,
	unsigned reach,
	const char *name,
	struct sent *sent)
{
	struct ca_view *view;
	struct ca_event *found;
	struct ce_target target;
	struct ce_changes changes;
	int error;

	view = view_read(home);
	found = view_find(view, on);
	CHECK(found != NULL);
	if (found == NULL) {
		printf("  no %s\n", on);
		ca_view_free(view);
		return;
	}
	target_of(found, &target);
	error = ce_change_remove(&target, reach, name, 0, &changes);
	CHECK(error == 0 && changes.count >= 1U);
	ca_view_free(view);
	changes_put(home, &changes, sent);
}

/* A new event of the first calendar, in Tokyo, once or by a rule. */
static void
app_create(
	const char *home,
	const char *title,
	const char *start,
	const char *end,
	const char *rule,
	struct sent *sent)
{
	struct ca_view *view;
	struct ce_event event;
	struct ce_changes changes;
	int error;

	view = view_read(home);
	CHECK(view != NULL && view->count >= 1U);
	if (view == NULL || view->count == 0U) {
		ca_view_free(view);
		return;
	}
	memset(&event, 0, sizeof(event));
	event.title = (char *)title;
	when_make(start, &event.start);
	when_make(end, &event.end);
	error = ce_change_create(view->calendars[0].info.stream, &event, rule, NULL, &changes);
	CHECK(error == 0 && changes.count == 1U);
	ca_view_free(view);
	changes_put(home, &changes, sent);
}

/* An answer to an invitation, to the whole event or one turn. */
static void
app_answer(
	const char *home,
	const char *on,
	const char *name,
	unsigned answer,
	struct sent *sent)
{
	struct ca_view *view;
	struct ca_event *found;
	struct ce_target target;
	struct ce_changes changes;
	int error;

	view = view_read(home);
	found = view_find(view, on);
	CHECK(found != NULL);
	if (found == NULL) {
		printf("  no %s\n", on);
		ca_view_free(view);
		return;
	}
	target_of(found, &target);
	error = ce_change_answer(&target, name, answer, 1, &changes);
	if (error != 0 || changes.count == 0U)
		printf("  answer to %s refused by the application: %d\n", on, error);
	CHECK(error == 0 && changes.count == 1U);
	ca_view_free(view);
	changes_put(home, &changes, sent);
}

/* The turns the application shows from January to March 2027. */
static void
app_lines(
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
	time_t seconds;

	(void)end;
	lines = context;
	if (turn->instant < SHOWN_FROM || turn->instant >= SHOWN_TO || lines->count >= 64U)
		return 0;
	seconds = (time_t)turn->instant;
	(void)gmtime_r(&seconds, &clock);
	(void)strftime(start, sizeof(start), "%m-%dT%H:%M", &clock);
	(void)snprintf(lines->text[lines->count], sizeof(lines->text[0]), "%s|%s", event->title != NULL ? event->title : "", start);
	lines->count++;
	return 0;
}

/* The turns the service holds in the same months. */
static void
service_lines(
	struct lines *lines)
{
	struct mj_value *data;
	struct mj_value *entry;

	memset(lines, 0, sizeof(*lines));
	data = data_read();
	for (entry = mj_get(data, "lines") != NULL ? mj_get(data, "lines")->child : NULL; entry != NULL && lines->count < 64U; entry = entry->next) {
		(void)snprintf(lines->text[lines->count], sizeof(lines->text[0]), "%s", entry->text);
		lines->count++;
	}
	mj_free(data);
	lines_sort(lines);
}

static void
lines_sort(
	struct lines *lines)
{
	qsort(lines->text, lines->count, sizeof(lines->text[0]), line_compare);
}

/* By the time, then by the title. */
static int
line_compare(
	const void *a,
	const void *b)
{
	const char *x;
	const char *y;
	int order;

	x = a;
	y = b;
	order = strcmp(strchr(x, '|'), strchr(y, '|'));
	if (order != 0)
		return order;
	return strcmp(x, y);
}

static int
lines_are(
	const struct lines *lines,
	const char *const *want,
	size_t count)
{
	size_t at;

	if (lines->count != count)
		return 0;
	for (at = 0; at < count; at++) {
		if (strcmp(lines->text[at], want[at]) != 0)
			return 0;
	}
	return 1;
}

static void
lines_print(
	const char *what,
	const struct lines *lines)
{
	size_t at;

	printf("  %s:", what);
	for (at = 0; at < lines->count; at++)
		printf(" %s;", lines->text[at]);
	printf("\n");
}

/*
 * Waits until every change is done, none waits, and both the application and
 * the service show the lines wanted.
 */
static int
wait_road(
	const char *home,
	const struct sent *sent,
	const char *const *want,
	size_t count,
	int timeout_ms)
{
	struct lines app;
	struct lines service;
	struct queued left;
	int64_t start;
	size_t at;
	int done;

	start = clock_ms();
	for (;;) {
		done = 1;
		for (at = 0; at < sent->count; at++) {
			if (recorded_done(home, sent->uuid[at]) == 0)
				done = 0;
		}
		if (done != 0 && queue_count(home) == 0U) {
			app_lines(home, &app);
			service_lines(&service);
			if (lines_are(&app, want, count) && lines_are(&service, want, count))
				return 1;
		}
		if (clock_ms() - start > timeout_ms) {
			for (at = 0; at < sent->count; at++) {
				if (recorded_done(home, sent->uuid[at]) == 0) {
					queued_read(home, sent->uuid[at], &left);
					printf("  change %u: state %u word %s\n", (unsigned)at, left.state, left.error);
				}
			}
			return 0;
		}
		sleep_ms(200);
	}
}

/*
 * The operations of the road, made from what the application shows, with the
 * account not reached: each sees the ones before it.
 */
static void
road_operations(
	const char *home,
	struct sent *sent)
{
	app_create(home, "Lunch", "20270121T120000", "20270121T130000", NULL, sent);
	app_edit(home, "Lunch", CE_REACH_ALL, NULL, "Lunch2", NULL, NULL, 0, sent);
	app_create(home, "Standup", "20270120T093000", "20270120T100000", "FREQ=WEEKLY;COUNT=3;BYDAY=WE", sent);
	app_edit(home, "Standup", CE_REACH_ONE, "20270127T093000", "Standup2", NULL, NULL, 0, sent);
	app_remove(home, "Dentist", CE_REACH_ALL, NULL, sent);
	app_edit(home, "Sixfold", CE_REACH_LATER, "20270126T100000", "Later", NULL, NULL, 0, sent);
	app_edit(home, "Later", CE_REACH_LATER, "20270209T100000", "Latest", NULL, NULL, 0, sent);
	app_edit(home, "Run", CE_REACH_ALL, NULL, NULL, "20270112T070000", "20270112T073000", 0, sent);
	app_answer(home, "Party", NULL, CE_ANSWER_YES, sent);
	app_create(home, "Temp", "20270128T120000", "20270128T130000", NULL, sent);
	app_remove(home, "Temp", CE_REACH_ALL, NULL, sent);
	app_remove(home, "Chores", CE_REACH_ONE, "20270125", sent);
	app_edit(home, "Review", CE_REACH_ALL, NULL, "Review2", NULL, NULL, 1, sent);
}

/* The road's end: the lines, the events made and no change left. */
static void
road_check(
	const char *home,
	const struct sent *sent,
	const char *const *want,
	size_t count)
{
	struct lines app;
	struct lines service;
	char stats[1U << 16];
	struct mj_value *root;
	int64_t created;

	app_lines(home, &app);
	service_lines(&service);
	if (lines_are(&app, want, count) == 0)
		lines_print("application", &app);
	if (lines_are(&service, want, count) == 0)
		lines_print("service", &service);
	CHECK(lines_are(&app, want, count));
	CHECK(lines_are(&service, want, count));
	CHECK(queue_count(home) == 0U);
	CHECK(sent->count >= 13U);

	/* Lunch, Standup, Temp and the two series split off: five events made. */
	CHECK(ctrl_request("GET", "/stats", "", stats, sizeof(stats)) == 0);
	root = NULL;
	CHECK(ol_json_parse(stats, strlen(stats), &root) == 0);
	created = 0;
	CHECK(root != NULL && ol_json_integer(root, "created", &created) == 0);
	if (created != 5)
		printf("  created %lld\n", (long long)created);
	CHECK(created == 5);
	mj_free(root);
}

/* One answer to the event or a turn of an invited series. */
static void
answer_case(
	unsigned answer,
	const char *name,
	const char *how,
	const char *turn_id)
{
	char home[256];
	char turn[64];
	struct ol_watch *watch;
	struct sent sent;
	struct mj_value *data;
	struct mj_value *entry;
	struct ce_item *item;
	const char *id;
	const char *word;
	pid_t accountd;
	pid_t daemon;
	int send;

	setup(home, sizeof(home), SERIES("p1", "Party", "tuesday", "2027-01-12", "10:00:00", "11:00:00", "3", "," INVITED), "", &watch, &accountd, &daemon);
	memset(&sent, 0, sizeof(sent));
	app_answer(home, "Party", name, answer, &sent);
	take(watch);
	CHECK(wait_done(home, sent.uuid[0], 30000));

	/* One request, with the organizer told, at the event or its turn. */
	data = data_read();
	entry = mj_get(data, "answers") != NULL ? mj_get(data, "answers")->child : NULL;
	CHECK(entry != NULL && entry->next == NULL);
	if (entry != NULL) {
		id = ol_json_text(entry, "id");
		word = ol_json_text(entry, "how");
		send = 0;
		CHECK(ol_json_boolean(entry, "send", &send) == 0);
		CHECK(id != NULL && strcmp(id, turn_id != NULL ? turn_id : "p1") == 0);
		CHECK(word != NULL && strcmp(word, how) == 0);
		CHECK(send != 0);
	}
	mj_free(data);

	/* The record holds the answer. */
	(void)snprintf(turn, sizeof(turn), "%s", turn_id != NULL ? turn_id : "p1");
	item = item_read(home, turn);
	CHECK(item != NULL && item->event->answer == answer);
	ce_item_free(item);
	teardown(watch, accountd, daemon);
}

/* Each answer, sent or not. */
static void
test_answers(void)
{
	char home[256];
	struct ol_watch *watch;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_answers\n");
	answer_case(CE_ANSWER_YES, NULL, "accept", NULL);
	answer_case(CE_ANSWER_MAYBE, NULL, "tentativelyAccept", NULL);
	answer_case(CE_ANSWER_NO, NULL, "decline", NULL);
	answer_case(CE_ANSWER_YES, "20270119T100000", "accept", "p1.o.2027-01-19");
	answer_case(CE_ANSWER_MAYBE, "20270119T100000", "tentativelyAccept", "p1.o.2027-01-19");
	answer_case(CE_ANSWER_NO, "20270119T100000", "decline", "p1.o.2027-01-19");

	/* The same answer given elsewhere meanwhile is not sent. */
	setup(home, sizeof(home), SINGLE("i1", "Party", "2027-01-23", "18", "," INVITED), "", &watch, &accountd, &daemon);
	memset(&sent, 0, sizeof(sent));
	app_answer(home, "Party", NULL, CE_ANSWER_YES, &sent);
	ctrl_post("/change", "{\"op\":\"event_set\",\"id\":\"i1\",\"set\":{\"fields\":{\"responseStatus\":{\"response\":\"accepted\"}}}}");
	take(watch);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	CHECK(data_count("answers") == 0U);
	teardown(watch, accountd, daemon);

	/* The account became the organizer meanwhile. */
	setup(home, sizeof(home), SINGLE("i1", "Party", "2027-01-23", "18", "," INVITED), "", &watch, &accountd, &daemon);
	memset(&sent, 0, sizeof(sent));
	app_answer(home, "Party", NULL, CE_ANSWER_NO, &sent);
	ctrl_post("/change", "{\"op\":\"event_set\",\"id\":\"i1\",\"set\":{\"fields\":{\"isOrganizer\":true}}}");
	take(watch);
	CHECK(wait_blocked(home, sent.uuid[0], "not_invited", 30000));
	CHECK(data_count("answers") == 0U);
	teardown(watch, accountd, daemon);

	/* Gone meanwhile: declining is done, accepting asks the user. */
	setup(home, sizeof(home), SINGLE("i1", "Party", "2027-01-23", "18", "," INVITED), "", &watch, &accountd, &daemon);
	memset(&sent, 0, sizeof(sent));
	app_answer(home, "Party", NULL, CE_ANSWER_NO, &sent);
	ctrl_post("/change", "{\"op\":\"event_remove\",\"id\":\"i1\"}");
	take(watch);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	CHECK(data_count("answers") == 0U);
	teardown(watch, accountd, daemon);
	setup(home, sizeof(home), SINGLE("i1", "Party", "2027-01-23", "18", "," INVITED), "", &watch, &accountd, &daemon);
	memset(&sent, 0, sizeof(sent));
	app_answer(home, "Party", NULL, CE_ANSWER_YES, &sent);
	ctrl_post("/change", "{\"op\":\"event_remove\",\"id\":\"i1\"}");
	take(watch);
	CHECK(wait_blocked(home, sent.uuid[0], "conflict", 30000));
	CHECK(data_count("answers") == 0U);
	teardown(watch, accountd, daemon);
}

/* An answer whose end is lost. */
static void
test_unknown(void)
{
	static const struct {
		unsigned delay;
		unsigned most;		/* the answers sent at most */
		int done;		/* 0: left as unknown */
	} cases[] = {
		{ 0U, 1U, 1 },
		{ 1U, 2U, 1 },
		{ 9U, 2U, 0 }
	};
	char home[256];
	char options[64];
	struct ol_watch *watch;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	unsigned answers;
	size_t at;

	printf("== test_unknown\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		(void)snprintf(options, sizeof(options), ",\"answer_delay\":%u", cases[at].delay);
		setup(home, sizeof(home), SINGLE("i1", "Party", "2027-01-23", "18", "," INVITED), options, &watch, &accountd, &daemon);
		plan("{\"when\":{\"method\":\"POST\",\"path\":\"/accept$\",\"count\":-1},\"do\":{\"cut_after\":true}}");
		memset(&sent, 0, sizeof(sent));
		app_answer(home, "Party", NULL, CE_ANSWER_YES, &sent);
		take(watch);
		if (cases[at].done != 0)
			CHECK(wait_done(home, sent.uuid[0], 60000));
		else
			CHECK(wait_blocked(home, sent.uuid[0], "unknown", 60000));
		answers = data_count("answers");
		if (answers < 1U || answers > cases[at].most)
			printf("  delay %u: %u answers\n", cases[at].delay, answers);
		CHECK(answers >= 1U && answers <= cases[at].most);
		if (cases[at].done == 0)
			CHECK(answers == 2U);
		teardown(watch, accountd, daemon);
	}
}

/* A declined invitation that the service keeps, or takes away. */
static void
test_declined(void)
{
	char home[256];
	char options[64];
	struct ol_watch *watch;
	struct sent sent;
	struct ce_item *item;
	pid_t accountd;
	pid_t daemon;
	int removes;

	printf("== test_declined\n");
	for (removes = 0; removes < 2; removes++) {
		(void)snprintf(options, sizeof(options), ",\"decline_removes\":%s", removes != 0 ? "true" : "false");
		setup(home, sizeof(home), SINGLE("i1", "Party", "2027-01-23", "18", "," INVITED), options, &watch, &accountd, &daemon);
		memset(&sent, 0, sizeof(sent));
		app_answer(home, "Party", NULL, CE_ANSWER_NO, &sent);
		take(watch);
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(queue_count(home) == 0U);
		item = item_read(home, "i1");
		if (removes != 0)
			CHECK(item == NULL);
		else
			CHECK(item != NULL && item->event->answer == CE_ANSWER_NO);
		ce_item_free(item);
		teardown(watch, accountd, daemon);
	}
}

/* The road made with no daemon, then sent. */
static void
test_road(void)
{
	char home[256];
	struct ol_watch *watch;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_road\n");
	setup(home, sizeof(home), road_events(), "", &watch, &accountd, &daemon);
	stop_daemon(daemon);
	memset(&sent, 0, sizeof(sent));
	road_operations(home, &sent);
	daemon = start_daemon(home, daemon_path);
	CHECK(wait_road(home, &sent, road_lines, sizeof(road_lines) / sizeof(road_lines[0]), 120000));
	road_check(home, &sent, road_lines, sizeof(road_lines) / sizeof(road_lines[0]));
	CHECK(mail_total() == 2U);
	teardown(watch, accountd, daemon);
}

/* The daemon killed every 200 ms while it sends. */
static void
test_killed(void)
{
	char home[256];
	struct ol_watch *watch;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int status;
	int round;

	printf("== test_killed\n");
	setup(home, sizeof(home), road_events(), "", &watch, &accountd, &daemon);
	stop_daemon(daemon);
	memset(&sent, 0, sizeof(sent));
	road_operations(home, &sent);
	for (round = 0; round < 30; round++) {
		daemon = start_daemon(home, daemon_path);
		sleep_ms(200);
		(void)kill(daemon, SIGKILL);
		(void)waitpid(daemon, &status, 0);
	}
	daemon = start_daemon(home, daemon_path);
	CHECK(wait_road(home, &sent, road_lines, sizeof(road_lines) / sizeof(road_lines[0]), 120000));
	road_check(home, &sent, road_lines, sizeof(road_lines) / sizeof(road_lines[0]));
	CHECK(mail_total() == 2U);
	teardown(watch, accountd, daemon);
}

/* Every third request cut off, or refused for a while. */
static void
test_flaky(void)
{
	static const char *const graph_faults[] = {
		"{\"cut_after\":true}", "{\"cut_before\":true}",
		"{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}",
		"{\"status\":429,\"retry_after\":1,\"reason\":\"tooManyRequests\"}"
	};
	static const char *const google_faults[] = {
		"{\"cut_after\":true}", "{\"cut_before\":true}",
		"{\"status\":503,\"retry_after\":1,\"reason\":\"backendError\",\"error_shape\":\"google\"}",
		"{\"status\":429,\"retry_after\":1,\"reason\":\"rateLimitExceeded\",\"error_shape\":\"google\"}"
	};
	const char *const *faults;
	static char rules[1U << 17];
	char home[256];
	struct ol_watch *watch;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t used;
	unsigned at;

	printf("== test_flaky\n");
	faults = graph_faults;
	if (google != 0)
		faults = google_faults;
	setup(home, sizeof(home), road_events(), "", &watch, &accountd, &daemon);
	stop_daemon(daemon);
	memset(&sent, 0, sizeof(sent));
	road_operations(home, &sent);
	used = 0U;
	for (at = 1U; at <= 200U; at++) {
		(void)snprintf(rules + used, sizeof(rules) - used,
			       "%s{\"when\":{\"method\":\".*\",\"path\":\".\",\"from\":%u},\"do\":%s}",
			       at == 1U ? "" : ",", at * 3U, faults[at % 4U]);
		used = strlen(rules);
	}
	plan(rules);
	daemon = start_daemon(home, daemon_path);
	CHECK(wait_road(home, &sent, road_lines, sizeof(road_lines) / sizeof(road_lines[0]), 1200000));
	plan("");
	road_check(home, &sent, road_lines, sizeof(road_lines) / sizeof(road_lines[0]));
	CHECK(mail_total() == 2U);
	teardown(watch, accountd, daemon);
}

/* Twenty other events changed elsewhere while the road is sent. */
static void
test_elsewhere(void)
{
	static char events[1U << 16];
	static char names[20][16];
	const char *want[64];
	static char others[20][32];
	char change[256];
	char home[256];
	struct ol_watch *watch;
	struct sent sent;
	struct lines lines;
	pid_t accountd;
	pid_t daemon;
	size_t count;
	size_t used;
	size_t at;
	unsigned n;

	printf("== test_elsewhere\n");
	(void)snprintf(events, sizeof(events), "%s", road_events());
	used = strlen(events);
	for (n = 0U; n < 20U; n++) {
		if (google != 0)
			(void)snprintf(events + used, sizeof(events) - used,
				       ",{\"id\":\"x%u\",\"status\":\"confirmed\",\"summary\":\"Other%02u\",\"iCalUID\":\"x%u@google.com\","
				       "\"start\":{\"dateTime\":\"2027-03-01T%02u:00:00Z\",\"timeZone\":\"UTC\"},"
				       "\"end\":{\"dateTime\":\"2027-03-01T%02u:30:00Z\",\"timeZone\":\"UTC\"}," GOOGLE_MINE "}", n, n, n, n, n);
		else
			(void)snprintf(events + used, sizeof(events) - used,
			       ",{\"id\":\"x%u\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Other%02u\",\"location\":\"\","
			       "\"zone\":\"UTC\",\"start\":\"2027-03-01T%02u:00:00\",\"end\":\"2027-03-01T%02u:30:00\","
			       "\"fields\":{\"body\":{\"contentType\":\"text\",\"content\":\"\"}}}", n, n, n, n);
		used = strlen(events);
	}
	setup(home, sizeof(home), events, "", &watch, &accountd, &daemon);
	stop_daemon(daemon);
	memset(&sent, 0, sizeof(sent));
	road_operations(home, &sent);
	daemon = start_daemon(home, daemon_path);
	for (n = 0U; n < 20U; n++) {
		(void)snprintf(names[n], sizeof(names[n]), "Changed%02u", n);
		if (google != 0)
			(void)snprintf(change, sizeof(change), "{\"op\":\"event_patch\",\"calendar\":\"user@example.com\",\"id\":\"x%u\",\"patch\":{\"summary\":\"%.15s\"}}", n, names[n]);
		else
			(void)snprintf(change, sizeof(change), "{\"op\":\"event_set\",\"id\":\"x%u\",\"set\":{\"subject\":\"%.15s\"}}", n, names[n]);
		ctrl_post("/change", change);
		sleep_ms(20);
	}
	count = sizeof(road_lines) / sizeof(road_lines[0]);
	for (at = 0; at < count; at++)
		want[at] = road_lines[at];
	for (n = 0U; n < 20U; n++) {
		(void)snprintf(others[n], sizeof(others[n]), "Changed%02u|03-01T%02u:00", n, n);
		want[count++] = others[n];
	}
	memset(&lines, 0, sizeof(lines));
	for (at = 0; at < count; at++)
		(void)snprintf(lines.text[at], sizeof(lines.text[at]), "%s", want[at]);
	lines.count = count;
	lines_sort(&lines);
	for (at = 0; at < count; at++)
		want[at] = lines.text[at];
	CHECK(wait_road(home, &sent, want, count, 120000));
	road_check(home, &sent, want, count);
	CHECK(mail_total() == 2U);
	teardown(watch, accountd, daemon);
}

/* The most memory the daemon has held, in KiB; 0: not known. */
static unsigned long
memory_peak(
	pid_t pid)
{
	char path[64];
	char line[128];
	unsigned long peak;
	FILE *file;

	(void)snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
	file = fopen(path, "r");
	if (file == NULL)
		return 0UL;
	peak = 0UL;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (sscanf(line, "VmHWM: %lu kB", &peak) == 1)
			break;
	}
	(void)fclose(file);
	return peak;
}

/* A thousand new events. */
static void
test_thousand(void)
{
	char home[256];
	char title[32];
	char start[32];
	char end[32];
	char directory[512];
	char uuid[37];
	static char stats[1U << 22];
	struct ca_view *view;
	struct ce_event event;
	struct ce_changes changes;
	struct mj_value *root;
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;
	int64_t created;
	int64_t began;
	unsigned long peak;
	unsigned long now;
	unsigned n;

	printf("== test_thousand\n");
	setup(home, sizeof(home), SINGLE("s1", "Dentist", "2027-01-22", "15", ""), "", &watch, &accountd, &daemon);
	stop_daemon(daemon);
	view = view_read(home);
	CHECK(view != NULL && view->count >= 1U);
	account_path(home, "", directory, sizeof(directory));
	for (n = 0U; view != NULL && n < 1000U; n++) {
		memset(&event, 0, sizeof(event));
		(void)snprintf(title, sizeof(title), "Many%04u", n);
		(void)snprintf(start, sizeof(start), "202703%02uT%02u0000", 1U + n / 40U, n % 20U);
		(void)snprintf(end, sizeof(end), "202703%02uT%02u3000", 1U + n / 40U, n % 20U);
		event.title = title;
		when_make(start, &event.start);
		when_make(end, &event.end);
		CHECK(ce_change_create(view->calendars[0].info.stream, &event, NULL, NULL, &changes) == 0);
		CHECK(ol_incoming_put(directory, &changes.change[0], -1, uuid) == 0);
		ce_changes_clear(&changes);
	}
	ca_view_free(view);

	began = clock_ms();
	daemon = start_daemon(home, daemon_path);
	peak = 0UL;
	created = 0;
	while (clock_ms() - began < 600000) {
		now = memory_peak(daemon);
		if (now > peak)
			peak = now;
		CHECK(ctrl_request("GET", "/stats", "", stats, sizeof(stats)) == 0);
		root = NULL;
		if (ol_json_parse(stats, strlen(stats), &root) == 0)
			(void)ol_json_integer(root, "created", &created);
		mj_free(root);
		if (created >= 1000 && queue_count(home) == 0U)
			break;
		sleep_ms(500);
	}
	printf("  %lld created in %lld ms, the daemon's peak %lu KiB\n", (long long)created, (long long)(clock_ms() - began), peak);
	CHECK(created == 1000);
	CHECK(queue_count(home) == 0U);
	CHECK(peak != 0UL && peak <= 64UL * 1024UL);
	teardown(watch, accountd, daemon);
}

/* The calendars the service lets be edited can be written. */
static void
test_writes(void)
{
	char home[256];
	struct ca_view *view;
	struct ol_watch *watch;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int64_t start;
	size_t at;
	int main_writes;
	int holiday_writes;

	printf("== test_writes\n");
	home_new(home, sizeof(home));
	if (google != 0)
		load(GOOGLE_MAIN_CALENDAR "," GOOGLE_HOLIDAY_CALENDAR, GOOGLE_SINGLE("s1", "Dentist", "2027-01-22", "15", GOOGLE_MINE), "");
	else
		load(MAIN_CALENDAR "," HOLIDAY_CALENDAR, SINGLE("s1", "Dentist", "2027-01-22", "15", ""), "");
	accountd = start_accountd(home);
	daemon = start_daemon(home, old_daemon_path);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", 20000));
	view = view_read(home);
	CHECK(view != NULL && view->count == 2U);
	for (at = 0; view != NULL && at < view->count; at++)
		CHECK(view->calendars[at].info.can_write == 0);
	ca_view_free(view);
	stop_daemon(daemon);

	/* This build's first list lets the calendar that can be edited be written. */
	daemon = start_daemon(home, daemon_path);
	start = clock_ms();
	main_writes = 0;
	holiday_writes = 1;
	while (clock_ms() - start < 20000) {
		view = view_read(home);
		for (at = 0; view != NULL && at < view->count; at++) {
			if (strcmp(view->calendars[at].info.name, "Calendar") == 0)
				main_writes = view->calendars[at].info.can_write;
			else
				holiday_writes = view->calendars[at].info.can_write;
		}
		ca_view_free(view);
		if (main_writes != 0)
			break;
		sleep_ms(100);
	}
	CHECK(main_writes == 1);
	CHECK(holiday_writes == 0);

	/* And a change reaches the service. */
	memset(&sent, 0, sizeof(sent));
	app_edit(home, "Dentist", CE_REACH_ALL, NULL, "Dentist2", NULL, NULL, 0, &sent);
	take(watch);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	CHECK(write_count("patch", "patches") == 1U);

	/* The build that only looks again: what waits is refused, not sent. */
	stop_daemon(daemon);
	memset(&sent, 0, sizeof(sent));
	app_edit(home, "Dentist2", CE_REACH_ALL, NULL, "Dentist3", NULL, NULL, 0, &sent);
	app_create(home, "Lunch", "20270121T120000", "20270121T130000", NULL, &sent);
	daemon = start_daemon(home, old_daemon_path);
	CHECK(wait_blocked(home, sent.uuid[0], "refused", 30000));
	CHECK(wait_blocked(home, sent.uuid[1], "refused", 30000));
	CHECK(write_count("patch", "patches") == 1U);
	CHECK(write_count("insert", "bodies") == 0U);
	teardown(watch, accountd, daemon);
}

int
main(
	int argc,
	char **argv)
{
	if (argc != 9) {
		printf("usage: %s daemon old-daemon accountd work port control ca service\n", argv[0]);
		return 2;
	}
	daemon_path = argv[1];
	old_daemon_path = argv[2];
	accountd_path = argv[3];
	work_path = argv[4];
	server_port = (unsigned)atoi(argv[5]);
	control_port = (unsigned)atoi(argv[6]);
	ca_path = argv[7];
	google = strcmp(argv[8], "google") == 0;
	(void)signal(SIGPIPE, SIG_IGN);
	setvbuf(stdout, NULL, _IOLBF, 0);

	if (google == 0) {
		test_answers();
		test_unknown();
		test_declined();
	}
	test_road();
	test_killed();
	test_flaky();
	test_elsewhere();
	if (google == 0)
		test_thousand();
	test_writes();

	if (failures != 0) {
		printf("calendarsync-all-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-all-test: PASS\n");
	return 0;
}
