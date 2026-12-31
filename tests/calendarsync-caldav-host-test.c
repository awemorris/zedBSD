/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of calendarsync and an Apple account: the way to the calendar home
 * and the list of its calendars (calendarsync/caldav.c), against a fake CalDAV
 * service (tests/online-fake/caldav.py) and a fake account daemon.
 *
 * The test is the worker of one account: it gives the code the session, the
 * table and the connection the daemon would, reads the list the way a round
 * does and looks at what is found, what the table holds and what the service
 * was asked.  A second copy of the fake is a server the credential may not go
 * to.
 */

#include "userland/desktop/calendarsync/caldav.h"
#include "userland/desktop/calendarsync/caldav-internal.h"

#include "userland/desktop/calendar/core/record.h"
#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/daemon.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"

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
#define ID_PART		"66666666666666666666666666666666"
#define ID_OUT		"77777777777777777777777777777777"
#define LINES		\
	ID_A "\t4\t2\t0\tme@example.com\tMe\tapple-pass\t3600\n" \
	ID_PART "\t4\t2\t0\tme\tMe\tapple-pass\t3600\n" \
	ID_OUT "\t4\t2\t2\tme@example.com\tMe\tapple-pass\t3600\n"

/* The day the list is told it is. */
#define NOW_JAN		1799539200LL

#define CHECK(cond)	do_check((cond) != 0, __LINE__, #cond)

#define EVENTS_ONLY	"\"components\":[\"VEVENT\"]"
#define FULL		"\"privileges\":[\"read\",\"write\"]"
#define LOOK		"\"privileges\":[\"read\"]"

#define WORK \
	"{\"path\":\"work\",\"name\":\"Workdays\",\"color\":\"#FF0000FF\",\"order\":2," EVENTS_ONLY "," FULL "}"
#define HOME \
	"{\"path\":\"house\",\"name\":\"Homework\",\"color\":\"#00ff80\",\"order\":1," EVENTS_ONLY "," LOOK "}"

/* One account's worker, as the daemon would give it to the code. */
struct ol_worker {
	struct ol_db *db;
	struct ol_session *session;
	struct ol_http *http;
	struct ol_cancel *cancel;
	struct ol_account account;
	char home[512];
};

static int failures;
static const char *accountd_path;
static const char *socket_directory;
static const char *ca_path;
static const char *work_path;
static unsigned server_port;
static unsigned control_port;
static unsigned outside_port;
static unsigned outside_control;
static struct ol_accounts *accounts;
static struct ol_service service;
static const char *service_hosts[2];
static char service_base[128];
static char service_host[64];
static char service_shard[64];
static pid_t accountd_pid;

static void do_check(int cond, int line, const char *text);
static void sleep_ms(int ms);
static int ctrl_request(unsigned port, const char *method, const char *path, const char *body, char *out, size_t room);
static void ctrl_post(const char *path, const char *body);
static void load(const char *calendars, const char *options);
static void change(const char *format, ...);
static void plan(const char *rules);
static unsigned requests(unsigned port);
static void start_accountd(void);
static void stop_accountd(void);
static void worker_open(struct ol_worker *worker, const char *name, const char *id);
static void worker_session(struct ol_worker *worker, const char *id);
static void worker_close(struct ol_worker *worker);
static unsigned list_read(struct ol_worker *worker, struct cs_found *found);
static unsigned list_kind(struct ol_worker *worker);
static char *table_dump(struct ol_worker *worker);
static int home_load(struct ol_worker *worker, struct cd_home *home, int64_t *at);
static void home_age(struct ol_worker *worker);
static const struct ce_calendar *found_by_name(const struct cs_found *found, const char *name);
static void test_parts(void);
static void test_list(void);
static void test_prefixes(void);
static void test_redirects(void);
static void test_sign_in(void);
static void test_kinds(void);
static void test_moved_home(void);
static void test_failures(void);
static void test_self(void);

int
main(
	int argc,
	char **argv)
{
	if (argc != 9) {
		fprintf(stderr, "usage: %s ACCT_FAKE SOCKDIR CA PORT CTRL PORT2 CTRL2 WORK\n", argv[0]);
		return 2;
	}
	accountd_path = argv[1];
	socket_directory = argv[2];
	ca_path = argv[3];
	server_port = (unsigned)atoi(argv[4]);
	control_port = (unsigned)atoi(argv[5]);
	outside_port = (unsigned)atoi(argv[6]);
	outside_control = (unsigned)atoi(argv[7]);
	work_path = argv[8];
	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	openlog("calendarsync-caldav-test", LOG_PERROR, LOG_USER);

	/* The fake service as the daemon's table of addresses would name it. */
	(void)snprintf(service_base, sizeof(service_base), "https://127.0.0.1:%u/", server_port);
	(void)snprintf(service_host, sizeof(service_host), "127.0.0.1:%u", server_port);
	(void)snprintf(service_shard, sizeof(service_shard), "localhost:%u", server_port);
	service_hosts[0] = service_host;
	service_hosts[1] = service_shard;
	service.service = KL_ONLINE_SERVICE_APPLE;
	service.base = service_base;
	service.hosts = service_hosts;
	service.host_count = 2U;
	service.ca_file = ca_path;
	service.name = OL_NAME_ADDRESS;

	start_accountd();

	test_parts();
	test_list();
	test_prefixes();
	test_redirects();
	test_sign_in();
	test_kinds();
	test_moved_home();
	test_self();
	test_failures();

	stop_accountd();
	closelog();

	if (failures != 0) {
		printf("calendarsync-caldav-test: FAIL (%d)\n", failures);
		return 1;
	}
	printf("calendarsync-caldav-test: PASS\n");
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

/* Gives the service its calendars; options are more members of its data. */
static void
load(
	const char *calendars,
	const char *options)
{
	size_t room;
	char *body;

	room = strlen(calendars) + strlen(options) + 256U;
	body = malloc(room);
	(void)snprintf(body, room,
		       "{\"op\":\"load\",\"data\":{\"user\":\"me@example.com\",\"password\":\"apple-pass\",\"calendars\":[%s]%s}}",
		       calendars, options);
	ctrl_post("/change", body);
	free(body);
	plan("");
	ctrl_post("/tokens", "{\"require_auth\":true,\"reject\":[]}");
}

/* Makes one change of the service. */
static void
change(
	const char *format,
	...)
{
	char body[2048];
	va_list arguments;

	va_start(arguments, format);
	(void)vsnprintf(body, sizeof(body), format, arguments);
	va_end(arguments);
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

/* The requests a fake server got since its counts were cleared. */
static unsigned
requests(
	unsigned port)
{
	static char data[1U << 20];
	struct mj_value *root;
	int64_t total;

	CHECK(ctrl_request(port, "GET", "/stats", "", data, sizeof(data)) == 0);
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

/* Makes a worker with a table of its own for one account. */
static void
worker_open(
	struct ol_worker *worker,
	const char *name,
	const char *id)
{
	char path[600];
	unsigned damaged;

	memset(worker, 0, sizeof(*worker));
	(void)snprintf(worker->account.id, sizeof(worker->account.id), "%s", id);
	worker->account.service = KL_ONLINE_SERVICE_APPLE;
	(void)snprintf(worker->account.address, sizeof(worker->account.address), "%s",
		       strcmp(id, ID_PART) == 0 ? "me" : "me@example.com");
	(void)snprintf(worker->home, sizeof(worker->home), "%s/%s", work_path, name);
	CHECK(mkdir(worker->home, 0700) == 0);
	(void)snprintf(path, sizeof(path), "%s/data.db", worker->home);
	damaged = 0U;
	CHECK(ol_db_open(path, OL_DB_WRITE, &worker->db, &damaged) == 0);
	CHECK(ol_cancel_new(&worker->cancel) == 0);
	CHECK(ol_http_open(ca_path, &worker->http) == 0);
	worker_session(worker, id);
}

/* A new session: the waits an earlier one kept are over. */
static void
worker_session(
	struct ol_worker *worker,
	const char *id)
{
	struct ol_session_options options;

	ol_session_close(worker->session);
	worker->session = NULL;
	memset(&options, 0, sizeof(options));
	options.accounts = accounts;
	options.id = id;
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
	ol_db_close(worker->db);
}

/* Reads the list into the table as a round does; found is the caller's. */
static unsigned
list_read(
	struct ol_worker *worker,
	struct cs_found *found)
{
	const struct cs_service *row;
	struct ol_outcome outcome;
	unsigned kind;

	row = cd_service();
	memset(found, 0, sizeof(*found));
	memset(&outcome, 0, sizeof(outcome));
	row->calendars(worker, service_base, found, &outcome);
	kind = outcome.kind;
	if (kind == OL_DONE)
		CHECK(cs_calendars_put(worker->db, found, row->writes, NOW_JAN) == 0);
	else
		CHECK(found->count == 0U);
	ol_outcome_clear(&outcome);
	return kind;
}

/* The list for its kind alone. */
static unsigned
list_kind(
	struct ol_worker *worker)
{
	struct cs_found found;
	unsigned kind;

	kind = list_read(worker, &found);
	cs_calendars_free(found.calendars, found.count);
	return kind;
}

/* Every key and value of the table's records, for comparing. */
static char *
table_dump(
	struct ol_worker *worker)
{
	char key[OL_DB_KEY_MAX + 1U];
	char after[OL_DB_KEY_MAX + 1U];
	const char *previous;
	char *text;
	void *value;
	size_t used;
	size_t room;
	size_t length;

	room = 4096U;
	used = 0U;
	text = calloc(1U, room);
	previous = NULL;
	for (;;) {
		if (ol_db_next(worker->db, "k/", previous, key, sizeof(key)) != 0)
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

static int
home_load(
	struct ol_worker *worker,
	struct cd_home *home,
	int64_t *at)
{
	return cd_home_read(worker->db, home, at);
}

/* Makes what was found look two days old. */
static void
home_age(
	struct ol_worker *worker)
{
	struct mj_value *root;
	struct ol_batch *batch;
	void *value;
	char *text;
	size_t length;

	value = NULL;
	CHECK(ol_db_get(worker->db, "k/home", &value, &length) == 0);
	root = NULL;
	CHECK(ol_json_parse(value, length, &root) == 0);
	free(value);
	CHECK(ol_json_set_integer(root, "at", (int64_t)time(NULL) - 2 * 86400) == 0);
	text = NULL;
	CHECK(ol_json_write(root, &text, &length) == 0);
	mj_free(root);
	batch = NULL;
	CHECK(ol_batch_new(&batch) == 0);
	CHECK(ol_batch_put(batch, "k/home", text, length) == 0);
	CHECK(ol_db_commit(worker->db, batch) == 0);
	ol_batch_free(batch);
	free(text);
}

static const struct ce_calendar *
found_by_name(
	const struct cs_found *found,
	const char *name)
{
	size_t at;

	for (at = 0; at < found->count; at++) {
		if (strcmp(found->calendars[at].name, name) == 0)
			return &found->calendars[at];
	}
	return NULL;
}

/* The reading of hrefs and status lines. */
static void
test_parts(void)
{
	static const struct {
		const char *base;
		const char *href;
		const char *expected;	/* NULL: refused */
	} cases[] = {
		{ "https://h.example:8/a/b", "c", "https://h.example:8/a/c" },
		{ "https://h.example/a/b/", "c/d", "https://h.example/a/b/c/d" },
		{ "https://h.example", "c", "https://h.example/c" },
		{ "https://h.example/a/b", "/x/%40%20", "https://h.example/x/%40%20" },
		{ "https://h.example/a", "https://o.example:443/p", "https://o.example:443/p" },
		{ "https://h.example/a", "//o.example/p", NULL },
		{ "https://h.example/a", "http://o.example/p", NULL },
		{ "https://h.example/a", "mailto:someone", NULL },
		{ "https://h.example/a", "https://user@o.example/p", NULL },
		{ "https://h.example/a", "https:///p", NULL },
		{ "https://h.example/a", "/a b", NULL },
		{ "https://h.example/a", "", NULL }
	};
	char *url;
	size_t at;
	int error;

	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		url = NULL;
		error = cd_resolve(cases[at].base, cases[at].href, &url);
		if (cases[at].expected == NULL) {
			CHECK(error == EINVAL);
			CHECK(url == NULL);
		} else {
			CHECK(error == 0);
			CHECK(url != NULL && strcmp(url, cases[at].expected) == 0);
		}
		free(url);
	}
	CHECK(cd_status("HTTP/1.1 207 Multi-Status") == 207);
	CHECK(cd_status(" HTTP/2 200") == 200);
	CHECK(cd_status("HTTP/1.1 2070 x") == 0);
	CHECK(cd_status("200 OK") == 0);
	CHECK(cd_status("") == 0);
}

/* The way through the account's own host to two calendars, and then one request a list. */
static void
test_list(void)
{
	struct ol_worker worker;
	struct cs_found found;
	struct ce_calendar *calendars;
	struct cd_home home;
	size_t count;
	int64_t at;
	char options[256];

	(void)snprintf(options, sizeof(options), ",\"shard\":\"localhost:%u\",\"scheduling\":true", server_port);
	load(WORK "," HOME, options);
	worker_open(&worker, "list", ID_A);

	CHECK(list_read(&worker, &found) == OL_DONE);
	CHECK(requests(control_port) == 4U);
	CHECK(found.count == 2U);
	if (found.count == 2U) {
		CHECK(strcmp(found.calendars[0].name, "Homework") == 0);
		CHECK(strcmp(found.calendars[0].id, "/123/calendars/house/") == 0);
		CHECK(found.calendars[0].first == 1);
		CHECK(found.calendars[0].has_color == 1 && found.calendars[0].color == 0x00ff80U);
		CHECK(found.calendars[0].can_write == 0);
		CHECK(found.calendars[0].order == 0);
		CHECK(found.calendars[0].mode == CE_MODE_DELTA);
		CHECK(found.calendars[0].selected == 1);
		CHECK(found.calendars[0].etag == NULL);
		CHECK(strcmp(found.calendars[1].name, "Workdays") == 0);
		CHECK(found.calendars[1].first == 0);
		CHECK(found.calendars[1].color == 0xff0000U);
		CHECK(found.calendars[1].can_write == 1);
		CHECK(found.calendars[1].order == 1);
	}
	cs_calendars_free(found.calendars, found.count);

	/* The table holds them; an Apple calendar is only looked at so far. */
	calendars = NULL;
	count = 0U;
	CHECK(cs_calendars_read(worker.db, &calendars, &count) == 0);
	CHECK(count == 2U);
	if (count == 2U) {
		CHECK(strcmp(calendars[0].name, "Homework") == 0);
		CHECK(calendars[1].can_write == 0);
	}
	cs_calendars_free(calendars, count);

	/* What was found is the account's own host. */
	CHECK(home_load(&worker, &home, &at) == 0);
	(void)snprintf(options, sizeof(options), "https://localhost:%u/123/calendars/", server_port);
	CHECK(home.url != NULL && strcmp(home.url, options) == 0);
	CHECK(home.scheduling == 1);
	cd_home_clear(&home);

	plan("");
	CHECK(list_kind(&worker) == OL_DONE);
	CHECK(requests(control_port) == 1U);

	/* A day later the way is walked again. */
	home_age(&worker);
	plan("");
	CHECK(list_kind(&worker) == OL_DONE);
	CHECK(requests(control_port) == 4U);
	worker_close(&worker);
}

/* Other prefixes, absolute hrefs and escaped paths give the same. */
static void
test_prefixes(void)
{
	struct ol_worker worker;
	struct cs_found found;

	load("{\"path\":\"a%40b%20c\",\"name\":\"Workdays\"," EVENTS_ONLY "}",
	     ",\"prefix\":\"x\",\"href\":\"absolute\"");
	worker_open(&worker, "prefixes", ID_A);
	CHECK(list_read(&worker, &found) == OL_DONE);
	CHECK(found.count == 1U);
	if (found.count == 1U)
		CHECK(strcmp(found.calendars[0].id, "/123/calendars/a%40b%20c/") == 0);
	cs_calendars_free(found.calendars, found.count);
	worker_close(&worker);
}

/* A few redirects are followed, more are not, and none leaves the allowed hosts. */
static void
test_redirects(void)
{
	struct ol_worker worker;
	char options[256];

	load(WORK, ",\"hops\":3");
	worker_open(&worker, "hops", ID_A);
	CHECK(list_kind(&worker) == OL_DONE);
	CHECK(requests(control_port) == 6U);
	worker_close(&worker);

	load(WORK, ",\"hops\":3,\"location\":\"relative\"");
	worker_open(&worker, "relative", ID_A);
	CHECK(list_kind(&worker) == OL_DONE);
	CHECK(requests(control_port) == 6U);
	worker_close(&worker);

	load(WORK, ",\"hops\":4");
	worker_open(&worker, "too-many", ID_A);
	CHECK(list_kind(&worker) == OL_BROKEN);
	CHECK(requests(control_port) == 4U);
	CHECK(ol_db_count(worker.db, "k/") == 0U);
	worker_close(&worker);

	/* The other server is not a host of the service: nothing is sent to it. */
	(void)snprintf(options, sizeof(options), ",\"shard\":\"127.0.0.1:%u\"", outside_port);
	load(WORK, options);
	worker_open(&worker, "outside", ID_A);
	CHECK(ctrl_request(outside_control, "POST", "/reset", "{}", NULL, 0U) == 0);
	CHECK(list_kind(&worker) == OL_BROKEN);
	CHECK(requests(control_port) == 1U);
	CHECK(requests(outside_control) == 0U);
	worker_close(&worker);
}

/* A name that is not the whole address is refused, and an account to sign in again asks nothing. */
static void
test_sign_in(void)
{
	struct ol_worker worker;

	load(WORK, "");
	worker_open(&worker, "part", ID_PART);
	CHECK(list_kind(&worker) == OL_SERVER);
	CHECK(requests(control_port) == 2U);
	CHECK(ol_db_count(worker.db, "k/") == 0U);
	worker_close(&worker);

	load(WORK, "");
	worker_open(&worker, "signed-out", ID_OUT);
	CHECK(list_kind(&worker) == OL_SIGN_IN);
	CHECK(requests(control_port) == 0U);
	worker_close(&worker);
}

/* Which collections are calendars, and what each says about itself. */
static void
test_kinds(void)
{
	static const char calendars[] =
		"{\"path\":\"inbox\",\"name\":\"Inbox\",\"kind\":\"inbox\"," EVENTS_ONLY "},"
		"{\"path\":\"tasks\",\"name\":\"Tasks\",\"components\":[\"VTODO\"]},"
		"{\"path\":\"feed\",\"name\":\"Feed\",\"subscribed\":true," FULL "," EVENTS_ONLY "},"
		"{\"path\":\"silent\",\"name\":\"Silent\"},"
		"{\"path\":\"content\",\"name\":\"Content\",\"privileges\":[\"write-content\"],\"order\":5},"
		"{\"path\":\"everything\",\"name\":\"Everything\",\"privileges\":[\"all\"],\"order\":3},"
		"{\"path\":\"old\",\"name\":\"Old\",\"sync\":false,\"ctag\":\"c-1\",\"color\":\"red\"},"
		"{\"path\":\"plain\",\"name\":\"\",\"sync\":false}";
	struct ol_worker worker;
	struct cs_found found;
	const struct ce_calendar *calendar;

	load(calendars, "");
	worker_open(&worker, "kinds", ID_A);
	CHECK(list_read(&worker, &found) == OL_DONE);
	CHECK(found.count == 6U);
	CHECK(found_by_name(&found, "Inbox") == NULL);
	CHECK(found_by_name(&found, "Tasks") == NULL);

	/* Numbered ones first, the others in the order they came. */
	if (found.count == 6U) {
		CHECK(strcmp(found.calendars[0].name, "Everything") == 0);
		CHECK(strcmp(found.calendars[1].name, "Content") == 0);
		CHECK(strcmp(found.calendars[2].name, "Feed") == 0);
		CHECK(strcmp(found.calendars[3].name, "Silent") == 0);
		CHECK(strcmp(found.calendars[4].name, "Old") == 0);
		CHECK(strcmp(found.calendars[5].name, "Calendar") == 0);
	}
	calendar = found_by_name(&found, "Feed");
	CHECK(calendar != NULL && calendar->can_write == 0);
	calendar = found_by_name(&found, "Silent");
	CHECK(calendar != NULL && calendar->can_write == 1 && calendar->has_color == 0);
	calendar = found_by_name(&found, "Content");
	CHECK(calendar != NULL && calendar->can_write == 1);
	calendar = found_by_name(&found, "Everything");
	CHECK(calendar != NULL && calendar->can_write == 1);
	calendar = found_by_name(&found, "Old");
	CHECK(calendar != NULL && calendar->etag != NULL && strcmp(calendar->etag, "c-1") == 0);
	CHECK(calendar != NULL && calendar->has_color == 0);
	calendar = found_by_name(&found, "Calendar");
	CHECK(calendar != NULL && calendar->etag != NULL && strcmp(calendar->etag, "-") == 0);
	cs_calendars_free(found.calendars, found.count);
	worker_close(&worker);

	/* An account that does not use calendars there has none. */
	load("", "");
	worker_open(&worker, "none", ID_A);
	CHECK(list_read(&worker, &found) == OL_DONE);
	CHECK(found.count == 0U);
	cs_calendars_free(found.calendars, found.count);
	worker_close(&worker);
}

/* A home that moved is found once more; one that is never there is broken. */
static void
test_moved_home(void)
{
	struct ol_worker worker;
	struct cd_home home;
	char *before;
	char *after;
	int64_t at;

	load(WORK, "");
	worker_open(&worker, "moved", ID_A);
	CHECK(list_kind(&worker) == OL_DONE);

	change("{\"op\":\"home_move\",\"home\":\"/456/calendars/\"}");
	plan("");
	CHECK(list_kind(&worker) == OL_DONE);
	CHECK(requests(control_port) == 4U);
	CHECK(home_load(&worker, &home, &at) == 0);
	CHECK(home.url != NULL && strstr(home.url, "/456/calendars/") != NULL);
	cd_home_clear(&home);

	load(WORK, ",\"home\":\"/456/calendars/\",\"home_missing\":true");
	before = table_dump(&worker);
	CHECK(list_kind(&worker) == OL_BROKEN);
	CHECK(requests(control_port) == 4U);
	after = table_dump(&worker);
	CHECK(strcmp(before, after) == 0);
	free(before);
	free(after);
	worker_close(&worker);
}

/* The user's addresses, and whether the service sends the invitations, as every list says. */
static void
test_self(void)
{
	static const char addresses[] =
		",\"scheduling\":true,\"addresses\":[\"mailto:alias@example.com\",\"mailto:ME@example.com\","
		"\"/123/principal/\",\"mailto:second@example.com\"]";
	struct ol_worker worker;
	struct cd_home home;
	int64_t at;

	load(WORK, addresses);
	worker_open(&worker, "self", ID_A);
	CHECK(list_kind(&worker) == OL_DONE);
	CHECK(home_load(&worker, &home, &at) == 0);
	CHECK(home.scheduling == 1);
	CHECK(home.mail_count == 3U);
	if (home.mail_count == 3U) {
		CHECK(strcmp(home.mails[0], "me@example.com") == 0);
		CHECK(strcmp(home.mails[1], "alias@example.com") == 0);
		CHECK(strcmp(home.mails[2], "second@example.com") == 0);
	}
	cd_home_clear(&home);

	load(WORK, "");
	plan("");
	CHECK(list_kind(&worker) == OL_DONE);
	CHECK(requests(control_port) == 1U);
	CHECK(home_load(&worker, &home, &at) == 0);
	CHECK(home.scheduling == 0);
	cd_home_clear(&home);
	worker_close(&worker);
}

/* A way or a list that fails leaves the table as it was. */
static void
test_failures(void)
{
	static const struct {
		const char *rules;
		const char *options;
		unsigned kind;
	} cases[] = {
		{ "", ",\"principal\":false", OL_BROKEN },
		{ "{\"when\":{\"path\":\"^/123/principal/$\"},\"do\":{\"broken_xml\":true}}", "", OL_BROKEN },
		{ "{\"when\":{\"path\":\"^/123/calendars/$\",\"count\":null},\"do\":{\"broken_xml\":true}}", "", OL_BROKEN },
		{ "{\"when\":{\"path\":\"^/123/principal/$\",\"count\":null},\"do\":{\"status\":404,\"error_shape\":\"xml\"}}", "", OL_BROKEN },
		{ "{\"when\":{\"path\":\"^/$\",\"count\":null},\"do\":{\"status\":503,\"error_shape\":\"xml\"}}", "", OL_WAIT },
		{ "{\"when\":{\"path\":\"^/123/calendars/$\",\"count\":null},\"do\":{\"status\":207,\"cut_body\":true}}", "", OL_BROKEN }
	};
	struct ol_worker worker;
	char *before;
	char *after;
	unsigned kind;
	size_t at;

	load(WORK, "");
	worker_open(&worker, "failures", ID_A);
	CHECK(list_kind(&worker) == OL_DONE);
	home_age(&worker);
	before = table_dump(&worker);
	for (at = 0; at < sizeof(cases) / sizeof(cases[0]); at++) {
		load("{\"path\":\"work\",\"name\":\"Homework\"," EVENTS_ONLY "}", cases[at].options);
		plan(cases[at].rules);
		worker_session(&worker, ID_A);
		kind = list_kind(&worker);
		if (kind != cases[at].kind)
			printf("failure case %zu: kind %u, not %u\n", at, kind, cases[at].kind);
		CHECK(kind == cases[at].kind);
		after = table_dump(&worker);
		CHECK(strcmp(before, after) == 0);
		free(after);
	}
	free(before);
	worker_close(&worker);
}
