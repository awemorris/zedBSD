/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync changing and removing events at Microsoft Graph.
 *
 * The daemon reads the fake service's events into the account's table; the
 * changes are made from the view Calendar reads, with ce_change_edit and
 * ce_change_remove, and put into the incoming directory.  The cases are each
 * field alone and all of them, somebody else's change before and between the
 * requests, a sending that ends in every way, a series moved, cut short and
 * left without its rule, removals, the other people a change would reach, an
 * event removed at the service, and an online meeting's notes.  The test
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

/* One event with things only the service knows, and one with a body. */
#define SINGLE_EVENT \
	"{\"id\":\"s1\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Standup\",\"location\":\"Room 1\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-14T09:00:00\",\"end\":\"2027-01-14T10:00:00\"," \
	"\"fields\":{\"body\":{\"contentType\":\"text\",\"content\":\"n1\"},\"isReminderOn\":true," \
	"\"reminderMinutesBeforeStart\":15,\"hasAttachments\":true,\"categories\":[\"Red\"]," \
	"\"locations\":[{\"displayName\":\"Elsewhere\"}],\"onlineMeetingProvider\":\"unknown\"}}"

/* The pattern holds members only the service would give back. */
#define SERIES_PATTERN \
	"{\"type\":\"weekly\",\"interval\":1,\"month\":0,\"dayOfMonth\":0,\"daysOfWeek\":[\"tuesday\"]," \
	"\"firstDayOfWeek\":\"sunday\",\"index\":\"first\"}"

#define SERIES_EVENT(extra, changes) \
	"{\"id\":\"w1\",\"calendar\":\"AAMkMain\",\"type\":\"series\",\"subject\":\"Weekly\",\"location\":\"Hall\"," \
	"\"zone\":\"Asia/Tokyo\",\"start\":\"2027-01-12T10:00:00\",\"end\":\"2027-01-12T11:00:00\"," \
	"\"rule\":{\"pattern\":" SERIES_PATTERN ",\"range\":{\"type\":\"numbered\",\"startDate\":\"2027-01-12\"," \
	"\"numberOfOccurrences\":4,\"recurrenceTimeZone\":\"Tokyo Standard Time\"}}," \
	"\"changes\":{" changes "},\"fields\":{\"body\":{\"contentType\":\"text\",\"content\":\"w\"}" extra "}}"

#define DAY_EVENT \
	"{\"id\":\"d1\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Holiday\",\"location\":\"\"," \
	"\"zone\":\"UTC\",\"start\":\"2027-01-18T00:00:00\",\"end\":\"2027-01-19T00:00:00\",\"all_day\":true}"

/* The series of the change to the turn of the 19th, without and with a guest. */
#define TURN_OTHER	"\"2027-01-19\":{\"fields\":{\"attendees\":" OTHER_GUEST "}}"
#define GUEST_FIELD	",\"attendees\":" OTHER_GUEST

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
static void load(const char *events, const char *options);
static void plan(const char *rules);
static unsigned requests_to(const char *part);
static struct mj_value *data_read(void);
static unsigned data_count(const char *list);
static unsigned mail_count(void);
static struct mj_value *patch_body(unsigned at);
static int body_keys(struct mj_value *body, const char *keys);
static const char *event_text(struct mj_value *data, const char *id, const char *key);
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
static void op_init(struct op *op, const char *on);
static void submit(const char *home, struct ol_watch *watch, const struct op *op, struct sent *sent);
static void queued_read(const char *home, const char *uuid, struct queued *queued);
static int recorded_done(const char *home, const char *uuid);
static int wait_done(const char *home, const char *uuid, int timeout_ms);
static int wait_blocked(const char *home, const char *uuid, const char *word, int timeout_ms);
static struct ce_item *item_read(const char *home, const char *key, int *gone);
static int wait_gone(const char *home, const char *key, int timeout_ms);
static void setup(char *home, size_t room, const char *events, const char *options, const char *stop, struct ol_watch **watch, pid_t *accountd, pid_t *daemon);
static void teardown(struct ol_watch *watch, pid_t accountd, pid_t daemon);
static void wait_killed(pid_t daemon);
static void test_fields(void);
static void test_elsewhere(void);
static void test_between(void);
static void test_retries(void);
static void test_series(void);
static void test_later(void);
static void test_delete(void);
static void test_others(void);
static void test_removed_there(void);
static void test_refused(void);
static int wait_exdate(const char *home, const char *key, const char *line, int timeout_ms);
static void test_removed_kept(void);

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

	test_fields();
	test_elsewhere();
	test_between();
	test_retries();
	test_series();
	test_later();
	test_delete();
	test_others();
	test_removed_there();
	test_refused();
	test_removed_kept();

	if (failures != 0) {
		printf("calendarsync-change-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-change-test: PASS\n");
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

/* The body of the PATCH applied at a place, the caller's. */
static struct mj_value *
patch_body(
	unsigned at)
{
	struct mj_value *data;
	struct mj_value *entry;
	struct mj_value *body;
	char *text;
	size_t length;

	data = data_read();
	entry = mj_get(data, "patches") != NULL ? mj_get(data, "patches")->child : NULL;
	while (entry != NULL && at != 0U) {
		entry = entry->next;
		at--;
	}
	body = NULL;
	text = NULL;
	if (entry != NULL && ol_json_write(mj_get(entry, "body"), &text, &length) == 0)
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

/* A text member of an event the service holds; "" when there is none. */
static const char *
event_text(
	struct mj_value *data,
	const char *id,
	const char *key)
{
	struct mj_value *event;
	const char *text;

	event = mj_get(mj_get(data, "events"), id);
	text = ol_json_text(event, key);
	if (text == NULL)
		text = ol_json_text(mj_get(event, "fields"), key);
	return text != NULL ? text : "";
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

/* Waits until the record of a key is marked gone. */
static int
wait_gone(
	const char *home,
	const char *key,
	int timeout_ms)
{
	struct ce_item *item;
	int64_t start;
	int gone;

	start = clock_ms();
	for (;;) {
		item = item_read(home, key, &gone);
		ce_item_free(item);
		if (item != NULL && gone != 0)
			return 1;
		if (clock_ms() - start > timeout_ms)
			return 0;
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

/*
 * Each field alone changes only its members, all together change them all, and
 * what only the service knows stays.
 */
static void
test_fields(void)
{
	static const struct {
		const char *title, *place, *notes, *start, *end;
		int alarm;
		const char *keys;
	} singles[] = {
		{ "Sync", NULL, NULL, NULL, NULL, -1000, "subject" },
		{ NULL, "Room 3", NULL, NULL, NULL, -1000, "location" },
		{ NULL, NULL, "n2", NULL, NULL, -1000, "body" },
		{ NULL, NULL, NULL, "20270115T130000", "20270115T140000", -1000, "start,end,isAllDay" },
		{ NULL, NULL, NULL, NULL, NULL, 30, "isReminderOn,reminderMinutesBeforeStart" }
	};
	char home[256];
	const char *on;
	struct ol_watch *watch;
	struct mj_value *data;
	struct mj_value *body;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;
	unsigned patched;

	printf("== test_fields\n");
	setup(home, sizeof(home), SINGLE_EVENT "," SERIES_EVENT("", "") "," DAY_EVENT, "", NULL, &watch, &accountd, &daemon);
	on = "Standup";
	patched = 0U;
	for (at = 0; at < sizeof(singles) / sizeof(singles[0]); at++) {
		op_init(&op, on);
		op.title = singles[at].title;
		op.place = singles[at].place;
		op.notes = singles[at].notes;
		op.start = singles[at].start;
		op.end = singles[at].end;
		op.alarm = singles[at].alarm;
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK(data_count("patches") == patched + 1U);
		body = patch_body(patched);
		CHECK(body_keys(body, singles[at].keys));
		mj_free(body);
		patched++;
		if (singles[at].title != NULL)
			on = singles[at].title;
	}
	data = data_read();
	CHECK(strcmp(event_text(data, "s1", "subject"), "Sync") == 0);
	CHECK(strcmp(event_text(data, "s1", "location"), "Room 3") == 0);
	CHECK(mj_get(mj_get(mj_get(data, "events"), "s1"), "fields") != NULL);
	CHECK(mj_get(mj_get(mj_get(mj_get(data, "events"), "s1"), "fields"), "categories") != NULL);
	CHECK(mj_get(mj_get(mj_get(mj_get(data, "events"), "s1"), "fields"), "locations") != NULL);
	CHECK(strcmp(event_text(data, "s1", "onlineMeetingProvider"), "unknown") == 0);
	mj_free(data);

	/* Every field of a series at once: its times with its rule. */
	op_init(&op, "Weekly");
	op.title = "Monday";
	op.place = "Lab";
	op.notes = "n3";
	op.start = "20270111T100000";
	op.end = "20270111T120000";
	op.rule = "FREQ=WEEKLY;COUNT=3;BYDAY=MO";
	op.alarm = 5;
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	body = patch_body(patched);
	CHECK(body_keys(body, "subject,body,location,start,end,isAllDay,isReminderOn,reminderMinutesBeforeStart,recurrence"));
	mj_free(body);
	patched++;

	/* A day moved. */
	op_init(&op, "Holiday");
	op.title = "Rest";
	op.start = "20270120";
	op.end = "20270121";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	body = patch_body(patched);
	CHECK(body_keys(body, "subject,start,end,isAllDay"));
	mj_free(body);
	teardown(watch, accountd, daemon);
}

/* Somebody else's change before the sending: kept, done already, or a clash. */
static void
test_elsewhere(void)
{
	char home[256];
	struct ol_watch *watch;
	struct mj_value *data;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_elsewhere\n");
	setup(home, sizeof(home), SINGLE_EVENT, "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Standup");
	op.title = "Sync";
	op.meanwhile = "{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"location\":\"Room 2\"}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	data = data_read();
	CHECK(strcmp(event_text(data, "s1", "subject"), "Sync") == 0);
	CHECK(strcmp(event_text(data, "s1", "location"), "Room 2") == 0);
	mj_free(data);
	item = item_read(home, sent.key, NULL);
	CHECK(item != NULL && strcmp(item->event->place, "Room 2") == 0 && strcmp(item->event->title, "Sync") == 0);
	ce_item_free(item);

	/* The same value elsewhere: nothing to send. */
	op_init(&op, "Sync");
	op.title = "Daily";
	op.meanwhile = "{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"subject\":\"Daily\"}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(data_count("patches") == 1U);

	/* Another value of the same field: the user is asked, the service keeps its own. */
	op_init(&op, "Daily");
	op.title = "Mine";
	op.meanwhile = "{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"subject\":\"Theirs\"}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "conflict", 20000));
	CHECK(data_count("patches") == 1U);
	data = data_read();
	CHECK(strcmp(event_text(data, "s1", "subject"), "Theirs") == 0);
	mj_free(data);
	item = item_read(home, sent.key, NULL);
	CHECK(item != NULL && strcmp(item->event->title, "Theirs") == 0);
	ce_item_free(item);
	teardown(watch, accountd, daemon);
}

/* Somebody else's change between the reading and the sending. */
static void
test_between(void)
{
	char home[256];
	struct ol_watch *watch;
	struct mj_value *data;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_between\n");
	for (at = 0; at < 2U; at++) {
		setup(home, sizeof(home), SINGLE_EVENT, at == 0U ? "" : ",\"ignore_match\":true", NULL, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.title = "Sync";
		op.meanwhile = "{\"op\":\"meddle\",\"meddle\":{\"id\":\"s1\",\"set\":{\"location\":\"Room 2\"},\"times\":1}}";
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK(data_count("patches") == 1U);
		CHECK(requests_to("PATCH ") == (at == 0U ? 2U : 1U));
		data = data_read();
		CHECK(strcmp(event_text(data, "s1", "subject"), "Sync") == 0);
		CHECK(strcmp(event_text(data, "s1", "location"), "Room 2") == 0);
		mj_free(data);
		teardown(watch, accountd, daemon);
	}

	/* Changed after every reading: the sending stops after a few tries. */
	setup(home, sizeof(home), SINGLE_EVENT, "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Standup");
	op.title = "Sync";
	op.meanwhile = "{\"op\":\"meddle\",\"meddle\":{\"id\":\"s1\",\"set\":{\"location\":\"Room #\"},\"times\":-1}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "conflict", 40000));
	CHECK(requests_to("PATCH ") == 5U);
	CHECK(data_count("patches") == 0U);
	teardown(watch, accountd, daemon);
}

/* Each request cut or refused for a while, and the daemon killed at each step. */
static void
test_retries(void)
{
	static const struct {
		int remove;
		const char *rule;
		unsigned requests;	/* of the method that writes */
	} cases[] = {
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"cut_after\":true}}", 1U },
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"cut_before\":true}}", 2U },
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}}", 2U },
		{ 0, "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"status\":429,\"retry_after\":1,\"reason\":\"tooManyRequests\"}}", 2U },
		{ 0, "{\"when\":{\"method\":\"GET\",\"path\":\"/me/events/\"},\"do\":{\"cut_before\":true}}", 1U },
		{ 0, "{\"when\":{\"method\":\"GET\",\"path\":\"/me/events/\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}}", 1U },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"cut_after\":true}}", 1U },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"cut_before\":true}}", 2U },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}}", 2U },
		{ 1, "{\"when\":{\"method\":\"DELETE\"},\"do\":{\"status\":429,\"retry_after\":1,\"reason\":\"tooManyRequests\"}}", 2U }
	};
	static const struct {
		int remove;
		const char *stop;
		unsigned requests;
	} kills[] = {
		{ 0, "run_after_sending_commit", 1U },
		{ 0, "run_after_send", 1U },
		{ 0, "run_before_result_commit", 1U },
		{ 1, "run_after_sending_commit", 1U },
		{ 1, "run_after_send", 1U },
		{ 1, "run_before_result_commit", 1U }
	};
	char home[256];
	struct ol_watch *watch;
	struct mj_value *data;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_retries\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), SINGLE_EVENT, "", NULL, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.title = cases[at].remove != 0 ? NULL : "Sync";
		op.remove = cases[at].remove;
		submit(home, watch, &op, &sent);
		plan(cases[at].rule);
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(requests_to(cases[at].remove != 0 ? "DELETE " : "PATCH ") == cases[at].requests);
		CHECK(data_count(cases[at].remove != 0 ? "removals" : "patches") == 1U);
		data = data_read();
		CHECK(strcmp(event_text(data, "s1", "subject"), cases[at].remove != 0 ? "" : "Sync") == 0);
		mj_free(data);
		item = item_read(home, sent.key, NULL);
		CHECK((item == NULL) == (cases[at].remove != 0));
		ce_item_free(item);
		teardown(watch, accountd, daemon);
	}
	for (at = 0; at < sizeof(kills) / sizeof(kills[0]); at++) {
		setup(home, sizeof(home), SINGLE_EVENT, "", kills[at].stop, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.title = kills[at].remove != 0 ? NULL : "Sync";
		op.remove = kills[at].remove;
		submit(home, watch, &op, &sent);
		wait_killed(daemon);
		daemon = start_daemon(home, NULL);
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(requests_to(kills[at].remove != 0 ? "DELETE " : "PATCH ") == kills[at].requests);
		CHECK(data_count(kills[at].remove != 0 ? "removals" : "patches") == 1U);
		teardown(watch, accountd, daemon);
	}
}

/*
 * A series moved, moved to another day, left without its rule and given one:
 * the table shows the new turns as soon as the change is done, and after the
 * next reading too.
 */
static void
test_series(void)
{
	static const struct {
		const char *on, *start, *end, *rule, *lines;
	} cases[] = {
		{ "Weekly", "20270112T140000", "20270112T150000", NULL,
		  "Weekly|01-12T05:00;Weekly|01-19T05:00;Weekly|01-26T05:00;Weekly|02-02T05:00;" },
		{ "Weekly", NULL, NULL, "FREQ=WEEKLY;COUNT=3;BYDAY=TU,TH",
		  "Weekly|01-12T05:00;Weekly|01-14T05:00;Weekly|01-19T05:00;" },
		{ "Weekly", NULL, NULL, "", "Weekly|01-12T05:00;" },
		{ "Weekly", NULL, NULL, "FREQ=DAILY;COUNT=2", "Weekly|01-12T05:00;Weekly|01-13T05:00;" }
	};
	char home[256];
	struct ol_watch *watch;
	struct mj_value *body;
	struct lines lines;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int64_t start;
	size_t at;

	printf("== test_series\n");
	setup(home, sizeof(home), SERIES_EVENT("", ""), "", NULL, &watch, &accountd, &daemon);
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		op_init(&op, cases[at].on);
		op.start = cases[at].start;
		op.end = cases[at].end;
		op.rule = cases[at].rule;
		plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":3000}}");
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		lines_read(home, &lines);
		if (strcmp(lines.text, cases[at].lines) != 0)
			printf("  lines %s\n", lines.text);
		CHECK(strcmp(lines.text, cases[at].lines) == 0);
		body = patch_body((unsigned)at);
		CHECK(body != NULL && mj_get(body, "recurrence") != NULL);
		mj_free(body);

		/* The reading the change asked for brings the same. */
		plan("");
		start = clock_ms();
		while (requests_to("/calendarView") == 0U && clock_ms() - start < 10000)
			sleep_ms(100);
		sleep_ms(1500);
		CHECK(wait_account(watch, "idle", 10000));
		lines_read(home, &lines);
		if (strcmp(lines.text, cases[at].lines) != 0)
			printf("  lines after %s\n", lines.text);
		CHECK(strcmp(lines.text, cases[at].lines) == 0);
	}
	teardown(watch, accountd, daemon);
}

/*
 * "This and later": the new series first, then the old one cut short with the
 * service's pattern as it was, even when the daemon is killed between them or
 * the answer of the cut is lost.
 */
static void
test_later(void)
{
	static const char *const expected =
		"Weekly|01-12T01:00;Later|01-19T01:00;Later|01-26T01:00;Later|02-02T01:00;";
	static const char *const stops[] = { NULL, "run_after_result_commit", NULL };
	static const char *const rules[] = { "", "", "{\"when\":{\"method\":\"PATCH\"},\"do\":{\"cut_after\":true}}" };
	char home[256];
	char pattern[512];
	struct ol_watch *watch;
	struct mj_value *body;
	struct mj_value *original;
	struct lines lines;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	char *text;
	char *wanted;
	size_t length;
	size_t at;

	printf("== test_later\n");
	for (at = 0; at < 3U; at++) {
		setup(home, sizeof(home), SERIES_EVENT("", ""), "", stops[at], &watch, &accountd, &daemon);
		op_init(&op, "Weekly");
		op.title = "Later";
		op.reach = CE_REACH_LATER;
		op.name = "20270119T100000";
		plan(rules[at]);
		submit(home, watch, &op, &sent);
		CHECK(sent.count == 2U);
		if (stops[at] != NULL) {
			wait_killed(daemon);
			CHECK(data_count("patches") == 0U);
			daemon = start_daemon(home, NULL);
		}
		CHECK(wait_done(home, sent.uuid[0], 30000));
		CHECK(wait_done(home, sent.uuid[1], 30000));
		CHECK(data_count("patches") == 1U);
		CHECK(requests_to("PATCH ") <= 1U);
		body = patch_body(0U);
		CHECK(body_keys(body, "recurrence"));
		(void)snprintf(pattern, sizeof(pattern), "%s", SERIES_PATTERN);
		original = NULL;
		CHECK(ol_json_parse(pattern, strlen(pattern), &original) == 0);
		text = NULL;
		wanted = NULL;
		CHECK(ol_json_write(mj_get(mj_get(body, "recurrence"), "pattern"), &text, &length) == 0);
		CHECK(ol_json_write(original, &wanted, &length) == 0);
		CHECK(text != NULL && wanted != NULL && strcmp(text, wanted) == 0);
		free(text);
		free(wanted);
		mj_free(original);
		mj_free(body);
		sleep_ms(1500);
		CHECK(wait_account(watch, "idle", 10000));
		lines_read(home, &lines);
		if (strcmp(lines.text, expected) != 0)
			printf("  lines %s\n", lines.text);
		CHECK(strcmp(lines.text, expected) == 0);
		teardown(watch, accountd, daemon);
	}

	/* The new series is refused: the old rule stays. */
	setup(home, sizeof(home), SERIES_EVENT("", ""), "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Weekly");
	op.title = "Later";
	op.reach = CE_REACH_LATER;
	op.name = "20270119T100000";
	plan("{\"when\":{\"method\":\"POST\"},\"do\":{\"status\":400,\"reason\":\"invalidRequest\"}}");
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "refused", 20000));
	sleep_ms(1000);
	CHECK(data_count("patches") == 0U);
	CHECK(requests_to("PATCH ") == 0U);
	teardown(watch, accountd, daemon);
}

/* Removals: there, gone, another title, only the place changed, cut off. */
static void
test_delete(void)
{
	static const struct {
		const char *meanwhile;
		unsigned removals;
		unsigned requests;
		const char *word;	/* NULL: done */
	} cases[] = {
		{ NULL, 1U, 1U, NULL },
		{ "{\"op\":\"event_remove\",\"id\":\"s1\"}", 0U, 0U, NULL },
		{ "{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"subject\":\"Other thing\"}}", 0U, 0U, "conflict" },
		{ "{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"start\":\"2027-01-14T11:00:00\",\"end\":\"2027-01-14T12:00:00\"}}", 0U, 0U, "conflict" },
		{ "{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"location\":\"Room 9\"}}", 1U, 1U, NULL },
		{ "{\"op\":\"meddle\",\"meddle\":{\"id\":\"s1\",\"set\":{\"location\":\"Room 9\"},\"times\":1}}", 1U, 2U, NULL }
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
		setup(home, sizeof(home), SINGLE_EVENT, "", NULL, &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.remove = 1;
		op.meanwhile = cases[at].meanwhile;
		submit(home, watch, &op, &sent);
		if (cases[at].word == NULL) {
			CHECK(wait_done(home, sent.uuid[0], 20000));
			item = item_read(home, sent.key, NULL);
			CHECK(item == NULL);
			ce_item_free(item);
		} else {
			CHECK(wait_blocked(home, sent.uuid[0], cases[at].word, 20000));
		}
		CHECK(data_count("removals") == cases[at].removals);
		CHECK(requests_to("DELETE ") == cases[at].requests);
		teardown(watch, accountd, daemon);
	}
}

/*
 * A change the user was not asked about reaches nobody else: guests of the
 * event, of one turn, or added while it waits, for a change, a cut and a
 * removal.  With the user's word it is sent.
 */
static void
test_others(void)
{
	static const struct {
		const char *events;
		const char *meanwhile;
	} guests[] = {
		{ SERIES_EVENT(GUEST_FIELD, ""), NULL },
		{ SERIES_EVENT("", TURN_OTHER), NULL },
		{ SERIES_EVENT("", ""), "{\"op\":\"event_set\",\"id\":\"w1\",\"set\":{\"fields\":{\"attendees\":" OTHER_GUEST "}}}" },
		{ SERIES_EVENT("", ""), "{\"op\":\"meddle\",\"meddle\":{\"id\":\"w1\",\"set\":{\"fields\":{\"attendees\":" OTHER_GUEST "}},\"times\":1}}" }
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;
	unsigned kind;

	printf("== test_others\n");
	for (at = 0; at < sizeof(guests) / sizeof(guests[0]); at++) {
		for (kind = 0U; kind < 3U; kind++) {
			setup(home, sizeof(home), guests[at].events, "", NULL, &watch, &accountd, &daemon);
			op_init(&op, "Weekly");
			if (kind == 0U) {
				op.place = "Lab";
			} else if (kind == 1U) {
				op.remove = 1;
				op.reach = CE_REACH_LATER;
				op.name = "20270126T100000";
			} else {
				op.remove = 1;
			}
			op.meanwhile = guests[at].meanwhile;
			submit(home, watch, &op, &sent);
			CHECK(wait_blocked(home, sent.uuid[0], "conflict", 20000));
			CHECK(data_count("patches") == 0U);
			CHECK(data_count("removals") == 0U);
			CHECK(mail_count() == 0U);
			/* Added after the reading: the service refused the old version first. */
			if (at == 3U)
				CHECK(requests_to(kind == 2U ? "DELETE " : "PATCH ") == 1U);
			teardown(watch, accountd, daemon);
		}
	}

	/* The user agreed. */
	setup(home, sizeof(home), SERIES_EVENT(GUEST_FIELD, ""), "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Weekly");
	op.place = "Lab";
	op.tell = 1;
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(data_count("patches") == 1U);
	CHECK(mail_count() == 1U);
	op_init(&op, "Weekly");
	op.remove = 1;
	op.tell = 1;
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(data_count("removals") == 1U);
	teardown(watch, accountd, daemon);
}

/*
 * An event removed elsewhere: the change waits for the user and the record is
 * marked gone, also when the daemon stops before it is.
 */
static void
test_removed_there(void)
{
	char home[256];
	struct ol_watch *watch;
	struct ce_item *item;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;
	int gone;

	printf("== test_removed_there\n");
	for (at = 0; at < 2U; at++) {
		setup(home, sizeof(home), SINGLE_EVENT, "", at == 0U ? NULL : "run_after_result_commit", &watch, &accountd, &daemon);
		op_init(&op, "Standup");
		op.title = "Sync";
		op.meanwhile = "{\"op\":\"event_remove\",\"id\":\"s1\"}";
		plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":3000}}");
		submit(home, watch, &op, &sent);
		if (at != 0U) {
			wait_killed(daemon);
			item = item_read(home, sent.key, &gone);
			CHECK(item != NULL && gone == 0);
			ce_item_free(item);
			plan("");
			daemon = start_daemon(home, NULL);
		}
		CHECK(wait_blocked(home, sent.uuid[0], "conflict", 20000));
		CHECK(wait_gone(home, sent.key, 20000));
		CHECK(data_count("patches") == 0U);
		teardown(watch, accountd, daemon);
	}
}

/* Refusals: an online meeting's notes, a turn over a boundary. */
static void
test_refused(void)
{
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;

	printf("== test_refused\n");
	setup(home, sizeof(home), SINGLE_EVENT, "", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Standup");
	op.notes = "n2";
	op.meanwhile = "{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"fields\":{\"isOnlineMeeting\":true}}}";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "refused", 20000));
	CHECK(data_count("patches") == 0U);
	teardown(watch, accountd, daemon);

	setup(home, sizeof(home), SINGLE_EVENT, "", NULL, &watch, &accountd, &daemon);
	change("{\"op\":\"event_set\",\"id\":\"s1\",\"set\":{\"fields\":{\"isOnlineMeeting\":true}}}");
	op_init(&op, "Standup");
	op.title = "Sync";
	submit(home, watch, &op, &sent);
	CHECK(wait_done(home, sent.uuid[0], 20000));
	CHECK(data_count("patches") == 1U);
	teardown(watch, accountd, daemon);

	setup(home, sizeof(home), SERIES_EVENT("", ""), ",\"patch_error\":\"ErrorOccurrenceCrossingBoundary\"", NULL, &watch, &accountd, &daemon);
	op_init(&op, "Weekly");
	op.start = "20270112T140000";
	op.end = "20270112T150000";
	submit(home, watch, &op, &sent);
	CHECK(wait_blocked(home, sent.uuid[0], "crossing", 20000));
	teardown(watch, accountd, daemon);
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
 * A change of a series keeps its removed turns, though the reply to it names
 * none; when the series cannot be read again, the next round brings them back.
 */
static void
test_removed_kept(void)
{
	static const char *const rules[] = {
		"",
		"{\"when\":{\"method\":\"GET\",\"path\":\"/me/events/w1$\"},\"from\":2,\"count\":1,"
		"\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}}"
	};
	char home[256];
	struct ol_watch *watch;
	struct op op;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_removed_kept\n");
	for (at = 0; at < sizeof(rules) / sizeof(rules[0]); at++) {
		setup(home, sizeof(home), SERIES_EVENT("", ""), "", NULL, &watch, &accountd, &daemon);
		ctrl_post("/change", "{\"op\":\"turn_cancel\",\"id\":\"w1\",\"date\":\"2027-01-19\"}");
		CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
		op_init(&op, "Weekly");
		op.title = "Renamed";
		sleep_ms(2000);
		plan(rules[at]);
		submit(home, watch, &op, &sent);
		CHECK(wait_done(home, sent.uuid[0], 20000));
		CHECK(data_count("patches") == 1U);
		CHECK(wait_exdate(home, sent.key, "EXDATE:20270119T100000", 30000));
		CHECK(requests_to("GET /v1.0/me/events/w1") >= 2U + (unsigned)at);
		teardown(watch, accountd, daemon);
	}
}
