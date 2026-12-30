/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync creating events at Microsoft Graph.
 *
 * Changes made with ce_change_create are put into the account's incoming
 * directory, as Calendar does, and the daemon runs against accountd-fake and a
 * fake Microsoft Graph.  The cases are each kind of event, a sending that ends
 * in every way (the connection cut before and after the service did it, a busy
 * service, the daemon killed at each step), a mark the service refuses, a
 * change unsure for longer than the service keeps the mark, the events that
 * are not sent, and a shared calendar that may not be written.  The test
 * counts what the service made and reads the account's table.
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
	"{\"id\":\"AAMkMain\",\"name\":\"Calendar\",\"canEdit\":true,\"isDefaultCalendar\":true}," \
	"{\"id\":\"AAMkOther\",\"name\":\"Side\",\"canEdit\":true}," \
	"{\"id\":\"AAMkLooked\",\"name\":\"Looked\",\"canEdit\":false}"

/* A meeting with somebody else, held by the service. */
#define SHARED_EVENT \
	"{\"id\":\"s9\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Meeting\",\"location\":\"\"," \
	"\"zone\":\"UTC\",\"start\":\"2027-01-14T09:00:00\",\"end\":\"2027-01-14T10:00:00\"," \
	"\"fields\":{\"isOrganizer\":true,\"attendees\":[{\"type\":\"required\"," \
	"\"status\":{\"response\":\"none\"},\"emailAddress\":{\"name\":\"Other\",\"address\":\"other@example.com\"}}]," \
	"\"organizer\":{\"emailAddress\":{\"name\":\"User\",\"address\":\"user@example.com\"}}}}"

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

/* One change waited for. */
struct sent {
	char uuid[37];
	char object[OL_DB_KEY_MAX + 1U];
};

/* The values of one new event. */
struct spec {
	const char *calendar;
	const char *title;
	const char *start;
	const char *end;
	const char *rule;
	int alarm;		/* minutes; -1000: none */
	const char *of;		/* the key a copy was made from */
	const char *extra;	/* "dates" or "gone" added to the change */
};

/* The record the queue holds of one change, when it still does. */
struct queued {
	int there;
	unsigned state;
	int unsure;
	char error[17];
	char object[OL_DB_KEY_MAX + 1U];
	uint64_t seq;
};

/* The lines a view shows. */
struct lines {
	size_t count;
	size_t titled;
	const char *title;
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
static unsigned stat_number(const char *name);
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
static void spec_init(struct spec *spec);
static void stream_of(const char *calendar, char *stream);
static void when_make(const char *text, struct ce_when *when);
static void event_make(const struct spec *spec, struct ce_event *event);
static void submit(const char *home, struct ol_watch *watch, const struct spec *spec, struct sent *sent);
static void submit_title(const char *home, struct ol_watch *watch, const struct sent *after, const char *title, struct sent *sent);
static void queued_read(const char *home, const char *uuid, struct queued *queued);
static int recorded_done(const char *home, const char *uuid);
static int wait_done(const char *home, const char *uuid, int timeout_ms);
static int wait_blocked(const char *home, const char *uuid, const char *word, int timeout_ms);
static int wait_unsure(const char *home, const char *uuid, int timeout_ms);
static void resolve(const char *home, const char *object, char *key, size_t room);
static struct ce_item *item_read(const char *home, const char *key);
static size_t turns_of(const struct ce_item *item);
static int count_turn(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end);
static void first_sent_age(const char *home, int64_t seconds);
static void setup(char *home, size_t room, const char *events, const char *options, const char *stop, struct ol_watch **watch, pid_t *accountd, pid_t *daemon);
static void teardown(struct ol_watch *watch, pid_t accountd, pid_t daemon);
static void test_create(void);
static void test_retries(void);
static void test_killed(void);
static void test_conflict(void);
static void test_old_unsure(void);
static void test_refusals(void);
static void test_denied(void);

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

	test_create();
	test_retries();
	test_killed();
	test_conflict();
	test_old_unsure();
	test_refusals();
	test_denied();

	if (failures != 0) {
		printf("calendarsync-write-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-write-test: PASS\n");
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

/* "created" or "duplicate_creates" of the service since it was loaded. */
static unsigned
stat_number(
	const char *name)
{
	static char stats[1U << 20];
	struct mj_value *root;
	int64_t number;

	CHECK(ctrl_request("GET", "/stats", "", stats, sizeof(stats)) == 0);
	root = NULL;
	CHECK(ol_json_parse(stats, strlen(stats), &root) == 0);
	number = 0;
	if (root != NULL)
		(void)ol_json_integer(root, name, &number);
	mj_free(root);
	return (unsigned)number;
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
spec_init(
	struct spec *spec)
{
	memset(spec, 0, sizeof(*spec));
	spec->calendar = "AAMkMain";
	spec->title = "Zebra";
	spec->start = "20270112T100000";
	spec->end = "20270112T110000";
	spec->alarm = -1000;
}

static void
stream_of(
	const char *calendar,
	char *stream)
{
	CHECK(ce_stream_of(calendar, stream) == 0);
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
event_make(
	const struct spec *spec,
	struct ce_event *event)
{
	memset(event, 0, sizeof(*event));
	event->title = (char *)spec->title;
	event->place = (char *)"Quokka";
	when_make(spec->start, &event->start);
	when_make(spec->end, &event->end);
	event->can = CE_CAN_CHANGE | CE_CAN_WHEN | CE_CAN_NOTES | CE_CAN_DELETE | CE_CAN_ALARM;
	if (spec->alarm != -1000) {
		event->alarms[0] = spec->alarm;
		event->alarm_count = 1U;
	}
}

/* Puts the change that creates an event into the account's directory. */
static void
submit(
	const char *home,
	struct ol_watch *watch,
	const struct spec *spec,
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

	memset(sent, 0, sizeof(*sent));
	event_make(spec, &event);
	stream_of(spec->calendar, stream);
	CHECK(ce_change_create(stream, &event, spec->rule, NULL, &changes) == 0);
	CHECK(changes.count == 1U);
	if (changes.count != 1U)
		return;
	value = ol_json_object(changes.change[0].patch, "event");
	if (spec->extra != NULL) {
		list = mj_new(MJ_ARRAY);
		entry = mj_new(MJ_STRING);
		entry->text = strdup("20270119T100000");
		mj_append(list, entry);
		CHECK(mj_attach(value, spec->extra, list) == 0);
	}
	if (spec->of != NULL) {
		of = mj_new(MJ_OBJECT);
		CHECK(ol_json_set_text(of, "key", spec->of) == 0);
		CHECK(ol_json_set_text(of, "original", "") == 0);
		CHECK(mj_attach(changes.change[0].patch, "of", of) == 0);
	}
	account_path(home, "", directory, sizeof(directory));
	CHECK(ol_incoming_put(directory, &changes.change[0], -1, sent->uuid) == 0);
	(void)snprintf(sent->object, sizeof(sent->object), "%s", changes.change[0].object);
	ce_changes_clear(&changes);
	CHECK(ol_watch_send(watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
}

/* A title change of an event still being created, as Calendar makes it. */
static void
submit_title(
	const char *home,
	struct ol_watch *watch,
	const struct sent *after,
	const char *title,
	struct sent *sent)
{
	struct spec spec;
	struct ce_event event;
	struct ce_event wanted;
	struct ce_group group;
	struct ce_target target;
	struct ce_edit edit;
	struct ce_changes changes;
	char directory[512];

	memset(sent, 0, sizeof(*sent));
	spec_init(&spec);
	event_make(&spec, &event);
	wanted = event;
	wanted.title = (char *)title;
	memset(&group, 0, sizeof(group));
	group.master = &event;
	memset(&target, 0, sizeof(target));
	target.group = &group;
	target.key = after->object;
	target.last = after->uuid;
	memset(&edit, 0, sizeof(edit));
	edit.event = &wanted;
	edit.fields = CE_F_TITLE;
	CHECK(ce_change_edit(&target, CE_REACH_ALL, NULL, &edit, 0, &changes) == 0);
	CHECK(changes.count == 1U);
	if (changes.count != 1U)
		return;
	account_path(home, "", directory, sizeof(directory));
	CHECK(ol_incoming_put(directory, &changes.change[0], -1, sent->uuid) == 0);
	(void)snprintf(sent->object, sizeof(sent->object), "%s", changes.change[0].object);
	ce_changes_clear(&changes);
	CHECK(ol_watch_send(watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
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

/* Waits until a change waits unsure of having arrived. */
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
		if (queued.there && queued.state == OL_CHANGE_WAITING && queued.unsure != 0)
			return 1;
		if (clock_ms() - start > timeout_ms)
			return 0;
		sleep_ms(20);
	}
}

/* The key an object's name stands for now. */
static void
resolve(
	const char *home,
	const char *object,
	char *key,
	size_t room)
{
	struct ol_db *db;
	char path[512];
	char *now;
	unsigned damaged;

	key[0] = '\0';
	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	if (ol_db_open(path, 0U, &db, &damaged) != 0)
		return;
	now = ol_queue_resolve_object(db, object);
	if (now != NULL)
		(void)snprintf(key, room, "%s", now);
	free(now);
	ol_db_close(db);
}

static struct ce_item *
item_read(
	const char *home,
	const char *key)
{
	struct ol_db *db;
	struct ce_item *item;
	char path[512];
	void *value;
	size_t length;
	unsigned damaged;
	int gone;

	account_path(home, "/data.db", path, sizeof(path));
	db = NULL;
	if (ol_db_open(path, 0U, &db, &damaged) != 0)
		return NULL;
	value = NULL;
	length = 0U;
	item = NULL;
	if (ol_item_get(db, key, &value, &length, &gone) == 0)
		(void)ce_item_read(value, length, &item);
	free(value);
	ol_db_close(db);
	return item;
}

/* The turns a record alone shows in the window. */
static size_t
turns_of(
	const struct ce_item *item)
{
	const struct ce_item *items[1];
	struct ce_group *group;
	unsigned partly;
	size_t count;

	items[0] = item;
	group = NULL;
	CHECK(ce_items_group(items, 1U, &group) == 0);
	if (group == NULL)
		return 0U;
	count = 0U;
	partly = 0U;
	CHECK(ce_group_each(group, WIDE_FROM, WIDE_TO, ce_zone_utc(), count_turn, &count, &partly) == 0);
	ce_group_free(group);
	return count;
}

static int
count_turn(
	void *context,
	const struct ce_event *event,
	const struct ce_turn *turn,
	int64_t end)
{
	(void)event;
	(void)turn;
	(void)end;
	(*(size_t *)context)++;
	return 0;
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

/* One event, a series and a day are each made once and kept under their own keys. */
static void
test_create(void)
{
	char home[256];
	char key[OL_DB_KEY_MAX + 1U];
	char prefix[96];
	char stream[CE_STREAM_ROOM];
	struct ol_watch *watch;
	struct queued queued;
	struct spec spec;
	struct sent single;
	struct sent series;
	struct sent day;
	struct sent titled;
	struct ce_item *item;
	pid_t accountd;
	pid_t daemon;
	int64_t start;

	printf("== test_create\n");
	setup(home, sizeof(home), "", "", NULL, &watch, &accountd, &daemon);
	stream_of("AAMkMain", stream);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/AAMkNew", stream);

	/* A title change made while it is sent follows the event to its key. */
	plan("{\"when\":{\"method\":\"POST\"},\"do\":{\"delay_ms\":1500}}");
	spec_init(&spec);
	spec.alarm = 15;
	submit(home, watch, &spec, &single);
	start = clock_ms();
	while (requests_to("POST ") == 0U && clock_ms() - start < 15000)
		sleep_ms(20);
	submit_title(home, watch, &single, "Zebra two", &titled);
	CHECK(wait_done(home, single.uuid, 20000));
	resolve(home, single.object, key, sizeof(key));
	CHECK(strncmp(key, prefix, strlen(prefix)) == 0);
	item = item_read(home, key);
	CHECK(item != NULL && item->event->title != NULL && strcmp(item->event->title, "Zebra") == 0);
	CHECK(item != NULL && item->kind == CE_ITEM_ONE && item->event->alarm_count == 1U && item->event->alarms[0] == 15);
	ce_item_free(item);
	CHECK(wait_blocked(home, titled.uuid, "refused", 20000));
	queued_read(home, titled.uuid, &queued);
	resolve(home, queued.object, key, sizeof(key));
	CHECK(strncmp(key, prefix, strlen(prefix)) == 0);

	/* A series shows its turns before the next reading brings them. */
	plan("{\"path\":\"/calendarView\",\"from\":1,\"count\":null,\"do\":{\"delay_ms\":3000}}");
	spec_init(&spec);
	spec.rule = "FREQ=WEEKLY;COUNT=3";
	submit(home, watch, &spec, &series);
	CHECK(wait_done(home, series.uuid, 20000));
	resolve(home, series.object, key, sizeof(key));
	item = item_read(home, key);
	CHECK(item != NULL && item->kind == CE_ITEM_SERIES && item->spread == 0);
	CHECK(item != NULL && turns_of(item) == 3U);
	ce_item_free(item);
	plan("");

	/* A day. */
	spec_init(&spec);
	spec.start = "20270113";
	spec.end = "20270114";
	submit(home, watch, &spec, &day);
	CHECK(wait_done(home, day.uuid, 20000));
	resolve(home, day.object, key, sizeof(key));
	item = item_read(home, key);
	CHECK(item != NULL && item->event->start.all_day != 0 && item->event->start.clock.day == 13);
	ce_item_free(item);

	CHECK(stat_number("created") == 3U);
	CHECK(stat_number("duplicate_creates") == 0U);
	teardown(watch, accountd, daemon);
}

/* However the sending ends, the service makes one event. */
static void
test_retries(void)
{
	static const struct {
		const char *rule;
		unsigned repeats;	/* requests the service answered as made before */
	} cases[] = {
		{ "{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_after\":true}}", 1U },
		{ "{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_before\":true}}", 0U },
		{ "{\"when\":{\"method\":\"POST\"},\"do\":{\"status\":503,\"retry_after\":1,\"reason\":\"serviceNotAvailable\"}}", 0U },
		{ "{\"when\":{\"method\":\"POST\"},\"do\":{\"status\":429,\"retry_after\":1,\"reason\":\"tooManyRequests\"}}", 0U }
	};
	char home[256];
	struct ol_watch *watch;
	struct spec spec;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_retries\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), "", "", NULL, &watch, &accountd, &daemon);
		plan(cases[at].rule);
		spec_init(&spec);
		submit(home, watch, &spec, &sent);
		CHECK(wait_done(home, sent.uuid, 30000));
		CHECK(requests_to("POST ") == 2U);
		CHECK(stat_number("created") == 1U);
		CHECK(stat_number("duplicate_creates") == cases[at].repeats);
		teardown(watch, accountd, daemon);
	}
}

/* Killed before sending, after the answer or before the table is written. */
static void
test_killed(void)
{
	static const struct {
		const char *stop;
		unsigned repeats;
	} cases[] = {
		{ "run_after_sending_commit", 0U },
		{ "run_after_send", 1U },
		{ "run_before_result_commit", 1U }
	};
	char home[256];
	struct ol_watch *watch;
	struct spec spec;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	int64_t start;
	int status;
	size_t at;

	printf("== test_killed\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), "", "", cases[at].stop, &watch, &accountd, &daemon);
		spec_init(&spec);
		submit(home, watch, &spec, &sent);
		start = clock_ms();
		while (waitpid(daemon, &status, WNOHANG) != daemon && clock_ms() - start < 20000)
			sleep_ms(20);
		CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
		daemon = start_daemon(home, NULL);
		CHECK(wait_done(home, sent.uuid, 30000));
		CHECK(stat_number("created") == 1U);
		CHECK(stat_number("duplicate_creates") == cases[at].repeats);
		teardown(watch, accountd, daemon);
	}
}

/* A mark refused as used: the event is looked for; never found, the change waits. */
static void
test_conflict(void)
{
	char home[256];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct spec spec;
	struct sent sent;
	struct ce_item *item;
	pid_t accountd;
	pid_t daemon;

	printf("== test_conflict\n");
	setup(home, sizeof(home), "", ",\"repeat\":\"conflict\"", NULL, &watch, &accountd, &daemon);
	plan("{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_after\":true}}");
	spec_init(&spec);
	spec.rule = "FREQ=DAILY;COUNT=2";
	submit(home, watch, &spec, &sent);
	CHECK(wait_done(home, sent.uuid, 30000));
	CHECK(stat_number("created") == 1U);
	CHECK(stat_number("duplicate_creates") == 1U);
	resolve(home, sent.object, key, sizeof(key));
	item = item_read(home, key);
	CHECK(item != NULL && item->kind == CE_ITEM_SERIES);
	ce_item_free(item);
	teardown(watch, accountd, daemon);

	setup(home, sizeof(home), "", "", NULL, &watch, &accountd, &daemon);
	plan("{\"when\":{\"method\":\"POST\",\"count\":null},\"do\":{\"status\":409,\"reason\":\"ErrorIrresolvableConflict\"}}");
	spec_init(&spec);
	submit(home, watch, &spec, &sent);
	CHECK(wait_blocked(home, sent.uuid, "conflict", 30000));
	CHECK(requests_to("POST ") == 5U);
	CHECK(stat_number("created") == 0U);
	teardown(watch, accountd, daemon);
}

/* Unsure for longer than the service keeps a mark: looked for before anything. */
static void
test_old_unsure(void)
{
	static const struct {
		const char *rule;
		int made;
	} cases[] = {
		{ "{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_after\":true}}", 1 },
		{ "{\"when\":{\"method\":\"POST\"},\"do\":{\"cut_before\":true}}", 0 }
	};
	char home[256];
	struct ol_watch *watch;
	struct spec spec;
	struct sent sent;
	pid_t accountd;
	pid_t daemon;
	size_t at;

	printf("== test_old_unsure\n");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		setup(home, sizeof(home), "", "", NULL, &watch, &accountd, &daemon);
		plan(cases[at].rule);
		spec_init(&spec);
		submit(home, watch, &spec, &sent);
		CHECK(wait_unsure(home, sent.uuid, 20000));
		stop_daemon(daemon);
		first_sent_age(home, 4000);
		plan("");
		daemon = start_daemon(home, NULL);
		if (cases[at].made)
			CHECK(wait_done(home, sent.uuid, 30000));
		else
			CHECK(wait_blocked(home, sent.uuid, "unknown", 30000));
		CHECK(requests_to("POST ") == 0U);
		CHECK(requests_to("/calendarView") >= 1U);
		CHECK(stat_number("created") == (unsigned)cases[at].made);
		teardown(watch, accountd, daemon);
	}
}

/* What cannot be sent is not: no request, and the reason on the change. */
static void
test_refusals(void)
{
	static const struct {
		const char *calendar;
		const char *rule;
		const char *extra;
		int alarm;
		int of;
		const char *word;
	} cases[] = {
		{ "AAMkMain", "FREQ=DAILY", "dates", -1000, 0, "rule" },
		{ "AAMkMain", "FREQ=DAILY", "gone", -1000, 0, "rule" },
		{ "AAMkMain", "FREQ=HOURLY", NULL, -1000, 0, "rule" },
		{ "AAMkMain", NULL, NULL, -10, 0, "refused" },
		{ "AAMkMain", NULL, NULL, -1000, 1, "refused" },
		{ "AAMkLooked", NULL, NULL, -1000, 0, "read_only" },
		{ "AAMkNowhere", NULL, NULL, -1000, 0, "gone" }
	};
	char home[256];
	char stream[CE_STREAM_ROOM];
	char shared[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct spec spec;
	struct sent sent;
	struct ce_item *item;
	pid_t accountd;
	pid_t daemon;
	int64_t start;
	size_t at;

	printf("== test_refusals\n");
	setup(home, sizeof(home), SHARED_EVENT, "", NULL, &watch, &accountd, &daemon);
	stream_of("AAMkMain", stream);
	CHECK(ol_key(shared, sizeof(shared), stream, "s9") == 0);
	start = clock_ms();
	for (;;) {
		item = item_read(home, shared);
		if (item != NULL || clock_ms() - start > 15000)
			break;
		sleep_ms(100);
	}
	CHECK(item != NULL && item->event->person_count != 0U);
	ce_item_free(item);
	plan("");
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		spec_init(&spec);
		spec.calendar = cases[at].calendar;
		spec.rule = cases[at].rule;
		spec.extra = cases[at].extra;
		spec.alarm = cases[at].alarm;
		spec.of = cases[at].of ? shared : NULL;
		submit(home, watch, &spec, &sent);
		CHECK(wait_blocked(home, sent.uuid, cases[at].word, 20000));
	}
	CHECK(requests_to("POST ") == 0U);
	teardown(watch, accountd, daemon);
}

/* A shared calendar that may not be written stops its change alone. */
static void
test_denied(void)
{
	char home[256];
	char key[OL_DB_KEY_MAX + 1U];
	struct ol_watch *watch;
	struct spec spec;
	struct sent denied;
	struct sent other;
	struct ce_item *item;
	char stream[CE_STREAM_ROOM];
	pid_t accountd;
	pid_t daemon;
	int64_t start;

	printf("== test_denied\n");
	setup(home, sizeof(home), "", "", NULL, &watch, &accountd, &daemon);
	plan("{\"when\":{\"method\":\"POST\",\"path\":\"/calendars/AAMkMain/events\",\"count\":null},"
	     "\"do\":{\"status\":403,\"reason\":\"ErrorAccessDenied\"}}");
	spec_init(&spec);
	submit(home, watch, &spec, &denied);
	CHECK(wait_blocked(home, denied.uuid, "read_only", 20000));
	spec.calendar = "AAMkOther";
	submit(home, watch, &spec, &other);
	CHECK(wait_done(home, other.uuid, 20000));
	CHECK(stat_number("created") == 1U);

	/* The reading of the calendar goes on. */
	change("{\"op\":\"event_put\",\"event\":{\"id\":\"n1\",\"calendar\":\"AAMkMain\",\"type\":\"single\",\"subject\":\"Zebra read\","
	       "\"zone\":\"UTC\",\"start\":\"2027-01-20T09:00:00\",\"end\":\"2027-01-20T10:00:00\"}}");
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	stream_of("AAMkMain", stream);
	CHECK(ol_key(key, sizeof(key), stream, "n1") == 0);
	start = clock_ms();
	for (;;) {
		item = item_read(home, key);
		if (item != NULL || clock_ms() - start > 15000)
			break;
		sleep_ms(100);
	}
	CHECK(item != NULL);
	ce_item_free(item);
	CHECK(wait_account(watch, "idle", 10000));
	teardown(watch, accountd, daemon);
}
