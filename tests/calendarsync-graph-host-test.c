/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync and the events of a calendar.
 *
 * The daemon runs against accountd-fake and a fake Microsoft Graph, and the
 * account's table is read with the reader Calendar uses
 * (calendar/account-read.c): the lines a month shows are compared with the
 * lines expected by hand.  The cases are series and their changes, changes
 * made at the service, a calendar without a delta, a daemon killed half way, a
 * reading that fails or starts again, a new month, elements that cannot be
 * kept, pages too large, a calendar that keeps failing and rounds that run out
 * of time.
 */

#include "userland/desktop/calendar/account-read.h"
#include "userland/desktop/calendar/core/event.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/calendar/core/zone.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/pending.h"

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

#define ID_A		"11111111111111111111111111111111"
#define LINE_A		ID_A "\t1\t2\t0\tuser@example.com\tUser\ttoken-a\t3600\n"

/* The days the daemon is told it is: 2027-01-10 and 2027-02-10. */
#define NOW_JAN		1799539200LL
#define NOW_FEB		1802217600LL

/* January 2027, and the whole of the windows the two days give. */
#define MONTH_FROM	1798761600LL
#define MONTH_TO	1801440000LL
#define WIDE_FROM	1735689600LL		/* 2025-01-01 */
#define WIDE_TO		1893456000LL		/* 2030-01-01 */

#define MAIN_CALENDAR \
	"{\"id\":\"AAMkMain\",\"name\":\"Calendar\",\"canEdit\":true,\"isDefaultCalendar\":true}"
#define OTHER_CALENDAR \
	"{\"id\":\"AAMkOther\",\"name\":\"Side\",\"canEdit\":true}"

#define SINGLE(id, calendar, subject, place, start, end) \
	"{\"id\":\"" id "\",\"calendar\":\"" calendar "\",\"type\":\"single\",\"subject\":\"" subject "\"," \
	"\"location\":\"" place "\",\"zone\":\"UTC\",\"start\":\"" start "\",\"end\":\"" end "\"}"

#define S_ALPHA(subject) \
	"{\"id\":\"s1\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"" subject "\",\"location\":\"Room 1\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-12T09:00:00\",\"end\":\"2027-01-12T10:00:00\"}"
#define S_BRAVO \
	"{\"id\":\"s2\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Bravo\",\"all_day\":true," \
	"\"zone\":\"UTC\",\"start\":\"2027-01-15T00:00:00\",\"end\":\"2027-01-16T00:00:00\"}"
#define S_CHARLIE	SINGLE("s3", "AAMkMain", "Charlie", "Cafe", "2027-01-20T13:30:00", "2027-01-20T14:00:00")

#define W_RULE \
	"\"rule\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"monday\"],\"firstDayOfWeek\":\"sunday\"}," \
	"\"range\":{\"type\":\"endDate\",\"startDate\":\"2027-01-04\",\"endDate\":\"2027-01-31\"," \
	"\"recurrenceTimeZone\":\"Eastern Standard Time\"}}"
#define W_MOVED \
	"\"2027-01-18\":{\"subject\":\"Delta moved\",\"location\":\"Room 2\"," \
	"\"start\":\"2027-01-19T12:00:00\",\"end\":\"2027-01-19T13:00:00\"}"
#define W_DELTA(subject, more, cancelled) \
	"{\"id\":\"w1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"" subject "\",\"location\":\"Room W\"," \
	"\"zone\":\"America/New_York\",\"start\":\"2027-01-04T10:00:00\",\"end\":\"2027-01-04T11:00:00\"," W_RULE "," \
	"\"changes\":{" W_MOVED more "},\"cancelled\":[" cancelled "]}"

#define BASE_EVENTS	S_ALPHA("Alpha") "," S_BRAVO "," S_CHARLIE "," W_DELTA("Delta", "", "\"2027-01-25\"")

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* The lines a view shows, sorted. */
struct lines {
	char **text;
	size_t count;
	size_t room;
	const char *calendar;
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
static void load(const char *calendars, const char *events, const char *options);
static void plan(const char *rules);
static unsigned requests_to(const char *part);
static void write_text(const char *path, const char *text);
static void make_directory(const char *path);
static pid_t start_accountd(const char *home);
static pid_t start_daemon(const char *home, long long now);
static void stop_daemon(pid_t pid);
static void stop_process(pid_t pid);
static void kill_daemon(pid_t pid);
static void home_new(char *home, size_t room);
static struct ol_watch *watch_open(const char *home);
static void watch_notify(void *context);
static int wait_account(struct ol_watch *watch, const char *phase, const char *error, int timeout_ms);
static void sync_wait(struct ol_watch *watch);
static struct ca_view *view_read(const char *home);
static void lines_read(const char *home, int64_t from, int64_t to, struct lines *lines);
static int line_add(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static int line_compare(const void *a, const void *b);
static void lines_free(struct lines *lines);
static int lines_are(const struct lines *lines, const char *const *expected, size_t count);
static void lines_wait(const char *home, int64_t from, int64_t to, const char *const *expected, size_t count, int line);
static size_t lines_count(const char *home, int64_t from, int64_t to);
static void count_wait(const char *home, size_t count, int timeout_ms, int line);
static int calendar_record(const char *home, const char *name, struct ce_calendar *calendar);
static void table_path(const char *home, char *path, size_t room);
static void test_events(void);
static void test_masters(void);
static void test_changes(void);
static void test_poll(void);
static void test_killed(void);
static void test_again(void);
static void test_month(void);
static void test_unreadable(void);
static void test_large(void);
static void test_failing(void);
static void test_rounds(void);
static int gone_read(const char *home, const char *title, char *out, size_t room);
static int name_compare(const void *a, const void *b);
static void gone_wait(const char *home, const char *title, const char *expected, int line);
static void test_removed(void);
static void test_removed_series(void);
static void test_removed_whole(void);
static void test_removed_failing(void);

/* The month of the base events: Delta is at 10:00 in New York, Alpha at 09:00 in Tokyo. */
static const char *const base_month[] = {
	"Calendar|Delta|Room W|2027-01-04T15:00|2027-01-04T16:00",
	"Calendar|Delta|Room W|2027-01-11T15:00|2027-01-11T16:00",
	"Calendar|Alpha|Room 1|2027-01-12T00:00|2027-01-12T01:00",
	"Calendar|Bravo||2027-01-15T00:00|2027-01-16T00:00",
	"Calendar|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00",
	"Calendar|Charlie|Cafe|2027-01-20T13:30|2027-01-20T14:00"
};

#define BASE_COUNT	(sizeof(base_month) / sizeof(base_month[0]))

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

	test_events();
	test_masters();
	test_changes();
	test_poll();
	test_killed();
	test_again();
	test_month();
	test_unreadable();
	test_large();
	test_failing();
	test_rounds();
	test_removed();
	test_removed_series();
	test_removed_whole();
	test_removed_failing();

	if (failures != 0) {
		printf("calendarsync-graph-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-graph-test: PASS\n");
	return 0;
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

/* Gives the fake service its calendars and events, and clears its plan. */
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
	(void)snprintf(body, room, "{\"op\":\"load\",\"data\":{\"calendars\":[%s],\"events\":[%s]%s}}", calendars, events, options);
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

/* The requests since the last reset whose "METHOD path" holds part. */
static unsigned
requests_to(
	const char *part)
{
	static char stats[1U << 20];
	struct mj_value *root;
	struct mj_value *counts;
	struct mj_value *entry;
	unsigned total;

	CHECK(ctrl_request("GET", "/stats", "", stats, sizeof(stats)) == 0);
	root = NULL;
	CHECK(ol_json_parse(stats, strlen(stats), &root) == 0);
	if (root == NULL)
		return 0U;
	counts = mj_get(root, "counts");
	total = 0U;
	for (entry = counts != NULL ? counts->child : NULL; entry != NULL; entry = entry->next) {
		if (strstr(entry->key, part) != NULL)
			total += (unsigned)atoi(entry->text);
	}
	mj_free(root);
	return total;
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

/* Starts the daemon at a day of the test's; its messages go to the home. */
static pid_t
start_daemon(
	const char *home,
	long long now)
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
	(void)snprintf(when, sizeof(when), "%lld", now);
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
		(void)setenv("CALENDARSYNC_CA", ca_path, 1);
		(void)setenv("CALENDARSYNC_NOW", when, 1);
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

/* Kills a daemon where it stands. */
static void
kill_daemon(
	pid_t pid)
{
	int status;

	if (pid <= 0)
		return;
	(void)kill(pid, SIGKILL);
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

/* Waits until the account shows a phase and a reason. */
static int
wait_account(
	struct ol_watch *watch,
	const char *phase,
	const char *error,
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
				if (strcmp(status.accounts[at].id, ID_A) == 0 &&
				    strcmp(status.accounts[at].phase, phase) == 0 &&
				    (error == NULL || strcmp(status.accounts[at].error, error) == 0))
					return 1;
			}
		}
		if (clock_ms() - start > timeout_ms)
			return 0;
		sleep_ms(20);
	}
}

/* Asks for a round and waits until requests came and then stopped. */
static void
sync_wait(
	struct ol_watch *watch)
{
	int64_t start;
	int64_t quiet;
	unsigned before;
	unsigned now;
	unsigned last;

	before = requests_to("GET ");
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	start = clock_ms();
	quiet = start;
	last = before;
	for (;;) {
		sleep_ms(50);
		now = requests_to("GET ");
		if (now != last) {
			last = now;
			quiet = clock_ms();
		}
		if (now > before && clock_ms() - quiet >= 500)
			break;
		if (clock_ms() - start > 20000) {
			CHECK(!"no round came");
			break;
		}
	}
	CHECK(wait_account(watch, "idle", "", 10000));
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
	int error;

	memset(&card, 0, sizeof(card));
	(void)snprintf(card.id, sizeof(card.id), "%s", ID_A);
	card.service = 1U;
	(void)snprintf(card.address, sizeof(card.address), "%s", "user@example.com");
	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/calendar/%s", home, ID_A);
	reader = NULL;
	error = ca_reader_open(directory, &card, &reader);
	if (error != 0)
		return NULL;
	view = NULL;
	error = ca_reader_read(reader, &view);
	ca_reader_close(reader);
	if (error != 0)
		return NULL;
	return view;
}

/* The lines of every calendar's events between two instants. */
static void
lines_read(
	const char *home,
	int64_t from,
	int64_t to,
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

/* By start, then by the whole line. */
static int
line_compare(
	const void *a,
	const void *b)
{
	const char *x;
	const char *y;
	const char *x_start;
	const char *y_start;
	int order;
	int bars;

	x = *(const char *const *)a;
	y = *(const char *const *)b;
	x_start = x;
	y_start = y;
	for (bars = 0; bars < 3; bars++) {
		x_start = strchr(x_start, '|') + 1;
		y_start = strchr(y_start, '|') + 1;
	}
	order = strcmp(x_start, y_start);
	if (order != 0)
		return order;
	return strcmp(x, y);
}

static void
lines_free(
	struct lines *lines)
{
	size_t at;

	for (at = 0; at < lines->count; at++)
		free(lines->text[at]);
	free(lines->text);
	memset(lines, 0, sizeof(*lines));
}

static int
lines_are(
	const struct lines *lines,
	const char *const *expected,
	size_t count)
{
	size_t at;

	if (lines->count != count)
		return 0;
	for (at = 0; at < count; at++) {
		if (strcmp(lines->text[at], expected[at]) != 0)
			return 0;
	}
	return 1;
}

/* Waits until the view shows exactly the expected lines. */
static void
lines_wait(
	const char *home,
	int64_t from,
	int64_t to,
	const char *const *expected,
	size_t count,
	int line)
{
	struct lines lines;
	int64_t start;
	size_t at;

	start = clock_ms();
	for (;;) {
		lines_read(home, from, to, &lines);
		if (lines_are(&lines, expected, count))
			break;
		if (clock_ms() - start > 15000) {
			do_check(0, line, "the lines are not the expected ones");
			for (at = 0; at < lines.count; at++)
				printf("  got: %s\n", lines.text[at]);
			break;
		}
		lines_free(&lines);
		sleep_ms(100);
	}
	lines_free(&lines);
}

static size_t
lines_count(
	const char *home,
	int64_t from,
	int64_t to)
{
	struct lines lines;
	size_t count;

	lines_read(home, from, to, &lines);
	count = lines.count;
	lines_free(&lines);
	return count;
}

static void
count_wait(
	const char *home,
	size_t count,
	int timeout_ms,
	int line)
{
	int64_t start;
	size_t got;

	start = clock_ms();
	for (;;) {
		got = lines_count(home, WIDE_FROM, WIDE_TO);
		if (got == count)
			return;
		if (clock_ms() - start > timeout_ms) {
			do_check(0, line, "the count is not the expected one");
			printf("  got %zu of %zu\n", got, count);
			return;
		}
		sleep_ms(100);
	}
}

/* A copy of the record of the calendar with a name; 0 when there is none. */
static int
calendar_record(
	const char *home,
	const char *name,
	struct ce_calendar *calendar)
{
	struct ca_view *view;
	const struct ce_calendar *info;
	size_t at;
	int found;

	memset(calendar, 0, sizeof(*calendar));
	view = view_read(home);
	if (view == NULL)
		return 0;
	found = 0;
	for (at = 0; at < view->count && !found; at++) {
		info = &view->calendars[at].info;
		if (info->name == NULL || strcmp(info->name, name) != 0)
			continue;
		(void)snprintf(calendar->from, sizeof(calendar->from), "%s", info->from);
		(void)snprintf(calendar->to, sizeof(calendar->to), "%s", info->to);
		(void)snprintf(calendar->month, sizeof(calendar->month), "%s", info->month);
		calendar->mode = info->mode;
		(void)snprintf(calendar->stream, sizeof(calendar->stream), "%s", info->stream);
		found = 1;
	}
	ca_view_free(view);
	return found;
}

static void
table_path(
	const char *home,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/.local/share/keiland/calendar/%s/data.db", home, ID_A);
}

/* The month shows single events and a series with a changed and a removed turn. */
static void
test_events(void)
{
	char home[256];
	struct ce_calendar record;
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_events\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR, BASE_EVENTS, "");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, MONTH_FROM, MONTH_TO, base_month, BASE_COUNT, __LINE__);
	CHECK(calendar_record(home, "Calendar", &record));
	CHECK(strcmp(record.from, "20260101") == 0);
	CHECK(strcmp(record.to, "20281231") == 0);
	CHECK(strcmp(record.month, "202701") == 0);
	CHECK(record.mode == CE_MODE_DELTA);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* A delta without masters: each is asked for once a round; a missing one takes its series. */
static void
test_masters(void)
{
	static const char *const without[] = {
		"Calendar|Alpha|Room 1|2027-01-12T00:00|2027-01-12T01:00",
		"Calendar|Bravo||2027-01-15T00:00|2027-01-16T00:00",
		"Calendar|Charlie|Cafe|2027-01-20T13:30|2027-01-20T14:00"
	};
	static const char *const deltas[] = {
		"Calendar|Delta|Room W|2027-01-04T15:00|2027-01-04T16:00",
		"Calendar|Delta|Room W|2027-01-11T15:00|2027-01-11T16:00",
		"Calendar|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00"
	};
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_masters\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR, BASE_EVENTS, ",\"master_in_delta\":false,\"page\":2");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, MONTH_FROM, MONTH_TO, base_month, BASE_COUNT, __LINE__);
	CHECK(requests_to("/me/events/w1") == 1U);
	CHECK(requests_to("/me/calendarView/delta") >= 3U);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);

	home_new(home, sizeof(home));
	load(MAIN_CALENDAR, BASE_EVENTS, ",\"master_in_delta\":false");
	plan("{\"path\":\"/me/events/w1$\",\"from\":1,\"count\":null,\"do\":{\"status\":404,\"reason\":\"ErrorItemNotFound\"}}");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, MONTH_FROM, MONTH_TO, without, 3U, __LINE__);
	CHECK(requests_to("/me/events/w1") == 1U);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);

	/* The link lost half way: the reading starts again and asks for the master again. */
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR, W_DELTA("Delta", "", "\"2027-01-25\""), ",\"master_in_delta\":false,\"page\":1");
	plan("{\"path\":\"/me/calendarView/delta\",\"from\":3,\"count\":1,\"do\":{\"status\":410,\"reason\":\"syncStateNotFound\"}}");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, MONTH_FROM, MONTH_TO, deltas, 3U, __LINE__);
	CHECK(requests_to("/me/events/w1") == 2U);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* Changes made at the service are all there after one round; a quiet round asks once. */
static void
test_changes(void)
{
	static const char *const changed[] = {
		"Calendar|Alpha 2|Room 1|2027-01-12T00:00|2027-01-12T01:00",
		"Calendar|Delta 2|Room W|2027-01-13T15:00|2027-01-13T16:00",
		"Calendar|Bravo||2027-01-15T00:00|2027-01-16T00:00",
		"Calendar|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00",
		"Calendar|Echo|Hall|2027-01-22T08:00|2027-01-22T09:00"
	};
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_changes\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR, BASE_EVENTS, ",\"master_in_delta\":false");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, MONTH_FROM, MONTH_TO, base_month, BASE_COUNT, __LINE__);

	change("{\"op\":\"event_put\",\"event\":%s}", S_ALPHA("Alpha 2"));
	change("{\"op\":\"event_remove\",\"id\":\"s3\"}");
	change("{\"op\":\"event_put\",\"event\":%s}",
	       SINGLE("s4", "AAMkMain", "Echo", "Hall", "2027-01-22T08:00:00", "2027-01-22T09:00:00"));
	change("{\"op\":\"turn_change\",\"id\":\"w1\",\"date\":\"2027-01-11\",\"change\":{\"start\":\"2027-01-13T10:00:00\"}}");
	change("{\"op\":\"turn_cancel\",\"id\":\"w1\",\"date\":\"2027-01-04\"}");
	change("{\"op\":\"event_put\",\"event\":%s}",
	       W_DELTA("Delta 2", ",\"2027-01-11\":{\"start\":\"2027-01-13T10:00:00\"}", "\"2027-01-25\",\"2027-01-04\""));
	ctrl_post("/reset", "{}");
	sync_wait(watch);
	lines_wait(home, MONTH_FROM, MONTH_TO, changed, 5U, __LINE__);
	CHECK(requests_to("/me/events/w1") == 1U);

	/* Nothing changed: one request of the delta and no other. */
	ctrl_post("/reset", "{}");
	sync_wait(watch);
	CHECK(requests_to("GET ") == 1U);
	CHECK(requests_to("/me/calendarView/delta") == 1U);
	lines_wait(home, MONTH_FROM, MONTH_TO, changed, 5U, __LINE__);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* A calendar without a delta is read whole, and again only after its interval. */
static void
test_poll(void)
{
	static const char *const first[] = {
		"Side|Hotel|Lab|2027-01-05T09:00|2027-01-05T10:00",
		"Side|Foxtrot|Here|2027-01-07T08:00|2027-01-07T09:00",
		"Side|Golf|There|2027-01-08T08:00|2027-01-08T09:00",
		"Side|Hotel|Lab|2027-01-12T09:00|2027-01-12T10:00"
	};
	static const char *const later[] = {
		"Side|Hotel|Lab|2027-01-05T09:00|2027-01-05T10:00",
		"Side|Golf|There|2027-01-08T08:00|2027-01-08T09:00",
		"Side|Hotel|Lab|2027-01-12T09:00|2027-01-12T10:00"
	};
	static const char events[] =
		SINGLE("s5", "AAMkOther", "Foxtrot", "Here", "2027-01-07T08:00:00", "2027-01-07T09:00:00") ","
		SINGLE("s6", "AAMkOther", "Golf", "There", "2027-01-08T08:00:00", "2027-01-08T09:00:00") ","
		"{\"id\":\"w2\",\"calendar\":\"AAMkOther\",\"type\":\"series\",\"subject\":\"Hotel\",\"location\":\"Lab\","
		"\"zone\":\"UTC\",\"start\":\"2027-01-05T09:00:00\",\"end\":\"2027-01-05T10:00:00\","
		"\"rule\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"tuesday\"],\"firstDayOfWeek\":\"sunday\"},"
		"\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-05\",\"numberOfOccurrences\":2}}}";
	char home[256];
	struct ce_calendar record;
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_poll\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR "," OTHER_CALENDAR, events, ",\"no_delta\":[\"AAMkOther\"]");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, MONTH_FROM, MONTH_TO, first, 4U, __LINE__);
	CHECK(calendar_record(home, "Side", &record));
	CHECK(record.mode == CE_MODE_POLL);
	CHECK(strcmp(record.month, "202701") == 0);

	/* Within the interval nothing of it is asked. */
	change("{\"op\":\"event_remove\",\"id\":\"s5\"}");
	ctrl_post("/reset", "{}");
	sync_wait(watch);
	CHECK(requests_to("AAMkOther") == 0U);
	lines_wait(home, MONTH_FROM, MONTH_TO, first, 4U, __LINE__);

	/* After it, the calendar is read whole and the removed event goes. */
	sleep_ms(5200);
	sync_wait(watch);
	lines_wait(home, MONTH_FROM, MONTH_TO, later, 3U, __LINE__);
	CHECK(requests_to("AAMkOther") >= 1U);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* A daemon killed half way goes on where it was: nothing lost and nothing twice. */
static void
test_killed(void)
{
	char home[256];
	char path[512];
	char mark_key[64];
	char *events;
	char *mark;
	char previous[512];
	struct ce_calendar record;
	struct lines lines;
	struct ol_db *db;
	unsigned damaged;
	size_t used;
	size_t room;
	size_t at;
	size_t length;
	void *value;
	unsigned changes;
	unsigned pages;
	int64_t start;
	pid_t accountd;
	pid_t daemon;

	printf("== test_killed\n");
	home_new(home, sizeof(home));
	room = 1000U * 256U;
	events = malloc(room);
	used = 0U;
	for (at = 0; at < 1000U; at++) {
		used += (size_t)snprintf(events + used, room - used,
					 "%s{\"id\":\"e%04zu\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"N%04zu\","
					 "\"zone\":\"UTC\",\"start\":\"2027-01-%02zuT%02zu:00:00\",\"end\":\"2027-01-%02zuT%02zu:30:00\"}",
					 at == 0U ? "" : ",", at, at, at % 28U + 1U, at % 24U, at % 28U + 1U, at % 24U);
	}
	load(MAIN_CALENDAR, events, ",\"page\":50");
	free(events);
	plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":200}}");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);

	/* The mark of the calendar changes with each page; kill after the third. */
	table_path(home, path, sizeof(path));
	previous[0] = '\0';
	changes = 0U;
	db = NULL;
	start = clock_ms();
	mark_key[0] = '\0';
	while (changes < 3U && clock_ms() - start < 30000) {
		sleep_ms(20);
		if (mark_key[0] == '\0' && calendar_record(home, "Calendar", &record))
			(void)snprintf(mark_key, sizeof(mark_key), "m/%s", record.stream);
		damaged = 0U;
		if (db == NULL && ol_db_open(path, 0U, &db, &damaged) != 0)
			continue;
		(void)ol_db_refresh(db, NULL);
		value = NULL;
		length = 0U;
		if (mark_key[0] == '\0' || ol_db_get(db, mark_key, &value, &length) != 0)
			continue;
		mark = value;
		if (strncmp(mark, previous, sizeof(previous) - 1U) != 0) {
			(void)snprintf(previous, sizeof(previous), "%.*s", (int)length, mark);
			changes++;
		}
		free(value);
	}
	CHECK(changes >= 3U);
	ol_db_close(db);
	kill_daemon(daemon);

	daemon = start_daemon(home, NOW_JAN);
	count_wait(home, 1000U, 60000, __LINE__);
	lines_read(home, MONTH_FROM, MONTH_TO, &lines);
	CHECK(lines.count == 1000U);
	for (at = 1U; at < lines.count; at++)
		CHECK(strcmp(lines.text[at - 1U], lines.text[at]) != 0);
	lines_free(&lines);
	pages = requests_to("/me/calendarView");
	CHECK(pages >= 20U);
	CHECK(pages <= 25U);
	printf("pages asked: %u\n", pages);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* A reading again that fails keeps what was there; one that starts again never loses count. */
static void
test_again(void)
{
	char home[256];
	char events[4096];
	size_t used;
	size_t at;
	size_t count;
	size_t least;
	struct lines lines;
	struct ol_watch *watch;
	int64_t start;
	pid_t accountd;
	pid_t daemon;

	printf("== test_again\n");
	home_new(home, sizeof(home));
	used = 0U;
	for (at = 0; at < 10U; at++) {
		used += (size_t)snprintf(events + used, sizeof(events) - used,
					 "%s{\"id\":\"p%zu\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"P%zu\","
					 "\"zone\":\"UTC\",\"start\":\"2027-01-1%zuT10:00:00\",\"end\":\"2027-01-1%zuT11:00:00\"}",
					 at == 0U ? "" : ",", at, at, at, at);
	}
	load(MAIN_CALENDAR, events, ",\"page\":2");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	count_wait(home, 10U, 15000, __LINE__);

	/* The second page of the reading again fails. */
	change("{\"op\":\"expire_marks\"}");
	plan("{\"path\":\"/me/calendarView/delta\",\"from\":3,\"count\":null,\"do\":{\"status\":500,\"reason\":\"generalException\"}}");
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	CHECK(wait_account(watch, "waiting", "service", 20000));
	CHECK(lines_count(home, MONTH_FROM, MONTH_TO) == 10U);
	ol_watch_close(watch);
	stop_daemon(daemon);

	/* Read again from the start, slowly, with one removed at the service. */
	change("{\"op\":\"event_remove\",\"id\":\"p3\"}");
	change("{\"op\":\"expire_marks\"}");
	plan("{\"path\":\"/me/calendarView/delta\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":150}}");
	daemon = start_daemon(home, NOW_JAN);
	least = 100U;
	start = clock_ms();
	for (;;) {
		count = lines_count(home, MONTH_FROM, MONTH_TO);
		if (count < least)
			least = count;
		if (count == 9U && requests_to("/me/calendarView/delta") >= 6U)
			break;
		if (clock_ms() - start > 30000) {
			CHECK(!"the reading again did not end");
			break;
		}
		sleep_ms(30);
	}
	CHECK(least == 9U);
	lines_read(home, MONTH_FROM, MONTH_TO, &lines);
	CHECK(lines.count == 9U);
	for (at = 0; at < lines.count; at++)
		CHECK(strncmp(lines.text[at], "Calendar|P3|", 12U) != 0);
	lines_free(&lines);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* A new month moves the window; the old events show until the new ones are all there. */
static void
test_month(void)
{
	static const char *const january[] = {
		"Calendar|Jan26|X|2026-01-15T10:00|2026-01-15T11:00",
		"Calendar|Mid|X|2027-01-12T10:00|2027-01-12T11:00"
	};
	static const char *const february[] = {
		"Calendar|Mid|X|2027-01-12T10:00|2027-01-12T11:00",
		"Calendar|New29|X|2029-01-15T10:00|2029-01-15T11:00"
	};
	static const char events[] =
		SINGLE("m1", "AAMkMain", "Jan26", "X", "2026-01-15T10:00:00", "2026-01-15T11:00:00") ","
		SINGLE("m2", "AAMkMain", "Mid", "X", "2027-01-12T10:00:00", "2027-01-12T11:00:00") ","
		SINGLE("m3", "AAMkMain", "New29", "X", "2029-01-15T10:00:00", "2029-01-15T11:00:00");
	char home[256];
	struct ce_calendar record;
	struct lines lines;
	int64_t start;
	unsigned partial;
	pid_t accountd;
	pid_t daemon;

	printf("== test_month\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR, events, ",\"page\":1");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	lines_wait(home, WIDE_FROM, WIDE_TO, january, 2U, __LINE__);
	stop_daemon(daemon);

	plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":500}}");
	daemon = start_daemon(home, NOW_FEB);
	partial = 0U;
	start = clock_ms();
	/* The table takes the new window at once, and the record of the month after it. */
	for (;;) {
		memset(&record, 0, sizeof(record));
		(void)calendar_record(home, "Calendar", &record);
		lines_read(home, WIDE_FROM, WIDE_TO, &lines);
		if (strcmp(record.month, "202702") == 0) {
			lines_free(&lines);
			break;
		}
		if (lines.count >= 2U && strncmp(lines.text[0], "Calendar|Jan26|", 15U) == 0 && requests_to("/calendarView") >= 1U)
			partial++;
		else if (requests_to("/calendarView") >= 1U && !lines_are(&lines, february, 2U))
			CHECK(!"an old event left before the new window was whole");
		lines_free(&lines);
		if (clock_ms() - start > 30000) {
			CHECK(!"the new month did not come");
			break;
		}
		sleep_ms(50);
	}
	CHECK(partial > 0U);
	lines_wait(home, WIDE_FROM, WIDE_TO, february, 2U, __LINE__);
	CHECK(calendar_record(home, "Calendar", &record));
	CHECK(strcmp(record.from, "20260201") == 0);
	CHECK(strcmp(record.to, "20290131") == 0);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* Elements that cannot be kept are left out, and only they. */
static void
test_unreadable(void)
{
	static const char *const bad[] = {
		"\"start\":5",
		"\"start\":\"2027-01-10\"",
		"\"start\":{\"dateTime\":\"garbage\",\"timeZone\":\"UTC\"}",
		"\"start\":{\"timeZone\":\"UTC\"}",
		"\"end\":{\"dateTime\":\"2027-13-01T00:00:00.0000000\",\"timeZone\":\"UTC\"}",
		"\"end\":[]",
		"\"id\":7",
		"\"id\":\"\"",
		"\"id\":null",
		"\"start\":{\"dateTime\":5,\"timeZone\":\"UTC\"}"
	};
	static const char *const good[] = {
		"Calendar|Good1|X|2027-01-05T10:00|2027-01-05T11:00",
		"Calendar|Good2|X|2027-01-25T10:00|2027-01-25T11:00"
	};
	char home[256];
	char long_id[2050];
	char *events;
	size_t room;
	size_t used;
	size_t at;
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_unreadable\n");
	home_new(home, sizeof(home));
	room = 16384U;
	events = malloc(room);
	used = (size_t)snprintf(events, room, "%s",
				SINGLE("g1", "AAMkMain", "Good1", "X", "2027-01-05T10:00:00", "2027-01-05T11:00:00"));
	for (at = 0; at < sizeof(bad) / sizeof(bad[0]); at++) {
		used += (size_t)snprintf(events + used, room - used,
					 ",{\"id\":\"b%zu\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Bad\","
					 "\"zone\":\"UTC\",\"start\":\"2027-01-06T10:00:00\",\"end\":\"2027-01-06T11:00:00\",\"fields\":{%s}}",
					 at, bad[at]);
	}
	memset(long_id, 'x', 2049U);
	long_id[2049] = '\0';
	used += (size_t)snprintf(events + used, room - used,
				 ",{\"id\":\"%s\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Bad\","
				 "\"zone\":\"UTC\",\"start\":\"2027-01-07T10:00:00\",\"end\":\"2027-01-07T11:00:00\"}", long_id);
	(void)snprintf(events + used, room - used, ",%s",
		       SINGLE("g2", "AAMkMain", "Good2", "X", "2027-01-25T10:00:00", "2027-01-25T11:00:00"));
	load(MAIN_CALENDAR, events, "");
	free(events);
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, WIDE_FROM, WIDE_TO, good, 2U, __LINE__);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* Pages larger than the daemon takes are asked for with fewer items. */
static void
test_large(void)
{
	char home[256];
	char *events;
	size_t room;
	size_t used;
	size_t at;
	pid_t accountd;
	pid_t daemon;

	printf("== test_large\n");
	home_new(home, sizeof(home));
	room = 60U * 256U;
	events = malloc(room);
	used = 0U;
	for (at = 0; at < 60U; at++) {
		used += (size_t)snprintf(events + used, room - used,
					 "%s{\"id\":\"L%02zu\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"L%02zu\","
					 "\"zone\":\"UTC\",\"start\":\"2027-01-05T10:00:00\",\"end\":\"2027-01-05T11:00:00\",\"body_size\":300000}",
					 at == 0U ? "" : ",", at, at);
	}
	load(MAIN_CALENDAR, events, "");
	free(events);
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	count_wait(home, 60U, 30000, __LINE__);
	CHECK(requests_to("/me/calendarView") >= 4U);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* A calendar the service keeps refusing does not stop the others. */
static void
test_failing(void)
{
	static const char *const one[] = {
		"Side|Kilo|X|2027-01-05T10:00|2027-01-05T11:00"
	};
	static const char *const two[] = {
		"Side|Kilo|X|2027-01-05T10:00|2027-01-05T11:00",
		"Side|Lima|X|2027-01-06T10:00|2027-01-06T11:00"
	};
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_failing\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR "," OTHER_CALENDAR,
	     SINGLE("k1", "AAMkOther", "Kilo", "X", "2027-01-05T10:00:00", "2027-01-05T11:00:00"), "");
	plan("{\"path\":\"^/v1\\\\.0/me/calendarView\",\"from\":1,\"count\":null,\"do\":{\"status\":400,\"reason\":\"ErrorInvalidRequest\"}}");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	lines_wait(home, MONTH_FROM, MONTH_TO, one, 1U, __LINE__);
	CHECK(requests_to("GET /v1.0/me/calendarView") >= 1U);
	CHECK(wait_account(watch, "idle", NULL, 20000));
	change("{\"op\":\"event_put\",\"event\":%s}",
	       SINGLE("k2", "AAMkOther", "Lima", "X", "2027-01-06T10:00:00", "2027-01-06T11:00:00"));
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	lines_wait(home, MONTH_FROM, MONTH_TO, two, 2U, __LINE__);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* Rounds that run out of time go on until both calendars are whole. */
static void
test_rounds(void)
{
	char home[256];
	char *events;
	size_t room;
	size_t used;
	size_t at;
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_rounds\n");
	home_new(home, sizeof(home));
	room = 200U * 256U;
	events = malloc(room);
	used = 0U;
	for (at = 0; at < 200U; at++) {
		used += (size_t)snprintf(events + used, room - used,
					 "%s{\"id\":\"r%03zu\",\"calendar\":\"%s\",\"type\":\"single\",\"subject\":\"R%03zu\","
					 "\"zone\":\"UTC\",\"start\":\"2027-01-05T10:00:00\",\"end\":\"2027-01-05T11:00:00\"}",
					 at == 0U ? "" : ",", at, at % 2U == 0U ? "AAMkMain" : "AAMkOther", at);
	}
	load(MAIN_CALENDAR "," OTHER_CALENDAR, events, ",\"page\":5");
	free(events);
	plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":100}}");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	count_wait(home, 200U, 40000, __LINE__);
	CHECK(wait_account(watch, "idle", "", 20000));
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* The removed turns' names of the series shown under a title, in order, with commas; 0: no such series. */
static int
gone_read(
	const char *home,
	const char *title,
	char *out,
	size_t room)
{
	struct ca_view *view;
	const struct ce_group *group;
	const char **names;
	const char *shown;
	size_t used;
	size_t at;
	size_t event;
	size_t name;
	int found;

	out[0] = '\0';
	view = view_read(home);
	if (view == NULL)
		return 0;
	found = 0;
	for (at = 0; at < view->count && !found; at++) {
		for (event = 0; event < view->calendars[at].count && !found; event++) {
			group = view->calendars[at].events[event].group;
			shown = group->master->title;
			if (shown == NULL || strcmp(shown, title) != 0)
				continue;
			found = 1;
			names = calloc(group->gone_count + 1U, sizeof(*names));
			if (names == NULL)
				break;
			for (name = 0; name < group->gone_count; name++)
				names[name] = group->gone[name];
			qsort(names, group->gone_count, sizeof(*names), name_compare);
			used = 0U;
			for (name = 0; name < group->gone_count && used + CE_NAME_ROOM + 1U < room; name++)
				used += (size_t)snprintf(out + used, room - used, "%s%s", name == 0U ? "" : ",", names[name]);
			free(names);
		}
	}
	ca_view_free(view);
	return found;
}

static int
name_compare(
	const void *a,
	const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* Waits until a series shows exactly the removed turns named. */
static void
gone_wait(
	const char *home,
	const char *title,
	const char *expected,
	int line)
{
	char got[1024];
	int64_t start;
	int found;

	start = clock_ms();
	for (;;) {
		found = gone_read(home, title, got, sizeof(got));
		if (found && strcmp(got, expected) == 0)
			return;
		if (clock_ms() - start > 15000) {
			do_check(0, line, "the removed turns are not the expected ones");
			printf("  got: %s%s\n", found ? "" : "(no series) ", got);
			return;
		}
		sleep_ms(100);
	}
}

/* Turns removed at the service are among the series' removed turns, the master in the delta or not. */
static void
test_removed(void)
{
	static const char *const later[] = {
		"Calendar|Delta|Room W|2027-01-04T15:00|2027-01-04T16:00",
		"Calendar|Alpha|Room 1|2027-01-12T00:00|2027-01-12T01:00",
		"Calendar|Bravo||2027-01-15T00:00|2027-01-16T00:00",
		"Calendar|Delta moved|Room 2|2027-01-19T17:00|2027-01-19T18:00",
		"Calendar|Charlie|Cafe|2027-01-20T13:30|2027-01-20T14:00"
	};
	static const char *const options[] = { ",\"master_in_delta\":true", ",\"master_in_delta\":false" };
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_removed\n");
	for (at = 0; at < sizeof(options) / sizeof(options[0]); at++) {
		home_new(home, sizeof(home));
		load(MAIN_CALENDAR, BASE_EVENTS, options[at]);
		accountd = start_accountd(home);
		daemon = start_daemon(home, NOW_JAN);
		watch = watch_open(home);
		CHECK(wait_account(watch, "idle", "", 20000));
		lines_wait(home, MONTH_FROM, MONTH_TO, base_month, BASE_COUNT, __LINE__);
		gone_wait(home, "Delta", "20270125T100000", __LINE__);
		CHECK(requests_to("/me/events/w1") == 1U);

		/* Removed at the service later: the next round asks the master once more. */
		change("{\"op\":\"turn_cancel\",\"id\":\"w1\",\"date\":\"2027-01-11\"}");
		ctrl_post("/reset", "{}");
		sync_wait(watch);
		gone_wait(home, "Delta", "20270111T100000,20270125T100000", __LINE__);
		lines_wait(home, MONTH_FROM, MONTH_TO, later, 5U, __LINE__);
		CHECK(requests_to("/me/events/w1") == 1U);

		/* Quiet rounds leave them there. */
		ctrl_post("/reset", "{}");
		sync_wait(watch);
		sync_wait(watch);
		CHECK(requests_to("/me/events/") == 0U);
		gone_wait(home, "Delta", "20270111T100000,20270125T100000", __LINE__);
		ol_watch_close(watch);
		stop_daemon(daemon);
		stop_process(accountd);
	}
}

#define D_HUNDRED \
	"{\"id\":\"d1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Daily\",\"zone\":\"UTC\"," \
	"\"start\":\"2027-01-04T09:00:00\",\"end\":\"2027-01-04T09:30:00\"," \
	"\"rule\":{\"pattern\":{\"type\":\"daily\",\"interval\":1},\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-04\"," \
	"\"numberOfOccurrences\":100}},\"cancelled\":[\"2027-01-06\"]}"

/*
 * A series removed whole asks for its master at most once, however many turns
 * go; after the marks expire the removed turns are there again.
 */
static void
test_removed_series(void)
{
	static const char *const options[] = { ",\"master_in_delta\":true", ",\"master_in_delta\":false,\"page\":10" };
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_removed_series\n");
	for (at = 0; at < sizeof(options) / sizeof(options[0]); at++) {
		home_new(home, sizeof(home));
		load(MAIN_CALENDAR, D_HUNDRED, options[at]);
		accountd = start_accountd(home);
		daemon = start_daemon(home, NOW_JAN);
		watch = watch_open(home);
		CHECK(wait_account(watch, "idle", "", 20000));
		count_wait(home, 99U, 20000, __LINE__);
		gone_wait(home, "Daily", "20270106T090000", __LINE__);

		change("{\"op\":\"expire_marks\"}");
		ctrl_post("/reset", "{}");
		sync_wait(watch);
		CHECK(requests_to("/me/events/d1") == 1U);
		count_wait(home, 99U, 20000, __LINE__);
		gone_wait(home, "Daily", "20270106T090000", __LINE__);

		change("{\"op\":\"event_remove\",\"id\":\"d1\"}");
		ctrl_post("/reset", "{}");
		sync_wait(watch);
		count_wait(home, 0U, 20000, __LINE__);
		CHECK(requests_to("/me/events/d1") <= 1U);
		ol_watch_close(watch);
		stop_daemon(daemon);
		stop_process(accountd);
	}
}

/* A calendar without a delta, read whole, keeps the removed turns too. */
static void
test_removed_whole(void)
{
	static const char events[] =
		"{\"id\":\"w2\",\"calendar\":\"AAMkOther\",\"type\":\"series\",\"subject\":\"Hotel\",\"location\":\"Lab\","
		"\"zone\":\"UTC\",\"start\":\"2027-01-05T09:00:00\",\"end\":\"2027-01-05T10:00:00\","
		"\"rule\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"tuesday\"],\"firstDayOfWeek\":\"sunday\"},"
		"\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-05\",\"numberOfOccurrences\":3}}}";
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_removed_whole\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR "," OTHER_CALENDAR, events, ",\"no_delta\":[\"AAMkOther\"]");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	count_wait(home, 3U, 20000, __LINE__);
	gone_wait(home, "Hotel", "", __LINE__);
	change("{\"op\":\"turn_cancel\",\"id\":\"w2\",\"date\":\"2027-01-12\"}");
	sleep_ms(5200);
	ctrl_post("/reset", "{}");
	sync_wait(watch);
	count_wait(home, 2U, 20000, __LINE__);
	gone_wait(home, "Hotel", "20270112T090000", __LINE__);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}

/* A master that cannot be had leaves the page for later and the table as it was. */
static void
test_removed_failing(void)
{
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;
	int64_t start;

	printf("== test_removed_failing\n");
	home_new(home, sizeof(home));
	load(MAIN_CALENDAR, BASE_EVENTS, ",\"master_in_delta\":false");
	accountd = start_accountd(home);
	daemon = start_daemon(home, NOW_JAN);
	watch = watch_open(home);
	CHECK(wait_account(watch, "idle", "", 20000));
	lines_wait(home, MONTH_FROM, MONTH_TO, base_month, BASE_COUNT, __LINE__);

	change("{\"op\":\"turn_cancel\",\"id\":\"w1\",\"date\":\"2027-01-11\"}");
	plan("{\"path\":\"/me/events/w1$\",\"from\":1,\"count\":null,\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}}");
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	start = clock_ms();
	while (requests_to("/me/events/w1") == 0U && clock_ms() - start < 20000)
		sleep_ms(50);
	CHECK(requests_to("/me/events/w1") != 0U);
	sleep_ms(500);
	lines_wait(home, MONTH_FROM, MONTH_TO, base_month, BASE_COUNT, __LINE__);
	gone_wait(home, "Delta", "20270125T100000", __LINE__);

	plan("");
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	count_wait(home, BASE_COUNT - 1U, 30000, __LINE__);
	gone_wait(home, "Delta", "20270111T100000,20270125T100000", __LINE__);
	ol_watch_close(watch);
	stop_daemon(daemon);
	stop_process(accountd);
}
