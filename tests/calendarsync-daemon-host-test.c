/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync and its list of calendars.
 *
 * The first part puts lists into a table at given times and checks when a
 * calendar that a list leaves out is removed.  The second part runs the
 * daemon against accountd-fake and a fake Microsoft Graph: the list reaches
 * the table, a list that fails changes nothing, accounts that cannot be used
 * show why, and a change put into the daemon's directory stays blocked.
 */

#include "userland/desktop/calendar/core/item.h"
#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/calendarsync/calendarsync.h"
#include "userland/desktop/calendarsync/graph-event.h"
#include "userland/desktop/libonline/control.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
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
#define ID_B		"22222222222222222222222222222222"
#define ID_C		"33333333333333333333333333333333"

/* The accounts of the fake account daemon. */
#define LINE_A		ID_A "\t1\t2\t0\tuser@example.com\tUser\ttoken-a\t3600\n"
#define LINE_B		ID_B "\t2\t2\t0\tsecond@example.com\tSecond\ttoken-b\t3600\n"
#define LINE_C		ID_C "\t4\t2\t0\tthird@example.com\tThird\ttoken-c\t3600\n"
#define LINE_B_OUT	ID_B "\t2\t2\t2\tsecond@example.com\tSecond\ttoken-b\t3600\n"
#define ID_D		"44444444444444444444444444444444"
#define LINE_D		ID_D "\t3\t2\t0\tfourth@example.com\tFourth\ttoken-d\t3600\n"
#define ID_E		"55555555555555555555555555555555"
#define LINE_E		ID_E "\t4\t2\t0\tfifth@example.com\tFifth\tapple-pass\t3600\n"

/* Two calendars: the main one, listed second, and one only looked at. */
#define TWO_CALENDARS \
	"{\"id\":\"AAMkHol\",\"name\":\"Holidays\",\"hexColor\":\"\",\"color\":\"lightGreen\",\"canEdit\":false,\"isDefaultCalendar\":false,\"changeKey\":\"h1\"}," \
	"{\"id\":\"AAMkMain\",\"name\":\"Calendar\",\"hexColor\":\"#112233\",\"canEdit\":true,\"isDefaultCalendar\":true,\"changeKey\":\"m1\"}"

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

static int failures;
static const char *daemon_path;
static const char *accountd_path;
static const char *work_path;
static unsigned server_port;
static unsigned control_port;
static unsigned google_port;
static unsigned google_control;
static char google_base[128];
static unsigned caldav_port;
static unsigned caldav_control;
static char caldav_base[128];
static const char *ca_path;

static void do_check(int cond, int line, const char *text);
static void sleep_ms(int ms);
static int64_t clock_ms(void);
static int ctrl_post(const char *path, const char *body);
static int ctrl_get(const char *path, char *out, size_t room);
static void write_text(const char *path, const char *text);
static void make_directory(const char *path);
static void found_make(const char *calendars, struct cs_found *found);
static void found_free(struct cs_found *found);
static int record_read(struct ol_db *db, const char *id, struct ce_calendar *calendar);
static void record_key(const char *id, char *key, size_t room);
static void item_put(struct ol_db *db, const char *id);
static int item_is(struct ol_db *db, const char *id);
static struct ol_db *table_open(const char *path, unsigned flags);
static char *table_dump(const char *path, const char *skip);
static void put_list(struct ol_db *db, const char *calendars, int writes, int64_t now);
static void test_absent(void);
static void test_empty_and_unread(void);
static void test_reopen_and_forgotten(void);
static pid_t start_accountd(const char *home, const char *lines);
static pid_t start_daemon(const char *home);
static int stop_process(pid_t pid);
static int wait_account(struct ol_watch *watch, const char *id, const char *phase, const char *error, int timeout_ms);
static void watch_notify(void *context);
static void load_calendars(const char *calendars, int page_size);
static void table_path(const char *home, const char *id, char *path, size_t room);
static void test_daemon_list(void);
static void test_daemon_pages(void);
static void test_daemon_accounts(void);
static void test_daemon_change(void);
static int google_post(const char *path, const char *body);
static int caldav_post(const char *path, const char *body);
static size_t google_items(const char *path, const char *calendar_id);
static int google_title_wait(const char *path, const char *calendar_id, const char *id, const char *title);
static void test_daemon_google(void);
static void test_daemon_caldav(void);

int
main(
	int argc,
	char **argv)
{
	if (argc != 11) {
		fprintf(stderr, "usage: %s DAEMON ACCT_FAKE WORK PORT CTRL CA GOOGLE_PORT GOOGLE_CTRL CALDAV_PORT CALDAV_CTRL\n", argv[0]);
		return 2;
	}
	daemon_path = argv[1];
	accountd_path = argv[2];
	work_path = argv[3];
	server_port = (unsigned)atoi(argv[4]);
	control_port = (unsigned)atoi(argv[5]);
	ca_path = argv[6];
	google_port = (unsigned)atoi(argv[7]);
	google_control = (unsigned)atoi(argv[8]);
	caldav_port = (unsigned)atoi(argv[9]);
	caldav_control = (unsigned)atoi(argv[10]);
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);

	test_absent();
	test_empty_and_unread();
	test_reopen_and_forgotten();
	test_daemon_list();
	test_daemon_pages();
	test_daemon_accounts();
	test_daemon_change();
	test_daemon_google();
	test_daemon_caldav();

	if (failures != 0) {
		printf("calendarsync-daemon-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-daemon-test: PASS\n");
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
	struct sockaddr_in address;
	char head[512];
	char answer[65536];
	const char *start;
	size_t length;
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
	if (write(fd, head, strlen(head)) < 0 || write(fd, body, length) < 0) {
		(void)close(fd);
		return -1;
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

static int
ctrl_post(
	const char *path,
	const char *body)
{
	return ctrl_request("POST", path, body, NULL, 0U);
}

static int
ctrl_get(
	const char *path,
	char *out,
	size_t room)
{
	return ctrl_request("GET", path, "", out, room);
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

/* Reads calendars written as the service lists them, in their order. */
static void
found_make(
	const char *calendars,
	struct cs_found *found)
{
	struct mj_value *array;
	struct mj_value *element;
	char *json;
	size_t length;
	int order;
	int error;

	found->calendars = calloc(512U, sizeof(*found->calendars));
	found->count = 0U;
	length = strlen(calendars) + 3U;
	json = malloc(length);
	(void)snprintf(json, length, "[%s]", calendars);
	array = NULL;
	error = ol_json_parse(json, strlen(json), &array);
	CHECK(error == 0);
	order = 0;
	for (element = array->child; element != NULL; element = element->next) {
		error = cg_calendar_read(element, order, &found->calendars[found->count]);
		CHECK(error == 0);
		found->count++;
		order++;
	}
	mj_free(array);
	free(json);
}

static void
found_free(
	struct cs_found *found)
{
	cs_calendars_free(found->calendars, found->count);
	found->calendars = NULL;
	found->count = 0U;
}

static void
record_key(
	const char *id,
	char *key,
	size_t room)
{
	char stream[CE_STREAM_ROOM];

	(void)ce_stream_of(id, stream);
	(void)snprintf(key, room, "k/cal/%s", stream);
}

static int
record_read(
	struct ol_db *db,
	const char *id,
	struct ce_calendar *calendar)
{
	char key[64];
	void *value;
	size_t length;
	int error;

	memset(calendar, 0, sizeof(*calendar));
	record_key(id, key, sizeof(key));
	value = NULL;
	error = ol_db_get(db, key, &value, &length);
	if (error != 0)
		return error;
	error = ce_calendar_read(value, length, calendar);
	free(value);
	return error;
}

/* Puts one item of a calendar, as the daemon's page would. */
static void
item_put(
	struct ol_db *db,
	const char *id)
{
	struct ol_batch *batch;
	char stream[CE_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];

	(void)ce_stream_of(id, stream);
	CHECK(ol_key(key, sizeof(key), stream, "e1") == 0);
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, key, "L0000000001\n{}", 14U) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
}

static int
item_is(
	struct ol_db *db,
	const char *id)
{
	char stream[CE_STREAM_ROOM];
	char prefix[64];

	(void)ce_stream_of(id, stream);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	return ol_db_count(db, prefix) != 0U;
}

static struct ol_db *
table_open(
	const char *path,
	unsigned flags)
{
	struct ol_db *db;
	unsigned damaged;
	int error;

	db = NULL;
	damaged = 0U;
	error = ol_db_open(path, flags, &db, &damaged);
	CHECK(error == 0);
	return db;
}

/* Every key and value of a table as one text, but those beginning with skip. */
static char *
table_dump(
	const char *path,
	const char *skip)
{
	struct ol_db *db;
	char key[OL_DB_KEY_MAX + 1U];
	char last[OL_DB_KEY_MAX + 1U];
	char *text;
	void *value;
	size_t length;
	size_t used;
	size_t room;
	int has;
	int same;

	db = table_open(path, 0U);
	room = 1U << 20;
	text = calloc(1U, room);
	used = 0U;
	has = 0;
	while (db != NULL && ol_db_next(db, "", has ? last : NULL, key, sizeof(key)) == 0) {
		(void)snprintf(last, sizeof(last), "%s", key);
		has = 1;
		same = 1;
		if (skip != NULL)
			same = strncmp(key, skip, strlen(skip));
		if (same == 0)
			continue;
		value = NULL;
		length = 0U;
		if (ol_db_get(db, key, &value, &length) != 0)
			continue;
		if (used + strlen(key) + length + 3U < room)
			used += (size_t)snprintf(text + used, room - used, "%s=%s\n", key, (const char *)value);
		free(value);
	}
	ol_db_close(db);
	return text;
}

static void
put_list(
	struct ol_db *db,
	const char *calendars,
	int writes,
	int64_t now)
{
	struct cs_found found;
	int error;

	found_make(calendars, &found);
	error = cs_calendars_put(db, &found, writes, now);
	CHECK(error == 0);
	found_free(&found);
}

#define ONE_A	"{\"id\":\"A\",\"name\":\"First\",\"canEdit\":true,\"isDefaultCalendar\":true}"
#define ONE_B	"{\"id\":\"B\",\"name\":\"Second\",\"canEdit\":true}"

/* A calendar a list leaves out stays until it is gone twice and ten minutes. */
static void
test_absent(void)
{
	char path[512];
	struct ol_db *db;
	struct ce_calendar record;
	uint64_t serial;

	printf("== test_absent\n");
	(void)snprintf(path, sizeof(path), "%s/absent.db", work_path);
	db = table_open(path, OL_DB_WRITE);
	put_list(db, ONE_A "," ONE_B, 0, 1000);
	serial = ol_db_serial(db);
	put_list(db, ONE_A "," ONE_B, 0, 1001);
	CHECK(ol_db_serial(db) == serial);
	CHECK(record_read(db, "B", &record) == 0);
	CHECK(record.can_write == 0 && record.order == 1 && record.absent == 0U);
	ce_calendar_clear(&record);
	item_put(db, "B");

	/* Left out at 0, 60 and 599 seconds: still here. */
	put_list(db, ONE_A, 0, 1000);
	CHECK(record_read(db, "B", &record) == 0);
	CHECK(record.absent == 1U && record.absent_since == 1000);
	ce_calendar_clear(&record);
	put_list(db, ONE_A, 0, 1060);
	put_list(db, ONE_A, 0, 1599);
	CHECK(record_read(db, "B", &record) == 0);
	CHECK(record.absent == 3U);
	ce_calendar_clear(&record);
	CHECK(item_is(db, "B"));

	/* At 600 seconds it goes, with its events. */
	put_list(db, ONE_A, 0, 1600);
	CHECK(record_read(db, "B", &record) == ENOENT);
	CHECK(!item_is(db, "B"));

	/* Seen again in between: the count starts over. */
	put_list(db, ONE_A "," ONE_B, 0, 2000);
	put_list(db, ONE_A, 0, 2001);
	put_list(db, ONE_A "," ONE_B, 0, 2002);
	CHECK(record_read(db, "B", &record) == 0);
	CHECK(record.absent == 0U && record.absent_since == 0);
	ce_calendar_clear(&record);
	put_list(db, ONE_A, 0, 2700);
	CHECK(record_read(db, "B", &record) == 0);
	CHECK(record.absent == 1U && record.absent_since == 2700);
	ce_calendar_clear(&record);
	ol_db_close(db);
}

static unsigned
how_repeat(
	void *context,
	const struct ol_change *change)
{
	(void)context;
	(void)change;
	return OL_HOW_REPEAT;
}

/* An empty list counts the same; unread records stay; a waiting change keeps a calendar. */
static void
test_empty_and_unread(void)
{
	static const struct ol_queue_ops ops = { how_repeat, NULL, NULL, NULL, NULL, NULL, NULL, NULL };
	static const char newer[] = "{\"v\":2,\"id\":\"N\"}";
	char path[512];
	char directory[256];
	char object[OL_DB_KEY_MAX + 1U];
	char stream[CE_STREAM_ROOM];
	char key[64];
	struct ol_db *db;
	struct ol_queue *queue;
	struct ol_change change;
	struct ol_batch *batch;
	struct ce_calendar record;
	struct mj_value *patch;
	void *value;
	size_t length;
	uint64_t serial;

	printf("== test_empty_and_unread\n");
	(void)snprintf(directory, sizeof(directory), "%s/empty", work_path);
	make_directory(directory);
	(void)snprintf(path, sizeof(path), "%s/data.db", directory);
	db = table_open(path, OL_DB_WRITE);
	put_list(db, ONE_A "," ONE_B, 0, 100);
	item_put(db, "A");
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, "k/cal/0000000000000000", "garbage", 7U) == 0);
	CHECK(ol_batch_put(batch, "k/cal/1111111111111111", newer, sizeof(newer) - 1U) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);

	put_list(db, "", 0, 1000);
	put_list(db, "", 0, 1599);
	CHECK(record_read(db, "A", &record) == 0);
	ce_calendar_clear(&record);
	put_list(db, "", 0, 1600);
	CHECK(record_read(db, "A", &record) == ENOENT);
	CHECK(record_read(db, "B", &record) == ENOENT);
	CHECK(!item_is(db, "A"));
	put_list(db, "", 0, 9000);
	value = NULL;
	CHECK(ol_db_get(db, "k/cal/0000000000000000", &value, &length) == 0);
	CHECK(value != NULL && length == 7U && memcmp(value, "garbage", 7U) == 0);
	free(value);
	value = NULL;
	CHECK(ol_db_get(db, "k/cal/1111111111111111", &value, &length) == 0);
	CHECK(value != NULL && length == sizeof(newer) - 1U && memcmp(value, newer, length) == 0);
	free(value);

	/* A broken record of a listed calendar is written again. */
	record_key("A", key, sizeof(key));
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, key, "garbage", 7U) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	put_list(db, ONE_A "," ONE_B, 1, 10000);
	CHECK(record_read(db, "A", &record) == 0);
	CHECK(record.can_write == 1);
	ce_calendar_clear(&record);

	/* A calendar gone while a change waits stays, to be looked at only. */
	queue = NULL;
	CHECK(ol_queue_open(db, directory, 0U, &ops, NULL, &queue) == 0);
	item_put(db, "B");
	(void)ce_stream_of("B", stream);
	CHECK(ol_key(object, sizeof(object), stream, "e1") == 0);
	memset(&change, 0, sizeof(change));
	(void)snprintf(change.uuid, sizeof(change.uuid), "%s", "11111111-2222-4333-8444-555555555555");
	change.object = object;
	change.op = 2U;
	patch = mj_new(MJ_OBJECT);
	change.patch = patch;
	CHECK(queue != NULL && ol_queue_add(queue, &change, NULL) == 0);
	mj_free(patch);
	put_list(db, ONE_A, 1, 20000);
	put_list(db, ONE_A, 1, 20600);
	CHECK(record_read(db, "B", &record) == 0);
	CHECK(record.can_write == 0);
	ce_calendar_clear(&record);
	CHECK(item_is(db, "B"));
	serial = ol_db_serial(db);
	put_list(db, ONE_A, 1, 30000);
	CHECK(ol_db_serial(db) == serial);
	ol_queue_close(queue);
	ol_db_close(db);
}

/* The count lives in the table; a removal cut off half way ends the next time. */
static void
test_reopen_and_forgotten(void)
{
	char path[512];
	struct ol_db *db;
	struct ce_calendar record;
	struct ol_batch *batch;
	char stream[CE_STREAM_ROOM];
	char key[64];
	char *text;
	size_t length;

	printf("== test_reopen_and_forgotten\n");
	(void)snprintf(path, sizeof(path), "%s/reopen.db", work_path);
	db = table_open(path, OL_DB_WRITE);
	put_list(db, ONE_A "," ONE_B, 0, 1000);
	put_list(db, ONE_A, 0, 1000);
	put_list(db, ONE_A, 0, 1060);
	ol_db_close(db);
	db = table_open(path, OL_DB_WRITE);
	CHECK(record_read(db, "B", &record) == 0);
	CHECK(record.absent == 2U && record.absent_since == 1000);
	ce_calendar_clear(&record);
	put_list(db, ONE_A, 0, 1600);
	CHECK(record_read(db, "B", &record) == ENOENT);

	/* The events forgotten and the record left: the next list removes it. */
	put_list(db, ONE_A "," ONE_B, 0, 2000);
	item_put(db, "B");
	put_list(db, ONE_A, 0, 2000);
	(void)ce_stream_of("B", stream);
	CHECK(ol_sync_forget(db, stream) == 0);
	put_list(db, ONE_A, 0, 2600);
	CHECK(record_read(db, "B", &record) == ENOENT);

	/* What the user's side keeps of a calendar stays through a list. */
	CHECK(record_read(db, "A", &record) == 0);
	record.mode = CE_MODE_POLL;
	record.selected = 0;
	(void)snprintf(record.from, sizeof(record.from), "20260101");
	(void)snprintf(record.to, sizeof(record.to), "20281231");
	(void)snprintf(record.month, sizeof(record.month), "202701");
	text = NULL;
	CHECK(ce_calendar_write(&record, &text, &length) == 0);
	ce_calendar_clear(&record);
	record_key("A", key, sizeof(key));
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, key, text, length) == 0);
	CHECK(ol_db_commit(db, batch) == 0);
	ol_batch_free(batch);
	free(text);
	put_list(db, "{\"id\":\"A\",\"name\":\"Renamed\",\"isDefaultCalendar\":true}", 0, 3000);
	CHECK(record_read(db, "A", &record) == 0);
	CHECK(record.name != NULL && strcmp(record.name, "Renamed") == 0);
	CHECK(record.mode == CE_MODE_POLL && record.selected == 0);
	CHECK(strcmp(record.from, "20260101") == 0 && strcmp(record.to, "20281231") == 0 && strcmp(record.month, "202701") == 0);
	ce_calendar_clear(&record);
	ol_db_close(db);
}

static pid_t
start_accountd(
	const char *home,
	const char *lines)
{
	char socket_path[512];
	char file_path[512];
	struct stat status;
	pid_t pid;
	int tries;

	(void)snprintf(socket_path, sizeof(socket_path), "%s/acct.sock", home);
	(void)snprintf(file_path, sizeof(file_path), "%s/accounts.txt", home);
	write_text(file_path, lines);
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

static pid_t
start_daemon(
	const char *home)
{
	char socket_path[512];
	char base[128];
	char host[64];
	pid_t pid;

	(void)snprintf(socket_path, sizeof(socket_path), "%s/acct.sock", home);
	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", server_port);
	(void)snprintf(host, sizeof(host), "127.0.0.1:%u", server_port);
	pid = fork();
	if (pid == 0) {
		(void)setenv("HOME", home, 1);
		(void)setenv("KL_ACCOUNTD_SOCKET", socket_path, 1);
		(void)setenv("CALENDARSYNC_BASE", base, 1);
		(void)setenv("CALENDARSYNC_HOST", host, 1);
		(void)setenv("CALENDARSYNC_CA", ca_path, 1);
		if (google_base[0] != '\0')
			(void)setenv("CALENDARSYNC_GOOGLE_BASE", google_base, 1);
		else
			(void)unsetenv("CALENDARSYNC_GOOGLE_BASE");
		if (caldav_base[0] != '\0')
			(void)setenv("CALENDARSYNC_CALDAV_BASE", caldav_base, 1);
		else
			(void)unsetenv("CALENDARSYNC_CALDAV_BASE");
		(void)unsetenv("WAYLAND_DISPLAY");
		execl(daemon_path, daemon_path, (char *)NULL);
		_exit(127);
	}
	return pid;
}

/* Ends a process and gives its exit status; -1 when it had to be killed. */
static int
stop_process(
	pid_t pid)
{
	int64_t start;
	int status;

	if (pid <= 0)
		return -1;
	start = clock_ms();
	(void)kill(pid, SIGTERM);
	while (waitpid(pid, &status, WNOHANG) != pid) {
		if (clock_ms() - start > 3000) {
			(void)kill(pid, SIGKILL);
			(void)waitpid(pid, &status, 0);
			return -1;
		}
		sleep_ms(10);
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void
watch_notify(
	void *context)
{
	(void)context;
}

/* Waits until an account shows, when given, a phase and a reason. */
static int
wait_account(
	struct ol_watch *watch,
	const char *id,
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
				if (strcmp(status.accounts[at].id, id) == 0 &&
				    (phase == NULL || strcmp(status.accounts[at].phase, phase) == 0) &&
				    (error == NULL || strcmp(status.accounts[at].error, error) == 0))
					return 1;
			}
		}
		if (clock_ms() - start > timeout_ms)
			return 0;
		sleep_ms(20);
	}
}

/* Gives the fake service its calendars and clears its plan. */
static void
load_calendars(
	const char *calendars,
	int page_size)
{
	size_t room;
	char *body;

	room = strlen(calendars) + 256U;
	body = malloc(room);
	(void)snprintf(body, room, "{\"op\":\"load\",\"data\":{\"page_size\":%d,\"calendars\":[%s]}}", page_size, calendars);
	CHECK(ctrl_post("/change", body) == 0);
	free(body);
	CHECK(ctrl_post("/reset", "{}") == 0);
	CHECK(ctrl_post("/plan", "{\"rules\":[]}") == 0);
	CHECK(ctrl_post("/tokens", "{\"require_auth\":true,\"reject\":[]}") == 0);
}

static void
table_path(
	const char *home,
	const char *id,
	char *path,
	size_t room)
{
	(void)snprintf(path, room, "%s/.local/share/keiland/calendar/%s/data.db", home, id);
}

/* Starts a watch on the daemon of one home. */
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

/* The two calendars reach the table, and rounds after that change no record or event. */
static void
test_daemon_list(void)
{
	char home[256];
	char path[512];
	struct ol_db *db;
	struct ce_calendar *calendars;
	struct ol_watch *watch;
	size_t count;
	pid_t accountd;
	pid_t daemon;
	char *before;
	char *after;
	int round;

	printf("== test_daemon_list\n");
	(void)snprintf(home, sizeof(home), "%s/1", work_path);
	make_directory(home);
	load_calendars(TWO_CALENDARS, 100);
	accountd = start_accountd(home, LINE_A);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_A, "idle", "", 10000));

	table_path(home, ID_A, path, sizeof(path));
	db = table_open(path, 0U);
	calendars = NULL;
	count = 0U;
	CHECK(cs_calendars_read(db, &calendars, &count) == 0);
	CHECK(count == 2U);
	if (count == 2U) {
		CHECK(strcmp(calendars[0].name, "Calendar") == 0);
		CHECK(calendars[0].first == 1 && calendars[0].order == 0);
		CHECK(calendars[0].has_color == 1 && calendars[0].color == 0x112233U);
		CHECK(calendars[0].can_write == 1);
		CHECK(strcmp(calendars[1].name, "Holidays") == 0);
		CHECK(calendars[1].first == 0 && calendars[1].order == 1);
		CHECK(calendars[1].color == 0x4CAF6AU && calendars[1].can_write == 0);
	}
	cs_calendars_free(calendars, count);
	ol_db_close(db);
	before = table_dump(path, "m/");
	for (round = 0; round < 5; round++) {
		CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
		sleep_ms(200);
		CHECK(wait_account(watch, ID_A, "idle", "", 5000));
	}
	after = table_dump(path, "m/");
	CHECK(strcmp(before, after) == 0);
	free(before);
	free(after);
	CHECK(stop_process(daemon) == 76);

	/* Listed again after a restart, the same list changes no record or event. */
	before = table_dump(path, "m/");
	daemon = start_daemon(home);
	CHECK(wait_account(watch, ID_A, "idle", "", 10000));
	sleep_ms(300);
	after = table_dump(path, "m/");
	CHECK(strcmp(before, after) == 0);
	free(before);
	free(after);
	ol_watch_close(watch);
	CHECK(stop_process(daemon) == 76);
	(void)stop_process(accountd);
}

/* A list of 150 comes in pages; a page that fails leaves the table as it was. */
static void
test_daemon_pages(void)
{
	static const char *const failing[] = {
		"{\"rules\":[{\"path\":\"/me/calendars\",\"from\":3,\"count\":null,\"do\":{\"status\":500,\"reason\":\"generalException\"}}]}",
		"{\"rules\":[{\"path\":\"/me/calendars\",\"from\":2,\"count\":null,\"do\":{\"next_link\":\"https://wrong.example/v1.0/me/calendars\"}}]}",
		"{\"rules\":[{\"path\":\"/me/calendars\",\"from\":1,\"count\":null,\"do\":{\"bad_json\":true}}]}"
	};
	char home[256];
	char path[512];
	char *calendars;
	char *before;
	char *after;
	struct ol_db *db;
	struct ce_calendar *list;
	struct ol_watch *watch;
	size_t count;
	size_t used;
	size_t at;
	pid_t accountd;
	pid_t daemon;

	printf("== test_daemon_pages\n");
	(void)snprintf(home, sizeof(home), "%s/2", work_path);
	make_directory(home);
	calendars = malloc(64U * 1024U);
	used = 0U;
	for (at = 0; at < 150U; at++) {
		used += (size_t)snprintf(calendars + used, 64U * 1024U - used, "%s{\"id\":\"AAMk%zu\",\"name\":\"N%zu\",\"changeKey\":\"k\"}",
					 at == 0U ? "" : ",", at, at);
	}
	load_calendars(calendars, 40);
	accountd = start_accountd(home, LINE_A);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_A, "idle", "", 20000));
	table_path(home, ID_A, path, sizeof(path));
	db = table_open(path, 0U);
	list = NULL;
	count = 0U;
	CHECK(cs_calendars_read(db, &list, &count) == 0);
	CHECK(count == 150U);
	cs_calendars_free(list, count);
	ol_db_close(db);
	CHECK(stop_process(daemon) == 76);
	before = table_dump(path, NULL);

	/* A list that would change the table, failing at one page or another. */
	load_calendars("{\"id\":\"AAMk0\",\"name\":\"Team plans\",\"changeKey\":\"z\"}," TWO_CALENDARS, 1);
	for (at = 0; at < sizeof(failing) / sizeof(failing[0]); at++) {
		CHECK(ctrl_post("/reset", "{}") == 0);
		CHECK(ctrl_post("/plan", failing[at]) == 0);
		daemon = start_daemon(home);
		CHECK(wait_account(watch, ID_A, "waiting", "service", 20000));
		CHECK(stop_process(daemon) == 76);
		after = table_dump(path, NULL);
		CHECK(strcmp(before, after) == 0);
		free(after);
	}
	free(before);
	free(calendars);
	ol_watch_close(watch);
	(void)stop_process(accountd);
}

/* An account to sign in again, a rejected token, a service not served and no mailbox. */
static void
test_daemon_accounts(void)
{
	char home[256];
	struct ol_watch *watch;
	pid_t accountd;
	pid_t daemon;

	printf("== test_daemon_accounts\n");
	(void)snprintf(home, sizeof(home), "%s/3", work_path);
	make_directory(home);
	load_calendars(TWO_CALENDARS, 100);
	accountd = start_accountd(home, LINE_A LINE_B_OUT LINE_C);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_B, "sign_in", NULL, 20000));
	CHECK(wait_account(watch, ID_A, "idle", "", 20000));
	CHECK(wait_account(watch, ID_C, "broken", NULL, 20000));
	ol_watch_close(watch);
	CHECK(stop_process(daemon) == 76);
	(void)stop_process(accountd);

	/* A token the service keeps refusing, while the account daemon gives new ones. */
	(void)snprintf(home, sizeof(home), "%s/6", work_path);
	make_directory(home);
	load_calendars(TWO_CALENDARS, 100);
	CHECK(ctrl_post("/tokens", "{\"require_auth\":true,\"reject\":[\"token-b\",\"token-b1\",\"token-b2\",\"token-b3\"]}") == 0);
	accountd = start_accountd(home, LINE_A LINE_B);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_B, NULL, "service", 20000));
	CHECK(wait_account(watch, ID_A, "idle", "", 20000));
	ol_watch_close(watch);
	CHECK(stop_process(daemon) == 76);
	(void)stop_process(accountd);

	(void)snprintf(home, sizeof(home), "%s/4", work_path);
	make_directory(home);
	load_calendars(TWO_CALENDARS, 100);
	CHECK(ctrl_post("/plan", "{\"rules\":[{\"path\":\"/me/calendars\",\"from\":1,\"count\":null,\"do\":{\"status\":404,\"reason\":\"ErrorItemNotFound\"}}]}") == 0);
	accountd = start_accountd(home, LINE_A);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_A, "denied", "denied", 20000));
	ol_watch_close(watch);
	CHECK(stop_process(daemon) == 76);
	(void)stop_process(accountd);
}

/* A change put in the directory stays blocked and nothing is written to the service. */
static void
test_daemon_change(void)
{
	char home[256];
	char directory[512];
	char object[OL_DB_KEY_MAX + 1U];
	char stream[CE_STREAM_ROOM];
	char uuid[37];
	char stats[65536];
	struct ol_watch *watch;
	struct ol_status status;
	struct ol_change change;
	struct mj_value *patch;
	int64_t start;
	pid_t accountd;
	pid_t daemon;
	int blocked;

	printf("== test_daemon_change\n");
	(void)snprintf(home, sizeof(home), "%s/5", work_path);
	make_directory(home);
	load_calendars(TWO_CALENDARS, 100);
	accountd = start_accountd(home, LINE_A);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_A, "idle", "", 20000));

	(void)snprintf(directory, sizeof(directory), "%s/.local/share/keiland/calendar/%s", home, ID_A);
	(void)ce_stream_of("AAMkMain", stream);
	CHECK(ol_key(object, sizeof(object), stream, "new-1") == 0);
	memset(&change, 0, sizeof(change));
	change.op = 1U;
	change.object = object;
	patch = mj_new(MJ_OBJECT);
	change.patch = patch;
	CHECK(ol_incoming_put(directory, &change, -1, uuid) == 0);
	mj_free(patch);
	CHECK(ol_watch_send(watch, 0U, OL_OP_TAKE, "{\"account\":\"" ID_A "\"}", NULL) == 0);
	start = clock_ms();
	blocked = 0;
	while (blocked == 0 && clock_ms() - start < 10000) {
		(void)ol_watch_get(watch, 0U, &status);
		if (status.running != 0 && status.count == 1U && status.accounts[0].blocked == 1U)
			blocked = 1;
		sleep_ms(20);
	}
	CHECK(blocked == 1);
	CHECK(ctrl_get("/stats", stats, sizeof(stats)) == 0);
	CHECK(strstr(stats, "\"POST ") == NULL && strstr(stats, "\"PATCH ") == NULL);
	CHECK(strstr(stats, "\"PUT ") == NULL && strstr(stats, "\"DELETE ") == NULL);

	start = clock_ms();
	CHECK(stop_process(daemon) == 76);
	CHECK(clock_ms() - start <= 3000);
	ol_watch_close(watch);
	(void)stop_process(accountd);
}

/* Sends one request to the control port of the fake Google Calendar. */
static int
google_post(
	const char *path,
	const char *body)
{
	unsigned port;
	int result;

	port = control_port;
	control_port = google_control;
	result = ctrl_post(path, body);
	control_port = port;
	return result;
}

/* How many items a calendar's stream holds in a table. */
static size_t
google_items(
	const char *path,
	const char *calendar_id)
{
	char stream[CE_STREAM_ROOM];
	char prefix[OL_DB_KEY_MAX + 1U];
	struct ol_db *db;
	size_t count;

	(void)ce_stream_of(calendar_id, stream);
	(void)snprintf(prefix, sizeof(prefix), "i/%s/", stream);
	db = table_open(path, 0U);
	count = ol_db_count(db, prefix);
	ol_db_close(db);
	return count;
}

/* Waits until an event of a calendar has a title in the table. */
static int
google_title_wait(
	const char *path,
	const char *calendar_id,
	const char *id,
	const char *title)
{
	char stream[CE_STREAM_ROOM];
	char key[OL_DB_KEY_MAX + 1U];
	struct ce_item *item;
	struct ol_db *db;
	void *value;
	size_t length;
	int64_t start;
	int gone;
	int found;

	(void)ce_stream_of(calendar_id, stream);
	CHECK(ol_key(key, sizeof(key), stream, id) == 0);
	start = clock_ms();
	found = 0;
	while (found == 0 && clock_ms() - start < 10000) {
		db = table_open(path, 0U);
		value = NULL;
		gone = 0;
		if (ol_item_get(db, key, &value, &length, &gone) == 0) {
			item = NULL;
			if (ce_item_read(value, length, &item) == 0 && item->event->title != NULL &&
			    strcmp(item->event->title, title) == 0)
				found = 1;
			ce_item_free(item);
			free(value);
		}
		ol_db_close(db);
		if (found == 0)
			sleep_ms(50);
	}
	return found;
}

/* A Google account's calendars and events reach the table, and a change at the service follows. */
static void
test_daemon_google(void)
{
	char home[256];
	char path[512];
	struct ol_db *db;
	struct ce_calendar *calendars;
	struct ol_watch *watch;
	size_t count;
	pid_t accountd;
	pid_t daemon;

	printf("== test_daemon_google\n");
	(void)snprintf(home, sizeof(home), "%s/7", work_path);
	make_directory(home);
	CHECK(google_post("/change",
			  "{\"op\":\"load\",\"data\":{\"calendars\":["
			  "{\"id\":\"mine\",\"summary\":\"Mine\",\"primary\":true,\"accessRole\":\"owner\",\"selected\":true},"
			  "{\"id\":\"ro#1\",\"summary\":\"Read\",\"accessRole\":\"reader\",\"selected\":true}],"
			  "\"events\":{\"mine\":[{\"id\":\"g1\",\"status\":\"confirmed\",\"summary\":\"One\","
			  "\"start\":{\"date\":\"2027-02-01\"},\"end\":{\"date\":\"2027-02-02\"}}],"
			  "\"ro#1\":[{\"id\":\"g2\",\"status\":\"confirmed\",\"summary\":\"Two\","
			  "\"start\":{\"date\":\"2027-02-03\"},\"end\":{\"date\":\"2027-02-04\"}}]}}}") == 0);
	CHECK(google_post("/tokens", "{\"require_auth\":true,\"reject\":[]}") == 0);
	(void)snprintf(google_base, sizeof(google_base), "https://127.0.0.1:%u/calendar/v3", google_port);
	accountd = start_accountd(home, LINE_D);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_D, "idle", "", 20000));
	table_path(home, ID_D, path, sizeof(path));
	CHECK(google_title_wait(path, "mine", "g1", "One"));
	CHECK(google_title_wait(path, "ro#1", "g2", "Two"));
	CHECK(google_items(path, "mine") == 1U);
	db = table_open(path, 0U);
	calendars = NULL;
	count = 0U;
	CHECK(cs_calendars_read(db, &calendars, &count) == 0);
	CHECK(count == 2U);

	/* The account owns the first and only reads the second. */
	if (count == 2U)
		CHECK(calendars[0].can_write == 1 && calendars[1].can_write == 0);
	cs_calendars_free(calendars, count);
	ol_db_close(db);

	/* A change at the service comes with the next round. */
	CHECK(google_post("/change",
			  "{\"op\":\"event_put\",\"calendar\":\"mine\",\"event\":{\"id\":\"g3\",\"status\":\"confirmed\","
			  "\"summary\":\"Three\",\"start\":{\"date\":\"2027-02-05\"},\"end\":{\"date\":\"2027-02-06\"}}}") == 0);
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	CHECK(google_title_wait(path, "mine", "g3", "Three"));
	ol_watch_close(watch);
	CHECK(stop_process(daemon) == 76);
	(void)stop_process(accountd);
	google_base[0] = '\0';
}

/* Sends one request to the control port of the fake CalDAV service. */
static int
caldav_post(
	const char *path,
	const char *body)
{
	unsigned port;
	int result;

	port = control_port;
	control_port = caldav_control;
	result = ctrl_post(path, body);
	control_port = port;
	return result;
}

/*
 * An Apple account's calendars and events reach the table, a change at the
 * service comes with the next round, and nothing of them can be written.
 */
static void
test_daemon_caldav(void)
{
	static const char first[] =
		"BEGIN:VCALENDAR\\r\\nVERSION:2.0\\r\\nBEGIN:VEVENT\\r\\nUID:a@fake\\r\\n"
		"DTSTART:20270201T090000Z\\r\\nDTEND:20270201T100000Z\\r\\nSUMMARY:Orchard walk\\r\\n"
		"END:VEVENT\\r\\nEND:VCALENDAR\\r\\n";
	static const char second[] =
		"BEGIN:VCALENDAR\\r\\nVERSION:2.0\\r\\nBEGIN:VEVENT\\r\\nUID:b@fake\\r\\n"
		"DTSTART:20270203T090000Z\\r\\nDTEND:20270203T100000Z\\r\\nSUMMARY:Orchard work\\r\\n"
		"END:VEVENT\\r\\nEND:VCALENDAR\\r\\n";
	char home[256];
	char path[512];
	char body[2048];
	struct ol_db *db;
	struct ce_calendar *calendars;
	struct ol_watch *watch;
	size_t count;
	size_t at;
	pid_t accountd;
	pid_t daemon;

	printf("== test_daemon_caldav\n");
	(void)snprintf(home, sizeof(home), "%s/8", work_path);
	make_directory(home);
	(void)snprintf(body, sizeof(body),
		       "{\"op\":\"load\",\"data\":{\"user\":\"fifth@example.com\",\"password\":\"apple-pass\",\"calendars\":["
		       "{\"path\":\"work\",\"name\":\"Orchard\",\"components\":[\"VEVENT\"],"
		       "\"privileges\":[\"read\",\"write\"],\"ctag\":\"one\"}],"
		       "\"objects\":{\"work\":{\"a.ics\":\"%s\"}}}}", first);
	CHECK(caldav_post("/change", body) == 0);
	CHECK(caldav_post("/tokens", "{\"require_auth\":true,\"reject\":[]}") == 0);
	(void)snprintf(caldav_base, sizeof(caldav_base), "https://127.0.0.1:%u/", caldav_port);
	accountd = start_accountd(home, LINE_E);
	daemon = start_daemon(home);
	watch = watch_open(home);
	CHECK(wait_account(watch, ID_E, "idle", "", 20000));
	table_path(home, ID_E, path, sizeof(path));
	CHECK(google_title_wait(path, "/123/calendars/work/", "a.ics", "Orchard walk"));
	db = table_open(path, 0U);
	calendars = NULL;
	count = 0U;
	CHECK(cs_calendars_read(db, &calendars, &count) == 0);
	CHECK(count == 1U);
	for (at = 0; at < count; at++)
		CHECK(calendars[at].can_write == 0);
	cs_calendars_free(calendars, count);
	ol_db_close(db);

	/* A change at the service comes with the next round. */
	(void)snprintf(body, sizeof(body),
		       "{\"op\":\"object_put\",\"calendar\":\"work\",\"name\":\"b.ics\",\"text\":\"%s\"}", second);
	CHECK(caldav_post("/change", body) == 0);
	CHECK(ol_watch_send(watch, 0U, OL_OP_SYNC, "{}", NULL) == 0);
	CHECK(google_title_wait(path, "/123/calendars/work/", "b.ics", "Orchard work"));
	CHECK(google_items(path, "/123/calendars/work/") == 2U);
	ol_watch_close(watch);
	CHECK(stop_process(daemon) == 76);
	(void)stop_process(accountd);
	caldav_base[0] = '\0';
}
