/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync and a Google account: the list of calendars and
 * the events of each (calendarsync/google.c, google-read.c), against a fake
 * Google Calendar (tests/online-fake/gcal.py) and a fake account daemon.
 *
 * The test is the worker of one account: it gives the code the session, the
 * table and the connection the daemon would, runs the reading the way a round
 * does, and reads the table with the reader Calendar uses
 * (calendar/account-read.c).  The lines a range of days shows are compared
 * with the lines expected by hand.
 */

#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/calendarsync/google.h"

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/core/change.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#include <arpa/inet.h>
#include <errno.h>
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
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define ID_G		"33333333333333333333333333333333"
#define LINE_G		ID_G "\t3\t2\t0\tuser@example.com\tUser\ttoken-g\t3600\n"

/* The day the reading is told it is: 2027-01-10. */
#define NOW_JAN		1799539200LL

/* January 2027, and the whole of the days the reading may hold. */
#define MONTH_FROM	1798761600LL
#define MONTH_TO	1801440000LL
#define WIDE_FROM	1735689600LL		/* 2025-01-01 */
#define WIDE_TO		1893456000LL		/* 2030-01-01 */

#define MAIN_ID		"user@example.com"
#define HOLIDAY_ID	"ja.japanese#holiday@group.v.calendar.google.com"

#define MAIN_CALENDAR \
	"{\"id\":\"" MAIN_ID "\",\"summary\":\"Me\",\"primary\":true,\"accessRole\":\"owner\",\"selected\":true," \
	"\"backgroundColor\":\"#112233\",\"timeZone\":\"Asia/Tokyo\"," \
	"\"defaultReminders\":[{\"method\":\"popup\",\"minutes\":10}]}"
#define HOLIDAY_CALENDAR \
	"{\"id\":\"" HOLIDAY_ID "\",\"summary\":\"Holidays\",\"accessRole\":\"reader\",\"selected\":true," \
	"\"backgroundColor\":\"#4caf6a\",\"timeZone\":\"Asia/Tokyo\"}"
#define BUSY_CALENDAR \
	"{\"id\":\"busy@example.com\",\"summary\":\"Busy\",\"accessRole\":\"freeBusyReader\"}"

#define TOKYO(day, clock) \
	"{\"dateTime\":\"" day "T" clock "+09:00\",\"timeZone\":\"Asia/Tokyo\"}"
#define NEW_YORK(day, clock) \
	"{\"dateTime\":\"" day "T" clock "-05:00\",\"timeZone\":\"America/New_York\"}"
#define DAY(day)	"{\"date\":\"" day "\"}"

#define TIMED(id, title, place, start, end) \
	"{\"id\":\"" id "\",\"status\":\"confirmed\",\"summary\":\"" title "\",\"location\":\"" place "\"," \
	"\"start\":" start ",\"end\":" end "}"

#define E_ALPHA(title) \
	TIMED("s1", title, "Room 1", TOKYO("2027-01-12", "09:00:00"), TOKYO("2027-01-12", "10:00:00"))
#define E_BRAVO \
	"{\"id\":\"s2\",\"status\":\"confirmed\",\"summary\":\"Bravo\",\"start\":" DAY("2027-01-15") ",\"end\":" DAY("2027-01-16") "}"
#define E_OLD \
	TIMED("old", "Old", "", TOKYO("2025-06-01", "10:00:00"), TOKYO("2025-06-01", "11:00:00"))
#define E_WEEKLY \
	"{\"id\":\"w1\",\"status\":\"confirmed\",\"summary\":\"Delta\",\"location\":\"Room W\"," \
	"\"recurrence\":[\"RRULE:FREQ=WEEKLY;UNTIL=20270131T235959Z;BYDAY=MO\"]," \
	"\"start\":" NEW_YORK("2027-01-04", "10:00:00") ",\"end\":" NEW_YORK("2027-01-04", "11:00:00") "}"
#define E_MOVED \
	"{\"id\":\"w1_20270118T150000Z\",\"status\":\"confirmed\",\"recurringEventId\":\"w1\"," \
	"\"originalStartTime\":" NEW_YORK("2027-01-18", "10:00:00") ",\"summary\":\"Delta moved\",\"location\":\"Room 2\"," \
	"\"start\":" NEW_YORK("2027-01-19", "12:00:00") ",\"end\":" NEW_YORK("2027-01-19", "13:00:00") "}"
#define E_CANCELLED(id, day) \
	"{\"id\":\"" id "\",\"status\":\"cancelled\",\"recurringEventId\":\"w1\"," \
	"\"originalStartTime\":" NEW_YORK(day, "10:00:00") "}"
#define E_HOLIDAY \
	"{\"id\":\"h1\",\"status\":\"confirmed\",\"summary\":\"Holiday\",\"start\":" DAY("2027-01-11") ",\"end\":" DAY("2027-01-12") "}"

#define BASE_MAIN	E_ALPHA("Alpha") "," E_BRAVO "," E_OLD "," E_WEEKLY "," E_MOVED "," E_CANCELLED("w1_20270125T150000Z", "2027-01-25")

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* One account's worker, as the daemon would give it to the code. */
struct ol_worker {
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_cancel *cancel;
	struct ol_account account;
	char home[512];
};

/* The lines a view shows, sorted. */
struct lines {
	char **text;
	size_t count;
	size_t room;
	const char *calendar;
};

static int failures;
static const char *accountd_path;
static const char *socket_directory;
static const char *ca_path;
static const char *work_path;
static unsigned server_port;
static unsigned control_port;
static struct ol_accounts *accounts;
static struct ol_service service;
static const char *service_hosts[1];
static char service_base[128];
static char service_host[64];
static pid_t accountd_pid;

static void do_check(int cond, int line, const char *text);
static void sleep_ms(int ms);
static int ctrl_request(const char *method, const char *path, const char *body, char *out, size_t room);
static void ctrl_post(const char *path, const char *body);
static void change(const char *format, ...);
static void load(const char *calendars, const char *main_events, const char *holiday_events, const char *options);
static void plan(const char *rules);
static struct mj_value *requests_read(void);
static void start_accountd(void);
static void stop_accountd(void);
static void worker_open(struct ol_worker *worker, const char *name);
static void worker_close(struct ol_worker *worker);
static void worker_again(struct ol_worker *worker);
static unsigned list_read(struct ol_worker *worker);
static int record_read(struct ol_worker *worker, const char *calendar_id, struct ce_calendar *calendar);
static unsigned events_read(struct ol_worker *worker, const char *calendar_id);
static void from_write(struct ol_worker *worker, const struct ce_calendar *calendar, const char *from);
static void sync_all(struct ol_worker *worker);
static char *table_dump(struct ol_worker *worker, const char *prefix);
static struct ce_item *item_read(struct ol_worker *worker, const char *calendar_id, const char *id);
static size_t items_count(struct ol_worker *worker, const char *calendar_id);
static void lines_read(struct ol_worker *worker, int64_t from, int64_t to, struct lines *lines);
static int line_add(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static int line_compare(const void *a, const void *b);
static void lines_free(struct lines *lines);
static void lines_check(struct ol_worker *worker, int64_t from, int64_t to, const char *const *expected, size_t count, int line);
static char *numbered_events(unsigned count, const char *extra);
static size_t requests_count(const char *member, const char *value);
static void test_list(void);
static void test_events(void);
static void test_resume(void);
static void test_changes(void);
static unsigned waiting_how(void *context, const struct ol_change *change);
static void series_edit(struct ol_worker *worker, const char *title);
static void test_waiting(void);
static void test_order(void);
static void test_expired(void);
static void test_answers(void);
static void test_large(void);

/* January 2027 of the base events: Delta is at 10:00 in New York, Alpha at 09:00 in Tokyo. */
static const char *const base_month[] = {
	"Holidays|Holiday||2027-01-11T00:00|2027-01-12T00:00",
	"Me|Alpha|Room 1|2027-01-12T00:00|2027-01-12T01:00",
	"Me|Bravo||2027-01-15T00:00|2027-01-16T00:00",
	"Me|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00",
	"Me|Delta|Room W|2027-01-04T15:00|2027-01-04T16:00",
	"Me|Delta|Room W|2027-01-11T15:00|2027-01-11T16:00"
};

#define COUNT(array)	(sizeof(array) / sizeof((array)[0]))

int
main(
	int argc,
	char **argv)
{
	if (argc != 7) {
		fprintf(stderr, "usage: %s ACCT_FAKE SOCKDIR CA PORT CTRL WORK\n", argv[0]);
		return 2;
	}
	accountd_path = argv[1];
	socket_directory = argv[2];
	ca_path = argv[3];
	server_port = (unsigned)atoi(argv[4]);
	control_port = (unsigned)atoi(argv[5]);
	work_path = argv[6];
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	openlog("calendarsync-google-test", LOG_PERROR, LOG_USER);

	/* The fake service as the daemon's table of addresses would name it. */
	(void)snprintf(service_base, sizeof(service_base), "https://127.0.0.1:%u/calendar/v3", server_port);
	(void)snprintf(service_host, sizeof(service_host), "127.0.0.1:%u", server_port);
	service_hosts[0] = service_host;
	service.service = KL_ONLINE_SERVICE_GOOGLE;
	service.base = service_base;
	service.hosts = service_hosts;
	service.host_count = 1U;
	service.ca_file = ca_path;
	service.name = OL_NAME_USER;

	start_accountd();

	test_list();
	test_events();
	test_resume();
	test_changes();
	test_waiting();
	test_order();
	test_expired();
	test_answers();
	test_large();

	stop_accountd();
	closelog();

	if (failures != 0) {
		printf("calendarsync-google-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-google-test: PASS\n");
	return 0;
}

struct ol_db *
ol_worker_db(
	struct ol_worker *worker)
{
	return worker->db;
}

struct ol_queue *
ol_worker_queue(
	struct ol_worker *worker)
{
	return worker->queue;
}

struct ol_session *
ol_worker_session(
	struct ol_worker *worker)
{
	return worker->session;
}

struct ol_http *
ol_worker_http(
	struct ol_worker *worker)
{
	return worker->http;
}

/* The writing side asks for another reading; this test reads by itself. */
void
ol_worker_wake(
	struct ol_worker *worker,
	const char *stream)
{
	(void)worker;
	(void)stream;
}

struct ol_cancel *
ol_worker_cancel(
	struct ol_worker *worker)
{
	return worker->cancel;
}

const struct ol_account *
ol_worker_account(
	const struct ol_worker *worker)
{
	return &worker->account;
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

/* Gives the fake service its calendars and events, and clears its plan. */
static void
load(
	const char *calendars,
	const char *main_events,
	const char *holiday_events,
	const char *options)
{
	size_t room;
	char *body;

	room = strlen(calendars) + strlen(main_events) + strlen(holiday_events) + strlen(options) + 256U;
	body = malloc(room);
	(void)snprintf(body, room,
		       "{\"op\":\"load\",\"data\":{\"calendars\":[%s],\"events\":{\"" MAIN_ID "\":[%s],\"" HOLIDAY_ID "\":[%s]}%s}}",
		       calendars, main_events, holiday_events, options);
	ctrl_post("/change", body);
	free(body);
	plan("");
	ctrl_post("/tokens", "{\"require_auth\":true,\"reject\":[]}");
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

/* What the requests asked since the last load or forgetting; the caller's. */
static struct mj_value *
requests_read(void)
{
	static char data[1U << 20];
	struct mj_value *root;

	CHECK(ctrl_request("GET", "/data", "", data, sizeof(data)) == 0);
	root = NULL;
	CHECK(ol_json_parse(data, strlen(data), &root) == 0);
	return root;
}

/* Starts the account daemon and waits until it told its accounts. */
static void
start_accountd(void)
{
	static struct ol_account list[4];
	char socket_path[512];
	char file_path[512];
	struct stat status;
	FILE *file;
	int known;
	int tries;

	(void)snprintf(socket_path, sizeof(socket_path), "%s/acct.sock", socket_directory);
	(void)snprintf(file_path, sizeof(file_path), "%s/accounts.txt", socket_directory);
	file = fopen(file_path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	(void)fputs(LINE_G, file);
	(void)fclose(file);
	(void)setenv("KL_ACCOUNTD_SOCKET", socket_path, 1);
	accountd_pid = fork();
	if (accountd_pid == 0) {
		execl(accountd_path, accountd_path, "-s", socket_path, "-f", file_path, (char *)NULL);
		_exit(127);
	}
	for (tries = 0; tries < 200; tries++) {
		if (stat(socket_path, &status) == 0)
			break;
		sleep_ms(10);
	}
	CHECK(ol_accounts_open(NULL, NULL, &accounts) == 0);
	known = 0;
	for (tries = 0; tries < 500 && known == 0; tries++) {
		(void)ol_accounts_copy(accounts, 0U, list, 4U, &known);
		sleep_ms(10);
	}
	CHECK(known == 1);
}

static void
stop_accountd(void)
{
	int status;

	ol_accounts_close(accounts);
	if (accountd_pid > 0) {
		(void)kill(accountd_pid, SIGTERM);
		(void)waitpid(accountd_pid, &status, 0);
	}
}

/* Makes a worker with a table of its own. */
static void
worker_open(
	struct ol_worker *worker,
	const char *name)
{
	struct ol_session_options options;
	struct ol_queue_ops operations;
	char path[600];
	unsigned damaged;

	memset(worker, 0, sizeof(*worker));
	(void)snprintf(worker->account.id, sizeof(worker->account.id), "%s", ID_G);
	worker->account.service = KL_ONLINE_SERVICE_GOOGLE;
	(void)snprintf(worker->home, sizeof(worker->home), "%s/%s", work_path, name);
	CHECK(mkdir(worker->home, 0700) == 0);
	(void)snprintf(path, sizeof(path), "%s/data.db", worker->home);
	damaged = 0U;
	CHECK(ol_db_open(path, OL_DB_WRITE, &worker->db, &damaged) == 0);
	memset(&operations, 0, sizeof(operations));
	operations.how = waiting_how;
	CHECK(ol_queue_open(worker->db, worker->home, 0U, &operations, NULL, &worker->queue) == 0);
	CHECK(ol_cancel_new(&worker->cancel) == 0);
	CHECK(ol_http_open(ca_path, &worker->http) == 0);
	memset(&options, 0, sizeof(options));
	options.accounts = accounts;
	options.id = ID_G;
	options.use = KL_ONLINE_USE_CALENDAR;
	options.service = &service;
	CHECK(ol_session_open(&options, &worker->session) == 0);
}

static void
worker_close(
	struct ol_worker *worker)
{
	ol_session_close(worker->session);
	ol_http_close(worker->http);
	ol_cancel_free(worker->cancel);
	ol_queue_close(worker->queue);
	ol_db_close(worker->db);
}

/* A later round: the waits the session kept are over. */
static void
worker_again(
	struct ol_worker *worker)
{
	struct ol_session_options options;

	ol_session_close(worker->session);
	memset(&options, 0, sizeof(options));
	options.accounts = accounts;
	options.id = ID_G;
	options.use = KL_ONLINE_USE_CALENDAR;
	options.service = &service;
	CHECK(ol_session_open(&options, &worker->session) == 0);
}

/* Reads the list of calendars into the table, as a round does. */
static unsigned
list_read(
	struct ol_worker *worker)
{
	const struct cs_service *row;
	struct ol_outcome outcome;
	struct cs_found found;
	unsigned kind;

	row = gc_service();
	memset(&found, 0, sizeof(found));
	memset(&outcome, 0, sizeof(outcome));
	row->calendars(worker, service_base, &found, &outcome);
	kind = outcome.kind;
	if (kind == OL_DONE)
		CHECK(cs_calendars_put(worker->db, &found, row->writes, NOW_JAN) == 0);
	else
		CHECK(found.count == 0U);
	cs_calendars_free(found.calendars, found.count);
	ol_outcome_clear(&outcome);
	return kind;
}

static int
record_read(
	struct ol_worker *worker,
	const char *calendar_id,
	struct ce_calendar *calendar)
{
	char stream[CE_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	int error;

	memset(calendar, 0, sizeof(*calendar));
	(void)ce_stream_of(calendar_id, stream);
	(void)snprintf(key, sizeof(key), "k/cal/%s", stream);
	value = NULL;
	error = ol_db_get(worker->db, key, &value, &length);
	if (error != 0)
		return error;
	error = ce_calendar_read(value, length, calendar);
	free(value);
	return error;
}

/* Reads the events of one calendar, as a round does, and gives the outcome's kind. */
static unsigned
events_read(
	struct ol_worker *worker,
	const char *calendar_id)
{
	const struct cs_service *row;
	struct ce_calendar calendar;
	struct cs_stream stream;
	struct ol_outcome outcome;
	char scope[64];
	char from[9];
	char to[9];
	unsigned kind;
	int again;
	int error;

	row = gc_service();
	error = record_read(worker, calendar_id, &calendar);
	CHECK(error == 0);
	if (error != 0)
		return OL_FAILED;
	memset(&stream, 0, sizeof(stream));
	stream.worker = worker;
	stream.base = service_base;
	stream.calendar = &calendar;
	stream.now = NOW_JAN;
	CHECK(row->scope(&calendar, NOW_JAN, scope, sizeof(scope), from, to) == 0);
	memset(&outcome, 0, sizeof(outcome));
	again = 0;
	error = ol_sync_run(worker->db, NULL, calendar.stream, scope, row->page, &stream, NULL, &again, &outcome);
	kind = outcome.kind;
	if (kind == OL_DONE)
		CHECK(error == 0);
	ol_outcome_clear(&outcome);
	if (kind == OL_DONE && strcmp(calendar.from, from) != 0)
		from_write(worker, &calendar, from);
	ce_calendar_clear(&calendar);
	return kind;
}

/* Keeps the first day in the record, as a round does at the end of a reading. */
static void
from_write(
	struct ol_worker *worker,
	const struct ce_calendar *calendar,
	const char *from)
{
	struct ce_calendar record;
	struct ol_batch *batch;
	char key[OL_DB_KEY_MAX + 1U];
	char *text;
	size_t length;

	CHECK(record_read(worker, calendar->id, &record) == 0);
	(void)snprintf(record.from, sizeof(record.from), "%s", from);
	text = NULL;
	CHECK(ce_calendar_write(&record, &text, &length) == 0);
	(void)snprintf(key, sizeof(key), "k/cal/%s", record.stream);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, key, text, length) == 0);
	CHECK(ol_db_commit(worker->db, batch) == 0);
	ol_batch_free(batch);
	free(text);
	ce_calendar_clear(&record);
}

/* The list and the events of every calendar, all of which succeed. */
static void
sync_all(
	struct ol_worker *worker)
{
	struct ce_calendar *calendars;
	size_t count;
	size_t at;

	CHECK(list_read(worker) == OL_DONE);
	calendars = NULL;
	count = 0U;
	CHECK(cs_calendars_read(worker->db, &calendars, &count) == 0);
	for (at = 0; at < count; at++)
		CHECK(events_read(worker, calendars[at].id) == OL_DONE);
	cs_calendars_free(calendars, count);
}

/* Every key and value under a prefix, for comparing the table. */
static char *
table_dump(
	struct ol_worker *worker,
	const char *prefix)
{
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	const char *previous;
	char *text;
	void *value;
	size_t used;
	size_t room;
	size_t length;
	int error;

	room = 4096U;
	used = 0U;
	text = calloc(1U, room);
	previous = NULL;
	for (;;) {
		error = ol_db_next(worker->db, prefix, previous, key, sizeof(key));
		if (error != 0)
			break;
		(void)snprintf(after, sizeof(after), "%s", key);
		previous = after;
		value = NULL;
		if (ol_db_get(worker->db, key, &value, &length) != 0)
			continue;
		while (used + strlen(key) + length + 8U > room) {
			room *= 2U;
			text = realloc(text, room);
		}
		used += (size_t)snprintf(text + used, room - used, "%s=%s\n", key, (const char *)value);
		free(value);
	}
	return text;
}

/* The item of one id in a calendar's table, or NULL; the caller's. */
static struct ce_item *
item_read(
	struct ol_worker *worker,
	const char *calendar_id,
	const char *id)
{
	struct ce_item *item;
	char stream[CE_STREAM_ROOM];
	char short_id[CE_ITEM_ID_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	size_t length;
	int gone;

	(void)ce_stream_of(calendar_id, stream);
	CHECK(ce_item_id(id, short_id) == 0);
	CHECK(ol_key(key, sizeof(key), stream, short_id) == 0);
	value = NULL;
	gone = 0;
	if (ol_item_get(worker->db, key, &value, &length, &gone) != 0)
		return NULL;
	item = NULL;
	CHECK(ce_item_read(value, length, &item) == 0);
	free(value);
	return item;
}

static size_t
items_count(
	struct ol_worker *worker,
	const char *calendar_id)
{
	char stream[CE_STREAM_ROOM];
	char prefix[OL_DB_KEY_MAX + 1U];

	(void)ce_stream_of(calendar_id, stream);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	return ol_db_count(worker->db, prefix);
}

/* The lines of every calendar's events between two instants. */
static void
lines_read(
	struct ol_worker *worker,
	int64_t from,
	int64_t to,
	struct lines *lines)
{
	struct ol_card card;
	struct ca_reader *reader;
	struct ca_view *view;
	struct ca_calendar *calendar;
	unsigned partly;
	size_t at;
	size_t event;

	memset(lines, 0, sizeof(*lines));
	memset(&card, 0, sizeof(card));
	(void)snprintf(card.id, sizeof(card.id), "%s", ID_G);
	card.service = KL_ONLINE_SERVICE_GOOGLE;
	(void)snprintf(card.address, sizeof(card.address), "%s", "user@example.com");
	reader = NULL;
	CHECK(ca_reader_open(worker->home, &card, &reader) == 0);
	if (reader == NULL)
		return;
	view = NULL;
	CHECK(ca_reader_read(reader, &view) == 0);
	ca_reader_close(reader);
	if (view == NULL)
		return;
	CHECK(view->unreadable == 0U);
	for (at = 0; at < view->count; at++) {
		calendar = &view->calendars[at];
		lines->calendar = calendar->info.name != NULL ? calendar->info.name : "";
		for (event = 0; event < calendar->count; event++) {
			partly = 0U;
			CHECK(ce_group_each(calendar->events[event].group, from, to, ce_zone_utc(), line_add, lines, &partly) == 0);
		}
	}
	ca_view_free(view);
	if (lines->count != 0U)
		qsort(lines->text, lines->count, sizeof(*lines->text), line_compare);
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
	char start_text[32];
	char end_text[32];
	char line[512];
	time_t seconds;

	lines = context;
	seconds = (time_t)turn->instant;
	(void)gmtime_r(&seconds, &clock);
	(void)strftime(start_text, sizeof(start_text), "%Y-%m-%dT%H:%M", &clock);
	seconds = (time_t)end;
	(void)gmtime_r(&seconds, &clock);
	(void)strftime(end_text, sizeof(end_text), "%Y-%m-%dT%H:%M", &clock);
	(void)snprintf(line, sizeof(line), "%s|%s|%s|%s|%s", lines->calendar,
		       event->title != NULL ? event->title : "", event->place != NULL ? event->place : "", start_text, end_text);
	if (lines->count == lines->room) {
		lines->room = lines->room * 2U + 64U;
		lines->text = realloc(lines->text, lines->room * sizeof(*lines->text));
	}
	lines->text[lines->count] = strdup(line);
	lines->count++;
	return 0;
}

static int
line_compare(
	const void *a,
	const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

static void
lines_free(
	struct lines *lines)
{
	size_t at;

	for (at = 0; at < lines->count; at++)
		free(lines->text[at]);
	free(lines->text);
}

/* Checks the lines of a range; a difference shows the lines there are. */
static void
lines_check(
	struct ol_worker *worker,
	int64_t from,
	int64_t to,
	const char *const *expected,
	size_t count,
	int line)
{
	struct lines lines;
	size_t at;
	int same;

	lines_read(worker, from, to, &lines);
	same = lines.count == count;
	for (at = 0; same && at < count; at++) {
		if (strcmp(lines.text[at], expected[at]) != 0)
			same = 0;
	}
	if (!same) {
		do_check(0, line, "the lines of the range");
		for (at = 0; at < lines.count; at++)
			printf("  line %zu: %s\n", at, lines.text[at]);
	}
	lines_free(&lines);
}

/* A series with a moved and a removed turn, events of a day, and a calendar with '#'. */
static void
test_events(void)
{
	struct ol_worker worker;
	struct ce_calendar record;
	struct ce_item *item;
	struct lines lines;
	size_t at;
	int old;

	printf("== test_events\n");
	load(MAIN_CALENDAR "," HOLIDAY_CALENDAR, BASE_MAIN, E_HOLIDAY, "");
	worker_open(&worker, "events");
	sync_all(&worker);

	lines_check(&worker, MONTH_FROM, MONTH_TO, base_month, COUNT(base_month), __LINE__);

	/* Nothing that ended before the first day, which the record keeps. */
	lines_read(&worker, WIDE_FROM, WIDE_TO, &lines);
	old = 0;
	for (at = 0; at < lines.count; at++) {
		if (strstr(lines.text[at], "|Old|") != NULL)
			old = 1;
	}
	CHECK(old == 0);
	lines_free(&lines);
	CHECK(record_read(&worker, MAIN_ID, &record) == 0);
	CHECK(strcmp(record.from, "20260101") == 0 && record.to[0] == '\0');
	CHECK(record.can_write == 0 && record.first == 1 && record.mode == CE_MODE_DELTA);
	ce_calendar_clear(&record);

	/* The removed turn is kept, named on the series' clock. */
	item = item_read(&worker, MAIN_ID, "w1_20270125T150000Z");
	CHECK(item != NULL && item->kind == CE_ITEM_GONE && strcmp(item->event->original, "20270125T100000") == 0);
	ce_item_free(item);
	worker_close(&worker);
}

/* Events "e00" and on, one an hour from the first of January 2027, each with extra members. */
static char *
numbered_events(
	unsigned count,
	const char *extra)
{
	char *text;
	size_t room;
	size_t used;
	unsigned at;

	room = (size_t)count * (strlen(extra) + 256U) + 1U;
	text = calloc(1U, room);
	used = 0U;
	for (at = 0; at < count; at++) {
		used += (size_t)snprintf(text + used, room - used,
					 "%s{\"id\":\"e%02u\",\"status\":\"confirmed\",\"summary\":\"E%02u\","
					 "\"start\":{\"dateTime\":\"2027-01-%02uT%02u:00:00Z\"},"
					 "\"end\":{\"dateTime\":\"2027-01-%02uT%02u:30:00Z\"}%s}",
					 at == 0U ? "" : ",", at, at, 1U + at / 24U, at % 24U, 1U + at / 24U, at % 24U, extra);
	}
	return text;
}

/* How many requests since the last forgetting have a member of a value. */
static size_t
requests_count(
	const char *member,
	const char *value)
{
	struct mj_value *root;
	struct mj_value *requests;
	struct mj_value *request;
	struct mj_value *found;
	size_t count;

	root = requests_read();
	if (root == NULL)
		return 0U;
	requests = mj_get(root, "requests");
	count = 0U;
	for (request = requests != NULL ? requests->child : NULL; request != NULL; request = request->next) {
		found = mj_get(request, member);
		if (found != NULL && found->text != NULL && strcmp(found->text, value) == 0)
			count++;
	}
	mj_free(root);
	return count;
}

/* The calendars of the list: the main one first, at most 200, and a failed list changes nothing. */
static void
test_list(void)
{
	struct ol_worker worker;
	struct ce_calendar *calendars;
	char *many;
	char *before;
	char *after;
	size_t used;
	size_t count;
	unsigned at;

	printf("== test_list\n");
	load(HOLIDAY_CALENDAR "," MAIN_CALENDAR "," BUSY_CALENDAR, "", "", "");
	worker_open(&worker, "list");
	CHECK(list_read(&worker) == OL_DONE);
	calendars = NULL;
	count = 0U;
	CHECK(cs_calendars_read(worker.db, &calendars, &count) == 0);
	CHECK(count == 2U);
	if (count == 2U) {
		CHECK(strcmp(calendars[0].name, "Me") == 0 && calendars[0].first == 1 && calendars[0].order == 0);
		CHECK(calendars[0].has_color == 1 && calendars[0].color == 0x112233U);
		CHECK(calendars[0].alarm_count == 1U && calendars[0].alarms[0] == 10);
		CHECK(calendars[0].can_write == 0 && calendars[1].can_write == 0);
		CHECK(strcmp(calendars[1].name, "Holidays") == 0 && calendars[1].order == 1);
		CHECK(calendars[1].color == 0x4caf6aU && calendars[1].alarm_count == 0U);
	}
	cs_calendars_free(calendars, count);

	/* Three hundred on two pages give the first two hundred. */
	many = calloc(1U, 64U * 1024U);
	used = 0U;
	for (at = 0; at < 300U; at++) {
		used += (size_t)snprintf(many + used, 64U * 1024U - used,
					 "%s{\"id\":\"c%03u\",\"summary\":\"N%u\",\"accessRole\":\"reader\"}",
					 at == 0U ? "" : ",", at, at);
	}
	load(many, "", "", ",\"list_page\":150");
	worker_close(&worker);
	worker_open(&worker, "many");
	CHECK(list_read(&worker) == OL_DONE);
	CHECK(requests_count("kind", "list") == 2U);
	CHECK(cs_calendars_read(worker.db, &calendars, &count) == 0);
	CHECK(count == 200U);
	cs_calendars_free(calendars, count);
	free(many);

	/* A page that fails, or comes without its items, leaves the table as it was. */
	before = table_dump(&worker, "k/");
	change("{\"op\":\"set\",\"key\":\"list_page\",\"value\":100}");
	plan("{\"path\":\"/calendarList$\",\"from\":2,\"count\":null,\"do\":{\"status\":500,\"reason\":\"backendError\",\"retry_after\":120}}");
	CHECK(list_read(&worker) == OL_SERVER);
	after = table_dump(&worker, "k/");
	CHECK(strcmp(before, after) == 0);
	free(after);
	worker_again(&worker);
	plan("");
	change("{\"op\":\"set\",\"key\":\"drop_list_items\",\"value\":2}");
	CHECK(list_read(&worker) == OL_BROKEN);
	after = table_dump(&worker, "k/");
	CHECK(strcmp(before, after) == 0);
	free(after);
	free(before);
	worker_close(&worker);
}

/* A reading that fails half way goes on where it stopped; a change made meanwhile comes next time. */
static void
test_resume(void)
{
	struct ol_worker worker;
	struct ce_item *item;
	char *events;

	printf("== test_resume\n");
	events = numbered_events(45U, "");
	load(MAIN_CALENDAR, events, "", ",\"page\":10");
	free(events);
	worker_open(&worker, "resume");
	CHECK(list_read(&worker) == OL_DONE);
	plan("{\"path\":\"/events$\",\"from\":3,\"count\":null,\"do\":{\"status\":500,\"reason\":\"backendError\",\"retry_after\":120}}");
	CHECK(events_read(&worker, MAIN_ID) == OL_SERVER);
	CHECK(items_count(&worker, MAIN_ID) == 20U);
	change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":{\"id\":\"e00\",\"status\":\"confirmed\","
	       "\"summary\":\"E00 changed\",\"start\":{\"dateTime\":\"2027-01-01T00:00:00Z\"},\"end\":{\"dateTime\":\"2027-01-01T00:30:00Z\"}}}");
	worker_again(&worker);
	plan("");
	change("{\"op\":\"forget_requests\"}");
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	CHECK(items_count(&worker, MAIN_ID) == 45U);
	CHECK(requests_count("page", "false") == 0U);
	item = item_read(&worker, MAIN_ID, "e00");
	CHECK(item != NULL && strcmp(item->event->title, "E00") == 0);
	ce_item_free(item);
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	item = item_read(&worker, MAIN_ID, "e00");
	CHECK(item != NULL && strcmp(item->event->title, "E00 changed") == 0);
	ce_item_free(item);
	CHECK(items_count(&worker, MAIN_ID) == 45U);
	worker_close(&worker);
}

/* Events added, changed and removed, a series removed, and events that ended before the first day. */
static void
test_changes(void)
{
	static const char *const after_changes[] = {
		"Holidays|Holiday||2027-01-11T00:00|2027-01-12T00:00",
		"Me|Alpha2|Room 1|2027-01-12T00:00|2027-01-12T01:00",
		"Me|Echo|Room 1|2027-01-13T00:00|2027-01-13T01:00"
	};
	struct ol_worker worker;
	struct ce_item *item;
	char name[32];
	unsigned late;

	printf("== test_changes\n");
	for (late = 0; late < 2U; late++) {
		load(MAIN_CALENDAR "," HOLIDAY_CALENDAR, BASE_MAIN, E_HOLIDAY, late != 0U ? "" : ",\"late_min\":false");
		(void)snprintf(name, sizeof(name), "changes%u", late);
		worker_open(&worker, name);
		sync_all(&worker);

		/* An event that ended before the first day does not come in. */
		change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":"
		       TIMED("old2", "Old", "", TOKYO("2025-03-01", "10:00:00"), TOKYO("2025-03-01", "11:00:00")) "}");
		CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
		CHECK(item_read(&worker, MAIN_ID, "old2") == NULL);

		/* Added, changed, removed, and a series removed with its turns. */
		change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":"
		       TIMED("s4", "Echo", "Room 1", TOKYO("2027-01-13", "09:00:00"), TOKYO("2027-01-13", "10:00:00")) "}");
		change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":" E_ALPHA("Alpha2") "}");
		change("{\"op\":\"event_remove\",\"calendar\":\"" MAIN_ID "\",\"id\":\"s2\"}");
		change("{\"op\":\"event_remove\",\"calendar\":\"" MAIN_ID "\",\"id\":\"w1\"}");
		CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
		lines_check(&worker, MONTH_FROM, MONTH_TO, after_changes, COUNT(after_changes), __LINE__);
		CHECK(item_read(&worker, MAIN_ID, "w1") == NULL);
		CHECK(item_read(&worker, MAIN_ID, "w1_20270118T150000Z") == NULL);
		CHECK(item_read(&worker, MAIN_ID, "w1_20270125T150000Z") == NULL);
		CHECK(items_count(&worker, MAIN_ID) == 2U);

		/* One moved to before the first day goes, when the service tells it. */
		change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":"
		       TIMED("s4", "Echo", "Room 1", TOKYO("2025-03-01", "09:00:00"), TOKYO("2025-03-01", "10:00:00")) "}");
		CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
		item = item_read(&worker, MAIN_ID, "s4");
		CHECK((item == NULL) == (late != 0U));
		ce_item_free(item);
		worker_close(&worker);
	}
}

/* Tells the queue that sending again is harmless; nothing is sent. */
static unsigned
waiting_how(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_REPEAT;
}

/* Puts a new title of the weekly series into the queue, refused as a conflict. */
static void
series_edit(
	struct ol_worker *worker,
	const char *title)
{
	struct ol_change change;
	char stream[CE_STREAM_ROOM];
	char object[OL_DB_KEY_MAX + 1U];
	char patch[256];
	uint64_t seq;

	(void)ce_stream_of(MAIN_ID, stream);
	CHECK(ol_key(object, sizeof(object), stream, "w1") == 0);
	(void)snprintf(patch, sizeof(patch), "{\"v\":1,\"set\":{\"title\":\"%s\"},\"was\":{\"title\":\"Delta\"},\"tell\":0}", title);
	memset(&change, 0, sizeof(change));
	(void)snprintf(change.uuid, sizeof(change.uuid), "%s", "11111111-2222-4333-8444-555555555555");
	change.object = strdup(object);
	change.op = CE_OP_CHANGE;
	CHECK(ol_json_parse(patch, strlen(patch), &change.patch) == 0);
	CHECK(ol_queue_add(worker->queue, &change, &seq) == 0);
	ol_change_clear(&change);
	CHECK(ol_queue_hold(worker->queue, "conflict") == 0);
}

/*
 * A series removed while a change waits for it: its removed turn stays, so
 * that the series made anew leaves it out, and its changed turn goes, also
 * when the service calls that one cancelled now.
 */
static void
test_waiting(void)
{
	struct ol_worker worker;
	struct ol_card card;
	struct ca_reader *reader;
	struct ca_view *view;
	struct ce_item *item;
	const struct ce_group *mine;

	printf("== test_waiting\n");
	load(MAIN_CALENDAR "," HOLIDAY_CALENDAR, BASE_MAIN, E_HOLIDAY, "");
	worker_open(&worker, "waiting");
	sync_all(&worker);
	series_edit(&worker, "Delta mine");
	change("{\"op\":\"event_remove\",\"calendar\":\"" MAIN_ID "\",\"id\":\"w1\"}");
	change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":" E_CANCELLED("w1_20270118T150000Z", "2027-01-18") "}");
	change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":" E_CANCELLED("w1_20270125T150000Z", "2027-01-25") "}");
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	CHECK(item_read(&worker, MAIN_ID, "w1_20270118T150000Z") == NULL);
	item = item_read(&worker, MAIN_ID, "w1_20270125T150000Z");
	CHECK(item != NULL && item->kind == CE_ITEM_GONE && strcmp(item->event->original, "20270125T100000") == 0);
	ce_item_free(item);

	/* Calendar offers the series as the user meant it, without the removed turn. */
	memset(&card, 0, sizeof(card));
	(void)snprintf(card.id, sizeof(card.id), "%s", ID_G);
	card.service = KL_ONLINE_SERVICE_GOOGLE;
	reader = NULL;
	view = NULL;
	CHECK(ca_reader_open(worker.home, &card, &reader) == 0);
	CHECK(ca_reader_read(reader, &view) == 0);
	CHECK(view != NULL && view->refused_count == 1U && view->refused[0].gone == 1);
	mine = NULL;
	if (view != NULL && view->refused_count == 1U)
		mine = view->refused[0].mine;
	CHECK(mine != NULL && strcmp(mine->master->title, "Delta mine") == 0);
	CHECK(mine != NULL && mine->change_count == 0U);
	CHECK(mine != NULL && mine->gone_count == 1U && strcmp(mine->gone[0], "20270125T100000") == 0);
	ca_view_free(view);
	ca_reader_close(reader);
	worker_close(&worker);
}

/* A turn told on an earlier page than its master, and one told later, with the master in the table. */
static void
test_order(void)
{
	static const char *const first_month[] = {
		"Me|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00",
		"Me|Delta|Room W|2027-01-04T15:00|2027-01-04T16:00",
		"Me|Delta|Room W|2027-01-11T15:00|2027-01-11T16:00"
	};
	static const char *const later_month[] = {
		"Me|Delta late|Room 3|2027-01-11T18:00|2027-01-11T19:00",
		"Me|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00",
		"Me|Delta|Room W|2027-01-04T15:00|2027-01-04T16:00"
	};
	struct ol_worker worker;
	struct ce_item *item;

	printf("== test_order\n");
	load(MAIN_CALENDAR, E_MOVED "," E_CANCELLED("w1_20270125T150000Z", "2027-01-25") "," E_WEEKLY, "", ",\"page\":1");
	worker_open(&worker, "order");
	sync_all(&worker);
	lines_check(&worker, MONTH_FROM, MONTH_TO, first_month, COUNT(first_month), __LINE__);
	item = item_read(&worker, MAIN_ID, "w1_20270118T150000Z");
	CHECK(item != NULL && strcmp(item->event->original, "20270118T100000") == 0);
	ce_item_free(item);

	/* Its original start given in another zone is named on the clock of the table's master. */
	change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":{\"id\":\"w1_20270111T150000Z\","
	       "\"status\":\"confirmed\",\"recurringEventId\":\"w1\",\"originalStartTime\":{\"dateTime\":\"2027-01-11T15:00:00Z\"},"
	       "\"summary\":\"Delta late\",\"location\":\"Room 3\",\"start\":" NEW_YORK("2027-01-11", "13:00:00")
	       ",\"end\":" NEW_YORK("2027-01-11", "14:00:00") "}}");
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	item = item_read(&worker, MAIN_ID, "w1_20270111T150000Z");
	CHECK(item != NULL && strcmp(item->event->original, "20270111T100000") == 0);
	ce_item_free(item);
	lines_check(&worker, MONTH_FROM, MONTH_TO, later_month, COUNT(later_month), __LINE__);
	worker_close(&worker);
}

/* A sync token that expired: all is read again, and what was removed stays away. */
static void
test_expired(void)
{
	static const char *const after_expired[] = {
		"Holidays|Holiday||2027-01-11T00:00|2027-01-12T00:00",
		"Me|Bravo||2027-01-15T00:00|2027-01-16T00:00",
		"Me|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00",
		"Me|Delta|Room W|2027-01-04T15:00|2027-01-04T16:00"
	};
	struct ol_worker worker;

	printf("== test_expired\n");
	load(MAIN_CALENDAR "," HOLIDAY_CALENDAR, BASE_MAIN, E_HOLIDAY, "");
	worker_open(&worker, "expired");
	sync_all(&worker);
	change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":" E_CANCELLED("w1_20270111T150000Z", "2027-01-11") "}");
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	change("{\"op\":\"event_remove\",\"calendar\":\"" MAIN_ID "\",\"id\":\"s1\"}");
	change("{\"op\":\"expire_marks\"}");
	change("{\"op\":\"forget_requests\"}");
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	CHECK(requests_count("sync", "true") == 1U);
	CHECK(requests_count("min", "true") == 1U);
	lines_check(&worker, MONTH_FROM, MONTH_TO, after_expired, COUNT(after_expired), __LINE__);
	CHECK(item_read(&worker, MAIN_ID, "s1") == NULL);
	worker_close(&worker);
}

/* What each refusal means, a calendar that went and an answer with no way on. */
static void
test_answers(void)
{
	static const struct {
		const char *word;
		unsigned expected;
	} table[] = {
		{ "rateLimitExceeded", OL_WAIT },
		{ "userRateLimitExceeded", OL_WAIT },
		{ "quotaExceeded", OL_WAIT },
		{ "dailyLimitExceeded", OL_WAIT },
		{ "insufficientPermissions", OL_DENIED },
		{ "forbiddenForNonOrganizer", OL_REFUSED },
		{ "forbidden", OL_REFUSED }
	};
	struct ol_worker worker;
	struct ol_reply reply;
	char *before;
	char *after;
	unsigned kind;
	size_t at;

	printf("== test_answers\n");
	for (at = 0; at < COUNT(table); at++) {
		memset(&reply, 0, sizeof(reply));
		reply.status = 403;
		kind = gc_classify(NULL, &reply, table[at].word, strcmp(table[at].word, "insufficientPermissions") == 0 ? OL_DENIED : OL_FULL);
		CHECK(kind == table[at].expected);
	}

	load(MAIN_CALENDAR "," HOLIDAY_CALENDAR, BASE_MAIN, E_HOLIDAY, "");
	worker_open(&worker, "answers");
	sync_all(&worker);
	plan("{\"path\":\"/events$\",\"from\":1,\"count\":null,\"do\":{\"status\":403,\"reason\":\"quotaExceeded\","
	     "\"error_shape\":\"google\",\"retry_after\":120}}");
	CHECK(events_read(&worker, MAIN_ID) == OL_WAIT);
	worker_again(&worker);
	plan("");

	/* A calendar that went is missing. */
	change("{\"op\":\"calendar_remove\",\"id\":\"" HOLIDAY_ID "\"}");
	change("{\"op\":\"forget_requests\"}");
	CHECK(events_read(&worker, HOLIDAY_ID) == OL_MISSING);
	CHECK(requests_count("kind", "events") == 2U);

	/* A last page with no sync token keeps the mark. */
	before = table_dump(&worker, "m/");
	change("{\"op\":\"set\",\"key\":\"drop_token\",\"value\":true}");
	CHECK(events_read(&worker, MAIN_ID) == OL_BROKEN);
	after = table_dump(&worker, "m/");
	CHECK(strcmp(before, after) == 0);
	free(before);
	free(after);
	worker_close(&worker);
}

/* A page too large to take is asked for with fewer events; a change asks no first day. */
static void
test_large(void)
{
	struct ol_worker worker;
	char *events;

	printf("== test_large\n");
	events = numbered_events(100U, ",\"fill\":200000");
	load(MAIN_CALENDAR, events, "", "");
	free(events);
	worker_open(&worker, "large");
	CHECK(list_read(&worker) == OL_DONE);
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	CHECK(items_count(&worker, MAIN_ID) == 100U);
	CHECK(requests_count("max", "50") == 1U);
	change("{\"op\":\"event_put\",\"calendar\":\"" MAIN_ID "\",\"event\":{\"id\":\"e99\",\"status\":\"confirmed\","
	       "\"summary\":\"Large\",\"start\":{\"dateTime\":\"2027-01-05T00:00:00Z\"},\"end\":{\"dateTime\":\"2027-01-05T00:30:00Z\"}}}");
	change("{\"op\":\"forget_requests\"}");
	CHECK(events_read(&worker, MAIN_ID) == OL_DONE);
	CHECK(requests_count("sync", "true") == 1U);
	CHECK(requests_count("min", "true") == 0U);
	CHECK(items_count(&worker, MAIN_ID) == 100U);
	worker_close(&worker);
}
