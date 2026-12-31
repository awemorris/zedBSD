/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync and an Apple account: the events of a calendar
 * (calendarsync/caldav-read.c), read page by page through libonline's sync
 * into the table, against a fake CalDAV service (tests/online-fake/caldav.py)
 * and a fake account daemon.
 *
 * The test is the worker of one account.  A reading is the one a round makes:
 * the list of the calendars, then ol_sync_run with the service's page.  A
 * reading cut after some pages and a table opened again stand for a daemon
 * stopped half way and started again.
 */

#include "userland/desktop/calendarsync/caldav.h"
#include "userland/desktop/calendarsync/caldav-internal.h"

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/libonline/accounts.h"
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

#define ID_A		"55555555555555555555555555555555"
#define LINES		ID_A "\t4\t2\t0\tme@example.com\tMe\tapple-pass\t3600\n"

/* The day the reading is told it is. */
#define NOW_JAN		1799539200LL

/* The span the turns of a series are walked in. */
#define FROM		1767225600LL
#define TO		1772323200LL

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* One account's worker, as the daemon would give it to the code. */
struct ol_worker {
	struct ol_db *db;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_cancel *cancel;
	struct ol_account account;
	char home[512];
};

/* The pages of one reading, as round.c keeps them. */
struct reading {
	struct cs_stream stream;
	struct ol_page last;
	unsigned pages;
	unsigned most;		/* 0: all of them */
};

/* A text that grows. */
struct text {
	char *bytes;
	size_t length;
	size_t room;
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
static void add(struct text *text, const char *format, ...);
static void add_json(struct text *text, const char *bytes);
static int ctrl_request(unsigned port, const char *method, const char *path, const char *body, char *out, size_t room);
static void ctrl_post(const char *path, const char *body);
static void load(const char *sync, const struct text *objects, const char *options);
static void put(const char *name, const char *text);
static void drop(const char *name);
static void set(const char *members);
static void plan(const char *rules);
static unsigned requests(void);
static void start_accountd(void);
static void stop_accountd(void);
static void worker_open(struct ol_worker *worker, const char *name);
static void worker_start(struct ol_worker *worker);
static void worker_stop(struct ol_worker *worker);
static void reading_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);
static void reading_clear(struct ol_page *page);
static unsigned round_read(struct ol_worker *worker, unsigned most);
static void stream_name(char stream[CE_STREAM_ROOM]);
static unsigned live(struct ol_worker *worker);
static struct ce_item *item_of(struct ol_worker *worker, const char *id);
static int titled(struct ol_worker *worker, const char *id, const char *title);
static int64_t skipped_of(struct ol_worker *worker);
static void event_text(struct text *text, const char *uid, const char *title, const char *more, const char *turn);
static void single_object(struct text *objects, unsigned at, const char *title);
static void add_object(struct text *objects, const char *name, const char *ics);
static void make_calendar(struct text *objects);
static int see(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void walk(const struct ce_group *group, char *out, size_t room);
static int same_turns(struct ol_worker *worker, const char *id, const char *ics);
static void check_first_reading(const char *sync, const char *name);
static void check_changes(const char *sync, const char *name);
static void check_restart(const char *sync, const char *name);
static void test_truncated(void);
static void test_failures(void);
static void test_listing_cut(void);
static void test_large(void);
static void test_people(void);
static void test_spelling(void);
static void test_scope(void);

/* The series of the calendar, as the service holds them. */
static const char series_rule[] = "RRULE:FREQ=WEEKLY;COUNT=5\r\n";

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
	openlog("calendarsync-caldav-read-test", LOG_PERROR, LOG_USER);

	/* The fake service as the daemon's table of addresses would name it. */
	(void)snprintf(service_base, sizeof(service_base), "https://127.0.0.1:%u/", server_port);
	(void)snprintf(service_host, sizeof(service_host), "127.0.0.1:%u", server_port);
	service_hosts[0] = service_host;
	service.service = KL_ONLINE_SERVICE_APPLE;
	service.base = service_base;
	service.hosts = service_hosts;
	service.host_count = 1U;
	service.ca_file = ca_path;
	service.name = OL_NAME_ADDRESS;

	start_accountd();

	test_scope();
	check_first_reading("true", "p1");
	check_first_reading("false", "p6-first");
	check_changes("true", "p2");
	check_changes("false", "p6-changes");
	test_truncated();
	check_restart("true", "p4");
	check_restart("false", "p6-restart");
	test_failures();
	test_listing_cut();
	test_large();
	test_people();
	test_spelling();

	stop_accountd();
	closelog();

	if (failures != 0) {
		printf("calendarsync-caldav-read-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-caldav-read-test: PASS\n");
	return 0;
}

struct ol_db *
ol_worker_db(
	struct ol_worker *worker)
{
	return worker->db;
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

static void
add(
	struct text *text,
	const char *format,
	...)
{
	va_list arguments;
	int length;

	va_start(arguments, format);
	length = vsnprintf(NULL, 0U, format, arguments);
	va_end(arguments);
	if (text->length + (size_t)length + 1U > text->room) {
		text->room = (text->length + (size_t)length + 1U) * 2U;
		text->bytes = realloc(text->bytes, text->room);
	}
	va_start(arguments, format);
	(void)vsnprintf(text->bytes + text->length, text->room - text->length, format, arguments);
	va_end(arguments);
	text->length += (size_t)length;
}

/* Adds a text as a JSON string. */
static void
add_json(
	struct text *text,
	const char *bytes)
{
	size_t at;

	add(text, "\"");
	for (at = 0; bytes[at] != '\0'; at++) {
		if (bytes[at] == '\r')
			add(text, "\\r");
		else if (bytes[at] == '\n')
			add(text, "\\n");
		else if (bytes[at] == '"' || bytes[at] == '\\')
			add(text, "\\%c", bytes[at]);
		else
			add(text, "%c", bytes[at]);
	}
	add(text, "\"");
}

/* Sends one request to the control port of a fake server. */
static int
ctrl_request(
	unsigned port,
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
	address.sin_port = htons((uint16_t)port);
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
	CHECK(ctrl_request(control_port, "POST", path, body, NULL, 0U) == 0);
}

/* Gives the service its calendar and objects; options are more members. */
static void
load(
	const char *sync,
	const struct text *objects,
	const char *options)
{
	struct text body;

	memset(&body, 0, sizeof(body));
	add(&body, "{\"op\":\"load\",\"data\":{\"user\":\"me@example.com\",\"password\":\"apple-pass\",");
	add(&body, "\"addresses\":[\"mailto:me@example.com\"],\"calendars\":[{\"path\":\"work\",\"name\":\"Workdays\",");
	add(&body, "\"components\":[\"VEVENT\"],\"privileges\":[\"read\",\"write\"],\"ctag\":\"first\",\"sync\":%s}],", sync);
	add(&body, "\"objects\":{\"work\":{%s}}%s}}", objects != NULL && objects->length != 0U ? objects->bytes : "", options);
	ctrl_post("/change", body.bytes);
	free(body.bytes);
	plan("");
	ctrl_post("/tokens", "{\"require_auth\":true,\"reject\":[]}");
}

static void
put(
	const char *name,
	const char *ics)
{
	struct text body;

	memset(&body, 0, sizeof(body));
	add(&body, "{\"op\":\"object_put\",\"calendar\":\"work\",\"name\":\"%s\",\"text\":", name);
	add_json(&body, ics);
	add(&body, "}");
	ctrl_post("/change", body.bytes);
	free(body.bytes);
}

static void
drop(
	const char *name)
{
	char body[256];

	(void)snprintf(body, sizeof(body), "{\"op\":\"object_remove\",\"calendar\":\"work\",\"name\":\"%s\"}", name);
	ctrl_post("/change", body);
}

static void
set(
	const char *members)
{
	char body[512];

	(void)snprintf(body, sizeof(body), "{\"op\":\"set\",\"data\":{%s}}", members);
	ctrl_post("/change", body);
}

/* Sets the service's rules and counts its requests from now. */
static void
plan(
	const char *rules)
{
	char body[1024];

	(void)snprintf(body, sizeof(body), "{\"rules\":[%s]}", rules);
	ctrl_post("/plan", body);
	ctrl_post("/reset", "{}");
}

/* The requests the fake server got since its counts were cleared. */
static unsigned
requests(void)
{
	static char data[1U << 20];
	struct mj_value *root;
	int64_t total;

	CHECK(ctrl_request(control_port, "GET", "/stats", "", data, sizeof(data)) == 0);
	root = NULL;
	CHECK(ol_json_parse(data, strlen(data), &root) == 0);
	total = -1;
	CHECK(ol_json_integer(root, "total_requests", &total) == 0);
	mj_free(root);
	return (unsigned)total;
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
	(void)fputs(LINES, file);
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
	memset(worker, 0, sizeof(*worker));
	(void)snprintf(worker->account.id, sizeof(worker->account.id), "%s", ID_A);
	worker->account.service = KL_ONLINE_SERVICE_APPLE;
	(void)snprintf(worker->account.address, sizeof(worker->account.address), "%s", "me@example.com");
	(void)snprintf(worker->home, sizeof(worker->home), "%s/%s", work_path, name);
	CHECK(mkdir(worker->home, 0700) == 0);
	worker_start(worker);
}

/* Opens the worker's table and connection, as a daemon that starts does. */
static void
worker_start(
	struct ol_worker *worker)
{
	struct ol_session_options options;
	char path[600];
	unsigned damaged;

	(void)snprintf(path, sizeof(path), "%s/data.db", worker->home);
	damaged = 0U;
	CHECK(ol_db_open(path, OL_DB_WRITE, &worker->db, &damaged) == 0);
	CHECK(ol_cancel_new(&worker->cancel) == 0);
	CHECK(ol_http_open(ca_path, &worker->http) == 0);
	memset(&options, 0, sizeof(options));
	options.accounts = accounts;
	options.id = ID_A;
	options.use = KL_ONLINE_USE_CALENDAR;
	options.service = &service;
	CHECK(ol_session_open(&options, &worker->session) == 0);
}

static void
worker_stop(
	struct ol_worker *worker)
{
	ol_session_close(worker->session);
	ol_http_close(worker->http);
	ol_cancel_free(worker->cancel);
	ol_db_close(worker->db);
	worker->session = NULL;
}

static void
reading_clear(
	struct ol_page *page)
{
	size_t at;

	for (at = 0; at < page->count; at++) {
		free(page->items[at].id);
		free(page->items[at].value);
	}
	free(page->items);
	free(page->next);
	free(page->done);
	memset(page, 0, sizeof(*page));
}

static void
reading_page(
	void *context,
	const char *mark,
	int whole,
	struct ol_page *page,
	struct ol_outcome *outcome)
{
	struct reading *reading;

	reading = context;
	reading_clear(&reading->last);
	if (reading->most != 0U && reading->pages >= reading->most) {
		memset(page, 0, sizeof(*page));
		outcome->kind = OL_CANCELLED;
		return;
	}
	cd_service()->page(&reading->stream, mark, whole, page, outcome);
	if (outcome->kind != OL_DONE)
		return;
	reading->last = *page;
	reading->pages++;
}

/*
 * One round: the list of the calendars, then the calendar's pages, at most
 * that many (0: all).  Gives the kind of the last outcome.
 */
static unsigned
round_read(
	struct ol_worker *worker,
	unsigned most)
{
	const struct cs_service *row;
	struct cs_found found;
	struct reading reading;
	struct ol_outcome outcome;
	struct ce_calendar *calendars;
	char scope[64];
	char from[9];
	char to[9];
	size_t count;
	unsigned kind;
	int again;

	row = cd_service();
	memset(&found, 0, sizeof(found));
	memset(&outcome, 0, sizeof(outcome));
	row->calendars(worker, service_base, &found, &outcome);
	if (outcome.kind != OL_DONE) {
		kind = outcome.kind;
		ol_outcome_clear(&outcome);
		return kind;
	}
	CHECK(cs_calendars_put(worker->db, &found, row->writes, NOW_JAN) == 0);
	cs_calendars_free(found.calendars, found.count);
	ol_outcome_clear(&outcome);
	calendars = NULL;
	count = 0U;
	CHECK(cs_calendars_read(worker->db, &calendars, &count) == 0);
	CHECK(count == 1U);
	if (count != 1U)
		return OL_FAILED;

	memset(&reading, 0, sizeof(reading));
	reading.stream.worker = worker;
	reading.stream.base = service_base;
	reading.stream.calendar = &calendars[0];
	reading.stream.now = NOW_JAN;
	reading.most = most;
	CHECK(row->scope(&calendars[0], NOW_JAN, scope, sizeof(scope), from, to) == 0);
	again = 0;
	CHECK(ol_sync_run(worker->db, NULL, calendars[0].stream, scope, reading_page, &reading, worker->cancel, &again, &outcome) == 0);
	kind = outcome.kind;
	reading_clear(&reading.last);
	row->page_end(&reading.stream);
	ol_outcome_clear(&outcome);
	ce_calendar_clear(&calendars[0]);
	free(calendars);
	return kind;
}

/* The stream of the one calendar. */
static void
stream_name(
	char stream[CE_STREAM_ROOM])
{
	CHECK(ce_stream_of("/123/calendars/work/", stream) == 0);
}

/* The items of the calendar that are there. */
static unsigned
live(
	struct ol_worker *worker)
{
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	char prefix[OL_DB_KEY_MAX + 1U];
	char stream[CE_STREAM_ROOM];
	const char *previous;
	unsigned count;

	stream_name(stream);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	previous = NULL;
	count = 0U;
	for (;;) {
		if (ol_db_next(worker->db, prefix, previous, key, sizeof(key)) != 0)
			break;
		(void)snprintf(after, sizeof(after), "%s", key);
		previous = after;
		count++;
	}
	return count;
}

static struct ce_item *
item_of(
	struct ol_worker *worker,
	const char *id)
{
	char stream[CE_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	struct ce_item *item;
	void *value;
	size_t length;
	int gone;

	stream_name(stream);
	CHECK(ol_key(key, sizeof(key), stream, id) == 0);
	value = NULL;
	if (ol_item_get(worker->db, key, &value, &length, &gone) != 0)
		return NULL;
	item = NULL;
	CHECK(ce_item_read(value, length, &item) == 0);
	free(value);
	return item;
}

/* 1 when the item is there with that title. */
static int
titled(
	struct ol_worker *worker,
	const char *id,
	const char *title)
{
	struct ce_item *item;
	int same;

	item = item_of(worker, id);
	if (item == NULL)
		return 0;
	same = item->event->title != NULL && strcmp(item->event->title, title) == 0;
	ce_item_free(item);
	return same;
}

/* The objects the reading has left out. */
static int64_t
skipped_of(
	struct ol_worker *worker)
{
	char stream[CE_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	struct mj_value *root;
	void *value;
	size_t length;
	int64_t skipped;

	stream_name(stream);
	(void)snprintf(key, sizeof(key), "m/%s", stream);
	value = NULL;
	CHECK(ol_db_get(worker->db, key, &value, &length) == 0);
	root = NULL;
	CHECK(ol_json_parse(value, length, &root) == 0);
	free(value);
	skipped = 0;
	(void)ol_json_integer(root, "skipped", &skipped);
	mj_free(root);
	return skipped;
}

/* One object of one event; more are lines of it, turn a second VEVENT. */
static void
event_text(
	struct text *text,
	const char *uid,
	const char *title,
	const char *more,
	const char *turn)
{
	add(text, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\n");
	add(text, "BEGIN:VEVENT\r\nUID:%s@fake\r\nDTSTART:20260105T090000Z\r\nDTEND:20260105T100000Z\r\n", uid);
	add(text, "SUMMARY:%s\r\n%sEND:VEVENT\r\n", title, more);
	if (turn[0] != '\0') {
		add(text, "BEGIN:VEVENT\r\nUID:%s@fake\r\nRECURRENCE-ID:20260112T090000Z\r\n", uid);
		add(text, "DTSTART:20260112T130000Z\r\nDTEND:20260112T140000Z\r\nSUMMARY:%s\r\nEND:VEVENT\r\n", turn);
	}
	add(text, "END:VCALENDAR\r\n");
}

static void
add_object(
	struct text *objects,
	const char *name,
	const char *ics)
{
	if (objects->length != 0U)
		add(objects, ",");
	add(objects, "\"%s\":", name);
	add_json(objects, ics);
}

static void
single_object(
	struct text *objects,
	unsigned at,
	const char *title)
{
	struct text ics;
	char name[32];

	memset(&ics, 0, sizeof(ics));
	(void)snprintf(name, sizeof(name), "e%03u.ics", at);
	event_text(&ics, name, title, "", "");
	add_object(objects, name, ics.bytes);
	free(ics.bytes);
}

static const char invited[] =
	"ORGANIZER:mailto:boss@example.org\r\n"
	"ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:me@example.com\r\n";

static const char hosting[] =
	"ORGANIZER:mailto:me@example.com\r\n"
	"ATTENDEE;PARTSTAT=NEEDS-ACTION:mailto:boss@example.org\r\n";

/* 100 single events, 10 series, 5 with a changed turn, 5 invitations and 10 reminders. */
static void
make_calendar(
	struct text *objects)
{
	struct text ics;
	char name[32];
	unsigned at;

	for (at = 0; at < 100U; at++)
		single_object(objects, at, "Once");
	for (at = 0; at < 30U; at++) {
		memset(&ics, 0, sizeof(ics));
		if (at < 10U) {
			(void)snprintf(name, sizeof(name), "s%02u.ics", at);
			event_text(&ics, name, "Weekly", series_rule, "");
		} else if (at < 15U) {
			(void)snprintf(name, sizeof(name), "c%02u.ics", at);
			event_text(&ics, name, "Weekly", series_rule, "Later");
		} else if (at < 20U) {
			(void)snprintf(name, sizeof(name), "v%02u.ics", at);
			event_text(&ics, name, "Invited", invited, "");
		} else {
			(void)snprintf(name, sizeof(name), "t%02u.ics", at);
			add(&ics, "BEGIN:VCALENDAR\r\nVERSION:2.0\r\nBEGIN:VTODO\r\nUID:%s@fake\r\n", name);
			add(&ics, "SUMMARY:Remember\r\nEND:VTODO\r\nEND:VCALENDAR\r\n");
		}
		add_object(objects, name, ics.bytes);
		free(ics.bytes);
	}
}

static int
see(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	struct text *seen;

	seen = context;
	add(seen, "%s %lld %lld %s|", turn->name, (long long)turn->instant, (long long)end,
	    event->title != NULL ? event->title : "");
	return 0;
}

static void
walk(
	const struct ce_group *group,
	char *out,
	size_t room)
{
	struct text seen;
	unsigned partly;

	memset(&seen, 0, sizeof(seen));
	CHECK(ce_group_each(group, FROM, TO, ce_zone_utc(), see, &seen, &partly) == 0);
	(void)snprintf(out, room, "%s", seen.bytes != NULL ? seen.bytes : "");
	free(seen.bytes);
}

/* 1 when the turns of the item are those of the service's text. */
static int
same_turns(
	struct ol_worker *worker,
	const char *id,
	const char *ics_text)
{
	struct ce_item *item;
	const struct ce_item *one;
	struct ce_group *group;
	struct ce_group **groups;
	struct ce_ics *ics;
	static char from_item[4096];
	static char from_text[4096];
	size_t count;

	item = item_of(worker, id);
	if (item == NULL)
		return 0;
	one = item;
	group = NULL;
	from_item[0] = '\0';
	CHECK(ce_items_group(&one, 1U, &group) == 0);
	if (group != NULL)
		walk(group, from_item, sizeof(from_item));
	ce_group_free(group);
	ce_item_free(item);

	ics = NULL;
	groups = NULL;
	count = 0U;
	from_text[0] = '\0';
	CHECK(ce_ics_read(ics_text, strlen(ics_text), &ics) == 0);
	CHECK(ce_ics_groups(ics, &groups, &count) == 0);
	if (count != 0U)
		walk(groups[0], from_text, sizeof(from_text));
	ce_groups_free(groups, count);
	ce_ics_free(ics);
	return from_text[0] != '\0' && strcmp(from_item, from_text) == 0;
}

/* The scope names no days, at any time. */
static void
test_scope(void)
{
	struct ce_calendar calendar;
	char scope[64];
	char from[9];
	char to[9];

	memset(&calendar, 0, sizeof(calendar));
	CHECK(cd_scope(&calendar, NOW_JAN, scope, sizeof(scope), from, to) == 0);
	CHECK(strcmp(scope, "v1") == 0 && from[0] == '\0' && to[0] == '\0');
	CHECK(cd_scope(&calendar, NOW_JAN, scope, 2U, from, to) == EMSGSIZE);
}

/*
 * P1 (and P6): 130 objects, of which only the events are kept, three multigets,
 * the turns of a series as the service's text has them.
 */
static void
check_first_reading(
	const char *sync,
	const char *name)
{
	struct ol_worker worker;
	struct text objects;
	struct text series;

	memset(&objects, 0, sizeof(objects));
	make_calendar(&objects);
	load(sync, &objects, "");
	free(objects.bytes);
	worker_open(&worker, name);
	plan("");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 120U);

	/* Principal, home, calendars, the list and three multigets. */
	CHECK(requests() == 7U);
	CHECK(titled(&worker, "e000.ics", "Once"));
	CHECK(titled(&worker, "e099.ics", "Once"));
	CHECK(titled(&worker, "v17.ics", "Invited"));
	CHECK(item_of(&worker, "t25.ics") == NULL);
	CHECK(skipped_of(&worker) == 0);

	memset(&series, 0, sizeof(series));
	event_text(&series, "s03.ics", "Weekly", series_rule, "");
	CHECK(same_turns(&worker, "s03.ics", series.bytes));
	free(series.bytes);
	memset(&series, 0, sizeof(series));
	event_text(&series, "c12.ics", "Weekly", series_rule, "Later");
	CHECK(same_turns(&worker, "c12.ics", series.bytes));
	free(series.bytes);
	worker_stop(&worker);
}

/* P2 (and P6): added, changed and removed come in; nothing new asks little. */
static void
check_changes(
	const char *sync,
	const char *name)
{
	struct ol_worker worker;
	struct text objects;
	struct text ics;
	int synced;

	synced = strcmp(sync, "true") == 0;
	memset(&objects, 0, sizeof(objects));
	make_calendar(&objects);
	load(sync, &objects, "");
	free(objects.bytes);
	worker_open(&worker, name);
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 120U);

	/* One new, one changed, one removed. */
	memset(&ics, 0, sizeof(ics));
	event_text(&ics, "n1", "Added", "", "");
	put("n1.ics", ics.bytes);
	free(ics.bytes);
	memset(&ics, 0, sizeof(ics));
	event_text(&ics, "e001.ics", "Changed", "", "");
	put("e001.ics", ics.bytes);
	free(ics.bytes);
	drop("e002.ics");
	plan("");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 120U);
	CHECK(titled(&worker, "n1.ics", "Added"));
	CHECK(titled(&worker, "e001.ics", "Changed"));
	CHECK(item_of(&worker, "e002.ics") == NULL);
	CHECK(titled(&worker, "e003.ics", "Once"));

	/* The list of calendars, the list of objects and one multiget. */
	CHECK(requests() == 3U);

	/* Nothing new: the calendars, and with a token one request of the changes. */
	plan("");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(requests() == (synced ? 2U : 1U));
	CHECK(live(&worker) == 120U);
	worker_stop(&worker);
}

/* P3: a sync-collection cut every 20 changes is asked again until whole. */
static void
test_truncated(void)
{
	struct ol_worker worker;
	struct text objects;

	memset(&objects, 0, sizeof(objects));
	make_calendar(&objects);
	load("true", &objects, ",\"truncate\":20");
	free(objects.bytes);
	worker_open(&worker, "p3");
	plan("");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 120U);

	/* 3 to find the calendars, 7 parts of the list and 3 multigets. */
	CHECK(requests() == 13U);
	CHECK(titled(&worker, "s09.ics", "Weekly"));
	worker_stop(&worker);
}

/*
 * P4 (and P6): the daemon stops after two pages, an object of the first page
 * changes, and the rest is read after it starts again; the change comes in
 * with the next round at the latest.
 */
static void
check_restart(
	const char *sync,
	const char *name)
{
	struct ol_worker worker;
	struct text objects;
	struct text ics;

	memset(&objects, 0, sizeof(objects));
	make_calendar(&objects);
	load(sync, &objects, "");
	free(objects.bytes);
	worker_open(&worker, name);
	CHECK(round_read(&worker, 2U) == OL_CANCELLED);
	CHECK(live(&worker) == 100U);
	worker_stop(&worker);

	memset(&ics, 0, sizeof(ics));
	event_text(&ics, "c10.ics", "Moved", "", "");
	put("c10.ics", ics.bytes);
	free(ics.bytes);
	worker_start(&worker);
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 120U);
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(titled(&worker, "c10.ics", "Moved"));
	CHECK(live(&worker) == 120U);
	worker_stop(&worker);
}

/*
 * P5: a page that fails is read again from where the reading stopped; an
 * expired token starts over, and what was removed then goes.
 */
static void
test_failures(void)
{
	static const char *const broken[] = {
		"{\"when\":{\"method\":\"REPORT\",\"from\":3,\"count\":100},\"do\":{\"status\":500}}",
		"{\"when\":{\"method\":\"REPORT\",\"from\":3,\"count\":100},\"do\":{\"cut_before\":true}}"
	};
	static const unsigned kinds[] = { OL_SERVER, OL_OFFLINE };
	static const char *const statuses[] = { "403", "409" };
	struct ol_worker worker;
	struct text objects;
	char name[32];
	char members[64];
	unsigned at;

	for (at = 0; at < 2U; at++) {
		memset(&objects, 0, sizeof(objects));
		make_calendar(&objects);
		load("true", &objects, "");
		free(objects.bytes);
		(void)snprintf(name, sizeof(name), "p5-%u", at);
		worker_open(&worker, name);
		plan(broken[at]);
		CHECK(round_read(&worker, 0U) == kinds[at]);
		CHECK(live(&worker) == 50U);
		worker_stop(&worker);
		worker_start(&worker);
		plan("");
		CHECK(round_read(&worker, 0U) == OL_DONE);
		CHECK(live(&worker) == 120U);

		/* The calendars, the list made again and the two pages left. */
		CHECK(requests() == 4U);
		worker_stop(&worker);
	}

	for (at = 0; at < 2U; at++) {
		memset(&objects, 0, sizeof(objects));
		make_calendar(&objects);
		load("true", &objects, "");
		free(objects.bytes);
		(void)snprintf(name, sizeof(name), "p5-token-%u", at);
		worker_open(&worker, name);
		CHECK(round_read(&worker, 0U) == OL_DONE);
		drop("e003.ics");
		ctrl_post("/change", "{\"op\":\"expire\"}");
		(void)snprintf(members, sizeof(members), "\"expire_status\":%s", statuses[at]);
		set(members);
		CHECK(round_read(&worker, 0U) == OL_DONE);
		CHECK(item_of(&worker, "e003.ics") == NULL);
		CHECK(live(&worker) == 119U);
		worker_stop(&worker);
	}
}

/* P6: without sync-collection a list that fails takes nothing away. */
static void
test_listing_cut(void)
{
	struct ol_worker worker;
	struct text objects;

	memset(&objects, 0, sizeof(objects));
	make_calendar(&objects);
	load("false", &objects, "");
	free(objects.bytes);
	worker_open(&worker, "p6-cut");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	drop("e004.ics");
	plan("{\"when\":{\"method\":\"PROPFIND\",\"path\":\"/calendars/work/$\",\"from\":1,\"count\":100},"
	     "\"do\":{\"cut_body\":true,\"status\":207}}");
	CHECK(round_read(&worker, 0U) == OL_BROKEN);
	CHECK(live(&worker) == 120U);
	plan("");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(item_of(&worker, "e004.ics") == NULL);
	CHECK(live(&worker) == 119U);
	worker_stop(&worker);
}

/*
 * P7: an answer of more than 16 MiB is asked for in parts; one the multiget no
 * longer finds goes; a broken object is left out and the others come in.
 */
static void
test_large(void)
{
	struct ol_worker worker;
	struct text objects;

	memset(&objects, 0, sizeof(objects));
	single_object(&objects, 0U, "Once");
	load("true", &objects, "");
	free(objects.bytes);
	ctrl_post("/change", "{\"op\":\"object_fill\",\"calendar\":\"work\",\"count\":59,\"size\":356000,\"prefix\":\"big\"}");
	put("x.ics", "BEGIN:VCALENDAR\r\nBEGIN:VEVENT\r\nnothing of an event\r\n");
	worker_open(&worker, "p7");
	plan("");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 60U);
	CHECK(skipped_of(&worker) == 1);
	CHECK(titled(&worker, "big00.ics", "Large"));
	CHECK(titled(&worker, "big58.ics", "Large"));

	/* 3, the list, the page too large and its 5 parts (only what one commit
	 * takes is kept), then the rest in one. */
	CHECK(requests() == 11U);

	/* Listed as changed but not there when asked for: it goes. */
	set("\"gone_in_multiget\":[\"e000.ics\"]");
	{
		struct text ics;

		memset(&ics, 0, sizeof(ics));
		event_text(&ics, "e000.ics", "Once", "", "");
		put("e000.ics", ics.bytes);
		free(ics.bytes);
	}
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(item_of(&worker, "e000.ics") == NULL);
	CHECK(live(&worker) == 59U);
	worker_stop(&worker);

	/* One object whose answer alone is too large is left out, the others come in. */
	memset(&objects, 0, sizeof(objects));
	single_object(&objects, 0U, "Once");
	single_object(&objects, 1U, "Once");
	load("true", &objects, "");
	free(objects.bytes);
	ctrl_post("/change", "{\"op\":\"object_fill\",\"calendar\":\"work\",\"count\":1,\"size\":17000000,\"prefix\":\"huge\"}");
	worker_open(&worker, "p7-huge");
	plan("");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 2U);
	CHECK(skipped_of(&worker) == 1);

	/* 3, the list, the page, one each of the three, and the large one again. */
	CHECK(requests() == 9U);
	worker_stop(&worker);
}

/* P8: what may be done with a hosted event follows the server's scheduling. */
static void
test_people(void)
{
	static const char *const options[] = { ",\"scheduling\":true,\"cdata\":true", ",\"scheduling\":false" };
	struct ol_worker worker;
	struct ce_item *item;
	struct text objects;
	struct text ics;
	unsigned can[2];
	unsigned marks[2];
	char name[16];
	unsigned at;

	for (at = 0; at < 2U; at++) {
		memset(&objects, 0, sizeof(objects));
		memset(&ics, 0, sizeof(ics));
		event_text(&ics, "h.ics", "Hosted", hosting, "");
		add_object(&objects, "h.ics", ics.bytes);
		free(ics.bytes);
		load("true", &objects, options[at]);
		free(objects.bytes);
		(void)snprintf(name, sizeof(name), "p8-%u", at);
		worker_open(&worker, name);
		CHECK(round_read(&worker, 0U) == OL_DONE);
		item = item_of(&worker, "h.ics");
		CHECK(item != NULL);
		can[at] = 0U;
		marks[at] = 0U;
		if (item != NULL) {
			can[at] = item->event->can;
			marks[at] = item->event->marks;
		}
		ce_item_free(item);
		worker_stop(&worker);
	}
	CHECK((marks[0] & CE_TELLS_CHANGE) != 0U);
	CHECK((marks[1] & CE_TELLS_CHANGE) == 0U);
	CHECK((can[0] & CE_CAN_QUIET) == 0U);
	CHECK((can[1] & CE_CAN_QUIET) != 0U);
}

/* P8: addresses that differ only in their escapes are one object. */
static void
test_spelling(void)
{
	struct ol_worker worker;
	struct text objects;
	struct text ics;

	memset(&objects, 0, sizeof(objects));
	memset(&ics, 0, sizeof(ics));
	event_text(&ics, "a~b.ics", "Tilde", "", "");
	add_object(&objects, "a~b.ics", ics.bytes);
	add_object(&objects, "c%7Ed.ics", ics.bytes);
	free(ics.bytes);
	load("true", &objects, ",\"reply_tilde\":true");
	free(objects.bytes);
	worker_open(&worker, "p8-spelling");
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 2U);
	CHECK(titled(&worker, "a~b.ics", "Tilde"));
	CHECK(titled(&worker, "c~d.ics", "Tilde"));

	/* The service writes the second address the other way from now on. */
	drop("c%7Ed.ics");
	memset(&ics, 0, sizeof(ics));
	event_text(&ics, "c~d.ics", "Again", "", "");
	put("c~d.ics", ics.bytes);
	free(ics.bytes);
	CHECK(round_read(&worker, 0U) == OL_DONE);
	CHECK(live(&worker) == 2U);
	CHECK(titled(&worker, "c~d.ics", "Again"));
	worker_stop(&worker);
}
