/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync changing and removing one turn of a series at
 * Microsoft Graph.
 *
 * The daemon reads the fake service's series into the account's table; the
 * changes of one turn are made from the view Calendar reads and put into the
 * incoming directory.  The cases are turns the table holds and turns it does
 * not, moved turns, turns and series removed elsewhere, turns nobody knows,
 * clock changes of the series' zone, every request cut or refused and the
 * daemon killed, somebody else's change of the turn, other people in it, a
 * turn moved over another, and a new series with removed turns.  The test
 * reads what the service holds and received, and the account's table.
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

/* The day the daemon is told it is: 2027-01-10. */
#define NOW_JAN		1799539200LL

/* All the days of the window. */
#define WIDE_FROM	1735689600LL		/* 2025-01-01 */
#define WIDE_TO		1893456000LL		/* 2030-01-01 */

#define CALENDARS \
	"{\"id\":\"AAMkMain\",\"name\":\"Calendar\",\"canEdit\":true,\"isDefaultCalendar\":true}"

#define OTHER_GUEST \
	"[{\"type\":\"required\",\"status\":{\"response\":\"none\"}," \
	"\"emailAddress\":{\"name\":\"Other\",\"address\":\"other@example.com\"}}]"

#define WEEKLY_RULE(day, first, count) \
	"{\"pattern\":{\"type\":\"weekly\",\"interval\":1,\"daysOfWeek\":[\"" day "\"],\"firstDayOfWeek\":\"sunday\"}," \
	"\"range\":{\"type\":\"numbered\",\"startDate\":\"" first "\",\"numberOfOccurrences\":" count "}}"

/* A series of four Tuesdays in Tokyo, with the changed turns and fields given. */
#define SERIES(changes, extra) \
	"{\"id\":\"w1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Weekly\",\"location\":\"Hall\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-12T10:00:00\",\"end\":\"2027-01-12T11:00:00\"," \
	"\"rule\":" WEEKLY_RULE("tuesday", "2027-01-12", "4") "," \
	"\"changes\":{" changes "},\"fields\":{\"body\":{\"contentType\":\"text\",\"content\":\"w\"}" extra "}}"

#define SIX_SERIES \
	"{\"id\":\"w2\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Sixfold\",\"location\":\"Hall\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-12T10:00:00\",\"end\":\"2027-01-12T11:00:00\"," \
	"\"rule\":" WEEKLY_RULE("tuesday", "2027-01-12", "6") "}"

/* A series of three Mondays of whole days. */
#define DAY_SERIES \
	"{\"id\":\"a1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Chores\",\"location\":\"\"," \
	"\"zone\":\"UTC\",\"start\":\"2027-01-18T00:00:00\",\"end\":\"2027-01-19T00:00:00\",\"all_day\":true," \
	"\"rule\":" WEEKLY_RULE("monday", "2027-01-18", "3") "}"

#define YEAR_SERIES(changes) \
	"{\"id\":\"y1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Anniversary\",\"location\":\"\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-14T10:00:00\",\"end\":\"2027-01-14T11:00:00\"," \
	"\"rule\":{\"pattern\":{\"type\":\"absoluteYearly\",\"interval\":1,\"month\":1,\"dayOfMonth\":14}," \
	"\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-14\",\"numberOfOccurrences\":3}}," \
	"\"changes\":{" changes "}}"

/* Sundays in New York over the clock's change, forward and back. */
#define NEW_YORK(id, subject, first) \
	"{\"id\":\"" id "\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"" subject "\",\"location\":\"\"," \
	"\"zone\":\"America/New_York\",\"zone_label\":\"Eastern Standard Time\"," \
	"\"start\":\"" first "T09:00:00\",\"end\":\"" first "T10:00:00\"," \
	"\"rule\":" WEEKLY_RULE("sunday", first, "3") "}"

/* A morning in Tokyo, the day before in UTC. */
#define MORNING \
	"{\"id\":\"m1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Run\",\"location\":\"\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-12T08:00:00\",\"end\":\"2027-01-12T08:30:00\"," \
	"\"rule\":" WEEKLY_RULE("tuesday", "2027-01-12", "3") "}"

/* Eight days in a row in Tokyo. */
#define DAILY \
	"{\"id\":\"d1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Daily\",\"location\":\"\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-12T10:00:00\",\"end\":\"2027-01-12T11:00:00\"," \
	"\"rule\":{\"pattern\":{\"type\":\"daily\",\"interval\":1}," \
	"\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-12\",\"numberOfOccurrences\":8}}}"

/* Four Mondays of whole days. */
#define DAY_FOUR \
	"{\"id\":\"a2\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Chores\",\"location\":\"\"," \
	"\"zone\":\"UTC\",\"start\":\"2027-01-18T00:00:00\",\"end\":\"2027-01-19T00:00:00\",\"all_day\":true," \
	"\"rule\":" WEEKLY_RULE("monday", "2027-01-18", "4") "}"

/* Four Sundays in New York over the clock's change forward. */
#define NEW_YORK_FOUR \
	"{\"id\":\"n4\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Spring\",\"location\":\"\"," \
	"\"zone\":\"America/New_York\",\"zone_label\":\"Eastern Standard Time\"," \
	"\"start\":\"2027-02-28T09:00:00\",\"end\":\"2027-02-28T10:00:00\"," \
	"\"rule\":" WEEKLY_RULE("sunday", "2027-02-28", "4") "}"

/* Four mornings in Tokyo, each the day before in UTC. */
#define MORNING_FOUR \
	"{\"id\":\"m4\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Run\",\"location\":\"\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-12T08:00:00\",\"end\":\"2027-01-12T08:30:00\"," \
	"\"rule\":" WEEKLY_RULE("tuesday", "2027-01-12", "4") "}"

/* The lines of the six Tuesdays after "this and later" at the third, with 9 February removed. */
#define SIX_LATER_WITHOUT_09 \
	"Sixfold|01-12T01:00;Sixfold|01-19T01:00;Later|01-26T01:00;Later|02-02T01:00;Later|02-16T01:00;"

#define GUESTS_ON(day)	"\"" day "\":{\"fields\":{\"attendees\":" OTHER_GUEST "}}"
#define MOVED_19	"\"2027-01-19\":{\"start\":\"2027-01-21T10:00:00\",\"end\":\"2027-01-21T11:00:00\"}"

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

/* One operation of the user on a series or one of its turns. */
struct op {
	const char *on;		/* the series' title */
	const char *title;
	const char *place;
	const char *start;
	const char *end;
	int remove;
	unsigned reach;
	const char *name;	/* of the turn */
	int tell;
	const char *meanwhile;	/* a change of the service made before it is sent */
	int hold;		/* the daemon is not told, it is not running */
	const char *rule;	/* a new repetition, or NULL */
	void (*alter)(struct ol_change *change);	/* rewrites each change before it is put, or NULL */
	int first_only;		/* only the first change is put */
};

/* The changes one operation made. */
struct sent {
	char uuid[2][37];
	size_t count;
	char key[OL_DB_KEY_MAX + 1U];	/* the series' */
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
static unsigned stop_skip;	/* stop points passed before the daemon is killed */

static void do_check(int cond, int line, const char *text);
static void sleep_ms(int ms);
static int ctrl_request(const char *method, const char *path, const char *body, char *out, size_t room);
static void ctrl_post(const char *path, const char *body);
static void load(const char *events, const char *options);
static void plan(const char *rules);
static unsigned requests_to(const char *part);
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
static void queued_read(const char *home, const char *uuid, struct queued *queued);
static int recorded_done(const char *home, const char *uuid);
static int wait_done(const char *home, const char *uuid, int timeout_ms);
static int wait_blocked(const char *home, const char *uuid, const char *word, int timeout_ms);
static void setup(char *home, size_t room, const char *events, const char *options, const char *stop, struct ol_watch **watch, pid_t *accountd, pid_t *daemon);
static void teardown(struct ol_watch *watch, pid_t accountd, pid_t daemon);
static unsigned data_count(const char *list);
static struct ca_view *view_read(const char *home);
static void lines_read(const char *home, struct lines *lines);
static void lines_sort(struct lines *lines);
static int line_compare(const void *a, const void *b);
static int line_add(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void op_init(struct op *op, const char *on);
static void submit(const char *home, struct ol_watch *watch, const struct op *op, struct sent *sent);
static struct ce_item *item_read(const char *home, const char *key, int *gone);
static void wait_killed(pid_t daemon);
static void turn_key(const char *id, char *key, size_t room);
static void drop_record(const char *home, const char *id);
static void submit_absent(const char *home, struct ol_watch *watch, struct op *op, const char *id, pid_t *daemon, struct sent *sent);
static void op_turn(struct op *op, const char *on, const char *name, int remove);
static int removed_are(const char *turns);
static int change_is(const char *series, const char *day, const char *key, const char *value);
static int wait_dropped(const char *home, const char *id, int timeout_ms);
static unsigned events_named(const char *prefix);
static int cancelled_are(const char *series, const char *days);
static int wait_empty(const char *home, int timeout_ms);
static int64_t clock_ms(void);
static struct mj_value * data_read(void);
static unsigned mail_count(void);
static void test_held(void);
static void test_moved(void);
static void test_far(void);
static void test_gone(void);
static void test_zones(void);
static void test_faults(void);
static void test_kills(void);
static void test_elsewhere(void);
static void test_guests(void);
static void test_crossing(void);
static void test_later_gone(void);
static void sync_now(struct ol_watch *watch);
static int wait_split(const char *home, const struct sent *sent, int timeout_ms);
static void cancel_turn(const char *series, const char *day);
static void service_lines(char *out, size_t room);
static int lines_are(const char *wanted, int timeout_ms);
static int lines_have(const char *wanted);
static int wait_unshown(const char *home, const char *line, int timeout_ms);
static void split_later(struct op *op, const char *on, const char *name);
static int wait_unsure(const char *home, const char *uuid, int timeout_ms);
static void first_sent_age(const char *home, int64_t seconds);
static void alter_add_gone(struct ol_change *change);
static void alter_copy(struct ol_change *change);
static void alter_no_rules(struct ol_change *change);
static void test_split_gone(void);
static void test_split_moved(void);
static void test_split_misread(void);
static void test_split_rule(void);
static void test_split_faults(void);
static void test_split_probe(void);
static void test_split_none(void);
static void alter_see_gone(struct ol_change *change);
static int wait_exdate(const char *home, const char *key, const char *line, int timeout_ms);
static void test_removed_named(void);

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

/* Gives the fake service the calendars and events, and clears its plan. */
static void
load(
	const char *events,
	const char *options)
{
	size_t room;
	char *body;

	room = strlen(CALENDARS) + strlen(events) + strlen(options) + 128U;
	body = malloc(room);
	(void)snprintf(body, room, "{\"op\":\"load\",\"data\":{\"calendars\":[%s],\"events\":[%s]%s}}", CALENDARS, events, options);
	ctrl_post("/change", body);
	free(body);
	plan("");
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

/*
 * Starts the daemon; stop names a stop point it is killed at once, or NULL,
 * and stop_skip how many times it is passed first.
 */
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
		(void)setenv("CALENDARSYNC_CA", ca_path, 1);
		(void)setenv("CALENDARSYNC_NOW", when, 1);
		if (stop != NULL) {
			(void)snprintf(when, sizeof(when), "%u", stop_skip);
			(void)setenv("CALENDARSYNC_STOP_SKIP", when, 1);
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
	load(events, options);
	*accountd = start_accountd(home);
	*daemon = start_daemon(home, stop);
	*watch = watch_open(home);
	CHECK(wait_account(*watch, "idle", 20000));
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

/* The mails the service sent to other people. */
static unsigned
mail_count(void)
{
	struct mj_value *data;
	struct mj_value *entry;
	unsigned total;

	data = data_read();
	total = 0U;
	for (entry = mj_get(data, "mails") != NULL ? mj_get(data, "mails")->child : NULL; entry != NULL; entry = entry->next)
		total += (unsigned)atoi(entry->text);
	mj_free(data);
	return total;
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
	op->reach = CE_REACH_ALL;
}

/*
 * Makes the changes of one operation on the series of a title or one of its
 * turns, as Calendar does from its view, lets the service change meanwhile, and
 * puts them into the account's directory.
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

	/* The values of the edit over those of the turn named. */
	wanted = *found->group->master;
	if (op->name != NULL)
		when_make(op->name, &wanted.start);
	if (op->title != NULL)
		wanted.title = (char *)op->title;
	if (op->place != NULL)
		wanted.place = (char *)op->place;
	if (op->start != NULL) {
		when_make(op->start, &wanted.start);
		when_make(op->end, &wanted.end);
	}
	memset(&edit, 0, sizeof(edit));
	edit.event = &wanted;
	if (op->title != NULL)
		edit.fields |= CE_F_TITLE;
	if (op->place != NULL)
		edit.fields |= CE_F_PLACE;
	if (op->start != NULL)
		edit.fields |= CE_F_WHEN;
	if (op->rule != NULL) {
		edit.rule = op->rule;
		edit.fields |= CE_F_RULE;
	}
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
		if (at != 0U && op->first_only != 0)
			break;
		if (op->alter != NULL)
			op->alter(&changes.change[at]);
		CHECK(ol_incoming_put(directory, &changes.change[at], -1, sent->uuid[at]) == 0);
		sent->count++;
	}
	ce_changes_clear(&changes);
	if (op->hold == 0)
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

/* The table's key of an event of the calendar. */
static void
turn_key(
	const char *id,
	char *key,
	size_t room)
{
	char stream[CE_STREAM_ROOM];

	CHECK(ce_stream_of("AAMkMain", stream) == 0);
	CHECK(ol_key(key, room, stream, id) == 0);
}

/* Takes a record out of the table while no daemon runs. */
static void
drop_record(
	const char *home,
	const char *id)
{
	struct ol_db *db;
	struct ol_batch *batch;
	char path[512];
	char key[OL_DB_KEY_MAX + 1U];
	unsigned damaged;
	void *value;
	size_t length;

	turn_key(id, key, sizeof(key));
	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	CHECK(ol_db_open(path, OL_DB_WRITE, &db, &damaged) == 0);
	if (db == NULL)
		return;
	value = NULL;
	CHECK(ol_db_get(db, key, &value, &length) == 0);
	free(value);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_delete(batch, key) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	ol_db_close(db);
}

/*
 * The change of one operation, with the turns' records named taken out of the
 * table first, so that the daemon has to find them at the service.
 */
static void
submit_absent(
	const char *home,
	struct ol_watch *watch,
	struct op *op,
	const char *id,
	pid_t *daemon,
	struct sent *sent)
{
	stop_daemon(*daemon);
	op->hold = 1;
	submit(home, watch, op, sent);
	if (id != NULL)
		drop_record(home, id);
	*daemon = start_daemon(home, NULL);
}

/* Changes a turn's title with the operation, the rest by the given words. */
static void
op_turn(
	struct op *op,
	const char *on,
	const char *name,
	int remove)
{
	op_init(op, on);
	op->reach = CE_REACH_ONE;
	op->name = name;
	op->remove = remove;
}

/* Whether the service removed exactly the turns named, "a,b". */
static int
removed_are(
	const char *turns)
{
	struct mj_value *data;
	struct mj_value *entry;
	char list[512];
	size_t used;

	data = data_read();
	list[0] = '\0';
	used = 0U;
	for (entry = mj_get(data, "removals") != NULL ? mj_get(data, "removals")->child : NULL; entry != NULL; entry = entry->next) {
		(void)snprintf(list + used, sizeof(list) - used, "%s%s", used != 0U ? "," : "", entry->text);
		used = strlen(list);
	}
	mj_free(data);
	if (strcmp(list, turns) != 0)
		printf("  removed %s\n", list);
	return strcmp(list, turns) == 0;
}

/* A member of a turn's change at the service; "" when there is none. */
static int
change_is(
	const char *series,
	const char *day,
	const char *key,
	const char *value)
{
	struct mj_value *data;
	const char *text;
	int same;

	data = data_read();
	text = ol_json_text(mj_get(mj_get(mj_get(mj_get(data, "events"), series), "changes"), day), key);
	same = strcmp(text != NULL ? text : "", value) == 0;
	if (!same)
		printf("  %s of %s is %s\n", key, day, text != NULL ? text : "(none)");
	mj_free(data);
	return same;
}

/* Waits until the table's record of a turn is gone. */
static int
wait_dropped(
	const char *home,
	const char *id,
	int timeout_ms)
{
	char key[OL_DB_KEY_MAX + 1U];
	struct ce_item *item;
	int64_t start;

	turn_key(id, key, sizeof(key));
	start = clock_ms();
	for (;;) {
		item = item_read(home, key, NULL);
		ce_item_free(item);
		if (item == NULL)
			return 1;
		if (clock_ms() - start > timeout_ms)
			return 0;
		sleep_ms(100);
	}
}

/* A turn the table holds: one reading of it and one change. */
static void
test_held(void)
{
	static const struct {
		const char *on;
		const char *name;
		const char *series;
		const char *day;
		const char *title;
	} cases[] = {
		{ "Weekly", "20270119T100000", "w1", "2027-01-19", "Plain" },
		{ "Weekly", "20270126T100000", "w1", "2027-01-26", "Again" },
		{ "Chores", "20270125", "a1", "2027-01-25", "Sweep" }
	};
	char home[256];
	char id[64];
	char key[OL_DB_KEY_MAX + 1U];
	char turns[128];
	struct ol_watch *watch;
	struct ce_item *item;
	struct lines lines;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_held\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), SERIES("\"2027-01-26\":{\"subject\":\"Before\"}", "") "," DAY_SERIES, "", NULL, &watch, &accountd, &daemon);
		op_turn(&op, cases[at].on, cases[at].name, 0);
		op.title = cases[at].title;
		plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":3000}}");
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		(void)snprintf(id, sizeof(id), "%s.o.%s", cases[at].series, cases[at].day);
		(void)snprintf(turns, sizeof(turns), "GET /v1.0/me/events/%s", id);
		CHECK(requests_to(turns) == 1U);
		CHECK(requests_to("/instances") == 0U);
		CHECK(requests_to("PATCH ") == 1U);
		CHECK(change_is(cases[at].series, cases[at].day, "subject", cases[at].title));
		turn_key(id, key, sizeof(key));
		item = item_read(home, key, NULL);
		CHECK(item != NULL && item->kind == CE_ITEM_CHANGE && strcmp(item->event->title, cases[at].title) == 0);
		CHECK(item != NULL && strcmp(item->event->original, cases[at].name) == 0);
		ce_item_free(item);
		teardown(watch, accountd, daemon);
	}

	/* A removed one goes from the service and the table. */
	setup(home, sizeof(home), SERIES("", "") "," DAY_SERIES, "", NULL, &watch, &accountd, &daemon);
	op_turn(&op, "Weekly", "20270119T100000", 1);
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(removed_are("w1.o.2027-01-19"));
	CHECK(wait_dropped(home, "w1.o.2027-01-19", 5000));
	op_turn(&op, "Chores", "20270201", 1);
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(removed_are("w1.o.2027-01-19,a1.o.2027-02-01"));
	sleep_ms(1500);
	CHECK(wait_account(watch, "idle", 10000));
	lines_read(home, &lines);
	CHECK(strstr(lines.text, "Weekly|01-19") == NULL && strstr(lines.text, "Chores|02-01") == NULL);
	CHECK(strstr(lines.text, "Weekly|01-12") != NULL && strstr(lines.text, "Chores|01-25") != NULL);
	teardown(watch, accountd, daemon);
}

/* A moved turn, held or not: only that turn changes or goes. */
static void
test_moved(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	unsigned kind;

	printf("== test_moved\n");
	for (kind = 0U; kind < 4U; kind++) {
		setup(home, sizeof(home), SERIES(MOVED_19, ""), "", NULL, &watch, &accountd, &daemon);
		op_turn(&op, "Weekly", "20270119T100000", (kind & 1U) != 0U);
		if ((kind & 1U) == 0U)
			op.title = "Thursday";
		plan("");
		if ((kind & 2U) != 0U)
			submit_absent(home, watch, &op, "w1.o.2027-01-19", &daemon, &sent);
		else
			submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK((requests_to("/instances") != 0U) == ((kind & 2U) != 0U));
		if ((kind & 1U) != 0U) {
			CHECK(removed_are("w1.o.2027-01-19"));
			CHECK(data_count("patches") == 0U);
		} else {
			CHECK(removed_are(""));
			CHECK(data_count("patches") == 1U);
			CHECK(change_is("w1", "2027-01-19", "subject", "Thursday"));
			CHECK(change_is("w1", "2027-01-19", "start", "2027-01-21T10:00:00"));
		}
		teardown(watch, accountd, daemon);
	}
}

/* Moved far: a yearly turn by 200 days, and a weekly one out of the span. */
static void
test_far(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_far\n");
	setup(home, sizeof(home), YEAR_SERIES("\"2027-01-14\":{\"start\":\"2027-08-02T10:00:00\",\"end\":\"2027-08-02T11:00:00\"}"),
	      "", NULL, &watch, &accountd, &daemon);
	op_turn(&op, "Anniversary", "20270114T100000", 1);
	plan("");
	submit_absent(home, watch, &op, "y1.o.2027-01-14", &daemon, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(requests_to("/instances") == 1U);
	CHECK(removed_are("y1.o.2027-01-14"));
	teardown(watch, accountd, daemon);

	setup(home, sizeof(home), SERIES("\"2027-01-19\":{\"start\":\"2027-05-04T10:00:00\",\"end\":\"2027-05-04T11:00:00\"}", ""),
	      "", NULL, &watch, &accountd, &daemon);
	op_turn(&op, "Weekly", "20270119T100000", 0);
	op.title = "Spring";
	plan("");
	submit_absent(home, watch, &op, "w1.o.2027-01-19", &daemon, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(requests_to("/instances") == 1U);
	CHECK(change_is("w1", "2027-01-19", "subject", "Spring"));
	CHECK(data_count("patches") == 1U);
	teardown(watch, accountd, daemon);
}

/* A turn or series removed elsewhere, and a turn nobody knows. */
static void
test_gone(void)
{
	static const struct {
		const char *meanwhile;
		const char *name;
		const char *word;	/* for the change; NULL: the removal is done too */
		int unknown;
	} cases[] = {
		{ "{\"op\":\"turn_cancel\",\"id\":\"w1\",\"date\":\"2027-01-19\"}", "20270119T100000", "conflict", 0 },
		{ "{\"op\":\"event_remove\",\"id\":\"w1\"}", "20270119T100000", "conflict", 0 },
		{ "{\"op\":\"event_set\",\"id\":\"w1\",\"set\":{\"rule\":{\"pattern\":{\"type\":\"weekly\",\"interval\":1,"
		  "\"daysOfWeek\":[\"tuesday\"]},\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-12\",\"numberOfOccurrences\":2}}}}",
		  "20270126T100000", "refused", 1 }
	};
	char home[256];
	struct ol_watch *watch;
	struct queued queued;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	char turn[64];
	size_t at;
	unsigned remove;

	printf("== test_gone\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		for (remove = 0U; remove < 2U; remove++) {
			setup(home, sizeof(home), SERIES("", ""), "", NULL, &watch, &accountd, &daemon);
			op_turn(&op, "Weekly", cases[at].name, (int)remove);
			if (remove == 0U)
				op.title = "Lost";
			op.meanwhile = cases[at].meanwhile;
			plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":2000}}");
			submit(home, watch, &op, &sent);
			if (remove != 0U && cases[at].unknown == 0) {
				CHECK(wait_done(home, sent.uuid[0], 20000));
				(void)snprintf(turn, sizeof(turn), "w1.o.%.4s-%.2s-%.2s", cases[at].name, cases[at].name + 4, cases[at].name + 6);
				CHECK(wait_dropped(home, turn, 5000));
			} else {
				CHECK(wait_blocked(home, sent.uuid[0], cases[at].word, 20000));
				if (cases[at].unknown != 0) {
					queued_read(home, sent.uuid[0], &queued);
					CHECK(strstr(queued.detail, "TurnNotFound") != NULL);
				}
			}
			CHECK(data_count("patches") == 0U);
			CHECK(removed_are(""));
			teardown(watch, accountd, daemon);
		}
	}
}

/* The clock of the series' zone names the turn, over its changes. */
static void
test_zones(void)
{
	static const struct {
		const char *events;
		const char *on;
		const char *name;
		const char *turn;
		int remove;
		const char *meanwhile;
		const char *removed;
	} cases[] = {
		{ NEW_YORK("n1", "Review", "2027-03-07"), "Review", "20270314T090000", "n1.o.2027-03-14", 1, NULL, "n1.o.2027-03-14" },
		{ NEW_YORK("n1", "Review", "2027-03-07"), "Review", "20270321T090000", "n1.o.2027-03-21", 0, NULL, "" },
		{ NEW_YORK("n2", "Autumn", "2027-10-31"), "Autumn", "20271107T090000", "n2.o.2027-11-07", 1, NULL, "n2.o.2027-11-07" },
		{ MORNING, "Run", "20270119T080000", "m1.o.2027-01-19", 1, NULL, "m1.o.2027-01-19" },
		{ MORNING, "Run", "20270126T080000", "m1.o.2027-01-26", 1,
		  "{\"op\":\"turn_cancel\",\"id\":\"m1\",\"date\":\"2027-01-26\"}", "" }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_zones\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), cases[at].events, "", NULL, &watch, &accountd, &daemon);
		op_turn(&op, cases[at].on, cases[at].name, cases[at].remove);
		if (cases[at].remove == 0)
			op.title = "Spring";
		op.meanwhile = cases[at].meanwhile;
		plan("");
		submit_absent(home, watch, &op, cases[at].turn, &daemon, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK(removed_are(cases[at].removed));
		if (cases[at].remove == 0)
			CHECK(change_is("n1", "2027-03-21", "subject", "Spring"));
		teardown(watch, accountd, daemon);
	}
}

/* Every request of the search and of the writing cut or refused. */
static void
test_faults(void)
{
	static const char *const faults[] = {
		"{\"cut_after\":true}", "{\"cut_before\":true}",
		"{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}",
		"{\"status\":429,\"retry_after\":1,\"reason\":\"tooManyRequests\"}"
	};
	static const struct {
		const char *method;
		const char *path;
		int kind;		/* 0: held, 1: not held, 2: cancelled elsewhere */
		int remove;
	} requests[] = {
		{ "GET", "/me/events/w1\\\\.o\\\\.", 0, 0 },
		{ "GET", "/instances$", 1, 0 },
		{ "GET", "/me/events/w1$", 2, 1 },
		{ "PATCH", "/me/events/", 0, 0 },
		{ "DELETE", "/me/events/", 0, 1 }
	};
	char home[256];
	char rule[512];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;
	size_t fault;
	int before;

	printf("== test_faults\n");
	for (at = 0; at < sizeof(requests) / sizeof(requests[0]); at++) {
		for (fault = 0; fault < sizeof(faults) / sizeof(faults[0]); fault++) {
			setup(home, sizeof(home), SERIES("", ""), "", NULL, &watch, &accountd, &daemon);
			op_turn(&op, "Weekly", "20270119T100000", requests[at].remove);
			if (requests[at].remove == 0)
				op.title = "Faulty";
			if (requests[at].kind == 2)
				op.meanwhile = "{\"op\":\"turn_cancel\",\"id\":\"w1\",\"date\":\"2027-01-19\"}";
			(void)snprintf(rule, sizeof(rule), "{\"when\":{\"method\":\"%s\",\"path\":\"%s\"},\"do\":%s}",
				       requests[at].method, requests[at].path, faults[fault]);
			plan(rule);
			if (requests[at].kind == 1)
				submit_absent(home, watch, &op, "w1.o.2027-01-19", &daemon, &sent);
			else
				submit(home, watch, &op, &sent);
			/* A read cut off can leave the account waiting thirty seconds. */
			before = failures;
			CHECK(wait_done(home, sent.uuid[0], 75000));
			if (before != failures)
				printf("  %s %s, %s\n", requests[at].method, requests[at].path, faults[fault]);
			if (requests[at].remove == 0) {
				CHECK(change_is("w1", "2027-01-19", "subject", "Faulty"));
				CHECK(data_count("patches") == 1U);
			} else if (requests[at].kind != 2) {
				CHECK(removed_are("w1.o.2027-01-19"));
			} else {
				CHECK(removed_are(""));
				CHECK(requests_to("/me/events/w1.o.2027-01-19") >= 1U);
			}
			teardown(watch, accountd, daemon);
		}
	}
}

/* The daemon killed at each step, and during each request. */
static void
test_kills(void)
{
	static const char *const stops[] = { "run_after_sending_commit", "run_after_send", "run_before_result_commit" };
	static const struct {
		const char *method;
		const char *path;
		const char *seen;	/* a request of the daemon's once it arrived */
		int kind;
		int remove;
	} requests[] = {
		{ "GET", "/me/events/w1\\\\.o\\\\.", "/me/events/w1.o.", 0, 0 },
		{ "GET", "/instances$", "/instances", 1, 0 },
		{ "GET", "/me/events/w1$", "GET /v1.0/me/events/w1", 2, 1 },
		{ "PATCH", "/me/events/", "PATCH ", 0, 0 },
		{ "DELETE", "/me/events/", "DELETE ", 0, 1 }
	};
	char home[256];
	char rule[512];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int64_t start;
	size_t at;
	unsigned remove;
	int status;

	printf("== test_kills\n");
	for (at = 0; at < sizeof(stops) / sizeof(stops[0]); at++) {
		for (remove = 0U; remove < 2U; remove++) {
			setup(home, sizeof(home), SERIES("", ""), "", stops[at], &watch, &accountd, &daemon);
			op_turn(&op, "Weekly", "20270119T100000", (int)remove);
			if (remove == 0U)
				op.title = "Killed";
			submit(home, watch, &op, &sent);
			wait_killed(daemon);
			daemon = start_daemon(home, NULL);
			CHECK(wait_done(home, sent.uuid[0], 30000));
			if (remove == 0U) {
				CHECK(change_is("w1", "2027-01-19", "subject", "Killed"));
				CHECK(data_count("patches") == 1U);
			} else {
				CHECK(removed_are("w1.o.2027-01-19"));
			}
			teardown(watch, accountd, daemon);
		}
	}
	for (at = 0; at < sizeof(requests) / sizeof(requests[0]); at++) {
		setup(home, sizeof(home), SERIES("", ""), "", NULL, &watch, &accountd, &daemon);
		op_turn(&op, "Weekly", "20270119T100000", requests[at].remove);
		if (requests[at].remove == 0)
			op.title = "Killed";
		if (requests[at].kind == 2)
			op.meanwhile = "{\"op\":\"turn_cancel\",\"id\":\"w1\",\"date\":\"2027-01-19\"}";
		(void)snprintf(rule, sizeof(rule), "{\"when\":{\"method\":\"%s\",\"path\":\"%s\"},\"do\":{\"delay_ms\":2000}}",
			       requests[at].method, requests[at].path);
		plan(rule);
		if (requests[at].kind == 1)
			submit_absent(home, watch, &op, "w1.o.2027-01-19", &daemon, &sent);
		else
			submit(home, watch, &op, &sent);
		start = clock_ms();
		while (requests_to(requests[at].seen) == 0U && clock_ms() - start < 20000)
			sleep_ms(20);
		CHECK(requests_to(requests[at].seen) != 0U);
		(void)kill(daemon, SIGKILL);
		(void)waitpid(daemon, &status, 0);
		daemon = start_daemon(home, NULL);
		CHECK(wait_done(home, sent.uuid[0], 30000));
		sleep_ms(2500);
		if (requests[at].remove == 0) {
			CHECK(change_is("w1", "2027-01-19", "subject", "Killed"));
			CHECK(data_count("patches") == 1U);
		} else if (requests[at].kind != 2) {
			CHECK(removed_are("w1.o.2027-01-19"));
		} else {
			CHECK(removed_are(""));
		}
		teardown(watch, accountd, daemon);
	}
}

/* Somebody else's change of the turn: kept, a clash, or between. */
static void
test_elsewhere(void)
{
	static const struct {
		const char *meanwhile;
		const char *word;	/* NULL: done */
		const char *place;
		const char *subject;
		unsigned sent;		/* PATCH requests */
	} cases[] = {
		{ "{\"op\":\"turn_change\",\"id\":\"w1\",\"date\":\"2027-01-19\",\"change\":{\"location\":\"Room 9\"}}",
		  NULL, "Room 9", "Mine", 1U },
		{ "{\"op\":\"turn_change\",\"id\":\"w1\",\"date\":\"2027-01-19\",\"change\":{\"subject\":\"Theirs\"}}",
		  "conflict", "", "Theirs", 0U },
		{ "{\"op\":\"meddle\",\"meddle\":{\"id\":\"w1.o.2027-01-19\",\"set\":{\"location\":\"Room 9\"},\"times\":1}}",
		  NULL, "Room 9", "Mine", 2U }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_elsewhere\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), SERIES("", ""), "", NULL, &watch, &accountd, &daemon);
		op_turn(&op, "Weekly", "20270119T100000", 0);
		op.title = "Mine";
		op.meanwhile = cases[at].meanwhile;
		plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":2000}}");
		submit(home, watch, &op, &sent);
		if (cases[at].word == NULL)
			CHECK(wait_done(home, sent.uuid[0], 20000));
		else
			CHECK(wait_blocked(home, sent.uuid[0], cases[at].word, 20000));
		CHECK(requests_to("PATCH ") == cases[at].sent);
		CHECK(change_is("w1", "2027-01-19", "subject", cases[at].subject));
		CHECK(change_is("w1", "2027-01-19", "location", cases[at].place));
		teardown(watch, accountd, daemon);
	}
}

/* Nobody is told without the user's word; only the turn counts. */
static void
test_guests(void)
{
	static const struct {
		const char *events;
		int blocked;
	} cases[] = {
		{ SERIES(GUESTS_ON("2027-01-19"), ""), 1 },
		{ SERIES(GUESTS_ON("2027-01-26"), ""), 0 }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;
	unsigned remove;

	printf("== test_guests\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		for (remove = 0U; remove < 2U; remove++) {
			setup(home, sizeof(home), cases[at].events, "", NULL, &watch, &accountd, &daemon);
			op_turn(&op, "Weekly", "20270119T100000", (int)remove);
			if (remove == 0U)
				op.title = "Quiet";
			submit(home, watch, &op, &sent);
			if (cases[at].blocked != 0) {
				CHECK(wait_blocked(home, sent.uuid[0], "conflict", 20000));
				CHECK(data_count("patches") == 0U);
				CHECK(removed_are(""));
			} else {
				CHECK(wait_done(home, sent.uuid[0], 20000));
				CHECK(data_count(remove != 0U ? "removals" : "patches") == 1U);
			}
			CHECK(mail_count() == 0U);
			teardown(watch, accountd, daemon);
		}
	}
}

/* A turn moved over the next one is refused. */
static void
test_crossing(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_crossing\n");
	setup(home, sizeof(home), SERIES("", ""), "", NULL, &watch, &accountd, &daemon);
	op_turn(&op, "Weekly", "20270119T100000", 0);
	op.start = "20270127T100000";
	op.end = "20270127T110000";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "crossing", 20000));
	CHECK(data_count("patches") == 0U);
	teardown(watch, accountd, daemon);

	/* Moved, but not over its neighbours. */
	setup(home, sizeof(home), SERIES("", ""), "", NULL, &watch, &accountd, &daemon);
	op_turn(&op, "Weekly", "20270119T100000", 0);
	op.start = "20270120T100000";
	op.end = "20270120T110000";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(change_is("w1", "2027-01-19", "start", "2027-01-20T10:00:00"));
	teardown(watch, accountd, daemon);
}

/* How many events of the service have an id starting so. */
static unsigned
events_named(
	const char *prefix)
{
	struct mj_value *data;
	struct mj_value *entry;
	unsigned count;
	size_t length;

	data = data_read();
	count = 0U;
	length = strlen(prefix);
	for (entry = mj_get(data, "events") != NULL ? mj_get(data, "events")->child : NULL; entry != NULL; entry = entry->next) {
		if (strncmp(entry->key, prefix, length) == 0)
			count++;
	}
	mj_free(data);
	return count;
}

/* Whether the days removed from a series of the service are those named, in any order. */
static int
cancelled_are(
	const char *series,
	const char *days)
{
	struct mj_value *data;
	struct mj_value *list;
	struct mj_value *entry;
	char wanted[256];
	unsigned count;
	unsigned words;
	const char *at;
	int ok;

	data = data_read();
	list = mj_get(mj_get(mj_get(data, "events"), series), "cancelled");
	(void)snprintf(wanted, sizeof(wanted), ",%s,", days);
	words = days[0] != '\0' ? 1U : 0U;
	for (at = days; *at != '\0'; at++) {
		if (*at == ',')
			words++;
	}
	count = 0U;
	ok = 1;
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next) {
		if (strstr(wanted, entry->text) == NULL)
			ok = 0;
		count++;
	}
	mj_free(data);
	return ok && count == words;
}

/* Waits until no change of the account is left in the queue. */
static int
wait_empty(
	const char *home,
	int timeout_ms)
{
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_change entry;
	char directory[512];
	char path[512];
	unsigned damaged;
	unsigned count;
	int64_t start;

	account_path(home, "", directory, sizeof(directory));
	account_path(home, "/data.db", path, sizeof(path));
	start = clock_ms();
	for (;;) {
		count = 1U;
		db = NULL;
		if (ol_db_open(path, 0U, &db, &damaged) == 0) {
			queue = NULL;
			if (ol_queue_open(db, directory, 0U, NULL, NULL, &queue) == 0) {
				count = 0U;
				memset(&entry, 0, sizeof(entry));
				if (ol_queue_next(queue, NULL, 0U, &entry) == 0) {
					count = 1U;
					ol_change_clear(&entry);
				}
				ol_queue_close(queue);
			}
			ol_db_close(db);
		}
		if (count == 0U)
			return 1;
		if (clock_ms() - start > timeout_ms) {
			printf("  changes left\n");
			return 0;
		}
		sleep_ms(100);
	}
}

/*
 * "This and later" over three removed turns: the new series has none of
 * them, once, also when the creation's answer is lost and when the daemon is
 * killed between the removals added.
 */
static void
test_later_gone(void)
{
	static const char *const gone[] = { "20270126T100000", "20270202T100000", "20270209T100000" };
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	struct sent old;
	pid_t accountd;
	pid_t daemon;
	int64_t start;
	size_t at;
	unsigned kind;

	printf("== test_later_gone\n");
	for (kind = 0U; kind < 3U; kind++) {
		setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		for (at = 0; at < 3U; at++) {
			op_turn(&op, "Sixfold", gone[at], 1);
			op.hold = 1;
			submit(home, watch, &op, &old);
		}
		op_init(&op, "Sixfold");
		op.title = "Later";
		op.reach = CE_REACH_LATER;
		op.name = "20270119T100000";
		op.hold = 1;
		submit(home, watch, &op, &sent);
		CHECK(sent.count == 2U);
		if (kind == 1U)
			plan("{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_after\":true}}");
		else
			plan("");
		if (kind == 2U) {
			/* Passes the five changes taken in, and stops after the first removal added. */
			stop_skip = 5U;
			daemon = start_daemon(home, "add_after_commit");
			wait_killed(daemon);
			stop_skip = 0U;
			CHECK(events_named("AAMkNew") == 1U);
			daemon = start_daemon(home, NULL);
		} else {
			daemon = start_daemon(home, NULL);
		}
		start = clock_ms();
		while (!cancelled_are("AAMkNew1", "2027-01-26,2027-02-02,2027-02-09") && clock_ms() - start < 30000)
			sleep_ms(200);
		CHECK(cancelled_are("AAMkNew1", "2027-01-26,2027-02-02,2027-02-09"));
		CHECK(wait_empty(home, 30000));
		CHECK(events_named("AAMkNew") == 1U);
		CHECK(data_count("removals") == 6U);
		teardown(watch, accountd, daemon);
	}
}

/* Asks the daemon for a round now. */
static void
sync_now(
	struct ol_watch *watch)
{
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{\"account\":\"" ID_A "\"}", NULL) == 0);
}

/* Waits until the changes of a split, and the removals added after it, are done. */
static int
wait_split(
	const char *home,
	const struct sent *sent,
	int timeout_ms)
{
	size_t at;
	int done;

	/* The changes are in the incoming directory until the daemon takes them. */
	for (at = 0; at < sent->count; at++) {
		done = wait_done(home, sent->uuid[at], timeout_ms);
		if (done == 0)
			return 0;
	}
	return wait_empty(home, timeout_ms);
}

/* Somebody else removes a turn of a series at the service. */
static void
cancel_turn(
	const char *series,
	const char *day)
{
	char body[256];

	(void)snprintf(body, sizeof(body), "{\"op\":\"turn_cancel\",\"id\":\"%s\",\"date\":\"%s\"}", series, day);
	ctrl_post("/change", body);
}

/* Every turn the service holds, "title|start in UTC;". */
static void
service_lines(
	char *out,
	size_t room)
{
	struct mj_value *data;
	struct mj_value *entry;
	size_t used;

	data = data_read();
	out[0] = '\0';
	used = 0U;
	for (entry = mj_get(data, "lines") != NULL ? mj_get(data, "lines")->child : NULL; entry != NULL; entry = entry->next) {
		(void)snprintf(out + used, room - used, "%s;", entry->text);
		used = strlen(out);
	}
	mj_free(data);
}

/* Waits until the service holds exactly the turns given. */
static int
lines_are(
	const char *wanted,
	int timeout_ms)
{
	char lines[4096];
	int64_t start;

	start = clock_ms();
	for (;;) {
		service_lines(lines, sizeof(lines));
		if (strcmp(lines, wanted) == 0)
			return 1;
		if (clock_ms() - start > timeout_ms) {
			printf("  lines %s\n", lines);
			return 0;
		}
		sleep_ms(200);
	}
}

/* Whether the service holds every turn given, "a;b;", beside any others. */
static int
lines_have(
	const char *wanted)
{
	char lines[4096];
	char one[128];
	const char *at;
	const char *end;
	int all;

	service_lines(lines, sizeof(lines));
	all = 1;
	for (at = wanted; *at != '\0'; at = end + 1) {
		end = strchr(at, ';');
		(void)snprintf(one, sizeof(one), "%.*s", (int)(end - at + 1), at);
		if (strstr(lines, one) == NULL)
			all = 0;
	}
	if (all == 0)
		printf("  lines %s\n", lines);
	return all;
}

/* Waits until the view shows a turn no more. */
static int
wait_unshown(
	const char *home,
	const char *line,
	int timeout_ms)
{
	struct lines lines;
	int64_t start;

	start = clock_ms();
	for (;;) {
		lines_read(home, &lines);
		if (lines.text[0] != '\0' && strstr(lines.text, line) == NULL)
			return 1;
		if (clock_ms() - start > timeout_ms)
			return 0;
		sleep_ms(100);
	}
}

/* "This and later" at a turn, under a new title. */
static void
split_later(
	struct op *op,
	const char *on,
	const char *name)
{
	op_init(op, on);
	op->title = "Later";
	op->reach = CE_REACH_LATER;
	op->name = name;
}

/* Waits until a change is sent without knowing whether it arrived. */
static int
wait_unsure(
	const char *home,
	const char *uuid,
	int timeout_ms)
{
	struct queued queued;
	int64_t start;

	start = clock_ms();
	for (;;) {
		queued_read(home, uuid, &queued);
		if (queued.there && queued.unsure)
			return 1;
		if (clock_ms() - start > timeout_ms)
			return 0;
		sleep_ms(20);
	}
}

/* Makes the one unsure change look sent that long ago; the daemon must be stopped. */
static void
first_sent_age(
	const char *home,
	int64_t seconds)
{
	struct ol_db *db;
	struct ol_batch *batch;
	struct mj_value *root;
	char path[512];
	char key[OL_DB_KEY_MAX + 1U];
	void *value;
	char *text;
	size_t length;
	unsigned damaged;

	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	CHECK(ol_db_open(path, OL_DB_WRITE, &db, &damaged) == 0);
	if (db == NULL)
		return;
	CHECK(ol_db_next(db, "q/", NULL, key, sizeof(key)) == 0);
	value = NULL;
	CHECK(ol_db_get(db, key, &value, &length) == 0);
	root = NULL;
	CHECK(ol_json_parse(value, length, &root) == 0);
	CHECK(ol_json_set_integer(root, "first_sent", (int64_t)time(NULL) - seconds) == 0);
	text = NULL;
	CHECK(ol_json_write(root, &text, &length) == 0);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, key, text, length) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	free(text);
	mj_free(root);
	free(value);
	ol_db_close(db);
}

/* Names the turn of 2 February as removed in a creation, though the series has it. */
static void
alter_add_gone(
	struct ol_change *change)
{
	struct mj_value *event;
	struct mj_value *list;
	struct mj_value *entry;

	if (change->op != CE_OP_CREATE)
		return;
	event = mj_get(change->patch, "event");
	list = mj_get(event, "gone");
	if (list == NULL) {
		list = mj_new(MJ_ARRAY);
		CHECK(mj_attach(event, "gone", list) == 0);
	}
	entry = mj_new(MJ_STRING);
	entry->text = strdup("20270202T100000");
	mj_append(list, entry);
}

/* Makes a creation a copy's rather than the second half of a series. */
static void
alter_copy(
	struct ol_change *change)
{
	if (change->op == CE_OP_CREATE)
		CHECK(mj_set(change->patch, "from", MJ_STRING, "copy") == 0);
}

/* Takes the repetition out of a creation. */
static void
alter_no_rules(
	struct ol_change *change)
{
	struct mj_value *rules;

	if (change->op != CE_OP_CREATE)
		return;
	rules = mj_get(mj_get(change->patch, "event"), "rules");
	CHECK(rules != NULL);
	if (rules == NULL)
		return;
	mj_free(rules->child);
	rules->child = NULL;
	rules->tail = NULL;
}

/*
 * A turn removed at the service does not come back with the new half of a
 * series: told to Calendar before the split, and not told.
 */
static void
test_split_gone(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	struct sent old;
	pid_t accountd;
	pid_t daemon;
	unsigned kind;

	printf("== test_split_gone\n");
	for (kind = 0U; kind < 3U; kind++) {
		setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
		if (kind == 0U) {
			cancel_turn("w2", "2027-02-09");
			sync_now(watch);
			CHECK(wait_unshown(home, "Sixfold|02-09T01:00", 30000));
		} else {
			stop_daemon(daemon);
			if (kind == 2U) {
				/* Calendar removes a turn of its own first. */
				op_turn(&op, "Sixfold", "20270202T100000", 1);
				op.hold = 1;
				submit(home, watch, &op, &old);
			}
		}
		split_later(&op, "Sixfold", "20270126T100000");
		op.hold = kind != 0U;
		submit(home, watch, &op, &sent);
		CHECK(sent.count == 2U);
		if (kind != 0U) {
			cancel_turn("w2", "2027-02-09");
			daemon = start_daemon(home, NULL);
		}
		CHECK(wait_split(home, &sent, 30000));
		if (kind == 2U) {
			CHECK(lines_are("Sixfold|01-12T01:00;Sixfold|01-19T01:00;Later|01-26T01:00;Later|02-16T01:00;", 30000));
			CHECK(cancelled_are("AAMkNew1", "2027-02-02,2027-02-09"));
			CHECK(data_count("removals") == 3U);
		} else {
			CHECK(lines_are(SIX_LATER_WITHOUT_09, 30000));
			CHECK(cancelled_are("AAMkNew1", "2027-02-09"));
			CHECK(data_count("removals") == 1U);
		}
		CHECK(events_named("AAMkNew") == 1U);
		CHECK(mail_count() == 0U);
		teardown(watch, accountd, daemon);
	}
}

/*
 * The removed turns follow the new half's clock: another weekday and hour, all
 * days, over the clock's change in New York, and a morning in Tokyo.
 */
static void
test_split_moved(void)
{
	static const struct {
		const char *events;
		const char *series;
		const char *title;	/* the series' */
		const char *name;	/* the turn parted at */
		const char *start;	/* the new start, or NULL: a new title */
		const char *end;
		const char *cancelled;
		const char *lines;
	} cases[] = {
		{ SIX_SERIES, "w2", "Sixfold", "20270126T100000", "20270127T110000", "20270127T120000", "2027-02-09",
		  "Sixfold|01-12T01:00;Sixfold|01-19T01:00;Sixfold|01-27T02:00;Sixfold|02-03T02:00;Sixfold|02-17T02:00;" },
		{ DAY_FOUR, "a2", "Chores", "20270125", "20270126", "20270127", "2027-02-01",
		  "Chores|01-18T00:00;Chores|01-26T00:00;Chores|02-09T00:00;" },
		{ NEW_YORK_FOUR, "n4", "Spring", "20270307T090000", NULL, NULL, "2027-03-21",
		  "Spring|02-28T14:00;Later|03-07T14:00;Later|03-14T13:00;" },
		{ MORNING_FOUR, "m4", "Run", "20270119T080000", NULL, NULL, "2027-02-02",
		  "Run|01-11T23:00;Later|01-18T23:00;Later|01-25T23:00;" }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_split_moved\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), cases[at].events, "", NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		split_later(&op, cases[at].title, cases[at].name);
		if (cases[at].start != NULL) {
			op.title = NULL;
			op.start = cases[at].start;
			op.end = cases[at].end;
		}
		op.hold = 1;
		submit(home, watch, &op, &sent);
		cancel_turn(cases[at].series, cases[at].cancelled);
		daemon = start_daemon(home, NULL);
		CHECK(wait_split(home, &sent, 30000));
		CHECK(lines_are(cases[at].lines, 30000));
		CHECK(data_count("removals") == 1U);
		CHECK(mail_count() == 0U);
		teardown(watch, accountd, daemon);
	}
}

/*
 * A master that names its removed days a day off takes no meeting away, nor
 * does a name that says a turn the series has is removed.
 */
static void
test_split_misread(void)
{
	static const struct {
		const char *shift;
		const char *rule;	/* of the new half, with the day read wrong in it */
		const char *line;	/* that day */
	} shifts[] = {
		{ ",\"cancelled_shift\":1", "FREQ=WEEKLY;BYDAY=WE,TH;COUNT=8", "Later|02-10T01:00;" },
		{ ",\"cancelled_shift\":-1", "FREQ=WEEKLY;BYDAY=MO,TH;COUNT=8", "Later|02-08T01:00;" }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	struct sent old;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_split_misread\n");
	for (at = 0; at < sizeof(shifts) / sizeof(shifts[0]); at++) {
		/* A daily series: the day read is a turn the series has. */
		setup(home, sizeof(home), DAILY, shifts[at].shift, NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		split_later(&op, "Daily", "20270114T100000");
		op.hold = 1;
		submit(home, watch, &op, &sent);
		cancel_turn("d1", "2027-01-16");
		daemon = start_daemon(home, NULL);
		CHECK(wait_split(home, &sent, 30000));
		CHECK(lines_have("Daily|01-12T01:00;Daily|01-13T01:00;Later|01-14T01:00;Later|01-15T01:00;"
				 "Later|01-17T01:00;Later|01-18T01:00;Later|01-19T01:00;"));
		CHECK(data_count("removals") == 0U);
		teardown(watch, accountd, daemon);

		/* A weekly one: the day read is no turn of it. */
		setup(home, sizeof(home), SIX_SERIES, shifts[at].shift, NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		split_later(&op, "Sixfold", "20270126T100000");
		op.hold = 1;
		submit(home, watch, &op, &sent);
		cancel_turn("w2", "2027-02-09");
		daemon = start_daemon(home, NULL);
		CHECK(wait_split(home, &sent, 30000));
		CHECK(lines_have(SIX_LATER_WITHOUT_09));
		CHECK(data_count("removals") == 0U);
		teardown(watch, accountd, daemon);

		/* The new half repeats on the day read wrong, which nobody removed. */
		setup(home, sizeof(home), SIX_SERIES, shifts[at].shift, NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		split_later(&op, "Sixfold", "20270126T100000");
		op.rule = shifts[at].rule;
		op.hold = 1;
		submit(home, watch, &op, &sent);
		cancel_turn("w2", "2027-02-09");
		daemon = start_daemon(home, NULL);
		CHECK(wait_split(home, &sent, 30000));
		CHECK(lines_have(shifts[at].line));
		CHECK(data_count("removals") == 0U);
		teardown(watch, accountd, daemon);
	}

	/* A creation that names a turn the old series has as removed keeps it. */
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	stop_daemon(daemon);
	split_later(&op, "Sixfold", "20270126T100000");
	op.alter = alter_add_gone;
	op.hold = 1;
	submit(home, watch, &op, &sent);
	daemon = start_daemon(home, NULL);
	CHECK(wait_split(home, &sent, 30000));
	CHECK(lines_have("Later|02-02T01:00;Later|02-09T01:00;"));
	CHECK(data_count("removals") == 0U);
	teardown(watch, accountd, daemon);

	/* A turn Calendar removed, already gone at the service, stays gone. */
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	op_turn(&op, "Sixfold", "20270202T100000", 1);
	submit(home, watch, &op, &old);
	CHECK(wait_done(home, old.uuid[0], 20000));
	CHECK(wait_unshown(home, "Sixfold|02-02T01:00", 30000));
	split_later(&op, "Sixfold", "20270126T100000");
	submit(home, watch, &op, &sent);
	CHECK(wait_split(home, &sent, 30000));
	CHECK(lines_are("Sixfold|01-12T01:00;Sixfold|01-19T01:00;Later|01-26T01:00;Later|02-09T01:00;Later|02-16T01:00;", 30000));
	teardown(watch, accountd, daemon);
}

/*
 * A new rule without the removed turn removes nothing and refuses nothing; one
 * that has it removes it.
 */
static void
test_split_rule(void)
{
	static const struct {
		const char *rule;
		unsigned removals;
		const char *lines;
	} cases[] = {
		{ "FREQ=WEEKLY;BYDAY=MO,TH;COUNT=4", 0U,
		  "Sixfold|01-12T01:00;Sixfold|01-19T01:00;Later|01-28T01:00;Later|02-01T01:00;Later|02-04T01:00;Later|02-08T01:00;" },
		{ "FREQ=DAILY;COUNT=20", 1U, NULL }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_split_rule\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		split_later(&op, "Sixfold", "20270126T100000");
		op.rule = cases[at].rule;
		op.hold = 1;
		submit(home, watch, &op, &sent);
		cancel_turn("w2", "2027-02-09");
		daemon = start_daemon(home, NULL);
		CHECK(wait_split(home, &sent, 30000));
		CHECK(data_count("removals") == cases[at].removals);
		CHECK(events_named("AAMkNew") == 1U);
		if (cases[at].lines != NULL) {
			CHECK(lines_are(cases[at].lines, 30000));
		} else {
			CHECK(cancelled_are("AAMkNew1", "2027-02-09"));
			CHECK(lines_have("Later|02-08T01:00;Later|02-10T01:00;"));
		}
		teardown(watch, accountd, daemon);
	}
}

/*
 * The removed turns cannot be asked for: nothing is made, and the same result
 * comes later.  A creation whose answer is lost and a daemon killed between
 * the removals end the same.
 */
static void
test_split_faults(void)
{
	static const char *const faults[] = {
		"{\"cut_before\":true}",
		"{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}",
		"{\"status\":429,\"retry_after\":1,\"reason\":\"tooManyRequests\"}"
	};
	char home[256];
	char rule[512];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int64_t start;
	size_t at;

	printf("== test_split_faults\n");
	for (at = 0; at < sizeof(faults) / sizeof(faults[0]); at++) {
		setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		split_later(&op, "Sixfold", "20270126T100000");
		op.hold = 1;
		submit(home, watch, &op, &sent);
		cancel_turn("w2", "2027-02-09");
		(void)snprintf(rule, sizeof(rule),
			       "{\"when\":{\"method\":\"GET\",\"path\":\"/me/events/w2$\",\"count\":null},\"do\":%s}", faults[at]);
		plan(rule);
		daemon = start_daemon(home, NULL);
		start = clock_ms();
		while (requests_to("GET /v1.0/me/events/w2") == 0U && clock_ms() - start < 30000)
			sleep_ms(50);
		CHECK(requests_to("GET /v1.0/me/events/w2") != 0U);
		sleep_ms(1500);
		CHECK(requests_to("POST /v1.0/me/calendars/") == 0U);
		CHECK(events_named("AAMkNew") == 0U);
		plan("");
		CHECK(wait_split(home, &sent, 90000));
		CHECK(lines_are(SIX_LATER_WITHOUT_09, 30000));
		CHECK(events_named("AAMkNew") == 1U);
		teardown(watch, accountd, daemon);
	}

	/* The answer of the creation is lost. */
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	stop_daemon(daemon);
	split_later(&op, "Sixfold", "20270126T100000");
	op.hold = 1;
	submit(home, watch, &op, &sent);
	cancel_turn("w2", "2027-02-09");
	plan("{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_after\":true}}");
	daemon = start_daemon(home, NULL);
	CHECK(wait_split(home, &sent, 60000));
	CHECK(lines_are(SIX_LATER_WITHOUT_09, 30000));
	CHECK(events_named("AAMkNew") == 1U);
	teardown(watch, accountd, daemon);

	/* Killed after the first of three removals added. */
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	stop_daemon(daemon);
	split_later(&op, "Sixfold", "20270126T100000");
	op.hold = 1;
	submit(home, watch, &op, &sent);
	cancel_turn("w2", "2027-02-02");
	cancel_turn("w2", "2027-02-09");
	cancel_turn("w2", "2027-02-16");
	plan("");
	stop_skip = 2U;
	daemon = start_daemon(home, "add_after_commit");
	wait_killed(daemon);
	stop_skip = 0U;
	CHECK(events_named("AAMkNew") == 1U);
	daemon = start_daemon(home, NULL);
	CHECK(wait_split(home, &sent, 60000));
	CHECK(lines_are("Sixfold|01-12T01:00;Sixfold|01-19T01:00;Later|01-26T01:00;", 30000));
	CHECK(events_named("AAMkNew") == 1U);
	CHECK(data_count("removals") == 3U);
	teardown(watch, accountd, daemon);
}

/*
 * A creation looked for more than an hour after its sending: the removed turns
 * are asked for before it counts as found.
 */
static void
test_split_probe(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	struct queued queued;
	pid_t accountd;
	pid_t daemon;
	int64_t start;

	printf("== test_split_probe\n");
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	stop_daemon(daemon);
	split_later(&op, "Sixfold", "20270126T100000");
	op.hold = 1;
	submit(home, watch, &op, &sent);
	cancel_turn("w2", "2027-02-09");
	plan("{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_after\":true}}");
	daemon = start_daemon(home, NULL);
	CHECK(wait_unsure(home, sent.uuid[0], 20000));
	stop_daemon(daemon);
	first_sent_age(home, 4000);
	plan("{\"when\":{\"method\":\"GET\",\"path\":\"/me/events/w2$\",\"count\":null},"
	     "\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}}");
	daemon = start_daemon(home, NULL);
	start = clock_ms();
	while (requests_to("GET /v1.0/me/events/w2") == 0U && clock_ms() - start < 30000)
		sleep_ms(50);
	CHECK(requests_to("GET /v1.0/me/events/w2") != 0U);
	sleep_ms(1500);
	queued_read(home, sent.uuid[0], &queued);
	CHECK(queued.there != 0);
	CHECK(recorded_done(home, sent.uuid[0]) == 0);
	plan("");
	CHECK(wait_split(home, &sent, 90000));
	CHECK(requests_to("POST ") == 0U);
	CHECK(lines_are(SIX_LATER_WITHOUT_09, 30000));
	CHECK(events_named("AAMkNew") == 1U);
	teardown(watch, accountd, daemon);
}

/*
 * A series that is gone is made as before; a copy and an event without rules
 * ask nothing about another series.
 */
static void
test_split_none(void)
{
	static void (*const alters[])(struct ol_change *) = { alter_copy, alter_no_rules };
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_split_none\n");
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	stop_daemon(daemon);
	split_later(&op, "Sixfold", "20270126T100000");
	op.hold = 1;
	submit(home, watch, &op, &sent);
	ctrl_post("/change", "{\"op\":\"event_remove\",\"id\":\"w2\"}");
	daemon = start_daemon(home, NULL);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	CHECK(events_named("AAMkNew") == 1U);
	CHECK(data_count("removals") == 0U);
	teardown(watch, accountd, daemon);

	for (at = 0; at < sizeof(alters) / sizeof(alters[0]); at++) {
		setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
		stop_daemon(daemon);
		split_later(&op, "Sixfold", "20270126T100000");
		op.hold = 1;
		op.alter = alters[at];
		op.first_only = 1;
		submit(home, watch, &op, &sent);
		plan("");
		daemon = start_daemon(home, NULL);
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(events_named("AAMkNew") == 1U);
		/* Nothing is asked about the old series; the reading asks for the new one's master. */
		CHECK(requests_to("GET /v1.0/me/events/w2") == 0U);
		teardown(watch, accountd, daemon);
	}
}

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

	test_held();
	test_moved();
	test_far();
	test_gone();
	test_zones();
	test_faults();
	test_kills();
	test_elsewhere();
	test_guests();
	test_crossing();
	test_later_gone();
	test_split_gone();
	test_split_moved();
	test_split_misread();
	test_split_rule();
	test_split_faults();
	test_split_probe();
	test_split_none();
	test_removed_named();

	if (failures != 0) {
		printf("calendarsync-turn-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-turn-test: PASS\n");
	return 0;
}

/* The removed turns the creations named, with commas. */
static char seen_gone[1024];

static void
alter_see_gone(
	struct ol_change *change)
{
	struct mj_value *event;
	struct mj_value *list;
	struct mj_value *entry;
	size_t used;

	if (change->op != CE_OP_CREATE)
		return;
	event = mj_get(change->patch, "event");
	list = mj_get(event, "gone");
	used = strlen(seen_gone);
	for (entry = list != NULL ? list->child : NULL; entry != NULL; entry = entry->next) {
		(void)snprintf(seen_gone + used, sizeof(seen_gone) - used, "%s,", entry->text);
		used = strlen(seen_gone);
	}
}

/* Waits until the series' record holds a line of removed turns. */
static int
wait_exdate(
	const char *home,
	const char *key,
	const char *line,
	int timeout_ms)
{
	struct ce_item *item;
	int64_t start;
	int found;

	start = clock_ms();
	for (;;) {
		item = item_read(home, key, NULL);
		found = item != NULL && item->rule_count == 2U && strcmp(item->rules[1], line) == 0;
		if (found == 0 && clock_ms() - start > timeout_ms) {
			printf("  lines of the series: %zu, %s\n", item != NULL ? item->rule_count : 0U,
			       item != NULL && item->rule_count > 1U ? item->rules[1] : "");
			ce_item_free(item);
			return 0;
		}
		ce_item_free(item);
		if (found != 0)
			return 1;
		sleep_ms(100);
	}
}

/*
 * A turn Calendar removed, and one somebody else removed, are among the series'
 * removed turns, and "this and later" names them in the new half.
 */
static void
test_removed_named(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	struct sent split;
	pid_t accountd;
	pid_t daemon;

	printf("== test_removed_named\n");

	/* Removed in Calendar. */
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	op_turn(&op, "Sixfold", "20270202T100000", 1);
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 30000));
	sync_now(watch);
	CHECK(wait_exdate(home, sent.key, "EXDATE:20270202T100000", 30000));
	seen_gone[0] = '\0';
	split_later(&op, "Sixfold", "20270126T100000");
	op.alter = alter_see_gone;
	submit(home, watch, &op, &split);
	CHECK(wait_split(home, &split, 30000));
	CHECK(strcmp(seen_gone, "20270202T100000,") == 0);
	CHECK(lines_are("Sixfold|01-12T01:00;Sixfold|01-19T01:00;Later|01-26T01:00;Later|02-09T01:00;Later|02-16T01:00;", 30000));
	CHECK(mail_count() == 0U);
	teardown(watch, accountd, daemon);

	/* Removed at the service, and read before the split. */
	setup(home, sizeof(home), SIX_SERIES, "", NULL, &watch, &accountd, &daemon);
	cancel_turn("w2", "2027-02-09");
	sync_now(watch);
	CHECK(wait_unshown(home, "Sixfold|02-09T01:00", 30000));
	seen_gone[0] = '\0';
	split_later(&op, "Sixfold", "20270126T100000");
	op.alter = alter_see_gone;
	submit(home, watch, &op, &split);
	CHECK(wait_split(home, &split, 30000));
	CHECK(strcmp(seen_gone, "20270209T100000,") == 0);
	CHECK(lines_are(SIX_LATER_WITHOUT_09, 30000));
	CHECK(cancelled_are("AAMkNew1", "2027-02-09"));
	CHECK(data_count("removals") == 1U);
	CHECK(events_named("AAMkNew") == 1U);
	CHECK(mail_count() == 0U);
	teardown(watch, accountd, daemon);
}
