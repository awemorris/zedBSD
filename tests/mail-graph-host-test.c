/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of Mail's Microsoft Graph adapter (mailsync/graph.c) with
 * libonline, accountd-fake and tests/online-fake/{server.py,graph_mail.py}.
 * The folders of a made mailbox are copied into an account's table, and the
 * table is compared with what the service holds.
 *
 * A failed check prints the line alone: no id, name or URL goes to the output.
 */

#include "userland/desktop/libonline/accounts.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/http.h"
#include "userland/desktop/libonline/json.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"
#include "userland/desktop/mailsync/graph.h"
#include "userland/desktop/mailsync/mailbox.h"
#include "userland/desktop/mailsync/remote.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

#define CHECK(condition) do { \
	if (!(condition)) { \
		fprintf(stderr, "check failed at %s:%d\n", __FILE__, __LINE__); \
		exit(1); \
	} \
} while (0)

#define ACCOUNT_ID	"11111111111111111111111111111111"
#define TOKEN		"MG_TOK_SECRET_SENTINEL_37"

/* The four folders of the example and the service's outbox. */
#define EXAMPLE_FOLDERS \
	"{\"id\":\"F-IN\",\"name\":\"Inbox\",\"well_known\":\"inbox\",\"parent\":null,\"unread\":3}," \
	"{\"id\":\"F-SE\",\"name\":\"Sent Items\",\"well_known\":\"sentitems\",\"parent\":null,\"unread\":0}," \
	"{\"id\":\"F-PR\",\"name\":\"Projects\",\"well_known\":null,\"parent\":null,\"unread\":0}," \
	"{\"id\":\"F-27\",\"name\":\"2027\",\"well_known\":null,\"parent\":\"F-PR\",\"unread\":1}," \
	"{\"id\":\"F-OU\",\"name\":\"Outbox\",\"well_known\":\"outbox\",\"parent\":null,\"unread\":0}"

#define EXAMPLE		"{\"folders\":[" EXAMPLE_FOLDERS "]}"

/* The bytes of every key and value of a table, in the order of the keys. */
struct dump {
	char *bytes;
	size_t length;
	size_t keys;
};

/* One account's table and the line the adapter speaks over. */
struct mail_env {
	char directory[512];
	struct ol_db *db;
	struct ol_session *session;
	struct ol_http *http;
	const struct mail_remote *remote;
	void *state;
	struct mail_line line;
};

static const char *g_work_directory;
static const char *g_ca_file;
static unsigned g_service_port;
static unsigned g_control_port;
static struct ol_accounts *g_accounts;

/* The wall clock the adapter is told, in seconds. */
static int64_t g_now = 1800000000LL;

static int64_t test_now(void);
static void sleep_ms(int milliseconds);
static void control_call(const char *method, const char *path, const char *body, char **response);
static struct mj_value *control_get(const char *path);
static void serve(const char *data);
static void session_open(struct mail_env *env);
static void session_close(struct mail_env *env);
static void env_open(struct mail_env *env, const char *name);
static void env_close(struct mail_env *env);
static void folders_call(struct mail_env *env, unsigned expected);
static const struct mb_folder *find_folder(const struct mb_folder *folders, size_t count, const char *id);
static void check_folder(const struct mb_folder *folders, size_t count, const char *id, const char *name, enum mb_role role,
			 const char *parent_id, int64_t unread);
static void test_example(void);

/* Runs the cases against the fake service. */
int
main(
	int argc,
	char **argv)
{
	struct ol_account list[4];
	unsigned tries;
	int ready;
	int known;
	int error;

	/* Takes the directory to work in and where the fake service listens. */
	if (argc != 5) {
		fprintf(stderr, "usage: %s WORKDIR CA SVC_PORT CTRL_PORT\n", argv[0]);
		return 2;
	}
	g_work_directory = argv[1];
	g_ca_file = argv[2];
	g_service_port = (unsigned)atoi(argv[3]);
	g_control_port = (unsigned)atoi(argv[4]);

	(void)signal(SIGPIPE, SIG_IGN);
	(void)setvbuf(stdout, NULL, _IOLBF, 0);
	openlog("mail-graph-test", LOG_PERROR, LOG_USER);

	/* Waits for accountd to tell its accounts. */
	error = ol_accounts_open(NULL, NULL, &g_accounts);
	CHECK(error == 0);
	ready = 0;
	for (tries = 0U; tries < 100U && ready == 0; tries++) {
		known = 0;
		(void)ol_accounts_copy(g_accounts, 0U, list, 4U, &known);
		if (known != 0)
			ready = 1;
		else
			sleep_ms(50);
	}
	CHECK(ready == 1);

	test_example();

	ol_accounts_close(g_accounts);
	printf("mail-graph: all tests passed\n");
	return 0;
}

/* Tells the adapter the test's clock. */
static int64_t
test_now(void)
{
	return g_now;
}

/* Sleeps for some milliseconds. */
static void
sleep_ms(
	int milliseconds)
{
	struct timespec wait;

	wait.tv_sec = milliseconds / 1000;
	wait.tv_nsec = (long)(milliseconds % 1000) * 1000000L;
	while (nanosleep(&wait, &wait) != 0 && errno == EINTR)
		;
}

/* Sends one plain HTTP request to the control port of the fake service. */
static void
control_call(
	const char *method,
	const char *path,
	const char *body,
	char **response)
{
	struct sockaddr_in address;
	const char *after_head;
	const char *found;
	char head[1024];
	char *bytes;
	char *bigger;
	size_t body_length;
	size_t capacity;
	size_t total;
	ssize_t got;
	ssize_t sent;
	int head_length;
	int status;
	int fd;

	/* Connects to the control port. */
	if (response != NULL)
		*response = NULL;
	fd = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(fd >= 0);
	memset(&address, 0, sizeof(address));
	address.sin_family = AF_INET;
	address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	address.sin_port = htons((uint16_t)g_control_port);
	status = connect(fd, (const struct sockaddr *)&address, sizeof(address));
	CHECK(status == 0);

	/* Sends the request. */
	body_length = 0U;
	if (body != NULL)
		body_length = strlen(body);
	head_length = snprintf(head, sizeof(head),
			       "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%u\r\n"
			       "Connection: close\r\nContent-Type: application/json\r\n"
			       "Content-Length: %zu\r\n\r\n",
			       method, path, g_control_port, body_length);
	CHECK(head_length > 0 && (size_t)head_length < sizeof(head));
	sent = write(fd, head, (size_t)head_length);
	CHECK(sent == (ssize_t)head_length);
	if (body_length > 0U) {
		sent = write(fd, body, body_length);
		CHECK(sent == (ssize_t)body_length);
	}

	/* Reads the whole answer. */
	capacity = 4096U;
	bytes = malloc(capacity);
	CHECK(bytes != NULL);
	total = 0U;
	for (;;) {
		if (total + 1024U >= capacity) {
			capacity *= 2U;
			bigger = realloc(bytes, capacity);
			CHECK(bigger != NULL);
			bytes = bigger;
		}

		got = read(fd, bytes + total, capacity - total - 1U);
		if (got <= 0)
			break;
		total += (size_t)got;
	}
	bytes[total] = '\0';
	(void)close(fd);

	/* Gives the body back when asked. */
	found = strstr(bytes, "HTTP/1.1 200 ");
	CHECK(found == bytes);
	if (response != NULL) {
		after_head = strstr(bytes, "\r\n\r\n");
		CHECK(after_head != NULL);
		*response = strdup(after_head + 4);
		CHECK(*response != NULL);
	}

	free(bytes);
}

/* Takes what the control port tells as JSON. */
static struct mj_value *
control_get(
	const char *path)
{
	struct mj_value *root;
	char *body;
	size_t length;
	int error;

	body = NULL;
	control_call("GET", path, NULL, &body);
	length = strlen(body);
	root = NULL;
	error = ol_json_parse(body, length, &root);
	CHECK(error == 0);
	free(body);
	return root;
}

/* Fills the fake mailbox anew and forgets the counts and the plan. */
static void
serve(
	const char *data)
{
	char *command;
	size_t room;

	room = strlen(data) + 64U;
	command = malloc(room);
	CHECK(command != NULL);
	(void)snprintf(command, room, "{\"op\":\"load\",\"data\":%s}", data);
	control_call("POST", "/change", command, NULL);
	control_call("POST", "/reset", "{}", NULL);
	control_call("POST", "/plan", "[]", NULL);
	control_call("POST", "/tokens", "{\"valid\":[\"" TOKEN "\"]}", NULL);
	free(command);
}

/* Opens a session and an HTTP handle, whose waits no earlier failure holds. */
static void
session_open(
	struct mail_env *env)
{
	struct ol_session_options options;
	struct ol_service service;
	const char *hosts[1];
	char base[128];
	char host[64];
	int error;

	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", g_service_port);
	(void)snprintf(host, sizeof(host), "127.0.0.1:%u", g_service_port);
	hosts[0] = host;

	memset(&service, 0, sizeof(service));
	service.service = KL_ONLINE_SERVICE_MICROSOFT_WORK;
	service.base = base;
	service.hosts = hosts;
	service.host_count = 1U;
	service.ca_file = g_ca_file;
	service.name = OL_NAME_USER;

	memset(&options, 0, sizeof(options));
	options.accounts = g_accounts;
	options.id = ACCOUNT_ID;
	options.use = KL_ONLINE_USE_MAIL;
	options.service = &service;
	options.parallel = 4U;
	error = ol_session_open(&options, &env->session);
	CHECK(error == 0);
	error = ol_http_open(g_ca_file, &env->http);
	CHECK(error == 0);

	env->line.session = env->session;
	env->line.http = env->http;
}

/* Closes the session and the HTTP handle. */
static void
session_close(
	struct mail_env *env)
{
	ol_session_stop(env->session);
	ol_http_close(env->http);
	ol_session_close(env->session);
	env->session = NULL;
	env->http = NULL;
}

/* Makes an account's table and the adapter for it. */
static void
env_open(
	struct mail_env *env,
	const char *name)
{
	char path[1024];
	char base[128];
	unsigned damaged;
	int error;

	/* Makes the directory and its table. */
	memset(env, 0, sizeof(*env));
	(void)snprintf(env->directory, sizeof(env->directory), "%s/%s", g_work_directory, name);
	(void)mkdir(env->directory, 0700);
	(void)snprintf(path, sizeof(path), "%s/data.db", env->directory);
	damaged = 0U;
	error = ol_db_open(path, OL_DB_WRITE, &env->db, &damaged);
	CHECK(error == 0);

	/* Opens the adapter and the line it speaks over. */
	session_open(env);
	env->remote = mg_remote();
	(void)snprintf(base, sizeof(base), "https://127.0.0.1:%u/v1.0", g_service_port);
	error = env->remote->open(base, &env->state);
	CHECK(error == 0);
	env->line.db = env->db;
	env->line.directory = env->directory;
	env->line.state = env->state;
	env->line.now = test_now;
}

/* Releases everything env_open made. */
static void
env_close(
	struct mail_env *env)
{
	env->remote->close(env->state);
	session_close(env);
	ol_db_close(env->db);
}

/* Copies the folders once and checks how it ended. */
static void
folders_call(
	struct mail_env *env,
	unsigned expected)
{
	struct ol_outcome outcome;

	memset(&outcome, 0, sizeof(outcome));
	env->remote->folders(&env->line, &outcome);
	if (outcome.kind != expected)
		fprintf(stderr, "outcome %u, expected %u\n", outcome.kind, expected);
	CHECK(outcome.kind == expected);
	ol_outcome_clear(&outcome);
}

/* Finds a folder of the table by its id. */
static const struct mb_folder *
find_folder(
	const struct mb_folder *folders,
	size_t count,
	const char *id)
{
	size_t at;
	int compare;

	for (at = 0U; at < count; at++) {
		compare = strcmp(folders[at].id, id);
		if (compare == 0)
			return &folders[at];
	}

	/* Succeeded: there is no such folder. */
	return NULL;
}

/* Checks one folder's record. */
static void
check_folder(
	const struct mb_folder *folders,
	size_t count,
	const char *id,
	const char *name,
	enum mb_role role,
	const char *parent_id,
	int64_t unread)
{
	const struct mb_folder *folder;
	char parent[MB_STREAM_ROOM];
	int compare;
	int error;

	folder = find_folder(folders, count, id);
	CHECK(folder != NULL);
	CHECK(folder->name != NULL);
	compare = strcmp(folder->name, name);
	CHECK(compare == 0);
	CHECK(folder->role == role);
	CHECK(folder->unread == unread);

	parent[0] = '\0';
	if (parent_id != NULL) {
		error = mb_stream(parent_id, parent);
		CHECK(error == 0);
	}
	compare = strcmp(folder->parent, parent);
	CHECK(compare == 0);
}

/* The example mailbox becomes four folders with their parts. */
static void
test_example(void)
{
	struct mail_env env;
	struct mb_folder *folders;
	const struct mb_folder *outbox;
	size_t count;
	unsigned can;
	int error;

	serve(EXAMPLE);
	env_open(&env, "example");
	folders_call(&env, OL_DONE);

	error = mb_folders_read(env.db, &folders, &count);
	CHECK(error == 0);
	CHECK(count == 4U);
	check_folder(folders, count, "F-IN", "Inbox", MB_ROLE_INBOX, NULL, 3);
	check_folder(folders, count, "F-SE", "Sent Items", MB_ROLE_SENT, NULL, 0);
	check_folder(folders, count, "F-PR", "Projects", MB_ROLE_NONE, NULL, 0);
	check_folder(folders, count, "F-27", "2027", MB_ROLE_NONE, "F-PR", 1);
	outbox = find_folder(folders, count, "F-OU");
	CHECK(outbox == NULL);
	mb_folders_free(folders, count);

	can = 0U;
	error = mb_can_read(env.db, &can);
	CHECK(error == 0);
	CHECK(can == (MB_CAN_REMOVE | MB_CAN_MOVE | MB_CAN_SEARCH));

	env_close(&env);
}
